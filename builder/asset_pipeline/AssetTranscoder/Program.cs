using System.Collections.Concurrent;
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using AssetsTools.NET;

namespace AssetTranscoder;

internal static class Program
{
    static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            PrintUsage();
            return 2;
        }

        try
        {
            return args[0] switch
            {
                "process-bundles" => RunProcessBundles(args[1..]),
                "build-player-image" => RunBuildPlayerImage(args[1..]),
                "patch-catalog" => RunPatchCatalog(args[1..]),
                _ => UnknownCommand(args[0]),
            };
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[AssetTranscoder] FAIL: {ex}");
            return 1;
        }
    }

    static void PrintUsage()
    {
        Console.Error.WriteLine("Usage: AssetTranscoder <command> [options]");
        Console.Error.WriteLine("  process-bundles     --aa-src <dir> --aa-dst <dir> --cache <dir> --astcenc <exe> [options]");
        Console.Error.WriteLine("  build-player-image  --data-src <dir> --android-res <file> --il2cpp-data <dir> --out-image <dir> --out-aa <dir> ...");
        Console.Error.WriteLine("  patch-catalog       --in <catalog.bin> --out <catalog.bin> --root <abs-path>");
    }

    static int UnknownCommand(string cmd)
    {
        Console.Error.WriteLine($"Unknown command: {cmd}");
        PrintUsage();
        return 2;
    }

    static Dictionary<string, string> ParseOptions(string[] args)
    {
        var opts = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        for (int i = 0; i < args.Length; i++)
        {
            if (!args[i].StartsWith("--"))
                throw new ArgumentException($"Unexpected argument '{args[i]}'");
            string key = args[i][2..];
            if (i + 1 >= args.Length || args[i + 1].StartsWith("--"))
            {
                opts[key] = "true";
            }
            else
            {
                opts[key] = args[i + 1];
                i++;
            }
        }
        return opts;
    }

    static string RequireOpt(Dictionary<string, string> opts, string key)
        => opts.TryGetValue(key, out var val) && !string.IsNullOrWhiteSpace(val)
            ? val
            : throw new ArgumentException($"Missing required option --{key}");

    static int RunProcessBundles(string[] args)
    {
        var opts = ParseOptions(args);
        string aaSrc = Path.GetFullPath(RequireOpt(opts, "aa-src"));
        string aaDst = Path.GetFullPath(RequireOpt(opts, "aa-dst"));
        string cacheDir = Path.GetFullPath(RequireOpt(opts, "cache"));
        string astcenc = Path.GetFullPath(RequireOpt(opts, "astcenc"));
        string unityVer = opts.GetValueOrDefault("unity-version", "6000.0.61f1");
        string astcBlock = opts.GetValueOrDefault("astc-block", "4x4");
        string astcQuality = opts.GetValueOrDefault("astc-quality", "medium");
        string bundleCompStr = opts.GetValueOrDefault("bundle-compression", "lz4").Trim().ToLowerInvariant();
        AssetBundleCompressionType bundleComp = bundleCompStr switch
        {
            "lz4" => AssetBundleCompressionType.LZ4,
            "lzma" => AssetBundleCompressionType.LZMA,
            "none" => AssetBundleCompressionType.None,
            _ => throw new ArgumentException($"Unsupported --bundle-compression '{bundleCompStr}' (expected lz4, none, lzma)"),
        };
        opts.TryGetValue("astc-overrides", out string? overridesPath);
        int workers = opts.TryGetValue("workers", out var ws) && int.TryParse(ws, out int parsedW) && parsedW > 0
            ? parsedW
            : Math.Clamp(Environment.ProcessorCount / 2, 4, 12);

        if (!Directory.Exists(aaSrc))
            throw new DirectoryNotFoundException($"Source aa directory not found: {aaSrc}");

        var codec = new AstcCodec(astcenc, cacheDir, astcBlock, astcQuality, overridesPath);
        string overridesSig = !string.IsNullOrEmpty(overridesPath) && File.Exists(overridesPath)
            ? Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(overridesPath)))
            : "none";
        string pipelineSig = $"v2|u={unityVer}|blk={astcBlock}|q={astcQuality}|cmp={bundleCompStr}|ov={overridesSig}";

        string bundleStampDir = Path.Combine(cacheDir, "bundles");
        Directory.CreateDirectory(bundleStampDir);
        Directory.CreateDirectory(aaDst);

        var bundles = Directory.GetFiles(aaSrc, "*.bundle", SearchOption.AllDirectories)
            .OrderByDescending(p => new FileInfo(p).Length)
            .ToArray();
        if (bundles.Length == 0)
            throw new InvalidOperationException($"No .bundle files found under {aaSrc}");

        Console.WriteLine($"[AssetTranscoder] Processing {bundles.Length} bundle(s) -> {aaDst} (block={astcBlock}, quality={astcQuality}, comp={bundleCompStr}, workers={workers})");

        int done = 0, skipped = 0, failed = 0;
        long totalShaders = 0, totalTextures = 0, totalRes = 0;
        var errors = new ConcurrentBag<string>();
        var sw = Stopwatch.StartNew();

        Parallel.ForEach(bundles, new ParallelOptions { MaxDegreeOfParallelism = workers }, srcBundle =>
        {
            string rel = Path.GetRelativePath(aaSrc, srcBundle);
            string dstBundle = Path.Combine(aaDst, rel);
            string stampKey = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(rel.Replace('\\', '/')))).ToLowerInvariant();
            string stampFile = Path.Combine(bundleStampDir, stampKey + ".done");

            var srcFi = new FileInfo(srcBundle);
            string expectedStamp = $"{pipelineSig}|{srcFi.Length}|{srcFi.LastWriteTimeUtc.Ticks}";

            if (File.Exists(dstBundle) && new FileInfo(dstBundle).Length > 0 &&
                File.Exists(stampFile) && File.ReadAllText(stampFile) == expectedStamp)
            {
                Interlocked.Increment(ref skipped);
            }
            else
            {
                try
                {
                    var stats = AssetSurgery.ProcessBundleFile(srcBundle, dstBundle, unityVer, codec, bundleComp);
                    Interlocked.Add(ref totalShaders, stats.ShadersStripped);
                    Interlocked.Add(ref totalTextures, stats.TexturesTranscoded);
                    Interlocked.Add(ref totalRes, stats.ResFilesRebuilt);
                    File.WriteAllText(stampFile, expectedStamp);
                    Interlocked.Increment(ref done);
                }
                catch (Exception ex)
                {
                    Interlocked.Increment(ref failed);
                    errors.Add($"{rel}: {ex.Message}");
                }
            }

            int completed = done + skipped + failed;
            if (completed % 100 == 0 || completed == bundles.Length)
            {
                Console.WriteLine(
                    $"  [{completed}/{bundles.Length}] rebuilt={done} cached={skipped} failed={failed} " +
                    $"tex={Interlocked.Read(ref totalTextures)} (texCache hit={codec.CacheHits} miss={codec.CacheMisses}) " +
                    $"({sw.Elapsed.TotalSeconds:F1}s)");
            }
        });

        // Also copy non-bundle metadata (e.g. AddressablesLink) if present
        var linkSrc = Path.Combine(aaSrc, "AddressablesLink");
        if (Directory.Exists(linkSrc))
        {
            var linkDst = Path.Combine(aaDst, "AddressablesLink");
            Directory.CreateDirectory(linkDst);
            foreach (var f in Directory.GetFiles(linkSrc))
                File.Copy(f, Path.Combine(linkDst, Path.GetFileName(f)), overwrite: true);
        }

        if (failed > 0)
        {
            foreach (var e in errors.Take(20))
                Console.Error.WriteLine($"  ERR: {e}");
            return 1;
        }

        Console.WriteLine(
            $"[AssetTranscoder] Bundles complete in {sw.Elapsed.TotalSeconds:F1}s: " +
            $"rebuilt={done}, cached={skipped}, shadersStripped={totalShaders}, texturesTranscoded={totalTextures}, resRebuilt={totalRes}");
        return 0;
    }

    static int RunBuildPlayerImage(string[] args)
    {
        var opts = ParseOptions(args);
        string dataSrc = Path.GetFullPath(RequireOpt(opts, "data-src"));
        string androidRes = Path.GetFullPath(RequireOpt(opts, "android-res"));
        string il2cppData = Path.GetFullPath(RequireOpt(opts, "il2cpp-data"));
        string outImage = Path.GetFullPath(RequireOpt(opts, "out-image"));
        string outAa = Path.GetFullPath(RequireOpt(opts, "out-aa"));
        string cacheDir = Path.GetFullPath(RequireOpt(opts, "cache"));
        string astcenc = Path.GetFullPath(RequireOpt(opts, "astcenc"));
        string catalogRoot = RequireOpt(opts, "catalog-root");
        string unityVer = opts.GetValueOrDefault("unity-version", "6000.0.61f1");
        string astcBlock = opts.GetValueOrDefault("astc-block", "4x4");
        string astcQuality = opts.GetValueOrDefault("astc-quality", "medium");
        opts.TryGetValue("astc-overrides", out string? overridesPath);
        opts.TryGetValue("entrypoints", out string? entrypointsPath);
        string extraAsms = opts.GetValueOrDefault("extra-assemblies", "SilksongIo.dll,SilksongPatches.dll");

        if (!File.Exists(androidRes))
            throw new FileNotFoundException($"Android unity default resources not found: {androidRes}");
        string metadataSrc = Path.Combine(il2cppData, "Metadata", "global-metadata.dat");
        if (!File.Exists(metadataSrc))
            throw new FileNotFoundException($"IL2CPP global-metadata.dat not found: {metadataSrc}");

        var codec = new AstcCodec(astcenc, cacheDir, astcBlock, astcQuality, overridesPath);

        if (Directory.Exists(outImage)) Directory.Delete(outImage, recursive: true);
        Directory.CreateDirectory(outImage);
        Directory.CreateDirectory(Path.Combine(outImage, "Resources"));
        Directory.CreateDirectory(Path.Combine(outImage, "Managed", "Metadata"));
        Directory.CreateDirectory(Path.Combine(outImage, "Managed", "Resources"));

        // 1. Copy static descriptors & streamed files
        foreach (string name in new[] { "globalgamemanagers", "boot.config", "RuntimeInitializeOnLoads.json", "ScriptingAssemblies.json", "app.info" })
        {
            string src = Path.Combine(dataSrc, name);
            if (File.Exists(src)) File.Copy(src, Path.Combine(outImage, name), overwrite: true);
        }
        foreach (string f in Directory.GetFiles(dataSrc))
        {
            string fn = Path.GetFileName(f);
            if (Regex.IsMatch(fn, @"^level\d+$") || fn.EndsWith(".resS", StringComparison.Ordinal) || fn.EndsWith(".resource", StringComparison.Ordinal))
            {
                File.Copy(f, Path.Combine(outImage, fn), overwrite: true);
            }
        }

        // 2. Engine default resources (Android) vs game builtin extra (retargeted)
        File.Copy(androidRes, Path.Combine(outImage, "Resources", "unity default resources"), overwrite: true);
        string builtinExtraSrc = Path.Combine(dataSrc, "Resources", "unity_builtin_extra");
        if (File.Exists(builtinExtraSrc))
        {
            var st = AssetSurgery.ProcessStandaloneAssetsFile(
                builtinExtraSrc,
                Path.Combine(outImage, "Resources", "unity_builtin_extra"),
                unityVer,
                codec: null,
                stripShaders: true);
            Console.WriteLine($"[PlayerImage] unity_builtin_extra: stripped={st.ShadersStripped}");
        }

        // 3. Top-level .assets & level*
        var assetFiles = new List<string> { "globalgamemanagers.assets", "resources.assets" };
        assetFiles.AddRange(Directory.GetFiles(dataSrc, "sharedassets*.assets").Select(Path.GetFileName)!);
        foreach (string fn in assetFiles.Distinct())
        {
            string src = Path.Combine(dataSrc, fn);
            if (!File.Exists(src)) continue;
            var st = AssetSurgery.ProcessStandaloneAssetsFile(
                src,
                Path.Combine(outImage, fn),
                unityVer,
                codec,
                stripShaders: true,
                resSrcDir: dataSrc,
                resOutDir: outImage);
            Console.WriteLine($"[PlayerImage] {fn}: shaders={st.ShadersStripped}, tex={st.TexturesTranscoded}, res={st.ResFilesRebuilt}");
        }
        foreach (string f in Directory.GetFiles(outImage))
        {
            string fn = Path.GetFileName(f);
            if (!Regex.IsMatch(fn, @"^level\d+$")) continue;
            AssetSurgery.ProcessStandaloneAssetsFile(f, f, unityVer, codec: null, stripShaders: false);
        }

        // 4. Patch globalgamemanagers (Vulkan-only GraphicsAPIs=[21], version, TargetPlatform=13)
        string ggmDst = Path.Combine(outImage, "globalgamemanagers");
        AssetSurgery.PatchGlobalGameManagers(ggmDst, unityVer, [AssetSurgery.VulkanGraphicsApiId]);

        string builtinExtraDst = Path.Combine(outImage, "Resources", "unity_builtin_extra");
        string androidExtraSrc = opts.TryGetValue("android-extra", out var ae) && !string.IsNullOrWhiteSpace(ae)
            ? ae
            : Path.GetFullPath(Path.Combine(outImage, "..", "..", "..", "unity_empty_export", "unityLibrary", "src", "main", "assets", "bin", "Data", "Resources", "unity_builtin_extra"));
        if (AssetSurgery.InjectVideoDecodeAndroidShader(builtinExtraDst, ggmDst, androidExtraSrc))
        {
            Console.WriteLine("[PlayerImage] Injected Hidden/VideoDecodeAndroid shader from Android unity_builtin_extra");
        }

        // 5. IL2CPP Metadata & Managed/Resources
        string metadataDst = Path.Combine(outImage, "Managed", "Metadata", "global-metadata.dat");
        File.Copy(metadataSrc, metadataDst, overwrite: true);
        string il2cppResSrc = Path.Combine(il2cppData, "Resources");
        if (Directory.Exists(il2cppResSrc))
        {
            foreach (string rf in Directory.GetFiles(il2cppResSrc, "*.dat"))
                File.Copy(rf, Path.Combine(outImage, "Managed", "Resources", Path.GetFileName(rf)), overwrite: true);
        }

        // 6. boot.config + ScriptingAssemblies + RuntimeInitializeOnLoads + unity_app_guid
        AssetSurgery.UpdateBootConfig(Path.Combine(outImage, "boot.config"));
        if (!string.IsNullOrEmpty(entrypointsPath))
        {
            var extraList = extraAsms.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
            AssetSurgery.RegisterPatchedAssemblies(outImage, extraList, Path.GetFullPath(entrypointsPath));
        }
        string appGuid = AssetSurgery.ComputeUnityAppGuid(metadataDst);
        File.WriteAllText(Path.Combine(outImage, "unity_app_guid"), appGuid, new UTF8Encoding(false));

        // 7. Addressables catalog.bin & settings.json
        if (Directory.Exists(outAa)) Directory.Delete(outAa, recursive: true);
        Directory.CreateDirectory(outAa);
        string aaSrcDir = Path.Combine(dataSrc, "StreamingAssets", "aa");
        string catalogSrc = Path.Combine(aaSrcDir, "catalog.bin");
        if (!File.Exists(catalogSrc))
            throw new FileNotFoundException($"Addressables catalog.bin missing: {catalogSrc}");
        AssetSurgery.PatchCatalogPath(catalogSrc, Path.Combine(outAa, "catalog.bin"), catalogRoot);

        string settingsSrc = Path.Combine(aaSrcDir, "settings.json");
        if (File.Exists(settingsSrc))
            File.Copy(settingsSrc, Path.Combine(outAa, "settings.json"), overwrite: true);

        Console.WriteLine($"[PlayerImage] OK -> {outImage} (guid={appGuid}, catalogRoot={catalogRoot})");
        return 0;
    }

    static int RunPatchCatalog(string[] args)
    {
        var opts = ParseOptions(args);
        AssetSurgery.PatchCatalogPath(
            Path.GetFullPath(RequireOpt(opts, "in")),
            Path.GetFullPath(RequireOpt(opts, "out")),
            RequireOpt(opts, "root"));
        return 0;
    }
}
