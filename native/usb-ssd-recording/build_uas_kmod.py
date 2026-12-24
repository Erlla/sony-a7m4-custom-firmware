#!/usr/bin/env python3
"""Reproducible CLI builder and 8-gate binary/ABI audit for Sony A7M4 (4.9.337-scel) uas.ko.

Builds a production UASP kernel module (`uas.ko`) for `/usr/kmod/uas.ko` on
Sony ILCE-7M4 (CXD90057, Linux 4.9.337-scel, `cxd90057_fpu_set_defconfig`) using
Zig/Clang (`zig cc` + `zig ld.lld`) against a user-supplied Sony A7M4 GPL kernel
source tree, and audits binary/ABI invariants (including optional cross-checks
against user-extracted baseline `vmlinux.bin`, `scsi_mod.ko`, `usb-storage.ko`,
and `xhci-hcd.ko`).

Safety invariants:
  - Strictly read-only on `--kernel-dir` (all staged patches and generated
    headers are written under `--work-dir`, never mutating the kernel tree).
  - Applies exactly two staged patches before compiling:
      1. Removes the reverted `0x0bda:0x9210` RTL9210/RTL9210B `US_FL_IGNORE_UAS`
         blacklist entry from `unusual_uas.h` (preserving all genuine old-SATA
         bridge blacklists).
      2. Sets `uas_host_template.max_sectors = 2048` (1024 KiB <= 256 4 KiB
         pages) and `.use_clustering = ENABLE_CLUSTERING` (64 KiB max segment
         size) in `uas.c` to match shipping A7M4 `xhci-hcd.ko` stream-ring
         geometry (2 segments = 509 free TRBs) and non-coherent DWC3 384 KiB
         ARM64 `atomic_pool` limits.
  - Compiles with `-mcmodel=large -DCC_HAVE_ASM_GOTO -g0 -fno-addrsig` and
    pure integer Cortex-A53 flags (zero ARMv8.1 LSE, zero FP/NEON, zero
    `R_AARCH64_ADR_PREL_PG_HI21` erratum-843419 relocations).
"""
from __future__ import annotations

import argparse
import difflib
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

EXPECTED_VERMAGIC = "4.9.337-scel SMP preempt mod_unload aarch64"
TARGET_MAX_SECTORS = 2048  # 2048 * 512 B = 1024 KiB per UASP SCSI command
KERNEL_VA_BASE = 0xFFFFFF8008080000

# Supported relocation types in Sony 4.9.337 arch/arm64/kernel/module.c:apply_relocate_add()
# with CONFIG_ARM64_ERRATUM_843419=y (275=ADR_PREL_PG_HI21 & 276=ADR_PREL_PG_HI21_NC forbidden).
SUPPORTED_RELA_NAMES: dict[int, str] = {
    0: "R_ARM_NONE",
    256: "R_AARCH64_NONE",
    257: "R_AARCH64_ABS64",
    258: "R_AARCH64_ABS32",
    259: "R_AARCH64_ABS16",
    260: "R_AARCH64_PREL64",
    261: "R_AARCH64_PREL32",
    262: "R_AARCH64_PREL16",
    263: "R_AARCH64_MOVW_UABS_G0",
    264: "R_AARCH64_MOVW_UABS_G0_NC",
    265: "R_AARCH64_MOVW_UABS_G1",
    266: "R_AARCH64_MOVW_UABS_G1_NC",
    267: "R_AARCH64_MOVW_UABS_G2",
    268: "R_AARCH64_MOVW_UABS_G2_NC",
    269: "R_AARCH64_MOVW_UABS_G3",
    270: "R_AARCH64_MOVW_SABS_G0",
    271: "R_AARCH64_MOVW_SABS_G1",
    272: "R_AARCH64_MOVW_SABS_G2",
    273: "R_AARCH64_LD_PREL_LO19",
    274: "R_AARCH64_ADR_PREL_LO21",
    277: "R_AARCH64_ADD_ABS_LO12_NC",
    278: "R_AARCH64_LDST8_ABS_LO12_NC",
    279: "R_AARCH64_TSTBR14",
    280: "R_AARCH64_CONDBR19",
    282: "R_AARCH64_JUMP26",
    283: "R_AARCH64_CALL26",
    284: "R_AARCH64_LDST16_ABS_LO12_NC",
    285: "R_AARCH64_LDST32_ABS_LO12_NC",
    286: "R_AARCH64_LDST64_ABS_LO12_NC",
    287: "R_AARCH64_MOVW_PREL_G0",
    288: "R_AARCH64_MOVW_PREL_G0_NC",
    289: "R_AARCH64_MOVW_PREL_G1",
    290: "R_AARCH64_MOVW_PREL_G1_NC",
    291: "R_AARCH64_MOVW_PREL_G2",
    292: "R_AARCH64_MOVW_PREL_G2_NC",
    293: "R_AARCH64_MOVW_PREL_G3",
    299: "R_AARCH64_LDST128_ABS_LO12_NC",
}

FORBIDDEN_ERRATUM_843419_RELAS = {
    275: "R_AARCH64_ADR_PREL_PG_HI21",
    276: "R_AARCH64_ADR_PREL_PG_HI21_NC",
}

# 54 exact struct sizes/field offsets verified against shipping A7M4 6.02 kernel binaries.
SHIPPING_ABI_CHECKS: list[tuple[str, int, str]] = [
    ("SZ_module", 0x300, "shipping .ko .gnu.linkonce.this_module"),
    ("OFF_module_name", 0x18, "shipping .ko module.name"),
    ("OFF_module_init", 0x158, "shipping .ko init_module RELA"),
    ("OFF_module_exit", 0x2B8, "shipping .ko cleanup_module RELA"),
    ("SZ_sht", 0x140, "usb-storage.ko usb_stor_host_template_init memset 0x140"),
    ("OFF_sht_module", 0x0, "usb-storage.ko stp x21, x20, [x19]"),
    ("OFF_sht_name", 0x8, "usb-storage.ko stp x21, x20, [x19]"),
    ("OFF_sht_info", 0x20, "usb-storage.ko str x6, [x19, #0x20]"),
    ("OFF_sht_queuecommand", 0x30, "usb-storage.ko stp x1, x5, [x19, #0x30]"),
    ("OFF_sht_eh_abort", 0x38, "usb-storage.ko stp x1, x5, [x19, #0x30] -> +0x38"),
    ("OFF_sht_eh_dev_rst", 0x40, "usb-storage.ko str x0, [x19, #0x40]"),
    ("OFF_sht_eh_bus_rst", 0x50, "usb-storage.ko str x4, [x19, #0x50]"),
    ("OFF_sht_slave_alloc", 0x60, "usb-storage.ko stp x3, x2, [x19, #0x60]"),
    ("OFF_sht_slave_cfg", 0x68, "usb-storage.ko stp x3, x2, [x19, #0x60]"),
    ("OFF_sht_target_alloc", 0x78, "usb-storage.ko str x1, [x19, #0x78]"),
    ("OFF_sht_show_info", 0xB0, "usb-storage.ko stp x6, x0, [x19, #0xb0]"),
    ("OFF_sht_write_info", 0xB8, "usb-storage.ko stp x6, x0, [x19, #0xb0]"),
    ("OFF_sht_proc_name", 0xD0, "usb-storage.ko str x20, [x19, #0xd0]"),
    ("OFF_sht_can_queue", 0xE0, "usb-storage.ko stp w5, w4, [x19, #0xe0]"),
    ("OFF_sht_this_id", 0xE4, "usb-storage.ko stp w5, w4, [x19, #0xe0]"),
    ("OFF_sht_sg_tablesize", 0xE8, "usb-storage.ko strh w3, [x19, #0xe8]"),
    ("OFF_sht_max_sectors", 0xEC, "usb-storage.ko str w2, [x19, #0xec]"),
    ("OFF_sht_sdev_attrs", 0x110, "usb-storage.ko str x0, [x19, #0x110]"),
    ("OFF_shost_host_no", 0x160, "usb-storage.ko show_info ldr w2, [x2, #0x160]"),
    ("OFF_shost_hostdata", 0x7A8, "usb-storage.ko show_info add x20, x2, #0x7a8"),
    ("OFF_sdev_host", 0x0, "usb-storage.ko slave_alloc ldr x20, [x19]"),
    ("OFF_sdev_q", 0x8, "usb-storage.ko max_sectors_store ldr x0, [x20, #8]"),
    ("OFF_sdev_type", 0xA0, "usb-storage.ko slave_configure ldrb w0, [x19, #0xa0]"),
    ("OFF_sdev_inquiry_len", 0xD0, "usb-storage.ko slave_alloc strb w2, [x19, #0xd0]"),
    ("OFF_sdev_sdev_bflags", 0x128, "usb-storage.ko slave_alloc ldr w0, [x19, #0x128]"),
    ("OFF_sdev_gendev", 0x190, "usb-storage.ko max_sectors_store sub x20, x20, #0x190"),
    ("OFF_q_max_hw_sectors", 0x5C8, "usb-storage.ko max_sectors_show ldr w2, [x2, #0x5c8]"),
    ("OFF_udev_speed", 0x1C, "usb-storage.ko slave_configure ldr w1, [x0, #0x1c]"),
    ("OFF_udev_product", 0x498, "usb-storage.ko show_info ldr x2, [x0, #0x498]"),
    ("OFF_udev_manufacturer", 0x4A0, "usb-storage.ko show_info ldr x2, [x0, #0x4a0]"),
    ("OFF_udev_serial", 0x4A8, "usb-storage.ko show_info ldr x2, [x0, #0x4a8]"),
    ("OFF_udev_slot_id", 0x4F0, "xhci-hcd.ko xhci_alloc_streams ldr w24, [x26, #0x4f0]"),
    ("OFF_hcd_primary", 0x200, "xhci-plat-hcd.ko ldr x19, [x19, #0x200]"),
    ("OFF_hcd_hcd_priv", 0x230, "xhci-plat-hcd.ko add x19, x19, #0x230"),
    ("OFF_xhci_shared_hcd", 0x8, "xhci-plat-hcd.ko ldr x1, [x27, #8]"),
    ("OFF_xhci_hcc_params", 0x44, "xhci-plat-hcd.ko ldr w0, [x27, #0x44]"),
    ("OFF_xhci_clk", 0x78, "xhci-plat-hcd.ko str x26, [x27, #0x78]"),
    ("OFF_xhci_xhc_state", 0x9F8, "xhci-plat-hcd.ko ldr w1, [x19, #0x9f8]"),
    ("OFF_xhci_quirks", 0xA44, "xhci-hcd.ko & xhci-plat-hcd.ko ldr w0, [x20, #0xa44]"),
    ("SZ_xhci_hcd", 0x1500, "xhci-hcd.ko xhci_init_driver mov x1, #0x1500"),
    ("SZ_hc_driver", 0x160, "xhci-hcd.ko xhci_init_driver mov x2, #0x160"),
    ("OFF_usbdrv_probe", 0x8, "usb-storage.ko .data+0x150 - 0x148"),
    ("OFF_usbdrv_disconnect", 0x10, "usb-storage.ko .data+0x158 - 0x148"),
    ("OFF_usbdrv_id_table", 0x48, "usb-storage.ko .data+0x190 - 0x148"),
    ("OFF_us_pusb_dev", 0x28, "usb-storage.ko show_info ldr x0, [x20, #0x28]"),
    ("OFF_us_fflags", 0x40, "usb-storage.ko slave_configure ldr x0, [x20, #0x40]"),
    ("OFF_us_protocol", 0x7D, "usb-storage.ko slave_configure ldrb w1, [x20, #0x7d]"),
    ("OFF_us_max_lun", 0x7E, "usb-storage.ko slave_configure strb wzr, [x20, #0x7e]"),
    ("OFF_us_scsi_name", 0xAC, "usb-storage.ko host_info 0x7a8+0xac=0x854"),
]

# Old USB-SATA bridges that must remain blacklisted/quirked in uas_usb_ids.
REQUIRED_PRESERVED_BLACKLIST_IDS: list[tuple[int, int, str]] = [
    (0x059F, 0x1061, "LaCie Rugged USB3-FW (US_FL_IGNORE_UAS)"),
    (0x090C, 0x2000, "Hiksemi External HDD (US_FL_IGNORE_UAS)"),
    (0x0984, 0x0301, "Apricorn 1.28 (US_FL_IGNORE_UAS)"),
    (0x152D, 0x0567, "JMicron JMS567 (US_FL_BROKEN_FUA)"),
    (0x17EF, 0x3899, "Thinkplus External HDD (US_FL_IGNORE_UAS)"),
    (0x2537, 0x1068, "Norelsys NS1068X (US_FL_IGNORE_UAS)"),
    (0x357D, 0x7788, "JMicron JMS566 (US_FL_IGNORE_UAS)"),
    (0x4971, 0x1012, "Hitachi External HDD (US_FL_IGNORE_UAS)"),
]

LSE_PREFIXES = (
    "cas", "swp",
    "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
    "stadd", "stclr", "steor", "stset", "stsmax", "stsmin", "stumax", "stumin",
)
FP_REG_RE = re.compile(r"\b[vqdshb][0-9]+\b")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def resolve_zig(zig_arg: str) -> Path:
    p = Path(zig_arg)
    if p.is_file():
        return p.resolve()
    found = shutil.which(zig_arg)
    if found:
        return Path(found).resolve()
    raise FileNotFoundError(f"zig executable not found: {zig_arg}")


def write_lf(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(text.replace("\r\n", "\n").encode("utf-8"))


def run_tool(args: list[str], label: str, work_dir: Path, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    zig_cache = work_dir / "zig_cache"
    zig_local_cache = work_dir / "zig_local_cache"
    tmp_dir = work_dir / "tmp"
    for d in (zig_cache, zig_local_cache, tmp_dir):
        d.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["ZIG_GLOBAL_CACHE_DIR"] = str(zig_cache)
    env["ZIG_LOCAL_CACHE_DIR"] = str(zig_local_cache)
    env["TEMP"] = str(tmp_dir)
    env["TMP"] = str(tmp_dir)
    env["TMPDIR"] = str(tmp_dir)
    proc = subprocess.run(args, capture_output=True, text=True, env=env, cwd=str(cwd) if cwd else None)
    if proc.returncode != 0:
        sys.stderr.write(f"FAIL [{label}] rc={proc.returncode}\n")
        if proc.stdout:
            sys.stderr.write(proc.stdout + "\n")
        if proc.stderr:
            sys.stderr.write(proc.stderr + "\n")
        raise RuntimeError(f"{label} failed (rc={proc.returncode})")
    if proc.stderr.strip():
        print(f"  WARN [{label}]: {proc.stderr.strip()[:800]}")
    return proc


def base_cflags(zig: Path, kdir: Path, gen_inc: Path) -> list[str]:
    gen_dir = gen_inc / "generated"
    return [
        str(zig), "cc",
        "-target", "aarch64-freestanding-none",
        "-mcpu=cortex_a53",
        "-mgeneral-regs-only",
        "-Xclang", "-target-feature", "-Xclang", "-neon",
        "-Xclang", "-target-feature", "-Xclang", "-fp-armv8",
        "-mlittle-endian",
        "-g0",
        "-fno-addrsig",
        "-nostdinc",
        "-isystem", str(zig.parent / "lib" / "include"),
        f"-I{gen_inc}",
        f"-I{gen_dir / 'uapi'}",
        f"-I{kdir / 'arch' / 'arm64' / 'include'}",
        f"-I{gen_inc / 'arch_gen'}",
        f"-I{kdir / 'arch' / 'arm64' / 'include' / 'uapi'}",
        f"-I{gen_inc / 'arch_uapi_gen'}",
        f"-I{kdir / 'include'}",
        f"-I{kdir / 'include' / 'uapi'}",
        f"-I{kdir / 'drivers' / 'scsi'}",
        "-include", str(kdir / "include" / "linux" / "kconfig.h"),
        "-D__KERNEL__",
        "-D__LINUX_ARM_ARCH__=8",
        "-DCC_HAVE_ASM_GOTO",
        "-std=gnu89",
        "-O2",
        "-fno-strict-aliasing",
        "-fno-common",
        "-fno-delete-null-pointer-checks",
        "-fno-PIE",
        "-fno-stack-protector",
        "-fno-asynchronous-unwind-tables",
        "-fno-unwind-tables",
        "-fno-omit-frame-pointer",
        "-fno-optimize-sibling-calls",
        "-Wno-unused-value",
        "-Wno-format-security",
        "-Wno-gnu",
        "-Wno-address-of-packed-member",
        "-Wno-tautological-compare",
        "-Wno-visibility",
        "-Wno-pointer-sign",
    ]


def generate_kbuild_headers(zig: Path, kdir: Path, work_dir: Path) -> dict:
    defconfig = kdir / "arch" / "arm64" / "configs" / "cxd90057_fpu_set_defconfig"
    gen_inc = work_dir / "gen_inc"
    gen_dir = gen_inc / "generated"
    obj_dir = work_dir / "obj"
    gen_dir.mkdir(parents=True, exist_ok=True)
    obj_dir.mkdir(parents=True, exist_ok=True)

    # 1. generated/autoconf.h from Sony cxd90057_fpu_set_defconfig
    lines = ["#ifndef __GENERATED_AUTOCONF_H__", "#define __GENERATED_AUTOCONF_H__"]
    config_count = 0
    for raw in defconfig.read_text(encoding="utf-8").splitlines():
        s = raw.strip()
        if not s or s.startswith("#"):
            continue
        m = re.match(r"^(CONFIG_[A-Za-z0-9_]+)=(.*)$", s)
        if not m:
            continue
        key, val = m.group(1), m.group(2)
        config_count += 1
        if val == "y":
            lines.append(f"#define {key} 1")
        elif val == "m":
            lines.append(f"#define {key}_MODULE 1")
        else:
            lines.append(f"#define {key} {val}")
    lines.append("#define CONFIG_USB_UAS_MODULE 1")
    lines.append("#endif")
    write_lf(gen_dir / "autoconf.h", "\n".join(lines) + "\n")

    # 2. generated/utsrelease.h & uapi/linux/version.h (4.9.337 -> (4<<16)|(9<<8)|255 = 264703)
    write_lf(gen_dir / "utsrelease.h", '#define UTS_RELEASE "4.9.337-scel"\n')
    write_lf(
        gen_dir / "uapi" / "linux" / "version.h",
        "#define LINUX_VERSION_CODE 264703\n"
        "#define KERNEL_VERSION(a,b,c) (((a) << 16) + ((b) << 8) + (c))\n",
    )

    # 3. generated/timeconst.h (exact kernel/time/timeconst.bc computation for HZ=100)
    hz = 100

    def fmul(b: int, n: int, d: int) -> int:
        return ((1 << b) * n + d - 1) // d

    def fadj(b: int, n: int, d: int) -> int:
        d //= math.gcd(n, d)
        return ((1 << b) * (d - 1)) // d

    def fmuls(b: int, n: int, d: int) -> int:
        s = 0
        while fmul(s, n, d) < (1 << (b - 1)):
            s += 1
        return s

    s1 = fmuls(32, 1000, hz)
    s2 = fmuls(32, hz, 1000)
    s3 = fmuls(32, 1000000, hz)
    s4 = fmuls(32, hz, 1000000)
    cd1 = math.gcd(hz, 1000)
    cd2 = math.gcd(hz, 1000000)
    cd3 = math.gcd(hz, 1000000000)
    write_lf(
        gen_dir / "timeconst.h",
        "#ifndef KERNEL_TIMECONST_H\n#define KERNEL_TIMECONST_H\n"
        "#include <linux/param.h>\n#include <linux/types.h>\n"
        f"#define HZ_TO_MSEC_MUL32 U64_C(0x{fmul(s1, 1000, hz):X})\n"
        f"#define HZ_TO_MSEC_ADJ32 U64_C(0x{fadj(s1, 1000, hz):X})\n"
        f"#define HZ_TO_MSEC_SHR32 {s1}\n"
        f"#define MSEC_TO_HZ_MUL32 U64_C(0x{fmul(s2, hz, 1000):X})\n"
        f"#define MSEC_TO_HZ_ADJ32 U64_C(0x{fadj(s2, hz, 1000):X})\n"
        f"#define MSEC_TO_HZ_SHR32 {s2}\n"
        f"#define HZ_TO_MSEC_NUM {1000 // cd1}\n#define HZ_TO_MSEC_DEN {hz // cd1}\n"
        f"#define MSEC_TO_HZ_NUM {hz // cd1}\n#define MSEC_TO_HZ_DEN {1000 // cd1}\n"
        f"#define HZ_TO_USEC_MUL32 U64_C(0x{fmul(s3, 1000000, hz):X})\n"
        f"#define HZ_TO_USEC_ADJ32 U64_C(0x{fadj(s3, 1000000, hz):X})\n"
        f"#define HZ_TO_USEC_SHR32 {s3}\n"
        f"#define USEC_TO_HZ_MUL32 U64_C(0x{fmul(s4, hz, 1000000):X})\n"
        f"#define USEC_TO_HZ_ADJ32 U64_C(0x{fadj(s4, hz, 1000000):X})\n"
        f"#define USEC_TO_HZ_SHR32 {s4}\n"
        f"#define HZ_TO_USEC_NUM {1000000 // cd2}\n#define HZ_TO_USEC_DEN {hz // cd2}\n"
        f"#define USEC_TO_HZ_NUM {hz // cd2}\n#define USEC_TO_HZ_DEN {1000000 // cd2}\n"
        f"#define HZ_TO_NSEC_NUM {1000000000 // cd3}\n#define HZ_TO_NSEC_DEN {hz // cd3}\n"
        f"#define NSEC_TO_HZ_NUM {hz // cd3}\n#define NSEC_TO_HZ_DEN {1000000000 // cd3}\n"
        "#endif\n",
    )

    # 4. Placeholder bounds.h & asm-offsets.h while compiling generators
    write_lf(gen_dir / "bounds.h", "#ifndef __LINUX_BOUNDS_H__\n#define __LINUX_BOUNDS_H__\n#endif\n")
    write_lf(gen_dir / "asm-offsets.h", "#ifndef __ASM_OFFSETS_H__\n#define __ASM_OFFSETS_H__\n#endif\n")

    # 5. arch/arm64 asm-generic wrapper headers
    gen_asm = gen_inc / "arch_gen" / "asm"
    gen_uapi_asm = gen_inc / "arch_uapi_gen" / "asm"
    gen_asm.mkdir(parents=True, exist_ok=True)
    gen_uapi_asm.mkdir(parents=True, exist_ok=True)
    for ln in (kdir / "arch" / "arm64" / "include" / "asm" / "Kbuild").read_text(encoding="utf-8").splitlines():
        m = re.match(r"\s*generic-y\s*\+=\s*(\S+)", ln)
        if m:
            hdr = m.group(1)
            write_lf(gen_asm / hdr, f"#include <asm-generic/{hdr}>\n")
    arch_uapi_existing = {p.name for p in (kdir / "arch" / "arm64" / "include" / "uapi" / "asm").glob("*.h")}
    for p in sorted((kdir / "include" / "uapi" / "asm-generic").glob("*.h")):
        if p.name not in arch_uapi_existing:
            write_lf(gen_uapi_asm / p.name, f"#include <asm-generic/{p.name}>\n")

    def extract_kbuild_defines(asm_text: str, guard: str) -> str:
        out = [f"#ifndef {guard}", f"#define {guard}"]
        for ln in asm_text.splitlines():
            m = re.search(r"->([A-Za-z0-9_]+)\s+[#$]?(-?[0-9]+)\s+(.*)", ln)
            if m:
                out.append(f"#define {m.group(1)} {m.group(2)} /* {m.group(3)} */")
        out.append("#endif")
        return "\n".join(out) + "\n"

    # 6. Compile kernel/bounds.c -> generated/bounds.h
    bounds_s = obj_dir / "bounds.s"
    run_tool(base_cflags(zig, kdir, gen_inc) + ["-S", str(kdir / "kernel" / "bounds.c"), "-o", str(bounds_s)],
             "bounds.c", work_dir)
    write_lf(gen_dir / "bounds.h", extract_kbuild_defines(bounds_s.read_text(encoding="utf-8"), "__LINUX_BOUNDS_H__"))

    # 7. Compile arch/arm64/kernel/asm-offsets.c -> generated/asm-offsets.h
    off_s = obj_dir / "asm-offsets.s"
    run_tool(
        base_cflags(zig, kdir, gen_inc) + ["-S", str(kdir / "arch" / "arm64" / "kernel" / "asm-offsets.c"), "-o", str(off_s)],
        "asm-offsets.c",
        work_dir,
    )
    write_lf(gen_dir / "asm-offsets.h", extract_kbuild_defines(off_s.read_text(encoding="utf-8"), "__ASM_OFFSETS_H__"))

    return {
        "defconfig_sha256": sha256_file(defconfig),
        "defconfig_entries": config_count,
        "asm_offsets_lines": len((gen_dir / "asm-offsets.h").read_text(encoding="utf-8").splitlines()),
    }


def stage_sources(kdir: Path, work_dir: Path) -> dict:
    stage_src = work_dir / "stage_src"
    if stage_src.exists():
        shutil.rmtree(stage_src)
    stage_src.mkdir(parents=True, exist_ok=True)

    src_dir = kdir / "drivers" / "usb" / "storage"
    copied = ("uas.c", "uas-detect.h", "unusual_uas.h", "scsiglue.h", "usb.h")
    stock_hashes = {fn: sha256_file(src_dir / fn) for fn in copied}
    for fn in copied:
        shutil.copy2(src_dir / fn, stage_src / fn)

    # Patch 1: remove ONLY the reverted 0x0bda:0x9210 RTL9210B US_FL_IGNORE_UAS blacklist entry.
    uu_path = stage_src / "unusual_uas.h"
    orig_uu_lf = uu_path.read_text(encoding="utf-8").replace("\r\n", "\n")
    target_block = (
        "/* Reported-by: Hongling Zeng <zenghongling@kylinos.cn> */\n"
        "UNUSUAL_DEV(0x0bda, 0x9210, 0x0000, 0x9999,\n"
        '\t\t"Hiksemi",\n'
        '\t\t"External HDD",\n'
        "\t\tUSB_SC_DEVICE, USB_PR_DEVICE, NULL,\n"
        "\t\tUS_FL_IGNORE_UAS),\n"
    )
    if orig_uu_lf.count(target_block) != 1:
        raise ValueError("Expected exact single 0x0bda:0x9210 block in unusual_uas.h")
    new_uu = orig_uu_lf.replace(
        target_block,
        "/* 0x0bda:0x9210 RTL9210/RTL9210B UASP blacklist removed (reverted upstream) */\n",
        1,
    )
    stock_unusual_cnt = len(re.findall(r"^UNUSUAL_DEV\(", orig_uu_lf, flags=re.M))
    staged_unusual_cnt = len(re.findall(r"^UNUSUAL_DEV\(", new_uu, flags=re.M))
    if staged_unusual_cnt != stock_unusual_cnt - 1:
        raise ValueError(f"Expected exactly 1 UNUSUAL_DEV removed: stock={stock_unusual_cnt}, staged={staged_unusual_cnt}")
    if re.search(r"UNUSUAL_DEV\s*\(\s*0x0bda\s*,\s*0x9210", new_uu, flags=re.I):
        raise ValueError("0x0bda:0x9210 still active after patch")
    write_lf(uu_path, new_uu)

    # Patch 2: set uas_host_template.max_sectors = 2048 (1024 KiB) and .use_clustering = ENABLE_CLUSTERING.
    uas_path = stage_src / "uas.c"
    orig_uas_lf = uas_path.read_text(encoding="utf-8").replace("\r\n", "\n")
    old_tpl = "\t.sg_tablesize = SG_NONE,\n\t.skip_settle_delay = 1,\n};"
    new_tpl = (
        "\t.sg_tablesize = SG_NONE,\n"
        f"\t.max_sectors = {TARGET_MAX_SECTORS},\n"
        "\t.use_clustering = ENABLE_CLUSTERING,\n"
        "\t.skip_settle_delay = 1,\n"
        "};"
    )
    if orig_uas_lf.count(old_tpl) != 1:
        raise ValueError("Expected exact uas_host_template anchor in uas.c")
    new_uas = orig_uas_lf.replace(old_tpl, new_tpl, 1)
    write_lf(uas_path, new_uas)

    uu_diff = list(difflib.unified_diff(orig_uu_lf.splitlines(), new_uu.splitlines(),
                                        fromfile="sony/unusual_uas.h", tofile="stage/unusual_uas.h", n=1))
    uas_diff = list(difflib.unified_diff(orig_uas_lf.splitlines(), new_uas.splitlines(),
                                         fromfile="sony/uas.c", tofile="stage/uas.c", n=1))
    print("=== STAGED SOURCE DIFFS (kernel tree untouched) ===")
    for ln in uu_diff + uas_diff:
        print(" ", ln)

    return {
        "stock_sha256": stock_hashes,
        "staged_unusual_uas_h_sha256": sha256_file(uu_path),
        "staged_uas_c_sha256": sha256_file(uas_path),
        "stock_unusual_dev_entries": stock_unusual_cnt,
        "staged_unusual_dev_entries": staged_unusual_cnt,
        "removed_blacklist_vid_pid": "0bda:9210",
        "uas_host_template_max_sectors": TARGET_MAX_SECTORS,
        "uas_host_template_max_sectors_kb": TARGET_MAX_SECTORS // 2,
        "uas_host_template_use_clustering": True,
    }


def compile_uas_ko(zig: Path, kdir: Path, work_dir: Path, out_ko: Path) -> Path:
    stage_src = work_dir / "stage_src"
    gen_inc = work_dir / "gen_inc"
    obj_dir = work_dir / "obj"
    uas_o = obj_dir / "uas.o"
    mod_c = obj_dir / "uas.mod.c"
    mod_o = obj_dir / "uas.mod.o"

    write_lf(
        mod_c,
        "#include <linux/module.h>\n"
        "#include <linux/vermagic.h>\n"
        "#include <linux/compiler.h>\n\n"
        "MODULE_INFO(vermagic, VERMAGIC_STRING);\n\n"
        "__visible struct module __this_module\n"
        '__attribute__((section(".gnu.linkonce.this_module"))) = {\n'
        "\t.name = KBUILD_MODNAME,\n"
        "\t.init = init_module,\n"
        "#ifdef CONFIG_MODULE_UNLOAD\n"
        "\t.exit = cleanup_module,\n"
        "#endif\n"
        "\t.arch = MODULE_ARCH_INIT,\n"
        "};\n\n"
        "static const char __module_depends[]\n"
        "__used\n"
        '__attribute__((section(".modinfo"))) =\n'
        '"depends=usb-storage,scsi_mod";\n',
    )

    mod_flags = [
        "-DMODULE",
        '-DKBUILD_BASENAME="uas"',
        '-DKBUILD_MODNAME="uas"',
        "-mcmodel=large",
    ]

    run_tool(
        base_cflags(zig, kdir, gen_inc) + mod_flags + [f"-I{stage_src}", "-c", "uas.c", "-o", str(uas_o)],
        "uas.c", work_dir, cwd=stage_src,
    )
    run_tool(
        base_cflags(zig, kdir, gen_inc) + mod_flags + ["-c", "uas.mod.c", "-o", str(mod_o)],
        "uas.mod.c", work_dir, cwd=obj_dir,
    )
    out_ko.parent.mkdir(parents=True, exist_ok=True)
    run_tool([str(zig), "ld.lld", "-r", "-EL", "--strip-debug", "-o", str(out_ko), str(uas_o), str(mod_o)],
             "ld.lld uas.ko", work_dir)
    return out_ko


def parse_elf64(data: bytes):
    assert data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 1, "Expected ELF64 little-endian"
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    assert e_type == 1 and e_machine == 183, f"Expected ET_REL(1)/EM_AARCH64(183), got {e_type}/{e_machine}"
    e_shoff, _, _, _, _, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<QIHHHHHH", data, 40)
    shdrs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
         sh_link, sh_info, sh_addralign, sh_entsize) = struct.unpack_from("<IIQQQQIIQQ", data, off)
        shdrs.append({
            "idx": i, "name_off": sh_name, "type": sh_type, "flags": sh_flags,
            "addr": sh_addr, "offset": sh_offset, "size": sh_size,
            "link": sh_link, "info": sh_info, "align": sh_addralign, "entsize": sh_entsize,
        })
    shstr = data[shdrs[e_shstrndx]["offset"]:shdrs[e_shstrndx]["offset"] + shdrs[e_shstrndx]["size"]]

    def get_str(tbl: bytes, idx: int) -> str:
        end = tbl.find(b"\x00", idx)
        return tbl[idx:end].decode("latin1") if end != -1 else tbl[idx:].decode("latin1")

    by_name = {}
    for s in shdrs:
        s["name"] = get_str(shstr, s["name_off"])
        by_name[s["name"]] = s

    syms = []
    symsec = by_name[".symtab"]
    strsec = shdrs[symsec["link"]]
    strtbl = data[strsec["offset"]:strsec["offset"] + strsec["size"]]
    for i in range(symsec["size"] // symsec["entsize"]):
        st_name, st_info, _, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", data, symsec["offset"] + i * 24)
        syms.append({
            "idx": i, "name": get_str(strtbl, st_name),
            "bind": st_info >> 4, "type": st_info & 0xF,
            "shndx": st_shndx, "value": st_value, "size": st_size,
        })
    return shdrs, by_name, syms


def get_relas(data: bytes, shdrs: list[dict], by_name: dict[str, dict], syms: list[dict], sec_name: str):
    rname = ".rela" + sec_name
    if rname not in by_name:
        return {}
    rs = by_name[rname]
    out = {}
    for i in range(rs["size"] // rs["entsize"]):
        r_off, r_info, r_add = struct.unpack_from("<QQq", data, rs["offset"] + i * 24)
        r_sym = r_info >> 32
        r_type = r_info & 0xFFFFFFFF
        sym = syms[r_sym]
        sname = sym["name"] if sym["name"] else (
            shdrs[sym["shndx"]]["name"] if sym["shndx"] < len(shdrs) else f"sec[{sym['shndx']}]"
        )
        out[r_off] = (r_type, sname, r_add, sym)
    return out


def resolve_cstr(data: bytes, by_name: dict[str, dict], sec_name: str, off: int) -> str:
    sec = by_name[sec_name]
    base = sec["offset"] + off
    end = data.find(b"\x00", base)
    return data[base:end].decode("latin1", "replace")


def extract_ko_ksymtab(ko_path: Path) -> set[str]:
    data = ko_path.read_bytes()
    shdrs, by_name, syms = parse_elf64(data)
    exported: set[str] = set()
    for ksec in ("__ksymtab", "__ksymtab_gpl"):
        if ksec not in by_name:
            continue
        ks = by_name[ksec]
        relas = get_relas(data, shdrs, by_name, syms, ksec)
        for off in range(0, ks["size"], 16):
            nam_r = relas.get(off + 8)
            if nam_r:
                _, sn, add, _ = nam_r
                exported.add(resolve_cstr(data, by_name, sn, add))
    return exported


def extract_vmlinux_ksymtab(vmlinux_path: Path) -> tuple[set[str], list[tuple[int, int, int]]]:
    """Dynamically discover all __ksymtab/__ksymtab_gpl runs in a shipping AArch64 Image."""
    vdata = vmlinux_path.read_bytes()
    if b"Linux version 4.9.337-scel" not in vdata:
        raise ValueError("vmlinux.bin banner mismatch (expected 4.9.337-scel)")

    def is_valid_entry(off: int) -> bool:
        if off < 0 or off + 16 > len(vdata):
            return False
        val_ptr, name_ptr = struct.unpack_from("<QQ", vdata, off)
        if not (KERNEL_VA_BASE <= val_ptr < KERNEL_VA_BASE + len(vdata) + 0x400000):
            return False
        if not (KERNEL_VA_BASE <= name_ptr < KERNEL_VA_BASE + len(vdata)):
            return False
        noff = name_ptr - KERNEL_VA_BASE
        end = vdata.find(b"\x00", noff, noff + 128)
        if end == -1 or end == noff:
            return False
        if noff > 0 and vdata[noff - 1] != 0:
            return False
        raw = vdata[noff:end]
        return all((48 <= b <= 57) or (65 <= b <= 90) or (97 <= b <= 122) or b == 95 for b in raw)

    anchor = b"\x00usb_alloc_streams\x00"
    pos = vdata.find(anchor)
    if pos == -1 or vdata.find(struct.pack("<Q", KERNEL_VA_BASE + pos + 1)) == -1:
        raise ValueError("Failed to confirm KERNEL_VA_BASE via usb_alloc_streams in vmlinux.bin")

    runs: list[tuple[int, int, int]] = []
    exported: set[str] = set()
    i = 0
    while i + 16 <= len(vdata):
        if is_valid_entry(i):
            j = i
            while is_valid_entry(j):
                j += 16
            cnt = (j - i) // 16
            if cnt >= 20:
                runs.append((i, j, cnt))
                for off in range(i, j, 16):
                    _, name_ptr = struct.unpack_from("<QQ", vdata, off)
                    noff = name_ptr - KERNEL_VA_BASE
                    end = vdata.find(b"\x00", noff)
                    exported.add(vdata[noff:end].decode("ascii"))
            i = j
        else:
            i += 8
    if not runs or "usb_alloc_streams" not in exported:
        raise ValueError("Failed to extract vmlinux ksymtab")
    return exported, runs


def gate1_abi_probe(zig: Path, kdir: Path, work_dir: Path) -> dict:
    gen_inc = work_dir / "gen_inc"
    obj_dir = work_dir / "obj"
    probe_c = obj_dir / "abi_probe.c"
    probe_s = obj_dir / "abi_probe.s"
    write_lf(
        probe_c,
        r'''
#include <linux/kbuild.h>
#include <linux/module.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>
#include <linux/blkdev.h>
#include <scsi/scsi_host.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi_cmnd.h>
#include "drivers/usb/host/xhci.h"
#include "drivers/usb/storage/usb.h"

void probe(void) {
    DEFINE(SZ_module, sizeof(struct module));
    DEFINE(OFF_module_name, offsetof(struct module, name));
    DEFINE(OFF_module_init, offsetof(struct module, init));
    DEFINE(OFF_module_exit, offsetof(struct module, exit));

    DEFINE(SZ_sht, sizeof(struct scsi_host_template));
    DEFINE(OFF_sht_module, offsetof(struct scsi_host_template, module));
    DEFINE(OFF_sht_name, offsetof(struct scsi_host_template, name));
    DEFINE(OFF_sht_info, offsetof(struct scsi_host_template, info));
    DEFINE(OFF_sht_queuecommand, offsetof(struct scsi_host_template, queuecommand));
    DEFINE(OFF_sht_eh_abort, offsetof(struct scsi_host_template, eh_abort_handler));
    DEFINE(OFF_sht_eh_dev_rst, offsetof(struct scsi_host_template, eh_device_reset_handler));
    DEFINE(OFF_sht_eh_bus_rst, offsetof(struct scsi_host_template, eh_bus_reset_handler));
    DEFINE(OFF_sht_slave_alloc, offsetof(struct scsi_host_template, slave_alloc));
    DEFINE(OFF_sht_slave_cfg, offsetof(struct scsi_host_template, slave_configure));
    DEFINE(OFF_sht_target_alloc, offsetof(struct scsi_host_template, target_alloc));
    DEFINE(OFF_sht_show_info, offsetof(struct scsi_host_template, show_info));
    DEFINE(OFF_sht_write_info, offsetof(struct scsi_host_template, write_info));
    DEFINE(OFF_sht_proc_name, offsetof(struct scsi_host_template, proc_name));
    DEFINE(OFF_sht_can_queue, offsetof(struct scsi_host_template, can_queue));
    DEFINE(OFF_sht_this_id, offsetof(struct scsi_host_template, this_id));
    DEFINE(OFF_sht_sg_tablesize, offsetof(struct scsi_host_template, sg_tablesize));
    DEFINE(OFF_sht_max_sectors, offsetof(struct scsi_host_template, max_sectors));
    DEFINE(OFF_sht_sdev_attrs, offsetof(struct scsi_host_template, sdev_attrs));

    DEFINE(OFF_shost_host_no, offsetof(struct Scsi_Host, host_no));
    DEFINE(OFF_shost_hostdata, offsetof(struct Scsi_Host, hostdata));

    DEFINE(OFF_sdev_host, offsetof(struct scsi_device, host));
    DEFINE(OFF_sdev_q, offsetof(struct scsi_device, request_queue));
    DEFINE(OFF_sdev_type, offsetof(struct scsi_device, type));
    DEFINE(OFF_sdev_inquiry_len, offsetof(struct scsi_device, inquiry_len));
    DEFINE(OFF_sdev_sdev_bflags, offsetof(struct scsi_device, sdev_bflags));
    DEFINE(OFF_sdev_gendev, offsetof(struct scsi_device, sdev_gendev));

    DEFINE(OFF_q_max_hw_sectors, offsetof(struct request_queue, limits.max_hw_sectors));

    DEFINE(OFF_udev_speed, offsetof(struct usb_device, speed));
    DEFINE(OFF_udev_product, offsetof(struct usb_device, product));
    DEFINE(OFF_udev_manufacturer, offsetof(struct usb_device, manufacturer));
    DEFINE(OFF_udev_serial, offsetof(struct usb_device, serial));
    DEFINE(OFF_udev_slot_id, offsetof(struct usb_device, slot_id));
    DEFINE(OFF_hcd_primary, offsetof(struct usb_hcd, primary_hcd));
    DEFINE(OFF_hcd_hcd_priv, offsetof(struct usb_hcd, hcd_priv));
    DEFINE(OFF_xhci_shared_hcd, offsetof(struct xhci_hcd, shared_hcd));
    DEFINE(OFF_xhci_hcc_params, offsetof(struct xhci_hcd, hcc_params));
    DEFINE(OFF_xhci_clk, offsetof(struct xhci_hcd, clk));
    DEFINE(OFF_xhci_quirks, offsetof(struct xhci_hcd, quirks));
    DEFINE(OFF_xhci_xhc_state, offsetof(struct xhci_hcd, xhc_state));
    DEFINE(SZ_xhci_hcd, sizeof(struct xhci_hcd));
    DEFINE(SZ_hc_driver, sizeof(struct hc_driver));
    DEFINE(SZ_usb_driver, sizeof(struct usb_driver));
    DEFINE(OFF_usbdrv_probe, offsetof(struct usb_driver, probe));
    DEFINE(OFF_usbdrv_disconnect, offsetof(struct usb_driver, disconnect));
    DEFINE(OFF_usbdrv_id_table, offsetof(struct usb_driver, id_table));
    DEFINE(OFF_us_pusb_dev, offsetof(struct us_data, pusb_dev));
    DEFINE(OFF_us_fflags, offsetof(struct us_data, fflags));
    DEFINE(OFF_us_protocol, offsetof(struct us_data, protocol));
    DEFINE(OFF_us_max_lun, offsetof(struct us_data, max_lun));
    DEFINE(OFF_us_scsi_name, offsetof(struct us_data, scsi_name));
    DEFINE(SZ_scsi_cmnd, sizeof(struct scsi_cmnd));
    DEFINE(SZ_urb, sizeof(struct urb));
}
''',
    )
    run_tool(
        base_cflags(zig, kdir, gen_inc) + [f"-I{kdir}", "-DMODULE", "-S", str(probe_c), "-o", str(probe_s)],
        "abi_probe.c", work_dir,
    )
    defs: dict[str, int] = {}
    for ln in probe_s.read_text(encoding="utf-8").splitlines():
        m = re.search(r"->([A-Za-z0-9_]+)\s+[#$]?(-?[0-9]+)", ln)
        if m:
            defs[m.group(1)] = int(m.group(2))

    mismatches = [
        {"name": name, "compiled": defs.get(name), "expected": expected, "source": src}
        for name, expected, src in SHIPPING_ABI_CHECKS
        if defs.get(name) != expected
    ]
    if mismatches:
        raise RuntimeError(f"ABI mismatches detected: {mismatches}")
    if defs.get("SZ_usb_driver") != 0xF0:
        raise RuntimeError(f"Expected sizeof(struct usb_driver)==0xf0, got {defs.get('SZ_usb_driver')}")
    return {
        "passed": True,
        "matched": len(SHIPPING_ABI_CHECKS),
        "total": len(SHIPPING_ABI_CHECKS),
        "mismatches": 0,
        "sizeof_module": f"0x{defs['SZ_module']:x}",
        "sizeof_scsi_host_template": f"0x{defs['SZ_sht']:x}",
        "sizeof_usb_driver": f"0x{defs['SZ_usb_driver']:x}",
        "sizeof_scsi_cmnd": f"0x{defs['SZ_scsi_cmnd']:x}",
        "sizeof_urb": f"0x{defs['SZ_urb']:x}",
    }


def run_8_point_audit(
    zig: Path,
    kdir: Path,
    work_dir: Path,
    ko_path: Path,
    stage_meta: dict,
    refs: dict[str, Path] | None = None,
) -> dict:
    from capstone import CS_ARCH_ARM64, CS_MODE_ARM, Cs

    data = ko_path.read_bytes()
    shdrs, by_name, syms = parse_elf64(data)

    # Gate 1: 54/54 Struct ABI Cross-Check
    g1 = gate1_abi_probe(zig, kdir, work_dir)

    # Gate 2: .gnu.linkonce.this_module exact binary layout
    tm = by_name[".gnu.linkonce.this_module"]
    raw_tm = data[tm["offset"]:tm["offset"] + tm["size"]]
    name_off = next(i for i, b in enumerate(raw_tm) if b != 0)
    name_str = raw_tm[name_off:raw_tm.find(b"\x00", name_off)].decode("latin1")
    tm_relas = get_relas(data, shdrs, by_name, syms, ".gnu.linkonce.this_module")
    assert tm["size"] == 0x300 and tm["align"] == 64
    assert name_off == 0x18 and name_str == "uas"
    assert tm_relas.get(0x158, (None, None))[0] == 257 and tm_relas[0x158][1] == "init_module"
    assert tm_relas.get(0x2B8, (None, None))[0] == 257 and tm_relas[0x2B8][1] == "cleanup_module"
    g2 = {
        "passed": True,
        "size": f"0x{tm['size']:x}",
        "align": tm["align"],
        "name_offset": f"0x{name_off:x}",
        "name": name_str,
        "init_offset": "0x158",
        "exit_offset": "0x2b8",
    }

    # Gate 3: .modinfo & forbidden sections
    ms = by_name[".modinfo"]
    modinfo = [x.decode("latin1") for x in data[ms["offset"]:ms["offset"] + ms["size"]].split(b"\x00") if x]
    assert f"vermagic={EXPECTED_VERMAGIC}" in modinfo
    assert "license=GPL" in modinfo
    assert "depends=usb-storage,scsi_mod" in modinfo
    assert "__versions" not in by_name and "__mcount_loc" not in by_name
    assert not [s["name"] for s in shdrs if "trace" in s["name"] or "ftrace" in s["name"]]
    assert not any("V0BDAP9210" in e.upper() for e in modinfo)
    g3 = {
        "passed": True,
        "vermagic": EXPECTED_VERMAGIC,
        "license": "GPL",
        "depends": "usb-storage,scsi_mod",
        "has_versions_section": False,
        "has_mcount_loc_section": False,
        "modinfo_entries": modinfo,
    }

    # Gate 4: External symbols against shipping vmlinux + scsi_mod.ko + usb-storage.ko (when provided)
    undef = sorted({s["name"] for s in syms if s["shndx"] == 0 and s["name"]})
    if refs and all(k in refs for k in ("vmlinux.bin", "scsi_mod.ko", "usb-storage.ko")):
        v_exp, v_runs = extract_vmlinux_ksymtab(refs["vmlinux.bin"])
        scsi_exp = extract_ko_ksymtab(refs["scsi_mod.ko"])
        usb_exp = extract_ko_ksymtab(refs["usb-storage.ko"])
        v_cnt = s_cnt = u_cnt = 0
        unresolved = []
        for nm in undef:
            if nm in v_exp:
                v_cnt += 1
            elif nm in scsi_exp:
                s_cnt += 1
            elif nm in usb_exp:
                u_cnt += 1
            else:
                unresolved.append(nm)
        assert not unresolved, f"Unresolved external symbols: {unresolved}"
        g4 = {
            "passed": True,
            "resolved": len(undef),
            "total": len(undef),
            "unresolved": 0,
            "by_provider": {"vmlinux": v_cnt, "scsi_mod.ko": s_cnt, "usb-storage.ko": u_cnt},
            "vmlinux_ksymtab_runs": [{"file_off": f"0x{s:x}", "file_end": f"0x{e:x}", "symbols": c} for s, e, c in v_runs],
        }
    else:
        g4 = {"passed": None, "skipped": True, "undefined_symbols_count": len(undef)}

    # Gate 5: 0 unsupported RELA types & 0 ERRATUM_843419 ADRP relocations
    rel_counts: dict[int, int] = {}
    for s in shdrs:
        if s["type"] == 4:
            for i in range(s["size"] // s["entsize"]):
                _, r_info, _ = struct.unpack_from("<QQq", data, s["offset"] + i * 24)
                rt = r_info & 0xFFFFFFFF
                rel_counts[rt] = rel_counts.get(rt, 0) + 1
    assert not [rt for rt in rel_counts if rt not in SUPPORTED_RELA_NAMES]
    assert not [rt for rt in rel_counts if rt in FORBIDDEN_ERRATUM_843419_RELAS]
    g5 = {
        "passed": True,
        "total_relocations": sum(rel_counts.values()),
        "unsupported_count": 0,
        "erratum_843419_adrp_count": 0,
        "counts_by_type": {f"{SUPPORTED_RELA_NAMES[rt]} ({rt})": cnt for rt, cnt in sorted(rel_counts.items())},
    }

    # Gate 6: Capstone scan of 100% of executable instructions
    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
    total_insns = 0
    sec_counts = {}
    for secn in (".text", ".init.text", ".exit.text"):
        if secn not in by_name:
            continue
        sec = by_name[secn]
        code = data[sec["offset"]:sec["offset"] + sec["size"]]
        assert len(code) % 4 == 0
        cnt = 0
        for insn in md.disasm(code, 0):
            cnt += 1
            m = insn.mnemonic.lower()
            if m.startswith(LSE_PREFIXES):
                raise RuntimeError(f"Forbidden LSE insn in {secn}+0x{insn.address:x}: {m} {insn.op_str}")
            if FP_REG_RE.search(insn.op_str) or m.startswith(
                ("fadd", "fsub", "fmul", "fdiv", "fmov", "fcmp", "fcvt", "movi", "dup", "ins", "umov", "smov")
            ):
                raise RuntimeError(f"Forbidden FP/NEON insn in {secn}+0x{insn.address:x}: {m} {insn.op_str}")
        assert cnt * 4 == len(code)
        sec_counts[secn] = cnt
        total_insns += cnt
    g6 = {
        "passed": True,
        "total_instructions": total_insns,
        "section_instructions": sec_counts,
        "fp_neon_violations": 0,
        "lse_violations": 0,
    }

    # Gate 7: __bug_table compatibility (12 B stride, R_AARCH64_PREL32=261)
    bt = by_name["__bug_table"]
    bt_relas = get_relas(data, shdrs, by_name, syms, "__bug_table")
    assert bt["size"] % 12 == 0 and bt_relas and all(r[0] == 261 for r in bt_relas.values())
    g7: dict = {
        "passed": True,
        "entries": bt["size"] // 12,
        "entry_bytes": 12,
        "rela_type": "R_AARCH64_PREL32 (261)",
    }
    if refs and "xhci-hcd.ko" in refs:
        xdata = refs["xhci-hcd.ko"].read_bytes()
        xshdrs, xby, xsyms = parse_elf64(xdata)
        xbt = xby["__bug_table"]
        xbt_relas = get_relas(xdata, xshdrs, xby, xsyms, "__bug_table")
        assert xbt["size"] % 12 == 0 and xbt_relas and all(r[0] == 261 for r in xbt_relas.values())
        g7["shipping_xhci_entries"] = xbt["size"] // 12

    # Gate 8: uas_host_template (0x140, .max_sectors=2048, .use_clustering=1), uas_driver (0xf0), uas_usb_ids
    dsec = by_name[".data"]
    ht_sym = next(s for s in syms if s["name"] == "uas_host_template")
    drv_sym = next(s for s in syms if s["name"] == "uas_driver")
    ids_sym = next(s for s in syms if s["name"] in ("uas_usb_ids", "__mod_usb__uas_usb_ids_device_table"))
    drelas = get_relas(data, shdrs, by_name, syms, ".data")

    assert ht_sym["size"] == 0x140 and drv_sym["size"] == 0xF0
    ht_off = dsec["offset"] + ht_sym["value"]
    max_sec, = struct.unpack_from("<I", data, ht_off + 0xEC)
    sg_tbl, = struct.unpack_from("<H", data, ht_off + 0xE8)
    this_id, = struct.unpack_from("<i", data, ht_off + 0xE4)
    ht_bitflags, = struct.unpack_from("<B", data, ht_off + 0x100)
    assert max_sec == TARGET_MAX_SECTORS and sg_tbl == 0 and this_id == -1 and ht_bitflags == 0x50

    sec_addr_to_sym: dict[tuple[str, int], str] = {}
    for sym in syms:
        if sym["shndx"] != 0 and sym["shndx"] < len(shdrs) and sym["name"] and sym["type"] in (1, 2):
            sec_addr_to_sym[(shdrs[sym["shndx"]]["name"], sym["value"])] = sym["name"]

    drv_callbacks: dict[str, str] = {}
    for off, (_, sn, add, _) in sorted(drelas.items()):
        if drv_sym["value"] <= off < drv_sym["value"] + drv_sym["size"]:
            rel_off = f"+0x{off - drv_sym['value']:02x}"
            if sn.startswith(".rodata") and ".str" in sn:
                drv_callbacks[rel_off] = f"{sn}+0x{add:x} ({resolve_cstr(data, by_name, sn, add)!r})"
            elif (sn, add) in sec_addr_to_sym:
                drv_callbacks[rel_off] = sec_addr_to_sym[(sn, add)]
            else:
                drv_callbacks[rel_off] = f"{sn}+0x{add:x}" if add else sn

    expected_drv_slots = {
        "+0x08": "uas_probe",
        "+0x10": "uas_disconnect",
        "+0x20": "uas_suspend",
        "+0x28": "uas_resume",
        "+0x30": "uas_reset_resume",
        "+0x38": "uas_pre_reset",
        "+0x40": "uas_post_reset",
        "+0x48": "__mod_usb__uas_usb_ids_device_table",
        "+0xb0": "uas_shutdown",
    }
    assert "'uas'" in drv_callbacks.get("+0x00", "")
    for slot_off, req_sym in expected_drv_slots.items():
        assert drv_callbacks.get(slot_off) == req_sym

    assert ids_sym["size"] % 32 == 0
    ids_off = dsec["offset"] + ids_sym["value"]
    ids_cnt = ids_sym["size"] // 32
    assert ids_cnt == stage_meta["staged_unusual_dev_entries"] + 3

    vid_pids_present: set[tuple[int, int]] = set()
    found_uas_class = False
    found_bulk_class = False
    for i in range(ids_cnt):
        ent = data[ids_off + i * 32:ids_off + (i + 1) * 32]
        _, vid, pid = struct.unpack_from("<HHH", ent, 0)
        icls, isub, iproto = struct.unpack_from("<BBB", ent, 13)
        if vid or pid:
            vid_pids_present.add((vid, pid))
        if icls == 8 and isub == 6 and iproto == 0x62:
            found_uas_class = True
        if icls == 8 and isub == 6 and iproto == 0x50:
            found_bulk_class = True

    assert (0x0BDA, 0x9210) not in vid_pids_present
    assert found_uas_class and found_bulk_class
    preserved_ok = []
    for vid, pid, _ in REQUIRED_PRESERVED_BLACKLIST_IDS:
        assert (vid, pid) in vid_pids_present
        preserved_ok.append(f"{vid:04x}:{pid:04x}")

    g8 = {
        "passed": True,
        "uas_host_template_size": f"0x{ht_sym['size']:x}",
        "uas_host_template_max_sectors": max_sec,
        "uas_host_template_max_sectors_kb": max_sec // 2,
        "uas_host_template_use_clustering": True,
        "uas_host_template_bitflags_0x100": f"0x{ht_bitflags:02x}",
        "uas_driver_size": f"0x{drv_sym['size']:x}",
        "uas_driver_callbacks": drv_callbacks,
        "uas_usb_ids_entries": ids_cnt,
        "rtl9210_0bda_9210_absent": True,
        "msc_bot_08_06_50_present": found_bulk_class,
        "msc_uas_08_06_62_present": found_uas_class,
        "preserved_old_sata_blacklists_verified": preserved_ok,
    }

    audits = {
        "gate1_abi_struct_layout": g1,
        "gate2_this_module": g2,
        "gate3_modinfo_sections": g3,
        "gate4_external_symbols": g4,
        "gate5_elf_relas": g5,
        "gate6_instruction_scan": g6,
        "gate7_bug_table": g7,
        "gate8_data_and_usb_ids": g8,
    }
    passed = sum(1 for g in audits.values() if g.get("passed") is True)
    return {"gates_passed": passed, "gates_total": len(audits), "audits": audits}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build & 8-gate audit Sony A7M4 4.9.337-scel uas.ko")
    ap.add_argument("--kernel-dir", type=Path, required=True, help="Read-only Sony A7M4 4.9.337-scel Linux kernel source tree")
    ap.add_argument("--output", type=Path, default=Path("output/usb-ssd-recording/kmod/uas.ko"))
    ap.add_argument("--work-dir", type=Path, default=Path("output/usb-ssd-recording/uas_build"))
    ap.add_argument("--zig", default="zig", help="Path to zig 0.14+ executable (default: zig in PATH)")
    ap.add_argument("--vmlinux", type=Path, help="Optional extracted baseline A7M4 vmlinux.bin for Gate 4 ksymtab audit")
    ap.add_argument("--scsi-mod", type=Path, help="Optional extracted baseline A7M4 scsi_mod.ko for Gate 4 ksymtab audit")
    ap.add_argument("--usb-storage", type=Path, help="Optional extracted baseline A7M4 usb-storage.ko for Gate 4 ksymtab audit")
    ap.add_argument("--xhci-hcd", type=Path, help="Optional extracted baseline A7M4 xhci-hcd.ko for Gate 7 __bug_table cross-check")
    ap.add_argument("--report", type=Path, help="Optional JSON audit report path")
    ap.add_argument("--clean", action="store_true", help="Clean --work-dir before building")
    ap.add_argument("--verify-only", action="store_true", help="Audit existing --output uas.ko without rebuilding")
    args = ap.parse_args(argv)

    zig = resolve_zig(args.zig)
    kdir = args.kernel_dir.resolve()
    defconfig = kdir / "arch" / "arm64" / "configs" / "cxd90057_fpu_set_defconfig"
    if not kdir.is_dir() or not defconfig.is_file():
        raise FileNotFoundError(f"Sony A7M4 kernel tree / defconfig not found under {kdir}")

    work_dir = args.work_dir.resolve()
    if args.clean and work_dir.exists():
        shutil.rmtree(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)

    src_dir = kdir / "drivers" / "usb" / "storage"
    pre_hashes = {fn: sha256_file(src_dir / fn) for fn in ("uas.c", "uas-detect.h", "unusual_uas.h", "scsiglue.h", "usb.h")}

    kbuild_meta = generate_kbuild_headers(zig, kdir, work_dir)
    stage_meta = stage_sources(kdir, work_dir)

    out_ko = args.output.resolve()
    if args.verify_only:
        if not out_ko.is_file():
            raise FileNotFoundError(f"Missing {out_ko}; run without --verify-only first")
    else:
        compile_uas_ko(zig, kdir, work_dir, out_ko)

    refs: dict[str, Path] = {}
    if args.vmlinux:
        refs["vmlinux.bin"] = args.vmlinux.resolve()
    if args.scsi_mod:
        refs["scsi_mod.ko"] = args.scsi_mod.resolve()
    if args.usb_storage:
        refs["usb-storage.ko"] = args.usb_storage.resolve()
    if args.xhci_hcd:
        refs["xhci-hcd.ko"] = args.xhci_hcd.resolve()

    audit = run_8_point_audit(zig, kdir, work_dir, out_ko, stage_meta, refs=refs or None)

    post_hashes = {fn: sha256_file(src_dir / fn) for fn in ("uas.c", "uas-detect.h", "unusual_uas.h", "scsiglue.h", "usb.h")}
    if pre_hashes != post_hashes:
        raise RuntimeError("Kernel source tree was unexpectedly modified")

    ko_data = out_ko.read_bytes()
    manifest = {
        "status": "PASS_UAS_KMOD_4_9_337_SCEL_ABI_AUDIT",
        "module_name": "uas",
        "target_install_path": "/usr/kmod/uas.ko",
        "uas_ko_bytes": len(ko_data),
        "uas_ko_sha256": sha256_bytes(ko_data),
        "kernel_target": {
            "utsrelease": "4.9.337-scel",
            "vermagic": EXPECTED_VERMAGIC,
            "defconfig": "arch/arm64/configs/cxd90057_fpu_set_defconfig",
            "defconfig_sha256": kbuild_meta["defconfig_sha256"],
            "defconfig_entries": kbuild_meta["defconfig_entries"],
            "kernel_tree_untouched": True,
        },
        "staged_patches": stage_meta,
        "gates_passed": audit["gates_passed"],
        "gates_total": audit["gates_total"],
        "audits": audit["audits"],
    }
    if args.report:
        write_lf(args.report, json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
    print(f"BUILT_UAS_KMOD bytes={len(ko_data)} sha256={manifest['uas_ko_sha256']} gates={audit['gates_passed']}/{audit['gates_total']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
