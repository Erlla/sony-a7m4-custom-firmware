#!/usr/bin/env python3
"""Unified Bit-Exact int64 + Fast GPU Head-to-Head Benchmark Harness for SA_AED2_SA07 Models.

Evaluates ANY `.afm` package (including xcsilent's car_aed2_2026.afm / airplane_aed2_2026.afm
baselines and our newly trained v2 `.afm` models) or 4-file unpacked AED2 directory side-by-side
on IDENTICAL locked in-domain + external OOD blind test sets!

Reports & verifies:
  1. AFM1 v1 container + SA07 hardware invariants (PAD4/PAD8/bias/FC zeros, ID_k, clamps/shifts/footer)
  2. Dual 580 B `s2f` 65,537-point Q16 ARM `0x265CB8` monotonic non-decreasing check (0 OOB)
  3. Locked in-domain blind test (dicA & dicB): clean AUC (round/trunc), low-light/defocus stress AUC,
     orthogonal physical camera stress AUC, keypoint MAE (px), symmetry ratio, lr_order_ok,
     half-occlusion L/R selectivity, cross-class bio rejection (tag=4), domain distractor rejection (tag=6)
  4. External OOD blind test (dicA & dicB & Stage-2): clean, night/defocus, ortho, MAE, bio rejection
  5. OV9 Q7 Stage-2 evaluation (clean/trunc/night/ortho AUC, Q7 medians, FB dx/dy correlation)
  6. 500 dark-double-dot adversarial gate (s2f >= 0.98 MUST be 0.0% = 0/500!) + optional adv_domain
  7. Full-frame dual-dict sliding-window tracking simulation (day / domain / night_unlit / night_lights + OOD)
  8. 5-suite pure `int64` bit-exact verification: 0 int32 overflows & 0.000000% clamp saturation!
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

os.environ.setdefault("NO_ALBUMENTATIONS_UPDATE", "1")

import cv2
import numpy as np
import torch
import torch.nn.functional as F
from sklearn.metrics import roc_auc_score

torch.backends.cuda.matmul.allow_tf32 = False
torch.backends.cudnn.allow_tf32 = False

V2_DIR = Path(__file__).resolve().parent
PROJECT_ROOT = V2_DIR.parent
UPSTREAM_SA07 = PROJECT_ROOT / "upstream" / "src" / "sa07_af"
UPSTREAM_AF_PLUGIN = PROJECT_ROOT / "upstream" / "src" / "af_plugin"
for _p in (UPSTREAM_AF_PLUGIN, UPSTREAM_SA07, PROJECT_ROOT, V2_DIR):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

from paths import AF_WORK_ROOT, OFFICIAL_SABIN_DIR  # noqa: E402
from sa07.aed2_stage1 import (  # noqa: E402
    TrueSA07Aed2Stage1,
    eval_s2f_exact,
    run_int64_aed2_stage1,
)
from sa07.codec import (  # noqa: E402
    AED2_DIC1_SIZE,
    AED2_DIC2_SIZE,
    STAGE2_BASE_OFFSETS,
    unpack_stage2,
)
from sa07.stress import apply_orthogonal_camera_stress  # noqa: E402
from train.sa07_stage2_2026 import TrueSA07Stage2  # noqa: E402
import pack_afm  # noqa: E402

from aug_and_losses import (  # noqa: E402
    apply_night_defocus_stress,
    imread_gray_unicode,
    make_extreme_inputs_64_canonical,
    make_extreme_inputs_64_v2,
    make_extreme_inputs_9_v2,
)
from dataset_contract import (  # noqa: E402
    VALID_SUBJECTS,
    resolve_manifest_path,
    resolve_subject_dirs,
)


# ---------------------------------------------------------------------------
# Payload Loading (AFM1 v1 or Unpacked 4-File Dir)
# ---------------------------------------------------------------------------
def load_aed2_payloads(
    model_path: Path,
    official_sabin_dir: Path = OFFICIAL_SABIN_DIR,
    check_invariants: bool = True,
    strict_filename: bool = False,
) -> Tuple[bytes, bytes, bytes, bytes, dict]:
    """Load `(dic1, dic2, dica_s2f, dicb_s2f, meta)` from an `.afm` file or unpacked directory."""
    p = Path(model_path)
    meta: Dict[str, object] = {
        "source_path": str(p),
        "is_afm": p.is_file() and p.suffix.lower() == ".afm",
        "invariants_passed": False,
        "invariants_error": None,
    }
    if p.is_dir():
        d1 = (p / "aed2_dic1.bin").read_bytes()
        d2 = (p / "aed2_dic2.bin").read_bytes()
        sa = (p / "aed2_dica_s2f.bin").read_bytes()
        sb = (p / "aed2_dicb_s2f.bin").read_bytes()
        if check_invariants:
            try:
                pack_afm.verify_sa07_invariants(
                    pack_afm.SLOT_AED2,
                    {
                        pack_afm.TARGET_AED2_DIC1: d1,
                        pack_afm.TARGET_AED2_DIC2: d2,
                        pack_afm.TARGET_AED2_DICA_S2F: sa,
                        pack_afm.TARGET_AED2_DICB_S2F: sb,
                    },
                    official_sabin_dir=official_sabin_dir,
                )
                meta["invariants_passed"] = True
            except Exception as exc:
                meta["invariants_error"] = str(exc)
        else:
            meta["invariants_passed"] = True
        return d1, d2, sa, sb, meta

    raw = p.read_bytes()
    meta["file_size"] = len(raw)
    meta["sha256"] = hashlib.sha256(raw).hexdigest()
    if strict_filename:
        pack_afm.validate_sd_filename(p)
    try:
        pkg = pack_afm.unpack_and_verify_afm(
            raw, official_sabin_dir=official_sabin_dir, check_invariants=check_invariants
        )
        meta["invariants_passed"] = True
    except Exception as exc:
        meta["invariants_error"] = str(exc)
        pkg = pack_afm.unpack_and_verify_afm(
            raw, official_sabin_dir=official_sabin_dir, check_invariants=False
        )
    if pkg.host_slot != pack_afm.SLOT_AED2:
        raise ValueError(f"{p.name}: expected AED2 slot (4), got slot {pkg.host_slot}")
    sec_map = {s.target_id: s.payload for s in pkg.sections}
    meta["default_name"] = pkg.default_name
    meta["badge"] = pkg.badge
    meta["flags"] = pkg.flags
    meta["subject_class"] = pkg.subject_class
    meta["i18n_count"] = len(pkg.i18n_entries)
    return (
        sec_map[pack_afm.TARGET_AED2_DIC1],
        sec_map[pack_afm.TARGET_AED2_DIC2],
        sec_map[pack_afm.TARGET_AED2_DICA_S2F],
        sec_map[pack_afm.TARGET_AED2_DICB_S2F],
        meta,
    )


# ---------------------------------------------------------------------------
# Exact 65,537-Point Q16 s2f Monotonicity Gate
# ---------------------------------------------------------------------------
def verify_s2f_65537(s2f_bytes: bytes) -> dict:
    """Verify exact ARM `ddl_minna_keypoint_evalS2fTable (0x265CB8)` across all 65,537 Q16 points."""
    grid = np.arange(65537, dtype=np.float32) / np.float32(65536.0)
    conf, q16 = eval_s2f_exact(grid, s2f_bytes)
    q_min, q_max = int(q16.min()), int(q16.max())
    diffs = np.diff(q16)
    min_diff = int(diffs.min())
    oob_cnt = int(np.sum((q16 < 0) | (q16 > 65536)))
    inv_cnt = int(np.sum(diffs < -1))

    # Find exact raw thresholds crossing conf >= 0.60 and conf >= 0.98
    idx_60 = np.where(conf >= 0.60)[0]
    idx_98 = np.where(conf >= 0.98)[0]
    th_60 = round(float(grid[idx_60[0]]), 5) if len(idx_60) else 1.0
    th_98 = round(float(grid[idx_98[0]]), 5) if len(idx_98) else 1.0
    return {
        "passed": (oob_cnt == 0 and inv_cnt == 0 and q_min >= 0 and q_max <= 65536),
        "q16_min": q_min,
        "q16_max": q_max,
        "oob_count": oob_cnt,
        "non_monotonic_count": inv_cnt,
        "min_step_diff": min_diff,
        "raw_th_at_s2f_60": th_60,
        "raw_th_at_s2f_98": th_98,
    }


# ---------------------------------------------------------------------------
# Pure int64 Verification Primitives (Stage-1 & Stage-2 OV9)
# ---------------------------------------------------------------------------
def check_int64_stage1(
    dic1: bytes,
    dic2: bytes,
    eval_x: np.ndarray,
    slot: str,
    chunk: int = 256,
    n_auc_prefix: int = 0,
    auc_y: Optional[np.ndarray] = None,
) -> dict:
    """Bit-exact pure int64 Stage-1 execution tracking EVERY layer for overflow & saturation."""
    worst_sat: Dict[str, float] = {}
    worst_margin: Dict[str, float] = {}
    ovf_layers: List[str] = []
    fp_prefix: List[np.ndarray] = []

    for i in range(0, len(eval_x), chunk):
        pr, st = run_int64_aed2_stage1(dic1, dic2, eval_x[i : i + chunk], slot=slot)
        if n_auc_prefix > 0 and i < n_auc_prefix:
            take = min(chunk, n_auc_prefix - i)
            fp_prefix.append(pr["face_prob"][:take])
        for lname, info in st.items():
            if info["sat_rate"] > 0.0:
                worst_sat[lname] = max(worst_sat.get(lname, 0.0), info["sat_rate"])
            if info["int32_overflow"] and lname not in ovf_layers:
                ovf_layers.append(lname)
            bound = max(1.0, float(min(abs(info["cl_lo"]), abs(info["cl_hi"]))))
            peak = max(abs(info["out_min"]), abs(info["out_max"])) / bound
            worst_margin[lname] = max(worst_margin.get(lname, 0.0), peak)

    int64_auc = None
    if n_auc_prefix > 0 and auc_y is not None and fp_prefix:
        fp_all = np.concatenate(fp_prefix, 0)
        is_pos = (auc_y[: len(fp_all), 0] > 0.5).astype(int)
        if 0 < int(is_pos.sum()) < len(is_pos):
            int64_auc = round(float(roc_auc_score(is_pos, fp_all)), 4)

    top_margin_layer = max(worst_margin.items(), key=lambda kv: kv[1]) if worst_margin else ("none", 0.0)
    max_sat = max(worst_sat.values()) if worst_sat else 0.0
    return {
        "n_samples_checked": int(len(eval_x)),
        "int32_overflow_count": int(len(ovf_layers)),
        "int32_overflow_layers": ovf_layers,
        "max_sat_rate": round(max_sat, 8),
        "nonzero_sat_layers": {k: round(v, 6) for k, v in worst_sat.items()},
        "peak_margin_layer": top_margin_layer[0],
        "peak_margin_ratio": round(float(top_margin_layer[1]), 4),
        "zero_sat_pass": (len(worst_sat) == 0 and len(ovf_layers) == 0),
        "int64_clean_auc": int64_auc,
    }


def check_int64_stage2(
    dic2: bytes,
    x9_u8: np.ndarray,
    scales: Sequence[int] = (16, 24, 32, 48),
    base_off: int = STAGE2_BASE_OFFSETS["aed2_dic2.bin"],
) -> dict:
    """Bit-exact pure int64 OV9 Stage-2 verification (incl. pre-LeakyReLU int16 check) across scales."""
    t_raw, _, _ = unpack_stage2(dic2, base_off)
    t = {k: v.astype(np.int64) for k, v in t_raw.items()}
    tmp = TrueSA07Stage2(dic2, base_off, id_div_sc=True)
    specs = tmp.specs

    def rsh(x: np.ndarray, sh: int) -> np.ndarray:
        return (x + (1 << (sh - 1))) >> sh if sh > 0 else x

    worst_sat: Dict[str, float] = {}
    ovf_layers: List[str] = []

    for sc in scales:
        def rec(nm: str, y: np.ndarray, lo: int, hi: int, amin: int, amax: int) -> np.ndarray:
            tag = f"sc{sc}_{nm}"
            if amin < -(1 << 31) or amax >= (1 << 31):
                if tag not in ovf_layers:
                    ovf_layers.append(tag)
            sat = float(np.mean((y <= lo) | (y >= hi)))
            if sat > 0.0:
                worst_sat[tag] = max(worst_sat.get(tag, 0.0), sat)
            return np.clip(y, lo, hi)

        def conv_s2(nm: str, x: np.ndarray, wk: str, bk: str, pad: int = 0) -> np.ndarray:
            bsh, osh, chi, clo = specs[nm]
            w = t[wk].reshape(-1, x.shape[1], 3, 4)[:, :, :, :3]
            b = t[bk][: w.shape[0]]
            yc = F.conv2d(
                torch.from_numpy(x.astype(np.float64)),
                torch.from_numpy(w.astype(np.float64)),
                None, stride=1, padding=pad,
            ).numpy().astype(np.int64)
            acc = yc + (b[None, :, None, None] << int(bsh))
            y0 = rec(f"{nm}_pre", rsh(acc, int(osh)), -32768, 32767, int(acc.min()), int(acc.max()))
            y_neg = (y0 * 41943 + (1 << 21)) >> 22
            y = np.where(y0 >= 0, y0, y_neg)
            return rec(nm, y, int(clo), int(chi), int(acc.min()), int(acc.max()))

        for i in range(0, len(x9_u8), 512):
            sub = x9_u8[i : i + 512]
            x = (sub.astype(np.int64) * int(sc))[:, None, :, :]
            x0 = conv_s2("L0", x, "L0_w", "L0_b", pad=0)
            x1 = conv_s2("L1", x0, "L1_w", "L1_b", pad=0)
            x2 = conv_s2("L2", x1, "L2_w", "L2_b", pad=1)
            x3 = conv_s2("L3", x2, "L3_w", "L3_b", pad=1)
            x1s = rec("L1_sc", rsh(x1, int(tmp.sc_sh)), int(tmp.sc_lo), int(tmp.sc_hi), int(x1.min()), int(x1.max()))
            xid_raw = x[:, :, 2:-2, 2:-2]
            xid = rec("ID_sc", rsh(xid_raw, int(tmp.sc_sh)), int(tmp.sc_lo), int(tmp.sc_hi), int(xid_raw.min()), int(xid_raw.max()))
            x4 = conv_s2("L4", np.concatenate([x3, x1s, xid], axis=1), "L4_w", "L4_b", pad=0)
            flat = x4.reshape(x4.shape[0], 648)
            for nm, wk, bk, out_dim in (("FA", "FA_w", "FA_b", 1), ("FB", "FB_w", "FB_b", 2)):
                bsh, osh, chi, clo = specs[nm]
                w = t[wk].reshape(out_dim, 648)
                b = t[bk][:out_dim]
                acc = flat @ w.T + (b[None, :] << int(bsh))
                rec(nm, rsh(acc, int(osh)), int(clo), int(chi), int(acc.min()), int(acc.max()))

    max_sat = max(worst_sat.values()) if worst_sat else 0.0
    return {
        "n_samples_per_scale": int(len(x9_u8)),
        "scales": list(scales),
        "int32_overflow_count": int(len(ovf_layers)),
        "int32_overflow_layers": ovf_layers,
        "max_sat_rate": round(max_sat, 8),
        "nonzero_sat_layers": {k: round(v, 6) for k, v in worst_sat.items()},
        "zero_sat_pass": (len(worst_sat) == 0 and len(ovf_layers) == 0),
    }


# ---------------------------------------------------------------------------
# Fast GPU Evaluation Primitives (Stage-1, Stage-2, Dark-Dots, Full-Frame)
# ---------------------------------------------------------------------------
def eval_stage1_gpu(
    model: TrueSA07Aed2Stage1,
    device: torch.device,
    x_u8: np.ndarray,
    y_arr: np.ndarray,
    tags: np.ndarray,
    s2f_bytes: Optional[bytes] = None,
    shift_mode: str = "round",
    batch_sz: int = 512,
) -> dict:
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
    eyes = np.concatenate(ey_l, 0)  # [elx, ely, erx, ery]
    nose = np.concatenate(no_l, 0)

    is_pos = y_arr[:, 0] > 0.5
    is_peak = is_pos & (y_arr[:, 1] > 0.5)
    is_neg = ~is_pos

    def _auc(mask_n: np.ndarray, scores: np.ndarray) -> Optional[float]:
        if int(mask_n.sum()) == 0 or int(is_pos.sum()) == 0:
            return None
        yy = np.concatenate([np.ones(int(is_pos.sum())), np.zeros(int(mask_n.sum()))])
        ss = np.concatenate([scores[is_pos], scores[mask_n]])
        return round(float(roc_auc_score(yy, ss)), 4)

    gt_k = y_arr[is_pos, 2:8]
    mae_el = float(np.mean(np.hypot(eyes[is_pos, 0] - gt_k[:, 0], eyes[is_pos, 1] - gt_k[:, 1])) * 64.0)
    mae_er = float(np.mean(np.hypot(eyes[is_pos, 2] - gt_k[:, 2], eyes[is_pos, 3] - gt_k[:, 3])) * 64.0)
    mae_n = float(np.mean(np.hypot(nose[is_pos, 0] - gt_k[:, 4], nose[is_pos, 1] - gt_k[:, 5])) * 64.0)
    mae_avg = (mae_el + mae_er + mae_n) / 3.0

    lr_order_ok = float(np.mean(eyes[is_pos, 0] < eyes[is_pos, 2])) if is_pos.any() else 0.0
    dl = np.hypot(eyes[is_pos, 0] - nose[is_pos, 0], eyes[is_pos, 1] - nose[is_pos, 1])
    dr = np.hypot(eyes[is_pos, 2] - nose[is_pos, 0], eyes[is_pos, 3] - nose[is_pos, 1])
    sym = float(np.mean(np.minimum(dl, dr) / np.maximum(np.maximum(dl, dr), 1e-4)))
    eye_min_pos = np.minimum(lp[is_peak], rp[is_peak]) if is_peak.any() else np.minimum(lp[is_pos], rp[is_pos])
    eye_max_all_pos = np.maximum(lp[is_pos], rp[is_pos])

    res: Dict[str, object] = {
        "n_pos": int(is_pos.sum()),
        "n_neg": int(is_neg.sum()),
        "auc_all": _auc(is_neg, fp),
        "auc_same_bg": _auc(tags == 1, fp),
        "auc_misaligned": _auc(tags == 2, fp),
        "auc_pure_neg": _auc(tags == 3, fp),
        "auc_bio": _auc(tags == 4, fp),
        "auc_domain": _auc(tags == 6, fp),
        "auc_eye_l": _auc(is_neg, lp),
        "auc_eye_r": _auc(is_neg, rp),
        "raw_peak_pass_90": round(float(np.mean(fp[is_peak] >= 0.90)), 4) if is_peak.any() else 0.0,
        "raw_neg_fp_90": round(float(np.mean(fp[is_neg] >= 0.90)), 5),
        "peak_eye_pass_80": round(float(np.mean(eye_min_pos >= 0.80)), 4),
        "all_pos_eye_max_80": round(float(np.mean(eye_max_all_pos >= 0.80)), 4),
        "pos_mean_f": round(float(fp[is_pos].mean()), 4),
        "neg_mean_f": round(float(fp[is_neg].mean()), 4),
        "bio_mean_f": round(float(fp[tags == 4].mean()), 4) if (tags == 4).any() else None,
        "domain_mean_f": round(float(fp[tags == 6].mean()), 4) if (tags == 6).any() else None,
        "mae_avg_px": round(mae_avg, 2),
        "mae_el_px": round(mae_el, 2),
        "mae_er_px": round(mae_er, 2),
        "mae_nose_px": round(mae_n, 2),
        "lr_order_ok": round(lr_order_ok, 4),
        "sym_ratio": round(sym, 4),
    }
    if s2f_bytes is not None:
        conf, _ = eval_s2f_exact(fp, s2f_bytes)
        res["s2f_peak_pass_98"] = round(float(np.mean(conf[is_peak] >= 0.98)), 4) if is_peak.any() else 0.0
        res["s2f_peak_pass_60"] = round(float(np.mean(conf[is_peak] >= 0.60)), 4) if is_peak.any() else 0.0
        res["s2f_pos_pass_98"] = round(float(np.mean(conf[is_pos] >= 0.98)), 4)
        res["s2f_neg_fp_98"] = round(float(np.mean(conf[is_neg] >= 0.98)), 5)
        res["s2f_bio_fp_98"] = round(float(np.mean(conf[tags == 4] >= 0.98)), 5) if (tags == 4).any() else None
        res["s2f_domain_fp_98"] = round(float(np.mean(conf[tags == 6] >= 0.98)), 5) if (tags == 6).any() else None
    return res


def eval_half_occlusion_lr(model: TrueSA07Aed2Stage1, device: torch.device, pos_x_u8: np.ndarray) -> dict:
    sub = pos_x_u8[:250]
    if len(sub) == 0:
        return {"occ_left_r_gt_l": 0.0, "occ_right_l_gt_r": 0.0}
    occ_l = sub.copy(); occ_l[:, :, :30] = 128
    occ_r = sub.copy(); occ_r[:, :, 34:] = 128
    model.eval()
    with torch.no_grad():
        ol = model(torch.from_numpy(occ_l[:, None].astype(np.float32)).to(device))
        or_ = model(torch.from_numpy(occ_r[:, None].astype(np.float32)).to(device))
        sel_l = float(torch.mean((ol["r_prob"] > ol["l_prob"]).float()).item())
        sel_r = float(torch.mean((or_["l_prob"] > or_["r_prob"]).float()).item())
    return {"occ_left_r_gt_l": round(sel_l, 4), "occ_right_l_gt_r": round(sel_r, 4)}


def eval_dark_dots_dual(
    mA: TrueSA07Aed2Stage1,
    mB: TrueSA07Aed2Stage1,
    s2f_a: bytes,
    s2f_b: bytes,
    device: torch.device,
    imgs_u8: np.ndarray,
) -> dict:
    mA.eval(); mB.eval()
    scA_l, scB_l = [], []
    with torch.no_grad():
        for i in range(0, len(imgs_u8), 256):
            xb = torch.from_numpy(imgs_u8[i : i + 256, None].astype(np.float32)).to(device)
            scA_l.append(mA(xb)["face_prob"].cpu().numpy())
            scB_l.append(mB(xb)["face_prob"].cpu().numpy())
    scA = np.concatenate(scA_l, 0)
    scB = np.concatenate(scB_l, 0)
    cA, _ = eval_s2f_exact(scA, s2f_a)
    cB, _ = eval_s2f_exact(scB, s2f_b)
    cU = np.maximum(cA, cB)
    n = int(len(imgs_u8))
    cnt_a = int(np.sum(cA >= 0.98))
    cnt_b = int(np.sum(cB >= 0.98))
    cnt_u = int(np.sum(cU >= 0.98))
    return {
        "n": n,
        "dicA_raw_mean": round(float(scA.mean()), 4),
        "dicA_raw_max": round(float(scA.max()), 4),
        "dicA_s2f_fp98_count": cnt_a,
        "dicA_s2f_fp98_rate": round(cnt_a / max(1, n), 6),
        "dicA_s2f_fp60_rate": round(float(np.mean(cA >= 0.60)), 4),
        "dicB_raw_mean": round(float(scB.mean()), 4),
        "dicB_raw_max": round(float(scB.max()), 4),
        "dicB_s2f_fp98_count": cnt_b,
        "dicB_s2f_fp98_rate": round(cnt_b / max(1, n), 6),
        "dicB_s2f_fp60_rate": round(float(np.mean(cB >= 0.60)), 4),
        "dual_union_fp98_count": cnt_u,
        "dual_union_fp98_rate": round(cnt_u / max(1, n), 6),
        "zero_false_lock_pass": (cnt_u == 0),
    }


def resize_24_to_9_batch(arr24: np.ndarray) -> np.ndarray:
    return np.stack([cv2.resize(im, (9, 9), interpolation=cv2.INTER_AREA) for im in arr24])


def eval_stage2_gpu(
    model: TrueSA07Stage2,
    device: torch.device,
    x24: np.ndarray,
    y_arr: np.ndarray,
    tags: np.ndarray,
    sc: float = 32.0,
    rmode: str = "round",
) -> dict:
    model.eval()
    x9 = resize_24_to_9_batch(x24).astype(np.float32) * sc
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

    def _auc(m_n: np.ndarray) -> Optional[float]:
        if int(m_n.sum()) == 0 or int(is_p.sum()) == 0:
            return None
        yy = np.concatenate([np.ones(int(is_p.sum())), np.zeros(int(m_n.sum()))])
        return round(float(roc_auc_score(yy, np.concatenate([fa[is_p], fa[m_n]]))), 4)

    rx = float(np.corrcoef(fb[is_p, 0], y_arr[is_p, 1])[0, 1]) if (is_p.sum() > 2 and fb[is_p, 0].std() > 1e-4) else 0.0
    ry = float(np.corrcoef(fb[is_p, 1], y_arr[is_p, 2])[0, 1]) if (is_p.sum() > 2 and fb[is_p, 1].std() > 1e-4) else 0.0
    chi_a, clo_a = model.specs["FA"][2], model.specs["FA"][3]
    sat_fa = float(np.mean((fa >= chi_a) | (fa <= clo_a)))

    return {
        "fa_q_out": int(model.fa_q_out),
        "auc_all": _auc(is_n),
        "auc_bg": _auc(tags == 1),
        "auc_shifted": _auc(tags == 2),
        "auc_bio": _auc(tags == 3),
        "auc_domain": _auc(tags == 4),
        "pos_median": round(float(np.median(fa[is_p])), 1),
        "neg_median": round(float(np.median(fa[is_n])), 1),
        "pos_gt0_rate": round(float(np.mean(fa[is_p] > 0.0)), 4),
        "neg_gt0_rate": round(float(np.mean(fa[is_n] > 0.0)), 4),
        "fb_corr_dx": round(rx, 4),
        "fb_corr_dy": round(ry, 4),
        "fa_sat_rate": round(sat_fa, 6),
    }


# ---------------------------------------------------------------------------
# Full-Frame Multi-Scale Dual-Dict Sliding-Window Simulation
# ---------------------------------------------------------------------------
def _box_iou_xywh(a: Tuple[float, float, float, float], b: Sequence[float]) -> float:
    ax1, ay1, aw, ah = a
    bx1, by1, bw, bh = float(b[0]), float(b[1]), float(b[2]), float(b[3])
    ix1, iy1 = max(ax1, bx1), max(ay1, by1)
    ix2, iy2 = min(ax1 + aw, bx1 + bw), min(ay1 + ah, by1 + bh)
    inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
    if inter <= 0.0:
        return 0.0
    return inter / max(aw * ah + bw * bh - inter, 1e-6)


def add_synthetic_streetlights_frame(gray: np.ndarray, rng: np.random.Generator) -> np.ndarray:
    H, W = gray.shape
    g = cv2.GaussianBlur(gray.astype(np.float32), (5, 5), sigmaX=1.3)
    g = ((g / 255.0) ** 1.65) * 255.0 * 0.34 + rng.normal(0.0, 6.0, (H, W)).astype(np.float32)
    g = np.clip(np.round(g), 0, 255).astype(np.uint8)
    for _ in range(3):
        cx = int(rng.integers(max(24, W // 8), max(25, W - W // 8)))
        cy = int(rng.integers(max(24, H // 8), max(25, H - H // 8)))
        dx = int(rng.integers(10, max(12, min(W, H) // 10)))
        rad = int(rng.integers(3, 7))
        cv2.circle(g, (max(0, cx - dx), cy), rad, 248, -1)
        cv2.circle(g, (min(W - 1, cx + dx), cy), rad, 248, -1)
    return cv2.GaussianBlur(g, (5, 5), 1.4)


def sim_full_frame_dual(
    mA: TrueSA07Aed2Stage1,
    mB: TrueSA07Aed2Stage1,
    m2: TrueSA07Stage2,
    s2f_a: bytes,
    s2f_b: bytes,
    device: torch.device,
    pos_entries: List[dict],
    neg_entries: List[dict],
    manifest_path: Path,
    scenario: str = "CLEAN_DAY",
    max_imgs: int = 80,
    work_root: Optional[Path] = None,
) -> dict:
    """Sliding-window dual-dict + OV9 full-frame simulation matching CPAPP-B thresholds."""
    mA.eval(); mB.eval(); m2.eval()
    rng = np.random.default_rng(20270707 if "NIGHT" in scenario else 20270701)

    def scan_image(gray: np.ndarray) -> Tuple[float, float, float, Optional[Tuple[int, int, int]], float, str, float]:
        H, W = gray.shape
        min_d = min(H, W)
        win_sizes = sorted(set(int(round(min_d * r)) for r in (0.16, 0.22, 0.30, 0.40, 0.54, 0.72, 0.94) if int(round(min_d * r)) >= 36))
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
        best_cA = -1.0; best_cB = -1.0; best_c = -1.0
        best_i = 0; best_eyes = None; best_src = "dicA"; best_eye_max = 0.0
        with torch.no_grad():
            for i in range(0, len(arr), 512):
                xb = torch.from_numpy(arr[i : i + 512, None].astype(np.float32)).to(device)
                oA = mA(xb)
                oB = mB(xb)
                cA, _ = eval_s2f_exact(oA["face_prob"].cpu().numpy(), s2f_a)
                cB, _ = eval_s2f_exact(oB["face_prob"].cpu().numpy(), s2f_b)
                kA = int(np.argmax(cA))
                kB = int(np.argmax(cB))
                if cA[kA] > best_cA:
                    best_cA = float(cA[kA])
                if cB[kB] > best_cB:
                    best_cB = float(cB[kB])
                if cA[kA] >= cB[kB] and cA[kA] > best_c:
                    best_c = float(cA[kA]); best_i = i + kA; best_src = "dicA"
                    best_eyes = oA["eyes"][kA].cpu().numpy()
                    best_eye_max = float(max(oA["l_prob"][kA].item(), oA["r_prob"][kA].item()))
                elif cB[kB] > best_c:
                    best_c = float(cB[kB]); best_i = i + kB; best_src = "dicB"
                    best_eyes = oB["eyes"][kB].cpu().numpy()
                    best_eye_max = float(max(oB["l_prob"][kB].item(), oB["r_prob"][kB].item()))
        x0, y0, ws = boxes[best_i]
        s2_scores = []
        if best_eyes is not None:
            ps = max(12, int(round(ws * 0.28)))
            for ex_n, ey_n in ((best_eyes[0], best_eyes[1]), (best_eyes[2], best_eyes[3])):
                px = int(round(x0 + ex_n * ws))
                py = int(round(y0 + ey_n * ws))
                x_a, y_a = max(0, px - ps // 2), max(0, py - ps // 2)
                x_b, y_b = min(W, x_a + ps), min(H, y_a + ps)
                patch = gray[y_a:y_b, x_a:x_b]
                if patch.size >= 16:
                    p9 = cv2.resize(patch, (9, 9), interpolation=cv2.INTER_AREA).astype(np.float32) * 32.0
                    with torch.no_grad():
                        fa, _ = m2(torch.from_numpy(p9[None, None]).to(device))
                    s2_scores.append(float(fa.item()))
        s2_best = max(s2_scores) if s2_scores else -9999.0
        return best_c, best_cA, best_cB, (x0, y0, ws), s2_best, best_src, best_eye_max

    pos_c, pos_cA, pos_cB, pos_hit, pos_s2, pos_eye = [], [], [], [], [], []
    src_counts = {"dicA": 0, "dicB": 0}
    for ent in pos_entries[:max_imgs]:
        rp = resolve_manifest_path(ent["path"], manifest_path, work_root)
        g = imread_gray_unicode(rp)
        if g is None or min(g.shape) < 64:
            continue
        if "NIGHT" in scenario:
            g = cv2.GaussianBlur(g.astype(np.float32), (5, 5), sigmaX=1.3)
            g = np.clip(np.round(((g / 255.0) ** 1.65) * 255.0 * 0.36 + rng.normal(0, 6.0, g.shape)), 0, 255).astype(np.uint8)
        c, cA, cB, bx, s2b, src, emax = scan_image(g)
        pos_c.append(c); pos_cA.append(cA); pos_cB.append(cB); pos_eye.append(emax)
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
        rp = resolve_manifest_path(ent["path"], manifest_path, work_root)
        g = imread_gray_unicode(rp)
        if g is None or min(g.shape) < 64:
            continue
        if scenario == "NIGHT_UNLIT":
            g = cv2.GaussianBlur(g.astype(np.float32), (5, 5), sigmaX=1.3)
            g = np.clip(np.round(((g / 255.0) ** 1.65) * 255.0 * 0.36 + rng.normal(0, 6.0, g.shape)), 0, 255).astype(np.uint8)
        elif scenario == "NIGHT_STREETLIGHTS":
            g = add_synthetic_streetlights_frame(g, rng)
        c, _, _, _, s2b, _, _ = scan_image(g)
        neg_c.append(c)
        neg_c_s2.append(c if s2b > 0.0 else 0.0)

    if not pos_c or not neg_c:
        return {"scenario": scenario, "n_pos": len(pos_c), "n_neg": len(neg_c), "skipped": True}

    pos_ca = np.array(pos_c)
    pos_ea = np.array(pos_eye)
    lk = pos_ca >= 0.98
    trk = pos_ca >= 0.60
    return {
        "scenario": scenario,
        "n_pos": len(pos_c),
        "n_neg": len(neg_c),
        "frame_auc_dual": round(float(roc_auc_score([1] * len(pos_c) + [0] * len(neg_c), pos_c + neg_c)), 4),
        "pos_lock_98_dual": round(float(np.mean(lk)), 4),
        "pos_lock_98_dicA": round(float(np.mean(np.array(pos_cA) >= 0.98)), 4),
        "pos_lock_98_dicB": round(float(np.mean(np.array(pos_cB) >= 0.98)), 4),
        "pos_track_60_dual": round(float(np.mean(trk)), 4),
        "eye80_when_locked": round(float(np.mean(pos_ea[lk] >= 0.80)), 4) if lk.any() else 0.0,
        "eye80_when_tracking": round(float(np.mean(pos_ea[trk] >= 0.80)), 4) if trk.any() else 0.0,
        "neg_fp_98_dual": round(float(np.mean(np.array(neg_c) >= 0.98)), 4),
        "neg_fp_98_with_s2": round(float(np.mean(np.array(neg_c_s2) >= 0.98)), 4),
        "pos_top1_on_target": round(float(np.mean(pos_hit)), 4) if pos_hit else 0.0,
        "pos_s2_confirm_gt0": round(float(np.mean(pos_s2)), 4),
        "winner_split": src_counts,
    }


# ---------------------------------------------------------------------------
# Full Single-Model Evaluation & Side-by-Side Comparison
# ---------------------------------------------------------------------------
def load_eval_bundle(
    subject: str,
    dataset_dir: Optional[Path] = None,
    ood_dir: Optional[Path] = None,
    work_root: Optional[Path] = None,
) -> dict:
    """Preload deterministic evaluation tensors ONCE so all compared models run on identical arrays."""
    sdir, odir = resolve_subject_dirs(subject, work_root=work_root, dataset_dir=dataset_dir, ood_dir=ood_dir)
    wr = work_root or AF_WORK_ROOT
    manifest_p = sdir / "dataset_manifest.json"
    if manifest_p.exists():
        m = json.loads(manifest_p.read_text(encoding="utf-8"))
        dica_p = resolve_manifest_path(m["dica_npz"], manifest_p, wr)
        dicb_p = resolve_manifest_path(m["dicb_npz"], manifest_p, wr)
        s2_p = resolve_manifest_path(m["s2_npz"], manifest_p, wr)
        dd_p = resolve_manifest_path(m["dark_dots_npz"], manifest_p, wr)
        ood_p = resolve_manifest_path(m["ood_npz"], manifest_p, wr) if m.get("ood_npz") else (odir / f"aed2_{subject}_ood_v2.npz")
        ff_p = resolve_manifest_path(m["fullframe_manifest"], manifest_p, wr)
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
    zd = np.load(dd_p, allow_pickle=False)

    bundle = {
        "subject": subject,
        "work_root": wr,
        "te_a": (za["te_x"], za["te_y"], za["te_tag"]),
        "te_b": (zb["te_x"], zb["te_y"], zb["te_tag"]),
        "te_a_night": apply_night_defocus_stress(za["te_x"], seed=20270501),
        "te_b_night": apply_night_defocus_stress(zb["te_x"], seed=20270502),
        "te_a_ortho": apply_orthogonal_camera_stress(za["te_x"], seed=20270420, allow_affine=False),
        "te_b_ortho": apply_orthogonal_camera_stress(zb["te_x"], seed=20270421, allow_affine=False),
        "te_s2": (z2["te_x"], z2["te_y"], z2["te_tag"]),
        "te_s2_night": apply_night_defocus_stress(z2["te_x"], seed=20270503),
        "te_s2_ortho": apply_orthogonal_camera_stress(z2["te_x"], seed=20270422, allow_affine=False),
        "dark_dots_500": zd["dark_dots_x"],
        "adv_domain": zd["adv_domain_x"] if "adv_domain_x" in zd else None,
        "ext64": make_extreme_inputs_64_canonical(),
        "ext64_adv24": make_extreme_inputs_64_v2(),
        "ext9": make_extreme_inputs_9_v2(),
        "ood": None,
        "ff_manifest_path": ff_p if ff_p.exists() else None,
        "ff": json.loads(ff_p.read_text(encoding="utf-8")) if ff_p.exists() else None,
    }
    if ood_p.exists():
        zo = np.load(ood_p, allow_pickle=False)
        ood_d = {
            "dica": (zo["dica_x"], zo["dica_y"], zo["dica_tag"]),
            "dicb": (zo["dicb_x"], zo["dicb_y"], zo["dicb_tag"]),
            "dica_night": apply_night_defocus_stress(zo["dica_x"], seed=20270601),
            "dicb_night": apply_night_defocus_stress(zo["dicb_x"], seed=20270602),
            "dica_ortho": apply_orthogonal_camera_stress(zo["dica_x"], seed=20270620, allow_affine=False),
            "dicb_ortho": apply_orthogonal_camera_stress(zo["dicb_x"], seed=20270621, allow_affine=False),
            "s2": (zo["s2_x"], zo["s2_y"], zo["s2_tag"]) if "s2_x" in zo else None,
        }
        bundle["ood"] = ood_d
    return bundle


def evaluate_single_model(
    label: str,
    model_path: Path,
    bundle: dict,
    device: torch.device,
    official_sabin_dir: Path = OFFICIAL_SABIN_DIR,
    run_int64: bool = True,
    run_fullframe: bool = True,
    max_ff_imgs: int = 80,
) -> dict:
    t0 = time.time()
    d1, d2, s2f_a, s2f_b, meta = load_aed2_payloads(
        model_path, official_sabin_dir=official_sabin_dir, check_invariants=True
    )
    mA = TrueSA07Aed2Stage1(d1, d2, slot="dicA").to(device).eval()
    mB = TrueSA07Aed2Stage1(d1, d2, slot="dicB").to(device).eval()
    m2 = TrueSA07Stage2(d2, STAGE2_BASE_OFFSETS["aed2_dic2.bin"], id_div_sc=True).to(device).eval()

    s2f_chk_a = verify_s2f_65537(s2f_a)
    s2f_chk_b = verify_s2f_65537(s2f_b)

    # In-domain locked test
    te_ax, te_ay, te_at = bundle["te_a"]
    te_bx, te_by, te_bt = bundle["te_b"]
    in_dom = {
        "dicA_clean": eval_stage1_gpu(mA, device, te_ax, te_ay, te_at, s2f_a, "round"),
        "dicA_trunc": eval_stage1_gpu(mA, device, te_ax, te_ay, te_at, s2f_a, "trunc"),
        "dicA_night_defocus": eval_stage1_gpu(mA, device, bundle["te_a_night"], te_ay, te_at, s2f_a, "round"),
        "dicA_ortho_stress": eval_stage1_gpu(mA, device, bundle["te_a_ortho"], te_ay, te_at, s2f_a, "round"),
        "dicA_half_occ": eval_half_occlusion_lr(mA, device, te_ax[te_ay[:, 0] > 0.5]),
        "dicB_clean": eval_stage1_gpu(mB, device, te_bx, te_by, te_bt, s2f_b, "round"),
        "dicB_trunc": eval_stage1_gpu(mB, device, te_bx, te_by, te_bt, s2f_b, "trunc"),
        "dicB_night_defocus": eval_stage1_gpu(mB, device, bundle["te_b_night"], te_by, te_bt, s2f_b, "round"),
        "dicB_ortho_stress": eval_stage1_gpu(mB, device, bundle["te_b_ortho"], te_by, te_bt, s2f_b, "round"),
        "dicB_half_occ": eval_half_occlusion_lr(mB, device, te_bx[te_by[:, 0] > 0.5]),
    }

    # Stage-2 OV9
    s2x, s2y, s2t = bundle["te_s2"]
    s2_eval = {
        "clean_round": eval_stage2_gpu(m2, device, s2x, s2y, s2t, 32.0, "round"),
        "clean_trunc": eval_stage2_gpu(m2, device, s2x, s2y, s2t, 32.0, "trunc"),
        "night_defocus": eval_stage2_gpu(m2, device, bundle["te_s2_night"], s2y, s2t, 32.0, "round"),
        "ortho_stress": eval_stage2_gpu(m2, device, bundle["te_s2_ortho"], s2y, s2t, 32.0, "round"),
    }

    # External OOD blind test
    ood_eval = None
    if bundle["ood"] is not None:
        od = bundle["ood"]
        oax, oay, oat = od["dica"]
        obx, oby, obt = od["dicb"]
        ood_eval = {
            "dicA_clean": eval_stage1_gpu(mA, device, oax, oay, oat, s2f_a, "round"),
            "dicA_night_defocus": eval_stage1_gpu(mA, device, od["dica_night"], oay, oat, s2f_a, "round"),
            "dicA_ortho_stress": eval_stage1_gpu(mA, device, od["dica_ortho"], oay, oat, s2f_a, "round"),
            "dicB_clean": eval_stage1_gpu(mB, device, obx, oby, obt, s2f_b, "round"),
            "dicB_night_defocus": eval_stage1_gpu(mB, device, od["dicb_night"], oby, obt, s2f_b, "round"),
            "dicB_ortho_stress": eval_stage1_gpu(mB, device, od["dicb_ortho"], oby, obt, s2f_b, "round"),
        }
        if od["s2"] is not None:
            os2x, os2y, os2t = od["s2"]
            ood_eval["stage2_clean"] = eval_stage2_gpu(m2, device, os2x, os2y, os2t, 32.0, "round")

    # 500 dark-double-dot adversarial gate
    dark_dots = eval_dark_dots_dual(mA, mB, s2f_a, s2f_b, device, bundle["dark_dots_500"])
    adv_dom = None
    if bundle["adv_domain"] is not None and len(bundle["adv_domain"]) > 0:
        adv_dom = eval_dark_dots_dual(mA, mB, s2f_a, s2f_b, device, bundle["adv_domain"])

    # Full-frame simulations
    ff_res = {}
    if run_fullframe and bundle["ff"] is not None and bundle["ff_manifest_path"] is not None:
        ff = bundle["ff"]
        ffp = bundle["ff_manifest_path"]
        wr = bundle["work_root"]
        if ff.get("te_ff_pos") and ff.get("te_ff_neg_gen"):
            ff_res["te_clean_day"] = sim_full_frame_dual(
                mA, mB, m2, s2f_a, s2f_b, device, ff["te_ff_pos"], ff["te_ff_neg_gen"], ffp, "CLEAN_DAY", max_ff_imgs, wr
            )
            ff_res["te_night_unlit"] = sim_full_frame_dual(
                mA, mB, m2, s2f_a, s2f_b, device, ff["te_ff_pos"], ff["te_ff_neg_gen"], ffp, "NIGHT_UNLIT", max_ff_imgs, wr
            )
            ff_res["te_night_streetlights"] = sim_full_frame_dual(
                mA, mB, m2, s2f_a, s2f_b, device, ff["te_ff_pos"], ff["te_ff_neg_gen"], ffp, "NIGHT_STREETLIGHTS", max_ff_imgs, wr
            )
        if ff.get("te_ff_pos") and ff.get("te_ff_neg_domain"):
            ff_res["te_domain_distractor"] = sim_full_frame_dual(
                mA, mB, m2, s2f_a, s2f_b, device, ff["te_ff_pos"], ff["te_ff_neg_domain"], ffp, "CLEAN_DAY", max_ff_imgs, wr
            )
        if ff.get("ood_ff_pos") and ff.get("ood_ff_neg"):
            ff_res["ood_clean_day"] = sim_full_frame_dual(
                mA, mB, m2, s2f_a, s2f_b, device, ff["ood_ff_pos"], ff["ood_ff_neg"], ffp, "CLEAN_DAY", max_ff_imgs, wr
            )
            ff_res["ood_night_unlit"] = sim_full_frame_dual(
                mA, mB, m2, s2f_a, s2f_b, device, ff["ood_ff_pos"], ff["ood_ff_neg"], ffp, "NIGHT_UNLIT", max_ff_imgs, wr
            )

    # 5-suite pure int64 bit-exact gate
    int64_res = None
    if run_int64:
        gate_a = np.concatenate([
            te_ax,
            bundle["te_a_night"][::max(1, len(te_ax) // 500)][:500],
            bundle["te_a_ortho"][::max(1, len(te_ax) // 500)][:500],
            bundle["dark_dots_500"],
            bundle["ext64"],
        ], axis=0)
        gate_b = np.concatenate([
            te_bx,
            bundle["te_b_night"][::max(1, len(te_bx) // 500)][:500],
            bundle["te_b_ortho"][::max(1, len(te_bx) // 500)][:500],
            bundle["dark_dots_500"],
            bundle["ext64"],
        ], axis=0)
        s2_x9_all = np.concatenate([
            resize_24_to_9_batch(s2x),
            resize_24_to_9_batch(bundle["te_s2_night"][::max(1, len(s2x) // 400)][:400]),
            resize_24_to_9_batch(bundle["te_s2_ortho"][::max(1, len(s2x) // 400)][:400]),
            bundle["ext9"],
        ], axis=0)
        i64_a = check_int64_stage1(d1, d2, gate_a, slot="dicA", n_auc_prefix=len(te_ax), auc_y=te_ay)
        i64_b = check_int64_stage1(d1, d2, gate_b, slot="dicB", n_auc_prefix=len(te_bx), auc_y=te_by)
        i64_s2 = check_int64_stage2(d2, s2_x9_all, scales=(16, 24, 32, 48))
        i64_adv24_a = check_int64_stage1(d1, d2, bundle["ext64_adv24"], slot="dicA")
        i64_adv24_b = check_int64_stage1(d1, d2, bundle["ext64_adv24"], slot="dicB")
        int64_res = {
            "dicA": i64_a,
            "dicB": i64_b,
            "stage2_ov9": i64_s2,
            "adv24_ext_dicA_max_sat": i64_adv24_a["max_sat_rate"],
            "adv24_ext_dicB_max_sat": i64_adv24_b["max_sat_rate"],
            "all_zero_sat_and_overflow_pass": bool(i64_a["zero_sat_pass"] and i64_b["zero_sat_pass"] and i64_s2["zero_sat_pass"]),
        }

    all_hard_gates_pass = bool(
        meta["invariants_passed"]
        and s2f_chk_a["passed"]
        and s2f_chk_b["passed"]
        and dark_dots["zero_false_lock_pass"]
        and (int64_res is None or int64_res["all_zero_sat_and_overflow_pass"])
    )

    return {
        "label": label,
        "subject": bundle["subject"],
        "elapsed_sec": round(time.time() - t0, 1),
        "meta": meta,
        "all_hard_gates_pass": all_hard_gates_pass,
        "s2f_65537": {"dicA": s2f_chk_a, "dicB": s2f_chk_b},
        "in_domain": in_dom,
        "ood": ood_eval,
        "stage2_ov9": s2_eval,
        "dark_dots_500": dark_dots,
        "adv_domain": adv_dom,
        "full_frame": ff_res,
        "int64_5suite": int64_res,
    }


def _fmt(v, fmt: str = ".4f") -> str:
    if v is None:
        return "N/A"
    if isinstance(v, bool):
        return "PASS" if v else "FAIL"
    if isinstance(v, (int, float)):
        return format(v, fmt)
    return str(v)


def render_comparison_markdown(subject: str, results: List[dict]) -> str:
    """Render a crisp side-by-side Markdown comparison table across all evaluated models."""
    labels = [r["label"] for r in results]
    lines = [
        f"# SA_AED2_SA07 Head-to-Head Benchmark — `{subject}`",
        "",
        "| Metric | " + " | ".join(labels) + " |",
        "| :--- | " + " | ".join([":---:"] * len(labels)) + " |",
    ]

    def row(name: str, fn, fmt: str = ".4f"):
        vals = []
        for r in results:
            try:
                vals.append(_fmt(fn(r), fmt))
            except Exception:
                vals.append("N/A")
        lines.append(f"| {name} | " + " | ".join(vals) + " |")

    row("**ALL HARD GATES**", lambda r: r["all_hard_gates_pass"])
    row("AFM / SA07 Invariants", lambda r: r["meta"]["invariants_passed"])
    row("s2f 65,537 Monotonic (A / B)", lambda r: f"{'PASS' if r['s2f_65537']['dicA']['passed'] else 'FAIL'} / {'PASS' if r['s2f_65537']['dicB']['passed'] else 'FAIL'}", "s")
    row("**5-Suite Pure int64 (Ovf / MaxSat%)**", lambda r: (
        "SKIP" if r["int64_5suite"] is None else
        f"{r['int64_5suite']['dicA']['int32_overflow_count'] + r['int64_5suite']['dicB']['int32_overflow_count'] + r['int64_5suite']['stage2_ov9']['int32_overflow_count']} / "
        f"{max(r['int64_5suite']['dicA']['max_sat_rate'], r['int64_5suite']['dicB']['max_sat_rate'], r['int64_5suite']['stage2_ov9']['max_sat_rate'])*100:.6f}%"
    ), "s")
    row("Bonus 24-Pattern Extreme int64 Sat% (A / B)", lambda r: (
        "SKIP" if r["int64_5suite"] is None else
        f"{r['int64_5suite']['adv24_ext_dicA_max_sat']*100:.4f}% / {r['int64_5suite']['adv24_ext_dicB_max_sat']*100:.4f}%"
    ), "s")
    row("**500 Dark-Double-Dot FP@0.98 (Dual)**", lambda r: f"{r['dark_dots_500']['dual_union_fp98_rate']*100:.2f}% ({r['dark_dots_500']['dual_union_fp98_count']}/{r['dark_dots_500']['n']})", "s")
    row("In-Domain Clean AUC (dicA / dicB)", lambda r: f"{_fmt(r['in_domain']['dicA_clean']['auc_all'])} / {_fmt(r['in_domain']['dicB_clean']['auc_all'])}", "s")
    row("In-Domain Night+Defocus AUC (A / B)", lambda r: f"{_fmt(r['in_domain']['dicA_night_defocus']['auc_all'])} / {_fmt(r['in_domain']['dicB_night_defocus']['auc_all'])}", "s")
    row("In-Domain Ortho Stress AUC (A / B)", lambda r: f"{_fmt(r['in_domain']['dicA_ortho_stress']['auc_all'])} / {_fmt(r['in_domain']['dicB_ortho_stress']['auc_all'])}", "s")
    row("In-Domain Keypoint MAE px (A / B)", lambda r: f"{_fmt(r['in_domain']['dicA_clean']['mae_avg_px'], '.2f')} / {_fmt(r['in_domain']['dicB_clean']['mae_avg_px'], '.2f')}", "s")
    row("In-Domain Symmetry Ratio (A / B)", lambda r: f"{_fmt(r['in_domain']['dicA_clean']['sym_ratio'])} / {_fmt(r['in_domain']['dicB_clean']['sym_ratio'])}", "s")
    row("In-Domain lr_order_ok (A / B)", lambda r: f"{_fmt(r['in_domain']['dicA_clean']['lr_order_ok'])} / {_fmt(r['in_domain']['dicB_clean']['lr_order_ok'])}", "s")
    row("In-Domain Bio Washout AUC (A / B)", lambda r: f"{_fmt(r['in_domain']['dicA_clean']['auc_bio'])} / {_fmt(r['in_domain']['dicB_clean']['auc_bio'])}", "s")
    row("In-Domain Domain-Distractor AUC (A / B)", lambda r: f"{_fmt(r['in_domain']['dicA_clean']['auc_domain'])} / {_fmt(r['in_domain']['dicB_clean']['auc_domain'])}", "s")
    if any(r.get("ood") is not None for r in results):
        row("**External OOD Clean AUC (A / B)**", lambda r: f"{_fmt(r['ood']['dicA_clean']['auc_all'])} / {_fmt(r['ood']['dicB_clean']['auc_all'])}", "s")
        row("**External OOD Night+Defocus AUC (A / B)**", lambda r: f"{_fmt(r['ood']['dicA_night_defocus']['auc_all'])} / {_fmt(r['ood']['dicB_night_defocus']['auc_all'])}", "s")
        row("**External OOD Ortho Stress AUC (A / B)**", lambda r: f"{_fmt(r['ood']['dicA_ortho_stress']['auc_all'])} / {_fmt(r['ood']['dicB_ortho_stress']['auc_all'])}", "s")
        row("External OOD Keypoint MAE px (A / B)", lambda r: f"{_fmt(r['ood']['dicA_clean']['mae_avg_px'], '.2f')} / {_fmt(r['ood']['dicB_clean']['mae_avg_px'], '.2f')}", "s")
    row("OV9 Stage-2 Q7 AUC (Clean / Night)", lambda r: f"{_fmt(r['stage2_ov9']['clean_round']['auc_all'])} / {_fmt(r['stage2_ov9']['night_defocus']['auc_all'])}", "s")
    for ff_key, ff_lbl in (
        ("te_clean_day", "FF In-Domain Day (Track60 / Lock98 / NegFP98 / Top1)"),
        ("te_night_unlit", "FF In-Domain Night Unlit (Track60 / Lock98 / NegFP98)"),
        ("te_night_streetlights", "FF In-Domain Night Lights (Track60 / Lock98 / NegFP98)"),
        ("te_domain_distractor", "FF In-Domain Distractor (Track60 / Lock98 / NegFP98)"),
        ("ood_clean_day", "FF External OOD Day (Track60 / Lock98 / NegFP98 / Top1)"),
        ("ood_night_unlit", "FF External OOD Night (Track60 / Lock98 / NegFP98)"),
    ):
        if any(ff_key in r.get("full_frame", {}) and not r["full_frame"][ff_key].get("skipped") for r in results):
            if "Top1" in ff_lbl:
                row(ff_lbl, lambda r, k=ff_key: (
                    f"{r['full_frame'][k]['pos_track_60_dual']*100:.1f}% / {r['full_frame'][k]['pos_lock_98_dual']*100:.1f}% / "
                    f"{r['full_frame'][k]['neg_fp_98_dual']*100:.1f}% / {r['full_frame'][k]['pos_top1_on_target']*100:.1f}%"
                ), "s")
            else:
                row(ff_lbl, lambda r, k=ff_key: (
                    f"{r['full_frame'][k]['pos_track_60_dual']*100:.1f}% / {r['full_frame'][k]['pos_lock_98_dual']*100:.1f}% / "
                    f"{r['full_frame'][k]['neg_fp_98_dual']*100:.1f}%"
                ), "s")
    lines.append("")
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description="Head-to-head bit-exact int64 + GPU benchmark for SA_AED2_SA07 models")
    ap.add_argument("--subject", choices=VALID_SUBJECTS, required=True)
    ap.add_argument("--model", action="append", required=True, help="Spec `label=path_to_afm_or_dir` (repeat for side-by-side)")
    ap.add_argument("--dataset-dir", type=Path, default=None)
    ap.add_argument("--ood-dir", type=Path, default=None)
    ap.add_argument("--work-root", type=Path, default=None)
    ap.add_argument("--sabin-dir", type=Path, default=OFFICIAL_SABIN_DIR)
    ap.add_argument("--skip-int64", action="store_true")
    ap.add_argument("--skip-fullframe", action="store_true")
    ap.add_argument("--max-ff-imgs", type=int, default=80)
    ap.add_argument("--json-out", type=Path, default=None)
    ap.add_argument("--md-out", type=Path, default=None)
    args = ap.parse_args()

    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    print(f"[eval_aed2_compare] subject={args.subject} device={device}", flush=True)
    bundle = load_eval_bundle(args.subject, args.dataset_dir, args.ood_dir, args.work_root)

    results = []
    for spec in args.model:
        if "=" in spec:
            lbl, path_s = spec.split("=", 1)
        else:
            path_s = spec
            lbl = Path(path_s).stem
        print(f"\n=== Evaluating [{lbl}] -> {path_s} ===", flush=True)
        res = evaluate_single_model(
            lbl, Path(path_s), bundle, device,
            official_sabin_dir=args.sabin_dir,
            run_int64=not args.skip_int64,
            run_fullframe=not args.skip_fullframe,
            max_ff_imgs=args.max_ff_imgs,
        )
        results.append(res)

    md = render_comparison_markdown(args.subject, results)
    print("\n" + md, flush=True)

    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps({"subject": args.subject, "results": results}, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(f"[OK] Wrote JSON report: {args.json_out}", flush=True)
    if args.md_out:
        args.md_out.parent.mkdir(parents=True, exist_ok=True)
        args.md_out.write_text(md + "\n", encoding="utf-8")
        print(f"[OK] Wrote Markdown report: {args.md_out}", flush=True)

    return 0 if all(r["all_hard_gates_pass"] for r in results) else 2


if __name__ == "__main__":
    raise SystemExit(main())
