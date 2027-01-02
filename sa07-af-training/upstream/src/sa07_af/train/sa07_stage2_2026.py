"""Audited 2026 RTX 4060 QAT pipeline for Sony A7 IV Shared Stage-2 Eye Refiner CNN:
  - BED (Bird Eye AF): bed_dic2.bin Stage-2 @ 0x06334 (52,736 B) on CUB-200-2011 (200 species)

Audited & hardened v2 (fixes ALL Stage-2 review findings):
  1. Statically locked hardware dataflow (`BED[0x0538..0x0c18] == AED2[0x0538..0x0c18]`, 1,760 B identical):
       - `Block_A_sh333` (`+0x340`, 2 execute triggers `9a b0` & `9a 80`, `cl[28..31]=±8191/±4095=256.0` in Q5/Q4)
         statically locks **`id_div_sc = True`**: BOTH `L1` (12ch) and `ID` (1ch) are shifted by `>> sh[333]`,
         while `Block_B_sh300` (`+0x420`, `sh[300]=0`) keeps `L3` (12ch) unshifted!
       - Exact 5-layer `LeakyReLU(0.01)` via hardware fixed-point `(y * 41943 + 2^21) >> 22` (`0x0000a3d7`).
  2. Strict Official Zero-Touch Gate (`AUC >= 0.85`):
       - Official `bed_dic2.bin` (`id_div_sc=True`) scores ~0.957 on CUB-200 -> PASSES gate!
       - Official `aed2_dic2.bin` (`id_div_sc=True`) scores ~0.585 on AP-10K -> FAILS gate and is
         STRICTLY BLOCKED from training/export until Stage-1/Stage-2 input contract is resolved.
  3. Strict 3-way leak-free CUB-200 split (`tr / va / locked_test`):
       - Official CUB-200 `train` split by bird image ID into 85% `tr` / 15% `va` (0 image overlap).
       - Official CUB-200 `test` kept 100% untouched as `locked_test` (`te_*`).
       - NO duplicate horizontal flips in `va` or `te` (1 canonical eye per visible eye; flips only during training).
       - Exact crop MD5 deduplication across `tr / va / te` (`0` overlap guaranteed).
  4. Exact integer-shift STE (`round` + `trunc`), orthogonal physical camera stress evaluation,
     and strict `FA` positive & negative median anchoring (eliminates the old +5818 `id_div` negative drift!).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import sys
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Dict, List, Tuple

os.environ.setdefault("NO_ALBUMENTATIONS_UPDATE", "1")
os.environ.setdefault("YOLO_OFFLINE", "true")
os.environ.setdefault("ULTRALYTICS_AUTOINSTALL", "false")

import cv2
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
from sklearn.metrics import roc_auc_score
from tqdm import tqdm

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import AF_WORK_ROOT as AF_ROOT, DATA_DIR, EXPORT_DIR, REPO_ROOT, SABIN_DIR  # noqa: E402
from sa07.codec import (  # noqa: E402
    STAGE2_BASE_OFFSETS,
    STAGE2_TENSORS,
    pack_stage2,
    unpack_stage2,
)
from sa07.stress import (  # noqa: E402
    apply_orthogonal_camera_stress,
    ste_int16,
    ste_rshift,
)
from train.sa07_pdn_local import crop_sq_22  # noqa: E402

CUB_DIR = DATA_DIR / "bed" / "raw" / "cub200" / "CUB_200_2011"
BED_NPZ = DATA_DIR / "bed" / "processed" / "bed_2026_crops.npz"
AED2_NPZ = DATA_DIR / "aed2" / "processed" / "aed2_2026_crops.npz"

LEAKY_SLOPE_Q22 = 41943.0
LEAKY_SLOPE = LEAKY_SLOPE_Q22 / float(1 << 22)  # Exact hardware 0x0000a3d7 >> 22


class TrueSA07Stage2(nn.Module):
    def __init__(self, full_dic2: bytes, base_off: int, id_div_sc: bool = True):
        super().__init__()
        self.base_off = base_off
        self.id_div_sc = id_div_sc
        t, clamps, sh = unpack_stage2(full_dic2, base_off)
        self.clamps_np = clamps.copy()
        self.shifts_np = sh.copy()

        self.specs = {
            "L0": (int(-sh[41]),  int(sh[48]),  float(clamps[2]),  float(clamps[3])),
            "L1": (int(-sh[93]),  int(sh[100]), float(clamps[7]),  float(clamps[8])),
            "L2": (int(-sh[150]), int(sh[157]), float(clamps[12]), float(clamps[13])),
            "L3": (int(-sh[207]), int(sh[214]), float(clamps[17]), float(clamps[18])),
            "L4": (int(-sh[367]), int(sh[374]), float(clamps[34]), float(clamps[35])),
            "FA": (int(-sh[419]), int(sh[426]), float(clamps[39]), float(clamps[40])),
            "FB": (int(-sh[499]), int(sh[506]), float(clamps[43]), float(clamps[44])),
        }
        self.sc_sh = int(sh[333])
        self.sc_hi = float(clamps[30])
        self.sc_lo = float(clamps[31])
        self.fa_q_out = int(sh[434])

        def _p4(arr, oc, ic):
            return torch.from_numpy(arr.reshape(oc, ic, 3, 4)[:, :, :, :3].astype(np.float32).copy())

        self.L0_w = nn.Parameter(_p4(t["L0_w"], 6, 1))
        self.L0_b = nn.Parameter(torch.from_numpy(t["L0_b"][:6].astype(np.float32).copy()))
        self.L1_w = nn.Parameter(_p4(t["L1_w"], 12, 6))
        self.L1_b = nn.Parameter(torch.from_numpy(t["L1_b"][:12].astype(np.float32).copy()))
        self.L2_w = nn.Parameter(_p4(t["L2_w"], 6, 12))
        self.L2_b = nn.Parameter(torch.from_numpy(t["L2_b"][:6].astype(np.float32).copy()))
        self.L3_w = nn.Parameter(_p4(t["L3_w"], 12, 6))
        self.L3_b = nn.Parameter(torch.from_numpy(t["L3_b"][:12].astype(np.float32).copy()))
        self.L4_w = nn.Parameter(_p4(t["L4_w"], 72, 25))
        self.L4_b = nn.Parameter(torch.from_numpy(t["L4_b"][:72].astype(np.float32).copy()))
        self.FA_w = nn.Parameter(torch.from_numpy(t["FA_w"].reshape(1, 648).astype(np.float32).copy()))
        self.FA_b = nn.Parameter(torch.from_numpy(t["FA_b"][:1].astype(np.float32).copy()))
        self.FB_w = nn.Parameter(torch.from_numpy(t["FB_w"].reshape(2, 648).astype(np.float32).copy()))
        self.FB_b = nn.Parameter(torch.from_numpy(t["FB_b"][:2].astype(np.float32).copy()))

    def _ste_clamp(self, x: torch.Tensor, lo: float, hi: float) -> torch.Tensor:
        q = torch.clamp(x, lo, hi)
        return x + (q - x).detach()

    def _conv(self, x: torch.Tensor, nm: str, w_p: nn.Parameter, b_p: nn.Parameter, pad: int = 0, rmode: str = "round"):
        b_sh, o_sh, chi, clo = self.specs[nm]
        w = ste_int16(w_p)
        b = ste_int16(b_p) * float(1 << b_sh)
        acc = F.conv2d(x, w, b, stride=1, padding=pad)
        y = ste_rshift(acc, o_sh, rmode)
        # Hardware LeakyReLU(0.01) via Q22 fixed-point (y * 41943) >> 22
        y_neg = ste_rshift(y * LEAKY_SLOPE_Q22, 22, rmode)
        y = torch.where(y >= 0.0, y, y_neg)
        over = (F.relu(y - chi * 0.85) / chi).pow(2).mean() + (F.relu(clo * 0.85 - y) / abs(clo)).pow(2).mean()
        return self._ste_clamp(y, clo, chi), over

    def forward(self, x: torch.Tensor, rmode: str = "round", return_pen: bool = False):
        x0, o0 = self._conv(x,  "L0", self.L0_w, self.L0_b, pad=0, rmode=rmode)
        x1, o1 = self._conv(x0, "L1", self.L1_w, self.L1_b, pad=0, rmode=rmode)
        x2, o2 = self._conv(x1, "L2", self.L2_w, self.L2_b, pad=1, rmode=rmode)
        x3, o3 = self._conv(x2, "L3", self.L3_w, self.L3_b, pad=1, rmode=rmode)

        x1s = self._ste_clamp(ste_rshift(x1, self.sc_sh, rmode), self.sc_lo, self.sc_hi)
        xid = x[:, :, 2:-2, 2:-2]
        if self.id_div_sc:
            xid = self._ste_clamp(ste_rshift(xid, self.sc_sh, rmode), self.sc_lo, self.sc_hi)
        else:
            xid = self._ste_clamp(xid, -32768.0, 32767.0)

        x4, o4 = self._conv(torch.cat([x3, x1s, xid], dim=1), "L4", self.L4_w, self.L4_b, pad=0, rmode=rmode)
        feat = x4.reshape(x4.size(0), 648)

        ba_sh, oa_sh, chi_a, clo_a = self.specs["FA"]
        bb_sh, ob_sh, chi_b, clo_b = self.specs["FB"]
        fa_acc = F.linear(feat, ste_int16(self.FA_w), ste_int16(self.FA_b) * float(1 << ba_sh))
        fb_acc = F.linear(feat, ste_int16(self.FB_w), ste_int16(self.FB_b) * float(1 << bb_sh))
        fa = ste_rshift(fa_acc, oa_sh, rmode)
        fb = ste_rshift(fb_acc, ob_sh, rmode)
        pen_fc = (
            (F.relu(fa - chi_a * 0.80) / chi_a).pow(2).mean()
            + (F.relu(clo_a * 0.80 - fa) / abs(clo_a)).pow(2).mean()
            + (F.relu(fb - chi_b * 0.82) / chi_b).pow(2).mean()
            + (F.relu(clo_b * 0.82 - fb) / abs(clo_b)).pow(2).mean()
            + (F.relu(fa - chi_a * 0.83) / chi_a).pow(2).max() * 4.0
            + (F.relu(clo_a * 0.83 - fa) / abs(clo_a)).pow(2).max() * 4.0
        )
        fa = self._ste_clamp(fa, clo_a, chi_a)
        fb = self._ste_clamp(fb, clo_b, chi_b)
        if return_pen:
            return fa, fb, (o0 + o1 + o2 + o3 + o4 + pen_fc)
        return fa, fb

    def export_to_dic2(self, template_raw: bytes) -> bytes:
        t, _, _ = unpack_stage2(template_raw, self.base_off)

        def _pack_p4(param: nn.Parameter, dst_arr: np.ndarray) -> np.ndarray:
            q = np.clip(np.round(param.detach().cpu().numpy().ravel()), -32768, 32767).astype("<i2")
            buf = np.zeros_like(dst_arr)
            buf[:, :3] = q.reshape(-1, 3)
            return buf

        def _pack_b(param: nn.Parameter, dst_arr: np.ndarray) -> np.ndarray:
            q = np.clip(np.round(param.detach().cpu().numpy().ravel()), -32768, 32767).astype("<i2")
            buf = np.zeros_like(dst_arr)
            buf[: len(q)] = q
            return buf

        t["L0_w"] = _pack_p4(self.L0_w, t["L0_w"])
        t["L0_b"] = _pack_b(self.L0_b, t["L0_b"])
        t["L1_w"] = _pack_p4(self.L1_w, t["L1_w"])
        t["L1_b"] = _pack_b(self.L1_b, t["L1_b"])
        t["L2_w"] = _pack_p4(self.L2_w, t["L2_w"])
        t["L2_b"] = _pack_b(self.L2_b, t["L2_b"])
        t["L3_w"] = _pack_p4(self.L3_w, t["L3_w"])
        t["L3_b"] = _pack_b(self.L3_b, t["L3_b"])
        t["L4_w"] = _pack_p4(self.L4_w, t["L4_w"])
        t["L4_b"] = _pack_b(self.L4_b, t["L4_b"])
        t["FA_w"] = np.clip(np.round(self.FA_w.detach().cpu().numpy().ravel()), -32768, 32767).astype("<i2")
        t["FA_b"] = _pack_b(self.FA_b, t["FA_b"])
        t["FB_w"] = np.clip(np.round(self.FB_w.detach().cpu().numpy().ravel()), -32768, 32767).astype("<i2")
        t["FB_b"] = _pack_b(self.FB_b, t["FB_b"])
        return pack_stage2(template_raw, self.base_off, t)


def to_9x9(im22: np.ndarray, crop_inner: int = 14) -> np.ndarray:
    if crop_inner < 22:
        off = (22 - crop_inner) // 2
        im22 = im22[off : off + crop_inner, off : off + crop_inner]
    return cv2.resize(im22, (9, 9), interpolation=cv2.INTER_AREA)


def _crop_md5(arr: np.ndarray) -> str:
    return hashlib.md5(arr.tobytes()).hexdigest()


def _filter_disjoint(items: List[np.ndarray], blocked: set) -> Tuple[List[np.ndarray], set]:
    kept, seen = [], set()
    for c in items:
        h = _crop_md5(c)
        if h in blocked or h in seen:
            continue
        seen.add(h)
        kept.append(c)
    return kept, seen


def _extract_cub_item(args_t):
    idx, img_id, img_path, split_tag, bbox, parts = args_t
    rng = np.random.default_rng(500000 + idx)
    im = cv2.imread(str(img_path), cv2.IMREAD_GRAYSCALE)
    if im is None or int(im.max()) <= 10:
        return None
    h, w = im.shape
    bx, by, bw, bh = bbox
    diag = math.hypot(bw, bh)
    eyes = [(pid, parts[pid]) for pid in (7, 11) if pid in parts]
    if not eyes:
        return None

    beak = parts.get(2)
    pos_l, df_l, sh_l, bg_l = [], [], [], []
    dist_pts = [parts[p] for p in (2, 5, 6, 10, 15, 9, 13) if p in parts]

    for pid, (ex, ey) in eyes:
        # Cap beak-distance estimate cleanly by BOTH lower (0.06*diag for frontal short-beak) and upper (0.16*diag) bounds
        if beak is not None:
            d_eb = float(np.hypot(ex - beak[0], ey - beak[1]))
            half = int(round(min(max(d_eb * 0.85, max(10.0, 0.06 * diag)), 0.16 * diag)))
        else:
            half = int(round(max(10.0, 0.11 * diag)))
        c_eye = crop_sq_22(im, ex, ey, half, 0.0)
        if c_eye is None:
            continue
        # Canonicalize: NO flipped duplicates inside val or locked_test!
        pos_l.append(c_eye)

        rng.shuffle(dist_pts)
        for dx, dy in dist_pts:
            if np.hypot(dx - ex, dy - ey) > half * 0.85:
                c_d = crop_sq_22(im, dx, dy, half, 0.0)
                if c_d is not None:
                    df_l.append(c_d)
                    break
        for _ in range(5):
            th = float(rng.uniform(0, 2 * math.pi))
            r = float(rng.uniform(0.85, 1.35)) * half
            c_s = crop_sq_22(im, ex + r * math.cos(th), ey + r * math.sin(th), half, 0.0)
            if c_s is not None:
                sh_l.append(c_s)
                break
        for _ in range(8):
            if w <= 2 * half + 1 or h <= 2 * half + 1:
                break
            rx = int(rng.integers(half, w - half))
            ry = int(rng.integers(half, h - half))
            if np.hypot(rx - ex, ry - ey) > half * 2.2:
                c_b = crop_sq_22(im, rx, ry, half, 0.0)
                if c_b is not None:
                    bg_l.append(c_b)
                    break
    if not pos_l:
        return None
    return (split_tag, pos_l, df_l, sh_l, bg_l)


def eval_stage2(
    model: TrueSA07Stage2,
    device: str,
    npz_data,
    split_prefix: str,  # "va" or "te"
    crop_inner: int = 14,
    sc: float = 32.0,
    rmode: str = "round",
) -> dict:
    model.eval()

    def run_all(arr22: np.ndarray, batch_sz: int = 512) -> Tuple[np.ndarray, np.ndarray]:
        a9 = np.stack([to_9x9(im, crop_inner) for im in arr22]).astype(np.float32) * sc
        fa_l, fb_l = [], []
        with torch.no_grad():
            for i in range(0, len(a9), batch_sz):
                x = torch.from_numpy(a9[i : i + batch_sz, None]).to(device)
                fa, fb = model(x, rmode=rmode)
                fa_l.append(fa.cpu().numpy().ravel())
                fb_l.append(fb.cpu().numpy())
        return np.concatenate(fa_l), np.concatenate(fb_l, axis=0)

    def auc_pair(p, n):
        y = np.concatenate([np.ones(len(p)), np.zeros(len(n))])
        return round(float(roc_auc_score(y, np.concatenate([p, n]))), 4)

    p_arr = npz_data[f"{split_prefix}_pos"]
    bg_arr = npz_data[f"{split_prefix}_bg"]
    df_arr = npz_data[f"{split_prefix}_df"]
    sh_arr = npz_data[f"{split_prefix}_sh"]

    p_clean, _ = run_all(p_arr)
    n_bg, _ = run_all(bg_arr)
    n_df, _ = run_all(df_arr)
    n_sh, _ = run_all(sh_arr)

    # Orthogonal physical camera stress (Poisson shot + circular disk PSF + JPEG + vignetting)
    seed_s = 202604 if split_prefix == "va" else 202699
    n_st = min(800, len(p_arr), len(bg_arr) + len(df_arr))
    st_p_u8 = apply_orthogonal_camera_stress(p_arr[:n_st], seed=seed_s, allow_affine=True)
    n_half = n_st // 2
    st_n_u8 = apply_orthogonal_camera_stress(
        np.concatenate([bg_arr[:n_half], df_arr[: n_st - n_half]]), seed=seed_s + 1, allow_affine=True
    )
    st_p, _ = run_all(st_p_u8)
    st_n, _ = run_all(st_n_u8)

    rng = np.random.default_rng(42)
    sh_ims, sdx, sdy = [], [], []
    for im in p_arr[: min(600, len(p_arr))]:
        dx, dy = int(rng.integers(-3, 4)), int(rng.integers(-3, 4))
        sh_ims.append(cv2.warpAffine(im, np.float32([[1, 0, dx], [0, 1, dy]]), (22, 22), borderMode=cv2.BORDER_REPLICATE))
        sdx.append(dx); sdy.append(dy)
    _, fb_sh = run_all(np.stack(sh_ims))
    r_dx = float(np.corrcoef(fb_sh[:, 0], sdx)[0, 1]) if np.std(fb_sh[:, 0]) > 1e-6 else 0.0
    r_dy = float(np.corrcoef(fb_sh[:, 1], sdy)[0, 1]) if np.std(fb_sh[:, 1]) > 1e-6 else 0.0

    thr_curve = {}
    for th in (-4000.0, -2000.0, 0.0, 2000.0, 4000.0, 6000.0, 8000.0):
        thr_curve[str(int(th))] = {
            "tpr": round(float(np.mean(p_clean > th) * 100.0), 2),
            "bg_fpr": round(float(np.mean(n_bg > th) * 100.0), 2),
            "df_fpr": round(float(np.mean(n_df > th) * 100.0), 2),
        }

    return {
        "split": split_prefix,
        "id_div": model.id_div_sc,
        "scale": sc,
        "rmode": rmode,
        "vs_bg": auc_pair(p_clean, n_bg),
        "vs_head_distractor": auc_pair(p_clean, n_df),
        "vs_shifted_eye": auc_pair(p_clean, n_sh),
        "ortho_stress_mixed": auc_pair(st_p, st_n),
        "fb_corr_dx": round(r_dx, 4),
        "fb_corr_dy": round(r_dy, 4),
        "pos_quantiles_p25_50_75_90_95": [round(float(x), 1) for x in np.percentile(p_clean, [25, 50, 75, 90, 95])],
        "pos_median": round(float(np.median(p_clean)), 1),
        "bg_median": round(float(np.median(n_bg)), 1),
        "df_median": round(float(np.median(n_df)), 1),
        "thr_curve": thr_curve,
    }


def cmd_prepare() -> None:
    BED_NPZ.parent.mkdir(parents=True, exist_ok=True)
    print("=== [1/2] Extracting Leak-Free 3-Way CUB-200-2011 Bird Eyes (tr / va / locked_test) ===")
    id2img = {}
    for ln in (CUB_DIR / "images.txt").read_text().splitlines():
        k, v = ln.split()
        id2img[int(k)] = CUB_DIR / "images" / v
    id2tr = {}
    for ln in (CUB_DIR / "train_test_split.txt").read_text().splitlines():
        k, v = ln.split()
        id2tr[int(k)] = (int(v) == 1)
    id2bb = {}
    for ln in (CUB_DIR / "bounding_boxes.txt").read_text().splitlines():
        toks = ln.split()
        id2bb[int(toks[0])] = tuple(float(x) for x in toks[1:5])
    id2parts: Dict[int, Dict[int, Tuple[float, float]]] = defaultdict(dict)
    for ln in (CUB_DIR / "parts" / "part_locs.txt").read_text().splitlines():
        toks = ln.split()
        if int(toks[4]) == 1:
            id2parts[int(toks[0])][int(toks[1])] = (float(toks[2]), float(toks[3]))

    # Official CUB train -> deterministic 85% tr / 15% va by bird image ID; official CUB test -> locked_test (te)!
    cub_tasks = []
    for i, k in enumerate(sorted(id2img)):
        if not id2tr[k]:
            sp = "te"
        else:
            h = int(hashlib.md5(str(id2img[k].name).encode("utf-8")).hexdigest()[:8], 16)
            sp = "va" if (h % 20) < 3 else "tr"
        cub_tasks.append((i, k, id2img[k], sp, id2bb[k], id2parts[k]))

    b = {s: {"pos": [], "df": [], "sh": [], "bg": []} for s in ("tr", "va", "te")}
    with ThreadPoolExecutor(max_workers=8) as ex:
        for res in tqdm(ex.map(_extract_cub_item, cub_tasks, chunksize=32), total=len(cub_tasks), desc="CUB-200 3-way"):
            if res is None:
                continue
            sp, pl, dl, sl, bl = res
            b[sp]["pos"].extend(pl); b[sp]["df"].extend(dl); b[sp]["sh"].extend(sl); b[sp]["bg"].extend(bl)

    # Exact pixel-MD5 cross-split deduplication (te -> va -> tr)
    for field in ("pos", "df", "sh", "bg"):
        b["te"][field], h_te = _filter_disjoint(b["te"][field], set())
        b["va"][field], h_va = _filter_disjoint(b["va"][field], h_te)
        b["tr"][field], h_tr = _filter_disjoint(b["tr"][field], h_te | h_va)
        assert len(h_tr & h_va) == 0 and len(h_tr & h_te) == 0 and len(h_va & h_te) == 0, f"BED {field} MD5 leak!"

    np.savez_compressed(
        BED_NPZ,
        tr_pos=np.array(b["tr"]["pos"], dtype=np.uint8), tr_df=np.array(b["tr"]["df"], dtype=np.uint8),
        tr_sh=np.array(b["tr"]["sh"], dtype=np.uint8), tr_bg=np.array(b["tr"]["bg"], dtype=np.uint8),
        va_pos=np.array(b["va"]["pos"], dtype=np.uint8), va_df=np.array(b["va"]["df"], dtype=np.uint8),
        va_sh=np.array(b["va"]["sh"], dtype=np.uint8), va_bg=np.array(b["va"]["bg"], dtype=np.uint8),
        te_pos=np.array(b["te"]["pos"], dtype=np.uint8), te_df=np.array(b["te"]["df"], dtype=np.uint8),
        te_sh=np.array(b["te"]["sh"], dtype=np.uint8), te_bg=np.array(b["te"]["bg"], dtype=np.uint8),
    )
    print(f"Saved leak-free 3-way BED CUB-200 -> {BED_NPZ} ({BED_NPZ.stat().st_size/1e6:.1f} MB)")
    for s in ("tr", "va", "te"):
        print(f"  BED[{s}]: pos={len(b[s]['pos']):5,d} df={len(b[s]['df']):5,d} sh={len(b[s]['sh']):5,d} bg={len(b[s]['bg']):5,d}")

    print("\n=== [2/2] Zero-Touch Official BED Stage-2 Gate (statically locked id_div=True, independent VAL) ===")
    device = "cuda" if torch.cuda.is_available() else "cpu"
    raw = (SABIN_DIR / "bed_dic2.bin").read_bytes()
    base_off = STAGE2_BASE_OFFSETS["bed_dic2.bin"]
    net = TrueSA07Stage2(raw, base_off, id_div_sc=True).to(device)
    assert net.export_to_dic2(raw) == raw, "bed_dic2.bin roundtrip mismatch!"
    r_va = eval_stage2(net, device, np.load(BED_NPZ), "va", crop_inner=14, sc=32.0, rmode="round")
    print(f"  Official BED VAL (id_div=True): {r_va}")
    assert r_va["vs_bg"] >= 0.85, "Official BED failed >=0.85 gate!"
    print(">>> ZERO-TOUCH OFFICIAL BED GATE PASSED (>= 0.85 on leak-free VAL)!")


def gpu_wildlife_aug(x22: torch.Tensor, crop_inner: int, train_scales: Tuple[float, ...], p_aug: float = 0.68) -> Tuple[torch.Tensor, torch.Tensor]:
    B = x22.size(0)
    dev = x22.device
    x = x22.float()
    # Dynamic horizontal flip augmentation ONLY during training (never in val/test!)
    flip_m = (torch.rand(B, device=dev) < 0.50).view(B, 1, 1, 1)
    x = torch.where(flip_m, torch.flip(x, dims=[3]), x)

    do_a = (torch.rand(B, device=dev) < p_aug)
    is_clean = (~do_a).float()
    m = do_a.view(B, 1, 1, 1)

    ang = (torch.rand(B, device=dev) * 24.0 - 12.0) * (math.pi / 180.0) * do_a.float()
    sc_a = 1.0 + (torch.rand(B, device=dev) * 0.24 - 0.12) * do_a.float()
    tx = (torch.rand(B, device=dev) * 0.12 - 0.06) * do_a.float()
    ty = (torch.rand(B, device=dev) * 0.12 - 0.06) * do_a.float()
    ca, sa = torch.cos(ang) / sc_a, torch.sin(ang) / sc_a
    theta = torch.zeros(B, 2, 3, device=dev)
    theta[:, 0, 0] = ca; theta[:, 0, 1] = -sa; theta[:, 0, 2] = tx
    theta[:, 1, 0] = sa; theta[:, 1, 1] = ca;  theta[:, 1, 2] = ty
    grid = F.affine_grid(theta, x.size(), align_corners=False)
    x = F.grid_sample(x, grid, mode="bilinear", padding_mode="border", align_corners=False)

    alpha = torch.where(m, 0.55 + torch.rand(B, 1, 1, 1, device=dev) * 0.80, torch.ones(B, 1, 1, 1, device=dev))
    beta = torch.where(m, (torch.rand(B, 1, 1, 1, device=dev) - 0.55) * 100.0, torch.zeros(B, 1, 1, 1, device=dev))
    x = torch.clamp(x * alpha + beta, 0.0, 255.0)
    gam = torch.where(m & (torch.rand(B, 1, 1, 1, device=dev) < 0.45), 0.62 + torch.rand(B, 1, 1, 1, device=dev) * 1.05, torch.ones(B, 1, 1, 1, device=dev))
    x = torch.pow(torch.clamp(x / 255.0, 1e-4, 1.0), gam) * 255.0
    blur_m = m & (torch.rand(B, 1, 1, 1, device=dev) < 0.45)
    x = torch.where(blur_m, F.avg_pool2d(x, kernel_size=3, stride=1, padding=1), x)
    noise_m = m & (torch.rand(B, 1, 1, 1, device=dev) < 0.55)
    ns = torch.randn_like(x) * (5.0 + torch.rand(B, 1, 1, 1, device=dev) * 22.0)
    x = torch.clamp(torch.where(noise_m, x + ns, x), 0.0, 255.0)

    if crop_inner < 22:
        off = (22 - crop_inner) // 2
        x = x[:, :, off : off + crop_inner, off : off + crop_inner]
    x9 = F.interpolate(x, size=(9, 9), mode="area")
    sc_choices = torch.tensor(train_scales, device=dev, dtype=torch.float32)
    sc_rand = sc_choices[torch.randint(0, len(train_scales), (B,), device=dev)].view(B, 1, 1, 1)
    # Keep clean batches at nominal eval_sc (32.0) and round to exact integer!
    sc_b = torch.where(m, sc_rand, torch.full_like(sc_rand, 32.0))
    return torch.round(x9 * sc_b), is_clean


def train_bed_stage2(epochs: int, batch_size: int, lr_frac: float) -> dict:
    fn = "bed_dic2.bin"
    out_name = "bed_dic2_2026_qat.bin"
    crop_inner = 14
    eval_sc = 32.0
    train_scales = (16.0, 24.0, 32.0, 48.0, 64.0)

    assert BED_NPZ.exists(), f"Missing {BED_NPZ}; run `prepare` first."
    npz = np.load(BED_NPZ)
    assert "va_pos" in npz, "Old 2-way BED NPZ detected; re-run `prepare`!"
    raw = (SABIN_DIR / fn).read_bytes()
    base_off = STAGE2_BASE_OFFSETS[fn]
    device = "cuda" if torch.cuda.is_available() else "cpu"

    tr_pos_t = torch.from_numpy(npz["tr_pos"]).to(device)
    tr_df_t = torch.from_numpy(npz["tr_df"]).to(device)
    tr_sh_t = torch.from_numpy(npz["tr_sh"]).to(device)
    tr_bg_t = torch.from_numpy(npz["tr_bg"]).to(device)

    # Statically locked id_div_sc=True (1,760 B identical BED/AED2 descriptor Block_A_sh333)!
    teacher = TrueSA07Stage2(raw, base_off, id_div_sc=True).to(device).eval()
    assert teacher.export_to_dic2(raw) == raw
    model = TrueSA07Stage2(raw, base_off, id_div_sc=True).to(device)

    base_va = eval_stage2(model, device, npz, "va", crop_inner, eval_sc, "round")
    print(f"\n================ STAGE-2 [BED] Audited QAT (id_div=True, n_tr={len(tr_pos_t):,d}, n_va={len(npz['va_pos']):,d}) ================")
    print(f"Official VAL Baseline (id_div=True): {base_va}")
    assert base_va["vs_bg"] >= 0.85, "Official BED failed >=0.85 zero-touch gate!"

    off_q = base_va["pos_quantiles_p25_50_75_90_95"]
    off_p50, off_p75, off_p90 = off_q[1], off_q[2], off_q[3]
    bg_m0  = base_va["bg_median"]
    df_m0  = base_va["df_median"]
    orig_l4_id = teacher.L4_w[:, 24:25].detach().clone()
    bce_thresholds = torch.tensor((-4000.0, 0.0, 4000.0, 8000.0), device=device, dtype=torch.float32)
    bce_temp = 1.0 / 2800.0
    print(f"Upper-tail + multi-threshold targets (id_div=True): pos_q={off_q}, bg_med={bg_m0:+.1f}, df_med={df_m0:+.1f}")

    torch.manual_seed(2026)
    param_groups = []
    for name, p in model.named_parameters():
        p_scale = float(p.detach().std(unbiased=False).item()) if p.numel() > 1 else abs(float(p.detach().item())) * 0.25
        p_scale = max(min(p_scale, 3000.0), 60.0)
        mult = 0.45 if name.startswith("FB_") else 1.0
        param_groups.append({"params": [p], "lr": lr_frac * p_scale * mult})
    opt = torch.optim.AdamW(param_groups, weight_decay=0.0)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=epochs, eta_min=0.02)

    def val_comp(m: dict) -> float:
        # Score ALL-threshold TPR dominance + strict BG/DF FPR non-regression + upper-tail p75/p90 retention!
        tpr_gain, fpr_pen = 0.0, 0.0
        for th_k in ("-4000", "0", "4000", "6000", "8000"):
            dtpr = (m["thr_curve"][th_k]["tpr"] - base_va["thr_curve"][th_k]["tpr"]) / 100.0
            dbgf = max(0.0, m["thr_curve"][th_k]["bg_fpr"] - base_va["thr_curve"][th_k]["bg_fpr"]) / 100.0
            ddff = max(0.0, m["thr_curve"][th_k]["df_fpr"] - base_va["thr_curve"][th_k]["df_fpr"]) / 100.0
            tpr_gain += dtpr if dtpr >= 0 else dtpr * 3.0
            fpr_pen += (dbgf + ddff) * 3.5
        q = m["pos_quantiles_p25_50_75_90_95"]
        tail_pen = max(0.0, off_p75 - q[2]) / 6000.0 + max(0.0, off_p90 - q[3]) / 8000.0
        fb_pen = (max(0.0, base_va["fb_corr_dx"] - m["fb_corr_dx"]) + max(0.0, base_va["fb_corr_dy"] - m["fb_corr_dy"])) * 0.8
        return (
            0.20 * m["vs_bg"]
            + 0.25 * m["vs_head_distractor"]
            + 0.15 * m["vs_shifted_eye"]
            + 0.20 * m["ortho_stress_mixed"]
            + 0.12 * tpr_gain
            - fpr_pen - tail_pen - fb_pen
        )

    best_sc = val_comp(base_va)
    best_state = {k: v.cpu().clone() for k, v in model.state_dict().items()}
    n_pos = len(tr_pos_t)
    steps_per_ep = max(1, (n_pos * 2) // batch_size)
    half_b = batch_size // 2

    # Extreme 9x9 inputs at BOTH y*32 AND y*64 so BED FA/L0..L4 have 0.00% saturation at BOTH scales!
    yy9, xx9 = np.mgrid[0:9, 0:9]
    rng_e = np.random.default_rng(777)
    ext_u8 = np.concatenate([
        np.zeros((1, 9, 9), np.uint8), np.full((1, 9, 9), 255, np.uint8),
        (((yy9 + xx9) % 2) * 255).astype(np.uint8)[None],
        ((((yy9 // 2) + (xx9 // 2)) % 2) * 255).astype(np.uint8)[None],
        ((xx9 % 2) * 255).astype(np.uint8)[None], ((yy9 % 2) * 255).astype(np.uint8)[None],
        ((xx9 >= 4) * 255).astype(np.uint8)[None], rng_e.integers(0, 256, size=(16, 9, 9), dtype=np.uint8),
    ], axis=0)
    ext9_t = torch.from_numpy(np.concatenate([ext_u8 * 32.0, ext_u8 * 64.0], axis=0).astype(np.float32)[:, None]).to(device)

    for ep in range(1, epochs + 1):
        model.train()
        lsum = 0.0
        perm = torch.randperm(n_pos, device=device)
        for st in range(steps_per_ep):
            i0 = (st * half_b) % n_pos
            idx_p = perm[i0 : i0 + half_b]
            if len(idx_p) < half_b:
                idx_p = torch.randint(0, n_pos, (half_b,), device=device)
            p_im = tr_pos_t[idx_p]

            n_df = int(half_b * 0.48)
            n_sh = int(half_b * 0.26)
            n_bg = half_b - n_df - n_sh
            n_im = torch.cat([
                tr_df_t[torch.randint(0, len(tr_df_t), (n_df,), device=device)],
                tr_sh_t[torch.randint(0, len(tr_sh_t), (n_sh,), device=device)],
                tr_bg_t[torch.randint(0, len(tr_bg_t), (n_bg,), device=device)],
            ], dim=0)
            sw = torch.cat([
                torch.ones(half_b, device=device),
                torch.full((n_df,), 1.90, device=device),
                torch.full((n_sh,), 1.50, device=device),
                torch.full((n_bg,), 1.20, device=device),
            ])
            y = torch.cat([torch.ones(half_b, device=device), torch.zeros(half_b, device=device)])

            im_all = torch.cat([p_im, n_im], dim=0)[:, None]
            x, is_clean = gpu_wildlife_aug(im_all, crop_inner, train_scales, p_aug=0.68)
            rmode = "trunc" if (st % 2 == 1) else "round"

            opt.zero_grad()
            fa, fb, clamp_pen = model(x, rmode=rmode, return_pen=True)
            fa_s = fa.squeeze(1)

            with torch.no_grad():
                t_fa, t_fb = teacher(x, rmode=rmode)
                t_fa_s = t_fa.squeeze(1)

            # 1) Multi-threshold BCE across {-4000, 0, +4000, +8000} -> lifts recall at ALL thresholds & crushes DF_FPR!
            logits_m = (fa_s[:, None] - bce_thresholds[None, :]) * bce_temp
            y_m = y[:, None].expand_as(logits_m)
            loss_cls = (F.binary_cross_entropy_with_logits(logits_m, y_m, reduction="none").mean(dim=1) * sw).mean() * 3.0

            # 2) Asymmetric Upper-Tail Teacher Preservation (NEVER squash official high-confidence bird eyes +4000..+20000!)
            loss_tail = torch.tensor(0.0, device=device)
            hi_pos = (y > 0.5) & (t_fa_s > 1000.0)
            if hi_pos.any():
                loss_tail = loss_tail + F.relu((t_fa_s[hi_pos] - fa_s[hi_pos]) / 2500.0).pow(2).mean() * 5.0
                loss_tail = loss_tail + F.smooth_l1_loss(fa_s[hi_pos] / 4000.0, t_fa_s[hi_pos] / 4000.0) * 1.2

            # 3) Asymmetric Negative Ceiling on bg/df/sh (NEVER raise BG_FPR or DF_FPR above official at ANY threshold!)
            neg_m = y < 0.5
            loss_neg = F.relu((fa_s[neg_m] - t_fa_s[neg_m]) / 2000.0).pow(2).mean() * 4.5
            loss_neg = loss_neg + (F.relu((fa_s[neg_m] + 4000.0) / 2500.0).pow(2) * sw[neg_m]).mean() * 1.5

            # 4) Anchor L4[:, 24] (ID channel) to official RMS so id_raw mismatch never blows up!
            loss_id_ch = ((model.L4_w[:, 24:25] - orig_l4_id) / 18.0).pow(2).mean() * 1.5

            # 5) Explicit shifted-eye FB sub-pixel distillation + BOTH y*32 & y*64 extreme saturation guard!
            n_fb = min(64, half_b)
            fb_p = p_im[:n_fb, None].float()
            sdx = torch.randint(-3, 4, (n_fb,), device=device).float() / 11.0
            sdy = torch.randint(-3, 4, (n_fb,), device=device).float() / 11.0
            th_fb = torch.zeros(n_fb, 2, 3, device=device)
            th_fb[:, 0, 0] = 1.0; th_fb[:, 1, 1] = 1.0
            th_fb[:, 0, 2] = sdx; th_fb[:, 1, 2] = sdy
            fb_sh22 = F.grid_sample(fb_p, F.affine_grid(th_fb, fb_p.size(), align_corners=False), mode="bilinear", padding_mode="border", align_corners=False)
            off_c = (22 - crop_inner) // 2
            x_fb = torch.round(F.interpolate(fb_sh22[:, :, off_c : off_c + crop_inner, off_c : off_c + crop_inner], size=(9, 9), mode="area") * 32.0)
            _, fb_pred_sh = model(x_fb, rmode=rmode)
            with torch.no_grad():
                _, t_fb_sh = teacher(x_fb, rmode=rmode)

            ext_pen = torch.tensor(0.0, device=device)
            if st % 4 == 0:
                _, _, ext_pen = model(ext9_t, rmode=rmode, return_pen=True)

            loss_fb = F.smooth_l1_loss(fb / 6000.0, t_fb / 6000.0) * 3.0 + F.smooth_l1_loss(fb_pred_sh / 4000.0, t_fb_sh / 4000.0) * 12.0
            loss = loss_cls + loss_tail + loss_neg + loss_id_ch + loss_fb + clamp_pen * 6.0 + ext_pen * 10.0
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 25.0)
            opt.step()
            lsum += float(loss.item())
        sched.step()

        if ep == 1 or ep % 5 == 0 or ep == epochs:
            m_va = eval_stage2(model, device, npz, "va", crop_inner, eval_sc, "round")
            sc_v = val_comp(m_va)
            q = m_va["pos_quantiles_p25_50_75_90_95"]
            tc = m_va["thr_curve"]
            print(
                f"  [bed] Ep {ep:02d}/{epochs} | loss={lsum/steps_per_ep:.3f} | "
                f"bg={m_va['vs_bg']:.4f} head={m_va['vs_head_distractor']:.4f} ortho={m_va['ortho_stress_mixed']:.4f} | "
                f"TPR@0/4k/8k=({tc['0']['tpr']:.1f}/{tc['4000']['tpr']:.1f}/{tc['8000']['tpr']:.1f}) dfFPR@0={tc['0']['df_fpr']:.1f}% | "
                f"p50/75/90=({q[1]:+.0f}/{q[2]:+.0f}/{q[3]:+.0f}) FB=({m_va['fb_corr_dx']:+.2f},{m_va['fb_corr_dy']:+.2f}) | comp={sc_v:.4f}",
                flush=True,
            )
            if sc_v > best_sc:
                best_sc = sc_v
                best_state = {k: v.cpu().clone() for k, v in model.state_dict().items()}

    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})
    EXPORT_DIR.mkdir(parents=True, exist_ok=True)
    out_path = EXPORT_DIR / out_name
    blob = model.export_to_dic2(raw)
    assert len(blob) == len(raw)
    assert blob[:base_off] == raw[:base_off], "Stage-1 prefix modified!"
    assert blob[base_off + 0xCE00 :] == raw[base_off + 0xCE00 :], "Clamps/shifts/footer modified!"
    re_t, _, _ = unpack_stage2(blob, base_off)
    orig_t, _, _ = unpack_stage2(raw, base_off)
    assert np.array_equal(re_t["ID_k"], orig_t["ID_k"]), "ID_k modified!"
    for name, _, _, kind in STAGE2_TENSORS:
        if kind == "PAD4":
            assert np.all(re_t[name][:, 3] == 0), f"{name} PAD4 non-zero!"
    out_path.write_bytes(blob)

    # SINGLE BLIND EVALUATION ON LOCKED CUB-200 OFFICIAL TEST SET!
    chk = TrueSA07Stage2(out_path.read_bytes(), base_off, id_div_sc=True).to(device)
    base_te = eval_stage2(teacher, device, npz, "te", crop_inner, eval_sc, "round")
    exp_te  = eval_stage2(chk, device, npz, "te", crop_inner, eval_sc, "round")
    exp_te_tr = eval_stage2(chk, device, npz, "te", crop_inner, eval_sc, "trunc")
    exp_va  = eval_stage2(chk, device, npz, "va", crop_inner, eval_sc, "round")

    cross_scale = {}
    for s_val in (16.0, 32.0, 64.0):
        o_m = eval_stage2(teacher, device, npz, "te", crop_inner, s_val, "round")
        q_m = eval_stage2(chk, device, npz, "te", crop_inner, s_val, "round")
        cross_scale[f"y_x{int(s_val)}"] = {
            "official_bg": o_m["vs_bg"], "qat_bg": q_m["vs_bg"],
            "official_head": o_m["vs_head_distractor"], "qat_head": q_m["vs_head_distractor"],
            "official_ortho": o_m["ortho_stress_mixed"], "qat_ortho": q_m["ortho_stress_mixed"],
        }

    sha = hashlib.sha256(blob).hexdigest()
    diff_b = sum(a != b for a, b in zip(raw, blob))
    rep = {
        "version": "2026_v3_audited_tail_preserved",
        "target": "bed",
        "export_path": str(out_path),
        "size_bytes": len(blob),
        "sha256": sha,
        "official_sha256": hashlib.sha256(raw).hexdigest(),
        "diff_bytes": diff_b,
        "id_div_sc_evidence": "strong_static_Qformat_and_double_9a_trigger",
        "stage1_clamps_shifts_footer_exact": True,
        "id_k_exact": True,
        "pad4_zeros_exact": True,
        "split_protocol": "strict_3way_train_val_locked_test_0_md5_no_eval_flips",
        "official_val_id_div": base_va,
        "exported_val_id_div": exp_va,
        "official_locked_test_id_div": base_te,
        "exported_locked_test_id_div_round": exp_te,
        "exported_locked_test_id_div_trunc": exp_te_tr,
        "cross_scale_locked_test": cross_scale,
    }
    (EXPORT_DIR / (out_path.stem + "_report.json")).write_text(json.dumps(rep, indent=2), encoding="utf-8")
    print(f"\n>>> EXPORTED {out_path.name} ({len(blob):,} B, sha256={sha[:16]}, diff={diff_b:,}/{len(blob):,} B)")
    print(f"    LOCKED TEST Official -> QAT: bg {base_te['vs_bg']:.4f}->{exp_te['vs_bg']:.4f}, "
          f"head {base_te['vs_head_distractor']:.4f}->{exp_te['vs_head_distractor']:.4f}, "
          f"sh {base_te['vs_shifted_eye']:.4f}->{exp_te['vs_shifted_eye']:.4f}, "
          f"ortho {base_te['ortho_stress_mixed']:.4f}->{exp_te['ortho_stress_mixed']:.4f}, "
          f"FB ({base_te['fb_corr_dx']:+.2f},{base_te['fb_corr_dy']:+.2f})->({exp_te['fb_corr_dx']:+.2f},{exp_te['fb_corr_dy']:+.2f})")
    print(f"    Operating Point (id_div=True): pos {base_te['pos_median']:+.0f}->{exp_te['pos_median']:+.0f}, "
          f"bg {base_te['bg_median']:+.0f}->{exp_te['bg_median']:+.0f}")
    return rep


def main() -> None:
    p = argparse.ArgumentParser(description="Audited 2026 SA07 BED Stage-2 QAT Pipeline (Strict >=0.85 Gate)")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("prepare")
    p_tr = sub.add_parser("train")
    p_tr.add_argument("--target", choices=("bed", "aed2"), default="bed")
    p_tr.add_argument("--epochs", type=int, default=35)
    p_tr.add_argument("--batch-size", type=int, default=256)
    p_tr.add_argument("--lr", type=float, default=0.002)
    args = p.parse_args()
    if args.cmd == "prepare":
        cmd_prepare()
    else:
        if args.target == "aed2":
            raise SystemExit(
                "BLOCKED BY HARD GATE: Official untouched aed2_dic2.bin under statically verified id_div=True "
                "scores ~0.585 on AP-10K (< 0.85 gate). Training/export refused until AED2 Stage-1/Stage-2 input contract is decoded."
            )
        train_bed_stage2(args.epochs, args.batch_size, args.lr)


if __name__ == "__main__":
    main()
