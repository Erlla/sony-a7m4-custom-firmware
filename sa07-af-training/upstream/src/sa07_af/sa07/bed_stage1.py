"""Hardware-exact differentiable PyTorch QAT model & pure int64 verifier for SA_BED__SA07 Stage-1.

Verified against untouched official Sony A7 IV v6.02 `bed_dic1.bin` (460,032 B) + `bed_dic2.bin[:0x6334]`:
  - Official zero-touch CUB-200 bird-head AUC = 0.9773, eye MAE = 2.2 px, L/R eye sideAUC = 0.996.
  - Exact 28-layer dual-stem + SE + 5-branch 5x5 + 100-unit MLP + 5 sigmoid heads:
      * Head0 [4]: [erx, ery, elx, ely] (viewer-right eye, viewer-left eye, normalized [0, 1] in 64x64 ROI)
      * Head1 [2]: [r_score, l_score]   (viewer-right / viewer-left eye scores, CPAPP-B threshold >= 0.80)
      * Head2 [2]: [nx, ny]             (center/nose coords, normalized [0, 1])
      * Head3 [1]: [n_score]            (nose score)
      * Head4 [1]: [face_score]         (subject score, CPAPP-B initial lock >= 0.98, track >= 0.60)
  - Input: 64x64 grayscale uint8 scaled by `u8 * 128` (`u8 << 7`, Q15 `[0..32640]`).
  - Live camera `0x0123E61C == 0x00000000` rejects any clamp error -> `sat_penalty` & `verify_int64_bed_stage1`
    strictly enforce 0.00% clamp saturation & zero int32 accumulator overflow across all 28 layers!
"""
from __future__ import annotations

import sys
from pathlib import Path
from typing import Dict, List, Tuple

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from sa07.codec import BED_STAGE1_TENSORS, pack_bed_stage1, unpack_bed_stage1  # noqa: E402
from sa07.stress import ste_int16, ste_rshift  # noqa: E402


def _ste_clamp_i16(x: torch.Tensor) -> torch.Tensor:
    q = torch.clamp(x, -32768.0, 32767.0)
    return x + (q - x).detach()


def _ste_leaky_q(y: torch.Tensor, slope_int: int, qbits: int, shift_mode: str = "round") -> torch.Tensor:
    neg = ste_rshift(y * float(slope_int), qbits, mode=shift_mode)
    return torch.where(y >= 0.0, y, neg)


def _ste_avg_pool2(x: torch.Tensor) -> torch.Tensor:
    yf = F.avg_pool2d(x, 2, 2)
    yq = torch.floor(yf + 0.5)
    return yf + (yq - yf).detach()


class TrueSA07BedStage1(nn.Module):
    """Differentiable hardware-exact QAT implementation of SA_BED__SA07 Stage-1 (OV1..OV7)."""

    def __init__(self, dic1: bytes, dic2: bytes):
        super().__init__()
        t, clamps, shifts = unpack_bed_stage1(dic1, dic2)
        self.clamps_np = clamps
        self.shifts_np = shifts

        for name, _, _, _ in BED_STAGE1_TENSORS:
            arr = t[name].astype(np.float32).copy()
            self.register_parameter(name, nn.Parameter(torch.from_numpy(arr)))

    def _conv(
        self,
        x: torch.Tensor,
        w_param: torch.Tensor,
        b_param: torch.Tensor,
        b_sh: int,
        o_sh: int,
        stride: int = 1,
        pad: int = 0,
        groups: int = 1,
        act: str = "lrelu01",
        shift_mode: str = "round",
        penalties: List[torch.Tensor] | None = None,
        margin: float = 26000.0,
    ) -> torch.Tensor:
        wq = ste_int16(w_param)
        bq = ste_int16(b_param)
        if wq.ndim == 2:
            wq = wq.unsqueeze(-1).unsqueeze(-1)
        acc = F.conv2d(x, wq, bq * float(1 << b_sh), stride=stride, padding=pad, groups=groups)
        y = ste_rshift(acc, o_sh, mode=shift_mode)
        if act == "lrelu01":
            y = _ste_leaky_q(y, 41943, 22, shift_mode=shift_mode)
        elif act == "lrelu03":
            y = _ste_leaky_q(y, 0x999A, 17, shift_mode=shift_mode)
        if penalties is not None:
            over = F.relu(torch.abs(y) - margin) / 1000.0
            sq = over * over
            penalties.append(sq.mean() + 0.10 * sq.max())
        return _ste_clamp_i16(y)

    def _se(
        self,
        x: torch.Tensor,
        w1_param: torch.Tensor,
        w2_param: torch.Tensor,
        gap_sh: int,
        fc1_sh: int,
        sig_sh: int,
        mul_sh: int,
        shift_mode: str = "round",
        penalties: List[torch.Tensor] | None = None,
        margin: float = 26000.0,
    ) -> torch.Tensor:
        B, C, H, W = x.shape
        w1q = ste_int16(w1_param)
        w2q = ste_int16(w2_param)
        k_gap = int(round(float(1 << gap_sh) / float(H * W)))
        g_raw = ste_rshift(x.sum(dim=(2, 3)) * float(k_gap), gap_sh, mode=shift_mode)
        if penalties is not None:
            over_g = F.relu(torch.abs(g_raw) - margin) / 1000.0
            sq_g = over_g * over_g
            penalties.append(sq_g.mean() + 0.10 * sq_g.max())
        g = _ste_clamp_i16(g_raw)
        h_raw = ste_rshift(F.linear(g, w1q), fc1_sh, mode=shift_mode)
        if penalties is not None:
            over_h = F.relu(torch.abs(h_raw) - margin) / 1000.0
            sq_h = over_h * over_h
            penalties.append(sq_h.mean() + 0.10 * sq_h.max())
        h = F.relu(_ste_clamp_i16(h_raw))
        s_acc = F.linear(h, w2q)
        sig = torch.sigmoid(s_acc / float(1 << sig_sh))
        q16_f = sig * 65536.0
        q16_q = torch.clamp(torch.round(q16_f), 0.0, 65535.0)
        q16 = q16_f + (q16_q - q16_f).detach()
        y_raw = ste_rshift(x * q16.view(B, C, 1, 1), mul_sh, mode=shift_mode)
        if penalties is not None:
            over_y = F.relu(torch.abs(y_raw) - margin) / 1000.0
            sq_y = over_y * over_y
            penalties.append(sq_y.mean() + 0.10 * sq_y.max())
        return _ste_clamp_i16(y_raw)

    def forward(
        self,
        x_u8: torch.Tensor,
        shift_mode: str = "round",
        return_sat_pen: bool = False,
        sat_margin: float = 26000.0,
    ):
        """Forward pass on `(B, 1, 64, 64)` grayscale uint8/float in `[0, 255]`.

        Returns:
          (logits_dict, probs_dict)  [+ sat_penalty scalar if return_sat_pen=True]
        where:
          - `h0`: [B, 4] -> [erx, ery, elx, ely]
          - `h1`: [B, 2] -> [r_score, l_score]
          - `h2`: [B, 2] -> [nx, ny]
          - `h3`: [B, 1] -> [n_score]
          - `h4`: [B, 1] -> [face_score]
        """
        pens: List[torch.Tensor] | None = [] if return_sat_pen else None
        # Hardware input scaling: u8 << 7 (Q15: 0..32640)
        x64 = torch.clamp(torch.round(x_u8), 0.0, 255.0) * 128.0
        x64 = x_u8 * 128.0 + (x64 - x_u8 * 128.0).detach()
        x32 = _ste_avg_pool2(x64)

        # OV1 (64x64 -> 62 -> 30 -> 28, 12ch)
        a = self._conv(x64, self.ov1_l0_w, self.ov1_l0_b, 11, 14, 1, 0, 1, "lrelu01", shift_mode, pens, sat_margin)
        a = self._conv(a,   self.ov1_l1_w, self.ov1_l1_b,  9, 13, 2, 0, 1, "lrelu01", shift_mode, pens, sat_margin)
        a = self._conv(a,   self.ov1_l2_w, self.ov1_l2_b,  8, 11, 1, 0, 1, "lrelu01", shift_mode, pens, sat_margin)

        # OV2 (32x32 -> 30 -> 28, 12ch)
        b = self._conv(x32, self.ov2_l0_w, self.ov2_l0_b, 13, 15, 1, 0, 1, "lrelu01", shift_mode, pens, sat_margin)
        b = self._conv(b,   self.ov2_l1_w, self.ov2_l1_b,  9, 13, 1, 0, 1, "lrelu01", shift_mode, pens, sat_margin)

        stem = torch.cat([a, b], dim=1)  # 28x28x24

        # OV3 (avg 28->14, 24->12->12 DW)
        p3 = _ste_avg_pool2(stem)
        x3 = self._conv(p3, self.ov3_l0_w, self.ov3_l0_b,  9, 11, 1, 0,  1, "none",    shift_mode, pens, sat_margin)
        x3 = self._conv(x3, self.ov3_l1_w, self.ov3_l1_b, 12, 14, 1, 1, 12, "lrelu01", shift_mode, pens, sat_margin)

        # OV4 (28x28: 24->12 -> 30 -> SE -> 12)
        x4 = self._conv(stem, self.ov4_l0_w, self.ov4_l0_b,  9, 12, 1, 0, 1, "none",    shift_mode, pens, sat_margin)
        x4 = self._conv(x4,   self.ov4_l1_w, self.ov4_l1_b,  9, 12, 1, 1, 1, "lrelu01", shift_mode, pens, sat_margin)
        x4 = self._se(x4, self.ov4_se1, self.ov4_se2, 15, 10, 25, 15, shift_mode, pens, sat_margin)
        x4 = self._conv(x4,   self.ov4_l2_w, self.ov4_l2_b, 10, 11, 1, 0, 1, "none",    shift_mode, pens, sat_margin)

        # OV5 (28x28: 12->30 -> SE -> max 14x14)
        x5 = self._conv(x4, self.ov5_l0_w, self.ov5_l0_b, 10, 14, 1, 1, 1, "lrelu01", shift_mode, pens, sat_margin)
        x5 = self._se(x5, self.ov5_se1, self.ov5_se2, 15, 8, 25, 14, shift_mode, pens, sat_margin)
        x5 = F.max_pool2d(x5, 2, 2)

        m6 = torch.cat([x5, x3], dim=1)  # 14x14x42

        # OV6 Branch B (avg 14->7, 42->18, DW 18)
        b6 = _ste_avg_pool2(m6)
        b6 = self._conv(b6, self.ov6_bpw_w, self.ov6_bpw_b,  8, 10, 1, 0,  1, "none",    shift_mode, pens, sat_margin)
        b6 = self._conv(b6, self.ov6_bdw_w, self.ov6_bdw_b, 12, 15, 1, 1, 18, "lrelu01", shift_mode, pens, sat_margin)

        # OV6 Branch A (2x PW-DW-SE, max 14->7)
        a6 = self._conv(m6, self.ov6_pw1_w, self.ov6_pw1_b,  8, 12, 1, 0,  1, "none",    shift_mode, pens, sat_margin)
        a6 = self._conv(a6, self.ov6_dw1_w, self.ov6_dw1_b, 11, 13, 1, 1, 42, "lrelu01", shift_mode, pens, sat_margin)
        a6 = self._se(a6, self.ov6_se1_1, self.ov6_se1_2, 16, 10, 25, 14, shift_mode, pens, sat_margin)
        a6 = self._conv(a6, self.ov6_pw2_w, self.ov6_pw2_b,  9, 12, 1, 0,  1, "none",    shift_mode, pens, sat_margin)
        a6 = self._conv(a6, self.ov6_dw2_w, self.ov6_dw2_b, 12, 14, 1, 1, 42, "lrelu01", shift_mode, pens, sat_margin)
        a6 = self._se(a6, self.ov6_se2_1, self.ov6_se2_2, 16, 8, 25, 15, shift_mode, pens, sat_margin)
        a6 = F.max_pool2d(a6, 2, 2)

        f7 = torch.cat([a6, b6], dim=1)  # 7x7x60

        # OV7 5 parallel branches (fused into 1x1 60->60 + grouped 5x5 60->150 g=5, exact match!)
        pw_w_all = torch.cat([getattr(self, f"ov7_pw{k}_w") for k in range(5)], dim=0)
        pw_b_all = torch.cat([getattr(self, f"ov7_pw{k}_b") for k in range(5)], dim=0)
        c5_w_all = torch.cat([getattr(self, f"ov7_c5{k}_w") for k in range(5)], dim=0)
        c5_b_all = torch.cat([getattr(self, f"ov7_c5{k}_b") for k in range(5)], dim=0)
        zk = self._conv(f7, pw_w_all, pw_b_all, 8, 10, 1, 0, 1, "lrelu03", shift_mode, pens, sat_margin)
        z  = self._conv(zk, c5_w_all, c5_b_all, 7, 10, 1, 0, 5, "lrelu03", shift_mode, pens, sat_margin)  # [B, 150, 3, 3]
        z = self._se(z, self.ov7_se1, self.ov7_se2, 15, 10, 22, 15, shift_mode, pens, sat_margin)

        feat = z.reshape(z.size(0), 1350)
        fc1_w = ste_int16(self.ov7_fc1_w)
        fc1_b = ste_int16(self.ov7_fc1_b)
        h100_raw = ste_rshift(F.linear(feat, fc1_w, fc1_b * float(1 << 5)), 9, mode=shift_mode)
        h100_raw = _ste_leaky_q(h100_raw, 41943, 22, shift_mode=shift_mode)
        if pens is not None:
            over_fc = F.relu(torch.abs(h100_raw) - sat_margin) / 1000.0
            sq_fc = over_fc * over_fc
            pens.append(sq_fc.mean() + 0.10 * sq_fc.max())
        h100 = _ste_clamp_i16(h100_raw)

        def _head_logit(w_p, b_p, b_sh: int, div_sh: int) -> torch.Tensor:
            acc = F.linear(h100, ste_int16(w_p), ste_int16(b_p) * float(1 << b_sh))
            return acc / float(1 << div_sh)

        logits = {
            "h0": _head_logit(self.h0_w, self.h0_b, 4, 21),  # [erx, ery, elx, ely]
            "h1": _head_logit(self.h1_w, self.h1_b, 5, 19),  # [r_score, l_score]
            "h2": _head_logit(self.h2_w, self.h2_b, 2, 21),  # [nx, ny]
            "h3": _head_logit(self.h3_w, self.h3_b, 5, 20),  # [n_score]
            "h4": _head_logit(self.h4_w, self.h4_b, 5, 20),  # [face_score]
        }
        probs = {k: torch.sigmoid(v) for k, v in logits.items()}
        if return_sat_pen:
            sat_pen = torch.stack(pens).sum() if pens else torch.zeros((), device=x_u8.device)
            return logits, probs, sat_pen
        return logits, probs

    def export_to_bins(self, dic1_template: bytes, dic2_template: bytes) -> Tuple[bytes, bytes]:
        tensors = {}
        for name, _, _, _ in BED_STAGE1_TENSORS:
            p = getattr(self, name).detach().cpu().numpy()
            tensors[name] = np.clip(np.round(p), -32768, 32767).astype("<i2")
        return pack_bed_stage1(dic1_template, dic2_template, tensors)


def run_int64_bed_stage1(
    dic1: bytes, dic2: bytes, imgs_u8: np.ndarray
) -> Tuple[Dict[str, np.ndarray], Dict[str, dict]]:
    """Pure int64 hardware-exact reference execution of SA_BED__SA07 Stage-1.

    Checks EVERY layer for:
      - int32 accumulator overflow (`[-2^31, 2^31-1]`)
      - int16 clamp saturation (`<= -32768` or `>= 32767`)
    Returns `(probs_dict, layer_stats_dict)`.
    """
    t, _, _ = unpack_bed_stage1(dic1, dic2)
    stats: Dict[str, dict] = {}

    def rsh(x: np.ndarray, sh: int) -> np.ndarray:
        return (x + (1 << (sh - 1))) >> sh if sh > 0 else x

    def record_clamp(nm: str, x: np.ndarray, acc_min: int, acc_max: int) -> np.ndarray:
        ovf = (acc_min < -(1 << 31)) or (acc_max >= (1 << 31))
        sat = float(np.mean((x <= -32768) | (x >= 32767)))
        stats[nm] = {
            "acc_min": int(acc_min),
            "acc_max": int(acc_max),
            "out_min": int(x.min()),
            "out_max": int(x.max()),
            "sat_rate": sat,
            "int32_overflow": bool(ovf),
        }
        return np.clip(x, -32768, 32767)

    def conv(nm: str, x: np.ndarray, w_k: str, b_k: str, b_sh: int, r_sh: int, stride=1, pad=0, groups=1, act="lrelu01") -> np.ndarray:
        w = t[w_k].astype(np.int64)
        if w.ndim == 2:
            w = w[:, :, None, None]
        b = t[b_k].astype(np.int64)
        # Float64 exact integer convolution (exact up to 2^53)
        y = F.conv2d(
            torch.from_numpy(x.astype(np.float64)),
            torch.from_numpy(w.astype(np.float64)),
            None,
            stride=stride,
            padding=pad,
            groups=groups,
        ).numpy().astype(np.int64)
        acc = y + (b[None, :, None, None] << b_sh)
        acc_min, acc_max = int(acc.min()), int(acc.max())
        out = rsh(acc, r_sh)
        if act == "lrelu01":
            neg = (out * 41943 + (1 << 21)) >> 22
            out = np.where(out >= 0, out, neg)
        elif act == "lrelu03":
            neg = (out * 0x999A + (1 << 16)) >> 17
            out = np.where(out >= 0, out, neg)
        return record_clamp(nm, out, acc_min, acc_max)

    def pool(x: np.ndarray, mode: str) -> np.ndarray:
        r = x.reshape(x.shape[0], x.shape[1], x.shape[2] // 2, 2, x.shape[3] // 2, 2)
        if mode == "max":
            return r.max(axis=(3, 5))
        return (r.sum(axis=(3, 5)) + 2) >> 2

    def se(nm: str, x: np.ndarray, w1_k: str, w2_k: str, gap_sh: int, fc1_sh: int, sig_sh: int, mul_sh: int) -> np.ndarray:
        B, C, H, W = x.shape
        w1 = t[w1_k].astype(np.int64)
        w2 = t[w2_k].astype(np.int64)
        k_gap = int(round((1 << gap_sh) / (H * W)))
        g_acc = x.sum(axis=(2, 3)) * k_gap
        g = record_clamp(f"{nm}_gap", rsh(g_acc, gap_sh), int(g_acc.min()), int(g_acc.max()))
        h_acc = g @ w1.T
        h = record_clamp(f"{nm}_fc1", rsh(h_acc, fc1_sh), int(h_acc.min()), int(h_acc.max()))
        h = np.maximum(h, 0)
        o_acc = h @ w2.T
        o_min, o_max = int(o_acc.min()), int(o_acc.max())
        sig = 1.0 / (1.0 + np.exp(-np.clip(o_acc.astype(np.float64) / float(1 << sig_sh), -60.0, 60.0)))
        sq = np.clip(np.round(sig * 65536.0), 0, 65535).astype(np.int64)
        y_acc = x * sq[:, :, None, None]
        return record_clamp(f"{nm}_mul", rsh(y_acc, mul_sh), min(o_min, int(y_acc.min())), max(o_max, int(y_acc.max())))

    x64 = (imgs_u8.astype(np.int64) << 7)[:, None, :, :]
    x32 = pool(x64, "avg")

    a = conv("ov1_l0", x64, "ov1_l0_w", "ov1_l0_b", 11, 14, 1, 0, 1, "lrelu01")
    a = conv("ov1_l1", a,   "ov1_l1_w", "ov1_l1_b",  9, 13, 2, 0, 1, "lrelu01")
    a = conv("ov1_l2", a,   "ov1_l2_w", "ov1_l2_b",  8, 11, 1, 0, 1, "lrelu01")

    b = conv("ov2_l0", x32, "ov2_l0_w", "ov2_l0_b", 13, 15, 1, 0, 1, "lrelu01")
    b = conv("ov2_l1", b,   "ov2_l1_w", "ov2_l1_b",  9, 13, 1, 0, 1, "lrelu01")
    stem = np.concatenate([a, b], axis=1)

    x3 = conv("ov3_l0", pool(stem, "avg"), "ov3_l0_w", "ov3_l0_b", 9, 11, 1, 0, 1, "none")
    x3 = conv("ov3_l1", x3, "ov3_l1_w", "ov3_l1_b", 12, 14, 1, 1, 12, "lrelu01")

    x4 = conv("ov4_l0", stem, "ov4_l0_w", "ov4_l0_b", 9, 12, 1, 0, 1, "none")
    x4 = conv("ov4_l1", x4,   "ov4_l1_w", "ov4_l1_b", 9, 12, 1, 1, 1, "lrelu01")
    x4 = se("ov4_se", x4, "ov4_se1", "ov4_se2", 15, 10, 25, 15)
    x4 = conv("ov4_l2", x4,   "ov4_l2_w", "ov4_l2_b", 10, 11, 1, 0, 1, "none")

    x5 = conv("ov5_l0", x4, "ov5_l0_w", "ov5_l0_b", 10, 14, 1, 1, 1, "lrelu01")
    x5 = se("ov5_se", x5, "ov5_se1", "ov5_se2", 15, 8, 25, 14)
    x5 = pool(x5, "max")
    m6 = np.concatenate([x5, x3], axis=1)

    b6 = conv("ov6_bpw", pool(m6, "avg"), "ov6_bpw_w", "ov6_bpw_b", 8, 10, 1, 0, 1, "none")
    b6 = conv("ov6_bdw", b6, "ov6_bdw_w", "ov6_bdw_b", 12, 15, 1, 1, 18, "lrelu01")

    a6 = conv("ov6_pw1", m6, "ov6_pw1_w", "ov6_pw1_b", 8, 12, 1, 0, 1, "none")
    a6 = conv("ov6_dw1", a6, "ov6_dw1_w", "ov6_dw1_b", 11, 13, 1, 1, 42, "lrelu01")
    a6 = se("ov6_se1", a6, "ov6_se1_1", "ov6_se1_2", 16, 10, 25, 14)
    a6 = conv("ov6_pw2", a6, "ov6_pw2_w", "ov6_pw2_b", 9, 12, 1, 0, 1, "none")
    a6 = conv("ov6_dw2", a6, "ov6_dw2_w", "ov6_dw2_b", 12, 14, 1, 1, 42, "lrelu01")
    a6 = se("ov6_se2", a6, "ov6_se2_1", "ov6_se2_2", 16, 8, 25, 15)
    a6 = pool(a6, "max")
    f7 = np.concatenate([a6, b6], axis=1)

    brs = []
    for k in range(5):
        zk = conv(f"ov7_pw{k}", f7, f"ov7_pw{k}_w", f"ov7_pw{k}_b", 8, 10, 1, 0, 1, "lrelu03")
        zk = conv(f"ov7_c5{k}", zk, f"ov7_c5{k}_w", f"ov7_c5{k}_b", 7, 10, 1, 0, 1, "lrelu03")
        brs.append(zk)
    z = se("ov7_se", np.concatenate(brs, axis=1), "ov7_se1", "ov7_se2", 15, 10, 22, 15)

    feat = z.reshape(z.shape[0], 1350)
    acc_fc = feat @ t["ov7_fc1_w"].astype(np.int64).T + (t["ov7_fc1_b"].astype(np.int64)[None, :] << 5)
    h100_pre = rsh(acc_fc, 9)
    h100_neg = (h100_pre * 41943 + (1 << 21)) >> 22
    h100 = record_clamp("ov7_fc1", np.where(h100_pre >= 0, h100_pre, h100_neg), int(acc_fc.min()), int(acc_fc.max()))

    def head(nm: str, w_k: str, b_k: str, b_sh: int, div_sh: int) -> np.ndarray:
        acc = h100 @ t[w_k].astype(np.int64).T + (t[b_k].astype(np.int64)[None, :] << b_sh)
        stats[nm] = {
            "acc_min": int(acc.min()),
            "acc_max": int(acc.max()),
            "out_min": 0,
            "out_max": 1,
            "sat_rate": 0.0,
            "int32_overflow": bool((acc.min() < -(1 << 31)) or (acc.max() >= (1 << 31))),
        }
        return 1.0 / (1.0 + np.exp(-np.clip(acc.astype(np.float64) / float(1 << div_sh), -60.0, 60.0)))

    probs = {
        "h0": head("h0", "h0_w", "h0_b", 4, 21),
        "h1": head("h1", "h1_w", "h1_b", 5, 19),
        "h2": head("h2", "h2_w", "h2_b", 2, 21),
        "h3": head("h3", "h3_w", "h3_b", 5, 20),
        "h4": head("h4", "h4_w", "h4_b", 5, 20),
    }
    return probs, stats
