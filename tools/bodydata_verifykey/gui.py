# -*- coding: utf-8 -*-
"""BODYDATA verifyKey 补丁工具 —— tkinter 图形界面。

两个页签：
  ① 打补丁并重新签名：BODYDATA.DAT → verifyKey 入口改成 `mov w0,#0 ; ret`
     → 重建 initrd → 重加密 → RSA 重新签名。
  ② 校验 / 规范核对：独立复算容器、帧检验、签名、四库 stub、p1chksum、
     updater.sum，并与公开方法（GitHub 项目）的每条断言逐项对照。
"""
import os
import queue
import sys
import threading
import traceback

import tkinter as tk
from tkinter import filedialog, messagebox, ttk

if __package__ in (None, ''):
    _REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    if _REPO_ROOT not in sys.path:
        sys.path.insert(0, _REPO_ROOT)
    from tools.bodydata_verifykey import config, pipeline, verify as verify_mod   # noqa: E402
else:
    from . import config, pipeline, verify as verify_mod                          # noqa: E402

STATUS_TEXT = {'ok': '通过', 'fail': '失败', 'warn': '注意', 'skip': '跳过'}
STATUS_TAG = {'ok': 'ok', 'fail': 'fail', 'warn': 'warn', 'skip': 'skip'}


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title('%s %s' % (config.APP_NAME, config.APP_VERSION))
        self.geometry('1020x760')
        self.minsize(900, 660)
        self.q = queue.Queue()
        self.worker = None
        self._build_style()
        self._build_ui()
        self.after(120, self._drain)

    # ---------- 外观 ----------
    def _build_style(self):
        style = ttk.Style(self)
        try:
            style.theme_use('vista')
        except tk.TclError:
            pass
        self.font = ('Microsoft YaHei UI', 10)
        style.configure('.', font=self.font)
        style.configure('Title.TLabel', font=('Microsoft YaHei UI', 15, 'bold'))
        style.configure('Hint.TLabel', foreground='#555')
        style.configure('Go.TButton', font=('Microsoft YaHei UI', 10, 'bold'))
        self.option_add('*TCombobox*Listbox.font', self.font)

    # ---------- 界面 ----------
    def _build_ui(self):
        outer = ttk.Frame(self, padding=12)
        outer.pack(fill='both', expand=True)

        head = ttk.Frame(outer)
        head.pack(fill='x')
        ttk.Label(head, text=config.APP_NAME, style='Title.TLabel').pack(side='left')
        ttk.Label(head, text='v' + config.APP_VERSION, style='Hint.TLabel').pack(side='left', padx=8)
        ttk.Label(head, text='verifyKey → mov w0,#0 ; ret（8 字节）→ 重新签名',
                  style='Hint.TLabel').pack(side='right')

        self.nb = ttk.Notebook(outer)
        self.nb.pack(fill='both', expand=True, pady=(10, 0))
        self.tab_build = ttk.Frame(self.nb, padding=10)
        self.tab_verify = ttk.Frame(self.nb, padding=10)
        self.nb.add(self.tab_build, text=' ① 打补丁并重新签名 ')
        self.nb.add(self.tab_verify, text=' ② 校验 / 规范核对 ')
        self._build_tab_build()
        self._build_tab_verify()

    # ---------- 页签 1 ----------
    def _build_tab_build(self):
        f = self.tab_build
        f.columnconfigure(1, weight=1)

        row = 0
        self.var_src = tk.StringVar()
        row = self._file_row(f, row, '源 BODYDATA.DAT', self.var_src,
                             [('固件包', '*.DAT;*.dat;*.bin'), ('全部文件', '*.*')])
        self.var_out = tk.StringVar()
        row = self._file_row(f, row, '输出 DAT', self.var_out,
                             [('固件包', '*.DAT;*.dat;*.bin'), ('全部文件', '*.*')], save=True)
        self.var_key = tk.StringVar(value=config.DEFAULT_PRIV_PEM)
        row = self._file_row(f, row, '签名私钥 PEM', self.var_key,
                             [('PEM 私钥', '*.pem;*.key'), ('全部文件', '*.*')],
                             hint='默认 %s' % config.KEY_DIR)
        self.var_pub = tk.StringVar(value=config.DEFAULT_PUB_PEM)
        row = self._file_row(f, row, '签名公钥 PEM', self.var_pub,
                             [('PEM 公钥', '*.pem'), ('全部文件', '*.*')],
                             hint='默认同目录；与私钥不配对时拒绝构建')

        box = ttk.LabelFrame(f, text='处理选项', padding=10)
        box.grid(row=row, column=0, columnspan=3, sticky='ew', pady=(12, 0))
        self.var_vk = tk.BooleanVar(value=True)
        self.var_pem = tk.BooleanVar(value=True)
        self.var_force = tk.BooleanVar(value=False)
        ttk.Checkbutton(box, text='把 verifyKey 入口改成 8 字节 stub（4 个更新器库）',
                        variable=self.var_vk).grid(row=0, column=0, sticky='w')
        ttk.Checkbutton(box, text='替换 /etc/VerificationKey.pem 为签名公钥',
                        variable=self.var_pem).grid(row=0, column=1, sticky='w', padx=(24, 0))
        ttk.Checkbutton(box, text='入口字节异常时强制补丁', variable=self.var_force)\
            .grid(row=1, column=0, sticky='w', pady=(6, 0))
        ttk.Label(box, text='（不换公钥时，只有“已信任该私钥”的机身才能安装）',
                  style='Hint.TLabel').grid(row=1, column=1, sticky='w', padx=(24, 0), pady=(6, 0))

        bar = ttk.Frame(f)
        bar.grid(row=row + 1, column=0, columnspan=3, sticky='ew', pady=(14, 0))
        self.btn_go = ttk.Button(bar, text='开始处理', style='Go.TButton', command=self.on_build)
        self.btn_go.pack(side='left')
        self.btn_open = ttk.Button(bar, text='打开输出目录', command=self.open_out)
        self.btn_open.pack(side='left', padx=8)
        self.pb = ttk.Progressbar(bar, mode='determinate', maximum=100)
        self.pb.pack(side='left', fill='x', expand=True, padx=(12, 0))
        self.lbl_stat = ttk.Label(f, text='就绪', style='Hint.TLabel')
        self.lbl_stat.grid(row=row + 2, column=0, columnspan=3, sticky='w', pady=(6, 0))

        self.txt_log = self._log_widget(f, row + 3)

    # ---------- 页签 2 ----------
    def _build_tab_verify(self):
        f = self.tab_verify
        f.columnconfigure(1, weight=1)
        row = 0
        self.var_vdat = tk.StringVar()
        row = self._file_row(f, row, '待校验 DAT', self.var_vdat,
                             [('固件包', '*.DAT;*.dat;*.bin'), ('全部文件', '*.*')])
        self.var_vsrc = tk.StringVar()
        row = self._file_row(f, row, '源包（可选）', self.var_vsrc,
                             [('固件包', '*.DAT;*.dat;*.bin'), ('全部文件', '*.*')],
                             hint='给出后逐帧对比，确认只改了 nflasha1 / updater.sum')
        self.var_vpub = tk.StringVar(value=config.DEFAULT_PUB_PEM)
        row = self._file_row(f, row, '验签公钥 PEM', self.var_vpub,
                             [('PEM 公钥', '*.pem'), ('全部文件', '*.*')],
                             hint='默认同目录；留空则只做包内公钥验证')
        self.var_vkey = tk.StringVar(value=config.DEFAULT_PRIV_PEM)
        row = self._file_row(f, row, '私钥 PEM（核对密钥对）', self.var_vkey,
                             [('PEM 私钥', '*.pem;*.key'), ('全部文件', '*.*')],
                             hint='默认同目录；留空则跳过密钥对检查')
        self.var_deep = tk.BooleanVar(value=True)
        ttk.Checkbutton(f, text='逐帧深度校验（全部 1024B 帧的校验和与末块标志）',
                        variable=self.var_deep).grid(row=row, column=0, columnspan=3,
                                                     sticky='w', pady=(4, 0))
        bar = ttk.Frame(f)
        bar.grid(row=row + 1, column=0, columnspan=3, sticky='ew', pady=(10, 0))
        self.btn_vgo = ttk.Button(bar, text='开始校验', style='Go.TButton', command=self.on_verify)
        self.btn_vgo.pack(side='left')
        self.pb_v = ttk.Progressbar(bar, mode='determinate', maximum=100)
        self.pb_v.pack(side='left', fill='x', expand=True, padx=(12, 0))
        self.lbl_vstat = ttk.Label(f, text='对照公开方法（GitHub 项目）逐项核对可离线验证的断言',
                                   style='Hint.TLabel')
        self.lbl_vstat.grid(row=row + 2, column=0, columnspan=3, sticky='w', pady=(6, 0))

        cols = ('结论', '检查项', '说明')
        self.tree = ttk.Treeview(f, columns=cols, show='headings', height=13)
        self.tree.heading('结论', text='结论')
        self.tree.heading('检查项', text='检查项')
        self.tree.heading('说明', text='说明')
        self.tree.column('结论', width=70, anchor='center', stretch=False)
        self.tree.column('检查项', width=330, anchor='w', stretch=False)
        self.tree.column('说明', width=520, anchor='w')
        self.tree.tag_configure('ok', foreground='#1a7f37')
        self.tree.tag_configure('fail', foreground='#c62828')
        self.tree.tag_configure('warn', foreground='#b26a00')
        self.tree.tag_configure('skip', foreground='#666666')
        vsb = ttk.Scrollbar(f, orient='vertical', command=self.tree.yview)
        self.tree.configure(yscrollcommand=vsb.set)
        self.tree.grid(row=row + 3, column=0, columnspan=3, sticky='nsew', pady=(10, 0))
        vsb.grid(row=row + 3, column=3, sticky='ns', pady=(10, 0))
        f.rowconfigure(row + 3, weight=1)

        self.lbl_concl = ttk.Label(f, text='', font=('Microsoft YaHei UI', 11, 'bold'))
        self.lbl_concl.grid(row=row + 4, column=0, columnspan=4, sticky='w', pady=(8, 0))
        self.txt_vlog = self._log_widget(f, row + 5, height=8)

    # ---------- 小部件 ----------
    def _file_row(self, parent, row, label, var, types, save=False, hint=None):
        ttk.Label(parent, text=label).grid(row=row, column=0, sticky='w', pady=3)
        ent = ttk.Entry(parent, textvariable=var)
        ent.grid(row=row, column=1, sticky='ew', padx=6, pady=3)

        def browse():
            if save:
                path = filedialog.asksaveasfilename(defaultextension='.DAT', filetypes=types,
                                                    initialfile='BODYDATA_mod.DAT',
                                                    title=label)
            else:
                path = filedialog.askopenfilename(filetypes=types, title=label)
            if path:
                var.set(path)
                if label == '源 BODYDATA.DAT' and not self.var_out.get():
                    base, ext = os.path.splitext(path)
                    self.var_out.set(base + '_verifyKey' + (ext or '.DAT'))
        ttk.Button(parent, text='浏览…', width=8, command=browse)\
            .grid(row=row, column=2, sticky='w', pady=3)
        if hint:
            ttk.Label(parent, text=hint, style='Hint.TLabel')\
                .grid(row=row + 1, column=1, sticky='w', padx=6)
            return row + 2
        return row + 1

    def _log_widget(self, parent, row, height=10):
        box = ttk.LabelFrame(parent, text='日志', padding=6)
        box.grid(row=row, column=0, columnspan=4, sticky='nsew', pady=(12, 0))
        parent.rowconfigure(row, weight=1)
        parent.columnconfigure(1, weight=1)
        txt = tk.Text(box, height=height, wrap='none', font=('Consolas', 9),
                      background='#111417', foreground='#d6e2ea', insertbackground='#ffffff')
        ys = ttk.Scrollbar(box, orient='vertical', command=txt.yview)
        xs = ttk.Scrollbar(box, orient='horizontal', command=txt.xview)
        txt.configure(yscrollcommand=ys.set, xscrollcommand=xs.set)
        txt.grid(row=0, column=0, sticky='nsew')
        ys.grid(row=0, column=1, sticky='ns')
        xs.grid(row=1, column=0, sticky='ew')
        box.rowconfigure(0, weight=1)
        box.columnconfigure(0, weight=1)
        txt.configure(state='disabled')
        return txt

    # ---------- 日志 ----------
    def log(self, widget, msg):
        widget.configure(state='normal')
        widget.insert('end', msg.rstrip() + '\n')
        widget.see('end')
        widget.configure(state='disabled')

    # ---------- 动作 ----------
    def open_out(self):
        path = os.path.dirname(self.var_out.get().strip()) or '.'
        if os.path.isdir(path):
            try:
                os.startfile(path)          # noqa: S606 - Windows 资源管理器
            except OSError:
                pass
        else:
            messagebox.showinfo('提示', '输出目录还不存在')

    def on_build(self):
        if self.worker and self.worker.is_alive():
            return
        src = self.var_src.get().strip()
        out = self.var_out.get().strip()
        key = self.var_key.get().strip()
        if not os.path.isfile(src):
            messagebox.showerror('参数错误', '找不到源 BODYDATA.DAT')
            return
        if not out:
            messagebox.showerror('参数错误', '请填写输出 DAT 路径')
            return
        if key and not os.path.isfile(key):
            messagebox.showerror('参数错误', '找不到签名私钥 PEM')
            return
        if not (self.var_vk.get() or self.var_pem.get()):
            messagebox.showerror('参数错误', '至少要勾选一项修改')
            return
        if os.path.exists(out):
            if not messagebox.askyesno('确认覆盖', '输出文件已存在，覆盖它？\n%s' % out):
                return
        self.txt_log.configure(state='normal')
        self.txt_log.delete('1.0', 'end')
        self.txt_log.configure(state='disabled')
        self.btn_go.configure(state='disabled')
        self.pb.configure(value=0)
        self.lbl_stat.configure(text='开始 …')
        args = dict(src=src, dst=out, priv_pem=key or None,
                    pub_pem=self.var_pub.get().strip() or None,
                    patch_vk=self.var_vk.get(), swap_pem=self.var_pem.get(),
                    force=self.var_force.get())
        self.worker = threading.Thread(target=self._build_job, args=(args,), daemon=True)
        self.worker.start()

    def _build_job(self, args):
        try:
            report = pipeline.build(
                args['src'], args['dst'], args['priv_pem'], pub_pem=args['pub_pem'],
                patch_vk=args['patch_vk'], swap_pem=args['swap_pem'], force=args['force'],
                log=lambda m: self.q.put(('log', 'build', m)),
                progress=lambda p, m: self.q.put(('prog', p, m)))
            self.q.put(('done', 'build', report))
        except Exception as exc:                                  # noqa: BLE001
            self.q.put(('error', 'build', (str(exc), traceback.format_exc())))

    def on_verify(self):
        if self.worker and self.worker.is_alive():
            return
        dat = self.var_vdat.get().strip()
        if not os.path.isfile(dat):
            messagebox.showerror('参数错误', '找不到待校验 DAT')
            return
        src = self.var_vsrc.get().strip() or None
        if src and not os.path.isfile(src):
            messagebox.showerror('参数错误', '源包不存在')
            return
        pub = self.var_vpub.get().strip() or None
        if pub and not os.path.isfile(pub):
            messagebox.showerror('参数错误', '公钥 PEM 不存在')
            return
        priv = self.var_vkey.get().strip() or None
        if priv and not os.path.isfile(priv):
            messagebox.showerror('参数错误', '私钥 PEM 不存在')
            return
        for i in self.tree.get_children():
            self.tree.delete(i)
        self.txt_vlog.configure(state='normal')
        self.txt_vlog.delete('1.0', 'end')
        self.txt_vlog.configure(state='disabled')
        self.btn_vgo.configure(state='disabled')
        self.pb_v.configure(value=0)
        self.lbl_vstat.configure(text='校验中 …')
        self.lbl_concl.configure(text='')
        self.worker = threading.Thread(target=self._verify_job,
                                       args=(dat, pub, priv, src, self.var_deep.get()),
                                       daemon=True)
        self.worker.start()

    def _verify_job(self, dat, pub, priv, src, deep):
        try:
            rep = verify_mod.verify(
                dat, pub_pem=pub, priv_pem=priv, source=src, deep=deep,
                log=lambda m: self.q.put(('log', 'verify', m)),
                progress=lambda p, m: self.q.put(('prog_v', p, m)))
            self.q.put(('done', 'verify', rep))
        except Exception as exc:                                  # noqa: BLE001
            self.q.put(('error', 'verify', (str(exc), traceback.format_exc())))

    # ---------- 队列 ----------
    def _drain(self):
        try:
            while True:
                item = self.q.get_nowait()
                kind = item[0]
                if kind == 'log':
                    _, tab, msg = item
                    self.log(self.txt_log if tab == 'build' else self.txt_vlog, msg)
                elif kind == 'prog':
                    _, p, msg = item
                    self.pb.configure(value=max(0.0, min(1.0, p)) * 100)
                    if msg:
                        self.lbl_stat.configure(text=msg)
                elif kind == 'prog_v':
                    _, p, msg = item
                    self.pb_v.configure(value=max(0.0, min(1.0, p)) * 100)
                    if msg:
                        self.lbl_vstat.configure(text=msg)
                elif kind == 'done':
                    _, tab, payload = item
                    if tab == 'build':
                        self._build_done(payload)
                    else:
                        self._verify_done(payload)
                elif kind == 'error':
                    _, tab, (msg, tb) = item
                    self.log(self.txt_log if tab == 'build' else self.txt_vlog, msg)
                    self.log(self.txt_log if tab == 'build' else self.txt_vlog, tb)
                    if tab == 'build':
                        self.btn_go.configure(state='normal')
                        self.lbl_stat.configure(text='失败')
                    else:
                        self.btn_vgo.configure(state='normal')
                        self.lbl_vstat.configure(text='失败')
                    messagebox.showerror('出错', msg)
        except queue.Empty:
            pass
        self.after(120, self._drain)

    def _build_done(self, report):
        self.btn_go.configure(state='normal')
        self.pb.configure(value=100)
        self.lbl_stat.configure(
            text='完成：%s（%d B，用时 %.1f s）'
                 % (os.path.basename(report['output']), report['size'], report['elapsed']))
        self.log(self.txt_log, '')
        self.log(self.txt_log, '签名头 %s' % report['signature_head'])
        self.log(self.txt_log, '签名块 SHA-256 %s' % report.get('signature_sha256', ''))
        if messagebox.askyesno('完成', '补丁与签名完成。\n%s\n\n是否切到“校验”页立即验证？'
                               % report['output']):
            self.nb.select(self.tab_verify)
            self.var_vdat.set(report['output'])
            self.var_vsrc.set(report['source'])
            self.on_verify()

    def _verify_done(self, rep):
        self.btn_vgo.configure(state='normal')
        self.pb_v.configure(value=100)
        for c in rep['checks']:
            self.tree.insert('', 'end',
                             values=(STATUS_TEXT[c['status']], c['title'], c['detail']),
                             tags=(STATUS_TAG[c['status']],))
        if rep['ok']:
            self.lbl_concl.configure(text='结论：全部通过 —— 该构造满足公开方法的全部可离线验证断言',
                                     foreground='#1a7f37')
            self.lbl_vstat.configure(text='校验完成')
        else:
            bad = [c for c in rep['checks'] if c['status'] == 'fail']
            self.lbl_concl.configure(text='结论：%d 项失败，包不能被当前更新器接受' % len(bad),
                                     foreground='#c62828')
            self.lbl_vstat.configure(text='校验完成（存在问题）')


def main():
    try:
        from ctypes import windll
        windll.shcore.SetProcessDpiAwareness(1)
    except Exception:                                              # noqa: BLE001
        pass
    App().mainloop()


if __name__ == '__main__':
    main()
