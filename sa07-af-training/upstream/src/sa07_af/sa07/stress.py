"""Shared orthogonal camera-stress evaluation & exact fixed-point STE utilities.

IMPORTANT:
  `apply_orthogonal_camera_stress()` is strictly held out for EVALUATION ONLY
  and MUST NOT be used inside training augmentations! It simulates physical
  Sony A7 IV challenging conditions (low-light Poisson photon shot noise +
  readout noise, optical circular-disk bokeh defocus PSF, JPEG compression,
  radial vignetting) orthogonal to Albumentations/GPU training transforms.
"""
from __future__ import annotations

import cv2
import numpy as np
import torch


def ste_int16(x: torch.Tensor) -> torch.Tensor:
    q = torch.clamp(torch.round(x), -32768.0, 32767.0)
    return x + (q - x).detach()


def ste_int32(x: torch.Tensor) -> torch.Tensor:
    q = torch.clamp(torch.round(x), -2147483648.0, 2147483647.0)
    return x + (q - x).detach()


def ste_rshift(acc: torch.Tensor, shift: int, mode: str = "round") -> torch.Tensor:
    """Differentiable Straight-Through Estimator for hardware integer right-shift.

    Forward matches exact integer division (`round` or C-style `trunc` toward zero);
    backward passes straight-through gradient `1 / 2^shift`.
    """
    if shift <= 0:
        return acc
    scale = float(1 << shift)
    yf = acc / scale
    if mode == "round":
        yq = torch.floor(yf + 0.5)
    elif mode == "trunc":
        yq = torch.trunc(yf)
    elif mode == "floor":
        yq = torch.floor(yf)
    else:
        raise ValueError(f"Unknown shift mode: {mode}")
    return yf + (yq - yf).detach()


def _disk_psf(radius: float) -> np.ndarray:
    r = max(1, int(round(radius)))
    yy, xx = np.mgrid[-r : r + 1, -r : r + 1]
    k = ((xx * xx + yy * yy) <= (radius * radius + 0.25)).astype(np.float32)
    s = float(k.sum())
    return k / (s if s > 0 else 1.0)


def apply_orthogonal_camera_stress(
    imgs_u8: np.ndarray,
    seed: int = 202604,
    allow_affine: bool = True,
) -> np.ndarray:
    """Apply deterministic physical camera degradation orthogonal to training augs.

    Args:
        imgs_u8: (N, H, W) uint8 grayscale crops.
        seed: fixed seed for reproducible blind evaluation.
        allow_affine: False for landmark-regression crops (FDN) where GT coords stay fixed.
    """
    rng = np.random.default_rng(seed)
    N, H, W = imgs_u8.shape
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    cy, cx = (H - 1) * 0.5, (W - 1) * 0.5
    r2 = ((yy - cy) / max(cy, 1.0)) ** 2 + ((xx - cx) / max(cx, 1.0)) ** 2
    out = np.empty_like(imgs_u8)

    for i in range(N):
        im = imgs_u8[i].astype(np.float32)

        # 1) Mild roll/sub-pixel shift (only for classification patches, never FDN landmarks)
        if allow_affine and rng.random() < 0.60:
            ang = float(rng.uniform(-12.0, 12.0))
            sc = float(rng.uniform(0.90, 1.10))
            dx = float(rng.uniform(-0.06, 0.06)) * W
            dy = float(rng.uniform(-0.06, 0.06)) * H
            M = cv2.getRotationMatrix2D((cx, cy), ang, sc)
            M[0, 2] += dx
            M[1, 2] += dy
            im = cv2.warpAffine(im, M, (W, H), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)

        # 2) Optical circular-disk defocus PSF (not Gaussian/box)
        if rng.random() < 0.65:
            rad = float(rng.uniform(1.0, 2.0 if H <= 24 else 2.8))
            im = cv2.filter2D(im, -1, _disk_psf(rad), borderType=cv2.BORDER_REPLICATE)

        # 3) Radial lens vignetting + low-light linear underexposure
        if rng.random() < 0.80:
            vig = 1.0 - float(rng.uniform(0.10, 0.35)) * np.clip(r2, 0.0, 1.5)
            gain = float(rng.uniform(0.32, 0.88))
            im = np.clip(im * gain * vig, 0.0, 255.0)

        # 4) Physical Poisson photon shot noise + readout noise (high ISO 6400..25600)
        if rng.random() < 0.75:
            photons = float(rng.uniform(12.0, 45.0))
            lam = np.clip(im / 255.0, 0.0, 1.0) * photons
            noisy = rng.poisson(lam).astype(np.float32) / photons * 255.0
            read_std = float(rng.uniform(2.5, 9.0))
            im = np.clip(noisy + rng.normal(0.0, read_std, size=im.shape).astype(np.float32), 0.0, 255.0)

        # 5) Real JPEG block compression artifacts (high compression)
        if rng.random() < 0.55:
            q = int(rng.integers(22, 48))
            ok, enc = cv2.imencode(".jpg", np.clip(np.round(im), 0, 255).astype(np.uint8), [int(cv2.IMWRITE_JPEG_QUALITY), q])
            if ok:
                dec = cv2.imdecode(enc, cv2.IMREAD_GRAYSCALE)
                if dec is not None and dec.shape == (H, W):
                    im = dec.astype(np.float32)

        out[i] = np.clip(np.round(im), 0, 255).astype(np.uint8)
    return out


def gpu_train_aug_2d(
    x_u8: torch.Tensor,
    p_aug: float = 0.72,
    allow_affine: bool = True,
    max_rot_deg: float = 15.0,
    cutout_size: int = 5,
) -> tuple[torch.Tensor, torch.Tensor]:
    """Fast vectorized RTX 4060 training augmentation (strictly orthogonal to Poisson/DiskPSF/JPEG/Vignette eval).

    Args:
        x_u8: (B, 1, H, W) uint8/float tensor in [0, 255] on GPU.
    Returns:
        (x_aug_f32 [0, 255], is_clean_f32 {0.0, 1.0}).
    """
    import math
    import torch.nn.functional as F

    B, _, H, W = x_u8.shape
    dev = x_u8.device
    x = x_u8.float()
    do_a = torch.rand(B, device=dev) < p_aug
    is_clean = (~do_a).float()
    m = do_a.view(B, 1, 1, 1)

    if allow_affine:
        ang = (torch.rand(B, device=dev) * (2.0 * max_rot_deg) - max_rot_deg) * (math.pi / 180.0) * do_a.float()
        sc_a = 1.0 + (torch.rand(B, device=dev) * 0.24 - 0.12) * do_a.float()
        tx = (torch.rand(B, device=dev) * 0.14 - 0.07) * do_a.float()
        ty = (torch.rand(B, device=dev) * 0.14 - 0.07) * do_a.float()
        ca, sa = torch.cos(ang) / sc_a, torch.sin(ang) / sc_a
        theta = torch.zeros(B, 2, 3, device=dev)
        theta[:, 0, 0] = ca; theta[:, 0, 1] = -sa; theta[:, 0, 2] = tx
        theta[:, 1, 0] = sa; theta[:, 1, 1] = ca;  theta[:, 1, 2] = ty
        grid = F.affine_grid(theta, x.size(), align_corners=False)
        x = F.grid_sample(x, grid, mode="bilinear", padding_mode="border", align_corners=False)

    alpha = torch.where(m, 0.55 + torch.rand(B, 1, 1, 1, device=dev) * 0.80, torch.ones(B, 1, 1, 1, device=dev))
    beta = torch.where(m, (torch.rand(B, 1, 1, 1, device=dev) - 0.58) * 110.0, torch.zeros(B, 1, 1, 1, device=dev))
    x = torch.clamp(x * alpha + beta, 0.0, 255.0)
    gam = torch.where(m & (torch.rand(B, 1, 1, 1, device=dev) < 0.45), 0.58 + torch.rand(B, 1, 1, 1, device=dev) * 1.15, torch.ones(B, 1, 1, 1, device=dev))
    x = torch.pow(torch.clamp(x / 255.0, 1e-4, 1.0), gam) * 255.0
    blur_m = m & (torch.rand(B, 1, 1, 1, device=dev) < 0.45)
    x = torch.where(blur_m, F.avg_pool2d(x, kernel_size=3, stride=1, padding=1), x)
    # Mild 2x/3x downsample-upsample blur (18% prob) for distant small-face robustness
    ds_m = m & (torch.rand(B, 1, 1, 1, device=dev) < 0.18)
    if ds_m.any() and H >= 16 and W >= 16:
        sh, sw = max(6, H // 3), max(6, W // 3)
        x_ds = F.interpolate(F.interpolate(x, size=(sh, sw), mode="area"), size=(H, W), mode="bilinear", align_corners=False)
        x = torch.where(ds_m, x_ds, x)
    noise_m = m & (torch.rand(B, 1, 1, 1, device=dev) < 0.55)
    ns = torch.randn_like(x) * (5.0 + torch.rand(B, 1, 1, 1, device=dev) * 26.0)
    x = torch.clamp(torch.where(noise_m, x + ns, x), 0.0, 255.0)

    occ_m = do_a & (torch.rand(B, device=dev) < 0.32)
    if occ_m.any() and H > cutout_size + 4 and W > cutout_size + 4:
        idx_o = torch.where(occ_m)[0]
        ry = torch.randint(2, H - cutout_size - 2, (len(idx_o),), device=dev)
        rx = torch.randint(2, W - cutout_size - 2, (len(idx_o),), device=dev)
        for j, bi in enumerate(idx_o.tolist()):
            x[bi, :, ry[j] : ry[j] + cutout_size, rx[j] : rx[j] + cutout_size] = 0.0
    return x, is_clean

