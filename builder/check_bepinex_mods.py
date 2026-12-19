#!/usr/bin/env python3
"""
Fast (~5s) PC pre-check for Nexus Mods BepInEx 5 `.dll` plugins before running IL2CPP.

Compiles the HarmonyOS BepInEx/0Harmony shims (cached), stages a temporary clean copy
of the game's managed assemblies, runs ModWeaver over the target plugin DLL(s), and
reports Ok / Partial / Failed plus every unsupported pattern or missing reference.

Usage:
  python builder/check_bepinex_mods.py
  python builder/check_bepinex_mods.py path/to/ModA.dll path/to/ModDir/
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "builder"))
sys.path.insert(0, str(REPO_ROOT / "builder" / "patch_assemblies"))

import build_il2cpp  # noqa: E402
import compile_patches  # noqa: E402


def resolve_inputs(raw_targets: list[str]) -> list[Path]:
    if not raw_targets:
        return build_il2cpp.discover_bepinex_mod_dlls(build_il2cpp.BEPINEX_MODS_DIR)

    dlls: list[Path] = []
    for item in raw_targets:
        p = Path(item).resolve()
        if p.is_file() and p.suffix.lower() == ".dll":
            dlls.append(p)
        elif p.is_dir():
            dlls.extend(build_il2cpp.discover_bepinex_mod_dlls(p))
        else:
            raise FileNotFoundError(f"Plugin path not found or not a .dll/directory: {item}")

    seen: set[Path] = set()
    unique: list[Path] = []
    for d in dlls:
        if d not in seen:
            seen.add(d)
            unique.append(d)
    return unique


def main() -> int:
    parser = argparse.ArgumentParser(description="Pre-check BepInEx .dll plugins with ModWeaver without running IL2CPP.")
    parser.add_argument("targets", nargs="*", help="Optional .dll files or directories (defaults to mods/bepinex/)")
    parser.add_argument("--force-shims", action="store_true", help="Force recompile BepInEx.dll and 0Harmony.dll")
    parser.add_argument("--keep-staged", action="store_true", help="Keep temporary build/mod_check_asm directory")
    args = parser.parse_args()

    mod_dlls = resolve_inputs(args.targets)
    env = build_il2cpp.resolve_env(build_il2cpp.load_dotenv(REPO_ROOT / ".env"))
    patched_dir = compile_patches.compile_all(
        env["game_dir"],
        env["unity_dir"],
        REPO_ROOT / "build" / "patched_assemblies",
        force=False,
    )

    if not mod_dlls:
        # Still verify shims + ModWeaver compile cleanly even when mods/bepinex/ is empty
        compile_patches.compile_bepinex_shims(
            env["game_dir"],
            env["unity_dir"],
            REPO_ROOT / "build" / "bepinex_shims",
            input_system_dll=patched_dir / "Unity.InputSystem.dll",
            force=args.force_shims,
        )
        build_il2cpp.ensure_mod_weaver_built()
        print(f"[check_bepinex_mods] No .dll files found in {build_il2cpp.BEPINEX_MODS_DIR}. Shims & ModWeaver are ready.")
        return 0

    check_asm_dir = REPO_ROOT / "build" / "mod_check_asm"
    check_report = REPO_ROOT / "build" / "mod_check_report.json"

    try:
        data_dir = build_il2cpp.find_data_dir(env["game_dir"])
        managed_dir = data_dir / "Managed"
        bcl_dir = env["unity_dir"] / "Data" / "MonoBleedingEdge" / "lib" / "mono" / "unityaot-linux"
        engine_dir = env["unity_dir"] / "Data" / "PlaybackEngines" / "AndroidPlayer" / "Variations" / "il2cpp" / "Managed"

        if check_asm_dir.exists():
            shutil.rmtree(check_asm_dir)
        check_asm_dir.mkdir(parents=True, exist_ok=True)

        for src_dir in (bcl_dir, engine_dir, managed_dir):
            for dll in sorted(src_dir.glob("*.dll")):
                dst = check_asm_dir / dll.name
                if not dst.exists():
                    shutil.copy2(dll, dst)
        for dll in sorted(patched_dir.glob("*.dll")):
            shutil.copy2(dll, check_asm_dir / dll.name)

        patcher_dll = build_il2cpp.ensure_patcher_built()
        subprocess.run(
            ["dotnet", str(patcher_dll), "redirect-file-replace", str(check_asm_dir / "Assembly-CSharp.dll"), str(check_asm_dir / "SilksongIo.dll")],
            check=True,
        )
        subprocess.run(["dotnet", str(patcher_dll), "weave-builtin", str(check_asm_dir)], check=True)

        res = build_il2cpp.weave_bepinex_mods(
            env["game_dir"],
            env["unity_dir"],
            patched_dir,
            check_asm_dir,
            mod_dlls,
            report_path=check_report,
            force_shims=args.force_shims,
            strict_mods=False,
        )
        failed_cnt = int(res.get("failed_count", 0))
        if failed_cnt > 0:
            print(f"[check_bepinex_mods] FAIL: {failed_cnt} plugin(s) cannot be woven into this build (see {check_report}).")
            return 1
        print(f"[check_bepinex_mods] PASS: All checked plugins are weave-compatible (report: {check_report}).")
        return 0
    finally:
        if not args.keep_staged and check_asm_dir.exists():
            shutil.rmtree(check_asm_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
