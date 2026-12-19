#!/usr/bin/env python3
"""
Compiles HarmonyOS Route B managed patch assemblies:
  1. Unity.InputSystem.dll (rebuilt for UNITY_ANDROID from Unity 6000.0.61f1's bundled tarball)
  2. SilksongIo.dll        (SafeIo.cs — standalone assembly to avoid circular refs with Assembly-CSharp)
  3. SilksongPatches.dll   (HarmonyOS runtime patches in patches/src/)

Uses Unity 6's bundled Roslyn (`Data/DotNetSdkRoslyn/csc.dll`) via `dotnet`,
with SHA-256 input caching so unchanged assemblies are not rebuilt.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent.parent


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


def resolve_paths(env_file: dict[str, str], game_dir_arg: Path | None, unity_dir_arg: Path | None) -> tuple[Path, Path]:
    game_str = str(game_dir_arg) if game_dir_arg else (os.environ.get("SILKSONG_LINUX_DIR") or env_file.get("SILKSONG_LINUX_DIR", ""))
    unity_str = str(unity_dir_arg) if unity_dir_arg else (os.environ.get("UNITY6_EDITOR_DIR") or env_file.get("UNITY6_EDITOR_DIR", ""))
    if not game_str or not Path(game_str).is_dir():
        raise FileNotFoundError(f"SILKSONG_LINUX_DIR missing/invalid: {game_str}")
    if not unity_str or not Path(unity_str).is_dir():
        raise FileNotFoundError(f"UNITY6_EDITOR_DIR missing/invalid: {unity_str}")
    return Path(game_str).resolve(), Path(unity_str).resolve()


def find_data_dir(game_dir: Path) -> Path:
    if (game_dir / "globalgamemanagers").is_file():
        return game_dir
    for p in sorted(game_dir.iterdir()):
        if p.is_dir() and (p / "globalgamemanagers").is_file():
            return p
    raise FileNotFoundError(f"No *_Data directory found under {game_dir}")


def extract_input_system(unity_dir: Path, extract_dir: Path) -> Path:
    marker = extract_dir / ".extracted"
    is_dir = extract_dir / "package" / "InputSystem"
    if marker.is_file() and is_dir.is_dir():
        return is_dir

    pm_dir = unity_dir / "Data" / "Resources" / "PackageManager" / "Editor"
    matches = sorted(pm_dir.glob("com.unity.inputsystem-*.tgz"))
    if not matches:
        raise FileNotFoundError(f"com.unity.inputsystem-*.tgz not found under {pm_dir}")
    tgz = matches[0]
    if extract_dir.exists():
        shutil.rmtree(extract_dir)
    extract_dir.mkdir(parents=True, exist_ok=True)
    print(f"[compile_patches] Extracting {tgz.name} -> {extract_dir}")
    with tarfile.open(tgz, "r:gz") as tf:
        tf.extractall(extract_dir)
    marker.write_text(tgz.name, encoding="utf-8")
    return is_dir


def input_system_defines() -> list[str]:
    defs = [
        "UNITY_ANDROID",
        "UNITY_ANDROID_API",
        "ENABLE_INPUT_SYSTEM",
        "UNITY_INPUT_SYSTEM_ENABLE_UI",
        "UNITY_INPUT_SYSTEM_ENABLE_PHYSICS",
        "UNITY_INPUT_SYSTEM_ENABLE_PHYSICS2D",
        "UNITY_INPUT_SYSTEM_ENABLE_XR",
        "UNITY_INPUT_SYSTEM_ENABLE_VR",
        "UNITY_INPUT_SYSTEM_ENABLE_ANALYTICS",
        "HAS_SET_LOCAL_POSITION_AND_ROTATION",
        "UNITY_INPUT_SYSTEM_PROJECT_WIDE_ACTIONS",
        "UNITY_INPUT_SYSTEM_INPUT_ACTIONS_EDITOR_AUTO_SAVE_ON_FOCUS_LOST",
        "UNITY_INPUT_SYSTEM_PLATFORM_SCROLL_DELTA",
        "UNITY_INPUT_SYSTEM_INPUT_MODULE_SCROLL_DELTA",
        "UNITY_INPUT_SYSTEM_SENDPOINTERHOVERTOPARENT",
        "ENABLE_VR",
        "ENABLE_XR",
        "ENABLE_MONO",
        "NET_STANDARD_2_1",
        "NET_STANDARD",
    ]
    for year in range(2017, 2024):
        for stream in range(1, 4):
            defs.append(f"UNITY_{year}_{stream}_OR_NEWER")
        defs.append(f"UNITY_{year}_OR_NEWER")
    defs.extend(["UNITY_6000_0_OR_NEWER", "UNITY_6000_OR_NEWER"])
    return defs


def hash_inputs(defines: str, refs: list[Path], srcs: list[Path]) -> str:
    h = hashlib.sha256()
    h.update(defines.encode("utf-8"))
    for p in refs:
        st = p.stat()
        h.update(f"R:{p.name}:{st.st_size}:{st.st_mtime_ns}\n".encode("utf-8"))
    for p in srcs:
        h.update(f"S:{p.name}:".encode("utf-8"))
        h.update(p.read_bytes())
    return h.hexdigest()


def run_csc(csc_dll: Path, rsp_path: Path, out_dll: Path, refs: list[Path], srcs: list[Path], defines: list[str], nowarns: str, unsafe: bool) -> None:
    rsp_lines = [
        "-target:library",
        f'-out:"{out_dll}"',
        "-optimize+",
        "-nostdlib+",
        "-noconfig",
        "-langversion:9.0",
        "-deterministic+",
        f"-nowarn:{nowarns}",
        f"-define:{';'.join(defines)}",
    ]
    if unsafe:
        rsp_lines.append("-unsafe+")
    for r in refs:
        rsp_lines.append(f'-reference:"{r}"')
    for s in srcs:
        rsp_lines.append(f'"{s}"')

    rsp_path.parent.mkdir(parents=True, exist_ok=True)
    out_dll.parent.mkdir(parents=True, exist_ok=True)
    rsp_path.write_text("\n".join(rsp_lines) + "\n", encoding="utf-8")

    proc = subprocess.run(["dotnet", str(csc_dll), f"@{rsp_path}"], capture_output=True, text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0 or not out_dll.is_file() or out_dll.stat().st_size == 0:
        print(proc.stdout, file=sys.stderr)
        print(proc.stderr, file=sys.stderr)
        raise RuntimeError(f"csc failed building {out_dll.name} (exit {proc.returncode})")


def compile_all(game_dir: Path, unity_dir: Path, out_dir: Path, force: bool = False) -> Path:
    data_dir = find_data_dir(game_dir)
    managed_dir = data_dir / "Managed"
    bcl_dir = unity_dir / "Data" / "MonoBleedingEdge" / "lib" / "mono" / "unityaot-linux"
    engine_dir = unity_dir / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Managed"
    csc_dll = unity_dir / "Data" / "DotNetSdkRoslyn" / "csc.dll"

    for req in (managed_dir, bcl_dir, engine_dir, csc_dll):
        if not req.exists():
            raise FileNotFoundError(f"Missing required path: {req}")

    out_dir.mkdir(parents=True, exist_ok=True)
    work_dir = REPO_ROOT / "build" / "patch_work"
    work_dir.mkdir(parents=True, exist_ok=True)

    # 1. Unity.InputSystem.dll (Android gamepad support enabled)
    is_root = extract_input_system(unity_dir, REPO_ROOT / "build" / "inputsystem_src")
    nested_asmdef_dirs = [
        p.parent for p in is_root.rglob("*.asmdef")
        if p.resolve() != (is_root / "Unity.InputSystem.asmdef").resolve()
    ]
    is_srcs = sorted(
        p for p in is_root.rglob("*.cs")
        if not any(p.is_relative_to(nd) for nd in nested_asmdef_dirs)
    )

    seen: set[str] = {"Unity.InputSystem.dll"}
    is_refs: list[Path] = []
    for d in (bcl_dir, engine_dir):
        for dll in sorted(d.glob("*.dll")):
            if dll.name not in seen:
                seen.add(dll.name)
                is_refs.append(dll)
    for extra in ("UnityEngine.UI.dll", "netstandard.dll"):
        p = managed_dir / extra
        if p.is_file() and extra not in seen:
            seen.add(extra)
            is_refs.append(p)

    is_defs = input_system_defines()
    is_out = out_dir / "Unity.InputSystem.dll"
    is_sig = hash_inputs(";".join(is_defs), is_refs, is_srcs)
    is_stamp = work_dir / "Unity.InputSystem.sha256"
    if force or not is_out.is_file() or not is_stamp.is_file() or is_stamp.read_text() != is_sig:
        print(f"[compile_patches] Compiling Unity.InputSystem.dll ({len(is_srcs)} sources)...")
        run_csc(csc_dll, work_dir / "inputsystem.rsp", is_out, is_refs, is_srcs, is_defs, "0169,0414,0649,3021,0067", unsafe=True)
        is_stamp.write_text(is_sig, encoding="utf-8")
    else:
        print("[compile_patches] Unity.InputSystem.dll up-to-date (cached)")

    # 2. SilksongIo.dll (no reference to Assembly-CSharp to avoid cycles)
    io_srcs = sorted((REPO_ROOT / "patches" / "io").rglob("*.cs"))
    seen_io: set[str] = set()
    io_refs: list[Path] = []
    for d in (bcl_dir, engine_dir):
        for dll in sorted(d.glob("*.dll")):
            if dll.name not in seen_io:
                seen_io.add(dll.name)
                io_refs.append(dll)
    ns_dll = managed_dir / "netstandard.dll"
    if ns_dll.is_file() and "netstandard.dll" not in seen_io:
        io_refs.append(ns_dll)

    io_defs = ["UNITY_ANDROID"]
    io_out = out_dir / "SilksongIo.dll"
    io_sig = hash_inputs(";".join(io_defs), io_refs, io_srcs)
    io_stamp = work_dir / "SilksongIo.sha256"
    if force or not io_out.is_file() or not io_stamp.is_file() or io_stamp.read_text() != io_sig:
        print(f"[compile_patches] Compiling SilksongIo.dll ({len(io_srcs)} sources)...")
        run_csc(csc_dll, work_dir / "silksong_io.rsp", io_out, io_refs, io_srcs, io_defs, "0169,0414,0649", unsafe=False)
        io_stamp.write_text(io_sig, encoding="utf-8")
    else:
        print("[compile_patches] SilksongIo.dll up-to-date (cached)")

    # 3. SilksongPatches.dll (compiled against rebuilt Unity.InputSystem.dll + depot Managed)
    patch_srcs = sorted((REPO_ROOT / "patches" / "src").rglob("*.cs"))
    seen_p: set[str] = {"Unity.InputSystem.dll"}
    patch_refs: list[Path] = [is_out]
    for d in (bcl_dir, engine_dir, managed_dir):
        for dll in sorted(d.glob("*.dll")):
            if dll.name not in seen_p:
                seen_p.add(dll.name)
                patch_refs.append(dll)

    patch_defs = ["UNITY_ANDROID", "ENABLE_INPUT_SYSTEM"]
    patch_out = out_dir / "SilksongPatches.dll"
    patch_sig = hash_inputs(";".join(patch_defs), patch_refs, patch_srcs)
    patch_stamp = work_dir / "SilksongPatches.sha256"
    if force or not patch_out.is_file() or not patch_stamp.is_file() or patch_stamp.read_text() != patch_sig:
        print(f"[compile_patches] Compiling SilksongPatches.dll ({len(patch_srcs)} sources)...")
        run_csc(csc_dll, work_dir / "silksong_patches.rsp", patch_out, patch_refs, patch_srcs, patch_defs, "0169,0414,0649", unsafe=True)
        patch_stamp.write_text(patch_sig, encoding="utf-8")
    else:
        print("[compile_patches] SilksongPatches.dll up-to-date (cached)")

    # 4. Optional PC-side user static C# mods (`mods/csharp/**/*.cs` -> SilksongUserMods.dll + prebuilt `mods/csharp/*.dll`)
    user_mods_dir = REPO_ROOT / "mods" / "csharp"
    user_mod_out = out_dir / "SilksongUserMods.dll"
    user_mod_stamp = work_dir / "SilksongUserMods.sha256"
    user_cs_srcs = sorted(user_mods_dir.rglob("*.cs")) if user_mods_dir.is_dir() else []
    if user_cs_srcs:
        mod_refs: list[Path] = [is_out, patch_out]
        seen_m: set[str] = {"Unity.InputSystem.dll", "SilksongPatches.dll"}
        for d in (bcl_dir, engine_dir, managed_dir):
            for dll in sorted(d.glob("*.dll")):
                if dll.name not in seen_m:
                    seen_m.add(dll.name)
                    mod_refs.append(dll)
        # Also allow user `.cs` mods to reference prebuilt user `.dll`s in mods/csharp/
        user_prebuilt = sorted(user_mods_dir.glob("*.dll"))
        for dll in user_prebuilt:
            if dll.name not in seen_m:
                seen_m.add(dll.name)
                mod_refs.append(dll)

        mod_defs = ["UNITY_ANDROID", "ENABLE_INPUT_SYSTEM", "HARMONYOS_SILKSONG_MOD"]
        mod_sig = hash_inputs(";".join(mod_defs), mod_refs, user_cs_srcs)
        if force or not user_mod_out.is_file() or not user_mod_stamp.is_file() or user_mod_stamp.read_text() != mod_sig:
            print(f"[compile_patches] Compiling SilksongUserMods.dll ({len(user_cs_srcs)} user mod source(s))...")
            run_csc(csc_dll, work_dir / "silksong_user_mods.rsp", user_mod_out, mod_refs, user_cs_srcs, mod_defs, "0169,0414,0649", unsafe=True)
            user_mod_stamp.write_text(mod_sig, encoding="utf-8")
        else:
            print("[compile_patches] SilksongUserMods.dll up-to-date (cached)")
    else:
        if user_mod_out.is_file():
            user_mod_out.unlink()
        if user_mod_stamp.is_file():
            user_mod_stamp.unlink()

    # Sync any prebuilt user mod DLLs (`mods/csharp/*.dll`) cleanly into out_dir
    prebuilt_manifest = work_dir / "user_prebuilt_dlls.txt"
    prev_prebuilt = set(prebuilt_manifest.read_text(encoding="utf-8").splitlines()) if prebuilt_manifest.is_file() else set()
    cur_prebuilt_names: list[str] = []
    if user_mods_dir.is_dir():
        for dll in sorted(user_mods_dir.glob("*.dll")):
            if dll.name in ("Unity.InputSystem.dll", "SilksongIo.dll", "SilksongPatches.dll", "SilksongUserMods.dll"):
                continue
            shutil.copy2(dll, out_dir / dll.name)
            cur_prebuilt_names.append(dll.name)
    for stale_name in prev_prebuilt - set(cur_prebuilt_names):
        stale_path = out_dir / stale_name
        if stale_path.is_file():
            stale_path.unlink()
    prebuilt_manifest.write_text("\n".join(cur_prebuilt_names), encoding="utf-8")

    extra_mod_msg = ""
    if user_mod_out.is_file():
        extra_mod_msg += f", SilksongUserMods.dll={user_mod_out.stat().st_size//1024}KB"
    if cur_prebuilt_names:
        extra_mod_msg += f", prebuiltMods={len(cur_prebuilt_names)}"
    print(
        f"[compile_patches] OK: Unity.InputSystem.dll={is_out.stat().st_size//1024}KB, "
        f"SilksongIo.dll={io_out.stat().st_size//1024}KB, "
        f"SilksongPatches.dll={patch_out.stat().st_size//1024}KB{extra_mod_msg}"
    )
    return out_dir


def compile_bepinex_shims(
    game_dir: Path,
    unity_dir: Path,
    out_dir: Path,
    input_system_dll: Path | None = None,
    force: bool = False,
) -> tuple[Path, Path]:
    """Compile HarmonyOS build-time BepInEx.dll and 0Harmony.dll shims."""
    data_dir = find_data_dir(game_dir)
    managed_dir = data_dir / "Managed"
    bcl_dir = unity_dir / "Data" / "MonoBleedingEdge" / "lib" / "mono" / "unityaot-linux"
    engine_dir = unity_dir / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Managed"
    csc_dll = unity_dir / "Data" / "DotNetSdkRoslyn" / "csc.dll"
    shim_src_root = REPO_ROOT / "builder" / "bepinex_shim" / "src"

    for req in (managed_dir, bcl_dir, engine_dir, csc_dll, shim_src_root):
        if not req.exists():
            raise FileNotFoundError(f"Missing required path: {req}")

    out_dir.mkdir(parents=True, exist_ok=True)
    work_dir = REPO_ROOT / "build" / "patch_work"
    work_dir.mkdir(parents=True, exist_ok=True)

    seen: set[str] = set()
    refs: list[Path] = []
    if input_system_dll is not None and input_system_dll.is_file():
        seen.add("Unity.InputSystem.dll")
        refs.append(input_system_dll)
    for d in (bcl_dir, engine_dir, managed_dir):
        for dll in sorted(d.glob("*.dll")):
            if dll.name in ("BepInEx.dll", "0Harmony.dll"):
                continue
            if dll.name not in seen:
                seen.add(dll.name)
                refs.append(dll)

    defs = ["UNITY_ANDROID", "ENABLE_INPUT_SYSTEM"]
    nowarns = "0169,0414,0649,0067,0108,0114,0436"

    outputs: list[Path] = []
    for asm_name, subdir in (("BepInEx", "bepinex"), ("0Harmony", "harmony")):
        srcs = sorted((shim_src_root / subdir).rglob("*.cs"))
        if not srcs:
            raise FileNotFoundError(f"No C# sources found under {shim_src_root / subdir}")
        out_dll = out_dir / f"{asm_name}.dll"
        stamp = work_dir / f"{asm_name}.sha256"
        sig = hash_inputs(";".join(defs), refs, srcs)
        if force or not out_dll.is_file() or not stamp.is_file() or stamp.read_text(encoding="utf-8") != sig:
            print(f"[compile_patches] Compiling {asm_name}.dll ({len(srcs)} sources)...")
            run_csc(csc_dll, work_dir / f"{asm_name.lower()}.rsp", out_dll, refs, srcs, defs, nowarns, unsafe=False)
            stamp.write_text(sig, encoding="utf-8")
        else:
            print(f"[compile_patches] {asm_name}.dll up-to-date (cached)")
        outputs.append(out_dll)

    print(
        f"[compile_patches] OK shims: BepInEx.dll={outputs[0].stat().st_size//1024}KB, "
        f"0Harmony.dll={outputs[1].stat().st_size//1024}KB"
    )
    return outputs[0], outputs[1]


def main() -> int:
    parser = argparse.ArgumentParser(description="Compile HarmonyOS Route B managed patch DLLs.")
    parser.add_argument("--game-dir", type=Path)
    parser.add_argument("--unity-dir", type=Path)
    parser.add_argument("--out-dir", type=Path, default=REPO_ROOT / "build" / "patched_assemblies")
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args()

    env_file = load_dotenv(REPO_ROOT / ".env")
    game_dir, unity_dir = resolve_paths(env_file, args.game_dir, args.unity_dir)
    compile_all(game_dir, unity_dir, args.out_dir.resolve(), force=args.force)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
