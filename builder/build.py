#!/usr/bin/env python3
"""
Unified Silksong HarmonyOS 7 Single-HAP Launcher + Remote Assets Build Orchestrator.

Chains:
  1. Offline bundle ASTC transcoding + LZ4 compression + Vulkan shader stripping (`AssetTranscoder`)
  2. Managed patch compile + Mono.Cecil weaving + IL2CPP AArch64 + patchelf relink (`build_il2cpp.py`)
  3. Player image staging + catalog.bin repointing + uncompressed `data.apk` packing
  4. Deterministic remote asset ZIP packaging (`<=490 MB` per pack) + baked `assets-manifest.json`
  5. DevEco `hvigorw` single-HAP build (`entry-default-unsigned.hap`, `< 2 GB`)
  6. Stage release artifacts into `dist/release/` + `SHA256SUMS.txt`
  7. Static ELF symbol closure verification against built native-shim `.so`s
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "builder"))

import build_il2cpp  # noqa: E402
import package_remote_assets  # noqa: E402
import setup_tools  # noqa: E402


def merge_entrypoints(
    base_json: Path,
    user_mods_dir: Path,
    out_json: Path,
    bepinex_enabled: bool = False,
) -> Path:
    """Merge built-in `patches/entrypoints.json`, optional `mods/csharp/*entrypoints.json`, and BepInEx Chainloader."""
    base = json.loads(base_json.read_text(encoding="utf-8"))
    entries = list(base.get("entryPoints", []))
    extra_files = sorted(user_mods_dir.rglob("*entrypoints.json")) if user_mods_dir.is_dir() else []
    added = 0
    for ef in extra_files:
        data = json.loads(ef.read_text(encoding="utf-8"))
        for ep in data.get("entryPoints", []):
            ep_copy = dict(ep)
            ep_copy.setdefault("assemblyName", "SilksongUserMods")
            entries.append(ep_copy)
            added += 1
    if bepinex_enabled:
        entries.append(
            {
                "assemblyName": "BepInEx",
                "nameSpace": "BepInEx.Bootstrap",
                "className": "Chainloader",
                "methodName": "Start",
                "loadTypes": 2,
            }
        )
        print("[build] Registered BepInEx.Bootstrap.Chainloader.Start (AfterAssembliesLoaded) in RuntimeInitializeOnLoads")
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps({"entryPoints": entries}, indent=2) + "\n", encoding="utf-8")
    if added > 0:
        print(f"[build] Merged {added} user C# mod entrypoint(s) from {len(extra_files)} file(s) -> {out_json}")
    return out_json


def collect_extra_assemblies(patched_dir: Path, woven_manifest: Path) -> tuple[list[str], bool]:
    extra: list[str] = ["SilksongIo.dll", "SilksongPatches.dll"]
    if (patched_dir / "SilksongUserMods.dll").is_file():
        extra.append("SilksongUserMods.dll")
    prebuilt_manifest = REPO_ROOT / "build" / "patch_work" / "user_prebuilt_dlls.txt"
    if prebuilt_manifest.is_file():
        for name in prebuilt_manifest.read_text(encoding="utf-8").splitlines():
            name = name.strip()
            if name and name not in extra and (patched_dir / name).is_file():
                extra.append(name)

    bepinex_enabled = False
    if woven_manifest.is_file():
        data = json.loads(woven_manifest.read_text(encoding="utf-8"))
        bepinex_enabled = bool(data.get("bepinex_enabled", False))
        for name in data.get("extra_assemblies", []):
            if name and name not in extra:
                extra.append(name)
    return extra, bepinex_enabled


def build_asset_transcoder() -> Path:
    csproj = REPO_ROOT / "builder" / "asset_pipeline" / "AssetTranscoder" / "AssetTranscoder.csproj"
    dll = csproj.parent / "bin" / "Release" / "net10.0" / "AssetTranscoder.dll"
    subprocess.run(
        ["dotnet", "build", str(csproj), "-c", "Release", "--nologo", "-v", "minimal", "-nodeReuse:false", "-p:UseSharedCompilation=false"],
        check=True,
    )
    return dll


def write_compiled_mods_manifest(
    woven_manifest: Path,
    user_csharp_dir: Path,
    out_path: Path,
) -> None:
    """Write compiled_mods.json into entry resfile so the in-game F10 Mods tab displays PC-woven mods."""
    bepinex_items: list[dict] = []
    if woven_manifest.is_file():
        data = json.loads(woven_manifest.read_text(encoding="utf-8"))
        if data.get("bepinex_enabled"):
            for p in data.get("plugins", []):
                status = str(p.get("Status", "Failed"))
                issues = [str(x) for x in (p.get("Issues") or [])]
                unresolved = any("which this build does not have" in x for x in issues)
                if status == "Failed" or unresolved:
                    continue
                asm = str(p.get("Assembly") or "")
                file_name = str(p.get("File") or (f"{asm}.dll" if asm else ""))
                bepinex_items.append(
                    {
                        "assembly": asm,
                        "file": file_name,
                        "name": str(p.get("Name") or asm or file_name),
                        "version": str(p.get("Version") or ""),
                        "guid": str(p.get("Guid") or ""),
                        "status": status,
                        "patched": int(p.get("Patched") or 0),
                        "issues": issues,
                    }
                )

    csharp_items: list[str] = []
    if user_csharp_dir.is_dir():
        for src in sorted(user_csharp_dir.rglob("*.cs")):
            csharp_items.append(src.relative_to(user_csharp_dir).as_posix())
        for dll in sorted(user_csharp_dir.glob("*.dll")):
            csharp_items.append(dll.name)

    payload = {
        "version": 1,
        "bepinex": bepinex_items,
        "csharp": csharp_items,
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(
        f"[build] Wrote compiled_mods.json -> {out_path} "
        f"(bepinex={len(bepinex_items)}, csharp={len(csharp_items)})"
    )


def detect_unity_version(data_src: Path) -> str:
    ggm = data_src / "globalgamemanagers"
    if not ggm.is_file():
        return ""
    raw = ggm.read_bytes()[:4096]
    import re
    m = re.search(rb"(\d{4}\.\d+\.\d+[a-z]\d+)", raw)
    return m.group(1).decode("ascii") if m else ""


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
    print(f"[build] Packed {count} files -> {out_apk} ({out_apk.stat().st_size / (1024*1024):.2f} MiB)")


def main() -> int:
    parser = argparse.ArgumentParser(description="Unified Silksong HarmonyOS 7 Single-HAP + Remote Assets builder.")
    parser.add_argument("--skip-bundles", action="store_true", help="Skip bundle ASTC transcoding")
    parser.add_argument("--skip-il2cpp", action="store_true", help="Skip Managed patch + IL2CPP compile")
    parser.add_argument("--skip-asset-packs", action="store_true", help="Skip remote asset ZIP packaging")
    parser.add_argument("--rebalance-packs", action="store_true", help="Ignore sticky pack assignment and rebalance remote ZIP packs")
    parser.add_argument("--skip-hap", action="store_true", help="Skip hvigor single-HAP build")
    parser.add_argument("--unsigned", action="store_true", help="Build unsigned HAP only (skip local signing injection)")
    parser.add_argument("--build-mode", default="release", choices=["debug", "release"], help="Hvigor buildMode (default: release)")
    parser.add_argument("--deploy", action="store_true", help="Install & launch via scripts/deploy_hdc.py after build")
    parser.add_argument("--clean", action="store_true", help="Clean hvigor build before assembling")
    parser.add_argument("--check-mods", action="store_true", help="Pre-check mods/bepinex/*.dll compatibility with ModWeaver and exit (~5s)")
    parser.add_argument("--no-bepinex-mods", action="store_true", help="Build clean without weaving mods/bepinex/*.dll")
    parser.add_argument("--strict-mods", action="store_true", help="Abort build before IL2CPP if any BepInEx mod fails weaving")
    parser.add_argument("--setup-tools", action="store_true", help="Auto-download astcenc (and DepotDownloader if --fetch-depot) when missing")
    parser.add_argument("--fetch-depot", action="store_true", help="Invoke builder/fetch_depot.py to download/update Linux Depot 1030303 first")
    parser.add_argument("--steam-user", help="Steam username for --fetch-depot")
    parser.add_argument("--steam-qr", action="store_true", help="Use Steam Mobile QR login for --fetch-depot")
    parser.add_argument("--depot-dir", type=Path, help="Optional output directory for --fetch-depot")
    parser.add_argument("--astcenc", type=Path, default=None, help="Explicit path to astcenc binary (auto-detected if omitted)")
    parser.add_argument("--astc-block", default="4x4", choices=["4x4", "5x5", "6x6", "8x8"], help="ASTC block size (default: 4x4 lossless-grade)")
    parser.add_argument("--astc-quality", default="medium", choices=["fast", "medium", "thorough"], help="astcenc quality preset")
    parser.add_argument("--bundle-compression", default="lz4", choices=["lz4", "none", "lzma"], help="UnityFS bundle compression (default: lz4)")
    parser.add_argument("--catalog-root", default="/data/storage/el2/base/haps/entry/files/aa")
    parser.add_argument("--max-pack-mb", type=int, default=490, help="Max remote asset ZIP size in MB (default: 490)")
    parser.add_argument("--release-tag", default=package_remote_assets.default_release_tag(), help="Release tag baked into assets-manifest.json mirror URLs")
    parser.add_argument("--release-dir", type=Path, default=package_remote_assets.DEFAULT_RELEASE_DIR, help="Output directory for unsigned HAP + remote asset ZIPs")
    parser.add_argument("--atomgit-repo", default=package_remote_assets.DEFAULT_ATOMGIT_REPO)
    parser.add_argument("--github-repo", default=package_remote_assets.DEFAULT_GITHUB_REPO)
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    args = parser.parse_args()

    if args.check_mods:
        proc = subprocess.run([sys.executable, str(REPO_ROOT / "builder" / "check_bepinex_mods.py")])
        return proc.returncode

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
    unity_ver = detect_unity_version(data_src)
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
                "--astc-block", args.astc_block,
                "--astc-quality", args.astc_quality,
                "--bundle-compression", args.bundle_compression,
            ],
            check=True,
        )

    if not args.skip_il2cpp:
        il2cpp_cmd = [sys.executable, str(REPO_ROOT / "builder" / "build_il2cpp.py"), "--jobs", str(args.jobs)]
        if args.no_bepinex_mods:
            il2cpp_cmd.append("--no-bepinex-mods")
        if args.strict_mods:
            il2cpp_cmd.append("--strict-mods")
        if not args.skip_hap:
            il2cpp_cmd.append("--skip-verify")
        subprocess.run(il2cpp_cmd, check=True)

    extra_assemblies, bepinex_enabled = collect_extra_assemblies(
        REPO_ROOT / "build" / "patched_assemblies",
        build_il2cpp.WOVEN_MODS_MANIFEST,
    )
    print(f"[build] Extra ScriptingAssemblies ({len(extra_assemblies)}): {', '.join(extra_assemblies)}")

    android_res = (
        env["unity_dir"] / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Data" / "Resources" / "unity default resources"
    )
    merged_ep = merge_entrypoints(
        REPO_ROOT / "patches" / "entrypoints.json",
        REPO_ROOT / "mods" / "csharp",
        REPO_ROOT / "build" / "merged_entrypoints.json",
        bepinex_enabled=bepinex_enabled,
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
            "--astc-block", args.astc_block,
            "--astc-quality", args.astc_quality,
            "--catalog-root", args.catalog_root,
            "--entrypoints", str(merged_ep),
            "--extra-assemblies", ",".join(extra_assemblies),
        ],
        check=True,
    )

    resfile_dir = REPO_ROOT / "ohos-shell" / "entry" / "src" / "main" / "resources" / "resfile"
    pack_data_apk(player_img, resfile_dir / "data.apk")
    write_compiled_mods_manifest(
        build_il2cpp.WOVEN_MODS_MANIFEST,
        REPO_ROOT / "mods" / "csharp",
        resfile_dir / "compiled_mods.json",
    )

    release_dir = args.release_dir.resolve()
    if not args.skip_asset_packs:
        package_remote_assets.package_remote_assets(
            aa_src=REPO_ROOT / "build" / "staged_aa",
            release_dir=release_dir,
            resfile_manifest_path=resfile_dir / "assets-manifest.json",
            release_tag=args.release_tag,
            max_pack_mb=args.max_pack_mb,
            rebalance=args.rebalance_packs,
            atomgit_repo=args.atomgit_repo,
            github_repo=args.github_repo,
            astc_block=args.astc_block,
            bundle_compression=args.bundle_compression,
            unity_version=unity_ver,
        )
    elif not (resfile_dir / "assets-manifest.json").is_file():
        release_manifest = release_dir / "assets-manifest.json"
        if release_manifest.is_file():
            shutil.copy2(release_manifest, resfile_dir / "assets-manifest.json")
            print(f"[build] Reused existing manifest -> {resfile_dir / 'assets-manifest.json'}")
        else:
            raise FileNotFoundError(
                "Missing assets-manifest.json in resfile/ and dist/release/. "
                "Re-run without --skip-asset-packs once to generate remote asset packs and manifest."
            )

    if not args.skip_hap:
        hap_cmd = [
            sys.executable,
            str(REPO_ROOT / "scripts" / "build_hap.py"),
            "--mode",
            args.build_mode,
        ]
        if args.clean:
            hap_cmd.append("--clean")
        if args.unsigned:
            hap_cmd.append("--unsigned")
        subprocess.run(hap_cmd, check=True)

        # Copy unsigned single launcher HAP into dist/release/ for upload to HAP Store / Releases
        unsigned_src = (
            REPO_ROOT / "ohos-shell" / "entry" / "build" / "default" / "outputs" / "default" / "entry-default-unsigned.hap"
        )
        if unsigned_src.is_file():
            release_dir.mkdir(parents=True, exist_ok=True)
            dst_hap = release_dir / "entry-default-unsigned.hap"
            shutil.copy2(unsigned_src, dst_hap)
            print(
                f"[build] Staged unsigned single HAP -> {dst_hap} "
                f"({dst_hap.stat().st_size / (1024*1024):.2f} MiB)"
            )
            package_remote_assets.write_release_checksums(release_dir)

        # Verify symbol closure against freshly compiled native-shim .so binaries
        libs_out = REPO_ROOT / "ohos-shell" / "entry" / "libs" / "arm64-v8a"
        build_il2cpp.verify_symbol_closure(env["ohos_sdk"], libs_out)

    if args.deploy:
        dep_cmd = [sys.executable, str(REPO_ROOT / "scripts" / "deploy_hdc.py")]
        subprocess.run(dep_cmd, check=True)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
