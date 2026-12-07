# -*- coding: utf-8 -*-
"""nflasha1（FAT12）内 boot/initrd.img 的读写与 p1chksum 同步。

只做原位更新：initrd.img 大小变化时复用原簇链；簇不足时从 FAT 空闲表补簇。
"""
import hashlib
import struct

from . import config


class FatError(ValueError):
    pass


class Fat12:
    def __init__(self, image):
        if not isinstance(image, (bytes, bytearray)):
            raise FatError('需要字节串形式的 FAT12 镜像')
        self.img = bytearray(image)
        self._parse()

    # ---------- BPB ----------
    def _parse(self):
        d = self.img
        bps = struct.unpack_from('<H', d, 11)[0]
        spc = d[13]
        rsvd = struct.unpack_from('<H', d, 14)[0]
        nfats = d[16]
        root_entries = struct.unpack_from('<H', d, 17)[0]
        total16 = struct.unpack_from('<H', d, 19)[0]
        total32 = struct.unpack_from('<I', d, 32)[0]
        fat_size = struct.unpack_from('<H', d, 22)[0]
        if not bps or not spc or not fat_size:
            raise FatError('BPB 非法，不是 FAT12 镜像')
        self.bps, self.spc, self.rsvd, self.nfats = bps, spc, rsvd, nfats
        self.root_entries, self.fat_size = root_entries, fat_size
        self.total_sectors = total16 or total32
        self.fat_start = rsvd * bps
        self.root_start = self.fat_start + nfats * fat_size * bps
        self.root_bytes = root_entries * 32
        self.data_start = self.root_start + self.root_bytes
        self.cluster_bytes = spc * bps
        data_sectors = self.total_sectors - (self.root_start + self.root_bytes) // bps
        self.cluster_count = data_sectors // spc + 2
        if self.cluster_count > 4085 + 2:
            raise FatError('不是 FAT12（簇数 %d）' % self.cluster_count)

    # ---------- FAT ----------
    def _fat_off(self, cl):
        return self.fat_start + cl + (cl >> 1)

    def fat_get(self, cl):
        o = self._fat_off(cl)
        v = struct.unpack_from('<H', self.img, o)[0]
        return (v >> 4) if (cl & 1) else (v & 0xFFF)

    def fat_set(self, cl, val):
        o = self._fat_off(cl)
        v = struct.unpack_from('<H', self.img, o)[0]
        if cl & 1:
            v = (v & 0x000F) | ((val & 0xFFF) << 4)
        else:
            v = (v & 0xF000) | (val & 0xFFF)
        struct.pack_into('<H', self.img, o, v)
        # 同步第 2 份 FAT（若有）
        for i in range(1, self.nfats):
            o2 = o + i * self.fat_size * self.bps
            v2 = struct.unpack_from('<H', self.img, o2)[0]
            if cl & 1:
                v2 = (v2 & 0x000F) | ((val & 0xFFF) << 4)
            else:
                v2 = (v2 & 0xF000) | (val & 0xFFF)
            struct.pack_into('<H', self.img, o2, v2)

    def chain(self, cl):
        out = []
        seen = set()
        while 2 <= cl < 0xFF8:
            if cl in seen:
                raise FatError('FAT 链存在环')
            seen.add(cl)
            out.append(cl)
            cl = self.fat_get(cl)
        if cl < 0xFF8:
            raise FatError('FAT 链异常终止：%#x' % cl)
        return out

    def cluster_off(self, cl):
        return self.data_start + (cl - 2) * self.cluster_bytes

    # ---------- 目录 ----------
    def _entries(self, base, length):
        out = {}
        for i in range(0, length, 32):
            e = self.img[base + i:base + i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5 or e[11] == 0x0F:
                continue
            nm = e[0:8].decode('ascii', 'replace').rstrip()
            ext = e[8:11].decode('ascii', 'replace').rstrip()
            out[(nm + '.' + ext) if ext else nm] = base + i
        return out

    def root_entries_map(self):
        return self._entries(self.root_start, self.root_bytes)

    def subdir_entries(self, dirent_off):
        cl = struct.unpack_from('<H', self.img, dirent_off + 26)[0]
        chain = self.chain(cl)
        base = self.cluster_off(chain[0])
        return self._entries(base, len(chain) * self.cluster_bytes)

    def find(self, path):
        """path 形如 'boot/initrd.img' 或 'p1chksum'。"""
        parts = path.replace('\\', '/').strip('/').split('/')
        ents = self.root_entries_map()
        node = None
        for part in parts:
            key = part.upper()
            hit = ents.get(key)
            if hit is None:
                # 允许长名/大小写差异
                for k, v in ents.items():
                    if k.upper() == key:
                        hit = v
                        break
            if hit is None:
                raise FatError('FAT 内找不到 %s' % part)
            node = hit
            ents = self.subdir_entries(node) if part != parts[-1] else ents
        return node

    def dirent(self, off):
        return self.img[off:off + 32]

    def file_chain_and_size(self, off):
        cl = struct.unpack_from('<H', self.img, off + 26)[0]
        size = struct.unpack_from('<I', self.img, off + 28)[0]
        return self.chain(cl), size

    def read_file(self, off):
        chain, size = self.file_chain_and_size(off)
        data = b''.join(self.img[self.cluster_off(c):self.cluster_off(c) + self.cluster_bytes]
                        for c in chain)
        return data[:size]

    # ---------- 写入 ----------
    def _alloc_clusters(self, n):
        got = []
        for cl in range(2, self.cluster_count):
            if self.fat_get(cl) == 0:
                got.append(cl)
                if len(got) == n:
                    return got
        raise FatError('FAT 空闲簇不足（需要 %d）' % n)

    def _ensure_chain(self, first_cluster, need):
        chain = self.chain(first_cluster)
        if len(chain) >= need:
            return chain
        extra_clusters = need - len(chain)
        extra = self._alloc_clusters(extra_clusters)
        # 旧链尾 -> 新簇链
        self.fat_set(chain[-1], extra[0])
        for a, b in zip(extra, extra[1:]):
            self.fat_set(a, b)
        self.fat_set(extra[-1], 0xFFF)
        for c in extra:                      # 新簇清零
            o = self.cluster_off(c)
            self.img[o:o + self.cluster_bytes] = b'\x00' * self.cluster_bytes
        return chain + extra

    def write_file(self, dirent_off, data):
        need = (len(data) + self.cluster_bytes - 1) // self.cluster_bytes
        first = struct.unpack_from('<H', self.img, dirent_off + 26)[0]
        chain = self._ensure_chain(first, max(need, 1))
        for i, c in enumerate(chain):
            chunk = data[i * self.cluster_bytes:(i + 1) * self.cluster_bytes]
            if not chunk:
                break
            o = self.cluster_off(c)
            self.img[o:o + len(chunk)] = chunk
            if len(chunk) < self.cluster_bytes:      # 尾簇余量清零
                self.img[o + len(chunk):o + self.cluster_bytes] = b'\x00' * (self.cluster_bytes - len(chunk))
        struct.pack_into('<I', self.img, dirent_off + 28, len(data))
        return chain

    # ---------- 语义操作 ----------
    def replace_initrd(self, new_initrd):
        if new_initrd[:4] != b'hsqs':
            raise FatError('新 initrd 不是 SquashFS（魔数 %r）' % new_initrd[:4])
        off = self.find(config.INITRD_PATH)
        old = self.read_file(off)
        old_md5 = hashlib.md5(old).hexdigest()
        new_md5 = hashlib.md5(new_initrd).hexdigest()
        self.write_file(off, new_initrd)
        self.sync_p1chksum(old_md5, new_md5)
        return {'old_size': len(old), 'new_size': len(new_initrd),
                'old_md5': old_md5, 'new_md5': new_md5}

    def sync_p1chksum(self, old_md5, new_md5):
        off = self.find(config.P1CHKSUM_PATH)
        blob = self.read_file(off)
        if old_md5.encode() not in blob:
            raise FatError('p1chksum 中找不到原 initrd MD5 %s' % old_md5)
        patched = blob.replace(old_md5.encode(), new_md5.encode())
        if len(patched) != len(blob):
            raise FatError('p1chksum 长度变化，拒绝写入')
        self.write_file(off, patched)
        return patched.decode('ascii', 'replace')

    def initrd(self):
        return self.read_file(self.find(config.INITRD_PATH))

    def p1chksum(self):
        return self.read_file(self.find(config.P1CHKSUM_PATH))

    def tobytes(self):
        return bytes(self.img)
