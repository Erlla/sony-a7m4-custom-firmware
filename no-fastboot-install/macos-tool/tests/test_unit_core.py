"""Unit tests for version_bcd, iokit plist parsing, capability gating, logging, and sleep_guard."""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
import unittest
import zipfile

from a7m4_mac.constants import NORMAL_PID, SERVICE_PID, SONY_VID
from a7m4_mac.iokit import capability, parse_ioreg_plist, probe_usb_registry, require_single_camera
from a7m4_mac.logging_utils import SessionLogger, export_diagnostic_bundle
from a7m4_mac.sleep_guard import SleepGuard
from a7m4_mac.version_bcd import decode_bcd, encode_bcd, to_hex, version_tuple

from tests.mock_usb import make_ioreg_plist


class CoreUnitTests(unittest.TestCase):
    def test_version_bcd_roundtrip_and_validation(self):
        for text, expected_hex in (("6.00", "00 06"), ("6.01", "01 06"), ("6.02", "02 06"), ("0.00", "00 00")):
            raw = encode_bcd(text)
            self.assertEqual(to_hex(raw), expected_hex)
            self.assertEqual(decode_bcd(raw), text)
        self.assertGreater(version_tuple("6.02"), version_tuple("6.00"))
        for bad in ("10.00", "6.0", "abc", "", "6.000"):
            with self.assertRaises(ValueError):
                encode_bcd(bad)
        for bad_b in (b"\x00", b"\x0a\x06", b"\x00\x16"):
            with self.assertRaises(ValueError):
                decode_bcd(bad_b)

    def test_capability_strictly_apple_silicon_only(self):
        self.assertTrue(capability("Darwin", "arm64")["supported"])
        intel = capability("Darwin", "x86_64")
        self.assertFalse(intel["supported"])
        self.assertEqual(intel["code"], "UNSUPPORTED_ARCHITECTURE")
        self.assertFalse(capability("Windows", "AMD64")["supported"])

    def test_iokit_plist_parsing_and_stable_body_tag(self):
        # Same camera plugged into two different USB-C ports and in 0DA5 vs 0336 mode
        p1 = make_ioreg_plist(
            [
                {
                    "vid": SONY_VID,
                    "pid": NORMAL_PID,
                    "product": "ILCE-7M4",
                    "serial": "D07A5034309D",
                    "location_id": 0x01100000,
                    "bsd_disks": ["disk5"],
                },
                {"vid": 0x046D, "pid": 0xC52B, "product": "Logitech Receiver"},
            ]
        )
        p2 = make_ioreg_plist(
            [
                {
                    "vid": SONY_VID,
                    "pid": SERVICE_PID,
                    "product": "ILCE-7M4 Service",
                    "serial": "d07a5034309d",
                    "location_id": 0x02200000,
                }
            ]
        )
        d1 = parse_ioreg_plist(p1)
        d2 = parse_ioreg_plist(p2)
        self.assertEqual(len(d1), 1)
        self.assertEqual(len(d2), 1)
        self.assertEqual(d1[0].bsd_disks, ("disk5",))
        # Stable body_tag across ports and 0DA5 -> 0336 product name change!
        self.assertEqual(d1[0].body_tag, d2[0].body_tag)
        self.assertTrue(d1[0].body_tag.startswith("body_"))
        self.assertNotIn("D07A5034309D", json.dumps(d1[0].to_public_dict()))

    def test_require_single_camera_rejects_zero_and_two(self):
        empty = make_ioreg_plist([])
        with self.assertRaisesRegex(RuntimeError, "No Sony ILCE-7M4"):
            require_single_camera(fetcher=lambda: empty)

        two = make_ioreg_plist(
            [
                {"pid": NORMAL_PID, "serial": "AAA", "location_id": 0x01100000},
                {"pid": SERVICE_PID, "serial": "BBB", "location_id": 0x01200000},
            ]
        )
        snap = probe_usb_registry(fetcher=lambda: two)
        self.assertEqual(snap["normal_count"], 1)
        self.assertEqual(snap["service_count"], 1)
        with self.assertRaisesRegex(RuntimeError, "Multiple Sony A7 IV"):
            require_single_camera(snap)

    def test_session_logger_sanitizes_serials_and_exports_safe_zip(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdir = Path(tmp) / "session"
            lines: list[str] = []
            logger = SessionLogger(sdir, sink=lines.append, req_id="req-7")
            logger.info("PREFLIGHT", "Camera found", serial="SECRET_SERIAL_999", location_id="0x01100000")
            # Drop files that must be excluded from diagnostics bundle
            (sdir / "p1_orig.bin").write_bytes(b"RAWBINARY")
            (sdir / "raw.private.json").write_text('{"serial":"SECRET"}', encoding="utf-8")
            (sdir / "report.json").write_text('{"serial":"SECRET_SERIAL_999","ok":true}', encoding="utf-8")

            self.assertEqual(len(lines), 1)
            self.assertIn("[PREFLIGHT]", lines[0])
            jsonl = sdir.joinpath("events.jsonl").read_text(encoding="utf-8")
            self.assertNotIn("SECRET_SERIAL_999", jsonl)
            self.assertIn("sha256:", jsonl)

            out_zip = Path(tmp) / "diag.zip"
            export_diagnostic_bundle(sdir, out_zip)
            with zipfile.ZipFile(out_zip, "r") as zf:
                names = set(zf.namelist())
                self.assertIn("events.jsonl", names)
                self.assertIn("session.log", names)
                self.assertIn("report.json", names)
                self.assertNotIn("p1_orig.bin", names)
                self.assertNotIn("raw.private.json", names)
                rep = zf.read("report.json").decode("utf-8")
                self.assertNotIn("SECRET_SERIAL_999", rep)

    def test_sleep_guard_lifecycle(self):
        guard = SleepGuard(enabled=False)
        self.assertFalse(guard.start())
        self.assertFalse(guard.active)

        with SleepGuard(enabled=True) as active_guard:
            # On macOS, caffeinate should start cleanly and stop cleanly on exit.
            self.assertTrue(active_guard.active)
        self.assertFalse(active_guard.active)


if __name__ == "__main__":
    unittest.main(verbosity=2)
