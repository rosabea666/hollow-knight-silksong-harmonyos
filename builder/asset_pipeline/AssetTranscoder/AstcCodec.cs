using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using BCnEncoder.Decoder;
using BCnEncoder.Shared;
using Texture2DDecoder;

namespace AssetTranscoder;

internal sealed record AstcBlockSpec(string Name, int BlockW, int BlockH, int UnityTextureFormat);

internal sealed class AstcOverrideRule
{
    public required Regex Pattern { get; init; }
    public required AstcBlockSpec Block { get; init; }
}

internal sealed class AstcCodec
{
    public static readonly IReadOnlyDictionary<string, AstcBlockSpec> BlockSpecs =
        new Dictionary<string, AstcBlockSpec>(StringComparer.OrdinalIgnoreCase)
        {
            ["4x4"] = new("4x4", 4, 4, 48),
            ["5x5"] = new("5x5", 5, 5, 49),
            ["6x6"] = new("6x6", 6, 6, 50),
            ["8x8"] = new("8x8", 8, 8, 51),
            ["10x10"] = new("10x10", 10, 10, 52),
            ["12x12"] = new("12x12", 12, 12, 53),
        };

    public static readonly HashSet<int> BcnFormats = [10, 12, 24, 25, 26, 27, 28, 29];

    readonly string _astcencExe;
    readonly string _texCacheDir;
    readonly string _tmpDir;
    readonly AstcBlockSpec _defaultBlock;
    readonly string _qualityFlag;
    readonly List<AstcOverrideRule> _overrides;
    readonly ConcurrentDictionary<string, object> _inFlightLocks = new(StringComparer.Ordinal);

    public long CacheHits => Interlocked.Read(ref _cacheHits);
    public long CacheMisses => Interlocked.Read(ref _cacheMisses);
    long _cacheHits;
    long _cacheMisses;

    public AstcCodec(
        string astcencExe,
        string cacheDir,
        string defaultBlock = "4x4",
        string quality = "medium",
        string? overridesJsonPath = null)
    {
        if (!File.Exists(astcencExe))
            throw new FileNotFoundException($"astcenc executable not found: {astcencExe}");
        if (!BlockSpecs.TryGetValue(defaultBlock, out var spec))
            throw new ArgumentException($"Unsupported ASTC block '{defaultBlock}'. Expected 4x4, 5x5, 6x6, 8x8, 10x10, 12x12.");

        _astcencExe = Path.GetFullPath(astcencExe);
        _texCacheDir = Path.Combine(Path.GetFullPath(cacheDir), "tex");
        _tmpDir = Path.Combine(Path.GetFullPath(cacheDir), "tmp");
        Directory.CreateDirectory(_texCacheDir);
        Directory.CreateDirectory(_tmpDir);

        _defaultBlock = spec;
        _qualityFlag = NormalizeQuality(quality);
        _overrides = LoadOverrides(overridesJsonPath);
    }

    public AstcBlockSpec ResolveBlockForTexture(string textureName)
    {
        foreach (var rule in _overrides)
        {
            if (rule.Pattern.IsMatch(textureName))
                return rule.Block;
        }
        return _defaultBlock;
    }

    public static bool IsBcnFormat(int unityFmt) => BcnFormats.Contains(unityFmt);

    public (byte[] AstcData, int TargetFormat) TranscodeTexture(
        string name,
        int width,
        int height,
        int mipCount,
        int srcFormat,
        int colorSpace,
        byte[] srcBytes)
    {
        if (width <= 0 || height <= 0)
            throw new InvalidOperationException($"Texture '{name}' has invalid dimensions {width}x{height}");
        mipCount = Math.Max(1, mipCount);
        var block = ResolveBlockForTexture(name);

        string cacheKey = ComputeCacheKey(width, height, mipCount, srcFormat, colorSpace, block, _qualityFlag, srcBytes);
        string subDir = Path.Combine(_texCacheDir, cacheKey[..2]);
        string cacheFile = Path.Combine(subDir, cacheKey + ".astcbin");

        if (TryReadValidCache(cacheFile, width, height, mipCount, block, out var cached))
        {
            Interlocked.Increment(ref _cacheHits);
            return (cached, block.UnityTextureFormat);
        }

        // Deduplicate concurrent transcodes of identical texture hashes
        var gate = _inFlightLocks.GetOrAdd(cacheKey, _ => new object());
        lock (gate)
        {
            if (TryReadValidCache(cacheFile, width, height, mipCount, block, out cached))
            {
                Interlocked.Increment(ref _cacheHits);
                return (cached, block.UnityTextureFormat);
            }

            Interlocked.Increment(ref _cacheMisses);
            byte[] encoded = EncodeAllMips(name, width, height, mipCount, srcFormat, colorSpace, block, srcBytes);

            Directory.CreateDirectory(subDir);
            string tmpOut = Path.Combine(subDir, $"{cacheKey}.{Environment.CurrentManagedThreadId}.tmp");
            File.WriteAllBytes(tmpOut, encoded);
            File.Move(tmpOut, cacheFile, overwrite: true);
            return (encoded, block.UnityTextureFormat);
        }
    }

    byte[] EncodeAllMips(
        string name,
        int width,
        int height,
        int mipCount,
        int srcFormat,
        int colorSpace,
        AstcBlockSpec block,
        byte[] srcBytes)
    {
        byte[] rawBcn = srcBytes;
        int effectiveFmt = srcFormat;
        if (srcFormat == 28 || srcFormat == 29)
        {
            rawBcn = TextureDecoder.UnpackUnityCrunch(srcBytes)
                ?? throw new InvalidOperationException($"UnpackUnityCrunch returned null for '{name}' (fmt={srcFormat})");
            effectiveFmt = srcFormat == 28 ? 10 : 12;
        }

        var decoder = new BcDecoder();
        CompressionFormat bcnFmt = effectiveFmt switch
        {
            10 => CompressionFormat.Bc1,
            12 => CompressionFormat.Bc3,
            24 => CompressionFormat.Bc6U,
            25 => CompressionFormat.Bc7,
            26 => CompressionFormat.Bc4,
            27 => CompressionFormat.Bc5,
            _ => throw new NotSupportedException($"Unsupported BCn TextureFormat {srcFormat} on '{name}'"),
        };

        int expectedTotalAstc = ComputeTotalAstcBytes(width, height, mipCount, block);
        var result = new byte[expectedTotalAstc];
        int srcOffset = 0;
        int dstOffset = 0;

        for (int mip = 0; mip < mipCount; mip++)
        {
            int mw = Math.Max(1, width >> mip);
            int mh = Math.Max(1, height >> mip);
            int srcMipBytes = ComputeBcnMipBytes(mw, mh, effectiveFmt);
            if (srcOffset + srcMipBytes > rawBcn.Length)
            {
                throw new InvalidOperationException(
                    $"Texture '{name}' mip {mip} ({mw}x{mh}, fmt={effectiveFmt}) needs {srcOffset + srcMipBytes}B, got {rawBcn.Length}B");
            }

            ReadOnlySpan<byte> mipSlice = rawBcn.AsSpan(srcOffset, srcMipBytes);
            srcOffset += srcMipBytes;

            // BCnEncoder handles non-4-aligned small mips (e.g. 2x1, 1x1) safely when passed mw, mh
            ColorRgba32[] pixels = decoder.DecodeRaw(mipSlice.ToArray(), mw, mh, bcnFmt);
            byte[] rgbaBytes = MemoryMarshal.AsBytes(pixels.AsSpan()).ToArray();

            byte[] mipAstc = CompressRgbaToAstc(mw, mh, colorSpace, block, rgbaBytes);
            int expectedMipAstc = ComputeAstcMipBytes(mw, mh, block);
            if (mipAstc.Length != expectedMipAstc)
            {
                throw new InvalidOperationException(
                    $"ASTC size mismatch on '{name}' mip {mip} ({mw}x{mh}, {block.Name}): got {mipAstc.Length}, expected {expectedMipAstc}");
            }

            Buffer.BlockCopy(mipAstc, 0, result, dstOffset, mipAstc.Length);
            dstOffset += mipAstc.Length;
        }

        return result;
    }

    byte[] CompressRgbaToAstc(int width, int height, int colorSpace, AstcBlockSpec block, byte[] rgbaBytes)
    {
        string stem = $"{Environment.CurrentManagedThreadId}_{Guid.NewGuid():N}";
        string inDds = Path.Combine(_tmpDir, stem + ".dds");
        string outAstc = Path.Combine(_tmpDir, stem + ".astc");
        try
        {
            WriteUncompressedRgbaDds(inDds, width, height, rgbaBytes);

            string colorFlag = colorSpace == 1 ? "-cs" : "-cl";
            int threads = (long)width * height >= 4096L * 4096L ? 4 : 1;

            var psi = new ProcessStartInfo
            {
                FileName = _astcencExe,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
            };
            psi.ArgumentList.Add(colorFlag);
            psi.ArgumentList.Add(inDds);
            psi.ArgumentList.Add(outAstc);
            psi.ArgumentList.Add(block.Name);
            psi.ArgumentList.Add(_qualityFlag);
            psi.ArgumentList.Add("-j");
            psi.ArgumentList.Add(threads.ToString());
            psi.ArgumentList.Add("-silent");

            using var proc = Process.Start(psi) ?? throw new InvalidOperationException("Failed to start astcenc");
            string stderr = proc.StandardError.ReadToEnd();
            string stdout = proc.StandardOutput.ReadToEnd();
            proc.WaitForExit();
            if (proc.ExitCode != 0 || !File.Exists(outAstc))
            {
                throw new InvalidOperationException(
                    $"astcenc failed (exit {proc.ExitCode}) on {width}x{height}: {stderr} {stdout}".Trim());
            }

            byte[] astcFile = File.ReadAllBytes(outAstc);
            if (astcFile.Length < 16 || astcFile[0] != 0x13 || astcFile[1] != 0xAB || astcFile[2] != 0xA1 || astcFile[3] != 0x5C)
                throw new InvalidOperationException($"Invalid .astc header generated for {width}x{height}");

            int payloadLen = astcFile.Length - 16;
            var payload = new byte[payloadLen];
            Buffer.BlockCopy(astcFile, 16, payload, 0, payloadLen);
            return payload;
        }
        finally
        {
            TryDelete(inDds);
            TryDelete(outAstc);
        }
    }

    static void WriteUncompressedRgbaDds(string path, int width, int height, byte[] rgba)
    {
        if (rgba.Length != width * height * 4)
            throw new ArgumentException($"RGBA length {rgba.Length} != {width}*{height}*4");

        var header = new byte[128];
        var s = header.AsSpan();
        // "DDS "
        s[0] = (byte)'D'; s[1] = (byte)'D'; s[2] = (byte)'S'; s[3] = (byte)' ';
        BinaryPrimitives.WriteUInt32LittleEndian(s[4..], 124); // dwSize
        BinaryPrimitives.WriteUInt32LittleEndian(s[8..], 0x1 | 0x2 | 0x4 | 0x1000 | 0x8); // CAPS|HEIGHT|WIDTH|PIXELFORMAT|PITCH
        BinaryPrimitives.WriteUInt32LittleEndian(s[12..], (uint)height);
        BinaryPrimitives.WriteUInt32LittleEndian(s[16..], (uint)width);
        BinaryPrimitives.WriteUInt32LittleEndian(s[20..], (uint)(width * 4));
        // DDS_PIXELFORMAT at offset 76
        BinaryPrimitives.WriteUInt32LittleEndian(s[76..], 32); // dwSize
        BinaryPrimitives.WriteUInt32LittleEndian(s[80..], 0x41); // DDPF_RGB | DDPF_ALPHAPIXELS
        BinaryPrimitives.WriteUInt32LittleEndian(s[88..], 32); // dwRGBBitCount
        BinaryPrimitives.WriteUInt32LittleEndian(s[92..], 0x000000FFu); // R
        BinaryPrimitives.WriteUInt32LittleEndian(s[96..], 0x0000FF00u); // G
        BinaryPrimitives.WriteUInt32LittleEndian(s[100..], 0x00FF0000u); // B
        BinaryPrimitives.WriteUInt32LittleEndian(s[104..], 0xFF000000u); // A
        BinaryPrimitives.WriteUInt32LittleEndian(s[108..], 0x1000); // DDSCAPS_TEXTURE

        using var fs = File.Create(path);
        fs.Write(header);
        fs.Write(rgba);
    }

    static bool TryReadValidCache(string cacheFile, int width, int height, int mipCount, AstcBlockSpec block, out byte[] data)
    {
        data = [];
        if (!File.Exists(cacheFile)) return false;
        int expected = ComputeTotalAstcBytes(width, height, mipCount, block);
        var fi = new FileInfo(cacheFile);
        if (fi.Length != expected) return false;
        data = File.ReadAllBytes(cacheFile);
        return data.Length == expected;
    }

    public static int ComputeBcnMipBytes(int w, int h, int fmt)
    {
        int bw = (w + 3) / 4;
        int bh = (h + 3) / 4;
        int bytesPerBlock = fmt is 10 or 26 ? 8 : 16;
        return bw * bh * bytesPerBlock;
    }

    public static int ComputeAstcMipBytes(int w, int h, AstcBlockSpec block)
    {
        int bx = (w + block.BlockW - 1) / block.BlockW;
        int by = (h + block.BlockH - 1) / block.BlockH;
        return bx * by * 16;
    }

    public static int ComputeTotalAstcBytes(int width, int height, int mipCount, AstcBlockSpec block)
    {
        int total = 0;
        for (int m = 0; m < mipCount; m++)
        {
            int mw = Math.Max(1, width >> m);
            int mh = Math.Max(1, height >> m);
            total += ComputeAstcMipBytes(mw, mh, block);
        }
        return total;
    }

    static string ComputeCacheKey(
        int width,
        int height,
        int mipCount,
        int srcFormat,
        int colorSpace,
        AstcBlockSpec block,
        string qualityFlag,
        byte[] srcBytes)
    {
        byte[] dataHash = SHA256.HashData(srcBytes);
        string meta = $"v1|{width}x{height}|m={mipCount}|sf={srcFormat}|cs={colorSpace}|blk={block.Name}|q={qualityFlag}|h={Convert.ToHexString(dataHash)}";
        return Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(meta))).ToLowerInvariant();
    }

    static string NormalizeQuality(string q) => q.Trim().ToLowerInvariant() switch
    {
        "fastest" => "-fastest",
        "fast" => "-fast",
        "medium" => "-medium",
        "thorough" => "-thorough",
        _ => throw new ArgumentException($"Unsupported ASTC quality '{q}'. Expected fastest|fast|medium|thorough."),
    };

    static List<AstcOverrideRule> LoadOverrides(string? path)
    {
        var rules = new List<AstcOverrideRule>();
        if (string.IsNullOrWhiteSpace(path)) return rules;
        if (!File.Exists(path))
            throw new FileNotFoundException($"ASTC overrides file not found: {path}");

        var dict = JsonSerializer.Deserialize<Dictionary<string, string>>(File.ReadAllText(path)) ?? [];
        foreach (var (pattern, blkName) in dict)
        {
            if (!BlockSpecs.TryGetValue(blkName, out var spec))
                throw new ArgumentException($"Unsupported override ASTC block '{blkName}' for pattern '{pattern}'");
            rules.Add(new AstcOverrideRule
            {
                Pattern = new Regex(pattern, RegexOptions.IgnoreCase | RegexOptions.Compiled),
                Block = spec,
            });
        }
        return rules;
    }

    static void TryDelete(string path)
    {
        try { if (File.Exists(path)) File.Delete(path); } catch { }
    }
}
