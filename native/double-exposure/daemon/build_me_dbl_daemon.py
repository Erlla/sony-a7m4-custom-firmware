#!/usr/bin/env python3
"""Standalone CLI builder for static AArch64 me_dbl_daemon (Method 26: Double Exposure).

Cross-compiles native/double-exposure/daemon/me_dbl_{exif,jpeg,ghost_render,daemon}.c
using Zig into a self-contained static aarch64-linux-musl binary targeting Cortex-A53
(ARMv8.0-A, zero ARMv8.1 LSE atomics, NEON blend ops verified) for installation at
/usr/ssh/me_dbl_daemon (/ssh/me_dbl_daemon on nflasha15).

Strictly enforces <= 274,432 B (268 KiB nflasha15 Ext2 single-indirect limit).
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

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
TOPIC = HERE.parent
EXT2_SINGLE_INDIRECT_MAX = (12 + 256) * 1024  # 274,432 B (268 KiB)

SOURCES = (
    "me_dbl_exif.c",
    "me_dbl_jpeg.c",
    "me_dbl_ghost_render.c",
    "me_dbl_daemon.c",
)


def resolve_zig(zig_arg: str) -> str:
    p = Path(zig_arg)
    if p.is_file():
        return str(p)
    found = shutil.which(zig_arg)
    if found:
        return found
    raise FileNotFoundError(f"zig executable not found: {zig_arg}")


def run_cmd(cmd: list[str], env: dict[str, str], label: str) -> None:
    proc = subprocess.run(cmd, capture_output=True, text=True, env=env, check=False)
    if proc.returncode != 0:
        sys.stderr.write(f"[{label}] FAILED (rc={proc.returncode}):\n")
        if proc.stdout:
            sys.stderr.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        raise RuntimeError(f"{label} failed (rc={proc.returncode})")


def build_daemon(
    output: Path,
    zig: str = "zig",
    *,
    no_log: bool = True,
    host_output: Path | None = None,
) -> dict:
    zig_exe = resolve_zig(zig)
    output.parent.mkdir(parents=True, exist_ok=True)
    inc_flags = ["-I", str(TOPIC), "-I", str(HERE)]
    extra_defs = ["-DME_DBL_NO_LOG"] if no_log else []

    with tempfile.TemporaryDirectory(prefix="me_dbl_daemon_") as tmp:
        work = Path(tmp)
        env = {
            **os.environ,
            "ZIG_LOCAL_CACHE_DIR": str(work / "zig-cache"),
            "ZIG_GLOBAL_CACHE_DIR": str(work / "zig-global-cache"),
        }

        objs: list[str] = []
        for s in SOURCES:
            obj = work / f"{Path(s).stem}_a64.o"
            opt = "-O2" if s == "me_dbl_jpeg.c" else "-Os"
            cmd = [
                zig_exe, "cc", "-target", "aarch64-linux-musl", "-mcpu=cortex_a53",
                "-std=c99", opt, "-mno-outline-atomics",
                "-ffunction-sections", "-fdata-sections",
                "-Wall", "-Wextra", "-Werror",
                *extra_defs, *inc_flags, "-c", str(HERE / s), "-o", str(obj),
            ]
            run_cmd(cmd, env, f"a64 {s}")
            objs.append(str(obj))

        unstripped_elf = work / "me_dbl_daemon.elf"
        run_cmd([
            zig_exe, "cc", "-target", "aarch64-linux-musl", "-mcpu=cortex_a53",
            "-static", "-Wl,--gc-sections", "-Wl,--build-id=none",
            *objs, "-o", str(unstripped_elf),
        ], env, "a64 link")
        run_cmd([zig_exe, "objcopy", "--strip-all", str(unstripped_elf), str(output)],
                env, "a64 strip-all")

        data = output.read_bytes()
        if data[:5] != b"\x7fELF\x02" or struct.unpack_from("<H", data, 18)[0] != 183:
            raise RuntimeError("Output is not an ELF64 AArch64 binary")
        if len(data) > EXT2_SINGLE_INDIRECT_MAX:
            raise RuntimeError(
                f"me_dbl_daemon ({len(data)} B) exceeds ext2 single-indirect limit "
                f"({EXT2_SINGLE_INDIRECT_MAX} B)"
            )
        for req in (b"/tmp_wbshd/me_dbl.sock", b"--no-log"):
            if req not in data:
                raise RuntimeError(f"Missing required literal {req!r} in {output.name}")
        if no_log:
            for forbidden in (b"[me_dbl", b"me_dbl_daemon.log", b"listening on ", b"rpc op="):
                if forbidden in data:
                    raise RuntimeError(f"Unexpected log literal {forbidden!r} in --no-log build")

        neon_verified = False
        lse_count = -1
        try:
            from elftools.elf.elffile import ELFFile
            with open(output, "rb") as f_s, open(unstripped_elf, "rb") as f_u:
                elf_s = ELFFile(f_s)
                elf_u = ELFFile(f_u)
                if any(seg["p_type"] == "PT_INTERP" for seg in elf_s.iter_segments()):
                    raise RuntimeError("me_dbl_daemon must be statically linked")
                if elf_s.get_section_by_name(".symtab") is not None:
                    raise RuntimeError("me_dbl_daemon must be stripped")
                try:
                    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
                    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
                    symtab = elf_u.get_section_by_name(".symtab")
                    text_sec = elf_u.get_section_by_name(".text")
                    text_data = text_sec.data()
                    text_addr = text_sec["sh_addr"]
                    blend_sym = next(s for s in symtab.iter_symbols() if s.name == "me_dbl_blend_rgb_row")
                    off = blend_sym["st_value"] - text_addr
                    code = text_data[off:off + blend_sym["st_size"]]
                    mnems = {ins.mnemonic for ins in md.disasm(code, blend_sym["st_value"])}
                    neon_verified = {"urhadd", "umax", "umin", "uqadd"}.issubset(mnems)
                    if not neon_verified:
                        raise RuntimeError(f"Expected NEON blend ops missing: {sorted(mnems)}")
                    lse_prefixes = ("ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin",
                                    "ldumax", "ldumin", "swp", "cas")
                    lse_hits = [ins for ins in md.disasm(text_data, text_addr) if ins.mnemonic.startswith(lse_prefixes)]
                    lse_count = len(lse_hits)
                    if lse_count != 0:
                        raise RuntimeError(f"Found {lse_count} ARMv8.1 LSE instructions (unsafe on Cortex-A53)")
                except ImportError:
                    pass
        except ImportError:
            pass

        host_meta = None
        if host_output is not None:
            host_output.parent.mkdir(parents=True, exist_ok=True)
            src_paths = [str(HERE / s) for s in SOURCES]
            run_cmd([
                zig_exe, "cc", "-O2", "-std=c99",
                "-Wall", "-Wextra", "-Werror",
                *extra_defs, *inc_flags, *src_paths, "-o", str(host_output),
            ], env, "host build")
            hdata = host_output.read_bytes()
            host_meta = {
                "output": str(host_output),
                "bytes": len(hdata),
                "sha256": hashlib.sha256(hdata).hexdigest(),
            }

    meta = {
        "status": "BUILT_ME_DBL_DAEMON",
        "sources": list(SOURCES),
        "output": str(output),
        "bytes": len(data),
        "ext2_limit_bytes": EXT2_SINGLE_INDIRECT_MAX,
        "ext2_margin_bytes": EXT2_SINGLE_INDIRECT_MAX - len(data),
        "no_log": no_log,
        "neon_blend_ops_verified": neon_verified,
        "lse_atomic_insns": lse_count,
        "sha256": hashlib.sha256(data).hexdigest(),
    }
    if host_meta is not None:
        meta["host"] = host_meta
    return meta


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build static AArch64 me_dbl_daemon (Method 26: Double Exposure)")
    ap.add_argument("--output", type=Path, default=Path("output/double-exposure/me_dbl_daemon"))
    ap.add_argument("--zig", default="zig", help="Path to zig 0.14+ executable (default: zig in PATH)")
    ap.add_argument("--with-log", action="store_true", help="Include stderr diagnostic logging (default: release -DME_DBL_NO_LOG)")
    ap.add_argument("--host-output", type=Path, help="Optional native host test binary output path")
    ap.add_argument("--report", type=Path, help="Optional JSON build report path")
    args = ap.parse_args(argv)

    meta = build_daemon(args.output, zig=args.zig, no_log=not args.with_log, host_output=args.host_output)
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
