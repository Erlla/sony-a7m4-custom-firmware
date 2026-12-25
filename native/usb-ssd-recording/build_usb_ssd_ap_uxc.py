#!/usr/bin/env python3
"""Standalone CLI builder for Stage 1C appFw.so (Methods 19/20/22/23 native menus) & 34 shared UXC banks.

Layers cleanly onto a unified A7M4 main appFw.so (with 28 PHDRs @ 0x5f60000 and
MAIN_704 OpenGate / 4K60 FF / LUT / DCAL / Playback-LUT / HSB / CDNG segments)
and extends all 34 shared string_*.uxc banks with 84 localized strings:
  - 0x0204E8A5..0x0204E8BF (27 strings): Method 19 External USB-C SSD Recording
  - 0x0204E8C0..0x0204E8C7 ( 8 strings): Method 20 Real-Time Exposure Waveform V2 &
    Histogram Level Overlay (ported from Hearts-Ace/sony-a7r5-custom-firmware)
  - 0x0204E8C8..0x0204E8CB ( 4 strings): Method 22 High-Speed Continuous Burst (20/30 fps)
    (0x0204E8CC..0x0204E8CF spare)
  - 0x0204E8D0..0x0204E8F0, 0x0204E8F3..0x0204E8FE (45 strings): Method 23 Internal
    CinemaDNG 12-bit & Native RDC6 .SRAW v3 RAW Video 4-row menu
    (0x0204E8F1..0x0204E8F2 left sparse 0xFFFF)

Appends PH[28] RX (va=0x9400000, off=0x5fc0000) and PH[29] RW (va=0x9420000,
off=0x5fe0000) with zero custom OSD/popup hooks and zero added/removed .rela.dyn
entries:
  - Setup > USB (Group 0x3d @ 0x510c5a8, count 6 -> 9): MID 0x45d / 0x45c / 0x45b / 0x45e
    (preserving MID 0x461 USB Power Supply stock option array 0x3ff9070).
  - Setup > Display Option (Group 0x3a): MID 0x443 (Waveform Display) & MID 0x446
    (Level on Histogram, swapped with dormant MID 0x444).
  - Shooting > Drive Mode (Group 0x05 @ 0x050fce18): MID 0x0123 (High-Speed Burst).
  - Shooting > Image Quality/Rec (Group 0x00 @ 0x050fbfb8): contiguous 4-row Movie-only
    RAW menu (MID 154 RAW Video, MID 32 Resolution [6 opts via og_cdng_res_rows],
    MID 30 Frame Rate [5 opts], MID 72 Compression [2 active opts: Uncompressed DNG / RDC6 SRAW]).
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
HSB_DIR = HERE.parent / "high-speed-burst"
CDNG_DIR = HERE.parent / "cinemadng-raw-video"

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
    "-ffunction-sections", "-fdata-sections",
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
    "-ffunction-sections", "-fdata-sections",
    "-fvisibility=hidden",
]

LINK_FLAGS = [
    "-target", "aarch64-freestanding-none",
    "-nostdlib", "-static",
    "-Wl,-no-pie", "-Wl,--build-id=none",
]

FORBIDDEN_OBJ_RELOCS = {257, 258, 259, 311, 312, 1027}  # ABS64/32/16, GOT_PAGE/LO12, RELATIVE

# 84 localized shared UXC string IDs across Methods 19 (27), 20 (8), 22 (4), and 23 (45).
# Slots 0x0204E8CC..0x0204E8CF and 0x0204E8F1..0x0204E8F2 stay sparse 0xFFFF.
USB_UXC_STRINGS: dict[int, dict[str, str]] = {
    # Method 19: External USB-C SSD Recording (27 strings: 0x0204E8A5..0x0204E8BF)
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
    # Method 20: Waveform V2 (MID 0x0443) & Histogram Level Overlay (MID 0x0446) (8 strings: 0x0204E8C0..0x0204E8C7)
    # Ported from Hearts-Ace/sony-a7r5-custom-firmware into native A7M4 UXC banks.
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
    # Method 22: High-Speed Continuous Burst (MID 0x0123) (4 strings: 0x0204E8C8..0x0204E8CB)
    0x0204E8C8: {
        "sc": "高速连拍",
        "tc": "高速連拍",
        "ja": "高速連写",
        "en": "High-Speed Burst",
    },
    0x0204E8C9: {
        "sc": "开启后电子快门Hi+压缩RAW连拍提升至全画幅20张/秒、APS-C 30张/秒。",
        "tc": "開啟後電子快門Hi+壓縮RAW連拍提升至全片幅20張/秒、APS-C 30張/秒。",
        "ja": "電子シャッターHi+圧縮RAW連写をフルサイズ20コマ/秒、APS-C 30コマ/秒に高速化します。",
        "en": "Boosts E-Shutter Hi+ compressed RAW burst to 20 fps (FF) / 30 fps (APS-C).",
    },
    0x0204E8CA: {
        "sc": "电子快门Hi+压缩RAW连拍启用高速模式（全画幅20张/秒，APS-C 30张/秒）。",
        "tc": "電子快門Hi+壓縮RAW連拍啟用高速模式（全片幅20張/秒，APS-C 30張/秒）。",
        "ja": "電子シャッターHi+圧縮RAW連写で高速モード（フルサイズ20コマ/秒、APS-C 30コマ/秒）を有効にします。",
        "en": "Enable high-speed E-Shutter Hi+ cRAW burst (20 fps FF / 30 fps APS-C).",
    },
    0x0204E8CB: {
        "sc": "恢复原厂Hi+连拍速度（最高10张/秒）。",
        "tc": "恢復原廠Hi+連拍速度（最高10張/秒）。",
        "ja": "標準のHi+連写速度（最高10コマ/秒）に戻します。",
        "en": "Restore stock Hi+ continuous shooting speed (up to 10 fps).",
    },
    # Method 23: Internal CinemaDNG / RDC6 .SRAW v3 4-Row Movie RAW Menu (45 strings:
    # 0x0204E8D0..0x0204E8F0 and 0x0204E8F3..0x0204E8FE; 0x0204E8F1/0x0204E8F2 unused sparse)
    0x0204E8D0: {
        "sc": "RAW视频",
        "tc": "RAW影片",
        "ja": "RAW動画",
        "en": "RAW Video",
    },
    0x0204E8D1: {
        "sc": "开启后使用机内12-bit CinemaDNG序列录制（配同步16-bit WAV音频与2000Hz陀螺仪数据），并锁定常规视频格式设置。",
        "tc": "開啟後使用機內12-bit CinemaDNG序列錄製（配同步16-bit WAV音訊與2000Hz陀螺儀資料），並鎖定常規影片格式設定。",
        "ja": "機内12-bit CinemaDNG連番記録（16-bit WAV音声・2000Hzジャイロ対応）を有効にし、通常の動画設定をロックします。",
        "en": "Enables internal 12-bit CinemaDNG recording (with 16-bit WAV audio and 2000 Hz gyro) and locks standard movie settings.",
    },
    0x0204E8D2: {
        "sc": "关",
        "tc": "關",
        "ja": "切",
        "en": "Off",
    },
    0x0204E8D3: {
        "sc": "关闭RAW视频录制并恢复原厂文件格式、动态影像、S&Q、代理与APS-C设置。",
        "tc": "關閉RAW影片錄製並恢復原廠檔案格式、動態影像、S&Q、代理與APS-C設定。",
        "ja": "RAW動画記録をオフにし、通常の動画設定・S&Q・プロキシ・APS-C設定に戻します。",
        "en": "Disables RAW Video recording and restores all stock movie format, S&Q, proxy, and APS-C settings.",
    },
    0x0204E8D4: {
        "sc": "开",
        "tc": "開",
        "ja": "入",
        "en": "On",
    },
    0x0204E8D5: {
        "sc": "开启机内12-bit CinemaDNG RAW视频录制；下方可独立设置分辨率、帧率与压缩比，按录制键开始或停止。",
        "tc": "開啟機內12-bit CinemaDNG RAW影片錄製；下方可獨立設定解析度、影格率與壓縮比，按錄製鍵開始或停止。",
        "ja": "機内12-bit CinemaDNG RAW動画記録を有効にします。下の項目で解像度・フレームレート・圧縮方式を設定し、RECボタンで開始/停止します。",
        "en": "Enables internal 12-bit CinemaDNG RAW video; configure resolution, frame rate, and compression below, then press REC.",
    },
    0x0204E8D6: {
        "sc": "RAW视频开启时不可更改。",
        "tc": "RAW影片開啟時無法變更。",
        "ja": "RAW動画がオンのときは変更できません。",
        "en": "Unavailable while RAW Video\nis enabled.",
    },
    0x0204E8D7: {
        "sc": "请在常规动态影像模式下设置RAW视频。",
        "tc": "請在常規動態影像模式下設定RAW影片。",
        "ja": "通常の動画モードでRAW動画を設定してください。",
        "en": "RAW Video can only be configured\nin standard Movie mode.",
    },
    0x0204E8D8: {
        "sc": "请先开启RAW视频。",
        "tc": "請先開啟RAW影片。",
        "ja": "先にRAW動画をオンにしてください。",
        "en": "Enable RAW Video first.",
    },
    0x0204E8D9: {
        "sc": "RAW视频分辨率",
        "tc": "RAW影片解析度",
        "ja": "RAW動画解像度",
        "en": "RAW Video Resolution",
    },
    0x0204E8DA: {
        "sc": "选择机内CinemaDNG RAW视频的传感器读取区域与输出分辨率。",
        "tc": "選擇機內CinemaDNG RAW影片的感光元件讀取區域與輸出解析度。",
        "ja": "機内CinemaDNG RAW動画のセンサー読み出し領域と出力解像度を選択します。",
        "en": "Selects the sensor readout area and output resolution for internal CinemaDNG RAW video.",
    },
    0x0204E8DB: {"sc": "2.3K 16:9", "tc": "2.3K 16:9", "ja": "2.3K 16:9", "en": "2.3K 16:9"},
    0x0204E8DC: {
        "sc": "全画幅2334×1314无裁切16:9 12-bit RAW机内录制（约9.29ms果冻读取时间）。",
        "tc": "全片幅2334×1314無裁切16:9 12-bit RAW機內錄製（約9.29ms果凍讀取時間）。",
        "ja": "フルサイズ2334×1314ノンクロップ16:9 12-bit RAW記録（読み出し約9.29ms）。",
        "en": "Full-frame 2334x1314 uncropped 16:9 12-bit RAW recording (~9.29 ms readout).",
    },
    0x0204E8DD: {"sc": "3.5K OG 3:2", "tc": "3.5K OG 3:2", "ja": "3.5K OG 3:2", "en": "3.5K OG 3:2"},
    0x0204E8DE: {
        "sc": "全画幅3504×2336原生3:2片门全开12-bit RAW机内录制（约11.85ms读取；无压缩DNG支持24/25/30/50p，60p需RDC6压缩）。",
        "tc": "全片幅3504×2336原生3:2片門全開12-bit RAW機內錄製（約11.85ms讀取；無壓縮DNG支援24/25/30/50p，60p需RDC6壓縮）。",
        "ja": "フルサイズ3504×2336 3:2オープンゲート12-bit RAW記録（読み出し約11.85ms；非圧縮DNGは24/25/30/50p、60pはRDC6圧縮専用）。",
        "en": "Full-frame 3504x2336 3:2 Open Gate 12-bit RAW (~11.85 ms readout; DNG: 24/25/30/50p, 60p requires RDC6).",
    },
    0x0204E8DF: {"sc": "S35 4.6K 16:9", "tc": "S35 4.6K 16:9", "ja": "S35 4.6K 16:9", "en": "S35 4.6K 16:9"},
    0x0204E8E0: {
        "sc": "APS-C/Super 35mm 4672×2628点对点16:9 RAW录制（仅支持RDC6压缩，约13.42ms读取时间，支持24p/25p/30p/50p/60p）。",
        "tc": "APS-C/Super 35mm 4672×2628點對點16:9 RAW錄製（僅支援RDC6壓縮，約13.42ms讀取時間，支援24p/25p/30p/50p/60p）。",
        "ja": "APS-C/Super 35mm 4672×2628 16:9 RAW記録（RDC6圧縮専用・読み出し約13.42ms・24p/25p/30p/50p/60p対応）。",
        "en": "APS-C/Super 35mm 4672x2628 1:1 16:9 RAW recording (RDC6 only, ~13.42 ms readout, 24p/25p/30p/50p/60p).",
    },
    0x0204E8E1: {
        "sc": "RAW视频帧率",
        "tc": "RAW影片影格率",
        "ja": "RAW動画フレームレート",
        "en": "RAW Video Frame Rate",
    },
    0x0204E8E2: {
        "sc": "选择RAW视频录制帧率（随机身NTSC/PAL制式自动显示24p/30p/60p或25p/50p）。",
        "tc": "選擇RAW影片錄製影格率（隨機身NTSC/PAL制式自動顯示24p/30p/60p或25p/50p）。",
        "ja": "RAW動画の記録フレームレートを選択します（NTSC時は24p/30p/60p、PAL時は25p/50pを表示）。",
        "en": "Selects RAW video recording frame rate (24p/30p/60p in NTSC or 25p/50p in PAL).",
    },
    0x0204E8E3: {"sc": "24p", "tc": "24p", "ja": "24p", "en": "24p"},
    0x0204E8E4: {
        "sc": "以23.98p（24000/1001 fps，NTSC）录制CinemaDNG RAW视频。",
        "tc": "以23.98p（24000/1001 fps，NTSC）錄製CinemaDNG RAW影片。",
        "ja": "23.98p（24000/1001 fps・NTSC）でCinemaDNG RAW動画を記録します。",
        "en": "Records CinemaDNG RAW video at 23.98p (24000/1001 fps, NTSC).",
    },
    0x0204E8E5: {"sc": "25p", "tc": "25p", "ja": "25p", "en": "25p"},
    0x0204E8E6: {
        "sc": "以25.00p（PAL）录制CinemaDNG RAW视频。",
        "tc": "以25.00p（PAL）錄製CinemaDNG RAW影片。",
        "ja": "25.00p（PAL）でCinemaDNG RAW動画を記録します。",
        "en": "Records CinemaDNG RAW video at 25.00p (PAL).",
    },
    0x0204E8E7: {"sc": "30p", "tc": "30p", "ja": "30p", "en": "30p"},
    0x0204E8E8: {
        "sc": "以29.97p（30000/1001 fps，NTSC）录制CinemaDNG RAW视频。",
        "tc": "以29.97p（30000/1001 fps，NTSC）錄製CinemaDNG RAW影片。",
        "ja": "29.97p（30000/1001 fps・NTSC）でCinemaDNG RAW動画を記録します。",
        "en": "Records CinemaDNG RAW video at 29.97p (30000/1001 fps, NTSC).",
    },
    0x0204E8E9: {"sc": "50p", "tc": "50p", "ja": "50p", "en": "50p"},
    0x0204E8EA: {
        "sc": "以50.00p（PAL）高帧率录制RAW视频（需高速存储卡或USB SSD）。",
        "tc": "以50.00p（PAL）高影格率錄製RAW影片（需高速記憶卡或USB SSD）。",
        "ja": "50.00p（PAL）ハイフレームレートでRAW動画を記録します（高速カードまたはUSB SSD推奨）。",
        "en": "Records RAW video at 50.00p (PAL; fast media or USB SSD recommended).",
    },
    0x0204E8EB: {"sc": "60p", "tc": "60p", "ja": "60p", "en": "60p"},
    0x0204E8EC: {
        "sc": "以59.94p（60000/1001 fps，NTSC）高帧率录制RAW视频（需高速存储卡或USB SSD）。",
        "tc": "以59.94p（60000/1001 fps，NTSC）高影格率錄製RAW影片（需高速記憶卡或USB SSD）。",
        "ja": "59.94p（60000/1001 fps・NTSC）ハイフレームレートでRAW動画を記録します（高速カードまたはUSB SSD推奨）。",
        "en": "Records RAW video at 59.94p (60000/1001 fps, NTSC; fast media or USB SSD recommended).",
    },
    0x0204E8ED: {
        "sc": "RAW压缩比",
        "tc": "RAW壓縮比",
        "ja": "RAW圧縮方式",
        "en": "RAW Compression",
    },
    0x0204E8EE: {
        "sc": "选择RAW视频压缩方式：12-bit无压缩（CinemaDNG）或RDC6压缩（.SRAW v3全分辨率）。",
        "tc": "選擇RAW影片壓縮方式：12-bit無壓縮（CinemaDNG）或RDC6壓縮（.SRAW v3全解析度）。",
        "ja": "RAW動画の圧縮方式を選択します：12-bit非圧縮（CinemaDNG）、またはRDC6圧縮（.SRAW v3全解像度）。",
        "en": "Selects RAW encoding: 12-bit Uncompressed (CinemaDNG) or RDC6 (.SRAW v3, all resolutions).",
    },
    0x0204E8EF: {
        "sc": "无压缩 (DNG)",
        "tc": "無壓縮 (DNG)",
        "ja": "非圧縮 (DNG)",
        "en": "Uncompressed (DNG)",
    },
    0x0204E8F0: {
        "sc": "原生12-bit无压缩CinemaDNG序列封装，最高兼容性，码率最高。",
        "tc": "原生12-bit無壓縮CinemaDNG序列封裝，最高相容性，位元率最高。",
        "ja": "ネイティブ12-bit非圧縮CinemaDNG記録。最大の互換性を保ちますがデータ量も最大です。",
        "en": "Native 12-bit uncompressed CinemaDNG for maximum compatibility and highest bitrate.",
    },
    # Slots 0x0204E8F1 / 0x0204E8F2 intentionally left sparse (0xFFFF).
    0x0204E8F3: {
        "sc": "RDC6压缩 (SRAW)",
        "tc": "RDC6壓縮 (SRAW)",
        "ja": "RDC6圧縮 (SRAW)",
        "en": "RDC6 (SRAW)",
    },
    0x0204E8F4: {
        "sc": "Sony硬件RDC6压缩（.SRAW v3，每像素1字节），解锁4.6K/5.8K/7K全分辨率录制（可用配套工具转为CinemaDNG）。",
        "tc": "Sony硬體RDC6壓縮（.SRAW v3，每像素1位元組），解鎖4.6K/5.8K/7K全解析度錄製（可用配套工具轉為CinemaDNG）。",
        "ja": "SonyハードウェアRDC6圧縮（.SRAW v3・1B/px）。4.6K/5.8K/7K全解像度記録を解放（付属ツールでCinemaDNG変換可）。",
        "en": "Sony HW RDC6 compression (.SRAW v3, 1 B/px); unlocks 4.6K/5.8K/7K resolutions (convert to CinemaDNG via companion tool).",
    },
    0x0204E8F5: {"sc": "5.8K 1.2x", "tc": "5.8K 1.2x", "ja": "5.8K 1.2x", "en": "5.8K 1.2x"},
    0x0204E8F6: {
        "sc": "1.2x裁切5760×3240 16:9 RDC6 RAW机内录制（仅支持RDC6压缩与PAL制式50p）。",
        "tc": "1.2x裁切5760×3240 16:9 RDC6 RAW機內錄製（僅支援RDC6壓縮與PAL制式50p）。",
        "ja": "1.2倍クロップ5760×3240 16:9 RDC6 RAW記録（RDC6圧縮・PAL 50p専用）。",
        "en": "1.2x crop 5760x3240 16:9 RDC6 RAW recording (RDC6 compression & PAL 50p only).",
    },
    0x0204E8F7: {"sc": "7K FF 16:9", "tc": "7K FF 16:9", "ja": "7K FF 16:9", "en": "7K FF 16:9"},
    0x0204E8F8: {
        "sc": "全画幅7040×3960 16:9点对点RDC6 RAW机内录制（仅支持RDC6压缩，支持24p/25p/30p）。",
        "tc": "全片幅7040×3960 16:9點對點RDC6 RAW機內錄製（僅支援RDC6壓縮，支援24p/25p/30p）。",
        "ja": "フルサイズ7040×3960 16:9ドットバイドットRDC6 RAW記録（RDC6圧縮専用・24p/25p/30p対応）。",
        "en": "Full-frame 7040x3960 1:1 16:9 RDC6 RAW recording (RDC6 only, 24p/25p/30p).",
    },
    0x0204E8F9: {"sc": "7K 3:2 OG", "tc": "7K 3:2 OG", "ja": "7K 3:2 OG", "en": "7K 3:2 OG"},
    0x0204E8FA: {
        "sc": "全画幅7040×4688原生3:2片门全开RDC6 RAW机内录制（仅支持RDC6压缩，支持24p/25p）。",
        "tc": "全片幅7040×4688原生3:2片門全開RDC6 RAW機內錄製（僅支援RDC6壓縮，支援24p/25p）。",
        "ja": "フルサイズ7040×4688 3:2オープンゲートRDC6 RAW記録（RDC6圧縮専用・24p/25p対応）。",
        "en": "Full-frame 7040x4688 native 3:2 Open Gate RDC6 RAW recording (RDC6 only, 24p/25p).",
    },
    0x0204E8FB: {
        "sc": "此分辨率仅支持RDC6压缩模式。",
        "tc": "此解析度僅支援RDC6壓縮模式。",
        "ja": "この解像度はRDC6圧縮モード専用です。",
        "en": "This resolution requires RDC6\ncompression mode.",
    },
    0x0204E8FC: {
        "sc": "5.8K仅支持PAL制式50p。",
        "tc": "5.8K僅支援PAL制式50p。",
        "ja": "5.8KはPAL方式50p専用です。",
        "en": "5.8K 1.2x supports PAL 50p only.",
    },
    0x0204E8FD: {
        "sc": "当前分辨率不支持此帧率。",
        "tc": "目前解析度不支援此影格率。",
        "ja": "現在の解像度ではこのフレームレートは使用できません。",
        "en": "This frame rate is not supported\nfor the current RAW resolution.",
    },
    0x0204E8FE: {
        "sc": "无压缩(DNG)下3.5K OG不支持60p，请使用PAL 50p或RDC6压缩。",
        "tc": "無壓縮(DNG)下3.5K OG不支援60p，請使用PAL 50p或RDC6壓縮。",
        "ja": "非圧縮(DNG)の3.5K OGは60p非対応です。PAL 50pまたはRDC6圧縮を使用してください。",
        "en": "3.5K OG DNG does not support 60p.\nUse PAL 50p or RDC6 (SRAW).",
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
    """Append the 84 localized Methods 19/20/22/23 strings (0x0204E8A5..0x0204E8FE, sparse 0x0204E8CC..CF & 0x0204E8F1..F2)."""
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


def discover_chain_targets(
    raw: bytes,
    ef,
    loads: list[tuple[int, int, int]],
    main_symbols_path: Path | None = None,
) -> tuple[dict[str, int], list[int]]:
    """Resolve PH[26] mainline chain targets from input appFw.so and optional ap_build.json."""
    def get_u32(va: int) -> int:
        return struct.unpack("<I", raw[va_to_off(loads, va, 4):va_to_off(loads, va, 4) + 4])[0]

    rela = ef.get_section_by_name(".rela.dyn")
    rela_map = {}
    for r_off, r_type, r_add in struct.iter_unpack("<QQq", rela.data()):
        if r_off in (0x5886690, 0x5886668, 0x59788D8, 0x5916030) and r_type == 1027:
            rela_map[r_off] = r_add

    chain: dict[str, int] = {
        "main_inhibit_caution_get_data": decode_branch_target(get_u32(0x1922420), 0x1922420),
        "main_inhibit_caution_clear": rela_map.get(0x5886668, 0x1922274),
        "main_dcal_menu_commit_bypass": decode_branch_target(get_u32(0x50BBEC4), 0x50BBEC4),
        "main_custcl_disabled_caution": decode_branch_target(get_u32(0x1C0EC78), 0x1C0EC78),
        "main_update_rec_frame_lcd": decode_branch_target(get_u32(0x0218E5D8), 0x0218E5D8),
        "main_update_rec_frame_evf": decode_branch_target(get_u32(0x0219A1A8), 0x0219A1A8),
        "main_toggle_super_35mm": decode_branch_target(get_u32(0x02598514), 0x02598514),
        "main_set_super_35mm": decode_branch_target(get_u32(0x025CA0C0), 0x025CA0C0),
        "main_rec_start_entry": decode_branch_target(get_u32(0x0271A6A8), 0x0271A6A8),
        "main_rec_start_entry_alt": decode_branch_target(get_u32(0x0272EB4C), 0x0272EB4C),
        "main_rec_start_guard_43": decode_branch_target(get_u32(0x024F1824), 0x024F1824),
        "main_rec_start_guard_44": decode_branch_target(get_u32(0x024F17F8), 0x024F17F8),
        "main_rec_start_guard_45": decode_branch_target(get_u32(0x024F17CC), 0x024F17CC),
        "main_leaf_00ac_disabled": rela_map.get(0x59788D8, 0x1C7B248),
        "main_leaf_00af_disabled": rela_map.get(0x5916030, 0x1C7BB00),
    }
    if 0x5886690 in rela_map and rela_map[0x5886690] != chain["main_inhibit_caution_get_data"]:
        raise ValueError(
            f"Inconsistent inhibit_caution_get_data: branch={chain['main_inhibit_caution_get_data']:#x} "
            f"vs vtable={rela_map[0x5886690]:#x}"
        )

    if main_symbols_path is not None:
        meta = json.loads(main_symbols_path.read_text(encoding="utf-8"))
        raw_syms = meta.get("symbols", meta)
        msyms = {k: (int(v, 16) if isinstance(v, str) else int(v)) for k, v in raw_syms.items()}
        for dst_k, src_k in (
            ("main_trace_mpr_callback", "port_trace_mpr_callback"),
            ("main_cp_power_suspend", "og_cp_power_suspend"),
            ("ap_hsb_get_mode", "ap_hsb_get_mode"),
            ("ap_hsb_get_flags", "ap_hsb_get_flags"),
            ("ap_hsb_set_mode", "ap_hsb_set_mode"),
            ("ap_cdng_menu_get_mode", "ap_cdng_menu_get_mode"),
            ("ap_cdng_menu_set_mode", "ap_cdng_menu_set_mode"),
            ("ap_cdng_menu_commit", "ap_cdng_menu_commit"),
            ("ap_cdng_menu_is_disabled", "ap_cdng_menu_is_disabled"),
            ("ap_cdng_sub_menu_is_disabled", "ap_cdng_sub_menu_is_disabled"),
            ("ap_cdng_res_get", "ap_cdng_res_get"),
            ("ap_cdng_res_set", "ap_cdng_res_set"),
            ("ap_cdng_res_commit", "ap_cdng_res_commit"),
            ("ap_cdng_fps_get", "ap_cdng_fps_get"),
            ("ap_cdng_fps_set", "ap_cdng_fps_set"),
            ("ap_cdng_fps_commit", "ap_cdng_fps_commit"),
            ("ap_cdng_comp_get", "ap_cdng_comp_get"),
            ("ap_cdng_comp_set", "ap_cdng_comp_set"),
            ("ap_cdng_comp_commit", "ap_cdng_comp_commit"),
            ("ap_cdng_option_disabled_reason", "ap_cdng_option_disabled_reason"),
            ("og_cdng_res_rows", "og_cdng_res_rows"),
            ("ap_cdng_want_apsc_val", "ap_cdng_want_apsc_val"),
            ("ap_cdng_interlock_active", "ap_cdng_interlock_active"),
            ("ap_cdng_should_block_stock_rec", "ap_cdng_should_block_stock_rec"),
            ("ap_cdng_should_block_mpr_rec_cmd", "ap_cdng_should_block_mpr_rec_cmd"),
            ("ap_cdng_is_recording", "ap_cdng_is_recording"),
            ("ap_cdng_on_rec_trigger", "ap_cdng_on_rec_trigger"),
        ):
            if src_k in msyms:
                chain[dst_k] = msyms[src_k]

    # Locate the 4 MPR recording-callback BL sites inside PH[26]
    mpr_sites: list[int] = []
    if "main_trace_mpr_callback" in chain:
        ph26 = ef.get_segment(26).header
        ph26_va = ph26["p_vaddr"]
        ph26_bytes = raw[ph26["p_offset"]:ph26["p_offset"] + ph26["p_filesz"]]
        want_mov = {
            0x528200E1: 0x1007,
            0x52820141: 0x100A,
            0x52820621: 0x1031,
            0x528200C1: 0x1006,
        }
        found: dict[int, int] = {}
        tgt = chain["main_trace_mpr_callback"]
        for off in range(4, len(ph26_bytes), 4):
            w = struct.unpack_from("<I", ph26_bytes, off)[0]
            if (w & 0xFC000000) == 0x94000000:
                pc = ph26_va + off
                if decode_branch_target(w, pc) == tgt:
                    prev_w = struct.unpack_from("<I", ph26_bytes, off - 4)[0]
                    if prev_w in want_mov:
                        found[want_mov[prev_w]] = pc
        if set(found) == {0x1007, 0x100A, 0x1031, 0x1006}:
            mpr_sites = [found[ev] for ev in (0x1007, 0x100A, 0x1031, 0x1006)]
    if not mpr_sites:
        chain.setdefault("main_trace_mpr_callback", 0x1922274)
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
        # Method 22 HSB MenuDB leaf anchor
        "hsb_menu_0123_leaf_va": 0x0592A4F8,
        # Method 23 CDNG 4-row MenuDB & interlock bindings
        "stock_rec_272e738_cont": 0x0272E73C,
        "stock_lcd_rec_stby_cont": 0x0218846C,
        "stock_is_item_disabled_direct": 0x01C0E334,
        "stock_leaf_0022_disabled": 0x01C83604,
        "stock_sub_0023_disabled": 0x01C835CC,
        "stock_sub_004b_disabled": 0x01C7E3BC,
        "stock_leaf_00ad_disabled": 0x01C7B47C,
        "stock_leaf_00ae_disabled": 0x01C7B32C,
        "stock_submenu_caution_cont": 0x01C0EC1C,
        "cdng_menu_commit_skip_ret": 0x01C15604,
        "cdng_menu_009a_leaf_va": 0x05929CB8,
        "cdng_menu_0020_leaf_va": 0x059145B8,
        "cdng_menu_001e_leaf_va": 0x0590A898,
        "cdng_menu_0048_leaf_va": 0x05911228,
        "stock_leaf_0022_addr": 0x0594DF48,
        "stock_sub_0023_addr": 0x05937460,
        "stock_sub_004b_addr": 0x05940218,
        "stock_sub_00ab_addr": 0x05953E48,
        "stock_leaf_00ac_addr": 0x05978830,
        "stock_leaf_00ad_addr": 0x0597A3D0,
        "stock_leaf_00ae_addr": 0x059770A0,
        "stock_leaf_00af_addr": 0x05915F88,
        **chain_targets,
    }

    ld_lines = [
        "ENTRY(usb_menu_045d_get)",
        "SECTIONS {",
        f"  . = {RX_VA:#x};",
        f"  .text {RX_VA:#x} : {{ *(.text*) *(.rodata*) }}",
        f'  ASSERT(. <= {RX_VA + RX_MAX:#x}, "stage1c RX overflow")',
        f"  . = {RW_VA:#x};",
        f"  .bss {RW_VA:#x} (NOLOAD) : {{ *(.bss*) *(COMMON) }}",
        f'  ASSERT(. <= {RW_VA + RW_MAX:#x}, "stage1c RW overflow")',
        "  /DISCARD/ : { *(.eh_frame*) *(.comment*) *(.note*) }",
        "}",
        "prev_menu_commit_bypass = usb_menu_commit_bypass;",
        "prev_leaf_disabled_caution = usb_leaf_disabled_caution_hook;",
        "prev_inhibit_caution_get_data = usb_inhibit_caution_get_data_hook;",
        "prev_inhibit_caution_clear = usb_inhibit_caution_clear_hook;",
    ]
    for sym, addr in sorted(bindings.items()):
        ld_lines.append(f"{sym} = {addr:#x};")
    ld_path.write_text("\n".join(ld_lines) + "\n", encoding="utf-8")

    compile_units = [
        (HERE / "usb_ssd_ap.c", "usb_ssd_ap.c", COMPILE_FLAGS, HERE),
        (HERE / "usb_ssd_hooks.S", "usb_ssd_hooks.S", COMPILE_FLAGS, HERE),
        (WFM2_DIR / "wfm2_ap.c", "wfm2_ap.c", WFM2_COMPILE_FLAGS, WFM2_DIR),
        (WFM2_DIR / "wfm2_ap_hooks.S", "wfm2_ap_hooks.S", WFM2_COMPILE_FLAGS, WFM2_DIR),
        (HSB_DIR / "hsb_menu_hooks.c", "hsb_menu_hooks.c", COMPILE_FLAGS, HSB_DIR),
        (CDNG_DIR / "cdng_menu_hooks.c", "cdng_menu_hooks.c", COMPILE_FLAGS, CDNG_DIR),
        (CDNG_DIR / "cdng_menu_hooks.S", "cdng_menu_hooks.S", COMPILE_FLAGS, CDNG_DIR),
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

    gc_roots = [
        "cdng_inhibit_caution_get_data_hook", "cdng_inhibit_caution_clear_hook",
        "cdng_leaf_disabled_caution_hook", "cdng_submenu_disabled_caution_hook",
        "cdng_menu_commit_bypass", "usb_trace_mpr_callback_hook",
        "usb_is_supported_hook", "usb_is_visible_hook",
        "usb_get_menu_value_text_hook", "usb_media_other_open_screen_hook",
        "usb_power_off_run_hook", "usb_power_on_run_hook", "usb_power_off_cancel_run_hook",
        "wfm2_ap_on_notify", "wfm2_ap_setup_entry", "wfm2_ap_update_entry",
        "wfm2_evf_hist_disp_hook", "wfm2_lcd_hist_disp_hook", "wfm2_val_081b",
        "cdng_toggle_super_35mm_hook", "cdng_set_super_35mm_hook",
        "cdng_rec_start_entry_hook", "cdng_rec_start_entry_alt_hook",
        "cdng_rec_start_guard_43_hook", "cdng_rec_start_guard_44_hook",
        "cdng_rec_start_guard_45_hook", "cdng_rec_start_272e738_hook",
        "cdng_update_rec_frame_lcd_hook", "cdng_update_rec_frame_evf_hook",
        "cdng_lcd_rec_stby_hook",
        "usb_leaf_1113_disabled", "usb_leaf_1120_disabled", "usb_leaf_1121_disabled",
        "usb_menu_045d_get", "usb_menu_045d_set", "usb_menu_045d_commit", "usb_menu_045d_disabled",
        "usb_menu_045c_get", "usb_menu_045c_set", "usb_menu_045c_commit", "usb_menu_045c_disabled",
        "usb_menu_045b_get", "usb_menu_045b_set", "usb_menu_045b_commit", "usb_menu_045b_disabled",
        "usb_menu_045e_get", "usb_menu_045e_set", "usb_menu_045e_commit", "usb_menu_045e_disabled",
        "hsb_menu_0123_get", "hsb_menu_0123_set", "hsb_menu_0123_commit", "hsb_menu_0123_disabled",
        "cdng_menu_009a_get", "cdng_menu_009a_set", "cdng_menu_009a_commit", "cdng_menu_009a_disabled",
        "cdng_menu_0020_get", "cdng_menu_0020_set", "cdng_menu_0020_commit", "cdng_menu_0020_disabled",
        "cdng_menu_001e_get", "cdng_menu_001e_set", "cdng_menu_001e_commit", "cdng_menu_001e_disabled",
        "cdng_menu_0048_get", "cdng_menu_0048_set", "cdng_menu_0048_commit", "cdng_menu_0048_disabled",
        "cdng_is_item_disabled_direct_hook",
        "cdng_leaf_0022_disabled", "cdng_sub_0023_disabled", "cdng_sub_004b_disabled",
        "cdng_leaf_00ac_disabled", "cdng_leaf_00ad_disabled", "cdng_leaf_00ae_disabled",
        "cdng_leaf_00af_disabled",
    ]
    cmd = [
        zig_exe, "cc", *LINK_FLAGS,
        "-Wl,-e,usb_menu_045d_get",
        "-Wl,--gc-sections",
        *[f"-Wl,-u,{s}" for s in gc_roots],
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


def patch_appfw(
    input_ap: Path,
    output_ap: Path,
    zig_exe: str,
    work_dir: Path,
    *,
    main_symbols_path: Path | None = None,
) -> dict:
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
    chain_targets, mpr_sites = discover_chain_targets(raw, ef, loads, main_symbols_path=main_symbols_path)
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

    # 2d. MID 0x45e (USB Link Speed, exclusive options @ 0x405fbf0; keeps MID 0x461 0x3ff9070 stock)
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

    # 2e. Method 20: Setup > Display Option (Group 0x3a): Waveform V2 (MID 0x0443) & Level on Histogram (MID 0x0446)
    assert getva(0x059147F8, 4) == struct.pack("<I", 0x0204E599)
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
        putva(opt_va + 0x10, struct.pack("<I", new_h))
        putva(opt_va + 0x6A, b"\x01\x00")

    assert getva(0x0510BE38, 16) == struct.pack("<QQ", 0x0444, 0x0592FF70)
    assert getva(0x0510C010, 16) == struct.pack("<QQ", 0x0446, 0x059489F8)
    putva(0x0510BE38, struct.pack("<I", 0x0446))
    putva(0x0510C010, struct.pack("<I", 0x0444))
    putva(0x03EBD87C, struct.pack("<I", 0x3B))
    putva(0x03EBD88C, struct.pack("<I", 0x3A))
    putva(0x03EB29C4, struct.pack("<I", 0x140))
    putva(0x03EB29D4, struct.pack("<I", 0x13F))

    assert getva(0x059489F8, 4) == struct.pack("<I", 0x021C6D92)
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
        putva(opt_va + 0x08, struct.pack("<I", new_t))
        putva(opt_va + 0x10, struct.pack("<I", new_h))
        putva(opt_va + 0x34, struct.pack("<I", new_raw))
        putva(opt_va + 0x6A, b"\x01\x00")

    # 2f. Method 22: Shooting > Drive Mode (Group 0x05) — MID 0x0123 High-Speed Burst
    hsb_data_patches = (
        (0x0592A4F8, "a2641c02", "c8e80402"),
        (0x0592A504, "a3641c02", "c9e80402"),
        (0x0592A54A, "0000", "0100"),
        (0x0592A54C, "07000000", "02000000"),
        (0x04019C78, "37a90002", "24a00002"),
        (0x04019C80, "eee70402", "cae80402"),
        (0x04019CA4, "00000000", "01000000"),
        (0x04019CDA, "0000", "0100"),
        (0x04019CE4, "93031200", "86101200"),
        (0x04019CF8, "81a90002", "0fa00002"),
        (0x04019D00, "f3e70402", "cbe80402"),
        (0x04019D24, "01000000", "00000000"),
        (0x04019D5A, "0000", "0100"),
        (0x04019D64, "94031200", "86101200"),
    )
    for va, old_hex, new_hex in hsb_data_patches:
        assert getva(va, len(old_hex) // 2) == bytes.fromhex(old_hex), f"HSB patch @ {va:#x}"
        putva(va, bytes.fromhex(new_hex))

    # 2g. Method 23: Shooting > Image Quality/Rec (Group 0x00) — 4-Row Contiguous RAW Menu (MID 154/32/30/72)
    assert getva(0x050FBFB8, 16) == struct.pack("<IIQ", 0, 0x0200606E, 29)
    p0_old_rows = [
        (28, 0x590E988, 0), (29, 0x590AA18, 0), (30, 0x590A898, 0), (31, 0x5914738, 0),
        (32, 0x59145B8, 0), (33, 0x5936990, 0), (34, 0x594DF48, 0), (35, 0, 0x5937460),
        (72, 0x5911228, 0), (73, 0x5936C90, 0), (74, 0x5921068, 0), (75, 0, 0x5940218),
        (117, 0, 0x590F408), (120, 0, 0x595C8A0), (154, 0x5929CB8, 0),
    ]
    p0_new_rows = [
        (28, 0x590E988, 0), (29, 0x590AA18, 0), (31, 0x5914738, 0), (33, 0x5936990, 0),
        (34, 0x594DF48, 0), (35, 0, 0x5937460), (73, 0x5936C90, 0), (74, 0x5921068, 0),
        (75, 0, 0x5940218), (154, 0x5929CB8, 0), (32, 0x59145B8, 0), (30, 0x590A898, 0),
        (72, 0x5911228, 0), (117, 0, 0x590F408), (120, 0, 0x595C8A0),
    ]
    p0_base = 0x050FBFC8 + 3 * 24
    assert getva(p0_base, 15 * 24) == b"".join(struct.pack("<3Q", *r) for r in p0_old_rows)
    putva(p0_base, b"".join(struct.pack("<3Q", *r) for r in p0_new_rows))
    p0_old_pos = {m: (p0_base + idx * 24 + (8 if lp else 16), lp or sp) for idx, (m, lp, sp) in enumerate(p0_old_rows)}
    p0_new_pos = {m: (p0_base + idx * 24 + (8 if lp else 16), lp or sp) for idx, (m, lp, sp) in enumerate(p0_new_rows)}
    p0_cdng_rela_moves = {
        p0_old_pos[m][0]: (p0_old_pos[m][1], p0_new_pos[m][0], p0_new_pos[m][1])
        for m in p0_old_pos
    }

    assert getva(0x03FEC070, 4) == struct.pack("<I", 0x289), "MID 181 boundary guard"
    cdng_data_patches = (
        # Row 1: MID 154 RAW Video
        (0x05929CB8, "1e6e1c02", "d0e80402"),
        (0x05929CC4, "e76d1c02", "d1e80402"),
        (0x05929CD8, "d4000000", "ed020000"),
        (0x05929CDC, "d4000000", "cf040000"),
        (0x05929D0A, "0000", "0100"),
        (0x05929D0C, "03000000", "02000000"),
        (0x05929D18, "574b0002", "ffffffff"),
        (0x0402C878, "24a00002", "d2e80402"),
        (0x0402C880, "e26d1c02", "d3e80402"),
        (0x0402C890, "584b0002594b0002", "ffffffffffffffff"),
        (0x0402C8DA, "0000", "0100"),
        (0x0402C8E4, "0b021200", "86101200"),
        (0x0402C8F8, "0fa00002", "d4e80402"),
        (0x0402C900, "e96d1c02", "d5e80402"),
        (0x0402C910, "554b0002564b0002", "ffffffffffffffff"),
        (0x0402C95A, "0000", "0100"),
        (0x0402C964, "0c021200", "86101200"),
        # Row 2: MID 32 RAW Video Resolution (6 opts via og_cdng_res_rows)
        (0x059145B8, "8fa30002", "d9e80402"),
        (0x059145C4, "4f6c1c02", "dae80402"),
        (0x059145DC, "d4000000", "cf040000"),
        (0x059145E0, "01000100", "00010100"),
        (0x059145E4, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x0591460A, "0000", "0100"),
        (0x0591460C, "04000000", "06000000"),
        (0x05914618, "e90d0002", "ffffffff"),
        (0x0591461C, "1e050000cc3f0000", "50050000214e0000"),
        (0x03FEBE78, "03a00002", "dbe80402"),
        (0x03FEBE80, "56e10402", "dce80402"),
        (0x03FEBE8C, "01000000", "00010000"),
        (0x03FEBEA8, "1e050000", "50050000"),
        (0x03FEBEB4, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FEBEDA, "0000", "0100"),
        (0x03FEBEE4, "20001200", "86101200"),
        (0x03FEBEF8, "03a00002", "dde80402"),
        (0x03FEBF00, "57e10402", "dee80402"),
        (0x03FEBF0C, "01000000", "00010000"),
        (0x03FEBF28, "1e050000", "50050000"),
        (0x03FEBF34, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FEBF5A, "0000", "0100"),
        (0x03FEBF64, "21001200", "86101200"),
        (0x03FEBF78, "03a00002", "dfe80402"),
        (0x03FEBF80, "58e10402", "e0e80402"),
        (0x03FEBF8C, "01000000", "00010000"),
        (0x03FEBFA8, "1e050000", "50050000"),
        (0x03FEBFB4, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FEBFDA, "0000", "0100"),
        (0x03FEBFE4, "22001200", "f8ff1200"),
        (0x03FEBFF8, "a86c1c02", "f5e80402"),
        (0x03FEC000, "9e6c1c02", "f6e80402"),
        (0x03FEC00C, "01000000", "00010000"),
        (0x03FEC028, "1e050000", "50050000"),
        (0x03FEC05A, "0000", "0100"),
        (0x03FEC064, "23001200", "f7ff1200"),
        # Row 3: MID 30 RAW Video Frame Rate (5 opts)
        (0x0590A898, "90a30002", "e1e80402"),
        (0x0590A8A4, "506c1c02", "e2e80402"),
        (0x0590A8BC, "d4000000", "cf040000"),
        (0x0590A8C0, "01000100", "00010100"),
        (0x0590A8C4, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x0590A8EA, "0000", "0100"),
        (0x0590A8F8, "d5160002", "ffffffff"),
        (0x0590A8FC, "1c050000ca3f0000", "51050000214e0000"),
        (0x03FDCCF8, "28a400026d0a0002", "e3e80402ffffffff"),
        (0x03FDCD00, "0a800002", "e4e80402"),
        (0x03FDCD0C, "01000000", "00010000"),
        (0x03FDCD10, "3f05000286090002", "ffffffffffffffff"),
        (0x03FDCD20, "00000000000000001c050000", "e20200000100000051050000"),
        (0x03FDCD34, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FDCD5A, "0000", "0100"),
        (0x03FDCD64, "17001200", "86101200"),
        (0x03FDCD78, "15a000026e0a0002", "e5e80402ffffffff"),
        (0x03FDCD80, "0b800002", "e6e80402"),
        (0x03FDCD8C, "01000000", "00010000"),
        (0x03FDCD90, "3d05000282090002", "ffffffffffffffff"),
        (0x03FDCDA0, "00000000010000001c050000", "de0200000200000051050000"),
        (0x03FDCDB4, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FDCDDA, "0000", "0100"),
        (0x03FDCDE4, "18001200", "f4ff1200"),
        (0x03FDCDF8, "5ca200026f0a0002", "e7e80402ffffffff"),
        (0x03FDCE00, "0c800002", "e8e80402"),
        (0x03FDCE0C, "01000000", "00010000"),
        (0x03FDCE10, "3e05000285090002", "ffffffffffffffff"),
        (0x03FDCE20, "00000000020000001c050000", "e20200000300000051050000"),
        (0x03FDCE34, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FDCE5A, "0000", "0100"),
        (0x03FDCE64, "19001200", "f3ff1200"),
        (0x03FDCE78, "26a40002bc260002", "e9e80402ffffffff"),
        (0x03FDCE80, "516c1c02", "eae80402"),
        (0x03FDCE8C, "01000000", "00010000"),
        (0x03FDCE90, "bd260002be260002", "ffffffffffffffff"),
        (0x03FDCEA0, "00000000030000001c050000", "de0200000400000051050000"),
        (0x03FDCEB4, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FDCEDA, "0000", "0100"),
        (0x03FDCEE4, "1a001200", "f2ff1200"),
        (0x03FDCEF8, "d7a00002", "ebe80402"),
        (0x03FDCF00, "d7a00002", "ece80402"),
        (0x03FDCF0C, "01000000", "00010000"),
        (0x03FDCF20, "14000000040000001c050000", "e20200000500000051050000"),
        (0x03FDCF34, "0000000001000000000001000000000001000100010000000000010001000000000000000000", "00" * 38),
        (0x03FDCF5A, "0000", "0100"),
        (0x03FDCF64, "1b001200", "f1ff1200"),
        # Row 4: MID 72 RAW Compression (2 active opts: opt[0] Uncompressed DNG & opt[2] RDC6 SRAW; opt[1] stays hidden)
        (0x05911228, "58a20002", "ede80402"),
        (0x05911234, "58a20002", "eee80402"),
        (0x0591127A, "0000", "0100"),
        (0x03FE6DF8, "62a80002", "efe80402"),
        (0x03FE6E00, "58a20002", "f0e80402"),
        (0x03FE6E5A, "0000", "0100"),
        (0x03FE6E64, "f1001200", "86101200"),
        (0x03FE6EF8, "26a90002", "f3e80402"),
        (0x03FE6F00, "58a20002", "f4e80402"),
        (0x03FE6F5A, "0000", "0100"),
        (0x03FE6F64, "f3001200", "86101200"),
    )
    for va, old_hex, new_hex in cdng_data_patches:
        assert getva(va, len(old_hex) // 2) == bytes.fromhex(old_hex), f"CDNG patch @ {va:#x}"
        putva(va, bytes.fromhex(new_hex))
    assert getva(0x03FEC070, 4) == struct.pack("<I", 0x289), "MID 181 boundary corrupted"
    assert getva(0x01C0699C, 4) == bytes.fromhex("2100c0f2")
    putva(0x01C0699C, bytes.fromhex("1f2003d5"))  # Clear MID 32 bit in is_still_image_size_option

    # 3. Branch & raw instruction hooks
    branch_hooks: list[tuple[int, int, str, bool]] = [
        (0x1922420, chain_targets["main_inhibit_caution_get_data"], "cdng_inhibit_caution_get_data_hook", False),
        (0x1C0EC78, chain_targets["main_custcl_disabled_caution"], "cdng_leaf_disabled_caution_hook", False),
        (0x50BBEC4, chain_targets["main_dcal_menu_commit_bypass"], "cdng_menu_commit_bypass", False),
        (0x1C14CB0, 0x1C03EC4, "usb_is_supported_hook", True),
        (0x1C14B90, 0x1C0EFD4, "usb_is_visible_hook", True),
        (0x1C14770, 0x1C07FD0, "usb_get_menu_value_text_hook", True),
        (0x1BA8E2C, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x1BA8FAC, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x1BA9178, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x1BA92F0, 0x1B97D78, "usb_media_other_open_screen_hook", True),
        (0x35C1490, 0x17151A0, "wfm2_ap_on_notify", True),
        (0x2598514, chain_targets["main_toggle_super_35mm"], "cdng_toggle_super_35mm_hook", True),
        (0x25CA0C0, chain_targets["main_set_super_35mm"], "cdng_set_super_35mm_hook", True),
        (0x271A6A8, chain_targets["main_rec_start_entry"], "cdng_rec_start_entry_hook", True),
        (0x271A734, chain_targets["main_rec_start_entry"], "cdng_rec_start_entry_hook", True),
        (0x271A81C, chain_targets["main_rec_start_entry"], "cdng_rec_start_entry_hook", True),
        (0x271A914, chain_targets["main_rec_start_entry"], "cdng_rec_start_entry_hook", True),
        (0x272EB4C, chain_targets["main_rec_start_entry_alt"], "cdng_rec_start_entry_alt_hook", True),
        (0x24F1824, chain_targets["main_rec_start_guard_43"], "cdng_rec_start_guard_43_hook", False),
        (0x24F17F8, chain_targets["main_rec_start_guard_44"], "cdng_rec_start_guard_44_hook", False),
        (0x24F17CC, chain_targets["main_rec_start_guard_45"], "cdng_rec_start_guard_45_hook", False),
        (0x218E5D8, chain_targets["main_update_rec_frame_lcd"], "cdng_update_rec_frame_lcd_hook", True),
        (0x219A1A8, chain_targets["main_update_rec_frame_evf"], "cdng_update_rec_frame_evf_hook", True),
    ]
    for pc in mpr_sites:
        branch_hooks.append((pc, chain_targets["main_trace_mpr_callback"], "usb_trace_mpr_callback_hook", True))

    for pc, exp_tgt, sym_name, link in branch_hooks:
        w = struct.unpack("<I", getva(pc, 4))[0]
        actual_tgt = decode_branch_target(w, pc)
        assert actual_tgt == exp_tgt, f"Hook @ {pc:#x}: expected {exp_tgt:#x}, got {actual_tgt:#x}"
        putva(pc, encode_branch(pc, syms[sym_name], link))

    raw_branch_hooks: list[tuple[int, str, str, bool]] = [
        (0x018856FC, "fd7bbba9", "wfm2_ap_setup_entry", False),
        (0x018857D4, "010841f9", "wfm2_ap_update_entry", False),
        (0x0218538C, "0100018b", "wfm2_evf_hist_disp_hook", False),
        (0x02195FE4, "010c018b", "wfm2_lcd_hist_disp_hook", False),
        (0x01C0EC18, "01600091", "cdng_submenu_disabled_caution_hook", False),
        (0x0272E738, "fd7bb7a9", "cdng_rec_start_272e738_hook", False),
        (0x02188468, "002845b9", "cdng_lcd_rec_stby_hook", False),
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
        0x5886690: (chain_targets["main_inhibit_caution_get_data"], "cdng_inhibit_caution_get_data_hook"),
        0x5886668: (chain_targets["main_inhibit_caution_clear"], "cdng_inhibit_caution_clear_hook"),
        0x59CD9F8: (0x34B84B0, "usb_power_off_run_hook"),
        0x59CDB10: (0x34BA5C0, "usb_power_on_run_hook"),
        0x59CDAC0: (0x34BA328, "usb_power_off_cancel_run_hook"),
        0x58F7B10: (0x1C07FD0, "usb_get_menu_value_text_hook"),
        0x58F86C0: (0x1C07FD0, "usb_get_menu_value_text_hook"),
        0x5618398: (0x294FF0C, "wfm2_val_081b"),
        0x56183C8: (0x294FF0C, "wfm2_val_081b"),
        0x592A570: (0x1C752B4, "hsb_menu_0123_get"),
        0x592A578: (0x1CA56A0, "hsb_menu_0123_set"),
        0x592A580: (0x1CD3558, "hsb_menu_0123_commit"),
        0x592A5A0: (0x1C750F4, "hsb_menu_0123_disabled"),
        0x5929D30: (0x1C38FA8, "cdng_menu_009a_get"),
        0x5929D38: (0x1CA18E0, "cdng_menu_009a_set"),
        0x5929D40: (0x1CD2F98, "cdng_menu_009a_commit"),
        0x5929D60: (0x1C7C0BC, "cdng_menu_009a_disabled"),
        0x5914630: (0x1C83B7C, "cdng_menu_0020_get"),
        0x5914638: (0x1CCB218, "cdng_menu_0020_set"),
        0x5914640: (0x1CD2E98, "cdng_menu_0020_commit"),
        0x5914660: (0x1C83A64, "cdng_menu_0020_disabled"),
        0x590A910: (0x1C35CF4, "cdng_menu_001e_get"),
        0x590A918: (0x1CCADF8, "cdng_menu_001e_set"),
        0x590A920: (0x1CD2E18, "cdng_menu_001e_commit"),
        0x590A940: (0x1C83D04, "cdng_menu_001e_disabled"),
        0x59112A0: (0x1C81144, "cdng_menu_0048_get"),
        0x59112A8: (0x1CA104C, "cdng_menu_0048_set"),
        0x59112B0: (0x1CD2F58, "cdng_menu_0048_commit"),
        0x59112D0: (0x1C81064, "cdng_menu_0048_disabled"),
        0x58F8348: (0x1C0E334, "cdng_is_item_disabled_direct_hook"),
        0x58F8EF8: (0x1C0E334, "cdng_is_item_disabled_direct_hook"),
        0x594DFF0: (0x1C83604, "cdng_leaf_0022_disabled"),
        0x5937490: (0x1C835CC, "cdng_sub_0023_disabled"),
        0x5940248: (0x1C7E3BC, "cdng_sub_004b_disabled"),
        0x59788D8: (chain_targets["main_leaf_00ac_disabled"], "cdng_leaf_00ac_disabled"),
        0x597A478: (0x1C7B47C, "cdng_leaf_00ad_disabled"),
        0x5977148: (0x1C7B32C, "cdng_leaf_00ae_disabled"),
        0x5916030: (chain_targets["main_leaf_00af_disabled"], "cdng_leaf_00af_disabled"),
    }
    rela_const_updates = {
        0x5960458: (0x3FF9070, 0x405FBF0),
        0x510BE40: (0x592FF70, 0x59489F8),
        0x510C018: (0x59489F8, 0x592FF70),
        0x5914628: (0x1C9DB2C, 0x1C9EFBC),
        0x590A908: (0x1C9DB30, 0x1C9EFBC),
        0x5914610: (0x3FEBE70, chain_targets["og_cdng_res_rows"]),
    }
    rela_moves = {
        0x510C640: (0x592C518, 0x510C638, 0x594E548),
        0x592C5A0: (0x596B110, 0x510C650, 0x596B110),
        0x592C590: (0x596B050, 0x510C668, 0x596B050),
        0x592C5C0: (0x5960400, 0x510C680, 0x5960400),
        **p0_cdng_rela_moves,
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
    ap = argparse.ArgumentParser(description="Build Stage 1C appFw.so & 34 shared UXC banks (Methods 19/20/22/23)")
    ap.add_argument("--input-appfw", type=Path, help="Baseline unified main appFw.so")
    ap.add_argument("--output-appfw", type=Path, default=Path("output/usb-ssd-recording/lib/appFw.so"))
    ap.add_argument("--main-symbols", type=Path, help="Optional JSON symbol map from unified main AP build (ap_build.json)")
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
            report["appFw"] = patch_appfw(
                args.input_appfw, args.output_appfw, zig_exe, Path(tmp),
                main_symbols_path=args.main_symbols,
            )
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
