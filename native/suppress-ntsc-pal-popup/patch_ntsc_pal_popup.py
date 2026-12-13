"""Suppress Sony ILCE-7M4 (A7 IV, 6.02 layout) NTSC/PAL boot and XAVC HS 4:2:2 10bit popups in appFw.so.

Groups supported via --mode {all,ntsc-pal,hs10bit}:
  1. ntsc-pal (2 sites, 8 bytes):
     Patches the two conditional branches in rep_boot_controller::init to unconditional AArch64
     branches past both "Running on NTSC." (0x379) / "Running on PAL." (0x381) caution blocks:
       - 0x02108AD0: 15020034 (cbz w21, #0x2108b10) -> 10000014 (b #0x2108b10)
       - 0x02108FDC: f5010034 (cbz w21, #0x2109018) -> 0f000014 (b #0x2109018)
  2. hs10bit (31 sites, 124 bytes):
     Suppresses "Playback of movies recorded in XAVC HS 4:2:2 10bit requires an appropriate
     environment." (caution_id = 0x45c, UXC string 0x0200A480) everywhere:
       - 2 direct caution-push skip branches (0x01B491D4 -> 0x1B49230, 0x01B4C160 -> 0x1B4C1E8)
       - 11 menu/Fn/S&Q/Timelapse caution getters (mov w*, #0x45c -> #0x4cf NO_CAUTION_DISPLAY)
       - 18 Recording Setting option-row caution fields in .rodata (u32 0x45c -> 0x4cf)

Zero external dependencies (parses ELF64 little-endian PT_LOAD program headers directly).
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

PT_LOAD = 1

NTSC_PAL_SITES = (
    (0x02108AD0, bytes.fromhex("15020034"), bytes.fromhex("10000014"), "rep_boot_controller::init NTSC/PAL caution site 1"),
    (0x02108FDC, bytes.fromhex("f5010034"), bytes.fromhex("0f000014"), "rep_boot_controller::init NTSC/PAL caution site 2"),
)

HS10BIT_SITES = (
    (0x01B491D4, bytes.fromhex("e1020037"), bytes.fromhex("17000014"), "skip XAVC HS 4:2:2 10bit caution 0x45c push on Rec Setting select"),
    (0x01B4C160, bytes.fromhex("41040054"), bytes.fromhex("22000014"), "skip XAVC HS 4:2:2 10bit caution 0x45c push on File Format 0xe8 select"),
    (0x01CDD8D0, bytes.fromhex("818b8052"), bytes.fromhex("e1998052"), "caution getter 0x45c -> 0x4cf (w1)"),
    (0x01CDDA5C, bytes.fromhex("948b8052"), bytes.fromhex("f4998052"), "caution getter 0x45c -> 0x4cf (w20)"),
    (0x01CDDB08, bytes.fromhex("948b8052"), bytes.fromhex("f4998052"), "caution getter 0x45c -> 0x4cf (w20)"),
    (0x01CDDB44, bytes.fromhex("808b8052"), bytes.fromhex("e0998052"), "caution getter 0x45c -> 0x4cf (w0)"),
    (0x01CDDB90, bytes.fromhex("808b8052"), bytes.fromhex("e0998052"), "caution getter 0x45c -> 0x4cf (w0)"),
    (0x01CDDBF0, bytes.fromhex("808b8052"), bytes.fromhex("e0998052"), "caution getter 0x45c -> 0x4cf (w0)"),
    (0x01CDDC40, bytes.fromhex("808b8052"), bytes.fromhex("e0998052"), "caution getter 0x45c -> 0x4cf (w0)"),
    (0x01CDDC7C, bytes.fromhex("818b8052"), bytes.fromhex("e1998052"), "caution getter 0x45c -> 0x4cf (w1)"),
    (0x01CDDCEC, bytes.fromhex("808b8052"), bytes.fromhex("e0998052"), "caution getter 0x45c -> 0x4cf (w0)"),
    (0x01CDDD3C, bytes.fromhex("808b8052"), bytes.fromhex("e0998052"), "caution getter 0x45c -> 0x4cf (w0)"),
    (0x01CDDD78, bytes.fromhex("818b8052"), bytes.fromhex("e1998052"), "caution getter 0x45c -> 0x4cf (w1)"),
    # All 18 Recording Setting option-row .rodata caution_id fields (0x45c -> 0x4cf)
    *(
        (va, struct.pack("<I", 0x45C), struct.pack("<I", 0x4CF), f"option-row caution_id 0x45c -> 0x4cf @ {va:#x}")
        for va in (
            0x04066588, 0x04066688, 0x04066888, 0x04066988, 0x0406AD08, 0x0406AE08,
            0x0406E788, 0x0406E888, 0x0406EA88, 0x0406EB88, 0x04071788, 0x04071A08,
            0x04071B08, 0x04074E88, 0x04077488, 0x04077588, 0x04079E08, 0x04079F08,
        )
    ),
)

# Backwards-compatible alias for NTSC/PAL sites
PATCH_SITES = NTSC_PAL_SITES

MODE_MAP = {
    "ntsc-pal": NTSC_PAL_SITES,
    "hs10bit": HS10BIT_SITES,
    "all": NTSC_PAL_SITES + HS10BIT_SITES,
}


def sites_for_mode(mode: str) -> tuple[tuple[int, bytes, bytes, str], ...]:
    if mode not in MODE_MAP:
        raise ValueError(f"Unsupported mode {mode!r}; choose from {sorted(MODE_MAP)}")
    return MODE_MAP[mode]


def parse_elf64_load_segments(raw: bytes) -> list[tuple[int, int, int]]:
    """Return list of (vaddr, offset, filesz) for all PT_LOAD segments in an ELF64 LE binary."""
    if len(raw) < 64 or raw[:4] != b"\x7fELF":
        raise ValueError("Input is not an ELF file")
    if raw[4] != 2 or raw[5] != 1:
        raise ValueError("Expected 64-bit little-endian ELF (AArch64 appFw.so)")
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


def inspect_appfw(raw: bytes, *, mode: str = "all") -> dict:
    loads = parse_elf64_load_segments(raw)
    sites = []
    states = set()
    for va, orig, patched, desc in sites_for_mode(mode):
        foff = va_to_file_offset(loads, va, 4)
        cur = raw[foff:foff + 4]
        if cur == orig:
            state = "stock"
        elif cur == patched:
            state = "patched"
        else:
            state = "unexpected"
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
    overall = "patched" if states == {"patched"} else "stock" if states == {"stock"} else "partial" if states == {"stock", "patched"} else "invalid"
    return {"mode": mode, "status": overall, "sha256": hashlib.sha256(raw).hexdigest(), "sites": sites}


def patch_appfw_bytes(raw: bytes, *, mode: str = "all") -> tuple[bytes, dict]:
    loads = parse_elf64_load_segments(raw)
    out = bytearray(raw)
    edits = []
    for va, orig, patched, desc in sites_for_mode(mode):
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
    check = inspect_appfw(result, mode=mode)
    if check["status"] != "patched":
        raise RuntimeError("Post-patch verification failed")
    return result, {
        "mode": mode,
        "input_sha256": hashlib.sha256(raw).hexdigest(),
        "output_sha256": hashlib.sha256(result).hexdigest(),
        "bytes": len(result),
        "edits": edits,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Suppress A7M4 (6.02) Running on NTSC/PAL boot popups and XAVC HS 4:2:2 10bit popups in appFw.so."
    )
    parser.add_argument("--input", required=True, type=Path, help="Input appFw.so path")
    parser.add_argument("--output", type=Path, help="Output patched appFw.so path (must differ from --input)")
    parser.add_argument(
        "--mode",
        choices=("all", "ntsc-pal", "hs10bit"),
        default="all",
        help="Which popup group(s) to patch or verify (default: all)",
    )
    parser.add_argument("--verify-only", action="store_true", help="Verify whether input appFw.so is already patched")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)

    raw = args.input.read_bytes()
    if args.verify_only:
        info = inspect_appfw(raw, mode=args.mode)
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

    patched, summary = patch_appfw_bytes(raw, mode=args.mode)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(patched)
    if args.report:
        args.report.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
