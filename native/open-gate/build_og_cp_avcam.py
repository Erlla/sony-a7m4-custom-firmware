"""Build pure firmware-branch OpenGate + 3.5K OG/HD DmmCfg.bin, av-cam.bin and cpapp-b.bin.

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
CP_RX_LO = 0x0010A000      # Strictly above ARM cold-reset stack 0x108000..0x10a000 (sp=0x109f20)
CP_RX_HI = 0x0010D000
CP_GATE_LO = 0x00BA33E0    # Permanent .rodata AP=7 XN=0 dead zero padding (bank 1)
CP_GATE_HI = 0x00BA35F0
CP_GATE2_LO = 0x00BA6594   # Permanent .rodata AP=7 XN=0 dead zero padding (bank 2, 340 B)
CP_GATE2_HI = 0x00BA66E8
CP_GATE3_LO = 0x00F31E40   # Permanent .rodata tail AP=7 XN=0 dead zero padding (bank 3, 448 B)
CP_GATE3_HI = 0x00F32000
CP_LUT_RW_LO = 0x0011C000  # LUT runtime RW/XN=1 region — MUST remain 0 bytes modified
CP_LUT_RW_HI = 0x0011E000
CP_DATA_LO = 0x00F32000    # Stock CP .data RW range — MUST remain 0 bytes modified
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

    # Synthesize 58 legacy OG descriptors + 45 3.5K OG (3456x2304) descriptors:
    #   - 23 stock-cloned AVC rows (including 4 60p/50p 50M rows)
    #   - 16 stock-cloned HEVC 10-bit rows
    #   -  6 synthesized HEVC 60p/50p 140M/50M 10-bit rows (verbatim Sony 140M/50M HRD blocks)
    descs, hevc_profs, avc_profs = bytearray(), bytearray(), bytearray()
    for img, rows, key_off in ((av4k, r4k_a1, 0x100000), (av57, r57_a1, 0x200000)):
        for row in rows:
            rec = bytearray(img[0x38393C + row * 0x90:0x38393C + (row + 1) * 0x90])
            struct.pack_into("<I", rec, 0x28, struct.unpack_from("<I", rec, 0x28)[0] + key_off)
            descs.extend(rec)

    avc_key_to_row = {struct.unpack_from("<I", raw, 0x39BCCC + r * 0x100 + 0x20)[0]: r for r in range(374)}
    hevc_key_to_row = {struct.unpack_from("<I", raw, 0x3B32CC + r * 0x100 + 0x20)[0]: r for r in range(374)}
    r35_avc_pairs, r35_hevc_pairs = [], []
    for r in range(0x2B1):
        rec = raw[0x38393C + r * 0x90:0x38393C + (r + 1) * 0x90]
        w, h = struct.unpack_from("<HH", rec, 0x7E)
        codec, u04, u08, u0c, u10, u14, u18 = struct.unpack_from("<7I", rec, 0x00)
        k = struct.unpack_from("<I", rec, 0x28)[0]
        if (w, h) != (3840, 2160) or u04 != 0 or u0c != 0 or u08 not in (0, 1, 2, 3, 5):
            continue
        if codec == 4 and (u10 in (21, 23, 24, 26, 33) or (u10 == 34 and u08 in (0, 1))) and k in avc_key_to_row:
            r35_avc_pairs.append((r, avc_key_to_row[k]))
        elif codec == 14 and u18 == 1 and u10 in (21, 23, 24, 26, 34) and k in hevc_key_to_row:
            r35_hevc_pairs.append((r, hevc_key_to_row[k]))
    assert len(r35_avc_pairs) == 23 and len(r35_hevc_pairs) == 16, (len(r35_avc_pairs), len(r35_hevc_pairs))

    r35_hevc_synth_specs = [
        (443, 425, 24, 0x320001, "hevc_60p_140m_422_10b"),
        (444, 428, 24, 0x320002, "hevc_50p_140m_422_10b"),
        (554, 537, 34, 0x320003, "hevc_60p_50m_422_10b"),
        (555, 537, 34, 0x320004, "hevc_50p_50m_422_10b"),
        (572, 519, 34, 0x320005, "hevc_60p_50m_420_10b"),
        (573, 520, 34, 0x320006, "hevc_50p_50m_420_10b"),
    ]

    for a1_row, _ in r35_avc_pairs + r35_hevc_pairs:
        rec = bytearray(raw[0x38393C + a1_row * 0x90:0x38393C + (a1_row + 1) * 0x90])
        orig_key = struct.unpack_from("<I", rec, 0x28)[0]
        struct.pack_into("<I", rec, 0x28, orig_key + 0x300000)
        struct.pack_into("<HH", rec, 0x7E, 3456, 2304)
        descs.extend(rec)

    for base_a1, hrd_a1, target_u10, syn_key, _ in r35_hevc_synth_specs:
        rec = bytearray(raw[0x38393C + base_a1 * 0x90:0x38393C + (base_a1 + 1) * 0x90])
        hrd_desc = raw[0x38393C + hrd_a1 * 0x90:0x38393C + (hrd_a1 + 1) * 0x90]
        assert struct.unpack_from("<I", rec, 0x00)[0] == 14 and struct.unpack_from("<I", rec, 0x18)[0] == 1
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        assert struct.unpack_from("<I", hrd_desc, 0x00)[0] == 14 and struct.unpack_from("<I", hrd_desc, 0x10)[0] == target_u10
        assert struct.unpack_from("<I", rec, 0x28)[0] in hevc_key_to_row
        struct.pack_into("<I", rec, 0x10, target_u10)
        struct.pack_into("<I", rec, 0x28, syn_key)
        struct.pack_into("<HH", rec, 0x7E, 3456, 2304)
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

    for _, h_row in r35_hevc_pairs:
        rec = bytearray(raw[0x3B32CC + h_row * 0x100:0x3B32CC + (h_row + 1) * 0x100])
        orig_key = struct.unpack_from("<I", rec, 0x20)[0]
        struct.pack_into("<HH", rec, 0x04, 3456, 2304)
        struct.pack_into("<I", rec, 0x20, orig_key + 0x300000)
        struct.pack_into("<II", rec, 0x34, 3456, 2304)
        struct.pack_into("<I", rec, 0x4C, 5184)  # exact 1.5 * 3456
        struct.pack_into("<HH", rec, 0x8A, 3456, 2304)
        hevc_profs.extend(rec)
    for base_a1, hrd_a1, target_u10, syn_key, _ in r35_hevc_synth_specs:
        base_key = struct.unpack_from("<I", raw, 0x38393C + base_a1 * 0x90 + 0x28)[0]
        hrd_key = struct.unpack_from("<I", raw, 0x38393C + hrd_a1 * 0x90 + 0x28)[0]
        h_row = hevc_key_to_row[base_key]
        hrd_row = hevc_key_to_row[hrd_key]
        rec = bytearray(raw[0x3B32CC + h_row * 0x100:0x3B32CC + (h_row + 1) * 0x100])
        hrd_prof = raw[0x3B32CC + hrd_row * 0x100:0x3B32CC + (hrd_row + 1) * 0x100]
        struct.pack_into("<HH", rec, 0x04, 3456, 2304)
        struct.pack_into("<I", rec, 0x14, target_u10)
        struct.pack_into("<I", rec, 0x20, syn_key)
        struct.pack_into("<II", rec, 0x34, 3456, 2304)
        struct.pack_into("<I", rec, 0x4C, 5184)
        struct.pack_into("<HH", rec, 0x8A, 3456, 2304)
        rec[0xAC:0xC4] = hrd_prof[0xAC:0xC4]
        hevc_profs.extend(rec)
    for _, a_row in r35_avc_pairs:
        rec = bytearray(raw[0x39BCCC + a_row * 0x100:0x39BCCC + (a_row + 1) * 0x100])
        orig_key = struct.unpack_from("<I", rec, 0x20)[0]
        struct.pack_into("<HH", rec, 0x04, 3456, 2304)
        struct.pack_into("<I", rec, 0x20, orig_key + 0x300000)
        struct.pack_into("<II", rec, 0x34, 3456, 2304)
        struct.pack_into("<I", rec, 0x4C, 5184)
        struct.pack_into("<HH", rec, 0x8E, 3456, 2304)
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

    # Encoder DFS clock 4K width threshold: cmp w9, #0xf00 (3840) -> #0xd80 (3456) for 3.5K OG 60/50p
    for off in (0x1633C8, 0x171EF4):
        assert av_out[off:off + 4] == bytes.fromhex("3f013c71"), (hex(off), av_out[off:off + 4].hex())
        av_out[off:off + 4] = bytes.fromhex("3f013671")

    output_av.parent.mkdir(parents=True, exist_ok=True)
    output_av.write_bytes(av_out)
    return {
        "input_sha256": sha_bytes(raw),
        "output_sha256": sha_bytes(bytes(av_out)),
        "section_bytes": len(sec_data),
        "descriptors_count": 103,
        "hevc_profiles_count": 46,
        "avc_profiles_count": 57,
    }


def build_cp(input_cp: Path, output_cp: Path, zig: str, include_gamma_endpoints: bool = True) -> dict:
    raw = input_cp.read_bytes()
    assert not any(raw[CP_RX_LO - CP_BASE:CP_RX_HI - CP_BASE]), "CP RX cave 0x10a000..0x10d000 not zero"
    assert not any(raw[CP_GATE_LO - CP_BASE:CP_GATE_HI - CP_BASE]), "CP gate cave 0xba33e0..0xba35f0 not zero"
    assert not any(raw[CP_GATE2_LO - CP_BASE:CP_GATE2_HI - CP_BASE]), "CP gate2 cave 0xba6594..0xba66e8 not zero"
    assert not any(raw[CP_GATE3_LO - CP_BASE:CP_GATE3_HI - CP_BASE]), "CP gate3 cave 0xf31e40..0xf32000 not zero"
    assert not any(raw[0x114200 - CP_BASE:0x116300 - CP_BASE]), "CP RW cave 0x114200..0x116300 not zero"
    assert not any(raw[0x117020 - CP_BASE:0x117F00 - CP_BASE]), "CP RW cave 0x117020..0x117f00 not zero"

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
    # Extract only the 2 modified rows (row 9=PAL 0x880, row 10=NTSC 0x8c0) per table: 256 B vs 3840 B
    og_s2_rows = og_s2[9 * 20:11 * 20]
    og_s5_rows = og_s5[9 * 38:11 * 38]
    og_s10_rows = og_s10[9 * 38:11 * 38]
    og_s7_rows = og_s7[9 * 14:11 * 14]
    og_s9_rows = og_s9[9 * 18:11 * 18]

    # S4 (0xc3dc4c, 384 B) & lcdfill (3x120 B) are materialized dynamically into boot-zeroed RW
    assert m_4k_pal[0xC3DC86] == (bytes.fromhex("6e01"), bytes.fromhex("0000"))
    assert m_4k_ntsc[0xC3DC92] == (bytes.fromhex("6e01"), bytes.fromhex("0000"))
    lcd_map = {int(s["ram_address"], 16): (bytes.fromhex(s["old"]), bytes.fromhex(s["new"])) for s in d_lcdfill["sites"]}
    for base_addr in (0xD7B560, 0xD7B5D8, 0xD7B650):
        buf = raw[base_addr - CP_BASE:base_addr - CP_BASE + 120]
        for rel, exp_new in ((0x40, b"\x00\x00\x00\x00"), (0x44, b"\x80\x02\xe0\x01")):
            old_b, new_b = lcd_map[base_addr + rel]
            assert buf[rel:rel + 4] == old_b and new_b == exp_new, hex(base_addr + rel)
        assert struct.unpack_from("<4h", buf, 0x18) == (0, 60, 640, 360)
        assert struct.unpack_from("<4h", buf, 0x68) == (0, 60, 640, 360)

    offs_bytes = struct.pack("<26H", *stored["families"]["ntsc"]["offsets_in_record"])
    ntsc_new = bytes.fromhex(stored["families"]["ntsc"]["new"])
    pal_new = bytes.fromhex(stored["families"]["pal"]["new"])

    # Dedicated 0x5002 NTSC 24p B0_time (H=375, V=4004 < 4096, dither=0 -> 47.952048 Hz / 2 = 23.976024 fps)
    # and exact 52-byte CP_DRIVE_RECORD delta keeping 12-bit SHR counter below 4096 at fast shutters.
    b0_time_5002_24p = struct.pack("<IIBBBBIIBBBB", 375, 4004, 0, 0, 0, 0, 375, 4004, 0, 0, 0, 0)
    drec_5002_24p_offs = [
        36, 40, 41, 44, 45, 46, 48, 52, 53, 56, 57, 58, 172, 173, 176, 177, 184,
        185, 194, 195, 196, 197, 204, 205, 206, 228, 229, 230, 232, 233, 234, 236,
        237, 272, 273, 276, 277, 284, 285, 294, 295, 296, 297, 304, 305, 306, 328,
        329, 330, 332, 334, 336,
    ]
    drec_5002_24p_new = bytes([
        0x77, 0xA4, 0x0F, 0x00, 0x00, 0x00, 0x77, 0xA4, 0x0F, 0x00, 0x00, 0x00,
        0xD6, 0x24, 0x6B, 0x0A, 0x80, 0x2C, 0xD2, 0x07, 0xD2, 0x07, 0x2B, 0x76,
        0x51, 0xDB, 0x14, 0xED, 0x2B, 0x0C, 0xED, 0x2B, 0x0C, 0xD6, 0x24, 0x6B,
        0x0A, 0x40, 0x1F, 0xD2, 0x07, 0xD2, 0x07, 0x2B, 0x76, 0x51, 0xDB, 0x14,
        0x2D, 0x81, 0x2D, 0x81,
    ])
    drec_5002_24p_offs_bytes = struct.pack("<52H", *drec_5002_24p_offs)

    with tempfile.TemporaryDirectory(prefix="og_cp_") as tmp:
        work = Path(tmp)
        ro_lines = ['    .section .og_cp_tables, "a", %progbits']
        for sym, blob, align in (
            ("og_sgc_delta_4k", sgc_delta_4k, 4),
            ("og_sgc_delta_57k_l", sgc_delta_57k_l, 4),
            ("og_sgc_delta_57k_r", sgc_delta_57k_r, 4),
            ("og_s2_rows", og_s2_rows, 4),
            ("og_s5_rows", og_s5_rows, 4),
            ("og_s10_rows", og_s10_rows, 4),
            ("og_s7_rows", og_s7_rows, 4),
            ("og_s9_rows", og_s9_rows, 4),
            ("og_5002_24p_b0_time", b0_time_5002_24p, 4),
            ("og_stored_offsets", offs_bytes, 2),
            ("og_stored_ntsc_new", ntsc_new, 1),
            ("og_stored_pal_new", pal_new, 1),
            ("og_5002_24p_offsets", drec_5002_24p_offs_bytes, 2),
            ("og_5002_24p_new", drec_5002_24p_new, 1),
        ):
            emit_asm_bytes(ro_lines, sym, blob, align=align)
        cp_ro_S = work / "og_cp_tables.S"
        cp_ro_S.write_text("\n".join(ro_lines) + "\n", encoding="ascii")

        cp_ret_targets = {
            "cp_ret_3042ec": 0x003042ED, "cp_ret_30c418": 0x0030C419,
            "cp_ret_89aa9e": 0x0089AA9F, "cp_ret_89ace0": 0x0089ACE1,
            "cp_ret_86fc0e": 0x0086FC0F, "cp_ret_871554": 0x00871555,
            "cp_ret_89b006": 0x0089B007, "cp_ret_89b020": 0x0089B021,
            "cp_ret_348ea8": 0x00348EA9, "cp_ret_1e4b7c": 0x001E4B7D,
            "cp_ret_1e4da4": 0x001E4DA5, "cp_ret_5b08b6": 0x005B08B7,
            "cp_ret_128564": 0x00128565, "cp_ret_128e34": 0x00128E35,
            "cp_ret_129956": 0x00129957, "cp_ret_430dac": 0x00430DAD,
            "cp_ret_43188c": 0x0043188D, "cp_ret_4319f2": 0x004319F3,
            "cp_ret_4456b8": 0x004456B9, "cp_fn_110180": 0x00110181,
            "cp_fn_446d7c": 0x00446D7D, "cp_fn_113b48": 0x00113B49,
            "cp_fn_464ce8": 0x00464CE9, "cp_fn_44b8d8": 0x0044B8D9,
            "cp_ret_4302a2": 0x004302A3, "cp_ret_430a34": 0x00430A35,
            "cp_ret_430b68": 0x00430B69, "cp_ret_a1c7d4": 0x00A1C7D5,
            "cp_ret_89b040": 0x0089B041, "cp_ret_10eb34": 0x0010EB35,
            "cp_fn_6db656": 0x006DB657, "cp_fn_6db6ea": 0x006DB6EB,
            "cp_ret_4458f6": 0x004458F7, "cp_ret_445dea": 0x00445DEB,
            "cp_ret_445e76": 0x00445E77, "cp_ret_a1e49e": 0x00A1E49F,
            "cp_ret_a1e522": 0x00A1E523, "cp_ret_9ffce2": 0x009FFCE3,
            "cp_fn_a1b8d8": 0x00A1B8D9, "cp_fn_42f000": 0x0042F001,
            "cp_fn_7d9472": 0x007D9473, "cp_ret_7dda98": 0x007DDA99,
            "cp_fn_7dc8ee": 0x007DC8EF, "cp_fn_10d272": 0x0010D273,
            "cp_fn_11b680": 0x0011B681, "cp_fn_110020": 0x00110021,
            "cp_fn_11a690": 0x0011A691, "cp_fn_112906": 0x00112907,
            "cp_fn_113138": 0x00113139, "cp_fn_113214": 0x00113215,
            "cp_fn_a21354": 0x00A21355,
        }
        cp_ld = work / "og_cp.ld"
        cp_ld.write_text(
            "\n".join(f"{k} = {v:#x};" for k, v in cp_ret_targets.items())
            + f'\nSECTIONS {{\n  .og_cp_rx {CP_RX_LO:#x} : {{ KEEP(*(.og_cp_entry)) *(.text*) *(.rodata*) . = ALIGN(4); KEEP(*(.og_cp_tables)) }}\n'
            + f'  ASSERT(. <= {CP_RX_HI:#x}, "CP RX cave overflow")\n'
            + f'  .og_cp_gates {CP_GATE_LO:#x} : {{ KEEP(*(.og_cp_gates)) }}\n'
            + f'  ASSERT(. <= {CP_GATE_HI:#x}, "CP gates cave overflow")\n'
            + f'  .og_cp_gates2 {CP_GATE2_LO:#x} : {{ KEEP(*(.og_cp_gates2)) }}\n'
            + f'  ASSERT(. <= {CP_GATE2_HI:#x}, "CP gates2 cave overflow")\n'
            + f'  .og_cp_gates3 {CP_GATE3_LO:#x} : {{ KEEP(*(.og_cp_gates3)) *(.og_cp_gates3_code) }}\n'
            + f'  ASSERT(. <= {CP_GATE3_HI:#x}, "CP gates3 cave overflow")\n'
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
            "og_gate_lv_mode", "og_gate_rec24_mode", "og_gate_rec30_mode",
            "og_gate_rec60_mode", "og_gate_time_get",
            "og_gate_aspect_55a4", "og_gate_aspect_a38a", "og_gate_aspect_a38b",
            "og_gate_is_same_mode", "og_gate_is_sensor_compat", "og_gate_commit_24p",
            "og_gate_vdf_rect", "og_gate_track_box", "og_gate_clk_guard", "og_gate_clk_ctl",
            "og_gate_ddx_load", "og_gate_ddx_update", "og_gate_ddx_clear_user", "og_gate_proxy_tcalc",
            "og_hot_wrap_446d7c", "og_hot_wrap_464ce8",
            "og_cp_is_ff_or_35k_movie",
            "og_cp_r353_mode_5002", "og_cp_r349_sgc_5002", "og_cp_r348_post_4455a4",
            "og_cp_r356_post_commit_match",
            "og_hot_r350_imyco1_tail", "og_proxy_frame",
            "og_hot_r356_on_enqueue", "og_hot_r356_on_dequeue", "og_hot_r356_on_reply_done",
            "og_hot_r356_yc_mode_id_tail",
            "og_cp_r356_yc_capture_hold", "og_cp_r356_yc_commit_live", "og_cp_r356_on_commit",
            "og_cp_r356_4slot_proxy", "og_cp_r356_tcalc_proxy",
            "og_cp_ddx_project", "og_cp_ddx_load_hook", "og_cp_ddx_invalidate_obj",
        ]
        cp_elf = work / "og_cp.elf"
        run_cmd([
            zig, "cc", "-target", "thumb-freestanding-eabihf", "-mcpu=cortex_a9",
            "-mthumb", "-Oz", "-g", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-nostdlib", "-Wall", "-Wextra", "-Werror",
            "-Wl,--build-id=none,-e,og_hot_cmd4000_main",
            *(f"-Wl,-u,{s}" for s in gate_syms),
            "-Wl,-T," + str(cp_ld),
            str(HERE / "og_cp_gates.S"), str(HERE / "og_cp_branch.c"), str(HERE / "og_cp_ddx.c"), str(cp_ro_S),
            "-o", str(cp_elf),
        ])
        elf = ELFFile(io.BytesIO(cp_elf.read_bytes()))
        syms = {s.name: int(s["st_value"]) for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        rx_data = elf.get_section_by_name(".og_cp_rx").data()
        gate_data = elf.get_section_by_name(".og_cp_gates").data()
        gate2_data = elf.get_section_by_name(".og_cp_gates2").data()
        gate3_data = elf.get_section_by_name(".og_cp_gates3").data()

        boot_ins_S = work / "boot_ins.S"
        boot_ins_S.write_text(".syntax unified\n.thumb\n.cpu cortex-a9\nmov.w r1, #0x6000\nmov.w r2, #0x6000\n", encoding="ascii")
        boot_ins_o = work / "boot_ins.o"
        run_cmd([zig, "cc", "-target", "thumb-freestanding-eabihf", "-mcpu=cortex_a9", "-mthumb", "-c", str(boot_ins_S), "-o", str(boot_ins_o)])
        b_code = ELFFile(io.BytesIO(boot_ins_o.read_bytes())).get_section_by_name(".text").data()
        mov_r1_6000, mov_r2_6000 = b_code[:4], b_code[4:8]

        gamma_slot_writes: list[tuple[int, int, bytes, dict]] = []
        if include_gamma_endpoints:
            gamma_dir = HERE.parent / "custom-lut" / "gamma-endpoints"
            gamma_src = gamma_dir / "cp_gamma_endpoints.c"
            gamma_ld = gamma_dir / "cp_gamma.ld"
            gamma_elf_path = work / "cp_gamma_endpoints.elf"
            run_cmd([
                zig, "cc", "-target", "thumb-freestanding-eabihf", "-mcpu=cortex_a9",
                "-mthumb", "-mno-unaligned-access", "-Oz", "-g", "-std=c11",
                "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                "-nostdlib", "-Wall", "-Wextra", "-Werror",
                "-Wl,--build-id=none,-e,cp_p6n_validate_pair",
                "-Wl,-u,cp_live_valid_part0", "-Wl,-u,cp_p6n_validate_pair", "-Wl,-u,cp_gamma_valid",
                "-Wl,-T," + str(gamma_ld),
                str(gamma_src),
                "-o", str(gamma_elf_path),
            ])
            g_elf = ELFFile(io.BytesIO(gamma_elf_path.read_bytes()))
            g_syms = {s.name: int(s["st_value"]) for s in g_elf.get_section_by_name(".symtab").iter_symbols() if s.name}
            g_undef = [
                s.name for s in g_elf.get_section_by_name(".symtab").iter_symbols()
                if s.name and s["st_shndx"] == "SHN_UNDEF"
            ]
            assert not g_undef, f"Undefined CP gamma symbols: {g_undef}"
            for sec_name, lo, hi, entry_sym in (
                (".cp_gamma_live", 0x00126070, 0x0012610C, "cp_live_valid_part0"),
                (".cp_gamma_p6", 0x001262A8, 0x001264EC, "cp_p6n_validate_pair"),
                (".cp_gamma_photo", 0x00126710, 0x00126818, "cp_gamma_valid"),
            ):
                assert g_syms[entry_sym] == (lo | 1), (entry_sym, hex(g_syms[entry_sym]), hex(lo | 1))
                sec = g_elf.get_section_by_name(sec_name)
                data = sec.data()
                slot_len = hi - lo
                assert sec["sh_addr"] == lo and len(data) <= slot_len and len(data) % 2 == 0, (
                    sec_name, len(data), slot_len
                )
                padded = data + bytes.fromhex("00bf") * ((slot_len - len(data)) // 2)
                gamma_slot_writes.append((lo, hi, padded, {
                    "section": sec_name,
                    "entry": entry_sym,
                    "va": hex(lo),
                    "limit": hex(hi),
                    "code_bytes": len(data),
                    "slot_bytes": slot_len,
                }))

    cp_out = bytearray(raw)
    cp_out[CP_RX_LO - CP_BASE:CP_RX_LO - CP_BASE + len(rx_data)] = rx_data
    cp_out[CP_GATE_LO - CP_BASE:CP_GATE_LO - CP_BASE + len(gate_data)] = gate_data
    cp_out[CP_GATE2_LO - CP_BASE:CP_GATE2_LO - CP_BASE + len(gate2_data)] = gate2_data
    cp_out[CP_GATE3_LO - CP_BASE:CP_GATE3_LO - CP_BASE + len(gate3_data)] = gate3_data

    # Direct RX hooks inside 0x10a000..0x110000 BEFORE computing combined_rx_crc (R356-derived CP)
    for va, expect_hex, sym_name, link in (
        (0x10EB28, "46f6e021", "og_cp_is_ff_or_35k_movie", False),
        (0x10FEAC, "fef7dffe", "og_cp_r348_post_4455a4", True),
        (0x10FEBC, "fef799fd", "og_cp_r349_sgc_5002", True),
        (0x10E85C, "0cf010ff", "og_proxy_frame", True),
        (0x10E87C, "4ff46f60", "og_hot_r350_imyco1_tail", False),
    ):
        off = va - CP_BASE
        assert cp_out[off:off + 4] == bytes.fromhex(expect_hex), (hex(va), cp_out[off:off + 4].hex())
        cp_out[off:off + 4] = thumb_branch(va, syms[sym_name], link=link)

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
        (0x1E4B78, "02468a42", "og_gate_vdf_fit", 0),
        (0x128558, "4bf2605200eb8000c0f2d702", "og_gate_af0", 4),
        (0x128E28, "4bf2d85241ea8101c0f2d702", "og_gate_af1", 4),
        (0x12994A, "4bf2506205eb8501c0f2d702", "og_gate_af2", 4),
        (0x430DA2, "4cf6a812c0f24312127c", "og_gate_split", 3),
        (0x431888, "d0f88c10", "og_gate_memid", 0),
        (0x4456B4, "d0f88800", "og_gate_outwh", 0),
        (0x43029C, "40461bf01bfb", "og_gate_lv_mode", 1),
        (0x430A30, "f0b503af", "og_gate_rec24_mode", 0),
        (0x430B64, "f0b503af", "og_gate_rec30_mode", 0),
        (0xA1C7D0, "f0b503af", "og_gate_rec60_mode", 0),
        (0x89B03A, "034649f69000", "og_gate_time_get", 1),
        (0x4458F2, "f06f0728", "og_gate_aspect_55a4", 0),
        (0x445DE6, "daf87c30", "og_gate_aspect_a38a", 0),
        (0x445E72, "daf87c00", "og_gate_aspect_a38b", 0),
        (0xA1E49A, "0a680368", "og_gate_is_same_mode", 0),
        (0xA1E51E, "d0b502af", "og_gate_is_sensor_compat", 0),
        (0x9FFCDE, "f0b503af", "og_gate_commit_24p", 0),
        (0x1E4DA0, "80b56f46", "og_gate_vdf_rect", 0),
        (0x5B08B2, "f0b503af", "og_gate_track_box", 0),
        (0x7DDA94, "f0b503af", "og_gate_ddx_update", 0),
    ]
    for va, expect_hex, gate_sym, n_nops in hook_specs:
        off = va - CP_BASE
        expect = bytes.fromhex(expect_hex)
        assert cp_out[off:off + len(expect)] == expect, (hex(va), cp_out[off:off + len(expect)].hex(), expect_hex)
        cp_out[off:off + len(expect)] = thumb_branch(va, syms[gate_sym], link=False) + nop2 * n_nops

    # R356 hot-slot wrappers (cold slots untouched)
    for va, expect_hex, sym_name in (
        (0xA305B0, "95e81000", "og_cp_r353_mode_5002"),
        (0x44B8E0, "81011100", "og_hot_wrap_446d7c"),
        (0xBA5BA8, "493b1100", "og_hot_wrap_464ce8"),
    ):
        off = va - CP_BASE
        assert cp_out[off:off + 4] == bytes.fromhex(expect_hex), (hex(va), cp_out[off:off + 4].hex())
        cp_out[off:off + 4] = struct.pack("<I", syms[sym_name] | 1)

    # Non-CMD4000 isolation, repeat-commit 0x5002 preservation, native CP SRC2 proxy, 3D-grid dedup, ClockControl & DDX hooks
    for va, expect_hex, sym_name, link in (
        (0x11231C, "fdf780fe", "og_hot_r356_on_enqueue", True),
        (0x112EC6, "07f0e3fb", "og_hot_r356_on_dequeue", True),
        (0x112EF0, "fff709fd", "og_hot_r356_on_reply_done", True),
        (0x113EFC, "46f6e025", "og_hot_r356_yc_mode_id_tail", False),
        (0x113320, "07f096fd", "og_cp_r356_yc_capture_hold", True),
        (0x1133BA, "07f097fd", "og_cp_r356_yc_commit_live", True),
        (0x11A78C, "f8f7d0fd", "og_cp_r356_on_commit", True),
        (0x110B8C, "02f0d4fa", "og_cp_r356_4slot_proxy", True),
        (0x113AEE, "fff791fb", "og_cp_r356_tcalc_proxy", True),
        (0x44B7C0, "d5f1c8f5", "og_gate_proxy_tcalc", True),
        (0x3D20B0, "09f3d1fa", "og_gate_lut_pre", True),
        (0x3D20EC, "09f3fdfa", "og_gate_lut_dedup", True),
        (0x449274, "d2f130f3", "og_gate_clk_guard", True),
        (0x44E392, "e0f735fe", "og_gate_clk_ctl", True),
        (0x7D9EA6, "fff7e4fa", "og_gate_ddx_load", True),
        (0x7DA8B2, "02f01cf8", "og_gate_ddx_clear_user", True),
    ):
        off = va - CP_BASE
        expect = bytes.fromhex(expect_hex)
        assert cp_out[off:off + 4] == expect, (hex(va), cp_out[off:off + 4].hex(), expect_hex)
        cp_out[off:off + 4] = thumb_branch(va, syms[sym_name], link=link)

    # Variable Gamma endpoints: in-place replacement inside 0x120000..0x128000 (covered by CRC 0xba5a14)
    for lo, hi, padded, _ in gamma_slot_writes:
        cp_out[lo - CP_BASE:hi - CP_BASE] = padded

    # Recompute 3 CP CRCs + R356 HEAD payload/header CRCs @ 0x110018
    for crc_va, lo, hi in ((0xBA5A14, 0x120000, 0x128000), (0x11AFDC, 0x110020, 0x111000), (0xBA5A10, 0x118000, 0x11E000)):
        struct.pack_into("<I", cp_out, crc_va - CP_BASE, zlib.crc32(cp_out[lo - CP_BASE:hi - CP_BASE]))
    hdr_list = list(struct.unpack_from("<8I", cp_out, 0x110000 - CP_BASE))
    if hdr_list[2] == 0x2FB2:
        hdr_list[6] = zlib.crc32(cp_out[0x111000 - CP_BASE:0x111000 - CP_BASE + hdr_list[2]])
        hdr_list[7] = zlib.crc32(struct.pack("<7I", *hdr_list[:7]))
        struct.pack_into("<2I", cp_out, 0x110018 - CP_BASE, hdr_list[6], hdr_list[7])

    assert cp_out[CP_DATA_LO - CP_BASE:CP_DATA_HI - CP_BASE] == raw[CP_DATA_LO - CP_BASE:CP_DATA_HI - CP_BASE]
    assert cp_out[0:CP_RX_LO - CP_BASE] == raw[0:CP_RX_LO - CP_BASE]
    assert cp_out[CP_LUT_RW_LO - CP_BASE:CP_LUT_RW_HI - CP_BASE] == raw[CP_LUT_RW_LO - CP_BASE:CP_LUT_RW_HI - CP_BASE]

    output_cp.parent.mkdir(parents=True, exist_ok=True)
    output_cp.write_bytes(cp_out)
    return {
        "input_sha256": sha_bytes(raw),
        "output_sha256": sha_bytes(bytes(cp_out)),
        "rx_bytes": len(rx_data),
        "gate_bytes": len(gate_data),
        "gate2_bytes": len(gate2_data),
        "gate3_bytes": len(gate3_data),
        "gamma_endpoint_slots": [meta for _, _, _, meta in gamma_slot_writes],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build OpenGate + 3.5K OG/HD DmmCfg.bin, av-cam.bin and cpapp-b.bin.")
    parser.add_argument("--input-dmm", type=Path, help="Input DmmCfg.bin")
    parser.add_argument("--input-av", type=Path, help="Input av-cam.bin")
    parser.add_argument("--input-cp", type=Path, help="Input cpapp-b.bin")
    parser.add_argument("--out-dir", required=True, type=Path, help="Output directory")
    parser.add_argument("--zig", default=shutil.which("zig") or "zig", help="Path to zig executable")
    parser.add_argument("--no-ff-proxy-hooks", action="store_true", help="Omit FF 4K60/50P Real Proxy SRC0 hooks on av-cam.bin")
    parser.add_argument("--no-gamma-endpoints", action="store_true", help="Omit variable LUT Gamma endpoint in-place replacement on cpapp-b.bin")
    args = parser.parse_args(argv)

    summary = {}
    if args.input_dmm:
        summary["dmmcfg"] = build_dmmcfg(args.input_dmm, args.out_dir / "DmmCfg.bin")
    if args.input_av:
        summary["avcam"] = build_avcam(args.input_av, args.out_dir / "av-cam.bin", args.zig, include_ff_proxy_hooks=not args.no_ff_proxy_hooks)
    if args.input_cp:
        summary["cp"] = build_cp(args.input_cp, args.out_dir / "cpapp-b.bin", args.zig, include_gamma_endpoints=not args.no_gamma_endpoints)
    if not summary:
        parser.error("Provide at least one of --input-dmm, --input-av, or --input-cp")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
