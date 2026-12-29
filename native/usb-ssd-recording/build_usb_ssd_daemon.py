#!/usr/bin/env python3
"""Standalone CLI builder for Stage 1A static AArch64 usb_ssd_daemon.

Cross-compiles native/usb-ssd-recording/usb_ssd_daemon.c using Zig into a
self-contained static aarch64-linux-musl binary targeting Cortex-A53 (ARMv8.0-A,
zero ARMv8.1 LSE atomics) for installation at /usr/ssh/usb_ssd_daemon
(/ssh/usb_ssd_daemon on nflasha15).

Includes UASP 32-stream /usr/kmod/uas.ko auto-load, BOT 4096 KiB fallback tuning,
queue rq_affinity=1 / nr_requests=128 / noop scheduler tuning, bounded 1x 480 Mbps
USB 2.0 auto-retrain, 3-layer hot-unplug signaling (USB_SSD_FLAG_HW_DISCONNECTED),
ARMv8.0 LL/SC cross-process seqlock mailbox with shared FUTEX_WAIT/FUTEX_WAKE,
Warm Suspend/Resume quiesce, 128 KiB log cap, and optional --no-log release mode
(-DUSB_SSD_NO_LOG).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SRC_C = HERE / "usb_ssd_daemon.c"
MAX_EXT2_SINGLE_INDIRECT_BYTES = (12 + 256) * 1024  # 268 KiB on 1 KiB-block ext2

FORBIDDEN_NOLOG_STRINGS = (
    b"[usb_ssd",
    b"usb_ssd_daemon.log",
    b"FUTEX_WAIT unsupported",
    b"Unexpected disconnect detected",
    b"UASP active:",
    b"READY: /dev/sda",
    b"Auto-retrain",
)

FORBIDDEN_LSE_PREFIXES = (
    "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
    "stadd", "stclr", "steor", "stset", "swp", "cas",
)


def resolve_zig(zig_arg: str) -> str:
    p = Path(zig_arg)
    if p.is_file():
        return str(p)
    found = shutil.which(zig_arg)
    if found:
        return found
    raise FileNotFoundError(f"zig executable not found: {zig_arg}")


def build_daemon(output: Path, zig: str = "zig", *, no_log: bool = False) -> dict:
    zig_exe = resolve_zig(zig)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="usb_ssd_daemon_") as tmp:
        work = Path(tmp)
        env = {
            **os.environ,
            "ZIG_LOCAL_CACHE_DIR": str(work / "zig-cache"),
            "ZIG_GLOBAL_CACHE_DIR": str(work / "zig-global-cache"),
        }
        cmd = [
            zig_exe, "cc",
            "-target", "aarch64-linux-musl",
            "-mcpu=cortex_a53",
            "-mno-outline-atomics",
            "-static", "-Os", "-s",
            "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
            "-Wall", "-Wextra", "-Werror",
            f"-I{HERE}",
        ]
        if no_log:
            cmd.append("-DUSB_SSD_NO_LOG")
        cmd.extend(["-o", str(output), str(SRC_C)])
        proc = subprocess.run(cmd, capture_output=True, text=True, env=env, check=False)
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
    if no_log:
        for forbidden in FORBIDDEN_NOLOG_STRINGS:
            if forbidden in data:
                raise RuntimeError(f"Unexpected log string {forbidden!r} in --no-log build {output}")

    lse_count = -1
    try:
        from elftools.elf.elffile import ELFFile
        with open(output, "rb") as f:
            ef = ELFFile(f)
            if any(seg["p_type"] == "PT_INTERP" for seg in ef.iter_segments()):
                raise RuntimeError("usb_ssd_daemon must be statically linked")
            try:
                from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
                md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
                text_sec = ef.get_section_by_name(".text")
                if text_sec is not None:
                    lse_hits = [
                        ins for ins in md.disasm(text_sec.data(), text_sec["sh_addr"])
                        if ins.mnemonic.startswith(FORBIDDEN_LSE_PREFIXES)
                    ]
                    lse_count = len(lse_hits)
                    if lse_count != 0:
                        raise RuntimeError(f"Found {lse_count} ARMv8.1 LSE instructions (unsafe on Cortex-A53)")
            except ImportError:
                pass
    except ImportError:
        pass

    return {
        "status": "BUILT_USB_SSD_DAEMON",
        "source": str(SRC_C.name),
        "output": str(output),
        "bytes": len(data),
        "ext2_limit_bytes": MAX_EXT2_SINGLE_INDIRECT_BYTES,
        "ext2_margin_bytes": MAX_EXT2_SINGLE_INDIRECT_BYTES - len(data),
        "no_log": no_log,
        "lse_atomic_insns": lse_count,
        "sha256": hashlib.sha256(data).hexdigest(),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build static AArch64 usb_ssd_daemon (Method 19 Stage 1A)")
    ap.add_argument("--output", type=Path, default=Path("output/usb-ssd-recording/usb_ssd_daemon"))
    ap.add_argument("--zig", default="zig", help="Path to zig 0.14+ executable (default: zig in PATH)")
    ap.add_argument(
        "--no-log",
        action="store_true",
        help="Compile with -DUSB_SSD_NO_LOG to strip all diagnostic stderr/file logging",
    )
    ap.add_argument("--report", type=Path, help="Optional JSON build report path")
    args = ap.parse_args(argv)

    meta = build_daemon(args.output, zig=args.zig, no_log=args.no_log)
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(
        f"{meta['status']} bytes={meta['bytes']} margin={meta['ext2_margin_bytes']} "
        f"no_log={meta['no_log']} sha256={meta['sha256']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
