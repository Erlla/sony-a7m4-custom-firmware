"""Decoupled ServiceManager with Read-Only / Dry-Run modes, SleepGuard, and OUTCOME_UNKNOWN safety latch."""
from __future__ import annotations

import fcntl
import json
import os
from pathlib import Path
import shutil
import threading
import time
import uuid

from .bodydata_verify import verify_bodydata
from .constants import DEFAULT_IDLE_TIMEOUT_SEC, NORMAL_PID, P1_BYTES
from .iokit import probe_usb_registry, require_single_camera
from .logging_utils import (
    SessionLogger,
    atomic_json,
    default_data_root,
    file_stamp,
    restore_owner_permissions,
)
from .p1_patcher import inspect_p1, plan_bypass, plan_restore
from .rpc_client import (
    CommitOutcomeUnknownError,
    ReadOnlyGuardError,
    WorkerClient,
    resolve_partitions,
)
from .senser_transport import MacCameraSession, stop_lingering_service
from .sleep_guard import SleepGuard
from .usb_capture import release_interface_to_os
from .version_bcd import encode_bcd


class OutcomeUnknownLatchError(RuntimeError):
    """Refuses further writes until a read-only verification resolves an unknown commit outcome."""


class InstanceLockError(RuntimeError):
    """Raised when another instance of a7m4-mac already holds the camera session lock."""


class DiskSpaceError(OSError):
    """Raised when free disk space is below the required safety margin."""


class InstanceLock:
    """Cross-process non-blocking fcntl.flock guard so two processes never fight over USB."""

    def __init__(self, lock_path: Path):
        self.lock_path = Path(lock_path)
        self._handle = None

    @property
    def held(self) -> bool:
        return self._handle is not None

    def acquire(self) -> None:
        if self._handle is not None:
            return
        self.lock_path.parent.mkdir(parents=True, exist_ok=True)
        restore_owner_permissions(self.lock_path.parent)
        handle = self.lock_path.open("a+b")
        restore_owner_permissions(self.lock_path)
        try:
            fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            handle.close()
            raise InstanceLockError(
                f"Another a7m4-mac session is already running ({self.lock_path}). "
                "Wait for it to finish before starting a second session."
            ) from exc
        self._handle = handle

    def release(self) -> None:
        handle = self._handle
        self._handle = None
        if handle is None:
            return
        try:
            fcntl.flock(handle.fileno(), fcntl.LOCK_UN)
        except OSError:
            pass
        try:
            handle.close()
        except OSError:
            pass

    def __del__(self) -> None:
        self.release()


def require_free_disk_space(target_dir: Path, required_bytes: int, *, disk_usage_fn=None) -> int:
    """Verify target_dir has at least required_bytes free before starting a backup or patch."""
    target_dir = Path(target_dir)
    target_dir.mkdir(parents=True, exist_ok=True)
    usage = (disk_usage_fn or shutil.disk_usage)(target_dir)
    if usage.free < required_bytes:
        raise DiskSpaceError(
            f"Insufficient free disk space at {target_dir}: "
            f"{usage.free // (1024 * 1024)} MiB free, need at least {required_bytes // (1024 * 1024)} MiB."
        )
    return int(usage.free)


class ServiceManager:
    """Manages one persistent Service Mode (0336) session with strict safety invariants."""

    def __init__(
        self,
        *,
        data_root: Path | None = None,
        read_only: bool = False,
        dry_run: bool = False,
        idle_timeout_sec: int = DEFAULT_IDLE_TIMEOUT_SEC,
        keepalive_interval_sec: float | None = None,
        on_line=None,
        on_progress=None,
        session_factory=None,
        iokit_fetcher=None,
        template_bytes: bytes | None = None,
        inspect_p1_fn=None,
        plan_bypass_fn=None,
        plan_restore_fn=None,
        sleep_guard: SleepGuard | None = None,
        disk_usage_fn=None,
        sleep=time.sleep,
        clock=time.monotonic,
    ):
        self.data_root = Path(data_root) if data_root is not None else default_data_root()
        self.data_root.mkdir(parents=True, exist_ok=True)
        # Dry-run strictly implies read_only at the RPC layer!
        self.dry_run = bool(dry_run)
        self.read_only = bool(read_only or dry_run)
        self.idle_timeout_sec = int(idle_timeout_sec)
        # Default 5s read-only USB keepalive on real hardware prevents macOS/camera idle drops;
        # disabled by default for mock session_factory unit tests unless explicitly enabled.
        if keepalive_interval_sec is None:
            self.keepalive_interval_sec = 0.0 if session_factory is not None else 5.0
        else:
            self.keepalive_interval_sec = max(0.0, float(keepalive_interval_sec))

        self._on_line = on_line
        self._on_progress = on_progress or (lambda done, total, label: None)
        self._session_factory = session_factory
        self._iokit_fetcher = iokit_fetcher
        self._template_bytes = template_bytes
        self._inspect_p1 = inspect_p1_fn or inspect_p1
        self._plan_bypass = plan_bypass_fn or plan_bypass
        self._plan_restore = plan_restore_fn or plan_restore
        self._sleep_guard = sleep_guard if sleep_guard is not None else SleepGuard()
        self._disk_usage_fn = disk_usage_fn
        self._sleep = sleep
        self._clock = clock

        self.session_dir = self.data_root / "sessions" / f"{file_stamp()}_{uuid.uuid4().hex[:8]}"
        self.logger = SessionLogger(self.session_dir, sink=on_line)
        self._instance_lock = InstanceLock(self.data_root / "tool.lock")
        self._latch_path = self.data_root / "outcome_unknown.lock.json"

        self._session_ctx = None
        self.session = None
        self.client: WorkerClient | None = None
        self.body_tag: str = "default"
        self.last_status: dict = {}
        self.last_partitions: list[dict] = []
        self.outcome_unknown: dict | None = self._load_persisted_latch()
        self._rpc_lock = threading.RLock()
        self._keepalive_stop = threading.Event()
        self._keepalive_thread: threading.Thread | None = None
        self.keepalive_pings: int = 0

    def _load_persisted_latch(self) -> dict | None:
        if not self._latch_path.is_file():
            return None
        try:
            data = json.loads(self._latch_path.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                return data
        except Exception as err:
            return {"operation": "unknown", "error": f"Unreadable outcome_unknown latch file: {err}"}
        return None

    def _set_outcome_unknown(self, payload: dict) -> None:
        self.outcome_unknown = dict(payload)
        atomic_json(self.session_dir / "outcome_unknown.json", self.outcome_unknown)
        atomic_json(self._latch_path, self.outcome_unknown)

    def _clear_outcome_unknown(self) -> None:
        if self.outcome_unknown is not None:
            atomic_json(self.session_dir / "outcome_unknown_cleared.json", self.outcome_unknown)
        self.outcome_unknown = None
        try:
            self._latch_path.unlink(missing_ok=True)
        except OSError:
            pass

    @property
    def active(self) -> bool:
        return self.client is not None and not self.client._closed and self.session is not None

    def _backups_dir(self) -> Path:
        root = self.data_root / "backups"
        if self.body_tag and self.body_tag != "default":
            target = root / self.body_tag
        else:
            target = root
        target.mkdir(parents=True, exist_ok=True)
        restore_owner_permissions(root)
        restore_owner_permissions(target)
        return target

    def _preflight_p1_commit(self, worker_status: dict, windows: list[dict]) -> None:
        """Verify p1 is unmounted and camera RAM (/tmp_wbshd) has room before staging windows."""
        if worker_status.get("p1_mounted"):
            raise RuntimeError(
                "Camera reports /dev/cnflasha1 (p1) is currently mounted; refusing to write a mounted partition."
            )
        stage_bytes = sum(2 * int(w["length"]) for w in windows)
        tmpfs_avail = int(worker_status.get("tmpfs_avail_bytes") or 0)
        needed = stage_bytes + 4 * 1024 * 1024
        if tmpfs_avail > 0 and tmpfs_avail < needed:
            raise RuntimeError(
                f"Camera temporary RAM disk (/tmp_wbshd) has only {tmpfs_avail // (1024 * 1024)} MiB free, "
                f"need at least {needed // (1024 * 1024)} MiB to stage p1 windows safely."
            )

    def _check_outcome_latch(self, *, allow_read_only: bool = False) -> None:
        if self.outcome_unknown is not None and not allow_read_only:
            raise OutcomeUnknownLatchError(
                f"Previous write ({self.outcome_unknown.get('operation')}) ended with UNKNOWN outcome. "
                "Automatic retries and further writes are locked. Run a read-only 'inspect' first."
            )

    def _require_active(self) -> WorkerClient:
        if not self.active:
            raise RuntimeError("Not in Service Mode. Call enter_service() first.")
        assert self.client is not None
        try:
            self.last_status = self.client.ping()
            return self.client
        except Exception as err:
            self.logger.error("RPC", f"Service Mode ping failed: {err}")
            self._close_active(stop_camera_service=False)
            raise RuntimeError(f"Service Mode connection lost ({err}). Reconnect and re-enter Service Mode.") from err

    def _start_keepalive(self) -> None:
        self._stop_keepalive()
        if self.keepalive_interval_sec <= 0:
            return
        self._keepalive_stop.clear()

        def _loop():
            while not self._keepalive_stop.wait(self.keepalive_interval_sec):
                if not self.active:
                    break
                # Never contend with an active backup, inspect, or commit!
                if not self._rpc_lock.acquire(blocking=False):
                    continue
                try:
                    if not self.active or self.client is None:
                        break
                    self.last_status = self.client.ping()
                    self.keepalive_pings += 1
                except Exception as err:
                    self.logger.warn("KEEPALIVE", f"Camera Service Mode dropped while idle: {err}")
                    self._close_active(stop_camera_service=False, join_keepalive=False)
                    break
                finally:
                    self._rpc_lock.release()

        self._keepalive_thread = threading.Thread(target=_loop, name="a7m4-keepalive", daemon=True)
        self._keepalive_thread.start()

    def _stop_keepalive(self, *, join: bool = True) -> None:
        self._keepalive_stop.set()
        thr = self._keepalive_thread
        self._keepalive_thread = None
        if join and thr is not None and thr is not threading.current_thread():
            thr.join(timeout=2.0)

    def _close_active(self, *, stop_camera_service: bool = True, join_keepalive: bool = True) -> None:
        self._stop_keepalive(join=join_keepalive)
        if self.client is not None:
            try:
                self.client.close()
            except Exception as err:
                self.logger.warn("RPC", f"Worker close note: {err}")
            finally:
                self.client = None
        if self._session_ctx is not None:
            try:
                if not stop_camera_service and self.session is not None and getattr(self.session, "wire", None) is not None:
                    self.session.wire.healthy = False
                self._session_ctx.__exit__(None, None, None)
            except Exception as err:
                self.logger.warn("USB", f"Session close note: {err}")
            finally:
                self._session_ctx = None
                self.session = None
        self._sleep_guard.stop()
        self._instance_lock.release()

    def status(self) -> dict:
        return {
            "active": self.active,
            "read_only": self.read_only,
            "dry_run": self.dry_run,
            "body_tag": self.body_tag,
            "session_dir": str(self.session_dir),
            "outcome_unknown": self.outcome_unknown,
            "worker_status": self.last_status,
            "partitions": self.last_partitions,
            "sleep_guard_active": self._sleep_guard.active,
            "keepalive_pings": self.keepalive_pings,
        }

    def enter_service(self) -> dict:
        with self._rpc_lock:
            return self._enter_service_locked()

    def _enter_service_locked(self) -> dict:
        if self.active:
            client = self._require_active()
            self.last_partitions = client.list_partitions()
            self.logger.info("SESSION", f"Reusing active Service Mode session ({self.body_tag})")
            return {
                "action": "enter_service",
                "ok": True,
                "reused": True,
                "active": True,
                "read_only": self.read_only,
                "dry_run": self.dry_run,
                "body_tag": self.body_tag,
                "worker_status": self.last_status,
                "partitions": self.last_partitions,
                "session_dir": str(self.session_dir),
            }

        self.logger.info("PREFLIGHT", f"Entering Service Mode (read_only={self.read_only}, dry_run={self.dry_run})")
        self._instance_lock.acquire()
        try:
            if self._session_factory is not None:
                ctx = self._session_factory()
                self.body_tag = getattr(ctx, "body_tag", "body_mock0001")
                session = ctx.__enter__()
            else:
                dev = require_single_camera(fetcher=self._iokit_fetcher)
                self.body_tag = dev.body_tag
                attach_only = dev.is_service
                self.logger.info(
                    "PREFLIGHT",
                    f"Detected single A7 IV in {'Service (0336)' if attach_only else 'Mass Storage (0DA5)'} mode",
                    body_tag=self.body_tag,
                    location_id=dev.location_id,
                )
                ctx = MacCameraSession(
                    attach_service_only=attach_only,
                    logger=self.logger,
                    sleep=self._sleep,
                    clock=self._clock,
                )
                session = ctx.__enter__()
        except BaseException:
            self._instance_lock.release()
            raise

        self._session_ctx = ctx
        self.session = session
        self._sleep_guard.start()

        try:
            self.client = WorkerClient.bootstrap(
                session,
                template_bytes=self._template_bytes,
                read_only=self.read_only,
                idle_timeout_sec=self.idle_timeout_sec,
                logger=self.logger,
                sleep=self._sleep,
                clock=self._clock,
            )
            self.last_status = self.client.ping()
            self.last_partitions = self.client.list_partitions()
        except BaseException:
            self._close_active(stop_camera_service=False)
            raise

        self._start_keepalive()
        result = {
            "action": "enter_service",
            "ok": True,
            "reused": False,
            "active": True,
            "read_only": self.read_only,
            "dry_run": self.dry_run,
            "body_tag": self.body_tag,
            "worker_status": self.last_status,
            "partitions": self.last_partitions,
            "session_dir": str(self.session_dir),
        }
        atomic_json(self.session_dir / "enter_service.json", result)
        return result

    def _atomic_stream_backup(self, client: WorkerClient, partition: str, dest_file: Path, label: str) -> dict:
        """Write partition stream to .partial, fsync, verify camera hash, then atomically rename.

        On USB disconnect or error, removes the incomplete .partial file cleanly.
        """
        partial = dest_file.with_suffix(dest_file.suffix + ".partial")
        try:
            with partial.open("xb") as stream:
                rec = client.read_partition_to_stream(
                    partition,
                    stream,
                    on_progress=lambda d, t, c: self._on_progress(d, max(1, t), f"{label} ({d / 1048576:.1f}/{t / 1048576:.1f} MiB)"),
                )
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(partial, dest_file)
            restore_owner_permissions(dest_file)
            sha_file = dest_file.with_suffix(dest_file.suffix + ".sha256")
            sha_file.write_text(f"{rec['sha256']}  {dest_file.name}\n", encoding="utf-8", newline="\n")
            restore_owner_permissions(sha_file)
            return dict(rec, local_path=str(dest_file))
        except BaseException:
            if partial.exists():
                try:
                    partial.unlink()
                    self.logger.warn("BACKUP", f"Removed incomplete partial file {partial.name} after transfer error")
                except OSError:
                    pass
            raise

    def _save_p1_bytes(self, raw: bytes, sha_hex: str, prefix: str) -> Path:
        dest = self._backups_dir() / f"{prefix}_{file_stamp()}_{sha_hex[:8]}.bin"
        if not dest.exists():
            partial = dest.with_suffix(".bin.partial")
            try:
                with partial.open("xb") as fh:
                    fh.write(raw)
                    fh.flush()
                    os.fsync(fh.fileno())
                os.replace(partial, dest)
                restore_owner_permissions(dest)
                sha_file = dest.with_suffix(".bin.sha256")
                sha_file.write_text(f"{sha_hex}  {dest.name}\n", encoding="utf-8", newline="\n")
                restore_owner_permissions(sha_file)
            except BaseException:
                if partial.exists():
                    partial.unlink(missing_ok=True)
                raise
        return dest

    def inspect_camera(self, *, read_p1: bool = True) -> dict:
        """Read-only camera inspection; also clears OUTCOME_UNKNOWN after confirming state."""
        with self._rpc_lock:
            return self._inspect_camera_locked(read_p1=read_p1)

    def _inspect_camera_locked(self, *, read_p1: bool = True) -> dict:
        client = self._require_active()
        st = client.ping()
        parts = client.list_partitions()
        self.last_status = st
        self.last_partitions = parts
        p1_info = None
        p1_backup = None
        if read_p1:
            self.logger.info("INSPECT", "Streaming full p1 partition (25,100,288 B) for read-only inspection")
            raw, receipt = client.read_partition_bytes(
                "cnflasha1",
                on_progress=lambda d, t, c: self._on_progress(d, max(1, t), "Inspecting p1"),
            )
            p1_backup = str(self._save_p1_bytes(raw, receipt["sha256"], "p1_inspect"))
            p1_info = self._inspect_p1(raw)
            self.logger.info("INSPECT", f"p1 status: {p1_info['trust_label']} (sha256={receipt['sha256'][:12]})")
            if self.outcome_unknown is not None:
                self.logger.info("RECOVERY", "Read-only p1 inspection completed; clearing OUTCOME_UNKNOWN latch")
                self._clear_outcome_unknown()

        result = {
            "action": "inspect",
            "ok": True,
            "active": True,
            "read_only": self.read_only,
            "body_tag": self.body_tag,
            "worker_status": st,
            "partitions": parts,
            "p1": p1_info,
            "p1_backup": p1_backup,
        }
        atomic_json(self.session_dir / "inspect.json", result)
        return result

    def backup_partitions(self, partitions: list[str], *, output_dir: Path | None = None) -> dict:
        """Read-only USB streaming backup with per-chunk and whole-partition SHA-256 verification."""
        with self._rpc_lock:
            return self._backup_partitions_locked(partitions, output_dir=output_dir)

    def _backup_partitions_locked(self, partitions: list[str], *, output_dir: Path | None = None) -> dict:
        if not partitions:
            raise ValueError("Specify at least one partition to back up")
        client = self._require_active()
        listed = client.list_partitions()
        resolved = resolve_partitions(partitions, listed)
        size_by_name = {row["name"]: int(row.get("size_bytes", 0)) for row in listed}
        estimated_bytes = sum(size_by_name.get(name, P1_BYTES) for name in resolved)
        dest_dir = Path(output_dir).expanduser().resolve() if output_dir else self._backups_dir()
        dest_dir.mkdir(parents=True, exist_ok=True)
        require_free_disk_space(dest_dir, estimated_bytes + 64 * 1024 * 1024, disk_usage_fn=self._disk_usage_fn)

        records = []
        for idx, name in enumerate(resolved, 1):
            self.logger.info("BACKUP", f"[{idx}/{len(resolved)}] Streaming /dev/{name} over USB")
            out_file = dest_dir / f"{name}_{file_stamp()}_{uuid.uuid4().hex[:4]}.bin"
            rec = self._atomic_stream_backup(client, name, out_file, f"Backup {name}")
            self.logger.info("BACKUP", f"Verified {name} -> {out_file.name} (sha256={rec['sha256'][:12]})")
            records.append(rec)

        result = {
            "action": "backup",
            "ok": True,
            "active": True,
            "body_tag": self.body_tag,
            "output_dir": str(dest_dir),
            "backups": records,
        }
        atomic_json(self.session_dir / "backup.json", result)
        return result

    def verify_firmware_file(self, path: Path, *, expected_sha256: str | None = None, allow_small_fixture: bool = False) -> dict:
        self.logger.info("VERIFY_DAT", f"Verifying BODYDATA.DAT at {path}")
        report = verify_bodydata(
            path,
            expected_sha256=expected_sha256,
            allow_small_fixture=allow_small_fixture,
            on_progress=lambda d, t: self._on_progress(d, max(1, t), "Hashing BODYDATA.DAT"),
        )
        if report["ok"]:
            self.logger.info("VERIFY_DAT", f"BODYDATA.DAT verified ({report['sha256'][:16]}...)")
        else:
            self.logger.warn("VERIFY_DAT", f"BODYDATA.DAT status={report['status']}", errors=report["errors"])
        atomic_json(self.session_dir / "verify_bodydata.json", report)
        return report

    def stability_test(self, *, duration_sec: float = 60.0, ping_interval_sec: float = 3.0) -> dict:
        """Read-only Service Mode USB stability soak test (0 writes).

        Holds the Service Mode connection for ``duration_sec``, pinging every
        ``ping_interval_sec`` seconds, then runs a full read-only ``p1`` inspection
        at the end to verify zero USB drops across the entire window.
        """
        duration_sec = max(1.0, min(600.0, float(duration_sec)))
        ping_interval_sec = max(0.05, min(15.0, float(ping_interval_sec)))
        with self._rpc_lock:
            client = self._require_active()
            start = self._clock()
            end = start + duration_sec
            pings = 0
            self.logger.info(
                "STABILITY",
                f"Starting {duration_sec:.0f}s read-only USB stability test (0 camera writes)",
            )
            while True:
                now = self._clock()
                elapsed = max(0.0, now - start)
                self.last_status = client.ping()
                pings += 1
                self._on_progress(
                    min(elapsed, duration_sec),
                    duration_sec,
                    f"USB soak test ({elapsed:.0f}/{duration_sec:.0f}s, {pings} pings OK)",
                )
                if now >= end:
                    break
                self._sleep(min(ping_interval_sec, max(0.0, end - now)))

            self.logger.info("STABILITY", f"Soak passed ({pings} pings over {duration_sec:.0f}s); running final p1 read check")
            insp = self._inspect_camera_locked(read_p1=True)
            result = {
                "action": "stability_test",
                "ok": True,
                "active": True,
                "read_only": True,
                "wrote_camera": False,
                "duration_sec": round(self._clock() - start, 2),
                "pings_ok": pings,
                "body_tag": self.body_tag,
                "worker_status": insp["worker_status"],
                "p1": insp["p1"],
            }
            atomic_json(self.session_dir / "stability_test.json", result)
            return result

    def set_version(self, target_version: str = "6.00") -> dict:
        with self._rpc_lock:
            return self._set_version_locked(target_version)

    def _set_version_locked(self, target_version: str = "6.00") -> dict:
        encode_bcd(target_version)
        self._check_outcome_latch()
        client = self._require_active()
        st = client.ping()
        cur_ver = st.get("dat4_version")
        if not cur_ver:
            raise RuntimeError("Could not read current /setting/updater/dat4 version from camera")

        if self.dry_run:
            plan = {
                "action": "set_version",
                "ok": True,
                "dry_run": True,
                "wrote_camera": False,
                "old_version": cur_ver,
                "target_version": target_version,
                "would_change": cur_ver != target_version,
            }
            self.logger.info("DRY_RUN", f"Dry-run dat4 plan: {cur_ver} -> {target_version} (0 bytes written)")
            atomic_json(self.session_dir / "set_version_dry_run.json", plan)
            return plan

        if self.read_only:
            raise ReadOnlyGuardError("Blocked set_version because this session is in read-only mode.")

        require_free_disk_space(self._backups_dir(), 16 * 1024 * 1024, disk_usage_fn=self._disk_usage_fn)
        backup_path = self._backups_dir() / f"dat4_{cur_ver}_{file_stamp()}.orig"
        backup_path.write_bytes(encode_bcd(cur_ver))
        restore_owner_permissions(backup_path)
        self.logger.info("DAT4", f"Backed up original dat4 ({cur_ver}) to {backup_path.name}")
        try:
            res = client.write_dat4(cur_ver, target_version)
        except CommitOutcomeUnknownError as err:
            self._set_outcome_unknown(
                {
                    "operation": "set_version",
                    "expected_before": cur_ver,
                    "expected_after": target_version,
                    "error": str(err),
                }
            )
            self.logger.error("DAT4", str(err))
            self._close_active(stop_camera_service=False)
            raise

        self.last_status = client.ping()
        self.logger.info("DAT4", f"Updated dat4: {res['old_version']} -> {res['new_version']}")
        out = {
            "action": "set_version",
            "ok": True,
            "dry_run": False,
            "wrote_camera": not res["no_change"],
            "dat4": res,
            "dat4_backup": str(backup_path),
            "worker_status": self.last_status,
        }
        atomic_json(self.session_dir / "set_version.json", out)
        return out

    def patch_p1(self) -> dict:
        with self._rpc_lock:
            return self._patch_p1_locked()

    def _patch_p1_locked(self) -> dict:
        self._check_outcome_latch()
        require_free_disk_space(self._backups_dir(), 256 * 1024 * 1024, disk_usage_fn=self._disk_usage_fn)
        client = self._require_active()
        self.logger.info("PATCH_P1", "Reading full p1 partition before planning bypass")
        raw, receipt = client.read_partition_bytes(
            "cnflasha1",
            on_progress=lambda d, t, c: self._on_progress(d, max(1, t), "Backing up p1"),
        )
        try:
            st = self._inspect_p1(raw)["trust_state"]
            prefix = "p1_orig" if st in ("stock_key_gate", "user_key_gate") else "p1_patched"
        except Exception:
            prefix = "p1_unrecognized"
        backup_path = self._save_p1_bytes(raw, receipt["sha256"], prefix)
        self.logger.info("PATCH_P1", f"Saved pre-patch p1 backup to {backup_path.name}")

        plan = self._plan_bypass(raw, self.session_dir / "p1_plan")

        if self.dry_run:
            summary = {
                "action": "patch_p1",
                "ok": True,
                "dry_run": True,
                "wrote_camera": False,
                "no_change": plan["no_change"],
                "lineage": plan["lineage"],
                "before": plan["before"],
                "after": plan["after"],
                "window_count": len(plan["windows"]),
                "changed_bytes": plan["changed_bytes"],
                "p1_backup": str(backup_path),
            }
            self.logger.info(
                "DRY_RUN",
                f"Dry-run p1 plan complete: {len(plan['windows'])} windows, {plan['changed_bytes']} changed bytes (0 bytes written)",
            )
            atomic_json(self.session_dir / "patch_p1_dry_run.json", summary)
            return summary

        if self.read_only:
            raise ReadOnlyGuardError("Blocked patch_p1 because this session is in read-only mode.")

        if plan["no_change"]:
            self.logger.info("PATCH_P1", "p1 already has the 4-site bypass applied; nothing to write")
            out = {
                "action": "patch_p1",
                "ok": True,
                "dry_run": False,
                "wrote_camera": False,
                "no_change": True,
                "p1": plan["after"],
                "p1_backup": str(backup_path),
            }
            atomic_json(self.session_dir / "patch_p1.json", out)
            return out

        self._preflight_p1_commit(self.last_status, plan["windows"])
        self.logger.info(
            "PATCH_P1",
            f"Committing {len(plan['windows'])} windows ({plan['changed_bytes']} changed bytes); keep power and USB steady",
        )
        try:
            commit_res = client.commit_p1_windows(
                plan["original_p1"],
                plan["candidate_p1"],
                plan["windows"],
                evidence_dir=self.session_dir,
                on_progress=lambda step, d, t: self._on_progress(d, max(1, t), f"p1 {step}"),
            )
        except CommitOutcomeUnknownError as err:
            self._set_outcome_unknown(
                {
                    "operation": "patch_p1",
                    "before_sha256": plan["before"]["p1_sha256"],
                    "expected_after_sha256": plan["after"]["p1_sha256"],
                    "p1_backup": str(backup_path),
                    "error": str(err),
                }
            )
            self.logger.error("PATCH_P1", str(err))
            self._close_active(stop_camera_service=False)
            raise

        self.logger.info("PATCH_P1", "Running independent full p1 readback verification")
        rb_raw, rb_receipt = client.read_partition_bytes(
            "cnflasha1",
            on_progress=lambda d, t, c: self._on_progress(d, max(1, t), "Readback verify p1"),
        )
        if rb_receipt["sha256"] != commit_res["after_sha256"]:
            raise RuntimeError(
                f"Independent readback SHA-256 ({rb_receipt['sha256']}) != target ({commit_res['after_sha256']})"
            )
        final = self._inspect_p1(rb_raw)
        if not final["bypass_ready"]:
            raise RuntimeError("Independent readback p1 did not pass bypass_ready verification")

        self.logger.info("PATCH_P1", f"Verified 4-site bypass: {final['trust_label']}")
        out = {
            "action": "patch_p1",
            "ok": True,
            "dry_run": False,
            "wrote_camera": True,
            "no_change": False,
            "p1": final,
            "commit": commit_res,
            "p1_backup": str(backup_path),
        }
        atomic_json(self.session_dir / "patch_p1.json", out)
        return out

    def restore_p1(self, backup_path: Path) -> dict:
        with self._rpc_lock:
            return self._restore_p1_locked(backup_path)

    def _restore_p1_locked(self, backup_path: Path) -> dict:
        self._check_outcome_latch()
        resolved_backup = Path(backup_path).expanduser().resolve(strict=True)
        b_size = resolved_backup.stat().st_size
        if b_size == 0 or b_size > 32 * 1024 * 1024:
            raise ValueError(
                f"Backup file size ({b_size:,} bytes) is outside valid p1/initrd bounds "
                "(expected 25,100,288 B p1.bin, 19,377,152 B FAT volume, or SquashFS initrd.img — not BODYDATA.DAT)."
            )
        backup_bytes = resolved_backup.read_bytes()
        require_free_disk_space(self._backups_dir(), 256 * 1024 * 1024, disk_usage_fn=self._disk_usage_fn)
        client = self._require_active()
        raw, receipt = client.read_partition_bytes(
            "cnflasha1",
            on_progress=lambda d, t, c: self._on_progress(d, max(1, t), "Backing up current p1"),
        )
        cur_backup = self._save_p1_bytes(raw, receipt["sha256"], "p1_before_restore")
        plan = self._plan_restore(raw, backup_bytes)

        if self.dry_run:
            summary = {
                "action": "restore_p1",
                "ok": True,
                "dry_run": True,
                "wrote_camera": False,
                "no_change": plan["no_change"],
                "source_desc": plan["source_desc"],
                "window_count": len(plan["windows"]),
                "changed_bytes": plan["changed_bytes"],
                "p1_backup": str(cur_backup),
            }
            atomic_json(self.session_dir / "restore_p1_dry_run.json", summary)
            return summary

        if self.read_only:
            raise ReadOnlyGuardError("Blocked restore_p1 because this session is in read-only mode.")

        if plan["no_change"]:
            out = {
                "action": "restore_p1",
                "ok": True,
                "dry_run": False,
                "wrote_camera": False,
                "no_change": True,
                "source_desc": plan["source_desc"],
                "p1": plan["after"],
                "p1_backup": str(cur_backup),
            }
            atomic_json(self.session_dir / "restore_p1.json", out)
            return out

        self._preflight_p1_commit(self.last_status, plan["windows"])
        try:
            commit_res = client.commit_p1_windows(
                plan["original_p1"],
                plan["candidate_p1"],
                plan["windows"],
                evidence_dir=self.session_dir,
                on_progress=lambda step, d, t: self._on_progress(d, max(1, t), f"restore p1 {step}"),
            )
        except CommitOutcomeUnknownError as err:
            self._set_outcome_unknown(
                {
                    "operation": "restore_p1",
                    "before_sha256": plan["before"]["p1_sha256"],
                    "expected_after_sha256": plan["after"]["p1_sha256"],
                    "p1_backup": str(cur_backup),
                    "error": str(err),
                }
            )
            self._close_active(stop_camera_service=False)
            raise

        rb_raw, rb_receipt = client.read_partition_bytes(
            "cnflasha1",
            on_progress=lambda d, t, c: self._on_progress(d, max(1, t), "Readback verify p1"),
        )
        if rb_receipt["sha256"] != commit_res["after_sha256"]:
            raise RuntimeError("Post-restore independent readback hash mismatch")
        final = self._inspect_p1(rb_raw)
        out = {
            "action": "restore_p1",
            "ok": True,
            "dry_run": False,
            "wrote_camera": True,
            "no_change": False,
            "source_desc": plan["source_desc"],
            "p1": final,
            "commit": commit_res,
            "p1_backup": str(cur_backup),
        }
        atomic_json(self.session_dir / "restore_p1.json", out)
        return out

    def recover_usb(self, *, release_fn=None, stop_lingering_fn=None) -> dict:
        """Exit Service Mode and hand the camera back to macOS (never triggers double osascript)."""
        with self._rpc_lock:
            return self._recover_usb_locked(release_fn=release_fn, stop_lingering_fn=stop_lingering_fn)

    def _recover_usb_locked(self, *, release_fn=None, stop_lingering_fn=None) -> dict:
        exited = False
        if self.active:
            self.logger.info("RESTORE", "Exiting camera worker and Service Mode (0336 -> 0DA5)")
            self._close_active(stop_camera_service=True)
            exited = True
        else:
            stopper = stop_lingering_fn or (lambda: stop_lingering_service(logger=self.logger))
            try:
                exited = bool(stopper())
            except Exception as err:
                self.logger.warn("RESTORE", f"Lingering service check note: {err}")

        # Poll IOKit briefly for 0DA5 to return (skip if using mock session without fetcher)
        reattached = False
        phase = "USB_RESTORE_COMPLETE"
        if self._session_factory is None or self._iokit_fetcher is not None:
            deadline = self._clock() + 8.0
            snap = probe_usb_registry(fetcher=self._iokit_fetcher)
            while self._clock() < deadline:
                if snap["normal_count"] == 1 and snap["service_count"] == 0:
                    break
                self._sleep(0.4)
                snap = probe_usb_registry(fetcher=self._iokit_fetcher)

            if snap["service_count"] > 0:
                phase = "USB_RESTORE_WAITING"
            elif snap["normal_count"] == 1:
                # Call release_interface_to_os() directly in-process — NEVER call osascript when already root!
                rel = release_fn or (lambda: release_interface_to_os(NORMAL_PID))
                try:
                    rel_res = rel()
                    reattached = bool(rel_res.get("reattached"))
                except Exception as err:
                    self.logger.warn("RESTORE", f"Direct kernel-driver reattach note: {err}")

        self.last_status = {}
        self.last_partitions = []
        result = {
            "action": "recover_usb",
            "ok": phase == "USB_RESTORE_COMPLETE",
            "active": False,
            "exited_service": exited,
            "reattached_kernel_driver": reattached,
            "phase": phase,
            "message": (
                "Normal USB mode restored (0DA5). macOS should remount the SD card shortly; replug if needed."
                if phase == "USB_RESTORE_COMPLETE"
                else "Camera still reports Service Mode (0336). Unplug and replug the USB cable."
            ),
        }
        atomic_json(self.session_dir / "recover_usb.json", result)
        return result

    def shutdown(self) -> None:
        self._stop_keepalive(join=True)
        with self._rpc_lock:
            if self.active:
                self._close_active(stop_camera_service=True, join_keepalive=False)
            else:
                self._sleep_guard.stop()
                self._instance_lock.release()
