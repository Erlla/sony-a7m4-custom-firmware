# -*- coding: utf-8 -*-
"""解密流的顺序访问与固件 TAR 成员定位。"""
import struct
import zlib

from . import config, fdat, tarutil


class FwError(ValueError):
    pass


class _Stream:
    """把 FDAT 明文分块流包装成顺序读取器（支持跳过）。"""

    def __init__(self, gen):
        self.gen = gen
        self.buf = bytearray()
        self.pos = 0
        self.done = False

    def _fill(self, n):
        while len(self.buf) < n and not self.done:
            try:
                _, chunk = next(self.gen)
            except StopIteration:
                self.done = True
                break
            self.buf += chunk

    def read(self, n):
        self._fill(n)
        out = bytes(self.buf[:n])
        del self.buf[:n]
        self.pos += len(out)
        return out

    def skip(self, n):
        while n > 0:
            if self.buf:
                take = min(n, len(self.buf))
                del self.buf[:take]
                n -= take
                self.pos += take
                continue
            if self.done:
                break
            try:
                _, chunk = next(self.gen)
            except StopIteration:
                self.done = True
                break
            if len(chunk) <= n:
                n -= len(chunk)
                self.pos += len(chunk)
            else:
                self.buf += chunk
        return self.pos

    def close(self):
        self.gen.close()


def tar_header(hdr):
    if hdr == b'\0' * 512:
        return None
    name = hdr[0:100].split(b'\0', 1)[0].decode('utf-8', 'replace')
    size = tarutil._octal(hdr[124:136])
    typ = hdr[156:157] or b'0'
    prefix = hdr[345:500].split(b'\0', 1)[0].decode('utf-8', 'replace')
    full = (prefix + '/' + name) if prefix else name
    return {'name': full, 'size': size, 'type': typ}


def read_header(src, geo):
    """只解密第一帧，取 512B UDTRFIRM 头并校验 CRC。"""
    reader = fdat.PlainReader(src, geo)
    gen = reader.iter_payloads(0, 1, chunk_frames=1)
    head = next(gen)[1][:512]
    gen.close()
    if head[:8] != b'UDTRFIRM':
        raise FwError('明文流头不是 UDTRFIRM：密钥/固件代际不匹配')
    stored = struct.unpack_from('<I', head, 8)[0]
    if stored != zlib.crc32(head[12:512]):
        raise FwError('UDTRFIRM 头 CRC 不符')
    fw_off, fw_size, fs_count = struct.unpack_from('<III', head, 48)
    info = {
        'raw': head,
        'version': '%x.%02x' % (head[33], head[32]),
        'model': struct.unpack_from('<I', head, 36)[0],
        'fw_offset': fw_off,
        'fw_size': fw_size,
        'fs_count': fs_count,
        'header_crc32': stored,
    }
    return info


def locate_members(src, geo, names, log=print):
    """流式解密并顺序遍历 TAR，取出指定成员（返回 data 与其在明文流内的偏移）。"""
    info = read_header(src, geo)
    fw_off, fw_size = info['fw_offset'], info['fw_size']
    reader = fdat.PlainReader(src, geo)
    stream = _Stream(reader.iter_payloads(0, geo['frames'], chunk_frames=4096))
    out = {}
    try:
        stream.skip(fw_off)
        end = fw_off + fw_size
        while stream.pos + 512 <= end:
            hdr = stream.read(512)
            meta = tar_header(hdr)
            if meta is None:
                break
            data_off = stream.pos
            padded = (meta['size'] + 511) // 512 * 512
            if meta['type'] in (b'L', b'K', b'x'):
                stream.skip(padded)
                continue
            if meta['name'] in names and meta['name'] not in out:
                data = stream.read(meta['size'])
                stream.skip(padded - meta['size'])
                out[meta['name']] = {'offset': data_off, 'data': data}
            else:
                stream.skip(padded)
            if len(out) == len(names):
                break
    finally:
        stream.close()
    missing = [n for n in names if n not in out]
    if missing:
        raise FwError('固件 TAR 内缺少成员：%s' % ', '.join(missing))
    return info, out
