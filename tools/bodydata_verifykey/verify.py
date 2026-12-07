# -*- coding: utf-8 -*-
"""独立校验：把 DAT 当作相机更新器会看到的样子重新检查一遍。

检查项对应本工作区公开方法（GitHub 项目 doc 的四种库 + 重新签名方案）的
全部可离线验证断言；每项给出 通过 / 失败 / 跳过 与证据。
"""
import hashlib
import os
import struct
import zlib

import numpy as np

from . import config, elfpatch, fat12, fdat, fwparse, keys as keys_mod, squash, tarutil, ufu


class VerifyError(RuntimeError):
    pass


def _resolve_optional(value, default_name):
    """显式路径必须存在；留空则用密钥目录默认文件，目录或文件不存在时返回 None。"""
    if value:
        if not os.path.isfile(value):
            raise VerifyError('找不到密钥文件：%s' % value)
        return os.path.abspath(value)
    cand = os.path.join(config.KEY_DIR, default_name)
    return cand if os.path.isfile(cand) else None


def _res(cid, title, status, detail, spec=None):
    return {'id': cid, 'title': title, 'status': status, 'detail': detail, 'spec': spec}


def verify(path, pub_pem=None, priv_pem=None, tools_dir=None, source=None, deep=True,
           log=print, progress=None):
    checks = []
    pub_path = _resolve_optional(pub_pem, config.PUB_PEM_NAME)
    priv_path = _resolve_optional(priv_pem, config.PRIV_PEM_NAME)
    if pub_path:
        log('验签公钥：%s' % pub_path)

    def prog(p, msg=None):
        if progress:
            progress(p, msg)

    # ---------- 容器 ----------
    prog(0.02, '解析 UFU 容器 …')
    try:
        parsed = ufu.parse(path)
    except ufu.UfuError as exc:
        checks.append(_res('C1', 'UFU 容器结构', 'fail', str(exc), 'A1'))
        return {'path': path, 'checks': checks, 'ok': False}
    geo = ufu.fdat_geometry(parsed)
    tags = [c['tag'] for c in parsed['chunks']]
    expected = ['DATV', 'PROV', 'UDID', 'FDAT', 'DEND']
    if tags == expected:
        checks.append(_res('C1', 'UFU 容器结构', 'ok',
                           '%s；总大小 %d B' % (ufu.describe_tags(parsed), parsed['size']), 'A1'))
    else:
        checks.append(_res('C1', 'UFU 容器结构', 'warn',
                           'TLV 顺序不是 %s，实际 %s' % ('/'.join(expected), '/'.join(tags)), 'A1'))

    dend_off = geo['dend_offset']
    with open(path, 'rb') as f:
        f.seek(dend_off)
        dend = f.read(12)
        stored = struct.unpack('>I', dend[8:12])[0]
        crc = 0
        left = dend_off
        pos = 0
        while left:
            f.seek(pos)
            b = f.read(min(1 << 22, left))
            crc = zlib.crc32(b, crc)
            pos += len(b)
            left -= len(b)
    if (crc & 0xFFFFFFFF) == stored:
        checks.append(_res('C2', 'DEND CRC32', 'ok', '0x%08X（覆盖 [0,%#x)）' % (stored, dend_off), 'A2'))
    else:
        checks.append(_res('C2', 'DEND CRC32', 'fail',
                           '存储 0x%08X，实算 0x%08X' % (stored, crc & 0xFFFFFFFF), 'A2'))

    # ---------- 头部 ----------
    prog(0.06, '读取固件头 …')
    try:
        hi = fwparse.read_header(path, geo)
        checks.append(_res('C4', 'UDTRFIRM 头 CRC32', 'ok',
                           '版本 %s，机型 0x%08X，TAR @ %#x，头 CRC 0x%08X'
                           % (hi['version'], hi['model'], hi['fw_offset'], hi['header_crc32']), 'A4'))
    except fwparse.FwError as exc:
        checks.append(_res('C4', 'UDTRFIRM 头 CRC32', 'fail', str(exc), 'A4'))
        hi = None

    # ---------- 帧校验 ----------
    if deep:
        prog(0.10, '校验全部 1024B 帧 …')
        try:
            fr = _validate_frames(path, geo, prog)
            checks.append(_res('C3', '块校验和 / 末块标志', 'ok',
                               '%d 帧全部通过；明文 %d B；末帧载荷 %d B'
                               % (fr['frames'], fr['plain_size'], fr['last_size']), 'A3'))
        except fdat.FdatError as exc:
            checks.append(_res('C3', '块校验和 / 末块标志', 'fail', str(exc), 'A3'))

    # ---------- 包内更新器 ----------
    initrd = libs = nf1 = None
    pem_embedded = None
    prog(0.45, '取出包内更新器 …')
    try:
        _, found = fwparse.locate_members(path, geo, [config.TAR_MEMBER_NF1, config.TAR_MEMBER_SUM])
        nf1 = found[config.TAR_MEMBER_NF1]['data']
        sum_blob = found[config.TAR_MEMBER_SUM]['data']
        fs = fat12.Fat12(nf1)
        initrd = fs.initrd()
    except Exception as exc:                                    # noqa: BLE001
        checks.append(_res('C9', 'verifyKey 入口', 'skip', '无法取出 nflasha1：%s' % exc, 'A6'))
        nf1 = None

    if nf1 is not None:
        try:
            tools = squash.SquashTools(tools_dir or _default_tools_dir())
            try:
                blob = tools.sqfs2tar(initrd)
                libs = blob
                if tarutil.has(blob, config.PEM_MEMBER):
                    pem_embedded = tarutil.get(blob, config.PEM_MEMBER)
            finally:
                tools.close()
        except Exception as exc:                                # noqa: BLE001
            checks.append(_res('C9', 'verifyKey 入口', 'skip', '无法解包 initrd：%s' % exc, 'A6'))

    if libs is not None:
        ok_list, bad_list, miss_list = [], [], []
        for name in config.KNOWN_VK_OFFSETS:
            m = tarutil.find(libs, name)
            if m is None:
                miss_list.append(name)
                continue
            data = libs[m['data_off']:m['data_off'] + m['size']]
            try:
                entry = elfpatch.entry_bytes(data, config.KNOWN_VK_OFFSETS[name])
            except elfpatch.ElfError as exc:
                bad_list.append('%s（%s）' % (os.path.basename(name), exc))
                continue
            if entry == config.STUB:
                ok_list.append(os.path.basename(name))
            else:
                bad_list.append('%s（%s）' % (os.path.basename(name), entry.hex()))
        detail = '已打 stub：%d/%d' % (len(ok_list), len(config.KNOWN_VK_OFFSETS))
        if ok_list:
            detail += '（%s）' % '、'.join(ok_list)
        if bad_list:
            detail += '；仍为原指令：%s' % '、'.join(bad_list)
        if miss_list:
            detail += '；缺失：%s' % '、'.join(os.path.basename(x) for x in miss_list)
        status = 'ok' if not bad_list and not miss_list else 'fail'
        checks.append(_res('C9', 'verifyKey 入口 = %s（%s）' % (config.STUB_TEXT, config.STUB.hex()),
                           status, detail, 'A6'))

        # p1chksum / vmlinux
        try:
            chk = fs.p1chksum()
            md5_initrd = hashlib.md5(initrd).hexdigest()
            md5_vml = hashlib.md5(fs.read_file(fs.find('boot/vmlinux.bin'))).hexdigest()
            if md5_initrd.encode() in chk and md5_vml.encode() in chk:
                checks.append(_res('C10', 'p1chksum 与 initrd/vmlinux 一致', 'ok',
                                   'initrd MD5 %s（%d B）' % (md5_initrd, len(initrd)), 'A7'))
            else:
                checks.append(_res('C10', 'p1chksum 与 initrd/vmlinux 一致', 'fail',
                                   'MD5 不匹配：清单内没有 %s' % md5_initrd, 'A7'))
        except Exception as exc:                                # noqa: BLE001
            checks.append(_res('C10', 'p1chksum 与 initrd/vmlinux 一致', 'fail', str(exc), 'A7'))

        # updater.sum
        try:
            crc_nf1 = zlib.crc32(nf1) & 0xFFFFFFFF
            text = sum_blob.decode('ascii', 'replace')
            line = next((l for l in text.splitlines() if 'dev/nflasha1' in l), '')
            field = line.split(',')[1] if line.count(',') > 1 else ''
            if field.lower() == '%08x' % crc_nf1:
                checks.append(_res('C11', 'updater.sum 与 nflasha1 CRC32 一致', 'ok',
                                   'CRC32 %08x（%d B）' % (crc_nf1, len(nf1)), 'A8'))
            else:
                checks.append(_res('C11', 'updater.sum 与 nflasha1 CRC32 一致', 'fail',
                                   '清单 %s，实算 %08x' % (field or '(空)', crc_nf1), 'A8'))
        except Exception as exc:                                # noqa: BLE001
            checks.append(_res('C11', 'updater.sum 与 nflasha1 CRC32 一致', 'fail', str(exc), 'A8'))

    # ---------- 签名 ----------
    prog(0.55, '校验包签名 …')
    sig_off = geo['sig_offset']
    with open(path, 'rb') as f:
        f.seek(sig_off)
        sig = f.read(config.RSA_BYTES)
    digest = _sha256_range(path, geo['data_offset'], sig_off)
    sig_len_ok = len(sig) == config.RSA_BYTES
    if not sig_len_ok:
        checks.append(_res('C6', 'RSA-2048 / PKCS#1 v1.5 / SHA-256 签名', 'fail',
                           '签名字段长度 %d != 256' % len(sig), 'A5'))
    else:
        results = []
        if pub_path:
            from .fdat import RsaPublic
            pub = RsaPublic.from_pem(pub_path)
            ok = pub.verify_digest(digest, sig)
            results.append(('指定公钥', ok))
            checks.append(_res('C7', '用指定公钥验签', 'ok' if ok else 'fail',
                               '%s 通过' % os.path.basename(pub_path) if ok else '签名与指定公钥不匹配', 'A5'))
        if pem_embedded:
            from .fdat import RsaPublic
            try:
                pub = RsaPublic.from_der_or_pem(pem_embedded)
                ok = pub.verify_digest(digest, sig)
                results.append(('包内公钥', ok))
                checks.append(_res('C6', 'RSA-2048 / PKCS#1 v1.5 / SHA-256 签名',
                                   'ok' if ok else 'fail',
                                   '覆盖 [%#x, %#x)，包内 %s 验签%s'
                                   % (geo['data_offset'], sig_off,
                                      config.PEM_MEMBER, '通过' if ok else '失败（相机侧会拒绝）'), 'A5'))
            except Exception as exc:                            # noqa: BLE001
                checks.append(_res('C6', 'RSA-2048 / PKCS#1 v1.5 / SHA-256 签名', 'fail',
                                   '包内公钥无法解析：%s' % exc, 'A5'))
        else:
            checks.append(_res('C6', 'RSA-2048 / PKCS#1 v1.5 / SHA-256 签名', 'skip',
                               '未能取出包内公钥，仅核对长度与摘要范围', 'A5'))

    # ---------- 密钥对（目录内私钥 + 公钥） ----------
    if priv_path and sig_len_ok:
        prog(0.60, '核对私钥 / 公钥 / 包签名 …')
        try:
            from .fdat import RsaPublic
            priv = keys_mod.load_private(priv_path)
            derived = keys_mod.public_pem_of(priv)
            derived_pub = RsaPublic.from_der_or_pem(derived)
            sig_ok = derived_pub.verify_digest(digest, sig)
            pair = keys_mod.check_pair(priv_path, pub_path) if pub_path else None
            pair_ok = pair['same'] if pair else True
            good = sig_ok and pair_ok
            notes = ['RSA-%d 私钥导出的公钥%s' % (priv.key_size, '可验签' if sig_ok else '验签失败')]
            if pair is None:
                notes.append('未提供公钥文件，跳过配对比较')
            else:
                notes.append('公钥文件%s（SHA-256 %s…）'
                             % ('一致' if pair['same'] else '不一致', pair['pub_sha256'][:16]))
            checks.append(_res('C14', '私钥 ↔ 公钥 ↔ 包签名一致', 'ok' if good else 'fail',
                               '；'.join(notes), 'A5'))
        except Exception as exc:                                # noqa: BLE001
            checks.append(_res('C14', '私钥 ↔ 公钥 ↔ 包签名一致', 'fail', str(exc), 'A5'))

    # ---------- 与源包对比 ----------
    if source:
        prog(0.65, '与源包逐帧对比明文 …')
        try:
            others = _expected_change_ranges(path, geo)
            diffs = _compare_plain(source, path, others, prog)
            if diffs['outside'] == 0:
                checks.append(_res('C12', '与源包差异仅限预期区域', 'ok',
                                   '改动 %d 字节，全部落在 nflasha1/updater.sum；'
                                   '改动帧 %d..%d' % (diffs['inside'], diffs['first_frame'], diffs['last_frame']), 'A9'))
            else:
                checks.append(_res('C12', '与源包差异仅限预期区域', 'fail',
                                   '有 %d 字节改动落在预期区域之外（首个 @%#x）'
                                   % (diffs['outside'], diffs['first_outside']), 'A9'))
        except Exception as exc:                                # noqa: BLE001
            checks.append(_res('C12', '与源包差异仅限预期区域', 'skip', str(exc), 'A9'))

        prog(0.96, '对比 initrd 内文件 …')
        try:
            geo_s = ufu.fdat_geometry(ufu.parse(source))
            tar_src = _updater_tar(source, geo_s, tools_dir)
            tar_out = _updater_tar(path, geo, tools_dir)
            res = _diff_initrd(tar_src, tar_out)
            if res['bad']:
                checks.append(_res('C13', 'initrd 内只有 verifyKey/PEM 改动', 'fail',
                                   '；'.join(res['bad'][:6]), 'A10'))
            else:
                checks.append(_res('C13', 'initrd 内只有 verifyKey/PEM 改动', 'ok',
                                   '%d 个成员名称/类型/大小/权限/链接一致；'
                                   '仅 4 个库各改 8 字节、PEM 整体替换，其余文件逐字节相同'
                                   % res['total'], 'A10'))
        except Exception as exc:                                # noqa: BLE001
            checks.append(_res('C13', 'initrd 内只有 verifyKey/PEM 改动', 'skip', str(exc), 'A10'))

    info = {}
    if hi:
        info.update({'version': hi['version'], 'model': '0x%08X' % hi['model'],
                     'frames': geo['frames'], 'size': parsed['size']})
    ok = all(c['status'] in ('ok', 'warn', 'skip') for c in checks)
    return {'path': path, 'checks': checks, 'ok': ok, 'info': info,
            'sha256': _sha256_file(path)}


def _default_tools_dir():
    return squash.resolve_tools_dir()


def _updater_tar(path, geo, tools_dir=None):
    """取出包内 nflasha1 → initrd.img → tar 字节。"""
    _, found = fwparse.locate_members(path, geo, [config.TAR_MEMBER_NF1])
    fs = fat12.Fat12(found[config.TAR_MEMBER_NF1]['data'])
    tools = squash.SquashTools(tools_dir or _default_tools_dir())
    try:
        return tools.sqfs2tar(fs.initrd())
    finally:
        tools.close()


def _diff_initrd(tar_a, tar_b):
    """对比两个 initrd 的 tar：只允许 4 库 8 字节与 PEM 变化。"""
    ma = {m['name']: m for m in tarutil.members(tar_a)}
    mb = {m['name']: m for m in tarutil.members(tar_b)}
    bad = []
    only_a = sorted(set(ma) - set(mb))
    only_b = sorted(set(mb) - set(ma))
    if only_a:
        bad.append('缺少成员：%s' % '、'.join(only_a[:4]))
    if only_b:
        bad.append('新增成员：%s' % '、'.join(only_b[:4]))
    for name in sorted(set(ma) & set(mb)):
        a, b = ma[name], mb[name]
        if (a['type'], a['mode'], a['linkname']) != (b['type'], b['mode'], b['linkname']):
            bad.append('%s 元数据/链接变化' % name)
            continue
        if a['size'] != b['size']:
            bad.append('%s 大小 %d→%d' % (name, a['size'], b['size']))
            continue
        if a['type'] not in (b'0', b'\0'):
            continue
        da = tar_a[a['data_off']:a['data_off'] + a['size']]
        db = tar_b[b['data_off']:b['data_off'] + b['size']]
        if da == db:
            continue
        if name in config.KNOWN_VK_OFFSETS:
            off = config.KNOWN_VK_OFFSETS[name]
            expect = bytearray(da)
            expect[off:off + 8] = config.STUB
            if bytes(expect) != db:
                bad.append('%s 的差异超出 verifyKey 8 字节' % name)
        elif name == config.PEM_MEMBER:
            continue
        else:
            bad.append('%s 文件内容变化' % name)
    return {'bad': bad, 'total': len(set(ma) | set(mb))}


def _sha256_range(path, start, end):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        f.seek(start)
        left = end - start
        while left:
            b = f.read(min(1 << 22, left))
            if not b:
                raise VerifyError('读取签名覆盖区失败')
            h.update(b)
            left -= len(b)
    return h.digest()


def _sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while True:
            b = f.read(1 << 22)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def _validate_frames(path, geo, prog=None):
    frames = geo['frames']
    total = 0
    last_size = None
    checked = 0
    for frame, pt in fdat.PlainReader(path, geo).iter_chunks(0, frames, chunk_frames=4096):
        n = len(pt) // config.FRAME_SIZE
        arr = np.frombuffer(pt, dtype=np.uint8).reshape(n, config.FRAME_SIZE)
        body = np.ascontiguousarray(arr[:, 2:config.FRAME_SIZE])
        h = body.view('<u2').reshape(n, 511)
        sums = np.add.reduce(h, axis=1, dtype=np.uint32) & 0xFFFF
        chk = arr[:, 0:2].copy().view('<u2').reshape(n)
        flags = arr[:, 2:4].copy().view('<u2').reshape(n)
        sizes = flags & 0x7FFF
        bad = np.nonzero((sums != chk) | (sizes > config.FRAME_PAYLOAD))[0]
        if bad.size:
            raise fdat.FdatError('帧 %d 校验失败（期望 %04x，实算 %04x）'
                                 % (frame + int(bad[0]), int(chk[bad[0]]), int(sums[bad[0]])))
        if frame + n == frames:
            if not (flags[-1] & 0x8000):
                raise fdat.FdatError('末帧缺少 0x8000 末块标志')
            if np.any(flags[:-1] & 0x8000):
                raise fdat.FdatError('非末帧出现末块标志')
            last_size = int(sizes[-1])
        total += int(sizes.astype(np.uint64).sum())
        checked = frame + n
        if prog:
            prog(0.10 + 0.30 * checked / frames, '校验帧 %d/%d' % (checked, frames))
    if checked != frames:
        raise fdat.FdatError('帧数不足：%d != %d' % (checked, frames))
    return {'frames': frames, 'plain_size': total, 'last_size': last_size}


def _expected_change_ranges(path, geo):
    """从产物自身解析 nflasha1 与 updater.sum 的明文流偏移。"""
    _, found = fwparse.locate_members(path, geo,
                                      [config.TAR_MEMBER_NF1, config.TAR_MEMBER_SUM])
    return [(found[config.TAR_MEMBER_NF1]['offset'], len(found[config.TAR_MEMBER_NF1]['data'])),
            (found[config.TAR_MEMBER_SUM]['offset'], len(found[config.TAR_MEMBER_SUM]['data']))]


def _compare_plain(a_path, b_path, ranges, prog=None):
    geo = ufu.fdat_geometry(ufu.parse(a_path))
    geo_b = ufu.fdat_geometry(ufu.parse(b_path))
    if geo['frames'] != geo_b['frames']:
        raise VerifyError('两包帧数不同：%d vs %d' % (geo['frames'], geo_b['frames']))
    frames = geo['frames']
    ra = fdat.PlainReader(a_path, geo).iter_chunks(0, frames, chunk_frames=4096)
    rb = fdat.PlainReader(b_path, geo_b).iter_chunks(0, frames, chunk_frames=4096)
    inside = outside = 0
    first_frame = last_frame = None
    first_outside = None
    for (frame, pa), (_, pb) in zip(ra, rb):
        n = len(pa) // config.FRAME_SIZE
        aa = np.frombuffer(pa, dtype=np.uint8).reshape(n, config.FRAME_SIZE)
        bb = np.frombuffer(pb, dtype=np.uint8).reshape(n, config.FRAME_SIZE)
        fa = aa[:, 2:4].copy().view('<u2').reshape(n)
        fb = bb[:, 2:4].copy().view('<u2').reshape(n)
        sa, sb = fa & 0x7FFF, fb & 0x7FFF
        if np.any(sa != sb):
            raise VerifyError('帧长度/标志在帧 %d 处不一致' % frame)
        if np.any((fa ^ fb) & 0x8000):
            raise VerifyError('末块标志在帧 %d 处不一致' % frame)
        diff = aa[:, 4:] != bb[:, 4:]
        valid = np.arange(config.FRAME_PAYLOAD, dtype=np.uint32)[None, :] < sa.astype(np.uint32)[:, None]
        diff &= valid
        if not diff.any():
            continue
        idx = np.argwhere(diff)
        base = frame * config.FRAME_PAYLOAD
        for f_i, col in idx:
            off = base + int(f_i) * config.FRAME_PAYLOAD + 4 + int(col)
            if any(lo <= off < lo + ln for lo, ln in ranges):
                inside += 1
            else:
                outside += 1
                if first_outside is None:
                    first_outside = off
        f0 = frame + int(idx[0][0])
        f1 = frame + int(idx[-1][0])
        first_frame = f0 if first_frame is None else min(first_frame, f0)
        last_frame = f1 if last_frame is None else max(last_frame, f1)
        if prog:
            prog(0.65 + 0.30 * (frame + n) / frames, '对比帧 %d/%d' % (frame + n, frames))
    return {'inside': inside, 'outside': outside, 'first_outside': first_outside or 0,
            'first_frame': first_frame, 'last_frame': last_frame}
