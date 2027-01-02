"""Build pure firmware-branch OpenGate + 3.5K/5.8K/3.2K 100p/S35 4K 3:2 + S&Q +
Native 17^3 VFX MLUT 3D-LUT + Cine EI + DCAL + WFM2 + HSB + CDNG + Custom Log
(ARRI/RED/V-Log/F-Log2/F-Log2 C) + LensWB + Bulb Timer + Fast E-Shutter + LTC TC
DmmCfg.bin, av-cam.bin and cpapp-b.bin.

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
AV_CAVE_HI = 0xD00000

CP_BASE = 0x00108000
CP_RX_LO = 0x0010A000      # Strictly above ARM cold-reset stack 0x108000..0x10a000 (sp=0x109f20)
CP_RX_HI = 0x0010D000
CP_GATE_LO = 0x00BA33E0    # Permanent .rodata AP=7 XN=0 dead zero padding (bank 1)
CP_GATE_HI = 0x00BA35F0
CP_GATE2_LO = 0x00BA6594   # Permanent .rodata AP=7 XN=0 dead zero padding (bank 2, 340 B)
CP_GATE2_HI = 0x00BA66E8
CP_GATE3_LO = 0x00F31E40   # Permanent .rodata tail AP=7 XN=0 dead zero padding (bank 3, 368 B before .cdng_gates @ 0xf31fb0)
CP_GATE3_HI = 0x00F31FB0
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


def arm_branch(pc: int, target: int, link: bool = True) -> bytes:
    disp = target - (pc + 8)
    assert disp % 4 == 0 and -(1 << 25) <= disp < (1 << 25), (hex(pc), hex(target))
    imm24 = (disp >> 2) & 0x00FFFFFF
    return struct.pack("<I", (0xEB000000 if link else 0xEA000000) | imm24)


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


# Method 31 shutter angle, CP side (../shutter-angle/shutter_angle_cp.S): Sony's set_shut_drive handler takes an
# absolute shutter code (flag 0xA5) into the exposure function's dormant override word, and the bank path's exit runs
# that override block too. The code goes in a zero gap of the permanent 0xBAxxxx code segment, between a literal pool
# ending at 0x00ba4980 and the function at 0x00ba4a00.
SHUTTER_ANGLE_CP_CAVE = (0x00BA4980, 0x00BA4A00)
SHUTTER_ANGLE_CP_BINDINGS = {"shutter_angle_cp_override": 0x0148B9BE, "shutter_angle_cp_drive_cont": 0x00305104}
# (site, preimage, branch target: a symbol of the module or an absolute VA); each becomes a Thumb-2 B.W.
SHUTTER_ANGLE_CP_PATCHES = (
    (0x00305100, "4ef2d05c", "shutter_angle_cp_drive"),  # set_shut_drive handler entry, `movw ip, #0xe5d0`
    (0x002E6752, "fff72db9", 0x002E5982),                # bank path exit `b.w 0x2e59b0` -> Sony's override block
)


def build_shutter_angle_cp(cp: bytearray, zig: str) -> dict:
    """Assemble shutter_angle_cp.S into SHUTTER_ANGLE_CP_CAVE of `cp` and write SHUTTER_ANGLE_CP_PATCHES, each checked
    against its stock bytes. Touches nothing that a CRC covers."""
    lo, hi = SHUTTER_ANGLE_CP_CAVE
    assert not any(cp[lo - CP_BASE:hi - CP_BASE]), f"shutter angle CP cave {lo:#x}..{hi:#x} not zero"
    src = HERE.parent / "shutter-angle" / "shutter_angle_cp.S"
    with tempfile.TemporaryDirectory(prefix="shutter_angle_cp_") as tmp:
        ld, elf_path = Path(tmp) / "shutter_angle_cp.ld", Path(tmp) / "shutter_angle_cp.elf"
        ld.write_text(
            "".join(f"{k} = {v:#x};\n" for k, v in SHUTTER_ANGLE_CP_BINDINGS.items())
            + f"SECTIONS {{\n  .text {lo:#x} : {{ *(.text*) }}\n"
            + f'  ASSERT(. <= {hi:#x}, "shutter angle CP cave overflow")\n'
            + "  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.note*) *(.comment*) }\n}\n",
            encoding="ascii",
        )
        run_cmd([zig, "cc", "-target", "thumb-freestanding-eabi", "-mcpu=cortex_a9-neon-vfp3", "-nostdlib",
                 "-Wl,--build-id=none", "-Wl,-e,shutter_angle_cp_drive", "-Wl,-T," + str(ld), str(src),
                 "-o", str(elf_path)])
        elf = ELFFile(io.BytesIO(elf_path.read_bytes()))
        syms = {s.name: int(s["st_value"]) for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        code = elf.get_section_by_name(".text").data()
    assert syms["shutter_angle_cp_drive"] & ~1 == lo and lo + len(code) <= hi
    cp[lo - CP_BASE:lo - CP_BASE + len(code)] = code
    for va, expect_hex, target in SHUTTER_ANGLE_CP_PATCHES:
        assert cp[va - CP_BASE:va - CP_BASE + 4] == bytes.fromhex(expect_hex), f"shutter angle CP site {va:#x}"
        cp[va - CP_BASE:va - CP_BASE + 4] = thumb_branch(va, syms[target] if isinstance(target, str) else target)
    return {"code_bytes": len(code), "sites": [hex(va) for va, _, _ in SHUTTER_ANGLE_CP_PATCHES]}


def build_dmmcfg(input_dmm: Path, output_dmm: Path) -> dict:
    """Apply dmmwb4688_v1 (if stock) + HSB Pool 0x0b/0x0c expansion + dedicated Pool 0xaa (8 x 28.875 MB on parent 0x712) for 5.7K OG 0x43f."""
    raw = input_dmm.read_bytes()
    assert len(raw) == 42976, f"Unexpected DmmCfg.bin size: {len(raw)}"
    work = bytearray(raw)

    dmm_design = read_json(DESIGNS / "dmmwb4688_v1.json")
    for p in dmm_design["sites"]:
        off = int(p["file_offset_of_the_same_field"], 16)
        old_b = bytes.fromhex(p["old"])
        new_b = bytes.fromhex(p["new"])
        cur = bytes(work[off:off + len(old_b)])
        if cur == old_b:
            work[off:off + len(new_b)] = new_b
        elif cur != new_b:
            raise ValueError(f"DmmCfg.bin mismatch at {hex(off)}: {cur.hex()}")

    assert struct.unpack_from("<I", work, 0xA18C)[0] == 0x00000446
    assert struct.unpack_from("<I", work, 0xA194)[0] == 0x00000587
    assert struct.unpack_from("<I", work, 0xA33C)[0] == 0x00000498
    assert struct.unpack_from("<I", work, 0xA344)[0] == 0x000005F2

    pos = 0x190
    all_pool_keys: set[int] = set()
    pool_count = 0
    p0b_ins = p0c_ins = None
    p0b_entry = p0c_entry = None
    p0b_entries_all = p0c_entries_all = None
    while True:
        _, _, parent, pid = struct.unpack_from("<4I", work, pos)
        if parent == 0xFFFFFFFF:
            end_pools_off = pos
            break
        pool_count += 1
        cur = pos + 80
        ents = []
        while True:
            e = struct.unpack_from("<5I", work, cur)
            e_off = cur
            cur += 20
            if e[2] == 0xFFFFFFFF:
                break
            all_pool_keys.add(e[2])
            ents.append((e_off, e))
        if pid == 0x0B:
            ks = [(o, e) for o, e in ents if e[2] == 0x006A]
            assert len(ks) == 7 and all(e == (0, 8, 0x006A, 0x0002F000, 0x10F) for _, e in ks)
            p0b_ins = ks[-1][0] + 20
            p0b_entry = struct.pack("<5I", *ks[0][1])
            last_i = max(idx for idx, (_, e) in enumerate(ents) if e[2] == 0x006A)
            p0b_entries_all = [e for _, e in ents[:last_i + 1]] + [ks[0][1]] * 3 + [e for _, e in ents[last_i + 1:]]
        elif pid == 0x0C:
            ks = [(o, e) for o, e in ents if e[2] == 0x0203]
            assert len(ks) == 4 and all(e == (0, 8, 0x0203, 0x002AA000, 0x10F) for _, e in ks)
            p0c_ins = ks[-1][0] + 20
            p0c_entry = struct.pack("<5I", *ks[0][1])
            last_i = max(idx for idx, (_, e) in enumerate(ents) if e[2] == 0x0203)
            p0c_entries_all = [e for _, e in ents[:last_i + 1]] + [ks[0][1]] * 3 + [e for _, e in ents[last_i + 1:]]
        pos = cur
    assert end_pools_off == 0x922C and pool_count == 169
    assert p0b_ins == 0x1DB0 and p0c_ins == 0x251C and p0b_ins < p0c_ins < end_pools_off
    assert 0x8FF not in all_pool_keys

    # Verify exact Sony alignment calculator (0x00afef78) for expanded Pool 0x0b (Arena 0x21 99 MiB)
    # and Pool 0x0c (Arena 0x22 96 MiB) — zero arena overflow (+2.506 MiB / +2.768 MiB slack).
    def sony_align_footprint(entries: list[tuple[int, int, int, int, int]], arena_base: int) -> int:
        cur_off = 0
        for _, w1, _, sz, _ in entries:
            align = (1 << w1) if w1 < 32 else 0
            cur_off = ((cur_off + arena_base - 1 + align) & (-align)) - arena_base + sz
        return cur_off

    p0b_aligned = sony_align_footprint(p0b_entries_all, 0x1B800000)
    p0c_aligned = sony_align_footprint(p0c_entries_all, 0x39F00000)
    assert p0b_aligned == 0x0607E800 <= 0x06300000, hex(p0b_aligned)
    assert p0c_aligned == 0x05D3B800 <= 0x06000000, hex(p0c_aligned)

    # Dedicated Pool 0xaa (pid=170, parent=0x712=231.00 MB DDR Ch0, mb=ALL 1, key=0x8ff):
    # 8 x 0x01ce0000 (28.875 MB, sum = 231.00 MB) prevents 5.7K OG S-Log3 / 3D LUT 0xffff8026 DMM starvation.
    # HSB expansion adds +3 slots to Pool 0x0b (+60 B) and +3 slots to Pool 0x0c (+60 B) -> +380 B total;
    # drop 25 dead single-key unit rows (-400 B) + 20 B trailing pad to preserve exact 42,976 B size.
    pool_aa = bytearray()
    pool_aa += struct.pack("<4I", 0, 0, 0x712, 0xAA)
    pool_aa += bytes([1] * 64)
    for _ in range(8):
        pool_aa += struct.pack("<5I", 0, 7, 0x8FF, 0x01CE0000, 0x10F)
    pool_aa += struct.pack("<5I", 0, 4, 0xFFFFFFFF, 0xFFFFFFFF, 0x10F)
    assert len(pool_aa) == 260

    cur = 0x927C
    units: list[tuple[int, int, list[int]]] = []
    while True:
        m, pad = struct.unpack_from("<2I", work, cur)
        cur += 8
        if m == 0xFFFFFFFF:
            ver_off = cur
            break
        ks: list[int] = []
        while True:
            k = struct.unpack_from("<I", work, cur)[0]
            cur += 4
            if k == 0xFFFFFFFF:
                break
            ks.append(k)
        units.append((m, pad, ks))
    assert len(units) == 339 and ver_off == 0xA7B4
    ver_info = bytes(work[ver_off:ver_off + 0x2C])
    assert len(ver_info) == 0x2C and ver_info.startswith(b"for ilc8")

    dead_indices = [
        i for i, (m, _, ks) in enumerate(units)
        if len(ks) == 1 and ks[0] not in all_pool_keys and m != 0x446
    ]
    assert len(dead_indices) >= 25
    drop_set = set(dead_indices[:25])

    new_units = bytearray()
    remapped_43f = False
    for i, (m, pad, ks) in enumerate(units):
        if i in drop_set:
            continue
        if m == 0x446:
            m = 0x43F
            ks = [0x8FF]
            remapped_43f = True
        new_units += struct.pack("<2I", m, pad)
        for k in ks:
            new_units += struct.pack("<I", k)
        new_units += struct.pack("<I", 0xFFFFFFFF)
    assert remapped_43f
    new_units += struct.pack("<2I", 0xFFFFFFFF, 0)

    out = bytearray()
    out += work[:p0b_ins]
    out += p0b_entry * 3
    out += work[p0b_ins:p0c_ins]
    out += p0c_entry * 3
    out += work[p0c_ins:end_pools_off]
    out += pool_aa
    out += work[end_pools_off:0x927C]
    out += new_units
    out += ver_info
    out += bytes(20)
    assert len(out) == 42976, f"Unexpected rebuilt DmmCfg.bin size: {len(out)}"
    pat_1578 = struct.pack("<10I", 0, 7, 1578, 0x25B480, 271, 0, 7, 1578, 0x25B480, 271)
    assert out.find(pat_1578) + 40 == 0x3F84, hex(out.find(pat_1578) + 40)
    assert struct.unpack_from("<I", out, 0x7DFC + 0x78)[0] == 33003520
    assert struct.unpack_from("<I", out, 0x7E10 + 0x78)[0] == 33003520

    output_dmm.parent.mkdir(parents=True, exist_ok=True)
    output_dmm.write_bytes(out)
    return {
        "input_sha256": sha_bytes(raw),
        "output_sha256": sha_bytes(bytes(out)),
        "bytes": len(out),
        "k60_key1578_end_offset": "0x3f84",
        "pool_0x0b_hsb": {"pid": 0x0B, "parent": "0x21", "key": "0x6a", "count": 10, "unit_bytes": 0x0002F000},
        "pool_0x0c_hsb": {"pid": 0x0C, "parent": "0x22", "key": "0x203", "count": 7, "unit_bytes": 0x002AA000},
        "pool_0xaa": {"pid": 0xAA, "parent": "0x712", "key": "0x8ff", "count": 8, "unit_bytes": 0x01CE0000},
    }


def build_avcam(input_av: Path, output_av: Path, zig: str, *, include_ff_proxy_hooks: bool = True) -> dict:
    raw = input_av.read_bytes()
    assert not any(raw[AV_CAVE_LO:AV_CAVE_HI]), "AV cave 0xce8000..0xd00000 not zero"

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

    # S&Q Mode: 56 additional A1+A2 rows (14 stock-cloned + 6 synth AVC 3.5K OG u04=120
    # + 6 synth AVC 4K 3840x2160 60p/50p 140M/50M u04=120
    # + 14 stock-cloned + 6 synth HEVC 3.5K OG u04=120 + 10 HEVC 1920x1080 u04=240), bringing totals
    # to 159 descs / 83 AVC / 76 HEVC profiles.
    sq_35k_avc_rows = (27, 50, 51, 52, 53, 54, 55, 56, 121, 122, 123, 124, 125, 140)
    sq_35k_hevc_rows = (411, 412, 413, 424, 429, 430, 435, 436, 450, 451, 538, 539, 540, 549)
    sq_hd_hevc_rows = tuple(range(522, 532))
    sq_35k_avc_synth_specs = [
        (121, 70, 24, 0x420001, "sq_avc_60p_140m_422_10b"),
        (122, 71, 24, 0x420002, "sq_avc_50p_140m_422_10b"),
        (121, 38, 34, 0x420003, "sq_avc_60p_50m_422_10b"),
        (122, 39, 34, 0x420004, "sq_avc_50p_50m_422_10b"),
        (50,  80, 34, 0x420005, "sq_avc_60p_50m_420_8b"),
        (27,  81, 34, 0x420006, "sq_avc_50p_50m_420_8b"),
    ]
    sq_35k_hevc_synth_specs = [
        (450, 425, 24, 0x420011, "sq_hevc_60p_140m_422_10b"),
        (451, 428, 24, 0x420012, "sq_hevc_50p_140m_422_10b"),
        (450, 537, 34, 0x420013, "sq_hevc_60p_50m_422_10b"),
        (451, 537, 34, 0x420014, "sq_hevc_50p_50m_422_10b"),
        (435, 519, 34, 0x420015, "sq_hevc_60p_50m_420_10b"),
        (436, 520, 34, 0x420016, "sq_hevc_50p_50m_420_10b"),
    ]
    # S&Q 4K (3840x2160) XAVC S 4K 60p/50p 140M/50M 2-CORE rows (u04=120, codec=4,
    # matching appFw PRM 0x563 raw 14/23/25 & libmpr.so, Vsize_Core0=1072,
    # verbatim stock Sony AVC HRD blocks @ A2+0xb0..0xc7).
    sq_4k_avc_synth_specs = [
        (121, 70, 24, 0x420021, "sq_4k_avc_60p_140m_422_10b"),
        (122, 71, 24, 0x420022, "sq_4k_avc_50p_140m_422_10b"),
        (121, 38, 34, 0x420023, "sq_4k_avc_60p_50m_422_10b"),
        (122, 39, 34, 0x420024, "sq_4k_avc_50p_50m_422_10b"),
        (50,  80, 34, 0x420025, "sq_4k_avc_60p_50m_420_8b"),
        (27,  81, 34, 0x420026, "sq_4k_avc_50p_50m_420_8b"),
    ]

    sq_35k_avc_pairs = []
    for a1_row in sq_35k_avc_rows:
        rec = bytearray(raw[0x38393C + a1_row * 0x90:0x38393C + (a1_row + 1) * 0x90])
        c, u04, u08, u0c = struct.unpack_from("<4I", rec, 0x00)
        assert c == 4 and u04 == 120 and u0c == 0 and u08 in (0, 1, 2, 3, 5)
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        orig_key = struct.unpack_from("<I", rec, 0x28)[0]
        assert 0 < orig_key < 0x100000 and orig_key in avc_key_to_row
        struct.pack_into("<I", rec, 0x28, orig_key + 0x400000)
        struct.pack_into("<HH", rec, 0x7E, 3456, 2304)
        descs.extend(rec)
        sq_35k_avc_pairs.append((a1_row, avc_key_to_row[orig_key]))

    sq_35k_hevc_pairs = []
    for a1_row in sq_35k_hevc_rows:
        rec = bytearray(raw[0x38393C + a1_row * 0x90:0x38393C + (a1_row + 1) * 0x90])
        c, u04, u08, u0c = struct.unpack_from("<4I", rec, 0x00)
        assert c == 14 and u04 == 120 and u0c == 0 and u08 in (0, 1, 2, 3, 5)
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        orig_key = struct.unpack_from("<I", rec, 0x28)[0]
        assert 0 < orig_key < 0x100000 and orig_key in hevc_key_to_row
        struct.pack_into("<I", rec, 0x28, orig_key + 0x400000)
        struct.pack_into("<HH", rec, 0x7E, 3456, 2304)
        descs.extend(rec)
        sq_35k_hevc_pairs.append((a1_row, hevc_key_to_row[orig_key]))

    sq_hd_hevc_pairs = []
    for a1_row in sq_hd_hevc_rows:
        rec = bytearray(raw[0x38393C + a1_row * 0x90:0x38393C + (a1_row + 1) * 0x90])
        c, u04, u08, u0c, u10 = struct.unpack_from("<5I", rec, 0x00)
        assert c == 14 and u04 == 0 and u0c == 0 and u10 == 34 and u08 in (0, 1, 2, 3, 5)
        assert struct.unpack_from("<HH", rec, 0x7E) == (1920, 1080)
        assert struct.unpack_from("<2I", rec, 0x38) == (0, 1)
        assert struct.unpack_from("<I", rec, 0x78)[0] == 0x10000
        orig_key = struct.unpack_from("<I", rec, 0x28)[0]
        assert 0 < orig_key < 0x100000 and orig_key in hevc_key_to_row
        struct.pack_into("<I", rec, 0x04, 240)
        struct.pack_into("<I", rec, 0x28, orig_key + 0x500000)
        struct.pack_into("<2I", rec, 0x38, 2, 6)
        struct.pack_into("<I", rec, 0x78, 0x10002)
        descs.extend(rec)
        sq_hd_hevc_pairs.append((a1_row, hevc_key_to_row[orig_key]))

    for base_a1, hrd_a1, target_u10, syn_key, _ in sq_35k_avc_synth_specs:
        rec = bytearray(raw[0x38393C + base_a1 * 0x90:0x38393C + (base_a1 + 1) * 0x90])
        hrd_desc = raw[0x38393C + hrd_a1 * 0x90:0x38393C + (hrd_a1 + 1) * 0x90]
        c, u04, u08, u0c = struct.unpack_from("<4I", rec, 0x00)
        assert c == 4 and u04 == 120 and u0c == 0 and u08 in (0, 1)
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        assert struct.unpack_from("<2I", rec, 0x38) == (2, 6)
        assert struct.unpack_from("<I", hrd_desc, 0x00)[0] == 4 and struct.unpack_from("<I", hrd_desc, 0x10)[0] == target_u10
        assert struct.unpack_from("<I", rec, 0x28)[0] in avc_key_to_row
        struct.pack_into("<I", rec, 0x10, target_u10)
        struct.pack_into("<I", rec, 0x28, syn_key)
        struct.pack_into("<HH", rec, 0x7E, 3456, 2304)
        descs.extend(rec)

    for base_a1, hrd_a1, target_u10, syn_key, _ in sq_35k_hevc_synth_specs:
        rec = bytearray(raw[0x38393C + base_a1 * 0x90:0x38393C + (base_a1 + 1) * 0x90])
        hrd_desc = raw[0x38393C + hrd_a1 * 0x90:0x38393C + (hrd_a1 + 1) * 0x90]
        c, u04, u08, u0c = struct.unpack_from("<4I", rec, 0x00)
        assert c == 14 and u04 == 120 and u0c == 0 and u08 in (0, 1)
        assert struct.unpack_from("<I", rec, 0x18)[0] == 1
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        assert struct.unpack_from("<2I", rec, 0x38) == (2, 6)
        assert struct.unpack_from("<I", hrd_desc, 0x00)[0] == 14 and struct.unpack_from("<I", hrd_desc, 0x10)[0] == target_u10
        assert struct.unpack_from("<I", rec, 0x28)[0] in hevc_key_to_row
        struct.pack_into("<I", rec, 0x10, target_u10)
        struct.pack_into("<I", rec, 0x28, syn_key)
        struct.pack_into("<HH", rec, 0x7E, 3456, 2304)
        descs.extend(rec)

    for base_a1, hrd_a1, target_u10, syn_key, _ in sq_4k_avc_synth_specs:
        rec = bytearray(raw[0x38393C + base_a1 * 0x90:0x38393C + (base_a1 + 1) * 0x90])
        hrd_desc = raw[0x38393C + hrd_a1 * 0x90:0x38393C + (hrd_a1 + 1) * 0x90]
        c, u04, u08, u0c = struct.unpack_from("<4I", rec, 0x00)
        assert c == 4 and u04 == 120 and u0c == 0 and u08 in (0, 1)
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        assert struct.unpack_from("<2I", rec, 0x38) == (2, 6)
        assert struct.unpack_from("<I", hrd_desc, 0x00)[0] == 4 and struct.unpack_from("<I", hrd_desc, 0x10)[0] == target_u10
        assert struct.unpack_from("<I", rec, 0x28)[0] in avc_key_to_row
        struct.pack_into("<I", rec, 0x10, target_u10)
        struct.pack_into("<I", rec, 0x28, syn_key)
        descs.extend(rec)

    # 6 statically synthesized 3.2K 100p (3200x1792, u08=8) 10-bit HEVC rows (+0x400000 keys)
    # cloned from stock 4K 100p 10-bit HEVC descriptors (A1[410,426,446,461,557,579]) with [+0x86]=4
    # baked statically and A2 +0x56=896, +0x92=4, +0x9e=0x9c.
    k32_100p_hevc_rows = (410, 426, 446, 461, 557, 579)
    k32_100p_hevc_pairs = []
    for a1_row in k32_100p_hevc_rows:
        rec = bytearray(raw[0x38393C + a1_row * 0x90:0x38393C + (a1_row + 1) * 0x90])
        c, u04, u08, u0c, u10, u14, u18 = struct.unpack_from("<7I", rec, 0x00)
        assert c == 14 and u04 == 0 and u08 == 8 and u0c == 0 and u18 == 1, (a1_row, c, u04, u08, u0c, u18)
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        orig_key = struct.unpack_from("<I", rec, 0x28)[0]
        assert 0 < orig_key < 0x100000 and orig_key in hevc_key_to_row
        syn_key = orig_key + 0x400000
        struct.pack_into("<I", rec, 0x28, syn_key)
        struct.pack_into("<HH", rec, 0x7E, 3200, 1792)
        rec[0x86] = 4  # IMOLA2 100p 3200x1792 CreateCh param (+0x10) baked statically
        descs.extend(rec)
        k32_100p_hevc_pairs.append((a1_row, hevc_key_to_row[orig_key]))

    # S35 4K 3:2: 6 statically synthesized dual-core IMOLA2 50p (u08=1, u04=0) 10-bit HEVC
    # 3840x2560 rows (+0x600000 keys) cloned from stock S&Q 4K 50p dual-core HEVC descriptors
    # (A1[423,436,451,476,561,577]): A1[+0x04]=0, wh=(3840,2560), A1[0x86]=A2[0x92]=(4 if u14==1 else 0),
    # A2[+0x08]=0, A2[+0x56]=1280 (2560/2), A2[0x9e]=0x99 (HEVC Level 5.1).
    s35_4k32_hevc_rows = (423, 436, 451, 476, 561, 577)
    s35_4k32_hevc_pairs = []
    for a1_row in s35_4k32_hevc_rows:
        rec = bytearray(raw[0x38393C + a1_row * 0x90:0x38393C + (a1_row + 1) * 0x90])
        c, u04, u08, u0c, u10, u14, u18 = struct.unpack_from("<7I", rec, 0x00)
        assert c == 14 and u04 == 120 and u08 == 1 and u0c == 0 and u18 == 1, (a1_row, c, u04, u08, u0c, u18)
        assert struct.unpack_from("<2I", rec, 0x38) == (2, 6)
        assert struct.unpack_from("<HH", rec, 0x7E) == (3840, 2160)
        orig_key = struct.unpack_from("<I", rec, 0x28)[0]
        assert 0 < orig_key < 0x100000 and orig_key in hevc_key_to_row
        syn_key = orig_key + 0x600000
        ebc = 4 if u14 == 1 else 0
        struct.pack_into("<I", rec, 0x04, 0)
        struct.pack_into("<I", rec, 0x28, syn_key)
        struct.pack_into("<HH", rec, 0x7E, 3840, 2560)
        rec[0x86] = ebc
        descs.extend(rec)
        s35_4k32_hevc_pairs.append((a1_row, hevc_key_to_row[orig_key], u14))
    assert len(descs) == 171 * 0x90, len(descs) // 0x90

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

    # S&Q A2 profiles: +14+6 AVC (3.5K OG u04=120, Vsize_Core0=1152),
    # +14+6 HEVC (3.5K OG u04=120, Vsize_Core0=1152), +10 HEVC (HD u04=240, Vsize_Core0=544)
    for _, a_row in sq_35k_avc_pairs:
        rec = bytearray(raw[0x39BCCC + a_row * 0x100:0x39BCCC + (a_row + 1) * 0x100])
        orig_key = struct.unpack_from("<I", rec, 0x20)[0]
        assert 0 < orig_key < 0x100000 and struct.unpack_from("<H", rec, 0x56)[0] == 1072
        struct.pack_into("<HH", rec, 0x04, 3456, 2304)
        struct.pack_into("<I", rec, 0x20, orig_key + 0x400000)
        struct.pack_into("<II", rec, 0x34, 3456, 2304)
        struct.pack_into("<I", rec, 0x4C, 5184)
        struct.pack_into("<H", rec, 0x56, 1152)  # IMOLA2 2-CORE Vsize_Core0 = 2304/2
        struct.pack_into("<HH", rec, 0x8E, 3456, 2304)
        avc_profs.extend(rec)
    for base_a1, hrd_a1, target_u10, syn_key, _ in sq_35k_avc_synth_specs:
        base_key = struct.unpack_from("<I", raw, 0x38393C + base_a1 * 0x90 + 0x28)[0]
        hrd_key = struct.unpack_from("<I", raw, 0x38393C + hrd_a1 * 0x90 + 0x28)[0]
        a_row = avc_key_to_row[base_key]
        hrd_row = avc_key_to_row[hrd_key]
        rec = bytearray(raw[0x39BCCC + a_row * 0x100:0x39BCCC + (a_row + 1) * 0x100])
        hrd_prof = raw[0x39BCCC + hrd_row * 0x100:0x39BCCC + (hrd_row + 1) * 0x100]
        assert struct.unpack_from("<H", rec, 0x56)[0] == 1072
        struct.pack_into("<HH", rec, 0x04, 3456, 2304)
        struct.pack_into("<I", rec, 0x14, target_u10)
        struct.pack_into("<I", rec, 0x20, syn_key)
        struct.pack_into("<II", rec, 0x34, 3456, 2304)
        struct.pack_into("<I", rec, 0x4C, 5184)
        struct.pack_into("<H", rec, 0x56, 1152)
        struct.pack_into("<HH", rec, 0x8E, 3456, 2304)
        rec[0xB0:0xC8] = hrd_prof[0xB0:0xC8]
        avc_profs.extend(rec)
    for base_a1, hrd_a1, target_u10, syn_key, _ in sq_4k_avc_synth_specs:
        base_key = struct.unpack_from("<I", raw, 0x38393C + base_a1 * 0x90 + 0x28)[0]
        hrd_key = struct.unpack_from("<I", raw, 0x38393C + hrd_a1 * 0x90 + 0x28)[0]
        a_row = avc_key_to_row[base_key]
        hrd_row = avc_key_to_row[hrd_key]
        rec = bytearray(raw[0x39BCCC + a_row * 0x100:0x39BCCC + (a_row + 1) * 0x100])
        hrd_prof = raw[0x39BCCC + hrd_row * 0x100:0x39BCCC + (hrd_row + 1) * 0x100]
        assert struct.unpack_from("<HH", rec, 0x04) == (3840, 2160)
        assert struct.unpack_from("<I", rec, 0x08)[0] == 120
        assert struct.unpack_from("<H", rec, 0x56)[0] == 1072
        struct.pack_into("<I", rec, 0x14, target_u10)
        struct.pack_into("<I", rec, 0x20, syn_key)
        rec[0xB0:0xC8] = hrd_prof[0xB0:0xC8]
        avc_profs.extend(rec)
    for _, h_row in sq_35k_hevc_pairs:
        rec = bytearray(raw[0x3B32CC + h_row * 0x100:0x3B32CC + (h_row + 1) * 0x100])
        orig_key = struct.unpack_from("<I", rec, 0x20)[0]
        assert 0 < orig_key < 0x100000 and struct.unpack_from("<H", rec, 0x56)[0] == 1088
        struct.pack_into("<HH", rec, 0x04, 3456, 2304)
        struct.pack_into("<I", rec, 0x20, orig_key + 0x400000)
        struct.pack_into("<II", rec, 0x34, 3456, 2304)
        struct.pack_into("<I", rec, 0x4C, 5184)
        struct.pack_into("<H", rec, 0x56, 1152)  # IMOLA2 2-CORE Vsize_Core0 = 2304/2
        struct.pack_into("<HH", rec, 0x8A, 3456, 2304)
        hevc_profs.extend(rec)
    for base_a1, hrd_a1, target_u10, syn_key, _ in sq_35k_hevc_synth_specs:
        base_key = struct.unpack_from("<I", raw, 0x38393C + base_a1 * 0x90 + 0x28)[0]
        hrd_key = struct.unpack_from("<I", raw, 0x38393C + hrd_a1 * 0x90 + 0x28)[0]
        h_row = hevc_key_to_row[base_key]
        hrd_row = hevc_key_to_row[hrd_key]
        rec = bytearray(raw[0x3B32CC + h_row * 0x100:0x3B32CC + (h_row + 1) * 0x100])
        hrd_prof = raw[0x3B32CC + hrd_row * 0x100:0x3B32CC + (hrd_row + 1) * 0x100]
        assert struct.unpack_from("<H", rec, 0x56)[0] == 1088
        struct.pack_into("<HH", rec, 0x04, 3456, 2304)
        struct.pack_into("<I", rec, 0x14, target_u10)
        struct.pack_into("<I", rec, 0x20, syn_key)
        struct.pack_into("<II", rec, 0x34, 3456, 2304)
        struct.pack_into("<I", rec, 0x4C, 5184)
        struct.pack_into("<H", rec, 0x56, 1152)
        struct.pack_into("<HH", rec, 0x8A, 3456, 2304)
        rec[0xAC:0xC4] = hrd_prof[0xAC:0xC4]
        hevc_profs.extend(rec)
    for _, h_row in sq_hd_hevc_pairs:
        rec = bytearray(raw[0x3B32CC + h_row * 0x100:0x3B32CC + (h_row + 1) * 0x100])
        orig_key = struct.unpack_from("<I", rec, 0x20)[0]
        assert 0 < orig_key < 0x100000 and struct.unpack_from("<I", rec, 0x08)[0] == 0
        assert struct.unpack_from("<I", rec, 0x54)[0] == 0x101
        struct.pack_into("<I", rec, 0x08, 240)
        struct.pack_into("<I", rec, 0x20, orig_key + 0x500000)
        struct.pack_into("<I", rec, 0x54, 0x02200101)
        hevc_profs.extend(rec)
    for _, h_row in k32_100p_hevc_pairs:
        rec = bytearray(raw[0x3B32CC + h_row * 0x100:0x3B32CC + (h_row + 1) * 0x100])
        orig_key = struct.unpack_from("<I", rec, 0x20)[0]
        assert 0 < orig_key < 0x100000
        assert struct.unpack_from("<H", rec, 0x56)[0] == 1088
        struct.pack_into("<HH", rec, 0x04, 3200, 1792)
        struct.pack_into("<I", rec, 0x20, orig_key + 0x400000)
        struct.pack_into("<II", rec, 0x34, 3200, 1792)
        struct.pack_into("<I", rec, 0x4C, 4800)  # exact 1.5 * 3200 matching Sony HEVC rule
        struct.pack_into("<H", rec, 0x56, 896)   # IMOLA2 2-CORE Vsize_Core0 = 1792 / 2
        struct.pack_into("<HH", rec, 0x8A, 3200, 1792)
        rec[0x92] = 4
        rec[0x9E] = 0x9C  # HEVC Level 5.2
        hevc_profs.extend(rec)
    for _, h_row, u14 in s35_4k32_hevc_pairs:
        rec = bytearray(raw[0x3B32CC + h_row * 0x100:0x3B32CC + (h_row + 1) * 0x100])
        orig_key = struct.unpack_from("<I", rec, 0x20)[0]
        assert 0 < orig_key < 0x100000
        assert struct.unpack_from("<I", rec, 0x08)[0] == 120
        assert struct.unpack_from("<I", rec, 0x4C)[0] == 5760
        assert struct.unpack_from("<H", rec, 0x56)[0] == 1088
        assert rec[0x9E] == 0x99
        ebc = 4 if u14 == 1 else 0
        struct.pack_into("<HH", rec, 0x04, 3840, 2560)
        struct.pack_into("<I", rec, 0x08, 0)
        struct.pack_into("<I", rec, 0x20, orig_key + 0x600000)
        struct.pack_into("<II", rec, 0x34, 3840, 2560)
        struct.pack_into("<H", rec, 0x56, 1280)   # IMOLA2 2-CORE Vsize_Core0 = 2560 / 2
        struct.pack_into("<HH", rec, 0x8A, 3840, 2560)
        rec[0x92] = ebc
        rec[0x9E] = 0x99  # HEVC Level 5.1
        hevc_profs.extend(rec)
    assert len(avc_profs) == 83 * 0x100 and len(hevc_profs) == 88 * 0x100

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
            "av_pb_aspect_ret_hit": AV_BASE + 0x23552C,
            "av_pb_aspect_ret_miss": AV_BASE + 0x2354E8,
            "av_dec_preset_ret": AV_BASE + 0x20E7FC,
            "av_readyq_release_pin": AV_BASE + 0x13FF10,
            "av_readyq_unlink_free": AV_BASE + 0x141E14,
            "av_readyq_enqueue": AV_BASE + 0x141E7C,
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
            "og_av_pb_aspect_hook", "og_av_dec_preset_hook",
            "og_av_readyq_evict_enqueue", "og_av_set_delay_vfc_x19", "og_av_set_delay_vfc_x20",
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
    hook_specs.extend([
        (0x2354E4, "9af40094", "og_av_pb_aspect_hook"),
        (0x20E7F8, "e826089b", "og_av_dec_preset_hook"),
    ])
    for off, expect_hex, target_sym in hook_specs:
        expect = bytes.fromhex(expect_hex)
        assert av_out[off:off + 4] == expect, (hex(off), av_out[off:off + 4].hex(), expect_hex)
        av_out[off:off + 4] = arm64_branch(AV_BASE + off, syms[target_sym], link=False)

    # sfmc_enc_input_yc 3.2K 100p READY-queue 6-slot evict-oldest + SYSHS delay_vfc=1 (BL hooks)
    for off, expect_hex, target_sym in (
        (0x140740, "cf050094", "og_av_readyq_evict_enqueue"),
        (0x13F6A0, "69f203b9", "og_av_set_delay_vfc_x19"),
        (0x140680, "68f203b9", "og_av_set_delay_vfc_x19"),
        (0x140930, "69f203b9", "og_av_set_delay_vfc_x19"),
        (0x1414EC, "88f203b9", "og_av_set_delay_vfc_x20"),
    ):
        expect = bytes.fromhex(expect_hex)
        assert av_out[off:off + 4] == expect, (hex(off), av_out[off:off + 4].hex(), expect_hex)
        av_out[off:off + 4] = arm64_branch(AV_BASE + off, syms[target_sym], link=True)

    # sfmc_enc_input_yc sub_1406A0 queue-overflow pin release (b #0x1407ac -> cbnz x0, #0x1407ac)
    assert av_out[0x140744:0x140748] == bytes.fromhex("1a000014"), av_out[0x140744:0x140748].hex()
    av_out[0x140744:0x140748] = bytes.fromhex("400300b5")

    # S35 4K 3:2 playback decoder limits (m_pic_info/send_pin threshold=60, vld_done_queue cap=8)
    for off, expect_hex, new_hex in (
        (0x0F7010, "896a69b8", "89078052"),
        (0x0F710C, "896a69b8", "89078052"),
        (0x229450, "1f410071", "1f210071"),
    ):
        assert av_out[off:off + 4] == bytes.fromhex(expect_hex), (hex(off), av_out[off:off + 4].hex(), expect_hex)
        av_out[off:off + 4] = bytes.fromhex(new_hex)

    # Encoder DFS clock 4K width threshold: cmp w9, #0xf00 (3840) -> #0xd80 (3456) for 3.5K OG 60/50p
    for off in (0x1633C8, 0x171EF4):
        assert av_out[off:off + 4] == bytes.fromhex("3f013c71"), (hex(off), av_out[off:off + 4].hex())
        av_out[off:off + 4] = bytes.fromhex("3f013671")

    # Verify stock 0x02fc7c / 0x0300a8 and post-0xd00000 region remain untouched
    assert av_out[0x02FC7C:0x02FC80] == bytes.fromhex("23d10a94")
    assert av_out[0x0300A8:0x0300AC] == bytes.fromhex("28d00a94")
    assert av_out[0xD00000:] == raw[0xD00000:]

    output_av.parent.mkdir(parents=True, exist_ok=True)
    output_av.write_bytes(av_out)
    return {
        "input_sha256": sha_bytes(raw),
        "output_sha256": sha_bytes(bytes(av_out)),
        "section_bytes": len(sec_data),
        "descriptors_count": 171,
        "hevc_profiles_count": 88,
        "avc_profiles_count": 83,
    }


def build_cp(
    input_cp: Path,
    output_cp: Path,
    zig: str,
    include_gamma_endpoints: bool = True,
    include_cp_ext: bool = True,
    include_shutter_burst: bool = True,
    include_autoreview_cl: bool = True,
    include_wfm2: bool = True,
    include_hsb: bool = True,
    include_cdng: bool = True,
    include_shutter_angle: bool = True,
) -> dict:
    raw = input_cp.read_bytes()
    assert not any(raw[CP_RX_LO - CP_BASE:CP_RX_HI - CP_BASE]), "CP RX cave 0x10a000..0x10d000 not zero"
    assert not any(raw[CP_GATE_LO - CP_BASE:CP_GATE_HI - CP_BASE]), "CP gate cave 0xba33e0..0xba35f0 not zero"
    assert not any(raw[CP_GATE2_LO - CP_BASE:CP_GATE2_HI - CP_BASE]), "CP gate2 cave 0xba6594..0xba66e8 not zero"
    assert not any(raw[CP_GATE3_LO - CP_BASE:CP_GATE3_HI - CP_BASE]), "CP gate3 cave 0xf31e40..0xf32000 not zero"
    assert not any(raw[0x117020 - CP_BASE:0x117F00 - CP_BASE]), "CP RW cave 0x117020..0x117f00 not zero"
    # Relocated OG_SGC_SHADOW_L/R (2 x 3000 B) inside native boot-zeroed CP BSS (0x01046418..0x01568000):
    # strictly disjoint from R356 N1WO 3-slot pool (0x00114008..0x00116a08), mainline RW (0x00117020..0x00117f20),
    # ext BSS structs (0x01564a84..0x01566838), and early L1 page table (0x01568000+).
    OG_SGC_SHADOW_L = 0x01566840
    OG_SGC_SHADOW_R = 0x01567400
    OG_SGC_SHADOW_SZ = 3000
    for s_lo, s_hi in ((OG_SGC_SHADOW_L, OG_SGC_SHADOW_L + OG_SGC_SHADOW_SZ),
                       (OG_SGC_SHADOW_R, OG_SGC_SHADOW_R + OG_SGC_SHADOW_SZ)):
        assert 0x01046418 <= s_lo < s_hi <= 0x01568000, f"SGC shadow {hex(s_lo)}..{hex(s_hi)} outside boot-zeroed CP BSS"
        for r_lo, r_hi, r_name in (
            (0x00114000, 0x00116FE0, "R356 N1WO + globals"),
            (0x00117000, 0x00117F20, "Mainline RW + R356 boot ready"),
            (0x01564A84, 0x01566838, "ext BSS structs"),
            (0x01568000, 0x01574000, "CP early L1 page table"),
        ):
            assert s_hi <= r_lo or r_hi <= s_lo, f"SGC shadow {hex(s_lo)}..{hex(s_hi)} overlaps {r_name} {hex(r_lo)}..{hex(r_hi)}"
    assert OG_SGC_SHADOW_L + OG_SGC_SHADOW_SZ <= OG_SGC_SHADOW_R, "SGC L/R shadows overlap each other"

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

    def apply_sgc_delta(base_b: bytes, delta_b: bytes) -> bytes:
        out = bytearray(base_b)
        p = 0
        while True:
            off = struct.unpack_from("<H", delta_b, p)[0]
            p += 2
            if off == 0xFFFF:
                break
            ln = delta_b[p]
            p += 1
            out[off:off + ln] = delta_b[p:p + ln]
            p += ln
        return bytes(out)

    # 3-tier layered RLE SGC deltas (1,730 B vs 3,588 B; 8/8 bit-exact 3000 B reconstruction)
    sgc_delta_4k = encode_sgc_delta(m_4k_pal[0xBF5EC8][0], m_4k_pal[0xBF5EC8][1])
    sgc_delta_57k_l = encode_sgc_delta(m_4k_pal[0xBF5EC8][1], m_57_pal[0xBF5EC8][1])
    mid_57k_r = apply_sgc_delta(apply_sgc_delta(m_57_pal[0xBF6A80][0], sgc_delta_4k), sgc_delta_57k_l)
    sgc_delta_57k_r = encode_sgc_delta(mid_57k_r, m_57_pal[0xBF6A80][1])
    for label, pair, chain in (
        ("4k_880_l",  m_4k_pal[0xBF5EC8],  (sgc_delta_4k,)),
        ("4k_880_r",  m_4k_pal[0xBF6A80],  (sgc_delta_4k,)),
        ("4k_8c0_l",  m_4k_ntsc[0xBF7638], (sgc_delta_4k,)),
        ("4k_8c0_r",  m_4k_ntsc[0xBF81F0], (sgc_delta_4k,)),
        ("57k_880_l", m_57_pal[0xBF5EC8],  (sgc_delta_4k, sgc_delta_57k_l)),
        ("57k_880_r", m_57_pal[0xBF6A80],  (sgc_delta_4k, sgc_delta_57k_l, sgc_delta_57k_r)),
        ("57k_8c0_l", m_57_ntsc[0xBF7638], (sgc_delta_4k, sgc_delta_57k_l)),
        ("57k_8c0_r", m_57_ntsc[0xBF81F0], (sgc_delta_4k, sgc_delta_57k_l, sgc_delta_57k_r)),
    ):
        cur = pair[0]
        for d in chain:
            cur = apply_sgc_delta(cur, d)
        assert cur == pair[1], f"SGC layered delta mismatch: {label}"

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
    # Deduplicated single modified row (row 9 == row 10 across all 5 tables: 128 B vs 256 B)
    for tbl_name, tbl_b, stride in (
        ("s2", og_s2, 20), ("s5", og_s5, 38), ("s10", og_s10, 38), ("s7", og_s7, 14), ("s9", og_s9, 18),
    ):
        assert tbl_b[9 * stride:10 * stride] == tbl_b[10 * stride:11 * stride], f"row9 != row10 in {tbl_name}"
    og_s2_rows = og_s2[9 * 20:10 * 20]
    og_s5_rows = og_s5[9 * 38:10 * 38]
    og_s10_rows = og_s10[9 * 38:10 * 38]
    og_s7_rows = og_s7[9 * 14:10 * 14]
    og_s9_rows = og_s9[9 * 18:10 * 18]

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
    # RLE-encode 0x5002 24p delta in exact (u16 off, u8 len, u8 data[len])..., 0xffff format (123 B vs 156 B)
    _rle = bytearray()
    _i = 0
    while _i < len(drec_5002_24p_offs):
        _j = _i + 1
        while _j < len(drec_5002_24p_offs) and drec_5002_24p_offs[_j] == drec_5002_24p_offs[_j - 1] + 1:
            _j += 1
        _rle.extend(struct.pack("<HB", drec_5002_24p_offs[_i], _j - _i))
        _rle.extend(drec_5002_24p_new[_i:_j])
        _i = _j
    _rle.extend(struct.pack("<H", 0xFFFF))
    drec_5002_24p_delta = bytes(_rle)
    assert len(drec_5002_24p_delta) == 123, len(drec_5002_24p_delta)
    _base348 = bytes((k * 37 + 13) & 0xFF for k in range(348))
    _exp348 = bytearray(_base348)
    for _o, _v in zip(drec_5002_24p_offs, drec_5002_24p_new):
        _exp348[_o] = _v
    assert apply_sgc_delta(_base348, drec_5002_24p_delta) == bytes(_exp348)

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
            ("og_5002_24p_delta", drec_5002_24p_delta, 2),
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
            "cp_ret_43188c": 0x0043188D, "cp_ret_431890": 0x00431891, "cp_ret_4319f2": 0x004319F3,
            "cp_ret_4456b8": 0x004456B9, "cp_fn_110180": 0x00110181,
            "cp_fn_446d7c": 0x00446D7D, "cp_fn_113b48": 0x00113B49,
            "cp_fn_464ce8": 0x00464CE9, "cp_fn_44b8d8": 0x0044B8D9,
            "cp_ret_430a34": 0x00430A35,
            "cp_ret_430b68": 0x00430B69, "cp_ret_a1c7d4": 0x00A1C7D5,
            "cp_ret_89b040": 0x0089B041, "cp_ret_10eb34": 0x0010EB35,
            "cp_fn_6db656": 0x006DB657, "cp_fn_6db6ea": 0x006DB6EB,
            "cp_ret_4458f6": 0x004458F7, "cp_ret_445dea": 0x00445DEB,
            "cp_ret_445e76": 0x00445E77, "cp_ret_a1e49e": 0x00A1E49F,
            "cp_ret_a1e522": 0x00A1E523, "cp_ret_9ffce2": 0x009FFCE3,
            "cp_fn_a1b8d8": 0x00A1B8D9, "cp_fn_42f000": 0x0042F001,
            "cp_fn_10d272": 0x0010D273,
            "cp_fn_11b680": 0x0011B681, "cp_fn_113138": 0x00113139,
            "cp_fn_a21354": 0x00A21355, "cp_fn_629a9a": 0x00629A9B,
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
            "og_lut_grid_pre_6db656", "og_lut_grid_dedup_6db6ea",
            "og_gate_lv_mode", "og_gate_rec24_mode", "og_gate_rec30_mode",
            "og_gate_rec60_mode", "og_gate_time_get",
            "og_gate_aspect_55a4", "og_gate_aspect_a38a", "og_gate_aspect_a38b",
            "og_gate_is_same_mode", "og_gate_is_sensor_compat", "og_gate_commit_24p",
            "og_gate_vdf_rect", "og_gate_track_box", "og_gate_clk_guard", "og_gate_clk_ctl",
            "og_gate_proxy_tcalc", "og_gate_vdf_sync", "og_cp_vdf_sync_aspect",
            "og_hot_wrap_446d7c", "og_hot_wrap_464ce8",
            "og_cp_is_ff_or_35k_movie",
            "og_cp_r353_mode_5002", "og_cp_r349_sgc_5002", "og_cp_r348_post_4455a4",
            "og_cp_r356_post_commit_match",
            "og_hot_r350_imyco1_tail", "og_proxy_frame",
            "og_hot_r356_on_enqueue", "og_hot_r356_on_dequeue", "og_hot_r356_on_reply_done",
            "og_hot_r356_yc_mode_id_tail",
            "og_cp_r356_yc_capture_hold", "og_cp_r356_yc_commit_live", "og_cp_r356_on_commit",
            "og_cp_r356_4slot_proxy", "og_cp_r356_tcalc_proxy",
            "og_cp_apply_4slot_proxy_target", "og_cp_r356_tcalc_proxy_target",
            "lenswb_wb_bridge", "lenswb_wb_bridge_target",
            "blbt_cap_end_bridge", "blbt_cap_end_bridge_target",
            "es_maxtv1_bridge", "es_maxtv1_bridge_target",
            "es_maxtv2_bridge", "es_maxtv2_bridge_target",
        ]
        cp_elf = work / "og_cp.elf"
        run_cmd([
            zig, "cc", "-target", "thumb-freestanding-eabi", "-mcpu=cortex_a9-neon-vfp3",
            "-mfloat-abi=soft", "-mthumb", "-Oz", "-g", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-ffunction-sections", "-fdata-sections",
            "-nostdlib", "-Wall", "-Wextra", "-Werror",
            "-Wl,--gc-sections,--build-id=none,-e,og_hot_cmd4000_main",
            *(f"-Wl,-u,{s}" for s in gate_syms),
            "-Wl,-T," + str(cp_ld),
            str(HERE / "og_cp_gates.S"), str(HERE / "og_cp_branch.c"), str(cp_ro_S),
            "-o", str(cp_elf),
        ])
        elf = ELFFile(io.BytesIO(cp_elf.read_bytes()))
        syms = {s.name: int(s["st_value"]) for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
        rx_data = elf.get_section_by_name(".og_cp_rx").data()
        gate_data = elf.get_section_by_name(".og_cp_gates").data()
        gate2_data = elf.get_section_by_name(".og_cp_gates2").data()
        gate3_data = elf.get_section_by_name(".og_cp_gates3").data()

        # Hard ELF check: verify compiled .og_cp_rx has zero literal or Thumb-2 MOVW/MOVT refs
        # into R356 N1WO 3-slot pool (0x00114008..0x00116a08) and emits relocated OG_SGC_SHADOW_L.
        rx_refs = set()
        for off in range(0, len(rx_data) - 3, 4):
            w = struct.unpack_from("<I", rx_data, off)[0]
            rx_refs.add(w)
            assert not (0x00114008 <= w < 0x00116A08), f".og_cp_rx literal @ +{off:#x} references N1WO {w:#x}"
        for off in range(0, len(rx_data) - 7, 2):
            h1, h2 = struct.unpack_from("<HH", rx_data, off)
            if (h1 & 0xFBF0) == 0xF240 and (h2 & 0x8000) == 0:
                rd = (h2 >> 8) & 0xF
                lo16 = ((h1 & 0xF) << 12) | (((h1 >> 10) & 1) << 11) | (((h2 >> 12) & 7) << 8) | (h2 & 0xFF)
                for d in range(4, 24, 2):
                    if off + d + 4 > len(rx_data):
                        break
                    t1, t2 = struct.unpack_from("<HH", rx_data, off + d)
                    if (t1 & 0xFBF0) == 0xF2C0 and (t2 & 0x8000) == 0 and ((t2 >> 8) & 0xF) == rd:
                        hi16 = ((t1 & 0xF) << 12) | (((t1 >> 10) & 1) << 11) | (((t2 >> 12) & 7) << 8) | (t2 & 0xFF)
                        val32 = (hi16 << 16) | lo16
                        rx_refs.add(val32)
                        assert not (0x00114008 <= val32 < 0x00116A08), f".og_cp_rx MOVW/MOVT @ +{off:#x} references N1WO {val32:#x}"
                        break
        assert OG_SGC_SHADOW_L in rx_refs, f"Relocated OG_SGC_SHADOW_L ({OG_SGC_SHADOW_L:#x}) missing from .og_cp_rx"

        boot_ins_S = work / "boot_ins.S"
        boot_ins_S.write_text(".syntax unified\n.thumb\n.cpu cortex-a9\nmov.w r1, #0x6000\nmov.w r2, #0x6000\n", encoding="ascii")
        boot_ins_o = work / "boot_ins.o"
        run_cmd([zig, "cc", "-target", "thumb-freestanding-eabihf", "-mcpu=cortex_a9", "-mthumb", "-c", str(boot_ins_S), "-o", str(boot_ins_o)])
        b_code = ELFFile(io.BytesIO(boot_ins_o.read_bytes())).get_section_by_name(".text").data()
        mov_r1_6000, mov_r2_6000 = b_code[:4], b_code[4:8]

        # 4K FF slow-shutter (< 1/25s) guard in .r324 RX tail (0x10ff40..0x10ff68)
        GUARD_VA = 0x0010FF40
        r324_guard_S = work / "r324_completed_failure_guard.S"
        r324_guard_S.write_text(
            ".syntax unified\n.thumb\n.cpu cortex-a9\n"
            '.section .r324_guard,"ax",%progbits\n.balign 4\n'
            ".global og_cp_r324_completed_failure_guard\n.thumb_func\n"
            "og_cp_r324_completed_failure_guard:\n"
            "    movw    r1, #0xf724\n    movt    r1, #0x0143\n"
            "    subs    r1, r0, r1\n    blo     .Lskip\n"
            "    movw    r2, #0x0860\n    movt    r2, #0x0001\n"
            "    cmp     r1, r2\n    bhs     .Lskip\n"
            "    movw    r1, #0x11f6\n    ldrb.w  r1, [r0, r1]\n"
            "    cbz     r1, .Lskip\n    b.w     r324_completed_failure\n"
            ".Lskip:\n    bx      lr\n",
            encoding="ascii",
        )
        r324_guard_ld = work / "r324_completed_failure_guard.ld"
        r324_guard_ld.write_text(
            "r324_completed_failure = 0x0010fc51;\nSECTIONS {\n"
            f"  .r324_guard {GUARD_VA:#x} : {{ KEEP(*(.r324_guard)) }}\n"
            '  ASSERT(. <= 0x00110000, "r324_guard overflow")\n'
            "  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment*) }\n}\n",
            encoding="ascii",
        )
        r324_guard_elf = work / "r324_completed_failure_guard.elf"
        run_cmd([
            zig, "cc", "-target", "thumb-freestanding-eabi", "-mcpu=cortex_a9-neon-vfp3", "-mfloat-abi=soft", "-mthumb",
            "-ffreestanding", "-nostdlib", "-Wl,--build-id=none,-e,og_cp_r324_completed_failure_guard",
            "-Wl,-T," + str(r324_guard_ld), str(r324_guard_S), "-o", str(r324_guard_elf),
        ])
        guard_code = ELFFile(io.BytesIO(r324_guard_elf.read_bytes())).get_section_by_name(".r324_guard").data()
        assert len(guard_code) <= 0x40 and len(guard_code) % 2 == 0

        # S&Q 4KFF: In-place 38 B Thumb-2 patch of R356 25-gate checker Gates 0x10 & 0x11
        # (0x00110d86..0x00110dac, 0 B cave cost; feature CRC @ 0x11afdc recomputed below):
        # allow (sq=0, crank=0) and (sq=1, crank=7 [50/60fps]); reject sq>=2 or mismatched crank.
        sq_gate_S = work / "r356_sq_gate.S"
        sq_gate_S.write_text(
            ".syntax unified\n.thumb\n.cpu cortex-a9\n"
            '.section .r356_sq_gate,"ax",%progbits\n'
            ".global r356_sq_gate_patch\n"
            "r356_sq_gate_patch:\n"
            "    ldr.w   r1, [r0, #0x380]\n"
            "    cmp     r1, #1\n"
            "    mov.w   fp, #0x10\n"
            "    mov     ip, r1\n"
            "    bhi.w   r356_gate_fail\n"
            "    movw    r2, #0x11d8\n"
            "    ldr     r2, [r0, r2]\n"
            "    rsb.w   r1, r1, r1, lsl #3\n"
            "    cmp     r2, r1\n"
            "    mov.w   fp, #0x11\n"
            "    mov     ip, r2\n"
            "    bne.w   r356_gate_fail\n",
            encoding="ascii",
        )
        sq_gate_ld = work / "r356_sq_gate.ld"
        sq_gate_ld.write_text(
            "r356_gate_fail = 0x00110c35;\n"
            "SECTIONS {\n"
            "  .r356_sq_gate 0x00110d86 : { KEEP(*(.r356_sq_gate)) }\n"
            '  ASSERT(. == 0x00110dac, "r356_sq_gate must be exactly 38 B")\n'
            "  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment*) }\n"
            "}\n",
            encoding="ascii",
        )
        sq_gate_elf = work / "r356_sq_gate.elf"
        run_cmd([
            zig, "cc", "-target", "thumb-freestanding-eabi", "-mcpu=cortex_a9", "-mthumb",
            "-ffreestanding", "-nostdlib", "-Wl,--build-id=none,-e,r356_sq_gate_patch",
            "-Wl,-T," + str(sq_gate_ld), str(sq_gate_S), "-o", str(sq_gate_elf),
        ])
        sq_gate_bytes = ELFFile(io.BytesIO(sq_gate_elf.read_bytes())).get_section_by_name(".r356_sq_gate").data()
        assert len(sq_gate_bytes) == 38, len(sq_gate_bytes)

        # Optional Unified CP Extension: Native 17^3 VFX MLUT 3D-LUT + 5.8K PAL 50p (0x0882)
        # + DCAL + WFM2 + HSB + CDNG + ARRI/RED Custom Log + LensWB + Bulb Timer + Fast E-Shutter + LTC TC
        EXT_HELPER_VA = 0x01045670
        EXT_TEXT_VA = 0x010457A0
        EXT_TEXT_HI = 0x01045B00
        SHUTTER_EXT_VA = 0x01045B00
        SHUTTER_EXT_HI = 0x01046000
        EXT_PAYLOAD = 0x01048000
        EXT_STREAM_VA = 0x02AF0000
        EXT_STREAM_SZ = 0x00010000
        EXT_BSS_VA = 0x01566000
        ext_bundle: dict | None = None
        if include_cp_ext:
            ext_boot_ld = work / "cp_ext_boot.ld"
            ext_boot_ld.write_text(
                f"SECTIONS {{\n  .boot_entry 0x001086d4 : {{ *(.boot_entry) }}\n"
                f"  .boot_helper {EXT_HELPER_VA:#x} : {{ *(.boot_helper) }}\n"
                f'  ASSERT(. <= {EXT_TEXT_VA:#x}, "cp_ext_boot_helper overflow")\n'
                f"  /DISCARD/ : {{ *(.ARM.attributes) *(.note*) *(.comment*) }}\n}}\n",
                encoding="ascii",
            )
            ext_boot_elf_path = work / "cp_ext_boot.elf"
            run_cmd([
                zig, "cc", "-target", "arm-freestanding-eabi", "-mcpu=cortex_a9-neon-vfp3", "-marm",
                "-nostdlib", "-Wl,--build-id=none", "-Wl,-T," + str(ext_boot_ld),
                str(HERE / "cp_ext_boot.S"), "-o", str(ext_boot_elf_path),
            ])
            eb_elf = ELFFile(io.BytesIO(ext_boot_elf_path.read_bytes()))
            eb_syms = {s.name: int(s["st_value"]) for s in eb_elf.get_section_by_name(".symtab").iter_symbols() if s.name}
            eb_entry = eb_elf.get_section_by_name(".boot_entry").data()
            eb_helper = eb_elf.get_section_by_name(".boot_helper").data()
            post_mmu_va = eb_syms["cp_ext_post_mmu_init"]
            assert len(eb_entry) == 16 and EXT_HELPER_VA + len(eb_helper) <= EXT_TEXT_VA and (post_mmu_va & 3) == 0

            ext_roots = [
                "k60_mlut_boot_bridge", "k60_mlut_pre_bridge", "k60_mlut_lookname_bridge",
                "k60_mlut_ei_gain_bridge", "k60_mlut_user_lut_bridge", "k60_mlut_off_bridge",
                "k60_mlut_frame_bridge", "k60_mlut_preserve_bridge", "k60_mlut_preserve_e8e_bridge",
                "k60_mlut_preserve_37b0_bridge", "k60_mlut_reset_bridge",
                "k60_mlut_vfx_close_bridge", "k60_mlut_vfx_xfer_close_bridge",
                "k60_isp_color_mutex_bridge",
                "k60_mlut_uipc_bridge", "k60_mlut_exec_cmd_hook",
                "k60_mlut_on_reset", "k60_mlut_close_enter", "k60_mlut_close_leave",
                "k60_4kff_apply_4slot", "k60_4kff_tcalc_patch",
                "k58_slvsec_policy_bridge", "k58_arfocus_window_bridge", "k58_upm_mode_bridge",
                "k58_upm_check_bridge", "k58_zpd_range_bridge", "k58_zaf_table_bridge",
                "k58_defaults_bridge", "k58_main_descriptor_bridge", "k58_log_index_bridge",
                "k58_seamless_group_bridge", "k58_lmb_100p_bridge",
                "k60_zpd_hw_table_bridge", "k60_zpd_grid_desc_bridge", "k60_zpd_area_desc_bridge",
                "k60_idt_aspect_r9_bridge", "k60_idt_aspect_r5_bridge", "k60_af_aspect_bridge",
                "k58_stage_bytes", "k58_tune",
                "k60_stream_query", "k60_stream_select_bridge", "k60_rc_prepare_call_bridge",
                "k60_preflight_channel_bridge", "k60_terminal_active_call_bridge",
                "k60_terminal_active_hfr_call_bridge", "k60_splitee_pfr_guard_bridge",
                "k60_acquire_esram_guard_bridge",
                "k60_sink_local_bridge", "k60_sink_global_bridge", "k60_sink_extra_bridge",
                "k60_full_format_begin_bridge", "k60_full_format_end_bridge",
                "k60_full_format_copy1_bridge", "k60_full_format_copy2_bridge",
                "k60_full_rc_size_call_bridge", "k60_full_prep_size_call_bridge",
                "k60_profile_prep_wh_bridge", "k60_profile_rc_wh_bridge",
                "k60_mode_plans_eq_bridge",
                "k60_stream_bridge_geometry", "k60_stream_bridge_nrv", "k60_stream_bridge_ipl0",
                "k60_stream_bridge_coefficients", "k60_stream_bridge_receiver",
                "k60_stream_bridge_ipl0key", "k60_stream_bridge_ipl1key", "k60_stream_bridge_ipl2key",
                "k60_stream_bridge_subout", "k60_pfr_read_group_row_bridge",
                "k58_ddx_load_call_bridge", "k58_ddx_upd_call_bridge", "k58_ddx_clr_call_bridge",
                "k60_ddx_find_index_call_bridge", "k58_ddx_retire_alloc", "k822_ipl0_2_ptr",
                "og_cp_ddx_project", "og_cp_ddx_load_hook", "og_cp_ddx_invalidate_obj",
                "dcal_vph_rgb_gain_bridge", "dcal_vph_mtx2_bridge", "dcal_vph_gamma_bridge",
            ]
            if include_autoreview_cl:
                ext_roots.extend(["arcl_prereview_tone_bridge", "arcl_prereview_grid_bridge"])
            if include_wfm2:
                ext_roots.extend([
                    "wfm2_cp_opd_publish_bridge", "wfm2_cp_vsync_arm_bridge",
                    "wfm2_cp_vdf_div_bridge", "wfm2_cp_notify_bridge", "wfm2_cp_orient_rx_bridge",
                ])
            if include_hsb:
                ext_roots.extend([
                    "hsb_cmd4000_main_bridge", "hsb_cmd4000_pre_bridge",
                    "hsb_calc_interval_bridge", "hsb_opt_dispatch_bridge",
                ])
            if include_cdng:
                ext_roots.extend([
                    "cdng_bridge_raw_sel", "cdng_bridge_dmm_alloc", "cdng_bridge_frame_done",
                    "cdng_bridge_enc_type", "cdng_gate_stby_fr",
                    "cdng_cmd4000_main_tramp", "cdng_cmd4000_pre_tramp",
                    "cdng_cp_ipc_precheck", "cdng_cp_ipc_handle",
                ])
            ext_roots.extend([
                "custom_log_gamma_bridge", "custom_log_matrix_bridge",
                "custom_log_cmd4000_main_tramp", "custom_log_cmd4000_pre_tramp",
                "lenswb_cp_wb_tramp", "lenswb_cp_on_lens_wb", "lenswb_cp_handle_rx", "lenswb_cp_boot_init",
                "ltc_tc_cp_boot_init", "ltc_tc_cp_handle_rx",
                "blbt_cp_boot_init", "blbt_cp_handle_rx",
                "blbt_cap_start_tramp", "blbt_cap_end_tramp", "blbt_split_sec_tramp",
                "blbt_nonsplit_start_tramp", "blbt_timer_stop_tramp",
                "blbt_cap_reject_tramp", "blbt_end_raw_seq_tramp",
                "es_is_elec_shutter", "es_dynamic_max_tv",
                "es_gate_d6a_tramp", "es_ae_9c_tramp", "es_ae_ceiling1_tramp", "es_ae_ceiling2_tramp",
                "es_manual_max_tv_tramp", "es_2c9138_tramp", "es_2c9236_tramp", "es_2c9888_tramp",
                "es_maxtv1_tramp", "es_maxtv2_tramp",
            ])

            dcal_dir = HERE.parent / "display-color-calibration"
            wfm2_dir = HERE.parent / "exposure-waveform-v2"
            hsb_dir = HERE.parent / "high-speed-burst"
            cdng_dir = HERE.parent / "cinemadng-raw-video"
            arri_red_dir = HERE.parent / "arri-red-custom-log"
            lenswb_dir = HERE.parent / "third-party-lens-wb"
            ltc_dir = HERE.parent / "ltc-timecode-jam-sync"
            blbt_dir = HERE.parent / "bulb-timer"
            es_dir = HERE.parent / "fast-electronic-shutter"
            CDNG_GATES_VA = 0x00F31FB0
            CDNG_GATES_HI = 0x00F32000

            ext_sources = [
                str(HERE / "vfx_mlut.c"), str(HERE / "vfx_mlut_hooks.S"),
                str(HERE / "hs58k_catalog.c"), str(HERE / "hs58k_hooks.S"),
                str(HERE / "hs58k_splitee.c"), str(HERE / "hs58k_pipeline.c"), str(HERE / "hs58k_pipeline_hooks.S"),
                str(HERE / "og_cp_ddx.c"),
                str(dcal_dir / "dcal_cp.c"), str(dcal_dir / "dcal_cp_hooks.S"),
            ]
            ext_inc_dirs = [
                str(HERE), str(dcal_dir),
            ]
            if include_autoreview_cl:
                ext_sources.extend([str(HERE / "autoreview_cl.c"), str(HERE / "autoreview_cl_hooks.S")])
            if include_wfm2:
                ext_sources.extend([str(wfm2_dir / "wfm2_cp.c"), str(wfm2_dir / "wfm2_cp_hooks.S")])
                ext_inc_dirs.append(str(wfm2_dir))
            if include_hsb:
                ext_sources.extend([str(hsb_dir / "hsb_cp.c"), str(hsb_dir / "hsb_cp_hooks.S")])
                ext_inc_dirs.append(str(hsb_dir))
            if include_cdng:
                ext_sources.extend([str(cdng_dir / "cdng_cp.c"), str(cdng_dir / "cdng_cp_hooks.S")])
                ext_inc_dirs.append(str(cdng_dir))
            ext_sources.extend([
                str(arri_red_dir / "custom_log_cp.c"), str(arri_red_dir / "custom_log_cp_hooks.S"),
                str(lenswb_dir / "lenswb_cp.c"), str(lenswb_dir / "lenswb_cp_hooks.S"),
                str(ltc_dir / "ltc_tc_cp.c"),
                str(blbt_dir / "bulb_timer_cp.c"), str(blbt_dir / "bulb_timer_cp_hooks.S"),
                str(es_dir / "es_cp.c"), str(es_dir / "es_cp_hooks.S"),
            ])
            ext_inc_dirs.extend([
                str(arri_red_dir), str(lenswb_dir), str(ltc_dir), str(blbt_dir), str(es_dir),
            ])

            # Mainline CMD 0x4000 chains hsb -> cdng -> custom_log -> dcal_cmd4000_*_tramp -> og_gate.
            cmd4000_ld_syms = (
                "custom_log_cmd4000_main_next_sym = dcal_cmd4000_main_tramp | 1;\n"
                "custom_log_cmd4000_pre_next_sym  = dcal_cmd4000_pre_tramp | 1;\n"
            )
            if include_hsb:
                cmd4000_main_head = "hsb_cmd4000_main_bridge"
                cmd4000_pre_head = "hsb_cmd4000_pre_bridge"
                if include_cdng:
                    cmd4000_ld_syms += (
                        "hsb_cmd4000_main_next_sym  = cdng_cmd4000_main_tramp | 1;\n"
                        "hsb_cmd4000_pre_next_sym   = cdng_cmd4000_pre_tramp | 1;\n"
                        "cdng_cmd4000_main_next_sym = custom_log_cmd4000_main_tramp | 1;\n"
                        "cdng_cmd4000_pre_next_sym  = custom_log_cmd4000_pre_tramp | 1;\n"
                    )
                else:
                    cmd4000_ld_syms += (
                        "hsb_cmd4000_main_next_sym  = custom_log_cmd4000_main_tramp | 1;\n"
                        "hsb_cmd4000_pre_next_sym   = custom_log_cmd4000_pre_tramp | 1;\n"
                    )
            else:
                cmd4000_main_head = "dcal_standalone_cmd4000_main_bridge"
                cmd4000_pre_head = "dcal_standalone_cmd4000_pre_bridge"
                main_target = "cdng_cmd4000_main_tramp" if include_cdng else "custom_log_cmd4000_main_tramp"
                pre_target = "cdng_cmd4000_pre_tramp" if include_cdng else "custom_log_cmd4000_pre_tramp"
                if include_cdng:
                    cmd4000_ld_syms += (
                        "cdng_cmd4000_main_next_sym = custom_log_cmd4000_main_tramp | 1;\n"
                        "cdng_cmd4000_pre_next_sym  = custom_log_cmd4000_pre_tramp | 1;\n"
                    )
                ext_roots.extend([cmd4000_main_head, cmd4000_pre_head])
                dcal_br_S = work / "dcal_standalone_cmd4000_bridges.S"
                dcal_br_S.write_text(
                    ".syntax unified\n.arch armv7-a\n.thumb\n"
                    '.section .text.vfx_mlut_bridges,"ax",%progbits\n'
                    ".global dcal_standalone_cmd4000_main_bridge\n.thumb_func\n"
                    f"dcal_standalone_cmd4000_main_bridge:\n    ldr.w pc, 1f\n    .balign 4\n1:  .word {main_target}\n"
                    ".global dcal_standalone_cmd4000_pre_bridge\n.thumb_func\n"
                    f"dcal_standalone_cmd4000_pre_bridge:\n    ldr.w pc, 1f\n    .balign 4\n1:  .word {pre_target}\n",
                    encoding="ascii",
                )
                ext_sources.append(str(dcal_br_S))

            cdng_ld_head = (
                "PROVIDE(stock_dmm_alloc   = 0x0042c725);\n"
                "PROVIDE(stock_l1_done     = 0x00452a69);\n"
            ) if include_cdng else ""
            cdng_ld_sec = (
                f"  .cdng_gates {CDNG_GATES_VA:#x} : {{ KEEP(*(.cdng_gates*)) }}\n"
                f'  ASSERT(. <= {CDNG_GATES_HI:#x}, "cdng_gates overflow 0x00f31fb0..0x00f32000")\n'
            ) if include_cdng else ""
            ext_res_ld = work / "cp_ext_res.ld"
            ext_res_ld.write_text(
                f"og_gate_outwh_sym         = {(syms['og_gate_outwh'] | 1):#x};\n"
                f"og_gate_cmd4000_main_sym  = {(syms['og_gate_cmd4000_main'] | 1):#x};\n"
                f"og_gate_cmd4000_pre_sym   = {(syms['og_gate_cmd4000_pre'] | 1):#x};\n"
                + cdng_ld_head
                + cmd4000_ld_syms
                + f"SECTIONS {{\n{cdng_ld_sec}"
                + f"  .text {EXT_TEXT_VA:#x} : {{\n"
                + f"    *(.text.vfx_mlut_bridges)\n    *(.text.k58_hooks)\n    *(.text.k58_bridges)\n  }}\n"
                + f'  ASSERT(. <= {EXT_TEXT_HI:#x}, "cp_ext .text bridge overflow")\n'
                + f"  .stream {EXT_STREAM_VA:#x} : {{ *(.cdng_stream*) *(.text*) *(.rodata*) }}\n"
                + f'  ASSERT(SIZEOF(.stream) <= {EXT_STREAM_SZ:#x}, "cp_ext .stream overflow")\n'
                + f"  .bss {EXT_BSS_VA:#x} (NOLOAD) : {{ *(.bss.bound) *(.bss*) *(COMMON) }}\n"
                + f'  ASSERT(SIZEOF(.bss) <= 0x800 && ADDR(.bss) == {EXT_BSS_VA:#x}, "cp_ext .bss contract")\n'
                + f'  .data : {{ *(.data*) }}\n  ASSERT(SIZEOF(.data) == 0, "cp_ext .data must be empty")\n'
                + f"  /DISCARD/ : {{ *(.ARM.exidx*) *(.ARM.extab*) *(.ARM.attributes) *(.note*) *(.comment*) }}\n}}\n",
                encoding="ascii",
            )
            ext_res_elf_path = work / "cp_ext_res.elf"
            run_cmd([
                zig, "cc", "-target", "thumb-freestanding-eabi", "-mcpu=cortex_a9-neon-vfp3",
                "-mfloat-abi=soft", "-Oz", "-g", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fno-jump-tables",
                "-ffunction-sections", "-fdata-sections", "-Wall", "-Wextra", "-Werror",
                *(arg for d in ext_inc_dirs for arg in ("-I", d)), "-nostdlib",
                "-Wl,--gc-sections", "-Wl,--build-id=none",
                *(f"-Wl,-u,{s}" for s in ext_roots),
                "-Wl,-T," + str(ext_res_ld),
                *ext_sources,
                "-o", str(ext_res_elf_path),
            ])
            er_elf = ELFFile(io.BytesIO(ext_res_elf_path.read_bytes()))
            er_syms = {s.name: int(s["st_value"]) for s in er_elf.get_section_by_name(".symtab").iter_symbols() if s.name}
            er_undef = [s.name for s in er_elf.get_section_by_name(".symtab").iter_symbols() if s.name and s["st_shndx"] == "SHN_UNDEF"]
            assert not er_undef, f"Undefined CP ext symbols: {er_undef}"
            er_text = er_elf.get_section_by_name(".text").data()
            er_stream = er_elf.get_section_by_name(".stream").data()
            er_cdng_gates = er_elf.get_section_by_name(".cdng_gates").data() if include_cdng else b""
            assert er_syms["k60_stream_bound"] == EXT_BSS_VA
            assert EXT_TEXT_VA + len(er_text) <= EXT_TEXT_HI and len(er_stream) <= EXT_STREAM_SZ
            if include_cdng:
                assert CDNG_GATES_VA + len(er_cdng_gates) <= CDNG_GATES_HI
            # Build-time Cortex-A9 ISA guard: verify 0 SDIV/UDIV/VFP/NEON instructions
            # across all executable functions in cp_ext_res.elf (.text + .stream) & og_cp.elf (.og_cp_rx).
            try:
                from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
                md_t2 = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
                bad_insns = []
                for elf_lbl, elf_obj, sec_map in (
                    ("cp_ext_res", er_elf, {".text": (EXT_TEXT_VA, er_text), ".stream": (EXT_STREAM_VA, er_stream)}),
                    ("og_cp", elf, {".og_cp_rx": (CP_RX_LO, rx_data)}),
                ):
                    for sym_obj in elf_obj.get_section_by_name(".symtab").iter_symbols():
                        if sym_obj["st_info"]["type"] != "STT_FUNC" or int(sym_obj["st_size"]) == 0:
                            continue
                        sva = int(sym_obj["st_value"]) & ~1
                        ssz = int(sym_obj["st_size"])
                        for _sname, (sbase, sdata) in sec_map.items():
                            if sbase <= sva and sva + ssz <= sbase + len(sdata):
                                soff = sva - sbase
                                for ins in md_t2.disasm(sdata[soff:soff + ssz], sva):
                                    mn = ins.mnemonic.lower()
                                    if mn in ("sdiv", "udiv") or mn.startswith("v") or mn.startswith("f"):
                                        bad_insns.append((elf_lbl, sym_obj.name, hex(ins.address), ins.mnemonic, ins.op_str))
                                break
                assert not bad_insns, f"Forbidden Cortex-A9 Thumb-2 instructions (SDIV/UDIV/VFP/NEON): {bad_insns[:10]}"
            except ImportError:
                pass
            # Build-time guard: k60_stream_select MUST tail-call stock 0x0042feb5 with original SP/r7/lr
            sel_va = er_syms["k60_stream_select"] & ~1
            sel_off = sel_va - EXT_STREAM_VA
            assert (sel_va & 3) == 0 and sel_off >= 0 and sel_off + 28 <= len(er_stream)
            assert "k60_stream_select_try" in er_syms
            assert struct.unpack_from("<I", er_stream, sel_off + 24)[0] == 0x0042FEB5
            ext_bundle = {
                "eb_entry": eb_entry, "eb_helper": eb_helper, "post_mmu_va": post_mmu_va,
                "er_syms": er_syms, "er_text": er_text, "er_stream": er_stream,
                "er_cdng_gates": er_cdng_gates, "cdng_gates_va": CDNG_GATES_VA, "cdng_gates_hi": CDNG_GATES_HI,
                "cmd4000_main_head": cmd4000_main_head, "cmd4000_pre_head": cmd4000_pre_head,
            }

        shutter_bundle: dict | None = None
        if include_shutter_burst and include_cp_ext:
            sb_dir = HERE.parent / "custom-sounds" / "burst" / "async"
            sb_elf_path = work / "cp_shutter_burst.elf"
            run_cmd([
                zig, "cc", "-target", "thumb-freestanding-eabi", "-mcpu=cortex_a9-neon-vfp3",
                "-mfloat-abi=soft", "-Oz", "-g", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fno-jump-tables",
                "-ffunction-sections", "-fdata-sections", "-Wall", "-Wextra", "-Werror",
                "-nostdlib", "-Wl,--gc-sections", "-Wl,--build-id=none",
                "-Wl,-u,admission_gate", "-Wl,-u,begin_gate", "-Wl,-u,app_admission_gate",
                "-Wl,-u,reserve_gate", "-Wl,-u,audio_poll_gate",
                "-Wl,-T," + str(sb_dir / "cp_shutter_burst_handoff.ld"),
                str(sb_dir / "cp_shutter_burst_handoff.c"),
                str(sb_dir / "cp_shutter_burst_handoff.S"),
                str(sb_dir / "cp_shutter_burst_reservation.c"),
                "-o", str(sb_elf_path),
            ])
            sb_elf = ELFFile(io.BytesIO(sb_elf_path.read_bytes()))
            sb_syms = {s.name: int(s["st_value"]) for s in sb_elf.get_section_by_name(".symtab").iter_symbols() if s.name}
            sb_undef = [s.name for s in sb_elf.get_section_by_name(".symtab").iter_symbols() if s.name and s["st_shndx"] == "SHN_UNDEF"]
            assert not sb_undef, f"Undefined shutter burst symbols: {sb_undef}"
            assert sb_syms["audio_poll_gate"] == 0x00BA52E9
            sb_slots = []
            for sname, lo, hi in (
                (".text", 0x0011EA10, 0x0011F000),
                (".hooks", 0x0011FB00, 0x0011FB54),
                (".reservation", 0x0011FB54, 0x0011FC00),
                (".pollgate", 0x00BA52E8, 0x00BA5300),
                (".gates", 0x00BA55E0, 0x00BA5640),
                (".resgate", 0x00BA58C0, 0x00BA58E4),
                (".shutter_ext", SHUTTER_EXT_VA, SHUTTER_EXT_HI),
            ):
                sec = sb_elf.get_section_by_name(sname)
                data = sec.data()
                assert sec["sh_addr"] == lo and lo + len(data) <= hi, (sname, hex(sec["sh_addr"]), len(data), hex(hi))
                sb_slots.append((sname, lo, hi, data))
            sb_bss = sb_elf.get_section_by_name(".bss")
            assert sb_bss is not None, "cp_shutter_burst.elf missing .bss section"
            sb_bss_va = int(sb_bss["sh_addr"])
            sb_bss_sz = int(sb_bss["sh_size"])
            sb_bss_end = sb_bss_va + sb_bss_sz
            BUFFER_AUDIT_PROGRESS_VA = 0x01564FA0
            assert sb_bss_va == 0x01564A84 and sb_bss_end <= BUFFER_AUDIT_PROGRESS_VA, (
                f"cp_shutter_burst .bss {sb_bss_va:#x}..{sb_bss_end:#x} collided with "
                f"buffer_audit progress[2] @ {BUFFER_AUDIT_PROGRESS_VA:#x}!"
            )
            shutter_bundle = {
                "syms": sb_syms, "slots": sb_slots,
                "bss": {"va": hex(sb_bss_va), "bytes": sb_bss_sz, "end": hex(sb_bss_end), "limit": hex(BUFFER_AUDIT_PROGRESS_VA)},
            }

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

    # 4K FF slow-shutter (< 1/25s) guard inside 0x10a000..0x110000 BEFORE combined_rx_crc
    assert not any(cp_out[GUARD_VA - CP_BASE:GUARD_VA - CP_BASE + len(guard_code)]), "r324 guard cave not zero"
    cp_out[GUARD_VA - CP_BASE:GUARD_VA - CP_BASE + len(guard_code)] = guard_code
    assert cp_out[0x10E66C - CP_BASE:0x10E670 - CP_BASE] == bytes.fromhex("01f0f0ba")
    cp_out[0x10E66C - CP_BASE:0x10E670 - CP_BASE] = thumb_branch(0x10E66C, GUARD_VA | 1, link=False)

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

    # S&Q 4KFF: In-place 38 B Thumb-2 patch of R356 Gate 0x10/0x11 (0x00110d86..0x00110dac)
    sq_gate_expect = bytes.fromhex("d0f8801300294ff0100b4fea010c7ff44eaf41f2d811415800294ff0110b4fea010c7ff444af")
    if cp_out[0x110D86 - CP_BASE:0x110DAC - CP_BASE] == sq_gate_expect:
        cp_out[0x110D86 - CP_BASE:0x110DAC - CP_BASE] = sq_gate_bytes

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

    # Bind Bank-1 dispatch table hot u16 slots directly to og_lut_grid_pre_6db656 / dedup_6db6ea
    for slot_sym, fn_sym in (
        ("og_gate_lut_pre_hot_slot", "og_lut_grid_pre_6db656"),
        ("og_gate_lut_dedup_hot_slot", "og_lut_grid_dedup_6db6ea"),
    ):
        hot_off = (syms[fn_sym] | 1) - CP_RX_LO
        assert 0 < hot_off < (CP_RX_HI - CP_RX_LO) and (hot_off & 1) == 1, (fn_sym, hex(hot_off))
        slot_off = syms[slot_sym] - CP_BASE
        assert cp_out[slot_off:slot_off + 2] == b"\x00\x00"
        cp_out[slot_off:slot_off + 2] = struct.pack("<H", hot_off)

    # Non-CMD4000 isolation, repeat-commit 0x5002 preservation, native CP SRC2 proxy, 3D-grid dedup & ClockControl hooks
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
        (0x1E59A8, "44f077f0", "og_gate_vdf_sync", True),
        (0x3D20B0, "09f3d1fa", "og_gate_lut_pre", True),
        (0x3D20EC, "09f3fdfa", "og_gate_lut_dedup", True),
        (0x449274, "d2f130f3", "og_gate_clk_guard", True),
        (0x44E392, "e0f735fe", "og_gate_clk_ctl", True),
    ):
        off = va - CP_BASE
        expect = bytes.fromhex(expect_hex)
        assert cp_out[off:off + 4] == expect, (hex(va), cp_out[off:off + 4].hex(), expect_hex)
        cp_out[off:off + 4] = thumb_branch(va, syms[sym_name], link=link)

    # Variable Gamma endpoints: in-place replacement inside 0x120000..0x128000 (covered by CRC 0xba5a14)
    for lo, hi, padded, _ in gamma_slot_writes:
        cp_out[lo - CP_BASE:hi - CP_BASE] = padded

    # Unified CP Extension (Native 17^3 VFX MLUT 3D-LUT + 5.8K PAL 50p SplitEE)
    if ext_bundle is not None:
        er_syms = ext_bundle["er_syms"]
        post_mmu_va = ext_bundle["post_mmu_va"]
        assert not any(raw[EXT_HELPER_VA - CP_BASE:SHUTTER_EXT_HI - CP_BASE]), "CP .data tail 0x01045670..0x01046000 not zero"
        assert not any(raw[EXT_PAYLOAD - CP_BASE:EXT_PAYLOAD + EXT_STREAM_SZ - CP_BASE]), "CP ROM payload gap not zero"

        def put_ext(va: int, expect_hex: str, new_b: bytes):
            off = va - CP_BASE
            expect = bytes.fromhex(expect_hex)
            assert cp_out[off:off + len(expect)] == expect, (hex(va), cp_out[off:off + len(expect)].hex(), expect_hex)
            cp_out[off:off + len(new_b)] = new_b

        put_ext(0x001086D4, "0000a0e300f020e3706194e5011ba0e3", ext_bundle["eb_entry"])
        put_ext(0x00574D30, "e60e00eb", arm_branch(0x00574D30, post_mmu_va, link=True))
        put_ext(0x00D6EEB4, "00809d02", struct.pack("<I", 0x029C8000))
        put_ext(0x0012814C, "f4ff5100", struct.pack("<I", 0x00522000))
        put_ext(0x001083EC, "ff1f04e3", struct.pack("<I", 0xE3031FFF))
        put_ext(0x00574CE4, "f43f05e3", struct.pack("<I", 0xE3083000))
        if include_cdng:
            cg_va, cg_hi = ext_bundle["cdng_gates_va"], ext_bundle["cdng_gates_hi"]
            assert not any(cp_out[cg_va - CP_BASE:cg_hi - CP_BASE]), "0x00f31fb0..0x00f32000 not zero after .og_cp_gates3"
            cp_out[cg_va - CP_BASE:cg_va - CP_BASE + len(ext_bundle["er_cdng_gates"])] = ext_bundle["er_cdng_gates"]
        cp_out[EXT_HELPER_VA - CP_BASE:EXT_HELPER_VA - CP_BASE + len(ext_bundle["eb_helper"])] = ext_bundle["eb_helper"]
        cp_out[EXT_TEXT_VA - CP_BASE:EXT_TEXT_VA - CP_BASE + len(ext_bundle["er_text"])] = ext_bundle["er_text"]
        cp_out[EXT_PAYLOAD - CP_BASE:EXT_PAYLOAD - CP_BASE + len(ext_bundle["er_stream"])] = ext_bundle["er_stream"]

        # Bind .og_cp_gates3_code jump targets -> .stream (4KFF Log split, LensWB, Bulb Timer, Fast E-Shutter)
        for slot_sym, target_sym in (
            ("og_cp_apply_4slot_proxy_target", "k60_4kff_apply_4slot"),
            ("og_cp_r356_tcalc_proxy_target",  "k60_4kff_tcalc_patch"),
            ("lenswb_wb_bridge_target",        "lenswb_cp_wb_tramp"),
            ("blbt_cap_end_bridge_target",     "blbt_cap_end_tramp"),
            ("es_maxtv1_bridge_target",        "es_maxtv1_tramp"),
            ("es_maxtv2_bridge_target",        "es_maxtv2_tramp"),
        ):
            slot_va = syms[slot_sym]
            target_va = er_syms[target_sym] | 1
            assert EXT_STREAM_VA <= (target_va & ~1) < EXT_STREAM_VA + EXT_STREAM_SZ
            assert CP_GATE3_LO <= slot_va < CP_GATE3_HI and (slot_va & 3) == 0
            put_ext(slot_va, "00000000", struct.pack("<I", target_va))

        for sym_name, va, is_bl, old_hex in (
            ("k60_mlut_boot_bridge",         0x0150A66, True,  "86f19edb"),
            ("k60_mlut_pre_bridge",          0x0A94A0C, False, "80b56f46"),
            ("k60_mlut_lookname_bridge",     0x0A94A32, False, "80b56f46"),
            ("k60_mlut_ei_gain_bridge",      0x0A94A58, False, "80b56f46"),
            ("k60_mlut_user_lut_bridge",     0x0A94A7E, False, "80b56f46"),
            ("k60_mlut_off_bridge",          0x0A94AA4, False, "80b56f46"),
            ("k60_mlut_frame_bridge",          0x0A9520A, True,  "fef7f0fd"),
            ("k60_mlut_preserve_bridge",       0x0A97E7A, True,  "faf7c0fd"),
            ("k60_mlut_preserve_e8e_bridge",   0x0A97EA0, True,  "fbf79efd"),
            ("k60_mlut_preserve_37b0_bridge",  0x0A93856, False, "01910199"),
            ("k60_mlut_reset_bridge",          0x0A252CE, True,  "6ef005ff"),
            ("k60_mlut_vfx_close_bridge",      0x0A940DC, False, "f0b503af"),
            ("k60_mlut_vfx_xfer_close_bridge", 0x0A94ACA, False, "f0b503af"),
            ("k60_isp_color_mutex_bridge",     0x023195A, False, "dbf804c2"),
            ("k60_mlut_uipc_bridge",           0x0A64ACA, True,  "00f01bf8"),
        ):
            put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=is_bl))

        # Playback LUT freeze guard: SequenceAsync_SetBaseSetting bypass SendVEF_SetEffectColorbar 0x0167
        put_ext(0x001A3812, "04d1", bytes.fromhex("04e0"))

        for sym_name, va, old_hex in (
            ("k58_slvsec_policy_bridge",   0x3459BC, "53f14ef6"),
            ("k58_arfocus_window_bridge",  0x9452C4, "f0b503af"),
            ("k58_upm_mode_bridge",        0x457C9C, "f0b503af"),
            ("k58_upm_check_bridge",       0xA24E68, "f0b503af"),
            ("k58_zpd_range_bridge",       0x93D37A, "f0b503af"),
            ("k58_zaf_table_bridge",       0x255FE4, "016845f21f02"),
            ("k58_defaults_bridge",        0x2562E4, "45f22001"),
            ("k58_main_descriptor_bridge", 0x255988, "016845f22002"),
            ("k58_log_index_bridge",       0x89B9EA, "4cf2b061c0f20411"),
            ("k58_lmb_100p_bridge",        0x476066, "8cf80110"),
        ):
            n_nops = (len(bytes.fromhex(old_hex)) - 4) // 2
            put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=False) + nop2 * n_nops)
        put_ext(0x00C98314, "87aa8900", struct.pack("<I", er_syms["k58_stage_bytes"] | 1))
        put_ext(0x00C9831C, "cdac8900", struct.pack("<I", er_syms["k58_seamless_group_bridge"] | 1))
        put_ext(0x0089B4F2, "ff2818bf", bytes.fromhex("1e2838bf"))

        for sym_name, va, is_bl, old_hex in (
            ("k60_stream_select_bridge",            0x0A1E48E, True,  "11f611f5"),
            ("k60_rc_prepare_call_bridge",          0x044A5A0, True,  "fbf700f8"),
            ("k60_preflight_channel_bridge",        0x044A5AE, True,  "01f08ff9"),
            ("k60_terminal_active_call_bridge",     0x0439990, True,  "e1f11ff6"),
            ("k60_terminal_active_hfr_call_bridge", 0x043363C, True,  "e7f1c9f7"),
            ("k60_splitee_pfr_guard_bridge",        0x06CE020, True,  "fbf70bfa"),
            ("k60_splitee_pfr_guard_bridge",        0x0246CC6, True,  "82f0b8f3"),
            ("k60_acquire_esram_guard_bridge",      0x0A24C02, True,  "c6f5f7f5"),
            ("k60_acquire_esram_guard_bridge",      0x0A249E0, True,  "c6f508f7"),
            ("k60_sink_local_bridge",               0x0A20550, True,  "eff6eedb"),
            ("k60_sink_global_bridge",          0x0A20582, True,  "eff6dcdb"),
            ("k60_sink_extra_bridge",           0x0A2073C, True,  "25f6e6f7"),
            ("k60_full_format_begin_bridge",    0x030448A, True,  "c8e90a15"),
            ("k60_full_format_end_bridge",      0x03044F8, True,  "c8f85c00"),
            ("k60_full_format_copy1_bridge",    0x07D50FA, True,  "d0f380fd"),
            ("k60_full_format_copy2_bridge",    0x0A21E3A, True,  "83f14cff"),
            ("k60_full_rc_size_call_bridge",    0x0445664, True,  "706f0c28"),
            ("k60_full_prep_size_call_bridge",  0x04312A2, True,  "dbf87400"),
            ("k60_profile_prep_wh_bridge",      0x0431890, True,  "d0f88000"),
            ("k60_mode_plans_eq_bridge",        0x0449902, True,  "d4f1caf5"),
            ("k60_stream_bridge_geometry",      0x0441200, True,  "85f211f8"),
            ("k60_stream_bridge_geometry",      0x0454952, True,  "71f268fc"),
            ("k60_stream_bridge_nrv",           0x04539AC, True,  "72f2eefb"),
            ("k60_stream_bridge_ipl0",          0x012DE94, True,  "aaf169f1"),
            ("k60_stream_bridge_coefficients",  0x06D86A8, False, "40f04781"),
            ("k60_stream_bridge_subout",        0x0453384, False, "0aae00e0"),
            ("k60_pfr_read_group_row_bridge",   0x0AFF302, True,  "fdf73cf9"),
        ):
            put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=is_bl))

        # S35 4K 3:2 (0x0822) AF/ZPD/IDT hooks (Movie S35 31-row ZPD & 3:2 aspect)
        for sym_name, va, is_bl, old_hex in (
            ("k60_zpd_hw_table_bridge",  0x0A3C976, False, "b1f5106f"),
            ("k60_zpd_grid_desc_bridge", 0x0A3CC96, False, "80b56f46"),
            ("k60_zpd_area_desc_bridge", 0x0A3CC00, False, "f0b503af"),
            ("k60_idt_aspect_r9_bridge", 0x044159A, True,  "d9f85804"),
            ("k60_idt_aspect_r9_bridge", 0x0441AFC, True,  "d9f85804"),
            ("k60_idt_aspect_r5_bridge", 0x0A23D3E, True,  "d5f85804"),
            ("k60_af_aspect_bridge",     0x08AA9EA, False, "40f6e850"),
        ):
            put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=is_bl))

        # Unified DDX hooks: patch stock ROM sites directly -> .cp_ext_text -> .stream
        for sym_name, va, is_bl, old_hex in (
            ("k58_ddx_load_call_bridge",       0x07D9EA6, True,  "fff7e4fa"),
            ("k58_ddx_upd_call_bridge",        0x07DDA94, False, "f0b503af"),
            ("k58_ddx_clr_call_bridge",        0x07DA8B2, True,  "02f01cf8"),
            ("k60_ddx_find_index_call_bridge", 0x0319BD8, False, "f0b503af"),
        ):
            put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=is_bl))

        for sym_name, va, is_bl, prev_sym in (
            ("k60_profile_rc_wh_bridge",       0x04456B4, False, "og_gate_outwh"),
            (ext_bundle["cmd4000_main_head"],  0x03042E8, False, "og_gate_cmd4000_main"),
            (ext_bundle["cmd4000_pre_head"],   0x030C414, False, "og_gate_cmd4000_pre"),
        ):
            prev_ins = thumb_branch(va, syms[prev_sym], link=is_bl)
            put_ext(va, prev_ins.hex(), thumb_branch(va, er_syms[sym_name], link=is_bl))

        if include_hsb:
            put_ext(0x00415EC0, "00f064f8", thumb_branch(0x00415EC0, er_syms["hsb_calc_interval_bridge"], link=True))
            for hsb_va, hsb_old in (
                (0x0041062A, "0ef03ffd"),
                (0x00421092, "b0f5206f"),
                (0x00420B50, "28f158f3"),
                (0x004053F8, "90f87e00"),
                (0x004050CA, "95f87e00"),
                (0x003F2CD8, "d7f808a0"),
                (0x00772CBA, "c5f8f800"),
                (0x003F374E, "e5f188f6"),
                (0x00A0548C, "d3f7e9ff"),
                (0x003F3EAA, "67f124ee"),
                (0x003F19F6, "e7f134f5"),
                (0x00A05C96, "d3f710fc"),
                (0x0041DF5A, "0cf2e0f4"),
                (0x0041DF9A, "0cf2c0f4"),
                (0x00445F18, "28f018ff"),
                (0x00449776, "25f0e9fa"),
                (0x00A0B356, "50f7cee3"),
            ):
                put_ext(hsb_va, hsb_old, thumb_branch(hsb_va, er_syms["hsb_opt_dispatch_bridge"], link=True))

        if include_cdng:
            for sym_name, va, old_hex in (
                ("cdng_bridge_raw_sel",    0x00431CFC, "dbf8e460"),
                ("cdng_bridge_dmm_alloc",  0x00A1FFE0, "0cf6a0f3"),
                ("cdng_bridge_frame_done", 0x0043B54C, "17f08cfa"),
                ("cdng_bridge_enc_type",   0x0043AF50, "4bf80010"),
                ("cdng_gate_stby_fr",      0x00A1E628, "91f87a10"),
            ):
                put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=True))

        for sym_name, va, off_b in (
            ("k60_stream_bridge_receiver", 0x02411B8, 0xE8),
            ("k60_stream_bridge_ipl0key",  0x02412B8, 0xDC),
            ("k60_stream_bridge_ipl1key",  0x02415FC, 0xE0),
            ("k60_stream_bridge_ipl2key",  0x0241934, 0xE4),
        ):
            put_ext(va, "286ac4f8" + f"{off_b:02x}00", thumb_branch(va, er_syms[sym_name], link=False) + nop2)

        # Stage 1/2 Display Color Calibration: 3 single-caller zero-flicker VPH P1 hooks (r4=logical_disp)
        for sym_name, va, old_hex in (
            ("dcal_vph_rgb_gain_bridge", 0x00AC25E2, "05f0c4fa"),
            ("dcal_vph_mtx2_bridge",     0x004C06EC, "07f268f2"),
            ("dcal_vph_gamma_bridge",    0x004C06FC, "07f2e0f2"),
        ):
            put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=True))

        # Auto Review (PreReview) Custom Creative Look fix (zero CRC impact on 0x00118000..0x0011e000)
        if include_autoreview_cl:
            put_ext(0x0079D918, "f0b503af", thumb_branch(0x0079D918, er_syms["arcl_prereview_tone_bridge"], link=False))
            put_ext(0x0022325C, "82f1b099", thumb_branch(0x0022325C, er_syms["arcl_prereview_grid_bridge"], link=False))

        # Native ISP frontend ARRI LogC3/AWG3 (mode 1) & RED Log3G10/RWG (mode 2) hooks
        put_ext(0x003D072A, "00290d91", thumb_branch(0x003D072A, er_syms["custom_log_gamma_bridge"], link=False))
        put_ext(0x006A4D4A, "f0b503af", thumb_branch(0x006A4D4A, er_syms["custom_log_matrix_bridge"], link=False))

        # Real-Time Exposure Waveform V2 + CP IPC (0xe9 LTC / 0xe8 WFM2 / 0xe7 LensWB / 0xe6 BulbTimer) hooks
        if include_wfm2:
            for sym_name, va, is_bl, old_hex in (
                ("wfm2_cp_opd_publish_bridge", 0x002B402A, True,  "88f850a6"),
                ("wfm2_cp_vsync_arm_bridge",   0x00AA8A96, False, "45ea0104"),
                ("wfm2_cp_vdf_div_bridge",     0x0062BCA2, True,  "99f8cd01"),
                ("wfm2_cp_notify_bridge",      0x001A8CE6, False, "0bf10a01"),
                ("wfm2_cp_orient_rx_bridge",   0x00425EFA, False, "25f07040"),
            ):
                put_ext(va, old_hex, thumb_branch(va, er_syms[sym_name], link=is_bl))

        # Per-Lens WB Transmittance Compensation (Method 27 / LENSWB)
        put_ext(0x00982CF0, "2080b0bd", thumb_branch(0x00982CF0, syms["lenswb_wb_bridge"], link=False))

        # Mechanical/EFCS Bulb Timer 2..900s (Method 28 / BLBT):
        # 6 BL sites route through hsb_opt_dispatch_bridge; 1 B.W site keeps blbt_cap_end_bridge
        if include_hsb:
            for blbt_va, blbt_old in (
                (0x003F079A, "15f29cf7"),
                (0x00407674, "b0f86650"),
                (0x0040754A, "1df035f8"),
                (0x00A0BAA4, "07f0f1fa"),
                (0x003F0AD8, "24f258f4"),
                (0x003F14E8, "03f08afc"),
            ):
                put_ext(blbt_va, blbt_old, thumb_branch(blbt_va, er_syms["hsb_opt_dispatch_bridge"], link=True))
            put_ext(0x003F0B84, "47f65821", thumb_branch(0x003F0B84, syms["blbt_cap_end_bridge"], link=False))
            put_ext(0x00407740, "01d1", bytes.fromhex("00bf"))

        # Native Electronic Shutter Fast Tv 1/10000 - 1/25600 (Method 29)
        if include_hsb:
            for es_va, es_old in (
                (0x0077E75C, "4af2ce40"),
                (0x002CC00A, "adf89c80"),
                (0x002CC424, "adf89440"),
                (0x002CC72E, "adf89460"),
                (0x002E6A50, "27f81e5c"),
                (0x002C9138, "4af2ce41"),
                (0x002C9236, "c0f24810"),
                (0x002C9888, "4af2ce40"),
            ):
                put_ext(es_va, es_old, thumb_branch(es_va, er_syms["hsb_opt_dispatch_bridge"], link=True))
            put_ext(0x0077DE54, "02460198", thumb_branch(0x0077DE54, syms["es_maxtv1_bridge"], link=False))
            put_ext(0x0077DE7E, "8c460246", thumb_branch(0x0077DE7E, syms["es_maxtv2_bridge"], link=False))

        for va in (0x00BF27FC, 0x00BF28B0):
            put_ext(va, "45916c00", struct.pack("<I", er_syms["k60_stream_query"] | 1))

    # Optional Hardware-Safe Async Burst Shutter Sound Retrigger (requires CP ext boot-mapped 0x01045000 page)
    shutter_sound_crc: str | None = None
    if shutter_bundle is not None:
        sb_syms = shutter_bundle["syms"]
        assert not any(raw[0x00BA52E8 - CP_BASE:0x00BA5300 - CP_BASE]), "0xba52e8..0xba5300 not zero"
        for _, lo, hi, data in shutter_bundle["slots"]:
            cp_out[lo - CP_BASE:hi - CP_BASE] = bytes(hi - lo)
            cp_out[lo - CP_BASE:lo - CP_BASE + len(data)] = data
        # Guard: preserve aspect_prereview_resident (28 B @ 0x00ba58e4..0x00ba5900) verbatim from input CP!
        assert cp_out[0x00BA58E4 - CP_BASE:0x00BA5900 - CP_BASE] == raw[0x00BA58E4 - CP_BASE:0x00BA5900 - CP_BASE], \
            "aspect_prereview_resident @ 0x00ba58e4..0x00ba5900 was modified!"
        for site_va, gate_sym in (
            (0x005DDC24, "admission_gate"),
            (0x005DDD08, "begin_gate"),
            (0x005DEC74, "app_admission_gate"),
            (0x005DF3CE, "reserve_gate"),
        ):
            want_ins = thumb_branch(site_va, sb_syms[gate_sym], link=False)
            assert cp_out[site_va - CP_BASE:site_va - CP_BASE + 4] == want_ins, (hex(site_va), gate_sym)
        assert cp_out[0x00A55A48 - CP_BASE:0x00A55A4C - CP_BASE] == bytes.fromhex("00f000b8")
        cp_out[0x00A55A48 - CP_BASE:0x00A55A4C - CP_BASE] = thumb_branch(0x00A55A48, sb_syms["audio_poll_gate"], link=False)
        sound_crc_val = zlib.crc32(cp_out[0x0011E000 - CP_BASE:0x00120000 - CP_BASE]) ^ 0xFFFFFFFF
        struct.pack_into("<I", cp_out, 0x00BA51EC - CP_BASE, sound_crc_val)
        shutter_sound_crc = hex(sound_crc_val)

    shutter_angle = build_shutter_angle_cp(cp_out, zig) if include_shutter_angle else None

    # Recompute 3 CP CRCs + R356 HEAD payload/header CRCs @ 0x110018
    for crc_va, lo, hi in ((0xBA5A14, 0x120000, 0x128000), (0x11AFDC, 0x110020, 0x111000), (0xBA5A10, 0x118000, 0x11E000)):
        struct.pack_into("<I", cp_out, crc_va - CP_BASE, zlib.crc32(cp_out[lo - CP_BASE:hi - CP_BASE]))
    hdr_list = list(struct.unpack_from("<8I", cp_out, 0x110000 - CP_BASE))
    if hdr_list[2] == 0x2FB2:
        hdr_list[6] = zlib.crc32(cp_out[0x111000 - CP_BASE:0x111000 - CP_BASE + hdr_list[2]])
        hdr_list[7] = zlib.crc32(struct.pack("<7I", *hdr_list[:7]))
        struct.pack_into("<2I", cp_out, 0x110018 - CP_BASE, hdr_list[6], hdr_list[7])

    if ext_bundle is not None:
        assert cp_out[CP_DATA_LO - CP_BASE:EXT_HELPER_VA - CP_BASE] == raw[CP_DATA_LO - CP_BASE:EXT_HELPER_VA - CP_BASE]
        assert cp_out[0:0x1083EC - CP_BASE] == raw[0:0x1083EC - CP_BASE]
        assert cp_out[0x1083F0 - CP_BASE:0x1086D4 - CP_BASE] == raw[0x1083F0 - CP_BASE:0x1086D4 - CP_BASE]
        assert cp_out[0x1086E4 - CP_BASE:CP_RX_LO - CP_BASE] == raw[0x1086E4 - CP_BASE:CP_RX_LO - CP_BASE]
    else:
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
        "r324_slowshutter_guard_bytes": len(guard_code),
        "cp_ext_stream_bytes": len(ext_bundle["er_stream"]) if ext_bundle is not None else 0,
        "shutter_burst_async_sound_crc": shutter_sound_crc,
        "shutter_angle": shutter_angle,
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
    parser.add_argument("--no-cp-ext", action="store_true", help="Omit Native 17^3 VFX MLUT 3D-LUT & 5.8K PAL 50p CP extension on cpapp-b.bin")
    parser.add_argument("--no-shutter-burst", action="store_true", help="Omit hardware-safe async burst shutter sound retrigger on cpapp-b.bin")
    parser.add_argument("--no-autoreview-cl", action="store_true", help="Omit Auto Review (PreReview) Custom Creative Look fix on cpapp-b.bin")
    parser.add_argument("--no-wfm2", action="store_true", help="Omit Real-Time Exposure Waveform V2 CP collector hooks on cpapp-b.bin")
    parser.add_argument("--no-hsb", action="store_true", help="Omit High-Speed Continuous Burst (20/30fps) CP hooks on cpapp-b.bin")
    parser.add_argument("--no-cdng", action="store_true", help="Omit Internal CinemaDNG RAW Video CP hooks on cpapp-b.bin")
    parser.add_argument("--no-shutter-angle", action="store_true", help="Omit Shutter Angle exact shutter-code CP hooks on cpapp-b.bin")
    args = parser.parse_args(argv)

    summary = {}
    if args.input_dmm:
        summary["dmmcfg"] = build_dmmcfg(args.input_dmm, args.out_dir / "DmmCfg.bin")
    if args.input_av:
        summary["avcam"] = build_avcam(args.input_av, args.out_dir / "av-cam.bin", args.zig, include_ff_proxy_hooks=not args.no_ff_proxy_hooks)
    if args.input_cp:
        summary["cp"] = build_cp(
            args.input_cp,
            args.out_dir / "cpapp-b.bin",
            args.zig,
            include_gamma_endpoints=not args.no_gamma_endpoints,
            include_cp_ext=not args.no_cp_ext,
            include_shutter_burst=not args.no_shutter_burst,
            include_autoreview_cl=not args.no_autoreview_cl,
            include_wfm2=not args.no_wfm2,
            include_hsb=not args.no_hsb,
            include_cdng=not args.no_cdng,
            include_shutter_angle=not args.no_shutter_angle,
        )
    if not summary:
        parser.error("Provide at least one of --input-dmm, --input-av, or --input-cp")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
