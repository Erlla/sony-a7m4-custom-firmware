"""Headless tests for GuiBridge, GUI module helpers, and the signed Apple Silicon .app bundle."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import plistlib
import queue
import subprocess
import tempfile
import threading
import unittest

from a7m4_mac.cli import run_service_host_socket
from a7m4_mac.gui import BG, GREEN, STRINGS, WHITE, format_bytes
from a7m4_mac.gui_bridge import GuiBridge, list_local_backups
from a7m4_mac.rpc_client import OP_P1_COMMIT
from a7m4_mac.service_manager import ServiceManager
from a7m4_mac.sleep_guard import SleepGuard

from tests.mock_usb import FakeCameraSession, make_ioreg_plist
from tests.test_bodydata_verify import _make_ufu_blob
from tests.test_rpc_and_faults import _fake_inspect_factory, _fake_plan_factory

PROJECT_ROOT = Path(__file__).resolve().parents[1]
APP_BUNDLE = PROJECT_ROOT / "dist/A7M4 Mac Tool.app"
CMD_LAUNCHER = PROJECT_ROOT / "dist/A7M4 Mac Tool.command"


def _drain_until_idle(ev_queue: queue.Queue, timeout: float = 5.0) -> list[tuple]:
    events: list[tuple] = []
    while True:
        item = ev_queue.get(timeout=timeout)
        events.append(item)
        if item[0] == "idle":
            return events


class GuiBridgeTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="a7m4-gui-test-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.p1_orig = b"\x11" * (300 * 1024)
        self.p1_cand = b"\x11" * 1024 + b"\x22" * 64 + b"\x11" * (300 * 1024 - 1088)

    def test_format_bytes_and_gui_import(self):
        self.assertEqual(format_bytes(512), "512 B")
        self.assertEqual(format_bytes(2048), "2.0 KiB")
        self.assertEqual(format_bytes(25 * 1024 * 1024), "25.0 MiB")
        self.assertEqual(format_bytes(2 * 1024**3), "2.00 GiB")
        # Exact Windows 1.04 palette & complete EN/ZH translation parity
        self.assertEqual((BG, WHITE, GREEN), ("#f3f5f1", "#ffffff", "#28654f"))
        self.assertEqual(set(STRINGS["en"].keys()), set(STRINGS["zh"].keys()))

    def test_list_local_backups_groups_by_body_and_selects_orig_default(self):
        bkp = self.root / "data_bkp/backups/body_a1b2c3d4"
        bkp.mkdir(parents=True)
        (bkp / "dat4_6.02_20261231T180000Z.orig").write_bytes(b"\x02\x06")
        (bkp / "p1_patched_20261231T180100Z_11111111.bin").write_bytes(b"patched")
        (bkp / "p1_orig_20261231T180000Z_00000000.bin").write_bytes(b"orig")
        (bkp / "p1_orig_20261231T180000Z_00000000.bin.sha256").write_text("0000  p1\n", encoding="utf-8")

        res = list_local_backups(self.root / "data_bkp", body_tag="body_a1b2c3d4")
        self.assertEqual(len(res["dat4"]), 1)
        self.assertEqual(res["dat4"][0]["version"], "6.02")
        self.assertEqual(len(res["p1"]), 2)
        self.assertIsNotNone(res["p1_default"])
        self.assertTrue(res["p1"][res["p1_default"]]["name"].startswith("p1_orig_"))

    def test_gui_bridge_doctor_and_verify_dat_unprivileged(self):
        bridge = GuiBridge(data_root=self.root / "data", elevate=False)
        self.addCleanup(bridge.shutdown)

        bridge.run_doctor(fetcher=lambda: make_ioreg_plist([]))
        evs = _drain_until_idle(bridge.events)
        fin = next(val for k, val in evs if k == "finished")
        self.assertTrue(fin["ok"])
        self.assertEqual(fin["result"]["capability"]["system"], "Darwin")

        blob = _make_ufu_blob([(b"DATV", b"0602"), (b"FDAT", b"payload" * 10)])
        dat = self.root / "BODYDATA.DAT"
        dat.write_bytes(blob)
        sha = hashlib.sha256(blob).hexdigest()

        bridge.run_verify_bodydata(dat, expected_sha256=sha, allow_small_fixture=True)
        evs2 = _drain_until_idle(bridge.events)
        fin2 = next(val for k, val in evs2 if k == "finished")
        self.assertTrue(fin2["ok"])
        self.assertEqual(fin2["result"]["status"], "VERIFIED")
        # Persistent GUI log must exist on disk so issues can always be inspected.
        self.assertTrue(bridge.latest_log_path.is_file())
        log_text = bridge.latest_log_path.read_text(encoding="utf-8")
        self.assertIn("BODYDATA.DAT status: VERIFIED", log_text)

    def test_gui_bridge_read_only_dry_run_and_outcome_unknown_over_unix_socket(self):
        inspect_fn = _fake_inspect_factory(self.p1_orig, self.p1_cand)
        plan_fn = _fake_plan_factory(self.p1_orig, self.p1_cand, inspect_fn)
        fault_next = {"commit_drop": False}

        def spawn_mock_host(sock_path, _err_log):
            # Capture current bridge safety_mode flags by reading from the closure
            mode = bridge.safety_mode
            ro = mode in ("read_only", "dry_run")
            dr = mode == "dry_run"

            def make_mgr(**kw):
                sess = FakeCameraSession(
                    self.p1_orig,
                    dat4_ver="6.02",
                    disconnect_on_op=OP_P1_COMMIT if fault_next["commit_drop"] else None,
                )
                return ServiceManager(
                    data_root=self.root / "host_state",
                    read_only=kw.get("read_only", ro),
                    dry_run=kw.get("dry_run", dr),
                    on_line=kw.get("on_line"),
                    on_progress=kw.get("on_progress"),
                    session_factory=lambda: sess,
                    inspect_p1_fn=inspect_fn,
                    plan_bypass_fn=plan_fn,
                    sleep_guard=SleepGuard(enabled=False),
                    sleep=lambda _: None,
                )

            threading.Thread(
                target=run_service_host_socket,
                args=(sock_path,),
                kwargs={"read_only": ro, "dry_run": dr, "manager_factory": make_mgr},
                daemon=True,
            ).start()

        bridge = GuiBridge(data_root=self.root / "gui_state", safety_mode="read_only", elevate=False, spawn_fn=spawn_mock_host)
        self.addCleanup(bridge.shutdown)

        # 1. Read-Only mode: enter_service succeeds, patch_p1 is physically blocked.
        bridge.run_service_command("enter_service")
        evs = _drain_until_idle(bridge.events)
        self.assertTrue(next(v for k, v in evs if k == "finished")["ok"])
        self.assertTrue(bridge.service_active)

        bridge.run_service_command("patch_p1")
        evs = _drain_until_idle(bridge.events)
        fin = next(v for k, v in evs if k == "finished")
        self.assertFalse(fin["ok"])
        self.assertIn("read-only", fin["error"].lower())

        # 2. Switch to Dry-Run mode: host restarts cleanly and simulates patch_p1 with 0 writes.
        bridge.set_safety_mode("dry_run")
        bridge.run_service_command("enter_service")
        _drain_until_idle(bridge.events)
        bridge.run_service_command("patch_p1")
        evs = _drain_until_idle(bridge.events)
        fin = next(v for k, v in evs if k == "finished")
        self.assertTrue(fin["ok"])
        self.assertTrue(fin["result"]["dry_run"])
        self.assertFalse(fin["result"]["wrote_camera"])

        # 3. Switch to Live mode and simulate USB unplug mid-commit -> bridge latches outcome_unknown!
        fault_next["commit_drop"] = True
        bridge.set_safety_mode("live")
        bridge.run_service_command("enter_service")
        _drain_until_idle(bridge.events)
        bridge.run_service_command("patch_p1")
        evs = _drain_until_idle(bridge.events)
        fin = next(v for k, v in evs if k == "finished")
        self.assertFalse(fin["ok"])
        self.assertIsNotNone(bridge.outcome_unknown)

    def test_gui_bridge_loads_persisted_latch_and_recovers_from_dead_socket(self):
        # 1. Pre-create outcome_unknown.lock.json and confirm a fresh GuiBridge loads it immediately
        data_root = self.root / "gui_persist"
        data_root.mkdir()
        (data_root / "outcome_unknown.lock.json").write_text(
            json.dumps({"operation": "patch_p1", "error": "prior unplug"}), encoding="utf-8"
        )
        spawn_count = {"n": 0}

        def spawn_flaky_then_healthy(sock_path, _err_log):
            spawn_count["n"] += 1
            if spawn_count["n"] == 1:
                # Connect, send ready, then immediately crash/close socket on first command!
                from a7m4_mac.admin_ipc import connect_service_host_socket

                def crash_worker():
                    conn, rfile, wfile = connect_service_host_socket(sock_path)
                    wfile.write(json.dumps({"event": "ready", "version": "test", "read_only": True, "dry_run": False}) + "\n")
                    wfile.flush()
                    rfile.readline()  # read first request, then die without replying!
                    for h in (wfile, rfile, conn):
                        h.close()

                threading.Thread(target=crash_worker, daemon=True).start()
            else:
                def make_mgr(**kw):
                    sess = FakeCameraSession(self.p1_orig, dat4_ver="6.02")
                    return ServiceManager(
                        data_root=data_root,
                        read_only=True,
                        on_line=kw.get("on_line"),
                        on_progress=kw.get("on_progress"),
                        session_factory=lambda: sess,
                        sleep_guard=SleepGuard(enabled=False),
                        sleep=lambda _: None,
                    )

                threading.Thread(
                    target=run_service_host_socket,
                    args=(sock_path,),
                    kwargs={"read_only": True, "manager_factory": make_mgr},
                    daemon=True,
                ).start()

        bridge = GuiBridge(data_root=data_root, safety_mode="read_only", elevate=False, spawn_fn=spawn_flaky_then_healthy)
        self.addCleanup(bridge.shutdown)
        self.assertIsNotNone(bridge.outcome_unknown)
        self.assertEqual(bridge.outcome_unknown["operation"], "patch_p1")

        # First call hits crashed helper -> fails cleanly AND discards dead socket
        bridge.run_service_command("status")
        evs1 = _drain_until_idle(bridge.events)
        self.assertFalse(next(v for k, v in evs1 if k == "finished")["ok"])

        # Second call automatically spawns a fresh healthy helper and succeeds!
        bridge.run_service_command("status")
        evs2 = _drain_until_idle(bridge.events)
        self.assertTrue(next(v for k, v in evs2 if k == "finished")["ok"])
        self.assertEqual(spawn_count["n"], 2)

        # 2. Unprivileged recover_usb skips elevation when no camera is connected
        bridge2 = GuiBridge(data_root=self.root / "gui_no_cam", safety_mode="read_only", elevate=True)
        self.addCleanup(bridge2.shutdown)
        bridge2.run_service_command("recover_usb", fetcher=lambda: make_ioreg_plist([]))
        evs3 = _drain_until_idle(bridge2.events)
        fin3 = next(v for k, v in evs3 if k == "finished")
        self.assertTrue(fin3["ok"])
        self.assertIn("nothing to restore", fin3["result"]["message"].lower())

        # 3. Doctor clears stale service_active badge when camera drops back to normal mode
        bridge2.service_active = True
        bridge2.run_doctor(fetcher=lambda: make_ioreg_plist([{"pid": 0x0DA5, "serial": "ABC"}]))
        _drain_until_idle(bridge2.events)
        self.assertFalse(bridge2.service_active)

    def test_guided_gui_layout_badges_mode_switch_and_language_toggle(self):
        import time
        import tkinter as tk
        from unittest import mock
        from a7m4_mac.gui import A7M4MacApp

        try:
            root = tk.Tk()
        except tk.TclError as err:
            self.skipTest(f"Tk display unavailable: {err}")
        root.withdraw()
        try:
            bridge = GuiBridge(data_root=self.root / "gui_tk", safety_mode="read_only", elevate=False)
            self.addCleanup(bridge.shutdown)
            with mock.patch("a7m4_mac.gui.messagebox.askokcancel", return_value=True), \
                 mock.patch("a7m4_mac.gui.messagebox.showwarning", side_effect=AssertionError("Unexpected warning")):
                app = A7M4MacApp(root, bridge=bridge)
                deadline = time.time() + 5.0
                while bridge.busy and time.time() < deadline:
                    time.sleep(0.02)
                root.update_idletasks()

                # Window fits comfortably on a 13" MacBook screen without horizontal/vertical clipping
                self.assertLessEqual(root.winfo_reqwidth(), 960)
                self.assertLessEqual(root.winfo_reqheight(), 860)

                # Step 3 unlock bar sits above Step A/B buttons in Read-Only mode
                step3_parent = app.ro_unlock_bar.master
                self.assertEqual(step3_parent.pack_slaves()[0], app.ro_unlock_bar)
                self.assertEqual(str(app.g_step3a_btn["state"]), "disabled")

                # Switching to dry_run hides unlock bar; switching back restores it in the right order
                app._quick_switch_mode("dry_run")
                root.update_idletasks()
                self.assertEqual(app.ro_unlock_bar.winfo_manager(), "")
                app._quick_switch_mode("read_only")
                root.update_idletasks()
                self.assertEqual(step3_parent.pack_slaves()[0], app.ro_unlock_bar)
                app._quick_switch_mode("dry_run")

                # Step 1 -> 2 -> 3 -> 4 badges & button unlocks
                bridge.service_active = True
                app._handle_finished({
                    "action": "enter_service", "ok": True,
                    "result": {"body_tag": "body_test1234", "worker_status": {"dat4_version": "6.02"}},
                })
                self.assertEqual(str(app.g_step3a_btn["state"]), "normal")
                self.assertEqual(str(app.g_step3b_btn["state"]), "normal")
                self.assertIn("✓", app.s1_badge_var.get())

                app._handle_finished({"action": "backup", "ok": True, "result": {}})
                self.assertIn("✓", app.s2_badge_var.get())

                app._handle_finished({"action": "set_version", "ok": True, "result": {"dat4": {"new_version": "6.00"}, "dry_run": True}})
                self.assertIn("Step A", app.s3_badge_var.get())
                app._handle_finished({"action": "patch_p1", "ok": True, "result": {"dry_run": True}})
                self.assertIn("✓", app.s3_badge_var.get())

                # Switching to Live mode resets Step 3 completion badges so dry-run doesn't look live
                app._quick_switch_mode("live")
                self.assertFalse(app.step3a_done)
                self.assertFalse(app.step3b_done)

                bridge.service_active = False
                app._handle_finished({"action": "recover_usb", "ok": True, "result": {}})
                self.assertIn("✓", app.s4_badge_var.get())

                # Errors auto-open the collapsible log drawer
                self.assertFalse(app.log_open)
                app._handle_finished({"action": "patch_p1", "ok": False, "error": "Simulated error"})
                self.assertTrue(app.log_open)
                app.toggle_log()
                self.assertFalse(app.log_open)

                # EN <-> ZH language toggle works across all widgets & tabs
                app.toggle_language()
                self.assertEqual(app.lang, "zh")
                app.toggle_language()
                self.assertEqual(app.lang, "en")
        finally:
            root.destroy()


class AppBundleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not APP_BUNDLE.is_dir():
            raise unittest.SkipTest("dist/A7M4 Mac Tool.app not built yet; run build_app.py first")

    def test_bundle_metadata_signature_and_usb_entitlements(self):
        plist = plistlib.loads((APP_BUNDLE / "Contents/Info.plist").read_bytes())
        self.assertEqual(plist["CFBundleExecutable"], "launch")
        self.assertIn("NSRemovableVolumesUsageDescription", plist)

        builder_src = (PROJECT_ROOT / "build_app.py").read_text(encoding="utf-8")
        self.assertNotIn('"--deep"', builder_src)

        v = subprocess.run(["codesign", "--verify", "--strict", str(APP_BUNDLE)], capture_output=True, text=True)
        self.assertEqual(v.returncode, 0, v.stderr)

        py = APP_BUNDLE / "Contents/Resources/Python/bin/python3"
        ent = subprocess.run(["codesign", "-d", "--entitlements", "-", str(py)], capture_output=True, text=True)
        blob = ent.stdout + ent.stderr
        self.assertEqual(ent.returncode, 0, blob)
        self.assertIn("com.apple.security.device.usb", blob)
        self.assertIn("com.apple.security.cs.disable-library-validation", blob)

    def test_bundle_manifest_and_cli_commands_work_standalone(self):
        app_dir = APP_BUNDLE / "Contents/Resources/App"
        manifest = json.loads((app_dir / "manifest.json").read_text(encoding="utf-8"))
        self.assertGreater(manifest["file_count"], 50)
        for rel, expected in manifest["files"].items():
            path = app_dir / rel
            self.assertTrue(path.is_file(), f"Missing manifest file: {rel}")
            self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), expected)

        doc = subprocess.run([str(CMD_LAUNCHER), "doctor"], capture_output=True, text=True, timeout=30)
        self.assertEqual(doc.returncode, 0, doc.stderr)
        data = json.loads(doc.stdout)
        self.assertTrue(data["ok"])
        self.assertTrue(data["assets"]["ok"])
        self.assertTrue(data["squashfs_tools_ok"])

        with tempfile.TemporaryDirectory() as tmp:
            blob = _make_ufu_blob([(b"DATV", b"0602"), (b"FDAT", b"ok" * 20)])
            dat = Path(tmp) / "BODYDATA.DAT"
            dat.write_bytes(blob)
            sha = hashlib.sha256(blob).hexdigest()
            ver = subprocess.run(
                [str(CMD_LAUNCHER), "verify-dat", str(dat), "--expected-sha256", sha, "--allow-small-fixture"],
                capture_output=True,
                text=True,
                timeout=30,
            )
            self.assertEqual(ver.returncode, 0, ver.stderr)
            self.assertEqual(json.loads(ver.stdout)["status"], "VERIFIED")


if __name__ == "__main__":
    unittest.main(verbosity=2)
