"""Sony ILCE-7M4 /setting/updater/dat4 2-byte BCD version encoding helpers.

Layout on A7M4:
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
        raise ValueError(f"dat4 长度必须为 2 字节，实际为 {len(raw) if isinstance(raw, (bytes, bytearray)) else type(raw).__name__}")
    b0, b1 = raw[0], raw[1]
    lo0, hi0 = b0 & 0x0F, b0 >> 4
    lo1, hi1 = b1 & 0x0F, b1 >> 4
    if lo0 > 9 or hi0 > 9 or lo1 > 9 or hi1 != 0:
        raise ValueError(f"dat4 包含非法 BCD 字节: {b0:02X} {b1:02X}")
    minor = hi0 * 10 + lo0
    major = lo1
    return f"{major}.{minor:02d}"


def encode_bcd(version: str) -> bytes:
    if not isinstance(version, str):
        raise ValueError("版本号必须为字符串")
    trimmed = version.strip()
    if not VERSION_RE.fullmatch(trimmed):
        raise ValueError("版本号格式必须为 X.YY（主版本 0~9，如 6.00、6.01、6.02、0.00）")
    major_s, minor_s = trimmed.split(".")
    major, minor = int(major_s), int(minor_s)
    encoded = bytes([((minor // 10) << 4) | (minor % 10), major])
    if decode_bcd(encoded) != trimmed:
        raise ValueError("BCD 往返校验失败")
    return encoded


def version_tuple(version: str) -> tuple[int, int]:
    raw = encode_bcd(version)
    major, minor = decode_bcd(raw).split(".")
    return (int(major), int(minor))


def to_hex(raw: bytes) -> str:
    return " ".join(f"{b:02X}" for b in raw)
