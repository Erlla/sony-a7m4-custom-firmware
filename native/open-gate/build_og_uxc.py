"""Extend 34 common string_*.uxc language banks with OpenGate & 3.5K OG/HD menu strings (0x0204E890..0x0204E899).

Works on locally supplied common UXC banks (that already contain the 50 LUT UI language entries
ending at 0x0204E88F, i.e. 2192 entries). Preserves all existing records byte-identically.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

TRANSLATIONS = [
    ("片门全开", "片門全開", "Open Gate"),
    ("模式", "模式", "Mode"),
    ("4K 3:2", "4K 3:2", "4K 3:2"),
    ("5.7K 3:2", "5.7K 3:2", "5.7K 3:2"),
    ("XAVC S 4K 3:2 24/25P", "XAVC S 4K 3:2 24/25P", "XAVC S 4K 3:2 24/25P"),
    ("XAVC S 5.7K 3:2 24/25P", "XAVC S 5.7K 3:2 24/25P", "XAVC S 5.7K 3:2 24/25P"),
    ("XAVC HS 3.5K OG", "XAVC HS 3.5K OG", "XAVC HS 3.5K OG"),
    ("XAVC S 3.5K OG", "XAVC S 3.5K OG", "XAVC S 3.5K OG"),
    ("XAVC S 3.5K HD", "XAVC S 3.5K HD", "XAVC S 3.5K HD"),
    ("XAVC HS 3.5K HD", "XAVC HS 3.5K HD", "XAVC HS 3.5K HD"),
]
EXPECTED_START_RID = 0x0204E890


def uxc_layout(raw: bytes) -> tuple[int, int, int]:
    if len(raw) < 16 or raw[:4] != b"UXC\x00":
        raise ValueError("Expected common UXC\\0 bank")
    packed = struct.unpack_from("<I", raw, 12)[0]
    if packed % 0x1001 != 0:
        raise ValueError(f"Unexpected UXC count field: {packed:#x}")
    count = packed // 0x1001
    base = (16 + 2 * count + 3) & ~3
    first_stored = None
    for i in range(count):
        rel = struct.unpack_from("<H", raw, 16 + 2 * i)[0]
        if rel != 0xFFFF:
            first_stored = struct.unpack_from("<I", raw, base + rel * 4)[0] - i
            break
    if first_stored is None:
        raise ValueError("Empty UXC bank")
    return count, base, first_stored


def parse_uxc(raw: bytes) -> dict[int, str]:
    count, base, _ = uxc_layout(raw)
    out: dict[int, str] = {}
    for i in range(count):
        rel = struct.unpack_from("<H", raw, 16 + 2 * i)[0]
        if rel == 0xFFFF:
            continue
        pos = base + rel * 4
        sid = struct.unpack_from("<I", raw, pos)[0] - 0x1C000000
        end = raw.index(b"\x00", pos + 4)
        out[sid] = raw[pos + 4:end].decode("utf-8")
    return out


def extend_shared_uxc(raw: bytes, filename: str, *, allow_any_start: bool = False) -> tuple[int, bytes]:
    before = parse_uxc(raw)
    count, base, stored_first = uxc_layout(raw)
    rid = stored_first - 0x1C000000 + count
    if not allow_any_start and rid != EXPECTED_START_RID:
        raise ValueError(
            f"{filename}: next string ID is {rid:#x}, expected {EXPECTED_START_RID:#x} "
            "(apply LUT UI language resources 0x0204E85E..0x0204E88F first or pass --allow-any-start)"
        )
    n = count + len(TRANSLATIONS)
    new_base = (16 + 2 * n + 3) & ~3
    out = bytearray(raw[:16 + 2 * count]) + b"\xff\xff" * len(TRANSLATIONS)
    out.extend(bytes(new_base - len(out)))
    out.extend(raw[base:])
    struct.pack_into("<I", out, 12, n * 0x1001)
    lang = 0 if "simplifiedchinese" in filename else 1 if "traditionalchinese" in filename else 2
    for i, row in enumerate(TRANSLATIONS):
        out.extend(bytes(-len(out) % 4))
        rel = (len(out) - new_base) // 4
        if rel >= 0xFFFF:
            raise OverflowError(f"{filename}: UXC 16-bit record offset overflow ({rel})")
        struct.pack_into("<H", out, 16 + 2 * (count + i), rel)
        out.extend(struct.pack("<I", stored_first + count + i) + row[lang].encode("utf-8") + b"\x00")
    result = bytes(out)
    after = parse_uxc(result)
    if any(after.get(k) != v for k, v in before.items()):
        raise ValueError(f"{filename}: existing UXC strings altered")
    expected_tail = {
        4: "XAVC S 4K 3:2 24/25P",
        5: "XAVC S 5.7K 3:2 24/25P",
        6: "XAVC HS 3.5K OG",
        7: "XAVC S 3.5K OG",
        8: "XAVC S 3.5K HD",
        9: "XAVC HS 3.5K HD",
    }
    for off, label in expected_tail.items():
        if after.get(rid + off) != label:
            raise ValueError(f"{filename}: appended OpenGate/3.5K string mismatch at +{off}")
    return rid, result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Append OpenGate & 3.5K OG/HD strings (0x0204E890..0x0204E899) to 34 common UXC banks."
    )
    parser.add_argument("--input-dir", required=True, type=Path, help="Directory with common string_<lang>.uxc banks")
    parser.add_argument("--output-dir", required=True, type=Path, help="Output directory")
    parser.add_argument("--allow-any-start", action="store_true", help="Allow starting ID other than 0x0204E890")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    rows = []
    for p in sorted(args.input_dir.glob("string_*.uxc")):
        if p.name.endswith(("_horizontal.uxc", "_vertical.uxc", "_f.uxc")):
            continue
        raw = p.read_bytes()
        rid, out = extend_shared_uxc(raw, p.name, allow_any_start=args.allow_any_start)
        (args.output_dir / p.name).write_bytes(out)
        rows.append({
            "file": p.name,
            "start_rid": hex(rid),
            "input_sha256": hashlib.sha256(raw).hexdigest(),
            "output_sha256": hashlib.sha256(out).hexdigest(),
            "bytes": len(out),
        })
    if args.report:
        args.report.write_text(json.dumps({"count": len(rows), "files": rows}, ensure_ascii=False, indent=2) + "\n", "utf-8")
    print(f"Extended {len(rows)} common UXC bank(s) with OpenGate + 3.5K labels into {args.output_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
