#!/usr/bin/env python3
"""Standalone CLI builder for Stage 1C appFw.so (USB SSD menu + Waveform V2 + Histogram Level Overlay) & 34 shared UXC banks.

Layers cleanly onto a unified A7M4 main appFw.so (with 28 PHDRs @ 0x5f60000 and
MAIN_704 OpenGate / 4K60 FF / LUT / DCAL segments) and extends all 34 shared
string_*.uxc banks with 35 localized strings:
  - 0x0204E8A5..0x0204E8BF (27 strings): Method 19 External USB-C SSD Recording
  - 0x0204E8C0..0x0204E8C7 (8 strings): Method 20 Real-Time Exposure Waveform V2 &
    Histogram Level Overlay (ported from Hearts-Ace/sony-a7r5-custom-firmware)

Appends PH[28] RX (va=0x9400000, off=0x5fc0000) and PH[29] RW (va=0x9420000,
off=0x5fe0000) with zero custom OSD/popup hooks and zero added/removed .rela.dyn
entries:
  - Setup > USB (Group 0x3d @ 0x510c5a8, count 6 -> 9, all 7 visible rows fit on 1 page):
      [5] MID 0x45d (USB SSD Recording): On/Off toggle + global interlock on MID 1113/1120/1121
      [6] MID 0x45c (USB SSD Target Slot): Slot 1 / Slot 2 selector
      [7] MID 0x45b (USB SSD Name): inline read-only row (non-clickable via 0x4cf, live ${v1} via 0x1c07fd0)
      [8] MID 0x45e (USB Link Speed): inline read-only row (non-clickable via 0x4cf, exclusive opts 0x405fbf0)
  - Setup > Display Option (Group 0x3a):
      [11] MID 0x443 (Waveform Display, apid 0x081b): LiveView real-time exposure waveform V2 toggle
      [12] MID 0x446 (Level on Histogram, apid 0x081d, swapped with dormant MID 0x444): EVF/LCD level overlay
  - Preserves MID 0x461 (USB Power Supply) shared stock option array 0x3ff9070 ("On"/"Off").
  - Single-port PC USB MSC fix: hooks 0x1c14cb0 / 0x1c14b90 for dual-port probe id == 0x449 -> 0.
  - Menu stay-open on media mount/unmount: hooks 4 sole callers of 0x1b97d78.
  - Warm Suspend/Resume power hooks: vtables 0x59cd9f8 / 0x59cdb10 / 0x59cdac0.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
WFM2_DIR = HERE.parent / "exposure-waveform-v2"

RX_VA, RX_OFF, RX_MAX = 0x09400000, 0x05FC0000, 0x20000
RW_VA, RW_OFF, RW_MAX = 0x09420000, 0x05FE0000, 0x40000

FORBIDDEN_LSE_PREFIXES = (
    "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
    "stadd", "stclr", "steor", "stset", "swp", "cas",
)

COMPILE_FLAGS = [
    "-target", "aarch64-freestanding-none",
    "-mcpu=cortex_a53-neon-fp_armv8",
    "-mgeneral-regs-only",
    "-mno-outline-atomics",
    "-mstrict-align",
    "-mbranch-protection=none",
    "-fpie",
    "-Os",
    "-g",
    "-std=c11",
    "-Wall", "-Wextra", "-Werror",
    "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
    "-fno-strict-aliasing", "-fno-sanitize=all",
    "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
    "-fvisibility=hidden",
]

# Waveform V2 AP renderer passes float arguments to ux::gfxeng PLT calls (vec2/set_rect_size),
# so it enables ARMv8.0 FP on Cortex-A53 while still banning LSE atomics, jump tables & ABS relocs.
WFM2_COMPILE_FLAGS = [
    "-target", "aarch64-freestanding-none",
    "-mcpu=cortex_a53",
    "-mno-outline-atomics",
    "-mstrict-align",
    "-mbranch-protection=none",
    "-fpie",
    "-Os",
    "-g",
    "-std=c11",
    "-Wall", "-Wextra", "-Werror",
    "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
    "-fno-strict-aliasing", "-fno-sanitize=all",
    "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
    "-fno-jump-tables",
    "-fvisibility=hidden",
]

LINK_FLAGS = [
    "-target", "aarch64-freestanding-none",
    "-nostdlib", "-static",
    "-Wl,-no-pie", "-Wl,--build-id=none",
]

FORBIDDEN_OBJ_RELOCS = {257, 258, 259, 311, 312, 1027}  # ABS64/32/16, GOT_PAGE/LO12, RELATIVE

# 27 localized shared UXC string IDs (slots 2213..2239, immediately after Method 18's 0x0204E8A4)
USB_UXC_STRINGS: dict[int, dict[str, str]] = {
    0x0204E8A5: {"sc": "USB硬盘外录", "tc": "USB硬碟外錄", "en": "USB SSD Recording"},
    0x0204E8A6: {
        "sc": "开启后通过USB-C口接管机身插槽以录制照片与视频，同时禁用其他USB选项。",
        "tc": "開啟後透過USB-C埠接管機身插槽以錄製相片與影片，同時停用其他USB選項。",
        "en": "Record photos/movies to an external USB-C SSD and disable other USB options.",
    },
    0x0204E8A7: {"sc": "开", "tc": "開", "en": "On"},
    0x0204E8A8: {
        "sc": "开启USB硬盘外录，自动识别外置USB-C固态硬盘。",
        "tc": "開啟USB硬碟外錄，自動辨識外接USB-C固態硬碟。",
        "en": "Enable USB SSD recording and auto-detect external USB-C SSD.",
    },
    0x0204E8A9: {"sc": "关", "tc": "關", "en": "Off"},
    0x0204E8AA: {
        "sc": "安全卸载USB硬盘并恢复原厂USB连接模式、LUN与电源供给设置。",
        "tc": "安全卸載USB硬碟並恢復原廠USB連線模式、LUN與電源供應設定。",
        "en": "Safely eject USB SSD and restore stock USB settings.",
    },
    0x0204E8AB: {
        "sc": "USB硬盘外录开启时不可更改。",
        "tc": "USB硬碟外錄開啟時無法變更。",
        "en": "Unavailable while USB SSD\nRecording is On.",
    },
    0x0204E8AC: {"sc": "USB硬盘名称", "tc": "USB硬碟名稱", "en": "USB SSD Name"},
    0x0204E8AD: {
        "sc": "显示当前已连接外置USB硬盘的设备名称。",
        "tc": "顯示目前所連接外接USB硬碟的裝置名稱。",
        "en": "Displays the connected external USB SSD name.",
    },
    0x0204E8AE: {
        "sc": "请先开启USB硬盘外录。",
        "tc": "請先開啟USB硬碟外錄。",
        "en": "Enable USB SSD Recording first.",
    },
    0x0204E8AF: {"sc": "未连接", "tc": "未連線", "en": "Not Connected"},
    0x0204E8B0: {"sc": "已连接", "tc": "已連線", "en": "Connected"},
    0x0204E8B1: {"sc": "连接中", "tc": "連線中", "en": "Linking"},
    0x0204E8B2: {"sc": "已弹出", "tc": "已退出", "en": "Ejected"},
    0x0204E8B3: {"sc": "USB硬盘接管插槽", "tc": "USB硬碟接管插槽", "en": "USB SSD Target Slot"},
    0x0204E8B4: {
        "sc": "选择由外接USB硬盘虚拟接管的机身存储卡插槽。",
        "tc": "選擇由外接USB硬碟虛擬接管的機身記憶卡插槽。",
        "en": "Select which camera card slot the external USB SSD takes over.",
    },
    0x0204E8B5: {"sc": "插槽1", "tc": "插槽1", "en": "Slot 1"},
    0x0204E8B6: {
        "sc": "由USB硬盘接管插槽1，插槽2可继续使用内置SD卡。",
        "tc": "由USB硬碟接管插槽1，插槽2可繼續使用內建SD卡。",
        "en": "Assign USB SSD to Slot 1; Slot 2 stays usable for internal SD.",
    },
    0x0204E8B7: {"sc": "插槽2", "tc": "插槽2", "en": "Slot 2"},
    0x0204E8B8: {
        "sc": "由USB硬盘接管插槽2，插槽1可继续使用内置存储卡。",
        "tc": "由USB硬碟接管插槽2，插槽1可繼續使用內建記憶卡。",
        "en": "Assign USB SSD to Slot 2; Slot 1 stays usable for internal card.",
    },
    0x0204E8B9: {"sc": "USB连接速率", "tc": "USB連線速率", "en": "USB Link Speed"},
    0x0204E8BA: {
        "sc": "显示当前外置USB硬盘的USB连接速率。",
        "tc": "顯示目前外接USB硬碟的USB連線速率。",
        "en": "Displays the current USB link speed of the external SSD.",
    },
    0x0204E8BB: {"sc": "${v1}", "tc": "${v1}", "en": "${v1}"},
    0x0204E8BC: {"sc": "-", "tc": "-", "en": "-"},
    0x0204E8BD: {"sc": "10 Gbps", "tc": "10 Gbps", "en": "10 Gbps"},
    0x0204E8BE: {"sc": "5 Gbps", "tc": "5 Gbps", "en": "5 Gbps"},
    0x0204E8BF: {"sc": "480 Mbps", "tc": "480 Mbps", "en": "480 Mbps"},
    # 8 localized native strings for Method 20: Waveform V2 (MID 0x0443) & Histogram Level Overlay (MID 0x0446)
    # Ported from Hearts-Ace/sony-a7r5-custom-firmware into native A7M4 UXC banks (0x0204E8C0..0x0204E8C7).
    0x0204E8C0: {
        "sc": "波形图显示",
        "tc": "波形圖顯示",
        "ja": "波形モニター表示",
        "en": "Waveform Display",
    },
    0x0204E8C1: {
        "sc": "开启后使用实时测光波形图替换取景直方图显示。",
        "tc": "開啟後使用即時測光波形圖替換取景直方圖顯示。",
        "ja": "ライブビューのヒストグラムを波形モニター表示に切り替えます。",
        "en": "Replaces the Live View histogram with a real-time exposure waveform.",
    },
    0x0204E8C2: {
        "sc": "以实时曝光波形图替代取景直方图显示。",
        "tc": "以即時曝光波形圖替代取景直方圖顯示。",
        "ja": "ヒストグラムの代わりに波形モニターを表示します。",
        "en": "Displays the real-time exposure waveform instead of the histogram.",
    },
    0x0204E8C3: {
        "sc": "保持原厂直方图显示样式。",
        "tc": "保持原廠直方圖顯示樣式。",
        "ja": "標準のヒストグラムを表示します。",
        "en": "Displays the standard camera histogram.",
    },
    0x0204E8C4: {
        "sc": "直方图水平线",
        "tc": "直方圖水平線",
        "ja": "ヒストグラム水準器",
        "en": "Level on Histogram",
    },
    0x0204E8C5: {
        "sc": "开启后在直方图和波形图取景界面同时显示电子水平仪。",
        "tc": "開啟後在直方圖和波形圖取景介面同時顯示電子水平儀。",
        "ja": "ヒストグラム／波形モニター表示時に電子水準器を同時表示します。",
        "en": "Displays the digital level gauge together with the histogram and waveform.",
    },
    0x0204E8C6: {
        "sc": "在直方图和波形图界面叠加显示电子水平仪。",
        "tc": "在直方圖和波形圖介面疊加顯示電子水平儀。",
        "ja": "ヒストグラムおよび波形モニター画面に電子水準器を重ねて表示します。",
        "en": "Overlays the digital level gauge on both histogram and waveform views.",
    },
    0x0204E8C7: {
        "sc": "仅在水平仪显示模式下显示电子水平仪。",
        "tc": "僅在水平儀顯示模式下顯示電子水平儀。",
        "ja": "電子水準器は水準器表示モードでのみ表示します。",
        "en": "Shows the digital level gauge only in level display mode.",
    },
}


def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def resolve_zig(zig_arg: str) -> str:
    p = Path(zig_arg)
    if p.is_file():
        return str(p)
    found = shutil.which(zig_arg)
    if found:
        return found
    raise FileNotFoundError(f"zig executable not found: {zig_arg}")


def encode_branch(pc: int, target: int, link: bool) -> bytes:
    delta = target - pc
    assert (delta & 3) == 0, f"unaligned branch {pc:#x} -> {target:#x}"
    imm26 = delta >> 2
    assert -(1 << 25) <= imm26 < (1 << 25), f"branch out of range {pc:#x} -> {target:#x}"
    op = 0x94000000 if link else 0x14000000
    return struct.pack("<I", op | (imm26 & 0x03FFFFFF))


def decode_branch_target(word: int, pc: int) -> int:
    if (word & 0x7C000000) != 0x14000000:
        raise ValueError(f"Not a B/BL instruction @ {pc:#x}: {word:#010x}")
    imm26 = word & 0x03FFFFFF
    if imm26 & (1 << 25):
        imm26 -= 1 << 26
    return pc + (imm26 << 2)


def va_to_off(loads: list[tuple[int, int, int]], va: int, size: int = 4) -> int:
    for off, v, fsz in loads:
        if v <= va and va + size <= v + fsz:
            return off + (va - v)
    raise KeyError(f"VA {va:#x} (+{size}) not mapped in any PT_LOAD")


def _uxc_first_id(data: bytes, count: int, base: int) -> int:
    block_shift = struct.unpack_from("<H", data, 10)[0]
    if block_shift != 0:
        return 0x1E000000 + (block_shift << 13)
    for idx in range(count):
        w = struct.unpack_from("<H", data, 16 + 2 * idx)[0]
        if w != 0xFFFF:
            return struct.unpack_from("<I", data, base + 4 * w)[0] - idx
    return 0x1E000000


def parse_uxc(data: bytes) -> dict[int, str]:
    """Parse an indexed Sony UXC string bank (uxc\\x07 or UXC\\x00) into {public_sid: text}."""
    if len(data) < 16 or data[:4] not in (b"uxc\x07", b"UXC\x00"):
        raise ValueError(f"Unexpected UXC header: {data[:4]!r}")
    h3 = struct.unpack_from("<I", data, 12)[0]
    count = h3 & 0x1FFF
    base = 16 + ((h3 >> 11) & 0x7FFC)
    if not (0 < count <= 0x2000 and base == ((16 + 2 * count + 3) & ~3)):
        raise ValueError(f"Invalid UXC layout: count={count}, base={base}")
    first = _uxc_first_id(data, count, base)
    out: dict[int, str] = {}
    for idx in range(count):
        w = struct.unpack_from("<H", data, 16 + 2 * idx)[0]
        if w == 0xFFFF:
            continue
        start = base + 4 * w
        end = data.find(b"\x00", start + 4)
        if end < start + 4:
            raise ValueError(f"Unterminated UXC string at slot {idx}")
        stored_id = struct.unpack_from("<I", data, start)[0]
        if stored_id != first + idx:
            raise ValueError(f"UXC ID mismatch at slot {idx}: {stored_id:#x} != {first + idx:#x}")
        out[stored_id - 0x1C000000] = data[start + 4:end].decode("utf-8")
    return out


def append_uxc_strings(data: bytes, additions: dict[int, str]) -> bytes:
    """Append new string IDs to an indexed Sony UXC bank with exact libObj.so odd/even h3 encoding."""
    if len(data) < 16 or data[:4] not in (b"uxc\x07", b"UXC\x00"):
        raise ValueError(f"Unexpected UXC header: {data[:4]!r}")
    hdr_b0_12 = data[:12]
    h3 = struct.unpack_from("<I", data, 12)[0]
    count = h3 & 0x1FFF
    base = 16 + ((h3 >> 11) & 0x7FFC)
    if not (0 < count <= 0x2000 and base == ((16 + 2 * count + 3) & ~3)):
        raise ValueError(f"Invalid UXC layout: count={count}, base={base}")
    first = _uxc_first_id(data, count, base)

    records: dict[int, bytes] = {}
    for idx in range(count):
        w = struct.unpack_from("<H", data, 16 + 2 * idx)[0]
        if w == 0xFFFF:
            continue
        start = base + 4 * w
        end = data.find(b"\x00", start + 4)
        if end < start + 4:
            raise ValueError(f"Unterminated UXC string at slot {idx}")
        stored_id = struct.unpack_from("<I", data, start)[0]
        if stored_id != first + idx:
            raise ValueError(f"UXC ID mismatch at slot {idx}")
        records[idx] = data[start + 4:end]

    max_idx = count - 1
    for sid, text in sorted(additions.items()):
        stored_id = sid + 0x1C000000
        idx = stored_id - first
        if not (0 <= idx < 0x2000):
            raise ValueError(f"SID {sid:#x} maps to out-of-range slot {idx}")
        if idx in records:
            raise ValueError(f"SID {sid:#x} (slot {idx}) already occupied")
        records[idx] = text.encode("utf-8")
        if idx > max_idx:
            max_idx = idx

    new_count = max_idx + 1
    new_base = (16 + 2 * new_count + 3) & ~3
    new_h3 = ((new_base - 16) << 11) | new_count
    assert (new_h3 & 0x1FFF) == new_count and (16 + ((new_h3 >> 11) & 0x7FFC)) == new_base

    index_tbl = [0xFFFF] * new_count
    payload = bytearray()
    for idx in sorted(records):
        word_off = len(payload) >> 2
        if word_off >= 0xFFFF:
            raise ValueError(f"UXC payload overflow at slot {idx}")
        index_tbl[idx] = word_off
        rec = struct.pack("<I", first + idx) + records[idx] + b"\x00"
        rec += bytes((-len(rec)) & 3)
        payload.extend(rec)

    out = bytearray(hdr_b0_12)
    out.extend(struct.pack("<I", new_h3))
    for w in index_tbl:
        out.extend(struct.pack("<H", w))
    out.extend(bytes(new_base - len(out)))
    out.extend(payload)
    return bytes(out)


def extend_usb_uxc_bank(data: bytes, filename: str) -> bytes:
    """Append the 35 localized Method 19 + Method 20 strings (0x0204E8A5..0x0204E8C7) to a shared string_*.uxc bank."""
    if "simplifiedchinese" in filename:
        lang = "sc"
    elif "traditionalchinese" in filename:
        lang = "tc"
    elif "japanese" in filename:
        lang = "ja"
    else:
        lang = "en"
    additions = {sid: tr.get(lang, tr["en"]) for sid, tr in USB_UXC_STRINGS.items()}
    return append_uxc_strings(data, additions)


def discover_chain_targets(raw: bytes, ef, loads: list[tuple[int, int, int]]) -> tuple[dict[str, int], list[int]]:
    """Discover existing MAIN_704 chain targets directly from the input appFw.so."""
    def get_u32(va: int) -> int:
        return struct.unpack("<I", raw[va_to_off(loads, va, 4):va_to_off(loads, va, 4) + 4])[0]

    rela = ef.get_section_by_name(".rela.dyn")
    rela_map = {}
    for r_off, r_type, r_add in struct.iter_unpack("<QQq", rela.data()):
        if r_off in (0x5886690, 0x5886668) and r_type == 1027:
            rela_map[r_off] = r_add

    chain = {
        "main_inhibit_caution_get_data": decode_branch_target(get_u32(0x1922420), 0x1922420),
        "main_inhibit_caution_clear": rela_map.get(0x5886668, 0x1922274),
        "main_dcal_menu_commit_bypass": decode_branch_target(get_u32(0x50BBEC4), 0x50BBEC4),
        "main_custcl_disabled_caution": decode_branch_target(get_u32(0x1C0EC78), 0x1C0EC78),
    }
    if 0x5886690 in rela_map and rela_map[0x5886690] != chain["main_inhibit_caution_get_data"]:
        raise ValueError(
            f"Inconsistent inhibit_caution_get_data: branch={chain['main_inhibit_caution_get_data']:#x} "
            f"vs vtable={rela_map[0x5886690]:#x}"
        )

    # Locate the 4 MPR recording-callback BL sites inside MAIN_704's RX segment (if present)
    mpr_sites: list[int] = []
    mpr_target = 0x1922274  # harmless fallback if MPR callback tracing is absent
    known_sets = (
        (0x93A1070, [0x93A14D8, 0x93A15C0, 0x93A1634, 0x93A16A8]),  # full-log MAIN_704 (628)
        (0x93A026C, [0x93A06DC, 0x93A0750, 0x93A07C4, 0x93A0838]),  # lean MAIN_704 (601/621)
    )
    for tgt, pcs in known_sets:
        try:
            if all(decode_branch_target(get_u32(pc), pc) == tgt for pc in pcs):
                mpr_target = tgt
                mpr_sites = pcs
                break
        except (KeyError, ValueError):
            continue
    chain["main_trace_mpr_callback"] = mpr_target
    return chain, mpr_sites


def compile_stage1c_module(zig_exe: str, work_dir: Path, chain_targets: dict[str, int]) -> tuple[bytes, int, dict[str, int]]:
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
    from elftools.elf.elffile import ELFFile

    work_dir.mkdir(parents=True, exist_ok=True)
    ld_path = work_dir / "usb_ssd_ap.ld"
    elf_path = work_dir / "usb_ssd_ap.elf"

    bindings = {
        "native_inhibit_caution_set": 0x19225E4,
        "stock_inhibit_caution_clear": 0x1922274,
        "native_caution_mgr_ptr": 0x75AABB8,
        "stock_get_menu_value_text": 0x1C07FD0,
        "stock_is_supported_inner": 0x1C03EC4,
        "stock_is_visible_inner": 0x1C0EFD4,
        "stock_media_other_open_screen": 0x1B97D78,
        "stock_sequence_power_off_run": 0x34B84B0,
        "stock_sequence_power_on_run": 0x34BA5C0,
        "stock_sequence_power_off_cancel_run": 0x34BA328,
        "stock_leaf_1113_disabled": 0x1C4C894,
        "stock_leaf_1120_disabled": 0x1C4C7B4,
        "stock_leaf_1121_disabled": 0x1C4C204,
        "stock_leaf_1113_addr": 0x59112E8,
        "stock_leaf_1120_addr": 0x5909580,
        "stock_leaf_1121_addr": 0x5907770,
        "stock_leaf_caution_epilogue": 0x1C0EC2C,
        "usb_menu_045d_leaf_va": 0x594E548,
        "usb_menu_045c_leaf_va": 0x596B110,
        "usb_menu_045b_leaf_va": 0x596B050,
        "usb_menu_045e_leaf_va": 0x5960400,
        "usb_menu_commit_skip_ret": 0x1C15604,
        # Waveform V2 + Histogram Level Overlay A7M4 6.02 PLT & BSS bindings
        "ap_plt_memcpy": 0x017151A0,
        "ap_plt_init_sprite": 0x01716110,
        "ap_plt_vec2_init": 0x017162F0,
        "ap_plt_set_rect_pos": 0x01716380,
        "ap_plt_set_rect_size": 0x017176D0,
        "ap_plt_ccolor_init": 0x01715D30,
        "ap_plt_set_rect_color": 0x01715A70,
        "ap_plt_osal_alloc": 0x01718130,
        "ap_plt_osal_send": 0x017169C0,
        "ap_plt_osal_free": 0x01718450,
        "ap_plt_osal_set_src": 0x017153F0,
        "ap_native_setup_cont": 0x01885700,
        "ap_native_update_cont": 0x018857D8,
        "wfm2_native_081b_val": 0x07FF19F8,
        "wfm2_native_081d_val": 0x07FF1A38,
        "wfm2_native_direction_val": 0x080E3180,
        "wfm2_native_mapping_val": 0x07FE5208,
        **chain_targets,
    }

    ld_lines = [
        "ENTRY(usb_menu_045d_get)",
        "SECTIONS {",
        f"  . = {RX_VA:#x};",
        f"  .text {RX_VA:#x} : {{ KEEP(*(.text*)) KEEP(*(.rodata*)) }}",
        f'  ASSERT(. <= {RX_VA + RX_MAX:#x}, "stage1c RX overflow")',
        f"  . = {RW_VA:#x};",
        f"  .bss {RW_VA:#x} (NOLOAD) : {{ *(.bss*) *(COMMON) }}",
        f'  ASSERT(. <= {RW_VA + RW_MAX:#x}, "stage1c RW overflow")',
        "  /DISCARD/ : { *(.eh_frame*) *(.comment*) *(.note*) }",
        "}",
    ]
    for sym, addr in sorted(bindings.items()):
        ld_lines.append(f"{sym} = {addr:#x};")
    ld_path.write_text("\n".join(ld_lines) + "\n", encoding="utf-8")

    compile_units = [
        (HERE / "usb_ssd_ap.c", "usb_ssd_ap.c", COMPILE_FLAGS, HERE),
        (HERE / "usb_ssd_hooks.S", "usb_ssd_hooks.S", COMPILE_FLAGS, HERE),
        (WFM2_DIR / "wfm2_ap.c", "wfm2_ap.c", WFM2_COMPILE_FLAGS, WFM2_DIR),
        (WFM2_DIR / "wfm2_ap_hooks.S", "wfm2_ap_hooks.S", WFM2_COMPILE_FLAGS, WFM2_DIR),
    ]
    obj_paths = []
    for src_path, src_name, cflags, inc_dir in compile_units:
        obj_p = work_dir / f"{src_name}.o"
        c_cmd = [zig_exe, "cc", *cflags, f"-I{inc_dir}", "-c", str(src_path), "-o", str(obj_p)]
        cres = subprocess.run(c_cmd, capture_output=True, text=True)
        if cres.returncode != 0:
            sys.stderr.write(cres.stdout + cres.stderr)
            raise RuntimeError(f"Zig compile failed for {src_name}")
        oef = ELFFile(io.BytesIO(obj_p.read_bytes()))
        for osec in oef.iter_sections():
            if osec["sh_type"] == "SHT_RELA" and not osec.name.startswith((".rela.debug", ".rela.eh_frame")):
                if not osec.name.startswith(".rela.text"):
                    raise RuntimeError(f"{src_name}: forbidden non-text relocation section {osec.name}")
                for rel in osec.iter_relocations():
                    if rel["r_info_type"] in FORBIDDEN_OBJ_RELOCS:
                        raise RuntimeError(
                            f"{src_name}: forbidden relocation {rel['r_info_type']} @ {rel['r_offset']:#x}"
                        )
        obj_paths.append(str(obj_p))

    cmd = [
        zig_exe, "cc", *LINK_FLAGS,
        "-Wl,-e,usb_menu_045d_get",
        "-Wl,--no-gc-sections",
        "-Wl,--image-base=0",
        f"-Wl,-T,{ld_path}",
        *obj_paths,
        "-o", str(elf_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        sys.stderr.write(res.stdout + res.stderr)
        raise RuntimeError("Zig link failed for Stage 1C")

    ef = ELFFile(io.BytesIO(elf_path.read_bytes()))
    for sec in ef.iter_sections():
        if sec["sh_size"] == 0:
            continue
        if sec.name.startswith((".rela", ".rel", ".got", ".data", ".init_array", ".fini_array")):
            raise RuntimeError(f"Stage 1C forbidden non-empty section: {sec.name}")

    symtab = ef.get_section_by_name(".symtab")
    undef = [s.name for s in symtab.iter_symbols() if s.name and s["st_shndx"] == "SHN_UNDEF"]
    if undef:
        raise RuntimeError(f"Stage 1C undefined symbols: {undef}")

    text_sec = ef.get_section_by_name(".text")
    bss_sec = ef.get_section_by_name(".bss")
    assert text_sec is not None and text_sec["sh_addr"] == RX_VA
    code = text_sec.data()
    bss_sz = bss_sec["sh_size"] if bss_sec is not None else 0
    syms = {s.name: s["st_value"] for s in symtab.iter_symbols() if s.name and s["st_value"]}

    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
    for s in symtab.iter_symbols():
        if s["st_info"]["type"] == "STT_FUNC" and s["st_size"] > 0:
            va, sz = s["st_value"], s["st_size"]
            if RX_VA <= va and va + sz <= RX_VA + len(code):
                for ins in md.disasm(code[va - RX_VA:va - RX_VA + sz], va):
                    if ins.mnemonic.startswith(FORBIDDEN_LSE_PREFIXES):
                        raise RuntimeError(f"Forbidden LSE insn @ {ins.address:#x}: {ins.mnemonic} {ins.op_str}")
    return code, bss_sz, syms


def patch_appfw(input_ap: Path, output_ap: Path, zig_exe: str, work_dir: Path) -> dict:
    from elftools.elf.elffile import ELFFile

    raw = input_ap.read_bytes()
    ef = ELFFile(io.BytesIO(raw))
    assert ef.header["e_phoff"] == 0x5F60000 and ef.header["e_phnum"] == 28, (
        "Expected unified main appFw.so with 28 PHDRs @ 0x5f60000"
    )
    phoff = ef.header["e_phoff"]
    assert not any(raw[phoff + 28 * 56:phoff + 30 * 56]), "PHDR slots 28..29 not zero"

    loads = [
        (s.header["p_offset"], s.header["p_vaddr"], s.header["p_filesz"])
        for s in ef.iter_segments() if s.header["p_type"] == "PT_LOAD"
    ]
    chain_targets, mpr_sites = discover_chain_targets(raw, ef, loads)
    code, bss_sz, syms = compile_stage1c_module(zig_exe, work_dir, chain_targets)
    assert RX_OFF >= len(raw) and len(code) <= RX_MAX and bss_sz <= RW_MAX

    out = bytearray(raw)
    out.extend(bytes(RW_OFF + 4 - len(raw)))

    def getva(va: int, n: int) -> bytes:
        o = va_to_off(loads, va, n)
        return bytes(out[o:o + n])

    def putva(va: int, data: bytes) -> None:
        o = va_to_off(loads, va, len(data))
        out[o:o + len(data)] = data

    # Append RX PH[28] + RW PH[29] and bump e_phnum / PT_PHDR 28 -> 30
    out[RX_OFF:RX_OFF + len(code)] = code
    ph = struct.Struct("<IIQQQQQQ")
    out[phoff + 28 * 56:phoff + 29 * 56] = ph.pack(1, 5, RX_OFF, RX_VA, RX_VA, len(code), len(code), 0x10000)
    out[phoff + 29 * 56:phoff + 30 * 56] = ph.pack(1, 6, RW_OFF, RW_VA, RW_VA, 4, bss_sz, 0x10000)
    struct.pack_into("<H", out, 56, 30)
    assert ef.get_segment(0)["p_type"] == "PT_PHDR"
    struct.pack_into("<QQ", out, phoff + 32, 30 * 56, 30 * 56)

    # 1. Setup > USB (Group 0x3d @ 0x510c5a8): count 6 -> 9
    assert getva(0x510C5B0, 8) == struct.pack("<Q", 6)
    assert getva(0x510C630, 24) == struct.pack("<3Q", 0x462, 0, 0x592C518)
    assert getva(0x510C648, 72) == bytes(72)
    putva(0x510C5B0, struct.pack("<Q", 9))
    putva(0x510C630, struct.pack("<3Q", 0x45D, 0x594E548, 0))
    putva(0x510C648, struct.pack("<3Q", 0x45C, 0x596B110, 0))
    putva(0x510C660, struct.pack("<3Q", 0x45B, 0x596B050, 0))
    putva(0x510C678, struct.pack("<3Q", 0x45E, 0x5960400, 0))
    putva(0x592C590, struct.pack("<Q", 0))
    putva(0x592C5A0, struct.pack("<Q", 0))
    putva(0x592C5C0, struct.pack("<Q", 0))

    # 2a. MID 0x45d (USB SSD Recording)
    assert getva(0x594E548, 4) == struct.pack("<I", 0x02008E42)
    putva(0x594E548, struct.pack("<I", 0x0204E8A5))
    putva(0x594E554, struct.pack("<I", 0x0204E8A6))
    putva(0x594E59A, b"\x01\x00")
    for opt_va, exp_alias, exp_raw, new_raw, new_t, new_h in (
        (0x404A470, 0xD6B, 0, 1, 0x0204E8A7, 0x0204E8A8),
        (0x404A4F0, 0xD6C, 1, 0, 0x0204E8A9, 0x0204E8AA),
    ):
        assert getva(opt_va, 4) == struct.pack("<I", exp_alias)
        assert getva(opt_va + 0x34, 4) == struct.pack("<I", exp_raw)
        putva(opt_va + 0x08, struct.pack("<I", new_t))
        putva(opt_va + 0x10, struct.pack("<I", new_h))
        putva(opt_va + 0x34, struct.pack("<I", new_raw))
        putva(opt_va + 0x6A, b"\x01\x00")
        putva(opt_va + 0x74, struct.pack("<I", 0x00121086))

    # 2b. MID 0x45c (USB SSD Target Slot)
    assert getva(0x596B110, 4) == struct.pack("<I", 0x02008E40)
    putva(0x596B110, struct.pack("<I", 0x0204E8B3))
    putva(0x596B11C, struct.pack("<I", 0x0204E8B4))
    putva(0x596B162, b"\x01\x00")
    putva(0x596B164, struct.pack("<I", 2))
    for idx, (exp_alias, new_t, new_h) in enumerate((
        (0xD65, 0x0204E8B5, 0x0204E8B6),
        (0xD66, 0x0204E8B7, 0x0204E8B8),
    )):
        opt_va = 0x405FAF0 + idx * 0x80
        assert getva(opt_va, 4) == struct.pack("<I", exp_alias)
        putva(opt_va + 0x08, struct.pack("<I", new_t))
        putva(opt_va + 0x10, struct.pack("<I", new_h))
        putva(opt_va + 0x6A, b"\x01\x00")
        putva(opt_va + 0x74, struct.pack("<I", 0x00121086))

    # 2c. MID 0x45b (USB SSD Name, read-only inline via 0x4cf + 0x1c07fd0)
    assert getva(0x596B050, 4) == struct.pack("<I", 0x02008E3F)
    putva(0x596B050, struct.pack("<I", 0x0204E8AC))
    putva(0x596B05C, struct.pack("<I", 0x0204E8AD))
    putva(0x596B070, struct.pack("<I", 0x04CF))
    putva(0x596B0A2, b"\x01\x00")
    putva(0x596B0A4, struct.pack("<I", 4))
    for idx, (exp_alias, new_t) in enumerate((
        (0xD5F, 0x0204E8BC),
        (0xD60, 0x0204E8B0),
        (0xD61, 0x0204E8B1),
        (0xD62, 0x0204E8B2),
    )):
        opt_va = 0x405F7F0 + idx * 0x80
        assert getva(opt_va, 4) == struct.pack("<I", exp_alias)
        putva(opt_va + 0x08, struct.pack("<I", new_t))
        putva(opt_va + 0x10, struct.pack("<I", 0x0204E8AD))
        putva(opt_va + 0x6A, b"\x01\x00")
        putva(opt_va + 0x74, struct.pack("<I", 0x00121086))

    # 2d. MID 0x45e (USB Link Speed, exclusive options @ 0x405fbf0; keeps MID 0x461 0x3ff9070 stock!)
    assert getva(0x5960400, 4) == struct.pack("<I", 0x02008C6D)
    assert getva(0x59077C8, 8) == struct.pack("<Q", 0x3FF9070)
    putva(0x5960400, struct.pack("<I", 0x0204E8B9))
    putva(0x596040C, struct.pack("<I", 0x0204E8BA))
    putva(0x5960420, struct.pack("<I", 0x04CF))
    putva(0x5960452, b"\x01\x00")
    putva(0x5960454, struct.pack("<I", 4))
    for idx, (exp_alias, exp_raw, new_t) in enumerate((
        (0xD67, 2, 0x0204E8BC),
        (0xD68, 3, 0x0204E8BD),
        (0xD69, 4, 0x0204E8BE),
        (0xD6A, 5, 0x0204E8BF),
    )):
        opt_va = 0x405FBF0 + idx * 0x80
        assert getva(opt_va, 4) == struct.pack("<I", exp_alias)
        assert getva(opt_va + 0x34, 4) == struct.pack("<I", exp_raw)
        putva(opt_va + 0x08, struct.pack("<I", new_t))
        putva(opt_va + 0x10, struct.pack("<I", 0x0204E8BA))
        putva(opt_va + 0x34, struct.pack("<I", idx))
        putva(opt_va + 0x6A, b"\x01\x00")
        putva(opt_va + 0x74, struct.pack("<I", 0x00121086))

    # 2e. Setup > Display Option (Group 0x3a): Waveform V2 (MID 0x0443, apid 0x081b) &
    #     Histogram Level Overlay (MID 0x0446, apid 0x081d, swapped with dormant MID 0x0444
    #     in Group 0x3a[12] right below Waveform Display). Native UXC IDs 0x0204E8C0..0x0204E8C7.
    #     Ported from Hearts-Ace/sony-a7r5-custom-firmware for A7M4.
    assert getva(0x059147F8, 4) == struct.pack("<I", 0x0204E599)
    assert getva(0x05914804, 4) == struct.pack("<I", 0x0204E59A)
    assert getva(0x0591484A, 2) == b"\x00\x00"
    assert getva(0x05914888, 1) == b"\x00"
    putva(0x059147F8, struct.pack("<I", 0x0204E8C0))
    putva(0x05914804, struct.pack("<I", 0x0204E8C1))
    putva(0x0591484A, b"\x01\x00")
    putva(0x05914888, b"\x01")
    for opt_va, exp_t, exp_h, exp_raw, new_h in (
        (0x03FEEA70, 0x0200A024, 0x0204E59B, 0, 0x0204E8C2),
        (0x03FEEAF0, 0x0200A00F, 0x0204E59C, 1, 0x0204E8C3),
    ):
        assert getva(opt_va + 0x08, 4) == struct.pack("<I", exp_t)
        assert getva(opt_va + 0x10, 4) == struct.pack("<I", exp_h)
        assert getva(opt_va + 0x34, 4) == struct.pack("<I", exp_raw)
        assert getva(opt_va + 0x6A, 2) == b"\x00\x00"
        putva(opt_va + 0x10, struct.pack("<I", new_h))
        putva(opt_va + 0x6A, b"\x01\x00")

    # Swap Group 0x3a[12] (0x0444 @ 0x0592FF70) <-> Group 0x3b[1] (0x0446 @ 0x059489F8) + rev maps
    assert getva(0x0510BE38, 16) == struct.pack("<QQ", 0x0444, 0x0592FF70)
    assert getva(0x0510C010, 16) == struct.pack("<QQ", 0x0446, 0x059489F8)
    assert getva(0x03EBD87C, 4) == struct.pack("<I", 0x3A)
    assert getva(0x03EBD88C, 4) == struct.pack("<I", 0x3B)
    assert getva(0x03EB29C4, 4) == struct.pack("<I", 0x13F)
    assert getva(0x03EB29D4, 4) == struct.pack("<I", 0x140)
    putva(0x0510BE38, struct.pack("<I", 0x0446))
    putva(0x0510C010, struct.pack("<I", 0x0444))
    putva(0x03EBD87C, struct.pack("<I", 0x3B))
    putva(0x03EBD88C, struct.pack("<I", 0x3A))
    putva(0x03EB29C4, struct.pack("<I", 0x140))
    putva(0x03EB29D4, struct.pack("<I", 0x13F))

    # Patch MID 0x0446 (Level on Histogram) descriptor & 2 options (On=1, Off=0 so NVRAM default 0 = Off)
    assert getva(0x059489F8, 4) == struct.pack("<I", 0x021C6D92)
    assert getva(0x05948A04, 4) == struct.pack("<I", 0x021C6D7F)
    assert getva(0x05948A24, 8) == struct.pack("<II", 1, 0x10000)
    assert getva(0x05948A4A, 2) == b"\x00\x00"
    assert getva(0x05948A4C, 4) == struct.pack("<I", 9)
    assert getva(0x05948A88, 1) == b"\x01"
    putva(0x059489F8, struct.pack("<I", 0x0204E8C4))
    putva(0x05948A04, struct.pack("<I", 0x0204E8C5))
    putva(0x05948A24, struct.pack("<II", 0, 0))
    putva(0x05948A4A, b"\x01\x00")
    putva(0x05948A4C, struct.pack("<I", 2))
    for opt_va, exp_t, new_t, exp_h, new_h, exp_raw, new_raw in (
        (0x04037770, 0x021C6213, 0x0200A024, 0x021C6D93, 0x0204E8C6, 0, 1),
        (0x040377F0, 0x021C6211, 0x0200A00F, 0x021C6D81, 0x0204E8C7, 1, 0),
    ):
        assert getva(opt_va + 0x08, 4) == struct.pack("<I", exp_t)
        assert getva(opt_va + 0x10, 4) == struct.pack("<I", exp_h)
        assert getva(opt_va + 0x34, 4) == struct.pack("<I", exp_raw)
        assert getva(opt_va + 0x6A, 2) == b"\x00\x00"
        putva(opt_va + 0x08, struct.pack("<I", new_t))
        putva(opt_va + 0x10, struct.pack("<I", new_h))
        putva(opt_va + 0x34, struct.pack("<I", new_raw))
        putva(opt_va + 0x6A, b"\x01\x00")

    # 3. Branch hooks
    branch_hooks: list[tuple[int, int, str, bool]] = [
        (0x1922420, chain_targets["main_inhibit_caution_get_data"], "usb_inhibit_caution_get_data_hook", False),
        (0x1C0EC78, chain_targets["main_custcl_disabled_caution"], "usb_leaf_disabled_caution_hook", False),
        (0x50BBEC4, chain_targets["main_dcal_menu_commit_bypass"], "usb_menu_commit_bypass", False),
        (0x1C14CB0, 0x1C03EC4, "usb_is_supported_hook", True),
        (0x1C14B90, 0x1C0EFD4, "usb_is_visible_hook", True),
        (0x1C14770, 0x1C07FD0, "usb_get_menu_value_text_hook", True),
        (0x1BA8E2C, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x1BA8FAC, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x1BA9178, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x1BA92F0, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x35C1490, 0x17151A0, "wfm2_ap_on_notify", True),
    ]
    for pc in mpr_sites:
        branch_hooks.append((pc, chain_targets["main_trace_mpr_callback"], "usb_trace_mpr_callback_hook", True))

    for pc, exp_tgt, sym_name, link in branch_hooks:
        w = struct.unpack("<I", getva(pc, 4))[0]
        actual_tgt = decode_branch_target(w, pc)
        assert actual_tgt == exp_tgt, f"Hook @ {pc:#x}: expected {exp_tgt:#x}, got {actual_tgt:#x}"
        putva(pc, encode_branch(pc, syms[sym_name], link))

    # Waveform V2 & Histogram Level Overlay non-branch instruction hooks (exact 4B preimage verified)
    raw_branch_hooks: list[tuple[int, str, str, bool]] = [
        (0x018856FC, "fd7bbba9", "wfm2_ap_setup_entry", False),
        (0x018857D4, "010841f9", "wfm2_ap_update_entry", False),
        (0x0218538C, "0100018b", "wfm2_evf_hist_disp_hook", False),
        (0x02195FE4, "010c018b", "wfm2_lcd_hist_disp_hook", False),
    ]
    for pc, exp_hex, sym_name, link in raw_branch_hooks:
        actual = getva(pc, 4)
        assert actual == bytes.fromhex(exp_hex), f"Raw hook @ {pc:#x}: {actual.hex()} != {exp_hex}"
        putva(pc, encode_branch(pc, syms[sym_name], link))

    # 4. In-place .rela.dyn updates + 1-to-1 moves (zero added/removed RELAs)
    rela = ef.get_section_by_name(".rela.dyn")
    rela_off = rela["sh_offset"]
    oldrel = bytes(rela.data())

    rela_updates = {
        0x5911390: (0x1C4C894, "usb_leaf_1113_disabled"),
        0x5909628: (0x1C4C7B4, "usb_leaf_1120_disabled"),
        0x5907818: (0x1C4C204, "usb_leaf_1121_disabled"),
        0x594E5C0: (0x1C4C434, "usb_menu_045d_get"),
        0x594E5C8: (0x1CC27F0, "usb_menu_045d_set"),
        0x594E5D0: (0x1CD9B90, "usb_menu_045d_commit"),
        0x594E5F0: (0x1C4C38C, "usb_menu_045d_disabled"),
        0x596B188: (0x1C474F8, "usb_menu_045c_get"),
        0x596B190: (0x1CC26FC, "usb_menu_045c_set"),
        0x596B198: (0x1CD9B50, "usb_menu_045c_commit"),
        0x596B1B8: (0x1C4C46C, "usb_menu_045c_disabled"),
        0x596B0C8: (0x1C47480, "usb_menu_045b_get"),
        0x596B0D0: (0x1CC2608, "usb_menu_045b_set"),
        0x596B0D8: (0x1CD9B10, "usb_menu_045b_commit"),
        0x596B0F8: (0x1C4C5F4, "usb_menu_045b_disabled"),
        0x5960478: (0x1C4C354, "usb_menu_045e_get"),
        0x5960480: (0x1CC29D8, "usb_menu_045e_set"),
        0x5960488: (0x1CD6258, "usb_menu_045e_commit"),
        0x59604A8: (0x1C4C204, "usb_menu_045e_disabled"),
        0x5886690: (chain_targets["main_inhibit_caution_get_data"], "usb_inhibit_caution_get_data_hook"),
        0x5886668: (chain_targets["main_inhibit_caution_clear"], "usb_inhibit_caution_clear_hook"),
        0x59CD9F8: (0x34B84B0, "usb_power_off_run_hook"),
        0x59CDB10: (0x34BA5C0, "usb_power_on_run_hook"),
        0x59CDAC0: (0x34BA328, "usb_power_off_cancel_run_hook"),
        0x58F7B10: (0x1C07FD0, "usb_get_menu_value_text_hook"),
        0x58F86C0: (0x1C07FD0, "usb_get_menu_value_text_hook"),
        0x5618398: (0x294FF0C, "wfm2_val_081b"),
        0x56183C8: (0x294FF0C, "wfm2_val_081b"),
    }
    rela_const_updates = {
        0x5960458: (0x3FF9070, 0x405FBF0),
        0x510BE40: (0x592FF70, 0x59489F8),
        0x510C018: (0x59489F8, 0x592FF70),
    }
    rela_moves = {
        0x510C640: (0x592C518, 0x510C638, 0x594E548),
        0x592C5A0: (0x596B110, 0x510C650, 0x596B110),
        0x592C590: (0x596B050, 0x510C668, 0x596B050),
        0x592C5C0: (0x5960400, 0x510C680, 0x5960400),
    }

    hits, const_hits, move_hits = {}, {}, {}
    for i, (r_off, r_type, r_add) in enumerate(struct.iter_unpack("<QQq", oldrel)):
        if r_off in rela_updates:
            assert (r_type, r_add) == (1027, rela_updates[r_off][0]), f"RELA @ {r_off:#x}"
            hits[r_off] = i
        elif r_off in rela_const_updates:
            assert (r_type, r_add) == (1027, rela_const_updates[r_off][0]), f"RELA const @ {r_off:#x}"
            const_hits[r_off] = i
        elif r_off in rela_moves:
            assert (r_type, r_add) == (1027, rela_moves[r_off][0]), f"RELA move @ {r_off:#x}"
            move_hits[r_off] = i

    assert len(hits) == len(rela_updates)
    assert len(const_hits) == len(rela_const_updates)
    assert len(move_hits) == len(rela_moves)

    for r_off, (_, sym_name) in rela_updates.items():
        val = syms[sym_name]
        struct.pack_into("<Q", out, rela_off + hits[r_off] * 24 + 16, val)
        putva(r_off, struct.pack("<Q", val))
    for r_off, (_, val) in rela_const_updates.items():
        struct.pack_into("<Q", out, rela_off + const_hits[r_off] * 24 + 16, val)
        putva(r_off, struct.pack("<Q", val))
    for old_off, (_, new_off, new_add) in rela_moves.items():
        idx = move_hits[old_off]
        struct.pack_into("<Q", out, rela_off + idx * 24 + 0, new_off)
        struct.pack_into("<Q", out, rela_off + idx * 24 + 16, new_add)

    output_ap.parent.mkdir(parents=True, exist_ok=True)
    final_bytes = bytes(out)
    output_ap.write_bytes(final_bytes)
    return {
        "output": str(output_ap),
        "input_sha256": sha256_bytes(raw),
        "output_sha256": sha256_bytes(final_bytes),
        "output_bytes": len(final_bytes),
        "rx_va": hex(RX_VA),
        "rx_bytes": len(code),
        "rw_va": hex(RW_VA),
        "rw_bss_bytes": bss_sz,
        "branch_hooks": len(branch_hooks) + len(raw_branch_hooks),
        "mpr_callback_hooks": len(mpr_sites),
        "rela_updates": len(rela_updates) + len(rela_const_updates) + len(rela_moves),
    }


def build_shared_uxc_dir(input_dir: Path, output_dir: Path) -> list[dict]:
    output_dir.mkdir(parents=True, exist_ok=True)
    files = sorted(p for p in input_dir.glob("string_*.uxc") if p.name.count("_") == 1)
    if not files:
        raise FileNotFoundError(f"No shared string_*.uxc files found in {input_dir}")
    rows = []
    for p in files:
        dst_b = extend_usb_uxc_bank(p.read_bytes(), p.name)
        (output_dir / p.name).write_bytes(dst_b)
        rows.append({"file": p.name, "bytes": len(dst_b), "sha256": sha256_bytes(dst_b)})
    return rows


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build Stage 1C appFw.so & 34 shared UXC banks (Method 19)")
    ap.add_argument("--input-appfw", type=Path, help="Baseline unified main appFw.so")
    ap.add_argument("--output-appfw", type=Path, default=Path("output/usb-ssd-recording/lib/appFw.so"))
    ap.add_argument("--input-uxc-dir", type=Path, help="Input directory containing shared string_*.uxc banks")
    ap.add_argument("--output-uxc-dir", type=Path, default=Path("output/usb-ssd-recording/share/app"))
    ap.add_argument("--zig", default="zig", help="Path to zig 0.14+ executable (default: zig in PATH)")
    ap.add_argument("--report", type=Path, help="Optional JSON build report path")
    args = ap.parse_args(argv)

    if not args.input_appfw and not args.input_uxc_dir:
        ap.error("Provide at least one of --input-appfw or --input-uxc-dir")

    report: dict = {"status": "BUILT_USB_SSD_STAGE1C"}
    if args.input_appfw:
        zig_exe = resolve_zig(args.zig)
        with tempfile.TemporaryDirectory(prefix="usb_ssd_s1c_") as tmp:
            report["appFw"] = patch_appfw(args.input_appfw, args.output_appfw, zig_exe, Path(tmp))
    if args.input_uxc_dir:
        rows = build_shared_uxc_dir(args.input_uxc_dir, args.output_uxc_dir)
        report["shared_uxc_count"] = len(rows)
        report["shared_uxc"] = rows

    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({k: v for k, v in report.items() if k != "shared_uxc"}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
