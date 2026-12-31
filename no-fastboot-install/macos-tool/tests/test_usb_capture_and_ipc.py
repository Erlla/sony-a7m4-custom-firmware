"""Tests for macOS USB capture fixes, error translation, fast-fail 0336 wait, and Unix-socket IPC."""
from __future__ import annotations

from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest

from a7m4_mac.admin_ipc import (
    ServiceHostStartupError,
    applescript_string,
    launch_service_host_over_socket,
    wrap_user_session,
)
from a7m4_mac.cli import run_service_host_socket
from a7m4_mac.constants import NORMAL_PID, SERVICE_PID
from a7m4_mac.senser_transport import LibusbCameraDriver, MacCameraSession
from a7m4_mac.usb_capture import (
    LIBUSB_ERROR_BUSY,
    LIBUSB_ERROR_NO_DEVICE,
    LIBUSB_ERROR_OTHER,
    LIBUSB_ERROR_TIMEOUT,
    MacUsbError,
    claim_probe,
    prepare_and_claim_interface,
    release_interface_to_os,
    unmount_sony_disks,
)

from tests.mock_usb import FakeUsbError, MockUsbDevice, MockUsbUtil, make_ioreg_plist


class _FakeCompleted:
    def __init__(self, rc: int, stdout: str = "", stderr: str = ""):
        self.returncode = rc
        self.stdout = stdout
        self.stderr = stderr


class UsbCaptureAndIpcTests(unittest.TestCase):
    def test_unmount_retries_then_succeeds(self):
        plist = make_ioreg_plist([{"pid": NORMAL_PID, "bsd_disks": ["disk9"]}])
        attempts = {"n": 0}

        def fake_run(cmd, **_kw):
            attempts["n"] += 1
            if attempts["n"] < 2:
                return _FakeCompleted(1, stderr="Resource busy")
            return _FakeCompleted(0, stdout="Unmount of all volumes on disk9 was successful")

        unmounted = unmount_sony_disks(
            NORMAL_PID,
            retries=3,
            retry_delay=0.0,
            fetcher=lambda: plist,
            run_cmd=fake_run,
            sleep=lambda _: None,
        )
        self.assertEqual(unmounted, ["disk9"])
        self.assertEqual(attempts["n"], 2)

    def test_unmount_fails_cleanly_when_permanently_busy(self):
        plist = make_ioreg_plist([{"pid": NORMAL_PID, "bsd_disks": ["disk9"]}])

        def always_busy(cmd, **_kw):
            return _FakeCompleted(1, stderr="Volume held by Photos")

        with self.assertRaises(MacUsbError) as ctx:
            unmount_sony_disks(
                NORMAL_PID,
                retries=2,
                retry_delay=0.0,
                fetcher=lambda: plist,
                run_cmd=always_busy,
                sleep=lambda _: None,
            )
        self.assertEqual(ctx.exception.code, "MACOS_DISK_UNMOUNT_BUSY")
        self.assertIn("disk9", str(ctx.exception))

    def test_no_stale_detached_cache_on_reconnect(self):
        plist = make_ioreg_plist([{"pid": NORMAL_PID, "bsd_disks": []}])
        util = MockUsbUtil()
        dev1 = MockUsbDevice(bus=1, address=4, pid=NORMAL_PID, kernel_active=True)
        dev2 = MockUsbDevice(bus=1, address=4, pid=NORMAL_PID, kernel_active=True)

        r1 = prepare_and_claim_interface(dev1, usb_util_mod=util, fetcher=lambda: plist, sleep=lambda _: None)
        r2 = prepare_and_claim_interface(dev2, usb_util_mod=util, fetcher=lambda: plist, sleep=lambda _: None)
        self.assertTrue(r1["detached"])
        # Critical regression test: second connect on the SAME (bus, address, pid) must still detach!
        self.assertTrue(r2["detached"])
        self.assertEqual(len(util.claimed), 2)

    def test_claim_probe_and_release_properly_dispose_resources(self):
        dev = MockUsbDevice(pid=NORMAL_PID, kernel_active=True)
        util = MockUsbUtil()
        plist = make_ioreg_plist([{"pid": NORMAL_PID, "bsd_disks": []}])

        class FakeCore:
            @staticmethod
            def find(**_kw):
                return [dev]

        res = claim_probe(
            NORMAL_PID,
            usb_core_mod=FakeCore,
            usb_util_mod=util,
            backend=object(),
            fetcher=lambda: plist,
            sleep=lambda _: None,
        )
        self.assertTrue(res["ok"])
        self.assertEqual(res["camera_commands"], 0)
        self.assertIn(dev, util.disposed)
        self.assertTrue(dev.kernel_active)  # reattached in finally

        util2 = MockUsbUtil()
        rel = release_interface_to_os(NORMAL_PID, usb_core_mod=FakeCore, usb_util_mod=util2, backend=object())
        self.assertTrue(rel["ok"])
        self.assertTrue(rel["reattached"])
        self.assertIn(dev, util2.disposed)

    def test_driver_translates_libusb_errors_on_read_write_and_ctrl(self):
        util = MockUsbUtil()
        # -99 on ctrl_transfer
        dev_ctrl = MockUsbDevice(ctrl_error=FakeUsbError("Other error", backend_error_code=LIBUSB_ERROR_OTHER))
        drv_ctrl = LibusbCameraDriver(dev_ctrl, skip_capture=True, usb_util_mod=util)
        with self.assertRaises(MacUsbError) as c1:
            drv_ctrl.vendorRequestOut(1, 14335, 55210)
        self.assertEqual(c1.exception.code, "MACOS_USB_TCC_DENIED")

        # -4 on read
        dev_rd = MockUsbDevice(read_error=FakeUsbError("No such device", backend_error_code=LIBUSB_ERROR_NO_DEVICE))
        drv_rd = LibusbCameraDriver(dev_rd, skip_capture=True, usb_util_mod=util)
        with self.assertRaises(MacUsbError) as c2:
            drv_rd.read(16)
        self.assertTrue(c2.exception.disconnected)
        self.assertEqual(c2.exception.code, "USB_DISCONNECTED")

        # -7 on write
        dev_wr = MockUsbDevice(write_error=FakeUsbError("Timeout", backend_error_code=LIBUSB_ERROR_TIMEOUT))
        drv_wr = LibusbCameraDriver(dev_wr, skip_capture=True, usb_util_mod=util)
        with self.assertRaises(MacUsbError) as c3:
            drv_wr.write(b"abc")
        self.assertTrue(c3.exception.timed_out)
        self.assertEqual(c3.exception.code, "USB_TIMEOUT")

        # -6 on claim_interface
        util_busy = MockUsbUtil(claim_error=FakeUsbError("Busy", backend_error_code=LIBUSB_ERROR_BUSY))
        dev_busy = MockUsbDevice(kernel_active=False)
        with self.assertRaises(MacUsbError) as c4:
            LibusbCameraDriver(dev_busy, usb_util_mod=util_busy, fetcher=lambda: make_ioreg_plist([]))
        self.assertEqual(c4.exception.code, "USB_BUSY")

    def test_service_transition_fast_fails_when_camera_reverts_to_0da5(self):
        """If camera drops and comes back as 0DA5 instead of 0336, fail in ~2s instead of 45s."""
        now = {"t": 0.0}
        step = {"n": 0}
        normal_dev = MockUsbDevice(pid=NORMAL_PID, kernel_active=False)
        util = MockUsbUtil()

        class FakeCore:
            @staticmethod
            def find(idProduct, **_kw):
                if idProduct == SERVICE_PID:
                    return []
                # Step 0: initial 0DA5 present; Step 1: disconnected; Step 2+: reverted to 0DA5
                if step["n"] == 0:
                    return [normal_dev]
                if step["n"] == 1:
                    return []
                return [normal_dev]

        def fake_sleep(dt):
            now["t"] += dt
            step["n"] += 1

        # Patch authenticate_with_fallback to succeed on 0DA5 immediately
        import a7m4_mac.senser_transport as st
        orig_auth = st.authenticate_with_fallback
        st.authenticate_with_fallback = lambda drv, primary, logger=None: ("first4", [])
        try:
            sess = MacCameraSession(
                attach_service_only=False,
                transition_timeout_s=45.0,
                usb_core_mod=FakeCore,
                usb_util_mod=util,
                backend=object(),
                sleep=fake_sleep,
                clock=lambda: now["t"],
            )
            with self.assertRaises(MacUsbError) as ctx:
                sess.__enter__()
            self.assertEqual(ctx.exception.code, "SERVICE_TRANSITION_REVERTED")
            # Failed fast (< 5s simulated) rather than waiting the full 45s timeout!
            self.assertLess(now["t"], 5.0)
        finally:
            st.authenticate_with_fallback = orig_auth

    def test_unix_socket_ipc_roundtrip_and_auto_exit_on_peer_close(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_dir = Path(tmp) / "ipc_ok"
            host_done = threading.Event()

            def spawn_in_thread(sock_path, _err_log):
                def target():
                    run_service_host_socket(sock_path, read_only=True)
                    host_done.set()

                threading.Thread(target=target, daemon=True).start()

            client, ready = launch_service_host_over_socket(
                run_dir, spawn_fn=spawn_in_thread, connect_timeout=5.0
            )
            self.assertEqual(ready["event"], "ready")
            self.assertTrue(ready["read_only"])

            resp = client.request_and_collect(1, "status")
            self.assertTrue(resp["ok"])
            self.assertTrue(resp["result"]["read_only"])

            # Simulate GUI crashing / closing socket abruptly without sending shutdown
            client.close()
            self.assertTrue(host_done.wait(timeout=3.0), "Service host did not auto-exit on peer socket close!")

    def test_unix_socket_ipc_does_not_deadlock_when_child_crashes_on_startup(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_dir = Path(tmp) / "ipc_crash"

            def spawn_crashing_child(_sock_path, err_log):
                err_log.write_text("Simulated fatal startup error: missing library\n", encoding="utf-8")
                # Child dies without connecting to the socket.

            t0 = time.monotonic()
            with self.assertRaises(ServiceHostStartupError) as ctx:
                launch_service_host_over_socket(
                    run_dir, spawn_fn=spawn_crashing_child, connect_timeout=0.3
                )
            elapsed = time.monotonic() - t0
            self.assertLess(elapsed, 2.0)
            self.assertIn("Simulated fatal startup error", str(ctx.exception))

    def test_applescript_utf8_and_launchctl_asuser(self):
        literal = applescript_string('/Applications/M4相机工具.app "test" \\ path')
        self.assertNotIn("\\u", literal)
        self.assertIn("M4相机工具.app", literal)
        wrapped = wrap_user_session("echo hi", uid=501)
        self.assertEqual(wrapped, "launchctl asuser 501 /bin/sh -c 'echo hi'")


if __name__ == "__main__":
    unittest.main(verbosity=2)
