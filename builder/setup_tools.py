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


def auto_detect_env_paths() -> dict[str, str]:
    """Auto-detect common Windows/macOS/Linux install paths for DevEco Studio & Unity 6."""
    sys_name = platform.system()
    detected: dict[str, str] = {}

    # 1. DevEco Studio & OpenHarmony SDK
    studio_candidates: list[Path] = []
    if sys_name == "Windows":
        studio_candidates = [
            Path(r"C:\Program Files\Huawei\DevEco Studio"),
            Path(r"D:\Program Files\Huawei\DevEco Studio"),
            Path(r"C:\DevEco Studio"),
            Path(r"D:\DevEco Studio"),
        ]
    elif sys_name == "Darwin":
        studio_candidates = [Path("/Applications/DevEco-Studio.app/Contents")]
    else:
        studio_candidates = [Path("/opt/deveco-studio"), Path.home() / "deveco-studio"]

    for c in studio_candidates:
        if c.is_dir() and ((c / "sdk").is_dir() or (c / "tools").is_dir()):
            detected["DEVECO_STUDIO_HOME"] = str(c)
            if (c / "sdk").is_dir():
                detected["DEVECO_SDK_HOME"] = str(c / "sdk")
            for oh in (c / "sdk" / "default" / "openharmony", c / "sdk" / "openharmony"):
                if oh.is_dir():
                    detected["OHOS_SDK_HOME"] = str(oh)
                    break
            break

    # 2. Unity 6000.0.61f1 (or any 6000.0.* fallback) + Android NDK
    unity_roots: list[Path] = []
    if sys_name == "Windows":
        unity_roots = [
            Path(r"C:\Program Files\Unity\Hub\Editor"),
            Path(r"D:\Program Files\Unity\Hub\Editor"),
            Path(r"D:\Unity\Hub\Editor"),
        ]
    elif sys_name == "Darwin":
        unity_roots = [Path("/Applications/Unity/Hub/Editor")]
    else:
        unity_roots = [Path.home() / "Unity" / "Hub" / "Editor"]

    unity_editor: Path | None = None
    for root in unity_roots:
        exact = root / "6000.0.61f1" / ("Unity.app/Contents" if sys_name == "Darwin" else "Editor")
        if exact.is_dir():
            unity_editor = exact
            break
    if unity_editor is None:
        for root in unity_roots:
            if not root.is_dir():
                continue
            for ver_dir in sorted(root.glob("6000.0.*"), reverse=True):
                cand = ver_dir / ("Unity.app/Contents" if sys_name == "Darwin" else "Editor")
                if cand.is_dir():
                    unity_editor = cand
                    break
            if unity_editor is not None:
                break

    if unity_editor is not None:
        detected["UNITY6_EDITOR_DIR"] = str(unity_editor)
        ndk = unity_editor / "Data" / "PlaybackEngines" / "AndroidPlayer" / "NDK"
        if ndk.is_dir():
            detected["ANDROID_NDK_HOME"] = str(ndk)

    return detected


def init_dotenv(depot_dir: str = "", overwrite: bool = False) -> Path:
    env_path = REPO_ROOT / ".env"
    if env_path.is_file() and not overwrite:
        print(f"[setup_tools] .env already exists (kept unchanged): {env_path}")
        return env_path

    detected = auto_detect_env_paths()
    silksong_dir = depot_dir or (r"D:\Games\silksong-linux" if platform.system() == "Windows" else str(Path.home() / "Games" / "silksong-linux"))
    lines = [
        "# Auto-generated by `python builder/setup_tools.py --all --init-env`",
        "# Keep this file local (gitignored).",
        "",
        f"DEVECO_STUDIO_HOME={detected.get('DEVECO_STUDIO_HOME', r'C:\Program Files\Huawei\DevEco Studio')}",
        f"DEVECO_SDK_HOME={detected.get('DEVECO_SDK_HOME', r'C:\Program Files\Huawei\DevEco Studio\sdk')}",
        f"OHOS_SDK_HOME={detected.get('OHOS_SDK_HOME', r'C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony')}",
        "",
        f"SILKSONG_LINUX_DIR={silksong_dir}",
        f"UNITY6_EDITOR_DIR={detected.get('UNITY6_EDITOR_DIR', r'C:\Program Files\Unity\Hub\Editor\6000.0.61f1\Editor')}",
        f"ANDROID_NDK_HOME={detected.get('ANDROID_NDK_HOME', r'C:\Program Files\Unity\Hub\Editor\6000.0.61f1\Editor\Data\PlaybackEngines\AndroidPlayer\NDK')}",
        "",
    ]
    env_path.write_text("\n".join(lines), encoding="utf-8")
    print(f"[setup_tools] Generated .env with {len(detected)} auto-detected path(s) -> {env_path}")
    return env_path


def main() -> int:
    parser = argparse.ArgumentParser(description="Auto-download open-source astcenc & DepotDownloader and auto-init .env.")
    parser.add_argument("--all", action="store_true", help="Install/verify both astcenc and DepotDownloader")
    parser.add_argument("--astcenc", action="store_true", help="Install/verify ARM astc-encoder")
    parser.add_argument("--depot-downloader", action="store_true", help="Install/verify SteamRE DepotDownloader")
    parser.add_argument("--init-env", action="store_true", help="Auto-detect DevEco/Unity/NDK paths and create .env if missing")
    parser.add_argument("--depot-dir", default="", help="Optional SILKSONG_LINUX_DIR path for --init-env")
    parser.add_argument("--check", action="store_true", help="Check local availability without downloading")
    parser.add_argument("--force", action="store_true", help="Force re-download even if already installed")
    args = parser.parse_args()

    if args.check:
        a = find_astcenc()
        d = find_depot_downloader()
        print(f"[{'OK' if a else 'MISSING'}] astcenc         : {a or 'Run `python builder/setup_tools.py --astcenc`'}")
        print(f"[{'OK' if d else 'MISSING'}] DepotDownloader : {d or 'Run `python builder/setup_tools.py --depot-downloader`'}")
        return 0 if (a and d) else 1

    want_astc = args.astcenc or args.all or (not args.depot_downloader and not args.init_env)
    want_dd = args.depot_downloader or args.all

    if want_astc:
        ensure_astcenc(force=args.force)
    if want_dd:
        ensure_depot_downloader(force=args.force)
    if args.init_env:
        init_dotenv(depot_dir=args.depot_dir, overwrite=args.force)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
