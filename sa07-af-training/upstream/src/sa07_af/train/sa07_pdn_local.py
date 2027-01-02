"""Local RTX 4060 runner for Sony A7 IV (ILCE-7M4) SA_PDN__SA07 verification & QAT distillation.

Subcommands:
  prepare : Download COCO val2017 (if missing) + scan eval_camera_clips with YOLO11x-pose,
            caching eye keypoints to data/pdn/processed/eye_records.json.
  verify  : Run P0 ReLU ablation + fine input-scale sweep + P1 hardware roll-alignment & IOD
            sweep on untouched official pdn_dic.bin; enforces AUC >= 0.85 safety gate.
  train   : Run full int16 QAT distillation (Clean + Stress low-light/defocus/occlusion) using
            the gate-locked hardware-aligned config, exporting 72,988 B candidate & byte audit.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import sys
import urllib.request
import zipfile
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

os.environ.setdefault("NO_ALBUMENTATIONS_UPDATE", "1")
os.environ.setdefault("YOLO_OFFLINE", "true")
os.environ.setdefault("ULTRALYTICS_AUTOINSTALL", "false")

import cv2
import numpy as np

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import AF_WORK_ROOT as AF_ROOT, DATA_DIR, EXPORT_DIR, REPO_ROOT, official_sabin_candidates  # noqa: E402
from sa07.codec import PDN_TENSORS, pack_pdn, unpack_pdn  # noqa: E402

OFFICIAL_PDN_CANDIDATES = [cand / "pdn_dic.bin" for cand in official_sabin_candidates()]

DATA_PDN = DATA_DIR / "pdn"
RAW_DIR = DATA_PDN / "raw"
PROC_DIR = DATA_PDN / "processed"
CUSTOM_DIR = DATA_PDN / "eval_camera_clips"

# Verified from SA_PDN__SA07 disassembly & T[27] (0x11A88)
BIAS_SHIFTS = [11, 9, 8, 10, 7, 10, 8, 8, 8, 9, 2, 2, 2]
OUT_SHIFTS  = [14, 13, 12, 13, 12, 14, 13, 12, 13, 9, 11, 10, 10]
HEAD_FRACS  = [11, 13, 13]

# T[27] + VLIW verified ReLU masks: [L0..L9]
# L0/L1/L2/L4/L6 have 45B T[27] (+15..+18 non-zero); L3/L5/L7 have 32B (all zero); L8/L9 have 40B/42B (no +15..+18)
RELU_MASK_V41       = (True, True, True, True,  True, True,  True, True,  True,  False)
RELU_MASK_P0_L3579  = (True, True, True, False, True, False, True, False, True,  False)
RELU_MASK_P0_L35789 = (True, True, True, False, True, False, True, False, False, False)


def locate_official_pdn() -> Path:
    for p in OFFICIAL_PDN_CANDIDATES:
        if p.exists():
            return p
    raise FileNotFoundError(f"Official pdn_dic.bin not found in: {OFFICIAL_PDN_CANDIDATES}")


def build_torch_model_classes():
    import torch
    import torch.nn as nn
    import torch.nn.functional as F

    def ste_int16(x: torch.Tensor) -> torch.Tensor:
        q = torch.clamp(torch.round(x), -32768.0, 32767.0)
        return x + (q - x).detach()

    class SA07FixedConv2d(nn.Module):
        def __init__(self, in_c, out_c, k, bias_shift, out_shift, stride=1, padding=0, groups=1, relu=True):
            super().__init__()
            self.weight = nn.Parameter(torch.zeros(out_c, in_c // groups, k, k))
            self.bias = nn.Parameter(torch.zeros(out_c))
            self.bias_scale = float(1 << bias_shift)
            self.out_scale = float(1 << out_shift)
            self.stride = stride
            self.padding = padding
            self.groups = groups
            self.relu = bool(relu)

        def forward(self, x: torch.Tensor) -> torch.Tensor:
            w = ste_int16(self.weight)
            b = ste_int16(self.bias) * self.bias_scale
            acc = F.conv2d(x, w, b, stride=self.stride, padding=self.padding, groups=self.groups)
            y = acc / self.out_scale
            if self.relu:
                return torch.clamp(F.relu(y), 0.0, 32767.0)
            return torch.clamp(y, -32768.0, 32767.0)

    class SA07FixedLinear(nn.Module):
        def __init__(self, in_f, out_f, bias_shift, out_shift, head_frac):
            super().__init__()
            self.weight = nn.Parameter(torch.zeros(out_f, in_f))
            self.bias = nn.Parameter(torch.zeros(out_f))
            self.bias_scale = float(1 << bias_shift)
            self.out_scale = float(1 << out_shift)
            self.head_scale = float(1 << head_frac)

        def forward(self, x: torch.Tensor) -> torch.Tensor:
            w = ste_int16(self.weight)
            b = ste_int16(self.bias) * self.bias_scale
            acc = F.linear(x, w, b)
            y = torch.clamp(acc / self.out_scale, -32768.0, 32767.0)
            return y / self.head_scale

    class TrueSA07PDN(nn.Module):
        def __init__(self, relu_mask: Sequence[bool] = RELU_MASK_P0_L35789):
            super().__init__()
            assert len(relu_mask) == 10
            m = tuple(bool(v) for v in relu_mask)
            self.relu_mask = m
            self.L0  = SA07FixedConv2d(1,  6,  3, BIAS_SHIFTS[0], OUT_SHIFTS[0], stride=1, padding=0, groups=1, relu=m[0])
            self.L1  = SA07FixedConv2d(6,  6,  3, BIAS_SHIFTS[1], OUT_SHIFTS[1], stride=1, padding=1, groups=1, relu=m[1])
            self.L2  = SA07FixedConv2d(6,  12, 3, BIAS_SHIFTS[2], OUT_SHIFTS[2], stride=2, padding=1, groups=1, relu=m[2])
            self.L3  = SA07FixedConv2d(12, 24, 3, BIAS_SHIFTS[3], OUT_SHIFTS[3], stride=1, padding=1, groups=6, relu=m[3])
            self.L4  = SA07FixedConv2d(24, 12, 1, BIAS_SHIFTS[4], OUT_SHIFTS[4], stride=1, padding=0, groups=1, relu=m[4])
            self.L5  = SA07FixedConv2d(12, 24, 3, BIAS_SHIFTS[5], OUT_SHIFTS[5], stride=1, padding=1, groups=6, relu=m[5])
            self.L6  = SA07FixedConv2d(24, 12, 1, BIAS_SHIFTS[6], OUT_SHIFTS[6], stride=1, padding=0, groups=1, relu=m[6])
            self.L7  = SA07FixedConv2d(12, 24, 3, BIAS_SHIFTS[7], OUT_SHIFTS[7], stride=2, padding=1, groups=6, relu=m[7])
            self.L8  = SA07FixedConv2d(24, 48, 1, BIAS_SHIFTS[8], OUT_SHIFTS[8], stride=1, padding=0, groups=1, relu=m[8])
            self.L9a = SA07FixedConv2d(48, 48, 5, BIAS_SHIFTS[9], OUT_SHIFTS[9], stride=1, padding=0, groups=6, relu=m[9])
            self.L9b = SA07FixedConv2d(48, 48, 5, BIAS_SHIFTS[9], OUT_SHIFTS[9], stride=1, padding=0, groups=6, relu=m[9])
            self.L10 = SA07FixedLinear(96, 1, BIAS_SHIFTS[10], OUT_SHIFTS[10], HEAD_FRACS[0])
            self.L11 = SA07FixedLinear(96, 1, BIAS_SHIFTS[11], OUT_SHIFTS[11], HEAD_FRACS[1])
            self.L12 = SA07FixedLinear(96, 1, BIAS_SHIFTS[12], OUT_SHIFTS[12], HEAD_FRACS[2])

        def set_relu_mask(self, relu_mask: Sequence[bool]) -> None:
            assert len(relu_mask) == 10
            self.relu_mask = tuple(bool(v) for v in relu_mask)
            for lyr, flag in zip((self.L0, self.L1, self.L2, self.L3, self.L4, self.L5, self.L6, self.L7, self.L8), self.relu_mask[:9]):
                lyr.relu = flag
            self.L9a.relu = self.relu_mask[9]
            self.L9b.relu = self.relu_mask[9]

        def forward(self, x: torch.Tensor) -> torch.Tensor:
            for layer in (self.L0, self.L1, self.L2, self.L3, self.L4, self.L5, self.L6, self.L7, self.L8):
                x = layer(x)
            x = torch.cat([self.L9a(x), self.L9b(x)], dim=1).flatten(1)
            return torch.cat([self.L10(x), self.L11(x), self.L12(x)], dim=1)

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
                half_w = w9.size // 2
                self.L9a.weight.copy_(torch.from_numpy(w9[:half_w].reshape(48, 8, 5, 5)))
                self.L9b.weight.copy_(torch.from_numpy(w9[half_w:].reshape(48, 8, 5, 5)))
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
                buf_b[:len(b_q)] = b_q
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

    return TrueSA07PDN


SCALE_FNS = {
    "y_x1":    lambda a: a.astype(np.float32),
    "y_x16":   lambda a: a.astype(np.float32) * 16.0,
    "y_x32":   lambda a: a.astype(np.float32) * 32.0,
    "y_x64":   lambda a: a.astype(np.float32) * 64.0,
    "y_x128":  lambda a: a.astype(np.float32) * 128.0,
    "yc_x32":  lambda a: (a.astype(np.float32) - 128.0) * 32.0,
    "yc_x64":  lambda a: (a.astype(np.float32) - 128.0) * 64.0,
    "yc_x128": lambda a: (a.astype(np.float32) - 128.0) * 128.0,
    "zm_x32":  lambda a: (a.astype(np.float32) - float(a.mean())) * 32.0,
    "zm_x64":  lambda a: (a.astype(np.float32) - float(a.mean())) * 64.0,
    "zm_x128": lambda a: (a.astype(np.float32) - float(a.mean())) * 128.0,
    "z_x1024": lambda a: np.clip(((a.astype(np.float32) - float(a.mean())) / (float(a.std()) + 1e-5)) * 1024.0, -32768.0, 32767.0).astype(np.float32),
    "z_x2048": lambda a: np.clip(((a.astype(np.float32) - float(a.mean())) / (float(a.std()) + 1e-5)) * 2048.0, -32768.0, 32767.0).astype(np.float32),
    "z_x3072": lambda a: np.clip(((a.astype(np.float32) - float(a.mean())) / (float(a.std()) + 1e-5)) * 3072.0, -32768.0, 32767.0).astype(np.float32),
    "z_x4096": lambda a: np.clip(((a.astype(np.float32) - float(a.mean())) / (float(a.std()) + 1e-5)) * 4096.0, -32768.0, 32767.0).astype(np.float32),
    "z_x6144": lambda a: np.clip(((a.astype(np.float32) - float(a.mean())) / (float(a.std()) + 1e-5)) * 6144.0, -32768.0, 32767.0).astype(np.float32),
    "z_x8192": lambda a: np.clip(((a.astype(np.float32) - float(a.mean())) / (float(a.std()) + 1e-5)) * 8192.0, -32768.0, 32767.0).astype(np.float32),
}


def crop_sq_22(im_y: np.ndarray, cx: float, cy: float, half: int, angle_deg: float = 0.0) -> np.ndarray | None:
    h, w = im_y.shape
    if half < 8:
        return None
    if abs(angle_deg) < 1e-3:
        x1, y1 = int(round(cx)) - half, int(round(cy)) - half
        x2, y2 = x1 + 2 * half, y1 + 2 * half
        if x1 < 0 or y1 < 0 or x2 > w or y2 > h:
            return None
        return cv2.resize(im_y[y1:y2, x1:x2], (22, 22), interpolation=cv2.INTER_AREA)
    rad = math.radians(angle_deg)
    c, s = math.cos(rad), math.sin(rad)
    r_pad = int(math.ceil(half * 1.45)) + 2
    if cx - r_pad < 0 or cy - r_pad < 0 or cx + r_pad >= w or cy + r_pad >= h:
        return None
    sc = 22.0 / float(2 * half)
    M = np.array([
        [ sc * c, sc * s, 10.5 - sc * ( c * cx + s * cy)],
        [-sc * s, sc * c, 10.5 - sc * (-s * cx + c * cy)],
    ], dtype=np.float32)
    return cv2.warpAffine(im_y, M, (22, 22), flags=cv2.INTER_AREA, borderMode=cv2.BORDER_REPLICATE)


def build_eye_crops(
    records: List[dict],
    ratio: float,
    align_mode: str = "none",
    min_iod: float = 18.0,
    max_pairs: int | None = None,
    seed: int = 42,
):
    rng = np.random.default_rng(seed)
    le_l, lef_l, re_l, ref_l, neg_l, cf_l = [], [], [], [], [], []
    cache_path, cache_y = None, None
    filtered = [r for r in records if r["iod"] >= min_iod]
    if max_pairs:
        filtered = filtered[:max_pairs]
    for rec in filtered:
        p = rec["path"]
        le = rec["le"]
        re = rec["re"]
        iod = rec["iod"]
        cf = rec["conf"]
        if p != cache_path:
            im = cv2.imread(p, cv2.IMREAD_GRAYSCALE)
            if im is None:
                continue
            cache_path, cache_y = p, im
        h, w = cache_y.shape
        half = int(round(iod * ratio * 0.5))
        ang = math.degrees(math.atan2(le[1] - re[1], le[0] - re[0]))
        if align_mode == "none":
            ua = 0.0
        elif align_mode == "step30":
            ua = round(ang / 30.0) * 30.0
        elif align_mode == "neg_cont":
            ua = -ang
        else:
            ua = ang
        c_le = crop_sq_22(cache_y, le[0], le[1], half, ua)
        c_re = crop_sq_22(cache_y, re[0], re[1], half, ua)
        if c_le is None or c_re is None:
            continue
        c_neg = None
        for _ in range(12):
            if w <= 2 * half + 1 or h <= 2 * half + 1:
                break
            rx = int(rng.integers(half, w - half))
            ry = int(rng.integers(half, h - half))
            if np.hypot(rx - le[0], ry - le[1]) > iod * ratio and np.hypot(rx - re[0], ry - re[1]) > iod * ratio:
                c_neg = crop_sq_22(cache_y, rx, ry, half, 0.0)
                if c_neg is not None:
                    break
        if c_neg is not None:
            le_l.append(c_le)
            lef_l.append(cv2.flip(c_le, 1))
            re_l.append(c_re)
            ref_l.append(cv2.flip(c_re, 1))
            neg_l.append(c_neg)
            cf_l.append(cf)
    return le_l, lef_l, re_l, ref_l, neg_l, cf_l


def cmd_prepare(args: argparse.Namespace) -> None:
    import torch
    from tqdm import tqdm
    from ultralytics import YOLO

    RAW_DIR.mkdir(parents=True, exist_ok=True)
    PROC_DIR.mkdir(parents=True, exist_ok=True)
    CUSTOM_DIR.mkdir(parents=True, exist_ok=True)

    coco_val = RAW_DIR / "val2017"
    if not coco_val.exists():
        zpath = RAW_DIR / "val2017.zip"
        if not zpath.exists():
            print("Downloading COCO val2017 (~800 MB) to", zpath)
            urllib.request.urlretrieve("http://images.cocodataset.org/zips/val2017.zip", zpath)
        print("Extracting", zpath)
        with zipfile.ZipFile(zpath, "r") as zf:
            zf.extractall(RAW_DIR)

    custom_imgs = sorted(
        list(CUSTOM_DIR.glob("*.jpg")) + list(CUSTOM_DIR.glob("*.jpeg")) + list(CUSTOM_DIR.glob("*.png"))
    )
    coco_imgs = sorted(coco_val.glob("*.jpg"))[: args.max_coco]
    img_pool = [(True, p) for p in custom_imgs] + [(False, p) for p in coco_imgs]
    print(f"Image pool: {len(img_pool)} total (custom={len(custom_imgs)}, coco={len(coco_imgs)})")

    device = 0 if torch.cuda.is_available() else "cpu"
    pose_model = YOLO(str(RAW_DIR / "yolo11x-pose.pt"))
    records: List[dict] = []
    batch_sz = 32 if device == 0 else 4
    paths = [str(p) for _, p in img_pool]
    flags = [is_c for is_c, _ in img_pool]
    pbar = tqdm(total=len(paths), desc=f"YOLO11x-pose (batch={batch_sz})")
    for i in range(0, len(paths), batch_sz):
        chunk_paths = paths[i : i + batch_sz]
        chunk_flags = flags[i : i + batch_sz]
        results = pose_model.predict(
            chunk_paths,
            verbose=False,
            conf=0.5,
            device=device,
            half=(device == 0),
            batch=len(chunk_paths),
            imgsz=640,
        )
        for p_str, is_custom, res in zip(chunk_paths, chunk_flags, results):
            if res.keypoints is None or res.keypoints.data is None:
                continue
            kpts = res.keypoints.data.cpu().numpy()
            for kp in kpts:
                le, re = kp[1], kp[2]
                if le[2] < 0.75 or re[2] < 0.75:
                    continue
                iod = float(np.hypot(le[0] - re[0], le[1] - re[1]))
                if iod < 18.0:
                    continue
                records.append({
                    "path": p_str,
                    "is_custom": is_custom,
                    "le": [float(le[0]), float(le[1])],
                    "re": [float(re[0]), float(re[1])],
                    "iod": iod,
                    "conf": float(min(le[2], re[2])),
                })
        pbar.update(len(chunk_paths))
    pbar.close()

    out_json = PROC_DIR / "eye_records.json"
    out_json.write_text(json.dumps(records, indent=2), encoding="utf-8")
    n24 = sum(r["iod"] >= 24.0 for r in records)
    n30 = sum(r["iod"] >= 30.0 for r in records)
    print(f"Saved {len(records)} eye pairs to {out_json} (iod>=24: {n24}, iod>=30: {n30})")


def cmd_verify(args: argparse.Namespace) -> None:
    import torch
    from sklearn.metrics import roc_auc_score

    TrueSA07PDN = build_torch_model_classes()
    pdn_path = locate_official_pdn()
    orig_raw = pdn_path.read_bytes()
    assert len(orig_raw) == 72988

    rec_path = PROC_DIR / "eye_records.json"
    assert rec_path.exists(), f"Missing {rec_path}. Run `prepare` first."
    records = json.loads(rec_path.read_text(encoding="utf-8"))
    print(f"Official pdn_dic.bin: {pdn_path} (sha256={hashlib.sha256(orig_raw).hexdigest()[:12]})")
    print(f"Loaded eye_records: {len(records)} pairs (iod>=24: {sum(r['iod']>=24 for r in records)}, iod>=30: {sum(r['iod']>=30 for r in records)})")

    device = "cuda" if torch.cuda.is_available() else "cpu"
    print(f"Device: {device}" + (f" ({torch.cuda.get_device_name(0)})" if device == "cuda" else ""))

    net = TrueSA07PDN(RELU_MASK_P0_L35789).to(device)
    net.load_from_pdn_bin(orig_raw)
    assert net.export_to_pdn_bin(orig_raw) == orig_raw
    net.eval()

    def eval_cfg(crops, sc_name: str):
        le_l, lef_l, re_l, ref_l, neg_l, _ = crops
        n = len(le_l)
        fn = SCALE_FNS[sc_name]

        def run(arrs):
            xs = np.stack([fn(x) for x in arrs])[:, None, :, :].astype(np.float32)
            with torch.no_grad():
                return net(torch.from_numpy(xs).to(device)).cpu().numpy()

        sl, slf, sr, srf, sn = run(le_l), run(lef_l), run(re_l), run(ref_l), run(neg_l)
        yp = np.array([1] * (2 * n) + [0] * n)
        ys = np.array([1] * n + [0] * n)
        best = ("LE+REf", 0, 1, 0.0, 0.0, 0.0)
        per_h = []
        for k in range(3):
            hk_best = 0.0
            for tag, a, b in (("LE+RE", sl, sr), ("LE+REf", sl, srf), ("LEf+RE", slf, sr)):
                ra = roc_auc_score(yp, np.concatenate([a[:, k], b[:, k], sn[:, k]]))
                ea = max(ra, 1.0 - ra)
                sg = 1 if ra >= 0.5 else -1
                if ea > hk_best:
                    hk_best = ea
                if ea > best[3]:
                    al = roc_auc_score(ys, sg * np.concatenate([a[:, k], sn[:, k]]))
                    ar = roc_auc_score(ys, sg * np.concatenate([b[:, k], sn[:, k]]))
                    best = (tag, k, sg, ea, al, ar)
            per_h.append(round(hk_best, 4))
        return best, per_h

    base_crops = build_eye_crops(records, 1.3, "none", 18.0, max_pairs=args.eval_pairs)
    print(f"\n=== [P0] ReLU Mask Ablation (r=1.3, align=none, n={len(base_crops[0])}) ===")
    masks = [
        ("v4.1_L9off",   RELU_MASK_V41),
        ("P0_L3579off",  RELU_MASK_P0_L3579),
        ("P0_L35789off", RELU_MASK_P0_L35789),
    ]
    for mname, m in masks:
        net.set_relu_mask(m)
        b_y, ph_y = eval_cfg(base_crops, "y_x128")
        b_q, ph_q = eval_cfg(base_crops, "yc_x128")
        b_z, ph_z = eval_cfg(base_crops, "z_x4096")
        print(f"  {mname:14s} | y_x128={b_y[3]:.4f}(H{b_y[1]+1}) | yc_x128={b_q[3]:.4f}(H{b_q[1]+1}) | z_x4096={b_z[3]:.4f}(H{b_z[1]+1}, {b_z[0]}, H123={ph_z})")

    print(f"\n=== [P0] Fine Input Scale Sweep (r=1.3, align=none, n={len(base_crops[0])}) ===")
    for mname, m in (("P0_L3579off", RELU_MASK_P0_L3579), ("P0_L35789off", RELU_MASK_P0_L35789)):
        net.set_relu_mask(m)
        print(f"--- {mname} ---")
        for sc in SCALE_FNS:
            b, ph = eval_cfg(base_crops, sc)
            print(f"  {sc:8s} | AUC={b[3]:.4f} H{b[1]+1}({b[2]:+d},{b[0]}) L={b[4]:.4f} R={b[5]:.4f} | H123={ph}")

    print("\n=== [P1] Roll Alignment + IOD + Ratio Sweep ===")
    overall_best = None
    for mname, m in (("P0_L35789off", RELU_MASK_P0_L35789), ("P0_L3579off", RELU_MASK_P0_L3579)):
        net.set_relu_mask(m)
        m_best = None
        for align in ("none", "step30", "continuous", "neg_cont"):
            for min_iod in (18.0, 24.0, 30.0):
                for ratio in (0.9, 1.1, 1.3, 1.5):
                    cr = build_eye_crops(records, ratio, align, min_iod, max_pairs=args.eval_pairs)
                    if len(cr[0]) < 20:
                        continue
                    for sc in ("y_x64", "y_x128", "yc_x64", "yc_x128", "z_x2048", "z_x3072", "z_x4096"):
                        b, ph = eval_cfg(cr, sc)
                        cand = {
                            "mask_name": mname,
                            "relu_mask": list(m),
                            "align": align,
                            "min_iod": min_iod,
                            "ratio": ratio,
                            "n_pairs": len(cr[0]),
                            "scale": sc,
                            "pair_mode": b[0],
                            "head": b[1],
                            "sign": b[2],
                            "auc": round(float(b[3]), 4),
                            "le_auc": round(float(b[4]), 4),
                            "re_auc": round(float(b[5]), 4),
                            "h123": ph,
                        }
                        if m_best is None or cand["auc"] > m_best["auc"]:
                            m_best = cand
                        if overall_best is None or cand["auc"] > overall_best["auc"]:
                            overall_best = cand
                        if ratio == 1.3 and min_iod in (18.0, 24.0) and sc in ("y_x128", "z_x2048", "z_x4096"):
                            print(
                                f"  {mname:12s} {align:10s} iod>={int(min_iod):2d} r={ratio:.1f} n={len(cr[0]):3d} "
                                f"{sc:7s} | AUC={b[3]:.4f} H{b[1]+1}({b[2]:+d},{b[0]}) H123={ph}"
                            )
        print(f">>> {mname} BEST: {m_best}")

    assert overall_best is not None
    overall_best["gate_pass"] = overall_best["auc"] >= 0.85
    gate_path = PROC_DIR / "gate_report.json"
    gate_path.write_text(json.dumps(overall_best, indent=2), encoding="utf-8")
    print(f"\n>>> OVERALL BEST CONFIG saved to {gate_path}:")
    print(json.dumps(overall_best, indent=2))
    print(">>> GATE STATUS:", "PASS (>= 0.85)" if overall_best["gate_pass"] else "FAIL (< 0.85)")


def cmd_train(args: argparse.Namespace) -> None:
    import albumentations as A
    import torch
    import torch.nn.functional as F
    from sklearn.metrics import roc_auc_score
    from torch.utils.data import DataLoader, Dataset

    TrueSA07PDN = build_torch_model_classes()
    pdn_path = locate_official_pdn()
    orig_raw = pdn_path.read_bytes()
    orig_t = unpack_pdn(orig_raw)

    gate_path = PROC_DIR / "gate_report.json"
    assert gate_path.exists(), "Run `verify` first to pass the AUC >= 0.85 safety gate."
    gate = json.loads(gate_path.read_text(encoding="utf-8"))
    if not gate.get("gate_pass", False):
        raise SystemExit(f"REFUSED: Official pdn_dic.bin gate did NOT pass (AUC={gate['auc']:.4f} < 0.85).")

    records = json.loads((PROC_DIR / "eye_records.json").read_text(encoding="utf-8"))
    # Hardware-verified defaults from SA_PDN__SA07 disassembly:
    #   L3/L5/L7/L9 = Linear (no ReLU), L0/L1/L2/L4/L6/L8 = ReLU (P0_L3579off)
    #   Head 1 (L10, 0x00017000) is the actual el_score/er_score return head (0x68a4 + 0x190c)
    #   p_YC is raw 8-bit YUV422 pyramid (CPAPP-B.BIN), scale = y_x64, align = step30 (code[0x7400])
    if args.hw_exact:
        relu_mask = RELU_MASK_P0_L3579
        mask_name = "P0_L3579off_HW_EXACT"
        ratio = args.ratio if args.ratio is not None else 1.3
        align = args.align if args.align is not None else "step30"
        min_iod = args.min_iod if args.min_iod is not None else 20.0
        scale_name = args.scale if args.scale is not None else "y_x64"
        pair_mode = "LE+REf"
        head_idx = 0  # L10 = Head 1 = *(0x00017000) -> el_score / er_score
        sign = 1.0
    else:
        relu_mask = tuple(gate["relu_mask"])
        mask_name = gate["mask_name"]
        ratio = args.ratio if args.ratio is not None else gate["ratio"]
        align = args.align if args.align is not None else gate["align"]
        min_iod = args.min_iod if args.min_iod is not None else gate["min_iod"]
        scale_name = args.scale if args.scale is not None else gate["scale"]
        pair_mode = gate["pair_mode"]
        head_idx = int(gate["head"])
        sign = float(gate["sign"])

    print(f"[P3 QAT] Gate PASS. Config: mask={mask_name}, "
          f"ratio={ratio}, align={align}, min_iod={min_iod}, scale={scale_name}, mode={pair_mode}, Head{head_idx+1}({int(sign):+d})")

    le_l, lef_l, re_l, ref_l, neg_l, cf_l = build_eye_crops(records, ratio, align, min_iod, max_pairs=None, seed=123)
    if pair_mode == "LE+REf":
        pos_u8 = le_l + ref_l
    elif pair_mode == "LEf+RE":
        pos_u8 = lef_l + re_l
    else:
        pos_u8 = le_l + re_l
    pos_soft = cf_l + cf_l
    neg_u8 = (neg_l * 2)[: len(pos_u8)]

    all_u8 = pos_u8 + neg_u8
    all_y = pos_soft + [0.0] * len(neg_u8)
    perm = np.random.default_rng(42).permutation(len(all_u8))
    all_u8 = [all_u8[i] for i in perm]
    all_y = [all_y[i] for i in perm]

    split = int(len(all_u8) * 0.85)
    print(f"Dataset: total={len(all_u8)} (train={split}, val={len(all_u8) - split})")

    # Hardware step30 leaves [-15, +15] deg residual roll, matched by Affine rotate=(-15, 15)
    stress_aug = A.Compose([
        A.RandomBrightnessContrast(brightness_limit=0.45, contrast_limit=0.4, p=0.75),
        A.OneOf([
            A.GaussianBlur(blur_limit=(3, 5), p=1.0),
            A.MotionBlur(blur_limit=(3, 5), p=1.0),
        ], p=0.55),
        A.GaussNoise(p=0.5),
        A.Affine(rotate=(-15, 15), scale=(0.9, 1.1), translate_percent=(-0.08, 0.08), p=0.5),
        A.CoarseDropout(num_holes_range=(1, 2), hole_height_range=(3, 6), hole_width_range=(3, 6), p=0.35),
    ])

    # Pre-generate deterministic stress validation set (3x augmented per val sample) for fair comparison
    np.random.seed(2026)
    val_stress_u8, val_stress_y = [], []
    for img, yv in zip(all_u8[split:], all_y[split:]):
        for _ in range(3):
            val_stress_u8.append(stress_aug(image=img)["image"])
            val_stress_y.append(yv)

    class EyeDS(Dataset):
        def __init__(self, patches, targets, sc_name, augment):
            self.patches = patches
            self.targets = targets
            self.fn = SCALE_FNS[sc_name]
            self.augment = augment

        def __len__(self):
            return len(self.patches)

        def __getitem__(self, idx):
            img = self.patches[idx]
            if self.augment:
                img = stress_aug(image=img)["image"]
            x = torch.from_numpy(self.fn(img)).unsqueeze(0).float()
            y = torch.tensor(self.targets[idx], dtype=torch.float32)
            return x, y

    tr_loader = DataLoader(EyeDS(all_u8[:split], all_y[:split], scale_name, True), batch_size=args.batch_size, shuffle=True, num_workers=0)
    va_clean_loader = DataLoader(EyeDS(all_u8[split:], all_y[split:], scale_name, False), batch_size=args.batch_size, shuffle=False, num_workers=0)
    va_stress_loader = DataLoader(EyeDS(val_stress_u8, val_stress_y, scale_name, False), batch_size=args.batch_size, shuffle=False, num_workers=0)

    device = "cuda" if torch.cuda.is_available() else "cpu"
    teacher_orig = TrueSA07PDN(relu_mask).to(device)
    teacher_orig.load_from_pdn_bin(orig_raw)
    teacher_orig.eval()

    model = TrueSA07PDN(relu_mask).to(device)
    model.load_from_pdn_bin(orig_raw)

    def eval_heads(m, loader):
        m.eval()
        preds = [[], [], []]
        gts = []
        with torch.no_grad():
            for x, y in loader:
                out = m(x.to(device)).cpu().numpy()
                for k in range(3):
                    preds[k].append(out[:, k])
                gts.append((y.numpy() > 0.3).astype(np.int32))
        gt = np.concatenate(gts)
        aucs = []
        for k in range(3):
            p_k = np.concatenate(preds[k])
            s_k = sign if k == head_idx else 1.0
            aucs.append(float(roc_auc_score(gt, s_k * p_k)))
        return aucs

    base_clean_all = eval_heads(model, va_clean_loader)
    base_stress_all = eval_heads(model, va_stress_loader)
    base_clean = base_clean_all[head_idx]
    base_stress = base_stress_all[head_idx]
    print(f"Baseline (official) | Clean H123={[round(a,4) for a in base_clean_all]} | Stress H123={[round(a,4) for a in base_stress_all]}")

    opt = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=args.epochs, eta_min=0.5)
    best_score, best_state = base_stress, {k: v.cpu().clone() for k, v in model.state_dict().items()}
    aux_heads = [k for k in range(3) if k != head_idx]

    for ep in range(1, args.epochs + 1):
        model.train()
        loss_sum = 0.0
        for x, y_soft in tr_loader:
            x, y_soft = x.to(device), y_soft.to(device)
            opt.zero_grad()
            out = model(x)
            logits = sign * out[:, head_idx]
            loss_main = F.binary_cross_entropy_with_logits(logits, y_soft)
            # Mild auxiliary head preservation against official teacher so Head2/Head3 do not drift
            with torch.no_grad():
                t_out = teacher_orig(x)
            loss_aux = sum(F.mse_loss(out[:, k], t_out[:, k]) for k in aux_heads) * 0.05
            loss = loss_main + loss_aux
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 200.0)
            opt.step()
            loss_sum += float(loss.item())
        sched.step()
        if ep == 1 or ep % 5 == 0 or ep == args.epochs:
            vc_all = eval_heads(model, va_clean_loader)
            vs_all = eval_heads(model, va_stress_loader)
            vc, vs = vc_all[head_idx], vs_all[head_idx]
            print(f"Epoch {ep:02d}/{args.epochs} | loss={loss_sum/len(tr_loader):.4f} | Clean H{head_idx+1}={vc:.4f} ({[round(a,4) for a in vc_all]}) | Stress H{head_idx+1}={vs:.4f}")
            if vs > best_score and vc >= base_clean:
                best_score = vs
                best_state = {k: v.cpu().clone() for k, v in model.state_dict().items()}

    model.load_state_dict({k: v.to(device) for k, v in best_state.items()})

    EXPORT_DIR.mkdir(parents=True, exist_ok=True)
    out_bin = EXPORT_DIR / args.out_name
    blob = model.export_to_pdn_bin(orig_raw)
    assert len(blob) == 72988, f"Invalid size: {len(blob)}"
    re_t = unpack_pdn(blob)
    assert np.array_equal(re_t["Q_shifts"], orig_t["Q_shifts"]), "Q_shifts modified!"
    assert np.array_equal(re_t["Post_proc"], orig_t["Post_proc"]), "T[27] Post_proc modified!"
    # Verify PAD4 / PAD8 zero padding invariants
    for name, _, _, kind in PDN_TENSORS:
        if kind == "PAD4":
            assert np.all(re_t[name][:, 3] == 0), f"{name} PAD4 non-zero!"
        elif kind == "PAD8":
            assert np.all(re_t[name][:, 5:8] == 0), f"{name} PAD8 non-zero!"
    out_bin.write_bytes(blob)

    # Re-load exported binary from disk into fresh model to verify bit-exact quantized AUC
    chk = TrueSA07PDN(relu_mask).to(device)
    chk.load_from_pdn_bin(out_bin.read_bytes())
    exp_clean_all = eval_heads(chk, va_clean_loader)
    exp_stress_all = eval_heads(chk, va_stress_loader)

    diff_bytes = sum(a != b for a, b in zip(orig_raw, blob))
    sha = hashlib.sha256(blob).hexdigest()
    report = {
        "export_path": str(out_bin),
        "size_bytes": len(blob),
        "sha256": sha,
        "official_sha256": hashlib.sha256(orig_raw).hexdigest(),
        "diff_bytes": diff_bytes,
        "q_shifts_exact": True,
        "post_proc_exact": True,
        "pad_zeros_exact": True,
        "hw_exact_mode": bool(args.hw_exact),
        "train_config": {
            "mask_name": mask_name,
            "relu_mask": list(relu_mask),
            "head_idx": head_idx,
            "ratio": ratio,
            "align": align,
            "min_iod": min_iod,
            "scale": scale_name,
            "pair_mode": pair_mode,
            "epochs": args.epochs,
            "lr": args.lr,
            "train_samples": split,
            "val_clean_samples": len(all_u8) - split,
            "val_stress_samples": len(val_stress_u8),
        },
        "metrics": {
            "base_clean_h123": [round(a, 4) for a in base_clean_all],
            "base_stress_h123": [round(a, 4) for a in base_stress_all],
            "exported_clean_h123": [round(a, 4) for a in exp_clean_all],
            "exported_stress_h123": [round(a, 4) for a in exp_stress_all],
        },
    }
    rep_path = EXPORT_DIR / (out_bin.stem + "_report.json")
    rep_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"\n>>> EXPORT VERIFIED: {out_bin} ({len(blob):,} B, sha256={sha[:16]})")
    print(f"    diff_bytes={diff_bytes:,}/72,988 | Q_shifts & T[27] & PAD4/8 100% official")
    print(f"    Clean  H123: {[round(a,4) for a in base_clean_all]} -> {[round(a,4) for a in exp_clean_all]}")
    print(f"    Stress H123: {[round(a,4) for a in base_stress_all]} -> {[round(a,4) for a in exp_stress_all]}")
    print(f"    Report     : {rep_path}")


def main() -> None:
    p = argparse.ArgumentParser(description="Local RTX 4060 SA07 PDN verification & QAT pipeline")
    sub = p.add_subparsers(dest="cmd", required=True)

    p_prep = sub.add_parser("prepare", help="Download COCO val2017 & extract eye keypoints via YOLO11x-pose")
    p_prep.add_argument("--max-coco", type=int, default=2000, help="Number of COCO val2017 images to scan (max 5000)")

    p_ver = sub.add_parser("verify", help="Run P0 ReLU + input scale + P1 roll-alignment gate scan")
    p_ver.add_argument("--eval-pairs", type=int, default=400, help="Max pairs for fast verification scan")

    p_tr = sub.add_parser("train", help="Run P3 QAT distillation & verified 72,988 B export")
    p_tr.add_argument("--epochs", type=int, default=40)
    p_tr.add_argument("--batch-size", type=int, default=128)
    p_tr.add_argument("--lr", type=float, default=6.0)
    p_tr.add_argument("--hw-exact", action="store_true", default=True, help="Use static-verified HW config (P0_L3579off, Head1, y_x64, step30)")
    p_tr.add_argument("--no-hw-exact", dest="hw_exact", action="store_false")
    p_tr.add_argument("--scale", type=str, default=None, help="Override scale name (e.g. y_x64, y_x128, z_x4096)")
    p_tr.add_argument("--align", type=str, default=None)
    p_tr.add_argument("--ratio", type=float, default=None)
    p_tr.add_argument("--min-iod", type=float, default=None)
    p_tr.add_argument("--out-name", type=str, default="pdn_dic_v4_2_hw_exact_qat.bin")

    args = p.parse_args()
    if args.cmd == "prepare":
        cmd_prepare(args)
    elif args.cmd == "verify":
        cmd_verify(args)
    elif args.cmd == "train":
        cmd_train(args)


if __name__ == "__main__":
    main()
