#!/usr/bin/env python3
"""
Helper CLI to download your legitimate Linux copy of Hollow Knight: Silksong
(Steam AppID 1030300, Linux Depot 1030303) using open-source DepotDownloader.

Clean-Room & Security Guarantee:
  - Never stores Steam passwords or auth tokens in this repository or on disk.
  - Passes login interactively to DepotDownloader (supports Steam Guard 2FA & QR).
  - Verifies the downloaded folder is the Linux build (UnityPlayer.so) rather
    than Windows (1030301) or macOS (1030302).
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_APP_ID = 1030300
DEFAULT_LINUX_DEPOT_ID = 1030303
DEFAULT_OUT_DIR = REPO_ROOT.parent / "silksong-linux"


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


def find_depot_downloader(explicit: str | None, env_file: dict[str, str]) -> Path | None:
    candidates: list[str] = []
    if explicit:
        candidates.append(explicit)
    env_val = os.environ.get("DEPOT_DOWNLOADER_EXE") or env_file.get("DEPOT_DOWNLOADER_EXE", "")
    if env_val:
        candidates.append(env_val)

    for c in candidates:
        p = Path(c)
        if p.is_file():
            return p

    for name in ("DepotDownloader.exe", "DepotDownloader", "depotdownloader.exe", "depotdownloader"):
        hit = shutil.which(name)
        if hit:
            return Path(hit)

    local_cache_candidates = [
        REPO_ROOT / ".cache" / "DepotDownloader" / "DepotDownloader.exe",
        REPO_ROOT / ".cache" / "DepotDownloader" / "DepotDownloader",
        Path.home() / "Tools" / "DepotDownloader" / "DepotDownloader.exe",
    ]
    for p in local_cache_candidates:
        if p.is_file():
            return p
    return None


def is_inside_repo(target: Path) -> bool:
    try:
        target.resolve().relative_to(REPO_ROOT.resolve())
        return True
    except ValueError:
        return False


def verify_linux_depot(target: Path) -> tuple[bool, str]:
    if not target.is_dir():
        return False, f"Directory does not exist: {target}"

    if (target / "UnityPlayer.dll").is_file():
        return False, "Detected Windows build (UnityPlayer.dll). Only Linux Depot 1030303 contains Vulkan SPIR-V shaders."
    if (target / "UnityPlayer.dylib").is_file() or any(p.suffix == ".app" for p in target.iterdir()):
        return False, "Detected macOS build. Only Linux Depot 1030303 contains Vulkan SPIR-V shaders."

    has_player = (target / "UnityPlayer.so").is_file()
    data_dirs = [p for p in target.iterdir() if p.is_dir() and (p / "globalgamemanagers").is_file()]
    if not has_player or not data_dirs:
        return (
            False,
            f"Incomplete Linux depot under {target} (UnityPlayer.so={has_player}, *_Data/globalgamemanagers={len(data_dirs)}).",
        )

    managed = data_dirs[0] / "Managed" / "Assembly-CSharp.dll"
    if not managed.is_file():
        return False, f"Missing {managed}"

    return True, f"Verified Linux depot: {target} (data dir: {data_dirs[0].name})"


def build_command(
    exe: Path,
    out_dir: Path,
    username: str | None,
    use_qr: bool,
    max_downloads: int,
    manifest: str | None,
) -> list[str]:
    cmd = [
        str(exe),
        "-app",
        str(DEFAULT_APP_ID),
        "-depot",
        str(DEFAULT_LINUX_DEPOT_ID),
        "-os",
        "linux",
        "-osarch",
        "64",
        "-dir",
        str(out_dir),
        "-max-downloads",
        str(max_downloads),
        "-validate",
    ]
    if manifest:
        cmd.extend(["-manifest", manifest])
    if use_qr:
        cmd.append("-qr")
    elif username:
        cmd.extend(["-username", username])
    return cmd


def main() -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Download legitimate Linux Depot 1030303 of Hollow Knight: Silksong "
            "(AppID 1030300) via open-source DepotDownloader."
        )
    )
    parser.add_argument(
        "--dir",
        type=Path,
        default=DEFAULT_OUT_DIR,
        help=f"Output directory outside git repo (default: {DEFAULT_OUT_DIR})",
    )
    parser.add_argument(
        "--username",
        "-u",
        help="Steam account username (DepotDownloader will interactively prompt for password & 2FA).",
    )
    parser.add_argument(
        "--qr",
        action="store_true",
        help="Sign in via Steam Mobile App QR code instead of username/password.",
    )
    parser.add_argument(
        "--manifest",
        help="Optional specific Steam manifest ID for Depot 1030303.",
    )
    parser.add_argument(
        "--max-downloads",
        type=int,
        default=8,
        help="Parallel CDN chunk downloads (default: 8).",
    )
    parser.add_argument(
        "--depot-downloader",
        help="Explicit path to DepotDownloader executable.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Check DepotDownloader availability and print the exact command without executing it.",
    )
    parser.add_argument(
        "--verify-only",
        action="store_true",
        help="Only verify an existing Linux depot directory at --dir without downloading.",
    )
    args = parser.parse_args()

    out_dir = args.dir.resolve()

    if args.verify_only:
        ok, msg = verify_linux_depot(out_dir)
        print(f"[{'OK' if ok else 'FAIL'}] {msg}")
        if ok:
            print(f"\nSet this in your local `.env`:\nSILKSONG_LINUX_DIR={out_dir}")
        return 0 if ok else 1

    if is_inside_repo(out_dir):
        rel = out_dir.relative_to(REPO_ROOT.resolve())
        if rel.parts and rel.parts[0].lower() != "depot":
            print(
                f"[WARN] Output path {out_dir} is inside the git repository.\n"
                "       To strictly honor Clean-Room rules, store game files outside the repo "
                f"(e.g. {DEFAULT_OUT_DIR}) or under the gitignored `depot/` folder.",
                file=sys.stderr,
            )

    env_file = load_dotenv(REPO_ROOT / ".env")
    exe = find_depot_downloader(args.depot_downloader, env_file)
    if exe is None:
        print("[FAIL] DepotDownloader executable not found.", file=sys.stderr)
        print(
            "Install open-source DepotDownloader from:\n"
            "  https://github.com/SteamRE/DepotDownloader/releases\n"
            "Then either add it to PATH, pass --depot-downloader <path>, "
            "or set DEPOT_DOWNLOADER_EXE in local `.env`.",
            file=sys.stderr,
        )
        return 1

    username = args.username
    if not args.qr and not username and not args.dry_run:
        username = input("Steam username (leave blank to use -qr login): ").strip() or None
        if username is None:
            args.qr = True

    cmd = build_command(
        exe=exe,
        out_dir=out_dir,
        username=username,
        use_qr=args.qr,
        max_downloads=args.max_downloads,
        manifest=args.manifest,
    )

    print("DepotDownloader :", exe)
    print("Target Directory:", out_dir)
    print("Command         :", " ".join(f'"{c}"' if " " in c else c for c in cmd))

    if args.dry_run:
        print("\n[DRY-RUN] Command validated; not executed.")
        return 0

    out_dir.mkdir(parents=True, exist_ok=True)
    print("\nLaunching DepotDownloader interactively (credentials are never stored by this script)...\n")
    proc = subprocess.run(cmd)
    if proc.returncode != 0:
        print(f"\n[FAIL] DepotDownloader exited with code {proc.returncode}.", file=sys.stderr)
        return proc.returncode

    ok, msg = verify_linux_depot(out_dir)
    print(f"\n[{'OK' if ok else 'WARN'}] {msg}")
    if ok:
        print(f"\nNext step — add to your local `.env` (gitignored):\nSILKSONG_LINUX_DIR={out_dir}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
