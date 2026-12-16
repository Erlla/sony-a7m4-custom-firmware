#!/usr/bin/env python3
"""In-place patcher for Sony ILCE-7M4 stock libObj.so adding the atomic pre-present OSD hook
and backpressure-safe direct Display Engine push used by Method 18 (LCD Display Color Calibration).

Zero file-size growth and zero new ELF segments:
  - Extends PT_LOAD[0] (R-X) filesz/memsz 0x242708 -> 0x242900 (inside existing RX page zero tail)
  - Extends PT_LOAD[1] (RW-) memsz 0x82220 -> 0x824a0 (8-byte callback slot @ 0x2d4f00 in BSS page)
  - 0x0f470c (GRM_fbrmRegisterDrawCompletionCb): B 0x242710 (REG_TRAMP)
      * x1 == 'DCALPRE1' (0x4443414C50524531): store callback x0 at [0x2d4f00] + dmb ish + return 0
      * x1 == 'DCALPUSH' (0x4443414C50555348): branch to PUSH_TRAMP (0x242790)
      * else: stock passthrough to 0x0f4710
  - 0x0f3d8c (MPGRM_GPE0 post-swap bl 0x0f415c): BL 0x242758 (PRE_TRAMP)
      * Calls 0x0f415c (OnBitmap), invokes [0x2d4f00](on_bmp, NULL) if non-null, returns on_bmp
  - PUSH_TRAMP (0x242790): non-blocking 0x0f2e18(display_proxy) idle guard + cb(off_bmp, on_bmp) +
      official Sony 0x0f3bac(inst, 1) (0x74D handshake) + 0x0f3d10(inst, 1, 0) (FbrmPresent).
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

REG_TRAMP = 0x242710
PRE_TRAMP = 0x242758
PUSH_TRAMP = 0x242790
SLOT_VA = 0x2D4F00
MAGIC_PRE1 = 0x4443414C50524531
MAGIC_PUSH = 0x4443414C50555348

SITE_REG_CB = 0x0F470C
SITE_PRE_PRESENT = 0x0F3D8C
ORIG_REG_CB = bytes.fromhex("fd7bbea9")
ORIG_PRE_PRESENT = bytes.fromhex("f4000094")


def _arm64_b(pc: int, target: int, link: bool = False) -> int:
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 27) <= delta < (1 << 27), (hex(pc), hex(target))
    return (0x94000000 if link else 0x14000000) | ((delta // 4) & 0x03FFFFFF)


def _arm64_adrp(pc: int, target_page: int, rd: int) -> int:
    delta = (target_page & ~0xFFF) - (pc & ~0xFFF)
    assert (delta & 0xFFF) == 0 and -(1 << 32) <= delta < (1 << 32)
    imm = (delta >> 12) & 0x1FFFFF
    return 0x90000000 | ((imm & 0x3) << 29) | (((imm >> 2) & 0x7FFFF) << 5) | (rd & 0x1F)


def _arm64_cbz(pc: int, target: int, rt: int, is_64: bool = True, nz: bool = False) -> int:
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 20) <= delta < (1 << 20), (hex(pc), hex(target))
    op = (0x80000000 if is_64 else 0x00000000) | (0x35000000 if nz else 0x34000000)
    return op | (((delta // 4) & 0x7FFFF) << 5) | (rt & 0x1F)


def _arm64_bcond(pc: int, target: int, cond: int) -> int:
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 20) <= delta < (1 << 20), (hex(pc), hex(target))
    return 0x54000000 | (((delta // 4) & 0x7FFFF) << 5) | (cond & 0xF)


def _arm64_ldr_lit64(pc: int, target: int, rt: int) -> int:
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 20) <= delta < (1 << 20), (hex(pc), hex(target))
    return 0x58000000 | (((delta // 4) & 0x7FFFF) << 5) | (rt & 0x1F)


def _build_trampolines() -> tuple[bytes, bytes, bytes]:
    lit_pre1 = REG_TRAMP + 0x38
    lit_push = REG_TRAMP + 0x40
    reg_words = [
        _arm64_ldr_lit64(0x242710, lit_pre1, 2),
        0xEB02003F,
        _arm64_bcond(0x242718, 0x242730, 1),
        _arm64_adrp(0x24271C, SLOT_VA, 2),
        0xF9000040 | (((SLOT_VA & 0xFFF) // 8) << 10),
        0xD5033BBF,
        0x52800000,
        0xD65F03C0,
        _arm64_ldr_lit64(0x242730, lit_push, 2),
        0xEB02003F,
        _arm64_bcond(0x242738, PUSH_TRAMP, 0),
        0xA9BE7BFD,
        _arm64_b(0x242740, 0x0F4710, link=False),
        0xD503201F,
    ]
    reg_blob = struct.pack(f"<{len(reg_words)}IQQ", *reg_words, MAGIC_PRE1, MAGIC_PUSH)
    assert len(reg_blob) == 72 and REG_TRAMP + len(reg_blob) == PRE_TRAMP

    pre_words = [
        0xA9BE7BFD,
        0xF9000BF3,
        _arm64_b(0x242760, 0x0F415C, link=True),
        0xAA0003F3,
        _arm64_adrp(0x242768, SLOT_VA, 2),
        0xF9400042 | (((SLOT_VA & 0xFFF) // 8) << 10),
        _arm64_cbz(0x242770, 0x24277C, 2, is_64=True),
        0xAA1F03E1,
        0xD63F0040,
        0xAA1303E0,
        0xF9400BF3,
        0xA8C27BFD,
        0xD65F03C0,
    ]
    pre_blob = struct.pack(f"<{len(pre_words)}I", *pre_words)
    assert len(pre_blob) == 52 and PRE_TRAMP + len(pre_blob) <= PUSH_TRAMP

    l_fail_unlock = PUSH_TRAMP + 47 * 4
    l_fail = PUSH_TRAMP + 49 * 4
    l_ret = PUSH_TRAMP + 50 * 4
    push_words = [
        0xA9BD7BFD,
        0x910003FD,
        0xA90153F3,
        0xA9025BF5,
        _arm64_b(PUSH_TRAMP + 4 * 4, 0x0F37B0, link=True),
        0xAA0003F3,
        _arm64_cbz(PUSH_TRAMP + 6 * 4, l_fail, 19, is_64=True),
        _arm64_b(PUSH_TRAMP + 7 * 4, 0x0F3AA4, link=True),
        0x39418260,
        _arm64_cbz(PUSH_TRAMP + 9 * 4, l_fail_unlock, 0, is_64=False, nz=True),
        0xF9400674,
        _arm64_cbz(PUSH_TRAMP + 11 * 4, l_fail_unlock, 20, is_64=True),
        0xF9401260,
        _arm64_cbz(PUSH_TRAMP + 13 * 4, l_fail_unlock, 0, is_64=True),
        _arm64_b(PUSH_TRAMP + 14 * 4, 0x0F2E18, link=True),
        _arm64_cbz(PUSH_TRAMP + 15 * 4, l_fail_unlock, 0, is_64=False),
        0x3941E280,
        _arm64_cbz(PUSH_TRAMP + 17 * 4, l_fail_unlock, 0, is_64=False, nz=True),
        0xF9403A80,
        _arm64_cbz(PUSH_TRAMP + 19 * 4, l_fail_unlock, 0, is_64=True),
        0xF9403680,
        _arm64_cbz(PUSH_TRAMP + 21 * 4, l_fail_unlock, 0, is_64=True),
        _arm64_adrp(PUSH_TRAMP + 22 * 4, SLOT_VA, 22),
        0xF94002D6 | (((SLOT_VA & 0xFFF) // 8) << 10),
        _arm64_cbz(PUSH_TRAMP + 24 * 4, l_fail_unlock, 22, is_64=True),
        0xAA1403E0,
        _arm64_b(PUSH_TRAMP + 26 * 4, 0x0F4150, link=True),
        0xAA0003F5,
        _arm64_cbz(PUSH_TRAMP + 28 * 4, l_fail_unlock, 21, is_64=True),
        0xAA1403E0,
        _arm64_b(PUSH_TRAMP + 30 * 4, 0x0F415C, link=True),
        _arm64_cbz(PUSH_TRAMP + 31 * 4, l_fail_unlock, 0, is_64=True),
        0xEB0002BF,
        _arm64_bcond(PUSH_TRAMP + 33 * 4, l_fail_unlock, 0),
        0xAA0003E1,
        0xAA1503E0,
        0xD63F02C0,
        _arm64_cbz(PUSH_TRAMP + 37 * 4, l_fail_unlock, 0, is_64=False, nz=True),
        0xAA1303E0,
        0x52800021,
        _arm64_b(PUSH_TRAMP + 40 * 4, 0x0F3BAC, link=True),
        0xAA1303E0,
        0x52800021,
        0x52800002,
        _arm64_b(PUSH_TRAMP + 44 * 4, 0x0F3D10, link=True),
        0x52800000,
        _arm64_b(PUSH_TRAMP + 46 * 4, l_ret, link=False),
        0xAA1303E0,
        _arm64_b(PUSH_TRAMP + 48 * 4, 0x0F3AB0, link=True),
        0x12800000,
        0xA94153F3,
        0xA9425BF5,
        0xA8C37BFD,
        0xD65F03C0,
    ]
    assert len(push_words) == 54 and PUSH_TRAMP + len(push_words) * 4 <= 0x242900
    push_blob = struct.pack(f"<{len(push_words)}I", *push_words)
    return reg_blob, pre_blob, push_blob


def _read_loads(raw: bytes) -> list[tuple[int, int, int, int, int, int]]:
    if len(raw) < 0x242A68 or raw[:6] != b"\x7fELF\x02\x01":
        raise ValueError("Input is not a valid ILCE-7M4 64-bit LE libObj.so")
    e_phoff = struct.unpack_from("<Q", raw, 0x20)[0]
    e_phentsize = struct.unpack_from("<H", raw, 0x36)[0]
    e_phnum = struct.unpack_from("<H", raw, 0x38)[0]
    loads = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz, _p_align = struct.unpack_from(
            "<IIQQQQQQ", raw, off
        )
        if p_type == 1:
            loads.append((off, p_flags, p_offset, p_vaddr, p_filesz, p_memsz))
    if len(loads) != 2:
        raise ValueError(f"Expected 2 PT_LOAD segments, got {len(loads)}")
    return loads


def inspect_libobj(raw: bytes) -> dict:
    loads = _read_loads(raw)
    reg_blob, pre_blob, push_blob = _build_trampolines()
    new_reg = struct.pack("<I", _arm64_b(SITE_REG_CB, REG_TRAMP, link=False))
    new_pre = struct.pack("<I", _arm64_b(SITE_PRE_PRESENT, PRE_TRAMP, link=True))

    is_stock = (
        loads[0][1:] == (5, 0x0, 0x0, 0x242708, 0x242708)
        and loads[1][1:] == (6, 0x242A68, 0x252A68, 0x7D2B8, 0x82220)
        and raw[SITE_REG_CB:SITE_REG_CB + 4] == ORIG_REG_CB
        and raw[SITE_PRE_PRESENT:SITE_PRE_PRESENT + 4] == ORIG_PRE_PRESENT
        and not any(raw[0x242708:0x242A68])
    )
    is_patched = (
        loads[0][1:] == (5, 0x0, 0x0, 0x242900, 0x242900)
        and loads[1][1:] == (6, 0x242A68, 0x252A68, 0x7D2B8, 0x824A0)
        and raw[SITE_REG_CB:SITE_REG_CB + 4] == new_reg
        and raw[SITE_PRE_PRESENT:SITE_PRE_PRESENT + 4] == new_pre
        and raw[REG_TRAMP:REG_TRAMP + len(reg_blob)] == reg_blob
        and raw[PRE_TRAMP:PRE_TRAMP + len(pre_blob)] == pre_blob
        and raw[PUSH_TRAMP:PUSH_TRAMP + len(push_blob)] == push_blob
    )
    status = "patched" if is_patched else ("stock" if is_stock else "unknown")
    return {
        "status": status,
        "bytes": len(raw),
        "sha256": hashlib.sha256(raw).hexdigest(),
        "pt_load0_memsz": hex(loads[0][5]),
        "pt_load1_memsz": hex(loads[1][5]),
        "reg_tramp_va": hex(REG_TRAMP),
        "pre_tramp_va": hex(PRE_TRAMP),
        "push_tramp_va": hex(PUSH_TRAMP),
        "slot_va": hex(SLOT_VA),
    }


def patch_libobj_bytes(raw: bytes) -> tuple[bytes, dict]:
    info = inspect_libobj(raw)
    if info["status"] != "stock":
        raise ValueError(f"Expected stock libObj.so, got status={info['status']}")
    loads = _read_loads(raw)
    reg_blob, pre_blob, push_blob = _build_trampolines()

    out = bytearray(raw)
    struct.pack_into("<QQ", out, loads[0][0] + 32, 0x242900, 0x242900)
    struct.pack_into("<Q", out, loads[1][0] + 40, 0x824A0)
    out[REG_TRAMP:REG_TRAMP + len(reg_blob)] = reg_blob
    out[PRE_TRAMP:PRE_TRAMP + len(pre_blob)] = pre_blob
    out[PUSH_TRAMP:PUSH_TRAMP + len(push_blob)] = push_blob
    struct.pack_into("<I", out, SITE_REG_CB, _arm64_b(SITE_REG_CB, REG_TRAMP, link=False))
    struct.pack_into("<I", out, SITE_PRE_PRESENT, _arm64_b(SITE_PRE_PRESENT, PRE_TRAMP, link=True))

    result = bytes(out)
    assert len(result) == len(raw)
    after = inspect_libobj(result)
    assert after["status"] == "patched"
    return result, {
        "input_sha256": info["sha256"],
        "output_sha256": after["sha256"],
        "bytes": len(result),
        "reg_tramp_bytes": len(reg_blob),
        "pre_tramp_bytes": len(pre_blob),
        "push_tramp_bytes": len(push_blob),
        "sites": [hex(SITE_REG_CB), hex(SITE_PRE_PRESENT)],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="In-place patcher adding the atomic pre-present OSD hook to stock ILCE-7M4 libObj.so."
    )
    parser.add_argument("--input", required=True, type=Path, help="Input libObj.so")
    parser.add_argument("--output", type=Path, help="Output patched libObj.so")
    parser.add_argument("--verify-only", action="store_true", help="Return 0 iff input is already patched")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)

    raw = args.input.read_bytes()
    if args.verify_only:
        info = inspect_libobj(raw)
        print(json.dumps(info, indent=2))
        return 0 if info["status"] == "patched" else 1
    if not args.output:
        parser.error("--output is required unless --verify-only is set")

    patched, summary = patch_libobj_bytes(raw)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(patched)
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
