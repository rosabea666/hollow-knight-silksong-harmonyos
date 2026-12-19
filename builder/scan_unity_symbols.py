#!/usr/bin/env python3
"""
Phase 0B.3 Symbol Surface Area Scanner for Unity 6 Android ARM64 Binaries.

Uses OHOS NDK `llvm-readelf` and `llvm-nm` to scan:
  - `libunity.so`
  - `libmain.so`
  - `baselib.a` (optional, for C++ ABI / IL2CPP link assessment)

Outputs a categorized JSON report + human-readable summary covering:
  - ELF dynamic dependencies (DT_NEEDED, DT_SONAME, DT_VERNEED / version tags)
  - Undefined dynamic symbols classified into:
      * Bionic libc (with ABI-divergence risk flags: __errno, pthread, FILE*/__sF,
        stat/stat64, dlfcn, TLS, __system_property_*, __*_chk fortify, signal/setjmp)
      * Android NDK (liblog, libandroid, libOpenSLES/libaaudio, libEGL/GLES, libvulkan, libz, libm)
      * C++ runtime / unwind (_Unwind_*, __cxa_*, std::__ndk1::*)
      * Direct HarmonyOS musl symbol overlap check (by comparing against OHOS NDK sysroot libc.so!)
  - JNI entry points (`JNI_OnLoad`, `Java_*`) and UnityPlayer JNI class strings
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OUTPUT = REPO_ROOT / "docs" / "route-b-symbol-scan.json"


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


def run_tool(cmd: list[str]) -> str:
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(f"Command failed ({proc.returncode}): {' '.join(cmd)}\n{proc.stderr}")
    return proc.stdout


def parse_dynamic(readelf: Path, elf_path: Path) -> dict[str, Any]:
    out = run_tool([str(readelf), "-d", str(elf_path)])
    needed: list[str] = []
    soname: str | None = None
    flags: list[str] = []
    has_verneed = False
    for line in out.splitlines():
        m_need = re.search(r"\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]", line)
        if m_need:
            needed.append(m_need.group(1))
        m_so = re.search(r"\(SONAME\)\s+Library soname:\s+\[([^\]]+)\]", line)
        if m_so:
            soname = m_so.group(1)
        if "(VERNEED)" in line:
            has_verneed = True
        if "(FLAGS)" in line or "(FLAGS_1)" in line:
            flags.append(line.strip())

    # Version needs
    ver_out = run_tool([str(readelf), "-V", str(elf_path)])
    verneeds: dict[str, list[str]] = {}
    cur_file: str | None = None
    for line in ver_out.splitlines():
        m_file = re.search(r"File:\s+(\S+)", line)
        if m_file:
            cur_file = m_file.group(1)
            verneeds.setdefault(cur_file, [])
        m_name = re.search(r"Name:\s+(\S+)", line)
        if m_name and cur_file:
            if m_name.group(1) not in verneeds[cur_file]:
                verneeds[cur_file].append(m_name.group(1))

    # Program header alignment (check 4KB vs 16KB page size)
    ph_out = run_tool([str(readelf), "-l", str(elf_path)])
    load_aligns = sorted(set(re.findall(r"LOAD\s+.*?0x([0-9a-fA-F]+)\s*$", ph_out, re.MULTILINE)))

    return {
        "soname": soname,
        "dt_needed": needed,
        "has_verneed": has_verneed,
        "verneeds": verneeds,
        "flags": flags,
        "load_alignments_hex": [f"0x{a}" for a in load_aligns],
    }


def parse_symbols(nm: Path, elf_path: Path, dynamic: bool = True) -> tuple[list[dict[str, str]], list[str]]:
    flag = ["-D", "-u"] if dynamic else ["-u"]
    u_out = run_tool([str(nm), *flag, str(elf_path)])
    undef: list[dict[str, str]] = []
    seen: set[str] = set()
    for line in u_out.splitlines():
        parts = line.strip().split()
        if len(parts) < 2:
            continue
        sym_type = parts[0]
        raw_name = parts[1]
        if "@" in raw_name:
            base, ver = raw_name.split("@", 1)
            ver = ver.lstrip("@")
        else:
            base, ver = raw_name, ""
        if base in seen:
            continue
        seen.add(base)
        undef.append({"name": base, "version": ver, "bind": sym_type})

    exports: list[str] = []
    if dynamic:
        d_out = run_tool([str(nm), "-D", "--defined-only", str(elf_path)])
        for line in d_out.splitlines():
            parts = line.strip().split()
            if len(parts) >= 3:
                exports.append(parts[2])
    return undef, exports


def load_ohos_exported_symbols(nm: Path, sysroot: Path) -> dict[str, set[str]]:
    lib_dir = sysroot / "usr" / "lib" / "aarch64-linux-ohos"
    result: dict[str, set[str]] = {}
    if not lib_dir.is_dir():
        return result
    for so_name in ("libc.so", "libm.so", "libdl.so", "libz.so", "libvulkan.so", "libEGL.so", "libGLESv3.so"):
        p = lib_dir / so_name
        if not p.is_file():
            continue
        try:
            out = run_tool([str(nm), "-D", "--defined-only", str(p)])
            syms: set[str] = set()
            for line in out.splitlines():
                parts = line.strip().split()
                if len(parts) >= 3:
                    syms.add(parts[2].split("@", 1)[0])
            result[so_name] = syms
        except Exception:
            pass
    return result


def classify_symbol(sym: str, ver: str) -> tuple[str, str | None]:
    # Android NDK libs
    if sym.startswith("__android_log"):
        return "android_liblog", None
    if sym.startswith(("ANativeWindow", "AAsset", "AConfiguration", "ALooper", "AInput", "ASensor", "AChoreographer", "ATrace", "ANativeActivity")):
        return "android_libandroid", "NATIVE_WINDOW_OR_APP_BRIDGE"
    if sym.startswith(("slCreateEngine", "SL_IID_", "AAudio")):
        return "android_audio", "AUDIO_OHOS_BRIDGE"
    if sym.startswith("egl"):
        return "android_egl", None
    if sym.startswith("gl"):
        return "android_gles", None
    if sym.startswith("vk"):
        return "vulkan", None
    if sym in ("inflate", "deflate", "crc32", "adler32", "uncompress", "compress", "compress2", "inflateInit_", "inflateInit2_", "inflateEnd", "deflateInit_", "deflateInit2_", "deflateEnd", "gzopen", "gzread", "gzclose", "zError"):
        return "zlib", None

    # C++ runtime / unwind
    if sym.startswith(("_Unwind_", "__cxa_", "__gxx_personality", "_Z")):
        return "cpp_runtime_unwind", None

    # Bionic ABI-divergent hotspots
    if sym in ("__errno",):
        return "bionic_libc", "ABI_ERRNO_POINTER"
    if sym.startswith("pthread_") or sym.startswith("sem_"):
        return "bionic_libc", "ABI_PTHREAD_STRUCT_OR_HANDLE"
    if sym in ("__sF", "stdin", "stdout", "stderr") or sym.startswith(("fopen", "fclose", "fread", "fwrite", "fseek", "ftell", "fprintf", "vfprintf", "fflush", "fgets", "fputs", "fileno", "setvbuf", "feof", "ferror", "clearerr")):
        return "bionic_libc", "ABI_STDIO_FILE_STRUCT"
    if sym in ("stat", "fstat", "lstat", "stat64", "fstat64", "lstat64", "fstatat", "statvfs", "statfs", "readdir", "readdir64", "opendir", "closedir"):
        return "bionic_libc", "ABI_STAT_OR_DIRENT_LAYOUT"
    if sym in ("dlopen", "dlsym", "dlclose", "dlerror", "dladdr", "dl_iterate_phdr", "android_dlopen_ext"):
        return "bionic_libc", "ABI_DLFCN"
    if sym.startswith(("__system_property_", "android_fdsan_", "android_get_device_api_level")):
        return "bionic_libc", "BIONIC_ONLY_API"
    if sym.endswith("_chk") or sym.startswith("__") and "_chk" in sym:
        return "bionic_libc", "BIONIC_FORTIFY_CHK"
    if sym in ("sigaction", "signal", "bsd_signal", "sigsetjmp", "siglongjmp", "setjmp", "longjmp", "sigemptyset", "sigaddset", "sigprocmask", "pthread_sigmask"):
        return "bionic_libc", "ABI_SIGNAL_OR_SIGSET_LAYOUT"
    if sym.startswith(("__emutls_", "__cxa_thread_atexit", "__tls_get_addr")):
        return "bionic_libc", "ABI_TLS"
    if ver.startswith("LIBC") or ver == "LIBM":
        return "bionic_libc", None

    # Math symbols
    if sym in ("sin", "cos", "tan", "sinf", "cosf", "tanf", "asin", "acos", "atan", "atan2", "asinf", "acosf", "atanf", "atan2f", "sqrt", "sqrtf", "pow", "powf", "exp", "expf", "exp2", "exp2f", "log", "logf", "log2", "log2f", "log10", "log10f", "floor", "floorf", "ceil", "ceilf", "round", "roundf", "fmod", "fmodf", "fabs", "fabsf", "ldexp", "frexp", "modf", "modff", "sincos", "sincosf", "lrintf", "llrintf", "trunc", "truncf", "copysign", "copysignf", "hypotf", "hypot", "cbrtf", "cbrt", "expm1f", "log1pf", "sinh", "cosh", "tanh", "sinhf", "coshf", "tanhf", "nextafterf", "rint", "rintf", "nearbyint", "nearbyintf"):
        return "libm", None

    return "bionic_libc", None


def extract_unity_jni_strings(elf_path: Path) -> dict[str, list[str]]:
    data = elf_path.read_bytes()
    unity_classes = sorted(set(m.decode("ascii") for m in re.findall(rb"com/unity3d/player/[A-Za-z0-9_/$]+", data)))
    android_classes = sorted(
        set(
            m.decode("ascii")
            for m in re.findall(rb"android/(?:app|content|os|view|hardware|media|graphics|provider|net|util)/[A-Za-z0-9_/$]+", data)
        )
    )
    return {
        "unity_player_classes_count": len(unity_classes),
        "unity_player_classes": unity_classes,
        "android_framework_classes_count": len(android_classes),
        "android_framework_classes_sample": android_classes[:60],
    }


def analyze_binary(
    name: str,
    elf_path: Path,
    readelf: Path,
    nm: Path,
    ohos_syms: dict[str, set[str]],
) -> dict[str, Any]:
    dyn = parse_dynamic(readelf, elf_path)
    undef, exports = parse_symbols(nm, elf_path, dynamic=True)

    ohos_libc = ohos_syms.get("libc.so", set())
    ohos_all = set().union(*ohos_syms.values()) if ohos_syms else set()

    by_category: dict[str, list[str]] = {}
    by_abi_risk: dict[str, list[str]] = {}
    missing_from_ohos_sysroot: list[dict[str, str]] = []
    present_in_ohos_libc: list[str] = []

    for item in undef:
        s = item["name"]
        v = item["version"]
        cat, risk = classify_symbol(s, v)
        by_category.setdefault(cat, []).append(s)
        if risk:
            by_abi_risk.setdefault(risk, []).append(s)
        if s in ohos_libc:
            present_in_ohos_libc.append(s)
        if s not in ohos_all:
            missing_from_ohos_sysroot.append({"name": s, "version": v, "category": cat, "risk": risk or ""})

    jni_exports = [e for e in exports if e == "JNI_OnLoad" or e == "JNI_OnUnload" or e.startswith("Java_")]

    return {
        "file": str(elf_path),
        "size_bytes": elf_path.stat().st_size,
        "dynamic": dyn,
        "undefined_total": len(undef),
        "present_in_ohos_libc_by_name_count": len(present_in_ohos_libc),
        "missing_from_ohos_sysroot_count": len(missing_from_ohos_sysroot),
        "by_category_counts": {k: len(v) for k, v in sorted(by_category.items())},
        "abi_risk_groups": {k: {"count": len(v), "symbols": sorted(v)} for k, v in sorted(by_abi_risk.items())},
        "missing_from_ohos_sysroot": missing_from_ohos_sysroot,
        "jni_exports": jni_exports,
        "exported_symbol_count": len(exports),
        "jni_strings": extract_unity_jni_strings(elf_path),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Scan Unity 6 Android ARM64 libunity.so & libmain.so symbols.")
    parser.add_argument("--out", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()

    env = load_dotenv(REPO_ROOT / ".env")
    ohos_sdk = Path(env.get("OHOS_SDK_HOME") or r"C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony")
    unity_dir = Path(env["UNITY6_EDITOR_DIR"])

    readelf = ohos_sdk / "native" / "llvm" / "bin" / "llvm-readelf.exe"
    nm = ohos_sdk / "native" / "llvm" / "bin" / "llvm-nm.exe"
    sysroot = ohos_sdk / "native" / "sysroot"

    libs_dir = unity_dir / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Release" / "Libs" / "arm64-v8a"
    static_dir = unity_dir / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Release" / "StaticLibs" / "arm64-v8a"

    ohos_syms = load_ohos_exported_symbols(nm, sysroot)

    report: dict[str, Any] = {
        "unity_editor_dir": str(unity_dir),
        "ohos_sysroot_libs_checked": {k: len(v) for k, v in ohos_syms.items()},
        "binaries": {},
    }

    for fname in ("libmain.so", "libunity.so"):
        p = libs_dir / fname
        if not p.is_file():
            raise FileNotFoundError(f"Missing {p}")
        report["binaries"][fname] = analyze_binary(fname, p, readelf, nm, ohos_syms)

    # Also check baselib.a undefined symbols to guide C++ ABI decision
    baselib = static_dir / "baselib.a"
    if baselib.is_file():
        u_base, _ = parse_symbols(nm, baselib, dynamic=False)
        report["baselib_a"] = {
            "file": str(baselib),
            "size_bytes": baselib.stat().st_size,
            "undefined_count": len(u_base),
            "undefined_symbols": [x["name"] for x in u_base],
        }

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print("=" * 72)
    print(f"Route B Symbol Surface Scan written to: {args.out}")
    print("=" * 72)
    for fname, info in report["binaries"].items():
        print(f"\n[{fname}] ({info['size_bytes'] / (1024*1024):.2f} MB)")
        print(f"  DT_SONAME      : {info['dynamic']['soname']}")
        print(f"  DT_NEEDED      : {info['dynamic']['dt_needed']}")
        print(f"  DT_VERNEED     : {info['dynamic']['verneeds']}")
        print(f"  LOAD Align     : {info['dynamic']['load_alignments_hex']}")
        print(f"  Undef Total    : {info['undefined_total']} (name-match OHOS libc: {info['present_in_ohos_libc_by_name_count']}, MISSING from OHOS sysroot: {info['missing_from_ohos_sysroot_count']})")
        print(f"  By Category    : {info['by_category_counts']}")
        print(f"  ABI Risk Groups:")
        for rk, rv in info["abi_risk_groups"].items():
            print(f"    - {rk:28s}: {rv['count']:3d}  e.g. {rv['symbols'][:8]}")
        print(f"  JNI Exports    : {info['jni_exports'][:10]} (total {len(info['jni_exports'])})")
        print(f"  Unity Classes  : {info['jni_strings']['unity_player_classes_count']} | Android FW Classes: {info['jni_strings']['android_framework_classes_count']}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
