# -*- coding: utf-8 -*-
"""initrd squashfs 解出的 TAR 的直接读写。

优先原位替换：4 个 .so 与公钥 PEM 大小都不变，直接覆盖数据区即可，
其余成员（含元数据、符号链接、pax 扩展）逐字节保留。
"""
import io
import tarfile

from . import config


class TarError(ValueError):
    pass


def _octal(field):
    s = field.split(b'\0', 1)[0].strip()
    if not s:
        return 0
    try:
        return int(s, 8)
    except ValueError:
        return int(s, 8) if s.isdigit() else 0


def members(blob):
    """顺序解析 TAR，返回成员列表（支持 ustar 前缀与 GNU 长名）。"""
    out = []
    pos = 0
    longname = None
    n = len(blob)
    while pos + 512 <= n:
        hdr = blob[pos:pos + 512]
        if hdr == b'\0' * 512:
            break
        name = hdr[0:100].split(b'\0', 1)[0]
        size = _octal(hdr[124:136])
        typ = hdr[156:157] or b'0'
        prefix = hdr[345:500].split(b'\0', 1)[0]
        data_off = pos + 512
        if typ in (b'L', b'K'):                       # GNU 长名
            if typ == b'L':
                longname = blob[data_off:data_off + size].split(b'\0', 1)[0]
            pos = data_off + ((size + 511) // 512) * 512
            continue
        if typ == b'x':                               # pax 扩展头，跳过但保留
            pos = data_off + ((size + 511) // 512) * 512
            continue
        if longname is not None:
            full = longname.decode('utf-8', 'replace')
        else:
            nm = name.decode('utf-8', 'replace')
            pfx = prefix.decode('utf-8', 'replace')
            full = (pfx + '/' + nm) if pfx else nm
        longname = None
        out.append({'name': full, 'header_off': pos, 'data_off': data_off,
                    'size': size, 'type': typ, 'mode': _octal(hdr[100:108]),
                    'linkname': hdr[157:257].split(b'\0', 1)[0].decode('utf-8', 'replace')})
        pos = data_off + ((size + 511) // 512) * 512
    if pos > n:
        raise TarError('TAR 结构损坏')
    return out


def find(blob, name):
    for m in members(blob):
        if m['name'] == name:
            return m
    return None


def get(blob, name):
    m = find(blob, name)
    if m is None:
        raise TarError('TAR 内没有成员 %s' % name)
    return blob[m['data_off']:m['data_off'] + m['size']]


def replace(blob, name, data):
    """替换成员内容；大小不变时原位覆盖，否则用 tarfile 重建。"""
    m = find(blob, name)
    if m is None:
        raise TarError('TAR 内没有成员 %s' % name)
    if m['type'] not in (b'0', b'\0'):
        raise TarError('成员 %s 不是普通文件' % name)
    if len(data) == m['size']:
        out = bytearray(blob)
        out[m['data_off']:m['data_off'] + m['size']] = data
        return bytes(out), 'in-place'
    # 大小不同：整包重建（保持顺序与元数据）
    src = tarfile.open(fileobj=io.BytesIO(blob))
    buf = io.BytesIO()
    dst = tarfile.open(fileobj=buf, mode='w', format=src.format or tarfile.GNU_FORMAT)
    done = False
    for member in src.getmembers():
        if member.name == name:
            member.size = len(data)
            dst.addfile(member, io.BytesIO(data))
            done = True
        elif member.isreg():
            dst.addfile(member, src.extractfile(member))
        else:
            dst.addfile(member)
    dst.close()
    src.close()
    if not done:
        raise TarError('重建时未写入 %s' % name)
    return buf.getvalue(), 'rebuilt'


def has(blob, name):
    return find(blob, name) is not None
