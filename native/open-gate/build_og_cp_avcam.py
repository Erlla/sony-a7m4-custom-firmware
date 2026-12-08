"""Build pure firmware-branch OpenGate DmmCfg.bin, av-cam.bin and cpapp-b.bin.

All inputs are supplied explicitly via CLI from your own local firmware backup;
no Sony firmware binaries are bundled in this repository.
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
import zlib

from elftools.elf.elffile import ELFFile

HERE = Path(__file__).resolve().parent
DESIGNS = HERE / "designs"

AV_BASE = 0xFFFFFFC001000000
AV_CAVE_LO = 0xCE8000
AV_CAVE_HI = 0xCF4000

CP_BASE = 0x00108000
CP_RX_LO = 0x0010A000    # Strictly above ARM cold-reset stack 0x108000..0x10a000 (sp=0x109f20)
CP_RX_HI = 0x0010D000
CP_GATE_LO = 0x00BA33E0  # Permanent .rodata AP=7 XN=0 dead zero padding
CP_GATE_HI = 0x00BA35F0
CP_DATA_LO = 0x00F32000  # Stock CP .data RW range — MUST remain 0 bytes modified
CP_DATA_HI = 0x01046000


def sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def read_json(path: Path) -> dict:
    return json.loads(path.read_text("utf-8"))


def run_cmd(cmd: list[str]):
    res = subprocess.run(cmd, capture_output=True)
    if res.returncode != 0:
        raise RuntimeError(f"Command failed ({res.returncode}): {cmd}\n{res.stderr.decode('utf-8', 'replace')}")


def arm64_branch(pc: int, target: int, link: bool = False) -> bytes:
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 27) <= delta < (1 << 27), (hex(pc), hex(target))
    op = 0x94000000 if link else 0x14000000
    return struct.pack("<I", op | ((delta // 4) & 0x03FFFFFF))


def thumb_branch(pc: int, target: int, link: bool = False) -> bytes:
    delta = (target & ~1) - (pc + 4)
    assert delta % 2 == 0 and -(1 << 24) <= delta < (1 << 24), (hex(pc), hex(target), hex(delta))
    s = (delta >> 24) & 1
    i1 = (delta >> 23) & 1
    i2 = (delta >> 22) & 1
    imm10 = (delta >> 12) & 0x3FF
    imm11 = (delta >> 1) & 0x7FF
    j1 = (~(i1 ^ s)) & 1
    j2 = (~(i2 ^ s)) & 1
    hw1 = 0xF000 | (s << 10) | imm10
    hw2 = (0xD000 if link else 0x9000) | (j1 << 13) | (j2 << 11) | imm11
    return struct.pack("<HH", hw1, hw2)


def emit_asm_bytes(lines: list[str], sym: str, data: bytes, align: int = 4):
    lines.append(f"    .p2align {align.bit_length() - 1 if align > 1 else 0}")
    lines.append(f"    .global {sym}")
    lines.append(f"{sym}:")
    for off in range(0, len(data), 16):
        chunk = data[off:off + 16]
        lines.append("    .byte " + ", ".join(f"0x{b:02x}" for b in chunk))


def build_dmmcfg(input_dmm: Path, output_dmm: Path) -> dict:
    """Apply dmmwb4688_v1 (if stock) + 2 static row-241 words (0xa18c=0x43f, 0xa194=0x5f2)."""
    raw = input_dmm.read_bytes()
    assert len(raw) == 42976, f"Unexpected DmmCfg.bin size: {len(raw)}"
    out = bytearray(raw)

    dmm_design = read_json(DESIGNS / "dmmwb4688_v1.json")
    for p in dmm_design["patches"]:
        off = int(p["file_off"], 16)
        old_b = bytes.fromhex(p["old"])
        new_b = bytes.fromhex(p["new"])
        cur = bytes(out[off:off + len(old_b)])
        if cur == old_b:
            out[off:off + len(new_b)] = new_b
        elif cur != new_b:
            raise ValueError(f"DmmCfg.bin mismatch at {hex(off)}: {cur.hex()}")

    assert struct.unpack_from("<I", out, 0xA18C)[0] == 0x00000446
    assert struct.unpack_from("<I", out, 0xA194)[0] == 0x00000587
    assert struct.unpack_from("<I", out, 0xA33C)[0] == 0x00000498
    assert struct.unpack_from("<I", out, 0xA344)[0] == 0x000005F2
    struct.pack_into("<I", out, 0xA18C, 0x0000043F)
    struct.pack_into("<I", out, 0xA194, 0x000005F2)

    output_dmm.parent.mkdir(parents=True, exist_ok=True)
    output_dmm.write_bytes(out)
    return {"input_sha256": sha_bytes(raw), "output_sha256": sha_bytes(bytes(out)), "bytes": len(out)}


def build_avcam(input_av: Path, output_av: Path, zig: str, *, include_ff_proxy_hooks: bool = True) -> dict:
    raw = input_av.read_bytes()
    assert not any(raw[AV_CAVE_LO:AV_CAVE_HI]), "AV cave 0xce8000..0xcf4000 not zero"

    d4k = read_json(DESIGNS / "ogfile2560_hs_s_v2.json")
    d57 = read_json(DESIGNS / "ogfile57r300m1_v4.json")

    def apply_design(design: dict):
        buf = bytearray(raw)
        a1_rows, a2_avc_rows, a2_hevc_rows = set(), set(), set()
        for p in design["patches"]:
            if p.get("binary") != "av-cam.bin":
                continue
            off = int(p["file_off"], 16)
            old_b, new_b = bytes.fromhex(p["old"]), bytes.fromhex(p["new"])
            assert raw[off:off + len(old_b)] == old_b, (design["design"], hex(off))
            buf[off:off + len(new_b)] = new_b
            if 0x38393C <= off < 0x39BCCC:
                a1_rows.add((off - 0x38393C) // 0x90)
            elif 0x39BCCC <= off < 0x3B32CC:
                a2_avc_rows.add((off - 0x39BCCC) // 0x100)
            elif 0x3B32CC <= off < 0x3D0000:
                a2_hevc_rows.add((off - 0x3B32CC) // 0x100)
        return bytes(buf), sorted(a1_rows), sorted(a2_avc_rows), sorted(a2_hevc_rows)

    av4k, r4k_a1, r4k_avc, r4k_hevc = apply_design(d4k)
    av57, r57_a1, r57_avc, r57_hevc = apply_design(d57)

    descs, hevc_profs, avc_profs = bytearray(), bytearray(), bytearray()
    for img, rows, key_off in ((av4k, r4k_a1, 0x100000), (av57, r57_a1, 0x200000)):
        for row in rows:
            rec = bytearray(img[0x38393C + row * 0x90:0x38393C + (row + 1) * 0x90])
            struct.pack_into("<I", rec, 0x28, struct.unpack_from("<I", rec, 0x28)[0] + key_off)
            descs.extend(rec)
    for img, h_rows, a_rows, key_off in ((av4k, r4k_hevc, r4k_avc, 0x100000), (av57, r57_hevc, r57_avc, 0x200000)):
        for row in h_rows:
            rec = bytearray(img[0x3B32CC + row * 0x100:0x3B32CC + (row + 1) * 0x100])
            struct.pack_into("<I", rec, 0x20, struct.unpack_from("<I", rec, 0x20)[0] + key_off)
            hevc_profs.extend(rec)
        for row in a_rows:
            rec = bytearray(img[0x39BCCC + row * 0x100:0x39BCCC + (row + 1) * 0x100])
            struct.pack_into("<I", rec, 0x20, struct.unpack_from("<I", rec, 0x20)[0] + key_off)
            avc_profs.extend(rec)

    a0_4k = bytearray(raw[0x38389C:0x38389C + 0x80])
    a0_4k[0x30:0x40] = struct.pack("<4I", 0x486, 0x474, 0x477, 0x47A)
    a0_57k = bytearray(raw[0x38389C:0x38389C + 0x80])
    a0_57k[0x30:0x40] = struct.pack("<4I", 0x477, 0x486, 0x474, 0x47A)

    with tempfile.TemporaryDirectory(prefix="og_av_") as tmp:
        work = Path(tmp)
        tbl_lines = ['    .section .og_av_rodata, "a", %progbits']
        emit_asm_bytes(tbl_lines, "og_av_a0_4k_tbl", bytes(a0_4k), align=16)
        emit_asm_bytes(tbl_lines, "og_av_a0_57k_tbl", bytes(a0_57k), align=16)
        emit_asm_bytes(tbl_lines, "og_av_descs", bytes(descs), align=16)
        emit_asm_bytes(tbl_lines, "og_av_hevc_profiles", bytes(hevc_profs), align=16)
        emit_asm_bytes(tbl_lines, "og_av_avc_profiles", bytes(avc_profs), align=16)
        tbl_S = work / "og_av_tables.S"
        tbl_S.write_text("\n".join(tbl_lines) + "\n", encoding="ascii")

        av_bindings = {
            "av_a3_clip_ret_hit": AV_BASE + 0x1901F0,
            "av_a3_clip_log_fn": AV_BASE + 0x27274C,
            "av_a3_clip_ret_miss": AV_BASE + 0x190194,
            "av_a0_stock_tbl": AV_BASE + 0x38389C,
            "av_a0_ret_after_w22": AV_BASE + 0x213800,
            "av_a0_ret_after_x23": AV_BASE + 0x213808,
            "av_a1_desc_epilogue": AV_BASE + 0x21B9D0,
            "av_a1_stock_tbl": AV_BASE + 0x38393C,
            "av_a2_ret_hit": AV_BASE + 0x21BC1C,
            "av_a2_ret_miss": AV_BASE + 0x21BBE0,
            "av_ff_proxy_can_resize_ret": AV_BASE + 0x1DE354,
            "av_ff_proxy_rc_size_ret": AV_BASE + 0x1C66A4,
            "av_ff_proxy_rc_alloc_ret": AV_BASE + 0x1C69D0,
            "av_ff_proxy_rc_comp_ret": AV_BASE + 0x1C7600,
        }
        av_ld = work / "og_av.ld"
        av_ld.write_text(
            "\n".join(f"{k} = {v:#x};" for k, v in av_bindings.items())
            + f'\nSECTIONS {{\n  .og_av {AV_BASE + AV_CAVE_LO:#x} : {{\n'
            + "    KEEP(*(.og_av_code))\n    . = ALIGN(16);\n    KEEP(*(.og_av_rodata))\n  }\n"
            + f'  ASSERT(. <= {AV_BASE + AV_CAVE_HI:#x}, "AV OG cave overflow")\n'
            + "  /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) }\n}\n",
            encoding="ascii",
        )
        av_entries = (
            "og_av_a3_clip_hook", "og_av_a0_load_w22", "og_av_a0_load_x23",
            "og_av_a1_desc_miss", "og_av_a1_desc_get", "og_av_a2_profile_hook",
            "og_av_ff_proxy_can_resize", "og_av_ff_proxy_rc_size",
            "og_av_ff_proxy_rc_alloc", "og_av_ff_proxy_rc_comp",
        )
        av_elf = work / "og_av.elf"
        run_cmd([
            zig, "cc", "-target", "aarch64-freestanding-none", "-Oz", "-g", "-ffreestanding",
            "-fno-builtin", "-fno-stack-protector", "-mno-outline-atomics", "-nostdlib",
            "-Wall", "-Wextra", "-Werror", "-Wl,--build-id=none,-e,og_av_a3_clip_hook",
            *(f"-Wl,-u,{s}" for s in av_entries),
            "-Wl,-T," + str(av_ld),
            str(HERE / "og_av_branch.S"), str(tbl_S),
            "-o", str(av_elf),
        ])
        elf = ELFFile(io.BytesIO(av_elf.read_bytes()))
        syms = {s.name: int(s["st_value"]) for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        sec_data = elf.get_section_by_name(".og_av").data()

    av_out = bytearray(raw)
    av_out[AV_CAVE_LO:AV_CAVE_LO + len(sec_data)] = sec_data
    hook_specs = [
        (0x190190, "6f890394", "og_av_a3_clip_hook"),
        (0x2137AC, "e8031a2a", "og_av_a0_load_w22"),
        (0x213800, "970b0090", "og_av_a0_load_x23"),
        (0x21B9CC, "00008012", "og_av_a1_desc_miss"),
        (0xCD5CC4, "69d89892", "og_av_a1_desc_get"),
        (0x21BB64, "e8030036", "og_av_a2_profile_hook"),
    ]
    if include_ff_proxy_hooks:
        hook_specs.extend([
            (0x1DE350, "090040b9", "og_av_ff_proxy_can_resize"),
            (0x1C66A0, "69fe4579", "og_av_ff_proxy_rc_size"),
            (0x1C69CC, "62ca42b9", "og_av_ff_proxy_rc_alloc"),
            (0x1C75FC, "e89a40b9", "og_av_ff_proxy_rc_comp"),
        ])
    for off, expect_hex, target_sym in hook_specs:
        expect = bytes.fromhex(expect_hex)
        assert av_out[off:off + 4] == expect, (hex(off), av_out[off:off + 4].hex(), expect_hex)
        av_out[off:off + 4] = arm64_branch(AV_BASE + off, syms[target_sym], link=False)

    output_av.parent.mkdir(parents=True, exist_ok=True)
    output_av.write_bytes(av_out)
    return {"input_sha256": sha_bytes(raw), "output_sha256": sha_bytes(bytes(av_out)), "section_bytes": len(sec_data)}


def build_cp(input_cp: Path, output_cp: Path, zig: str) -> dict:
    raw = input_cp.read_bytes()
    assert not any(raw[CP_RX_LO - CP_BASE:CP_RX_HI - CP_BASE]), "CP RX cave 0x10a000..0x10d000 not zero"
    assert not any(raw[CP_GATE_LO - CP_BASE:CP_GATE_HI - CP_BASE]), "CP gate cave 0xba33e0..0xba35f0 not zero"
    assert not any(raw[0x114200 - CP_BASE:0x116300 - CP_BASE]), "CP RW cave 0x114200..0x116300 not zero"

    def patch_map(design: dict):
        mp = {}
        for p in design["patches"]:
            a = int(p["addr"], 16)
            old_b, new_b = bytes.fromhex(p["old"]), bytes.fromhex(p["new"])
            assert raw[a - CP_BASE:a - CP_BASE + len(old_b)] == old_b, (design["design"], hex(a))
            mp[a] = (old_b, new_b)
        return mp

    m_4k_ntsc = patch_map(read_json(DESIGNS / "ogsq_v3.json"))
    m_4k_pal = patch_map(read_json(DESIGNS / "ogsq880_v1.json"))
    m_57_ntsc = patch_map(read_json(DESIGNS / "og57n_v1.json"))
    m_57_pal = patch_map(read_json(DESIGNS / "og57n880_v1.json"))
    d_lcdfill = read_json(DESIGNS / "lcdfill_v2.json")
    stored = read_json(DESIGNS / "stored_record.json")

    def encode_sgc_delta(old_b: bytes, new_b: bytes) -> bytes:
        runs = bytearray()
        i = 0
        while i < 3000:
            if old_b[i] != new_b[i]:
                j = i
                while j < 3000 and (j - i) < 250 and old_b[j] != new_b[j]:
                    j += 1
                runs.extend(struct.pack("<HB", i, j - i))
                runs.extend(new_b[i:j])
                i = j
            else:
                i += 1
        runs.extend(struct.pack("<H", 0xFFFF))
        return bytes(runs)

    sgc_delta_4k = encode_sgc_delta(*m_4k_pal[0xBF5EC8])
    sgc_delta_57k_l = encode_sgc_delta(*m_57_pal[0xBF5EC8])
    sgc_delta_57k_r = encode_sgc_delta(*m_57_pal[0xBF6A80])

    combined = {**m_4k_ntsc, **m_4k_pal}

    def build_rom_table(base_addr: int, length: int, addrs: list[int]) -> bytes:
        buf = bytearray(raw[base_addr - CP_BASE:base_addr - CP_BASE + length])
        for a in addrs:
            old_b, new_b = combined[a]
            rel = a - base_addr
            assert buf[rel:rel + len(old_b)] == old_b
            buf[rel:rel + len(new_b)] = new_b
        return bytes(buf)

    og_s2 = build_rom_table(0xC983A8, 30 * 20, [0xC98462, 0xC98476])
    og_s5 = build_rom_table(0xD95AAC, 30 * 38, [0xD95C18, 0xD95C1C, 0xD95C20, 0xD95C3E, 0xD95C42, 0xD95C46])
    og_s10 = build_rom_table(0xD95F20, 30 * 38, [0xD96090, 0xD960B6])
    og_s7 = build_rom_table(0xD96394, 30 * 14, [0xD9641A, 0xD9641E, 0xD96428, 0xD9642C])
    og_s9 = build_rom_table(0xD96538, 30 * 18, [0xD965E2, 0xD965EA, 0xD965F4, 0xD965FC])

    lcd_map = {int(s["ram_address"], 16): (bytes.fromhex(s["old"]), bytes.fromhex(s["new"])) for s in d_lcdfill["sites"]}
    og_lcd = []
    for base_addr in (0xD7B560, 0xD7B5D8, 0xD7B650):
        buf = bytearray(raw[base_addr - CP_BASE:base_addr - CP_BASE + 120])
        for rel in (0x40, 0x44):
            old_b, new_b = lcd_map[base_addr + rel]
            assert buf[rel:rel + 4] == old_b
            buf[rel:rel + 4] = new_b
        og_lcd.append(bytes(buf))

    offs_bytes = struct.pack("<26H", *stored["families"]["ntsc"]["offsets_in_record"])
    ntsc_new = bytes.fromhex(stored["families"]["ntsc"]["new"])
    pal_new = bytes.fromhex(stored["families"]["pal"]["new"])

    with tempfile.TemporaryDirectory(prefix="og_cp_") as tmp:
        work = Path(tmp)
        ro_lines = ['    .section .og_cp_tables, "a", %progbits']
        for sym, blob, align in (
            ("og_sgc_delta_4k", sgc_delta_4k, 4),
            ("og_sgc_delta_57k_l", sgc_delta_57k_l, 4),
            ("og_sgc_delta_57k_r", sgc_delta_57k_r, 4),
            ("og_s2_tbl", og_s2, 4),
            ("og_s5_tbl", og_s5, 4),
            ("og_s10_tbl", og_s10, 4),
            ("og_s7_tbl", og_s7, 4),
            ("og_s9_tbl", og_s9, 4),
            ("og_lcdfill_tbl0", og_lcd[0], 4),
            ("og_lcdfill_tbl1", og_lcd[1], 4),
            ("og_lcdfill_tbl2", og_lcd[2], 4),
            ("og_stored_offsets", offs_bytes, 2),
            ("og_stored_ntsc_new", ntsc_new, 1),
            ("og_stored_pal_new", pal_new, 1),
        ):
            emit_asm_bytes(ro_lines, sym, blob, align=align)
        cp_ro_S = work / "og_cp_tables.S"
        cp_ro_S.write_text("\n".join(ro_lines) + "\n", encoding="ascii")

        cp_ret_targets = {
            "cp_ret_3042ec": 0x003042ED, "cp_ret_30c418": 0x0030C419,
            "cp_ret_89aa9e": 0x0089AA9F, "cp_ret_89ace0": 0x0089ACE1,
            "cp_ret_86fc0e": 0x0086FC0F, "cp_ret_871554": 0x00871555,
            "cp_ret_89b006": 0x0089B007, "cp_ret_89b020": 0x0089B021,
            "cp_ret_348ea8": 0x00348EA9, "cp_ret_1e4ba4": 0x001E4BA5,
            "cp_ret_128564": 0x00128565, "cp_ret_128e34": 0x00128E35,
            "cp_ret_129956": 0x00129957, "cp_ret_430dac": 0x00430DAD,
            "cp_ret_43188c": 0x0043188D, "cp_ret_4456b8": 0x004456B9,
            "cp_fn_6db656": 0x006DB657, "cp_fn_6db6ea": 0x006DB6EB,
        }
        cp_ld = work / "og_cp.ld"
        cp_ld.write_text(
            "\n".join(f"{k} = {v:#x};" for k, v in cp_ret_targets.items())
            + f'\nSECTIONS {{\n  .og_cp_rx {CP_RX_LO:#x} : {{ KEEP(*(.og_cp_entry)) *(.text*) *(.rodata*) . = ALIGN(4); KEEP(*(.og_cp_tables)) }}\n'
            + f'  ASSERT(. <= {CP_RX_HI:#x}, "CP RX cave overflow")\n'
            + f'  .og_cp_gates {CP_GATE_LO:#x} : {{ KEEP(*(.og_cp_gates)) }}\n'
            + f'  ASSERT(. <= {CP_GATE_HI:#x}, "CP gates cave overflow")\n'
            + "  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment*) }\n}\n",
            encoding="ascii",
        )
        gate_syms = [
            "og_gate_cmd4000_main", "og_gate_cmd4000_pre",
            "og_gate_sgc_880l", "og_gate_sgc_880r", "og_gate_sgc_8c0l", "og_gate_sgc_8c0r",
            "og_gate_s0_a", "og_gate_s0_b", "og_gate_s4_a", "og_gate_s4_b",
            "og_gate_drec_get1", "og_gate_drec_get2", "og_gate_drec_build",
            "og_gate_vdf_fit", "og_gate_af0", "og_gate_af1", "og_gate_af2",
            "og_gate_split", "og_gate_memid", "og_gate_outwh",
            "og_gate_lut_pre", "og_gate_lut_dedup",
        ]
        cp_elf = work / "og_cp.elf"
        run_cmd([
            zig, "cc", "-target", "thumb-freestanding-eabihf", "-mcpu=cortex_a9",
            "-mthumb", "-Oz", "-g", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-nostdlib", "-Wall", "-Wextra", "-Werror",
            "-Wl,--build-id=none,-e,og_hot_cmd4000_main",
            *(f"-Wl,-u,{s}" for s in gate_syms),
            "-Wl,-T," + str(cp_ld),
            str(HERE / "og_cp_gates.S"), str(HERE / "og_cp_branch.c"), str(cp_ro_S),
            "-o", str(cp_elf),
        ])
        elf = ELFFile(io.BytesIO(cp_elf.read_bytes()))
        syms = {s.name: int(s["st_value"]) for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        rx_data = elf.get_section_by_name(".og_cp_rx").data()
        gate_data = elf.get_section_by_name(".og_cp_gates").data()

        boot_ins_S = work / "boot_ins.S"
        boot_ins_S.write_text(".syntax unified\n.thumb\n.cpu cortex-a9\nmov.w r1, #0x6000\nmov.w r2, #0x6000\n", encoding="ascii")
        boot_ins_o = work / "boot_ins.o"
        run_cmd([zig, "cc", "-target", "thumb-freestanding-eabihf", "-mcpu=cortex_a9", "-mthumb", "-c", str(boot_ins_S), "-o", str(boot_ins_o)])
        b_code = ELFFile(io.BytesIO(boot_ins_o.read_bytes())).get_section_by_name(".text").data()
        mov_r1_6000, mov_r2_6000 = b_code[:4], b_code[4:8]

    cp_out = bytearray(raw)
    cp_out[CP_RX_LO - CP_BASE:CP_RX_LO - CP_BASE + len(rx_data)] = rx_data
    cp_out[CP_GATE_LO - CP_BASE:CP_GATE_LO - CP_BASE + len(gate_data)] = gate_data

    # Extend r320_boot_check if present on R356-derived CP
    if cp_out[0x110FAE - CP_BASE:0x110FB2 - CP_BASE] == bytes.fromhex("4ff44051"):
        combined_rx_crc = zlib.crc32(cp_out[CP_RX_LO - CP_BASE:0x110000 - CP_BASE])
        cp_out[0x110FAE - CP_BASE:0x110FB2 - CP_BASE] = mov_r1_6000
        cp_out[0x110FBE - CP_BASE:0x110FC2 - CP_BASE] = mov_r2_6000
        struct.pack_into("<II", cp_out, 0x110FE4 - CP_BASE, CP_RX_LO, combined_rx_crc)

    nop2 = bytes.fromhex("00bf")
    hook_specs = [
        (0x3042E8, "f0b503af", "og_gate_cmd4000_main", 0),
        (0x30C414, "f0b503af", "og_gate_cmd4000_pre", 0),
        (0x2559D8, "45f6c860c0f2bf007047", "og_gate_sgc_880l", 3),
        (0x255EBA, "46f68020c0f2bf007047", "og_gate_sgc_880r", 3),
        (0x255E2E, "47f23860c0f2bf007047", "og_gate_sgc_8c0l", 3),
        (0x255F42, "48f2f010c0f2bf007047", "og_gate_sgc_8c0r", 3),
        (0x89AA92, "44f21c02c0f2fb0252f82110", "og_gate_s0_a", 4),
        (0x89ACCE, "44f21c02c0f2fb0252f82030087852f82010", "og_gate_s0_b", 7),
        (0x86FC0A, "dcf81820", "og_gate_s4_a", 0),
        (0x87154E, "806901eb4101", "og_gate_s4_b", 1),
        (0x89B002, "03460020", "og_gate_drec_get1", 0),
        (0x89B01A, "034649f2d850", "og_gate_drec_get2", 1),
        (0x348EA4, "f0b503af", "og_gate_drec_build", 0),
        (0x1E4BA0, "062aecd2", "og_gate_vdf_fit", 0),
        (0x128558, "4bf2605200eb8000c0f2d702", "og_gate_af0", 4),
        (0x128E28, "4bf2d85241ea8101c0f2d702", "og_gate_af1", 4),
        (0x12994A, "4bf2506205eb8501c0f2d702", "og_gate_af2", 4),
        (0x430DA2, "4cf6a812c0f24312127c", "og_gate_split", 3),
        (0x431888, "d0f88c10", "og_gate_memid", 0),
        (0x4456B4, "d0f88800", "og_gate_outwh", 0),
    ]
    for va, expect_hex, gate_sym, n_nops in hook_specs:
        off = va - CP_BASE
        expect = bytes.fromhex(expect_hex)
        assert cp_out[off:off + len(expect)] == expect, (hex(va), cp_out[off:off + len(expect)].hex(), expect_hex)
        cp_out[off:off + len(expect)] = thumb_branch(va, syms[gate_sym], link=False) + nop2 * n_nops

    # ISP 405-point 3D-grid SRAM upload dedup (fixes 4K 60P Custom LUT white line; cold-boot safe via .og_cp_gates)
    for va, expect_hex, gate_sym in (
        (0x3D20B0, "09f3d1fa", "og_gate_lut_pre"),
        (0x3D20EC, "09f3fdfa", "og_gate_lut_dedup"),
    ):
        off = va - CP_BASE
        expect = bytes.fromhex(expect_hex)
        assert cp_out[off:off + 4] == expect, (hex(va), cp_out[off:off + 4].hex(), expect_hex)
        cp_out[off:off + 4] = thumb_branch(va, syms[gate_sym], link=True)

    # Recompute 3 CP CRCs
    for crc_va, lo, hi in ((0xBA5A14, 0x120000, 0x128000), (0x11AFDC, 0x110020, 0x111000), (0xBA5A10, 0x118000, 0x11E000)):
        struct.pack_into("<I", cp_out, crc_va - CP_BASE, zlib.crc32(cp_out[lo - CP_BASE:hi - CP_BASE]))

    assert cp_out[CP_DATA_LO - CP_BASE:CP_DATA_HI - CP_BASE] == raw[CP_DATA_LO - CP_BASE:CP_DATA_HI - CP_BASE]
    assert cp_out[0:CP_RX_LO - CP_BASE] == raw[0:CP_RX_LO - CP_BASE]
    assert cp_out[0x0011C000 - CP_BASE:0x0011E000 - CP_BASE] == raw[0x0011C000 - CP_BASE:0x0011E000 - CP_BASE]

    output_cp.parent.mkdir(parents=True, exist_ok=True)
    output_cp.write_bytes(cp_out)
    return {"input_sha256": sha_bytes(raw), "output_sha256": sha_bytes(bytes(cp_out)), "rx_bytes": len(rx_data), "gate_bytes": len(gate_data)}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build OpenGate DmmCfg.bin, av-cam.bin and cpapp-b.bin.")
    parser.add_argument("--input-dmm", type=Path, help="Input DmmCfg.bin")
    parser.add_argument("--input-av", type=Path, help="Input av-cam.bin")
    parser.add_argument("--input-cp", type=Path, help="Input cpapp-b.bin")
    parser.add_argument("--out-dir", required=True, type=Path, help="Output directory")
    parser.add_argument("--zig", default=shutil.which("zig") or "zig", help="Path to zig executable")
    parser.add_argument("--no-ff-proxy-hooks", action="store_true", help="Omit FF 4K60/50P Real Proxy SRC0 hooks on av-cam.bin")
    args = parser.parse_args(argv)

    summary = {}
    if args.input_dmm:
        summary["dmmcfg"] = build_dmmcfg(args.input_dmm, args.out_dir / "DmmCfg.bin")
    if args.input_av:
        summary["avcam"] = build_avcam(args.input_av, args.out_dir / "av-cam.bin", args.zig, include_ff_proxy_hooks=not args.no_ff_proxy_hooks)
    if args.input_cp:
        summary["cp"] = build_cp(args.input_cp, args.out_dir / "cpapp-b.bin", args.zig)
    if not summary:
        parser.error("Provide at least one of --input-dmm, --input-av, or --input-cp")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
