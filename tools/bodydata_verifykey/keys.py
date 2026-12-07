# -*- coding: utf-8 -*-
"""密钥定位与配对检查（工作区既有 keys 目录）。"""
import hashlib
import os

from cryptography.hazmat.primitives import serialization

from . import config


class KeyFileError(ValueError):
    pass


def resolve(value, default_name):
    """空值用目录默认文件；相对文件名在密钥目录内解析。"""
    if not value:
        return os.path.join(config.KEY_DIR, default_name)
    if os.path.isfile(value):
        return os.path.abspath(value)
    cand = os.path.join(config.KEY_DIR, value)
    if os.path.isfile(cand):
        return cand
    raise KeyFileError('找不到密钥文件：%s（也不在 %s 内）' % (value, config.KEY_DIR))


def load_private(path):
    with open(path, 'rb') as f:
        return serialization.load_pem_private_key(f.read(), password=None)


def load_public(path):
    with open(path, 'rb') as f:
        blob = f.read().replace(b'\r\n', b'\n').strip() + b'\n'
    return blob, serialization.load_pem_public_key(blob)


def public_pem_of(private_key):
    pem = private_key.public_key().public_bytes(
        serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo)
    return pem if pem.endswith(b'\n') else pem + b'\n'


def fingerprint(blob):
    return hashlib.sha256(blob).hexdigest()


def check_pair(priv_path, pub_path):
    """确认私钥导出的公钥与公钥文件一致（只比较公钥，不输出私钥内容）。"""
    priv = load_private(priv_path)
    derived = public_pem_of(priv)
    pub_blob, pub = load_public(pub_path)
    pn, qn = priv.private_numbers().public_numbers, pub.public_numbers()
    same_math = pn.n == qn.n and pn.e == qn.e
    return {
        'same': bool(same_math and derived.strip() == pub_blob.strip()),
        'priv': os.path.abspath(priv_path),
        'pub': os.path.abspath(pub_path),
        'bits': priv.key_size,
        'pub_sha256': fingerprint(pub_blob),
        'derived_sha256': fingerprint(derived),
    }
