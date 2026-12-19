#!/usr/bin/env python3
"""
Deploy signed HarmonyOS 7 .hap (and optional asset .hsp packages) to MatePad Edge
via `hdc install -r` and launch `GameAbility` via `aa start`.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_HAP = REPO_ROOT / "ohos-shell" / "entry" / "build" / "default" / "outputs" / "default" / "entry-default-signed.hap"
DEFAULT_BUNDLE = "com.silksong.harmonyos"
DEFAULT_ABILITY = "GameAbility"


def load_dotenv(env_path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    if not env_path.is_file():
        return values
    for raw in env_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        values[k.strip()] = v.strip().strip("'\"")
    return values


def find_hdc(env_file: dict[str, str]) -> Path:
    exe_name = "hdc.exe" if platform.system() == "Windows" else "hdc"
    ohos_sdk = env_file.get("OHOS_SDK_HOME") or os.environ.get("OHOS_SDK_HOME")
    studio = env_file.get("DEVECO_STUDIO_HOME") or os.environ.get("DEVECO_STUDIO_HOME") or r"C:\Program Files\Huawei\DevEco Studio"
    candidates = []
    if ohos_sdk:
        candidates.append(Path(ohos_sdk) / "toolchains" / exe_name)
    candidates.append(Path(studio) / "sdk" / "default" / "openharmony" / "toolchains" / exe_name)
    for c in candidates:
        if c.is_file():
            return c
    hit = shutil.which(exe_name)
    if hit:
        return Path(hit)
    raise FileNotFoundError("hdc executable not found; check OHOS_SDK_HOME / DEVECO_STUDIO_HOME in .env")


def resolve_target(hdc: Path, explicit: str | None, env_file: dict[str, str]) -> str | None:
    if explicit:
        return explicit
    env_t = os.environ.get("HDC_TARGET_ID") or env_file.get("HDC_TARGET_ID")
    if env_t:
        return env_t
    out = subprocess.check_output([str(hdc), "list", "targets"], text=True, encoding="utf-8", errors="replace")
    targets = [l.strip() for l in out.splitlines() if l.strip() and l.strip().lower() != "[empty]"]
    return targets[0] if targets else None


def main() -> int:
    parser = argparse.ArgumentParser(description="Install signed .hap and launch GameAbility on MatePad Edge.")
    parser.add_argument("--hap", type=Path, default=DEFAULT_HAP, help=f"Signed .hap path (default: {DEFAULT_HAP})")
    parser.add_argument("--hsp", type=Path, action="append", default=[], help="Additional .hsp asset package(s)")
    parser.add_argument("--with-hsp", action="store_true", help="Auto-discover signed assets_pack_*.hsp packages")
    parser.add_argument("--dirty-hsp", action="store_true", help="Only install HSP packs marked dirty in build/staged_aa_manifest.json")
    parser.add_argument("--bundle", default=DEFAULT_BUNDLE, help=f"Bundle name (default: {DEFAULT_BUNDLE})")
    parser.add_argument("--ability", default=DEFAULT_ABILITY, help=f"Ability name (default: {DEFAULT_ABILITY})")
    parser.add_argument("--target", help="Explicit hdc target ID")
    parser.add_argument("--no-install", action="store_true", help="Skip `hdc install` and only launch GameAbility")
    parser.add_argument("--no-launch", action="store_true", help="Install only without starting GameAbility")
    parser.add_argument("--clear-log", action="store_true", help="Run `hilog -r` before launching")
    args = parser.parse_args()

    env_file = load_dotenv(REPO_ROOT / ".env")
    hdc = find_hdc(env_file)
    target = resolve_target(hdc, args.target, env_file)
    if not target:
        print("[deploy_hdc] FAIL: No HarmonyOS device connected (`hdc list targets` is empty).", file=sys.stderr)
        return 1

    base = [str(hdc), "-t", target]

    # Stop any running instance cleanly before reinstall/relaunch
    subprocess.run([*base, "shell", "aa", "force-stop", args.bundle], capture_output=True)

    if not args.no_install:
        if not args.hap.is_file():
            print(f"[deploy_hdc] FAIL: HAP not found at {args.hap}. Run `python scripts/build_hap.py` first.", file=sys.stderr)
            return 1
        hsp_list = list(args.hsp)
        if args.with_hsp or args.dirty_hsp:
            dirty_set: set[str] | None = None
            if args.dirty_hsp and not args.with_hsp:
                manifest_path = REPO_ROOT / "build" / "staged_aa_manifest.json"
                if manifest_path.is_file():
                    mdata = json.loads(manifest_path.read_text(encoding="utf-8"))
                    dirty_set = set(mdata.get("dirtyPacks", []))
                    print(f"[deploy_hdc] Dirty HSP filter: {sorted(dirty_set) if dirty_set else 'NONE (entry-only deploy)'}")
                else:
                    dirty_set = set()
            discovered = sorted((REPO_ROOT / "ohos-shell").glob("assets_pack_*/build/default/outputs/default/*-signed.hsp"))
            if not discovered and args.with_hsp:
                print("[deploy] WARNING: --with-hsp requested but no signed assets_pack_*.hsp found", file=sys.stderr)
            for p in discovered:
                mod_name = p.parents[4].name
                if dirty_set is not None and mod_name not in dirty_set:
                    continue
                if p not in hsp_list:
                    hsp_list.append(p)
        install_pkgs = [str(args.hap), *[str(h) for h in hsp_list]]
        print(f"[deploy_hdc] Installing onto {target}: {', '.join(Path(p).name for p in install_pkgs)}")
        proc = subprocess.run([*base, "install", "-r", *install_pkgs], capture_output=True, text=True, encoding="utf-8", errors="replace")
        if proc.stdout:
            print(proc.stdout.strip())
        if proc.stderr:
            print(proc.stderr.strip(), file=sys.stderr)
        combined = f"{proc.stdout}\n{proc.stderr}".lower()
        if proc.returncode != 0 or "msg:error" in combined or "failed to install" in combined:
            print("[deploy_hdc] FAIL: hdc install failed.", file=sys.stderr)
            return proc.returncode or 1

    if args.clear_log:
        subprocess.run([*base, "shell", "hilog", "-r"], capture_output=True)

    if not args.no_launch:
        print(f"[deploy_hdc] Launching {args.bundle}/{args.ability}...")
        launch = subprocess.run(
            [*base, "shell", "aa", "start", "-a", args.ability, "-b", args.bundle],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        if launch.stdout:
            print(launch.stdout.strip())
        if launch.stderr:
            print(launch.stderr.strip(), file=sys.stderr)
        combined = f"{launch.stdout}\n{launch.stderr}"
        if launch.returncode != 0 or "error:" in combined.lower() or "failed to start" in combined.lower():
            if "10106102" in combined or "screen is locked" in combined.lower():
                print("[deploy_hdc] HINT: Device screen is locked. Please unlock MatePad Edge and retry.", file=sys.stderr)
            return launch.returncode or 1

    print("[deploy_hdc] OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
