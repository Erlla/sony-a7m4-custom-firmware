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
    "me_dbl_raw_thumb.c",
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
            opt = "-O2" if s in ("me_dbl_jpeg.c", "me_dbl_raw_thumb.c") else "-Os"
            cmd = [
                zig_exe, "cc", "-target", "aarch64-linux-musl", "-mcpu=cortex_a53",
                "-std=c99", opt, "-mno-outline-atomics", "-fno-ident",
                "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                "-ffunction-sections", "-fdata-sections",
                "-Wall", "-Wextra", "-Werror",
                *extra_defs, *inc_flags, "-c", str(HERE / s), "-o", str(obj),
            ]
            run_cmd(cmd, env, f"a64 {s}")
            objs.append(str(obj))

        discard_ld = work / "discard_comment.ld"
        discard_ld.write_text("SECTIONS { /DISCARD/ : { *(.comment) } }\nINSERT AFTER .bss;\n", encoding="utf-8")
        unstripped_elf = work / "me_dbl_daemon.elf"
        run_cmd([
            zig_exe, "cc", "-target", "aarch64-linux-musl", "-mcpu=cortex_a53",
            "-Os", "-g", "-static", "-Wl,--gc-sections", "-Wl,--build-id=none",
            f"-Wl,-T,{discard_ld}",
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
        for bad_bloat in (b"No such file or directory", b"Address already in use"):
            if bad_bloat in data:
                raise RuntimeError(f"Unexpected strerror table literal {bad_bloat!r} in {output.name}")
        if no_log:
            for forbidden in (b"[me_dbl", b"me_dbl_daemon.log", b"listening on ", b"rpc op="):
                if forbidden in data:
                    raise RuntimeError(f"Unexpected log literal {forbidden!r} in --no-log build")

        neon_verified = False
        lse_count = -1
        rcpc_count = -1
        jpeg_accel_audit: dict = {}
        try:
            from elftools.elf.elffile import ELFFile
            with open(output, "rb") as f_s, open(unstripped_elf, "rb") as f_u:
                elf_s = ELFFile(f_s)
                elf_u = ELFFile(f_u)
                if any(seg["p_type"] == "PT_INTERP" for seg in elf_s.iter_segments()):
                    raise RuntimeError("me_dbl_daemon must be statically linked")
                if elf_s.get_section_by_name(".symtab") is not None:
                    raise RuntimeError("me_dbl_daemon must be stripped")
                if elf_s.get_section_by_name(".comment") is not None:
                    raise RuntimeError("me_dbl_daemon .comment must be stripped")
                symtab = elf_u.get_section_by_name(".symtab")
                all_sym_names = {s.name for s in symtab.iter_symbols() if s.name}
                forbidden_bloat_syms = {
                    "printf_core", "__divtf3", "__multf3", "__addtf3", "__subtf3",
                    "strtoul", "strerror",
                }
                leaked_syms = sorted(all_sym_names & forbidden_bloat_syms)
                if leaked_syms:
                    raise RuntimeError(
                        f"Forbidden musl printf/quad-float/strtoul/strerror symbols in {unstripped_elf.name}: {leaked_syms}"
                    )
                try:
                    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
                    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
                    sym_map = {s.name: s for s in symtab.iter_symbols() if s.name}
                    text_sec = elf_u.get_section_by_name(".text")
                    text_data = text_sec.data()
                    text_addr = text_sec["sh_addr"]
                    blend_sym = sym_map["me_dbl_blend_rgb_row"]
                    off = blend_sym["st_value"] - text_addr
                    code = text_data[off:off + blend_sym["st_size"]]
                    mnems = {ins.mnemonic for ins in md.disasm(code, blend_sym["st_value"])}
                    neon_verified = {"urhadd", "umax", "umin", "uqadd"}.issubset(mnems)
                    if not neon_verified:
                        raise RuntimeError(f"Expected NEON blend ops missing: {sorted(mnems)}")
                    lse_prefixes = ("ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin",
                                    "ldumax", "ldumin", "swp", "cas")
                    rcpc_prefixes = ("ldapr", "ldapur", "stlur")
                    lse_hits = []
                    rcpc_hits = []
                    for ins in md.disasm(text_data, text_addr):
                        if ins.mnemonic.startswith(lse_prefixes):
                            lse_hits.append(ins)
                        elif ins.mnemonic.startswith(rcpc_prefixes):
                            rcpc_hits.append(ins)
                    lse_count = len(lse_hits)
                    rcpc_count = len(rcpc_hits)
                    if lse_count != 0:
                        raise RuntimeError(f"Found {lse_count} ARMv8.1 LSE instructions (unsafe on Cortex-A53)")
                    if rcpc_count != 0:
                        raise RuntimeError(f"Found {rcpc_count} ARMv8.3 RCPC instructions (unsafe on Cortex-A53)")

                    def _fn_insns(name: str):
                        s = sym_map.get(name)
                        if s is None:
                            raise RuntimeError(f"Missing expected JPEG encoder symbol {name} in {unstripped_elf.name}")
                        foff = s["st_value"] - text_addr
                        return list(md.disasm(text_data[foff:foff + s["st_size"]], s["st_value"]))

                    blk_insns = _fn_insns("jenc_encode_block")
                    blk_div = sum(1 for i in blk_insns if i.mnemonic in ("udiv", "sdiv"))
                    blk_clz = sum(1 for i in blk_insns if i.mnemonic == "clz")
                    blk_sqdmulh = sum(1 for i in blk_insns if i.mnemonic == "sqdmulh")
                    if blk_div != 0:
                        raise RuntimeError(f"jenc_encode_block still has {blk_div} udiv/sdiv")
                    if blk_clz < 1:
                        raise RuntimeError(f"jenc_encode_block missing clz (got {blk_clz})")
                    if blk_sqdmulh < 1:
                        raise RuntimeError(f"jenc_encode_block missing NEON sqdmulh (got {blk_sqdmulh})")

                    rows_insns = _fn_insns("jenc_encode_8rows")
                    rows_ld3 = sum(1 for i in rows_insns if i.mnemonic == "ld3")
                    rows_vec_narrow = sum(1 for i in rows_insns if i.mnemonic in ("rshrn", "rshrn2", "raddhn", "raddhn2"))
                    if rows_ld3 < 1:
                        raise RuntimeError(f"jenc_encode_8rows missing NEON ld3 (got {rows_ld3})")
                    if rows_vec_narrow < 1:
                        raise RuntimeError("jenc_encode_8rows missing NEON rshrn/raddhn RGB->YCbCr")

                    th_insns = _fn_insns("thumb_accum_rows")
                    th_div = sum(1 for i in th_insns if i.mnemonic in ("udiv", "sdiv"))
                    if th_div != 0:
                        raise RuntimeError(f"thumb_accum_rows still has {th_div} udiv/sdiv")

                    jpeg_accel_audit = {
                        "jenc_encode_block_udiv_sdiv": blk_div,
                        "jenc_encode_block_clz": blk_clz,
                        "jenc_encode_block_sqdmulh": blk_sqdmulh,
                        "jenc_encode_8rows_ld3": rows_ld3,
                        "jenc_encode_8rows_vec_narrow": rows_vec_narrow,
                        "thumb_accum_rows_udiv_sdiv": th_div,
                    }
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
        "rcpc_insns": rcpc_count,
        "jpeg_accel_audit": jpeg_accel_audit,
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
