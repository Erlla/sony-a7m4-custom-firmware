# -*- coding: utf-8 -*-
"""UFU 容器（BODYDATA.DAT）解析。

布局：
    8B  魔数 \\x89UFU\\r\\n\\x1a\\n
    TLV 序列：>I length + 4s tag + payload
      DATV / PROV / UDID / FDAT / DEND
    DEND 载荷为 4B 大端 CRC32，覆盖 [0, DEND 起始偏移)
"""
import struct

from . import config


class UfuError(ValueError):
    pass


def parse(path):
    with open(path, 'rb') as f:
        if f.read(8) != config.UFU_MAGIC:
            raise UfuError('不是 UFU 容器（魔数不是 \\x89UFU\\r\\n\\x1a\\n），确认文件是 BODYDATA.DAT')
        f.seek(0, 2)
        size = f.tell()
        chunks = []
        pos = 8
        while pos < size:
            f.seek(pos)
            head = f.read(8)
            if len(head) < 8:
                raise UfuError('容器在 %#x 处被截断' % pos)
            length, tag = struct.unpack('>I4s', head)
            if pos + 8 + length > size:
                raise UfuError('TLV "%s" 长度越界（%#x + %d > %d）'
                               % (tag.decode('latin1'), pos, length + 8, size))
            chunks.append({
                'tag': tag.decode('latin1'),
                'offset': pos,
                'data_offset': pos + 8,
                'length': length,
            })
            pos += 8 + length
        if pos != size:
            raise UfuError('容器尾部有多余字节')
    tags = [c['tag'] for c in chunks]
    if tags[-1] != 'DEND' or chunks[-1]['length'] != 4:
        raise UfuError('缺少末尾 DEND')
    if tags.count('FDAT') != 1:
        raise UfuError('FDAT 段数量异常：%d' % tags.count('FDAT'))
    return {'path': path, 'size': size, 'chunks': chunks, 'tags': tags}


def fdat_chunk(parsed):
    return next(c for c in parsed['chunks'] if c['tag'] == 'FDAT')


def fdat_geometry(parsed):
    """FDAT 几何：密文帧数、帧起点、IV 与签名位置。"""
    fd = fdat_chunk(parsed)
    enc = fd['length'] - config.FDAT_TRAILER
    if enc <= 0 or enc % config.FRAME_SIZE:
        raise UfuError('FDAT 载荷不是 1024 的整数倍：%d' % fd['length'])
    frames = enc // config.FRAME_SIZE
    iv_off = fd['data_offset'] + enc
    return {
        'chunk': fd,
        'data_offset': fd['data_offset'],
        'encrypted': enc,
        'frames': frames,
        'iv_offset': iv_off,
        'sig_offset': iv_off + 16,
        'dend_offset': parsed['chunks'][-1]['offset'],
    }


def read_bytes(path, offset, count):
    with open(path, 'rb') as f:
        f.seek(offset)
        return f.read(count)


def describe_tags(parsed):
    return ' / '.join('%s(%d)' % (c['tag'], c['length']) for c in parsed['chunks'])
