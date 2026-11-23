#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
XEX2 Header, Optional Header, Import Table, Security Info & PE Section Inspector.
Supports:
  - Encryption: NONE (encType=0) and Devkit AES-128 (encType=1)
  - Compression: NONE (compType=1), BASIC (compType=2), NORMAL LZX (compType=3)
"""

import argparse
import json
import struct
from pathlib import Path

MODULE_FLAG_NAMES = [
    (0x00000001, "TITLE"),
    (0x00000002, "EXPORTS_TO_TITLE"),
    (0x00000004, "SYSTEM_DEBUGGER"),
    (0x00000008, "DLL_MODULE"),
    (0x00000010, "MODULE_PATCH"),
    (0x00000020, "FULL_PATCH"),
    (0x00000040, "DELTA_PATCH"),
    (0x00000080, "USER_MODE"),
]

OPT_HEADER_NAMES = {
    0x000002FF: "RESOURCE_INFO",
    0x000003FF: "FILE_FORMAT_INFO",
    0x00000405: "DELTA_PATCH_DESCRIPTOR",
    0x000005FF: "BOUNDING_PATH",
    0x00008005: "DEVICE_ID",
    0x00010001: "ORIGINAL_BASE_ADDRESS",
    0x00010100: "ENTRY_POINT",
    0x00010201: "IMAGE_BASE_ADDRESS",
    0x000103FF: "IMPORT_LIBRARIES",
    0x00018002: "CHECKSUM_TIMESTAMP",
    0x00018102: "ENABLED_FOR_CALLCAP",
    0x00018200: "ENABLED_FOR_FASTCAP",
    0x000183FF: "ORIGINAL_PE_NAME",
    0x000200FF: "STATIC_LIBRARIES",
    0x00020104: "TLS_INFO",
    0x00020200: "DEFAULT_STACK_SIZE",
    0x00020301: "DEFAULT_FILESYSTEM_CACHE_SIZE",
    0x00020401: "DEFAULT_HEAP_SIZE",
    0x00028002: "PAGE_HEAP_SIZE_AND_FLAGS",
    0x00030000: "SYSTEM_FLAGS",
    0x00040006: "EXECUTION_ID",
    0x000401FF: "TITLE_WORKSPACE_SIZE",
    0x00040204: "GAME_RATINGS",
    0x00040310: "LAN_KEY",
    0x00040404: "XBOX360_LOGO",
    0x000405FF: "MULTIDISC_MEDIA_IDS",
    0x000406FF: "ALTERNATE_TITLE_IDS",
    0x00040701: "ADDITIONAL_TITLE_MEMORY",
    0x000E0004: "EXPORTS_BY_NAME",
}

COMP_TYPES = {0: "NONE", 1: "BASIC", 2: "NORMAL_LZX", 3: "DELTA"}
ENC_TYPES = {0: "NONE", 1: "NORMAL_AES"}

# Pure-Python AES-128 decryption (no external crypto dependencies required)
_INV_SBOX = (
    0x52,0x09,0x6A,0xD5,0x30,0x36,0xA5,0x38,0xBF,0x40,0xA3,0x9E,0x81,0xF3,0xD7,0xFB,
    0x7C,0xE3,0x39,0x82,0x9B,0x2F,0xFF,0x87,0x34,0x8E,0x43,0x44,0xC4,0xDE,0xE9,0xCB,
    0x54,0x7B,0x94,0x32,0xA6,0xC2,0x23,0x3D,0xEE,0x4C,0x95,0x0B,0x42,0xFA,0xC3,0x4E,
    0x08,0x2E,0xA1,0x66,0x28,0xD9,0x24,0xB2,0x76,0x5B,0xA2,0x49,0x6D,0x8B,0xD1,0x25,
    0x72,0xF8,0xF6,0x64,0x86,0x68,0x98,0x16,0xD4,0xA4,0x5C,0xCC,0x5D,0x65,0xB6,0x92,
    0x6C,0x70,0x48,0x50,0xFD,0xED,0xB9,0xDA,0x5E,0x15,0x46,0x57,0xA7,0x8D,0x9D,0x84,
    0x90,0xD8,0xAB,0x00,0x8C,0xBC,0xD3,0x0A,0xF7,0xE4,0x58,0x05,0xB8,0xB3,0x45,0x06,
    0xD0,0x2C,0x1E,0x8F,0xCA,0x3F,0x0F,0x02,0xC1,0xAF,0xBD,0x03,0x01,0x13,0x8A,0x6B,
    0x3A,0x91,0x11,0x41,0x4F,0x67,0xDC,0xEA,0x97,0xF2,0xCF,0xCE,0xF0,0xB4,0xE6,0x73,
    0x96,0xAC,0x74,0x22,0xE7,0xAD,0x35,0x85,0xE2,0xF9,0x37,0xE8,0x1C,0x75,0xDF,0x6E,
    0x47,0xF1,0x1A,0x71,0x1D,0x29,0xC5,0x89,0x6F,0xB7,0x62,0x0E,0xAA,0x18,0xBE,0x1B,
    0xFC,0x56,0x3E,0x4B,0xC6,0xD2,0x79,0x20,0x9A,0xDB,0xC0,0xFE,0x78,0xCD,0x5A,0xF4,
    0x1F,0xDD,0xA8,0x33,0x88,0x07,0xC7,0x31,0xB1,0x12,0x10,0x59,0x27,0x80,0xEC,0x5F,
    0x60,0x51,0x7F,0xA9,0x19,0xB5,0x4A,0x0D,0x2D,0xE5,0x7A,0x9F,0x93,0xC9,0x9C,0xEF,
    0xA0,0xE0,0x3B,0x4D,0xAE,0x2A,0xF5,0xB0,0xC8,0xEB,0xBB,0x3C,0x83,0x53,0x99,0x61,
    0x17,0x2B,0x04,0x7E,0xBA,0x77,0xD6,0x26,0xE1,0x69,0x14,0x63,0x55,0x21,0x0C,0x7D,
)
_SBOX = (
    0x63,0x7C,0x77,0x7B,0xF2,0x6B,0x6F,0xC5,0x30,0x01,0x67,0x2B,0xFE,0xD7,0xAB,0x76,
    0xCA,0x82,0xC9,0x7D,0xFA,0x59,0x47,0xF0,0xAD,0xD4,0xA2,0xAF,0x9C,0xA4,0x72,0xC0,
    0xB7,0xFD,0x93,0x26,0x36,0x3F,0xF7,0xCC,0x34,0xA5,0xE5,0xF1,0x71,0xD8,0x31,0x15,
    0x04,0xC7,0x23,0xC3,0x18,0x96,0x05,0x9A,0x07,0x12,0x80,0xE2,0xEB,0x27,0xB2,0x75,
    0x09,0x83,0x2C,0x1A,0x1B,0x6E,0x5A,0xA0,0x52,0x3B,0xD6,0xB3,0x29,0xE3,0x2F,0x84,
    0x53,0xD1,0x00,0xED,0x20,0xFC,0xB1,0x5B,0x6A,0xCB,0xBE,0x39,0x4A,0x4C,0x58,0xCF,
    0xD0,0xEF,0xAA,0xFB,0x43,0x4D,0x33,0x85,0x45,0xF9,0x02,0x7F,0x50,0x3C,0x9F,0xA8,
    0x51,0xA3,0x40,0x8F,0x92,0x9D,0x38,0xF5,0xBC,0xB6,0xDA,0x21,0x10,0xFF,0xF3,0xD2,
    0xCD,0x0C,0x13,0xEC,0x5F,0x97,0x44,0x17,0xC4,0xA7,0x7E,0x3D,0x64,0x5D,0x19,0x73,
    0x60,0x81,0x4F,0xDC,0x22,0x2A,0x90,0x88,0x46,0xEE,0xB8,0x14,0xDE,0x5E,0x0B,0xDB,
    0xE0,0x32,0x3A,0x0A,0x49,0x06,0x24,0x5C,0xC2,0xD3,0xAC,0x62,0x91,0x95,0xE4,0x79,
    0xE7,0xC8,0x37,0x6D,0x8D,0xD5,0x4E,0xA9,0x6C,0x56,0xF4,0xEA,0x65,0x7A,0xAE,0x08,
    0xBA,0x78,0x25,0x2E,0x1C,0xA6,0xB4,0xC6,0xE8,0xDD,0x74,0x1F,0x4B,0xBD,0x8B,0x8A,
    0x70,0x3E,0xB5,0x66,0x48,0x03,0xF6,0x0E,0x61,0x35,0x57,0xB9,0x86,0xC1,0x1D,0x9E,
    0xE1,0xF8,0x98,0x11,0x69,0xD9,0x8E,0x94,0x9B,0x1E,0x87,0xE9,0xCE,0x55,0x28,0xDF,
    0x8C,0xA1,0x89,0x0D,0xBF,0xE6,0x42,0x68,0x41,0x99,0x2D,0x0F,0xB0,0x54,0xBB,0x16,
)
_RCON = (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36)


def _xtime(a: int) -> int:
    return ((a << 1) ^ 0x1B) & 0xFF if (a & 0x80) else (a << 1)


def _gmul(a: int, b: int) -> int:
    p = 0
    for _ in range(8):
        if b & 1:
            p ^= a
        a = _xtime(a)
        b >>= 1
    return p


_MUL9 = [_gmul(i, 9) for i in range(256)]
_MUL11 = [_gmul(i, 11) for i in range(256)]
_MUL13 = [_gmul(i, 13) for i in range(256)]
_MUL14 = [_gmul(i, 14) for i in range(256)]


def _aes128_expand_key(key: bytes) -> list[list[int]]:
    rk = [list(key[i : i + 4]) for i in range(0, 16, 4)]
    for i in range(4, 44):
        t = list(rk[i - 1])
        if i % 4 == 0:
            t = [_SBOX[t[1]] ^ _RCON[i // 4 - 1], _SBOX[t[2]], _SBOX[t[3]], _SBOX[t[0]]]
        rk.append([rk[i - 4][j] ^ t[j] for j in range(4)])
    return [sum(rk[r * 4 : r * 4 + 4], []) for r in range(11)]


def _aes128_dec_block(block: bytes, rks: list[list[int]]) -> bytes:
    s = [block[i] ^ rks[10][i] for i in range(16)]
    for r in range(9, 0, -1):
        # InvShiftRows + InvSubBytes
        t = [_INV_SBOX[s[(i - 4 * (i % 4)) % 16]] for i in range(16)]
        # AddRoundKey
        rk = rks[r]
        for i in range(16):
            t[i] ^= rk[i]
        # InvMixColumns
        for c in range(0, 16, 4):
            a0, a1, a2, a3 = t[c], t[c + 1], t[c + 2], t[c + 3]
            s[c] = _MUL14[a0] ^ _MUL11[a1] ^ _MUL13[a2] ^ _MUL9[a3]
            s[c + 1] = _MUL9[a0] ^ _MUL14[a1] ^ _MUL11[a2] ^ _MUL13[a3]
            s[c + 2] = _MUL13[a0] ^ _MUL9[a1] ^ _MUL14[a2] ^ _MUL11[a3]
            s[c + 3] = _MUL11[a0] ^ _MUL13[a1] ^ _MUL9[a2] ^ _MUL14[a3]
    t = [_INV_SBOX[s[(i - 4 * (i % 4)) % 16]] ^ rks[0][i] for i in range(16)]
    return bytes(t)


def aes128_ecb_decrypt(key: bytes, data: bytes) -> bytes:
    rks = _aes128_expand_key(key)
    return b"".join(_aes128_dec_block(data[i : i + 16], rks) for i in range(0, len(data), 16))


def aes128_cbc_decrypt(key: bytes, data: bytes, iv: bytes = b"\x00" * 16) -> bytes:
    rks = _aes128_expand_key(key)
    out = bytearray(len(data))
    prev = iv
    for i in range(0, len(data), 16):
        blk = data[i : i + 16]
        if len(blk) < 16:
            break
        dec = _aes128_dec_block(blk, rks)
        for j in range(16):
            out[i + j] = dec[j] ^ prev[j]
        prev = blk
    return bytes(out)


def unpack_version(v: int) -> str:
    major = (v >> 28) & 0xF
    minor = (v >> 24) & 0xF
    build = (v >> 8) & 0xFFFF
    qfe = v & 0xFF
    return f"{major}.{minor}.{build}.{qfe}"


def decode_flags(val: int, table) -> list[str]:
    names = [name for bit, name in table if val & bit]
    known = sum(bit for bit, _ in table)
    rem = val & ~known
    if rem:
        names.append(f"UNKNOWN_0x{rem:08X}")
    return names


def decompress_basic(pe_raw: bytes, blocks: list[tuple[int, int]]) -> bytes:
    out = bytearray()
    pos = 0
    for data_sz, zero_sz in blocks:
        if data_sz:
            out.extend(pe_raw[pos : pos + data_sz])
            pos += data_sz
        if zero_sz:
            out.extend(b"\x00" * zero_sz)
    return bytes(out)


class BitReader:
    def __init__(self, data: bytes):
        self.data = data
        self.byte_pos = 0
        self.bit_buf = 0
        self.bits_left = 0

    def ensure(self, n: int):
        while self.bits_left < n:
            if self.byte_pos + 1 < len(self.data):
                word = self.data[self.byte_pos] | (self.data[self.byte_pos + 1] << 8)
                self.byte_pos += 2
            elif self.byte_pos < len(self.data):
                word = self.data[self.byte_pos]
                self.byte_pos += 1
            else:
                word = 0
            self.bit_buf = (self.bit_buf << 16) | word
            self.bits_left += 16

    def read_bits(self, n: int) -> int:
        if n == 0:
            return 0
        self.ensure(n)
        self.bits_left -= n
        val = (self.bit_buf >> self.bits_left) & ((1 << n) - 1)
        self.bit_buf &= (1 << self.bits_left) - 1
        return val

    def peek_bits(self, n: int) -> int:
        self.ensure(n)
        return (self.bit_buf >> (self.bits_left - n)) & ((1 << n) - 1)

    def remove_bits(self, n: int):
        self.bits_left -= n
        self.bit_buf &= (1 << self.bits_left) - 1

    def align_to_16(self):
        rem = self.bits_left % 16
        if rem:
            self.remove_bits(rem)

    def read_le32_aligned(self) -> int:
        words_buffered = self.bits_left // 16
        pos = self.byte_pos - words_buffered * 2
        self.bits_left = 0
        self.bit_buf = 0
        val = struct.unpack_from("<I", self.data, pos)[0]
        self.byte_pos = pos + 4
        return val

    def read_bytes_aligned(self, n: int) -> bytes:
        words_buffered = self.bits_left // 16
        pos = self.byte_pos - words_buffered * 2
        self.bits_left = 0
        self.bit_buf = 0
        out = self.data[pos : pos + n]
        self.byte_pos = pos + n + (n & 1)
        return out


LZX_POSITION_BASE = []
LZX_EXTRA_BITS = []


def _init_lzx_tables():
    if LZX_POSITION_BASE:
        return
    base = 0
    for slot in range(51):
        extra = 0 if slot < 4 else (17 if slot >= 36 else (slot >> 1) - 1)
        LZX_EXTRA_BITS.append(extra)
        LZX_POSITION_BASE.append(base)
        base += 1 << extra


def build_huff_table(lengths: list[int], table_bits: int = 12):
    max_len = max(lengths) if lengths else 0
    if max_len == 0:
        return None
    bl_count = [0] * (max_len + 1)
    for l in lengths:
        if l > 0:
            bl_count[l] += 1
    code = 0
    next_code = [0] * (max_len + 1)
    for bits in range(1, max_len + 1):
        code = (code + bl_count[bits - 1]) << 1
        next_code[bits] = code
    fast_size = 1 << table_bits
    fast = [None] * fast_size
    overflow = {}
    for sym, l in enumerate(lengths):
        if l == 0:
            continue
        c = next_code[l]
        next_code[l] += 1
        if l <= table_bits:
            shift = table_bits - l
            start = c << shift
            for i in range(1 << shift):
                fast[start + i] = (sym, l)
        else:
            overflow[(l, c)] = sym
    return (fast, overflow, table_bits, max_len)


def decode_huff(br: BitReader, table) -> int:
    fast, overflow, table_bits, max_len = table
    entry = fast[br.peek_bits(table_bits)]
    if entry is not None:
        sym, l = entry
        br.remove_bits(l)
        return sym
    br.ensure(max_len)
    for l in range(table_bits + 1, max_len + 1):
        c = (br.bit_buf >> (br.bits_left - l)) & ((1 << l) - 1)
        sym = overflow.get((l, c))
        if sym is not None:
            br.remove_bits(l)
            return sym
    raise ValueError("Invalid LZX Huffman symbol")


def read_huff_lengths(br: BitReader, lengths: list[int], start: int, end: int):
    pre_lens = [br.read_bits(4) for _ in range(20)]
    pre_tbl = build_huff_table(pre_lens, 8)
    i = start
    while i < end:
        sym = decode_huff(br, pre_tbl)
        if sym == 17:
            zeros = br.read_bits(4) + 4
            for _ in range(zeros):
                if i < end:
                    lengths[i] = 0
                    i += 1
        elif sym == 18:
            zeros = br.read_bits(5) + 20
            for _ in range(zeros):
                if i < end:
                    lengths[i] = 0
                    i += 1
        elif sym == 19:
            same = br.read_bits(1) + 4
            sym2 = decode_huff(br, pre_tbl)
            val = (lengths[i] - sym2) % 17
            for _ in range(same):
                if i < end:
                    lengths[i] = val
                    i += 1
        else:
            lengths[i] = (lengths[i] - sym) % 17
            i += 1


def decompress_lzx_chunk(chunk_data: bytes, out_size: int, window_size: int, state: dict) -> bytes:
    _init_lzx_tables()
    br = BitReader(chunk_data)
    win = state["window"]
    win_pos = state["win_pos"]
    R0, R1, R2 = state["R"]
    main_lens = state["main_lens"]
    len_lens = state["len_lens"]
    pos_slots = {32768: 30, 65536: 32, 131072: 34, 262144: 36, 524288: 38, 1048576: 42, 2097152: 50}.get(
        window_size, 30
    )
    num_main = 256 + pos_slots * 8
    if len(main_lens) != num_main:
        main_lens = [0] * num_main
        state["main_lens"] = main_lens
    if not state["intel_read"]:
        if br.read_bits(1):
            _ = br.read_bits(32)
        state["intel_read"] = True
    out = bytearray()
    while len(out) < out_size:
        block_type = br.read_bits(3)
        block_len = br.read_bits(24)
        if block_len == 0:
            break
        if block_type == 3:
            br.align_to_16()
            R0 = br.read_le32_aligned()
            R1 = br.read_le32_aligned()
            R2 = br.read_le32_aligned()
            for b in br.read_bytes_aligned(block_len):
                win[win_pos] = b
                win_pos = (win_pos + 1) % window_size
                out.append(b)
            continue
        aligned_tbl = build_huff_table([br.read_bits(3) for _ in range(8)], 7) if block_type == 2 else None
        read_huff_lengths(br, main_lens, 0, 256)
        read_huff_lengths(br, main_lens, 256, num_main)
        read_huff_lengths(br, len_lens, 0, 249)
        main_tbl = build_huff_table(main_lens, 12)
        len_tbl = build_huff_table(len_lens, 10)
        rem = block_len
        while rem > 0:
            sym = decode_huff(br, main_tbl)
            if sym < 256:
                win[win_pos] = sym
                win_pos = (win_pos + 1) % window_size
                out.append(sym)
                rem -= 1
            else:
                sym -= 256
                pos_slot = sym >> 3
                len_hdr = sym & 7
                match_len = (decode_huff(br, len_tbl) + 9) if len_hdr == 7 else (len_hdr + 2)
                if pos_slot == 0:
                    match_off = R0
                elif pos_slot == 1:
                    match_off = R1
                    R1, R0 = R0, R1
                elif pos_slot == 2:
                    match_off = R2
                    R2, R0 = R0, R2
                else:
                    extra = LZX_EXTRA_BITS[pos_slot]
                    if block_type == 2 and extra >= 3:
                        verbatim = br.read_bits(extra - 3) << 3
                        aligned = decode_huff(br, aligned_tbl)
                        formatted = LZX_POSITION_BASE[pos_slot] + verbatim + aligned
                    else:
                        formatted = LZX_POSITION_BASE[pos_slot] + br.read_bits(extra)
                    match_off = formatted - 2
                    R2, R1, R0 = R1, R0, match_off
                src = (win_pos - match_off) % window_size
                for _ in range(match_len):
                    b = win[src]
                    src = (src + 1) % window_size
                    win[win_pos] = b
                    win_pos = (win_pos + 1) % window_size
                    out.append(b)
                rem -= match_len
    state["win_pos"] = win_pos
    state["R"] = [R0, R1, R2]
    return bytes(out)


def decompress_xex_normal_lzx(pe_raw: bytes, first_block_size: int, window_size: int, target_size: int) -> bytes:
    _init_lzx_tables()
    pos_slots = {32768: 30, 65536: 32, 131072: 34, 262144: 36, 524288: 38, 1048576: 42, 2097152: 50}.get(
        window_size, 30
    )
    win = bytearray(window_size)
    win_pos = 0
    R0, R1, R2 = 1, 1, 1
    main_lens = [0] * (256 + pos_slots * 8)
    len_lens = [0] * 249
    intel_read = False
    block_type = 0
    block_rem = 0
    main_tbl = len_tbl = aligned_tbl = None

    out = bytearray()
    pos = 0
    block_size = first_block_size
    while block_size > 0 and pos < len(pe_raw) and len(out) < target_size:
        block = pe_raw[pos : pos + block_size]
        pos += block_size
        next_block_size = struct.unpack_from(">I", block, 0)[0]
        cpos = 24
        while cpos + 2 <= len(block) and len(out) < target_size:
            chunk_sz = struct.unpack_from(">H", block, cpos)[0]
            cpos += 2
            if chunk_sz == 0:
                break
            chunk_data = block[cpos : cpos + chunk_sz]
            cpos += chunk_sz
            br = BitReader(chunk_data)
            if not intel_read:
                if br.read_bits(1):
                    _ = br.read_bits(32)
                intel_read = True
            frame_target = min(0x8000, target_size - len(out))
            frame_done = 0
            while frame_done < frame_target:
                if block_rem == 0:
                    block_type = br.read_bits(3)
                    block_rem = br.read_bits(24)
                    if block_rem == 0:
                        break
                    if block_type == 2:
                        aligned_tbl = build_huff_table([br.read_bits(3) for _ in range(8)], 7)
                    elif block_type not in (1, 3):
                        raise ValueError(f"Unsupported LZX block type {block_type}")
                    if block_type in (1, 2):
                        read_huff_lengths(br, main_lens, 0, 256)
                        read_huff_lengths(br, main_lens, 256, len(main_lens))
                        read_huff_lengths(br, len_lens, 0, 249)
                        main_tbl = build_huff_table(main_lens, 12)
                        len_tbl = build_huff_table(len_lens, 10)
                todo = min(block_rem, frame_target - frame_done)
                if block_type == 3:
                    br.align_to_16()
                    R0 = br.read_le32_aligned()
                    R1 = br.read_le32_aligned()
                    R2 = br.read_le32_aligned()
                    for bt in br.read_bytes_aligned(todo):
                        win[win_pos] = bt
                        win_pos = (win_pos + 1) % window_size
                        out.append(bt)
                    frame_done += todo
                    block_rem -= todo
                else:
                    while todo > 0:
                        sym = decode_huff(br, main_tbl)
                        if sym < 256:
                            win[win_pos] = sym
                            win_pos = (win_pos + 1) % window_size
                            out.append(sym)
                            todo -= 1
                            frame_done += 1
                            block_rem -= 1
                        else:
                            sym -= 256
                            pslot = sym >> 3
                            lhdr = sym & 7
                            mlen = (decode_huff(br, len_tbl) + 9) if lhdr == 7 else (lhdr + 2)
                            if pslot == 0:
                                moff = R0
                            elif pslot == 1:
                                moff = R1
                                R1, R0 = R0, R1
                            elif pslot == 2:
                                moff = R2
                                R2, R0 = R0, R2
                            else:
                                ex = LZX_EXTRA_BITS[pslot]
                                if block_type == 2 and ex >= 3:
                                    fmt = LZX_POSITION_BASE[pslot] + (br.read_bits(ex - 3) << 3) + decode_huff(br, aligned_tbl)
                                else:
                                    fmt = LZX_POSITION_BASE[pslot] + br.read_bits(ex)
                                moff = fmt - 2
                                R2, R1, R0 = R1, R0, moff
                            src = (win_pos - moff) % window_size
                            for _ in range(mlen):
                                bt = win[src]
                                src = (src + 1) % window_size
                                win[win_pos] = bt
                                win_pos = (win_pos + 1) % window_size
                                out.append(bt)
                            todo -= mlen
                            frame_done += mlen
                            block_rem -= mlen
        block_size = next_block_size
    return bytes(out[:target_size])


def parse_pe(pe_bytes: bytes, base_addr: int) -> dict:
    if len(pe_bytes) < 0x100 or pe_bytes[:2] != b"MZ":
        return {"error": f"Not MZ header (got {pe_bytes[:4]!r})"}
    e_lfanew = struct.unpack_from("<I", pe_bytes, 0x3C)[0]
    if pe_bytes[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        return {"error": "Missing PE\\0\\0 signature"}
    coff_off = e_lfanew + 4
    machine, num_sections, timedate, _, _, opt_size, chars = struct.unpack_from(
        "<HHIIIHH", pe_bytes, coff_off
    )
    opt_off = coff_off + 20
    (
        magic,
        _,
        _,
        size_of_code,
        size_of_init_data,
        size_of_uninit_data,
        entry_rva,
        _,
        _,
        pe_image_base,
        sec_align,
        file_align,
    ) = struct.unpack_from("<HBBIIIIIIIII", pe_bytes, opt_off)
    size_of_image, size_of_headers = struct.unpack_from("<II", pe_bytes, opt_off + 56)

    sec_off = opt_off + opt_size
    sections = []
    for i in range(num_sections):
        name_raw, vsize, rva, rsize, rptr, _, _, _, _, sec_chars = struct.unpack_from(
            "<8sIIIIIIHHI", pe_bytes, sec_off + i * 40
        )
        name = name_raw.split(b"\x00", 1)[0].decode("ascii", "replace")
        sections.append(
            {
                "name": name,
                "rva": rva,
                "va": base_addr + rva,
                "virtual_size": vsize,
                "raw_size": rsize,
                "raw_ptr": rptr,
                "characteristics": sec_chars,
                "unmapped_bss_gap": max(0, vsize - rsize),
            }
        )
    return {
        "machine": f"0x{machine:04X}",
        "characteristics": f"0x{chars:04X}",
        "pe_image_base": f"0x{pe_image_base:08X}",
        "entry_rva": f"0x{entry_rva:08X}",
        "size_of_image": size_of_image,
        "size_of_headers": size_of_headers,
        "section_alignment": sec_align,
        "file_alignment": file_align,
        "sections": sections,
    }


def read_pe_dword_be(pe_bytes: bytes, va: int, base_addr: int):
    rva = va - base_addr
    if 0 <= rva <= len(pe_bytes) - 4:
        return struct.unpack_from(">I", pe_bytes, rva)[0]
    return None


def inspect_xex(path: Path) -> dict:
    data = path.read_bytes()
    if data[:4] != b"XEX2":
        raise ValueError(f"{path}: invalid magic {data[:4]!r}")
    module_flags, pe_data_offset, reserved, security_offset, opt_header_count = struct.unpack_from(
        ">IIIII", data, 4
    )

    opt_headers = {}
    raw_opt_entries = []
    for i in range(opt_header_count):
        hid, hval = struct.unpack_from(">II", data, 0x18 + i * 8)
        raw_opt_entries.append((hid, hval))
        opt_headers[hid] = hval

    # Security info
    sec_header_size, sec_pe_size = struct.unpack_from(">II", data, security_offset)
    sec_image_info_size, sec_image_flags, sec_base_addr = struct.unpack_from(
        ">III", data, security_offset + 0x108
    )
    sec_aes_key_enc = data[security_offset + 0x150 : security_offset + 0x160]
    sec_export_table_addr = struct.unpack_from(">I", data, security_offset + 0x160)[0]
    sec_game_region, sec_media_types, sec_page_desc_count = struct.unpack_from(
        ">III", data, security_offset + 0x178
    )
    page_size = 0x1000 if (sec_image_flags & 0x10000000) else 0x10000

    base_addr = opt_headers.get(0x00010201, sec_base_addr)
    entry_point = opt_headers.get(0x00010100, 0)

    # File format info
    file_fmt = {}
    pe_bytes = None
    pe_raw = data[pe_data_offset:]
    if 0x000003FF in opt_headers:
        ff_off = opt_headers[0x000003FF]
        ff_size, enc_type, comp_type = struct.unpack_from(">IHH", data, ff_off)
        file_fmt = {
            "encryption": ENC_TYPES.get(enc_type, f"0x{enc_type:04X}"),
            "compression": COMP_TYPES.get(comp_type, f"0x{comp_type:04X}"),
            "enc_type_raw": enc_type,
            "comp_type_raw": comp_type,
        }
        if enc_type == 1:
            # Try devkit master key (00 * 16), then retail master key
            devkit_key = aes128_ecb_decrypt(b"\x00" * 16, sec_aes_key_enc)
            retail_key = aes128_ecb_decrypt(
                bytes.fromhex("20B185A59D28FDC340583FBB0896BF91"), sec_aes_key_enc
            )
            # Default to devkit key; validate MZ or first block SHA-1 if normal compressed
            pe_raw_dev = aes128_cbc_decrypt(devkit_key, pe_raw)
            pe_raw_ret = aes128_cbc_decrypt(retail_key, pe_raw)
            if comp_type == 2:
                import hashlib

                first_blk_sz = struct.unpack_from(">I", data, ff_off + 12)[0]
                want_sha = data[ff_off + 16 : ff_off + 36]
                if hashlib.sha1(pe_raw_dev[:first_blk_sz]).digest() == want_sha:
                    pe_raw = pe_raw_dev
                    file_fmt["aes_key"] = "DEVKIT"
                elif hashlib.sha1(pe_raw_ret[:first_blk_sz]).digest() == want_sha:
                    pe_raw = pe_raw_ret
                    file_fmt["aes_key"] = "RETAIL"
                else:
                    pe_raw = pe_raw_dev
                    file_fmt["aes_key"] = "UNKNOWN"
            else:
                if pe_raw_ret[:2] == b"MZ":
                    pe_raw = pe_raw_ret
                    file_fmt["aes_key"] = "RETAIL"
                else:
                    pe_raw = pe_raw_dev
                    file_fmt["aes_key"] = "DEVKIT"

        if comp_type == 0:
            pe_bytes = pe_raw
        elif comp_type == 1:
            blocks = []
            bcount = (ff_size - 8) // 8
            for b in range(bcount):
                dsz, zsz = struct.unpack_from(">II", data, ff_off + 8 + b * 8)
                blocks.append((dsz, zsz))
            file_fmt["basic_blocks"] = blocks
            pe_bytes = decompress_basic(pe_raw, blocks)
        elif comp_type == 2:
            win_size, first_blk_sz = struct.unpack_from(">II", data, ff_off + 8)
            file_fmt["lzx_window_size"] = win_size
            file_fmt["lzx_first_block_size"] = first_blk_sz
            try:
                pe_bytes = decompress_xex_normal_lzx(
                    pe_raw, first_blk_sz, win_size, sec_pe_size
                )
            except Exception as exc:
                file_fmt["lzx_error"] = str(exc)

    pe_info = parse_pe(pe_bytes, base_addr) if pe_bytes else {"error": "No PE bytes decoded"}

    # Parse Import Libraries
    import_libs = []
    if 0x000103FF in opt_headers:
        imp_off = opt_headers[0x000103FF]
        imp_total_size, str_tbl_size, lib_count = struct.unpack_from(">III", data, imp_off)
        str_tbl_bytes = data[imp_off + 12 : imp_off + 12 + str_tbl_size]
        str_list = []
        cur = 0
        while cur < len(str_tbl_bytes):
            nul = str_tbl_bytes.find(b"\x00", cur)
            if nul == -1:
                break
            s = str_tbl_bytes[cur:nul].decode("ascii", "replace")
            if s:
                str_list.append(s)
                cur = nul + 1
                while cur < len(str_tbl_bytes) and str_tbl_bytes[cur] == 0:
                    cur += 1
            else:
                cur += 1

        tbl_off = imp_off + 12 + str_tbl_size
        for li in range(lib_count):
            (
                tbl_size,
                _sha1,
                imp_id,
                ver,
                ver_min,
                pad,
                tbl_idx,
                addr_count,
            ) = struct.unpack_from(">I20sIIIBBH", data, tbl_off)
            lib_name = str_list[tbl_idx] if tbl_idx < len(str_list) else f"lib#{tbl_idx}"
            addrs = list(struct.unpack_from(f">{addr_count}I", data, tbl_off + 40))
            records = []
            idx = 0
            while idx < len(addrs):
                va = addrs[idx]
                val = read_pe_dword_be(pe_bytes, va, base_addr) if pe_bytes else None
                if val is not None:
                    rec_type = (val >> 24) & 0xFF
                    rec_lib = (val >> 16) & 0xFF
                    ordinal = val & 0xFFFF
                    rec = {
                        "iat_va": f"0x{va:08X}",
                        "raw_iat": f"0x{val:08X}",
                        "lib_idx": rec_lib,
                        "type": rec_type,
                        "ordinal": ordinal,
                    }
                    # XDK emits IAT addr followed by 16-byte thunk stub VA (zeroed or lis r11 in .text)
                    # for function imports; OpenXeChain emits only the IAT addr directly.
                    if idx + 1 < len(addrs):
                        next_va = addrs[idx + 1]
                        next_val = read_pe_dword_be(pe_bytes, next_va, base_addr)
                        in_exec = any(
                            (s["characteristics"] & 0x20000000)
                            and s["va"] <= next_va < s["va"] + max(s["virtual_size"], s["raw_size"])
                            for s in pe_info.get("sections", [])
                        )
                        if next_val is not None and (
                            (next_val & 0xFFFF0000) == 0x3D600000
                            or (next_val == 0 and in_exec)
                        ):
                            rec["stub_va"] = f"0x{next_va:08X}"
                            rec["kind"] = "FUNC_STUB"
                            idx += 2
                            records.append(rec)
                            continue
                    rec["kind"] = "FUNC" if rec_type == 1 else "DATA" if rec_type == 0 else f"TYPE_{rec_type}"
                    records.append(rec)
                    idx += 1
                else:
                    records.append({"va": f"0x{va:08X}"})
                    idx += 1

            import_libs.append(
                {
                    "name": lib_name,
                    "import_id": f"0x{imp_id:08X}",
                    "version": unpack_version(ver),
                    "version_min": unpack_version(ver_min),
                    "address_count": addr_count,
                    "records": records,
                }
            )
            tbl_off += tbl_size

    tls_info = None
    if 0x00020104 in opt_headers:
        off = opt_headers[0x00020104]
        slots, raw_addr, data_sz, raw_sz = struct.unpack_from(">IIII", data, off)
        tls_info = {
            "slot_count": slots,
            "raw_data_addr": f"0x{raw_addr:08X}",
            "data_size": data_sz,
            "raw_data_size": raw_sz,
        }

    orig_pe_name = None
    if 0x000183FF in opt_headers:
        off = opt_headers[0x000183FF]
        sz = struct.unpack_from(">I", data, off)[0]
        orig_pe_name = data[off + 4 : off + sz].split(b"\x00", 1)[0].decode("ascii", "replace")

    return {
        "file": str(path),
        "file_size": len(data),
        "magic": data[:4].decode("ascii"),
        "module_flags": f"0x{module_flags:08X}",
        "module_flags_decoded": decode_flags(module_flags, MODULE_FLAG_NAMES),
        "pe_data_offset": f"0x{pe_data_offset:X}",
        "security_offset": f"0x{security_offset:X}",
        "opt_header_count": opt_header_count,
        "opt_headers": [
            {
                "id": f"0x{hid:08X}",
                "name": OPT_HEADER_NAMES.get(hid, "UNKNOWN"),
                "value": f"0x{hval:08X}",
            }
            for hid, hval in raw_opt_entries
        ],
        "base_address": f"0x{base_addr:08X}",
        "entry_point": f"0x{entry_point:08X}",
        "original_pe_name": orig_pe_name,
        "security": {
            "image_size": sec_pe_size,
            "image_size_hex": f"0x{sec_pe_size:X}",
            "image_flags": f"0x{sec_image_flags:08X}",
            "page_size": page_size,
            "page_desc_count": sec_page_desc_count,
            "media_types": f"0x{sec_media_types:08X}",
            "game_region": f"0x{sec_game_region:08X}",
            "export_table_addr": f"0x{sec_export_table_addr:08X}",
        },
        "default_stack_size": opt_headers.get(0x00020200),
        "default_heap_size": opt_headers.get(0x00020401),
        "system_flags": f"0x{opt_headers[0x00030000]:08X}" if 0x00030000 in opt_headers else None,
        "tls_info": tls_info,
        "file_format": file_fmt,
        "pe": pe_info,
        "import_libraries": import_libs,
        "pe_bytes_decoded": len(pe_bytes) if pe_bytes else 0,
        "_pe_bytes": pe_bytes,
    }


def load_def_ordinals(def_paths: list[Path]) -> dict[str, dict[int, str]]:
    out = {}
    for p in def_paths:
        if not p.exists():
            continue
        lib = p.stem.lower()
        mapping = {}
        for line in p.read_text(encoding="utf-8", errors="ignore").splitlines():
            line = line.strip()
            if "@" in line and not line.startswith("LIBRARY") and not line.startswith("EXPORTS"):
                parts = line.split()
                for idx, tok in enumerate(parts):
                    if tok.startswith("@") and tok[1:].isdigit() and idx > 0:
                        mapping[int(tok[1:])] = parts[idx - 1]
        out[lib] = mapping
    return out


def format_report(info: dict, ord_names: dict[str, dict[int, str]]) -> str:
    lines = []
    lines.append(f"=== XEX2 AUDIT: {Path(info['file']).name} ({info['file_size']} bytes) ===")
    lines.append(f"Magic            : {info['magic']}")
    lines.append(f"ModuleFlags      : {info['module_flags']} ({', '.join(info['module_flags_decoded'])})")
    lines.append(f"BaseAddress      : {info['base_address']}")
    lines.append(f"EntryPoint       : {info['entry_point']}")
    if info.get("original_pe_name"):
        lines.append(f"OriginalPEName   : {info['original_pe_name']}")
    lines.append(
        f"ImageSize (Sec)  : {info['security']['image_size_hex']} "
        f"({info['security']['image_size']} bytes), PageSize={info['security']['page_size']}"
    )
    lines.append(
        f"ImageFlags       : {info['security']['image_flags']}, "
        f"MediaTypes={info['security']['media_types']}"
    )
    lines.append(
        f"FileFormat       : enc={info['file_format'].get('encryption')} "
        f"comp={info['file_format'].get('compression')}"
    )
    lines.append(f"OptHeaders ({info['opt_header_count']}):")
    for oh in info["opt_headers"]:
        lines.append(f"  - {oh['id']} ({oh['name']}): {oh['value']}")
    lines.append(f"PE Summary (decoded {info['pe_bytes_decoded']} bytes):")
    pe = info["pe"]
    if "error" in pe:
        lines.append(f"  ERROR: {pe['error']}")
    else:
        lines.append(
            f"  Machine={pe['machine']} Chars={pe['characteristics']} "
            f"SizeOfImage=0x{pe['size_of_image']:X} EntryRVA={pe['entry_rva']}"
        )
        for sec in pe["sections"]:
            lines.append(
                f"  Section {sec['name']:8s} VA={sec['va']:08X} VSize=0x{sec['virtual_size']:06X} "
                f"RawSz=0x{sec['raw_size']:06X} Chars=0x{sec['characteristics']:08X} "
                f"BssGap=0x{sec['unmapped_bss_gap']:X}"
            )
    lines.append(f"Import Libraries ({len(info['import_libraries'])}):")
    for lib in info["import_libraries"]:
        lname_key = lib["name"].split(".")[0].lower()
        sym_map = ord_names.get(lname_key, {})
        lines.append(
            f"  * {lib['name']} (ver={lib['version']}, min={lib['version_min']}, "
            f"id={lib['import_id']}, raw_addrs={lib['address_count']}, records={len(lib['records'])})"
        )
        for rec in lib["records"]:
            if "ordinal" in rec:
                o = rec["ordinal"]
                sname = sym_map.get(o, "?")
                lines.append(
                    f"      ord {o:4d} (0x{o:03X}) [{rec['kind']:10s}] {sname} @ {rec['iat_va']}"
                    + (f" (stub {rec['stub_va']})" if "stub_va" in rec else "")
                )
            else:
                lines.append(f"      va {rec['va']}")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("xex", nargs="+", type=Path)
    ap.add_argument("--dump-pe", type=Path, help="Dump decompressed PE (single input)")
    ap.add_argument("--json", type=Path, help="Write JSON output")
    ap.add_argument("--defs", nargs="*", type=Path, default=[], help=".def files for ordinal names")
    args = ap.parse_args()

    ord_names = load_def_ordinals(args.defs)
    results = []
    for p in args.xex:
        info = inspect_xex(p)
        pe_bytes = info.pop("_pe_bytes", None)
        if args.dump_pe and len(args.xex) == 1 and pe_bytes:
            args.dump_pe.write_bytes(pe_bytes)
            print(f"[+] Dumped decoded PE ({len(pe_bytes)} bytes) to {args.dump_pe}")
        print(format_report(info, ord_names))
        print()
        results.append(info)

    if args.json:
        args.json.write_text(json.dumps(results, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
