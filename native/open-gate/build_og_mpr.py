"""Build pure firmware-branch OpenGate + 3.5K OG/HD + 4K60 FF + ARRI/RED Log libmpr.so from locally supplied base libmpr.so.

Compiles og_mpr_branch.S into PHDR[15] (va=0x642000), places zero-init og_mpr_state in
PHDR[16] .bss tail (va=0x650200..0x650240), installs 24 single-instruction B/BL hooks (H0..H23:
OpenGate/3.5K muxing & playback, H17..H20 4K FF H.264 140M/50M validation, H21 MR FIFO slot
reclamation, H22..H23 ARRI LogC3 / RED Log3G10 CaptureGammaEquation NRT & RTMD KLV tagging),
enables VideoParamComb==8 (HEVC FHD 4:2:2 10-bit LongGOP) across M1..M8 bitmasks, and optionally
applies M9_MediaRateInhBypass (enabled by default; disable with --no-bypass-media-speed-check)
while leaving all stock .rodata g_videoParamComb untouched.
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
    # H22/H23: ARRI LogC3 / RED Log3G10 CaptureGammaEquation NRT + RTMD KLV bindings
    "nrt_gamma_ret": 0x107F68,
    "klv_gamma_ul_conv": 0x198BE8,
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
    ("H22_nrt_gamma",    0x107F64, "og_mpr_hook_nrt_gamma",    bytes.fromhex("e01e0053"), "B"),
    ("H23_klv_gamma",    0x19DF24, "og_mpr_hook_klv_gamma",    bytes.fromhex("31ebff97"), "BL"),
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


def build_mpr(input_mpr: Path, output_mpr: Path, zig: str, *, bypass_media_speed_check: bool = True) -> dict:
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
            f"  .text {hex(RX_CODE_VA)} : {{ *(.text*) *(.rodata*) }}\n"
            "  .data : { *(.data*) *(.got*) }\n"
            "  .bss : { *(.bss*) *(COMMON) }\n"
            "  /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) }\n"
            "}\n"
            + "".join(f"{k} = {hex(v)};\n" for k, v in BINDINGS.items()),
            encoding="ascii",
        )
        elf_path = work / "og_mpr_branch.elf"
        entries = [h[2] for h in HOOKS]
        cmd = [
            zig, "cc", "-target", "aarch64-freestanding-none",
            "-mgeneral-regs-only", "-mno-outline-atomics", "-mstrict-align",
            "-mbranch-protection=none", "-Os", "-g",
            "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fvisibility=hidden", "-fpie", "-nostdlib",
            "-Wall", "-Wextra", "-Werror",
            "-Wl,--build-id=none,-e,og_mpr_api_gate",
            *(f"-Wl,-u,{e}" for e in entries),
            "-Wl,-T," + str(ld_path),
            str(SRC), "-o", str(elf_path),
        ]
        res = subprocess.run(cmd, capture_output=True)
        if res.returncode != 0:
            raise RuntimeError(res.stderr.decode("utf-8", "replace"))
        compiled = ELFFile(io.BytesIO(elf_path.read_bytes()))
        sy = {s.name: int(s["st_value"]) for s in compiled.get_section_by_name(".symtab").iter_symbols() if s.name}
        code = compiled.get_section_by_name(".text").data()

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
        at = v2o(elf, pc)
        actual = raw[at:at + 4]
        assert actual == expected, (name, hex(pc), actual.hex(), expected.hex())
        out[at:at + 4] = replacement
        mask_rows.append({"name": name, "va": hex(pc), "original": expected.hex(), "new": replacement.hex(), "reason": reason})

    assert out[0x2D32B8:0x2D3408] == raw[0x2D32B8:0x2D3408], ".rodata g_videoParamComb modified"

    output_mpr.parent.mkdir(parents=True, exist_ok=True)
    output_mpr.write_bytes(out)
    return {
        "input_sha256": sha(raw),
        "output_sha256": sha(bytes(out)),
        "code_bytes": len(code),
        "hooks": hook_rows,
        "inline_patches": mask_rows,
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
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)
    report = build_mpr(
        args.input_mpr,
        args.output_mpr,
        args.zig,
        bypass_media_speed_check=not args.no_bypass_media_speed_check,
    )
    if args.report:
        args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({
        "output_sha256": report["output_sha256"],
        "code_bytes": report["code_bytes"],
        "hooks": len(report["hooks"]),
        "inline_patches": len(report["inline_patches"]),
    }, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
