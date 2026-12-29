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
    b"No such file or directory",
    b"Address already in use",
)

FORBIDDEN_LSE_PREFIXES = (
    "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
    "stadd", "stclr", "steor", "stset", "swp", "cas",
)

FORBIDDEN_RCPC_PREFIXES = ("ldapr", "ldapur", "stlur")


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
        obj_path = work / "usb_ssd_daemon.o"
        unstripped = work / "usb_ssd_daemon.elf"
        discard_ld = work / "discard_comment.ld"
        discard_ld.write_text("SECTIONS { /DISCARD/ : { *(.comment) } }\nINSERT AFTER .bss;\n", encoding="utf-8")
        compile_cmd = [
            zig_exe, "cc",
            "-target", "aarch64-linux-musl",
            "-mcpu=cortex_a53",
            "-mno-outline-atomics",
            "-Os", "-fno-ident",
            "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
            "-ffunction-sections", "-fdata-sections",
            "-Wall", "-Wextra", "-Werror",
            f"-I{HERE}",
        ]
        if no_log:
            compile_cmd.append("-DUSB_SSD_NO_LOG")
        compile_cmd.extend(["-c", str(SRC_C), "-o", str(obj_path)])
        cproc = subprocess.run(compile_cmd, capture_output=True, text=True, env=env, check=False)
        if cproc.returncode != 0:
            sys.stderr.write(cproc.stdout)
            sys.stderr.write(cproc.stderr)
            raise RuntimeError(f"zig cc compile failed (rc={cproc.returncode})")

        link_cmd = [
            zig_exe, "cc",
            "-target", "aarch64-linux-musl",
            "-mcpu=cortex_a53",
            "-Os", "-g", "-static",
            "-Wl,--gc-sections", "-Wl,--build-id=none",
            f"-Wl,-T,{discard_ld}",
            str(obj_path), "-o", str(unstripped),
        ]
        proc = subprocess.run(link_cmd, capture_output=True, text=True, env=env, check=False)
        if proc.returncode != 0:
            sys.stderr.write(proc.stdout)
            sys.stderr.write(proc.stderr)
            raise RuntimeError(f"zig cc link failed (rc={proc.returncode})")

        strip_cmd = [zig_exe, "objcopy", "--strip-all", str(unstripped), str(output)]
        sproc = subprocess.run(strip_cmd, capture_output=True, text=True, env=env, check=False)
        if sproc.returncode != 0:
            sys.stderr.write(sproc.stdout)
            sys.stderr.write(sproc.stderr)
            raise RuntimeError(f"zig objcopy failed (rc={sproc.returncode})")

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
                    raise RuntimeError(f"Unexpected log/strerror string {forbidden!r} in --no-log build {output}")

        lse_count = -1
        rcpc_count = -1
        try:
            from elftools.elf.elffile import ELFFile
            with open(unstripped, "rb") as f_u:
                ef_u = ELFFile(f_u)
                symtab = ef_u.get_section_by_name(".symtab")
                if symtab is None:
                    raise RuntimeError(f"Expected .symtab in {unstripped.name}")
                sym_names = {s.name for s in symtab.iter_symbols() if s.name}
                bad_syms = {"printf_core", "__divtf3", "__multf3", "__addtf3", "__subtf3", "strtoul", "strtoull"}
                if no_log:
                    bad_syms.add("strerror")
                leaked = sorted(sym_names & bad_syms)
                if leaked:
                    raise RuntimeError(f"Forbidden musl symbols in {unstripped.name}: {leaked}")
            with open(output, "rb") as f:
                ef = ELFFile(f)
                if any(seg["p_type"] == "PT_INTERP" for seg in ef.iter_segments()):
                    raise RuntimeError("usb_ssd_daemon must be statically linked")
                if ef.get_section_by_name(".comment") is not None:
                    raise RuntimeError(f".comment not stripped in {output}")
                if ef.get_section_by_name(".symtab") is not None:
                    raise RuntimeError(f".symtab not stripped in {output}")
                try:
                    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
                    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
                    text_sec = ef.get_section_by_name(".text")
                    if text_sec is not None:
                        lse_hits = []
                        rcpc_hits = []
                        for ins in md.disasm(text_sec.data(), text_sec["sh_addr"]):
                            if ins.mnemonic.startswith(FORBIDDEN_LSE_PREFIXES):
                                lse_hits.append(ins)
                            elif ins.mnemonic.startswith(FORBIDDEN_RCPC_PREFIXES):
                                rcpc_hits.append(ins)
                        lse_count = len(lse_hits)
                        rcpc_count = len(rcpc_hits)
                        if lse_count != 0:
                            raise RuntimeError(f"Found {lse_count} ARMv8.1 LSE instructions (unsafe on Cortex-A53)")
                        if rcpc_count != 0:
                            raise RuntimeError(f"Found {rcpc_count} ARMv8.3 RCPC instructions (unsafe on Cortex-A53)")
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
        "rcpc_insns": rcpc_count,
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
