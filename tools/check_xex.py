#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate compiled PE + XEX2 System DLL binary for Xbox 360 kernel safety."""

import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path

from inspect_xex2 import inspect_xex

FP_MNEMONIC_RE = re.compile(
    r"^\s*[0-9a-fA-F]+:\s+(?:[0-9a-fA-F]{2}\s+){4}\s*("
    r"lfs\w*|lfd\w*|stfs\w*|stfd\w*|fmr\w*|fneg\w*|fabs\w*|"
    r"fadd\w*|fsub\w*|fmul\w*|fdiv\w*|fmadd\w*|fmsub\w*|fnmadd\w*|fnmsub\w*|"
    r"frsp\w*|fctiw\w*|fcfid\w*|fcmp\w*|fsqrt\w*|fres\w*|frsqrte\w*"
    r")\b"
)


def parse_pe_sections(pe_path: Path):
    data = pe_path.read_bytes()
    if data[:2] != b"MZ":
        raise SystemExit(f"FAIL: {pe_path} missing MZ header")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        raise SystemExit(f"FAIL: {pe_path} missing PE signature")
    coff_off = e_lfanew + 4
    machine, nsec, _, _, _, opt_sz, _ = struct.unpack_from("<HHIIIHH", data, coff_off)
    if machine != 0x01F2:
        raise SystemExit(f"FAIL: unexpected PE machine 0x{machine:04X} (expected 0x01F2)")
    opt_off = coff_off + 20
    image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
    size_of_image = struct.unpack_from("<I", data, opt_off + 56)[0]
    sec_off = opt_off + opt_sz
    sections = []
    for i in range(nsec):
        off = sec_off + i * 40
        raw_name, vsize, rva, rsz, raw_ptr, _, _, _, chars = struct.unpack_from(
            "<8sIIIIIIII", data, off
        )
        name = raw_name.split(b"\x00", 1)[0].decode("ascii", "replace")
        sections.append(
            {
                "name": name,
                "vsize": vsize,
                "rva": rva,
                "rsz": rsz,
                "raw_ptr": raw_ptr,
                "bss_gap": max(0, vsize - rsz),
                "chars": chars,
            }
        )
    return image_base, size_of_image, sections


def read_pe_u32_be(pe_bytes: bytes, image_base: int, sections, va: int) -> int:
    rva = va - image_base
    for sec in sections:
        if sec["rva"] <= rva < sec["rva"] + sec["rsz"] - 3:
            foff = sec["raw_ptr"] + (rva - sec["rva"])
            return struct.unpack_from(">I", pe_bytes, foff)[0]
    raise SystemExit(f"FAIL: VA 0x{va:08X} outside mapped PE sections")


def find_fpu_shim_bounds(objdump: str, exe_path: Path):
    res = subprocess.run(
        [objdump, "-t", str(exe_path)],
        capture_output=True,
        text=True,
        check=False,
    )
    start_va = None
    end_va = None
    # PE symbol tables don't always carry assembly labels after stripping; fall back
    # to scanning .text disassembly for exact marker comments or symbol table hits.
    for line in res.stdout.splitlines():
        if "hub_fpu_shim_start" in line:
            m = re.search(r"\b([0-9a-fA-F]{8})\b", line)
            if m:
                start_va = int(m.group(1), 16)
        if "hub_fpu_shim_end" in line:
            m = re.search(r"\b([0-9a-fA-F]{8})\b", line)
            if m:
                end_va = int(m.group(1), 16)
    return start_va, end_va


STACK_ALLOC_RE = re.compile(
    r"^\s*[0-9a-fA-F]+:\s+(?:[0-9a-fA-F]{2}\s+){4}\s*stwu\s+r?1\s*,\s*(-?\d+)\(r?1\)"
)


def disassemble_text(objdump: str, exe_path: Path) -> str:
    return subprocess.run(
        [objdump, "-d", str(exe_path)],
        capture_output=True,
        text=True,
        check=True,
    ).stdout


def check_no_fp(objdump: str, exe_path: Path, dis_text: str):
    start_va, end_va = find_fpu_shim_bounds(objdump, exe_path)

    offending = []
    in_symbol = ""
    for line in dis_text.splitlines():
        sym_m = re.match(r"^[0-9a-fA-F]+\s+<([^>]+)>:", line)
        if sym_m:
            in_symbol = sym_m.group(1)
            continue
        m = FP_MNEMONIC_RE.match(line)
        if m:
            addr_m = re.match(r"^\s*([0-9a-fA-F]+):", line)
            addr = int(addr_m.group(1), 16) if addr_m else 0
            allowed = False
            if start_va is not None and end_va is not None and start_va <= addr < end_va:
                allowed = True
            elif in_symbol in ("xui_propval_set_float", "xui_figure_fill_solid"):
                allowed = True
            if not allowed:
                offending.append(line.strip())

    # Secondary structural check: if two lfs f1 stubs exist without symbol table,
    # ensure the ONLY FP instructions are those two exact UI-thread bridges.
    if offending:
        non_shim = [
            l
            for l in offending
            if "lfs\t1, 96(1)" not in l and "lfs 1, 96(1)" not in l
        ]
        if non_shim or len(offending) > 2:
            raise SystemExit(
                "FAIL: hardware FP instructions found outside UI-thread shims:\n  "
                + "\n  ".join(offending[:20])
            )
    return len(offending)


def check_ppc64_stack_frames(dis_text: str):
    """Ensure every stwu r1 frame reserves >= 96 bytes (Xbox 360 ABI spill zone) and is 16-byte aligned."""
    bad = []
    min_frame = None
    frame_count = 0
    for line in dis_text.splitlines():
        m = STACK_ALLOC_RE.match(line)
        if not m:
            continue
        delta = int(m.group(1), 10)
        if delta >= 0:
            bad.append(line.strip())
            continue
        size = -delta
        frame_count += 1
        min_frame = size if min_frame is None else min(min_frame, size)
        if size < 96 or (size % 16) != 0:
            bad.append(line.strip())
    if bad:
        raise SystemExit(
            "FAIL: unsafe PPC64 stack frame (< 96 bytes or non-16B aligned):\n  "
            + "\n  ".join(bad[:20])
        )
    return frame_count, (min_frame or 0)


def check_no_newlib_hazards(map_path: Path):
    text = map_path.read_text(encoding="utf-8", errors="replace")
    forbidden = ("libc_a-syscalls.o", "libc_a-svfprintf.o", "libc_a-findfp.o", "_impure_ptr", "_sbrk")
    hits = [tok for tok in forbidden if tok in text]
    if hits:
        raise SystemExit(
            f"FAIL: forbidden Newlib stdio/heap references found in {map_path}: {hits}"
        )


def check_ctors_table(map_path: Path, exe_path: Path, image_base: int, sections):
    syms = {}
    global_sub_i_vas = set()
    for line in map_path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"^\s+[0-9a-fA-F]+:[0-9a-fA-F]+\s+(\S+)\s+([0-9a-fA-F]{8,16})\s+", line)
        if not m:
            continue
        sym = m.group(1)
        va = int(m.group(2), 16)
        syms[sym] = va
        if sym.startswith("_GLOBAL__sub_I_"):
            global_sub_i_vas.add(va)

    if "g_hub_ctors_start" not in syms or "g_hub_ctors_end" not in syms:
        raise SystemExit("FAIL: missing g_hub_ctors_start/g_hub_ctors_end in map")

    start_va = syms["g_hub_ctors_start"]
    end_va = syms["g_hub_ctors_end"]
    if end_va <= start_va or ((end_va - start_va) % 4) != 0:
        raise SystemExit(
            f"FAIL: invalid .ctors span 0x{start_va:08X}..0x{end_va:08X}"
        )

    slot_count = (end_va - start_va) // 4 - 1
    if slot_count < 1 or slot_count != len(global_sub_i_vas):
        raise SystemExit(
            f"FAIL: .ctors slot count {slot_count} != _GLOBAL__sub_I_* count {len(global_sub_i_vas)}"
        )

    pe_bytes = exe_path.read_bytes()
    if read_pe_u32_be(pe_bytes, image_base, sections, start_va) != 0:
        raise SystemExit("FAIL: g_hub_ctors_start sentinel is non-zero")
    if read_pe_u32_be(pe_bytes, image_base, sections, end_va) != 0:
        raise SystemExit("FAIL: g_hub_ctors_end sentinel is non-zero")

    table_vas = {
        read_pe_u32_be(pe_bytes, image_base, sections, va)
        for va in range(start_va + 4, end_va, 4)
    }
    if table_vas != global_sub_i_vas:
        raise SystemExit(
            f"FAIL: .ctors VAs {[hex(x) for x in sorted(table_vas)]} != "
            f"_GLOBAL__sub_I_* {[hex(x) for x in sorted(global_sub_i_vas)]}"
        )
    return len(table_vas)


def check_imports(xex_info):
    libs = [lib["name"] for lib in xex_info.get("import_libraries", [])]
    if libs != ["xboxkrnl.exe"]:
        raise SystemExit(f"FAIL: unexpected XEX import libraries {libs!r} (expected ['xboxkrnl.exe'])")
    for lib in xex_info["import_libraries"]:
        bad = [r for r in lib["records"] if r.get("type") != 0]
        if bad:
            raise SystemExit(f"FAIL: non-DATA import records in {lib['name']}: {bad[:5]}")
    return len(xex_info["import_libraries"][0]["records"])


def check_sysdll_opt_headers(xex_info):
    headers = {}
    for oh in xex_info.get("opt_headers", []):
        hid = int(oh["id"], 16)
        hval = int(oh["value"], 16)
        headers[hid] = hval

    if 0x00020104 in headers:
        raise SystemExit(
            f"FAIL: forbidden TLS_INFO (0x00020104) optional header present on System DLL (value=0x{headers[0x00020104]:08X})"
        )
    if 0x00030000 in headers:
        raise SystemExit(
            f"FAIL: forbidden SYSTEM_FLAGS (0x00030000) optional header present on System DLL (value=0x{headers[0x00030000]:08X})"
        )
    required = (0x000003FF, 0x00010100, 0x00010201, 0x000103FF)
    missing = [f"0x{hid:08X}" for hid in required if hid not in headers]
    if missing:
        raise SystemExit(
            f"FAIL: missing required System DLL optional headers {missing!r}"
        )
    if headers[0x00010201] != 0x91500000:
        raise SystemExit(
            f"FAIL: IMAGE_BASE_ADDRESS (0x00010201) = 0x{headers[0x00010201]:08X} != 0x91500000"
        )
    return len(xex_info.get("opt_headers", []))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--objdump", default=None, help="Path to llvm-objdump")
    ap.add_argument("--map", type=Path, default=None, help="Linker map file to check")
    ap.add_argument("exe", type=Path, help="Input linked PE .exe")
    ap.add_argument("xex", type=Path, help="Output SynthXEX .xex")
    args = ap.parse_args()

    if args.map and args.map.exists():
        check_no_newlib_hazards(args.map)

    image_base, pe_image_size, sections = parse_pe_sections(args.exe)
    for sec in sections:
        if sec["bss_gap"] != 0:
            raise SystemExit(
                f"FAIL: section {sec['name']} has non-zero BssGap=0x{sec['bss_gap']:X} "
                f"(vsize=0x{sec['vsize']:X}, rsz=0x{sec['rsz']:X})"
            )

    ctor_count = 0
    if args.map and args.map.exists():
        ctor_count = check_ctors_table(args.map, args.exe, image_base, sections)

    xex_info = inspect_xex(args.xex)
    if xex_info["magic"] != "XEX2":
        raise SystemExit(f"FAIL: invalid magic {xex_info['magic']!r}")
    mod_flags = int(xex_info["module_flags"], 16)
    if mod_flags != 0x0000000A:
        raise SystemExit(f"FAIL: ModuleFlags=0x{mod_flags:08X} != 0x0000000A")
    base = int(xex_info["base_address"], 16)
    if base != 0x91500000:
        raise SystemExit(f"FAIL: BaseAddress=0x{base:08X} != 0x91500000")
    xex_img_sz = int(xex_info["security"]["image_size"])
    if xex_img_sz < pe_image_size:
        raise SystemExit(
            f"FAIL: XEX image size 0x{xex_img_sz:X} < PE SizeOfImage 0x{pe_image_size:X}"
        )
    if base + pe_image_size > 0x91680000:
        raise SystemExit(
            f"FAIL: Image range 0x{base:08X}..0x{base + pe_image_size:08X} "
            "overlaps ximecore.xex at 0x91680000"
        )

    opt_headers_count = check_sysdll_opt_headers(xex_info)
    krnl_imports = check_imports(xex_info)

    shim_fp_count = 0
    stack_frames = 0
    min_stack_frame = 0
    if args.objdump:
        dis_text = disassemble_text(args.objdump, args.exe)
        shim_fp_count = check_no_fp(args.objdump, args.exe, dis_text)
        stack_frames, min_stack_frame = check_ppc64_stack_frames(dis_text)

    print(
        f"OK: {args.xex.name} | flags=0x{mod_flags:08X} opt_headers={opt_headers_count} "
        f"base=0x{base:08X} image=0x{xex_img_sz:X} pe=0x{pe_image_size:X} "
        f"(top=0x{base + pe_image_size:08X} <= 0x91680000) "
        f"krnl_data_imports={krnl_imports} ctors={ctor_count} "
        f"allowlisted_ui_fp_insns={shim_fp_count} "
        f"stack_frames={stack_frames}(min={min_stack_frame})"
    )


if __name__ == "__main__":
    main()
