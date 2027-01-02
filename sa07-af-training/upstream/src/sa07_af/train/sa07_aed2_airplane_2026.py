"""End-to-end Hardware-Exact 2026 QAT Pipeline for Dual-Dictionary Airplane AF
in Sony ILCE-7M4 v6.02 `SA_AED2_SA07` (Animal Eye AF v2 — 5-SA Parallel Dual-Dictionary Engine).

Built on the twice-adversarially-audited SA_AED2_SA07 v1 architecture & safeguards, tailored for Airplanes:
  - Dual-dictionary AR specialization matching real airplane geometry (COCO median AR ~ 2.49):
      * `dicA` (mode=2, 3 SA cores): Compact / Front / Approach / Climbing / Banking / 3/4 (AR <= 2.45, overlap <= 3.15)
      * `dicB` (mode=3, 2 SA cores): Side-profile / Cruise / Wide-wingspan / 3/4 (AR >= 2.05, overlap >= 1.35),
        using clean Q12 `dicA` T2/T3/T4 tables (`copy_tables_from_dica=True`) for 0% OV8 FC1 saturation headroom.
  - Exact verified SA_AED2_SA07 Viewer-Space H3/H1/H2 polarity + startup `_verify_official_polarity()` guard.
  - Domain-specific airplane lighting & anti-shortcut hardening:
      * 25% telephoto defocus bokeh / horizontal panning motion blur;
      * 22% high-key overcast / backlit silhouette augmentation;
      * 23% twilight/dusk airport augmentation + 45% anti-shortcut bright dots on twilight negatives;
      * 15% single-side half-occlusion for decoupled H1/H2 L/R selectivity;
      * Heavy flying-bird (COCO bird + CUB-200) & kite (COCO kite) sky-distractor suppression;
      * Dedicated 500-image Anti-Shortcut Gate (250 night twin dots + 250 bright-sky dark blotches).
  - 3-Round Persistent Pure Zero-Airplane Sliding-Window Hard-Negative Mining (from disjoint sky + general negs).
  - Exact Q7 (`1 << fa_q_out = 128.0`) `OV9 Stage-2` QAT with Stage-1 hard-negative anchor patches.
  - 3-Pool Split-Pool VA Full-Frame `s2f` calibration (`day_gen` + `day_sky_birds_kites` + `twilight_dots`),
    65,537-point ARM `0x265CB8` monotonic guard, 5-suite pure `int64` zero-sat gate, and 80+80 blind full-frame sims.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import time
from pathlib import Path
from typing import Dict, List, Tuple

os.environ.setdefault("NO_ALBUMENTATIONS_UPDATE", "1")
os.environ.setdefault("YOLO_OFFLINE", "true")
os.environ.setdefault("ULTRALYTICS_AUTOINSTALL", "false")

import cv2
import numpy as np
import torch
import torch.nn.functional as F
from sklearn.metrics import roc_auc_score

torch.backends.cuda.matmul.allow_tf32 = False
torch.backends.cudnn.allow_tf32 = False

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from datasets.fetch_aed2_airplane_2026 import (  # noqa: E402
    AED2_AIR_ROOT,
    DICA_NPZ,
    DICB_NPZ,
    RAW_TR_DIR,
    S2_NPZ,
    _build_val2017_locked_items_airplane,
    split_aed2_airplane_manifest,
)
from datasets.fetch_bed_car_2026 import (  # noqa: E402
    COCO_VAL_DIR,
    _box_iou_xywh,
)
from paths import EXPORT_DIR, SABIN_DIR  # noqa: E402
from sa07.aed2_stage1 import (  # noqa: E402
    TrueSA07Aed2Stage1,
    eval_s2f_exact,
    fit_s2f_table,
    run_int64_aed2_stage1,
)
from sa07.codec import (  # noqa: E402
    AED2_DIC1_SIZE,
    AED2_DIC2_SIZE,
    AED2_STAGE1_TENSORS,
    STAGE2_BASE_OFFSETS,
    STAGE2_TENSORS,
    unpack_stage2,
)
from sa07.stress import apply_orthogonal_camera_stress, gpu_train_aug_2d  # noqa: E402
from train.sa07_aed2_car_2026 import (  # noqa: E402
    _add_synthetic_streetlights_frame,
    _build_blur_kernels,
    _check_int64_zero_sat_aed2,
    _eval_aed2_s1,
    _eval_anti_shortcut,
    _eval_s2,
    _make_dark_twin_dot_negatives,
    _make_extreme_inputs_64,
    _make_extreme_inputs_9,
    _resize_24_to_9_batch,
    _strip_internal,
    _verify_official_polarity,
    apply_night_defocus_stress,
    run_int64_stage2_check,
)
from train.sa07_stage2_2026 import TrueSA07Stage2  # noqa: E402

CKPT_DIR = AED2_AIR_ROOT / "checkpoints"


def _make_airplane_anti_shortcut_negatives(
    neg_imgs_u8: np.ndarray, seed: int = 20260818, max_n: int = 500
) -> np.ndarray:
    """50/50 Anti-shortcut suite for Airplanes:
      - Half: darkened backgrounds with twin bright navigation/runway light dots;
      - Half: bright overcast/sky-gradient backgrounds with dark bird/dust/cloud blotches.
    """
    n_half = min(max_n // 2, len(neg_imgs_u8) // 2)
    dark_dots = _make_dark_twin_dot_negatives(neg_imgs_u8[:n_half], seed=seed, max_n=n_half)
    rng = np.random.default_rng(seed + 17)
    yy, xx = np.mgrid[0:64, 0:64].astype(np.float32)
    sky_blobs = np.empty((n_half, 64, 64), dtype=np.uint8)
    for i in range(n_half):
        base_v = float(rng.uniform(175.0, 238.0))
        grad = float(rng.uniform(-28.0, 28.0)) * (yy / 64.0)
        f = np.full((64, 64), base_v, dtype=np.float32) + grad
        # Soft cloud texture from source neg image
        src = neg_imgs_u8[n_half + i].astype(np.float32)
        f = 0.80 * f + 0.20 * cv2.GaussianBlur(src, (11, 11), 3.0)
        n_b = int(rng.integers(1, 4))
        for _ in range(n_b):
            cx = float(rng.uniform(14.0, 50.0))
            cy = float(rng.uniform(14.0, 50.0))
            sx = float(rng.uniform(2.0, 7.5))
            sy = float(rng.uniform(1.5, 5.0))
            amp = float(rng.uniform(70.0, 175.0))
            g = np.exp(-((xx - cx) ** 2 / (2.0 * sx * sx) + (yy - cy) ** 2 / (2.0 * sy * sy)))
            f = f - amp * g
        f = f + rng.normal(0.0, 3.5, (64, 64)).astype(np.float32)
        sky_blobs[i] = np.clip(np.round(f), 0, 255).astype(np.uint8)
    return np.concatenate([dark_dots, sky_blobs], axis=0)


def gpu_airplane_aug_64(
    xb: torch.Tensor,
    yb: torch.Tensor,
    k_def1: torch.Tensor,
    k_def2: torch.Tensor,
    k_mot: torch.Tensor,
    grid_x: torch.Tensor,
    grid_y: torch.Tensor,
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
    """Domain-specific Airplane Augmentation (Telephoto Blur + Backlit Sky + Twilight Anti-Shortcut + Single-Side Occlusion)."""
    B = xb.size(0)
    dev = xb.device

    # 1. Telephoto defocus bokeh (15%) or panning motion blur (10%)
    r_blur = torch.rand(B, device=dev)
    m_d1 = r_blur < 0.09
    m_d2 = (r_blur >= 0.09) & (r_blur < 0.15)
    m_mo = (r_blur >= 0.15) & (r_blur < 0.25)
    x = xb
    if m_d1.any():
        x_b = F.conv2d(F.pad(x[m_d1], (3, 3, 3, 3), mode="reflect"), k_def1)
        x = x.clone()
        x[m_d1] = x_b
    if m_d2.any():
        x_b = F.conv2d(F.pad(x[m_d2], (3, 3, 3, 3), mode="reflect"), k_def2)
        x = x.clone()
        x[m_d2] = x_b
    if m_mo.any():
        x_b = F.conv2d(F.pad(x[m_mo], (3, 3, 3, 3), mode="reflect"), k_mot)
        x = x.clone()
        x[m_mo] = x_b

    # 2. Split into 22% High-key/Backlit Sky, 24% Twilight/Night, 54% General Daytime
    r_mode = torch.rand(B, device=dev)
    is_haze = r_mode < 0.22
    is_night = (r_mode >= 0.22) & (r_mode < 0.46)
    x_out, _ = gpu_train_aug_2d(x, p_aug=0.70, allow_affine=False, cutout_size=7)

    # (A) High-key / Overcast haze / Backlit silhouette simulation
    if is_haze.any():
        xh = x[is_haze].clone()
        bh = xh.size(0)
        # Either lift haze floor (silver plane in fog) OR crush shadow contrast (dark silhouette vs bright sky)
        is_sil = torch.rand((bh, 1, 1, 1), device=dev) < 0.45
        gain_h = torch.empty((bh, 1, 1, 1), device=dev).uniform_(0.55, 0.90)
        lift_h = torch.empty((bh, 1, 1, 1), device=dev).uniform_(28.0, 95.0)
        x_fog = xh * gain_h + lift_h
        gam_s = torch.empty((bh, 1, 1, 1), device=dev).uniform_(1.45, 2.30)
        x_sil = torch.pow(torch.clamp(xh / 255.0, 0.0, 1.0), gam_s) * 255.0 * 1.08 + 14.0
        xh = torch.where(is_sil, x_sil, x_fog)
        xh = torch.clamp(xh + torch.randn_like(xh) * 3.0, 0.0, 255.0)
        x_out = x_out.clone()
        x_out[is_haze] = xh

    # (B) Twilight / Dusk / Night Airport + Anti-Shortcut bright blobs on 45% of twilight negatives
    neg_blob_global = torch.zeros(B, dtype=torch.bool, device=dev)
    if is_night.any():
        xn = x[is_night].clone()
        bn = xn.size(0)
        gain = torch.empty((bn, 1, 1, 1), device=dev).uniform_(0.22, 0.58)
        gamma = torch.empty((bn, 1, 1, 1), device=dev).uniform_(1.18, 2.05)
        floor = torch.empty((bn, 1, 1, 1), device=dev).uniform_(-2.0, 12.0)
        xn = torch.pow(torch.clamp(xn / 255.0, 0.0, 1.0), gamma) * 255.0 * gain + floor

        yn = yb[is_night]
        # Only 5% of twilight positives get subtle nav-light bloom (zero shortcut incentive)
        pos_n = (yn[:, 0] > 0.5) & (torch.rand(bn, device=dev) < 0.05)
        if pos_n.any():
            p_idx = torch.where(pos_n)[0]
            np_k = len(p_idx)
            elx = yn[p_idx, 2:3].view(np_k, 1, 1, 1) * 64.0
            ely = yn[p_idx, 3:4].view(np_k, 1, 1, 1) * 64.0
            erx = yn[p_idx, 4:5].view(np_k, 1, 1, 1) * 64.0
            ery = yn[p_idx, 5:6].view(np_k, 1, 1, 1) * 64.0
            sig2 = torch.empty((np_k, 1, 1, 1), device=dev).uniform_(1.6, 3.0) ** 2
            amp = torch.empty((np_k, 1, 1, 1), device=dev).uniform_(55.0, 145.0)
            g_l = torch.exp(-((grid_x - elx) ** 2 + (grid_y - ely) ** 2) / (2.0 * sig2))
            g_r = torch.exp(-((grid_x - erx) ** 2 + (grid_y - ery) ** 2) / (2.0 * sig2))
            xn[p_idx] = xn[p_idx] + amp * torch.maximum(g_l, g_r)

        neg_n = (yn[:, 0] <= 0.5) & (torch.rand(bn, device=dev) < 0.45)
        if neg_n.any():
            night_global_idx = torch.where(is_night)[0]
            n_idx = torch.where(neg_n)[0]
            neg_blob_global[night_global_idx[n_idx]] = True
            nn_k = len(n_idx)
            cx = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(18.0, 46.0)
            cy = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(18.0, 46.0)
            dx = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(7.0, 17.0)
            dy = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(-3.5, 3.5)
            sig2 = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(1.8, 4.2) ** 2
            amp = torch.empty((nn_k, 1, 1, 1), device=dev).uniform_(85.0, 230.0)
            g1 = torch.exp(-((grid_x - (cx - dx)) ** 2 + (grid_y - (cy - dy)) ** 2) / (2.0 * sig2))
            g2 = torch.exp(-((grid_x - (cx + dx)) ** 2 + (grid_y - (cy + dy)) ** 2) / (2.0 * sig2))
            blob = torch.maximum(g1, g2)
            r_kind = torch.rand((nn_k, 1, 1, 1), device=dev)
            g3 = torch.exp(-((grid_x - cx) ** 2 + (grid_y - (cy + dy * 1.2)) ** 2) / (2.0 * sig2))
            blob = torch.where(r_kind < 0.25, torch.maximum(blob, g3), blob)
            blob = torch.where(r_kind > 0.85, g1, blob)
            xn[n_idx] = xn[n_idx] + amp * blob

        iso_sig = torch.empty((bn, 1, 1, 1), device=dev).uniform_(3.0, 10.5)
        xn = torch.clamp(xn + torch.randn_like(xn) * iso_sig, 0.0, 255.0)
        x_out = x_out.clone()
        x_out[is_night] = xn

    # (C) Anti-shortcut dark blotches on 15% of high-key sky negatives (stops cloud/dust/spot false locks!)
    neg_haze = is_haze & (yb[:, 0] <= 0.5) & (torch.rand(B, device=dev) < 0.30)
    if neg_haze.any():
        neg_blob_global = neg_blob_global | neg_haze
        nh_idx = torch.where(neg_haze)[0]
        nh_k = len(nh_idx)
        cx = torch.empty((nh_k, 1, 1, 1), device=dev).uniform_(16.0, 48.0)
        cy = torch.empty((nh_k, 1, 1, 1), device=dev).uniform_(16.0, 48.0)
        sx2 = torch.empty((nh_k, 1, 1, 1), device=dev).uniform_(2.2, 7.0) ** 2
        sy2 = torch.empty((nh_k, 1, 1, 1), device=dev).uniform_(1.5, 4.5) ** 2
        amp = torch.empty((nh_k, 1, 1, 1), device=dev).uniform_(60.0, 160.0)
        g = torch.exp(-((grid_x - cx) ** 2 / (2.0 * sx2) + (grid_y - cy) ** 2 / (2.0 * sy2)))
        x_out = x_out.clone()
        x_out[nh_idx] = torch.clamp(x_out[nh_idx] - amp * g, 0.0, 255.0)

    # 3. Single-side occlusion on 15% of positive airplanes -> decoupled H1 (LEFT) / H2 (RIGHT) selectivity!
    y_el = yb[:, 0].clone()
    y_er = yb[:, 0].clone()
    r_occ = torch.rand(B, device=dev)
    occ_l = (yb[:, 0] > 0.5) & (r_occ < 0.075)
    occ_r = (yb[:, 0] > 0.5) & (r_occ >= 0.075) & (r_occ < 0.150)
    if occ_l.any() or occ_r.any():
        x_out = x_out.clone()
        if occ_l.any():
            fill_l = torch.empty((int(occ_l.sum()), 1, 1, 1), device=dev).uniform_(140.0, 240.0)
            x_out[occ_l, :, :, :30] = fill_l
            y_el[occ_l] = 0.0
        if occ_r.any():
            fill_r = torch.empty((int(occ_r.sum()), 1, 1, 1), device=dev).uniform_(140.0, 240.0)
            x_out[occ_r, :, :, 34:] = fill_r
            y_er[occ_r] = 0.0

    return x_out, is_night, neg_blob_global, y_el, y_er


def _mine_pure_neg_sliding_windows_air(
    model: TrueSA07Aed2Stage1,
    device: torch.device,
    slot_label: str,
    round_idx: int,
    max_crops: int = 20000,
    score_th: float = 0.35,
) -> np.ndarray:
    """Mine real sliding-window false positives STRICTLY from disjoint PURE ZERO-AIRPLANE train2017 images
    (both sky birds/kites and general outdoor/indoor scenes, plus twilight-dot variants!)."""
    t0 = time.time()
    model.eval()
    tr_items, _, _, _, _ = split_aed2_airplane_manifest()
    scan_its = [it for it in tr_items if it["role"] in ("neg_sky", "neg_gen")]
    rng = np.random.default_rng((20260611 if slot_label == "dicA" else 20260622) + round_idx * 97)

    mined: List[Tuple[float, np.ndarray]] = []
    seen_md5 = set()
    print(
        f"\n=== [{slot_label} Mine-R{round_idx}] PURE ZERO-AIRPLANE SLIDING-WINDOW MINING "
        f"({len(scan_its)} disjoint sky+gen train2017 imgs, th>={score_th}) ===",
        flush=True,
    )

    for idx_im, it in enumerate(scan_its):
        g = cv2.imread(str(RAW_TR_DIR / it["file_name"]), cv2.IMREAD_GRAYSCALE)
        if g is None or min(g.shape) < 80:
            continue
        mode_m = idx_im % 12
        if mode_m in (0, 1):
            g = np.clip(
                np.round(((g.astype(np.float32) / 255.0) ** 1.65) * 255.0 * 0.36 + rng.normal(0, 6.0, g.shape)),
                0, 255,
            ).astype(np.uint8)
            if mode_m == 1:
                H0, W0 = g.shape
                for _ in range(3):
                    cx0 = int(rng.integers(24, max(25, W0 - 24)))
                    cy0 = int(rng.integers(24, max(25, H0 - 24)))
                    dx0 = int(rng.integers(10, 26))
                    cv2.circle(g, (max(0, cx0 - dx0), cy0), int(rng.integers(3, 7)), 245, -1)
                    cv2.circle(g, (min(W0 - 1, cx0 + dx0), cy0), int(rng.integers(3, 7)), 245, -1)
                g = cv2.GaussianBlur(g, (5, 5), 1.4)

        H, W = g.shape
        md = min(H, W)
        ws_list = sorted(set(int(round(md * r)) for r in (0.18, 0.25, 0.34, 0.46, 0.62, 0.80, 0.96) if int(round(md * r)) >= 40))
        crops = []
        for ws in ws_list:
            st = max(16, int(round(ws * 0.24)))
            xs = list(range(0, max(1, W - ws + 1), st))
            if xs[-1] != W - ws:
                xs.append(max(0, W - ws))
            ys = list(range(0, max(1, H - ws + 1), st))
            if ys[-1] != H - ws:
                ys.append(max(0, H - ws))
            for y0 in ys:
                for x0 in xs:
                    crops.append(cv2.resize(g[y0 : y0 + ws, x0 : x0 + ws], (64, 64), interpolation=cv2.INTER_AREA))
        if not crops:
            continue
        arr = np.stack(crops)
        scores = []
        with torch.no_grad():
            for i in range(0, len(arr), 512):
                xb = torch.from_numpy(arr[i : i + 512, None].astype(np.float32)).to(device)
                scores.append(model(xb)["face_prob"].cpu().numpy())
        sc = np.concatenate(scores, 0)
        hit_idx = np.where(sc >= score_th)[0]
        if len(hit_idx) > 0:
            order = hit_idx[np.argsort(sc[hit_idx])[::-1][:24]]
            for k in order:
                c = arr[k]
                h = hashlib.md5(c.tobytes()).digest()
                if h not in seen_md5:
                    seen_md5.add(h)
                    mined.append((float(sc[k]), c))
        if (idx_im + 1) % 500 == 0:
            print(f"  [{slot_label} Mine-R{round_idx}] {idx_im+1}/{len(scan_its)} imgs -> {len(mined):,} hard negs ({time.time()-t0:.1f}s)", flush=True)

    mined.sort(key=lambda x: x[0], reverse=True)
    mined = mined[:max_crops]
    if not mined:
        out_arr = np.zeros((0, 64, 64), dtype=np.uint8)
    else:
        top_sc = [m[0] for m in mined]
        print(
            f"  >>> [{slot_label} Mine-R{round_idx}] Mined {len(mined):,} PURE ZERO-AIRPLANE hard negs in {time.time()-t0:.1f}s "
            f"(min={min(top_sc):.3f}, med={np.median(top_sc):.3f}, >=0.90: {sum(s >= 0.90 for s in top_sc):,})",
            flush=True,
        )
        out_arr = np.stack([m[1] for m in mined]).astype(np.uint8)
    CKPT_DIR.mkdir(parents=True, exist_ok=True)
    np.save(CKPT_DIR / f"hard_negs_{slot_label}_r{round_idx}.npy", out_arr)
    return out_arr


def _run_aed2_s1_round_air(
    model: TrueSA07Aed2Stage1,
    dic1_tpl: bytes,
    dic2_tpl: bytes,
    target_slot: str,
    copy_tables_from_dica: bool,
    device: torch.device,
    tr_x_gpu: torch.Tensor,
    tr_y_gpu: torch.Tensor,
    tr_tag_gpu: torch.Tensor,
    pos_idx_gpu: torch.Tensor,
    neg_idx_gpu: torch.Tensor,
    hard_x_gpu: torch.Tensor | None,
    va_x: np.ndarray,
    va_y: np.ndarray,
    va_tag: np.ndarray,
    va_anti_dots: np.ndarray,
    epochs: int,
    batch_size: int,
    steps_per_ep: int,
    base_lr: float,
    pos_frac: float,
    hard_frac: float,
    round_name: str,
    sat_ratio: float = 0.72,
    ext_sat_weight: float = 4.5,
    ext_every: int = 2,
) -> dict:
    param_groups = []
    for name, _, _, _ in AED2_STAGE1_TENSORS:
        p = getattr(model, name)
        std_v = float(p.detach().std().item()) if p.numel() > 1 else 0.0
        max_v = float(p.detach().abs().max().item())
        scale_ref = min(max(max(std_v, max_v * 0.20), 25.0), 3200.0)
        mult = 1.5 if name.startswith(("ov8_h", "ov8_fc1")) else 1.0
        param_groups.append({"params": [p], "lr": base_lr * scale_ref * mult, "weight_decay": 0.0})

    opt = torch.optim.AdamW(param_groups, betas=(0.9, 0.999), eps=1e-8, weight_decay=0.0)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs, eta_min=0.0)

    ext64_np = _make_extreme_inputs_64()
    ext64_t = torch.from_numpy(ext64_np[:, None].astype(np.float32)).to(device)
    va_sat_chk = np.concatenate([va_x[::20], va_anti_dots[:24], ext64_np], axis=0)
    k_def1, k_def2, k_mot = _build_blur_kernels(device)
    coords = torch.arange(64, dtype=torch.float32, device=device)
    grid_y, grid_x = torch.meshgrid(coords, coords, indexing="ij")
    grid_x = grid_x.view(1, 1, 64, 64)
    grid_y = grid_y.view(1, 1, 64, 64)

    n_pos_b = max(16, int(round(batch_size * pos_frac)))
    n_peak_b = int(round(n_pos_b * 0.45))
    n_nonpk_b = n_pos_b - n_peak_b
    n_hard_b = int(round(batch_size * hard_frac)) if (hard_x_gpu is not None and len(hard_x_gpu) > 0) else 0
    n_neg_b = batch_size - n_pos_b - n_hard_b
    hard_y_tmpl = torch.tensor([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, 0.0], device=device).view(1, 10)

    peak_idx_gpu = torch.where((tr_y_gpu[:, 0] > 0.5) & (tr_y_gpu[:, 1] > 0.5))[0]
    nonpk_pos_idx_gpu = torch.where((tr_y_gpu[:, 0] > 0.5) & (tr_y_gpu[:, 1] <= 0.5))[0]
    if len(peak_idx_gpu) == 0:
        peak_idx_gpu = pos_idx_gpu
    if len(nonpk_pos_idx_gpu) == 0:
        nonpk_pos_idx_gpu = pos_idx_gpu

    va_night_x = apply_night_defocus_stress(va_x, seed=20260651)
    best_score = -1e9
    best_state = None

    for ep in range(1, epochs + 1):
        t0 = time.time()
        model.train()
        loss_sum = 0.0
        sat_sum = 0.0

        for step in range(steps_per_ep):
            pi_pk = peak_idx_gpu[torch.randint(0, len(peak_idx_gpu), (n_peak_b,), device=device)]
            pi_np = nonpk_pos_idx_gpu[torch.randint(0, len(nonpk_pos_idx_gpu), (n_nonpk_b,), device=device)]
            ni = neg_idx_gpu[torch.randint(0, len(neg_idx_gpu), (n_neg_b,), device=device)]
            idx = torch.cat([pi_pk, pi_np, ni], dim=0)
            xb = tr_x_gpu[idx].unsqueeze(1).float()
            yb = tr_y_gpu[idx].clone()
            tb = tr_tag_gpu[idx]

            if n_hard_b > 0:
                hi = torch.randint(0, len(hard_x_gpu), (n_hard_b,), device=device)
                xb_h = hard_x_gpu[hi].unsqueeze(1).float()
                yb_h = hard_y_tmpl.expand(n_hard_b, 10).clone()
                tb_h = torch.full((n_hard_b,), 5, dtype=torch.int8, device=device)
                xb = torch.cat([xb, xb_h], dim=0)
                yb = torch.cat([yb, yb_h], dim=0)
                tb = torch.cat([tb, tb_h], dim=0)

            # Exact viewer-space horizontal flip matching H3 = [elx, ely, erx, ery]
            fl = torch.rand(xb.size(0), device=device) < 0.5
            if fl.any():
                xb[fl] = torch.flip(xb[fl], dims=[3])
                elx_o = yb[fl, 2].clone(); ely_o = yb[fl, 3].clone()
                erx_o = yb[fl, 4].clone(); ery_o = yb[fl, 5].clone()
                yb[fl, 2] = 1.0 - erx_o; yb[fl, 3] = ery_o
                yb[fl, 4] = 1.0 - elx_o; yb[fl, 5] = ely_o
                yb[fl, 6] = 1.0 - yb[fl, 6]

            xb_aug, is_night_b, neg_blob_b, y_el, y_er = gpu_airplane_aug_64(
                xb, yb, k_def1, k_def2, k_mot, grid_x, grid_y
            )
            smode = "trunc" if (ep > epochs - 4 and (step % 4 == 0)) else "round"
            out, sat_pen = model(xb_aug, shift_mode=smode, return_sat_pen=True, sat_ratio=sat_ratio)

            if step % ext_every == 0:
                _, sat_ext = model(ext64_t, shift_mode="round", return_sat_pen=True, sat_ratio=min(sat_ratio, 0.68))
                sat_pen = sat_pen + ext_sat_weight * sat_ext

            y_air = yb[:, 0]
            pos_m = y_air > 0.5
            y_pk = pos_m & (yb[:, 1] > 0.5)
            y_neg = ~pos_m

            w_f = torch.ones_like(y_air)
            w_f = torch.where(y_pk, torch.full_like(w_f, 1.85), w_f)
            w_f = torch.where(pos_m & is_night_b, w_f * 1.25, w_f)
            w_f = torch.where(tb == 2, torch.full_like(w_f, 1.30), w_f)
            w_f = torch.where(tb == 4, torch.full_like(w_f, 1.55), w_f)  # Heavy bird/animal bio washout
            w_f = torch.where(tb == 5, torch.full_like(w_f, 1.45), w_f)
            w_f = torch.where(neg_blob_b, torch.maximum(w_f, torch.full_like(w_f, 1.90)), w_f)

            w_e = torch.ones_like(y_air)
            w_e = torch.where(pos_m, torch.full_like(w_e, 1.50), w_e)
            w_e = torch.where(pos_m & is_night_b, w_e * 1.25, w_e)
            w_e = torch.where(tb == 4, torch.full_like(w_e, 1.25), w_e)
            w_e = torch.where(tb == 5, torch.full_like(w_e, 0.70), w_e)

            fl_out = out["face_logit"]
            ll_out = out["l_logit"]
            rl_out = out["r_logit"]

            bce_f = (F.binary_cross_entropy_with_logits(fl_out, y_air, reduction="none") * w_f).mean()
            bce_e = (
                F.binary_cross_entropy_with_logits(ll_out, y_el, reduction="none") * w_e
                + F.binary_cross_entropy_with_logits(rl_out, y_er, reduction="none") * w_e
            ).mean() * 0.5

            m_pos_f = F.relu(4.4 - fl_out[y_pk]).mean() if y_pk.any() else torch.zeros((), device=device)
            pos_night_m = pos_m & is_night_b
            m_pos_nf = F.relu(2.4 - fl_out[pos_night_m]).mean() if pos_night_m.any() else torch.zeros((), device=device)
            m_neg_blob = F.relu(fl_out[neg_blob_b] + 2.8).mean() if neg_blob_b.any() else torch.zeros((), device=device)
            el_vis = y_el > 0.5
            er_vis = y_er > 0.5
            m_pos_e = (
                (F.relu(2.2 - ll_out[el_vis]).mean() if el_vis.any() else torch.zeros((), device=device))
                + (F.relu(2.2 - rl_out[er_vis]).mean() if er_vis.any() else torch.zeros((), device=device))
            ) * 0.5

            neg_l = fl_out[y_neg]
            m_neg_f = F.relu(neg_l + 3.2).mean() if y_neg.any() else torch.zeros((), device=device)
            if neg_l.numel() >= 12:
                topk_n = torch.topk(neg_l, k=12).values
                m_hard_fp = F.relu(topk_n + 0.8).mean()
            else:
                m_hard_fp = torch.zeros((), device=device)

            l_cap = (
                (F.relu(torch.abs(fl_out) - 9.5) ** 2).mean()
                + (F.relu(torch.abs(ll_out) - 5.0) ** 2).mean()
                + (F.relu(torch.abs(rl_out) - 5.0) ** 2).mean()
            )

            l_kpt = (
                F.smooth_l1_loss(out["eyes"][pos_m], yb[pos_m, 2:6], beta=0.025)
                + 0.5 * F.smooth_l1_loss(out["nose"][pos_m], yb[pos_m, 6:8], beta=0.025)
            ) if pos_m.any() else torch.zeros((), device=device)

            l_aux = (out["h4"] ** 2).mean() + (out["pose"] ** 2).mean()

            loss = (
                1.6 * bce_f
                + 1.1 * bce_e
                + 0.42 * m_pos_f
                + 0.22 * m_pos_nf
                + 0.45 * m_neg_blob
                + 0.35 * m_pos_e
                + 0.30 * m_neg_f
                + 0.30 * m_hard_fp
                + 0.30 * l_cap
                + 12.0 * l_kpt
                + 0.20 * l_aux
                + 0.70 * sat_pen
            )
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 12.0)
            opt.step()
            with torch.no_grad():
                for p in model.parameters():
                    p.clamp_(-32767.0, 32767.0)

            loss_sum += float(loss.item())
            sat_sum += float(sat_pen.item())

        sched.step()

        if ep == 1 or ep % 2 == 0 or ep == epochs:
            mv = _eval_aed2_s1(model, device, va_x, va_y, va_tag, None, "round")
            mvn = _eval_aed2_s1(model, device, va_night_x, va_y, va_tag, None, "round")
            anti = _eval_anti_shortcut(model, device, va_anti_dots)
            d1_t, d2_t = model.export_to_bins(
                dic1_tpl, dic2_tpl, target_slot=target_slot, copy_tables_from_dica=copy_tables_from_dica
            )
            max_sat, any_ovf, sat_d = _check_int64_zero_sat_aed2(d1_t, d2_t, va_sat_chk, slot=target_slot)
            fp_score = max(0.0, 1.0 - mv["raw_neg_fp_90"] * 55.0)
            anti_pen = min(0.30, anti["fp_ge_45"] * 1.5 + anti["fp_ge_90"] * 3.0)
            comp = (
                0.24 * mv["auc_all"]
                + 0.12 * mvn["auc_all"]
                + 0.12 * mv["auc_misaligned"]
                + 0.10 * mv["auc_bio"]
                + 0.15 * mv["raw_peak_pass_90"]
                + 0.06 * mvn["all_pos_eye_max_80"]
                + 0.16 * fp_score
                + 0.05 * max(0.0, 1.0 - mv["mae_avg_px"] / 12.0)
                - anti_pen
                - (0.85 if (max_sat > 0.0 or any_ovf) else 0.0)
            )
            dt = time.time() - t0
            sat_str = f"{max_sat*100:.4f}%" if not sat_d else f"{max_sat*100:.4f}%({next(iter(sat_d.keys()))})"
            print(
                f"  [{round_name}] Ep {ep:02d}/{epochs} ({dt:4.1f}s) loss={loss_sum/steps_per_ep:.3f} satP={sat_sum/steps_per_ep:.4f} | "
                f"va AUC={mv['auc_all']:.4f} (nAUC={mvn['auc_all']:.4f} bio={mv['auc_bio']:.4f}) | "
                f"pk90={mv['raw_peak_pass_90']:.3f} fp90={mv['raw_neg_fp_90']:.5f} | "
                f"anti45={anti['fp_ge_45']:.3f}/90={anti['fp_ge_90']:.3f} | MAE={mv['mae_avg_px']:.2f}px | sat={sat_str} ovf={any_ovf} | sc={comp:.4f}",
                flush=True,
            )
            if comp > best_score and max_sat == 0.0 and not any_ovf:
                best_score = comp
                best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}

    if best_state is None:
        best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})
    CKPT_DIR.mkdir(parents=True, exist_ok=True)
    torch.save(best_state, CKPT_DIR / f"aed2_{round_name}.pt")
    return best_state


def train_aed2_airplane_slot(
    dic1_cur: bytes,
    dic2_cur: bytes,
    dic1_off: bytes,
    dic2_off: bytes,
    npz_path: Path,
    slot: str,
    r1_epochs: int = 12,
    r2_epochs: int = 10,
    r3_epochs: int = 8,
    batch_size: int = 256,
    base_lr: float = 0.0045,
    polish_zerosat: bool = False,
) -> Tuple[bytes, bytes, dict]:
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    npz = np.load(npz_path)
    tr_x, tr_y, tr_tag = npz["tr_x"], npz["tr_y"], npz["tr_tag"]
    va_x, va_y, va_tag = npz["va_x"], npz["va_y"], npz["va_tag"]
    te_x, te_y, te_tag = npz["te_x"], npz["te_y"], npz["te_tag"]

    print(
        f"\n================ [{slot}] AED2 AIRPLANE STAGE-1 QAT ({npz_path.name}, "
        f"tr={len(tr_x):,}, va={len(va_x):,}, te={len(te_x):,}) ================",
        flush=True,
    )
    _verify_official_polarity(dic1_off, dic2_off, tr_y)

    tr_x_gpu = torch.from_numpy(tr_x).to(device)
    tr_y_gpu = torch.from_numpy(tr_y).to(device)
    tr_tag_gpu = torch.from_numpy(tr_tag).to(device)
    pos_idx_gpu = torch.where(tr_y_gpu[:, 0] > 0.5)[0]
    neg_idx_gpu = torch.where(tr_y_gpu[:, 0] <= 0.5)[0]

    va_anti_dots = _make_airplane_anti_shortcut_negatives(va_x[va_y[:, 0] < 0.5], seed=20260811, max_n=300)
    te_anti_dots = _make_airplane_anti_shortcut_negatives(te_x[te_y[:, 0] < 0.5], seed=20260818, max_n=500)

    model = TrueSA07Aed2Stage1(dic1_off, dic2_off, slot="dicA", table_slot="dicA").to(device)
    copy_tbl = (slot == "dicB")

    off_va = _eval_aed2_s1(model, device, va_x, va_y, va_tag)
    print(f"  [{slot} official dicA baseline on airplane val] AUC={off_va['auc_all']:.4f} bio_mean={off_va['bio_mean_f']:.3f} lrOK={off_va['lr_order_ok']:.3f}", flush=True)

    if polish_zerosat and (CKPT_DIR / f"aed2_{slot}_air_R3.pt").exists():
        print(f"  [{slot}] Polishing from saved air_R3 checkpoint for strict 0.000000% 5-suite saturation (incl. chk)...", flush=True)
        model.load_state_dict(torch.load(CKPT_DIR / f"aed2_{slot}_air_R3.pt", map_location=device, weights_only=True))
        hard1 = np.load(CKPT_DIR / f"hard_negs_{slot}_r1.npy") if (CKPT_DIR / f"hard_negs_{slot}_r1.npy").exists() else np.zeros((0, 64, 64), dtype=np.uint8)
        hard2 = np.load(CKPT_DIR / f"hard_negs_{slot}_r2.npy") if (CKPT_DIR / f"hard_negs_{slot}_r2.npy").exists() else np.zeros((0, 64, 64), dtype=np.uint8)
        hard_pool = np.concatenate([hard2, hard1[:6000]], axis=0) if (len(hard1) > 0 and len(hard2) > 0) else (hard2 if len(hard2) > 0 else hard1)
        hard_pool_gpu = torch.from_numpy(hard_pool).to(device) if len(hard_pool) > 0 else None
        _run_aed2_s1_round_air(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, pos_idx_gpu, neg_idx_gpu, hard_pool_gpu,
            va_x, va_y, va_tag, va_anti_dots,
            epochs=4, batch_size=batch_size, steps_per_ep=140,
            base_lr=base_lr * 0.14, pos_frac=0.40, hard_frac=0.24,
            round_name=f"{slot}_air_R4_zerosat", sat_ratio=0.66, ext_sat_weight=7.5, ext_every=1,
        )
    else:
        with torch.no_grad():
            for h in range(9):
                scale_b = 0.05 if h == 4 else (0.50 if h in (3, 5) else 0.15)
                scale_w = 0.05 if h == 4 else (0.70 if h in (3, 5) else 0.40)
                getattr(model, f"ov8_h{h}_b").mul_(scale_b)
                getattr(model, f"ov8_h{h}_w").mul_(scale_w)

        # Round 1
        _run_aed2_s1_round_air(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, pos_idx_gpu, neg_idx_gpu, None,
            va_x, va_y, va_tag, va_anti_dots,
            epochs=r1_epochs, batch_size=batch_size, steps_per_ep=160,
            base_lr=base_lr, pos_frac=0.46, hard_frac=0.0, round_name=f"{slot}_air_R1", sat_ratio=0.74,
        )

        # Mine 1
        hard1 = _mine_pure_neg_sliding_windows_air(model, device, slot_label=slot, round_idx=1, max_crops=20000, score_th=0.35)
        hard1_gpu = torch.from_numpy(hard1).to(device) if len(hard1) > 0 else None

        # Round 2
        _run_aed2_s1_round_air(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, pos_idx_gpu, neg_idx_gpu, hard1_gpu,
            va_x, va_y, va_tag, va_anti_dots,
            epochs=r2_epochs, batch_size=batch_size, steps_per_ep=150,
            base_lr=base_lr * 0.30, pos_frac=0.42, hard_frac=0.22, round_name=f"{slot}_air_R2", sat_ratio=0.70,
        )

        # Mine 2
        hard2 = _mine_pure_neg_sliding_windows_air(model, device, slot_label=slot, round_idx=2, max_crops=20000, score_th=0.30)
        if len(hard1) > 0 and len(hard2) > 0:
            hard_pool = np.concatenate([hard2, hard1[:6000]], axis=0)
        elif len(hard2) > 0:
            hard_pool = hard2
        else:
            hard_pool = hard1
        hard_pool_gpu = torch.from_numpy(hard_pool).to(device) if len(hard_pool) > 0 else None

        # Round 3: final zero-sat polish WITH persistent hard negatives!
        _run_aed2_s1_round_air(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, pos_idx_gpu, neg_idx_gpu, hard_pool_gpu,
            va_x, va_y, va_tag, va_anti_dots,
            epochs=r3_epochs, batch_size=batch_size, steps_per_ep=140,
            base_lr=base_lr * 0.14, pos_frac=0.40, hard_frac=0.24, round_name=f"{slot}_air_R3", sat_ratio=0.66,
            ext_sat_weight=7.5, ext_every=1,
        )

    out_d1, out_d2 = model.export_to_bins(dic1_cur, dic2_cur, target_slot=slot, copy_tables_from_dica=copy_tbl)
    assert len(out_d1) == AED2_DIC1_SIZE and len(out_d2) == AED2_DIC2_SIZE

    chk_m = TrueSA07Aed2Stage1(out_d1, out_d2, slot=slot).to(device).eval()
    te_ortho_x = apply_orthogonal_camera_stress(te_x, seed=20260620, allow_affine=False)
    te_night_x = apply_night_defocus_stress(te_x, seed=20260651)
    te_clean = _eval_aed2_s1(chk_m, device, te_x, te_y, te_tag, None, "round")
    te_trunc = _eval_aed2_s1(chk_m, device, te_x, te_y, te_tag, None, "trunc")
    te_ortho = _eval_aed2_s1(chk_m, device, te_ortho_x, te_y, te_tag, None, "round")
    te_night = _eval_aed2_s1(chk_m, device, te_night_x, te_y, te_tag, None, "round")
    anti_te = _eval_anti_shortcut(chk_m, device, te_anti_dots)

    # Half-occlusion L/R selectivity check on blind locked_test positives
    pos_te = te_x[te_y[:, 0] > 0.5][:200]
    occ_l_arr = pos_te.copy(); occ_l_arr[:, :, :30] = 200
    occ_r_arr = pos_te.copy(); occ_r_arr[:, :, 34:] = 200
    with torch.no_grad():
        o_ol = chk_m(torch.from_numpy(occ_l_arr[:, None].astype(np.float32)).to(device))
        o_or = chk_m(torch.from_numpy(occ_r_arr[:, None].astype(np.float32)).to(device))
        lr_sel_l = float(torch.mean((o_ol["r_prob"] > o_ol["l_prob"]).float()).item())
        lr_sel_r = float(torch.mean((o_or["l_prob"] > o_or["r_prob"]).float()).item())

    # 5-SUITE PURE INT64 BIT-EXACT GATE
    print(f"  [{slot}] Running 5-SUITE pure int64 bit-exact gate...", flush=True)
    gate_x = np.concatenate([te_x, te_night_x[::6][:600], te_ortho_x[::6][:600], te_anti_dots, _make_extreme_inputs_64()], axis=0)
    int64_fp = []
    worst_sat: Dict[str, float] = {}
    any_ovf = False
    for i in range(0, len(gate_x), 256):
        pr64, st64 = run_int64_aed2_stage1(out_d1, out_d2, gate_x[i : i + 256], slot=slot)
        if i < len(te_x):
            int64_fp.append(pr64["face_prob"][: min(256, len(te_x) - i)])
        for lname, info in st64.items():
            if info["sat_rate"] > 0.0:
                worst_sat[lname] = max(worst_sat.get(lname, 0.0), info["sat_rate"])
            if info["int32_overflow"]:
                any_ovf = True
    int64_auc = round(float(roc_auc_score((te_y[:, 0] > 0.5).astype(int), np.concatenate(int64_fp, 0))), 4)

    rep = {
        "slot": slot,
        "official_val_on_airplanes": _strip_internal(off_va),
        "mined_hard_neg_r1": int(len(hard1)),
        "mined_hard_neg_r2": int(len(hard2)),
        "locked_test_clean_round": _strip_internal(te_clean),
        "locked_test_clean_trunc": _strip_internal(te_trunc),
        "locked_test_ortho_stress": _strip_internal(te_ortho),
        "locked_test_twilight_defocus_stress": _strip_internal(te_night),
        "locked_test_anti_shortcut": anti_te,
        "half_occlusion_lr_selectivity": {"occ_left_r_gt_l": round(lr_sel_l, 4), "occ_right_l_gt_r": round(lr_sel_r, 4)},
        "locked_test_int64_auc": int64_auc,
        "int64_any_int32_overflow": any_ovf,
        "int64_nonzero_sat_layers": {k: round(v, 6) for k, v in worst_sat.items()},
        "int64_zero_sat_pass": (len(worst_sat) == 0 and not any_ovf),
    }
    print(
        f"  >>> [{slot}] LOCKED TEST: clean AUC={te_clean['auc_all']:.4f} (int64={int64_auc:.4f}, trunc={te_trunc['auc_all']:.4f}, "
        f"ortho={te_ortho['auc_all']:.4f}, TWILIGHT={te_night['auc_all']:.4f}) | "
        f"anti_fp90={anti_te['fp_ge_90']:.4f} | occ_sel=({lr_sel_l:.3f},{lr_sel_r:.3f}) | "
        f"bio={te_clean['bio_mean_f']:.4f} MAE={te_clean['mae_avg_px']:.2f}px lrOK={te_clean['lr_order_ok']:.4f} | "
        f"5-suite zero_sat={rep['int64_zero_sat_pass']}",
        flush=True,
    )
    return out_d1, out_d2, rep


def train_stage2_aed2_airplane(
    dic2_with_s1: bytes,
    epochs: int = 36,
    batch_size: int = 256,
    lr: float = 0.004,
) -> Tuple[bytes, dict]:
    """Train OV9 Stage-2 using EXACT hardware Q7 scale (128.0) + Stage-1 hard-negative anchor patches."""
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    base_off = STAGE2_BASE_OFFSETS["aed2_dic2.bin"]
    npz = np.load(S2_NPZ)
    tr_x, tr_y, tr_tag = npz["tr_x"], npz["tr_y"], npz["tr_tag"]
    va_x, va_y, va_tag = npz["va_x"], npz["va_y"], npz["va_tag"]
    te_x, te_y, te_tag = npz["te_x"], npz["te_y"], npz["te_tag"]

    model = TrueSA07Stage2(dic2_with_s1, base_off, id_div_sc=True).to(device)
    fa_scale = float(1 << model.fa_q_out)
    print(
        f"\n================ [OV9 Stage-2] AED2 AIRPLANE ANCHOR REFINER QAT "
        f"(Q{model.fa_q_out} fa_scale={fa_scale:.0f}, tr={len(tr_x):,}, va={len(va_x):,}, te={len(te_x):,}) ================",
        flush=True,
    )
    off_va = _eval_s2(model, device, va_x, va_y, va_tag)
    print(f"  [Official AED2 OV9 on airplane val] AUC={off_va['auc_all']:.4f} pos_med={off_va['pos_median']:+.0f} neg_med={off_va['neg_median']:+.0f}", flush=True)

    pg = []
    for p in model.parameters():
        sc_ref = min(max(float(p.detach().std().item()) if p.numel() > 1 else float(p.detach().abs().max().item()) * 0.2, 40.0), 3000.0)
        pg.append({"params": [p], "lr": lr * sc_ref, "weight_decay": 0.0})
    opt = torch.optim.AdamW(pg, weight_decay=0.0)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs, eta_min=0.0)

    tr_x9_gpu = torch.from_numpy(_resize_24_to_9_batch(tr_x)).to(device)
    tr_y_gpu = torch.from_numpy(tr_y).to(device)
    pos_idx = torch.where(tr_y_gpu[:, 0] > 0.5)[0]
    neg_idx = torch.where(tr_y_gpu[:, 0] <= 0.5)[0]
    ext9_np = _make_extreme_inputs_9()
    ext9_t = torch.from_numpy(ext9_np[:, None].astype(np.float32) * 32.0).to(device)
    va_night_x = apply_night_defocus_stress(va_x, seed=20260652)

    s1_hard_patches = []
    for hn_name in ("hard_negs_dicA_r1.npy", "hard_negs_dicB_r1.npy", "hard_negs_dicA_r2.npy", "hard_negs_dicB_r2.npy"):
        hp = CKPT_DIR / hn_name
        if hp.exists():
            h_arr = np.load(hp)
            if len(h_arr) > 0:
                for im in h_arr[:3500]:
                    for cx_f, cy_f in ((0.34, 0.51), (0.66, 0.51)):
                        px, py = int(round(cx_f * 64)), int(round(cy_f * 64))
                        p18 = im[max(0, py - 9) : min(64, py + 9), max(0, px - 9) : min(64, px + 9)]
                        if p18.size >= 16:
                            s1_hard_patches.append(cv2.resize(p18, (9, 9), interpolation=cv2.INTER_AREA))
    s1_hard_gpu = torch.from_numpy(np.stack(s1_hard_patches).astype(np.uint8)).to(device) if s1_hard_patches else None
    print(f"  [OV9 Stage-2] Loaded {0 if s1_hard_gpu is None else len(s1_hard_gpu):,} Stage-1 hard-negative anchor patches!", flush=True)

    best_sc = -1e9
    best_state = None
    steps_per_ep = 140
    half_b = batch_size // 2
    n_s1h_b = (batch_size // 5) if (s1_hard_gpu is not None and len(s1_hard_gpu) > 0) else 0
    n_neg_b = batch_size - half_b - n_s1h_b

    for ep in range(1, epochs + 1):
        model.train()
        for step in range(steps_per_ep):
            pi = pos_idx[torch.randint(0, len(pos_idx), (half_b,), device=device)]
            ni = neg_idx[torch.randint(0, len(neg_idx), (n_neg_b,), device=device)]
            idx = torch.cat([pi, ni], dim=0)
            xb = tr_x9_gpu[idx].unsqueeze(1).float()
            yb = tr_y_gpu[idx].clone()
            if n_s1h_b > 0:
                hi = torch.randint(0, len(s1_hard_gpu), (n_s1h_b,), device=device)
                xb = torch.cat([xb, s1_hard_gpu[hi].unsqueeze(1).float()], dim=0)
                yb = torch.cat([yb, torch.zeros((n_s1h_b, 3), dtype=torch.float32, device=device)], dim=0)

            fl = torch.rand(xb.size(0), device=device) < 0.5
            if fl.any():
                xb[fl] = torch.flip(xb[fl], dims=[3])
                yb[fl, 1] = -yb[fl, 1]

            xb_aug, _ = gpu_train_aug_2d(xb, p_aug=0.65, allow_affine=False, cutout_size=2)
            is_n = torch.rand(xb.size(0), device=device) < 0.28
            if is_n.any():
                nb = int(is_n.sum())
                gain = torch.empty((nb, 1, 1, 1), device=device).uniform_(0.20, 0.55)
                gamma = torch.empty((nb, 1, 1, 1), device=device).uniform_(1.25, 2.00)
                noise = torch.randn((nb, 1, 9, 9), device=device) * 5.5
                xb_aug = xb_aug.clone()
                xb_aug[is_n] = torch.clamp((torch.clamp(xb_aug[is_n] / 255.0, 0.0, 1.0) ** gamma) * 255.0 * gain + noise, 0.0, 255.0)

            in_sc = (24.0, 32.0, 32.0, 32.0, 48.0)[step % 5]
            rmode = "trunc" if (ep > epochs - 6 and step % 4 == 0) else "round"
            fa, fb, pen = model(xb_aug * in_sc, rmode=rmode, return_pen=True)
            if step % 5 == 0:
                _, _, pen_e = model(ext9_t, rmode="round", return_pen=True)
                pen = pen + 2.5 * pen_e

            y_pos = yb[:, 0]
            pos_m = y_pos > 0.5
            neg_m = ~pos_m
            fa_logit = fa[:, 0] / fa_scale
            loss_cls = F.binary_cross_entropy_with_logits(fa_logit, y_pos)
            loss_op = (
                F.smooth_l1_loss(fa_logit[pos_m], torch.full((int(pos_m.sum()),), 2.0, device=device))
                + F.smooth_l1_loss(fa_logit[neg_m], torch.full((int(neg_m.sum()),), -2.0, device=device))
            ) * 0.25
            pos_night_m = pos_m & is_n
            neg_night_m = neg_m & is_n
            loss_np = F.relu(1.0 - fa_logit[pos_night_m]).mean() * 0.30 if pos_night_m.any() else torch.zeros((), device=device)
            loss_nn = F.relu(fa_logit[neg_night_m] + 1.0).mean() * 0.30 if neg_night_m.any() else torch.zeros((), device=device)

            fb_tgt = torch.clamp((0.5 + 0.5 * yb[pos_m, 1:3]) * 16384.0, 4096.0, 12288.0)
            loss_fb = F.smooth_l1_loss(fb[pos_m] / 4096.0, fb_tgt / 4096.0, beta=0.1) + 0.25 * ((fb - 8192.0) / 4096.0).pow(2).mean()

            loss = loss_cls + loss_op + loss_np + loss_nn + 0.8 * loss_fb + 4.5 * pen
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 25.0)
            opt.step()
            with torch.no_grad():
                for p in model.parameters():
                    p.clamp_(-32767.0, 32767.0)
        sched.step()

        if ep == 1 or ep % 6 == 0 or ep == epochs:
            mv = _eval_s2(model, device, va_x, va_y, va_tag)
            mvn = _eval_s2(model, device, va_night_x, va_y, va_tag)
            sc_v = (
                0.30 * mv["auc_all"]
                + 0.20 * mvn["auc_all"]
                + 0.20 * mv["pos_gt0_rate"]
                + 0.15 * mvn["pos_gt0_rate"]
                + 0.10 * (1.0 - mvn["neg_gt0_rate"])
                + 0.05 * (0.5 * (mv["fb_corr_dx"] + mv["fb_corr_dy"]))
                - (0.5 if mv["fa_sat_rate"] > 0 else 0.0)
            )
            print(
                f"  OV9 Ep {ep:02d}/{epochs} | day AUC={mv['auc_all']:.4f} (+{mv['pos_median']:.0f}/{mv['neg_median']:+.0f} gt0={mv['pos_gt0_rate']:.2f}/n={mv['neg_gt0_rate']:.2f}) | "
                f"twilight AUC={mvn['auc_all']:.4f} (+{mvn['pos_median']:.0f}/{mvn['neg_median']:+.0f} n={mvn['neg_gt0_rate']:.2f}) | sat={mv['fa_sat_rate']*100:.2f}% | sc={sc_v:.4f}",
                flush=True,
            )
            if sc_v > best_sc and mv["fa_sat_rate"] == 0.0:
                best_sc = sc_v
                best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}

    if best_state is None:
        best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})
    out_d2 = model.export_to_dic2(dic2_with_s1)

    assert len(out_d2) == AED2_DIC2_SIZE
    assert out_d2[:base_off] == dic2_with_s1[:base_off]
    assert out_d2[base_off + 0xCE00 :] == dic2_with_s1[base_off + 0xCE00 :]
    re_t, _, _ = unpack_stage2(out_d2, base_off)
    orig_t, _, _ = unpack_stage2(dic2_with_s1, base_off)
    assert np.array_equal(re_t["ID_k"], orig_t["ID_k"])
    for name, _, _, kind in STAGE2_TENSORS:
        if kind == "PAD4":
            assert np.all(re_t[name][:, 3] == 0)

    chk = TrueSA07Stage2(out_d2, base_off, id_div_sc=True).to(device).eval()
    te_ortho_x = apply_orthogonal_camera_stress(te_x, seed=20260622, allow_affine=False)
    te_night_x = apply_night_defocus_stress(te_x, seed=20260652)
    te_clean = _eval_s2(chk, device, te_x, te_y, te_tag, 32.0, "round")
    te_trunc = _eval_s2(chk, device, te_x, te_y, te_tag, 32.0, "trunc")
    te_ortho = _eval_s2(chk, device, te_ortho_x, te_y, te_tag, 32.0, "round")
    te_night = _eval_s2(chk, device, te_night_x, te_y, te_tag, 32.0, "round")

    x9_all = np.concatenate([
        _resize_24_to_9_batch(te_x),
        _resize_24_to_9_batch(te_night_x[::4]),
        _resize_24_to_9_batch(te_ortho_x[::4]),
        ext9_np,
    ], axis=0)
    s2_zero_sat = True
    s2_sat_layers: Dict[str, float] = {}
    for sc_v in (16, 32, 48):
        ok_sc, sat_sc = run_int64_stage2_check(out_d2, base_off, x9_all, sc=sc_v)
        if not ok_sc:
            s2_zero_sat = False
            for k, v in sat_sc.items():
                s2_sat_layers[f"sc{sc_v}_{k}"] = v
    print(
        f"  >>> OV9 LOCKED TEST (Q{model.fa_q_out}): clean AUC={te_clean['auc_all']:.4f} (pos={te_clean['pos_median']:+.0f}, neg={te_clean['neg_median']:+.0f}) | "
        f"TWILIGHT AUC={te_night['auc_all']:.4f} (pos={te_night['pos_median']:+.0f}, neg={te_night['neg_median']:+.0f}) | "
        f"4-suite int64_zero_sat={s2_zero_sat} ({s2_sat_layers})",
        flush=True,
    )
    return out_d2, {
        "fa_q_out": int(model.fa_q_out),
        "official_val_on_airplanes": off_va,
        "locked_test_clean_round": te_clean,
        "locked_test_clean_trunc": te_trunc,
        "locked_test_ortho_stress": te_ortho,
        "locked_test_twilight_stress": te_night,
        "int64_zero_sat_pass": s2_zero_sat,
        "int64_nonzero_sat_layers": s2_sat_layers,
    }


def calibrate_s2f_on_va_airplane(
    dic1: bytes,
    dic2: bytes,
    s2f_a_tpl: bytes,
    s2f_b_tpl: bytes,
    target_neg_frame_fp_a: float = 0.045,
    target_neg_frame_fp_b: float = 0.045,
) -> Tuple[bytes, bytes, dict]:
    """3-Pool Split-Pool VA Full-Frame s2f Calibration for Airplanes:
      1. `day_gen` (~140 disjoint daytime general scenes)
      2. `day_sky` (~85 disjoint daytime sky birds/kites scenes)
      3. `twilight_dots` (~70 twilight + synthetic bright-dot scenes)
    Sets `th_init = max(q_gen, q_sky, q_twilight)` so ALL three regimes stay <= target_fp!
    """
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    mA = TrueSA07Aed2Stage1(dic1, dic2, slot="dicA").to(device).eval()
    mB = TrueSA07Aed2Stage1(dic1, dic2, slot="dicB").to(device).eval()
    _, _, _, va_neg_sky, va_neg_gen = split_aed2_airplane_manifest()
    rng = np.random.default_rng(20260919)

    def _scan_raw(g: np.ndarray) -> Tuple[np.ndarray, np.ndarray]:
        H, W = g.shape
        md = min(H, W)
        ws_list = sorted(set(int(round(md * r)) for r in (0.18, 0.25, 0.34, 0.46, 0.62, 0.80, 0.96) if int(round(md * r)) >= 40))
        crops = []
        for ws in ws_list:
            st = max(16, int(round(ws * 0.22)))
            xs = list(range(0, max(1, W - ws + 1), st))
            if xs[-1] != W - ws:
                xs.append(max(0, W - ws))
            ys = list(range(0, max(1, H - ws + 1), st))
            if ys[-1] != H - ws:
                ys.append(max(0, H - ws))
            for y0 in ys:
                for x0 in xs:
                    crops.append(cv2.resize(g[y0 : y0 + ws, x0 : x0 + ws], (64, 64), interpolation=cv2.INTER_AREA))
        if not crops:
            return np.zeros(1, dtype=np.float32), np.zeros(1, dtype=np.float32)
        arr = np.stack(crops)
        scA_l, scB_l = [], []
        with torch.no_grad():
            for i in range(0, len(arr), 512):
                xb = torch.from_numpy(arr[i : i + 512, None].astype(np.float32)).to(device)
                scA_l.append(mA(xb)["face_prob"].cpu().numpy())
                scB_l.append(mB(xb)["face_prob"].cpu().numpy())
        return np.concatenate(scA_l, 0), np.concatenate(scB_l, 0)

    gen_maxA, gen_maxB = [], []
    sky_maxA, sky_maxB = [], []
    twi_maxA, twi_maxB = [], []
    all_nA, all_nB = [], []

    for idx_i, it in enumerate(va_neg_gen[:140]):
        g0 = cv2.imread(str(RAW_TR_DIR / it["file_name"]), cv2.IMREAD_GRAYSCALE)
        if g0 is None or min(g0.shape) < 80:
            continue
        scA, scB = _scan_raw(g0)
        gen_maxA.append(float(scA.max()))
        gen_maxB.append(float(scB.max()))
        if idx_i % 5 == 0:
            all_nA.append(scA); all_nB.append(scB)
        if idx_i % 2 == 0:
            gn = _add_synthetic_streetlights_frame(g0, rng)
            scAn, scBn = _scan_raw(gn)
            twi_maxA.append(float(scAn.max()))
            twi_maxB.append(float(scBn.max()))

    for idx_i, it in enumerate(va_neg_sky[:90]):
        g0 = cv2.imread(str(RAW_TR_DIR / it["file_name"]), cv2.IMREAD_GRAYSCALE)
        if g0 is None or min(g0.shape) < 80:
            continue
        scA, scB = _scan_raw(g0)
        sky_maxA.append(float(scA.max()))
        sky_maxB.append(float(scB.max()))
        if idx_i % 4 == 0:
            all_nA.append(scA); all_nB.append(scB)

    gen_A, gen_B = np.array(gen_maxA), np.array(gen_maxB)
    sky_A, sky_B = np.array(sky_maxA), np.array(sky_maxB)
    twi_A, twi_B = np.array(twi_maxA), np.array(twi_maxB)
    all_nA_a = np.concatenate(all_nA, 0)
    all_nB_a = np.concatenate(all_nB, 0)

    qA_gen = float(np.quantile(gen_A, 1.0 - target_neg_frame_fp_a))
    qA_sky = float(np.quantile(sky_A, 1.0 - target_neg_frame_fp_a))
    qA_twi = float(np.quantile(twi_A, 1.0 - target_neg_frame_fp_a))
    qB_gen = float(np.quantile(gen_B, 1.0 - target_neg_frame_fp_b))
    qB_sky = float(np.quantile(sky_B, 1.0 - target_neg_frame_fp_b))
    qB_twi = float(np.quantile(twi_B, 1.0 - target_neg_frame_fp_b))

    thA_init = float(np.clip(max(qA_gen, qA_sky, qA_twi), 0.50, 0.985))
    thB_init = float(np.clip(max(qB_gen, qB_sky, qB_twi), 0.50, 0.985))
    thA_trk = float(np.clip(max(float(np.quantile(gen_A, 0.50)), float(np.quantile(sky_A, 0.50))), 0.22, min(0.55, thA_init - 0.18)))
    thB_trk = float(np.clip(max(float(np.quantile(gen_B, 0.50)), float(np.quantile(sky_B, 0.50))), 0.22, min(0.55, thB_init - 0.18)))

    s2f_a, info_a = fit_s2f_table(all_nA_a, s2f_a_tpl, raw_init_th=thA_init, raw_track_th=thA_trk)
    s2f_b, info_b = fit_s2f_table(all_nB_a, s2f_b_tpl, raw_init_th=thB_init, raw_track_th=thB_trk)
    cA_chk, _ = eval_s2f_exact(np.array([thA_init, thA_trk], dtype=np.float32), s2f_a)
    cB_chk, _ = eval_s2f_exact(np.array([thB_init, thB_trk], dtype=np.float32), s2f_b)
    print(f"  [3-Pool VA s2f Calibration ({len(gen_A)} Gen + {len(sky_A)} Sky-Bird/Kite + {len(twi_A)} Twilight VA frames)]", flush=True)
    print(f"    dicA: gen={qA_gen:.4f}, sky={qA_sky:.4f}, twi={qA_twi:.4f} -> init={thA_init:.4f} (conf={cA_chk[0]:.4f}), trk={thA_trk:.4f} (conf={cA_chk[1]:.4f})", flush=True)
    print(f"    dicB: gen={qB_gen:.4f}, sky={qB_sky:.4f}, twi={qB_twi:.4f} -> init={thB_init:.4f} (conf={cB_chk[0]:.4f}), trk={thB_trk:.4f} (conf={cB_chk[1]:.4f})", flush=True)
    return s2f_a, s2f_b, {
        "dicA": info_a,
        "dicB": info_b,
        "q_pools": {
            "qA_gen": qA_gen, "qA_sky": qA_sky, "qA_twi": qA_twi,
            "qB_gen": qB_gen, "qB_sky": qB_sky, "qB_twi": qB_twi,
        },
    }


def sim_dual_dict_full_frame_airplane(
    dic1: bytes,
    dic2: bytes,
    s2f_a: bytes,
    s2f_b: bytes,
    n_pos_imgs: int = 80,
    n_neg_imgs: int = 80,
    scenario: str = "CLEAN_DAY",
) -> dict:
    """Blind 80+80 full-frame sliding-window simulation on disjoint COCO val2017 across 3 scenarios:
      - `CLEAN_DAY`: daytime airplanes vs general zero-airplane scenes
      - `SKY_BIRDS_KITES`: daytime airplanes vs disjoint val2017 sky bird & kite scenes!
      - `TWILIGHT_DEFOCUS`: twilight/defocused airplanes vs twilight + bright-dot zero-airplane scenes
    """
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    mA = TrueSA07Aed2Stage1(dic1, dic2, slot="dicA").to(device).eval()
    mB = TrueSA07Aed2Stage1(dic1, dic2, slot="dicB").to(device).eval()
    m2 = TrueSA07Stage2(dic2, STAGE2_BASE_OFFSETS["aed2_dic2.bin"], id_div_sc=True).to(device).eval()

    items = _build_val2017_locked_items_airplane()
    pos_items = [it for it in items if it["role"] == "pos"][:n_pos_imgs]
    if scenario == "SKY_BIRDS_KITES":
        neg_items = [it for it in items if it["role"] == "neg_sky"][:n_neg_imgs]
    else:
        neg_items = [it for it in items if it["role"] == "neg_gen"][:n_neg_imgs]
    rng = np.random.default_rng(20260717 if "TWILIGHT" in scenario else 20260711)

    def scan_image(gray: np.ndarray) -> Tuple[float, float, float, Tuple[int, int, int] | None, float, str, float]:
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
            return 0.0, 0.0, 0.0, None, 0.0, "none", 0.0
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

    pos_c, pos_cA, pos_cB, pos_hit_iou, pos_s2_gt0, pos_eye_m = [], [], [], [], [], []
    src_counts = {"dicA": 0, "dicB": 0}
    for it in pos_items:
        g = cv2.imread(str(COCO_VAL_DIR / it["file_name"]), cv2.IMREAD_GRAYSCALE)
        if g is None:
            continue
        air_boxes = [a["bbox"] for a in it["anns"]]
        if scenario == "TWILIGHT_DEFOCUS":
            g = cv2.GaussianBlur(g.astype(np.float32), (5, 5), sigmaX=1.25)
            g = np.clip(np.round(((g / 255.0) ** 1.60) * 255.0 * 0.38 + rng.normal(0, 6.0, g.shape)), 0, 255).astype(np.uint8)
        c, cA, cB, bx, s2b, src, emax = scan_image(g)
        pos_c.append(c); pos_cA.append(cA); pos_cB.append(cB); pos_eye_m.append(emax)
        if src in src_counts:
            src_counts[src] += 1
        pos_s2_gt0.append(1.0 if s2b > 0.0 else 0.0)
        if bx is not None:
            x0, y0, ws = bx
            cx, cy = x0 + 0.5 * ws, y0 + 0.5 * ws
            hit = any(
                (vb[0] - 0.18 * vb[2] <= cx <= vb[0] + 1.18 * vb[2] and vb[1] - 0.18 * vb[3] <= cy <= vb[1] + 1.18 * vb[3])
                or _box_iou_xywh((x0, y0, ws, ws), vb) >= 0.25
                for vb in air_boxes
            )
            pos_hit_iou.append(1.0 if hit else 0.0)

    neg_c, neg_c_gated = [], []
    for it in neg_items:
        g = cv2.imread(str(COCO_VAL_DIR / it["file_name"]), cv2.IMREAD_GRAYSCALE)
        if g is None:
            continue
        if scenario == "TWILIGHT_DEFOCUS":
            g = _add_synthetic_streetlights_frame(g, rng)
        c, _, _, _, s2b, _, _ = scan_image(g)
        neg_c.append(c)
        neg_c_gated.append(c if s2b > 0.0 else 0.0)

    pos_c_a = np.array(pos_c)
    pos_eye_a = np.array(pos_eye_m)
    lk_m = pos_c_a >= 0.98
    trk_m = pos_c_a >= 0.60
    auc_f = round(float(roc_auc_score([1] * len(pos_c) + [0] * len(neg_c), pos_c + neg_c)), 4)
    res = {
        "mode": scenario,
        "n_pos_imgs": len(pos_c),
        "n_neg_imgs": len(neg_c),
        "frame_auc_dual": auc_f,
        "pos_frame_lock_98_dual": round(float(np.mean(lk_m)), 4),
        "pos_frame_lock_98_dicA_only": round(float(np.mean(np.array(pos_cA) >= 0.98)), 4),
        "pos_frame_lock_98_dicB_only": round(float(np.mean(np.array(pos_cB) >= 0.98)), 4),
        "pos_frame_track_60_dual": round(float(np.mean(trk_m)), 4),
        "eye80_when_locked": round(float(np.mean(pos_eye_a[lk_m] >= 0.80)), 4) if lk_m.any() else 0.0,
        "eye80_when_tracking": round(float(np.mean(pos_eye_a[trk_m] >= 0.80)), 4) if trk_m.any() else 0.0,
        "neg_frame_fp_98_dual": round(float(np.mean(np.array(neg_c) >= 0.98)), 4),
        "neg_frame_fp_98_with_s2": round(float(np.mean(np.array(neg_c_gated) >= 0.98)), 4),
        "pos_frame_med": round(float(np.median(pos_c)), 4),
        "neg_frame_med": round(float(np.median(neg_c)), 4),
        "pos_top1_on_airplane_rate": round(float(np.mean(pos_hit_iou)), 4),
        "pos_stage2_confirm_gt0": round(float(np.mean(pos_s2_gt0)), 4),
        "winner_split": src_counts,
    }
    print(
        f"  >>> FULL-FRAME SIM [{scenario}] ({len(pos_c)} pos / {len(neg_c)} neg): frame_AUC={res['frame_auc_dual']:.4f} | "
        f"lock>=0.98 dual={res['pos_frame_lock_98_dual']:.3f} (dicA={res['pos_frame_lock_98_dicA_only']:.3f}, dicB={res['pos_frame_lock_98_dicB_only']:.3f}) | "
        f"track>=0.60={res['pos_frame_track_60_dual']:.3f} | eye>=.80(lk={res['eye80_when_locked']:.3f}, trk={res['eye80_when_tracking']:.3f}) | "
        f"neg_FP>=0.98={res['neg_frame_fp_98_dual']:.3f} (S2={res['neg_frame_fp_98_with_s2']:.3f}) | top1={res['pos_top1_on_airplane_rate']:.3f} | "
        f"S2_gt0={res['pos_stage2_confirm_gt0']:.3f} | win={src_counts}",
        flush=True,
    )
    return res


def main() -> None:
    parser = argparse.ArgumentParser(description="Train SA_AED2_SA07 v1 Dual-Dict Airplane AF for Sony A7 IV")
    parser.add_argument("--r1-epochs", type=int, default=12)
    parser.add_argument("--r2-epochs", type=int, default=10)
    parser.add_argument("--r3-epochs", type=int, default=8)
    parser.add_argument("--s2-epochs", type=int, default=36)
    parser.add_argument("--batch-size", type=int, default=256)
    parser.add_argument("--lr", type=float, default=0.0045)
    parser.add_argument("--recalibrate-s2f", action="store_true")
    parser.add_argument("--polish-zerosat", action="store_true", help="4-epoch strict zero-sat polish from air_R3 + reuse verified OV9")
    parser.add_argument("--stage", choices=("all", "dicA", "dicB", "finish"), default="all")
    args = parser.parse_args()

    t_all = time.time()
    dic1_off = (SABIN_DIR / "aed2_dic1.bin").read_bytes()
    dic2_off = (SABIN_DIR / "aed2_dic2.bin").read_bytes()
    s2f_a_off = (SABIN_DIR / "aed2_dica_s2f.bin").read_bytes()
    s2f_b_off = (SABIN_DIR / "aed2_dicb_s2f.bin").read_bytes()
    EXPORT_DIR.mkdir(parents=True, exist_ok=True)
    CKPT_DIR.mkdir(parents=True, exist_ok=True)

    p_d1 = EXPORT_DIR / "aed2_dic1_airplane_2026_qat.bin"
    p_d2 = EXPORT_DIR / "aed2_dic2_airplane_2026_qat.bin"
    p_sa = EXPORT_DIR / "aed2_dica_s2f_airplane_2026.bin"
    p_sb = EXPORT_DIR / "aed2_dicb_s2f_airplane_2026.bin"
    p_rep = EXPORT_DIR / "aed2_airplane_2026_report.json"

    if args.recalibrate_s2f:
        d1 = p_d1.read_bytes()
        d2_final = p_d2.read_bytes()
        s2f_a, s2f_b, ff_cal = calibrate_s2f_on_va_airplane(d1, d2_final, s2f_a_off, s2f_b_off)
        p_sa.write_bytes(s2f_a)
        p_sb.write_bytes(s2f_b)
        sim_day = sim_dual_dict_full_frame_airplane(d1, d2_final, s2f_a, s2f_b, scenario="CLEAN_DAY")
        sim_sky = sim_dual_dict_full_frame_airplane(d1, d2_final, s2f_a, s2f_b, scenario="SKY_BIRDS_KITES")
        sim_twi = sim_dual_dict_full_frame_airplane(d1, d2_final, s2f_a, s2f_b, scenario="TWILIGHT_DEFOCUS")
        rep = json.loads(p_rep.read_text(encoding="utf-8")) if p_rep.exists() else {}
        rep["s2f_fullframe_calibration"] = ff_cal
        rep["sim_full_frame_day"] = sim_day
        rep["sim_full_frame_sky_birds_kites"] = sim_sky
        rep["sim_full_frame_twilight_defocus"] = sim_twi
        rep["exports"] = {
            p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
            for p in (p_d1, p_d2, p_sa, p_sb)
        }
        p_rep.write_text(json.dumps(rep, indent=2, ensure_ascii=False), encoding="utf-8")
        return

    stage_d1_a = CKPT_DIR / "stage_dicA_d1.bin"
    stage_d2_a = CKPT_DIR / "stage_dicA_d2.bin"
    stage_rep_a = CKPT_DIR / "stage_dicA_rep.json"
    stage_d1_b = CKPT_DIR / "stage_dicB_d1.bin"
    stage_d2_b = CKPT_DIR / "stage_dicB_d2.bin"
    stage_rep_b = CKPT_DIR / "stage_dicB_rep.json"

    if args.stage in ("all", "dicA"):
        d1, d2, rep_a = train_aed2_airplane_slot(
            dic1_off, dic2_off, dic1_off, dic2_off, DICA_NPZ, slot="dicA",
            r1_epochs=args.r1_epochs, r2_epochs=args.r2_epochs, r3_epochs=args.r3_epochs,
            batch_size=args.batch_size, base_lr=args.lr, polish_zerosat=args.polish_zerosat,
        )
        stage_d1_a.write_bytes(d1)
        stage_d2_a.write_bytes(d2)
        stage_rep_a.write_text(json.dumps(rep_a, indent=2, ensure_ascii=False), encoding="utf-8")
        if args.stage == "dicA":
            if not rep_a["int64_zero_sat_pass"]:
                raise SystemExit("dicA 5-suite int64 zero-sat gate FAILED!")
            return
    else:
        d1 = stage_d1_a.read_bytes()
        d2 = stage_d2_a.read_bytes()
        rep_a = json.loads(stage_rep_a.read_text(encoding="utf-8"))

    if args.stage in ("all", "dicB"):
        d1, d2, rep_b = train_aed2_airplane_slot(
            d1, d2, dic1_off, dic2_off, DICB_NPZ, slot="dicB",
            r1_epochs=args.r1_epochs, r2_epochs=args.r2_epochs, r3_epochs=args.r3_epochs,
            batch_size=args.batch_size, base_lr=args.lr, polish_zerosat=args.polish_zerosat,
        )
        stage_d1_b.write_bytes(d1)
        stage_d2_b.write_bytes(d2)
        stage_rep_b.write_text(json.dumps(rep_b, indent=2, ensure_ascii=False), encoding="utf-8")
        if args.stage == "dicB":
            if not rep_b["int64_zero_sat_pass"]:
                raise SystemExit("dicB 5-suite int64 zero-sat gate FAILED!")
            return
    else:
        d1 = stage_d1_b.read_bytes()
        d2 = stage_d2_b.read_bytes()
        rep_b = json.loads(stage_rep_b.read_text(encoding="utf-8"))

    # 3. Shared OV9 Stage-2 Q7 refiner (reuse verified OV9 during --polish-zerosat if already passing!)
    base_off_s2 = STAGE2_BASE_OFFSETS["aed2_dic2.bin"]
    if args.polish_zerosat and p_d2.exists() and p_rep.exists():
        prev_rep = json.loads(p_rep.read_text(encoding="utf-8"))
        if prev_rep.get("stage2_ov9", {}).get("int64_zero_sat_pass"):
            print("\n  [OV9 Stage-2] Reusing already-verified zero-sat OV9 weights from previous export.", flush=True)
            prev_d2 = p_d2.read_bytes()
            d2_final = d2[:base_off_s2] + prev_d2[base_off_s2:]
            rep_s2 = prev_rep["stage2_ov9"]
        else:
            d2_final, rep_s2 = train_stage2_aed2_airplane(d2, epochs=args.s2_epochs, batch_size=args.batch_size)
    else:
        d2_final, rep_s2 = train_stage2_aed2_airplane(d2, epochs=args.s2_epochs, batch_size=args.batch_size)

    # 4. 3-Pool Split-Pool VA s2f calibration
    s2f_a, s2f_b, ff_cal = calibrate_s2f_on_va_airplane(d1, d2_final, s2f_a_off, s2f_b_off)

    assert len(d1) == AED2_DIC1_SIZE and len(d2_final) == AED2_DIC2_SIZE
    assert len(s2f_a) == 580 and len(s2f_b) == 580
    assert d2_final[-76:] == dic2_off[-76:], "AEDF 76 B footer modified!"

    # 5. Blind 80+80 full-frame dual-dict simulations
    print("\n================ FULL-FRAME 5-SA DUAL-DICTIONARY AIRPLANE SIMULATION ================", flush=True)
    sim_day = sim_dual_dict_full_frame_airplane(d1, d2_final, s2f_a, s2f_b, scenario="CLEAN_DAY")
    sim_sky = sim_dual_dict_full_frame_airplane(d1, d2_final, s2f_a, s2f_b, scenario="SKY_BIRDS_KITES")
    sim_twi = sim_dual_dict_full_frame_airplane(d1, d2_final, s2f_a, s2f_b, scenario="TWILIGHT_DEFOCUS")

    # POST-s2f anti-shortcut verification (250 night twin dots + 250 bright-sky dark blobs)
    dev = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    npz_a = np.load(DICA_NPZ)
    te_anti = _make_airplane_anti_shortcut_negatives(npz_a["te_x"][npz_a["te_y"][:, 0] < 0.5], seed=20260818, max_n=500)
    anti_s2f_a = _eval_anti_shortcut(TrueSA07Aed2Stage1(d1, d2_final, slot="dicA").to(dev).eval(), dev, te_anti, s2f_a)
    anti_s2f_b = _eval_anti_shortcut(TrueSA07Aed2Stage1(d1, d2_final, slot="dicB").to(dev).eval(), dev, te_anti, s2f_b)
    print(
        f"  >>> POST-s2f ANTI-SHORTCUT (500 sky-blob+night-dot): "
        f"dicA s2f>=0.98={anti_s2f_a['s2f_fp_ge_98']:.4f} (trk60={anti_s2f_a['s2f_fp_ge_60']:.4f}) | "
        f"dicB s2f>=0.98={anti_s2f_b['s2f_fp_ge_98']:.4f} (trk60={anti_s2f_b['s2f_fp_ge_60']:.4f})",
        flush=True,
    )

    p_d1.write_bytes(d1)
    p_d2.write_bytes(d2_final)
    p_sa.write_bytes(s2f_a)
    p_sb.write_bytes(s2f_b)

    hashes = {
        p.name: {"size": p.stat().st_size, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
        for p in (p_d1, p_d2, p_sa, p_sb)
    }
    report = {
        "pipeline": "SA_AED2_SA07 v1 Airplane (Dual-Dict AR-Specialized + Sky-Bird/Kite Hardened + Decoupled H1/H2 + 3-Pool s2f + Q7 OV9)",
        "elapsed_sec": round(time.time() - t_all, 1),
        "exports": hashes,
        "dicA": rep_a,
        "dicB": rep_b,
        "stage2_ov9": rep_s2,
        "s2f_fullframe_calibration": ff_cal,
        "post_s2f_anti_shortcut": {"dicA": anti_s2f_a, "dicB": anti_s2f_b},
        "sim_full_frame_day": sim_day,
        "sim_full_frame_sky_birds_kites": sim_sky,
        "sim_full_frame_twilight_defocus": sim_twi,
    }
    p_rep.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")

    print("\n================ ALL 4 AED2 AIRPLANE ARTIFACTS EXPORTED ================", flush=True)
    for nm, info in hashes.items():
        print(f"  {nm:34s} {info['size']:7d} B  sha256={info['sha256'][:16]}...", flush=True)
    print(f"  Report: {p_rep}  (total time: {report['elapsed_sec']:.1f}s)", flush=True)
    if not (rep_a["int64_zero_sat_pass"] and rep_b["int64_zero_sat_pass"] and rep_s2["int64_zero_sat_pass"]):
        raise SystemExit("EXPORT GATE FAILED: non-zero clamp saturation or int32 overflow detected!")


if __name__ == "__main__":
    main()
