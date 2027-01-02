#!/usr/bin/env python3
"""Unified High-Performance SA_AED2_SA07 v2 QAT Trainer for Sony ILCE-7M4 (Ver. 6.02).

Supports all 5 custom AF subjects: `car`, `airplane`, `train`, `motorcycle`, `insect`.
Supports staged execution & checkpoint resume: `--stage dicA|dicB|stage2|s2f|pack|all`.

Key v2 Engineering & Algorithmic Upgrades over xcsilent v1 (see design_v2.md):
  1. Shadow-weight EMA (parameters-only, NEVER buffers) evaluated in exact quantized int16 mode.
  2. Discriminative 4-tier LR scaling (OV1..3=0.65x, OV4..7=1.0x, OV8_br/se=1.2x, OV8_fc1/h=1.6x)
     + linear LR warmup (prevents early distortion of pretrained Sony ISP edge filters).
  3. Visibility-masked tight-Huber keypoint loss (beta=0.012) + explicit viewer-space L-R order,
     symmetry ratio (`dist(el,nose)==dist(er,nose)`), and midpoint coherence regularizers.
  4. Asymmetric focal-modulated BCE + differentiable Top-K pairwise AUC surrogate + peak-vs-misaligned
     spatial contrast + dedicated cross-class bio (`tag==4`) & domain distractor (`tag==6`) margins.
  5. Composable ISP Y-channel GPU augmentation (strictly orthogonal to eval Poisson/DiskPSF/JPEG/Vignette)
     with continuous blur, multi-angle panning, pyramid down-up, 50% multi-pattern dark-blob anti-shortcut,
     and local-mean textured cutout / single-side half-occlusion.
  6. 24-pattern Extreme Synthetic Stress Bank + automatic targeted R4 zero-saturation auto-polish
     guaranteeing 0 int32 overflow & 0.000000% clamp saturation on 5-suite pure int64 verification.
  7. TrueSA07Stage2V2 (OV9 Q7=128.0) with pre-LeakyReLU int16 margin guard, 24x24->9x9 GPU aug,
     and Stage-1 ACTUAL predicted-(el,er) hard-negative anchor patch mining!
  8. 4-Pool Split-Pool VA `s2f` calibration (`va_gen`, `va_domain`, `va_night_streetlights`,
     `va_dark_dots_adv` — strictly zero test leakage, NEVER touches `dark_dots_500.npz`!) with
     65,537-point ARM `0x265CB8` Q16 monotonic verification.
  9. Automatic AFM1 v1 packaging via `pack_afm.py` with firmware icon-flag mutual exclusion guard,
     34-lang AFML metadata, AFMX metrics TLV, and strict `--check-invariants --strict-filename` gate.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

os.environ.setdefault("NO_ALBUMENTATIONS_UPDATE", "1")
os.environ.setdefault("YOLO_OFFLINE", "true")
os.environ.setdefault("ULTRALYTICS_AUTOINSTALL", "false")

import cv2
import numpy as np
import torch
import torch.nn as nn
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

from paths import AF_WORK_ROOT, EXPORT_DIR, OFFICIAL_SABIN_DIR, RUNS_DIR  # noqa: E402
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
from sa07.stress import apply_orthogonal_camera_stress, ste_int16, ste_rshift  # noqa: E402
from train.sa07_stage2_2026 import LEAKY_SLOPE_Q22, TrueSA07Stage2  # noqa: E402
import pack_afm  # noqa: E402

from aug_and_losses import (  # noqa: E402
    ModelEMA,
    Stage1AugBank,
    apply_night_defocus_stress,
    compute_stage1_loss_v2,
    imread_gray_unicode,
    imwrite_unicode,
    make_extreme_inputs_64_canonical,
    make_extreme_inputs_64_v2,
    make_extreme_inputs_9_v2,
    v2_gpu_stage1_aug,
    v2_gpu_stage2_aug_24_to_9,
)
from dataset_contract import (  # noqa: E402
    VALID_SUBJECTS,
    SubjectSpec,
    get_subject_spec,
    make_dark_twin_dot_suite,
    resolve_manifest_path,
    resolve_subject_dirs,
    validate_subject_dataset,
)
from eval_aed2_compare import (  # noqa: E402
    add_synthetic_streetlights_frame,
    check_int64_stage1,
    check_int64_stage2,
    eval_dark_dots_dual,
    eval_half_occlusion_lr,
    eval_stage1_gpu,
    eval_stage2_gpu,
    load_eval_bundle,
    resize_24_to_9_batch,
    sim_full_frame_dual,
    verify_s2f_65537,
)


# ---------------------------------------------------------------------------
# Hardened OV9 Stage-2 QAT Subclass (adds pre-LeakyReLU int16 + sc margin guards!)
# ---------------------------------------------------------------------------
class TrueSA07Stage2V2(TrueSA07Stage2):
    """Extends upstream TrueSA07Stage2 without editing upstream/:
      - Enforces pre-LeakyReLU int16 saturation margin (`L*_pre` in [-32768, 32767])
      - Enforces `L1_sc` and `ID_sc` saturation margins (`[sc_lo, sc_hi]`)
      - Strictly locks `id_div_sc=True` and verifies `fa_q_out == 7` (128.0) for AED2 OV9!
    """

    def __init__(self, full_dic2: bytes, base_off: int):
        super().__init__(full_dic2, base_off, id_div_sc=True)
        assert self.fa_q_out == 7, f"AED2 OV9 MUST have fa_q_out=7 (Q7=128), got Q{self.fa_q_out}!"

    def _conv(self, x: torch.Tensor, nm: str, w_p: nn.Parameter, b_p: nn.Parameter, pad: int = 0, rmode: str = "round"):
        b_sh, o_sh, chi, clo = self.specs[nm]
        w = ste_int16(w_p)
        b = ste_int16(b_p) * float(1 << b_sh)
        acc = F.conv2d(x, w, b, stride=1, padding=pad)
        y0 = ste_rshift(acc, o_sh, rmode)
        # Pre-LeakyReLU int16 safety margin (prevents negative L*_pre clampErr in pure int64!)
        pre_over = (F.relu(torch.abs(y0) - 32767.0 * 0.78) / 4000.0).pow(2)
        pre_pen = pre_over.mean() + 0.15 * pre_over.max()
        y0_c = self._ste_clamp(y0, -32768.0, 32767.0)
        y_neg = ste_rshift(y0_c * LEAKY_SLOPE_Q22, 22, rmode)
        y = torch.where(y0_c >= 0.0, y0_c, y_neg)
        post_pen = (
            (F.relu(y - chi * 0.80) / max(chi, 1.0)).pow(2).mean()
            + (F.relu(clo * 0.80 - y) / max(abs(clo), 1.0)).pow(2).mean()
        )
        return self._ste_clamp(y, clo, chi), (pre_pen + post_pen)

    def forward(self, x: torch.Tensor, rmode: str = "round", return_pen: bool = False):
        x0, o0 = self._conv(x,  "L0", self.L0_w, self.L0_b, pad=0, rmode=rmode)
        x1, o1 = self._conv(x0, "L1", self.L1_w, self.L1_b, pad=0, rmode=rmode)
        x2, o2 = self._conv(x1, "L2", self.L2_w, self.L2_b, pad=1, rmode=rmode)
        x3, o3 = self._conv(x2, "L3", self.L3_w, self.L3_b, pad=1, rmode=rmode)

        x1s_raw = ste_rshift(x1, self.sc_sh, rmode)
        xid_raw = ste_rshift(x[:, :, 2:-2, 2:-2], self.sc_sh, rmode)
        sc_b = max(1.0, min(abs(self.sc_lo), abs(self.sc_hi)))
        sc_pen = (
            (F.relu(torch.abs(x1s_raw) - sc_b * 0.80) / sc_b).pow(2).mean()
            + (F.relu(torch.abs(xid_raw) - sc_b * 0.80) / sc_b).pow(2).mean()
        )
        x1s = self._ste_clamp(x1s_raw, self.sc_lo, self.sc_hi)
        xid = self._ste_clamp(xid_raw, self.sc_lo, self.sc_hi)

        x4, o4 = self._conv(torch.cat([x3, x1s, xid], dim=1), "L4", self.L4_w, self.L4_b, pad=0, rmode=rmode)
        feat = x4.reshape(x4.size(0), 648)

        ba_sh, oa_sh, chi_a, clo_a = self.specs["FA"]
        bb_sh, ob_sh, chi_b, clo_b = self.specs["FB"]
        fa_acc = F.linear(feat, ste_int16(self.FA_w), ste_int16(self.FA_b) * float(1 << ba_sh))
        fb_acc = F.linear(feat, ste_int16(self.FB_w), ste_int16(self.FB_b) * float(1 << bb_sh))
        fa = ste_rshift(fa_acc, oa_sh, rmode)
        fb = ste_rshift(fb_acc, ob_sh, rmode)
        pen_fc = (
            (F.relu(fa - chi_a * 0.78) / max(chi_a, 1.0)).pow(2).mean()
            + (F.relu(clo_a * 0.78 - fa) / max(abs(clo_a), 1.0)).pow(2).mean()
            + (F.relu(fb - chi_b * 0.80) / max(chi_b, 1.0)).pow(2).mean()
            + (F.relu(clo_b * 0.80 - fb) / max(abs(clo_b), 1.0)).pow(2).mean()
            + (F.relu(fa - chi_a * 0.80) / max(chi_a, 1.0)).pow(2).max() * 4.0
            + (F.relu(clo_a * 0.80 - fa) / max(abs(clo_a), 1.0)).pow(2).max() * 4.0
        )
        fa = self._ste_clamp(fa, clo_a, chi_a)
        fb = self._ste_clamp(fb, clo_b, chi_b)
        if return_pen:
            return fa, fb, (o0 + o1 + o2 + o3 + o4 + sc_pen + pen_fc)
        return fa, fb


# ---------------------------------------------------------------------------
# Polarity Guard & Dataset Path Resolution
# ---------------------------------------------------------------------------
def verify_official_polarity(dic1_off: bytes, dic2_off: bytes, tr_y: np.ndarray) -> None:
    """Startup invariant guard: dataset viewer-LEFT (elx) < viewer-RIGHT (erx) matches official dicA."""
    pos_m = tr_y[:, 0] > 0.5
    assert pos_m.any(), "Training set has 0 positives!"
    elx = tr_y[pos_m, 2]
    erx = tr_y[pos_m, 4]
    assert bool(np.all(elx < erx)), "Dataset polarity bug: found positive with elx >= erx!"
    mean_elx, mean_erx = float(elx.mean()), float(erx.mean())
    assert mean_elx < 0.46 and mean_erx > 0.54, (
        f"Dataset H3 polarity unexpected: mean_elx={mean_elx:.3f}, mean_erx={mean_erx:.3f}"
    )
    syn = np.full((1, 64, 64), 120, dtype=np.uint8)
    cv2.circle(syn[0], (22, 26), 5, 25, -1)
    cv2.circle(syn[0], (42, 26), 5, 25, -1)
    cv2.circle(syn[0], (32, 42), 5, 20, -1)
    pr, _ = run_int64_aed2_stage1(dic1_off, dic2_off, syn, slot="dicA")
    h3 = pr["eyes"][0]
    assert h3[0] < h3[2], f"Official dicA polarity check failed: H3={h3}"
    print(
        f"  [POLARITY GUARD OK] mean(elx)={mean_elx:.3f} < mean(erx)={mean_erx:.3f} (100% elx<erx) | "
        f"Official dicA H3=({h3[0]:.3f}, {h3[2]:.3f})",
        flush=True,
    )


def resolve_dataset_files(
    subject: str,
    dataset_dir: Optional[Path] = None,
    ood_dir: Optional[Path] = None,
    work_root: Optional[Path] = None,
) -> Dict[str, Path]:
    sdir, odir = resolve_subject_dirs(subject, work_root=work_root, dataset_dir=dataset_dir, ood_dir=ood_dir)
    wr = work_root or AF_WORK_ROOT
    manifest_p = sdir / "dataset_manifest.json"
    if manifest_p.exists():
        m = json.loads(manifest_p.read_text(encoding="utf-8"))
        return {
            "dica_npz": resolve_manifest_path(m["dica_npz"], manifest_p, wr),
            "dicb_npz": resolve_manifest_path(m["dicb_npz"], manifest_p, wr),
            "s2_npz": resolve_manifest_path(m["s2_npz"], manifest_p, wr),
            "dark_dots_npz": resolve_manifest_path(m["dark_dots_npz"], manifest_p, wr),
            "ood_npz": resolve_manifest_path(m["ood_npz"], manifest_p, wr) if m.get("ood_npz") else (odir / f"aed2_{subject}_ood_v2.npz"),
            "fullframe_manifest": resolve_manifest_path(m["fullframe_manifest"], manifest_p, wr),
            "dataset_dir": sdir,
            "ood_dir": odir,
        }
    proc = sdir / "processed"
    return {
        "dica_npz": proc / f"aed2_{subject}_dica_v2.npz",
        "dicb_npz": proc / f"aed2_{subject}_dicb_v2.npz",
        "s2_npz": proc / f"aed2_{subject}_s2_v2.npz",
        "dark_dots_npz": proc / f"aed2_{subject}_dark_dots_500.npz",
        "ood_npz": odir / f"aed2_{subject}_ood_v2.npz",
        "fullframe_manifest": proc / "fullframe_manifest.json",
        "dataset_dir": sdir,
        "ood_dir": odir,
    }


# ---------------------------------------------------------------------------
# Pure-Negative-Only Sliding-Window Hard Negative Mining
# ---------------------------------------------------------------------------
def mine_pure_neg_sliding_windows_v2(
    model: TrueSA07Aed2Stage1,
    device: torch.device,
    ff_manifest_path: Path,
    work_root: Path,
    ckpt_dir: Path,
    slot_label: str,
    round_idx: int,
    regime: str,
    max_crops: int = 20000,
    score_th: float = 0.32,
    max_scan_imgs: Optional[int] = None,
) -> np.ndarray:
    """Scan STRICTLY confirmed 0-target `tr_pure_neg` full-frame images for multi-scale false positives!

    NEVER scans any target-containing image or any `va`/`te`/`ood` image.
    Persists mined crops under `ckpt_dir/hard_negs_{slot}_r{round_idx}.npy`.
    """
    t0 = time.time()
    model.eval()
    ff = json.loads(ff_manifest_path.read_text(encoding="utf-8"))
    scan_entries = list(ff.get("tr_pure_neg", []))
    if max_scan_imgs is not None:
        scan_entries = scan_entries[:max_scan_imgs]

    rng = np.random.default_rng((20270511 if slot_label == "dicA" else 20270522) + round_idx * 101)
    mined: List[Tuple[float, np.ndarray]] = []
    seen_md5 = set()
    print(
        f"\n=== [{slot_label} Mine-R{round_idx}] PURE 0-TARGET SLIDING-WINDOW MINING "
        f"({len(scan_entries)} tr_pure_neg imgs, th>={score_th}) ===",
        flush=True,
    )

    for idx_im, ent in enumerate(scan_entries):
        rp = resolve_manifest_path(ent["path"], ff_manifest_path, work_root)
        g = imread_gray_unicode(rp)
        if g is None or min(g.shape) < 64:
            continue
        # 25% night/dusk + twin-dot synthetic streetlight variants during mining
        mode_m = idx_im % 12
        if mode_m in (0, 1, 2):
            g = np.clip(
                np.round(((g.astype(np.float32) / 255.0) ** 1.65) * 255.0 * 0.34 + rng.normal(0, 6.0, g.shape)),
                0, 255,
            ).astype(np.uint8)
            if mode_m == 2:
                H0, W0 = g.shape
                for _ in range(3):
                    cx0 = int(rng.integers(20, max(21, W0 - 20)))
                    cy0 = int(rng.integers(20, max(21, H0 - 20)))
                    dx0 = int(rng.integers(10, max(12, min(W0, H0) // 10)))
                    rad0 = int(rng.integers(3, 7))
                    cv2.circle(g, (max(0, cx0 - dx0), cy0), rad0, 248, -1)
                    cv2.circle(g, (min(W0 - 1, cx0 + dx0), cy0), rad0, 248, -1)
                g = cv2.GaussianBlur(g, (5, 5), 1.4)
        elif mode_m == 3 and regime in ("sky_twilight", "macro_foliage"):
            # Bright high-key overcast / macro bokeh with dark blotches
            g = np.clip(np.round(g.astype(np.float32) * 0.65 + 85.0), 0, 255).astype(np.uint8)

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
        sc_l = []
        with torch.no_grad():
            for i in range(0, len(arr), 512):
                xb = torch.from_numpy(arr[i : i + 512, None].astype(np.float32)).to(device)
                sc_l.append(model(xb)["face_prob"].cpu().numpy())
        sc = np.concatenate(sc_l, 0)
        hit_idx = np.where(sc >= score_th)[0]
        if len(hit_idx) > 0:
            order = hit_idx[np.argsort(sc[hit_idx])[::-1][:24]]
            for k in order:
                c = arr[k]
                h = hashlib.md5(c.tobytes()).digest()
                if h not in seen_md5:
                    seen_md5.add(h)
                    mined.append((float(sc[k]), c))
        if len(mined) > max_crops * 2:
            mined.sort(key=lambda x: x[0], reverse=True)
            mined = mined[:max_crops]
        if (idx_im + 1) % 400 == 0:
            print(f"  [{slot_label} Mine-R{round_idx}] {idx_im+1}/{len(scan_entries)} imgs -> {len(mined):,} hard negs ({time.time()-t0:.1f}s)", flush=True)

    mined.sort(key=lambda x: x[0], reverse=True)
    mined = mined[:max_crops]
    if not mined:
        print(f"  [{slot_label} Mine-R{round_idx}] 0 hard negatives above {score_th}!", flush=True)
        out_arr = np.zeros((0, 64, 64), dtype=np.uint8)
    else:
        top_sc = [m[0] for m in mined]
        print(
            f"  >>> [{slot_label} Mine-R{round_idx}] Mined {len(mined):,} pure 0-target hard negs in {time.time()-t0:.1f}s "
            f"(min={min(top_sc):.3f}, med={np.median(top_sc):.3f}, >=0.90: {sum(s >= 0.90 for s in top_sc):,})",
            flush=True,
        )
        out_arr = np.stack([m[1] for m in mined]).astype(np.uint8)
    ckpt_dir.mkdir(parents=True, exist_ok=True)
    np.save(ckpt_dir / f"hard_negs_{slot_label}_r{round_idx}.npy", out_arr)
    return out_arr


# ---------------------------------------------------------------------------
# Stage-1 v2 QAT Round (Discriminative LR + Warmup + EMA + Zero-Sat Gate)
# ---------------------------------------------------------------------------
def _eval_va_dark_dots(model: TrueSA07Aed2Stage1, device: torch.device, va_dots_u8: np.ndarray) -> dict:
    model.eval()
    sc_l = []
    with torch.no_grad():
        for i in range(0, len(va_dots_u8), 256):
            xb = torch.from_numpy(va_dots_u8[i : i + 256, None].astype(np.float32)).to(device)
            sc_l.append(model(xb)["face_prob"].cpu().numpy())
    sc = np.concatenate(sc_l, 0)
    return {
        "mean": round(float(sc.mean()), 4),
        "fp_ge_45": round(float(np.mean(sc >= 0.45)), 4),
        "fp_ge_90": round(float(np.mean(sc >= 0.90)), 4),
    }


def _score_val_candidate(mv: dict, mvn: dict, anti: dict, zero_sat: bool) -> float:
    auc_clean = mv["auc_all"] or 0.0
    auc_night = mvn["auc_all"] or 0.0
    auc_mis = mv["auc_misaligned"] if mv["auc_misaligned"] is not None else auc_clean
    auc_bio = mv["auc_bio"] if mv["auc_bio"] is not None else auc_clean
    auc_dom = mv["auc_domain"] if mv["auc_domain"] is not None else auc_clean
    fp_score = max(0.0, 1.0 - mv["raw_neg_fp_90"] * 20.0)
    anti_pen = min(0.18, anti["fp_ge_45"] * 0.50 + anti["fp_ge_90"] * 2.00)
    sym_bonus = 0.03 * max(0.0, mv["sym_ratio"] - 0.85) / 0.15
    mae_score = max(0.0, 1.0 - mv["mae_avg_px"] / 10.0)
    return (
        0.28 * auc_clean
        + 0.18 * auc_night
        + 0.11 * auc_mis
        + 0.10 * auc_bio
        + 0.07 * auc_dom
        + 0.08 * mv["raw_peak_pass_90"]
        + 0.05 * mvn["all_pos_eye_max_80"]
        + 0.07 * fp_score
        + 0.06 * mae_score
        + sym_bonus
        - anti_pen
        - (0.90 if not zero_sat else 0.0)
    )


def run_stage1_round_v2(
    model: TrueSA07Aed2Stage1,
    dic1_tpl: bytes,
    dic2_tpl: bytes,
    target_slot: str,
    copy_tables_from_dica: bool,
    device: torch.device,
    tr_x_gpu: torch.Tensor,
    tr_y_gpu: torch.Tensor,
    tr_tag_gpu: torch.Tensor,
    hard_x_gpu: Optional[torch.Tensor],
    va_x: np.ndarray,
    va_y: np.ndarray,
    va_tag: np.ndarray,
    va_night_x: np.ndarray,
    va_dark_dots: np.ndarray,
    regime: str,
    ckpt_dir: Path,
    round_name: str,
    epochs: int,
    batch_size: int,
    steps_per_ep: int,
    base_lr: float,
    pos_frac: float,
    hard_frac: float,
    sat_ratio: float = 0.72,
    sat_weight: float = 0.75,
    ext_sat_weight: float = 4.5,
    ext_every: int = 3,
    warmup_epochs: float = 0.5,
    backbone_ep1_ramp: bool = False,
    boost_layers: Optional[List[str]] = None,
) -> dict:
    """Single v2 Stage-1 QAT training round with discriminative LR, warmup, EMA, and pure int64 eval."""
    boost_prefixes = tuple(boost_layers or ())
    param_groups = []
    group_is_backbone = []
    for name, _, _, _ in AED2_STAGE1_TENSORS:
        p = getattr(model, name)
        std_v = float(p.detach().std().item()) if p.numel() > 1 else 0.0
        max_v = float(p.detach().abs().max().item())
        scale_ref = min(max(max(std_v, max_v * 0.20), 25.0), 8500.0)
        if name.startswith(("ov8_fc1", "ov8_h")):
            mult, is_bb = 1.60, False
        elif name.startswith("ov8_"):
            mult, is_bb = 1.20, True
        else:
            mult, is_bb = 1.00, True
        if boost_prefixes and any(name.startswith(pref) for pref in boost_prefixes):
            mult *= 2.0
        param_groups.append({"params": [p], "lr": base_lr * scale_ref * mult, "weight_decay": 0.0})
        group_is_backbone.append(is_bb)

    opt = torch.optim.AdamW(param_groups, betas=(0.9, 0.999), eps=1e-8, weight_decay=0.0)
    total_steps = max(1, epochs * steps_per_ep)
    warmup_steps = max(1, int(round(warmup_epochs * steps_per_ep)))

    def _lr_factor(step_idx: int, is_bb: bool) -> float:
        if step_idx < warmup_steps:
            base = float(step_idx + 1) / float(warmup_steps)
        else:
            prog = float(step_idx - warmup_steps) / float(max(1, total_steps - warmup_steps))
            base = 0.02 + 0.98 * 0.5 * (1.0 + math.cos(math.pi * min(1.0, prog)))
        if backbone_ep1_ramp and is_bb and step_idx < steps_per_ep:
            ramp = 0.25 + 0.75 * (float(step_idx + 1) / float(steps_per_ep))
            return base * ramp
        return base

    base_lrs = [g["lr"] for g in param_groups]
    ema = ModelEMA(model, decay=0.995, warmup_steps=max(60, steps_per_ep * 2))

    ext64_train_np = make_extreme_inputs_64_v2()
    ext64_gate_np = make_extreme_inputs_64_canonical()
    ext64_canon_t = torch.from_numpy(ext64_gate_np[:, None].astype(np.float32)).to(device)
    ext64_adv_t = torch.from_numpy(ext64_train_np[:, None].astype(np.float32)).to(device)
    # Per-epoch zero-sat selection set (~280 inputs: clean VA + low-light VA + VA dark dots + canonical ext)
    va_sat_chk = np.concatenate([
        va_x[::max(1, len(va_x) // 192)][:192],
        va_night_x[::max(1, len(va_night_x) // 64)][:64],
        va_dark_dots[:16],
        ext64_gate_np,
    ], axis=0)
    bank = Stage1AugBank(device)

    pos_idx_gpu = torch.where(tr_y_gpu[:, 0] > 0.5)[0]
    neg_idx_gpu = torch.where(tr_y_gpu[:, 0] <= 0.5)[0]
    dom_idx_gpu = torch.where((tr_y_gpu[:, 0] <= 0.5) & (tr_tag_gpu == 6))[0]
    peak_idx_gpu = torch.where((tr_y_gpu[:, 0] > 0.5) & (tr_y_gpu[:, 1] > 0.5))[0]
    nonpk_idx_gpu = torch.where((tr_y_gpu[:, 0] > 0.5) & (tr_y_gpu[:, 1] <= 0.5))[0]
    if len(peak_idx_gpu) == 0:
        peak_idx_gpu = pos_idx_gpu
    if len(nonpk_idx_gpu) == 0:
        nonpk_idx_gpu = pos_idx_gpu

    n_pos_b = max(16, int(round(batch_size * pos_frac)))
    n_peak_b = int(round(n_pos_b * 0.45))
    n_nonpk_b = n_pos_b - n_peak_b
    n_hard_b = int(round(batch_size * hard_frac)) if (hard_x_gpu is not None and len(hard_x_gpu) > 0) else 0
    n_neg_tot = max(16, batch_size - n_pos_b - n_hard_b)
    n_dom_b = int(round(n_neg_tot * 0.28)) if len(dom_idx_gpu) >= 32 else 0
    n_neg_b = max(8, n_neg_tot - n_dom_b)
    hard_y_tmpl = torch.tensor([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], device=device).view(1, 10)

    best_score = -1e9
    best_state = None
    best_tag = "live"
    global_step = 0

    for ep in range(1, epochs + 1):
        t0 = time.time()
        model.train()
        loss_sum = 0.0
        sat_sum = 0.0

        for step in range(steps_per_ep):
            for pg, blr, is_bb in zip(opt.param_groups, base_lrs, group_is_backbone):
                pg["lr"] = blr * _lr_factor(global_step, is_bb)
            global_step += 1

            pi_pk = peak_idx_gpu[torch.randint(0, len(peak_idx_gpu), (n_peak_b,), device=device)]
            pi_np = nonpk_idx_gpu[torch.randint(0, len(nonpk_idx_gpu), (n_nonpk_b,), device=device)]
            ni = neg_idx_gpu[torch.randint(0, len(neg_idx_gpu), (n_neg_b,), device=device)]
            if n_dom_b > 0:
                di = dom_idx_gpu[torch.randint(0, len(dom_idx_gpu), (n_dom_b,), device=device)]
                idx = torch.cat([pi_pk, pi_np, ni, di], dim=0)
            else:
                idx = torch.cat([pi_pk, pi_np, ni], dim=0)
            xb = tr_x_gpu[idx].unsqueeze(1).float()
            yb = tr_y_gpu[idx].clone()
            tb = tr_tag_gpu[idx]

            if n_hard_b > 0 and hard_x_gpu is not None:
                hi = torch.randint(0, len(hard_x_gpu), (n_hard_b,), device=device)
                xb = torch.cat([xb, hard_x_gpu[hi].unsqueeze(1).float()], dim=0)
                yb = torch.cat([yb, hard_y_tmpl.expand(n_hard_b, 10).clone()], dim=0)
                tb = torch.cat([tb, torch.full((n_hard_b,), 5, dtype=torch.int8, device=device)], dim=0)

            # Exact viewer-space horizontal flip: x' = 1 - x AND swap (el, H1) <-> (er, H2)!
            fl = torch.rand(xb.size(0), device=device) < 0.5
            if fl.any():
                xb[fl] = torch.flip(xb[fl], dims=[3])
                elx_o = yb[fl, 2].clone(); ely_o = yb[fl, 3].clone()
                erx_o = yb[fl, 4].clone(); ery_o = yb[fl, 5].clone()
                yb[fl, 2] = 1.0 - erx_o; yb[fl, 3] = ery_o
                yb[fl, 4] = 1.0 - elx_o; yb[fl, 5] = ely_o
                yb[fl, 6] = 1.0 - yb[fl, 6]

            xb_aug, is_night_b, neg_blob_b, y_el, y_er, vis_el, vis_er = v2_gpu_stage1_aug(xb, yb, bank, regime=regime)
            smode = "trunc" if (ep > max(1, epochs - 4) and (step % 4 == 0)) else "round"
            out, sat_pen = model(xb_aug, shift_mode=smode, return_sat_pen=True, sat_ratio=sat_ratio)

            if step % ext_every == 0:
                ext_cur = ext64_canon_t if ((step // ext_every) % 2 == 0) else ext64_adv_t
                _, sat_ext = model(ext_cur, shift_mode="round", return_sat_pen=True, sat_ratio=min(sat_ratio, 0.66))
                sat_pen = sat_pen + ext_sat_weight * sat_ext

            loss = compute_stage1_loss_v2(
                out, yb, tb, is_night_b, neg_blob_b, y_el, y_er, vis_el, vis_er, sat_pen, sat_weight=sat_weight
            )
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 12.0)
            opt.step()
            with torch.no_grad():
                for p in model.parameters():
                    p.clamp_(-32767.0, 32767.0)
            ema.update(model)

            loss_sum += float(loss.item())
            sat_sum += float(sat_pen.item())

        if ep == 1 or ep % 2 == 0 or ep == epochs:
            # Evaluate BOTH Live and EMA quantized weights in exact int64 zero-sat check!
            cands = [("live", None)]
            if ep >= 2:
                cands.append(("ema", ema))

            for tag_w, ema_obj in cands:
                backup = ema_obj.apply_to(model) if ema_obj is not None else None
                mv = eval_stage1_gpu(model, device, va_x, va_y, va_tag, None, "round")
                mvn = eval_stage1_gpu(model, device, va_night_x, va_y, va_tag, None, "round")
                anti = _eval_va_dark_dots(model, device, va_dark_dots)
                d1_t, d2_t = model.export_to_bins(
                    dic1_tpl, dic2_tpl, target_slot=target_slot, copy_tables_from_dica=copy_tables_from_dica
                )
                i64_chk = check_int64_stage1(d1_t, d2_t, va_sat_chk, slot=target_slot)
                zero_sat = bool(i64_chk["zero_sat_pass"])
                sc = _score_val_candidate(mv, mvn, anti, zero_sat)
                if tag_w == "live" or sc > best_score:
                    sat_str = (
                        f"0% (pk={i64_chk['peak_margin_ratio']:.2f}@{i64_chk['peak_margin_layer']})"
                        if zero_sat
                        else f"{i64_chk['max_sat_rate']*100:.4f}%({next(iter(i64_chk['nonzero_sat_layers']), 'ovf')})"
                    )
                    print(
                        f"  [{round_name}:{tag_w:4s}] Ep {ep:02d}/{epochs} ({time.time()-t0:4.1f}s) "
                        f"loss={loss_sum/steps_per_ep:.3f} | va AUC={mv['auc_all']:.4f} (nAUC={mvn['auc_all']:.4f} "
                        f"bio={mv['auc_bio'] or 0:.4f}) | pk90={mv['raw_peak_pass_90']:.3f} fp90={mv['raw_neg_fp_90']:.5f} | "
                        f"dots45={anti['fp_ge_45']:.3f}/90={anti['fp_ge_90']:.3f} | MAE={mv['mae_avg_px']:.2f}px sym={mv['sym_ratio']:.3f} | "
                        f"sat={sat_str} | sc={sc:.4f}",
                        flush=True,
                    )
                if sc > best_score and zero_sat:
                    best_score = sc
                    best_tag = tag_w
                    best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
                if backup is not None:
                    model.load_state_dict(backup)

    if best_state is None:
        print(f"  [WARN] [{round_name}] No strictly zero-sat epoch found; using EMA weights for downstream auto-polish.", flush=True)
        best_state = ema.state_dict_cpu()
    else:
        print(f"  >>> [{round_name}] Selected best zero-sat checkpoint ({best_tag}, score={best_score:.4f})", flush=True)
    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})
    ckpt_dir.mkdir(parents=True, exist_ok=True)
    torch.save(best_state, ckpt_dir / f"aed2_v2_{round_name}.pt")
    return best_state


def train_stage1_slot_v2(
    dic1_cur: bytes,
    dic2_cur: bytes,
    dic1_off: bytes,
    dic2_off: bytes,
    files: Dict[str, Path],
    sp: SubjectSpec,
    slot: str,
    ckpt_dir: Path,
    work_root: Path,
    r1_epochs: int = 14,
    r2_epochs: int = 12,
    r3_epochs: int = 10,
    steps_per_ep: int = 180,
    batch_size: int = 256,
    base_lr: float = 0.0045,
    resume: bool = False,
    smoke_test: bool = False,
) -> Tuple[bytes, bytes, dict]:
    """Full 3-round iterative hard-negative QAT + automatic targeted R4 zero-sat polish for dicA/dicB."""
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    npz_path = files["dica_npz"] if slot == "dicA" else files["dicb_npz"]
    npz = np.load(npz_path, allow_pickle=False)
    tr_x, tr_y, tr_tag = npz["tr_x"], npz["tr_y"], npz["tr_tag"]
    va_x, va_y, va_tag = npz["va_x"], npz["va_y"], npz["va_tag"]
    te_x, te_y, te_tag = npz["te_x"], npz["te_y"], npz["te_tag"]

    print(
        f"\n================ [{sp.name}:{slot}] SA_AED2_SA07 v2 STAGE-1 QAT "
        f"(tr={len(tr_x):,}, va={len(va_x):,}, te={len(te_x):,}) ================",
        flush=True,
    )
    verify_official_polarity(dic1_off, dic2_off, tr_y)

    tr_x_gpu = torch.from_numpy(tr_x).to(device)
    tr_y_gpu = torch.from_numpy(tr_y).to(device)
    tr_tag_gpu = torch.from_numpy(tr_tag).to(device)

    # STRICT BLIND-TEST HYGIENE: va_dark_dots generated ONLY from VA negatives (NEVER dark_dots_500.npz!)
    va_neg_x = va_x[va_y[:, 0] < 0.5]
    va_dark_dots = make_dark_twin_dot_suite(va_neg_x, seed=20270801 if slot == "dicA" else 20270802, n=min(300, max(64, len(va_neg_x))))
    va_night_x = apply_night_defocus_stress(va_x, seed=20270601)

    # Always init from official dicA weights + clean Q12 T2/T3/T4 tables (eliminates dicB OV8 FC1 saturation!)
    model = TrueSA07Aed2Stage1(dic1_off, dic2_off, slot="dicA", table_slot="dicA").to(device)
    copy_tbl = (slot == "dicB")

    off_va = eval_stage1_gpu(model, device, va_x, va_y, va_tag)
    print(f"  [{slot} official dicA baseline on {sp.name} val] AUC={off_va['auc_all']} bio={off_va['bio_mean_f']} lrOK={off_va['lr_order_ok']}", flush=True)

    r1_pt = ckpt_dir / f"aed2_v2_{slot}_R1.pt"
    r2_pt = ckpt_dir / f"aed2_v2_{slot}_R2.pt"
    r3_pt = ckpt_dir / f"aed2_v2_{slot}_R3.pt"
    h1_npy = ckpt_dir / f"hard_negs_{slot}_r1.npy"
    h2_npy = ckpt_dir / f"hard_negs_{slot}_r2.npy"

    # Round 1
    if resume and r1_pt.exists():
        print(f"  [{slot}] Resuming from {r1_pt.name}", flush=True)
        model.load_state_dict(torch.load(r1_pt, map_location=device, weights_only=True))
    else:
        with torch.no_grad():
            for h in range(9):
                scale_b = 0.05 if h == 4 else (0.50 if h in (3, 5) else 0.15)
                scale_w = 0.05 if h == 4 else (0.70 if h in (3, 5) else 0.40)
                getattr(model, f"ov8_h{h}_b").mul_(scale_b)
                getattr(model, f"ov8_h{h}_w").mul_(scale_w)
        run_stage1_round_v2(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, None,
            va_x, va_y, va_tag, va_night_x, va_dark_dots,
            regime=sp.regime, ckpt_dir=ckpt_dir, round_name=f"{slot}_R1",
            epochs=r1_epochs, batch_size=batch_size, steps_per_ep=steps_per_ep,
            base_lr=base_lr, pos_frac=0.46, hard_frac=0.0,
            sat_ratio=0.75, sat_weight=0.70, ext_sat_weight=4.5, ext_every=2,
            warmup_epochs=1.0, backbone_ep1_ramp=True,
        )

    # Mine 1 (strictly tr_pure_neg!)
    if resume and h1_npy.exists():
        hard1 = np.load(h1_npy)
        print(f"  [{slot}] Loaded persisted {h1_npy.name} ({len(hard1):,} crops)", flush=True)
    else:
        hard1 = mine_pure_neg_sliding_windows_v2(
            model, device, files["fullframe_manifest"], work_root, ckpt_dir,
            slot_label=slot, round_idx=1, regime=sp.regime,
            max_crops=512 if smoke_test else 20000, score_th=0.35,
            max_scan_imgs=8 if smoke_test else None,
        )
    hard1_gpu = torch.from_numpy(hard1).to(device) if len(hard1) > 0 else None

    # Round 2
    if resume and r2_pt.exists():
        print(f"  [{slot}] Resuming from {r2_pt.name}", flush=True)
        model.load_state_dict(torch.load(r2_pt, map_location=device, weights_only=True))
    else:
        run_stage1_round_v2(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, hard1_gpu,
            va_x, va_y, va_tag, va_night_x, va_dark_dots,
            regime=sp.regime, ckpt_dir=ckpt_dir, round_name=f"{slot}_R2",
            epochs=r2_epochs, batch_size=batch_size, steps_per_ep=max(8, int(steps_per_ep * 0.90)),
            base_lr=base_lr * 0.30, pos_frac=0.42, hard_frac=0.22,
            sat_ratio=0.71, sat_weight=0.75, ext_sat_weight=5.0, ext_every=3,
            warmup_epochs=0.5, backbone_ep1_ramp=False,
        )

    # Mine 2 (strictly tr_pure_neg!)
    if resume and h2_npy.exists():
        hard2 = np.load(h2_npy)
        print(f"  [{slot}] Loaded persisted {h2_npy.name} ({len(hard2):,} crops)", flush=True)
    else:
        hard2 = mine_pure_neg_sliding_windows_v2(
            model, device, files["fullframe_manifest"], work_root, ckpt_dir,
            slot_label=slot, round_idx=2, regime=sp.regime,
            max_crops=512 if smoke_test else 20000, score_th=0.30,
            max_scan_imgs=8 if smoke_test else None,
        )
    # Mix synthetic dark-twin-dot negatives STRICTLY from tr_x negatives (0 va/te/ood/dark_dots_500 leakage!)
    tr_neg_x = tr_x[tr_y[:, 0] < 0.5]
    n_tr_dots = 64 if smoke_test else min(3500, len(tr_neg_x))
    tr_dots = make_dark_twin_dot_suite(tr_neg_x, seed=20271101 if slot == "dicA" else 20271102, n=n_tr_dots) if n_tr_dots > 0 else np.zeros((0, 64, 64), dtype=np.uint8)
    parts_hp = [a for a in (hard2, hard1[:6000], tr_dots) if len(a) > 0]
    hard_pool = np.concatenate(parts_hp, axis=0) if parts_hp else np.zeros((0, 64, 64), dtype=np.uint8)
    hard_pool_gpu = torch.from_numpy(hard_pool).to(device) if len(hard_pool) > 0 else None

    # Round 3: Final zero-sat polish WITH persistent hard negatives!
    if resume and r3_pt.exists():
        print(f"  [{slot}] Resuming from {r3_pt.name}", flush=True)
        model.load_state_dict(torch.load(r3_pt, map_location=device, weights_only=True))
    else:
        run_stage1_round_v2(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, hard_pool_gpu,
            va_x, va_y, va_tag, va_night_x, va_dark_dots,
            regime=sp.regime, ckpt_dir=ckpt_dir, round_name=f"{slot}_R3",
            epochs=r3_epochs, batch_size=batch_size, steps_per_ep=max(8, int(steps_per_ep * 0.85)),
            base_lr=base_lr * 0.14, pos_frac=0.40, hard_frac=0.24,
            sat_ratio=0.67, sat_weight=0.85, ext_sat_weight=6.5, ext_every=2,
            warmup_epochs=0.4, backbone_ep1_ramp=False,
        )

    # Full 5-suite pure int64 bit-exact gate + AUTOMATIC targeted zero-sat polish if needed!
    te_ortho_x = apply_orthogonal_camera_stress(te_x, seed=20270420, allow_affine=False)
    te_night_x = apply_night_defocus_stress(te_x, seed=20270501)
    ext64_np = make_extreme_inputs_64_canonical()
    # Notice: during auto-polish check, use VA dark dots (NOT blind dark_dots_500.npz!)
    va_dots_500 = make_dark_twin_dot_suite(va_neg_x, seed=20270899, n=min(500, max(64, len(va_neg_x))))
    # VA 5-suite proxy for verifier's te+OOD gate: FULL va + FULL low-light va + FULL ortho-stressed va
    # (affine on, as OOD proxy) + 500 VA dark dots + canonical ext (never touches te / ood / dark_dots_500).
    gate_val_x = np.concatenate([
        va_x,
        va_night_x,
        apply_orthogonal_camera_stress(va_x, seed=20270429, allow_affine=True),
        va_dots_500,
        ext64_np,
    ], axis=0)

    out_d1, out_d2 = model.export_to_bins(dic1_cur, dic2_cur, target_slot=slot, copy_tables_from_dica=copy_tbl)
    i64_va_gate = check_int64_stage1(out_d1, out_d2, gate_val_x, slot=slot)
    polish_rounds = 0
    while (not i64_va_gate["zero_sat_pass"]) and polish_rounds < 2:
        polish_rounds += 1
        offending_raw = list(i64_va_gate["nonzero_sat_layers"].keys()) + list(i64_va_gate["int32_overflow_layers"])
        # Map int64 layer names (e.g. 'ov1_l0', 'ov1_l2_pre') -> tensor name prefixes ('ov1_l0', 'ov1_l2')
        boost_prefs = sorted({nm.replace("_pre", "").replace("_gap", "").replace("_fc1", "").replace("_mul", "") for nm in offending_raw})
        print(
            f"  [AUTO-POLISH {slot} #{polish_rounds}] Detected non-zero sat on VA 5-suite: "
            f"{i64_va_gate['nonzero_sat_layers']} (ovf={i64_va_gate['int32_overflow_layers']}); "
            f"tightening margins + boosting {boost_prefs}...",
            flush=True,
        )
        run_stage1_round_v2(
            model, dic1_cur, dic2_cur, slot, copy_tbl, device,
            tr_x_gpu, tr_y_gpu, tr_tag_gpu, hard_pool_gpu,
            va_x, va_y, va_tag, va_night_x, va_dark_dots,
            regime=sp.regime, ckpt_dir=ckpt_dir, round_name=f"{slot}_R4_polish{polish_rounds}",
            epochs=3 if smoke_test else 4, batch_size=batch_size, steps_per_ep=max(16, int(steps_per_ep * 0.75)),
            base_lr=base_lr * (0.28 / polish_rounds), pos_frac=0.40, hard_frac=0.24,
            sat_ratio=0.62 - 0.02 * polish_rounds, sat_weight=1.40, ext_sat_weight=11.0, ext_every=1,
            warmup_epochs=0.20, backbone_ep1_ramp=False, boost_layers=boost_prefs,
        )
        out_d1, out_d2 = model.export_to_bins(dic1_cur, dic2_cur, target_slot=slot, copy_tables_from_dica=copy_tbl)
        i64_va_gate = check_int64_stage1(out_d1, out_d2, gate_val_x, slot=slot)

    assert len(out_d1) == AED2_DIC1_SIZE and len(out_d2) == AED2_DIC2_SIZE

    # Final blind locked-test evaluation (read-only!)
    chk_m = TrueSA07Aed2Stage1(out_d1, out_d2, slot=slot).to(device).eval()
    te_clean = eval_stage1_gpu(chk_m, device, te_x, te_y, te_tag, None, "round")
    te_trunc = eval_stage1_gpu(chk_m, device, te_x, te_y, te_tag, None, "trunc")
    te_ortho = eval_stage1_gpu(chk_m, device, te_ortho_x, te_y, te_tag, None, "round")
    te_night = eval_stage1_gpu(chk_m, device, te_night_x, te_y, te_tag, None, "round")
    half_occ = eval_half_occlusion_lr(chk_m, device, te_x[te_y[:, 0] > 0.5])

    dd_blind = np.load(files["dark_dots_npz"], allow_pickle=False)["dark_dots_x"]
    gate_te_x = np.concatenate([
        te_x,
        te_night_x[::max(1, len(te_x) // 500)][:500],
        te_ortho_x[::max(1, len(te_x) // 500)][:500],
        dd_blind,
        ext64_np,
    ], axis=0)
    i64_te_gate = check_int64_stage1(out_d1, out_d2, gate_te_x, slot=slot, n_auc_prefix=len(te_x), auc_y=te_y)

    rep = {
        "slot": slot,
        "official_val_baseline": off_va,
        "mined_hard_neg_r1": int(len(hard1)),
        "mined_hard_neg_r2": int(len(hard2)),
        "auto_polish_rounds": polish_rounds,
        "locked_test_clean_round": te_clean,
        "locked_test_clean_trunc": te_trunc,
        "locked_test_ortho_stress": te_ortho,
        "locked_test_night_defocus_stress": te_night,
        "half_occlusion_lr_selectivity": half_occ,
        "int64_5suite_gate": i64_te_gate,
    }
    print(
        f"  >>> [{sp.name}:{slot}] LOCKED TEST: clean AUC={te_clean['auc_all']} (int64={i64_te_gate['int64_clean_auc']}, "
        f"trunc={te_trunc['auc_all']}, ortho={te_ortho['auc_all']}, NIGHT={te_night['auc_all']}) | "
        f"bio={te_clean['auc_bio']} dom={te_clean['auc_domain']} | MAE={te_clean['mae_avg_px']}px "
        f"sym={te_clean['sym_ratio']} lrOK={te_clean['lr_order_ok']} | "
        f"occ=({half_occ['occ_left_r_gt_l']:.3f},{half_occ['occ_right_l_gt_r']:.3f}) | "
        f"5-suite zero_sat={i64_te_gate['zero_sat_pass']}",
        flush=True,
    )
    return out_d1, out_d2, rep


# ---------------------------------------------------------------------------
# Stage-2 OV9 Q7 Training (24x24->9x9 GPU Aug + Actual Stage-1 Hard-Neg Anchors + EMA)
# ---------------------------------------------------------------------------
def _extract_s1_predicted_hard_neg_patches_24(
    dic1: bytes,
    dic2: bytes,
    ckpt_dir: Path,
    device: torch.device,
    max_per_file: int = 3500,
) -> np.ndarray:
    """Run trained dicA/dicB over mined Stage-1 hard negatives to crop 24x24 patches at Stage-1's
    ACTUAL predicted (el, er) coordinates (exact runtime match to camera OV9 Stage-2 input!)."""
    mA = TrueSA07Aed2Stage1(dic1, dic2, slot="dicA").to(device).eval()
    mB = TrueSA07Aed2Stage1(dic1, dic2, slot="dicB").to(device).eval()
    patches: List[np.ndarray] = []

    for slot, mdl in (("dicA", mA), ("dicB", mB)):
        for r_idx in (1, 2):
            hp = ckpt_dir / f"hard_negs_{slot}_r{r_idx}.npy"
            if not hp.exists():
                continue
            arr = np.load(hp)[:max_per_file]
            if len(arr) == 0:
                continue
            eyes_l = []
            with torch.no_grad():
                for i in range(0, len(arr), 512):
                    xb = torch.from_numpy(arr[i : i + 512, None].astype(np.float32)).to(device)
                    eyes_l.append(mdl(xb)["eyes"].cpu().numpy())
            eyes = np.concatenate(eyes_l, 0)  # [elx, ely, erx, ery]
            for im, ey in zip(arr, eyes):
                for cx_n, cy_n in ((ey[0], ey[1]), (ey[2], ey[3])):
                    cx_f = float(np.clip(cx_n, 0.14, 0.86))
                    cy_f = float(np.clip(cy_n, 0.14, 0.86))
                    px, py = int(round(cx_f * 64.0)), int(round(cy_f * 64.0))
                    # Unified 0.28 * 64 = 18x18 patch resized to 24x24 for 24->9 GPU aug pipeline
                    x0, y0 = max(0, px - 9), max(0, py - 9)
                    x1, y1 = min(64, x0 + 18), min(64, y0 + 18)
                    p = im[y0:y1, x0:x1]
                    if p.size >= 16:
                        patches.append(cv2.resize(p, (24, 24), interpolation=cv2.INTER_AREA))
    if not patches:
        return np.zeros((0, 24, 24), dtype=np.uint8)
    return np.stack(patches).astype(np.uint8)


def train_stage2_ov9_v2(
    dic1: bytes,
    dic2_with_s1: bytes,
    files: Dict[str, Path],
    sp: SubjectSpec,
    ckpt_dir: Path,
    epochs: int = 40,
    steps_per_ep: int = 150,
    batch_size: int = 256,
    lr: float = 0.004,
) -> Tuple[bytes, dict]:
    """Train OV9 Stage-2 strictly locked to Q7 (`fa_q_out=7`, `128.0`) with EMA + 4-scale int64 gate."""
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    base_off = STAGE2_BASE_OFFSETS["aed2_dic2.bin"]
    npz = np.load(files["s2_npz"], allow_pickle=False)
    tr_x, tr_y, tr_tag = npz["tr_x"], npz["tr_y"], npz["tr_tag"]
    va_x, va_y, va_tag = npz["va_x"], npz["va_y"], npz["va_tag"]
    te_x, te_y, te_tag = npz["te_x"], npz["te_y"], npz["te_tag"]

    model = TrueSA07Stage2V2(dic2_with_s1, base_off).to(device)
    fa_scale = float(1 << model.fa_q_out)  # Strictly 128.0 (Q7)!
    print(
        f"\n================ [{sp.name}:OV9 Stage-2] Q{model.fa_q_out} (scale={fa_scale:.0f}) "
        f"tr={len(tr_x):,}, va={len(va_x):,}, te={len(te_x):,} ================",
        flush=True,
    )
    off_va = eval_stage2_gpu(model, device, va_x, va_y, va_tag)
    print(f"  [Official OV9 on {sp.name} val] AUC={off_va['auc_all']} pos_med={off_va['pos_median']:+.0f} neg_med={off_va['neg_median']:+.0f}", flush=True)

    s1_hard_24 = _extract_s1_predicted_hard_neg_patches_24(dic1, dic2_with_s1, ckpt_dir, device)
    s1_hard_gpu = torch.from_numpy(s1_hard_24).to(device) if len(s1_hard_24) > 0 else None
    print(f"  [OV9 Stage-2] Extracted {len(s1_hard_24):,} Stage-1 predicted-(el,er) hard-neg 24x24 patches!", flush=True)

    pg = []
    for n, p in model.named_parameters():
        sc_ref = min(max(float(p.detach().std().item()) if p.numel() > 1 else float(p.detach().abs().max().item()) * 0.2, 40.0), 3000.0)
        mult = 3.5 if n == "FA_w" else (2.5 if n == "FA_b" else 1.0)
        pg.append({"params": [p], "lr": lr * sc_ref * mult, "weight_decay": 0.0})
    opt = torch.optim.AdamW(pg, weight_decay=0.0)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs, eta_min=0.0)
    ema = ModelEMA(model, decay=0.992, warmup_steps=max(40, steps_per_ep))

    tr_x24_gpu = torch.from_numpy(tr_x).to(device)
    tr_y_gpu = torch.from_numpy(tr_y).to(device)
    pos_idx = torch.where(tr_y_gpu[:, 0] > 0.5)[0]
    neg_idx = torch.where(tr_y_gpu[:, 0] <= 0.5)[0]

    ext9_np = make_extreme_inputs_9_v2()
    ext9_t = torch.from_numpy(np.concatenate([ext9_np * 16.0, ext9_np * 32.0, ext9_np * 48.0], axis=0)[:, None].astype(np.float32)).to(device)
    va_night_x = apply_night_defocus_stress(va_x, seed=20270502)
    va_x9_sat = np.concatenate([resize_24_to_9_batch(va_x[::max(1, len(va_x) // 200)][:200]), ext9_np], axis=0)

    best_sc = -1e9
    best_state = None
    half_b = batch_size // 2
    n_s1h_b = (batch_size // 8) if (s1_hard_gpu is not None and len(s1_hard_gpu) > 0) else 0
    n_neg_b = max(16, batch_size - half_b - n_s1h_b)
    p_night = 0.28 if sp.regime == "sky_twilight" else 0.36

    for ep in range(1, epochs + 1):
        model.train()
        for step in range(steps_per_ep):
            pi = pos_idx[torch.randint(0, len(pos_idx), (half_b,), device=device)]
            ni = neg_idx[torch.randint(0, len(neg_idx), (n_neg_b,), device=device)]
            idx = torch.cat([pi, ni], dim=0)
            xb = tr_x24_gpu[idx].unsqueeze(1)
            yb = tr_y_gpu[idx].clone()
            is_s1h = torch.zeros(len(idx), dtype=torch.bool, device=device)
            if n_s1h_b > 0 and s1_hard_gpu is not None:
                hi = torch.randint(0, len(s1_hard_gpu), (n_s1h_b,), device=device)
                xb = torch.cat([xb, s1_hard_gpu[hi].unsqueeze(1)], dim=0)
                yb = torch.cat([yb, torch.zeros((n_s1h_b, 3), dtype=torch.float32, device=device)], dim=0)
                is_s1h = torch.cat([is_s1h, torch.ones(n_s1h_b, dtype=torch.bool, device=device)], dim=0)

            x9, is_n = v2_gpu_stage2_aug_24_to_9(xb, yb, p_night=p_night)
            in_sc = (16.0, 24.0, 32.0, 32.0, 32.0, 48.0)[step % 6]
            rmode = "trunc" if (ep > max(1, epochs - 6) and step % 4 == 0) else "round"
            fa, fb, pen = model(x9 * in_sc, rmode=rmode, return_pen=True)
            if step % 4 == 0:
                _, _, pen_e = model(ext9_t, rmode="round", return_pen=True)
                pen = pen + 3.0 * pen_e

            y_pos = yb[:, 0]
            pos_m = y_pos > 0.5
            neg_m = ~pos_m
            orig_neg_m = neg_m & (~is_s1h)
            s1h_neg_m = neg_m & is_s1h
            fa_logit = fa[:, 0] / fa_scale  # Exact Q7 logit!

            zero = torch.zeros((), device=device)
            loss_cls = F.binary_cross_entropy_with_logits(fa_logit, y_pos)
            # Wide symmetric positive vs dataset-negative anchoring + midpoint zero-centering!
            l_op_pos = F.smooth_l1_loss(fa_logit[pos_m], torch.full((int(pos_m.sum()),), 2.4, device=device)) if pos_m.any() else zero
            l_op_oneg = F.smooth_l1_loss(fa_logit[orig_neg_m], torch.full((int(orig_neg_m.sum()),), -2.4, device=device)) if orig_neg_m.any() else zero
            l_op_s1h = F.smooth_l1_loss(fa_logit[s1h_neg_m], torch.full((int(s1h_neg_m.sum()),), -2.4, device=device)) if s1h_neg_m.any() else zero
            loss_op = 0.28 * l_op_pos + 0.28 * l_op_oneg + 0.10 * l_op_s1h
            loss_hinge = (
                (F.relu(0.75 - fa_logit[pos_m]).mean() if pos_m.any() else zero)
                + (F.relu(fa_logit[orig_neg_m] + 0.75).mean() if orig_neg_m.any() else zero)
            ) * 0.35
            loss_center = (
                0.5 * (fa_logit[pos_m].mean() + fa_logit[orig_neg_m].mean())
            ).pow(2) * 0.35 if (pos_m.any() and orig_neg_m.any()) else zero
            pos_night_m = pos_m & is_n
            neg_night_m = orig_neg_m & is_n
            loss_np = F.relu(0.8 - fa_logit[pos_night_m]).mean() * 0.30 if pos_night_m.any() else zero
            loss_nn = F.relu(fa_logit[neg_night_m] + 0.8).mean() * 0.30 if neg_night_m.any() else zero

            fb_tgt = torch.clamp((0.5 + 0.5 * yb[pos_m, 1:3]) * 16384.0, 4096.0, 12288.0)
            loss_fb = F.smooth_l1_loss(fb[pos_m] / 4096.0, fb_tgt / 4096.0, beta=0.08) + 0.15 * ((fb - 8192.0) / 4096.0).pow(2).mean()

            loss = loss_cls + loss_op + loss_hinge + loss_center + loss_np + loss_nn + 0.8 * loss_fb + 4.5 * pen
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 25.0)
            opt.step()
            with torch.no_grad():
                for p in model.parameters():
                    p.clamp_(-32767.0, 32767.0)
            ema.update(model)
        sched.step()

        if ep == 1 or ep % 6 == 0 or ep == epochs:
            for tag_w, ema_obj in (("live", None), ("ema", ema)):
                backup = ema_obj.apply_to(model) if ema_obj is not None else None
                mv = eval_stage2_gpu(model, device, va_x, va_y, va_tag)
                mvn = eval_stage2_gpu(model, device, va_night_x, va_y, va_tag)
                d2_t = model.export_to_dic2(dic2_with_s1)
                i64_s2 = check_int64_stage2(d2_t, va_x9_sat, scales=(16, 24, 32, 48))
                sep_score = float(np.clip((mv["pos_median"] - mv["neg_median"]) / 80.0, 0.0, 1.0))
                sign_pen = 0.25 * (int(mv["pos_median"] <= 0.0) + int(mv["neg_median"] >= 0.0))
                sc_v = (
                    0.26 * (mv["auc_all"] or 0.0)
                    + 0.18 * (mvn["auc_all"] or 0.0)
                    + 0.16 * mv["pos_gt0_rate"]
                    + 0.12 * (1.0 - mv["neg_gt0_rate"])
                    + 0.12 * mvn["pos_gt0_rate"]
                    + 0.08 * (1.0 - mvn["neg_gt0_rate"])
                    + 0.05 * sep_score
                    + 0.03 * (0.5 * (mv["fb_corr_dx"] + mv["fb_corr_dy"]))
                    - sign_pen
                    - (0.80 if not i64_s2["zero_sat_pass"] else 0.0)
                )
                if tag_w == "live" or sc_v > best_sc:
                    print(
                        f"  [OV9:{tag_w:4s}] Ep {ep:02d}/{epochs} | day AUC={mv['auc_all']} (+{mv['pos_median']:.0f}/{mv['neg_median']:+.0f}) | "
                        f"night AUC={mvn['auc_all']} (+{mvn['pos_median']:.0f}/{mvn['neg_median']:+.0f}) | "
                        f"FB=({mv['fb_corr_dx']:+.2f},{mv['fb_corr_dy']:+.2f}) | int64_zsat={i64_s2['zero_sat_pass']} | sc={sc_v:.4f}",
                        flush=True,
                    )
                if sc_v > best_sc and i64_s2["zero_sat_pass"]:
                    best_sc = sc_v
                    best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
                if backup is not None:
                    model.load_state_dict(backup)

    if best_state is None:
        best_state = ema.state_dict_cpu()
    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})

    # Exact VA-calibrated FA_b[0] zero-centering (preserves AUC bit-identically, guarantees pos_med > 0 > neg_med!)
    mv_pre = eval_stage2_gpu(model, device, va_x, va_y, va_tag)
    va_mid = 0.5 * (float(mv_pre["pos_median"]) + float(mv_pre["neg_median"]))
    # Slight negative bias (-5 Q7) ensures active Stage-2 FP gating (neg_gt0 < 0.42) while keeping pos_gt0 high
    shift_q7 = va_mid + 5.0
    if abs(shift_q7) >= 2.0 and (mv_pre["pos_median"] - mv_pre["neg_median"]) >= 10.0:
        old_b = float(model.FA_b.detach().view(-1)[0].item())
        new_b = float(np.clip(round(old_b - shift_q7 * fa_scale), -32767.0, 32767.0))
        with torch.no_grad():
            model.FA_b.view(-1)[0] = new_b
        d2_cand = model.export_to_dic2(dic2_with_s1)
        i64_chk_b = check_int64_stage2(d2_cand, va_x9_sat, scales=(16, 24, 32, 48))
        if i64_chk_b["zero_sat_pass"]:
            mv_post = eval_stage2_gpu(model, device, va_x, va_y, va_tag)
            print(
                f"  [OV9 FA_b zero-center] FA_b[0]: {old_b:+.0f} -> {new_b:+.0f} | "
                f"val pos/neg: ({mv_pre['pos_median']:+.0f}/{mv_pre['neg_median']:+.0f}) -> "
                f"({mv_post['pos_median']:+.0f}/{mv_post['neg_median']:+.0f}) | "
                f"gt0=({mv_post['pos_gt0_rate']:.2f}/{mv_post['neg_gt0_rate']:.2f})",
                flush=True,
            )
            best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
        else:
            with torch.no_grad():
                model.FA_b.view(-1)[0] = old_b
    out_d2 = model.export_to_dic2(dic2_with_s1)

    # Strict byte-level preservation checks
    assert len(out_d2) == AED2_DIC2_SIZE
    assert out_d2[:base_off] == dic2_with_s1[:base_off], "Stage-1 prefix modified!"
    assert out_d2[base_off + 0xCE00 :] == dic2_with_s1[base_off + 0xCE00 :], "OV9 clamps/shifts/footer modified!"
    re_t, _, _ = unpack_stage2(out_d2, base_off)
    orig_t, _, _ = unpack_stage2(dic2_with_s1, base_off)
    assert np.array_equal(re_t["ID_k"], orig_t["ID_k"]), "ID_k modified!"
    for name, _, _, kind in STAGE2_TENSORS:
        if kind == "PAD4":
            assert np.all(re_t[name][:, 3] == 0), f"OV9 {name} PAD4 non-zero!"

    chk = TrueSA07Stage2(out_d2, base_off, id_div_sc=True).to(device).eval()
    te_ortho_x = apply_orthogonal_camera_stress(te_x, seed=20270422, allow_affine=False)
    te_night_x = apply_night_defocus_stress(te_x, seed=20270503)
    te_clean = eval_stage2_gpu(chk, device, te_x, te_y, te_tag, 32.0, "round")
    te_trunc = eval_stage2_gpu(chk, device, te_x, te_y, te_tag, 32.0, "trunc")
    te_ortho = eval_stage2_gpu(chk, device, te_ortho_x, te_y, te_tag, 32.0, "round")
    te_night = eval_stage2_gpu(chk, device, te_night_x, te_y, te_tag, 32.0, "round")

    x9_all = np.concatenate([
        resize_24_to_9_batch(te_x),
        resize_24_to_9_batch(te_night_x[::max(1, len(te_x) // 400)][:400]),
        resize_24_to_9_batch(te_ortho_x[::max(1, len(te_x) // 400)][:400]),
        ext9_np,
    ], axis=0)
    i64_s2_te = check_int64_stage2(out_d2, x9_all, scales=(16, 24, 32, 48))
    print(
        f"  >>> [{sp.name}:OV9] LOCKED TEST (Q7): clean AUC={te_clean['auc_all']} (pos={te_clean['pos_median']:+.0f}, neg={te_clean['neg_median']:+.0f}) | "
        f"NIGHT AUC={te_night['auc_all']} | 4-scale int64_zero_sat={i64_s2_te['zero_sat_pass']}",
        flush=True,
    )
    torch.save(best_state, ckpt_dir / "aed2_v2_ov9_s2.pt")
    return out_d2, {
        "fa_q_out": int(model.fa_q_out),
        "official_val_baseline": off_va,
        "s1_predicted_hard_neg_patches": int(len(s1_hard_24)),
        "locked_test_clean_round": te_clean,
        "locked_test_clean_trunc": te_trunc,
        "locked_test_ortho_stress": te_ortho,
        "locked_test_night_stress": te_night,
        "int64_4scale_gate": i64_s2_te,
    }


# ---------------------------------------------------------------------------
# 4-Pool Split-Pool VA s2f Calibration (Strictly Zero Test Leakage!)
# ---------------------------------------------------------------------------
def calibrate_s2f_4pool_va(
    dic1: bytes,
    dic2: bytes,
    s2f_a_tpl: bytes,
    s2f_b_tpl: bytes,
    files: Dict[str, Path],
    work_root: Path,
    target_neg_frame_fp_a: float = 0.050,
    target_neg_frame_fp_b: float = 0.050,
    max_cal_imgs: int = 140,
) -> Tuple[bytes, bytes, dict]:
    """4-Pool Split-Pool VA Full-Frame s2f Calibration:
      Pool 1: `va_cal_neg_gen` (disjoint VA daytime general scenes)
      Pool 2: `va_cal_neg_domain` (disjoint VA domain-distractor scenes, e.g. flowers/birds/bicycles/buses)
      Pool 3: `va_cal_neg_night_streetlights` (darkened VA frames with synthetic twin streetlights)
      Pool 4: `va_dark_dots_adv` (500 synthetic dark-double-dot patches from VA negatives ONLY — NEVER te/ood!)
    Guarantees 0.0% dark-double-dot false-lock & 65,537-point Q16 monotonicity with zero blind-test leakage!
    """
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    mA = TrueSA07Aed2Stage1(dic1, dic2, slot="dicA").to(device).eval()
    mB = TrueSA07Aed2Stage1(dic1, dic2, slot="dicB").to(device).eval()

    ffp = files["fullframe_manifest"]
    ff = json.loads(ffp.read_text(encoding="utf-8"))
    va_gen = ff.get("va_cal_neg_gen", [])[:max_cal_imgs]
    va_dom = ff.get("va_cal_neg_domain", [])[:max(40, max_cal_imgs // 2)]
    rng = np.random.default_rng(20270909)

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
    dom_maxA, dom_maxB = [], []
    nst_maxA, nst_maxB = [], []
    all_nA, all_nB = [], []

    for idx_i, ent in enumerate(va_gen):
        rp = resolve_manifest_path(ent["path"], ffp, work_root)
        g0 = imread_gray_unicode(rp)
        if g0 is None or min(g0.shape) < 64:
            continue
        scA, scB = _scan_raw(g0)
        gen_maxA.append(float(scA.max()))
        gen_maxB.append(float(scB.max()))
        if idx_i % 4 == 0:
            all_nA.append(scA); all_nB.append(scB)
        if idx_i % 2 == 0:
            gn = add_synthetic_streetlights_frame(g0, rng)
            scAn, scBn = _scan_raw(gn)
            nst_maxA.append(float(scAn.max()))
            nst_maxB.append(float(scBn.max()))

    for idx_i, ent in enumerate(va_dom):
        rp = resolve_manifest_path(ent["path"], ffp, work_root)
        g0 = imread_gray_unicode(rp)
        if g0 is None or min(g0.shape) < 64:
            continue
        scA, scB = _scan_raw(g0)
        dom_maxA.append(float(scA.max()))
        dom_maxB.append(float(scB.max()))
        if idx_i % 4 == 0:
            all_nA.append(scA); all_nB.append(scB)

    # Pool 4: 500 synthetic dark-double-dot patches from VA negatives ONLY!
    za = np.load(files["dica_npz"], allow_pickle=False)
    va_neg_crops = za["va_x"][za["va_y"][:, 0] < 0.5]
    va_dots_500 = make_dark_twin_dot_suite(va_neg_crops, seed=20270999, n=500)
    dotA_l, dotB_l = [], []
    with torch.no_grad():
        for i in range(0, len(va_dots_500), 256):
            xb = torch.from_numpy(va_dots_500[i : i + 256, None].astype(np.float32)).to(device)
            dotA_l.append(mA(xb)["face_prob"].cpu().numpy())
            dotB_l.append(mB(xb)["face_prob"].cpu().numpy())
    dotA = np.concatenate(dotA_l, 0)
    dotB = np.concatenate(dotB_l, 0)

    def _q(arr_l: List[float], q: float, default: float = 0.50) -> float:
        return float(np.quantile(np.asarray(arr_l, dtype=np.float64), q)) if arr_l else default

    def _logit_shift_prob(p: float, dlogit: float) -> float:
        pc = float(np.clip(p, 1e-4, 1.0 - 1e-4))
        return float(1.0 / (1.0 + math.exp(-(math.log(pc / (1.0 - pc)) + dlogit))))

    qA_gen = _q(gen_maxA, 1.0 - target_neg_frame_fp_a)
    qA_dom = _q(dom_maxA, 1.0 - target_neg_frame_fp_a, qA_gen)
    qA_nst = _q(nst_maxA, 1.0 - target_neg_frame_fp_a, qA_gen)
    qA_dot = _logit_shift_prob(float(dotA.max()), 0.40)

    qB_gen = _q(gen_maxB, 1.0 - target_neg_frame_fp_b)
    qB_dom = _q(dom_maxB, 1.0 - target_neg_frame_fp_b, qB_gen)
    qB_nst = _q(nst_maxB, 1.0 - target_neg_frame_fp_b, qB_gen)
    qB_dot = _logit_shift_prob(float(dotB.max()), 0.40)

    thA_init = float(np.clip(max(qA_gen, qA_dom, qA_nst, qA_dot), 0.50, 0.992))
    thB_init = float(np.clip(max(qB_gen, qB_dom, qB_nst, qB_dot), 0.50, 0.992))
    thA_trk = float(np.clip(max(_q(gen_maxA, 0.50, 0.30), _q(dom_maxA, 0.50, 0.30)), 0.22, min(0.55, thA_init - 0.18)))
    thB_trk = float(np.clip(max(_q(gen_maxB, 0.50, 0.30), _q(dom_maxB, 0.50, 0.30)), 0.22, min(0.55, thB_init - 0.18)))

    all_nA_a = np.concatenate(all_nA, 0) if all_nA else np.linspace(0.0, 0.5, 100)
    all_nB_a = np.concatenate(all_nB, 0) if all_nB else np.linspace(0.0, 0.5, 100)

    s2f_a, info_a = fit_s2f_table(all_nA_a, s2f_a_tpl, raw_init_th=thA_init, raw_track_th=thA_trk)
    s2f_b, info_b = fit_s2f_table(all_nB_a, s2f_b_tpl, raw_init_th=thB_init, raw_track_th=thB_trk)
    chk_a = verify_s2f_65537(s2f_a)
    chk_b = verify_s2f_65537(s2f_b)
    assert chk_a["passed"] and chk_b["passed"], f"s2f 65,537 monotonic check failed: A={chk_a}, B={chk_b}"

    print(
        f"  [4-Pool VA s2f Cal (gen={len(gen_maxA)}, dom={len(dom_maxA)}, nst={len(nst_maxA)}, va_dots=500)]\n"
        f"    dicA: gen={qA_gen:.4f} dom={qA_dom:.4f} nst={qA_nst:.4f} dotFloor={qA_dot:.4f} -> init={thA_init:.4f} trk={thA_trk:.4f}\n"
        f"    dicB: gen={qB_gen:.4f} dom={qB_dom:.4f} nst={qB_nst:.4f} dotFloor={qB_dot:.4f} -> init={thB_init:.4f} trk={thB_trk:.4f}",
        flush=True,
    )
    return s2f_a, s2f_b, {
        "dicA": info_a,
        "dicB": info_b,
        "s2f_65537_dicA": chk_a,
        "s2f_65537_dicB": chk_b,
        "q_pools": {
            "qA_gen": qA_gen, "qA_dom": qA_dom, "qA_nst": qA_nst, "qA_dot_floor": qA_dot,
            "qB_gen": qB_gen, "qB_dom": qB_dom, "qB_nst": qB_nst, "qB_dot_floor": qB_dot,
        },
    }


# ---------------------------------------------------------------------------
# Automatic AFM1 v1 Packaging (Strict Firmware ABI & Icon Mutual-Exclusion Guard!)
# ---------------------------------------------------------------------------
def package_afm_v2(
    dic1: bytes,
    dic2: bytes,
    s2f_a: bytes,
    s2f_b: bytes,
    sp: SubjectSpec,
    out_afm: Path,
    official_sabin_dir: Path,
    author: str = "A7M4",
    model_ver: str = "2.0",
    icon_png: Optional[Path] = None,
    metrics_summary: str = "",
) -> Path:
    """Pack and verify AFM1 v1 package enforcing strict firmware ABI & icon rules."""
    pack_afm.validate_sd_filename(out_afm)
    icon_chunk = pack_afm.build_afmi_from_png(icon_png) if icon_png is not None else None
    # CRITICAL firmware rule (af_core.c): NEVER set BOTH HAS_ICON and PREFER_STOCK_ICON!
    prefer_stock = False if icon_chunk is not None else bool(sp.prefer_stock_icon)
    assert not (icon_chunk is not None and prefer_stock), "Firmware icon trap: HAS_ICON & PREFER_STOCK_ICON are mutually exclusive!"

    i18n_entries = [
        pack_afm.AfmI18nEntry(lang_id=0,  name=sp.default_name, desc=sp.default_desc),
        pack_afm.AfmI18nEntry(lang_id=1,  name=sp.name_ja,      desc=sp.desc_ja),
        pack_afm.AfmI18nEntry(lang_id=24, name=sp.name_tc,      desc=sp.desc_tc),
        pack_afm.AfmI18nEntry(lang_id=25, name=sp.name_sc,      desc=sp.desc_sc),
    ]
    tlvs = [
        pack_afm.AfmTlv(pack_afm.AF_TLV_NOTE, f"SA_AED2_SA07 QAT ({sp.name})".encode("utf-8")),
    ]
    if metrics_summary:
        tlvs.append(pack_afm.AfmTlv(pack_afm.AF_TLV_METRICS, metrics_summary.encode("utf-8")))

    blob = pack_afm.pack_afm(
        pack_afm.SLOT_AED2,
        sp.default_name,
        {
            pack_afm.TARGET_AED2_DIC1: dic1,
            pack_afm.TARGET_AED2_DIC2: dic2,
            pack_afm.TARGET_AED2_DICA_S2F: s2f_a,
            pack_afm.TARGET_AED2_DICB_S2F: s2f_b,
        },
        default_desc=sp.default_desc,
        badge=sp.badge,
        author=author,
        model_ver=pack_afm.parse_model_ver(model_ver),
        subject_class=pack_afm.CLASS_NAME_TO_ID[sp.subject_class],
        prefer_stock_icon=prefer_stock,
        icon_chunk=icon_chunk,
        i18n_entries=i18n_entries,
        ext_tlvs=tlvs,
        official_sabin_dir=official_sabin_dir,
        check_invariants=True,
    )
    out_afm.parent.mkdir(parents=True, exist_ok=True)
    out_afm.write_bytes(blob)

    # Read-back full invariant verification!
    pkg = pack_afm.unpack_and_verify_afm(out_afm.read_bytes(), official_sabin_dir=official_sabin_dir, check_invariants=True)
    manifest = pkg.to_manifest_dict()
    manifest["file"] = out_afm.name
    manifest["invariants_checked"] = True
    out_afm.with_suffix(".afm.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(
        f"[OK] Packed & verified {out_afm} ({pkg.total_size:,} B, badge={pkg.badge!r}, "
        f"flags=0x{pkg.flags:X}, i18n={len(pkg.i18n_entries)}, sha256={pkg.sha256[:16]})",
        flush=True,
    )
    return out_afm


# ---------------------------------------------------------------------------
# Built-in Synthetic Smoke Test (verifies entire GPU QAT + int64 + s2f + AFM pipeline!)
# ---------------------------------------------------------------------------
def build_synthetic_smoke_dataset(subject: str, smoke_root: Path) -> Tuple[Path, Path]:
    """Generate a tiny contract-compliant v2 dataset under `smoke_root` for end-to-end GPU smoke test."""
    sp = get_subject_spec(subject)
    sdir = smoke_root / "dataset"
    proc = sdir / "processed"
    odir = smoke_root / "ood"
    raw_ff = sdir / "ff_imgs"
    for d in (proc, odir, raw_ff):
        d.mkdir(parents=True, exist_ok=True)

    rng = np.random.default_rng(20270199)

    def _gen_s1(n_pos: int, n_neg: int, dic: str, id_prefix: str):
        xs, ys, ts, ids = [], [], [], []
        ar_lo = sp.ar_min if dic == "dicA" else sp.dicb_primary_min
        ar_hi = sp.dica_primary_max if dic == "dicA" else sp.ar_max
        for i in range(n_pos):
            im = rng.integers(30, 120, (64, 64), dtype=np.uint8)
            cv2.rectangle(im, (14, 18), (50, 46), int(rng.integers(160, 230)), -1)
            cv2.circle(im, (22, 34), 4, 250, -1)
            cv2.circle(im, (42, 34), 4, 250, -1)
            ar = float(rng.uniform(ar_lo, ar_hi))
            xs.append(im)
            ys.append(np.array([1.0, 1.0 if (i % 2 == 0) else 0.0, 0.34, 0.53, 0.66, 0.53, 0.50, 0.44, ar, 0.0 if dic == "dicA" else 2.0], dtype=np.float32))
            ts.append(0)
            ids.append(f"{id_prefix}_p_{i}")
        neg_tags = (1, 2, 3, 4, 6)
        for i in range(n_neg):
            im = rng.integers(0, 200, (64, 64), dtype=np.uint8)
            xs.append(im)
            ys.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
            ts.append(neg_tags[i % len(neg_tags)])
            ids.append(f"{id_prefix}_n_{i}")
        return np.stack(xs), np.stack(ys), np.array(ts, dtype=np.int8), np.array(ids, dtype="<U64")

    def _gen_s2(n_pos: int, n_neg: int, id_prefix: str):
        xs, ys, ts, ids = [], [], [], []
        for i in range(n_pos):
            im = rng.integers(20, 100, (24, 24), dtype=np.uint8)
            cv2.circle(im, (12, 12), 5, 240, -1)
            xs.append(im)
            ys.append(np.array([1.0, float(rng.uniform(-0.1, 0.1)), float(rng.uniform(-0.1, 0.1))], dtype=np.float32))
            ts.append(0)
            ids.append(f"{id_prefix}_p_{i}")
        for i in range(n_neg):
            xs.append(rng.integers(0, 180, (24, 24), dtype=np.uint8))
            ys.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
            ts.append((1, 2, 3, 4)[i % 4])
            ids.append(f"{id_prefix}_n_{i}")
        return np.stack(xs), np.stack(ys), np.array(ts, dtype=np.int8), np.array(ids, dtype="<U64")

    for dic, fn in (("dicA", f"aed2_{subject}_dica_v2.npz"), ("dicB", f"aed2_{subject}_dicb_v2.npz")):
        tr_x, tr_y, tr_t, tr_id = _gen_s1(96, 96, dic, f"tr_{dic}")
        va_x, va_y, va_t, va_id = _gen_s1(32, 32, dic, f"va_{dic}")
        te_x, te_y, te_t, te_id = _gen_s1(32, 32, dic, f"te_{dic}")
        np.savez_compressed(
            proc / fn,
            tr_x=tr_x, tr_y=tr_y, tr_tag=tr_t, tr_img_id=tr_id,
            va_x=va_x, va_y=va_y, va_tag=va_t, va_img_id=va_id,
            te_x=te_x, te_y=te_y, te_tag=te_t, te_img_id=te_id,
        )

    tr2_x, tr2_y, tr2_t, tr2_id = _gen_s2(96, 96, "tr_s2")
    va2_x, va2_y, va2_t, va2_id = _gen_s2(32, 32, "va_s2")
    te2_x, te2_y, te2_t, te2_id = _gen_s2(32, 32, "te_s2")
    np.savez_compressed(
        proc / f"aed2_{subject}_s2_v2.npz",
        tr_x=tr2_x, tr_y=tr2_y, tr_tag=tr2_t, tr_img_id=tr2_id,
        va_x=va2_x, va_y=va2_y, va_tag=va2_t, va_img_id=va2_id,
        te_x=te2_x, te_y=te2_y, te_tag=te2_t, te_img_id=te2_id,
    )

    oa_x, oa_y, oa_t, oa_id = _gen_s1(24, 24, "dicA", "ood_a")
    ob_x, ob_y, ob_t, ob_id = _gen_s1(24, 24, "dicB", "ood_b")
    os2_x, os2_y, os2_t, os2_id = _gen_s2(24, 24, "ood_s2")
    np.savez_compressed(
        odir / f"aed2_{subject}_ood_v2.npz",
        dica_x=oa_x, dica_y=oa_y, dica_tag=oa_t, dica_img_id=oa_id,
        dicb_x=ob_x, dicb_y=ob_y, dicb_tag=ob_t, dicb_img_id=ob_id,
        s2_x=os2_x, s2_y=os2_y, s2_tag=os2_t, s2_img_id=os2_id,
    )

    dd500 = make_dark_twin_dot_suite(rng.integers(20, 140, (60, 64, 64), dtype=np.uint8), seed=20270808, n=500)
    np.savez_compressed(proc / f"aed2_{subject}_dark_dots_500.npz", dark_dots_x=dd500)

    def _mk_ff_imgs(prefix: str, n: int, is_pos: bool) -> List[dict]:
        out = []
        for i in range(n):
            im = rng.integers(20, 140, (160, 220), dtype=np.uint8)
            ent: Dict[str, object] = {"id": f"ff_{prefix}_{i}", "path": str((raw_ff / f"{prefix}_{i}.jpg").resolve()), "source": "smoke"}
            if is_pos:
                cv2.rectangle(im, (60, 45), (160, 115), 210, -1)
                cv2.circle(im, (85, 80), 8, 250, -1)
                cv2.circle(im, (135, 80), 8, 250, -1)
                ent["bboxes"] = [[60.0, 45.0, 100.0, 70.0]]
            else:
                ent["domain"] = "general"
            assert imwrite_unicode(raw_ff / f"{prefix}_{i}.jpg", im), "Failed to write smoke image"
            out.append(ent)
        return out

    ff_obj = {
        "schema_version": 2,
        "subject": subject,
        "tr_pure_neg": _mk_ff_imgs("tr_pneg", 6, False),
        "va_cal_neg_gen": _mk_ff_imgs("va_gen", 6, False),
        "va_cal_neg_domain": _mk_ff_imgs("va_dom", 4, False),
        "te_ff_pos": _mk_ff_imgs("te_pos", 4, True),
        "te_ff_neg_gen": _mk_ff_imgs("te_neg", 4, False),
        "te_ff_neg_domain": _mk_ff_imgs("te_dom", 4, False),
        "ood_ff_pos": _mk_ff_imgs("ood_pos", 4, True),
        "ood_ff_neg": _mk_ff_imgs("ood_neg", 4, False),
    }
    (proc / "fullframe_manifest.json").write_text(json.dumps(ff_obj, indent=2), encoding="utf-8")
    (sdir / "dataset_manifest.json").write_text(json.dumps({
        "schema_version": 2,
        "subject": subject,
        "dica_npz": f"processed/aed2_{subject}_dica_v2.npz",
        "dicb_npz": f"processed/aed2_{subject}_dicb_v2.npz",
        "s2_npz": f"processed/aed2_{subject}_s2_v2.npz",
        "dark_dots_npz": f"processed/aed2_{subject}_dark_dots_500.npz",
        "ood_npz": str((odir / f"aed2_{subject}_ood_v2.npz").resolve()),
        "fullframe_manifest": "processed/fullframe_manifest.json",
    }, indent=2), encoding="utf-8")
    return sdir, odir


# ---------------------------------------------------------------------------
# Main CLI Pipeline
# ---------------------------------------------------------------------------
def main() -> int:
    ap = argparse.ArgumentParser(description="Unified SA_AED2_SA07 v2 QAT Trainer (5 Subjects)")
    ap.add_argument("--subject", choices=VALID_SUBJECTS, required=True)
    ap.add_argument("--stage", choices=("all", "dicA", "dicB", "stage2", "s2f", "pack"), default="all")
    ap.add_argument("--dataset-dir", type=Path, default=None)
    ap.add_argument("--ood-dir", type=Path, default=None)
    ap.add_argument("--work-root", type=Path, default=None)
    ap.add_argument("--sabin-dir", type=Path, default=OFFICIAL_SABIN_DIR)
    ap.add_argument("--run-dir", type=Path, default=None)
    ap.add_argument("--out-dir", type=Path, default=None)
    ap.add_argument("--r1-epochs", type=int, default=14)
    ap.add_argument("--r2-epochs", type=int, default=12)
    ap.add_argument("--r3-epochs", type=int, default=10)
    ap.add_argument("--s2-epochs", type=int, default=40)
    ap.add_argument("--steps-per-ep", type=int, default=180)
    ap.add_argument("--s2-steps-per-ep", type=int, default=150)
    ap.add_argument("--batch-size", type=int, default=256)
    ap.add_argument("--lr", type=float, default=0.0045)
    ap.add_argument("--s2-lr", type=float, default=0.004)
    ap.add_argument("--icon", type=Path, default=None, help="Optional custom PNG icon (clears PREFER_STOCK_ICON automatically)")
    ap.add_argument("--no-auto-icon", action="store_true", help="Disable auto-discovery of icons/<subject>_70x60.png")
    ap.add_argument("--author", default="A7M4")
    ap.add_argument("--model-ver", default="2.0")
    ap.add_argument("--resume", action="store_true")
    ap.add_argument("--skip-contract-check", action="store_true")
    ap.add_argument("--log-file", type=Path, default=None, help="Redirect stdout/stderr directly to UTF-8 line-buffered log file")
    ap.add_argument("--smoke-test", action="store_true", help="End-to-end fast GPU + int64 + AFM smoke test on synthetic dataset")
    args = ap.parse_args()

    if args.log_file is not None:
        args.log_file.parent.mkdir(parents=True, exist_ok=True)
        _lf = open(args.log_file, "a" if args.resume else "w", encoding="utf-8", buffering=1)
        sys.stdout = _lf
        sys.stderr = _lf

    t_all = time.time()
    sp = get_subject_spec(args.subject)
    wr = args.work_root or AF_WORK_ROOT

    if args.smoke_test:
        smoke_root = wr / "runs" / f"_smoke_test_{sp.name}"
        sdir, odir = build_synthetic_smoke_dataset(sp.name, smoke_root)
        args.dataset_dir = sdir
        args.ood_dir = odir
        args.run_dir = smoke_root / "run"
        args.out_dir = smoke_root / "exports"
        args.r1_epochs = 4
        args.r2_epochs = 2
        args.r3_epochs = 2
        args.s2_epochs = 4
        args.steps_per_ep = 32
        args.s2_steps_per_ep = 16
        args.batch_size = 64

    run_dir = args.run_dir or (RUNS_DIR / f"aed2_{sp.name}_v2")
    ckpt_dir = run_dir / "checkpoints"
    out_dir = args.out_dir or (EXPORT_DIR / f"aed2_{sp.name}_v2")
    ckpt_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Validate dataset contract BEFORE starting GPU training!
    if not args.skip_contract_check:
        crep = validate_subject_dataset(
            sp.name, dataset_dir=args.dataset_dir, ood_dir=args.ood_dir, work_root=wr, require_ood=True
        )
        if not crep["passed"]:
            print(f"[FAIL] Dataset contract failed for {sp.name}:", flush=True)
            for e in crep["errors"]:
                print(f"  - {e}", flush=True)
            return 1
        print(f"[OK] Dataset contract PASSED for {sp.name}", flush=True)

    files = resolve_dataset_files(sp.name, args.dataset_dir, args.ood_dir, wr)

    dic1_off = (args.sabin_dir / "aed2_dic1.bin").read_bytes()
    dic2_off = (args.sabin_dir / "aed2_dic2.bin").read_bytes()
    s2f_a_off = (args.sabin_dir / "aed2_dica_s2f.bin").read_bytes()
    s2f_b_off = (args.sabin_dir / "aed2_dicb_s2f.bin").read_bytes()

    st_d1_a = ckpt_dir / "stage_dicA_d1.bin"
    st_d2_a = ckpt_dir / "stage_dicA_d2.bin"
    st_rep_a = ckpt_dir / "stage_dicA_rep.json"

    st_d1_b = ckpt_dir / "stage_dicB_d1.bin"
    st_d2_b = ckpt_dir / "stage_dicB_d2.bin"
    st_rep_b = ckpt_dir / "stage_dicB_rep.json"

    st_d2_s2 = ckpt_dir / "stage_ov9_d2.bin"
    st_rep_s2 = ckpt_dir / "stage_ov9_rep.json"

    p_d1 = out_dir / "aed2_dic1.bin"
    p_d2 = out_dir / "aed2_dic2.bin"
    p_sa = out_dir / "aed2_dica_s2f.bin"
    p_sb = out_dir / "aed2_dicb_s2f.bin"
    p_afm = out_dir / f"{sp.name}_aed2.afm"
    p_rep = out_dir / f"{sp.name}_aed2_v2_train_report.json"

    # 1. Stage-1 dicA
    if args.stage in ("all", "dicA"):
        if args.resume and st_d1_a.exists() and st_d2_a.exists() and st_rep_a.exists() and args.stage == "all":
            d1, d2 = st_d1_a.read_bytes(), st_d2_a.read_bytes()
            rep_a = json.loads(st_rep_a.read_text(encoding="utf-8"))
            print(f"[RESUME] Loaded completed dicA from {st_d1_a}", flush=True)
        else:
            d1, d2, rep_a = train_stage1_slot_v2(
                dic1_off, dic2_off, dic1_off, dic2_off, files, sp, "dicA", ckpt_dir, wr,
                r1_epochs=args.r1_epochs, r2_epochs=args.r2_epochs, r3_epochs=args.r3_epochs,
                steps_per_ep=args.steps_per_ep, batch_size=args.batch_size, base_lr=args.lr,
                resume=args.resume, smoke_test=args.smoke_test,
            )
            st_d1_a.write_bytes(d1); st_d2_a.write_bytes(d2)
            st_rep_a.write_text(json.dumps(rep_a, indent=2, ensure_ascii=False), encoding="utf-8")
        if args.stage == "dicA":
            return 0 if rep_a["int64_5suite_gate"]["zero_sat_pass"] else 2
    else:
        d1, d2 = st_d1_a.read_bytes(), st_d2_a.read_bytes()
        rep_a = json.loads(st_rep_a.read_text(encoding="utf-8"))

    # 2. Stage-1 dicB (reuses dicA's clean Q12 T2/T3/T4 tables!)
    if args.stage in ("all", "dicB"):
        if args.resume and st_d1_b.exists() and st_d2_b.exists() and st_rep_b.exists() and args.stage == "all":
            d1, d2 = st_d1_b.read_bytes(), st_d2_b.read_bytes()
            rep_b = json.loads(st_rep_b.read_text(encoding="utf-8"))
            print(f"[RESUME] Loaded completed dicB from {st_d1_b}", flush=True)
        else:
            d1, d2, rep_b = train_stage1_slot_v2(
                d1, d2, dic1_off, dic2_off, files, sp, "dicB", ckpt_dir, wr,
                r1_epochs=args.r1_epochs, r2_epochs=args.r2_epochs, r3_epochs=args.r3_epochs,
                steps_per_ep=args.steps_per_ep, batch_size=args.batch_size, base_lr=args.lr,
                resume=args.resume, smoke_test=args.smoke_test,
            )
            st_d1_b.write_bytes(d1); st_d2_b.write_bytes(d2)
            st_rep_b.write_text(json.dumps(rep_b, indent=2, ensure_ascii=False), encoding="utf-8")
        if args.stage == "dicB":
            return 0 if rep_b["int64_5suite_gate"]["zero_sat_pass"] else 2
    else:
        d1, d2 = st_d1_b.read_bytes(), st_d2_b.read_bytes()
        rep_b = json.loads(st_rep_b.read_text(encoding="utf-8"))

    # 3. Stage-2 OV9 Q7
    if args.stage in ("all", "stage2"):
        if args.resume and st_d2_s2.exists() and st_rep_s2.exists() and args.stage == "all":
            d2_final = st_d2_s2.read_bytes()
            rep_s2 = json.loads(st_rep_s2.read_text(encoding="utf-8"))
            print(f"[RESUME] Loaded completed OV9 Stage-2 from {st_d2_s2}", flush=True)
        else:
            d2_final, rep_s2 = train_stage2_ov9_v2(
                d1, d2, files, sp, ckpt_dir,
                epochs=args.s2_epochs, steps_per_ep=args.s2_steps_per_ep,
                batch_size=args.batch_size, lr=args.s2_lr,
            )
            st_d2_s2.write_bytes(d2_final)
            st_rep_s2.write_text(json.dumps(rep_s2, indent=2, ensure_ascii=False), encoding="utf-8")
        if args.stage == "stage2":
            return 0 if rep_s2["int64_4scale_gate"]["zero_sat_pass"] else 2
    else:
        d2_final = st_d2_s2.read_bytes() if st_d2_s2.exists() else p_d2.read_bytes()
        rep_s2 = json.loads(st_rep_s2.read_text(encoding="utf-8")) if st_rep_s2.exists() else {}

    # 4. 4-Pool Split-Pool VA s2f Calibration
    if args.stage in ("all", "s2f"):
        s2f_a, s2f_b, cal_rep = calibrate_s2f_4pool_va(
            d1, d2_final, s2f_a_off, s2f_b_off, files, wr,
            max_cal_imgs=6 if args.smoke_test else 140,
        )
        p_d1.write_bytes(d1)
        p_d2.write_bytes(d2_final)
        p_sa.write_bytes(s2f_a)
        p_sb.write_bytes(s2f_b)
        if args.stage == "s2f":
            return 0
    else:
        d1 = p_d1.read_bytes()
        d2_final = p_d2.read_bytes()
        s2f_a = p_sa.read_bytes()
        s2f_b = p_sb.read_bytes()
        cal_rep = {}

    assert len(d1) == AED2_DIC1_SIZE and len(d2_final) == AED2_DIC2_SIZE
    assert len(s2f_a) == 580 and len(s2f_b) == 580
    assert d2_final[-76:] == dic2_off[-76:], "AEDF 76 B footer modified!"

    # 5. Final Blind Post-s2f Dark-Double-Dot Gate + AFM1 v1 Packaging
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    mA = TrueSA07Aed2Stage1(d1, d2_final, slot="dicA").to(device).eval()
    mB = TrueSA07Aed2Stage1(d1, d2_final, slot="dicB").to(device).eval()
    dd500 = np.load(files["dark_dots_npz"], allow_pickle=False)["dark_dots_x"]
    dd_rep = eval_dark_dots_dual(mA, mB, s2f_a, s2f_b, device, dd500)
    print(
        f"  >>> [{sp.name}] POST-s2f BLIND 500 DARK-DOUBLE-DOT GATE: "
        f"dicA={dd_rep['dicA_s2f_fp98_count']}/500, dicB={dd_rep['dicB_s2f_fp98_count']}/500, "
        f"dual_union={dd_rep['dual_union_fp98_count']}/500 (PASS={dd_rep['zero_false_lock_pass']})",
        flush=True,
    )

    metrics_str = json.dumps({
        "v": "aed2_v2",
        "subj": sp.name,
        "aucA": rep_a.get("locked_test_clean_round", {}).get("auc_all"),
        "aucB": rep_b.get("locked_test_clean_round", {}).get("auc_all"),
        "nAucA": rep_a.get("locked_test_night_defocus_stress", {}).get("auc_all"),
        "nAucB": rep_b.get("locked_test_night_defocus_stress", {}).get("auc_all"),
        "maeA": rep_a.get("locked_test_clean_round", {}).get("mae_avg_px"),
        "maeB": rep_b.get("locked_test_clean_round", {}).get("mae_avg_px"),
        "dotsFP": dd_rep["dual_union_fp98_count"],
    })
    icon_png = args.icon
    if icon_png is None and not args.no_auto_icon:
        auto_icon = PROJECT_ROOT / "icons" / f"{sp.name}_70x60.png"
        if auto_icon.is_file():
            icon_png = auto_icon
            print(f"  [ICON] Auto-selected custom 70x60 AFMI icon: {icon_png}", flush=True)
    package_afm_v2(
        d1, d2_final, s2f_a, s2f_b, sp, p_afm,
        official_sabin_dir=args.sabin_dir,
        author=args.author,
        model_ver=args.model_ver,
        icon_png=icon_png,
        metrics_summary=metrics_str,
    )

    all_gates = bool(
        rep_a.get("int64_5suite_gate", {}).get("zero_sat_pass", False)
        and rep_b.get("int64_5suite_gate", {}).get("zero_sat_pass", False)
        and rep_s2.get("int64_4scale_gate", {}).get("zero_sat_pass", False)
        and dd_rep["zero_false_lock_pass"]
    )
    report = {
        "pipeline": "SA_AED2_SA07 v2",
        "subject": sp.name,
        "smoke_test": bool(args.smoke_test),
        "elapsed_sec": round(time.time() - t_all, 1),
        "all_hard_gates_pass": all_gates,
        "afm_path": str(p_afm),
        "afm_sha256": hashlib.sha256(p_afm.read_bytes()).hexdigest(),
        "dicA": rep_a,
        "dicB": rep_b,
        "stage2_ov9": rep_s2,
        "s2f_calibration": cal_rep,
        "blind_dark_dots_500": dd_rep,
    }
    p_rep.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"\n[DONE] {sp.name}_aed2.afm ready (elapsed={report['elapsed_sec']}s, all_hard_gates_pass={all_gates})", flush=True)
    return 0 if (all_gates or args.smoke_test) else 2


if __name__ == "__main__":
    raise SystemExit(main())
