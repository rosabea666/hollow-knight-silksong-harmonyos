#!/usr/bin/env python3
"""
Pure-Python ELF64 (AArch64) DT_NEEDED / DT_SONAME / DT_VERNEED Rewriter (Route B).

Replaces Android Bionic/NDK DT_NEEDED entries in-place inside `.dynstr` with
equal-or-shorter HarmonyOS compatibility shim library names, without shifting
any ELF sections, program headers, or 16 KB LOAD segment alignments.

Default Route B mapping:
  libc.so         (7)  -> libb.so      (7)  # Bionic libc/dlfcn/pthread/stdio/errno compat shim
  libm.so         (7)  -> libb.so      (7)  # Routed via libb.so -> OHOS musl libc.so
  libdl.so        (8)  -> libb.so      (7)  # Intercepts dlopen/dlsym (vulkan/audio/il2cpp)
  liblog.so       (9)  -> libb.so      (7)  # __android_log_* -> OH_LOG_Print (hilog)
  libandroid.so   (13) -> libohand.so  (11) # ANativeWindow/AChoreographer/ALooper/ASensor shim
  libmediandk.so  (14) -> libohand.so  (11) # AMedia* / AImage* stub/shim
  libz.so              -> (kept: HarmonyOS native libz.so)
  libEGL.so            -> (kept: HarmonyOS native libEGL.so)

Also strips DT_VERNEED / DT_VERNEEDNUM / DT_VERSYM from PT_DYNAMIC (compacting
in-place and NUL-terminating with DT_NULL) and deduplicates DT_NEEDED entries,
preventing Android `LIBC` symbol-version tag mismatches on HarmonyOS `ld-musl`.
"""

from __future__ import annotations

import argparse
import shutil
import struct
import sys
from pathlib import Path


ELF_MAGIC = b"\x7fELF"
ELFCLASS64 = 2
ELFDATA2LSB = 1

PT_LOAD = 1
PT_DYNAMIC = 2

DT_NULL = 0
DT_NEEDED = 1
DT_STRTAB = 5
DT_SYMTAB = 6
DT_STRSZ = 10
DT_SYMENT = 11
DT_SONAME = 14
DT_VERSYM = 0x6FFFFFF0
DT_VERNEED = 0x6FFFFFFE
DT_VERNEEDNUM = 0x6FFFFFFF

SHT_DYNSYM = 11

DEFAULT_ROUTE_B_MAP: dict[str, str] = {
    "libc.so": "libb.so",
    "libm.so": "libb.so",
    "libdl.so": "libb.so",
    "liblog.so": "libb.so",
    "libandroid.so": "libohand.so",
    "libmediandk.so": "libohand.so",
}

# Undefined libc symbols that MUST bind to libb.so instead of OHOS ld-musl
# (because ld-musl resolves global libc.so symbols before local DT_NEEDED).
# Every replacement is <= original length; `vfprintf`->`vb_fprt` is suffix-aligned
# with `fprintf`->`b_fprt` so shared .dynstr tails remain exact.
DEFAULT_BIONIC_SYM_MAP: dict[str, str] = {
    "dlopen": "b_dlop",
    "sysconf": "b_syscf",
    "sem_init": "b_semini",
    "sem_destroy": "b_semdest",
    "sem_wait": "b_semwt",
    "sem_trywait": "b_semtrywt",
    "sem_timedwait": "b_semtimwt",
    "sem_post": "b_sempst",
    "sem_getvalue": "b_semgetval",
    "sigemptyset": "b_sigempty",
    "sigfillset": "b_sigfill",
    "sigaddset": "b_sigadd",
    "sigdelset": "b_sigdel",
    "sigismember": "b_sigismem",
    "sigprocmask": "b_sigprocm",
    "pthread_sigmask": "b_pth_sigmask",
    "sigsuspend": "b_sigsusp",
    "sigaction": "b_sigact",
    "pthread_mutex_lock": "b_pmtx_lock",
    "pthread_mutex_trylock": "b_pmtx_trylock",
    "pthread_mutex_unlock": "b_pmtx_unlock",
    "fwrite": "b_fwrt",
    "vfprintf": "vb_fprt",
    "fprintf": "b_fprt",
    "fputs": "b_fps",
    "fputc": "b_fpc",
    "fflush": "b_ffls",
    "ferror": "b_ferr",
    "clearerr": "b_clrer",
    "fclose": "b_fcls",
    "open": "b_op",
    "fopen": "b_fop",
    "stat": "b_st",
    "lstat": "b_lst",
    "access": "b_acc",
    "opendir": "b_opd",
    "statfs": "b_stfs",
    "realpath": "b_realp",
}


def vaddr_to_offset(phdrs: list[tuple[int, int, int, int]], vaddr: int) -> int:
    for p_offset, p_vaddr, p_filesz, _ in phdrs:
        if p_vaddr <= vaddr < p_vaddr + p_filesz:
            return p_offset + (vaddr - p_vaddr)
    raise ValueError(f"Virtual address 0x{vaddr:x} not mapped in any PT_LOAD segment")


def read_cstr(buf: bytearray, offset: int) -> str:
    end = buf.index(0, offset)
    return buf[offset:end].decode("ascii")


def relink_elf(
    src_path: Path,
    dst_path: Path,
    rename_map: dict[str, str],
    set_soname: str | None = None,
    strip_verneed: bool = True,
    dedup_needed: bool = True,
    sym_rename_map: dict[str, str] | None = None,
) -> dict[str, object]:
    data = bytearray(src_path.read_bytes())

    if data[:4] != ELF_MAGIC:
        raise ValueError(f"{src_path}: not an ELF file")
    if data[4] != ELFCLASS64 or data[5] != ELFDATA2LSB:
        raise ValueError(f"{src_path}: only 64-bit little-endian ELF is supported")

    # Parse Elf64_Ehdr
    e_phoff, e_shoff = struct.unpack_from("<QQ", data, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", data, 54)

    load_phdrs: list[tuple[int, int, int, int]] = []
    dyn_offset = None
    dyn_filesz = None

    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, _p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz, _p_align = struct.unpack_from(
            "<IIQQQQQQ", data, off
        )
        if p_type == PT_LOAD:
            load_phdrs.append((p_offset, p_vaddr, p_filesz, p_memsz))
        elif p_type == PT_DYNAMIC:
            dyn_offset = p_offset
            dyn_filesz = p_filesz

    if dyn_offset is None or dyn_filesz is None:
        raise ValueError(f"{src_path}: no PT_DYNAMIC segment found")

    # Parse Elf64_Dyn entries up to DT_NULL
    dyn_entries: list[tuple[int, int]] = []
    strtab_vaddr = None
    strsz = None
    max_entries = dyn_filesz // 16
    for i in range(max_entries):
        d_tag, d_val = struct.unpack_from("<qQ", data, dyn_offset + i * 16)
        if d_tag == DT_NULL:
            break
        dyn_entries.append((d_tag, d_val))
        if d_tag == DT_STRTAB:
            strtab_vaddr = d_val
        elif d_tag == DT_STRSZ:
            strsz = d_val

    if strtab_vaddr is None or strsz is None:
        raise ValueError(f"{src_path}: missing DT_STRTAB or DT_STRSZ")

    strtab_off = vaddr_to_offset(load_phdrs, strtab_vaddr)

    # First pass: inspect original DT_NEEDED & DT_SONAME
    orig_needed: list[str] = []
    orig_soname: str | None = None
    for d_tag, d_val in dyn_entries:
        if d_tag == DT_NEEDED:
            orig_needed.append(read_cstr(data, strtab_off + d_val))
        elif d_tag == DT_SONAME:
            orig_soname = read_cstr(data, strtab_off + d_val)

    # Collect unique string offsets to patch in .dynstr
    patched_offsets: dict[int, tuple[str, str]] = {}

    def patch_dynstr_at(str_rel_off: int, old_str: str, new_str: str) -> None:
        abs_off = strtab_off + str_rel_off
        # Safety check: ensure we are NOT overwriting a suffix of a longer string
        if str_rel_off > 0 and data[abs_off - 1] != 0:
            raise ValueError(
                f"{src_path}: refusing to patch '{old_str}' at .dynstr+0x{str_rel_off:x} "
                "because preceding byte is non-NUL (shared string suffix)"
            )
        old_b = old_str.encode("ascii")
        new_b = new_str.encode("ascii")
        if len(new_b) > len(old_b):
            raise ValueError(
                f"{src_path}: replacement '{new_str}' ({len(new_b)}B) exceeds "
                f"original '{old_str}' ({len(old_b)}B) for in-place .dynstr patch"
            )
        data[abs_off : abs_off + len(new_b)] = new_b
        for pad_i in range(len(new_b), len(old_b)):
            data[abs_off + pad_i] = 0
        patched_offsets[str_rel_off] = (old_str, new_str)

    for d_tag, d_val in dyn_entries:
        if d_tag == DT_NEEDED:
            cur = read_cstr(data, strtab_off + d_val)
            if cur in rename_map and d_val not in patched_offsets:
                patch_dynstr_at(d_val, cur, rename_map[cur])
        elif d_tag == DT_SONAME and set_soname is not None:
            cur = read_cstr(data, strtab_off + d_val)
            if cur != set_soname and d_val not in patched_offsets:
                patch_dynstr_at(d_val, cur, set_soname)

    # Optional pass: rename colliding SHN_UNDEF symbols in .dynsym -> .dynstr
    renamed_syms: list[str] = []
    if sym_rename_map is None:
        sym_rename_map = DEFAULT_BIONIC_SYM_MAP
    if sym_rename_map and e_shoff and e_shnum:
        dynsym_off = None
        dynsym_size = None
        dynsym_entsize = 24
        for i in range(e_shnum):
            sh_pos = e_shoff + i * e_shentsize
            _sh_name, sh_type, _sh_flags, _sh_addr, sh_offset, sh_size, _sh_link, _sh_info, _sh_addralign, sh_entsize = (
                struct.unpack_from("<IIQQQQIIQQ", data, sh_pos)
            )
            if sh_type == SHT_DYNSYM:
                dynsym_off = sh_offset
                dynsym_size = sh_size
                if sh_entsize:
                    dynsym_entsize = sh_entsize
                break

        if dynsym_off is not None and dynsym_size is not None:
            # Collect candidate undefined symbols
            sym_targets: list[tuple[int, str, str]] = []
            seen_sym_offsets: set[int] = set()
            num_syms = dynsym_size // dynsym_entsize
            for i in range(num_syms):
                st_name, _st_info, _st_other, st_shndx = struct.unpack_from("<IBBH", data, dynsym_off + i * dynsym_entsize)
                if st_shndx != 0 or st_name == 0:
                    continue
                cur_name = read_cstr(data, strtab_off + st_name)
                if cur_name in sym_rename_map and st_name not in seen_sym_offsets:
                    seen_sym_offsets.add(st_name)
                    sym_targets.append((st_name, cur_name, sym_rename_map[cur_name]))

            # Patch longest names first so suffix-shared symbols (e.g. vfprintf -> fprintf) align automatically
            sym_targets.sort(key=lambda item: -len(item[1]))
            for st_name, old_name, new_name in sym_targets:
                now_name = read_cstr(data, strtab_off + st_name)
                if now_name == new_name:
                    renamed_syms.append(f"{old_name}->{new_name}(shared)")
                    continue
                if now_name != old_name:
                    raise ValueError(
                        f"{src_path}: unexpected .dynstr content '{now_name}' at +0x{st_name:x} (expected '{old_name}')"
                    )
                patch_dynstr_at(st_name, old_name, new_name)
                renamed_syms.append(f"{old_name}->{new_name}")

    # Second pass: compact .dynamic (deduplicate DT_NEEDED, optionally strip DT_VERNEED/VERSYM)
    new_dyn: list[tuple[int, int]] = []
    seen_needed_names: set[str] = set()
    stripped_tags: list[str] = []
    final_needed: list[str] = []
    final_soname: str | None = None

    for d_tag, d_val in dyn_entries:
        if strip_verneed and d_tag in (DT_VERNEED, DT_VERNEEDNUM, DT_VERSYM):
            tag_name = {DT_VERNEED: "DT_VERNEED", DT_VERNEEDNUM: "DT_VERNEEDNUM", DT_VERSYM: "DT_VERSYM"}[d_tag]
            stripped_tags.append(tag_name)
            continue
        if d_tag == DT_NEEDED:
            name_now = read_cstr(data, strtab_off + d_val)
            if dedup_needed and name_now in seen_needed_names:
                continue
            seen_needed_names.add(name_now)
            final_needed.append(name_now)
        elif d_tag == DT_SONAME:
            final_soname = read_cstr(data, strtab_off + d_val)
        new_dyn.append((d_tag, d_val))

    # Write compacted .dynamic entries + DT_NULL padding for removed slots
    for idx, (d_tag, d_val) in enumerate(new_dyn):
        struct.pack_into("<qQ", data, dyn_offset + idx * 16, d_tag, d_val)
    for idx in range(len(new_dyn), len(dyn_entries) + 1):
        if idx < max_entries:
            struct.pack_into("<qQ", data, dyn_offset + idx * 16, DT_NULL, 0)

    dst_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = dst_path.with_suffix(dst_path.suffix + ".tmp")
    tmp_path.write_bytes(data)
    shutil.move(str(tmp_path), str(dst_path))

    return {
        "input": str(src_path),
        "output": str(dst_path),
        "orig_soname": orig_soname,
        "final_soname": final_soname,
        "orig_needed": orig_needed,
        "final_needed": final_needed,
        "stripped_tags": stripped_tags,
        "renamed_syms": renamed_syms,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Relink Android ARM64 ELF DT_NEEDED for HarmonyOS Route B.")
    parser.add_argument("input", type=Path, help="Input Android ARM64 .so file")
    parser.add_argument("output", type=Path, help="Output patched .so file")
    parser.add_argument(
        "--map",
        action="append",
        default=[],
        help="Additional/override OLD=NEW mapping (repeatable, e.g. --map libc.so=libb.so)",
    )
    parser.add_argument("--no-default-map", action="store_true", help="Do not apply default Route B mapping.")
    parser.add_argument("--set-soname", help="Optional replacement DT_SONAME (must be <= original length).")
    parser.add_argument("--keep-verneed", action="store_true", help="Keep DT_VERNEED/DT_VERSYM entries.")
    parser.add_argument("--no-sym-rename", action="store_true", help="Disable colliding Bionic libc symbol renaming.")
    args = parser.parse_args()

    mapping = {} if args.no_default_map else dict(DEFAULT_ROUTE_B_MAP)
    for item in args.map:
        if "=" not in item:
            print(f"[FAIL] Invalid --map entry (expected OLD=NEW): {item}", file=sys.stderr)
            return 2
        k, v = item.split("=", 1)
        mapping[k.strip()] = v.strip()

    res = relink_elf(
        src_path=args.input,
        dst_path=args.output,
        rename_map=mapping,
        set_soname=args.set_soname,
        strip_verneed=not args.keep_verneed,
        sym_rename_map={} if args.no_sym_rename else DEFAULT_BIONIC_SYM_MAP,
    )
    print(f"[OK] Relinked {Path(res['input']).name} -> {res['output']}")
    print(f"     DT_NEEDED : {res['orig_needed']} -> {res['final_needed']}")
    print(f"     DT_SONAME : {res['orig_soname']} -> {res['final_soname']}")
    print(f"     Stripped  : {res['stripped_tags']}")
    print(f"     SymRename : {len(res['renamed_syms'])} symbol(s)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
