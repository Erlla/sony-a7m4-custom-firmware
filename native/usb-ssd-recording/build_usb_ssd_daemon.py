#!/usr/bin/env python3
"""Standalone CLI builder for Stage 1A static AArch64 usb_ssd_daemon.

Cross-compiles native/usb-ssd-recording/usb_ssd_daemon.c using Zig into a
self-contained static aarch64-linux-musl binary targeting Cortex-A53 (ARMv8.0-A)
for installation at /usr/ssh/usb_ssd_daemon (/ssh/usb_ssd_daemon on nflasha15).

Includes UASP 32-stream /usr/kmod/uas.ko auto-load, BOT 4096 KiB fallback tuning,
queue rq_affinity=1 / nr_requests=128 tuning, bounded 1x 480 Mbps USB 2.0
auto-retrain, 3-layer hot-unplug signaling (USB_SSD_FLAG_HW_DISCONNECTED), and
Warm Suspend/Resume quiesce.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
SRC_C = HERE / "usb_ssd_daemon.c"
MAX_EXT2_SINGLE_INDIRECT_BYTES = (12 + 256) * 1024  # 268 KiB on 1 KiB-block ext2


def resolve_zig(zig_arg: str) -> str:
    p = Path(zig_arg)
    if p.is_file():
        return str(p)
    found = shutil.which(zig_arg)
    if found:
        return found
    raise FileNotFoundError(f"zig executable not found: {zig_arg}")


def build_daemon(output: Path, zig: str = "zig") -> dict:
    zig_exe = resolve_zig(zig)
    output.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        zig_exe, "cc",
        "-target", "aarch64-linux-musl",
        "-mcpu=cortex_a53",
        "-static", "-Os", "-s",
        "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
        "-Wall", "-Wextra", "-Werror",
        f"-I{HERE}",
        "-o", str(output),
        str(SRC_C),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        raise RuntimeError(f"zig cc failed (rc={proc.returncode})")

    data = output.read_bytes()
    if data[:5] != b"\x7fELF\x02" or struct.unpack_from("<H", data, 18)[0] != 183:
        raise RuntimeError("Output is not an ELF64 AArch64 binary")
    if len(data) > MAX_EXT2_SINGLE_INDIRECT_BYTES:
        raise RuntimeError(
            f"usb_ssd_daemon ({len(data)} B) exceeds ext2 single-indirect limit "
            f"({MAX_EXT2_SINGLE_INDIRECT_BYTES} B)"
        )
    return {
        "status": "BUILT_USB_SSD_DAEMON",
        "source": str(SRC_C.name),
        "output": str(output),
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build static AArch64 usb_ssd_daemon (Method 19 Stage 1A)")
    ap.add_argument("--output", type=Path, default=Path("output/usb-ssd-recording/usb_ssd_daemon"))
    ap.add_argument("--zig", default="zig", help="Path to zig 0.14+ executable (default: zig in PATH)")
    ap.add_argument("--report", type=Path, help="Optional JSON build report path")
    args = ap.parse_args(argv)

    meta = build_daemon(args.output, zig=args.zig)
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(f"{meta['status']} bytes={meta['bytes']} sha256={meta['sha256']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
