#!/usr/bin/env python3
"""Independent Phase 3 Model, Hardware-Invariant & Baseline Comparison Gate for SA_AED2_SA07.

Independently verifies any SA_AED2_SA07 `.afm` package directly from its packed bytes:
  1. `pack_afm.py verify --check-invariants --strict-filename` + independent C-ABI check.
  2. Dual `s2f` LUT 65,537-point Q16 ARM float32 (`0x265CB8`) OOB & monotonicity sweep.
  3. Pure `int64` bit-exact layer-by-layer emulation across dicA, dicB, and OV9 Stage-2
     (asserting 0 int32 overflows and 0.000000% intermediate clamp saturation).
  4. Full blind benchmark on locked in-domain (`te`) + external OOD (`ood`) + low-light/dusk/defocus
     stress + orthogonal camera stress + cross-class bio rejection + 500 dark-double-dot adversarial
     gate (`0.0%` false-lock at `s2f >= 0.98`) + full-frame sliding-window tracking.
  5. Apples-to-apples side-by-side comparison vs xcsilent baseline `.afm` (Car & Airplane).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

import cv2
import numpy as np
import torch
import torch.nn.functional as F
from sklearn.metrics import roc_auc_score

torch.backends.cuda.matmul.allow_tf32 = False
torch.backends.cudnn.allow_tf32 = False

VERIFY_DIR = Path(__file__).resolve().parent
TRAIN_ROOT = VERIFY_DIR.parent
REPO_ROOT = TRAIN_ROOT.parent
UPSTREAM_SA07_ROOT = TRAIN_ROOT / "upstream" / "src" / "sa07_af"
PACK_AFM_SCRIPT = TRAIN_ROOT / "upstream" / "src" / "af_plugin" / "pack_afm.py"
V2_DIR = TRAIN_ROOT / "v2"

for p in (VERIFY_DIR, TRAIN_ROOT, UPSTREAM_SA07_ROOT, V2_DIR):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import dataset_contract as dc  # noqa: E402
import paths as proj_paths  # noqa: E402
import verify_afm_firmware_abi as fw_abi  # noqa: E402
from sa07.aed2_stage1 import (  # noqa: E402
    TrueSA07Aed2Stage1,
    eval_s2f_exact,
    run_int64_aed2_stage1,
)
from sa07.codec import STAGE2_BASE_OFFSETS, unpack_stage2  # noqa: E402
from sa07.stress import apply_orthogonal_camera_stress  # noqa: E402
from train.sa07_stage2_2026 import TrueSA07Stage2  # noqa: E402


def _make_extreme_inputs_64() -> np.ndarray:
    rng = np.random.default_rng(777)
    idx = np.indices((64, 64))
    chk = ((idx[0] + idx[1]) % 2 * 255).astype(np.uint8)
    vstripe = ((idx[1] % 2) * 255).astype(np.uint8)
    hstripe = ((idx[0] % 2) * 255).astype(np.uint8)
    grad = np.tile(np.linspace(0, 255, 64, dtype=np.uint8), (64, 1))
    hl = np.zeros((64, 64), dtype=np.uint8)
    hl[26:38, 12:24] = 255
    hl[26:38, 40:52] = 255
    inv_hl = 255 - hl
    blocks = (((idx[0] // 8 + idx[1] // 8) % 2) * 255).astype(np.uint8)
    night_hl = np.full((64, 64), 14, dtype=np.uint8)
    cv2.circle(night_hl, (20, 34), 4, 255, -1)
    cv2.circle(night_hl, (44, 34), 4, 255, -1)
    return np.stack(
        [
            np.zeros((64, 64), dtype=np.uint8),
            np.full((64, 64), 255, dtype=np.uint8),
            chk,
            vstripe,
            hstripe,
            grad,
            hl,
            inv_hl,
            blocks,
            night_hl,
            rng.integers(0, 256, (64, 64), dtype=np.uint8),
            rng.integers(0, 256, (64, 64), dtype=np.uint8),
        ]
    )


def _make_extreme_inputs_9() -> np.ndarray:
    rng = np.random.default_rng(888)
    idx = np.indices((9, 9))
    chk = ((idx[0] + idx[1]) % 2 * 255).astype(np.uint8)
    hl = np.zeros((9, 9), dtype=np.uint8)
    hl[3:6, 3:6] = 255
    night_hl = np.full((9, 9), 12, dtype=np.uint8)
    night_hl[3:6, 3:6] = 250
    return np.stack(
        [
            np.zeros((9, 9), dtype=np.uint8),
            np.full((9, 9), 255, dtype=np.uint8),
            chk,
            hl,
            night_hl,
            rng.integers(0, 256, (9, 9), dtype=np.uint8),
        ]
    )


def apply_lowlight_defocus_stress(imgs_u8: np.ndarray, seed: int = 20260501) -> np.ndarray:
    """Deterministic low-light / dusk + high-ISO + optical defocus stress (zero synthetic bloom)."""
    rng = np.random.default_rng(seed)
    out = np.empty_like(imgs_u8)
    for i, im in enumerate(imgs_u8):
        f = im.astype(np.float32)
        if i % 2 == 0:
            f = cv2.GaussianBlur(f, (5, 5), sigmaX=1.35)
        gamma = float(rng.uniform(1.35, 2.05))
        gain = float(rng.uniform(0.24, 0.50))
        f = ((np.clip(f, 0.0, 255.0) / 255.0) ** gamma) * 255.0 * gain
        noise = rng.normal(0.0, float(rng.uniform(4.5, 9.5)), size=f.shape).astype(np.float32)
        out[i] = np.clip(np.round(f + noise), 0, 255).astype(np.uint8)
    return out


def unpack_afm_aed2_in_memory(afm_path: Path) -> dict[str, bytes]:
    """Unpack the 4 AED2 sections directly from a verified `.afm` file."""
    abi_rep = fw_abi.verify_afm_file(afm_path, expect_slot=4, strict_filename=False)
    if not abi_rep["ok"]:
        raise ValueError(f"AFM firmware ABI check failed for {afm_path}: {abi_rep['errors']}")
    raw = afm_path.read_bytes()
    out: dict[str, bytes] = {}
    for sec in abi_rep["info"]["sections"]:
        off, sz = sec["offset"], sec["size"]
        out[sec["name"]] = raw[off : off + sz]
    return out


def verify_afm_container_and_invariants(afm_path: Path, strict_filename: bool = True) -> dict[str, Any]:
    """Gate 1: Run pack_afm.py --check-invariants --strict-filename AND independent C-ABI validator."""
    fw_rep = fw_abi.verify_afm_file(afm_path, expect_slot=4, strict_filename=strict_filename)

    cmd = [sys.executable, str(PACK_AFM_SCRIPT), "verify", str(afm_path), "--check-invariants"]
    if strict_filename:
        cmd.append("--strict-filename")
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    pack_ok = proc.returncode == 0
    return {
        "passed": bool(fw_rep["ok"] and pack_ok),
        "sha256": hashlib.sha256(afm_path.read_bytes()).hexdigest(),
        "size_bytes": afm_path.stat().st_size,
        "firmware_abi": fw_rep,
        "pack_afm_rc": proc.returncode,
        "pack_afm_stdout": proc.stdout.strip(),
        "pack_afm_stderr": proc.stderr.strip(),
    }


def verify_s2f_65537_monotonic(s2f_bytes: bytes, label: str) -> dict[str, Any]:
    """Gate 2: Exhaustive 65,537-point Q16 ARM float32 (0x265CB8) sweep."""
    grid_q16 = np.arange(65537, dtype=np.float32) / np.float32(65536.0)
    conf, q16 = eval_s2f_exact(grid_q16, s2f_bytes)
    diffs = np.diff(q16)
    min_q = int(q16.min())
    max_q = int(q16.max())
    oob_cnt = int(np.sum((q16 < 0) | (q16 > 65536)))
    neg_diffs = np.where(diffs < 0)[0]
    strict_mono = len(neg_diffs) == 0
    min_diff = int(diffs.min())
    probe_scores = np.array([0.0, 0.2, 0.4, 0.6, 0.8, 0.9, 0.95, 0.98, 0.99, 1.0], dtype=np.float32)
    probe_conf, _ = eval_s2f_exact(probe_scores, s2f_bytes)

    # Find exact raw score thresholds where conf crosses 0.60 and 0.98
    idx60 = np.where(conf >= 0.60)[0]
    idx98 = np.where(conf >= 0.98)[0]
    raw_at_60 = round(float(grid_q16[idx60[0]]), 5) if len(idx60) else None
    raw_at_98 = round(float(grid_q16[idx98[0]]), 5) if len(idx98) else None

    return {
        "label": label,
        "passed": (oob_cnt == 0 and strict_mono),
        "passed_with_1ulp_tol": (oob_cnt == 0 and min_diff >= -1),
        "q16_min": min_q,
        "q16_max": max_q,
        "oob_count": oob_cnt,
        "inversion_count": int(len(neg_diffs)),
        "min_diff_q16": min_diff,
        "raw_score_at_s2f_60": raw_at_60,
        "raw_score_at_s2f_98": raw_at_98,
        "probes": {f"{s:.2f}": round(float(c), 4) for s, c in zip(probe_scores, probe_conf)},
    }


def run_int64_stage2_strict(dic2: bytes, x9_u8: np.ndarray, scales: tuple[int, ...] = (16, 32, 48)) -> dict[str, Any]:
    """Pure int64 hardware-exact verification of ALL OV9 Stage-2 layers (incl. pre-LeakyReLU int16)."""
    base_off = STAGE2_BASE_OFFSETS["aed2_dic2.bin"]
    t_raw, _, _ = unpack_stage2(dic2, base_off)
    t = {k: v.astype(np.int64) for k, v in t_raw.items()}
    tmp = TrueSA07Stage2(dic2, base_off, id_div_sc=True)
    specs = tmp.specs

    def rsh(x: np.ndarray, sh: int) -> np.ndarray:
        return (x + (1 << (sh - 1))) >> sh if sh > 0 else x

    worst_sat: dict[str, float] = {}
    overflow_layers: list[str] = []

    for sc in scales:
        def rec(nm: str, y: np.ndarray, lo: int, hi: int, amin: int, amax: int) -> np.ndarray:
            key = f"sc{sc}_{nm}"
            if amin < -(1 << 31) or amax >= (1 << 31):
                if key not in overflow_layers:
                    overflow_layers.append(key)
            sat = float(np.mean((y <= lo) | (y >= hi)))
            if sat > 0.0:
                worst_sat[key] = max(worst_sat.get(key, 0.0), sat)
            return np.clip(y, lo, hi)

        def conv_s2(nm: str, x: np.ndarray, wk: str, bk: str, pad: int = 0) -> np.ndarray:
            bsh, osh, chi, clo = specs[nm]
            w = t[wk].reshape(-1, x.shape[1], 3, 4)[:, :, :, :3]
            b = t[bk][: w.shape[0]]
            yc = F.conv2d(
                torch.from_numpy(x.astype(np.float64)),
                torch.from_numpy(w.astype(np.float64)),
                None,
                stride=1,
                padding=pad,
            ).numpy().astype(np.int64)
            acc = yc + (b[None, :, None, None] << int(bsh))
            y0 = rec(f"{nm}_pre", rsh(acc, int(osh)), -32768, 32767, int(acc.min()), int(acc.max()))
            y_neg = (y0 * 41943 + (1 << 21)) >> 22
            y = np.where(y0 >= 0, y0, y_neg)
            return rec(nm, y, int(clo), int(chi), int(acc.min()), int(acc.max()))

        for i0 in range(0, len(x9_u8), 512):
            sub = x9_u8[i0 : i0 + 512]
            x = (sub.astype(np.int64) * sc)[:, None, :, :]
            x0 = conv_s2("L0", x, "L0_w", "L0_b", pad=0)
            x1 = conv_s2("L1", x0, "L1_w", "L1_b", pad=0)
            x2 = conv_s2("L2", x1, "L2_w", "L2_b", pad=1)
            x3 = conv_s2("L3", x2, "L3_w", "L3_b", pad=1)
            x1s = rec("L1_sc", rsh(x1, int(tmp.sc_sh)), int(tmp.sc_lo), int(tmp.sc_hi), int(x1.min()), int(x1.max()))
            xid_raw = x[:, :, 2:-2, 2:-2]
            xid = rec("ID_sc", rsh(xid_raw, int(tmp.sc_sh)), int(tmp.sc_lo), int(tmp.sc_hi), int(xid_raw.min()), int(xid_raw.max()))
            cat25 = np.concatenate([x3, x1s, xid], axis=1)
            x4 = conv_s2("L4", cat25, "L4_w", "L4_b", pad=0)
            flat = x4.reshape(x4.shape[0], 648)
            for nm, wk, bk, out_dim in (("FA", "FA_w", "FA_b", 1), ("FB", "FB_w", "FB_b", 2)):
                bsh, osh, chi, clo = specs[nm]
                w = t[wk].reshape(out_dim, 648)
                b = t[bk][:out_dim]
                acc = flat @ w.T + (b[None, :] << int(bsh))
                y = rsh(acc, int(osh))
                rec(nm, y, int(clo), int(chi), int(acc.min()), int(acc.max()))

    max_sat = max(worst_sat.values()) if worst_sat else 0.0
    return {
        "passed": (len(overflow_layers) == 0 and len(worst_sat) == 0),
        "n_inputs": int(len(x9_u8)),
        "scales_tested": list(scales),
        "fa_q_out": int(tmp.fa_q_out),
        "int32_overflow_count": len(overflow_layers),
        "overflow_layers": overflow_layers,
        "max_sat_rate": round(max_sat, 8),
        "nonzero_sat_layers": {k: round(v, 8) for k, v in worst_sat.items()},
    }


def run_int64_stage1_strict(dic1: bytes, dic2: bytes, imgs_u8: np.ndarray, slot: str, batch_sz: int = 256) -> tuple[np.ndarray, dict[str, Any]]:
    """Pure int64 layer-by-layer emulation across ALL 28 AED2 Stage-1 layers."""
    fp_parts: list[np.ndarray] = []
    worst_sat: dict[str, float] = {}
    overflow_layers: list[str] = []
    for i0 in range(0, len(imgs_u8), batch_sz):
        pr, st = run_int64_aed2_stage1(dic1, dic2, imgs_u8[i0 : i0 + batch_sz], slot=slot)
        fp_parts.append(pr["face_prob"])
        for lname, info in st.items():
            if info["int32_overflow"] and lname not in overflow_layers:
                overflow_layers.append(lname)
            if info["sat_rate"] > 0.0:
                worst_sat[lname] = max(worst_sat.get(lname, 0.0), info["sat_rate"])
    fp_all = np.concatenate(fp_parts, axis=0) if fp_parts else np.zeros((0,), dtype=np.float64)
    max_sat = max(worst_sat.values()) if worst_sat else 0.0
    return fp_all, {
        "slot": slot,
        "passed": (len(overflow_layers) == 0 and len(worst_sat) == 0),
        "n_inputs": int(len(imgs_u8)),
        "int32_overflow_count": len(overflow_layers),
        "overflow_layers": overflow_layers,
        "max_sat_rate": round(max_sat, 8),
        "nonzero_sat_layers": {k: round(v, 8) for k, v in worst_sat.items()},
    }


def _auc_safe(pos_scores: np.ndarray, neg_scores: np.ndarray) -> float | None:
    if len(pos_scores) == 0 or len(neg_scores) == 0:
        return None
    y = np.concatenate([np.ones(len(pos_scores), dtype=np.int32), np.zeros(len(neg_scores), dtype=np.int32)])
    s = np.concatenate([pos_scores, neg_scores])
    return round(float(roc_auc_score(y, s)), 4)


def eval_stage1_split(
    model: TrueSA07Aed2Stage1,
    device: torch.device,
    x_u8: np.ndarray,
    y_arr: np.ndarray,
    tags: np.ndarray,
    s2f_bytes: bytes,
    shift_mode: str = "round",
    batch_sz: int = 512,
) -> dict[str, Any]:
    model.eval()
    fp_l, lp_l, rp_l, ey_l, no_l = [], [], [], [], []
    with torch.no_grad():
        for i in range(0, len(x_u8), batch_sz):
            xb = torch.from_numpy(x_u8[i : i + batch_sz, None].astype(np.float32)).to(device)
            out = model(xb, shift_mode=shift_mode, return_sat_pen=False)
            fp_l.append(out["face_prob"].cpu().numpy())
            lp_l.append(out["l_prob"].cpu().numpy())
            rp_l.append(out["r_prob"].cpu().numpy())
            ey_l.append(out["eyes"].cpu().numpy())
            no_l.append(out["nose"].cpu().numpy())
    fp = np.concatenate(fp_l, 0)
    lp = np.concatenate(lp_l, 0)
    rp = np.concatenate(rp_l, 0)
    eyes = np.concatenate(ey_l, 0)
    nose = np.concatenate(no_l, 0)
    conf, _ = eval_s2f_exact(fp, s2f_bytes)

    is_pos = y_arr[:, 0] > 0.5
    is_peak = is_pos & (y_arr[:, 1] > 0.5)
    is_neg = ~is_pos

    gt_k = y_arr[is_pos, 2:8]
    mae_el = float(np.mean(np.hypot(eyes[is_pos, 0] - gt_k[:, 0], eyes[is_pos, 1] - gt_k[:, 1])) * 64.0)
    mae_er = float(np.mean(np.hypot(eyes[is_pos, 2] - gt_k[:, 2], eyes[is_pos, 3] - gt_k[:, 3])) * 64.0)
    mae_n = float(np.mean(np.hypot(nose[is_pos, 0] - gt_k[:, 4], nose[is_pos, 1] - gt_k[:, 5])) * 64.0)
    mae_avg = (mae_el + mae_er + mae_n) / 3.0

    lr_ok = float(np.mean(eyes[is_pos, 0] < eyes[is_pos, 2])) if is_pos.any() else 0.0
    dl = np.hypot(eyes[is_pos, 0] - nose[is_pos, 0], eyes[is_pos, 1] - nose[is_pos, 1])
    dr = np.hypot(eyes[is_pos, 2] - nose[is_pos, 0], eyes[is_pos, 3] - nose[is_pos, 1])
    sym = float(np.mean(np.minimum(dl, dr) / np.maximum(np.maximum(dl, dr), 1e-4))) if is_pos.any() else 0.0

    bio_m = tags == 4
    dom_m = tags == 6
    return {
        "n_pos": int(is_pos.sum()),
        "n_peak": int(is_peak.sum()),
        "n_neg": int(is_neg.sum()),
        "auc_all": _auc_safe(fp[is_pos], fp[is_neg]),
        "auc_same_bg": _auc_safe(fp[is_pos], fp[tags == 1]),
        "auc_misaligned": _auc_safe(fp[is_pos], fp[tags == 2]),
        "auc_pure_neg": _auc_safe(fp[is_pos], fp[tags == 3]),
        "auc_bio": _auc_safe(fp[is_pos], fp[bio_m]),
        "auc_domain": _auc_safe(fp[is_pos], fp[dom_m]),
        "auc_eye_l": _auc_safe(lp[is_pos], lp[is_neg]),
        "auc_eye_r": _auc_safe(rp[is_pos], rp[is_neg]),
        "mae_el_px": round(mae_el, 2),
        "mae_er_px": round(mae_er, 2),
        "mae_nose_px": round(mae_n, 2),
        "mae_avg_px": round(mae_avg, 2),
        "lr_order_ok": round(lr_ok, 4),
        "sym_ratio": round(sym, 4),
        "bio_mean_f": round(float(fp[bio_m].mean()), 4) if bio_m.any() else None,
        "bio_s2f_fp_98": round(float(np.mean(conf[bio_m] >= 0.98)), 5) if bio_m.any() else None,
        "domain_s2f_fp_98": round(float(np.mean(conf[dom_m] >= 0.98)), 5) if dom_m.any() else None,
        "s2f_peak_lock_98": round(float(np.mean(conf[is_peak] >= 0.98)), 4) if is_peak.any() else None,
        "s2f_pos_lock_98": round(float(np.mean(conf[is_pos] >= 0.98)), 4),
        "s2f_pos_track_60": round(float(np.mean(conf[is_pos] >= 0.60)), 4),
        "s2f_neg_fp_98": round(float(np.mean(conf[is_neg] >= 0.98)), 5),
        "s2f_neg_fp_60": round(float(np.mean(conf[is_neg] >= 0.60)), 5),
        "eye_max_ge_80_pos": round(float(np.mean(np.maximum(lp[is_pos], rp[is_pos]) >= 0.80)), 4),
        "_raw_fp": fp,
    }


def eval_stage2_split(
    model: TrueSA07Stage2,
    device: torch.device,
    x24: np.ndarray,
    y_arr: np.ndarray,
    tags: np.ndarray,
    sc: float = 32.0,
    rmode: str = "round",
) -> dict[str, Any]:
    model.eval()
    x9 = np.stack([cv2.resize(im, (9, 9), interpolation=cv2.INTER_AREA) for im in x24]).astype(np.float32) * sc
    fa_l, fb_l = [], []
    with torch.no_grad():
        for i in range(0, len(x9), 512):
            xb = torch.from_numpy(x9[i : i + 512, None]).to(device)
            fa, fb = model(xb, rmode=rmode)
            fa_l.append(fa.cpu().numpy().ravel())
            fb_l.append(fb.cpu().numpy())
    fa = np.concatenate(fa_l, 0)
    fb = np.concatenate(fb_l, 0)
    is_p = y_arr[:, 0] > 0.5
    is_n = ~is_p
    rx = float(np.corrcoef(fb[is_p, 0], y_arr[is_p, 1])[0, 1]) if fb[is_p, 0].std() > 1e-4 else 0.0
    ry = float(np.corrcoef(fb[is_p, 1], y_arr[is_p, 2])[0, 1]) if fb[is_p, 1].std() > 1e-4 else 0.0
    return {
        "n_pos": int(is_p.sum()),
        "n_neg": int(is_n.sum()),
        "auc_all": _auc_safe(fa[is_p], fa[is_n]),
        "auc_bg": _auc_safe(fa[is_p], fa[tags == 1]),
        "auc_shifted": _auc_safe(fa[is_p], fa[tags == 2]),
        "auc_bio": _auc_safe(fa[is_p], fa[tags == 3]),
        "auc_domain": _auc_safe(fa[is_p], fa[tags == 4]),
        "pos_median": round(float(np.median(fa[is_p])), 1),
        "neg_median": round(float(np.median(fa[is_n])), 1),
        "pos_gt0_rate": round(float(np.mean(fa[is_p] > 0.0)), 4),
        "neg_gt0_rate": round(float(np.mean(fa[is_n] > 0.0)), 4),
        "fb_corr_dx": round(rx, 4),
        "fb_corr_dy": round(ry, 4),
    }


def eval_dark_dots_gate(
    mA: TrueSA07Aed2Stage1,
    mB: TrueSA07Aed2Stage1,
    s2f_a: bytes,
    s2f_b: bytes,
    device: torch.device,
    dark_dots_u8: np.ndarray,
) -> dict[str, Any]:
    """500 dark-double-dot adversarial gate: MUST achieve 0.0% false-lock at s2f >= 0.98."""
    mA.eval()
    mB.eval()
    fpA_l, fpB_l = [], []
    with torch.no_grad():
        for i in range(0, len(dark_dots_u8), 256):
            xb = torch.from_numpy(dark_dots_u8[i : i + 256, None].astype(np.float32)).to(device)
            fpA_l.append(mA(xb)["face_prob"].cpu().numpy())
            fpB_l.append(mB(xb)["face_prob"].cpu().numpy())
    fpA = np.concatenate(fpA_l, 0)
    fpB = np.concatenate(fpB_l, 0)
    cA, _ = eval_s2f_exact(fpA, s2f_a)
    cB, _ = eval_s2f_exact(fpB, s2f_b)
    c_dual = np.maximum(cA, cB)
    fl_a = int(np.sum(cA >= 0.98))
    fl_b = int(np.sum(cB >= 0.98))
    fl_dual = int(np.sum(c_dual >= 0.98))
    return {
        "n": int(len(dark_dots_u8)),
        "passed": (fl_dual == 0),
        "dicA_raw_mean": round(float(fpA.mean()), 4),
        "dicB_raw_mean": round(float(fpB.mean()), 4),
        "dicA_s2f_fp_98": round(fl_a / max(1, len(cA)), 5),
        "dicB_s2f_fp_98": round(fl_b / max(1, len(cB)), 5),
        "dual_s2f_fp_98": round(fl_dual / max(1, len(c_dual)), 5),
        "dual_s2f_fp_98_count": fl_dual,
        "dual_s2f_fp_60": round(float(np.mean(c_dual >= 0.60)), 5),
        "dual_s2f_max": round(float(c_dual.max()), 5),
    }


def _box_iou_xywh(a: tuple[float, float, float, float], b: list[float]) -> float:
    ax1, ay1, aw, ah = a
    bx1, by1, bw, bh = b[0], b[1], b[2], b[3]
    ix1, iy1 = max(ax1, bx1), max(ay1, by1)
    ix2, iy2 = min(ax1 + aw, bx1 + bw), min(ay1 + ah, by1 + bh)
    inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
    union = aw * ah + bw * bh - inter
    return inter / max(union, 1e-6)


def eval_fullframe_tracking(
    mA: TrueSA07Aed2Stage1,
    mB: TrueSA07Aed2Stage1,
    m2: TrueSA07Stage2,
    s2f_a: bytes,
    s2f_b: bytes,
    device: torch.device,
    pos_entries: list[dict[str, Any]],
    neg_entries: list[dict[str, Any]],
    manifest_path: Path,
    work_root: Path,
    scenario: str = "CLEAN_DAY",
    max_imgs: int = 80,
) -> dict[str, Any]:
    """Dual-dict full-frame sliding-window tracking & false-lock benchmark."""
    mA.eval()
    mB.eval()
    m2.eval()
    rng = np.random.default_rng(20260707 if scenario != "CLEAN_DAY" else 20260701)

    def degrade(gray: np.ndarray) -> np.ndarray:
        if scenario == "CLEAN_DAY":
            return gray
        f = cv2.GaussianBlur(gray.astype(np.float32), (5, 5), sigmaX=1.3)
        f = ((f / 255.0) ** 1.65) * 255.0 * 0.36 + rng.normal(0.0, 6.5, gray.shape).astype(np.float32)
        return np.clip(np.round(f), 0, 255).astype(np.uint8)

    def scan_image(gray: np.ndarray) -> tuple[float, float, float, tuple[int, int, int] | None, float, str, float]:
        H, W = gray.shape
        min_d = min(H, W)
        win_sizes = sorted(
            set(
                int(round(min_d * r))
                for r in (0.16, 0.22, 0.30, 0.40, 0.54, 0.72, 0.94)
                if int(round(min_d * r)) >= 36
            )
        )
        crops, boxes = [], []
        for ws in win_sizes:
            step = max(14, int(round(ws * 0.22)))
            xs = list(range(0, max(1, W - ws + 1), step))
            if xs[-1] != W - ws:
                xs.append(max(0, W - ws))
            ys = list(range(0, max(1, H - ws + 1), step))
            if ys[-1] != H - ws:
                ys.append(max(0, H - ws))
            for y0 in ys:
                for x0 in xs:
                    crops.append(cv2.resize(gray[y0 : y0 + ws, x0 : x0 + ws], (64, 64), interpolation=cv2.INTER_AREA))
                    boxes.append((x0, y0, ws))
        if not crops:
            return 0.0, 0.0, 0.0, None, -9999.0, "none", 0.0
        arr = np.stack(crops)
        best_cA = best_cB = best_c = -1.0
        best_i = 0
        best_eyes = None
        best_src = "dicA"
        best_eye_max = 0.0
        with torch.no_grad():
            for i in range(0, len(arr), 512):
                xb = torch.from_numpy(arr[i : i + 512, None].astype(np.float32)).to(device)
                oA = mA(xb)
                oB = mB(xb)
                cA, _ = eval_s2f_exact(oA["face_prob"].cpu().numpy(), s2f_a)
                cB, _ = eval_s2f_exact(oB["face_prob"].cpu().numpy(), s2f_b)
                kA, kB = int(np.argmax(cA)), int(np.argmax(cB))
                if cA[kA] > best_cA:
                    best_cA = float(cA[kA])
                if cB[kB] > best_cB:
                    best_cB = float(cB[kB])
                if cA[kA] >= cB[kB] and cA[kA] > best_c:
                    best_c, best_i, best_src = float(cA[kA]), i + kA, "dicA"
                    best_eyes = oA["eyes"][kA].cpu().numpy()
                    best_eye_max = float(max(oA["l_prob"][kA].item(), oA["r_prob"][kA].item()))
                elif cB[kB] > best_c:
                    best_c, best_i, best_src = float(cB[kB]), i + kB, "dicB"
                    best_eyes = oB["eyes"][kB].cpu().numpy()
                    best_eye_max = float(max(oB["l_prob"][kB].item(), oB["r_prob"][kB].item()))
        x0, y0, ws = boxes[best_i]
        s2_scores = []
        if best_eyes is not None:
            ps = max(12, int(round(ws * 0.28)))
            for ex_n, ey_n in ((best_eyes[0], best_eyes[1]), (best_eyes[2], best_eyes[3])):
                px, py = int(round(x0 + ex_n * ws)), int(round(y0 + ey_n * ws))
                xa, ya = max(0, px - ps // 2), max(0, py - ps // 2)
                xb2, yb2 = min(W, xa + ps), min(H, ya + ps)
                patch = gray[ya:yb2, xa:xb2]
                if patch.size >= 16:
                    p9 = cv2.resize(patch, (9, 9), interpolation=cv2.INTER_AREA).astype(np.float32) * 32.0
                    with torch.no_grad():
                        fa, _ = m2(torch.from_numpy(p9[None, None]).to(device))
                    s2_scores.append(float(fa.item()))
        s2_best = max(s2_scores) if s2_scores else -9999.0
        return best_c, best_cA, best_cB, (x0, y0, ws), s2_best, best_src, best_eye_max

    def _imread_gray_unicode(path: Path) -> np.ndarray | None:
        if not path.is_file():
            return None
        buf = np.frombuffer(path.read_bytes(), dtype=np.uint8)
        if buf.size == 0:
            return None
        return cv2.imdecode(buf, cv2.IMREAD_GRAYSCALE)

    pos_c, pos_cA, pos_cB, pos_hit, pos_s2, pos_eye = [], [], [], [], [], []
    src_counts = {"dicA": 0, "dicB": 0}
    for ent in pos_entries[:max_imgs]:
        rp = dc.resolve_manifest_path(ent["path"], manifest_path, work_root)
        g = _imread_gray_unicode(rp)
        if g is None or min(g.shape) < 48:
            continue
        g = degrade(g)
        c, cA, cB, bx, s2b, src, emax = scan_image(g)
        pos_c.append(c)
        pos_cA.append(cA)
        pos_cB.append(cB)
        pos_eye.append(emax)
        if src in src_counts:
            src_counts[src] += 1
        pos_s2.append(1.0 if s2b > 0.0 else 0.0)
        if bx is not None:
            x0, y0, ws = bx
            cx, cy = x0 + 0.5 * ws, y0 + 0.5 * ws
            hit = any(
                (vb[0] - 0.18 * vb[2] <= cx <= vb[0] + 1.18 * vb[2] and vb[1] - 0.18 * vb[3] <= cy <= vb[1] + 1.18 * vb[3])
                or _box_iou_xywh((x0, y0, ws, ws), vb) >= 0.25
                for vb in ent.get("bboxes", [])
            )
            pos_hit.append(1.0 if hit else 0.0)

    neg_c, neg_c_s2 = [], []
    for ent in neg_entries[:max_imgs]:
        rp = dc.resolve_manifest_path(ent["path"], manifest_path, work_root)
        g = _imread_gray_unicode(rp)
        if g is None or min(g.shape) < 48:
            continue
        g = degrade(g)
        c, _, _, _, s2b, _, _ = scan_image(g)
        neg_c.append(c)
        neg_c_s2.append(c if s2b > 0.0 else 0.0)

    if not pos_c or not neg_c:
        return {"skipped": True, "n_pos": len(pos_c), "n_neg": len(neg_c)}

    pos_ca = np.array(pos_c)
    pos_ea = np.array(pos_eye)
    lk = pos_ca >= 0.98
    trk = pos_ca >= 0.60
    return {
        "scenario": scenario,
        "n_pos": len(pos_c),
        "n_neg": len(neg_c),
        "frame_auc_dual": _auc_safe(pos_ca, np.array(neg_c)),
        "pos_lock_98_dual": round(float(np.mean(lk)), 4),
        "pos_lock_98_dicA": round(float(np.mean(np.array(pos_cA) >= 0.98)), 4),
        "pos_lock_98_dicB": round(float(np.mean(np.array(pos_cB) >= 0.98)), 4),
        "pos_track_60_dual": round(float(np.mean(trk)), 4),
        "eye80_when_locked": round(float(np.mean(pos_ea[lk] >= 0.80)), 4) if lk.any() else 0.0,
        "eye80_when_tracking": round(float(np.mean(pos_ea[trk] >= 0.80)), 4) if trk.any() else 0.0,
        "neg_fp_98_dual": round(float(np.mean(np.array(neg_c) >= 0.98)), 4),
        "neg_fp_98_with_s2": round(float(np.mean(np.array(neg_c_s2) >= 0.98)), 4),
        "pos_top1_on_target": round(float(np.mean(pos_hit)), 4),
        "pos_s2_confirm_gt0": round(float(np.mean(pos_s2)), 4),
        "winner_split": src_counts,
    }


def verify_single_model(
    afm_path: Path,
    subject: str | None = None,
    dataset_dir: Path | None = None,
    ood_dir: Path | None = None,
    work_root: Path | None = None,
    hardware_only: bool = False,
    max_ff_imgs: int = 80,
) -> dict[str, Any]:
    t0 = time.time()
    report: dict[str, Any] = {
        "afm_path": str(afm_path),
        "afm_name": afm_path.name,
        "subject": subject,
        "hardware_only": hardware_only,
        "gates": {},
        "benchmarks": {},
        "errors": [],
    }

    # Gate 1: pack_afm.py + independent C-ABI
    g1 = verify_afm_container_and_invariants(afm_path, strict_filename=True)
    report["gates"]["container_and_invariants"] = g1
    if not g1["passed"]:
        report["errors"].append("Gate 1 FAIL: pack_afm/firmware ABI invariant check failed")
        report["passed"] = False
        return report

    sec = unpack_afm_aed2_in_memory(afm_path)
    dic1 = sec["aed2_dic1.bin"]
    dic2 = sec["aed2_dic2.bin"]
    s2f_a = sec["aed2_dica_s2f.bin"]
    s2f_b = sec["aed2_dicb_s2f.bin"]

    # Gate 2: Dual s2f 65,537-point monotonic Q16 sweep
    g2a = verify_s2f_65537_monotonic(s2f_a, "aed2_dica_s2f.bin")
    g2b = verify_s2f_65537_monotonic(s2f_b, "aed2_dicb_s2f.bin")
    report["gates"]["s2f_dicA"] = g2a
    report["gates"]["s2f_dicB"] = g2b
    if not g2a["passed"]:
        report["errors"].append(f"Gate 2 FAIL: dicA s2f 65537-pt sweep failed (oob={g2a['oob_count']}, inv={g2a['inversion_count']})")
    if not g2b["passed"]:
        report["errors"].append(f"Gate 2 FAIL: dicB s2f 65537-pt sweep failed (oob={g2b['oob_count']}, inv={g2b['inversion_count']})")

    if hardware_only or subject is None:
        ext64 = _make_extreme_inputs_64()
        ext9 = _make_extreme_inputs_9()
        _, g3a = run_int64_stage1_strict(dic1, dic2, ext64, "dicA")
        _, g3b = run_int64_stage1_strict(dic1, dic2, ext64, "dicB")
        g3s2 = run_int64_stage2_strict(dic2, ext9, scales=(16, 32, 48))
        report["gates"]["int64_dicA"] = g3a
        report["gates"]["int64_dicB"] = g3b
        report["gates"]["int64_stage2"] = g3s2
        for lbl, g in (("dicA", g3a), ("dicB", g3b), ("stage2", g3s2)):
            if not g["passed"]:
                report["errors"].append(f"Gate 3 FAIL ({lbl}): ovf={g['int32_overflow_count']}, sat={g['nonzero_sat_layers']}")
        report["elapsed_s"] = round(time.time() - t0, 2)
        report["passed"] = len(report["errors"]) == 0
        return report

    # Load subject datasets
    wr = work_root or proj_paths.AF_WORK_ROOT
    sdir, odir = dc.resolve_subject_dirs(subject, work_root=wr, dataset_dir=dataset_dir, ood_dir=ood_dir)
    manifest_p = sdir / "dataset_manifest.json"
    if manifest_p.exists():
        m = json.loads(manifest_p.read_text(encoding="utf-8"))
        dica_p = dc.resolve_manifest_path(m["dica_npz"], manifest_p, wr)
        dicb_p = dc.resolve_manifest_path(m["dicb_npz"], manifest_p, wr)
        s2_p = dc.resolve_manifest_path(m["s2_npz"], manifest_p, wr)
        dd_p = dc.resolve_manifest_path(m["dark_dots_npz"], manifest_p, wr)
        ood_p = dc.resolve_manifest_path(m["ood_npz"], manifest_p, wr) if m.get("ood_npz") else (odir / f"aed2_{subject}_ood_v2.npz")
        ff_p = dc.resolve_manifest_path(m["fullframe_manifest"], manifest_p, wr)
    else:
        proc = sdir / "processed"
        dica_p = proc / f"aed2_{subject}_dica_v2.npz"
        dicb_p = proc / f"aed2_{subject}_dicb_v2.npz"
        s2_p = proc / f"aed2_{subject}_s2_v2.npz"
        dd_p = proc / f"aed2_{subject}_dark_dots_500.npz"
        ood_p = odir / f"aed2_{subject}_ood_v2.npz"
        ff_p = proc / "fullframe_manifest.json"

    za = np.load(dica_p, allow_pickle=False)
    zb = np.load(dicb_p, allow_pickle=False)
    z2 = np.load(s2_p, allow_pickle=False)
    zdd = np.load(dd_p, allow_pickle=False)
    dark_dots_x = zdd["dark_dots_x"]
    zood = np.load(ood_p, allow_pickle=False) if ood_p.exists() else None

    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    mA = TrueSA07Aed2Stage1(dic1, dic2, slot="dicA").to(device).eval()
    mB = TrueSA07Aed2Stage1(dic1, dic2, slot="dicB").to(device).eval()
    m2 = TrueSA07Stage2(dic2, STAGE2_BASE_OFFSETS["aed2_dic2.bin"], id_div_sc=True).to(device).eval()

    # In-domain locked test + degradations
    te_xa, te_ya, te_ta = za["te_x"], za["te_y"], za["te_tag"]
    te_xb, te_yb, te_tb = zb["te_x"], zb["te_y"], zb["te_tag"]
    te_xa_ll = apply_lowlight_defocus_stress(te_xa, seed=20260501)
    te_xb_ll = apply_lowlight_defocus_stress(te_xb, seed=20260502)
    te_xa_or = apply_orthogonal_camera_stress(te_xa, seed=20260420, allow_affine=False)
    te_xb_or = apply_orthogonal_camera_stress(te_xb, seed=20260421, allow_affine=False)

    res_a_cl = eval_stage1_split(mA, device, te_xa, te_ya, te_ta, s2f_a, "round")
    res_a_tr = eval_stage1_split(mA, device, te_xa, te_ya, te_ta, s2f_a, "trunc")
    res_a_ll = eval_stage1_split(mA, device, te_xa_ll, te_ya, te_ta, s2f_a, "round")
    res_a_or = eval_stage1_split(mA, device, te_xa_or, te_ya, te_ta, s2f_a, "round")

    res_b_cl = eval_stage1_split(mB, device, te_xb, te_yb, te_tb, s2f_b, "round")
    res_b_tr = eval_stage1_split(mB, device, te_xb, te_yb, te_tb, s2f_b, "trunc")
    res_b_ll = eval_stage1_split(mB, device, te_xb_ll, te_yb, te_tb, s2f_b, "round")
    res_b_or = eval_stage1_split(mB, device, te_xb_or, te_yb, te_tb, s2f_b, "round")

    # Gate 3: Pure int64 bit-exact check across FULL locked test + stress + dark_dots + OOD + extreme
    ext64 = _make_extreme_inputs_64()
    gate_xa_parts = [te_xa, te_xa_ll[::4][:800], te_xa_or[::4][:800], dark_dots_x, ext64]
    gate_xb_parts = [te_xb, te_xb_ll[::4][:800], te_xb_or[::4][:800], dark_dots_x, ext64]
    if zood is not None:
        gate_xa_parts.append(zood["dica_x"][:800])
        gate_xb_parts.append(zood["dicb_x"][:800])

    fp64_a, g3a = run_int64_stage1_strict(dic1, dic2, np.concatenate(gate_xa_parts, axis=0), "dicA")
    fp64_b, g3b = run_int64_stage1_strict(dic1, dic2, np.concatenate(gate_xb_parts, axis=0), "dicB")
    g3a["gpu_vs_int64_max_fp_diff"] = round(float(np.max(np.abs(fp64_a[: len(te_xa)] - res_a_cl["_raw_fp"]))), 6)
    g3b["gpu_vs_int64_max_fp_diff"] = round(float(np.max(np.abs(fp64_b[: len(te_xb)] - res_b_cl["_raw_fp"]))), 6)
    g3a["int64_te_auc"] = _auc_safe(fp64_a[: len(te_xa)][te_ya[:, 0] > 0.5], fp64_a[: len(te_xa)][te_ya[:, 0] <= 0.5])
    g3b["int64_te_auc"] = _auc_safe(fp64_b[: len(te_xb)][te_yb[:, 0] > 0.5], fp64_b[: len(te_xb)][te_yb[:, 0] <= 0.5])

    te_s2_x, te_s2_y, te_s2_t = z2["te_x"], z2["te_y"], z2["te_tag"]
    te_s2_ll = apply_lowlight_defocus_stress(te_s2_x, seed=20260503)
    te_s2_or = apply_orthogonal_camera_stress(te_s2_x, seed=20260422, allow_affine=False)
    s2_x9_gate = np.concatenate(
        [
            np.stack([cv2.resize(im, (9, 9), interpolation=cv2.INTER_AREA) for im in te_s2_x]),
            np.stack([cv2.resize(im, (9, 9), interpolation=cv2.INTER_AREA) for im in te_s2_ll[::4][:600]]),
            np.stack([cv2.resize(im, (9, 9), interpolation=cv2.INTER_AREA) for im in te_s2_or[::4][:600]]),
            _make_extreme_inputs_9(),
        ],
        axis=0,
    )
    g3s2 = run_int64_stage2_strict(dic2, s2_x9_gate, scales=(16, 32, 48))

    report["gates"]["int64_dicA"] = g3a
    report["gates"]["int64_dicB"] = g3b
    report["gates"]["int64_stage2"] = g3s2
    for lbl, g in (("dicA", g3a), ("dicB", g3b), ("stage2", g3s2)):
        if not g["passed"]:
            report["errors"].append(f"Gate 3 FAIL ({lbl}): ovf={g['int32_overflow_count']}, sat={g['nonzero_sat_layers']}")

    # Gate 4: 500 dark-double-dot adversarial gate
    g4_dd = eval_dark_dots_gate(mA, mB, s2f_a, s2f_b, device, dark_dots_x)
    report["gates"]["dark_dots_500"] = g4_dd
    if not g4_dd["passed"]:
        report["errors"].append(
            f"Gate 4 FAIL: dark_dots_500 false-lock at s2f>=0.98 = {g4_dd['dual_s2f_fp_98']*100:.2f}% ({g4_dd['dual_s2f_fp_98_count']}/500 != 0)"
        )

    def _clean(d: dict[str, Any]) -> dict[str, Any]:
        return {k: v for k, v in d.items() if not k.startswith("_")}

    report["benchmarks"]["in_domain_te"] = {
        "dicA_clean_round": _clean(res_a_cl),
        "dicA_clean_trunc": _clean(res_a_tr),
        "dicA_lowlight_defocus": _clean(res_a_ll),
        "dicA_ortho_stress": _clean(res_a_or),
        "dicB_clean_round": _clean(res_b_cl),
        "dicB_clean_trunc": _clean(res_b_tr),
        "dicB_lowlight_defocus": _clean(res_b_ll),
        "dicB_ortho_stress": _clean(res_b_or),
        "stage2_clean": eval_stage2_split(m2, device, te_s2_x, te_s2_y, te_s2_t, 32.0, "round"),
        "stage2_lowlight": eval_stage2_split(m2, device, te_s2_ll, te_s2_y, te_s2_t, 32.0, "round"),
        "stage2_ortho": eval_stage2_split(m2, device, te_s2_or, te_s2_y, te_s2_t, 32.0, "round"),
    }

    # External OOD Blind Test
    if zood is not None:
        ox_a, oy_a, ot_a = zood["dica_x"], zood["dica_y"], zood["dica_tag"]
        ox_b, oy_b, ot_b = zood["dicb_x"], zood["dicb_y"], zood["dicb_tag"]
        ox_a_ll = apply_lowlight_defocus_stress(ox_a, seed=20260601)
        ox_b_ll = apply_lowlight_defocus_stress(ox_b, seed=20260602)
        ood_res: dict[str, Any] = {
            "dicA_clean": _clean(eval_stage1_split(mA, device, ox_a, oy_a, ot_a, s2f_a, "round")),
            "dicA_lowlight_defocus": _clean(eval_stage1_split(mA, device, ox_a_ll, oy_a, ot_a, s2f_a, "round")),
            "dicB_clean": _clean(eval_stage1_split(mB, device, ox_b, oy_b, ot_b, s2f_b, "round")),
            "dicB_lowlight_defocus": _clean(eval_stage1_split(mB, device, ox_b_ll, oy_b, ot_b, s2f_b, "round")),
        }
        if "s2_x" in zood and "s2_y" in zood and "s2_tag" in zood:
            ood_res["stage2_clean"] = eval_stage2_split(m2, device, zood["s2_x"], zood["s2_y"], zood["s2_tag"], 32.0, "round")
        report["benchmarks"]["external_ood"] = ood_res

    # Full-frame sliding-window tracking (in-domain + OOD, Day + LowLight)
    if ff_p.exists():
        ff = json.loads(ff_p.read_text(encoding="utf-8"))
        te_neg_all = ff.get("te_ff_neg_gen", []) + ff.get("te_ff_neg_domain", [])
        ff_bench: dict[str, Any] = {}
        if ff.get("te_ff_pos") and te_neg_all:
            ff_bench["te_day"] = eval_fullframe_tracking(
                mA, mB, m2, s2f_a, s2f_b, device, ff["te_ff_pos"], te_neg_all, ff_p, wr, "CLEAN_DAY", max_ff_imgs
            )
            ff_bench["te_lowlight"] = eval_fullframe_tracking(
                mA, mB, m2, s2f_a, s2f_b, device, ff["te_ff_pos"], te_neg_all, ff_p, wr, "LOWLIGHT_DEFOCUS", max_ff_imgs
            )
        if ff.get("ood_ff_pos") and ff.get("ood_ff_neg"):
            ff_bench["ood_day"] = eval_fullframe_tracking(
                mA, mB, m2, s2f_a, s2f_b, device, ff["ood_ff_pos"], ff["ood_ff_neg"], ff_p, wr, "CLEAN_DAY", max_ff_imgs
            )
            ff_bench["ood_lowlight"] = eval_fullframe_tracking(
                mA, mB, m2, s2f_a, s2f_b, device, ff["ood_ff_pos"], ff["ood_ff_neg"], ff_p, wr, "LOWLIGHT_DEFOCUS", max_ff_imgs
            )
        report["benchmarks"]["fullframe"] = ff_bench

    report["elapsed_s"] = round(time.time() - t0, 2)
    report["passed"] = len(report["errors"]) == 0
    return report


def _get(d: dict[str, Any], *keys: str) -> Any:
    cur: Any = d
    for k in keys:
        if not isinstance(cur, dict) or k not in cur:
            return None
        cur = cur[k]
    return cur


def build_comparison_markdown(subject: str, cand: dict[str, Any], base: dict[str, Any]) -> tuple[str, list[str]]:
    """Build apples-to-apples comparison table and identify any regressions vs baseline."""
    rows: list[tuple[str, Any, Any, str]] = [
        # (Metric, Baseline, Candidate, direction: "hi" | "lo" | "eq0")
        ("In-Domain dicA Clean AUC", _get(base, "benchmarks", "in_domain_te", "dicA_clean_round", "auc_all"), _get(cand, "benchmarks", "in_domain_te", "dicA_clean_round", "auc_all"), "hi"),
        ("In-Domain dicB Clean AUC", _get(base, "benchmarks", "in_domain_te", "dicB_clean_round", "auc_all"), _get(cand, "benchmarks", "in_domain_te", "dicB_clean_round", "auc_all"), "hi"),
        ("In-Domain dicA LowLight+Defocus AUC", _get(base, "benchmarks", "in_domain_te", "dicA_lowlight_defocus", "auc_all"), _get(cand, "benchmarks", "in_domain_te", "dicA_lowlight_defocus", "auc_all"), "hi"),
        ("In-Domain dicB LowLight+Defocus AUC", _get(base, "benchmarks", "in_domain_te", "dicB_lowlight_defocus", "auc_all"), _get(cand, "benchmarks", "in_domain_te", "dicB_lowlight_defocus", "auc_all"), "hi"),
        ("In-Domain dicA OrthoStress AUC", _get(base, "benchmarks", "in_domain_te", "dicA_ortho_stress", "auc_all"), _get(cand, "benchmarks", "in_domain_te", "dicA_ortho_stress", "auc_all"), "hi"),
        ("In-Domain dicB OrthoStress AUC", _get(base, "benchmarks", "in_domain_te", "dicB_ortho_stress", "auc_all"), _get(cand, "benchmarks", "in_domain_te", "dicB_ortho_stress", "auc_all"), "hi"),
        ("In-Domain dicA Keypoint MAE (px)", _get(base, "benchmarks", "in_domain_te", "dicA_clean_round", "mae_avg_px"), _get(cand, "benchmarks", "in_domain_te", "dicA_clean_round", "mae_avg_px"), "lo"),
        ("In-Domain dicB Keypoint MAE (px)", _get(base, "benchmarks", "in_domain_te", "dicB_clean_round", "mae_avg_px"), _get(cand, "benchmarks", "in_domain_te", "dicB_clean_round", "mae_avg_px"), "lo"),
        ("In-Domain dicA Bio AUC", _get(base, "benchmarks", "in_domain_te", "dicA_clean_round", "auc_bio"), _get(cand, "benchmarks", "in_domain_te", "dicA_clean_round", "auc_bio"), "hi"),
        ("In-Domain dicB Bio AUC", _get(base, "benchmarks", "in_domain_te", "dicB_clean_round", "auc_bio"), _get(cand, "benchmarks", "in_domain_te", "dicB_clean_round", "auc_bio"), "hi"),
        ("In-Domain Stage-2 OV9 Clean AUC", _get(base, "benchmarks", "in_domain_te", "stage2_clean", "auc_all"), _get(cand, "benchmarks", "in_domain_te", "stage2_clean", "auc_all"), "hi"),
        ("External OOD dicA Clean AUC", _get(base, "benchmarks", "external_ood", "dicA_clean", "auc_all"), _get(cand, "benchmarks", "external_ood", "dicA_clean", "auc_all"), "hi"),
        ("External OOD dicB Clean AUC", _get(base, "benchmarks", "external_ood", "dicB_clean", "auc_all"), _get(cand, "benchmarks", "external_ood", "dicB_clean", "auc_all"), "hi"),
        ("External OOD dicA LowLight AUC", _get(base, "benchmarks", "external_ood", "dicA_lowlight_defocus", "auc_all"), _get(cand, "benchmarks", "external_ood", "dicA_lowlight_defocus", "auc_all"), "hi"),
        ("External OOD dicB LowLight AUC", _get(base, "benchmarks", "external_ood", "dicB_lowlight_defocus", "auc_all"), _get(cand, "benchmarks", "external_ood", "dicB_lowlight_defocus", "auc_all"), "hi"),
        ("External OOD dicA Keypoint MAE (px)", _get(base, "benchmarks", "external_ood", "dicA_clean", "mae_avg_px"), _get(cand, "benchmarks", "external_ood", "dicA_clean", "mae_avg_px"), "lo"),
        ("External OOD dicB Keypoint MAE (px)", _get(base, "benchmarks", "external_ood", "dicB_clean", "mae_avg_px"), _get(cand, "benchmarks", "external_ood", "dicB_clean", "mae_avg_px"), "lo"),
        ("Full-Frame TE Day Frame AUC", _get(base, "benchmarks", "fullframe", "te_day", "frame_auc_dual"), _get(cand, "benchmarks", "fullframe", "te_day", "frame_auc_dual"), "hi"),
        ("Full-Frame TE Day Lock>=0.98", _get(base, "benchmarks", "fullframe", "te_day", "pos_lock_98_dual"), _get(cand, "benchmarks", "fullframe", "te_day", "pos_lock_98_dual"), "hi"),
        ("Full-Frame TE Day Neg FP>=0.98", _get(base, "benchmarks", "fullframe", "te_day", "neg_fp_98_dual"), _get(cand, "benchmarks", "fullframe", "te_day", "neg_fp_98_dual"), "lo"),
        ("Full-Frame TE LowLight Frame AUC", _get(base, "benchmarks", "fullframe", "te_lowlight", "frame_auc_dual"), _get(cand, "benchmarks", "fullframe", "te_lowlight", "frame_auc_dual"), "hi"),
        ("Full-Frame OOD Day Frame AUC", _get(base, "benchmarks", "fullframe", "ood_day", "frame_auc_dual"), _get(cand, "benchmarks", "fullframe", "ood_day", "frame_auc_dual"), "hi"),
        ("Full-Frame OOD Day Lock>=0.98", _get(base, "benchmarks", "fullframe", "ood_day", "pos_lock_98_dual"), _get(cand, "benchmarks", "fullframe", "ood_day", "pos_lock_98_dual"), "hi"),
        ("Full-Frame OOD Day Neg FP>=0.98", _get(base, "benchmarks", "fullframe", "ood_day", "neg_fp_98_dual"), _get(cand, "benchmarks", "fullframe", "ood_day", "neg_fp_98_dual"), "lo"),
        ("500 Dark-Dots Dual FP>=0.98", _get(base, "gates", "dark_dots_500", "dual_s2f_fp_98"), _get(cand, "gates", "dark_dots_500", "dual_s2f_fp_98"), "eq0"),
    ]

    lines = [
        f"# Head-to-Head Blind Benchmark: `{subject}` (`{cand['afm_name']}` vs `{base['afm_name']}`)",
        "",
        "| Metric | Baseline (xcsilent) | Candidate (v2) | Delta | Status |",
        "| --- | ---: | ---: | ---: | :---: |",
    ]
    regressions: list[str] = []
    for name, bval, cval, mode in rows:
        if bval is None or cval is None:
            continue
        delta = cval - bval
        if mode == "hi":
            ok = cval >= bval - 0.002
            status = "WIN" if cval > bval + 1e-6 else ("TIE" if ok else "LAG")
        elif mode == "lo":
            ok = cval <= bval + (0.15 if "MAE" in name else 0.005)
            status = "WIN" if cval < bval - 1e-6 else ("TIE" if ok else "LAG")
        else:
            ok = cval == 0.0
            status = "PASS" if ok else "FAIL"
        if not ok:
            regressions.append(f"{name}: baseline={bval} vs cand={cval} (delta={delta:+.4f})")
        lines.append(f"| {name} | {bval:.4f} | {cval:.4f} | {delta:+.4f} | {status} |")

    lines.append("")
    lines.append(f"- Candidate Hardware Gates Passed: `{cand['passed']}` (errors: `{cand['errors']}`)")
    lines.append(f"- Baseline Hardware Gates Passed: `{base['passed']}` (errors: `{base['errors']}`)")
    return "\n".join(lines) + "\n", regressions


def main() -> int:
    ap = argparse.ArgumentParser(description="Independent Phase 3 SA_AED2_SA07 Model & Baseline Comparison Gate")
    ap.add_argument("--afm", type=Path, required=True, help="Candidate .afm package to verify")
    ap.add_argument("--baseline-afm", type=Path, default=None, help="Optional baseline .afm (xcsilent) for apples-to-apples comparison")
    ap.add_argument("--subject", choices=dc.VALID_SUBJECTS, default=None)
    ap.add_argument("--dataset-dir", type=Path, default=None)
    ap.add_argument("--ood-dir", type=Path, default=None)
    ap.add_argument("--work-root", type=Path, default=None)
    ap.add_argument("--hardware-only", action="store_true", help="Run container + 65537-pt s2f + extreme int64 gate only (no dataset)")
    ap.add_argument("--max-ff-imgs", type=int, default=80)
    ap.add_argument("--json-out", type=Path, default=None)
    ap.add_argument("--md-out", type=Path, default=None)
    args = ap.parse_args()

    cand = verify_single_model(
        args.afm,
        subject=args.subject,
        dataset_dir=args.dataset_dir,
        ood_dir=args.ood_dir,
        work_root=args.work_root,
        hardware_only=args.hardware_only,
        max_ff_imgs=args.max_ff_imgs,
    )
    out_obj: dict[str, Any] = {"candidate": cand}
    overall_pass = bool(cand["passed"])

    if args.baseline_afm is not None and not args.hardware_only and args.subject is not None:
        base = verify_single_model(
            args.baseline_afm,
            subject=args.subject,
            dataset_dir=args.dataset_dir,
            ood_dir=args.ood_dir,
            work_root=args.work_root,
            hardware_only=False,
            max_ff_imgs=args.max_ff_imgs,
        )
        md, regressions = build_comparison_markdown(args.subject, cand, base)
        out_obj["baseline"] = base
        out_obj["regressions_vs_baseline"] = regressions
        if args.md_out:
            args.md_out.parent.mkdir(parents=True, exist_ok=True)
            args.md_out.write_text(md, encoding="utf-8")
        print(md)
        if regressions:
            print("REGRESSIONS VS BASELINE:")
            for r in regressions:
                print(f"  - {r}")
            overall_pass = False

    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(out_obj, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    status = "PASS" if overall_pass else "FAIL"
    print(f"[{status}] Phase 3 Model Gate: {args.afm.name} (elapsed={cand['elapsed_s']}s)")
    for e in cand["errors"]:
        print(f"  ERR: {e}")
    return 0 if overall_pass else 1


if __name__ == "__main__":
    raise SystemExit(main())
