using System.Collections.Concurrent;
using System.Text.Json;
using AssetsTools.NET;
using AssetsTools.NET.Extra;
using Mono.Cecil;

namespace AssetInspector;

internal static class Program
{
    static string ClassDataPath => Path.Combine(AppContext.BaseDirectory, "classdata.tpk");

    static readonly Dictionary<int, string> TextureFormatNames = new()
    {
        [1] = "Alpha8",
        [2] = "ARGB4444",
        [3] = "RGB24",
        [4] = "RGBA32",
        [5] = "ARGB32",
        [7] = "RGB565",
        [9] = "R16",
        [10] = "DXT1",
        [12] = "DXT5",
        [13] = "RGBA4444",
        [14] = "BGRA32",
        [15] = "RHalf",
        [16] = "RGHalf",
        [17] = "RGBAHalf",
        [18] = "RFloat",
        [19] = "RGFloat",
        [20] = "RGBAFloat",
        [22] = "RGB9e5Float",
        [24] = "BC6H",
        [25] = "BC7",
        [26] = "BC4",
        [27] = "BC5",
        [28] = "DXT1Crunched",
        [29] = "DXT5Crunched",
        [34] = "ETC_RGB4",
        [45] = "ETC2_RGB",
        [46] = "ETC2_RGBA1",
        [47] = "ETC2_RGBA8",
        [48] = "ASTC_4x4",
        [49] = "ASTC_5x5",
        [50] = "ASTC_6x6",
        [51] = "ASTC_8x8",
        [52] = "ASTC_10x10",
        [53] = "ASTC_12x12",
        [62] = "RG16",
        [63] = "R8",
        [64] = "ETC_RGB4Crunched",
        [65] = "ETC2_RGBA8Crunched",
        [66] = "ASTC_HDR_4x4",
        [67] = "ASTC_HDR_5x5",
        [68] = "ASTC_HDR_6x6",
        [69] = "ASTC_HDR_8x8",
        [70] = "ASTC_HDR_10x10",
        [71] = "ASTC_HDR_12x12",
        [72] = "RG32",
        [73] = "RGB48",
        [74] = "RGBA64",
    };

    static readonly Dictionary<int, string> GpuPlatformNames = new()
    {
        [4] = "D3D11",
        [9] = "GLES3",
        [14] = "Metal",
        [15] = "GLCore",
        [18] = "Vulkan",
    };

    static readonly Dictionary<int, string> GraphicsApiNames = new()
    {
        [2] = "Direct3D11",
        [8] = "OpenGLES2",
        [11] = "OpenGLES3",
        [16] = "Metal",
        [17] = "OpenGLCore",
        [18] = "Direct3D12",
        [21] = "Vulkan",
    };

    static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            Console.Error.WriteLine("Usage: AssetInspector <game_data_dir>");
            return 2;
        }

        string dataDir = Path.GetFullPath(args[0]);
        if (!Directory.Exists(dataDir))
        {
            Console.Error.WriteLine($"Data directory not found: {dataDir}");
            return 1;
        }

        var buildSettings = InspectBuildSettings(dataDir);
        var pinvokes = InspectPInvokes(Path.Combine(dataDir, "Managed"));
        var (textures, shaders, bundleStats) = InspectAssetsAndBundles(dataDir);

        var result = new
        {
            build_settings = buildSettings,
            pinvokes,
            textures,
            shaders,
            bundle_stats = bundleStats,
        };

        Console.WriteLine(JsonSerializer.Serialize(result, new JsonSerializerOptions { WriteIndented = true }));
        return 0;
    }

    static object InspectBuildSettings(string dataDir)
    {
        string ggmPath = Path.Combine(dataDir, "globalgamemanagers");
        if (!File.Exists(ggmPath))
            return new { error = "globalgamemanagers not found" };

        var manager = new AssetsManager();
        manager.LoadClassPackage(ClassDataPath);
        try
        {
            var afile = manager.LoadAssetsFile(ggmPath);
            string unityVersion = afile.file.Metadata.UnityVersion;
            uint targetPlatform = afile.file.Metadata.TargetPlatform;
            manager.LoadClassDatabaseFromPackage(unityVersion);

            string? buildVersion = null;
            int[] graphicsApis = [];
            var bsInfo = afile.file.GetAssetsOfType(AssetClassID.BuildSettings).FirstOrDefault();
            if (bsInfo != null)
            {
                var bf = manager.GetBaseField(afile, bsInfo);
                buildVersion = bf["m_Version"]?.AsString;
                var arr = bf["m_GraphicsAPIs"]?["Array"];
                if (arr != null)
                    graphicsApis = arr.Children.Select(c => c.AsInt).ToArray();
            }

            return new
            {
                serialized_unity_version = unityVersion,
                serialized_target_platform = targetPlatform,
                build_settings_version = buildVersion,
                graphics_apis = graphicsApis.Select(id => new
                {
                    id,
                    name = GraphicsApiNames.TryGetValue(id, out var n) ? n : $"Unknown({id})",
                }).ToArray(),
            };
        }
        finally
        {
            manager.UnloadAll();
        }
    }

    static object InspectPInvokes(string managedDir)
    {
        var byModule = new Dictionary<string, SortedSet<string>>(StringComparer.OrdinalIgnoreCase);
        var byModuleSources = new Dictionary<string, SortedSet<string>>(StringComparer.OrdinalIgnoreCase);
        var errors = new List<string>();

        if (!Directory.Exists(managedDir))
            return new { error = "Managed directory not found" };

        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(managedDir);
        var rp = new ReaderParameters { AssemblyResolver = resolver };

        foreach (var dll in Directory.GetFiles(managedDir, "*.dll").OrderBy(x => x))
        {
            string dllName = Path.GetFileName(dll);
            try
            {
                using var asm = AssemblyDefinition.ReadAssembly(dll, rp);
                foreach (var type in AllTypes(asm.MainModule.Types))
                {
                    foreach (var m in type.Methods)
                    {
                        if (!m.HasPInvokeInfo || m.PInvokeInfo == null) continue;
                        string mod = m.PInvokeInfo.Module?.Name ?? "<unknown>";
                        string entry = string.IsNullOrEmpty(m.PInvokeInfo.EntryPoint) ? m.Name : m.PInvokeInfo.EntryPoint;
                        if (!byModule.TryGetValue(mod, out var set))
                        {
                            set = new SortedSet<string>(StringComparer.Ordinal);
                            byModule[mod] = set;
                        }
                        set.Add(entry);

                        if (!byModuleSources.TryGetValue(mod, out var srcSet))
                        {
                            srcSet = new SortedSet<string>(StringComparer.Ordinal);
                            byModuleSources[mod] = srcSet;
                        }
                        srcSet.Add(dllName);
                    }
                }
            }
            catch (Exception ex)
            {
                errors.Add($"{dllName}: {ex.Message}");
            }
        }

        var modules = byModule
            .OrderByDescending(kv => kv.Value.Count)
            .ThenBy(kv => kv.Key)
            .Select(kv => new
            {
                module = kv.Key,
                symbol_count = kv.Value.Count,
                referenced_by = byModuleSources[kv.Key].ToArray(),
                sample_symbols = kv.Value.Take(25).ToArray(),
                all_symbols = kv.Key.Contains("steam", StringComparison.OrdinalIgnoreCase)
                    ? kv.Value.ToArray()
                    : null,
            })
            .ToArray();

        return new { module_count = modules.Length, modules, errors };
    }

    static IEnumerable<TypeDefinition> AllTypes(IEnumerable<TypeDefinition> types)
    {
        foreach (var t in types)
        {
            yield return t;
            foreach (var n in AllTypes(t.NestedTypes)) yield return n;
        }
    }

    sealed class TexBucket
    {
        public long Count;
        public long TotalBytes;
        public int MaxWidth;
        public int MaxHeight;
    }

    static (object textures, object shaders, object bundleStats) InspectAssetsAndBundles(string dataDir)
    {
        var texBuckets = new ConcurrentDictionary<int, TexBucket>();
        var shaderMixes = new ConcurrentDictionary<string, int>();
        var multiChunkShaders = new ConcurrentBag<string>();
        var noVulkanShaders = new ConcurrentBag<string>();
        var bundleErrors = new ConcurrentBag<string>();

        int totalShaders = 0;
        int totalTextures = 0;
        int bundlesScanned = 0;
        int bundlesFailed = 0;

        void ProcessAssetsFile(AssetsManager manager, AssetsFileInstance afile)
        {
            foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Texture2D))
            {
                try
                {
                    var bf = manager.GetBaseField(afile, asset);
                    if (bf == null) continue;
                    int fmt = bf["m_TextureFormat"].AsInt;
                    int w = bf["m_Width"].AsInt;
                    int h = bf["m_Height"].AsInt;
                    long bytes = bf["m_CompleteImageSize"]?.AsLong ?? 0;
                    if (bytes <= 0)
                    {
                        var sd = bf["m_StreamData"];
                        if (sd != null && !sd.IsDummy)
                            bytes = sd["size"]?.AsLong ?? 0;
                    }
                    if (bytes <= 0)
                    {
                        var img = bf["image data"];
                        if (img != null && !img.IsDummy)
                            bytes = img.AsByteArray?.Length ?? 0;
                    }

                    Interlocked.Increment(ref totalTextures);
                    var b = texBuckets.GetOrAdd(fmt, _ => new TexBucket());
                    lock (b)
                    {
                        b.Count++;
                        b.TotalBytes += bytes;
                        if (w > b.MaxWidth) b.MaxWidth = w;
                        if (h > b.MaxHeight) b.MaxHeight = h;
                    }
                }
                catch { }
            }

            foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Shader))
            {
                try
                {
                    var bf = manager.GetBaseField(afile, asset);
                    if (bf == null) continue;
                    var platforms = bf["platforms.Array"];
                    if (platforms == null || platforms.IsDummy || platforms.AsArray.size == 0) continue;

                    Interlocked.Increment(ref totalShaders);
                    var offsets = bf["offsets.Array"];
                    var name = bf["m_ParsedForm"]?["m_Name"]?.AsString ?? "?";

                    var ids = new List<int>();
                    bool hasVulkan = false;
                    bool multiChunk = false;
                    for (int i = 0; i < platforms.AsArray.size; i++)
                    {
                        int id = platforms[i].AsInt;
                        ids.Add(id);
                        if (id == 18) hasVulkan = true;
                        var inner = offsets[i];
                        int n = (inner.Children.Count > 0 && inner.Children[0].FieldName == "Array")
                            ? inner["Array"].AsArray.size
                            : 1;
                        if (n > 1) multiChunk = true;
                    }

                    string key = string.Join("+", ids.Select(id => GpuPlatformNames.TryGetValue(id, out var nm) ? $"{id}:{nm}" : id.ToString()));
                    shaderMixes.AddOrUpdate(key, 1, (_, old) => old + 1);
                    if (multiChunk) multiChunkShaders.Add(name);
                    if (!hasVulkan) noVulkanShaders.Add(name);
                }
                catch { }
            }
        }

        // 1. Top-level .assets files
        var topAssets = Directory.GetFiles(dataDir, "*.assets", SearchOption.TopDirectoryOnly).ToList();
        var builtinExtra = Path.Combine(dataDir, "Resources", "unity_builtin_extra");
        if (File.Exists(builtinExtra)) topAssets.Add(builtinExtra);

        foreach (var path in topAssets)
        {
            var manager = new AssetsManager();
            manager.LoadClassPackage(ClassDataPath);
            try
            {
                var afile = manager.LoadAssetsFile(path);
                manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
                ProcessAssetsFile(manager, afile);
            }
            catch (Exception ex)
            {
                bundleErrors.Add($"{Path.GetFileName(path)}: {ex.Message}");
            }
            finally
            {
                manager.UnloadAll();
            }
        }

        // 2. All Addressables .bundle files in parallel
        string aaDir = Path.Combine(dataDir, "StreamingAssets", "aa");
        string[] bundles = Directory.Exists(aaDir)
            ? Directory.GetFiles(aaDir, "*.bundle", SearchOption.AllDirectories)
            : [];

        Parallel.ForEach(bundles, new ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount }, bundlePath =>
        {
            var manager = new AssetsManager();
            manager.LoadClassPackage(ClassDataPath);
            try
            {
                var bundle = manager.LoadBundleFile(bundlePath, true);
                manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
                foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
                {
                    if ((dirInfo.Flags & 4) == 0) continue;
                    var afile = manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name);
                    ProcessAssetsFile(manager, afile);
                }
                Interlocked.Increment(ref bundlesScanned);
            }
            catch (Exception ex)
            {
                Interlocked.Increment(ref bundlesFailed);
                bundleErrors.Add($"{Path.GetRelativePath(aaDir, bundlePath)}: {ex.Message}");
            }
            finally
            {
                manager.UnloadAll();
            }
        });

        var texList = texBuckets
            .OrderByDescending(kv => kv.Value.TotalBytes)
            .Select(kv => new
            {
                format_id = kv.Key,
                format_name = TextureFormatNames.TryGetValue(kv.Key, out var nm) ? nm : $"Unknown({kv.Key})",
                count = kv.Value.Count,
                total_bytes = kv.Value.TotalBytes,
                total_mb = Math.Round(kv.Value.TotalBytes / (1024.0 * 1024.0), 2),
                max_width = kv.Value.MaxWidth,
                max_height = kv.Value.MaxHeight,
            })
            .ToArray();

        long bcCount = texBuckets.Where(kv => kv.Key is 10 or 12 or 24 or 25 or 26 or 27 or 28 or 29).Sum(kv => kv.Value.Count);
        long bcBytes = texBuckets.Where(kv => kv.Key is 10 or 12 or 24 or 25 or 26 or 27 or 28 or 29).Sum(kv => kv.Value.TotalBytes);

        var texturesObj = new
        {
            total_textures = totalTextures,
            bcn_texture_count = bcCount,
            bcn_total_mb = Math.Round(bcBytes / (1024.0 * 1024.0), 2),
            by_format = texList,
        };

        var shadersObj = new
        {
            total_shaders = totalShaders,
            platform_mixes = shaderMixes.OrderByDescending(kv => kv.Value).ToDictionary(kv => kv.Key, kv => kv.Value),
            multi_chunk_count = multiChunkShaders.Count,
            multi_chunk_samples = multiChunkShaders.Distinct().Take(20).ToArray(),
            no_vulkan_count = noVulkanShaders.Count,
            no_vulkan_samples = noVulkanShaders.Distinct().Take(20).ToArray(),
        };

        var statsObj = new
        {
            total_bundles_found = bundles.Length,
            bundles_scanned = bundlesScanned,
            bundles_failed = bundlesFailed,
            errors_sample = bundleErrors.Take(10).ToArray(),
        };

        return (texturesObj, shadersObj, statsObj);
    }
}
