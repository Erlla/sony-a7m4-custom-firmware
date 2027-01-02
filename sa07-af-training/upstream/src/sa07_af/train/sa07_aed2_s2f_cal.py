"""Calibrated generator & verifier for aed2_dica_s2f.bin & aed2_dicb_s2f.bin (580 B).

Verified against CPAPP-B.BIN ddl_minna_keypoint_evalS2fTable (0x265CB8):
  - Header (64 B): 8 bins of (f32 lower_threshold, u16 lut_start_idx, u16 n_steps)
  - Body  (516 B): 129 x float32 FP-rate LUT (active entries 0..112 monotonically increasing)
  - Output score:  conv_score_q16 = int((1.0 - FP_rate(raw_score)) * 65536.0)
"""
from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path
import numpy as np

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import AF_WORK_ROOT as AF_ROOT, EXPORT_DIR, REPO_ROOT, SABIN_DIR  # noqa: E402
from sa07.codec import S2FTable, pack_s2f, unpack_s2f  # noqa: E402


def calibrate_s2f(raw: bytes, gamma: float = 1.15) -> bytes:
    """Apply smooth monotonic power-law calibration fp' = fp^gamma (gamma>1 => higher recall in mid-band)."""
    tbl = unpack_s2f(raw)
    lut = tbl.lut.copy()
    # Active entries sit in [0..112] (1 + 7*16 = 113); entries [113..128] are 0.0 padding in official files
    nz = np.where(lut > 0.0)[0]
    last_nz = int(nz[-1]) if len(nz) else 112
    sub = np.clip(lut[: last_nz + 1], 0.0, 1.0)
    cal = np.power(sub, gamma).astype(np.float32)
    cal[0] = 0.0
    # Guarantee strict non-decreasing monotonicity
    cal = np.maximum.accumulate(cal)
    lut[: last_nz + 1] = cal
    out = pack_s2f(S2FTable(thresholds=tbl.thresholds, flags=tbl.flags, lut=lut))
    assert len(out) == 580
    return out


def main() -> None:
    p = argparse.ArgumentParser(description="AED2 s2f score-to-FP LUT calibrator")
    p.add_argument("--gamma", type=float, default=1.15, help="Power-law exponent (>1 boosts low-light/occluded recall)")
    args = p.parse_args()
    EXPORT_DIR.mkdir(parents=True, exist_ok=True)
    for fn in ("aed2_dica_s2f.bin", "aed2_dicb_s2f.bin"):
        raw = (SABIN_DIR / fn).read_bytes()
        cal = calibrate_s2f(raw, gamma=args.gamma)
        out_p = EXPORT_DIR / fn.replace(".bin", f"_2026_g{int(round(args.gamma*100))}.bin")
        out_p.write_bytes(cal)
        t0, t1 = unpack_s2f(raw), unpack_s2f(cal)
        print(f"[OK] {out_p.name} (580 B, sha256={hashlib.sha256(cal).hexdigest()[:12]}) | "
              f"fp@idx32: {t0.lut[32]:.4f}->{t1.lut[32]:.4f}, fp@idx64: {t0.lut[64]:.4f}->{t1.lut[64]:.4f}, fp@idx96: {t0.lut[96]:.4f}->{t1.lut[96]:.4f}")


if __name__ == "__main__":
    main()
