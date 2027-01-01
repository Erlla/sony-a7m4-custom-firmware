"""Clean Senser / Jiritsu USB transport for Sony ILCE-7M4 on Apple Silicon macOS.

Preserves the reviewed Erlla 1.04 wire protocol while fixing Mac transport gaps:
  * Wraps read(), write(), AND ctrl_transfer() with consistent libusb error
    translation (never leaking opaque -99 / -4 / -7 errors).
  * Uses prepare_and_claim_interface() without stale global detach caches.
  * Fast-fails the 0DA5 -> 0336 transition if the camera unplugs or falls back
    to 0DA5 instead of silently hanging for 90 seconds.
"""
from __future__ import annotations

import hashlib
import importlib.util
import io
from pathlib import Path
import struct
import time

from .constants import (
    ASSETS_DIR,
    MODEL_NAME,
    NORMAL_PID,
    PINNED_ASSETS,
    SERVICE_PID,
    SONY_VID,
)
from .usb_capture import (
    MacUsbError,
    prepare_and_claim_interface,
    safe_dispose_device,
    translate_usb_error,
)

AUTH_PACKET_SIZE = 516
VENDOR_REQ_START_SENSER = (1, 14335, 55210)
VENDOR_REQ_STOP_SENSER = (1, 51200, 10325)
AUTH_CMD_CHALLENGE = 1
AUTH_CMD_RESPONSE = 3
AUTH_CMD_COMPLETE = 5

PFUNC_PRODUCT_INFO = 16
PFUNC_ADJUST_CONTROL = 64
JIRITSU_CATEGORY = 4097

WIRE_HEADER = struct.Struct("<IHH4B")
MAX_FRAME = 1048576
WIRE_CHUNK = 32768

_PMCA_CACHE: tuple[object, object] | None = None


class CameraStatusError(RuntimeError):
    """Non-zero Jiritsu status code returned by the camera."""

    def __init__(self, status: int):
        self.status = int(status)
        if self.status == 0x10000004:
            detail = (
                "Camera returned 0x10000004 (USB service read channel blocked). "
                "Newer A7 IV bodies and cameras with replaced mainboards block no-Fastboot USB reads; "
                "no bytes were written."
            )
        else:
            detail = f"Camera returned Jiritsu status {self.status:#010x}"
        super().__init__(detail)


class WireError(MacUsbError):
    """Transport framing or unknown-outcome error on the Senser bulk channel."""


def load_pinned_pmca() -> tuple[object, object]:
    """Load and SHA-256 verify Sony-PMCA-RE Senser constants and crypto helpers."""
    global _PMCA_CACHE
    if _PMCA_CACHE is not None:
        return _PMCA_CACHE
    loaded = []
    for rel, mod_name in (
        ("sony_pmca/pmca/usb/constants.py", "a7m4_pmca_constants"),
        ("sony_pmca/pmca/usb/crypto.py", "a7m4_pmca_crypto"),
    ):
        path = ASSETS_DIR / rel
        if not path.is_file():
            raise FileNotFoundError(f"Missing pinned asset: {path}")
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        expected = PINNED_ASSETS[rel]
        if actual != expected:
            raise ValueError(f"Pinned asset SHA-256 mismatch for {rel}: {actual} != {expected}")
        spec = importlib.util.spec_from_file_location(mod_name, path)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        loaded.append(mod)
    _PMCA_CACHE = (loaded[0], loaded[1])
    return _PMCA_CACHE


class LibusbCameraDriver:
    """macOS-hardened PyUSB bulk/control driver for Senser sessions."""

    def __init__(
        self,
        dev,
        *,
        timeout_ms: int = 5000,
        logger=None,
        usb_util_mod=None,
        skip_capture: bool = False,
        fetcher=None,
        run_cmd=None,
    ):
        self.dev = dev
        self.timeout = timeout_ms
        self.logger = logger
        self._usb_util = usb_util_mod

        claimed = False
        if not skip_capture:
            prepare_and_claim_interface(
                dev,
                interface=0,
                usb_util_mod=usb_util_mod,
                fetcher=fetcher,
                run_cmd=run_cmd,
                logger=logger,
            )
            claimed = True

        try:
            cfg = dev.get_active_configuration()
            intf = cfg[0, 0]
            eps = {e.bEndpointAddress: e for e in intf}
            self.bulk_in = next((a for a in eps if a & 0x80), None)
            self.bulk_out = next((a for a in eps if not (a & 0x80)), None)
            if self.bulk_in is None or self.bulk_out is None:
                raise MacUsbError(
                    f"Interface 0 missing bulk endpoints (in={self.bulk_in}, out={self.bulk_out})",
                    code="USB_ENDPOINTS_MISSING",
                )
        except BaseException:
            if claimed:
                try:
                    if usb_util_mod is None:
                        import usb.util as _uu
                        _uu.release_interface(dev, 0)
                    else:
                        usb_util_mod.release_interface(dev, 0)
                except Exception:
                    pass
            raise

    def getId(self) -> tuple[int, int]:
        return (int(self.dev.idVendor), int(self.dev.idProduct))

    def read(self, n: int, ep: int = 0, timeout: int | None = None) -> bytes:
        addr = self.bulk_in if ep == 0 else self.bulk_in + ep
        try:
            return bytes(self.dev.read(addr, n, timeout or self.timeout))
        except Exception as exc:
            raise translate_usb_error(exc, operation=f"USB bulk read ({n} B from 0x{addr:02x})") from exc

    def write(self, data: bytes, ep: int = 0) -> int:
        addr = self.bulk_out if ep == 0 else self.bulk_out + ep
        try:
            return int(self.dev.write(addr, data, self.timeout))
        except Exception as exc:
            raise translate_usb_error(exc, operation=f"USB bulk write ({len(data)} B to 0x{addr:02x})") from exc

    def vendorRequestOut(self, request: int, value: int, index: int, data: bytes = b"") -> None:
        try:
            self.dev.ctrl_transfer(0x43, request, value, index, data, self.timeout)
        except Exception as exc:
            raise translate_usb_error(
                exc,
                operation=f"USB control transfer (req=0x{request:02x}, val=0x{value:04x})",
            ) from exc


class SenserAuth:
    """Sony Senser 3-round challenge/response authentication."""

    def __init__(self, driver, *, logger=None):
        self.driver = driver
        self.logger = logger
        self._constants, self._crypto = load_pinned_pmca()

    def _send_auth_packet(self, cmd: int, data: bytes = b"") -> tuple[int, bytes]:
        pkt = struct.pack(">HH", ~cmd & 0xFFFF, 0) + data.ljust(512, b"\x00")
        self.driver.write(pkt)
        resp = self.driver.read(AUTH_PACKET_SIZE)
        if len(resp) < 4:
            raise MacUsbError(f"Short auth response ({len(resp)} bytes)", code="AUTH_SHORT_RESPONSE")
        rcmd, salt = struct.unpack(">HH", resp[:4])
        ret = (~rcmd & 0xFFFF) - salt
        return ret, resp[4:]

    def authenticate(self, digest_mode: str) -> list[dict]:
        rounds: list[dict] = []
        for i in range(3):
            ret, data = self._send_auth_packet(AUTH_CMD_CHALLENGE)
            if ret not in (2, 8):
                raise MacUsbError(f"Auth round {i + 1}: unexpected challenge code {ret}", code="AUTH_CHALLENGE_FAILED")
            use_sha1 = ret == 2
            if digest_mode == "keyappend":
                keys = self._constants.senserKeysSha1 if use_sha1 else self._constants.senserKeysSha256
                digest_input = data + keys[i]
            else:
                digest_input = data[:4]
            digest = self._crypto.sha1_faulty(digest_input) if use_sha1 else hashlib.sha256(digest_input).digest()
            ret2, _ = self._send_auth_packet(AUTH_CMD_RESPONSE, b"\x01" + digest)
            if ret2 != 4:
                raise MacUsbError(f"Auth round {i + 1}: camera rejected response ({ret2})", code="AUTH_REJECTED")
            rounds.append({"round": i + 1, "hash": "sha1_faulty" if use_sha1 else "sha256", "mode": digest_mode})
        ret3, data = self._send_auth_packet(AUTH_CMD_COMPLETE)
        if ret3 != 6 or data[:1] != b"\x01":
            raise MacUsbError(
                f"Auth completion failed (ret={ret3}, status={data[:1].hex()})",
                code="AUTH_COMPLETE_FAILED",
            )
        if self.logger:
            self.logger.info("AUTH", f"Senser authentication succeeded ({digest_mode}, 3 rounds)")
        return rounds

    def start(self) -> None:
        try:
            self.driver.vendorRequestOut(*VENDOR_REQ_START_SENSER)
        except MacUsbError as exc:
            # Stall on START is tolerated when already in Senser mode; propagate TCC/disconnect errors!
            if exc.code in ("MACOS_USB_TCC_DENIED", "USB_DISCONNECTED", "USB_PERMISSION_DENIED", "USB_BUSY"):
                raise
            if self.logger:
                self.logger.warn("AUTH", f"Senser START stalled (tolerated): {exc}")

    def stop(self) -> None:
        try:
            self.driver.vendorRequestOut(*VENDOR_REQ_STOP_SENSER)
        except MacUsbError as exc:
            if self.logger:
                self.logger.warn("AUTH", f"Senser STOP stalled (tolerated): {exc}")


def authenticate_with_fallback(driver, primary: str, *, logger=None) -> tuple[str, list[dict]]:
    alternate = "keyappend" if primary == "first4" else "first4"
    auth = SenserAuth(driver, logger=logger)
    for mode in (primary, alternate):
        try:
            auth.start()
            rounds = auth.authenticate(mode)
            return mode, rounds
        except MacUsbError as exc:
            # Never retry if the USB cable was unplugged or macOS denied USB access.
            if exc.disconnected or exc.code in ("MACOS_USB_TCC_DENIED", "USB_PERMISSION_DENIED", "USB_BUSY"):
                raise
            if logger:
                logger.warn("AUTH", f"Auth mode '{mode}' failed ({exc}); cleaning up before fallback")
            try:
                auth.stop()
            except Exception:
                pass
            if mode == alternate:
                raise
    raise RuntimeError("unreachable")


class SenserWire:
    """Bounded Senser bulk framing layer with explicit health latch and timeout checks."""

    def __init__(self, driver, *, budget: float = 180.0, clock=time.monotonic):
        self.driver = driver
        self.budget = float(budget)
        self._clock = clock
        self.sequence = 1
        self.healthy = True
        self.deadline = 0.0

    def _timeout_ms(self) -> int:
        left = self.deadline - self._clock()
        if left <= 0:
            raise MacUsbError(
                "USB transaction deadline exceeded.",
                code="USB_TRANSACTION_TIMEOUT",
                timed_out=True,
            )
        return max(1, min(5000, int(left * 1000)))

    def _read(self, size: int) -> bytes:
        data = self.driver.read(size, timeout=self._timeout_ms())
        if len(data) > size:
            raise WireError("USB read exceeded requested length", code="WIRE_OVERREAD")
        return bytes(data)

    def _exact(self, size: int) -> bytes:
        buf = bytearray()
        while len(buf) < size:
            part = self._read(size - len(buf))
            if not part:
                raise WireError("Empty USB read before end of response", code="WIRE_EOF", disconnected=True)
            buf.extend(part)
        return bytes(buf)

    def send(self, pfunc: int, payload: bytes, *, maximum: int, progress=None) -> tuple[int, bytes]:
        if not self.healthy:
            raise WireError(
                "USB channel state is unknown after a prior error; refusing further commands.",
                code="WIRE_UNHEALTHY",
            )
        if not payload or len(payload) > 65536 or not (0 < maximum <= 512 * 1024 * 1024 + 4):
            raise ValueError("Invalid bounded Senser transaction size")

        self.deadline = self._clock() + self.budget
        out = io.BytesIO()
        try:
            self.driver.timeout = self._timeout_ms()
            header = WIRE_HEADER.pack(len(payload), pfunc, self.sequence, 0, 0, 0, 0)
            sent = self.driver.write(header + payload)
            if sent != WIRE_HEADER.size + len(payload):
                raise WireError("Short USB command write; outcome unknown", code="WIRE_SHORT_WRITE")

            remaining = total = response = None
            while True:
                size, function, seq, version, micon, offset, status = WIRE_HEADER.unpack(self._exact(WIRE_HEADER.size))
                if (function, seq, micon, offset) != (pfunc, self.sequence, 0, 0):
                    raise WireError("Unexpected Senser response header identity", code="WIRE_BAD_HEADER")
                if version not in (0, 3):
                    raise WireError(f"Unexpected Senser response version {version}", code="WIRE_BAD_VERSION")
                if total is None:
                    if not (0 < size <= maximum):
                        raise WireError(f"Response length {size} outside bounds (max {maximum})", code="WIRE_BAD_LENGTH")
                    remaining = total = size
                    response = status
                if size != remaining or status != response:
                    raise WireError("Continuation frame length or status changed", code="WIRE_CONTINUATION_MISMATCH")

                count = min(size, MAX_FRAME)
                done = 0
                while done < count:
                    block_size = min(count - done, WIRE_CHUNK)
                    out.write(self._exact(block_size))
                    done += block_size
                    if block_size % 512 == 0:
                        if self._read(512):
                            raise WireError("Expected USB zero-length packet after 512-byte boundary", code="WIRE_ZLP_MISMATCH")
                    if progress:
                        progress(out.tell(), total)
                remaining -= count
                if not remaining:
                    break

            self.sequence = (self.sequence + 1) & 0xFFFF
            return int(response), out.getvalue()
        except BaseException:
            self.healthy = False
            raise


def usb_location(device) -> tuple[int, tuple[int, ...]]:
    bus = getattr(device, "bus", None)
    ports = tuple(getattr(device, "port_numbers", None) or ())
    if bus is None or not ports:
        raise MacUsbError("USB physical port path is unavailable", code="USB_PORT_UNKNOWN")
    return (int(bus), ports)


class MacCameraSession:
    """Live authenticated Service Mode (PID 0336) session with fast-fail transitions."""

    def __init__(
        self,
        *,
        attach_service_only: bool = False,
        transition_timeout_s: float = 45.0,
        logger=None,
        usb_core_mod=None,
        usb_util_mod=None,
        backend=None,
        sleep=time.sleep,
        clock=time.monotonic,
    ):
        self.attach_service_only = bool(attach_service_only)
        self.transition_timeout_s = float(transition_timeout_s)
        self.logger = logger
        self._usb_core = usb_core_mod
        self._usb_util = usb_util_mod
        self._backend = backend
        self._sleep = sleep
        self._clock = clock

        self.driver: LibusbCameraDriver | None = None
        self.wire: SenserWire | None = None
        self.identity: dict | None = None
        self._stop_on_close = True

    def _ensure_usb_mods(self):
        if self._usb_core is None or self._usb_util is None or self._backend is None:
            import libusb_package
            import usb.core as _uc
            import usb.util as _uu
            self._usb_core = self._usb_core or _uc
            self._usb_util = self._usb_util or _uu
            self._backend = self._backend or libusb_package.get_libusb1_backend()

    def _find_pid(self, pid: int) -> list:
        self._ensure_usb_mods()
        return list(self._usb_core.find(find_all=True, idVendor=SONY_VID, idProduct=pid, backend=self._backend))

    def _read_normal_identity(self, dev, *, timeout_s: float = 4.0) -> dict:
        """Read USB model + serial string descriptors with bounded retry after capture/re-enum."""
        self._ensure_usb_mods()
        deadline = self._clock() + timeout_s
        last_err: Exception | None = None
        while True:
            try:
                langids = self._usb_util.get_langids(dev)
                if not langids:
                    raise MacUsbError("USB language descriptor unavailable", code="USB_LANGID_MISSING")
                product = self._usb_util.get_string(dev, dev.iProduct, langid=langids[0])
                serial = self._usb_util.get_string(dev, dev.iSerialNumber, langid=langids[0])
                if not product or not serial:
                    raise MacUsbError("USB product/serial string descriptor not ready", code="USB_STRINGS_MISSING")
                if product != MODEL_NAME:
                    raise MacUsbError(f"Unexpected USB camera model: {product!r}", code="USB_WRONG_MODEL")
                return {
                    "model": product,
                    "normal_usb_serial_sha256": hashlib.sha256(serial.encode("utf-8")).hexdigest(),
                }
            except MacUsbError as err:
                if err.code == "USB_WRONG_MODEL":
                    raise
                last_err = err
            except Exception as err:
                translated = translate_usb_error(err, operation="Reading USB identity descriptors")
                if isinstance(translated, MacUsbError) and translated.disconnected:
                    raise translated from err
                last_err = translated
            if self._clock() >= deadline:
                assert last_err is not None
                raise last_err
            self._sleep(0.25)

    def __enter__(self) -> "MacCameraSession":
        self._ensure_usb_mods()
        normal_location = None
        normal_identity = None

        try:
            if not self.attach_service_only:
                normals = self._find_pid(NORMAL_PID)
                services = self._find_pid(SERVICE_PID)
                if services:
                    raise MacUsbError("Camera is already in Service Mode (0336).", code="ALREADY_IN_SERVICE")
                if len(normals) != 1:
                    raise MacUsbError(
                        f"Expected 1 Sony A7 IV in Mass Storage mode (0DA5), found {len(normals)}.",
                        code="NORMAL_CAMERA_NOT_UNIQUE",
                    )
                normal_dev = normals[0]
                try:
                    normal_location = usb_location(normal_dev)
                    normal_drv = LibusbCameraDriver(
                        normal_dev,
                        logger=self.logger,
                        usb_util_mod=self._usb_util,
                    )
                    normal_identity = self._read_normal_identity(normal_dev)
                    authenticate_with_fallback(normal_drv, "first4", logger=self.logger)
                finally:
                    safe_dispose_device(normal_dev, usb_util_mod=self._usb_util)

            # Fast-fail wait for PID 0336: track disappearance + premature fallback to 0DA5.
            deadline = self._clock() + (10.0 if self.attach_service_only else self.transition_timeout_s)
            seen_disconnect_from_normal = self.attach_service_only
            normal_reappeared_since: float | None = None
            service_dev = None

            while True:
                svc_devs = self._find_pid(SERVICE_PID)
                if len(svc_devs) == 1:
                    service_dev = svc_devs[0]
                    break
                if len(svc_devs) > 1:
                    for d in svc_devs:
                        safe_dispose_device(d, usb_util_mod=self._usb_util)
                    raise MacUsbError("Multiple Service Mode (0336) cameras detected.", code="MULTIPLE_SERVICE_DEVICES")

                if not self.attach_service_only:
                    norm_devs = self._find_pid(NORMAL_PID)
                    for d in norm_devs:
                        safe_dispose_device(d, usb_util_mod=self._usb_util)
                    if not norm_devs:
                        seen_disconnect_from_normal = True
                        normal_reappeared_since = None
                    elif seen_disconnect_from_normal:
                        # Camera disconnected and came back as 0DA5 instead of 0336!
                        now = self._clock()
                        if normal_reappeared_since is None:
                            normal_reappeared_since = now
                        elif now - normal_reappeared_since >= 2.0:
                            raise MacUsbError(
                                "Camera returned to Mass Storage (0DA5) instead of entering Service Mode (0336).",
                                code="SERVICE_TRANSITION_REVERTED",
                            )

                if self._clock() >= deadline:
                    raise MacUsbError(
                        "Timed out waiting for Sony Service Mode (054c:0336) to enumerate.",
                        code="SERVICE_ENUMERATION_TIMEOUT",
                        timed_out=True,
                    )
                self._sleep(0.35)

            if normal_location is not None and usb_location(service_dev) != normal_location:
                safe_dispose_device(service_dev, usb_util_mod=self._usb_util)
                raise MacUsbError(
                    "Service Mode device appeared on a different USB port than the authenticated camera.",
                    code="SERVICE_PORT_MISMATCH",
                )

            try:
                self.driver = LibusbCameraDriver(
                    service_dev,
                    logger=self.logger,
                    usb_util_mod=self._usb_util,
                )
            except BaseException:
                safe_dispose_device(service_dev, usb_util_mod=self._usb_util)
                raise
            authenticate_with_fallback(self.driver, "keyappend", logger=self.logger)
            self.wire = SenserWire(self.driver, budget=300.0, clock=self._clock)

            resp, data = self.wire.send(PFUNC_PRODUCT_INFO, struct.pack("<HHB", 0, 31, 0), maximum=88)
            if resp != 1 or len(data) != 88:
                raise WireError(f"Unexpected ProductInfo response (resp={resp}, len={len(data)})", code="BAD_PRODUCT_INFO")

            self.identity = normal_identity or {"model": MODEL_NAME, "attached_service_pid": SERVICE_PID}
            return self
        except BaseException:
            self.close(stop_service=False)
            raise

    def close(self, *, stop_service: bool | None = None) -> None:
        should_stop = self._stop_on_close if stop_service is None else stop_service
        try:
            if should_stop and self.driver is not None and self.wire is not None and self.wire.healthy:
                SenserAuth(self.driver, logger=self.logger).stop()
        except Exception:
            pass
        finally:
            if self.driver is not None:
                safe_dispose_device(self.driver.dev, usb_util_mod=self._usb_util)
                self.driver = None
            self.wire = None

    def __exit__(self, exc_type, exc, tb) -> bool:
        self.close()
        return False

    # ---- Jiritsu primitives expected by WorkerClient ----
    def _adjust(self, category: int, command: int, body: bytes = b"", *, maximum: int = 4, progress=None) -> bytes:
        assert self.wire is not None
        response, data = self.wire.send(
            PFUNC_ADJUST_CONTROL,
            struct.pack("<HH", category, command) + body,
            maximum=maximum,
            progress=progress,
        )
        if response != 0:
            raise WireError(f"Outer Senser adjust error: {response}", code="SENSER_ADJUST_ERROR")
        return data

    def _jiritsu(self, command: int, body: bytes, *, maximum: int = 4, progress=None) -> bytes:
        data = self._adjust(JIRITSU_CATEGORY, command, body, maximum=maximum, progress=progress)
        if len(data) < 4:
            raise WireError("Missing 4-byte Jiritsu status header", code="JIRITSU_SHORT_HEADER")
        status = struct.unpack_from("<I", data)[0]
        if status != 0:
            raise CameraStatusError(status)
        return data[4:]

    def _select(self, path: str) -> None:
        if not path.startswith("/tmp/jiritsu/") or "\x00" in path or len(path.encode("ascii")) > 510:
            raise ValueError(f"Invalid Jiritsu work-area path: {path!r}")
        self._jiritsu(15, b"\x00" + path.encode("ascii") + b"\x00")

    def _read_selected(self, maximum: int, progress=None) -> bytes:
        cb = (lambda done, total: progress(max(done - 4, 0), max(total - 4, 0))) if progress else None
        return self._jiritsu(17, b"\x00\xff\x00", maximum=maximum + 4, progress=cb)


def stop_lingering_service(
    *,
    logger=None,
    usb_core_mod=None,
    usb_util_mod=None,
    backend=None,
) -> bool:
    """Send Senser STOP to a lingering PID 0336 camera, if exactly one is attached."""
    if usb_core_mod is None or usb_util_mod is None or backend is None:
        import libusb_package
        import usb.core as _uc
        import usb.util as _uu
        usb_core_mod = usb_core_mod or _uc
        usb_util_mod = usb_util_mod or _uu
        backend = backend or libusb_package.get_libusb1_backend()

    devices = list(usb_core_mod.find(find_all=True, idVendor=SONY_VID, idProduct=SERVICE_PID, backend=backend))
    if len(devices) != 1:
        for d in devices:
            safe_dispose_device(d, usb_util_mod=usb_util_mod)
        return False
    dev = devices[0]
    try:
        driver = LibusbCameraDriver(dev, logger=logger, usb_util_mod=usb_util_mod)
        SenserAuth(driver, logger=logger).stop()
        return True
    except Exception as exc:
        if logger:
            logger.warn("RESTORE", f"Best-effort stop on lingering 0336 failed: {exc}")
        return False
    finally:
        safe_dispose_device(dev, usb_util_mod=usb_util_mod)
