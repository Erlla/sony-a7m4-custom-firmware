# -*- coding: utf-8 -*-
"""BODYDATA verifyKey 补丁工具 —— 共享常量。

所有常量都来自本工作区已验证的 A7M4 / CXD90057 固件结构：
  * UFU 容器 TLV：DATV / PROV / UDID / FDAT / DEND
  * FDAT：N×1024B 密文帧 + 16B IV + 256B RSA 签名（0x110 尾部）
  * 明文流：512B UDTRFIRM 头 + 更新器 squashfs + 固件 TAR
  * 帧明文：[u16 校验和][u16 长度|末块标志][1020B 载荷][0xFF 填充]
"""

APP_NAME = 'BODYDATA verifyKey 补丁工具'
APP_VERSION = '1.0.0'

# UFU 魔数（8B）
UFU_MAGIC = b'\x89UFU\r\n\x1a\n'

# FDAT 两层密钥（CXD90057 第 5 代；v6.02 实测使用 k8）
KEY_AES = bytes.fromhex('E3B0C44298FC1C149AFBF4C8996FB924')          # AES-128-ECB，仅前 512B
KEY_K8 = bytes.fromhex('434589432D319010F1132727353286CE'
                       '4D7EDE8B9C4F7217A0E0226E0F0EDC69')           # AES-256-CBC，其余全部

# 帧参数
FRAME_SIZE = 1024
FRAME_PAYLOAD = 1020
FDAT_TRAILER = 0x110            # 16B IV + 256B RSA-2048 签名
RSA_BYTES = 256

# 目标 stub：AArch64 `mov w0,#0 ; ret`（8 字节，返回成功）
STUB = bytes.fromhex('00008052c0035fd6')
STUB_TEXT = 'mov w0,#0 ; ret'

# 符号（Itanium C++ ABI）
VK_SYMBOL = '_ZN7Updater21SignatureVerification9verifyKeyEPKc'
VS_SYMBOL = '_ZN7Updater21SignatureVerification15VerifySignatureENS_13verify_info_tEPKc'

# 公开方法给出的 4 个更新器库及其 verifyKey 文件偏移（用于交叉核对）
KNOWN_VK_OFFSETS = {
    'usr/lib/libsdfileinputupdaterapi.so': 0xA9A8,
    'usr/lib/libupdaterapi.so': 0x13324,
    'usr/lib/libseninputupdaterapi.so': 0x5244,
    'usr/lib/libuudfileinputupdaterapi.so': 0x95AC,
}
KNOWN_VK_SIZE = 584

# 允许被覆盖的函数入口前 4 字节（stp x29,x30 两种常见栈帧）+ 已是 stub 的情况
ALLOWED_PROLOGUES = {
    bytes.fromhex('fd7bb2a9'),   # stp x29,x30,[sp,#-0x20]!
    bytes.fromhex('fd7bbba9'),   # stp x29,x30,[sp,#-0x50]!
    bytes.fromhex('fd7bb6a9'),   # stp x29,x30,[sp,#-0xA0]!
    bytes.fromhex('e0800091'),   # add x0,x0,#0x20（个别构建以 mov 起手）
}

# 包内路径
NF1_MEMBER = '0400_updater/dev/nflasha1'
SUM_MEMBER = '0401_updater_sum/updater.sum'
PEM_MEMBER = 'etc/VerificationKey.pem'
INITRD_PATH = 'boot/initrd.img'
P1CHKSUM_PATH = 'p1chksum'

# 内容表 / 成员路径（明文流内，TAR 内相对路径）
TAR_MEMBER_NF1 = NF1_MEMBER
TAR_MEMBER_SUM = SUM_MEMBER

# squashfs 重建参数（与本工作区已往返验证的参数一致）
SQFS_COMPRESSOR = 'gzip'
SQFS_BLOCK_SIZE = '131072'

# 签名：RSA-2048 / PKCS#1 v1.5 / SHA-256，覆盖 [0x7C, end-12-256)
SIG_DIGEST_INFO_SHA256 = bytes.fromhex('3031300d060960864801650304020105000420')

import os

# 默认密钥目录：指向本仓库公开研究密钥对目录（keys/published）。
# 注意：该私钥已公开，仅作研究与复现参考；如需独立信任身份请通过 --key / --pub 指定自有离线密钥。
_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
KEY_DIR = os.path.join(_REPO_ROOT, 'keys', 'published')
PRIV_PEM_NAME = 'A7M4_updater_private.pem'
PUB_PEM_NAME = 'A7M4_updater_public.pem'
DEFAULT_PRIV_PEM = os.path.join(KEY_DIR, PRIV_PEM_NAME)
DEFAULT_PUB_PEM = os.path.join(KEY_DIR, PUB_PEM_NAME)
