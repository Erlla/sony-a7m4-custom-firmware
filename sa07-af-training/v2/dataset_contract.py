#!/usr/bin/env python3
"""SA_AED2_SA07 v2 Unified 5-Subject Dataset Contract, Geometry Helpers & Zero-Leakage Validator.

Single source of truth imported by:
  - Dataset builders (`build_vehicles.py`, `build_insect.py`)
  - v2 QAT trainer (`train_aed2_v2.py`)
  - Unified benchmark harness (`eval_aed2_compare.py`)
  - Independent verifier (`verify/`)

Zero heavy dependencies for validation (stdlib + numpy only; optional cv2 for image checks).
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import sys
from typing import Dict, List, Optional, Sequence, Set, Tuple

import numpy as np


SCHEMA_VERSION = 2
VALID_SUBJECTS = ("car", "airplane", "train", "motorcycle", "insect")


@dataclass(frozen=True)
class SubjectSpec:
    name: str
    ar_min: float
    ar_max: float
    dica_primary_max: float
    dica_overlap_max: float
    dicb_primary_min: float
    dicb_overlap_min: float
    overlap_train_prob: float
    view_t0: float
    view_t1: float
    anchor_ar_thresh: float
    anchor_dx_compact: float
    anchor_dx_wide: float
    anchor_eye_dy: float
    anchor_nose_dy: float
    border_pad_max_frac: float
    train_rot_deg: float
    # AFM1 v1 packaging metadata (mirrors af_abi.h & pack_afm.py)
    subject_class: str
    prefer_stock_icon: bool
    badge: str
    default_name: str
    default_desc: str
    name_sc: str
    desc_sc: str
    name_tc: str
    desc_tc: str
    name_ja: str
    desc_ja: str
    # Training lighting/domain regime hints
    regime: str  # "road_night", "sky_twilight", "rail_mixed", "moto_road", "macro_foliage"


SUBJECT_SPECS: Dict[str, SubjectSpec] = {
    "car": SubjectSpec(
        name="car",
        ar_min=0.45,
        ar_max=3.85,
        dica_primary_max=1.68,
        dica_overlap_max=2.25,
        dicb_primary_min=1.32,
        dicb_overlap_min=0.82,
        overlap_train_prob=0.38,
        view_t0=1.45,
        view_t1=1.85,
        anchor_ar_thresh=1.55,
        anchor_dx_compact=0.25,
        anchor_dx_wide=0.24,
        anchor_eye_dy=0.03,
        anchor_nose_dy=-0.06,
        border_pad_max_frac=0.22,
        train_rot_deg=8.0,
        subject_class="car_train",
        prefer_stock_icon=True,
        badge="CAR",
        default_name="Car",
        default_desc="Detects cars and vehicles (AED2 dual-dict).",
        name_sc="汽车",
        desc_sc="检测汽车与车辆目标（AED2 双字典）。",
        name_tc="汽車",
        desc_tc="偵測汽車與車輛目標（AED2 雙字典）。",
        name_ja="車",
        desc_ja="自動車・車両を検出します（AED2）。",
        regime="road_night",
    ),
    "airplane": SubjectSpec(
        name="airplane",
        ar_min=0.40,
        ar_max=5.60,
        dica_primary_max=2.45,
        dica_overlap_max=3.15,
        dicb_primary_min=2.05,
        dicb_overlap_min=1.35,
        overlap_train_prob=0.38,
        view_t0=2.05,
        view_t1=2.75,
        anchor_ar_thresh=2.30,
        anchor_dx_compact=0.24,
        anchor_dx_wide=0.23,
        anchor_eye_dy=0.01,
        anchor_nose_dy=-0.04,
        border_pad_max_frac=0.42,
        train_rot_deg=14.0,
        subject_class="airplane",
        prefer_stock_icon=True,
        badge="AIR",
        default_name="Airplane",
        default_desc="Detects airplanes and aircraft (AED2 dual-dict).",
        name_sc="飞机",
        desc_sc="检测飞机与航空器目标（AED2 双字典）。",
        name_tc="飛機",
        desc_tc="偵測飛機與航空器目標（AED2 雙字典）。",
        name_ja="飛行機",
        desc_ja="飛行機・航空機を検出します（AED2）。",
        regime="sky_twilight",
    ),
    "train": SubjectSpec(
        name="train",
        ar_min=0.45,
        ar_max=5.50,
        dica_primary_max=1.95,
        dica_overlap_max=2.65,
        dicb_primary_min=1.55,
        dicb_overlap_min=1.00,
        overlap_train_prob=0.38,
        view_t0=1.55,
        view_t1=2.20,
        anchor_ar_thresh=1.80,
        anchor_dx_compact=0.25,
        anchor_dx_wide=0.24,
        anchor_eye_dy=0.02,
        anchor_nose_dy=-0.07,
        border_pad_max_frac=0.42,
        train_rot_deg=8.0,
        subject_class="car_train",
        prefer_stock_icon=False,
        badge="TRN",
        default_name="Train",
        default_desc="Detects trains, rail and locomotives (AED2).",
        name_sc="火车",
        desc_sc="检测火车、高铁与轨道列车（AED2 双字典）。",
        name_tc="火車",
        desc_tc="偵測火車、高鐵與軌道列車（AED2 雙字典）。",
        name_ja="電車",
        desc_ja="電車・列車・機関車を検出します（AED2）。",
        regime="rail_mixed",
    ),
    "motorcycle": SubjectSpec(
        name="motorcycle",
        ar_min=0.38,
        ar_max=3.20,
        dica_primary_max=1.35,
        dica_overlap_max=1.80,
        dicb_primary_min=1.05,
        dicb_overlap_min=0.68,
        overlap_train_prob=0.38,
        view_t0=1.05,
        view_t1=1.45,
        anchor_ar_thresh=1.30,
        anchor_dx_compact=0.24,
        anchor_dx_wide=0.25,
        anchor_eye_dy=-0.04,
        anchor_nose_dy=-0.14,
        border_pad_max_frac=0.25,
        train_rot_deg=14.0,
        subject_class="motorsport",
        prefer_stock_icon=False,
        badge="MTO",
        default_name="Motorcycle",
        default_desc="Detects motorcycles and riders (AED2 dual-dict).",
        name_sc="摩托",
        desc_sc="检测摩托车与骑行目标（AED2 双字典）。",
        name_tc="機車",
        desc_tc="偵測機車與騎行目標（AED2 雙字典）。",
        name_ja="バイク",
        desc_ja="バイク・二輪車を検出します（AED2）。",
        regime="moto_road",
    ),
    "insect": SubjectSpec(
        name="insect",
        ar_min=0.32,
        ar_max=4.50,
        dica_primary_max=1.50,
        dica_overlap_max=2.05,
        dicb_primary_min=1.20,
        dicb_overlap_min=0.78,
        overlap_train_prob=0.38,
        view_t0=1.20,
        view_t1=1.65,
        anchor_ar_thresh=1.45,
        anchor_dx_compact=0.24,
        anchor_dx_wide=0.23,
        anchor_eye_dy=0.00,
        anchor_nose_dy=-0.05,
        border_pad_max_frac=0.32,
        train_rot_deg=20.0,
        subject_class="insect",
        prefer_stock_icon=True,
        badge="INS",
        default_name="Insect",
        default_desc="Detects butterflies, bees, dragonflies, beetles (AED2).",
        name_sc="昆虫",
        desc_sc="检测蝴蝶蜻蜓蜜蜂甲虫等昆虫（AED2）。",
        name_tc="昆蟲",
        desc_tc="偵測蝴蝶蜻蜓蜜蜂甲蟲等昆蟲（AED2）。",
        name_ja="昆虫",
        desc_ja="蝶・トンボ・蜂・甲虫を検出（AED2）。",
        regime="macro_foliage",
    ),
}


# ---------------------------------------------------------------------------
# Canonical Viewer-Space Geometry Helpers (Single Source of Truth)
# ---------------------------------------------------------------------------
def get_subject_spec(subject: str) -> SubjectSpec:
    s = subject.strip().lower()
    if s not in SUBJECT_SPECS:
        raise ValueError(f"Unknown subject {subject!r}; expected one of {VALID_SUBJECTS}")
    return SUBJECT_SPECS[s]


def compute_subject_anchors(
    subject: str, bx: float, by: float, bw: float, bh: float
) -> Tuple[Tuple[float, float], Tuple[float, float], Tuple[float, float]]:
    """Compute canonical Viewer-Space 3-anchor geometry matching Sony AED2 OV8 H3/H5:
      - el   = viewer-LEFT  anchor -> H3[0..1], H1 (l_score)
      - er   = viewer-RIGHT anchor -> H3[2..3], H2 (r_score)
      - nose = center       anchor -> H5[0..1]
    Guarantees elx < erx and dist(el, nose) == dist(er, nose) (symmetry = 1.0).
    """
    sp = get_subject_spec(subject)
    ar = bw / max(bh, 1.0)
    cx, cy = bx + 0.5 * bw, by + 0.5 * bh
    dx_f = sp.anchor_dx_compact if ar <= sp.anchor_ar_thresh else sp.anchor_dx_wide
    el = (cx - dx_f * bw, cy + sp.anchor_eye_dy * bh)
    er = (cx + dx_f * bw, cy + sp.anchor_eye_dy * bh)
    nose = (cx, cy + sp.anchor_nose_dy * bh)
    return el, er, nose


def compute_view_bucket(subject: str, ar: float) -> int:
    sp = get_subject_spec(subject)
    if ar <= sp.view_t0:
        return 0
    if ar <= sp.view_t1:
        return 1
    return 2


def accept_for_dic(
    subject: str, ar: float, dic: str, rng: np.random.Generator, is_train: bool
) -> bool:
    """Dual-dictionary AR specialization with ~38% smooth 3/4 transition overlap."""
    sp = get_subject_spec(subject)
    if ar < sp.ar_min or ar > sp.ar_max:
        return False
    if dic == "all":
        return True
    if dic == "dicA":
        if ar <= sp.dica_primary_max:
            return True
        if ar <= sp.dica_overlap_max:
            return (rng.random() < sp.overlap_train_prob) if is_train else True
        return False
    if dic == "dicB":
        if ar >= sp.dicb_primary_min:
            return True
        if ar >= sp.dicb_overlap_min:
            return (rng.random() < sp.overlap_train_prob) if is_train else True
        return False
    raise ValueError(f"Unknown dic: {dic!r} (expected 'dicA', 'dicB', or 'all')")


def make_dark_twin_dot_suite(
    neg_imgs_u8: np.ndarray, seed: int = 20260808, n: int = 500
) -> np.ndarray:
    """Deterministic 500-image Dark-Double-Dot Adversarial Suite (pure numpy).

    Darkens confirmed 0-target backgrounds and injects realistic twin bright light blobs
    (headlight / streetlight / specular dot spacing & slight vertical tilt + ISO noise).
    """
    if len(neg_imgs_u8) == 0:
        raise ValueError("neg_imgs_u8 must be non-empty")
    rng = np.random.default_rng(seed)
    idx_sel = rng.choice(len(neg_imgs_u8), size=n, replace=(len(neg_imgs_u8) < n))
    yy, xx = np.mgrid[0:64, 0:64].astype(np.float32)
    out = np.empty((n, 64, 64), dtype=np.uint8)
    for i, k in enumerate(idx_sel):
        im = neg_imgs_u8[int(k)].astype(np.float32)
        gamma = float(rng.uniform(1.55, 1.90))
        gain = float(rng.uniform(0.22, 0.36))
        f = ((np.clip(im, 0.0, 255.0) / 255.0) ** gamma) * 255.0 * gain
        cx = float(rng.uniform(25.0, 39.0))
        cy = float(rng.uniform(25.0, 41.0))
        dx = float(rng.uniform(7.5, 16.5))
        dy = float(rng.uniform(-2.5, 2.5))
        sig = float(rng.uniform(1.9, 4.3))
        amp1 = float(rng.uniform(110.0, 230.0))
        amp2 = amp1 * float(rng.uniform(0.78, 1.0))
        g1 = amp1 * np.exp(-((xx - (cx - dx)) ** 2 + (yy - (cy - dy)) ** 2) / (2.0 * sig * sig))
        g2 = amp2 * np.exp(-((xx - (cx + dx)) ** 2 + (yy - (cy + dy)) ** 2) / (2.0 * sig * sig))
        f = f + np.maximum(g1, g2) + rng.normal(0.0, float(rng.uniform(4.5, 8.0)), (64, 64)).astype(np.float32)
        out[i] = np.clip(np.round(f), 0, 255).astype(np.uint8)
    return out


# ---------------------------------------------------------------------------
# Path Resolution Helpers
# ---------------------------------------------------------------------------
def default_work_root() -> Path:
    return Path(__file__).resolve().parents[1] / "work"


def resolve_subject_dirs(
    subject: str,
    work_root: Optional[Path] = None,
    dataset_dir: Optional[Path] = None,
    ood_dir: Optional[Path] = None,
) -> Tuple[Path, Path]:
    sp = get_subject_spec(subject)
    wr = work_root or default_work_root()
    if dataset_dir is not None:
        sdir = Path(dataset_dir)
    elif sp.name == "insect":
        sdir = wr / "datasets" / "insect"
    else:
        sdir = wr / "datasets" / "vehicles" / sp.name

    if ood_dir is not None:
        odir = Path(ood_dir)
    elif sp.name == "insect":
        odir = sdir / "ood"
    else:
        odir = wr / "datasets" / "ood_eval" / sp.name
    return sdir, odir


def resolve_manifest_path(raw_path: str, manifest_path: Path, work_root: Optional[Path] = None) -> Path:
    p = Path(raw_path)
    if p.is_absolute():
        return p
    cand1 = (manifest_path.parent / p).resolve()
    if cand1.exists():
        return cand1
    wr = work_root or default_work_root()
    cand2 = (wr / p).resolve()
    if cand2.exists():
        return cand2
    repo_root = Path(__file__).resolve().parents[2]
    cand3 = (repo_root / p).resolve()
    if cand3.exists():
        return cand3
    return cand1


# ---------------------------------------------------------------------------
# Contract Validator
# ---------------------------------------------------------------------------
def _md5_set(arr_u8: np.ndarray) -> Set[bytes]:
    return {hashlib.md5(arr_u8[i].tobytes()).digest() for i in range(len(arr_u8))}


def _validate_stage1_arrays(
    name: str,
    x: np.ndarray,
    y: np.ndarray,
    tag: np.ndarray,
    sp: SubjectSpec,
    dic: str,
    errors: List[str],
    warnings: List[str],
    require_bio: bool = True,
) -> dict:
    if x.dtype != np.uint8 or x.ndim != 3 or x.shape[1:] != (64, 64):
        errors.append(f"{name}: x must be uint8 (N,64,64), got {x.dtype} {x.shape}")
        return {}
    if y.dtype != np.float32 or y.ndim != 2 or y.shape != (len(x), 10):
        errors.append(f"{name}: y must be float32 ({len(x)},10), got {y.dtype} {y.shape}")
        return {}
    if tag.dtype not in (np.int8, np.int16, np.int32) or tag.shape != (len(x),):
        errors.append(f"{name}: tag must be int8 ({len(x)},), got {tag.dtype} {tag.shape}")
        return {}
    if tag.dtype != np.int8:
        warnings.append(f"{name}: tag dtype is {tag.dtype}, preferred int8")
    if not np.all(np.isfinite(y)):
        errors.append(f"{name}: non-finite values in y")
        return {}

    pos_m = y[:, 0] > 0.5
    pk_m = pos_m & (y[:, 1] > 0.5)
    n_pos = int(pos_m.sum())
    n_neg = int((~pos_m).sum())
    if n_pos == 0:
        errors.append(f"{name}: zero positive samples")
        return {}
    if n_neg == 0:
        errors.append(f"{name}: zero negative samples")
        return {}

    # Polarity & coordinate bounds checks on 100% of positives
    coords = y[pos_m, 2:8]
    elx, ely, erx, ery, nx, ny = [coords[:, k] for k in range(6)]
    c_min, c_max = float(coords.min()), float(coords.max())
    if c_min < 0.04 or c_max > 0.96:
        errors.append(f"{name}: positive anchor coords out of [0.04, 0.96]: [{c_min:.4f}, {c_max:.4f}]")

    lr_ok = float(np.mean(elx < erx))
    lr_gap_min = float(np.min(erx - elx))
    mean_elx, mean_erx = float(elx.mean()), float(erx.mean())
    if lr_ok < 1.0:
        errors.append(f"{name}: POLARITY VIOLATION elx < erx failed on {(1.0 - lr_ok)*100:.3f}% positives!")
    if lr_gap_min < 0.025:
        errors.append(f"{name}: min(erx - elx)={lr_gap_min:.4f} < 0.025")
    if not (mean_elx < 0.46 and mean_erx > 0.54):
        errors.append(f"{name}: unexpected mean(elx)={mean_elx:.3f}, mean(erx)={mean_erx:.3f}")

    dl = np.hypot(elx - nx, ely - ny)
    dr = np.hypot(erx - nx, ery - ny)
    sym = np.minimum(dl, dr) / np.maximum(np.maximum(dl, dr), 1e-6)
    sym_mean, sym_min = float(sym.mean()), float(sym.min())
    if sym_mean < 0.92:
        errors.append(f"{name}: mean symmetry ratio {sym_mean:.4f} < 0.92")
    if sym_min < 0.78:
        errors.append(f"{name}: min symmetry ratio {sym_min:.4f} < 0.78")

    # AR specialization check
    ars = y[pos_m, 8]
    if dic == "dicA":
        ar_oob = float(np.mean((ars < sp.ar_min - 1e-3) | (ars > sp.dica_overlap_max + 1e-3)))
        overlap_frac = float(np.mean((ars > sp.dica_primary_max) & (ars <= sp.dica_overlap_max)))
    else:
        ar_oob = float(np.mean((ars < sp.dicb_overlap_min - 1e-3) | (ars > sp.ar_max + 1e-3)))
        overlap_frac = float(np.mean((ars >= sp.dicb_overlap_min) & (ars < sp.dicb_primary_min)))
    if ar_oob > 0.005:
        errors.append(f"{name}: {ar_oob*100:.2f}% positives outside {dic} AR range!")

    # Elementwise tag/label alignment (Phase 2 Gate hardening)
    if not np.array_equal(tag == 0, pos_m):
        mism = int(np.sum((tag == 0) != pos_m))
        errors.append(f"{name}: elementwise mismatch between (tag==0) and (y[:,0]>0.5): {mism} rows")
    neg_m = ~pos_m
    if np.any(y[neg_m, 1] != 0.0):
        errors.append(f"{name}: negative rows must have is_peak (y[:,1]) == 0.0")
    if np.any(y[neg_m, 9] != -1.0):
        errors.append(f"{name}: negative rows must have view_id (y[:,9]) == -1.0")

    # Tag check
    unique_tags, counts = np.unique(tag, return_counts=True)
    tag_counts = {int(k): int(v) for k, v in zip(unique_tags, counts)}
    if 5 in tag_counts:
        errors.append(f"{name}: tag=5 is reserved for online mined hard negatives; do not emit in static NPZ")
    if require_bio and tag_counts.get(4, 0) == 0:
        errors.append(f"{name}: missing cross-class bio washout negatives (tag=4)")

    return {
        "n_total": int(len(x)),
        "n_pos": n_pos,
        "n_peak": int(pk_m.sum()),
        "n_neg": n_neg,
        "lr_order_ok": round(lr_ok, 6),
        "mean_elx": round(mean_elx, 4),
        "mean_erx": round(mean_erx, 4),
        "sym_mean": round(sym_mean, 4),
        "sym_min": round(sym_min, 4),
        "ar_q10_50_90": [round(float(v), 3) for v in np.percentile(ars, [10, 50, 90])],
        "overlap_frac": round(overlap_frac, 4),
        "tag_counts": tag_counts,
    }


def _validate_stage2_arrays(
    name: str,
    x: np.ndarray,
    y: np.ndarray,
    tag: np.ndarray,
    errors: List[str],
) -> dict:
    if x.dtype != np.uint8 or x.ndim != 3 or x.shape[1:] != (24, 24):
        errors.append(f"{name}: Stage-2 x must be uint8 (N,24,24), got {x.dtype} {x.shape}")
        return {}
    if y.dtype != np.float32 or y.ndim != 2 or y.shape != (len(x), 3):
        errors.append(f"{name}: Stage-2 y must be float32 ({len(x)},3), got {y.dtype} {y.shape}")
        return {}
    if tag.shape != (len(x),):
        errors.append(f"{name}: Stage-2 tag shape mismatch {tag.shape}")
        return {}
    if not np.all(np.isfinite(y)):
        errors.append(f"{name}: non-finite values in Stage-2 y")
        return {}
    pos_m = y[:, 0] > 0.5
    n_pos = int(pos_m.sum())
    if n_pos == 0 or n_pos == len(x):
        errors.append(f"{name}: Stage-2 needs both positives and negatives (pos={n_pos}, tot={len(x)})")
        return {}
    if not np.array_equal(tag == 0, pos_m):
        mism = int(np.sum((tag == 0) != pos_m))
        errors.append(f"{name}: Stage-2 elementwise mismatch between (tag==0) and (y[:,0]>0.5): {mism} rows")
    if np.any(y[~pos_m, 1:3] != 0.0):
        errors.append(f"{name}: Stage-2 negative rows must have dx/dy (y[:,1:3]) == 0.0")
    max_jit = float(np.max(np.abs(y[pos_m, 1:3])))
    if max_jit > 0.35:
        errors.append(f"{name}: Stage-2 dx/dy offset out of expected [-0.35, 0.35]: max={max_jit:.3f}")
    u, c = np.unique(tag, return_counts=True)
    return {
        "n_total": int(len(x)),
        "n_pos": n_pos,
        "n_neg": int(len(x) - n_pos),
        "max_abs_offset": round(max_jit, 4),
        "tag_counts": {int(k): int(v) for k, v in zip(u, c)},
    }


def validate_subject_dataset(
    subject: str,
    dataset_dir: Optional[Path] = None,
    ood_dir: Optional[Path] = None,
    work_root: Optional[Path] = None,
    check_ff_files: bool = True,
    require_ood: bool = True,
) -> dict:
    """Run full v2 contract validation on a prepared subject dataset (incl. cross-dic & cross-stage leakage)."""
    sp = get_subject_spec(subject)
    sdir, odir = resolve_subject_dirs(subject, work_root=work_root, dataset_dir=dataset_dir, ood_dir=ood_dir)
    wr = work_root or default_work_root()

    errors: List[str] = []
    warnings: List[str] = []
    report: Dict[str, object] = {
        "schema_version": SCHEMA_VERSION,
        "subject": sp.name,
        "dataset_dir": str(sdir),
        "ood_dir": str(odir),
        "passed": False,
        "errors": errors,
        "warnings": warnings,
        "stats": {},
    }

    manifest_p = sdir / "dataset_manifest.json"
    if manifest_p.exists():
        m = json.loads(manifest_p.read_text(encoding="utf-8"))
        dica_p = resolve_manifest_path(m["dica_npz"], manifest_p, wr)
        dicb_p = resolve_manifest_path(m["dicb_npz"], manifest_p, wr)
        s2_p = resolve_manifest_path(m["s2_npz"], manifest_p, wr)
        dd_p = resolve_manifest_path(m["dark_dots_npz"], manifest_p, wr)
        ood_p = resolve_manifest_path(m["ood_npz"], manifest_p, wr) if m.get("ood_npz") else (odir / f"aed2_{sp.name}_ood_v2.npz")
        ff_p = resolve_manifest_path(m["fullframe_manifest"], manifest_p, wr)
    else:
        warnings.append(f"dataset_manifest.json missing at {manifest_p}; falling back to default filenames")
        proc = sdir / "processed"
        dica_p = proc / f"aed2_{sp.name}_dica_v2.npz"
        dicb_p = proc / f"aed2_{sp.name}_dicb_v2.npz"
        s2_p = proc / f"aed2_{sp.name}_s2_v2.npz"
        dd_p = proc / f"aed2_{sp.name}_dark_dots_500.npz"
        ood_p = odir / f"aed2_{sp.name}_ood_v2.npz"
        ff_p = proc / "fullframe_manifest.json"

    stats: Dict[str, object] = {}

    # Global cross-dic / cross-stage leakage trackers!
    global_s1_md5: Dict[str, Set[bytes]] = {"tr": set(), "va": set(), "te": set(), "ood": set()}
    global_ids: Dict[str, Set[str]] = {"tr": set(), "va": set(), "te": set(), "ood": set()}
    global_pos_ids: Set[str] = set()

    # 1. Load External OOD NPZ first (MANDATORY when require_ood=True!)
    ood_md5_a: Set[bytes] = set()
    ood_md5_b: Set[bytes] = set()
    ood_md5_s2: Set[bytes] = set()
    if ood_p.exists():
        oz = np.load(ood_p, allow_pickle=False)
        for dic_k, target_set in (("dica", ood_md5_a), ("dicb", ood_md5_b)):
            if f"{dic_k}_x" in oz and f"{dic_k}_y" in oz and f"{dic_k}_tag" in oz:
                dic_name = "dicA" if dic_k == "dica" else "dicB"
                stats[f"ood_{dic_k}"] = _validate_stage1_arrays(
                    f"ood.{dic_k}", oz[f"{dic_k}_x"], oz[f"{dic_k}_y"], oz[f"{dic_k}_tag"],
                    sp, dic_name, errors, warnings, require_bio=False,
                )
                md5s = _md5_set(oz[f"{dic_k}_x"])
                target_set.update(md5s)
                global_s1_md5["ood"].update(md5s)
                if f"{dic_k}_img_id" in oz:
                    ids_arr = [str(v) for v in oz[f"{dic_k}_img_id"].tolist()]
                    global_ids["ood"].update(ids_arr)
                    for idx_i, is_p in enumerate(oz[f"{dic_k}_y"][:, 0] > 0.5):
                        if is_p:
                            global_pos_ids.add(ids_arr[idx_i])
            else:
                errors.append(f"OOD NPZ missing {dic_k}_x/y/tag keys: {ood_p}")
        if "s2_x" in oz and "s2_y" in oz and "s2_tag" in oz:
            stats["ood_s2"] = _validate_stage2_arrays("ood.s2", oz["s2_x"], oz["s2_y"], oz["s2_tag"], errors)
            ood_md5_s2.update(_md5_set(oz["s2_x"]))
            if "s2_img_id" in oz:
                global_ids["ood"].update(str(v) for v in oz["s2_img_id"].tolist())
    else:
        msg = f"External OOD NPZ not found at {ood_p}"
        if require_ood:
            errors.append(msg)
        else:
            warnings.append(msg)

    # 2. Validate dicA & dicB Stage-1 NPZs + cross-split & cross-dic MD5 & img_id zero leakage
    for dic_label, npz_p, ood_md5 in (("dicA", dica_p, ood_md5_a), ("dicB", dicb_p, ood_md5_b)):
        if not npz_p.exists():
            errors.append(f"Missing {dic_label} NPZ: {npz_p}")
            continue
        z = np.load(npz_p, allow_pickle=False)
        split_md5: Dict[str, Set[bytes]] = {}
        split_ids: Dict[str, Set[str]] = {}
        dic_stats: Dict[str, object] = {}
        for split in ("tr", "va", "te"):
            for suffix in ("x", "y", "tag"):
                if f"{split}_{suffix}" not in z:
                    errors.append(f"{dic_label}: missing key {split}_{suffix}")
            if f"{split}_x" not in z or f"{split}_y" not in z or f"{split}_tag" not in z:
                continue
            dic_stats[split] = _validate_stage1_arrays(
                f"{dic_label}.{split}", z[f"{split}_x"], z[f"{split}_y"], z[f"{split}_tag"],
                sp, dic_label, errors, warnings, require_bio=True,
            )
            md5s = _md5_set(z[f"{split}_x"])
            split_md5[split] = md5s
            global_s1_md5[split].update(md5s)
            if f"{split}_img_id" in z:
                ids_list = [str(v) for v in z[f"{split}_img_id"].tolist()]
                split_ids[split] = set(ids_list)
                global_ids[split].update(split_ids[split])
                for idx_i, is_p in enumerate(z[f"{split}_y"][:, 0] > 0.5):
                    if is_p:
                        global_pos_ids.add(ids_list[idx_i])
        overlaps = {}
        for a, b in (("tr", "va"), ("tr", "te"), ("va", "te")):
            if a in split_md5 and b in split_md5:
                ov = len(split_md5[a] & split_md5[b])
                overlaps[f"{a}_{b}"] = ov
                if ov > 0:
                    errors.append(f"{dic_label}: MD5 LEAK between {a} and {b}: {ov} identical crops!")
        if ood_md5:
            for a in ("tr", "va", "te"):
                if a in split_md5:
                    ov = len(split_md5[a] & ood_md5)
                    overlaps[f"{a}_ood"] = ov
                    if ov > 0:
                        errors.append(f"{dic_label}: MD5 LEAK between {a} and OOD: {ov} identical crops!")
        id_overlaps = {}
        for a, b in (("tr", "va"), ("tr", "te"), ("va", "te")):
            if a in split_ids and b in split_ids:
                ov = len(split_ids[a] & split_ids[b])
                id_overlaps[f"{a}_{b}"] = ov
                if ov > 0:
                    errors.append(f"{dic_label}: IMAGE_ID LEAK between {a} and {b}: {ov} overlapping IDs!")
        if global_ids["ood"]:
            for a in ("tr", "va", "te"):
                if a in split_ids:
                    ov = len(split_ids[a] & global_ids["ood"])
                    id_overlaps[f"{a}_ood"] = ov
                    if ov > 0:
                        errors.append(f"{dic_label}: IMAGE_ID LEAK between {a} and OOD: {ov} overlapping IDs!")
        dic_stats["md5_overlaps"] = overlaps
        dic_stats["img_id_overlaps"] = id_overlaps
        stats[dic_label] = dic_stats

    # 3. Validate Stage-2 OV9 NPZ
    if not s2_p.exists():
        errors.append(f"Missing Stage-2 NPZ: {s2_p}")
    else:
        z2 = np.load(s2_p, allow_pickle=False)
        s2_md5: Dict[str, Set[bytes]] = {}
        s2_stats: Dict[str, object] = {}
        for split in ("tr", "va", "te"):
            if f"{split}_x" in z2 and f"{split}_y" in z2 and f"{split}_tag" in z2:
                s2_stats[split] = _validate_stage2_arrays(
                    f"s2.{split}", z2[f"{split}_x"], z2[f"{split}_y"], z2[f"{split}_tag"], errors
                )
                s2_md5[split] = _md5_set(z2[f"{split}_x"])
                if f"{split}_img_id" in z2:
                    global_ids[split].update(str(v) for v in z2[f"{split}_img_id"].tolist())
            else:
                errors.append(f"Stage-2 NPZ missing {split}_x/y/tag")
        s2_ov = {}
        for a, b in (("tr", "va"), ("tr", "te"), ("va", "te")):
            if a in s2_md5 and b in s2_md5:
                ov = len(s2_md5[a] & s2_md5[b])
                s2_ov[f"{a}_{b}"] = ov
                if ov > 0:
                    errors.append(f"Stage-2: MD5 LEAK between {a} and {b}: {ov} identical patches!")
        if ood_md5_s2:
            for a in ("tr", "va", "te"):
                if a in s2_md5:
                    ov = len(s2_md5[a] & ood_md5_s2)
                    s2_ov[f"{a}_ood"] = ov
                    if ov > 0:
                        errors.append(f"Stage-2: MD5 LEAK between {a} and OOD: {ov} identical patches!")
        s2_stats["md5_overlaps"] = s2_ov
        stats["stage2"] = s2_stats

    # 4. Validate 500 dark-double-dot adversarial suite
    if not dd_p.exists():
        errors.append(f"Missing 500 dark-double-dot NPZ: {dd_p}")
    else:
        zd = np.load(dd_p, allow_pickle=False)
        if "dark_dots_x" not in zd:
            errors.append(f"dark_dots NPZ missing 'dark_dots_x': {dd_p}")
        else:
            dd = zd["dark_dots_x"]
            if dd.dtype != np.uint8 or dd.shape != (500, 64, 64):
                errors.append(f"dark_dots_x must be uint8 (500,64,64), got {dd.dtype} {dd.shape}")
            else:
                stats["dark_dots_500"] = {
                    "shape": list(dd.shape),
                    "mean_luma": round(float(dd.mean()), 2),
                    "max_luma": int(dd.max()),
                    "has_adv_domain": "adv_domain_x" in zd,
                    "adv_domain_n": int(len(zd["adv_domain_x"])) if "adv_domain_x" in zd else 0,
                }

    # 5. Validate fullframe_manifest.json + global cross-stage ID disjointness
    if not ff_p.exists():
        errors.append(f"Missing fullframe_manifest.json: {ff_p}")
    else:
        ff = json.loads(ff_p.read_text(encoding="utf-8"))
        req_lists = ("tr_pure_neg", "va_cal_neg_gen", "te_ff_pos", "te_ff_neg_gen")
        opt_lists = ("va_cal_neg_domain", "te_ff_neg_domain", "ood_ff_pos", "ood_ff_neg")
        ff_counts = {}
        id_sets: Dict[str, Set[str]] = {}
        for k in req_lists + opt_lists:
            entries = ff.get(k, [])
            if k in req_lists and not entries:
                errors.append(f"fullframe_manifest.json: required list '{k}' is empty or missing")
            ff_counts[k] = len(entries)
            ids_k = set()
            missing_files = 0
            for idx_e, ent in enumerate(entries):
                eid = str(ent.get("id", f"idx_{idx_e}"))
                ids_k.add(eid)
                if k.endswith("_pos"):
                    bbs = ent.get("bboxes", [])
                    if not bbs:
                        errors.append(f"fullframe_manifest.{k}[{idx_e}] ({eid}) has empty bboxes")
                    global_pos_ids.add(eid)
                if check_ff_files and idx_e < 100:
                    rp = resolve_manifest_path(ent["path"], ff_p, wr)
                    if not rp.exists():
                        missing_files += 1
            if missing_files > 0:
                errors.append(f"fullframe_manifest.{k}: {missing_files} sampled image paths do not exist on disk")
            id_sets[k] = ids_k

        # Fold fullframe IDs into global split sets for cross-stage leakage checks
        global_ids["tr"].update(id_sets.get("tr_pure_neg", set()))
        global_ids["va"].update(id_sets.get("va_cal_neg_gen", set()) | id_sets.get("va_cal_neg_domain", set()))
        global_ids["te"].update(id_sets.get("te_ff_pos", set()) | id_sets.get("te_ff_neg_gen", set()) | id_sets.get("te_ff_neg_domain", set()))
        global_ids["ood"].update(id_sets.get("ood_ff_pos", set()) | id_sets.get("ood_ff_neg", set()))

        # Strict disjointness: tr_pure_neg MUST NOT overlap with ANY positive image or va/te/ood!
        pn_pos_ov = len(id_sets["tr_pure_neg"] & global_pos_ids)
        if pn_pos_ov > 0:
            errors.append(f"CONTAMINATION: tr_pure_neg overlaps positive image IDs by {pn_pos_ov}!")
        for other in ("va_cal_neg_gen", "va_cal_neg_domain", "te_ff_pos", "te_ff_neg_gen", "te_ff_neg_domain", "ood_ff_pos", "ood_ff_neg"):
            ov = len(id_sets["tr_pure_neg"] & id_sets.get(other, set()))
            if ov > 0:
                errors.append(f"fullframe_manifest: tr_pure_neg overlaps {other} by {ov} image IDs!")
        for va_k in ("va_cal_neg_gen", "va_cal_neg_domain"):
            for te_k in ("te_ff_pos", "te_ff_neg_gen", "te_ff_neg_domain", "ood_ff_pos", "ood_ff_neg"):
                ov = len(id_sets.get(va_k, set()) & id_sets.get(te_k, set()))
                if ov > 0:
                    errors.append(f"fullframe_manifest: {va_k} overlaps {te_k} by {ov} image IDs!")
        stats["fullframe_counts"] = ff_counts

    # 6. Global cross-dic & cross-stage MD5 + image_id zero-leakage gate!
    cross_s1_md5 = {}
    cross_ids = {}
    for a, b in (("tr", "va"), ("tr", "te"), ("tr", "ood"), ("va", "te"), ("va", "ood"), ("te", "ood")):
        ov_m = len(global_s1_md5[a] & global_s1_md5[b])
        cross_s1_md5[f"{a}_{b}"] = ov_m
        if ov_m > 0:
            errors.append(f"CROSS-DIC MD5 LEAK between {a} and {b}: {ov_m} identical Stage-1 crops!")
        ov_i = len(global_ids[a] & global_ids[b])
        cross_ids[f"{a}_{b}"] = ov_i
        if ov_i > 0:
            errors.append(f"CROSS-STAGE IMAGE_ID LEAK between {a} and {b}: {ov_i} overlapping image IDs!")
    stats["global_cross_dic_md5_overlaps"] = cross_s1_md5
    stats["global_cross_stage_img_id_overlaps"] = cross_ids

    report["stats"] = stats
    report["passed"] = len(errors) == 0
    return report


def main() -> int:
    ap = argparse.ArgumentParser(description="Validate SA_AED2_SA07 v2 subject dataset contract")
    ap.add_argument("--subject", choices=VALID_SUBJECTS, required=True)
    ap.add_argument("--dataset-dir", type=Path, default=None)
    ap.add_argument("--ood-dir", type=Path, default=None)
    ap.add_argument("--work-root", type=Path, default=None)
    ap.add_argument("--skip-file-check", action="store_true")
    ap.add_argument("--allow-missing-ood", action="store_true")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    rep = validate_subject_dataset(
        args.subject,
        dataset_dir=args.dataset_dir,
        ood_dir=args.ood_dir,
        work_root=args.work_root,
        check_ff_files=not args.skip_file_check,
        require_ood=not args.allow_missing_ood,
    )
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(rep, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    status = "PASS" if rep["passed"] else "FAIL"
    print(f"[{status}] SA_AED2_SA07 v2 dataset contract check for subject={args.subject}")
    if rep["warnings"]:
        for w in rep["warnings"]:
            print(f"  [WARN] {w}")
    if rep["errors"]:
        for e in rep["errors"]:
            print(f"  [ERR]  {e}")
    else:
        print(json.dumps(rep["stats"], indent=2, ensure_ascii=False))
    return 0 if rep["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
