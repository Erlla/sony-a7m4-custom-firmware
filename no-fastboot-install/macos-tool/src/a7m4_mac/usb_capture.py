"""Reliable macOS USB interface capture & libusb error translation for ILCE-7M4.

Fixes all capture-layer bugs found in the third-party Mac port:
  * Removes the stale module-global ``_DETACHED`` cache (queries the live
    device handle every time so reconnects / 0DA5->0336->0DA5 work cleanly).
  * Retries ``diskutil unmountDisk`` with bounded backoff and fails cleanly
    with a clear message if Finder/Photos/Spotlight still holds the card open
    instead of detaching underneath active kernel I/O.
  * Explicitly claims interface 0 immediately after detaching.
  * Properly calls ``usb.util.dispose_resources(dev)`` (fixing the ``usb.core``
    AttributeError handle leak in the third-party helper).
  * Translates libusb errors consistently across read, write, and ctrl_transfer.
"""
from __future__ import annotations

import shutil
import subprocess
import sys
import time

from .constants import ALLOWED_PIDS, NORMAL_PID, SERVICE_PID, SONY_VID
from .iokit import enumerate_sony_cameras

# Standard libusb-1.0 error codes
LIBUSB_ERROR_IO = -1
LIBUSB_ERROR_ACCESS = -3
LIBUSB_ERROR_NO_DEVICE = -4
LIBUSB_ERROR_NOT_FOUND = -5
LIBUSB_ERROR_BUSY = -6
LIBUSB_ERROR_TIMEOUT = -7
LIBUSB_ERROR_PIPE = -9
LIBUSB_ERROR_OTHER = -99


class MacUsbError(RuntimeError):
    """Structured USB error with libusb code and disconnect/timeout flags."""

    def __init__(
        self,
        message: str,
        *,
        code: str = "USB_ERROR",
        backend_error_code: int | None = None,
        errno: int | None = None,
        disconnected: bool = False,
        timed_out: bool = False,
    ):
        super().__init__(message)
        self.code = code
        self.backend_error_code = backend_error_code
        self.errno = errno
        self.disconnected = disconnected
        self.timed_out = timed_out


def translate_usb_error(exc: Exception, *, operation: str = "USB transfer") -> Exception:
    """Convert raw PyUSB/libusb errors into actionable plain-English MacUsbErrors."""
    if isinstance(exc, MacUsbError):
        return exc
    backend_code = getattr(exc, "backend_error_code", None)
    err_no = getattr(exc, "errno", None)
    cls_name = type(exc).__name__

    if backend_code == LIBUSB_ERROR_OTHER:
        return MacUsbError(
            f"{operation} failed: macOS blocked USB interface access (LIBUSB_ERROR_OTHER / -99, "
            "IOUSBLib out of resources 0xe00002be). On macOS 15.3+, this happens when the privileged "
            "helper runs outside your GUI login session or lacks the com.apple.security.device.usb "
            "entitlement. Check System Settings -> Privacy & Security -> Accessories / USB, and run "
            "'a7m4-mac usb-probe' to verify.",
            code="MACOS_USB_TCC_DENIED",
            backend_error_code=backend_code,
            errno=err_no,
        )
    if backend_code == LIBUSB_ERROR_NO_DEVICE or err_no in (19,):  # ENODEV
        return MacUsbError(
            f"{operation} failed: the Sony A7 IV disconnected from USB (LIBUSB_ERROR_NO_DEVICE). "
            "Check the USB cable, avoid unpowered hubs, and confirm the camera is still powered on.",
            code="USB_DISCONNECTED",
            backend_error_code=backend_code,
            errno=err_no,
            disconnected=True,
        )
    if backend_code == LIBUSB_ERROR_TIMEOUT or cls_name == "USBTimeoutError" or err_no in (60, 110):
        return MacUsbError(
            f"{operation} timed out waiting for the camera (LIBUSB_ERROR_TIMEOUT).",
            code="USB_TIMEOUT",
            backend_error_code=backend_code,
            errno=err_no,
            timed_out=True,
        )
    if backend_code == LIBUSB_ERROR_ACCESS or err_no in (13,):  # EACCES
        return MacUsbError(
            f"{operation} failed: insufficient permissions (LIBUSB_ERROR_ACCESS). "
            "macOS requires administrator privileges to detach AppleUSBMassStorage and claim interface 0.",
            code="USB_PERMISSION_DENIED",
            backend_error_code=backend_code,
            errno=err_no,
        )
    if backend_code == LIBUSB_ERROR_BUSY or err_no in (16,):  # EBUSY
        return MacUsbError(
            f"{operation} failed: camera USB interface is busy (LIBUSB_ERROR_BUSY). "
            "Close Finder windows, Photos, Capture One, Lightroom, or Sony Imaging Edge and try again.",
            code="USB_BUSY",
            backend_error_code=backend_code,
            errno=err_no,
        )
    if backend_code == LIBUSB_ERROR_PIPE or err_no in (32,):  # EPIPE
        return MacUsbError(
            f"{operation} stalled on USB endpoint (LIBUSB_ERROR_PIPE): {exc}",
            code="USB_PIPE_STALL",
            backend_error_code=backend_code,
            errno=err_no,
        )
    if backend_code == LIBUSB_ERROR_IO:
        return MacUsbError(
            f"{operation} hit a low-level USB I/O error (LIBUSB_ERROR_IO): {exc}",
            code="USB_IO_ERROR",
            backend_error_code=backend_code,
            errno=err_no,
            disconnected=True,
        )
    return exc


def unmount_sony_disks(
    pid: int | None = NORMAL_PID,
    *,
    retries: int = 3,
    retry_delay: float = 0.6,
    fetcher=None,
    run_cmd=None,
    sleep=time.sleep,
    logger=None,
) -> list[str]:
    """Unmount (never eject) Sony camera mass-storage disks with bounded retries.

    Raises RuntimeError if a disk remains mounted and busy after all retries,
    preventing ``detach_kernel_driver`` from colliding with active macOS I/O.
    """
    if sys.platform != "darwin" and fetcher is None:
        return []
    devices = enumerate_sony_cameras(fetcher=fetcher)
    disks: list[str] = []
    for dev in devices:
        if pid is not None and dev.pid != pid:
            continue
        for disk in dev.bsd_disks:
            if disk not in disks:
                disks.append(disk)
    if not disks:
        return []

    runner = run_cmd or subprocess.run
    diskutil = shutil.which("diskutil") or "/usr/sbin/diskutil"
    unmounted: list[str] = []
    for disk in disks:
        last_detail = ""
        ok = False
        for attempt in range(1, max(1, retries) + 1):
            proc = runner(
                [diskutil, "unmountDisk", f"/dev/{disk}"],
                capture_output=True,
                text=True,
                timeout=20,
                check=False,
            )
            if proc.returncode == 0:
                ok = True
                unmounted.append(disk)
                if logger:
                    logger.info("CAPTURE", f"Unmounted /dev/{disk} (attempt {attempt})", disk=disk)
                break
            last_detail = ((proc.stdout or "") + " " + (proc.stderr or "")).strip()
            if logger:
                logger.warn(
                    "CAPTURE",
                    f"diskutil unmountDisk /dev/{disk} attempt {attempt}/{retries} failed (rc={proc.returncode})",
                    disk=disk,
                    detail=last_detail[-200:],
                )
            if attempt < retries:
                sleep(retry_delay)
        if not ok:
            raise MacUsbError(
                f"Could not unmount camera disk /dev/{disk} after {retries} attempts ({last_detail or 'busy'}). "
                "Close Finder, Photos, Spotlight, or any app accessing the SD card and try again.",
                code="MACOS_DISK_UNMOUNT_BUSY",
            )
    return unmounted


def prepare_and_claim_interface(
    dev,
    *,
    interface: int = 0,
    usb_util_mod=None,
    fetcher=None,
    run_cmd=None,
    sleep=time.sleep,
    logger=None,
) -> dict:
    """Unmount SD volumes (for 0DA5), detach kernel driver if active, and claim interface 0."""
    vid = int(getattr(dev, "idVendor", 0))
    pid = int(getattr(dev, "idProduct", 0))
    if vid != SONY_VID or pid not in ALLOWED_PIDS:
        raise ValueError(f"Refusing to capture non-A7M4 USB device 0x{vid:04x}:0x{pid:04x}")

    unmounted: list[str] = []
    if pid == NORMAL_PID and (sys.platform == "darwin" or fetcher is not None):
        unmounted = unmount_sony_disks(
            NORMAL_PID,
            fetcher=fetcher,
            run_cmd=run_cmd,
            sleep=sleep,
            logger=logger,
        )

    active = False
    detached = False
    try:
        active = bool(dev.is_kernel_driver_active(interface))
    except NotImplementedError:
        active = False
    except Exception as exc:
        raise translate_usb_error(exc, operation="Checking kernel driver state") from exc

    if active:
        try:
            dev.detach_kernel_driver(interface)
            detached = True
            if logger:
                logger.info("CAPTURE", f"Detached macOS kernel driver from 054c:{pid:04x} interface {interface}")
        except Exception as exc:
            raise translate_usb_error(exc, operation="Detaching macOS kernel driver") from exc

    if usb_util_mod is None:
        import usb.util as usb_util_mod
    try:
        usb_util_mod.claim_interface(dev, interface)
    except Exception as exc:
        raise translate_usb_error(exc, operation=f"Claiming USB interface {interface}") from exc

    return {
        "pid": f"0x{pid:04x}",
        "unmounted": unmounted,
        "kernel_driver_active": active,
        "detached": detached,
        "claimed": True,
    }


def safe_dispose_device(dev, *, usb_util_mod=None) -> None:
    """Always dispose libusb handles via ``usb.util`` (never ``usb.core``)."""
    if dev is None:
        return
    if usb_util_mod is None:
        import usb.util as usb_util_mod
    try:
        usb_util_mod.dispose_resources(dev)
    except Exception:
        pass


def release_interface_to_os(
    pid: int = NORMAL_PID,
    *,
    usb_core_mod=None,
    usb_util_mod=None,
    backend=None,
) -> dict:
    """Best-effort reattach of macOS kernel driver on interface 0 (never sends camera commands)."""
    if pid not in ALLOWED_PIDS:
        raise ValueError(f"PID 0x{pid:04x} is outside the Sony ILCE-7M4 allowlist")
    if usb_core_mod is None or usb_util_mod is None or backend is None:
        import libusb_package
        import usb.core as _uc
        import usb.util as _uu
        usb_core_mod = usb_core_mod or _uc
        usb_util_mod = usb_util_mod or _uu
        backend = backend or libusb_package.get_libusb1_backend()

    devices = list(usb_core_mod.find(find_all=True, idVendor=SONY_VID, idProduct=pid, backend=backend))
    if len(devices) != 1:
        for d in devices:
            safe_dispose_device(d, usb_util_mod=usb_util_mod)
        return {
            "ok": False,
            "pid": f"0x{pid:04x}",
            "reattached": False,
            "error": f"Expected 1 Sony 054c:{pid:04x} device, found {len(devices)}",
            "camera_commands": 0,
        }
    dev = devices[0]
    reattached = False
    try:
        try:
            dev.attach_kernel_driver(0)
            reattached = True
        except Exception:
            # macOS often re-attaches AppleUSBMassStorage automatically on re-enumeration.
            reattached = False
        return {
            "ok": True,
            "pid": f"0x{pid:04x}",
            "reattached": reattached,
            "camera_commands": 0,
        }
    finally:
        safe_dispose_device(dev, usb_util_mod=usb_util_mod)


def claim_probe(
    pid: int = NORMAL_PID,
    *,
    usb_core_mod=None,
    usb_util_mod=None,
    backend=None,
    fetcher=None,
    run_cmd=None,
    sleep=time.sleep,
    logger=None,
) -> dict:
    """Read-only USB capture health check (unmount -> detach -> claim -> release -> reattach).

    Sends zero commands to the camera.
    """
    if pid not in ALLOWED_PIDS:
        raise ValueError(f"PID 0x{pid:04x} is outside the Sony ILCE-7M4 allowlist")
    if usb_core_mod is None or usb_util_mod is None or backend is None:
        import libusb_package
        import usb.core as _uc
        import usb.util as _uu
        usb_core_mod = usb_core_mod or _uc
        usb_util_mod = usb_util_mod or _uu
        backend = backend or libusb_package.get_libusb1_backend()

    devices = list(usb_core_mod.find(find_all=True, idVendor=SONY_VID, idProduct=pid, backend=backend))
    if len(devices) != 1:
        for d in devices:
            safe_dispose_device(d, usb_util_mod=usb_util_mod)
        return {
            "ok": False,
            "pid": f"0x{pid:04x}",
            "error": f"Expected exactly 1 Sony 054c:{pid:04x} device, found {len(devices)}",
            "camera_commands": 0,
        }

    dev = devices[0]
    detached = False
    claimed = False
    try:
        cap = prepare_and_claim_interface(
            dev,
            interface=0,
            usb_util_mod=usb_util_mod,
            fetcher=fetcher,
            run_cmd=run_cmd,
            sleep=sleep,
            logger=logger,
        )
        detached = cap["detached"]
        claimed = cap["claimed"]
        usb_util_mod.release_interface(dev, 0)
        claimed = False
        return {
            "ok": True,
            "pid": f"0x{pid:04x}",
            "unmounted": cap["unmounted"],
            "kernel_driver_active": cap["kernel_driver_active"],
            "detached": detached,
            "interface_claim": "OK",
            "camera_commands": 0,
        }
    except Exception as exc:
        translated = translate_usb_error(exc, operation="USB capture probe")
        return {
            "ok": False,
            "pid": f"0x{pid:04x}",
            "code": getattr(translated, "code", "USB_PROBE_FAILED"),
            "backend_error_code": getattr(translated, "backend_error_code", None),
            "error": str(translated),
            "camera_commands": 0,
        }
    finally:
        if claimed:
            try:
                usb_util_mod.release_interface(dev, 0)
            except Exception:
                pass
        if detached:
            try:
                dev.attach_kernel_driver(0)
            except Exception:
                pass
        safe_dispose_device(dev, usb_util_mod=usb_util_mod)
