#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
#
# Standalone Sony ILCE-7M4 `.SRAW` v3 (`RDC6` / `RAW16`) -> CinemaDNG 1.4 Transcoder
#
# Attribution (Apache License, Version 2.0):
#   Derived in part from `xcsilent/a7iv-video-extensions` (commit 60489de, 2026-12-22):
#     - Upstream URL: https://github.com/xcsilent/a7iv-video-extensions
#     - Files referenced/adapted: `tools/sraw_studio/docs/SRAW_V3_SPEC.md`,
#       `tools/sraw_studio/src/dng.rs`, `tools/sraw_studio/src/sraw.rs`,
#       `tools/sraw_studio/src/gyro.rs`, `decode_sraw.py`
#     - Copyright 2026 A7 IV Video Extensions Contributors
#     - Full license text: `THIRD_PARTY_LICENSES/APACHE-2.0-a7iv-video-extensions.txt`
#
# Notice of Modifications (Apache License 2.0 §4(b)):
#   Copyright 2026 Sony A7M4 Custom Firmware Contributors (Erlla/sony-a7m4-custom-firmware)
#   Modified and extended in December 2026 for Sony A7M4 Custom Firmware v6.58:
#     1. Implemented vectorized NumPy `RDC6` 128 B tile decoder + strip chunking and
#        cross-platform `ProcessPoolExecutor` multi-core frame transcoding (pure Python + NumPy).
#     2. Added automatic FAT32 multi-part roll stitching (`C0001_01.SRAW`, `C0001_02.SRAW`, ...)
#        and recursive batch folder (`SONY_RAW/CDNG*`) discovery.
#     3. Added user-selectable `--bits 12` (12-bit MSB-first packed linear CinemaDNG 1.4,
#        BlackLevel=128, WhiteLevel=4095) alongside `--bits 16` (16-bit uncompressed,
#        BlackLevel=512, WhiteLevel=65535), with optional `--active-offset x,y` crop override.
#     4. Integrated dual-illuminant calibrated Sony ILCE-7M4 BIONZ XR L1 pre-WB
#        `ColorMatrix1/2` (StdA/D65) and `ForwardMatrix1/2` (StdA->D50 / D65->D50),
#        SMPTE ST 12-2 high-frame-rate TimeCodes, and per-frame `FRM3` ExifIFD metadata.
#     5. Added unified companion `.WAV` pairing/copying and multi-part inline `FRM3` + tail
#        gyro -> Gyroflow v1.3 `.gcsv` extraction with `.gcsv`/`.GCV` sidecar preference
#        (`--gyro-source {auto,sidecar,inline}`) and automatic legacy v6.58 `lseq << 8`
#        inline gyro counter normalization (`>> 8`).
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

from __future__ import annotations

import argparse
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from datetime import datetime, timedelta
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import time
from typing import Optional, Sequence

import numpy as np

# ---------------------------------------------------------------------------
# SRAW v3 Binary Format Constants
# ---------------------------------------------------------------------------

SRAW_FILE_MAGIC = b"A7M4SRAW"
SRAW_FRAME_MAGIC = 0x334D5246  # "FRM3" little-endian
SRAW_INDX_MAGIC = b"A7M4INDX"
SRAW_ACRP_MAGIC = b"ACRP"  # 0x50524341 LE optional active crop origin extension @ hdr+416
SRAW_FILE_SUFFIXES = (".sraw", ".srw")

FIXED_DNG_HEADER_BYTES = 4096
MAX_INDEX_PAYLOAD = 256 * 1024 * 1024
MAX_FRAME_PAYLOAD = 128 * 1024 * 1024
GYRO_SLOT_HDR_BYTES = 28

FNV1A64_OFFSET = 0xCBF29CE484222325
FNV1A64_PRIME = 0x00000100000001B3
MASK64 = 0xFFFFFFFFFFFFFFFF

# P1 shooting metadata validity flags (header +336 and FRM3 +56)
P1_FLAG_PRESENT = 1 << 0
P1_FLAG_ISO_VALID = 1 << 1
P1_FLAG_SHUTTER_VALID = 1 << 2
P1_FLAG_FNUM_VALID = 1 << 3
P1_FLAG_FOCAL_VALID = 1 << 4
P1_FLAG_EV_VALID = 1 << 5
P1_FLAG_WB_VALID = 1 << 6

# RDC6 hardware codec tables (exact parity with dng.rs / decode_sraw.py)
SCALE14_X2 = np.array(
    [2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384],
    dtype=np.int32,
)
IDX_B = np.array(
    [
        4,
        15, 14, 13, 12,
        23, 22, 21, 20,
        31, 30, 29, 28,
        39, 38, 37, 36,
        47, 46, 45, 44,
        55, 54, 53, 52,
        63, 62, 61, 60, 59, 58,
    ],
    dtype=np.intp,
)
IDX_A = np.array(
    [
        11, 10, 9, 8,
        19, 18, 17, 16,
        27, 26, 25, 24,
        35, 34, 33, 32,
        43, 42, 41, 40,
        51, 50, 49, 48,
        57, 56,
    ],
    dtype=np.intp,
)

# Calibrated Sony ILCE-7M4 / IMX710 pre-white-balanced DNG 1.4 color matrices (scaled by 10000).
# BIONZ XR L1 already applies digital AWB before CamRdc/RAW16 output -> AsShotNeutral = [1, 1, 1].
CM1_ILCE7M4_STDA = (
    21502, -11727,  2881,
    -3232,   9965,  2994,
       12,    656,  9564,
)
CM2_ILCE7M4_D65 = (
    18261,  -5789, -1439,
    -5300,  12527,  2306,
     -807,   1495,  8516,
)
FM1_ILCE7M4_STDA = (
     6195,   3547,  -100,
     1829,   9622, -1451,
     -258,  -2085, 10595,
)
FM2_ILCE7M4_D65 = (
     6684,   3314,  -356,
     2812,   9480, -2292,
       82,   -928,  9098,
)
AS_SHOT_NEUTRAL = ((10000, 10000), (10000, 10000), (10000, 10000))

# Silicon-verified Sony A7M4 rolling-shutter readout times (ms) by sensor mode key
MODE_READOUT_MS: dict[int, float] = {
    0x0AE0: 9.29,
    0x0B20: 9.29,
    0x0BC0: 9.29,
    0x5002: 11.85,
    0x0821: 13.42,
    0x08C1: 13.42,
    0x0B21: 13.42,
    0x0BC1: 13.42,
    0x0882: 16.20,
    0x0820: 26.80,
    0x0880: 26.80,
    0x08C0: 26.80,
}

# Standard Sony ILCE-7M4 optical-black active crop origins `(active_x, active_y)` by sensor mode key
# (verified against CP Sensor Catalog in cpapp-b.bin @ 0xd95aac; used when header lacks ACRP).
MODE_ACTIVE_OFFSET: dict[int, tuple[int, int]] = {
    0x0AE0: (2, 4),
    0x0B20: (2, 4),
    0x0BC0: (2, 4),
    0x5002: (6, 4),
    0x0821: (12, 8),
    0x08C1: (12, 8),
    0x0B21: (12, 8),
    0x0BC1: (12, 8),
    0x0882: (12, 8),
    0x0880: (12, 8),
    0x08C0: (12, 8),
    0x0820: (12, 8),
}

# TIFF field types
TIFF_BYTE = 1
TIFF_ASCII = 2
TIFF_SHORT = 3
TIFF_LONG = 4
TIFF_RATIONAL = 5
TIFF_UNDEFINED = 7
TIFF_SRATIONAL = 10

ROLL_PART_RE = re.compile(r"^(?P<stem>.+)_(?:P(?=\d)|(?=\d{2,3}$))(?P<part>\d+)$", re.IGNORECASE)

# Process-local LUT caches (lazy-initialized in worker processes without pickling overhead)
_INV_COMPAND_LUT_CACHE: Optional[np.ndarray] = None
_U16_TO_U12_LUT_CACHE: dict[tuple[int, int], np.ndarray] = {}


# ---------------------------------------------------------------------------
# Lookup Tables & Checksums
# ---------------------------------------------------------------------------

def build_inv_compand_lut() -> np.ndarray:
    """Build exact 32,769-entry uint16 inverse companding LUT for Sony RDC6 (x = idx * 0.5)."""
    x = np.arange(32769, dtype=np.float64) * 0.5
    y = np.empty_like(x)
    m0 = x < 4096.0
    m1 = (~m0) & (x < 6144.0)
    m2 = (~m0) & (~m1) & (x < 8192.0)
    m3 = (~m0) & (~m1) & (~m2) & (x < 10240.0)
    m4 = (~m0) & (~m1) & (~m2) & (~m3) & (x < 12288.0)
    m5 = (~m0) & (~m1) & (~m2) & (~m3) & (~m4) & (x < 14336.0)
    m6 = (~m0) & (~m1) & (~m2) & (~m3) & (~m4) & (~m5)
    y[m0] = x[m0] * 0.25
    y[m1] = 1024.0 + (x[m1] - 4096.0) * 0.5
    y[m2] = 2048.0 + (x[m2] - 6144.0)
    y[m3] = 4096.0 + (x[m3] - 8192.0) * 2.0
    y[m4] = 8192.0 + (x[m4] - 10240.0) * 4.0
    y[m5] = 16384.0 + (x[m5] - 12288.0) * 8.0
    y[m6] = 32768.0 + (x[m6] - 14336.0) * 16.0
    return np.clip(np.rint(y), 0.0, 65535.0).astype(np.uint16)


def get_inv_compand_lut() -> np.ndarray:
    global _INV_COMPAND_LUT_CACHE
    if _INV_COMPAND_LUT_CACHE is None:
        _INV_COMPAND_LUT_CACHE = build_inv_compand_lut()
    return _INV_COMPAND_LUT_CACHE


def build_u16_to_u12_lut(black_in: int, white_in: int) -> np.ndarray:
    """Build 65,536-entry uint16->uint12 scaling LUT mapping (black_in, white_in) -> (128, 4095).

    - For 14-bit RAW16 (black=512, white=16383/16384): exact >> 2 (matching cdng_format.c).
    - For 16-bit RDC6 / linear (black=512, white=65535): exact affine map preserving
      normalized radiance (v12 - 128)/(4095 - 128) == (v16 - black_in)/(white_in - black_in)
      with zero black clipping and zero highlight clipping.
    """
    if black_in == 512 and white_in in (16383, 16384):
        vals = np.arange(65536, dtype=np.uint32) >> 2
        return np.minimum(vals, 4095).astype(np.uint16)
    vals = np.arange(65536, dtype=np.float64)
    span = float(max(1, white_in - black_in))
    scaled = 128.0 + (vals - float(black_in)) * (3967.0 / span)
    return np.clip(np.rint(scaled), 0.0, 4095.0).astype(np.uint16)


def get_u16_to_u12_lut(black_in: int, white_in: int) -> np.ndarray:
    key = (int(black_in), int(white_in))
    lut = _U16_TO_U12_LUT_CACHE.get(key)
    if lut is None:
        lut = build_u16_to_u12_lut(black_in, white_in)
        _U16_TO_U12_LUT_CACHE[key] = lut
    return lut


def fnv1a_64(data: bytes | bytearray | memoryview) -> int:
    """Standard 64-bit FNV-1a checksum matching SRAW_V3_SPEC.md §4.3."""
    h = FNV1A64_OFFSET
    prime = FNV1A64_PRIME
    mask = MASK64
    for b in data:
        h = ((h ^ b) * prime) & mask
    return h


# ---------------------------------------------------------------------------
# Data Structures
# ---------------------------------------------------------------------------

@dataclass
class ClipP1Meta:
    flags: int = 0
    iso: int = 0
    shutter_num: int = 0
    shutter_den: int = 0
    fnumber_x100: int = 0
    focal_mm_x10: int = 0
    ev_x100: int = 0
    wb_kelvin: int = 0
    wb_mode: int = 0
    exp_mode: int = 0
    wb_ab: int = 0
    wb_gm: int = 0
    lens_model: str = ""


@dataclass
class GyroCalib:
    hz: int = 2000
    scale_gyro: float = 65.5
    scale_accel: float = 8192.0
    accel_offset: tuple[float, float, float] = (0.0, 0.0, 0.0)
    dly_us: int = 1056
    ts_res_us: int = 1
    slots_total: int = 0
    samples_total: int = 0
    first_lmb_seq: int = 0
    ring_drops: int = 0


@dataclass
class FrameEntry:
    file_offset: int
    payload_len: int
    gyro_bytes: int
    gyro_slots: int
    flags: int


@dataclass
class SrawMetadata:
    path: Path
    version: int
    mode_key: int
    width: int
    height: int
    active_w: int
    active_h: int
    frame_bytes: int
    num_frames_hdr: int
    raw_fmt: int
    fps_num: int
    fps_den: int
    vfc_us: int
    header_size: int
    frame_hdr_size: int
    cfa: int
    black_level: int
    white_level: int
    bit_depth: int
    color_flags: int
    start_vfc_sync: int
    sync_adjust_frames: int
    tc_packed: int
    bext_time_ref: int
    audio_sr: int
    audio_ch: int
    audio_bits: int
    slot_media: int
    wb_kelvin: int
    make: str
    model: str
    reel_name: str
    wav_name: str
    datetime_str: str
    index_off: int
    used_index: bool
    tail_gyro: bytes
    clip_lens_model: str
    clip_p1: Optional[ClipP1Meta]
    clip_uid: int
    gyro_calib: GyroCalib
    hdr_active_x: Optional[int] = None
    hdr_active_y: Optional[int] = None

    @property
    def is_raw16(self) -> bool:
        return 13 <= self.raw_fmt <= 16

    @property
    def format_label(self) -> str:
        return "RAW16" if self.is_raw16 else "RDC6"

    @property
    def fps(self) -> float:
        return float(self.fps_num) / float(self.fps_den) if self.fps_den > 0 else 59.94


@dataclass
class DiscoveredClip:
    clip_name: str
    parts: list[Path]
    out_dir: Path


@dataclass
class TranscodeResult:
    clip_name: str
    parts: list[Path]
    out_dir: Path
    bits: int
    width: int
    height: int
    active_w: int
    active_h: int
    raw_fmt: int
    frames_written: int
    used_index_parts: list[bool]
    dng_paths: list[Path] = field(default_factory=list)
    wav_path: Optional[Path] = None
    gcsv_path: Optional[Path] = None
    gcsv_samples: int = 0
    gyro_source_used: str = "none"
    gyro_legacy_lseq_shifted: bool = False
    gyro_sidecar_src: Optional[Path] = None
    gyro_first_lmb_seq: int = 0
    elapsed_s: float = 0.0
    total_dng_bytes: int = 0
    hash_mismatches: int = 0
    active_offset: tuple[int, int] = (0, 0)


# ---------------------------------------------------------------------------
# SRAW v3 Header, Index & Frame Header Parsing
# ---------------------------------------------------------------------------

def _read_cstr(buf: bytes) -> str:
    nul = buf.find(b"\x00")
    raw = buf[:nul] if nul >= 0 else buf
    return raw.decode("utf-8", errors="replace").strip()


def sanitize_companion_filename(name: str) -> Optional[str]:
    """Validate that a companion filename from an SRAW header is a single safe basename."""
    trimmed = name.strip()
    if not trimmed:
        return None
    if "/" in trimmed or "\\" in trimmed or ":" in trimmed:
        return None
    if trimmed in (".", ".."):
        return None
    p = Path(trimmed)
    if p.is_absolute() or len(p.parts) != 1 or p.name != trimmed:
        return None
    return trimmed


def parse_sraw(path: str | Path) -> tuple[SrawMetadata, list[FrameEntry]]:
    """Parse an SRAW v3 file using O(1) A7M4INDX or automatic FRM3 crash-recovery scan."""
    p = Path(path)
    file_len = p.stat().st_size
    if file_len < 416:
        raise ValueError(f"{p}: file too small ({file_len} B) to be SRAW v3")

    with p.open("rb") as fp:
        hdr = fp.read(min(file_len, 4096))
        if len(hdr) < 416:
            raise ValueError(f"{p}: short header read ({len(hdr)} B)")

        if hdr[0:8] != SRAW_FILE_MAGIC:
            raise ValueError(f"{p}: invalid SRAW magic {hdr[0:8]!r} (expected {SRAW_FILE_MAGIC!r})")

        version, mode_key, width, height, aw, ah = struct.unpack_from("<6I", hdr, 8)
        if version != 3:
            raise ValueError(f"{p}: unsupported SRAW version {version} (expected 3)")
        if width == 0 or height == 0 or width > 16384 or height > 16384:
            raise ValueError(f"{p}: invalid SRAW dimensions {width}x{height}")

        frame_bytes, num_frames_hdr = struct.unpack_from("<2Q", hdr, 32)
        fmt, fn_fps, fd_fps, vfc_us = struct.unpack_from("<4I", hdr, 48)
        hsz, fhsz, cfa, blk, wht, bd, color_flags, start_vfc_sync = struct.unpack_from("<8I", hdr, 64)
        sync_adjust_frames, tc_packed = struct.unpack_from("<iI", hdr, 96)
        bext_time_ref = struct.unpack_from("<Q", hdr, 104)[0]
        audio_sr, audio_ch, audio_bits, slot_media, wb_kelvin = struct.unpack_from("<IHHII", hdr, 112)

        make = _read_cstr(hdr[128:144]) or "SONY"
        model = _read_cstr(hdr[144:176]) or "ILCE-7M4"
        reel_name = _read_cstr(hdr[176:208])
        wav_name = _read_cstr(hdr[208:240])
        datetime_str = _read_cstr(hdr[240:264])
        index_off = struct.unpack_from("<Q", hdr, 264)[0]

        clip_lens_model = _read_cstr(hdr[272:336])
        p1_flags, p1_iso, p1_ss_n, p1_ss_d = struct.unpack_from("<4I", hdr, 336)
        p1_fn100, p1_fl10, p1_ev100 = struct.unpack_from("<HHh", hdr, 352)
        p1_wb_mode, p1_exp_mode, p1_wb_ab, p1_wb_gm = struct.unpack_from("<BBbb", hdr, 358)
        clip_p1: Optional[ClipP1Meta] = None
        if (p1_flags & P1_FLAG_PRESENT) != 0:
            clip_p1 = ClipP1Meta(
                flags=p1_flags,
                iso=p1_iso,
                shutter_num=p1_ss_n,
                shutter_den=p1_ss_d,
                fnumber_x100=p1_fn100,
                focal_mm_x10=p1_fl10,
                ev_x100=p1_ev100,
                wb_kelvin=wb_kelvin,
                wb_mode=p1_wb_mode,
                exp_mode=p1_exp_mode,
                wb_ab=p1_wb_ab,
                wb_gm=p1_wb_gm,
                lens_model=clip_lens_model,
            )

        clip_uid = struct.unpack_from("<Q", hdr, 364)[0]
        ghz_raw = struct.unpack_from("<I", hdr, 372)[0]
        gscale_raw, ascale_raw, oax, oay, oaz = struct.unpack_from("<5f", hdr, 376)
        gdly_raw, gres_raw = struct.unpack_from("<hH", hdr, 396)
        gslots_total, gsamples_total, first_lmb_seq, ring_drops = struct.unpack_from("<4I", hdr, 400)
        gyro_calib = GyroCalib(
            hz=ghz_raw if ghz_raw > 0 else 2000,
            scale_gyro=gscale_raw if (math.isfinite(gscale_raw) and gscale_raw > 1.0) else 65.5,
            scale_accel=ascale_raw if (math.isfinite(ascale_raw) and ascale_raw > 1.0) else 8192.0,
            accel_offset=(
                oax if math.isfinite(oax) else 0.0,
                oay if math.isfinite(oay) else 0.0,
                oaz if math.isfinite(oaz) else 0.0,
            ),
            dly_us=int(gdly_raw) if ghz_raw > 0 else 1056,
            ts_res_us=max(1, int(gres_raw)),
            slots_total=gslots_total,
            samples_total=gsamples_total,
            first_lmb_seq=first_lmb_seq,
            ring_drops=ring_drops,
        )

        # Optional ACRP extension @ hdr+416 (0x1A0): b"ACRP" + u16 active_x + u16 active_y
        hdr_active_x: Optional[int] = None
        hdr_active_y: Optional[int] = None
        if len(hdr) >= 424 and hdr[416:420] == SRAW_ACRP_MAGIC:
            ax_raw, ay_raw = struct.unpack_from("<HH", hdr, 420)
            hdr_active_x = int(ax_raw)
            hdr_active_y = int(ay_raw)

        raw_aw = min(aw, width) if aw > 0 else width
        raw_ah = min(ah, height) if ah > 0 else height
        active_w = (raw_aw & ~1) if raw_aw >= 2 else max(1, raw_aw)
        active_h = (raw_ah & ~1) if raw_ah >= 2 else max(1, raw_ah)

        if fmt > 0:
            raw_fmt = fmt
        elif frame_bytes >= width * height * 2:
            raw_fmt = 16
        else:
            raw_fmt = 6

        if fn_fps > 0 and fd_fps > 0:
            fps_num, fps_den = fn_fps, fd_fps
        else:
            fps_num, fps_den = 60000, 1001

        black_level = blk if blk > 0 else 512
        white_level = wht if wht > 0 else 65535
        header_size = hsz if 416 <= hsz <= 65536 else 4096
        frame_hdr_size = fhsz if 64 <= fhsz <= 65536 else 64
        bit_depth = bd if bd > 0 else (16 if 13 <= raw_fmt <= 16 else 12)

        entries: list[FrameEntry] = []
        used_index = False
        tail_gyro = b""

        # Fast path: O(1) EOF A7M4INDX table with full FNV-1a64 + span verification
        if header_size <= index_off and index_off + 32 <= file_len:
            fp.seek(index_off)
            ihdr = fp.read(32)
            if len(ihdr) == 32 and ihdr[0:8] == SRAW_INDX_MAGIC:
                iver, count, ent_sz, tail_gbytes, stored_crc = struct.unpack_from("<4IQ", ihdr, 8)
                total_idx_payload = count * ent_sz + tail_gbytes
                if (
                    iver == 1
                    and ent_sz == 16
                    and count > 0
                    and total_idx_payload <= MAX_INDEX_PAYLOAD
                    and index_off + 32 + total_idx_payload <= file_len
                ):
                    idx_blob = fp.read(total_idx_payload)
                    if len(idx_blob) == total_idx_payload and fnv1a_64(idx_blob) == stored_crc:
                        ent_bytes = count * 16
                        parsed: list[FrameEntry] = []
                        valid_all = True
                        for foff, plen, gbytes, gslots, flags in struct.iter_unpack(
                            "<QIHBB", memoryview(idx_blob)[:ent_bytes]
                        ):
                            if (
                                foff < header_size
                                or plen > MAX_FRAME_PAYLOAD
                                or foff + frame_hdr_size + plen + gbytes > file_len
                            ):
                                valid_all = False
                                break
                            parsed.append(
                                FrameEntry(
                                    file_offset=foff,
                                    payload_len=plen,
                                    gyro_bytes=gbytes,
                                    gyro_slots=gslots,
                                    flags=flags,
                                )
                            )
                        if valid_all:
                            entries = parsed
                            used_index = True
                            if tail_gbytes > 0:
                                tail_gyro = bytes(idx_blob[ent_bytes : ent_bytes + tail_gbytes])

        # Fallback path: power-loss / corrupted-index sequential FRM3 scan.
        # v6.62: Harden against stale ghost "FRM3" headers in unzeroed Route B preallocated
        # clusters on reused SSDs by validating strictly monotonic seq (prev_seq + 1) AND
        # payload FNV-1a64 head hash on every scanned frame!
        if not entries:
            off = header_size
            prev_seq: Optional[int] = None
            saw_nonzero_hash = False
            while off + frame_hdr_size <= file_len:
                fp.seek(off)
                fhdr = fp.read(32)
                if len(fhdr) < 32:
                    break
                fmagic, fseq, plen, gbytes, gslots, flags, _ts_ns, stored_hash = struct.unpack(
                    "<IIIHBBQQ", fhdr
                )
                if fmagic != SRAW_FRAME_MAGIC or plen == 0 or plen > MAX_FRAME_PAYLOAD:
                    break
                if prev_seq is not None and fseq != prev_seq + 1:
                    break
                step = frame_hdr_size + plen + gbytes
                if off + step > file_len:
                    break
                if stored_hash != 0:
                    if frame_hdr_size != 32:
                        fp.seek(off + frame_hdr_size)
                    head_len = min(plen, 4096)
                    head_bytes = fp.read(head_len)
                    if len(head_bytes) < head_len or fnv1a_64(head_bytes) != stored_hash:
                        break
                    saw_nonzero_hash = True
                elif saw_nonzero_hash:
                    break
                entries.append(
                    FrameEntry(
                        file_offset=off,
                        payload_len=plen,
                        gyro_bytes=gbytes,
                        gyro_slots=gslots,
                        flags=flags,
                    )
                )
                prev_seq = fseq
                off += step

    if not entries:
        raise ValueError(f"{p}: no valid SRAW v3 FRM3 frames found")

    meta = SrawMetadata(
        path=p,
        version=version,
        mode_key=mode_key,
        width=width,
        height=height,
        active_w=active_w,
        active_h=active_h,
        frame_bytes=frame_bytes,
        num_frames_hdr=num_frames_hdr,
        raw_fmt=raw_fmt,
        fps_num=fps_num,
        fps_den=fps_den,
        vfc_us=vfc_us,
        header_size=header_size,
        frame_hdr_size=frame_hdr_size,
        cfa=cfa,
        black_level=black_level,
        white_level=white_level,
        bit_depth=bit_depth,
        color_flags=color_flags,
        start_vfc_sync=start_vfc_sync,
        sync_adjust_frames=sync_adjust_frames,
        tc_packed=tc_packed,
        bext_time_ref=bext_time_ref,
        audio_sr=audio_sr,
        audio_ch=audio_ch,
        audio_bits=audio_bits,
        slot_media=slot_media,
        wb_kelvin=wb_kelvin,
        make=make,
        model=model,
        reel_name=reel_name,
        wav_name=wav_name,
        datetime_str=datetime_str,
        index_off=index_off,
        used_index=used_index,
        tail_gyro=tail_gyro,
        clip_lens_model=clip_lens_model,
        clip_p1=clip_p1,
        clip_uid=clip_uid,
        gyro_calib=gyro_calib,
        hdr_active_x=hdr_active_x,
        hdr_active_y=hdr_active_y,
    )
    return meta, entries


def resolve_active_offset(
    meta: SrawMetadata,
    explicit_offset: Optional[tuple[int, int]] = None,
) -> tuple[int, int]:
    """Resolve Bayer crop origin `(active_x, active_y)` for an SRAW v3 clip.

    Priority:
      1. Explicit `--active-offset X,Y` (including `(0, 0)`) always overrides auto-detection.
      2. Optional `ACRP` extension at `hdr+416..423` when even and within sensor bounds.
      3. Standard A7M4 optical-black offset inferred from `mode_key` when
         `active_w < width or active_h < height` and within sensor bounds.
      4. Fallback `(0, 0)`.
    """
    if explicit_offset is not None:
        return int(explicit_offset[0]), int(explicit_offset[1])

    if meta.hdr_active_x is not None and meta.hdr_active_y is not None:
        ax, ay = meta.hdr_active_x, meta.hdr_active_y
        if (
            ax >= 0
            and ay >= 0
            and (ax & 1) == 0
            and (ay & 1) == 0
            and ax + meta.active_w <= meta.width
            and ay + meta.active_h <= meta.height
        ):
            return ax, ay

    if meta.active_w < meta.width or meta.active_h < meta.height:
        inferred = MODE_ACTIVE_OFFSET.get(meta.mode_key)
        if inferred is not None:
            ax, ay = inferred
            if (
                (ax & 1) == 0
                and (ay & 1) == 0
                and ax + meta.active_w <= meta.width
                and ay + meta.active_h <= meta.height
            ):
                return ax, ay

    return 0, 0


def parse_frame_p1(
    frame_hdr: bytes,
    clip_lens_model: str,
    fallback: Optional[ClipP1Meta],
) -> tuple[int, int, Optional[ClipP1Meta]]:
    """Extract (ts_ns, hash64, per-frame ClipP1Meta) from a 64-byte FRM3 header."""
    if len(frame_hdr) < 64:
        return 0, 0, fallback
    ts_ns, hash64 = struct.unpack_from("<QQ", frame_hdr, 16)
    f_flags = struct.unpack_from("<I", frame_hdr, 56)[0]
    if (f_flags & P1_FLAG_PRESENT) == 0:
        return ts_ns, hash64, fallback
    iso, ss_n, ss_d = struct.unpack_from("<3I", frame_hdr, 32)
    fn100, fl10, ev100, wbk = struct.unpack_from("<HHhH", frame_hdr, 44)
    wb_ab, wb_gm, wb_mode, exp_mode = struct.unpack_from("<bbBB", frame_hdr, 52)
    p1 = ClipP1Meta(
        flags=f_flags,
        iso=iso,
        shutter_num=ss_n,
        shutter_den=ss_d,
        fnumber_x100=fn100,
        focal_mm_x10=fl10,
        ev_x100=ev100,
        wb_kelvin=int(wbk),
        wb_mode=wb_mode,
        exp_mode=exp_mode,
        wb_ab=wb_ab,
        wb_gm=wb_gm,
        lens_model=clip_lens_model,
    )
    return ts_ns, hash64, p1


# ---------------------------------------------------------------------------
# Vectorized RDC6 & RAW16 Decoders + 12-bit Packer
# ---------------------------------------------------------------------------

def _validate_crop(
    width: int,
    height: int,
    active_w: int,
    active_h: int,
    active_x: int,
    active_y: int,
) -> None:
    if (active_x & 1) or (active_y & 1) or (active_w & 1) or (active_h & 1):
        raise ValueError(
            f"Crop origin ({active_x},{active_y}) and active size ({active_w}x{active_h}) "
            "must all be even to preserve RGGB Bayer parity"
        )
    if active_x < 0 or active_y < 0 or active_w < 2 or active_h < 2:
        raise ValueError(
            f"Invalid active window: origin=({active_x},{active_y}), size={active_w}x{active_h}"
        )
    if active_x + active_w > width or active_y + active_h > height:
        raise ValueError(
            f"Active window ({active_x},{active_y})+{active_w}x{active_h} "
            f"exceeds coded sensor canvas {width}x{height}"
        )


def decode_rdc6_frame(
    payload: bytes | bytearray | memoryview,
    width: int,
    height: int,
    active_w: Optional[int] = None,
    active_h: Optional[int] = None,
    active_x: int = 0,
    active_y: int = 0,
    lut: Optional[np.ndarray] = None,
    strip_rows_half: int = 64,
) -> np.ndarray:
    """Bit-exact vectorized NumPy decoder for Sony RDC6 (`raw_fmt == 6`) 128 B tile frames.

    Returns an `(active_h, active_w)` `uint16` linear RGGB Bayer array.
    Passing a pre-composed 32,769-entry `lut` allows single-pass RDC6 -> 12-bit decoding.
    """
    if width <= 0 or height <= 0 or (width % 64) != 0 or (height % 2) != 0:
        raise ValueError(f"RDC6 geometry must satisfy W%64==0 and H%2==0, got {width}x{height}")
    expected = width * height
    if len(payload) < expected:
        raise ValueError(f"RDC6 payload truncated: {len(payload)} < {expected}")

    aw = width if active_w is None else active_w
    ah = height if active_h is None else active_h
    _validate_crop(width, height, aw, ah, active_x, active_y)

    if lut is None:
        lut = get_inv_compand_lut()

    rows_half = height // 2
    cols_tile = width // 64
    rh0 = active_y // 2
    rh1 = (active_y + ah) // 2
    ct0 = active_x // 64
    ct1 = (active_x + aw + 63) // 64
    cols_active = ct1 - ct0
    ax_local = active_x - ct0 * 64

    tiles = np.frombuffer(payload, dtype=np.uint8, count=expected).reshape(
        rows_half, cols_tile, 8, 2, 8
    )
    out = np.empty((ah, aw), dtype=np.uint16)
    k_idx = np.arange(32, dtype=np.int32)[None, :]
    step_rh = max(1, int(strip_rows_half))

    for rh_s in range(rh0, rh1, step_rh):
        rh_e = min(rh_s + step_rh, rh1)
        n_rh = rh_e - rh_s

        # De-interleave 8 pairs of 8 B words -> (N, 64) uint8 [half0, half1]
        halves = np.ascontiguousarray(
            tiles[rh_s:rh_e, ct0:ct1].transpose(0, 1, 3, 2, 4)
        ).reshape(-1, 64)
        n = halves.shape[0]
        w0 = halves.view("<u8")[:, 0]
        rows = np.arange(n, dtype=np.intp)[:, None]

        # Channel B (Green, 8-bit unsigned deltas)
        b_step = ((w0 >> np.uint64(59)) & np.uint64(0xF)).astype(np.int32)
        b_b14_x2 = (((w0 >> np.uint64(45)) & np.uint64(0x3FFF)) << np.uint64(1)).astype(np.int32)
        b_imin = ((w0 >> np.uint64(40)) & np.uint64(31)).astype(np.int32)
        b_scale = SCALE14_X2[b_step]

        vb = np.zeros((n, 32), dtype=np.int32)
        vb[:, :31] = halves[:, IDX_B]
        b_imin_col = b_imin[:, None]
        src_b = np.where(k_idx < b_imin_col, k_idx, np.where(k_idx == b_imin_col, 31, k_idx - 1))
        x2_b = np.minimum(32768, b_b14_x2[:, None] + vb[rows, src_b] * b_scale[:, None])
        b_out = lut[x2_b].reshape(n_rh, cols_active, 2, 32)

        # Channel A (Red/Blue, 7-bit unsigned deltas packed in 29 B buffer)
        a_step = ((w0 >> np.uint64(28)) & np.uint64(0xF)).astype(np.int32)
        a_b14_x2 = (((w0 >> np.uint64(14)) & np.uint64(0x3FFF)) << np.uint64(1)).astype(np.int32)
        a_imin = ((w0 >> np.uint64(9)) & np.uint64(31)).astype(np.int32)
        a_scale = SCALE14_X2[a_step]

        buf29 = np.zeros((n, 29), dtype=np.uint16)
        buf29[:, 0] = halves[:, 1] & 1
        buf29[:, 1] = halves[:, 0]
        buf29[:, 2:28] = halves[:, IDX_A]

        va = np.zeros((n, 32), dtype=np.int32)
        for grp in range(4):
            o = grp * 7
            base = grp * 8
            g0 = buf29[:, o]
            g1 = buf29[:, o + 1]
            g2 = buf29[:, o + 2]
            g3 = buf29[:, o + 3]
            g4 = buf29[:, o + 4]
            g5 = buf29[:, o + 5]
            g6 = buf29[:, o + 6]
            g7 = buf29[:, o + 7]
            va[:, base + 0] = ((g0 << 6) | (g1 >> 2)) & 0x7F
            va[:, base + 1] = ((g1 << 5) | (g2 >> 3)) & 0x7F
            va[:, base + 2] = ((g2 << 4) | (g3 >> 4)) & 0x7F
            va[:, base + 3] = ((g3 << 3) | (g4 >> 5)) & 0x7F
            va[:, base + 4] = ((g4 << 2) | (g5 >> 6)) & 0x7F
            va[:, base + 5] = ((g5 << 1) | (g6 >> 7)) & 0x7F
            va[:, base + 6] = g6 & 0x7F
            va[:, base + 7] = (g7 >> 1) & 0x7F
        va[:, 31] = 0

        a_imin_col = a_imin[:, None]
        src_a = np.where(k_idx < a_imin_col, k_idx, np.where(k_idx == a_imin_col, 31, k_idx - 1))
        x2_a = np.minimum(32768, a_b14_x2[:, None] + va[rows, src_a] * a_scale[:, None])
        a_out = lut[x2_a].reshape(n_rh, cols_active, 2, 32)

        strip_img = np.empty((n_rh, 2, cols_active, 32, 2), dtype=np.uint16)
        strip_img[:, 0, :, :, 0] = a_out[:, :, 0, :]  # Even row: R
        strip_img[:, 0, :, :, 1] = b_out[:, :, 0, :]  # Even row: Gr
        strip_img[:, 1, :, :, 0] = b_out[:, :, 1, :]  # Odd row:  Gb
        strip_img[:, 1, :, :, 1] = a_out[:, :, 1, :]  # Odd row:  B

        y0 = (rh_s - rh0) * 2
        y1 = (rh_e - rh0) * 2
        out[y0:y1, :] = strip_img.reshape(n_rh * 2, cols_active * 64)[
            :, ax_local : ax_local + aw
        ]

    return out


def decode_raw16_frame(
    payload: bytes | bytearray | memoryview,
    width: int,
    height: int,
    active_w: Optional[int] = None,
    active_h: Optional[int] = None,
    active_x: int = 0,
    active_y: int = 0,
) -> np.ndarray:
    """Decode Sony RAW16 (`raw_fmt in 13..16`) 2x2 RGGB B2R interleaved payload -> `(ah, aw)` uint16."""
    if width <= 0 or height <= 0 or (width & 1) or (height & 1):
        raise ValueError(f"RAW16 geometry must be even, got {width}x{height}")
    expected = width * height * 2
    if len(payload) < expected:
        raise ValueError(f"RAW16 payload truncated: {len(payload)} < {expected}")

    aw = width if active_w is None else active_w
    ah = height if active_h is None else active_h
    _validate_crop(width, height, aw, ah, active_x, active_y)

    b2r = np.frombuffer(payload, dtype="<u2", count=width * height).reshape(
        height // 2, width // 2, 4
    )
    sub = b2r[
        active_y // 2 : (active_y + ah) // 2,
        active_x // 2 : (active_x + aw) // 2,
        :,
    ]
    out = np.empty((ah, aw), dtype=np.uint16)
    out[0::2, 0::2] = sub[:, :, 0]  # R
    out[0::2, 1::2] = sub[:, :, 1]  # Gr
    out[1::2, 0::2] = sub[:, :, 2]  # Gb
    out[1::2, 1::2] = sub[:, :, 3]  # B
    return out


def pack_u12_msb_first(img12: np.ndarray) -> bytes:
    """Pack `(H, W)` uint16 Bayer array (values 0..4095, W even) to CinemaDNG 1.4 12-bit MSB-first bytes."""
    h, w = img12.shape
    if (w & 1) != 0:
        raise ValueError(f"12-bit packing requires even width, got {w}")
    clamped = np.minimum(img12, np.uint16(4095)).reshape(h, w // 2, 2)
    p0 = clamped[:, :, 0]
    p1 = clamped[:, :, 1]
    packed = np.empty((h, w // 2, 3), dtype=np.uint8)
    packed[:, :, 0] = (p0 >> 4).astype(np.uint8)
    packed[:, :, 1] = (((p0 & 0x0F) << 4) | (p1 >> 8)).astype(np.uint8)
    packed[:, :, 2] = (p1 & 0xFF).astype(np.uint8)
    return packed.tobytes()


# ---------------------------------------------------------------------------
# SMPTE 12M / ST 12-2 / ST 12-3 TimeCode & CinemaDNG 1.4 Header Builder
# ---------------------------------------------------------------------------

def _to_bcd(v: int) -> int:
    return ((v // 10) << 4) | (v % 10)


def _from_bcd(b: int) -> int:
    hi = (b >> 4) & 0xF
    lo = b & 0xF
    if hi > 9 or lo > 9:
        return 0
    return hi * 10 + lo


def encode_smpte_timecode_bytes(
    frame_idx: int,
    fps_num: int,
    fps_den: int,
    start_tc_packed: int = 0,
) -> bytes:
    """Encode 8-byte CinemaDNG 1.4 TimeCodes tag (0xC763) per SMPTE 12M / ST 12-2 / ST 12-3.

    - Supports `start_tc_packed` in unified SMPTE 12M / ST 12-2 BCD `HH:MM:SS:FF` (matching
      `cdng_ap_bridge.c::cdng_sraw_pack_bcd_tc` and CinemaDNG `0xC763` bytes `[0..3]`):
      * Byte 0 bits `5:0` (`0x3F`): `FF` BCD (`00..29`); bit 6 (`0x40`): Drop-Frame flag.
      * Byte 3 bits `5:0` (`0x3F`): `HH` BCD (`00..23`); bit 7 (`0x80`, bit 31 of `u32`):
        SMPTE ST 12-2 odd-frame field-phase bit when `in_tb > 30` (`50p/60p/100p/120p`).
    - On output, when `in_tb > 30`, encodes half-rate `ff = f_in_sec >> 1` (`0..24` or `0..29`)
      plus ST 12-2 field-phase bit 7 (`0x80`) in the hours byte so DaVinci Resolve never
      rejects BCD frame counts >= 30 and 59.94p Drop-Frame (`0x40`) is preserved cleanly.
    - For `>= 100p`, applies SMPTE ST 12-3 half-timebase stepping (`in_tb = fps_int // 2`).
    """
    fps_int = max(1, int(round(float(fps_num) / float(max(1, fps_den)))))
    df_flag = 0x40 if (start_tc_packed & 0x40) != 0 else 0

    if fps_int >= 100:
        in_tb = fps_int // 2
        step = frame_idx // 2
    else:
        in_tb = fps_int
        step = frame_idx

    is_df = df_flag != 0 and in_tb in (30, 60)
    if is_df:
        is_60 = in_tb == 60
        day_frames = (24 * 215784) if is_60 else (24 * 107892)
        base_total = 0
        if start_tc_packed != 0:
            hh0 = min(23, _from_bcd((start_tc_packed >> 24) & 0x3F))
            mm0 = min(59, _from_bcd((start_tc_packed >> 16) & 0x7F))
            ss0 = min(59, _from_bcd((start_tc_packed >> 8) & 0x7F))
            f30_0 = min(29, _from_bcd(start_tc_packed & 0x3F))
            hs0 = 1 if (is_60 and ((start_tc_packed >> 31) & 1) != 0) else 0
            if (mm0 % 10) != 0 and ss0 == 0 and f30_0 < 2:
                f30_0 = 2
                hs0 = 0
            total_min0 = hh0 * 60 + mm0
            dropped0 = 2 * (total_min0 - (total_min0 // 10))
            f30_day0 = (hh0 * 3600 + mm0 * 60 + ss0) * 30 + f30_0 - dropped0
            base_total = ((f30_day0 << 1) | hs0) if is_60 else f30_day0
        f_day = (base_total + step) % day_frames
        f30_out = (f_day >> 1) if is_60 else f_day
        fld_bit = 0x80 if (is_60 and (f_day & 1) != 0) else 0x00
        d10 = f30_out // 17982
        m10 = f30_out % 17982
        adj = f30_out + 18 * d10 + (2 * ((m10 - 2) // 1798) if m10 >= 2 else 0)
        ff = adj % 30
        adj //= 30
        ss = adj % 60
        adj //= 60
        mm = adj % 60
        hh = (adj // 60) % 24
    else:
        base_total = 0
        if start_tc_packed != 0:
            hh0 = min(23, _from_bcd((start_tc_packed >> 24) & 0x3F))
            mm0 = min(59, _from_bcd((start_tc_packed >> 16) & 0x7F))
            ss0 = min(59, _from_bcd((start_tc_packed >> 8) & 0x7F))
            ff_raw = _from_bcd(start_tc_packed & 0x3F)
            if in_tb > 30:
                fld0 = 1 if ((start_tc_packed >> 31) & 1) != 0 else 0
                ff0 = min(in_tb - 1, (ff_raw << 1) | fld0)
            else:
                ff0 = min(in_tb - 1, ff_raw)
            base_total = (hh0 * 3600 + mm0 * 60 + ss0) * in_tb + ff0

        total = base_total + step
        f_in_sec = total % in_tb
        total_sec = total // in_tb
        ss = total_sec % 60
        total_min = total_sec // 60
        mm = total_min % 60
        hh = (total_min // 60) % 24

        if in_tb > 30:
            ff = f_in_sec >> 1
            fld_bit = 0x80 if (f_in_sec & 1) != 0 else 0x00
        else:
            ff = f_in_sec
            fld_bit = 0x00

    return bytes(
        [
            _to_bcd(ff) | df_flag,
            _to_bcd(ss),
            _to_bcd(mm),
            _to_bcd(hh) | fld_bit,
            0,
            0,
            0,
            0,
        ]
    )


def _format_exif_datetime(datetime_str: str, delta_sec: int = 0) -> Optional[str]:
    s = datetime_str.strip()
    if not s:
        return None
    norm = s[:10].replace("-", ":") + s[10:19]
    if delta_sec > 0 and len(norm) == 19:
        try:
            dt = datetime.strptime(norm, "%Y:%m:%d %H:%M:%S")
            return (dt + timedelta(seconds=delta_sec)).strftime("%Y:%m:%d %H:%M:%S")
        except ValueError:
            pass
    return norm


def _pack_ifd(
    entries: list[tuple[int, int, int, bytes]],
    base_off: int,
    data_start: int,
) -> tuple[bytes, bytes, int]:
    """Pack a strictly tag-sorted TIFF IFD and 4-byte-aligned out-of-line value pool."""
    entries_sorted = sorted(entries, key=lambda item: item[0])
    for i in range(1, len(entries_sorted)):
        if entries_sorted[i][0] <= entries_sorted[i - 1][0]:
            raise ValueError(f"Duplicate TIFF tag 0x{entries_sorted[i][0]:04X}")

    ifd_parts = [struct.pack("<H", len(entries_sorted))]
    extra_parts: list[bytes] = []
    cur_data = (data_start + 3) & ~3
    extra_pad = cur_data - data_start
    if extra_pad:
        extra_parts.append(b"\x00" * extra_pad)

    for tag, typ, cnt, val in entries_sorted:
        if len(val) <= 4:
            inline = val + b"\x00" * (4 - len(val))
            ifd_parts.append(struct.pack("<HHI", tag, typ, cnt) + inline)
        else:
            pad = (-cur_data) & 3
            if pad:
                extra_parts.append(b"\x00" * pad)
                cur_data += pad
            off = cur_data
            extra_parts.append(val)
            cur_data += len(val)
            ifd_parts.append(struct.pack("<HHII", tag, typ, cnt, off))

    ifd_parts.append(struct.pack("<I", 0))
    return b"".join(ifd_parts), b"".join(extra_parts), cur_data


def build_dng_header(
    *,
    width: int,
    height: int,
    bits: int,
    strip_bytes: int,
    black_level: int,
    white_level: int,
    baseline_exp_x100: int,
    fps_num: int,
    fps_den: int,
    frame_idx: int,
    start_tc_packed: int,
    make: str,
    model: str,
    reel_name: str,
    datetime_exif: Optional[str],
    p1: Optional[ClipP1Meta],
    lens_model: str,
) -> bytes:
    """Build a strict 4096-byte CinemaDNG 1.4 header (IFD0 [8..640) + ExifIFD [640..1024) + pool)."""
    if bits not in (12, 16):
        raise ValueError(f"Unsupported DNG bit depth: {bits}")

    def _ascii(s: str) -> bytes:
        return s.encode("ascii", errors="replace") + b"\x00"

    def _u_rat(pairs: Sequence[tuple[int, int]]) -> bytes:
        return b"".join(struct.pack("<II", n, d) for n, d in pairs)

    def _s_rat(pairs: Sequence[tuple[int, int]]) -> bytes:
        return b"".join(struct.pack("<ii", n, d) for n, d in pairs)

    # Build ExifIFD entries
    exif_entries: list[tuple[int, int, int, bytes]] = [
        (0x9000, TIFF_UNDEFINED, 4, b"0232"),
    ]
    if p1 is not None:
        if (p1.flags & P1_FLAG_SHUTTER_VALID) and p1.shutter_num > 0 and p1.shutter_den > 0:
            exif_entries.append((0x829A, TIFF_RATIONAL, 1, _u_rat([(p1.shutter_num, p1.shutter_den)])))
        if (p1.flags & P1_FLAG_FNUM_VALID) and p1.fnumber_x100 > 0:
            exif_entries.append((0x829D, TIFF_RATIONAL, 1, _u_rat([(p1.fnumber_x100, 100)])))
        if (p1.flags & P1_FLAG_ISO_VALID) and p1.iso > 0:
            exif_entries.append((0x8827, TIFF_SHORT, 1, struct.pack("<H", min(65535, p1.iso))))
            exif_entries.append((0x8830, TIFF_SHORT, 1, struct.pack("<H", 2)))
            exif_entries.append((0x8832, TIFF_LONG, 1, struct.pack("<I", p1.iso)))
        if p1.flags & P1_FLAG_EV_VALID:
            exif_entries.append((0x9204, TIFF_SRATIONAL, 1, _s_rat([(p1.ev_x100, 100)])))
        if (p1.flags & P1_FLAG_FOCAL_VALID) and p1.focal_mm_x10 > 0:
            exif_entries.append((0x920A, TIFF_RATIONAL, 1, _u_rat([(p1.focal_mm_x10, 10)])))
        if p1.flags & P1_FLAG_WB_VALID:
            wb_val = 0 if p1.wb_mode == 0 else 1
            exif_entries.append((0xA403, TIFF_SHORT, 1, struct.pack("<H", wb_val)))
    if datetime_exif:
        dt_b = _ascii(datetime_exif)
        exif_entries.append((0x9003, TIFF_ASCII, len(dt_b), dt_b))
        exif_entries.append((0x9004, TIFF_ASCII, len(dt_b), dt_b))
    eff_lens = (p1.lens_model if (p1 is not None and p1.lens_model) else lens_model).strip()
    if eff_lens:
        lb = _ascii(eff_lens)
        exif_entries.append((0xA434, TIFF_ASCII, len(lb), lb))

    # Build IFD0 entries (CinemaDNG 1.4 / TIFF-EP)
    make_b = _ascii(make or "SONY")
    model_b = _ascii(model or "ILCE-7M4")
    soft_b = _ascii("ILCE-7M4 SRAW-to-CDNG")
    uniq_b = _ascii("Sony ILCE-7M4")
    reel_b = _ascii(reel_name or "A001_CDNG")
    tc_bytes = encode_smpte_timecode_bytes(frame_idx, fps_num, fps_den, start_tc_packed)

    exif_ifd_off = 640
    pool_start = 1024

    ifd0_entries: list[tuple[int, int, int, bytes]] = [
        (0x00FE, TIFF_LONG, 1, struct.pack("<I", 0)),
        (0x0100, TIFF_LONG, 1, struct.pack("<I", width)),
        (0x0101, TIFF_LONG, 1, struct.pack("<I", height)),
        (0x0102, TIFF_SHORT, 1, struct.pack("<H", bits)),
        (0x0103, TIFF_SHORT, 1, struct.pack("<H", 1)),
        (0x0106, TIFF_SHORT, 1, struct.pack("<H", 32803)),
        (0x010F, TIFF_ASCII, len(make_b), make_b),
        (0x0110, TIFF_ASCII, len(model_b), model_b),
        (0x0111, TIFF_LONG, 1, struct.pack("<I", FIXED_DNG_HEADER_BYTES)),
        (0x0112, TIFF_SHORT, 1, struct.pack("<H", 1)),
        (0x0115, TIFF_SHORT, 1, struct.pack("<H", 1)),
        (0x0116, TIFF_LONG, 1, struct.pack("<I", height)),
        (0x0117, TIFF_LONG, 1, struct.pack("<I", strip_bytes)),
        (0x011A, TIFF_RATIONAL, 1, _u_rat([(72, 1)])),
        (0x011B, TIFF_RATIONAL, 1, _u_rat([(72, 1)])),
        (0x011C, TIFF_SHORT, 1, struct.pack("<H", 1)),
        (0x0128, TIFF_SHORT, 1, struct.pack("<H", 2)),
        (0x0131, TIFF_ASCII, len(soft_b), soft_b),
        (0x828D, TIFF_SHORT, 2, struct.pack("<HH", 2, 2)),
        (0x828E, TIFF_BYTE, 4, bytes([0, 1, 1, 2])),
        (0x8769, TIFF_LONG, 1, struct.pack("<I", exif_ifd_off)),
        (0x9216, TIFF_BYTE, 4, bytes([1, 0, 0, 0])),
        (0xC612, TIFF_BYTE, 4, bytes([1, 4, 0, 0])),
        (0xC613, TIFF_BYTE, 4, bytes([1, 4, 0, 0])),
        (0xC614, TIFF_ASCII, len(uniq_b), uniq_b),
        (0xC616, TIFF_BYTE, 3, bytes([0, 1, 2])),
        (0xC617, TIFF_SHORT, 1, struct.pack("<H", 1)),
        (0xC619, TIFF_SHORT, 2, struct.pack("<HH", 2, 2)),
        (0xC61A, TIFF_LONG, 4, struct.pack("<4I", black_level, black_level, black_level, black_level)),
        (0xC61D, TIFF_LONG, 1, struct.pack("<I", white_level)),
        (0xC61E, TIFF_RATIONAL, 2, _u_rat([(1, 1), (1, 1)])),
        (0xC61F, TIFF_RATIONAL, 2, _u_rat([(0, 1), (0, 1)])),
        (0xC620, TIFF_RATIONAL, 2, _u_rat([(width, 1), (height, 1)])),
        (0xC621, TIFF_SRATIONAL, 9, _s_rat([(v, 10000) for v in CM1_ILCE7M4_STDA])),
        (0xC622, TIFF_SRATIONAL, 9, _s_rat([(v, 10000) for v in CM2_ILCE7M4_D65])),
        (0xC628, TIFF_RATIONAL, 3, _u_rat(AS_SHOT_NEUTRAL)),
        (0xC62A, TIFF_SRATIONAL, 1, _s_rat([(baseline_exp_x100, 100)])),
        (0xC62B, TIFF_RATIONAL, 1, _u_rat([(100, 100)])),
        (0xC62C, TIFF_RATIONAL, 1, _u_rat([(100, 100)])),
        (0xC65A, TIFF_SHORT, 1, struct.pack("<H", 17)),  # Standard Light A
        (0xC65B, TIFF_SHORT, 1, struct.pack("<H", 21)),  # D65
        (0xC714, TIFF_SRATIONAL, 9, _s_rat([(v, 10000) for v in FM1_ILCE7M4_STDA])),
        (0xC715, TIFF_SRATIONAL, 9, _s_rat([(v, 10000) for v in FM2_ILCE7M4_D65])),
        (0xC763, TIFF_BYTE, 8, tc_bytes),
        (0xC764, TIFF_SRATIONAL, 1, _s_rat([(fps_num, fps_den)])),
        (0xC789, TIFF_ASCII, len(reel_b), reel_b),
    ]
    if datetime_exif:
        dt_b = _ascii(datetime_exif)
        ifd0_entries.append((0x0132, TIFF_ASCII, len(dt_b), dt_b))

    ifd0_bytes, extra0, pool_after_0 = _pack_ifd(ifd0_entries, 8, pool_start)
    if 8 + len(ifd0_bytes) > exif_ifd_off:
        raise ValueError(f"IFD0 overflow ({8 + len(ifd0_bytes)} > {exif_ifd_off})")

    exif_bytes, extra_ex, pool_end = _pack_ifd(exif_entries, exif_ifd_off, pool_after_0)
    if exif_ifd_off + len(exif_bytes) > pool_start:
        raise ValueError(f"ExifIFD overflow ({exif_ifd_off + len(exif_bytes)} > {pool_start})")
    if pool_end > FIXED_DNG_HEADER_BYTES:
        raise ValueError(f"DNG header data pool overflow ({pool_end} > {FIXED_DNG_HEADER_BYTES})")

    hdr = bytearray(FIXED_DNG_HEADER_BYTES)
    hdr[0:8] = b"II" + struct.pack("<HI", 42, 8)
    hdr[8 : 8 + len(ifd0_bytes)] = ifd0_bytes
    hdr[exif_ifd_off : exif_ifd_off + len(exif_bytes)] = exif_bytes
    hdr[pool_start : pool_start + len(extra0)] = extra0
    hdr[pool_after_0 : pool_after_0 + len(extra_ex)] = extra_ex
    return bytes(hdr)


# ---------------------------------------------------------------------------
# Inline FRM3 + Tail Gyro -> Gyroflow v1.3 `.gcsv` Extraction
# ---------------------------------------------------------------------------

def infer_readout_ms(meta: SrawMetadata) -> float:
    if meta.mode_key in MODE_READOUT_MS:
        if meta.mode_key in (0x0880, 0x08C0) and meta.active_h >= 4400:
            return 31.70  # 7K 3:2 Open Gate full-height readout
        return MODE_READOUT_MS[meta.mode_key]
    if meta.active_w <= 2400:
        return 9.29
    if meta.active_w <= 3600:
        return 11.85
    if meta.active_w <= 4800:
        return 13.42
    if meta.active_w <= 6000:
        return 16.20
    return 31.70 if meta.active_h >= 4400 else 26.80


def _format_f64_2(v: float) -> str:
    r = round(v * 100.0) / 100.0
    if r == 0.0:
        r = 0.0
    s = f"{r:.2f}"
    if s.endswith("0") and not s.endswith(".0"):
        s = s[:-1]
    return s


class InlineGyroResult(tuple):
    """Result of inline LMB gyro extraction.

    Unpacks as `(gcsv_text, parsed_slots, sample_count)` for backward compatibility,
    and also exposes `.gcsv_text`, `.parsed_slots`, `.sample_count`,
    `.legacy_lseq_shifted`, and `.first_lmb_seq`.
    """

    gcsv_text: str
    parsed_slots: int
    sample_count: int
    legacy_lseq_shifted: bool
    first_lmb_seq: int

    def __new__(
        cls,
        gcsv_text: str,
        parsed_slots: int,
        sample_count: int,
        *,
        legacy_lseq_shifted: bool = False,
        first_lmb_seq: int = 0,
    ) -> "InlineGyroResult":
        obj = super().__new__(cls, (gcsv_text, parsed_slots, sample_count))
        obj.gcsv_text = gcsv_text
        obj.parsed_slots = parsed_slots
        obj.sample_count = sample_count
        obj.legacy_lseq_shifted = legacy_lseq_shifted
        obj.first_lmb_seq = first_lmb_seq
        return obj


@dataclass
class _ParsedGyroSlot:
    lseq: int
    fms_x1000: int
    gbx: int
    gby: int
    gbz: int
    vsub: int
    scnt: int
    vidx: int
    samples_raw: bytes


def detect_legacy_lseq_shift(lseqs: Sequence[int], first_lmb_seq: int = 0) -> bool:
    """Detect legacy v6.58 inline gyro `lseq` written as raw CP Mlog `vfc` (`counter24 << 8`).

    In v6.58 `.SRAW` files, AP wrote raw 32-bit CP Mlog `vfc` (24-bit slot counter stored in
    bits `[31:8]`, low byte always `0x00`) without `>> 8`, producing `delta = 256` per 20 ms
    slot (`+5.10 s` fake gaps). v6.59+ writes `vfc >> 8` (`delta = 1..8`).

    Rules (zero false positives on v6.59+ including sequences starting at 256):
      - Multi-slot (`>= 2` slots with non-zero consecutive 32-bit unsigned deltas):
        returns True iff >= 90% of non-zero deltas satisfy `(delta & 0xFF) == 0` and
        `256 <= delta < 0x80000000`, >= 90% of slot `lseq` values have `(lseq & 0xFF) == 0`,
        and the median positive delta is >= 256.
      - Single-slot (or all-identical `lseq`): conservative check returning True only when
        `lseq != 0`, `(lseq & 0xFF) == 0`, and either `lseq > 0x00FFFFFF` (impossible for a
        24-bit shifted counter) or (`lseq >= 0x00010000` and `first_lmb_seq == lseq`).
    """
    if not lseqs:
        return False

    if len(lseqs) >= 2:
        deltas = [((int(lseqs[i]) - int(lseqs[i - 1])) & 0xFFFFFFFF) for i in range(1, len(lseqs))]
        nz_deltas = [d for d in deltas if d != 0]
        if nz_deltas:
            aligned = [d for d in nz_deltas if (d & 0xFF) == 0 and 256 <= d < 0x80000000]
            low_zero = sum(1 for s in lseqs if (int(s) & 0xFF) == 0)
            if (
                len(aligned) * 10 >= len(nz_deltas) * 9
                and low_zero * 10 >= len(lseqs) * 9
            ):
                pos_deltas = sorted(d for d in nz_deltas if d < 0x80000000)
                if pos_deltas and pos_deltas[len(pos_deltas) // 2] >= 256:
                    return True
            return False

    # Single-slot or all-identical lseq: only normalize when clearly a shifted raw vfc
    lseq0 = int(lseqs[0]) & 0xFFFFFFFF
    if lseq0 != 0 and (lseq0 & 0xFF) == 0:
        if lseq0 > 0x00FFFFFF:
            return True
        if lseq0 >= 0x00010000 and (int(first_lmb_seq) & 0xFFFFFFFF) == lseq0:
            return True
    return False


def normalize_legacy_lseq(
    lseqs: Sequence[int],
    first_lmb_seq: int = 0,
) -> tuple[list[int], int, bool]:
    """Normalize inline LMB `lseq` values and header `first_lmb_seq` if legacy `<< 8` is detected.

    Returns `(normalized_lseqs, normalized_first_lmb_seq, shifted)`.
    """
    shifted = detect_legacy_lseq_shift(lseqs, first_lmb_seq=first_lmb_seq)
    if not shifted:
        return [int(v) & 0xFFFFFFFF for v in lseqs], int(first_lmb_seq) & 0xFFFFFFFF, False
    norm_lseqs = [(int(v) >> 8) & 0x00FFFFFF for v in lseqs]
    first_u32 = int(first_lmb_seq) & 0xFFFFFFFF
    if first_u32 != 0 and (first_u32 & 0xFF) == 0:
        norm_first = (first_u32 >> 8) & 0x00FFFFFF
    else:
        norm_first = first_u32
    return norm_lseqs, norm_first, True


def extract_inline_gyro_gcsv(
    parsed_parts: Sequence[tuple[SrawMetadata, list[FrameEntry]]],
    *,
    clip_name: str,
    orientation: str = "XYZ",
    readout_ms: Optional[float] = None,
) -> Optional[InlineGyroResult]:
    """Extract inline FRM3 + tail 2000 Hz LMB IMU slots across all parts into Gyroflow v1.3 .gcsv.

    Auto-detects and normalizes legacy v6.58 shifted `lseq << 8` counters (`>> 8`) coherently
    with `hdr.first_lmb_seq`. Returns `InlineGyroResult` (unpacking as
    `(gcsv_text, parsed_slots, sample_count)`) or `None` if no inline gyro data exists.
    Matches `xcsilent/a7iv-video-extensions` `gyro.rs::generate_gcsv_bytes` bit-for-bit on
    unshifted streams.
    """
    meta0 = parsed_parts[0][0]
    cal = meta0.gyro_calib
    hz_gyro = max(1, cal.hz)
    scale_g = cal.scale_gyro if (math.isfinite(cal.scale_gyro) and cal.scale_gyro > 1.0) else 65.5
    scale_a = cal.scale_accel if (math.isfinite(cal.scale_accel) and cal.scale_accel > 1.0) else 8192.0
    off_ax, off_ay, off_az = cal.accel_offset
    dly_us = float(cal.dly_us)
    ts_res_us = float(max(1, cal.ts_res_us))
    dt_us_nom = 1_000_000.0 / float(hz_gyro)

    raw_slots: list[_ParsedGyroSlot] = []

    def parse_chunk(buf: bytes, max_slots: Optional[int]) -> None:
        total = len(buf)
        pos = 0
        local = 0
        while pos + GYRO_SLOT_HDR_BYTES <= total and (max_slots is None or local < max_slots):
            lseq, _reserved, fms_x1000, gbx, gby, gbz, vsub, scnt, vidx, _f0, _f1, _pad = (
                struct.unpack_from("<IIIhhhHBBBBI", buf, pos)
            )
            if scnt == 0 or scnt > 44:
                break
            pos += GYRO_SLOT_HDR_BYTES
            need = scnt * 12
            if pos + need > total:
                break
            raw_slots.append(
                _ParsedGyroSlot(
                    lseq=lseq,
                    fms_x1000=fms_x1000,
                    gbx=gbx,
                    gby=gby,
                    gbz=gbz,
                    vsub=vsub,
                    scnt=scnt,
                    vidx=vidx,
                    samples_raw=buf[pos : pos + need],
                )
            )
            pos += need
            local += 1

    for meta, entries in parsed_parts:
        has_inline = any(e.gyro_bytes >= GYRO_SLOT_HDR_BYTES and e.gyro_slots > 0 for e in entries)
        if has_inline:
            with meta.path.open("rb") as fp:
                for e in entries:
                    if e.gyro_bytes >= GYRO_SLOT_HDR_BYTES and e.gyro_slots > 0:
                        fp.seek(e.file_offset + meta.frame_hdr_size + e.payload_len)
                        chunk = fp.read(e.gyro_bytes)
                        if len(chunk) == e.gyro_bytes:
                            parse_chunk(chunk, e.gyro_slots)
        if meta.tail_gyro:
            parse_chunk(meta.tail_gyro, None)

    if not raw_slots:
        return None

    norm_lseqs, norm_first_lmb_seq, legacy_shifted = normalize_legacy_lseq(
        [sl.lseq for sl in raw_slots],
        first_lmb_seq=cal.first_lmb_seq,
    )

    rows: list[tuple[float, int, int, int, int, int, int]] = []
    parsed_slots = len(raw_slots)
    t0_offset_us: Optional[float] = None
    cur_t_us = 0.0
    prev_lseq: Optional[int] = None

    for sl, lseq in zip(raw_slots, norm_lseqs):
        slot_dur_us = (
            float(sl.fms_x1000)
            if 500 <= sl.fms_x1000 <= 1_000_000
            else float(sl.scnt) * dt_us_nom
        )
        if prev_lseq is not None:
            gap = (lseq - prev_lseq) & 0x00FFFFFF
            if 1 < gap < 0x00800000:
                cur_t_us += float(gap - 1) * slot_dur_us
        prev_lseq = lseq

        if t0_offset_us is None:
            if sl.vidx != 0xFF and sl.vidx < sl.scnt:
                t0_offset_us = float(sl.vidx) * dt_us_nom + float(sl.vsub) * ts_res_us - dly_us
            else:
                t0_offset_us = -dly_us

        for s, (gx, gy, gz, ax, ay, az) in enumerate(
            struct.iter_unpack("<6h", sl.samples_raw)
        ):
            rows.append(
                (
                    cur_t_us + float(s) * dt_us_nom,
                    gx - sl.gbx,
                    gy - sl.gby,
                    gz - sl.gbz,
                    ax,
                    ay,
                    az,
                )
            )

        cur_t_us += float(sl.scnt) * dt_us_nom

    if not rows:
        return None

    gscale_rads = (math.pi / 180.0) / scale_g
    ascale_g = 1.0 / scale_a
    reel = meta0.reel_name or clip_name
    lens = meta0.clip_lens_model or "Unknown"
    eff_readout = infer_readout_ms(meta0) if readout_ms is None else readout_ms

    note_suffix = (
        f" legacy_lseq_norm=>>8 first_seq=0x{norm_first_lmb_seq:X}"
        if legacy_shifted
        else ""
    )
    lines = [
        "GYROFLOW IMU LOG",
        "version,1.3",
        "id,Sony_ILCE-7M4_RAW",
        f"orientation,{orientation}",
        f"note,Sony ILCE-7M4 SRAW v3 Native {hz_gyro}Hz Inline LMB IMU (dly={cal.dly_us}us slots={parsed_slots}{note_suffix})",
        "fwversion,6.64",
        "vendor,Sony",
        f"videofilename,{reel}",
        f"lensprofile,{lens}",
        "tscale,0.000001",
        f"gscale,{gscale_rads:.10f}",
        f"ascale,{ascale_g:.10f}",
    ]
    if eff_readout > 0.0:
        lines.append(f"frame_readout_time,{eff_readout:.3f}")
    lines.append("t,gx,gy,gz,ax,ay,az")

    t0 = t0_offset_us if t0_offset_us is not None else 0.0
    zero_accel_off = off_ax == 0.0 and off_ay == 0.0 and off_az == 0.0
    if zero_accel_off:
        for t_us, gx, gy, gz, ax, ay, az in rows:
            t_int = int(round(t_us - t0))
            lines.append(f"{t_int},{gx},{gy},{gz},{ax}.0,{ay}.0,{az}.0")
    else:
        for t_us, gx, gy, gz, ax, ay, az in rows:
            t_int = int(round(t_us - t0))
            lines.append(
                f"{t_int},{gx},{gy},{gz},"
                f"{_format_f64_2(ax - off_ax)},"
                f"{_format_f64_2(ay - off_ay)},"
                f"{_format_f64_2(az - off_az)}"
            )

    return InlineGyroResult(
        "\n".join(lines) + "\n",
        parsed_slots,
        len(rows),
        legacy_lseq_shifted=legacy_shifted,
        first_lmb_seq=norm_first_lmb_seq,
    )


# ---------------------------------------------------------------------------
# Companion File Discovery (WAV & Sidecar .gcsv/.GCV) + Roll / Batch Discovery
# ---------------------------------------------------------------------------

def _find_case_insensitive_file(directory: Path, target_name: str) -> Optional[Path]:
    direct = directory / target_name
    if direct.is_file():
        return direct
    low = target_name.lower()
    try:
        for child in directory.iterdir():
            if child.is_file() and child.name.lower() == low:
                return child
    except OSError:
        return None
    return None


def _strip_multipart_suffix(stem: str) -> Optional[str]:
    """Strip multi-part suffix (`_P01`, `_P1`, `_01`, `_001`) from a clip stem if present."""
    m = ROLL_PART_RE.match(stem)
    if m:
        return m.group("stem")
    return None


def _candidate_companion_stems(meta: SrawMetadata, clip_name: str) -> list[str]:
    stems: list[str] = []
    seen: set[str] = set()

    def _add(s: Optional[str]) -> None:
        if not s:
            return
        low = s.lower()
        if low not in seen:
            seen.add(low)
            stems.append(s)

    safe_reel = sanitize_companion_filename(meta.reel_name)
    for raw in (clip_name, meta.path.stem, safe_reel):
        if not raw:
            continue
        _add(raw)
        _add(_strip_multipart_suffix(raw))
    return stems


def count_valid_gcsv_samples(path: Path) -> int:
    """Validate a Gyroflow `.gcsv`/`.GCV` file and return its sample count (0 if invalid/empty)."""
    try:
        if not path.is_file() or path.stat().st_size == 0:
            return 0
        seen_magic = False
        seen_cols = False
        samples = 0
        first_data: Optional[str] = None
        last_data: Optional[str] = None
        with path.open("r", encoding="utf-8", errors="replace") as fp:
            for raw_line in fp:
                line = raw_line.strip()
                if not line:
                    continue
                if not seen_magic:
                    if line.lstrip("\ufeff") != "GYROFLOW IMU LOG":
                        return 0
                    seen_magic = True
                    continue
                if not seen_cols:
                    if line == "t,gx,gy,gz" or line.startswith("t,gx,gy,gz,"):
                        seen_cols = True
                    continue
                if line.count(",") >= 3:
                    if first_data is None:
                        first_data = line
                    last_data = line
                    samples += 1
        if not (seen_magic and seen_cols and samples > 0 and first_data is not None):
            return 0
        for row in (first_data, last_data):
            assert row is not None
            parts = row.split(",")
            if len(parts) < 4:
                return 0
            for tok in parts[:4]:
                val = float(tok)
                if not math.isfinite(val):
                    return 0
        return samples
    except (OSError, ValueError):
        return 0


def find_companion_wav(
    meta: SrawMetadata,
    clip_name: str,
    sole_clip_in_dir: bool,
) -> Optional[Path]:
    src_dir = meta.path.parent
    safe_wav = sanitize_companion_filename(meta.wav_name)
    if safe_wav:
        found = _find_case_insensitive_file(src_dir, safe_wav)
        if found is not None:
            return found

    for stem in _candidate_companion_stems(meta, clip_name):
        found = _find_case_insensitive_file(src_dir, f"{stem}.WAV")
        if found is not None:
            return found

    if sole_clip_in_dir:
        wavs = sorted(
            (p for p in src_dir.iterdir() if p.is_file() and p.suffix.lower() == ".wav"),
            key=lambda p: p.name.lower(),
        )
        if len(wavs) == 1:
            return wavs[0]
    return None


def find_companion_gyro_sidecar(
    meta: SrawMetadata,
    clip_name: str,
    sole_clip_in_dir: bool,
    *,
    require_valid: bool = True,
) -> Optional[Path]:
    """Find companion `.gcsv`/`.GCV` sidecar matching clip stem (including stripped `_P\\d+`/`_\\d{2,3}`)."""
    src_dir = meta.path.parent
    for stem in _candidate_companion_stems(meta, clip_name):
        for ext in (".gcsv", ".gcv"):
            found = _find_case_insensitive_file(src_dir, f"{stem}{ext}")
            if found is not None:
                if not require_valid or count_valid_gcsv_samples(found) > 0:
                    return found

    if sole_clip_in_dir:
        sidecars = sorted(
            (
                p
                for p in src_dir.iterdir()
                if p.is_file() and p.suffix.lower() in (".gcsv", ".gcv")
            ),
            key=lambda p: p.name.lower(),
        )
        if len(sidecars) == 1:
            if not require_valid or count_valid_gcsv_samples(sidecars[0]) > 0:
                return sidecars[0]
    return None


def _group_sraw_files_in_dir(files: Sequence[Path], stitch_rolls: bool) -> list[tuple[str, list[Path]]]:
    """Group .SRAW / .SRW files in a single directory into logical clips.

    Supports both FAT32 roll conventions (including 8.3 `.SRW` fallback):
      - Base + rolled parts: `[C0001.SRAW, C0001_01.SRAW, C0001_02.SRAW]` -> one clip `C0001`
      - Rolled parts only:   `[C0001_01.SRAW, C0001_02.SRAW]`             -> one clip `C0001`
      - Standalone clip:     `[C0001.SRW]`                                -> one clip `C0001`
    """
    sorted_files = sorted(
        (p for p in files if p.suffix.lower() in SRAW_FILE_SUFFIXES),
        key=lambda p: p.name.lower(),
    )
    if not stitch_rolls:
        return [(p.stem, [p]) for p in sorted_files]

    roll_groups: dict[str, list[tuple[int, Path]]] = {}
    base_candidates: list[Path] = []
    for p in sorted_files:
        m = ROLL_PART_RE.match(p.stem)
        if m:
            stem_key = m.group("stem").lower()
            part_num = int(m.group("part"))
            roll_groups.setdefault(stem_key, []).append((part_num, p))
        else:
            base_candidates.append(p)

    clips: list[tuple[str, list[Path]]] = []
    canonical_names: dict[str, str] = {}
    for p in base_candidates:
        key = p.stem.lower()
        if key in roll_groups:
            # Base part 0 (`C0001.SRAW`) precedes rolled `_01`, `_02`, ... parts
            roll_groups[key].append((-1, p))
            canonical_names[key] = p.stem
        else:
            clips.append((p.stem, [p]))

    for stem_key, items in sorted(roll_groups.items()):
        items.sort(key=lambda t: (t[0], t[1].name.lower()))
        if stem_key in canonical_names:
            canonical_stem = canonical_names[stem_key]
        else:
            first_match = ROLL_PART_RE.match(items[0][1].stem)
            assert first_match is not None
            canonical_stem = first_match.group("stem")
        clips.append((canonical_stem, [p for _, p in items]))

    clips.sort(key=lambda c: c[0].lower())
    return clips


def discover_clips(
    input_path: str | Path,
    output_root: Optional[str | Path] = None,
    *,
    stitch_rolls: bool = True,
) -> list[DiscoveredClip]:
    """Discover one or more logical SRAW clips from a single file, FAT32 roll part, or folder."""
    inp = Path(input_path)
    if not inp.exists():
        raise FileNotFoundError(f"Input path does not exist: {inp}")

    if inp.is_file():
        if inp.suffix.lower() not in SRAW_FILE_SUFFIXES:
            raise ValueError(f"Expected a .SRAW/.SRW file, got: {inp}")
        parts = [inp]
        clip_name = inp.stem
        if stitch_rolls:
            m = ROLL_PART_RE.match(inp.stem)
            stem = m.group("stem") if m else inp.stem
            stem_low = stem.lower()
            siblings = [
                p
                for p in inp.parent.iterdir()
                if p.is_file() and p.suffix.lower() in SRAW_FILE_SUFFIXES
            ]
            matched: list[tuple[int, Path]] = []
            base_stem: Optional[str] = None
            for sib in siblings:
                if sib.stem.lower() == stem_low:
                    matched.append((-1, sib))
                    base_stem = sib.stem
                else:
                    sm = ROLL_PART_RE.match(sib.stem)
                    if sm and sm.group("stem").lower() == stem_low:
                        matched.append((int(sm.group("part")), sib))
            if matched:
                matched.sort(key=lambda t: (t[0], t[1].name.lower()))
                parts = [p for _, p in matched]
                clip_name = base_stem or stem
        out_dir = Path(output_root) if output_root is not None else inp.parent / f"{clip_name}_cdng"
        return [DiscoveredClip(clip_name=clip_name, parts=parts, out_dir=out_dir)]

    # Directory mode: recursively find directories containing .SRAW / .SRW files
    by_dir: dict[Path, list[Path]] = {}
    for root_str, _dirs, fnames in os.walk(inp):
        root_p = Path(root_str)
        sraws = [root_p / fn for fn in fnames if Path(fn).suffix.lower() in SRAW_FILE_SUFFIXES]
        if sraws:
            by_dir[root_p] = sraws

    if not by_dir:
        raise FileNotFoundError(f"No .SRAW/.SRW files found under directory: {inp}")

    base_out = Path(output_root) if output_root is not None else inp.parent / f"{inp.name}_cdng"
    discovered: list[DiscoveredClip] = []
    for src_dir in sorted(by_dir.keys(), key=lambda p: str(p).lower()):
        grouped = _group_sraw_files_in_dir(by_dir[src_dir], stitch_rolls=stitch_rolls)
        rel = src_dir.relative_to(inp)
        for clip_name, parts in grouped:
            if rel == Path("."):
                clip_out = base_out / clip_name if len(grouped) > 1 or len(by_dir) > 1 else base_out
            else:
                clip_out = (base_out / rel) if len(grouped) == 1 else (base_out / rel / clip_name)
            discovered.append(DiscoveredClip(clip_name=clip_name, parts=parts, out_dir=clip_out))
    return discovered


# ---------------------------------------------------------------------------
# Frame Transcoding Worker (Top-Level Picklable for Windows ProcessPoolExecutor)
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class _FrameTask:
    sraw_path: str
    out_dng_path: str
    file_offset: int
    frame_hdr_size: int
    payload_len: int
    width: int
    height: int
    active_w: int
    active_h: int
    active_x: int
    active_y: int
    raw_fmt: int
    bits: int
    black_in: int
    white_in: int
    black_out: int
    white_out: int
    baseline_exp_x100: int
    fps_num: int
    fps_den: int
    frame_idx: int
    start_tc_packed: int
    make: str
    model: str
    reel_name: str
    datetime_str: str
    first_ts_ns: int
    clip_lens_model: str
    clip_p1: Optional[ClipP1Meta]
    verify_hash: bool


def _transcode_frame_worker(task: _FrameTask) -> tuple[int, bool]:
    """Decode one SRAW v3 frame and write one CinemaDNG 1.4 file. Returns (bytes_written, hash_ok)."""
    with open(task.sraw_path, "rb") as fp:
        fp.seek(task.file_offset)
        fhdr = fp.read(task.frame_hdr_size)
        payload = fp.read(task.payload_len)

    if len(fhdr) < 64 or len(payload) < task.payload_len:
        raise IOError(f"Short read at offset {task.file_offset} in {task.sraw_path}")

    ts_ns, hash64, p1 = parse_frame_p1(fhdr, task.clip_lens_model, task.clip_p1)
    hash_ok = True
    if task.verify_hash and hash64 != 0:
        check_len = min(4096, len(payload))
        hash_ok = fnv1a_64(memoryview(payload)[:check_len]) == hash64

    is_raw16 = 13 <= task.raw_fmt <= 16
    if is_raw16:
        bayer = decode_raw16_frame(
            payload,
            task.width,
            task.height,
            task.active_w,
            task.active_h,
            task.active_x,
            task.active_y,
        )
        if task.bits == 12:
            lut12 = get_u16_to_u12_lut(task.black_in, task.white_in)
            pix_bytes = pack_u12_msb_first(lut12[bayer])
        else:
            pix_bytes = bayer.astype("<u2", copy=False).tobytes()
    else:
        base_lut = get_inv_compand_lut()
        if task.bits == 12:
            lut12 = get_u16_to_u12_lut(task.black_in, task.white_in)
            composed_lut = lut12[base_lut]
            bayer12 = decode_rdc6_frame(
                payload,
                task.width,
                task.height,
                task.active_w,
                task.active_h,
                task.active_x,
                task.active_y,
                lut=composed_lut,
            )
            pix_bytes = pack_u12_msb_first(bayer12)
        else:
            bayer16 = decode_rdc6_frame(
                payload,
                task.width,
                task.height,
                task.active_w,
                task.active_h,
                task.active_x,
                task.active_y,
                lut=base_lut,
            )
            pix_bytes = bayer16.astype("<u2", copy=False).tobytes()

    delta_sec = 0
    if task.first_ts_ns > 0 and ts_ns >= task.first_ts_ns:
        delta_sec = int((ts_ns - task.first_ts_ns) // 1_000_000_000)
    dt_exif = _format_exif_datetime(task.datetime_str, delta_sec=delta_sec)

    hdr = build_dng_header(
        width=task.active_w,
        height=task.active_h,
        bits=task.bits,
        strip_bytes=len(pix_bytes),
        black_level=task.black_out,
        white_level=task.white_out,
        baseline_exp_x100=task.baseline_exp_x100,
        fps_num=task.fps_num,
        fps_den=task.fps_den,
        frame_idx=task.frame_idx,
        start_tc_packed=task.start_tc_packed,
        make=task.make,
        model=task.model,
        reel_name=task.reel_name,
        datetime_exif=dt_exif,
        p1=p1,
        lens_model=task.clip_lens_model,
    )

    with open(task.out_dng_path, "wb") as out_fp:
        out_fp.write(hdr)
        out_fp.write(pix_bytes)
    return len(hdr) + len(pix_bytes), hash_ok


# ---------------------------------------------------------------------------
# High-Level Clip Transcoding Pipeline
# ---------------------------------------------------------------------------

def transcode_clip(
    parts: Sequence[str | Path],
    out_dir: str | Path,
    *,
    clip_name: Optional[str] = None,
    bits: int = 16,
    active_offset: Optional[tuple[int, int]] = None,
    baseline_exposure: Optional[float] = None,
    workers: int = 1,
    start_frame: int = 0,
    max_frames: Optional[int] = None,
    copy_wav: bool = True,
    extract_gyro: bool = True,
    gyro_source: str = "auto",
    orientation: str = "XYZ",
    readout_ms: Optional[float] = None,
    verify_hash: bool = False,
    sole_clip_in_dir: bool = True,
    quiet: bool = False,
) -> TranscodeResult:
    """Transcode a single or multi-part FAT32 `.SRAW` v3 clip to a CinemaDNG 1.4 sequence."""
    if not parts:
        raise ValueError("No SRAW input parts supplied")
    if bits not in (12, 16):
        raise ValueError(f"--bits must be 12 or 16, got {bits}")
    if gyro_source not in ("auto", "sidecar", "inline"):
        raise ValueError(
            f"--gyro-source must be 'auto', 'sidecar', or 'inline', got {gyro_source!r}"
        )

    t_start = time.perf_counter()
    part_paths = [Path(p) for p in parts]
    parsed_parts: list[tuple[SrawMetadata, list[FrameEntry]]] = [parse_sraw(p) for p in part_paths]
    meta0, entries0 = parsed_parts[0]

    # Verify geometry & format compatibility across stitched FAT32 roll parts
    for pm, _ in parsed_parts[1:]:
        if (
            pm.width != meta0.width
            or pm.height != meta0.height
            or pm.active_w != meta0.active_w
            or pm.active_h != meta0.active_h
            or pm.raw_fmt != meta0.raw_fmt
        ):
            raise ValueError(
                f"Incompatible roll part {pm.path}: {pm.width}x{pm.height} "
                f"(active {pm.active_w}x{pm.active_h}, fmt={pm.raw_fmt}) vs "
                f"{meta0.path}: {meta0.width}x{meta0.height} "
                f"(active {meta0.active_w}x{meta0.active_h}, fmt={meta0.raw_fmt})"
            )

    active_x, active_y = resolve_active_offset(meta0, active_offset)
    _validate_crop(meta0.width, meta0.height, meta0.active_w, meta0.active_h, active_x, active_y)

    safe_reel = sanitize_companion_filename(meta0.reel_name)
    eff_clip_name = clip_name or safe_reel or part_paths[0].stem
    reel_name = meta0.reel_name or eff_clip_name

    out_path = Path(out_dir)
    out_path.mkdir(parents=True, exist_ok=True)

    # Read frame-0 monotonic timestamp anchor (optional) for per-frame DateTimeOriginal stepping
    first_ts_ns = 0
    with meta0.path.open("rb") as fp0:
        fp0.seek(entries0[0].file_offset)
        fhdr0 = fp0.read(min(64, meta0.frame_hdr_size))
        if len(fhdr0) >= 24:
            first_ts_ns = struct.unpack_from("<Q", fhdr0, 16)[0]

    black_in = meta0.black_level
    white_in = meta0.white_level
    if bits == 12:
        black_out = 128
        white_out = 4095
    else:
        black_out = black_in
        white_out = white_in

    if baseline_exposure is not None:
        baseline_exp_x100 = int(round(baseline_exposure * 100.0))
    else:
        baseline_exp_x100 = 150 if white_in >= 32768 else 0

    # Flatten all frame entries across roll parts
    all_frames: list[tuple[SrawMetadata, FrameEntry]] = []
    for pm, p_entries in parsed_parts:
        for e in p_entries:
            all_frames.append((pm, e))

    if start_frame < 0:
        raise ValueError(f"start_frame must be >= 0, got {start_frame}")
    selected = all_frames[start_frame:]
    if max_frames is not None:
        selected = selected[: max(0, max_frames)]
    if not selected:
        raise ValueError(f"No frames selected (total={len(all_frames)}, start={start_frame})")

    tasks: list[_FrameTask] = []
    dng_paths: list[Path] = []
    for local_i, (pm, entry) in enumerate(selected):
        global_idx = start_frame + local_i
        dng_file = out_path / f"{eff_clip_name}_{global_idx + 1:06d}.dng"
        dng_paths.append(dng_file)
        tasks.append(
            _FrameTask(
                sraw_path=str(pm.path),
                out_dng_path=str(dng_file),
                file_offset=entry.file_offset,
                frame_hdr_size=pm.frame_hdr_size,
                payload_len=entry.payload_len,
                width=pm.width,
                height=pm.height,
                active_w=pm.active_w,
                active_h=pm.active_h,
                active_x=active_x,
                active_y=active_y,
                raw_fmt=pm.raw_fmt,
                bits=bits,
                black_in=black_in,
                white_in=white_in,
                black_out=black_out,
                white_out=white_out,
                baseline_exp_x100=baseline_exp_x100,
                fps_num=pm.fps_num,
                fps_den=pm.fps_den,
                frame_idx=global_idx,
                start_tc_packed=meta0.tc_packed,
                make=pm.make,
                model=pm.model,
                reel_name=reel_name,
                datetime_str=meta0.datetime_str,
                first_ts_ns=first_ts_ns,
                clip_lens_model=pm.clip_lens_model or meta0.clip_lens_model,
                clip_p1=pm.clip_p1 or meta0.clip_p1,
                verify_hash=verify_hash,
            )
        )

    eff_workers = max(1, int(workers))
    total_bytes = 0
    hash_mismatches = 0
    if eff_workers == 1 or len(tasks) <= 1:
        for t in tasks:
            n_bytes, ok = _transcode_frame_worker(t)
            total_bytes += n_bytes
            if not ok:
                hash_mismatches += 1
    else:
        pool_size = min(eff_workers, len(tasks))
        with ProcessPoolExecutor(max_workers=pool_size) as ex:
            for n_bytes, ok in ex.map(_transcode_frame_worker, tasks, chunksize=max(1, len(tasks) // (pool_size * 4))):
                total_bytes += n_bytes
                if not ok:
                    hash_mismatches += 1

    # Companion .WAV pairing & copy
    wav_dst: Optional[Path] = None
    if copy_wav:
        wav_src = find_companion_wav(meta0, eff_clip_name, sole_clip_in_dir=sole_clip_in_dir)
        if wav_src is not None:
            wav_dst = out_path / f"{eff_clip_name}.wav"
            shutil.copy2(wav_src, wav_dst)

    # Gyro .gcsv export:
    #   - auto: prefer valid companion 2000 Hz sidecar .gcsv/.GCV (zero-drop), fallback to inline
    #   - sidecar: use only companion .gcsv/.GCV (warn on stderr if absent/invalid)
    #   - inline: force inline .SRAW LMB gyro extraction (with legacy v6.58 lseq >> 8 auto-norm)
    gcsv_dst: Optional[Path] = None
    gcsv_samples = 0
    gyro_source_used = "none"
    gyro_legacy_lseq_shifted = False
    gyro_sidecar_src: Optional[Path] = None
    gyro_first_lmb_seq = meta0.gyro_calib.first_lmb_seq
    if extract_gyro:
        use_sidecar = False
        if gyro_source in ("auto", "sidecar"):
            sidecar = find_companion_gyro_sidecar(
                meta0,
                eff_clip_name,
                sole_clip_in_dir=sole_clip_in_dir,
                require_valid=True,
            )
            if sidecar is not None:
                sidecar_samples = count_valid_gcsv_samples(sidecar)
                if sidecar_samples > 0:
                    gcsv_dst = out_path / f"{eff_clip_name}.gcsv"
                    if sidecar.resolve() != gcsv_dst.resolve():
                        shutil.copy2(sidecar, gcsv_dst)
                    gcsv_samples = sidecar_samples
                    gyro_source_used = "sidecar"
                    gyro_sidecar_src = sidecar
                    use_sidecar = True
            if not use_sidecar and gyro_source == "sidecar":
                print(
                    f"[WARN] {eff_clip_name}: --gyro-source sidecar requested, "
                    f"but no valid companion .gcsv/.GCV was found in {meta0.path.parent}",
                    file=sys.stderr,
                )

        if not use_sidecar and gyro_source in ("auto", "inline"):
            inline = extract_inline_gyro_gcsv(
                parsed_parts,
                clip_name=eff_clip_name,
                orientation=orientation,
                readout_ms=readout_ms,
            )
            if inline is not None:
                gcsv_text, _slots, gcsv_samples = inline
                gcsv_dst = out_path / f"{eff_clip_name}.gcsv"
                gcsv_dst.write_text(gcsv_text, encoding="utf-8", newline="\n")
                gyro_source_used = "inline"
                gyro_legacy_lseq_shifted = inline.legacy_lseq_shifted
                gyro_first_lmb_seq = inline.first_lmb_seq
            elif gyro_source == "inline" and not quiet:
                print(
                    f"[WARN] {eff_clip_name}: --gyro-source inline requested, "
                    f"but no inline LMB gyro slots were found in .SRAW",
                    file=sys.stderr,
                )

    elapsed = max(1e-6, time.perf_counter() - t_start)
    result = TranscodeResult(
        clip_name=eff_clip_name,
        parts=part_paths,
        out_dir=out_path,
        bits=bits,
        width=meta0.width,
        height=meta0.height,
        active_w=meta0.active_w,
        active_h=meta0.active_h,
        raw_fmt=meta0.raw_fmt,
        frames_written=len(tasks),
        used_index_parts=[pm.used_index for pm, _ in parsed_parts],
        dng_paths=dng_paths,
        wav_path=wav_dst,
        gcsv_path=gcsv_dst,
        gcsv_samples=gcsv_samples,
        gyro_source_used=gyro_source_used,
        gyro_legacy_lseq_shifted=gyro_legacy_lseq_shifted,
        gyro_sidecar_src=gyro_sidecar_src,
        gyro_first_lmb_seq=gyro_first_lmb_seq,
        elapsed_s=elapsed,
        total_dng_bytes=total_bytes,
        hash_mismatches=hash_mismatches,
        active_offset=(active_x, active_y),
    )

    if not quiet:
        fps_perf = result.frames_written / result.elapsed_s
        mb_s = (result.total_dng_bytes / (1024.0 * 1024.0)) / result.elapsed_s
        idx_str = "INDX" if all(result.used_index_parts) else "FRM3-SCAN"
        extras = []
        if wav_dst is not None:
            extras.append(f"WAV={wav_dst.name}")
        if gcsv_dst is not None:
            if gyro_source_used == "sidecar" and gyro_sidecar_src is not None:
                extras.append(
                    f"GCSV={gcsv_dst.name}({gcsv_samples} samples, src=sidecar:{gyro_sidecar_src.name})"
                )
            elif gyro_source_used == "inline":
                norm_txt = ", legacy_lseq_norm=>>8" if gyro_legacy_lseq_shifted else ""
                extras.append(
                    f"GCSV={gcsv_dst.name}({gcsv_samples} samples, src=inline{norm_txt})"
                )
            else:
                extras.append(f"GCSV={gcsv_dst.name}({gcsv_samples} samples)")
        if hash_mismatches:
            extras.append(f"HASH_WARN={hash_mismatches}")
        extra_txt = (" | " + ", ".join(extras)) if extras else ""
        print(
            f"[OK] {result.clip_name} ({len(part_paths)} part(s), {meta0.format_label}, {idx_str}) -> "
            f"{result.frames_written} frames {result.active_w}x{result.active_h} "
            f"active_offset=({active_x},{active_y}) {bits}-bit DNG "
            f"@ {fps_perf:.2f} fps ({mb_s:.1f} MiB/s) -> {result.out_dir}{extra_txt}"
        )
    return result


# ---------------------------------------------------------------------------
# CLI Entry Point
# ---------------------------------------------------------------------------

def _parse_offset(spec: str) -> tuple[int, int]:
    parts = spec.split(",")
    if len(parts) != 2:
        raise argparse.ArgumentTypeError(f"Expected X,Y integer pair, got {spec!r}")
    try:
        x = int(parts[0].strip())
        y = int(parts[1].strip())
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"Invalid integer offset {spec!r}") from exc
    if x < 0 or y < 0 or (x & 1) or (y & 1):
        raise argparse.ArgumentTypeError(
            f"Active offset must be non-negative and even for RGGB parity, got ({x},{y})"
        )
    return x, y


def _build_arg_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="sraw_to_cdng.py",
        description=(
            "Convert Sony ILCE-7M4 .SRAW v3 (RDC6 / RAW16) clips, multi-part FAT32 rolls, "
            "or SONY_RAW/CDNG* batch folders into DaVinci Resolve-ready CinemaDNG 1.4 sequences."
        ),
    )
    p.add_argument(
        "input",
        help="Input .SRAW/.SRW file, FAT32 roll part (e.g. C0001_01.SRAW or C0001_01.SRW), or folder (e.g. SONY_RAW/CDNG0001 or SONY_RAW)",
    )
    p.add_argument(
        "-o",
        "--output",
        default=None,
        help="Output directory (defaults to <input>_cdng next to input)",
    )
    p.add_argument(
        "--bits",
        type=int,
        choices=(12, 16),
        default=16,
        help="Output CinemaDNG bit depth: 16 (uncompressed, zero re-quantization) or 12 (packed, smallest). Default: 16",
    )
    p.add_argument(
        "--active-offset",
        type=_parse_offset,
        default=None,
        metavar="X,Y",
        help="Optional even Bayer crop origin override X,Y (overrides ACRP header & mode_key auto-crop; pass 0,0 to force origin 0,0)",
    )
    p.add_argument(
        "--baseline-exposure",
        type=float,
        default=None,
        help="Override DNG BaselineExposure EV (default: auto +1.5 for RDC6/16b, 0.0 for 14b RAW16)",
    )
    p.add_argument(
        "--workers",
        type=int,
        default=min(os.cpu_count() or 1, 8),
        help="Number of parallel worker processes (1 = single-process; default: min(cpu_count, 8))",
    )
    p.add_argument(
        "--no-stitch",
        action="store_true",
        help="Disable automatic FAT32 multi-part roll stitching (C0001_01.SRAW/.SRW, C0001_02.SRAW/.SRW, ...)",
    )
    p.add_argument(
        "--start-frame",
        type=int,
        default=0,
        help="0-based first frame index to transcode (default: 0)",
    )
    p.add_argument(
        "--max-frames",
        type=int,
        default=None,
        help="Optional maximum number of frames to transcode per clip",
    )
    p.add_argument(
        "--orientation",
        default="XYZ",
        help="Gyroflow .gcsv IMU orientation string (default: XYZ)",
    )
    p.add_argument(
        "--readout-ms",
        type=float,
        default=None,
        help="Override Gyroflow frame_readout_time in ms (default: auto by A7M4 sensor mode)",
    )
    p.add_argument(
        "--verify-hash",
        action="store_true",
        help="Verify non-zero FRM3 FNV-1a64 payload header hashes",
    )
    p.add_argument(
        "--no-wav",
        action="store_true",
        help="Do not copy companion .WAV audio",
    )
    p.add_argument(
        "--gyro-source",
        choices=("auto", "sidecar", "inline"),
        default="auto",
        help=(
            "Gyro .gcsv source selection: 'auto' prefers valid companion sidecar .gcsv/.GCV "
            "and falls back to inline .SRAW LMB gyro (with legacy v6.58 lseq >> 8 auto-norm); "
            "'sidecar' uses only companion .gcsv/.GCV; 'inline' forces inline .SRAW LMB gyro. "
            "Default: auto"
        ),
    )
    p.add_argument(
        "--no-gyro",
        action="store_true",
        help="Do not extract inline gyro or copy companion .gcsv/.GCV",
    )
    p.add_argument(
        "--info",
        action="store_true",
        help="Print parsed JSON metadata (including resolved active_offset) for discovered .SRAW/.SRW clip(s) and exit without transcoding",
    )
    p.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress progress output",
    )
    return p


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = _build_arg_parser()
    args = parser.parse_args(argv)

    clips = discover_clips(
        args.input,
        args.output,
        stitch_rolls=not args.no_stitch,
    )

    # Track how many logical clips share each source directory (for sole-clip WAV/GCV fallback)
    dir_counts: dict[Path, int] = {}
    for c in clips:
        d = c.parts[0].parent
        dir_counts[d] = dir_counts.get(d, 0) + 1

    if args.info:
        summary = []
        for c in clips:
            parsed = [parse_sraw(p) for p in c.parts]
            m0 = parsed[0][0]
            ax, ay = resolve_active_offset(m0, args.active_offset)
            total_frames = sum(len(es) for _, es in parsed)
            sole = dir_counts.get(c.parts[0].parent, 1) == 1
            sidecar_p = find_companion_gyro_sidecar(
                m0, c.clip_name, sole_clip_in_dir=sole, require_valid=True
            )
            summary.append(
                {
                    "clip_name": c.clip_name,
                    "parts": [str(p) for p in c.parts],
                    "format": m0.format_label,
                    "raw_fmt": m0.raw_fmt,
                    "mode_key": f"0x{m0.mode_key:04X}",
                    "coded_size": [m0.width, m0.height],
                    "active_size": [m0.active_w, m0.active_h],
                    "active_offset": [ax, ay],
                    "active_offset_str": f"active_offset=({ax}, {ay})",
                    "fps": [m0.fps_num, m0.fps_den],
                    "frames": total_frames,
                    "used_index": [m.used_index for m, _ in parsed],
                    "black_level": m0.black_level,
                    "white_level": m0.white_level,
                    "reel_name": m0.reel_name,
                    "wav_name": m0.wav_name,
                    "gyro_sidecar": str(sidecar_p) if sidecar_p is not None else None,
                    "lens_model": m0.clip_lens_model,
                    "datetime": m0.datetime_str,
                }
            )
        print(json.dumps(summary, indent=2, ensure_ascii=False))
        return 0

    for c in clips:
        sole = dir_counts.get(c.parts[0].parent, 1) == 1
        transcode_clip(
            c.parts,
            c.out_dir,
            clip_name=c.clip_name,
            bits=args.bits,
            active_offset=args.active_offset,
            baseline_exposure=args.baseline_exposure,
            workers=args.workers,
            start_frame=args.start_frame,
            max_frames=args.max_frames,
            copy_wav=not args.no_wav,
            extract_gyro=not args.no_gyro,
            gyro_source=args.gyro_source,
            orientation=args.orientation,
            readout_ms=args.readout_ms,
            verify_hash=args.verify_hash,
            sole_clip_in_dir=sole,
            quiet=args.quiet,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
