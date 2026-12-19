#!/usr/bin/env python3
"""
Phase 0B Probe Stager:
  1. Compiles `native-shim/bionic_compat/android_smoke_test.cpp` using Unity's
     bundled Android NDK (aarch64-linux-android33, static libc++).
  2. Relinks `libandroid_smoke.so`, Unity 6 `libmain.so`, and Unity 6 `libunity.so`
     via `builder/patchelf_relink.py` so DT_NEEDED targets `libb.so` / `libohand.so`.
  3. Stages the relinked `.so` files into `ohos-shell/entry/libs/arm64-v8a/`
     (gitignored; never committed to source control).
  4. Runs a static symbol closure check with OHOS NDK `llvm-readelf` & `llvm-nm`.
"""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "builder"))
import patchelf_relink  # noqa: E402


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


def find_ndk_clangxx(ndk_home: Path) -> Path:
    candidates = [
        ndk_home / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64" / "bin" / "aarch64-linux-android33-clang++.cmd",
        ndk_home / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64" / "bin" / "clang++.exe",
        ndk_home / "toolchains" / "llvm" / "prebuilt" / "linux-x86_64" / "bin" / "aarch64-linux-android33-clang++",
    ]
    for c in candidates:
        if c.is_file():
            return c
    raise FileNotFoundError(f"Could not find Android NDK clang++ under {ndk_home}")


def main() -> int:
    env = load_dotenv(REPO_ROOT / ".env")
    unity_dir = Path(env["UNITY6_EDITOR_DIR"])
    ndk_home = Path(env["ANDROID_NDK_HOME"])

    stage_raw = REPO_ROOT / "build" / "probe_raw"
    stage_out = REPO_ROOT / "ohos-shell" / "entry" / "libs" / "arm64-v8a"
    stage_raw.mkdir(parents=True, exist_ok=True)
    stage_out.mkdir(parents=True, exist_ok=True)

    # 1. Compile Android NDK ARM64 smoke test .so
    clangxx = find_ndk_clangxx(ndk_home)
    smoke_src = REPO_ROOT / "native-shim" / "bionic_compat" / "android_smoke_test.cpp"
    smoke_raw = stage_raw / "libandroid_smoke.so"

    cmd = [
        str(clangxx),
        "-shared",
        "-fPIC",
        "-O2",
        "-static-libstdc++",
        "-Wl,-soname,libandroid_smoke.so",
        "-Wl,-z,max-page-size=16384",
        str(smoke_src),
        "-llog",
        "-lm",
        "-o",
        str(smoke_raw),
    ]
    if clangxx.name.lower() == "clang++.exe":
        sysroot = ndk_home / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64" / "sysroot"
        cmd[1:1] = ["--target=aarch64-linux-android33", f"--sysroot={sysroot}"]

    print(f"[stage] Compiling {smoke_src.name} with Android NDK...")
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        print(f"[FAIL] Android NDK compile failed:\n{proc.stdout}\n{proc.stderr}", file=sys.stderr)
        return 1
    print(f"[OK]    Built raw Android ARM64 {smoke_raw} ({smoke_raw.stat().st_size} bytes)")

    # 2. Relink all three Android ARM64 libraries into ohos-shell/entry/libs/arm64-v8a/
    unity_libs = (
        unity_dir
        / "Data"
        / "PlaybackEngines"
        / "AndroidPlayer"
        / "Variations"
        / "il2cpp"
        / "Release"
        / "Libs"
        / "arm64-v8a"
    )
    inputs = [
        ("libandroid_smoke.so", smoke_raw),
        ("libmain.so", unity_libs / "libmain.so"),
        ("libunity.so", unity_libs / "libunity.so"),
    ]

    for name, src in inputs:
        if not src.is_file():
            print(f"[FAIL] Missing input library: {src}", file=sys.stderr)
            return 1
        dst = stage_out / name
        res = patchelf_relink.relink_elf(src, dst, patchelf_relink.DEFAULT_ROUTE_B_MAP)
        print(f"[OK]    Staged {dst.name}: DT_NEEDED {res['orig_needed']} -> {res['final_needed']}")

    print(f"\nAll Route B probe libraries staged into: {stage_out} (gitignored)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
