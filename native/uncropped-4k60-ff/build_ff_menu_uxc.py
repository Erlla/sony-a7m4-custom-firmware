"""Add Uncropped Full-Frame 4K 60/50P menu labels to all 34 string_*_f.uxc banks.

Writes both entries cleanly onto locally supplied official 6.02 string_*_f.uxc files:
  - slot 0xE00 (stored 0x1E1C6E00 / runtime 0x021C6E00): "XAVC S 4K 60/50P FF"
  - slot 0xE01 (stored 0x1E1C6E01 / runtime 0x021C6E01): "XAVC HS 4K 60/50P FF"

Supports both standard flags=8 (31 banks) and extended flags=15 (3 banks) uxc\\x07 layouts.
Preserves all existing entries byte-identically. No Sony firmware binaries are bundled.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

S_INDEX = 0xE00
S_SID = 0x1E1C6E00
S_TITLE = "XAVC S 4K 60/50P FF"

HS_INDEX = 0xE01
HS_SID = 0x1E1C6E01
HS_TITLE = "XAVC HS 4K 60/50P FF"


def uxc7_layout(raw: bytes) -> tuple[int, int, int, int]:
    if len(raw) < 16 or raw[:4] != b"uxc\x07":
        raise ValueError("Expected uxc\\x07 string_*_f.uxc bank")
    packed = struct.unpack_from("<I", raw, 12)[0]
    flags = struct.unpack_from("<H", raw, 8)[0]
    if flags == 8:
        n, rem = divmod(packed, 0x1001)
        if rem != 0:
            raise ValueError(f"Unexpected flags=8 packed count: {packed:#x}")
        return n, (16 + 2 * n + 3) & ~3, n, 16
    if flags == 15:
        n = packed & 4095
        words = packed >> 12
        threshold = struct.unpack_from("<I", raw, 16)[0]
        if words != threshold + 2 * (n - threshold):
            raise ValueError("Invalid flags=15 word table header")
        return n, (20 + 2 * words + 3) & ~3, threshold, 20
    raise ValueError(f"Unsupported uxc\\x07 flags: {flags}")


def index_at(raw: bytes, idx: int) -> tuple[int, int]:
    n, _, threshold, start = uxc7_layout(raw)
    if not (0 <= idx < n):
        raise IndexError(f"Slot index {idx:#x} out of range (count={n:#x})")
    if idx < threshold:
        return start + 2 * idx, 2
    return start + 2 * threshold + 4 * (idx - threshold), 4


def parse_uxc7(raw: bytes) -> tuple[int, dict[int, str | None]]:
    n, base, _, _ = uxc7_layout(raw)
    id_base = 0x1E000000 + (struct.unpack_from("<H", raw, 10)[0] << 13)
    rows: dict[int, str | None] = {}
    for i in range(n):
        at, width = index_at(raw, i)
        raw_idx = int.from_bytes(raw[at:at + width], "little")
        if raw_idx == 0xFFFF:
            rows[id_base + i] = None
            continue
        if width == 2:
            word = raw_idx
        else:
            if not (raw_idx & 0x8000):
                raise ValueError(f"Malformed 32-bit uxc7 index at slot {i:#x}")
            word = ((raw_idx & 0x7FFF) << 16) | (raw_idx >> 16)
        pos = base + 4 * word
        key = struct.unpack_from("<I", raw, pos)[0]
        if key != id_base + i:
            raise ValueError(f"String ID mismatch at slot {i:#x}: {key:#x} != {id_base + i:#x}")
        rows[key] = raw[pos + 4:raw.index(b"\x00", pos + 4)].decode("utf-8")
    return base, rows


def append_slot(raw: bytes, slot_index: int, stored_sid: int, text: str) -> bytes:
    base, before = parse_uxc7(raw)
    if before.get(stored_sid) == text:
        return raw
    if before.get(stored_sid) not in ("", None):
        raise ValueError(f"Slot {slot_index:#x} ({stored_sid:#x}) already occupied: {before[stored_sid]!r}")
    at, width = index_at(raw, slot_index)
    record = (len(raw) + 3) & ~3
    word = (record - base) // 4
    limit = 65535 if width == 2 else 0x7FFFFFFF
    if word >= limit:
        raise OverflowError(f"Record word offset {word} exceeds width={width}")
    encoded = word if width == 2 else (0x8000 | (word >> 16) | ((word & 0xFFFF) << 16))
    out = bytearray(raw)
    out[at:at + width] = encoded.to_bytes(width, "little")
    out.extend(bytes(record - len(raw)) + struct.pack("<I", stored_sid) + text.encode("utf-8") + b"\x00")
    out.extend(bytes((-len(out)) % 4))
    result = bytes(out)
    _, after = parse_uxc7(result)
    if after != {**before, stored_sid: text}:
        raise ValueError("Round-trip verification failed after appending FF menu slot")
    return result


def patch_ff_bank(raw: bytes) -> bytes:
    step1 = append_slot(raw, S_INDEX, S_SID, S_TITLE)
    return append_slot(step1, HS_INDEX, HS_SID, HS_TITLE)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Add Dual-FF 4K 60/50P titles to 34 string_*_f.uxc banks.")
    parser.add_argument("--input-dir", required=True, type=Path, help="Directory containing string_*_f.uxc files")
    parser.add_argument("--output-dir", required=True, type=Path, help="Output directory")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    rows = []
    for p in sorted(args.input_dir.glob("string_*_f.uxc")):
        raw = p.read_bytes()
        out = patch_ff_bank(raw)
        (args.output_dir / p.name).write_bytes(out)
        rows.append({
            "file": p.name,
            "input_sha256": hashlib.sha256(raw).hexdigest(),
            "output_sha256": hashlib.sha256(out).hexdigest(),
            "bytes": len(out),
        })
    if args.report:
        args.report.write_text(json.dumps({"count": len(rows), "files": rows}, ensure_ascii=False, indent=2) + "\n", "utf-8")
    print(f"Patched {len(rows)} string_*_f.uxc bank(s) into {args.output_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
