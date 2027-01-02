"""SA07 AF dictionary unpacker, verifier, and 0-byte-diff repacker.

Verified 13-layer / 28-tensor specification of pdn_dic.bin (72,988 B) directly
from SA_PDN__SA07 (0x1c28..0x1cf0 tensor table + T[26] per-layer Q-shifts):
  L0  Conv2d(1,  6, k=3)            Q14  T[00] (144 B, PAD4)   + T[01] (16 B, 6+2 pad)
  L1  Conv2d(6,  6, k=3)            Q13  T[02] (864 B, PAD4)   + T[03] (16 B, 6+2 pad)
  L2  Conv2d(6, 12, k=3)            Q12  T[04] (1728 B, PAD4)  + T[05] (24 B)
  L3  Conv2d(12,24, k=3, groups=6)  Q13  T[06] (1152 B, PAD4)  + T[07] (48 B)
  L4  Conv2d(24,12, k=1)            Q12  T[08] (576 B, DENSE)  + T[09] (24 B)
  L5  Conv2d(12,24, k=3, groups=6)  Q14  T[10] (1152 B, PAD4)  + T[11] (48 B)
  L6  Conv2d(24,12, k=1)            Q13  T[12] (576 B, DENSE)  + T[13] (24 B)
  L7  Conv2d(12,24, k=3, groups=6)  Q12  T[14] (1152 B, PAD4)  + T[15] (48 B)
  L8  Conv2d(24,48, k=1)            Q13  T[16] (2304 B, DENSE) + T[17] (96 B)
  L9  Conv2d(48,96, k=5, groups=6)  Q9   T[18] (61440 B, PAD8) + T[19] (192 B)
  L10 Linear(96, 1)  [Head 1]       Q11  T[20] (192 B, DENSE)  + T[21] (8 B, 1+3 pad)
  L11 Linear(96, 1)  [Head 2]       Q10  T[22] (192 B, DENSE)  + T[23] (8 B, 1+3 pad)
  L12 Linear(96, 1)  [Head 3]       Q10  T[24] (192 B, DENSE)  + T[25] (8 B, 1+3 pad)
  META Q-shift & clamp table             T[26] (104 B = 13 x 4 i16)
  META Post-proc / calibration           T[27] (660 B = 330 i16)
"""
from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Tuple

import numpy as np

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import SABIN_DIR as OFFICIAL_SABIN  # noqa: E402

TARGET_SPECS: Dict[str, int] = {
    "pdn_dic.bin": 72988,
    "fdn_front_dict.bin": 103316,
    "fdn_side_dict.bin": 103316,
    "aed2_dic1.bin": 460032,
    "aed2_dic2.bin": 568000,
    "aed2_dica_s2f.bin": 580,
    "aed2_dicb_s2f.bin": 580,
    "bed_dic1.bin": 460032,
    "bed_dic2.bin": 78828,
}

# Exact 28-tensor verified layout from SA_PDN__SA07 (0x1c28..0x1cf0)
PDN_TENSORS: List[Tuple[str, int, int, str]] = [
    ("L0_w",      0x00000, 0x00090, "PAD4"),   # Conv(1->6, 3x3)
    ("L0_b",      0x00090, 0x000A0, "DENSE"),  # 6 + 2 pad
    ("L1_w",      0x000A0, 0x00400, "PAD4"),   # Conv(6->6, 3x3)
    ("L1_b",      0x00400, 0x00410, "DENSE"),  # 6 + 2 pad
    ("L2_w",      0x00410, 0x00AD0, "PAD4"),   # Conv(6->12, 3x3)
    ("L2_b",      0x00AD0, 0x00AE8, "DENSE"),  # 12
    ("L3_w",      0x00AE8, 0x00F68, "PAD4"),   # Conv(12->24, 3x3, g=6)
    ("L3_b",      0x00F68, 0x00F98, "DENSE"),  # 24
    ("L4_w",      0x00F98, 0x011D8, "DENSE"),  # Conv(24->12, 1x1)
    ("L4_b",      0x011D8, 0x011F0, "DENSE"),  # 12
    ("L5_w",      0x011F0, 0x01670, "PAD4"),   # Conv(12->24, 3x3, g=6)
    ("L5_b",      0x01670, 0x016A0, "DENSE"),  # 24
    ("L6_w",      0x016A0, 0x018E0, "DENSE"),  # Conv(24->12, 1x1)
    ("L6_b",      0x018E0, 0x018F8, "DENSE"),  # 12
    ("L7_w",      0x018F8, 0x01D78, "PAD4"),   # Conv(12->24, 3x3, g=6)
    ("L7_b",      0x01D78, 0x01DA8, "DENSE"),  # 24
    ("L8_w",      0x01DA8, 0x026A8, "DENSE"),  # Conv(24->48, 1x1)
    ("L8_b",      0x026A8, 0x02708, "DENSE"),  # 48
    ("L9_w",      0x02708, 0x11708, "PAD8"),   # Conv(48->96, 5x5, g=6)
    ("L9_b",      0x11708, 0x117C8, "DENSE"),  # 96
    ("L10_w",     0x117C8, 0x11888, "DENSE"),  # Linear(96->1) Head1
    ("L10_b",     0x11888, 0x11890, "DENSE"),  # 1 + 3 pad
    ("L11_w",     0x11890, 0x11950, "DENSE"),  # Linear(96->1) Head2
    ("L11_b",     0x11950, 0x11958, "DENSE"),  # 1 + 3 pad
    ("L12_w",     0x11958, 0x11A18, "DENSE"),  # Linear(96->1) Head3
    ("L12_b",     0x11A18, 0x11A20, "DENSE"),  # 1 + 3 pad
    ("Q_shifts",  0x11A20, 0x11A88, "DENSE"),  # 13 x 4 i16: [-2^S, 2^(S-1)-1, 0, -2^(S-1)]
    ("Post_proc", 0x11A88, 0x11D1C, "DENSE"),  # 330 i16 post-processing / calibration
]

PDN_Q_SHIFTS = [14, 13, 12, 13, 12, 14, 13, 12, 13, 9, 11, 10, 10]


@dataclass
class S2FTable:
    thresholds: np.ndarray
    flags: np.ndarray
    lut: np.ndarray


def unpack_s2f(raw: bytes) -> S2FTable:
    if len(raw) != 580:
        raise ValueError(f"Expected 580 B for s2f table, got {len(raw)}")
    thresholds = np.zeros(8, dtype=np.float32)
    flags = np.zeros(8, dtype=np.uint32)
    for i in range(8):
        th, fl = struct.unpack_from("<fI", raw, i * 8)
        thresholds[i] = th
        flags[i] = fl
    lut = np.frombuffer(raw, dtype="<f4", count=129, offset=64).copy()
    return S2FTable(thresholds=thresholds, flags=flags, lut=lut)


def pack_s2f(tbl: S2FTable) -> bytes:
    buf = bytearray(580)
    for i in range(8):
        struct.pack_into("<fI", buf, i * 8, float(tbl.thresholds[i]), int(tbl.flags[i]))
    buf[64:580] = tbl.lut.astype("<f4").tobytes()
    return bytes(buf)


def unpack_pdn(raw: bytes) -> Dict[str, np.ndarray]:
    if len(raw) != 72988:
        raise ValueError(f"Expected 72988 B for pdn_dic.bin, got {len(raw)}")
    out: Dict[str, np.ndarray] = {}
    for name, start, end, kind in PDN_TENSORS:
        arr = np.frombuffer(raw[start:end], dtype="<i2").copy()
        if kind == "PAD4":
            out[name] = arr.reshape(-1, 4)
        elif kind == "PAD8":
            out[name] = arr.reshape(-1, 8)
        else:
            out[name] = arr
    return out


def pack_pdn(tensors: Dict[str, np.ndarray]) -> bytes:
    parts = []
    for name, start, end, kind in PDN_TENSORS:
        arr = np.asarray(tensors[name], dtype="<i2")
        if kind == "PAD4":
            arr = arr.reshape(-1, 4).copy()
            arr[:, 3] = 0
        elif kind == "PAD8":
            arr = arr.reshape(-1, 8).copy()
            arr[:, 5:8] = 0
        b = arr.tobytes()
        expected = end - start
        if len(b) != expected:
            raise ValueError(f"{name}: expected {expected} B, got {len(b)} B")
        parts.append(b)
    return b"".join(parts)


@dataclass
class FdnBlock:
    kind: str  # "CONV", "FC", "META_12x2"
    offset: int
    header: Tuple[int, ...]
    weight: np.ndarray | None = None  # <i2
    bias: np.ndarray | None = None    # <i4


def unpack_fdn(raw: bytes) -> List[FdnBlock]:
    """Unpack 103,316 B fdn_front_dict.bin / fdn_side_dict.bin (26 self-describing blocks)."""
    if len(raw) != 103316:
        raise ValueError(f"Expected 103316 B for FDN dict, got {len(raw)}")
    pos = 0
    blocks: List[FdnBlock] = []
    while pos < len(raw):
        if pos + 48 <= len(raw) and struct.unpack_from("<12I", raw, pos) == (2,) * 12:
            blocks.append(FdnBlock("META_12x2", pos, (2,) * 12))
            pos += 48
            continue
        if pos + 52 <= len(raw):
            u = struct.unpack_from("<13I", raw, pos)
            in_c, out_c, g, kh, kw_p, ph, pw, sh, sw, out_c2, inc_g, kh2, kw_p2 = u
            if (
                1 <= in_c <= 512 and 1 <= out_c <= 512 and 1 <= g <= 64
                and out_c == out_c2 and in_c == g * inc_g and kh == kh2 and kw_p == kw_p2
                and kh in (1, 3, 5) and kw_p >= kh and sh in (1, 2)
            ):
                wb = out_c * inc_g * kh * kw_p * 2
                bb = out_c * 4
                w = np.frombuffer(raw[pos + 52 : pos + 52 + wb], dtype="<i2").reshape(out_c, inc_g, kh, kw_p).copy()
                b = np.frombuffer(raw[pos + 52 + wb : pos + 52 + wb + bb], dtype="<i4").copy()
                blocks.append(FdnBlock("CONV", pos, u, w, b))
                pos += 52 + wb + bb
                continue
        if pos + 8 <= len(raw):
            in_f, out_f = struct.unpack_from("<2I", raw, pos)
            if in_f == 144 and out_f == 1:
                wb = in_f * out_f * 2
                bb = out_f * 4
                w = np.frombuffer(raw[pos + 8 : pos + 8 + wb], dtype="<i2").reshape(out_f, in_f).copy()
                b = np.frombuffer(raw[pos + 8 + wb : pos + 8 + wb + bb], dtype="<i4").copy()
                blocks.append(FdnBlock("FC", pos, (in_f, out_f), w, b))
                pos += 8 + wb + bb
                continue
        raise ValueError(f"Unrecognized FDN block at 0x{pos:05x}")
    return blocks


def pack_fdn(blocks: List[FdnBlock]) -> bytes:
    """Repack 26 FDN blocks into exact 103,316 B binary (enforcing kw padding zeros)."""
    parts: List[bytes] = []
    for blk in blocks:
        if blk.kind == "META_12x2":
            parts.append(struct.pack("<12I", *blk.header))
        elif blk.kind == "CONV":
            kh, kw_p = blk.header[3], blk.header[4]
            w = np.asarray(blk.weight, dtype="<i2").copy()
            if kw_p > kh:
                w[:, :, :, kh:] = 0
            b = np.asarray(blk.bias, dtype="<i4")
            parts.append(struct.pack("<13I", *blk.header) + w.tobytes() + b.tobytes())
        elif blk.kind == "FC":
            w = np.asarray(blk.weight, dtype="<i2")
            b = np.asarray(blk.bias, dtype="<i4")
            parts.append(struct.pack("<2I", *blk.header) + w.tobytes() + b.tobytes())
        else:
            raise ValueError(f"Unknown FDN block kind: {blk.kind}")
    out = b"".join(parts)
    if len(out) != 103316:
        raise ValueError(f"Repacked FDN length {len(out)} != 103316")
    return out


# Shared Stage-2 Eye Refiner CNN (52,736 B = 0xce00 + 180 B clamps + 516 B shift table)
# Verified identical offsets in SA_BED__SA07 ov8 (@0x0df8..0x0e38) & SA_AED2_SA07 ov9 (@0x0f7e..0x0fbc):
#   bed_dic2.bin  base = 0x06334 (len=78,828 B)
#   aed2_dic2.bin base = 0x7d9bc (len=568,000 B)
STAGE2_BASE_OFFSETS: Dict[str, int] = {
    "bed_dic2.bin": 0x06334,
    "aed2_dic2.bin": 0x7D9BC,
}

STAGE2_TENSORS: List[Tuple[str, int, int, str]] = [
    ("FA_b", 0x00000, 0x00008, "DENSE"),  # 1 + 3 pad (Linear 648->1 score)
    ("FA_w", 0x00008, 0x00518, "DENSE"),  # 648
    ("FB_b", 0x00518, 0x00520, "DENSE"),  # 2 + 2 pad (Linear 648->2 dx/dy)
    ("FB_w", 0x00520, 0x00F40, "DENSE"),  # 2 x 648
    ("L3_b", 0x00F40, 0x00F58, "DENSE"),  # 12
    ("L3_w", 0x00F58, 0x01618, "PAD4"),   # Conv(6->12, 3x3)
    ("L4_b", 0x01618, 0x016A8, "DENSE"),  # 72
    ("L4_w", 0x016A8, 0x0BF68, "PAD4"),   # Conv(25->72, 3x3)
    ("ID_k", 0x0BF68, 0x0BFB8, "PAD4"),   # 5x5 identity kernel (fixed [2,2]=16384)
    ("L0_b", 0x0BFB8, 0x0BFC8, "DENSE"),  # 6 + 2 pad
    ("L0_w", 0x0BFC8, 0x0C058, "PAD4"),   # Conv(1->6, 3x3)
    ("L1_b", 0x0C058, 0x0C070, "DENSE"),  # 12
    ("L1_w", 0x0C070, 0x0C730, "PAD4"),   # Conv(6->12, 3x3, s=1)
    ("L2_b", 0x0C730, 0x0C740, "DENSE"),  # 6 + 2 pad
    ("L2_w", 0x0C740, 0x0CE00, "PAD4"),   # Conv(12->6, 3x3)
]


def unpack_stage2(full_dic2: bytes, base_off: int) -> Tuple[Dict[str, np.ndarray], np.ndarray, np.ndarray]:
    """Unpack Stage-2 52,736 B weights + 180 B int32 clamps + 516 B int8 shift table."""
    s2 = full_dic2[base_off : base_off + 0xCE00]
    if len(s2) != 0xCE00:
        raise ValueError(f"Truncated Stage-2 slice at 0x{base_off:x}: {len(s2)}")
    out: Dict[str, np.ndarray] = {}
    for name, start, end, kind in STAGE2_TENSORS:
        arr = np.frombuffer(s2[start:end], dtype="<i2").copy()
        out[name] = arr.reshape(-1, 4) if kind == "PAD4" else arr
    clamps = np.frombuffer(full_dic2[base_off + 0xCE00 : base_off + 0xCEB4], dtype="<i4").copy()
    shifts = np.frombuffer(full_dic2[base_off + 0xCEB4 : base_off + 0xCEB4 + 516], dtype="<i1").copy()
    return out, clamps, shifts


def pack_stage2(full_dic2_template: bytes, base_off: int, tensors: Dict[str, np.ndarray]) -> bytes:
    """Repack Stage-2 weights into full dic2 binary, preserving Stage-1, clamps, shifts, and footer."""
    parts = []
    for name, start, end, kind in STAGE2_TENSORS:
        arr = np.asarray(tensors[name], dtype="<i2")
        if kind == "PAD4":
            arr = arr.reshape(-1, 4).copy()
            arr[:, 3] = 0
        b = arr.tobytes()
        if len(b) != end - start:
            raise ValueError(f"Stage-2 {name}: expected {end-start} B, got {len(b)} B")
        parts.append(b)
    s2_bytes = b"".join(parts)
    assert len(s2_bytes) == 0xCE00
    buf = bytearray(full_dic2_template)
    buf[base_off : base_off + 0xCE00] = s2_bytes
    return bytes(buf)


# =============================================================================
# Verified 76-tensor Stage-1 layout of SA_BED__SA07 across full = bed_dic1 + bed_dic2
#   full[0x00000..0x75990] (481,680 B): Stage-1 weights & biases (spans bed_dic1[0..0x70500] + bed_dic2[0..0x5490])
#   full[0x75990..0x75CE4] (    852 B): Stage-1 213 int32 clamps (read-only)
#   full[0x75CE4..0x76834] (  2,896 B): Stage-1 2896 int8 shifts (read-only)
#   full[0x76834..0x838EC] ( 53,432 B): Stage-2 OV8 eye refiner = bed_dic2[0x06334:]
# Tuple format: (name, byte_offset_in_full, stored_shape, active_shape)
# =============================================================================
BED_DIC1_SIZE = 0x70500  # 460,032 B
BED_DIC2_SIZE = 0x133EC  #  78,828 B
BED_S1_CLAMPS_OFF = 0x75990
BED_S1_SHIFTS_OFF = 0x75CE4
BED_S2_FULL_OFF = 0x76834  # == BED_DIC1_SIZE + 0x06334

BED_STAGE1_TENSORS: List[Tuple[str, int, Tuple[int, ...], Tuple[int, ...]]] = [
    # OV1 (64x64 stem)
    ("ov1_l0_b",  0x49438, (8,),             (6,)),
    ("ov1_l0_w",  0x49448, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov1_l1_b",  0x4D7B0, (12,),            (12,)),
    ("ov1_l1_w",  0x4D7C8, (12, 6, 3, 4),    (12, 6, 3, 3)),
    ("ov1_l2_b",  0x74BF8, (12,),            (12,)),
    ("ov1_l2_w",  0x74C10, (12, 12, 3, 4),   (12, 12, 3, 3)),
    # OV2 (32x32 stem)
    ("ov2_l0_b",  0x4B9F0, (8,),             (6,)),
    ("ov2_l0_w",  0x4BA00, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov2_l1_b",  0x51160, (12,),            (12,)),
    ("ov2_l1_w",  0x51178, (12, 6, 3, 4),    (12, 6, 3, 3)),
    # OV3 (skip 14x14 branch)
    ("ov3_l0_b",  0x46EA8, (12,),            (12,)),
    ("ov3_l0_w",  0x46EC0, (12, 24),         (12, 24)),
    ("ov3_l1_b",  0x49300, (12,),            (12,)),
    ("ov3_l1_w",  0x49318, (12, 1, 3, 4),    (12, 1, 3, 3)),
    # OV4 (main 28x28 + SE)
    ("ov4_l0_b",  0x46C50, (12,),            (12,)),
    ("ov4_l0_w",  0x46C68, (12, 24),         (12, 24)),
    ("ov4_l1_b",  0x47100, (32,),            (30,)),
    ("ov4_l1_w",  0x47140, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov4_se1",   0x43BC0, (10, 32),         (10, 30)),
    ("ov4_se2",   0x43E40, (30, 12),         (30, 10)),
    ("ov4_l2_b",  0x494D8, (12,),            (12,)),
    ("ov4_l2_w",  0x494F0, (12, 32),         (12, 30)),
    # OV5 (28x28 -> 14x14 + SE)
    ("ov5_l0_b",  0x497F0, (32,),            (30,)),
    ("ov5_l0_w",  0x49830, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov5_se1",   0x44110, (10, 32),         (10, 30)),
    ("ov5_se2",   0x44390, (30, 12),         (30, 10)),
    # OV6 Branch A (2x PW-DW-SE -> 7x7x42)
    ("ov6_pw1_b", 0x4BA90, (44,),            (42,)),
    ("ov6_pw1_w", 0x4BAE8, (42, 48),         (42, 42)),
    ("ov6_dw1_b", 0x4D190, (44,),            (42,)),
    ("ov6_dw1_w", 0x4D1E8, (42, 1, 3, 4),    (42, 1, 3, 3)),
    ("ov6_se1_1", 0x44660, (14, 44),         (14, 42)),
    ("ov6_se1_2", 0x44B30, (42, 16),         (42, 14)),
    ("ov6_pw2_b", 0x4DE88, (44,),            (42,)),
    ("ov6_pw2_w", 0x4DEE0, (42, 48),         (42, 42)),
    ("ov6_dw2_b", 0x4EEA0, (44,),            (42,)),
    ("ov6_dw2_w", 0x4EEF8, (42, 1, 3, 4),    (42, 1, 3, 3)),
    ("ov6_se2_1", 0x45070, (14, 44),         (14, 42)),
    ("ov6_se2_2", 0x45540, (42, 16),         (42, 14)),
    # OV6 Branch B (pool 14->7 -> 7x7x18)
    ("ov6_bpw_b", 0x4CAA8, (20,),            (18,)),
    ("ov6_bpw_w", 0x4CAD0, (18, 48),         (18, 42)),
    ("ov6_bdw_b", 0x4D5D8, (20,),            (18,)),
    ("ov6_bdw_w", 0x4D600, (18, 1, 3, 4),    (18, 1, 3, 3)),
    # OV7 5 parallel branches (1x1 60->12 + 5x5 12->30)
    ("ov7_pw0_b", 0x4F2E8, (12,),            (12,)),
    ("ov7_pw0_w", 0x4F300, (12, 64),         (12, 60)),
    ("ov7_pw1_b", 0x4F900, (12,),            (12,)),
    ("ov7_pw1_w", 0x4F918, (12, 64),         (12, 60)),
    ("ov7_pw2_b", 0x4FF18, (12,),            (12,)),
    ("ov7_pw2_w", 0x4FF30, (12, 64),         (12, 60)),
    ("ov7_pw3_b", 0x50530, (12,),            (12,)),
    ("ov7_pw3_w", 0x50548, (12, 64),         (12, 60)),
    ("ov7_pw4_b", 0x50B48, (12,),            (12,)),
    ("ov7_pw4_w", 0x50B60, (12, 64),         (12, 60)),
    ("ov7_c50_b", 0x51838, (32,),            (30,)),
    ("ov7_c50_w", 0x51878, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov7_c51_b", 0x588F8, (32,),            (30,)),
    ("ov7_c51_w", 0x58938, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov7_c52_b", 0x5F9B8, (32,),            (30,)),
    ("ov7_c52_w", 0x5F9F8, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov7_c53_b", 0x66A78, (32,),            (30,)),
    ("ov7_c53_w", 0x66AB8, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov7_c54_b", 0x6DB38, (32,),            (30,)),
    ("ov7_c54_w", 0x6DB78, (30, 12, 5, 8),   (30, 12, 5, 5)),
    # OV7 SE + FC1 + 5 heads
    ("ov7_se1",   0x45A80, (15, 152),        (15, 150)),
    ("ov7_se2",   0x00000, (150, 16),        (150, 15)),
    ("ov7_fc1_b", 0x012C0, (100,),           (100,)),
    ("ov7_fc1_w", 0x01388, (100, 1352),      (100, 1350)),
    ("h0_b",      0x433C8, (4,),             (4,)),
    ("h0_w",      0x433D0, (4, 100),         (4, 100)),
    ("h1_b",      0x436F0, (4,),             (2,)),
    ("h1_w",      0x436F8, (2, 100),         (2, 100)),
    ("h2_b",      0x43888, (4,),             (2,)),
    ("h2_w",      0x43890, (2, 100),         (2, 100)),
    ("h3_b",      0x43A20, (4,),             (1,)),
    ("h3_w",      0x43A28, (1, 100),         (1, 100)),
    ("h4_b",      0x43AF0, (4,),             (1,)),
    ("h4_w",      0x43AF8, (1, 100),         (1, 100)),
]


def unpack_bed_stage1(dic1: bytes, dic2: bytes) -> Tuple[Dict[str, np.ndarray], np.ndarray, np.ndarray]:
    """Unpack all 76 active Stage-1 tensors + 213 int32 clamps + 2896 int8 shifts from (bed_dic1, bed_dic2)."""
    if len(dic1) != BED_DIC1_SIZE or len(dic2) != BED_DIC2_SIZE:
        raise ValueError(f"Expected bed_dic1={BED_DIC1_SIZE}, bed_dic2={BED_DIC2_SIZE}; got {len(dic1)}, {len(dic2)}")
    full = dic1 + dic2
    tensors: Dict[str, np.ndarray] = {}
    for name, off, stored, active in BED_STAGE1_TENSORS:
        n_elem = int(np.prod(stored))
        raw_arr = np.frombuffer(full, dtype="<i2", count=n_elem, offset=off).reshape(stored).copy()
        slices = tuple(slice(0, a) for a in active)
        tensors[name] = raw_arr[slices].copy()
    clamps = np.frombuffer(full[BED_S1_CLAMPS_OFF:BED_S1_SHIFTS_OFF], dtype="<i4").copy()
    shifts = np.frombuffer(full[BED_S1_SHIFTS_OFF:BED_S2_FULL_OFF], dtype="<i1").copy()
    return tensors, clamps, shifts


def pack_bed_stage1(
    dic1_template: bytes, dic2_template: bytes, tensors: Dict[str, np.ndarray]
) -> Tuple[bytes, bytes]:
    """Repack all 76 Stage-1 tensors into (bed_dic1, bed_dic2) with strict 0-padded alignment.

    Preserves Stage-1 clamps/shifts and Stage-2 bytes untouched.
    """
    if len(dic1_template) != BED_DIC1_SIZE or len(dic2_template) != BED_DIC2_SIZE:
        raise ValueError("Invalid BED template sizes")
    buf = bytearray(dic1_template + dic2_template)
    for name, off, stored, active in BED_STAGE1_TENSORS:
        arr = np.asarray(tensors[name], dtype="<i2")
        if arr.shape != active:
            raise ValueError(f"BED Stage-1 {name}: expected active shape {active}, got {arr.shape}")
        padded = np.zeros(stored, dtype="<i2")
        slices = tuple(slice(0, a) for a in active)
        padded[slices] = arr
        raw_b = padded.tobytes()
        buf[off : off + len(raw_b)] = raw_b
    out1 = bytes(buf[:BED_DIC1_SIZE])
    out2 = bytes(buf[BED_DIC1_SIZE:])
    return out1, out2


# =============================================================================
# Verified 84-tensor Stage-1 layout of SA_AED2_SA07 across full = aed2_dic1 + aed2_dic2
#   full[0x000000..0x076F5E] (487,262 B): dicA (mode=2, 3 SA cores in ALL / 1 core in RELIABLE)
#   full[0x076F5E..0x0EDEBC] (487,262 B): dicB (mode=3, 2 SA cores in ALL / 1 core in RELIABLE)
#   full[0x0EDEBC..0x0FAFC0] ( 53,508 B): Stage-2 OV9 eye refiner = aed2_dic2[0x7D9BC:] + 76 B footer
# Tuple format: (name, byte_offset_within_dic, stored_shape, active_shape)
# =============================================================================
AED2_DIC1_SIZE = 0x70500   # 460,032 B
AED2_DIC2_SIZE = 0x8AAC0   # 568,000 B
AED2_DIC_STRIDE = 0x76F5E  # 487,262 B per Stage-1 dictionary (dicA / dicB)
AED2_TABLES_OFF = 0x75E18  # Start of T2/T3/T4 metadata inside each 487,262 B dictionary
AED2_S2_FULL_OFF = 0x0EDEBC  # == AED2_DIC1_SIZE + 0x7D9BC

AED2_T2_SLICES: Dict[int, Tuple[int, int]] = {
    1: (0x75E18, 0x75E70),
    2: (0x75E70, 0x75EA0),
    3: (0x75EA0, 0x75EC8),
    4: (0x75EC8, 0x75F14),
    5: (0x75F14, 0x75F64),
    6: (0x75F64, 0x76000),
    7: (0x76000, 0x76028),
    8: (0x76028, 0x761C4),
}
AED2_T3_SLICES: Dict[int, Tuple[int, int]] = {
    1: (0x761C4, 0x76200),
    2: (0x76200, 0x76224),
    3: (0x76224, 0x76254),
    4: (0x76254, 0x762E8),
    5: (0x762E8, 0x7634C),
    6: (0x7634C, 0x7650C),
    7: (0x7650C, 0x76554),
    8: (0x76554, 0x7686B),
}
AED2_T4_SLICES: Dict[int, Tuple[int, int]] = {
    1: (0x7686B, 0x768E8),
    2: (0x768E8, 0x76930),
    3: (0x76930, 0x76977),
    4: (0x76977, 0x76A2C),
    5: (0x76A2C, 0x76AF2),
    6: (0x76AF2, 0x76C67),
    7: (0x76C67, 0x76CB4),
    8: (0x76CB4, 0x76F5E),
}

AED2_STAGE1_TENSORS: List[Tuple[str, int, Tuple[int, ...], Tuple[int, ...]]] = [
    # OV1 (64x64 stem)
    ("ov1_l0_b",  0x6C3F0, (8,),             (6,)),
    ("ov1_l0_w",  0x6C400, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov1_l1_b",  0x72F50, (12,),            (12,)),
    ("ov1_l1_w",  0x72F68, (12, 6, 3, 4),    (12, 6, 3, 3)),
    ("ov1_l2_b",  0x6B658, (12,),            (12,)),
    ("ov1_l2_w",  0x6B670, (12, 12, 3, 4),   (12, 12, 3, 3)),
    # OV2 (32x32 stem)
    ("ov2_l0_b",  0x6EC78, (8,),             (6,)),
    ("ov2_l0_w",  0x6EC88, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov2_l1_b",  0x5CE00, (12,),            (12,)),
    ("ov2_l1_w",  0x5CE18, (12, 6, 3, 4),    (12, 6, 3, 3)),
    # OV3 (skip 28->14 branch)
    ("ov3_l0_b",  0x6C6E8, (12,),            (12,)),
    ("ov3_l0_w",  0x6C700, (12, 24),         (12, 24)),
    ("ov3_l1_b",  0x6EB40, (12,),            (12,)),
    ("ov3_l1_w",  0x6EB58, (12, 1, 3, 4),    (12, 1, 3, 3)),
    # OV4 (main 28x28 + SE)
    ("ov4_l0_b",  0x6C490, (12,),            (12,)),
    ("ov4_l0_w",  0x6C4A8, (12, 24),         (12, 24)),
    ("ov4_l1_b",  0x6C940, (32,),            (30,)),
    ("ov4_l1_w",  0x6C980, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov4_se1",   0x450D0, (10, 32),         (10, 30)),
    ("ov4_se2",   0x45350, (30, 12),         (30, 10)),
    ("ov4_l2_b",  0x6ED18, (12,),            (12,)),
    ("ov4_l2_w",  0x6ED30, (12, 32),         (12, 30)),
    # OV5 (28x28 -> 14x14 + SE)
    ("ov5_l0_b",  0x6F030, (32,),            (30,)),
    ("ov5_l0_w",  0x6F070, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov5_se1",   0x45620, (10, 32),         (10, 30)),
    ("ov5_se2",   0x458A0, (30, 12),         (30, 10)),
    # OV6 (Branch A: 2x PW-DW-SE -> max 7x7x42)
    ("ov6_pw1_b", 0x71230, (44,),            (42,)),
    ("ov6_pw1_w", 0x71288, (42, 48),         (42, 42)),
    ("ov6_dw1_b", 0x72930, (44,),            (42,)),
    ("ov6_dw1_w", 0x72988, (42, 1, 3, 4),    (42, 1, 3, 3)),
    ("ov6_se1_1", 0x45B70, (14, 44),         (14, 42)),
    ("ov6_se1_2", 0x46040, (42, 16),         (42, 14)),
    ("ov6_pw2_b", 0x73628, (44,),            (42,)),
    ("ov6_pw2_w", 0x73680, (42, 48),         (42, 42)),
    ("ov6_dw2_b", 0x74640, (44,),            (42,)),
    ("ov6_dw2_w", 0x74698, (42, 1, 3, 4),    (42, 1, 3, 3)),
    ("ov6_se2_1", 0x46580, (14, 44),         (14, 42)),
    ("ov6_se2_2", 0x46A50, (42, 16),         (42, 14)),
    # OV7 (Branch B: avg 14->7 -> 7x7x18)
    ("ov7_bpw_b", 0x72248, (20,),            (18,)),
    ("ov7_bpw_w", 0x72270, (18, 48),         (18, 42)),
    ("ov7_bdw_b", 0x72D78, (20,),            (18,)),
    ("ov7_bdw_w", 0x72DA0, (18, 1, 3, 4),    (18, 1, 3, 3)),
    # OV8 (5 branches 1x1 60->12 + 5x5 12->30)
    ("ov8_b0_1b", 0x74A88, (12,),            (12,)),
    ("ov8_b0_1w", 0x74AA0, (12, 64),         (12, 60)),
    ("ov8_b1_1b", 0x750A0, (12,),            (12,)),
    ("ov8_b1_1w", 0x750B8, (12, 64),         (12, 60)),
    ("ov8_b2_1b", 0x756B8, (12,),            (12,)),
    ("ov8_b2_1w", 0x756D0, (12, 64),         (12, 60)),
    ("ov8_b3_1b", 0x46F90, (12,),            (12,)),
    ("ov8_b3_1w", 0x46FA8, (12, 64),         (12, 60)),
    ("ov8_b4_1b", 0x475A8, (12,),            (12,)),
    ("ov8_b4_1w", 0x475C0, (12, 64),         (12, 60)),
    ("ov8_b0_5b", 0x47BC0, (32,),            (30,)),
    ("ov8_b0_5w", 0x47C00, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov8_b1_5b", 0x4EC80, (32,),            (30,)),
    ("ov8_b1_5w", 0x4ECC0, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov8_b2_5b", 0x55D40, (32,),            (30,)),
    ("ov8_b2_5w", 0x55D80, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov8_b3_5b", 0x5D4D8, (32,),            (30,)),
    ("ov8_b3_5w", 0x5D518, (30, 12, 5, 8),   (30, 12, 5, 5)),
    ("ov8_b4_5b", 0x64598, (32,),            (30,)),
    ("ov8_b4_5w", 0x645D8, (30, 12, 5, 8),   (30, 12, 5, 5)),
    # OV8 SE + FC1 + 9 heads
    ("ov8_se1",   0x00000, (15, 152),        (15, 150)),
    ("ov8_se2",   0x011D0, (150, 16),        (150, 15)),
    ("ov8_fc1_b", 0x02490, (100,),           (100,)),
    ("ov8_fc1_w", 0x02558, (100, 1352),      (100, 1350)),
    ("ov8_h0_b",  0x44598, (4,),             (1,)),
    ("ov8_h0_w",  0x445A0, (1, 100),         (1, 100)),
    ("ov8_h1_b",  0x44668, (4,),             (1,)),
    ("ov8_h1_w",  0x44670, (1, 100),         (1, 100)),
    ("ov8_h2_b",  0x44738, (4,),             (1,)),
    ("ov8_h2_w",  0x44740, (1, 100),         (1, 100)),
    ("ov8_h3_b",  0x44808, (4,),             (4,)),
    ("ov8_h3_w",  0x44810, (4, 100),         (4, 100)),
    ("ov8_h4_b",  0x44B30, (4,),             (2,)),
    ("ov8_h4_w",  0x44B38, (2, 100),         (2, 100)),
    ("ov8_h5_b",  0x44CC8, (4,),             (2,)),
    ("ov8_h5_w",  0x44CD0, (2, 100),         (2, 100)),
    ("ov8_h6_b",  0x44E60, (4,),             (1,)),
    ("ov8_h6_w",  0x44E68, (1, 100),         (1, 100)),
    ("ov8_h7_b",  0x44F30, (4,),             (1,)),
    ("ov8_h7_w",  0x44F38, (1, 100),         (1, 100)),
    ("ov8_h8_b",  0x45000, (4,),             (1,)),
    ("ov8_h8_w",  0x45008, (1, 100),         (1, 100)),
]


def unpack_aed2_stage1(
    dic1: bytes, dic2: bytes, slot: str = "dicA"
) -> Tuple[Dict[str, np.ndarray], Dict[int, np.ndarray], Dict[int, np.ndarray], Dict[int, np.ndarray]]:
    """Unpack all 84 active Stage-1 tensors + T2/T3/T4 tables for `dicA` or `dicB`."""
    if len(dic1) != AED2_DIC1_SIZE or len(dic2) != AED2_DIC2_SIZE:
        raise ValueError(f"Expected aed2_dic1={AED2_DIC1_SIZE}, aed2_dic2={AED2_DIC2_SIZE}; got {len(dic1)}, {len(dic2)}")
    if slot not in ("dicA", "dicB"):
        raise ValueError(f"Unknown AED2 slot: {slot}")
    base = 0 if slot == "dicA" else AED2_DIC_STRIDE
    full = dic1 + dic2
    sub = full[base : base + AED2_DIC_STRIDE]
    tensors: Dict[str, np.ndarray] = {}
    for name, off, stored, active in AED2_STAGE1_TENSORS:
        n_elem = int(np.prod(stored))
        raw_arr = np.frombuffer(sub, dtype="<i2", count=n_elem, offset=off).reshape(stored).copy()
        slices = tuple(slice(0, a) for a in active)
        tensors[name] = raw_arr[slices].copy()
    t2 = {k: np.frombuffer(sub[s:e], dtype="<i4").copy() for k, (s, e) in AED2_T2_SLICES.items()}
    t3 = {k: np.frombuffer(sub[s:e], dtype="<i1").copy() for k, (s, e) in AED2_T3_SLICES.items()}
    t4 = {k: np.frombuffer(sub[s:e], dtype="<i1").copy() for k, (s, e) in AED2_T4_SLICES.items()}
    return tensors, t2, t3, t4


def pack_aed2_stage1(
    dic1_template: bytes,
    dic2_template: bytes,
    tensors: Dict[str, np.ndarray],
    slot: str = "dicA",
    copy_tables_from_dica: bool = False,
) -> Tuple[bytes, bytes]:
    """Repack all 84 Stage-1 tensors into `dicA` or `dicB` slot of `(aed2_dic1, aed2_dic2)`.

    When `copy_tables_from_dica=True` and `slot == 'dicB'`, copies `dicA`'s clean Q12 T2/T3/T4
    tables (`0x75E18..0x76F5E`) into `dicB` so `OV8 FC1` has full `[-2, +2]`->`[-8, +8]` headroom.
    Preserves the opposite slot and Stage-2 OV9 bytes untouched.
    """
    if len(dic1_template) != AED2_DIC1_SIZE or len(dic2_template) != AED2_DIC2_SIZE:
        raise ValueError("Invalid AED2 template sizes")
    if slot not in ("dicA", "dicB"):
        raise ValueError(f"Unknown AED2 slot: {slot}")
    base = 0 if slot == "dicA" else AED2_DIC_STRIDE
    buf = bytearray(dic1_template + dic2_template)
    for name, off, stored, active in AED2_STAGE1_TENSORS:
        arr = np.asarray(tensors[name], dtype="<i2")
        if arr.shape != active:
            raise ValueError(f"AED2 Stage-1 {slot} {name}: expected active shape {active}, got {arr.shape}")
        padded = np.zeros(stored, dtype="<i2")
        slices = tuple(slice(0, a) for a in active)
        padded[slices] = arr
        raw_b = padded.tobytes()
        buf[base + off : base + off + len(raw_b)] = raw_b
    if copy_tables_from_dica and slot == "dicB":
        buf[AED2_DIC_STRIDE + AED2_TABLES_OFF : AED2_DIC_STRIDE + AED2_DIC_STRIDE] = (
            buf[AED2_TABLES_OFF : AED2_DIC_STRIDE]
        )
    out1 = bytes(buf[:AED2_DIC1_SIZE])
    out2 = bytes(buf[AED2_DIC1_SIZE:])
    return out1, out2


def verify_all(sabin_dir: Path = OFFICIAL_SABIN) -> None:
    print(f"Checking official SA07 dictionaries in: {sabin_dir}")
    for fname, exp_size in TARGET_SPECS.items():
        fpath = sabin_dir / fname
        if not fpath.exists():
            print(f"  [MISSING] {fname}")
            continue
        raw = fpath.read_bytes()
        h = hashlib.sha256(raw).hexdigest()[:12]
        ok = len(raw) == exp_size
        print(f"  [{'OK' if ok else 'SIZE_ERR'}] {fname:20s} {len(raw):7d} B  sha256={h}")

    pdn_raw = (sabin_dir / "pdn_dic.bin").read_bytes()
    t = unpack_pdn(pdn_raw)
    pdn_re = pack_pdn(t)
    pdn_diff = sum(a != b for a, b in zip(pdn_raw, pdn_re))
    assert pdn_diff == 0, f"pdn_dic.bin roundtrip diff={pdn_diff}"
    q_rows = t["Q_shifts"].reshape(13, 4)
    q_bits = [int(round(np.log2(abs(int(r[0]))))) for r in q_rows]
    assert q_bits == PDN_Q_SHIFTS, f"Q-shift mismatch: {q_bits}"
    print(f"  [ROUNDTRIP] pdn_dic.bin 28-tensor byte_diff={pdn_diff} (EXACT 100%)")
    print(f"  [Q-SHIFTS]  13 layers verified: {q_bits}")

    for s2f_name in ("aed2_dica_s2f.bin", "aed2_dicb_s2f.bin"):
        s2f_raw = (sabin_dir / s2f_name).read_bytes()
        s2f_re = pack_s2f(unpack_s2f(s2f_raw))
        assert s2f_raw == s2f_re, f"{s2f_name} roundtrip mismatch!"
        print(f"  [ROUNDTRIP] {s2f_name} exact=True")

    for fdn_name in ("fdn_front_dict.bin", "fdn_side_dict.bin"):
        fdn_raw = (sabin_dir / fdn_name).read_bytes()
        fdn_blks = unpack_fdn(fdn_raw)
        fdn_re = pack_fdn(fdn_blks)
        assert fdn_raw == fdn_re, f"{fdn_name} roundtrip mismatch!"
        print(f"  [ROUNDTRIP] {fdn_name} {len(fdn_blks)}-block byte_diff=0 (EXACT 100%)")

    for s2_name, base_off in STAGE2_BASE_OFFSETS.items():
        s2_raw = (sabin_dir / s2_name).read_bytes()
        s2_t, _, _ = unpack_stage2(s2_raw, base_off)
        s2_re = pack_stage2(s2_raw, base_off, s2_t)
        assert s2_raw == s2_re, f"{s2_name} Stage-2 roundtrip mismatch!"
        print(f"  [ROUNDTRIP] {s2_name} Stage-2@0x{base_off:05x} 15-tensor byte_diff=0 (EXACT 100%)")

    bed1_raw = (sabin_dir / "bed_dic1.bin").read_bytes()
    bed2_raw = (sabin_dir / "bed_dic2.bin").read_bytes()
    b1_t, _, _ = unpack_bed_stage1(bed1_raw, bed2_raw)
    b1_re, b2_re = pack_bed_stage1(bed1_raw, bed2_raw, b1_t)
    assert bed1_raw == b1_re and bed2_raw == b2_re, "bed Stage-1 roundtrip mismatch!"
    print(f"  [ROUNDTRIP] bed_dic1+bed_dic2 Stage-1 76-tensor byte_diff=0 (EXACT 100%)")

    aed1_raw = (sabin_dir / "aed2_dic1.bin").read_bytes()
    aed2_raw = (sabin_dir / "aed2_dic2.bin").read_bytes()
    a1_t, _, _, _ = unpack_aed2_stage1(aed1_raw, aed2_raw, "dicA")
    a2_t, _, _, _ = unpack_aed2_stage1(aed1_raw, aed2_raw, "dicB")
    ae1_re, ae2_re = pack_aed2_stage1(aed1_raw, aed2_raw, a1_t, "dicA")
    ae1_re, ae2_re = pack_aed2_stage1(ae1_re, ae2_re, a2_t, "dicB")
    assert aed1_raw == ae1_re and aed2_raw == ae2_re, "aed2 Stage-1 roundtrip mismatch!"
    print(f"  [ROUNDTRIP] aed2_dic1+aed2_dic2 Stage-1 dicA+dicB 2x84-tensor byte_diff=0 (EXACT 100%)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="SA07 AF dictionary codec & verifier")
    parser.add_argument("--verify-all", action="store_true", help="Verify all official dictionaries")
    parser.add_argument("--sabin-dir", type=Path, default=OFFICIAL_SABIN)
    args = parser.parse_args()
    if args.verify_all:
        verify_all(args.sabin_dir)
    else:
        parser.print_help()
