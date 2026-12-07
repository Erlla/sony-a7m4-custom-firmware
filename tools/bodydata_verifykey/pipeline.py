# -*- coding: utf-8 -*-
"""端到端构建：BODYDATA.DAT → 打 verifyKey 补丁 → 重建 initrd → 重加密 → 重新签名。

流程（与工作区已实机验证的 6.01/6.02 自签链一致）：
  1. 解析 UFU 容器，流式解密 FDAT，定位 TAR 内 nflasha1 与 updater.sum；
  2. FAT12 取出 boot/initrd.img，sqfs2tar 解包；
  3. 4 个 *updaterapi*.so 的 verifyKey 入口改为 `mov w0,#0 ; ret`（8B）；
  4. 可选：把 /etc/VerificationKey.pem 换成与签名私钥配对的公钥；
  5. tar2sqfs 重建 initrd，写回 FAT12，同步 p1chksum；
  6. 重算 nflasha1 CRC32，等长替换 updater.sum；
  7. 从首个改动帧起重加密 FDAT（CBC 续链），尾部写入 IV + RSA 签名 + DEND。
"""
import hashlib
import os
import struct
import time
import zlib

import numpy as np
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from . import config, elfpatch, fat12, fdat, fwparse, keys as keys_mod, squash, tarutil, ufu


class BuildError(RuntimeError):
    pass


def _read_public_pem(private_pem_path):
    return keys_mod.public_pem_of(keys_mod.load_private(private_pem_path))


def build(src, dst, priv_pem=None, pub_pem=None, patch_vk=True, swap_pem=True,
          force=False, tools_dir=None, log=print, progress=None):
    if not (patch_vk or swap_pem):
        raise BuildError('没有勾选任何修改项')
    if os.path.abspath(src) == os.path.abspath(dst):
        raise BuildError('输出文件不能与输入相同')
    try:
        priv_pem = keys_mod.resolve(priv_pem, config.PRIV_PEM_NAME)
    except keys_mod.KeyFileError as exc:
        raise BuildError(str(exc))
    try:
        pub_pem = keys_mod.resolve(pub_pem, config.PUB_PEM_NAME)
    except keys_mod.KeyFileError:
        pub_pem = None
        log('  注意：密钥目录内没有公钥文件，改由私钥导出公钥')
    log('密钥目录：%s' % config.KEY_DIR)
    log('  私钥：%s' % os.path.basename(priv_pem))
    if pub_pem:
        log('  公钥：%s' % os.path.basename(pub_pem))
        pair = keys_mod.check_pair(priv_pem, pub_pem)
        if not pair['same']:
            raise BuildError('私钥与公钥不配对：%s ≠ %s'
                             % (pair['derived_sha256'][:16], pair['pub_sha256'][:16]))
        log('  密钥对匹配（RSA-%d，公钥 SHA-256 %s）' % (pair['bits'], pair['pub_sha256'][:16] + '…'))
    t_start = time.time()

    def prog(p, msg=None):
        if progress:
            progress(p, msg)

    def step(p, msg):
        log(msg)
        prog(p, msg)

    step(0.00, '解析 UFU 容器 …')
    parsed = ufu.parse(src)
    geo = ufu.fdat_geometry(parsed)
    log('  段：%s' % ufu.describe_tags(parsed))
    log('  FDAT：%d 帧（%.1f MiB 密文），IV/sig 尾部 %d B'
        % (geo['frames'], geo['encrypted'] / 1048576, config.FDAT_TRAILER))

    # ---------- 1. 解密并定位 TAR 成员 ----------
    step(0.03, '解密 FDAT 定位固件 TAR …')
    try:
        head_info, found = fwparse.locate_members(
            src, geo, [config.TAR_MEMBER_NF1, config.TAR_MEMBER_SUM], log=log)
    except fwparse.FwError as exc:
        raise BuildError(str(exc))
    version, model = head_info['version'], head_info['model']
    log('  固件版本 %s，机型 0x%08x，TAR @ %#x (%d B)'
        % (version, model, head_info['fw_offset'], head_info['fw_size']))
    nf1_info = found[config.TAR_MEMBER_NF1]
    sum_info = found[config.TAR_MEMBER_SUM]
    old_nf1 = nf1_info['data']
    log('  nflasha1 @ %#x（%d B，CRC32 %08x）' %
        (nf1_info['offset'], len(old_nf1), zlib.crc32(old_nf1) & 0xFFFFFFFF))

    # ---------- 2. initrd ----------
    fs = fat12.Fat12(old_nf1)
    initrd = fs.initrd()
    step(0.10, '解包 initrd.img（%d B）…' % len(initrd))
    tools = squash.SquashTools(tools_dir) if tools_dir else \
        squash.SquashTools(squash.resolve_tools_dir())
    try:
        blob = tools.sqfs2tar(initrd)

        # ---------- 3. 打 verifyKey 补丁 / 换公钥 ----------
        step(0.14, '定位并修补 verifyKey 入口 …')
        patched_libs = []
        scanned = []
        for m in tarutil.members(blob):
            if not m['name'].endswith('.so') or m['type'] not in (b'0', b'\0'):
                continue
            if 'updaterapi' not in m['name']:
                continue
            data = blob[m['data_off']:m['data_off'] + m['size']]
            if config.VK_SYMBOL.encode() not in data and m['name'] not in config.KNOWN_VK_OFFSETS:
                continue
            scanned.append(m['name'])
            if not patch_vk:
                continue
            known = config.KNOWN_VK_OFFSETS.get(m['name'])
            try:
                new_data, info = elfpatch.patch_verifykey(data, known, force=force)
            except elfpatch.ElfError as exc:
                raise BuildError('%s：%s' % (m['name'], exc))
            if info['status'] == 'patched':
                blob, how = tarutil.replace(blob, m['name'], new_data)
                info['replace'] = how
            patched_libs.append({'name': m['name'], **info})
            log('  %-46s verifyKey@%#07x %s → %s [%s]'
                % (m['name'], info['offset'], info['before'], info['after'], info['status']))
        if patch_vk:
            if not patched_libs:
                raise BuildError('initrd 内没有找到任何 verifyKey（不是 A7M4 更新器镜像？）')
            todo = [p for p in patched_libs if p['status'] == 'patched']
            if not todo:
                log('  注意：4 个 verifyKey 已是 stub（重复处理不会重复改动）')

        pem_info = None
        if swap_pem:
            step(0.19, '替换 /etc/VerificationKey.pem …')
            if not tarutil.has(blob, config.PEM_MEMBER):
                log('  警告：initrd 内无 %s，跳过换公钥' % config.PEM_MEMBER)
            else:
                if pub_pem:
                    pem, pubkey = keys_mod.load_public(pub_pem)
                else:
                    pem = _read_public_pem(priv_pem)
                    pubkey = serialization.load_pem_public_key(pem)
                old_pem = tarutil.get(blob, config.PEM_MEMBER)
                blob, how = tarutil.replace(blob, config.PEM_MEMBER, pem)
                pem_info = {'old_size': len(old_pem), 'new_size': len(pem),
                            'sha256': hashlib.sha256(pem).hexdigest(),
                            'replace': how}
                log('  %s：%d B → %d B（%s），SHA-256 %s'
                    % (config.PEM_MEMBER, len(old_pem), len(pem), how, pem_info['sha256'][:16] + '…'))

        step(0.24, '重建 SquashFS …')
        new_initrd = tools.tar2sqfs(blob)
    finally:
        tools.close()
    log('  initrd：%d B → %d B（SquashFS %s/%s）'
        % (len(initrd), len(new_initrd), config.SQFS_COMPRESSOR, config.SQFS_BLOCK_SIZE))

    # ---------- 4. 写回 FAT12 ----------
    step(0.30, '写回 FAT12 并同步 p1chksum …')
    fat_info = fs.replace_initrd(new_initrd)
    new_nf1 = fs.tobytes()
    log('  initrd MD5：%s → %s' % (fat_info['old_md5'], fat_info['new_md5']))
    log('  nflasha1 CRC32：%08x → %08x'
        % (zlib.crc32(old_nf1) & 0xFFFFFFFF, zlib.crc32(new_nf1) & 0xFFFFFFFF))

    # ---------- 5. updater.sum ----------
    step(0.34, '同步 updater.sum …')
    old_sum = sum_info['data']
    new_sum = _patch_sum(old_sum, zlib.crc32(new_nf1) & 0xFFFFFFFF)
    log('  %s' % new_sum.decode('ascii', 'replace').strip().splitlines()[-1])

    # ---------- 6. 重加密 + 签名 ----------
    subs = sorted([(nf1_info['offset'], new_nf1), (sum_info['offset'], new_sum)],
                  key=lambda x: x[0])
    k0 = min(off for off, _ in subs) // config.FRAME_PAYLOAD
    if k0 < 1:
        raise BuildError('改动区从第一帧开始，超出本工具适用范围')
    step(0.38, '重加密 FDAT（从帧 %d / %d 起）…' % (k0, geo['frames']))
    try:
        report = _rebuild_dat(src, dst, geo, k0, subs, priv_pem, prog, log)
    except BaseException:
        if os.path.exists(dst):
            try:
                os.remove(dst)
            except OSError:
                pass
        raise
    report.update({
        'source': os.path.abspath(src), 'output': os.path.abspath(dst),
        'version': version, 'model': model,
        'frames': geo['frames'], 'first_changed_frame': k0,
        'patched_libs': patched_libs, 'scanned_libs': scanned,
        'pem': pem_info, 'fat': fat_info,
        'nf1_offset': nf1_info['offset'], 'nf1_size': len(new_nf1),
        'old_nf1_crc32': zlib.crc32(old_nf1) & 0xFFFFFFFF,
        'new_nf1_crc32': zlib.crc32(new_nf1) & 0xFFFFFFFF,
        'initrd_size': len(new_initrd),
        'elapsed': round(time.time() - t_start, 1),
    })
    step(1.00, '完成，用时 %.1f s' % report['elapsed'])
    return report


def _patch_sum(old_sum, new_crc):
    lines = old_sum.split(b'\n')
    out = []
    done = False
    for line in lines:
        if line.endswith(b'dev/nflasha1,') or b'dev/nflasha1' in line:
            parts = line.split(b',')
            if len(parts) > 1:
                parts[1] = b'%08x' % new_crc
                nl = b','.join(parts)
                if len(nl) != len(line):
                    raise BuildError('updater.sum 行长度变化，拒绝写入')
                out.append(nl)
                done = True
                continue
        out.append(line)
    if not done:
        raise BuildError('updater.sum 内没有 nflasha1 行')
    blob = b'\n'.join(out)
    if len(blob) != len(old_sum):
        raise BuildError('updater.sum 长度变化，拒绝写入')
    return blob


def _rebuild_dat(src, dst, geo, k0, subs, priv_pem, prog, log):
    signer = fdat.RsaSigner.from_pem(priv_pem)
    frames = geo['frames']

    # 源包最后一帧的载荷长度
    last_pt = next(fdat.PlainReader(src, geo).iter_chunks(frames - 1, frames))[1]
    final_size = fdat.split_frame(last_pt)[2]
    if final_size <= 0:
        raise BuildError('源包末帧载荷长度为 0')

    with open(src, 'rb') as f:
        f.seek(0)
        prefix = f.read(geo['data_offset'] + k0 * config.FRAME_SIZE)

    sha = hashlib.sha256()
    sha.update(prefix[geo['data_offset']:])
    crc = zlib.crc32(prefix)

    reader = fdat.PlainReader(src, geo)
    trailer_iv = reader.read_iv()             # 源包主 IV，必须原样保留
    if k0 == 0:
        cbc_iv = trailer_iv
    else:
        with open(src, 'rb') as f:
            f.seek(geo['data_offset'] + k0 * config.FRAME_SIZE - 16)
            cbc_iv = f.read(16)
    enc = Cipher(algorithms.AES(config.KEY_K8), modes.CBC(cbc_iv)).encryptor()

    total = frames - k0
    done = 0
    with open(dst, 'wb') as out:
        out.write(prefix)
        for frame, pt in reader.iter_chunks(k0, frames, chunk_frames=2048):
            n = len(pt) // config.FRAME_SIZE
            arr = np.frombuffer(pt, dtype=np.uint8).reshape(n, config.FRAME_SIZE)
            payload = np.ascontiguousarray(arr[:, 4:config.FRAME_SIZE]).reshape(-1)
            base = frame * config.FRAME_PAYLOAD
            for s_off, data in subs:
                lo = max(base, s_off)
                hi = min(base + len(payload), s_off + len(data))
                if lo < hi:
                    payload[lo - base:hi - base] = np.frombuffer(
                        data[lo - s_off:hi - s_off], dtype=np.uint8)
            is_final = (frame + n == frames)
            plen = (n - 1) * config.FRAME_PAYLOAD + final_size if is_final else n * config.FRAME_PAYLOAD
            blocks = fdat.pack_frames(bytes(payload[:plen]), n, frame + n - 1,
                                      final_size, is_final)
            ct = enc.update(blocks)
            out.write(ct)
            sha.update(ct)
            crc = zlib.crc32(ct, crc)
            done += n
            if prog and done % 20000 < 2048:
                prog(0.38 + 0.58 * done / total,
                     '重加密 %d/%d 帧（%.0f%%）' % (done, total, done * 100.0 / total))
        enc.finalize()
        out.write(trailer_iv)
        sha.update(trailer_iv)
        crc = zlib.crc32(trailer_iv, crc)
        sig = signer.sign_digest(sha.digest())
        if len(sig) != config.RSA_BYTES:
            raise BuildError('RSA 签名长度 %d != 256（需要 RSA-2048 私钥）' % len(sig))
        out.write(sig)
        crc = zlib.crc32(sig, crc)
        out.write(struct.pack('>I', 4) + b'DEND' + struct.pack('>I', crc & 0xFFFFFFFF))
    size = os.path.getsize(dst)
    log('  输出 %d B，签名头 %s' % (size, sig[:16].hex()))
    return {'signature_head': sig[:16].hex(),
            'signature_sha256': hashlib.sha256(sig).hexdigest(),
            'crc32': crc & 0xFFFFFFFF,
            'size': size}
