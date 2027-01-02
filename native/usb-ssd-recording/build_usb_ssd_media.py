#!/usr/bin/env python3
"""Standalone CLI builder for Stage 1B libInfraMediaCommon.so & libInfraMediaDetect.so.

Appends 64 KiB-aligned RX + RW PT_LOAD segments (relocating the ELF PHDR table
into the start of the new RX PT_LOAD so original .gnu.hash/.dynamic/.rela tables
stay at identical file offsets and VAs), compiles freestanding PIC C11 payloads
via Zig 0.14+, verifies zero dynamic relocations, pure ARMv8.0 Cortex-A53
integer instructions (no ARMv8.1 LSE, no FP/SIMD), exact 24 B .text.upin_abi
dispatch table at VA 0x80200 (zero memcpy_plt, zero bounce ring), and installs
4-byte PC-relative branch hooks.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent

STOCK_COMMON_SHA256 = "ec454c50b13aa78621fd8f0a6a9a8899b5194e446ed1b5fcefb34996b3f73a39"
STOCK_DETECT_SHA256 = "dff074da419c39c9766cd586d714348d6cc9c27eb41d62538e37262670eca456"

FORBIDDEN_LSE_PREFIXES = (
    "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
    "stadd", "stclr", "steor", "stset", "swp", "cas",
)
FORBIDDEN_RCPC_PREFIXES = ("ldapr", "ldapur", "stlur")

COMPILE_FLAGS = [
    "-target", "aarch64-freestanding-none",
    "-mcpu=cortex_a53-neon-fp_armv8",
    "-mgeneral-regs-only",
    "-Xclang", "-target-feature", "-Xclang", "-neon",
    "-Xclang", "-target-feature", "-Xclang", "-fp-armv8",
    "-mno-outline-atomics",
    "-mstrict-align",
    "-mbranch-protection=none",
    "-fpie",
    "-Os",
    "-g",
    "-std=c11",
    "-Wall", "-Wextra", "-Werror",
    "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
    "-fno-strict-aliasing", "-fno-sanitize=all",
    "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
    "-fvisibility=hidden",
]

LINK_FLAGS = [
    "-target", "aarch64-freestanding-none",
    "-nostdlib", "-static",
    "-Wl,-no-pie", "-Wl,--build-id=none",
]

FORBIDDEN_OBJ_RELOCS = {257, 258, 259, 311, 312, 1027}  # ABS64/32/16, GOT_PAGE/LO12, RELATIVE


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def resolve_zig(zig_arg: str) -> str:
    p = Path(zig_arg)
    if p.is_file():
        return str(p)
    found = shutil.which(zig_arg)
    if found:
        return found
    raise FileNotFoundError(f"zig executable not found: {zig_arg}")


def encode_b(pc: int, target: int) -> bytes:
    delta = target - pc
    assert (delta & 3) == 0, f"unaligned branch {pc:#x} -> {target:#x}"
    imm26 = delta >> 2
    assert -(1 << 25) <= imm26 < (1 << 25), f"branch out of range {pc:#x} -> {target:#x}"
    return struct.pack("<I", 0x14000000 | (imm26 & 0x03FFFFFF))


def parse_plt_map(buf: bytes, ef) -> dict[str, int]:
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
    plt_sec = ef.get_section_by_name(".plt")
    rela = ef.get_section_by_name(".rela.plt")
    ds = ef.get_section(rela["sh_link"])
    got_to_sym = {r["r_offset"]: ds.get_symbol(r["r_info_sym"]).name for r in rela.iter_relocations()}
    sym_to_plt: dict[str, int] = {}
    pva = plt_sec["sh_addr"]
    for off in range(0x20, plt_sec["sh_size"], 0x10):
        va = pva + off
        insns = list(md.disasm(buf[va:va + 12], va))
        if len(insns) >= 2 and insns[0].mnemonic == "adrp" and insns[1].mnemonic == "ldr":
            m0 = re.search(r"#(0x[0-9a-fA-F]+|\d+)", insns[0].op_str)
            m1 = re.search(r"#(0x[0-9a-fA-F]+|\d+)", insns[1].op_str)
            got = (int(m0.group(1), 0) if m0 else 0) + (int(m1.group(1), 0) if m1 else 0)
            if got in got_to_sym:
                sym_to_plt[got_to_sym[got]] = va
    return sym_to_plt


def parse_dynsym_map(ef) -> dict[str, int]:
    ds = ef.get_section_by_name(".dynsym")
    return {s.name: s["st_value"] for s in ds.iter_symbols() if s.name and s["st_value"]}


def compile_payload(
    zig_exe: str,
    work_dir: Path,
    name: str,
    src_c: Path,
    rx_code_va: int,
    rx_code_max: int,
    rw_va: int,
    rw_max: int,
    bindings: dict[str, int],
    entry_sym: str,
) -> tuple[bytes, int, dict[str, int]]:
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
    from elftools.elf.elffile import ELFFile

    work_dir.mkdir(parents=True, exist_ok=True)
    ld_path = work_dir / f"{name}.ld"
    elf_path = work_dir / f"{name}.elf"

    ld_lines = [
        f"ENTRY({entry_sym})",
        "SECTIONS {",
        f"  . = {rx_code_va:#x};",
        f"  .text {rx_code_va:#x} : {{ KEEP(*(.text.upin_abi)) KEEP(*(.text*)) KEEP(*(.rodata*)) }}",
        f'  ASSERT(. <= {rx_code_va + rx_code_max:#x}, "{name} RX overflow")',
        f"  . = {rw_va:#x};",
        f"  .bss {rw_va:#x} (NOLOAD) : {{ *(.bss*) *(COMMON) }}",
        f'  ASSERT(. <= {rw_va + rw_max:#x}, "{name} RW overflow")',
        "  /DISCARD/ : { *(.eh_frame*) *(.comment*) *(.note*) }",
        "}",
    ]
    for sym, addr in sorted(bindings.items()):
        ld_lines.append(f"{sym} = {addr:#x};")
    ld_path.write_text("\n".join(ld_lines) + "\n", encoding="utf-8")

    obj_path = work_dir / f"{name}.o"
    c_cmd = [zig_exe, "cc", *COMPILE_FLAGS, f"-I{HERE}", "-c", str(src_c), "-o", str(obj_path)]
    cres = subprocess.run(c_cmd, capture_output=True, text=True)
    if cres.returncode != 0:
        sys.stderr.write(cres.stdout + cres.stderr)
        raise RuntimeError(f"Zig compile failed for {name}")

    oef = ELFFile(io.BytesIO(obj_path.read_bytes()))
    for osec in oef.iter_sections():
        if osec["sh_type"] == "SHT_RELA" and not osec.name.startswith((".rela.debug", ".rela.eh_frame")):
            if not osec.name.startswith(".rela.text"):
                raise RuntimeError(f"{name}: forbidden non-text relocation section {osec.name}")
            for rel in osec.iter_relocations():
                if rel["r_info_type"] in FORBIDDEN_OBJ_RELOCS:
                    raise RuntimeError(
                        f"{name}: forbidden absolute relocation type {rel['r_info_type']} "
                        f"in {osec.name} @ {rel['r_offset']:#x}"
                    )

    cmd = [
        zig_exe, "cc", *LINK_FLAGS,
        f"-Wl,-e,{entry_sym}",
        "-Wl,--no-gc-sections",
        "-Wl,--image-base=0",
        f"-Wl,-T,{ld_path}",
        str(obj_path),
        "-o", str(elf_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        sys.stderr.write(res.stdout + res.stderr)
        raise RuntimeError(f"Zig link failed for {name}")

    ef = ELFFile(io.BytesIO(elf_path.read_bytes()))
    for sec in ef.iter_sections():
        if sec["sh_size"] == 0:
            continue
        if sec.name.startswith((".rela", ".rel", ".got", ".data", ".init_array", ".fini_array")):
            raise RuntimeError(f"{name}: forbidden non-empty section {sec.name} ({sec['sh_size']} B)")

    symtab = ef.get_section_by_name(".symtab")
    undef = [s.name for s in symtab.iter_symbols() if s.name and s["st_shndx"] == "SHN_UNDEF"]
    if undef:
        raise RuntimeError(f"{name}: undefined symbols: {undef}")

    text_sec = ef.get_section_by_name(".text")
    bss_sec = ef.get_section_by_name(".bss")
    assert text_sec is not None and text_sec["sh_addr"] == rx_code_va
    code = text_sec.data()
    bss_size = bss_sec["sh_size"] if bss_sec is not None else 0

    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
    syms = {s.name: s["st_value"] for s in symtab.iter_symbols() if s.name and s["st_value"]}
    code_end = max(
        (s["st_value"] + s["st_size"] for s in symtab.iter_symbols()
         if s["st_info"]["type"] == "STT_FUNC" and rx_code_va <= s["st_value"] < rx_code_va + len(code)),
        default=rx_code_va + len(code),
    )
    for ins in md.disasm(code[:code_end - rx_code_va], rx_code_va):
        if ins.mnemonic.startswith(FORBIDDEN_LSE_PREFIXES):
            raise RuntimeError(f"{name}: forbidden ARMv8.1 LSE insn @ {ins.address:#x}: {ins.mnemonic} {ins.op_str}")
        if ins.mnemonic.startswith(FORBIDDEN_RCPC_PREFIXES):
            raise RuntimeError(f"{name}: forbidden ARMv8.3 RCPC insn @ {ins.address:#x}: {ins.mnemonic} {ins.op_str}")
        if re.search(r"\b[vqds]\d+\b", ins.op_str):
            raise RuntimeError(f"{name}: forbidden FP/SIMD insn @ {ins.address:#x}: {ins.mnemonic} {ins.op_str}")

    return code, bss_size, syms


def patch_shared_library(
    stock_raw: bytes,
    rx_off: int,
    rx_va: int,
    rx_code_off_in_seg: int,
    rw_off: int,
    rw_va: int,
    rw_memsz: int,
    code: bytes,
    hooks: list[tuple[int, bytes, int, str]],
) -> bytes:
    """Append RX+RW PT_LOAD segments, relocate PHDR table into RX[0..], and apply branch hooks."""
    from elftools.elf.elffile import ELFFile

    ef = ELFFile(io.BytesIO(stock_raw))
    old_phoff = ef.header["e_phoff"]
    old_phnum = ef.header["e_phnum"]
    phentsize = ef.header["e_phentsize"]
    assert phentsize == 56

    new_phnum = old_phnum + 2
    assert new_phnum * phentsize <= rx_code_off_in_seg
    assert rx_off >= len(stock_raw)
    assert (rx_off & 0xFFFF) == 0 and (rx_va & 0xFFFF) == 0
    assert (rw_off & 0xFFFF) == 0 and (rw_va & 0xFFFF) == 0
    rx_filesz = rx_code_off_in_seg + len(code)
    assert rx_off + rx_filesz <= rw_off and rx_va + rx_filesz <= rw_va

    for seg in ef.iter_segments():
        if seg.header["p_type"] == "PT_LOAD":
            va_end = seg.header["p_vaddr"] + seg.header["p_memsz"]
            assert va_end <= rx_va, f"existing PT_LOAD overlaps rx_va: {va_end:#x} > {rx_va:#x}"

    out = bytearray(stock_raw)
    out.extend(bytes(rx_off + rx_filesz - len(stock_raw)))

    # Relocate existing PHDRs + append 2 new PT_LOAD entries at rx_off (VA rx_va).
    # RW PT_LOAD is purely BSS (0 B .data enforced by compile_payload), so emit
    # p_filesz=0 at p_offset=rx_off (matching live libmpr.so PH[7], saving ~118 KiB flash
    # while keeping p_vaddr==rw_va, e_phoff, and upin_abi_base identical).
    ph_struct = struct.Struct("<IIQQQQQQ")
    old_phdrs = stock_raw[old_phoff:old_phoff + old_phnum * phentsize]
    new_rx_ph = ph_struct.pack(1, 5, rx_off, rx_va, rx_va, rx_filesz, rx_filesz, 0x10000)
    new_rw_ph = ph_struct.pack(1, 6, rx_off, rw_va, rw_va, 0, max(0x1000, rw_memsz), 0x10000)
    out[rx_off:rx_off + new_phnum * phentsize] = old_phdrs + new_rx_ph + new_rw_ph

    code_file_off = rx_off + rx_code_off_in_seg
    out[code_file_off:code_file_off + len(code)] = code

    struct.pack_into("<Q", out, 32, rx_off)
    struct.pack_into("<H", out, 56, new_phnum)

    for va, expected_first4, target_va, desc in hooks:
        actual = bytes(out[va:va + 4])
        if actual != expected_first4:
            raise ValueError(
                f"Hook site mismatch for {desc} @ {va:#x}: "
                f"expected {expected_first4.hex()}, got {actual.hex()}"
            )
        out[va:va + 4] = encode_b(va, target_va)

    return bytes(out)


def build_common(stock_path: Path, out_path: Path, zig_exe: str, work_dir: Path, *, allow_any_sha: bool = False) -> dict:
    from elftools.elf.elffile import ELFFile

    stock_raw = stock_path.read_bytes()
    if not allow_any_sha and sha256_bytes(stock_raw) != STOCK_COMMON_SHA256:
        raise ValueError(f"libInfraMediaCommon.so SHA-256 mismatch: {sha256_bytes(stock_raw)}")
    ef = ELFFile(io.BytesIO(stock_raw))
    dynsym = parse_dynsym_map(ef)
    plt = parse_plt_map(stock_raw, ef)

    rx_off, rx_va = 0x70000, 0x80000
    rx_code_off = 0x200
    rx_code_va = rx_va + rx_code_off
    rw_off, rw_va = 0x80000, 0x90000

    anchors = {
        "mcmn_drv_rm_mount": 0x3BE50,
        "mcmn_drv_rm_open": 0x3BA78,
        "mcmn_drv_rm_reject": 0x3BD10,
        "mcmn_drv_rm_getrmindex": 0x38F9C,
        "mcmn_drv_default_setup_async": 0x24FF8,
        "mcmn_drv_default_cleanup_async": 0x25254,
        "mcmn_drv_default_getsizero": 0x25750,
        "mcmn_drv_default_updateinfo_supportasync": 0x24FD8,
        "mcmn_drv_default_release": 0x2377C,
        "mcmn_drv_default_updatestatus": 0x237C8,
        "mcmn_drv_default_readv": 0x22854,
        "mcmn_drv_default_updatepginfo_write": 0x239C0,
        "mcmn_drv_default_writev": 0x23D1C,
        "mcmn_drv_default_discard": 0x24ECC,
        "mcmn_drv_default_areadv": 0x22D38,
        "mcmn_drv_default_awritev": 0x240A4,
        "mcmn_drv_default_aflush": 0x23290,
    }
    for sym, exp_va in anchors.items():
        if dynsym.get(sym) != exp_va:
            raise ValueError(f"{sym}: expected {exp_va:#x}, got {dynsym.get(sym)}")

    bindings = {
        "mcmn_drv_rm_getrmindex": anchors["mcmn_drv_rm_getrmindex"],
        "mcmn_drv_default_setup_async": anchors["mcmn_drv_default_setup_async"],
        "mcmn_drv_default_cleanup_async": anchors["mcmn_drv_default_cleanup_async"],
        "mcmn_drv_default_getsizero": anchors["mcmn_drv_default_getsizero"],
        "mcmn_drv_default_updateinfo_supportasync": anchors["mcmn_drv_default_updateinfo_supportasync"],
        "mcmn_drv_default_release": anchors["mcmn_drv_default_release"],
        "mcmn_drv_default_updatestatus": anchors["mcmn_drv_default_updatestatus"],
        "mcmn_drv_default_readv": anchors["mcmn_drv_default_readv"],
        "mcmn_drv_default_updatepginfo_write": anchors["mcmn_drv_default_updatepginfo_write"],
        "mcmn_drv_default_writev": anchors["mcmn_drv_default_writev"],
        "mcmn_drv_default_discard": anchors["mcmn_drv_default_discard"],
        "mcmn_drv_default_areadv": anchors["mcmn_drv_default_areadv"],
        "mcmn_drv_default_awritev": anchors["mcmn_drv_default_awritev"],
        "mcmn_drv_default_aflush": anchors["mcmn_drv_default_aflush"],
        "open64_plt": plt["open64"],
        "close_plt": plt["close"],
        "fsync_plt": plt["fsync"],
        "pthread_mutex_lock_plt": plt["pthread_mutex_lock"],
        "pthread_mutex_unlock_plt": plt["pthread_mutex_unlock"],
        "stock_rm_mount_cont": anchors["mcmn_drv_rm_mount"] + 4,
        "stock_rm_open_cont": anchors["mcmn_drv_rm_open"] + 4,
        "stock_rm_reject_cont": anchors["mcmn_drv_rm_reject"] + 4,
        "stock_updatepginfo_write_cont": anchors["mcmn_drv_default_updatepginfo_write"] + 4,
    }

    code, bss_sz, syms = compile_payload(
        zig_exe, work_dir, "media_common_hook",
        HERE / "media_common_hook.c",
        rx_code_va, 0xF000, rw_va, 0x4000,
        bindings, "usb_cmn_rm_mount_hook",
    )

    if "memcpy_plt" in syms:
        raise RuntimeError("memcpy_plt must not be linked into media_common_hook")
    if syms.get("upin_abi_base") != rx_code_va:
        raise RuntimeError(f"upin_abi_base must sit at {rx_code_va:#x}, got {syms.get('upin_abi_base')}")
    expected_upin_abi = (
        encode_b(rx_code_va + 0x00, syms["usb_cmn_dng_pin_ctl"])
        + encode_b(rx_code_va + 0x04, syms["usb_cmn_dng_wait_buf"])
        + encode_b(rx_code_va + 0x08, syms["usb_cmn_dng_poll_buf"])
        + struct.pack("<III", 0x528A0AA0, 0x72A9C920, 0xD65F03C0)
    )
    if code[:24] != expected_upin_abi:
        raise RuntimeError(f".text.upin_abi mismatch @ {rx_code_va:#x}")

    hooks = [
        (0x3BE50, bytes.fromhex("fd7bbaa9"), syms["usb_cmn_rm_mount_hook"], "mcmn_drv_rm_mount"),
        (0x3BA78, bytes.fromhex("014040f9"), syms["usb_cmn_rm_open_hook"], "mcmn_drv_rm_open"),
        (0x3BD10, bytes.fromhex("fd7bbba9"), syms["usb_cmn_rm_reject_hook"], "mcmn_drv_rm_reject"),
        (0x239C0, bytes.fromhex("fd7bbaa9"), syms["usb_cmn_updatepginfo_write_hook"], "mcmn_drv_default_updatepginfo_write"),
    ]
    patched = patch_shared_library(
        stock_raw, rx_off, rx_va, rx_code_off, rw_off, rw_va, max(0x4000, bss_sz), code, hooks
    )
    assert struct.unpack_from("<Q", patched, 32)[0] == rx_off == 0x70000
    assert struct.unpack_from("<H", patched, 56)[0] == 8
    assert patched[rx_off + rx_code_off:rx_off + rx_code_off + 24] == expected_upin_abi

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(patched)
    return {
        "output": str(out_path),
        "stock_sha256": sha256_bytes(stock_raw),
        "patched_sha256": sha256_bytes(patched),
        "patched_bytes": len(patched),
        "e_phoff": hex(rx_off),
        "e_phnum": 8,
        "rx_va": hex(rx_va),
        "rx_code_va": hex(rx_code_va),
        "rx_code_bytes": len(code),
        "rw_va": hex(rw_va),
        "rw_bss_bytes": bss_sz,
        "upin_abi": {
            "base_va": hex(rx_code_va),
            "pin_ctl_va": hex(rx_code_va + 0x00),
            "wait_buf_va": hex(rx_code_va + 0x04),
            "poll_buf_va": hex(rx_code_va + 0x08),
            "magic_fn_va": hex(rx_code_va + 0x0C),
            "magic_value": "0x4e495055",
        },
        "symbols": {k: hex(v) for k, v in sorted(syms.items()) if k.startswith(("usb_cmn_", "orig_", "upin_abi_"))},
    }


def build_detect(stock_path: Path, out_path: Path, zig_exe: str, work_dir: Path, *, allow_any_sha: bool = False) -> dict:
    from elftools.elf.elffile import ELFFile

    stock_raw = stock_path.read_bytes()
    if not allow_any_sha and sha256_bytes(stock_raw) != STOCK_DETECT_SHA256:
        raise ValueError(f"libInfraMediaDetect.so SHA-256 mismatch: {sha256_bytes(stock_raw)}")
    ef = ELFFile(io.BytesIO(stock_raw))
    dynsym = parse_dynsym_map(ef)

    rx_off, rx_va = 0x20000, 0x30000
    rx_code_off = 0x200
    rx_code_va = rx_va + rx_code_off
    rw_off, rw_va = 0x30000, 0x40000

    anchors = {
        "_ZN24InfraMediaDetectThreadRM10ThreadInitEv": 0x00E9A4,
        "_ZN24InfraMediaDetectThreadRM20ParseInternalMessageEjPN3MWF6ObjMsgE": 0x010A00,
        "_ZN24InfraMediaDetectThreadRM6UpdateEv": 0x00FBF8,
        "_ZN26InfraMediaDetectThreadBase12CyclicHanderEv": 0x00C4A0,
    }
    for sym, exp_va in anchors.items():
        if dynsym.get(sym) != exp_va:
            raise ValueError(f"{sym}: expected {exp_va:#x}, got {dynsym.get(sym)}")

    bindings = {
        "stock_thread_init_cont": 0x00E9A4 + 4,
        "stock_parse_msg_cont": 0x010A00 + 4,
        "stock_update_cont": 0x00FBF8 + 4,
    }

    code, bss_sz, syms = compile_payload(
        zig_exe, work_dir, "media_detect_hook",
        HERE / "media_detect_hook.c",
        rx_code_va, 0xF000, rw_va, 0x4000,
        bindings, "usb_det_thread_init_hook",
    )

    hooks = [
        (0x00E9A4, bytes.fromhex("fd7bb7a9"), syms["usb_det_thread_init_hook"], "ThreadInit"),
        (0x010A00, bytes.fromhex("fd7bbda9"), syms["usb_det_parse_msg_hook"], "ParseInternalMessage"),
        (0x00FBF8, bytes.fromhex("fd7bbca9"), syms["usb_det_update_hook"], "Update"),
        (0x00C4A0, bytes.fromhex("c0035fd6"), syms["usb_det_cyclic_hook"], "CyclicHander"),
    ]
    patched = patch_shared_library(
        stock_raw, rx_off, rx_va, rx_code_off, rw_off, rw_va, max(0x4000, bss_sz), code, hooks
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(patched)
    return {
        "output": str(out_path),
        "stock_sha256": sha256_bytes(stock_raw),
        "patched_sha256": sha256_bytes(patched),
        "patched_bytes": len(patched),
        "rx_va": hex(rx_va),
        "rx_code_va": hex(rx_code_va),
        "rx_code_bytes": len(code),
        "rw_va": hex(rw_va),
        "rw_bss_bytes": bss_sz,
        "symbols": {k: hex(v) for k, v in sorted(syms.items()) if k.startswith(("usb_det_", "orig_"))},
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build patched libInfraMediaCommon.so & libInfraMediaDetect.so (Method 19 Stage 1B)")
    ap.add_argument("--input-common", type=Path, required=True, help="Baseline Sony 6.02 libInfraMediaCommon.so")
    ap.add_argument("--input-detect", type=Path, required=True, help="Baseline Sony 6.02 libInfraMediaDetect.so")
    ap.add_argument("--out-dir", type=Path, default=Path("output/usb-ssd-recording/lib"))
    ap.add_argument("--zig", default="zig", help="Path to zig 0.14+ executable (default: zig in PATH)")
    ap.add_argument("--allow-any-sha", action="store_true", help="Skip stock SHA-256 pin check (still validates anchors & instructions)")
    ap.add_argument("--report", type=Path, help="Optional JSON build report path")
    args = ap.parse_args(argv)

    zig_exe = resolve_zig(args.zig)
    with tempfile.TemporaryDirectory(prefix="usb_ssd_s1b_") as tmp:
        work = Path(tmp)
        common_meta = build_common(
            args.input_common, args.out_dir / "libInfraMediaCommon.so",
            zig_exe, work, allow_any_sha=args.allow_any_sha,
        )
        detect_meta = build_detect(
            args.input_detect, args.out_dir / "libInfraMediaDetect.so",
            zig_exe, work, allow_any_sha=args.allow_any_sha,
        )

    meta = {
        "status": "BUILT_USB_SSD_STAGE1B",
        "libInfraMediaCommon": common_meta,
        "libInfraMediaDetect": detect_meta,
    }
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(f"BUILT_USB_SSD_STAGE1B common={common_meta['patched_sha256']} detect={detect_meta['patched_sha256']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
