"""M4 Camera Tool 1.04 Desktop Toolbox UI (Tkinter, 4-tab layout)."""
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

BG, WHITE, INK, MUTED, GREEN, SOFT_GREEN, WARN = (
    '#f3f5f1', '#ffffff', '#203b2d', '#627367', '#28654f', '#e7ede3', '#9b5b17'
)
PROJECT_URL = 'https://github.com/Erlla/sony-a7m4-custom-firmware'
NEW = {'CONNECTION_STOPPED', 'NO_FLOW', 'COMPLETE', 'CANCELLED_BEFORE_DEVICE', 'READ_REJECTED_COMPLETE', 'ABANDONED_BEFORE_MENU'}


def presentation(state):
    phase = state.get('phase', 'NO_FLOW')
    detail_error = diagnostic_summary(state.get('diagnostic')) or state.get('error') or ''
    if phase == 'WINDOWS_RESTART_REQUIRED' or state.get('usb_recovery') == 'WINDOWS_RESTART_REQUIRED':
        return (
            '请重启电脑',
            'Windows 驱动变更需要重启电脑才能生效。\n请保存工作、重启电脑后再打开工具。',
            '重启电脑后再打开',
            None,
        )
    if phase == 'COMPLETE' and state.get('ready_for_camera_install'):
        ver_before = state.get('dat4_before') or '原版本'
        ver_after = state.get('dat4_version') or '6.00'
        p1_label = state.get('p1_after_label') or '四点免签放行已验证'
        usb_note = (
            '普通 USB 已自动恢复。'
            if state.get('normal_usb_restored')
            else (state.get('usb_recovery_message') or '如需电脑传图，可随时点击“恢复普通 USB”。')
        )
        return (
            '准备完成，可回相机手动安装',
            f'• 版本号：{ver_before} → {ver_after}（重启相机后生效，无倒计时限制）\n'
            f'• 更新器：{p1_label}\n'
            f'• USB 状态：{usb_note}\n\n'
            '下一步操作：\n'
            '1  拔下 USB 数据线。\n'
            '2  关闭相机并重新开机一次（使机身显示版本刷新为 6.00）。\n'
            '3  进入相机「设置 → 设置选项 → 版本 → 软件更新」，手动安装卡槽 1 根目录的 BODYDATA.DAT。',
            '重新运行一键准备',
            'simple-start',
        )
    if phase == 'COMPLETE':
        return (
            '本轮操作已结束',
            '需要恢复电脑的相机存储连接时，可点击“恢复普通 USB”；也可以再次运行一键准备。',
            '一键改 6.00 并免签放行',
            'simple-start',
        )
    if phase == 'MENU_CONNECTION_STOPPED':
        if state.get('preread_failure_cleaned'):
            return (
                '普通连接需要恢复',
                detail_error or '上一轮旧版连接异常已清理，请先点击“恢复普通 USB”。',
                '恢复普通 USB',
                'simple-recover-usb',
            )
        return (
            '旧版会话待继续',
            detail_error or '检测到旧版 1.03 待续状态，请确认连接或直接使用 1.04 一键准备。',
            '检查连接并继续',
            'simple-continue',
        )
    if phase == 'CONNECTION_STOPPED':
        return (
            '尚未修改相机',
            (detail_error or state.get('error') or '连接检查未通过，未修改相机任何字节。')
            + '\n请确认相机开机并处于 USB 海量存储模式，可先点击“恢复普通 USB”后重试。',
            '重新一键准备',
            'simple-start',
        )
    if phase == 'CANCELLED_BEFORE_DEVICE':
        return (
            '尚未开始相机读写',
            detail_error or state.get('error') or '本地准备阶段已停止，未修改相机。',
            '重新一键准备',
            'simple-start',
        )
    if phase in {'PREPARING', 'PATCH_RUNNING', 'READ_STARTING', 'PATCH_PREPARING', 'DAT4_VERIFIED', 'WRITE_STARTING', 'READBACK_STARTING'}:
        return (
            '正在准备相机',
            '请保持相机开机、电量充足与 USB 连接稳定，等待软件自动完成备份、改版本与免签放行。',
            '正在处理…',
            None,
        )
    if phase in NEW:
        return (
            '一键准备免 Fastboot 升级',
            '1  自行将适用的 BODYDATA.DAT 放入相机卡槽 1 存储卡根目录。\n'
            '2  相机开机，以 USB 海量存储模式（MSC）连接电脑并保持电量充足。\n'
            '3  点击下方按钮：单次会话内自动完成「备份 p1 与原版本 → 版本设为 6.00 → 写入 p1 四点免签放行 → 独立回读验证 → 自动尝试恢复普通 USB」。',
            '一键改 6.00 并免签放行',
            'simple-start',
        )
    return (
        '操作需要核对',
        detail_error or '请先查看下方日志和运行记录，暂不要重复写入；如需恢复电脑连接请点击“恢复普通 USB”。',
        '恢复普通 USB',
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
        self.jobs = jobs or bridge.Jobs()
        self.flow_reader = flow_reader
        self.patch_reader = patch_reader
        self.closed = False
        self.current_action = None
        self.last_folder = None
        self.started_at = None
        self._poll_id = None
        self.log_open = False
        self.last_phase = None
        self.state = self.flow_reader()
        self.previous_phase = None
        self.usb_message = None
        self.windows_restart = False
        self.last_output_at = None
        self.action = 'simple-start'
        self.partitions_data = []
        self.local_backups = {'root': str(data_root(bridge.ROOT) / 'backups'), 'p1': [], 'dat4': [], 'other': []}

        root.title(f'M4 相机工具 {VERSION}')
        root.configure(bg=BG)
        root.geometry('960x760+35+25')
        root.minsize(820, 680)
        root.protocol('WM_DELETE_WINDOW', self.close)
        root.option_add('*Font', ('Microsoft YaHei UI', 10))
        icon = bridge.DELIVERY / 'M4.ico'
        if icon.exists():
            try:
                root.iconbitmap(str(icon))
            except Exception:
                pass

        style = ttk.Style(root)
        style.theme_use('clam')
        style.configure('Horizontal.TProgressbar', background=GREEN, troughcolor='#e5ece2', borderwidth=0)
        style.configure('TNotebook', background=BG, borderwidth=0)
        style.configure('TNotebook.Tab', background=SOFT_GREEN, foreground=INK, padding=(14, 7), font=('Microsoft YaHei UI', 10, 'bold'))
        style.map('TNotebook.Tab', background=[('selected', WHITE)], foreground=[('selected', GREEN)])
        style.configure('Treeview', background=WHITE, fieldbackground=WHITE, foreground=INK, rowheight=26)
        style.configure('Treeview.Heading', background=SOFT_GREEN, foreground=INK, font=('Microsoft YaHei UI', 10, 'bold'))

        outer = tk.Frame(root, bg=BG)
        outer.pack(fill='both', expand=True, padx=24, pady=18)

        # Header
        header = tk.Frame(outer, bg=BG)
        header.pack(fill='x', pady=(0, 12))
        tk.Label(header, text='M4 相机工具箱', font=('Microsoft YaHei UI', 20, 'bold'), bg=BG, fg=INK).pack(side='left')
        tk.Label(header, text=f'v{VERSION} · 单会话预编译 RPC · 免倒计时', bg=BG, fg=MUTED).pack(side='right', pady=(8, 0))

        # Tabs
        self.notebook = ttk.Notebook(outer)
        self.notebook.pack(fill='both', expand=True)

        self._build_oneclick_tab()
        self._build_version_tab()
        self._build_p1_tab()
        self._build_backup_tab()

        # Global progress & result bar
        status_box = tk.Frame(outer, bg=BG)
        status_box.pack(fill='x', pady=(10, 4))
        self.result = tk.StringVar(value='')
        tk.Label(status_box, textvariable=self.result, bg=BG, fg=INK, anchor='w', wraplength=880, justify='left').pack(fill='x', pady=(0, 4))
        self.bar = ttk.Progressbar(status_box, mode='determinate', maximum=100)
        self.bar.pack(fill='x')
        self.progress_text = tk.StringVar(value='')
        self.progress_label = tk.Label(status_box, textvariable=self.progress_text, bg=BG, fg=MUTED, justify='left', anchor='w', wraplength=880)
        self.progress_label.pack(fill='x', pady=(3, 4))

        # Collapsible log panel
        self.logs = tk.Frame(outer, bg=BG)
        self.log = tk.Text(self.logs, height=6, wrap='word', state='disabled', bg='#edf1e9', relief='flat', font=('Consolas', 9))
        self.log.pack(fill='both', expand=True)

        # Footer
        footer = tk.Frame(outer, bg=BG)
        footer.pack(side='bottom', fill='x', pady=(6, 0))
        self.security_notice = tk.Label(
            footer,
            text='提示：使用前建议暂时关闭杀毒软件拦截；操作结束后及时恢复防护。本工具不读取或安装卡内 BODYDATA.DAT。',
            bg=BG, fg=WARN, font=('Microsoft YaHei UI', 9), wraplength=880, justify='left',
        )
        self.security_notice.pack(anchor='w', pady=(0, 6))
        links = tk.Frame(footer, bg=BG)
        links.pack(fill='x')
        self.log_button = self.button(links, '查看日志', self.toggle_log, pady=6, padx=12)
        self.log_button.pack(side='left')
        self.button(links, '打开备份目录', self.open_backups, pady=6, padx=12).pack(side='left', padx=(8, 0))
        self.button(links, '打开运行记录', self.open_records, pady=6, padx=12).pack(side='left', padx=(8, 0))
        self.button(links, '使用说明', lambda: self.open_path(bridge.DELIVERY / '使用说明.md'), pady=6, padx=12).pack(side='right')
        self.project_link = tk.Button(
            links, text='GitHub 项目', command=self.open_project,
            bg=BG, fg=GREEN, activebackground=BG, activeforeground=INK,
            font=('Microsoft YaHei UI', 10, 'underline'), relief='flat', borderwidth=0, cursor='hand2',
        )
        self.project_link.pack(side='right', padx=(0, 14))

        self.action_buttons = [
            self.primary, self.restore,
            self.ver_inspect_btn, self.ver_apply_btn, self.ver_restore_btn,
            self.p1_inspect_btn, self.p1_patch_btn, self.p1_restore_file_btn, self.p1_restore_saved_btn,
            self.bk_refresh_btn, self.bk_key_btn, self.bk_selected_btn,
        ]
        self._load_local_backups_sync()
        root.bind('<Configure>', self.resize)
        self.refresh()
        self._poll_id = root.after(120, self.poll)

    def _build_oneclick_tab(self):
        tab = tk.Frame(self.notebook, bg=WHITE, padx=24, pady=20)
        self.notebook.add(tab, text=' 一键准备升级 ')
        self.title = tk.StringVar()
        self.detail = tk.StringVar()
        self.timer = tk.StringVar(value='')
        tk.Label(tab, textvariable=self.title, font=('Microsoft YaHei UI', 18, 'bold'), bg=WHITE, fg=INK).pack(anchor='w')
        self.description = tk.Label(tab, textvariable=self.detail, bg=WHITE, fg=MUTED, justify='left', anchor='w', wraplength=840)
        self.description.pack(fill='x', pady=(10, 14))

        self.ready = tk.BooleanVar(value=False)
        self.confirmation = tk.Checkbutton(
            tab, text='相机已开机，USB 海量存储已连接，电量充足（建议 ≥ 50%）',
            variable=self.ready, command=self.refresh, bg=WHITE, fg=INK,
            activebackground=WHITE, anchor='w', highlightthickness=0,
        )
        self.confirmation.pack(fill='x', pady=(0, 10))
        self.timer_label = tk.Label(tab, textvariable=self.timer, bg=WHITE, fg=GREEN, justify='left', wraplength=840)
        self.timer_label.pack(anchor='w', pady=(0, 8))

        controls = tk.Frame(tab, bg=WHITE)
        controls.pack(fill='x', pady=(4, 0))
        self.primary = self.button(controls, '一键改 6.00 并免签放行', self.advance, primary=True)
        self.primary.pack(side='left')
        self.restore = self.button(controls, '恢复普通 USB', self.recover_usb)
        self.restore.pack(side='left', padx=(12, 0))
        self.issue = self.button(controls, '遇到问题', self.failure)

    def _build_version_tab(self):
        tab = tk.Frame(self.notebook, bg=WHITE, padx=24, pady=18)
        self.notebook.add(tab, text=' 版本号管理 (dat4) ')
        tk.Label(tab, text='修改相机报告版本号（/setting/updater/dat4）', font=('Microsoft YaHei UI', 14, 'bold'), bg=WHITE, fg=INK).pack(anchor='w')
        tk.Label(
            tab,
            text='以原子文件方式修改 /setting/updater/dat4（2 字节 BCD），修改前自动备份原始 dat4_*.orig。\n'
                 '设为 6.00 后，重启相机一次即可在相机原生菜单中放行 6.01+ 自定义固件或官方 6.02 固件，无时间窗口限制。',
            bg=WHITE, fg=MUTED, justify='left', anchor='w', wraplength=840,
        ).pack(fill='x', pady=(6, 12))

        row1 = tk.Frame(tab, bg=WHITE)
        row1.pack(fill='x', pady=(0, 12))
        self.cur_ver_var = tk.StringVar(value='当前已读取版本：尚未读取')
        tk.Label(row1, textvariable=self.cur_ver_var, font=('Microsoft YaHei UI', 11, 'bold'), bg=WHITE, fg=GREEN).pack(side='left')
        self.ver_inspect_btn = self.button(row1, '读取相机当前版本', lambda: self.run('toolbox-inspect', ['--no-read-p1']), pady=6, padx=14)
        self.ver_inspect_btn.pack(side='right')

        presets = tk.Frame(tab, bg=WHITE)
        presets.pack(fill='x', pady=(0, 12))
        tk.Label(presets, text='快捷预设：', bg=WHITE, fg=INK).pack(side='left')
        self.target_ver_var = tk.StringVar(value='6.00')
        for preset, tip in (('6.00', '6.00（推荐）'), ('6.01', '6.01'), ('6.02', '6.02'), ('0.00', '0.00')):
            self.button(presets, tip, lambda v=preset: self.target_ver_var.set(v), pady=5, padx=12).pack(side='left', padx=(6, 0))

        custom_row = tk.Frame(tab, bg=WHITE)
        custom_row.pack(fill='x', pady=(0, 14))
        tk.Label(custom_row, text='目标版本（X.YY）：', bg=WHITE, fg=INK).pack(side='left')
        ttk.Entry(custom_row, textvariable=self.target_ver_var, width=10).pack(side='left', padx=(6, 12))
        self.ver_apply_btn = self.button(custom_row, '写入目标版本号', self.apply_custom_version, primary=True, pady=7, padx=16)
        self.ver_apply_btn.pack(side='left')

        restore_row = tk.Frame(tab, bg=WHITE)
        restore_row.pack(fill='x', pady=(8, 0))
        tk.Label(restore_row, text='本地 dat4 历史备份：', bg=WHITE, fg=INK).pack(side='left')
        self.dat4_backup_var = tk.StringVar(value='')
        self.dat4_combo = ttk.Combobox(restore_row, textvariable=self.dat4_backup_var, state='readonly', width=42)
        self.dat4_combo.pack(side='left', padx=(6, 10))
        self.ver_restore_btn = self.button(restore_row, '恢复此备份版本', self.restore_dat4_backup, pady=6, padx=14)
        self.ver_restore_btn.pack(side='left')

    def _build_p1_tab(self):
        tab = tk.Frame(self.notebook, bg=WHITE, padx=24, pady=18)
        self.notebook.add(tab, text=' 更新器与还原 (p1) ')
        tk.Label(tab, text='更新器校验器检测、四点免签放行与备份还原（/dev/cnflasha1）', font=('Microsoft YaHei UI', 14, 'bold'), bg=WHITE, fg=INK).pack(anchor='w')
        tk.Label(
            tab,
            text='所有写入操作均先流式保存 25,100,288 B 完整备份，通过差异窗口原子提交（遇错自动逆序回滚），写后自动独立完整回读校验。',
            bg=WHITE, fg=MUTED, justify='left', anchor='w', wraplength=840,
        ).pack(fill='x', pady=(6, 12))

        self.p1_status_var = tk.StringVar(value='p1 状态：尚未检测')
        tk.Label(tab, textvariable=self.p1_status_var, font=('Microsoft YaHei UI', 10, 'bold'), bg=WHITE, fg=GREEN, justify='left', wraplength=840).pack(anchor='w', pady=(0, 12))

        btns = tk.Frame(tab, bg=WHITE)
        btns.pack(fill='x', pady=(0, 14))
        self.p1_inspect_btn = self.button(btns, '读取并检测 p1 状态', lambda: self.run('toolbox-inspect', []), pady=8, padx=14)
        self.p1_inspect_btn.pack(side='left')
        self.p1_patch_btn = self.button(btns, '仅写入四点免签放行', self.patch_p1_only, primary=True, pady=8, padx=14)
        self.p1_patch_btn.pack(side='left', padx=(10, 0))
        self.p1_restore_file_btn = self.button(btns, '选择备份文件还原 p1…', self.restore_p1_from_dialog, pady=8, padx=14)
        self.p1_restore_file_btn.pack(side='left', padx=(10, 0))

        saved_row = tk.Frame(tab, bg=WHITE)
        saved_row.pack(fill='x', pady=(6, 0))
        tk.Label(saved_row, text='本地已自动保存的 p1 备份：', bg=WHITE, fg=INK).pack(side='left')
        self.p1_backup_var = tk.StringVar(value='')
        self.p1_combo = ttk.Combobox(saved_row, textvariable=self.p1_backup_var, state='readonly', width=48)
        self.p1_combo.pack(side='left', padx=(6, 10))
        self.p1_restore_saved_btn = self.button(saved_row, '还原所选备份', self.restore_p1_from_saved, pady=6, padx=14)
        self.p1_restore_saved_btn.pack(side='left')

    def _build_backup_tab(self):
        tab = tk.Frame(self.notebook, bg=WHITE, padx=24, pady=16)
        self.notebook.add(tab, text=' 分区备份 ')
        top = tk.Frame(tab, bg=WHITE)
        top.pack(fill='x', pady=(0, 10))
        tk.Label(top, text='备份目标：', bg=WHITE, fg=INK, font=('Microsoft YaHei UI', 10, 'bold')).pack(side='left')
        self.backup_dest = tk.StringVar(value='sd')
        tk.Radiobutton(top, text='相机 SD 卡 A7IV_BACKUP/（板端高速直拷，推荐）', variable=self.backup_dest, value='sd', bg=WHITE, fg=INK, activebackground=WHITE).pack(side='left', padx=(8, 12))
        tk.Radiobutton(top, text='经 USB 流式保存到电脑', variable=self.backup_dest, value='pc', bg=WHITE, fg=INK, activebackground=WHITE).pack(side='left')

        btn_row = tk.Frame(tab, bg=WHITE)
        btn_row.pack(fill='x', pady=(0, 10))
        self.bk_key_btn = self.button(btn_row, '一键备份关键分区（cnflasha1 + nflasha2 + nflasha8）', self.backup_key_partitions, primary=True, pady=7, padx=14)
        self.bk_key_btn.pack(side='left')
        self.bk_refresh_btn = self.button(btn_row, '刷新相机分区列表', lambda: self.run('toolbox-inspect', ['--no-read-p1']), pady=7, padx=12)
        self.bk_refresh_btn.pack(side='left', padx=(10, 0))
        self.bk_selected_btn = self.button(btn_row, '备份选中分区', self.backup_selected_partition, pady=7, padx=12)
        self.bk_selected_btn.pack(side='left', padx=(10, 0))

        tree_frame = tk.Frame(tab, bg=WHITE)
        tree_frame.pack(fill='both', expand=True)
        self.part_tree = ttk.Treeview(tree_frame, columns=('name', 'size', 'mount', 'desc'), show='headings', height=8)
        for col, title, width in (
            ('name', '分区', 110),
            ('size', '大小', 100),
            ('mount', '挂载点', 110),
            ('desc', '用途说明', 430),
        ):
            self.part_tree.heading(col, text=title)
            self.part_tree.column(col, width=width, anchor='w')
        scroll = ttk.Scrollbar(tree_frame, orient='vertical', command=self.part_tree.yview)
        self.part_tree.configure(yscrollcommand=scroll.set)
        self.part_tree.pack(side='left', fill='both', expand=True)
        scroll.pack(side='right', fill='y')

    def button(self, parent, title, command, primary=False, padx=18, pady=9):
        return tk.Button(
            parent, text=title, command=command,
            bg=GREEN if primary else SOFT_GREEN,
            fg=WHITE if primary else INK,
            activebackground='#345f4a', activeforeground=WHITE,
            relief='flat', borderwidth=0, padx=padx, pady=pady, cursor='hand2',
        )

    def resize(self, event):
        if event.widget == self.root:
            width = max(600, event.width - 110)
            self.description.configure(wraplength=width)
            self.timer_label.configure(wraplength=width)
            self.progress_label.configure(wraplength=width)
            self.security_notice.configure(wraplength=width)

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
        self.state = self.flow_reader()
        display = dict(phase='WINDOWS_RESTART_REQUIRED') if self.windows_restart else self.state
        if self.state.get('phase') in ('COMPLETE', 'CONNECTION_STOPPED') and self.previous_phase != self.state.get('phase'):
            self.ready.set(False)
        self.previous_phase = self.state.get('phase')
        title, detail, label, self.action = presentation(display)
        self.title.set(title)
        self.detail.set(detail)
        self.primary.configure(text=label)
        fresh = display.get('phase') in NEW
        if fresh:
            if not self.confirmation.winfo_manager():
                self.confirmation.pack(fill='x', pady=(0, 10), before=self.timer_label)
        else:
            self.confirmation.pack_forget()
        enabled = self.action is not None and (not self.jobs.busy) and (not fresh or self.ready.get())
        self.primary.configure(state='normal' if enabled else 'disabled')
        for btn in self.action_buttons:
            if btn is self.primary:
                continue
            btn.configure(state='disabled' if self.jobs.busy else 'normal')
        if self.usb_message and not self.jobs.busy:
            self.result.set(self.usb_message)

    def run(self, action, arguments=None):
        if action not in bridge.ALLOWED or self.jobs.busy:
            return False
        try:
            self.jobs.start(action, arguments or [])
            self.current_action = action
            self.started_at = time.monotonic()
            self.last_output_at = self.started_at
            self.last_phase = None
            self.usb_message = None
            self.result.set('正在处理，请保持相机开机与 USB 连接稳定…')
            self.progress_text.set('')
            self.bar.configure(mode='indeterminate')
            self.bar.start(12)
            self.refresh()
            return True
        except Exception as error:
            self.result.set('操作未开始：' + str(error))
            return False

    def advance(self):
        self.refresh()
        if self.primary.cget('state') != 'normal':
            return
        if self.action == 'simple-recover-usb':
            self.recover_usb()
            return
        arguments = ['--ready'] if self.action == 'simple-start' else []
        self.run(self.action, arguments)

    def failure(self):
        if messagebox.askokcancel('保留本轮记录', '停止后续操作并保留运行记录。', parent=self.root):
            self.run('simple-failure')

    def recover_usb(self):
        self.refresh()
        if self.restore.cget('state') == 'normal':
            self.run('simple-recover-usb', [])

    def apply_custom_version(self):
        target = self.target_ver_var.get().strip()
        if not messagebox.askokcancel(
            '确认修改版本号',
            f'即将把相机 /setting/updater/dat4 修改为：{target}\n（修改前会自动备份当前版本号，修改后需重启相机一次生效）\n\n是否继续？',
            parent=self.root,
        ):
            return
        self.run('toolbox-set-version', ['--target-version', target])

    def restore_dat4_backup(self):
        idx = self.dat4_combo.current()
        items = self.local_backups.get('dat4', [])
        if idx < 0 or idx >= len(items) or not items[idx].get('version'):
            messagebox.showinfo('未选择有效备份', '请先从下拉框选择一份本地 dat4_*.orig 备份。', parent=self.root)
            return
        ver = items[idx]['version']
        if not messagebox.askokcancel('确认恢复版本号', f'即将把相机版本号恢复为备份值：{ver}。\n是否继续？', parent=self.root):
            return
        self.run('toolbox-set-version', ['--target-version', ver])

    def patch_p1_only(self):
        if not messagebox.askokcancel(
            '确认写入免签放行',
            '即将读取并备份完整 p1 分区，写入 4 点免签跨版本放行补丁，并在同会话内独立完整回读校验。\n请保持相机供电与 USB 稳定，是否继续？',
            parent=self.root,
        ):
            return
        self.run('toolbox-patch-p1', [])

    def restore_p1_from_dialog(self):
        chosen = filedialog.askopenfilename(
            parent=self.root,
            title='选择 p1 备份文件（p1.bin 或 initrd.img）',
            initialdir=self.local_backups.get('root', str(data_root(bridge.ROOT))),
            filetypes=[('p1 / initrd 备份', '*.bin *.img'), ('所有文件', '*.*')],
        )
        if not chosen:
            return
        if not messagebox.askokcancel('确认还原 p1', f'即将使用以下备份文件还原相机 /dev/cnflasha1：\n{chosen}\n\n还原前会先备份当前 p1，是否继续？', parent=self.root):
            return
        self.run('toolbox-restore-p1', ['--backup', chosen])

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
        self.run('toolbox-restore-p1', ['--backup', chosen])

    def _run_backup(self, partitions_csv: str):
        if self.backup_dest.get() == 'sd':
            self.run('toolbox-backup-sd', ['--partitions', partitions_csv])
        else:
            out_dir = filedialog.askdirectory(
                parent=self.root,
                title='选择电脑备份保存目录',
                initialdir=self.local_backups.get('root', str(data_root(bridge.ROOT))),
            )
            if not out_dir:
                return
            self.run('toolbox-backup-pc', ['--partitions', partitions_csv, '--output-dir', out_dir])

    def backup_key_partitions(self):
        self._run_backup('cnflasha1,nflasha2,nflasha8')

    def backup_selected_partition(self):
        sel = self.part_tree.selection()
        if not sel:
            messagebox.showinfo('未选择分区', '请先点击“刷新相机分区列表”，并在列表中选中一个分区。', parent=self.root)
            return
        name = self.part_tree.item(sel[0], 'values')[0]
        self._run_backup(name)

    def _apply_toolbox_result(self, payload: dict):
        if not isinstance(payload, dict):
            return
        ws = payload.get('worker_status')
        if isinstance(ws, dict) and ws.get('dat4_version'):
            self.cur_ver_var.set(f"当前已读取版本：{ws['dat4_version']}（{ws.get('dat4_hex', '')}）")
        dat4 = payload.get('dat4')
        if isinstance(dat4, dict) and dat4.get('new_version'):
            self.cur_ver_var.set(f"当前已读取版本：{dat4['new_version']}（请重启相机刷新显示）")
        if payload.get('dat4_version'):
            self.cur_ver_var.set(f"当前已读取版本：{payload['dat4_version']}（重启相机后生效）")
        p1 = payload.get('p1')
        if isinstance(p1, dict) and p1.get('trust_label'):
            self.p1_status_var.set(f"p1 状态：{p1['trust_label']}\nSHA-256：{str(p1.get('p1_sha256', ''))[:16]}…")
        elif payload.get('p1_after_label'):
            self.p1_status_var.set(f"p1 状态：{payload['p1_after_label']}\nSHA-256：{str(payload.get('p1_sha256', ''))[:16]}…")
        if isinstance(payload.get('partitions'), list):
            self._populate_partitions(payload['partitions'])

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
                self.last_folder = value['folder']
            elif event == 'line':
                self.last_output_at = time.monotonic()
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
                self.progress_text.set('完成' if value['phase'] == 'SUCCESS' else '操作已停止')
                self.bar.configure(mode='determinate', value=100 if value['phase'] == 'SUCCESS' else 0)
                payload = value.get('result') or {}
                self._apply_toolbox_result(payload)
                self._load_local_backups_sync()
                self.result.set(
                    payload.get('usb_recovery_message') or value.get('summary') or '操作已完成。'
                    if value['phase'] == 'SUCCESS'
                    else value.get('summary') or '操作已停止，请查看日志。'
                )
                if value['phase'] not in ('SUCCESS', 'WAITING') and not self.log_open:
                    self.toggle_log()
                if value.get('action') == 'simple-recover-usb':
                    self.usb_message = payload.get('message')
                    self.windows_restart = payload.get('phase') in ('USB_RESTORE_WINDOWS_RESTART', 'WINDOWS_RESTART_REQUIRED')
                    self.bar.configure(value=100 if payload.get('phase') == 'USB_RESTORE_COMPLETE' else 0)
                    if payload.get('folder'):
                        self.last_folder = payload['folder']
            elif event == 'error':
                self.bar.stop()
                self.progress_text.set('操作已停止')
                self.result.set('操作已停止：' + str(value))
                self.log.configure(state='normal')
                self.log.insert('end', str(value) + '\n')
                self.log.configure(state='disabled')
            elif event == 'idle':
                self.current_action = None
        self.refresh()
        if self.jobs.busy:
            phase = self.state.get('phase')
            if phase != self.last_phase:
                self.last_phase = phase
                labels = {
                    'PREPARING': '正在检查工具与相机连接',
                    'PATCH_RUNNING': '正在连接相机并启动预编译工作器',
                    'READ_STARTING': '正在流式备份完整 p1 分区',
                    'PATCH_PREPARING': '正在核对更新器兼容性',
                    'DAT4_VERIFIED': '版本号已更新，正在准备 p1 四点免签放行',
                    'WRITE_STARTING': '正在事务写入 p1，请勿断开连接',
                    'READBACK_STARTING': '正在执行独立完整回读校验',
                }
                if phase in labels:
                    self.progress_text.set(labels[phase])
            if self.last_output_at is not None and time.monotonic() - self.last_output_at >= 45:
                self.progress_text.set(f'等待相机返回结果，已等待 {int(time.monotonic() - self.last_output_at)} 秒；请保持连接。')
        self._poll_id = self.root.after(150, self.poll)

    def toggle_log(self):
        self.log_open = not self.log_open
        if self.log_open:
            self.logs.pack(fill='both', expand=True, pady=(4, 4))
        else:
            self.logs.pack_forget()
        self.log_button.configure(text='收起日志' if self.log_open else '查看日志')

    def open_path(self, path):
        path = Path(path).resolve()
        if path.exists():
            os.startfile(str(path))

    def open_backups(self):
        p = Path(self.local_backups.get('root', str(data_root(bridge.ROOT) / 'backups')))
        p.mkdir(parents=True, exist_ok=True)
        os.startfile(str(p))

    def open_records(self):
        self.open_path(self.last_folder or self.state.get('folder') or data_root(bridge.ROOT))

    def open_project(self):
        try:
            os.startfile(PROJECT_URL)
        except OSError as error:
            messagebox.showerror('无法打开 GitHub', str(error) + '\n\n' + PROJECT_URL, parent=self.root)

    def close(self):
        if self.jobs.busy:
            messagebox.showinfo('操作仍在进行', '请等待当前操作结束后再关闭窗口。', parent=self.root)
            return False
        self.closed = True
        self.bar.stop()
        if self._poll_id is not None:
            self.root.after_cancel(self._poll_id)
        self.root.destroy()
        return True


def main():
    bridge.verify_release()
    import msvcrt
    bridge.PRIVATE.mkdir(parents=True, exist_ok=True)
    with (bridge.PRIVATE / 'desktop.lock').open('a+b') as handle:
        if handle.seek(0, 2) == 0:
            handle.write(b'0')
            handle.flush()
        handle.seek(0)
        try:
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError:
            root = tk.Tk()
            root.withdraw()
            messagebox.showinfo('M4 相机工具', '软件已经运行，请切回原窗口。', parent=root)
            root.destroy()
            return
        try:
            root = tk.Tk()
            App(root)
            root.mainloop()
        finally:
            handle.seek(0)
            msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)


if __name__ == '__main__':
    main()
