# -*- coding: utf-8 -*-
r"""命令行入口（GUI 之外的无界面用法）。

    python -X utf8 tools/bodydata_verifykey/cli.py build  --src local/BODYDATA.DAT --out output/BODYDATA_mod.DAT
    python -X utf8 tools/bodydata_verifykey/cli.py verify --dat output/BODYDATA_mod.DAT --source local/BODYDATA.DAT
"""
import argparse
import json
import os
import sys
import traceback

if __package__ in (None, ''):
    _REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    if _REPO_ROOT not in sys.path:
        sys.path.insert(0, _REPO_ROOT)
    from tools.bodydata_verifykey import config, pipeline, verify as verify_mod   # noqa: E402
else:
    from . import config, pipeline, verify as verify_mod                          # noqa: E402


def _progress(p, msg):
    bar = int(p * 30)
    sys.stdout.write('\r[%s%s] %5.1f%% %s' % ('#' * bar, '.' * (30 - bar), p * 100, msg or ''))
    sys.stdout.flush()


def cmd_build(a):
    report = pipeline.build(a.src, a.out, a.key, pub_pem=a.pub,
                            patch_vk=not a.no_vk, swap_pem=not a.no_pem,
                            force=a.force, tools_dir=a.tools_dir,
                            log=lambda *x: print(*x, flush=True),
                            progress=_progress)
    print()
    print(json.dumps({k: v for k, v in report.items() if k != 'patched_libs'},
                     indent=2, ensure_ascii=False))
    for lib in report['patched_libs']:
        print('  %-46s %#07x %s' % (lib['name'], lib['offset'], lib['status']))
    if a.report:
        with open(a.report, 'w', encoding='utf-8') as f:
            json.dump(report, f, indent=2, ensure_ascii=False)
        print('报告已写入', a.report)
    return 0


def cmd_verify(a):
    rep = verify_mod.verify(a.dat, pub_pem=a.pub, priv_pem=a.key, source=a.source,
                            deep=not a.fast, tools_dir=a.tools_dir,
                            log=lambda *x: print(*x, flush=True),
                            progress=_progress)
    print()
    for c in rep['checks']:
        mark = {'ok': 'PASS', 'fail': 'FAIL', 'warn': 'WARN', 'skip': 'SKIP'}[c['status']]
        print('[%s] %s\n       %s' % (mark, c['title'], c['detail']))
    print('\n结论：%s' % ('全部通过' if rep['ok'] else '存在问题'))
    print('SHA-256：%s' % rep.get('sha256', ''))
    if a.report:
        with open(a.report, 'w', encoding='utf-8') as f:
            json.dump(rep, f, indent=2, ensure_ascii=False)
        print('报告已写入', a.report)
    return 0 if rep['ok'] else 2


def main(argv=None):
    p = argparse.ArgumentParser(description='%s %s' % (config.APP_NAME, config.APP_VERSION))
    sub = p.add_subparsers(dest='cmd', required=True)

    b = sub.add_parser('build', help='打补丁 + 重新签名')
    b.add_argument('--src', required=True)
    b.add_argument('--out', required=True)
    b.add_argument('--key', default=None,
                   help='签名私钥 PEM（默认 %s）' % config.DEFAULT_PRIV_PEM)
    b.add_argument('--pub', default=None,
                   help='公钥 PEM（默认 %s）' % config.DEFAULT_PUB_PEM)
    b.add_argument('--no-vk', action='store_true', help='不打 verifyKey 补丁')
    b.add_argument('--no-pem', action='store_true', help='不替换 VerificationKey.pem')
    b.add_argument('--force', action='store_true', help='入口字节异常时仍强制补丁')
    b.add_argument('--tools-dir', default=None, help='squashfs-tools-ng 目录（可选）')
    b.add_argument('--report', help='写出 JSON 报告')
    b.set_defaults(func=cmd_build)

    v = sub.add_parser('verify', help='校验 DAT')
    v.add_argument('--dat', required=True)
    v.add_argument('--pub', default=None,
                   help='验签公钥 PEM（默认 %s）' % config.DEFAULT_PUB_PEM)
    v.add_argument('--key', default=None,
                   help='私钥 PEM，用于核对密钥对（默认 %s）' % config.DEFAULT_PRIV_PEM)
    v.add_argument('--source', help='源包（对比差异范围）')
    v.add_argument('--fast', action='store_true', help='跳过逐帧校验')
    v.add_argument('--tools-dir', default=None, help='squashfs-tools-ng 目录（可选）')
    v.add_argument('--report', help='写出 JSON 报告')
    v.set_defaults(func=cmd_verify)

    a = p.parse_args(argv)
    try:
        return a.func(a)
    except Exception:                                            # noqa: BLE001
        traceback.print_exc()
        return 1


if __name__ == '__main__':
    sys.exit(main())
