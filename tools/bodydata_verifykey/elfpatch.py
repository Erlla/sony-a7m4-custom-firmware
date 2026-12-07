# -*- coding: utf-8 -*-
"""AArch64 ELF 解析与 verifyKey 入口补丁。

优先用 .dynsym 中的 `Updater::SignatureVerification::verifyKey(char const*)`
符号定位；没有符号时回退到公开方法给出的 4 个已知偏移，并强制校验入口
前几条指令，避免误打。
"""
import struct

from . import config


class ElfError(ValueError):
    pass


def _sections(d):
    if d[:4] != b'\x7fELF' or d[4] != 2 or d[5] != 1:
        raise ElfError('不是 64 位小端 ELF')
    e_shoff = struct.unpack_from('<Q', d, 0x28)[0]
    e_shentsize = struct.unpack_from('<H', d, 0x3A)[0]
    e_shnum = struct.unpack_from('<H', d, 0x3C)[0]
    e_shstrndx = struct.unpack_from('<H', d, 0x3E)[0]
    if not e_shoff or not e_shnum:
        return []
    secs = []
    for i in range(e_shnum):
        f = struct.unpack_from('<IIQQQQIIQQ', d, e_shoff + i * e_shentsize)
        secs.append(dict(zip(('name', 'type', 'flags', 'addr', 'off', 'size',
                              'link', 'info', 'align', 'entsize'), f)))
    sh = secs[e_shstrndx]
    strd = d[sh['off']:sh['off'] + sh['size']]

    def nm(o):
        return strd[o:].split(b'\0', 1)[0].decode('ascii', 'replace')
    for s in secs:
        s['sname'] = nm(s['name'])
    return secs


def _loads(d):
    e_phoff = struct.unpack_from('<Q', d, 0x20)[0]
    e_phentsize = struct.unpack_from('<H', d, 0x36)[0]
    e_phnum = struct.unpack_from('<H', d, 0x38)[0]
    out = []
    for i in range(e_phnum):
        o = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
            struct.unpack_from('<IIQQQQQQ', d, o)
        if p_type == 1:  # PT_LOAD
            out.append((p_flags, p_offset, p_vaddr, p_filesz))
    return out


def vaddr_to_off(loads, vaddr):
    for flags, off, va, size in loads:
        if va <= vaddr < va + size:
            return off + (vaddr - va)
    raise ElfError('虚拟地址 %#x 不在任何可加载段内' % vaddr)


def dyn_symbols(d):
    secs = _sections(d)
    if not secs:
        return {}
    sym = next((s for s in secs if s['sname'] == '.dynsym'), None)
    strs = next((s for s in secs if s['sname'] == '.dynstr'), None)
    if not sym or not strs:
        return {}
    sd = d[strs['off']:strs['off'] + strs['size']]
    out = {}
    for i in range(sym['size'] // 24):
        nm, info, other, shndx, val, size = struct.unpack_from('<IBBHQQ', d, sym['off'] + i * 24)
        if nm:
            out[sd[nm:].split(b'\0', 1)[0].decode('ascii', 'replace')] = (val, size, shndx)
    return out


def locate_verifykey(data, known_offset=None):
    """返回 (文件偏移, 符号地址, 符号大小, 定位方式)。"""
    syms = dyn_symbols(data)
    hit = syms.get(config.VK_SYMBOL)
    if hit and hit[0]:
        vaddr, size, _ = hit
        off = vaddr_to_off(_loads(data), vaddr)
        return off, vaddr, size, 'dynsym'
    if known_offset is not None:
        return known_offset, None, config.KNOWN_VK_SIZE, 'known-offset'
    raise ElfError('库内既无 verifyKey 符号，也没有已知偏移可用')


def patch_verifykey(data, known_offset=None, force=False):
    """把 verifyKey 入口改成 8B stub。返回 (新数据, 信息 dict)。"""
    off, vaddr, size, how = locate_verifykey(data, known_offset)
    if off + 8 > len(data):
        raise ElfError('verifyKey 偏移超出文件大小')
    entry = data[off:off + 8]
    info = {'offset': off, 'vaddr': vaddr, 'size': size, 'locator': how,
            'before': entry.hex(), 'after': None, 'status': None}
    if entry == config.STUB:
        info['after'] = entry.hex()
        info['status'] = 'already'
        return data, info
    if entry[:4] not in config.ALLOWED_PROLOGUES and not force:
        raise ElfError('verifyKey 入口字节异常（%s @ %#x），已停止；如确认可勾选“强制补丁”'
                       % (entry.hex(), off))
    out = bytearray(data)
    out[off:off + 8] = config.STUB
    info['after'] = config.STUB.hex()
    info['status'] = 'patched'
    return bytes(out), info


def entry_bytes(data, known_offset=None):
    off = locate_verifykey(data, known_offset)[0]
    return data[off:off + 8]
