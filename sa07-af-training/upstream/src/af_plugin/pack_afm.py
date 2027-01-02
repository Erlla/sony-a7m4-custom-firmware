#!/usr/bin/env python3
"""Custom AF Subject Model (.afm v1) binary container packer, verifier, and SA07 invariant gate.

Single source of truth for the binary layout: tools/firmware/abi/af_abi.h

File layout (little-endian, packed):
  [0x0000 .. 0x0100)  256 B    a7iv_afm_header_v1_t ("AFM1", version=1)
  [0x0100 .. payload) N B      Contiguous dictionary sections[0..section_count-1]
  [optional chunk 1]  2,192 B  AFMI: 70x60 4-bit dual-palette RGBA4444 icon
  [optional chunk 2]  16+96*K  AFML: multi-language table (aligned to 34 A7 IV languages)
  [optional chunk 3]  16+M B   AFMX: 4B-aligned TLV extension metadata
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import sys
import time
from typing import Dict, List, Mapping, Optional, Sequence, Tuple
import zlib

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

try:
    from tools.common.paths import OFFICIAL_EXTRACTED_DIR  # noqa: E402

    DEFAULT_OFFICIAL_SABIN_DIR = OFFICIAL_EXTRACTED_DIR / "nflasha15/sabin"
except ImportError:
    _PROJECT_ROOT = Path(__file__).resolve().parents[3]
    if str(_PROJECT_ROOT) not in sys.path:
        sys.path.insert(0, str(_PROJECT_ROOT))
    from paths import OFFICIAL_SABIN_DIR as DEFAULT_OFFICIAL_SABIN_DIR  # noqa: E402

# ---------- Binary Container Constants (MUST mirror tools/firmware/abi/af_abi.h) ----------
AFM_MAGIC = b"AFM1"
AFM_MAGIC_U32 = 0x314D4641
AFM_VERSION = 1
AFM_HW_PROFILE_A7IV = 0x0704
AFM_HEADER_SIZE = 256
AFM_BADGE_BYTES = 4
AFM_NAME_BYTES = 32
AFM_DESC_BYTES = 64
AFM_AUTHOR_BYTES = 16
AFM_I18N_NAME_BYTES = 28
AFM_I18N_DESC_BYTES = 64
AFM_MAX_SECTIONS = 4
AFM_MAX_FILE_SIZE = 1572864  # 1.5 MiB

AFM_FLAG_NONE = 0
AFM_FLAG_HAS_ICON = 1 << 0
AFM_FLAG_HAS_I18N = 1 << 1
AFM_FLAG_HAS_EXT = 1 << 2
AFM_FLAG_PREFER_STOCK_ICON = 1 << 3
AFM_FLAG_VALID_MASK = 0x000F

SLOT_BED = 1
SLOT_HUMAN_PDN = 2
SLOT_HUMAN_TRIO = 3
SLOT_AED2 = 4

CLASS_NAME_TO_ID: Dict[str, int] = {
    "custom": 0,
    "car_train": 1,
    "car": 1,
    "train": 1,
    "airplane": 2,
    "plane": 2,
    "insect": 3,
    "animal": 4,
    "bird": 5,
    "human": 6,
    "vehicle": 7,
    "motorsport": 8,
    "other": 9,
}
CLASS_ID_TO_NAME: Dict[int, str] = {
    0: "custom",
    1: "car_train",
    2: "airplane",
    3: "insect",
    4: "animal",
    5: "bird",
    6: "human",
    7: "vehicle",
    8: "motorsport",
    9: "other",
}

TARGET_BED_DIC1 = 0
TARGET_BED_DIC2 = 1
TARGET_PDN_DIC = 2
TARGET_FDN_FRONT = 3
TARGET_FDN_SIDE = 4
TARGET_AED2_DIC1 = 5
TARGET_AED2_DIC2 = 6
TARGET_AED2_DICA_S2F = 7
TARGET_AED2_DICB_S2F = 8
TARGET_COUNT = 9

SLOT_NAME_TO_ID: Dict[str, int] = {
    "bed": SLOT_BED,
    "human_pdn": SLOT_HUMAN_PDN,
    "human_trio": SLOT_HUMAN_TRIO,
    "aed2": SLOT_AED2,
}
SLOT_ID_TO_NAME: Dict[int, str] = {v: k for k, v in SLOT_NAME_TO_ID.items()}

TARGET_INFO: Dict[int, Tuple[str, int]] = {
    TARGET_BED_DIC1: ("bed_dic1.bin", 460032),
    TARGET_BED_DIC2: ("bed_dic2.bin", 78828),
    TARGET_PDN_DIC: ("pdn_dic.bin", 72988),
    TARGET_FDN_FRONT: ("fdn_front_dict.bin", 103316),
    TARGET_FDN_SIDE: ("fdn_side_dict.bin", 103316),
    TARGET_AED2_DIC1: ("aed2_dic1.bin", 460032),
    TARGET_AED2_DIC2: ("aed2_dic2.bin", 568000),
    TARGET_AED2_DICA_S2F: ("aed2_dica_s2f.bin", 580),
    TARGET_AED2_DICB_S2F: ("aed2_dicb_s2f.bin", 580),
}

SLOT_EXPECTED_TARGETS: Dict[int, Tuple[int, ...]] = {
    SLOT_BED: (TARGET_BED_DIC1, TARGET_BED_DIC2),
    SLOT_HUMAN_PDN: (TARGET_PDN_DIC,),
    SLOT_HUMAN_TRIO: (TARGET_FDN_FRONT, TARGET_FDN_SIDE, TARGET_PDN_DIC),
    SLOT_AED2: (
        TARGET_AED2_DIC1,
        TARGET_AED2_DIC2,
        TARGET_AED2_DICA_S2F,
        TARGET_AED2_DICB_S2F,
    ),
}

# AFMI 70x60 icon chunk constants (mirrors af_abi.h)
AF_ICON_MAGIC = b"AFMI"
AF_ICON_MAGIC_U32 = 0x494D4641
AF_ICON_VERSION = 1
AF_ICON_FMT_IDX4_DUAL = 0
AF_ICON_W = 70
AF_ICON_H = 60
AF_ICON_PIXEL_BYTES = (AF_ICON_W * AF_ICON_H) // 2  # 2,100 B
AF_ICON_PAYLOAD_BYTES = 2176  # 32 + 32 + 2100 + 12
AF_ICON_CHUNK_SIZE = 2192  # 0x890

# Sony 16-color dual RGBA4444 palettes (normal white / selected Sony orange)
SONY_PAL_NORM: Tuple[int, ...] = (
    0x0000, 0x0004, 0x0009, 0x000D, 0x000F, 0x222F, 0x333F, 0x444F,
    0x555F, 0x666F, 0x777F, 0x888F, 0x999F, 0xAAAF, 0xCCCF, 0xDDDF,
)
SONY_PAL_SEL: Tuple[int, ...] = (
    0x0000, 0x0004, 0x0009, 0x000D, 0x000F, 0x210F, 0x311F, 0x421F,
    0x521F, 0x631F, 0x731F, 0x842F, 0x942F, 0xA52F, 0xC53F, 0xD63F,
)

# AFML multi-language chunk constants (aligned 1:1 with A7 IV PRMID 1883 / g_lang 0x07FF05A0)
AF_LANG_COUNT = 34
AF_I18N_MAGIC = b"AFML"
AF_I18N_MAGIC_U32 = 0x4C4D4641
AF_I18N_VERSION = 1
AF_I18N_HDR_SIZE = 16
AF_I18N_ENTRY_SIZE = 96

OFFICIAL_LANGUAGES: Tuple[Tuple[int, str, str], ...] = (
    (0, "en", "English"),
    (1, "ja", "日本語"),
    (2, "fr", "Français"),
    (3, "de", "Deutsch"),
    (4, "it", "Italiano"),
    (5, "es", "Español"),
    (6, "pt", "Português"),
    (7, "nl", "Nederlands"),
    (8, "sv", "Svenska"),
    (9, "da", "Dansk"),
    (10, "no", "Norsk"),
    (11, "fi", "Suomi"),
    (12, "ru", "Русский"),
    (13, "uk", "Українська"),
    (14, "pl", "Polski"),
    (15, "cs", "Česky"),
    (16, "hu", "Magyar"),
    (17, "ro", "Română"),
    (18, "bg", "Български"),
    (19, "hr", "hrvatski"),
    (20, "el", "Ελληνικά"),
    (21, "tr", "Türkçe"),
    (22, "fa", "فارسی"),
    (23, "ar", "العربية"),
    (24, "zh-TW", "繁體中文"),
    (25, "zh-CN", "简体中文"),
    (26, "id", "Indonesia"),
    (27, "vi", "Tiếng Việt"),
    (28, "ko", "한국어"),
    (29, "th", "ภาษาไทย"),
    (30, "ms", "Bahasa Melayu"),
    (31, "hi", "हिंदी"),
    (32, "pt-BR", "Portug. (Brasil)"),
    (33, "fr-CA", "Français (Canada)"),
)

LANG_CODE_TO_ID: Dict[str, int] = {}
LANG_ID_TO_CODE: Dict[int, str] = {}
for _lid, _code, _native in OFFICIAL_LANGUAGES:
    LANG_ID_TO_CODE[_lid] = _code
    LANG_CODE_TO_ID[_code.lower()] = _lid
    LANG_CODE_TO_ID[_code.lower().replace("-", "_")] = _lid
LANG_CODE_TO_ID.update({
    "sc": 25,
    "chs": 25,
    "zh": 25,
    "simplifiedchinese": 25,
    "tc": 24,
    "cht": 24,
    "traditionalchinese": 24,
    "jp": 1,
    "kr": 28,
})

# AFMX TLV extension chunk constants
AF_EXT_MAGIC = b"AFMX"
AF_EXT_MAGIC_U32 = 0x584D4641
AF_EXT_VERSION = 1
AF_EXT_HDR_SIZE = 16
AF_EXT_MAX_PAYLOAD = 8192

AF_TLV_NOTE = 0x0001
AF_TLV_METRICS = 0x0002
AF_TLV_CAMERA_HINT = 0x0003
AF_TLV_MODEL_GUID = 0x0004

# Struct layouts (exact byte match to tools/firmware/abi/af_abi.h)
HEADER_PREFIX_STRUCT = struct.Struct("<4sHHBBHIIHBBI4s32s64s")  # 128 B (0x00..0x7F)
SECTION_STRUCT = struct.Struct("<IIII")                          # 16 B  (0x80..0xBF)
HEADER_TAIL_STRUCT = struct.Struct("<IIIIII16sIII12s")           # 64 B  (0xC0..0xFF)
assert HEADER_PREFIX_STRUCT.size == 128
assert HEADER_TAIL_STRUCT.size == 64
assert HEADER_PREFIX_STRUCT.size + AFM_MAX_SECTIONS * SECTION_STRUCT.size + HEADER_TAIL_STRUCT.size == AFM_HEADER_SIZE

ICON_HDR_STRUCT = struct.Struct("<4sBBBBII")     # 16 B
ICON_PAL_STRUCT = struct.Struct("<16H")           # 32 B
I18N_HDR_STRUCT = struct.Struct("<4sHHII")        # 16 B
I18N_ENTRY_STRUCT = struct.Struct("<BBH28s64s")   # 96 B
EXT_HDR_STRUCT = struct.Struct("<4sHHII")         # 16 B
TLV_HDR_STRUCT = struct.Struct("<HH")             # 4 B

ASCII_FILENAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,58}\.afm$", re.IGNORECASE)
BADGE_RE = re.compile(r"^[A-Za-z0-9+-]{1,3}$")

# ---------- Verified SA07 Hardware Layout Tables for 0-Byte Invariant Checking ----------
BED_DIC1_SIZE = 460032   # 0x70500
BED_DIC2_SIZE = 78828    # 0x133EC
BED_S1_CLAMPS_OFF = 0x75990
BED_S1_SHIFTS_OFF = 0x75CE4
BED_S2_FULL_OFF = 0x76834  # BED_DIC1_SIZE + 0x06334
BED_S2_DIC2_OFF = 0x06334

AED2_DIC1_SIZE = 460032   # 0x70500
AED2_DIC2_SIZE = 568000   # 0x8AAC0
AED2_DIC_STRIDE = 0x76F5E
AED2_TABLES_OFF = 0x75E18
AED2_S2_DIC2_OFF = 0x7D9BC

# (name, byte_offset_in_full, stored_shape, active_shape) for BED Stage-1 (76 tensors)
BED_STAGE1_TENSORS: Tuple[Tuple[str, int, Tuple[int, ...], Tuple[int, ...]], ...] = (
    ("ov1_l0_b",  0x49438, (8,),             (6,)),
    ("ov1_l0_w",  0x49448, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov1_l1_b",  0x4D7B0, (12,),            (12,)),
    ("ov1_l1_w",  0x4D7C8, (12, 6, 3, 4),    (12, 6, 3, 3)),
    ("ov1_l2_b",  0x74BF8, (12,),            (12,)),
    ("ov1_l2_w",  0x74C10, (12, 12, 3, 4),   (12, 12, 3, 3)),
    ("ov2_l0_b",  0x4B9F0, (8,),             (6,)),
    ("ov2_l0_w",  0x4BA00, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov2_l1_b",  0x51160, (12,),            (12,)),
    ("ov2_l1_w",  0x51178, (12, 6, 3, 4),    (12, 6, 3, 3)),
    ("ov3_l0_b",  0x46EA8, (12,),            (12,)),
    ("ov3_l0_w",  0x46EC0, (12, 24),         (12, 24)),
    ("ov3_l1_b",  0x49300, (12,),            (12,)),
    ("ov3_l1_w",  0x49318, (12, 1, 3, 4),    (12, 1, 3, 3)),
    ("ov4_l0_b",  0x46C50, (12,),            (12,)),
    ("ov4_l0_w",  0x46C68, (12, 24),         (12, 24)),
    ("ov4_l1_b",  0x47100, (32,),            (30,)),
    ("ov4_l1_w",  0x47140, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov4_se1",   0x43BC0, (10, 32),         (10, 30)),
    ("ov4_se2",   0x43E40, (30, 12),         (30, 10)),
    ("ov4_l2_b",  0x494D8, (12,),            (12,)),
    ("ov4_l2_w",  0x494F0, (12, 32),         (12, 30)),
    ("ov5_l0_b",  0x497F0, (32,),            (30,)),
    ("ov5_l0_w",  0x49830, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov5_se1",   0x44110, (10, 32),         (10, 30)),
    ("ov5_se2",   0x44390, (30, 12),         (30, 10)),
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
    ("ov6_bpw_b", 0x4CAA8, (20,),            (18,)),
    ("ov6_bpw_w", 0x4CAD0, (18, 48),         (18, 42)),
    ("ov6_bdw_b", 0x4D5D8, (20,),            (18,)),
    ("ov6_bdw_w", 0x4D600, (18, 1, 3, 4),    (18, 1, 3, 3)),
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
)

# (name, byte_offset_in_dic_slot, stored_shape, active_shape) for AED2 Stage-1 (84 tensors per dicA/dicB)
AED2_STAGE1_TENSORS: Tuple[Tuple[str, int, Tuple[int, ...], Tuple[int, ...]], ...] = (
    ("ov1_l0_b",  0x6C3F0, (8,),             (6,)),
    ("ov1_l0_w",  0x6C400, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov1_l1_b",  0x72F50, (12,),            (12,)),
    ("ov1_l1_w",  0x72F68, (12, 6, 3, 4),    (12, 6, 3, 3)),
    ("ov1_l2_b",  0x6B658, (12,),            (12,)),
    ("ov1_l2_w",  0x6B670, (12, 12, 3, 4),   (12, 12, 3, 3)),
    ("ov2_l0_b",  0x6EC78, (8,),             (6,)),
    ("ov2_l0_w",  0x6EC88, (6, 1, 3, 4),     (6, 1, 3, 3)),
    ("ov2_l1_b",  0x5CE00, (12,),            (12,)),
    ("ov2_l1_w",  0x5CE18, (12, 6, 3, 4),    (12, 6, 3, 3)),
    ("ov3_l0_b",  0x6C6E8, (12,),            (12,)),
    ("ov3_l0_w",  0x6C700, (12, 24),         (12, 24)),
    ("ov3_l1_b",  0x6EB40, (12,),            (12,)),
    ("ov3_l1_w",  0x6EB58, (12, 1, 3, 4),    (12, 1, 3, 3)),
    ("ov4_l0_b",  0x6C490, (12,),            (12,)),
    ("ov4_l0_w",  0x6C4A8, (12, 24),         (12, 24)),
    ("ov4_l1_b",  0x6C940, (32,),            (30,)),
    ("ov4_l1_w",  0x6C980, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov4_se1",   0x450D0, (10, 32),         (10, 30)),
    ("ov4_se2",   0x45350, (30, 12),         (30, 10)),
    ("ov4_l2_b",  0x6ED18, (12,),            (12,)),
    ("ov4_l2_w",  0x6ED30, (12, 32),         (12, 30)),
    ("ov5_l0_b",  0x6F030, (32,),            (30,)),
    ("ov5_l0_w",  0x6F070, (30, 12, 3, 4),   (30, 12, 3, 3)),
    ("ov5_se1",   0x45620, (10, 32),         (10, 30)),
    ("ov5_se2",   0x458A0, (30, 12),         (30, 10)),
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
    ("ov7_bpw_b", 0x72248, (20,),            (18,)),
    ("ov7_bpw_w", 0x72270, (18, 48),         (18, 42)),
    ("ov7_bdw_b", 0x72D78, (20,),            (18,)),
    ("ov7_bdw_w", 0x72DA0, (18, 1, 3, 4),    (18, 1, 3, 3)),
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
)

# Shared Stage-2 OV8/OV9 layout (identical relative offsets in bed_dic2 +0x06334 & aed2_dic2 +0x7D9BC)
BED_STAGE2_PAD4_RANGES: Tuple[Tuple[str, int, int], ...] = (
    ("L3_w", 0x00F58, 0x01618),
    ("L4_w", 0x016A8, 0x0BF68),
    ("L0_w", 0x0BFC8, 0x0C058),
    ("L1_w", 0x0C070, 0x0C730),
    ("L2_w", 0x0C740, 0x0CE00),
)
BED_STAGE2_BIAS_PAD_RANGES: Tuple[Tuple[str, int, int, int, int], ...] = (
    ("FA_b", 0x00000, 0x00008, 4, 1),
    ("FB_b", 0x00518, 0x00520, 4, 2),
    ("L0_b", 0x0BFB8, 0x0BFC8, 8, 6),
    ("L2_b", 0x0C730, 0x0C740, 8, 6),
)
BED_STAGE2_IDK_START = BED_S2_DIC2_OFF + 0x0BF68
BED_STAGE2_IDK_END = BED_S2_DIC2_OFF + 0x0BFB8
BED_STAGE2_TAIL_START = BED_S2_DIC2_OFF + 0x0CE00

PDN_PAD4_RANGES: Tuple[Tuple[str, int, int], ...] = (
    ("L0_w", 0x00000, 0x00090),
    ("L1_w", 0x000A0, 0x00400),
    ("L2_w", 0x00410, 0x00AD0),
    ("L3_w", 0x00AE8, 0x00F68),
    ("L5_w", 0x011F0, 0x01670),
    ("L7_w", 0x018F8, 0x01D78),
)
PDN_PAD8_RANGES: Tuple[Tuple[str, int, int], ...] = (
    ("L9_w", 0x02708, 0x11708),
)
PDN_BIAS_PAD_RANGES: Tuple[Tuple[str, int, int, int, int], ...] = (
    ("L0_b",  0x00090, 0x000A0, 8, 6),
    ("L1_b",  0x00400, 0x00410, 8, 6),
    ("L10_b", 0x11888, 0x11890, 4, 1),
    ("L11_b", 0x11950, 0x11958, 4, 1),
    ("L12_b", 0x11A18, 0x11A20, 4, 1),
)
PDN_META_START = 0x11A20


class AfmError(ValueError):
    """Raised when an .afm container or SA07 dictionary fails strict validation."""


@dataclass(frozen=True)
class AfmSection:
    target_id: int
    offset: int
    size: int
    crc32: int
    payload: bytes

    @property
    def filename(self) -> str:
        return TARGET_INFO[self.target_id][0]

    @property
    def sha256(self) -> str:
        return hashlib.sha256(self.payload).hexdigest()


@dataclass(frozen=True)
class AfmI18nEntry:
    lang_id: int
    name: str
    desc: str

    @property
    def lang_code(self) -> str:
        return LANG_ID_TO_CODE.get(self.lang_id, f"lang_{self.lang_id}")


@dataclass(frozen=True)
class AfmTlv:
    tlv_type: int
    value: bytes


@dataclass(frozen=True)
class AfmPackage:
    version: int
    hw_profile: int
    host_slot: int
    flags: int
    model_ver: int
    subject_class: int
    build_time: int
    badge: str
    default_name: str
    default_desc: str
    author: str
    total_size: int
    header_crc32: int
    sections: Tuple[AfmSection, ...]
    icon_chunk: Optional[bytes]
    i18n_entries: Tuple[AfmI18nEntry, ...]
    ext_tlvs: Tuple[AfmTlv, ...]
    raw_bytes: bytes

    @property
    def display_name(self) -> str:
        return self.default_name

    @property
    def slot_name(self) -> str:
        return SLOT_ID_TO_NAME[self.host_slot]

    @property
    def sha256(self) -> str:
        return hashlib.sha256(self.raw_bytes).hexdigest()

    def to_manifest_dict(self) -> Dict[str, object]:
        return {
            "schema": 2,
            "format": "AFM1",
            "version": self.version,
            "hw_profile": f"0x{self.hw_profile:04X}",
            "host_slot": self.slot_name,
            "host_slot_id": self.host_slot,
            "flags": self.flags,
            "model_ver": f"{(self.model_ver >> 8) & 0xFF}.{self.model_ver & 0xFF}",
            "subject_class": CLASS_ID_TO_NAME.get(self.subject_class, str(self.subject_class)),
            "build_time": self.build_time,
            "badge": self.badge,
            "default_name": self.default_name,
            "default_desc": self.default_desc,
            "author": self.author,
            "total_size": self.total_size,
            "header_crc32": f"0x{self.header_crc32:08X}",
            "sha256": self.sha256,
            "has_icon": self.icon_chunk is not None,
            "i18n": [
                {"lang_id": e.lang_id, "lang": e.lang_code, "name": e.name, "desc": e.desc}
                for e in self.i18n_entries
            ],
            "ext_tlvs": [
                {"type": f"0x{t.tlv_type:04X}", "len": len(t.value)}
                for t in self.ext_tlvs
            ],
            "sections": [
                {
                    "target_id": s.target_id,
                    "filename": s.filename,
                    "offset": s.offset,
                    "size": s.size,
                    "crc32": f"0x{s.crc32:08X}",
                    "sha256": s.sha256,
                }
                for s in self.sections
            ],
        }


def crc32_ieee(data: bytes | memoryview) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def compute_header_crc32(header_256: bytes | memoryview) -> int:
    if len(header_256) != AFM_HEADER_SIZE:
        raise AfmError(f"Header must be {AFM_HEADER_SIZE} B, got {len(header_256)}")
    crc = zlib.crc32(header_256[0x00:0x10])
    crc = zlib.crc32(header_256[0x14:AFM_HEADER_SIZE], crc)
    return crc & 0xFFFFFFFF


def encode_utf8_field(text: str, field_bytes: int, label: str, *, allow_empty: bool = False) -> bytes:
    cleaned = text.strip()
    if not cleaned:
        if allow_empty:
            return b"\x00" * field_bytes
        raise AfmError(f"{label} must not be empty")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in cleaned):
        raise AfmError(f"{label} must not contain control characters")
    raw = cleaned.encode("utf-8")
    max_len = field_bytes - 1
    if len(raw) > max_len:
        end = max_len
        while end > 0 and (raw[end] & 0xC0) == 0x80:
            end -= 1
        raw = raw[:end]
        if not raw and not allow_empty:
            raise AfmError(f"{label} truncated to empty string")
    return raw.ljust(field_bytes, b"\x00")


def decode_utf8_field(raw: bytes, field_bytes: int, label: str, *, allow_empty: bool = False) -> str:
    if len(raw) != field_bytes:
        raise AfmError(f"{label} must be {field_bytes} B")
    nul = raw.find(b"\x00")
    if nul < 0 or (nul == 0 and not allow_empty):
        raise AfmError(f"{label} must be {'NUL-terminated' if allow_empty else 'non-empty and NUL-terminated'}")
    if any(b != 0 for b in raw[nul:]):
        raise AfmError(f"{label} trailing bytes after NUL must be zero-padded")
    try:
        text = raw[:nul].decode("utf-8")
    except UnicodeDecodeError as exc:
        raise AfmError(f"{label} is not valid UTF-8: {exc}") from exc
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in text):
        raise AfmError(f"{label} contains control characters")
    return text


def encode_badge(badge: str) -> bytes:
    b = badge.strip().upper()
    if not b:
        return b"\x00" * AFM_BADGE_BYTES
    if not BADGE_RE.match(b):
        raise AfmError(f"badge {badge!r} must be 1..3 ASCII chars [A-Z0-9+-]")
    return b.encode("ascii").ljust(AFM_BADGE_BYTES, b"\x00")


def decode_badge(raw_4: bytes) -> str:
    text = decode_utf8_field(raw_4, AFM_BADGE_BYTES, "badge", allow_empty=True)
    if text and not BADGE_RE.match(text):
        raise AfmError(f"Invalid badge characters: {text!r}")
    return text


def parse_model_ver(ver_str: str) -> int:
    s = ver_str.strip().lstrip("vV")
    if "." in s:
        parts = s.split(".", 1)
        maj, minor = int(parts[0]), int(parts[1])
        if not (0 <= maj <= 255 and 0 <= minor <= 255):
            raise AfmError(f"model_ver out of range: {ver_str!r}")
        return (maj << 8) | minor
    v = int(s, 0)
    if not (0 <= v <= 0xFFFF):
        raise AfmError(f"model_ver out of range: {ver_str!r}")
    return v


def parse_lang_id(key: str | int) -> int:
    if isinstance(key, int):
        if 0 <= key < AF_LANG_COUNT:
            return key
        raise AfmError(f"lang_id out of range 0..33: {key}")
    s = str(key).strip()
    if s.isdigit():
        lid = int(s)
        if 0 <= lid < AF_LANG_COUNT:
            return lid
        raise AfmError(f"lang_id out of range 0..33: {lid}")
    low = s.lower()
    if low in LANG_CODE_TO_ID:
        return LANG_CODE_TO_ID[low]
    raise AfmError(f"Unknown A7 IV language code: {key!r}")


def validate_sd_filename(path: Path) -> None:
    name = path.name
    if ".." in name or not ASCII_FILENAME_RE.match(name):
        raise AfmError(
            f"Output filename {name!r} violates SD card ASCII rule "
            "(allowed: ^[A-Za-z0-9][A-Za-z0-9._-]{0,58}\\.afm$ case-insensitive, no '..')"
        )


# ---------- Optional Chunk Encoders / Decoders: AFMI (70x60), AFML (34 langs), AFMX (TLV) ----------
def encode_afmi_chunk(
    pixels_4bit: bytes,
    pal_norm: Sequence[int] = SONY_PAL_NORM,
    pal_sel: Sequence[int] = SONY_PAL_SEL,
) -> bytes:
    if len(pixels_4bit) != AF_ICON_PIXEL_BYTES:
        raise AfmError(f"AFMI pixels must be {AF_ICON_PIXEL_BYTES} B, got {len(pixels_4bit)}")
    if len(pal_norm) != 16 or len(pal_sel) != 16:
        raise AfmError("AFMI palettes must each have 16 RGBA4444 entries")
    body = ICON_PAL_STRUCT.pack(*pal_norm) + ICON_PAL_STRUCT.pack(*pal_sel) + pixels_4bit + (b"\x00" * 12)
    assert len(body) == AF_ICON_PAYLOAD_BYTES
    hdr_no_crc = ICON_HDR_STRUCT.pack(
        AF_ICON_MAGIC, AF_ICON_VERSION, AF_ICON_FMT_IDX4_DUAL, AF_ICON_W, AF_ICON_H, AF_ICON_PAYLOAD_BYTES, 0
    )
    crc = zlib.crc32(body, zlib.crc32(hdr_no_crc[:12])) & 0xFFFFFFFF
    hdr = ICON_HDR_STRUCT.pack(
        AF_ICON_MAGIC, AF_ICON_VERSION, AF_ICON_FMT_IDX4_DUAL, AF_ICON_W, AF_ICON_H, AF_ICON_PAYLOAD_BYTES, crc
    )
    chunk = hdr + body
    assert len(chunk) == AF_ICON_CHUNK_SIZE
    return chunk


def build_afmi_from_png(png_path: Path) -> bytes:
    """Convert any transparent/grayscale PNG icon into a 70x60 dual-palette AFMI v1 chunk."""
    try:
        from PIL import Image
    except ImportError as exc:
        raise AfmError(f"Pillow is required for --icon PNG conversion: {exc}") from exc

    im = Image.open(png_path).convert("RGBA")
    # Proportionally fit inside 64x54 centered on 70x60 canvas (leaves 3px margin for crisp outline)
    max_w, max_h = 64, 54
    scale = min(max_w / max(1, im.width), max_h / max(1, im.height))
    nw = max(1, int(round(im.width * scale)))
    nh = max(1, int(round(im.height * scale)))
    resized = im.resize((nw, nh), Image.Resampling.LANCZOS)
    canvas = Image.new("RGBA", (AF_ICON_W, AF_ICON_H), (0, 0, 0, 0))
    canvas.paste(resized, ((AF_ICON_W - nw) // 2, (AF_ICON_H - nh) // 2))

    px = canvas.load()
    fg = [[0] * AF_ICON_W for _ in range(AF_ICON_H)]
    for y in range(AF_ICON_H):
        for x in range(AF_ICON_W):
            r, g, b, a = px[x, y]
            lum = int(round(0.299 * r + 0.587 * g + 0.114 * b))
            # Support both white-on-transparent and black-on-transparent silhouettes:
            # if pixel is opaque dark, treat alpha as coverage; otherwise alpha*lum/255
            cov = (a * max(lum, 180 if a > 200 and lum < 40 else lum)) // 255
            fg[y][x] = min(255, max(0, cov))

    packed = bytearray(AF_ICON_PIXEL_BYTES)
    pi = 0
    for y in range(AF_ICON_H):
        for x in range(0, AF_ICON_W, 2):
            pair = [0, 0]
            for sub in (0, 1):
                cx = x + sub
                v = fg[y][cx]
                if v >= 36:
                    lvl = 5 + ((v - 36) * 10 + 99) // 199
                    pair[sub] = min(15, lvl)
                else:
                    nc = 0
                    for ny, nx in ((y - 1, cx), (y + 1, cx), (y, cx - 1), (y, cx + 1)):
                        if 0 <= ny < AF_ICON_H and 0 <= nx < AF_ICON_W and fg[ny][nx] > nc:
                            nc = fg[ny][nx]
                    nd = 0
                    for ny, nx in ((y - 1, cx - 1), (y - 1, cx + 1), (y + 1, cx - 1), (y + 1, cx + 1)):
                        if 0 <= ny < AF_ICON_H and 0 <= nx < AF_ICON_W and fg[ny][nx] > nd:
                            nd = fg[ny][nx]
                    os = max(nc, (nd * 72) // 100)
                    if os >= 115:
                        pair[sub] = 4
                    elif os >= 64:
                        pair[sub] = 3
                    elif os >= 30:
                        pair[sub] = 2
                    elif os >= 13:
                        pair[sub] = 1
                    else:
                        pair[sub] = 0
            packed[pi] = (pair[0] << 4) | pair[1]
            pi += 1
    return encode_afmi_chunk(bytes(packed))


def verify_afmi_chunk(chunk: bytes) -> bytes:
    if len(chunk) != AF_ICON_CHUNK_SIZE:
        raise AfmError(f"AFMI chunk must be {AF_ICON_CHUNK_SIZE} B, got {len(chunk)}")
    magic, ver, fmt, w, h, pay_b, crc = ICON_HDR_STRUCT.unpack_from(chunk, 0)
    if magic != AF_ICON_MAGIC:
        raise AfmError(f"Bad AFMI magic: {magic!r}")
    if ver != AF_ICON_VERSION or fmt != AF_ICON_FMT_IDX4_DUAL:
        raise AfmError(f"Unsupported AFMI version/format: {ver}/{fmt}")
    if (w, h, pay_b) != (AF_ICON_W, AF_ICON_H, AF_ICON_PAYLOAD_BYTES):
        raise AfmError(f"Bad AFMI geometry: {w}x{h} payload={pay_b}")
    if any(chunk[AF_ICON_CHUNK_SIZE - 12 :]):
        raise AfmError("Non-zero padding in AFMI tail")
    calc = zlib.crc32(chunk[16:], zlib.crc32(chunk[:12])) & 0xFFFFFFFF
    if calc != crc:
        raise AfmError(f"AFMI internal CRC mismatch: expected 0x{crc:08X}, got 0x{calc:08X}")
    return chunk


def encode_afml_chunk(entries: Sequence[AfmI18nEntry]) -> bytes:
    if not entries or len(entries) > AF_LANG_COUNT:
        raise AfmError(f"AFML entry_count must be 1..{AF_LANG_COUNT}")
    sorted_e = sorted(entries, key=lambda e: e.lang_id)
    seen = set()
    body_parts: List[bytes] = []
    for e in sorted_e:
        if not (0 <= e.lang_id < AF_LANG_COUNT):
            raise AfmError(f"AFML lang_id out of range: {e.lang_id}")
        if e.lang_id in seen:
            raise AfmError(f"Duplicate AFML lang_id: {e.lang_id}")
        seen.add(e.lang_id)
        nb = encode_utf8_field(e.name, AFM_I18N_NAME_BYTES, f"i18n[{e.lang_id}].name", allow_empty=True)
        db = encode_utf8_field(e.desc, AFM_I18N_DESC_BYTES, f"i18n[{e.lang_id}].desc", allow_empty=True)
        if nb[0] == 0 and db[0] == 0:
            raise AfmError(f"AFML entry for lang_id={e.lang_id} has both name and desc empty")
        body_parts.append(I18N_ENTRY_STRUCT.pack(e.lang_id, 0, 0, nb, db))
    body = b"".join(body_parts)
    hdr_no_crc = I18N_HDR_STRUCT.pack(AF_I18N_MAGIC, AF_I18N_VERSION, len(sorted_e), 0, 0)
    crc = zlib.crc32(body, zlib.crc32(hdr_no_crc[:12])) & 0xFFFFFFFF
    return I18N_HDR_STRUCT.pack(AF_I18N_MAGIC, AF_I18N_VERSION, len(sorted_e), 0, crc) + body


def verify_afml_chunk(chunk: bytes) -> Tuple[AfmI18nEntry, ...]:
    if len(chunk) < AF_I18N_HDR_SIZE:
        raise AfmError("AFML chunk truncated")
    magic, ver, cnt, res, crc = I18N_HDR_STRUCT.unpack_from(chunk, 0)
    if magic != AF_I18N_MAGIC or ver != AF_I18N_VERSION or res != 0:
        raise AfmError("Invalid AFML header")
    if cnt < 1 or cnt > AF_LANG_COUNT:
        raise AfmError(f"Invalid AFML entry_count: {cnt}")
    exp_len = AF_I18N_HDR_SIZE + cnt * AF_I18N_ENTRY_SIZE
    if len(chunk) != exp_len:
        raise AfmError(f"AFML length mismatch: expected {exp_len}, got {len(chunk)}")
    calc = zlib.crc32(chunk[16:], zlib.crc32(chunk[:12])) & 0xFFFFFFFF
    if calc != crc:
        raise AfmError(f"AFML internal CRC mismatch: expected 0x{crc:08X}, got 0x{calc:08X}")
    out: List[AfmI18nEntry] = []
    prev_lid = -1
    for i in range(cnt):
        off = AF_I18N_HDR_SIZE + i * AF_I18N_ENTRY_SIZE
        lid, flg, rsv, nb, db = I18N_ENTRY_STRUCT.unpack_from(chunk, off)
        if lid >= AF_LANG_COUNT or lid <= prev_lid or flg != 0 or rsv != 0:
            raise AfmError(f"Invalid or unsorted AFML entry #{i} (lang_id={lid})")
        prev_lid = lid
        name = decode_utf8_field(nb, AFM_I18N_NAME_BYTES, f"i18n[{lid}].name", allow_empty=True)
        desc = decode_utf8_field(db, AFM_I18N_DESC_BYTES, f"i18n[{lid}].desc", allow_empty=True)
        if not name and not desc:
            raise AfmError(f"AFML entry for lang_id={lid} has both name and desc empty")
        out.append(AfmI18nEntry(lang_id=lid, name=name, desc=desc))
    return tuple(out)


def encode_afmx_chunk(tlvs: Sequence[AfmTlv]) -> bytes:
    if not tlvs:
        raise AfmError("AFMX requires at least one TLV")
    parts: List[bytes] = []
    for t in tlvs:
        if not (0 <= t.tlv_type <= 0xFFFF):
            raise AfmError(f"Invalid TLV type: {t.tlv_type}")
        val = bytes(t.value)
        if len(val) > 0xFFFF:
            raise AfmError("TLV value too large")
        pad = (-len(val)) & 3
        parts.append(TLV_HDR_STRUCT.pack(t.tlv_type, len(val)) + val + (b"\x00" * pad))
    body = b"".join(parts)
    if len(body) > AF_EXT_MAX_PAYLOAD:
        raise AfmError(f"AFMX payload {len(body)} exceeds max {AF_EXT_MAX_PAYLOAD}")
    hdr_no_crc = EXT_HDR_STRUCT.pack(AF_EXT_MAGIC, AF_EXT_VERSION, len(tlvs), len(body), 0)
    crc = zlib.crc32(body, zlib.crc32(hdr_no_crc[:12])) & 0xFFFFFFFF
    return EXT_HDR_STRUCT.pack(AF_EXT_MAGIC, AF_EXT_VERSION, len(tlvs), len(body), crc) + body


def verify_afmx_chunk(chunk: bytes) -> Tuple[AfmTlv, ...]:
    if len(chunk) < AF_EXT_HDR_SIZE:
        raise AfmError("AFMX chunk truncated")
    magic, ver, cnt, pay_b, crc = EXT_HDR_STRUCT.unpack_from(chunk, 0)
    if magic != AF_EXT_MAGIC or ver != AF_EXT_VERSION:
        raise AfmError("Invalid AFMX header")
    if pay_b > AF_EXT_MAX_PAYLOAD or len(chunk) != AF_EXT_HDR_SIZE + pay_b:
        raise AfmError(f"AFMX size mismatch: payload_bytes={pay_b}, chunk={len(chunk)}")
    calc = zlib.crc32(chunk[16:], zlib.crc32(chunk[:12])) & 0xFFFFFFFF
    if calc != crc:
        raise AfmError(f"AFMX internal CRC mismatch: expected 0x{crc:08X}, got 0x{calc:08X}")
    pos = AF_EXT_HDR_SIZE
    end = len(chunk)
    out: List[AfmTlv] = []
    for _ in range(cnt):
        if pos + 4 > end:
            raise AfmError("AFMX TLV header out of bounds")
        ttype, tlen = TLV_HDR_STRUCT.unpack_from(chunk, pos)
        pos += 4
        pad = (-tlen) & 3
        if pos + tlen + pad > end:
            raise AfmError("AFMX TLV payload out of bounds")
        val = chunk[pos : pos + tlen]
        if any(chunk[pos + tlen : pos + tlen + pad]):
            raise AfmError("Non-zero TLV alignment padding")
        pos += tlen + pad
        out.append(AfmTlv(tlv_type=ttype, value=val))
    if pos != end:
        raise AfmError(f"AFMX trailing unparsed bytes: {end - pos}")
    return tuple(out)


# ---------- Hardware Invariant Checkers (BED / AED2 / PDN / FDN) ----------
def _check_stride_zero_padding(
    buf: bytes, start: int, end: int, stride_i16: int, active_i16: int, label: str
) -> None:
    stride_b = stride_i16 * 2
    active_b = active_i16 * 2
    if (end - start) % stride_b != 0:
        raise AfmError(f"{label}: region 0x{start:X}..0x{end:X} not aligned to {stride_b} B")
    for pos in range(start, end, stride_b):
        pad = buf[pos + active_b : pos + stride_b]
        if any(pad):
            raise AfmError(f"{label}: non-zero alignment padding at offset 0x{pos + active_b:X}")


def _verify_stage2_invariants(dic2: bytes, ref2: bytes, s2_off: int, label: str) -> None:
    idk_s = s2_off + 0x0BF68
    idk_e = s2_off + 0x0BFB8
    tail_s = s2_off + 0x0CE00
    if dic2[idk_s:idk_e] != ref2[idk_s:idk_e]:
        raise AfmError(f"{label} Stage-2 fixed identity kernel ID_k differs from official 6.02 baseline")
    if dic2[tail_s:] != ref2[tail_s:]:
        raise AfmError(f"{label} Stage-2 clamps/shifts tail differs from official 6.02 baseline")
    for name, rel_start, rel_end in BED_STAGE2_PAD4_RANGES:
        _check_stride_zero_padding(dic2, s2_off + rel_start, s2_off + rel_end, 4, 3, f"{label} Stage-2 {name}")
    for name, rel_start, rel_end, stride_i16, active_i16 in BED_STAGE2_BIAS_PAD_RANGES:
        _check_stride_zero_padding(
            dic2, s2_off + rel_start, s2_off + rel_end, stride_i16, active_i16, f"{label} Stage-2 {name}"
        )


def _verify_bed_invariants(dic1: bytes, dic2: bytes, official_sabin_dir: Path) -> None:
    ref1_path = official_sabin_dir / "bed_dic1.bin"
    ref2_path = official_sabin_dir / "bed_dic2.bin"
    if not ref1_path.is_file() or not ref2_path.is_file():
        raise AfmError(f"Official BED dictionaries not found in {official_sabin_dir}")
    ref1 = ref1_path.read_bytes()
    ref2 = ref2_path.read_bytes()
    if len(ref1) != BED_DIC1_SIZE or len(ref2) != BED_DIC2_SIZE:
        raise AfmError("Official BED reference dictionary size mismatch")

    full = dic1 + dic2
    ref_full = ref1 + ref2

    if full[BED_S1_CLAMPS_OFF:BED_S1_SHIFTS_OFF] != ref_full[BED_S1_CLAMPS_OFF:BED_S1_SHIFTS_OFF]:
        raise AfmError("BED Stage-1 clamps (0x75990..0x75CE4) differ from official 6.02 baseline")
    if full[BED_S1_SHIFTS_OFF:BED_S2_FULL_OFF] != ref_full[BED_S1_SHIFTS_OFF:BED_S2_FULL_OFF]:
        raise AfmError("BED Stage-1 shifts (0x75CE4..0x76834) differ from official 6.02 baseline")

    covered = bytearray(BED_S1_CLAMPS_OFF)
    for name, off, stored, active in BED_STAGE1_TENSORS:
        n_elem = 1
        for dim in stored:
            n_elem *= dim
        end = off + n_elem * 2
        if end > BED_S1_CLAMPS_OFF:
            raise AfmError(f"BED Stage-1 tensor {name} exceeds Stage-1 region")
        covered[off:end] = b"\x01" * (end - off)
        if stored[-1] != active[-1]:
            _check_stride_zero_padding(full, off, end, stored[-1], active[-1], f"BED Stage-1 {name}")
    for pos in range(BED_S1_CLAMPS_OFF):
        if covered[pos] == 0 and full[pos] != ref_full[pos]:
            raise AfmError(f"BED Stage-1 non-tensor static byte modified at full+0x{pos:05X}")

    _verify_stage2_invariants(dic2, ref2, BED_S2_DIC2_OFF, "BED")


def _verify_s2f_invariants(raw: bytes, label: str) -> None:
    if len(raw) != 580:
        raise AfmError(f"{label}: expected 580 B, got {len(raw)}")
    for i in range(8):
        thr, start, n_steps = struct.unpack_from("<fHH", raw, i * 8)
        if not math.isfinite(thr) or thr < 0.0 or thr > 1.0:
            raise AfmError(f"{label}: bin[{i}] threshold out of [0,1]: {thr}")
        if start >= 129 or n_steps < 1 or start + n_steps > 129:
            raise AfmError(f"{label}: bin[{i}] invalid LUT range start={start} n={n_steps}")
    lut = struct.unpack_from("<129f", raw, 64)
    for idx, v in enumerate(lut):
        if not math.isfinite(v) or v < 0.0 or v > 1.0:
            raise AfmError(f"{label}: LUT[{idx}] out of [0,1]: {v}")


def _verify_aed2_invariants(
    dic1: bytes, dic2: bytes, s2f_a: bytes, s2f_b: bytes, official_sabin_dir: Path
) -> None:
    ref1_path = official_sabin_dir / "aed2_dic1.bin"
    ref2_path = official_sabin_dir / "aed2_dic2.bin"
    if not ref1_path.is_file() or not ref2_path.is_file():
        raise AfmError(f"Official AED2 dictionaries not found in {official_sabin_dir}")
    ref1 = ref1_path.read_bytes()
    ref2 = ref2_path.read_bytes()
    if len(ref1) != AED2_DIC1_SIZE or len(ref2) != AED2_DIC2_SIZE:
        raise AfmError("Official AED2 reference dictionary size mismatch")

    full = dic1 + dic2
    ref_full = ref1 + ref2

    ref_dica_tbl = ref_full[AED2_TABLES_OFF:AED2_DIC_STRIDE]
    ref_dicb_tbl = ref_full[AED2_DIC_STRIDE + AED2_TABLES_OFF : 2 * AED2_DIC_STRIDE]

    for slot_idx, slot_label in ((0, "dicA"), (1, "dicB")):
        base = slot_idx * AED2_DIC_STRIDE
        sub = full[base : base + AED2_DIC_STRIDE]
        ref_sub = ref_full[base : base + AED2_DIC_STRIDE]
        cur_tbl = sub[AED2_TABLES_OFF:AED2_DIC_STRIDE]
        if slot_idx == 0:
            if cur_tbl != ref_dica_tbl:
                raise AfmError("AED2 dicA T2/T3/T4 tables (0x75E18..0x76F5E) differ from official 6.02 baseline")
        else:
            # dicB may use official dicB tables OR clean Q12 dicA tables (copy_tables_from_dica=True)
            if cur_tbl != ref_dicb_tbl and cur_tbl != ref_dica_tbl:
                raise AfmError("AED2 dicB T2/T3/T4 tables differ from both official dicB and dicA baselines")

        covered = bytearray(AED2_TABLES_OFF)
        for name, off, stored, active in AED2_STAGE1_TENSORS:
            n_elem = 1
            for dim in stored:
                n_elem *= dim
            end = off + n_elem * 2
            if end > AED2_TABLES_OFF:
                raise AfmError(f"AED2 {slot_label} tensor {name} exceeds Stage-1 region")
            covered[off:end] = b"\x01" * (end - off)
            if stored[-1] != active[-1]:
                _check_stride_zero_padding(sub, off, end, stored[-1], active[-1], f"AED2 {slot_label} {name}")
        for pos in range(AED2_TABLES_OFF):
            if covered[pos] == 0 and sub[pos] != ref_sub[pos]:
                raise AfmError(f"AED2 {slot_label} non-tensor static byte modified at +0x{pos:05X}")

    _verify_stage2_invariants(dic2, ref2, AED2_S2_DIC2_OFF, "AED2")
    _verify_s2f_invariants(s2f_a, "aed2_dica_s2f.bin")
    _verify_s2f_invariants(s2f_b, "aed2_dicb_s2f.bin")


def _verify_pdn_invariants(pdn: bytes, official_sabin_dir: Path) -> None:
    ref_path = official_sabin_dir / "pdn_dic.bin"
    if not ref_path.is_file():
        raise AfmError(f"Official PDN dictionary not found: {ref_path}")
    ref = ref_path.read_bytes()
    exp_pdn_size = TARGET_INFO[TARGET_PDN_DIC][1]
    if len(ref) != exp_pdn_size:
        raise AfmError(f"Official PDN reference size mismatch: {len(ref)} != {exp_pdn_size}")
    if pdn[PDN_META_START:] != ref[PDN_META_START:]:
        raise AfmError("PDN Q_shifts/Post_proc metadata (0x11A20..0x11D1C) differ from official 6.02 baseline")
    for name, start, end in PDN_PAD4_RANGES:
        _check_stride_zero_padding(pdn, start, end, 4, 3, f"PDN {name}")
    for name, start, end in PDN_PAD8_RANGES:
        _check_stride_zero_padding(pdn, start, end, 8, 5, f"PDN {name}")
    for name, start, end, stride_i16, active_i16 in PDN_BIAS_PAD_RANGES:
        _check_stride_zero_padding(pdn, start, end, stride_i16, active_i16, f"PDN {name}")


def _verify_fdn_invariants(raw: bytes, filename: str, official_sabin_dir: Path) -> None:
    ref_path = official_sabin_dir / filename
    if not ref_path.is_file():
        raise AfmError(f"Official FDN dictionary not found: {ref_path}")
    ref = ref_path.read_bytes()
    exp_fdn_size = TARGET_INFO[TARGET_FDN_FRONT][1]
    if len(ref) != exp_fdn_size:
        raise AfmError(f"Official {filename} reference size mismatch: {len(ref)} != {exp_fdn_size}")
    pos = 0
    blk_idx = 0
    total = len(raw)
    while pos < total:
        if pos + 48 <= total and struct.unpack_from("<12I", ref, pos) == (2,) * 12:
            if raw[pos : pos + 48] != ref[pos : pos + 48]:
                raise AfmError(f"{filename}: META_12x2 block #{blk_idx} @ 0x{pos:X} differs from official")
            pos += 48
            blk_idx += 1
            continue
        if pos + 52 <= total:
            u_ref = struct.unpack_from("<13I", ref, pos)
            in_c, out_c, g, kh, kw_p, _ph, _pw, sh, _sw, out_c2, inc_g, kh2, kw_p2 = u_ref
            if (
                1 <= in_c <= 512 and 1 <= out_c <= 512 and 1 <= g <= 64
                and out_c == out_c2 and in_c == g * inc_g and kh == kh2 and kw_p == kw_p2
                and kh in (1, 3, 5) and kw_p >= kh and sh in (1, 2)
            ):
                if raw[pos : pos + 52] != ref[pos : pos + 52]:
                    raise AfmError(f"{filename}: CONV header #{blk_idx} @ 0x{pos:X} differs from official")
                wb = out_c * inc_g * kh * kw_p * 2
                bb = out_c * 4
                if pos + 52 + wb + bb > total:
                    raise AfmError(f"{filename}: CONV#{blk_idx} @ 0x{pos:X} exceeds file size {total}")
                if kw_p > kh:
                    _check_stride_zero_padding(
                        raw, pos + 52, pos + 52 + wb, kw_p, kh, f"{filename} CONV#{blk_idx}"
                    )
                pos += 52 + wb + bb
                blk_idx += 1
                continue
        if pos + 8 <= total:
            in_f, out_f = struct.unpack_from("<2I", ref, pos)
            if in_f == 144 and out_f == 1:
                if raw[pos : pos + 8] != ref[pos : pos + 8]:
                    raise AfmError(f"{filename}: FC header #{blk_idx} @ 0x{pos:X} differs from official")
                fc_end = pos + 8 + in_f * out_f * 2 + out_f * 4
                if fc_end > total:
                    raise AfmError(f"{filename}: FC#{blk_idx} @ 0x{pos:X} exceeds file size {total}")
                pos = fc_end
                blk_idx += 1
                continue
        raise AfmError(f"{filename}: unrecognized official FDN block layout at 0x{pos:X}")
    if blk_idx != 26 or pos != total:
        raise AfmError(f"{filename}: expected 26 FDN blocks covering {total} B, parsed {blk_idx} blocks ({pos} B)")


def verify_sa07_invariants(
    host_slot: int,
    payloads: Mapping[int, bytes],
    official_sabin_dir: Path = DEFAULT_OFFICIAL_SABIN_DIR,
) -> None:
    """Enforce 0-byte-diff hardware invariants against read-only official 6.02 dictionaries."""
    if host_slot == SLOT_BED:
        _verify_bed_invariants(payloads[TARGET_BED_DIC1], payloads[TARGET_BED_DIC2], official_sabin_dir)
    elif host_slot == SLOT_AED2:
        _verify_aed2_invariants(
            payloads[TARGET_AED2_DIC1],
            payloads[TARGET_AED2_DIC2],
            payloads[TARGET_AED2_DICA_S2F],
            payloads[TARGET_AED2_DICB_S2F],
            official_sabin_dir,
        )
    elif host_slot == SLOT_HUMAN_PDN:
        _verify_pdn_invariants(payloads[TARGET_PDN_DIC], official_sabin_dir)
    elif host_slot == SLOT_HUMAN_TRIO:
        _verify_fdn_invariants(payloads[TARGET_FDN_FRONT], "fdn_front_dict.bin", official_sabin_dir)
        _verify_fdn_invariants(payloads[TARGET_FDN_SIDE], "fdn_side_dict.bin", official_sabin_dir)
        _verify_pdn_invariants(payloads[TARGET_PDN_DIC], official_sabin_dir)
    else:
        raise AfmError(f"Unsupported host_slot for invariant check: {host_slot}")


def pack_afm(
    host_slot: int,
    display_name: str,
    payloads: Mapping[int, bytes],
    *,
    default_desc: str = "",
    badge: str = "",
    author: str = "",
    model_ver: int = 0x0100,
    subject_class: int = 0,
    build_time: Optional[int] = None,
    prefer_stock_icon: bool = False,
    icon_chunk: Optional[bytes] = None,
    i18n_entries: Optional[Sequence[AfmI18nEntry]] = None,
    ext_tlvs: Optional[Sequence[AfmTlv]] = None,
    official_sabin_dir: Path = DEFAULT_OFFICIAL_SABIN_DIR,
    check_invariants: bool = True,
) -> bytes:
    """Pack and validate SA07 dictionaries + optional AFMI/AFML/AFMX into .afm v1 container."""
    if host_slot not in SLOT_EXPECTED_TARGETS:
        raise AfmError(f"Unsupported host_slot: {host_slot}")
    if not (0 <= model_ver <= 0xFFFF):
        raise AfmError(f"model_ver out of range: {model_ver}")
    if not (0 <= subject_class <= 255):
        raise AfmError(f"subject_class out of range: {subject_class}")

    expected_targets = SLOT_EXPECTED_TARGETS[host_slot]
    if set(payloads.keys()) != set(expected_targets):
        raise AfmError(
            f"Slot {SLOT_ID_TO_NAME[host_slot]} requires targets {expected_targets}, got {tuple(sorted(payloads))}"
        )

    badge_b = encode_badge(badge)
    name_b = encode_utf8_field(display_name, AFM_NAME_BYTES, "default_name", allow_empty=False)
    desc_b = encode_utf8_field(default_desc, AFM_DESC_BYTES, "default_desc", allow_empty=True)
    author_b = encode_utf8_field(author, AFM_AUTHOR_BYTES, "author", allow_empty=True)
    ts = int(time.time()) if build_time is None else int(build_time)
    if not (0 <= ts <= 0xFFFFFFFF):
        raise AfmError(f"build_time out of uint32 range: {ts}")

    section_entries: List[bytes] = []
    body_parts: List[bytes] = []
    cur_off = AFM_HEADER_SIZE

    for tid in expected_targets:
        fname, exp_size = TARGET_INFO[tid]
        blob = bytes(payloads[tid])
        if len(blob) != exp_size:
            raise AfmError(f"{fname} size mismatch: expected exactly {exp_size} B, got {len(blob)} B")
        section_entries.append(SECTION_STRUCT.pack(tid, cur_off, exp_size, crc32_ieee(blob)))
        body_parts.append(blob)
        cur_off += exp_size

    if check_invariants:
        verify_sa07_invariants(host_slot, payloads, official_sabin_dir=official_sabin_dir)

    flags = AFM_FLAG_NONE
    if prefer_stock_icon:
        flags |= AFM_FLAG_PREFER_STOCK_ICON

    icon_off = icon_sz = icon_crc = 0
    if icon_chunk is not None:
        verify_afmi_chunk(icon_chunk)
        flags |= AFM_FLAG_HAS_ICON
        icon_off = cur_off
        icon_sz = len(icon_chunk)
        icon_crc = crc32_ieee(icon_chunk)
        body_parts.append(icon_chunk)
        cur_off += icon_sz

    i18n_off = i18n_sz = i18n_crc = 0
    if i18n_entries:
        afml = encode_afml_chunk(i18n_entries)
        flags |= AFM_FLAG_HAS_I18N
        i18n_off = cur_off
        i18n_sz = len(afml)
        i18n_crc = crc32_ieee(afml)
        body_parts.append(afml)
        cur_off += i18n_sz

    ext_off = ext_sz = ext_crc = 0
    if ext_tlvs:
        afmx = encode_afmx_chunk(ext_tlvs)
        flags |= AFM_FLAG_HAS_EXT
        ext_off = cur_off
        ext_sz = len(afmx)
        ext_crc = crc32_ieee(afmx)
        body_parts.append(afmx)
        cur_off += ext_sz

    if cur_off > AFM_MAX_FILE_SIZE:
        raise AfmError(f"Total .afm size {cur_off} exceeds cap {AFM_MAX_FILE_SIZE}")

    while len(section_entries) < AFM_MAX_SECTIONS:
        section_entries.append(b"\x00" * SECTION_STRUCT.size)
    sections_blob = b"".join(section_entries)
    tail_blob = HEADER_TAIL_STRUCT.pack(
        icon_off, icon_sz, icon_crc,
        i18n_off, i18n_sz, i18n_crc,
        author_b,
        ext_off, ext_sz, ext_crc,
        b"\x00" * 12,
    )

    def _build_hdr(crc_val: int) -> bytes:
        return (
            HEADER_PREFIX_STRUCT.pack(
                AFM_MAGIC,
                AFM_VERSION,
                AFM_HW_PROFILE_A7IV,
                host_slot,
                len(expected_targets),
                flags,
                cur_off,
                crc_val,
                model_ver,
                subject_class,
                0,
                ts,
                badge_b,
                name_b,
                desc_b,
            )
            + sections_blob
            + tail_blob
        )

    hdr_crc = compute_header_crc32(_build_hdr(0))
    out = _build_hdr(hdr_crc) + b"".join(body_parts)
    unpack_and_verify_afm(out, official_sabin_dir=official_sabin_dir, check_invariants=False)
    return out


def unpack_and_verify_afm(
    data: bytes,
    *,
    official_sabin_dir: Path = DEFAULT_OFFICIAL_SABIN_DIR,
    check_invariants: bool = False,
) -> AfmPackage:
    """Strictly parse and validate an .afm v1 container (mirrors on-camera C validator)."""
    if len(data) < AFM_HEADER_SIZE or len(data) > AFM_MAX_FILE_SIZE:
        raise AfmError(f"Invalid .afm file length: {len(data)} B")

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
        raw_badge,
        raw_name,
        raw_desc,
    ) = HEADER_PREFIX_STRUCT.unpack_from(data, 0)

    (
        icon_off, icon_sz, icon_crc,
        i18n_off, i18n_sz, i18n_crc,
        raw_author,
        ext_off, ext_sz, ext_crc,
        reserved_tail,
    ) = HEADER_TAIL_STRUCT.unpack_from(data, 0xC0)

    if magic != AFM_MAGIC:
        raise AfmError(f"Bad magic: expected {AFM_MAGIC!r}, got {magic!r}")
    if version != AFM_VERSION:
        raise AfmError(f"Unsupported .afm version: {version}")
    if hw_profile != AFM_HW_PROFILE_A7IV:
        raise AfmError(f"Unsupported hw_profile: 0x{hw_profile:04X} (expected 0x{AFM_HW_PROFILE_A7IV:04X})")
    if (flags & ~AFM_FLAG_VALID_MASK) != 0:
        raise AfmError(f"Unsupported flags bits: 0x{flags:04X}")
    if reserved_u8 != 0 or any(reserved_tail):
        raise AfmError("Non-zero bytes in reserved header fields")
    if total_size != len(data):
        raise AfmError(f"total_size mismatch: header={total_size}, actual={len(data)}")

    badge = decode_badge(raw_badge)
    default_name = decode_utf8_field(raw_name, AFM_NAME_BYTES, "default_name", allow_empty=False)
    default_desc = decode_utf8_field(raw_desc, AFM_DESC_BYTES, "default_desc", allow_empty=True)
    author = decode_utf8_field(raw_author, AFM_AUTHOR_BYTES, "author", allow_empty=True)

    calc_hdr_crc = compute_header_crc32(memoryview(data)[:AFM_HEADER_SIZE])
    if calc_hdr_crc != header_crc32:
        raise AfmError(f"Header CRC-32 mismatch: expected 0x{header_crc32:08X}, got 0x{calc_hdr_crc:08X}")

    if host_slot not in SLOT_EXPECTED_TARGETS:
        raise AfmError(f"Unknown host_slot: {host_slot}")
    expected_targets = SLOT_EXPECTED_TARGETS[host_slot]
    if section_count != len(expected_targets):
        raise AfmError(
            f"section_count mismatch for slot {SLOT_ID_TO_NAME[host_slot]}: "
            f"expected {len(expected_targets)}, got {section_count}"
        )

    sections: List[AfmSection] = []
    payload_map: Dict[int, bytes] = {}
    expected_off = AFM_HEADER_SIZE

    for idx in range(AFM_MAX_SECTIONS):
        sec_off = 0x80 + idx * SECTION_STRUCT.size
        tid, offset, size, crc = SECTION_STRUCT.unpack_from(data, sec_off)
        if idx >= section_count:
            if (tid, offset, size, crc) != (0, 0, 0, 0):
                raise AfmError(f"Unused section slot [{idx}] must be all zeros")
            continue
        exp_tid = expected_targets[idx]
        if tid != exp_tid:
            raise AfmError(f"Section [{idx}] target_id mismatch: expected {exp_tid}, got {tid}")
        fname, exp_size = TARGET_INFO[tid]
        if offset != expected_off:
            raise AfmError(f"Section [{idx}] ({fname}) non-contiguous offset: expected 0x{expected_off:X}, got 0x{offset:X}")
        if size != exp_size:
            raise AfmError(f"Section [{idx}] ({fname}) size mismatch: expected {exp_size}, got {size}")
        if offset + size > len(data):
            raise AfmError(f"Section [{idx}] ({fname}) out of bounds")
        blob = data[offset : offset + size]
        calc_crc = crc32_ieee(blob)
        if calc_crc != crc:
            raise AfmError(f"Section [{idx}] ({fname}) CRC-32 mismatch: expected 0x{crc:08X}, got 0x{calc_crc:08X}")
        sections.append(AfmSection(tid, offset, size, crc, blob))
        payload_map[tid] = blob
        expected_off += size

    # Optional trailing chunks: strictly contiguous AFMI -> AFML -> AFMX
    icon_chunk: Optional[bytes] = None
    if flags & AFM_FLAG_HAS_ICON:
        if icon_off != expected_off or icon_sz != AF_ICON_CHUNK_SIZE or icon_off + icon_sz > total_size:
            raise AfmError(f"Invalid AFMI pointer/size: off=0x{icon_off:X} sz={icon_sz}")
        raw_icon = data[icon_off : icon_off + icon_sz]
        if crc32_ieee(raw_icon) != icon_crc:
            raise AfmError("AFMI header CRC-32 mismatch")
        icon_chunk = verify_afmi_chunk(raw_icon)
        expected_off += icon_sz
    elif (icon_off, icon_sz, icon_crc) != (0, 0, 0):
        raise AfmError("Non-zero icon fields while AFM_FLAG_HAS_ICON is clear")

    i18n_entries: Tuple[AfmI18nEntry, ...] = ()
    if flags & AFM_FLAG_HAS_I18N:
        if i18n_off != expected_off or i18n_sz < AF_I18N_HDR_SIZE or i18n_off + i18n_sz > total_size:
            raise AfmError(f"Invalid AFML pointer/size: off=0x{i18n_off:X} sz={i18n_sz}")
        raw_i18n = data[i18n_off : i18n_off + i18n_sz]
        if crc32_ieee(raw_i18n) != i18n_crc:
            raise AfmError("AFML header CRC-32 mismatch")
        i18n_entries = verify_afml_chunk(raw_i18n)
        expected_off += i18n_sz
    elif (i18n_off, i18n_sz, i18n_crc) != (0, 0, 0):
        raise AfmError("Non-zero i18n fields while AFM_FLAG_HAS_I18N is clear")

    ext_tlvs: Tuple[AfmTlv, ...] = ()
    if flags & AFM_FLAG_HAS_EXT:
        if ext_off != expected_off or ext_sz < AF_EXT_HDR_SIZE or ext_off + ext_sz > total_size:
            raise AfmError(f"Invalid AFMX pointer/size: off=0x{ext_off:X} sz={ext_sz}")
        raw_ext = data[ext_off : ext_off + ext_sz]
        if crc32_ieee(raw_ext) != ext_crc:
            raise AfmError("AFMX header CRC-32 mismatch")
        ext_tlvs = verify_afmx_chunk(raw_ext)
        expected_off += ext_sz
    elif (ext_off, ext_sz, ext_crc) != (0, 0, 0):
        raise AfmError("Non-zero ext fields while AFM_FLAG_HAS_EXT is clear")

    if expected_off != total_size:
        raise AfmError(f"Trailing unreferenced bytes: end={expected_off}, total_size={total_size}")

    if check_invariants:
        verify_sa07_invariants(host_slot, payload_map, official_sabin_dir=official_sabin_dir)

    return AfmPackage(
        version=version,
        hw_profile=hw_profile,
        host_slot=host_slot,
        flags=flags,
        model_ver=model_ver,
        subject_class=subject_class,
        build_time=build_time,
        badge=badge,
        default_name=default_name,
        default_desc=default_desc,
        author=author,
        total_size=total_size,
        header_crc32=header_crc32,
        sections=tuple(sections),
        icon_chunk=icon_chunk,
        i18n_entries=i18n_entries,
        ext_tlvs=ext_tlvs,
        raw_bytes=bytes(data),
    )


def _load_i18n_entries(args: argparse.Namespace) -> List[AfmI18nEntry]:
    by_lid: Dict[int, Tuple[str, str]] = {}
    if args.i18n:
        obj = json.loads(args.i18n.read_text(encoding="utf-8"))
        if not isinstance(obj, dict):
            raise AfmError("--i18n JSON must be an object mapping lang_code/id -> {name, desc}")
        for k, v in obj.items():
            lid = parse_lang_id(k)
            if isinstance(v, str):
                by_lid[lid] = (v, "")
            elif isinstance(v, dict):
                by_lid[lid] = (str(v.get("name", "")), str(v.get("desc", "")))
            else:
                raise AfmError(f"Invalid i18n entry for {k!r}")
    for lid, n_val, d_val in (
        (25, args.name_sc, args.desc_sc),
        (24, args.name_tc, args.desc_tc),
        (1, args.name_ja, args.desc_ja),
    ):
        if n_val or d_val:
            old_n, old_d = by_lid.get(lid, ("", ""))
            by_lid[lid] = (n_val if n_val is not None else old_n, d_val if d_val is not None else old_d)
    return [AfmI18nEntry(lang_id=lid, name=nm, desc=ds) for lid, (nm, ds) in sorted(by_lid.items())]


def _cmd_pack(args: argparse.Namespace) -> int:
    slot_id = SLOT_NAME_TO_ID[args.slot]
    out_path: Path = args.out
    validate_sd_filename(out_path)

    payloads: Dict[int, bytes] = {}
    if slot_id == SLOT_BED:
        if not args.bed_dic1 or not args.bed_dic2:
            raise AfmError("--slot bed requires both --bed-dic1 and --bed-dic2")
        payloads[TARGET_BED_DIC1] = args.bed_dic1.read_bytes()
        payloads[TARGET_BED_DIC2] = args.bed_dic2.read_bytes()
    elif slot_id == SLOT_AED2:
        if not args.aed2_dic1 or not args.aed2_dic2 or not args.aed2_dica_s2f or not args.aed2_dicb_s2f:
            raise AfmError(
                "--slot aed2 requires --aed2-dic1, --aed2-dic2, --aed2-dica-s2f, and --aed2-dicb-s2f"
            )
        payloads[TARGET_AED2_DIC1] = args.aed2_dic1.read_bytes()
        payloads[TARGET_AED2_DIC2] = args.aed2_dic2.read_bytes()
        payloads[TARGET_AED2_DICA_S2F] = args.aed2_dica_s2f.read_bytes()
        payloads[TARGET_AED2_DICB_S2F] = args.aed2_dicb_s2f.read_bytes()
    elif slot_id == SLOT_HUMAN_PDN:
        if not args.pdn:
            raise AfmError("--slot human_pdn requires --pdn")
        payloads[TARGET_PDN_DIC] = args.pdn.read_bytes()
    elif slot_id == SLOT_HUMAN_TRIO:
        if not args.fdn_front or not args.fdn_side or not args.pdn:
            raise AfmError("--slot human_trio requires --fdn-front, --fdn-side, and --pdn")
        payloads[TARGET_FDN_FRONT] = args.fdn_front.read_bytes()
        payloads[TARGET_FDN_SIDE] = args.fdn_side.read_bytes()
        payloads[TARGET_PDN_DIC] = args.pdn.read_bytes()

    icon_chunk = build_afmi_from_png(args.icon) if args.icon else None
    i18n_entries = _load_i18n_entries(args)
    ext_tlvs: List[AfmTlv] = []
    if args.ext_note:
        ext_tlvs.append(AfmTlv(AF_TLV_NOTE, args.ext_note.encode("utf-8")))
    if args.ext_metrics:
        ext_tlvs.append(AfmTlv(AF_TLV_METRICS, args.ext_metrics.encode("utf-8")))

    blob = pack_afm(
        slot_id,
        args.name,
        payloads,
        default_desc=args.desc,
        badge=args.badge,
        author=args.author,
        model_ver=parse_model_ver(args.model_ver),
        subject_class=CLASS_NAME_TO_ID[args.subject_class],
        prefer_stock_icon=bool(args.prefer_stock_icon),
        icon_chunk=icon_chunk,
        i18n_entries=i18n_entries or None,
        ext_tlvs=ext_tlvs or None,
        official_sabin_dir=args.sabin_dir,
        check_invariants=not args.no_invariants,
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(blob)

    pkg = unpack_and_verify_afm(blob, official_sabin_dir=args.sabin_dir, check_invariants=False)
    manifest = pkg.to_manifest_dict()
    manifest["file"] = out_path.name
    manifest["invariants_checked"] = not args.no_invariants

    if args.manifest:
        args.manifest.parent.mkdir(parents=True, exist_ok=True)
        args.manifest.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(
        f"[OK] Packed {out_path} ({pkg.total_size} B, slot={pkg.slot_name}, "
        f"name={pkg.default_name!r}, badge={pkg.badge!r}, i18n={len(pkg.i18n_entries)}, "
        f"icon={'AFMI' if pkg.icon_chunk else ('stock' if (pkg.flags & AFM_FLAG_PREFER_STOCK_ICON) else 'synth')}, "
        f"hdr_crc=0x{pkg.header_crc32:08X}, sha256={pkg.sha256[:16]})"
    )
    return 0


def _cmd_verify(args: argparse.Namespace) -> int:
    in_path: Path = args.file
    if args.strict_filename:
        validate_sd_filename(in_path)
    pkg = unpack_and_verify_afm(
        in_path.read_bytes(),
        official_sabin_dir=args.sabin_dir,
        check_invariants=args.check_invariants,
    )
    if args.json:
        print(json.dumps(pkg.to_manifest_dict(), indent=2, ensure_ascii=False))
    else:
        print(
            f"[PASS] {in_path.name}: slot={pkg.slot_name} name={pkg.default_name!r} "
            f"badge={pkg.badge!r} size={pkg.total_size} B i18n={len(pkg.i18n_entries)} "
            f"icon={bool(pkg.icon_chunk)} ext={len(pkg.ext_tlvs)} "
            f"hdr_crc=0x{pkg.header_crc32:08X} sha256={pkg.sha256[:16]}"
        )
        for s in pkg.sections:
            print(
                f"  - target={s.target_id} ({s.filename:18s}) off=0x{s.offset:06X} "
                f"size={s.size:7d} crc32=0x{s.crc32:08X} sha256={s.sha256[:12]}"
            )
    return 0


def _cmd_unpack(args: argparse.Namespace) -> int:
    pkg = unpack_and_verify_afm(
        args.file.read_bytes(),
        official_sabin_dir=args.sabin_dir,
        check_invariants=args.check_invariants,
    )
    out_dir: Path = args.out_dir
    out_dir.mkdir(parents=True, exist_ok=True)
    for sec in pkg.sections:
        dst = out_dir / sec.filename
        dst.write_bytes(sec.payload)
        print(f"  wrote {dst} ({sec.size} B, crc32=0x{sec.crc32:08X})")
    print(f"[OK] Unpacked {len(pkg.sections)} section(s) from {args.file.name} -> {out_dir}")
    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack", help="Pack SA07 dictionary .bin files into a validated .afm v1 file")
    p_pack.add_argument("--slot", choices=sorted(SLOT_NAME_TO_ID), required=True)
    p_pack.add_argument("--name", required=True, help="Fallback UTF-8 model name (<=31 B)")
    p_pack.add_argument("--desc", default="", help="Fallback UTF-8 help description (<=63 B)")
    p_pack.add_argument("--badge", default="", help="Optional 1..3 char ASCII badge (e.g. CAR, AIR, TRN)")
    p_pack.add_argument("--author", default="", help="Optional UTF-8 author/source (<=15 B)")
    p_pack.add_argument("--model-ver", default="1.0", help="Model version MAJ.MIN (default 1.0)")
    p_pack.add_argument("--subject-class", choices=sorted(CLASS_NAME_TO_ID), default="custom")
    p_pack.add_argument("--prefer-stock-icon", action="store_true", help="Prefer stock 70x60 icon for subject-class when no --icon")
    p_pack.add_argument("--icon", type=Path, help="Optional PNG icon converted to 70x60 dual-palette AFMI chunk")
    p_pack.add_argument("--i18n", type=Path, help="Optional JSON file mapping A7 IV lang code/id -> {name, desc}")
    p_pack.add_argument("--name-sc", default=None, help="Shortcut: Simplified Chinese (25) name")
    p_pack.add_argument("--desc-sc", default=None, help="Shortcut: Simplified Chinese (25) description")
    p_pack.add_argument("--name-tc", default=None, help="Shortcut: Traditional Chinese (24) name")
    p_pack.add_argument("--desc-tc", default=None, help="Shortcut: Traditional Chinese (24) description")
    p_pack.add_argument("--name-ja", default=None, help="Shortcut: Japanese (1) name")
    p_pack.add_argument("--desc-ja", default=None, help="Shortcut: Japanese (1) description")
    p_pack.add_argument("--ext-note", default="", help="Optional AFMX TLV note string")
    p_pack.add_argument("--ext-metrics", default="", help="Optional AFMX TLV metrics summary string")
    p_pack.add_argument("--bed-dic1", type=Path)
    p_pack.add_argument("--bed-dic2", type=Path)
    p_pack.add_argument("--aed2-dic1", type=Path)
    p_pack.add_argument("--aed2-dic2", type=Path)
    p_pack.add_argument("--aed2-dica-s2f", type=Path)
    p_pack.add_argument("--aed2-dicb-s2f", type=Path)
    p_pack.add_argument("--pdn", type=Path)
    p_pack.add_argument("--fdn-front", type=Path)
    p_pack.add_argument("--fdn-side", type=Path)
    p_pack.add_argument("--out", type=Path, required=True, help="Output ASCII *.afm path")
    p_pack.add_argument("--manifest", type=Path, help="Optional JSON manifest output path")
    p_pack.add_argument("--sabin-dir", type=Path, default=DEFAULT_OFFICIAL_SABIN_DIR)
    p_pack.add_argument("--no-invariants", action="store_true", help="Skip official 6.02 invariant check")
    p_pack.set_defaults(func=_cmd_pack)

    p_ver = sub.add_parser("verify", help="Verify an .afm v1 container (and optional SA07 invariants)")
    p_ver.add_argument("file", type=Path)
    p_ver.add_argument("--check-invariants", action="store_true")
    p_ver.add_argument("--strict-filename", action="store_true")
    p_ver.add_argument("--sabin-dir", type=Path, default=DEFAULT_OFFICIAL_SABIN_DIR)
    p_ver.add_argument("--json", action="store_true")
    p_ver.set_defaults(func=_cmd_verify)

    p_unp = sub.add_parser("unpack", help="Verify and extract raw dictionary .bin files from an .afm container")
    p_unp.add_argument("file", type=Path)
    p_unp.add_argument("--out-dir", type=Path, required=True)
    p_unp.add_argument("--check-invariants", action="store_true")
    p_unp.add_argument("--sabin-dir", type=Path, default=DEFAULT_OFFICIAL_SABIN_DIR)
    p_unp.set_defaults(func=_cmd_unpack)

    return parser


def main(argv: Sequence[str] | None = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except AfmError as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
