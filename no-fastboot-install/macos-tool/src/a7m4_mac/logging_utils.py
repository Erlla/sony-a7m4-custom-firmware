"""Unified, sanitized structured logging and diagnostic bundle export.

Every session writes two synchronized files inside one session directory:
  * ``events.jsonl`` — machine-readable UTC + monotonic timeline with stage, level,
    request ID, and structured fields (raw USB serials are never persisted).
  * ``session.log``  — plain-English human-readable timeline mirrored to console/UI.
"""
from __future__ import annotations

from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import threading
import time
import uuid
import zipfile

SENSITIVE_KEYS = frozenset({"serial", "usb_serial", "raw_serial", "password", "token"})


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def file_stamp() -> str:
    return datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")


def restore_owner_permissions(path: Path) -> None:
    """When running elevated as root, return newly created files/dirs to the desktop user.

    Prevents root-owned lock files (`tool.lock`), backups, and logs from blocking later
    unprivileged GUI/CLI runs or asking for a Mac password in Finder.
    """
    if os.geteuid() != 0:
        return
    uid_raw = os.environ.get("A7M4_MAC_OWNER_UID")
    gid_raw = os.environ.get("A7M4_MAC_OWNER_GID")
    if not uid_raw or not gid_raw:
        return
    try:
        uid = int(uid_raw)
        gid = int(gid_raw)
    except ValueError:
        return
    if uid <= 0:
        return
    try:
        os.chown(path, uid, gid)
    except OSError:
        pass


def atomic_json(path: Path, payload: object) -> None:
    """Write JSON atomically via temp file + fsync + os.replace."""
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    restore_owner_permissions(target.parent)
    tmp = target.parent / f".{target.name}.{uuid.uuid4().hex[:8]}.tmp"
    try:
        with tmp.open("x", encoding="utf-8", newline="\n") as handle:
            json.dump(payload, handle, ensure_ascii=False, indent=2)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp, target)
        restore_owner_permissions(target)
    finally:
        if tmp.exists():
            try:
                tmp.unlink()
            except OSError:
                pass


def hash_serial(serial: str) -> str:
    """One-way SHA-256 hash of a camera USB serial for safe logging."""
    return hashlib.sha256(serial.strip().upper().encode("utf-8")).hexdigest()


def sanitize_value(value: object, *, key_name: str = "") -> object:
    """Recursively strip or hash raw serials and credentials from structured logs."""
    if key_name.lower() in SENSITIVE_KEYS and isinstance(value, str) and value:
        return f"sha256:{hash_serial(value)[:16]}"
    if isinstance(value, dict):
        return {str(k): sanitize_value(v, key_name=str(k)) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [sanitize_value(v) for v in value]
    if isinstance(value, Path):
        return str(value)
    if isinstance(value, (bytes, bytearray)):
        return f"<bytes len={len(value)} sha256={hashlib.sha256(value).hexdigest()[:12]}>"
    return value


class SessionLogger:
    """Thread-safe dual-sink (JSONL + plain text) logger for one session."""

    def __init__(self, session_dir: Path, *, sink=None, req_id: str | None = None):
        self.session_dir = Path(session_dir)
        self.session_dir.mkdir(parents=True, exist_ok=True)
        restore_owner_permissions(self.session_dir)
        self.jsonl_path = self.session_dir / "events.jsonl"
        self.text_path = self.session_dir / "session.log"
        self._sink = sink
        self._req_id = req_id
        self._started = time.monotonic()
        self._lock = threading.Lock()

    def set_request_id(self, req_id: str | None) -> None:
        with self._lock:
            self._req_id = req_id

    def log(
        self,
        stage: str,
        message: str,
        *,
        level: str = "INFO",
        data: dict | None = None,
        req_id: str | None = None,
    ) -> dict:
        elapsed_ms = int((time.monotonic() - self._started) * 1000)
        ts = utc_now()
        stage_u = stage.upper()
        level_u = level.upper()
        with self._lock:
            eff_req = req_id if req_id is not None else self._req_id
            record: dict[str, object] = {
                "utc": ts,
                "elapsed_ms": elapsed_ms,
                "level": level_u,
                "stage": stage_u,
                "message": str(message),
            }
            if eff_req is not None:
                record["req_id"] = eff_req
            if data is not None:
                record["data"] = sanitize_value(data)

            with self.jsonl_path.open("a", encoding="utf-8", newline="\n") as jf:
                jf.write(json.dumps(record, ensure_ascii=False) + "\n")
                jf.flush()
            restore_owner_permissions(self.jsonl_path)

            line = f"{ts[11:19]} [{level_u}] [{stage_u}] {message}"
            with self.text_path.open("a", encoding="utf-8", newline="\n") as tf:
                tf.write(line + "\n")
                tf.flush()
            restore_owner_permissions(self.text_path)

        if self._sink is not None:
            try:
                self._sink(line)
            except Exception:
                pass
        return record

    def info(self, stage: str, message: str, **data) -> dict:
        return self.log(stage, message, level="INFO", data=data or None)

    def warn(self, stage: str, message: str, **data) -> dict:
        return self.log(stage, message, level="WARN", data=data or None)

    def error(self, stage: str, message: str, **data) -> dict:
        return self.log(stage, message, level="ERROR", data=data or None)


def export_diagnostic_bundle(session_dir: Path, output_zip: Path) -> Path:
    """Package sanitized session logs and JSON receipts into a shareable ZIP.

    Excludes raw binary backups (*.bin, *.orig, *.img, *.partial) and private
    raw-transfer dumps (*.private.json*) so users can share diagnostics safely.
    """
    session_dir = Path(session_dir).resolve()
    output_zip = Path(output_zip).resolve()
    output_zip.parent.mkdir(parents=True, exist_ok=True)
    excluded_suffixes = {".bin", ".orig", ".img", ".partial", ".dat"}

    with zipfile.ZipFile(output_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path in sorted(session_dir.rglob("*")):
            if not path.is_file():
                continue
            if path.suffix.lower() in excluded_suffixes:
                continue
            if ".private." in path.name:
                continue
            rel = path.relative_to(session_dir).as_posix()
            if path.suffix.lower() == ".json":
                try:
                    parsed = json.loads(path.read_text(encoding="utf-8"))
                    cleaned = json.dumps(sanitize_value(parsed), ensure_ascii=False, indent=2) + "\n"
                    zf.writestr(rel, cleaned.encode("utf-8"))
                    continue
                except Exception:
                    pass
            zf.write(path, arcname=rel)
    return output_zip


def default_data_root() -> Path:
    override = os.environ.get("A7M4_MAC_DATA_ROOT")
    if override:
        root = Path(override).expanduser().resolve()
    else:
        root = Path.home() / "Library/Application Support/A7M4MacTool"
    root.mkdir(parents=True, exist_ok=True)
    return root
