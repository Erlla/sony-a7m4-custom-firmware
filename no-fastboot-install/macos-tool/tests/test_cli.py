"""End-to-end offline CLI tests using mocked ServiceManager factories."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest

from a7m4_mac.cli import main
from a7m4_mac.rpc_client import ReadOnlyGuardError
from a7m4_mac.service_manager import ServiceManager
from a7m4_mac.sleep_guard import SleepGuard

from tests.mock_usb import FakeCameraSession
from tests.test_bodydata_verify import _make_ufu_blob
from tests.test_rpc_and_faults import _fake_inspect_factory, _fake_plan_factory


class CliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="a7m4-cli-test-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.p1_orig = b"\x11" * (300 * 1024)
        self.p1_cand = b"\x11" * 1024 + b"\x22" * 64 + b"\x11" * (300 * 1024 - 1088)

    def _run_cli(self, argv: list[str], *, manager_factory=None) -> tuple[int, str]:
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = main(argv, manager_factory=manager_factory)
        return rc, buf.getvalue()

    def test_doctor_passes_on_apple_silicon_with_verified_assets(self):
        rc, out = self._run_cli(["doctor"])
        data = json.loads(out)
        self.assertEqual(rc, 0)
        self.assertTrue(data["ok"])
        self.assertTrue(data["assets"]["ok"])
        self.assertTrue(data["squashfs_tools_ok"])

    def test_verify_dat_cli(self):
        blob = _make_ufu_blob([(b"DATV", b"0602"), (b"FDAT", b"abc" * 20)])
        dat = self.root / "BODYDATA.DAT"
        dat.write_bytes(blob)
        sha = hashlib.sha256(blob).hexdigest()

        rc, out = self._run_cli(["verify-dat", str(dat), "--expected-sha256", sha, "--allow-small-fixture"])
        self.assertEqual(rc, 0)
        self.assertEqual(json.loads(out)["status"], "VERIFIED")

        rc_bad, out_bad = self._run_cli(["verify-dat", str(dat), "--expected-sha256", "f" * 64, "--allow-small-fixture"])
        self.assertEqual(rc_bad, 1)
        self.assertEqual(json.loads(out_bad)["status"], "FAILED")

    def test_inspect_backup_and_dry_run_plan_cli(self):
        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        plan_fn = _fake_plan_factory(self.p1_orig, self.p1_cand, inspect_fn)

        def make_mgr(*, read_only=False, dry_run=False):
            sess = FakeCameraSession(self.p1_orig, dat4_ver="6.02")
            return ServiceManager(
                data_root=self.root / "state",
                read_only=read_only,
                dry_run=dry_run,
                session_factory=lambda: sess,
                inspect_p1_fn=inspect_fn,
                plan_bypass_fn=plan_fn,
                sleep_guard=SleepGuard(enabled=False),
                sleep=lambda _: None,
            )

        rc1, out1 = self._run_cli(["inspect"], manager_factory=make_mgr)
        self.assertEqual(rc1, 0)
        self.assertTrue(json.loads(out1)["ok"])

        bkp_dir = self.root / "cli_backups"
        rc2, out2 = self._run_cli(["backup", "cnflasha1", "--output-dir", str(bkp_dir)], manager_factory=make_mgr)
        self.assertEqual(rc2, 0)
        bkp_data = json.loads(out2)
        self.assertEqual(len(bkp_data["backups"]), 1)
        self.assertTrue(Path(bkp_data["backups"][0]["local_path"]).is_file())

        rc3, out3 = self._run_cli(["dry-run-plan"], manager_factory=make_mgr)
        self.assertEqual(rc3, 0)
        plan_data = json.loads(out3)
        self.assertTrue(plan_data["dry_run"])
        self.assertFalse(plan_data["p1_plan"]["wrote_camera"])
        self.assertEqual(plan_data["p1_plan"]["window_count"], 1)

        with self.assertRaises(ReadOnlyGuardError):
            self._run_cli(["patch-p1", "--read-only"], manager_factory=make_mgr)

    def test_failed_enter_service_does_not_call_recover_usb(self):
        recovered = {"called": False}

        class FailingMgr:
            outcome_unknown = None

            def enter_service(self):
                raise RuntimeError("Another session holds tool.lock")

            def recover_usb(self):
                recovered["called"] = True
                return {"ok": True}

        with self.assertRaises(RuntimeError):
            self._run_cli(["inspect"], manager_factory=lambda **_: FailingMgr())
        self.assertFalse(recovered["called"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
