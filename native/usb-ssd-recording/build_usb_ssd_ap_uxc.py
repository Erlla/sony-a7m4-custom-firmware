#!/usr/bin/env python3
"""Standalone CLI builder for Stage 1C appFw.so (PH[28..29]) & 34 shared UXC banks.

Layers cleanly onto a unified A7M4 main appFw.so (with 28 PHDRs @ 0x5f60000)
and extends all 34 shared string_*.uxc banks with localized strings for:
  - Method 19: External USB-C SSD Recording (0x0204E8A5..0x0204E8BF)
  - Method 20: Real-Time Exposure Waveform V2 & Level on Histogram (0x0204E8C0..0x0204E8C7)
  - Method 22: High-Speed Continuous Burst (0x0204E8C8..0x0204E8CB)
  - Method 23: Internal CinemaDNG & RDC6 .SRAW v3 RAW Video (0x0204E8D0..0x0204E8FE, sparse 0xF1..0xF2)
  - Method 25: Native Custom Log Color Gamut options — ARRI LogC3, RED Log3G10, V-Log, F-Log2, F-Log2 C (0x0204E8FF..0x0204E902, 0x0204E93B..0x0204E940)
  - Method 26: In-Camera 4-Mode Double Exposure & Ghost Overlay + Still Fn Menu (0x0204E903..0x0204E910)
  - Method 27: Third-Party Lens WB Calibration / LENSWB (0x0204E911..0x0204E917)
  - Method 28: Mechanical/EFCS Bulb Timer 2-900s (stock MenuDB strings + shared 0x0204E910 caution)
  - Method 30: 3.5mm Mic-In LTC Timecode Jam-Sync & S&Q Free-Run TC Catch-Up (0x0204E918..0x0204E923)
  - Method 20: Waveform Position / Size presets & Waveform Smoothing (0x0204E924..0x0204E933)
  - Method 31: Shutter angle on the dial (Sony's own Shutter Mode item and strings, no new UXC strings)
  - Method 32: BIG6 Home screen in movie & scan-mode badge (0x0204E934..0x0204E936)
  - Method 33: Frame Guides in Aspect Marker (Sony's own Aspect Marker strings, no new UXC strings)
  - Method 34: Cine EI / Cine EI Quick (Dual Base ISO 800 / 3200, stock MenuDB strings)
  - Method 35: 3.2K 100p High-Frame-Rate (0x0204E937..0x0204E938)
  - Method 36: S35 4K 3:2 PAL 50p (0x0204E939..0x0204E93A)
  - Method 37: SA07 Hardware Dictionary AI Subject Recognition (libaf.so bridge, zero new UXC strings)
  - Additional Stage 1C fixes: RAW .SRAW v3 WB Kelvin/AB/GM metadata, Post-REC RAW Playback Preview
    Thumbnail + Linked RAW Folder Deletion, Custom Aspect Playback Trimming Fix (Issue #144),
    RAW Video My Menu Table-2 16B fix, S35->FF direct custom format switch, and DMM 0x62A lock guard.

All baseline firmware inputs (appFw.so, ap_build.json, module.elf, string_*.uxc)
are supplied via CLI; no Sony firmware binaries are bundled in this repository.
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

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
NATIVE_ROOT = HERE.parent
WFM2_DIR = NATIVE_ROOT / 'exposure-waveform-v2'
HSB_DIR = NATIVE_ROOT / 'high-speed-burst'
CDNG_DIR = NATIVE_ROOT / 'cinemadng-raw-video'
ARRI_RED_DIR = NATIVE_ROOT / 'arri-red-custom-log'
DBL_EXP_DIR = NATIVE_ROOT / 'double-exposure'
LENSWB_DIR = NATIVE_ROOT / 'third-party-lens-wb'
BLBT_DIR = NATIVE_ROOT / 'bulb-timer'
LTC_DIR = NATIVE_ROOT / 'ltc-timecode-jam-sync'
SHUTTER_ANGLE_DIR = NATIVE_ROOT / 'shutter-angle'
BIG6_DIR = NATIVE_ROOT / 'big6-home'
CINE_EI_DIR = NATIVE_ROOT / 'cine-ei'
ASPECT_PB_DIR = NATIVE_ROOT / 'aspect-playback'
SA07_AF_DIR = NATIVE_ROOT / 'sa07-ai-subject-recognition' / 'ap'
OG_AP_DIR = NATIVE_ROOT / 'open-gate' / 'src' / 'ap'
FF_AP_DIR = NATIVE_ROOT / 'uncropped-4k60-ff' / 'src' / 'ap'

RX_VA, RX_OFF, RX_MAX = 0x09400000, 0x05FC0000, 0x40000
RW_VA, RW_OFF, RW_MAX = 0x09440000, 0x06000000, 0x40000


def resolve_zig(zig_arg: str) -> str:
    p = Path(zig_arg)
    if p.is_file():
        return str(p)
    found = shutil.which(zig_arg)
    if found:
        return found
    raise FileNotFoundError(f'zig executable not found: {zig_arg}')


FORBIDDEN_LSE_PREFIXES = (
    'ldadd', 'ldclr', 'ldeor', 'ldset', 'ldsmax', 'ldsmin', 'ldumax', 'ldumin',
    'stadd', 'stclr', 'steor', 'stset', 'swp', 'cas',
)
FORBIDDEN_RCPC_PREFIXES = ('ldapr', 'ldapur', 'stlur')

COMPILE_FLAGS = [
    '-target', 'aarch64-freestanding-none',
    '-mcpu=cortex_a53-neon-fp_armv8',
    '-Xclang', '-target-feature', '-Xclang', '-neon',
    '-Xclang', '-target-feature', '-Xclang', '-fp-armv8',
    '-mgeneral-regs-only',
    '-mno-outline-atomics',
    '-mstrict-align',
    '-mbranch-protection=none',
    '-fpie',
    '-Oz',
    '-fno-omit-frame-pointer',
    '-g',
    '-std=c11',
    '-Wall', '-Wextra', '-Werror',
    '-ffreestanding', '-fno-builtin', '-fno-stack-protector',
    '-fno-strict-aliasing', '-fno-sanitize=all',
    '-fno-unwind-tables', '-fno-asynchronous-unwind-tables',
    '-ffunction-sections', '-fdata-sections',
    '-fvisibility=hidden',
    '-DSTAGE1C_DREC_4KFF=1',
    '-DSTAGE1C_SHARED_UTIL=1',
]

# Selective size optimization profiles:
#   - OUT:       machine-outliner only (blbt, log_profile, me_dbl_banner, direct_rec_4kff)
#   - NOINL_OUT: -fno-inline-functions + machine-outliner (sq_custom, ltc_sync, cdng_menu_hooks,
#                me_dbl_ap, lenswb, usb_ssd, stage1c_util)
#   - WFM2_COMPILE_FLAGS: untouched for hot LiveView FP TUs (wfm2_ap.c, me_dbl_ghost.c)
COMPILE_FLAGS_OUT = COMPILE_FLAGS + [
    '-mllvm', '-enable-machine-outliner=always',
]
COMPILE_FLAGS_NOINL_OUT = COMPILE_FLAGS + [
    '-fno-inline-functions',
    '-mllvm', '-enable-machine-outliner=always',
]

# Waveform V2 AP renderer passes float arguments to ux::gfxeng PLT calls (vec2/set_rect_size),
# so it enables ARMv8.0 FP on Cortex-A53 while still banning LSE atomics, jump tables & ABS relocs.
WFM2_COMPILE_FLAGS = [
    '-target', 'aarch64-freestanding-none',
    '-mcpu=cortex_a53',
    '-mno-outline-atomics',
    '-mstrict-align',
    '-mbranch-protection=none',
    '-fpie',
    '-Os',
    '-fno-omit-frame-pointer',
    '-g',
    '-std=c11',
    '-Wall', '-Wextra', '-Werror',
    '-ffreestanding', '-fno-builtin', '-fno-stack-protector',
    '-fno-strict-aliasing', '-fno-sanitize=all',
    '-fno-unwind-tables', '-fno-asynchronous-unwind-tables',
    '-fno-jump-tables',
    '-ffunction-sections', '-fdata-sections',
    '-fvisibility=hidden',
    '-DSTAGE1C_DREC_4KFF=1',
]

LINK_FLAGS = [
    '-target', 'aarch64-freestanding-none',
    '-nostdlib', '-static',
    '-Wl,-no-pie', '-Wl,--build-id=none',
]

FORBIDDEN_OBJ_RELOCS = {257, 258, 259, 311, 312, 1027}  # ABS64/32/16, GOT_PAGE/LO12, RELATIVE

# 27 shared UXC string IDs (slots 2213..2239, right after 0x0204e8a4)
USB_UXC_STRINGS: dict[int, dict[str, str]] = {
    0x0204e8a5: {
        'sc': 'USB硬盘外录',
        'tc': 'USB硬碟外錄',
        'ja': 'USB SSD録画',
        'en': 'USB SSD Recording',
    },
    0x0204e8a6: {
        'sc': '开启后通过USB-C口接管机身插槽以录制照片与视频，同时禁用其他USB选项。',
        'tc': '開啟後透過USB-C埠接管機身插槽以錄製相片與影片，同時停用其他USB選項。',
        'ja': 'USB-C接続の外付けSSDに静止画・動画を記録します（他のUSB機能は無効）。',
        'en': 'Record photos/movies to an external USB-C SSD and disable other USB options.',
    },
    0x0204e8a7: {
        'sc': '开',
        'tc': '開',
        'ja': '入',
        'en': 'On',
    },
    0x0204e8a8: {
        'sc': '开启USB硬盘外录，自动识别外置USB-C固态硬盘。',
        'tc': '開啟USB硬碟外錄，自動辨識外接USB-C固態硬碟。',
        'ja': 'USB SSD録画を有効にし、外付けUSB-C SSDを自動認識します。',
        'en': 'Enable USB SSD recording and auto-detect external USB-C SSD.',
    },
    0x0204e8a9: {
        'sc': '关',
        'tc': '關',
        'ja': '切',
        'en': 'Off',
    },
    0x0204e8aa: {
        'sc': '安全卸载USB硬盘并恢复原厂USB连接模式、LUN与电源供给设置。',
        'tc': '安全卸載USB硬碟並恢復原廠USB連線模式、LUN與電源供應設定。',
        'ja': 'USB SSDを安全に取り外し、標準のUSB設定に戻します。',
        'en': 'Safely eject USB SSD and restore stock USB settings.',
    },
    0x0204e8ab: {
        'sc': 'USB硬盘外录开启时不可更改。',
        'tc': 'USB硬碟外錄開啟時無法變更。',
        'ja': 'USB SSD録画がオンのときは\n変更できません。',
        'en': 'Unavailable while USB SSD\nRecording is On.',
    },
    0x0204e8ac: {
        'sc': 'USB硬盘名称',
        'tc': 'USB硬碟名稱',
        'ja': 'USB SSD名',
        'en': 'USB SSD Name',
    },
    0x0204e8ad: {
        'sc': '显示当前已连接外置USB硬盘的设备名称。',
        'tc': '顯示目前所連接外接USB硬碟的裝置名稱。',
        'ja': '接続中の外付けUSB SSDのデバイス名を表示します。',
        'en': 'Displays the connected external USB SSD name.',
    },
    0x0204e8ae: {
        'sc': '请先开启USB硬盘外录。',
        'tc': '請先開啟USB硬碟外錄。',
        'ja': '先にUSB SSD録画をオンにしてください。',
        'en': 'Enable USB SSD Recording first.',
    },
    0x0204e8af: {
        'sc': '未连接',
        'tc': '未連線',
        'ja': '未接続',
        'en': 'Not Connected',
    },
    0x0204e8b0: {
        'sc': '已连接',
        'tc': '已連線',
        'ja': '接続済み',
        'en': 'Connected',
    },
    0x0204e8b1: {
        'sc': '连接中',
        'tc': '連線中',
        'ja': '接続中',
        'en': 'Linking',
    },
    0x0204e8b2: {
        'sc': '已弹出',
        'tc': '已退出',
        'ja': '取外し済み',
        'en': 'Ejected',
    },
    0x0204e8b3: {
        'sc': 'USB硬盘接管插槽',
        'tc': 'USB硬碟接管插槽',
        'ja': 'USB SSD割当スロット',
        'en': 'USB SSD Target Slot',
    },
    0x0204e8b4: {
        'sc': '选择由外接USB硬盘虚拟接管的机身存储卡插槽。',
        'tc': '選擇由外接USB硬碟虛擬接管的機身記憶卡插槽。',
        'ja': '外付けUSB SSDを割り当てるカードスロットを選択します。',
        'en': 'Select which camera card slot the external USB SSD takes over.',
    },
    0x0204e8b5: {
        'sc': '插槽1',
        'tc': '插槽1',
        'ja': 'スロット1',
        'en': 'Slot 1',
    },
    0x0204e8b6: {
        'sc': '由USB硬盘接管插槽1，插槽2可继续使用内置SD卡。',
        'tc': '由USB硬碟接管插槽1，插槽2可繼續使用內建SD卡。',
        'ja': 'スロット1にUSB SSDを割り当てます（スロット2は内蔵SDカードを使用可）。',
        'en': 'Assign USB SSD to Slot 1; Slot 2 stays usable for internal SD.',
    },
    0x0204e8b7: {
        'sc': '插槽2',
        'tc': '插槽2',
        'ja': 'スロット2',
        'en': 'Slot 2',
    },
    0x0204e8b8: {
        'sc': '由USB硬盘接管插槽2，插槽1可继续使用内置存储卡。',
        'tc': '由USB硬碟接管插槽2，插槽1可繼續使用內建記憶卡。',
        'ja': 'スロット2にUSB SSDを割り当てます（スロット1は内蔵カードを使用可）。',
        'en': 'Assign USB SSD to Slot 2; Slot 1 stays usable for internal card.',
    },
    0x0204e8b9: {
        'sc': 'USB连接速率',
        'tc': 'USB連線速率',
        'ja': 'USB接続速度',
        'en': 'USB Link Speed',
    },
    0x0204e8ba: {
        'sc': '显示当前外置USB硬盘的USB连接速率。',
        'tc': '顯示目前外接USB硬碟的USB連線速率。',
        'ja': '外付けUSB SSDの現在のUSB接続速度を表示します。',
        'en': 'Displays the current USB link speed of the external SSD.',
    },
    0x0204e8bb: {
        'sc': '${v1}',
        'tc': '${v1}',
        'en': '${v1}',
    },
    0x0204e8bc: {
        'sc': '-',
        'tc': '-',
        'en': '-',
    },
    0x0204e8bd: {
        'sc': '10 Gbps',
        'tc': '10 Gbps',
        'en': '10 Gbps',
    },
    0x0204e8be: {
        'sc': '5 Gbps',
        'tc': '5 Gbps',
        'en': '5 Gbps',
    },
    0x0204e8bf: {
        'sc': '480 Mbps',
        'tc': '480 Mbps',
        'en': '480 Mbps',
    },
    # 8 localized native strings for Waveform V2 (MID 0x0443) & Histogram Level Overlay (MID 0x0446)
    # Ported from Hearts-Ace/sony-a7r5-custom-firmware into native A7M4 UXC banks (0x0204e8c0..0x0204e8c7).
    0x0204e8c0: {
        'sc': '波形图显示',
        'tc': '波形圖顯示',
        'ja': '波形モニター表示',
        'en': 'Waveform Display',
    },
    0x0204e8c1: {
        'sc': '开启后使用实时测光波形图替换取景直方图显示。',
        'tc': '開啟後使用即時測光波形圖替換取景直方圖顯示。',
        'ja': 'ライブビューのヒストグラムを波形モニター表示に切り替えます。',
        'en': 'Replaces the Live View histogram with a real-time exposure waveform.',
    },
    0x0204e8c2: {
        'sc': '以实时曝光波形图替代取景直方图显示。',
        'tc': '以即時曝光波形圖替代取景直方圖顯示。',
        'ja': 'ヒストグラムの代わりに波形モニターを表示します。',
        'en': 'Displays the real-time exposure waveform instead of the histogram.',
    },
    0x0204e8c3: {
        'sc': '保持原厂直方图显示样式。',
        'tc': '保持原廠直方圖顯示樣式。',
        'ja': '標準のヒストグラムを表示します。',
        'en': 'Displays the standard camera histogram.',
    },
    0x0204e8c4: {
        'sc': '直方图水平线',
        'tc': '直方圖水平線',
        'ja': 'ヒストグラム水準器',
        'en': 'Level on Histogram',
    },
    0x0204e8c5: {
        'sc': '开启后在直方图和波形图取景界面同时显示电子水平仪。',
        'tc': '開啟後在直方圖和波形圖取景介面同時顯示電子水平儀。',
        'ja': 'ヒストグラム／波形モニター表示時に電子水準器を同時表示します。',
        'en': 'Displays the digital level gauge together with the histogram and waveform.',
    },
    0x0204e8c6: {
        'sc': '在直方图和波形图界面叠加显示电子水平仪。',
        'tc': '在直方圖和波形圖介面疊加顯示電子水平儀。',
        'ja': 'ヒストグラムおよび波形モニター画面に電子水準器を重ねて表示します。',
        'en': 'Overlays the digital level gauge on both histogram and waveform views.',
    },
    0x0204e8c7: {
        'sc': '仅在水平仪显示模式下显示电子水平仪。',
        'tc': '僅在水平儀顯示模式下顯示電子水平儀。',
        'ja': '電子水準器は水準器表示モードでのみ表示します。',
        'en': 'Shows the digital level gauge only in level display mode.',
    },
    # 4 localized native strings for High-Speed Burst (高速连拍, MID 0x0123)
    0x0204e8c8: {
        'sc': '高速连拍',
        'tc': '高速連拍',
        'ja': '高速連写',
        'en': 'High-Speed Burst',
    },
    0x0204e8c9: {
        'sc': '开启后电子快门Hi+连拍（压缩RAW/无损压缩RAW S·M·L/JPEG）提升至全画幅20张/秒、APS-C 30张/秒。',
        'tc': '開啟後電子快門Hi+連拍（壓縮RAW/無損壓縮RAW S·M·L/JPEG）提升至全片幅20張/秒、APS-C 30張/秒。',
        'ja': '電子シャッターHi+連写（圧縮RAW/ロスレス圧縮RAW S・M・L/JPEG）をフルサイズ20コマ/秒、APS-C 30コマ/秒に高速化します。',
        'en': 'Boosts E-Shutter Hi+ burst (cRAW / Lossless RAW S/M/L / JPEG) to 20 fps (FF) / 30 fps (APS-C).',
    },
    0x0204e8ca: {
        'sc': '电子快门Hi+连拍（压缩RAW/无损压缩RAW S·M·L/JPEG）启用高速模式（全画幅20张/秒，APS-C 30张/秒）。',
        'tc': '電子快門Hi+連拍（壓縮RAW/無損壓縮RAW S·M·L/JPEG）啟用高速模式（全片幅20張/秒，APS-C 30張/秒）。',
        'ja': '電子シャッターHi+連写（圧縮RAW/ロスレス圧縮RAW S・M・L/JPEG）で高速モード（フルサイズ20コマ/秒、APS-C 30コマ/秒）を有効にします。',
        'en': 'Enable high-speed E-Shutter Hi+ burst (cRAW / Lossless RAW S/M/L / JPEG: 20 fps FF / 30 fps APS-C).',
    },
    0x0204e8cb: {
        'sc': '恢复原厂Hi+连拍速度（最高10张/秒）。',
        'tc': '恢復原廠Hi+連拍速度（最高10張/秒）。',
        'ja': '標準のHi+連写速度（最高10コマ/秒）に戻します。',
        'en': 'Restore stock Hi+ continuous shooting speed (up to 10 fps).',
    },
    # 45 localized native strings for 4-Row Independent Movie RAW Menu (0x0204e8d0..0x0204e8fe, sparse 0xF1..0xF2):
    #   [12] MID 154 (0x09a): RAW视频       (关 / 开)
    #   [13] MID  32 (0x020): RAW视频分辨率  (2.3K 16:9 / 3.5K OG 3:2 / S35 4.6K 16:9 / 5.8K 1.2x / 7K FF 16:9 / 7K 3:2 OG)
    #   [14] MID  30 (0x01e): RAW视频帧率    (24p / 25p / 30p / 50p / 60p, NTSC/PAL + per-res live gray-out)
    #   [15] MID  72 (0x048): RAW压缩比      (无压缩 (DNG) / RDC6压缩 (SRAW); opt[1] 0x128 kept stock hidden col19=0)
    0x0204e8d0: {
        'sc': 'RAW视频',
        'tc': 'RAW影片',
        'ja': 'RAW動画',
        'en': 'RAW Video',
    },
    0x0204e8d1: {
        'sc': '开启后使用机内12-bit CinemaDNG序列录制（配同步16-bit WAV音频与2000Hz陀螺仪数据），并锁定常规视频格式设置。',
        'tc': '開啟後使用機內12-bit CinemaDNG序列錄製（配同步16-bit WAV音訊與2000Hz陀螺儀資料），並鎖定常規影片格式設定。',
        'ja': '機内12-bit CinemaDNG連番記録（16-bit WAV音声・2000Hzジャイロ対応）を有効にし、通常の動画設定をロックします。',
        'en': 'Enables internal 12-bit CinemaDNG recording (with 16-bit WAV audio and 2000 Hz gyro) and locks standard movie settings.',
    },
    0x0204e8d2: {
        'sc': '关',
        'tc': '關',
        'ja': '切',
        'en': 'Off',
    },
    0x0204e8d3: {
        'sc': '关闭RAW视频录制并恢复原厂文件格式、动态影像、S&Q、代理与APS-C设置。',
        'tc': '關閉RAW影片錄製並恢復原廠檔案格式、動態影像、S&Q、代理與APS-C設定。',
        'ja': 'RAW動画記録をオフにし、通常の動画設定・S&Q・プロキシ・APS-C設定に戻します。',
        'en': 'Disables RAW Video recording and restores all stock movie format, S&Q, proxy, and APS-C settings.',
    },
    0x0204e8d4: {
        'sc': '开',
        'tc': '開',
        'ja': '入',
        'en': 'On',
    },
    0x0204e8d5: {
        'sc': '开启机内12-bit CinemaDNG RAW视频录制；下方可独立设置分辨率、帧率与压缩比，按录制键开始或停止。',
        'tc': '開啟機內12-bit CinemaDNG RAW影片錄製；下方可獨立設定解析度、影格率與壓縮比，按錄製鍵開始或停止。',
        'ja': '機内12-bit CinemaDNG RAW動画記録を有効にします。下の項目で解像度・フレームレート・圧縮方式を設定し、RECボタンで開始/停止します。',
        'en': 'Enables internal 12-bit CinemaDNG RAW video; configure resolution, frame rate, and compression below, then press REC.',
    },
    0x0204e8d6: {
        'sc': 'RAW视频开启时不可更改。',
        'tc': 'RAW影片開啟時無法變更。',
        'ja': 'RAW動画がオンのときは変更できません。',
        'en': 'Unavailable while RAW Video\nis enabled.',
    },
    0x0204e8d7: {
        'sc': '请在常规动态影像模式下设置RAW视频。',
        'tc': '請在常規動態影像模式下設定RAW影片。',
        'ja': '通常の動画モードでRAW動画を設定してください。',
        'en': 'RAW Video can only be configured\nin standard Movie mode.',
    },
    0x0204e8d8: {
        'sc': '请先开启RAW视频。',
        'tc': '請先開啟RAW影片。',
        'ja': '先にRAW動画をオンにしてください。',
        'en': 'Enable RAW Video first.',
    },
    0x0204e8d9: {
        'sc': 'RAW视频分辨率',
        'tc': 'RAW影片解析度',
        'ja': 'RAW動画解像度',
        'en': 'RAW Video Resolution',
    },
    0x0204e8da: {
        'sc': '选择机内CinemaDNG RAW视频的传感器读取区域与输出分辨率。',
        'tc': '選擇機內CinemaDNG RAW影片的感光元件讀取區域與輸出解析度。',
        'ja': '機内CinemaDNG RAW動画のセンサー読み出し領域と出力解像度を選択します。',
        'en': 'Selects the sensor readout area and output resolution for internal CinemaDNG RAW video.',
    },
    0x0204e8db: {
        'sc': '2.3K 16:9',
        'tc': '2.3K 16:9',
        'ja': '2.3K 16:9',
        'en': '2.3K 16:9',
    },
    0x0204e8dc: {
        'sc': '全画幅2334×1314无裁切16:9 12-bit RAW机内录制（约9.29ms果冻读取时间）。',
        'tc': '全片幅2334×1314無裁切16:9 12-bit RAW機內錄製（約9.29ms果凍讀取時間）。',
        'ja': 'フルサイズ2334×1314ノンクロップ16:9 12-bit RAW記録（読み出し約9.29ms）。',
        'en': 'Full-frame 2334x1314 uncropped 16:9 12-bit RAW recording (~9.29 ms readout).',
    },
    0x0204e8dd: {
        'sc': '3.5K OG 3:2',
        'tc': '3.5K OG 3:2',
        'ja': '3.5K OG 3:2',
        'en': '3.5K OG 3:2',
    },
    0x0204e8de: {
        'sc': '全画幅3504×2336原生3:2片门全开12-bit RAW机内录制（约11.85ms读取；无压缩DNG支持24/25/30/50p，60p需RDC6压缩）。',
        'tc': '全片幅3504×2336原生3:2片門全開12-bit RAW機內錄製（約11.85ms讀取；無壓縮DNG支援24/25/30/50p，60p需RDC6壓縮）。',
        'ja': 'フルサイズ3504×2336 3:2オープンゲート12-bit RAW記録（読み出し約11.85ms；非圧縮DNGは24/25/30/50p、60pはRDC6圧縮専用）。',
        'en': 'Full-frame 3504x2336 3:2 Open Gate 12-bit RAW (~11.85 ms readout; DNG: 24/25/30/50p, 60p requires RDC6).',
    },
    0x0204e8df: {
        'sc': 'S35 4.6K 16:9',
        'tc': 'S35 4.6K 16:9',
        'ja': 'S35 4.6K 16:9',
        'en': 'S35 4.6K 16:9',
    },
    0x0204e8e0: {
        'sc': 'APS-C/Super 35mm 4672×2628点对点16:9 RAW录制（仅支持RDC6压缩，约13.42ms读取时间，支持24p/25p/30p/50p/60p）。',
        'tc': 'APS-C/Super 35mm 4672×2628點對點16:9 RAW錄製（僅支援RDC6壓縮，約13.42ms讀取時間，支援24p/25p/30p/50p/60p）。',
        'ja': 'APS-C/Super 35mm 4672×2628 16:9 RAW記録（RDC6圧縮専用・読み出し約13.42ms・24p/25p/30p/50p/60p対応）。',
        'en': 'APS-C/Super 35mm 4672x2628 1:1 16:9 RAW recording (RDC6 only, ~13.42 ms readout, 24p/25p/30p/50p/60p).',
    },
    0x0204e8e1: {
        'sc': 'RAW视频帧率',
        'tc': 'RAW影片影格率',
        'ja': 'RAW動画フレームレート',
        'en': 'RAW Video Frame Rate',
    },
    0x0204e8e2: {
        'sc': '选择RAW视频录制帧率（随机身NTSC/PAL制式自动显示24p/30p/60p或25p/50p）。',
        'tc': '選擇RAW影片錄製影格率（隨機身NTSC/PAL制式自動顯示24p/30p/60p或25p/50p）。',
        'ja': 'RAW動画の記録フレームレートを選択します（NTSC時は24p/30p/60p、PAL時は25p/50pを表示）。',
        'en': 'Selects RAW video recording frame rate (24p/30p/60p in NTSC or 25p/50p in PAL).',
    },
    0x0204e8e3: {
        'sc': '24p',
        'tc': '24p',
        'ja': '24p',
        'en': '24p',
    },
    0x0204e8e4: {
        'sc': '以23.98p（24000/1001 fps，NTSC）录制CinemaDNG RAW视频。',
        'tc': '以23.98p（24000/1001 fps，NTSC）錄製CinemaDNG RAW影片。',
        'ja': '23.98p（24000/1001 fps・NTSC）でCinemaDNG RAW動画を記録します。',
        'en': 'Records CinemaDNG RAW video at 23.98p (24000/1001 fps, NTSC).',
    },
    0x0204e8e5: {
        'sc': '25p',
        'tc': '25p',
        'ja': '25p',
        'en': '25p',
    },
    0x0204e8e6: {
        'sc': '以25.00p（PAL）录制CinemaDNG RAW视频。',
        'tc': '以25.00p（PAL）錄製CinemaDNG RAW影片。',
        'ja': '25.00p（PAL）でCinemaDNG RAW動画を記録します。',
        'en': 'Records CinemaDNG RAW video at 25.00p (PAL).',
    },
    0x0204e8e7: {
        'sc': '30p',
        'tc': '30p',
        'ja': '30p',
        'en': '30p',
    },
    0x0204e8e8: {
        'sc': '以29.97p（30000/1001 fps，NTSC）录制CinemaDNG RAW视频。',
        'tc': '以29.97p（30000/1001 fps，NTSC）錄製CinemaDNG RAW影片。',
        'ja': '29.97p（30000/1001 fps・NTSC）でCinemaDNG RAW動画を記録します。',
        'en': 'Records CinemaDNG RAW video at 29.97p (30000/1001 fps, NTSC).',
    },
    0x0204e8e9: {
        'sc': '50p',
        'tc': '50p',
        'ja': '50p',
        'en': '50p',
    },
    0x0204e8ea: {
        'sc': '以50.00p（PAL）高帧率录制RAW视频（需高速存储卡或USB SSD）。',
        'tc': '以50.00p（PAL）高影格率錄製RAW影片（需高速記憶卡或USB SSD）。',
        'ja': '50.00p（PAL）ハイフレームレートでRAW動画を記録します（高速カードまたはUSB SSD推奨）。',
        'en': 'Records RAW video at 50.00p (PAL; fast media or USB SSD recommended).',
    },
    0x0204e8eb: {
        'sc': '60p',
        'tc': '60p',
        'ja': '60p',
        'en': '60p',
    },
    0x0204e8ec: {
        'sc': '以59.94p（60000/1001 fps，NTSC）高帧率录制RAW视频（需高速存储卡或USB SSD）。',
        'tc': '以59.94p（60000/1001 fps，NTSC）高影格率錄製RAW影片（需高速記憶卡或USB SSD）。',
        'ja': '59.94p（60000/1001 fps・NTSC）ハイフレームレートでRAW動画を記録します（高速カードまたはUSB SSD推奨）。',
        'en': 'Records RAW video at 59.94p (60000/1001 fps, NTSC; fast media or USB SSD recommended).',
    },
    0x0204e8ed: {
        'sc': 'RAW压缩比',
        'tc': 'RAW壓縮比',
        'ja': 'RAW圧縮方式',
        'en': 'RAW Compression',
    },
    0x0204e8ee: {
        'sc': '选择RAW视频压缩方式：12-bit无压缩（CinemaDNG）或RDC6压缩（.SRAW v3全分辨率）。',
        'tc': '選擇RAW影片壓縮方式：12-bit無壓縮（CinemaDNG）或RDC6壓縮（.SRAW v3全解析度）。',
        'ja': 'RAW動画の圧縮方式を選択します：12-bit非圧縮（CinemaDNG）、またはRDC6圧縮（.SRAW v3全解像度）。',
        'en': 'Selects RAW encoding: 12-bit Uncompressed (CinemaDNG) or RDC6 (.SRAW v3, all resolutions).',
    },
    0x0204e8ef: {
        'sc': '无压缩 (DNG)',
        'tc': '無壓縮 (DNG)',
        'ja': '非圧縮 (DNG)',
        'en': 'Uncompressed (DNG)',
    },
    0x0204e8f0: {
        'sc': '原生12-bit无压缩CinemaDNG序列封装，最高兼容性，码率最高。',
        'tc': '原生12-bit無壓縮CinemaDNG序列封裝，最高相容性，位元率最高。',
        'ja': 'ネイティブ12-bit非圧縮CinemaDNG記録。最大の互換性を保ちますがデータ量も最大です。',
        'en': 'Native 12-bit uncompressed CinemaDNG for maximum compatibility and highest bitrate.',
    },
    # Sparse UXC slots 0x0204e8f1 / 0x0204e8f2 left unused (0xFFFF).
    # RDC6 compression, 5.8K/7K FF/7K OG resolutions, and per-option disabled cautions.
    0x0204e8f3: {
        'sc': 'RDC6压缩 (SRAW)',
        'tc': 'RDC6壓縮 (SRAW)',
        'ja': 'RDC6圧縮 (SRAW)',
        'en': 'RDC6 (SRAW)',
    },
    0x0204e8f4: {
        'sc': 'Sony硬件RDC6压缩（.SRAW v3，每像素1字节），解锁4.6K/5.8K/7K全分辨率录制（可用配套工具转为CinemaDNG）。',
        'tc': 'Sony硬體RDC6壓縮（.SRAW v3，每像素1位元組），解鎖4.6K/5.8K/7K全解析度錄製（可用配套工具轉為CinemaDNG）。',
        'ja': 'SonyハードウェアRDC6圧縮（.SRAW v3・1B/px）。4.6K/5.8K/7K全解像度記録を解放（付属ツールでCinemaDNG変換可）。',
        'en': 'Sony HW RDC6 compression (.SRAW v3, 1 B/px); unlocks 4.6K/5.8K/7K resolutions (convert to CinemaDNG via companion tool).',
    },
    0x0204e8f5: {
        'sc': '5.8K 1.2x',
        'tc': '5.8K 1.2x',
        'ja': '5.8K 1.2x',
        'en': '5.8K 1.2x',
    },
    0x0204e8f6: {
        'sc': '1.2x裁切5760×3240 16:9 RDC6 RAW机内录制（仅支持RDC6压缩与PAL制式50p）。',
        'tc': '1.2x裁切5760×3240 16:9 RDC6 RAW機內錄製（僅支援RDC6壓縮與PAL制式50p）。',
        'ja': '1.2倍クロップ5760×3240 16:9 RDC6 RAW記録（RDC6圧縮・PAL 50p専用）。',
        'en': '1.2x crop 5760x3240 16:9 RDC6 RAW recording (RDC6 compression & PAL 50p only).',
    },
    0x0204e8f7: {
        'sc': '7K FF 16:9',
        'tc': '7K FF 16:9',
        'ja': '7K FF 16:9',
        'en': '7K FF 16:9',
    },
    0x0204e8f8: {
        'sc': '全画幅7040×3960 16:9点对点RDC6 RAW机内录制（仅支持RDC6压缩，支持24p/25p/30p）。',
        'tc': '全片幅7040×3960 16:9點對點RDC6 RAW機內錄製（僅支援RDC6壓縮，支援24p/25p/30p）。',
        'ja': 'フルサイズ7040×3960 16:9ドットバイドットRDC6 RAW記録（RDC6圧縮専用・24p/25p/30p対応）。',
        'en': 'Full-frame 7040x3960 1:1 16:9 RDC6 RAW recording (RDC6 only, 24p/25p/30p).',
    },
    0x0204e8f9: {
        'sc': '7K 3:2 OG',
        'tc': '7K 3:2 OG',
        'ja': '7K 3:2 OG',
        'en': '7K 3:2 OG',
    },
    0x0204e8fa: {
        'sc': '全画幅7040×4688原生3:2片门全开RDC6 RAW机内录制（仅支持RDC6压缩，支持24p/25p）。',
        'tc': '全片幅7040×4688原生3:2片門全開RDC6 RAW機內錄製（僅支援RDC6壓縮，支援24p/25p）。',
        'ja': 'フルサイズ7040×4688 3:2オープンゲートRDC6 RAW記録（RDC6圧縮専用・24p/25p対応）。',
        'en': 'Full-frame 7040x4688 native 3:2 Open Gate RDC6 RAW recording (RDC6 only, 24p/25p).',
    },
    0x0204e8fb: {
        'sc': '此分辨率仅支持RDC6压缩模式。',
        'tc': '此解析度僅支援RDC6壓縮模式。',
        'ja': 'この解像度はRDC6圧縮モード専用です。',
        'en': 'This resolution requires RDC6\ncompression mode.',
    },
    0x0204e8fc: {
        'sc': '5.8K仅支持PAL制式50p。',
        'tc': '5.8K僅支援PAL制式50p。',
        'ja': '5.8KはPAL方式50p専用です。',
        'en': '5.8K 1.2x supports PAL 50p only.',
    },
    0x0204e8fd: {
        'sc': '当前分辨率不支持此帧率。',
        'tc': '目前解析度不支援此影格率。',
        'ja': '現在の解像度ではこのフレームレートは使用できません。',
        'en': 'This frame rate is not supported\nfor the current RAW resolution.',
    },
    0x0204e8fe: {
        'sc': '无压缩(DNG)下3.5K OG不支持60p，请使用PAL 50p或RDC6压缩。',
        'tc': '無壓縮(DNG)下3.5K OG不支援60p，請使用PAL 50p或RDC6壓縮。',
        'ja': '非圧縮(DNG)の3.5K OGは60p非対応です。PAL 50pまたはRDC6圧縮を使用してください。',
        'en': '3.5K OG DNG does not support 60p.\nUse PAL 50p or RDC6 (SRAW).',
    },
    # Path C: Native ARRI LogC3 / AWG3 & RED Log3G10 / RWG Color Gamut menu strings (0x0204e8ff..0x0204e902)
    0x0204e8ff: {
        'sc': 'ARRI LogC3 / AWG3',
        'tc': 'ARRI LogC3 / AWG3',
        'ja': 'ARRI LogC3 / AWG3',
        'en': 'ARRI LogC3 / AWG3',
    },
    0x0204e900: {
        'sc': '以ARRI LogC3伽马与ARRI Wide Gamut 3色域录制（基准ISO 800）。',
        'tc': '以ARRI LogC3伽瑪與ARRI Wide Gamut 3色域錄製（基準ISO 800）。',
        'ja': 'ARRI LogC3ガンマとARRI Wide Gamut 3色域で記録します（基準ISO 800）。',
        'en': 'Records using ARRI LogC3 gamma and ARRI Wide Gamut 3 color space (Base ISO 800).',
    },
    0x0204e901: {
        'sc': 'RED Log3G10 / RWG',
        'tc': 'RED Log3G10 / RWG',
        'ja': 'RED Log3G10 / RWG',
        'en': 'RED Log3G10 / RWG',
    },
    0x0204e902: {
        'sc': '以RED Log3G10伽马与REDWideGamutRGB色域录制（基准ISO 800）。',
        'tc': '以RED Log3G10伽瑪與REDWideGamutRGB色域錄製（基準ISO 800）。',
        'ja': 'RED Log3G10ガンマとREDWideGamutRGB色域で記録します（基準ISO 800）。',
        'en': 'Records using RED Log3G10 gamma and REDWideGamutRGB color space (Base ISO 800).',
    },
    # Method 26: Double Exposure + Full-Screen Ghost Overlay + Cont. Burst Guard (MID 499 / 0x1f3)
    # Allocated at 0x0204e903..0x0204e910 (14 SIDs, zero collision with Path C 0x0204e8ff..0x0204e902)
    0x0204e903: {
        'sc': '多重曝光',
        'tc': '多重曝光',
        'ja': '多重露光',
        'en': 'Double Exposure',
    },
    0x0204e904: {
        'sc': '关',
        'tc': '關',
        'ja': '切',
        'en': 'Off',
    },
    0x0204e905: {
        'sc': '平均',
        'tc': '平均',
        'ja': '平均',
        'en': 'Average',
    },
    0x0204e906: {
        'sc': '亮部',
        'tc': '亮部',
        'ja': '比較明',
        'en': 'Brighten',
    },
    0x0204e907: {
        'sc': '暗部',
        'tc': '暗部',
        'ja': '比較暗',
        'en': 'Darken',
    },
    0x0204e908: {
        'sc': '叠加',
        'tc': '疊加',
        'ja': '加算',
        'en': 'Additive',
    },
    0x0204e909: {
        'sc': '仅限JPG/RAW+JPG',
        'tc': '僅限JPG/RAW+JPG',
        'ja': 'JPEG/RAW+JPEGのみ',
        'en': 'JPEG or RAW+JPEG only',
    },
    0x0204e90a: {
        'sc': '拍摄两张照片并在机内合成为一张多重曝光JPEG，支持取景重影辅助。',
        'tc': '拍攝兩張相片並在機內合成為一張多重曝光JPEG，支援取景重影輔助。',
        'ja': '2枚の静止画をカメラ内で合成し多重露光JPEGを作成します（ライブビュー重影表示対応）。',
        'en': 'Combines 2 still images in-camera into a double-exposure JPEG with liveview ghost overlay.',
    },
    0x0204e90b: {
        'sc': '关闭机内多重曝光功能。',
        'tc': '關閉機內多重曝光功能。',
        'ja': '多重露光機能をオフにします。',
        'en': 'Disables in-camera double exposure.',
    },
    0x0204e90c: {
        'sc': '平均：将两张照片按50%权重平均混合。',
        'tc': '平均：將兩張相片按50%權重平均混合。',
        'ja': '平均：2枚の画像を等比率で平均合成します。',
        'en': 'Average: blends both shots with equal 50/50 weight.',
    },
    0x0204e90d: {
        'sc': '亮部：逐像素保留两张照片中更亮的像素。',
        'tc': '亮部：逐像素保留兩張相片中更亮的像素。',
        'ja': '比較明：各画素のより明るい値を採用して合成します。',
        'en': 'Brighten: keeps the brighter pixel value at each position.',
    },
    0x0204e90e: {
        'sc': '暗部：逐像素保留两张照片中更暗的像素。',
        'tc': '暗部：逐像素保留兩張相片中更暗的像素。',
        'ja': '比較暗：各画素のより暗い値を採用して合成します。',
        'en': 'Darken: keeps the darker pixel value at each position.',
    },
    0x0204e90f: {
        'sc': '叠加：将两张照片像素值相加并饱和截断。',
        'tc': '疊加：將兩張相片像素值相加並飽和截断。',
        'ja': '加算：2枚の画像の画素値を加算して合成します。',
        'en': 'Additive: sums pixel values from both shots with saturation.',
    },
    0x0204e910: {
        'sc': '当前拍摄模式下不可用',
        'tc': '目前過片模式下不可用',
        'ja': '現在のドライブモードでは使用不可',
        'en': 'Unavailable in this Drive Mode',
    },
    # Method 27: 3rd-Party Lens WB Compensation (副厂矫正, MID 169 / pub 0x0a8)
    # Allocated at 0x0204e911..0x0204e917 (7 SIDs -> 109 total custom UXC SIDs across 34 languages)
    0x0204e911: {
        'sc': '副厂矫正',
        'tc': '副廠矯正',
        'ja': 'サードパーティ補正',
        'en': '3rd-Party Lens WB',
    },
    0x0204e912: {
        'sc': '启用已匹配副厂镜头的白平衡矫正',
        'tc': '啟用已匹配副廠鏡頭的白平衡矯正',
        'ja': '一致したレンズのWB補正を有効にする',
        'en': 'Apply matched 3rd-party lens WB',
    },
    0x0204e913: {
        'sc': '关闭副厂镜头白平衡矫正（使用原厂白平衡）',
        'tc': '關閉副廠鏡頭白平衡矯正（使用原廠白平衡）',
        'ja': 'サードパーティレンズWB補正をオフにする',
        'en': 'Disable 3rd-party lens WB (stock WB)',
    },
    0x0204e914: {
        'sc': '未导入校准文件（SD根目录LENSWB.BIN）',
        'tc': '未匯入校準檔案（SD根目錄LENSWB.BIN）',
        'ja': '補正ファイル未読込（SDルートLENSWB.BIN）',
        'en': 'No LENSWB.BIN imported (SD root)',
    },
    0x0204e915: {
        'sc': '当前镜头无型号信息，已禁用',
        'tc': '目前鏡頭無型號資訊，已停用',
        'ja': 'レンズ型番情報なし（無効）',
        'en': 'No lens model info (disabled)',
    },
    0x0204e916: {
        'sc': '当前镜头无匹配校准数据，已禁用',
        'tc': '目前鏡頭無匹配校準資料，已停用',
        'ja': '一致する補正データなし（無効）',
        'en': 'No matching lens data (disabled)',
    },
    0x0204e917: {
        'sc': '已匹配当前镜头校准数据；开/关实时生效',
        'tc': '已匹配目前鏡頭校準資料；開/關即時生效',
        'ja': '一致する補正データあり（リアルタイム反映）',
        'en': 'Matched lens calibration; live On/Off',
    },
    # Method 30: 3.5mm Mic-In One-Shot LTC Timecode Jam-Sync (MID 170 / 0x0aa / pub 0x0a9)
    # Allocated at 0x0204e918..0x0204e923 (12 SIDs -> 121 total custom UXC SIDs across 34 languages)
    0x0204e918: {
        'sc': '3.5mm LTC同步',
        'tc': '3.5mm LTC同步',
        'ja': '3.5mm LTC同期',
        'en': '3.5mm LTC Sync',
    },
    0x0204e919: {
        'sc': '从3.5mm麦口读取LTC时间码并一键同步（仅视频/S&Q待机）。',
        'tc': '從3.5mm麥口讀取LTC時間碼並一鍵同步（僅影片/S&Q待機）。',
        'ja': '3.5mmマイク入力からSMPTE LTCを読み取りTCをワンタッチ同期（動画/S&Q待機専用）。',
        'en': 'Read SMPTE LTC from 3.5mm Mic-In to jam-sync TC (Movie/S&Q Stby).',
    },
    0x0204e91a: {
        'sc': '按OK同步',
        'tc': '按OK同步',
        'ja': 'OKで同期',
        'en': 'Press OK',
    },
    0x0204e91b: {
        'sc': '检测中...',
        'tc': '檢測中...',
        'ja': '検出中...',
        'en': 'Syncing...',
    },
    0x0204e91c: {
        'sc': '未检测到LTC',
        'tc': '未檢測到LTC',
        'ja': 'LTC未検出',
        'en': 'No LTC',
    },
    0x0204e91d: {
        'sc': 'LTC时间码同步成功',
        'tc': 'LTC時間碼同步成功',
        'ja': 'LTCタイムコードを同期しました。',
        'en': 'LTC timecode synced.',
    },
    0x0204e91e: {
        'sc': '未检测到LTC信号（请插3.5mm麦口）',
        'tc': '未檢測到LTC訊號（請插3.5mm麥口）',
        'ja': 'LTC信号が検出されません（3.5mmマイク入力を確認）。',
        'en': 'No LTC signal detected (check 3.5mm Mic-In).',
    },
    0x0204e91f: {
        'sc': '音频电平过低或削波，请检查麦口电平',
        'tc': '音訊電平過低或削波，請檢查麥口電平',
        'ja': '音声レベルが低すぎるかクリップしています。マイク入力レベルを確認してください。',
        'en': 'Audio level too low or clipped. Check Mic-In level.',
    },
    0x0204e920: {
        'sc': '仅视频/S&Q待机模式可用',
        'tc': '僅影片/S&Q待機模式可用',
        'ja': '動画/S&Q待機モード専用です。',
        'en': 'Movie/S&Q Standby mode only.',
    },
    0x0204e921: {
        'sc': '录制中或RAW录制时不可同步LTC',
        'tc': '錄製中或RAW錄製時不可同步LTC',
        'ja': '録画中またはRAW録画中はLTC同期できません。',
        'en': 'Unavailable while recording.',
    },
    0x0204e922: {
        'sc': 'USB流式传输开启时不可同步LTC',
        'tc': 'USB串流開啟時不可同步LTC',
        'ja': 'USBストリーミング中はLTC同期できません。',
        'en': 'Unavailable during USB Streaming.',
    },
    0x0204e923: {
        'sc': '已同步外部LTC；建议将Time Code Run设为Free Run',
        'tc': '已同步外部LTC；建議將Time Code Run設為Free Run',
        'ja': '外部LTC同期済み。同期維持のためTime Code RunをFree Runに設定してください。',
        'en': 'LTC synced. Set Time Code Run to Free Run to hold sync.',
    },
    # Method 20: Waveform Position (MID 0x043f), Waveform Size (MID 0x043d) & Waveform Smoothing (MID 0x0442)
    # (16 strings: 0x0204e924..0x0204e933)
    0x0204e924: {'sc': '波形图位置', 'tc': '波形圖位置', 'ja': '波形モニター位置', 'en': 'Waveform Position'},
    0x0204e925: {
        'sc': '设置波形图在屏幕上显示的角落。',
        'tc': '設定波形圖在螢幕上顯示的角落。',
        'ja': '波形モニターを表示する画面の隅を設定します。',
        'en': 'Sets the screen corner where the waveform is displayed.',
    },
    0x0204e926: {'sc': '右下', 'tc': '右下', 'ja': '右下', 'en': 'Bottom Right'},
    0x0204e927: {'sc': '左下', 'tc': '左下', 'ja': '左下', 'en': 'Bottom Left'},
    0x0204e928: {'sc': '右上', 'tc': '右上', 'ja': '右上', 'en': 'Top Right'},
    0x0204e929: {'sc': '左上', 'tc': '左上', 'ja': '左上', 'en': 'Top Left'},
    0x0204e92a: {
        'sc': '在屏幕的所选角落显示波形图。',
        'tc': '在螢幕的所選角落顯示波形圖。',
        'ja': '選択した画面の隅に波形モニターを表示します。',
        'en': 'Displays the waveform in the selected corner of the screen.',
    },
    0x0204e92b: {'sc': '波形图大小', 'tc': '波形圖大小', 'ja': '波形モニターサイズ', 'en': 'Waveform Size'},
    0x0204e92c: {
        'sc': '设置波形图的显示大小。',
        'tc': '設定波形圖的顯示大小。',
        'ja': '波形モニターの表示サイズを設定します。',
        'en': 'Sets the display size of the waveform.',
    },
    0x0204e92d: {'sc': '小', 'tc': '小', 'ja': '小', 'en': 'Small'},
    0x0204e92e: {'sc': '中', 'tc': '中', 'ja': '中', 'en': 'Medium'},
    0x0204e92f: {'sc': '大', 'tc': '大', 'ja': '大', 'en': 'Large'},
    0x0204e930: {
        'sc': '小：标准大小。中：1.5倍。大：2倍。',
        'tc': '小：標準大小。中：1.5倍。大：2倍。',
        'ja': '小：標準サイズ。中：1.5倍。大：2倍。',
        'en': 'Small: standard size. Medium: 1.5x. Large: 2x.',
    },
    0x0204e931: {'sc': '波形图平滑', 'tc': '波形圖平滑', 'ja': '波形モニタースムージング', 'en': 'Waveform Smoothing'},
    0x0204e932: {
        'sc': '混合相邻的波形列，使中、大尺寸下的波形更平滑。',
        'tc': '混合相鄰的波形列，使中、大尺寸下的波形更平滑。',
        'ja': '隣接する波形の列をなじませ、中・大サイズで波形を滑らかに表示します。',
        'en': 'Blends neighbouring waveform columns so the trace looks smoother at Medium and Large.',
    },
    0x0204e933: {
        'sc': '开：在中、大尺寸下平滑显示。关：按测量列原样显示。',
        'tc': '開：在中、大尺寸下平滑顯示。關：按測量列原樣顯示。',
        'ja': '入：中・大サイズで滑らかに表示します。切：測定した列をそのまま表示します。',
        'en': 'On: smoother trace at Medium and Large. Off: draws the measured columns as they are.',
    },
    # Method 32: BIG6 Home screen (scr7286_0001) scan-mode badge strings (3 SIDs: OG, 1.2x, 1.1x)
    0x0204e934: {'sc': 'OG', 'tc': 'OG', 'ja': 'OG', 'en': 'OG'},
    0x0204e935: {'sc': '1.2x', 'tc': '1.2x', 'ja': '1.2x', 'en': '1.2x'},
    0x0204e936: {'sc': '1.1x', 'tc': '1.1x', 'ja': '1.1x', 'en': '1.1x'},
    # Method 35: MID 34 24th row XAVC HS 3.2K 100p (2 SIDs)
    0x0204e937: {
        'sc': 'XAVC HS 3.2K 100p',
        'tc': 'XAVC HS 3.2K 100p',
        'ja': 'XAVC HS 3.2K 100p',
        'en': 'XAVC HS 3.2K 100p',
    },
    0x0204e938: {
        'sc': '1.1x裁切3200×1792 100p HEVC 10-bit 4:2:2/4:2:0高帧率录制（仅限PAL制式，需关闭Proxy）。',
        'tc': '1.1x裁切3200×1792 100p HEVC 10-bit 4:2:2/4:2:0高影格率錄製（僅限PAL制式，需關閉Proxy）。',
        'ja': '1.1倍クロップ3200×1792 100p HEVC 10-bit 4:2:2/4:2:0ハイフレームレート記録（PAL専用・Proxy切）。',
        'en': '1.1x crop 3200x1792 100p HEVC 10-bit 4:2:2/4:2:0 recording (PAL only, Proxy Off).',
    },
    # Method 36: MID 34 25th row XAVC HS S35 4K 3:2 (2 SIDs)
    0x0204e939: {
        'sc': 'XAVC HS S35 4K 3:2',
        'tc': 'XAVC HS S35 4K 3:2',
        'ja': 'XAVC HS S35 4K 3:2',
        'en': 'XAVC HS S35 4K 3:2',
    },
    0x0204e93a: {
        'sc': 'S35 1.4x裁切3840×2560 3:2 HEVC 10-bit 50p录制（仅限PAL制式，需关闭Proxy）。',
        'tc': 'S35 1.4x裁切3840×2560 3:2 HEVC 10-bit 50p錄製（僅限PAL制式，需關閉Proxy）。',
        'ja': 'S35 1.4倍クロップ3840×2560 3:2 HEVC 10-bit 50p記録（PAL専用・Proxy切）。',
        'en': 'S35 1.4x crop 3840x2560 3:2 HEVC 10-bit PAL 50p recording (PAL only, Proxy Off).',
    },
    # Method 25 (expanded): Panasonic V-Log / V-Gamut, FUJIFILM F-Log2 / F-Gamut,
    # FUJIFILM F-Log2 C / F-Gamut C in ColorGamut_0x9d (6 SIDs -> 150 total custom UXC SIDs across 34 languages)
    0x0204e93b: {
        'sc': 'V-Log / V-Gamut',
        'tc': 'V-Log / V-Gamut',
        'ja': 'V-Log / V-Gamut',
        'en': 'V-Log / V-Gamut',
    },
    0x0204e93c: {
        'sc': '以Panasonic V-Log伽马与V-Gamut色域录制（基准ISO 800）。',
        'tc': '以Panasonic V-Log伽瑪與V-Gamut色域錄製（基準ISO 800）。',
        'ja': 'Panasonic V-LogガンマとV-Gamut色域で記録します（基準ISO 800）。',
        'en': 'Records using Panasonic V-Log gamma and V-Gamut color space (Base ISO 800).',
    },
    0x0204e93d: {
        'sc': 'F-Log2 / F-Gamut',
        'tc': 'F-Log2 / F-Gamut',
        'ja': 'F-Log2 / F-Gamut',
        'en': 'F-Log2 / F-Gamut',
    },
    0x0204e93e: {
        'sc': '以FUJIFILM F-Log2伽马与F-Gamut色域录制（基准ISO 800）。',
        'tc': '以FUJIFILM F-Log2伽瑪與F-Gamut色域錄製（基準ISO 800）。',
        'ja': 'FUJIFILM F-Log2ガンマとF-Gamut色域で記録します（基準ISO 800）。',
        'en': 'Records using FUJIFILM F-Log2 gamma and F-Gamut color space (Base ISO 800).',
    },
    0x0204e93f: {
        'sc': 'F-Log2 C / F-Gamut C',
        'tc': 'F-Log2 C / F-Gamut C',
        'ja': 'F-Log2 C / F-Gamut C',
        'en': 'F-Log2 C / F-Gamut C',
    },
    0x0204e940: {
        'sc': '以FUJIFILM F-Log2伽马与F-Gamut C色域录制（基准ISO 800）。',
        'tc': '以FUJIFILM F-Log2伽瑪與F-Gamut C色域錄製（基準ISO 800）。',
        'ja': 'FUJIFILM F-Log2ガンマとF-Gamut C色域で記録します（基準ISO 800）。',
        'en': 'Records using FUJIFILM F-Log2 gamma and F-Gamut C color space (Base ISO 800).',
    },
}


# Method 20 layout presets: dormant Display Option leaves reused as Waveform Position / Size /
# Smoothing. Their get/set/commit/disabled RELAs point at wfm2_menu_*; wfm2_menu_commit_bypass
# skips Sony's PRM commit for these leaves, so the dormant apids 0x0817 / 0x0815 / 0x081a are
# never written.
WFM2_MENU_POS_LEAF = 0x05928450     # MID 0x043f (stock Shoot. Timing Display, apid 0x0817)
WFM2_MENU_SIZE_LEAF = 0x05913fb8    # MID 0x043d (stock De-Squeeze Display, apid 0x0815)
WFM2_MENU_SMOOTH_LEAF = 0x05932710  # MID 0x0442 (stock On/Off leaf, apid 0x081a)

# r_offset -> (expected_old_addend, symbol, also_patch_slot), merged into patch_appfw's rela_updates.
WFM2_LAYOUT_RELA: dict[int, tuple[int, str, bool]] = {
    WFM2_MENU_POS_LEAF + 0x78: (0x1c4e61c, 'wfm2_menu_pos_get', True),
    WFM2_MENU_POS_LEAF + 0x80: (0x1cc14e0, 'wfm2_menu_pos_set', True),
    WFM2_MENU_POS_LEAF + 0x88: (0x1cd5f98, 'wfm2_menu_pos_commit', True),
    WFM2_MENU_POS_LEAF + 0xa8: (0x1c4e45c, 'wfm2_menu_pos_disabled', True),
    WFM2_MENU_SIZE_LEAF + 0x78: (0x1c4e814, 'wfm2_menu_size_get', True),
    WFM2_MENU_SIZE_LEAF + 0x80: (0x1cc12f8, 'wfm2_menu_size_set', True),
    WFM2_MENU_SIZE_LEAF + 0x88: (0x1cd5f18, 'wfm2_menu_size_commit', True),
    WFM2_MENU_SIZE_LEAF + 0xa8: (0x1c4e734, 'wfm2_menu_size_disabled', True),
    WFM2_MENU_SMOOTH_LEAF + 0x78: (0x1c4e1bc, 'wfm2_menu_smooth_get', True),
    WFM2_MENU_SMOOTH_LEAF + 0x80: (0x1cc17bc, 'wfm2_menu_smooth_set', True),
    WFM2_MENU_SMOOTH_LEAF + 0x88: (0x1cd6058, 'wfm2_menu_smooth_commit', True),
    WFM2_MENU_SMOOTH_LEAF + 0xa8: (0x1c4e114, 'wfm2_menu_smooth_disabled', True),
}

WFM2_LAYOUT_BINDINGS: dict[str, int] = {
    'wfm2_menu_pos_leaf_va': WFM2_MENU_POS_LEAF,
    'wfm2_menu_size_leaf_va': WFM2_MENU_SIZE_LEAF,
    'wfm2_menu_smooth_leaf_va': WFM2_MENU_SMOOTH_LEAF,
    'wfm2_menu_commit_skip_ret': 0x01c15604,
}

WFM2_LAYOUT_GC_ROOTS = [
    'wfm2_menu_commit_bypass',
    'wfm2_menu_pos_get', 'wfm2_menu_pos_set', 'wfm2_menu_pos_commit', 'wfm2_menu_pos_disabled',
    'wfm2_menu_size_get', 'wfm2_menu_size_set', 'wfm2_menu_size_commit', 'wfm2_menu_size_disabled',
    'wfm2_menu_smooth_get', 'wfm2_menu_smooth_set', 'wfm2_menu_smooth_commit', 'wfm2_menu_smooth_disabled',
]

# Group 0x3a slots 5..11: move MID 0x043f / 0x043d / 0x0442 right below Waveform Display
# (MID 0x0443). Slot 12 (MID 0x0446 Level on Histogram) is unchanged.
# (slot VA, old MID, old leaf, new MID, new leaf)
WFM2_LAYOUT_GROUP_SLOTS = (
    (0x0510bd90, 0x043d, 0x05913fb8, 0x043e, 0x05917548),
    (0x0510bda8, 0x043e, 0x05917548, 0x0440, 0x05914bb8),
    (0x0510bdc0, 0x043f, 0x05928450, 0x0441, 0x05908bc0),
    (0x0510bdd8, 0x0440, 0x05914bb8, 0x0443, 0x059147f8),
    (0x0510bdf0, 0x0441, 0x05908bc0, 0x043f, 0x05928450),
    (0x0510be08, 0x0442, 0x05932710, 0x043d, 0x05913fb8),
    (0x0510be20, 0x0443, 0x059147f8, 0x0442, 0x05932710),
)


def patch_wfm2_layout_menu(getva, putva) -> dict[int, tuple[int, int, bool]]:
    """Expose MID 0x043f (Waveform Position, 4 presets), MID 0x043d (Waveform Size, 3 presets) and
    MID 0x0442 (Waveform Smoothing, stock On / Off) in Setup > Display Option. Returns the in-place group-slot RELA addend changes in
    rela_const_updates form {r_offset: (old_addend, new_addend, True)}; the caller applies those
    and WFM2_LAYOUT_RELA."""
    def u32(v: int) -> bytes:
        return struct.pack('<I', v)

    # opt_t0 None keeps the stock option titles (Smoothing's On / Off).
    for leaf, exp_t, exp_h, new_t, new_h, exp_cnt, opts, opt_va0, alias0, dis0, opt_t0, opt_h in (
        (WFM2_MENU_POS_LEAF, 0x021c63db, 0x021c63cc, 0x0204e924, 0x0204e925, 7, 4,
         0x04017f70, 0x0cce, 0x00120ac4, 0x0204e926, 0x0204e92a),
        (WFM2_MENU_SIZE_LEAF, 0x021c6e17, 0x021c6e16, 0x0204e92b, 0x0204e92c, 3, 3,
         0x03fea070, 0x0cc9, 0x00120abf, 0x0204e92d, 0x0204e930),
        (WFM2_MENU_SMOOTH_LEAF, 0x021c6534, 0x021c6531, 0x0204e931, 0x0204e932, 2, 2,
         0x04025170, 0x0cdc, 0x00120ad2, None, 0x0204e933),
    ):
        assert getva(leaf, 4) == u32(exp_t), f'leaf {leaf:#x} title'
        assert getva(leaf + 0x0c, 4) == u32(exp_h), f'leaf {leaf:#x} help'
        assert getva(leaf + 0x52, 2) == b'\x00\x00', f'leaf {leaf:#x} already visible'
        assert getva(leaf + 0x54, 4) == u32(exp_cnt), f'leaf {leaf:#x} option count'
        putva(leaf, u32(new_t))
        putva(leaf + 0x0c, u32(new_h))
        putva(leaf + 0x52, b'\x01\x00')
        putva(leaf + 0x54, u32(opts))
        for k in range(opts):
            opt_va = opt_va0 + k * 0x80
            assert getva(opt_va, 4) == u32(alias0 + k), f'option {opt_va:#x} alias'
            assert getva(opt_va + 0x34, 4) == u32(k), f'option {opt_va:#x} raw'
            assert getva(opt_va + 0x74, 4) == u32(dis0 + k), f'option {opt_va:#x} disable rule'
            if opt_t0 is not None:
                putva(opt_va + 0x08, u32(opt_t0 + k))
            putva(opt_va + 0x10, u32(opt_h))
            putva(opt_va + 0x6a, b'\x01\x00')
            # The stock rules (e.g. De-Squeeze, Shoot. Timing) grey these options out; never disable them.
            putva(opt_va + 0x74, u32(0x00121086))

    # Note: 0x03eb07a0..0x03ebb658 is std::map<option_id, owner_pub_id> (NOT MenuDB pages) and
    # MUST stay 100% stock byte-identical; MID 0x043d / 0x043f / 0x0442 already live in Group 0x3a.

    assert getva(0x0510bd10, 8) == struct.pack('<Q', 13), 'Group 0x3a count'
    slot_relas: dict[int, tuple[int, int, bool]] = {}
    for slot_va, old_mid, old_leaf, new_mid, new_leaf in WFM2_LAYOUT_GROUP_SLOTS:
        assert getva(slot_va, 24) == struct.pack('<3Q', old_mid, old_leaf, 0), f'Group 0x3a slot {slot_va:#x}'
        putva(slot_va, struct.pack('<3Q', new_mid, new_leaf, 0))
        slot_relas[slot_va + 8] = (old_leaf, new_leaf, True)
    return slot_relas


def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def load_main_ap_chain(input_ap: Path, main_symbols_path: Path, main_module_elf_path: Path) -> tuple[bytes, dict]:
    """Load unified main appFw.so and resolve all PH[26] chain targets & MPR callback sites dynamically."""
    from elftools.elf.elffile import ELFFile

    ap_build = json.loads(main_symbols_path.read_text(encoding='utf-8'))
    raw = input_ap.read_bytes()
    if 'output_ap_sha256' in ap_build:
        assert sha256_bytes(raw) == ap_build['output_ap_sha256'], (
            f'appFw.so SHA mismatch vs main symbols JSON: {sha256_bytes(raw)} != {ap_build["output_ap_sha256"]}'
        )
    msyms = {k: int(v, 16) for k, v in ap_build['symbols'].items()}
    chain_targets = {
        'main_trace_mpr_callback': msyms['port_trace_mpr_callback'],
        'main_inhibit_caution_get_data': msyms['port_inhibit_caution_get_data'],
        'main_inhibit_caution_clear': msyms['port_inhibit_caution_clear'],
        'main_dcal_menu_commit_bypass': msyms['port_dcal_menu_commit_bypass'],
        'main_custcl_disabled_caution': msyms['port_custcl_disabled_caution'],
        'main_cp_power_suspend': msyms['og_cp_power_suspend'],
        # Method 22 (hsb-menu) dynamic PH[26] bindings
        'ap_hsb_get_mode': msyms['ap_hsb_get_mode'],
        'ap_hsb_get_flags': msyms['ap_hsb_get_flags'],
        'ap_hsb_set_mode': msyms['ap_hsb_set_mode'],
        # Method 23 (cdng-menu 4-row) dynamic PH[26] bindings & mainline chain targets
        'ap_cdng_menu_get_mode': msyms['ap_cdng_menu_get_mode'],
        'ap_cdng_menu_set_mode': msyms['ap_cdng_menu_set_mode'],
        'ap_cdng_menu_commit': msyms['ap_cdng_menu_commit'],
        'ap_cdng_menu_is_disabled': msyms['ap_cdng_menu_is_disabled'],
        'ap_cdng_sub_menu_is_disabled': msyms['ap_cdng_sub_menu_is_disabled'],
        'ap_cdng_res_get': msyms['ap_cdng_res_get'],
        'ap_cdng_res_set': msyms['ap_cdng_res_set'],
        'ap_cdng_res_commit': msyms['ap_cdng_res_commit'],
        'ap_cdng_fps_get': msyms['ap_cdng_fps_get'],
        'ap_cdng_fps_set': msyms['ap_cdng_fps_set'],
        'ap_cdng_fps_commit': msyms['ap_cdng_fps_commit'],
        'ap_cdng_comp_get': msyms['ap_cdng_comp_get'],
        'ap_cdng_comp_set': msyms['ap_cdng_comp_set'],
        'ap_cdng_comp_commit': msyms['ap_cdng_comp_commit'],
        'ap_cdng_option_disabled_reason': msyms['ap_cdng_option_disabled_reason'],
        'og_cdng_res_rows': msyms['og_cdng_res_rows'],
        'main_option_disabled': msyms['port_option_disabled'],
        'main_cached_option_disabled': msyms['port_cached_option_disabled'],
        'main_option_disabled_caution': msyms['port_option_disabled_caution'],
        'main_native_option_predicate': msyms['og_native_option_predicate'],
        'ap_cdng_want_apsc_val': msyms['ap_cdng_want_apsc_val'],
        'ap_cdng_interlock_active': msyms['ap_cdng_interlock_active'],
        'ap_cdng_should_block_stock_rec': msyms['ap_cdng_should_block_stock_rec'],
        'ap_cdng_should_block_mpr_rec_cmd': msyms['ap_cdng_should_block_mpr_rec_cmd'],
        'ap_cdng_is_recording': msyms['ap_cdng_is_recording'],
        'ap_cdng_on_rec_trigger': msyms['ap_cdng_on_rec_trigger'],
        # Pre-RAW Snapshot & Restore PH[26] bindings
        'og_native_menu_commit': msyms['og_native_menu_commit'],
        'og_movie_adapter_active_mode': msyms['og_movie_adapter_active_mode'],
        'og_movie_adapter_busy': msyms['og_movie_adapter_busy'],
        'og_r358_ff_active': msyms['og_r358_ff_active'],
        'og_deferred_custom_raw': msyms['og_deferred_custom_raw'],
        'og_movie_dial_active': msyms['og_movie_dial_active'],
        'og_live_movie_active': msyms['og_live_movie_active'],
        'og_sq_mode_active': msyms['og_sq_mode_active'],
        'og_sq_ff_parked': msyms['og_sq_ff_parked'],
        'og_native_menu_has_staged': msyms['og_native_menu_has_staged'],
        'og_r358_commit_ff': msyms['og_r358_commit_ff'],
        'og_movie_adapter_before_stock_commit': msyms['og_movie_adapter_before_stock_commit'],
        'main_leaf_00ac_disabled': msyms['port_proxy_leaf_disabled'],
        'main_leaf_00af_disabled': msyms['port_apsc_leaf_disabled'],
        'main_toggle_super_35mm': msyms['port_toggle_super_35mm'],
        'main_set_super_35mm': msyms['port_set_super_35mm'],
        'main_rec_start_entry': msyms['port_rec_start_entry'],
        'main_rec_start_entry_alt': msyms['port_rec_start_entry_alt'],
        'main_rec_start_guard_43': msyms['port_rec_start_guard_43'],
        'main_rec_start_guard_44': msyms['port_rec_start_guard_44'],
        'main_rec_start_guard_45': msyms['port_rec_start_guard_45'],
        # Path C (ARRI LogC3 / RED Log3G10) dynamic PH[26] bindings & chain targets
        'g_log_profile_mode': msyms['g_log_profile_mode'],
        'ap_lut_effective_log_profile': msyms['ap_lut_effective_log_profile'],
        'ap_lut_sync_log_profile_live': msyms['ap_lut_sync_log_profile_live'],
        'main_bulk4063_hook': msyms['ap_bulk4063_hook'],
        'main_35k_set_setting_load': msyms['port_35k_set_setting_load'],
        'main_og_set_setting_save': msyms['port_og_set_setting_save'],
        'main_og_save_expand_mr': msyms['port_og_save_expand_mr'],
        # Method 26 (Double Exposure + Ghost Overlay + OSD Synthesis Banner) PH[26] chain targets
        'main_dcal_ui_draw_fb': msyms['port_dcal_ui_draw_fb'],
        'main_dcal_ui_pre_present': msyms['ap_dcal_ui_pre_present'],
        'main_dcal_ui_is_open': msyms['ap_dcal_ui_is_open'],
        'main_dcal_ui_dispatch_event': msyms['port_dcal_ui_dispatch_event'],
        'main_dcal_ui_dispatch_event_sys': msyms['port_dcal_ui_dispatch_event_sys'],
        'main_mpr_pb_start': msyms['port_mpr_pb_start'],
        # S&Q Policy PH[26] binding
        'og_sq_suspend_ff': msyms['og_sq_suspend_ff'],
        # 3.5K->HD 120p/100p removal PH[26] bindings
        'og_movie_or_still_menu_allowed': msyms['og_movie_or_still_menu_allowed'],
        'og_35k_hd_active': msyms['og_35k_hd_active'],
        # Cine EI / Cine EI Quick & 3.2K 100p / S35 4K 3:2 PH[26] bindings
        'ap_lut_avail_lt_2': msyms['ap_lut_avail_lt_2'],
        'main_ap_iso_hook': msyms['ap_iso_hook'],
        'main_ap_bulk4063_post_lut': msyms['ap_bulk4063_post_lut'],
        'main_ap_lut_set_param': msyms['ap_lut_set_param'],
        'main_port_58k_format_wire': msyms['port_58k_format_wire'],
        'main_port_mpr_set_movie_param_1': msyms['port_mpr_set_movie_param_1'],
        'main_port_mpr_set_movie_param_2': msyms['port_mpr_set_movie_param_2'],
        'port_option_cache': msyms['port_option_cache'],
    }
    # Dynamically resolve mainline PH[27] internal BSS state symbols from main module ELF
    # (ZERO hardcoded 0x93f.... addresses; strict st_size assertions for ABI safety!)
    mef = ELFFile(io.BytesIO(main_module_elf_path.read_bytes()))
    m_symtab = mef.get_section_by_name('.symtab')
    mod_bss_specs = {
        'ad_phase': (4,),
        'ad_applied_mode': (4,),
        'ad_mr_loading': (4,),
        'ad_mr_recall_pending': (4,),
        'ad_idle_settle_ticks': (4,),
        'ad_need_cp_verify': (4,),
        'ad_mpr_standby': (4,),
        'ad_saved_mode': (4,),
        'ad_saved_loaded': (4,),
        'ad_deferred_ff_only': (4,),
        'ad_mr_desired_ff': (4,),
        'ad_req_id': (8,),
        'ad_carrier_slots': (72,),
        'ad_carrier_slots_loaded': (4,),
        'ad_carrier_slots_lock': (4,),
        'ad_mr_table': (32,),
        'ad_mr_loaded': (4,),
        'ad_target_cfg': (24,),
        'ad_target_alias': (4,),
        'ad_target_ntsc': (4,),
        'ad_rec_active': (4,),
        'ad_writer_busy': (4,),
        'ad_cp_tx_seq': (4,),
        'og_carrier_io_lock': (4,),
        'cdng_carrier_sync_pending': (4,),
        'cdng_boot_synced': (1, 4),
        # Cine EI & 3.2K 100p / S35 4K 3:2 PH[27] BSS bindings
        'g_lut_isp_state': (16,),
        'g_saved': (66,),
        'leaf_image': (192,),
        'stock_disabled': (8,),
        'stock_disabled_hd': (8,),
        'stock_disabled_hs4k': (8,),
        'stock_disabled_sihd': (8,),
        'engine': (8,),
        # CinemaDNG .SRAW v3 WB metadata fix (+0 B PH[26])
        'cdng_sraw_clip_exif': (208,),
        'cdng_sraw_clip_exif_valid': (1,),
        'cdng_meta_ui_shadow': (208,),
        # Post-REC RAW Thumbnail (raw_thumb_ap.c) PH[27] BSS bindings
        'cdng_rec_active': (4,),
        'cdng_rec_state_val': (4,),
        'cdng_rec_thread_alive': (4,),
    }
    sq_orig_fn_map = {
        'save_current_carrier_state_if_applicable': 'orig_save_current_carrier_state_if_applicable',
        'apply_target_carrier_params': 'orig_apply_target_carrier_params',
        'og_movie_adapter_restore_stock_alias': 'orig_og_movie_adapter_restore_stock_alias',
        'set_ff_carrier_fps': 'orig_set_ff_carrier_fps',
        # 9 PH[26] helper/entry bindings for 3.5K->HD & S&Q
        'any_active_mode_in_mask': 'orig_any_active_mode_in_mask',
        'ensure_saved_mode': 'orig_ensure_saved_mode',
        'carrier_ok_for': 'orig_carrier_ok_for',
        'og_carrier_slots_load': 'orig_og_carrier_slots_load',
        'custom_option_disabled': 'orig_custom_option_disabled',
        'sq_cap_fps_val_ok': 'orig_sq_cap_fps_val_ok',
        'clear_stale_fw_if_needed': 'orig_clear_stale_fw_if_needed',
        'port_og_mr_cp_pre': 'orig_port_og_mr_cp_pre',
        'og_movie_adapter_before_cp_format': 'orig_og_movie_adapter_before_cp_format',
        # Cross-Dial Normal Movie carrier-slot bindings (+0 B PH[26])
        'og_carrier_slots_save': 'orig_og_carrier_slots_save',
        'ensure_carrier_slots_loaded': 'orig_ensure_carrier_slots_loaded',
        'restore_s4k_fps_for': 'orig_restore_s4k_fps_for',
        'restore_s4k_quality_for': 'orig_restore_s4k_quality_for',
        'restore_shd_fps_for': 'orig_restore_shd_fps_for',
        'og_native_menu_tick_cleanup': 'orig_og_native_menu_tick_cleanup',
        'og_native_menu_stock_commit': 'orig_og_native_menu_stock_commit',
        # Cine EI & 3.2K 100p / S35 4K 3:2 PH[26] helper bindings
        'patch_iso_slog3': 'orig_patch_iso_slog3',
        'send_lut_words': 'main_send_lut_words',
        'send_iso_uipc': 'main_send_iso_uipc',
        'ap_lut_sync_after_mr_load': 'orig_ap_lut_sync_after_mr_load',
        'og_native_menu_install': 'orig_og_native_menu_install',
        'og_native_menu_get': 'orig_og_native_menu_get',
        'og_native_menu_set': 'orig_og_native_menu_set',
        'og_58k_wire_active': 'orig_og_58k_wire_active',
        'og_58k_prepare_format_input': 'orig_og_58k_prepare_format_input',
        'og_fps_lock_hs4k_active': 'orig_og_fps_lock_hs4k_active',
        'og_proxy_menu_forbidden': 'orig_og_proxy_menu_forbidden',
        'og_apsc_forbidden': 'orig_og_apsc_forbidden',
        'og_manual_apsc_crop_active': 'og_manual_apsc_crop_active',
        # Extended-HS REC-block, idle-tick, switch-finish/fail/abort hooks
        'og_rec_start_blocked_reason': 'orig_og_rec_start_blocked_reason',
        'og_tick_is_idle': 'orig_og_tick_is_idle',
        'finish_switch_cycle': 'orig_finish_switch_cycle',
        'fail_current_switch': 'orig_fail_current_switch',
        'abort_active_phase': 'orig_abort_active_phase',
        # CinemaDNG .SRAW v3 WB metadata fix (+0 B PH[26])
        'cdng_bcopy': 'orig_cdng_bcopy',
        'cdng_sraw_build_file_header': 'orig_cdng_sraw_build_file_header',
        'cdng_sraw_build_frm3': 'orig_cdng_sraw_build_frm3',
        # DMM 0x62A double-allocation deadlock fix (+0 B PH[26])
        'ap_util_ensure_dmm62a': 'orig_ap_util_ensure_dmm62a',
    }
    sq_owner_names = {
        'og_native_option_vis_predicate',
        'port_og_mr_cp_pre',
        'og_movie_adapter_before_cp_format',
        'maybe_auto_reconcile_idle',
        'og_build_ordinary_hint',
        'adapter_resolve',
        'og_deferred_custom_raw',
        'og_movie_adapter_tick',
        'adapter_submit',
        'port_58k_apsc_wire',
        'port_58k_frame_size_wire',
        'cdng_meta_capture_ui',
        'read_raw_observation',
    }
    sq_owners: dict[str, tuple[int, int]] = {}
    og_movie_register_titles_va = 0
    for s in m_symtab.iter_symbols():
        if s.name == 'og_movie_register.titles' and s['st_size'] == 32:
            assert og_movie_register_titles_va == 0, 'Duplicate og_movie_register.titles in module.elf'
            og_movie_register_titles_va = int(s['st_value'])
        if s.name in mod_bss_specs:
            assert s['st_size'] in mod_bss_specs[s.name], (
                f'Unexpected st_size for {s.name}: {s["st_size"]} not in {mod_bss_specs[s.name]}'
            )
            assert s.name not in chain_targets, f'Duplicate mainline BSS symbol {s.name}'
            chain_targets[s.name] = int(s['st_value'])
        elif s.name in sq_orig_fn_map:
            key = sq_orig_fn_map[s.name]
            assert s['st_size'] > 0 and key not in chain_targets, (
                f'Invalid/duplicate PH[26] S&Q orig fn {s.name}: size={s["st_size"]}'
            )
            chain_targets[key] = int(s['st_value'])
        if s.name in sq_owner_names and s['st_info']['type'] == 'STT_FUNC' and s['st_size'] > 0:
            assert s.name not in sq_owners, f'Duplicate PH[26] owner fn {s.name}'
            sq_owners[s.name] = (int(s['st_value']), int(s['st_size']))
    missing_bss = set(mod_bss_specs) - set(chain_targets)
    assert not missing_bss, f'Missing mainline BSS symbols in module.elf: {sorted(missing_bss)}'
    missing_sq_orig = set(sq_orig_fn_map.values()) - set(chain_targets)
    assert not missing_sq_orig, f'Missing PH[26] S&Q orig fns in module.elf: {sorted(missing_sq_orig)}'
    missing_sq_owners = sq_owner_names - set(sq_owners)
    assert not missing_sq_owners, f'Missing PH[26] owner fns in module.elf: {sorted(missing_sq_owners)}'
    chain_targets['main_native_option_vis_predicate'] = sq_owners['og_native_option_vis_predicate'][0]
    assert og_movie_register_titles_va != 0, 'Missing og_movie_register.titles (32 B) in mainline module.elf'
    chain_targets['og_movie_register_titles'] = og_movie_register_titles_va
    # Dynamically scan PH[26] for the 4 recording start/stop `mov w1, #0x1007/0x100a/0x1031/0x1006; bl port_trace_mpr_callback` sites
    ef = ELFFile(io.BytesIO(raw))
    loads_main = [(s['p_offset'], s['p_vaddr'], s['p_filesz'])
                  for s in ef.iter_segments() if s['p_type'] == 'PT_LOAD']
    for rf_key, rf_pc in (('main_update_rec_frame_lcd', 0x0218e5d8),
                          ('main_update_rec_frame_evf', 0x0219a1a8)):
        w_rf = struct.unpack_from('<I', raw, va_to_off(loads_main, rf_pc, 4))[0]
        chain_targets[rf_key] = decode_branch_target(w_rf, rf_pc)
    ph26 = ef.get_segment(26).header
    ph26_va = ph26['p_vaddr']
    ph26_bytes = raw[ph26['p_offset']:ph26['p_offset'] + ph26['p_filesz']]
    want_mov = {
        0x528200e1: 0x1007,  # mov w1, #0x1007 (MPR_STOPPED)
        0x52820141: 0x100a,  # mov w1, #0x100a (MPR_ALL_WRITTEN)
        0x52820621: 0x1031,  # mov w1, #0x1031 (MPR_EXIT)
        0x528200c1: 0x1006,  # mov w1, #0x1006 (MPR_STARTED)
    }
    mpr_cb_sites: dict[int, int] = {}
    tgt_trace = chain_targets['main_trace_mpr_callback']
    for off in range(4, len(ph26_bytes), 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0xfc000000) == 0x94000000:
            pc = ph26_va + off
            if decode_branch_target(w, pc) == tgt_trace:
                prev_w = struct.unpack_from('<I', ph26_bytes, off - 4)[0]
                if prev_w in want_mov:
                    ev = want_mov[prev_w]
                    assert ev not in mpr_cb_sites, f'duplicate MPR callback site for {ev:#x}'
                    mpr_cb_sites[ev] = pc
    assert set(mpr_cb_sites) == {0x1007, 0x100a, 0x1031, 0x1006}, f'Incomplete MPR callback sites: {mpr_cb_sites}'
    # Dynamically scan PH[26] for the single DCALPRE1 registration (inside ui_open_overlay)
    # while preserving DCALPUSH 100% transparently.
    # Supports both direct `BL 0x017175d0` (1 DCALPRE1 + 1 DCALPUSH) and LLVM `-Oz` outlined
    # tail thunk `movk x1,#0x414c,lsl#32; movk x1,#0x4443,lsl#48; b 0x017175d0` (where
    # me_dbl_dcal_reg_cb_hook checks magic == DCALPRE1 and forwards DCALPUSH unchanged).
    dcal_pre_sites: list[int] = []
    dcal_push_sites: list[int] = []
    dcal_reg_outlined = False
    dcal_outlined_thunk = 0
    dcal_reg_hook_site = 0
    dcal_reg_hook_link = True
    for off in range(24, len(ph26_bytes), 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0xfc000000) == 0x94000000:
            pc = ph26_va + off
            if decode_branch_target(w, pc) == 0x017175d0:
                prev6 = [struct.unpack_from('<I', ph26_bytes, off - 4 * k)[0] for k in range(1, 7)]
                if 0xd288a621 in prev6 and 0xf2aa0a41 in prev6:    # mov x1,#0x4531 + movk x1,#0x5052,lsl#16 ("DCALPRE1")
                    dcal_pre_sites.append(pc)
                elif 0xd28a6901 in prev6 and 0xf2aa0aa1 in prev6:  # mov x1,#0x5348 + movk x1,#0x5055,lsl#16 ("DCALPUSH")
                    dcal_push_sites.append(pc)
                else:
                    raise AssertionError(f'Unexpected BL 0x017175d0 @ {pc:#x} in PH[26]')
    if len(dcal_pre_sites) == 1 and len(dcal_push_sites) == 1:
        dcal_reg_hook_site = dcal_pre_sites[0]
        dcal_reg_hook_link = True
    else:
        assert not dcal_pre_sites and not dcal_push_sites, (
            f'Unexpected partial direct DCAL BLs in PH[26]: pre={dcal_pre_sites}, push={dcal_push_sites}'
        )
        out_b_sites: list[int] = []
        for off in range(8, len(ph26_bytes), 4):
            w = struct.unpack_from('<I', ph26_bytes, off)[0]
            if (w & 0xfc000000) == 0x14000000:
                pc = ph26_va + off
                if decode_branch_target(w, pc) == 0x017175d0:
                    w_m2 = struct.unpack_from('<I', ph26_bytes, off - 8)[0]
                    w_m1 = struct.unpack_from('<I', ph26_bytes, off - 4)[0]
                    assert (w_m2, w_m1) == (0xf2c82981, 0xf2e88861), (
                        f'Unexpected outlined B 0x017175d0 @ {pc:#x} prologue: ({w_m2:#x}, {w_m1:#x})'
                    )
                    out_b_sites.append(pc)
        assert len(out_b_sites) == 1, f'Expected 1 outlined B 0x017175d0 in PH[26], got {out_b_sites}'
        dcal_reg_outlined = True
        dcal_reg_hook_site = out_b_sites[0]
        dcal_reg_hook_link = False
        dcal_outlined_thunk = dcal_reg_hook_site - 8
        for off in range(24, len(ph26_bytes), 4):
            w = struct.unpack_from('<I', ph26_bytes, off)[0]
            if (w & 0xfc000000) == 0x94000000:
                pc = ph26_va + off
                if decode_branch_target(w, pc) == dcal_outlined_thunk:
                    prev6 = [struct.unpack_from('<I', ph26_bytes, off - 4 * k)[0] for k in range(1, 7)]
                    if 0xd288a621 in prev6 and 0xf2aa0a41 in prev6:
                        dcal_pre_sites.append(pc)
                    elif 0xd28a6901 in prev6 and 0xf2aa0aa1 in prev6:
                        dcal_push_sites.append(pc)
                    else:
                        raise AssertionError(f'Unexpected caller of outlined DCAL thunk @ {pc:#x}')
        assert len(dcal_pre_sites) == 1 and len(dcal_push_sites) == 1, (
            f'Expected 1 DCALPRE1 + 1 DCALPUSH caller of outlined thunk {dcal_outlined_thunk:#x}, '
            f'got pre={dcal_pre_sites}, push={dcal_push_sites}'
        )
    prev_raw = ap_build['cdng_prev_sites']
    cdng_prev_sites: dict[str, tuple[int, int]] = {}
    for pname in ('cdng_prev_on_toggle', 'cdng_prev_poll_step', 'cdng_prev_is_pending'):
        ent = prev_raw[pname]
        fn_va = int(ent['fn'], 16)
        bl_va = int(ent['bl'], 16)
        assert fn_va == msyms[pname], f'{pname}: fn {fn_va:#x} != symbol {msyms[pname]:#x}'
        cdng_prev_sites[pname] = (bl_va, fn_va)
    # LensWB unconditional tick_worker BL seam exported by mainline AP build
    lwb_tick_raw = ap_build.get('lenswb_tick_bl')
    assert lwb_tick_raw is not None, 'main symbols JSON missing lenswb_tick_bl (rebuild mainline AP first!)'
    if isinstance(lwb_tick_raw, dict):
        lenswb_tick_bl = int(lwb_tick_raw['bl'], 16)
        lenswb_tick_fn = int(lwb_tick_raw['fn'], 16)
    else:
        lenswb_tick_bl = int(lwb_tick_raw, 16)
        lenswb_tick_fn = msyms['lenswb_tick_poll']
    # S&Q 5 PH[26] -> PH[28] BL seams exported by mainline AP build
    sq_raw = ap_build.get('sq_seam_sites')
    assert sq_raw is not None, 'main symbols JSON missing sq_seam_sites (rebuild mainline AP first!)'
    sq_seam_sites: dict[str, tuple[int, int]] = {}
    for sname in (
        'sq_is_true_sq_stub',
        'sq_mode_allowed_stub',
        'sq_ff_crop_override_stub',
        'sq_on_enter_policy_stub',
        'sq_cap_fps_option_disabled_stub',
    ):
        ent = sq_raw[sname]
        fn_va = int(ent['fn'], 16)
        bl_va = int(ent['bl'], 16)
        assert fn_va == msyms[sname], f'{sname}: fn {fn_va:#x} != symbol {msyms[sname]:#x}'
        sq_seam_sites[sname] = (bl_va, fn_va)
    assert set(sq_seam_sites) == {
        'sq_is_true_sq_stub',
        'sq_mode_allowed_stub',
        'sq_ff_crop_override_stub',
        'sq_on_enter_policy_stub',
        'sq_cap_fps_option_disabled_stub',
    }
    # Dynamically discover & validate all 14 internal PH[26] B/BL call sites
    # targeting the 4 S&Q carrier/restore/FF helpers (no brittle hardcoded raw VAs).
    sq_orig_rev = {
        chain_targets['orig_save_current_carrier_state_if_applicable']: ('sq_slots_save_carrier_hook', 'orig_save_current_carrier_state_if_applicable'),
        chain_targets['orig_apply_target_carrier_params']: ('sq_slots_apply_target_hook', 'orig_apply_target_carrier_params'),
        chain_targets['orig_og_movie_adapter_restore_stock_alias']: ('sq_slots_restore_stock_hook', 'orig_og_movie_adapter_restore_stock_alias'),
        chain_targets['orig_set_ff_carrier_fps']: ('sq_slots_set_ff_hook', 'orig_set_ff_carrier_fps'),
    }
    sq_slot_call_sites: list[tuple[int, int, str, bool]] = []
    sq_site_counts: dict[str, int] = {
        'sq_slots_save_carrier_hook': 0,
        'sq_slots_apply_target_hook': 0,
        'sq_slots_restore_stock_hook': 0,
        'sq_slots_set_ff_hook': 0,
    }
    for off in range(0, len(ph26_bytes), 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0x7c000000) == 0x14000000:
            pc = ph26_va + off
            tgt = decode_branch_target(w, pc)
            if tgt in sq_orig_rev:
                hook_sym, _orig_key = sq_orig_rev[tgt]
                is_bl = (w & 0x80000000) != 0
                sq_slot_call_sites.append((pc, tgt, hook_sym, is_bl))
                sq_site_counts[hook_sym] += 1
    expected_sq_counts = {
        'sq_slots_save_carrier_hook': 7,
        'sq_slots_apply_target_hook': 3,
        'sq_slots_restore_stock_hook': 2,
        'sq_slots_set_ff_hook': 2,
    }
    assert sq_site_counts == expected_sq_counts, (
        f'Unexpected PH[26] S&Q slot call site counts: {sq_site_counts} != {expected_sq_counts}'
    )
    assert len(sq_slot_call_sites) == 14

    # Dynamically discover & validate all 13 PH[26]
    # B/BL call sites (+ 3 raw entry Bs on og_35k_hd_active, port_og_mr_cp_pre, and
    # og_movie_adapter_before_cp_format = 16 total PH[26] -> PH[28] redirects; 4 read-only
    # carrier_ok_for callers stay strictly untouched!).
    vis_va, vis_sz = sq_owners['og_native_option_vis_predicate']
    mr_va, mr_sz = sq_owners['port_og_mr_cp_pre']
    cpfmt_va, cpfmt_sz = sq_owners['og_movie_adapter_before_cp_format']
    rec_va, rec_sz = sq_owners['maybe_auto_reconcile_idle']
    sq_35k_hd_call_sites: list[tuple[int, int, str, bool]] = []
    sq_35k_hd_counts: dict[str, int] = {
        'sq_option_vis_predicate_tail_hook': 0,
        'sq_custom_option_disabled_hook': 0,
        'sq_cap_fps_val_ok_hook': 0,
        'sq_carrier_ok_clamp_shd_mr_hook': 0,
        'sq_carrier_ok_clamp_shd_cpfmt_hook': 0,
        'sq_carrier_ok_clamp_shd_reconcile_hook': 0,
        'sq_carrier_slots_load_hook': 0,
    }
    untouched_carrier_ok_sites = 0
    for off in range(0, len(ph26_bytes), 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0x7c000000) != 0x14000000:
            continue
        pc = ph26_va + off
        tgt = decode_branch_target(w, pc)
        is_bl = (w & 0x80000000) != 0
        if tgt == 0x01c9f0c4 and not is_bl and vis_va <= pc < vis_va + vis_sz:
            sq_35k_hd_call_sites.append((pc, tgt, 'sq_option_vis_predicate_tail_hook', False))
            sq_35k_hd_counts['sq_option_vis_predicate_tail_hook'] += 1
        elif tgt == chain_targets['orig_custom_option_disabled']:
            assert is_bl, f'Expected BL custom_option_disabled @ {pc:#x}'
            sq_35k_hd_call_sites.append((pc, tgt, 'k32_custom_option_disabled_hook', True))
            sq_35k_hd_counts['sq_custom_option_disabled_hook'] += 1
        elif tgt == chain_targets['orig_sq_cap_fps_val_ok']:
            assert is_bl, f'Expected BL sq_cap_fps_val_ok @ {pc:#x}'
            sq_35k_hd_call_sites.append((pc, tgt, 'sq_cap_fps_val_ok_hook', True))
            sq_35k_hd_counts['sq_cap_fps_val_ok_hook'] += 1
        elif tgt == chain_targets['orig_carrier_ok_for']:
            if mr_va <= pc < mr_va + mr_sz:
                assert is_bl, f'Expected BL carrier_ok_for in port_og_mr_cp_pre @ {pc:#x}'
                sq_35k_hd_call_sites.append((pc, tgt, 'sq_carrier_ok_clamp_shd_mr_hook', True))
                sq_35k_hd_counts['sq_carrier_ok_clamp_shd_mr_hook'] += 1
            elif cpfmt_va <= pc < cpfmt_va + cpfmt_sz:
                assert is_bl, f'Expected BL carrier_ok_for in before_cp_format @ {pc:#x}'
                sq_35k_hd_call_sites.append((pc, tgt, 'sq_carrier_ok_clamp_shd_cpfmt_hook', True))
                sq_35k_hd_counts['sq_carrier_ok_clamp_shd_cpfmt_hook'] += 1
            elif rec_va <= pc < rec_va + rec_sz:
                assert is_bl, f'Expected BL carrier_ok_for in maybe_auto_reconcile_idle @ {pc:#x}'
                sq_35k_hd_call_sites.append((pc, tgt, 'sq_carrier_ok_clamp_shd_reconcile_hook', True))
                sq_35k_hd_counts['sq_carrier_ok_clamp_shd_reconcile_hook'] += 1
            else:
                untouched_carrier_ok_sites += 1
        elif tgt == chain_targets['orig_og_carrier_slots_load']:
            assert is_bl, f'Expected BL og_carrier_slots_load @ {pc:#x}'
            sq_35k_hd_call_sites.append((pc, tgt, 'sq_carrier_slots_load_hook', True))
            sq_35k_hd_counts['sq_carrier_slots_load_hook'] += 1
    expected_35k_hd_counts = {
        'sq_option_vis_predicate_tail_hook': 1,
        'sq_custom_option_disabled_hook': 2,
        'sq_cap_fps_val_ok_hook': 6,
        'sq_carrier_ok_clamp_shd_mr_hook': 1,
        'sq_carrier_ok_clamp_shd_cpfmt_hook': 1,
        'sq_carrier_ok_clamp_shd_reconcile_hook': 1,
        'sq_carrier_slots_load_hook': 1,
    }
    assert sq_35k_hd_counts == expected_35k_hd_counts, (
        f'Unexpected PH[26] 3.5K-HD call site counts: {sq_35k_hd_counts} != {expected_35k_hd_counts}'
    )
    assert untouched_carrier_ok_sites == 4, (
        f'Expected 4 untouched read-only carrier_ok_for sites, got {untouched_carrier_ok_sites}'
    )
    assert len(sq_35k_hd_call_sites) == 13

    # Dynamically discover & validate the 5 BLs inside og_build_ordinary_hint &
    # adapter_resolve targeting restore_s4k_fps_for, restore_s4k_quality_for, & restore_shd_fps_for
    # so MR0 ad_carrier_slots AND MR!=0 volatile g_sq_nm_mr_slots stay 100% unified!
    hint_va, hint_sz = sq_owners['og_build_ordinary_hint']
    res_va, res_sz = sq_owners['adapter_resolve']
    v687_rev = {
        chain_targets['orig_restore_s4k_fps_for']: 'sq_nm_restore_s4k_fps_hook',
        chain_targets['orig_restore_s4k_quality_for']: 'sq_nm_restore_s4k_quality_hook',
        chain_targets['orig_restore_shd_fps_for']: 'sq_nm_restore_shd_fps_hook',
    }
    sq_nm_call_sites: list[tuple[int, int, str, bool]] = []
    sq_nm_counts: dict[str, int] = {
        'sq_nm_restore_s4k_fps_hook': 0,
        'sq_nm_restore_s4k_quality_hook': 0,
        'sq_nm_restore_shd_fps_hook': 0,
    }
    for off in range(0, len(ph26_bytes), 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0x7c000000) != 0x14000000:
            continue
        pc = ph26_va + off
        if not ((hint_va <= pc < hint_va + hint_sz) or (res_va <= pc < res_va + res_sz)):
            continue
        tgt = decode_branch_target(w, pc)
        if tgt in v687_rev:
            is_bl = (w & 0x80000000) != 0
            assert is_bl, f'Expected BL @ {pc:#x} -> {tgt:#x}'
            hk = v687_rev[tgt]
            sq_nm_call_sites.append((pc, tgt, hk, True))
            sq_nm_counts[hk] += 1
    expected_nm_counts = {
        'sq_nm_restore_s4k_fps_hook': 2,
        'sq_nm_restore_s4k_quality_hook': 2,
        'sq_nm_restore_shd_fps_hook': 1,
    }
    assert sq_nm_counts == expected_nm_counts, (
        f'Unexpected PH[26] Normal Movie call site counts: {sq_nm_counts} != {expected_nm_counts}'
    )
    assert len(sq_nm_call_sites) == 5

    # Cross-Dial Normal Movie carrier-slot & clamp hooks (+0 B PH[26]):
    #   1. og_deferred_custom_raw -> BL carrier_ok_for -> sq_carrier_ok_clamp_shd_deferred_hook
    #   2. og_movie_adapter_tick  -> BL og_native_menu_tick_cleanup -> sq_idle_tick_cleanup_hook
    #   3. adapter_submit         -> live park BL og_native_menu_stock_commit -> sq_adapter_submit_park_commit_hook
    def_va, def_sz = sq_owners['og_deferred_custom_raw']
    tick_va, tick_sz = sq_owners['og_movie_adapter_tick']
    sub_va, sub_sz = sq_owners['adapter_submit']
    def_carrier_ok_sites: list[tuple[int, int]] = []
    tick_cleanup_sites: list[tuple[int, int]] = []
    sub_stock_commit_sites: list[tuple[int, int]] = []
    for off in range(0, len(ph26_bytes), 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0x7c000000) != 0x14000000:
            continue
        pc = ph26_va + off
        tgt = decode_branch_target(w, pc)
        is_bl = (w & 0x80000000) != 0
        if def_va <= pc < def_va + def_sz and tgt == chain_targets['orig_carrier_ok_for']:
            assert is_bl, f'Expected BL carrier_ok_for in og_deferred_custom_raw @ {pc:#x}'
            def_carrier_ok_sites.append((pc, tgt))
        elif tick_va <= pc < tick_va + tick_sz and tgt == chain_targets['orig_og_native_menu_tick_cleanup']:
            assert is_bl, f'Expected BL og_native_menu_tick_cleanup in og_movie_adapter_tick @ {pc:#x}'
            tick_cleanup_sites.append((pc, tgt))
        elif sub_va <= pc < sub_va + sub_sz and tgt == chain_targets['orig_og_native_menu_stock_commit']:
            assert is_bl, f'Expected BL og_native_menu_stock_commit in adapter_submit @ {pc:#x}'
            sub_stock_commit_sites.append((pc, tgt))
    assert len(def_carrier_ok_sites) == 1, f'Expected 1 BL carrier_ok_for in og_deferred_custom_raw, got {def_carrier_ok_sites}'
    assert len(tick_cleanup_sites) == 1, f'Expected 1 BL og_native_menu_tick_cleanup in og_movie_adapter_tick, got {tick_cleanup_sites}'
    assert len(sub_stock_commit_sites) == 3, f'Expected 3 BL og_native_menu_stock_commit in adapter_submit, got {sub_stock_commit_sites}'
    park_commit_pc, park_commit_tgt = max(sub_stock_commit_sites, key=lambda x: x[0])
    assert sub_va + sub_sz - 16 <= park_commit_pc < sub_va + sub_sz, (
        f'Expected adapter_submit park commit BL near tail [{sub_va:#x}..{sub_va+sub_sz:#x}), got {park_commit_pc:#x}'
    )
    sq_nm_extra_call_sites: list[tuple[int, int, str, bool]] = [
        (def_carrier_ok_sites[0][0], def_carrier_ok_sites[0][1], 'sq_carrier_ok_clamp_shd_deferred_hook', True),
        (tick_cleanup_sites[0][0], tick_cleanup_sites[0][1], 'k32_idle_tick_cleanup_hook', True),
        (park_commit_pc, park_commit_tgt, 'sq_adapter_submit_park_commit_hook', True),
    ]

    # Dynamically discover Cine EI & 3.2K 100p / S35 4K 3:2 PH[26] B/BL call sites
    apsc_wire_va, apsc_wire_sz = sq_owners['port_58k_apsc_wire']
    fsize_wire_va, fsize_wire_sz = sq_owners['port_58k_frame_size_wire']
    cine_ei_ph26_sites: list[tuple[int, int, str, bool]] = []
    k32_ph26_call_sites: list[tuple[int, int, str, bool]] = []
    ext_counts: dict[str, int] = {
        'cine_ei_patch_iso_slog3': 0,
        'cine_ei_sync_after_mr_load_hook': 0,
        'k32_native_menu_install_hook': 0,
        'k32_prepare_format_input_hook': 0,
        'k32_or_58k_wire_active_hook': 0,
        'k32_fps_lock_hs4k_active_hook': 0,
        'k32_proxy_menu_forbidden_hook': 0,
        'k32_apsc_forbidden_hook': 0,
    }
    for off in range(0, len(ph26_bytes), 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0x7c000000) != 0x14000000:
            continue
        pc = ph26_va + off
        tgt = decode_branch_target(w, pc)
        is_bl = (w & 0x80000000) != 0
        if tgt == chain_targets['orig_patch_iso_slog3']:
            cine_ei_ph26_sites.append((pc, tgt, 'cine_ei_patch_iso_slog3', is_bl))
            ext_counts['cine_ei_patch_iso_slog3'] += 1
        elif tgt == chain_targets['orig_ap_lut_sync_after_mr_load']:
            cine_ei_ph26_sites.append((pc, tgt, 'cine_ei_sync_after_mr_load_hook', is_bl))
            ext_counts['cine_ei_sync_after_mr_load_hook'] += 1
        elif tgt == chain_targets['orig_og_native_menu_install']:
            assert is_bl, f'Expected BL og_native_menu_install @ {pc:#x}'
            k32_ph26_call_sites.append((pc, tgt, 'k32_native_menu_install_hook', True))
            ext_counts['k32_native_menu_install_hook'] += 1
        elif tgt == chain_targets['orig_og_58k_prepare_format_input']:
            assert is_bl, f'Expected BL og_58k_prepare_format_input @ {pc:#x}'
            k32_ph26_call_sites.append((pc, tgt, 'k32_prepare_format_input_hook', True))
            ext_counts['k32_prepare_format_input_hook'] += 1
        elif tgt == chain_targets['orig_og_58k_wire_active'] and (
            (apsc_wire_va <= pc < apsc_wire_va + apsc_wire_sz) or
            (fsize_wire_va <= pc < fsize_wire_va + fsize_wire_sz)
        ):
            assert is_bl, f'Expected BL og_58k_wire_active @ {pc:#x}'
            k32_ph26_call_sites.append((pc, tgt, 'k32_or_58k_wire_active_hook', True))
            ext_counts['k32_or_58k_wire_active_hook'] += 1
        elif tgt == chain_targets['orig_og_fps_lock_hs4k_active']:
            assert is_bl, f'Expected BL og_fps_lock_hs4k_active @ {pc:#x}'
            k32_ph26_call_sites.append((pc, tgt, 'k32_fps_lock_hs4k_active_hook', True))
            ext_counts['k32_fps_lock_hs4k_active_hook'] += 1
        elif tgt == chain_targets['orig_og_proxy_menu_forbidden']:
            assert is_bl, f'Expected BL og_proxy_menu_forbidden @ {pc:#x}'
            k32_ph26_call_sites.append((pc, tgt, 'k32_proxy_menu_forbidden_hook', True))
            ext_counts['k32_proxy_menu_forbidden_hook'] += 1
        elif tgt == chain_targets['orig_og_apsc_forbidden']:
            assert is_bl, f'Expected BL og_apsc_forbidden @ {pc:#x}'
            k32_ph26_call_sites.append((pc, tgt, 'k32_apsc_forbidden_hook', True))
            ext_counts['k32_apsc_forbidden_hook'] += 1
    expected_ext_counts = {
        'cine_ei_patch_iso_slog3': 3,
        'cine_ei_sync_after_mr_load_hook': 1,
        'k32_native_menu_install_hook': 1,
        'k32_prepare_format_input_hook': 1,
        'k32_or_58k_wire_active_hook': 2,
        'k32_fps_lock_hs4k_active_hook': 3,
        'k32_proxy_menu_forbidden_hook': 2,
        'k32_apsc_forbidden_hook': 6,
    }
    assert ext_counts == expected_ext_counts, (
        f'Unexpected PH[26] Cine EI / Extended-HS call site counts: {ext_counts} != {expected_ext_counts}'
    )

    # CinemaDNG .SRAW v3 WB metadata fix (+0 B PH[26]): dynamically locate the unique
    # `BL 0x028f31c4` (native_act_wb_k_get) and post-leave shadow `cdng_bcopy` inside
    # PH[26] cdng_meta_capture_ui().
    cap_va, cap_sz = sq_owners['cdng_meta_capture_ui']
    cap_wb_k_bls: list[int] = []
    cap_leave_bls: list[int] = []
    cap_all_bls: list[tuple[int, int]] = []
    for off in range(cap_va - ph26_va, cap_va - ph26_va + cap_sz, 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0xfc000000) != 0x94000000:
            continue
        pc = ph26_va + off
        tgt = decode_branch_target(w, pc)
        cap_all_bls.append((pc, tgt))
        if tgt == 0x028f31c4:
            cap_wb_k_bls.append(pc)
        elif tgt == 0x02ee6ec4:
            cap_leave_bls.append(pc)
    assert len(cap_wb_k_bls) == 1, f'Expected 1 BL 0x028f31c4 in cdng_meta_capture_ui, got {cap_wb_k_bls}'
    assert len(cap_leave_bls) == 1, f'Expected 1 BL 0x02ee6ec4 in cdng_meta_capture_ui, got {cap_leave_bls}'
    cap_wb_k_pc = cap_wb_k_bls[0]
    cap_leave_pc = cap_leave_bls[0]
    assert cap_wb_k_pc < cap_leave_pc
    post_leave_bls = [(pc, tgt) for pc, tgt in cap_all_bls if pc > cap_leave_pc]
    assert len(post_leave_bls) == 2, f'Expected 2 post-leave BLs in cdng_meta_capture_ui, got {post_leave_bls}'
    cap_shadow_pc, cap_shadow_tgt = post_leave_bls[0]
    cap_seqlock_pc, cap_seqlock_tgt = post_leave_bls[1]
    assert cap_seqlock_tgt == chain_targets['orig_cdng_bcopy']
    sh_off = cap_shadow_tgt - ph26_va
    w_sh0, w_sh1 = struct.unpack_from('<2I', ph26_bytes, sh_off)
    assert w_sh0 == 0x52801a02 and decode_branch_target(w_sh1, cap_shadow_tgt + 4) == chain_targets['orig_cdng_bcopy']
    cdng_wb_ph26_sites = [
        (cap_wb_k_pc,   0x028f31c4,     'cdng_wb_resolve_kelvin_hook',   True),
        (cap_shadow_pc, cap_shadow_tgt, 'cdng_wb_stamp_meta_bcopy_hook', True),
    ]

    # S35->FF un-gray & True S&Q false-crop fix (+0 B PH[26]): redirect BL 0x028fc254
    # inside PH[26] read_raw_observation() to PH[28] s35_apsc_forced_meta_hook().
    rro_va, rro_sz = sq_owners['read_raw_observation']
    rro_apsc_bls: list[int] = []
    for off in range(rro_va - ph26_va, rro_va - ph26_va + rro_sz, 4):
        w = struct.unpack_from('<I', ph26_bytes, off)[0]
        if (w & 0xfc000000) != 0x94000000:
            continue
        pc = ph26_va + off
        if decode_branch_target(w, pc) == 0x028fc254:
            rro_apsc_bls.append(pc)
    assert len(rro_apsc_bls) == 1, f'Expected 1 BL 0x028fc254 in read_raw_observation, got {rro_apsc_bls}'
    k32_ph26_call_sites.append((rro_apsc_bls[0], 0x028fc254, 's35_apsc_forced_meta_hook', True))

    # Post-REC RAW Thumbnail hook site exported by mainline AP build
    rt_clip_raw = ap_build.get('cdng_clip_finished_site')
    assert isinstance(rt_clip_raw, dict), 'main symbols JSON missing cdng_clip_finished_site'
    rt_clip_fn = int(rt_clip_raw['fn'], 16)
    rt_clip_bl = int(rt_clip_raw['bl'], 16)
    assert rt_clip_fn == msyms['cdng_on_clip_finished_hook']
    w_rt_bl = struct.unpack_from('<I', raw, va_to_off(loads_main, rt_clip_bl, 4))[0]
    assert decode_branch_target(w_rt_bl, rt_clip_bl) == rt_clip_fn
    chain_targets['cdng_on_clip_finished_hook'] = rt_clip_fn

    return raw, {
        'source_ap': str(input_ap),
        'targets': chain_targets,
        'cdng_clip_finished_site': (rt_clip_bl, rt_clip_fn),
        'mpr_cb_sites': [mpr_cb_sites[ev] for ev in (0x1007, 0x100a, 0x1031, 0x1006)],
        'dcal_pre_reg_site': dcal_pre_sites[0],
        'dcal_push_site': dcal_push_sites[0],
        'dcal_reg_outlined': dcal_reg_outlined,
        'dcal_outlined_thunk': dcal_outlined_thunk,
        'dcal_reg_hook_site': dcal_reg_hook_site,
        'dcal_reg_hook_link': dcal_reg_hook_link,
        'cdng_prev_sites': cdng_prev_sites,
        'lenswb_tick_site': (lenswb_tick_bl, lenswb_tick_fn),
        'sq_seam_sites': sq_seam_sites,
        'sq_slot_call_sites': sq_slot_call_sites,
        'sq_35k_hd_call_sites': sq_35k_hd_call_sites,
        'sq_nm_call_sites': sq_nm_call_sites,
        'sq_nm_extra_call_sites': sq_nm_extra_call_sites,
        'cine_ei_ph26_sites': cine_ei_ph26_sites,
        'k32_ph26_call_sites': k32_ph26_call_sites,
        'cdng_wb_ph26_sites': cdng_wb_ph26_sites,
        'has_playback_lut': (b'SL3SG3Ctos709.cube' in ph26_bytes),
    }


# Method 31: Shutter angle on the dial (native/shutter-angle/shutter_angle_ap.S).
# Sony's FX3 Shutter Mode item (MID 441: Exposure group 0x10 slot 0, leaf 0x0590ab98) and its rows 1543 Speed (raw 0)
# and 1544 Angle (raw 1) at 0x03fdd7f0 carry the A7 IV per-product flag (leaf +0x52, row +0x6a) cleared and Sony's
# disable rules (row +0x74); Sony's own get / set / commit (0x01c6c0cc / 0x01cabae8 / 0x01cd40d8) switch the mode live
# and save it. The item's disabled callback (leaf +0xa8, 0x01c6c024) returns the shutter-mode property's "unavailable"
# flag, so it points at shutter_angle_menu_disabled instead. The angle-availability getter 0x0293d634 (HAITA entry
# 0x281) is replaced by shutter_angle_gate, which lets the dial reach the angle drive in Angle mode on movie.
SHUTTER_ANGLE_LEAF = 0x0590ab98
SHUTTER_ANGLE_ROWS = 0x03fdd7f0
SHUTTER_ANGLE_GETTER = 0x0293d634
SHUTTER_ANGLE_GETTER_BODY = '80b402900080349100d4539100040a91c0035fd6'  # adrp/add/add/add x0 -> 0x084c2fa1; ret
SHUTTER_ANGLE_GATE_HOOK = (SHUTTER_ANGLE_GETTER, SHUTTER_ANGLE_GETTER_BODY[:8], 'shutter_angle_gate', False)
SHUTTER_ANGLE_STOCK_DISABLED = 0x01c6c024
SHUTTER_ANGLE_STOCK_VALUE_DISABLED = 0x01c6c05c  # reads the shutter property's +0x16 "angle value unavailable" flag
SHUTTER_ANGLE_VALUE_TABLE_SLOT = 0x0510fec8      # its entry in the availability-getter table
SHUTTER_ANGLE_VALUE_CHECK = 0x026e8bd0           # `ldrb w0, [x0, #0x16]` in the direct angle setter
SHUTTER_ANGLE_VALUE_CHECK_HOOK = (SHUTTER_ANGLE_VALUE_CHECK, '00584039', 'shutter_angle_value_check', False)
# Sony's FX3 Shutter Angle item (MID 443: Exposure group 0x10 slot 3, leaf 0x0590ee08): 29 rows at 0x03fe19f0, raw 0..28
# = 64F..2F (frames) then 360 deg down. Its get / set / commit (0x01c6af84 / 0x01cabcd0 / 0x01cd4118) read and write
# the angle value word through Sony's direct setter 0x026e8c68. Only the angle rows are shown: a frame count is an
# exposure longer than the frame.
SHUTTER_ANGLE_VALUE_LEAF = 0x0590ee08
SHUTTER_ANGLE_VALUE_ROWS = 0x03fe19f0
SHUTTER_ANGLE_VALUE_ROW_COUNT = 29
SHUTTER_ANGLE_FIRST_ANGLE_ROW = 10   # 360 deg
SHUTTER_ANGLE_VALUE_STOCK_DISABLED = 0x01c6a8f4  # reads the angle-value property's +0x14 "unavailable" flag
# The dial: Sony's angle step 0x026e8a08(ctx, step) posts the step to a state machine that never applies it on the
# A7 IV. shutter_angle_step replaces its first instruction and sets the stepped angle through the direct setter.
SHUTTER_ANGLE_STEP = 0x026e8a08
SHUTTER_ANGLE_STEP_HOOK = (SHUTTER_ANGLE_STEP, 'fd7bbca9', 'shutter_angle_step', False)  # stp x29, x30, [sp, #-0x40]!
# The exposure: Sony's set_shut_drive builder 0x035f60ac (every 0x401C to the CP) -> shutter_angle_shut_drive, which in
# movie on Angle sends the exact shutter code that shutter_angle_cp.S teaches the CP to take.
SHUTTER_ANGLE_SHUT_DRIVE = 0x035f60ac
SHUTTER_ANGLE_SHUT_DRIVE_HOOK = (SHUTTER_ANGLE_SHUT_DRIVE, 'fd7bbda9', 'shutter_angle_shut_drive', False)
SHUTTER_ANGLE_STOCK_MODE_COMMIT = 0x01cd40d8
SHUTTER_ANGLE_HOOKS = (SHUTTER_ANGLE_GATE_HOOK, SHUTTER_ANGLE_VALUE_CHECK_HOOK, SHUTTER_ANGLE_STEP_HOOK,
                       SHUTTER_ANGLE_SHUT_DRIVE_HOOK)
# r_offset -> (expected_old_addend, symbol, also_patch_slot), merged into patch_appfw's rela_updates.
SHUTTER_ANGLE_RELA: dict[int, tuple[int, str, bool]] = {
    SHUTTER_ANGLE_LEAF + 0xa8: (SHUTTER_ANGLE_STOCK_DISABLED, 'shutter_angle_menu_disabled', True),
    SHUTTER_ANGLE_LEAF + 0x88: (SHUTTER_ANGLE_STOCK_MODE_COMMIT, 'shutter_angle_mode_commit', True),
    SHUTTER_ANGLE_VALUE_LEAF + 0xa8: (SHUTTER_ANGLE_VALUE_STOCK_DISABLED, 'shutter_angle_value_menu_disabled', True),
    SHUTTER_ANGLE_VALUE_TABLE_SLOT: (SHUTTER_ANGLE_STOCK_VALUE_DISABLED, 'shutter_angle_value_disabled', True),
}
SHUTTER_ANGLE_ROW_RULES = (0x00120557, 0x00120558)  # Sony's disable rules on the Speed / Angle rows
SHUTTER_ANGLE_BINDINGS: dict[str, int] = {
    'shutter_angle_mode_word': 0x07fee1d0,         # read by the shutter-mode getter 0x028f6e38
    'shutter_angle_system_mode_word': 0x07fdb4b8,  # read by the system-mode getter 0x028ecdf8
    'shutter_angle_inhibit_byte': 0x084c2fa1,      # HAITA table 0x084c2d20 + 0x281
    'shutter_angle_stock_disabled': SHUTTER_ANGLE_STOCK_DISABLED,
    'shutter_angle_stock_value_disabled': SHUTTER_ANGLE_STOCK_VALUE_DISABLED,
    'shutter_angle_value_check_cont': SHUTTER_ANGLE_VALUE_CHECK + 4,
    'shutter_angle_stock_value_menu_disabled': SHUTTER_ANGLE_VALUE_STOCK_DISABLED,
    'shutter_angle_value_word': 0x07fee258,        # angle row index, read by the item's getter 0x01c6af84
    'shutter_angle_set_value': 0x026e8c68,         # Sony's direct angle setter, called by the item's commit
    'shutter_angle_step_cont': SHUTTER_ANGLE_STEP + 4,
    'shutter_angle_exposure_mode_word': 0x08002e68,  # getter 0x02909cc8; S&Q = 10..14, 16 (Sony's test 0x02e28e20)
    'shutter_angle_sq_rate_word': 0x07feb8f0,        # getter 0x028f4660; S&Q capture rate 0..15 = 240..1 fps
    'shutter_angle_file_format_word': 0x07feaed0,    # 6..10 = XAVC HS 4K, S 4K, S HD, S-I 4K, S-I HD
    'shutter_angle_movie_rate_words': 0x07feaf48,    # the record rate of each of those formats, 0x28 apart
    'shutter_angle_cp_send': 0x035ed6e0,             # Sony's AP->CP send (queue, msg, len, 0, 0, 0); copies msg
    'shutter_angle_request_id': 0x035e7de4,          # Sony's CP request-id counter
    'shutter_angle_shut_drive_cont': SHUTTER_ANGLE_SHUT_DRIVE + 4,
    'shutter_angle_stock_mode_commit': SHUTTER_ANGLE_STOCK_MODE_COMMIT,
}
SHUTTER_ANGLE_GC_ROOTS = ['shutter_angle_gate', 'shutter_angle_menu_disabled', 'shutter_angle_value_menu_disabled',
                          'shutter_angle_value_disabled', 'shutter_angle_value_check', 'shutter_angle_step',
                          'shutter_angle_shut_drive', 'shutter_angle_mode_commit']


def patch_shutter_angle_menu(getva, putva) -> None:
    """Show MID 441 Shutter Mode (Speed / Angle) and MID 443 Shutter Angle (its angle rows) on the A7 IV, clear those
    rows' disable rules and pin the getter the gate replaces. The disabled callbacks move through SHUTTER_ANGLE_RELA."""
    assert getva(SHUTTER_ANGLE_GETTER, 20) == bytes.fromhex(SHUTTER_ANGLE_GETTER_BODY), 'angle-availability getter'
    assert getva(0x050fedc8, 4) == struct.pack('<I', 0x10), 'Exposure group id'
    assert getva(0x050fedd8, 16) == struct.pack('<QQ', 441, SHUTTER_ANGLE_LEAF), 'Exposure group slot 0'
    leaf = SHUTTER_ANGLE_LEAF
    assert getva(leaf, 4) == struct.pack('<I', 0x02008e2f), 'Shutter Mode title'
    assert getva(leaf + 0x52, 2) == b'\x00\x00', 'Shutter Mode already shown'
    assert getva(leaf + 0x54, 12) == struct.pack('<IQ', 2, SHUTTER_ANGLE_ROWS), 'Shutter Mode rows'
    assert getva(leaf + 0x78, 24) == struct.pack('<QQQ', 0x01c6c0cc, 0x01cabae8, 0x01cd40d8), 'get / set / commit'
    assert getva(leaf + 0xa8, 8) == struct.pack('<Q', SHUTTER_ANGLE_STOCK_DISABLED), 'disabled callback'
    putva(leaf + 0x52, b'\x01\x00')
    for k, alias in enumerate((1543, 1544)):
        row = SHUTTER_ANGLE_ROWS + k * 0x80
        assert getva(row, 4) == struct.pack('<I', alias) and getva(row + 0x34, 4) == struct.pack('<I', k), f'row {alias}'
        assert getva(row + 0x6a, 2) == b'\x00\x00', f'row {alias} already shown'
        assert getva(row + 0x74, 4) == struct.pack('<I', SHUTTER_ANGLE_ROW_RULES[k]), f'row {alias} disable rule'
        putva(row + 0x6a, b'\x01\x00')
        putva(row + 0x74, struct.pack('<I', 0x00121086))  # never disabled
    assert getva(0x050fee08, 16) == struct.pack('<QQ', 443, SHUTTER_ANGLE_VALUE_LEAF), 'Exposure group slot 3'
    leaf = SHUTTER_ANGLE_VALUE_LEAF
    assert getva(leaf, 4) == struct.pack('<I', 0x02008e35), 'Shutter Angle title'
    assert getva(leaf + 0x52, 2) == b'\x00\x00', 'Shutter Angle already shown'
    assert getva(leaf + 0x54, 12) == struct.pack('<IQ', SHUTTER_ANGLE_VALUE_ROW_COUNT, SHUTTER_ANGLE_VALUE_ROWS), \
        'Shutter Angle rows'
    assert getva(leaf + 0x78, 24) == struct.pack('<QQQ', 0x01c6af84, 0x01cabcd0, 0x01cd4118), 'get / set / commit'
    assert getva(leaf + 0xa8, 8) == struct.pack('<Q', SHUTTER_ANGLE_VALUE_STOCK_DISABLED), 'disabled callback'
    putva(leaf + 0x52, b'\x01\x00')
    for k in range(SHUTTER_ANGLE_VALUE_ROW_COUNT):
        row = SHUTTER_ANGLE_VALUE_ROWS + k * 0x80
        assert getva(row, 4) == struct.pack('<I', 1618 + k) and getva(row + 0x34, 4) == struct.pack('<I', k), \
            f'angle row {k}'
        assert getva(row + 0x6a, 2) == b'\x00\x00', f'angle row {k} already shown'
        assert getva(row + 0x74, 4) == struct.pack('<I', 0x001205a2 + k), f'angle row {k} disable rule'
        if k >= SHUTTER_ANGLE_FIRST_ANGLE_ROW:
            putva(row + 0x6a, b'\x01\x00')
            putva(row + 0x74, struct.pack('<I', 0x00121086))  # never disabled


# Method 32: BIG6 Home screen in movie (native/big6-home/big6_home_ap.S). Sony's scr7286_0001 opens on the HOME events
# 0x02160028 / 0x02160029, sent by the HOME custom-key function and by a swipe down when Shooting Screen > Swipe Down is
# "Open Home Screen". The two record getters' `ret` branch to entries that clear the inhibit bytes the open-Home routine
# 0x01bc3f84 and the Swipe Down item read.
BIG6_HOME_STATE_GETTER = 0x02930d00  # adrp/add/add/add x0 -> home_screen_state record 0x081a89f8; ret
BIG6_HOME_STATE_GETTER_BODY = 'e0b402b0008034910068479100603391c0035fd6'
BIG6_SWIPE_DOWN_GETTER = 0x028fa6d8  # adrp/add/add/add x0 -> Swipe Down record 0x07ff13f8; ret
BIG6_SWIPE_DOWN_GETTER_BODY = '80b602f000803491008c409100601b91c0035fd6'
BIG6_SCAN_BADGE_TAIL = 0x024033e4    # scr7286_0001_presenter::update_apsc_s35 epilogue: ldp x19,x20; str w1,[x0,#0x30]; ldp x29,x30; ret
BIG6_SCAN_BADGE_TAIL_BODY = 'f35341a9013000b9fd7bc7a8c0035fd6'
BIG6_SCAN_BADGE_HOOK = 0x024033f0
# Widget 0x1f (scan-mode badge view_string, style 0x02066025 left-aligned, font 0x0207a02e = 26 px):
# At 26 px, "1.2x" is 48.3 px (UniversOTS) / 52.0 px (HeiseiKakuGothW5 / MYingHeiC), which clips at stock w=48.
# Widen w = 48 (0x30) -> 54 (0x36) in both translucent (0x04295cbc) and opaque (0x042966e4) tables;
# x=132 + w=54 = 186 still leaves a 2 px gap before widget [0x0f] (bitrate) at x=188.
BIG6_SCAN_BADGE_LAYOUT_ENTRIES = (0x04295cbc, 0x042966e4)
BIG6_SCAN_BADGE_NEIGHBOR_ENTRIES = (0x0429597c, 0x042963a4)
BIG6_HOOKS = ((BIG6_HOME_STATE_GETTER + 0x10, 'c0035fd6', 'big6_home_state_ret', False),
              (BIG6_SWIPE_DOWN_GETTER + 0x10, 'c0035fd6', 'big6_swipe_down_ret', False),
              (BIG6_SCAN_BADGE_HOOK, 'c0035fd6', 'big6_scan_badge_ret', False))
BIG6_BINDINGS: dict[str, int] = {
    'big6_system_mode_word': 0x07fdb4b8,  # read by the system-mode getter 0x028ecdf8 (3 = movie)
}
BIG6_GC_ROOTS = ['big6_home_state_ret', 'big6_swipe_down_ret', 'big6_scan_badge_ret']
BIG6_HOME_KEY = 0x58a  # master-table key of HOME (leaf 0x05908e00); custom-key slots start with this key, not an index
BIG6_HOME_CK_SLOT = 0x03f92e68      # HOME in the custom-key table's Setup > Operation Customize group
BIG6_CK_A7IV_KEYS = BIG6_HOME_CK_SLOT + 4 + 19 * 14  # the A7 IV's 14 menu-type bytes (model column 19)
# Stock HOME has no menu type on the A7 IV. Display My Menu, its neighbour, has the stills types 0, 1, 5 and the movie
# types 6, 7, 11 (menu type = byte + 8, read by 0x01c17b78); HOME gets only the movie ones.
BIG6_CK_MOVIE_KEYS = (6, 7, 11)
BIG6_SHOOTING_SCREEN_PAGE = 0x0593bb90  # Setup > Touch Operation > Shooting Screen, 9 children, hidden on the A7 IV
BIG6_SHOOTING_SCREEN_LEAF = 0x059560d0  # its child [0], didx 0x3fc
BIG6_SWIPE_DOWN_LEAF = 0x0593dab8       # its child [5], didx 0x401
BIG6_SWIPE_DOWN_ROWS = 0x04030270       # Open Home Screen (0), Off (1)
# The page's other 8 children (Footer Icon Touch, Swipe Right / Left / Up, ...) belong to bodies with touch function
# icons and appear nowhere else in the MenuDB: the page keeps only Swipe Down, so its child [0] slot points at it.
BIG6_RELA = {BIG6_SHOOTING_SCREEN_PAGE + 0x78: (BIG6_SHOOTING_SCREEN_LEAF, BIG6_SWIPE_DOWN_LEAF, True)}
BIG6_NOPS = (
    (0x02981800, '012807b9', 'home_screen_state backup save'),   # str w1, [x0, #0x728]: our movie-only state stays out of it
    (0x02b218f8, '012001b9', 'Swipe Down backup save'),          # str w1, [x0, #0x120]: stock hides the item
    (0x02400aa4, '16020035', 'BIG6 swipe-up exit gate'),         # cbnz w22: swipe up always closes the screen
)


def patch_big6_home(getva, putva) -> None:
    """List HOME for the movie custom keys, show Setup > Touch Operation > Shooting Screen with Swipe Down as its only
    item, keep both settings out of the backup, let swipe up close the screen, and widen scan-mode badge widget 0x1f
    from 48 to 54 px. The getter/badge hooks move through BIG6_HOOKS and the page's child slot through BIG6_RELA."""
    for getter, body in ((BIG6_HOME_STATE_GETTER, BIG6_HOME_STATE_GETTER_BODY),
                         (BIG6_SWIPE_DOWN_GETTER, BIG6_SWIPE_DOWN_GETTER_BODY)):
        assert getva(getter, 20) == bytes.fromhex(body), f'record getter @ {getter:#x}'
    assert getva(0x050dc1c0, 16) == struct.pack('<QQ', BIG6_HOME_KEY, 0x05908e00), 'HOME master entry'
    assert getva(BIG6_HOME_CK_SLOT, 4) == struct.pack('<I', BIG6_HOME_KEY), 'HOME custom-key slot'
    assert getva(BIG6_CK_A7IV_KEYS, 14) == bytes(14), 'HOME A7 IV key types'
    for k in BIG6_CK_MOVIE_KEYS:
        putva(BIG6_CK_A7IV_KEYS + k, b'\x01')
    page = BIG6_SHOOTING_SCREEN_PAGE
    assert getva(page + 0x60, 2) == b'\x00\x00', 'Shooting Screen page already shown'
    assert getva(page + 0x64, 4) == struct.pack('<I', 9), 'Shooting Screen children'
    assert getva(page + 0x70, 16) == struct.pack('<QQ', 0x3fc, BIG6_SHOOTING_SCREEN_LEAF), \
        'Shooting Screen child [0]'
    assert getva(page + 0xc0, 16) == struct.pack('<QQ', 0x401, BIG6_SWIPE_DOWN_LEAF), 'Shooting Screen child [5]'
    putva(page + 0x60, b'\x01\x00')
    putva(page + 0x64, struct.pack('<I', 1))
    putva(page + 0x70, struct.pack('<Q', 0x401))
    leaf = BIG6_SWIPE_DOWN_LEAF
    assert getva(leaf + 0x52, 2) == b'\x00\x00', 'Swipe Down already shown'
    assert getva(leaf + 0x54, 12) == struct.pack('<IQ', 2, BIG6_SWIPE_DOWN_ROWS), 'Swipe Down rows'
    putva(leaf + 0x52, b'\x01\x00')
    for k in range(2):
        row = BIG6_SWIPE_DOWN_ROWS + k * 0x80
        assert getva(row + 0x34, 4) == struct.pack('<I', k), f'Swipe Down row {k}'
        assert getva(row + 0x6a, 2) == b'\x00\x00', f'Swipe Down row {k} already shown'
        putva(row + 0x6a, b'\x01\x00')
    for va, old_hex, what in BIG6_NOPS:
        assert getva(va, 4) == bytes.fromhex(old_hex), what
        putva(va, bytes.fromhex('1f2003d5'))
    assert getva(BIG6_SCAN_BADGE_TAIL, 16) == bytes.fromhex(BIG6_SCAN_BADGE_TAIL_BODY), 'BIG6 update_apsc_s35 tail'
    for entry_va, nbr_va in zip(BIG6_SCAN_BADGE_LAYOUT_ENTRIES, BIG6_SCAN_BADGE_NEIGHBOR_ENTRIES):
        assert getva(entry_va, 12) == struct.pack('<3I', 2, 0x020064e2, 0x02066025), f'BIG6 badge widget @ {entry_va:#x}'
        assert getva(entry_va + 0x24, 12) == struct.pack('<3I', 0x001f0000, 0x00d50084, 0x00260030), \
            f'BIG6 badge rect @ {entry_va:#x}'
        assert getva(nbr_va + 0x28, 4) == struct.pack('<I', 0x00d500bc), f'BIG6 neighbor [0x0f] xy @ {nbr_va:#x}'
        putva(entry_va + 0x2c, struct.pack('<I', 0x00260036))  # w: 48 -> 54 (x=132..186, 2 px gap before x=188)


def _is_x29_or_w29_reg(ins, reg_id: int) -> bool:
    from capstone.arm64 import ARM64_REG_W29, ARM64_REG_X29
    return reg_id in (ARM64_REG_X29, ARM64_REG_W29) or ins.reg_name(reg_id).lower() in ('x29', 'w29', 'fp')


def _writes_x29_or_w29(ins) -> bool:
    from capstone.arm64 import ARM64_OP_MEM, ARM64_OP_REG
    if getattr(ins, 'writeback', False):
        if any(o.type == ARM64_OP_MEM and _is_x29_or_w29_reg(ins, o.mem.base) for o in ins.operands):
            return True
    m = ins.mnemonic.lower()
    if m in ('cmp', 'cmn', 'tst', 'cbz', 'cbnz', 'tbz', 'tbnz',
             'str', 'strb', 'strh', 'stp', 'stnp', 'stur', 'sturb', 'sturh',
             'stlr', 'stlrb', 'stlrh', 'prfm', 'br', 'blr', 'ret'):
        return False
    if not ins.operands:
        return False
    dest_ops = ins.operands[:2] if m in ('ldp', 'ldpsw', 'ldnp', 'ldaxp', 'ldxp') else ins.operands[:1]
    return any(o.type == ARM64_OP_REG and _is_x29_or_w29_reg(ins, o.reg) for o in dest_ops)


def _is_std_fp_x29_write(ins) -> bool:
    from capstone.arm64 import ARM64_OP_MEM
    if getattr(ins, 'writeback', False):
        if any(o.type == ARM64_OP_MEM and _is_x29_or_w29_reg(ins, o.mem.base) for o in ins.operands):
            return False
    m = ins.mnemonic.lower()
    op = ins.op_str.lower()
    if m == 'ldp' and op.startswith(('x29, x30, [sp', 'fp, lr, [sp')):
        return True
    if m == 'ldr' and op.startswith(('x29, [sp', 'fp, [sp')):
        return True
    if m == 'mov' and op in ('x29, sp', 'fp, sp'):
        return True
    if m == 'add' and op.startswith(('x29, sp,', 'fp, sp,')):
        return True
    return False


def self_test_x29_guardrail(md) -> None:
    """Self-test the Capstone x29/w29/fp write detector across 12 positive and negative ARM64 encodings."""
    for label, word, want_write, want_std_fp in (
        ('mov x29, x0',               0xaa0003fd, True,  False),
        ('adrp x29, #0x1000',         0x9000001d, True,  False),
        ('ldr x29, [x0]',             0xf940001d, True,  False),
        ('ldp x0, x29, [sp]',         0xa94077e0, True,  False),
        ('str x0, [x29, #-16]!',      0xf81f0fa0, True,  False),
        ('stp x0, x1, [x29], #16',    0xa88107a0, True,  False),
        ('stxr w29, x0, [x1]',        0xc81d7c20, True,  False),
        ('add x29, sp, #0x20',        0x910083fd, True,  True),
        ('mov x29, sp',               0x910003fd, True,  True),
        ('ldp x29, x30, [sp, #0x20]', 0xa9427bfd, True,  True),
        ('stp x29, x30, [sp, #0x20]', 0xa9027bfd, False, False),
        ('cmp x29, #0',               0xf10003bf, False, False),
    ):
        ti = next(md.disasm(struct.pack('<I', word), 0x1000))
        assert _writes_x29_or_w29(ti) == want_write and _is_std_fp_x29_write(ti) == want_std_fp, (
            label, ti.mnemonic, ti.op_str,
        )


# Method 33: Frame Guides (native/frame-guides/). Shooting > Marker Display > Aspect Marker becomes a page of fifteen
# On / Off items, one per ratio of Sony's Aspect Marker (9:16, 4:5, 1:1, 4:3, 13:9, 14:9, 15:9, 16:9, 17:9, 1.66:1,
# 1.85:1, 1.91:1, 2:1, 2.35:1, 2.39:1), so several ratios show at once, drawn by Sony's marker widget while Marker
# Display is On. The tail jump of the widget's update (0x018ad868, b 0x018ad0f8 = the guideframe draw) goes to
# frame_guides_draw_tail, which runs the guideframe draw and then draws the enabled guides on the free marker lines.
# The page is Sony's Time-lapse Settings page (key 0x78, Image Quality/Rec group slot 17), hidden on the A7 IV; its
# items are Time-lapse Record Setting leaves with two rows each, in two contiguous runs. None of them is registered by
# Sony's MenuDB_ctor, listed in the custom-key table or shown on the A7 IV. Page and items carry Sony's own Aspect
# Marker strings, so no UXC string is added. The page takes Sony's Aspect Marker slot in the Marker Display group (0xe);
# Sony's single-choice Aspect Marker leaf (key 0x1a5) takes the page's old slot and is hidden on the A7 IV.
FRAME_GUIDES_DIR = NATIVE_ROOT / 'frame-guides'
FRAME_GUIDES_HOOK = (0x018ad868, 0x018ad0f8, 'frame_guides_draw_tail', False)  # branch hook (site, old target, ...)
FRAME_GUIDES_PAGE = 0x0595c8a0       # Time-lapse Settings, 33 children
FRAME_GUIDES_PAGE_KEY = 0x78
FRAME_GUIDES_PAGE_STOCK_PRM = 0x057c
FRAME_GUIDES_ASPECT_MARKER = (0x1a5, 0x05902880)  # Sony's Aspect Marker: key, leaf (16 rows at 0x04011070)
FRAME_GUIDES_STOCK_COMMIT = 0x01cd7410
FRAME_GUIDES_STOCK_VISIBLE = 0x01c9efbc  # Sony's "always available" predicate (leaf +0x70), used by Guideframe
# The Time-lapse leaves carry PRM key + 0x503 (leaf +0x64 and every row's +0x38) and apid 0x469c (leaf +0x68). The
# guides keep their state in our own file, so they drop both for the sentinels Sony's self-managed items use: "no PRM"
# 0x3b98 and apid 0x4e21 (Rating, Magnification, ...).
FRAME_GUIDES_STOCK_PRM_BASE = 0x503
FRAME_GUIDES_NO_PRM = 0x3b98
FRAME_GUIDES_NO_APID = 0x4e21
# Sony's menu resolves keys 0x81..0x98 (Time-lapse "Record Setting", one leaf per recording format) to the leaf that
# matches the current Time-lapse format before acting on them (0x1c076c0: sub w3, w1, #0x81; cmp w3, #0x17; b.hi
# keep-key). OK on any guide therefore opened key 0x84, which is inhibited (camera trace: lrsn 3 84 from 0x221dcf0).
# The A7 IV never shows Time-lapse, so the b.hi becomes a plain b and every key resolves to itself.
FRAME_GUIDES_FAMILY_BRANCH = (0x01c0771c, bytes.fromhex('68feff54'), bytes.fromhex('f3ffff17'))  # b.hi -> b 0x1c076e8
# Per guide (mask bit i, Sony's Aspect Marker row i + 1): key, leaf, rows, Off row alias, stock row-0 value and
# disable rule, stock +0x70 / get / set / disabled. Guides 0..9 and 10..14 are each one run of leaves 0xc0 apart.
FRAME_GUIDES_LEAVES = (
    (0x8d, 0x0595fb00, 0x04077f70, 0x225, 4, 0x1201ef, 0x1c35204, 0x1c38a08, 0x1cce4a0, 0x1c7ca24),
    (0x8c, 0x0595fbc0, 0x04078070, 0x223, 3, 0x1201ed, 0x1c35194, 0x1c38990, 0x1cce524, 0x1c7cacc),
    (0x8b, 0x0595fc80, 0x04078170, 0x221, 2, 0x1201eb, 0x1c35124, 0x1c38918, 0x1cce5a8, 0x1c7cb74),
    (0x8a, 0x0595fd40, 0x04078270, 0x21f, 1, 0x1201e9, 0x1c350b4, 0x1c388a0, 0x1cce62c, 0x1c7cc1c),
    (0x89, 0x0595fe00, 0x04078370, 0x21d, 0, 0x1201e7, 0x1c35044, 0x1c38828, 0x1cce6b0, 0x1c7ccc4),
    (0x92, 0x0595fec0, 0x04078470, 0x22f, 16, 0x1201f9, 0x1c354ac, 0x1c38c60, 0x1cce20c, 0x1c7c6dc),
    (0x91, 0x0595ff80, 0x04078570, 0x22d, 15, 0x1201f7, 0x1c3543c, 0x1c38be8, 0x1cce290, 0x1c7c784),
    (0x90, 0x05960040, 0x04078670, 0x22b, 11, 0x1201f5, 0x1c353cc, 0x1c38b70, 0x1cce314, 0x1c7c82c),
    (0x8f, 0x05960100, 0x04078770, 0x229, 7, 0x1201f3, 0x1c3535c, 0x1c38af8, 0x1cce398, 0x1c7c8d4),
    (0x8e, 0x059601c0, 0x04078870, 0x227, 5, 0x1201f1, 0x1c352ec, 0x1c38a80, 0x1cce41c, 0x1c7c97c),
    (0x97, 0x0596abd0, 0x0407a3f0, 0x239, 4, 0x120203, 0x1c35754, 0x1c38eb8, 0x1ccdf78, 0x1c7c394),
    (0x96, 0x0596ac90, 0x0407a4f0, 0x237, 3, 0x120201, 0x1c356e4, 0x1c38e40, 0x1ccdffc, 0x1c7c43c),
    (0x95, 0x0596ad50, 0x0407a5f0, 0x235, 2, 0x1201ff, 0x1c35674, 0x1c38dc8, 0x1cce080, 0x1c7c4e4),
    (0x94, 0x0596ae10, 0x0407a6f0, 0x233, 1, 0x1201fd, 0x1c35604, 0x1c38d50, 0x1cce104, 0x1c7c58c),
    (0x93, 0x0596aed0, 0x0407a7f0, 0x231, 0, 0x1201fb, 0x1c35594, 0x1c38cd8, 0x1cce188, 0x1c7c634),
)
FRAME_GUIDES_PAGE_CHILDREN = (0x597bc90, 0x5948b78, 0x5944098, 0x5944158, 0x594e308, 0x594e3c8, 0x5960280, 0x5917848,
                              0x5967ac0, 0x5959d30, 0x5965310, 0x5965250, 0x59563d0, 0x5965490, 0x59653d0)
FRAME_GUIDES_ASPECT_ROWS = 0x04011070  # Sony's Aspect Marker rows (stride 0x80): row 0 Off, rows 1..15 the ratios
FRAME_GUIDES_BINDINGS: dict[str, int] = {
    'frame_guides_stock_guideframe': 0x018ad0f8,
    'frame_guides_set_line': 0x018acbb4,
    'frame_guides_notify': 0x0256c714,     # Sony's setting-changed notifier; every marker setter ends with it
}
FRAME_GUIDES_GC_ROOTS = ['frame_guides_draw_tail', 'frame_guides_menu_disabled',
                         *[f'frame_guides_{op}{i}' for i in range(len(FRAME_GUIDES_LEAVES))
                           for op in ('get', 'set', 'commit')]]
# r_offset -> (expected_old_addend, symbol, also_patch_slot), merged into patch_appfw's rela_updates.
FRAME_GUIDES_RELA: dict[int, tuple[int, str, bool]] = {
    FRAME_GUIDES_PAGE + 0x30: (0x1c7e384, 'frame_guides_menu_disabled', True),
}
for _i, (_, _leaf, *_, _get, _set, _disabled) in enumerate(FRAME_GUIDES_LEAVES):
    FRAME_GUIDES_RELA[_leaf + 0x78] = (_get, f'frame_guides_get{_i}', True)
    FRAME_GUIDES_RELA[_leaf + 0x80] = (_set, f'frame_guides_set{_i}', True)
    FRAME_GUIDES_RELA[_leaf + 0x88] = (FRAME_GUIDES_STOCK_COMMIT, f'frame_guides_commit{_i}', True)
    FRAME_GUIDES_RELA[_leaf + 0xa8] = (_disabled, 'frame_guides_menu_disabled', True)
# Marker Display group 0xe slot [6] and Image Quality/Rec group 0 slot [17] trade places: (slot VA, old, new triple).
FRAME_GUIDES_GROUP_SLOTS = (
    (0x050fe898, (*FRAME_GUIDES_ASPECT_MARKER, 0), (FRAME_GUIDES_PAGE_KEY, 0, FRAME_GUIDES_PAGE)),
    (0x050fc160, (FRAME_GUIDES_PAGE_KEY, 0, FRAME_GUIDES_PAGE), (*FRAME_GUIDES_ASPECT_MARKER, 0)),
)
# Static-VA RELA addend changes: (old, new, also_patch_slot).
FRAME_GUIDES_RELA_CONST: dict[int, tuple[int, int, bool]] = {
    **{leaf[1] + 0x70: (leaf[6], FRAME_GUIDES_STOCK_VISIBLE, True) for leaf in FRAME_GUIDES_LEAVES},
    **{FRAME_GUIDES_PAGE + 0x78 + 16 * i: (old, leaf[1], True)
       for i, (old, leaf) in enumerate(zip(FRAME_GUIDES_PAGE_CHILDREN, FRAME_GUIDES_LEAVES))},
}
# RELA moves between slot fields, keyed by the r_offset after Stage 1C's own moves: old_off -> (addend, new_off, addend).
# The Aspect Marker leaf pointer follows the leaf to group 0; the page pointer follows the page to group 0xe.
FRAME_GUIDES_RELA_MOVES: dict[int, tuple[int, int, int]] = {
    0x050fe8a0: (FRAME_GUIDES_ASPECT_MARKER[1], 0x050fc168, FRAME_GUIDES_ASPECT_MARKER[1]),
    0x050fc170: (FRAME_GUIDES_PAGE, 0x050fe8a8, FRAME_GUIDES_PAGE),
}
FRAME_GUIDES_TABLE_A = 0x08fba800  # live (key, group) entries, indexed by key
FRAME_GUIDES_TABLE_B = 0x03ebb658
FRAME_GUIDES_GROUPS = (  # key, old group, new group
    (FRAME_GUIDES_PAGE_KEY, 0x00, 0x0e), (FRAME_GUIDES_ASPECT_MARKER[0], 0x0e, 0x00),
    *[(leaf[0], 0x00, 0x0e) for leaf in FRAME_GUIDES_LEAVES])


def patch_frame_guides(getva, putva) -> None:
    """Turn the hidden Time-lapse Settings page into Marker Display > Aspect Marker with fifteen On / Off items, one
    per ratio of Sony's Aspect Marker, put it in Sony's Aspect Marker slot and hide Sony's leaf in the page's old slot.
    Callbacks move through FRAME_GUIDES_RELA, pointers through FRAME_GUIDES_RELA_CONST and FRAME_GUIDES_RELA_MOVES."""
    def u32(v: int) -> bytes:
        return struct.pack('<I', v)

    assert getva(0x050fe7f8, 16) == struct.pack('<IIQ', 0x0e, 0x02006055, 9), 'Marker Display group'
    assert getva(0x050fbfb8, 16) == struct.pack('<IIQ', 0x00, 0x0200606e, 29), 'Image Quality/Rec group'
    for slot, old, new in FRAME_GUIDES_GROUP_SLOTS:
        assert getva(slot, 24) == struct.pack('<3Q', *old), f'group slot {slot:#x}'
        putva(slot, struct.pack('<3Q', *new))
    for key, old, new in FRAME_GUIDES_GROUPS:
        for table in (FRAME_GUIDES_TABLE_A, FRAME_GUIDES_TABLE_B):
            assert getva(table + 8 * key, 8) == struct.pack('<II', key, old), f'group table {table:#x} key {key:#x}'
            putva(table + 8 * key + 4, u32(new))

    aspect = FRAME_GUIDES_ASPECT_MARKER[1]
    title, help_ = 0x021c6170, 0x021c6176  # "Aspect Marker", "Sets the aspect marker display."
    assert getva(aspect, 4) == u32(title) and getva(aspect + 0x0c, 4) == u32(help_), 'Aspect Marker title / help'
    assert getva(aspect + 0x52, 14) == struct.pack('<HIQ', 1, 16, FRAME_GUIDES_ASPECT_ROWS), 'Aspect Marker rows'
    putva(aspect + 0x52, b'\x00\x00')  # hidden on the A7 IV
    aspect_row = [getva(FRAME_GUIDES_ASPECT_ROWS + 0x80 * r + 0x08, 12) for r in range(16)]  # title, -, help
    off_help = struct.unpack('<III', aspect_row[0])[2]
    assert struct.unpack('<III', aspect_row[0])[0] == 0x0200a00f and off_help == 0x021c6188, 'Aspect Marker Off row'

    page = FRAME_GUIDES_PAGE
    assert getva(page, 8) == struct.pack('<II', 0x0200a926, 0x02008b8c), 'Time-lapse Settings title / help'
    assert getva(page + 0x0c, 8) == struct.pack('<II', 0x2e3, 0x2e3), 'Time-lapse Settings screens'
    assert getva(page + 0x18, 4) == u32(FRAME_GUIDES_PAGE_STOCK_PRM), 'Time-lapse Settings page PRM'
    assert getva(page + 0x60, 8) == struct.pack('<HHI', 0, 0, 33), 'Time-lapse Settings shown / children'
    putva(page, struct.pack('<II', title, help_))
    putva(page + 0x0c, struct.pack('<II', 0x2d7, 0x4cf))  # Sony's plain sub-page screens (Auto/Manual Swt. Set.)
    putva(page + 0x18, u32(FRAME_GUIDES_NO_PRM))          # clear dormant Time-lapse PRM 0x057c -> NO_PRM 0x3b98
    putva(page + 0x60, b'\x01\x00')
    putva(page + 0x64, u32(len(FRAME_GUIDES_LEAVES)))

    for i, (key, leaf, rows, off_alias, value0, rule0, *_) in enumerate(FRAME_GUIDES_LEAVES):
        ratio, _, on_help = struct.unpack('<III', aspect_row[i + 1])
        child = page + 0x70 + 16 * i
        assert getva(child, 8) == struct.pack('<Q', 0x79 + i), f'page child [{i}]'
        putva(child, struct.pack('<Q', key))
        assert getva(leaf, 4) == u32(0x0200a558) and getva(leaf + 0x0c, 4) == u32(0x02008b8a), f'leaf {leaf:#x} title'
        assert getva(leaf + 0x14, 4) == u32(FRAME_GUIDES_PAGE_KEY), f'leaf {leaf:#x} page'
        assert getva(leaf + 0x20, 12) == struct.pack('<III', 0x2ed, 0xd4, 0x00010100), f'leaf {leaf:#x} screens'
        assert getva(leaf + 0x52, 14) == struct.pack('<HIQ', 0, 2, rows), f'leaf {leaf:#x} rows'
        assert getva(leaf + 0x60, 4) == u32(0x020044d6), f'leaf {leaf:#x} icon'
        prm = key + FRAME_GUIDES_STOCK_PRM_BASE
        assert getva(leaf + 0x64, 8) == struct.pack('<II', prm, 0x469c), f'leaf {leaf:#x} PRM / apid'
        putva(leaf, u32(ratio))
        putva(leaf + 0x0c, u32(on_help))
        putva(leaf + 0x24, u32(0x4cf))
        putva(leaf + 0x52, b'\x01\x00')
        putva(leaf + 0x60, u32(0xffffffff))
        putva(leaf + 0x64, struct.pack('<II', FRAME_GUIDES_NO_PRM, FRAME_GUIDES_NO_APID))
        # Stock rows: the leaf's bit rate, then '-' (value 26, +0x30 = 0x100 + the leaf's place among the keys 0x89..)
        for k, (old_value, old_flags, row_title, row_help) in enumerate(((value0, 0, 0x0200a00f, off_help),
                                                                         (26, 0x100 + key - 0x89, 0x0200a024, on_help))):
            row = rows + 0x80 * k
            assert getva(row, 8) == struct.pack('<II', off_alias + k, off_alias + k), f'row {row:#x} alias'
            assert getva(row + 0x30, 8) == struct.pack('<II', old_flags, old_value), f'row {row:#x} value'
            assert getva(row + 0x38, 12) == struct.pack('<III', prm, FRAME_GUIDES_NO_APID, FRAME_GUIDES_NO_APID), \
                f'row {row:#x} PRM / apids'
            assert getva(row + 0x6a, 2) == b'\x00\x00', f'row {row:#x} already shown'
            assert getva(row + 0x74, 4) == u32(rule0 + k), f'row {row:#x} disable rule'
            putva(row + 0x08, u32(row_title))
            putva(row + 0x10, u32(row_help))
            putva(row + 0x20, u32(0xffffffff) * 2)  # no icons
            putva(row + 0x30, struct.pack('<III', 0, k, FRAME_GUIDES_NO_PRM))
            putva(row + 0x6a, b'\x01\x00')
            putva(row + 0x74, u32(0x00121086))  # never disabled

    site, stock, patched = FRAME_GUIDES_FAMILY_BRANCH
    assert getva(site, 4) == stock, 'Time-lapse Record Setting key redirect'
    putva(site, patched)


def chain_rela_moves(moves: dict[int, tuple[int, int, int]],
                     later: dict[int, tuple[int, int, int]]) -> dict[int, tuple[int, int, int]]:
    """Moves keyed by input r_offset, followed by `later`, keyed by the r_offset after `moves`."""
    out = dict(moves)
    for off, (add, new_off, new_add) in later.items():
        src = [k for k, v in out.items() if v[1] == off]
        if src:
            assert out[src[0]][2] == add, f'RELA move into {off:#x}'
            out[src[0]] = (out[src[0]][0], new_off, new_add)
        else:
            assert off not in out, f'RELA @ {off:#x} already moved away'
            out[off] = (add, new_off, new_add)
    return out


def encode_branch(pc: int, target: int, link: bool) -> bytes:
    delta = target - pc
    assert (delta & 3) == 0, f'unaligned branch {pc:#x} -> {target:#x}'
    imm26 = delta >> 2
    assert -(1 << 25) <= imm26 < (1 << 25), f'branch out of range {pc:#x} -> {target:#x}'
    op = 0x94000000 if link else 0x14000000
    return struct.pack('<I', op | (imm26 & 0x03ffffff))


def decode_branch_target(word: int, pc: int) -> int:
    assert (word & 0x7c000000) == 0x14000000, f'not a B/BL @ {pc:#x}: {word:#010x}'
    imm26 = word & 0x03ffffff
    if imm26 & (1 << 25):
        imm26 -= (1 << 26)
    return pc + (imm26 << 2)


def va_to_off(loads: list[tuple[int, int, int]], va: int, size: int = 4) -> int:
    for off, v, fsz in loads:
        if v <= va and va + size <= v + fsz:
            return off + (va - v)
    raise KeyError(f'VA {va:#x} (+{size}) not mapped in any PT_LOAD')


def compile_stage1c_module(zig_exe: str, work_dir: Path, chain: dict) -> tuple[bytes, int, dict[str, int]]:
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
    from elftools.elf.elffile import ELFFile

    obj_dir = work_dir / 'stage1c_obj'
    obj_dir.mkdir(parents=True, exist_ok=True)
    ld_path = obj_dir / 'usb_ssd_ap.ld'
    elf_path = obj_dir / 'usb_ssd_ap.elf'

    t = chain['targets']
    # Verified dynamic mainline & stock A7M4 6.02 symbol bindings (ZERO hardcoded 0x93a.... addresses!)
    bindings = {
        # Sony native menu helpers
        'native_inhibit_caution_set': 0x19225e4,
        'stock_inhibit_caution_clear': 0x1922274,
        'native_caution_mgr_ptr': 0x75aabb8,
        'prev_cdng_get_menu_value_text': 0x1c07fd0,
        'stock_is_supported_inner': 0x1c03ec4,
        'stock_is_visible_inner': 0x1c0efd4,
        'stock_media_other_open_screen': 0x1b97d78,
        # Warm Suspend / Resume chain: usb -> me_dbl -> lenswb -> blbt -> ltc -> k32 -> stock 0x34b84b0/a5c0/a328
        'prev_k32_power_off_run': 0x34b84b0,
        'prev_k32_power_on_run': 0x34ba5c0,
        'prev_k32_power_off_cancel_run': 0x34ba328,
        # Stock USB leaf callbacks
        'stock_leaf_1113_disabled': 0x1c4c894,
        'stock_leaf_1120_disabled': 0x1c4c7b4,
        'stock_leaf_1121_disabled': 0x1c4c204,
        'stock_leaf_1113_addr': 0x59112e8,
        'stock_leaf_1120_addr': 0x5909580,
        'stock_leaf_1121_addr': 0x5907770,
        'stock_leaf_caution_epilogue': 0x1c0ec2c,
        'usb_menu_045d_leaf_va': 0x594e548,
        'usb_menu_045c_leaf_va': 0x596b110,
        'usb_menu_045b_leaf_va': 0x596b050,
        'usb_menu_045e_leaf_va': 0x5960400,
        'usb_menu_commit_skip_ret': 0x1c15604,
        # Dynamic mainline PH[26] chain targets (resolved from main symbols JSON)
        'main_trace_mpr_callback': t['main_trace_mpr_callback'],
        'main_inhibit_caution_get_data': t['main_inhibit_caution_get_data'],
        'main_inhibit_caution_clear': t['main_inhibit_caution_clear'],
        'main_dcal_menu_commit_bypass': t['main_dcal_menu_commit_bypass'],
        'main_custcl_disabled_caution': t['main_custcl_disabled_caution'],
        'main_cp_power_suspend': t['main_cp_power_suspend'],
        # Waveform V2 + Histogram Level Overlay A7M4 6.02 PLT & BSS bindings
        'ap_plt_memcpy': 0x017151a0,
        'ap_plt_init_sprite': 0x01716110,
        'ap_plt_vec2_init': 0x017162f0,
        'ap_plt_set_rect_pos': 0x01716380,
        'ap_plt_set_rect_size': 0x017176d0,
        'ap_plt_ccolor_init': 0x01715d30,
        'ap_plt_set_rect_color': 0x01715a70,
        'ap_plt_osal_alloc': 0x01718130,
        'ap_plt_osal_send': 0x017169c0,
        'ap_plt_osal_free': 0x01718450,
        'ap_plt_osal_set_src': 0x017153f0,
        'ap_native_setup_cont': 0x01885700,
        'ap_native_update_cont': 0x018857d8,
        'wfm2_native_081b_val': 0x07ff19f8,
        'wfm2_native_081d_val': 0x07ff1a40,  # .set (never cleared by HAITA .act override @ 0x07ff1a38)
        'wfm2_native_direction_val': 0x080e3180,
        'wfm2_native_mapping_val': 0x07fe5208,
        # Method 22 (hsb-menu) PH[26] & MenuDB bindings
        'ap_hsb_get_mode': t['ap_hsb_get_mode'],
        'ap_hsb_get_flags': t['ap_hsb_get_flags'],
        'ap_hsb_set_mode': t['ap_hsb_set_mode'],
        'hsb_menu_0123_leaf_va': 0x0592a4f8,
        # Method 23 (cdng-menu 4-row) PH[26], mainline & stock MenuDB bindings
        'ap_cdng_menu_get_mode': t['ap_cdng_menu_get_mode'],
        'ap_cdng_menu_set_mode': t['ap_cdng_menu_set_mode'],
        'ap_cdng_menu_commit': t['ap_cdng_menu_commit'],
        'ap_cdng_menu_is_disabled': t['ap_cdng_menu_is_disabled'],
        'ap_cdng_sub_menu_is_disabled': t['ap_cdng_sub_menu_is_disabled'],
        'ap_cdng_res_get': t['ap_cdng_res_get'],
        'ap_cdng_res_set': t['ap_cdng_res_set'],
        'ap_cdng_res_commit': t['ap_cdng_res_commit'],
        'ap_cdng_fps_get': t['ap_cdng_fps_get'],
        'ap_cdng_fps_set': t['ap_cdng_fps_set'],
        'ap_cdng_fps_commit': t['ap_cdng_fps_commit'],
        'ap_cdng_comp_get': t['ap_cdng_comp_get'],
        'ap_cdng_comp_set': t['ap_cdng_comp_set'],
        'ap_cdng_comp_commit': t['ap_cdng_comp_commit'],
        'ap_cdng_option_disabled_reason': t['ap_cdng_option_disabled_reason'],
        'ap_cdng_want_apsc_val': t['ap_cdng_want_apsc_val'],
        'ap_cdng_interlock_active': t['ap_cdng_interlock_active'],
        'ap_cdng_should_block_stock_rec': t['ap_cdng_should_block_stock_rec'],
        'ap_cdng_should_block_mpr_rec_cmd': t['ap_cdng_should_block_mpr_rec_cmd'],
        'ap_cdng_is_recording': t['ap_cdng_is_recording'],
        'ap_cdng_on_rec_trigger': t['ap_cdng_on_rec_trigger'],
        'main_leaf_00ac_disabled': t['main_leaf_00ac_disabled'],
        'main_leaf_00af_disabled': t['main_leaf_00af_disabled'],
        'main_toggle_super_35mm': t['main_toggle_super_35mm'],
        'main_set_super_35mm': t['main_set_super_35mm'],
        'main_rec_start_entry': t['main_rec_start_entry'],
        'main_rec_start_entry_alt': t['main_rec_start_entry_alt'],
        'main_rec_start_guard_43': t['main_rec_start_guard_43'],
        'main_rec_start_guard_44': t['main_rec_start_guard_44'],
        'main_rec_start_guard_45': t['main_rec_start_guard_45'],
        'main_update_rec_frame_lcd': t['main_update_rec_frame_lcd'],
        'main_update_rec_frame_evf': t['main_update_rec_frame_evf'],
        'stock_rec_272e738_cont': 0x0272e73c,
        'stock_lcd_rec_stby_cont': 0x0218846c,
        'prev_ltc_is_item_disabled_direct': 0x01c0e334,
        'stock_leaf_0022_disabled': 0x01c83604,
        'stock_sub_0023_disabled': 0x01c835cc,
        'stock_sub_004b_disabled': 0x01c7e3bc,
        'stock_leaf_00ad_disabled': 0x01c7b47c,
        'stock_leaf_00ae_disabled': 0x01c7b32c,
        'stock_submenu_caution_cont': 0x01c0ec1c,
        'cdng_menu_commit_skip_ret': 0x01c15604,
        'cdng_menu_009a_leaf_va': 0x05929cb8,
        'cdng_menu_0020_leaf_va': 0x059145b8,
        'cdng_menu_001e_leaf_va': 0x0590a898,
        'cdng_menu_0048_leaf_va': 0x05911228,
        'stock_leaf_0022_addr': 0x0594df48,
        'stock_sub_0023_addr': 0x05937460,
        'stock_sub_004b_addr': 0x05940218,
        'stock_sub_00ab_addr': 0x05953e48,
        'stock_leaf_00ac_addr': 0x05978830,
        'stock_leaf_00ad_addr': 0x0597a3d0,
        'stock_leaf_00ae_addr': 0x059770a0,
        'stock_leaf_00af_addr': 0x05915f88,
        # CinemaDNG .SRAW v3 WB metadata fix (pure Stage 1C PH[28], +0 B PH[26])
        'wb_native_mode_get': 0x028f7590,
        'wb_native_act_k_get': 0x028f31c4,
        'wb_native_act_auto_k_get': 0x028f31ec,
        'wb_native_ctemp_idx_get': 0x028fc628,
        'wb_native_ctemp_fine_get': 0x02935d10,
        'wb_native_cwb_temp_arr_get': 0x02916a30,
        'wb_native_ab_base_get': 0x0290a830,
        'wb_native_gm_base_get': 0x0290af38,
        'wb_native_cwb_gm_total_base_get': 0x02916be8,
        'cdng_wb_orig_bcopy': t['orig_cdng_bcopy'],
        'cdng_sraw_clip_exif_bytes': t['cdng_sraw_clip_exif'],
        'cdng_sraw_clip_exif_valid': t['cdng_sraw_clip_exif_valid'],
        'orig_cdng_sraw_build_file_header_plus4': t['orig_cdng_sraw_build_file_header'] + 4,
        'orig_cdng_sraw_build_frm3_plus4': t['orig_cdng_sraw_build_frm3'] + 4,
        **WFM2_LAYOUT_BINDINGS,
        # Pre-RAW Snapshot & Restore Engine PH[26] & stock bindings
        'og_native_menu_commit': t['og_native_menu_commit'],
        'og_movie_adapter_active_mode': t['og_movie_adapter_active_mode'],
        'og_movie_adapter_busy': t['og_movie_adapter_busy'],
        'og_r358_ff_active': t['og_r358_ff_active'],
        'og_deferred_custom_raw': t['og_deferred_custom_raw'],
        'og_movie_dial_active': t['og_movie_dial_active'],
        'og_live_movie_active': t['og_live_movie_active'],
        'og_sq_mode_active': t['og_sq_mode_active'],
        'og_sq_ff_parked': t['og_sq_ff_parked'],
        'og_native_menu_has_staged': t['og_native_menu_has_staged'],
        'og_r358_commit_ff': t['og_r358_commit_ff'],
        'og_movie_adapter_before_stock_commit': t['og_movie_adapter_before_stock_commit'],
        'ad_phase': t['ad_phase'],
        'ad_applied_mode': t['ad_applied_mode'],
        'ad_mr_loading': t['ad_mr_loading'],
        'ad_mr_recall_pending': t['ad_mr_recall_pending'],
        'ad_idle_settle_ticks': t['ad_idle_settle_ticks'],
        'ad_need_cp_verify': t['ad_need_cp_verify'],
        'ad_mpr_standby': t['ad_mpr_standby'],
        'ad_saved_mode': t['ad_saved_mode'],
        'ad_saved_loaded': t['ad_saved_loaded'],
        'ad_deferred_ff_only': t['ad_deferred_ff_only'],
        'ad_mr_desired_ff': t['ad_mr_desired_ff'],
        'ad_req_id': t['ad_req_id'],
        'ad_carrier_slots': t['ad_carrier_slots'],
        'ad_carrier_slots_loaded': t['ad_carrier_slots_loaded'],
        'ad_carrier_slots_lock': t['ad_carrier_slots_lock'],
        'ad_mr_table': t['ad_mr_table'],
        'ad_mr_loaded': t['ad_mr_loaded'],
        'ad_target_cfg': t['ad_target_cfg'],
        'ad_target_alias': t['ad_target_alias'],
        'ad_target_ntsc': t['ad_target_ntsc'],
        'ad_rec_active': t['ad_rec_active'],
        'ad_writer_busy': t['ad_writer_busy'],
        'ad_cp_tx_seq': t['ad_cp_tx_seq'],
        'og_carrier_io_lock': t['og_carrier_io_lock'],
        'cdng_carrier_sync_pending': t['cdng_carrier_sync_pending'],
        'cdng_boot_synced': t['cdng_boot_synced'],
        'r358_frontend_state': 0x093133a8,
        'r334_restore_state_sym': 0x09314b90,
        'native_format_get': 0x028f3ee0,
        'native_hs_frame_get': 0x028f3f58,
        'native_hs_frame_meta_get': 0x028f3f6c,
        'native_hs_frame_set': 0x01ccb6bc,
        'native_frame_get': 0x028f3f80,
        'native_frame_meta_get': 0x028f3f94,
        'native_shd_frame_get': 0x028f3fa8,
        'native_si4k_frame_get': 0x028f3fd0,
        'native_sihd_frame_get': 0x028f3ff8,
        'native_sihd_frame_meta_get': 0x028f400c,
        'native_sihd_frame_set': 0x01ccb4ac,
        'native_s4k60_quality_get': 0x028f4110,
        'native_s4k60_quality_meta_get': 0x028f4124,
        'native_s4k60_quality_set': 0x01ccc424,
        'native_s4k25_quality_get': 0x028f4138,
        'native_s4k25_quality_meta_get': 0x028f414c,
        'native_s4k25_quality_set': 0x01ccc3a0,
        'native_quality_get': 0x028f4160,
        'native_quality_meta_get': 0x028f4174,
        'native_s4k24_quality_set': 0x01ccc31c,
        'native_shd60_quality_get': 0x028f41b0,
        'native_shd60_quality_meta_get': 0x028f41c4,
        'native_shd60_quality_set': 0x01ccc214,
        'native_shd25_quality_get': 0x028f41d8,
        'native_shd25_quality_meta_get': 0x028f41ec,
        'native_shd25_quality_set': 0x01ccc190,
        'native_shd24_quality_get': 0x028f4200,
        'native_shd24_quality_meta_get': 0x028f4214,
        'native_shd24_quality_set': 0x01ccc10c,
        'native_shd120_quality_get': 0x028f4228,
        'native_shd120_quality_meta_get': 0x028f423c,
        'native_shd120_quality_set': 0x01ccc088,
        'native_ntsc_get': 0x0290a420,
        'native_proxy_get': 0x028f5218,
        'native_apsc_get': 0x028f5290,
        'native_apsc_set_get': 0x028f52a4,
        'native_s4k_frame_set': 0x01ccb638,
        'native_shd_frame_set': 0x01ccb5b4,
        'stock_proxy_commit': 0x01cd75d0,
        'stock_apsc_commit': 0x01cd2fd8,
        'stock_shd_frame_commit': 0x01cd7190,
        # Path C (ARRI LogC3 / RED Log3G10) stock & dynamic PH[26] bindings
        'g_log_profile_mode': t['g_log_profile_mode'],
        'g_shoot_mode': 0x07fdb4b8,
        'g_exposure_mode': 0x08002e68,
        'ap_lut_effective_log_profile': t['ap_lut_effective_log_profile'],
        'ap_lut_sync_log_profile_live': t['ap_lut_sync_log_profile_live'],
        'main_bulk4063_hook': t['main_bulk4063_hook'],
        'main_35k_set_setting_load': t['main_35k_set_setting_load'],
        'main_og_set_setting_save': t['main_og_set_setting_save'],
        'main_og_save_expand_mr': t['main_og_save_expand_mr'],
        'stock_gamut_get': 0x01c39020,
        'stock_gamut_set': 0x01ccede8,
        'stock_gamut_commit': 0x01cd74d0,
        'stock_select_lut_s709_disabled': 0x01c62ffc,
        'stock_select_lut_709_800_disabled': 0x01c62fc4,
        'stock_get_select_lut': 0x028f76f8,
        'native_mr_slot_get': 0x028ea800,
        'native_mr_sub_get': 0x028ea878,
        'native_mr_save_sub_get': 0x028ea8a0,
        # Method 26 (Double Exposure + Ghost Overlay + OSD Banner + Cont. Burst Guard) bindings
        'me_plt_ux_wgtsys': 0x01717280,
        'me_plt_ux_gfxeng': 0x01715570,
        'me_plt_id_gen': 0x01716450,
        'me_plt_ws_create_layer': 0x01715880,
        'me_plt_ws_notify_draw': 0x01717050,
        'me_plt_wgt_init_sprite': 0x01716110,
        'me_plt_wgt_set_local_pos': 0x01717260,
        'me_plt_wgt_set_size': 0x01717000,
        'me_plt_wgt_set_mode': 0x017185b0,
        'me_plt_vec2_init': 0x017162f0,
        'me_plt_spr_set_rect_pos': 0x01716380,
        'me_plt_spr_set_rect_size': 0x017176d0,
        'me_plt_sprite_set_rect_size6': 0x017183a0,
        'me_plt_spr_set_rect_color': 0x01715a70,
        'me_plt_ccolor_init': 0x01715d30,
        'me_plt_img_set_image': 0x01717030,
        'me_plt_imgdata_ctor': 0x01715380,
        'me_plt_imgdata_get_res_id': 0x01716900,
        'me_plt_imgdata_sys_get': 0x01714dd0,
        'me_plt_create_img_param_ctor': 0x017172b0,
        'me_plt_resmgr_create_image': 0x01715fd0,
        'me_plt_gfximg_get_internal': 0x01715510,
        'me_plt_reg_draw_comp': 0x017175d0,
        'me_plt_bmp_get_rect': 0x01716430,
        'me_plt_bmp_get_fmt': 0x01716bc0,
        'me_plt_bmp_get_size': 0x01715c60,
        'me_plt_bmp_wlock': 0x01717830,
        'me_plt_bmp_wunlock': 0x01716d20,
        'me_plt_set_screen_rotate': 0x01715240,
        'me_plt_dlsym': 0x017166a0,
        'me_plt_memcpy': 0x017151a0,
        'me_plt_memset': 0x01715020,
        'me_plt_malloc': 0x017152c0,
        'me_plt_fsys_get_drive_letter': 0x01715450,
        'me_plt_fsys_open': 0x01716260,
        'me_plt_fsys_read': 0x01715ae0,
        'me_plt_fsys_write': 0x01715930,
        'me_plt_fsys_seek': 0x017162d0,
        'me_plt_fsys_close': 0x01717a60,
        'me_plt_fsys_remove': 0x01715810,
        'me_plt_fsys_rename': 0x017178b0,
        'me_plt_fsys_find_first': 0x01715400,
        'me_plt_fsys_find_next': 0x01717530,
        'me_plt_fsys_rmdir': 0x017168b0,
        'me_plt_sidb_select': 0x01716bf0,
        'me_plt_sidb_get_media_id': 0x01717560,
        'me_plt_mpr_delete': 0x01715210,
        'rt_stock_delete_wait': 0x035e9bd4,
        'me_plt_mpr_read_still_image': 0x01716540,
        'me_plt_mpr_pb_stop': 0x01717270,
        'me_stock_view_icon_ctor': 0x0188607c,
        'me_stock_native_mode': 0x028ecdf8,
        'me_stock_native_language_get': 0x028f9634,
        'me_stock_system_mode_val': 0x07fdb4b8,
        'me_stock_draw_state_var': 0x05a5d7f8,
        'me_stock_direction_val': 0x080e3180,
        'me_stock_mapping_val': 0x07fe5208,
        'me_stock_layer_aaa_id': 0x05dbc130,
        'me_stock_jpeg_heif_switch_get': 0x028f3b9c,
        'me_stock_still_fmt_get': 0x028f3bec,
        'me_stock_sort_slot1_fmt_get': 0x028f3cdc,
        'me_stock_sort_slot2_fmt_get': 0x028f3dc8,
        'me_stock_rec_media_get': 0x028f5498,
        'me_stock_drive_mode_get': 0x028f5b78,
        'me_dbl_menu_01f3_leaf_va': 0x05910f28,
        'me_dbl_menu_commit_skip_ret': 0x01c15604,
        'main_dcal_ui_draw_fb': t['main_dcal_ui_draw_fb'],
        'main_dcal_ui_pre_present': t['main_dcal_ui_pre_present'],
        'main_dcal_ui_is_open': t['main_dcal_ui_is_open'],
        'main_dcal_ui_dispatch_event': t['main_dcal_ui_dispatch_event'],
        'main_dcal_ui_dispatch_event_sys': t['main_dcal_ui_dispatch_event_sys'],
        'main_mpr_pb_start': t['main_mpr_pb_start'],
        # Method 27 (副厂矫正 / lenswb) stock PLT, MenuDB, OSAL Rx & live repaint bindings
        'lwb_plt_osal_msg_size': 0x017165f0,
        'prev_ltc_get_menu_help_text': 0x01c0e0bc,
        'lwb_native_menu_state_refresh_item': 0x01c1ec5c,
        'lwb_native_get_active_submenu_pub_id': 0x02915f1c,
        'lwb_native_scr1004_repaint': 0x0221d418,
        'lwb_stock_scr1004_vt10': 0x019d7998,
        'prev_cdng_scr1003_vt10': 0x019d7310,
        'lwb_menu_00a9_leaf_va': 0x0597f270,
        'lwb_osal_rx_unhandled_ret': 0x035ed3ec,
        'lwb_osal_rx_consumed_ret': 0x035ed484,
        # Method 28 (Mechanical/EFCS Bulb Timer / blbt) verified PRM lock/notify, getters & anchors
        'blbt_stock_prm_lock': 0x02ee71e8,
        'blbt_stock_prm_unlock': 0x02ee6ec4,
        'blbt_stock_prm_notify': 0x0256d4ec,
        'blbt_stock_prm_065e_ptr': 0x028f6eb0,
        'blbt_stock_prm_065e_meta': 0x028f6ec4,
        'blbt_stock_prm_23d7_ptr': 0x0291fa0c,
        'blbt_stock_prm_23d7_meta': 0x0291fa20,
        'blbt_stock_silent_mode_get': 0x028f60a0,
        'blbt_stock_shutter_type_get': 0x028f6190,
        'blbt_stock_01bd_disabled': 0x01c6a814,
        'blbt_menu_01bd_leaf_va': 0x059069f0,
        # S&Q Policy (sq_custom_ap.c) bindings
        'sq_native_mode_get': 0x028ecdf8,
        'sq_native_exposure_mode_get': 0x02909cc8,
        'sq_native_cap_fps_get': 0x028f4660,
        'sq_stock_cap_fps_set': 0x01ca1328,
        'sq_stock_cap_fps_commit': 0x01cd7290,
        'sq_stock_option_predicate': 0x01c9f054,
        'og_sq_suspend_ff': t['og_sq_suspend_ff'],
        # 27 stock S&Q PRM bindings + 4 PH[26] original function bindings
        'sq_stock_c6_rec_fps_get': 0x028f4570,
        'sq_stock_c6_rec_fps_meta_get': 0x028f4584,
        'sq_stock_c6_rec_fps_set': 0x01ccca54,
        'sq_stock_c7_rec_fps_get': 0x028f4598,
        'sq_stock_c7_rec_fps_meta_get': 0x028f45ac,
        'sq_stock_c7_rec_fps_set': 0x01ccc9d0,
        'sq_stock_c8_rec_fps_get': 0x028f45c0,
        'sq_stock_c8_rec_fps_meta_get': 0x028f45d4,
        'sq_stock_c8_rec_fps_set': 0x01ccc94c,
        'sq_stock_c6_q60_get': 0x028f4700,
        'sq_stock_c6_q60_meta_get': 0x028f4714,
        'sq_stock_c6_q60_set': 0x01ccd948,
        'sq_stock_c6_q24_get': 0x028f4728,
        'sq_stock_c6_q24_meta_get': 0x028f473c,
        'sq_stock_c6_q24_set': 0x01ccd8c4,
        'sq_stock_c7_q60_get': 0x028f4778,
        'sq_stock_c7_q60_meta_get': 0x028f478c,
        'sq_stock_c7_q60_set': 0x01ccd7bc,
        'sq_stock_c7_q25_get': 0x028f47a0,
        'sq_stock_c7_q25_meta_get': 0x028f47b4,
        'sq_stock_c7_q25_set': 0x01ccd738,
        'sq_stock_c7_q24_get': 0x028f47c8,
        'sq_stock_c7_q24_meta_get': 0x028f47dc,
        'sq_stock_c7_q24_set': 0x01ccd6b4,
        'sq_stock_c8_q60_get': 0x028f4818,
        'sq_stock_c8_q60_meta_get': 0x028f482c,
        'sq_stock_c8_q60_set': 0x01ccd5ac,
        'sq_stock_c8_q25_get': 0x028f4840,
        'sq_stock_c8_q25_meta_get': 0x028f4854,
        'sq_stock_c8_q25_set': 0x01ccd528,
        'sq_stock_c8_q24_get': 0x028f4868,
        'sq_stock_c8_q24_meta_get': 0x028f487c,
        'sq_stock_c8_q24_set': 0x01ccd4a4,
        'sq_stock_c8_q120_get': 0x028f4890,
        'sq_stock_c8_q120_meta_get': 0x028f48a4,
        'sq_stock_c8_q120_set': 0x01ccd420,
        'orig_save_current_carrier_state_if_applicable': t['orig_save_current_carrier_state_if_applicable'],
        'orig_apply_target_carrier_params': t['orig_apply_target_carrier_params'],
        'orig_og_movie_adapter_restore_stock_alias': t['orig_og_movie_adapter_restore_stock_alias'],
        'orig_set_ff_carrier_fps': t['orig_set_ff_carrier_fps'],
        # 10 stock & PH[26] bindings for 3.5K->HD & S&Q (0x0252fc78 = true stp prologue)
        'native_shd_frame_meta_get': 0x028f3fbc,
        'sq_stock_option_vis_predicate': 0x01c9f0c4,
        'sq_stock_haita_flush': 0x0252fc78,
        'main_native_option_predicate': t['main_native_option_predicate'],
        'main_native_option_vis_predicate': t['main_native_option_vis_predicate'],
        'stock_cached_option_visible': 0x01c1fa78,
        'og_movie_or_still_menu_allowed': t['og_movie_or_still_menu_allowed'],
        'orig_any_active_mode_in_mask': t['orig_any_active_mode_in_mask'],
        'orig_ensure_saved_mode': t['orig_ensure_saved_mode'],
        'orig_carrier_ok_for': t['orig_carrier_ok_for'],
        'orig_og_carrier_slots_load': t['orig_og_carrier_slots_load'],
        'orig_og_carrier_slots_save': t['orig_og_carrier_slots_save'],
        'orig_ensure_carrier_slots_loaded': t['orig_ensure_carrier_slots_loaded'],
        'orig_restore_s4k_fps_for': t['orig_restore_s4k_fps_for'],
        'orig_restore_s4k_quality_for': t['orig_restore_s4k_quality_for'],
        'orig_restore_shd_fps_for': t['orig_restore_shd_fps_for'],
        'orig_og_native_menu_tick_cleanup': t['orig_og_native_menu_tick_cleanup'],
        'orig_og_native_menu_stock_commit': t['orig_og_native_menu_stock_commit'],
        'orig_custom_option_disabled': t['orig_custom_option_disabled'],
        'orig_clear_stale_fw_if_needed': t['orig_clear_stale_fw_if_needed'],
        'orig_before_cp_format_plus4': t['orig_og_movie_adapter_before_cp_format'] + 4,
        'orig_port_og_mr_cp_pre_plus4': t['orig_port_og_mr_cp_pre'] + 4,
        'orig_og_native_menu_commit_plus4': t['og_native_menu_commit'] + 4,
        # Method 31: Shutter angle on the dial (shutter_angle_ap.S)
        **SHUTTER_ANGLE_BINDINGS,
        # Method 32: BIG6 Home screen (big6_home_ap.S)
        **BIG6_BINDINGS,
        # Method 33: Frame Guides (frame_guides_ap.c)
        **FRAME_GUIDES_BINDINGS,
        # Method 30: 3.5mm Mic-In LTC Jam-Sync (ltc_sync_ap.c) bindings
        'ltc_plt_osal_dynamic_id': 0x017164f0,
        # Sony udate RTC + manual TC preset & TC run set vtable targets
        'ltc_udate_get_date_time': 0x03797334,
        'stock_seq_set_tc_preset': 0x0358c940,
        'stock_seq_set_tc_run': 0x0358ca54,
        'ltc_plt_osal_alloc': 0x01718130,
        'ltc_plt_osal_set_src': 0x017153f0,
        'ltc_plt_osal_send': 0x017169c0,
        'ltc_plt_osal_rcv_tmo': 0x01716820,
        'ltc_plt_osal_free': 0x01718450,
        'ltc_plt_dlsym': 0x017166a0,
        'ltc_stock_prm_lock': 0x02ee71e8,
        'ltc_stock_prm_unlock': 0x02ee6ec4,
        'ltc_stock_prm_notify': 0x0256d4ec,
        'ltc_stock_prm_observer_notify': 0x0256c714,
        'ltc_stock_nvram_flush': 0x0252fb04,
        'ltc_cdng_interlock_active': t['ap_cdng_interlock_active'],
        'ltc_stock_is_recording_183f394': 0x0183f394,
        'ltc_prm_usb_streaming_state': 0x028ed3c0,
        'ltc_is_usb_streaming_delayed': 0x0193285c,
        'ltc_prm_usb_streaming_delayed_ptr': 0x0291b578,
        'ltc_native_mode_get': 0x028ecdf8,
        'ltc_native_exposure_mode_get': 0x02909cc8,
        'ltc_native_ntsc_get': 0x0290a420,
        'ltc_native_format_get': 0x028f3ee0,
        'ltc_native_hs_frame_get': 0x028f3f58,
        'ltc_native_frame_get': 0x028f3f80,
        'ltc_native_shd_frame_get': 0x028f3fa8,
        'ltc_native_si4k_frame_get': 0x028f3fd0,
        'ltc_native_sihd_frame_get': 0x028f3ff8,
        'ltc_native_sq_is_24p': 0x01930488,
        'ltc_prm_audio_rec_get': 0x028f6320,
        'ltc_prm_rec_level_get': 0x028f6348,
        'ltc_prm_wind_nr_get': 0x028f6398,
        'ltc_prm_df_mode_ptr': 0x028f6500,
        'ltc_prm_df_mode_meta': 0x028f6514,
        'ltc_prm_tc_run_ptr': 0x028f6528,
        'ltc_prm_tc_run_meta': 0x028f653c,
        'ltc_prm_tc_mode_ptr': 0x028f6550,
        'ltc_prm_tc_mode_meta': 0x028f6564,
        'ltc_prm_scr1003_refresh_ptr': 0x02916fa8,
        'ltc_prm_scr1003_refresh_meta': 0x02916fbc,
        'ltc_prm_jack_mic_get': 0x028fcba0,
        'ltc_adf_cache_type': 0x08a932a0,
        'ltc_adf_cache_ch': 0x05d40412,
        'ltc_adf_cache_bit_depth': 0x08a93338,
        'ltc_adf_cache_delay_change': 0x08a93368,
        'ltc_adf_cache_flag': 0x08a93388,
        'ltc_menu_00aa_leaf_va': 0x05979f50,
        # Still-dial Photo Direct REC 4KFF -> 0x5002 (direct_rec_4kff_ap.c) bindings
        'drec_native_mode_get': 0x028ecdf8,
        'native_direct_rec_get': 0x028ede5c,
        'r334_load_intent': 0x0930ccc0,
        'r359_now': 0x093810dc,
        'r359_switch_guard_active': 0x09381010,
        'r359_switch_guard_disarm': 0x09381000,
        'r350_rearm_on_play_exit': 0x09381f3c,
        'r359_is_normal_movie_mode': 0x09383560,
        'r359_is_ff_frame_rate': 0x093835f8,
        'r328_start': 0x093821ac,
        'r328_stop': 0x09382258,
        'r358_es_flush_tramp': 0x09307470,
        'orig_ue_check_file7': 0x09306b2c,
        # Method 34: Cine EI / Cine EI Quick + Double Exposure Still Fn Menu (cine_ei_ap.c) bindings
        'ap_next_seq_token': 0x035e7de4,
        'ap_iso4029_exec': 0x035f6678,
        'cine_ei_model_lock': 0x02ee71e8,
        'cine_ei_model_unlock': 0x02ee6ec4,
        'cine_ei_shoot_mode': 0x07fdb4b8,
        'cine_ei_direct_rec': 0x07fe28d8,
        'cine_ei_still_movie_switch': 0x08002328,
        'cine_ei_log_shooting': 0x07fec770,
        'cine_ei_picture_prof': 0x07feeac8,
        'cine_ei_base_iso': 0x07fee3c0,
        'cine_ei_base_iso_switch_ei': 0x07fee3e8,
        'cine_ei_ei_auto': 0x07fee420,
        'cine_ei_ei_low': 0x07fee458,
        'cine_ei_ei_high': 0x07fee490,
        'cine_ei_base_iso_high': 0x0806cf10,
        'cine_ei_ev_auto': 0x0806d168,
        'cine_ei_ev_low': 0x0806d198,
        'cine_ei_ev_high': 0x0806d1c8,
        'main_lut_isp_state': t['g_lut_isp_state'],
        'main_lut_g_saved': t['g_saved'],
        'main_send_lut_words': t['main_send_lut_words'],
        'main_send_iso_uipc': t['main_send_iso_uipc'],
        'main_ap_iso_hook': t['main_ap_iso_hook'],
        'main_ap_bulk4063_post_lut': t['main_ap_bulk4063_post_lut'],
        'main_ap_lut_set_param': t['main_ap_lut_set_param'],
        'orig_ap_lut_sync_after_mr_load': t['orig_ap_lut_sync_after_mr_load'],
        'me_dbl_fn_belt_ret_false': 0x021ae13c,
        'me_dbl_fn_belt_gate_cont': 0x021ae198,
        'me_dbl_fn_tile_icon_cont': 0x021af3f0,
        # Methods 35 & 36: 3.2K 100p (alias 5658) & S35 4K 3:2 (alias 5659) (k32_100p_ap.c) bindings
        'k32_register_option': 0x01cd0fe4,
        'k32_register_parent': 0x01cd1934,
        'k32_register_secondary': 0x01cd29f8,
        'k32_register_canonical': 0x01cd2bec,
        'k32_enqueue_movie_format': 0x024ef9bc,
        'k32_enqueue_apsc': 0x024f1014,
        'k32_notify_prop': 0x0256d4ec,
        'k32_model_lock': 0x02ee71e8,
        'k32_model_unlock': 0x02ee6ec4,
        'k32_haita_flush': 0x0252fc78,
        'k32_osal_valloc': 0x01718130,
        'k32_osal_send': 0x017169c0,
        'k32_osal_free': 0x01718450,
        'k32_plt_dlsym': 0x017166a0,
        'k32_rp_record_api_slot': 0x09310008,
        'main_leaf_image': t['leaf_image'],
        'main_stock_disabled': t['stock_disabled'],
        'main_stock_disabled_hd': t['stock_disabled_hd'],
        'main_stock_disabled_hs4k': t['stock_disabled_hs4k'],
        'main_stock_disabled_sihd': t['stock_disabled_sihd'],
        'main_og_engine': t['engine'],
        'og_manual_apsc_crop_active': t['og_manual_apsc_crop_active'],
        'orig_og_native_menu_install': t['orig_og_native_menu_install'],
        'orig_og_native_menu_get': t['orig_og_native_menu_get'],
        'orig_og_native_menu_set': t['orig_og_native_menu_set'],
        'orig_og_58k_wire_active': t['orig_og_58k_wire_active'],
        'orig_og_58k_prepare_format_input': t['orig_og_58k_prepare_format_input'],
        'orig_og_fps_lock_hs4k_active': t['orig_og_fps_lock_hs4k_active'],
        'orig_og_proxy_menu_forbidden': t['orig_og_proxy_menu_forbidden'],
        'orig_og_apsc_forbidden': t['orig_og_apsc_forbidden'],
        'orig_og_movie_adapter_active_mode_plus4': t['og_movie_adapter_active_mode'] + 4,
        'orig_og_native_option_predicate_plus4': t['main_native_option_predicate'] + 4,
        'orig_og_rec_start_blocked_reason_plus4': t['orig_og_rec_start_blocked_reason'] + 4,
        'orig_og_tick_is_idle_plus4': t['orig_og_tick_is_idle'] + 4,
        'orig_finish_switch_cycle_plus4': t['orig_finish_switch_cycle'] + 4,
        'orig_fail_current_switch_plus4': t['orig_fail_current_switch'] + 4,
        'orig_abort_active_phase_plus4': t['orig_abort_active_phase'] + 4,
        'main_port_58k_format_wire': t['main_port_58k_format_wire'],
        'main_port_mpr_set_movie_param_1': t['main_port_mpr_set_movie_param_1'],
        'main_port_mpr_set_movie_param_2': t['main_port_mpr_set_movie_param_2'],
        'k32_native_format_wire_cont': 0x035f8dfc,
        'k32_native_vdt_rate_cont': 0x035bd1fc,
        'k32_native_convert_main_cont': 0x03619814,
        'k32_native_hud_fps_cont': 0x02442314,
        'k32_native_hs_rec_setting_get_cont': 0x01c364cc,
        'k32_native_item_visible_cont': 0x01c0f130,
        'k32_native_item_text_cont': 0x01c10cd8,
        'k32_native_item_text_raw_cont': 0x01c0df94,
        'k32_native_item_grid_r8_cont': 0x01c10a38,
        'k32_native_item_grid_r9_cont': 0x01c10b38,
        'k32_native_mp_send': 0x0183c8e0,
        # Custom Aspect Playback Trimming Fix (Issue #144, trim_aspect_ap.c) bindings
        'trim_model_lock': 0x02ee71e8,
        'trim_model_unlock': 0x02ee6ec4,
        'trim_get_content_info': 0x02383ff4,
        'trim_get_trim_aspect': 0x0238400c,
        'trim_get_aspect_marker': 0x029254ac,
        'trim_setter_holder_init': 0x0258271c,
        'trim_set_trim_aspect': 0x026d1a64,
        'trim_setter_holder_fini': 0x0258272c,
        'trim_update_crop_box': 0x02384f10,
        'trim_orig_compute_base_size_plus4': 0x02384a68,
        'trim_orig_init_trim_aspect_plus4': 0x0238435c,
        'trim_orig_get_min_zoom_plus4': 0x02384420,
        'trim_orig_init_crop_box_plus4': 0x02384fe4,
        # Post-REC RAW Thumbnail (raw_thumb_ap.c) PH[27] BSS bindings
        'cdng_rec_active': t['cdng_rec_active'],
        'cdng_rec_state_val': t['cdng_rec_state_val'],
        'cdng_rec_thread_alive': t['cdng_rec_thread_alive'],
        # Method 37: SA07 Hardware Dictionary AI Subject Recognition (sa07_af_ap.c) bindings
        'sa07_appfw_image_base': 0x00000000,
        'sa07_sony_layout0': 0x07e31eb0,
        'sa07_sony_layout1': 0x07e39e38,
        'sa07_sony_layout2': 0x07e41c80,
        'sa07_sony_layout3': 0x07e49c08,
        'sa07_sony_layout4': 0x07e51a50,
        'sa07_sony_layout5': 0x07e599d8,
        'sa07_sony_layout6': 0x07e61960,
        'sa07_native_factory_init': 0x01731f40,
        'sa07_native_factory_display': 0x01c07d70,
        'sa07_plt_open': 0x01715170,
        'sa07_plt_close': 0x017173f0,
        'sa07_plt_dlopen': 0x01716310,
        'sa07_plt_dlsym': 0x017166a0,
        'sa07_plt_dlclose': 0x01717730,
        'sa07_native_ui_notify_cont': 0x01f02688,
        'sa07_native_af_fn_icon_cont': 0x0242f2d8,
        'sa07_native_af_osd_icon_cont': 0x0242f458,
        'sa07_native_af_sw_get_cont': 0x02e2f0fc,
        'sa07_native_af_sw_set_cont': 0x02e35eec,
        'sa07_legacy_ui_to_raw_050bbe50': 0x050bbe50,
        'sa07_native_ui_to_raw_cont': 0x01c1766c,
        'sa07_native_set_cursor': 0x01b32de4,
        'sa07_native_ctrl_select': 0x01b32e30,
        # DMM 0x62A double-allocation deadlock fix (+0 B PH[26])
        's1c_stock_dmm62a_open': 0x0313a1b8,
        's1c_stock_dmm62a_close': 0x0313a27c,
        's1c_dmm62a_h0': 0x08a8b0fc,
        's1c_dmm62a_h1': 0x08a8b114,
    }

    ld_lines = [
        'ENTRY(usb_menu_045d_get)',
        'SECTIONS {',
        f'  . = {RX_VA:#x};',
        f'  .text {RX_VA:#x} : {{ *(.text*) *(.rodata*) }}',
        f'  ASSERT(. <= {RX_VA + RX_MAX:#x}, "stage1c RX overflow")',
        f'  . = {RW_VA:#x};',
        f'  .bss {RW_VA:#x} (NOLOAD) : {{ *(.bss*) *(COMMON) }}',
        f'  ASSERT(. <= {RW_VA + RW_MAX:#x}, "stage1c RW overflow")',
        '  /DISCARD/ : { *(.eh_frame*) *(.comment*) *(.note*) }',
        '}',
        # In-PH[28] clean non-shadowing chains:
        #   - commit bypass: wfm2 -> cdng -> me_dbl -> lenswb -> ltc -> usb(+hsb) -> main
        #   - caution / 0x0395: cdng -> me_dbl -> lenswb -> blbt -> usb -> ltc -> main
        #   - is_item_disabled_direct: cdng -> me_dbl -> lenswb -> blbt -> ltc -> stock 0x01c0e334
        #   - power_off/on/cancel: usb -> me_dbl -> lenswb -> blbt -> ltc -> k32 -> stock 0x034b84b0/a5c0/a328
        #   - value_text (0x01c07fd0): usb -> ltc -> cdng -> stock
        #   - help_text  (0x01c0e0bc): lenswb -> ltc -> stock
        #   - scr1003_vt10 (0x059a50c0): lenswb -> ltc -> cdng -> stock
        'wfm2_prev_menu_commit_bypass = cdng_menu_commit_bypass;',
        'prev_menu_commit_bypass = me_dbl_menu_commit_bypass;',
        'prev_me_menu_commit_bypass = lenswb_menu_commit_bypass;',
        'prev_lenswb_menu_commit_bypass = ltc_menu_commit_bypass;',
        'prev_ltc_menu_commit_bypass = usb_menu_commit_bypass;',
        'prev_leaf_disabled_caution = me_dbl_leaf_disabled_caution_hook;',
        'prev_me_leaf_disabled_caution = lenswb_leaf_disabled_caution_hook;',
        'prev_lenswb_leaf_disabled_caution = blbt_leaf_disabled_caution_hook;',
        'prev_blbt_leaf_disabled_caution = usb_leaf_disabled_caution_hook;',
        'prev_usb_leaf_disabled_caution = ltc_leaf_disabled_caution_hook;',
        'prev_ltc_leaf_disabled_caution = main_custcl_disabled_caution;',
        'prev_inhibit_caution_get_data = me_dbl_inhibit_caution_get_data_hook;',
        'prev_me_inhibit_caution_get_data = lenswb_inhibit_caution_get_data_hook;',
        'prev_lenswb_inhibit_caution_get_data = blbt_inhibit_caution_get_data_hook;',
        'prev_blbt_inhibit_caution_get_data = usb_inhibit_caution_get_data_hook;',
        'prev_usb_inhibit_caution_get_data = ltc_inhibit_caution_get_data_hook;',
        'prev_ltc_inhibit_caution_get_data = main_inhibit_caution_get_data;',
        'prev_inhibit_caution_clear = me_dbl_inhibit_caution_clear_hook;',
        'prev_me_inhibit_caution_clear = lenswb_inhibit_caution_clear_hook;',
        'prev_lenswb_inhibit_caution_clear = blbt_inhibit_caution_clear_hook;',
        'prev_blbt_inhibit_caution_clear = usb_inhibit_caution_clear_hook;',
        'prev_usb_inhibit_caution_clear = ltc_inhibit_caution_clear_hook;',
        'prev_ltc_inhibit_caution_clear = main_inhibit_caution_clear;',
        'stock_is_item_disabled_direct = me_dbl_is_item_disabled_direct_hook;',
        'prev_me_is_item_disabled_direct = lenswb_is_item_disabled_direct_hook;',
        'prev_lenswb_is_item_disabled_direct = blbt_is_item_disabled_direct_hook;',
        'prev_blbt_is_item_disabled_direct = ltc_is_item_disabled_direct_hook;',
        'stock_sequence_power_off_run = me_dbl_power_off_run_hook;',
        'prev_me_power_off_run = lenswb_power_off_run_hook;',
        'prev_lenswb_power_off_run = blbt_power_off_run_hook;',
        'prev_blbt_power_off_run = ltc_power_off_run_hook;',
        'prev_ltc_power_off_run = k32_power_off_run_hook;',
        'stock_sequence_power_on_run = me_dbl_power_on_run_hook;',
        'prev_me_power_on_run = lenswb_power_on_run_hook;',
        'prev_lenswb_power_on_run = blbt_power_on_run_hook;',
        'prev_blbt_power_on_run = ltc_power_on_run_hook;',
        'prev_ltc_power_on_run = k32_power_on_run_hook;',
        'stock_sequence_power_off_cancel_run = me_dbl_power_off_cancel_run_hook;',
        'prev_me_power_off_cancel_run = lenswb_power_off_cancel_run_hook;',
        'prev_lenswb_power_off_cancel_run = blbt_power_off_cancel_run_hook;',
        'prev_blbt_power_off_cancel_run = ltc_power_off_cancel_run_hook;',
        'prev_ltc_power_off_cancel_run = k32_power_off_cancel_run_hook;',
        'stock_get_menu_value_text = ltc_menu_value_text;',
        'prev_ltc_get_menu_value_text = cdng_get_menu_value_text_hook;',
        'stock_get_menu_help_text = ltc_menu_help_sid;',
        'lwb_stock_scr1003_vt10 = ltc_scr1003_vt10_hook;',
        'prev_ltc_scr1003_vt10 = cdng_scr1003_vt10_hook;',
        'ltc_usb_is_recording = usb_menu_045d_disabled;',
        'ltc_head_inhibit_caution_clear = cdng_inhibit_caution_clear_hook;',
    ]
    for sym, addr in sorted(bindings.items()):
        ld_lines.append(f'{sym} = {addr:#x};')
    ld_path.write_text('\n'.join(ld_lines) + '\n', encoding='utf-8')

    # Compile each translation unit separately with true -fpie (without -static/-no-pie)
    # and audit every .o for forbidden .rodata/.data or ABS64 relocations before linking!
    me_dbl_ap_dir = DBL_EXP_DIR / 'ap'
    compile_units = [
        (HERE / 'stage1c_util.c',             'stage1c_util.c',       COMPILE_FLAGS_NOINL_OUT, HERE),
        (HERE / 'usb_ssd_ap.c',               'usb_ssd_ap.c',         COMPILE_FLAGS_NOINL_OUT, HERE),
        (HERE / 'usb_ssd_hooks.S',            'usb_ssd_hooks.S',      COMPILE_FLAGS,           HERE),
        (ARRI_RED_DIR / 'log_profile_ap.c',   'log_profile_ap.c',     COMPILE_FLAGS_OUT,       ARRI_RED_DIR),
        (OG_AP_DIR / 'sq_custom_ap.c',        'sq_custom_ap.c',       COMPILE_FLAGS_NOINL_OUT, OG_AP_DIR),
        (FF_AP_DIR / 'direct_rec_4kff_ap.c',  'direct_rec_4kff_ap.c', COMPILE_FLAGS_OUT + ['-fno-optimize-sibling-calls'], FF_AP_DIR),
        (CINE_EI_DIR / 'cine_ei_ap.c',        'cine_ei_ap.c',         COMPILE_FLAGS_NOINL_OUT, CINE_EI_DIR),
        (OG_AP_DIR / 'k32_100p_ap.c',         'k32_100p_ap.c',        COMPILE_FLAGS_NOINL_OUT, OG_AP_DIR),
        (ASPECT_PB_DIR / 'trim_aspect_ap.c',  'trim_aspect_ap.c',     COMPILE_FLAGS,           ASPECT_PB_DIR),
        (CDNG_DIR / 'raw_thumb_ap.c',         'raw_thumb_ap.c',       COMPILE_FLAGS_NOINL_OUT, DBL_EXP_DIR),
        (SA07_AF_DIR / 'sa07_af_ap.c',        'sa07_af_ap.c',         COMPILE_FLAGS,           SA07_AF_DIR),
        (WFM2_DIR / 'wfm2_ap.c',              'wfm2_ap.c',            WFM2_COMPILE_FLAGS,      WFM2_DIR),
        (WFM2_DIR / 'wfm2_ap_hooks.S',        'wfm2_ap_hooks.S',      WFM2_COMPILE_FLAGS,      WFM2_DIR),
        (HSB_DIR / 'hsb_menu_hooks.c',        'hsb_menu_hooks.c',     COMPILE_FLAGS,           HSB_DIR),
        (CDNG_DIR / 'cdng_menu_hooks.c',      'cdng_menu_hooks.c',    COMPILE_FLAGS_NOINL_OUT, CDNG_DIR),
        (CDNG_DIR / 'cdng_menu_hooks.S',      'cdng_menu_hooks.S',    COMPILE_FLAGS,           CDNG_DIR),
        (CDNG_DIR / 'cdng_wb_meta.c',         'cdng_wb_meta.c',       COMPILE_FLAGS_NOINL_OUT, CDNG_DIR),
        (me_dbl_ap_dir / 'me_dbl_ghost.c',    'me_dbl_ghost.c',       WFM2_COMPILE_FLAGS,      me_dbl_ap_dir),
        (me_dbl_ap_dir / 'me_dbl_banner.c',   'me_dbl_banner.c',      COMPILE_FLAGS_OUT,       me_dbl_ap_dir),
        (me_dbl_ap_dir / 'me_dbl_ap.c',       'me_dbl_ap.c',          COMPILE_FLAGS_NOINL_OUT, me_dbl_ap_dir),
        (LENSWB_DIR / 'lenswb_ap.c',          'lenswb_ap.c',          COMPILE_FLAGS_NOINL_OUT, LENSWB_DIR),
        (BLBT_DIR / 'blbt_ap.c',              'blbt_ap.c',            COMPILE_FLAGS_OUT,       BLBT_DIR),
        (LTC_DIR / 'ltc_sync_ap.c',           'ltc_sync_ap.c',        COMPILE_FLAGS_NOINL_OUT, LTC_DIR),
        (SHUTTER_ANGLE_DIR / 'shutter_angle_ap.S', 'shutter_angle_ap.S', COMPILE_FLAGS,         SHUTTER_ANGLE_DIR),
        (BIG6_DIR / 'big6_home_ap.S',          'big6_home_ap.S',       COMPILE_FLAGS,           BIG6_DIR),
        (FRAME_GUIDES_DIR / 'frame_guides_ap.c', 'frame_guides_ap.c',  COMPILE_FLAGS_OUT,       FRAME_GUIDES_DIR),
    ]
    forbidden_fp_mnems = (
        'fadd', 'fsub', 'fmul', 'fdiv', 'fmadd', 'fmsub', 'fmov', 'fcmp', 'fcvt',
        'scvtf', 'ucvtf', 'fcvtzs', 'fcvtzu', 'frint', 'fsqrt', 'fabs', 'fneg',
        'movi', 'dup', 'ins', 'umov', 'smov', 'ld1', 'st1', 'ld2', 'st2',
        'addv', 'saddlv', 'uaddlv', 'cmeq', 'cmgt', 'cmge',
    )
    fp_allowed_units = {'wfm2_ap.c', 'wfm2_ap_hooks.S', 'me_dbl_ghost.c'}
    fp_allowed_funcs: set[str] = set()
    non_fp_funcs: set[str] = set()
    md_obj = Cs(CS_ARCH_ARM64, CS_MODE_ARM)

    def _is_fp_simd_insn(ins) -> bool:
        mnem = ins.mnemonic.lower()
        if mnem.startswith(forbidden_fp_mnems):
            return True
        op = ins.op_str.lower()
        for tok in op.replace(',', ' ').replace('[', ' ').replace(']', ' ').replace('{', ' ').replace('}', ' ').split():
            base = tok.split('.')[0]
            if len(base) >= 2 and base[0] in 'vqdshb' and base[1:].isdigit():
                return True
        return False

    obj_paths = []
    for src_path, src_name, cflags, inc_dir in compile_units:
        obj_p = obj_dir / (src_name + '.o')
        inc_flags = [f'-I{inc_dir}'] if inc_dir == HERE else [f'-I{inc_dir}', f'-I{HERE}']
        c_cmd = [zig_exe, 'cc', *cflags, *inc_flags, '-c', str(src_path), '-o', str(obj_p)]
        cres = subprocess.run(c_cmd, capture_output=True, text=True)
        if cres.returncode != 0:
            print(cres.stdout)
            print(cres.stderr)
            raise RuntimeError(f'Zig compile failed for {src_name}')
        oef = ELFFile(io.BytesIO(obj_p.read_bytes()))
        no_fp_unit = src_name not in fp_allowed_units
        osymtab = oef.get_section_by_name('.symtab')
        if osymtab is not None:
            for osym in osymtab.iter_symbols():
                if osym.name and osym['st_shndx'] != 'SHN_UNDEF' and osym['st_info']['type'] == 'STT_FUNC':
                    if no_fp_unit:
                        non_fp_funcs.add(osym.name)
                    else:
                        fp_allowed_funcs.add(osym.name)
        for osec in oef.iter_sections():
            if osec['sh_type'] == 'SHT_RELA' and not osec.name.startswith(('.rela.debug', '.rela.eh_frame')):
                if not osec.name.startswith('.rela.text'):
                    raise RuntimeError(f'{src_name}: forbidden non-text relocation section {osec.name}')
                for rel in osec.iter_relocations():
                    if rel['r_info_type'] in FORBIDDEN_OBJ_RELOCS:
                        raise RuntimeError(
                            f'{src_name}: forbidden absolute relocation type {rel["r_info_type"]} in {osec.name} @ {rel["r_offset"]:#x}'
                        )
            elif (osec['sh_flags'] & 0x4) and osec['sh_size'] > 0:
                sec_data = osec.data()
                for ins in md_obj.disasm(sec_data, 0):
                    mnem = ins.mnemonic.lower()
                    if mnem.startswith(FORBIDDEN_LSE_PREFIXES):
                        raise RuntimeError(f'{src_name} ({osec.name}): forbidden LSE insn @ {ins.address:#x}: {ins.mnemonic} {ins.op_str}')
                    if mnem.startswith(FORBIDDEN_RCPC_PREFIXES):
                        raise RuntimeError(f'{src_name} ({osec.name}): forbidden RCPC insn @ {ins.address:#x}: {ins.mnemonic} {ins.op_str}')
                    if no_fp_unit and _is_fp_simd_insn(ins):
                        raise RuntimeError(f'{src_name} ({osec.name}): forbidden FP/SIMD insn @ {ins.address:#x}: {ins.mnemonic} {ins.op_str}')
        obj_paths.append(str(obj_p))
    overlap_funcs = fp_allowed_funcs & non_fp_funcs
    if overlap_funcs:
        raise RuntimeError(f'FP/non-FP symbol name collision: {sorted(overlap_funcs)}')

    gc_roots = [
        # Branch hooks + raw instruction hooks
        's1c_dmm62a_open_safe', 's1c_dmm62a_close_safe',
        'cdng_inhibit_caution_get_data_hook', 'cdng_inhibit_caution_clear_hook',
        'cdng_leaf_disabled_caution_hook', 'cdng_submenu_disabled_caution_hook',
        'cdng_menu_commit_bypass', 'usb_trace_mpr_callback_hook',
        'usb_is_supported_hook', 'usb_is_visible_hook',
        'usb_get_menu_value_text_hook', 'usb_media_other_open_screen_hook',
        'usb_power_off_run_hook', 'usb_power_on_run_hook', 'usb_power_off_cancel_run_hook',
        'wfm2_ap_on_notify', 'wfm2_ap_setup_entry', 'wfm2_ap_update_entry',
        'wfm2_evf_hist_disp_hook', 'wfm2_lcd_hist_disp_hook', 'wfm2_val_081b',
        'cdng_toggle_super_35mm_hook', 'cdng_set_super_35mm_hook',
        'cdng_try_rec_trigger',
        'cdng_rec_start_entry_hook', 'cdng_rec_start_entry_alt_hook',
        'cdng_rec_start_guard_43_hook', 'cdng_rec_start_guard_44_hook',
        'cdng_rec_start_guard_45_hook', 'cdng_rec_start_272e738_hook',
        'cdng_update_rec_frame_lcd_hook', 'cdng_update_rec_frame_evf_hook',
        'cdng_lcd_rec_stby_hook',
        'cdng_prev_on_toggle_hook', 'cdng_prev_poll_step_hook', 'cdng_prev_is_pending_hook',
        'cdng_sq_restore_is_pending',
        'cdng_raw_prev_restore_pending_get', 'cdng_raw_prev_boot_checked_get',
        'cdng_raw_boot_probe_invalidate', 'cdng_raw_on_nonlive_user_format_commit',
        'cdng_og_native_menu_commit_entry_hook',
        'cdng_raw_shadow_or_restore_active',
        'cdng_get_menu_value_text_hook', 'cdng_scr1003_vt10_hook',
        # RELA menu callbacks & interlock hooks
        'usb_leaf_1113_disabled', 'usb_leaf_1120_disabled', 'usb_leaf_1121_disabled',
        'usb_menu_045d_get', 'usb_menu_045d_set', 'usb_menu_045d_commit', 'usb_menu_045d_disabled',
        'usb_menu_045c_get', 'usb_menu_045c_set', 'usb_menu_045c_commit', 'usb_menu_045c_disabled',
        'usb_menu_045b_get', 'usb_menu_045b_set', 'usb_menu_045b_commit', 'usb_menu_045b_disabled',
        'usb_menu_045e_get', 'usb_menu_045e_set', 'usb_menu_045e_commit', 'usb_menu_045e_disabled',
        'hsb_menu_0123_get', 'hsb_menu_0123_set', 'hsb_menu_0123_commit', 'hsb_menu_0123_disabled',
        'cdng_menu_009a_get', 'cdng_menu_009a_set', 'cdng_menu_009a_commit', 'cdng_menu_009a_disabled',
        'cdng_menu_0020_get', 'cdng_menu_0020_set', 'cdng_menu_0020_commit', 'cdng_menu_0020_disabled',
        'cdng_menu_001e_get', 'cdng_menu_001e_set', 'cdng_menu_001e_commit', 'cdng_menu_001e_disabled',
        'cdng_menu_0048_get', 'cdng_menu_0048_set', 'cdng_menu_0048_commit', 'cdng_menu_0048_disabled',
        'cdng_is_item_disabled_direct_hook',
        'cdng_leaf_0022_disabled', 'cdng_sub_0023_disabled', 'cdng_sub_004b_disabled',
        'cdng_leaf_00ac_disabled', 'cdng_leaf_00ad_disabled', 'cdng_leaf_00ae_disabled',
        'cdng_leaf_00af_disabled',
        *WFM2_LAYOUT_GC_ROOTS,
        # Path C (ARRI LogC3 / RED Log3G10) menu table, callbacks, Select LUT grey-out, Embed LUT & MR hooks
        'log_profile_gamut_rows',
        'log_profile_gamut_get', 'log_profile_gamut_set', 'log_profile_gamut_commit',
        'log_profile_select_lut_s709_disabled', 'log_profile_select_lut_709_800_disabled',
        'log_profile_embed_sel_hook',
        'log_profile_bulk4063_hook', 'log_profile_set_setting_load_hook',
        'log_profile_set_setting_save_hook', 'log_profile_save_expand_mr_hook',
        # Double Exposure + Ghost Overlay + Drive Mode Guard hooks, menu callbacks & diagnostic exports
        'me_dbl_is_cont_burst_mode', 'me_dbl_is_blbt_drive_inhibited', 'me_dbl_is_still_format_jpeg_capable',
        'me_dbl_quiesce_for_power_off', 'me_dbl_ap_is_burst_suppressed',
        'me_dbl_ap_draw_fb_hook', 'me_dbl_draw_fb_hook', 'me_dbl_set_screen_rotate_hook',
        'me_dbl_dispatch_event_hook', 'me_dbl_dispatch_event_sys_hook',
        'me_dbl_read_still_image_hook', 'me_dbl_mpr_pb_start_hook', 'me_dbl_mpr_pb_stop_hook',
        'me_dbl_power_off_run_hook', 'me_dbl_power_on_run_hook', 'me_dbl_power_off_cancel_run_hook',
        'me_dbl_menu_01f3_get', 'me_dbl_menu_01f3_set', 'me_dbl_menu_01f3_disabled',
        'me_dbl_menu_commit_bypass', 'me_dbl_leaf_disabled_caution_hook',
        'me_dbl_inhibit_caution_get_data_hook', 'me_dbl_inhibit_caution_clear_hook',
        'me_dbl_is_item_disabled_direct_hook',
        'me_dbl_worker_process_one',
        'me_dbl_ap_get_mode', 'me_dbl_ap_get_sm_state', 'me_dbl_ap_get_last_composite_uid',
        'me_dbl_ap_get_last_error', 'me_dbl_ap_get_manual_trigger_count',
        'me_dbl_ap_get_blend_success_count', 'me_dbl_ap_get_ghost_success_count',
        'me_dbl_ghost_load_from_file', 'me_dbl_ghost_load_from_mem',
        'me_dbl_ghost_release_buffers', 'me_dbl_ghost_request_hide',
        'me_dbl_ghost_set_armed', 'me_dbl_ghost_set_kill_switch',
        'me_dbl_ghost_set_screen_mgr', 'me_dbl_ghost_is_visible',
        'me_dbl_ghost_get_state_flags',
        # Double Exposure OSD Synthesis Status Banner & DCALPRE1 multiplexer
        'me_dbl_dcal_reg_cb_hook', 'me_dbl_pre_present_mux',
        'me_dbl_banner_set_gfxeng', 'me_dbl_banner_ensure_registered',
        'me_dbl_banner_show_synthesizing', 'me_dbl_banner_tick_anim',
        'me_dbl_banner_show_done', 'me_dbl_banner_show_error',
        'me_dbl_banner_clear', 'me_dbl_banner_check_timeout_ms',
        'me_dbl_banner_get_state', 'me_dbl_banner_get_anim_step',
        'me_dbl_banner_is_registered',
        'me_dbl_banner_get_paint_count',
        # Method 27 (副厂矫正 / lenswb) hooks, menu callbacks & diagnostic exports
        'lenswb_tick_poll', 'lenswb_ap_osal_rx_hook', 'lenswb_ap_handle_rx',
        'lenswb_power_off_run_hook', 'lenswb_power_on_run_hook', 'lenswb_power_off_cancel_run_hook',
        'lenswb_menu_get', 'lenswb_menu_set', 'lenswb_menu_disabled',
        'lenswb_get_menu_help_text_hook', 'lenswb_menu_commit_bypass',
        'lenswb_leaf_disabled_caution_hook', 'lenswb_check_leaf_disabled_caution',
        'lenswb_inhibit_caution_get_data_hook', 'lenswb_inhibit_caution_clear_hook',
        'lenswb_is_item_disabled_direct_hook',
        'lenswb_scr1004_vt10_hook', 'lenswb_scr1003_vt10_hook',
        'lenswb_diag_get_table_valid', 'lenswb_diag_get_table_count', 'lenswb_diag_get_menu_on',
        'lenswb_diag_get_lens_has_model', 'lenswb_diag_get_lens_matched', 'lenswb_diag_get_lens_crc',
        'lenswb_diag_get_matched_rb', 'lenswb_diag_get_revision', 'lenswb_diag_get_suspended',
        'lenswb_diag_get_boot_state', 'lenswb_diag_get_cp_synced',
        'lenswb_diag_get_sd_import_count', 'lenswb_diag_get_emmc_write_count',
        'lenswb_diag_get_sync_dirty', 'lenswb_diag_get_rescan_req',
        # Method 28 (Mechanical/EFCS Bulb Timer / blbt) hooks & diagnostic exports
        'blbt_ap_set_bulb_timer_hook', 'blbt_ap_cancel_bulb_timer_hook',
        'blbt_tick_poll', 'blbt_power_off_run_hook', 'blbt_power_on_run_hook',
        'blbt_power_off_cancel_run_hook', 'blbt_menu_01bd_disabled',
        'blbt_is_item_disabled_direct_hook', 'blbt_is_enabled', 'blbt_force_disable_for_me_dbl',
        'blbt_leaf_disabled_caution_hook', 'blbt_check_leaf_disabled_caution',
        'blbt_inhibit_caution_get_data_hook', 'blbt_inhibit_caution_clear_hook',
        'blbt_diag_get_boot_done', 'blbt_diag_get_user_en', 'blbt_diag_get_sec',
        'blbt_diag_get_cp_synced', 'blbt_diag_get_suspended',
        'blbt_diag_get_last_written_065e', 'blbt_diag_get_persist_dirty',
        # S&Q Policy (sq_custom_ap.c) seams & diagnostics
        'sq_is_true_sq_hook', 'sq_mode_allowed_hook', 'sq_ff_crop_override_hook',
        'sq_on_enter_policy_hook', 'sq_cap_fps_option_disabled_hook',
        'sq_diag_get_timelapse_suspends',
        'sq_diag_get_last_clamp_alias',
        # S&Q 9-slot memory hook wrappers & diagnostics
        'sq_slots_save_carrier_hook', 'sq_slots_apply_target_hook',
        'sq_slots_restore_stock_hook', 'sq_slots_set_ff_hook',
        'sq_slots_restore_same_config_hook',
        'sq_diag_get_slot_saves', 'sq_diag_get_slot_restores',
        'sq_diag_get_slot_writes', 'sq_diag_get_slot_loaded',
        # 3.5K->HD & S&Q clamp hook exports
        'sq_og_35k_hd_active_hook', 'sq_35k_hd_sq_active',
        'sq_option_vis_predicate_tail_hook', 'sq_custom_option_disabled_hook',
        'sq_cached_option_visible_hook',
        'sq_cap_fps_val_ok_hook',
        'sq_mr_cp_pre_entry_hook', 'sq_before_cp_format_entry_hook',
        'sq_carrier_ok_clamp_shd_mr_hook', 'sq_carrier_ok_clamp_shd_cpfmt_hook',
        'sq_carrier_ok_clamp_shd_reconcile_hook',
        'sq_carrier_slots_load_hook',
        'sq_diag_get_rec_fps_clamps', 'sq_diag_get_haita_flushes',
        'sq_diag_get_mr_slot_loaded', 'sq_diag_get_mr_slot_tag',
        # Cross-Dial Normal Movie carrier-slot hooks & diagnostics
        'sq_nm_restore_s4k_fps_hook', 'sq_nm_restore_s4k_quality_hook', 'sq_nm_restore_shd_fps_hook',
        'sq_carrier_ok_clamp_shd_deferred_hook', 'sq_idle_tick_cleanup_hook',
        'sq_adapter_submit_park_commit_hook',
        'sq_diag_get_nm_slot_saves', 'sq_diag_get_nm_slot_writes',
        'sq_diag_get_nm_mr_slot_loaded', 'sq_diag_get_nm_mr_slot_tag',
        # Method 31: Shutter angle on the dial
        *SHUTTER_ANGLE_GC_ROOTS,
        # Method 32: BIG6 Home screen
        *BIG6_GC_ROOTS,
        # Method 33: Frame Guides
        *FRAME_GUIDES_GC_ROOTS,
        # Method 30: 3.5mm Mic-In LTC Jam-Sync (ltc_sync_ap.c) hooks, decoder & diagnostics
        'ltc_menu_get', 'ltc_menu_set', 'ltc_menu_disabled',
        'ltc_menu_value_text', 'ltc_menu_help_sid', 'ltc_menu_caution_hook',
        'ltc_leaf_disabled_caution_hook', 'ltc_menu_commit_bypass',
        'ltc_inhibit_caution_get_data_hook', 'ltc_inhibit_caution_clear_hook',
        'ltc_is_item_disabled_direct_hook',
        'ltc_power_off_run_hook', 'ltc_power_on_run_hook', 'ltc_power_off_cancel_run_hook',
        'ltc_scr1003_vt10_hook', 'ltc_tick_poll', 'ltc_is_syncing',
        'ltc_decoder_init', 'ltc_decoder_on_discontinuity',
        'ltc_decoder_feed_pcm16', 'ltc_decoder_feed_pcm24',
        'ltc_compute_target_tc', 'ltc_format_value_str',
        'ltc_sync_worker_entry',
        'ltc_diag_get_state', 'ltc_diag_get_last_err', 'ltc_diag_get_ui_rev',
        'ltc_diag_get_pending_caution', 'ltc_diag_get_suspended',
        'ltc_diag_get_last_tc_packed', 'ltc_diag_get_last_tc_meta',
        'ltc_diag_get_sync_count', 'ltc_diag_get_pkt_count',
        'ltc_diag_get_dmm_free_count', 'ltc_diag_get_discont_count',
        'ltc_diag_get_last_value_text', 'ltc_diag_set_pipe_delay_us',
        # S&Q Free-Run TC catch-up, manual preset & TC run set hook exports
        'ltc_manual_tc_preset_hook', 'ltc_notify_manual_tc_preset',
        'ltc_tc_run_set_hook', 'ltc_notify_tc_run_set',
        'ltc_sq_tc_worker_entry', 'ltc_sq_tc_compute_target',
        'ltc_sq_tc_udate_diff_us', 'ltc_sq_tc_frame_idx_from_tc',
        'ltc_sq_tc_frame_idx_to_tc',
        'ltc_diag_get_sq_tc_state', 'ltc_diag_get_sq_tc_catchup_count',
        'ltc_diag_get_sq_tc_cancel_count', 'ltc_diag_get_sq_tc_fetch_ok_count',
        'ltc_diag_get_sq_tc_fetch_fail_count', 'ltc_diag_get_sq_tc_anchor_packed',
        'ltc_diag_get_sq_tc_last_target_packed', 'ltc_diag_get_sq_tc_accum_suspend_us',
        'ltc_diag_get_sq_tc_pause_mono_us', 'ltc_diag_get_sq_tc_anchor_mono_us',
        'ltc_diag_get_sq_tc_pending_wake', 'ltc_sq_tc_cp_fnv1a32',
        # Still-dial Photo Direct REC 4KFF -> 0x5002 (direct_rec_4kff_ap.c)
        'drec_4kff_is_active', 'drec_4kff_on_272e738_pre',
        'drec_4kff_on_rec_start_43', 'drec_4kff_cancel', 'drec_4kff_tick',
        'drec_rec_stop_48_hook', 'drec_es_flush_pre_hook', 'drec_ue_check_file7_hook',
        'drec_diag_get',
        # Method 34: Cine EI / Cine EI Quick + Double Exposure Still Fn Menu (cine_ei_ap.c)
        'cine_ei_resolve_state', 'cine_ei_lock_base_iso_high', 'cine_ei_patch_iso_slog3',
        'cine_ei_sync_uipc', 'cine_ei_iso_hook', 'cine_ei_iso_post_hook', 'cine_ei_set',
        'cine_ei_bulk4063_hook', 'cine_ei_bulk4063_post_hook', 'cine_ei_lut_set_param_hook',
        'cine_ei_sync_after_mr_load_hook',
        'cine_ei_diag_get_prev_base', 'cine_ei_diag_get_last_ei',
        'cine_ei_diag_get_last_active', 'cine_ei_diag_get_sync_count',
        'cine_ei_avail_lt_4', 'cine_ei_avail_lt_3', 'cine_ei_avail_lt_15',
        'cine_ei_avail_lt_26', 'cine_ei_avail_lt_14', 'cine_ei_avail_lt_13',
        'me_dbl_fn_belt_gate_hook', 'me_dbl_fn_tile_icon_hook',
        # Methods 35 & 36: 3.2K 100p (alias 5658) + S35 4K 3:2 (alias 5659) (k32_100p_ap.c)
        'k32_option_cache', 'k32_live_active_mode', 'k32_is_live_active',
        'k32_deferred_active_mode', 'k32_is_deferred_active', 'k32_wire_active',
        'k32_prepare_format_input_hook', 'k32_or_58k_wire_active_hook',
        'k32_before_set_movie_rec_param', 'k32_menu_disabled',
        'k32_mr_cp_pre_begin', 'k32_mr_cp_pre_end',
        'k32_set_setting_load_hook', 'k32_set_setting_save_hook', 'k32_save_expand_mr_hook',
        'k32_native_menu_get', 'k32_native_menu_set', 'k32_native_menu_commit',
        'k32_native_menu_install_hook', 'k32_custom_option_disabled_hook',
        'k32_fps_lock_hs4k_active_hook', 'k32_proxy_menu_forbidden_hook',
        'k32_apsc_forbidden_hook', 'k32_idle_tick_cleanup_hook',
        'k32_power_off_run_hook', 'k32_power_on_run_hook', 'k32_power_off_cancel_run_hook',
        'k32_item_res', 'k32_diag_get_state', 'k32_diag_set_active_for_test',
        'k32_og_movie_adapter_active_mode_hook', 'k32_native_option_predicate_hook',
        'k32_format_wire_hook', 'k32_set_movie_param_1_hook', 'k32_set_movie_param_2_hook',
        'k32_vdt_rate_hook', 'k32_convert_main_params_epilogue', 'k32_hud_fps_hook',
        'k32_hs_rec_setting_get_tail', 'k32_item_visible_hook',
        'k32_item_text_hook', 'k32_item_text_raw_hook',
        'k32_item_grid_r8_hook', 'k32_item_grid_r9_hook',
        's35_af_window_send_hook',
        's35_apsc_forced_meta_hook',
        's35_menu_disabled_legacy_og', 's35_menu_disabled_35k_og',
        's35_menu_disabled_hd', 's35_menu_disabled_58k_4k', 's35_menu_disabled_58k_hd',
        's35_menu_disabled_ff_s4k', 's35_menu_disabled_ff_hs4k',
        's35_stage2_tick_step', 's35_diag_get_state',
        'cdng_raw_mid34_locked', 'cdng_internal_commit_depth_get',
        'cdng_sq_cancel_restore_for_user_commit',
        'k32_carrier_busy',
        'k32_og_rec_start_blocked_reason_hook', 'k32_og_rec_start_blocked_reason_orig',
        'k32_og_tick_is_idle_hook', 'k32_og_tick_is_idle_orig',
        'k32_finish_switch_cycle_hook', 'k32_finish_switch_cycle_orig',
        'k32_fail_current_switch_hook', 'k32_fail_current_switch_orig',
        'k32_abort_active_phase_hook', 'k32_abort_active_phase_orig',
        # CinemaDNG .SRAW v3 WB metadata fix (+0 B PH[26])
        'cdng_wb_resolve_kelvin_hook', 'cdng_wb_stamp_meta_bcopy_hook',
        'cdng_wb_sraw_hdr_entry_hook', 'cdng_wb_sraw_hdr_orig_cont',
        'cdng_wb_sraw_frm3_entry_hook', 'cdng_wb_sraw_frm3_orig_cont',
        # Custom Aspect Playback Trimming Fix (Issue #144, trim_aspect_ap.c)
        'trim_compute_base_size_hook', 'trim_compute_base_size_orig',
        'trim_init_trim_aspect_hook', 'trim_init_trim_aspect_orig',
        'trim_get_min_zoom_hook', 'trim_get_min_zoom_orig',
        'trim_init_crop_box_hook', 'trim_init_crop_box_orig',
        # Post-REC RAW Thumbnail + Linked RAW Folder Delete (raw_thumb_ap.c)
        'raw_thumb_on_clip_finished_hook',
        'raw_thumb_pre_delete_hook',
        'raw_thumb_post_delete_wait_hook',
        'raw_thumb_worker_process_one',
        'raw_thumb_is_usb_busy',
        'raw_thumb_quiesce_for_power_off',
        'raw_thumb_resume_from_power_off',
        'raw_thumb_kick_after_usb_resume',
        'raw_thumb_diag_get_last_error',
        'raw_thumb_diag_get_counts',
        # Method 37: SA07 Hardware Dictionary AI Subject Recognition (sa07_af_ap.c)
        'sa07_af_boot_init',
        'sa07_af_quiesce_for_power_off',
        'sa07_af_display_hook',
        'sa07_af_ui_to_raw_hook',
        'sa07_af_ctrl_select_hook',
        'sa07_af_ui_notify_hook',
        'sa07_af_fn_icon_hook',
        'sa07_af_osd_icon_hook',
        'sa07_af_sw_get_hook',
        'sa07_af_sw_set_hook',
    ]
    cmd = [
        zig_exe, 'cc', *LINK_FLAGS,
        '-Wl,-e,usb_menu_045d_get',
        '-Wl,--gc-sections',
        *[f'-Wl,-u,{s}' for s in gc_roots],
        '-Wl,--image-base=0',
        f'-Wl,-T,{ld_path}',
        *obj_paths,
        '-o', str(elf_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout)
        print(res.stderr)
        raise RuntimeError('Zig link failed for Stage 1C')

    raw = elf_path.read_bytes()
    ef = ELFFile(io.BytesIO(raw))

    for sec in ef.iter_sections():
        if sec['sh_size'] == 0:
            continue
        if sec.name.startswith(('.rela', '.rel', '.got', '.data', '.init_array', '.fini_array')):
            raise RuntimeError(f'Stage 1C forbidden non-empty section: {sec.name} ({sec["sh_size"]} B)')

    symtab = ef.get_section_by_name('.symtab')
    undef = [s.name for s in symtab.iter_symbols() if s.name and s['st_shndx'] == 'SHN_UNDEF']
    if undef:
        raise RuntimeError(f'Stage 1C undefined symbols: {undef}')

    text_sec = ef.get_section_by_name('.text')
    bss_sec = ef.get_section_by_name('.bss')
    assert text_sec is not None and text_sec['sh_addr'] == RX_VA
    code = text_sec.data()
    bss_sz = bss_sec['sh_size'] if bss_sec is not None else 0
    syms = {s.name: s['st_value'] for s in symtab.iter_symbols() if s.name and s['st_value']}

    # Verify Cortex-A53 ARMv8.0 instruction safety & AArch64 x29 FP-chain integrity across ALL linked STT_FUNC:
    #   - 0 ARMv8.1 LSE & 0 ARMv8.3 RCPC across EVERY function in PH[28]
    #   - 0 compiler_rt memcpy/memset/memmove leaks
    #   - Strict 0 FP/SIMD across EVERY linked function EXCEPT the 2 explicitly-allowed FP TUs
    #     (wfm2_ap.c / wfm2_ap_hooks.S and me_dbl_ghost.c), catching any compiler_rt NEON leak
    #   - x29 FP-chain guardrail: 0 non-FP writes to x29/w29 across ALL linked PH[28] functions,
    #     balanced x29 save/restore in drec_es_flush_pre_hook, and valid 16B-aligned FP frame setup
    #     before bl cdng_og_native_menu_commit_orig_cont in cdng_og_native_menu_commit_entry_hook
    for forbidden_rt in ('memcpy', 'memset', 'memmove'):
        if forbidden_rt in syms and RX_VA <= syms[forbidden_rt] < RX_VA + len(code):
            raise RuntimeError(f'Forbidden compiler_rt symbol linked into PH[28]: {forbidden_rt} @ {syms[forbidden_rt]:#x}')
    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
    md.detail = True
    self_test_x29_guardrail(md)

    orig_cont_va = syms['cdng_og_native_menu_commit_orig_cont']
    commit_hook_stp_pc = None
    commit_hook_setfp_pc = None
    commit_hook_bl_cont_pcs: list[int] = []
    commit_hook_checked = False
    drec_flush_checked = False
    drec_flush_stp_x29_pc = None
    drec_flush_ldp_x29_pc = None
    rx_end = RX_VA + len(code)
    sym_list = list(symtab.iter_symbols())
    func_ranges: list[tuple[str, int, int]] = []
    sized_intervals: list[tuple[int, int]] = []
    all_sym_vas = sorted({s['st_value'] for s in sym_list if RX_VA <= s['st_value'] <= rx_end})
    for s in sym_list:
        if s['st_info']['type'] == 'STT_FUNC' and s['st_size'] > 0:
            va = s['st_value']
            sz = s['st_size']
            if RX_VA <= va and va + sz <= rx_end:
                func_ranges.append((s.name, va, sz))
                sized_intervals.append((va, va + sz))
    for s in sym_list:
        if s['st_info']['type'] == 'STT_FUNC' and s['st_size'] == 0:
            va = s['st_value']
            if RX_VA <= va < rx_end and not any(lo <= va < hi for lo, hi in sized_intervals):
                nxt = next((v for v in all_sym_vas if v > va), rx_end)
                if nxt > va:
                    func_ranges.append((s.name, va, nxt - va))

    for fn_name, va, sz in func_ranges:
        strict_no_fp = fn_name not in fp_allowed_funcs
        if fn_name == 'cdng_og_native_menu_commit_entry_hook':
            commit_hook_checked = True
        elif fn_name == 'drec_es_flush_pre_hook':
            drec_flush_checked = True
        for ins in md.disasm(code[va - RX_VA:va - RX_VA + sz], va):
            mnem = ins.mnemonic.lower()
            op = ins.op_str.lower()
            if mnem.startswith(FORBIDDEN_LSE_PREFIXES):
                raise RuntimeError(f'Forbidden LSE insn @ {ins.address:#x} ({fn_name}): {ins.mnemonic} {ins.op_str}')
            if mnem.startswith(FORBIDDEN_RCPC_PREFIXES):
                raise RuntimeError(f'Forbidden RCPC insn @ {ins.address:#x} ({fn_name}): {ins.mnemonic} {ins.op_str}')
            if strict_no_fp and _is_fp_simd_insn(ins):
                raise RuntimeError(f'Forbidden FP/SIMD insn @ {ins.address:#x} ({fn_name}): {ins.mnemonic} {ins.op_str}')
            if fn_name == 'drec_es_flush_pre_hook':
                if mnem == 'stp' and op in ('x18, x29, [sp, #0x80]', 'x18, fp, [sp, #0x80]'):
                    drec_flush_stp_x29_pc = ins.address
                elif mnem == 'ldp' and op in ('x18, x29, [sp, #0x80]', 'x18, fp, [sp, #0x80]') and drec_flush_stp_x29_pc is not None:
                    drec_flush_ldp_x29_pc = ins.address
                    continue  # balanced asm save/restore of x29 before tail-branch to r358_es_flush_tramp
            if _writes_x29_or_w29(ins) and not _is_std_fp_x29_write(ins):
                raise RuntimeError(f'Forbidden non-FP x29/w29 write @ {ins.address:#x} ({fn_name}): {ins.mnemonic} {ins.op_str}')
            if fn_name == 'cdng_og_native_menu_commit_entry_hook':
                if mnem == 'stp' and op.startswith(('x29, x30, [sp', 'fp, lr, [sp')):
                    if commit_hook_stp_pc is None:
                        commit_hook_stp_pc = ins.address
                elif (mnem == 'mov' and op in ('x29, sp', 'fp, sp')) or (mnem == 'add' and op.startswith(('x29, sp,', 'fp, sp,'))):
                    if mnem == 'add':
                        imm_s = op.split('#', 1)[1].strip()
                        imm_v = int(imm_s, 0)
                        assert (imm_v & 0xf) == 0, f'Unaligned FP offset {imm_v:#x} in {fn_name}'
                    if commit_hook_setfp_pc is None:
                        commit_hook_setfp_pc = ins.address
                elif mnem == 'bl':
                    w_bl = struct.unpack_from('<I', code, ins.address - RX_VA)[0]
                    if decode_branch_target(w_bl, ins.address) == orig_cont_va:
                        commit_hook_bl_cont_pcs.append(ins.address)
    assert commit_hook_checked and drec_flush_checked, (commit_hook_checked, drec_flush_checked)
    assert drec_flush_stp_x29_pc is not None and drec_flush_ldp_x29_pc is not None and drec_flush_stp_x29_pc < drec_flush_ldp_x29_pc, (
        f'drec_es_flush_pre_hook missing balanced x29 save/restore: stp={drec_flush_stp_x29_pc}, ldp={drec_flush_ldp_x29_pc}'
    )
    assert commit_hook_stp_pc is not None and commit_hook_setfp_pc is not None and commit_hook_bl_cont_pcs, (
        f'cdng_og_native_menu_commit_entry_hook missing FP frame or orig_cont BL: '
        f'stp={commit_hook_stp_pc}, setfp={commit_hook_setfp_pc}, bls={commit_hook_bl_cont_pcs}'
    )
    assert commit_hook_stp_pc < commit_hook_setfp_pc < min(commit_hook_bl_cont_pcs), (
        f'cdng_og_native_menu_commit_entry_hook FP setup must precede bl orig_cont: '
        f'stp={commit_hook_stp_pc:#x}, setfp={commit_hook_setfp_pc:#x}, bl={min(commit_hook_bl_cont_pcs):#x}'
    )

    return code, bss_sz, syms


def patch_appfw(code: bytes, bss_sz: int, syms: dict[str, int], raw: bytes, chain: dict, output_ap: Path) -> dict:
    from elftools.elf.elffile import ELFFile

    t = chain['targets']
    ef = ELFFile(io.BytesIO(raw))
    assert ef.header['e_phoff'] == 0x5f60000 and ef.header['e_phnum'] == 28
    phoff = ef.header['e_phoff']
    assert not any(raw[phoff + 28 * 56:phoff + 30 * 56]), 'PHDR slots 28..29 not zero'
    assert RX_OFF >= len(raw) and len(code) <= RX_MAX and bss_sz <= RW_MAX

    loads = [(s.header['p_offset'], s.header['p_vaddr'], s.header['p_filesz'])
             for s in ef.iter_segments() if s.header['p_type'] == 'PT_LOAD']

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
    ph = struct.Struct('<IIQQQQQQ')
    out[phoff + 28 * 56:phoff + 29 * 56] = ph.pack(1, 5, RX_OFF, RX_VA, RX_VA, len(code), len(code), 0x10000)
    out[phoff + 29 * 56:phoff + 30 * 56] = ph.pack(1, 6, RW_OFF, RW_VA, RW_VA, 4, bss_sz, 0x10000)
    struct.pack_into('<H', out, 56, 30)
    assert ef.get_segment(0)['p_type'] == 'PT_PHDR'
    struct.pack_into('<QQ', out, phoff + 32, 30 * 56, 30 * 56)

    # 1. Setup > USB (Group 0x3d @ 0x510c5a8): count 6 -> 9 (all 7 visible rows fit on 1 page 59/61!)
    #    [5] @ 0x510c630: {0x462, 0, 0x592c518} -> {0x45d, 0x594e548, 0} (USB硬盘外录)
    #    [6] @ 0x510c648: {0, 0, 0}             -> {0x45c, 0x596b110, 0} (USB硬盘接管插槽)
    #    [7] @ 0x510c660: {0, 0, 0}             -> {0x45b, 0x596b050, 0} (USB硬盘名称, read-only)
    #    [8] @ 0x510c678: {0, 0, 0}             -> {0x45e, 0x5960400, 0} (USB连接速率, read-only)
    assert getva(0x510c5b0, 8) == struct.pack('<Q', 6)
    assert getva(0x510c630, 24) == struct.pack('<3Q', 0x462, 0, 0x592c518)
    assert getva(0x510c648, 72) == bytes(72)
    putva(0x510c5b0, struct.pack('<Q', 9))
    putva(0x510c630, struct.pack('<3Q', 0x45d, 0x594e548, 0))
    putva(0x510c648, struct.pack('<3Q', 0x45c, 0x596b110, 0))
    putva(0x510c660, struct.pack('<3Q', 0x45b, 0x596b050, 0))
    putva(0x510c678, struct.pack('<3Q', 0x45e, 0x5960400, 0))
    # Clear dead submenu 0x592c518 cnt (4 -> 0) and slots whose RELAs moved to 0x510c650, 0x510c668 & 0x510c680
    assert getva(0x592c57c, 4) == struct.pack('<I', 4), (
        f'Dormant MID 0x462 submenu cnt @ 0x592c57c mismatch: {getva(0x592c57c, 4).hex()}'
    )
    putva(0x592c57c, struct.pack('<I', 0))
    putva(0x592c590, struct.pack('<Q', 0))
    putva(0x592c5a0, struct.pack('<Q', 0))
    putva(0x592c5c0, struct.pack('<Q', 0))

    # 2a. MID 0x45d Leaf @ 0x594e548 (USB硬盘外录): title, help, col19 enable
    assert getva(0x594e548, 4) == struct.pack('<I', 0x02008e42)
    assert getva(0x594e554, 4) == struct.pack('<I', 0x02008e38)
    assert getva(0x594e59a, 2) == b'\x00\x00'
    putva(0x594e548, struct.pack('<I', 0x0204e8a5))
    putva(0x594e554, struct.pack('<I', 0x0204e8a6))
    putva(0x594e59a, b'\x01\x00')

    # MID 0x45d Options in-place @ 0x404a470 (0xd6b -> raw 1 "开", 0xd6c -> raw 0 "关")
    for opt_va, exp_alias, exp_raw, new_raw, new_t, new_h in (
        (0x404a470, 0xd6b, 0, 1, 0x0204e8a7, 0x0204e8a8),
        (0x404a4f0, 0xd6c, 1, 0, 0x0204e8a9, 0x0204e8aa),
    ):
        assert getva(opt_va, 4) == struct.pack('<I', exp_alias)
        assert getva(opt_va + 0x34, 4) == struct.pack('<I', exp_raw)
        assert getva(opt_va + 0x6a, 2) == b'\x00\x00'
        putva(opt_va + 0x08, struct.pack('<I', new_t))
        putva(opt_va + 0x10, struct.pack('<I', new_h))
        putva(opt_va + 0x34, struct.pack('<I', new_raw))
        putva(opt_va + 0x6a, b'\x01\x00')
        putva(opt_va + 0x74, struct.pack('<I', 0x00121086))  # never disabled

    # 2b. MID 0x45c Leaf @ 0x596b110 (USB硬盘接管插槽): title, help, col19 enable, opt_cnt 6 -> 2
    assert getva(0x596b110, 4) == struct.pack('<I', 0x02008e40)
    assert getva(0x596b11c, 4) == struct.pack('<I', 0x02008f22)
    assert getva(0x596b162, 2) == b'\x00\x00'
    assert getva(0x596b164, 4) == struct.pack('<I', 6)
    putva(0x596b110, struct.pack('<I', 0x0204e8b3))
    putva(0x596b11c, struct.pack('<I', 0x0204e8b4))
    putva(0x596b162, b'\x01\x00')
    putva(0x596b164, struct.pack('<I', 2))
    # Patch first 2 options @ 0x405faf0 (0xd65 -> raw 0 "插槽1", 0xd66 -> raw 1 "插槽2")
    for idx, (exp_alias, new_t, new_h) in enumerate((
        (0xd65, 0x0204e8b5, 0x0204e8b6),
        (0xd66, 0x0204e8b7, 0x0204e8b8),
    )):
        opt_va = 0x405faf0 + idx * 0x80
        assert getva(opt_va, 4) == struct.pack('<I', exp_alias)
        assert getva(opt_va + 0x34, 4) == struct.pack('<I', idx)
        assert getva(opt_va + 0x6a, 2) == b'\x00\x00'
        putva(opt_va + 0x08, struct.pack('<I', new_t))
        putva(opt_va + 0x10, struct.pack('<I', new_h))
        putva(opt_va + 0x6a, b'\x01\x00')
        putva(opt_va + 0x74, struct.pack('<I', 0x00121086))  # never disabled

    # 2c. MID 0x45b Leaf @ 0x596b050 (USB硬盘名称, read-only): title, help, screen_id 0x2ed -> 0x4cf
    #     (non-clickable in scr7001_1003/1004), col19 enable, opt_cnt 6 -> 4 (live text via 0x1c07fd0)
    assert getva(0x596b050, 4) == struct.pack('<I', 0x02008e3f)
    assert getva(0x596b05c, 4) == struct.pack('<I', 0x02008f2a)
    assert getva(0x596b070, 4) == struct.pack('<I', 0x02ed)
    assert getva(0x596b0a2, 2) == b'\x00\x00'
    assert getva(0x596b0a4, 4) == struct.pack('<I', 6)
    putva(0x596b050, struct.pack('<I', 0x0204e8ac))
    putva(0x596b05c, struct.pack('<I', 0x0204e8ad))
    putva(0x596b070, struct.pack('<I', 0x04cf))  # NO sub-screen -> silent non-clickable in scr7001_1003!
    putva(0x596b0a2, b'\x01\x00')
    putva(0x596b0a4, struct.pack('<I', 4))
    for idx, (exp_alias, new_t) in enumerate((
        (0xd5f, 0x0204e8bc),  # "-"
        (0xd60, 0x0204e8b0),  # "已连接" (overridden by live SSD model via 0x1c07fd0)
        (0xd61, 0x0204e8b1),  # "连接中"
        (0xd62, 0x0204e8b2),  # "已弹出"
    )):
        opt_va = 0x405f7f0 + idx * 0x80
        assert getva(opt_va, 4) == struct.pack('<I', exp_alias)
        assert getva(opt_va + 0x34, 4) == struct.pack('<I', idx)
        assert getva(opt_va + 0x6a, 2) == b'\x00\x00'
        putva(opt_va + 0x08, struct.pack('<I', new_t))
        putva(opt_va + 0x10, struct.pack('<I', 0x0204e8ad))
        putva(opt_va + 0x6a, b'\x01\x00')
        putva(opt_va + 0x74, struct.pack('<I', 0x00121086))  # never disabled

    # 2d. MID 0x45e Leaf @ 0x5960400 (USB连接速率, read-only): title, help, screen_id 0x2ed -> 0x4cf
    #     (non-clickable in scr7001_1003/1004), col19 enable, opt_cnt 5 -> 4 (live speed via 0x1c07fd0).
    #     CRITICAL: Stock 0x5960458 shared option array 0x3ff9070 with MID 0x461 (USB电源供给
    #     @ 0x5907770)! Leave 0x3ff9070 100% untouched stock so USB电源供给 retains "开"/"关", and
    #     repoint existing RELA 0x5960458 -> 0x405fbf0 (unused 0x45c[2..5], aliases 0xd67..0xd6a).
    assert getva(0x5960400, 4) == struct.pack('<I', 0x02008c6d)
    assert getva(0x596040c, 4) == struct.pack('<I', 0x02008c6e)
    assert getva(0x5960420, 4) == struct.pack('<I', 0x02ed)
    assert getva(0x5960452, 2) == b'\x00\x00'
    assert getva(0x5960454, 4) == struct.pack('<I', 5)
    assert getva(0x5960458, 8) == struct.pack('<Q', 0x3ff9070)
    assert getva(0x59077c8, 8) == struct.pack('<Q', 0x3ff9070)  # MID 0x461 untouched!
    assert getva(0x3ff9078, 4) == struct.pack('<I', 0x0200a024)  # MID 0x461 "开" untouched!
    putva(0x5960400, struct.pack('<I', 0x0204e8b9))
    putva(0x596040c, struct.pack('<I', 0x0204e8ba))
    putva(0x5960420, struct.pack('<I', 0x04cf))  # NO sub-screen -> silent non-clickable in scr7001_1003!
    putva(0x5960452, b'\x01\x00')
    putva(0x5960454, struct.pack('<I', 4))
    for idx, (exp_alias, exp_raw, new_t) in enumerate((
        (0xd67, 2, 0x0204e8bc),  # "-"
        (0xd68, 3, 0x0204e8bd),  # "10 Gbps"
        (0xd69, 4, 0x0204e8be),  # "5 Gbps"
        (0xd6a, 5, 0x0204e8bf),  # "480 Mbps"
    )):
        opt_va = 0x405fbf0 + idx * 0x80
        assert getva(opt_va, 4) == struct.pack('<I', exp_alias)
        assert getva(opt_va + 0x34, 4) == struct.pack('<I', exp_raw)
        assert getva(opt_va + 0x6a, 2) == b'\x00\x00'
        putva(opt_va + 0x08, struct.pack('<I', new_t))
        putva(opt_va + 0x10, struct.pack('<I', 0x0204e8ba))
        putva(opt_va + 0x34, struct.pack('<I', idx))
        putva(opt_va + 0x6a, b'\x01\x00')
        putva(opt_va + 0x74, struct.pack('<I', 0x00121086))  # never disabled

    # 2e. Setup > Display Option (Group 0x3a): Waveform V2 (MID 0x0443, apid 0x081b) &
    #     Histogram Level Overlay (MID 0x0446, apid 0x081d, swapped with dormant MID 0x0444
    #     in Group 0x3a[12] right below 波形图显示). Native UXC IDs 0x0204e8c0..0x0204e8c7.
    #     Ported from Hearts-Ace/sony-a7r5-custom-firmware for A7M4.
    assert getva(0x059147f8, 4) == struct.pack('<I', 0x0204e599)
    assert getva(0x05914804, 4) == struct.pack('<I', 0x0204e59a)
    assert getva(0x0591484a, 2) == b'\x00\x00'
    assert getva(0x05914888, 1) == b'\x00'
    putva(0x059147f8, struct.pack('<I', 0x0204e8c0))  # 波形图显示 title
    putva(0x05914804, struct.pack('<I', 0x0204e8c1))  # 波形图显示 help
    putva(0x0591484a, b'\x01\x00')                    # desc_0443 col19 enable
    putva(0x05914888, b'\x01')                        # desc_0443 direct_set = 1
    for opt_va, exp_t, exp_h, exp_raw, new_h in (
        (0x03feea70, 0x0200a024, 0x0204e59b, 0, 0x0204e8c2),  # On (val=0)
        (0x03feeaf0, 0x0200a00f, 0x0204e59c, 1, 0x0204e8c3),  # Off (val=1)
    ):
        assert getva(opt_va + 0x08, 4) == struct.pack('<I', exp_t)
        assert getva(opt_va + 0x10, 4) == struct.pack('<I', exp_h)
        assert getva(opt_va + 0x34, 4) == struct.pack('<I', exp_raw)
        assert getva(opt_va + 0x6a, 2) == b'\x00\x00'
        putva(opt_va + 0x10, struct.pack('<I', new_h))
        putva(opt_va + 0x6a, b'\x01\x00')

    # Swap Group 0x3a[12] (0x0444 @ 0x0592ff70) <-> Group 0x3b[1] (0x0446 @ 0x059489f8) + TableA/TableB group maps
    # Note: 0x03eb07a0..0x03ebb658 is std::map<opt_id, owner_mid> (NOT RevPg) and MUST stay 100% stock.
    assert getva(0x0510be38, 16) == struct.pack('<QQ', 0x0444, 0x0592ff70)
    assert getva(0x0510c010, 16) == struct.pack('<QQ', 0x0446, 0x059489f8)
    assert getva(0x08fbca20, 8) == struct.pack('<II', 0x444, 0x3a)
    assert getva(0x08fbca30, 8) == struct.pack('<II', 0x446, 0x3b)
    assert getva(0x03ebd87c, 4) == struct.pack('<I', 0x3a)
    assert getva(0x03ebd88c, 4) == struct.pack('<I', 0x3b)
    putva(0x0510be38, struct.pack('<I', 0x0446))      # ptr @ 0x0510be40 updated via rela_const_updates
    putva(0x0510c010, struct.pack('<I', 0x0444))      # ptr @ 0x0510c018 updated via rela_const_updates
    putva(0x08fbca24, struct.pack('<I', 0x3b))        # live TableA[0x444].group -> 0x3b
    putva(0x08fbca34, struct.pack('<I', 0x3a))        # live TableA[0x446].group -> 0x3a
    putva(0x03ebd87c, struct.pack('<I', 0x3b))        # TableB[0x444].group -> 0x3b
    putva(0x03ebd88c, struct.pack('<I', 0x3a))        # TableB[0x446].group -> 0x3a

    # Patch MID 0x0446 (直方图水平线) descriptor & 2 options (On=1, Off=0 so NVRAM default 0 = Off)
    assert getva(0x059489f8, 4) == struct.pack('<I', 0x021c6d92)
    assert getva(0x05948a04, 4) == struct.pack('<I', 0x021c6d7f)
    assert getva(0x05948a24, 8) == struct.pack('<II', 1, 0x10000)
    assert getva(0x05948a4a, 2) == b'\x00\x00'
    assert getva(0x05948a4c, 4) == struct.pack('<I', 9)
    assert getva(0x05948a88, 1) == b'\x01'            # direct_set already 1
    putva(0x059489f8, struct.pack('<I', 0x0204e8c4))  # 直方图水平线 title
    putva(0x05948a04, struct.pack('<I', 0x0204e8c5))  # 直方图水平线 help
    putva(0x05948a24, struct.pack('<II', 0, 0))       # clear still-only mode flags (visible in Still & Movie)
    putva(0x05948a4a, b'\x01\x00')                    # desc_0446 col19 enable
    putva(0x05948a4c, struct.pack('<I', 2))           # row_count 9 -> 2
    for opt_va, exp_t, new_t, exp_h, new_h, exp_raw, new_raw, exp_dis in (
        (0x04037770, 0x021c6213, 0x0200a024, 0x021c6d93, 0x0204e8c6, 0, 1, 0x00120ad8),  # On  (val=1)
        (0x040377f0, 0x021c6211, 0x0200a00f, 0x021c6d81, 0x0204e8c7, 1, 0, 0x00120ad9),  # Off (val=0)
    ):
        assert getva(opt_va + 0x08, 4) == struct.pack('<I', exp_t)
        assert getva(opt_va + 0x10, 4) == struct.pack('<I', exp_h)
        assert getva(opt_va + 0x34, 4) == struct.pack('<I', exp_raw)
        assert getva(opt_va + 0x6a, 2) == b'\x00\x00'
        assert getva(opt_va + 0x74, 4) == struct.pack('<I', exp_dis)
        putva(opt_va + 0x08, struct.pack('<I', new_t))
        putva(opt_va + 0x10, struct.pack('<I', new_h))
        putva(opt_va + 0x34, struct.pack('<I', new_raw))
        putva(opt_va + 0x6a, b'\x01\x00')
        putva(opt_va + 0x74, struct.pack('<I', 0x00121086))  # never disabled under HDMI/Wi-Fi/USB SSD/USB-PD
    # Disable HAITA master_rules[0x0d03] power-save islands (count 15 -> 0) so Movie Recording,
    # HDMI, Wi-Fi, USB SSD Host, and USB-PD never force APID 0x081d .act = 0 (keep .act == .set)!
    assert getva(0x0515bde8, 4) == struct.pack('<I', 15), (
        f'HAITA master_rules[0xd03].count mismatch @ 0x0515bde8: {getva(0x0515bde8, 4).hex()}'
    )
    putva(0x0515bde8, struct.pack('<I', 0))

    # 2e-bis. Method 20 layout presets: Waveform Position / Size / Smoothing (MID 0x043f / 0x043d / 0x0442)
    wfm2_layout_slot_relas = patch_wfm2_layout_menu(getva, putva)

    # 2f. Method 22: Shooting > Drive Mode (Group 0x05 @ 0x050fce18[4]) — 高速连拍 (MID 0x0123 @ 0x0592a4f8)
    #     Still-only (b28=1/b29=0), exclusive option array 0x04019c70 (opt_cnt 7 -> 2: 0x3f1=raw 1 开, 0x3f2=raw 0 关).
    #     ZERO group-array edits, ZERO RELA moves, ZERO rev-map edits!
    hsb_data_patches = (
        (0x0592a4f8, 'a2641c02', 'c8e80402'),  # leaf+0x00 title_sid -> 0x0204e8c8 (高速连拍)
        (0x0592a504, 'a3641c02', 'c9e80402'),  # leaf+0x0c help_sid  -> 0x0204e8c9
        (0x0592a54a, '0000',     '0100'),      # leaf+0x52 col19: 0 -> 1
        (0x0592a54c, '07000000', '02000000'),  # leaf+0x54 opt_cnt: 7 -> 2
        (0x04019c78, '37a90002', '24a00002'),  # opt[0] (0x3f1) title -> stock 0x0200a024 (开)
        (0x04019c80, 'eee70402', 'cae80402'),  # opt[0] (0x3f1) help  -> 0x0204e8ca
        (0x04019ca4, '00000000', '01000000'),  # opt[0] (0x3f1) raw   -> 1 (HSB_MODE_HIGH_SPEED)
        (0x04019cda, '0000',     '0100'),      # opt[0] (0x3f1) col19 -> 1
        (0x04019ce4, '93031200', '86101200'),  # opt[0] (0x3f1) dis_id -> 0x00121086 (never disabled)
        (0x04019cf8, '81a90002', '0fa00002'),  # opt[1] (0x3f2) title -> stock 0x0200a00f (关)
        (0x04019d00, 'f3e70402', 'cbe80402'),  # opt[1] (0x3f2) help  -> 0x0204e8cb
        (0x04019d24, '01000000', '00000000'),  # opt[1] (0x3f2) raw   -> 0 (HSB_MODE_OFF, default)
        (0x04019d5a, '0000',     '0100'),      # opt[1] (0x3f2) col19 -> 1
        (0x04019d64, '94031200', '86101200'),  # opt[1] (0x3f2) dis_id -> 0x00121086 (never disabled)
    )
    for va, old_hex, new_hex in hsb_data_patches:
        old_b = bytes.fromhex(old_hex)
        assert getva(va, len(old_b)) == old_b, f'HSB patch @ {va:#x}: {getva(va, len(old_b)).hex()} != {old_hex}'
        putva(va, bytes.fromhex(new_hex))

    # 2g. Method 23: Shooting > Image Quality/Rec (Group 0x00 @ 0x050fbfb8, cnt=29)
    #     Contiguous 4-Row Independent Movie-Only RAW Menu right below `慢和快设置` (MID 75) with ZERO added RELAs!
    #     CRITICAL (in_MenuDB_ctor=False slot rule):
    #       MID 28 (0x01c) & MID 29 (0x01d) are registered in Sony cold-boot MenuDB_ctor (0x01731f40 -> 0x05a149f8)
    #       and MUST remain 100% untouched stock dormant (col19=0)! Instead we activate two audited clean dormant
    #       leaves with in_MenuDB_ctor == False (just like live-proven MID 154, MID 72, MID 0x123, MID 0x45b..0x45e):
    #       [12] MID 154 (0x09a @ 0x5929cb8, opts 0x402c870 IN-PLACE): RAW视频      (关 / 开, 2 opts, 0x241/0x242)
    #       [13] MID  32 (0x020 @ 0x59145b8, opts 0x3febe70 IN-PLACE): RAW视频分辨率 (2.3K 16:9 / 3.5K OG 3:2, 2 opts, 0x7a..0x7b; expanded to 6 resolutions via og_cdng_res_rows[6])
    #       [14] MID  30 (0x01e @ 0x590a898, opts 0x3fdccf0 IN-PLACE): RAW视频帧率   (24p/25p/30p/50p/60p, NTSC/PAL filtered, 5 opts, 0x71..0x75)
    #       [15] MID  72 (0x048 @ 0x5911228, opts 0x3fe6df0 IN-PLACE): RAW压缩比     (无压缩 (DNG) / RDC6压缩 (SRAW), 2 active opts 0x127 & 0x129; opt[1] 0x128 stock hidden col19=0)
    assert getva(0x050fbfb8, 16) == struct.pack('<IIQ', 0, 0x0200606e, 29)
    p0_old_rows = [
        (28,  0x590e988, 0),
        (29,  0x590aa18, 0),
        (30,  0x590a898, 0),
        (31,  0x5914738, 0),
        (32,  0x59145b8, 0),
        (33,  0x5936990, 0),
        (34,  0x594df48, 0),
        (35,  0,         0x5937460),
        (72,  0x5911228, 0),
        (73,  0x5936c90, 0),
        (74,  0x5921068, 0),
        (75,  0,         0x5940218),
        (117, 0,         0x590f408),
        (120, 0,         0x595c8a0),
        (154, 0x5929cb8, 0),
    ]
    p0_new_rows = [
        (28,  0x590e988, 0),  # kept 100% stock dormant (in_MenuDB_ctor=True)
        (29,  0x590aa18, 0),  # kept 100% stock dormant (in_MenuDB_ctor=True)
        (31,  0x5914738, 0),
        (33,  0x5936990, 0),
        (34,  0x594df48, 0),
        (35,  0,         0x5937460),
        (73,  0x5936c90, 0),
        (74,  0x5921068, 0),
        (75,  0,         0x5940218),
        (154, 0x5929cb8, 0),  # [12] RAW视频
        (32,  0x59145b8, 0),  # [13] RAW视频分辨率
        (30,  0x590a898, 0),  # [14] RAW视频帧率
        (72,  0x5911228, 0),  # [15] RAW压缩比
        (117, 0,         0x590f408),
        (120, 0,         0x595c8a0),
    ]
    assert sorted(p0_old_rows) == sorted(p0_new_rows)
    p0_base = 0x050fbfc8 + 3 * 24  # 0x050fc010 = Group 0 slot [3]
    assert getva(p0_base, 15 * 24) == b''.join(struct.pack('<3Q', *r) for r in p0_old_rows)
    putva(p0_base, b''.join(struct.pack('<3Q', *r) for r in p0_new_rows))
    p0_old_pos = {m: (p0_base + idx * 24 + (8 if lp else 16), lp or sp) for idx, (m, lp, sp) in enumerate(p0_old_rows)}
    p0_new_pos = {m: (p0_base + idx * 24 + (8 if lp else 16), lp or sp) for idx, (m, lp, sp) in enumerate(p0_new_rows)}
    p0_cdng_rela_moves: dict[int, tuple[int, int, int]] = {}
    for m in p0_old_pos:
        old_off, ptr_va = p0_old_pos[m]
        new_off, ptr_va2 = p0_new_pos[m]
        assert ptr_va == ptr_va2
        p0_cdng_rela_moves[old_off] = (ptr_va, new_off, ptr_va)
    assert len(p0_cdng_rela_moves) == 15 and len({v[1] for v in p0_cdng_rela_moves.values()}) == 15

    # Row 1: MID 154 (0x09a @ 0x5929cb8) — RAW视频 (关 / 开, 2 opts in-place @ 0x402c870)
    assert getva(0x05929ce0, 4) == struct.pack('<I', 0x00010100)
    assert getva(0x05929d0c, 12) == struct.pack('<IQ', 3, 0x0402c870)
    # Row 2: MID 32 (0x020 @ 0x59145b8) — RAW视频分辨率 (6 opts via og_cdng_res_rows[6], in_MenuDB_ctor=False)
    #   CRITICAL: Stock 0x3febe70..0x3fec070 holds ONLY 4 slots; 0x3fec070 is ACTIVE MID 181 (alias 0x289, prm 0x5af)!
    assert getva(0x0591460c, 12) == struct.pack('<IQ', 4, 0x03febe70)
    assert getva(0x03fec070, 4) == struct.pack('<I', 0x289), 'MID 181 boundary guard before patch'
    assert getva(0x03fec034, 38) == bytes(38), 'MID 32 opt[3] mvis[0..18] expected zero'
    # Row 3: MID 30 (0x01e @ 0x590a898) — RAW视频帧率 (5 of 5 opts in-place @ 0x3fdccf0, in_MenuDB_ctor=False)
    assert getva(0x0590a8ec, 12) == struct.pack('<IQ', 5, 0x03fdccf0)
    # Row 4: MID 72 (0x048 @ 0x5911228) — RAW压缩比 (keep native 3 opts in-place @ 0x3fe6df0)
    assert getva(0x05911250, 4) == struct.pack('<I', 0x00010100)
    assert getva(0x0591127c, 12) == struct.pack('<IQ', 3, 0x03fe6df0)

    cdng_data_patches = (
        # --- Row 1: MID 154 (0x09a) RAW视频 ---
        (0x05929cb8, '1e6e1c02', 'd0e80402'),  # leaf title -> 0x0204e8d0 (RAW视频)
        (0x05929cc4, 'e76d1c02', 'd1e80402'),  # leaf help  -> 0x0204e8d1
        (0x05929cd8, 'd4000000', 'ed020000'),  # leaf screen_id 0xd4 -> 0x2ed
        (0x05929cdc, 'd4000000', 'cf040000'),  # leaf aux_screen_id 0xd4 -> 0x4cf
        (0x05929d0a, '0000',     '0100'),      # leaf col19: 0 -> 1
        (0x05929d0c, '03000000', '02000000'),  # leaf opt_cnt: 3 -> 2 (关 / 开)
        (0x05929d18, '574b0002', 'ffffffff'),  # leaf icon -> none
        (0x0402c878, '24a00002', 'd2e80402'),  # opt[0] (0x241, raw 0) title -> 0x0204e8d2 (关)
        (0x0402c880, 'e26d1c02', 'd3e80402'),  # opt[0] help -> 0x0204e8d3
        (0x0402c890, '584b0002594b0002', 'ffffffffffffffff'),  # opt[0] clear icons
        (0x0402c8da, '0000',     '0100'),      # opt[0] col19 -> 1
        (0x0402c8e4, '0b021200', '86101200'),  # opt[0] dis_id -> never disabled
        (0x0402c8f8, '0fa00002', 'd4e80402'),  # opt[1] (0x242, raw 1) title -> 0x0204e8d4 (开)
        (0x0402c900, 'e96d1c02', 'd5e80402'),  # opt[1] help -> 0x0204e8d5
        (0x0402c910, '554b0002564b0002', 'ffffffffffffffff'),  # opt[1] clear icons
        (0x0402c95a, '0000',     '0100'),      # opt[1] col19 -> 1
        (0x0402c964, '0c021200', '86101200'),  # opt[1] dis_id -> never disabled

        # --- Row 2: MID 32 (0x020 @ 0x059145b8) RAW视频分辨率 (in_MenuDB_ctor=False, vis_fn RELA 0x5914628 -> 0x1c9efbc) ---
        # Zero PRM/APID collision with active Still leaf 0x0592ee30 (0x051e):
        #   - BOTH leaf+0x64 AND ALL opt[0..3]+0x38 prm: 0x051e -> 0x0550 (dormant-only PRM with 0 active leaves)
        #   - leaf+0x68 apid: 0x3fcc -> 0x4e21 (Sony built-in "no APID" sentinel)
        #   - leaf+0x2c..+0x51 & opt[0..3]+0x44..+0x69: zero legacy other-model mvis[0..18] (A7M4 col19=1 only)
        #   - opt_cnt = 6 via existing RELA 0x5914610 -> og_cdng_res_rows[6][32] (ZERO added RELAs!),
        #     AND stock 0x3febe70..0x3fec070 (opt[0..3]) patched byte-identically to og_cdng_res_rows[0..3]
        #     (NEVER touching >= 0x3fec070 = active MID 181!).
        (0x059145b8, '8fa30002', 'd9e80402'),  # leaf title -> 0x0204e8d9 (RAW视频分辨率)
        (0x059145c4, '4f6c1c02', 'dae80402'),  # leaf help  -> 0x0204e8da
        (0x059145dc, 'd4000000', 'cf040000'),  # aux_screen_id 0xd4 -> 0x4cf (+18/+1c already 0x20000001, +20 already 0x2ed)
        (0x059145e0, '01000100', '00010100'),  # mf28: 0x00010001 (Still) -> 0x00010100 (Movie-only!)
        (0x059145e4, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x0591460a, '0000',     '0100'),      # leaf col19 -> 1
        (0x0591460c, '04000000', '06000000'),  # leaf opt_cnt: 4 -> 6 (via og_cdng_res_rows[6][32])
        (0x05914618, 'e90d0002', 'ffffffff'),  # leaf icon -> none
        (0x0591461c, '1e050000cc3f0000', '50050000214e0000'),  # +64 prm 0x051e->0x0550, +68 apid 0x3fcc->0x4e21
        # opt[0] (0x7a, raw 0): 2.3K 16:9 (ic0c/ic20/ic24 already 0xffffffff, raw already 0)
        (0x03febe78, '03a00002', 'dbe80402'),                  # title
        (0x03febe80, '56e10402', 'dce80402'),                  # help
        (0x03febe8c, '01000000', '00010000'),                  # mf: 0x1 -> 0x100 (Movie-only)
        (0x03febea8, '1e050000', '50050000'),                  # opt+0x38 prm: 0x051e -> 0x0550
        (0x03febeb4, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x03febeda, '0000',     '0100'),                      # col19 -> 1
        (0x03febee4, '20001200', '86101200'),                  # dis_id -> never disabled
        # opt[1] (0x7b, raw 1): 3.5K OG 3:2
        (0x03febef8, '03a00002', 'dde80402'),                  # title
        (0x03febf00, '57e10402', 'dee80402'),                  # help
        (0x03febf0c, '01000000', '00010000'),                  # mf: 0x1 -> 0x100
        (0x03febf28, '1e050000', '50050000'),                  # opt+0x38 prm: 0x051e -> 0x0550
        (0x03febf34, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x03febf5a, '0000',     '0100'),                      # col19 -> 1
        (0x03febf64, '21001200', '86101200'),                  # dis_id -> never disabled
        # opt[2] (0x7c, raw 2): S35 4.6K 16:9 (RDC6 ONLY, dis_id=0x0012fff8)
        (0x03febf78, '03a00002', 'dfe80402'),                  # title -> 0x0204e8df
        (0x03febf80, '58e10402', 'e0e80402'),                  # help  -> 0x0204e8e0
        (0x03febf8c, '01000000', '00010000'),                  # mf: 0x1 -> 0x100
        (0x03febfa8, '1e050000', '50050000'),                  # opt+0x38 prm: 0x051e -> 0x0550
        (0x03febfb4, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x03febfda, '0000',     '0100'),                      # col19 -> 1
        (0x03febfe4, '22001200', 'f8ff1200'),                  # dis_id -> 0x0012fff8 (RDC6 ONLY)
        # opt[3] (0x7d, raw 3): 5.8K 1.2x (RDC6 + PAL 50p ONLY, dis_id=0x0012fff7; prm 0x051e -> 0x0550!)
        (0x03febff8, 'a86c1c02', 'f5e80402'),                  # title -> 0x0204e8f5
        (0x03fec000, '9e6c1c02', 'f6e80402'),                  # help  -> 0x0204e8f6
        (0x03fec00c, '01000000', '00010000'),                  # mf: 0x1 -> 0x100
        (0x03fec028, '1e050000', '50050000'),                  # opt+0x38 prm: 0x051e -> 0x0550
        (0x03fec05a, '0000',     '0100'),                      # col19 -> 1
        (0x03fec064, '23001200', 'f7ff1200'),                  # dis_id -> 0x0012fff7 (RDC6 + PAL 50p ONLY)

        # --- Row 3: MID 30 (0x01e @ 0x0590a898) RAW视频帧率 (in_MenuDB_ctor=False, vis_fn RELA 0x590a908 -> 0x1c9efbc) ---
        # Zero PRM/APID collision with active Still leaf 0x059840f0 (0x051c/0x3fca):
        #   - BOTH leaf+0x64 AND opt[0..4]+0x38 prm: 0x051c -> 0x0551 (dormant-only PRM with 0 active leaves)
        #   - leaf+0x68 apid: 0x3fca -> 0x4e21 (Sony built-in "no APID" sentinel)
        #   - leaf+0x2c..+0x51 & opt[0..4]+0x44..+0x69: zero legacy other-model mvis[0..18]
        #   - opt[1..4] dis_id -> 0x0012fff4..0x0012fff1 so BOTH vtA & vtB gray out unsupported FPS live!
        (0x0590a898, '90a30002', 'e1e80402'),  # leaf title -> 0x0204e8e1 (RAW视频帧率)
        (0x0590a8a4, '506c1c02', 'e2e80402'),  # leaf help  -> 0x0204e8e2
        (0x0590a8bc, 'd4000000', 'cf040000'),  # aux_screen_id 0xd4 -> 0x4cf (+18/+1c already 0x20000001, +20 already 0x2ed)
        (0x0590a8c0, '01000100', '00010100'),  # mf28: 0x00010001 -> 0x00010100 (Movie-only!)
        (0x0590a8c4, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x0590a8ea, '0000',     '0100'),      # leaf col19 -> 1 (opt_cnt already 5)
        (0x0590a8f8, 'd5160002', 'ffffffff'),  # leaf icon -> none
        (0x0590a8fc, '1c050000ca3f0000', '51050000214e0000'),  # +64 prm 0x051c->0x0551, +68 apid 0x3fca->0x4e21
        # opt[0] (0x71): 24p (raw 1, vis 0x2e2 NTSC, opt+0x38 prm -> 0x0551)
        (0x03fdccf8, '28a400026d0a0002', 'e3e80402ffffffff'),
        (0x03fdcd00, '0a800002', 'e4e80402'),
        (0x03fdcd0c, '01000000', '00010000'),
        (0x03fdcd10, '3f05000286090002', 'ffffffffffffffff'),
        (0x03fdcd20, '00000000000000001c050000', 'e20200000100000051050000'),  # vis=0x2e2, raw=1, prm=0x0551
        (0x03fdcd34, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x03fdcd5a, '0000',     '0100'),
        (0x03fdcd64, '17001200', '86101200'),
        # opt[1] (0x72): 25p (raw 2, vis 0x2de PAL, opt+0x38 prm -> 0x0551, dis 0x0012fff4)
        (0x03fdcd78, '15a000026e0a0002', 'e5e80402ffffffff'),
        (0x03fdcd80, '0b800002', 'e6e80402'),
        (0x03fdcd8c, '01000000', '00010000'),
        (0x03fdcd90, '3d05000282090002', 'ffffffffffffffff'),
        (0x03fdcda0, '00000000010000001c050000', 'de0200000200000051050000'),  # vis=0x2de, raw=2, prm=0x0551
        (0x03fdcdb4, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x03fdcdda, '0000',     '0100'),
        (0x03fdcde4, '18001200', 'f4ff1200'),
        # opt[2] (0x73): 30p (raw 3, vis 0x2e2 NTSC, opt+0x38 prm -> 0x0551, dis 0x0012fff3)
        (0x03fdcdf8, '5ca200026f0a0002', 'e7e80402ffffffff'),
        (0x03fdce00, '0c800002', 'e8e80402'),
        (0x03fdce0c, '01000000', '00010000'),
        (0x03fdce10, '3e05000285090002', 'ffffffffffffffff'),
        (0x03fdce20, '00000000020000001c050000', 'e20200000300000051050000'),  # vis=0x2e2, raw=3, prm=0x0551
        (0x03fdce34, '0000000001000000000001000000000001000100010000000000010001000000000000000000', '00' * 38),
        (0x03fdce5a, '0000',     '0100'),
        (0x03fdce64, '19001200', 'f3ff1200'),
        # opt[3] (0x74): 50p (raw 4, vis 0x2de PAL, opt+0x38 prm -> 0x0551, dis 0x0012fff2)
        (0x03fdce78, '26a40002bc260002', 'e9e80402ffffffff'),
        (0x03fdce80, '516c1c02', 'eae80402'),
        (0x03fdce8c, '01000000', '00010000'),
        (0x03fdce90, 'bd260002be260002', 'ffffffffffffffff'),
        (0x03fdcea0, '00000000030000001c050000', 'de0200000400000051050000'),  # vis=0x2de, raw=4, prm=0x0551
        (0x03fdceb4, '0000000001000000000001000000000001000100010000000000010000000000000000000000', '00' * 38),
        (0x03fdceda, '0000',     '0100'),
        (0x03fdcee4, '1a001200', 'f2ff1200'),
        # opt[4] (0x75): 60p (raw 5, vis 0x2e2 NTSC, opt+0x38 prm -> 0x0551, dis 0x0012fff1; ic0c/ic20/ic24 already 0xffffffff)
        (0x03fdcef8, 'd7a00002', 'ebe80402'),
        (0x03fdcf00, 'd7a00002', 'ece80402'),
        (0x03fdcf0c, '01000000', '00010000'),
        (0x03fdcf20, '14000000040000001c050000', 'e20200000500000051050000'),  # vis=0x2e2, raw=5, prm=0x0551
        (0x03fdcf34, '0000000001000000000001000000000001000100010000000000010000000000000000000000', '00' * 38),
        (0x03fdcf5a, '0000',     '0100'),
        (0x03fdcf64, '1b001200', 'f1ff1200'),

        # --- Row 4: MID 72 (0x048) RAW压缩比 (2-mode — opt[0] Uncomp DNG + opt[2] RDC6 SRAW; opt[1] HW LLC kept stock hidden col19=0!) ---
        (0x05911228, '58a20002', 'ede80402'),  # leaf title -> 0x0204e8ed (RAW压缩比)
        (0x05911234, '58a20002', 'eee80402'),  # leaf help  -> 0x0204e8ee
        (0x0591127a, '0000',     '0100'),      # leaf col19 -> 1 (opt_cnt stays stock 3; opt[1] stays stock col19=0!)
        # opt[0] (0x127, raw 0): 无压缩 (DNG)
        (0x03fe6df8, '62a80002', 'efe80402'),
        (0x03fe6e00, '58a20002', 'f0e80402'),
        (0x03fe6e5a, '0000',     '0100'),
        (0x03fe6e64, 'f1001200', '86101200'),
        # opt[1] (0x128, raw 1): intentionally UNPATCHED (stock col19=0 -> hidden from MenuDB!)
        # opt[2] (0x129, raw 2): RDC6压缩 (SRAW) (native 3rd slot @ 0x3fe6ef0: alias=0x129, raw=2, mf=0x100, prm=0x552)
        (0x03fe6ef8, '26a90002', 'f3e80402'),
        (0x03fe6f00, '58a20002', 'f4e80402'),
        (0x03fe6f5a, '0000',     '0100'),
        (0x03fe6f64, 'f3001200', '86101200'),
    )
    for va, old_hex, new_hex in cdng_data_patches:
        old_b = bytes.fromhex(old_hex)
        assert getva(va, len(old_b)) == old_b, f'CDNG patch @ {va:#x}: {getva(va, len(old_b)).hex()} != {old_hex}'
        putva(va, bytes.fromhex(new_hex))
    # Post-patch safety guards: active MID 181 @ 0x3fec070 untouched AND opt[0..3] byte-identical to og_cdng_res_rows[0..3]!
    assert getva(0x03fec070, 4) == struct.pack('<I', 0x289), 'MID 181 @ 0x3fec070 corrupted!'
    assert getva(0x03febe70, 512) == getva(t['og_cdng_res_rows'], 512), (
        'MID 32 stock 0x3febe70..0x3fec070 diverged from PH[26] og_cdng_res_rows[0..3]!'
    )

    # MID 32 RAW视频分辨率 value-text fix (prevent showing stock "L: 33M"):
    #   MenuDB::vt+0x560 (0x1c06970, is_still_image_size_option) tests owner_pub_id against
    #   bitmask 0x1_8618_6000 (bits 13, 14, 19, 20, 25, 26, 31, 32). Active Still JPEG/HEIF
    #   Image Size uses ONLY MIDs 13/14/19/20/25/26, while MID 32 is exclusively our Movie
    #   RAW视频分辨率 (1-to-1 pub_id 32 in 0x3ed5c28/0x3ed8dd0). Clearing bit 32 via a single
    #   NOP at 0x01c0699c (movk x1, #1, lsl #32 -> nop) makes vt+0x80 (0x1c10cd4, used by BOTH
    #   main-menu right-side value text 0x1c07fd0 AND sub-menu option list 0x1c03b40) and all
    #   3 option icon getters (0x1c10aa8/b34/c34) read MID 32's native localized UXC titles
    #   (2.3K 16:9 / 3.5K OG 3:2) & 0xffffffff icons, leaving Still L: 33M 100% untouched!
    assert getva(0x01c0699c, 4) == bytes.fromhex('2100c0f2'), (
        f'MID 32 vt+0x560 patch mismatch @ 0x1c0699c: {getva(0x01c0699c, 4).hex()} != 2100c0f2'
    )
    putva(0x01c0699c, bytes.fromhex('1f2003d5'))  # movk x1, #1, lsl #32 -> nop

    # 2h. Method 25: ColorGamut_0x9d (0x58ff008, PRMID 1439) opt_cnt 3 -> 8 (via PH[28] log_profile_gamut_rows[8][32])
    assert getva(0x058ff05a, 2) == b'\x01\x00', 'ColorGamut_0x9d col19 must already be enabled'
    assert getva(0x058ff05c, 12) == struct.pack('<IQ', 3, 0x04032af0), 'ColorGamut_0x9d opt_cnt/opt_ptr mismatch'
    putva(0x058ff05c, struct.pack('<I', 8))
    lp_rows_off = syms['log_profile_gamut_rows'] - RX_VA
    assert getva(0x04032af0, 256) == code[lp_rows_off:lp_rows_off + 256], (
        'log_profile_gamut_rows[0..1] diverged from patched stock ColorGamut_opt[0..1]!'
    )
    assert getva(0x04032bf0, 128) == code[lp_rows_off + 896:lp_rows_off + 1024], (
        'log_profile_gamut_rows[7] diverged from patched stock ColorGamut_opt[2]!'
    )

    # 2i. Method 26: Double Exposure leaf/option setup (MID 499 / 0x1f3)
    #     MID 499 (0x1f3 @ 0x05910f28, pub_id 0x01e7 blocked in RemotePresenter 0x024506b8!).
    #     Dormant Picture Effect leaf with exclusive 8-row option array @ 0x03fe6670 (opt_cnt 8 -> 5),
    #     mvis[0..18] already 38 zero bytes, apid already 0x4e21, vis_fn already 0x1c9efbc,
    #     prm 0x0691 exclusively owned by MID 499 (ZERO active-leaf collisions), ZERO added RELAs!
    #     UXC SIDs: 0x0204e903..0x0204e910.
    assert getva(0x05910f54, 38) == bytes(38), 'MID 499 leaf mvis[0..18] expected zero'
    assert getva(0x05910f8c, 8) == struct.pack('<II', 0x0691, 0x4e21)
    me_dbl_leaf_patches = (
        (0x05910f28, '74830002',         '03e90402'),         # title -> 0x0204e903 (多重曝光)
        (0x05910f34, 'e2e20402',         '0ae90402'),         # help  -> 0x0204e90a
        (0x05910f48, 'd4000000d4000000', 'ed020000d4000000'), # scr=0x2ed, aux_scr=0x0d4 (scr7036_0009)
        (0x05910f50, '01010100',         '01000100'),         # mf28: Still-only
        (0x05910f7a, '0000',             '0100'),             # col19: 0 -> 1
        (0x05910f7c, '08000000',         '05000000'),         # opt_cnt: 8 -> 5
        (0x05910f88, 'e00d0002',         '7b2f0002'),         # 0x02002f7b stock overlapping-frames 70x60 icon
        (0x05910fb8, '00',               '01'),               # direct_set (+0x90): 0 -> 1 (required by 0x01c18508 when commit==NULL!)
    )
    for va, old_hex, new_hex in me_dbl_leaf_patches:
        old_b = bytes.fromhex(old_hex)
        assert getva(va, len(old_b)) == old_b, f'ME_DBL leaf patch @ {va:#x}: {getva(va, len(old_b)).hex()} != {old_hex}'
        putva(va, bytes.fromhex(new_hex))

    # Double Exposure Still-only Fn Menu entry in Group 5 (Drive Mode @ 0x03efcfd0):
    # cnt 7 -> 8, slot [7] @ 0x03efd194: mid = 0x01f3, col19 (+0x3d = 0x03efd1d1) = (1, 0, 0) Still-only;
    # dormant Group 21 (0x03f03294) intentionally left disabled (col19 = 0,0,0).
    assert getva(0x03efcfd0, 4) == struct.pack('<I', 7), 'Fn Group 5 count != 7'
    assert getva(0x03efd194, 0x40) == bytes(0x40), 'Fn Group 5 slot[7] not empty'
    assert getva(0x03f03294, 4) == struct.pack('<I', 0x1f3) and getva(0x03f03294 + 0x3d, 3) == b'\x00\x00\x00'
    putva(0x03efcfd0, struct.pack('<I', 8))
    putva(0x03efd194, struct.pack('<I', 0x1f3))
    putva(0x03efd194 + 0x3d, b'\x01\x00\x00')

    me_dbl_opts = (
        (0, 0x085f, 0x0200a00f, 0x0204e404, 0x00000101, 0x0012076f, 0x00360036, 0x0000004f, 0, 0x0204e904, 0x0204e90b),
        (1, 0x0860, 0x0204e2a9, 0x0200a258, 0x00010101, 0x00120770, 0x00290029, 0x0000002c, 5, 0x0204e905, 0x0204e90c),
        (2, 0x0861, 0x0204e2aa, 0x0204e2d8, 0x00000101, 0x00120771, 0x00360036, 0x0000004f, 0, 0x0204e906, 0x0204e90d),
        (3, 0x0862, 0x02008378, 0x0200a258, 0x00010101, 0x00120772, 0x002a002a, 0x0000002d, 2, 0x0204e907, 0x0204e90e),
        (4, 0x0863, 0x0204e2ad, 0x0204e2db, 0x00000101, 0x00120773, 0x00360036, 0x0000004f, 0, 0x0204e908, 0x0204e90f),
    )
    for raw_val, exp_alias, exp_t, exp_h, exp_mf, exp_dis, exp_f6c, exp_f78, exp_f7c, new_t, new_h in me_dbl_opts:
        ova = 0x03fe6670 + raw_val * 0x80
        assert getva(ova + 0x00, 4) == struct.pack('<I', exp_alias)
        assert getva(ova + 0x08, 4) == struct.pack('<I', exp_t)
        assert getva(ova + 0x10, 4) == struct.pack('<I', exp_h)
        assert getva(ova + 0x1c, 4) == struct.pack('<I', exp_mf)
        assert getva(ova + 0x34, 4) == struct.pack('<I', raw_val)
        assert getva(ova + 0x44, 38) == bytes(38)
        assert getva(ova + 0x6a, 2) == b'\x00\x00'
        assert getva(ova + 0x6c, 4) == struct.pack('<I', exp_f6c)
        assert getva(ova + 0x74, 4) == struct.pack('<I', exp_dis)
        assert getva(ova + 0x78, 8) == struct.pack('<II', exp_f78, exp_f7c)
        putva(ova + 0x08, struct.pack('<I', new_t))
        putva(ova + 0x10, struct.pack('<I', new_h))
        putva(ova + 0x1c, struct.pack('<I', 0x00000001))              # Still-only option
        putva(ova + 0x20, struct.pack('<II', 0xffffffff, 0xffffffff)) # clear old icons
        putva(ova + 0x6a, b'\x01\x00')                                # col19 -> 1
        putva(ova + 0x6c, struct.pack('<I', 0x00360036))              # clear old Picture Effect sub-opt getter/setter
        putva(ova + 0x74, struct.pack('<I', 0x00121086))              # never individually disabled
        putva(ova + 0x78, struct.pack('<II', 0x0000004f, 0))          # clear old Toy Camera / Posterization child list

    # 2j. Relocate Double Exposure MID 499 (0x1f3) from Shooting > Color/Tone
    #     (Group 0x15 @ 0x050ffc28, cnt 9 -> 8) to Shooting > Drive Mode / 拍摄模式
    #     (Group 0x05 @ 0x050fce18, cnt 10 -> 11, slot [10] @ 0x050fcf18) with ZERO new RELAs!
    assert getva(0x050ffc30, 8) == struct.pack('<Q', 9)
    assert getva(0x050ffc80, 24) == struct.pack('<3Q', 0x1f3, 0x05910f28, 0)
    g15_tail = [
        (0x1f4, 0x05914978, 0),
        (0x9b,  0,          0x05958660),
        (0x1f5, 0x059072f0, 0),
        (0x1f6, 0,          0x05928a50),
        (0x1f9, 0x05917608, 0),
    ]
    assert getva(0x050ffc98, 5 * 24) == b''.join(struct.pack('<3Q', *r) for r in g15_tail)
    putva(0x050ffc30, struct.pack('<Q', 8))
    putva(0x050ffc80, b''.join(struct.pack('<3Q', *r) for r in g15_tail))
    putva(0x050ffcf8, bytes(24))

    assert getva(0x050fce20, 8) == struct.pack('<Q', 10)
    assert getva(0x050fcf18, 24) == bytes(24)
    putva(0x050fce20, struct.pack('<Q', 11))
    putva(0x050fcf18, struct.pack('<3Q', 0x1f3, 0x05910f28, 0))
    assert getva(0x08fbb79c, 4) == struct.pack('<I', 0x15)
    assert getva(0x03ebc5f4, 4) == struct.pack('<I', 0x15)
    putva(0x08fbb79c, struct.pack('<I', 0x05))
    putva(0x03ebc5f4, struct.pack('<I', 0x05))

    # 2k. Method 27: 3rd-Party Lens WB Compensation (副厂矫正, MID 169 / 0x0a9 / pub 0x0a8)
    #     Inserted into SUB 0x05925d88 (镜头补偿, cnt 4 -> 5) at [3] right below 失真补偿 (MID 186),
    #     shifting 呼吸补偿 (MID 187) to [4], extracted from dormant SUB 0x0596ee80 (cnt 4 -> 3)
    #     with ZERO new RELAs! Avoids A7M4 R359's occupied MID 0x638 (Custom Shutter Sound).
    assert getva(0x05925dec, 4) == struct.pack('<I', 4)
    assert getva(0x05925e18, 16) == struct.pack('<QQ', 0xba, 0x05951fc8)
    assert getva(0x05925e28, 16) == struct.pack('<QQ', 0xbb, 0x0594dc48)
    assert getva(0x05925e38, 16) == bytes(16)
    putva(0x05925dec, struct.pack('<I', 5))
    putva(0x05925e28, struct.pack('<QQ', 0xa9, 0x0597f270))
    putva(0x05925e38, struct.pack('<QQ', 0xbb, 0x0594dc48))

    assert getva(0x0596eee4, 4) == struct.pack('<I', 4)
    assert getva(0x0596ef10, 16) == struct.pack('<QQ', 0xa9, 0x0597f270)
    assert getva(0x0596ef20, 16) == struct.pack('<QQ', 0xaa, 0x05979f50)
    # Both MID 169 (0xa9, lenswb -> SUB 0x05925d88[3]) and MID 170 (0xaa, LTC -> Group 0x0a[6])
    # are extracted cleanly from dormant SUB 0x0596ee80 (cnt 4 -> 2, zeroing slots [2..3]) with 0 new RELAs!
    putva(0x0596eee4, struct.pack('<I', 2))
    putva(0x0596ef10, bytes(16))
    putva(0x0596ef20, bytes(16))

    # Patch LEAF 0x0597f270 (MID 169): title, help, parent_pub_id -> 0x000000b6 (镜头补偿),
    # mf28 -> 0x00010101 (Still+Movie), col19 -> 1, dir_set (+0x90) -> 1
    assert getva(0x0597f29c, 38) == bytes(38), 'MID 169 leaf mvis[0..18] expected zero'
    assert getva(0x0597f2c4, 12) == struct.pack('<IQ', 2, 0x04048cf0)
    assert getva(0x0597f2d4, 8) == struct.pack('<II', 0x05a5, 0x4e21)
    assert getva(0x0597f2f8, 8) == bytes(8)  # com_fn already 0
    lenswb_leaf_patches = (
        (0x0597f270, '646c1c02', '11e90402'),  # +0x00 title -> 0x0204e911 (副厂矫正)
        (0x0597f27c, '656c1c02', '14e90402'),  # +0x0c help  -> 0x0204e914 (dynamic override via 0x01c0e0bc hook)
        (0x0597f284, 'a5000000', 'b6000000'),  # +0x14 parent_pub_id: 0x000000a5 -> 0x000000b6 (镜头补偿)
        (0x0597f298, '00010100', '01010100'),  # +0x28 mf28: Movie-only -> Still+Movie (0x00010101)
        (0x0597f2c2, '0000',     '0100'),      # +0x52 col19: 0 -> 1
        (0x0597f300, '00000000', '01000000'),  # +0x90 dir_set: 0 -> 1 (required since com_fn==0)
    )
    for va, old_hex, new_hex in lenswb_leaf_patches:
        old_b = bytes.fromhex(old_hex)
        assert getva(va, len(old_b)) == old_b, f'LENSWB leaf patch @ {va:#x}: {getva(va, len(old_b)).hex()} != {old_hex}'
        putva(va, bytes.fromhex(new_hex))

    # Patch exclusive opt[0..1] @ 0x04048cf0 (verified polarity: opt[0] = 开 raw=1, opt[1] = 关 raw=0)
    for opt_va, exp_al, exp_t, exp_h, exp_raw, exp_dis, new_t, new_h, new_raw in (
        (0x04048cf0, 0x269, 0x021c6c67, 0x021c6c68, 0, 0x0012022b, 0x0200a024, 0x0204e912, 1),  # 开 (On, raw=1)
        (0x04048d70, 0x26a, 0x021c6c6a, 0x021c6c6b, 1, 0x0012022c, 0x0200a00f, 0x0204e913, 0),  # 关 (Off, raw=0)
    ):
        assert getva(opt_va + 0x00, 4) == struct.pack('<I', exp_al)
        assert getva(opt_va + 0x08, 4) == struct.pack('<I', exp_t)
        assert getva(opt_va + 0x10, 4) == struct.pack('<I', exp_h)
        assert getva(opt_va + 0x1c, 4) == struct.pack('<I', 0x100)
        assert getva(opt_va + 0x34, 4) == struct.pack('<I', exp_raw)
        assert getva(opt_va + 0x44, 38) == bytes(38)
        assert getva(opt_va + 0x6a, 2) == b'\x00\x00'
        assert getva(opt_va + 0x74, 4) == struct.pack('<I', exp_dis)
        putva(opt_va + 0x08, struct.pack('<I', new_t))
        putva(opt_va + 0x10, struct.pack('<I', new_h))
        putva(opt_va + 0x1c, struct.pack('<I', 0x101))        # Still + Movie
        putva(opt_va + 0x34, struct.pack('<I', new_raw))      # 开=1, 关=0 (zero inversion!)
        putva(opt_va + 0x6a, b'\x01\x00')                     # col19 -> 1
        putva(opt_va + 0x74, struct.pack('<I', 0x00121086))   # never individually disabled

    # 2l. Method 28: Mechanical/EFCS Bulb Timer (`BULB定时器设置`, MID 0x01bc/0x01bd/0x01be)
    #     Relocate SUB 0x05949288 from Group 0x10[3] (0x050fee20, cnt 17 -> 16, shift [4..16] -24 B
    #     with 13 RELA shifts — note [14] MID 0x1c9 is SUB 0x0596bdb0 at +16!) to Group 0x05[11]
    #     (0x050fcf30, cnt 11 -> 12, right after Double Exposure MID 499 at [10]), update both
    #     TableA/TableB group lookups (0x10 -> 0x05) for all 3 MIDs, and unhide all 5 col19 sites.
    #     ZERO added/removed RELAs, ZERO new UXC strings!
    assert getva(0x050fedd0, 8) == struct.pack('<Q', 17)
    assert getva(0x050fee20, 24) == struct.pack('<3Q', 0x01bc, 0, 0x05949288)
    g10_tail = [
        (0x01bf, 0x05932650, 0),
        (0x01c0, 0x05914678, 0),
        (0x01c1, 0x05951f08, 0),
        (0x01c2, 0x05904a90, 0),
        (0x01c3, 0x05916d08, 0),
        (0x01c4, 0x05902a00, 0),
        (0x01c5, 0x0591fc28, 0),
        (0x01c6, 0x05947f78, 0),
        (0x01c7, 0x05943318, 0),
        (0x01c8, 0x05948038, 0),
        (0x01c9, 0,          0x0596bdb0),  # SUB -> RELA at +16!
        (0x01cd, 0x05904c10, 0),
        (0x01ce, 0x05927fd0, 0),
    ]
    assert getva(0x050fee38, len(g10_tail) * 24) == b''.join(struct.pack('<3Q', *r) for r in g10_tail)
    putva(0x050fedd0, struct.pack('<Q', 16))
    putva(0x050fee20, b''.join(struct.pack('<3Q', *r) for r in g10_tail))
    putva(0x050fef58, bytes(24))

    assert getva(0x050fce20, 8) == struct.pack('<Q', 11)
    assert getva(0x050fcf30, 24) == bytes(24)
    putva(0x050fce20, struct.pack('<Q', 12))
    putva(0x050fcf30, struct.pack('<3Q', 0x01bc, 0, 0x05949288))

    for mid_v, tbl_a, tbl_b in (
        (0x01bc, 0x08fbb5e0, 0x03ebc438),
        (0x01bd, 0x08fbb5e8, 0x03ebc440),
        (0x01be, 0x08fbb5f0, 0x03ebc448),
    ):
        assert getva(tbl_a, 8) == struct.pack('<II', mid_v, 0x10)
        assert getva(tbl_b, 8) == struct.pack('<II', mid_v, 0x10)
        putva(tbl_a + 4, struct.pack('<I', 0x05))
        putva(tbl_b + 4, struct.pack('<I', 0x05))

    for cva in (0x059492e8, 0x05906a42, 0x0590e19a, 0x04039fda, 0x0403a05a):
        assert getva(cva, 2) == b'\x00\x00', f'BLBT col19 @ {cva:#x} != 0'
        putva(cva, b'\x01\x00')

    blbt_rela_moves: dict[int, tuple[int, int, int]] = {
        0x050fee30: (0x05949288, 0x050fcf40, 0x05949288),
    }
    for idx, (_, lp, sp) in enumerate(g10_tail):
        slot_off = 8 if lp else 16
        ptr_va = lp or sp
        old_r = 0x050fee38 + idx * 24 + slot_off
        new_r = 0x050fee20 + idx * 24 + slot_off
        blbt_rela_moves[old_r] = (ptr_va, new_r, ptr_va)
    assert len(blbt_rela_moves) == 14 and len({v[1] for v in blbt_rela_moves.values()}) == 14

    # 2m. Method 30: 3.5mm Mic-In One-Shot LTC Jam-Sync (`3.5mm LTC同步`, MID 170 / 0x0aa / pub 0x0a9)
    #     Inserted into Setup > TC/UB (Group 0x0a @ 0x050fdc78, cnt 6 -> 7, free slot [6] @ 0x050fdd18),
    #     extracted from dormant SUB 0x0596ee80[3] (RELA 0x0596ef28 -> 0x050fdd20, 0 added/removed RELAs!).
    assert getva(0x050fdc78, 16) == struct.pack('<IIQ', 0x0a, 0x02006082, 6)
    assert getva(0x050fdd18, 24) == bytes(24)
    putva(0x050fdc80, struct.pack('<Q', 7))
    putva(0x050fdd18, struct.pack('<3Q', 0xaa, 0x05979f50, 0))

    assert getva(0x08fbad50, 8) == struct.pack('<II', 0xaa, 0x00)
    assert getva(0x03ebbba8, 8) == struct.pack('<II', 0xaa, 0x00)
    putva(0x08fbad54, struct.pack('<I', 0x0a))  # TableA[0xaa].group -> 0x0a (TC/UB)
    putva(0x03ebbbac, struct.pack('<I', 0x0a))  # TableB[0xaa].group -> 0x0a (TC/UB)

    assert getva(0x05979f78, 4) == struct.pack('<I', 0x00010100), 'MID 170 mf28 expected 0x00010100'
    assert getva(0x05979f7c, 38) == bytes(38), 'MID 170 leaf mvis[0..18] expected zero'
    assert getva(0x05979fa4, 12) == struct.pack('<IQ', 3, 0x040327f0)
    assert getva(0x05979fb4, 8) == struct.pack('<II', 0x05a6, 0x4e21)
    assert getva(0x05979fd8, 8) == bytes(8)  # com_fn already 0
    ltc_leaf_patches = (
        (0x05979f50, '6d6c1c02', '18e90402'),  # +0x00 title -> 0x0204e918 (3.5mm LTC同步)
        (0x05979f5c, '6e6c1c02', '19e90402'),  # +0x0c help  -> 0x0204e919
        (0x05979f64, 'a5000000', 'a40c0000'),  # +0x14 parent_pub_id -> 0x0ca4 (TC/UB)
        (0x05979f70, 'ed020000', 'cf040000'),  # +0x20 next_screen -> 0x04cf (direct 1-click action!)
        (0x05979fa2, '0000',     '0100'),      # +0x52 col19: 0 -> 1
        (0x05979fa4, '03000000', '02000000'),  # +0x54 opt_cnt: 3 -> 2 (fallback opts matching ltc_menu_get 0/1)
        (0x05979fe0, '00000000', '01000000'),  # +0x90 dir_set: 0 -> 1
    )
    for va, old_hex, new_hex in ltc_leaf_patches:
        old_b = bytes.fromhex(old_hex)
        assert getva(va, len(old_b)) == old_b, f'LTC leaf patch @ {va:#x}: {getva(va, len(old_b)).hex()} != {old_hex}'
        putva(va, bytes.fromhex(new_hex))
    for idx, (exp_al, exp_t, exp_h, exp_dis, new_t) in enumerate((
        (0x26b, 0x021c6c7a, 0x021c6c74, 0x0012022d, 0x0204e91a),  # raw=0: 按OK同步 / Press OK
        (0x26c, 0x021c6c76, 0x021c6c70, 0x0012022e, 0x0204e91d),  # raw=1: LTC时间码同步成功
    )):
        ova = 0x040327f0 + idx * 0x80
        assert getva(ova + 0x00, 4) == struct.pack('<I', exp_al)
        assert getva(ova + 0x08, 4) == struct.pack('<I', exp_t)
        assert getva(ova + 0x10, 4) == struct.pack('<I', exp_h)
        assert getva(ova + 0x34, 4) == struct.pack('<I', idx)
        assert getva(ova + 0x6a, 2) == b'\x00\x00'
        assert getva(ova + 0x74, 4) == struct.pack('<I', exp_dis)
        putva(ova + 0x08, struct.pack('<I', new_t))
        putva(ova + 0x10, struct.pack('<I', 0x0204e919))
        putva(ova + 0x6a, b'\x01\x00')
        putva(ova + 0x74, struct.pack('<I', 0x00121086))

    # 2n. Method 31: Shutter angle on the dial: show Shutter Mode (MID 441) and its Speed / Angle rows
    patch_shutter_angle_menu(getva, putva)

    # 2o. Method 32: BIG6 Home screen: HOME on the movie custom keys, Shooting Screen > Swipe Down, no backup-save stores
    patch_big6_home(getva, putva)

    # 2p. Method 33: Frame Guides: Marker Display > Aspect Marker page (the hidden Time-lapse Settings page) with 15 items
    patch_frame_guides(getva, putva)

    # 2q. Method 34: Cine EI / Cine EI Quick static MenuDB / Base-3200 / HUD / Main1 / Fn / Custom Key unlocks
    #     (0 new UXC SIDs; LogShooting_opt (0,2,3,4) unlocked in baseline unified main appFw.so)
    for name, va in (
        ('BaseISO_0x1c4',  0x05902a52),
        ('SwitchEI_0x1c5', 0x0591fc7a),
        ('EI_Auto_0x1c6',  0x05947fca),
        ('EI_Low_0x1c7',   0x0594336a),
        ('EI_High_0x1c8',  0x0594808a),
    ):
        assert getva(va, 2) == b'\x00\x00', f'Cine EI leaf col19 {name} @ {va:#x} != 0'
        putva(va, b'\x01\x00')
    for gname, base_va, indices in (
        ('BaseISO_opt',  0x03fcfc70, (0, 2, 4)),
        ('SwitchEI_opt', 0x04009570, range(0, 6)),
        ('EI_Auto_opt',  0x04034c70, range(1, 20)),
        ('EI_Low_opt',   0x04031cf0, range(1, 14)),
        ('EI_High_opt',  0x04035970, range(1, 14)),
    ):
        for idx in indices:
            col19_va = base_va + idx * 0x80 + 0x6a
            assert getva(col19_va, 2) == b'\x00\x00', f'Cine EI opt col19 {gname}[{idx}] @ {col19_va:#x} != 0'
            putva(col19_va, b'\x01\x00')
    for name, va, old_u32, new_u32 in (
        ('extern_BASE_ISO_3200',         0x02e883e4, 0x52864001, 0x52819001),
        ('BaseISO_452_row2_ISO3200',     0x03fcfd78, 0x0200a0a6, 0x0200a062),
        ('BaseISO_452_row2_ico1_3200',   0x03fcfd90, 0x02000378, 0x02000376),
        ('BaseISO_452_row2_ico2_3200',   0x03fcfd94, 0x02002cbf, 0x02002cbe),
        ('Main1_BaseISO_High3200',       0x0244272c, 0x5289e460, 0x52806ec0),
        ('ResolveHighBaseIso_20',        0x01c0d888, 0x7100541f, 0x7100501f),
        ('EiHeader_sub223748C_Low800',   0x022374ac, 0xb94b3001, 0x528000e1),
        ('EiHeader_sub223748C_High3200', 0x02237528, 0xb94b6801, 0x528001a1),
        ('EiHeader_sub241072C_Low800',   0x02410748, 0xb97b4801, 0x528000e1),
        ('EiHeader_sub241072C_High3200', 0x024107c4, 0xb97b8001, 0x528001a1),
    ):
        assert getva(va, 4) == struct.pack('<I', old_u32), f'Cine EI Base3200 {name} @ {va:#x}'
        putva(va, struct.pack('<I', new_u32))
    for name, va in (
        ('scr0132_0002_No699_CineEIBaseISO',  0x042f07b3),
        ('scr0132_0002_No893_LUTIcon',        0x042f0243),
        ('scr0132_0001_No1322_CineEIBg',      0x042eb0f3),
        ('scr0132_0001_No1148_CineEIBaseISO', 0x042e8a53),
        ('scr0132_0001_No1567_LUTIcon',       0x042e84e3),
    ):
        assert getva(va, 1) == b'\x00', f'Cine EI HUD {name} @ {va:#x} != 0'
        putva(va, b'\x01')
    for name, desc_va, col19_va, exp_mid, page, slot in (
        ('Main1_BaseISO_0x1b8',    0x058fe878, 0x058fe9bc, 440,  1, 7),
        ('Main1_ISO_EI_0x52c',     0x059061e0, 0x05906324, 1324, 1, 8),
        ('Main1_SelectLUT_0x1e9',  0x05900e48, 0x05900f8c, 489,  1, 11),
        ('Main1_DisplayLUT_0x429', 0x058fed58, 0x058fee9c, 1065, 1, 15),
    ):
        assert col19_va == desc_va + 172 + 19 * 8
        assert getva(desc_va + 4, 4) == struct.pack('<I', exp_mid), f'Main1 mid {name}'
        assert getva(col19_va, 8) == bytes(8), f'Main1 tile {name} @ {col19_va:#x} != 0'
        putva(col19_va, struct.pack('<II', page, slot))
    # Fn Menu Movie flags: 0x1f5 already enabled in mainline; enable remaining 3 (0x542, 0x1c4, 0x43c)
    assert getva(0x03f03351, 3) == b'\x00\x01\x00', 'Fn_SelectLUT_0x1f5 expected already enabled'
    for name, item_va, col19_va, exp_fid in (
        ('Fn_ISO_EI_0x542',     0x03f011d8, 0x03f01215, 0x542),
        ('Fn_BaseISO_0x1c4',    0x03f01218, 0x03f01255, 0x1c4),
        ('Fn_DisplayLUT_0x43c', 0x03f13f64, 0x03f13fa1, 0x43c),
    ):
        assert col19_va == item_va + 4 + 19 * 3
        assert getva(item_va, 4) == struct.pack('<I', exp_fid), f'Fn fid {name}'
        assert getva(col19_va, 3) == b'\x00\x00\x00', f'Fn col19 {name} != 0'
        putva(col19_va, b'\x00\x01\x00')
    # Custom Key Movie flags: 0x1f5 already enabled in mainline; enable remaining 3 (0x59c, 0x542, 0x543)
    ck_mov = bytes((0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 1, 0, 0))
    ck_dial = bytes((0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 1, 1, 0, 0))
    ck_pb = bytes((0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 1, 1, 1))
    assert getva(0x03f44f9e, 14) == ck_mov, 'CustomKey SelectLUT_0x1f5 expected already enabled'
    for name, item_va, col19_va, flags in (
        ('DisplayLUTSwitch_0x59c', 0x03f9e5bc, 0x03f9e6ca, ck_pb),
        ('ISO_EI_0x542',           0x03f3b658, 0x03f3b766, ck_dial),
        ('BaseISOSwitch_0x543',    0x03f3b890, 0x03f3b99e, ck_mov),
    ):
        assert col19_va == item_va + 4 + 19 * 14
        assert getva(col19_va, 14) == bytes(14), f'CustomKey {name} @ {col19_va:#x} != 0'
        putva(col19_va, flags)
    # SetExposureIndex stub @ 0x35e7c68..0x35e7c70 (`str wzr,[x1]; ret` -> `b cine_ei_set; nop` via raw_branch_hooks + nop)
    assert getva(0x035e7c6c, 4) == bytes.fromhex('c0035fd6'), 'SetExposureIndex +4 != ret'
    putva(0x035e7c6c, bytes.fromhex('1f2003d5'))

    # 3. Minimal Branch Hooks (shared cdng->usb(+hsb)->main chains + CDNG REC/APS-C + USB + WFM2)
    branch_hooks: list[tuple[int, int, str, bool]] = [
        # Leaf disabled/non-clickable caution & inhibit caution thunk (cdng -> usb -> main)
        (0x1922420, t['main_inhibit_caution_get_data'], 'cdng_inhibit_caution_get_data_hook', False),
        (0x1c0ec78, t['main_custcl_disabled_caution'], 'cdng_leaf_disabled_caution_hook', False),
        # Commit bypass for MID 0x043f/0x043d/0x0442 -> MID 0x09a -> MID 0x45d/0x45c/0x45b/0x45e/0x123 -> MID 0x42c
        (0x50bbec4, t['main_dcal_menu_commit_bypass'], 'wfm2_menu_commit_bypass', False),
        # Method 33: Frame Guides on the marker widget (tail jump to the guideframe draw)
        FRAME_GUIDES_HOOK,
        # Real Movie recording start/stop hooks (0x1007/0x100a/0x1031/0x1006; 0x1030 standby untouched!)
        *[(pc, t['main_trace_mpr_callback'], 'usb_trace_mpr_callback_hook', True) for pc in chain['mpr_cb_sites']],
        # Single-port USB stack preservation (suppress dual-port FX3/A1 id == 0x449 probe!)
        (0x1c14cb0, 0x1c03ec4, 'usb_is_supported_hook', True),
        (0x1c14b90, 0x1c0efd4, 'usb_is_visible_hook', True),
        # Dynamic right-side menu value text (0x1c14748 -> 0x1c14770 bl 0x1c07fd0, used by scr7001_1003!)
        (0x1c14770, 0x1c07fd0, 'usb_get_menu_value_text_hook', True),
        # Menu stay-open on USB SSD media mount/unmount (4 sole callers of 0x1b97d78 in screengp_Other)
        (0x1ba8e2c, 0x1b97d78, 'usb_media_other_open_screen_hook', True),
        (0x1ba8fac, 0x1b97d78, 'usb_media_other_open_screen_hook', True),
        (0x1ba9178, 0x1b97d78, 'usb_media_other_open_screen_hook', True),
        (0x1ba92f0, 0x1b97d78, 'usb_media_other_open_screen_hook', True),
        # Waveform V2 LiveView histogram notify hook (bl ap_plt_memcpy -> bl wfm2_ap_on_notify)
        (0x35c1490, 0x17151a0, 'wfm2_ap_on_notify', True),
        # Method 23: APS-C custom-key interlock & Movie REC Start/Stop + MPR backstops
        (0x2598514, t['main_toggle_super_35mm'], 'cdng_toggle_super_35mm_hook', True),
        (0x25ca0c0, t['main_set_super_35mm'], 'cdng_set_super_35mm_hook', True),
        (0x271a6a8, t['main_rec_start_entry'], 'cdng_rec_start_entry_hook', True),
        (0x271a734, t['main_rec_start_entry'], 'cdng_rec_start_entry_hook', True),
        (0x271a81c, t['main_rec_start_entry'], 'cdng_rec_start_entry_hook', True),
        (0x271a914, t['main_rec_start_entry'], 'cdng_rec_start_entry_hook', True),
        (0x272eb4c, t['main_rec_start_entry_alt'], 'cdng_rec_start_entry_alt_hook', True),
        (0x24f1824, t['main_rec_start_guard_43'], 'cdng_rec_start_guard_43_hook', False),
        (0x24f17f8, t['main_rec_start_guard_44'], 'cdng_rec_start_guard_44_hook', False),
        (0x24f17cc, t['main_rec_start_guard_45'], 'cdng_rec_start_guard_45_hook', False),
        # Real REC STOP cmd 0x48 (sequence_stop_movie_recording -> r328_stop)
        (0x24f1748, 0x09382258, 'drec_rec_stop_48_hook', False),
        # Transparent es_flush pre-hook (disarm Direct-REC owned_r358_seq before r326_flush)
        (0x01f0591c, 0x09307470, 'drec_es_flush_pre_hook', True),
        # Mask ue_check_file7 0x0A (PRM 0x10ff + agg 0x52c inhibit) in Direct REC standby
        (0x09307608, 0x09306b2c, 'drec_ue_check_file7_hook', True),
        (0x0930b34c, 0x09306b2c, 'drec_ue_check_file7_hook', True),
        (0x218e5d8, t['main_update_rec_frame_lcd'], 'cdng_update_rec_frame_lcd_hook', True),
        (0x219a1a8, t['main_update_rec_frame_evf'], 'cdng_update_rec_frame_evf_hook', True),
        # Method 25 (Custom Log) + Method 34 (Cine EI Bulk4063 chain) + Methods 35/36 (K32/S35 MR load/save chain)
        (0x32e1eb8, 0x28f76f8, 'log_profile_embed_sel_hook', True),
        (0x35eee70, t['main_bulk4063_hook'], 'cine_ei_bulk4063_hook', True),
        (0x35a19f4, t['main_35k_set_setting_load'], 'k32_set_setting_load_hook', True),
        (0x35a19b4, t['main_og_set_setting_save'], 'k32_set_setting_save_hook', True),
        (0x26ae568, t['main_og_save_expand_mr'], 'k32_save_expand_mr_hook', True),
        # Method 34: Cine EI / Cine EI Quick runtime hooks (ISO4029, ISO4029Post, Bulk4063Post, SetLutParam + PH[26] seams)
        (0x35f66fc, t['main_ap_iso_hook'], 'cine_ei_iso_hook', True),
        (0x35a0974, 0x035f6678, 'cine_ei_iso_post_hook', True),
        (0x359efb4, t['main_ap_bulk4063_post_lut'], 'cine_ei_bulk4063_post_hook', True),
        (0x35e7a68, t['main_ap_lut_set_param'], 'cine_ei_lut_set_param_hook', False),
        *chain['cine_ei_ph26_sites'],
        # Methods 35 & 36: 3.2K 100p & S35 4K 3:2 wire, SetMovieRecParam, AF window & PH[26] hooks
        (0x35f8df8, t['main_port_58k_format_wire'], 'k32_format_wire_hook', False),
        (0x361e568, t['main_port_mpr_set_movie_param_1'], 'k32_set_movie_param_1_hook', True),
        (0x361e65c, t['main_port_mpr_set_movie_param_2'], 'k32_set_movie_param_2_hook', True),
        (0x18b7c08, 0x0183c8e0, 's35_af_window_send_hook', True),
        *chain['k32_ph26_call_sites'],
        # Method 26 (Double Exposure + Ghost Overlay + OSD Banner): chained UI, input, playback & DCALPRE1 mux hooks
        (0x01840094, t['main_dcal_ui_draw_fb'], 'me_dbl_ap_draw_fb_hook', True),
        (0x01f039cc, 0x01715240, 'me_dbl_set_screen_rotate_hook', True),
        (0x01f069b4, t['main_dcal_ui_dispatch_event'], 'me_dbl_dispatch_event_hook', True),
        (0x01f06a98, t['main_dcal_ui_dispatch_event'], 'me_dbl_dispatch_event_hook', False),
        (0x0184101c, t['main_dcal_ui_dispatch_event_sys'], 'me_dbl_dispatch_event_sys_hook', True),
        (0x01f06a34, t['main_dcal_ui_dispatch_event_sys'], 'me_dbl_dispatch_event_sys_hook', False),
        (0x03624054, 0x01716540, 'me_dbl_read_still_image_hook', True),
        (0x03610be0, t['main_mpr_pb_start'], 'me_dbl_mpr_pb_start_hook', True),
        (0x0362480c, t['main_mpr_pb_start'], 'me_dbl_mpr_pb_start_hook', True),
        (0x03624d8c, 0x01717270, 'me_dbl_mpr_pb_stop_hook', True),
        # Multiplex PH[26] DCALPRE1 registration -> me_dbl_dcal_reg_cb_hook (0 B added to PH[26]; DCALPUSH forwarded unchanged)
        (chain['dcal_reg_hook_site'], 0x017175d0, 'me_dbl_dcal_reg_cb_hook', chain['dcal_reg_hook_link']),
        # Pre-RAW Snapshot & Restore Engine: dynamically redirect PH[26] cdng_prev_* BL seams into PH[28]
        (chain['cdng_prev_sites']['cdng_prev_on_toggle'][0], chain['cdng_prev_sites']['cdng_prev_on_toggle'][1], 'cdng_prev_on_toggle_hook', True),
        (chain['cdng_prev_sites']['cdng_prev_poll_step'][0], chain['cdng_prev_sites']['cdng_prev_poll_step'][1], 'cdng_prev_poll_step_hook', True),
        (chain['cdng_prev_sites']['cdng_prev_is_pending'][0], chain['cdng_prev_sites']['cdng_prev_is_pending'][1], 'cdng_prev_is_pending_hook', True),
        # Method 27 (副厂矫正 / lenswb): dynamic 4-state help text & unconditional tick_worker poll seam
        (0x01c147a0, 0x01c0e0bc, 'lenswb_get_menu_help_text_hook', True),
        (chain['lenswb_tick_site'][0], chain['lenswb_tick_site'][1], 'lenswb_tick_poll', True),
        # S&Q Policy: dynamically redirect all 5 PH[26] sq_seam_sites into PH[28] sq_custom_ap.c
        (chain['sq_seam_sites']['sq_is_true_sq_stub'][0], chain['sq_seam_sites']['sq_is_true_sq_stub'][1], 'sq_is_true_sq_hook', True),
        (chain['sq_seam_sites']['sq_mode_allowed_stub'][0], chain['sq_seam_sites']['sq_mode_allowed_stub'][1], 'sq_mode_allowed_hook', True),
        (chain['sq_seam_sites']['sq_ff_crop_override_stub'][0], chain['sq_seam_sites']['sq_ff_crop_override_stub'][1], 'sq_ff_crop_override_hook', True),
        (chain['sq_seam_sites']['sq_on_enter_policy_stub'][0], chain['sq_seam_sites']['sq_on_enter_policy_stub'][1], 'sq_on_enter_policy_hook', True),
        (chain['sq_seam_sites']['sq_cap_fps_option_disabled_stub'][0], chain['sq_seam_sites']['sq_cap_fps_option_disabled_stub'][1], 'sq_cap_fps_option_disabled_hook', True),
        # Dynamically redirect all 14 internal PH[26] S&Q carrier/restore/FF B/BL sites to PH[28] wrappers
        *chain['sq_slot_call_sites'],
        # Dynamically redirect 13 PH[26] 3.5K->HD 120p/100p removal B/BL sites to PH[28]
        *chain['sq_35k_hd_call_sites'],
        # Dynamically redirect 5 PH[26] Normal Movie hint/resolve BL sites + 3 carrier-slot BL sites to PH[28]
        *chain['sq_nm_call_sites'],
        *chain['sq_nm_extra_call_sites'],
        # CinemaDNG .SRAW v3 WB metadata fix (+0 B PH[26])
        *chain['cdng_wb_ph26_sites'],
        # DMM 0x62A double-allocation deadlock fix (+0 B PH[26]): serialize stock alloc/free callers
        (0x0321c5cc, 0x0313a1b8, 's1c_dmm62a_open_safe', False),
        (0x0321c6c0, 0x0313a27c, 's1c_dmm62a_close_safe', True),
    ]
    # Verify exact 4-byte preimages at Direct REC ue_check_file7 BL sites before branch_hooks
    for pc, exp_hex in ((0x09307608, '49fdff97'), (0x0930b34c, 'f8edff97')):
        actual = getva(pc, 4)
        assert actual == bytes.fromhex(exp_hex), f'ue_check_file7 BL @ {pc:#x}: {actual.hex()} != {exp_hex}'

    for pc, exp_tgt, sym_name, link in branch_hooks:
        w = struct.unpack('<I', getva(pc, 4))[0]
        actual_tgt = decode_branch_target(w, pc)
        assert actual_tgt == exp_tgt, f'Hook @ {pc:#x}: expected {exp_tgt:#x}, got {actual_tgt:#x}'
        putva(pc, encode_branch(pc, syms[sym_name], link))

    # Restore CSND 100 ms policy cadence for 100 ms futex sleep.
    # port_csnd_worker_sleep (0x093cd550) already sleeps 100 ms in R_IDLE & settled R_INIT, so the
    # legacy %50 skip gates created a 50 * 100 ms = 5.0 s blind window when csnd_event_revision() did
    # not bump (e.g. Direct REC AF-S -> AF-C -> AF-S, Silent Mode, Still <-> Movie dial switch).
    csnd_cadence_patches = (
        (0x09049108, '680f0054', '1f2003d5'),  # idle_tick: b.hi #0x90492f4 -> nop (100 ms rescan, 0 extra wakeups)
        (0x08fb0cc4, 'e80a0054', '1f2003d5'),  # R_INIT:    b.hi #0x8fb0e20 -> nop (100 ms cold/wake scan)
        (0x08fb06d8, '3fc90071', '3f050071'),  # csnd_event_pump: cmp w9, #0x32 -> cmp w9, #1 (100 ms drain_mechanical)
    )
    for va, old_hex, new_hex in csnd_cadence_patches:
        old_b = bytes.fromhex(old_hex)
        assert getva(va, len(old_b)) == old_b, (
            f'CSND cadence patch @ {va:#x}: {getva(va, len(old_b)).hex()} != {old_hex}'
        )
        putva(va, bytes.fromhex(new_hex))

    # RAW Video My Menu Table-2 fix: prevent MID 30 (0x1e, RAW FPS) and MID 32 (0x20, RAW Res)
    # from mapping to dormant Still Quality/Size virtual IDs 0x592/0x593, and auto-heal NVRAM.
    raw_mymenu_patches = (
        (0x03eab91c, '92050000', '1e000000'),
        (0x03eab92c, '93050000', '20000000'),
        (0x01c0cb98, '00740011', 'c0038052'),
        (0x01c0cbd8, '007c0011', '00048052'),
    )
    for va, old_hex, new_hex in raw_mymenu_patches:
        old_b = bytes.fromhex(old_hex)
        assert getva(va, len(old_b)) == old_b, (
            f'RAW My Menu patch @ {va:#x}: {getva(va, len(old_b)).hex()} != {old_hex}'
        )
        putva(va, bytes.fromhex(new_hex))

    # Waveform V2, Histogram Level Overlay & CDNG Submenu Caution non-branch instruction hooks (exact 4B preimage)
    raw_branch_hooks: list[tuple[int, str, str, bool]] = [
        (0x018856fc, 'fd7bbba9', 'wfm2_ap_setup_entry',               False),  # view_histogram_data::setup
        (0x018857d4, '010841f9', 'wfm2_ap_update_entry',              False),  # view_histogram_data::update
        (0x0218538c, '0100018b', 'wfm2_evf_hist_disp_hook',           False),  # EVF DISP Histogram level overlay
        (0x02195fe4, '010c018b', 'wfm2_lcd_hist_disp_hook',           False),  # LCD DISP Histogram level overlay
        (0x01c0ec18, '01600091', 'cdng_submenu_disabled_caution_hook', False), # Submenu disabled caution (MID 35/75/171)
        (0x0272e738, 'fd7bb7a9', 'cdng_rec_start_272e738_hook',        False), # Alt REC async functor bypass guard
        (0x02188468, '002845b9', 'cdng_lcd_rec_stby_hook',             False), # LCD Live View STBY -> REC badge
        (0x035ed3e8, '60024039', 'lenswb_ap_osal_rx_hook',             False), # AP inbound 0x80020002 OSAL Rx (0xE7 LWBC)
        (0x035e7aa0, '3f0000b9', 'blbt_ap_set_bulb_timer_hook',        False), # sequence_set_bulb_timer (0xE6 BLBT OP_SET)
        (0x035e7aa8, '3f0000b9', 'blbt_ap_cancel_bulb_timer_hook',     False), # sequence_cancel_bulb_timer (0xE6 BLBT OP_CANCEL)
        (t['og_35k_hd_active'], 'fd7bbfa9', 'sq_og_35k_hd_active_hook', False), # og_35k_hd_active -> PH[28]
        (t['orig_port_og_mr_cp_pre'], 'ff0303d1', 'sq_mr_cp_pre_entry_hook', False), # port_og_mr_cp_pre entry -> PH[28]
        (t['orig_og_movie_adapter_before_cp_format'], 'ff8302d1', 'sq_before_cp_format_entry_hook', False), # before_cp_format entry -> PH[28]
        (t['og_native_menu_commit'], 'ff8303d1', 'cdng_og_native_menu_commit_entry_hook', False), # og_native_menu_commit entry -> PH[28]
        *SHUTTER_ANGLE_HOOKS,  # angle-availability getter, direct setter's +0x16 read, dial step, set_shut_drive
        *BIG6_HOOKS,           # home_screen_state / Swipe Down getters & scan-mode badge ret
        # Method 26: Double Exposure Still Fn Menu (belt gate & Off/On tile icon)
        (0x021ae194, '732e1751', 'me_dbl_fn_belt_gate_hook', False),
        (0x021af3ec, '3fd41571', 'me_dbl_fn_tile_icon_hook', False),
        # Method 34: Cine EI SetExposureIndex stub
        (0x035e7c68, '3f0000b9', 'cine_ei_set', False),
        # Methods 35 & 36: 3.2K 100p & S35 4K 3:2 PH[26] entry hooks + 9 stock pipeline/menu hooks
        (t['og_movie_adapter_active_mode'], 'fd7bbea9', 'k32_og_movie_adapter_active_mode_hook', False),
        (t['main_native_option_predicate'], '1fec0871', 'k32_native_option_predicate_hook', False),
        (t['orig_og_rec_start_blocked_reason'], 'fd7bbea9', 'k32_og_rec_start_blocked_reason_hook', False),
        (t['orig_og_tick_is_idle'], 'fd7bbfa9', 'k32_og_tick_is_idle_hook', False),
        (t['orig_finish_switch_cycle'], 'fd7bbda9', 'k32_finish_switch_cycle_hook', False),
        (t['orig_fail_current_switch'], 'ff8301d1', 'k32_fail_current_switch_hook', False),
        (t['orig_abort_active_phase'], 'fd7bbfa9', 'k32_abort_active_phase_hook', False),
        (0x035bd1f8, '600e40b9', 'k32_vdt_rate_hook', False),
        (0x03619810, 'f35341a9', 'k32_convert_main_params_epilogue', False),
        (0x02442310, '80fa40b9', 'k32_hud_fps_hook', False),
        (0x01c364c8, 'e003142a', 'k32_hs_rec_setting_get_tail', False),
        (0x01c0f12c, '03bb8252', 'k32_item_visible_hook', False),
        (0x01c10cd4, 'fd7bbba9', 'k32_item_text_hook', False),
        (0x01c0df90, 'c3668552', 'k32_item_text_raw_hook', False),
        (0x01c10a34, 'fd7bbba9', 'k32_item_grid_r8_hook', False),
        (0x01c10b34, 'fd7bbba9', 'k32_item_grid_r9_hook', False),
        # CinemaDNG .SRAW v3 WB metadata fix (+0 B PH[26]): SRAW header & FRM3 entry wrappers for wb_ab/wb_gm
        (t['orig_cdng_sraw_build_file_header'], 'ffc301d1', 'cdng_wb_sraw_hdr_entry_hook', False),
        (t['orig_cdng_sraw_build_frm3'], 'fe6fbba9', 'cdng_wb_sraw_frm3_entry_hook', False),
        # Custom Aspect Playback Trimming Fix (Issue #144, trim_aspect_ap.c)
        (0x02384a64, 'fd7bbba9', 'trim_compute_base_size_hook', False),
        (0x02384358, 'fd7bbca9', 'trim_init_trim_aspect_hook', False),
        (0x0238441c, 'fd7bbda9', 'trim_get_min_zoom_hook', False),
        (0x02384fe0, '042443b9', 'trim_init_crop_box_hook', False),
        # Post-REC RAW Thumbnail: hook 4-byte `ret` at cdng_on_clip_finished_hook
        (t['cdng_on_clip_finished_hook'], 'c0035fd6', 'raw_thumb_on_clip_finished_hook', False),
        # Method 37: SA07 Hardware Dictionary AI Subject Recognition (sa07_af_ap.c -> /usr/lib/libaf.so)
        (0x017379b0, '64e9ff17', 'sa07_af_boot_init',        False),
        (0x01c15c18, '56c8ff97', 'sa07_af_display_hook',     True),
        (0x01c17668, 'fa91d214', 'sa07_af_ui_to_raw_hook',   False),
        (0x0222122c, '0147e497', 'sa07_af_ctrl_select_hook', True),
        (0x01f02684, 'fd7bbda9', 'sa07_af_ui_notify_hook',   False),
        (0x0242f2d4, '00008012', 'sa07_af_fn_icon_hook',     False),
        (0x0242f454, '00008012', 'sa07_af_osd_icon_hook',    False),
        (0x02e2f0f8, 'fd7bbda9', 'sa07_af_sw_get_hook',      False),
        (0x02e35ee8, 'fd7bb7a9', 'sa07_af_sw_set_hook',      False),
        # Linked RAW Folder Delete: 2 BL hooks around mpr::Delete + completion wait
        (0x03626020, '7cbc8397', 'raw_thumb_pre_delete_hook', True),
        (0x03626030, 'e90eff97', 'raw_thumb_post_delete_wait_hook', True),
    ]
    for pc, exp_hex, sym_name, link in raw_branch_hooks:
        actual = getva(pc, 4)
        assert actual == bytes.fromhex(exp_hex), f'Raw hook @ {pc:#x}: {actual.hex()} != {exp_hex}'
        putva(pc, encode_branch(pc, syms[sym_name], link))

    # DMM 0x62A double-allocation deadlock fix (+0 B PH[26]): redirect PH[26] ap_util_ensure_dmm62a
    # entry -> s1c_dmm62a_open_safe so EVERY DMM 0x62A open/close path shares g_s1c_dmm62a_lock.
    dmm62a_ensure_va = t['orig_ap_util_ensure_dmm62a']
    w_dmm_head = struct.unpack('<I', getva(dmm62a_ensure_va, 4))[0]
    w_dmm_tail = struct.unpack('<I', getva(dmm62a_ensure_va + 0x1c, 4))[0]
    assert (w_dmm_head & 0x9f00001f) == 0x90000008, f'ap_util_ensure_dmm62a[0] not adrp x8: {w_dmm_head:#x}'
    assert decode_branch_target(w_dmm_tail, dmm62a_ensure_va + 0x1c) == 0x0313a1b8
    putva(dmm62a_ensure_va, encode_branch(dmm62a_ensure_va, syms['s1c_dmm62a_open_safe'], False))

    # Build-time assert all 17 MID 34 title SIDs in cdng_menu_hooks.c match
    # live MenuDB table 0x9382de0 (stride 0x80), PH[26] og_movie_register.titles (uint32_t[8]), 5658 & 5659.
    tbl_9382de0: dict[int, int] = {}
    for row_i in range(14):
        al_v = struct.unpack('<I', getva(0x09382de0 + row_i * 0x80, 4))[0]
        sid_v = struct.unpack('<I', getva(0x09382de0 + row_i * 0x80 + 8, 4))[0]
        tbl_9382de0[al_v] = sid_v
    tbl_93cebf8 = list(struct.unpack('<8I', getva(t['og_movie_register_titles'], 32)))
    expected_mid34_sids = {
        136: tbl_9382de0[136], 137: tbl_9382de0[137], 138: tbl_9382de0[138],
        139: tbl_9382de0[139], 140: tbl_9382de0[140],
        5638: tbl_9382de0[5638], 5639: tbl_9382de0[5639],
        5641: tbl_93cebf8[0], 5642: tbl_93cebf8[1], 5643: tbl_93cebf8[2], 5644: tbl_93cebf8[3],
        5645: tbl_93cebf8[4], 5646: tbl_93cebf8[5], 5650: tbl_93cebf8[6], 5651: tbl_93cebf8[7],
        5658: 0x0204e937, 5659: 0x0204e939,
    }
    import re as _re
    cdng_c_txt = (CDNG_DIR / 'cdng_menu_hooks.c').read_text(encoding='utf-8')
    fn_m = _re.search(r'cdng_prev_alias_to_title_sid\s*\([^)]*\)\s*\{([^}]+)\}', cdng_c_txt)
    assert fn_m, 'cdng_prev_alias_to_title_sid not found in cdng_menu_hooks.c'
    alias_consts = {
        'CDNG_PREV_ALIAS_HS4K': 136, 'CDNG_PREV_ALIAS_S4K': 137, 'CDNG_PREV_ALIAS_SHD': 138,
        'CDNG_PREV_ALIAS_SI4K': 139, 'CDNG_PREV_ALIAS_SIHD': 140,
        'CDNG_PREV_ALIAS_FF_S4K': 5638, 'CDNG_PREV_ALIAS_FF_HS4K': 5639,
        'CDNG_PREV_ALIAS_OG_4K': 5641, 'CDNG_PREV_ALIAS_OG_35HS': 5643,
        'CDNG_PREV_ALIAS_OG_35S': 5644, 'CDNG_PREV_ALIAS_OG_35SH': 5645,
        'CDNG_PREV_ALIAS_OG_35HH': 5646, 'CDNG_PREV_ALIAS_58K_4K': 5650,
        'CDNG_PREV_ALIAS_58K_HD': 5651, 'CDNG_PREV_ALIAS_32K_100P': 5658,
        'CDNG_PREV_ALIAS_S35_4K32': 5659,
    }
    parsed_sids: dict[int, int] = {}
    for al_tok, sid_hex in _re.findall(r'if\s*\(\s*al\s*==\s*([A-Za-z0-9_]+)\s*\)\s*return\s*(0x[0-9a-fA-F]+)u\s*;', fn_m.group(1)):
        al_int = alias_consts[al_tok] if al_tok in alias_consts else int(al_tok.rstrip('uU'))
        parsed_sids[al_int] = int(sid_hex, 16)
    assert parsed_sids == expected_mid34_sids, (
        f'MID 34 title SID mismatch!\n  parsed={parsed_sids}\n  expected={expected_mid34_sids}'
    )

    # 4. Update existing .rela.dyn R_AARCH64_RELATIVE (1027) entries (ZERO added/removed RELAs!)
    rela = ef.get_section_by_name('.rela.dyn')
    rela_off = rela['sh_offset']
    oldrel = bytes(rela.data())

    # (r_offset -> (expected_old_addend, new_sym, also_patch_slot))
    rela_updates = {
        # Global USB leaf disabled interlock (1113/1120/1121)
        0x5911390: (0x1c4c894, 'usb_leaf_1113_disabled', True),
        0x5909628: (0x1c4c7b4, 'usb_leaf_1120_disabled', True),
        0x5907818: (0x1c4c204, 'usb_leaf_1121_disabled', True),
        # MID 0x45d callbacks (USB硬盘外录)
        0x594e5c0: (0x1c4c434, 'usb_menu_045d_get', True),
        0x594e5c8: (0x1cc27f0, 'usb_menu_045d_set', True),
        0x594e5d0: (0x1cd9b90, 'usb_menu_045d_commit', True),
        0x594e5f0: (0x1c4c38c, 'usb_menu_045d_disabled', True),
        # MID 0x45c callbacks (USB硬盘接管插槽)
        0x596b188: (0x1c474f8, 'usb_menu_045c_get', True),
        0x596b190: (0x1cc26fc, 'usb_menu_045c_set', True),
        0x596b198: (0x1cd9b50, 'usb_menu_045c_commit', True),
        0x596b1b8: (0x1c4c46c, 'usb_menu_045c_disabled', True),
        # MID 0x45b callbacks (USB硬盘名称, read-only)
        0x596b0c8: (0x1c47480, 'usb_menu_045b_get', True),
        0x596b0d0: (0x1cc2608, 'usb_menu_045b_set', True),
        0x596b0d8: (0x1cd9b10, 'usb_menu_045b_commit', True),
        0x596b0f8: (0x1c4c5f4, 'usb_menu_045b_disabled', True),
        # MID 0x45e callbacks (USB连接速率, read-only)
        0x5960478: (0x1c4c354, 'usb_menu_045e_get', True),
        0x5960480: (0x1cc29d8, 'usb_menu_045e_set', True),
        0x5960488: (0x1cd6258, 'usb_menu_045e_commit', True),
        0x59604a8: (0x1c4c204, 'usb_menu_045e_disabled', True),
        # Inhibit caution vtable hooks (chained cdng -> usb -> live mainline)
        0x5886690: (t['main_inhibit_caution_get_data'], 'cdng_inhibit_caution_get_data_hook', True),
        0x5886668: (t['main_inhibit_caution_clear'], 'cdng_inhibit_caution_clear_hook', True),
        # Warm Suspend / Resume sequence vtable hooks (cleanly quiesce xHCI/DWC3/Beets on power off)
        0x59cd9f8: (0x34b84b0, 'usb_power_off_run_hook', True),
        0x59cdb10: (0x34ba5c0, 'usb_power_on_run_hook', True),
        0x59cdac0: (0x34ba328, 'usb_power_off_cancel_run_hook', True),
        # Menu DB virtual value-text getters (0x1c07fd0) — cover virtual calls too!
        0x58f7b10: (0x1c07fd0, 'usb_get_menu_value_text_hook', True),
        0x58f86c0: (0x1c07fd0, 'usb_get_menu_value_text_hook', True),
        # Waveform V2 (apid 0x081b) & Histogram Level Overlay (apid 0x081d) parameter validators
        0x5618398: (0x294ff0c, 'wfm2_val_081b', True),
        0x56183c8: (0x294ff0c, 'wfm2_val_081b', True),
        # Method 22: MID 0x0123 (高速连拍) callbacks
        0x592a570: (0x1c752b4, 'hsb_menu_0123_get', True),
        0x592a578: (0x1ca56a0, 'hsb_menu_0123_set', True),
        0x592a580: (0x1cd3558, 'hsb_menu_0123_commit', True),
        0x592a5a0: (0x1c750f4, 'hsb_menu_0123_disabled', True),
        # Method 23: 4-Row Independent RAW Menu callbacks (MID 154, 32, 30, 72) + interlock RELAs
        0x5929d30: (0x1c38fa8, 'cdng_menu_009a_get', True),
        0x5929d38: (0x1ca18e0, 'cdng_menu_009a_set', True),
        0x5929d40: (0x1cd2f98, 'cdng_menu_009a_commit', True),
        0x5929d60: (0x1c7c0bc, 'cdng_menu_009a_disabled', True),
        0x5914630: (0x1c83b7c, 'cdng_menu_0020_get', True),
        0x5914638: (0x1ccb218, 'cdng_menu_0020_set', True),
        0x5914640: (0x1cd2e98, 'cdng_menu_0020_commit', True),
        0x5914660: (0x1c83a64, 'cdng_menu_0020_disabled', True),
        0x590a910: (0x1c35cf4, 'cdng_menu_001e_get', True),
        0x590a918: (0x1ccadf8, 'cdng_menu_001e_set', True),
        0x590a920: (0x1cd2e18, 'cdng_menu_001e_commit', True),
        0x590a940: (0x1c83d04, 'cdng_menu_001e_disabled', True),
        0x59112a0: (0x1c81144, 'cdng_menu_0048_get', True),
        0x59112a8: (0x1ca104c, 'cdng_menu_0048_set', True),
        0x59112b0: (0x1cd2f58, 'cdng_menu_0048_commit', True),
        0x59112d0: (0x1c81064, 'cdng_menu_0048_disabled', True),
        0x58f8348: (0x1c0e334, 'cdng_is_item_disabled_direct_hook', True),
        0x58f8ef8: (0x1c0e334, 'cdng_is_item_disabled_direct_hook', True),
        0x594dff0: (0x1c83604, 'cdng_leaf_0022_disabled', True),
        0x5937490: (0x1c835cc, 'cdng_sub_0023_disabled', True),
        0x5940248: (0x1c7e3bc, 'cdng_sub_004b_disabled', True),
        0x59788d8: (t['main_leaf_00ac_disabled'], 'cdng_leaf_00ac_disabled', True),
        0x597a478: (0x1c7b47c, 'cdng_leaf_00ad_disabled', True),
        0x5977148: (0x1c7b32c, 'cdng_leaf_00ae_disabled', True),
        0x5916030: (t['main_leaf_00af_disabled'], 'cdng_leaf_00af_disabled', True),
        # Path C (ARRI LogC3 / RED Log3G10): ColorGamut_0x9d 5-row table + callbacks & Select LUT grey-out
        0x58ff060: (0x4032af0, 'log_profile_gamut_rows', True),
        0x58ff080: (0x1c39020, 'log_profile_gamut_get', True),
        0x58ff088: (0x1ccede8, 'log_profile_gamut_set', True),
        0x58ff090: (0x1cd74d0, 'log_profile_gamut_commit', True),
        0x5111048: (0x1c62ffc, 'log_profile_select_lut_s709_disabled', True),
        0x5111050: (0x1c62fc4, 'log_profile_select_lut_709_800_disabled', True),
        # Method 26 (Double Exposure): MID 499 (0x1f3, 多重曝光) callbacks (leaf+0x88 commit is already 0)
        0x5910fa0: (0x1c6368c, 'me_dbl_menu_01f3_get', True),
        0x5910fa8: (0x1cae44c, 'me_dbl_menu_01f3_set', True),
        0x5910fd0: (0x1c63494, 'me_dbl_menu_01f3_disabled', True),
        # Method 27 (副厂矫正 / lenswb): MID 169 callbacks, dynamic 4-state help & live menu repaint vtables
        0x597f2e8: (0x1c7b7fc, 'lenswb_menu_get', True),
        0x597f2f0: (0x1ca1d18, 'lenswb_menu_set', True),
        0x597f318: (0x1c7b754, 'lenswb_menu_disabled', True),
        0x58f7b40: (0x1c0e0bc, 'lenswb_get_menu_help_text_hook', True),
        0x58f86f0: (0x1c0e0bc, 'lenswb_get_menu_help_text_hook', True),
        0x59a5128: (0x19d7998, 'lenswb_scr1004_vt10_hook', True),  # chains R359 0x019d7998 -> 0x08fb9440!
        0x59a50c0: (0x19d7310, 'lenswb_scr1003_vt10_hook', True),
        # Method 28 (Mechanical/EFCS Bulb Timer / blbt): LEAF 0x059069f0+0xa8 runtime disable guard
        0x5906a98: (0x1c6a814, 'blbt_menu_01bd_disabled', True),
        # Method 30 (3.5mm Mic-In LTC Jam-Sync): MID 170 (0x0aa) LEAF 0x05979f50 callbacks
        0x5979fc8: (0x1c7b71c, 'ltc_menu_get', True),
        0x5979fd0: (0x1ca1e0c, 'ltc_menu_set', True),
        0x5979ff8: (0x1c7b63c, 'ltc_menu_disabled', True),
        # Manual TC preset cancel hook (0x059dc3a0 -> 0x0358c940)
        # & TC Run set T_pause latch hook (0x059dc3f0 -> 0x0358ca54, 0 direct callers)
        0x59dc3a0: (0x358c940, 'ltc_manual_tc_preset_hook', True),
        0x59dc3f0: (0x358ca54, 'ltc_tc_run_set_hook', True),
        # vtB visibility cache bypass (vt2+0xb00 -> 0x01c1fa78, mirrors port_cached_option_disabled @ 0x058f9130)
        0x58f9118: (0x1c1fa78, 'sq_cached_option_visible_hook', True),
        # Method 20 layout presets: MID 0x043f / 0x043d / 0x0442 callbacks
        **WFM2_LAYOUT_RELA,
        # Method 31: Shutter Mode (MID 441) disabled callback
        **SHUTTER_ANGLE_RELA,
        # Method 33: Frame Guides page and item callbacks
        **FRAME_GUIDES_RELA,
        # Method 34: Cine EI HAITA PRMID availability limits (9 slots: 1438, 1636..1640, 8085..8087)
        0x560c110 + 1438 * 24: (t['ap_lut_avail_lt_2'], 'cine_ei_avail_lt_4', True),
        0x560c110 + 1636 * 24: (0x294ff0c, 'cine_ei_avail_lt_3', True),
        0x560c110 + 1637 * 24: (0x294ff0c, 'cine_ei_avail_lt_15', True),
        0x560c110 + 1638 * 24: (0x294ff0c, 'cine_ei_avail_lt_26', True),
        0x560c110 + 1639 * 24: (0x294ff0c, 'cine_ei_avail_lt_14', True),
        0x560c110 + 1640 * 24: (0x294ff0c, 'cine_ei_avail_lt_26', True),
        0x560c110 + 8085 * 24: (0x294ff0c, 'cine_ei_avail_lt_13', True),
        0x560c110 + 8086 * 24: (0x294ff0c, 'cine_ei_avail_lt_13', True),
        0x560c110 + 8087 * 24: (0x294ff0c, 'cine_ei_avail_lt_13', True),
        # Expand option_cache RELA 0x5a12a28 off PH[27] -> PH[29] k32_option_cache (0..6031 for SA07)
        0x5a12a28: (t['port_option_cache'], 'k32_option_cache', True),
    }
    # Static-VA .rela.dyn updates (r_offset -> (expected_old_addend, new_addend, also_patch_slot))
    rela_const_updates = {
        # Repoint MID 0x45e (USB连接速率) opts array off shared 0x3ff9070 to exclusive 0x405fbf0
        0x5960458: (0x3ff9070, 0x405fbf0, True),
        # Swap Group 0x3a[12] (0x0444 @ 0x592ff70) <-> Group 0x3b[1] (0x0446 @ 0x59489f8) desc ptrs
        0x510be40: (0x592ff70, 0x59489f8, True),
        0x510c018: (0x59489f8, 0x592ff70, True),
        # Prevent MID 0x0446 (直方图水平线) leaf grey-out under HDMI/Wi-Fi/USB SSD/USB-PD (disabled_fn -> mov w0,#0; ret)
        0x5948aa0: (0x1c4dcec, 0x287de34, True),
        # MID 32 (0x020, RAW视频分辨率) & MID 30 (0x01e, RAW视频帧率) leaf vis_fn RELAs -> 0x1c9efbc (Movie visible!)
        0x5914628: (0x1c9db2c, 0x1c9efbc, True),
        0x590a908: (0x1c9db30, 0x1c9efbc, True),
        # Repoint existing MID 32 opts RELA 0x5914610 (0x3febe70 -> PH[26] og_cdng_res_rows[6][32], ZERO added RELAs!)
        0x5914610: (0x3febe70, t['og_cdng_res_rows'], True),
        # Method 20 layout presets: Group 0x3a slots 5..11 leaf pointers
        **wfm2_layout_slot_relas,
        # Method 32: Shooting Screen page child [0] -> Swipe Down
        **BIG6_RELA,
        # Method 33: the Frame Guides page's children and items
        **FRAME_GUIDES_RELA_CONST,
    }
    # Exact 1-to-1 RELA moves (ZERO added/removed RELAs!):
    #   - Setup > USB [5..8] (4 entries)
    #   - Shooting > Image Quality/Rec Group 0 [3..17] (15-entry contiguous 4-row RAW menu permutation!)
    #   - Move MID 499 (0x1f3) from Group 0x15[3] -> Group 0x05[10] (6 entries)
    #   - Method 27: Move MID 169 (0x0a9) from dormant SUB 0x0596ee80[2] -> SUB 0x05925d88[3] (3 entries)
    rela_moves = {
        0x510c640: (0x592c518, 0x510c638, 0x594e548),
        0x592c5a0: (0x596b110, 0x510c650, 0x596b110),
        0x592c590: (0x596b050, 0x510c668, 0x596b050),
        0x592c5c0: (0x5960400, 0x510c680, 0x5960400),
        # Relocate MID 499: Group 0x15[3..8] -> Group 0x15[3..7] + Group 0x05[10]
        0x50ffc88: (0x5910f28, 0x50fcf20, 0x5910f28),
        0x50ffca0: (0x5914978, 0x50ffc88, 0x5914978),
        0x50ffcc0: (0x5958660, 0x50ffca8, 0x5958660),
        0x50ffcd0: (0x59072f0, 0x50ffcb8, 0x59072f0),
        0x50ffcf0: (0x5928a50, 0x50ffcd8, 0x5928a50),
        0x50ffd00: (0x5917608, 0x50ffce8, 0x5917608),
        # Method 27 + Method 30: SUB 0x05925d88 (镜头补偿) [3]->[4]; dormant SUB 0x0596ee80 [2]->SUB[3], [3]->Group 0x0a[6]
        0x5925e30: (0x594dc48, 0x5925e40, 0x594dc48),
        0x596ef18: (0x597f270, 0x5925e30, 0x597f270),
        0x596ef28: (0x5979f50, 0x50fdd20, 0x5979f50),
        **blbt_rela_moves,
        **p0_cdng_rela_moves,
    }
    # Method 33: the Frame Guides page's slot pointer and Aspect Marker's (keyed after the Group 0 permutation)
    rela_moves = chain_rela_moves(rela_moves, FRAME_GUIDES_RELA_MOVES)

    hits: dict[int, int] = {}
    const_hits: dict[int, int] = {}
    move_hits: dict[int, int] = {}
    for i, (r_off, r_type, r_add) in enumerate(struct.iter_unpack('<QQq', oldrel)):
        if r_off in rela_updates:
            exp_old = rela_updates[r_off][0]
            assert (r_type, r_add) == (1027, exp_old), f'RELA @ {r_off:#x}: ({r_type}, {r_add:#x}) != {exp_old:#x}'
            assert r_off not in hits, f'duplicate RELA @ {r_off:#x}'
            hits[r_off] = i
        elif r_off in rela_const_updates:
            exp_old = rela_const_updates[r_off][0]
            assert (r_type, r_add) == (1027, exp_old), f'RELA const @ {r_off:#x}: ({r_type}, {r_add:#x}) != {exp_old:#x}'
            assert r_off not in const_hits, f'duplicate RELA const @ {r_off:#x}'
            const_hits[r_off] = i
        elif r_off in rela_moves:
            exp_old = rela_moves[r_off][0]
            assert (r_type, r_add) == (1027, exp_old), f'RELA move @ {r_off:#x}: ({r_type}, {r_add:#x}) != {exp_old:#x}'
            assert r_off not in move_hits, f'duplicate RELA move @ {r_off:#x}'
            move_hits[r_off] = i

    assert len(hits) == len(rela_updates), set(rela_updates) - set(hits)
    assert len(const_hits) == len(rela_const_updates), set(rela_const_updates) - set(const_hits)
    assert len(move_hits) == len(rela_moves), set(rela_moves) - set(move_hits)

    for r_off, (_, sym_name, write_slot) in rela_updates.items():
        idx = hits[r_off]
        val = syms[sym_name]
        struct.pack_into('<Q', out, rela_off + idx * 24 + 16, val)
        if write_slot:
            putva(r_off, struct.pack('<Q', val))

    for r_off, (_, val, write_slot) in rela_const_updates.items():
        idx = const_hits[r_off]
        struct.pack_into('<Q', out, rela_off + idx * 24 + 16, val)
        if write_slot:
            putva(r_off, struct.pack('<Q', val))

    # Apply Setup > USB [5], [6], [7], [8] RELA moves
    for old_off, (_, new_off, new_add) in rela_moves.items():
        idx = move_hits[old_off]
        struct.pack_into('<Q', out, rela_off + idx * 24 + 0, new_off)
        struct.pack_into('<Q', out, rela_off + idx * 24 + 16, new_add)

    # Hard build-time guard: ENTIRE 0x03eb07a0..0x03ebb658 (0xaeb8 B, 5,591
    # (option_id, owner_pub_id) pairs) MUST remain 100% byte-for-byte identical
    # to mainline input appFw.so (zero exceptions)!
    opt_owner_off = va_to_off(loads, 0x03eb07a0, 0xaeb8)
    assert bytes(out[opt_owner_off:opt_owner_off + 0xaeb8]) == raw[opt_owner_off:opt_owner_off + 0xaeb8], (
        'FATAL: 0x03eb07a0..0x03ebb658 (std::map<option_id, owner_pub_id>) was mutated vs mainline input!'
    )
    assert getva(0x03eb0cf0, 8) == struct.pack('<II', 0x00aa, 0x0027), (
        'FATAL: 0x03eb0cf0 (opt 0x00aa XAVC S HD 60p owner_pub_id) corrupted!'
    )
    assert getva(0x03eb2988, 8) == struct.pack('<II', 0x043d, 0x013b), (
        'FATAL: 0x03eb2988 (opt 0x043d Pixel Shift Multi Shoot. / Shoot 16 Shots owner_pub_id) corrupted!'
    )
    assert getva(0x03eb2998, 8) == struct.pack('<II', 0x043f, 0x013e), (
        'FATAL: 0x03eb2998 (opt 0x043f NR Shooting / Off owner_pub_id) corrupted!'
    )

    # Verify .rela.dyn entry count unchanged (strictly 1,004,899; zero added/removed RELAs!)
    assert len(oldrel) == 1004899 * 24, f'Unexpected .rela.dyn entry count: {len(oldrel) // 24} != 1004899'

    output_ap.parent.mkdir(parents=True, exist_ok=True)
    final_bytes = bytes(out)
    output_ap.write_bytes(final_bytes)
    return {
        'output': str(output_ap),
        'input': chain['source_ap'],
        'input_sha256': sha256_bytes(raw),
        'output_sha256': sha256_bytes(final_bytes),
        'output_bytes': len(final_bytes),
        'rx_va': hex(RX_VA),
        'rx_bytes': len(code),
        'rx_max_bytes': RX_MAX,
        'rx_free_bytes': RX_MAX - len(code),
        'x29_fp_guardrail_passed': True,
        'rw_va': hex(RW_VA),
        'rw_bss_bytes': bss_sz,
        'branch_hooks': len(branch_hooks) + len(raw_branch_hooks),
        'rela_updates': len(rela_updates) + len(rela_const_updates) + len(rela_moves),
        'has_playback_lut': chain['has_playback_lut'],
        'opt_owner_03eb07a0_intact': True,
        'wfm2_layout_enabled': True,
        'shutter_angle_ap_enabled': True,
        'big6_home_enabled': True,
        'frame_guides_enabled': True,
        'me_dbl_fn_menu_enabled': True,
        'cine_ei_enabled': True,
        'k32_100p_enabled': True,
        's35_4k_32_enabled': True,
        'trim_aspect_fix_enabled': True,
        'raw_thumb_enabled': True,
        'raw_thumb_linked_delete_enabled': True,
        'sa07_af_enabled': True,
        'sa07_af_hooks': {
            'boot_init': '0x17379b0',
            'display_layout': '0x1c15c18',
            'ui_to_raw': '0x1c17668',
            'ctrl_select': '0x222122c',
            'ui_notify': '0x1f02684',
            'fn_icon': '0x242f2d4',
            'osd_icon': '0x242f454',
            'sw_get': '0x2e2f0f8',
            'sw_set': '0x2e35ee8',
        },
        'cdng_clip_finished_hook': {
            'fn': hex(chain['cdng_clip_finished_site'][1]),
            'bl': hex(chain['cdng_clip_finished_site'][0]),
            'hook': 'raw_thumb_on_clip_finished_hook',
            'op': 'B',
        },
        'raw_thumb_linked_delete_hooks': [
            {'pc': '0x3626020', 'orig_va': '0x1715210', 'hook': 'raw_thumb_pre_delete_hook', 'op': 'BL'},
            {'pc': '0x3626030', 'orig_va': '0x35e9bd4', 'hook': 'raw_thumb_post_delete_wait_hook', 'op': 'BL'},
        ],
        'rela_dyn_count': len(oldrel) // 24,
        'main_chain_targets': {k: hex(v) for k, v in sorted(t.items())},
        'mpr_cb_hook_pcs': [hex(pc) for pc in chain['mpr_cb_sites']],
        'dcal_pre_reg_site': hex(chain['dcal_pre_reg_site']),
        'dcal_push_site': hex(chain['dcal_push_site']),
        'dcal_reg_outlined': chain['dcal_reg_outlined'],
        'dcal_outlined_thunk': hex(chain['dcal_outlined_thunk']) if chain['dcal_reg_outlined'] else None,
        'dcal_reg_hook_site': hex(chain['dcal_reg_hook_site']),
        'cdng_prev_sites': {k: {'bl': hex(v[0]), 'fn': hex(v[1])} for k, v in sorted(chain['cdng_prev_sites'].items())},
        'lenswb_tick_bl': hex(chain['lenswb_tick_site'][0]),
        'sq_seam_sites': {k: {'bl': hex(v[0]), 'fn': hex(v[1])} for k, v in sorted(chain['sq_seam_sites'].items())},
        'sq_slot_call_sites': [
            {'pc': hex(pc), 'orig_va': hex(tgt), 'hook': sym, 'op': 'BL' if is_bl else 'B'}
            for pc, tgt, sym, is_bl in chain['sq_slot_call_sites']
        ],
        'sq_35k_hd_call_sites': [
            {'pc': hex(t['og_35k_hd_active']), 'orig_va': hex(t['og_35k_hd_active']), 'hook': 'sq_og_35k_hd_active_hook', 'op': 'B'},
            {'pc': hex(t['orig_port_og_mr_cp_pre']), 'orig_va': hex(t['orig_port_og_mr_cp_pre']), 'hook': 'sq_mr_cp_pre_entry_hook', 'op': 'B'},
            {'pc': hex(t['orig_og_movie_adapter_before_cp_format']), 'orig_va': hex(t['orig_og_movie_adapter_before_cp_format']), 'hook': 'sq_before_cp_format_entry_hook', 'op': 'B'},
            *[
                {'pc': hex(pc), 'orig_va': hex(tgt), 'hook': sym, 'op': 'BL' if is_bl else 'B'}
                for pc, tgt, sym, is_bl in chain['sq_35k_hd_call_sites']
            ],
        ],
        'sq_nm_call_sites': [
            {'pc': hex(pc), 'orig_va': hex(tgt), 'hook': sym, 'op': 'BL' if is_bl else 'B'}
            for pc, tgt, sym, is_bl in chain['sq_nm_call_sites']
        ],
        'sq_nm_extra_call_sites': [
            {'pc': hex(pc), 'orig_va': hex(tgt), 'hook': sym, 'op': 'BL' if is_bl else 'B'}
            for pc, tgt, sym, is_bl in chain['sq_nm_extra_call_sites']
        ],
        'cdng_mid34_commit_entry_hook': {
            'pc': hex(t['og_native_menu_commit']),
            'orig_va': hex(t['og_native_menu_commit']),
            'hook': 'cdng_og_native_menu_commit_entry_hook',
            'op': 'B',
        },
        'mid34_title_sids_verified': {str(k): hex(v) for k, v in sorted(expected_mid34_sids.items())},
        'ltc_manual_preset_vtable_slot': '0x59dc3a0',
        'ltc_tc_run_set_vtable_slot': '0x59dc3f0',
        'drec_ue_check_file7_hooks': [
            {'pc': '0x9307608', 'orig_va': '0x9306b2c', 'hook': 'drec_ue_check_file7_hook', 'op': 'BL'},
            {'pc': '0x930b34c', 'orig_va': '0x9306b2c', 'hook': 'drec_ue_check_file7_hook', 'op': 'BL'},
        ],
        'csnd_cadence_patches': [
            {'va': hex(va), 'orig': old_hex, 'patched': new_hex}
            for va, old_hex, new_hex in csnd_cadence_patches
        ],
        'raw_mymenu_patches': [
            {'va': hex(va), 'orig': old_hex, 'patched': new_hex}
            for va, old_hex, new_hex in raw_mymenu_patches
        ],
        'symbols': {k: hex(v) for k, v in sorted(syms.items()) if k.startswith((
            's1c_dmm62a_',
            'usb_', 'g_usb_', 'wfm2_', 'g_wfm2_', 'hsb_', 'cdng_', 'g_cdng_',
            'log_profile_', 'g_lp_', 'me_dbl_', 'g_me', 'g_ghost', 'g_banner',
            'lenswb_', 'g_lwb', 'blbt_', 'g_blbt',
            'sq_', 'g_sq_', 'ltc_', 'g_ltc', 'drec_', 'g_drec',
            'shutter_angle_', 'big6_', 'frame_guides_',
            'cine_ei_', 'g_cine_ei', 'k32_', 'g_k32', 's35_', 'g_s35', 'trim_',
            'raw_thumb_', 'g_rt', 'g_rec_busy_local',
            'sa07_', 'g_sa07_',
        ))},
    }


def _uxc_first_id(data: bytes, count: int, base: int) -> int:
    block_shift = struct.unpack_from('<H', data, 10)[0]
    if block_shift != 0:
        return 0x1E000000 + (block_shift << 13)
    for idx in range(count):
        w = struct.unpack_from('<H', data, 16 + 2 * idx)[0]
        if w != 0xFFFF:
            return struct.unpack_from('<I', data, base + 4 * w)[0] - idx
    return 0x1E000000


def parse_uxc(data: bytes) -> dict[int, str]:
    """Parse an indexed Sony UXC string bank (uxc\x07 or UXC\x00) into {public_sid: text}."""
    if len(data) < 16 or data[:4] not in (b'uxc\x07', b'UXC\x00'):
        raise ValueError(f'Unexpected UXC header: {data[:4]!r}')
    h3 = struct.unpack_from('<I', data, 12)[0]
    count = h3 & 0x1FFF
    base = 16 + ((h3 >> 11) & 0x7FFC)
    if not (0 < count <= 0x2000 and base == ((16 + 2 * count + 3) & ~3)):
        raise ValueError(f'Invalid UXC layout: count={count}, base={base}')
    first = _uxc_first_id(data, count, base)
    out: dict[int, str] = {}
    for idx in range(count):
        w = struct.unpack_from('<H', data, 16 + 2 * idx)[0]
        if w == 0xFFFF:
            continue
        start = base + 4 * w
        end = data.find(b'\x00', start + 4)
        if end < start + 4:
            raise ValueError(f'Unterminated UXC string at slot {idx}')
        stored_id = struct.unpack_from('<I', data, start)[0]
        if stored_id != first + idx:
            raise ValueError(f'UXC ID mismatch at slot {idx}: {stored_id:#x} != {first + idx:#x}')
        out[stored_id - 0x1C000000] = data[start + 4:end].decode('utf-8')
    return out


def append_uxc_strings(data: bytes, additions: dict[int, str]) -> bytes:
    """Append new string IDs to an indexed Sony UXC bank with exact libObj.so odd/even h3 encoding."""
    if len(data) < 16 or data[:4] not in (b'uxc\x07', b'UXC\x00'):
        raise ValueError(f'Unexpected UXC header: {data[:4]!r}')
    hdr_b0_12 = data[:12]
    h3 = struct.unpack_from('<I', data, 12)[0]
    count = h3 & 0x1FFF
    base = 16 + ((h3 >> 11) & 0x7FFC)
    if not (0 < count <= 0x2000 and base == ((16 + 2 * count + 3) & ~3)):
        raise ValueError(f'Invalid UXC layout: count={count}, base={base}')
    first = _uxc_first_id(data, count, base)

    records: dict[int, bytes] = {}
    for idx in range(count):
        w = struct.unpack_from('<H', data, 16 + 2 * idx)[0]
        if w == 0xFFFF:
            continue
        start = base + 4 * w
        end = data.find(b'\x00', start + 4)
        if end < start + 4:
            raise ValueError(f'Unterminated UXC string at slot {idx}')
        stored_id = struct.unpack_from('<I', data, start)[0]
        if stored_id != first + idx:
            raise ValueError(f'UXC ID mismatch at slot {idx}')
        records[idx] = data[start + 4:end]

    max_idx = count - 1
    for sid, text in sorted(additions.items()):
        stored_id = sid + 0x1C000000
        idx = stored_id - first
        if not (0 <= idx < 0x2000):
            raise ValueError(f'SID {sid:#x} maps to out-of-range slot {idx}')
        if idx in records:
            raise ValueError(f'SID {sid:#x} (slot {idx}) already occupied')
        records[idx] = text.encode('utf-8')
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
            raise ValueError(f'UXC payload overflow at slot {idx}')
        index_tbl[idx] = word_off
        rec = struct.pack('<I', first + idx) + records[idx] + b'\x00'
        rec += bytes((-len(rec)) & 3)
        payload.extend(rec)

    out = bytearray(hdr_b0_12)
    out.extend(struct.pack('<I', new_h3))
    for w in index_tbl:
        out.extend(struct.pack('<H', w))
    out.extend(bytes(new_base - len(out)))
    out.extend(payload)
    return bytes(out)


def extend_usb_uxc_bank(data: bytes, filename: str) -> bytes:
    """Append all 150 localized Stage 1C strings (0x0204E8A5..0x0204E940, sparse 0x0204E8CC..CF & 0x0204E8F1..F2)."""
    if 'simplifiedchinese' in filename:
        lang = 'sc'
    elif 'traditionalchinese' in filename:
        lang = 'tc'
    elif 'japanese' in filename:
        lang = 'ja'
    else:
        lang = 'en'
    additions = {sid: tr.get(lang, tr['en']) for sid, tr in USB_UXC_STRINGS.items()}
    return append_uxc_strings(data, additions)


def build_shared_uxc_dir(input_dir: Path, output_dir: Path) -> list[dict]:
    output_dir.mkdir(parents=True, exist_ok=True)
    files = sorted(p for p in input_dir.glob('string_*.uxc') if p.name.count('_') == 1)
    if not files:
        raise FileNotFoundError(f'No shared string_*.uxc files found in {input_dir}')
    rows = []
    for p in files:
        dst_b = extend_usb_uxc_bank(p.read_bytes(), p.name)
        (output_dir / p.name).write_bytes(dst_b)
        rows.append({'file': p.name, 'bytes': len(dst_b), 'sha256': sha256_bytes(dst_b)})
    return rows


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description='Build Stage 1C appFw.so (PH[28..29]) & 34 shared UXC banks')
    ap.add_argument('--input-appfw', type=Path, help='Baseline unified main appFw.so')
    ap.add_argument('--output-appfw', type=Path, default=Path('output/usb-ssd-recording/lib/appFw.so'))
    ap.add_argument('--main-symbols', type=Path, help='Main AP symbol JSON (ap_build.json)')
    ap.add_argument('--main-module-elf', type=Path, help='Main AP PH[26..27] unstripped module ELF (module.elf)')
    ap.add_argument('--input-uxc-dir', type=Path, help='Input directory containing shared string_*.uxc banks')
    ap.add_argument('--output-uxc-dir', type=Path, default=Path('output/usb-ssd-recording/share/app'))
    ap.add_argument('--zig', default='zig', help='Path to zig 0.14+ executable (default: zig in PATH)')
    ap.add_argument('--report', type=Path, help='Optional JSON build report path')
    args = ap.parse_args(argv)

    if not args.input_appfw and not args.input_uxc_dir:
        ap.error('Provide at least one of --input-appfw or --input-uxc-dir')

    report: dict = {'status': 'BUILT_USB_SSD_STAGE1C'}
    if args.input_appfw:
        if not args.main_symbols or not args.main_module_elf:
            ap.error('--input-appfw requires both --main-symbols and --main-module-elf')
        zig_exe = resolve_zig(args.zig)
        base_ap_raw, chain = load_main_ap_chain(args.input_appfw, args.main_symbols, args.main_module_elf)
        with tempfile.TemporaryDirectory(prefix='usb_ssd_s1c_') as tmp:
            code, bss_sz, syms = compile_stage1c_module(zig_exe, Path(tmp), chain)
            report['appFw'] = patch_appfw(code, bss_sz, syms, base_ap_raw, chain, args.output_appfw)
    if args.input_uxc_dir:
        rows = build_shared_uxc_dir(args.input_uxc_dir, args.output_uxc_dir)
        report['shared_uxc_count'] = len(rows)
        report['shared_uxc'] = rows

    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({k: v for k, v in report.items() if k != 'shared_uxc'}, ensure_ascii=False))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
