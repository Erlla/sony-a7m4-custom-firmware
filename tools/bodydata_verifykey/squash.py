# -*- coding: utf-8 -*-
"""SquashFS 解包 / 重建（调用 squashfs-tools-ng 1.3.2 mingw64 版）。"""
import os
import shutil
import subprocess
import tempfile

from . import config

TOOL_FILES = ('sqfs2tar.exe', 'tar2sqfs.exe', 'libsquashfs.dll', 'zlib1.dll',
              'liblz4-1.dll', 'liblzma-5.dll', 'liblzo2-2.dll', 'libzstd.dll')


class SquashError(RuntimeError):
    pass


def resolve_tools_dir(root=None):
    """定位 squashfs-tools-ng：优先环境变量，其次仓库标准本地资源目录，最后系统 PATH。"""
    pkg_dir = root or os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.dirname(os.path.dirname(pkg_dir))
    candidates = []
    env_dir = os.environ.get('A7M4_SQUASHFS_DIR')
    if env_dir:
        candidates.append(env_dir)
    candidates.extend([
        os.path.join(repo_root, 'vendor', 'local', 'bin'),
        os.path.join(repo_root, 'local', 'squashfs-tools-ng'),
        os.path.join(pkg_dir, 'squashfs-tools-ng'),
    ])
    which_sqfs = shutil.which('sqfs2tar.exe') or shutil.which('sqfs2tar')
    if which_sqfs:
        candidates.append(os.path.dirname(os.path.abspath(which_sqfs)))
    for c in candidates:
        if all(os.path.exists(os.path.join(c, f)) for f in TOOL_FILES):
            return c
    return candidates[0]


def _ascii_temp_base():
    """选择一个路径全 ASCII 的可写目录（中文用户名会让 mingw 工具打不开文件）。"""
    for cand in (tempfile.gettempdir(), os.environ.get('SystemDrive', 'C:') + '\\', os.getcwd()):
        try:
            cand.encode('ascii')
        except UnicodeEncodeError:
            continue
        if os.path.isdir(cand) and os.access(cand, os.W_OK):
            return cand
    return tempfile.gettempdir()


class SquashTools:
    def __init__(self, tools_dir):
        self.tools_dir = tools_dir
        self.workdir = None

    def ensure(self):
        if self.workdir and os.path.isdir(self.workdir):
            return self.workdir
        missing = [f for f in TOOL_FILES if not os.path.exists(os.path.join(self.tools_dir, f))]
        if missing:
            raise SquashError('缺少 squashfs 工具：%s（目录 %s）' % (', '.join(missing), self.tools_dir))
        # mingw 程序不接受含中文的 argv，统一复制到纯 ASCII 临时目录
        workdir = tempfile.mkdtemp(prefix='vkpatch_', dir=_ascii_temp_base())
        for f in TOOL_FILES:
            shutil.copyfile(os.path.join(self.tools_dir, f), os.path.join(workdir, f))
        self.workdir = workdir
        return workdir

    def close(self):
        if self.workdir and os.path.isdir(self.workdir):
            shutil.rmtree(self.workdir, ignore_errors=True)
        self.workdir = None

    def __enter__(self):
        self.ensure()
        return self

    def __exit__(self, *a):
        self.close()

    def sqfs2tar(self, img_bytes, timeout=300):
        if img_bytes[:4] != b'hsqs':
            raise SquashError('initrd 不是 SquashFS（魔数 %r）' % img_bytes[:4])
        wd = self.ensure()
        src = os.path.join(wd, 'initrd.img')
        dst = os.path.join(wd, 'initrd.tar')
        with open(src, 'wb') as f:
            f.write(img_bytes)
        if os.path.exists(dst):
            os.remove(dst)
        with open(dst, 'wb') as out:
            r = subprocess.run([os.path.join(wd, 'sqfs2tar.exe'), 'initrd.img'],
                               cwd=wd, stdout=out, stderr=subprocess.PIPE, timeout=timeout)
        if r.returncode != 0 or os.path.getsize(dst) == 0:
            raise SquashError('sqfs2tar 失败 rc=%d: %s'
                              % (r.returncode, r.stderr.decode('utf-8', 'replace')[-400:]))
        with open(dst, 'rb') as f:
            return f.read()

    def tar2sqfs(self, tar_bytes, timeout=300):
        wd = self.ensure()
        src = os.path.join(wd, 'initrd.tar')
        dst = os.path.join(wd, 'initrd_out.img')
        with open(src, 'wb') as f:
            f.write(tar_bytes)
        if os.path.exists(dst):
            os.remove(dst)
        with open(src, 'rb') as stdin:
            r = subprocess.run([os.path.join(wd, 'tar2sqfs.exe'),
                                '-c', config.SQFS_COMPRESSOR,
                                '-b', config.SQFS_BLOCK_SIZE,
                                '--exportable', 'initrd_out.img'],
                               cwd=wd, stdin=stdin, stdout=subprocess.DEVNULL,
                               stderr=subprocess.PIPE, timeout=timeout)
        if r.returncode != 0 or not os.path.exists(dst) or os.path.getsize(dst) == 0:
            raise SquashError('tar2sqfs 失败 rc=%d: %s'
                              % (r.returncode, r.stderr.decode('utf-8', 'replace')[-400:]))
        with open(dst, 'rb') as f:
            img = f.read()
        if img[:4] != b'hsqs':
            raise SquashError('tar2sqfs 产物不是 SquashFS')
        return img
