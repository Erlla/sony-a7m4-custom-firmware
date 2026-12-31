"""Safe Unix domain socket IPC and macOS privilege elevation (`launchctl asuser`).

Replaces the third-party Mac port's blocking FIFO pair (`in.fifo` / `out.fifo`):
  * Parent binds a `0600` AF_UNIX socket and `accept()`s with a bounded timeout.
    If the root child crashes on startup, the parent fails immediately and surfaces
    the child's stderr log instead of hanging forever.
  * When the parent disconnects or exits, the root service host sees EOF on the
    socket and terminates cleanly on its own — no unprivileged `os.kill(root_pid)`
    `PermissionError` and no orphaned root daemon holding the USB interface.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import shlex
import shutil
import socket
import subprocess
import sys
import time


class AdminCancelledError(RuntimeError):
    """User clicked Cancel on the macOS administrator password dialog."""


class ServiceHostStartupError(RuntimeError):
    """Privileged service host failed to connect back within the startup timeout."""


def is_root() -> bool:
    return os.geteuid() == 0


def applescript_string(value: str) -> str:
    """Escape a UTF-8 string safely for AppleScript (never emits \\uXXXX)."""
    out: list[str] = []
    for ch in value:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


def console_uid(*, run_cmd=None) -> int | None:
    """Return UID of the logged-in macOS GUI console user."""
    runner = run_cmd or subprocess.run
    try:
        proc = runner(
            ["/usr/bin/stat", "-f", "%u", "/dev/console"],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        uid = int((proc.stdout or "").strip())
        return uid if uid > 0 else None
    except Exception:
        return None


def wrap_user_session(command: str, *, uid: int | None = None) -> str:
    """Wrap a privileged shell command with ``launchctl asuser <uid>`` for macOS 15.3+ TCC."""
    target_uid = uid if uid is not None else console_uid()
    if target_uid is None:
        return command
    return f"launchctl asuser {target_uid} /bin/sh -c {shlex.quote(command)}"


def run_osascript_admin(command: str, *, timeout: int = 180, run_cmd=None) -> subprocess.CompletedProcess:
    """Execute a command under macOS Authorization Services in the console user's GUI session."""
    if not shutil.which("osascript") and run_cmd is None:
        raise RuntimeError("osascript is unavailable; cannot request macOS administrator privileges")
    runner = run_cmd or subprocess.run
    wrapped = wrap_user_session(command)
    script = f"do shell script {applescript_string(wrapped)} with administrator privileges"
    proc = runner(
        ["osascript", "-e", script],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
        check=False,
    )
    if proc.returncode != 0:
        msg = (proc.stderr or proc.stdout or "").strip()
        if "canceled" in msg.lower() or "cancelled" in msg.lower() or proc.returncode == 128:
            raise AdminCancelledError("Administrator authorization was cancelled. No camera changes were made.")
        raise RuntimeError(f"macOS administrator authorization failed: {msg}")
    return proc


def _narrow_env(extra: dict[str, str] | None = None) -> str:
    keys = (
        "PATH",
        "HOME",
        "USER",
        "LOGNAME",
        "TMPDIR",
        "LANG",
        "LC_ALL",
        "PYTHONUTF8",
        "PYTHONUNBUFFERED",
        "PYTHONPATH",
        "A7M4_MAC_DATA_ROOT",
        "A7M4_MAC_ASSETS_DIR",
        "A7M4_MAC_OWNER_UID",
        "A7M4_MAC_OWNER_GID",
    )
    env = {k: os.environ[k] for k in keys if k in os.environ}
    if not is_root():
        env.setdefault("A7M4_MAC_OWNER_UID", str(os.getuid()))
        env.setdefault("A7M4_MAC_OWNER_GID", str(os.getgid()))
    if extra:
        env.update(extra)
    return " ".join(f"{k}={shlex.quote(str(v))}" for k, v in env.items())


class UnixSocketClient:
    """Parent-side client connected to a service host over an AF_UNIX socket."""

    def __init__(
        self,
        conn: socket.socket,
        sock_path: Path,
        err_log: Path | None = None,
        *,
        cleanup_dir: Path | None = None,
    ):
        self.conn = conn
        self.sock_path = Path(sock_path)
        self.err_log = err_log
        self._cleanup_dir = cleanup_dir
        self._rfile = conn.makefile("r", encoding="utf-8", errors="replace", newline="\n")
        self._wfile = conn.makefile("w", encoding="utf-8", errors="replace", newline="\n")
        self._closed = False

    def send_request(self, req_id: int | str, cmd: str, args: dict | None = None) -> None:
        if self._closed:
            raise RuntimeError("Service host connection is closed")
        payload = json.dumps({"id": req_id, "cmd": cmd, "args": dict(args or {})}, ensure_ascii=False)
        self._wfile.write(payload + "\n")
        self._wfile.flush()

    def iter_events(self):
        """Yield parsed JSON event dicts until EOF."""
        for raw in self._rfile:
            line = raw.strip()
            if not line:
                continue
            try:
                yield json.loads(line)
            except json.JSONDecodeError:
                yield {"event": "line", "text": line}

    def request_and_collect(self, req_id: int | str, cmd: str, args: dict | None = None, *, on_event=None) -> dict:
        """Send one command and read events until the matching 'done' frame arrives."""
        self.send_request(req_id, cmd, args)
        for ev in self.iter_events():
            if on_event is not None:
                on_event(ev)
            if ev.get("event") == "done" and ev.get("id") == req_id:
                return ev
        raise RuntimeError(
            "Service host closed the connection unexpectedly"
            + _tail_log_suffix(self.err_log)
        )

    def shutdown(self, *, timeout: float = 5.0) -> None:
        if self._closed:
            return
        try:
            self.conn.settimeout(timeout)
            self.send_request(0, "shutdown", {})
            for ev in self.iter_events():
                if ev.get("event") == "done" and ev.get("cmd") == "shutdown":
                    break
        except Exception:
            pass
        finally:
            self.close()

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        for handle in (self._wfile, self._rfile, self.conn):
            try:
                handle.close()
            except OSError:
                pass
        try:
            if self.sock_path.exists():
                self.sock_path.unlink()
        except OSError:
            pass
        if self._cleanup_dir is not None:
            try:
                self._cleanup_dir.rmdir()
            except OSError:
                pass


def _tail_log_suffix(err_log: Path | None, max_chars: int = 400) -> str:
    if err_log is None or not err_log.is_file():
        return ""
    try:
        tail = err_log.read_text(encoding="utf-8", errors="replace").strip()[-max_chars:]
        return f" (log tail: {tail})" if tail else ""
    except OSError:
        return ""


def launch_service_host_over_socket(
    run_dir: Path,
    *,
    spawn_fn=None,
    elevate: bool = True,
    connect_timeout: float = 15.0,
    extra_args: list[str] | None = None,
    extra_env: dict[str, str] | None = None,
) -> tuple[UnixSocketClient, dict]:
    """Bind an AF_UNIX listener, launch the service host, and wait for its 'ready' frame.

    ``spawn_fn(sock_path, err_log)`` can be injected by tests to run an unprivileged
    local subprocess or thread instead of invoking ``osascript``.
    """
    run_dir = Path(run_dir).resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    # Keep Unix socket path short (macOS sun_path limit is 104 bytes)
    cleanup_dir: Path | None = None
    sock_path = run_dir / "host.sock"
    if len(str(sock_path).encode("utf-8")) >= 98:
        import tempfile
        cleanup_dir = Path(tempfile.mkdtemp(prefix="a7m4-"))
        sock_path = cleanup_dir / "h.sock"
    if sock_path.exists():
        sock_path.unlink()
    err_log = run_dir / "host_stderr.log"
    # Pre-create err_log owned by the non-root parent so we can always read root child crash logs.
    if not err_log.exists():
        err_log.touch(mode=0o600)

    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    handed_off = False
    try:
        old_umask = os.umask(0o177)
        try:
            server.bind(str(sock_path))
        finally:
            os.umask(old_umask)
        # Allow root child (and current user) to connect; directory/socket stays private.
        os.chmod(sock_path, 0o600)
        server.listen(1)
        server.settimeout(connect_timeout)

        if spawn_fn is not None:
            spawn_fn(sock_path, err_log)
        else:
            py = shlex.quote(sys.executable)
            args = ["service-host", "--socket", str(sock_path), *(extra_args or ())]
            quoted_args = " ".join(shlex.quote(a) for a in args)
            if elevate and not is_root():
                env_str = _narrow_env(extra_env)
                cmd = (
                    f"env {env_str} {py} -B -u -m a7m4_mac.cli {quoted_args} "
                    f">> {shlex.quote(str(err_log))} 2>&1 < /dev/null &"
                )
                run_osascript_admin(cmd)
            else:
                env = dict(os.environ, **(extra_env or {}))
                with err_log.open("ab") as lf:
                    subprocess.Popen(
                        [sys.executable, "-B", "-u", "-m", "a7m4_mac.cli", *args],
                        stdin=subprocess.DEVNULL,
                        stdout=lf,
                        stderr=lf,
                        env=env,
                        start_new_session=True,
                    )

        try:
            conn, _ = server.accept()
        except socket.timeout as exc:
            raise ServiceHostStartupError(
                f"Service host did not connect within {connect_timeout:.0f}s"
                + _tail_log_suffix(err_log)
            ) from exc
    finally:
        server.close()
        if not handed_off and "conn" not in locals():
            try:
                sock_path.unlink(missing_ok=True)
            except OSError:
                pass
            if cleanup_dir is not None:
                try:
                    cleanup_dir.rmdir()
                except OSError:
                    pass

    conn.settimeout(connect_timeout)
    client = UnixSocketClient(conn, sock_path, err_log, cleanup_dir=cleanup_dir)
    handed_off = True
    try:
        first_line = client._rfile.readline().strip()
        if not first_line:
            raise ServiceHostStartupError(
                "Service host closed socket before sending 'ready'" + _tail_log_suffix(err_log)
            )
        ready = json.loads(first_line)
        if ready.get("event") != "ready":
            raise ServiceHostStartupError(f"Unexpected service host handshake: {ready!r}")
        conn.settimeout(None)
        return client, ready
    except BaseException:
        client.close()
        raise


def connect_service_host_socket(sock_path: Path):
    """Child-side helper: connect to the parent's AF_UNIX socket and return (sock, rfile, wfile)."""
    conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    conn.connect(str(sock_path))
    rfile = conn.makefile("r", encoding="utf-8", errors="replace", newline="\n")
    wfile = conn.makefile("w", encoding="utf-8", errors="replace", newline="\n")
    return conn, rfile, wfile
