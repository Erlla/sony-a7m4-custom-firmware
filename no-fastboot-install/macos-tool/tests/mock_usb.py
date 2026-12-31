"""Mocked macOS IOKit, libusb, Senser loopback, and RPC camera simulator for offline tests."""
from __future__ import annotations

import hashlib
import plistlib
import struct

from a7m4_mac.constants import NORMAL_PID, SERVICE_PID, SONY_VID
from a7m4_mac.rpc_client import (
    BOOT_CFG_MAGIC,
    BOOT_CFG_STRUCT,
    LAUNCH_MAGIC,
    LAUNCH_STRUCT,
    MISSING_STATUS,
    OP_EXIT,
    OP_HASH_BLOCK,
    OP_LIST_PARTITIONS,
    OP_P1_COMMIT,
    OP_PING,
    OP_READ_BLOCK,
    OP_WRITE_DAT4,
    READY_MAGIC,
    READY_STRUCT,
    REQ_END_MAGIC,
    REQ_MAGIC,
    REQ_STRUCT,
    RESP_MAGIC,
    RESP_STRUCT,
    ROW_STRUCT,
)
from a7m4_mac.senser_transport import (
    AUTH_CMD_CHALLENGE,
    AUTH_CMD_COMPLETE,
    AUTH_CMD_RESPONSE,
    AUTH_PACKET_SIZE,
    CameraStatusError,
    WIRE_HEADER,
    load_pinned_pmca,
)
from a7m4_mac.usb_capture import LIBUSB_ERROR_NO_DEVICE, MacUsbError
from a7m4_mac.version_bcd import encode_bcd


def make_ioreg_plist(devices: list[dict]) -> bytes:
    """Build realistic ``ioreg -a -r -c IOUSBHostDevice -l`` XML plist bytes."""
    nodes = []
    for d in devices:
        children = []
        for bsd in d.get("bsd_disks", ()):
            children.append(
                {
                    "IOObjectClass": "IOMedia",
                    "Whole": True,
                    "BSD Name": bsd,
                }
            )
        node = {
            "IOObjectClass": "IOUSBHostDevice",
            "idVendor": d.get("vid", SONY_VID),
            "idProduct": d.get("pid", NORMAL_PID),
            "USB Product Name": d.get("product", "ILCE-7M4"),
            "USB Serial Number": d.get("serial", "D07A5034309D"),
            "locationID": d.get("location_id", 0x01200000),
        }
        if children:
            node["IORegistryEntryChildren"] = children
        nodes.append(node)
    return plistlib.dumps(nodes)


class FakeUsbError(Exception):
    def __init__(self, message: str, *, backend_error_code: int | None = None, errno: int | None = None):
        super().__init__(message)
        self.backend_error_code = backend_error_code
        self.errno = errno


class MockEndpoint:
    def __init__(self, address: int):
        self.bEndpointAddress = address


class MockUsbDevice:
    """Simulated PyUSB device with programmable kernel-driver & error faults."""

    def __init__(
        self,
        *,
        vid: int = SONY_VID,
        pid: int = NORMAL_PID,
        bus: int = 1,
        address: int = 5,
        port_numbers: tuple[int, ...] = (1, 2),
        product: str = "ILCE-7M4",
        serial: str = "D07A5034309D",
        kernel_active: bool = True,
        detach_error: Exception | None = None,
        read_error: Exception | None = None,
        write_error: Exception | None = None,
        ctrl_error: Exception | None = None,
    ):
        self.idVendor = vid
        self.idProduct = pid
        self.bus = bus
        self.address = address
        self.port_numbers = port_numbers
        self.iProduct = 1
        self.iSerialNumber = 2
        self._strings = {1: product, 2: serial}
        self.kernel_active = kernel_active
        self.detach_error = detach_error
        self.read_error = read_error
        self.write_error = write_error
        self.ctrl_error = ctrl_error
        self.calls: list[tuple] = []

    def is_kernel_driver_active(self, intf: int) -> bool:
        self.calls.append(("is_kernel_driver_active", intf))
        return self.kernel_active

    def detach_kernel_driver(self, intf: int) -> None:
        self.calls.append(("detach_kernel_driver", intf))
        if self.detach_error is not None:
            raise self.detach_error
        self.kernel_active = False

    def attach_kernel_driver(self, intf: int) -> None:
        self.calls.append(("attach_kernel_driver", intf))
        self.kernel_active = True

    def get_active_configuration(self):
        return {(0, 0): [MockEndpoint(0x81), MockEndpoint(0x02)]}

    def read(self, addr: int, n: int, timeout: int = 5000) -> bytes:
        self.calls.append(("read", addr, n, timeout))
        if self.read_error is not None:
            raise self.read_error
        return b"\x00" * n

    def write(self, addr: int, data: bytes, timeout: int = 5000) -> int:
        self.calls.append(("write", addr, len(data), timeout))
        if self.write_error is not None:
            raise self.write_error
        return len(data)

    def ctrl_transfer(self, bmRequestType, request, value, index, data=b"", timeout=5000):
        self.calls.append(("ctrl_transfer", bmRequestType, request, value, index))
        if self.ctrl_error is not None:
            raise self.ctrl_error
        return len(data)


class MockUsbUtil:
    """Tracks interface claim/release and dispose_resources calls."""

    def __init__(self, *, claim_error: Exception | None = None):
        self.claim_error = claim_error
        self.claimed: list[tuple[MockUsbDevice, int]] = []
        self.released: list[tuple[MockUsbDevice, int]] = []
        self.disposed: list[MockUsbDevice] = []

    def claim_interface(self, dev: MockUsbDevice, intf: int) -> None:
        if self.claim_error is not None:
            raise self.claim_error
        self.claimed.append((dev, intf))

    def release_interface(self, dev: MockUsbDevice, intf: int) -> None:
        self.released.append((dev, intf))

    def dispose_resources(self, dev: MockUsbDevice) -> None:
        self.disposed.append(dev)

    def get_langids(self, dev: MockUsbDevice) -> tuple[int, ...]:
        return (0x0409,)

    def get_string(self, dev: MockUsbDevice, index: int, langid: int = 0x0409) -> str:
        return dev._strings[index]


class FakeSenserLoopbackDriver:
    """In-memory Senser 3-round auth + SenserWire loopback driver."""

    def __init__(self, digest_mode: str = "keyappend", *, sha1_branch: bool = False, fail_auth: bool = False):
        self.digest_mode = digest_mode
        self.sha1_branch = sha1_branch
        self.fail_auth = fail_auth
        self.round = 0
        self.pending = b""
        self.outq = bytearray()
        self.timeout = 5000
        self.started = False
        self.stopped = False
        self._constants, self._crypto = load_pinned_pmca()

    def vendorRequestOut(self, request, value, index, data=b""):
        if value == 14335:
            self.started = True
        elif value == 51200:
            self.stopped = True

    def _challenge(self) -> bytes:
        return bytes(((i * 7 + self.round) & 0xFF) for i in range(512))

    def write(self, data: bytes, ep: int = 0) -> int:
        self.pending += bytes(data)
        while len(self.pending) >= AUTH_PACKET_SIZE:
            frame, self.pending = self.pending[:AUTH_PACKET_SIZE], self.pending[AUTH_PACKET_SIZE:]
            self._handle_auth(frame)
        return len(data)

    def _handle_auth(self, frame: bytes) -> None:
        cmd, _salt = struct.unpack(">HH", frame[:4])
        logical = ~cmd & 0xFFFF
        if logical == AUTH_CMD_CHALLENGE:
            self.round += 1
            ret = (~2 & 0xFFFF) if self.sha1_branch else (~8 & 0xFFFF)
            self.outq += struct.pack(">HH", ret, 0) + self._challenge()
        elif logical == AUTH_CMD_RESPONSE:
            if self.fail_auth:
                self.outq += struct.pack(">HH", ~9 & 0xFFFF, 0) + b"\x00" * 512
                return
            flag, digest = frame[4:5], frame[5:]
            if self.digest_mode == "keyappend":
                keys = self._constants.senserKeysSha1 if self.sha1_branch else self._constants.senserKeysSha256
                din = self._challenge() + keys[self.round - 1]
            else:
                din = self._challenge()[:4]
            expected = self._crypto.sha1_faulty(din) if self.sha1_branch else hashlib.sha256(din).digest()
            assert flag == b"\x01" and digest[: len(expected)] == expected
            self.outq += struct.pack(">HH", ~4 & 0xFFFF, 0) + b"\x00" * 512
        elif logical == AUTH_CMD_COMPLETE:
            self.outq += struct.pack(">HH", ~6 & 0xFFFF, 0) + b"\x01" + b"\x00" * 511

    def read(self, n: int, ep: int = 0, timeout: int | None = None) -> bytes:
        data = bytes(self.outq[:n])
        del self.outq[:n]
        return data


class FakeCameraSession:
    """Deterministic A7 IV Jiritsu + RPC worker simulator with programmable USB faults."""

    def __init__(
        self,
        p1_bytes: bytes,
        dat4_ver: str = "6.02",
        *,
        body_tag: str = "body_mock0001",
        names: tuple[str, ...] = ("cnflasha1", "cnflasha2", "cnflasha8"),
        block_0x10000004: bool = False,
        disconnect_on_read_offset: int | None = None,
        disconnect_on_op: int | None = None,
        hash_mismatch: bool = False,
        delay_resp_polls: int = 0,
        p1_mounted: bool = False,
        tmpfs_avail_bytes: int = 64 * 1024 * 1024,
    ):
        self.wire = type("W", (), {"healthy": True})()
        self.body_tag = body_tag
        self.files: dict[str, bytes] = {}
        self.selected: str | None = None
        self.p1 = bytearray(p1_bytes)
        self.dat4 = bytearray(encode_bcd(dat4_ver))
        self.names = names
        self.block_0x10000004 = block_0x10000004
        self.disconnect_on_read_offset = disconnect_on_read_offset
        self.disconnect_on_op = disconnect_on_op
        self.hash_mismatch = hash_mismatch
        self.delay_resp_polls = delay_resp_polls
        self.p1_mounted = p1_mounted
        self.tmpfs_avail_bytes = tmpfs_avail_bytes

        self.job_dir: str | None = None
        self.nonce: bytes | None = None
        self.expected_seq = 1
        self.ops_seen: list[int] = []
        self.exit_called = False
        self._pending_resp: bytes | None = None
        self._remaining_delay = 0

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        return False

    def _norm(self, path: str) -> str:
        if path.startswith("/tmp/jiritsu/../.."):
            return path[len("/tmp/jiritsu/../..") :]
        return path

    def _select(self, path: str) -> None:
        self.selected = self._norm(path)

    def _read_selected(self, maximum: int) -> bytes:
        assert self.selected is not None
        if self.block_0x10000004:
            raise CameraStatusError(0x10000004)
        if self.job_dir and self.selected == f"{self.job_dir}/resp" and self._pending_resp is not None:
            if self._remaining_delay > 0:
                self._remaining_delay -= 1
                raise CameraStatusError(MISSING_STATUS)
            resp = self._pending_resp
            self._pending_resp = None
            self.files[self.selected] = resp
            return resp[:maximum]
        if self.selected not in self.files:
            raise CameraStatusError(MISSING_STATUS)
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
        raise AssertionError(f"Unexpected Jiritsu command {command}")

    def _handle_libjit_load(self, blob: bytes) -> None:
        off = blob.find(BOOT_CFG_MAGIC)
        assert off >= 0
        _, nonce, job_dir_b, _, _ = BOOT_CFG_STRUCT.unpack(blob[off : off + 128])
        self.nonce = nonce
        self.job_dir = job_dir_b.rstrip(b"\x00").decode()
        self.expected_seq = 1
        self.files[f"{self.job_dir}/launch"] = LAUNCH_STRUCT.pack(
            LAUNCH_MAGIC, nonce, 1, 3, 0, 0, 1234, 0, 2000, 2000, 0, 64 * 1024 * 1024
        )
        self.files[f"{self.job_dir}/ready"] = READY_STRUCT.pack(
            READY_MAGIC,
            nonce,
            1,
            0,
            0,
            2001,
            1,
            1234,
            64 * 1024 * 1024,
            bytes(self.dat4),
            1,
            0,
            b"\x00\x00\x00\x00",
            len(self.p1),
        )

    def _handle_rpc(self, raw: bytes) -> None:
        magic, nonce, seq, op, offset, length, tgt_b, sha_a, sha_b, sha_c, flags, _, end_m = REQ_STRUCT.unpack(raw)
        assert magic == REQ_MAGIC and end_m == REQ_END_MAGIC and nonce == self.nonce
        assert seq == self.expected_seq
        self.expected_seq += 1
        self.ops_seen.append(op)
        target = tgt_b.rstrip(b"\x00").decode()

        if self.disconnect_on_op == op:
            self.wire.healthy = False
            raise MacUsbError(
                "Simulated USB disconnect during RPC",
                code="USB_DISCONNECTED",
                backend_error_code=LIBUSB_ERROR_NO_DEVICE,
                disconnected=True,
            )

        err = data_len = total_size = extra1 = extra2 = rollback = r_flags = 0
        r_sha_a = b"\x00" * 32
        r_sha_b = b"\x00" * 32

        if op == OP_PING:
            r_flags = 1 if self.p1_mounted else 3
            r_sha_a = bytes(self.dat4).ljust(32, b"\x00")
            total_size = len(self.p1)
            extra1 = self.tmpfs_avail_bytes
        elif op == OP_LIST_PARTITIONS:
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
        elif op == OP_READ_BLOCK:
            if self.disconnect_on_read_offset is not None and offset >= self.disconnect_on_read_offset:
                self.wire.healthy = False
                raise MacUsbError(
                    "Simulated USB unplug mid-backup",
                    code="USB_DISCONNECTED",
                    backend_error_code=LIBUSB_ERROR_NO_DEVICE,
                    disconnected=True,
                )
            if target in self.names:
                total_size = len(self.p1)
                chunk = bytes(self.p1[offset : offset + length])
                self.files[f"{self.job_dir}/out.bin"] = chunk
                data_len = len(chunk)
                r_sha_a = hashlib.sha256(chunk).digest()
            else:
                err = -40
        elif op == OP_HASH_BLOCK:
            total_size = len(self.p1)
            r_sha_a = hashlib.sha256(self.p1 + (b"corrupt" if self.hash_mismatch else b"")).digest()
        elif op == OP_WRITE_DAT4:
            exp_old, new_v = sha_a[:2], sha_a[2:4]
            if bytes(self.dat4) != exp_old:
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
        elif op == OP_P1_COMMIT:
            tbl = self.files[f"{self.job_dir}/p1_table"]
            assert hashlib.sha256(tbl).digest() == sha_a
            assert hashlib.sha256(self.p1).digest() == sha_b
            r_sha_a = sha_b
            for i in range(offset):
                w_off, w_len, b_sha, a_sha = ROW_STRUCT.unpack_from(tbl, i * 80)
                pkt = self.files[f"{self.job_dir}/w{i:04d}"]
                bef, aft = pkt[:w_len], pkt[w_len:]
                assert hashlib.sha256(bef).digest() == b_sha
                assert hashlib.sha256(aft).digest() == a_sha
                assert bytes(self.p1[w_off : w_off + w_len]) == bef
                self.p1[w_off : w_off + w_len] = aft
                extra1 += 1
                extra2 += w_len
            r_sha_b = hashlib.sha256(self.p1).digest()
            assert r_sha_b == sha_c
            r_flags = 15
            total_size = len(self.p1)
        elif op == OP_EXIT:
            self.exit_called = True

        resp = RESP_STRUCT.pack(
            RESP_MAGIC,
            nonce,
            seq,
            op,
            err,
            data_len,
            total_size,
            extra1,
            extra2,
            rollback,
            r_flags,
            r_sha_a,
            r_sha_b,
            b"\x00" * 40,
        )
        if self.delay_resp_polls > 0 and op == OP_P1_COMMIT:
            self.files.pop(f"{self.job_dir}/resp", None)
            self._pending_resp = resp
            self._remaining_delay = self.delay_resp_polls
        else:
            self.files[f"{self.job_dir}/resp"] = resp
