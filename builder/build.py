#!/usr/bin/env python3
"""
Unified Silksong HarmonyOS 7 Route-B Build Orchestrator (Phase 2+).

Chains:
  1. Offline bundle ASTC_4x4 transcoding + Vulkan shader stripping (`AssetTranscoder`)
  2. Managed patch compile + Mono.Cecil weaving + IL2CPP AArch64 + patchelf relink (`build_il2cpp.py`)
  3. Player image staging + catalog.bin repointing + uncompressed `data.apk` packing
  4. Multi-HSP asset pack partitioning (`assets_pack_1..6`, hardlinked)
  5. DevEco `hvigorw` build & signing (`entry.hap` + `assets_pack_1..6.hsp`)
  6. Static ELF symbol closure verification against built native-shim `.so`s
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "builder"))

import build_il2cpp  # noqa: E402
import setup_tools  # noqa: E402
import stage_hsp_packs  # noqa: E402


def merge_entrypoints(base_json: Path, user_mods_dir: Path, out_json: Path) -> Path:
    """Merge built-in `patches/entrypoints.json` with any optional `mods/csharp/*entrypoints.json`."""
    base = json.loads(base_json.read_text(encoding="utf-8"))
    entries = list(base.get("entryPoints", []))
    extra_files = sorted(user_mods_dir.rglob("*entrypoints.json")) if user_mods_dir.is_dir() else []
    added = 0
    for ef in extra_files:
        data = json.loads(ef.read_text(encoding="utf-8"))
        for ep in data.get("entryPoints", []):
            entries.append(ep)
            added += 1
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps({"entryPoints": entries}, indent=2) + "\n", encoding="utf-8")
    if added > 0:
        print(f"[build] Merged {added} user C# mod entrypoint(s) from {len(extra_files)} file(s) -> {out_json}")
    return out_json


def build_asset_transcoder() -> Path:
    csproj = REPO_ROOT / "builder" / "asset_pipeline" / "AssetTranscoder" / "AssetTranscoder.csproj"
    dll = csproj.parent / "bin" / "Release" / "net10.0" / "AssetTranscoder.dll"
    subprocess.run(
        ["dotnet", "build", str(csproj), "-c", "Release", "--nologo", "-v", "minimal", "-nodeReuse:false", "-p:UseSharedCompilation=false"],
        check=True,
    )
    return dll


def pack_data_apk(player_img_dir: Path, out_apk: Path) -> None:
    out_apk.parent.mkdir(parents=True, exist_ok=True)
    tmp_apk = out_apk.with_suffix(".apk.tmp")
    count = 0
    with zipfile.ZipFile(tmp_apk, "w", compression=zipfile.ZIP_STORED) as zf:
        for p in sorted(player_img_dir.rglob("*")):
            if not p.is_file():
                continue
            arc = "assets/" + p.relative_to(player_img_dir).as_posix()
            zf.write(p, arc)
            count += 1
    if out_apk.exists():
        out_apk.unlink()
    tmp_apk.rename(out_apk)
    print(f"[build] Packed {count} files -> {out_apk} ({out_apk.stat().st_size / (1024*1024):.2f} MB)")


def main() -> int:
    parser = argparse.ArgumentParser(description="Unified Silksong HarmonyOS 7 Route-B builder.")
    parser.add_argument("--skip-bundles", action="store_true", help="Skip bundle ASTC transcoding")
    parser.add_argument("--skip-il2cpp", action="store_true", help="Skip Managed patch + IL2CPP compile")
    parser.add_argument("--skip-hsp-stage", action="store_true", help="Skip multi-HSP hardlink staging")
    parser.add_argument("--rebalance-hsp", action="store_true", help="Rebalance all HSP packs from scratch (ignores sticky assignment)")
    parser.add_argument("--only-entry", action="store_true", help="Assemble/deploy only entry.hap (skip assembleHsp)")
    parser.add_argument("--dirty-hsp", action="store_true", help="Deploy only dirty/changed HSP packs alongside entry.hap")
    parser.add_argument("--skip-hap", action="store_true", help="Skip hvigor build")
    parser.add_argument("--deploy", action="store_true", help="Install & launch via scripts/deploy_hdc.py after build")
    parser.add_argument("--clean", action="store_true", help="Clean hvigor build before assembling")
    parser.add_argument("--setup-tools", action="store_true", help="Auto-download astcenc (and DepotDownloader if --fetch-depot) when missing")
    parser.add_argument("--fetch-depot", action="store_true", help="Invoke builder/fetch_depot.py to download/update Linux Depot 1030303 first")
    parser.add_argument("--steam-user", help="Steam username for --fetch-depot")
    parser.add_argument("--steam-qr", action="store_true", help="Use Steam Mobile QR login for --fetch-depot")
    parser.add_argument("--depot-dir", type=Path, help="Optional output directory for --fetch-depot")
    parser.add_argument("--astcenc", type=Path, default=None, help="Explicit path to astcenc binary (auto-detected if omitted)")
    parser.add_argument("--catalog-root", default="/data/storage/el2/base/haps/entry/files/aa")
    parser.add_argument("--num-packs", type=int, default=6)
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    args = parser.parse_args()

    if args.fetch_depot:
        if args.setup_tools:
            setup_tools.ensure_depot_downloader()
        fd_cmd = [sys.executable, str(REPO_ROOT / "builder" / "fetch_depot.py")]
        if args.depot_dir:
            fd_cmd.extend(["--dir", str(args.depot_dir)])
        if args.steam_qr:
            fd_cmd.append("--qr")
        elif args.steam_user:
            fd_cmd.extend(["--username", args.steam_user])
        subprocess.run(fd_cmd, check=True)

    astcenc_path = args.astcenc or setup_tools.find_astcenc()
    if astcenc_path is None:
        if args.setup_tools:
            astcenc_path = setup_tools.ensure_astcenc()
        else:
            raise FileNotFoundError(
                "astcenc binary not found. Run `python builder/setup_tools.py --astcenc` "
                "or pass `--setup-tools` to auto-download."
            )

    env = build_il2cpp.resolve_env(build_il2cpp.load_dotenv(REPO_ROOT / ".env"))
    data_src = build_il2cpp.find_data_dir(env["game_dir"])
    transcoder_dll = build_asset_transcoder()
    cache_dir = REPO_ROOT / "build" / "asset_cache"

    if not args.skip_bundles:
        subprocess.run(
            [
                "dotnet", str(transcoder_dll), "process-bundles",
                "--aa-src", str(data_src / "StreamingAssets" / "aa"),
                "--aa-dst", str(REPO_ROOT / "build" / "staged_aa"),
                "--cache", str(cache_dir),
                "--astcenc", str(astcenc_path),
            ],
            check=True,
        )

    if not args.skip_il2cpp:
        il2cpp_cmd = [sys.executable, str(REPO_ROOT / "builder" / "build_il2cpp.py"), "--jobs", str(args.jobs)]
        if not args.skip_hap:
            il2cpp_cmd.append("--skip-verify")
        subprocess.run(il2cpp_cmd, check=True)

    android_res = (
        env["unity_dir"] / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Data" / "Resources" / "unity default resources"
    )
    merged_ep = merge_entrypoints(
        REPO_ROOT / "patches" / "entrypoints.json",
        REPO_ROOT / "mods" / "csharp",
        REPO_ROOT / "build" / "merged_entrypoints.json",
    )
    player_img = REPO_ROOT / "build" / "player_image"
    subprocess.run(
        [
            "dotnet", str(transcoder_dll), "build-player-image",
            "--data-src", str(data_src),
            "--android-res", str(android_res),
            "--il2cpp-data", str(REPO_ROOT / "build" / "il2cpp_data"),
            "--out-image", str(player_img / "bin" / "Data"),
            "--out-aa", str(player_img / "aa"),
            "--cache", str(cache_dir),
            "--astcenc", str(astcenc_path),
            "--catalog-root", args.catalog_root,
            "--entrypoints", str(merged_ep),
        ],
        check=True,
    )

    pack_data_apk(player_img, REPO_ROOT / "ohos-shell" / "entry" / "src" / "main" / "resources" / "resfile" / "data.apk")

    if not args.skip_hsp_stage:
        stage_hsp_packs.stage_packs(
            REPO_ROOT / "build" / "staged_aa",
            num_packs=args.num_packs,
            max_pack_mib=1792,
            rebalance=args.rebalance_hsp,
        )

    if not args.skip_hap:
        hap_cmd = [sys.executable, str(REPO_ROOT / "scripts" / "build_hap.py")]
        if args.clean:
            hap_cmd.append("--clean")
        if not args.only_entry:
            hap_cmd.append("--with-hsp")
        subprocess.run(hap_cmd, check=True)

        # Verify symbol closure against freshly compiled native-shim .so binaries
        libs_out = REPO_ROOT / "ohos-shell" / "entry" / "libs" / "arm64-v8a"
        build_il2cpp.verify_symbol_closure(env["ohos_sdk"], libs_out)

    if args.deploy:
        dep_cmd = [sys.executable, str(REPO_ROOT / "scripts" / "deploy_hdc.py")]
        if args.dirty_hsp and not args.only_entry:
            dep_cmd.append("--dirty-hsp")
        elif not args.only_entry:
            dep_cmd.append("--with-hsp")
        subprocess.run(dep_cmd, check=True)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
