#!/usr/bin/env python3
"""
Phase 0B.1 Game Inventory & HarmonyOS Single-HAP Size Limit Auditor.

Scans a legitimate Linux Hollow Knight: Silksong directory (`SILKSONG_LINUX_DIR`)
and outputs `docs/game-inventory.json`, including:
  - Exact Unity 6 version (globalgamemanagers header + BuildSettings)
  - Unity.InputSystem.dll version (UTF-16LE Assembly Version)
  - Managed/*.dll categorization & P/Invoke [DllImport] native symbol audit
  - Native Plugins/*.so inventory
  - Full Texture2D compression format distribution (BCn vs RGBA vs ASTC/ETC2)
  - Full Shader platform slice distribution (GLCore vs Vulkan SPIR-V, multi-chunk check)
  - Asset size breakdown & HarmonyOS 7 single `.hap` vs multi-HSP packaging verdict
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parent.parent
INSPECTOR_DIR = REPO_ROOT / "builder" / "asset_pipeline" / "AssetInspector"
DEFAULT_OUTPUT = REPO_ROOT / "docs" / "game-inventory.json"

# HarmonyOS / ZIP32 reference thresholds:
# - Standard ZIP32 max archive size is 4 GiB (4,294,967,295 bytes).
# - HarmonyOS AppGallery / app_packing_tool single-HAP limit is 2 GB (store) / 4 GB (ZIP32 hard ceiling).
ZIP32_LIMIT_BYTES = 4 * 1024 * 1024 * 1024 - 1
HAP_RECOMMENDED_MAX_BYTES = 2 * 1024 * 1024 * 1024


def load_dotenv(env_path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    if not env_path.is_file():
        return values
    for raw in env_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip().strip("'\"")
        if k:
            values[k] = v
    return values


def find_data_dir(game_dir: Path) -> Path:
    if (game_dir / "globalgamemanagers").is_file():
        return game_dir
    for child in sorted(game_dir.iterdir()):
        if child.is_dir() and (child / "globalgamemanagers").is_file():
            return child
    raise FileNotFoundError(f"No *_Data directory containing globalgamemanagers found under {game_dir}")


def read_ggm_header_version(ggm_path: Path) -> dict[str, Any]:
    data = ggm_path.read_bytes()[:128]
    if len(data) < 24:
        raise ValueError(f"globalgamemanagers too small ({len(data)} bytes)")
    fmt = struct.unpack(">I", data[8:12])[0]
    start = 48 if fmt >= 22 else 20
    end = data.find(b"\x00", start)
    version = data[start:end].decode("ascii", errors="replace") if end > start else ""
    target_platform = None
    if end > 0 and end + 5 <= len(data):
        target_platform = struct.unpack("<I", data[end + 1 : end + 5])[0]
    return {
        "serialized_format": fmt,
        "unity_version": version,
        "target_platform": target_platform,
    }


def read_assembly_version_utf16(dll_path: Path) -> str | None:
    if not dll_path.is_file():
        return None
    blob = dll_path.read_bytes()
    needle = "Assembly Version\x00".encode("utf-16-le")
    idx = blob.find(needle)
    if idx < 0:
        return None
    i = idx + len(needle)
    while i + 1 < len(blob) and blob[i] == 0 and blob[i + 1] == 0:
        i += 2
    chars: list[str] = []
    while i + 1 < len(blob) and len(chars) <= 32:
        code = blob[i] | (blob[i + 1] << 8)
        if code == 0:
            break
        chars.append(chr(code))
        i += 2
    val = "".join(chars)
    return val if re.fullmatch(r"\d+(\.\d+){1,3}", val) else None


def dir_size_and_count(root: Path, suffix: str | None = None) -> tuple[int, int]:
    if not root.exists():
        return 0, 0
    total = 0
    count = 0
    for dirpath, _, filenames in os.walk(root):
        for fn in filenames:
            if suffix and not fn.lower().endswith(suffix):
                continue
            p = Path(dirpath) / fn
            try:
                total += p.stat().st_size
                count += 1
            except OSError:
                pass
    return total, count


def classify_managed_dlls(managed_dir: Path) -> dict[str, Any]:
    all_dlls = sorted(p.name for p in managed_dir.glob("*.dll"))
    unity_engine: list[str] = []
    bcl_system: list[str] = []
    game_and_middleware: list[str] = []

    for name in all_dlls:
        if name.startswith("UnityEngine.") or name == "UnityEngine.dll":
            unity_engine.append(name)
        elif (
            name in ("mscorlib.dll", "netstandard.dll", "Mono.Security.dll")
            or name.startswith("System.")
            or name == "System.dll"
        ):
            bcl_system.append(name)
        else:
            game_and_middleware.append(name)

    return {
        "total_count": len(all_dlls),
        "bcl_system_count": len(bcl_system),
        "unity_engine_count": len(unity_engine),
        "game_and_middleware_count": len(game_and_middleware),
        "game_and_middleware": game_and_middleware,
        "all_dlls": all_dlls,
    }


def list_native_plugins(game_dir: Path, data_dir: Path) -> list[dict[str, Any]]:
    plugins: list[dict[str, Any]] = []
    # Top-level .so next to executable
    for p in sorted(game_dir.glob("*.so*")):
        if p.is_file():
            plugins.append({"path": p.name, "bytes": p.stat().st_size})
    plugins_dir = data_dir / "Plugins"
    if plugins_dir.is_dir():
        for p in sorted(plugins_dir.rglob("*")):
            if p.is_file():
                plugins.append(
                    {
                        "path": str(p.relative_to(data_dir)).replace("\\", "/"),
                        "bytes": p.stat().st_size,
                    }
                )
    return plugins


def run_asset_inspector(data_dir: Path) -> dict[str, Any]:
    csproj = INSPECTOR_DIR / "AssetInspector.csproj"
    if not csproj.is_file():
        raise FileNotFoundError(f"AssetInspector project missing: {csproj}")
    tpk = INSPECTOR_DIR / "classdata.tpk"
    if not tpk.is_file():
        raise FileNotFoundError(f"classdata.tpk missing: {tpk}")

    print("[inspect] Building AssetInspector (.NET)...", file=sys.stderr)
    build_cmd = [
        "dotnet",
        "build",
        str(csproj),
        "-c",
        "Release",
        "--nologo",
        "-v",
        "minimal",
        "-nodeReuse:false",
        "-p:UseSharedCompilation=false",
    ]
    b = subprocess.run(build_cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if b.returncode != 0:
        raise RuntimeError(f"AssetInspector build failed:\n{b.stdout}\n{b.stderr}")

    dll = INSPECTOR_DIR / "bin" / "Release" / "net10.0" / "AssetInspector.dll"
    print(f"[inspect] Scanning all assets, bundles, shaders, textures & P/Invokes under {data_dir}...", file=sys.stderr)
    r = subprocess.run(
        ["dotnet", str(dll), str(data_dir)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if r.returncode != 0:
        raise RuntimeError(f"AssetInspector execution failed (exit {r.returncode}):\n{r.stderr}")
    return json.loads(r.stdout)


def analyze_hap_packaging(data_dir: Path) -> dict[str, Any]:
    total_data_bytes, total_data_files = dir_size_and_count(data_dir)
    aa_dir = data_dir / "StreamingAssets" / "aa"
    aa_bytes, aa_files = dir_size_and_count(aa_dir)
    bundle_bytes, bundle_count = dir_size_and_count(aa_dir, ".bundle")
    managed_bytes, managed_count = dir_size_and_count(data_dir / "Managed")
    mono_bytes, _ = dir_size_and_count(data_dir / "MonoBleedingEdge")

    # Core player image excludes Managed/ (replaced by libil2cpp.so + global-metadata.dat),
    # MonoBleedingEdge/ (unused under IL2CPP), Plugins/ (x86_64), and StreamingAssets/aa/ (bundles)
    core_player_bytes = 0
    for p in data_dir.iterdir():
        if p.is_file():
            core_player_bytes += p.stat().st_size
    res_bytes, _ = dir_size_and_count(data_dir / "Resources")
    core_player_bytes += res_bytes

    # Estimated total resfile payload = core player image + Addressables bundles + catalog
    estimated_resfile_bytes = core_player_bytes + aa_bytes
    # Estimated native libs (libunity.so ~26MB + libil2cpp.so ~280-320MB + shims ~5MB)
    estimated_native_bytes = 350 * 1024 * 1024
    estimated_total_hap_bytes = estimated_resfile_bytes + estimated_native_bytes

    exceeds_zip32 = estimated_total_hap_bytes > ZIP32_LIMIT_BYTES
    exceeds_2gb = estimated_total_hap_bytes > HAP_RECOMMENDED_MAX_BYTES

    # Top subdirectories under StreamingAssets/aa
    aa_subdirs: list[dict[str, Any]] = []
    if aa_dir.is_dir():
        for sub in sorted(aa_dir.rglob("*")):
            if sub.is_dir() and sub.parent == aa_dir:
                b, c = dir_size_and_count(sub)
                aa_subdirs.append(
                    {
                        "name": sub.name,
                        "files": c,
                        "bytes": b,
                        "mb": round(b / (1024 * 1024), 2),
                    }
                )
        # Also check nested groups under StandaloneLinux64
        linux_aa = aa_dir / "StandaloneLinux64"
        linux_groups: list[dict[str, Any]] = []
        if linux_aa.is_dir():
            top_b = sum(f.stat().st_size for f in linux_aa.iterdir() if f.is_file())
            top_c = sum(1 for f in linux_aa.iterdir() if f.is_file())
            linux_groups.append({"group": "<root>", "files": top_c, "mb": round(top_b / (1024 * 1024), 2)})
            for sub in sorted(linux_aa.iterdir()):
                if sub.is_dir():
                    b, c = dir_size_and_count(sub)
                    linux_groups.append({"group": sub.name, "files": c, "mb": round(b / (1024 * 1024), 2)})
    else:
        linux_groups = []

    if exceeds_zip32:
        verdict = "EXCEEDS_ZIP32_4GB_REQUIRES_MULTI_HSP_OR_EXTERNAL_DEPLOY"
        hsp_count_2gb = (estimated_resfile_bytes + (1800 * 1024 * 1024 - 1)) // (1800 * 1024 * 1024)
        recommendation = (
            f"Estimated single-HAP payload is {estimated_total_hap_bytes / (1024**3):.2f} GiB "
            f"(Addressables bundles alone = {aa_bytes / (1024**3):.2f} GiB), which EXCEEDS the 4 GiB ZIP32/HAP ceiling. "
            f"Must either split Addressables into ~{hsp_count_2gb} asset HSPs (<=1.8 GiB each, installed together via "
            f"`hdc install entry.hap asset1.hsp ...`) OR test HarmonyOS 7 ZIP64 single-HAP support / `hdc file send`."
        )
    elif exceeds_2gb:
        verdict = "BETWEEN_2GB_AND_4GB_TEST_APP_PACKING_TOOL"
        recommendation = (
            f"Estimated single-HAP payload is {estimated_total_hap_bytes / (1024**3):.2f} GiB (between 2 GiB and 4 GiB). "
            "Test `app_packing_tool` & `hdc install` directly on MatePad Edge; prepare multi-HSP fallback if rejected."
        )
    else:
        verdict = "FITS_SINGLE_HAP"
        recommendation = "Fits comfortably within a single resfile .hap (<2 GiB)."

    return {
        "total_data_dir_files": total_data_files,
        "total_data_dir_gb": round(total_data_bytes / (1024**3), 3),
        "core_player_image_mb": round(core_player_bytes / (1024**2), 2),
        "managed_dir_files": managed_count,
        "managed_dir_mb": round(managed_bytes / (1024**2), 2),
        "mono_bleeding_edge_mb": round(mono_bytes / (1024**2), 2),
        "addressables_total_files": aa_files,
        "addressables_bundle_count": bundle_count,
        "addressables_total_bytes": aa_bytes,
        "addressables_total_gb": round(aa_bytes / (1024**3), 3),
        "addressables_bundles_gb": round(bundle_bytes / (1024**3), 3),
        "addressables_subdirs": aa_subdirs,
        "addressables_linux64_groups": linux_groups,
        "estimated_single_hap_gb": round(estimated_total_hap_bytes / (1024**3), 3),
        "exceeds_zip32_4gb": exceeds_zip32,
        "verdict": verdict,
        "recommendation": recommendation,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Inspect Linux Hollow Knight: Silksong depot for Phase 0B.1.")
    parser.add_argument("--game-dir", type=Path, help="Path to SILKSONG_LINUX_DIR (defaults to .env).")
    parser.add_argument("--out", type=Path, default=DEFAULT_OUTPUT, help=f"Output JSON path (default: {DEFAULT_OUTPUT}).")
    args = parser.parse_args()

    env_file = load_dotenv(REPO_ROOT / ".env")
    game_dir_str = str(args.game_dir) if args.game_dir else (os.environ.get("SILKSONG_LINUX_DIR") or env_file.get("SILKSONG_LINUX_DIR", ""))
    if not game_dir_str:
        print("[FAIL] SILKSONG_LINUX_DIR not set (pass --game-dir or set in .env).", file=sys.stderr)
        return 1

    game_dir = Path(game_dir_str).resolve()
    if not game_dir.is_dir():
        print(f"[FAIL] Game directory does not exist: {game_dir}", file=sys.stderr)
        return 1

    if (game_dir / "UnityPlayer.dll").is_file():
        print("[FAIL] Detected Windows build (UnityPlayer.dll). Only Linux Depot 1030303 is supported.", file=sys.stderr)
        return 1
    if not (game_dir / "UnityPlayer.so").is_file():
        print(f"[WARN] UnityPlayer.so not found directly in {game_dir}; proceeding with *_Data search.", file=sys.stderr)

    data_dir = find_data_dir(game_dir)
    ggm_header = read_ggm_header_version(data_dir / "globalgamemanagers")
    input_system_ver = read_assembly_version_utf16(data_dir / "Managed" / "Unity.InputSystem.dll")

    boot_cfg = (data_dir / "boot.config").read_text(encoding="utf-8", errors="replace").strip().splitlines() if (data_dir / "boot.config").is_file() else []
    app_info = (data_dir / "app.info").read_text(encoding="utf-8", errors="replace").strip().splitlines() if (data_dir / "app.info").is_file() else []

    managed_summary = classify_managed_dlls(data_dir / "Managed")
    native_plugins = list_native_plugins(game_dir, data_dir)
    hap_audit = analyze_hap_packaging(data_dir)
    deep_assets = run_asset_inspector(data_dir)

    inventory = {
        "schema_version": "1.0",
        "platform_detected": "StandaloneLinux64",
        "data_dir_name": data_dir.name,
        "app_info": app_info,
        "boot_config": boot_cfg,
        "unity": {
            "header_unity_version": ggm_header["unity_version"],
            "header_serialized_format": ggm_header["serialized_format"],
            "header_target_platform": ggm_header["target_platform"],
            "build_settings": deep_assets["build_settings"],
            "input_system_assembly_version": input_system_ver,
        },
        "managed_assemblies": managed_summary,
        "native_plugins": native_plugins,
        "pinvokes": deep_assets["pinvokes"],
        "textures": deep_assets["textures"],
        "shaders": deep_assets["shaders"],
        "bundle_stats": deep_assets["bundle_stats"],
        "hap_packaging_audit": hap_audit,
    }

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(inventory, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print("=" * 72)
    print(f"Game Inventory written to: {args.out}")
    print("=" * 72)
    print(f"Unity Version      : {ggm_header['unity_version']} (format {ggm_header['serialized_format']}, target {ggm_header['target_platform']})")
    print(f"InputSystem DLL    : {input_system_ver}")
    print(f"Managed DLLs       : {managed_summary['total_count']} total ({managed_summary['game_and_middleware_count']} game/middleware)")
    print(f"Native Plugins     : {len(native_plugins)} file(s) -> {[p['path'] for p in native_plugins]}")
    print(f"P/Invoke Modules   : {deep_assets['pinvokes']['module_count']} module(s)")
    print(f"Bundles Scanned    : {deep_assets['bundle_stats']['bundles_scanned']} / {deep_assets['bundle_stats']['total_bundles_found']} (failed: {deep_assets['bundle_stats']['bundles_failed']})")
    print(f"Textures           : {deep_assets['textures']['total_textures']} total | BCn: {deep_assets['textures']['bcn_texture_count']} ({deep_assets['textures']['bcn_total_mb']} MB)")
    for fmt in deep_assets["textures"]["by_format"][:8]:
        print(f"  - {fmt['format_name']:14s}: {fmt['count']:6d} textures | {fmt['total_mb']:8.2f} MB | max {fmt['max_width']}x{fmt['max_height']}")
    print(f"Shaders            : {deep_assets['shaders']['total_shaders']} total | mixes={deep_assets['shaders']['platform_mixes']} | multi_chunk={deep_assets['shaders']['multi_chunk_count']} | no_vulkan={deep_assets['shaders']['no_vulkan_count']}")
    print(f"Asset Size         : Data={hap_audit['total_data_dir_gb']} GiB | Addressables={hap_audit['addressables_total_gb']} GiB ({hap_audit['addressables_bundle_count']} bundles) | CoreImage={hap_audit['core_player_image_mb']} MB")
    print(f"HAP Packaging      : Est. single HAP = {hap_audit['estimated_single_hap_gb']} GiB -> {hap_audit['verdict']}")
    print(f"Recommendation     : {hap_audit['recommendation']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
