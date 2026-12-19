#!/usr/bin/env python3
"""
Phase 1 Task 1.3 Stager:
  Packages the exported Unity 6 minimal Vulkan ARM64 empty scene into `ohos-shell`:
    1. Packs `assets/bin/Data/...` from `build/unity_empty_export` into an UNCOMPRESSED
       ZIP (`ohos-shell/entry/src/main/resources/resfile/data.apk`) so Unity 6 can
       read `jar:file://<resourceDir>/data.apk!/assets/bin/Data`.
    2. Relinks `libunity.so`, `libmain.so`, and `libil2cpp.so` via `builder/patchelf_relink.py`
       into `ohos-shell/entry/libs/arm64-v8a/` (all gitignored!).
"""

from __future__ import annotations

import sys
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "builder"))
import patchelf_relink  # noqa: E402


def find_export_subdir(export_root: Path, rel_pattern: str) -> Path:
    candidates = [
        export_root / "unityLibrary" / "src" / "main" / rel_pattern,
        export_root / "src" / "main" / rel_pattern,
    ]
    for c in candidates:
        if c.exists():
            return c
    raise FileNotFoundError(f"Could not locate {rel_pattern} under {export_root}")


def pack_stored_zip(src_assets_dir: Path, out_zip: Path) -> int:
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    tmp = out_zip.with_suffix(".apk.tmp")
    count = 0
    with zipfile.ZipFile(tmp, "w", compression=zipfile.ZIP_STORED) as zf:
        for p in sorted(src_assets_dir.rglob("*")):
            if not p.is_file():
                continue
            rel = p.relative_to(src_assets_dir).as_posix()
            zf.write(p, f"assets/{rel}")
            count += 1
    if out_zip.exists():
        out_zip.unlink()
    tmp.replace(out_zip)
    return count


def main() -> int:
    export_root = REPO_ROOT / "build" / "unity_empty_export"
    if not export_root.is_dir():
        print(f"[FAIL] Unity export directory not found: {export_root}", file=sys.stderr)
        return 1

    assets_dir = find_export_subdir(export_root, "assets")
    jni_arm64 = find_export_subdir(export_root, "jniLibs/arm64-v8a")

    resfile_dir = REPO_ROOT / "ohos-shell" / "entry" / "src" / "main" / "resources" / "resfile"
    out_data_apk = resfile_dir / "data.apk"
    n_files = pack_stored_zip(assets_dir, out_data_apk)
    print(f"[OK] Packed {n_files} asset file(s) -> {out_data_apk} ({out_data_apk.stat().st_size / (1024*1024):.2f} MB)")

    libs_out = REPO_ROOT / "ohos-shell" / "entry" / "libs" / "arm64-v8a"
    libs_out.mkdir(parents=True, exist_ok=True)
    # Remove any leftover Phase 0B smoke lib
    old_smoke = libs_out / "libandroid_smoke.so"
    if old_smoke.is_file():
        old_smoke.unlink()

    for name in ("libmain.so", "libunity.so", "libil2cpp.so"):
        src = jni_arm64 / name
        if not src.is_file():
            # Also check Unity's IL2CPP output directory if Unity placed libil2cpp.so elsewhere
            found = list(export_root.rglob(name))
            if not found:
                print(f"[FAIL] Missing {name} under {export_root}", file=sys.stderr)
                return 1
            src = found[0]
        dst = libs_out / name
        res = patchelf_relink.relink_elf(src, dst, patchelf_relink.DEFAULT_ROUTE_B_MAP)
        print(f"[OK] Relinked {name} ({dst.stat().st_size / (1024*1024):.2f} MB): DT_NEEDED {res['orig_needed']} -> {res['final_needed']}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
