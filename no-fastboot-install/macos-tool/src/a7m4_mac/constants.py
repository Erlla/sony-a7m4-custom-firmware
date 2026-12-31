"""Shared constants, pinned asset SHA-256 digests, and known firmware metadata."""
from __future__ import annotations

import os
from pathlib import Path

PACKAGE_ROOT = Path(__file__).resolve().parents[2]
ASSETS_DIR = Path(os.environ["A7M4_MAC_ASSETS_DIR"]).resolve() if os.environ.get("A7M4_MAC_ASSETS_DIR") else (PACKAGE_ROOT / "assets")
_UPSTREAM_APP_DIR = PACKAGE_ROOT.parent / "software/app"

_UPSTREAM_ASSET_FALLBACKS: dict[str, Path] = {
    "libJit_template.so": _UPSTREAM_APP_DIR / "rpc_worker/libJit_template.so",
    "profile.json": _UPSTREAM_APP_DIR / "profiles/profile.json",
    "m4_profile.json": _UPSTREAM_APP_DIR / "container/m4_profile.json",
}


def resolve_asset(rel: str) -> Path:
    """Resolve an asset from bundled ASSETS_DIR first, then upstream software/app/ in-repo."""
    local = ASSETS_DIR / rel
    if local.is_file():
        return local
    fallback = _UPSTREAM_ASSET_FALLBACKS.get(rel)
    if fallback is not None and fallback.is_file():
        return fallback
    return local

SONY_VID = 0x054C
NORMAL_PID = 0x0DA5   # 3493 — ILCE-7M4 Mass Storage (MSC)
SERVICE_PID = 0x0336  # 822  — ILCE-7M4 Service Mode
ALLOWED_PIDS = frozenset((NORMAL_PID, SERVICE_PID))

MODEL_NAME = "ILCE-7M4"
MODEL_ID_HEX = "01030081"
MODEL_ID_LE_INT = 0x01030081

# Partition / RPC limits matching Erlla 1.04 precompiled AArch64 worker
P1_BYTES = 25_100_288
FAT_BYTES = 19_377_152
READ_CHUNK_BYTES = 256 * 1024
MAX_JIRITSU_UPLOAD = 65_520
MAX_WINDOW_BYTES = 16_384
MAX_WINDOWS = 768
MAX_STAGE_BYTES = 24 * 1024 * 1024
DEFAULT_IDLE_TIMEOUT_SEC = 1800

# Pinned local asset SHA-256 digests (verified before use)
PINNED_ASSETS: dict[str, str] = {
    "libJit_template.so": "f7bca7be4a282d30808ea004b0dc5c8636b7e8f17ac17f7562b7cb5595210d67",
    "squashfs/sqfs2tar": "931a4ff697a9d039226d5c4ae2c90e45449e583497fe96f23b41b165ee5283f1",
    "squashfs/tar2sqfs": "63c7dbea578988f2058e8536007f8bc9aa7794ec7c00809ee8e256349fdc3569",
    "sony_pmca/pmca/usb/constants.py": "345f0184fe0127b61cd8ef6f861c513e43468b6f8f926304eda960450870a912",
    "sony_pmca/pmca/usb/crypto.py": "4cae5195d85d20142f674c7073c7c5ae34c10b39fb834a6851f0b77fc55236b5",
}

# Known BODYDATA.DAT SHA-256 entries documented in Erlla's repository.
# Users can also supply an explicit --expected-sha256 for any specific release (e.g. v0.1.6).
KNOWN_BODYDATA: dict[str, dict[str, object]] = {
    "ad6df47a0a93a46336b9920a0d8891d0c766f8c96fa68ebda8685f6c21621188": {
        "name": "Official Sony ILCE-7M4 Firmware v6.02",
        "kind": "official",
        "version": "6.02",
        "expected_bytes": 757_480_856,
        "notes": "Erlla documented baseline official v6.02 package (M4-Ver.6.02.DAT).",
    },
}

# Expected minimum size for a real ILCE-7M4 BODYDATA.DAT (~720 MiB); used for sanity checks.
MIN_REAL_BODYDATA_BYTES = 100 * 1024 * 1024
MAX_REAL_BODYDATA_BYTES = 2 * 1024 * 1024 * 1024
