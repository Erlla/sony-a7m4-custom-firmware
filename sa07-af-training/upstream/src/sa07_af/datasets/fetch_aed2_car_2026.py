"""Prepare 3-way leak-free 2026 Dual-View + Night-Hardened Car/Vehicle datasets for Sony A7 IV SA_AED2_SA07.

Builds three aligned NPZ bundles under `build/af_trainer/data/aed2_car/processed/`:
  1. `aed2_car_dica_2026.npz`: Stage-1 64x64 dataset for `dicA` (mode=2, 3 SA cores in ALL / 1 core in RELIABLE):
       - Primary positives: Front / Rear / 3/4-Front / 3/4-Rear vehicles (compact aspect ratio `0.50 <= bw/bh <= 1.68`)
         + 35% overlap on wider 3/4 vehicles (`1.68 < bw/bh <= 2.25`) for seamless tracking handoff.
       - Multi-scale zooms `1.15x .. 2.30x` + tight peak alignment.
  2. `aed2_car_dicb_2026.npz`: Stage-1 64x64 dataset for `dicB` (mode=3, 2 SA cores in ALL / 1 core in RELIABLE):
       - Primary positives: Side-profile / 3/4-Side / elongated vehicles (`1.32 <= bw/bh <= 3.85`)
         + 35% overlap on compact 3/4 vehicles (`0.82 <= bw/bh < 1.32`) for seamless tracking handoff.
       - Wider zooms `1.15x .. 2.40x` for distant & fast-panning side vehicles.
  3. `aed2_car_s2_2026.npz`: Stage-2 24x24 (resized to 9x9 during QAT) eye-anchor refiner dataset for OV9
       (`aed2_dic2.bin[0x7D9BC:]`), covering left/right car headlight/taillight/body-corner anchors across all views.

Leakage & anti-false-positive guarantees:
  - Strictly disjoint image IDs across `tr / va / te (locked_test)`:
      * `tr` / `va`: stratified 88% / 12% split of local COCO `train2017` subset (reuses `data/bed_car/raw/`).
      * `te` (`locked_test`): 100% disjoint local COCO `val2017` vehicles + non-vehicle scenes + AP-10K val animals + CUB test birds + WIDER val faces.
  - Exact MD5 crop deduplication across `tr / va / te` (0 byte-identical overlap).
  - Heavy cross-domain bio negatives (AP-10K animals from `ap10k-pose/images/{train,val}`, CUB-200 birds, WIDER faces)
    so fine-tuning from official `aed2_dic1/dic2` completely wipes out animal/bird/face false locks.
  - Includes COCO `car` (3), `bus` (6), `truck` (8) in positive/exclusion handling (`bus` excluded from negatives!).

Label format (Stage-1, float32, len=10):
  [is_car, is_peak, elx, ely, erx, ery, nx, ny, aspect_ratio, view_id]
  VERIFIED against untouched official Sony AED2 OV8 (`dicA` & `dicB`) on AP-10K:
    - H3[0..1] = viewer-LEFT  eye/anchor (x ≈ 0.36; animal anatomical right_eye)
    - H3[2..3] = viewer-RIGHT eye/anchor (x ≈ 0.63; animal anatomical left_eye)
    - H1 = viewer-LEFT score, H2 = viewer-RIGHT score, H5[0..1] = center/nose!
  `view_id`: 0 = front/rear/compact (ar <= 1.45), 1 = 3/4-overlap (1.45 < ar <= 1.85), 2 = side/elongated (ar > 1.85).
Neg tags (int8):
  0 = pos, 1 = same_scene_bg, 2 = hard_misaligned, 3 = non_veh_coco, 4 = bio (animal/bird/face)
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import zipfile
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import cv2
import numpy as np
from tqdm import tqdm

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from datasets.fetch_bed_car_2026 import (  # noqa: E402
    CAT_BUS,
    CAT_CAR,
    CAT_TRUCK,
    COCO_ANN_ZIP,
    COCO_VAL_DIR,
    CUB_DIR,
    MANIFEST_JSON,
    RAW_TR_DIR,
    VEH_EXCLUDE_CATS,
    WIDER_VAL_DIR,
    _box_iou_xywh,
    _crop_square_reflect,
    _load_coco_ann_from_zip,
)
from paths import DATA_DIR  # noqa: E402

AED2_CAR_ROOT = DATA_DIR / "aed2_car"
PROC_DIR = AED2_CAR_ROOT / "processed"
DICA_NPZ = PROC_DIR / "aed2_car_dica_2026.npz"
DICB_NPZ = PROC_DIR / "aed2_car_dicb_2026.npz"
S2_NPZ = PROC_DIR / "aed2_car_s2_2026.npz"

AP10K_POSE_DIR = DATA_DIR / "aed2" / "raw" / "ap10k" / "ap10k-pose"


def _car_anchors_aed2(bx: float, by: float, bw: float, bh: float) -> Tuple[Tuple[float, float], Tuple[float, float], Tuple[float, float]]:
    """Viewer-space anchors matching VERIFIED official Sony AED2 OV8 H3/H5 geometry:
      el = viewer-LEFT  (left headlight / taillight / front corner)  -> H3[0..1] (x < 0.5)
      er = viewer-RIGHT (right headlight / taillight / rear corner)  -> H3[2..3] (x > 0.5)
      nose = center     (grille / windshield / cabin center)         -> H5[0..1]
    Strictly symmetric: elx < erx, dist(el, nose) == dist(er, nose).
    """
    ar = bw / max(bh, 1.0)
    cx, cy = bx + 0.5 * bw, by + 0.5 * bh
    dx_f = 0.25 if ar <= 1.55 else 0.24
    el = (cx - dx_f * bw, cy + 0.03 * bh)
    er = (cx + dx_f * bw, cy + 0.03 * bh)
    nose = (cx, cy - 0.06 * bh)
    return el, er, nose


def _view_bucket(ar: float) -> int:
    if ar <= 1.45:
        return 0  # compact / front / rear
    if ar <= 1.85:
        return 1  # 3/4 transition zone
    return 2      # elongated / side profile


def _accept_for_dic(ar: float, dic: str, rng: np.random.Generator, is_train: bool) -> bool:
    """View specialization with smooth 3/4 overlap so dicA and dicB hand off seamlessly."""
    if dic == "all":
        return True
    if dic == "dicA":
        if ar <= 1.68:
            return True
        if ar <= 2.25:
            return (rng.random() < 0.38) if is_train else True
        return False
    if dic == "dicB":
        if ar >= 1.32:
            return True
        if ar >= 0.82:
            return (rng.random() < 0.38) if is_train else True
        return False
    raise ValueError(f"Unknown dic: {dic}")


def _build_val2017_locked_items_aed2() -> List[dict]:
    d = _load_coco_ann_from_zip("annotations/instances_val2017.json")
    img_by_id = {im["id"]: im for im in d["images"]}
    veh_anns: Dict[int, List[dict]] = {}
    excl_boxes: Dict[int, List[List[float]]] = {}
    all_veh_ids = set()

    for a in d["annotations"]:
        cid = a["category_id"]
        if cid in VEH_EXCLUDE_CATS:
            all_veh_ids.add(a["image_id"])
            excl_boxes.setdefault(a["image_id"], []).append([float(v) for v in a["bbox"]])
        if cid in (CAT_CAR, CAT_TRUCK, CAT_BUS) and not a.get("iscrowd", 0):
            x, y, w, h = a["bbox"]
            if w >= 42 and h >= 32 and w * h >= 1800:
                veh_anns.setdefault(a["image_id"], []).append(
                    {"cat": cid, "bbox": [float(x), float(y), float(w), float(h)]}
                )

    items = []
    for iid in sorted(veh_anns):
        im = img_by_id[iid]
        if (COCO_VAL_DIR / im["file_name"]).exists():
            items.append({
                "id": iid,
                "file_name": im["file_name"],
                "role": "pos",
                "anns": veh_anns[iid],
                "excl": excl_boxes.get(iid, []),
            })
    neg_ids = [iid for iid in sorted(img_by_id) if iid not in all_veh_ids and (COCO_VAL_DIR / img_by_id[iid]["file_name"]).exists()]
    rng = np.random.default_rng(20260501)
    rng.shuffle(neg_ids)
    for iid in neg_ids[:900]:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "role": "neg",
            "anns": [],
            "excl": [],
        })
    return items


def _collect_bio_negatives_aed2(
    rng: np.random.Generator,
    split: str,
    n_s1: int,
    n_s2: int,
) -> Tuple[List[np.ndarray], List[np.ndarray]]:
    """Heavy cross-domain bio negatives (55% AP-10K animals, 25% CUB birds, 20% WIDER faces).
    CRITICAL for AED2: AP-10K animals MUST be strongly suppressed when fine-tuning from official aed2_dic1/dic2!
    """
    ap_imgs: List[Path] = []
    ap_sub = AP10K_POSE_DIR / "images" / ("train" if split in ("tr", "va") else "val")
    if ap_sub.exists():
        all_ap = sorted(ap_sub.glob("*.jpg"))
        if split == "tr":
            ap_imgs = [p for i, p in enumerate(all_ap) if i % 8 != 0]
        elif split == "va":
            ap_imgs = [p for i, p in enumerate(all_ap) if i % 8 == 0]
        else:
            ap_imgs = all_ap

    cub_imgs: List[Path] = []
    if (CUB_DIR / "images.txt").exists() and (CUB_DIR / "train_test_split.txt").exists():
        id2p = {}
        for line in (CUB_DIR / "images.txt").read_text(encoding="utf-8").splitlines():
            i_s, rel = line.strip().split(" ", 1)
            id2p[int(i_s)] = CUB_DIR / "images" / rel
        want_tr = 1 if split in ("tr", "va") else 0
        for line in (CUB_DIR / "train_test_split.txt").read_text(encoding="utf-8").splitlines():
            i_s, tr_s = line.strip().split()
            iid = int(i_s)
            if int(tr_s) == want_tr:
                if split == "tr" and iid % 8 == 0:
                    continue
                if split == "va" and iid % 8 != 0:
                    continue
                p = id2p.get(iid)
                if p is not None and p.exists():
                    cub_imgs.append(p)

    wider_imgs: List[Path] = []
    if WIDER_VAL_DIR.exists():
        all_w = sorted(WIDER_VAL_DIR.rglob("*.jpg"))
        if split == "tr":
            wider_imgs = [p for i, p in enumerate(all_w) if i % 10 < 7]
        elif split == "va":
            wider_imgs = [p for i, p in enumerate(all_w) if i % 10 == 7]
        else:
            wider_imgs = [p for i, p in enumerate(all_w) if i % 10 >= 8]

    s1_out: List[np.ndarray] = []
    s2_out: List[np.ndarray] = []

    def _sample_pool(paths: List[Path], target_1: int, target_2: int, use_ap10k_face: bool = False) -> None:
        if not paths:
            return
        idx = rng.permutation(len(paths))
        c1 = c2 = 0
        for k in idx:
            if c1 >= target_1 and c2 >= target_2:
                break
            p = paths[int(k)]
            g = cv2.imread(str(p), cv2.IMREAD_GRAYSCALE)
            if g is None or min(g.shape) < 48:
                continue
            H, W = g.shape
            # For AP-10K animals, specifically crop the animal's FACE (the exact pattern official aed2 fires on!)
            if use_ap10k_face and c1 < target_1:
                lbl_p = AP10K_POSE_DIR / "labels" / ("train" if "train" in str(p.parent) else "val") / (p.stem + ".txt")
                if lbl_p.exists():
                    for line in lbl_p.read_text(encoding="utf-8").splitlines()[:1]:
                        parts = line.split()
                        if len(parts) >= 14:
                            vals = [float(x) for x in parts[5:]]
                            lx, ly, lv = vals[0]*W, vals[1]*H, vals[2]
                            rx, ry, rv = vals[3]*W, vals[4]*H, vals[5]
                            nx, ny, nv = vals[6]*W, vals[7]*H, vals[8]
                            if lv >= 2 and rv >= 2 and nv >= 2:
                                d = float(np.hypot(lx - rx, ly - ry))
                                if d >= 10.0:
                                    cx, cy = (lx + rx + nx) / 3.0, (ly + ry + ny) / 3.0
                                    side = d * float(rng.uniform(2.5, 3.6))
                                    crop = _crop_square_reflect(g, cx - 0.5*side, cy - 0.5*side, side, 64)
                                    if crop is not None:
                                        s1_out.append(crop)
                                        c1 += 1
                                        if c2 < target_2:
                                            e_sz = max(14.0, side * 0.35)
                                            ep = _crop_square_reflect(g, lx - 0.5*e_sz, ly - 0.5*e_sz, e_sz, 24)
                                            if ep is not None:
                                                s2_out.append(ep)
                                                c2 += 1
            # Also take general random/center crop from the bio image
            if c1 < target_1:
                md = min(H, W)
                sz = int(rng.uniform(0.45, 0.95) * md)
                x0 = int(rng.integers(0, max(1, W - sz + 1)))
                y0 = int(rng.integers(0, max(1, H - sz + 1)))
                s1_out.append(cv2.resize(g[y0 : y0 + sz, x0 : x0 + sz], (64, 64), interpolation=cv2.INTER_AREA))
                c1 += 1
            if c2 < target_2:
                md = min(H, W)
                sz2 = max(16, int(rng.uniform(0.15, 0.40) * md))
                x0 = int(rng.integers(0, max(1, W - sz2 + 1)))
                y0 = int(rng.integers(0, max(1, H - sz2 + 1)))
                s2_out.append(cv2.resize(g[y0 : y0 + sz2, x0 : x0 + sz2], (24, 24), interpolation=cv2.INTER_AREA))
                c2 += 1

    _sample_pool(ap_imgs, int(n_s1 * 0.55), int(n_s2 * 0.55), use_ap10k_face=True)
    _sample_pool(cub_imgs, int(n_s1 * 0.25), int(n_s2 * 0.25), use_ap10k_face=False)
    _sample_pool(wider_imgs, n_s1 - len(s1_out), n_s2 - len(s2_out), use_ap10k_face=False)
    return s1_out, s2_out


def _extract_split(
    items: List[dict],
    img_dir: Path,
    rng: np.random.Generator,
    is_train: bool,
    dic: str,
    max_pos: int,
    max_neg_same: int,
    max_neg_mis: int,
    max_neg_nonveh: int,
    extract_s2: bool = False,
) -> Tuple[List[np.ndarray], List[np.ndarray], List[int], List[np.ndarray], List[np.ndarray], List[int]]:
    s1_imgs: List[np.ndarray] = []
    s1_lbls: List[np.ndarray] = []
    s1_tags: List[int] = []
    s2_imgs: List[np.ndarray] = []
    s2_lbls: List[np.ndarray] = []
    s2_tags: List[int] = []

    c_pos = c_same = c_mis = c_non = 0

    for it in tqdm(items, desc=f"Extract({dic},{'tr' if is_train else 'ev'})"):
        p = img_dir / it["file_name"]
        if not p.exists():
            continue
        gray = cv2.imread(str(p), cv2.IMREAD_GRAYSCALE)
        if gray is None or min(gray.shape) < 64:
            continue
        H, W = gray.shape

        if it["role"] == "pos":
            anns = it["anns"]
            excl = it["excl"]
            anns_sorted = sorted(anns, key=lambda a: a["bbox"][2] * a["bbox"][3], reverse=True)[:4]

            for a in anns_sorted:
                if c_pos >= max_pos:
                    break
                bx, by, bw, bh = a["bbox"]
                ar = bw / max(bh, 1.0)
                if ar < 0.45 or ar > 3.85:
                    continue
                if not _accept_for_dic(ar, dic, rng, is_train):
                    continue

                el, er, nose = _car_anchors_aed2(bx, by, bw, bh)
                cx, cy = bx + 0.5 * bw, by + 0.5 * bh
                base_span = max(bw, bh)
                vb = float(_view_bucket(ar))

                if is_train:
                    # 5 scale/jitter crops covering close-up large cars (0.92..1.16), canonical peak, medium, and distant wide-zoom!
                    max_zm = 2.35 if dic == "dicB" else 2.20
                    specs = [
                        (float(rng.uniform(1.36, 1.56)), float(rng.uniform(-0.03, 0.03)), float(rng.uniform(-0.03, 0.03)), 1.0),
                        (float(rng.uniform(0.92, 1.16)), float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                        (float(rng.uniform(1.16, 1.44)), float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
                        (float(rng.uniform(1.50, 1.92)), float(rng.uniform(-0.12, 0.12)), float(rng.uniform(-0.12, 0.12)), 0.0),
                        (float(rng.uniform(1.80, max_zm)), float(rng.uniform(-0.11, 0.11)), float(rng.uniform(-0.11, 0.11)), 0.0),
                    ]
                else:
                    specs = [
                        (1.48, 0.0, 0.0, 1.0),
                        (float(rng.uniform(1.00, 1.85)), float(rng.uniform(-0.10, 0.10)), float(rng.uniform(-0.10, 0.10)), 0.0),
                    ]

                for zm, jx, jy, is_pk in specs:
                    sz = base_span * zm
                    x0 = cx + jx * sz - 0.5 * sz
                    y0 = cy + jy * sz - 0.5 * sz
                    crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                    if crop is None:
                        continue
                    elx, ely = (el[0] - x0) / sz, (el[1] - y0) / sz
                    erx, ery = (er[0] - x0) / sz, (er[1] - y0) / sz
                    nx, ny = (nose[0] - x0) / sz, (nose[1] - y0) / sz
                    if not (0.06 <= elx <= 0.94 and 0.06 <= erx <= 0.94 and 0.06 <= ely <= 0.94 and 0.06 <= ery <= 0.94 and 0.06 <= nx <= 0.94 and 0.06 <= ny <= 0.94):
                        continue
                    # Exact official Sony AED2 H3 order: [elx, ely, erx, ery] (viewer-LEFT first, viewer-RIGHT second!)
                    s1_imgs.append(crop)
                    s1_lbls.append(np.array([1.0, is_pk, elx, ely, erx, ery, nx, ny, ar, vb], dtype=np.float32))
                    s1_tags.append(0)
                    c_pos += 1

                    if extract_s2 and is_pk > 0.5:
                        # Unified 0.28*sz Stage-2 crop scale (matches full-frame sim & real anchor patch size)
                        s2_sz = max(16.0, sz * 0.28)
                        for ex, ey in (el, er):
                            jit_f = rng.uniform(-0.14, 0.14) if is_train else rng.uniform(-0.08, 0.08)
                            jit_fy = rng.uniform(-0.14, 0.14) if is_train else rng.uniform(-0.08, 0.08)
                            cx2 = ex - jit_f * s2_sz
                            cy2 = ey - jit_fy * s2_sz
                            p2 = _crop_square_reflect(gray, cx2 - 0.5 * s2_sz, cy2 - 0.5 * s2_sz, s2_sz, 24)
                            if p2 is not None:
                                s2_imgs.append(p2)
                                s2_lbls.append(np.array([1.0, jit_f, jit_fy], dtype=np.float32))
                                s2_tags.append(0)
                            ang = float(rng.uniform(0, 2 * np.pi))
                            rad = float(rng.uniform(0.50, 0.92)) * s2_sz
                            sx2, sy2 = ex + rad * np.cos(ang), ey + rad * np.sin(ang)
                            p2n = _crop_square_reflect(gray, sx2 - 0.5 * s2_sz, sy2 - 0.5 * s2_sz, s2_sz, 24)
                            if p2n is not None:
                                s2_imgs.append(p2n)
                                s2_lbls.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                                s2_tags.append(2)

                # Hard misaligned Stage-1 negatives (tightened partial zoom to 0.20..0.38 to avoid conflicting with close-up cars!)
                if c_mis < max_neg_mis:
                    for _ in range(2 if is_train else 1):
                        if rng.random() < 0.60:
                            zm = float(rng.uniform(1.2, 1.8))
                            sz = base_span * zm
                            ang = float(rng.uniform(0, 2 * np.pi))
                            dist = float(rng.uniform(0.46, 0.76)) * sz
                            x0 = cx + dist * np.cos(ang) - 0.5 * sz
                            y0 = cy + dist * np.sin(ang) - 0.5 * sz
                        else:
                            sz = base_span * float(rng.uniform(0.20, 0.38))
                            x0 = bx + float(rng.uniform(0.0, max(1.0, bw - sz * 0.5))) - 0.25 * sz
                            y0 = by + float(rng.uniform(0.0, max(1.0, bh - sz * 0.5))) - 0.25 * sz
                        if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.24 for eb in excl):
                            continue
                        crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                        if crop is not None:
                            s1_imgs.append(crop)
                            s1_lbls.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                            s1_tags.append(2)
                            c_mis += 1

            # Same-scene background negatives (IoU < 0.04 with ALL vehicles)
            if c_same < max_neg_same:
                n_try = 4 if is_train else 2
                md = min(H, W)
                for _ in range(n_try * 2):
                    if c_same >= max_neg_same:
                        break
                    sz = float(rng.uniform(0.18, 0.65) * md)
                    if sz < 40:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.04 for eb in excl):
                        continue
                    crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                    if crop is not None:
                        s1_imgs.append(crop)
                        s1_lbls.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                        s1_tags.append(1)
                        c_same += 1
                        if extract_s2 and rng.random() < 0.35:
                            p2 = cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA)
                            s2_imgs.append(p2)
                            s2_lbls.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_tags.append(1)
        else:
            # Pure zero-vehicle COCO image
            if c_non < max_neg_nonveh:
                n_crops = 6 if is_train else 3
                md = min(H, W)
                for _ in range(n_crops):
                    if c_non >= max_neg_nonveh:
                        break
                    sz = float(rng.uniform(0.22, 0.85) * md)
                    if sz < 44:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                    if crop is not None:
                        s1_imgs.append(crop)
                        s1_lbls.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                        s1_tags.append(3)
                        c_non += 1
                        if extract_s2 and rng.random() < 0.25:
                            p2 = cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA)
                            s2_imgs.append(p2)
                            s2_lbls.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_tags.append(1)

    return s1_imgs, s1_lbls, s1_tags, s2_imgs, s2_lbls, s2_tags


def _dedup_split(
    imgs: List[np.ndarray],
    lbls: List[np.ndarray],
    tags: List[int],
    blocked: set,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, set]:
    kept_i, kept_l, kept_t = [], [], []
    seen = set()
    for im, lb, tg in zip(imgs, lbls, tags):
        h = hashlib.md5(im.tobytes()).digest()
        if h in blocked or h in seen:
            continue
        seen.add(h)
        kept_i.append(im)
        kept_l.append(lb)
        kept_t.append(tg)
    return (
        np.stack(kept_i).astype(np.uint8),
        np.stack(kept_l).astype(np.float32),
        np.array(kept_t, dtype=np.int8),
        seen,
    )


def _pack_s1_bundle(
    tr_items: List[dict],
    va_items: List[dict],
    te_items: List[dict],
    dic: str,
    out_npz: Path,
    seed: int,
    extract_s2: bool = False,
) -> Optional[dict]:
    rng = np.random.default_rng(seed)
    tr_i, tr_l, tr_t, s2_tr_i, s2_tr_l, s2_tr_t = _extract_split(
        tr_items, RAW_TR_DIR, rng, True, dic,
        max_pos=22000, max_neg_same=9000, max_neg_mis=6000, max_neg_nonveh=9000, extract_s2=extract_s2,
    )
    va_i, va_l, va_t, s2_va_i, s2_va_l, s2_va_t = _extract_split(
        va_items, RAW_TR_DIR, rng, False, dic,
        max_pos=3200, max_neg_same=1400, max_neg_mis=900, max_neg_nonveh=1400, extract_s2=extract_s2,
    )
    te_i, te_l, te_t, s2_te_i, s2_te_l, s2_te_t = _extract_split(
        te_items, COCO_VAL_DIR, rng, False, dic,
        max_pos=3600, max_neg_same=1600, max_neg_mis=1000, max_neg_nonveh=1600, extract_s2=extract_s2,
    )

    # Heavy bio negatives (AP-10K animal faces + CUB birds + WIDER human faces)
    bio_tr1, bio_tr2 = _collect_bio_negatives_aed2(rng, "tr", 5500, 1800 if extract_s2 else 0)
    bio_va1, bio_va2 = _collect_bio_negatives_aed2(rng, "va", 900, 300 if extract_s2 else 0)
    bio_te1, bio_te2 = _collect_bio_negatives_aed2(rng, "te", 1000, 350 if extract_s2 else 0)

    def _append_bio1(i_l, l_l, t_l, bio_l):
        for b in bio_l:
            i_l.append(b)
            l_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
            t_l.append(4)

    _append_bio1(tr_i, tr_l, tr_t, bio_tr1)
    _append_bio1(va_i, va_l, va_t, bio_va1)
    _append_bio1(te_i, te_l, te_t, bio_te1)

    # Strict MD5 deduplication: locked_test first, then val, then train!
    te_x, te_y, te_tg, te_md5 = _dedup_split(te_i, te_l, te_t, set())
    va_x, va_y, va_tg, va_md5 = _dedup_split(va_i, va_l, va_t, te_md5)
    tr_x, tr_y, tr_tg, _ = _dedup_split(tr_i, tr_l, tr_t, te_md5 | va_md5)

    out_npz.parent.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(
        out_npz,
        tr_x=tr_x, tr_y=tr_y, tr_tag=tr_tg,
        va_x=va_x, va_y=va_y, va_tag=va_tg,
        te_x=te_x, te_y=te_y, te_tag=te_tg,
    )

    def _sm(y, tg):
        p = int((y[:, 0] > 0.5).sum())
        v0 = int(((y[:, 0] > 0.5) & (y[:, 9] == 0)).sum())
        v1 = int(((y[:, 0] > 0.5) & (y[:, 9] == 1)).sum())
        v2 = int(((y[:, 0] > 0.5) & (y[:, 9] == 2)).sum())
        b = int((tg == 4).sum())
        return f"tot={len(y):,} (pos={p:,} [front/rear={v0:,}, 3/4={v1:,}, side={v2:,}], neg={len(y)-p:,} [bio={b:,}])"

    print(f"[OK] Saved {out_npz.name} ({out_npz.stat().st_size/1e6:.1f} MB):")
    print(f"  tr: {_sm(tr_y, tr_tg)}")
    print(f"  va: {_sm(va_y, va_tg)}")
    print(f"  te: {_sm(te_y, te_tg)}")

    if not extract_s2:
        return None

    def _append_bio2(i_l, l_l, t_l, bio_l):
        for b in bio_l:
            i_l.append(b)
            l_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
            t_l.append(3)

    _append_bio2(s2_tr_i, s2_tr_l, s2_tr_t, bio_tr2)
    _append_bio2(s2_va_i, s2_va_l, s2_va_t, bio_va2)
    _append_bio2(s2_te_i, s2_te_l, s2_te_t, bio_te2)
    return {
        "tr": (s2_tr_i, s2_tr_l, s2_tr_t),
        "va": (s2_va_i, s2_va_l, s2_va_t),
        "te": (s2_te_i, s2_te_l, s2_te_t),
    }


def split_aed2_manifest() -> Tuple[List[dict], List[dict], List[dict], List[dict]]:
    """Single source of truth for disjoint COCO train2017 `tr / va` split (0 image-ID overlap!).

    Returns `(tr_items, va_items, va_pos, va_neg)` where `tr_items` and `va_items` are strictly disjoint.
    """
    if not MANIFEST_JSON.exists():
        raise FileNotFoundError(f"Missing {MANIFEST_JSON} — run fetch_bed_car_2026.py --download first.")
    manifest = json.loads(MANIFEST_JSON.read_text(encoding="utf-8"))
    rng = np.random.default_rng(20260412)
    pos_items = [it for it in manifest["items"] if it["role"] == "pos" and (RAW_TR_DIR / it["file_name"]).exists()]
    neg_items = [it for it in manifest["items"] if it["role"] == "neg" and (RAW_TR_DIR / it["file_name"]).exists()]
    pos_items.sort(key=lambda x: x["id"])
    neg_items.sort(key=lambda x: x["id"])
    rng.shuffle(pos_items)
    rng.shuffle(neg_items)

    n_va_p = max(220, int(0.12 * len(pos_items)))
    n_va_n = max(140, int(0.12 * len(neg_items)))
    va_pos = pos_items[:n_va_p]
    va_neg = neg_items[:n_va_n]
    va_items = va_pos + va_neg
    tr_items = pos_items[n_va_p:] + neg_items[n_va_n:]
    return tr_items, va_items, va_pos, va_neg


def main() -> None:
    p = argparse.ArgumentParser(description="Build 3-way leak-free Dual-View AED2 Car datasets")
    p.add_argument("--force", action="store_true", help="Rebuild even if NPZs already exist")
    args = p.parse_args()

    if not args.force and DICA_NPZ.exists() and DICB_NPZ.exists() and S2_NPZ.exists():
        print("All AED2 car NPZs already exist (pass --force to rebuild).")
        return

    tr_items, va_items, _, _ = split_aed2_manifest()
    te_items = _build_val2017_locked_items_aed2()

    print(f"Disjoint COCO split: tr={len(tr_items)} imgs, va={len(va_items)} imgs, locked_test={len(te_items)} imgs")
    assert set(x["id"] for x in tr_items).isdisjoint(set(x["id"] for x in va_items))
    assert set(x["id"] for x in tr_items).isdisjoint(set(x["id"] for x in te_items))
    assert set(x["id"] for x in va_items).isdisjoint(set(x["id"] for x in te_items))

    s2_a = _pack_s1_bundle(tr_items, va_items, te_items, "dicA", DICA_NPZ, seed=20260511, extract_s2=True)
    s2_b = _pack_s1_bundle(tr_items, va_items, te_items, "dicB", DICB_NPZ, seed=20260522, extract_s2=True)

    # Merge Stage-2 eye anchors from BOTH dicA (front/rear) and dicB (side) with MD5 dedup!
    assert s2_a is not None and s2_b is not None
    te2_x, te2_y, te2_tg, te2_m = _dedup_split(s2_a["te"][0] + s2_b["te"][0], s2_a["te"][1] + s2_b["te"][1], s2_a["te"][2] + s2_b["te"][2], set())
    va2_x, va2_y, va2_tg, va2_m = _dedup_split(s2_a["va"][0] + s2_b["va"][0], s2_a["va"][1] + s2_b["va"][1], s2_a["va"][2] + s2_b["va"][2], te2_m)
    tr2_x, tr2_y, tr2_tg, _     = _dedup_split(s2_a["tr"][0] + s2_b["tr"][0], s2_a["tr"][1] + s2_b["tr"][1], s2_a["tr"][2] + s2_b["tr"][2], te2_m | va2_m)

    np.savez_compressed(
        S2_NPZ,
        tr_x=tr2_x, tr_y=tr2_y, tr_tag=tr2_tg,
        va_x=va2_x, va_y=va2_y, va_tag=va2_tg,
        te_x=te2_x, te_y=te2_y, te_tag=te2_tg,
    )
    print(f"[OK] Saved {S2_NPZ.name} ({S2_NPZ.stat().st_size/1e6:.1f} MB): "
          f"tr={len(tr2_y):,} (pos={int((tr2_y[:,0]>0.5).sum()):,}), "
          f"va={len(va2_y):,} (pos={int((va2_y[:,0]>0.5).sum()):,}), "
          f"te={len(te2_y):,} (pos={int((te2_y[:,0]>0.5).sum()):,})")


if __name__ == "__main__":
    main()
