"""Synthesize a native Sony-styled 'XAVC HS HD' playback badge in image_01_{23,32}_IPSX.uxc.

Implements Sony's hardware /dev/ldec 4096-byte-block LZ77 RGBA4444 codec and stitches the left
'XAVC HS' glyph from stock icon 0x020024DB ('XAVC HS 4K') with the right 'HD' glyph from stock
icon 0x020024C4 ('XAVC S HD'), writing the result in-place into the unused 0x020024DC ('XAVC HS 8K')
slot with zero file growth and exact round-trip verification.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

LDEC_LEN_TBL = (3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 32, 64)


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def ldec_decode(blob: bytes) -> tuple[bytes, int]:
    """Decode Sony /dev/ldec 4096-byte-block LZ77 RGBA4444 payload."""
    out = bytearray()
    p = 0
    n = len(blob)
    while p < n:
        blk_hdr = blob[p]
        p += 1
        if blk_hdr != 0xF0:
            raise ValueError(f"Unexpected LDEC block header {blk_hdr:#x} at {p - 1}")
        blk_start = len(out)
        done = False
        while p < n and not done:
            fl = blob[p]
            p += 1
            for b in range(8):
                if p >= n:
                    done = True
                    break
                if (fl >> b) & 1:
                    b0, b1 = blob[p], blob[p + 1]
                    p += 2
                    if b0 == 0 and b1 == 0:
                        done = True
                        break
                    ln = LDEC_LEN_TBL[b0 >> 4]
                    dist = ((b0 & 0x0F) << 8) | b1
                    if not (1 <= dist <= len(out) - blk_start):
                        raise ValueError(f"Invalid LDEC back-reference distance {dist}")
                    for _ in range(ln):
                        out.append(out[-dist])
                else:
                    out.append(blob[p])
                    p += 1
        if n - p < 4 and not any(blob[p:]):
            break
    return bytes(out), p


def ldec_encode(raw: bytes) -> bytes:
    """Encode RGBA4444 pixels into Sony /dev/ldec 4096-byte-block LZ77 format."""
    out = bytearray()
    for blk_off in range(0, len(raw), 4096):
        blk = raw[blk_off:blk_off + 4096]
        out.append(0xF0)
        tokens: list[tuple] = []
        i = 0
        blen = len(blk)
        last_pos: dict[bytes, list[int]] = {}
        while i < blen:
            best_len = 0
            best_dist = 0
            best_code = 0
            max_m = min(64, blen - i)
            if max_m >= 3:
                cands = [i - d for d in (2, 1, 4, 192, 32) if i >= d]
                prev = last_pos.get(blk[i:i + 3])
                if prev is not None:
                    for pos in reversed(prev[-24:]):
                        if i - pos <= 4095:
                            cands.append(pos)
                seen_d: set[int] = set()
                for pos in cands:
                    dist = i - pos
                    if dist < 1 or dist > 4095 or dist in seen_d:
                        continue
                    seen_d.add(dist)
                    m = 0
                    while m < max_m and blk[pos + (m % dist)] == blk[i + m]:
                        m += 1
                    if m >= 64:
                        code, rlen = 15, 64
                    elif m >= 32:
                        code, rlen = 14, 32
                    elif m >= 3:
                        rlen = min(m, 16)
                        code = rlen - 3
                    else:
                        continue
                    if rlen > best_len:
                        best_len, best_dist, best_code = rlen, dist, code
                        if best_len == 64:
                            break
            if best_len >= 3:
                tokens.append(("R", (best_code << 4) | ((best_dist >> 8) & 0x0F), best_dist & 0xFF))
                for k in range(best_len):
                    if i + k + 3 <= blen:
                        lst = last_pos.setdefault(blk[i + k:i + k + 3], [])
                        lst.append(i + k)
                        if len(lst) > 32:
                            del lst[:16]
                i += best_len
            else:
                tokens.append(("L", blk[i]))
                if i + 3 <= blen:
                    lst = last_pos.setdefault(blk[i:i + 3], [])
                    lst.append(i)
                    if len(lst) > 32:
                        del lst[:16]
                i += 1
        tokens.append(("R", 0, 0))
        for g in range(0, len(tokens), 8):
            grp = tokens[g:g + 8]
            fl = 0
            payload = bytearray()
            for bit, tok in enumerate(grp):
                if tok[0] == "R":
                    fl |= 1 << bit
                    payload.append(tok[1])
                    payload.append(tok[2])
                else:
                    payload.append(tok[1])
            out.append(fl)
            out.extend(payload)
    return bytes(out)


def patch_image_uxc_hs_hd(raw: bytes, filename: str = "image_01_23_IPSX.uxc") -> tuple[bytes, dict]:
    """Patch unused 0x020024DC (XAVC HS 8K) in-place with a stitched 'XAVC HS HD' 96x32 RGBA4444 icon."""
    count = struct.unpack_from("<I", raw, 12)[0] // 0x1001
    base = (16 + 2 * count + 3) & ~3

    def read_entry(idx: int):
        rel = struct.unpack_from("<H", raw, 16 + 2 * idx)[0]
        if rel == 0xFFFF:
            raise ValueError(f"{filename}: missing icon slot {idx:#x}")
        pos = base + rel * 4
        r0, r1, r2, sz, off = struct.unpack_from("<5I", raw, pos)
        w, h = r2 & 0xFFFF, r2 >> 16
        if r1 != 0xC0000000 or (w, h) != (96, 32):
            raise ValueError(f"{filename}: unexpected icon format at {idx:#x}: r1={r1:#x}, {w}x{h}")
        blob = raw[pos + 4 + off:pos + 4 + off + sz]
        dec, end_p = ldec_decode(blob)
        if len(dec) != w * h * 2 or end_p != sz:
            raise ValueError(f"{filename}: LDEC decode mismatch at {idx:#x}")
        return pos, r0, sz, off, dec

    _, id_db, _, _, px_db = read_entry(0x4DB)
    _, id_c4, _, _, px_c4 = read_entry(0x4C4)
    pos_dc, id_dc, sz_dc, off_dc, _ = read_entry(0x4DC)
    if (id_db, id_c4, id_dc) != (0x1A0024DB, 0x1A0024C4, 0x1A0024DC):
        raise ValueError(f"{filename}: unexpected icon IDs {(hex(id_db), hex(id_c4), hex(id_dc))}")

    w, h = 96, 32
    ca_db = [max((struct.unpack_from("<H", px_db, (y * w + x) * 2)[0] & 0xF) for y in range(h)) for x in range(w)]
    ca_c4 = [max((struct.unpack_from("<H", px_c4, (y * w + x) * 2)[0] & 0xF) for y in range(h)) for x in range(w)]
    blank_db = [x for x in range(50, 80) if ca_db[x] == 0]
    blank_c4 = [x for x in range(50, 80) if ca_c4[x] == 0]
    split_x = max(blank_db) - 1
    start_hd = next(x for x in range(max(blank_c4), w) if ca_c4[x] > 0)
    end_hd = max(x for x in range(w) if ca_c4[x] > 0)
    if not (start_hd > split_x and end_hd < w):
        raise ValueError(f"{filename}: unexpected glyph bounds ({split_x}, {start_hd}, {end_hd})")

    out_px = bytearray(px_db)
    bg_px = px_db[0:2]
    for y in range(h):
        for x in range(split_x, w):
            o = (y * w + x) * 2
            out_px[o:o + 2] = bg_px
        for x in range(start_hd, end_hd + 1):
            o = (y * w + x) * 2
            out_px[o:o + 2] = px_c4[o:o + 2]

    enc = ldec_encode(bytes(out_px))
    rt_dec, rt_end = ldec_decode(enc)
    if rt_dec != bytes(out_px) or rt_end != len(enc):
        raise RuntimeError(f"{filename}: LDEC round-trip failed")
    if len(enc) > sz_dc:
        raise ValueError(f"{filename}: encoded XAVC HS HD ({len(enc)} B) exceeds slot 0x24dc ({sz_dc} B)")

    out = bytearray(raw)
    struct.pack_into("<I", out, pos_dc + 12, len(enc))
    data_start = pos_dc + 4 + off_dc
    out[data_start:data_start + len(enc)] = enc
    out[data_start + len(enc):data_start + sz_dc] = bytes(sz_dc - len(enc))
    res = bytes(out)

    ver_sz = struct.unpack_from("<I", res, pos_dc + 12)[0]
    ver_dec, ver_p = ldec_decode(res[data_start:data_start + ver_sz])
    if ver_dec != bytes(out_px) or ver_p != ver_sz or len(res) != len(raw):
        raise RuntimeError(f"{filename}: post-patch verification failed")

    return res, {
        "file": filename,
        "input_sha256": sha(raw),
        "output_sha256": sha(res),
        "bytes": len(res),
        "icon_id": "0x020024dc",
        "orig_blob_bytes": sz_dc,
        "new_blob_bytes": len(enc),
        "ldec_roundtrip_exact": True,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Patch image_01_{23,32}_IPSX.uxc in-place with a synthesized 'XAVC HS HD' playback badge (0x020024DC)."
    )
    parser.add_argument("--input-dir", required=True, type=Path, help="Directory containing image_01_{23,32}_IPSX.uxc")
    parser.add_argument("--output-dir", required=True, type=Path, help="Output directory")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    rows = []
    for name in ("image_01_23_IPSX.uxc", "image_01_32_IPSX.uxc"):
        src = args.input_dir / name
        if not src.exists():
            continue
        raw = src.read_bytes()
        out, row = patch_image_uxc_hs_hd(raw, name)
        (args.output_dir / name).write_bytes(out)
        rows.append(row)
    if not rows:
        parser.error("No image_01_23_IPSX.uxc or image_01_32_IPSX.uxc found in --input-dir")
    if args.report:
        args.report.write_text(json.dumps({"count": len(rows), "files": rows}, ensure_ascii=False, indent=2) + "\n", "utf-8")
    print(json.dumps({"count": len(rows), "files": rows}, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
