"""Prevent macOS idle/system sleep while a camera USB session is active."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys


class SleepGuard:
    """Context manager wrapping macOS ``caffeinate -i -m -w <pid>``.

    ``-i`` prevents idle system sleep, ``-m`` prevents disk idle sleep, and
    ``-w <pid>`` guarantees macOS automatically drops the assertion if this
    process ever crashes unexpectedly.
    """

    def __init__(self, *, enabled: bool = True, caffeinate_bin: str | None = None):
        self.enabled = bool(enabled)
        self._bin = caffeinate_bin
        self._proc: subprocess.Popen | None = None

    @property
    def active(self) -> bool:
        return self._proc is not None and self._proc.poll() is None

    def start(self) -> bool:
        if not self.enabled or self.active:
            return self.active
        binary = self._bin if self._bin is not None else (
            shutil.which("caffeinate") if sys.platform == "darwin" else None
        )
        if not binary:
            return False
        try:
            self._proc = subprocess.Popen(
                [binary, "-i", "-m", "-w", str(os.getpid())],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            return True
        except OSError:
            self._proc = None
            return False

    def stop(self) -> None:
        proc = self._proc
        self._proc = None
        if proc is None:
            return
        try:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=2)
        except OSError:
            pass

    def __enter__(self) -> "SleepGuard":
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> bool:
        self.stop()
        return False
