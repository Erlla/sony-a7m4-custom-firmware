"""Build pure firmware-branch OpenGate + 3.5K/3.2K 100p/S35 4K 3:2 + 4K60 FF + Custom Log libmpr.so from locally supplied base libmpr.so.

Compiles og_mpr_branch.S and libmpr_gyro_100p.c into PHDR[15] (va=0x642000), places zero-init
og_mpr_state in PHDR[16] .bss tail (va=0x650200..0x650240), installs 34 single-instruction B/BL
hooks (H0..H33: OpenGate/3.5K muxing & playback, H17..H20 4K FF H.264 140M/50M validation,
H21 MR FIFO slot reclamation, H22..H23 Custom Log CaptureGammaEquation NRT & RTMD KLV tagging
for ARRI LogC3 / RED Log3G10 / V-Log / F-Log2 / F-Log2 C, H24..H29 3.2K 100p & S35 4K 3:2
HEVC/NRT/MP4/playback hooks, H30..H33 3.2K 100p LMB Gyro/RTMD half-slot splitter), enables
VideoParamComb==8 (HEVC FHD 4:2:2 10-bit LongGOP) across M1..M8 bitmasks, patches NRT aspectRatio
enum 3 to "3:2" (M10), optionally applies M9_MediaRateInhBypass (enabled by default; disable with
--no-bypass-media-speed-check), and applies deterministic zero-VA-shift ELF compaction removing
orphaned dead PH[10] (VA 0x4b0000..0x505aa0, -393,216 B Flash / -350,880 B runtime VM; disable
with --no-compact) while leaving all stock .rodata g_videoParamComb untouched.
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
SRC = HERE / "og_mpr_branch.S"
SRC_GYRO = HERE / "libmpr_gyro_100p.c"

RX_SEG_VA = 0x640000
RX_CODE_VA = 0x642000
RW_SEG_VA = 0x650000
OG_STATE_VA = 0x650200
OG_STATE_BYTES = 0x40
NEW_RW_MEMSZ = OG_STATE_VA - RW_SEG_VA + OG_STATE_BYTES  # 0x240

BINDINGS = {
    "og_mpr_state": OG_STATE_VA,
    "r326_api_gate": 0x641338,
    "enc_open_1_ret": 0xD2B84,
    "enc_open_2_ret": 0xD2E64,
    "clip_info_ret": 0xD6884,
    "elst_ret": 0x11F4E4,
    "mp4size_avc_ret": 0x222B74,
    "mp4size_hevc_ret": 0x222BE4,
    "stsd_valid": 0x2241C8,
    "stsd_cmp_ret": 0x22415C,
    "prof_avc_ret": 0x22572C,
    "prof_hevc2_ret": 0x225B68,
    "prof_hevc1_ret": 0x225BAC,
    "prof_pas_valid": 0x225D94,
    "prof_pas_cmp_ret": 0x225D70,
    "pb_2048_cont": 0x10CD6C,
    "pb_4k_fps_switch": 0x10CE5C,
    "pb_unknown_ret0": 0x10CD14,
    "comb8_res_ret": 0xD22B8,
    "mpf_hevc_tbl": 0x2D6670,
    "mpf_pql_loop": 0x119868,
    "vct_enum_ret": 0x250520,
    "vct_enum_stock": 0x250548,
    "vct_str_ctor": 0x245568,
    "vct_str_ret": 0x2467CC,
    "vct_str_stock": 0x2466EC,
    "r357_match_codec_body": 0x569990,
    "r357_match_info_body": 0x569AD4,
    "ff_apply_hit": 0x514810,
    "ff_apply_miss": 0x5147BC,
    "ff_observe_hit": 0x56992C,
    "ff_observe_miss": 0x5698D8,
    "ff_info_4912_ok": 0x4912C4,
    "ff_info_4912_miss": 0x491234,
    "ff_info_6011_ok": 0x601188,
    "ff_info_6011_miss": 0x6010E4,
    # H21: MR native_result entries[16] FIFO reclamation bindings
    "mr_state_base": 0x580000,
    "mr_entries_sym": 0x580010,
    "mr_alloc_normal": 0x5110E0,
    "mr_alloc_zero_and_init": 0x511114,
    "mr_alloc_drop": 0x5111A8,
    # H22/H23: Custom Log (ARRI/RED/V-Log/F-Log2/F-Log2 C) CaptureGammaEquation NRT + RTMD KLV bindings
    "nrt_gamma_ret": 0x107F68,
    "klv_gamma_ul_conv": 0x198BE8,
    # H24..H29: 3.2K 100p (3200x1792) & S35 4K 3:2 HEVC level/NRT/MP4/playback bindings
    "hevc_level_stock_ret": 0x2228B4,
    "hevc_level_4k_switch": 0x222924,
    "hevc_level_50_ret": 0x222944,
    "hevc_level_51_ret": 0x222968,
    "hevc_level_52_ret": 0x222960,
    "cmp_res_4k_ret": 0x182F34,
    "mp4_packed_stock_ret": 0x224F9C,
    "mp4_packed_hit_ret": 0x224F78,
    "pb_key_w_stock_ret": 0x245864,
    "pb_key_w_4k_ret": 0x245874,
    "pb_key_h_stock_ret": 0x24588C,
    "pb_key_h_4k_ret": 0x2458E4,
    # H30..H33: 3.2K 100p LMB Gyro/RTMD 50 Hz -> 100 fps half-slot splitter bindings
    "mpr_lmb_peek_head": 0x0FD7DC,
    "mpr_lmb_peek_next": 0x0FD86C,
    "mpr_lmb_pop_head": 0x0FD968,
    "mpr_ret_109cd8": 0x109CD8,
    "mpr_ret_1093e4": 0x1093E4,
    "mpr_ret_109408": 0x109408,
    "mpr_ret_10a928": 0x10A928,
    "mpr_skip_pop_10a92c": 0x10A92C,
}

HOOKS = [
    ("H0_api_gate",      0x512CD0, "og_mpr_api_gate",          bytes.fromhex("9ab90414")),
    ("H1_enc_open_1",    0x0D2B74, "og_mpr_hook_enc_open_1",   bytes.fromhex("600b4079")),
    ("H2_enc_open_2",    0x0D2E54, "og_mpr_hook_enc_open_2",   bytes.fromhex("600b4079")),
    ("H3_clip_info",     0x0D6874, "og_mpr_hook_clip_info",    bytes.fromhex("010c4079")),
    ("H4_elst",          0x11F4E0, "og_mpr_hook_elst",         bytes.fromhex("2090801a")),
    ("H5_mp4size_avc",   0x222B90, "og_mpr_hook_mp4size_avc",  bytes.fromhex("060e8152")),
    ("H6_mp4size_hevc",  0x222BDC, "og_mpr_hook_mp4size_hevc", bytes.fromhex("060e8152")),
    ("H7_stsd_width",    0x224158, "og_mpr_hook_stsd_width",   bytes.fromhex("1f003c71")),
    ("H8_prof_avc",      0x225728, "og_mpr_hook_prof_avc",     bytes.fromhex("23544079")),
    ("H9_prof_hevc2",    0x225B64, "og_mpr_hook_prof_hevc2",   bytes.fromhex("20544079")),
    ("H10_prof_hevc1",   0x225BA8, "og_mpr_hook_prof_hevc1",   bytes.fromhex("20544079")),
    ("H11_prof_pas",     0x225D6C, "og_mpr_hook_prof_pas",     bytes.fromhex("3f003c71")),
    ("H12_pb_3504",      0x10CD68, "og_mpr_hook_pb_3504",      bytes.fromhex("61fdff54")),
    ("H13_comb8_res",    0x0D22B4, "og_mpr_hook_comb8_res",    bytes.fromhex("13487338")),
    ("H14_mpf_pql_hevc", 0x11985C, "og_mpr_hook_mpf_pql_hevc", bytes.fromhex("e00d00b0")),
    ("H15_vct_enum",     0x250544, "og_mpr_hook_vct_enum",     bytes.fromhex("607a4079")),
    ("H16_vct_str",      0x2466E8, "og_mpr_hook_vct_str",      bytes.fromhex("017d00a9")),
    ("H17_ff_apply",     0x514730, "og_mpr_hook_ff_apply",     bytes.fromhex("0d550114")),
    ("H18_ff_observe",   0x56984C, "og_mpr_hook_ff_observe",   bytes.fromhex("cb000014")),
    ("H19_ff_info_4912", 0x4912A0, "og_mpr_hook_ff_info_4912", bytes.fromhex("3b620314")),
    ("H20_ff_info_6011", 0x601150, "og_mpr_hook_ff_info_6011", bytes.fromhex("94a2fd17")),
    ("H21_mr_alloc",     0x5110D8, "og_mpr_hook_mr_alloc",     bytes.fromhex("1f430071")),
    ("H22_nrt_gamma",      0x107F64, "og_mpr_hook_nrt_gamma",   bytes.fromhex("e01e0053"), "B"),
    ("H23_klv_gamma",      0x19DF24, "og_mpr_hook_klv_gamma",   bytes.fromhex("31ebff97"), "BL"),
    ("H24_hevc_level",     0x2228B0, "og_mpr_hook_hevc_level",  bytes.fromhex("021c8252"), "B"),
    ("H25_nrt_layout",     0x1181D8, "og_mpr_hook_nrt_layout",  bytes.fromhex("607e0079"), "BL"),
    ("H26_cmp_res_4k",     0x182F30, "og_mpr_hook_cmp_res_4k",  bytes.fromhex("3fc02171"), "B"),
    ("H27_mp4_packed",     0x224F98, "og_mpr_hook_mp4_packed",  bytes.fromhex("01c08352"), "B"),
    ("H28_pb_key_w",       0x245860, "og_mpr_hook_pb_key_w",    bytes.fromhex("01c08352"), "B"),
    ("H29_pb_key_h",       0x245888, "og_mpr_hook_pb_key_h",    bytes.fromhex("021c8252"), "B"),
    ("H30_lmb_fps_gate",   0x109CD0, "mpr_hook_lmb_fps_gate",   bytes.fromhex("1ff00071"), "B"),
    ("H31_lmb_sync_vfc",   0x1093E0, "mpr_hook_lmb_sync_vfc",   bytes.fromhex("63c20191"), "B"),
    ("H32_lmb_fetch_100p", 0x109404, "mpr_hook_fetch_lmb_100p", bytes.fromhex("5f1c0071"), "B"),
    ("H33_lmb_pop_100p",   0x10A924, "mpr_hook_lmb_pop_100p",   bytes.fromhex("40d30191"), "B"),
]

# Enable VideoParamComb==8 (HEVC FHD 4:2:2 10-bit LongGOP, bit 8 = 0x0100) in all 8 bitmask getters
COMB8_MASK_PATCHES = [
    ("M1_GetVideoCodec",    0x0D213C, bytes.fromhex("021e84d2"), bytes.fromhex("023e84d2"), "HEVC mask 0x20f0 -> 0x21f0 (+comb 8)"),
    ("M2_GetGopStructure",  0x0D21EC, bytes.fromhex("e21f85d2"), bytes.fromhex("e23f85d2"), "LongGOP mask 0x28ff -> 0x29ff (+comb 8)"),
    ("M3_GetVideoAspect",   0x0D2360, bytes.fromhex("e0df85d2"), bytes.fromhex("e0ff85d2"), "16:9 mask 0x2eff -> 0x2fff (+comb 8)"),
    ("M4_GetColorFormat",   0x0D2424, bytes.fromhex("80d186d2"), bytes.fromhex("80f186d2"), "4:2:2 mask 0x368c -> 0x378c (+comb 8)"),
    ("M5_GetVideoBitDepth", 0x0D24E8, bytes.fromhex("80df86d2"), bytes.fromhex("80ff86d2"), "10-bit mask 0x36fc -> 0x37fc (+comb 8)"),
    ("M6_GetChromaFormat",  0x0D27EC, bytes.fromhex("81d186d2"), bytes.fromhex("81f186d2"), "4:2:2 mask 0x368c -> 0x378c (+comb 8)"),
    ("M7_GetVideoBitLen",   0x0D28B8, bytes.fromhex("80df86d2"), bytes.fromhex("80ff86d2"), "10-bit mask 0x36fc -> 0x37fc (+comb 8)"),
    ("M8_NrtHevcHighTier",  0x117FC8, bytes.fromhex("021684d2"), bytes.fromhex("023684d2"), "NRT HEVC High Tier mask 0x20b0 -> 0x21b0 (+comb 8 4:2:2 HT)"),
    ("M10_NrtAspect32",     0x2DDACC, b"512:389\x00",            b"3:2\x00\x00\x00\x00\x00", "NRT aspectRatio enum 3 rodata: \"512:389\" -> \"3:2\""),
]

MEDIA_RATE_BYPASS_PATCH = (
    "M9_MediaRateInhBypass",
    0x105B5C,
    bytes.fromhex("bf160071"),
    bytes.fromhex("13000014"),
    "RateCheck::GetMediaTransferRateInh: cmp w21,#5 -> b #0x105ba8 (all formats card speed OK)",
)


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def branch(pc: int, target: int, call: bool = False) -> bytes:
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 27) <= delta < (1 << 27), (hex(pc), hex(target))
    return struct.pack("<I", (0x94000000 if call else 0x14000000) | ((delta // 4) & 0x3FFFFFF))


def v2o(elf: ELFFile, va: int, size: int = 4) -> int:
    for seg in elf.iter_segments():
        if seg["p_type"] == "PT_LOAD" and seg["p_vaddr"] <= va and va + size <= seg["p_vaddr"] + seg["p_filesz"]:
            return seg["p_offset"] + (va - seg["p_vaddr"])
    raise KeyError(f"VA {va:#x} not in any PT_LOAD file range")


def validate_layout(raw: bytes) -> list[dict]:
    elf = ELFFile(io.BytesIO(raw))
    loads = [s for s in elf.iter_segments() if s["p_type"] == "PT_LOAD"]
    end_va = 0
    end_off = 0
    out = []
    for s in loads:
        lo = s["p_vaddr"] & ~0xFFF
        hi = (s["p_vaddr"] + s["p_memsz"] + 0xFFF) & ~0xFFF
        assert s["p_filesz"] <= s["p_memsz"] and s["p_offset"] + s["p_filesz"] <= len(raw)
        assert (s["p_vaddr"] - s["p_offset"]) % s["p_align"] == 0
        assert lo >= end_va, ("overlapping/out-of-order PT_LOAD VA", hex(lo), hex(end_va))
        assert s["p_offset"] >= end_off, ("overlapping/out-of-order PT_LOAD offset", hex(s["p_offset"]), hex(end_off))
        end_va = hi
        end_off = s["p_offset"] + s["p_filesz"]
        out.append(dict(va=hex(s["p_vaddr"]), off=hex(s["p_offset"]),
                        filesz=hex(s["p_filesz"]), memsz=hex(s["p_memsz"]), flags=s["p_flags"]))
    return out


def _sign_extend(val: int, bits: int) -> int:
    return val - (1 << bits) if (val & (1 << (bits - 1))) else val


def _scan_arm64_refs_in_range(
    raw: bytes,
    regions: list[tuple[str, int, int, int]],
    dead_lo: int,
    dead_hi: int,
) -> list[tuple[str, str, str, str]]:
    """Exhaustively decode every 32-bit AArch64 instruction across `regions` and
    return any PC-relative reference (B/BL/B.cond/CBZ/CBNZ/TBZ/TBNZ/LDR_lit/ADR/ADRP)
    targeting [dead_lo, dead_hi) (or ADRP page overlapping [dead_lo, dead_hi))."""
    hits = []
    dead_page_lo = dead_lo & ~0xFFF
    dead_page_hi = (dead_hi + 0xFFF) & ~0xFFF
    for name, base_va, base_off, length in regions:
        assert length % 4 == 0, (name, hex(length))
        words = struct.unpack_from(f"<{length // 4}I", raw, base_off)
        for i, insn in enumerate(words):
            pc = base_va + i * 4
            if (insn & 0x7C000000) == 0x14000000:
                tgt = pc + _sign_extend(insn & 0x03FFFFFF, 26) * 4
                if dead_lo <= tgt < dead_hi:
                    hits.append((name, hex(pc), "B/BL", hex(tgt)))
            elif (insn & 0xFF000010) == 0x54000000:
                tgt = pc + _sign_extend((insn >> 5) & 0x7FFFF, 19) * 4
                if dead_lo <= tgt < dead_hi:
                    hits.append((name, hex(pc), "B.cond", hex(tgt)))
            elif (insn & 0x7E000000) == 0x34000000:
                tgt = pc + _sign_extend((insn >> 5) & 0x7FFFF, 19) * 4
                if dead_lo <= tgt < dead_hi:
                    hits.append((name, hex(pc), "CBZ/CBNZ", hex(tgt)))
            elif (insn & 0x7E000000) == 0x36000000:
                tgt = pc + _sign_extend((insn >> 5) & 0x3FFF, 14) * 4
                if dead_lo <= tgt < dead_hi:
                    hits.append((name, hex(pc), "TBZ/TBNZ", hex(tgt)))
            elif (insn & 0x3B000000) == 0x18000000:
                tgt = pc + _sign_extend((insn >> 5) & 0x7FFFF, 19) * 4
                if dead_lo <= tgt < dead_hi:
                    hits.append((name, hex(pc), "LDR_lit", hex(tgt)))
            elif (insn & 0x1F000000) == 0x10000000:
                imm21 = _sign_extend((((insn >> 5) & 0x7FFFF) << 2) | ((insn >> 29) & 0x3), 21)
                if insn & 0x80000000:
                    page = (pc & ~0xFFF) + (imm21 << 12)
                    if dead_page_lo <= page < dead_page_hi:
                        hits.append((name, hex(pc), "ADRP", hex(page)))
                else:
                    tgt = pc + imm21
                    if dead_lo <= tgt < dead_hi:
                        hits.append((name, hex(pc), "ADR", hex(tgt)))
    return hits


def compact_libmpr_dead_ph10(pre_bytes: bytes) -> tuple[bytes, dict]:
    """Deterministic zero-VA-shift ELF compaction for libmpr.so.

    Deletes orphaned dead PH[10] (off 0x3a0000..0x3f5aa0, trailing zero gap
    0x3f5aa0..0x400000, VA 0x4b0000..0x505aa0), shifting PH[11..16], PT_PHDR,
    e_phoff, e_shoff, and SHDRs with sh_offset >= 0x400000 down by exact
    p_align multiple 0x60000 (393,216 B = 384 KiB Flash, 350,880 B VM).
    Preserves 100% of VAs, PH[7], PH[14], r326_api_gate, and all hooks.
    """
    DEAD_OFF_LO = 0x3A0000
    DEAD_OFF_HI = 0x400000
    DEAD_VA_LO = 0x4B0000
    DEAD_VA_HI = 0x510000
    DEAD_FSZ = 0x55AA0
    SHIFT = DEAD_OFF_HI - DEAD_OFF_LO  # 0x60000 = 393,216 B

    ef = ELFFile(io.BytesIO(pre_bytes))
    hdr = ef.header
    e_phoff = hdr["e_phoff"]
    e_phentsize = hdr["e_phentsize"]
    e_phnum = hdr["e_phnum"]
    e_shoff = hdr["e_shoff"]
    e_shentsize = hdr["e_shentsize"]
    e_shnum = hdr["e_shnum"]
    assert e_phoff == 0x490000 and e_phentsize == 56 and e_phnum == 17, hdr
    assert e_shoff == 0x4913E0 and e_shentsize == 64 and e_shnum == 27, hdr

    segs = list(ef.iter_segments())
    ph0 = segs[0]
    assert ph0["p_type"] == "PT_PHDR" and ph0["p_offset"] == e_phoff and ph0["p_vaddr"] == 0x640000
    assert ph0["p_filesz"] == ph0["p_memsz"] == e_phnum * e_phentsize

    ph10 = segs[10]
    assert (
        ph10["p_type"] == "PT_LOAD"
        and ph10["p_flags"] == 4
        and ph10["p_offset"] == DEAD_OFF_LO
        and ph10["p_vaddr"] == DEAD_VA_LO
        and ph10["p_paddr"] == DEAD_VA_LO
        and ph10["p_filesz"] == DEAD_FSZ
        and ph10["p_memsz"] == DEAD_FSZ
        and ph10["p_align"] == 0x10000
    ), dict(ph10.header)
    assert not any(pre_bytes[DEAD_OFF_LO + DEAD_FSZ:DEAD_OFF_HI]), "Non-zero bytes in PH[10] trailing gap"
    assert segs[11]["p_type"] == "PT_LOAD" and segs[11]["p_offset"] == DEAD_OFF_HI and segs[11]["p_vaddr"] == DEAD_VA_HI

    assert segs[7]["p_vaddr"] == 0x480000 and segs[7]["p_filesz"] == 0 and segs[7]["p_memsz"] == 0x1000
    assert segs[8]["p_vaddr"] == 0x490000 and pre_bytes[0x381D58:0x381D5C] == bytes.fromhex("aa3c0614")
    assert segs[14]["p_vaddr"] == 0x620000 and segs[14]["p_filesz"] == segs[14]["p_memsz"] == 0x1090
    assert segs[15]["p_vaddr"] == 0x640000 and segs[15]["p_filesz"] > 0x2000

    dyn_seg = next(s for s in segs if s["p_type"] == "PT_DYNAMIC")
    dyn_tags_before = [(t.entry.d_tag, t.entry.d_val) for t in dyn_seg.iter_tags()]
    for tag, val in dyn_tags_before:
        if tag in ("DT_GNU_HASH", "DT_HASH", "DT_SYMTAB", "DT_STRTAB", "DT_VERSYM", "DT_VERNEED",
                   "DT_RELA", "DT_JMPREL", "DT_PLTGOT", "DT_INIT", "DT_FINI", "DT_INIT_ARRAY", "DT_FINI_ARRAY"):
            assert not (DEAD_VA_LO <= val < DEAD_VA_HI), f"PT_DYNAMIC {tag}={val:#x} inside dead PH[10]"
    assert dict(dyn_tags_before)["DT_GNU_HASH"] == 0x514C70
    assert dict(dyn_tags_before)["DT_SYMTAB"] == 0x51B3E0
    assert dict(dyn_tags_before)["DT_STRTAB"] == 0x532120
    assert dict(dyn_tags_before)["DT_VERSYM"] == 0x567250

    dynsym = ef.get_section_by_name(".dynsym")
    for sym in dynsym.iter_symbols():
        assert not (DEAD_VA_LO <= sym["st_value"] < DEAD_VA_HI), (sym.name, hex(sym["st_value"]))
    for rname in (".rela.dyn", ".rela.plt"):
        for rel in ef.get_section_by_name(rname).iter_relocations():
            assert not (DEAD_VA_LO <= rel["r_offset"] < DEAD_VA_HI), (rname, hex(rel["r_offset"]))
            assert not (DEAD_VA_LO <= rel["r_addend"] < DEAD_VA_HI), (rname, hex(rel["r_addend"]))

    for idx, sec in enumerate(ef.iter_sections()):
        if sec["sh_type"] == "SHT_NOBITS":
            continue
        so, ss = sec["sh_offset"], sec["sh_size"]
        assert not (so < DEAD_OFF_HI and so + ss > DEAD_OFF_LO), (idx, sec.name, hex(so), hex(ss))

    code_regions = [
        ("PH[1].code", 0x7B048, 0x7B048, 0x2D1560 - 0x7B048),
        ("PH[6]", segs[6]["p_vaddr"], segs[6]["p_offset"], segs[6]["p_filesz"]),
        ("PH[8]", segs[8]["p_vaddr"], segs[8]["p_offset"], segs[8]["p_filesz"]),
        ("PH[11].pre", 0x510000, segs[11]["p_offset"], 0x4C70),
        ("PH[11].post", 0x5690C0, segs[11]["p_offset"] + 0x590C0, segs[11]["p_filesz"] - 0x590C0),
        ("PH[13]", segs[13]["p_vaddr"], segs[13]["p_offset"], segs[13]["p_filesz"]),
        ("PH[14]", segs[14]["p_vaddr"] + 0x1000, segs[14]["p_offset"] + 0x1000, segs[14]["p_filesz"] - 0x1000),
        ("PH[15].r326", 0x641000, segs[15]["p_offset"] + 0x1000, 0x3E0),
        ("PH[15].og_mpr", 0x642000, segs[15]["p_offset"] + 0x2000, segs[15]["p_filesz"] - 0x2000),
    ]
    code_hits = _scan_arm64_refs_in_range(pre_bytes, code_regions, DEAD_VA_LO, DEAD_VA_HI)
    assert not code_hits, f"ARM64 code references dead PH[10]: {code_hits[:10]}"

    out = bytearray(pre_bytes[:DEAD_OFF_LO] + pre_bytes[DEAD_OFF_HI:])
    assert len(out) == len(pre_bytes) - SHIFT

    new_phoff = e_phoff - SHIFT
    new_phnum = e_phnum - 1
    new_shoff = e_shoff - SHIFT
    struct.pack_into("<Q", out, 0x20, new_phoff)
    struct.pack_into("<Q", out, 0x28, new_shoff)
    struct.pack_into("<H", out, 0x38, new_phnum)

    new_phdr_blob = bytearray()
    for i in range(e_phnum):
        if i == 10:
            continue
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            "<IIQQQQQQ", pre_bytes, e_phoff + i * e_phentsize
        )
        if p_offset >= DEAD_OFF_LO:
            assert p_offset >= DEAD_OFF_HI, (i, hex(p_offset))
            p_offset -= SHIFT
        if p_type == 6:  # PT_PHDR
            p_filesz = new_phnum * e_phentsize
            p_memsz = new_phnum * e_phentsize
        new_phdr_blob.extend(struct.pack("<IIQQQQQQ", p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align))
    assert len(new_phdr_blob) == new_phnum * e_phentsize
    out[new_phoff:new_phoff + len(new_phdr_blob)] = new_phdr_blob
    out[new_phoff + len(new_phdr_blob):new_phoff + e_phnum * e_phentsize] = bytes(e_phentsize)

    for i in range(e_shnum):
        at = new_shoff + i * e_shentsize
        sh_offset = struct.unpack_from("<Q", out, at + 24)[0]
        if sh_offset >= DEAD_OFF_LO:
            assert sh_offset >= DEAD_OFF_HI, (i, hex(sh_offset))
            struct.pack_into("<Q", out, at + 24, sh_offset - SHIFT)

    compacted = bytes(out)

    ef_after = ELFFile(io.BytesIO(compacted))
    assert ef_after.header["e_phoff"] == new_phoff and ef_after.header["e_phnum"] == new_phnum
    assert ef_after.header["e_shoff"] == new_shoff and ef_after.header["e_shnum"] == e_shnum
    segs_after = list(ef_after.iter_segments())
    assert len(segs_after) == new_phnum
    assert segs_after[0]["p_type"] == "PT_PHDR"
    assert segs_after[0]["p_offset"] == new_phoff and segs_after[0]["p_vaddr"] == 0x640000
    assert segs_after[0]["p_filesz"] == segs_after[0]["p_memsz"] == new_phnum * e_phentsize
    assert compacted[new_phoff:new_phoff + new_phnum * e_phentsize] == bytes(new_phdr_blob)

    live_before = [s for idx, s in enumerate(segs) if idx != 10]
    assert len(live_before) == len(segs_after)
    for sb, sa in zip(live_before, segs_after):
        assert sb["p_type"] == sa["p_type"]
        assert sb["p_flags"] == sa["p_flags"]
        assert sb["p_vaddr"] == sa["p_vaddr"]
        assert sb["p_paddr"] == sa["p_paddr"]
        assert sb["p_align"] == sa["p_align"]
        if sb["p_type"] == "PT_PHDR":
            continue
        assert sb["p_filesz"] == sa["p_filesz"]
        assert sb["p_memsz"] == sa["p_memsz"]
        if sb["p_type"] == "PT_LOAD" and sb["p_filesz"] > 0:
            b_data = pre_bytes[sb["p_offset"]:sb["p_offset"] + sb["p_filesz"]]
            a_data = compacted[sa["p_offset"]:sa["p_offset"] + sa["p_filesz"]]
            if sb["p_vaddr"] == 0x0:
                assert a_data[:0x20] == b_data[:0x20] and a_data[0x30:0x38] == b_data[0x30:0x38] and a_data[0x3A:] == b_data[0x3A:], (
                    "PH[1] (VA 0x0) non-header bytes modified"
                )
            elif sb["p_vaddr"] == 0x640000:
                assert a_data[0x3B8:0x13E0] == b_data[0x3B8:0x13E0], "PH[15] r326_api_gate region modified"
                assert a_data[0x1AA0:] == b_data[0x1AA0:], "PH[15] og_mpr_branch code modified"
            else:
                assert a_data == b_data, f"Live PT_LOAD VA {sb['p_vaddr']:#x} content changed"

    dyn_after = next(s for s in segs_after if s["p_type"] == "PT_DYNAMIC")
    assert [(t.entry.d_tag, t.entry.d_val) for t in dyn_after.iter_tags()] == dyn_tags_before
    for sname in (".gnu.hash", ".dynsym", ".dynstr", ".gnu.version", ".rela.dyn", ".rela.plt"):
        sb = ef.get_section_by_name(sname)
        sa = ef_after.get_section_by_name(sname)
        assert sb["sh_addr"] == sa["sh_addr"] and sb["sh_size"] == sa["sh_size"]
        assert sb.data() == sa.data(), f"Section {sname} changed after compaction"

    loads_after = [s for s in segs_after if s["p_type"] == "PT_LOAD"]
    for sec in ef_after.iter_sections():
        if sec["sh_type"] != "SHT_NOBITS":
            assert sec["sh_offset"] + sec["sh_size"] <= len(compacted), sec.name
        if (sec["sh_flags"] & 0x2) and sec["sh_type"] != "SHT_NOBITS" and sec["sh_size"]:
            enc = [s for s in loads_after if s["p_vaddr"] <= sec["sh_addr"] and sec["sh_addr"] + sec["sh_size"] <= s["p_vaddr"] + s["p_filesz"]]
            assert len(enc) == 1 and (sec["sh_addr"] - enc[0]["p_vaddr"]) == (sec["sh_offset"] - enc[0]["p_offset"]), sec.name

    meta = dict(
        removed_phdr_index=10,
        removed_va_range="0x4b0000..0x505aa0",
        removed_file_range="0x3a0000..0x400000",
        offset_shift="-0x60000",
        pre_compact_bytes=len(pre_bytes),
        post_compact_bytes=len(compacted),
        flash_saved_bytes=SHIFT,
        vm_saved_bytes=DEAD_FSZ,
        pre_compact_sha256=sha(pre_bytes),
        post_compact_sha256=sha(compacted),
        zero_va_shift_verified=True,
        zero_dead_refs_verified=True,
        ph14_preserved_byte_identical=True,
        ph7_bss_preserved=True,
        r326_api_gate_preserved_byte_identical=True,
    )
    return compacted, meta


def build_mpr(
    input_mpr: Path,
    output_mpr: Path,
    zig: str,
    *,
    bypass_media_speed_check: bool = True,
    compact: bool = True,
) -> dict:
    raw = input_mpr.read_bytes()
    elf = ELFFile(io.BytesIO(raw))

    rx_idx, rx_seg = next(
        (i, s) for i, s in enumerate(elf.iter_segments())
        if s["p_type"] == "PT_LOAD" and s["p_vaddr"] == RX_SEG_VA
    )
    rw_idx, rw_seg = next(
        (i, s) for i, s in enumerate(elf.iter_segments())
        if s["p_type"] == "PT_LOAD" and s["p_vaddr"] == RW_SEG_VA
    )
    assert rx_seg["p_flags"] == 5 and rw_seg["p_flags"] == 6

    with tempfile.TemporaryDirectory(prefix="og_mpr_") as tmp:
        work = Path(tmp)
        ld_path = work / "og_mpr_branch.ld"
        ld_path.write_text(
            "SECTIONS {\n"
            f"  .text {hex(RX_CODE_VA)} : {{ *(.text*) *(.rodata*) . = ALIGN(4); }}\n"
            "  .data : { *(.data*) *(.got*) }\n"
            "  .bss : { *(.bss*) *(COMMON) }\n"
            "  /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) }\n"
            "}\n"
            + "".join(f"{k} = {hex(v)};\n" for k, v in BINDINGS.items()),
            encoding="ascii",
        )
        branch_obj = work / "og_mpr_branch.o"
        gyro_obj = work / "libmpr_gyro_100p.o"
        elf_path = work / "og_mpr_branch.elf"
        entries = [h[2] for h in HOOKS] + ["mpr_fetch_lmb_100p_c"]
        common_cc = [
            zig, "cc", "-target", "aarch64-freestanding-none",
            "-mcpu=cortex_a53", "-mno-outline-atomics", "-mstrict-align",
            "-mbranch-protection=none", "-Os", "-g",
            "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fvisibility=hidden", "-fpie",
            "-Wall", "-Wextra", "-Werror",
        ]
        res_s = subprocess.run([*common_cc, "-mgeneral-regs-only", "-c", str(SRC), "-o", str(branch_obj)], capture_output=True)
        if res_s.returncode != 0:
            raise RuntimeError(res_s.stderr.decode("utf-8", "replace"))
        res_c = subprocess.run([*common_cc, "-c", str(SRC_GYRO), "-o", str(gyro_obj)], capture_output=True)
        if res_c.returncode != 0:
            raise RuntimeError(res_c.stderr.decode("utf-8", "replace"))
        cmd = [
            zig, "cc", "-target", "aarch64-freestanding-none",
            "-mcpu=cortex_a53", "-mno-outline-atomics", "-nostdlib",
            "-Wl,--build-id=none,-e,og_mpr_api_gate",
            *(f"-Wl,-u,{e}" for e in entries),
            "-Wl,-T," + str(ld_path),
            str(branch_obj), str(gyro_obj), "-o", str(elf_path),
        ]
        res = subprocess.run(cmd, capture_output=True)
        if res.returncode != 0:
            raise RuntimeError(res.stderr.decode("utf-8", "replace"))
        compiled = ELFFile(io.BytesIO(elf_path.read_bytes()))
        sy_objs = {s.name: s for s in compiled.get_section_by_name(".symtab").iter_symbols() if s.name}
        sy = {k: int(s["st_value"]) for k, s in sy_objs.items()}
        code = compiled.get_section_by_name(".text").data()

        # Cortex-A53 (ARMv8.0-A) ISA guard: verify 0 LSE atomics & 0 RCPC across all functions
        try:
            from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
            cs64 = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
            lse_prefixes = (
                "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
                "stadd", "stclr", "steor", "stset", "stsmax", "stsmin", "stumax", "stumin",
                "swp", "cas",
            )
            bad_isa = []
            for s in sy_objs.values():
                if s["st_info"]["type"] != "STT_FUNC" or int(s["st_size"]) == 0:
                    continue
                sva, ssz = int(s["st_value"]), int(s["st_size"])
                if RX_CODE_VA <= sva and sva + ssz <= RX_CODE_VA + len(code):
                    off = sva - RX_CODE_VA
                    for ins in cs64.disasm(code[off:off + ssz], sva):
                        mn = ins.mnemonic.lower()
                        if mn.startswith("ldapr") or mn.startswith(lse_prefixes):
                            bad_isa.append((s.name, hex(ins.address), ins.mnemonic, ins.op_str))
            assert not bad_isa, f"Forbidden ARMv8.1+ LSE/RCPC instructions on Cortex-A53: {bad_isa[:10]}"
        except ImportError:
            pass

    code_end_va = RX_CODE_VA + len(code)
    phys_start = rx_seg["p_offset"] + (RX_CODE_VA - RX_SEG_VA)
    phys_end = phys_start + len(code)
    assert phys_end <= rw_seg["p_offset"] and code_end_va <= RW_SEG_VA
    assert not any(raw[phys_start:phys_end]), "Non-zero bytes in RX_CODE_VA gap"

    out = bytearray(raw)
    out[phys_start:phys_end] = code
    new_rx_sz = code_end_va - RX_SEG_VA
    struct.pack_into("<QQ", out, elf["e_phoff"] + rx_idx * elf["e_phentsize"] + 32, new_rx_sz, new_rx_sz)
    struct.pack_into("<Q", out, elf["e_phoff"] + rw_idx * elf["e_phentsize"] + 40, NEW_RW_MEMSZ)

    hook_rows = []
    for hook in HOOKS:
        name, pc, sym, expected = hook[:4]
        kind = hook[4] if len(hook) > 4 else "B"
        at = v2o(elf, pc)
        actual = raw[at:at + 4]
        assert actual == expected, (name, hex(pc), actual.hex(), expected.hex())
        ins = branch(pc, sy[sym], call=(kind == "BL"))
        out[at:at + 4] = ins
        hook_rows.append({"name": name, "va": hex(pc), "target": sym, "target_va": hex(sy[sym]), "kind": kind, "bytes": ins.hex()})

    inline_patches = list(COMB8_MASK_PATCHES)
    if bypass_media_speed_check:
        inline_patches.append(MEDIA_RATE_BYPASS_PATCH)
    mask_rows = []
    for name, pc, expected, replacement, reason in inline_patches:
        n = len(expected)
        assert len(replacement) == n, (name, n, len(replacement))
        at = v2o(elf, pc, n)
        actual = raw[at:at + n]
        assert actual == expected, (name, hex(pc), actual.hex(), expected.hex())
        out[at:at + n] = replacement
        mask_rows.append({"name": name, "va": hex(pc), "original": expected.hex(), "new": replacement.hex(), "reason": reason})

    assert out[0x2D32B8:0x2D3408] == raw[0x2D32B8:0x2D3408], ".rodata g_videoParamComb modified"

    pre_bytes = bytes(out)
    validate_layout(pre_bytes)
    compact_meta = None
    if compact:
        final_bytes, compact_meta = compact_libmpr_dead_ph10(pre_bytes)
        validate_layout(final_bytes)
    else:
        final_bytes = pre_bytes

    output_mpr.parent.mkdir(parents=True, exist_ok=True)
    output_mpr.write_bytes(final_bytes)
    return {
        "input_sha256": sha(raw),
        "output_sha256": sha(final_bytes),
        "output_bytes": len(final_bytes),
        "code_bytes": len(code),
        "hooks": hook_rows,
        "inline_patches": mask_rows,
        "compaction": compact_meta,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build pure firmware-branch OpenGate + 3.5K OG/HD libmpr.so.")
    parser.add_argument("--input-mpr", required=True, type=Path, help="Input base libmpr.so (with R357 PHDR[15]/[16])")
    parser.add_argument("--output-mpr", required=True, type=Path, help="Output libmpr.so")
    parser.add_argument("--zig", default=shutil.which("zig") or "zig", help="Path to zig executable")
    parser.add_argument(
        "--no-bypass-media-speed-check",
        action="store_true",
        help="Skip M9_MediaRateInhBypass (keep stock SD/CFexpress card speed checks)",
    )
    parser.add_argument(
        "--no-compact",
        action="store_true",
        help="Skip zero-VA-shift dead PH[10] ELF compaction",
    )
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)
    report = build_mpr(
        args.input_mpr,
        args.output_mpr,
        args.zig,
        bypass_media_speed_check=not args.no_bypass_media_speed_check,
        compact=not args.no_compact,
    )
    if args.report:
        args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({
        "output_sha256": report["output_sha256"],
        "output_bytes": report["output_bytes"],
        "code_bytes": report["code_bytes"],
        "hooks": len(report["hooks"]),
        "inline_patches": len(report["inline_patches"]),
        "compacted": report["compaction"] is not None,
    }, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
