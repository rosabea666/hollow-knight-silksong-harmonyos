#!/usr/bin/env python3
"""
Phase 2 Step 2.2: Staging, Mono.Cecil weaving, IL2CPP AArch64 compilation,
patchelf relinking, and static ELF symbol closure verification.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "builder"))
sys.path.insert(0, str(REPO_ROOT / "builder" / "patch_assemblies"))

import compile_patches  # noqa: E402
import patchelf_relink  # noqa: E402

WOVEN_MODS_MANIFEST = REPO_ROOT / "build" / "woven_mod_assemblies.json"
MOD_WEAVER_REPORT = REPO_ROOT / "build" / "mod_weaver_report.json"
BEPINEX_MODS_DIR = REPO_ROOT / "mods" / "bepinex"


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


def resolve_env(env_file: dict[str, str]) -> dict[str, Path]:
    def pick(key: str, default: str = "") -> Path:
        v = os.environ.get(key) or env_file.get(key) or default
        if not v or not Path(v).exists():
            raise FileNotFoundError(f"Required path {key} not found: '{v}'")
        return Path(v).resolve()

    return {
        "game_dir": pick("SILKSONG_LINUX_DIR"),
        "unity_dir": pick("UNITY6_EDITOR_DIR"),
        "ndk_dir": pick("ANDROID_NDK_HOME"),
        "ohos_sdk": pick("OHOS_SDK_HOME", r"C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony"),
    }


def find_data_dir(game_dir: Path) -> Path:
    if (game_dir / "globalgamemanagers").is_file():
        return game_dir
    for p in sorted(game_dir.iterdir()):
        if p.is_dir() and (p / "globalgamemanagers").is_file():
            return p
    raise FileNotFoundError(f"No *_Data directory under {game_dir}")


def ensure_patcher_built() -> Path:
    csproj = REPO_ROOT / "builder" / "patch_assemblies" / "SilksongPatcher" / "SilksongPatcher.csproj"
    dll = csproj.parent / "bin" / "Release" / "net10.0" / "SilksongPatcher.dll"
    subprocess.run(
        ["dotnet", "build", str(csproj), "-c", "Release", "--nologo", "-v", "minimal", "-nodeReuse:false", "-p:UseSharedCompilation=false"],
        check=True,
    )
    if not dll.is_file():
        raise FileNotFoundError(f"SilksongPatcher.dll not produced at {dll}")
    return dll


def ensure_mod_weaver_built() -> Path:
    csproj = REPO_ROOT / "builder" / "mod_weaver" / "ModWeaver.csproj"
    dll = csproj.parent / "bin" / "Release" / "net10.0" / "ModWeaver.dll"
    subprocess.run(
        ["dotnet", "build", str(csproj), "-c", "Release", "--nologo", "-v", "minimal", "-nodeReuse:false", "-p:UseSharedCompilation=false"],
        check=True,
    )
    if not dll.is_file():
        raise FileNotFoundError(f"ModWeaver.dll not produced at {dll}")
    return dll


def discover_bepinex_mod_dlls(mods_dir: Path = BEPINEX_MODS_DIR) -> list[Path]:
    if not mods_dir.is_dir():
        return []
    found: list[Path] = []
    for p in mods_dir.rglob("*.dll"):
        if not p.is_file():
            continue
        rel_parts = p.relative_to(mods_dir).parts
        if any(part.startswith(".") for part in rel_parts):
            continue
        found.append(p)
    found.sort(key=lambda x: x.relative_to(mods_dir).as_posix().lower())
    return found


def weave_bepinex_mods(
    game_dir: Path,
    unity_dir: Path,
    patched_dir: Path,
    asm_dir: Path,
    mod_dlls: list[Path],
    report_path: Path = MOD_WEAVER_REPORT,
    force_shims: bool = False,
    strict_mods: bool = False,
) -> dict:
    if not mod_dlls:
        return {
            "bepinex_enabled": False,
            "extra_assemblies": [],
            "plugins": [],
            "failed_count": 0,
        }

    bepinex_dll, harmony_dll = compile_patches.compile_bepinex_shims(
        game_dir,
        unity_dir,
        REPO_ROOT / "build" / "bepinex_shims",
        input_system_dll=patched_dir / "Unity.InputSystem.dll",
        force=force_shims,
    )
    shutil.copy2(bepinex_dll, asm_dir / "BepInEx.dll")
    shutil.copy2(harmony_dll, asm_dir / "0Harmony.dll")

    weaver_dll = ensure_mod_weaver_built()
    report_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = ["dotnet", str(weaver_dll), "weave", "--assemblies", str(asm_dir), "--report", str(report_path)]
    for dll in mod_dlls:
        cmd.extend(["--mod", str(dll.resolve())])

    print(f"[build_il2cpp] Weaving {len(mod_dlls)} BepInEx DLL(s) with ModWeaver...")
    subprocess.run(cmd, check=True)

    report = json.loads(report_path.read_text(encoding="utf-8"))
    plugins = report.get("plugins", [])

    surviving_assemblies: list[str] = []
    failed_plugins: list[dict] = []
    for p in plugins:
        status = p.get("Status", "Failed")
        issues = p.get("Issues") or []
        unresolved = any("which this build does not have" in str(i) for i in issues)
        is_failed = (status == "Failed") or unresolved
        name = p.get("Name") or p.get("Assembly") or p.get("File")
        ver = p.get("Version") or ""
        guid = p.get("Guid") or ""
        patched_cnt = p.get("Patched", 0)
        label = f"{name} {ver}".strip() + (f" [{guid}]" if guid else "")
        print(f"  [mod-weaver] {p.get('File')}: {status} | {label} | patches={patched_cnt}")
        for issue in issues:
            print(f"    - {issue}")
        if is_failed:
            failed_plugins.append(p)
        else:
            asm_name = p.get("Assembly")
            if asm_name:
                dll_name = f"{asm_name}.dll"
                if dll_name not in surviving_assemblies:
                    surviving_assemblies.append(dll_name)

    if strict_mods and failed_plugins:
        bad_names = ", ".join(str(p.get("File")) for p in failed_plugins)
        raise RuntimeError(f"ModWeaver rejected {len(failed_plugins)} mod(s) under --strict-mods: {bad_names}")

    if not surviving_assemblies:
        # Clean out shims if every input DLL failed or was skipped (e.g. only BepInEx.dll dropped)
        for shim_name in ("BepInEx.dll", "0Harmony.dll"):
            sp = asm_dir / shim_name
            if sp.is_file():
                sp.unlink()
        print("[build_il2cpp] No surviving BepInEx plugins woven; continuing with clean game assemblies.")
        return {
            "bepinex_enabled": False,
            "extra_assemblies": [],
            "plugins": plugins,
            "failed_count": len(failed_plugins),
            "report_path": str(report_path),
        }

    extra_assemblies = ["BepInEx.dll", "0Harmony.dll", *surviving_assemblies]
    print(
        f"[build_il2cpp] BepInEx static weave ready: {len(surviving_assemblies)} plugin(s) woven, "
        f"{len(failed_plugins)} failed (report: {report_path})"
    )
    return {
        "bepinex_enabled": True,
        "extra_assemblies": extra_assemblies,
        "plugins": plugins,
        "failed_count": len(failed_plugins),
        "report_path": str(report_path),
    }


def stage_assemblies(
    game_dir: Path,
    unity_dir: Path,
    patched_dir: Path,
    asm_dir: Path,
    enable_bepinex_mods: bool = True,
    force_shims: bool = False,
    strict_mods: bool = False,
) -> list[Path]:
    data_dir = find_data_dir(game_dir)
    managed_dir = data_dir / "Managed"
    bcl_dir = unity_dir / "Data" / "MonoBleedingEdge" / "lib" / "mono" / "unityaot-linux"
    engine_dir = unity_dir / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Managed"

    if asm_dir.exists():
        shutil.rmtree(asm_dir)
    asm_dir.mkdir(parents=True, exist_ok=True)

    counts = {"bcl": 0, "engine": 0, "depot": 0, "override": 0, "added": 0}
    for key, src_dir in (("bcl", bcl_dir), ("engine", engine_dir), ("depot", managed_dir)):
        for dll in sorted(src_dir.glob("*.dll")):
            dst = asm_dir / dll.name
            if dst.exists():
                continue
            shutil.copy2(dll, dst)
            counts[key] += 1

    for dll in sorted(patched_dir.glob("*.dll")):
        dst = asm_dir / dll.name
        if dst.exists():
            counts["override"] += 1
        else:
            counts["added"] += 1
        shutil.copy2(dll, dst)

    print(
        f"[build_il2cpp] Staged assemblies: bcl={counts['bcl']}, engine={counts['engine']}, "
        f"depot={counts['depot']}, override={counts['override']}, added={counts['added']} "
        f"(total={len(list(asm_dir.glob('*.dll')))})"
    )

    patcher_dll = ensure_patcher_built()
    ac_dll = asm_dir / "Assembly-CSharp.dll"
    io_dll = asm_dir / "SilksongIo.dll"
    subprocess.run(["dotnet", str(patcher_dll), "redirect-file-replace", str(ac_dll), str(io_dll)], check=True)
    subprocess.run(["dotnet", str(patcher_dll), "weave-builtin", str(asm_dir)], check=True)

    mod_dlls = discover_bepinex_mod_dlls() if enable_bepinex_mods else []
    woven_info = weave_bepinex_mods(
        game_dir,
        unity_dir,
        patched_dir,
        asm_dir,
        mod_dlls,
        report_path=MOD_WEAVER_REPORT,
        force_shims=force_shims,
        strict_mods=strict_mods,
    )
    WOVEN_MODS_MANIFEST.parent.mkdir(parents=True, exist_ok=True)
    WOVEN_MODS_MANIFEST.write_text(json.dumps(woven_info, indent=2) + "\n", encoding="utf-8")

    return sorted(asm_dir.glob("*.dll"))


def hash_assembly_set(dlls: list[Path]) -> str:
    h = hashlib.sha256()
    for d in dlls:
        h.update(f"{d.name}:".encode("utf-8"))
        h.update(d.read_bytes())
    return h.hexdigest()


def run_convert_to_cpp(il2cpp_exe: Path, dlls: list[Path], cpp_dir: Path, data_dir: Path, jobs: int, force: bool) -> None:
    sig = hash_assembly_set(dlls)
    done_marker = cpp_dir.parent / "il2cpp_convert.sha256"
    metadata_file = data_dir / "Metadata" / "global-metadata.dat"

    if (
        not force
        and done_marker.is_file()
        and done_marker.read_text(encoding="utf-8").strip() == sig
        and metadata_file.is_file()
        and metadata_file.stat().st_size > 0
        and any(cpp_dir.glob("*.cpp"))
    ):
        print("[build_il2cpp] --convert-to-cpp up-to-date (cached)")
        return

    if done_marker.exists():
        done_marker.unlink()
    if cpp_dir.exists():
        shutil.rmtree(cpp_dir)
    if data_dir.exists():
        shutil.rmtree(data_dir)
    cpp_dir.mkdir(parents=True, exist_ok=True)
    data_dir.mkdir(parents=True, exist_ok=True)

    rsp_file = cpp_dir.parent / "il2cpp_convert.rsp"
    rsp_args = ["--convert-to-cpp"]
    for d in dlls:
        rsp_args.append(f"--assembly={d.as_posix()}")
    rsp_args.extend([
        f"--generatedcppdir={cpp_dir.as_posix()}",
        f"--data-folder={data_dir.as_posix()}",
        "--dotnetprofile=unityaot-linux",
        "--emit-null-checks",
        "--enable-array-bounds-check",
        "--static-lib-il2-cpp",
        f"--jobs={jobs}",
    ])
    rsp_file.write_text("\n".join(rsp_args) + "\n", encoding="utf-8")

    print(f"[build_il2cpp] Running il2cpp --convert-to-cpp across {len(dlls)} assemblies (jobs={jobs})...")
    t0 = time.time()
    proc = subprocess.run([str(il2cpp_exe), f"@{rsp_file}"], cwd=str(il2cpp_exe.parent))
    if proc.returncode != 0 or not metadata_file.is_file() or metadata_file.stat().st_size == 0:
        raise RuntimeError(f"il2cpp --convert-to-cpp failed (exit {proc.returncode})")

    cpp_cnt = len(list(cpp_dir.glob("*.cpp")))
    c_cnt = len(list(cpp_dir.glob("*.c")))
    done_marker.write_text(sig, encoding="utf-8")
    print(f"[build_il2cpp] Converted in {time.time() - t0:.1f}s: {cpp_cnt} .cpp, {c_cnt} .c, metadata={metadata_file.stat().st_size / (1024*1024):.2f} MB")


def run_compile_cpp(
    il2cpp_exe: Path,
    unity_dir: Path,
    ndk_dir: Path,
    cpp_dir: Path,
    data_dir: Path,
    cache_dir: Path,
    raw_so: Path,
    jobs: int,
) -> Path:
    baselib_dir = unity_dir / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Release" / "StaticLibs" / "arm64-v8a"
    if not (baselib_dir / "baselib.a").is_file():
        raise FileNotFoundError(f"baselib.a missing under {baselib_dir}")

    raw_so.parent.mkdir(parents=True, exist_ok=True)
    cache_dir.mkdir(parents=True, exist_ok=True)

    args = [
        str(il2cpp_exe),
        "--compile-cpp",
        "--platform=Android",
        "--architecture=arm64",
        f"--outputpath={raw_so.as_posix()}",
        f"--baselib-directory={baselib_dir.as_posix()}",
        "--incremental-g-c-time-slice=3",
        "--configuration=Release",
        "--dotnetprofile=unityaot-linux",
        "--print-command-line",
        "--static-lib-il2-cpp",
        f"--data-folder={data_dir.as_posix()}",
        f"--generatedcppdir={cpp_dir.as_posix()}",
        f"--cachedirectory={cache_dir.as_posix()}",
        f"--tool-chain-path={ndk_dir.as_posix()}",
        f"--jobs={jobs}",
        f"--bee-jobs={jobs}",
    ]

    print(f"[build_il2cpp] Running il2cpp --compile-cpp (Android ARM64, NDK={ndk_dir.name}, jobs={jobs})...")
    t0 = time.time()
    proc = subprocess.run(args, cwd=str(il2cpp_exe.parent))
    if proc.returncode != 0:
        raise RuntimeError(f"il2cpp --compile-cpp failed (exit {proc.returncode})")

    # Unity writes libil2cpp.so and sometimes libil2cpp.dbg.so / libil2cpp.sym.so
    if not raw_so.is_file():
        raise FileNotFoundError(f"Expected output libil2cpp.so not found at {raw_so}")

    # Ensure stripped release binary for HarmonyOS HAP packaging
    strip_tool = ndk_dir / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64" / "bin" / "llvm-objcopy.exe"
    stripped_so = raw_so.with_name("libil2cpp.stripped.so")
    if strip_tool.is_file():
        subprocess.run([str(strip_tool), "--strip-all-gnu", str(raw_so), str(stripped_so)], check=True)
        print(
            f"[build_il2cpp] Compiled in {time.time() - t0:.1f}s: "
            f"raw={raw_so.stat().st_size / (1024*1024):.2f} MB, stripped={stripped_so.stat().st_size / (1024*1024):.2f} MB"
        )
        return stripped_so

    print(f"[build_il2cpp] Compiled in {time.time() - t0:.1f}s: {raw_so.stat().st_size / (1024*1024):.2f} MB")
    return raw_so


def verify_symbol_closure(ohos_sdk: Path, libs_dir: Path) -> None:
    llvm_nm = ohos_sdk / "native" / "llvm" / "bin" / "llvm-nm.exe"
    llvm_readelf = ohos_sdk / "native" / "llvm" / "bin" / "llvm-readelf.exe"
    sysroot_libs = ohos_sdk / "native" / "sysroot" / "usr" / "lib" / "aarch64-linux-ohos"

    # Build set of symbols exported by OHOS sysroot libs & our native-shim libs
    provided: set[str] = set()
    # 1. Check built native-shim outputs under ohos-shell/entry/libs/arm64-v8a or build/intermediates
    shim_candidates = list(libs_dir.glob("*.so"))
    cxx_libs = list((REPO_ROOT / "ohos-shell" / "entry" / "build" / "default" / "intermediates" / "libs" / "default" / "arm64-v8a").glob("*.so"))
    for p in [*shim_candidates, *cxx_libs]:
        if p.name in ("libunity.so", "libil2cpp.so", "libmain.so"):
            continue
        out = subprocess.check_output([str(llvm_nm), "-D", "--defined-only", str(p)], text=True, encoding="utf-8", errors="replace")
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3:
                provided.add(parts[-1].split("@")[0])

    # 2. OHOS sysroot libc.so / libm.so / libdl.so / libz.so / libEGL.so
    for syslib in ("libc.so", "libm.so", "libdl.so", "libz.so", "libEGL.so", "libGLESv3.so"):
        sp = sysroot_libs / syslib
        if not sp.is_file():
            continue
        out = subprocess.check_output([str(llvm_nm), "-D", "--defined-only", str(sp)], text=True, encoding="utf-8", errors="replace")
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3:
                provided.add(parts[-1].split("@")[0])

    if not any("b_sigact" in s for s in provided):
        print("[build_il2cpp] NOTE: libb.so/libohand.so not yet built into intermediates; skipping shim symbol cross-check until hvigor builds native-shim.")
        return

    unresolved_all: dict[str, list[str]] = {}
    for target_name in ("libmain.so", "libunity.so", "libil2cpp.so"):
        tp = libs_dir / target_name
        if not tp.is_file():
            continue
        dyn = subprocess.check_output([str(llvm_readelf), "-d", str(tp)], text=True, encoding="utf-8", errors="replace")
        needed = [l.strip() for l in dyn.splitlines() if "(NEEDED)" in l]
        print(f"[verify] {target_name} DT_NEEDED: {needed}")
        undef_out = subprocess.check_output([str(llvm_nm), "-Du", str(tp)], text=True, encoding="utf-8", errors="replace")
        missing = []
        for line in undef_out.splitlines():
            parts = line.split()
            if not parts:
                continue
            sym = parts[-1].split("@")[0]
            # Weak symbols ('w') are allowed to be missing
            if len(parts) >= 2 and parts[-2] == "w":
                continue
            if sym not in provided:
                missing.append(sym)
        if missing:
            unresolved_all[target_name] = missing

    if unresolved_all:
        for k, v in unresolved_all.items():
            print(f"[verify] UNRESOLVED in {k} ({len(v)}): {v[:30]}", file=sys.stderr)
        raise RuntimeError("Static ELF symbol closure check found unresolved symbols!")
    print("[verify] Static symbol closure PASSED (0 unresolved symbols across libmain/libunity/libil2cpp).")


def stage_and_relink_route_b(unity_dir: Path, il2cpp_so: Path, libs_out: Path, ohos_sdk: Path, verify: bool = True) -> None:
    android_libs = unity_dir / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Release" / "Libs" / "arm64-v8a"
    libs_out.mkdir(parents=True, exist_ok=True)

    sources = {
        "libmain.so": android_libs / "libmain.so",
        "libunity.so": android_libs / "libunity.so",
        "libil2cpp.so": il2cpp_so,
    }
    for name, src in sources.items():
        if not src.is_file():
            raise FileNotFoundError(f"Missing {name} at {src}")
        dst = libs_out / name
        res = patchelf_relink.relink_elf(src, dst, patchelf_relink.DEFAULT_ROUTE_B_MAP)
        print(
            f"[build_il2cpp] Relinked {name} ({dst.stat().st_size / (1024*1024):.2f} MB): "
            f"{res['orig_needed']} -> {res['final_needed']} (renamed={len(res['renamed_syms'])})"
        )

    if verify:
        verify_symbol_closure(ohos_sdk, libs_out)


def main() -> int:
    parser = argparse.ArgumentParser(description="Compile Silksong Managed -> libil2cpp.so and relink for HarmonyOS Route B.")
    parser.add_argument("--force-patches", action="store_true")
    parser.add_argument("--force-convert", action="store_true")
    parser.add_argument("--no-bepinex-mods", action="store_true", help="Ignore mods/bepinex/*.dll during this build")
    parser.add_argument("--strict-mods", action="store_true", help="Abort build before IL2CPP if any BepInEx mod fails weaving")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 8)
    parser.add_argument("--skip-verify", action="store_true", help="Skip symbol closure check (run after hvigor builds native-shim)")
    args = parser.parse_args()

    env = resolve_env(load_dotenv(REPO_ROOT / ".env"))
    patched_dir = compile_patches.compile_all(env["game_dir"], env["unity_dir"], REPO_ROOT / "build" / "patched_assemblies", force=args.force_patches)

    asm_dir = REPO_ROOT / "build" / "il2cpp_asm"
    dlls = stage_assemblies(
        env["game_dir"],
        env["unity_dir"],
        patched_dir,
        asm_dir,
        enable_bepinex_mods=not args.no_bepinex_mods,
        force_shims=args.force_patches,
        strict_mods=args.strict_mods,
    )

    il2cpp_exe = env["unity_dir"] / "Data" / "il2cpp" / "build" / "deploy" / "il2cpp.exe"
    cpp_dir = REPO_ROOT / "build" / "il2cpp_cpp"
    data_dir = REPO_ROOT / "build" / "il2cpp_data"
    cache_dir = REPO_ROOT / "build" / "il2cpp_cache"
    raw_so = REPO_ROOT / "build" / "il2cpp_raw" / "libil2cpp.so"

    run_convert_to_cpp(il2cpp_exe, dlls, cpp_dir, data_dir, args.jobs, force=args.force_convert)
    stripped_so = run_compile_cpp(il2cpp_exe, env["unity_dir"], env["ndk_dir"], cpp_dir, data_dir, cache_dir, raw_so, args.jobs)

    libs_out = REPO_ROOT / "ohos-shell" / "entry" / "libs" / "arm64-v8a"
    stage_and_relink_route_b(env["unity_dir"], stripped_so, libs_out, env["ohos_sdk"], verify=not args.skip_verify)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
