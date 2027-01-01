"""Read-only BODYDATA.DAT verifier for Sony ILCE-7M4 (SD card & local files).

Performs zero writes to the SD card or file:
  * Streams SHA-256 over the file with optional progress reporting.
  * Matches against documented known hashes (e.g., official Sony 6.02 baseline)
    and/or a user-supplied ``expected_sha256`` (e.g., Erlla v0.1.6 release hash).
  * Rejects common mistakes: empty/truncated downloads, ZIP/GZIP archives,
    HTML error pages, and macOS AppleDouble ``._BODYDATA.DAT`` metadata files.
  * Inspects Sony UFU container header (``\\x89UFU\\r\\n\\x1a\\n``) when present.
  * Checks SD card root placement and flags leftover ``._BODYDATA.DAT`` or
    multiple ``.DAT`` files.
"""
from __future__ import annotations

import hashlib
from pathlib import Path
import re
import struct
import zlib

from .constants import (
    KNOWN_BODYDATA,
    MAX_REAL_BODYDATA_BYTES,
    MIN_REAL_BODYDATA_BYTES,
    NORMAL_PID,
)
from .iokit import (
    enumerate_sony_cameras,
    inspect_disk_partitions,
    mount_partition_readonly,
    mounted_volumes_for_disks,
)

UFU_MAGIC = b"\x89UFU\r\n\x1a\n"
UDTR_MAGIC = b"UDTRFIRM"

BAD_MAGICS = (
    (b"PK\x03\x04", "ZIP archive (extract BODYDATA.DAT instead of copying the .zip)"),
    (b"\x1f\x8b", "GZIP compressed file"),
    (b"Rar!", "RAR archive"),
    (b"7z\xbc\xaf\x27\x1c", "7-Zip archive"),
    (b"<!DOCTYPE", "HTML web page (broken download)"),
    (b"<html", "HTML web page (broken download)"),
    (b"<HTML", "HTML web page (broken download)"),
    (b"\x00\x05\x16\x07", "macOS AppleDouble metadata file (._BODYDATA.DAT), not firmware"),
)

SHA256_RE = re.compile(r"^[0-9a-fA-F]{64}$")


def _parse_ufu_chunks(path: Path, max_chunks: int = 16) -> dict:
    """Read top-level Sony UFU chunk 4CC names, UDID (vid, pid) entries, and DEND CRC-32.

    Real Sony UFU layout: 8-byte magic ``\\x89UFU\\r\\n\\x1a\\n``, followed by chunks of
    ``[u32_be length][4s tag][length bytes payload]`` (no per-chunk trailing CRC).
    The final ``DEND`` chunk carries a 4-byte big-endian CRC-32 of every byte from
    offset 0 up to the start of the ``DEND`` header.
    """
    chunks: list[str] = []
    udid_pairs: list[tuple[int, int]] = []
    dend_offset: int | None = None
    dend_crc32: int | None = None
    size = path.stat().st_size
    with path.open("rb") as fh:
        if fh.read(8) != UFU_MAGIC:
            return {"chunks": [], "udid_pairs": [], "dend_offset": None, "dend_crc32": None}
        offset = 8
        for _ in range(max_chunks):
            if offset + 8 > size:
                break
            fh.seek(offset)
            hdr = fh.read(8)
            if len(hdr) < 8:
                break
            chunk_len, tag = struct.unpack(">I4s", hdr)
            try:
                tag_str = tag.decode("ascii")
            except UnicodeDecodeError:
                break
            if not tag_str.isprintable():
                break
            chunks.append(tag_str)
            if tag_str == "UDID" and 4 <= chunk_len <= 4096:
                body = fh.read(chunk_len)
                if len(body) >= 4:
                    count = struct.unpack_from(">I", body, 0)[0]
                    for i in range(min(count, (len(body) - 4) // 8)):
                        pid, vid = struct.unpack_from(">HH", body, 4 + i * 8)
                        udid_pairs.append((vid, pid))
            elif tag_str == "DEND" and chunk_len == 4:
                body = fh.read(4)
                if len(body) == 4:
                    dend_offset = offset
                    dend_crc32 = struct.unpack(">I", body)[0]
            next_off = offset + 8 + chunk_len
            if next_off <= offset or next_off > size:
                break
            offset = next_off
            if tag_str in ("DEND", "UEND", "FEND"):
                break
    return {
        "chunks": chunks,
        "udid_pairs": udid_pairs,
        "dend_offset": dend_offset,
        "dend_crc32": dend_crc32,
    }


def stream_sha256_and_crc(
    path: Path,
    *,
    crc_limit: int | None = None,
    chunk_size: int = 4 * 1024 * 1024,
    on_progress=None,
) -> tuple[str, int, int | None]:
    """Stream SHA-256 (and optional prefix CRC-32 up to ``crc_limit``) in a single pass."""
    path = Path(path)
    total = path.stat().st_size
    digest = hashlib.sha256()
    crc = 0 if crc_limit is not None else None
    done = 0
    with path.open("rb") as fh:
        while True:
            buf = fh.read(chunk_size)
            if not buf:
                break
            digest.update(buf)
            if crc is not None and crc_limit is not None and done < crc_limit:
                take = min(len(buf), crc_limit - done)
                crc = zlib.crc32(memoryview(buf)[:take], crc) & 0xFFFFFFFF
            done += len(buf)
            if on_progress is not None:
                on_progress(done, total)
    return digest.hexdigest(), total, crc


def stream_sha256(path: Path, *, chunk_size: int = 4 * 1024 * 1024, on_progress=None) -> tuple[str, int]:
    """Stream SHA-256 of a file without reading it all into RAM."""
    digest, total, _ = stream_sha256_and_crc(path, chunk_size=chunk_size, on_progress=on_progress)
    return digest, total


def find_mounted_camera_sd_cards(
    *,
    auto_mount_readonly: bool = True,
    fetcher=None,
    run_cmd=None,
) -> list[Path]:
    """Auto-discover mounted SD card volumes belonging to connected Sony A7 IV bodies.

    Automatically skips Sony's built-in read-only ``PMHOME`` virtual volume.
    If the camera's SD card partition is detected but currently unmounted,
    optionally mounts it strictly read-only so BODYDATA.DAT can be inspected
    without writing anything to the card.
    """
    disks: list[str] = []
    for dev in enumerate_sony_cameras(fetcher=fetcher):
        if dev.pid == NORMAL_PID:
            for d in dev.bsd_disks:
                if d not in disks:
                    disks.append(d)
    def _is_pmhome(part: dict) -> bool:
        if (part.get("volume_name") or "").upper() == "PMHOME":
            return True
        mp = part.get("mount_point")
        return mp is not None and mp.name.upper() == "PMHOME"

    parts = [p for p in inspect_disk_partitions(disks, run_cmd=run_cmd) if not _is_pmhome(p)]
    mounts = [p["mount_point"] for p in parts if p["mount_point"] is not None]
    if not mounts and auto_mount_readonly:
        mounted_any = False
        for p in parts:
            if p["mount_point"] is None and mount_partition_readonly(p["device_id"], run_cmd=run_cmd):
                mounted_any = True
        if mounted_any:
            parts = [p for p in inspect_disk_partitions(disks, run_cmd=run_cmd) if not _is_pmhome(p)]
            mounts = [p["mount_point"] for p in parts if p["mount_point"] is not None]
    return mounts


def inspect_sd_root(volume_root: Path) -> dict:
    """Inspect a mounted SD card root directory for BODYDATA.DAT placement issues."""
    root = Path(volume_root).resolve()
    if not root.is_dir():
        raise FileNotFoundError(f"SD card path is not a directory: {root}")
    bodydata = root / "BODYDATA.DAT"
    warnings: list[str] = []
    apple_double = root / "._BODYDATA.DAT"
    if apple_double.exists():
        warnings.append(
            "Found macOS AppleDouble file '._BODYDATA.DAT' at card root. "
            "Remove it (e.g. 'dot_clean' or delete ._BODYDATA.DAT) before updating on the camera."
        )
    other_dats: list[str] = []
    case_matches: list[str] = []
    for p in sorted(root.iterdir()):
        try:
            if not p.is_file():
                continue
        except OSError:
            continue
        if p.name.startswith("._"):
            continue
        if p.suffix.lower() == ".dat" and p.name != "BODYDATA.DAT":
            other_dats.append(p.name)
        if p.name.lower() == "bodydata.dat" and p.name != "BODYDATA.DAT":
            case_matches.append(p.name)
    if other_dats:
        warnings.append(f"Other .DAT files present at card root: {', '.join(other_dats)}")
    if case_matches:
        warnings.append(f"Case mismatch: found {case_matches[0]!r}; Sony requires exact uppercase 'BODYDATA.DAT'.")
    return {
        "volume_root": str(root),
        "bodydata_present": bodydata.is_file(),
        "bodydata_path": str(bodydata) if bodydata.is_file() else None,
        "apple_double_present": apple_double.exists(),
        "other_dat_files": other_dats,
        "warnings": warnings,
    }


def verify_bodydata(
    target_path: Path,
    *,
    expected_sha256: str | None = None,
    allow_small_fixture: bool = False,
    on_progress=None,
) -> dict:
    """Verify a local or SD-card BODYDATA.DAT file (strictly read-only).

    Accepts either a direct path to ``BODYDATA.DAT`` or a mounted SD volume root
    directory containing ``BODYDATA.DAT``.
    """
    raw_target = Path(target_path).expanduser().resolve()
    sd_info = None
    if raw_target.is_dir():
        sd_info = inspect_sd_root(raw_target)
        if not sd_info["bodydata_present"]:
            return {
                "ok": False,
                "status": "MISSING_BODYDATA",
                "path": str(raw_target),
                "sd_root": sd_info,
                "errors": [f"No BODYDATA.DAT found at root of {raw_target}."],
                "warnings": sd_info["warnings"],
            }
        file_path = Path(sd_info["bodydata_path"])
    else:
        file_path = raw_target
        if file_path.parent.is_dir():
            # Still check sibling ._BODYDATA.DAT / extra .DATs when verifying on an SD card.
            if file_path.name == "BODYDATA.DAT":
                sd_info = inspect_sd_root(file_path.parent)

    if not file_path.is_file():
        return {
            "ok": False,
            "status": "FILE_NOT_FOUND",
            "path": str(file_path),
            "errors": [f"File does not exist: {file_path}"],
            "warnings": [],
        }

    if expected_sha256 is not None:
        expected_sha256 = expected_sha256.strip().lower()
        if not SHA256_RE.fullmatch(expected_sha256):
            raise ValueError(f"expected_sha256 must be a 64-character hex string, got {expected_sha256!r}")

    errors: list[str] = []
    warnings: list[str] = list(sd_info["warnings"]) if sd_info else []

    if file_path.name.startswith("._"):
        errors.append("Selected file is a macOS AppleDouble '._*' metadata file, not firmware.")
    elif file_path.name != "BODYDATA.DAT":
        warnings.append(
            f"Filename is {file_path.name!r}. Rename to exact uppercase 'BODYDATA.DAT' at the root of Slot 1 SD card."
        )

    size = file_path.stat().st_size
    if size == 0:
        errors.append("File is empty (0 bytes).")
    elif not allow_small_fixture:
        if size < MIN_REAL_BODYDATA_BYTES:
            errors.append(
                f"File size ({size:,} bytes) is far too small for an ILCE-7M4 firmware package "
                f"(expected > {MIN_REAL_BODYDATA_BYTES // (1024 * 1024)} MiB; download may be truncated)."
            )
        elif size > MAX_REAL_BODYDATA_BYTES:
            errors.append(f"File size ({size:,} bytes) exceeds expected Sony firmware bounds.")

    head = b""
    with file_path.open("rb") as fh:
        head = fh.read(64)

    container = "unknown"
    ufu_chunks: list[str] = []
    udid_supports_a7iv: bool | None = None
    dend_offset: int | None = None
    dend_crc32: int | None = None
    ufu_crc32_valid: bool | None = None
    for magic, desc in BAD_MAGICS:
        if head.startswith(magic):
            errors.append(f"File header looks like a {desc}.")
            container = "invalid"
            break
    if container != "invalid":
        if head.startswith(UFU_MAGIC):
            container = "sony_ufu"
            ufu = _parse_ufu_chunks(file_path)
            ufu_chunks = ufu["chunks"]
            udid_pairs = ufu["udid_pairs"]
            dend_offset = ufu["dend_offset"]
            dend_crc32 = ufu["dend_crc32"]
            if ufu_chunks and "FDAT" not in ufu_chunks:
                warnings.append(f"Sony UFU container did not list an FDAT payload chunk (chunks: {ufu_chunks}).")
            if udid_pairs:
                udid_supports_a7iv = (0x054C, NORMAL_PID) in udid_pairs
                if not udid_supports_a7iv:
                    errors.append(
                        "Sony UFU UDID table does not list ILCE-7M4 (054C:0DA5) — "
                        "this BODYDATA.DAT may be for a different Sony camera model!"
                    )
        elif head.startswith(UDTR_MAGIC):
            container = "sony_udtrfirm"
        else:
            container = "raw_or_encrypted_dat"

    digest, hashed_bytes, actual_crc32 = stream_sha256_and_crc(
        file_path,
        crc_limit=dend_offset,
        on_progress=on_progress,
    )
    if dend_crc32 is not None and actual_crc32 is not None:
        ufu_crc32_valid = actual_crc32 == dend_crc32
        if not ufu_crc32_valid:
            errors.append(
                f"Sony UFU built-in DEND CRC-32 mismatch (actual=0x{actual_crc32:08x}, "
                f"expected=0x{dend_crc32:08x}) — file is corrupted or incomplete. Do NOT flash it."
            )

    known = KNOWN_BODYDATA.get(digest)
    known_match = dict(known) if known else None
    if known_match and known_match.get("expected_bytes") and hashed_bytes != known_match["expected_bytes"]:
        errors.append(
            f"Size mismatch for {known_match['name']}: got {hashed_bytes:,}, expected {known_match['expected_bytes']:,}"
        )

    expected_match: bool | None = None
    if expected_sha256 is not None:
        expected_match = digest == expected_sha256
        if not expected_match:
            errors.append(
                f"SHA-256 mismatch! Actual={digest}, expected={expected_sha256}. "
                "Do NOT flash this file — re-download from the official source."
            )

    if errors:
        status = "FAILED"
        ok = False
    elif expected_match is True or known_match is not None:
        status = "VERIFIED"
        ok = True
    else:
        status = "UNVERIFIED_HASH"
        ok = False
        warnings.append(
            "File passed basic size/header checks, but its SHA-256 is not in the built-in known table and no "
            "--expected-sha256 was provided. Pass --expected-sha256 from the release notes to verify authenticity."
        )

    return {
        "ok": ok,
        "status": status,
        "path": str(file_path),
        "bytes": hashed_bytes,
        "sha256": digest,
        "container": container,
        "ufu_chunks": ufu_chunks,
        "udid_supports_a7iv": udid_supports_a7iv,
        "ufu_crc32_valid": ufu_crc32_valid,
        "known_release": known_match,
        "expected_sha256": expected_sha256,
        "expected_match": expected_match,
        "sd_root": sd_info,
        "errors": errors,
        "warnings": warnings,
    }
