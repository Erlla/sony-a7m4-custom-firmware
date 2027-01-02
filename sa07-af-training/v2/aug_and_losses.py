"""SA_AED2_SA07 v2 Augmentations, Losses, EMA, and Extreme Stress Banks.

Strict invariants enforced:
  1. Training augmentations are strictly ORTHOGONAL to `apply_orthogonal_camera_stress()`
     (NO Poisson shot noise, NO circular-disk PSF, NO JPEG recompression, NO radial vignette).
  2. Horizontal flip swaps `(el, H1) <-> (er, H2)` with `x' = 1 - x`.
  3. Single-side half-occlusion masks BOTH `y_el`/`y_er` visibility AND keypoint regression
     masks (`vis_el`/`vis_er`) so occluded anchors never corrupt clean keypoint localization.
  4. Anti-shortcut dark-blob augmentation injects 1..4 bright blobs on 50% of dark negatives
     while applying only <= 4% subtle bloom on dark positives (zero twin-dot shortcut).
"""
from __future__ import annotations

import copy
import math
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import cv2
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F


def imread_gray_unicode(path: Path | str) -> Optional[np.ndarray]:
    """Windows Unicode-safe grayscale image reader (cv2.imread fails on CJK paths like `固件分析`!)."""
    p = Path(path)
    if not p.is_file():
        return None
    try:
        buf = np.frombuffer(p.read_bytes(), dtype=np.uint8)
        if buf.size == 0:
            return None
        return cv2.imdecode(buf, cv2.IMREAD_GRAYSCALE)
    except Exception:
        return None


def imwrite_unicode(path: Path | str, img: np.ndarray, ext: str = ".jpg") -> bool:
    """Windows Unicode-safe image writer (cv2.imwrite fails silently on CJK paths!)."""
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    ok, buf = cv2.imencode(ext, img)
    if not ok:
        return False
    p.write_bytes(buf.tobytes())
    return True


# ---------------------------------------------------------------------------
# Canonical 11-Pattern & Extended 24-Pattern Extreme Synthetic Stress Banks
# ---------------------------------------------------------------------------
def make_extreme_inputs_64_canonical() -> np.ndarray:
    """Canonical 11-pattern extreme bank matching xcsilent's 5-suite pure int64 gate."""
    rng = np.random.default_rng(777)
    idx = np.indices((64, 64))
    chk = (((idx[0] + idx[1]) % 2) * 255).astype(np.uint8)
    vstripe = ((idx[1] % 2) * 255).astype(np.uint8)
    hstripe = ((idx[0] % 2) * 255).astype(np.uint8)
    grad = np.tile(np.linspace(0, 255, 64, dtype=np.uint8), (64, 1))
    hl = np.zeros((64, 64), dtype=np.uint8)
    hl[26:38, 12:24] = 255
    hl[26:38, 40:52] = 255
    inv_hl = (255 - hl).astype(np.uint8)
    blocks = (((idx[0] // 8 + idx[1] // 8) % 2) * 255).astype(np.uint8)
    night_hl = np.full((64, 64), 14, dtype=np.uint8)
    cv2.circle(night_hl, (20, 34), 4, 255, -1)
    cv2.circle(night_hl, (44, 34), 4, 255, -1)
    return np.stack([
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
    ])


def make_extreme_inputs_64_v2() -> np.ndarray:
    """24-pattern adversarial extreme stress bank for 0.000000% pure int64 saturation."""
    rng = np.random.default_rng(20270102)
    yy, xx = np.indices((64, 64))
    chk1 = (((yy + xx) % 2) * 255).astype(np.uint8)
    chk2 = ((((yy // 2) + (xx // 2)) % 2) * 255).astype(np.uint8)
    chk4 = ((((yy // 4) + (xx // 4)) % 2) * 255).astype(np.uint8)
    chk8 = ((((yy // 8) + (xx // 8)) % 2) * 255).astype(np.uint8)
    vstripe1 = ((xx % 2) * 255).astype(np.uint8)
    hstripe1 = ((yy % 2) * 255).astype(np.uint8)
    vstripe2 = (((xx // 2) % 2) * 255).astype(np.uint8)
    hstripe2 = (((yy // 2) % 2) * 255).astype(np.uint8)
    diag_p = ((((xx + yy) // 2) % 2) * 255).astype(np.uint8)
    diag_m = ((((xx - yy) // 2) % 2) * 255).astype(np.uint8)
    grad_h = np.tile(np.linspace(0, 255, 64, dtype=np.uint8), (64, 1))
    grad_v = grad_h.T.copy()
    edge_v = ((xx >= 32) * 255).astype(np.uint8)
    edge_h = ((yy >= 32) * 255).astype(np.uint8)

    hl = np.zeros((64, 64), dtype=np.uint8)
    hl[26:38, 12:24] = 255
    hl[26:38, 40:52] = 255
    inv_hl = (255 - hl).astype(np.uint8)

    night_hl = np.full((64, 64), 12, dtype=np.uint8)
    cv2.circle(night_hl, (20, 34), 4, 255, -1)
    cv2.circle(night_hl, (44, 34), 4, 255, -1)

    bright_dots = np.full((64, 64), 245, dtype=np.uint8)
    cv2.circle(bright_dots, (20, 32), 5, 0, -1)
    cv2.circle(bright_dots, (44, 32), 5, 0, -1)

    ang = np.arctan2(yy - 31.5, xx - 31.5)
    starburst = ((np.sin(ang * 12.0) >= 0.0) * 255).astype(np.uint8)

    r_dist = np.hypot(xx - 31.5, yy - 31.5)
    rings = ((((r_dist // 3).astype(np.int32)) % 2) * 255).astype(np.uint8)

    snp = ((rng.random((64, 64)) > 0.5) * 255).astype(np.uint8)
    uni = rng.integers(0, 256, (64, 64), dtype=np.uint8)

    return np.stack([
        np.zeros((64, 64), dtype=np.uint8),
        np.full((64, 64), 255, dtype=np.uint8),
        chk1, chk2, chk4, chk8,
        vstripe1, hstripe1, vstripe2, hstripe2,
        diag_p, diag_m,
        grad_h, grad_v, edge_v, edge_h,
        hl, inv_hl, night_hl, bright_dots,
        starburst, rings, snp, uni,
    ])


def make_extreme_inputs_9_v2() -> np.ndarray:
    """12-pattern adversarial extreme stress bank for OV9 Stage-2 (9x9)."""
    rng = np.random.default_rng(20270109)
    yy, xx = np.indices((9, 9))
    chk1 = (((yy + xx) % 2) * 255).astype(np.uint8)
    chk2 = ((((yy // 2) + (xx // 2)) % 2) * 255).astype(np.uint8)
    vs = ((xx % 2) * 255).astype(np.uint8)
    hs = ((yy % 2) * 255).astype(np.uint8)
    edge = ((xx >= 4) * 255).astype(np.uint8)
    hl = np.zeros((9, 9), dtype=np.uint8)
    hl[3:6, 3:6] = 255
    inv_hl = (255 - hl).astype(np.uint8)
    night_hl = np.full((9, 9), 10, dtype=np.uint8)
    night_hl[3:6, 3:6] = 255
    snp = ((rng.random((9, 9)) > 0.5) * 255).astype(np.uint8)
    uni = rng.integers(0, 256, (9, 9), dtype=np.uint8)
    return np.stack([
        np.zeros((9, 9), dtype=np.uint8),
        np.full((9, 9), 255, dtype=np.uint8),
        chk1, chk2, vs, hs, edge, hl, inv_hl, night_hl, snp, uni,
    ])


def apply_night_defocus_stress(imgs_u8: np.ndarray, seed: int = 20260501) -> np.ndarray:
    """Deterministic Low-Light/Dusk + High-ISO + Defocus stress suite (ZERO synthetic headlight bloom)."""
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


# ---------------------------------------------------------------------------
# Shadow-Weight EMA for Smooth int16 Quantization Basins
# ---------------------------------------------------------------------------
class ModelEMA:
    """Exponential Moving Average of FP32 QAT shadow parameters with warmup decay.

    IMPORTANT: Only averages trainable `named_parameters()`, NEVER `named_buffers()`
    (such as `t3_ov*` integer shift exponents, which must remain bit-exact constants).
    """

    def __init__(self, model: nn.Module, decay: float = 0.995, warmup_steps: int = 400):
        self.decay = float(decay)
        self.warmup_steps = max(1, int(warmup_steps))
        self.updates = 0
        self.param_names = {n for n, _ in model.named_parameters()}
        self.shadow: Dict[str, torch.Tensor] = {
            k: v.detach().clone() for k, v in model.state_dict().items()
        }

    def reset_from(self, model: nn.Module) -> None:
        self.updates = 0
        self.param_names = {n for n, _ in model.named_parameters()}
        self.shadow = {k: v.detach().clone() for k, v in model.state_dict().items()}

    @torch.no_grad()
    def update(self, model: nn.Module) -> None:
        self.updates += 1
        d = self.decay * (1.0 - math.exp(-float(self.updates) / float(self.warmup_steps)))
        d = max(0.85, min(self.decay, d))
        msd = model.state_dict()
        for k, v in msd.items():
            if k in self.param_names and v.is_floating_point():
                self.shadow[k].mul_(d).add_(v.detach(), alpha=1.0 - d)
            else:
                self.shadow[k].copy_(v)

    def state_dict_cpu(self) -> Dict[str, torch.Tensor]:
        return {k: v.detach().cpu().clone() for k, v in self.shadow.items()}

    def apply_to(self, model: nn.Module) -> Dict[str, torch.Tensor]:
        """Load EMA weights into `model` and return previous live state dict."""
        backup = {k: v.detach().clone() for k, v in model.state_dict().items()}
        dev = next(model.parameters()).device
        model.load_state_dict({k: v.to(dev) for k, v in self.shadow.items()})
        return backup


# ---------------------------------------------------------------------------
# GPU Composable ISP Y-Channel Augmentation (Strictly Orthogonal to Eval Stress!)
# ---------------------------------------------------------------------------
class Stage1AugBank:
    """Precomputed GPU blur kernels and coordinate grids for zero-overhead v2 augmentation."""

    def __init__(self, device: torch.device):
        self.device = device
        ax = torch.arange(-3, 4, dtype=torch.float32, device=device)
        yy, xx = torch.meshgrid(ax, ax, indexing="ij")
        r2 = xx * xx + yy * yy

        def _gauss(sig: float) -> torch.Tensor:
            k = torch.exp(-r2 / (2.0 * sig * sig))
            return (k / k.sum()).view(1, 1, 7, 7)

        self.k_g_soft = _gauss(0.85)
        self.k_g_med = _gauss(1.45)
        self.k_g_strong = _gauss(2.25)

        # Horizontal, +20deg, -20deg, and vertical panning motion kernels
        k_h = torch.zeros((7, 7), dtype=torch.float32, device=device)
        k_h[3, 1:6] = 0.20
        k_v = k_h.T.clone()
        k_d1 = torch.zeros((7, 7), dtype=torch.float32, device=device)
        for t in range(1, 6):
            k_d1[t, t] = 0.20
        k_d2 = torch.flip(k_d1, dims=[1])

        self.k_mot_h = k_h.view(1, 1, 7, 7)
        self.k_mot_v = k_v.view(1, 1, 7, 7)
        self.k_mot_d1 = k_d1.view(1, 1, 7, 7)
        self.k_mot_d2 = k_d2.view(1, 1, 7, 7)

        coords = torch.arange(64, dtype=torch.float32, device=device)
        gy, gx = torch.meshgrid(coords, coords, indexing="ij")
        self.grid_x = gx.view(1, 1, 64, 64)
        self.grid_y = gy.view(1, 1, 64, 64)


def _apply_kernel_mask(x: torch.Tensor, mask: torch.Tensor, kernel: torch.Tensor) -> torch.Tensor:
    if not mask.any():
        return x
    xb = F.conv2d(F.pad(x[mask], (3, 3, 3, 3), mode="reflect"), kernel)
    out = x.clone()
    out[mask] = xb
    return out


def v2_gpu_stage1_aug(
    xb: torch.Tensor,
    yb: torch.Tensor,
    bank: Stage1AugBank,
    regime: str = "road_night",
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
    """Composable v2 ISP Y-channel augmentation (100% orthogonal to Poisson/DiskPSF/JPEG/Vignette eval).

    Returns:
      x_aug         : (B, 1, 64, 64) float32 in [0, 255]
      is_night      : (B,) bool — low-light/dusk/night sample flag
      neg_blob_b    : (B,) bool — negative sample with synthetic anti-shortcut blobs/blotches
      y_el          : (B,) float32 — left anchor score target (0 if occluded or negative)
      y_er          : (B,) float32 — right anchor score target (0 if occluded or negative)
      vis_el        : (B,) bool — left anchor keypoint regression visibility mask
      vis_er        : (B,) bool — right anchor keypoint regression visibility mask
    """
    B = xb.size(0)
    dev = xb.device
    x = xb.clone()

    # 1. Optical defocus / panning motion / LiveView pyramid resolution softening (applied BEFORE lighting!)
    r_blur = torch.rand(B, device=dev)
    if regime == "sky_twilight":
        # Preserve crisp high-frequency nose/wing silhouettes for telephoto airplanes vs distant birds/kites!
        x = _apply_kernel_mask(x, r_blur < 0.08, bank.k_g_soft)
        x = _apply_kernel_mask(x, (r_blur >= 0.08) & (r_blur < 0.14), bank.k_g_med)
        x = _apply_kernel_mask(x, (r_blur >= 0.14) & (r_blur < 0.17), bank.k_g_strong)
        x = _apply_kernel_mask(x, (r_blur >= 0.17) & (r_blur < 0.22), bank.k_mot_h)
        x = _apply_kernel_mask(x, (r_blur >= 0.22) & (r_blur < 0.245), bank.k_mot_d1)
        x = _apply_kernel_mask(x, (r_blur >= 0.245) & (r_blur < 0.27), bank.k_mot_d2)
        ds_prob, ds_choices = 0.10, (32, 32)
    else:
        x = _apply_kernel_mask(x, r_blur < 0.09, bank.k_g_soft)
        x = _apply_kernel_mask(x, (r_blur >= 0.09) & (r_blur < 0.19), bank.k_g_med)
        x = _apply_kernel_mask(x, (r_blur >= 0.19) & (r_blur < 0.27), bank.k_g_strong)
        x = _apply_kernel_mask(x, (r_blur >= 0.27) & (r_blur < 0.34), bank.k_mot_h)
        x = _apply_kernel_mask(x, (r_blur >= 0.34) & (r_blur < 0.38), bank.k_mot_d1)
        x = _apply_kernel_mask(x, (r_blur >= 0.38) & (r_blur < 0.42), bank.k_mot_d2)
        if regime == "macro_foliage":
            x = _apply_kernel_mask(x, (r_blur >= 0.42) & (r_blur < 0.45), bank.k_mot_v)
        ds_prob, ds_choices = 0.18, (22, 32)

    # Pyramid 2x/3x down-up softening (distant small target on 5-level LiveView pyramid!)
    ds_m = torch.rand(B, device=dev) < ds_prob
    if ds_m.any():
        ds_sz = ds_choices[0] if (torch.rand(1, device=dev).item() < 0.5) else ds_choices[1]
        x_ds = F.interpolate(
            F.interpolate(x[ds_m], size=(ds_sz, ds_sz), mode="area"),
            size=(64, 64), mode="bilinear", align_corners=False,
        )
        x = x.clone()
        x[ds_m] = x_ds

    # 2. Multi-regime lighting split tuned per subject domain
    if regime == "sky_twilight":
        p_night, p_haze = 0.20, 0.16
    elif regime == "macro_foliage":
        p_night, p_haze = 0.28, 0.22
    elif regime == "rail_mixed":
        p_night, p_haze = 0.34, 0.18
    elif regime == "moto_road":
        p_night, p_haze = 0.36, 0.16
    else:  # road_night (car)
        p_night, p_haze = 0.40, 0.14

    r_reg = torch.rand(B, device=dev)
    is_night = r_reg < p_night
    is_haze = (r_reg >= p_night) & (r_reg < p_night + p_haze)
    is_day = ~(is_night | is_haze)

    # (A) Daytime ISP Y-channel tone/contrast/gamma + S-curve + sensor noise
    if is_day.any():
        xd = x[is_day]
        bd = xd.size(0)
        p_day_aug = 0.62 if regime == "sky_twilight" else 0.78
        do_d = (torch.rand(bd, device=dev) < p_day_aug).view(bd, 1, 1, 1)
        a_lo, a_span = (0.68, 0.62) if regime == "sky_twilight" else (0.58, 0.78)
        b_span = 68.0 if regime == "sky_twilight" else 90.0
        alpha = torch.where(do_d, a_lo + torch.rand(bd, 1, 1, 1, device=dev) * a_span, torch.ones(bd, 1, 1, 1, device=dev))
        beta = torch.where(do_d, (torch.rand(bd, 1, 1, 1, device=dev) - 0.52) * b_span, torch.zeros(bd, 1, 1, 1, device=dev))
        xd = torch.clamp(xd * alpha + beta, 0.0, 255.0)
        gam = torch.where(
            do_d & (torch.rand(bd, 1, 1, 1, device=dev) < (0.40 if regime == "sky_twilight" else 0.50)),
            0.68 + torch.rand(bd, 1, 1, 1, device=dev) * 0.85,
            torch.ones(bd, 1, 1, 1, device=dev),
        )
        xd = torch.pow(torch.clamp(xd / 255.0, 1e-4, 1.0), gam) * 255.0
        # Mild S-curve contrast variation (Sony Creative Look Y tone)
        sc_m = do_d & (torch.rand(bd, 1, 1, 1, device=dev) < 0.28)
        if sc_m.any():
            u = torch.clamp(xd / 255.0, 0.0, 1.0)
            s_str = torch.empty(bd, 1, 1, 1, device=dev).uniform_(-0.22, 0.30)
            u_s = torch.clamp(u + s_str * torch.sin(2.0 * math.pi * u) / (2.0 * math.pi), 0.0, 1.0)
            xd = torch.where(sc_m, u_s * 255.0, xd)
        ns_m = do_d & (torch.rand(bd, 1, 1, 1, device=dev) < (0.38 if regime == "sky_twilight" else 0.50))
        ns_span = 10.0 if regime == "sky_twilight" else 18.0
        ns = torch.randn_like(xd) * (2.0 + torch.rand(bd, 1, 1, 1, device=dev) * ns_span)
        xd = torch.clamp(torch.where(ns_m, xd + ns, xd), 0.0, 255.0)
        x = x.clone()
        x[is_day] = xd

    # (B) High-key overcast / atmospheric haze / backlit silhouette
    neg_blob_global = torch.zeros(B, dtype=torch.bool, device=dev)
    if is_haze.any():
        xh = x[is_haze]
        bh = xh.size(0)
        is_sil = torch.rand((bh, 1, 1, 1), device=dev) < 0.45
        gain_h = torch.empty((bh, 1, 1, 1), device=dev).uniform_(0.48, 0.88)
        lift_h = torch.empty((bh, 1, 1, 1), device=dev).uniform_(28.0, 96.0)
        x_fog = xh * gain_h + lift_h
        gam_s = torch.empty((bh, 1, 1, 1), device=dev).uniform_(1.45, 2.35)
        x_sil = torch.pow(torch.clamp(xh / 255.0, 0.0, 1.0), gam_s) * 255.0 * 1.06 + 12.0
        xh = torch.where(is_sil, x_sil, x_fog)
        xh = torch.clamp(xh + torch.randn_like(xh) * 3.5, 0.0, 255.0)
        x = x.clone()
        x[is_haze] = xh

        # Anti-shortcut dark blotches / bokeh spots on high-key sky & macro foliage negatives
        p_dark_blotch = 0.35 if regime in ("sky_twilight", "macro_foliage") else 0.12
        nh_m = is_haze & (yb[:, 0] <= 0.5) & (torch.rand(B, device=dev) < p_dark_blotch)
        if nh_m.any():
            neg_blob_global = neg_blob_global | nh_m
            idx_nh = torch.where(nh_m)[0]
            nk = len(idx_nh)
            cx = torch.empty((nk, 1, 1, 1), device=dev).uniform_(15.0, 49.0)
            cy = torch.empty((nk, 1, 1, 1), device=dev).uniform_(15.0, 49.0)
            sx2 = torch.empty((nk, 1, 1, 1), device=dev).uniform_(2.0, 7.5) ** 2
            sy2 = torch.empty((nk, 1, 1, 1), device=dev).uniform_(1.5, 5.5) ** 2
            amp = torch.empty((nk, 1, 1, 1), device=dev).uniform_(60.0, 175.0)
            g = torch.exp(-((bank.grid_x - cx) ** 2 / (2.0 * sx2) + (bank.grid_y - cy) ** 2 / (2.0 * sy2)))
            x = x.clone()
            x[idx_nh] = torch.clamp(x[idx_nh] - amp * g, 0.0, 255.0)

    # (C) Low-light / dusk / night + 50% multi-pattern Anti-Shortcut bright blobs on negatives!
    if is_night.any():
        xn = x[is_night].clone()
        bn = xn.size(0)
        gain = torch.empty((bn, 1, 1, 1), device=dev).uniform_(0.16, 0.56)
        gamma = torch.empty((bn, 1, 1, 1), device=dev).uniform_(1.15, 2.20)
        floor = torch.empty((bn, 1, 1, 1), device=dev).uniform_(-3.0, 13.0)
        xn = torch.pow(torch.clamp(xn / 255.0, 0.0, 1.0), gamma) * 255.0 * gain + floor

        yn = yb[is_night]
        # Minimal headlight/nav-light bloom on ONLY 4% of night positives (zero twin-dot shortcut!)
        p_pos_bloom = 0.04 if regime in ("road_night", "rail_mixed", "moto_road") else 0.02
        pos_n = (yn[:, 0] > 0.5) & (torch.rand(bn, device=dev) < p_pos_bloom)
        if pos_n.any():
            p_idx = torch.where(pos_n)[0]
            np_k = len(p_idx)
            elx = yn[p_idx, 2:3].view(np_k, 1, 1, 1) * 64.0 + torch.empty((np_k, 1, 1, 1), device=dev).uniform_(-2.0, 2.0)
            ely = yn[p_idx, 3:4].view(np_k, 1, 1, 1) * 64.0 + torch.empty((np_k, 1, 1, 1), device=dev).uniform_(-2.0, 2.0)
            erx = yn[p_idx, 4:5].view(np_k, 1, 1, 1) * 64.0 + torch.empty((np_k, 1, 1, 1), device=dev).uniform_(-2.0, 2.0)
            ery = yn[p_idx, 5:6].view(np_k, 1, 1, 1) * 64.0 + torch.empty((np_k, 1, 1, 1), device=dev).uniform_(-2.0, 2.0)
            sig2 = torch.empty((np_k, 1, 1, 1), device=dev).uniform_(1.6, 3.4) ** 2
            amp = torch.empty((np_k, 1, 1, 1), device=dev).uniform_(50.0, 150.0)
            g_l = torch.exp(-((bank.grid_x - elx) ** 2 + (bank.grid_y - ely) ** 2) / (2.0 * sig2))
            g_r = torch.exp(-((bank.grid_x - erx) ** 2 + (bank.grid_y - ery) ** 2) / (2.0 * sig2))
            xn[p_idx] = xn[p_idx] + amp * torch.maximum(g_l, g_r)

        # Strong Multi-Pattern Anti-Shortcut on 50% of night negatives (horizontal twins, tilted twins,
        # asymmetric intensity twins, triple/quad lamps, vertical pairs, diffused bokeh!)
        neg_n = (yn[:, 0] <= 0.5) & (torch.rand(bn, device=dev) < 0.50)
        if neg_n.any():
            night_g_idx = torch.where(is_night)[0]
            n_idx = torch.where(neg_n)[0]
            neg_blob_global[night_g_idx[n_idx]] = True
            nn_k = len(n_idx)
            cx = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(18.0, 46.0)
            cy = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(18.0, 46.0)
            dx = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(6.5, 18.0)
            dy = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(-4.5, 4.5)
            sig2 = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(1.6, 4.8) ** 2
            amp1 = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(85.0, 240.0)
            amp2 = amp1 * torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(0.65, 1.0)
            g1 = amp1 * torch.exp(-((bank.grid_x - (cx - dx)) ** 2 + (bank.grid_y - (cy - dy)) ** 2) / (2.0 * sig2))
            g2 = amp2 * torch.exp(-((bank.grid_x - (cx + dx)) ** 2 + (bank.grid_y - (cy + dy)) ** 2) / (2.0 * sig2))
            blob = torch.maximum(g1, g2)
            r_kind = torch.rand((nn_k, 1, 1, 1), device=dev)
            g3 = amp2 * torch.exp(-((bank.grid_x - cx) ** 2 + (bank.grid_y - (cy + dy * 1.4)) ** 2) / (2.0 * sig2))
            g4 = amp1 * 0.85 * torch.exp(-((bank.grid_x - cx) ** 2 + (bank.grid_y - (cy - 9.0)) ** 2) / (2.0 * sig2))
            blob = torch.where(r_kind < 0.22, torch.maximum(blob, g3), blob)
            blob = torch.where((r_kind >= 0.22) & (r_kind < 0.34), torch.maximum(torch.maximum(blob, g3), g4), blob)
            blob = torch.where(r_kind > 0.88, g1, blob)
            xn[n_idx] = xn[n_idx] + blob

        # Heteroscedastic-like Gaussian sensor noise (orthogonal to Poisson!)
        iso_base = torch.empty((bn, 1, 1, 1), device=dev).uniform_(3.0, 12.0)
        iso_sig = iso_base * (0.75 + 0.50 * torch.sqrt(torch.clamp(xn / 255.0, 0.0, 1.0)))
        xn = torch.clamp(xn + torch.randn_like(xn) * iso_sig, 0.0, 255.0)
        x = x.clone()
        x[is_night] = xn

    # 3. Natural local-mean textured cutout (NO artificial pure-black square artifact!)
    cut_m = torch.rand(B, device=dev) < (0.14 if regime == "sky_twilight" else 0.24)
    if cut_m.any():
        idx_c = torch.where(cut_m)[0]
        x = x.clone()
        c_sz = 8
        ry = torch.randint(4, 60 - c_sz, (len(idx_c),), device=dev)
        rx = torch.randint(4, 60 - c_sz, (len(idx_c),), device=dev)
        means = x[idx_c].mean(dim=(2, 3), keepdim=True)
        for j, bi in enumerate(idx_c.tolist()):
            fill_v = torch.clamp(means[j] + torch.randn((1, c_sz, c_sz), device=dev) * 8.0, 0.0, 255.0)
            x[bi, :, ry[j] : ry[j] + c_sz, rx[j] : rx[j] + c_sz] = fill_v

    # 4. Single-side half-occlusion on 15% of positives with VISIBILITY-MASKED keypoint supervision!
    pos_m = yb[:, 0] > 0.5
    y_el = yb[:, 0].clone()
    y_er = yb[:, 0].clone()
    vis_el = pos_m.clone()
    vis_er = pos_m.clone()

    r_occ = torch.rand(B, device=dev)
    occ_l = pos_m & (r_occ < 0.075)
    occ_r = pos_m & (r_occ >= 0.075) & (r_occ < 0.150)
    if occ_l.any() or occ_r.any():
        x = x.clone()
        if occ_l.any():
            n_ol = int(occ_l.sum())
            lo_f, hi_f = (110.0, 235.0) if regime == "sky_twilight" else (15.0, 185.0)
            base_l = torch.empty((n_ol, 1, 1, 1), device=dev).uniform_(lo_f, hi_f)
            grad_l = torch.linspace(-12.0, 12.0, 30, device=dev).view(1, 1, 1, 30)
            x[occ_l, :, :, :30] = torch.clamp(
                base_l + grad_l + torch.randn((n_ol, 1, 64, 30), device=dev) * 5.0, 0.0, 255.0
            )
            y_el[occ_l] = 0.0
            vis_el[occ_l] = False
        if occ_r.any():
            n_or = int(occ_r.sum())
            lo_f, hi_f = (110.0, 235.0) if regime == "sky_twilight" else (15.0, 185.0)
            base_r = torch.empty((n_or, 1, 1, 1), device=dev).uniform_(lo_f, hi_f)
            grad_r = torch.linspace(12.0, -12.0, 30, device=dev).view(1, 1, 1, 30)
            x[occ_r, :, :, 34:] = torch.clamp(
                base_r + grad_r + torch.randn((n_or, 1, 64, 30), device=dev) * 5.0, 0.0, 255.0
            )
            y_er[occ_r] = 0.0
            vis_er[occ_r] = False

    return x, is_night, neg_blob_global, y_el, y_er, vis_el, vis_er


def v2_gpu_stage2_aug_24_to_9(
    x24: torch.Tensor,
    yb: torch.Tensor,
    p_night: float = 0.35,
) -> Tuple[torch.Tensor, torch.Tensor]:
    """Augment Stage-2 OV9 patches AT 24x24 FIRST, then area-downsample to 9x9 on GPU!

    Preserves sub-pixel shift fidelity for FB (dx, dy) regression and avoids tiny-grid noise distortion.
    """
    B = x24.size(0)
    dev = x24.device
    x = x24.float()

    # Horizontal flip with exact dx sign flip
    fl = torch.rand(B, device=dev) < 0.5
    if fl.any():
        x[fl] = torch.flip(x[fl], dims=[3])
        yb[fl, 1] = -yb[fl, 1]

    # Mild exposure/gamma/blur/noise at 24x24
    do_a = (torch.rand(B, device=dev) < 0.72).view(B, 1, 1, 1)
    alpha = torch.where(do_a, 0.60 + torch.rand(B, 1, 1, 1, device=dev) * 0.75, torch.ones(B, 1, 1, 1, device=dev))
    beta = torch.where(do_a, (torch.rand(B, 1, 1, 1, device=dev) - 0.52) * 80.0, torch.zeros(B, 1, 1, 1, device=dev))
    x = torch.clamp(x * alpha + beta, 0.0, 255.0)
    gam = torch.where(
        do_a & (torch.rand(B, 1, 1, 1, device=dev) < 0.45),
        0.65 + torch.rand(B, 1, 1, 1, device=dev) * 0.95,
        torch.ones(B, 1, 1, 1, device=dev),
    )
    x = torch.pow(torch.clamp(x / 255.0, 1e-4, 1.0), gam) * 255.0
    blur_m = do_a & (torch.rand(B, 1, 1, 1, device=dev) < 0.35)
    x = torch.where(blur_m, F.avg_pool2d(x, kernel_size=3, stride=1, padding=1), x)

    # Symmetric night darkening on BOTH positives & negatives (zero night drift!)
    is_n = torch.rand(B, device=dev) < p_night
    if is_n.any():
        nb = int(is_n.sum())
        gain = torch.empty((nb, 1, 1, 1), device=dev).uniform_(0.18, 0.54)
        gamma = torch.empty((nb, 1, 1, 1), device=dev).uniform_(1.20, 2.05)
        x = x.clone()
        x[is_n] = torch.clamp((torch.clamp(x[is_n] / 255.0, 0.0, 1.0) ** gamma) * 255.0 * gain, 0.0, 255.0)

    ns_m = (torch.rand(B, device=dev) < 0.55).view(B, 1, 1, 1)
    ns = torch.randn_like(x) * torch.where(is_n.view(B, 1, 1, 1), torch.full((B, 1, 1, 1), 7.0, device=dev), torch.full((B, 1, 1, 1), 10.0, device=dev))
    x = torch.clamp(torch.where(ns_m, x + ns, x), 0.0, 255.0)

    # Exact area downsample 24x24 -> 9x9 matching ISP pyramid ROI crop!
    x9 = F.interpolate(x, size=(9, 9), mode="area")
    return x9, is_n


# ---------------------------------------------------------------------------
# v2 Stage-1 Loss (Focal-BCE + Pairwise Top-K AUC + Peak Contrast + Wing/Sym KPT)
# ---------------------------------------------------------------------------
def _asym_focal_bce(logits: torch.Tensor, targets: torch.Tensor, gamma_pos: float = 0.5, gamma_neg: float = 1.5) -> torch.Tensor:
    """50/50 blend of standard BCE and gentle asymmetric focal BCE (preserves logit calibration)."""
    bce = F.binary_cross_entropy_with_logits(logits, targets, reduction="none")
    prob = torch.sigmoid(logits).detach()
    pt = torch.where(targets > 0.5, prob, 1.0 - prob)
    gamma = torch.where(targets > 0.5, torch.full_like(pt, gamma_pos), torch.full_like(pt, gamma_neg))
    mod = torch.pow(torch.clamp(1.0 - pt, min=1e-4), gamma)
    return 0.5 * bce + 0.5 * bce * (mod * 2.0)


def compute_stage1_loss_v2(
    out: Dict[str, torch.Tensor],
    yb: torch.Tensor,
    tb: torch.Tensor,
    is_night_b: torch.Tensor,
    neg_blob_b: torch.Tensor,
    y_el: torch.Tensor,
    y_er: torch.Tensor,
    vis_el: torch.Tensor,
    vis_er: torch.Tensor,
    sat_pen: torch.Tensor,
    sat_weight: float = 0.75,
) -> torch.Tensor:
    """SA_AED2_SA07 v2 multi-objective loss addressing all v1 bottlenecks."""
    dev = yb.device
    y_tgt = yb[:, 0]
    pos_m = y_tgt > 0.5
    y_pk = pos_m & (yb[:, 1] > 0.5)
    y_neg = ~pos_m

    fl_out = out["face_logit"]
    ll_out = out["l_logit"]
    rl_out = out["r_logit"]

    # 1. Sample weights (decoupled between H0 face_score and H1/H2 eye_scores!)
    w_f = torch.ones_like(y_tgt)
    w_f = torch.where(y_pk, torch.full_like(w_f, 1.90), w_f)
    w_f = torch.where(pos_m & is_night_b, w_f * 1.35, w_f)
    w_f = torch.where(tb == 2, torch.full_like(w_f, 1.40), w_f)   # Hard misaligned
    w_f = torch.where(tb == 4, torch.full_like(w_f, 1.75), w_f)   # Cross-class bio washout
    w_f = torch.where(tb == 5, torch.full_like(w_f, 1.50), w_f)   # Mined pure-neg hard windows
    w_f = torch.where(tb == 6, torch.full_like(w_f, 1.95), w_f)   # Domain-specific distractors (birds/kites/bicycles/etc.)
    w_f = torch.where(neg_blob_b, torch.maximum(w_f, torch.full_like(w_f, 2.05)), w_f)

    w_e = torch.ones_like(y_tgt)
    w_e = torch.where(pos_m, torch.full_like(w_e, 1.55), w_e)
    w_e = torch.where(pos_m & is_night_b, w_e * 1.30, w_e)
    w_e = torch.where(tb == 4, torch.full_like(w_e, 1.35), w_e)
    w_e = torch.where(tb == 5, torch.full_like(w_e, 0.70), w_e)   # Prevent H1/H2 collapse on mined negs
    w_e = torch.where(tb == 6, torch.full_like(w_e, 1.20), w_e)

    bce_f = (_asym_focal_bce(fl_out, y_tgt, gamma_pos=0.5, gamma_neg=1.5) * w_f).mean()
    bce_e = (
        _asym_focal_bce(ll_out, y_el, gamma_pos=0.4, gamma_neg=1.2) * w_e
        + _asym_focal_bce(rl_out, y_er, gamma_pos=0.4, gamma_neg=1.2) * w_e
    ).mean() * 0.5

    # 2. Direct Differentiable Top-K Pairwise Ranking Loss (Direct ROC-AUC Surrogate!)
    l_rank = torch.zeros((), device=dev)
    if pos_m.any() and y_neg.any():
        pos_l = fl_out[pos_m]
        neg_l = fl_out[y_neg]
        kp = min(24, int(pos_l.numel()))
        kn = min(32, int(neg_l.numel()))
        hard_pos = torch.topk(pos_l, k=kp, largest=False).values  # lowest-scoring positives
        hard_neg = torch.topk(neg_l, k=kn, largest=True).values   # highest-scoring negatives
        diff = hard_pos.unsqueeze(1) - hard_neg.unsqueeze(0)      # (kp, kn)
        l_rank = F.softplus(2.4 - diff).mean()

    # 3. Peak-vs-Misaligned Spatial Contrast (sharpens full-frame NMS peaks!)
    mis_m = tb == 2
    l_peak_contrast = torch.zeros((), device=dev)
    if y_pk.any() and mis_m.any():
        pk_l = fl_out[y_pk]
        ms_l = fl_out[mis_m]
        kp2 = min(16, int(pk_l.numel()))
        km2 = min(16, int(ms_l.numel()))
        diff_pm = torch.topk(pk_l, k=kp2, largest=False).values.unsqueeze(1) - torch.topk(ms_l, k=km2, largest=True).values.unsqueeze(0)
        l_peak_contrast = F.softplus(2.6 - diff_pm).mean()

    # 4. Operating-point hinge margins (linear hinge — NEVER quadratic on hard negs!)
    zero = torch.zeros((), device=dev)
    m_pos_pk = F.relu(4.5 - fl_out[y_pk]).mean() if y_pk.any() else zero
    pos_night_m = pos_m & is_night_b
    m_pos_nf = F.relu(2.6 - fl_out[pos_night_m]).mean() if pos_night_m.any() else zero
    m_neg_blob = F.relu(fl_out[neg_blob_b] + 3.2).mean() if neg_blob_b.any() else zero
    bio_m = tb == 4
    dom_m = tb == 6
    m_neg_bio = F.relu(fl_out[bio_m] + 3.6).mean() if bio_m.any() else zero
    m_neg_dom = F.relu(fl_out[dom_m] + 3.6).mean() if dom_m.any() else zero

    el_vis = y_el > 0.5
    er_vis = y_er > 0.5
    m_pos_e = (
        (F.relu(2.3 - ll_out[el_vis]).mean() if el_vis.any() else zero)
        + (F.relu(2.3 - rl_out[er_vis]).mean() if er_vis.any() else zero)
    ) * 0.5

    neg_l_all = fl_out[y_neg]
    m_neg_f = F.relu(neg_l_all + 3.2).mean() if y_neg.any() else zero
    if neg_l_all.numel() >= 16:
        m_hard_fp = F.relu(torch.topk(neg_l_all, k=16).values + 1.0).mean()
    else:
        m_hard_fp = zero

    # 5. Soft logit amplitude cap (prevents head saturation)
    l_cap = (
        (F.relu(torch.abs(fl_out) - 9.5) ** 2).mean()
        + (F.relu(torch.abs(ll_out) - 5.0) ** 2).mean()
        + (F.relu(torch.abs(rl_out) - 5.0) ** 2).mean()
    )

    # 6. Visibility-Masked Tight-Huber Keypoint Loss + Symmetry & L-R Ordering Regularizers!
    l_kpt = zero
    l_geom = zero
    if pos_m.any():
        eyes = out["eyes"]  # [elx, ely, erx, ery]
        nose = out["nose"]  # [nx, ny]
        kpt_w = torch.ones_like(y_tgt)
        kpt_w = torch.where(y_pk, torch.full_like(kpt_w, 1.50), kpt_w)
        kpt_w = torch.where(pos_m & is_night_b, kpt_w * 1.25, kpt_w)

        if vis_el.any():
            l_el = (F.smooth_l1_loss(eyes[vis_el, 0:2], yb[vis_el, 2:4], beta=0.012, reduction="none").mean(dim=1) * kpt_w[vis_el]).mean()
        else:
            l_el = zero
        if vis_er.any():
            l_er = (F.smooth_l1_loss(eyes[vis_er, 2:4], yb[vis_er, 4:6], beta=0.012, reduction="none").mean(dim=1) * kpt_w[vis_er]).mean()
        else:
            l_er = zero
        l_no = (F.smooth_l1_loss(nose[pos_m], yb[pos_m, 6:8], beta=0.012, reduction="none").mean(dim=1) * kpt_w[pos_m]).mean()
        l_kpt = 0.5 * (l_el + l_er) + 0.55 * l_no

        # Explicit geometry regularizers on fully visible (unoccluded) positives
        both_vis = vis_el & vis_er
        if both_vis.any():
            ep = eyes[both_vis]
            np_ = nose[both_vis]
            # Strict elx < erx margin
            l_ord = F.relu((ep[:, 0] - ep[:, 2]) + 0.12).mean()
            # Direct CP symmetry ratio optimization: dist(el, nose) == dist(er, nose)
            dl = torch.sqrt((ep[:, 0] - np_[:, 0]) ** 2 + (ep[:, 1] - np_[:, 1]) ** 2 + 1e-6)
            dr = torch.sqrt((ep[:, 2] - np_[:, 0]) ** 2 + (ep[:, 3] - np_[:, 1]) ** 2 + 1e-6)
            l_sym = F.smooth_l1_loss(dl, dr, beta=0.010)
            # Midpoint coherence: 0.5*(elx+erx) aligned with nx relative to GT
            pred_mid = 0.5 * (ep[:, 0] + ep[:, 2]) - np_[:, 0]
            gt_mid = 0.5 * (yb[both_vis, 2] + yb[both_vis, 4]) - yb[both_vis, 6]
            l_mid = F.smooth_l1_loss(pred_mid, gt_mid, beta=0.010)
            l_geom = 1.5 * l_ord + 1.2 * l_sym + 0.8 * l_mid

    # 7. Unused H4 & pose heads suppressed cleanly to 0 (prevents saturation!)
    l_aux = (out["h4"] ** 2).mean() + (out["pose"] ** 2).mean()

    return (
        1.55 * bce_f
        + 1.05 * bce_e
        + 0.32 * l_rank
        + 0.18 * l_peak_contrast
        + 0.48 * m_pos_pk
        + 0.24 * m_pos_nf
        + 0.48 * m_neg_blob
        + 0.28 * m_neg_bio
        + 0.34 * m_neg_dom
        + 0.35 * m_pos_e
        + 0.28 * m_neg_f
        + 0.32 * m_hard_fp
        + 0.30 * l_cap
        + 16.0 * l_kpt
        + 4.0 * l_geom
        + 0.20 * l_aux
        + sat_weight * sat_pen
    )
