"""M4 Camera Tool 1.04 Desktop UI — 4 decoupled modules:
1. 进入服务模式 (independent top-bar action, always available unless Windows driver error)
2. 恢复 USB   (independent top-bar action, always available unless Windows driver error)
3. 刷写       (Step 1: 修改版本号 dat4 -> Step 2: 免签 p1 + optional restore)
4. 备份       (USB-only 256 KiB streaming partition backup to PC)
"""
from __future__ import annotations

from pathlib import Path
import os
import queue
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

import backend_bridge as bridge
from data_paths import data_root
from diagnostics import summary as diagnostic_summary
import install_view
from product_version import VERSION

BG, WHITE, INK, MUTED, GREEN, SOFT_GREEN, WARN, BLUE_BG = (
    '#f3f5f1', '#ffffff', '#203b2d', '#627367', '#28654f', '#e7ede3', '#9b5b17', '#e5f0eb'
)
PROJECT_URL = 'https://github.com/Erlla/sony-a7m4-custom-firmware'
NEW = {'CONNECTION_STOPPED', 'NO_FLOW', 'COMPLETE', 'CANCELLED_BEFORE_DEVICE', 'READ_REJECTED_COMPLETE', 'ABANDONED_BEFORE_MENU'}


def presentation(state):
    """Kept for offline state-presentation unit tests & legacy state diagnostics."""
    phase = state.get('phase', 'NO_FLOW')
    detail_error = diagnostic_summary(state.get('diagnostic')) or state.get('error') or ''
    if phase == 'WINDOWS_RESTART_REQUIRED' or state.get('usb_recovery') == 'WINDOWS_RESTART_REQUIRED':
        return (
            '请重启电脑',
            'Windows 驱动变更需要重启电脑才能生效。\n请保存工作、重启电脑后再打开工具。',
            '重启电脑后再打开',
            None,
        )
    if phase == 'MENU_CONNECTION_STOPPED':
        if state.get('preread_failure_cleaned'):
            return (
                '普通连接需要恢复',
                detail_error or '上一轮旧版连接异常已清理，请先点击“恢复 USB”。',
                '恢复 USB',
                'simple-recover-usb',
            )
        return (
            '旧版会话待继续',
            detail_error or '检测到旧版待续状态，请点击「进入服务模式」或「恢复 USB」。',
            '检查连接并继续',
            'simple-continue',
        )
    if phase == 'COMPLETE':
        return (
            '操作已完成',
            '可以继续在服务模式下执行备份/刷写，或点击顶部「恢复 USB」退回普通存储模式。',
            '进入服务模式',
            'simple-start',
        )
    if phase == 'CONNECTION_STOPPED':
        return (
            '尚未修改相机',
            (detail_error or state.get('error') or '连接检查未通过，未修改相机任何字节。')
            + '\n请确认相机开机并处于 USB 海量存储模式，随时可点「进入服务模式」或「恢复 USB」。',
            '进入服务模式',
            'simple-start',
        )
    if phase in NEW:
        return (
            'M4 相机工具',
            '先点击顶部「进入服务模式」，保持在线后直接进行「备份」或「刷写（第一步修改版本号 → 第二步免签）」，全部完成后点击「恢复 USB」。',
            '进入服务模式',
            'simple-start',
        )
    return (
        '需要核对状态',
        detail_error or '请查看下方日志；除非驱动报错需要重启电脑，顶部「进入服务模式」和「恢复 USB」均可独立操作。',
        '恢复 USB',
        'simple-recover-usb',
    )


def format_bytes(size: int) -> str:
    if size >= 1024 ** 3:
        return f'{size / (1024 ** 3):.2f} GiB'
    if size >= 1024 ** 2:
        return f'{size / (1024 ** 2):.2f} MiB'
    if size >= 1024:
        return f'{size / 1024:.1f} KiB'
    return f'{size} B'


class App:
    def __init__(self, root, jobs=None, flow_reader=install_view.snapshot, patch_reader=bridge.state_snapshot):
        self.root = root
        self.jobs = jobs or bridge.ServiceBridge()
        self.flow_reader = flow_reader
        self.patch_reader = patch_reader
        self.closed = False
        self.current_action = None
        self.last_folder = None
        self.driver_blocked = False
        self.service_active = False
        self.body_tag = ''
        self.current_version = ''
        self.p1_label = ''
        self.step1_done = False
        self.step2_done = False
        self.log_open = False
        self._poll_id = None
        self.local_backups = {'root': '', 'p1': [], 'dat4': [], 'other': []}
        self.partitions_data = []
        self.action = 'enter_service'

        root.title(f'M4 相机工具 {VERSION}')
        root.configure(bg=BG)
        root.geometry('880x740')
        root.minsize(760, 620)
        root.protocol('WM_DELETE_WINDOW', self.close)

        style = ttk.Style()
        try:
            style.theme_use('clam')
        except tk.TclError:
            pass
        style.configure('TNotebook', background=BG, borderwidth=0)
        style.configure('TNotebook.Tab', background=SOFT_GREEN, foreground=INK, padding=(18, 8), font=('Microsoft YaHei UI', 10, 'bold'))
        style.map('TNotebook.Tab', background=[('selected', WHITE)], foreground=[('selected', GREEN)])
        style.configure('M4.Horizontal.TProgressbar', troughcolor='#dce3d8', background=GREEN, thickness=8)

        outer = tk.Frame(root, bg=BG, padx=20, pady=14)
        outer.pack(fill='both', expand=True)

        # ---- Top Header + Independent Service Mode & Restore USB Bar ----
        header = tk.Frame(outer, bg=WHITE, padx=16, pady=12, highlightbackground='#d4ddd0', highlightthickness=1)
        header.pack(fill='x', pady=(0, 12))

        top_row = tk.Frame(header, bg=WHITE)
        top_row.pack(fill='x')
        tk.Label(
            top_row, text=f'M4 相机工具 {VERSION}',
            font=('Microsoft YaHei UI', 13, 'bold'), bg=WHITE, fg=INK,
        ).pack(side='left')

        self.driver_badge = tk.StringVar(value='支持多台 M4 逐台连接（每次仅连 1 台）')
        tk.Label(
            top_row, textvariable=self.driver_badge,
            font=('Microsoft YaHei UI', 9), bg=WHITE, fg=MUTED,
        ).pack(side='right')

        ctrl_row = tk.Frame(header, bg=WHITE)
        ctrl_row.pack(fill='x', pady=(10, 0))

        self.enter_btn = self.button(ctrl_row, '进入服务模式', self.enter_service, primary=True, pady=9, padx=20)
        self.enter_btn.pack(side='left')
        self.restore_btn = self.button(ctrl_row, '恢复 USB', self.recover_usb, primary=False, pady=9, padx=20)
        self.restore_btn.pack(side='left', padx=(10, 0))

        # Keep legacy attribute aliases for existing offline UI smoke tests
        self.primary = self.enter_btn
        self.restore = self.restore_btn

        self.service_status_var = tk.StringVar(value='● 未进入服务模式（可随时点击「进入服务模式」或「恢复 USB」）')
        self.service_status_lbl = tk.Label(
            ctrl_row, textvariable=self.service_status_var,
            font=('Microsoft YaHei UI', 9, 'bold'), bg=WHITE, fg=MUTED, anchor='w',
        )
        self.service_status_lbl.pack(side='left', padx=(16, 0), fill='x', expand=True)

        # ---- Main Notebook: Only 2 Tabs (刷写 / 备份) ----
        self.notebook = ttk.Notebook(outer)
        self.notebook.pack(fill='both', expand=True)

        self.tab_flash = tk.Frame(self.notebook, bg=WHITE, padx=20, pady=16)
        self.tab_backup = tk.Frame(self.notebook, bg=WHITE, padx=20, pady=16)
        self.notebook.add(self.tab_flash, text='  刷写（1.改版本号 → 2.免签）  ')
        self.notebook.add(self.tab_backup, text='  备份（USB 流式备份）  ')

        self._build_flash_tab(self.tab_flash)
        self._build_backup_tab(self.tab_backup)

        # ---- Bottom Progress, Result & Collapsible Log ----
        status_card = tk.Frame(outer, bg=WHITE, padx=16, pady=10, highlightbackground='#d4ddd0', highlightthickness=1)
        status_card.pack(fill='x', pady=(10, 0))

        self.result = tk.StringVar(value='就绪：请先将相机设为 USB 大容量存储模式并点击「进入服务模式」。')
        tk.Label(
            status_card, textvariable=self.result, font=('Microsoft YaHei UI', 9, 'bold'),
            bg=WHITE, fg=INK, anchor='w', justify='left',
        ).pack(fill='x')

        prog_row = tk.Frame(status_card, bg=WHITE)
        prog_row.pack(fill='x', pady=(6, 0))
        self.bar = ttk.Progressbar(prog_row, mode='determinate', maximum=100, style='M4.Horizontal.TProgressbar')
        self.bar.pack(side='left', fill='x', expand=True)
        self.progress_text = tk.StringVar()
        tk.Label(
            prog_row, textvariable=self.progress_text, font=('Microsoft YaHei UI', 9),
            bg=WHITE, fg=MUTED, width=28, anchor='e',
        ).pack(side='left', padx=(10, 0))

        footer = tk.Frame(outer, bg=BG)
        footer.pack(fill='x', pady=(8, 0))
        self.log_button = tk.Button(
            footer, text='查看日志', command=self.toggle_log, bg=BG, fg=INK,
            relief='flat', cursor='hand2', font=('Microsoft YaHei UI', 9),
        )
        self.log_button.pack(side='left')
        tk.Button(
            footer, text='打开数据/备份目录', command=self.open_records, bg=BG, fg=INK,
            relief='flat', cursor='hand2', font=('Microsoft YaHei UI', 9),
        ).pack(side='left', padx=(14, 0))
        tk.Label(
            footer, text='顶部「进入服务模式」与「恢复 USB」全程独立可用（除非驱动报错需重启电脑）',
            font=('Microsoft YaHei UI', 8), bg=BG, fg=MUTED,
        ).pack(side='right')

        self.log_frame = tk.Frame(outer, bg=WHITE, padx=10, pady=8, highlightbackground='#d4ddd0', highlightthickness=1)
        self.log = tk.Text(
            self.log_frame, height=8, wrap='word', state='disabled',
            bg='#f8faf7', fg=INK, relief='flat', font=('Consolas', 9),
        )
        scroll = ttk.Scrollbar(self.log_frame, command=self.log.yview)
        self.log.configure(yscrollcommand=scroll.set)
        self.log.pack(side='left', fill='both', expand=True)
        scroll.pack(side='right', fill='y')

        self._service_dependent_buttons = [
            self.step1_btn, self.ver_restore_btn,
            self.step2_btn, self.p1_inspect_btn, self.p1_restore_saved_btn, self.p1_restore_file_btn,
            self.part_refresh_btn, self.part_backup_key_btn, self.part_backup_sel_btn,
        ]

        self._load_local_backups_sync()
        self.refresh()
        self.poll()

    # ---------------- Tab 1: 刷写 (Step 1: 修改版本号 + Step 2: 免签) ----------------
    def _build_flash_tab(self, tab):
        # Step 1 Card: 修改版本号
        s1 = tk.Frame(tab, bg='#f8faf7', padx=14, pady=12, highlightbackground='#d4ddd0', highlightthickness=1)
        s1.pack(fill='x', pady=(0, 12))

        s1_hdr = tk.Frame(s1, bg='#f8faf7')
        s1_hdr.pack(fill='x')
        tk.Label(
            s1_hdr, text='第一步：修改版本号（/setting/updater/dat4）',
            font=('Microsoft YaHei UI', 11, 'bold'), bg='#f8faf7', fg=INK,
        ).pack(side='left')
        self.cur_ver_var = tk.StringVar(value='当前版本：进入服务模式后自动读取')
        tk.Label(
            s1_hdr, textvariable=self.cur_ver_var,
            font=('Microsoft YaHei UI', 9, 'bold'), bg='#f8faf7', fg=GREEN,
        ).pack(side='right')

        tk.Label(
            s1, text='推荐设为 6.00（低于 6.01+ 自定义包与 6.02 官方包），写入前自动备份原版本至 backups/body_<指纹>/。',
            font=('Microsoft YaHei UI', 9), bg='#f8faf7', fg=MUTED, anchor='w',
        ).pack(fill='x', pady=(4, 8))

        ver_row = tk.Frame(s1, bg='#f8faf7')
        ver_row.pack(fill='x')
        tk.Label(ver_row, text='目标版本：', font=('Microsoft YaHei UI', 9), bg='#f8faf7', fg=INK).pack(side='left')
        self.ver_entry_var = tk.StringVar(value='6.00')
        tk.Entry(ver_row, textvariable=self.ver_entry_var, width=8, font=('Consolas', 10)).pack(side='left', padx=(4, 8))
        for preset in ('6.00', '6.01', '6.02', '0.00'):
            tk.Button(
                ver_row, text=preset, command=lambda p=preset: self.ver_entry_var.set(p),
                bg=SOFT_GREEN, fg=INK, relief='flat', padx=8, pady=3, cursor='hand2', font=('Consolas', 9),
            ).pack(side='left', padx=(0, 5))

        self.step1_btn = self.button(ver_row, '第一步：修改版本号', self.flash_step1_version, primary=True, pady=7, padx=16)
        self.step1_btn.pack(side='right')

        restore_v_row = tk.Frame(s1, bg='#f8faf7')
        restore_v_row.pack(fill='x', pady=(8, 0))
        tk.Label(restore_v_row, text='从备份恢复版本：', font=('Microsoft YaHei UI', 9), bg='#f8faf7', fg=MUTED).pack(side='left')
        self.dat4_backup_var = tk.StringVar()
        self.dat4_combo = ttk.Combobox(restore_v_row, textvariable=self.dat4_backup_var, state='readonly', width=44)
        self.dat4_combo.pack(side='left', padx=(4, 8))
        self.ver_restore_btn = self.button(restore_v_row, '恢复此版本', self.restore_dat4_backup, pady=4, padx=10)
        self.ver_restore_btn.pack(side='left')

        # Step 2 Card: 免签
        s2 = tk.Frame(tab, bg='#f8faf7', padx=14, pady=12, highlightbackground='#d4ddd0', highlightthickness=1)
        s2.pack(fill='x', pady=(0, 10))

        s2_hdr = tk.Frame(s2, bg='#f8faf7')
        s2_hdr.pack(fill='x')
        tk.Label(
            s2_hdr, text='第二步：免签（/dev/cnflasha1 四点免签跨版本放行）',
            font=('Microsoft YaHei UI', 11, 'bold'), bg='#f8faf7', fg=INK,
        ).pack(side='left')
        self.p1_status_var = tk.StringVar(value='状态：待检测 / 待写入')
        tk.Label(
            s2_hdr, textvariable=self.p1_status_var,
            font=('Microsoft YaHei UI', 9, 'bold'), bg='#f8faf7', fg=GREEN,
        ).pack(side='right')

        tk.Label(
            s2,
            text='写入前自动完整流式备份 25.1 MB 原厂 p1 并检查兼容性（不兼容 0 写入）；修补 VerifySignature / isVersionOK / 两处 chkFirmInfo_before，并立即独立完整回读校验。',
            font=('Microsoft YaHei UI', 9), bg='#f8faf7', fg=MUTED, anchor='w', justify='left', wraplength=760,
        ).pack(fill='x', pady=(4, 10))

        s2_btns = tk.Frame(s2, bg='#f8faf7')
        s2_btns.pack(fill='x')
        self.step2_btn = self.button(s2_btns, '第二步：写入免签补丁', self.flash_step2_bypass, primary=True, pady=8, padx=18)
        self.step2_btn.pack(side='left')
        self.p1_inspect_btn = self.button(s2_btns, '检测 p1 状态', self.inspect_p1_status, pady=8, padx=14)
        self.p1_inspect_btn.pack(side='left', padx=(10, 0))

        restore_p_row = tk.Frame(s2, bg='#f8faf7')
        restore_p_row.pack(fill='x', pady=(10, 0))
        tk.Label(restore_p_row, text='还原 p1 备份：', font=('Microsoft YaHei UI', 9), bg='#f8faf7', fg=MUTED).pack(side='left')
        self.p1_backup_var = tk.StringVar()
        self.p1_combo = ttk.Combobox(restore_p_row, textvariable=self.p1_backup_var, state='readonly', width=40)
        self.p1_combo.pack(side='left', padx=(4, 6))
        self.p1_restore_saved_btn = self.button(restore_p_row, '还原所选', self.restore_p1_from_saved, pady=4, padx=10)
        self.p1_restore_saved_btn.pack(side='left')
        self.p1_restore_file_btn = self.button(restore_p_row, '选文件还原…', self.restore_p1_from_dialog, pady=4, padx=10)
        self.p1_restore_file_btn.pack(side='left', padx=(6, 0))

        # Final Camera Install Hint
        hint = tk.Frame(tab, bg=BLUE_BG, padx=12, pady=8)
        hint.pack(fill='x')
        tk.Label(
            hint,
            text='完成第一步与第二步后：点击顶部「恢复 USB」→ 拔线并重启相机一次（刷新显示 6.00）→ 在相机「设置 → 设置选项 → 版本 → 软件更新」手动安装卡槽 1 根目录的 BODYDATA.DAT。',
            font=('Microsoft YaHei UI', 9), bg=BLUE_BG, fg=INK, anchor='w', justify='left', wraplength=770,
        ).pack(fill='x')

    # ---------------- Tab 2: 备份 (纯 USB 流式备份) ----------------
    def _build_backup_tab(self, tab):
        tk.Label(
            tab, text='USB 流式分区备份到电脑',
            font=('Microsoft YaHei UI', 12, 'bold'), bg=WHITE, fg=INK,
        ).pack(anchor='w')
        tk.Label(
            tab,
            text='复用当前在线的服务模式，以 256 KiB 分块流式读回（相机内存占用 < 1 MiB），自动核对全分区 SHA-256 并保存 .sha256 校验文件。',
            font=('Microsoft YaHei UI', 9), bg=WHITE, fg=MUTED, anchor='w', justify='left', wraplength=780,
        ).pack(fill='x', pady=(4, 10))

        dir_row = tk.Frame(tab, bg=WHITE)
        dir_row.pack(fill='x', pady=(0, 8))
        tk.Label(dir_row, text='保存目录：', font=('Microsoft YaHei UI', 9), bg=WHITE, fg=INK).pack(side='left')
        self.backup_dir_var = tk.StringVar(value='默认（按机身指纹自动分目录）')
        tk.Entry(dir_row, textvariable=self.backup_dir_var, width=52, font=('Microsoft YaHei UI', 9)).pack(side='left', padx=(4, 8))
        tk.Button(
            dir_row, text='选择目录…', command=self.choose_backup_dir,
            bg=SOFT_GREEN, fg=INK, relief='flat', padx=10, pady=4, cursor='hand2', font=('Microsoft YaHei UI', 9),
        ).pack(side='left')
        self.custom_backup_dir = None

        btns = tk.Frame(tab, bg=WHITE)
        btns.pack(fill='x', pady=(0, 8))
        self.part_refresh_btn = self.button(btns, '刷新分区列表', self.refresh_partitions, pady=7, padx=14)
        self.part_refresh_btn.pack(side='left')
        self.part_backup_key_btn = self.button(btns, 'USB 备份关键分区 (p1+p2+p8)', self.backup_key_partitions, primary=True, pady=7, padx=14)
        self.part_backup_key_btn.pack(side='left', padx=(10, 0))
        self.part_backup_sel_btn = self.button(btns, 'USB 备份选中分区', self.backup_selected_partition, pady=7, padx=14)
        self.part_backup_sel_btn.pack(side='left', padx=(10, 0))

        cols = ('name', 'size', 'mount', 'desc')
        tree_wrap = tk.Frame(tab, bg=WHITE)
        tree_wrap.pack(fill='both', expand=True)
        self.part_tree = ttk.Treeview(tree_wrap, columns=cols, show='headings', height=11, selectmode='extended')
        self.part_tree.heading('name', text='分区名')
        self.part_tree.heading('size', text='大小')
        self.part_tree.heading('mount', text='挂载点')
        self.part_tree.heading('desc', text='说明')
        self.part_tree.column('name', width=120, anchor='w')
        self.part_tree.column('size', width=95, anchor='e')
        self.part_tree.column('mount', width=105, anchor='w')
        self.part_tree.column('desc', width=380, anchor='w')
        p_scroll = ttk.Scrollbar(tree_wrap, command=self.part_tree.yview)
        self.part_tree.configure(yscrollcommand=p_scroll.set)
        self.part_tree.pack(side='left', fill='both', expand=True)
        p_scroll.pack(side='right', fill='y')

    def button(self, parent, text, command, primary=False, pady=10, padx=18):
        return tk.Button(
            parent, text=text, command=command, font=('Microsoft YaHei UI', 9, 'bold'),
            bg=GREEN if primary else SOFT_GREEN,
            fg=WHITE if primary else INK,
            activebackground='#345f4a', activeforeground=WHITE,
            relief='flat', borderwidth=0, padx=padx, pady=pady, cursor='hand2',
        )

    def _load_local_backups_sync(self):
        try:
            import toolbox_engine
            self.local_backups = toolbox_engine.list_local_backups()
        except Exception:
            pass
        dat4_items = [
            f"[{item['body']}] {item['name']}（版本 {item.get('version', '?')}）"
            if item.get('body') and item['body'] != '默认'
            else f"{item['name']}（版本 {item.get('version', '?')}）"
            for item in self.local_backups.get('dat4', [])
        ]
        self.dat4_combo['values'] = dat4_items
        if dat4_items and not self.dat4_backup_var.get():
            self.dat4_backup_var.set(dat4_items[0])
        p1_items = [
            f"[{item['body']}] {item['name']}（{format_bytes(item['bytes'])}）"
            if item.get('body') and item['body'] != '默认'
            else f"{item['name']}（{format_bytes(item['bytes'])}）"
            for item in self.local_backups.get('p1', [])
        ]
        self.p1_combo['values'] = p1_items
        if p1_items and not self.p1_backup_var.get():
            self.p1_backup_var.set(p1_items[0])

    def _populate_partitions(self, parts):
        self.partitions_data = parts or []
        for iid in self.part_tree.get_children():
            self.part_tree.delete(iid)
        for row in self.partitions_data:
            self.part_tree.insert('', 'end', values=(
                row.get('name', ''),
                format_bytes(int(row.get('size_bytes', 0))),
                row.get('mount_point') or '-',
                row.get('description', ''),
            ))

    def refresh(self):
        busy = bool(getattr(self.jobs, 'busy', False))
        # Independent top-bar actions: ALWAYS enabled unless busy or Windows driver requires reboot
        indep_state = 'disabled' if (busy or self.driver_blocked) else 'normal'
        self.enter_btn.configure(state=indep_state)
        self.restore_btn.configure(state=indep_state)

        # Backup & Flash operations require active Service Mode (and not busy / driver_blocked)
        svc_btn_state = 'normal' if (self.service_active and not busy and not self.driver_blocked) else 'disabled'
        for btn in self._service_dependent_buttons:
            btn.configure(state=svc_btn_state)

        if self.driver_blocked:
            self.service_status_var.set('● 驱动需要重启电脑后生效，请保存工作并重启 Windows')
            self.service_status_lbl.configure(fg=WARN)
        elif self.service_active:
            body_part = f'机身 {self.body_tag}' if self.body_tag and self.body_tag != 'default' else '已连接'
            ver_part = f' | 版本 {self.current_version}' if self.current_version else ''
            part_cnt = f' | {len(self.partitions_data)} 个分区' if self.partitions_data else ''
            self.service_status_var.set(f'● 已进入服务模式（{body_part}{ver_part}{part_cnt}）— 可直接备份或刷写')
            self.service_status_lbl.configure(fg=GREEN)
        else:
            self.service_status_var.set('● 未进入服务模式（顶部「进入服务模式」与「恢复 USB」随时可用）')
            self.service_status_lbl.configure(fg=MUTED)

    def _dispatch(self, cmd: str, args: dict | None = None, label: str = ''):
        if getattr(self.jobs, 'busy', False):
            return
        if self.driver_blocked:
            messagebox.showwarning('需要重启电脑', 'Windows 驱动变更需要重启电脑后生效，请先重启电脑。', parent=self.root)
            return
        self.current_action = cmd
        self.progress_text.set(label or '正在执行…')
        self.result.set(label or '正在执行，请稍候…')
        self.bar.configure(mode='indeterminate', value=0)
        self.bar.start(16)
        self.jobs.start(cmd, args or {})
        self.refresh()

    # ---- Independent Action 1: 进入服务模式 ----
    def enter_service(self):
        self._dispatch('enter_service', {}, '正在进入服务模式并启动预编译工作器…')

    # ---- Independent Action 2: 恢复 USB ----
    def recover_usb(self):
        self._dispatch('recover_usb', {}, '正在退出服务模式并恢复普通 USB…')

    # ---- Flash Tab · Step 1: 修改版本号 ----
    def flash_step1_version(self):
        target = self.ver_entry_var.get().strip()
        if not target:
            messagebox.showerror('版本号无效', '请输入目标版本号（例如 6.00）。', parent=self.root)
            return
        if not messagebox.askokcancel(
            '确认第一步：修改版本号',
            f'即将将相机 /setting/updater/dat4 修改为 {target}（写入前自动备份原版本）。\n\n是否继续？',
            parent=self.root,
        ):
            return
        self._dispatch('set_version', {'target_version': target}, f'第一步：正在将版本号修改为 {target}…')

    def restore_dat4_backup(self):
        idx = self.dat4_combo.current()
        items = self.local_backups.get('dat4', [])
        if idx < 0 or idx >= len(items):
            messagebox.showinfo('未选择备份', '请先选择一份已保存的版本号备份。', parent=self.root)
            return
        ver = items[idx].get('version')
        if not ver:
            messagebox.showerror('备份无效', '所选备份文件无法解析出有效版本号。', parent=self.root)
            return
        if not messagebox.askokcancel('确认恢复版本号', f'即将把相机版本号恢复为 {ver}（来源：{items[idx]["name"]}），是否继续？', parent=self.root):
            return
        self._dispatch('set_version', {'target_version': ver}, f'正在恢复版本号至 {ver}…')

    # ---- Flash Tab · Step 2: 免签 ----
    def flash_step2_bypass(self):
        if not messagebox.askokcancel(
            '确认第二步：写入免签补丁',
            '即将执行：\n'
            '1. 流式备份完整原厂 p1（25.1 MB）并核验兼容性；\n'
            '2. 写入四点免签跨版本放行补丁（VerifySignature / isVersionOK / 两处 chkFirmInfo_before）；\n'
            '3. 立即执行独立完整回读校验。\n\n请保持相机供电与 USB 稳定，是否继续？',
            parent=self.root,
        ):
            return
        self._dispatch('patch_p1', {}, '第二步：正在备份并写入 p1 免签补丁…')

    def inspect_p1_status(self):
        self._dispatch('refresh_info', {'read_p1': True}, '正在流式读取并检测 p1 状态…')

    def restore_p1_from_saved(self):
        idx = self.p1_combo.current()
        items = self.local_backups.get('p1', [])
        if idx < 0 or idx >= len(items):
            messagebox.showinfo('未选择备份', '请先选择一份本地已保存的 p1 备份。', parent=self.root)
            return
        chosen = items[idx]['path']
        body_note = f"（来源机身：{items[idx]['body']}）" if items[idx].get('body') and items[idx]['body'] != '默认' else ''
        if not messagebox.askokcancel('确认还原 p1', f'即将还原本地备份：\n{items[idx]["name"]}{body_note}\n\n还原前会先备份当前 p1，是否继续？', parent=self.root):
            return
        self._dispatch('restore_p1', {'backup_path': chosen}, '正在从本地备份还原 p1…')

    def restore_p1_from_dialog(self):
        chosen = filedialog.askopenfilename(
            parent=self.root,
            title='选择要还原的 p1 完整备份 (.bin) 或 initrd.img',
            initialdir=self.local_backups.get('root', str(data_root(bridge.ROOT))),
            filetypes=[('p1 / initrd 备份', '*.bin *.img'), ('所有文件', '*.*')],
        )
        if not chosen:
            return
        if not messagebox.askokcancel('确认还原 p1', f'即将使用以下文件还原 /dev/cnflasha1：\n{chosen}\n\n还原前会先备份当前 p1，是否继续？', parent=self.root):
            return
        self._dispatch('restore_p1', {'backup_path': chosen}, '正在从所选文件还原 p1…')

    # ---- Backup Tab (USB-only streaming) ----
    def choose_backup_dir(self):
        chosen = filedialog.askdirectory(
            parent=self.root,
            title='选择 USB 流式备份保存目录',
            initialdir=self.custom_backup_dir or self.local_backups.get('root', str(data_root(bridge.ROOT))),
        )
        if chosen:
            self.custom_backup_dir = chosen
            self.backup_dir_var.set(chosen)

    def refresh_partitions(self):
        self._dispatch('refresh_info', {'read_p1': False}, '正在刷新相机分区列表…')

    def backup_key_partitions(self):
        self._dispatch(
            'backup_pc',
            {'partitions': ['cnflasha1', 'nflasha2', 'nflasha8'], 'output_dir': self.custom_backup_dir},
            '正在通过 USB 流式备份关键分区 (p1+p2+p8)…',
        )

    def backup_selected_partition(self):
        sel = self.part_tree.selection()
        if not sel:
            messagebox.showinfo('未选择分区', '请先在下方分区列表中选中至少一个分区。', parent=self.root)
            return
        names = [self.part_tree.item(iid, 'values')[0] for iid in sel]
        self._dispatch(
            'backup_pc',
            {'partitions': names, 'output_dir': self.custom_backup_dir},
            f"正在通过 USB 流式备份 {', '.join(names)}…",
        )

    def _apply_result(self, action: str, payload: dict):
        if not isinstance(payload, dict):
            return
        if 'active' in payload:
            self.service_active = bool(payload['active'])
        if payload.get('body_tag'):
            self.body_tag = str(payload['body_tag'])
        ws = payload.get('worker_status')
        if isinstance(ws, dict) and ws.get('dat4_version'):
            self.current_version = str(ws['dat4_version'])
            self.cur_ver_var.set(f"当前版本：{self.current_version}（{ws.get('dat4_hex', '')}）")
        dat4 = payload.get('dat4')
        if isinstance(dat4, dict) and dat4.get('new_version'):
            self.current_version = str(dat4['new_version'])
            self.step1_done = True
            self.cur_ver_var.set(f"当前版本：{self.current_version}（第一步已完成，重启相机后刷新显示）")
        p1 = payload.get('p1')
        if isinstance(p1, dict) and p1.get('trust_label'):
            self.p1_label = str(p1['trust_label'])
            if p1.get('bypass_ready'):
                self.step2_done = True
            self.p1_status_var.set(f"状态：{self.p1_label}（{str(p1.get('p1_sha256', ''))[:12]}…）")
        if isinstance(payload.get('partitions'), list):
            self._populate_partitions(payload['partitions'])
        if action == 'recover_usb':
            self.service_active = False
            if payload.get('phase') in ('USB_RESTORE_WINDOWS_RESTART', 'WINDOWS_RESTART_REQUIRED'):
                self.driver_blocked = True

    def poll(self):
        if self.closed:
            return
        if self._poll_id is not None:
            self.root.after_cancel(self._poll_id)
            self._poll_id = None
        for _ in range(400):
            try:
                event, value = self.jobs.events.get_nowait()
            except queue.Empty:
                break
            if event == 'started':
                if value.get('folder'):
                    self.last_folder = value['folder']
            elif event == 'line':
                self.log.configure(state='normal')
                self.log.insert('end', value + '\n')
                if int(self.log.index('end-1c').split('.')[0]) > 800:
                    self.log.delete('1.0', '150.0')
                self.log.see('end')
                self.log.configure(state='disabled')
            elif event == 'progress':
                self.bar.stop()
                self.bar.configure(mode='determinate', value=value[0] * 100)
                self.progress_text.set(value[1])
            elif event == 'finished':
                self.bar.stop()
                action = str(value.get('action') or self.current_action or '')
                ok = value.get('phase') == 'SUCCESS'
                self.bar.configure(mode='determinate', value=100 if ok else 0)
                self.progress_text.set('完成' if ok else '已停止')
                payload = value.get('result') or {}
                self._apply_result(action, payload)
                if value.get('folder'):
                    self.last_folder = value['folder']
                diag = value.get('diagnostic') or payload.get('diagnostic') or {}
                if diag.get('code') == 'WINDOWS_RESTART_REQUIRED' or '重启电脑' in str(value.get('summary') or ''):
                    self.driver_blocked = True
                self._load_local_backups_sync()
                self.result.set(str(value.get('summary') or ('操作已完成。' if ok else '操作已停止，请查看日志。')))
                if not ok and not self.log_open:
                    self.toggle_log()
            elif event == 'error':
                self.bar.stop()
                self.progress_text.set('已停止')
                self.result.set('操作已停止：' + str(value))
                if not self.log_open:
                    self.toggle_log()
            elif event == 'idle':
                self.current_action = None
                self.refresh()
        self._poll_id = self.root.after(150, self.poll)

    def toggle_log(self):
        self.log_open = not self.log_open
        if self.log_open:
            self.log_frame.pack(fill='both', expand=False, pady=(8, 0))
            self.log_button.configure(text='隐藏日志')
        else:
            self.log_frame.pack_forget()
            self.log_button.configure(text='查看日志')

    def open_records(self):
        target = Path(self.last_folder) if self.last_folder and Path(self.last_folder).exists() else data_root(bridge.ROOT)
        target.mkdir(parents=True, exist_ok=True)
        os.startfile(str(target))

    def close(self):
        if getattr(self.jobs, 'busy', False):
            messagebox.showinfo('正在执行操作', '当前有相机通信或写入任务正在运行，请等待结束后再关闭。', parent=self.root)
            return
        self.closed = True
        if self._poll_id is not None:
            self.root.after_cancel(self._poll_id)
            self._poll_id = None
        shutdown = getattr(self.jobs, 'shutdown', None)
        if callable(shutdown):
            shutdown()
        self.root.destroy()


def main():
    bridge.verify_release()
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == '__main__':
    main()
