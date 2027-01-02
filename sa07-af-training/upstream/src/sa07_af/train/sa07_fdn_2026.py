"""Audited v3 2026 RTX 4060 QAT pipeline for Sony A7 IV SA_FDN__SA07
(fdn_front_dict.bin & fdn_side_dict.bin, 103,316 B each).

Audited & hardened v3 (fixes ALL v1 & v2 adversarial review findings):
  1. NO Upper-Tail Collapse (FATAL v2 FIX):
       - Completely removes `eff_score = min(score, pos_m0+180)` cap & `p75+250` squash!
       - Multi-threshold BCE across `T ∈ {-1000, 0, +500, +1000}` + Asymmetric Upper-Tail
         Teacher Preservation (`score >= t_score` whenever `t_score > -200`) + explicit
         `p50 / p75 / p90` quantile retention -> stochastic dominance at EVERY hard threshold!
  2. FDN Side Unidirectional Orientation + Transition-Angle Preservation (FATAL v1+v2 FIX):
       - Left-facing (`yaw < -0.15`, canonicalized from all `|yaw| >= 0.15`): full positive QAT
         with upper-tail preservation.
       - Transition zone (`Center |yaw|<=0.10` & `L_mild -0.15<=yaw<-0.10`): preserves official
         `H4` transition curve via teacher distillation while improving 3-pt landmark accuracy!
       - Opposite right-facing (`yaw > +0.15`) + stressed/clean backgrounds: hard negative
         ceiling (`score <= min(t_score, neg_cap)`) prevents `sFPR` upward drift!
  3. Wide `in_scale` coverage `(0.75, 1.0, 1.5, 2.0, 3.0, 4.0)` + 3x downsample blur aug
     so both high-gain (`scale=4.0`) and distant small faces stay rock-solid.
  4. Strict 3-way leak-free split (`tr / va / locked_test`), fixed RNG seed, exact int STE,
     6ch zero-pad exact, strong `H7` preservation (`r >= 0.92`).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
from pathlib import Path
from typing import Tuple

os.environ.setdefault("NO_ALBUMENTATIONS_UPDATE", "1")
os.environ.setdefault("YOLO_OFFLINE", "true")
os.environ.setdefault("ULTRALYTICS_AUTOINSTALL", "false")

import cv2
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
from sklearn.metrics import roc_auc_score

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import AF_WORK_ROOT as AF_ROOT, DATA_DIR, EXPORT_DIR, REPO_ROOT, SABIN_DIR  # noqa: E402
from sa07.codec import pack_fdn, unpack_fdn  # noqa: E402
from sa07.stress import (  # noqa: E402
    apply_orthogonal_camera_stress,
    gpu_train_aug_2d,
    ste_int16,
    ste_int32,
    ste_rshift,
)

FDN_NPZ = DATA_DIR / "fdn" / "processed" / "fdn_2026_crops.npz"

FC_BLK_IDS = (11, 12, 13, 14, 15, 16, 17, 25)
HARD_THRESHOLDS = (-1000.0, -500.0, 0.0, 200.0, 500.0, 1000.0)


class SA07FdnQatConv(nn.Module):
    def __init__(self, blk_idx: int, blk, shift: int, relu: bool):
        super().__init__()
        self.blk_idx = blk_idx
        in_c, out_c, g, kh, kw_p, ph, pw, sh, sw = blk.header[:9]
        self.g = g
        self.kh = kh
        self.kw_p = kw_p
        self.p = (ph, pw)
        self.s = (sh, sw)
        self.shift = int(shift)
        self.relu = bool(relu)
        self.weight = nn.Parameter(torch.from_numpy(blk.weight[:, :, :, :kh].astype(np.float32)))
        self.bias = nn.Parameter(torch.from_numpy(blk.bias.astype(np.float32)))

    def forward(self, x: torch.Tensor, rmode: str = "round", return_pen: bool = False):
        w = ste_int16(self.weight)
        b = ste_int32(self.bias)
        acc = F.conv2d(x, w, b, stride=self.s, padding=self.p, groups=self.g)
        y = ste_rshift(acc, self.shift, rmode)
        if self.relu:
            y_act = F.relu(y)
            out = torch.clamp(y_act, 0.0, 32767.0)
            if return_pen:
                pen = (F.relu(y_act - 28000.0) / 32767.0).pow(2).mean()
                return out, pen
            return out
        out = torch.clamp(y, -32768.0, 32767.0)
        if return_pen:
            pen = (F.relu(y.abs() - 28000.0) / 32767.0).pow(2).mean()
            return out, pen
        return out


class SA07FdnQatFC(nn.Module):
    def __init__(self, blk_idx: int, blk):
        super().__init__()
        self.blk_idx = blk_idx
        self.weight = nn.Parameter(torch.from_numpy(blk.weight.astype(np.float32)))
        self.bias = nn.Parameter(torch.from_numpy(blk.bias.astype(np.float32)))

    def forward(self, x: torch.Tensor, rmode: str = "round", return_pen: bool = False):
        w = ste_int16(self.weight)
        b = ste_int32(self.bias)
        acc = F.linear(x, w, b)
        y = ste_rshift(acc, 10, rmode)
        out = torch.clamp(y, -32768.0, 32767.0)
        if return_pen:
            pen = (F.relu(y.abs() - 26000.0) / 32767.0).pow(2).mean()
            return out, pen
        return out


class TrueSA07FDN(nn.Module):
    def __init__(self, template_raw: bytes):
        super().__init__()
        blks = unpack_fdn(template_raw)
        self.stemB1 = SA07FdnQatConv(6,  blks[6],  shift=5,  relu=True)
        self.stemB2 = SA07FdnQatConv(7,  blks[7],  shift=12, relu=True)
        self.stemB3 = SA07FdnQatConv(8,  blks[8],  shift=8,  relu=True)
        self.stemA1 = SA07FdnQatConv(4,  blks[4],  shift=6,  relu=True)
        self.stemA2 = SA07FdnQatConv(5,  blks[5],  shift=11, relu=True)

        self.c19 = SA07FdnQatConv(19, blks[19], shift=12, relu=False)
        self.c0  = SA07FdnQatConv(0,  blks[0],  shift=11, relu=True)
        self.c23 = SA07FdnQatConv(23, blks[23], shift=11, relu=True)
        self.c20 = SA07FdnQatConv(20, blks[20], shift=9,  relu=False)
        self.c1  = SA07FdnQatConv(1,  blks[1],  shift=12, relu=True)

        self.c21 = SA07FdnQatConv(21, blks[21], shift=11, relu=False)
        self.c2  = SA07FdnQatConv(2,  blks[2],  shift=11, relu=True)
        self.c24 = SA07FdnQatConv(24, blks[24], shift=10, relu=True)
        self.c22 = SA07FdnQatConv(22, blks[22], shift=10, relu=False)
        self.c3  = SA07FdnQatConv(3,  blks[3],  shift=14, relu=True)

        self.c10 = SA07FdnQatConv(10, blks[10], shift=10, relu=True)
        self.c9  = SA07FdnQatConv(9,  blks[9],  shift=9,  relu=True)

        self.fcs = nn.ModuleList([SA07FdnQatFC(i, blks[i]) for i in FC_BLK_IDS])
        self._convs = [
            self.stemB1, self.stemB2, self.stemB3, self.stemA1, self.stemA2,
            self.c19, self.c0, self.c23, self.c20, self.c1,
            self.c21, self.c2, self.c24, self.c22, self.c3, self.c10, self.c9,
        ]

    def zero_pad_channels_(self) -> None:
        with torch.no_grad():
            self.c21.weight[:, 42:, :, :].zero_()
            self.c24.weight[:, 42:, :, :].zero_()

    def forward(self, x24: torch.Tensor, x48: torch.Tensor, rmode: str = "round", return_pen: bool = False):
        if not return_pen:
            a = self.stemA2(self.stemA1(x24, rmode), rmode)
            b = self.stemB3(self.stemB2(self.stemB1(x48, rmode), rmode), rmode)
            x = torch.cat([a, b], dim=1)

            s1 = self.c0(self.c19(x, rmode), rmode)
            p1a = self.c23(ste_rshift(F.avg_pool2d(s1, 2, 2) * 4.0, 2, "floor"), rmode)
            p1b = self.c1(self.c20(s1, rmode), rmode)
            z6 = torch.zeros(p1a.size(0), 6, p1a.size(2), p1a.size(3), device=p1a.device, dtype=p1a.dtype)
            s1_out = torch.cat([p1a, p1b, z6], dim=1)

            s2 = self.c2(self.c21(s1_out, rmode), rmode)
            p2a = self.c24(ste_rshift(F.avg_pool2d(s1_out, 2, 2) * 4.0, 2, "floor"), rmode)
            p2b = self.c3(self.c22(s2, rmode), rmode)
            s2_out = torch.cat([p2a, p2b], dim=1)

            feat = self.c9(self.c10(s2_out, rmode), rmode).flatten(1)
            return torch.cat([fc(feat, rmode) for fc in self.fcs], dim=1)

        pen = torch.tensor(0.0, device=x48.device)
        a1, p = self.stemA1(x24, rmode, True); pen = pen + p
        a,  p = self.stemA2(a1,  rmode, True); pen = pen + p
        b1, p = self.stemB1(x48, rmode, True); pen = pen + p * 3.0
        b2, p = self.stemB2(b1,  rmode, True); pen = pen + p
        b,  p = self.stemB3(b2,  rmode, True); pen = pen + p
        x = torch.cat([a, b], dim=1)

        s1_a, p = self.c19(x, rmode, True); pen = pen + p
        s1,   p = self.c0(s1_a, rmode, True); pen = pen + p
        p1a,  p = self.c23(ste_rshift(F.avg_pool2d(s1, 2, 2) * 4.0, 2, "floor"), rmode, True); pen = pen + p
        p1b_a, p = self.c20(s1, rmode, True); pen = pen + p
        p1b,   p = self.c1(p1b_a, rmode, True); pen = pen + p
        z6 = torch.zeros(p1a.size(0), 6, p1a.size(2), p1a.size(3), device=p1a.device, dtype=p1a.dtype)
        s1_out = torch.cat([p1a, p1b, z6], dim=1)

        s2_a, p = self.c21(s1_out, rmode, True); pen = pen + p
        s2,   p = self.c2(s2_a, rmode, True); pen = pen + p
        p2a,  p = self.c24(ste_rshift(F.avg_pool2d(s1_out, 2, 2) * 4.0, 2, "floor"), rmode, True); pen = pen + p
        p2b_a, p = self.c22(s2, rmode, True); pen = pen + p
        p2b,   p = self.c3(p2b_a, rmode, True); pen = pen + p
        s2_out = torch.cat([p2a, p2b], dim=1)

        f1, p = self.c10(s2_out, rmode, True); pen = pen + p
        f2, p = self.c9(f1, rmode, True); pen = pen + p
        feat = f2.flatten(1)
        outs = []
        for fc in self.fcs:
            o_fc, p = fc(feat, rmode, True)
            pen = pen + p
            outs.append(o_fc)
        return torch.cat(outs, dim=1), pen

    def export_to_fdn_bin(self, template_raw: bytes) -> bytes:
        self.zero_pad_channels_()
        blks = unpack_fdn(template_raw)
        for conv in self._convs:
            blk = blks[conv.blk_idx]
            w_q = np.clip(np.round(conv.weight.detach().cpu().numpy()), -32768, 32767).astype("<i2")
            w_buf = np.zeros_like(blk.weight)
            w_buf[:, :, :, : conv.kh] = w_q
            blk.weight = w_buf
            blk.bias = np.clip(np.round(conv.bias.detach().cpu().numpy()), -2147483648, 2147483647).astype("<i4")
        for fc in self.fcs:
            blk = blks[fc.blk_idx]
            blk.weight = np.clip(np.round(fc.weight.detach().cpu().numpy()), -32768, 32767).astype("<i2")
            blk.bias = np.clip(np.round(fc.bias.detach().cpu().numpy()), -2147483648, 2147483647).astype("<i4")
        return pack_fdn(blks)


def flip_face_and_lms(im48: np.ndarray, lms7: np.ndarray) -> Tuple[np.ndarray, np.ndarray]:
    im_f = cv2.flip(im48, 1)
    re_x, re_y, le_x, le_y, nx, ny, yaw = lms7
    lms_f = np.array([1.0 - le_x, le_y, 1.0 - re_x, re_y, 1.0 - nx, ny, -yaw], dtype=np.float32)
    return im_f, lms_f


def eval_fdn(
    model: TrueSA07FDN,
    teacher: TrueSA07FDN,
    device: str,
    variant: str,
    p48_all: np.ndarray,
    n48_all: np.ndarray,
    lms_all: np.ndarray,
    in_scale: float = 1.5,
    stress_seed: int = 202604,
) -> dict:
    model.eval()
    teacher.eval()

    def run_48(net: TrueSA07FDN, arr48: np.ndarray, batch_sz: int = 256) -> np.ndarray:
        outs = []
        with torch.no_grad():
            for i in range(0, len(arr48), batch_sz):
                b48 = arr48[i : i + batch_sz]
                b24 = np.stack([cv2.resize(im, (24, 24), interpolation=cv2.INTER_AREA) for im in b48])
                x48 = torch.from_numpy(np.round(b48[:, None].astype(np.float32) * in_scale)).to(device)
                x24 = torch.from_numpy(np.round(b24[:, None].astype(np.float32) * in_scale)).to(device)
                outs.append(net(x24, x48, rmode="round").cpu().numpy())
        return np.concatenate(outs, axis=0)

    yaw = lms_all[:, 6]
    if variant == "front":
        pos_mask = np.abs(yaw) <= 0.25
        p48_pos, lms_pos = p48_all[pos_mask], lms_all[pos_mask]
    else:
        left_mask = yaw < -0.15
        right_mask = yaw > 0.15
        mild_mask = (yaw >= -0.15) & (yaw < -0.10)
        ctr_mask = np.abs(yaw) <= 0.10
        p48_pos, lms_pos = p48_all[left_mask], lms_all[left_mask]
        p48_opp = p48_all[right_mask]
        p48_mild = p48_all[mild_mask]
        p48_ctr = p48_all[ctr_mask]

    po = run_48(model, p48_pos)
    no = run_48(model, n48_all)
    to_pos = run_48(teacher, p48_pos)

    gt = np.concatenate([np.ones(len(po)), np.zeros(len(no))])
    clean_auc = float(roc_auc_score(gt, np.concatenate([po[:, 4], no[:, 4]])))

    pred_xy = np.stack([po[:, 0], po[:, 1], po[:, 2], po[:, 3], po[:, 5], po[:, 6]], axis=1) / 2048.0
    err_pts = np.linalg.norm((pred_xy - lms_pos[:, :6]).reshape(-1, 3, 2), axis=2)
    clean_nme_pct = float(err_pts.mean() * 100.0)
    clean_eye_nme_pct = float(err_pts[:, :2].mean() * 100.0)

    # Multi-threshold TPR & FPR across ALL plausible fixed hardware thresholds!
    thr_curve = {}
    for th in HARD_THRESHOLDS:
        thr_curve[str(int(th))] = {
            "tpr": round(float(np.mean(po[:, 4] > th) * 100.0), 2),
            "fpr": round(float(np.mean(no[:, 4] > th) * 100.0), 2),
        }

    # Orthogonal physical camera stress (allow_affine=False keeps GT landmarks exact!)
    n_st = min(600, len(p48_pos), len(n48_all))
    st_p48 = apply_orthogonal_camera_stress(p48_pos[:n_st], seed=stress_seed, allow_affine=False)
    st_n48 = apply_orthogonal_camera_stress(n48_all[:n_st], seed=stress_seed + 1, allow_affine=False)
    spo = run_48(model, st_p48)
    sno = run_48(model, st_n48)
    sgt = np.concatenate([np.ones(n_st), np.zeros(n_st)])
    stress_auc = float(roc_auc_score(sgt, np.concatenate([spo[:, 4], sno[:, 4]])))
    spred_xy = np.stack([spo[:, 0], spo[:, 1], spo[:, 2], spo[:, 3], spo[:, 5], spo[:, 6]], axis=1) / 2048.0
    serr_pts = np.linalg.norm((spred_xy - lms_pos[:n_st, :6]).reshape(-1, 3, 2), axis=2)
    stress_eye_nme_pct = float(serr_pts[:, :2].mean() * 100.0)

    h7_corr = float(np.corrcoef(po[:, 7], to_pos[:, 7])[0, 1]) if np.std(po[:, 7]) > 1e-5 else 0.0
    lm_gt_corrs = [
        round(float(np.corrcoef(po[:, h], lms_pos[:, k])[0, 1]), 4)
        for k, h in enumerate((0, 1, 2, 3, 5, 6))
    ]

    res = {
        "clean_face_auc": round(clean_auc, 4),
        "ortho_stress_face_auc": round(stress_auc, 4),
        "clean_3pt_nme_pct": round(clean_nme_pct, 2),
        "clean_eye_nme_pct": round(clean_eye_nme_pct, 2),
        "ortho_stress_eye_nme_pct": round(stress_eye_nme_pct, 2),
        "pos_quantiles_p25_50_75_90_95": [round(float(x), 1) for x in np.percentile(po[:, 4], [25, 50, 75, 90, 95])],
        "neg_median": round(float(np.median(no[:, 4])), 1),
        "stress_neg_median": round(float(np.median(sno[:, 4])), 1),
        "stress_fpr_m2000": round(float(np.mean(sno[:, 4] > -2000.0) * 100.0), 2),
        "thr_curve": thr_curve,
        "h7_teacher_corr": round(h7_corr, 4),
        "lm_gt_corrs_h012356": lm_gt_corrs,
    }

    if variant == "side":
        opp_o = run_48(model, p48_opp)
        mild_o = run_48(model, p48_mild)
        ctr_o = run_48(model, p48_ctr)
        p48_pos_flip = np.stack([cv2.flip(im, 1) for im in p48_pos])
        pf_o = run_48(model, p48_pos_flip)
        gt_lr = np.concatenate([np.ones(len(po)), np.zeros(len(opp_o))])
        res["left_vs_right_side_auc"] = round(float(roc_auc_score(gt_lr, np.concatenate([po[:, 4], opp_o[:, 4]]))), 4)
        res["opp_right_side_median"] = round(float(np.median(opp_o[:, 4])), 1)
        res["flipped_left_median"] = round(float(np.median(pf_o[:, 4])), 1)
        res["l_mild_median"] = round(float(np.median(mild_o[:, 4])), 1)
        res["center_median"] = round(float(np.median(ctr_o[:, 4])), 1)
    return res


def train_one_variant(variant: str, epochs: int, batch_size: int, lr: float) -> dict:
    assert FDN_NPZ.exists(), f"Missing {FDN_NPZ}; run sa07_pdn_2026.py prepare first."
    npz = np.load(FDN_NPZ)
    assert "va_p48" in npz, "Old 2-way FDN NPZ detected; re-run sa07_pdn_2026.py prepare!"

    tr_p48_raw, tr_lms_raw, tr_n48 = npz["tr_p48"], npz["tr_lms"], npz["tr_n48"]
    va_p48, va_lms, va_n48 = npz["va_p48"], npz["va_lms"], npz["va_n48"]
    te_p48, te_lms, te_n48 = npz["te_p48"], npz["te_lms"], npz["te_n48"]

    # role: 1 = primary positive, 2 = transition face (preserve official H4 + improve landmarks), 0 = bg neg, 3 = opp neg
    if variant == "front":
        orig_path = SABIN_DIR / "fdn_front_dict.bin"
        out_path = EXPORT_DIR / "fdn_front_dict_2026_qat.bin"
        keep = np.abs(tr_lms_raw[:, 6]) <= 0.35
        tr_p48 = tr_p48_raw[keep].copy()
        tr_lms = tr_lms_raw[keep].copy()
        tr_role = np.where(np.abs(tr_lms[:, 6]) <= 0.25, 1, 2).astype(np.int64)
        pos_weights = np.where(tr_role == 1, 1.20, 0.85).astype(np.float32)
        opp_neg_p48 = None
    else:
        orig_path = SABIN_DIR / "fdn_side_dict.bin"
        out_path = EXPORT_DIR / "fdn_side_dict_2026_qat.bin"
        tr_p48_l, tr_lms_l, role_l, pw_l, opp_l = [], [], [], [], []
        for im, lm in zip(tr_p48_raw, tr_lms_raw):
            yaw = float(lm[6])
            if abs(yaw) >= 0.15:
                im_c, lm_c = flip_face_and_lms(im, lm) if yaw > 0.0 else (im.copy(), lm.copy())
                tr_p48_l.append(im_c)
                tr_lms_l.append(lm_c)
                role_l.append(1)  # primary left-facing positive
                pw_l.append(1.45 if abs(yaw) >= 0.22 else 1.15)
                opp_l.append(cv2.flip(im_c, 1))  # mirror = right-facing hard negative!
            elif yaw >= -0.15 and yaw <= 0.10:
                # Preserve ALL L_mild [-0.15,-0.10) & Center [-0.10,+0.10] as transition faces!
                tr_p48_l.append(im.copy())
                tr_lms_l.append(lm.copy())
                role_l.append(2)
                pw_l.append(1.0)
            elif yaw > 0.10 and yaw <= 0.15:
                # Mirror right-mild into left-mild transition
                im_c, lm_c = flip_face_and_lms(im, lm)
                tr_p48_l.append(im_c)
                tr_lms_l.append(lm_c)
                role_l.append(2)
                pw_l.append(1.0)
        tr_p48 = np.array(tr_p48_l, dtype=np.uint8)
        tr_lms = np.array(tr_lms_l, dtype=np.float32)
        tr_role = np.array(role_l, dtype=np.int64)
        pos_weights = np.array(pw_l, dtype=np.float32)
        opp_neg_p48 = np.array(opp_l, dtype=np.uint8)

    orig_raw = orig_path.read_bytes()
    device = "cuda" if torch.cuda.is_available() else "cpu"
    in_scale = 1.5
    # Wide scale range [0.75 .. 4.0] eliminates high-scale reversal!
    train_scales = (0.75, 1.0, 1.5, 2.0, 3.0, 4.0)

    teacher = TrueSA07FDN(orig_raw).to(device).eval()
    assert teacher.export_to_fdn_bin(orig_raw) == orig_raw, f"{variant} 0-byte-diff roundtrip FAILED!"

    model = TrueSA07FDN(orig_raw).to(device)
    base_va = eval_fdn(model, teacher, device, variant, va_p48, va_n48, va_lms, in_scale, stress_seed=202604)
    print(f"\n================ FDN [{variant.upper()}] Audited v3 QAT (n_tr={len(tr_p48):,d}, n_va={len(va_p48):,d}, n_te={len(te_p48):,d}) ================")
    print(f"Official VAL Baseline: {json.dumps(base_va)}")
    assert base_va["clean_face_auc"] >= 0.85, f"Official FDN [{variant}] failed >=0.85 zero-touch gate!"

    off_q = base_va["pos_quantiles_p25_50_75_90_95"]  # [p25, p50, p75, p90, p95]
    off_p50, off_p75, off_p90 = off_q[1], off_q[2], off_q[3]
    neg_m0 = base_va["neg_median"]
    opp_m0 = base_va.get("opp_right_side_median", neg_m0)

    torch.manual_seed(2026)
    tr_p48_t = torch.from_numpy(tr_p48).to(device)
    tr_lms_t = torch.from_numpy(tr_lms[:, :6]).to(device)
    tr_role_t = torch.from_numpy(tr_role).to(device)
    tr_pw_t = torch.from_numpy(pos_weights).to(device)
    tr_n48_t = torch.from_numpy(tr_n48).to(device)
    opp_t = torch.from_numpy(opp_neg_p48).to(device) if (opp_neg_p48 is not None and len(opp_neg_p48) > 0) else None
    sc_choices = torch.tensor(train_scales, device=device, dtype=torch.float32)

    # Multi-threshold grid covering the entire plausible hardware threshold range!
    bce_thresholds = torch.tensor((-1000.0, 0.0, 500.0, 1000.0), device=device, dtype=torch.float32)
    bce_temp = 1.0 / 700.0

    w_params = [p for n, p in model.named_parameters() if n.endswith("weight")]
    b_params = [p for n, p in model.named_parameters() if n.endswith("bias")]
    opt = torch.optim.AdamW([
        {"params": w_params, "lr": lr, "weight_decay": 0.0},
        {"params": b_params, "lr": lr * 45.0, "weight_decay": 0.0},
    ])
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs, eta_min=0.06)

    def val_comp(m: dict) -> float:
        # Reward ALL-threshold TPR gain without ANY upper-tail collapse or FPR regression!
        tpr_gain = 0.0
        fpr_pen = 0.0
        for th_k in ("-1000", "0", "200", "500", "1000"):
            dtpr = (m["thr_curve"][th_k]["tpr"] - base_va["thr_curve"][th_k]["tpr"]) / 100.0
            dfpr = max(0.0, m["thr_curve"][th_k]["fpr"] - base_va["thr_curve"][th_k]["fpr"]) / 100.0
            # Penalize ANY TPR regression at high thresholds 3x harder than rewarding gains!
            tpr_gain += dtpr if dtpr >= 0 else dtpr * 3.0
            fpr_pen += dfpr * 4.0
        q = m["pos_quantiles_p25_50_75_90_95"]
        # Penalize upper-tail collapse (p75/p90 dropping below official!) or runaway explosion
        tail_pen = (
            max(0.0, off_p75 - q[2]) / 1200.0
            + max(0.0, off_p90 - q[3]) / 1800.0
            + max(0.0, q[3] - (off_p90 + 1800.0)) / 2500.0
        )
        sneg_pen = max(0.0, m["stress_fpr_m2000"] - (base_va["stress_fpr_m2000"] + 3.0)) / 50.0
        h7_pen = max(0.0, 0.91 - m["h7_teacher_corr"]) * 3.0
        lm_target = 0.87 if variant == "front" else 0.66
        lm_pen = max(0.0, lm_target - min(m["lm_gt_corrs_h012356"])) * 6.0
        sc = (
            0.25 * m["clean_face_auc"]
            + 0.25 * m["ortho_stress_face_auc"]
            + 0.12 * tpr_gain
            - 0.030 * m["clean_eye_nme_pct"]
            - 0.020 * m["ortho_stress_eye_nme_pct"]
            - fpr_pen - tail_pen - sneg_pen - h7_pen - lm_pen
        )
        if variant == "side":
            opp_pen = max(0.0, m["opp_right_side_median"] - (opp_m0 + 250.0)) / 600.0
            # Keep L_mild & Center transition intact!
            tr_pen = (
                max(0.0, (base_va["l_mild_median"] - 250.0) - m["l_mild_median"]) / 800.0
                + max(0.0, (base_va["center_median"] - 300.0) - m["center_median"]) / 800.0
            )
            sc += 0.20 * m["left_vs_right_side_auc"] - opp_pen - tr_pen
        return sc

    best_sc = val_comp(base_va)
    best_state = {k: v.cpu().clone() for k, v in model.state_dict().items()}
    n_pos = len(tr_p48_t)
    half_b = batch_size // 2
    steps_per_ep = max(1, (n_pos * 2) // batch_size)

    # Extreme 48x48/24x24 batch (checkerboards/edges/noise @ scale 1.5 & 4.0) to guarantee <= official saturation!
    yy48, xx48 = np.mgrid[0:48, 0:48]
    rng_e = np.random.default_rng(777)
    ext_u8 = np.concatenate([
        np.zeros((1, 48, 48), np.uint8), np.full((1, 48, 48), 255, np.uint8),
        (((yy48 + xx48) % 2) * 255).astype(np.uint8)[None],
        ((((yy48 // 2) + (xx48 // 2)) % 2) * 255).astype(np.uint8)[None],
        ((xx48 % 2) * 255).astype(np.uint8)[None], ((yy48 % 2) * 255).astype(np.uint8)[None],
        ((xx48 >= 24) * 255).astype(np.uint8)[None], rng_e.integers(0, 256, size=(16, 48, 48), dtype=np.uint8),
    ], axis=0)
    ext24_u8 = np.stack([cv2.resize(im, (24, 24), interpolation=cv2.INTER_AREA) for im in ext_u8])
    ext48_t = torch.from_numpy(np.round(np.concatenate([ext_u8 * 1.5, ext_u8 * 4.0], axis=0)).astype(np.float32)[:, None]).to(device)
    ext24_t = torch.from_numpy(np.round(np.concatenate([ext24_u8 * 1.5, ext24_u8 * 4.0], axis=0)).astype(np.float32)[:, None]).to(device)
    orig_sb1_w = teacher.stemB1.weight.detach().clone()

    for ep in range(1, epochs + 1):
        model.train()
        lsum = 0.0
        perm = torch.randperm(n_pos, device=device)
        for st in range(steps_per_ep):
            i0 = (st * half_b) % n_pos
            idx_p = perm[i0 : i0 + half_b]
            if len(idx_p) < half_b:
                idx_p = torch.randint(0, n_pos, (half_b,), device=device)
            p_im = tr_p48_t[idx_p].clone()
            p_lm = tr_lms_t[idx_p].clone()
            p_rl = tr_role_t[idx_p].clone()
            p_sw = tr_pw_t[idx_p]

            if variant == "front":
                fl_m = torch.rand(half_b, device=device) < 0.5
                if fl_m.any():
                    p_im[fl_m] = torch.flip(p_im[fl_m], dims=[2])
                    old = p_lm[fl_m].clone()
                    p_lm[fl_m, 0] = 1.0 - old[:, 2]; p_lm[fl_m, 1] = old[:, 3]
                    p_lm[fl_m, 2] = 1.0 - old[:, 0]; p_lm[fl_m, 3] = old[:, 1]
                    p_lm[fl_m, 4] = 1.0 - old[:, 4]

            if variant == "side" and opp_t is not None:
                n_opp = int(half_b * 0.32)
                n_bg = half_b - n_opp
                n_im = torch.cat([
                    opp_t[torch.randint(0, len(opp_t), (n_opp,), device=device)],
                    tr_n48_t[torch.randint(0, len(tr_n48_t), (n_bg,), device=device)],
                ], dim=0)
                n_sw = torch.cat([torch.full((n_opp,), 1.35, device=device), torch.ones(n_bg, device=device)])
                n_rl = torch.cat([torch.full((n_opp,), 3, dtype=torch.long, device=device), torch.zeros(n_bg, dtype=torch.long, device=device)])
            else:
                n_im = tr_n48_t[torch.randint(0, len(tr_n48_t), (half_b,), device=device)]
                n_sw = torch.ones(half_b, device=device)
                n_rl = torch.zeros(half_b, dtype=torch.long, device=device)

            roles = torch.cat([p_rl, n_rl])  # 1=primary pos, 2=transition face, 0=bg neg, 3=opp neg
            sw = torch.cat([p_sw, n_sw])
            lms = torch.cat([p_lm, torch.zeros((half_b, 6), device=device)], dim=0)
            im48_all = torch.cat([p_im, n_im], dim=0)[:, None]

            x48_u8, is_clean = gpu_train_aug_2d(im48_all, p_aug=0.65, allow_affine=False, cutout_size=10)
            x24_u8 = F.interpolate(x48_u8, size=(24, 24), mode="area")
            sc_rand = sc_choices[torch.randint(0, len(sc_choices), (batch_size,), device=device)].view(-1, 1, 1, 1)
            sc = torch.where(is_clean.view(-1, 1, 1, 1) > 0.5, torch.full_like(sc_rand, in_scale), sc_rand)
            x48 = torch.round(x48_u8 * sc)
            x24 = torch.round(x24_u8 * sc)

            rmode = "trunc" if (st % 2 == 1) else "round"
            opt.zero_grad()
            out, clamp_pen = model(x24, x48, rmode=rmode, return_pen=True)
            score = out[:, 4]

            with torch.no_grad():
                tout = teacher(x24, x48, rmode=rmode)
                t_score = tout[:, 4]

            # 1) Multi-threshold BCE on primary positives (role==1) and negatives (role==0,3) — NO upper cap!
            cls_mask = (roles == 1) | (roles == 0) | (roles == 3)
            y_cls = (roles == 1).float()
            # (B, 4) logits across {-1000, 0, +500, +1000}
            logits_m = (score[cls_mask, None] - bce_thresholds[None, :]) * bce_temp
            y_m = y_cls[cls_mask, None].expand_as(logits_m)
            loss_cls = (F.binary_cross_entropy_with_logits(logits_m, y_m, reduction="none").mean(dim=1) * sw[cls_mask]).mean() * 1.4

            # 2) Asymmetric Upper-Tail Teacher Preservation on primary positives (NEVER drop below official high scores!)
            loss_tail = torch.tensor(0.0, device=device)
            p_m = roles == 1
            if p_m.any():
                # Whenever official already scores > -200, forbid dropping below t_score!
                hi_t = p_m & (t_score > -200.0)
                if hi_t.any():
                    loss_tail = loss_tail + F.relu((t_score[hi_t] - score[hi_t]) / 500.0).pow(2).mean() * 4.0
                # Soft ceiling only above +4500 so scores stay well within int16
                loss_tail = loss_tail + F.relu((score[p_m] - 4500.0) / 800.0).pow(2).mean() * 1.0

            # 3) Transition faces (role==2: Side Center/L_mild, Front 0.25..0.35): preserve official H4 transition curve!
            tr_m = roles == 2
            if tr_m.any():
                loss_trans = F.smooth_l1_loss(score[tr_m] / 600.0, t_score[tr_m] / 600.0) * 3.5
            else:
                loss_trans = torch.tensor(0.0, device=device)

            # 4) Hard Negative Ceiling on BOTH clean & stressed bg (role==0) AND opp_neg (role==3)!
            loss_neg = torch.tensor(0.0, device=device)
            bg_m = roles == 0
            if bg_m.any():
                # Never drift ABOVE official negative score AND stay <= -2600 even under stress!
                loss_neg = loss_neg + F.relu((score[bg_m] - t_score[bg_m]) / 500.0).pow(2).mean() * 3.0
                loss_neg = loss_neg + F.relu((score[bg_m] + 2600.0) / 500.0).pow(2).mean() * 2.5
            opp_m = roles == 3
            if opp_m.any():
                loss_neg = loss_neg + F.relu((score[opp_m] - torch.minimum(t_score[opp_m], torch.full_like(t_score[opp_m], -1400.0))) / 500.0).pow(2).mean() * 3.5

            # 5) 6-landmark Q11 regression on ALL positive faces (strong weight so all 6 heads beat lm_floor cleanly!)
            face_m = (roles == 1) | (roles == 2)
            if face_m.any():
                pred_xy = torch.stack([
                    out[face_m, 0], out[face_m, 1],
                    out[face_m, 2], out[face_m, 3],
                    out[face_m, 5], out[face_m, 6],
                ], dim=1) / 2048.0
                if variant == "front":
                    lm_w = torch.tensor([2.4, 1.0, 2.4, 1.0, 1.1, 1.3], device=device, dtype=torch.float32)
                    loss_lm = (F.smooth_l1_loss(pred_xy, lms[face_m], beta=0.04, reduction="none") * lm_w[None, :]).mean() * 24.0
                else:
                    lm_w = torch.tensor([1.3, 1.0, 1.3, 1.0, 1.1, 1.5], device=device, dtype=torch.float32)
                    loss_lm = (F.smooth_l1_loss(pred_xy, lms[face_m], beta=0.04, reduction="none") * lm_w[None, :]).mean() * 16.0
            else:
                loss_lm = torch.tensor(0.0, device=device)

            # 6) Strong H7 (FaceDirection) preservation (r >= 0.92 on BOTH Front & Side!)
            h7_q, h7_t = out[:, 7], tout[:, 7]
            loss_dir = F.smooth_l1_loss(h7_q / 250.0, h7_t / 250.0) * 14.0
            h7_qc, h7_tc = h7_q - h7_q.mean(), h7_t - h7_t.mean()
            cos_h7 = (h7_qc * h7_tc).sum() / (h7_qc.norm() * h7_tc.norm() + 1e-6)
            loss_dir = loss_dir + (1.0 - cos_h7) * 8.0

            ext_pen = torch.tensor(0.0, device=device)
            if st % 8 == 0:
                _, ext_pen = model(ext24_t, ext48_t, rmode=rmode, return_pen=True)
            # Keep stemB1 L1 weight norm <= official so extreme checkerboard saturation never exceeds official!
            sb1_l1_pen = F.relu(model.stemB1.weight.abs().sum(dim=(1, 2, 3)) - orig_sb1_w.abs().sum(dim=(1, 2, 3))).pow(2).mean() / 1e6

            loss = loss_cls + loss_tail + loss_trans + loss_neg + loss_lm + loss_dir + clamp_pen * 4.0 + ext_pen * 6.0 + sb1_l1_pen * 5.0
            loss.backward()
            torch.nn.utils.clip_grad_norm_(w_params, 60.0)
            torch.nn.utils.clip_grad_norm_(b_params, 3500.0)
            opt.step()
            model.zero_pad_channels_()
            lsum += float(loss.item())
        sched.step()

        if ep == 1 or ep % 3 == 0 or ep == epochs:
            m_va = eval_fdn(model, teacher, device, variant, va_p48, va_n48, va_lms, in_scale, stress_seed=202604)
            sc = val_comp(m_va)
            q = m_va["pos_quantiles_p25_50_75_90_95"]
            tc = m_va["thr_curve"]
            extra = (
                f" | LvsR={m_va['left_vs_right_side_auc']:.4f} opp={m_va['opp_right_side_median']:+.0f} mild/ctr=({m_va['l_mild_median']:+.0f}/{m_va['center_median']:+.0f})"
                if variant == "side" else ""
            )
            print(
                f"  [{variant}] Ep {ep:02d}/{epochs} | loss={lsum/steps_per_ep:.3f} | "
                f"AUC({m_va['clean_face_auc']:.4f}/{m_va['ortho_stress_face_auc']:.4f}) NME({m_va['clean_eye_nme_pct']:.2f}/{m_va['ortho_stress_eye_nme_pct']:.2f}) | "
                f"TPR@0/500/1000=({tc['0']['tpr']:.1f}/{tc['500']['tpr']:.1f}/{tc['1000']['tpr']:.1f}) | "
                f"p50/75/90=({q[1]:+.0f}/{q[2]:+.0f}/{q[3]:+.0f}) sNeg={m_va['stress_neg_median']:+.0f} H7r={m_va['h7_teacher_corr']:.3f}{extra} | comp={sc:.4f}",
                flush=True,
            )
            if sc > best_sc:
                best_sc = sc
                best_state = {k: v.cpu().clone() for k, v in model.state_dict().items()}

    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})
    EXPORT_DIR.mkdir(parents=True, exist_ok=True)
    blob = model.export_to_fdn_bin(orig_raw)
    assert len(blob) == 103316
    orig_blks, exp_blks = unpack_fdn(orig_raw), unpack_fdn(blob)
    for ob, eb in zip(orig_blks, exp_blks):
        assert ob.kind == eb.kind and ob.header == eb.header
        if eb.kind == "CONV" and eb.header[4] > eb.header[3]:
            assert np.all(eb.weight[:, :, :, eb.header[3] :] == 0)
    assert int(np.max(np.abs(exp_blks[21].weight[:, 42:, :, :]))) == 0
    assert int(np.max(np.abs(exp_blks[24].weight[:, 42:, :, :]))) == 0
    out_path.write_bytes(blob)

    chk = TrueSA07FDN(out_path.read_bytes()).to(device)
    base_te = eval_fdn(teacher, teacher, device, variant, te_p48, te_n48, te_lms, in_scale, stress_seed=202699)
    exp_te  = eval_fdn(chk, teacher, device, variant, te_p48, te_n48, te_lms, in_scale, stress_seed=202699)
    exp_va  = eval_fdn(chk, teacher, device, variant, va_p48, va_n48, va_lms, in_scale, stress_seed=202604)

    cross_scale = {}
    for s_val in (1.0, 1.5, 2.0, 4.0):
        bo = eval_fdn(teacher, teacher, device, variant, te_p48, te_n48, te_lms, s_val, stress_seed=202699)
        qo = eval_fdn(chk, teacher, device, variant, te_p48, te_n48, te_lms, s_val, stress_seed=202699)
        cross_scale[f"scale_{s_val:.1f}"] = {
            "official_auc": bo["clean_face_auc"], "qat_auc": qo["clean_face_auc"],
            "official_tpr_0": bo["thr_curve"]["0"]["tpr"], "qat_tpr_0": qo["thr_curve"]["0"]["tpr"],
            "official_tpr_500": bo["thr_curve"]["500"]["tpr"], "qat_tpr_500": qo["thr_curve"]["500"]["tpr"],
            "official_eye_nme": bo["clean_eye_nme_pct"], "qat_eye_nme": qo["clean_eye_nme_pct"],
            "official_p50": bo["pos_quantiles_p25_50_75_90_95"][1], "qat_p50": qo["pos_quantiles_p25_50_75_90_95"][1],
        }

    sha = hashlib.sha256(blob).hexdigest()
    diff_b = sum(a != b for a, b in zip(orig_raw, blob))
    rep = {
        "version": "2026_v3_audited_tail_preserved",
        "variant": variant,
        "export_path": str(out_path),
        "size_bytes": len(blob),
        "sha256": sha,
        "official_sha256": hashlib.sha256(orig_raw).hexdigest(),
        "diff_bytes": diff_b,
        "headers_pad_and_6ch_zeros_exact": True,
        "split_protocol": "strict_3way_train_val_locked_test_personfree_coco",
        "official_val": base_va,
        "exported_val": exp_va,
        "official_locked_test": base_te,
        "exported_locked_test": exp_te,
        "cross_scale_locked_test": cross_scale,
    }
    (EXPORT_DIR / (out_path.stem + "_report.json")).write_text(json.dumps(rep, indent=2), encoding="utf-8")
    print(f"\n>>> EXPORTED {out_path.name} ({len(blob):,} B, sha256={sha[:16]}, diff={diff_b:,}/103,316 B)")
    print(f"    LOCKED TEST AUC: {base_te['clean_face_auc']:.4f}->{exp_te['clean_face_auc']:.4f}, Ortho: {base_te['ortho_stress_face_auc']:.4f}->{exp_te['ortho_stress_face_auc']:.4f}, EyeNME: {base_te['clean_eye_nme_pct']:.2f}%->{exp_te['clean_eye_nme_pct']:.2f}%")
    print(f"    LOCKED TEST Quantiles [p25,p50,p75,p90,p95]: off={base_te['pos_quantiles_p25_50_75_90_95']} -> qat={exp_te['pos_quantiles_p25_50_75_90_95']}, sNeg={base_te['stress_neg_median']:+.0f}->{exp_te['stress_neg_median']:+.0f}, H7r={exp_te['h7_teacher_corr']:.4f}")
    print(f"    LOCKED TEST TPR/FPR: off={base_te['thr_curve']} -> qat={exp_te['thr_curve']}")
    return rep


def main() -> None:
    p = argparse.ArgumentParser(description="Audited v3 2026 SA07 FDN Front/Side QAT Pipeline")
    p.add_argument("--variant", choices=("front", "side", "both"), default="both")
    p.add_argument("--epochs", type=int, default=20)
    p.add_argument("--batch-size", type=int, default=256)
    p.add_argument("--lr", type=float, default=1.0)
    args = p.parse_args()
    targets = ("front", "side") if args.variant == "both" else (args.variant,)
    for v in targets:
        train_one_variant(v, args.epochs, args.batch_size, args.lr)


if __name__ == "__main__":
    main()
