"""Structured macOS IOKit USB enumeration via ``ioreg -a`` plist parsing.

Fixes two fragile behaviors in the third-party Mac port:
  1. Uses ``ioreg -a -r -c IOUSBHostDevice -l`` + ``plistlib`` instead of
     brittle text regex splitting.
  2. Derives ``body_tag`` primarily from the camera's normalized USB serial
     (falling back to ``location_id`` only if serial is missing), so the same
     camera keeps one backup folder across different USB-C ports and across
     normal (0DA5) vs. service (0336) product-name changes.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import os
from pathlib import Path
import platform
import plistlib
import shutil
import subprocess
import sys

from .constants import ALLOWED_PIDS, NORMAL_PID, SERVICE_PID, SONY_VID


@dataclass(frozen=True)
class CameraUsbDevice:
    vid: int
    pid: int
    product: str = ""
    serial: str = ""
    location_id: str = ""
    bsd_disks: tuple[str, ...] = field(default_factory=tuple)

    @property
    def is_normal(self) -> bool:
        return self.pid == NORMAL_PID

    @property
    def is_service(self) -> bool:
        return self.pid == SERVICE_PID

    @property
    def serial_sha256(self) -> str:
        if not self.serial:
            return ""
        return hashlib.sha256(self.serial.strip().upper().encode("utf-8")).hexdigest()

    @property
    def body_tag(self) -> str:
        """Stable per-camera backup folder tag independent of USB port or PID."""
        if self.serial.strip():
            digest = self.serial_sha256
            return f"body_{digest[:8]}"
        if self.location_id:
            digest = hashlib.sha256(self.location_id.upper().encode("utf-8")).hexdigest()
            return f"port_{digest[:8]}"
        return "default"

    def to_public_dict(self) -> dict:
        """Sanitized dictionary suitable for logs/JSON (never includes raw serial)."""
        return {
            "vid": f"0x{self.vid:04x}",
            "pid": f"0x{self.pid:04x}",
            "mode": "service" if self.is_service else "normal",
            "product": self.product,
            "serial_sha256": self.serial_sha256,
            "body_tag": self.body_tag,
            "location_id": self.location_id,
            "bsd_disks": list(self.bsd_disks),
        }


def capability(system: str | None = None, machine: str | None = None) -> dict:
    """Strictly gate support to Apple Silicon macOS (Darwin / arm64)."""
    sys_name = system or platform.system()
    arch = machine or platform.machine()
    supported = sys_name == "Darwin" and arch.lower() == "arm64"
    if supported:
        msg = "macOS Apple Silicon (arm64)"
        code = "SUPPORTED"
    elif sys_name == "Darwin":
        msg = f"Unsupported macOS architecture ({arch}); this tool targets Apple Silicon (arm64) only."
        code = "UNSUPPORTED_ARCHITECTURE"
    else:
        msg = f"Unsupported OS ({sys_name}/{arch}); this tool targets macOS Apple Silicon (arm64)."
        code = "PLATFORM_NOT_SUPPORTED"
    return {
        "system": sys_name,
        "architecture": arch,
        "supported": supported,
        "code": code,
        "message": msg,
    }


def _iter_ioreg_nodes(node):
    if isinstance(node, dict):
        yield node
        for child in node.get("IORegistryEntryChildren") or ():
            yield from _iter_ioreg_nodes(child)
    elif isinstance(node, list):
        for item in node:
            yield from _iter_ioreg_nodes(item)


def parse_ioreg_plist(raw_plist: bytes) -> list[CameraUsbDevice]:
    """Parse ``ioreg -a -r -c IOUSBHostDevice -l`` XML plist output."""
    if not raw_plist or not raw_plist.strip():
        return []
    parsed = plistlib.loads(raw_plist)
    tops = [parsed] if isinstance(parsed, dict) else list(parsed)

    found: list[CameraUsbDevice] = []
    seen: set[tuple[str, int, int]] = set()
    for top in tops:
        for node in _iter_ioreg_nodes(top):
            if node.get("IOObjectClass") not in ("IOUSBHostDevice", "AppleUSBHostDevice"):
                continue
            vid = node.get("idVendor")
            pid = node.get("idProduct")
            if not isinstance(vid, int) or not isinstance(pid, int):
                continue
            if vid != SONY_VID or pid not in ALLOWED_PIDS:
                continue

            loc_raw = node.get("locationID")
            location_id = f"0x{loc_raw:08X}" if isinstance(loc_raw, int) else str(loc_raw or "")
            key = (location_id, vid, pid)
            if key in seen:
                continue
            seen.add(key)

            disks: list[str] = []
            for sub in _iter_ioreg_nodes(node):
                if sub.get("IOObjectClass") == "IOMedia" and sub.get("Whole"):
                    bsd = sub.get("BSD Name")
                    if bsd and str(bsd) not in disks:
                        disks.append(str(bsd))

            product = str(node.get("USB Product Name") or node.get("kUSBProductString") or "").strip()
            serial = str(node.get("USB Serial Number") or node.get("kUSBSerialNumberString") or "").strip()
            found.append(
                CameraUsbDevice(
                    vid=vid,
                    pid=pid,
                    product=product,
                    serial=serial,
                    location_id=location_id,
                    bsd_disks=tuple(disks),
                )
            )
    return found


def fetch_ioreg_plist(timeout: float = 20.0) -> bytes:
    """Read passive IOKit USB tree without opening any USB handle or claiming interfaces."""
    if sys.platform != "darwin":
        return b""
    ioreg = shutil.which("ioreg") or "/usr/sbin/ioreg"
    proc = subprocess.run(
        [ioreg, "-a", "-r", "-c", "IOUSBHostDevice", "-l"],
        capture_output=True,
        timeout=timeout,
        check=False,
    )
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"ioreg USB enumeration failed (rc={proc.returncode}): {err}")
    return proc.stdout


def enumerate_sony_cameras(*, fetcher=None) -> list[CameraUsbDevice]:
    """Return all currently attached Sony ILCE-7M4 normal/service USB devices."""
    raw = (fetcher or fetch_ioreg_plist)()
    return parse_ioreg_plist(raw)


def probe_usb_registry(*, fetcher=None) -> dict:
    """Passive, zero-write camera enumeration snapshot."""
    devices = enumerate_sony_cameras(fetcher=fetcher)
    normal = [d for d in devices if d.is_normal]
    service = [d for d in devices if d.is_service]
    active = service[0] if len(service) == 1 and not normal else (normal[0] if len(normal) == 1 and not service else None)
    return {
        "normal_count": len(normal),
        "service_count": len(service),
        "normal": [d.to_public_dict() for d in normal],
        "service": [d.to_public_dict() for d in service],
        "devices": devices,
        "body_tag": active.body_tag if active else "default",
        "scope": "passive_macos_iokit_plist_only",
        "device_operations": 0,
    }


def require_single_camera(probe: dict | None = None, *, fetcher=None) -> CameraUsbDevice:
    """Enforce that exactly one A7 IV is connected (never two bodies or conflicting PIDs)."""
    snap = probe if probe is not None else probe_usb_registry(fetcher=fetcher)
    total = snap["normal_count"] + snap["service_count"]
    if total == 0:
        raise RuntimeError(
            "No Sony ILCE-7M4 detected. Turn the camera ON, set MENU -> Setup -> USB -> "
            "USB Connection Mode to Mass Storage (MSC), and connect a data USB cable."
        )
    if total > 1:
        raise RuntimeError(
            "Multiple Sony A7 IV connections detected (or conflicting normal/service states). "
            "Connect only ONE camera at a time."
        )
    return snap["devices"][0]


def inspect_disk_partitions(bsd_disks: tuple[str, ...] | list[str], *, run_cmd=None) -> list[dict]:
    """Return partition metadata (device id, volume name, mount point) for given BSD whole disks."""
    if not bsd_disks:
        return []
    runner = run_cmd or subprocess.run
    diskutil = shutil.which("diskutil") or "/usr/sbin/diskutil"
    parts: list[dict] = []
    for disk in bsd_disks:
        try:
            proc = runner(
                [diskutil, "list", "-plist", f"/dev/{disk}"],
                capture_output=True,
                timeout=15,
                check=False,
            )
            if proc.returncode != 0 or not proc.stdout:
                continue
            info = plistlib.loads(proc.stdout)
            for part_group in info.get("AllDisksAndPartitions") or ():
                sub_parts = part_group.get("Partitions") or ()
                entries = list(sub_parts) if sub_parts else [part_group]
                for entry in entries:
                    dev_id = str(entry.get("DeviceIdentifier") or "").strip()
                    vol_name = str(entry.get("VolumeName") or "").strip()
                    mp = entry.get("MountPoint")
                    if dev_id:
                        parts.append(
                            {
                                "whole_disk": disk,
                                "device_id": dev_id,
                                "volume_name": vol_name,
                                "mount_point": Path(mp) if mp else None,
                            }
                        )
        except (OSError, subprocess.SubprocessError, plistlib.InvalidFileException):
            continue
    return parts


def mount_partition_readonly(device_id: str, *, run_cmd=None) -> bool:
    """Safely mount a removable camera SD partition read-only (never writes to the card)."""
    runner = run_cmd or subprocess.run
    diskutil = shutil.which("diskutil") or "/usr/sbin/diskutil"
    dev_path = device_id if device_id.startswith("/dev/") else f"/dev/{device_id}"
    try:
        proc = runner(
            [diskutil, "mount", "readOnly", dev_path],
            capture_output=True,
            text=True,
            timeout=20,
            check=False,
        )
        return proc.returncode == 0
    except (OSError, subprocess.SubprocessError):
        return False


def mounted_volumes_for_disks(bsd_disks: tuple[str, ...] | list[str], *, run_cmd=None) -> list[Path]:
    """Resolve mounted filesystem paths (e.g. /Volumes/Untitled) for given BSD whole disks."""
    mounts: list[Path] = []
    for part in inspect_disk_partitions(bsd_disks, run_cmd=run_cmd):
        mp = part.get("mount_point")
        if mp is not None and mp not in mounts:
            mounts.append(mp)
    return mounts


def describe_environment(*, fetcher=None) -> dict:
    """Complete read-only host environment summary."""
    snap = probe_usb_registry(fetcher=fetcher)
    return {
        "capability": capability(),
        "is_root": os.geteuid() == 0,
        "ioreg_available": bool(shutil.which("ioreg")),
        "diskutil_available": bool(shutil.which("diskutil")),
        "osascript_available": bool(shutil.which("osascript")),
        "caffeinate_available": bool(shutil.which("caffeinate")),
        "camera": {
            "normal_count": snap["normal_count"],
            "service_count": snap["service_count"],
            "normal": snap["normal"],
            "service": snap["service"],
            "body_tag": snap["body_tag"],
            "scope": snap["scope"],
            "device_operations": 0,
        },
    }
