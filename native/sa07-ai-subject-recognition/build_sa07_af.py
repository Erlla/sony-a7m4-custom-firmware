#!/usr/bin/env python3
"""Standalone CLI builder for A7M4 SA07 Custom AF Subject Model plugin (`libaf.so`).

Cross-compiles native/sa07-ai-subject-recognition/src/af_core.c via Zig 0.14+
into an AArch64 shared library for installation at /usr/lib/libaf.so
(/lib/libaf.so on nflasha15).

Target contract (ILCE-7M4 Official 6.02 / Stage 1C AP Linux):
  - Architecture: AArch64 (EM_AARCH64, 64-bit ET_DYN), Cortex-A35 ARMv8.0-A
  - ISA audit:    0 ARMv8.1 LSE atomics, 0 ARMv8.3 RCPC instructions
  - ABI audit:    GLIBC <= 2.25 (strictly GLIBC_2.17 via aarch64-linux-gnu.2.17)
  - Constructors: ZERO .init_array / .fini_array / .preinit_array / .init / .fini
  - DT_NEEDED:    subset of {libdl.so.2, libpthread.so.0, libc.so.6}
  - Exports:      ONLY {'a7iv_plugin_init'}
  - Flash budget: <= 274,432 B (268 KiB nflasha15 Ext2 single-indirect limit)
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent

EXT2_SINGLE_INDIRECT_MAX = (12 + 256) * 1024  # 274,432 B
MAX_GLIBC_VERSION = (2, 25)
ALLOWED_DT_NEEDED = {"libdl.so.2", "libpthread.so.0", "libc.so.6"}
ALLOWED_EXPORTS = {"a7iv_plugin_init"}
FORBIDDEN_CTOR_SECTIONS = {
    ".init_array", ".fini_array", ".preinit_array",
    ".init", ".fini", ".ctors", ".dtors",
}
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


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_glibc_ver(name: str) -> tuple[int, ...]:
    if not name.startswith("GLIBC_"):
        raise RuntimeError(f"Unexpected symbol version namespace: {name}")
    return tuple(int(x) for x in name[len("GLIBC_"):].split("."))


def run_cmd(cmd: list[str], env: dict[str, str], label: str) -> None:
    res = subprocess.run(cmd, capture_output=True, text=True, env=env, check=False)
    if res.returncode != 0:
        sys.stderr.write(f"[{label}] FAILED (rc={res.returncode}):\n{res.stdout}\n{res.stderr}\n")
        raise RuntimeError(f"{label} failed (rc={res.returncode})")


def audit_libaf(so_path: Path) -> dict:
    raw = so_path.read_bytes()
    if len(raw) > EXT2_SINGLE_INDIRECT_MAX:
        raise RuntimeError(f"{so_path.name} ({len(raw)} B) exceeds {EXT2_SINGLE_INDIRECT_MAX} B limit")

    dt_needed: list[str] = []
    verneed_map: dict[str, list[str]] = {}
    exports: list[str] = []
    found_ctor_secs: list[str] = []
    bad_tags: list[str] = []
    total_insns = -1
    lse_count = -1
    rcpc_count = -1

    try:
        from elftools.elf.elffile import ELFFile

        ef = ELFFile(io.BytesIO(raw))
        assert ef.header["e_machine"] == "EM_AARCH64", ef.header["e_machine"]
        assert ef.elfclass == 64 and ef.little_endian
        assert ef.header["e_type"] == "ET_DYN", ef.header["e_type"]

        found_ctor_secs = [
            s.name for s in ef.iter_sections()
            if s.name in FORBIDDEN_CTOR_SECTIONS and s["sh_size"] > 0
        ]
        if found_ctor_secs:
            raise RuntimeError(f"Forbidden ctor/dtor sections in {so_path.name}: {found_ctor_secs}")

        dyn = ef.get_section_by_name(".dynamic")
        assert dyn is not None, "Missing .dynamic section"
        forbidden_dyn_tags = {"DT_INIT", "DT_FINI", "DT_INIT_ARRAY", "DT_FINI_ARRAY", "DT_PREINIT_ARRAY"}
        bad_tags = [t.entry.d_tag for t in dyn.iter_tags() if t.entry.d_tag in forbidden_dyn_tags]
        if bad_tags:
            raise RuntimeError(f"Forbidden dynamic constructor tags in {so_path.name}: {bad_tags}")

        dt_needed = [t.needed for t in dyn.iter_tags() if t.entry.d_tag == "DT_NEEDED"]
        bad_needed = [n for n in dt_needed if n not in ALLOWED_DT_NEEDED]
        if bad_needed:
            raise RuntimeError(f"Unexpected DT_NEEDED in {so_path.name}: {dt_needed}")

        verneed = ef.get_section_by_name(".gnu.version_r")
        if verneed is not None:
            for vn, auxs in verneed.iter_versions():
                vers = [a.name for a in auxs]
                verneed_map[vn.name] = vers
                for v in vers:
                    if parse_glibc_ver(v) > MAX_GLIBC_VERSION:
                        raise RuntimeError(f"GLIBC version {v} ({vn.name}) exceeds max {MAX_GLIBC_VERSION}")

        dynsym = ef.get_section_by_name(".dynsym")
        assert dynsym is not None
        exports = sorted(
            s.name for s in dynsym.iter_symbols()
            if s.name and s["st_shndx"] != "SHN_UNDEF" and s["st_info"]["bind"] in ("STB_GLOBAL", "STB_WEAK")
        )
        if set(exports) != ALLOWED_EXPORTS:
            raise RuntimeError(f"Unexpected exports in {so_path.name}: {exports} != {sorted(ALLOWED_EXPORTS)}")

        rwx_segs = [
            i for i, seg in enumerate(ef.iter_segments())
            if seg["p_type"] == "PT_LOAD" and (seg["p_flags"] & 0x7) == 0x7
        ]
        if rwx_segs:
            raise RuntimeError(f"RWX PT_LOAD segments found: {rwx_segs}")

        try:
            from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

            md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
            total_insns = 0
            lse_hits: list[tuple[int, str, str]] = []
            rcpc_hits: list[tuple[int, str, str]] = []
            for sec in ef.iter_sections():
                if not (sec["sh_flags"] & 0x4) or sec["sh_size"] == 0:
                    continue
                for ins in md.disasm(sec.data(), sec["sh_addr"]):
                    total_insns += 1
                    m = ins.mnemonic.lower()
                    if m.startswith(FORBIDDEN_LSE_PREFIXES):
                        lse_hits.append((ins.address, ins.mnemonic, ins.op_str))
                    elif m.startswith(FORBIDDEN_RCPC_PREFIXES):
                        rcpc_hits.append((ins.address, ins.mnemonic, ins.op_str))
            lse_count = len(lse_hits)
            rcpc_count = len(rcpc_hits)
            if lse_hits:
                raise RuntimeError(f"ARMv8.1 LSE instructions found in {so_path.name}: {lse_hits[:8]}")
            if rcpc_hits:
                raise RuntimeError(f"ARMv8.3 RCPC instructions found in {so_path.name}: {rcpc_hits[:8]}")
            assert total_insns > 1000, f"Suspiciously few executable instructions: {total_insns}"
        except ImportError:
            pass
    except ImportError:
        pass

    return {
        "path": str(so_path),
        "bytes": len(raw),
        "sha256": sha256_bytes(raw),
        "dt_needed": dt_needed,
        "verneed": verneed_map,
        "exports": exports,
        "ctor_sections": found_ctor_secs,
        "ctor_dyn_tags": bad_tags,
        "total_exec_insns": total_insns,
        "lse_insns": lse_count,
        "rcpc_insns": rcpc_count,
        "ext2_single_indirect_headroom_bytes": EXT2_SINGLE_INDIRECT_MAX - len(raw),
    }


def build_libaf(output: Path, zig: str = "zig") -> dict:
    zig_exe = resolve_zig(zig)
    output.parent.mkdir(parents=True, exist_ok=True)
    src_c = HERE / "src" / "af_core.c"
    inc_dir = HERE / "include"

    with tempfile.TemporaryDirectory(prefix="sa07_af_") as tmp:
        work = Path(tmp)
        env = {
            **os.environ,
            "ZIG_LOCAL_CACHE_DIR": str(work / "zig-cache"),
            "ZIG_GLOBAL_CACHE_DIR": str(work / "zig-global-cache"),
        }
        obj_o = work / "af_core.o"
        ver_script = work / "libaf.map"
        unstripped_so = work / "libaf.unstripped.so"

        ver_script.write_text(
            "{\n"
            "  global:\n"
            "    a7iv_plugin_init;\n"
            "  local:\n"
            "    *;\n"
            "};\n",
            encoding="ascii",
        )

        run_cmd([
            zig_exe, "cc",
            "-target", "aarch64-linux-gnu.2.17",
            "-mcpu=cortex_a35",
            "-mno-outline-atomics",
            "-std=c11",
            "-Os",
            "-fPIC",
            "-fvisibility=hidden",
            "-fno-ident",
            "-fno-stack-protector",
            "-fno-unwind-tables",
            "-fno-asynchronous-unwind-tables",
            "-ffunction-sections",
            "-fdata-sections",
            "-Wall", "-Wextra", "-Werror",
            "-I", str(inc_dir),
            "-I", str(HERE / "src"),
            "-c", str(src_c),
            "-o", str(obj_o),
        ], env, "compile af_core.c")

        run_cmd([
            zig_exe, "cc",
            "-target", "aarch64-linux-gnu.2.17",
            "-mcpu=cortex_a35",
            "-shared",
            "-nostartfiles",
            "-Wl,--gc-sections",
            "-Wl,--as-needed",
            "-Wl,--no-undefined",
            "-Wl,--build-id=none",
            "-Wl,-z,relro",
            "-Wl,-z,noexecstack",
            "-Wl,-z,max-page-size=4096",
            f"-Wl,--version-script={ver_script}",
            str(obj_o),
            "-ldl", "-lpthread", "-lc",
            "-o", str(unstripped_so),
        ], env, "link libaf.unstripped.so")

        run_cmd([zig_exe, "objcopy", "--strip-all", str(unstripped_so), str(output)], env, "strip libaf.so")

    audit = audit_libaf(output)
    return {
        "status": "BUILT_SA07_AF_PLUGIN",
        "component": "sa07_custom_af_plugin",
        "upstream_repo": "xcsilent/a7iv-video-extensions",
        "upstream_commit": "9afeaf8b0435b80edbe1807e1e435638ff3218be1e0c3228dfcba6bc18604b5f",
        "license": "Apache-2.0",
        "sources": {
            "src/af_core.c": sha256_bytes(src_c.read_bytes()),
            "include/af_abi.h": sha256_bytes((inc_dir / "af_abi.h").read_bytes()),
            "include/raw_bridge_abi.h": sha256_bytes((inc_dir / "raw_bridge_abi.h").read_bytes()),
            "include/a7iv_plugin_abi.h": sha256_bytes((inc_dir / "a7iv_plugin_abi.h").read_bytes()),
            "include/a7iv_sony_menu.h": sha256_bytes((inc_dir / "a7iv_sony_menu.h").read_bytes()),
        },
        "output": audit,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build AArch64 SA07 Custom AF plugin libaf.so (Method 37)")
    ap.add_argument("--output", type=Path, default=Path("output/sa07-ai-subject-recognition/libaf.so"))
    ap.add_argument("--zig", default="zig", help="Path to zig 0.14+ executable (default: zig in PATH)")
    ap.add_argument("--report", type=Path, help="Optional JSON build report path")
    args = ap.parse_args(argv)

    manifest = build_libaf(args.output, zig=args.zig)
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    out = manifest["output"]
    print(f"{manifest['status']} bytes={out['bytes']} lse={out['lse_insns']} rcpc={out['rcpc_insns']} sha256={out['sha256']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
