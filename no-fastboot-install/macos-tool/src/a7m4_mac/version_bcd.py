"""Sony ILCE-7M4 /setting/updater/dat4 2-byte BCD version encoding helpers.

Layout on A7 IV:
  byte[0] = BCD(minor), e.g. 0x02 for .02, 0x00 for .00
  byte[1] = major (0..9), e.g. 0x06 for 6.xx
Examples:
  6.02 -> 02 06
  6.01 -> 01 06
  6.00 -> 00 06
  0.00 -> 00 00
"""
from __future__ import annotations

import re

VERSION_RE = re.compile(r"^[0-9]\.[0-9]{2}$")


def decode_bcd(raw: bytes) -> str:
    if not isinstance(raw, (bytes, bytearray)) or len(raw) != 2:
        got = len(raw) if isinstance(raw, (bytes, bytearray)) else type(raw).__name__
        raise ValueError(f"dat4 must be exactly 2 bytes, got {got}")
    b0, b1 = raw[0], raw[1]
    lo0, hi0 = b0 & 0x0F, b0 >> 4
    lo1, hi1 = b1 & 0x0F, b1 >> 4
    if lo0 > 9 or hi0 > 9 or lo1 > 9 or hi1 != 0:
        raise ValueError(f"Invalid BCD bytes in dat4: {b0:02X} {b1:02X}")
    minor = hi0 * 10 + lo0
    major = lo1
    return f"{major}.{minor:02d}"


def encode_bcd(version: str) -> bytes:
    if not isinstance(version, str):
        raise ValueError("Version must be a string (e.g. '6.00')")
    trimmed = version.strip()
    if not VERSION_RE.fullmatch(trimmed):
        raise ValueError(f"Version must match X.YY (0.00..9.99), got {version!r}")
    major_s, minor_s = trimmed.split(".")
    major, minor = int(major_s), int(minor_s)
    encoded = bytes([((minor // 10) << 4) | (minor % 10), major])
    if decode_bcd(encoded) != trimmed:
        raise ValueError("BCD round-trip verification failed")
    return encoded


def version_tuple(version: str) -> tuple[int, int]:
    raw = encode_bcd(version)
    major_s, minor_s = decode_bcd(raw).split(".")
    return (int(major_s), int(minor_s))


def to_hex(raw: bytes) -> str:
    return " ".join(f"{b:02X}" for b in raw)
