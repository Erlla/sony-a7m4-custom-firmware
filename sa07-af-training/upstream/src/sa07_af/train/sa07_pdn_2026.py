"""Production 2026 RTX 4060 QAT pipeline for Sony A7 IV SA_PDN__SA07 (pdn_dic.bin).

Audited & hardened v2 (addresses every finding from independent adversarial review):
  1. Strict 3-way leak-free split: `train / val / locked_test`:
       - LaPa deduplicated by BOTH file MD5 AND identity/sequence stem prefix across splits
         (0 exact-crop MD5 overlap and 0 prefix overlap across train/val/locked_test).
       - COCO val2017 backgrounds split strictly at the IMAGE FILE level.
       - WIDER_val + COCO GT split at the image path level into train / val_wild / locked_test_wild.
       - Also outputs 3-way `fdn_2026_crops.npz` (`tr_*`, `va_*`, `te_*`) with 0 leakage.
  2. Orthogonal camera-stress evaluation (`apply_orthogonal_camera_stress`: Poisson shot noise,
     optical circular-disk defocus PSF, JPEG compression, radial vignetting) strictly held out
     from training augmentations.
  3. Exact integer right-shift STE (`round` + `trunc` 50/50 during training), weight_decay=0.0 +
     weight-RMS floor regularizer (prevents 5-10x weight collapse & truncation drift),
     all-layer clamp safety penalty (incl. L11/L12 on real + extreme y*128 inputs),
     strong H2/H3 preservation, and H1 quantile operating-point anchoring.
  4. Strict `val`-only `best_state` selection; `locked_test` evaluated ONCE post-export.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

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

from paths import AF_WORK_ROOT as AF_ROOT, DATA_DIR, EXPORT_DIR, REPO_ROOT  # noqa: E402
from sa07.codec import PDN_TENSORS, pack_pdn, unpack_pdn  # noqa: E402
from sa07.stress import (  # noqa: E402
    apply_orthogonal_camera_stress,
    gpu_train_aug_2d,
    ste_int16,
    ste_rshift,
)
from train.sa07_pdn_local import (  # noqa: E402
    BIAS_SHIFTS,
    HEAD_FRACS,
    OUT_SHIFTS,
    RELU_MASK_P0_L3579,
    SCALE_FNS,
    crop_sq_22,
    locate_official_pdn,
)

RAW_DIR = DATA_DIR / "pdn" / "raw"
PROC_DIR = DATA_DIR / "pdn" / "processed"
FDN_PROC_DIR = DATA_DIR / "fdn" / "processed"

PDN_NPZ = PROC_DIR / "pdn_2026_crops.npz"
FDN_NPZ = FDN_PROC_DIR / "fdn_2026_crops.npz"
OLD_RECORDS = PROC_DIR / "pdn_2026_records.json"


# ---------------------------------------------------------------------------
# Hardware-Exact Integer-Shift STE PDN Model
# ---------------------------------------------------------------------------
class IntExactConv2d(nn.Module):
    def __init__(self, in_c, out_c, k, bias_shift, out_shift, stride=1, padding=0, groups=1, relu=True):
        super().__init__()
        self.weight = nn.Parameter(torch.zeros(out_c, in_c // groups, k, k))
        self.bias = nn.Parameter(torch.zeros(out_c))
        self.bias_scale = float(1 << bias_shift)
        self.out_shift = int(out_shift)
        self.stride = stride
        self.padding = padding
        self.groups = groups
        self.relu = bool(relu)

    def forward(self, x: torch.Tensor, rmode: str = "round") -> Tuple[torch.Tensor, torch.Tensor]:
        w = ste_int16(self.weight)
        b = ste_int16(self.bias) * self.bias_scale
        acc = F.conv2d(x, w, b, stride=self.stride, padding=self.padding, groups=self.groups)
        y = ste_rshift(acc, self.out_shift, rmode)
        if self.relu:
            y_act = F.relu(y)
            pen = (F.relu(y_act - 26000.0) / 32767.0).pow(2).mean()
            return torch.clamp(y_act, 0.0, 32767.0), pen
        pen = (F.relu(y.abs() - 26000.0) / 32767.0).pow(2).mean()
        return torch.clamp(y, -32768.0, 32767.0), pen


class IntExactLinear(nn.Module):
    def __init__(self, in_f, out_f, bias_shift, out_shift, head_frac, knee: float = 24500.0):
        super().__init__()
        self.weight = nn.Parameter(torch.zeros(out_f, in_f))
        self.bias = nn.Parameter(torch.zeros(out_f))
        self.bias_scale = float(1 << bias_shift)
        self.out_shift = int(out_shift)
        self.head_scale = float(1 << head_frac)
        self.knee = float(knee)

    def forward(self, x: torch.Tensor, rmode: str = "round") -> Tuple[torch.Tensor, torch.Tensor]:
        w = ste_int16(self.weight)
        b = ste_int16(self.bias) * self.bias_scale
        acc = F.linear(x, w, b)
        y = ste_rshift(acc, self.out_shift, rmode)
        pen = (F.relu(y.abs() - self.knee) / 32767.0).pow(2).mean()
        return torch.clamp(y, -32768.0, 32767.0) / self.head_scale, pen


class IntExactSA07PDN(nn.Module):
    def __init__(self, relu_mask: Sequence[bool] = RELU_MASK_P0_L3579):
        super().__init__()
        assert len(relu_mask) == 10
        m = tuple(bool(v) for v in relu_mask)
        self.relu_mask = m
        self.L0  = IntExactConv2d(1,  6,  3, BIAS_SHIFTS[0], OUT_SHIFTS[0], stride=1, padding=0, groups=1, relu=m[0])
        self.L1  = IntExactConv2d(6,  6,  3, BIAS_SHIFTS[1], OUT_SHIFTS[1], stride=1, padding=1, groups=1, relu=m[1])
        self.L2  = IntExactConv2d(6,  12, 3, BIAS_SHIFTS[2], OUT_SHIFTS[2], stride=2, padding=1, groups=1, relu=m[2])
        self.L3  = IntExactConv2d(12, 24, 3, BIAS_SHIFTS[3], OUT_SHIFTS[3], stride=1, padding=1, groups=6, relu=m[3])
        self.L4  = IntExactConv2d(24, 12, 1, BIAS_SHIFTS[4], OUT_SHIFTS[4], stride=1, padding=0, groups=1, relu=m[4])
        self.L5  = IntExactConv2d(12, 24, 3, BIAS_SHIFTS[5], OUT_SHIFTS[5], stride=1, padding=1, groups=6, relu=m[5])
        self.L6  = IntExactConv2d(24, 12, 1, BIAS_SHIFTS[6], OUT_SHIFTS[6], stride=1, padding=0, groups=1, relu=m[6])
        self.L7  = IntExactConv2d(12, 24, 3, BIAS_SHIFTS[7], OUT_SHIFTS[7], stride=2, padding=1, groups=6, relu=m[7])
        self.L8  = IntExactConv2d(24, 48, 1, BIAS_SHIFTS[8], OUT_SHIFTS[8], stride=1, padding=0, groups=1, relu=m[8])
        self.L9a = IntExactConv2d(48, 48, 5, BIAS_SHIFTS[9], OUT_SHIFTS[9], stride=1, padding=0, groups=6, relu=m[9])
        self.L9b = IntExactConv2d(48, 48, 5, BIAS_SHIFTS[9], OUT_SHIFTS[9], stride=1, padding=0, groups=6, relu=m[9])
        self.L10 = IntExactLinear(96, 1, BIAS_SHIFTS[10], OUT_SHIFTS[10], HEAD_FRACS[0], knee=29500.0)
        self.L11 = IntExactLinear(96, 1, BIAS_SHIFTS[11], OUT_SHIFTS[11], HEAD_FRACS[1], knee=24500.0)
        self.L12 = IntExactLinear(96, 1, BIAS_SHIFTS[12], OUT_SHIFTS[12], HEAD_FRACS[2], knee=24500.0)

    def forward(self, x: torch.Tensor, rmode: str = "round", return_pen: bool = False):
        pen = torch.tensor(0.0, device=x.device)
        for layer in (self.L0, self.L1, self.L2, self.L3, self.L4, self.L5, self.L6, self.L7, self.L8):
            x, p = layer(x, rmode)
            pen = pen + p
        xa, pa = self.L9a(x, rmode)
        xb, pb = self.L9b(x, rmode)
        feat = torch.cat([xa, xb], dim=1).flatten(1)
        h1, p10 = self.L10(feat, rmode)
        h2, p11 = self.L11(feat, rmode)
        h3, p12 = self.L12(feat, rmode)
        pen = pen + pa + pb + p10 + p11 * 2.0 + p12 * 3.0
        out = torch.cat([h1, h2, h3], dim=1)
        if return_pen:
            return out, pen
        return out

    def load_from_pdn_bin(self, raw: bytes) -> None:
        t = unpack_pdn(raw)
        convs = [self.L0, self.L1, self.L2, self.L3, self.L4, self.L5, self.L6, self.L7, self.L8]
        with torch.no_grad():
            for idx, layer in enumerate(convs):
                w_raw, b_raw = t[f"L{idx}_w"], t[f"L{idx}_b"]
                o, ig, kh, kw = layer.weight.shape
                flat = w_raw[:, :3].reshape(-1) if (w_raw.ndim == 2 and w_raw.shape[1] == 4) else w_raw.reshape(-1)
                layer.weight.copy_(torch.from_numpy(flat.astype(np.float32).reshape(o, ig, kh, kw)))
                layer.bias.copy_(torch.from_numpy(b_raw[:o].astype(np.float32)))
            w9 = t["L9_w"][:, :5].reshape(-1).astype(np.float32)
            hw = w9.size // 2
            self.L9a.weight.copy_(torch.from_numpy(w9[:hw].reshape(48, 8, 5, 5)))
            self.L9b.weight.copy_(torch.from_numpy(w9[hw:].reshape(48, 8, 5, 5)))
            b9 = t["L9_b"].astype(np.float32)
            self.L9a.bias.copy_(torch.from_numpy(b9[:48]))
            self.L9b.bias.copy_(torch.from_numpy(b9[48:96]))
            for h_idx, layer in enumerate([self.L10, self.L11, self.L12], start=10):
                layer.weight.copy_(torch.from_numpy(t[f"L{h_idx}_w"].astype(np.float32).reshape(1, 96)))
                layer.bias.copy_(torch.from_numpy(t[f"L{h_idx}_b"][:1].astype(np.float32)))

    def export_to_pdn_bin(self, template_raw: bytes) -> bytes:
        t = unpack_pdn(template_raw)
        convs = [self.L0, self.L1, self.L2, self.L3, self.L4, self.L5, self.L6, self.L7, self.L8]
        for idx, layer in enumerate(convs):
            w_q = np.clip(np.round(layer.weight.detach().cpu().numpy().ravel()), -32768, 32767).astype("<i2")
            b_q = np.clip(np.round(layer.bias.detach().cpu().numpy().ravel()), -32768, 32767).astype("<i2")
            dst_w = t[f"L{idx}_w"]
            if dst_w.ndim == 2 and dst_w.shape[1] == 4:
                buf = np.zeros_like(dst_w)
                buf[:, :3] = w_q.reshape(-1, 3)
                t[f"L{idx}_w"] = buf
            else:
                t[f"L{idx}_w"] = w_q
            buf_b = np.zeros_like(t[f"L{idx}_b"])
            buf_b[: len(b_q)] = b_q
            t[f"L{idx}_b"] = buf_b
        w9_cat = np.concatenate([
            self.L9a.weight.detach().cpu().numpy().ravel(),
            self.L9b.weight.detach().cpu().numpy().ravel(),
        ])
        w9_q = np.clip(np.round(w9_cat), -32768, 32767).astype("<i2")
        buf9 = np.zeros_like(t["L9_w"])
        buf9[:, :5] = w9_q.reshape(-1, 5)
        t["L9_w"] = buf9
        b9_cat = np.concatenate([
            self.L9a.bias.detach().cpu().numpy().ravel(),
            self.L9b.bias.detach().cpu().numpy().ravel(),
        ])
        t["L9_b"] = np.clip(np.round(b9_cat), -32768, 32767).astype("<i2")
        for h_idx, layer in enumerate([self.L10, self.L11, self.L12], start=10):
            t[f"L{h_idx}_w"] = np.clip(np.round(layer.weight.detach().cpu().numpy().ravel()), -32768, 32767).astype("<i2")
            buf_b = np.zeros_like(t[f"L{h_idx}_b"])
            buf_b[0] = np.clip(np.round(layer.bias.detach().cpu().numpy().ravel()[0]), -32768, 32767).astype("<i2")
            t[f"L{h_idx}_b"] = buf_b
        return pack_pdn(t)


# ---------------------------------------------------------------------------
# Leak-Free 3-Way Data Preparation (train / val / locked_test)
# ---------------------------------------------------------------------------
def _file_md5(path: Path) -> str:
    return hashlib.md5(path.read_bytes()).hexdigest()


def _parse_lapa_records(split_name: str, target_split: str, max_count: int | None = None) -> List[dict]:
    base = RAW_DIR / "lapa" / "LaPa" / split_name
    lm_dir = base / "landmarks"
    im_dir = base / "images"
    files = sorted(lm_dir.glob("*.txt"))
    if max_count:
        files = files[:max_count]
    recs: List[dict] = []
    for lf in files:
        im_path = im_dir / (lf.stem + ".jpg")
        if not im_path.exists():
            continue
        lines = lf.read_text(encoding="utf-8").strip().splitlines()
        if len(lines) < 107:
            continue
        pts = np.array([[float(a) for a in s.split()[:2]] for s in lines[1:107]], dtype=np.float32)
        le = pts[105]
        re = pts[104]
        iod = float(np.hypot(le[0] - re[0], le[1] - re[1]))
        if iod < 16.0:
            continue
        nose_root = pts[51]
        nose_tip = pts[54]
        eye_mid_x = 0.5 * (le[0] + re[0])
        yaw_proxy = float((nose_tip[0] - eye_mid_x) / (iod + 1e-5))
        distractors = [
            [float(pts[37, 0]), float(pts[37, 1])],
            [float(pts[46, 0]), float(pts[46, 1])],
            [float(nose_tip[0]), float(nose_tip[1])],
            [float(pts[84, 0]), float(pts[84, 1])],
            [float(pts[90, 0]), float(pts[90, 1])],
            [float(nose_root[0]), float(nose_root[1])],
        ]
        recs.append({
            "source": "lapa",
            "split": target_split,
            "path": str(im_path),
            "prefix": lf.stem.split("_")[0],
            "file_md5": _file_md5(im_path),
            "le": [float(le[0]), float(le[1])],
            "re": [float(re[0]), float(re[1])],
            "nose_root": [float(nose_root[0]), float(nose_root[1])],
            "nose_tip": [float(nose_tip[0]), float(nose_tip[1])],
            "yaw_proxy": yaw_proxy,
            "iod": iod,
            "conf": 0.99,
            "distractors": distractors,
            "is_full_scene": False,
        })
    return recs


def _dedup_lapa_three_way(tr_recs: List[dict], va_recs: List[dict], te_recs: List[dict]) -> Tuple[List[dict], List[dict], List[dict]]:
    """Enforce ZERO file-MD5 overlap AND ZERO identity-prefix overlap across locked_test, val, train.

    Priority: preserve locked_test (deduped internally) -> val (disjoint from test) -> train (disjoint from test & val).
    """
    te_clean: List[dict] = []
    te_md5s, te_prefs = set(), set()
    for r in te_recs:
        if r["file_md5"] in te_md5s:
            continue
        te_md5s.add(r["file_md5"])
        te_prefs.add(r["prefix"])
        te_clean.append(r)

    va_clean: List[dict] = []
    va_md5s, va_prefs = set(), set()
    for r in va_recs:
        if r["file_md5"] in te_md5s or r["file_md5"] in va_md5s or r["prefix"] in te_prefs:
            continue
        va_md5s.add(r["file_md5"])
        va_prefs.add(r["prefix"])
        va_clean.append(r)

    tr_clean: List[dict] = []
    tr_md5s = set()
    blocked_md5 = te_md5s | va_md5s
    blocked_pref = te_prefs | va_prefs
    for r in tr_recs:
        if r["file_md5"] in blocked_md5 or r["file_md5"] in tr_md5s or r["prefix"] in blocked_pref:
            continue
        tr_md5s.add(r["file_md5"])
        tr_clean.append(r)

    # Hard verification assertions
    tr_p = {r["prefix"] for r in tr_clean}
    va_p = {r["prefix"] for r in va_clean}
    te_p = {r["prefix"] for r in te_clean}
    assert len(tr_p & va_p) == 0 and len(tr_p & te_p) == 0 and len(va_p & te_p) == 0, "LaPa prefix leak!"
    assert len(tr_md5s & va_md5s) == 0 and len(tr_md5s & te_md5s) == 0 and len(va_md5s & te_md5s) == 0, "LaPa MD5 leak!"
    return tr_clean, va_clean, te_clean


def _load_cached_wild_records() -> List[dict]:
    """Load verified 8-bit COCO GT + WIDER_val YOLO26x faces and split into train / val_wild / test_wild by image path."""
    assert OLD_RECORDS.exists(), f"Missing cached wild records at {OLD_RECORDS}"
    raw_recs = json.loads(OLD_RECORDS.read_text(encoding="utf-8"))
    out = []
    for r in raw_recs:
        if r["source"] == "wflw":
            continue
        le, re = r["le"], r["re"]
        iod = r["iod"]
        nose_tip = r["distractors"][0] if r.get("distractors") else [0.5 * (le[0] + re[0]), 0.5 * (le[1] + re[1]) + 0.5 * iod]
        nose_root = [0.5 * (le[0] + re[0]), 0.5 * (le[1] + re[1]) + 0.12 * iod]
        yaw_proxy = float((nose_tip[0] - 0.5 * (le[0] + re[0])) / (iod + 1e-5))
        r2 = dict(r)
        r2["nose_root"] = nose_root
        r2["nose_tip"] = nose_tip
        r2["yaw_proxy"] = yaw_proxy
        r2["is_full_scene"] = True
        if r2["split"] == "val_wild":
            # Deterministic 50/50 image-path split into independent val_wild vs locked test_wild
            h = int(hashlib.md5(r2["path"].encode("utf-8")).hexdigest()[:8], 16)
            r2["split"] = "val_wild" if (h % 2 == 0) else "test_wild"
        out.append(r2)
    # Verify zero image path overlap across train / val_wild / test_wild
    p_tr = {r["path"] for r in out if r["split"] == "train"}
    p_va = {r["path"] for r in out if r["split"] == "val_wild"}
    p_te = {r["path"] for r in out if r["split"] == "test_wild"}
    assert len(p_tr & p_va) == 0 and len(p_tr & p_te) == 0 and len(p_va & p_te) == 0, "Wild path leak!"
    return out


def _extract_one_record(args_tuple):
    idx, rec, ratio, fdn_scale = args_tuple
    rng = np.random.default_rng(100000 + idx)
    im = cv2.imread(rec["path"], cv2.IMREAD_GRAYSCALE)
    if im is None or int(im.max()) <= 10:
        return None
    h, w = im.shape
    le, re = rec["le"], rec["re"]
    iod = rec["iod"]
    half = int(round(iod * ratio * 0.5))
    if half < 8:
        return None

    ang = math.degrees(math.atan2(le[1] - re[1], le[0] - re[0]))
    ua = round(ang / 30.0) * 30.0

    c_le = crop_sq_22(im, le[0], le[1], half, ua)
    c_re = crop_sq_22(im, re[0], re[1], half, ua)
    if c_le is None or c_re is None:
        return None
    c_ref = cv2.flip(c_re, 1)

    c_df = None
    dists = list(rec.get("distractors") or [])
    rng.shuffle(dists)
    for dx, dy in dists:
        if np.hypot(dx - le[0], dy - le[1]) > iod * 0.45 and np.hypot(dx - re[0], dy - re[1]) > iod * 0.45:
            c_df = crop_sq_22(im, dx, dy, half, ua)
            if c_df is not None:
                break

    c_sh = None
    for _ in range(5):
        bp = le if rng.random() < 0.5 else re
        th = float(rng.uniform(0, 2 * math.pi))
        d = float(rng.uniform(0.55, 0.85)) * iod
        sx, sy = bp[0] + d * math.cos(th), bp[1] + d * math.sin(th)
        if np.hypot(sx - le[0], sy - le[1]) > iod * 0.50 and np.hypot(sx - re[0], sy - re[1]) > iod * 0.50:
            c_sh = crop_sq_22(im, sx, sy, half, ua)
            if c_sh is not None:
                break

    c_bg = None
    for _ in range(8):
        if w <= 2 * half + 1 or h <= 2 * half + 1:
            break
        rx = int(rng.integers(half, w - half))
        ry = int(rng.integers(half, h - half))
        if np.hypot(rx - le[0], ry - le[1]) > iod * 1.45 and np.hypot(rx - re[0], ry - re[1]) > iod * 1.45:
            c_bg = crop_sq_22(im, rx, ry, half, 0.0)
            if c_bg is not None:
                break

    fdn_item = None
    jx = float(rng.uniform(-0.14, 0.14)) * iod
    jy = float(rng.uniform(-0.14, 0.14)) * iod
    fs = fdn_scale * float(rng.uniform(0.88, 1.12))
    cx = 0.5 * (le[0] + re[0]) + jx
    cy = 0.5 * (le[1] + re[1]) + 0.30 * iod + jy
    fhalf = int(round(iod * fs * 0.5))
    x1, y1, x2, y2 = int(round(cx)) - fhalf, int(round(cy)) - fhalf, int(round(cx)) + fhalf, int(round(cy)) + fhalf
    if fhalf >= 16 and x1 >= 0 and y1 >= 0 and x2 <= w and y2 <= h:
        patch = im[y1:y2, x1:x2]
        f48 = cv2.resize(patch, (48, 48), interpolation=cv2.INTER_AREA)
        f24 = cv2.resize(patch, (24, 24), interpolation=cv2.INTER_AREA)
        sz = float(x2 - x1)
        nt = rec["nose_tip"]
        lms = np.array([
            (re[0] - x1) / sz, (re[1] - y1) / sz,
            (le[0] - x1) / sz, (le[1] - y1) / sz,
            (nt[0] - x1) / sz, (nt[1] - y1) / sz,
            float(rec["yaw_proxy"]),
        ], dtype=np.float32)
        fbg48, fbg24 = None, None
        if rec.get("is_full_scene", False):
            for _ in range(8):
                if w <= 2 * fhalf + 1 or h <= 2 * fhalf + 1:
                    break
                rx = int(rng.integers(fhalf, w - fhalf))
                ry = int(rng.integers(fhalf, h - fhalf))
                if np.hypot(rx - cx, ry - cy) > fhalf * 1.55:
                    bg_p = im[ry - fhalf : ry + fhalf, rx - fhalf : rx + fhalf]
                    fbg48 = cv2.resize(bg_p, (48, 48), interpolation=cv2.INTER_AREA)
                    fbg24 = cv2.resize(bg_p, (24, 24), interpolation=cv2.INTER_AREA)
                    break
        fdn_item = (f24, f48, lms, fbg24, fbg48)

    return (rec["split"], rec["source"], rec["conf"], c_le, c_ref, c_df, c_sh, c_bg, fdn_item)


def _crop_md5(arr: np.ndarray) -> str:
    return hashlib.md5(arr.tobytes()).hexdigest()


def _filter_crops_disjoint(items: List[np.ndarray], blocked_md5s: set, extra_lists: List[list] | None = None) -> Tuple[List[np.ndarray], set]:
    kept = []
    kept_extra = [[] for _ in (extra_lists or [])]
    seen = set()
    for i, c in enumerate(items):
        h = _crop_md5(c)
        if h in blocked_md5s or h in seen:
            continue
        seen.add(h)
        kept.append(c)
        if extra_lists:
            for k, lst in enumerate(extra_lists):
                kept_extra[k].append(lst[i])
    if extra_lists is not None:
        for k in range(len(extra_lists)):
            extra_lists[k][:] = kept_extra[k]
    return kept, seen


def eval_pdn_split(
    model: IntExactSA07PDN,
    device: str,
    npz_data,
    split_prefix: str,  # "va" or "te"
    scale_name: str = "y_x64",
    rmode: str = "round",
) -> dict:
    model.eval()
    fn = SCALE_FNS[scale_name]

    def run_all(arr: np.ndarray, batch_sz: int = 512) -> np.ndarray:
        outs = []
        with torch.no_grad():
            for i in range(0, len(arr), batch_sz):
                xs = np.stack([fn(x) for x in arr[i : i + batch_sz]])[:, None, :, :].astype(np.float32)
                outs.append(model(torch.from_numpy(xs).to(device), rmode=rmode).cpu().numpy())
        return np.concatenate(outs, axis=0)

    def auc_pair(p_arr, n_arr):
        y = np.concatenate([np.ones(len(p_arr)), np.zeros(len(n_arr))])
        return round(float(roc_auc_score(y, np.concatenate([p_arr, n_arr]))), 4)

    lp_pos = run_all(npz_data[f"{split_prefix}_lapa_pos"])
    lp_df  = run_all(npz_data[f"{split_prefix}_lapa_df"])
    lp_sh  = run_all(npz_data[f"{split_prefix}_lapa_sh"])
    lp_bg  = run_all(npz_data[f"{split_prefix}_lapa_bg"])

    wi_pos = run_all(npz_data[f"{split_prefix}_wild_pos"])
    wi_df  = run_all(npz_data[f"{split_prefix}_wild_df"])
    wi_sh  = run_all(npz_data[f"{split_prefix}_wild_sh"])
    wi_bg  = run_all(npz_data[f"{split_prefix}_wild_bg"])

    # Orthogonal physical camera stress (Poisson shot + optical disk PSF + JPEG + vignetting)
    seed_s = 202604 if split_prefix == "va" else 202699
    st_pos_u8 = apply_orthogonal_camera_stress(
        np.concatenate([npz_data[f"{split_prefix}_lapa_pos"][:600], npz_data[f"{split_prefix}_wild_pos"][:400]]),
        seed=seed_s, allow_affine=True,
    )
    st_neg_u8 = apply_orthogonal_camera_stress(
        np.concatenate([npz_data[f"{split_prefix}_lapa_df"][:350], npz_data[f"{split_prefix}_lapa_sh"][:250], npz_data[f"{split_prefix}_wild_bg"][:400]]),
        seed=seed_s + 1, allow_affine=True,
    )
    st_pos = run_all(st_pos_u8)
    st_neg = run_all(st_neg_u8)

    return {
        "split": split_prefix,
        "scale": scale_name,
        "rmode": rmode,
        "lapa_vs_bg": auc_pair(lp_pos[:, 0], lp_bg[:, 0]),
        "lapa_vs_face_distractor": auc_pair(lp_pos[:, 0], lp_df[:, 0]),
        "lapa_vs_shifted_eye": auc_pair(lp_pos[:, 0], lp_sh[:, 0]),
        "lapa_h123_vs_bg": [auc_pair(lp_pos[:, k], lp_bg[:, k]) for k in range(3)],
        "wild_vs_bg": auc_pair(wi_pos[:, 0], wi_bg[:, 0]),
        "wild_vs_hard_neg": auc_pair(wi_pos[:, 0], np.concatenate([wi_df[:, 0], wi_sh[:, 0]])),
        "orthogonal_stress_mixed": auc_pair(st_pos[:, 0], st_neg[:, 0]),
        "logit_stats_lapa_clean": {
            "pos_p25": round(float(np.percentile(lp_pos[:, 0], 25)), 4),
            "pos_median": round(float(np.median(lp_pos[:, 0])), 4),
            "pos_p75": round(float(np.percentile(lp_pos[:, 0], 75)), 4),
            "pos_p90": round(float(np.percentile(lp_pos[:, 0], 90)), 4),
            "bg_median": round(float(np.median(lp_bg[:, 0])), 4),
            "df_median": round(float(np.median(lp_df[:, 0])), 4),
        },
    }


def cmd_prepare(args: argparse.Namespace) -> None:
    from tqdm import tqdm

    PROC_DIR.mkdir(parents=True, exist_ok=True)
    FDN_PROC_DIR.mkdir(parents=True, exist_ok=True)

    print("=== [1/4] Indexing & Deduplicating LaPa (3-way train/val/locked_test) + Wild ===")
    lapa_tr_raw = _parse_lapa_records("train", "train", max_count=args.max_lapa_train)
    lapa_va_raw = _parse_lapa_records("val", "val_lapa", max_count=None)
    lapa_te_raw = _parse_lapa_records("test", "test_lapa", max_count=None)
    lapa_tr, lapa_va, lapa_te = _dedup_lapa_three_way(lapa_tr_raw, lapa_va_raw, lapa_te_raw)
    wild_recs = _load_cached_wild_records()
    all_recs = lapa_tr + lapa_va + lapa_te + wild_recs
    print(f"  LaPa (deduped MD5+prefix): train={len(lapa_tr):,d} (raw {len(lapa_tr_raw):,d}), val={len(lapa_va):,d} (raw {len(lapa_va_raw):,d}), locked_test={len(lapa_te):,d} (raw {len(lapa_te_raw):,d})")
    print(f"  Wild (path-disjoint): train={sum(r['split']=='train' for r in wild_recs):,d}, val_wild={sum(r['split']=='val_wild' for r in wild_recs):,d}, test_wild={sum(r['split']=='test_wild' for r in wild_recs):,d}")

    print("=== [2/4] Multi-threaded 22x22 (PDN) + 48x48/24x24 (FDN) Extraction ===")
    buckets = {
        k: {"pos": [], "conf": [], "df": [], "sh": [], "bg": []}
        for k in ("tr", "va_lapa", "te_lapa", "va_wild", "te_wild")
    }
    fdn_b = {
        k: {"p24": [], "p48": [], "lms": [], "n24": [], "n48": []}
        for k in ("tr", "va", "te")
    }
    sp_map = {
        "train": "tr", "val_lapa": "va_lapa", "test_lapa": "te_lapa",
        "val_wild": "va_wild", "test_wild": "te_wild",
    }
    fdn_sp_map = {
        "train": "tr", "val_lapa": "va", "val_wild": "va",
        "test_lapa": "te", "test_wild": "te",
    }

    tasks = [(i, r, 1.3, 3.0) for i, r in enumerate(all_recs)]
    with ThreadPoolExecutor(max_workers=8) as ex:
        for res in tqdm(ex.map(_extract_one_record, tasks, chunksize=32), total=len(tasks), desc="Extracting crops"):
            if res is None:
                continue
            sp, src, conf, c_le, c_ref, c_df, c_sh, c_bg, fdn_item = res
            bk = buckets[sp_map[sp]]
            bk["pos"].append(c_le)
            bk["pos"].append(c_ref)
            bk["conf"].extend([conf, conf])
            if c_df is not None:
                bk["df"].append(c_df)
            if c_sh is not None:
                bk["sh"].append(c_sh)
            if c_bg is not None:
                bk["bg"].append(c_bg)
            if fdn_item is not None:
                f24, f48, lms, fbg24, fbg48 = fdn_item
                fb = fdn_b[fdn_sp_map[sp]]
                fb["p24"].append(f24)
                fb["p48"].append(f48)
                fb["lms"].append(lms)
                if fbg24 is not None:
                    fb["n24"].append(fbg24)
                    fb["n48"].append(fbg48)

    # Image-level disjoint & 100% PERSON-FREE COCO val2017 scene backgrounds
    # Excludes ALL images in OLD_RECORDS AND ALL COCO images with any annotated person!
    print("=== [3/4] Person-Free Disjoint COCO val2017 Backgrounds & Exact-Crop MD5 Guard ===")
    used_wild_names = {Path(r["path"]).name for r in wild_recs}
    person_img_names = set()
    inst_json = RAW_DIR / "coco_ann" / "annotations" / "instances_val2017.json"
    if inst_json.exists():
        coco_d = json.loads(inst_json.read_text(encoding="utf-8"))
        id2fn = {img["id"]: img["file_name"] for img in coco_d["images"]}
        person_ids = {ann["image_id"] for ann in coco_d["annotations"] if ann["category_id"] == 1}
        person_img_names = {id2fn[iid] for iid in person_ids if iid in id2fn}
    blocked_coco = used_wild_names | person_img_names
    coco_imgs = [p for p in sorted((RAW_DIR / "val2017").glob("*.jpg")) if p.name not in blocked_coco]
    assert len(coco_imgs) >= 2100, f"Too few person-free COCO images: {len(coco_imgs)}"
    assert len({p.name for p in coco_imgs} & used_wild_names) == 0, "COCO background overlaps wild face images!"
    print(f"  Person-free & wild-disjoint COCO val2017 pool: {len(coco_imgs):,d} images (excluded {len(blocked_coco):,d} person/face images)")
    rng = np.random.default_rng(2026)

    def sample_coco_bg(img_paths: List[Path], n_per_img: int = 4) -> Tuple[List[np.ndarray], List[np.ndarray], List[np.ndarray]]:
        p22, f24, f48 = [], [], []
        for p in img_paths:
            im = cv2.imread(str(p), cv2.IMREAD_GRAYSCALE)
            if im is None:
                continue
            h, w = im.shape
            for _ in range(n_per_img):
                half = int(rng.integers(18, min(90, max(19, min(h, w) // 3))))
                if w <= 2 * half + 1 or h <= 2 * half + 1:
                    continue
                rx = int(rng.integers(half, w - half))
                ry = int(rng.integers(half, h - half))
                crop = im[ry - half : ry + half, rx - half : rx + half]
                p22.append(cv2.resize(crop, (22, 22), interpolation=cv2.INTER_AREA))
                f48.append(cv2.resize(crop, (48, 48), interpolation=cv2.INTER_AREA))
                f24.append(cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA))
        return p22, f24, f48

    tr_bg22, tr_f24, tr_f48 = sample_coco_bg(coco_imgs[0:1050], 5)
    va_bg22_l, va_f24, va_f48 = sample_coco_bg(coco_imgs[1050:1400], 4)
    va_bg22_w, _, _ = sample_coco_bg(coco_imgs[1400:1600], 4)
    te_bg22_l, te_f24, te_f48 = sample_coco_bg(coco_imgs[1600:1950], 4)
    te_bg22_w, _, _ = sample_coco_bg(coco_imgs[1950:2150], 4)

    buckets["tr"]["bg"].extend(tr_bg22)
    buckets["va_lapa"]["bg"].extend(va_bg22_l)
    buckets["va_wild"]["bg"].extend(va_bg22_w)
    buckets["te_lapa"]["bg"].extend(te_bg22_l)
    buckets["te_wild"]["bg"].extend(te_bg22_w)
    fdn_b["tr"]["n24"].extend(tr_f24); fdn_b["tr"]["n48"].extend(tr_f48)
    fdn_b["va"]["n24"].extend(va_f24); fdn_b["va"]["n48"].extend(va_f48)
    fdn_b["te"]["n24"].extend(te_f24); fdn_b["te"]["n48"].extend(te_f48)

    # Exact pixel-MD5 cross-split leak removal for PDN (te -> va -> tr)
    for field in ("pos", "df", "sh", "bg"):
        te_h = set()
        for sp_k in ("te_lapa", "te_wild"):
            ex = [buckets[sp_k]["conf"]] if field == "pos" else None
            buckets[sp_k][field], hs = _filter_crops_disjoint(buckets[sp_k][field], te_h, ex)
            te_h |= hs
        va_h = set()
        for sp_k in ("va_lapa", "va_wild"):
            ex = [buckets[sp_k]["conf"]] if field == "pos" else None
            buckets[sp_k][field], hs = _filter_crops_disjoint(buckets[sp_k][field], te_h | va_h, ex)
            va_h |= hs
        ex_tr = [buckets["tr"]["conf"]] if field == "pos" else None
        buckets["tr"][field], tr_h = _filter_crops_disjoint(buckets["tr"][field], te_h | va_h, ex_tr)
        assert len(tr_h & va_h) == 0 and len(tr_h & te_h) == 0 and len(va_h & te_h) == 0, f"PDN {field} crop MD5 leak!"

    # Exact pixel-MD5 cross-split leak removal for FDN (te -> va -> tr)
    for f_im, extra_keys in (("p48", ["p24", "lms"]), ("n48", ["n24"])):
        fdn_b["te"][f_im], h_te = _filter_crops_disjoint(fdn_b["te"][f_im], set(), [fdn_b["te"][k] for k in extra_keys])
        fdn_b["va"][f_im], h_va = _filter_crops_disjoint(fdn_b["va"][f_im], h_te, [fdn_b["va"][k] for k in extra_keys])
        fdn_b["tr"][f_im], h_tr = _filter_crops_disjoint(fdn_b["tr"][f_im], h_te | h_va, [fdn_b["tr"][k] for k in extra_keys])
        assert len(h_tr & h_va) == 0 and len(h_tr & h_te) == 0 and len(h_va & h_te) == 0, f"FDN {f_im} crop MD5 leak!"

    np.savez_compressed(
        PDN_NPZ,
        tr_pos=np.array(buckets["tr"]["pos"], dtype=np.uint8),
        tr_conf=np.array(buckets["tr"]["conf"], dtype=np.float32),
        tr_df=np.array(buckets["tr"]["df"], dtype=np.uint8),
        tr_sh=np.array(buckets["tr"]["sh"], dtype=np.uint8),
        tr_bg=np.array(buckets["tr"]["bg"], dtype=np.uint8),
        va_lapa_pos=np.array(buckets["va_lapa"]["pos"], dtype=np.uint8),
        va_lapa_df=np.array(buckets["va_lapa"]["df"], dtype=np.uint8),
        va_lapa_sh=np.array(buckets["va_lapa"]["sh"], dtype=np.uint8),
        va_lapa_bg=np.array(buckets["va_lapa"]["bg"], dtype=np.uint8),
        va_wild_pos=np.array(buckets["va_wild"]["pos"], dtype=np.uint8),
        va_wild_df=np.array(buckets["va_wild"]["df"], dtype=np.uint8),
        va_wild_sh=np.array(buckets["va_wild"]["sh"], dtype=np.uint8),
        va_wild_bg=np.array(buckets["va_wild"]["bg"], dtype=np.uint8),
        te_lapa_pos=np.array(buckets["te_lapa"]["pos"], dtype=np.uint8),
        te_lapa_df=np.array(buckets["te_lapa"]["df"], dtype=np.uint8),
        te_lapa_sh=np.array(buckets["te_lapa"]["sh"], dtype=np.uint8),
        te_lapa_bg=np.array(buckets["te_lapa"]["bg"], dtype=np.uint8),
        te_wild_pos=np.array(buckets["te_wild"]["pos"], dtype=np.uint8),
        te_wild_df=np.array(buckets["te_wild"]["df"], dtype=np.uint8),
        te_wild_sh=np.array(buckets["te_wild"]["sh"], dtype=np.uint8),
        te_wild_bg=np.array(buckets["te_wild"]["bg"], dtype=np.uint8),
    )
    print(f"Saved leak-free 3-way PDN bank -> {PDN_NPZ} ({PDN_NPZ.stat().st_size/1e6:.1f} MB)")
    for k, bk in buckets.items():
        print(f"  PDN[{k:7s}]: pos={len(bk['pos']):6,d} df={len(bk['df']):6,d} sh={len(bk['sh']):6,d} bg={len(bk['bg']):6,d}")

    np.savez_compressed(
        FDN_NPZ,
        tr_p24=np.array(fdn_b["tr"]["p24"], dtype=np.uint8),
        tr_p48=np.array(fdn_b["tr"]["p48"], dtype=np.uint8),
        tr_lms=np.array(fdn_b["tr"]["lms"], dtype=np.float32),
        tr_n24=np.array(fdn_b["tr"]["n24"], dtype=np.uint8),
        tr_n48=np.array(fdn_b["tr"]["n48"], dtype=np.uint8),
        va_p24=np.array(fdn_b["va"]["p24"], dtype=np.uint8),
        va_p48=np.array(fdn_b["va"]["p48"], dtype=np.uint8),
        va_lms=np.array(fdn_b["va"]["lms"], dtype=np.float32),
        va_n24=np.array(fdn_b["va"]["n24"], dtype=np.uint8),
        va_n48=np.array(fdn_b["va"]["n48"], dtype=np.uint8),
        te_p24=np.array(fdn_b["te"]["p24"], dtype=np.uint8),
        te_p48=np.array(fdn_b["te"]["p48"], dtype=np.uint8),
        te_lms=np.array(fdn_b["te"]["lms"], dtype=np.float32),
        te_n24=np.array(fdn_b["te"]["n24"], dtype=np.uint8),
        te_n48=np.array(fdn_b["te"]["n48"], dtype=np.uint8),
    )
    print(f"Saved leak-free 3-way FDN bank -> {FDN_NPZ} ({FDN_NPZ.stat().st_size/1e6:.1f} MB)")
    for k in ("tr", "va", "te"):
        print(f"  FDN[{k}]: pos={len(fdn_b[k]['p48']):,d} neg={len(fdn_b[k]['n48']):,d}")

    print("\n=== [4/4] Zero-Touch Official pdn_dic.bin Gate Verification (on independent VAL) ===")
    orig_raw = locate_official_pdn().read_bytes()
    device = "cuda" if torch.cuda.is_available() else "cpu"
    net = IntExactSA07PDN(RELU_MASK_P0_L3579).to(device)
    net.load_from_pdn_bin(orig_raw)
    assert net.export_to_pdn_bin(orig_raw) == orig_raw, "PDN 0-byte-diff roundtrip FAILED!"
    npz_data = np.load(PDN_NPZ)
    val_m = eval_pdn_split(net, device, npz_data, "va", "y_x64", "round")
    print(json.dumps(val_m, indent=2))
    assert val_m["lapa_vs_bg"] >= 0.85 and val_m["wild_vs_bg"] >= 0.85, "SAFETY GATE FAILED!"
    print(">>> ZERO-TOUCH OFFICIAL PDN GATE PASSED (>= 0.85 on leak-free VAL)!")


def _make_extreme_batch(device: str) -> torch.Tensor:
    yy, xx = np.mgrid[0:22, 0:22]
    rng = np.random.default_rng(777)
    arr = np.concatenate([
        np.zeros((1, 22, 22), np.uint8),
        np.full((1, 22, 22), 255, np.uint8),
        (((yy + xx) % 2) * 255).astype(np.uint8)[None],
        ((((yy // 2) + (xx // 2)) % 2) * 255).astype(np.uint8)[None],
        ((xx % 2) * 255).astype(np.uint8)[None],
        ((yy % 2) * 255).astype(np.uint8)[None],
        ((xx >= 11) * 255).astype(np.uint8)[None],
        rng.integers(0, 256, size=(16, 22, 22), dtype=np.uint8),
    ], axis=0)
    return torch.from_numpy((arr.astype(np.float32) * 128.0)[:, None]).to(device)


def cmd_train(args: argparse.Namespace) -> None:
    torch.manual_seed(2026)
    np.random.seed(2026)
    assert PDN_NPZ.exists(), f"Missing {PDN_NPZ}; run `prepare` first."
    npz = np.load(PDN_NPZ)
    assert "va_lapa_pos" in npz and "te_wild_pos" in npz, "Old 2-way NPZ detected; re-run `prepare`!"
    device = "cuda" if torch.cuda.is_available() else "cpu"
    tr_pos_t = torch.from_numpy(npz["tr_pos"]).to(device)
    tr_conf_t = torch.from_numpy(npz["tr_conf"]).to(device)
    tr_df_t = torch.from_numpy(npz["tr_df"]).to(device)
    tr_sh_t = torch.from_numpy(npz["tr_sh"]).to(device)
    tr_bg_t = torch.from_numpy(npz["tr_bg"]).to(device)
    print(f"Loaded leak-free 3-way PDN bank on {device}: tr_pos={len(tr_pos_t):,d}, df={len(tr_df_t):,d}, sh={len(tr_sh_t):,d}, bg={len(tr_bg_t):,d}")

    train_scales = torch.tensor((32.0, 48.0, 64.0, 96.0, 128.0), device=device, dtype=torch.float32)

    orig_raw = locate_official_pdn().read_bytes()
    orig_t = unpack_pdn(orig_raw)

    teacher = IntExactSA07PDN(RELU_MASK_P0_L3579).to(device)
    teacher.load_from_pdn_bin(orig_raw)
    teacher.eval()

    model = IntExactSA07PDN(RELU_MASK_P0_L3579).to(device)
    model.load_from_pdn_bin(orig_raw)

    # Hard official zero-touch gate on independent VAL
    base_va = eval_pdn_split(model, device, npz, "va", "y_x64", "round")
    base_va_tr = eval_pdn_split(model, device, npz, "va", "y_x64", "trunc")
    assert base_va["lapa_vs_bg"] >= 0.85 and base_va["wild_vs_bg"] >= 0.85, "Official PDN failed >=0.85 gate!"
    pos_med0 = base_va["logit_stats_lapa_clean"]["pos_median"]
    pos_p75_0 = base_va["logit_stats_lapa_clean"]["pos_p75"]
    pos_p90_0 = base_va["logit_stats_lapa_clean"]["pos_p90"]
    bg_med0  = base_va["logit_stats_lapa_clean"]["bg_median"]
    mid0 = 0.5 * (pos_med0 + bg_med0)
    span0 = max(abs(pos_med0 - bg_med0), 0.5)
    temp = 5.0 / span0
    print(f"Official VAL Baseline (round): {json.dumps(base_va)}")
    print(f"Official VAL Baseline (trunc): H1_med=({base_va_tr['logit_stats_lapa_clean']['pos_median']:+.3f}/{base_va_tr['logit_stats_lapa_clean']['bg_median']:+.3f})")

    orig_w_rms = {
        nm: max(float(p.detach().pow(2).mean().sqrt().item()), 100.0)
        for nm, p in teacher.named_parameters()
        if nm.endswith(".weight") and not nm.startswith(("L10", "L11", "L12"))
    }
    ext_batch = _make_extreme_batch(device)

    def val_comp(m: dict, m_tr: dict) -> float:
        ls = m["logit_stats_lapa_clean"]
        h3_pen = max(0.0, base_va["lapa_h123_vs_bg"][2] - m["lapa_h123_vs_bg"][2]) * 0.5
        drift_pen = abs(ls["pos_median"] - m_tr["logit_stats_lapa_clean"]["pos_median"]) * 0.03
        # Preserve upper tail (p75 & p90) and prevent negative upward drift without punishing positive recall lift!
        tail_pen = (
            max(0.0, (pos_p75_0 - 0.5) - ls["pos_p75"]) * 0.06
            + max(0.0, (pos_p90_0 - 0.9) - ls["pos_p90"]) * 0.08
            + max(0.0, ls["pos_median"] - (pos_med0 + 2.5)) * 0.04
            + max(0.0, ls["bg_median"] - (bg_med0 + 0.5)) * 0.05
        )
        return (
            0.20 * m["lapa_vs_bg"]
            + 0.25 * m["lapa_vs_face_distractor"]
            + 0.15 * m["lapa_vs_shifted_eye"]
            + 0.10 * m["wild_vs_bg"]
            + 0.10 * m["wild_vs_hard_neg"]
            + 0.20 * m["orthogonal_stress_mixed"]
            - h3_pen - drift_pen - tail_pen
        )

    best_sc = val_comp(base_va, base_va_tr)
    best_state = {k: v.cpu().clone() for k, v in model.state_dict().items()}
    print(f"Baseline VAL composite = {best_sc:.4f} (best_state selected STRICTLY on independent VAL!)\n")

    opt = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=0.0)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=args.epochs, eta_min=0.25)

    n_pos = len(tr_pos_t)
    half_b = args.batch_size // 2
    steps_per_ep = max(1, (n_pos * 2) // args.batch_size)

    for ep in range(1, args.epochs + 1):
        model.train()
        lsum = 0.0
        perm = torch.randperm(n_pos, device=device)
        for st in range(steps_per_ep):
            i0 = (st * half_b) % n_pos
            idx_p = perm[i0 : i0 + half_b]
            if len(idx_p) < half_b:
                idx_p = torch.randint(0, n_pos, (half_b,), device=device)
            p_im = tr_pos_t[idx_p]
            p_cf = tr_conf_t[idx_p]

            n_df = int(half_b * 0.42)
            n_sh = int(half_b * 0.23)
            n_bg = half_b - n_df - n_sh
            n_im = torch.cat([
                tr_df_t[torch.randint(0, len(tr_df_t), (n_df,), device=device)],
                tr_sh_t[torch.randint(0, len(tr_sh_t), (n_sh,), device=device)],
                tr_bg_t[torch.randint(0, len(tr_bg_t), (n_bg,), device=device)],
            ], dim=0)
            y_soft = torch.cat([p_cf, torch.zeros(half_b, device=device)])
            sw = torch.cat([
                torch.ones(half_b, device=device),
                torch.full((n_df,), 1.35, device=device),
                torch.full((n_sh,), 1.30, device=device),
                torch.ones(n_bg, device=device),
            ])
            im_all = torch.cat([p_im, n_im], dim=0)[:, None]
            x_u8, is_clean = gpu_train_aug_2d(im_all, p_aug=0.68, allow_affine=True, max_rot_deg=15.0, cutout_size=5)
            sc_rand = train_scales[torch.randint(0, len(train_scales), (len(im_all),), device=device)].view(-1, 1, 1, 1)
            sc = torch.where(is_clean.view(-1, 1, 1, 1) > 0.5, torch.full_like(sc_rand, 64.0), sc_rand)
            x = torch.round(x_u8 * sc)

            rmode = "trunc" if (st % 2 == 1) else "round"
            opt.zero_grad()
            out, clamp_pen = model(x, rmode=rmode, return_pen=True)
            h1 = out[:, 0]
            bce1 = F.binary_cross_entropy_with_logits((h1 - mid0) * temp, y_soft, reduction="none")
            bce2 = F.binary_cross_entropy_with_logits((h1 - 9.0) * 0.42, y_soft, reduction="none")
            loss_main = ((0.55 * bce1 + 0.45 * bce2) * sw).mean()

            with torch.no_grad():
                t_out = teacher(x, rmode=rmode)

            loss_aux = (F.smooth_l1_loss(out[:, 1], t_out[:, 1]) + F.smooth_l1_loss(out[:, 2], t_out[:, 2])) * 0.45
            loss_anc = ((h1 - t_out[:, 0]).pow(2) * is_clean).mean() * 0.02
            c_pos = (is_clean > 0.5) & (y_soft > 0.5)
            c_neg = (is_clean > 0.5) & (y_soft < 0.5)
            if c_pos.sum() >= 4:
                # One-sided floor + generous ceiling (+2.2) so lifting p25 never drags p75/p90 downward!
                loss_anc = loss_anc + F.relu(t_out[c_pos, 0].mean() - h1[c_pos].mean()).pow(2) * 0.08
                loss_anc = loss_anc + F.relu(h1[c_pos].mean() - (t_out[c_pos, 0].mean() + 2.2)).pow(2) * 0.04
            if c_neg.sum() >= 4:
                loss_anc = loss_anc + F.relu(h1[c_neg].mean() - t_out[c_neg, 0].mean()).pow(2) * 0.12

            rms_pen = torch.tensor(0.0, device=device)
            for nm, p in model.named_parameters():
                if nm in orig_w_rms:
                    cur_rms = p.pow(2).mean().sqrt()
                    ratio = cur_rms / orig_w_rms[nm]
                    rms_pen = rms_pen + F.relu(0.75 - ratio).pow(2) + F.relu(ratio - 1.40).pow(2)

            ext_pen = torch.tensor(0.0, device=device)
            if st % 8 == 0:
                _, ext_pen = model(ext_batch, rmode=rmode, return_pen=True)

            loss = loss_main + loss_aux + loss_anc + rms_pen * 0.6 + clamp_pen * 2.0 + ext_pen * 2.5
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 120.0)
            opt.step()
            lsum += float(loss.item())
        sched.step()

        if ep == 1 or ep % 2 == 0 or ep == args.epochs:
            m_va = eval_pdn_split(model, device, npz, "va", "y_x64", "round")
            m_vt = eval_pdn_split(model, device, npz, "va", "y_x64", "trunc")
            sc = val_comp(m_va, m_vt)
            ls = m_va["logit_stats_lapa_clean"]
            d_rt = abs(ls["pos_median"] - m_vt["logit_stats_lapa_clean"]["pos_median"])
            print(
                f"Ep {ep:02d}/{args.epochs} | loss={lsum/steps_per_ep:.4f} | "
                f"VAL LaPa(bg={m_va['lapa_vs_bg']:.4f}, df={m_va['lapa_vs_face_distractor']:.4f}, sh={m_va['lapa_vs_shifted_eye']:.4f}, H3={m_va['lapa_h123_vs_bg'][2]:.4f}) | "
                f"Wild(bg={m_va['wild_vs_bg']:.4f}, hard={m_va['wild_vs_hard_neg']:.4f}) | "
                f"OrthoStress={m_va['orthogonal_stress_mixed']:.4f} | med=({ls['pos_median']:+.2f}/{ls['bg_median']:+.2f}) |dRT|={d_rt:.2f} | comp={sc:.4f}",
                flush=True,
            )
            if sc > best_sc:
                best_sc = sc
                best_state = {k: v.cpu().clone() for k, v in model.state_dict().items()}

    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})

    EXPORT_DIR.mkdir(parents=True, exist_ok=True)
    out_bin = EXPORT_DIR / args.out_name
    blob = model.export_to_pdn_bin(orig_raw)
    assert len(blob) == 72988
    re_t = unpack_pdn(blob)
    assert np.array_equal(re_t["Q_shifts"], orig_t["Q_shifts"])
    assert np.array_equal(re_t["Post_proc"], orig_t["Post_proc"])
    for name, _, _, kind in PDN_TENSORS:
        if kind == "PAD4":
            assert np.all(re_t[name][:, 3] == 0)
        elif kind == "PAD8":
            assert np.all(re_t[name][:, 5:8] == 0)
    out_bin.write_bytes(blob)

    # SINGLE BLIND EVALUATION ON LOCKED TEST SET (NEVER SEEN DURING TRAINING OR MODEL SELECTION!)
    chk = IntExactSA07PDN(RELU_MASK_P0_L3579).to(device)
    chk.load_from_pdn_bin(out_bin.read_bytes())

    base_te = eval_pdn_split(teacher, device, npz, "te", "y_x64", "round")
    exp_te  = eval_pdn_split(chk, device, npz, "te", "y_x64", "round")
    exp_te_tr = eval_pdn_split(chk, device, npz, "te", "y_x64", "trunc")
    exp_va  = eval_pdn_split(chk, device, npz, "va", "y_x64", "round")

    cross_scale = {}
    for sc_nm in ("y_x32", "y_x64", "y_x128", "z_x2048", "z_x4096"):
        mb = eval_pdn_split(teacher, device, npz, "te", sc_nm, "round")
        me = eval_pdn_split(chk, device, npz, "te", sc_nm, "round")
        cross_scale[sc_nm] = {
            "official_lapa_bg": mb["lapa_vs_bg"],
            "qat_lapa_bg": me["lapa_vs_bg"],
            "official_lapa_df": mb["lapa_vs_face_distractor"],
            "qat_lapa_df": me["lapa_vs_face_distractor"],
            "official_ortho_stress": mb["orthogonal_stress_mixed"],
            "qat_ortho_stress": me["orthogonal_stress_mixed"],
        }

    sha = hashlib.sha256(blob).hexdigest()
    diff_bytes = sum(a != b for a, b in zip(orig_raw, blob))
    report = {
        "version": "2026_v3_audited_leakfree",
        "export_path": str(out_bin),
        "size_bytes": len(blob),
        "sha256": sha,
        "official_sha256": hashlib.sha256(orig_raw).hexdigest(),
        "diff_bytes": diff_bytes,
        "invariants": {"q_shifts_exact": True, "post_proc_exact": True, "pad4_pad8_zeros_exact": True},
        "split_protocol": "strict_3way_train_val_locked_test_0_md5_0_prefix_overlap",
        "train_crops": {
            "pos": int(len(tr_pos_t)), "neg_face_distractor": int(len(tr_df_t)),
            "neg_shifted_eye": int(len(tr_sh_t)), "neg_wild_bg": int(len(tr_bg_t)),
        },
        "official_val_y_x64": base_va,
        "exported_val_y_x64": exp_va,
        "official_locked_test_y_x64": base_te,
        "exported_locked_test_y_x64_round": exp_te,
        "exported_locked_test_y_x64_trunc": exp_te_tr,
        "cross_scale_locked_test": cross_scale,
    }
    rep_path = EXPORT_DIR / (out_bin.stem + "_report.json")
    rep_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

    print("\n================ 2026 AUDITED PDN (LOCKED BLIND TEST) ================")
    print(f"File: {out_bin} ({len(blob):,} B, sha256={sha[:16]}, diff={diff_bytes:,}/72,988 B)")
    for k in ("lapa_vs_bg", "lapa_vs_face_distractor", "lapa_vs_shifted_eye", "wild_vs_bg", "wild_vs_hard_neg", "orthogonal_stress_mixed"):
        print(f"  {k:28s}: {base_te[k]:.4f} -> {exp_te[k]:.4f} ({exp_te[k]-base_te[k]:+.4f})")
    print(f"  H123 AUC: {base_te['lapa_h123_vs_bg']} -> {exp_te['lapa_h123_vs_bg']}")
    print(f"  Operating Point (round/trunc): off=({base_te['logit_stats_lapa_clean']['pos_median']:+.3f}/{base_te['logit_stats_lapa_clean']['bg_median']:+.3f}) -> "
          f"round=({exp_te['logit_stats_lapa_clean']['pos_median']:+.3f}/{exp_te['logit_stats_lapa_clean']['bg_median']:+.3f}), "
          f"trunc=({exp_te_tr['logit_stats_lapa_clean']['pos_median']:+.3f}/{exp_te_tr['logit_stats_lapa_clean']['bg_median']:+.3f})")
    print(f"Report: {rep_path}")


def main() -> None:
    p = argparse.ArgumentParser(description="Audited 2026 SA07 PDN QAT Pipeline (Leak-Free 3-Way + Exact Int STE)")
    sub = p.add_subparsers(dest="cmd", required=True)
    p_prep = sub.add_parser("prepare")
    p_prep.add_argument("--max-lapa-train", type=int, default=None)

    p_tr = sub.add_parser("train")
    p_tr.add_argument("--epochs", type=int, default=18)
    p_tr.add_argument("--batch-size", type=int, default=256)
    p_tr.add_argument("--lr", type=float, default=3.0)
    p_tr.add_argument("--out-name", type=str, default="pdn_dic_2026_prod_qat.bin")

    args = p.parse_args()
    if args.cmd == "prepare":
        cmd_prepare(args)
    else:
        cmd_train(args)


if __name__ == "__main__":
    main()
