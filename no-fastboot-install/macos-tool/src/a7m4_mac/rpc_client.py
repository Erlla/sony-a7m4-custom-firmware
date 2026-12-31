"""Persistent RPC client for the precompiled AArch64 ILCE-7M4 camera worker.

Stabilizations over upstream 1.04:
  * Explicit ``read_only`` mode enforced right inside ``_call()`` and write
    methods: physically blocks OP_WRITE_DAT4, OP_P1_COMMIT, and OP_DUMP_TO_SD
    before any write packet can be sent over USB.
  * Adaptive polling interval: fast (50 ms) for quick RPCs, gentle (300 ms)
    for long camera-side ops (OP_HASH_BLOCK, OP_P1_COMMIT) so USB traffic is
    ~10x lighter while flash writes are in flight.
  * Explicit ``CommitOutcomeUnknownError`` when USB disconnects or times out
    *after* submitting OP_WRITE_DAT4 or OP_P1_COMMIT, so higher layers latch
    ``OUTCOME_UNKNOWN`` and never blindly auto-retry writes.
"""
from __future__ import annotations

import hashlib
import io
from pathlib import Path
import secrets
import struct
import time

from .constants import (
    MAX_JIRITSU_UPLOAD,
    PINNED_ASSETS,
    READ_CHUNK_BYTES,
    resolve_asset,
)
from .logging_utils import atomic_json
from .usb_capture import MacUsbError
from .version_bcd import decode_bcd, encode_bcd, to_hex

BOOT_CFG_MAGIC = b"M4BT0001"
LAUNCH_MAGIC = b"M4LN0001"
READY_MAGIC = b"M4RD0001"
REQ_MAGIC = b"M4RQ0001"
REQ_END_MAGIC = b"M4END001"
RESP_MAGIC = b"M4RS0001"
PROG_MAGIC = b"M4PR0001"

LIB_PATH = "/tmp/jiritsu/libJit.so"
MISSING_STATUS = 0x10000006

OP_PING = 1
OP_LIST_PARTITIONS = 2
OP_READ_BLOCK = 3
OP_HASH_BLOCK = 4
OP_WRITE_DAT4 = 6
OP_P1_COMMIT = 7
OP_DUMP_TO_SD = 8
OP_EXIT = 99

WRITE_OPS = frozenset((OP_WRITE_DAT4, OP_P1_COMMIT, OP_DUMP_TO_SD))
LONG_POLL_OPS = frozenset((OP_HASH_BLOCK, OP_P1_COMMIT, OP_DUMP_TO_SD))

BOOT_CFG_STRUCT = struct.Struct("<8s16s56s36s12s")
LAUNCH_STRUCT = struct.Struct("<8s16s10q")
READY_STRUCT = struct.Struct("<8s16s7q2sBB4sQ")
REQ_STRUCT = struct.Struct("<8s16sIIQQ64s32s32s32sQ32s8s")
RESP_STRUCT = struct.Struct("<8s16sIIqQQqqqQ32s32s40s")
PROG_STRUCT = struct.Struct("<8sIIQQqQ")
ROW_STRUCT = struct.Struct("<QQ32s32s")


class RpcProtocolError(RuntimeError):
    """Protocol or verification failure returned by the camera RPC worker."""


class ReadOnlyGuardError(PermissionError):
    """Raised when a mutating RPC opcode is attempted while read_only=True."""


class CommitOutcomeUnknownError(RuntimeError):
    """USB failed or timed out *after* a flash write RPC was submitted.

    The camera worker may have finished, rolled back, or still be running.
    Never automatically retry; keep the camera powered on and run a read-only
    inspection once reconnected.
    """

    def __init__(self, message: str, *, operation: str, cause: BaseException | None = None):
        super().__init__(message)
        self.operation = operation
        self.cause = cause


def _find_single_magic(haystack: bytes, needle: bytes) -> int:
    first = haystack.find(needle)
    if first < 0:
        raise ValueError(f"libJit_template.so missing {needle!r} config slot")
    if haystack.find(needle, first + 1) >= 0:
        raise ValueError(f"libJit_template.so has duplicate {needle!r} config slots")
    return first


def patch_bootstrap_template(
    template_bytes: bytes,
    nonce: bytes,
    job_dir: str,
    idle_timeout_sec: int = 1800,
) -> bytes:
    if len(nonce) != 16 or not any(nonce):
        raise ValueError("Invalid 16-byte nonce")
    if not job_dir.startswith("/tmp_wbshd/") or len(job_dir.encode("ascii")) >= 56:
        raise ValueError(f"Invalid job_dir path: {job_dir!r}")
    if not (1 <= int(idle_timeout_sec) <= 3600):
        raise ValueError("idle_timeout_sec must be between 1 and 3600")
    slot_offset = _find_single_magic(template_bytes, BOOT_CFG_MAGIC)
    slot = BOOT_CFG_STRUCT.pack(
        BOOT_CFG_MAGIC,
        nonce,
        job_dir.encode("ascii").ljust(56, b"\x00"),
        nonce.hex().encode("ascii").ljust(36, b"\x00"),
        str(int(idle_timeout_sec)).encode("ascii").ljust(12, b"\x00"),
    )
    out = bytearray(template_bytes)
    out[slot_offset : slot_offset + 128] = slot
    return bytes(out)


def is_own_stale_library(raw: bytes) -> bool:
    if not isinstance(raw, (bytes, bytearray)):
        return False
    if len(raw) < 128 or len(raw) > MAX_JIRITSU_UPLOAD:
        return False
    if raw[:4] != b"\x7fELF":
        return False
    try:
        return _find_single_magic(bytes(raw), BOOT_CFG_MAGIC) >= 0
    except ValueError:
        return False


def encode_rpc_req(
    nonce: bytes,
    seq: int,
    op: int,
    offset: int = 0,
    length: int = 0,
    target: str = "",
    sha_a: bytes = b"",
    sha_b: bytes = b"",
    sha_c: bytes = b"",
    flags: int = 0,
) -> bytes:
    if len(nonce) != 16:
        raise ValueError("nonce must be 16 bytes")
    tgt_b = target.encode("ascii")
    if len(tgt_b) >= 64:
        raise ValueError(f"RPC target name too long: {target}")
    return REQ_STRUCT.pack(
        REQ_MAGIC,
        nonce,
        seq,
        op,
        offset,
        length,
        tgt_b.ljust(64, b"\x00"),
        sha_a[:32].ljust(32, b"\x00"),
        sha_b[:32].ljust(32, b"\x00"),
        sha_c[:32].ljust(32, b"\x00"),
        flags,
        b"\x00" * 32,
        REQ_END_MAGIC,
    )


def decode_rpc_resp(raw: bytes, expected_nonce: bytes) -> dict | None:
    if len(raw) != RESP_STRUCT.size:
        return None
    (
        magic,
        nonce,
        seq,
        op,
        error,
        data_len,
        total_size,
        extra1,
        extra2,
        rollback,
        flags,
        sha_a,
        sha_b,
        _,
    ) = RESP_STRUCT.unpack(raw)
    if magic != RESP_MAGIC or nonce != expected_nonce:
        return None
    return {
        "seq": seq,
        "op": op,
        "error": error,
        "data_len": data_len,
        "total_size": total_size,
        "extra1": extra1,
        "extra2": extra2,
        "rollback": rollback,
        "flags": flags,
        "sha_a": sha_a,
        "sha_b": sha_b,
    }


def describe_partition(name: str, mount_point: str | None) -> str:
    known = {
        "cnflasha1": "p1 Updater boot partition (initrd / verifier)",
        "nflasha1": "p1 Updater boot partition (initrd / verifier)",
        "nflasha2": "p2 Camera settings & version (/setting/updater/dat4)",
        "nflasha3": "p3 AP kernel & system image (/system)",
        "nflasha7": "p7 Initial root filesystem",
        "nflasha8": "p8 CP coprocessor firmware (/cp)",
        "nflasha10": "p10 Persistent config (/tmp, /etc, /var)",
        "nflasha11": "p11 Runtime logs (/log)",
        "nflasha12": "p12 Certificates & LUTs (/cert)",
        "nflasha15": "p15 Main root filesystem (/usr, appFw.so)",
        "nflasha18": "p18 Lens data (/lens)",
        "nflashaB0": "eMMC hardware Boot0",
        "nflashaB1": "eMMC hardware Boot1",
        "nflasha": "Full eMMC user area (~1.82 GiB)",
    }
    return known.get(name) or known.get(name.removeprefix("c")) or (
        f"Mount {mount_point}" if mount_point else "eMMC partition"
    )


def parse_partition_manifest(text: str) -> list[dict]:
    parts = text.split("===MOUNTINFO===")
    part_lines = parts[0].splitlines() if parts else []
    mount_lines = parts[1].splitlines() if len(parts) > 1 else []

    mount_map: dict[str, tuple[str, bool]] = {}
    for line in mount_lines:
        cols = line.strip().split()
        if len(cols) >= 6:
            mount_map[cols[2]] = (cols[4], "rw" in cols[5].split(","))

    result: list[dict] = []
    for line in part_lines:
        cols = line.strip().split()
        if len(cols) == 4 and cols[0].isdigit() and cols[1].isdigit() and cols[2].isdigit():
            major, minor, blocks_kb, name = int(cols[0]), int(cols[1]), int(cols[2]), cols[3]
            if name.startswith(("nflasha", "cnflasha")):
                mp, rw = mount_map.get(f"{major}:{minor}", (None, False))
                result.append(
                    {
                        "name": name,
                        "major": major,
                        "minor": minor,
                        "size_bytes": blocks_kb * 1024,
                        "mount_point": mp,
                        "mount_rw": rw,
                        "description": describe_partition(name, mp),
                    }
                )
    return result


def resolve_partitions(names: list[str], listed: list[dict]) -> list[str]:
    """Map logical partition names (e.g. nflasha2) to actual device names (cnflasha2)."""
    present = {row["name"] for row in listed}
    resolved = [name if name in present or f"c{name}" not in present else f"c{name}" for name in names]
    missing = [name for name in resolved if name not in present]
    if missing:
        raise ValueError(f"Partition(s) not present on camera: {', '.join(missing)}")
    return resolved


class WorkerClient:
    """Single-session persistent RPC client with read-only guard and adaptive polling."""

    def __init__(
        self,
        session,
        nonce: bytes,
        job_dir: str,
        initial_status: dict,
        *,
        read_only: bool = False,
        logger=None,
        sleep=time.sleep,
        clock=time.monotonic,
    ):
        self.session = session
        self.nonce = nonce
        self.job_dir = job_dir
        self.initial_status = initial_status
        self.read_only = bool(read_only)
        self.logger = logger
        self._sleep = sleep
        self._clock = clock
        self._seq = 1
        self._closed = False

    @staticmethod
    def _to_jiritsu_path(abs_path: str) -> str:
        if abs_path.startswith("/tmp/jiritsu/"):
            return abs_path
        return "/tmp/jiritsu/../.." + abs_path

    @classmethod
    def _read_file(cls, session, abs_path: str, max_bytes: int, *, missing_ok: bool = True) -> bytes | None:
        session._select(cls._to_jiritsu_path(abs_path))
        try:
            data = session._read_selected(max_bytes)
            if len(data) > max_bytes:
                raise RpcProtocolError(f"Camera returned oversized file {abs_path}: {len(data)} > {max_bytes}")
            return data
        except Exception as error:
            if missing_ok and getattr(error, "status", None) == MISSING_STATUS:
                return None
            raise

    @classmethod
    def _write_file(cls, session, abs_path: str, data: bytes) -> None:
        if not (0 < len(data) <= MAX_JIRITSU_UPLOAD):
            raise ValueError(f"Jiritsu upload exceeds {MAX_JIRITSU_UPLOAD} B limit: {len(data)}")
        session._select(cls._to_jiritsu_path(abs_path))
        ack = session._jiritsu(16, b"\x00\xff\x00" + data)
        if ack != b"":
            raise RpcProtocolError("Unexpected non-empty Jiritsu write acknowledgement")

    @classmethod
    def _delete_file(cls, session, abs_path: str) -> None:
        session._select(cls._to_jiritsu_path(abs_path))
        session._jiritsu(18, b"\x00\xff")

    @classmethod
    def _poll_file(cls, session, abs_path: str, expected_size: int, timeout_s: float, *, sleep, clock) -> bytes:
        deadline = clock() + timeout_s
        while clock() < deadline:
            data = cls._read_file(session, abs_path, expected_size + 64, missing_ok=True)
            if data is not None:
                if len(data) != expected_size:
                    raise RpcProtocolError(
                        f"Unexpected camera status file length for {abs_path}: {len(data)} != {expected_size}"
                    )
                return data
            sleep(0.06)
        raise TimeoutError(f"Timed out waiting for camera worker status file: {abs_path}")

    @classmethod
    def load_verified_template(cls, template_path: Path | None = None) -> bytes:
        path = Path(template_path) if template_path is not None else resolve_asset("libJit_template.so")
        raw = path.read_bytes()
        if template_path is None:
            actual = hashlib.sha256(raw).hexdigest()
            expected = PINNED_ASSETS["libJit_template.so"]
            if actual != expected:
                raise ValueError(f"libJit_template.so SHA-256 mismatch: {actual} != {expected}")
        return raw

    @classmethod
    def bootstrap(
        cls,
        session,
        *,
        template_bytes: bytes | None = None,
        read_only: bool = False,
        idle_timeout_sec: int = 1800,
        logger=None,
        sleep=time.sleep,
        clock=time.monotonic,
    ) -> "WorkerClient":
        if template_bytes is None:
            template_bytes = cls.load_verified_template()

        if cls._read_file(session, "/tmp/jbusy", 64, missing_ok=True) is not None:
            raise RuntimeError("Camera reported /tmp/jbusy (busy); refusing to start worker.")

        existing = cls._read_file(session, LIB_PATH, MAX_JIRITSU_UPLOAD, missing_ok=True)
        if existing is not None:
            if is_own_stale_library(existing):
                if logger:
                    logger.warn("RPC", f"Removing stale libJit.so ({len(existing)} B) from a previous session")
                cls._delete_file(session, LIB_PATH)
                if cls._read_file(session, LIB_PATH, 64, missing_ok=True) is not None:
                    raise RuntimeError("Failed to remove stale /tmp/jiritsu/libJit.so; reboot camera and retry.")
            else:
                raise RuntimeError("Unrecognized /tmp/jiritsu/libJit.so present on camera; refusing to overwrite.")

        nonce = secrets.token_bytes(16)
        job_dir = "/tmp_wbshd/m4rpc_" + nonce.hex()
        patched = patch_bootstrap_template(template_bytes, nonce, job_dir, idle_timeout_sec)

        if logger:
            logger.info("RPC", f"Uploading precompiled camera worker ({len(patched)} B, read_only={read_only})")
        cls._write_file(session, LIB_PATH, patched)

        launch_raw = cls._poll_file(session, f"{job_dir}/launch", LAUNCH_STRUCT.size, 20.0, sleep=sleep, clock=clock)
        (
            l_magic,
            l_nonce,
            l_ver,
            l_phase,
            l_err,
            l_euid,
            l_loader_pid,
            l_cleanup,
            _l_child,
            _l_waited,
            _l_wstat,
            _l_fs,
        ) = LAUNCH_STRUCT.unpack(launch_raw)
        if l_magic != LAUNCH_MAGIC or l_nonce != nonce:
            raise RpcProtocolError("Camera worker launch nonce mismatch")
        if not (l_ver == 1 and l_phase == 3 and l_err == 0 and l_euid == 0 and l_cleanup == 0):
            raise RpcProtocolError(
                f"Camera worker failed to launch (phase={l_phase}, err={l_err}, euid={l_euid}, cleanup={l_cleanup})"
            )

        ready_raw = cls._poll_file(session, f"{job_dir}/ready", READY_STRUCT.size, 20.0, sleep=sleep, clock=clock)
        (
            r_magic,
            r_nonce,
            r_ver,
            r_err,
            r_euid,
            r_pid,
            r_ppid,
            r_loader_pid,
            r_fs,
            r_dat4,
            r_dat4_ok,
            r_p1_mnt,
            _,
            r_p1_bytes,
        ) = READY_STRUCT.unpack(ready_raw)
        if r_magic != READY_MAGIC or r_nonce != nonce:
            raise RpcProtocolError("Camera worker ready nonce mismatch")
        if not (r_ver == 1 and r_err == 0 and r_euid == 0 and r_ppid == 1 and r_loader_pid == l_loader_pid):
            raise RpcProtocolError(f"Camera worker ready check failed (err={r_err}, euid={r_euid}, ppid={r_ppid})")

        dat4_ver = decode_bcd(r_dat4) if r_dat4_ok else None
        status = {
            "euid": r_euid,
            "worker_pid": r_pid,
            "loader_pid": r_loader_pid,
            "tmpfs_avail_bytes": r_fs,
            "dat4_version": dat4_ver,
            "dat4_hex": to_hex(r_dat4) if r_dat4_ok else None,
            "p1_mounted": bool(r_p1_mnt),
            "p1_bytes": r_p1_bytes,
            "job_dir": job_dir,
            "nonce": nonce.hex(),
            "read_only": bool(read_only),
        }
        if logger:
            logger.info(
                "RPC",
                f"Camera worker ready (PID={r_pid}, dat4={dat4_ver or 'unknown'}, tmpfs={r_fs // (1024 * 1024)} MiB)",
            )
        return cls(
            session,
            nonce,
            job_dir,
            status,
            read_only=read_only,
            logger=logger,
            sleep=sleep,
            clock=clock,
        )

    def _guard_write(self, op: int, label: str) -> None:
        if self.read_only and op in WRITE_OPS:
            raise ReadOnlyGuardError(
                f"Blocked mutating RPC '{label}' (op={op}) because this session is in read-only mode."
            )

    def _call(
        self,
        op: int,
        *,
        offset: int = 0,
        length: int = 0,
        target: str = "",
        sha_a: bytes = b"",
        sha_b: bytes = b"",
        sha_c: bytes = b"",
        flags: int = 0,
        timeout_s: float = 60.0,
        on_progress_poll=None,
        label: str = "",
    ) -> dict:
        if self._closed:
            raise RuntimeError("WorkerClient is closed")
        self._guard_write(op, label or f"op_{op}")

        seq = self._seq
        self._seq += 1
        req_buf = encode_rpc_req(self.nonce, seq, op, offset, length, target, sha_a, sha_b, sha_c, flags)

        # Adaptive polling: avoid flooding USB during long camera-side operations.
        poll_interval = 0.30 if op in LONG_POLL_OPS else 0.05
        deadline = self._clock() + timeout_s
        try:
            self._write_file(self.session, f"{self.job_dir}/req", req_buf)
            while self._clock() < deadline:
                raw = self._read_file(self.session, f"{self.job_dir}/resp", RESP_STRUCT.size + 16, missing_ok=True)
                if raw is not None:
                    resp = decode_rpc_resp(raw, self.nonce)
                    if resp is not None:
                        if resp["seq"] == seq:
                            return resp
                        if resp["seq"] == 0:
                            raise RpcProtocolError(
                                f"Camera worker rejected malformed RPC request (op={op}, seq={seq}, errno={resp['error']})"
                            )
                if on_progress_poll is not None:
                    try:
                        pr_raw = self._read_file(
                            self.session, f"{self.job_dir}/progress", PROG_STRUCT.size + 16, missing_ok=True
                        )
                    except Exception:
                        pr_raw = None
                    if pr_raw is not None and len(pr_raw) == PROG_STRUCT.size:
                        pm, p_seq, p_stage, p_done, p_total, p_err, _ = PROG_STRUCT.unpack(pr_raw)
                        if pm == PROG_MAGIC and p_seq == seq:
                            on_progress_poll(p_done, p_total, p_stage, p_err)
                self._sleep(poll_interval)
            raise TimeoutError(f"RPC command timed out after {timeout_s:.0f}s (op={op}, seq={seq})")
        except (TimeoutError, MacUsbError) as exc:
            if op in (OP_WRITE_DAT4, OP_P1_COMMIT):
                raise CommitOutcomeUnknownError(
                    f"USB communication lost or timed out after submitting {label or f'op_{op}'}: {exc}. "
                    "Do NOT power off or retry writes blindly. Reconnect and run a read-only inspection first.",
                    operation=label or f"op_{op}",
                    cause=exc,
                ) from exc
            raise

    def ping(self) -> dict:
        r = self._call(OP_PING, label="OP_PING")
        if r["error"] != 0:
            raise RpcProtocolError(f"OP_PING failed (errno={r['error']})")
        dat4_ok = bool(r["flags"] & 1)
        d4 = r["sha_a"][:2]
        return {
            "euid": r["extra2"],
            "worker_pid": self.initial_status["worker_pid"],
            "tmpfs_avail_bytes": r["extra1"],
            "dat4_version": decode_bcd(d4) if dat4_ok else None,
            "dat4_hex": to_hex(d4) if dat4_ok else None,
            "p1_mounted": (r["flags"] & 2) == 0,
            "p1_bytes": r["total_size"],
            "read_only": self.read_only,
        }

    def list_partitions(self) -> list[dict]:
        r = self._call(OP_LIST_PARTITIONS, label="OP_LIST_PARTITIONS")
        if r["error"] != 0:
            raise RpcProtocolError(f"OP_LIST_PARTITIONS failed (errno={r['error']})")
        data = self._read_file(self.session, f"{self.job_dir}/out.bin", r["data_len"] + 64, missing_ok=False)
        assert data is not None
        if hashlib.sha256(data).digest() != r["sha_a"]:
            raise RpcProtocolError("Partition manifest SHA-256 mismatch")
        return parse_partition_manifest(data.decode("utf-8", errors="replace"))

    def read_partition_to_stream(self, partition_name: str, stream, *, on_progress=None) -> dict:
        digest = hashlib.sha256()
        offset = 0
        total = -1
        chunks = 0
        while total < 0 or offset < total:
            r = self._call(
                OP_READ_BLOCK,
                offset=offset,
                length=READ_CHUNK_BYTES,
                target=partition_name,
                label="OP_READ_BLOCK",
            )
            if r["error"] != 0:
                raise RpcProtocolError(f"Read of {partition_name} @ {offset} failed (errno={r['error']})")
            if total < 0:
                total = r["total_size"]
            chunk = self._read_file(self.session, f"{self.job_dir}/out.bin", r["data_len"] + 64, missing_ok=False)
            assert chunk is not None
            if len(chunk) != r["data_len"]:
                raise RpcProtocolError(f"Chunk length mismatch ({len(chunk)} != {r['data_len']})")
            if hashlib.sha256(chunk).digest() != r["sha_a"]:
                raise RpcProtocolError(f"Chunk SHA-256 mismatch at offset {offset}")
            stream.write(chunk)
            digest.update(chunk)
            offset += len(chunk)
            chunks += 1
            if on_progress is not None:
                on_progress(offset, total, chunks)
        stream.flush()
        host_sha = digest.digest()
        hr = self._call(OP_HASH_BLOCK, target=partition_name, timeout_s=120.0, label="OP_HASH_BLOCK")
        if hr["error"] != 0:
            raise RpcProtocolError(f"On-camera full-partition SHA-256 check failed (errno={hr['error']})")
        if host_sha != hr["sha_a"]:
            raise RpcProtocolError("Host SHA-256 does not match camera's whole-partition SHA-256; image rejected")
        return {
            "partition": partition_name,
            "bytes": total,
            "chunks": chunks,
            "sha256": host_sha.hex(),
            "camera_hash_matched": True,
        }

    def read_partition_bytes(self, partition_name: str, *, on_progress=None) -> tuple[bytes, dict]:
        buf = io.BytesIO()
        receipt = self.read_partition_to_stream(partition_name, buf, on_progress=on_progress)
        return buf.getvalue(), receipt

    def write_dat4(self, expected_current: str, target_version: str) -> dict:
        self._guard_write(OP_WRITE_DAT4, "OP_WRITE_DAT4")
        old_b = encode_bcd(expected_current)
        new_b = encode_bcd(target_version)
        r = self._call(OP_WRITE_DAT4, sha_a=old_b + new_b, label="OP_WRITE_DAT4")
        if r["error"] == -84:
            actual_hex = to_hex(r["sha_a"][:2])
            raise RuntimeError(
                f"Camera dat4 did not match expected version {expected_current} (actual bytes: {actual_hex}); write refused."
            )
        if r["error"] == -19:
            raise RuntimeError("/setting (/dev/nflasha2) is not mounted on the camera; dat4 was not modified.")
        if r["error"] != 0:
            raise RpcProtocolError(f"OP_WRITE_DAT4 failed (errno={r['error']})")
        rb_version = decode_bcd(r["sha_a"][2:4])
        if rb_version != target_version:
            raise RpcProtocolError(f"dat4 readback ({rb_version}) did not match target ({target_version})")
        return {
            "old_version": expected_current,
            "new_version": rb_version,
            "no_change": r["flags"] == 1,
            "verified": r["flags"] in (1, 2),
        }

    def commit_p1_windows(
        self,
        original_p1: bytes,
        candidate_p1: bytes,
        windows: list[dict],
        *,
        evidence_dir: Path | None = None,
        on_progress=None,
    ) -> dict:
        self._guard_write(OP_P1_COMMIT, "OP_P1_COMMIT")
        if not windows:
            raise ValueError("No diff windows to commit")

        table_buf = bytearray()
        stage_bytes = 0
        total_w = len(windows)
        for idx, w in enumerate(windows):
            bef = w["before_bytes"]
            aft = w["after_bytes"]
            table_buf.extend(ROW_STRUCT.pack(w["offset"], w["length"], w["before_sha256"], w["after_sha256"]))
            pkt = bef + aft
            stage_bytes += len(pkt)
            self._write_file(self.session, f"{self.job_dir}/w{idx:04d}", pkt)
            if on_progress is not None:
                on_progress("staging", idx + 1, total_w)

        table_bytes = bytes(table_buf)
        self._write_file(self.session, f"{self.job_dir}/p1_table", table_bytes)

        table_sha = hashlib.sha256(table_bytes).digest()
        before_sha = hashlib.sha256(original_p1).digest()
        after_sha = hashlib.sha256(candidate_p1).digest()

        if evidence_dir is not None:
            atomic_json(
                Path(evidence_dir) / "commit_intent.json",
                {
                    "schema": "a7m4-mac-p1-commit-intent/1",
                    "nonce": self.nonce.hex(),
                    "job_dir": self.job_dir,
                    "windows": total_w,
                    "stage_bytes": stage_bytes,
                    "table_sha256": table_sha.hex(),
                    "before_sha256": before_sha.hex(),
                    "after_sha256": after_sha.hex(),
                    "automatic_retry": False,
                },
            )

        if on_progress is not None:
            on_progress("committing", total_w, total_w)

        r = self._call(
            OP_P1_COMMIT,
            offset=total_w,
            length=stage_bytes,
            sha_a=table_sha,
            sha_b=before_sha,
            sha_c=after_sha,
            timeout_s=180.0,
            label="OP_P1_COMMIT",
        )
        if r["error"] != 0:
            rb_msg = {
                1: "camera automatically rolled back and verified original partition hash",
                2: "WARNING: automatic rollback was NOT fully confirmed; do NOT power off and inspect logs",
            }.get(r["rollback"], "no physical flash writes occurred")
            raise RpcProtocolError(f"OP_P1_COMMIT failed (errno={r['error']}; {rb_msg})")
        if r["rollback"] != 0 or not (r["flags"] & 8) or r["sha_b"] != after_sha:
            raise RpcProtocolError("Post-commit whole-partition hash or status flags did not match target")
        return {
            "before_sha256": r["sha_a"].hex(),
            "after_sha256": r["sha_b"].hex(),
            "write_calls": r["extra1"],
            "write_bytes": r["extra2"],
            "rollback": r["rollback"],
            "flags": r["flags"],
        }

    def close(self) -> None:
        if self._closed:
            return
        try:
            if getattr(self.session, "wire", None) is None or self.session.wire.healthy:
                self._call(OP_EXIT, timeout_s=5.0, label="OP_EXIT")
        except Exception:
            pass
        finally:
            self._closed = True

    def __enter__(self) -> "WorkerClient":
        return self

    def __exit__(self, exc_type, exc, tb) -> bool:
        self.close()
        return False
