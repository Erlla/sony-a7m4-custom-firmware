"""Build precompiled AArch64 libJit_template.so using Zig (dev/build-time only).

Zero runtime compiler is required in the shipped M4 Camera Tool 1.04 package.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOFTWARE = HERE.parents[1]
BOOT_CFG_MAGIC = b"M4BT0001"
MAX_JIRITSU_UPLOAD = 65520
TARGET_COMPACT_MAX = 32768


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def lzss_compress(src: bytes) -> bytes:
    """LZSS (13-bit dist 1..8192, 3-bit len 3..10) matching lzss_tiny.h."""
    n = len(src)
    out = bytearray()
    i = 0
    while i < n:
        fpos = len(out)
        out.append(0)
        flags = 0
        for b in range(8):
            if i >= n:
                break
            best_l, best_d = 0, 0
            if i + 3 <= n:
                start = max(0, i - 8192)
                sub = src[i:i + 3]
                pos = src.find(sub, start, i)
                while pos != -1:
                    l = 3
                    while l < 10 and i + l < n and src[pos + l] == src[i + l]:
                        l += 1
                    if l > best_l:
                        best_l, best_d = l, i - pos
                        if best_l == 10:
                            break
                    pos = src.find(sub, pos + 1, i)
            if best_l >= 3:
                flags |= (1 << b)
                v = ((best_d - 1) << 3) | (best_l - 3)
                out.append(v & 0xFF)
                out.append((v >> 8) & 0xFF)
                i += best_l
            else:
                out.append(src[i])
                i += 1
        out[fpos] = flags
    return bytes(out)


def lzss_decompress(src: bytes, expected_len: int) -> bytes:
    ip, n = 0, len(src)
    out = bytearray()
    while ip < n:
        flags = src[ip]
        ip += 1
        for b in range(8):
            if ip >= n:
                break
            if flags & (1 << b):
                v = src[ip] | (src[ip + 1] << 8)
                ip += 2
                off = (v >> 3) + 1
                mlen = (v & 7) + 3
                if not (0 < off <= len(out)):
                    raise ValueError(f"Bad LZSS offset {off}")
                for _ in range(mlen):
                    out.append(out[-off])
            else:
                out.append(src[ip])
                ip += 1
    if len(out) != expected_len:
        raise ValueError(f"LZSS length mismatch {len(out)} != {expected_len}")
    return bytes(out)


def audit_template_elf(raw: bytes, elftools_root: Path | None = None) -> dict:
    if len(raw) > MAX_JIRITSU_UPLOAD:
        raise ValueError(f"libJit_template.so too large: {len(raw)} > {MAX_JIRITSU_UPLOAD}")
    if raw[:4] != b"\x7fELF" or raw[4] != 2 or raw[5] != 1:
        raise ValueError("libJit_template.so is not ELF64 little-endian")

    positions = []
    start = 0
    while True:
        idx = raw.find(BOOT_CFG_MAGIC, start)
        if idx < 0:
            break
        positions.append(idx)
        start = idx + 1
    if len(positions) != 1:
        raise ValueError(f"Expected exactly 1 {BOOT_CFG_MAGIC!r} BootConfig slot, found {positions}")

    # Parse dynamic section + relocations + dynsym with pyelftools if available, else raw ELF64 parser
    e_machine = struct.unpack_from("<H", raw, 18)[0]
    e_type = struct.unpack_from("<H", raw, 16)[0]
    if e_machine != 183 or e_type != 3:
        raise ValueError(f"Expected ET_DYN EM_AARCH64, got type={e_type} machine={e_machine}")

    e_shoff = struct.unpack_from("<Q", raw, 40)[0]
    e_shentsize, e_shnum = struct.unpack_from("<HH", raw, 58)
    if not e_shoff or not e_shnum:
        raise ValueError("Missing ELF section headers in libJit_template.so")

    sections = []
    for i in range(e_shnum):
        sh = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize = struct.unpack_from(
            "<IIQQQQIIQQ", raw, sh
        )
        sections.append(
            dict(
                type=sh_type,
                offset=sh_offset,
                size=sh_size,
                link=sh_link,
                entsize=sh_entsize,
            )
        )

    has_init = False
    needed = 0
    reloc_types = set()
    dyn_syms = []

    for sec in sections:
        if sec["type"] == 6:  # SHT_DYNAMIC
            for pos in range(sec["offset"], sec["offset"] + sec["size"], 16):
                tag, val = struct.unpack_from("<qQ", raw, pos)
                if tag == 0:
                    break
                elif tag == 1:  # DT_NEEDED
                    needed += 1
                elif tag == 12:  # DT_INIT
                    has_init = True
                elif tag == 22:  # DT_TEXTREL
                    raise ValueError("Forbidden DT_TEXTREL in libJit_template.so")
        elif sec["type"] == 4:  # SHT_RELA
            step = sec["entsize"] or 24
            for pos in range(sec["offset"], sec["offset"] + sec["size"], step):
                _, r_info, _ = struct.unpack_from("<QQq", raw, pos)
                r_type = r_info & 0xFFFFFFFF
                reloc_types.add(r_type)
                if r_type != 1027:  # R_AARCH64_RELATIVE
                    raise ValueError(f"Forbidden non-RELATIVE relocation type {r_type}")
        elif sec["type"] == 11:  # SHT_DYNSYM
            str_sec = sections[sec["link"]]
            sto, stsz = str_sec["offset"], str_sec["size"]
            step = sec["entsize"] or 24
            for pos in range(sec["offset"], sec["offset"] + sec["size"], step):
                st_name, st_info, _, st_shndx, st_val, st_size = struct.unpack_from("<IBBHQQ", raw, pos)
                if st_name == 0:
                    continue
                if st_name < stsz:
                    end = raw.find(b"\x00", sto + st_name)
                    name = raw[sto + st_name:end].decode("ascii", errors="replace")
                else:
                    name = ""
                if st_shndx == 0 and name:
                    raise ValueError(f"Unexpected undefined dynamic symbol: {name}")
                if name:
                    dyn_syms.append(name)

    if not has_init:
        raise ValueError("Missing DT_INIT in libJit_template.so")
    if needed != 0:
        raise ValueError(f"Unexpected DT_NEEDED entries ({needed}) in libJit_template.so")

    return dict(
        bytes=len(raw),
        sha256=sha256_bytes(raw),
        boot_config_offset=positions[0],
        has_dt_init=has_init,
        dt_needed=needed,
        reloc_types=sorted(reloc_types),
        dynsyms=sorted(dyn_syms),
    )


def build_template(zig_exe: Path, out_so: Path | None = None, out_manifest: Path | None = None) -> dict:
    zig_exe = Path(zig_exe).resolve()
    if not zig_exe.is_file():
        raise FileNotFoundError(f"zig.exe not found: {zig_exe}")
    out_so = Path(out_so) if out_so else (HERE / "libJit_template.so")
    out_manifest = Path(out_manifest) if out_manifest else (HERE / "worker_manifest.json")

    common_flags = [
        "-target", "aarch64-linux-gnu",
        "-mcpu=generic",
        "-Oz",
        "-ffreestanding",
        "-fno-builtin",
        "-fno-stack-protector",
        "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables",
        "-nostdlib",
        "-ffunction-sections",
        "-fdata-sections",
        "-Wall", "-Wextra",
        "-Wl,--gc-sections",
        "-Wl,--no-undefined",
        "-Wl,--build-id=none",
        "-Wl,-z,noexecstack",
        "-Wl,-z,max-page-size=4096",
        "-Wl,-z,common-page-size=4096",
    ]

    with tempfile.TemporaryDirectory(prefix="m4-rpc-worker-") as tmp:
        work = Path(tmp)
        env = os.environ.copy()
        env.pop("ZIG_LIB_DIR", None)
        env["ZIG_GLOBAL_CACHE_DIR"] = str(work / "zig-global")
        env["ZIG_LOCAL_CACHE_DIR"] = str(work / "zig-local")

        def run_zig(src: Path, dest: Path, extra: list[str]) -> None:
            cmd = [str(zig_exe), "cc", *common_flags, *extra, "-I", str(work), "-I", str(HERE), str(src), "-o", str(dest)]
            res = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", env=env, timeout=180)
            if res.returncode != 0:
                raise RuntimeError(f"zig cc failed for {src.name}:\n{res.stdout}\n{res.stderr}")

        worker_debug = work / "worker.debug.elf"
        run_zig(HERE / "worker.c", worker_debug, ["-static", "-fno-pic", "-Wl,-e,_start"])

        raw = worker_debug.read_bytes()
        if raw[:4] != b"\x7fELF" or raw[4] != 2 or raw[5] != 1:
            raise ValueError("worker.debug.elf is not ELF64 LE")
        e_phoff = struct.unpack_from("<Q", raw, 32)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", raw, 54)
        limit = 0
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            p_type = struct.unpack_from("<I", raw, off)[0]
            p_offset = struct.unpack_from("<Q", raw, off + 8)[0]
            p_filesz = struct.unpack_from("<Q", raw, off + 32)[0]
            if p_type == 1 and p_filesz > 0:
                limit = max(limit, p_offset + p_filesz)
        if not (64 < limit <= TARGET_COMPACT_MAX):
            raise ValueError(f"Unexpected compact worker.elf size: {limit}")

        compact = bytearray(raw[:limit])
        struct.pack_into("<Q", compact, 40, 0)
        struct.pack_into("<3H", compact, 58, 0, 0, 0)
        compact_bytes = bytes(compact)

        packed = lzss_compress(compact_bytes)
        if lzss_decompress(packed, len(compact_bytes)) != compact_bytes:
            raise RuntimeError("LZSS roundtrip mismatch")

        fnv = 0x811C9DC5
        for b in compact_bytes:
            fnv = ((fnv ^ b) * 0x01000193) & 0xFFFFFFFF

        lines = [
            f"#define WORKER_RAW_LEN {len(compact_bytes)}U",
            f"#define WORKER_RAW_FNV 0x{fnv:08x}U",
            f"static const unsigned char worker_blob[{len(packed)}] = {{",
        ]
        for i in range(0, len(packed), 16):
            lines.append("  " + ",".join(str(b) for b in packed[i:i + 16]) + ",")
        lines.append("};")
        (work / "worker_blob.h").write_text("\n".join(lines) + "\n", encoding="ascii", newline="\n")

        built_so = work / "libJit_template.so"
        run_zig(HERE / "bootstrap.c", built_so, ["-shared", "-fPIC", "-Wl,-Bsymbolic", "-s"])

        so_bytes = built_so.read_bytes()
        audit = audit_template_elf(so_bytes)
        out_so.parent.mkdir(parents=True, exist_ok=True)
        out_so.write_bytes(so_bytes)

        sources = {}
        for rel in ("a64_sys.h", "lzss_tiny.h", "rpc_proto.h", "bootstrap.c", "worker.c", "build_worker.py"):
            sources[rel] = sha256_bytes((HERE / rel).read_bytes())
        sources["../writer/sha256.h"] = sha256_bytes((HERE.parent / "writer/sha256.h").read_bytes())

        manifest = dict(
            schema="m4-precompiled-rpc-worker/1",
            worker_raw_bytes=len(compact_bytes),
            worker_raw_sha256=sha256_bytes(compact_bytes),
            worker_raw_fnv=f"0x{fnv:08x}",
            worker_lzss_bytes=len(packed),
            template=audit,
            sources=sources,
        )
        out_manifest.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
        return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zig", type=Path, required=True, help="Path to zig.exe (build-time only)")
    parser.add_argument("--output", type=Path, help="Output libJit_template.so path")
    parser.add_argument("--manifest", type=Path, help="Output worker_manifest.json path")
    args = parser.parse_args()
    manifest = build_template(args.zig, args.output, args.manifest)
    print(json.dumps(manifest, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
