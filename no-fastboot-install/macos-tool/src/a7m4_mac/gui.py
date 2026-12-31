"""M4 Camera Tool 1.04 — Apple Silicon macOS Desktop UI (Windows 1.04 UI parity).

Matches Erlla's official Windows 1.04 layout, botanical sage-green & white palette,
2-step Flash tab (with version presets + dat4/p1 backup dropdowns), USB Streaming
Backup tab, and collapsible log drawer — while adding macOS Apple Silicon safety
controls (Read-Only / Dry-Run / Live Write, OUTCOME_UNKNOWN latch, 60s USB Stability
Test, BODYDATA.DAT verifier tab, and instant English / 中文 switching).
"""
from __future__ import annotations

from pathlib import Path
import queue
import subprocess
import tkinter as tk
from tkinter import filedialog, messagebox, ttk
import traceback

from . import __version__
from .gui_bridge import GuiBridge, list_local_backups
from .logging_utils import default_data_root

# Exact Erlla Windows 1.04 botanical sage-green & crisp-white palette
BG = "#f3f5f1"
WHITE = "#ffffff"
SUBCARD = "#f8faf7"
BORDER = "#d4ddd0"
INK = "#203b2d"
MUTED = "#627367"
GREEN = "#28654f"
GREEN_ACTIVE = "#345f4a"
SOFT_GREEN = "#e7ede3"
SOFT_GREEN_ACTIVE = "#d7e2d1"
WARN = "#9b5b17"
BLUE_BG = "#e5f0eb"
TROUGH = "#dce3d8"
ERR_BG = "#fef2f2"
ERR_BORDER = "#dc2626"
ERR_TEXT = "#991b1b"

STRINGS: dict[str, dict[str, str]] = {
    "en": {
        "win_title": f"M4 Camera Tool 1.04 (macOS Apple Silicon)",
        "header_title": "M4 Camera Tool 1.04",
        "mac_badge": "macOS Apple Silicon",
        "mode_label": "Safety Mode:",
        "mode_ro": "Read-Only",
        "mode_dry": "Dry-Run",
        "mode_live": "Live Write",
        "lang_btn": "中文",
        "enter_service": "Enter Service Mode",
        "restore_usb": "Restore USB",
        "tab_flash": "  Flash (1. Version → 2. Bypass)  ",
        "tab_backup": "  Backup (USB Streaming)  ",
        "tab_verify": "  Verify BODYDATA.DAT  ",
        "s1_title": "Step 1: Set Version (/setting/updater/dat4)",
        "s1_cur_default": "Current version: enter Service Mode to read",
        "s1_desc": "Recommended: 6.00 (lower than 6.01+ custom builds and official 6.02). Original version is automatically backed up to backups/body_<id>/ first.",
        "s1_target": "Target version:",
        "s1_btn": "Step 1: Set Version",
        "s1_restore_lbl": "Restore from backup:",
        "s1_restore_btn": "Restore Version",
        "s2_title": "Step 2: Updater Bypass (/dev/cnflasha1 4-site patch)",
        "s2_status_default": "Status: waiting to inspect / patch",
        "s2_desc": "Automatically backs up the full 25.1 MB stock p1 and checks compatibility first (0 writes if incompatible), patches VerifySignature / isVersionOK / both chkFirmInfo_before gates, and runs full independent readback verification.",
        "s2_btn": "Step 2: Patch Updater (p1)",
        "s2_inspect": "Check p1 Status",
        "s2_restore_lbl": "Restore p1 backup:",
        "s2_restore_sel": "Restore Selected",
        "s2_restore_file": "Browse File…",
        "flash_hint": "After Step 1 & Step 2 succeed in Live Write mode: click 'Restore USB' at the top → unplug USB and power-cycle the camera once (shows 6.00) → run Setup → Setup Option → Version → Software Update on the camera to install BODYDATA.DAT from SD Slot 1.",
        "bkp_title": "USB Streaming Partition Backup to Mac",
        "bkp_desc": "Reuses the active Service Mode session to stream partitions in 256 KiB chunks (< 1 MiB camera RAM), cross-checks each partition against the camera's own SHA-256 hash, and saves .sha256 sidecar files.",
        "bkp_dir_lbl": "Save Folder:",
        "bkp_dir_default": "Default (auto-grouped by camera body ID)",
        "bkp_choose": "Choose Folder…",
        "bkp_refresh": "Refresh Partitions",
        "bkp_key": "USB Backup Key Partitions (p1+p2+p8)",
        "bkp_sel": "USB Backup Selected",
        "bkp_stability": "60s USB Stability Test",
        "col_name": "Partition",
        "col_size": "Size",
        "col_mount": "Mount",
        "col_desc": "Description",
        "ver_title": "Verify BODYDATA.DAT Before Flashing (100% Read-Only)",
        "ver_desc": "Checks SHA-256 fingerprint, Sony A7 IV model ID (UDID), built-in Sony UFU CRC-32 checksum, and warns about macOS ._BODYDATA.DAT junk files on your SD card.",
        "ver_path_lbl": "File or SD Card:",
        "ver_pick_file": "Pick File…",
        "ver_pick_dir": "Pick SD Folder…",
        "ver_sha_lbl": "Expected SHA-256:",
        "ver_sha_hint": "(optional for official 6.02)",
        "ver_run": "Verify Selected",
        "ver_auto": "Auto-Find Camera SD Card",
        "ver_none": "No BODYDATA.DAT checked yet.",
        "ready_summary": "Ready: connect camera in USB Mass Storage (MSC) mode and click 'Enter Service Mode'.",
        "show_log": "Show Log",
        "hide_log": "Hide Log",
        "open_records": "Open Backups & Data Folder",
        "export_diag": "Export Safe Diagnostics…",
        "check_usb": "Check Mac & USB",
        "footer_note": "Top 'Enter Service Mode' & 'Restore USB' stay independently available (5s keepalive + sleep guard active).",
        "status_offline": "● Not in Service Mode ({mode}) — 'Enter Service Mode' & 'Restore USB' ready",
        "status_online": "● Service Mode ONLINE ({mode}{body}{ver}{parts}) — ready for Backup or Flash",
        "latch_msg": "SAFETY LOCK ACTIVE (OUTCOME_UNKNOWN): A previous write lost USB connection. Further writes are blocked. Keep the camera powered on and click 'Check p1 Status' (read-only) to verify flash state.",
    },
    "zh": {
        "win_title": "M4 相机工具 1.04 (macOS Apple Silicon)",
        "header_title": "M4 相机工具 1.04",
        "mac_badge": "macOS Apple Silicon",
        "mode_label": "安全模式：",
        "mode_ro": "只读模式",
        "mode_dry": "演练模式",
        "mode_live": "实写模式",
        "lang_btn": "EN",
        "enter_service": "进入服务模式",
        "restore_usb": "恢复 USB",
        "tab_flash": "  刷写（1.改版本号 → 2.免签）  ",
        "tab_backup": "  备份（USB 流式备份）  ",
        "tab_verify": "  校验 BODYDATA.DAT  ",
        "s1_title": "第一步：修改版本号（/setting/updater/dat4）",
        "s1_cur_default": "当前版本：进入服务模式后自动读取",
        "s1_desc": "推荐设为 6.00（低于 6.01+ 自定义包与 6.02 官方包），写入前自动备份原版本至 backups/body_<指纹>/。",
        "s1_target": "目标版本：",
        "s1_btn": "第一步：修改版本号",
        "s1_restore_lbl": "从备份恢复版本：",
        "s1_restore_btn": "恢复此版本",
        "s2_title": "第二步：免签（/dev/cnflasha1 四点免签跨版本放行）",
        "s2_status_default": "状态：待检测 / 待写入",
        "s2_desc": "写入前自动完整流式备份 25.1 MB 原厂 p1 并检查兼容性（不兼容 0 写入）；修补 VerifySignature / isVersionOK / 两处 chkFirmInfo_before，并立即独立完整回读校验。",
        "s2_btn": "第二步：写入免签补丁",
        "s2_inspect": "检测 p1 状态",
        "s2_restore_lbl": "还原 p1 备份：",
        "s2_restore_sel": "还原所选",
        "s2_restore_file": "选文件还原…",
        "flash_hint": "在实写模式完成第一步与第二步后：点击顶部「恢复 USB」→ 拔线并重启相机一次（刷新显示 6.00）→ 在相机「设置 → 设置选项 → 版本 → 软件更新」手动安装卡槽 1 根目录的 BODYDATA.DAT。",
        "bkp_title": "USB 流式分区备份到电脑",
        "bkp_desc": "复用当前在线的服务模式，以 256 KiB 分块流式读回（相机内存占用 < 1 MiB），自动核对全分区 SHA-256 并保存 .sha256 校验文件。",
        "bkp_dir_lbl": "保存目录：",
        "bkp_dir_default": "默认（按机身指纹自动分目录）",
        "bkp_choose": "选择目录…",
        "bkp_refresh": "刷新分区列表",
        "bkp_key": "USB 备份关键分区 (p1+p2+p8)",
        "bkp_sel": "USB 备份选中分区",
        "bkp_stability": "60 秒 USB 稳定性测试",
        "col_name": "分区名",
        "col_size": "大小",
        "col_mount": "挂载点",
        "col_desc": "说明",
        "ver_title": "刷写前校验 BODYDATA.DAT（100% 只读）",
        "ver_desc": "校验 SHA-256 指纹、索尼 A7 IV 机型标识（UDID）、索尼内置 UFU CRC-32 校验码，并检测 SD 卡根目录 macOS 隐藏文件 ._BODYDATA.DAT。",
        "ver_path_lbl": "文件或 SD 卡：",
        "ver_pick_file": "选择文件…",
        "ver_pick_dir": "选择 SD 目录…",
        "ver_sha_lbl": "期望 SHA-256：",
        "ver_sha_hint": "（官方 6.02 可留空）",
        "ver_run": "校验所选文件",
        "ver_auto": "自动检测相机 SD 卡",
        "ver_none": "尚未校验 BODYDATA.DAT。",
        "ready_summary": "就绪：请先将相机设为 USB 大容量存储模式并点击「进入服务模式」。",
        "show_log": "查看日志",
        "hide_log": "隐藏日志",
        "open_records": "打开数据/备份目录",
        "export_diag": "导出脱敏诊断包…",
        "check_usb": "检测 Mac 与 USB",
        "footer_note": "顶部「进入服务模式」与「恢复 USB」全程独立可用（已启用 5 秒保活与防休眠）。",
        "status_offline": "● 未进入服务模式（{mode}）— 顶部「进入服务模式」与「恢复 USB」随时可用",
        "status_online": "● 已进入服务模式（{mode}{body}{ver}{parts}）— 可直接备份或刷写",
        "latch_msg": "安全锁定已激活（OUTCOME_UNKNOWN）：上一次写入时 USB 断连，已禁止继续写入。请保持相机开机并先点击只读「检测 p1 状态」核实状态。",
    },
}


def format_bytes(size: int) -> str:
    if size >= 1024**3:
        return f"{size / (1024**3):.2f} GiB"
    if size >= 1024**2:
        return f"{size / (1024**2):.1f} MiB"
    if size >= 1024:
        return f"{size / 1024:.1f} KiB"
    return f"{size} B"


class A7M4MacApp:
    """macOS Apple Silicon Desktop UI matching Erlla's Windows 1.04 layout & palette."""

    def __init__(self, root: tk.Tk, bridge: GuiBridge | None = None, *, lang: str = "en"):
        self.root = root
        self.bridge = bridge or GuiBridge()
        self.lang = lang if lang in STRINGS else "en"
        self.closed = False
        self._poll_id = None
        self.log_open = False

        self.partitions: list[dict] = []
        self.body_tag = ""
        self.current_version = ""
        self.p1_label = ""
        self.custom_backup_dir: str | None = None
        self.local_backups: dict = {"root": "", "p1": [], "p1_default": None, "dat4": [], "other": []}
        self._p1_list_body: str | None = None

        root.title(self._t("win_title"))
        root.configure(bg=BG)
        root.geometry("900x760")
        root.minsize(780, 640)
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.report_callback_exception = self._on_tk_exception

        self._setup_styles()
        self._build_ui()
        self._load_local_backups_sync()
        self._refresh_controls()
        self._poll_events()

        # Passive read-only Mac + IOKit USB check on startup (0 camera commands)
        self.bridge.run_doctor()

    def _t(self, key: str) -> str:
        return STRINGS[self.lang][key]

    def _on_tk_exception(self, exc_type, exc_val, exc_tb) -> None:
        tb_text = "".join(traceback.format_exception(exc_type, exc_val, exc_tb))
        self.bridge.log_event("TK_ERROR", f"Unhandled GUI error: {exc_val}", level="ERROR", traceback=tb_text)
        self._append_log(f"[GUI ERROR] {exc_val}")
        self.summary_var.set(f"GUI error: {exc_val}")
        if not self.log_open:
            self.toggle_log()

    def _setup_styles(self) -> None:
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        font_body = ("SF Pro Text", 12)
        font_bold = ("SF Pro Text", 12, "bold")
        font_small = ("SF Pro Text", 11)
        font_mono = ("Menlo", 11)

        style.configure("TNotebook", background=BG, borderwidth=0)
        style.configure(
            "TNotebook.Tab",
            background=SOFT_GREEN,
            foreground=INK,
            padding=(16, 8),
            font=font_bold,
            borderwidth=0,
        )
        style.map(
            "TNotebook.Tab",
            background=[("selected", WHITE)],
            foreground=[("selected", GREEN)],
        )

        # Primary Forest Green button (matches Windows 1.04 #28654f)
        style.configure(
            "Primary.TButton",
            background=GREEN,
            foreground=WHITE,
            relief="flat",
            borderwidth=0,
            padding=(16, 8),
            font=font_bold,
        )
        style.map(
            "Primary.TButton",
            background=[("active", GREEN_ACTIVE), ("disabled", "#9cb3a8")],
            foreground=[("disabled", "#eef3f0")],
        )

        # Secondary Soft Sage button (matches Windows 1.04 #e7ede3)
        style.configure(
            "Secondary.TButton",
            background=SOFT_GREEN,
            foreground=INK,
            relief="flat",
            borderwidth=0,
            padding=(14, 7),
            font=font_bold,
        )
        style.map(
            "Secondary.TButton",
            background=[("active", SOFT_GREEN_ACTIVE), ("disabled", "#eef1ec")],
            foreground=[("disabled", "#9aa89f")],
        )

        # Small preset / inline button
        style.configure(
            "Preset.TButton",
            background=SOFT_GREEN,
            foreground=INK,
            relief="flat",
            borderwidth=0,
            padding=(9, 4),
            font=font_mono,
        )
        style.map(
            "Preset.TButton",
            background=[("active", SOFT_GREEN_ACTIVE), ("disabled", "#eef1ec")],
            foreground=[("disabled", "#9aa89f")],
        )

        # Subtle flat footer button
        style.configure(
            "Link.TButton",
            background=BG,
            foreground=INK,
            relief="flat",
            borderwidth=0,
            padding=(8, 4),
            font=font_small,
        )
        style.map("Link.TButton", background=[("active", SOFT_GREEN)])

        style.configure("M4.Horizontal.TProgressbar", troughcolor=TROUGH, background=GREEN, thickness=8)

        style.configure(
            "Treeview",
            background=WHITE,
            fieldbackground=WHITE,
            foreground=INK,
            rowheight=26,
            bordercolor=BORDER,
            font=font_small,
        )
        style.configure(
            "Treeview.Heading",
            background=SOFT_GREEN,
            foreground=INK,
            relief="flat",
            font=font_bold,
        )
        style.map("Treeview", background=[("selected", GREEN)], foreground=[("selected", WHITE)])

        style.configure("TCombobox", fieldbackground=WHITE, background=SOFT_GREEN, foreground=INK)

    def _build_ui(self) -> None:
        self.outer = tk.Frame(self.root, bg=BG, padx=20, pady=14)
        self.outer.pack(fill="both", expand=True)

        # ---- Top Header + Independent Service Mode & Restore USB Bar ----
        header = tk.Frame(self.outer, bg=WHITE, padx=16, pady=12, highlightbackground=BORDER, highlightthickness=1)
        header.pack(fill="x", pady=(0, 12))

        top_row = tk.Frame(header, bg=WHITE)
        top_row.pack(fill="x")

        title_wrap = tk.Frame(top_row, bg=WHITE)
        title_wrap.pack(side="left")
        self.header_title_lbl = tk.Label(
            title_wrap,
            text=self._t("header_title"),
            font=("SF Pro Display", 16, "bold"),
            bg=WHITE,
            fg=INK,
        )
        self.header_title_lbl.pack(side="left")
        self.mac_badge_lbl = tk.Label(
            title_wrap,
            text=self._t("mac_badge"),
            font=("SF Pro Text", 10, "bold"),
            bg=BLUE_BG,
            fg=GREEN,
            padx=8,
            pady=2,
        )
        self.mac_badge_lbl.pack(side="left", padx=(10, 0))

        right_top = tk.Frame(top_row, bg=WHITE)
        right_top.pack(side="right")

        self.mode_lbl = tk.Label(right_top, text=self._t("mode_label"), font=("SF Pro Text", 11, "bold"), bg=WHITE, fg=MUTED)
        self.mode_lbl.pack(side="left", padx=(0, 6))
        self.mode_var = tk.StringVar(value=self.bridge.safety_mode)
        self.mode_rbs: dict[str, tk.Radiobutton] = {}
        for val, key in (("read_only", "mode_ro"), ("dry_run", "mode_dry"), ("live", "mode_live")):
            rb = tk.Radiobutton(
                right_top,
                text=self._t(key),
                value=val,
                variable=self.mode_var,
                command=self._on_mode_change,
                bg=WHITE,
                fg=WARN if val == "live" else INK,
                selectcolor=WHITE,
                activebackground=WHITE,
                activeforeground=INK,
                font=("SF Pro Text", 11, "bold" if val == "live" else "normal"),
            )
            rb.pack(side="left", padx=(0, 6))
            self.mode_rbs[val] = rb

        self.lang_btn = ttk.Button(right_top, text=self._t("lang_btn"), style="Preset.TButton", command=self.toggle_language)
        self.lang_btn.pack(side="left", padx=(6, 0))

        ctrl_row = tk.Frame(header, bg=WHITE)
        ctrl_row.pack(fill="x", pady=(10, 0))

        self.enter_btn = ttk.Button(ctrl_row, text=self._t("enter_service"), style="Primary.TButton", command=self._enter_service)
        self.enter_btn.pack(side="left")
        self.restore_btn = ttk.Button(ctrl_row, text=self._t("restore_usb"), style="Secondary.TButton", command=self._recover_usb)
        self.restore_btn.pack(side="left", padx=(10, 0))

        # Aliases matching Windows simple_app.py tests/conventions
        self.primary = self.enter_btn
        self.restore = self.restore_btn

        self.status_var = tk.StringVar(value="")
        self.status_lbl = tk.Label(
            ctrl_row,
            textvariable=self.status_var,
            font=("SF Pro Text", 11, "bold"),
            bg=WHITE,
            fg=MUTED,
            anchor="w",
        )
        self.status_lbl.pack(side="left", padx=(16, 0), fill="x", expand=True)

        # Hidden-by-default OUTCOME_UNKNOWN safety banner
        self.latch_banner = tk.Frame(self.outer, bg=ERR_BG, padx=14, pady=8, highlightbackground=ERR_BORDER, highlightthickness=1)
        self.latch_text = tk.StringVar(value=self._t("latch_msg"))
        tk.Label(
            self.latch_banner,
            textvariable=self.latch_text,
            bg=ERR_BG,
            fg=ERR_TEXT,
            font=("SF Pro Text", 11, "bold"),
            wraplength=830,
            justify="left",
        ).pack(anchor="w")

        # ---- Main Notebook: Matches Windows 1.04 tab order (Flash -> Backup -> Verify) ----
        self.notebook = ttk.Notebook(self.outer)
        self.notebook.pack(fill="both", expand=True)

        self.tab_flash = tk.Frame(self.notebook, bg=WHITE, padx=20, pady=16)
        self.tab_backup = tk.Frame(self.notebook, bg=WHITE, padx=20, pady=16)
        self.tab_verify = tk.Frame(self.notebook, bg=WHITE, padx=20, pady=16)
        self.notebook.add(self.tab_flash, text=self._t("tab_flash"))
        self.notebook.add(self.tab_backup, text=self._t("tab_backup"))
        self.notebook.add(self.tab_verify, text=self._t("tab_verify"))

        self._build_flash_tab()
        self._build_backup_tab()
        self._build_verify_tab()

        # ---- Bottom Progress, Result & Collapsible Log (exact Windows 1.04 layout) ----
        status_card = tk.Frame(self.outer, bg=WHITE, padx=16, pady=10, highlightbackground=BORDER, highlightthickness=1)
        status_card.pack(fill="x", pady=(10, 0))

        self.summary_var = tk.StringVar(value=self._t("ready_summary"))
        tk.Label(
            status_card,
            textvariable=self.summary_var,
            font=("SF Pro Text", 11, "bold"),
            bg=WHITE,
            fg=INK,
            anchor="w",
            justify="left",
        ).pack(fill="x")

        prog_row = tk.Frame(status_card, bg=WHITE)
        prog_row.pack(fill="x", pady=(6, 0))
        self.bar = ttk.Progressbar(prog_row, mode="determinate", maximum=100, style="M4.Horizontal.TProgressbar")
        self.bar.pack(side="left", fill="x", expand=True)
        self.progress_var = tk.StringVar(value="")
        tk.Label(
            prog_row,
            textvariable=self.progress_var,
            font=("SF Pro Text", 10),
            bg=WHITE,
            fg=MUTED,
            width=30,
            anchor="e",
        ).pack(side="left", padx=(10, 0))

        footer = tk.Frame(self.outer, bg=BG)
        footer.pack(fill="x", pady=(8, 0))

        self.log_button = ttk.Button(footer, text=self._t("show_log"), style="Link.TButton", command=self.toggle_log)
        self.log_button.pack(side="left")
        self.open_records_btn = ttk.Button(footer, text=self._t("open_records"), style="Link.TButton", command=self._open_data_folder)
        self.open_records_btn.pack(side="left", padx=(8, 0))
        self.export_diag_btn = ttk.Button(footer, text=self._t("export_diag"), style="Link.TButton", command=self._export_diag)
        self.export_diag_btn.pack(side="left", padx=(8, 0))
        self.doctor_btn = ttk.Button(footer, text=self._t("check_usb"), style="Link.TButton", command=lambda: self.bridge.run_doctor())
        self.doctor_btn.pack(side="left", padx=(8, 0))

        self.footer_note_lbl = tk.Label(footer, text=self._t("footer_note"), font=("SF Pro Text", 10), bg=BG, fg=MUTED)
        self.footer_note_lbl.pack(side="right")

        # Collapsible log drawer (hidden by default like Windows 1.04; auto-expands on errors)
        self.log_frame = tk.Frame(self.outer, bg=WHITE, padx=10, pady=8, highlightbackground=BORDER, highlightthickness=1)
        self.log = tk.Text(
            self.log_frame,
            height=8,
            wrap="word",
            state="disabled",
            bg=SUBCARD,
            fg=INK,
            relief="flat",
            font=("Menlo", 10),
        )
        scroll = ttk.Scrollbar(self.log_frame, command=self.log.yview)
        self.log.configure(yscrollcommand=scroll.set)
        self.log.pack(side="left", fill="both", expand=True)
        scroll.pack(side="right", fill="y")

        self._service_buttons = [
            self.set_ver_btn,
            self.ver_restore_btn,
            self.patch_p1_btn,
            self.inspect_p1_btn,
            self.p1_restore_saved_btn,
            self.p1_restore_file_btn,
            self.part_refresh_btn,
            self.bkp_key_btn,
            self.bkp_sel_btn,
            self.stability_btn,
        ]
        self._write_buttons = [
            self.set_ver_btn,
            self.ver_restore_btn,
            self.patch_p1_btn,
            self.p1_restore_saved_btn,
            self.p1_restore_file_btn,
        ]

    # ---------------- Tab 1: Flash (exact Windows 1.04 Step 1 + Step 2) ----------------
    def _build_flash_tab(self) -> None:
        # Step 1 Card: dat4 version
        s1 = tk.Frame(self.tab_flash, bg=SUBCARD, padx=14, pady=12, highlightbackground=BORDER, highlightthickness=1)
        s1.pack(fill="x", pady=(0, 12))

        s1_hdr = tk.Frame(s1, bg=SUBCARD)
        s1_hdr.pack(fill="x")
        self.s1_title_lbl = tk.Label(s1_hdr, text=self._t("s1_title"), font=("SF Pro Text", 13, "bold"), bg=SUBCARD, fg=INK)
        self.s1_title_lbl.pack(side="left")
        self.cur_ver_var = tk.StringVar(value=self._t("s1_cur_default"))
        tk.Label(s1_hdr, textvariable=self.cur_ver_var, font=("SF Pro Text", 11, "bold"), bg=SUBCARD, fg=GREEN).pack(side="right")

        self.s1_desc_lbl = tk.Label(
            s1,
            text=self._t("s1_desc"),
            font=("SF Pro Text", 11),
            bg=SUBCARD,
            fg=MUTED,
            anchor="w",
            justify="left",
            wraplength=800,
        )
        self.s1_desc_lbl.pack(fill="x", pady=(4, 8))

        ver_row = tk.Frame(s1, bg=SUBCARD)
        ver_row.pack(fill="x")
        self.s1_target_lbl = tk.Label(ver_row, text=self._t("s1_target"), font=("SF Pro Text", 11), bg=SUBCARD, fg=INK)
        self.s1_target_lbl.pack(side="left")
        self.target_ver_var = tk.StringVar(value="6.00")
        tk.Entry(
            ver_row,
            textvariable=self.target_ver_var,
            width=8,
            bg=WHITE,
            fg=INK,
            insertbackground=INK,
            highlightbackground=BORDER,
            highlightthickness=1,
            relief="flat",
            font=("Menlo", 12),
        ).pack(side="left", padx=(6, 8))
        for preset in ("6.00", "6.01", "6.02", "0.00"):
            ttk.Button(
                ver_row,
                text=preset,
                style="Preset.TButton",
                command=lambda p=preset: self.target_ver_var.set(p),
            ).pack(side="left", padx=(0, 5))

        self.set_ver_btn = ttk.Button(ver_row, text=self._t("s1_btn"), style="Primary.TButton", command=self._set_version)
        self.set_ver_btn.pack(side="right")

        restore_v_row = tk.Frame(s1, bg=SUBCARD)
        restore_v_row.pack(fill="x", pady=(8, 0))
        self.s1_restore_lbl = tk.Label(restore_v_row, text=self._t("s1_restore_lbl"), font=("SF Pro Text", 11), bg=SUBCARD, fg=MUTED)
        self.s1_restore_lbl.pack(side="left")
        self.dat4_backup_var = tk.StringVar()
        self.dat4_combo = ttk.Combobox(restore_v_row, textvariable=self.dat4_backup_var, state="readonly", width=44)
        self.dat4_combo.pack(side="left", padx=(6, 8))
        self.ver_restore_btn = ttk.Button(restore_v_row, text=self._t("s1_restore_btn"), style="Secondary.TButton", command=self._restore_dat4_backup)
        self.ver_restore_btn.pack(side="left")

        # Step 2 Card: p1 4-site bypass
        s2 = tk.Frame(self.tab_flash, bg=SUBCARD, padx=14, pady=12, highlightbackground=BORDER, highlightthickness=1)
        s2.pack(fill="x", pady=(0, 10))

        s2_hdr = tk.Frame(s2, bg=SUBCARD)
        s2_hdr.pack(fill="x")
        self.s2_title_lbl = tk.Label(s2_hdr, text=self._t("s2_title"), font=("SF Pro Text", 13, "bold"), bg=SUBCARD, fg=INK)
        self.s2_title_lbl.pack(side="left")
        self.p1_state_var = tk.StringVar(value=self._t("s2_status_default"))
        tk.Label(s2_hdr, textvariable=self.p1_state_var, font=("SF Pro Text", 11, "bold"), bg=SUBCARD, fg=GREEN).pack(side="right")

        self.s2_desc_lbl = tk.Label(
            s2,
            text=self._t("s2_desc"),
            font=("SF Pro Text", 11),
            bg=SUBCARD,
            fg=MUTED,
            anchor="w",
            justify="left",
            wraplength=800,
        )
        self.s2_desc_lbl.pack(fill="x", pady=(4, 10))

        s2_btns = tk.Frame(s2, bg=SUBCARD)
        s2_btns.pack(fill="x")
        self.patch_p1_btn = ttk.Button(s2_btns, text=self._t("s2_btn"), style="Primary.TButton", command=self._patch_p1)
        self.patch_p1_btn.pack(side="left")
        self.inspect_p1_btn = ttk.Button(
            s2_btns,
            text=self._t("s2_inspect"),
            style="Secondary.TButton",
            command=lambda: self._run_svc("inspect", {"read_p1": True}, "Checking p1 status (read-only)…"),
        )
        self.inspect_p1_btn.pack(side="left", padx=(10, 0))

        restore_p_row = tk.Frame(s2, bg=SUBCARD)
        restore_p_row.pack(fill="x", pady=(10, 0))
        self.s2_restore_lbl = tk.Label(restore_p_row, text=self._t("s2_restore_lbl"), font=("SF Pro Text", 11), bg=SUBCARD, fg=MUTED)
        self.s2_restore_lbl.pack(side="left")
        self.p1_backup_var = tk.StringVar()
        self.p1_combo = ttk.Combobox(restore_p_row, textvariable=self.p1_backup_var, state="readonly", width=38)
        self.p1_combo.pack(side="left", padx=(6, 6))
        self.p1_restore_saved_btn = ttk.Button(restore_p_row, text=self._t("s2_restore_sel"), style="Secondary.TButton", command=self._restore_p1_from_saved)
        self.p1_restore_saved_btn.pack(side="left")
        self.p1_restore_file_btn = ttk.Button(restore_p_row, text=self._t("s2_restore_file"), style="Secondary.TButton", command=self._restore_p1_from_dialog)
        self.p1_restore_file_btn.pack(side="left", padx=(6, 0))

        # Soft mint post-flash hint box (exact Windows 1.04 BLUE_BG #e5f0eb)
        hint = tk.Frame(self.tab_flash, bg=BLUE_BG, padx=12, pady=9)
        hint.pack(fill="x")
        self.flash_hint_lbl = tk.Label(
            hint,
            text=self._t("flash_hint"),
            font=("SF Pro Text", 11),
            bg=BLUE_BG,
            fg=INK,
            anchor="w",
            justify="left",
            wraplength=810,
        )
        self.flash_hint_lbl.pack(fill="x")

    # ---------------- Tab 2: Backup (USB Streaming) ----------------
    def _build_backup_tab(self) -> None:
        self.bkp_title_lbl = tk.Label(self.tab_backup, text=self._t("bkp_title"), font=("SF Pro Text", 13, "bold"), bg=WHITE, fg=INK)
        self.bkp_title_lbl.pack(anchor="w")
        self.bkp_desc_lbl = tk.Label(
            self.tab_backup,
            text=self._t("bkp_desc"),
            font=("SF Pro Text", 11),
            bg=WHITE,
            fg=MUTED,
            anchor="w",
            justify="left",
            wraplength=810,
        )
        self.bkp_desc_lbl.pack(fill="x", pady=(4, 10))

        dir_row = tk.Frame(self.tab_backup, bg=WHITE)
        dir_row.pack(fill="x", pady=(0, 8))
        self.bkp_dir_lbl = tk.Label(dir_row, text=self._t("bkp_dir_lbl"), font=("SF Pro Text", 11), bg=WHITE, fg=INK)
        self.bkp_dir_lbl.pack(side="left")
        self.bkp_dir_var = tk.StringVar(value=self._t("bkp_dir_default"))
        tk.Entry(
            dir_row,
            textvariable=self.bkp_dir_var,
            bg=SUBCARD,
            fg=INK,
            highlightbackground=BORDER,
            highlightthickness=1,
            relief="flat",
            font=("SF Pro Text", 11),
        ).pack(side="left", fill="x", expand=True, padx=(6, 8))
        self.bkp_choose_btn = ttk.Button(dir_row, text=self._t("bkp_choose"), style="Secondary.TButton", command=self._choose_backup_dir)
        self.bkp_choose_btn.pack(side="left")

        btns = tk.Frame(self.tab_backup, bg=WHITE)
        btns.pack(fill="x", pady=(0, 8))
        self.part_refresh_btn = ttk.Button(
            btns,
            text=self._t("bkp_refresh"),
            style="Secondary.TButton",
            command=lambda: self._run_svc("inspect", {"read_p1": False}, "Refreshing camera partitions…"),
        )
        self.part_refresh_btn.pack(side="left")
        self.bkp_key_btn = ttk.Button(btns, text=self._t("bkp_key"), style="Primary.TButton", command=self._backup_key)
        self.bkp_key_btn.pack(side="left", padx=(8, 0))
        self.bkp_sel_btn = ttk.Button(btns, text=self._t("bkp_sel"), style="Secondary.TButton", command=self._backup_selected)
        self.bkp_sel_btn.pack(side="left", padx=(8, 0))
        self.stability_btn = ttk.Button(btns, text=self._t("bkp_stability"), style="Secondary.TButton", command=self._stability_test)
        self.stability_btn.pack(side="left", padx=(8, 0))

        cols = ("name", "size", "mount", "desc")
        wrap = tk.Frame(self.tab_backup, bg=WHITE, highlightbackground=BORDER, highlightthickness=1)
        wrap.pack(fill="both", expand=True)
        self.part_tree = ttk.Treeview(wrap, columns=cols, show="headings", height=10, selectmode="extended")
        for col, key, width, anchor in (
            ("name", "col_name", 125, "w"),
            ("size", "col_size", 95, "e"),
            ("mount", "col_mount", 110, "w"),
            ("desc", "col_desc", 420, "w"),
        ):
            self.part_tree.heading(col, text=self._t(key))
            self.part_tree.column(col, width=width, anchor=anchor)
        ps = ttk.Scrollbar(wrap, command=self.part_tree.yview)
        self.part_tree.configure(yscrollcommand=ps.set)
        self.part_tree.pack(side="left", fill="both", expand=True)
        ps.pack(side="right", fill="y")

    # ---------------- Tab 3: Verify BODYDATA.DAT ----------------
    def _build_verify_tab(self) -> None:
        self.ver_title_lbl = tk.Label(self.tab_verify, text=self._t("ver_title"), font=("SF Pro Text", 13, "bold"), bg=WHITE, fg=INK)
        self.ver_title_lbl.pack(anchor="w")
        self.ver_desc_lbl = tk.Label(
            self.tab_verify,
            text=self._t("ver_desc"),
            font=("SF Pro Text", 11),
            bg=WHITE,
            fg=MUTED,
            wraplength=810,
            justify="left",
        )
        self.ver_desc_lbl.pack(anchor="w", pady=(4, 12))

        card = tk.Frame(self.tab_verify, bg=SUBCARD, padx=14, pady=12, highlightbackground=BORDER, highlightthickness=1)
        card.pack(fill="x", pady=(0, 12))

        r1 = tk.Frame(card, bg=SUBCARD)
        r1.pack(fill="x", pady=(0, 8))
        self.ver_path_lbl = tk.Label(r1, text=self._t("ver_path_lbl"), bg=SUBCARD, fg=INK, width=15, anchor="w", font=("SF Pro Text", 11))
        self.ver_path_lbl.pack(side="left")
        self.dat_path_var = tk.StringVar()
        tk.Entry(
            r1,
            textvariable=self.dat_path_var,
            bg=WHITE,
            fg=INK,
            insertbackground=INK,
            highlightbackground=BORDER,
            highlightthickness=1,
            relief="flat",
        ).pack(side="left", fill="x", expand=True, padx=(4, 8))
        self.ver_pick_file_btn = ttk.Button(r1, text=self._t("ver_pick_file"), style="Secondary.TButton", command=self._pick_dat_file)
        self.ver_pick_file_btn.pack(side="left")
        self.ver_pick_dir_btn = ttk.Button(r1, text=self._t("ver_pick_dir"), style="Secondary.TButton", command=self._pick_sd_dir)
        self.ver_pick_dir_btn.pack(side="left", padx=(6, 0))

        r2 = tk.Frame(card, bg=SUBCARD)
        r2.pack(fill="x", pady=(0, 10))
        self.ver_sha_lbl = tk.Label(r2, text=self._t("ver_sha_lbl"), bg=SUBCARD, fg=INK, width=15, anchor="w", font=("SF Pro Text", 11))
        self.ver_sha_lbl.pack(side="left")
        self.dat_sha_var = tk.StringVar()
        tk.Entry(
            r2,
            textvariable=self.dat_sha_var,
            bg=WHITE,
            fg=INK,
            insertbackground=INK,
            highlightbackground=BORDER,
            highlightthickness=1,
            relief="flat",
            font=("Menlo", 11),
        ).pack(side="left", fill="x", expand=True, padx=(4, 8))
        self.ver_sha_hint_lbl = tk.Label(r2, text=self._t("ver_sha_hint"), bg=SUBCARD, fg=MUTED, font=("SF Pro Text", 10))
        self.ver_sha_hint_lbl.pack(side="left")

        r3 = tk.Frame(card, bg=SUBCARD)
        r3.pack(fill="x")
        self.verify_btn = ttk.Button(r3, text=self._t("ver_run"), style="Primary.TButton", command=lambda: self._verify_dat(auto=False))
        self.verify_btn.pack(side="left")
        self.verify_auto_btn = ttk.Button(r3, text=self._t("ver_auto"), style="Secondary.TButton", command=lambda: self._verify_dat(auto=True))
        self.verify_auto_btn.pack(side="left", padx=(10, 0))

        self.dat_result_var = tk.StringVar(value=self._t("ver_none"))
        self.dat_result_lbl = tk.Label(
            self.tab_verify,
            textvariable=self.dat_result_var,
            bg=SUBCARD,
            fg=MUTED,
            font=("Menlo", 11),
            justify="left",
            anchor="nw",
            padx=14,
            pady=12,
            wraplength=800,
            highlightbackground=BORDER,
            highlightthickness=1,
        )
        self.dat_result_lbl.pack(fill="both", expand=True)

    # ---------------- Language Switch (EN <-> 中文) ----------------
    def toggle_language(self) -> None:
        self.lang = "zh" if self.lang == "en" else "en"
        self.root.title(self._t("win_title"))
        self.header_title_lbl.configure(text=self._t("header_title"))
        self.mac_badge_lbl.configure(text=self._t("mac_badge"))
        self.mode_lbl.configure(text=self._t("mode_label"))
        for val, key in (("read_only", "mode_ro"), ("dry_run", "mode_dry"), ("live", "mode_live")):
            self.mode_rbs[val].configure(text=self._t(key))
        self.lang_btn.configure(text=self._t("lang_btn"))
        self.enter_btn.configure(text=self._t("enter_service"))
        self.restore_btn.configure(text=self._t("restore_usb"))
        self.notebook.tab(self.tab_flash, text=self._t("tab_flash"))
        self.notebook.tab(self.tab_backup, text=self._t("tab_backup"))
        self.notebook.tab(self.tab_verify, text=self._t("tab_verify"))
        self.s1_title_lbl.configure(text=self._t("s1_title"))
        self.s1_desc_lbl.configure(text=self._t("s1_desc"))
        self.s1_target_lbl.configure(text=self._t("s1_target"))
        self.set_ver_btn.configure(text=self._t("s1_btn"))
        self.s1_restore_lbl.configure(text=self._t("s1_restore_lbl"))
        self.ver_restore_btn.configure(text=self._t("s1_restore_btn"))
        self.s2_title_lbl.configure(text=self._t("s2_title"))
        self.s2_desc_lbl.configure(text=self._t("s2_desc"))
        self.patch_p1_btn.configure(text=self._t("s2_btn"))
        self.inspect_p1_btn.configure(text=self._t("s2_inspect"))
        self.s2_restore_lbl.configure(text=self._t("s2_restore_lbl"))
        self.p1_restore_saved_btn.configure(text=self._t("s2_restore_sel"))
        self.p1_restore_file_btn.configure(text=self._t("s2_restore_file"))
        self.flash_hint_lbl.configure(text=self._t("flash_hint"))
        self.bkp_title_lbl.configure(text=self._t("bkp_title"))
        self.bkp_desc_lbl.configure(text=self._t("bkp_desc"))
        self.bkp_dir_lbl.configure(text=self._t("bkp_dir_lbl"))
        if not self.custom_backup_dir:
            self.bkp_dir_var.set(self._t("bkp_dir_default"))
        self.bkp_choose_btn.configure(text=self._t("bkp_choose"))
        self.part_refresh_btn.configure(text=self._t("bkp_refresh"))
        self.bkp_key_btn.configure(text=self._t("bkp_key"))
        self.bkp_sel_btn.configure(text=self._t("bkp_sel"))
        self.stability_btn.configure(text=self._t("bkp_stability"))
        for col, key in (("name", "col_name"), ("size", "col_size"), ("mount", "col_mount"), ("desc", "col_desc")):
            self.part_tree.heading(col, text=self._t(key))
        self.ver_title_lbl.configure(text=self._t("ver_title"))
        self.ver_desc_lbl.configure(text=self._t("ver_desc"))
        self.ver_path_lbl.configure(text=self._t("ver_path_lbl"))
        self.ver_pick_file_btn.configure(text=self._t("ver_pick_file"))
        self.ver_pick_dir_btn.configure(text=self._t("ver_pick_dir"))
        self.ver_sha_lbl.configure(text=self._t("ver_sha_lbl"))
        self.ver_sha_hint_lbl.configure(text=self._t("ver_sha_hint"))
        self.verify_btn.configure(text=self._t("ver_run"))
        self.verify_auto_btn.configure(text=self._t("ver_auto"))
        self.log_button.configure(text=self._t("hide_log") if self.log_open else self._t("show_log"))
        self.open_records_btn.configure(text=self._t("open_records"))
        self.export_diag_btn.configure(text=self._t("export_diag"))
        self.doctor_btn.configure(text=self._t("check_usb"))
        self.footer_note_lbl.configure(text=self._t("footer_note"))
        self.latch_text.set(self._t("latch_msg"))
        self._refresh_controls()

    # ---------------- Local Backup Dropdown Sync (matches Windows 1.04) ----------------
    def _load_local_backups_sync(self) -> None:
        try:
            self.local_backups = list_local_backups(self.bridge.data_root, self.body_tag)
        except Exception:
            pass
        dat4_items = [
            f"[{item['body']}] {item['name']} (v{item.get('version', '?')})"
            if item.get("body") and item["body"] != "default"
            else f"{item['name']} (v{item.get('version', '?')})"
            for item in self.local_backups.get("dat4", [])
        ]
        self.dat4_combo["values"] = dat4_items
        if dat4_items and self.dat4_backup_var.get() not in dat4_items:
            self.dat4_backup_var.set(dat4_items[0])

        p1_items = [
            f"[{item['body']}] {item['name']} ({format_bytes(item['bytes'])})"
            if item.get("body") and item["body"] != "default"
            else f"{item['name']} ({format_bytes(item['bytes'])})"
            for item in self.local_backups.get("p1", [])
        ]
        self.p1_combo["values"] = p1_items
        if self.body_tag != self._p1_list_body or self.p1_backup_var.get() not in p1_items:
            default_idx = self.local_backups.get("p1_default")
            self.p1_backup_var.set("" if default_idx is None else p1_items[default_idx])
            self._p1_list_body = self.body_tag

    # ---------------- Actions ----------------
    def _run_svc(self, cmd: str, args: dict | None, label: str) -> None:
        self._start_spinner(label)
        self.bridge.run_service_command(cmd, args or {})

    def _on_mode_change(self) -> None:
        wanted = self.mode_var.get()
        if wanted == "live":
            ok = messagebox.askokcancel(
                "Enable Live Write Mode?",
                "Live Write mode unlocks commands that modify your camera's version (dat4) and updater partition (p1).\n\n"
                "Make sure you have:\n"
                "• A genuine Sony battery (>= 50%)\n"
                "• Verified your BODYDATA.DAT file\n"
                "• Saved backups in Read-Only mode first.\n\n"
                "Switch to Live Write mode?",
                parent=self.root,
            )
            if not ok:
                self.mode_var.set(self.bridge.safety_mode)
                return
        try:
            self.bridge.set_safety_mode(wanted)
            self.bridge.log_event("GUI", f"User switched safety mode to '{wanted}'")
            self._append_log(f"Safety mode switched to: {wanted}")
            if not self.bridge.service_active:
                self.summary_var.set(
                    f"Switched to {wanted} mode. Click '{self._t('enter_service')}' at the top to connect."
                )
        except Exception as err:
            self.bridge.log_event("GUI", f"Mode switch failed: {err}", level="ERROR")
            messagebox.showwarning("Cannot switch mode", str(err), parent=self.root)
            self.mode_var.set(self.bridge.safety_mode)
        self._refresh_controls()

    def _enter_service(self) -> None:
        self.bridge.log_event("GUI", "User clicked 'Enter Service Mode'")
        self._run_svc("enter_service", {}, "Entering Service Mode and starting precompiled worker…")

    def _recover_usb(self) -> None:
        self.bridge.log_event("GUI", "User clicked 'Restore USB'")
        self._run_svc("recover_usb", {}, "Exiting Service Mode and restoring normal USB…")

    def _set_version(self) -> None:
        ver = self.target_ver_var.get().strip()
        if not ver:
            messagebox.showerror("Invalid version", "Enter a target version such as 6.00.", parent=self.root)
            return
        if self.bridge.safety_mode == "live":
            if not messagebox.askokcancel(
                "Confirm Step 1: Set Version",
                f"Update /setting/updater/dat4 to {ver}?\n\nYour original version is backed up automatically first.",
                parent=self.root,
            ):
                return
        self._run_svc("set_version", {"target_version": ver}, f"Step 1: setting version to {ver} ({self.bridge.safety_mode})…")

    def _restore_dat4_backup(self) -> None:
        idx = self.dat4_combo.current()
        items = self.local_backups.get("dat4", [])
        if idx < 0 or idx >= len(items):
            messagebox.showinfo("No backup selected", "Select a saved version backup from the dropdown first.", parent=self.root)
            return
        ver = items[idx].get("version")
        if not ver:
            messagebox.showerror("Invalid backup", "Could not decode a valid BCD version from that backup.", parent=self.root)
            return
        if self.bridge.safety_mode == "live":
            if not messagebox.askokcancel("Confirm Restore Version", f"Restore camera version to {ver} (from {items[idx]['name']})?", parent=self.root):
                return
        self._run_svc("set_version", {"target_version": ver}, f"Restoring version to {ver} ({self.bridge.safety_mode})…")

    def _patch_p1(self) -> None:
        if self.bridge.safety_mode == "live":
            if not messagebox.askokcancel(
                "Confirm Step 2: Patch Updater (p1)",
                "This will:\n"
                "1. Stream and back up the full 25.1 MB stock p1 and verify compatibility;\n"
                "2. Apply the 4-site signature + version bypass;\n"
                "3. Run an independent full readback verification.\n\n"
                "Keep genuine Sony battery and USB cable steady. Continue?",
                parent=self.root,
            ):
                return
        self._run_svc("patch_p1", {}, f"Step 2: running p1 bypass ({self.bridge.safety_mode})…")

    def _restore_p1_from_saved(self) -> None:
        idx = self.p1_combo.current()
        items = self.local_backups.get("p1", [])
        if idx < 0 or idx >= len(items):
            messagebox.showinfo("No backup selected", "Select a saved p1 backup from the dropdown first.", parent=self.root)
            return
        chosen = items[idx]["path"]
        if self.bridge.safety_mode == "live":
            if not messagebox.askokcancel("Confirm Restore p1", f"Restore /dev/cnflasha1 from:\n{items[idx]['name']}?", parent=self.root):
                return
        self._run_svc("restore_p1", {"backup_path": chosen}, f"Restoring p1 from {items[idx]['name']} ({self.bridge.safety_mode})…")

    def _restore_p1_from_dialog(self) -> None:
        chosen = filedialog.askopenfilename(
            parent=self.root,
            title="Select p1.bin or initrd.img backup",
            initialdir=self.local_backups.get("root") or str(default_data_root()),
            filetypes=[("p1 / initrd Backup", "*.bin *.img"), ("All files", "*.*")],
        )
        if not chosen:
            return
        if self.bridge.safety_mode == "live":
            if not messagebox.askokcancel("Confirm Restore p1", f"Restore /dev/cnflasha1 from:\n{chosen}?", parent=self.root):
                return
        self._run_svc("restore_p1", {"backup_path": chosen}, f"Restoring p1 ({self.bridge.safety_mode})…")

    def _choose_backup_dir(self) -> None:
        chosen = filedialog.askdirectory(
            parent=self.root,
            title="Select USB backup destination folder",
            initialdir=self.custom_backup_dir or self.local_backups.get("root") or str(default_data_root()),
        )
        if chosen:
            self.custom_backup_dir = chosen
            self.bkp_dir_var.set(chosen)

    def _backup_key(self) -> None:
        self._run_svc(
            "backup",
            {"partitions": ["cnflasha1", "nflasha2", "nflasha8"], "output_dir": self.custom_backup_dir},
            "Streaming key partitions (p1 + p2 + p8) over USB…",
        )

    def _backup_selected(self) -> None:
        sel = self.part_tree.selection()
        if not sel:
            messagebox.showinfo("No partition selected", "Select one or more partitions in the table first.", parent=self.root)
            return
        names = [self.part_tree.item(iid, "values")[0] for iid in sel]
        self._run_svc(
            "backup",
            {"partitions": names, "output_dir": self.custom_backup_dir},
            f"Streaming {', '.join(names)} over USB…",
        )

    def _stability_test(self) -> None:
        self.bridge.log_event("GUI", "User clicked '60s USB Stability Test'")
        self._run_svc("stability_test", {"duration_sec": 60.0}, "Running 60s read-only USB stability test…")

    def _pick_dat_file(self) -> None:
        chosen = filedialog.askopenfilename(
            parent=self.root,
            title="Select BODYDATA.DAT",
            filetypes=[("Sony Firmware", "*.DAT *.dat"), ("All files", "*.*")],
        )
        if chosen:
            self.dat_path_var.set(chosen)

    def _pick_sd_dir(self) -> None:
        chosen = filedialog.askdirectory(parent=self.root, title="Select mounted SD card root folder")
        if chosen:
            self.dat_path_var.set(chosen)

    def _verify_dat(self, *, auto: bool) -> None:
        self.bridge.log_event("GUI", f"User clicked verify BODYDATA.DAT (auto={auto}, path={self.dat_path_var.get().strip()!r})")
        target = None if auto else (Path(self.dat_path_var.get().strip()) if self.dat_path_var.get().strip() else None)
        if not auto and target is None:
            messagebox.showinfo("Select a file", "Choose a BODYDATA.DAT file or SD folder first, or click 'Auto-Find Camera SD Card'.", parent=self.root)
            return
        self._start_spinner("Verifying BODYDATA.DAT (read-only)…")
        self.bridge.run_verify_bodydata(target, auto_sd=auto, expected_sha256=self.dat_sha_var.get().strip() or None)

    def _open_data_folder(self) -> None:
        target = default_data_root()
        target.mkdir(parents=True, exist_ok=True)
        subprocess.run(["open", str(target)], check=False)

    def _export_diag(self) -> None:
        chosen = filedialog.asksaveasfilename(
            parent=self.root,
            title="Save Sanitized Diagnostic ZIP",
            defaultextension=".zip",
            initialfile="a7m4-mac-diagnostics.zip",
            filetypes=[("ZIP Archive", "*.zip")],
        )
        if not chosen:
            return
        self._start_spinner("Exporting sanitized diagnostics…")
        self.bridge.run_export_diagnostics(Path(chosen))

    def toggle_log(self) -> None:
        self.log_open = not self.log_open
        if self.log_open:
            self.log_frame.pack(fill="both", expand=False, pady=(8, 0))
            self.log_button.configure(text=self._t("hide_log"))
        else:
            self.log_frame.pack_forget()
            self.log_button.configure(text=self._t("show_log"))

    # ---------------- UI State & Event Loop ----------------
    def _start_spinner(self, text: str) -> None:
        self.summary_var.set(text)
        self.progress_var.set("Working…")
        self.bar.configure(mode="indeterminate", value=0)
        self.bar.start(14)
        self._refresh_controls()

    def _append_log(self, line: str) -> None:
        self.log.configure(state="normal")
        self.log.insert("end", line + "\n")
        if int(self.log.index("end-1c").split(".")[0]) > 800:
            self.log.delete("1.0", "150.0")
        self.log.see("end")
        self.log.configure(state="disabled")

    def _populate_partitions(self, parts: list[dict]) -> None:
        self.partitions = parts
        for iid in self.part_tree.get_children():
            self.part_tree.delete(iid)
        for row in parts:
            self.part_tree.insert(
                "",
                "end",
                values=(
                    row.get("name", ""),
                    format_bytes(int(row.get("size_bytes", 0))),
                    row.get("mount_point") or "-",
                    row.get("description", ""),
                ),
            )

    def _refresh_controls(self) -> None:
        busy = self.bridge.busy
        active = self.bridge.service_active
        mode = self.bridge.safety_mode
        latched = self.bridge.outcome_unknown is not None

        indep_state = "disabled" if busy else "normal"
        self.enter_btn.configure(state=indep_state)
        self.restore_btn.configure(state=indep_state)
        self.doctor_btn.configure(state=indep_state)
        self.verify_btn.configure(state=indep_state)
        self.verify_auto_btn.configure(state=indep_state)

        svc_state = "normal" if (active and not busy) else "disabled"
        for btn in self._service_buttons:
            btn.configure(state=svc_state)

        if mode == "read_only" or latched:
            for btn in self._write_buttons:
                btn.configure(state="disabled")

        if latched:
            self.latch_text.set(self._t("latch_msg"))
            self.latch_banner.pack(fill="x", pady=(0, 8), before=self.notebook)
        else:
            self.latch_banner.pack_forget()

        mode_tag = {
            "read_only": self._t("mode_ro"),
            "dry_run": self._t("mode_dry"),
            "live": self._t("mode_live"),
        }[mode]
        if active:
            body = f" | {self.body_tag}" if self.body_tag and self.body_tag != "default" else ""
            ver = f" | v{self.current_version}" if self.current_version else ""
            parts = f" | {len(self.partitions)} parts" if self.partitions else ""
            self.status_var.set(self._t("status_online").format(mode=mode_tag, body=body, ver=ver, parts=parts))
            self.status_lbl.configure(fg=GREEN if mode != "live" else WARN)
        else:
            self.status_var.set(self._t("status_offline").format(mode=mode_tag))
            self.status_lbl.configure(fg=MUTED)

    def _handle_finished(self, payload: dict) -> None:
        self.bar.stop()
        ok = bool(payload.get("ok"))
        action = str(payload.get("action") or "")
        self.bar.configure(mode="determinate", value=100 if ok else 0)
        self.progress_var.set("Done" if ok else "Stopped")

        if not ok:
            err = str(payload.get("error") or "Operation failed.")
            self.summary_var.set(f"Stopped: {err}")
            self._append_log(f"[ERROR] {action}: {err}")
            if not self.log_open:
                self.toggle_log()
            self._refresh_controls()
            return

        res = payload.get("result") or {}
        if action == "doctor":
            cam = res.get("camera") or {}
            nc = int(cam.get("normal_count", 0))
            sc = int(cam.get("service_count", 0))
            if sc == 1 and nc == 0:
                self.summary_var.set(f"Camera detected in Service Mode (0336, {cam.get('body_tag', '')}). Ready to attach or Restore USB.")
            elif nc == 1 and sc == 0:
                self.summary_var.set(f"Sony A7 IV connected in Mass Storage mode ({cam.get('body_tag', '')}). Click '{self._t('enter_service')}' when ready.")
            elif nc + sc > 1:
                self.summary_var.set("Multiple Sony A7 IV connections detected — connect only ONE camera at a time.")
            else:
                self.summary_var.set(self._t("ready_summary"))
        elif action == "verify_dat":
            lines = [
                f"Status:    {res.get('status')}",
                f"File:      {res.get('path')}",
                f"Size:      {format_bytes(int(res.get('bytes', 0)))} ({res.get('bytes', 0):,} bytes)",
                f"SHA-256:   {res.get('sha256')}",
                f"Container: {res.get('container')} {res.get('ufu_chunks') or ''}",
            ]
            if res.get("udid_supports_a7iv") is not None:
                lines.append(f"A7 IV ID:  {'Confirmed (ILCE-7M4)' if res['udid_supports_a7iv'] else 'NOT FOR A7 IV!'}")
            if res.get("ufu_crc32_valid") is not None:
                lines.append(f"UFU CRC32: {'Passed (no corruption)' if res['ufu_crc32_valid'] else 'FAILED (corrupted!)'}")
            if res.get("known_release"):
                lines.append(f"Matched:   {res['known_release'].get('name')}")
            for e in res.get("errors") or ():
                lines.append(f"ERROR:     {e}")
            for w in res.get("warnings") or ():
                lines.append(f"WARNING:   {w}")
            self.dat_result_var.set("\n".join(lines))
            self.dat_result_lbl.configure(fg=GREEN if res.get("ok") else (WARN if res.get("status") == "UNVERIFIED_HASH" else ERR_TEXT))
            self.summary_var.set(f"BODYDATA.DAT check: {res.get('status')}")
        else:
            if res.get("body_tag"):
                self.body_tag = str(res["body_tag"])
            ws = res.get("worker_status")
            if isinstance(ws, dict) and ws.get("dat4_version"):
                self.current_version = str(ws["dat4_version"])
                self.cur_ver_var.set(f"Current: {self.current_version} ({ws.get('dat4_hex', '')})")
            dat4 = res.get("dat4")
            if isinstance(dat4, dict) and dat4.get("new_version"):
                self.current_version = str(dat4["new_version"])
                self.cur_ver_var.set(f"Current: {self.current_version} (reboot camera to refresh display)")
            if isinstance(res.get("partitions"), list):
                self._populate_partitions(res["partitions"])
            p1 = res.get("p1") or res.get("after")
            if isinstance(p1, dict) and p1.get("trust_label"):
                self.p1_label = str(p1["trust_label"])
                sha = str(p1.get("p1_sha256", ""))[:12]
                self.p1_state_var.set(f"{self.p1_label} ({sha}…)" if sha else self.p1_label)
            dry_note = " (DRY-RUN: 0 bytes written)" if res.get("dry_run") else ""
            self.summary_var.set(f"{action} completed successfully{dry_note}.")

        self._load_local_backups_sync()
        self._refresh_controls()

    def _poll_events(self) -> None:
        if self.closed:
            return
        for _ in range(200):
            try:
                kind, val = self.bridge.events.get_nowait()
            except queue.Empty:
                break
            if kind == "line":
                self._append_log(str(val))
            elif kind == "progress":
                frac, label = val
                self.bar.stop()
                self.bar.configure(mode="determinate", value=frac * 100.0)
                self.progress_var.set(label)
            elif kind == "finished":
                self._handle_finished(val)
            elif kind in ("idle", "started", "mode_changed"):
                self._refresh_controls()
        self._poll_id = self.root.after(120, self._poll_events)

    def close(self) -> None:
        if self.bridge.busy:
            messagebox.showinfo("Task running", "Please wait for the active camera task to finish before closing.", parent=self.root)
            return
        self.closed = True
        if self._poll_id is not None:
            self.root.after_cancel(self._poll_id)
        self.bridge.shutdown()
        self.root.destroy()


def main() -> int:
    root = tk.Tk()
    A7M4MacApp(root)
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
