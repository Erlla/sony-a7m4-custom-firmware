# -*- coding: utf-8 -*-
"""FDAT 加密层：解密、重加密、帧校验、RSA 签名。

结构（CXD90057 / 第 5 代）：
  帧 0 的前 512B 用 AES-128-ECB(KEY_AES)；从帧 0 偏移 512B 起全部使用连续
  AES-256-CBC(KEY_K8)，IV 位于 FDAT 尾部（16B），签名在 IV 之后。
"""
import hashlib
import struct

import numpy as np
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from . import config


class FdatError(ValueError):
    pass


class PlainReader:
    """按帧读取 FDAT 明文；帧 k 的 CBC 前置状态取自源文件帧 k-1 的密文。"""

    def __init__(self, path, geometry):
        self.path = path
        self.g = geometry

    def read_iv(self):
        with open(self.path, 'rb') as f:
            f.seek(self.g['iv_offset'])
            iv = f.read(16)
        if len(iv) != 16:
            raise FdatError('读取 FDAT IV 失败')
        return iv

    def iter_chunks(self, k0, k1, chunk_frames=2048):
        """产出 (起始帧号, 明文字节)。k0/k1 为帧区间 [k0, k1)。"""
        if not 0 <= k0 < k1 <= self.g['frames']:
            raise FdatError('帧区间非法：%d..%d' % (k0, k1))
        with open(self.path, 'rb') as f:
            if k0 == 0:
                f.seek(self.g['iv_offset'])
                iv = f.read(16)
            else:
                f.seek(self.g['data_offset'] + k0 * config.FRAME_SIZE - 16)
                iv = f.read(16)
            dec = Cipher(algorithms.AES(config.KEY_K8), modes.CBC(iv)).decryptor()
            ecb = None
            if k0 == 0:
                ecb = Cipher(algorithms.AES(config.KEY_AES), modes.ECB()).decryptor()
            f.seek(self.g['data_offset'] + k0 * config.FRAME_SIZE)
            frame = k0
            while frame < k1:
                n = min(chunk_frames, k1 - frame)
                ct = f.read(n * config.FRAME_SIZE)
                if len(ct) != n * config.FRAME_SIZE:
                    raise FdatError('源文件 FDAT 数据不足（帧 %d）' % frame)
                if frame == 0:
                    pt = ecb.update(ct[:512]) + dec.update(ct[512:])
                else:
                    pt = dec.update(ct)
                yield frame, pt
                frame += n


    def iter_payloads(self, k0, k1, chunk_frames=2048):
        """产出 (起始帧号, 纯载荷字节)。载荷即 512B 头/squashfs/TAR 组成的明文流。"""
        for frame, pt in self.iter_chunks(k0, k1, chunk_frames):
            n = len(pt) // config.FRAME_SIZE
            out = bytearray()
            for i in range(n):
                blk = pt[i * config.FRAME_SIZE:(i + 1) * config.FRAME_SIZE]
                chk, flags = struct.unpack_from('<HH', blk)
                size = flags & 0x7FFF
                out += blk[4:4 + size]
            yield frame, bytes(out)


def split_frame(block):
    """校验并拆分一个 1024B 明文帧，返回 (payload, 标志, 声明的载荷长度)。"""
    if len(block) != config.FRAME_SIZE:
        raise FdatError('帧长度错误')
    chk, flags = struct.unpack_from('<HH', block)
    size = flags & 0x7FFF
    if size > config.FRAME_PAYLOAD:
        raise FdatError('帧载荷长度非法：%d' % size)
    calc = sum(struct.unpack_from('<511H', block, 2)) & 0xFFFF
    if calc != chk:
        raise FdatError('帧校验和错误：%04x != %04x' % (chk, calc))
    return block[4:4 + size], flags, size


def pack_frames(payload, n_frames, final_frame_index, final_size, is_final_chunk):
    """把连续载荷打包成 n_frames 个 1024B 明文帧。

    payload 布局为逐帧 1020B 连续；仅当本段包含最后一帧时，末帧只取
    final_size 字节，其余以 0xFF 填充。
    """
    per = config.FRAME_PAYLOAD
    last = final_size if is_final_chunk else per
    expect = (n_frames - 1) * per + last
    if len(payload) != expect:
        raise FdatError('载荷长度 %d != 预期 %d' % (len(payload), expect))
    body = np.frombuffer(payload, dtype=np.uint8)
    arr = np.full((n_frames, per), 0xFF, dtype=np.uint8)
    head_len = (n_frames - 1) * per
    if n_frames > 1:
        arr[:n_frames - 1] = body[:head_len].reshape(n_frames - 1, per)
    arr[n_frames - 1, :last] = body[head_len:head_len + last]
    frames = np.zeros((n_frames, config.FRAME_SIZE), dtype=np.uint8)
    frames[:, 4:4 + per] = arr
    sizes = np.full(n_frames, per, dtype=np.uint32)
    if is_final_chunk:
        sizes[-1] = final_size
        flags = sizes.copy()
        flags[-1] |= 0x8000
    else:
        flags = sizes
    frames[:, 2:4] = np.frombuffer(flags.astype('<u2').tobytes(), dtype=np.uint8).reshape(n_frames, 2)
    bodyv = np.ascontiguousarray(frames[:, 2:config.FRAME_SIZE])
    h = bodyv.view('<u2').reshape(n_frames, 511)
    sums = np.add.reduce(h, axis=1, dtype=np.uint32) & 0xFFFF
    frames[:, 0:2] = np.frombuffer(sums.astype('<u2').tobytes(), dtype=np.uint8).reshape(n_frames, 2)
    return frames.tobytes()


def last_frame_size(frames):
    return 754521088 - (frames - 1) * config.FRAME_PAYLOAD  # 仅作为提示，真实值由头部推导


class RsaSigner:
    """PKCS#1 v1.5 / SHA-256 签名（直接使用私钥指数，无需把 757MB 读入内存）。"""

    def __init__(self, private_key):
        nums = private_key.private_numbers()
        self.n = nums.public_numbers.n
        self.e = nums.public_numbers.e
        self.d = nums.d
        self.size = (self.n.bit_length() + 7) // 8

    @classmethod
    def from_pem(cls, pem_path):
        from cryptography.hazmat.primitives import serialization
        with open(pem_path, 'rb') as f:
            key = serialization.load_pem_private_key(f.read(), password=None)
        return cls(key)

    def _em(self, digest):
        t = config.SIG_DIGEST_INFO_SHA256 + digest
        k = self.size
        if k < len(t) + 11:
            raise FdatError('RSA 密钥长度不足')
        return b'\x00\x01' + b'\xff' * (k - len(t) - 3) + b'\x00' + t

    def sign_digest(self, digest):
        em = self._em(digest)
        sig = pow(int.from_bytes(em, 'big'), self.d, self.n)
        return sig.to_bytes(self.size, 'big')

    def verify_digest(self, digest, signature):
        em = self._em(digest)
        try:
            got = pow(int.from_bytes(signature, 'big'), self.e, self.n).to_bytes(self.size, 'big')
        except Exception:
            return False
        return got == em


class RsaPublic:
    def __init__(self, public_key):
        nums = public_key.public_numbers()
        self.n = nums.n
        self.e = nums.e
        self.size = (self.n.bit_length() + 7) // 8

    @classmethod
    def from_pem(cls, pem_path):
        from cryptography.hazmat.primitives import serialization
        with open(pem_path, 'rb') as f:
            key = serialization.load_pem_public_key(f.read())
        return cls(key)

    @classmethod
    def from_der_or_pem(cls, blob):
        from cryptography.hazmat.primitives import serialization
        key = serialization.load_pem_public_key(blob)
        return cls(key)

    def verify_digest(self, digest, signature):
        t = config.SIG_DIGEST_INFO_SHA256 + digest
        k = self.size
        em = b'\x00\x01' + b'\xff' * (k - len(t) - 3) + b'\x00' + t
        if len(signature) != k:
            return False
        got = pow(int.from_bytes(signature, 'big'), self.e, self.n).to_bytes(k, 'big')
        return got == em


def sha256_stream(chunks):
    h = hashlib.sha256()
    for c in chunks:
        h.update(c)
    return h.digest()
