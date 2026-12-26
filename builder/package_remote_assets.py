#!/usr/bin/env python3
"""
Deterministic Remote Asset Packager for Silksong HarmonyOS Single-HAP Launcher.

Partitions transcoded Addressables (`build/staged_aa/`) into sticky <=490 MB
uncompressed (`ZIP_STORED`) archives (`dist/release/assets_pack_1..N.zip`) and
generates `assets-manifest.json` (both in `dist/release/` and baked into
`ohos-shell/entry/src/main/resources/resfile/assets-manifest.json`).

Design guarantees:
  - Every ZIP stays strictly under 500 MB (default ceiling 490 MB decimal) to
    comply with AtomGit / GitHub Releases attachment limits.
  - Sticky assignment (`build/asset_pack_assignment.json`) pins existing files
    to their previous pack so minor game updates only dirty 1-2 packs.
  - Deterministic ZIP layout (sorted entries, fixed 2026-01-01 timestamp,
    ZIP_STORED) guarantees identical SHA-256 across rebuilds for unchanged
    packs, avoiding redundant uploads and redundant device downloads.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import heapq
import json
import os
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_AA_SRC = REPO_ROOT / "build" / "staged_aa"
DEFAULT_RELEASE_DIR = REPO_ROOT / "dist" / "release"
DEFAULT_RESFILE_MANIFEST = (
    REPO_ROOT / "ohos-shell" / "entry" / "src" / "main" / "resources" / "resfile" / "assets-manifest.json"
)
ASSIGNMENT_FILE = REPO_ROOT / "build" / "asset_pack_assignment.json"
LEGACY_ASSIGNMENT_FILE = REPO_ROOT / "build" / "hsp_pack_assignment.json"
PACK_CACHE_FILE = REPO_ROOT / "build" / "remote_pack_cache.json"

DEFAULT_ATOMGIT_REPO = "rosabea666/hollow-knight-silksong-harmonyos"
DEFAULT_GITHUB_REPO = "rosabea666/hollow-knight-silksong-harmonyos"
FIXED_ZIP_DT = (2026, 1, 1, 0, 0, 0)
ZIP_OVERHEAD_MARGIN = 4 * 1024 * 1024  # 4 MB margin for ZIP headers/central directory


def default_release_tag() -> str:
    today = datetime.date.today().strftime("%Y%m%d")
    return f"v2.0.0-harmonyos.{today}"


def load_previous_assignment() -> dict[str, int]:
    src = ASSIGNMENT_FILE if ASSIGNMENT_FILE.is_file() else LEGACY_ASSIGNMENT_FILE
    if not src.is_file():
        return {}
    try:
        raw = json.loads(src.read_text(encoding="utf-8"))
        return {str(k): int(v) for k, v in raw.items() if isinstance(v, int) and v >= 0}
    except Exception:
        return {}


def load_pack_cache() -> dict[str, dict]:
    if not PACK_CACHE_FILE.is_file():
        return {}
    try:
        raw = json.loads(PACK_CACHE_FILE.read_text(encoding="utf-8"))
        return raw if isinstance(raw, dict) else {}
    except Exception:
        return {}


def partition_files(
    aa_src: Path,
    max_pack_bytes: int,
    rebalance: bool = False,
) -> list[list[tuple[Path, str, int, int]]]:
    """Partition staged_aa files into sticky buckets each <= (max_pack_bytes - margin)."""
    entries: list[tuple[int, str, Path, int]] = []
    for p in aa_src.rglob("*"):
        if not p.is_file():
            continue
        st = p.stat()
        rel = p.relative_to(aa_src).as_posix()
        entries.append((st.st_size, rel, p, st.st_mtime_ns))

    if not entries:
        raise FileNotFoundError(f"No staged asset files found under {aa_src}")

    payload_limit = max(32 * 1024 * 1024, max_pack_bytes - ZIP_OVERHEAD_MARGIN)
    total_bytes = sum(e[0] for e in entries)
    min_needed_packs = max(1, (total_bytes + payload_limit - 1) // payload_limit)

    prev_map = {} if rebalance else load_previous_assignment()
    prev_pack_count = (max(prev_map.values()) + 1) if prev_map else 0
    num_packs = max(min_needed_packs, prev_pack_count) if not rebalance else min_needed_packs

    buckets: list[list[tuple[Path, str, int, int]]] = [[] for _ in range(num_packs)]
    bucket_sizes = [0] * num_packs
    unassigned: list[tuple[int, str, Path, int]] = []

    pinned_count = 0
    for size, rel, path, mtime_ns in sorted(entries, key=lambda x: (-x[0], x[1])):
        if size > payload_limit:
            raise ValueError(
                f"Single file {rel} ({size / (1024*1024):.1f} MB) exceeds max pack payload limit "
                f"({payload_limit / (1024*1024):.1f} MB)."
            )
        prev_idx = prev_map.get(rel)
        if prev_idx is not None and prev_idx < num_packs and bucket_sizes[prev_idx] + size <= payload_limit:
            buckets[prev_idx].append((path, rel, size, mtime_ns))
            bucket_sizes[prev_idx] += size
            pinned_count += 1
        else:
            unassigned.append((size, rel, path, mtime_ns))

    # Place unassigned files into the lightest bucket that can hold them; dynamically add a pack if needed.
    heap: list[tuple[int, int]] = [(bucket_sizes[i], i) for i in range(num_packs)]
    heapq.heapify(heap)
    for size, rel, path, mtime_ns in unassigned:
        popped: list[tuple[int, int]] = []
        chosen_idx = -1
        while heap:
            cur_bytes, idx = heapq.heappop(heap)
            if cur_bytes + size <= payload_limit:
                chosen_idx = idx
                bucket_sizes[idx] = cur_bytes + size
                buckets[idx].append((path, rel, size, mtime_ns))
                heapq.heappush(heap, (bucket_sizes[idx], idx))
                break
            popped.append((cur_bytes, idx))
        for item in popped:
            heapq.heappush(heap, item)
        if chosen_idx < 0:
            new_idx = len(buckets)
            buckets.append([(path, rel, size, mtime_ns)])
            bucket_sizes.append(size)
            heapq.heappush(heap, (size, new_idx))

    # Drop any empty trailing/unused buckets if rebalance or deletions emptied a pack
    non_empty = [b for b in buckets if b]
    new_assignment: dict[str, int] = {}
    for idx, items in enumerate(non_empty):
        items.sort(key=lambda x: x[1])
        for _, rel, _, _ in items:
            new_assignment[rel] = idx

    ASSIGNMENT_FILE.parent.mkdir(parents=True, exist_ok=True)
    ASSIGNMENT_FILE.write_text(json.dumps(new_assignment, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(
        f"[package_remote_assets] Partitioned {len(entries)} files into {len(non_empty)} pack(s) "
        f"(sticky_pinned={pinned_count}, newly_placed={len(unassigned)}, limit={max_pack_bytes / 1_000_000:.0f} MB)"
    )
    return non_empty


def compute_input_signature(items: list[tuple[Path, str, int, int]]) -> str:
    h = hashlib.sha256()
    for _, rel, size, mtime_ns in items:
        h.update(f"{rel}\0{size}\0{mtime_ns}\n".encode("utf-8"))
    return h.hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(4 * 1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def write_deterministic_zip(items: list[tuple[Path, str, int, int]], out_zip: Path) -> tuple[int, str]:
    """Write a deterministic ZIP_STORED archive containing `aa/<rel>` entries and return (size, sha256)."""
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    tmp_zip = out_zip.with_suffix(".zip.tmp")
    if tmp_zip.exists():
        tmp_zip.unlink()

    with zipfile.ZipFile(tmp_zip, "w", compression=zipfile.ZIP_STORED, allowZip64=True) as zf:
        for src_path, rel, _, _ in items:
            zi = zipfile.ZipInfo(filename=f"aa/{rel}", date_time=FIXED_ZIP_DT)
            zi.compress_type = zipfile.ZIP_STORED
            zi.external_attr = 0o100644 << 16
            with src_path.open("rb") as src_f, zf.open(zi, "w") as dst_f:
                while True:
                    buf = src_f.read(4 * 1024 * 1024)
                    if not buf:
                        break
                    dst_f.write(buf)

    if out_zip.exists():
        out_zip.unlink()
    tmp_zip.rename(out_zip)
    size = out_zip.stat().st_size
    digest = sha256_file(out_zip)
    return size, digest


def package_remote_assets(
    aa_src: Path,
    release_dir: Path,
    resfile_manifest_path: Path,
    release_tag: str,
    max_pack_mb: int = 490,
    rebalance: bool = False,
    atomgit_repo: str = DEFAULT_ATOMGIT_REPO,
    github_repo: str = DEFAULT_GITHUB_REPO,
    astc_block: str = "4x4",
    bundle_compression: str = "lz4",
    unity_version: str = "",
    game_version: str = "",
) -> dict:
    max_pack_bytes = max_pack_mb * 1_000_000
    buckets = partition_files(aa_src, max_pack_bytes=max_pack_bytes, rebalance=rebalance)
    release_dir.mkdir(parents=True, exist_ok=True)

    prev_cache = load_pack_cache()
    next_cache: dict[str, dict] = {}
    packs_manifest: list[dict] = []
    dirty_packs: list[str] = []
    expected_zips: set[str] = set()

    total_files = 0
    total_unpacked = 0
    total_zip_bytes = 0

    for idx, items in enumerate(buckets, start=1):
        pack_id = f"assets_pack_{idx}"
        filename = f"{pack_id}.zip"
        expected_zips.add(filename)
        out_zip = release_dir / filename
        unpacked_bytes = sum(x[2] for x in items)
        input_sig = compute_input_signature(items)

        cached = prev_cache.get(pack_id)
        reused = (
            isinstance(cached, dict)
            and cached.get("inputSig") == input_sig
            and out_zip.is_file()
            and out_zip.stat().st_size == cached.get("sizeBytes")
            and isinstance(cached.get("sha256"), str)
            and len(cached["sha256"]) == 64
        )

        if reused:
            zip_size = int(cached["sizeBytes"])
            digest = str(cached["sha256"])
            is_dirty = False
            status_tag = "CACHED"
        else:
            zip_size, digest = write_deterministic_zip(items, out_zip)
            prev_sha = cached.get("sha256") if isinstance(cached, dict) else None
            is_dirty = prev_sha != digest
            if is_dirty:
                dirty_packs.append(pack_id)
            status_tag = "REBUILT" if is_dirty else "IDENTICAL"

        if zip_size > 500 * 1_000_000:
            print(
                f"[package_remote_assets] WARN: {filename} is {zip_size / 1_000_000:.2f} MB (> 500 MB decimal)",
                flush=True,
            )

        next_cache[pack_id] = {
            "inputSig": input_sig,
            "sizeBytes": zip_size,
            "sha256": digest,
        }

        total_files += len(items)
        total_unpacked += unpacked_bytes
        total_zip_bytes += zip_size

        packs_manifest.append(
            {
                "id": pack_id,
                "filename": filename,
                "sizeBytes": zip_size,
                "unpackedBytes": unpacked_bytes,
                "fileCount": len(items),
                "sha256": digest,
                "files": [rel for _, rel, _, _ in items],
            }
        )
        print(
            f"[package_remote_assets] {filename}: {len(items)} files, "
            f"{zip_size / (1024*1024):.2f} MiB ({zip_size / 1_000_000:.2f} MB), "
            f"sha256={digest[:12]}... [{status_tag}]"
        )

    # Remove stale assets_pack_*.zip if pack count decreased
    for old_zip in release_dir.glob("assets_pack_*.zip"):
        if old_zip.name not in expected_zips:
            old_zip.unlink()
            print(f"[package_remote_assets] Removed stale pack: {old_zip.name}")

    PACK_CACHE_FILE.parent.mkdir(parents=True, exist_ok=True)
    PACK_CACHE_FILE.write_text(json.dumps(next_cache, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    # Compute an overall content hash over all pack hashes for fast version/integrity comparison
    overall_h = hashlib.sha256()
    for p in packs_manifest:
        overall_h.update(f"{p['id']}:{p['sha256']}\n".encode("utf-8"))
    content_hash = overall_h.hexdigest()[:16]

    mirrors = [
        {
            "id": "atomgit",
            "name": "AtomGit (国内高速)",
            "nameEn": "AtomGit (China Mirror)",
            "baseUrl": f"https://atomgit.com/{atomgit_repo}/releases/download/{release_tag}",
        },
        {
            "id": "github",
            "name": "GitHub Releases (国际备源)",
            "nameEn": "GitHub Releases (Global)",
            "baseUrl": f"https://github.com/{github_repo}/releases/download/{release_tag}",
        },
    ]

    manifest = {
        "schemaVersion": 1,
        "assetVersion": release_tag,
        "contentHash": content_hash,
        "gameVersion": game_version,
        "unityVersion": unity_version,
        "astcBlock": astc_block,
        "bundleCompression": bundle_compression,
        "totalFiles": total_files,
        "totalUnpackedBytes": total_unpacked,
        "totalZipBytes": total_zip_bytes,
        "mirrors": mirrors,
        "packs": packs_manifest,
    }

    manifest_text = json.dumps(manifest, indent=2, ensure_ascii=False) + "\n"
    release_manifest_path = release_dir / "assets-manifest.json"
    release_manifest_path.write_text(manifest_text, encoding="utf-8")

    resfile_manifest_path.parent.mkdir(parents=True, exist_ok=True)
    resfile_manifest_path.write_text(manifest_text, encoding="utf-8")

    summary = {
        "releaseTag": release_tag,
        "contentHash": content_hash,
        "numPacks": len(packs_manifest),
        "dirtyPacks": dirty_packs,
        "totalFiles": total_files,
        "totalZipBytes": total_zip_bytes,
        "releaseDir": str(release_dir),
    }
    (REPO_ROOT / "build" / "remote_assets_summary.json").write_text(
        json.dumps(summary, indent=2) + "\n", encoding="utf-8"
    )
    print(
        f"[package_remote_assets] Ready: {len(packs_manifest)} pack(s), "
        f"{total_zip_bytes / (1024**3):.3f} GiB total, tag={release_tag}, "
        f"contentHash={content_hash}, dirty={dirty_packs or 'NONE'}"
    )
    print(f"[package_remote_assets] Manifest baked -> {resfile_manifest_path}")
    return manifest


def write_release_checksums(release_dir: Path) -> Path:
    """Write SHA256SUMS.txt covering the unsigned HAP, manifest, and all asset ZIP packs."""
    targets: list[Path] = []
    hap = release_dir / "entry-default-unsigned.hap"
    if hap.is_file():
        targets.append(hap)
    manifest = release_dir / "assets-manifest.json"
    if manifest.is_file():
        targets.append(manifest)
    targets.extend(sorted(release_dir.glob("assets_pack_*.zip")))

    lines: list[str] = []
    for p in targets:
        lines.append(f"{sha256_file(p)}  {p.name}")
    out = release_dir / "SHA256SUMS.txt"
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"[package_remote_assets] Wrote {len(lines)} checksum(s) -> {out}")
    return out


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Package build/staged_aa into deterministic <=490 MB remote ZIP packs + assets-manifest.json."
    )
    parser.add_argument("--aa-src", type=Path, default=DEFAULT_AA_SRC)
    parser.add_argument("--release-dir", type=Path, default=DEFAULT_RELEASE_DIR)
    parser.add_argument("--resfile-manifest", type=Path, default=DEFAULT_RESFILE_MANIFEST)
    parser.add_argument("--release-tag", default=default_release_tag())
    parser.add_argument("--max-pack-mb", type=int, default=490, help="Max size per ZIP pack in MB (default: 490)")
    parser.add_argument("--rebalance", action="store_true", help="Ignore sticky pack assignment and rebalance")
    parser.add_argument("--atomgit-repo", default=DEFAULT_ATOMGIT_REPO)
    parser.add_argument("--github-repo", default=DEFAULT_GITHUB_REPO)
    parser.add_argument("--astc-block", default="4x4")
    parser.add_argument("--bundle-compression", default="lz4")
    parser.add_argument("--unity-version", default="")
    parser.add_argument("--game-version", default="")
    args = parser.parse_args()

    package_remote_assets(
        aa_src=args.aa_src.resolve(),
        release_dir=args.release_dir.resolve(),
        resfile_manifest_path=args.resfile_manifest.resolve(),
        release_tag=args.release_tag,
        max_pack_mb=args.max_pack_mb,
        rebalance=args.rebalance,
        atomgit_repo=args.atomgit_repo,
        github_repo=args.github_repo,
        astc_block=args.astc_block,
        bundle_compression=args.bundle_compression,
        unity_version=args.unity_version,
        game_version=args.game_version,
    )
    write_release_checksums(args.release_dir.resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
