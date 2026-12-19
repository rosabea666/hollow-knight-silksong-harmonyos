#!/usr/bin/env python3
"""
Automatic open-source toolchain fetcher for Clean-Room builders:
  1. ARM `astc-encoder` (`astcenc-avx2.exe` / `astcenc-sse4.1.exe` / `astcenc`)
     -> extracted to gitignored `build/tools/astcenc/`
  2. SteamRE `DepotDownloader`
     -> extracted to gitignored `.cache/DepotDownloader/`

Pure Python 3 stdlib (no pip dependencies).
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import stat
import sys
import urllib.request
import zipfile
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
ASTCENC_DIR = REPO_ROOT / "build" / "tools" / "astcenc"
DEPOT_DL_DIR = REPO_ROOT / ".cache" / "DepotDownloader"

ASTCENC_API = "https://api.github.com/repos/ARM-software/astc-encoder/releases/latest"
DEPOT_DL_API = "https://api.github.com/repos/SteamRE/DepotDownloader/releases/latest"


def _http_get_json(url: str) -> dict[str, Any]:
    req = urllib.request.Request(
        url,
        headers={
            "User-Agent": "silksong-harmonyos-builder/1.0",
            "Accept": "application/vnd.github+json",
        },
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.loads(resp.read().decode("utf-8"))


def _download_file(url: str, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.with_suffix(dst.suffix + ".tmp")
    req = urllib.request.Request(url, headers={"User-Agent": "silksong-harmonyos-builder/1.0"})
    print(f"[setup_tools] Downloading {url} ...")
    with urllib.request.urlopen(req, timeout=120) as resp, open(tmp, "wb") as fh:
        total = int(resp.headers.get("Content-Length") or 0)
        done = 0
        while True:
            chunk = resp.read(256 * 1024)
            if not chunk:
                break
            fh.write(chunk)
            done += len(chunk)
            if total > 0:
                pct = done * 100.0 / total
                print(f"\r[setup_tools]   {done / (1024*1024):.1f} / {total / (1024*1024):.1f} MB ({pct:.0f}%)", end="", flush=True)
    if total > 0:
        print()
    if dst.exists():
        dst.unlink()
    tmp.rename(dst)


def find_astcenc() -> Path | None:
    sys_name = platform.system()
    if sys_name == "Windows":
        names = ["astcenc-avx2.exe", "astcenc-sse4.1.exe", "astcenc-sse2.exe", "astcenc.exe"]
    else:
        names = ["astcenc-avx2", "astcenc-sse4.1", "astcenc-neon", "astcenc"]
    for n in names:
        for hit in ASTCENC_DIR.rglob(n):
            if hit.is_file():
                return hit
    for n in names:
        hit_path = shutil.which(n)
        if hit_path:
            return Path(hit_path)
    return None


def _load_dotenv_value(key: str) -> str:
    env_val = os.environ.get(key, "")
    if env_val:
        return env_val
    dotenv = REPO_ROOT / ".env"
    if not dotenv.is_file():
        return ""
    for raw in dotenv.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        if k.strip() == key:
            return v.strip().strip("'\"")
    return ""


def find_depot_downloader() -> Path | None:
    cfg = _load_dotenv_value("DEPOT_DOWNLOADER_EXE")
    if cfg and Path(cfg).is_file():
        return Path(cfg)
    names = ["DepotDownloader.exe", "DepotDownloader"] if platform.system() == "Windows" else ["DepotDownloader", "depotdownloader"]
    for n in names:
        p = DEPOT_DL_DIR / n
        if p.is_file():
            return p
    for n in names:
        hit = shutil.which(n)
        if hit:
            return Path(hit)
    return None


def _pick_asset(assets: list[dict[str, Any]], keywords: list[str], suffix: str = ".zip") -> dict[str, Any] | None:
    for a in assets:
        name = str(a.get("name", "")).lower()
        if not name.endswith(suffix):
            continue
        if all(k in name for k in keywords):
            return a
    return None


def ensure_astcenc(force: bool = False) -> Path:
    if not force:
        existing = find_astcenc()
        if existing:
            print(f"[setup_tools] astcenc ready: {existing}")
            return existing

    rel = _http_get_json(ASTCENC_API)
    assets = rel.get("assets", [])
    sys_name = platform.system()
    mach = platform.machine().lower()

    if sys_name == "Windows":
        asset = _pick_asset(assets, ["windows", "x64"]) or _pick_asset(assets, ["win64"])
    elif sys_name == "Darwin":
        asset = _pick_asset(assets, ["macos", "universal"]) or _pick_asset(assets, ["macos"])
    else:
        arch_kw = "arm64" if "arm" in mach or "aarch64" in mach else "x64"
        asset = _pick_asset(assets, ["linux", arch_kw]) or _pick_asset(assets, ["linux"])

    if not asset:
        raise RuntimeError(f"Could not find matching astc-encoder release asset for {sys_name}/{mach}")

    zip_path = REPO_ROOT / ".cache" / str(asset["name"])
    _download_file(str(asset["browser_download_url"]), zip_path)
    if ASTCENC_DIR.exists():
        shutil.rmtree(ASTCENC_DIR)
    ASTCENC_DIR.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(ASTCENC_DIR)
    zip_path.unlink(missing_ok=True)

    exe = find_astcenc()
    if not exe:
        raise FileNotFoundError(f"astcenc binary not found after extracting to {ASTCENC_DIR}")
    if sys_name != "Windows":
        exe.chmod(exe.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    print(f"[setup_tools] Installed astcenc ({rel.get('tag_name', '')}) -> {exe}")
    return exe


def ensure_depot_downloader(force: bool = False) -> Path:
    if not force:
        existing = find_depot_downloader()
        if existing:
            print(f"[setup_tools] DepotDownloader ready: {existing}")
            return existing

    rel = _http_get_json(DEPOT_DL_API)
    assets = rel.get("assets", [])
    sys_name = platform.system()
    mach = platform.machine().lower()

    if sys_name == "Windows":
        asset = _pick_asset(assets, ["windows", "x64"])
    elif sys_name == "Darwin":
        arch_kw = "arm64" if "arm" in mach or "aarch64" in mach else "x64"
        asset = _pick_asset(assets, ["macos", arch_kw])
    else:
        arch_kw = "arm64" if "arm" in mach or "aarch64" in mach else "x64"
        asset = _pick_asset(assets, ["linux", arch_kw])

    if not asset:
        raise RuntimeError(f"Could not find matching DepotDownloader release asset for {sys_name}/{mach}")

    zip_path = REPO_ROOT / ".cache" / str(asset["name"])
    _download_file(str(asset["browser_download_url"]), zip_path)
    if DEPOT_DL_DIR.exists():
        shutil.rmtree(DEPOT_DL_DIR)
    DEPOT_DL_DIR.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(DEPOT_DL_DIR)
    zip_path.unlink(missing_ok=True)

    exe = find_depot_downloader()
    if not exe:
        raise FileNotFoundError(f"DepotDownloader binary not found after extracting to {DEPOT_DL_DIR}")
    if sys_name != "Windows":
        exe.chmod(exe.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    print(f"[setup_tools] Installed DepotDownloader ({rel.get('tag_name', '')}) -> {exe}")
    return exe


def main() -> int:
    parser = argparse.ArgumentParser(description="Auto-download open-source astcenc and DepotDownloader tools.")
    parser.add_argument("--all", action="store_true", help="Install/verify both astcenc and DepotDownloader")
    parser.add_argument("--astcenc", action="store_true", help="Install/verify ARM astc-encoder")
    parser.add_argument("--depot-downloader", action="store_true", help="Install/verify SteamRE DepotDownloader")
    parser.add_argument("--check", action="store_true", help="Check local availability without downloading")
    parser.add_argument("--force", action="store_true", help="Force re-download even if already installed")
    args = parser.parse_args()

    if args.check:
        a = find_astcenc()
        d = find_depot_downloader()
        print(f"[{'OK' if a else 'MISSING'}] astcenc         : {a or 'Run `python builder/setup_tools.py --astcenc`'}")
        print(f"[{'OK' if d else 'MISSING'}] DepotDownloader : {d or 'Run `python builder/setup_tools.py --depot-downloader`'}")
        return 0 if (a and d) else 1

    want_astc = args.astcenc or args.all or (not args.depot_downloader)
    want_dd = args.depot_downloader or args.all

    if want_astc:
        ensure_astcenc(force=args.force)
    if want_dd:
        ensure_depot_downloader(force=args.force)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
