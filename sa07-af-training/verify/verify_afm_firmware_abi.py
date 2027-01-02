#!/usr/bin/env python3
"""Independent ILCE-7M4 Ver 6.02 libaf.so Firmware AFM1 v1 ABI Validator.

Mirrors every byte-level check in:
  - native/sa07-ai-subject-recognition/include/af_abi.h
  - native/sa07-ai-subject-recognition/src/af_core.c

Pure Python standard library (zero third-party dependencies).
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys
import zlib
from pathlib import Path
from typing import Any

AFM_MAGIC = 0x314D4641  # "AFM1"
AFM_VERSION = 1
AFM_HW_PROFILE_A7IV = 0x0704
AFM_HEADER_SIZE = 256
AFM_MAX_FILE_SIZE = 1572864  # 1.5 MiB
AFM_FLAG_HAS_ICON = 1 << 0
AFM_FLAG_HAS_I18N = 1 << 1
AFM_FLAG_HAS_EXT = 1 << 2
AFM_FLAG_PREFER_STOCK_ICON = 1 << 3
AFM_FLAG_VALID_MASK = 0x000F

SLOT_TARGETS: dict[int, list[tuple[int, int, str]]] = {
    1: [(0, 460032, "bed_dic1.bin"), (1, 78828, "bed_dic2.bin")],
    2: [(2, 72988, "pdn_dic.bin")],
    3: [
        (3, 103316, "fdn_front_dict.bin"),
        (4, 103316, "fdn_side_dict.bin"),
        (2, 72988, "pdn_dic.bin"),
    ],
    4: [
        (5, 460032, "aed2_dic1.bin"),
        (6, 568000, "aed2_dic2.bin"),
        (7, 580, "aed2_dica_s2f.bin"),
        (8, 580, "aed2_dicb_s2f.bin"),
    ],
}

AFMI_MAGIC = 0x494D4641
AFMI_CHUNK_SIZE = 2192
AFMI_PAYLOAD_BYTES = 2176

AFML_MAGIC = 0x4C4D4641
AFML_HDR_SIZE = 16
AFML_ENTRY_SIZE = 96
AFML_LANG_COUNT = 34
AFML_MAX_SIZE = AFML_HDR_SIZE + AFML_LANG_COUNT * AFML_ENTRY_SIZE

AFMX_MAGIC = 0x584D4641
AFMX_HDR_SIZE = 16
AFMX_MAX_PAYLOAD = 8192

SUBJECT_CLASS_NAMES = {
    0: "CUSTOM",
    1: "CAR_TRAIN",
    2: "AIRPLANE",
    3: "INSECT",
    4: "ANIMAL",
    5: "BIRD",
    6: "HUMAN",
    7: "VEHICLE",
    8: "MOTORSPORT",
    9: "OTHER",
}

STRICT_ASCII_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,58}\.[Aa][Ff][Mm]$")
BADGE_RE = re.compile(r"^[A-Za-z0-9+-]{0,3}$")


def crc32_ieee(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def validate_utf8_field(raw: bytes, allow_empty: bool, field_name: str, errors: list[str]) -> str:
    nul = raw.find(b"\x00")
    if nul < 0:
        errors.append(f"{field_name}: missing NUL terminator (rc=-2)")
        return ""
    if nul == 0 and not allow_empty:
        errors.append(f"{field_name}: empty string not allowed (rc=-3)")
        return ""
    prefix = raw[:nul]
    for b in prefix:
        if b < 0x20 or b == 0x7F:
            errors.append(f"{field_name}: forbidden control byte 0x{b:02X} (rc=-1)")
            break
    if any(b != 0 for b in raw[nul:]):
        errors.append(f"{field_name}: non-zero padding byte after NUL (rc=-4)")
    try:
        return prefix.decode("utf-8")
    except UnicodeDecodeError as exc:
        errors.append(f"{field_name}: invalid UTF-8 ({exc})")
        return ""


def validate_ascii_filename(filename: str) -> tuple[bool, str]:
    if len(filename) < 5 or len(filename) > 63:
        return False, f"filename length {len(filename)} not in [5, 63]"
    if ".." in filename:
        return False, "filename contains '..'"
    if not STRICT_ASCII_RE.match(filename):
        return False, "filename fails af_is_valid_ascii_afm_name (must match ^[A-Za-z0-9][A-Za-z0-9._-]{0,58}\\.afm$)"
    return True, "ok"


def verify_afm_file(path: Path, expect_slot: int | None = None, strict_filename: bool = True) -> dict[str, Any]:
    errors: list[str] = []
    warnings: list[str] = []
    info: dict[str, Any] = {"path": str(path), "filename": path.name}

    fn_ok, fn_msg = validate_ascii_filename(path.name)
    info["strict_filename_ok"] = fn_ok
    if strict_filename and not fn_ok:
        errors.append(f"filename: {fn_msg}")
    elif not fn_ok:
        warnings.append(f"filename: {fn_msg}")

    if not path.is_file():
        errors.append("file does not exist")
        return {"ok": False, "errors": errors, "warnings": warnings, "info": info}

    buf = path.read_bytes()
    actual_size = len(buf)
    info["actual_size"] = actual_size
    if actual_size < AFM_HEADER_SIZE or actual_size > AFM_MAX_FILE_SIZE:
        errors.append(f"actual file size {actual_size} out of bounds [{AFM_HEADER_SIZE}, {AFM_MAX_FILE_SIZE}]")
        return {"ok": False, "errors": errors, "warnings": warnings, "info": info}

    hdr = buf[:AFM_HEADER_SIZE]
    (
        magic,
        version,
        hw_profile,
        host_slot,
        section_count,
        flags,
        total_size,
        header_crc32,
        model_ver,
        subject_class,
        reserved_u8,
        build_time,
    ) = struct.unpack_from("<IHHBBHIIHBBI", hdr, 0x00)

    badge_raw = hdr[0x1C:0x20]
    default_name_raw = hdr[0x20:0x40]
    default_desc_raw = hdr[0x40:0x80]
    sections_raw = hdr[0x80:0xC0]
    icon_offset, icon_size, icon_crc32 = struct.unpack_from("<III", hdr, 0xC0)
    i18n_offset, i18n_size, i18n_crc32 = struct.unpack_from("<III", hdr, 0xCC)
    author_raw = hdr[0xD8:0xE8]
    ext_offset, ext_size, ext_crc32 = struct.unpack_from("<III", hdr, 0xE8)
    reserved_tail = hdr[0xF4:0x100]

    if magic != AFM_MAGIC:
        errors.append(f"magic 0x{magic:08X} != 0x{AFM_MAGIC:08X} (rc=-1)")
    if version != AFM_VERSION:
        errors.append(f"version {version} != {AFM_VERSION} (rc=-2)")
    if hw_profile != AFM_HW_PROFILE_A7IV:
        errors.append(f"hw_profile 0x{hw_profile:04X} != 0x{AFM_HW_PROFILE_A7IV:04X} (rc=-3)")
    if (flags & ~AFM_FLAG_VALID_MASK) != 0:
        errors.append(f"flags 0x{flags:04X} contains unsupported bits outside 0x000F (rc=-4)")
    if reserved_u8 != 0 or any(b != 0 for b in reserved_tail):
        errors.append("reserved_u8 or reserved[12] is non-zero (rc=-5)")
    if total_size < AFM_HEADER_SIZE or total_size > AFM_MAX_FILE_SIZE:
        errors.append(f"header total_size {total_size} out of bounds (rc=-6)")
    if total_size != actual_size:
        errors.append(f"header total_size {total_size} != actual_size {actual_size} (rc=-7)")

    badge = validate_utf8_field(badge_raw, True, "badge", errors)
    if badge and not BADGE_RE.match(badge):
        errors.append(f"badge '{badge}' has invalid chars outside [A-Za-z0-9+-] (rc=-8)")
    default_name = validate_utf8_field(default_name_raw, False, "default_name", errors)
    default_desc = validate_utf8_field(default_desc_raw, True, "default_desc", errors)
    author = validate_utf8_field(author_raw, True, "author", errors)

    calc_hdr_crc = crc32_ieee(hdr[:0x10] + hdr[0x14:])
    if calc_hdr_crc != header_crc32:
        errors.append(f"header_crc32 0x{header_crc32:08X} != computed 0x{calc_hdr_crc:08X} (rc=-11)")

    if expect_slot is not None and host_slot != expect_slot:
        errors.append(f"host_slot {host_slot} != expected {expect_slot}")

    exp_targets = SLOT_TARGETS.get(host_slot)
    if exp_targets is None:
        errors.append(f"invalid host_slot {host_slot} (rc=-12)")
        exp_targets = []
    elif section_count != len(exp_targets):
        errors.append(f"section_count {section_count} != expected {len(exp_targets)} for slot {host_slot} (rc=-13)")

    cur_off = AFM_HEADER_SIZE
    parsed_sections = []
    for i in range(4):
        tid, off, sz, scrc = struct.unpack_from("<IIII", sections_raw, i * 16)
        if i >= len(exp_targets):
            if (tid, off, sz, scrc) != (0, 0, 0, 0):
                errors.append(f"sections[{i}] unused entry is non-zero (rc=-14)")
            continue
        exp_tid, exp_sz, fname = exp_targets[i]
        if tid != exp_tid:
            errors.append(f"sections[{i}].target_id {tid} != expected {exp_tid} ({fname}) (rc=-15)")
        if sz != exp_sz:
            errors.append(f"sections[{i}].size {sz} != expected {exp_sz} ({fname}) (rc=-16)")
        if off != cur_off:
            errors.append(f"sections[{i}].offset 0x{off:X} != expected contiguous 0x{cur_off:X} (rc=-17)")
        if off + sz > total_size:
            errors.append(f"sections[{i}] extends beyond total_size (rc=-18)")
        else:
            calc_scrc = crc32_ieee(buf[off : off + sz])
            if calc_scrc != scrc:
                errors.append(
                    f"sections[{i}] ({fname}) crc32 0x{scrc:08X} != computed 0x{calc_scrc:08X} (rc=-20)"
                )
        parsed_sections.append({"index": i, "target_id": tid, "name": fname, "offset": off, "size": sz, "crc32": f"0x{scrc:08X}"})
        cur_off += sz

    # Optional AFMI
    if flags & AFM_FLAG_HAS_ICON:
        if icon_offset != cur_off or icon_size != AFMI_CHUNK_SIZE or cur_off + icon_size > total_size:
            errors.append(
                f"AFMI header fields invalid: off=0x{icon_offset:X} (exp 0x{cur_off:X}), size={icon_size} (exp {AFMI_CHUNK_SIZE}) (rc=-21)"
            )
        else:
            raw_ic = buf[icon_offset : icon_offset + icon_size]
            if crc32_ieee(raw_ic) != icon_crc32:
                errors.append("AFMI outer icon_crc32 mismatch (rc=-30)")
            ic_magic, ic_ver, ic_fmt, ic_w, ic_h, ic_pay, ic_crc = struct.unpack_from("<IBBBBII", raw_ic, 0)
            if (ic_magic, ic_ver, ic_fmt, ic_w, ic_h, ic_pay) != (AFMI_MAGIC, 1, 0, 70, 60, AFMI_PAYLOAD_BYTES):
                errors.append("AFMI inner header mismatch (rc=-31)")
            if any(b != 0 for b in raw_ic[0x884:AFMI_CHUNK_SIZE]):
                errors.append("AFMI pad[12] non-zero (rc=-31)")
            if crc32_ieee(raw_ic[:12] + raw_ic[16:]) != ic_crc:
                errors.append("AFMI inner crc32 mismatch (rc=-31)")
        cur_off += icon_size
    elif (icon_offset, icon_size, icon_crc32) != (0, 0, 0):
        errors.append("HAS_ICON=0 but icon header fields are non-zero (rc=-22)")

    # Optional AFML
    i18n_langs: list[int] = []
    if flags & AFM_FLAG_HAS_I18N:
        if (
            i18n_offset != cur_off
            or i18n_size < AFML_HDR_SIZE
            or i18n_size > AFML_MAX_SIZE
            or cur_off + i18n_size > total_size
        ):
            errors.append(f"AFML header fields invalid: off=0x{i18n_offset:X}, size={i18n_size} (rc=-23)")
        else:
            raw_il = buf[i18n_offset : i18n_offset + i18n_size]
            if crc32_ieee(raw_il) != i18n_crc32:
                errors.append("AFML outer i18n_crc32 mismatch (rc=-32)")
            il_magic, il_ver, il_cnt, il_res, il_crc = struct.unpack_from("<IHHII", raw_il, 0)
            if il_magic != AFML_MAGIC or il_ver != 1 or il_res != 0:
                errors.append("AFML inner header mismatch (rc=-33)")
            if il_cnt < 1 or il_cnt > AFML_LANG_COUNT or i18n_size != AFML_HDR_SIZE + il_cnt * AFML_ENTRY_SIZE:
                errors.append(f"AFML entry_count={il_cnt} incompatible with size={i18n_size} (rc=-33)")
            if crc32_ieee(raw_il[:12] + raw_il[16:]) != il_crc:
                errors.append("AFML inner crc32 mismatch (rc=-33)")
            prev_lid = -1
            for idx in range(min(il_cnt, (i18n_size - AFML_HDR_SIZE) // AFML_ENTRY_SIZE)):
                eoff = AFML_HDR_SIZE + idx * AFML_ENTRY_SIZE
                lid, eflags, eres = struct.unpack_from("<BBH", raw_il, eoff)
                if lid >= AFML_LANG_COUNT or lid <= prev_lid or eflags != 0 or eres != 0:
                    errors.append(f"AFML entry[{idx}] invalid lang_id={lid} (prev={prev_lid}) or non-zero flags/res (rc=-33)")
                prev_lid = lid
                i18n_langs.append(lid)
                validate_utf8_field(raw_il[eoff + 4 : eoff + 32], True, f"AFML[{lid}].name", errors)
                validate_utf8_field(raw_il[eoff + 32 : eoff + 96], True, f"AFML[{lid}].desc", errors)
        cur_off += i18n_size
    elif (i18n_offset, i18n_size, i18n_crc32) != (0, 0, 0):
        errors.append("HAS_I18N=0 but i18n header fields are non-zero (rc=-24)")

    # Optional AFMX
    tlv_types: list[int] = []
    if flags & AFM_FLAG_HAS_EXT:
        if (
            ext_offset != cur_off
            or ext_size < AFMX_HDR_SIZE
            or ext_size > AFMX_HDR_SIZE + AFMX_MAX_PAYLOAD
            or cur_off + ext_size > total_size
        ):
            errors.append(f"AFMX header fields invalid: off=0x{ext_offset:X}, size={ext_size} (rc=-25)")
        else:
            raw_ex = buf[ext_offset : ext_offset + ext_size]
            if crc32_ieee(raw_ex) != ext_crc32:
                errors.append("AFMX outer ext_crc32 mismatch (rc=-34)")
            ex_magic, ex_ver, ex_cnt, ex_pay, ex_crc = struct.unpack_from("<IHHII", raw_ex, 0)
            if ex_magic != AFMX_MAGIC or ex_ver != 1 or ex_pay > AFMX_MAX_PAYLOAD or ext_size != AFMX_HDR_SIZE + ex_pay:
                errors.append("AFMX inner header mismatch (rc=-35)")
            if crc32_ieee(raw_ex[:12] + raw_ex[16:]) != ex_crc:
                errors.append("AFMX inner crc32 mismatch (rc=-35)")
            pos = AFMX_HDR_SIZE
            for ti in range(ex_cnt):
                if pos + 4 > ext_size:
                    errors.append(f"AFMX TLV[{ti}] truncated header (rc=-35)")
                    break
                ttype, tlen = struct.unpack_from("<HH", raw_ex, pos)
                pos += 4
                pad = (4 - (tlen & 3)) & 3
                if pos + tlen + pad > ext_size:
                    errors.append(f"AFMX TLV[{ti}] truncated payload (rc=-35)")
                    break
                if any(b != 0 for b in raw_ex[pos + tlen : pos + tlen + pad]):
                    errors.append(f"AFMX TLV[{ti}] non-zero alignment pad bytes (rc=-35)")
                tlv_types.append(ttype)
                pos += tlen + pad
            if pos != ext_size:
                errors.append(f"AFMX trailing unparsed bytes: pos={pos} != size={ext_size} (rc=-35)")
        cur_off += ext_size
    elif (ext_offset, ext_size, ext_crc32) != (0, 0, 0):
        errors.append("HAS_EXT=0 but ext header fields are non-zero (rc=-26)")

    if cur_off != total_size:
        errors.append(f"contiguous layout end 0x{cur_off:X} != total_size 0x{total_size:X} (rc=-19)")

    # Firmware UI icon precedence trap check (af_core.c lines 1348 vs 3172/3223)
    if (flags & AFM_FLAG_HAS_ICON) and (flags & AFM_FLAG_PREFER_STOCK_ICON) and (1 <= subject_class <= 8):
        warnings.append(
            "UI ICON MISMATCH TRAP: both HAS_ICON (AFMI) and PREFER_STOCK_ICON are set for "
            f"subject_class={subject_class} ({SUBJECT_CLASS_NAMES.get(subject_class, '?')}); "
            "libaf.so will show AFMI in Subject Detection list but stock icon in Fn/OSD!"
        )

    info.update(
        {
            "host_slot": host_slot,
            "section_count": section_count,
            "flags": f"0x{flags:04X}",
            "model_ver": f"0x{model_ver:04X}",
            "subject_class": subject_class,
            "subject_class_name": SUBJECT_CLASS_NAMES.get(subject_class, "UNKNOWN"),
            "badge": badge,
            "default_name": default_name,
            "default_desc": default_desc,
            "author": author,
            "header_crc32": f"0x{header_crc32:08X}",
            "sections": parsed_sections,
            "i18n_lang_count": len(i18n_langs),
            "tlv_types": [f"0x{t:04X}" for t in tlv_types],
            "fat12_16k_clusters": (actual_size + 16383) // 16384,
        }
    )

    return {"ok": len(errors) == 0, "errors": errors, "warnings": warnings, "info": info}


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify .afm files against ILCE-7M4 6.02 libaf.so C ABI.")
    ap.add_argument("files", nargs="+", type=Path, help=".afm files to verify")
    ap.add_argument("--expect-slot", type=int, default=4, help="Expected host_slot (default: 4=AED2, -1=any)")
    ap.add_argument("--no-strict-filename", action="store_true", help="Downgrade filename checks to warnings")
    ap.add_argument("--json", action="store_true", help="Emit JSON report")
    args = ap.parse_args()

    expect_slot = None if args.expect_slot < 0 else args.expect_slot
    results = [verify_afm_file(p, expect_slot=expect_slot, strict_filename=not args.no_strict_filename) for p in args.files]
    all_ok = all(r["ok"] for r in results)

    if args.json:
        print(json.dumps({"all_ok": all_ok, "results": results}, indent=2, ensure_ascii=False))
    else:
        for r in results:
            status = "PASS" if r["ok"] else "FAIL"
            inf = r["info"]
            print(
                f"[{status}] {inf['filename']} size={inf.get('actual_size')} "
                f"slot={inf.get('host_slot')} class={inf.get('subject_class_name')} "
                f"flags={inf.get('flags')} name={inf.get('default_name')!r}"
            )
            for w in r["warnings"]:
                print(f"  WARN: {w}")
            for e in r["errors"]:
                print(f"  ERR : {e}")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
