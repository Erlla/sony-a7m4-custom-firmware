"""Tests for read-only BODYDATA.DAT verification (hash, header, UFU chunks, SD card hygiene)."""
from __future__ import annotations

import hashlib
from pathlib import Path
import struct
import tempfile
import unittest
import zlib

from a7m4_mac.bodydata_verify import UFU_MAGIC, verify_bodydata


def _make_ufu_blob(chunks: list[tuple[bytes, bytes]], *, with_dend: bool = False) -> bytes:
    buf = bytearray(UFU_MAGIC)
    for tag, payload in chunks:
        buf.extend(struct.pack(">I4s", len(payload), tag))
        buf.extend(payload)
    if with_dend:
        crc = zlib.crc32(buf) & 0xFFFFFFFF
        buf.extend(struct.pack(">I4sI", 4, b"DEND", crc))
    return bytes(buf)


class BodydataVerifyTests(unittest.TestCase):
    def test_ufu_container_with_matching_expected_sha256(self):
        with tempfile.TemporaryDirectory() as tmp:
            sd = Path(tmp) / "SD_ROOT"
            sd.mkdir()
            udid = struct.pack(">IHH4s", 1, 0x0DA5, 0x054C, b"\x01\x00\x00\x00")
            blob = _make_ufu_blob([(b"DATV", b"\x01\x00\x00\x00"), (b"UDID", udid), (b"FDAT", b"payload" * 100)])
            dat = sd / "BODYDATA.DAT"
            dat.write_bytes(blob)
            expected = hashlib.sha256(blob).hexdigest()

            res = verify_bodydata(sd, expected_sha256=expected, allow_small_fixture=True)
            self.assertTrue(res["ok"])
            self.assertEqual(res["status"], "VERIFIED")
            self.assertEqual(res["container"], "sony_ufu")
            self.assertEqual(res["ufu_chunks"], ["DATV", "UDID", "FDAT"])
            self.assertTrue(res["udid_supports_a7iv"])
            self.assertTrue(res["expected_match"])
            self.assertEqual(res["errors"], [])

    def test_ufu_dend_crc32_passes_and_catches_single_bit_corruption_without_sha(self):
        with tempfile.TemporaryDirectory() as tmp:
            udid = struct.pack(">IHH4s", 1, 0x0DA5, 0x054C, b"\x01\x00\x00\x00")
            good = _make_ufu_blob(
                [(b"DATV", b"\x01\x00\x00\x00"), (b"UDID", udid), (b"FDAT", b"payload" * 100)],
                with_dend=True,
            )
            dat = Path(tmp) / "BODYDATA.DAT"
            dat.write_bytes(good)
            res_ok = verify_bodydata(dat, expected_sha256=hashlib.sha256(good).hexdigest(), allow_small_fixture=True)
            self.assertTrue(res_ok["ok"])
            self.assertTrue(res_ok["ufu_crc32_valid"])
            self.assertEqual(res_ok["ufu_chunks"], ["DATV", "UDID", "FDAT", "DEND"])

            # Flip 1 byte in FDAT without passing --expected-sha256 -> DEND CRC-32 catches it!
            corrupted = bytearray(good)
            corrupted[len(good) // 2] ^= 0x01
            dat.write_bytes(bytes(corrupted))
            res_bad = verify_bodydata(dat, allow_small_fixture=True)
            self.assertFalse(res_bad["ok"])
            self.assertEqual(res_bad["status"], "FAILED")
            self.assertFalse(res_bad["ufu_crc32_valid"])
            self.assertTrue(any("CRC-32 mismatch" in e for e in res_bad["errors"]))

    def test_ufu_rejects_wrong_camera_model_udid(self):
        with tempfile.TemporaryDirectory() as tmp:
            # UDID lists a different Sony camera PID (e.g. 0x0E00 instead of 0x0DA5)
            udid = struct.pack(">IHH4s", 1, 0x0E00, 0x054C, b"\x01\x00\x00\x00")
            blob = _make_ufu_blob([(b"DATV", b"\x01\x00\x00\x00"), (b"UDID", udid), (b"FDAT", b"payload" * 100)])
            dat = Path(tmp) / "BODYDATA.DAT"
            dat.write_bytes(blob)
            res = verify_bodydata(dat, expected_sha256=hashlib.sha256(blob).hexdigest(), allow_small_fixture=True)
            self.assertFalse(res["ok"])
            self.assertFalse(res["udid_supports_a7iv"])
            self.assertTrue(any("ILCE-7M4" in e for e in res["errors"]))

    def test_sha256_mismatch_fails_loudly(self):
        with tempfile.TemporaryDirectory() as tmp:
            dat = Path(tmp) / "BODYDATA.DAT"
            dat.write_bytes(_make_ufu_blob([(b"FDAT", b"xyz")]))
            res = verify_bodydata(dat, expected_sha256="0" * 64, allow_small_fixture=True)
            self.assertFalse(res["ok"])
            self.assertEqual(res["status"], "FAILED")
            self.assertFalse(res["expected_match"])
            self.assertTrue(any("SHA-256 mismatch" in e for e in res["errors"]))

    def test_rejects_zip_html_empty_small_and_appledouble(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # ZIP masquerading as BODYDATA.DAT
            z = root / "BODYDATA.DAT"
            z.write_bytes(b"PK\x03\x04not_extracted_zip")
            r_zip = verify_bodydata(z, allow_small_fixture=True)
            self.assertFalse(r_zip["ok"])
            self.assertTrue(any("ZIP archive" in e for e in r_zip["errors"]))

            # HTML error page
            z.write_bytes(b"<!DOCTYPE html><html>404</html>")
            r_html = verify_bodydata(z, allow_small_fixture=True)
            self.assertFalse(r_html["ok"])
            self.assertTrue(any("HTML web page" in e for e in r_html["errors"]))

            # Truncated download when real-size check is active
            z.write_bytes(_make_ufu_blob([(b"FDAT", b"tiny")]))
            r_small = verify_bodydata(z, allow_small_fixture=False)
            self.assertFalse(r_small["ok"])
            self.assertTrue(any("too small" in e for e in r_small["errors"]))

            # macOS AppleDouble file
            ad = root / "._BODYDATA.DAT"
            ad.write_bytes(b"\x00\x05\x16\x07appledouble")
            r_ad = verify_bodydata(ad, allow_small_fixture=True)
            self.assertFalse(r_ad["ok"])
            self.assertTrue(any("AppleDouble" in e for e in r_ad["errors"]))

    def test_sd_root_warns_on_appledouble_and_extra_dat_without_modifying_card(self):
        with tempfile.TemporaryDirectory() as tmp:
            sd = Path(tmp) / "SD_CARD"
            sd.mkdir()
            blob = _make_ufu_blob([(b"FDAT", b"ok" * 50)])
            (sd / "BODYDATA.DAT").write_bytes(blob)
            (sd / "._BODYDATA.DAT").write_bytes(b"\x00\x05\x16\x07junk")
            (sd / "OLD_FW.DAT").write_bytes(b"old")
            before_files = sorted(p.name for p in sd.iterdir())

            res = verify_bodydata(
                sd,
                expected_sha256=hashlib.sha256(blob).hexdigest(),
                allow_small_fixture=True,
            )
            self.assertTrue(res["ok"])
            self.assertTrue(any("._BODYDATA.DAT" in w for w in res["warnings"]))
            self.assertTrue(any("OLD_FW.DAT" in w for w in res["warnings"]))
            # Strictly read-only: nothing on the SD card was touched.
            self.assertEqual(sorted(p.name for p in sd.iterdir()), before_files)


if __name__ == "__main__":
    unittest.main(verbosity=2)
