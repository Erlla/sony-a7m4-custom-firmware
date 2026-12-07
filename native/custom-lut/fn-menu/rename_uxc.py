"""In-place DWORD-aligned UXC string replacement for 34-language Custom Creative Look renaming.

Preserves deduplicated string records, unrelated entries and non-shrinking bank sizes.
Works on locally supplied UXC files; no firmware binaries are bundled in this repository.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

NAMES_PATH = Path(__file__).resolve().parent / "creative_look_names.json"
COMMON_TITLE_ID = 0x0204E85E
HV_TITLE_ID = 0x0200AB75
HV_ICON_GLYPH = "\ue662"


def load_names(path: Path = NAMES_PATH) -> dict[str, str]:
    data = json.loads(path.read_text("utf-8"))
    return dict(data["languages"])


def uxc_layout(raw: bytes) -> tuple[int, int, int]:
    if len(raw) < 16 or raw[:4] != b"UXC\x00":
        raise ValueError("Not a UXC language bank")
    field12 = struct.unpack_from("<I", raw, 12)[0]
    if field12 % 0x1001 != 0:
        raise ValueError(f"Unexpected UXC count field: {field12:#x}")
    count = field12 // 0x1001
    base = (16 + 2 * count + 3) & ~3
    if base > len(raw):
        raise ValueError("UXC header exceeds file length")
    first_stored = None
    for i in range(count):
        rel = struct.unpack_from("<H", raw, 16 + 2 * i)[0]
        if rel != 0xFFFF:
            first_stored = struct.unpack_from("<I", raw, base + rel * 4)[0] - i
            break
    if first_stored is None:
        raise ValueError("UXC bank has no active entries")
    return count, base, first_stored


def parse_uxc_strings(raw: bytes) -> dict[int, str]:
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


def replace_uxc_string(raw: bytes, target_sid: int, new_text: str) -> bytes:
    """Splice one UXC string record in place on a 4-byte boundary without shrinking."""
    count, base, _ = uxc_layout(raw)
    before = parse_uxc_strings(raw)
    if target_sid not in before:
        raise KeyError(f"String ID {target_sid:#x} not found in UXC bank")

    target_pos = None
    for i in range(count):
        rel = struct.unpack_from("<H", raw, 16 + 2 * i)[0]
        if rel == 0xFFFF:
            continue
        pos = base + rel * 4
        sid = struct.unpack_from("<I", raw, pos)[0] - 0x1C000000
        if sid == target_sid:
            if target_pos is not None and target_pos != pos:
                raise ValueError(f"Multiple record positions for {target_sid:#x}")
            target_pos = pos
    if target_pos is None:
        raise KeyError(f"String ID {target_sid:#x} missing record offset")

    start = target_pos + 4
    end = raw.index(b"\x00", start)
    rec_end = (end + 1 + 3) & ~3
    if raw[end + 1:rec_end] != bytes(rec_end - (end + 1)):
        raise ValueError("Non-zero padding inside target UXC string record")

    new_bytes = new_text.encode("utf-8") + b"\x00"
    old_span = rec_end - start
    new_len = max((len(new_bytes) + 3) & ~3, old_span)
    new_padded = new_bytes + bytes(new_len - len(new_bytes))
    delta_bytes = len(new_padded) - old_span
    if delta_bytes < 0 or delta_bytes % 4 != 0:
        raise ValueError("Invalid UXC splice delta")
    delta_dwords = delta_bytes // 4

    out = bytearray(raw[:start] + new_padded + raw[rec_end:])
    for i in range(count):
        rel = struct.unpack_from("<H", raw, 16 + 2 * i)[0]
        if rel == 0xFFFF:
            continue
        if base + rel * 4 > target_pos:
            new_rel = rel + delta_dwords
            if not (0 <= new_rel < 0xFFFF):
                raise OverflowError(f"UXC 16-bit record offset overflow: {new_rel}")
            struct.pack_into("<H", out, 16 + 2 * i, new_rel)

    result = bytes(out)
    after = parse_uxc_strings(result)
    if set(after) != set(before) or after[target_sid] != new_text:
        raise ValueError("UXC verification mismatch after replacement")
    if any(after[k] != v for k, v in before.items() if k != target_sid):
        raise ValueError("Unrelated UXC entries changed during replacement")
    return result


def rename_directory(src_dir: Path, dst_dir: Path, names: dict[str, str] | None = None) -> list[dict]:
    """Rename 34 common UXCs (0x0204E85E) and/or 68 horizontal/vertical UXCs (0x0200AB75)."""
    names = names or load_names()
    dst_dir.mkdir(parents=True, exist_ok=True)
    rows: list[dict] = []
    for path in sorted(src_dir.glob("string_*.uxc")):
        name = path.name
        if name.endswith("_horizontal.uxc"):
            lang = name[len("string_"):-len("_horizontal.uxc")]
            sid, label = HV_TITLE_ID, HV_ICON_GLYPH + names[lang]
        elif name.endswith("_vertical.uxc"):
            lang = name[len("string_"):-len("_vertical.uxc")]
            sid, label = HV_TITLE_ID, HV_ICON_GLYPH + names[lang]
        elif lang_key := name[len("string_"):-len(".uxc")]:
            if lang_key not in names:
                continue
            sid, label = COMMON_TITLE_ID, names[lang_key]
        else:
            continue
        raw = path.read_bytes()
        updated = replace_uxc_string(raw, sid, label)
        (dst_dir / name).write_bytes(updated)
        rows.append({
            "file": name,
            "string_id": hex(sid),
            "label": label,
            "input_sha256": hashlib.sha256(raw).hexdigest(),
            "output_sha256": hashlib.sha256(updated).hexdigest(),
            "bytes": len(updated),
        })
    return rows


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Rename Custom LUTs -> Custom Creative Look in UXC banks.")
    parser.add_argument("--input-dir", required=True, type=Path, help="Directory containing string_*.uxc banks")
    parser.add_argument("--output-dir", required=True, type=Path, help="Output directory for updated UXC banks")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)
    rows = rename_directory(args.input_dir, args.output_dir)
    if args.report:
        args.report.write_text(json.dumps({"count": len(rows), "files": rows}, ensure_ascii=False, indent=2) + "\n", "utf-8")
    print(f"Renamed {len(rows)} UXC bank(s) into {args.output_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
