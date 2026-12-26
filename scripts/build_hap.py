#!/usr/bin/env python3
"""
Cross-platform HarmonyOS 7 Single-HAP Builder.

Invokes DevEco Studio's `hvigorw.bat` / `hvigorw` to assemble the lightweight
single launcher `entry.hap` (< 2 GB).

Security guardrail:
  - Keeps `ohos-shell/build-profile.json5` clean (`signingConfigs: []`) in Git.
  - Temporarily injects local gitignored `ohos-shell/signing.local.json5` when
    signing is requested (for local `hdc` testing) and ALWAYS restores the clean
    `build-profile.json5` in a `finally:` block.
"""

from __future__ import annotations

import argparse
import os
import platform
import re
import subprocess
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent
SHELL_DIR = REPO_ROOT / "ohos-shell"
BUILD_PROFILE = SHELL_DIR / "build-profile.json5"
LOCAL_SIGNING = SHELL_DIR / "signing.local.json5"
LOCAL_ICON = SHELL_DIR / "icon.local.png"
ICON_TARGETS = [
    SHELL_DIR / "AppScope" / "resources" / "base" / "media" / "app_icon.png",
    SHELL_DIR / "entry" / "src" / "main" / "resources" / "base" / "media" / "startIcon.png",
]
HAP_SIZE_LIMIT_BYTES = 2 * 1024 * 1024 * 1024  # 2 GiB hard limit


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


def resolve_deveco_paths(env_file: dict[str, str]) -> tuple[Path, Path, Path, Path]:
    studio_candidates = [
        env_file.get("DEVECO_STUDIO_HOME", ""),
        os.environ.get("DEVECO_STUDIO_HOME", ""),
        r"C:\Program Files\Huawei\DevEco Studio",
        r"D:\Program Files\Huawei\DevEco Studio",
        "/Applications/DevEco-Studio.app/Contents",
    ]
    studio = next((Path(c) for c in studio_candidates if c and Path(c).is_dir()), None)
    if studio is None:
        raise FileNotFoundError("DevEco Studio directory not found; set DEVECO_STUDIO_HOME in .env")

    sdk_str = env_file.get("DEVECO_SDK_HOME") or os.environ.get("DEVECO_SDK_HOME") or str(studio / "sdk")
    sdk = Path(sdk_str)
    hvigor_name = "hvigorw.bat" if platform.system() == "Windows" else "hvigorw"
    hvigor = studio / "tools" / "hvigor" / "bin" / hvigor_name
    node_dir = studio / "tools" / "node"
    ohpm_dir = studio / "tools" / "ohpm" / "bin"

    if not hvigor.is_file():
        raise FileNotFoundError(f"hvigorw not found at {hvigor}")
    return studio, sdk, hvigor, node_dir if node_dir.is_dir() else ohpm_dir


def inject_local_signing(original_text: str, signing_file: Path) -> str | None:
    if not signing_file.is_file():
        return None
    sig_text = signing_file.read_text(encoding="utf-8")
    m_src = re.search(r'"signingConfigs"\s*:\s*(\[[\s\S]*\])', sig_text)
    if not m_src:
        return None
    m_dst = re.search(r'"signingConfigs"\s*:\s*(\[[\s\S]*?\])(?=\s*,\s*"products")', original_text)
    if not m_dst:
        return None
    return original_text[: m_dst.start(1)] + m_src.group(1) + original_text[m_dst.end(1) :]


def main() -> int:
    parser = argparse.ArgumentParser(description="Build HarmonyOS 7 lightweight single entry .hap via hvigorw.")
    parser.add_argument("--product", default="default", help="Hvigor product name (default: default)")
    parser.add_argument("--mode", default="release", choices=["debug", "release"], help="Build mode (default: release)")
    parser.add_argument("--clean", action="store_true", help="Run hvigor clean before assembleHap")
    parser.add_argument("--unsigned", action="store_true", help="Skip local signing injection (output unsigned HAP only)")
    args = parser.parse_args()

    env_file = load_dotenv(REPO_ROOT / ".env")
    studio, sdk, hvigor, _ = resolve_deveco_paths(env_file)

    run_env = os.environ.copy()
    run_env["DEVECO_SDK_HOME"] = str(sdk)
    extra_paths = [
        str(studio / "tools" / "node"),
        str(studio / "tools" / "ohpm" / "bin"),
        str(studio / "tools" / "hvigor" / "bin"),
    ]
    run_env["PATH"] = os.pathsep.join(extra_paths) + os.pathsep + run_env.get("PATH", "")

    original_profile = BUILD_PROFILE.read_text(encoding="utf-8")
    injected = False
    icon_backups: list[tuple[Path, bytes]] = []
    icon_src: Path | None = None
    env_icon = env_file.get("APP_ICON_PATH") or os.environ.get("APP_ICON_PATH")
    if env_icon and Path(env_icon).is_file():
        icon_src = Path(env_icon)
    elif LOCAL_ICON.is_file():
        icon_src = LOCAL_ICON

    try:
        if icon_src is not None:
            icon_bytes = icon_src.read_bytes()
            for target in ICON_TARGETS:
                if target.is_file():
                    icon_backups.append((target, target.read_bytes()))
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(icon_bytes)
            print(f"[build_hap] Injected local app icon from {icon_src} (will auto-restore clean placeholders)")

        if not args.unsigned:
            patched = inject_local_signing(original_profile, LOCAL_SIGNING)
            if patched is not None:
                BUILD_PROFILE.write_text(patched, encoding="utf-8")
                injected = True
                print(
                    f"[build_hap] Injected local signing from {LOCAL_SIGNING.name} "
                    "(both unsigned and signed HAP will be produced; build-profile.json5 auto-restores)"
                )
            else:
                print(f"[build_hap] Info: {LOCAL_SIGNING.name} not found; building unsigned HAP.", file=sys.stderr)

        tasks = ["clean", "assembleHap"] if args.clean else ["assembleHap"]
        cmd = [
            str(hvigor),
            "--mode",
            "module",
            "-p",
            f"product={args.product}",
            "-p",
            f"buildMode={args.mode}",
            *tasks,
            "--no-daemon",
        ]
        print(f"[build_hap] Running: {' '.join(cmd)}")
        proc = subprocess.run(cmd, cwd=str(SHELL_DIR), env=run_env)
        if proc.returncode != 0:
            return proc.returncode
    finally:
        if injected:
            BUILD_PROFILE.write_text(original_profile, encoding="utf-8")
        for target, orig_bytes in icon_backups:
            target.write_bytes(orig_bytes)

    out_dir = SHELL_DIR / "entry" / "build" / args.product / "outputs" / args.product
    signed_hap = out_dir / f"entry-{args.product}-signed.hap"
    unsigned_hap = out_dir / f"entry-{args.product}-unsigned.hap"

    found_any = False
    for label, p in (("unsigned", unsigned_hap), ("signed", signed_hap)):
        if p.is_file():
            found_any = True
            size_bytes = p.stat().st_size
            size_mb = size_bytes / (1024 * 1024)
            print(f"[build_hap] OK ({label}): {p} ({size_mb:.2f} MiB)")
            if size_bytes >= HAP_SIZE_LIMIT_BYTES:
                print(
                    f"[build_hap] FAIL: {p.name} ({size_mb:.2f} MiB) exceeds the 2 GiB single-HAP limit!",
                    file=sys.stderr,
                )
                return 1

    if found_any:
        return 0
    print(f"[build_hap] FAIL: no .hap found under {out_dir}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
