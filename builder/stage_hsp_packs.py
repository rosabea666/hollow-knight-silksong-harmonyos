#!/usr/bin/env python3
"""
Phase 2 Step 2.3: Partition transcoded Addressables (`build/staged_aa/`) into
multi-HSP shared asset packs (`ohos-shell/assets_pack_1..6`), keeping every pack
under the HarmonyOS HSP / ZIP32 safe ceiling (~1.75 GiB) via NTFS hardlinks
when source and destination reside on the same volume.
"""

from __future__ import annotations

import argparse
import heapq
import json
import os
import re
import shutil
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
OHOS_SHELL = REPO_ROOT / "ohos-shell"
DEFAULT_AA_SRC = REPO_ROOT / "build" / "staged_aa"
DEFAULT_PACK_PREFIX = "assets_pack_"
PACK_NAME_RE = re.compile(r"^assets_pack_\d+$")
ASSIGNMENT_FILE = REPO_ROOT / "build" / "hsp_pack_assignment.json"


def write_if_changed(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_file() and path.read_text(encoding="utf-8") == text:
        return
    path.write_text(text, encoding="utf-8", newline="\n")


def sync_file_link(src: Path, dst: Path) -> str:
    """Hardlink src -> dst when on same filesystem; copy if cross-device.
    Returns 'kept', 'linked', or 'copied'."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    s_stat = src.stat()
    if dst.is_file():
        d_stat = dst.stat()
        if s_stat.st_dev == d_stat.st_dev and s_stat.st_ino == d_stat.st_ino:
            return "kept"
        if s_stat.st_size == d_stat.st_size and s_stat.st_mtime_ns == d_stat.st_mtime_ns:
            return "kept"
        dst.unlink()

    try:
        os.link(src, dst)
        return "linked"
    except OSError:
        shutil.copy2(src, dst)
        return "copied"


def load_previous_assignment(num_packs: int) -> dict[str, int]:
    """Load sticky relPath -> packIndex (0..num_packs-1) mapping to minimize dirty HSPs on game updates."""
    if not ASSIGNMENT_FILE.is_file():
        # Bootstrap from existing ohos-shell/assets_pack_1..N layout if present
        inferred: dict[str, int] = {}
        for idx in range(num_packs):
            aa_root = OHOS_SHELL / f"{DEFAULT_PACK_PREFIX}{idx + 1}" / "src" / "main" / "resources" / "resfile" / "aa"
            if not aa_root.is_dir():
                continue
            for p in aa_root.rglob("*"):
                if p.is_file():
                    inferred[p.relative_to(aa_root).as_posix()] = idx
        return inferred
    try:
        raw = json.loads(ASSIGNMENT_FILE.read_text(encoding="utf-8"))
        out: dict[str, int] = {}
        for k, v in raw.items():
            if isinstance(v, int) and 0 <= v < num_packs:
                out[k] = v
        return out
    except Exception:
        return {}


def partition_files(
    aa_src: Path,
    num_packs: int,
    max_pack_bytes: int,
    rebalance: bool = False,
) -> list[list[tuple[Path, str, int]]]:
    entries: list[tuple[int, str, Path]] = []
    for p in aa_src.rglob("*"):
        if not p.is_file():
            continue
        rel = p.relative_to(aa_src).as_posix()
        entries.append((p.stat().st_size, rel, p))

    if not entries:
        raise FileNotFoundError(f"No staged asset files found under {aa_src}")

    prev_map = {} if rebalance else load_previous_assignment(num_packs)
    buckets: list[list[tuple[Path, str, int]]] = [[] for _ in range(num_packs)]
    bucket_sizes = [0] * num_packs
    unassigned: list[tuple[int, str, Path]] = []

    # Pass 1: Keep previously assigned files pinned to their existing HSP bucket
    # so minor game updates only dirty the 1-2 HSPs containing changed bundles.
    pinned_count = 0
    for size, rel, path in sorted(entries, key=lambda x: (-x[0], x[1])):
        prev_idx = prev_map.get(rel)
        if prev_idx is not None and bucket_sizes[prev_idx] + size <= max_pack_bytes:
            buckets[prev_idx].append((path, rel, size))
            bucket_sizes[prev_idx] += size
            pinned_count += 1
        else:
            unassigned.append((size, rel, path))

    # Pass 2: Place new or overflowed files into the lightest bucket (min-heap)
    heap: list[tuple[int, int]] = [(bucket_sizes[i], i) for i in range(num_packs)]
    heapq.heapify(heap)
    for size, rel, path in unassigned:
        cur_bytes, idx = heapq.heappop(heap)
        buckets[idx].append((path, rel, size))
        new_bytes = cur_bytes + size
        bucket_sizes[idx] = new_bytes
        heapq.heappush(heap, (new_bytes, idx))

    for i, total in enumerate(bucket_sizes, start=1):
        if total > max_pack_bytes:
            raise ValueError(
                f"Pack {DEFAULT_PACK_PREFIX}{i} size {total / (1024**3):.3f} GiB exceeds "
                f"max allowed {max_pack_bytes / (1024**3):.3f} GiB; increase --num-packs or pass --rebalance."
            )

    new_assignment: dict[str, int] = {}
    for idx, items in enumerate(buckets):
        for _, rel, _ in items:
            new_assignment[rel] = idx
    ASSIGNMENT_FILE.parent.mkdir(parents=True, exist_ok=True)
    ASSIGNMENT_FILE.write_text(json.dumps(new_assignment, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(f"[stage_hsp_packs] Partition strategy: sticky pinned={pinned_count}, newly_placed={len(unassigned)}")
    return buckets


def write_hsp_module_files(mod_dir: Path, mod_name: str, pack_index: int) -> None:
    write_if_changed(
        mod_dir / "hvigorfile.ts",
        "import { hspTasks } from '@ohos/hvigor-ohos-plugin';\n\n"
        "export default {\n"
        "  system: hspTasks, /* Built-in plugin of Hvigor. It cannot be modified. */\n"
        "  plugins: []       /* Custom plugin to extend the functionality of Hvigor. */\n"
        "}\n",
    )

    build_profile = {
        "apiType": "stageMode",
        "buildOption": {
            "resOptions": {
                "copyCodeResource": {
                    "enable": False,
                }
            }
        },
        "targets": [{"name": "default"}],
    }
    write_if_changed(mod_dir / "build-profile.json5", json.dumps(build_profile, indent=2) + "\n")

    oh_pkg = {
        "name": mod_name,
        "version": "1.0.0",
        "description": f"Silksong asset pack {pack_index}",
        "main": "Index.ets",
        "author": "",
        "license": "Apache-2.0",
        "dependencies": {},
    }
    write_if_changed(mod_dir / "oh-package.json5", json.dumps(oh_pkg, indent=2) + "\n")

    write_if_changed(mod_dir / "Index.ets", f"export const ASSET_PACK_ID = '{mod_name}';\n")

    write_if_changed(
        mod_dir / "src" / "main" / "ets" / "pages" / "Index.ets",
        "@Entry\n"
        "@Component\n"
        "struct Index {\n"
        "  build() {\n"
        "    Column() {}\n"
        "  }\n"
        "}\n",
    )

    module_json = {
        "module": {
            "name": mod_name,
            "type": "shared",
            "description": "$string:shared_desc",
            "deviceTypes": ["phone", "tablet", "2in1"],
            "deliveryWithInstall": True,
            "pages": "$profile:main_pages",
        }
    }
    write_if_changed(mod_dir / "src" / "main" / "module.json5", json.dumps(module_json, indent=2) + "\n")

    write_if_changed(
        mod_dir / "src" / "main" / "resources" / "base" / "element" / "string.json",
        json.dumps(
            {
                "string": [
                    {"name": "shared_desc", "value": f"Silksong shared asset pack {pack_index}"}
                ]
            },
            indent=2,
        )
        + "\n",
    )
    write_if_changed(
        mod_dir / "src" / "main" / "resources" / "base" / "element" / "float.json",
        json.dumps(
            {"float": [{"name": "page_text_font_size", "value": "16fp"}]},
            indent=2,
        )
        + "\n",
    )
    write_if_changed(
        mod_dir / "src" / "main" / "resources" / "base" / "profile" / "main_pages.json",
        json.dumps({"src": ["pages/Index"]}, indent=2) + "\n",
    )


def update_root_build_profile(pack_names: list[str]) -> None:
    bp_path = OHOS_SHELL / "build-profile.json5"
    data = json.loads(bp_path.read_text(encoding="utf-8"))
    modules = data.get("modules", [])

    # Keep non-asset-pack modules in existing order, then append active packs cleanly.
    kept = [m for m in modules if not PACK_NAME_RE.match(m.get("name", ""))]
    for name in pack_names:
        kept.append(
            {
                "name": name,
                "srcPath": f"./{name}",
                "targets": [
                    {
                        "name": "default",
                        "applyToProducts": ["default"],
                    }
                ],
            }
        )
    data["modules"] = kept
    write_if_changed(bp_path, json.dumps(data, indent=2) + "\n")


def stage_packs(aa_src: Path, num_packs: int, max_pack_mib: int, rebalance: bool = False) -> dict:
    max_pack_bytes = max_pack_mib * 1024 * 1024
    buckets = partition_files(aa_src, num_packs, max_pack_bytes, rebalance=rebalance)

    pack_names: list[str] = []
    manifest_packs: list[dict] = []
    dirty_packs: list[str] = []
    stats = {"kept": 0, "linked": 0, "copied": 0, "removed": 0}

    for i, items in enumerate(buckets, start=1):
        mod_name = f"{DEFAULT_PACK_PREFIX}{i}"
        pack_names.append(mod_name)
        mod_dir = OHOS_SHELL / mod_name
        write_hsp_module_files(mod_dir, mod_name, i)

        aa_dst_root = mod_dir / "src" / "main" / "resources" / "resfile" / "aa"
        aa_dst_root.mkdir(parents=True, exist_ok=True)
        expected_rels: set[str] = set()

        total_bytes = 0
        pack_changed = 0
        for src_path, rel, size in items:
            expected_rels.add(rel)
            total_bytes += size
            res = sync_file_link(src_path, aa_dst_root / rel)
            stats[res] += 1
            if res != "kept":
                pack_changed += 1

        # Remove any stale files left over from prior partitioning
        for existing in list(aa_dst_root.rglob("*")):
            if existing.is_file():
                rel = existing.relative_to(aa_dst_root).as_posix()
                if rel not in expected_rels:
                    existing.unlink()
                    stats["removed"] += 1
                    pack_changed += 1

        is_dirty = pack_changed > 0
        if is_dirty:
            dirty_packs.append(mod_name)

        manifest_packs.append(
            {
                "name": mod_name,
                "fileCount": len(items),
                "totalBytes": total_bytes,
                "totalGiB": round(total_bytes / (1024**3), 4),
                "changedFiles": pack_changed,
                "dirty": is_dirty,
            }
        )
        print(
            f"[stage_hsp_packs] {mod_name}: {len(items)} files, "
            f"{total_bytes / (1024**3):.3f} GiB ({total_bytes / (1024**2):.1f} MiB) "
            f"[{'DIRTY: ' + str(pack_changed) + ' changed' if is_dirty else 'UNCHANGED'}]"
        )

    update_root_build_profile(pack_names)
    manifest = {
        "aaSource": str(aa_src),
        "numPacks": num_packs,
        "dirtyPacks": dirty_packs,
        "packs": manifest_packs,
        "stats": stats,
    }
    manifest_path = REPO_ROOT / "build" / "staged_aa_manifest.json"
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(
        f"[stage_hsp_packs] Staged {num_packs} packs -> ohos-shell/{DEFAULT_PACK_PREFIX}1..{num_packs} "
        f"(linked={stats['linked']}, kept={stats['kept']}, copied={stats['copied']}, removed={stats['removed']}, "
        f"dirtyPacks={dirty_packs or 'NONE'})"
    )
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description="Partition build/staged_aa into HarmonyOS HSP asset packs.")
    parser.add_argument("--aa-src", type=Path, default=DEFAULT_AA_SRC, help=f"Source aa directory (default: {DEFAULT_AA_SRC})")
    parser.add_argument("--num-packs", type=int, default=6, help="Number of shared HSP modules (default: 6)")
    parser.add_argument("--max-pack-mib", type=int, default=1792, help="Max size per pack in MiB (default: 1792 MiB = 1.75 GiB)")
    parser.add_argument("--rebalance", action="store_true", help="Ignore sticky pack assignment and rebalance from scratch")
    args = parser.parse_args()

    stage_packs(args.aa_src.resolve(), args.num_packs, args.max_pack_mib, rebalance=args.rebalance)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
