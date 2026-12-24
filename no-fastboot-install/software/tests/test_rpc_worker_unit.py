"""Offline unit & mock-camera integration tests for M4 Camera Tool 1.04 RPC stack."""
from __future__ import annotations

import hashlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from contextlib import contextmanager
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

SOFTWARE = Path(__file__).resolve().parents[1]
for rel in ("app", "app/workflow", "app/rpc_worker", "app/ui", "app/provider"):
    p = str(SOFTWARE / rel)
    if p not in sys.path:
        sys.path.insert(0, p)

import build_worker
import rpc_client
import toolbox_engine
import version_bcd


class VersionBcdTests(unittest.TestCase):
    def test_roundtrip_and_ordering(self):
        for text, expected_hex in (("6.00", "00 06"), ("6.01", "01 06"), ("6.02", "02 06"), ("0.00", "00 00"), ("9.99", "99 09")):
            raw = version_bcd.encode_bcd(text)
            self.assertEqual(version_bcd.to_hex(raw), expected_hex)
            self.assertEqual(version_bcd.decode_bcd(raw), text)
        self.assertGreater(version_bcd.version_tuple("6.02"), version_bcd.version_tuple("6.00"))
        self.assertGreater(version_bcd.version_tuple("6.01"), version_bcd.version_tuple("6.00"))

    def test_invalid_inputs_rejected(self):
        for bad in ("10.00", "6.0", "6.001", "a.bc", "-1.00", ""):
            with self.assertRaises(ValueError):
                version_bcd.encode_bcd(bad)
        for bad_raw in (b"\x00", b"\x00\x06\x00", b"\x0a\x06", b"\x00\x16"):
            with self.assertRaises(ValueError):
                version_bcd.decode_bcd(bad_raw)


class TemplateAuditTests(unittest.TestCase):
    def test_precompiled_template_elf_and_slot_patch(self):
        tpl = (SOFTWARE / "app/rpc_worker/libJit_template.so").read_bytes()
        audit = build_worker.audit_template_elf(tpl)
        self.assertTrue(audit["has_dt_init"])
        self.assertEqual(audit["dt_needed"], 0)
        self.assertEqual(audit["reloc_types"], [1027])
        self.assertEqual(audit["dynsyms"], ["_init", "g_boot_cfg"])
        self.assertLessEqual(audit["bytes"], rpc_client.MAX_JIRITSU_UPLOAD)
        self.assertTrue(rpc_client.is_own_stale_library(tpl))
        self.assertFalse(rpc_client.is_own_stale_library(b"\x7fELF" + b"\x00" * 512))

        nonce = bytes.fromhex("0123456789abcdef0123456789abcdef")
        job_dir = "/tmp_wbshd/m4rpc_" + nonce.hex()
        patched = rpc_client.patch_bootstrap_template(tpl, nonce, job_dir, 450)
        self.assertEqual(len(patched), len(tpl))
        off = audit["boot_config_offset"]
        self.assertEqual(patched[:off], tpl[:off])
        self.assertEqual(patched[off + 128:], tpl[off + 128:])
        magic, got_nonce, got_dir, got_hex, got_tout = rpc_client.BOOT_CFG_STRUCT.unpack(patched[off:off + 128])
        self.assertEqual(magic, rpc_client.BOOT_CFG_MAGIC)
        self.assertEqual(got_nonce, nonce)
        self.assertEqual(got_dir.rstrip(b"\x00").decode(), job_dir)
        self.assertEqual(got_hex.rstrip(b"\x00").decode(), nonce.hex())
        self.assertEqual(got_tout.rstrip(b"\x00").decode(), "450")


class _FakeCameraError(RuntimeError):
    def __init__(self, status):
        self.status = status
        super().__init__(f"status={status:#x}")


class FakeCameraSession:
    """In-memory deterministic A7M4 Jiritsu + RPC worker simulator."""

    def __init__(self, p1_bytes: bytes, dat4_ver: str = "6.02", *, sd_error: int = 0, sd_flags: int = 1,
                 names=("cnflasha1", "cnflasha2", "cnflasha8"), fail_read_at: int | None = None,
                 changing: bool = False, setting_mounted: bool = True):
        self.wire = type("W", (), {"healthy": True})()
        self.files: dict[str, bytes] = {}
        self.selected: str | None = None
        self.p1 = bytearray(p1_bytes)
        self.dat4 = bytearray(version_bcd.encode_bcd(dat4_ver))
        self.sd_error = sd_error
        self.sd_flags = sd_flags
        self.names = names
        self.fail_read_at = fail_read_at
        self.changing = changing
        self.setting_mounted = setting_mounted
        self.targets: list[str] = []
        self.job_dir: str | None = None
        self.nonce: bytes | None = None
        self.expected_seq = 1
        self.ops_seen: list[int] = []
        self.exit_called = False

    def _norm(self, path: str) -> str:
        if path.startswith("/tmp/jiritsu/../.."):
            return path[len("/tmp/jiritsu/../.."):]
        return path

    def _select(self, path: str) -> None:
        self.selected = self._norm(path)

    def _read_selected(self, maximum: int) -> bytes:
        assert self.selected is not None
        if self.selected not in self.files:
            raise _FakeCameraError(rpc_client.MISSING_STATUS)
        return self.files[self.selected][:maximum]

    def _jiritsu(self, command: int, body: bytes) -> bytes:
        assert self.selected is not None
        if command == 18:
            self.files.pop(self.selected, None)
            return b""
        if command == 16:
            assert body[:3] == b"\x00\xff\x00"
            payload = body[3:]
            if self.selected == "/tmp/jiritsu/libJit.so":
                self._handle_libjit_load(payload)
            else:
                self.files[self.selected] = payload
                if self.job_dir and self.selected == f"{self.job_dir}/req":
                    self._handle_rpc(payload)
            return b""
        raise AssertionError(f"Unexpected jiritsu command {command}")

    def _handle_libjit_load(self, blob: bytes) -> None:
        off = blob.find(rpc_client.BOOT_CFG_MAGIC)
        assert off >= 0
        _, nonce, job_dir_b, _, _ = rpc_client.BOOT_CFG_STRUCT.unpack(blob[off:off + 128])
        self.nonce = nonce
        self.job_dir = job_dir_b.rstrip(b"\x00").decode()
        self.expected_seq = 1
        self.files[f"{self.job_dir}/launch"] = rpc_client.LAUNCH_STRUCT.pack(
            rpc_client.LAUNCH_MAGIC, nonce, 1, 3, 0, 0, 1234, 0, 2000, 2000, 0, 64 * 1024 * 1024
        )
        self.files[f"{self.job_dir}/ready"] = rpc_client.READY_STRUCT.pack(
            rpc_client.READY_MAGIC, nonce, 1, 0, 0, 2001, 1, 1234, 64 * 1024 * 1024,
            bytes(self.dat4), 1, 0, b"\x00\x00\x00\x00", len(self.p1)
        )

    def _handle_rpc(self, raw: bytes) -> None:
        magic, nonce, seq, op, offset, length, tgt_b, sha_a, sha_b, sha_c, flags, _, end_m = rpc_client.REQ_STRUCT.unpack(raw)
        assert magic == rpc_client.REQ_MAGIC and end_m == rpc_client.REQ_END_MAGIC and nonce == self.nonce
        assert seq == self.expected_seq
        self.expected_seq += 1
        self.ops_seen.append(op)
        target = tgt_b.rstrip(b"\x00").decode()

        err = 0
        data_len = 0
        total_size = 0
        extra1 = 0
        extra2 = 0
        rollback = 0
        r_flags = 0
        r_sha_a = b"\x00" * 32
        r_sha_b = b"\x00" * 32

        if op == rpc_client.OP_PING:
            r_flags = 3
            r_sha_a = bytes(self.dat4).ljust(32, b"\x00")
            total_size = len(self.p1)
            extra1 = 64 * 1024 * 1024
        elif op == rpc_client.OP_LIST_PARTITIONS:
            txt = (
                "===PARTITIONS===\n"
                "major minor #blocks name\n"
                f" 252 129 24512 {self.names[0]}\n"
                f" 252 2 65536 {self.names[1]}\n"
                f" 252 8 32768 {self.names[2]}\n"
                "\n===MOUNTINFO===\n"
                "10 1 252:2 / /setting rw,relatime - vfat /dev/nflasha2 rw\n"
            ).encode("utf-8")
            self.files[f"{self.job_dir}/out.bin"] = txt
            data_len = total_size = len(txt)
            r_sha_a = hashlib.sha256(txt).digest()
        elif op == rpc_client.OP_READ_BLOCK:
            if offset == 0:
                self.targets.append(target)
            if self.fail_read_at is not None and offset >= self.fail_read_at:
                raise _FakeCameraError(0x10000004)
            if target in self.names:
                total_size = len(self.p1)
                chunk = bytes(self.p1[offset:offset + length])
                self.files[f"{self.job_dir}/out.bin"] = chunk
                data_len = len(chunk)
                r_sha_a = hashlib.sha256(chunk).digest()
            else:
                err = -40  # /dev/nflashaN is a link to cnflashaN; the worker opens with O_NOFOLLOW
        elif op == rpc_client.OP_HASH_BLOCK:
            total_size = len(self.p1)
            r_sha_a = hashlib.sha256(self.p1 + b"changed" * self.changing).digest()
        elif op == rpc_client.OP_WRITE_DAT4:
            exp_old, new_v = sha_a[:2], sha_a[2:4]
            if not self.setting_mounted:
                err = -19
            elif bytes(self.dat4) != exp_old:
                err = -84
                r_sha_a = bytes(self.dat4).ljust(32, b"\x00")
            elif bytes(self.dat4) == new_v:
                r_flags = 1
                r_sha_a = (bytes(self.dat4) + bytes(self.dat4)).ljust(32, b"\x00")
            else:
                old = bytes(self.dat4)
                self.dat4[:] = new_v
                r_flags = 2
                extra1 = 2
                r_sha_a = (old + new_v).ljust(32, b"\x00")
        elif op == rpc_client.OP_P1_COMMIT:
            tbl = self.files[f"{self.job_dir}/p1_table"]
            assert hashlib.sha256(tbl).digest() == sha_a
            assert hashlib.sha256(self.p1).digest() == sha_b
            r_sha_a = sha_b
            for i in range(offset):
                w_off, w_len, b_sha, a_sha = rpc_client.ROW_STRUCT.unpack_from(tbl, i * 80)
                pkt = self.files[f"{self.job_dir}/w{i:04d}"]
                bef, aft = pkt[:w_len], pkt[w_len:]
                assert hashlib.sha256(bef).digest() == b_sha
                assert hashlib.sha256(aft).digest() == a_sha
                assert bytes(self.p1[w_off:w_off + w_len]) == bef
                self.p1[w_off:w_off + w_len] = aft
                extra1 += 1
                extra2 += w_len
            r_sha_b = hashlib.sha256(self.p1).digest()
            assert r_sha_b == sha_c
            r_flags = 15
            total_size = len(self.p1)
        elif op == rpc_client.OP_DUMP_TO_SD:
            total_size = len(self.p1)
            if self.sd_error:
                err = self.sd_error
                r_flags = self.sd_flags
                diag = b"mmca1(32000M,exFAT,m=-19);"
                self.files[f"{self.job_dir}/out.bin"] = diag
                data_len = len(diag)
            else:
                path_b = f"SD(/dev/mmca1):/A7IV_BACKUP/{target}.bin".encode()
                self.files[f"{self.job_dir}/out.bin"] = path_b
                data_len = len(path_b)
                r_sha_a = hashlib.sha256(self.p1).digest()
                r_flags = self.sd_flags
        elif op == rpc_client.OP_EXIT:
            self.exit_called = True

        self.files[f"{self.job_dir}/resp"] = rpc_client.RESP_STRUCT.pack(
            rpc_client.RESP_MAGIC, nonce, seq, op, err, data_len, total_size,
            extra1, extra2, rollback, r_flags, r_sha_a, r_sha_b, b"\x00" * 40
        )


class RpcClientAndEngineTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="m4-rpc-test-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.tpl = (SOFTWARE / "app/rpc_worker/libJit_template.so").read_bytes()

    def test_worker_client_full_rpc_cycle(self):
        p1_orig = bytearray(b"A" * (512 * 1024 + 123))
        sess = FakeCameraSession(bytes(p1_orig), dat4_ver="6.02")
        # Plant own stale libJit.so to verify safe self-cleanup
        sess.files["/tmp/jiritsu/libJit.so"] = self.tpl

        with rpc_client.WorkerClient.bootstrap(sess, template_bytes=self.tpl, on_log=lambda _: None, sleep=lambda _: None) as client:
            self.assertEqual(client.initial_status["dat4_version"], "6.02")
            parts = client.list_partitions()
            self.assertEqual([p["name"] for p in parts], ["cnflasha1", "cnflasha2", "cnflasha8"])

            raw, rec = client.read_partition_bytes("cnflasha1")
            self.assertEqual(raw, bytes(p1_orig))
            self.assertTrue(rec["camera_hash_matched"])

            d_res = client.write_dat4("6.02", "6.00")
            self.assertEqual(d_res["new_version"], "6.00")
            self.assertFalse(d_res["no_change"])

            cand = bytearray(p1_orig)
            cand[100:116] = b"PATCHED_BYTES_16"
            win = dict(
                offset=100, length=16,
                before_bytes=bytes(p1_orig[100:116]),
                after_bytes=bytes(cand[100:116]),
                before_sha256=hashlib.sha256(p1_orig[100:116]).digest(),
                after_sha256=hashlib.sha256(cand[100:116]).digest(),
            )
            c_res = client.commit_p1_windows(bytes(p1_orig), bytes(cand), [win], evidence_dir=self.root)
            self.assertEqual(c_res["after_sha256"], hashlib.sha256(cand).hexdigest())
            self.assertTrue((self.root / "commit_intent.json").is_file())

            sd_res = client.dump_partition_to_sd("cnflasha1")
            self.assertIn("A7IV_BACKUP/cnflasha1.bin", sd_res["sd_path"])
        self.assertTrue(sess.exit_called)

    def test_refuses_third_party_stale_libjit_and_jbusy(self):
        sess = FakeCameraSession(b"X" * 4096)
        sess.files["/tmp/jbusy"] = b"1"
        with self.assertRaisesRegex(RuntimeError, "jbusy"):
            rpc_client.WorkerClient.bootstrap(sess, template_bytes=self.tpl, on_log=lambda _: None, sleep=lambda _: None)

        sess.files.pop("/tmp/jbusy")
        sess.files["/tmp/jiritsu/libJit.so"] = b"\x7fELF" + b"\x00" * 512
        with self.assertRaisesRegex(RuntimeError, "非本工具"):
            rpc_client.WorkerClient.bootstrap(sess, template_bytes=self.tpl, on_log=lambda _: None, sleep=lambda _: None)

    def test_oneclick_single_session_end_to_end(self):
        p1_orig = b"\x11" * (300 * 1024)
        p1_cand = b"\x11" * 1024 + b"\x22" * 64 + b"\x11" * (300 * 1024 - 1088)
        sess = FakeCameraSession(p1_orig, dat4_ver="6.02")

        class FakeProvider:
            def check(self): return dict(passed=True)
            def preflight(self, folder): pass
            def bind(self, folder): pass
            @contextmanager
            def session(self, folder):
                yield sess
            def restore(self, folder, confirmation=False):
                return "VERIFIED"

        def fake_inspect(raw):
            patched = raw == p1_cand
            return dict(
                lineage="stock",
                trust_state="stock_key_version_true" if patched else "stock_key_gate",
                trust_label="已四点放行" if patched else "官方原厂",
                bypass_ready=patched,
                p1_sha256=hashlib.sha256(raw).hexdigest(),
                bytes=len(raw),
                key_sha256="0" * 64,
                initrd_sha256="1" * 64,
                p1chksum_valid=True,
            )

        def fake_plan_bypass(raw, work_dir):
            win = dict(
                offset=1024, length=64,
                before_bytes=p1_orig[1024:1088],
                after_bytes=p1_cand[1024:1088],
                before_sha256=hashlib.sha256(p1_orig[1024:1088]).digest(),
                after_sha256=hashlib.sha256(p1_cand[1024:1088]).digest(),
            )
            return dict(
                mode="bypass", lineage="stock",
                before=fake_inspect(p1_orig), after=fake_inspect(p1_cand),
                original_p1=p1_orig, candidate_p1=p1_cand,
                windows=[win], changed_bytes=64, no_change=False,
            )

        with patch.object(toolbox_engine, "backups_root", return_value=self.root / "backups"), \
             patch.object(toolbox_engine, "inspect_p1", side_effect=fake_inspect), \
             patch.object(toolbox_engine, "plan_bypass", side_effect=fake_plan_bypass), \
             patch.object(toolbox_engine.flow_state, "PRIVATE", self.root / "workflow"), \
             patch.object(toolbox_engine.flow_state, "POINTER", self.root / "workflow/flow.json"), \
             patch("standalone_usb_restore.require_clear", return_value=None):
            (self.root / "backups").mkdir()
            (self.root / "workflow/flows").mkdir(parents=True)
            result = toolbox_engine.run_oneclick(
                ready=True,
                target_version="6.00",
                auto_restore_usb=True,
                provider_factory=FakeProvider,
                template_bytes=self.tpl,
            )

        self.assertEqual(result["phase"], "COMPLETE")
        self.assertTrue(result["ready_for_camera_install"])
        self.assertEqual(result["dat4_before"], "6.02")
        self.assertEqual(result["dat4_version"], "6.00")
        self.assertTrue(result["firmware_written"])
        self.assertTrue(result["normal_usb_restored"])
        self.assertEqual(version_bcd.decode_bcd(bytes(sess.dat4)), "6.00")
        self.assertEqual(bytes(sess.p1), p1_cand)
        self.assertTrue(Path(result["p1_backup_path"]).is_file())
        self.assertTrue(Path(result["dat4_backup_path"]).is_file())

    def test_oneclick_aborts_before_any_write_on_incompatible_p1(self):
        p1_orig = b"\x33" * (200 * 1024)
        sess = FakeCameraSession(p1_orig, dat4_ver="6.02")

        class FakeProvider:
            def check(self): return dict(passed=True)
            def preflight(self, folder): pass
            def bind(self, folder): pass
            @contextmanager
            def session(self, folder):
                yield sess
            def restore(self, folder, confirmation=False):
                return "VERIFIED"

        with patch.object(toolbox_engine, "backups_root", return_value=self.root / "backups"), \
             patch.object(toolbox_engine, "inspect_p1", side_effect=ValueError("不兼容的更新器镜像")), \
             patch.object(toolbox_engine.flow_state, "PRIVATE", self.root / "workflow"), \
             patch.object(toolbox_engine.flow_state, "POINTER", self.root / "workflow/flow.json"), \
             patch("standalone_usb_restore.require_clear", return_value=None):
            (self.root / "backups").mkdir(exist_ok=True)
            (self.root / "workflow/flows").mkdir(parents=True, exist_ok=True)
            with self.assertRaisesRegex(ValueError, "不兼容"):
                toolbox_engine.run_oneclick(
                    ready=True,
                    target_version="6.00",
                    auto_restore_usb=False,
                    provider_factory=FakeProvider,
                    template_bytes=self.tpl,
                )

        # Neither dat4 nor p1 may be touched on incompatible camera firmware.
        self.assertEqual(version_bcd.decode_bcd(bytes(sess.dat4)), "6.02")
        self.assertEqual(bytes(sess.p1), p1_orig)
        self.assertNotIn(rpc_client.OP_WRITE_DAT4, sess.ops_seen)
        self.assertNotIn(rpc_client.OP_P1_COMMIT, sess.ops_seen)
        self.assertEqual(self._saved_phase(), "READ_REJECTED_COMPLETE")

    def _saved_phase(self) -> str:
        root = self.root / "workflow"
        flow = json.loads((root / "flow.json").read_text("utf-8"))["flow"]
        return json.loads((root / "flows" / flow / "flow.json").read_text("utf-8"))["phase"]

    def _run_oneclick_failing_in(self, method: str):
        p1_orig = b"\x33" * (200 * 1024)
        sess = FakeCameraSession(p1_orig, dat4_ver="6.02")

        class FakeProvider:
            def check(self): return dict(passed=True)
            def preflight(self, folder): pass
            def bind(self, folder): pass
            @contextmanager
            def session(self, folder):
                yield sess

        with patch.object(toolbox_engine, "backups_root", return_value=self.root / "backups"), \
             patch.object(toolbox_engine, "inspect_p1", return_value=dict(
                 trust_label="官方原厂", lineage="stock", trust_state="stock_key_gate", bypass_ready=False)), \
             patch.object(rpc_client.WorkerClient, method, side_effect=OSError("USB timeout")), \
             patch.object(toolbox_engine.flow_state, "PRIVATE", self.root / "workflow"), \
             patch.object(toolbox_engine.flow_state, "POINTER", self.root / "workflow/flow.json"), \
             patch("standalone_usb_restore.require_clear", return_value=None), \
             self.assertRaisesRegex(OSError, "USB timeout"):
            (self.root / "backups").mkdir(exist_ok=True)
            toolbox_engine.run_oneclick(provider_factory=FakeProvider, template_bytes=self.tpl)
        return sess

    def test_oneclick_read_failure_before_any_write_lets_the_user_restore_usb(self):
        sess = self._run_oneclick_failing_in("read_partition_bytes")
        self.assertNotIn(rpc_client.OP_WRITE_DAT4, sess.ops_seen)
        self.assertNotIn(rpc_client.OP_P1_COMMIT, sess.ops_seen)
        self.assertEqual(self._saved_phase(), "READ_REJECTED_COMPLETE")

    def test_oneclick_failure_once_a_write_may_have_started_still_needs_review(self):
        self._run_oneclick_failing_in("write_dat4")
        self.assertEqual(self._saved_phase(), "REVIEW_REQUIRED")

    def test_set_version_and_backups_sd_and_pc(self):
        p1_orig = b"\x55" * (300 * 1024)
        sess = FakeCameraSession(p1_orig, dat4_ver="6.02")

        class FakeProvider:
            def check(self): return dict(passed=True)
            def preflight(self, folder): pass
            def bind(self, folder): pass
            @contextmanager
            def session(self, folder):
                yield sess
            def restore(self, folder, confirmation=False):
                return "VERIFIED"

        with patch.object(toolbox_engine, "backups_root", return_value=self.root / "backups"), \
             patch("standalone_usb_restore.require_clear", return_value=None):
            (self.root / "backups").mkdir(exist_ok=True)
            ver_res = toolbox_engine.run_set_version(
                "6.00", auto_restore_usb=True, provider_factory=FakeProvider, template_bytes=self.tpl,
            )
            self.assertEqual(ver_res["dat4"]["old_version"], "6.02")
            self.assertEqual(ver_res["dat4"]["new_version"], "6.00")
            self.assertTrue(ver_res["normal_usb_restored"])

            sd_res = toolbox_engine.run_backup_sd(
                ["cnflasha1"], auto_restore_usb=False, provider_factory=FakeProvider, template_bytes=self.tpl,
            )
            self.assertEqual(len(sd_res["backups"]), 1)
            self.assertIn("A7IV_BACKUP/cnflasha1.bin", sd_res["backups"][0]["sd_path"])
            self.assertEqual(sd_res["backups"][0]["sha256"], hashlib.sha256(p1_orig).hexdigest())

            pc_res = toolbox_engine.run_backup_pc(
                ["cnflasha1"], output_dir=self.root / "pc_dumps", auto_restore_usb=False,
                provider_factory=FakeProvider, template_bytes=self.tpl,
            )
            self.assertEqual(len(pc_res["backups"]), 1)
            out_file = Path(pc_res["backups"][0]["local_path"])
            self.assertTrue(out_file.is_file())
            self.assertEqual(out_file.read_bytes(), p1_orig)
            self.assertTrue(pc_res["backups"][0]["camera_hash_matched"])

    def _backup_to_pc(self, kind, session, names):
        """One backup through the window's service mode or the Agent action; returns its folder and result."""
        import service_session

        class FakeProvider:
            def preflight(self, folder): pass
            def bind(self, folder): pass
            @contextmanager
            def session(self, folder):
                yield session

        folder = Path(tempfile.mkdtemp(dir=self.root))
        with patch.object(service_session, "operation_path", return_value=self.root / "runs"), \
             patch.object(toolbox_engine, "operation_path", return_value=self.root / "runs"), \
             patch.object(toolbox_engine, "backups_root", return_value=folder):
            try:
                if kind == "agent":
                    return folder, toolbox_engine.run_backup_pc(
                        names, output_dir=folder, auto_restore_usb=False,
                        provider_factory=FakeProvider, template_bytes=self.tpl)
                manager = service_session.ServiceManager(provider_factory=FakeProvider, template_bytes=self.tpl)
                manager.enter_service()
                return folder, manager.backup_pc(names, output_dir=str(folder))
            except (RuntimeError, ValueError, OSError) as error:
                return folder, error

    def test_stopped_pc_backup_leaves_no_file_that_looks_complete(self):
        content = b"\x55" * (700 * 1024)
        for kind in ("service", "agent"):
            for stop in (dict(fail_read_at=512 * 1024), dict(changing=True)):
                with self.subTest(kind=kind, stop=stop):
                    folder, error = self._backup_to_pc(kind, FakeCameraSession(content, **stop), ["cnflasha1"])
                    self.assertIsInstance(error, RuntimeError)
                    self.assertEqual([path.suffix for path in folder.iterdir()], [".partial"])

    def test_verified_backup_survives_a_locked_file(self):
        import state_io
        content = b"\x55" * (300 * 1024)
        in_use = OSError(13, "used by another process")
        in_use.winerror = 32
        errors, rename = [in_use], state_io._replace_once

        def locked_once(source, target):
            if errors:
                raise errors.pop()
            rename(source, target)

        with patch.object(state_io, "_replace_once", side_effect=locked_once):
            folder, result = self._backup_to_pc("service", FakeCameraSession(content), ["cnflasha1"])
            self.assertEqual(Path(result["backups"][0]["local_path"]).read_bytes(), content)
        with patch.object(state_io, "_replace_once", side_effect=PermissionError("folder is read-only")):
            folder, error = self._backup_to_pc("agent", FakeCameraSession(content), ["cnflasha1"])
            self.assertIsInstance(error, PermissionError)
            self.assertEqual([path.read_bytes() for path in folder.iterdir()], [content])

    def test_backup_is_on_disk_before_it_gets_its_name_and_never_replaces_another(self):
        import state_io
        steps, sync, rename = [], os.fsync, state_io._replace_once
        with patch.object(toolbox_engine, "file_stamp", return_value="20260101_000000"), \
             patch.object(os, "fsync", side_effect=lambda fd: (steps.append(("sync", os.fstat(fd).st_size)), sync(fd))), \
             patch.object(state_io, "_replace_once", side_effect=lambda *paths: (steps.append("name"), rename(*paths))):
            folder, result = self._backup_to_pc("agent", FakeCameraSession(b"\x55" * 1024), ["cnflasha1"])
            first = Path(result["backups"][0]["local_path"])
            self.assertEqual(steps[:2], [("sync", 1024), "name"])
            self.assertEqual(Path(str(first) + ".sha256").read_text("utf-8"), f"{hashlib.sha256(first.read_bytes()).hexdigest()}  {first.name}\n")
            with self.assertRaises(FileExistsError):
                toolbox_engine.save_partition(None, "cnflasha1", folder, None)
        self.assertEqual(first.read_bytes(), b"\x55" * 1024)

    def test_backup_uses_the_partition_names_of_this_body(self):
        wanted = ["cnflasha1", "nflasha2", "nflasha8"]
        for kind in ("service", "agent"):
            for names in (("cnflasha1", "nflasha2", "nflasha8"), ("cnflasha1", "cnflasha2", "cnflasha8")):
                with self.subTest(kind=kind, names=names):
                    session = FakeCameraSession(b"\x55" * 1024, names=names)
                    folder, result = self._backup_to_pc(kind, session, wanted)
                    self.assertEqual([row["partition"] for row in result["backups"]], list(names))
                    self.assertEqual(session.targets, list(names))
                    self.assertEqual(sorted(p.name.split("_")[0] for p in folder.glob("*.bin")), sorted(names))
            with self.subTest(kind=kind, names="p1 is only listed as nflasha1"):
                session = FakeCameraSession(b"\x55" * 1024, names=("nflasha1", "nflasha2", "nflasha8"))
                folder, error = self._backup_to_pc(kind, session, wanted)
                self.assertRegex(str(error), "cnflasha1")
                self.assertEqual(session.targets, [])
                self.assertEqual(list(folder.iterdir()), [])

    def test_sd_backup_uses_the_partition_names_of_this_body(self):
        session = FakeCameraSession(b"\x55" * 1024, names=("cnflasha1", "cnflasha2", "cnflasha8"))
        with rpc_client.WorkerClient.bootstrap(session, template_bytes=self.tpl, on_log=lambda _: None) as client, \
             patch.object(toolbox_engine, "operation_path", return_value=self.root / "runs"), \
             patch.object(toolbox_engine, "_open_rpc_session", side_effect=lambda provider, folder, work, **_: work(client, folder)):
            result = toolbox_engine.run_backup_sd(["cnflasha1", "nflasha2"], auto_restore_usb=False, provider_factory=object)
        self.assertEqual([row["partition"] for row in result["backups"]], ["cnflasha1", "cnflasha2"])

    def test_partition_list_explains_the_names_of_a_running_camera(self):
        listing = "major minor #blocks name\n 252 130 20480 cnflasha2\n 252 135 8192 cnflasha7\n 252 148 8192 cnflasha20\n"
        mounts = "===MOUNTINFO===\n10 1 252:130 / /setting rw,relatime - vfat /dev/nflasha2 rw\n"
        rows = rpc_client.parse_partition_manifest(listing + mounts)
        self.assertEqual([(row["name"], row["mount_point"]) for row in rows], [("cnflasha2", "/setting"), ("cnflasha7", None), ("cnflasha20", None)])
        self.assertEqual([row["description"].split()[0] for row in rows], ["p2", "p7", "eMMC"])

    def test_version_change_says_when_the_settings_partition_is_not_mounted(self):
        session = FakeCameraSession(b"\x55" * 1024, setting_mounted=False)
        with rpc_client.WorkerClient.bootstrap(session, template_bytes=self.tpl, on_log=lambda _: None) as client:
            with self.assertRaises(RuntimeError) as error:
                client.write_dat4("6.02", "6.00")
        self.assertRegex(str(error.exception), "没有在 /setting 挂载设置分区.*没有修改")
        self.assertNotIn("机身", str(error.exception))

    def test_unrecognised_p1_is_kept_but_is_not_called_original(self):
        original, damaged = b"\x11" * 1024, b"\x33" * 1024

        def state(raw):
            if raw == damaged:
                raise ValueError("p1chksum mismatch")
            return dict(trust_state="stock_key_gate")

        folder = self.root / "backups"
        folder.mkdir()
        with patch.object(toolbox_engine, "backups_root", return_value=folder), \
             patch.object(toolbox_engine, "inspect_p1", side_effect=state):
            saved = [toolbox_engine._save_p1_before_patch(raw, hashlib.sha256(raw).hexdigest(), "body_aabbccdd") for raw in (original, damaged)]
            os.utime(saved[0], (1, 1))
            listed = toolbox_engine.list_local_backups("body_aabbccdd")
        self.assertEqual([path.name.split("_2")[0] for path in saved], ["p1_orig", "p1_unrecognized"])
        self.assertEqual({path.parent for path in saved}, {folder / "body_aabbccdd"})
        self.assertEqual(saved[1].read_bytes(), damaged)
        self.assertEqual(listed["p1"][listed["p1_default"]]["name"], saved[0].name)

    def test_backup_of_an_already_patched_p1_is_not_named_original(self):
        import service_session
        patched = b"\x22" * (200 * 1024)

        def state(raw):
            return dict(lineage="stock", trust_state="stock_key_version_true", trust_label="已四点放行",
                        bypass_ready=raw == patched, p1_sha256=hashlib.sha256(raw).hexdigest())

        def plan(raw, work_dir):
            return dict(before=state(raw), after=state(raw), original_p1=raw, candidate_p1=raw, windows=[], changed_bytes=0, no_change=True)

        def provider():
            session = FakeCameraSession(patched, dat4_ver="6.00")

            class FakeProvider:
                def check(self): return dict(passed=True)
                def preflight(self, folder): pass
                def bind(self, folder): pass
                @contextmanager
                def session(self, folder):
                    yield session
            return FakeProvider()

        def agent_oneclick():
            return toolbox_engine.run_oneclick(auto_restore_usb=False, provider_factory=provider, template_bytes=self.tpl)["p1_backup_path"]

        def agent_patch():
            return toolbox_engine.run_patch_p1(auto_restore_usb=False, provider_factory=provider, template_bytes=self.tpl)["p1_backup"]

        def desktop_patch():
            manager = service_session.ServiceManager(provider_factory=provider, template_bytes=self.tpl)
            manager.enter_service()
            return manager.patch_p1()["p1_backup"]

        (self.root / "backups").mkdir()
        with patch.object(toolbox_engine, "backups_root", return_value=self.root / "backups"), \
             patch.object(toolbox_engine.flow_state, "PRIVATE", self.root / "workflow"), \
             patch.object(toolbox_engine.flow_state, "POINTER", self.root / "workflow/flow.json"), \
             patch("standalone_usb_restore.require_clear", return_value=None), \
             patch.object(toolbox_engine, "inspect_p1", side_effect=state), \
             patch.object(toolbox_engine, "plan_bypass", side_effect=plan), \
             patch.object(service_session, "plan_bypass", side_effect=plan):
            for run in (agent_oneclick, agent_patch, desktop_patch):
                with self.subTest(run=run.__name__):
                    self.assertRegex(Path(run()).name, r"^p1_patched_\d{8}_\d{6}_[0-9a-f]{8}\.bin$")

    def test_p1_backup_is_only_named_original_without_any_bypass(self):
        cases = [("stock_key_gate", "p1_orig"), ("user_key_gate", "p1_orig"),
                 ("sd_signature_bypass", "p1_patched"), ("user_key_legacy_version_false", "p1_patched"),
                 ("stock_key_version_true", "p1_patched"), ("user_key_version_true", "p1_patched"),
                 (ValueError("unknown updater"), "p1_unrecognized"), (ImportError("missing module"), "p1_unrecognized")]
        with patch.object(toolbox_engine, "backups_root", return_value=self.root):
            for number, (state, prefix) in enumerate(cases):
                found = dict(side_effect=state) if isinstance(state, Exception) else dict(
                    return_value=dict(trust_state=state, bypass_ready=state.endswith("version_true")))
                with self.subTest(state=state), patch.object(toolbox_engine, "inspect_p1", **found):
                    saved = toolbox_engine._save_p1_before_patch(b"p1", f"{number:08x}")
                    self.assertEqual(saved.name.rsplit("_", 3)[0], prefix)
                    self.assertEqual(saved.read_bytes(), b"p1")

    def test_restore_list_only_preselects_an_original_of_the_connected_camera(self):
        names = ("body_aaaaaaaa/p1_orig_1.bin", "body_aaaaaaaa/p1_orig_2.bin", "body_aaaaaaaa/p1_patched_3.bin",
                 "body_bbbbbbbb/p1_patched_4.bin", "p1_orig_5.bin", "body_cccccccc/p1_orig_6.bin")
        for age, name in enumerate(names):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"x")
            os.utime(path, (1000 + age, 1000 + age))
        with patch.object(toolbox_engine, "backups_root", return_value=self.root):
            for body, wanted in (("body_aaaaaaaa", "p1_orig_2.bin"), ("body_bbbbbbbb", None), ("default", None), ("", None), (None, None)):
                with self.subTest(body=body):
                    found = toolbox_engine.list_local_backups(body)
                    self.assertEqual([item["name"] for item in found["p1"]], [Path(name).name for name in reversed(names)])
                    default = found["p1_default"]
                    self.assertEqual(default if default is None else found["p1"][default]["name"], wanted)

    def test_window_follows_the_connected_camera_but_keeps_a_manual_choice(self):
        try:
            import simple_app
        except ImportError as error:
            self.skipTest(f"no Tk: {error}")

        class Variable:
            value = ""
            def get(self): return self.value
            def set(self, value): self.value = value

        window = SimpleNamespace(body_tag="", p1_list_body=None, local_backups={}, dat4_combo={}, p1_combo={},
                                 dat4_backup_var=Variable(), p1_backup_var=Variable())

        def shown(body, choose=None):
            window.body_tag = body
            simple_app.App._load_local_backups_sync(window)
            if choose is not None:
                window.p1_backup_var.set(window.p1_combo["values"][choose])
            return window.p1_backup_var.get()

        def add(name, age):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"x")
            os.utime(path, (age, age))

        add("body_aaaaaaaa/p1_orig_1.bin", 1000)
        with patch.object(toolbox_engine, "backups_root", return_value=self.root):
            self.assertEqual(shown(""), "")  # nothing is connected yet
            self.assertIn("p1_orig_1.bin", shown("body_aaaaaaaa"))
            add("body_aaaaaaaa/p1_before_restore_2.bin", 2000)
            self.assertIn("p1_before_restore_2.bin", shown("body_aaaaaaaa", choose=0))
            add("body_aaaaaaaa/p1_orig_3.bin", 3000)
            self.assertIn("p1_before_restore_2.bin", shown("body_aaaaaaaa"))
            self.assertEqual(shown("body_bbbbbbbb"), "")
            add("body_bbbbbbbb/p1_orig_4.bin", 4000)
            self.assertIn("p1_orig_4.bin", shown("body_bbbbbbbb"))

    def test_p1_backup_gets_its_name_only_when_it_is_complete(self):
        raw = b"\x77" * 4096
        digest = hashlib.sha256(raw).hexdigest()
        with patch.object(toolbox_engine, "backups_root", return_value=self.root):
            with patch.object(os, "fsync", side_effect=OSError(28, "No space left on device")), self.assertRaises(OSError):
                toolbox_engine._save_p1_backup(raw, digest, prefix="p1_orig", body_tag="body_aabbccdd")
            folder = self.root / "body_aabbccdd"
            self.assertEqual([path.suffix for path in folder.iterdir()], [".partial"])
            self.assertEqual(toolbox_engine.list_local_backups("body_aabbccdd")["p1"], [])
            for path in folder.iterdir():
                path.unlink()
            on_disk, sync = [], os.fsync
            with patch.object(os, "fsync", side_effect=lambda fd: (on_disk.append(os.fstat(fd).st_size), sync(fd))):
                saved = toolbox_engine._save_p1_backup(raw, digest, prefix="p1_orig", body_tag="body_aabbccdd")
        self.assertEqual(on_disk, [len(raw)])
        self.assertEqual(saved.parent, folder)
        self.assertEqual(saved.read_bytes(), raw)
        self.assertEqual(sorted(path.name for path in folder.iterdir()), [saved.name, saved.name + ".sha256"])
        self.assertEqual((folder / (saved.name + ".sha256")).read_text("utf-8"), f"{digest}  {saved.name}\n")

    def test_multi_body_session_lock_and_per_body_backups(self):
        import provider as base_provider_mod
        cam_a = r"USB\VID_054C&PID_0DA5\CAMERA_A_001"
        cam_b = r"USB\VID_054C&PID_0DA5\CAMERA_B_002"
        sha_a = hashlib.sha256(cam_a.upper().encode()).hexdigest()
        sha_b = hashlib.sha256(cam_b.upper().encode()).hexdigest()

        p1 = base_provider_mod.Provider()
        p1.binding = dict(body_scope="any_single_ilce_7m4", camera_instance_sha256=sha_a)
        state_a = dict(normal_count=1, service_count=0, normal=[dict(instance=cam_a, status="OK")])
        state_b = dict(normal_count=1, service_count=0, normal=[dict(instance=cam_b, status="OK")])
        state_both = dict(normal_count=2, service_count=0, normal=[dict(instance=cam_a, status="OK"), dict(instance=cam_b, status="OK")])

        # Provider #1 locks onto Camera A for this operation
        self.assertEqual(p1.same_body(state_a)["instance"], cam_a)
        self.assertEqual(p1.current_body_tag(), sha_a[:8])
        # Mid-operation swap to Camera B is strictly rejected
        with self.assertRaisesRegex(ValueError, "机身变化"):
            p1.same_body(state_b)
        # Simultaneous 2 cameras are strictly rejected
        with self.assertRaises(ValueError):
            p1.same_body(state_both)

        # Fresh Provider #2 on the same computer smoothly locks onto Camera B
        p2 = base_provider_mod.Provider()
        p2.binding = dict(body_scope="any_single_ilce_7m4", camera_instance_sha256=sha_a)
        self.assertEqual(p2.same_body(state_b)["instance"], cam_b)
        self.assertEqual(p2.current_body_tag(), sha_b[:8])

        # Verify per-body backup grouping & listing
        with patch.object(toolbox_engine, "backups_root", return_value=self.root / "multi_backups"):
            (self.root / "multi_backups").mkdir(exist_ok=True)
            tag_a = toolbox_engine._provider_body_tag(p1)
            tag_b = toolbox_engine._provider_body_tag(p2)
            self.assertEqual(tag_a, f"body_{sha_a[:8]}")
            self.assertEqual(tag_b, f"body_{sha_b[:8]}")
            pa = toolbox_engine._save_dat4_backup("6.02", body_tag=tag_a)
            pb = toolbox_engine._save_dat4_backup("6.01", body_tag=tag_b)
            self.assertEqual(pa.parent.name, tag_a)
            self.assertEqual(pb.parent.name, tag_b)
            listed = toolbox_engine.list_local_backups()
            bodies = {item["body"]: item["version"] for item in listed["dat4"]}
            self.assertEqual(bodies[tag_a], "6.02")
            self.assertEqual(bodies[tag_b], "6.01")

    def test_persistent_service_manager_single_entry_multi_ops_and_independent_recover(self):
        import service_session
        p1_orig = b"\x11" * (300 * 1024)
        p1_cand = b"\x11" * 1024 + b"\x22" * 64 + b"\x11" * (300 * 1024 - 1088)
        sess = FakeCameraSession(p1_orig, dat4_ver="6.02")

        bind_calls = []
        session_opens = []
        restore_calls = []
        stop_calls = []

        class FakeProvider:
            def check(self): return dict(passed=True)
            def preflight(self, folder): pass
            def bind(self, folder): bind_calls.append(1)
            def current_body_tag(self): return "a1b2c3d4"
            @contextmanager
            def session(self, folder):
                session_opens.append(1)
                yield sess

        class FakeUsbMod:
            svc_count = 0
            @classmethod
            def service_device_count(cls): return cls.svc_count
            @classmethod
            def stop_existing_service(cls, ev):
                stop_calls.append(1)
                return True

        def fake_inspect(raw):
            patched = raw == p1_cand
            return dict(
                lineage="stock",
                trust_state="stock_key_version_true" if patched else "stock_key_gate",
                trust_label="已四点放行" if patched else "官方原厂",
                bypass_ready=patched,
                p1_sha256=hashlib.sha256(raw).hexdigest(),
                bytes=len(raw),
                key_sha256="0" * 64,
                initrd_sha256="1" * 64,
                p1chksum_valid=True,
            )

        def fake_plan_bypass(raw, work_dir):
            win = dict(
                offset=1024, length=64,
                before_bytes=p1_orig[1024:1088],
                after_bytes=p1_cand[1024:1088],
                before_sha256=hashlib.sha256(p1_orig[1024:1088]).digest(),
                after_sha256=hashlib.sha256(p1_cand[1024:1088]).digest(),
            )
            return dict(
                mode="bypass", lineage="stock",
                before=fake_inspect(p1_orig), after=fake_inspect(p1_cand),
                original_p1=p1_orig, candidate_p1=p1_cand,
                windows=[win], changed_bytes=64, no_change=False,
            )

        def fake_restore():
            restore_calls.append(1)
            return dict(phase="USB_RESTORE_COMPLETE", message="普通 USB 连接已恢复。")

        mgr = service_session.ServiceManager(
            provider_factory=FakeProvider,
            template_bytes=self.tpl,
            usb_session_mod=FakeUsbMod,
            standalone_restore=fake_restore,
        )

        # Before entering service mode, backup & flash must refuse and ask user to enter service mode
        with self.assertRaisesRegex(RuntimeError, "进入服务模式"):
            mgr.backup_pc(["cnflasha1"])
        with self.assertRaisesRegex(RuntimeError, "进入服务模式"):
            mgr.set_version("6.00")
        with self.assertRaisesRegex(RuntimeError, "进入服务模式"):
            mgr.patch_p1()

        with patch.object(toolbox_engine, "backups_root", return_value=self.root / "svc_backups"), \
             patch.object(service_session, "inspect_p1", side_effect=fake_inspect), \
             patch.object(service_session, "plan_bypass", side_effect=fake_plan_bypass), \
             patch.object(service_session.time, "sleep", lambda _: None):
            (self.root / "svc_backups").mkdir(exist_ok=True)
            # 1. Enter Service Mode ONCE
            enter_res = mgr.enter_service()
            self.assertTrue(enter_res["active"])
            self.assertEqual(enter_res["body_tag"], "body_a1b2c3d4")
            self.assertEqual(len(enter_res["partitions"]), 3)

            # 2. Run USB streaming backup, Flash Step 1 (set_version), and Flash Step 2 (patch_p1)
            #    ALL inside the SAME persistent service session!
            bak_res = mgr.backup_pc(["cnflasha1"])
            self.assertTrue(bak_res["active"])
            self.assertTrue(Path(bak_res["backups"][0]["local_path"]).is_file())

            s1_res = mgr.set_version("6.00")
            self.assertTrue(s1_res["active"])
            self.assertEqual(s1_res["dat4"]["new_version"], "6.00")

            s2_res = mgr.patch_p1()
            self.assertTrue(s2_res["active"])
            self.assertTrue(s2_res["p1"]["bypass_ready"])

            # Verify bind & session happened EXACTLY ONCE and camera did NOT exit service mode yet!
            self.assertEqual(len(bind_calls), 1)
            self.assertEqual(len(session_opens), 1)
            self.assertFalse(sess.exit_called)
            self.assertEqual(len(restore_calls), 0)

            # 3. Independently trigger Recover USB: cleanly exits worker + restores USBSTOR
            rec_res = mgr.recover_usb()
            self.assertFalse(rec_res["active"])
            self.assertTrue(rec_res["exited_service"])
            self.assertTrue(sess.exit_called)
            self.assertEqual(len(restore_calls), 1)

            # 4. Calling Recover USB again when NOT active (with stray PID 0336) still works independently!
            FakeUsbMod.svc_count = 1
            rec_res2 = mgr.recover_usb()
            self.assertTrue(rec_res2["exited_service"])
            self.assertEqual(len(stop_calls), 1)
            self.assertEqual(len(restore_calls), 2)

    def test_preflight_auto_confirms_benign_restore_volume_deadline_needs_review(self):
        import user_provider as up
        import driver_restart
        cam = r"USB\VID_054C&PID_0DA5\D07A504FBF6E"
        cam_sha = hashlib.sha256(cam.upper().encode()).hexdigest()
        snap_before = self.root / "snap_before"
        snap_after = self.root / "snap_after"
        snap_before.mkdir()
        snap_after.mkdir()
        (snap_before / "latest_Restore.json").write_text(json.dumps(dict(
            schema=1, run_id="50609ed0489a407c809084c31d2e059e", mode="Restore",
            status="NEEDS_REVIEW", error="Restore helper returned 1", device_mutation_started=True,
        )), encoding="utf-8")
        (snap_before / "Restore_auto_restore_result.private.json").write_text(json.dumps(dict(
            status="failed", uninstall_exit_code=0, port_cycle_attempts=1, port_cycle_count=1,
            error="USBSTOR/camera storage did not become accessible within the postcondition deadline.",
        )), encoding="utf-8")
        (snap_after / "latest_Restore.json").write_text(json.dumps(dict(
            schema=1, run_id="11111111111111111111111111111111", mode="Restore",
            status="RECOVERY_CONFIRMED", error=None, device_mutation_started=False,
        )), encoding="utf-8")

        state = dict(normal_count=1, service_count=0,
                     normal=[dict(instance=cam, service="USBSTOR", inf="usbstor.inf", status="OK")])
        prov = up.Provider()
        prov.binding = dict(body_scope="any_single_ilce_7m4", camera_instance_sha256=cam_sha)
        broker_calls = []

        def fake_host(action, folder, mode=None, **kw):
            broker_calls.append((action, mode))
            return 0, dict(mode="Restore", status="RECOVERY_CONFIRMED", run_id="11111111111111111111111111111111")

        enrollment = self.root / "enroll.json"
        enrollment.write_text("{}", encoding="utf-8")
        with patch.object(up, "ENROLLMENT", enrollment), \
             patch.object(driver_restart, "require_ready", return_value=None), \
             patch.object(prov, "wait_communication", return_value=(snap_before, state)), \
             patch.object(prov, "host", side_effect=fake_host), \
             patch.object(prov, "snapshot", return_value=(snap_after, state)), \
             patch.object(prov, "prepare_driver_trust", return_value=False):
            prov.preflight(self.root)

        self.assertEqual(broker_calls, [("Broker", "Restore")])

    def test_win_usb_driver_inf_filter_and_readiness(self):
        import win_usb_driver as wud
        inf_dir = self.root / "fake_inf"
        inf_dir.mkdir()
        # 1. Exact M4 normal INF using [Strings] macro -> MUST be matched
        (inf_dir / "oem10.inf").write_text(
            "[Standard.NTamd64]\n%DevName%=USB_Install, %DeviceID%\n[Strings]\n"
            'DevName="ILCE-7M4"\nDeviceID="USB\\VID_054C&PID_0DA5"\n',
            encoding="utf-8",
        )
        # 2. Exact M4 service INF literal -> MUST be matched
        (inf_dir / "oem11.inf").write_text(
            "[Standard.NTamd64]\n%DevName%=USB_Install, USB\\VID_054C&PID_0336\n",
            encoding="utf-8",
        )
        # 3. Shared INF targeting both M4 and another camera -> MUST NOT be matched!
        (inf_dir / "oem12.inf").write_text(
            "[Standard.NTamd64]\n%A%=USB_Install, USB\\VID_054C&PID_0DA5\n"
            "%B%=USB_Install, USB\\VID_054C&PID_0E8A\n",
            encoding="utf-8",
        )
        # 4. Non-Sony INF -> MUST NOT be matched!
        (inf_dir / "oem13.inf").write_text(
            "[Standard.NTamd64]\n%Dev%=USB_Install, USB\\VID_1234&PID_5678\n",
            encoding="utf-8",
        )

        found = wud.find_m4_oem_infs(inf_dir)
        self.assertEqual([f["name"] for f in found], ["oem10.inf", "oem11.inf"])
        self.assertTrue(wud.is_service_inf_staged(inf_dir))

        # Single camera on WinUSB + staged service INF -> ready with ZERO UAC!
        snap_ok = wud.inspect_camera_usb([
            dict(instance_id=r"USB\VID_054C&PID_0DA5\BODY1", vid="054c", pid="0da5", service="WinUSB", name="ILCE-7M4", status="OK", problem=0),
        ])
        ready, reason = wud.is_ready_for_service(snap_ok, inf_dir=inf_dir)
        self.assertTrue(ready)
        self.assertEqual(reason, "normal_and_service_ready")

        # USBSTOR needs driver switch
        snap_stor = wud.inspect_camera_usb([
            dict(instance_id=r"USB\VID_054C&PID_0DA5\BODY1", vid="054c", pid="0da5", service="USBSTOR", name="ILCE-7M4", status="OK", problem=0),
        ])
        ready2, reason2 = wud.is_ready_for_service(snap_stor, inf_dir=inf_dir)
        self.assertFalse(ready2)
        self.assertEqual(reason2, "normal_needs_driver")

        # Simultaneous 2 cameras rejected immediately
        with self.assertRaisesRegex(ValueError, "多台"):
            wud.inspect_camera_usb([
                dict(instance_id=r"USB\VID_054C&PID_0DA5\BODY1", vid="054c", pid="0da5", service="WinUSB", name="ILCE-7M4", status="OK", problem=0),
                dict(instance_id=r"USB\VID_054C&PID_0DA5\BODY2", vid="054c", pid="0da5", service="WinUSB", name="ILCE-7M4", status="OK", problem=0),
            ])


if __name__ == "__main__":
    unittest.main(verbosity=2)
