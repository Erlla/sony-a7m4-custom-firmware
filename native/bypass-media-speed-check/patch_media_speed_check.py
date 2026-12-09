"""Bypass Sony ILCE-7M4 (A7 IV, 6.02 layout) SD/CFexpress movie card speed-class checks in libmpr.so.

Patches a single AArch64 instruction inside RateCheck::GetMediaTransferRateInh (0x00105A64):
  - 0x00105B5C: bf 16 00 71 (cmp w21, #5) -> 13 00 00 14 (b #0x105ba8)

Drive-letter validation (0x105a6c) and GetMediaInfo/mount verification (0x105ad0) still execute
before 0x105b5c, so empty, unmounted, unreadable, write-protected, full, or unformatted slots remain
properly rejected. Mounted cards return (*out_can_rec = 1, *out_inh = 0, rc = 0) across all Normal
and S&Q movie formats (C10 / U3-V30 / V60 / V90-VPG200 / VPG400).

Zero external dependencies (parses ELF64 little-endian PT_LOAD program headers directly).
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

PT_LOAD = 1
PATCH_SITES = (
    (
        0x00105B5C,
        bytes.fromhex("bf160071"),
        bytes.fromhex("13000014"),
        "M9_MediaRateInhBypass: RateCheck::GetMediaTransferRateInh cmp w21,#5 -> b #0x105ba8",
    ),
)


def parse_elf64_load_segments(raw: bytes) -> list[tuple[int, int, int]]:
    """Return list of (vaddr, offset, filesz) for all PT_LOAD segments in an ELF64 LE binary."""
    if len(raw) < 64 or raw[:4] != b"\x7fELF":
        raise ValueError("Input is not an ELF file")
    if raw[4] != 2 or raw[5] != 1:
        raise ValueError("Expected 64-bit little-endian ELF (AArch64 libmpr.so)")
    e_phoff = struct.unpack_from("<Q", raw, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", raw, 54)
    if e_phentsize < 56 or e_phoff + e_phentsize * e_phnum > len(raw):
        raise ValueError("Malformed ELF program header table")
    loads: list[tuple[int, int, int]] = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from("<I", raw, off)[0]
        if p_type != PT_LOAD:
            continue
        p_offset, p_vaddr, _p_paddr, p_filesz = struct.unpack_from("<QQQQ", raw, off + 8)
        loads.append((p_vaddr, p_offset, p_filesz))
    if not loads:
        raise ValueError("No PT_LOAD segments found in ELF")
    return loads


def va_to_file_offset(loads: list[tuple[int, int, int]], va: int, size: int = 4) -> int:
    for p_vaddr, p_offset, p_filesz in loads:
        if p_vaddr <= va and (va + size) <= (p_vaddr + p_filesz):
            return p_offset + (va - p_vaddr)
    raise ValueError(f"VA {va:#x} (size {size}) is not mapped by any PT_LOAD file range")


def inspect_libmpr(raw: bytes) -> dict:
    loads = parse_elf64_load_segments(raw)
    sites = []
    states = set()
    for va, orig, patched, desc in PATCH_SITES:
        foff = va_to_file_offset(loads, va, 4)
        cur = raw[foff:foff + 4]
        state = "stock" if cur == orig else "patched" if cur == patched else "unexpected"
        states.add(state)
        sites.append({
            "va": hex(va),
            "file_offset": hex(foff),
            "current": cur.hex(),
            "expected_stock": orig.hex(),
            "expected_patched": patched.hex(),
            "state": state,
            "description": desc,
        })
    overall = "patched" if states == {"patched"} else "stock" if states == {"stock"} else "invalid"
    return {"status": overall, "sha256": hashlib.sha256(raw).hexdigest(), "sites": sites}


def patch_libmpr_bytes(raw: bytes) -> tuple[bytes, dict]:
    loads = parse_elf64_load_segments(raw)
    out = bytearray(raw)
    edits = []
    for va, orig, patched, desc in PATCH_SITES:
        foff = va_to_file_offset(loads, va, 4)
        cur = bytes(out[foff:foff + 4])
        if cur != orig:
            raise ValueError(
                f"Unexpected bytes at VA {va:#x} (file {foff:#x}): got {cur.hex()}, expected stock {orig.hex()}"
            )
        out[foff:foff + 4] = patched
        edits.append({
            "va": hex(va),
            "file_offset": hex(foff),
            "original": orig.hex(),
            "new": patched.hex(),
            "description": desc,
        })
    result = bytes(out)
    check = inspect_libmpr(result)
    if check["status"] != "patched":
        raise RuntimeError("Post-patch verification failed")
    return result, {
        "input_sha256": hashlib.sha256(raw).hexdigest(),
        "output_sha256": hashlib.sha256(result).hexdigest(),
        "bytes": len(result),
        "edits": edits,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Bypass A7M4 (6.02) SD/CFexpress movie card speed-class checks in libmpr.so."
    )
    parser.add_argument("--input", required=True, type=Path, help="Input libmpr.so path")
    parser.add_argument("--output", type=Path, help="Output patched libmpr.so path (must differ from --input)")
    parser.add_argument("--verify-only", action="store_true", help="Verify whether input libmpr.so is already patched")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)

    raw = args.input.read_bytes()
    if args.verify_only:
        info = inspect_libmpr(raw)
        if args.report:
            args.report.write_text(json.dumps(info, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(info, ensure_ascii=False, indent=2))
        return 0 if info["status"] == "patched" else 1

    if not args.output:
        parser.error("--output is required unless --verify-only is set")
    if args.input.resolve() == args.output.resolve():
        parser.error("--output must not overwrite --input")
    if args.output.exists():
        parser.error(f"Refusing to overwrite existing output: {args.output}")

    patched, summary = patch_libmpr_bytes(raw)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(patched)
    if args.report:
        args.report.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
