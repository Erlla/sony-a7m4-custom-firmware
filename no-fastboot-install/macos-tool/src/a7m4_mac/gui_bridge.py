"""Background thread bridge connecting the desktop GUI to our Unix-socket service host.

Keeps Tkinter 100% responsive and testable without opening a GUI window:
  * Runs read-only local checks (BODYDATA.DAT verification, doctor, diagnostic export)
    without asking for administrator privileges.
  * Launches the elevated Unix-socket service host on demand only when the user clicks
    Enter Service Mode (or Restore USB while a camera is in Service Mode).
  * Automatically shuts down and restarts the service host if the user switches safety
    modes (Read-Only / Dry-Run / Live Write).
"""
from __future__ import annotations

from datetime import datetime
import json
from pathlib import Path
import queue
import re
import threading
import uuid

from .admin_ipc import UnixSocketClient, launch_service_host_over_socket
from .bodydata_verify import find_mounted_camera_sd_cards, verify_bodydata
from .iokit import describe_environment, probe_usb_registry
from .logging_utils import SessionLogger, default_data_root, export_diagnostic_bundle, file_stamp
from .version_bcd import decode_bcd

SAFETY_MODES = ("read_only", "dry_run", "live")


def list_local_backups(data_root: Path | None = None, body_tag: str | None = None) -> dict:
    """Scan local backups grouped by body_<8hex>, matching Windows 1.04 toolbox_engine.list_local_backups."""
    root = (Path(data_root) if data_root is not None else default_data_root()) / "backups"
    root.mkdir(parents=True, exist_ok=True)
    p1_files: list[dict] = []
    dat4_files: list[dict] = []
    other_files: list[dict] = []
    candidates: list[tuple[str, Path]] = []
    for p in root.iterdir():
        if p.is_file():
            candidates.append(("default", p))
        elif p.is_dir() and re.fullmatch(r"(body|port)_[0-9a-f]{8}", p.name):
            for child in p.iterdir():
                if child.is_file():
                    candidates.append((p.name, child))

    for body_label, p in sorted(candidates, key=lambda pair: pair[1].stat().st_mtime, reverse=True):
        if p.suffix.lower() in (".sha256", ".partial"):
            continue
        st = p.stat()
        item: dict = {
            "name": p.name,
            "body": body_label,
            "path": str(p),
            "bytes": st.st_size,
            "mtime": datetime.fromtimestamp(st.st_mtime).strftime("%Y-%m-%d %H:%M:%S"),
        }
        if p.name.startswith("dat4_") and p.name.endswith(".orig"):
            try:
                raw = p.read_bytes()
                if len(raw) == 2:
                    item["version"] = decode_bcd(raw)
            except Exception:
                pass
            dat4_files.append(item)
        elif p.suffix.lower() in (".bin", ".img") and (
            "p1" in p.name.lower() or "cnflasha1" in p.name.lower() or "initrd" in p.name.lower()
        ):
            p1_files.append(item)
        else:
            other_files.append(item)

    default_idx = next(
        (i for i, item in enumerate(p1_files) if item["name"].startswith("p1_orig_") and item["body"] == body_tag),
        None,
    )
    if default_idx is None and body_tag:
        default_idx = next(
            (i for i, item in enumerate(p1_files) if item["body"] == body_tag),
            None,
        )
    return {
        "root": str(root),
        "p1": p1_files,
        "p1_default": default_idx,
        "dat4": dat4_files,
        "other": other_files,
    }


class GuiBridge:
    """Thread-safe controller bridging UI actions to local helpers and the socket service host."""

    def __init__(
        self,
        *,
        data_root: Path | None = None,
        safety_mode: str = "read_only",
        elevate: bool = True,
        spawn_fn=None,
        connect_timeout: float = 20.0,
        events: queue.Queue | None = None,
    ):
        if safety_mode not in SAFETY_MODES:
            raise ValueError(f"Unsupported safety mode: {safety_mode!r}")
        self.data_root = Path(data_root) if data_root is not None else default_data_root()
        self.data_root.mkdir(parents=True, exist_ok=True)
        self.safety_mode = safety_mode
        self.elevate = bool(elevate)
        self._spawn_fn = spawn_fn
        self._connect_timeout = float(connect_timeout)
        self.events: queue.Queue = events if events is not None else queue.Queue()

        self._lock = threading.Lock()
        self._busy = False
        self._client: UnixSocketClient | None = None
        self._host_mode: str | None = None
        self._req_counter = 0
        self.service_active = False
        self.last_session_dir: str = ""
        self.outcome_unknown: dict | None = self._load_persisted_latch()
        self.gui_log_dir = self.data_root / "gui_sessions" / f"{file_stamp()}_{uuid.uuid4().hex[:6]}"
        self.logger = SessionLogger(self.gui_log_dir)
        self.latest_log_path = self.data_root / "gui_latest.log"
        self.log_event(
            "GUI",
            f"GuiBridge initialized (safety_mode={self.safety_mode}, elevate={self.elevate}, "
            f"outcome_unknown={self.outcome_unknown is not None})",
        )

    def _load_persisted_latch(self) -> dict | None:
        latch = self.data_root / "outcome_unknown.lock.json"
        if not latch.is_file():
            return None
        try:
            data = json.loads(latch.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                return data
        except Exception as err:
            return {"operation": "unknown", "error": f"Unreadable outcome_unknown latch file: {err}"}
        return None

    def log_event(self, stage: str, message: str, *, level: str = "INFO", **data) -> None:
        rec = self.logger.log(stage, message, level=level, data=data or None)
        line = f"{rec['utc']} [{rec['level']}] [{rec['stage']}] {rec['message']}"
        try:
            with self.latest_log_path.open("a", encoding="utf-8", newline="\n") as fh:
                fh.write(line + "\n")
                fh.flush()
        except OSError:
            pass

    @property
    def busy(self) -> bool:
        with self._lock:
            return self._busy

    def set_safety_mode(self, mode: str) -> None:
        if mode not in SAFETY_MODES:
            raise ValueError(f"Unsupported safety mode: {mode!r}")
        if self.busy:
            raise RuntimeError("Wait for the current task to finish before changing safety mode.")
        if mode != self.safety_mode:
            # Close existing service host so the new safety flags take effect cleanly.
            self.shutdown()
            self.safety_mode = mode
            self.events.put(("mode_changed", mode))

    def _mode_flags(self) -> list[str]:
        if self.safety_mode == "read_only":
            return ["--read-only"]
        if self.safety_mode == "dry_run":
            return ["--dry-run"]
        return []

    def _ensure_client(self) -> UnixSocketClient:
        if self._client is not None and not self._client._closed and self._host_mode == self.safety_mode:
            return self._client
        if self._client is not None:
            self._client.shutdown()
            self._client = None
        run_dir = self.data_root / "ipc" / f"{file_stamp()}_{uuid.uuid4().hex[:6]}"
        self._run_in_bg_emit_line(f"Starting camera service helper (mode={self.safety_mode})…")
        client, ready = launch_service_host_over_socket(
            run_dir,
            spawn_fn=self._spawn_fn,
            elevate=self.elevate,
            connect_timeout=self._connect_timeout,
            extra_args=self._mode_flags(),
            extra_env={"A7M4_MAC_DATA_ROOT": str(self.data_root)},
        )
        self._client = client
        self._host_mode = self.safety_mode
        self._run_in_bg_emit_line(
            f"Service helper ready (version={ready.get('version')}, "
            f"read_only={ready.get('read_only')}, dry_run={ready.get('dry_run')})."
        )
        return client

    def _run_in_bg_emit_line(self, text: str) -> None:
        self.log_event("BRIDGE", text)
        self.events.put(("line", text))

    def _run_in_bg(self, action: str, worker_fn) -> None:
        with self._lock:
            if self._busy:
                self.log_event("BRIDGE", f"Rejected '{action}' because another task is already running", level="WARN")
                raise RuntimeError("Another task is already running. Please wait for it to finish.")
            self._busy = True
        self.log_event("BRIDGE", f"Starting action '{action}' (mode={self.safety_mode})")
        self.events.put(("started", {"action": action}))

        def runner():
            try:
                result = worker_fn()
                self.log_event("BRIDGE", f"Action '{action}' finished OK")
                self.events.put(("finished", {"action": action, "ok": True, "result": result}))
            except Exception as err:
                self.log_event("BRIDGE", f"Action '{action}' FAILED ({type(err).__name__}): {err}", level="ERROR")
                self.events.put(
                    (
                        "finished",
                        {
                            "action": action,
                            "ok": False,
                            "error": str(err),
                            "error_type": type(err).__name__,
                            "outcome_unknown": self.outcome_unknown,
                        },
                    )
                )
            finally:
                with self._lock:
                    self._busy = False
                self.events.put(("idle", None))

        threading.Thread(target=runner, daemon=True).start()

    # ---- Local unprivileged actions (no admin password needed) ----
    def run_doctor(self, *, fetcher=None) -> None:
        def work():
            env = describe_environment(fetcher=fetcher)
            self._run_in_bg_emit_line(f"Host check: {env['capability']['message']}")
            cam = env["camera"]
            self._run_in_bg_emit_line(
                f"USB camera status: normal={cam['normal_count']}, service={cam['service_count']} "
                f"(body={cam['body_tag']})"
            )
            # If the camera dropped out of Service Mode externally, clear stale UI badge immediately.
            if self.service_active and int(cam.get("service_count", 0)) == 0:
                self.service_active = False
                self._run_in_bg_emit_line("Camera is no longer in Service Mode; click 'Enter Service Mode' to reconnect.")
            return env

        self._run_in_bg("doctor", work)

    def run_verify_bodydata(
        self,
        target: Path | None,
        *,
        auto_sd: bool = False,
        expected_sha256: str | None = None,
        allow_small_fixture: bool = False,
    ) -> None:
        def work():
            path = target
            if auto_sd or path is None:
                cards = find_mounted_camera_sd_cards()
                if len(cards) != 1:
                    raise RuntimeError(
                        f"Could not uniquely detect a mounted A7 IV SD card (found {len(cards)}: {[str(c) for c in cards]}). "
                        "Make sure the camera is in Mass Storage mode, or browse for the file manually."
                    )
                path = cards[0]
                self._run_in_bg_emit_line(f"Found mounted camera SD card at {path}")

            self._run_in_bg_emit_line(f"Hashing and checking {path} (read-only)…")
            report = verify_bodydata(
                path,
                expected_sha256=expected_sha256 or None,
                allow_small_fixture=allow_small_fixture,
                on_progress=lambda d, t: self.events.put(
                    ("progress", (min(1.0, d / max(1, t)), f"Hashing ({d / 1048576:.0f}/{t / 1048576:.0f} MiB)"))
                ),
            )
            self._run_in_bg_emit_line(
                f"BODYDATA.DAT status: {report['status']} (sha256={report.get('sha256', '')[:16]}…)"
            )
            return report

        self._run_in_bg("verify_dat", work)

    def run_export_diagnostics(self, output_zip: Path) -> None:
        def work():
            src = Path(self.last_session_dir) if self.last_session_dir and Path(self.last_session_dir).is_dir() else self.data_root / "sessions"
            if not src.exists():
                raise RuntimeError("No session logs exist yet to export.")
            bundle = export_diagnostic_bundle(src, output_zip)
            self.events.put(("line", f"Exported sanitized diagnostic ZIP to {bundle}"))
            return {"bundle": str(bundle)}

        self._run_in_bg("export_diagnostics", work)

    # ---- Camera service-host RPC actions ----
    def run_service_command(self, cmd: str, args: dict | None = None, *, fetcher=None) -> None:
        def work():
            # Avoid asking for a Mac admin password on Restore USB when no Service Mode camera is active.
            if cmd == "recover_usb" and not self.service_active and self._client is None and self._spawn_fn is None:
                snap = probe_usb_registry(fetcher=fetcher)
                if snap["service_count"] == 0 and snap["normal_count"] == 0:
                    msg = "No Sony A7 IV is connected right now — nothing to restore."
                    self._run_in_bg_emit_line(msg)
                    return {"action": "recover_usb", "ok": True, "active": False, "exited_service": False, "message": msg}

            client = self._ensure_client()
            with self._lock:
                self._req_counter += 1
                req_id = self._req_counter

            def on_ev(ev: dict):
                kind = ev.get("event")
                if kind == "line":
                    self._run_in_bg_emit_line(str(ev.get("text") or ""))
                elif kind == "progress":
                    done = int(ev.get("done", 0))
                    total = max(1, int(ev.get("total", 1)))
                    self.events.put(("progress", (min(1.0, max(0.0, done / total)), str(ev.get("label") or ""))))

            try:
                resp = client.request_and_collect(req_id, cmd, args or {}, on_event=on_ev)
            except Exception:
                # Discard dead/broken helper socket so the next click spawns a clean helper.
                if self._client is client:
                    self._client = None
                    self._host_mode = None
                self.service_active = False
                client.close()
                raise

            if resp.get("ok"):
                res = resp.get("result") or {}
                if "active" in res:
                    self.service_active = bool(res["active"])
                if res.get("session_dir"):
                    self.last_session_dir = str(res["session_dir"])
                if cmd == "inspect" and res.get("ok"):
                    self.outcome_unknown = None
                return res

            self.service_active = bool(resp.get("active", False))
            if resp.get("outcome_unknown") is not None:
                self.outcome_unknown = resp["outcome_unknown"]
            raise RuntimeError(str(resp.get("error") or f"Command '{cmd}' failed"))

        self._run_in_bg(cmd, work)

    def shutdown(self) -> None:
        client = self._client
        self._client = None
        self._host_mode = None
        self.service_active = False
        if client is not None:
            client.shutdown()
