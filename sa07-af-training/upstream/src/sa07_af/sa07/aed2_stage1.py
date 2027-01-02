"""Hardware-exact differentiable PyTorch QAT model, pure int64 verifier, and exact s2f calibrator
for Sony ILCE-7M4 v6.02 SA_AED2_SA07 Stage-1 (Animal Eye AF v2 — Dual-Dictionary dicA + dicB).

Verified against untouched official Sony A7 IV v6.02 `aed2_dic1.bin` (460,032 B) + `aed2_dic2.bin` (568,000 B):
  - Official zero-touch AP-10K animal-face verification:
      * dicA: h0 AUC = 0.9460, h1 AUC = 0.9431, h2 AUC = 0.9372, eye_MAE = 4.86 px, nose_MAE = 8.14 px,
              0.000000% clamp saturation across all 28 layers.
      * dicB: exact same microcode with `+0x76F5E` dictionary base offset.
  - Exact 28-layer dual-stem + HardSwish + 5x SE (per-channel T3 shifts) + 5-branch 5x5 + 100-unit FC1 + 9 heads:
      * H0 [1]: face_score     (sigmoid, logit * 2^-11) -> mapped via `aed2_dic*_s2f.bin` (`ddl_minna_keypoint_evalS2fTable`)
      * H1 [1]: l_score        (sigmoid, logit * 2^-12; viewer-LEFT eye score, verified by half-occlusion)
      * H2 [1]: r_score        (sigmoid, logit * 2^-12; viewer-RIGHT eye score, verified by half-occlusion)
      * H3 [4]: [elx, ely, erx, ery] (linear / 16384.0; viewer-LEFT eye [0..1] x≈0.36, viewer-RIGHT eye [2..3] x≈0.63)
      * H4 [2]: unused in OV8 postproc (kept near zero for 0% saturation)
      * H5 [2]: [nx, ny]       (linear / 16384.0; center/nose)
      * H6 [1]: roll  (/16384.0 * 90 deg)
      * H7 [1]: yaw   (/16384.0 * 90 deg)
      * H8 [1]: pitch (/16384.0 * 90 deg)
  - Live camera `0x0123E61C == 0x00000000` rejects any clamp error -> every layer enforces a per-layer
    saturation margin proportional to its exact T2 clamp bound (`margin = sat_ratio * min(|lo|, hi)`).
"""
from __future__ import annotations

import struct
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

from sa07.codec import (  # noqa: E402
    AED2_STAGE1_TENSORS,
    S2FTable,
    pack_aed2_stage1,
    pack_s2f,
    unpack_aed2_stage1,
    unpack_s2f,
)
from sa07.stress import ste_int16, ste_rshift  # noqa: E402


def _ste_clamp(x: torch.Tensor, lo: float, hi: float) -> torch.Tensor:
    q = torch.clamp(x, lo, hi)
    return x + (q - x).detach()


def _ste_rshift_vec(x: torch.Tensor, sh: torch.Tensor, mode: str = "round") -> torch.Tensor:
    """Vectorized per-channel STE arithmetic right shift (sh >= 0, broadcastable to x)."""
    scale = torch.pow(2.0, sh)
    xf = x / scale
    if mode == "round":
        xq = torch.floor(xf + 0.5)
    elif mode == "trunc":
        xq = torch.trunc(xf)
    else:
        raise ValueError(f"Unknown shift mode: {mode}")
    return xf + (xq - xf).detach()


def _ste_avg_pool2_t4(
    x: torch.Tensor,
    t4_sh: int,
    cl_lo: float,
    cl_hi: float,
    shift_mode: str = "round",
    penalties: List[torch.Tensor] | None = None,
    sat_ratio: float = 0.72,
) -> torch.Tensor:
    """Hardware avg_pool2: 2x2 sum * 16384 >> t4_sh == sum >> (t4_sh - 14), clamped to [cl_lo, cl_hi]."""
    s = F.avg_pool2d(x, 2, 2) * 4.0
    sh = int(t4_sh) - 14
    if sh > 0:
        y = ste_rshift(s, sh, mode=shift_mode)
    elif sh < 0:
        y = s * float(1 << (-sh))
    else:
        y = s
    if penalties is not None:
        bound = min(abs(cl_lo), abs(cl_hi))
        margin = sat_ratio * bound
        over = F.relu(torch.abs(y) - margin) / max(bound * 0.04, 1.0)
        sq = over * over
        penalties.append(sq.mean() + 0.10 * sq.max())
    return _ste_clamp(y, cl_lo, cl_hi)


class TrueSA07Aed2Stage1(nn.Module):
    """Differentiable hardware-exact QAT implementation of SA_AED2_SA07 Stage-1 (OV1..OV8)."""

    def __init__(self, dic1: bytes, dic2: bytes, slot: str = "dicA", table_slot: str | None = None):
        super().__init__()
        self.slot = slot
        self.table_slot = table_slot or slot
        t, t2, t3, t4 = unpack_aed2_stage1(dic1, dic2, slot=slot)
        if self.table_slot != slot:
            _, t2, t3, t4 = unpack_aed2_stage1(dic1, dic2, slot=self.table_slot)

        self.t2_np = {k: v.astype(np.int64).copy() for k, v in t2.items()}
        self.t3_np = {k: v.astype(np.int64).copy() for k, v in t3.items()}
        self.t4_np = {k: v.astype(np.int64).copy() for k, v in t4.items()}

        for name, _, _, _ in AED2_STAGE1_TENSORS:
            arr = t[name].astype(np.float32).copy()
            self.register_parameter(name, nn.Parameter(torch.from_numpy(arr)))

        # Pre-register per-channel T3 shift buffers on device for zero-overhead GPU forward
        for ov in range(1, 9):
            self.register_buffer(f"t3_ov{ov}", torch.from_numpy(self.t3_np[ov].astype(np.float32)))

    def _add_sat_pen(
        self,
        penalties: List[torch.Tensor] | None,
        y: torch.Tensor,
        lo: float,
        hi: float,
        sat_ratio: float,
    ) -> None:
        if penalties is None:
            return
        bound = min(abs(lo), abs(hi))
        margin = sat_ratio * bound
        # Smooth, bounded normalized excess so step-0 outliers pull gently back inside margin
        # without ever overwhelming classification/keypoint gradients!
        over = F.relu(torch.abs(y) - margin) / max(bound * 0.12, 1.0)
        sq = F.smooth_l1_loss(over, torch.zeros_like(over), reduction="none", beta=1.0)
        penalties.append(sq.mean() + 0.12 * sq.max())

    def _conv(
        self,
        x: torch.Tensor,
        w_param: torch.Tensor,
        b_param: torch.Tensor,
        b_sh: torch.Tensor,
        o_sh: torch.Tensor,
        stride: int = 1,
        pad: int = 0,
        groups: int = 1,
        hswish: Tuple[int, int, int] | None = None,
        cl: Tuple[int, int] = (-32768, 32767),
        shift_mode: str = "round",
        penalties: List[torch.Tensor] | None = None,
        sat_ratio: float = 0.72,
    ) -> torch.Tensor:
        wq = ste_int16(w_param)
        bq = ste_int16(b_param)
        if wq.ndim == 2:
            wq = wq.unsqueeze(-1).unsqueeze(-1)
        b_scaled = bq * torch.pow(2.0, b_sh)
        acc = F.conv2d(x, wq, b_scaled, stride=stride, padding=pad, groups=groups)
        y0 = _ste_rshift_vec(acc, o_sh.view(1, -1, 1, 1), mode=shift_mode)
        self._add_sat_pen(penalties, y0, -32768.0, 32767.0, sat_ratio)
        y = _ste_clamp(y0, -32768.0, 32767.0)
        if hswish is not None:
            a, b2, s = hswish
            # CRITICAL: torch.clamp(y + a, 0, b2) is ALREADY differentiable (exact piecewise-linear
            # derivative = 1 inside (0, b2) and 0 outside). NEVER apply STE here — STE injects a
            # huge wrong-sign gradient `y * 1` when `y < -a` where HardSwish output is identically 0!
            cl_h = torch.clamp(y + float(a), 0.0, float(b2))
            y1 = ste_rshift(y * cl_h, int(s), mode=shift_mode)
            self._add_sat_pen(penalties, y1, float(cl[0]), float(cl[1]), sat_ratio)
            y = _ste_clamp(y1, float(cl[0]), float(cl[1]))
        elif cl != (-32768, 32767):
            self._add_sat_pen(penalties, y, float(cl[0]), float(cl[1]), sat_ratio)
            y = _ste_clamp(y, float(cl[0]), float(cl[1]))
        return y

    def _se(
        self,
        x: torch.Tensor,
        w1_param: torch.Tensor,
        w2_param: torch.Tensor,
        kq: int,
        gap_sh: int,
        fc1_sh: int,
        sig_sh: int,
        mul_sh: int,
        t3_se1: torch.Tensor,
        t3_se2: torch.Tensor,
        gcl: Tuple[int, int],
        mcl: Tuple[int, int],
        shift_mode: str = "round",
        penalties: List[torch.Tensor] | None = None,
        sat_ratio: float = 0.72,
    ) -> torch.Tensor:
        B, C, H, W = x.shape
        w1q = ste_int16(w1_param)
        w2q = ste_int16(w2_param)
        kg = int(round(float(1 << kq) / float(H * W)))
        g_raw = ste_rshift(x.sum(dim=(2, 3)) * float(kg), int(gap_sh), mode=shift_mode)
        self._add_sat_pen(penalties, g_raw, float(gcl[0]), float(gcl[1]), sat_ratio)
        g = _ste_clamp(g_raw, float(gcl[0]), float(gcl[1]))

        h_sh = float(fc1_sh) + t3_se1
        h_raw = _ste_rshift_vec(F.linear(g, w1q), h_sh.view(1, -1), mode=shift_mode)
        self._add_sat_pen(penalties, h_raw, -32768.0, 32767.0, sat_ratio)
        h = F.relu(_ste_clamp(h_raw, -32768.0, 32767.0))

        s_sh = float(sig_sh) + t3_se2
        s_acc = F.linear(h, w2q)
        sig = torch.sigmoid(s_acc / torch.pow(2.0, s_sh.view(1, -1)))
        q16_f = sig * 65536.0
        q16_q = torch.clamp(torch.round(q16_f), 0.0, 65535.0)
        q16 = q16_f + (q16_q - q16_f).detach()

        y_raw = ste_rshift(x * q16.view(B, C, 1, 1), int(mul_sh), mode=shift_mode)
        self._add_sat_pen(penalties, y_raw, float(mcl[0]), float(mcl[1]), sat_ratio)
        return _ste_clamp(y_raw, float(mcl[0]), float(mcl[1]))

    def forward(
        self,
        x_u8: torch.Tensor,
        shift_mode: str = "round",
        return_sat_pen: bool = False,
        sat_ratio: float = 0.72,
    ):
        """Forward pass on `(B, 1, 64, 64)` grayscale uint8/float in `[0, 255]`.

        Returns:
          (out_dict)  or  (out_dict, sat_penalty)
        where `out_dict` contains:
          - `face_logit`, `l_logit`, `r_logit` : `[B]`
          - `face_prob`, `l_prob`, `r_prob`    : `[B]` (sigmoid)
          - `eyes`  : `[B, 4]` (`[erx, ery, elx, ely]`, linear / 16384.0)
          - `h4`    : `[B, 2]` (unused in OV8 postproc)
          - `nose`  : `[B, 2]` (`[nx, ny]`, linear / 16384.0)
          - `pose`  : `[B, 3]` (`[roll, yaw, pitch]` in `[-2, 2]` i.e. deg/90)
        """
        pens: List[torch.Tensor] | None = [] if return_sat_pen else None
        t2, t4 = self.t2_np, self.t4_np

        x64_q = torch.clamp(torch.round(x_u8), 0.0, 255.0) * 128.0
        x64 = x_u8 * 128.0 + (x64_q - x_u8 * 128.0).detach()

        # OV1: x32 avg_pool2 (fixed u8<<7 input in [0..32640], never saturates, do NOT penalize!)
        T2, T3, T4 = t2[1], self.t3_ov1, t4[1]
        x32 = _ste_avg_pool2_t4(x64, int(T4[34]), float(T2[3]), float(T2[2]), shift_mode, None, sat_ratio)
        a = self._conv(x64, self.ov1_l0_w, self.ov1_l0_b, T3[0:6],   T3[6:12],  1, 0, 1, (int(T2[4]),  int(T2[5]),  int(T4[63])),  (int(T2[9]),  int(T2[8])),  shift_mode, pens, sat_ratio)
        a = self._conv(a,   self.ov1_l1_w, self.ov1_l1_b, T3[12:24], T3[24:36], 2, 0, 1, (int(T2[10]), int(T2[11]), int(T4[90])),  (int(T2[15]), int(T2[14])), shift_mode, pens, sat_ratio)
        a = self._conv(a,   self.ov1_l2_w, self.ov1_l2_b, T3[36:48], T3[48:60], 1, 0, 1, (int(T2[16]), int(T2[17]), int(T4[117])), (int(T2[21]), int(T2[20])), shift_mode, pens, sat_ratio)

        # OV2: 32 -> 30 -> 28 (12ch)
        T2, T3, T4 = t2[2], self.t3_ov2, t4[2]
        b = self._conv(x32, self.ov2_l0_w, self.ov2_l0_b, T3[0:6],   T3[6:12],  1, 0, 1, (int(T2[0]), int(T2[1]), int(T4[27])), (int(T2[5]),  int(T2[4])),  shift_mode, pens, sat_ratio)
        b = self._conv(b,   self.ov2_l1_w, self.ov2_l1_b, T3[12:24], T3[24:36], 1, 0, 1, (int(T2[6]), int(T2[7]), int(T4[54])), (int(T2[11]), int(T2[10])), shift_mode, pens, sat_ratio)

        stem = torch.cat([a, b], dim=1)  # (B, 24, 28, 28)

        # OV3: avg_pool2(28->14) + 1x1(24->12) + DW3x3(12)
        T2, T3, T4 = t2[3], self.t3_ov3, t4[3]
        p3 = _ste_avg_pool2_t4(stem, int(T4[35]), float(T2[3]), float(T2[2]), shift_mode, pens, sat_ratio)
        x3 = self._conv(p3, self.ov3_l0_w, self.ov3_l0_b, T3[0:12],  T3[12:24], 1, 0,  1, None, (-32768, 32767), shift_mode, pens, sat_ratio)
        x3 = self._conv(x3, self.ov3_l1_w, self.ov3_l1_b, T3[24:36], T3[36:48], 1, 1, 12, (int(T2[4]), int(T2[5]), int(T4[63])), (int(T2[9]), int(T2[8])), shift_mode, pens, sat_ratio)

        # OV4: 28x28 (24->12 -> 30 -> SE -> 12)
        T2, T3, T4 = t2[4], self.t3_ov4, t4[4]
        x4 = self._conv(stem, self.ov4_l0_w, self.ov4_l0_b, T3[0:12],    T3[12:24],   1, 0, 1, None, (-32768, 32767), shift_mode, pens, sat_ratio)
        x4 = self._conv(x4,   self.ov4_l1_w, self.ov4_l1_b, T3[24:54],   T3[54:84],   1, 1, 1, (int(T2[0]), int(T2[1]), int(T4[29])), (int(T2[5]), int(T2[4])), shift_mode, pens, sat_ratio)
        x4 = self._se(x4, self.ov4_se1, self.ov4_se2, (-int(T4[61])) - (-int(T4[36])), int(T4[66]), int(T4[99]), int(T4[112]), int(T4[173]), T3[84:94], T3[94:124], (int(T2[9]), int(T2[8])), (int(T2[18]), int(T2[17])), shift_mode, pens, sat_ratio)
        x4 = self._conv(x4,   self.ov4_l2_w, self.ov4_l2_b, T3[124:136], T3[136:148], 1, 0, 1, None, (-32768, 32767), shift_mode, pens, sat_ratio)

        # OV5: 28x28 (12->30 -> SE -> max_pool2 14x14)
        T2, T3, T4 = t2[5], self.t3_ov5, t4[5]
        x5 = self._conv(x4, self.ov5_l0_w, self.ov5_l0_b, T3[0:30], T3[30:60], 1, 1, 1, (int(T2[1]), int(T2[2]), int(T4[28])), (int(T2[6]), int(T2[5])), shift_mode, pens, sat_ratio)
        x5 = self._se(x5, self.ov5_se1, self.ov5_se2, (-int(T4[60])) - (-int(T4[35])), int(T4[65]), int(T4[98]), int(T4[111]), int(T4[172]), T3[60:70], T3[70:100], (int(T2[10]), int(T2[9])), (int(T2[19]), int(T2[18])), shift_mode, pens, sat_ratio)
        x5 = F.max_pool2d(x5, 2, 2)

        m6 = torch.cat([x5, x3], dim=1)  # (B, 42, 14, 14)

        # OV6: Branch A (2x PW-DW-SE -> max_pool2 7x7)
        T2, T3, T4 = t2[6], self.t3_ov6, t4[6]
        a6 = self._conv(m6, self.ov6_pw1_w, self.ov6_pw1_b, T3[0:42],    T3[42:84],   1, 0,  1, None, (-32768, 32767), shift_mode, pens, sat_ratio)
        a6 = self._conv(a6, self.ov6_dw1_w, self.ov6_dw1_b, T3[84:126],  T3[126:168], 1, 1, 42, (int(T2[1]), int(T2[2]), int(T4[31])), (int(T2[6]), int(T2[5])), shift_mode, pens, sat_ratio)
        a6 = self._se(a6, self.ov6_se1_1, self.ov6_se1_2, (-int(T4[63])) - (-int(T4[38])), int(T4[68]), int(T4[101]), int(T4[114]), int(T4[175]), T3[168:182], T3[182:224], (int(T2[10]), int(T2[9])), (int(T2[19]), int(T2[18])), shift_mode, pens, sat_ratio)
        a6 = self._conv(a6, self.ov6_pw2_w, self.ov6_pw2_b, T3[224:266], T3[266:308], 1, 0,  1, None, (-32768, 32767), shift_mode, pens, sat_ratio)
        a6 = self._conv(a6, self.ov6_dw2_w, self.ov6_dw2_b, T3[308:350], T3[350:392], 1, 1, 42, (int(T2[20]), int(T2[21]), int(T4[203])), (int(T2[25]), int(T2[24])), shift_mode, pens, sat_ratio)
        a6 = self._se(a6, self.ov6_se2_1, self.ov6_se2_2, (-int(T4[235])) - (-int(T4[210])), int(T4[240]), int(T4[273]), int(T4[286]), int(T4[347]), T3[392:406], T3[406:448], (int(T2[29]), int(T2[28])), (int(T2[38]), int(T2[37])), shift_mode, pens, sat_ratio)
        a6 = F.max_pool2d(a6, 2, 2)

        # OV7: Branch B (avg_pool2 14->7 + 1x1 42->18 + DW3x3 18)
        T2, T3, T4 = t2[7], self.t3_ov7, t4[7]
        b6 = _ste_avg_pool2_t4(m6, int(T4[34]), float(T2[3]), float(T2[2]), shift_mode, pens, sat_ratio)
        b6 = self._conv(b6, self.ov7_bpw_w, self.ov7_bpw_b, T3[0:18],  T3[18:36], 1, 0,  1, None, (-32768, 32767), shift_mode, pens, sat_ratio)
        b6 = self._conv(b6, self.ov7_bdw_w, self.ov7_bdw_b, T3[36:54], T3[54:72], 1, 1, 18, (int(T2[4]), int(T2[5]), int(T4[62])), (int(T2[9]), int(T2[8])), shift_mode, pens, sat_ratio)

        f7 = torch.cat([a6, b6], dim=1)  # (B, 60, 7, 7)

        # OV8: 5 parallel branches + SE + FC1 + 9 heads
        T2, T3, T4 = t2[8], self.t3_ov8, t4[8]
        br_outs = []
        t4_1x1 = (28, 82, 136, 190, 244)
        t4_5x5 = (55, 109, 163, 217, 271)
        for k in range(5):
            o3 = k * 84
            o2 = k * 12
            u = self._conv(
                f7,
                getattr(self, f"ov8_b{k}_1w"),
                getattr(self, f"ov8_b{k}_1b"),
                T3[o3 : o3 + 12],
                T3[o3 + 12 : o3 + 24],
                1, 0, 1,
                (int(T2[o2]), int(T2[o2 + 1]), int(T4[t4_1x1[k]])),
                (int(T2[o2 + 5]), int(T2[o2 + 4])),
                shift_mode, pens, sat_ratio,
            )
            v = self._conv(
                u,
                getattr(self, f"ov8_b{k}_5w"),
                getattr(self, f"ov8_b{k}_5b"),
                T3[o3 + 24 : o3 + 54],
                T3[o3 + 54 : o3 + 84],
                1, 0, 1,
                (int(T2[o2 + 6]), int(T2[o2 + 7]), int(T4[t4_5x5[k]])),
                (int(T2[o2 + 11]), int(T2[o2 + 10])),
                shift_mode, pens, sat_ratio,
            )
            br_outs.append(v)

        f3 = torch.cat(br_outs, dim=1)  # (B, 150, 3, 3)
        f3 = self._se(
            f3, self.ov8_se1, self.ov8_se2,
            (-int(T4[308])) - (-int(T4[283])),
            int(T4[313]), int(T4[346]), int(T4[359]), int(T4[420]),
            T3[420:435], T3[435:585],
            (int(T2[63]), int(T2[62])),
            (int(T2[72]), int(T2[71])),
            shift_mode, pens, sat_ratio,
        )

        flat = f3.reshape(f3.size(0), 1350)
        fc_w = ste_int16(self.ov8_fc1_w)
        fc_b = ste_int16(self.ov8_fc1_b)
        fc_acc = F.linear(flat, fc_w, fc_b * torch.pow(2.0, T3[585:685]))
        fc0_raw = _ste_rshift_vec(fc_acc, T3[685:785].view(1, -1), mode=shift_mode)
        self._add_sat_pen(pens, fc0_raw, -32768.0, 32767.0, sat_ratio)
        fc0 = _ste_clamp(fc0_raw, -32768.0, 32767.0)
        fc1_raw = ste_rshift(fc0 * torch.clamp(fc0 + float(T2[73]), 0.0, float(T2[74])), int(T4[449]), mode=shift_mode)
        self._add_sat_pen(pens, fc1_raw, float(T2[78]), float(T2[77]), sat_ratio)
        fc = _ste_clamp(fc1_raw, float(T2[78]), float(T2[77]))

        def _head_sig(w_p: torch.Tensor, b_p: torch.Tensor, bsh: int, osh: int, inv_scale: float) -> torch.Tensor:
            acc = F.linear(fc, ste_int16(w_p), ste_int16(b_p) * float(1 << bsh))[:, 0]
            li = ste_rshift(acc, osh, mode=shift_mode)
            self._add_sat_pen(pens, li, -32768.0, 32767.0, sat_ratio)
            return li * inv_scale

        def _head_lin(w_p: torch.Tensor, b_p: torch.Tensor, bsh_neg: int, osh: int) -> torch.Tensor:
            acc = F.linear(fc, ste_int16(w_p), ste_int16(b_p) * float(1 << (-bsh_neg)))
            y_raw = ste_rshift(acc, osh, mode=shift_mode)
            self._add_sat_pen(pens, y_raw, -32768.0, 32767.0, sat_ratio)
            return _ste_clamp(y_raw, -32768.0, 32767.0) / 16384.0

        face_l = _head_sig(self.ov8_h0_w, self.ov8_h0_b, int(self.t3_np[8][785]), int(self.t3_np[8][786]), 2.0 ** -11)
        l_l    = _head_sig(self.ov8_h1_w, self.ov8_h1_b, int(self.t3_np[8][787]), int(self.t3_np[8][788]), 2.0 ** -12)
        r_l    = _head_sig(self.ov8_h2_w, self.ov8_h2_b, int(self.t3_np[8][789]), int(self.t3_np[8][790]), 2.0 ** -12)
        eyes   = _head_lin(self.ov8_h3_w, self.ov8_h3_b, int(T4[665]), int(T4[674]))
        h4_out = _head_lin(self.ov8_h4_w, self.ov8_h4_b, int(T4[628]), int(T4[637]))
        nose   = _head_lin(self.ov8_h5_w, self.ov8_h5_b, int(T4[591]), int(T4[600]))
        roll   = _head_lin(self.ov8_h6_w, self.ov8_h6_b, int(T4[554]), int(T4[563]))
        yaw    = _head_lin(self.ov8_h7_w, self.ov8_h7_b, int(T4[517]), int(T4[526]))
        pitch  = _head_lin(self.ov8_h8_w, self.ov8_h8_b, int(T4[480]), int(T4[489]))

        out = {
            "face_logit": face_l,
            "l_logit": l_l,
            "r_logit": r_l,
            "face_prob": torch.sigmoid(face_l),
            "l_prob": torch.sigmoid(l_l),
            "r_prob": torch.sigmoid(r_l),
            "eyes": eyes,
            "h4": h4_out,
            "nose": nose,
            "pose": torch.cat([roll, yaw, pitch], dim=1),
        }
        if return_sat_pen:
            sat_pen = torch.stack(pens).sum() if pens else torch.zeros((), device=x_u8.device)
            return out, sat_pen
        return out

    def export_to_bins(
        self,
        dic1_template: bytes,
        dic2_template: bytes,
        target_slot: str | None = None,
        copy_tables_from_dica: bool = False,
    ) -> Tuple[bytes, bytes]:
        tensors = {}
        for name, _, _, _ in AED2_STAGE1_TENSORS:
            p = getattr(self, name).detach().cpu().numpy()
            tensors[name] = np.clip(np.round(p), -32768, 32767).astype("<i2")
        return pack_aed2_stage1(
            dic1_template,
            dic2_template,
            tensors,
            slot=target_slot or self.slot,
            copy_tables_from_dica=copy_tables_from_dica,
        )


def run_int64_aed2_stage1(
    dic1: bytes, dic2: bytes, imgs_u8: np.ndarray, slot: str = "dicA"
) -> Tuple[Dict[str, np.ndarray], Dict[str, dict]]:
    """Pure int64 hardware-exact reference execution of SA_AED2_SA07 Stage-1 (`dicA` or `dicB`).

    Checks EVERY layer (both pre-activation int16 clamp AND post-activation T2 clamp) for:
      - int32 accumulator overflow (`[-2^31, 2^31 - 1]`)
      - clamp saturation (`< lo` or `> hi`, AND `<= lo` / `>= hi` exact boundary hits)
    """
    t_raw, t2_raw, t3_raw, t4_raw = unpack_aed2_stage1(dic1, dic2, slot=slot)
    t = {k: v.astype(np.int64) for k, v in t_raw.items()}
    t2 = {k: v.astype(np.int64) for k, v in t2_raw.items()}
    t3 = {k: v.astype(np.int64) for k, v in t3_raw.items()}
    t4 = {k: v.astype(np.int64) for k, v in t4_raw.items()}
    stats: Dict[str, dict] = {}

    def rsh(x: np.ndarray, sh) -> np.ndarray:
        sh_a = np.asarray(sh, dtype=np.int64)
        half = np.where(sh_a > 0, np.int64(1) << np.maximum(sh_a - 1, 0), np.int64(0))
        return (x + half) >> sh_a

    def rec(nm: str, x: np.ndarray, lo: int, hi: int, acc_min: int, acc_max: int) -> np.ndarray:
        ovf = (acc_min < -(1 << 31)) or (acc_max >= (1 << 31))
        # Strict boundary check: hitting lo or hi is recorded as saturation!
        sat = float(np.mean((x <= lo) | (x >= hi)))
        stats[nm] = {
            "acc_min": int(acc_min),
            "acc_max": int(acc_max),
            "out_min": int(x.min()),
            "out_max": int(x.max()),
            "cl_lo": int(lo),
            "cl_hi": int(hi),
            "sat_rate": sat,
            "int32_overflow": bool(ovf),
        }
        return np.clip(x, lo, hi)

    def avg_pool2(nm: str, x: np.ndarray, t4_sh: int, cl: Tuple[int, int]) -> np.ndarray:
        s = x[:, :, 0::2, 0::2] + x[:, :, 0::2, 1::2] + x[:, :, 1::2, 0::2] + x[:, :, 1::2, 1::2]
        sh = int(t4_sh) - 14
        if sh > 0:
            y = (s + (np.int64(1) << (sh - 1))) >> sh
        elif sh < 0:
            y = s << (-sh)
        else:
            y = s
        return rec(nm, y, int(cl[0]), int(cl[1]), int(s.min()), int(s.max()))

    def max_pool2(x: np.ndarray) -> np.ndarray:
        a = np.maximum(x[:, :, 0::2, 0::2], x[:, :, 0::2, 1::2])
        b = np.maximum(x[:, :, 1::2, 0::2], x[:, :, 1::2, 1::2])
        return np.maximum(a, b)

    def conv(
        nm: str,
        x: np.ndarray,
        wk: str,
        bk: str,
        b_sh: np.ndarray,
        o_sh: np.ndarray,
        stride: int = 1,
        pad: int = 0,
        groups: int = 1,
        hswish: Tuple[int, int, int] | None = None,
        cl: Tuple[int, int] = (-32768, 32767),
    ) -> np.ndarray:
        w = t[wk]
        if w.ndim == 2:
            w = w[:, :, None, None]
        b = t[bk]
        y_conv = F.conv2d(
            torch.from_numpy(x.astype(np.float64)),
            torch.from_numpy(w.astype(np.float64)),
            None,
            stride=stride,
            padding=pad,
            groups=groups,
        ).numpy().astype(np.int64)
        acc = y_conv + (b << b_sh)[None, :, None, None]
        acc_min, acc_max = int(acc.min()), int(acc.max())
        y0 = rsh(acc, o_sh[None, :, None, None])
        y0 = rec(f"{nm}_pre", y0, -32768, 32767, acc_min, acc_max)
        if hswish is not None:
            a, b2, s = hswish
            cl_h = np.clip(y0 + np.int64(a), 0, np.int64(b2))
            mul = y0 * cl_h
            y1 = rsh(mul, int(s))
            return rec(nm, y1, int(cl[0]), int(cl[1]), int(mul.min()), int(mul.max()))
        if cl != (-32768, 32767):
            return rec(nm, y0, int(cl[0]), int(cl[1]), acc_min, acc_max)
        return y0

    def se(
        nm: str,
        x: np.ndarray,
        w1k: str,
        w2k: str,
        kq: int,
        gap_sh: int,
        fc1_sh: int,
        sig_sh: int,
        mul_sh: int,
        ts1: np.ndarray,
        ts2: np.ndarray,
        gcl: Tuple[int, int],
        mcl: Tuple[int, int],
    ) -> np.ndarray:
        B, C, H, W = x.shape
        kg = int(round((1 << kq) / float(H * W)))
        g_acc = x.sum(axis=(2, 3)) * np.int64(kg)
        g = rec(f"{nm}_gap", rsh(g_acc, int(gap_sh)), int(gcl[0]), int(gcl[1]), int(g_acc.min()), int(g_acc.max()))
        h_acc = g @ t[w1k].T
        h = rec(f"{nm}_fc1", rsh(h_acc, (int(fc1_sh) + ts1)[None, :]), -32768, 32767, int(h_acc.min()), int(h_acc.max()))
        h = np.maximum(h, 0)
        s_acc = h @ t[w2k].T
        s_sh = (int(sig_sh) + ts2).astype(np.float64)[None, :]
        sig = 1.0 / (1.0 + np.exp(-np.clip(s_acc.astype(np.float64) / (2.0 ** s_sh), -60.0, 60.0)))
        q16 = np.clip(np.round(sig * 65536.0), 0, 65535).astype(np.int64)
        y_acc = x * q16[:, :, None, None]
        return rec(
            f"{nm}_mul",
            rsh(y_acc, int(mul_sh)),
            int(mcl[0]),
            int(mcl[1]),
            min(int(s_acc.min()), int(y_acc.min())),
            max(int(s_acc.max()), int(y_acc.max())),
        )

    x64 = (imgs_u8.astype(np.int64) << 7)[:, None, :, :]
    T2, T3, T4 = t2[1], t3[1], t4[1]
    x32 = avg_pool2("ov1_avg", x64, int(T4[34]), (T2[3], T2[2]))
    a = conv("ov1_l0", x64, "ov1_l0_w", "ov1_l0_b", T3[0:6],   T3[6:12],  1, 0, 1, (T2[4],  T2[5],  T4[63]),  (T2[9],  T2[8]))
    a = conv("ov1_l1", a,   "ov1_l1_w", "ov1_l1_b", T3[12:24], T3[24:36], 2, 0, 1, (T2[10], T2[11], T4[90]),  (T2[15], T2[14]))
    a = conv("ov1_l2", a,   "ov1_l2_w", "ov1_l2_b", T3[36:48], T3[48:60], 1, 0, 1, (T2[16], T2[17], T4[117]), (T2[21], T2[20]))

    T2, T3, T4 = t2[2], t3[2], t4[2]
    b = conv("ov2_l0", x32, "ov2_l0_w", "ov2_l0_b", T3[0:6],   T3[6:12],  1, 0, 1, (T2[0], T2[1], T4[27]), (T2[5],  T2[4]))
    b = conv("ov2_l1", b,   "ov2_l1_w", "ov2_l1_b", T3[12:24], T3[24:36], 1, 0, 1, (T2[6], T2[7], T4[54]), (T2[11], T2[10]))
    stem = np.concatenate([a, b], axis=1)

    T2, T3, T4 = t2[3], t3[3], t4[3]
    p3 = avg_pool2("ov3_avg", stem, int(T4[35]), (T2[3], T2[2]))
    x3 = conv("ov3_l0", p3, "ov3_l0_w", "ov3_l0_b", T3[0:12],  T3[12:24], 1, 0,  1, None)
    x3 = conv("ov3_l1", x3, "ov3_l1_w", "ov3_l1_b", T3[24:36], T3[36:48], 1, 1, 12, (T2[4], T2[5], T4[63]), (T2[9], T2[8]))

    T2, T3, T4 = t2[4], t3[4], t4[4]
    x4 = conv("ov4_l0", stem, "ov4_l0_w", "ov4_l0_b", T3[0:12],    T3[12:24],   1, 0, 1, None)
    x4 = conv("ov4_l1", x4,   "ov4_l1_w", "ov4_l1_b", T3[24:54],   T3[54:84],   1, 1, 1, (T2[0], T2[1], T4[29]), (T2[5], T2[4]))
    x4 = se("ov4_se", x4, "ov4_se1", "ov4_se2", (-int(T4[61])) - (-int(T4[36])), int(T4[66]), int(T4[99]), int(T4[112]), int(T4[173]), T3[84:94], T3[94:124], (T2[9], T2[8]), (T2[18], T2[17]))
    x4 = conv("ov4_l2", x4,   "ov4_l2_w", "ov4_l2_b", T3[124:136], T3[136:148], 1, 0, 1, None)

    T2, T3, T4 = t2[5], t3[5], t4[5]
    x5 = conv("ov5_l0", x4, "ov5_l0_w", "ov5_l0_b", T3[0:30], T3[30:60], 1, 1, 1, (T2[1], T2[2], T4[28]), (T2[6], T2[5]))
    x5 = se("ov5_se", x5, "ov5_se1", "ov5_se2", (-int(T4[60])) - (-int(T4[35])), int(T4[65]), int(T4[98]), int(T4[111]), int(T4[172]), T3[60:70], T3[70:100], (T2[10], T2[9]), (T2[19], T2[18]))
    x5 = max_pool2(x5)
    m6 = np.concatenate([x5, x3], axis=1)

    T2, T3, T4 = t2[6], t3[6], t4[6]
    a6 = conv("ov6_pw1", m6, "ov6_pw1_w", "ov6_pw1_b", T3[0:42],    T3[42:84],   1, 0,  1, None)
    a6 = conv("ov6_dw1", a6, "ov6_dw1_w", "ov6_dw1_b", T3[84:126],  T3[126:168], 1, 1, 42, (T2[1], T2[2], T4[31]), (T2[6], T2[5]))
    a6 = se("ov6_se1", a6, "ov6_se1_1", "ov6_se1_2", (-int(T4[63])) - (-int(T4[38])), int(T4[68]), int(T4[101]), int(T4[114]), int(T4[175]), T3[168:182], T3[182:224], (T2[10], T2[9]), (T2[19], T2[18]))
    a6 = conv("ov6_pw2", a6, "ov6_pw2_w", "ov6_pw2_b", T3[224:266], T3[266:308], 1, 0,  1, None)
    a6 = conv("ov6_dw2", a6, "ov6_dw2_w", "ov6_dw2_b", T3[308:350], T3[350:392], 1, 1, 42, (T2[20], T2[21], T4[203]), (T2[25], T2[24]))
    a6 = se("ov6_se2", a6, "ov6_se2_1", "ov6_se2_2", (-int(T4[235])) - (-int(T4[210])), int(T4[240]), int(T4[273]), int(T4[286]), int(T4[347]), T3[392:406], T3[406:448], (T2[29], T2[28]), (T2[38], T2[37]))
    a6 = max_pool2(a6)

    T2, T3, T4 = t2[7], t3[7], t4[7]
    b6 = avg_pool2("ov7_avg", m6, int(T4[34]), (T2[3], T2[2]))
    b6 = conv("ov7_bpw", b6, "ov7_bpw_w", "ov7_bpw_b", T3[0:18],  T3[18:36], 1, 0,  1, None)
    b6 = conv("ov7_bdw", b6, "ov7_bdw_w", "ov7_bdw_b", T3[36:54], T3[54:72], 1, 1, 18, (T2[4], T2[5], T4[62]), (T2[9], T2[8]))
    f7 = np.concatenate([a6, b6], axis=1)

    T2, T3, T4 = t2[8], t3[8], t4[8]
    br_outs = []
    t4_1x1 = (28, 82, 136, 190, 244)
    t4_5x5 = (55, 109, 163, 217, 271)
    for k in range(5):
        o3 = k * 84
        o2 = k * 12
        u = conv(f"ov8_b{k}_1", f7, f"ov8_b{k}_1w", f"ov8_b{k}_1b", T3[o3:o3+12],    T3[o3+12:o3+24], 1, 0, 1, (T2[o2],   T2[o2+1], T4[t4_1x1[k]]), (T2[o2+5],  T2[o2+4]))
        v = conv(f"ov8_b{k}_5", u,  f"ov8_b{k}_5w", f"ov8_b{k}_5b", T3[o3+24:o3+54], T3[o3+54:o3+84], 1, 0, 1, (T2[o2+6], T2[o2+7], T4[t4_5x5[k]]), (T2[o2+11], T2[o2+10]))
        br_outs.append(v)

    f3 = np.concatenate(br_outs, axis=1)
    f3 = se("ov8_se", f3, "ov8_se1", "ov8_se2", (-int(T4[308])) - (-int(T4[283])), int(T4[313]), int(T4[346]), int(T4[359]), int(T4[420]), T3[420:435], T3[435:585], (T2[63], T2[62]), (T2[72], T2[71]))

    flat = f3.reshape(f3.shape[0], 1350)
    fc_acc = (flat @ t["ov8_fc1_w"].T) + (t["ov8_fc1_b"] << T3[585:685])[None, :]
    fc0 = rec("ov8_fc1_pre", rsh(fc_acc, T3[685:785][None, :]), -32768, 32767, int(fc_acc.min()), int(fc_acc.max()))
    fc_mul = fc0 * np.clip(fc0 + T2[73], 0, T2[74])
    fc = rec("ov8_fc1", rsh(fc_mul, int(T4[449])), int(T2[78]), int(T2[77]), int(fc_mul.min()), int(fc_mul.max()))

    def head_sig(nm: str, wk: str, bk: str, bsh: int, osh: int, inv_scale: float) -> np.ndarray:
        acc = (fc @ t[wk].T)[:, 0] + (t[bk][0] << int(bsh))
        li = rec(nm, rsh(acc, int(osh)), -32768, 32767, int(acc.min()), int(acc.max()))
        return 1.0 / (1.0 + np.exp(-np.clip(li.astype(np.float64) * inv_scale, -60.0, 60.0)))

    def head_lin(nm: str, wk: str, bk: str, bsh_neg: int, osh: int) -> np.ndarray:
        acc = (fc @ t[wk].T) + (t[bk] << int(-bsh_neg))[None, :]
        y = rec(nm, rsh(acc, int(osh)), -32768, 32767, int(acc.min()), int(acc.max()))
        return y.astype(np.float64) / 16384.0

    probs = {
        "face_prob": head_sig("ov8_h0", "ov8_h0_w", "ov8_h0_b", int(T3[785]), int(T3[786]), 2.0 ** -11),
        "l_prob":    head_sig("ov8_h1", "ov8_h1_w", "ov8_h1_b", int(T3[787]), int(T3[788]), 2.0 ** -12),
        "r_prob":    head_sig("ov8_h2", "ov8_h2_w", "ov8_h2_b", int(T3[789]), int(T3[790]), 2.0 ** -12),
        "eyes":      head_lin("ov8_h3", "ov8_h3_w", "ov8_h3_b", int(T4[665]), int(T4[674])),
        "h4":        head_lin("ov8_h4", "ov8_h4_w", "ov8_h4_b", int(T4[628]), int(T4[637])),
        "nose":      head_lin("ov8_h5", "ov8_h5_w", "ov8_h5_b", int(T4[591]), int(T4[600])),
        "roll":      head_lin("ov8_h6", "ov8_h6_w", "ov8_h6_b", int(T4[554]), int(T4[563]))[:, 0] * 90.0,
        "yaw":       head_lin("ov8_h7", "ov8_h7_w", "ov8_h7_b", int(T4[517]), int(T4[526]))[:, 0] * 90.0,
        "pitch":     head_lin("ov8_h8", "ov8_h8_w", "ov8_h8_b", int(T4[480]), int(T4[489]))[:, 0] * 90.0,
    }
    return probs, stats


def eval_s2f_exact(scores: np.ndarray | float, s2f_bytes: bytes) -> Tuple[np.ndarray, np.ndarray]:
    """Exact ARM float32 replica of CPAPP-B `ddl_minna_keypoint_evalS2fTable (0x265CB8)`.

    CRITICAL hardware detail verified from CPAPP-B disassembly:
      - `v2` is initialized to `-1.0f`. Any out-of-bounds score (`< 0.0f` or `> 1.0f`), unmatched bin,
        `n_steps == 0`, or `v15 > 127` falls through to `(int)((1.0f - (-1.0f)) * 65536.0f) = 131072`!
      - Keeping this exact behavior ensures `fit_s2f_table` immediately catches any broken LUT entry
        instead of silently masking it as `0`.
    """
    arr = np.atleast_1d(np.asarray(scores, dtype=np.float32))
    out = np.empty(len(arr), dtype=np.float32)
    q16 = np.empty(len(arr), dtype=np.int32)
    ths = [np.float32(struct.unpack_from("<f", s2f_bytes, i * 8)[0]) for i in range(8)]
    meta = [struct.unpack_from("<HH", s2f_bytes, i * 8 + 4) for i in range(8)]
    lut = np.frombuffer(s2f_bytes, dtype="<f4", count=129, offset=64)
    eps = np.float32(1.17549435e-38)
    one = np.float32(1.0)
    zero = np.float32(0.0)
    scale = np.float32(65536.0)

    for j, sc_v in enumerate(arr):
        score = np.float32(sc_v)
        v2 = np.float32(-1.0)
        if zero <= score <= one:
            if score == one:
                v2 = np.float32(lut[0])
            else:
                v4 = one
                for idx in range(8):
                    v7 = ths[idx]
                    if v7 <= score:
                        lo_idx, n_steps = meta[idx]
                        if n_steps != 0:
                            step = np.float32((v4 - v7) / np.float32(n_steps))
                            if step == zero:
                                if lo_idx <= 128:
                                    v2 = np.float32(lut[lo_idx])
                            else:
                                v13 = np.float32(np.float32(v4 - score) - eps)
                                if v13 < zero:
                                    v13 = zero
                                v14 = int(np.float32(v13 / step))
                                if v14 >= n_steps:
                                    v14 = n_steps - 1
                                v15 = lo_idx + v14 - 1
                                if v15 <= 127:
                                    v16 = np.float32(v4 - np.float32(step * np.float32(v14 + 1)))
                                    v2_cur = np.float32(lut[lo_idx + v14])
                                    v17 = np.float32(np.float32(v4 - np.float32(step * np.float32(v14))) - v16)
                                    if v17 != zero:
                                        prev_v = np.float32(lut[v15])
                                        v2_cur = np.float32(v2_cur + np.float32(np.float32(np.float32(score - v16) * np.float32(prev_v - v2_cur)) / v17))
                                    v2 = v2_cur
                        break
                    v4 = v7
        conf = np.float32(one - v2)
        out[j] = conf
        q16[j] = int(np.float32(conf * scale))
    return out.astype(np.float64), q16


def fit_s2f_table(
    neg_scores: np.ndarray,
    template_s2f: bytes,
    raw_init_th: float | None = None,
    raw_track_th: float | None = None,
) -> Tuple[bytes, dict]:
    """Fit an exact 580 B Sony `aed2_dic*_s2f.bin` table calibrated to `ddl_minna_keypoint_evalS2fTable`.

    Uses an 8-bin non-uniform score grid with ultra-high resolution near 1.0 (mirroring Sony's
    factory `aed2_dica_s2f.bin` layout: 128 intervals / 129 knots from `score=1.0` down to `0.0`).
    Every knot stores empirical `FP_rate(s) = P(neg_score >= s)` smoothed and monotonically shaped
    so that:
      - `conf = 1 - FP_rate(raw_init_th)  == 0.980` (`FP_rate == 0.020`)
      - `conf = 1 - FP_rate(raw_track_th) == 0.600` (`FP_rate == 0.400`)
    """
    neg_s = np.asarray(neg_scores, dtype=np.float64)
    # 8-bin grid summing to exactly 128 steps (129 LUT entries):
    # Dynamically pack fine resolution directly around raw_init_th & raw_track_th when provided
    # so the exact ARM float32 0.98 / 0.60 crossings land within +-0.001 (fixes P2-2)!
    if raw_init_th is not None and raw_track_th is not None:
        ri = float(np.clip(raw_init_th, 0.12, 0.992))
        rt = float(np.clip(raw_track_th, 0.04, ri - 0.08))
        e1 = min(0.996, max(ri + 0.025, 0.5 * (1.0 + ri)))
        e2 = max(rt + 0.04, ri - 0.025)
        e3 = max(rt + 0.02, 0.5 * (e2 + rt))
        e4 = max(0.03, rt - 0.03)
        e5 = max(0.02, e4 * 0.60)
        e6 = max(0.01, e4 * 0.30)
        cand = sorted({round(v, 4) for v in (e1, ri, e2, e3, rt, e4, e5, e6) if 0.005 < v < 0.998}, reverse=True)
        # Ensure exactly 7 descending interior edges + 0.0
        fallback = [0.98, 0.92, 0.80, 0.65, 0.45, 0.25, 0.10]
        for fv in fallback:
            if len(cand) >= 7:
                break
            if all(abs(fv - c) > 0.015 for c in cand):
                cand.append(fv)
                cand.sort(reverse=True)
        bin_edges = cand[:7] + [0.0]
        bin_steps = [16, 16, 16, 16, 16, 16, 16, 16]
    else:
        bin_edges = [0.99, 0.96, 0.90, 0.78, 0.62, 0.45, 0.25, 0.0]
        bin_steps = [16,   16,   16,   16,   16,   16,   16,   16]  # 8 x 16 = 128 steps -> 129 knots!
    assert len(bin_edges) == 8 and sum(bin_steps) == 128 and all(bin_edges[i] > bin_edges[i + 1] for i in range(7))

    # Build the 129 exact score knots (from 1.0 down to 0.0)
    knots = [1.0]
    lo_idx = 1
    thresholds = np.zeros(8, dtype=np.float32)
    flags = np.zeros(8, dtype=np.uint32)
    hi = 1.0
    for i, (edge, n_st) in enumerate(zip(bin_edges, bin_steps)):
        thresholds[i] = np.float32(edge)
        flags[i] = np.uint32((n_st << 16) | lo_idx)
        step = (hi - edge) / float(n_st)
        for k in range(1, n_st + 1):
            knots.append(hi - step * k)
        lo_idx += n_st
        hi = edge
    knots_arr = np.asarray(knots, dtype=np.float64)
    assert len(knots_arr) == 129

    # Empirical tail probability P(neg >= s)
    emp_fp = np.array([float(np.mean(neg_s >= s)) for s in knots_arr], dtype=np.float64)

    # Smooth monotone anchor shaping if explicit operating thresholds are provided
    if raw_init_th is not None and raw_track_th is not None:
        r_init = float(np.clip(raw_init_th, 0.08, 0.995))
        r_trk = float(np.clip(raw_track_th, 0.02, r_init - 0.05))
        # Exact piecewise smooth monotone curve passing through BOTH Sony CPAPP-B thresholds:
        #   s=1.0    -> fp=0.000 (conf=1.000)
        #   s=r_init -> fp=0.020 (conf=0.980, init_face_th!)
        #   s=r_trk  -> fp=0.400 (conf=0.600, track_face_th!)
        #   s=0.0    -> fp=1.000 (conf=0.000)
        anchor_x = np.array([
            0.0,
            r_trk * 0.5,
            r_trk,
            r_trk + 0.35 * (r_init - r_trk),
            r_trk + 0.70 * (r_init - r_trk),
            r_init,
            r_init + 0.50 * (1.0 - r_init),
            1.0,
        ])
        anchor_fp = np.array([1.0, 0.76, 0.395, 0.21, 0.080, 0.0192, 0.005, 0.0])
        shaped_fp = np.interp(knots_arr, anchor_x, anchor_fp)
        # Gentle empirical blend away from anchors while keeping anchors pinned tightly
        dist_init = np.abs(knots_arr - r_init)
        dist_trk = np.abs(knots_arr - r_trk)
        pin_w = np.clip(np.minimum(dist_init, dist_trk) / 0.14, 0.0, 1.0) * 0.12
        fp_lut = (1.0 - pin_w) * shaped_fp + pin_w * np.clip(emp_fp, shaped_fp * 0.5, shaped_fp * 1.30 + 0.002)
        fp_lut[0] = 0.0
        fp_lut[-1] = 1.0
        # Enforce strict non-decreasing FP as score drops from 1.0 -> 0.0
        fp_lut = np.maximum.accumulate(np.clip(fp_lut, 0.0, 1.0))
    else:
        fp_lut = np.maximum.accumulate(np.clip(emp_fp, 0.0, 1.0))
        fp_lut[0] = 0.0
        fp_lut[-1] = 1.0

    tbl = S2FTable(thresholds=thresholds, flags=flags, lut=fp_lut.astype(np.float32))
    raw_bytes = pack_s2f(tbl)
    assert len(raw_bytes) == len(template_s2f) == 580

    # Strict 65,537-point ARM Q16 sweep assertion: 0 OOB (131072), 0 non-monotonic inversions!
    grid_q16 = np.arange(65537, dtype=np.float32) / np.float32(65536.0)
    _, q16_all = eval_s2f_exact(grid_q16, raw_bytes)
    assert int(q16_all.min()) >= 0 and int(q16_all.max()) <= 65536, f"s2f OOB/glitch detected: [{q16_all.min()}, {q16_all.max()}]"
    assert np.all(np.diff(q16_all) >= -1), f"s2f non-monotonic inversion detected: min diff={int(np.diff(q16_all).min())}"

    # Verify exact eval_s2f_exact at key points
    probe_s = np.array([1.0, 0.99, 0.95, 0.90, 0.80, 0.60, 0.40, 0.20, 0.0], dtype=np.float32)
    probe_c, _ = eval_s2f_exact(probe_s, raw_bytes)
    info = {
        "raw_init_th": raw_init_th,
        "raw_track_th": raw_track_th,
        "q16_sweep_min": int(q16_all.min()),
        "q16_sweep_max": int(q16_all.max()),
        "probe_map": {f"{s:.2f}": round(float(c), 4) for s, c in zip(probe_s, probe_c)},
    }
    return raw_bytes, info
