using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using AssetsTools.NET;
using AssetsTools.NET.Extra;

namespace AssetTranscoder;

internal sealed record TranscodeStats(
    int ShadersStripped,
    int ShadersSkipped,
    int TexturesTranscoded,
    int ResFilesRebuilt);

internal static class AssetSurgery
{
    public const int AndroidBuildTarget = 13;
    public const int VulkanGraphicsApiId = 21;

    static string ClassDataPath => Path.Combine(AppContext.BaseDirectory, "classdata.tpk");

    public static bool StripToVulkanOnly(AssetTypeValueField bf)
    {
        var platformsArr = bf["platforms.Array"];
        if (platformsArr == null || platformsArr.IsDummy || platformsArr.AsArray.size == 0)
            return false;

        int vulkanIdx = -1;
        for (int i = 0; i < platformsArr.AsArray.size; i++)
        {
            if (platformsArr[i].AsInt == 18)
            {
                vulkanIdx = i;
                break;
            }
        }
        if (vulkanIdx < 0) return false;
        if (platformsArr.AsArray.size == 1 && vulkanIdx == 0) return false;

        static uint ReadVal(AssetTypeValueField outer, int idx)
        {
            var inner = outer[idx];
            if (inner.Children.Count > 0 && inner.Children[0].FieldName == "Array")
                return inner["Array"][0].AsUInt;
            return inner.AsUInt;
        }

        static void SetVal(AssetTypeValueField outer, int idx, uint v)
        {
            var inner = outer[idx];
            if (inner.Children.Count > 0 && inner.Children[0].FieldName == "Array")
                inner["Array"][0].AsUInt = v;
            else
                inner.AsUInt = v;
        }

        var offsetsArr = bf["offsets.Array"];
        var compressedLengthsArr = bf["compressedLengths.Array"];
        var decompressedLengthsArr = bf["decompressedLengths.Array"];

        uint vulkanOffset = ReadVal(offsetsArr, vulkanIdx);
        uint vulkanCompressedLen = ReadVal(compressedLengthsArr, vulkanIdx);
        uint vulkanDecompressedLen = ReadVal(decompressedLengthsArr, vulkanIdx);

        var compressedBlob = bf["compressedBlob.Array"].AsByteArray;
        var vulkanSlice = new byte[vulkanCompressedLen];
        Array.Copy(compressedBlob, (int)vulkanOffset, vulkanSlice, 0, (int)vulkanCompressedLen);

        if (vulkanIdx != 0)
        {
            platformsArr[0].AsInt = platformsArr[vulkanIdx].AsInt;
            SetVal(offsetsArr, 0, vulkanOffset);
            SetVal(compressedLengthsArr, 0, vulkanCompressedLen);
            SetVal(decompressedLengthsArr, 0, vulkanDecompressedLen);
        }
        SetVal(offsetsArr, 0, 0);

        var pa = platformsArr.AsArray; pa.size = 1; platformsArr.AsArray = pa;
        var oa = offsetsArr.AsArray; oa.size = 1; offsetsArr.AsArray = oa;
        var ca = compressedLengthsArr.AsArray; ca.size = 1; compressedLengthsArr.AsArray = ca;
        var da = decompressedLengthsArr.AsArray; da.size = 1; decompressedLengthsArr.AsArray = da;

        platformsArr.Children = [platformsArr.Children[0]];
        offsetsArr.Children = [offsetsArr.Children[0]];
        compressedLengthsArr.Children = [compressedLengthsArr.Children[0]];
        decompressedLengthsArr.Children = [decompressedLengthsArr.Children[0]];

        bf["compressedBlob.Array"].AsByteArray = vulkanSlice;
        return true;
    }

    public static TranscodeStats ProcessBundleFile(
        string inputPath,
        string outputPath,
        string unityVersion,
        AstcCodec codec,
        AssetBundleCompressionType bundleCompression = AssetBundleCompressionType.LZ4)
    {
        var manager = new AssetsManager();
        manager.LoadClassPackage(ClassDataPath);

        int shadersStripped = 0, shadersSkipped = 0, texturesTranscoded = 0, resRebuilt = 0;

        try
        {
            var bundle = manager.LoadBundleFile(inputPath, true);
            manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);

            // Map resFileName -> dirInfo inside bundle
            var resDirs = new Dictionary<string, AssetBundleDirectoryInfo>(StringComparer.Ordinal);
            foreach (var d in bundle.file.BlockAndDirInfo.DirectoryInfos)
            {
                if ((d.Flags & 4) == 0)
                    resDirs[Path.GetFileName(d.Name)] = d;
            }

            // Track transcoded streamed textures per resFileName across all SerializedFiles in this bundle
            var bundleStreamRepl = new Dictionary<string, Dictionary<long, (byte[] Bytes, long OldOff, uint OldSize, AssetFileInfo Info, AssetsFileInstance Af, AssetTypeValueField Bf)>>(StringComparer.Ordinal);

            bool changedAnything = false;

            if (bundle.file.Header.EngineVersion != unityVersion)
            {
                bundle.file.Header.EngineVersion = unityVersion;
                changedAnything = true;
            }

            var loadedAfiles = new List<(AssetBundleDirectoryInfo Dir, AssetsFileInstance Af)>();
            foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
            {
                if ((dirInfo.Flags & 4) == 0) continue;
                var afile = manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name);
                loadedAfiles.Add((dirInfo, afile));
            }

            var dirtyAfiles = new HashSet<AssetsFileInstance>();

            foreach (var (dirInfo, afile) in loadedAfiles)
            {
                bool fileDirty = false;

                if (afile.file.Metadata.TargetPlatform != AndroidBuildTarget)
                {
                    afile.file.Metadata.TargetPlatform = AndroidBuildTarget;
                    fileDirty = true;
                }
                if (afile.file.Metadata.UnityVersion != unityVersion)
                {
                    afile.file.Metadata.UnityVersion = unityVersion;
                    fileDirty = true;
                }

                // 1. Strip non-Vulkan shader slices
                foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Shader))
                {
                    var bf = manager.GetBaseField(afile, asset);
                    if (bf == null) continue;
                    if (StripToVulkanOnly(bf))
                    {
                        asset.SetNewData(bf);
                        shadersStripped++;
                        fileDirty = true;
                    }
                    else
                    {
                        shadersSkipped++;
                    }
                }

                // 2. Transcode BCn Texture2D assets
                foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Texture2D))
                {
                    var bf = manager.GetBaseField(afile, asset);
                    if (bf == null) continue;
                    int srcFmt = bf["m_TextureFormat"].AsInt;
                    if (!AstcCodec.IsBcnFormat(srcFmt)) continue;

                    string texName = bf["m_Name"].AsString ?? $"tex_{asset.PathId}";
                    int w = bf["m_Width"].AsInt;
                    int h = bf["m_Height"].AsInt;
                    int mips = Math.Max(1, bf["m_MipCount"].AsInt);
                    int cs = bf["m_ColorSpace"].AsInt;

                    var sd = bf["m_StreamData"];
                    long sSize = sd != null && !sd.IsDummy ? sd["size"].AsLong : 0;
                    long sOff = sd != null && !sd.IsDummy ? (long)sd["offset"].AsULong : 0;
                    string sPath = sd != null && !sd.IsDummy ? (sd["path"].AsString ?? "") : "";

                    byte[] srcBytes;
                    if (sSize > 0 && !string.IsNullOrEmpty(sPath))
                    {
                        string resName = Path.GetFileName(sPath);
                        if (!resDirs.TryGetValue(resName, out var resDir))
                            throw new FileNotFoundException($"Streamed resource '{resName}' missing in bundle '{inputPath}'");
                        var dr = bundle.file.DataReader;
                        lock (dr)
                        {
                            dr.Position = resDir.Offset + sOff;
                            srcBytes = dr.ReadBytes((int)sSize);
                        }
                    }
                    else
                    {
                        srcBytes = bf["image data"].AsByteArray ?? [];
                    }

                    var (astcBytes, targetFmt) = codec.TranscodeTexture(texName, w, h, mips, srcFmt, cs, srcBytes);
                    texturesTranscoded++;

                    bf["m_TextureFormat"].AsInt = targetFmt;
                    bf["m_CompleteImageSize"].AsUInt = (uint)astcBytes.Length;

                    if (sSize > 0 && !string.IsNullOrEmpty(sPath))
                    {
                        string resName = Path.GetFileName(sPath);
                        if (!bundleStreamRepl.TryGetValue(resName, out var map))
                        {
                            map = [];
                            bundleStreamRepl[resName] = map;
                        }
                        map[asset.PathId] = (astcBytes, sOff, (uint)sSize, asset, afile, bf);
                    }
                    else
                    {
                        bf["image data"].AsByteArray = astcBytes;
                        asset.SetNewData(bf);
                        fileDirty = true;
                    }
                }

                if (fileDirty) dirtyAfiles.Add(afile);
            }

            // 3. Apply streamed .resS updates cleanly
            foreach (var (resName, replacements) in bundleStreamRepl)
            {
                var resDir = resDirs[resName];
                byte[] origRes;
                var dr = bundle.file.DataReader;
                lock (dr)
                {
                    dr.Position = resDir.Offset;
                    origRes = dr.ReadBytes((int)resDir.DecompressedSize);
                }

                bool allSameSize = replacements.Values.All(x => x.Bytes.Length == (int)x.OldSize);
                if (allSameSize)
                {
                    foreach (var item in replacements.Values)
                    {
                        Buffer.BlockCopy(item.Bytes, 0, origRes, (int)item.OldOff, item.Bytes.Length);
                        item.Info.SetNewData(item.Bf);
                        dirtyAfiles.Add(item.Af);
                    }
                    resDir.SetNewData(origRes);
                    changedAnything = true;
                    resRebuilt++;
                }
                else
                {
                    byte[] rebuilt = RebuildStreamResource(
                        manager,
                        loadedAfiles.Select(x => x.Af),
                        resName,
                        origRes,
                        replacements,
                        dirtyAfiles);
                    resDir.SetNewData(rebuilt);
                    changedAnything = true;
                    resRebuilt++;
                }
            }

            foreach (var (dirInfo, afile) in loadedAfiles)
            {
                if (dirtyAfiles.Contains(afile))
                {
                    dirInfo.SetNewData(afile.file);
                    changedAnything = true;
                }
            }

            if (!changedAnything && string.Equals(Path.GetFullPath(inputPath), Path.GetFullPath(outputPath), StringComparison.OrdinalIgnoreCase))
            {
                return new TranscodeStats(shadersStripped, shadersSkipped, texturesTranscoded, resRebuilt);
            }

            Directory.CreateDirectory(Path.GetDirectoryName(outputPath)!);
            string tmpPath = outputPath + ".tmp";
            if (bundleCompression == AssetBundleCompressionType.None)
            {
                using (var fs = File.Create(tmpPath))
                using (var writer = new AssetsFileWriter(fs))
                {
                    bundle.file.Write(writer);
                }
                manager.UnloadAll();
            }
            else
            {
                string rawTmpPath = outputPath + ".raw.tmp";
                try
                {
                    using (var rawFs = File.Create(rawTmpPath))
                    using (var rawWriter = new AssetsFileWriter(rawFs))
                    {
                        bundle.file.Write(rawWriter);
                    }
                    manager.UnloadAll();

                    using (var readFs = File.OpenRead(rawTmpPath))
                    using (var reader = new AssetsFileReader(readFs))
                    using (var outFs = File.Create(tmpPath))
                    using (var packedWriter = new AssetsFileWriter(outFs))
                    {
                        var rawBundle = new AssetBundleFile();
                        rawBundle.Read(reader);
                        rawBundle.Pack(packedWriter, bundleCompression, blockDirAtEnd: true);
                    }
                }
                finally
                {
                    if (File.Exists(rawTmpPath)) File.Delete(rawTmpPath);
                }
            }
            if (File.Exists(outputPath)) File.Delete(outputPath);
            File.Move(tmpPath, outputPath);
            return new TranscodeStats(shadersStripped, shadersSkipped, texturesTranscoded, resRebuilt);
        }
        finally
        {
            manager.UnloadAll();
        }
    }

    public static TranscodeStats ProcessStandaloneAssetsFile(
        string inputPath,
        string outputPath,
        string unityVersion,
        AstcCodec? codec,
        bool stripShaders,
        string? resSrcDir = null,
        string? resOutDir = null)
    {
        var manager = new AssetsManager();
        manager.LoadClassPackage(ClassDataPath);

        int shadersStripped = 0, shadersSkipped = 0, texturesTranscoded = 0, resRebuilt = 0;

        try
        {
            var afile = manager.LoadAssetsFile(inputPath);
            manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);

            afile.file.Metadata.TargetPlatform = AndroidBuildTarget;
            afile.file.Metadata.UnityVersion = unityVersion;

            if (stripShaders)
            {
                foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Shader))
                {
                    var bf = manager.GetBaseField(afile, asset);
                    if (bf == null) continue;
                    if (StripToVulkanOnly(bf))
                    {
                        asset.SetNewData(bf);
                        shadersStripped++;
                    }
                    else
                    {
                        shadersSkipped++;
                    }
                }
            }

            var streamByResFile = new Dictionary<string, Dictionary<long, (byte[] Bytes, long OldOff, uint OldSize, AssetFileInfo Info, AssetsFileInstance Af, AssetTypeValueField Bf)>>(StringComparer.Ordinal);
            if (codec != null)
            {
                foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Texture2D))
                {
                    var bf = manager.GetBaseField(afile, asset);
                    if (bf == null) continue;
                    int srcFmt = bf["m_TextureFormat"].AsInt;
                    if (!AstcCodec.IsBcnFormat(srcFmt)) continue;

                    string texName = bf["m_Name"].AsString ?? $"tex_{asset.PathId}";
                    int w = bf["m_Width"].AsInt;
                    int h = bf["m_Height"].AsInt;
                    int mips = Math.Max(1, bf["m_MipCount"].AsInt);
                    int cs = bf["m_ColorSpace"].AsInt;

                    var sd = bf["m_StreamData"];
                    long sSize = sd != null && !sd.IsDummy ? sd["size"].AsLong : 0;
                    long sOff = sd != null && !sd.IsDummy ? (long)sd["offset"].AsULong : 0;
                    string sPath = sd != null && !sd.IsDummy ? (sd["path"].AsString ?? "") : "";

                    byte[] srcBytes;
                    if (sSize > 0 && !string.IsNullOrEmpty(sPath))
                    {
                        string resName = Path.GetFileName(sPath);
                        string resFilePath = Path.Combine(resSrcDir ?? Path.GetDirectoryName(inputPath)!, resName);
                        using var rfs = File.OpenRead(resFilePath);
                        rfs.Position = sOff;
                        srcBytes = new byte[sSize];
                        rfs.ReadExactly(srcBytes);
                    }
                    else
                    {
                        srcBytes = bf["image data"].AsByteArray ?? [];
                    }

                    var (astcBytes, targetFmt) = codec.TranscodeTexture(texName, w, h, mips, srcFmt, cs, srcBytes);
                    texturesTranscoded++;
                    bf["m_TextureFormat"].AsInt = targetFmt;
                    bf["m_CompleteImageSize"].AsUInt = (uint)astcBytes.Length;

                    if (sSize > 0 && !string.IsNullOrEmpty(sPath))
                    {
                        string resName = Path.GetFileName(sPath);
                        if (!streamByResFile.TryGetValue(resName, out var map))
                        {
                            map = [];
                            streamByResFile[resName] = map;
                        }
                        map[asset.PathId] = (astcBytes, sOff, (uint)sSize, asset, afile, bf);
                    }
                    else
                    {
                        bf["image data"].AsByteArray = astcBytes;
                        asset.SetNewData(bf);
                    }
                }
            }

            foreach (var (resName, replacements) in streamByResFile)
            {
                string srcResPath = Path.Combine(resSrcDir ?? Path.GetDirectoryName(inputPath)!, resName);
                string dstResPath = Path.Combine(resOutDir ?? Path.GetDirectoryName(outputPath)!, resName);
                byte[] origRes = File.ReadAllBytes(srcResPath);
                byte[] outRes;

                bool allSameSize = replacements.Values.All(x => x.Bytes.Length == (int)x.OldSize);
                if (allSameSize)
                {
                    outRes = origRes;
                    foreach (var item in replacements.Values)
                    {
                        Buffer.BlockCopy(item.Bytes, 0, outRes, (int)item.OldOff, item.Bytes.Length);
                        item.Info.SetNewData(item.Bf);
                    }
                }
                else
                {
                    var dummyDirty = new HashSet<AssetsFileInstance>();
                    outRes = RebuildStreamResource(manager, [afile], resName, origRes, replacements, dummyDirty);
                }
                Directory.CreateDirectory(Path.GetDirectoryName(dstResPath)!);
                File.WriteAllBytes(dstResPath, outRes);
                resRebuilt++;
            }

            Directory.CreateDirectory(Path.GetDirectoryName(outputPath)!);
            string tmp = outputPath + ".tmp";
            using (var fs = File.Create(tmp))
            using (var writer = new AssetsFileWriter(fs))
            {
                afile.file.Write(writer);
            }
            manager.UnloadAll();
            if (File.Exists(outputPath)) File.Delete(outputPath);
            File.Move(tmp, outputPath);
            return new TranscodeStats(shadersStripped, shadersSkipped, texturesTranscoded, resRebuilt);
        }
        finally
        {
            manager.UnloadAll();
        }
    }

    static byte[] RebuildStreamResource(
        AssetsManager manager,
        IEnumerable<AssetsFileInstance> afiles,
        string resName,
        byte[] origRes,
        Dictionary<long, (byte[] Bytes, long OldOff, uint OldSize, AssetFileInfo Info, AssetsFileInstance Af, AssetTypeValueField Bf)> replacements,
        HashSet<AssetsFileInstance> dirtyAfiles)
    {
        var entries = new List<(bool Replaced, byte[]? NewBytes, long OldOff, uint OldSize, AssetFileInfo Info, AssetsFileInstance Af, AssetTypeValueField Bf)>();

        foreach (var af in afiles)
        {
            foreach (var info in af.file.AssetInfos)
            {
                if (info.TypeId is not ((int)AssetClassID.Texture2D or (int)AssetClassID.Mesh or (int)AssetClassID.AudioClip or (int)AssetClassID.VideoClip))
                    continue;

                if (replacements.TryGetValue(info.PathId, out var rep) && ReferenceEquals(rep.Af, af))
                {
                    entries.Add((true, rep.Bytes, rep.OldOff, rep.OldSize, rep.Info, af, rep.Bf));
                    continue;
                }

                var bf = manager.GetBaseField(af, info);
                var sd = bf?["m_StreamData"];
                if (sd == null || sd.IsDummy) continue;
                uint sz = sd["size"]?.AsUInt ?? 0;
                if (sz == 0) continue;
                string sp = sd["path"]?.AsString ?? "";
                if (!string.Equals(Path.GetFileName(sp), resName, StringComparison.Ordinal)) continue;
                long off = (long)sd["offset"].AsULong;
                entries.Add((false, null, off, sz, info, af, bf!));
            }
        }

        entries.Sort((a, b) => a.OldOff.CompareTo(b.OldOff));

        using var ms = new MemoryStream();
        foreach (var e in entries)
        {
            // 16-byte alignment padding
            long pos = ms.Position;
            long aligned = (pos + 15) & ~15L;
            for (long p = pos; p < aligned; p++) ms.WriteByte(0);
            long newOff = ms.Position;

            byte[] chunk = e.Replaced ? e.NewBytes! : origRes.AsSpan((int)e.OldOff, (int)e.OldSize).ToArray();
            ms.Write(chunk);

            var sd = e.Bf["m_StreamData"];
            sd["offset"].AsULong = (ulong)newOff;
            sd["size"].AsUInt = (uint)chunk.Length;
            e.Info.SetNewData(e.Bf);
            dirtyAfiles.Add(e.Af);
        }

        // Pad tail to 16-byte boundary like Unity
        long tailAligned = (ms.Position + 15) & ~15L;
        while (ms.Position < tailAligned) ms.WriteByte(0);
        return ms.ToArray();
    }

    public static void PatchGlobalGameManagers(string ggmPath, string unityVersion, int[] graphicsApis)
    {
        var manager = new AssetsManager();
        manager.LoadClassPackage(ClassDataPath);
        try
        {
            var afile = manager.LoadAssetsFile(ggmPath);
            manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
            afile.file.Metadata.UnityVersion = unityVersion;
            afile.file.Metadata.TargetPlatform = AndroidBuildTarget;

            var bsInfo = afile.file.GetAssetsOfType(AssetClassID.BuildSettings).FirstOrDefault()
                ?? throw new InvalidOperationException($"No BuildSettings asset in {ggmPath}");
            var bf = manager.GetBaseField(afile, bsInfo);
            bf["m_Version"].AsString = unityVersion;

            var arr = bf["m_GraphicsAPIs"]["Array"];
            arr.Children.Clear();
            foreach (int apiId in graphicsApis)
            {
                var el = ValueBuilder.DefaultValueFieldFromArrayTemplate(arr);
                el.AsInt = apiId;
                arr.Children.Add(el);
            }
            bsInfo.SetNewData(bf);

            string tmp = ggmPath + ".tmp";
            using (var fs = File.Create(tmp))
            using (var writer = new AssetsFileWriter(fs))
                afile.file.Write(writer);
            manager.UnloadAll();
            File.Delete(ggmPath);
            File.Move(tmp, ggmPath);
        }
        finally
        {
            manager.UnloadAll();
        }
    }

    public static bool InjectVideoDecodeAndroidShader(string builtinExtraDst, string ggmPath, string androidBuiltinExtraSrc)
    {
        const long VideoDecodeAndroidPathId = 16003;
        if (!File.Exists(androidBuiltinExtraSrc) || !File.Exists(builtinExtraDst) || !File.Exists(ggmPath))
            return false;

        bool injectedShader = false;
        var manager = new AssetsManager();
        manager.LoadClassPackage(ClassDataPath);
        try
        {
            var dstExtra = manager.LoadAssetsFile(builtinExtraDst);
            manager.LoadClassDatabaseFromPackage(dstExtra.file.Metadata.UnityVersion);
            if (dstExtra.file.GetAssetInfo(VideoDecodeAndroidPathId) == null)
            {
                var srcManager = new AssetsManager();
                srcManager.LoadClassPackage(ClassDataPath);
                try
                {
                    var srcExtra = srcManager.LoadAssetsFile(androidBuiltinExtraSrc);
                    srcManager.LoadClassDatabaseFromPackage(srcExtra.file.Metadata.UnityVersion);
                    var srcInfo = srcExtra.file.GetAssetInfo(VideoDecodeAndroidPathId);
                    if (srcInfo != null)
                    {
                        var srcBf = srcManager.GetBaseField(srcExtra, srcInfo);
                        if (srcBf != null)
                        {
                            StripToVulkanOnly(srcBf);
                            var newInfo = AssetFileInfo.Create(
                                dstExtra.file,
                                VideoDecodeAndroidPathId,
                                (int)AssetClassID.Shader,
                                manager.ClassDatabase,
                                false);
                            newInfo.SetNewData(srcBf);
                            dstExtra.file.Metadata.AddAssetInfo(newInfo);
                            var sorted = dstExtra.file.Metadata.AssetInfos.OrderBy(a => a.PathId).ToList();
                            dstExtra.file.Metadata.AssetInfos.Clear();
                            foreach (var item in sorted)
                                dstExtra.file.Metadata.AssetInfos.Add(item);

                            string tmp = builtinExtraDst + ".tmp";
                            using (var fs = File.Create(tmp))
                            using (var writer = new AssetsFileWriter(fs))
                                dstExtra.file.Write(writer);
                            manager.UnloadAll();
                            File.Delete(builtinExtraDst);
                            File.Move(tmp, builtinExtraDst);
                            injectedShader = true;
                        }
                    }
                }
                finally
                {
                    srcManager.UnloadAll();
                }
            }
            manager.UnloadAll();

            var ggm = manager.LoadAssetsFile(ggmPath);
            manager.LoadClassDatabaseFromPackage(ggm.file.Metadata.UnityVersion);
            int extraFileId = 0;
            for (int i = 0; i < ggm.file.Metadata.Externals.Count; i++)
            {
                if (ggm.file.Metadata.Externals[i].PathName.EndsWith("unity_builtin_extra", StringComparison.OrdinalIgnoreCase))
                {
                    extraFileId = i + 1;
                    break;
                }
            }
            if (extraFileId > 0)
            {
                var gsInfo = ggm.file.GetAssetsOfType(AssetClassID.GraphicsSettings).FirstOrDefault();
                if (gsInfo != null)
                {
                    var gsBf = manager.GetBaseField(ggm, gsInfo);
                    var arr = gsBf["m_AlwaysIncludedShaders"]["Array"];
                    bool exists = arr.Children.Any(el =>
                        el["m_FileID"].AsInt == extraFileId && el["m_PathID"].AsLong == VideoDecodeAndroidPathId);
                    if (!exists)
                    {
                        var el = ValueBuilder.DefaultValueFieldFromArrayTemplate(arr);
                        el["m_FileID"].AsInt = extraFileId;
                        el["m_PathID"].AsLong = VideoDecodeAndroidPathId;
                        arr.Children.Add(el);
                        gsInfo.SetNewData(gsBf);

                        string tmpGgm = ggmPath + ".tmp";
                        using (var fs = File.Create(tmpGgm))
                        using (var writer = new AssetsFileWriter(fs))
                            ggm.file.Write(writer);
                        manager.UnloadAll();
                        File.Delete(ggmPath);
                        File.Move(tmpGgm, ggmPath);
                        injectedShader = true;
                    }
                }
            }
            return injectedShader;
        }
        finally
        {
            manager.UnloadAll();
        }
    }

    public static void PatchCatalogPath(string inPath, string outPath, string newRoot)
    {
        const string Token = "{UnityEngine.AddressableAssets.Addressables.RuntimePath}";
        byte[] bytes = File.ReadAllBytes(inPath);
        byte[] tokenBytes = Encoding.ASCII.GetBytes(Token);

        var hits = new List<int>();
        for (int i = 0; i + tokenBytes.Length <= bytes.Length; i++)
        {
            if (bytes.AsSpan(i, tokenBytes.Length).SequenceEqual(tokenBytes))
                hits.Add(i);
        }
        if (hits.Count == 0)
            throw new InvalidOperationException($"Addressables RuntimePath token not found in {inPath}");

        string trimmed = newRoot.TrimEnd('/');
        byte[] rootBytes = Encoding.ASCII.GetBytes(trimmed);
        if (rootBytes.Length > tokenBytes.Length)
            throw new InvalidOperationException($"Content root '{trimmed}' is {rootBytes.Length}B > {tokenBytes.Length}B budget");

        var replacement = new byte[tokenBytes.Length];
        Array.Copy(rootBytes, replacement, rootBytes.Length);
        Array.Fill(replacement, (byte)'/', rootBytes.Length, replacement.Length - rootBytes.Length);

        foreach (int at in hits)
        {
            if (at >= 4)
            {
                int declared = BitConverter.ToInt32(bytes, at - 4);
                if (declared != tokenBytes.Length)
                    throw new InvalidOperationException($"Unexpected catalog string length {declared} at 0x{at:x}");
            }
            Array.Copy(replacement, 0, bytes, at, replacement.Length);
        }

        Directory.CreateDirectory(Path.GetDirectoryName(outPath)!);
        File.WriteAllBytes(outPath, bytes);
    }

    public static void UpdateBootConfig(string bootConfigPath)
    {
        var lines = File.Exists(bootConfigPath)
            ? File.ReadAllLines(bootConfigPath).ToList()
            : [];
        var filtered = lines.Where(l =>
            !l.StartsWith("scripting-backend=", StringComparison.Ordinal) &&
            !l.StartsWith("gc-max-time-slice=", StringComparison.Ordinal) &&
            !l.StartsWith("androidStartInFullscreen=", StringComparison.Ordinal) &&
            !l.StartsWith("androidRenderOutsideSafeArea=", StringComparison.Ordinal)).ToList();
        filtered.Add("scripting-backend=il2cpp");
        filtered.Add("gc-max-time-slice=3");
        filtered.Add("androidStartInFullscreen=1");
        filtered.Add("androidRenderOutsideSafeArea=1");
        File.WriteAllText(bootConfigPath, string.Join("\n", filtered) + "\n", new UTF8Encoding(false));
    }

    public static void RegisterPatchedAssemblies(
        string imgDir,
        IEnumerable<string> extraAssemblyDlls,
        string entryPointsJsonPath)
    {
        string saPath = Path.Combine(imgDir, "ScriptingAssemblies.json");
        if (File.Exists(saPath))
        {
            var root = JsonNode.Parse(File.ReadAllText(saPath))!.AsObject();
            var names = root["names"]!.AsArray();
            var types = root["types"]?.AsArray();
            var existing = new HashSet<string>(names.Select(n => n!.GetValue<string>()), StringComparer.Ordinal);
            foreach (var dllName in extraAssemblyDlls)
            {
                if (!existing.Add(dllName)) continue;
                names.Add(dllName);
                types?.Add(16);
            }
            File.WriteAllText(saPath, root.ToJsonString(), new UTF8Encoding(false));
        }

        string riPath = Path.Combine(imgDir, "RuntimeInitializeOnLoads.json");
        if (File.Exists(riPath) && File.Exists(entryPointsJsonPath))
        {
            var riRoot = JsonNode.Parse(File.ReadAllText(riPath))!.AsObject();
            var rows = riRoot["root"]!.AsArray();
            var epRoot = JsonNode.Parse(File.ReadAllText(entryPointsJsonPath))!.AsObject();
            var eps = epRoot["entryPoints"]!.AsArray();

            foreach (var epNode in eps)
            {
                var ep = epNode!.AsObject();
                string asmName = ep["assemblyName"]?.GetValue<string>() ?? "SilksongPatches";
                string ns = ep["nameSpace"]?.GetValue<string>() ?? "";
                string cls = ep["className"]!.GetValue<string>();
                string method = ep["methodName"]!.GetValue<string>();
                int loadType = ep["loadTypes"]!.GetValue<int>();

                bool dup = rows.Any(r =>
                {
                    var ro = r!.AsObject();
                    return ro["assemblyName"]?.GetValue<string>() == asmName &&
                           (ro["nameSpace"]?.GetValue<string>() ?? "") == ns &&
                           ro["className"]?.GetValue<string>() == cls &&
                           ro["methodName"]?.GetValue<string>() == method;
                });
                if (dup) continue;

                rows.Add(new JsonObject
                {
                    ["assemblyName"] = asmName,
                    ["nameSpace"] = ns,
                    ["className"] = cls,
                    ["methodName"] = method,
                    ["loadTypes"] = loadType,
                    ["isUnityClass"] = false,
                });
            }
            File.WriteAllText(riPath, riRoot.ToJsonString(), new UTF8Encoding(false));
        }
    }

    public static string ComputeUnityAppGuid(string globalMetadataPath)
    {
        byte[] sha;
        using (var fs = File.OpenRead(globalMetadataPath))
            sha = SHA256.HashData(fs);
        string seed = Convert.ToHexString(sha).ToLowerInvariant();
        string md5 = Convert.ToHexString(MD5.HashData(Encoding.ASCII.GetBytes(seed))).ToLowerInvariant();
        return $"{md5[..8]}-{md5[8..12]}-{md5[12..16]}-{md5[16..20]}-{md5[20..32]}";
    }
}
