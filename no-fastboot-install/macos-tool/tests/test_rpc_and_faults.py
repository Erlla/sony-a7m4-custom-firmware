"""End-to-end mocked RPC, SquashFS arm64 roundtrip, Read-Only/Dry-Run, and fault-injection tests."""
from __future__ import annotations

import hashlib
import io
from pathlib import Path
import subprocess
import tarfile
import tempfile
import time
import unittest

from a7m4_mac.constants import NORMAL_PID
from a7m4_mac.p1_patcher import rebuild_squashfs_initrd, verify_squashfs_tools
from a7m4_mac.rpc_client import (
    CommitOutcomeUnknownError,
    OP_P1_COMMIT,
    OP_WRITE_DAT4,
    ReadOnlyGuardError,
    RpcProtocolError,
    WorkerClient,
)
from a7m4_mac.senser_transport import CameraStatusError, SenserAuth, authenticate_with_fallback
from a7m4_mac.service_manager import OutcomeUnknownLatchError, ServiceManager
from a7m4_mac.sleep_guard import SleepGuard

from tests.mock_usb import FakeCameraSession, FakeSenserLoopbackDriver, make_ioreg_plist


def _fake_inspect_factory(orig: bytes, cand: bytes):
    def _inspect(raw: bytes) -> dict:
        patched = raw == cand
        return {
            "lineage": "stock",
            "trust_state": "stock_key_version_true" if patched else "stock_key_gate",
            "trust_label": "Patched 4-site bypass" if patched else "Official Sony 6.02",
            "bypass_ready": patched,
            "p1_sha256": hashlib.sha256(raw).hexdigest(),
            "bytes": len(raw),
            "key_sha256": "0" * 64,
            "initrd_sha256": "1" * 64,
            "p1chksum_valid": True,
        }

    return _inspect


def _fake_plan_factory(orig: bytes, cand: bytes, inspect_fn):
    def _plan(raw: bytes, _work_dir: Path) -> dict:
        if raw == cand:
            info = inspect_fn(raw)
            return {
                "mode": "bypass",
                "lineage": "stock",
                "before": info,
                "after": info,
                "original_p1": raw,
                "candidate_p1": raw,
                "windows": [],
                "changed_bytes": 0,
                "no_change": True,
            }
        win = {
            "offset": 1024,
            "length": 64,
            "before_bytes": orig[1024:1088],
            "after_bytes": cand[1024:1088],
            "before_sha256": hashlib.sha256(orig[1024:1088]).digest(),
            "after_sha256": hashlib.sha256(cand[1024:1088]).digest(),
        }
        return {
            "mode": "bypass",
            "lineage": "stock",
            "before": inspect_fn(orig),
            "after": inspect_fn(cand),
            "original_p1": orig,
            "candidate_p1": cand,
            "windows": [win],
            "changed_bytes": 64,
            "no_change": False,
        }

    return _plan


class RpcAndFaultInjectionTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="a7m4-mac-test-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.p1_orig = b"\x11" * (300 * 1024)
        self.p1_cand = b"\x11" * 1024 + b"\x22" * 64 + b"\x11" * (300 * 1024 - 1088)

    def test_senser_auth_first4_and_keyappend_with_pinned_pmca(self):
        for mode in ("first4", "keyappend"):
            for sha1_branch in (False, True):
                drv = FakeSenserLoopbackDriver(mode, sha1_branch=sha1_branch)
                used_mode, rounds = authenticate_with_fallback(drv, mode)
                self.assertEqual(used_mode, mode)
                self.assertEqual(len(rounds), 3)
                self.assertTrue(drv.started)

        # Fallback from wrong primary mode to alternate mode
        drv_fb = FakeSenserLoopbackDriver("keyappend", sha1_branch=False)
        auth = SenserAuth(drv_fb)
        auth.start()
        self.assertEqual(len(auth.authenticate("keyappend")), 3)

    def test_real_arm64_squashfs_tools_roundtrip(self):
        """Proves bundled Apple Silicon sqfs2tar + tar2sqfs actually unpack and repack SquashFS."""
        sqfs2tar, tar2sqfs = verify_squashfs_tools()
        work = self.root / "sqfs_roundtrip"
        work.mkdir()

        # Build a small SquashFS image with 2 files + a symlink using tar2sqfs
        tar_buf = io.BytesIO()
        with tarfile.open(fileobj=tar_buf, mode="w", format=tarfile.PAX_FORMAT) as tf:
            for rel, content in (("usr/lib/target.so", b"ORIGINAL_BYTES_1234"), ("etc/keep.txt", b"KEEP_ME")):
                ti = tarfile.TarInfo(rel)
                ti.size = len(content)
                ti.mode = 0o644
                tf.addfile(ti, io.BytesIO(content))
            sl = tarfile.TarInfo("usr/lib/link.so")
            sl.type = tarfile.SYMTYPE
            sl.linkname = "target.so"
            tf.addfile(sl)

        init_img = work / "init.sqfs"
        proc = subprocess.run(
            [str(tar2sqfs), "--no-skip", "--quiet", "-j", "1", "-c", "gzip", "-b", "131072", "--exportable", str(init_img)],
            input=tar_buf.getvalue(),
            capture_output=True,
            check=True,
        )
        self.assertEqual(proc.returncode, 0)

        rebuilt = rebuild_squashfs_initrd(
            init_img.read_bytes(),
            {"usr/lib/target.so": b"PATCHED__BYTES_9999"},
            work / "rebuild",
        )
        self.assertEqual(rebuilt[:4], b"hsqs")

        # Verify rebuilt image contents via sqfs2tar (SquashFS requires a seekable file path)
        rebuilt_path = work / "rebuilt_verify.sqfs"
        rebuilt_path.write_bytes(rebuilt)
        out_tar = subprocess.run(
            [str(sqfs2tar), "--no-skip", "--root-becomes", ".", str(rebuilt_path)],
            capture_output=True,
            check=True,
        ).stdout
        members = {}
        links = {}
        with tarfile.open(fileobj=io.BytesIO(out_tar), mode="r:") as tf:
            for m in tf:
                name = m.name.removeprefix("./").rstrip("/")
                if m.isfile():
                    members[name] = tf.extractfile(m).read()
                elif m.issym():
                    links[name] = m.linkname
        self.assertEqual(members["usr/lib/target.so"], b"PATCHED__BYTES_9999")
        self.assertEqual(members["etc/keep.txt"], b"KEEP_ME")
        self.assertEqual(links["usr/lib/link.so"], "target.so")

    def test_read_only_mode_physically_blocks_all_write_opcodes(self):
        sess = FakeCameraSession(self.p1_orig, dat4_ver="6.02")
        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        plan_fn = _fake_plan_factory(self.p1_orig, self.p1_cand, inspect_fn)

        mgr = ServiceManager(
            data_root=self.root / "data_ro",
            read_only=True,
            dry_run=False,
            session_factory=lambda: sess,
            inspect_p1_fn=inspect_fn,
            plan_bypass_fn=plan_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        insp = mgr.inspect_camera(read_p1=True)
        self.assertTrue(insp["ok"])

        with self.assertRaises(ReadOnlyGuardError):
            mgr.set_version("6.00")
        with self.assertRaises(ReadOnlyGuardError):
            mgr.patch_p1()
        # Even calling WorkerClient directly must be blocked!
        with self.assertRaises(ReadOnlyGuardError):
            mgr.client.write_dat4("6.02", "6.00")

        self.assertNotIn(OP_WRITE_DAT4, sess.ops_seen)
        self.assertNotIn(OP_P1_COMMIT, sess.ops_seen)
        self.assertEqual(bytes(sess.p1), self.p1_orig)
        mgr.shutdown()

    def test_dry_run_plans_everything_with_zero_camera_writes(self):
        sess = FakeCameraSession(self.p1_orig, dat4_ver="6.02")
        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        plan_fn = _fake_plan_factory(self.p1_orig, self.p1_cand, inspect_fn)

        mgr = ServiceManager(
            data_root=self.root / "data_dry",
            dry_run=True,
            session_factory=lambda: sess,
            inspect_p1_fn=inspect_fn,
            plan_bypass_fn=plan_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        ver_plan = mgr.set_version("6.00")
        p1_plan = mgr.patch_p1()

        self.assertTrue(ver_plan["dry_run"])
        self.assertFalse(ver_plan["wrote_camera"])
        self.assertTrue(ver_plan["would_change"])
        self.assertTrue(p1_plan["dry_run"])
        self.assertFalse(p1_plan["wrote_camera"])
        self.assertEqual(p1_plan["window_count"], 1)
        self.assertEqual(p1_plan["changed_bytes"], 64)
        self.assertNotIn(OP_WRITE_DAT4, sess.ops_seen)
        self.assertNotIn(OP_P1_COMMIT, sess.ops_seen)
        self.assertEqual(bytes(sess.p1), self.p1_orig)
        mgr.shutdown()

    def test_fault_unplug_mid_backup_removes_partial_file(self):
        sess = FakeCameraSession(self.p1_orig, disconnect_on_read_offset=256 * 1024)
        mgr = ServiceManager(
            data_root=self.root / "data_bkp_fault",
            read_only=True,
            session_factory=lambda: sess,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        out_dir = self.root / "bkp_out"
        with self.assertRaises(Exception):
            mgr.backup_partitions(["cnflasha1"], output_dir=out_dir)
        # No corrupt .bin or leftover .partial file!
        self.assertEqual(list(out_dir.glob("*.bin")), [])
        self.assertEqual(list(out_dir.glob("*.partial")), [])
        mgr.shutdown()

    def test_fault_usb_disconnect_mid_p1_commit_latches_outcome_unknown(self):
        sess_fail = FakeCameraSession(self.p1_orig, dat4_ver="6.02", disconnect_on_op=OP_P1_COMMIT)
        sess_recover = FakeCameraSession(self.p1_orig, dat4_ver="6.02")
        sessions = iter([sess_fail, sess_recover])

        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        plan_fn = _fake_plan_factory(self.p1_orig, self.p1_cand, inspect_fn)

        mgr = ServiceManager(
            data_root=self.root / "data_commit_fault",
            session_factory=lambda: next(sessions),
            inspect_p1_fn=inspect_fn,
            plan_bypass_fn=plan_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        with self.assertRaises(CommitOutcomeUnknownError):
            mgr.patch_p1()

        # Outcome latch must be persisted and must block blind write retries!
        self.assertIsNotNone(mgr.outcome_unknown)
        self.assertTrue((mgr.session_dir / "outcome_unknown.json").is_file())
        with self.assertRaises(OutcomeUnknownLatchError):
            mgr.set_version("6.00")
        with self.assertRaises(OutcomeUnknownLatchError):
            mgr.patch_p1()

        # Re-entering and running read-only inspect_camera clears the latch cleanly.
        mgr.enter_service()
        insp = mgr.inspect_camera(read_p1=True)
        self.assertTrue(insp["ok"])
        self.assertIsNone(mgr.outcome_unknown)
        mgr.shutdown()

    def test_fault_blocked_mainboard_0x10000004(self):
        sess = FakeCameraSession(self.p1_orig, block_0x10000004=True)
        mgr = ServiceManager(
            data_root=self.root / "data_blocked",
            read_only=True,
            session_factory=lambda: sess,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        with self.assertRaises(CameraStatusError) as ctx:
            mgr.enter_service()
        self.assertEqual(ctx.exception.status, 0x10000004)
        self.assertIn("no bytes were written", str(ctx.exception))

    def test_fault_whole_partition_hash_mismatch_rejects_backup(self):
        sess = FakeCameraSession(self.p1_orig, hash_mismatch=True)
        mgr = ServiceManager(
            data_root=self.root / "data_hash_err",
            read_only=True,
            session_factory=lambda: sess,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        out_dir = self.root / "bkp_bad"
        with self.assertRaises(RpcProtocolError):
            mgr.backup_partitions(["cnflasha1"], output_dir=out_dir)
        self.assertEqual(list(out_dir.glob("*.bin")), [])
        mgr.shutdown()

    def test_adaptive_polling_uses_gentle_interval_for_p1_commit(self):
        sleep_calls: list[float] = []
        sess = FakeCameraSession(self.p1_orig, dat4_ver="6.02", delay_resp_polls=2)
        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        plan_fn = _fake_plan_factory(self.p1_orig, self.p1_cand, inspect_fn)

        mgr = ServiceManager(
            data_root=self.root / "data_poll",
            session_factory=lambda: sess,
            inspect_p1_fn=inspect_fn,
            plan_bypass_fn=plan_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=sleep_calls.append,
        )
        mgr.enter_service()
        res = mgr.patch_p1()
        self.assertTrue(res["ok"])
        self.assertTrue(res["wrote_camera"])
        # OP_P1_COMMIT waited 2 polls at the gentle 0.30s interval (not 0.03s)!
        self.assertIn(0.30, sleep_calls)
        mgr.shutdown()

    def test_recover_usb_calls_direct_release_without_osascript(self):
        sess = FakeCameraSession(self.p1_orig)
        plist_normal = make_ioreg_plist([{"pid": NORMAL_PID, "serial": "ABC"}])
        released = {"called": False}

        def fake_release():
            released["called"] = True
            return {"ok": True, "reattached": True}

        mgr = ServiceManager(
            data_root=self.root / "data_rec",
            read_only=True,
            session_factory=lambda: sess,
            iokit_fetcher=lambda: plist_normal,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        res = mgr.recover_usb(release_fn=fake_release)
        self.assertTrue(res["ok"])
        self.assertTrue(res["exited_service"])
        self.assertTrue(res["reattached_kernel_driver"])
        self.assertTrue(released["called"])
        self.assertTrue(sess.exit_called)

    def test_preflight_blocks_commit_when_p1_mounted_or_tmpfs_low(self):
        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        plan_fn = _fake_plan_factory(self.p1_orig, self.p1_cand, inspect_fn)

        # 1. p1_mounted=True -> refuse before staging any windows or sending OP_P1_COMMIT
        sess_mnt = FakeCameraSession(self.p1_orig, dat4_ver="6.02", p1_mounted=True)
        mgr_mnt = ServiceManager(
            data_root=self.root / "data_mnt",
            session_factory=lambda: sess_mnt,
            inspect_p1_fn=inspect_fn,
            plan_bypass_fn=plan_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr_mnt.enter_service()
        with self.assertRaises(RuntimeError) as ctx1:
            mgr_mnt.patch_p1()
        self.assertIn("mounted", str(ctx1.exception).lower())
        self.assertNotIn(OP_P1_COMMIT, sess_mnt.ops_seen)
        mgr_mnt.shutdown()

        # 2. Low camera tmpfs -> refuse before staging windows
        sess_low = FakeCameraSession(self.p1_orig, dat4_ver="6.02", tmpfs_avail_bytes=1 * 1024 * 1024)
        mgr_low = ServiceManager(
            data_root=self.root / "data_low_tmpfs",
            session_factory=lambda: sess_low,
            inspect_p1_fn=inspect_fn,
            plan_bypass_fn=plan_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr_low.enter_service()
        with self.assertRaises(RuntimeError) as ctx2:
            mgr_low.patch_p1()
        self.assertIn("tmp_wbshd", str(ctx2.exception))
        self.assertNotIn(OP_P1_COMMIT, sess_low.ops_seen)
        mgr_low.shutdown()

    def test_restore_p1_rejects_oversized_file_before_reading_into_ram(self):
        sess = FakeCameraSession(self.p1_orig, dat4_ver="6.02")
        mgr = ServiceManager(
            data_root=self.root / "data_rst_big",
            session_factory=lambda: sess,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        # Sparse 40 MiB file (takes ~0 disk blocks, fails size guard instantly without RAM spike)
        fake_big = self.root / "BODYDATA.DAT"
        with fake_big.open("wb") as fh:
            fh.truncate(40 * 1024 * 1024)
        with self.assertRaises(ValueError) as ctx:
            mgr.restore_p1(fake_big)
        self.assertIn("BODYDATA.DAT", str(ctx.exception))
        mgr.shutdown()

    def test_keepalive_pings_while_idle_and_stability_test_is_read_only(self):
        sess = FakeCameraSession(self.p1_orig, dat4_ver="6.02")
        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        now = {"t": 0.0}

        def fake_clock():
            return now["t"]

        def fake_sleep(dt):
            now["t"] += dt

        mgr = ServiceManager(
            data_root=self.root / "data_ka",
            read_only=True,
            keepalive_interval_sec=0.04,
            session_factory=lambda: sess,
            inspect_p1_fn=inspect_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=fake_sleep,
            clock=fake_clock,
        )
        mgr.enter_service()
        # Wait briefly on real wall clock for keepalive thread to fire at least once
        deadline = time.monotonic() + 2.0
        while mgr.keepalive_pings < 2 and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertGreaterEqual(mgr.keepalive_pings, 2)

        res = mgr.stability_test(duration_sec=6.0, ping_interval_sec=2.0)
        self.assertTrue(res["ok"])
        self.assertFalse(res["wrote_camera"])
        self.assertGreaterEqual(res["pings_ok"], 3)
        self.assertNotIn(OP_WRITE_DAT4, sess.ops_seen)
        self.assertNotIn(OP_P1_COMMIT, sess.ops_seen)
        mgr.shutdown()


if __name__ == "__main__":
    unittest.main(verbosity=2)
