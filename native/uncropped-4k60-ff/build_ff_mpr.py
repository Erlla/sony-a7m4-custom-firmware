"""Build R357 Dual-Codec (XAVC S AVC + XAVC HS HEVC) libmpr.so from a locally supplied base libmpr.so.

Compiles src/mpr/mpr_r357.S into the trailing zero gap of PT_LOAD 0x510000 and installs:
  - 4 validation hooks admitting all 7 AVC/HEVC 60P/50P profiles across NTSC (7,5) & PAL (5,4)
  - 2 R353 NOPs on transient -95 VIDEO_ENC_OPEN abort branches (0x569958, 0x51485C)
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile

HERE = Path(__file__).resolve().parent
SRC = HERE / "src/mpr/mpr_r357.S"
ARM64_NOP = bytes.fromhex("1f2003d5")

BINDINGS = {
    "mg_apply_hit": 0x514810,
    "mg_apply_miss": 0x5147BC,
    "mg_observe_hit": 0x56992C,
    "mg_observe_miss": 0x5698D8,
    "info_4912_ok": 0x4912C4,
    "info_4912_miss": 0x491234,
    "info_6011_ok": 0x601188,
    "info_6011_miss": 0x6010E4,
}

HOOKS = [
    (0x514730, "r357_mpr_check_apply",   bytes.fromhex("1f1d0071")),
    (0x56984C, "r357_mpr_check_observe", bytes.fromhex("1f1d0071")),
    (0x4912A0, "r357_info_4912_check",   bytes.fromhex("4bd141b9")),
    (0x601150, "r357_info_6011_check",   bytes.fromhex("4bd141b9")),
]

NOPS = [
    (0x569958, bytes.fromhex("8000f837")),
    (0x51485C, bytes.fromhex("8000f837")),
]


def branch(pc: int, target: int) -> bytes:
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 27) <= delta < (1 << 27)
    return struct.pack("<I", 0x14000000 | ((delta // 4) & 0x3FFFFFF))


def v2o(elf: ELFFile, va: int, size: int = 4) -> int:
    seg = next(
        s for s in elf.iter_segments()
        if s["p_type"] == "PT_LOAD" and s["p_vaddr"] <= va and va + size <= s["p_vaddr"] + s["p_filesz"]
    )
    return seg["p_offset"] + (va - seg["p_vaddr"])


def build_ff_mpr(input_mpr: Path, output_mpr: Path, zig: str) -> dict:
    raw = input_mpr.read_bytes()
    elf = ELFFile(io.BytesIO(raw))
    rx_va = 0x510000
    idx, rx = next(
        (i, s) for i, s in enumerate(elf.iter_segments())
        if s["p_type"] == "PT_LOAD" and s["p_vaddr"] == rx_va
    )
    start = (rx_va + rx["p_filesz"] + 15) & -16

    with tempfile.TemporaryDirectory(prefix="ff_mpr_") as tmp:
        work = Path(tmp)
        ld = work / "mpr_r357.ld"
        ld.write_text(
            f"SECTIONS {{ .text {hex(start)} : {{ *(.text*) *(.rodata*) }} "
            ".data : { *(.data*) *(.got*) } .bss : { *(.bss*) *(COMMON) } "
            "/DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) } }\n"
            + "".join(f"{k} = {hex(v)};\n" for k, v in BINDINGS.items()),
            encoding="ascii",
        )
        out_elf = work / "mpr_r357.elf"
        res = subprocess.run([
            zig, "cc", "-target", "aarch64-freestanding-none", "-mgeneral-regs-only",
            "-mno-outline-atomics", "-mstrict-align", "-mbranch-protection=none", "-Os", "-g",
            "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fvisibility=hidden",
            "-fpie", "-nostdlib", "-Wall", "-Wextra", "-Werror",
            "-Wl,--build-id=none,-e,r357_mpr_check_apply",
            "-Wl,-u,r357_mpr_check_observe,-u,r357_info_4912_check,-u,r357_info_6011_check",
            "-Wl,-T," + str(ld), str(SRC), "-o", str(out_elf),
        ], capture_output=True)
        if res.returncode != 0:
            raise RuntimeError(res.stderr.decode("utf-8", "replace"))
        compiled = ELFFile(io.BytesIO(out_elf.read_bytes()))
        sy = {s.name: int(s["st_value"]) for s in compiled.get_section_by_name(".symtab").iter_symbols() if s.name}
        code = compiled.get_section_by_name(".text").data()

    end = start + len(code)
    phys_start = rx["p_offset"] + (start - rx_va)
    phys_end = phys_start + len(code)
    assert not any(raw[rx["p_offset"] + rx["p_filesz"]:phys_end]), "Non-zero gap in PT_LOAD 0x510000"

    out = bytearray(raw)
    out[phys_start:phys_end] = code
    struct.pack_into("<QQ", out, elf["e_phoff"] + idx * elf["e_phentsize"] + 32, end - rx_va, end - rx_va)

    for pc, sym, expected in HOOKS:
        at = v2o(elf, pc)
        assert raw[at:at + 4] == expected, (hex(pc), raw[at:at + 4].hex(), expected.hex())
        out[at:at + 4] = branch(pc, sy[sym])
    for pc, expected in NOPS:
        at = v2o(elf, pc)
        assert raw[at:at + 4] == expected, (hex(pc), raw[at:at + 4].hex(), expected.hex())
        out[at:at + 4] = ARM64_NOP

    output_mpr.parent.mkdir(parents=True, exist_ok=True)
    output_mpr.write_bytes(out)
    return {
        "input_sha256": hashlib.sha256(raw).hexdigest(),
        "output_sha256": hashlib.sha256(bytes(out)).hexdigest(),
        "code_va": hex(start),
        "code_bytes": len(code),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build R357 Dual-Codec FF libmpr.so.")
    parser.add_argument("--input-mpr", required=True, type=Path, help="Input base libmpr.so")
    parser.add_argument("--output-mpr", required=True, type=Path, help="Output libmpr.so")
    parser.add_argument("--zig", default=shutil.which("zig") or "zig", help="Path to zig executable")
    args = parser.parse_args(argv)
    print(json.dumps(build_ff_mpr(args.input_mpr, args.output_mpr, args.zig), indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
