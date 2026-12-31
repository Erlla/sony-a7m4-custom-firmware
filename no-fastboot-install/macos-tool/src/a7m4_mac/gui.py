"""Intuitive Apple Silicon macOS Desktop UI for Sony ILCE-7M4 (A7 IV).

Guided 4-step workflow on Tab 1 (Connect -> Backup -> Prepare -> Finish) so first-time
users always know the exact next click, paired with a clean Tools & Recovery tab for
partition selection, BODYDATA.DAT detailed checks, 60s USB stability testing, and
one-click dat4/p1 backup restoration.

Uses Erlla 1.04's calm botanical sage-green & crisp-white palette with instant EN / 中文
switching and macOS-native ttk 'clam' styling.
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

# Calm botanical sage-green & crisp-white palette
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
WARN_BG = "#fef9ec"
WARN_BORDER = "#e5c377"
BLUE_BG = "#e5f0eb"
TROUGH = "#dce3d8"
ERR_BG = "#fef2f2"
ERR_BORDER = "#dc2626"
ERR_TEXT = "#991b1b"

STRINGS: dict[str, dict[str, str]] = {
    "en": {
        "win_title": "Sony A7 IV Mac Tool (Apple Silicon)",
        "header_title": "Sony A7 IV Mac Tool",
        "mac_badge": "Apple Silicon · 1.04",
        "mode_ro": "Read-Only",
        "mode_dry": "Dry-Run",
        "mode_live": "Live Install",
        "lang_btn": "中文",
        "enter_service": "Connect Camera",
        "restore_usb": "Restore USB",
        "refresh_usb": "Check USB",
        "tab_guided": "  Guided Setup (Start Here)  ",
        "tab_tools": "  Tools & Recovery  ",
        "step1_title": "1. Connect Your A7 IV",
        "step1_desc": "Turn camera ON (genuine battery ≥ 50%), set USB Connection Mode to Mass Storage (MSC), and plug directly into your Mac.",
        "step1_btn": "Connect Camera (Enter Service Mode)",
        "step2_title": "2. Save a Safety Backup (Recommended)",
        "step2_desc": "Copies your camera's key partitions (p1, p2, p8) to your Mac and checks every byte against the camera's own SHA-256 hash. 100% read-only.",
        "step2_btn": "Save Safety Backup (p1 + p2 + p8)",
        "step2_sd_btn": "Check SD Card BODYDATA.DAT",
        "step3_title": "3. Prepare Camera Updater (2 Quick Steps)",
        "step3_desc": "Sets reported version to 6.00 and unlocks the updater so Sony's normal SD-card Software Update accepts your firmware.",
        "step3_ro_hint": "Safe mode locks writes — switch mode:",
        "step3_switch_dry": "Practice (0 Writes)",
        "step3_switch_live": "Live Install",
        "step3a_btn": "Step A: Set Version → 6.00",
        "step3b_btn": "Step B: Unlock Updater (p1)",
        "step4_title": "4. Finish & Update on Your Camera",
        "step4_desc": "1) Click 'Restore USB'  →  2) Unplug & turn camera OFF then ON once (shows 6.00)  →  3) MENU → Setup → Setup Option → Version → Software Update.",
        "step4_btn": "Finish & Restore USB",
        "badge_wait_cam": "Waiting for camera",
        "badge_cam_plugged": "● A7 IV plugged in ({body}) — click Connect",
        "badge_connected": "✓ Connected ({body}{ver})",
        "badge_bkp_wait": "Connect camera first",
        "badge_bkp_ready": "Ready to back up",
        "badge_bkp_done": "✓ Safety backup saved & verified",
        "badge_s3_locked": "Locked (Safe Mode)",
        "badge_s3_connect": "Connect camera in Step 1 first",
        "badge_s3_dry": "Ready (Practice — 0 writes)",
        "badge_s3_live": "Ready (Live Install)",
        "badge_s3_a_done": "✓ Step A done — now click Step B",
        "badge_s3_all_done": "✓ Step A & Step B complete{tag}",
        "badge_s4_wait": "Run after Step 3",
        "badge_s4_done": "✓ USB Restored — Safe to unplug!",
        "status_checking": "● Checking USB…",
        "status_service": "● Connected ({mode}{body}{ver})",
        "status_normal": "● A7 IV Detected ({body}) — {mode}",
        "status_service_idle": "● Camera in Service Mode (0336)",
        "status_none": "● No A7 IV Detected [{mode}]",
        "ver_title": "Verify BODYDATA.DAT (100% Read-Only)",
        "ver_desc": "Verifies SHA-256, Sony A7 IV model ID (UDID), built-in Sony CRC-32 checksum, and checks for hidden macOS ._BODYDATA.DAT files.",
        "ver_path_lbl": "File or SD Card:",
        "ver_pick_file": "Pick File…",
        "ver_pick_dir": "Pick SD Folder…",
        "ver_sha_lbl": "Expected SHA-256:",
        "ver_sha_hint": "(optional for official 6.02)",
        "ver_run": "Verify Selected",
        "ver_auto": "Auto-Find Camera SD Card",
        "ver_none": "No BODYDATA.DAT checked yet.",
        "bkp_title": "Custom Partition Backups & USB Stability Test",
        "bkp_dir_lbl": "Save Folder:",
        "bkp_dir_default": "Default (auto-grouped by camera body)",
        "bkp_choose": "Choose Folder…",
        "bkp_refresh": "Refresh Partitions",
        "bkp_sel": "Backup Selected",
        "bkp_stability": "60s USB Stability Test",
        "col_name": "Partition",
        "col_size": "Size",
        "col_mount": "Mount",
        "col_desc": "Description",
        "rec_title": "Version Control & Restore from Backup",
        "rec_target": "Custom version:",
        "rec_set_btn": "Set Version",
        "rec_dat4_lbl": "Restore saved version:",
        "rec_dat4_btn": "Restore Version",
        "rec_p1_lbl": "Restore saved p1:",
        "rec_p1_sel": "Restore Selected",
        "rec_p1_file": "Browse File…",
        "rec_inspect_btn": "Check p1 Status",
        "ready_summary": "Ready. Follow Steps 1 → 4 on the Guided Setup tab.",
        "show_log": "Show Activity Log",
        "hide_log": "Hide Activity Log",
        "open_records": "Open Backups Folder",
        "export_diag": "Export Safe Diagnostics…",
        "footer_note": "5s USB keepalive + Mac sleep guard active while connected.",
        "latch_msg": "SAFETY LOCK ACTIVE (OUTCOME_UNKNOWN): A previous write lost USB connection. Further writes are blocked. Keep the camera powered on and click 'Check p1 Status' (read-only) on Tools & Recovery to verify flash state.",
    },
    "zh": {
        "win_title": "索尼 A7 IV Mac 工具 (Apple Silicon)",
        "header_title": "索尼 A7 IV Mac 工具",
        "mac_badge": "Apple Silicon · 1.04",
        "mode_ro": "安全只读",
        "mode_dry": "演练模式",
        "mode_live": "实写安装",
        "lang_btn": "EN",
        "enter_service": "连接相机",
        "restore_usb": "恢复 USB",
        "refresh_usb": "检测 USB",
        "tab_guided": "  向导模式（推荐从这里开始）  ",
        "tab_tools": "  工具与备份还原  ",
        "step1_title": "1. 连接你的 A7 IV 相机",
        "step1_desc": "相机开机（原厂电池 ≥ 50%），USB 连接模式设为「大容量存储 (MSC)」，用数据线直连 Mac。",
        "step1_btn": "连接相机（进入服务模式）",
        "step2_title": "2. 保存安全备份（强烈推荐）",
        "step2_desc": "将相机关键分区（p1、p2、p8）流式备份到 Mac，并与相机整盘 SHA-256 校验。100% 只读。",
        "step2_btn": "保存安全备份 (p1 + p2 + p8)",
        "step2_sd_btn": "校验 SD 卡 BODYDATA.DAT",
        "step3_title": "3. 准备相机更新器（两步完成）",
        "step3_desc": "将机身版本号设为 6.00 并写入四点免签补丁，使相机原生 SD 卡更新菜单可直接安装固件。",
        "step3_ro_hint": "只读模式已锁定写入，切换模式：",
        "step3_switch_dry": "演练模式 (0写入)",
        "step3_switch_live": "实写安装",
        "step3a_btn": "步骤 A：修改版本号 → 6.00",
        "step3b_btn": "步骤 B：写入免签补丁 (p1)",
        "step4_title": "4. 完成并在相机上升级",
        "step4_desc": "1) 点击「恢复 USB」 →  2) 拔线并开关机一次（显示 6.00） →  3) 菜单 → 设置 → 设置选项 → 版本 → 软件更新。",
        "step4_btn": "完成并恢复 USB",
        "badge_wait_cam": "等待相机连接",
        "badge_cam_plugged": "● 已检测到 A7 IV ({body}) — 请点击连接",
        "badge_connected": "✓ 已连接 ({body}{ver})",
        "badge_bkp_wait": "请先连接相机",
        "badge_bkp_ready": "可开始备份",
        "badge_bkp_done": "✓ 安全备份已保存并校验",
        "badge_s3_locked": "已锁定（安全只读）",
        "badge_s3_connect": "请先在第 1 步连接相机",
        "badge_s3_dry": "就绪（演练模式，0 写入）",
        "badge_s3_live": "就绪（实写安装）",
        "badge_s3_a_done": "✓ 步骤 A 完成 — 请点击步骤 B",
        "badge_s3_all_done": "✓ 步骤 A 与 B 已完成{tag}",
        "badge_s4_wait": "完成第 3 步后执行",
        "badge_s4_done": "✓ USB 已恢复 — 可安全拔线！",
        "status_checking": "● 检测 USB 中…",
        "status_service": "● 已连接 ({mode}{body}{ver})",
        "status_normal": "● 已检测到 A7 IV ({body}) — {mode}",
        "status_service_idle": "● 相机处于服务模式 (0336)",
        "status_none": "● 未检测到 A7 IV [{mode}]",
        "ver_title": "校验 BODYDATA.DAT（100% 只读）",
        "ver_desc": "校验 SHA-256、A7 IV 机型标识 (UDID)、索尼内置 UFU CRC-32，并检测 macOS 隐藏文件 ._BODYDATA.DAT。",
        "ver_path_lbl": "文件或 SD 卡：",
        "ver_pick_file": "选择文件…",
        "ver_pick_dir": "选择 SD 目录…",
        "ver_sha_lbl": "期望 SHA-256：",
        "ver_sha_hint": "（官方 6.02 可留空）",
        "ver_run": "校验所选",
        "ver_auto": "自动检测相机 SD 卡",
        "ver_none": "尚未校验 BODYDATA.DAT。",
        "bkp_title": "自定义分区备份与 USB 稳定性测试",
        "bkp_dir_lbl": "保存目录：",
        "bkp_dir_default": "默认（按机身指纹自动分目录）",
        "bkp_choose": "选择目录…",
        "bkp_refresh": "刷新分区列表",
        "bkp_sel": "备份选中分区",
        "bkp_stability": "60 秒 USB 稳定性测试",
        "col_name": "分区名",
        "col_size": "大小",
        "col_mount": "挂载点",
        "col_desc": "说明",
        "rec_title": "版本号控制与备份还原",
        "rec_target": "目标版本：",
        "rec_set_btn": "修改版本号",
        "rec_dat4_lbl": "恢复版本号备份：",
        "rec_dat4_btn": "恢复此版本",
        "rec_p1_lbl": "还原 p1 备份：",
        "rec_p1_sel": "还原所选",
        "rec_p1_file": "选文件还原…",
        "rec_inspect_btn": "检测 p1 状态",
        "ready_summary": "就绪：请按向导页的第 1 → 4 步依次操作。",
        "show_log": "查看活动日志",
        "hide_log": "隐藏活动日志",
        "open_records": "打开备份目录",
        "export_diag": "导出脱敏诊断包…",
        "footer_note": "在线时自动启用 5 秒 USB 保活与 Mac 防休眠。",
        "latch_msg": "安全锁定已激活（OUTCOME_UNKNOWN）：上一次写入时 USB 断连，已禁止继续写入。请保持相机开机，在「工具与备份还原」点击只读「检测 p1 状态」。",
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
    """Guided, intuitive Apple Silicon macOS desktop UI backed by GuiBridge."""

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
        self.usb_normal_detected = False
        self.usb_service_detected = False
        self.backup_done = False
        self.step3a_done = False
        self.step3b_done = False
        self.step4_done = False
        self.sd_verified_label = ""

        self.custom_backup_dir: str | None = None
        self.local_backups: dict = {"root": "", "p1": [], "p1_default": None, "dat4": [], "other": []}
        self._p1_list_body: str | None = None

        root.title(self._t("win_title"))
        root.configure(bg=BG)
        root.geometry("900x790")
        root.minsize(780, 680)
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.report_callback_exception = self._on_tk_exception

        self._setup_styles()
        self._build_ui()
        self._load_local_backups_sync()
        self._refresh_controls()
        self._poll_events()

        # Passive zero-command USB detection on startup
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
        font_bold = ("SF Pro Text", 12, "bold")
        font_small = ("SF Pro Text", 11)
        font_mono = ("Menlo", 11)

        style.configure("TNotebook", background=BG, borderwidth=0)
        style.configure(
            "TNotebook.Tab",
            background=SOFT_GREEN,
            foreground=INK,
            padding=(16, 6),
            font=font_bold,
            borderwidth=0,
        )
        style.map(
            "TNotebook.Tab",
            background=[("selected", WHITE)],
            foreground=[("selected", GREEN)],
        )

        style.configure(
            "Primary.TButton",
            background=GREEN,
            foreground=WHITE,
            relief="flat",
            borderwidth=0,
            padding=(13, 6),
            font=font_bold,
        )
        style.map(
            "Primary.TButton",
            background=[("active", GREEN_ACTIVE), ("disabled", "#a7bbb1")],
            foreground=[("disabled", "#f2f6f4")],
        )

        style.configure(
            "Secondary.TButton",
            background=SOFT_GREEN,
            foreground=INK,
            relief="flat",
            borderwidth=0,
            padding=(11, 5),
            font=font_bold,
        )
        style.map(
            "Secondary.TButton",
            background=[("active", SOFT_GREEN_ACTIVE), ("disabled", "#edf0eb")],
            foreground=[("disabled", "#9aa89f")],
        )

        style.configure(
            "Warn.TButton",
            background=WARN,
            foreground=WHITE,
            relief="flat",
            borderwidth=0,
            padding=(13, 6),
            font=font_small + ("bold",),
        )
        style.map(
            "Warn.TButton",
            background=[("active", "#b36a1c"), ("disabled", "#ccb89d")],
            foreground=[("disabled", "#f7f3ed")],
        )

        style.configure(
            "Preset.TButton",
            background=SOFT_GREEN,
            foreground=INK,
            relief="flat",
            borderwidth=0,
            padding=(8, 4),
            font=font_mono,
        )
        style.map("Preset.TButton", background=[("active", SOFT_GREEN_ACTIVE)])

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
            rowheight=24,
            bordercolor=BORDER,
            font=font_small,
        )
        style.configure("Treeview.Heading", background=SOFT_GREEN, foreground=INK, relief="flat", font=font_bold)
        style.map("Treeview", background=[("selected", GREEN)], foreground=[("selected", WHITE)])

    def _build_ui(self) -> None:
        self.outer = tk.Frame(self.root, bg=BG, padx=14, pady=10)
        self.outer.pack(fill="both", expand=True)

        # ---- Top Header Bar ----
        header = tk.Frame(self.outer, bg=WHITE, padx=14, pady=9, highlightbackground=BORDER, highlightthickness=1)
        header.pack(fill="x", pady=(0, 8))

        row1 = tk.Frame(header, bg=WHITE)
        row1.pack(fill="x")

        title_left = tk.Frame(row1, bg=WHITE)
        title_left.pack(side="left")
        self.header_title_lbl = tk.Label(title_left, text=self._t("header_title"), font=("SF Pro Display", 16, "bold"), bg=WHITE, fg=INK)
        self.header_title_lbl.pack(side="left")
        self.mac_badge_lbl = tk.Label(title_left, text=self._t("mac_badge"), font=("SF Pro Text", 10, "bold"), bg=BLUE_BG, fg=GREEN, padx=8, pady=2)
        self.mac_badge_lbl.pack(side="left", padx=(10, 0))

        right_top = tk.Frame(row1, bg=WHITE)
        right_top.pack(side="right")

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

        # Live Camera Status Strip
        row2 = tk.Frame(header, bg=SUBCARD, padx=10, pady=5, highlightbackground=BORDER, highlightthickness=1)
        row2.pack(fill="x", pady=(6, 0))

        self.status_var = tk.StringVar(value=self._t("status_checking"))
        self.status_lbl = tk.Label(row2, textvariable=self.status_var, font=("SF Pro Text", 12, "bold"), bg=SUBCARD, fg=MUTED, anchor="w")
        self.status_lbl.pack(side="left", fill="x", expand=True)

        self.doctor_btn = ttk.Button(row2, text=self._t("refresh_usb"), style="Secondary.TButton", command=lambda: self.bridge.run_doctor())
        self.doctor_btn.pack(side="right", padx=(8, 0))
        self.restore_btn = ttk.Button(row2, text=self._t("restore_usb"), style="Secondary.TButton", command=self._recover_usb)
        self.restore_btn.pack(side="right", padx=(8, 0))
        self.enter_btn = ttk.Button(row2, text=self._t("enter_service"), style="Primary.TButton", command=self._enter_service)
        self.enter_btn.pack(side="right")

        # Legacy aliases for tests
        self.primary = self.enter_btn
        self.restore = self.restore_btn

        # Hidden OUTCOME_UNKNOWN safety banner
        self.latch_banner = tk.Frame(self.outer, bg=ERR_BG, padx=14, pady=8, highlightbackground=ERR_BORDER, highlightthickness=1)
        self.latch_text = tk.StringVar(value=self._t("latch_msg"))
        tk.Label(self.latch_banner, textvariable=self.latch_text, bg=ERR_BG, fg=ERR_TEXT, font=("SF Pro Text", 11, "bold"), wraplength=840, justify="left").pack(anchor="w")

        # ---- 2 Clean Tabs: Guided Setup + Tools & Recovery ----
        self.notebook = ttk.Notebook(self.outer)
        self.notebook.pack(fill="both", expand=True)

        self.tab_guided = tk.Frame(self.notebook, bg=WHITE, padx=14, pady=8)
        self.tab_tools = tk.Frame(self.notebook, bg=WHITE, padx=14, pady=8)
        self.notebook.add(self.tab_guided, text=self._t("tab_guided"))
        self.notebook.add(self.tab_tools, text=self._t("tab_tools"))

        self._build_guided_tab()
        self._build_tools_tab()

        # ---- Bottom Progress Card ----
        prog_card = tk.Frame(self.outer, bg=WHITE, padx=12, pady=8, highlightbackground=BORDER, highlightthickness=1)
        prog_card.pack(fill="x", pady=(8, 0))

        self.summary_var = tk.StringVar(value=self._t("ready_summary"))
        tk.Label(prog_card, textvariable=self.summary_var, font=("SF Pro Text", 11, "bold"), bg=WHITE, fg=INK, anchor="w").pack(fill="x")

        prow = tk.Frame(prog_card, bg=WHITE)
        prow.pack(fill="x", pady=(5, 0))
        self.bar = ttk.Progressbar(prow, mode="determinate", maximum=100, style="M4.Horizontal.TProgressbar")
        self.bar.pack(side="left", fill="x", expand=True)
        self.progress_var = tk.StringVar(value="")
        tk.Label(prow, textvariable=self.progress_var, font=("SF Pro Text", 10), bg=WHITE, fg=MUTED, width=30, anchor="e").pack(side="left", padx=(10, 0))

        footer = tk.Frame(self.outer, bg=BG)
        footer.pack(fill="x", pady=(6, 0))
        self.log_button = ttk.Button(footer, text=self._t("show_log"), style="Link.TButton", command=self.toggle_log)
        self.log_button.pack(side="left")
        self.open_records_btn = ttk.Button(footer, text=self._t("open_records"), style="Link.TButton", command=self._open_data_folder)
        self.open_records_btn.pack(side="left", padx=(8, 0))
        self.export_diag_btn = ttk.Button(footer, text=self._t("export_diag"), style="Link.TButton", command=self._export_diag)
        self.export_diag_btn.pack(side="left", padx=(8, 0))
        self.footer_note_lbl = tk.Label(footer, text=self._t("footer_note"), font=("SF Pro Text", 10), bg=BG, fg=MUTED)
        self.footer_note_lbl.pack(side="right")

        self.log_frame = tk.Frame(self.outer, bg=WHITE, padx=10, pady=8, highlightbackground=BORDER, highlightthickness=1)
        self.log = tk.Text(self.log_frame, height=7, wrap="word", state="disabled", bg=SUBCARD, fg=INK, relief="flat", font=("Menlo", 10))
        scroll = ttk.Scrollbar(self.log_frame, command=self.log.yview)
        self.log.configure(yscrollcommand=scroll.set)
        self.log.pack(side="left", fill="both", expand=True)
        scroll.pack(side="right", fill="y")

        self._service_buttons = [
            self.g_bkp_btn,
            self.g_step3a_btn,
            self.g_step3b_btn,
            self.set_ver_btn,
            self.ver_restore_btn,
            self.inspect_p1_btn,
            self.p1_restore_saved_btn,
            self.p1_restore_file_btn,
            self.part_refresh_btn,
            self.bkp_sel_btn,
            self.stability_btn,
        ]
        self._write_buttons = [
            self.g_step3a_btn,
            self.g_step3b_btn,
            self.set_ver_btn,
            self.ver_restore_btn,
            self.p1_restore_saved_btn,
            self.p1_restore_file_btn,
        ]

    # ---------------- Tab 1: Guided Setup (1 -> 2 -> 3 -> 4) ----------------
    def _make_step_card(self, parent, title_key: str, desc_key: str):
        card = tk.Frame(parent, bg=SUBCARD, padx=12, pady=5, highlightbackground=BORDER, highlightthickness=1)
        card.pack(fill="x", pady=(0, 5))
        hdr = tk.Frame(card, bg=SUBCARD)
        hdr.pack(fill="x")
        title_lbl = tk.Label(hdr, text=self._t(title_key), font=("SF Pro Text", 12, "bold"), bg=SUBCARD, fg=INK)
        title_lbl.pack(side="left")
        badge_var = tk.StringVar(value="")
        badge_lbl = tk.Label(hdr, textvariable=badge_var, font=("SF Pro Text", 11, "bold"), bg=SUBCARD, fg=MUTED)
        badge_lbl.pack(side="right")
        desc_lbl = tk.Label(card, text=self._t(desc_key), font=("SF Pro Text", 11), bg=SUBCARD, fg=MUTED, anchor="w", justify="left", wraplength=780)
        desc_lbl.pack(fill="x", pady=(1, 4))
        body = tk.Frame(card, bg=SUBCARD)
        body.pack(fill="x")
        return card, title_lbl, desc_lbl, badge_var, badge_lbl, body

    def _build_guided_tab(self) -> None:
        # Step 1: Connect
        self.c1, self.s1_title_lbl, self.s1_desc_lbl, self.s1_badge_var, self.s1_badge_lbl, b1 = self._make_step_card(
            self.tab_guided, "step1_title", "step1_desc"
        )
        self.g_connect_btn = ttk.Button(b1, text=self._t("step1_btn"), style="Primary.TButton", command=self._enter_service)
        self.g_connect_btn.pack(side="left")
        self.g_sd_btn = ttk.Button(b1, text=self._t("step2_sd_btn"), style="Secondary.TButton", command=lambda: self._verify_dat(auto=True))
        self.g_sd_btn.pack(side="left", padx=(10, 0))
        self.sd_mini_var = tk.StringVar(value="")
        self.sd_mini_lbl = tk.Label(b1, textvariable=self.sd_mini_var, font=("SF Pro Text", 11, "bold"), bg=SUBCARD, fg=GREEN)
        self.sd_mini_lbl.pack(side="left", padx=(10, 0))

        # Step 2: Backup
        self.c2, self.s2_title_lbl, self.s2_desc_lbl, self.s2_badge_var, self.s2_badge_lbl, b2 = self._make_step_card(
            self.tab_guided, "step2_title", "step2_desc"
        )
        self.g_bkp_btn = ttk.Button(b2, text=self._t("step2_btn"), style="Primary.TButton", command=self._backup_key)
        self.g_bkp_btn.pack(side="left")

        # Step 3: Prepare Updater
        self.c3, self.s3_title_lbl, self.s3_desc_lbl, self.s3_badge_var, self.s3_badge_lbl, b3 = self._make_step_card(
            self.tab_guided, "step3_title", "step3_desc"
        )
        # Single compact inline helper bar shown only when Read-Only mode locks Step 3 buttons
        self.ro_unlock_bar = tk.Frame(b3, bg=WARN_BG, padx=9, pady=4, highlightbackground=WARN_BORDER, highlightthickness=1)
        self.ro_hint_lbl = tk.Label(self.ro_unlock_bar, text=self._t("step3_ro_hint"), font=("SF Pro Text", 11), bg=WARN_BG, fg=WARN)
        self.ro_hint_lbl.pack(side="left")
        self.g_to_live_btn = ttk.Button(self.ro_unlock_bar, text=self._t("step3_switch_live"), style="Warn.TButton", command=lambda: self._quick_switch_mode("live"))
        self.g_to_live_btn.pack(side="right", padx=(6, 0))
        self.g_to_dry_btn = ttk.Button(self.ro_unlock_bar, text=self._t("step3_switch_dry"), style="Secondary.TButton", command=lambda: self._quick_switch_mode("dry_run"))
        self.g_to_dry_btn.pack(side="right")

        self.step3_btns = tk.Frame(b3, bg=SUBCARD)
        self.step3_btns.pack(fill="x", pady=(2, 0))
        self.g_step3a_btn = ttk.Button(self.step3_btns, text=self._t("step3a_btn"), style="Primary.TButton", command=lambda: self._set_version(override="6.00"))
        self.g_step3a_btn.pack(side="left")
        self.g_step3b_btn = ttk.Button(self.step3_btns, text=self._t("step3b_btn"), style="Primary.TButton", command=self._patch_p1)
        self.g_step3b_btn.pack(side="left", padx=(10, 0))

        # Step 4: Finish & Restore USB
        self.c4, self.s4_title_lbl, self.s4_desc_lbl, self.s4_badge_var, self.s4_badge_lbl, b4 = self._make_step_card(
            self.tab_guided, "step4_title", "step4_desc"
        )
        self.g_finish_btn = ttk.Button(b4, text=self._t("step4_btn"), style="Secondary.TButton", command=self._recover_usb)
        self.g_finish_btn.pack(side="left")

    # ---------------- Tab 2: Tools & Recovery ----------------
    def _build_tools_tab(self) -> None:
        # Card A: BODYDATA.DAT Verifier
        ca = tk.Frame(self.tab_tools, bg=SUBCARD, padx=12, pady=10, highlightbackground=BORDER, highlightthickness=1)
        ca.pack(fill="x", pady=(0, 8))
        self.ver_title_lbl = tk.Label(ca, text=self._t("ver_title"), font=("SF Pro Text", 12, "bold"), bg=SUBCARD, fg=INK)
        self.ver_title_lbl.pack(anchor="w")

        r1 = tk.Frame(ca, bg=SUBCARD)
        r1.pack(fill="x", pady=(6, 4))
        self.ver_path_lbl = tk.Label(r1, text=self._t("ver_path_lbl"), bg=SUBCARD, fg=INK, width=14, anchor="w", font=("SF Pro Text", 11))
        self.ver_path_lbl.pack(side="left")
        self.dat_path_var = tk.StringVar()
        tk.Entry(r1, textvariable=self.dat_path_var, bg=WHITE, fg=INK, highlightbackground=BORDER, highlightthickness=1, relief="flat").pack(side="left", fill="x", expand=True, padx=(4, 6))
        self.ver_pick_file_btn = ttk.Button(r1, text=self._t("ver_pick_file"), style="Secondary.TButton", command=self._pick_dat_file)
        self.ver_pick_file_btn.pack(side="left")
        self.ver_pick_dir_btn = ttk.Button(r1, text=self._t("ver_pick_dir"), style="Secondary.TButton", command=self._pick_sd_dir)
        self.ver_pick_dir_btn.pack(side="left", padx=(4, 0))

        r2 = tk.Frame(ca, bg=SUBCARD)
        r2.pack(fill="x", pady=(0, 6))
        self.ver_sha_lbl = tk.Label(r2, text=self._t("ver_sha_lbl"), bg=SUBCARD, fg=INK, width=14, anchor="w", font=("SF Pro Text", 11))
        self.ver_sha_lbl.pack(side="left")
        self.dat_sha_var = tk.StringVar()
        tk.Entry(r2, textvariable=self.dat_sha_var, bg=WHITE, fg=INK, highlightbackground=BORDER, highlightthickness=1, relief="flat", font=("Menlo", 10)).pack(side="left", fill="x", expand=True, padx=(4, 6))
        self.verify_btn = ttk.Button(r2, text=self._t("ver_run"), style="Primary.TButton", command=lambda: self._verify_dat(auto=False))
        self.verify_btn.pack(side="left")
        self.verify_auto_btn = ttk.Button(r2, text=self._t("ver_auto"), style="Secondary.TButton", command=lambda: self._verify_dat(auto=True))
        self.verify_auto_btn.pack(side="left", padx=(4, 0))

        self.dat_result_var = tk.StringVar(value=self._t("ver_none"))
        self.dat_result_lbl = tk.Label(ca, textvariable=self.dat_result_var, bg=WHITE, fg=MUTED, font=("Menlo", 10), justify="left", anchor="w", padx=10, pady=6, wraplength=820, highlightbackground=BORDER, highlightthickness=1)
        self.dat_result_lbl.pack(fill="x")

        # Card B: Version Control & Restore from Backup
        cb = tk.Frame(self.tab_tools, bg=SUBCARD, padx=12, pady=7, highlightbackground=BORDER, highlightthickness=1)
        cb.pack(fill="x", pady=(0, 6))
        cb_hdr = tk.Frame(cb, bg=SUBCARD)
        cb_hdr.pack(fill="x")
        self.rec_title_lbl = tk.Label(cb_hdr, text=self._t("rec_title"), font=("SF Pro Text", 12, "bold"), bg=SUBCARD, fg=INK)
        self.rec_title_lbl.pack(side="left")
        self.inspect_p1_btn = ttk.Button(cb_hdr, text=self._t("rec_inspect_btn"), style="Secondary.TButton", command=lambda: self._run_svc("inspect", {"read_p1": True}, "Inspecting p1 (read-only)…"))
        self.inspect_p1_btn.pack(side="right")

        vr = tk.Frame(cb, bg=SUBCARD)
        vr.pack(fill="x", pady=(4, 4))
        self.rec_target_lbl = tk.Label(vr, text=self._t("rec_target"), bg=SUBCARD, fg=INK, font=("SF Pro Text", 11))
        self.rec_target_lbl.pack(side="left")
        self.target_ver_var = tk.StringVar(value="6.00")
        tk.Entry(vr, textvariable=self.target_ver_var, width=6, bg=WHITE, fg=INK, highlightbackground=BORDER, highlightthickness=1, relief="flat", font=("Menlo", 11)).pack(side="left", padx=(6, 6))
        for preset in ("6.00", "6.01", "6.02", "0.00"):
            ttk.Button(vr, text=preset, style="Preset.TButton", command=lambda p=preset: self.target_ver_var.set(p)).pack(side="left", padx=(0, 4))
        self.set_ver_btn = ttk.Button(vr, text=self._t("rec_set_btn"), style="Primary.TButton", command=self._set_version)
        self.set_ver_btn.pack(side="left", padx=(6, 0))

        dr = tk.Frame(cb, bg=SUBCARD)
        dr.pack(fill="x", pady=(2, 4))
        self.rec_dat4_lbl = tk.Label(dr, text=self._t("rec_dat4_lbl"), bg=SUBCARD, fg=MUTED, width=15, anchor="w", font=("SF Pro Text", 11))
        self.rec_dat4_lbl.pack(side="left")
        self.dat4_backup_var = tk.StringVar()
        self.dat4_combo = ttk.Combobox(dr, textvariable=self.dat4_backup_var, state="readonly", width=26)
        self.dat4_combo.pack(side="left", fill="x", expand=True, padx=(4, 6))
        self.ver_restore_btn = ttk.Button(dr, text=self._t("rec_dat4_btn"), style="Secondary.TButton", command=self._restore_dat4_backup)
        self.ver_restore_btn.pack(side="left")

        pr = tk.Frame(cb, bg=SUBCARD)
        pr.pack(fill="x")
        self.rec_p1_lbl = tk.Label(pr, text=self._t("rec_p1_lbl"), bg=SUBCARD, fg=MUTED, width=15, anchor="w", font=("SF Pro Text", 11))
        self.rec_p1_lbl.pack(side="left")
        self.p1_backup_var = tk.StringVar()
        self.p1_combo = ttk.Combobox(pr, textvariable=self.p1_backup_var, state="readonly", width=26)
        self.p1_combo.pack(side="left", fill="x", expand=True, padx=(4, 6))
        self.p1_restore_saved_btn = ttk.Button(pr, text=self._t("rec_p1_sel"), style="Secondary.TButton", command=self._restore_p1_from_saved)
        self.p1_restore_saved_btn.pack(side="left")
        self.p1_restore_file_btn = ttk.Button(pr, text=self._t("rec_p1_file"), style="Secondary.TButton", command=self._restore_p1_from_dialog)
        self.p1_restore_file_btn.pack(side="left", padx=(4, 0))

        # Card C: Custom Partition Backups + 60s Stability Test
        cc = tk.Frame(self.tab_tools, bg=SUBCARD, padx=12, pady=8, highlightbackground=BORDER, highlightthickness=1)
        cc.pack(fill="both", expand=True)
        self.bkp_title_lbl = tk.Label(cc, text=self._t("bkp_title"), font=("SF Pro Text", 12, "bold"), bg=SUBCARD, fg=INK, anchor="w")
        self.bkp_title_lbl.pack(fill="x", pady=(0, 5))
        brow = tk.Frame(cc, bg=SUBCARD)
        brow.pack(fill="x", pady=(0, 6))
        self.bkp_sel_btn = ttk.Button(brow, text=self._t("bkp_sel"), style="Primary.TButton", command=self._backup_selected)
        self.bkp_sel_btn.pack(side="left")
        self.part_refresh_btn = ttk.Button(brow, text=self._t("bkp_refresh"), style="Secondary.TButton", command=lambda: self._run_svc("inspect", {"read_p1": False}, "Refreshing partitions…"))
        self.part_refresh_btn.pack(side="left", padx=(6, 0))
        self.bkp_choose_btn = ttk.Button(brow, text=self._t("bkp_choose"), style="Secondary.TButton", command=self._choose_backup_dir)
        self.bkp_choose_btn.pack(side="left", padx=(6, 0))
        self.stability_btn = ttk.Button(brow, text=self._t("bkp_stability"), style="Secondary.TButton", command=self._stability_test)
        self.stability_btn.pack(side="right")

        wrap = tk.Frame(cc, bg=WHITE, highlightbackground=BORDER, highlightthickness=1)
        wrap.pack(fill="both", expand=True)
        self.part_tree = ttk.Treeview(wrap, columns=("name", "size", "mount", "desc"), show="headings", height=4, selectmode="extended")
        for col, key, width, anchor in (("name", "col_name", 115, "w"), ("size", "col_size", 85, "e"), ("mount", "col_mount", 95, "w"), ("desc", "col_desc", 380, "w")):
            self.part_tree.heading(col, text=self._t(key))
            self.part_tree.column(col, width=width, anchor=anchor)
        ps = ttk.Scrollbar(wrap, command=self.part_tree.yview)
        self.part_tree.configure(yscrollcommand=ps.set)
        self.part_tree.pack(side="left", fill="both", expand=True)
        ps.pack(side="right", fill="y")

    # ---------------- Language Switch (EN <-> 中文) ----------------
    def toggle_language(self) -> None:
        self.lang = "zh" if self.lang == "en" else "en"
        self.root.title(self._t("win_title"))
        self.header_title_lbl.configure(text=self._t("header_title"))
        self.mac_badge_lbl.configure(text=self._t("mac_badge"))
        for val, key in (("read_only", "mode_ro"), ("dry_run", "mode_dry"), ("live", "mode_live")):
            self.mode_rbs[val].configure(text=self._t(key))
        self.lang_btn.configure(text=self._t("lang_btn"))
        self.enter_btn.configure(text=self._t("enter_service"))
        self.restore_btn.configure(text=self._t("restore_usb"))
        self.doctor_btn.configure(text=self._t("refresh_usb"))
        self.notebook.tab(self.tab_guided, text=self._t("tab_guided"))
        self.notebook.tab(self.tab_tools, text=self._t("tab_tools"))
        self.s1_title_lbl.configure(text=self._t("step1_title"))
        self.s1_desc_lbl.configure(text=self._t("step1_desc"))
        self.g_connect_btn.configure(text=self._t("step1_btn"))
        self.g_sd_btn.configure(text=self._t("step2_sd_btn"))
        self.s2_title_lbl.configure(text=self._t("step2_title"))
        self.s2_desc_lbl.configure(text=self._t("step2_desc"))
        self.g_bkp_btn.configure(text=self._t("step2_btn"))
        self.s3_title_lbl.configure(text=self._t("step3_title"))
        self.s3_desc_lbl.configure(text=self._t("step3_desc"))
        self.ro_hint_lbl.configure(text=self._t("step3_ro_hint"))
        self.g_to_dry_btn.configure(text=self._t("step3_switch_dry"))
        self.g_to_live_btn.configure(text=self._t("step3_switch_live"))
        self.g_step3a_btn.configure(text=self._t("step3a_btn"))
        self.g_step3b_btn.configure(text=self._t("step3b_btn"))
        self.s4_title_lbl.configure(text=self._t("step4_title"))
        self.s4_desc_lbl.configure(text=self._t("step4_desc"))
        self.g_finish_btn.configure(text=self._t("step4_btn"))
        self.ver_title_lbl.configure(text=self._t("ver_title"))
        self.ver_path_lbl.configure(text=self._t("ver_path_lbl"))
        self.ver_pick_file_btn.configure(text=self._t("ver_pick_file"))
        self.ver_pick_dir_btn.configure(text=self._t("ver_pick_dir"))
        self.ver_sha_lbl.configure(text=self._t("ver_sha_lbl"))
        self.verify_btn.configure(text=self._t("ver_run"))
        self.verify_auto_btn.configure(text=self._t("ver_auto"))
        self.rec_title_lbl.configure(text=self._t("rec_title"))
        self.rec_target_lbl.configure(text=self._t("rec_target"))
        self.set_ver_btn.configure(text=self._t("rec_set_btn"))
        self.inspect_p1_btn.configure(text=self._t("rec_inspect_btn"))
        self.rec_dat4_lbl.configure(text=self._t("rec_dat4_lbl"))
        self.ver_restore_btn.configure(text=self._t("rec_dat4_btn"))
        self.rec_p1_lbl.configure(text=self._t("rec_p1_lbl"))
        self.p1_restore_saved_btn.configure(text=self._t("rec_p1_sel"))
        self.p1_restore_file_btn.configure(text=self._t("rec_p1_file"))
        self.bkp_title_lbl.configure(text=self._t("bkp_title"))
        self.bkp_choose_btn.configure(text=self._t("bkp_choose"))
        self.part_refresh_btn.configure(text=self._t("bkp_refresh"))
        self.bkp_sel_btn.configure(text=self._t("bkp_sel"))
        self.stability_btn.configure(text=self._t("bkp_stability"))
        for col, key in (("name", "col_name"), ("size", "col_size"), ("mount", "col_mount"), ("desc", "col_desc")):
            self.part_tree.heading(col, text=self._t(key))
        self.log_button.configure(text=self._t("hide_log") if self.log_open else self._t("show_log"))
        self.open_records_btn.configure(text=self._t("open_records"))
        self.export_diag_btn.configure(text=self._t("export_diag"))
        self.footer_note_lbl.configure(text=self._t("footer_note"))
        self.latch_text.set(self._t("latch_msg"))
        self._refresh_controls()

    # ---------------- Local Backup Dropdown Sync ----------------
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

    def _quick_switch_mode(self, wanted: str) -> None:
        self.mode_var.set(wanted)
        self._on_mode_change()

    def _on_mode_change(self) -> None:
        wanted = self.mode_var.get()
        if wanted == "live":
            ok = messagebox.askokcancel(
                "Enable Live Install Mode?",
                "Live Install unlocks Step A (Set Version) and Step B (Unlock Updater p1).\n\n"
                "Checklist:\n"
                "• Genuine Sony battery charged (≥ 50%)\n"
                "• BODYDATA.DAT verified on SD Slot 1\n"
                "• Safety backup saved in Step 2\n\n"
                "Switch to Live Install mode?",
                parent=self.root,
            )
            if not ok:
                self.mode_var.set(self.bridge.safety_mode)
                return
        try:
            was_active = self.bridge.service_active
            self.bridge.set_safety_mode(wanted)
            self.step3a_done = False
            self.step3b_done = False
            self.bridge.log_event("GUI", f"User switched safety mode to '{wanted}'")
            self._append_log(f"Safety mode switched to: {wanted}")
            if was_active or not self.bridge.service_active:
                self.summary_var.set(f"Switched to {wanted}. Click '{self._t('step1_btn')}' to reconnect in this mode.")
        except Exception as err:
            self.bridge.log_event("GUI", f"Mode switch failed: {err}", level="ERROR")
            messagebox.showwarning("Cannot switch mode", str(err), parent=self.root)
            self.mode_var.set(self.bridge.safety_mode)
        self._refresh_controls()

    def _enter_service(self) -> None:
        self.bridge.log_event("GUI", "User clicked 'Enter Service Mode'")
        self.step4_done = False
        self._run_svc("enter_service", {}, "Connecting to camera (entering Service Mode)…")

    def _recover_usb(self) -> None:
        self.bridge.log_event("GUI", "User clicked 'Restore USB'")
        self._run_svc("recover_usb", {}, "Finishing session and restoring normal USB…")

    def _set_version(self, *, override: str | None = None) -> None:
        ver = (override if override is not None else self.target_ver_var.get()).strip()
        if not ver:
            messagebox.showerror("Invalid version", "Enter a target version such as 6.00.", parent=self.root)
            return
        if self.bridge.safety_mode == "live":
            if not messagebox.askokcancel(
                "Confirm Step A: Set Version",
                f"Set camera reported version (/setting/updater/dat4) to {ver}?\n\nYour original version is backed up automatically first.",
                parent=self.root,
            ):
                return
        self._run_svc("set_version", {"target_version": ver}, f"Step A: setting version to {ver} ({self.bridge.safety_mode})…")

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
                "Confirm Step B: Unlock Updater (p1)",
                "This will:\n"
                "1. Back up the full 25.1 MB stock p1 and check compatibility;\n"
                "2. Apply the 4-site updater bypass;\n"
                "3. Read back all 25.1 MB to verify every byte.\n\n"
                "Keep battery and USB cable steady. Continue?",
                parent=self.root,
            ):
                return
        self._run_svc("patch_p1", {}, f"Step B: unlocking updater p1 ({self.bridge.safety_mode})…")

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
        self._run_svc("restore_p1", {"backup_path": chosen}, f"Restoring p1 from {items[idx]['name']}…")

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
            self.summary_var.set(f"Backup destination set to: {chosen}")

    def _backup_key(self) -> None:
        self._run_svc(
            "backup",
            {"partitions": ["cnflasha1", "nflasha2", "nflasha8"], "output_dir": self.custom_backup_dir},
            "Saving safety backup (p1 + p2 + p8) over USB…",
        )

    def _backup_selected(self) -> None:
        sel = self.part_tree.selection()
        if not sel:
            messagebox.showinfo("No partition selected", "Select one or more partitions in the table first.", parent=self.root)
            return
        names = [self.part_tree.item(iid, "values")[0] for iid in sel]
        self._run_svc("backup", {"partitions": names, "output_dir": self.custom_backup_dir}, f"Backing up {', '.join(names)}…")

    def _stability_test(self) -> None:
        self.bridge.log_event("GUI", "User clicked '60s USB Stability Test'")
        self._run_svc("stability_test", {"duration_sec": 60.0}, "Running 60s read-only USB stability test…")

    def _pick_dat_file(self) -> None:
        chosen = filedialog.askopenfilename(parent=self.root, title="Select BODYDATA.DAT", filetypes=[("Sony Firmware", "*.DAT *.dat"), ("All files", "*.*")])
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
            self.part_tree.insert("", "end", values=(row.get("name", ""), format_bytes(int(row.get("size_bytes", 0))), row.get("mount_point") or "-", row.get("description", "")))

    def _refresh_controls(self) -> None:
        busy = self.bridge.busy
        active = self.bridge.service_active
        mode = self.bridge.safety_mode
        latched = self.bridge.outcome_unknown is not None

        indep_state = "disabled" if busy else "normal"
        for btn in (self.enter_btn, self.g_connect_btn, self.restore_btn, self.g_finish_btn, self.doctor_btn, self.verify_btn, self.verify_auto_btn, self.g_sd_btn):
            btn.configure(state=indep_state)

        svc_state = "normal" if (active and not busy) else "disabled"
        for btn in self._service_buttons:
            btn.configure(state=svc_state)

        if mode == "read_only" or latched:
            for btn in self._write_buttons:
                btn.configure(state="disabled")

        # Show inline helper bar in Step 3 whenever Safe (Read-Only) mode locks Step 3!
        if mode == "read_only" and not latched:
            self.ro_unlock_bar.pack(fill="x", pady=(0, 6), before=self.step3_btns)
        else:
            self.ro_unlock_bar.pack_forget()

        if latched:
            self.latch_text.set(self._t("latch_msg"))
            self.latch_banner.pack(fill="x", pady=(0, 8), before=self.notebook)
        else:
            self.latch_banner.pack_forget()

        # Live step badges on Guided Setup tab
        if active:
            ver = f" · v{self.current_version}" if self.current_version else ""
            self.s1_badge_var.set(self._t("badge_connected").format(body=self.body_tag or "A7 IV", ver=ver))
            self.s1_badge_lbl.configure(fg=GREEN)
        elif self.usb_normal_detected:
            self.s1_badge_var.set(self._t("badge_cam_plugged").format(body=self.body_tag or "A7 IV"))
            self.s1_badge_lbl.configure(fg=WARN)
        else:
            self.s1_badge_var.set(self._t("badge_wait_cam"))
            self.s1_badge_lbl.configure(fg=MUTED)

        if self.sd_verified_label:
            self.sd_mini_var.set(self.sd_verified_label)

        if self.backup_done:
            self.s2_badge_var.set(self._t("badge_bkp_done"))
            self.s2_badge_lbl.configure(fg=GREEN)
        else:
            self.s2_badge_var.set(self._t("badge_bkp_ready") if active else self._t("badge_bkp_wait"))
            self.s2_badge_lbl.configure(fg=MUTED)

        if self.step3a_done and self.step3b_done:
            tag = " (Simulated)" if mode == "dry_run" else ""
            self.s3_badge_var.set(self._t("badge_s3_all_done").format(tag=tag))
            self.s3_badge_lbl.configure(fg=GREEN)
        elif self.step3a_done:
            self.s3_badge_var.set(self._t("badge_s3_a_done"))
            self.s3_badge_lbl.configure(fg=WARN)
        elif mode == "read_only":
            self.s3_badge_var.set(self._t("badge_s3_locked"))
            self.s3_badge_lbl.configure(fg=MUTED)
        elif not active:
            self.s3_badge_var.set(self._t("badge_s3_connect"))
            self.s3_badge_lbl.configure(fg=MUTED)
        elif self.p1_label:
            self.s3_badge_var.set(self.p1_label)
            self.s3_badge_lbl.configure(fg=GREEN)
        else:
            self.s3_badge_var.set(self._t("badge_s3_dry") if mode == "dry_run" else self._t("badge_s3_live"))
            self.s3_badge_lbl.configure(fg=WARN if mode == "live" else MUTED)

        if self.step4_done:
            self.s4_badge_var.set(self._t("badge_s4_done"))
            self.s4_badge_lbl.configure(fg=GREEN)
        else:
            self.s4_badge_var.set(self._t("badge_s4_wait") if active else "")
            self.s4_badge_lbl.configure(fg=MUTED)

        # Header live status strip
        mode_tag = {"read_only": self._t("mode_ro"), "dry_run": self._t("mode_dry"), "live": self._t("mode_live")}[mode]
        if active:
            ver = f" | v{self.current_version}" if self.current_version else ""
            body = f" | {self.body_tag}" if self.body_tag and self.body_tag != "default" else ""
            self.status_var.set(self._t("status_service").format(mode=mode_tag, body=body, ver=ver))
            self.status_lbl.configure(fg=GREEN if mode != "live" else WARN)
        elif self.usb_normal_detected:
            self.status_var.set(self._t("status_normal").format(body=self.body_tag or "A7 IV", mode=mode_tag))
            self.status_lbl.configure(fg=GREEN)
        elif self.usb_service_detected:
            self.status_var.set(self._t("status_service_idle"))
            self.status_lbl.configure(fg=WARN)
        else:
            self.status_var.set(self._t("status_none").format(mode=mode_tag))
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
            self.usb_normal_detected = nc == 1 and sc == 0
            self.usb_service_detected = sc == 1 and nc == 0
            if cam.get("body_tag") and cam["body_tag"] != "default":
                self.body_tag = str(cam["body_tag"])
            if self.usb_normal_detected:
                self.summary_var.set(f"Sony A7 IV found ({self.body_tag}). Click 'Connect Camera' in Step 1 to begin.")
            elif self.usb_service_detected:
                self.summary_var.set("Sony A7 IV detected in Service Mode — click Connect Camera or Restore USB.")
            else:
                self.summary_var.set("No Sony A7 IV detected. Turn camera ON in Mass Storage (MSC) mode and connect USB.")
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
            self.sd_verified_label = f"SD BODYDATA.DAT: {res.get('status')}"
            self.summary_var.set(f"BODYDATA.DAT check: {res.get('status')}")
        else:
            if res.get("body_tag"):
                self.body_tag = str(res["body_tag"])
            ws = res.get("worker_status")
            if isinstance(ws, dict) and ws.get("dat4_version"):
                self.current_version = str(ws["dat4_version"])
            dat4 = res.get("dat4")
            if isinstance(dat4, dict) and dat4.get("new_version"):
                self.current_version = str(dat4["new_version"])
            if action == "set_version":
                self.step3a_done = True
            elif action == "patch_p1":
                self.step3b_done = True
            elif action == "backup":
                self.backup_done = True
            elif action == "recover_usb":
                self.step4_done = True
                self.usb_service_detected = False
                self.usb_normal_detected = True
            if isinstance(res.get("partitions"), list):
                self._populate_partitions(res["partitions"])
            p1 = res.get("p1") or res.get("after")
            if isinstance(p1, dict) and p1.get("trust_label"):
                self.p1_label = str(p1["trust_label"])
            dry_note = " (Practice mode — 0 bytes written)" if res.get("dry_run") else ""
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
