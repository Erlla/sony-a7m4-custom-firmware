"""Fetch & prepare 3-way leak-free 2026 multi-angle Car/Vehicle dataset for SA07 BED slot.

Sources (100% disjoint image IDs across train / val / locked_test):
  - Positive cars & trucks (all angles: front, 3/4, rear, side, close/distant):
      * train / val: selected COCO train2017 car & truck images (annotations read from
        local `annotations_trainval2017.zip`, JPEGs fetched once to `data/bed_car/raw/`).
      * locked_test: 100% of local COCO val2017 car & truck images (zero overlap!).
  - Hard negatives (critical for 40-scale full-frame sliding-window Bird AF):
      * Same-scene road/building/tree/sky crops (IoU < 0.08 with all vehicles).
      * Misaligned / partial-edge / zoomed-wheel hard negatives (sharp NMS peaks).
      * Non-vehicle COCO street/indoor/pedestrian/bicycle scenes.
      * Cross-domain local birds (CUB-200), animals (AP-10K), and faces (WIDER/LaPa)
        so fine-tuning from official bed_dic1 completely suppresses bird/face locks.

Exports:
  - `data/bed_car/processed/bed_car_s1_2026.npz`: Stage-1 64x64 crops + keypoints
    (erx, ery, elx, ely, nx, ny) + neg category tags.
  - `data/bed_car/processed/bed_car_s2_2026.npz`: Stage-2 24x24 crops around car
    left/right eye anchors for OV8 (`bed_dic2.bin[0x06334:]`) FA/FB QAT training.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import zipfile
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import cv2
import numpy as np
import requests
from tqdm import tqdm

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import DATA_DIR  # noqa: E402

CAR_ROOT = DATA_DIR / "bed_car"
RAW_TR_DIR = CAR_ROOT / "raw" / "coco_train2017_sub"
MANIFEST_JSON = CAR_ROOT / "raw" / "coco_train2017_manifest.json"
PROC_DIR = CAR_ROOT / "processed"
S1_NPZ = PROC_DIR / "bed_car_s1_2026.npz"
S2_NPZ = PROC_DIR / "bed_car_s2_2026.npz"

COCO_ANN_ZIP = DATA_DIR / "pdn" / "raw" / "annotations_trainval2017.zip"
COCO_VAL_DIR = DATA_DIR / "pdn" / "raw" / "val2017"
CUB_DIR = DATA_DIR / "bed" / "raw" / "cub200" / "CUB_200_2011"
AP10K_IMG_DIR = DATA_DIR / "aed2" / "raw" / "ap10k" / "data"
WIDER_VAL_DIR = DATA_DIR / "pdn" / "raw" / "wider_face" / "WIDER_val" / "images"

# COCO category IDs: 3=car, 6=bus, 8=truck
CAT_CAR = 3
CAT_BUS = 6
CAT_TRUCK = 8
VEH_EXCLUDE_CATS = {CAT_CAR, CAT_BUS, CAT_TRUCK}


def _load_coco_ann_from_zip(member: str) -> dict:
    with zipfile.ZipFile(COCO_ANN_ZIP, "r") as z:
        return json.loads(z.read(member))


def _select_train2017_subset(n_car_imgs: int = 3800, n_truck_imgs: int = 700, n_neg_imgs: int = 1500) -> dict:
    d = _load_coco_ann_from_zip("annotations/instances_train2017.json")
    img_by_id = {im["id"]: im for im in d["images"]}
    veh_anns: Dict[int, List[dict]] = {}
    all_veh_ids = set()
    car_only_ids = []
    truck_only_ids = []

    for a in d["annotations"]:
        cid = a["category_id"]
        if cid in VEH_EXCLUDE_CATS:
            all_veh_ids.add(a["image_id"])
        if cid in (CAT_CAR, CAT_TRUCK) and not a.get("iscrowd", 0):
            x, y, w, h = a["bbox"]
            if w >= 46 and h >= 34 and w * h >= 2000:
                veh_anns.setdefault(a["image_id"], []).append(
                    {"cat": cid, "bbox": [float(x), float(y), float(w), float(h)]}
                )

    # Also store ALL vehicle boxes (even small/bus) for clean negative exclusion
    excl_boxes: Dict[int, List[List[float]]] = {}
    for a in d["annotations"]:
        if a["category_id"] in VEH_EXCLUDE_CATS:
            excl_boxes.setdefault(a["image_id"], []).append([float(v) for v in a["bbox"]])

    for iid, anns in veh_anns.items():
        has_car = any(a["cat"] == CAT_CAR for a in anns)
        if has_car:
            car_only_ids.append(iid)
        else:
            truck_only_ids.append(iid)

    rng = np.random.default_rng(20260410)
    car_only_ids.sort()
    truck_only_ids.sort()
    rng.shuffle(car_only_ids)
    rng.shuffle(truck_only_ids)

    sel_pos = car_only_ids[:n_car_imgs] + truck_only_ids[:n_truck_imgs]
    neg_pool = sorted(iid for iid in img_by_id if iid not in all_veh_ids)
    rng.shuffle(neg_pool)
    sel_neg = neg_pool[:n_neg_imgs]

    items = []
    for iid in sel_pos:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "url": im["coco_url"],
            "role": "pos",
            "anns": veh_anns[iid],
            "excl": excl_boxes.get(iid, []),
        })
    for iid in sel_neg:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "url": im["coco_url"],
            "role": "neg",
            "anns": [],
            "excl": [],
        })
    return {"items": items, "n_pos": len(sel_pos), "n_neg": len(sel_neg)}


def _download_one(session: requests.Session, item: dict, out_dir: Path) -> Tuple[int, bool]:
    dst = out_dir / item["file_name"]
    if dst.exists() and dst.stat().st_size > 2048:
        return item["id"], True
    url = item["url"]
    tmp = dst.with_suffix(".tmp")
    for _ in range(3):
        try:
            r = session.get(url, timeout=15)
            if r.status_code == 200 and len(r.content) > 2048 and r.content[:2] == b"\xff\xd8":
                tmp.write_bytes(r.content)
                tmp.replace(dst)
                return item["id"], True
        except Exception:
            pass
    if tmp.exists():
        tmp.unlink(missing_ok=True)
    return item["id"], False


def cmd_download(n_car: int, n_truck: int, n_neg: int, workers: int) -> None:
    RAW_TR_DIR.mkdir(parents=True, exist_ok=True)
    if MANIFEST_JSON.exists():
        manifest = json.loads(MANIFEST_JSON.read_text(encoding="utf-8"))
        print(f"Loaded existing manifest: {manifest['n_pos']} pos + {manifest['n_neg']} neg images")
    else:
        print("Selecting stratified COCO train2017 car/truck + non-vehicle subset...")
        manifest = _select_train2017_subset(n_car, n_truck, n_neg)
        MANIFEST_JSON.write_text(json.dumps(manifest), encoding="utf-8")
        print(f"Saved manifest: {manifest['n_pos']} pos + {manifest['n_neg']} neg images")

    items = manifest["items"]
    need = [it for it in items if not ((RAW_TR_DIR / it["file_name"]).exists() and (RAW_TR_DIR / it["file_name"]).stat().st_size > 2048)]
    print(f"Downloading {len(need)}/{len(items)} JPEGs into {RAW_TR_DIR} ({workers} threads)...")
    if not need:
        print("All manifest JPEGs already present.")
        return

    ok_cnt = 0
    fail_cnt = 0
    adapter = requests.adapters.HTTPAdapter(pool_connections=workers, pool_maxsize=workers * 2)
    sess = requests.Session()
    sess.mount("http://", adapter)
    sess.mount("https://", adapter)

    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_download_one, sess, it, RAW_TR_DIR) for it in need]
        for fut in tqdm(as_completed(futs), total=len(futs), desc="COCO train2017"):
            _, ok = fut.result()
            if ok:
                ok_cnt += 1
            else:
                fail_cnt += 1
    print(f"Download finished: ok={ok_cnt}, failed={fail_cnt}, total_on_disk={len(list(RAW_TR_DIR.glob('*.jpg')))}")


def _box_iou_xywh(a: Tuple[float, float, float, float], b: List[float]) -> float:
    ax1, ay1, aw, ah = a
    bx1, by1, bw, bh = b
    ax2, ay2 = ax1 + aw, ay1 + ah
    bx2, by2 = bx1 + bw, by1 + bh
    ix1, iy1 = max(ax1, bx1), max(ay1, by1)
    ix2, iy2 = min(ax2, bx2), min(ay2, by2)
    iw, ih = max(0.0, ix2 - ix1), max(0.0, iy2 - iy1)
    inter = iw * ih
    if inter <= 0.0:
        return 0.0
    return inter / max(aw * ah + bw * bh - inter, 1e-6)


def _crop_square_reflect(gray: np.ndarray, x0: float, y0: float, sz: float, out_sz: int) -> Optional[np.ndarray]:
    H, W = gray.shape
    ix0, iy0 = int(round(x0)), int(round(y0))
    isz = int(round(sz))
    if isz < 12:
        return None
    # Allow minor out-of-bounds via border replicate (up to 15% of window)
    if ix0 < -int(0.15 * isz) or iy0 < -int(0.15 * isz) or ix0 + isz > W + int(0.15 * isz) or iy0 + isz > H + int(0.15 * isz):
        return None
    pad_l = max(0, -ix0)
    pad_t = max(0, -iy0)
    pad_r = max(0, ix0 + isz - W)
    pad_b = max(0, iy0 + isz - H)
    patch = gray[max(0, iy0) : min(H, iy0 + isz), max(0, ix0) : min(W, ix0 + isz)]
    if patch.size == 0:
        return None
    if pad_l or pad_t or pad_r or pad_b:
        patch = cv2.copyMakeBorder(patch, pad_t, pad_b, pad_l, pad_r, cv2.BORDER_REPLICATE)
    interp = cv2.INTER_AREA if patch.shape[0] >= out_sz else cv2.INTER_LINEAR
    return cv2.resize(patch, (out_sz, out_sz), interpolation=interp)


def _car_anchors(bx: float, by: float, bw: float, bh: float) -> Tuple[Tuple[float, float], Tuple[float, float], Tuple[float, float]]:
    """Canonical 360-degree viewer-space car anchors matching Sony BED geometry:
      el = viewer-left anchor  (left headlight / taillight / front body corner)
      er = viewer-right anchor (right headlight / taillight / rear body corner)
      nose = center anchor     (windshield / grille / cabin center)
    Satisfies elx < erx and dist(el, nose) == dist(er, nose) (symmetry=1.0 for Bed::DisplayEyeCalculator).
    """
    cx, cy = bx + 0.5 * bw, by + 0.5 * bh
    el = (cx - 0.24 * bw, cy + 0.02 * bh)
    er = (cx + 0.24 * bw, cy + 0.02 * bh)
    nose = (cx, cy - 0.06 * bh)
    return el, er, nose


def _extract_from_coco_items(
    items: List[dict],
    img_dir: Path,
    rng: np.random.Generator,
    is_train: bool,
    max_pos: int,
    max_neg_same: int,
    max_neg_mis: int,
    max_neg_nonveh: int,
) -> Tuple[List[np.ndarray], List[np.ndarray], List[int], List[np.ndarray], List[np.ndarray], List[int]]:
    """Extract Stage-1 (64x64) and Stage-2 (24x24) crops from a disjoint list of COCO items.

    Stage-1 label vector per sample (float32, len=8):
      [is_car, is_peak, erx, ery, elx, ely, nx, ny]
    Stage-1 neg_tag (int): 0=pos, 1=same_scene_bg, 2=hard_misaligned, 3=non_veh_coco, 4=bio_bird_animal_face
    Stage-2 label vector per sample (float32, len=3):
      [is_eye_pos, dx_norm_9px, dy_norm_9px]  (dx, dy in [-0.5, 0.5] relative to 9px patch -> shift in px / 9.0)
    Stage-2 neg_tag (int): 0=pos, 1=bg, 2=shifted_car, 3=bio
    """
    s1_imgs: List[np.ndarray] = []
    s1_lbls: List[np.ndarray] = []
    s1_tags: List[int] = []

    s2_imgs: List[np.ndarray] = []
    s2_lbls: List[np.ndarray] = []
    s2_tags: List[int] = []

    c_pos = c_same = c_mis = c_non = 0

    for it in tqdm(items, desc=f"Extract({'tr' if is_train else 'ev'})"):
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
            # Sort largest cars first, cap per image so crowded parking lots don't dominate
            anns_sorted = sorted(anns, key=lambda a: a["bbox"][2] * a["bbox"][3], reverse=True)[:4]

            for a in anns_sorted:
                if c_pos >= max_pos:
                    break
                bx, by, bw, bh = a["bbox"]
                # Skip extreme aspect ratio slivers (partially cut off edge of image)
                ar = bw / max(bh, 1.0)
                if ar < 0.45 or ar > 3.8:
                    continue
                el, er, nose = _car_anchors(bx, by, bw, bh)
                cx, cy = bx + 0.5 * bw, by + 0.5 * bh
                base_span = max(bw, bh)

                if is_train:
                    specs = [
                        (float(rng.uniform(1.38, 1.56)), float(rng.uniform(-0.03, 0.03)), float(rng.uniform(-0.03, 0.03)), 1.0),
                        (float(rng.uniform(1.18, 1.85)), float(rng.uniform(-0.13, 0.13)), float(rng.uniform(-0.13, 0.13)), 0.0),
                        (float(rng.uniform(1.60, 2.20)), float(rng.uniform(-0.10, 0.10)), float(rng.uniform(-0.10, 0.10)), 0.0),
                    ]
                else:
                    specs = [
                        (1.48, 0.0, 0.0, 1.0),
                        (float(rng.uniform(1.28, 1.80)), float(rng.uniform(-0.10, 0.10)), float(rng.uniform(-0.10, 0.10)), 0.0),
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
                    if not (0.08 <= elx <= 0.92 and 0.08 <= erx <= 0.92 and 0.08 <= ely <= 0.92 and 0.08 <= ery <= 0.92 and 0.08 <= nx <= 0.92 and 0.08 <= ny <= 0.92):
                        continue
                    s1_imgs.append(crop)
                    s1_lbls.append(np.array([1.0, is_pk, erx, ery, elx, ely, nx, ny], dtype=np.float32))
                    s1_tags.append(0)
                    c_pos += 1

                    # Stage-2 24x24 eye crops ONLY from peak crop (to avoid duplicate s2 patches)
                    if is_pk > 0.5:
                        # OV8 Stage-2 crop size is ~0.375 * stage1_sz (24/64 of stage1 ROI!)
                        s2_sz = max(18.0, sz * 0.375)
                        for ex, ey in (el, er):
                            # Positive centered + mild shift for FB (dx, dy) offset learning
                            jit_f = rng.uniform(-0.14, 0.14) if is_train else rng.uniform(-0.08, 0.08)
                            jit_fy = rng.uniform(-0.14, 0.14) if is_train else rng.uniform(-0.08, 0.08)
                            cx2 = ex - jit_f * s2_sz
                            cy2 = ey - jit_fy * s2_sz
                            p2 = _crop_square_reflect(gray, cx2 - 0.5 * s2_sz, cy2 - 0.5 * s2_sz, s2_sz, 24)
                            if p2 is not None:
                                # Target FB offset: true eye pos relative to crop center in normalized [-0.5, 0.5]
                                s2_imgs.append(p2)
                                s2_lbls.append(np.array([1.0, jit_f, jit_fy], dtype=np.float32))
                                s2_tags.append(0)
                            # Shifted hard negative (off-anchor by 0.45..0.85 * s2_sz)
                            ang = float(rng.uniform(0, 2 * np.pi))
                            rad = float(rng.uniform(0.48, 0.90)) * s2_sz
                            sx2, sy2 = ex + rad * np.cos(ang), ey + rad * np.sin(ang)
                            p2n = _crop_square_reflect(gray, sx2 - 0.5 * s2_sz, sy2 - 0.5 * s2_sz, s2_sz, 24)
                            if p2n is not None:
                                s2_imgs.append(p2n)
                                s2_lbls.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                                s2_tags.append(2)

                # Hard misaligned Stage-1 negatives around this car
                if c_mis < max_neg_mis:
                    for _ in range(2 if is_train else 1):
                        if rng.random() < 0.55:
                            # Off-center shift (car pushed to edge of 64x64 window)
                            zm = float(rng.uniform(1.2, 1.8))
                            sz = base_span * zm
                            ang = float(rng.uniform(0, 2 * np.pi))
                            dist = float(rng.uniform(0.42, 0.72)) * sz
                            x0 = cx + dist * np.cos(ang) - 0.5 * sz
                            y0 = cy + dist * np.sin(ang) - 0.5 * sz
                        else:
                            # Zoomed too tight (single wheel / bumper / door patch)
                            sz = base_span * float(rng.uniform(0.32, 0.55))
                            x0 = bx + float(rng.uniform(0.0, max(1.0, bw - sz * 0.5))) - 0.25 * sz
                            y0 = by + float(rng.uniform(0.0, max(1.0, bh - sz * 0.5))) - 0.25 * sz
                        # Ensure misaligned crop doesn't accidentally center another car!
                        if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.30 for eb in excl):
                            continue
                        crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                        if crop is not None:
                            s1_imgs.append(crop)
                            s1_lbls.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5], dtype=np.float32))
                            s1_tags.append(2)
                            c_mis += 1

            # Same-scene background negatives (roads, sky, trees, buildings; IoU < 0.05 with ALL vehicles)
            if c_same < max_neg_same:
                n_try = 4 if is_train else 2
                got = 0
                for _ in range(n_try * 4):
                    if got >= n_try or c_same >= max_neg_same:
                        break
                    sz = float(rng.integers(48, max(64, int(min(H, W) * 0.75)) + 1))
                    x0 = float(rng.integers(0, max(1, W - int(sz)) + 1))
                    y0 = float(rng.integers(0, max(1, H - int(sz)) + 1))
                    if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.05 for eb in excl):
                        continue
                    crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                    if crop is not None:
                        s1_imgs.append(crop)
                        s1_lbls.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5], dtype=np.float32))
                        s1_tags.append(1)
                        c_same += 1
                        got += 1
                        if got == 1:
                            p2b = _crop_square_reflect(gray, x0 + 0.25 * sz, y0 + 0.25 * sz, max(18.0, sz * 0.4), 24)
                            if p2b is not None:
                                s2_imgs.append(p2b)
                                s2_lbls.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                                s2_tags.append(1)

        else:
            # Non-vehicle COCO image
            if c_non >= max_neg_nonveh:
                continue
            n_crops = 5 if is_train else 2
            for k in range(n_crops):
                if c_non >= max_neg_nonveh:
                    break
                sz = float(rng.integers(48, max(64, min(H, W)) + 1))
                x0 = float(rng.integers(0, max(1, W - int(sz)) + 1))
                y0 = float(rng.integers(0, max(1, H - int(sz)) + 1))
                crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                if crop is not None:
                    s1_imgs.append(crop)
                    s1_lbls.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5], dtype=np.float32))
                    s1_tags.append(3)
                    c_non += 1
                    if k < 2:
                        p2b = _crop_square_reflect(gray, x0 + 0.25 * sz, y0 + 0.25 * sz, max(18.0, sz * 0.4), 24)
                        if p2b is not None:
                            s2_imgs.append(p2b)
                            s2_lbls.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_tags.append(1)

    return s1_imgs, s1_lbls, s1_tags, s2_imgs, s2_lbls, s2_tags


def _extract_bio_hard_negatives(
    split: str, rng: np.random.Generator, max_birds: int, max_animals: int, max_faces: int
) -> Tuple[List[np.ndarray], List[np.ndarray], List[int], List[np.ndarray], List[np.ndarray], List[int]]:
    """Extract CUB-200 bird heads, AP-10K animals, and WIDER FACE human scenes as negative distractors.
    Split strictly by official train/test or deterministic image-path hash so 0 overlap across tr/va/te!
    """
    s1_i, s1_l, s1_t = [], [], []
    s2_i, s2_l, s2_t = [], [], []

    # 1) CUB-200 bird heads (critical to erase official bird weights!)
    if CUB_DIR.exists():
        split_map = {int(l.split()[0]): int(l.split()[1]) for l in (CUB_DIR / "train_test_split.txt").read_text().splitlines()}
        imgs = {int(l.split()[0]): CUB_DIR / "images" / l.split()[1] for l in (CUB_DIR / "images.txt").read_text().splitlines()}
        parts: Dict[int, Dict[int, Tuple[float, float]]] = {}
        for l in (CUB_DIR / "parts" / "part_locs.txt").read_text().splitlines():
            iid, pid, x, y, vis = l.split()
            if int(vis) == 1:
                parts.setdefault(int(iid), {})[int(pid)] = (float(x), float(y))

        cand_ids = []
        for iid in sorted(imgs):
            is_off_tr = split_map.get(iid, 1) == 1
            if split == "te" and not is_off_tr:
                cand_ids.append(iid)
            elif split == "tr" and is_off_tr and (iid % 8 != 0):
                cand_ids.append(iid)
            elif split == "va" and is_off_tr and (iid % 8 == 0):
                cand_ids.append(iid)
        rng.shuffle(cand_ids)
        cnt = 0
        for iid in cand_ids:
            if cnt >= max_birds:
                break
            pt = parts.get(iid, {})
            hpts = [pt[k] for k in (2, 5, 6, 7, 11, 15) if k in pt]
            if len(hpts) < 3:
                continue
            gray = cv2.imread(str(imgs[iid]), cv2.IMREAD_GRAYSCALE)
            if gray is None:
                continue
            xs = [q[0] for q in hpts]; ys = [q[1] for q in hpts]
            cx, cy = 0.5 * (min(xs) + max(xs)), 0.5 * (min(ys) + max(ys))
            span = max(max(xs) - min(xs), max(ys) - min(ys), 24.0)
            sz = span * float(rng.uniform(1.8, 3.0))
            crop = _crop_square_reflect(gray, cx - 0.5 * sz, cy - 0.5 * sz, sz, 64)
            if crop is not None:
                s1_i.append(crop)
                s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5], dtype=np.float32))
                s1_t.append(4)
                cnt += 1
                # Also bird eye crop for Stage-2 negative!
                for ek in (7, 11):
                    if ek in pt:
                        p2 = _crop_square_reflect(gray, pt[ek][0] - 0.18 * sz, pt[ek][1] - 0.18 * sz, max(18.0, 0.36 * sz), 24)
                        if p2 is not None:
                            s2_i.append(p2)
                            s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_t.append(3)
                        break

    # 2) AP-10K animal crops
    if AP10K_IMG_DIR.exists() and max_animals > 0:
        all_ap = sorted(AP10K_IMG_DIR.glob("*.jpg"))
        sel = []
        for idx, p in enumerate(all_ap):
            m = idx % 10
            if (split == "te" and m == 9) or (split == "va" and m == 8) or (split == "tr" and m < 8):
                sel.append(p)
        rng.shuffle(sel)
        cnt = 0
        for p in sel:
            if cnt >= max_animals:
                break
            gray = cv2.imread(str(p), cv2.IMREAD_GRAYSCALE)
            if gray is None or min(gray.shape) < 64:
                continue
            H, W = gray.shape
            sz = float(rng.integers(64, min(H, W) + 1))
            x0 = float(rng.integers(0, max(1, W - int(sz)) + 1))
            y0 = float(rng.integers(0, max(1, H - int(sz)) + 1))
            crop = _crop_square_reflect(gray, x0, y0, sz, 64)
            if crop is not None:
                s1_i.append(crop)
                s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5], dtype=np.float32))
                s1_t.append(4)
                cnt += 1

    # 3) WIDER FACE human/crowd crops
    if WIDER_VAL_DIR.exists() and max_faces > 0:
        all_w = sorted(WIDER_VAL_DIR.rglob("*.jpg"))
        sel = []
        for idx, p in enumerate(all_w):
            m = idx % 10
            if (split == "te" and m == 9) or (split == "va" and m == 8) or (split == "tr" and m < 8):
                sel.append(p)
        rng.shuffle(sel)
        cnt = 0
        for p in sel:
            if cnt >= max_faces:
                break
            gray = cv2.imread(str(p), cv2.IMREAD_GRAYSCALE)
            if gray is None or min(gray.shape) < 64:
                continue
            H, W = gray.shape
            sz = float(rng.integers(64, min(H, W) + 1))
            x0 = float(rng.integers(0, max(1, W - int(sz)) + 1))
            y0 = float(rng.integers(0, max(1, H - int(sz)) + 1))
            crop = _crop_square_reflect(gray, x0, y0, sz, 64)
            if crop is not None:
                s1_i.append(crop)
                s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5], dtype=np.float32))
                s1_t.append(4)
                cnt += 1

    return s1_i, s1_l, s1_t, s2_i, s2_l, s2_t


def _build_val2017_locked_items() -> List[dict]:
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
        if cid in (CAT_CAR, CAT_TRUCK) and not a.get("iscrowd", 0):
            x, y, w, h = a["bbox"]
            if w >= 46 and h >= 34 and w * h >= 2000:
                veh_anns.setdefault(a["image_id"], []).append(
                    {"cat": cid, "bbox": [float(x), float(y), float(w), float(h)]}
                )
    items = []
    for iid in sorted(veh_anns):
        im = img_by_id[iid]
        items.append({"id": iid, "file_name": im["file_name"], "role": "pos", "anns": veh_anns[iid], "excl": excl_boxes.get(iid, [])})
    rng = np.random.default_rng(202699)
    neg_ids = sorted(iid for iid in img_by_id if iid not in all_veh_ids)
    rng.shuffle(neg_ids)
    for iid in neg_ids[:600]:
        im = img_by_id[iid]
        items.append({"id": iid, "file_name": im["file_name"], "role": "neg", "anns": [], "excl": []})
    return items


def _dedup_against(imgs: List[np.ndarray], lbls: List[np.ndarray], tags: List[int], forbidden_md5: set) -> Tuple[np.ndarray, np.ndarray, np.ndarray, set]:
    keep_i, keep_l, keep_t = [], [], []
    seen = set()
    for im, lb, tg in zip(imgs, lbls, tags):
        h = hashlib.md5(im.tobytes()).digest()
        if h in forbidden_md5 or h in seen:
            continue
        seen.add(h)
        keep_i.append(im)
        keep_l.append(lb)
        keep_t.append(tg)
    return (
        np.stack(keep_i).astype(np.uint8),
        np.stack(keep_l).astype(np.float32),
        np.array(keep_t, dtype=np.int32),
        seen,
    )


def cmd_prepare() -> None:
    if not MANIFEST_JSON.exists():
        raise SystemExit("Run `download` first!")
    PROC_DIR.mkdir(parents=True, exist_ok=True)
    manifest = json.loads(MANIFEST_JSON.read_text(encoding="utf-8"))
    rng = np.random.default_rng(20260412)

    # Disjoint 88% train / 12% val split of COCO train2017 downloaded items by image ID
    pos_items = [it for it in manifest["items"] if it["role"] == "pos" and (RAW_TR_DIR / it["file_name"]).exists()]
    neg_items = [it for it in manifest["items"] if it["role"] == "neg" and (RAW_TR_DIR / it["file_name"]).exists()]
    pos_items.sort(key=lambda x: x["id"])
    neg_items.sort(key=lambda x: x["id"])
    rng.shuffle(pos_items)
    rng.shuffle(neg_items)

    n_va_p = max(200, int(0.12 * len(pos_items)))
    n_va_n = max(120, int(0.12 * len(neg_items)))
    va_items = pos_items[:n_va_p] + neg_items[:n_va_n]
    tr_items = pos_items[n_va_p:] + neg_items[n_va_n:]
    te_items = _build_val2017_locked_items()
    print(f"Disjoint COCO items: train={len(tr_items)} (pos={len(pos_items)-n_va_p}), val={len(va_items)} (pos={n_va_p}), locked_test={len(te_items)}")

    # Extract locked_test FIRST so its MD5s are strictly forbidden in val & train!
    te_s1_i, te_s1_l, te_s1_t, te_s2_i, te_s2_l, te_s2_t = _extract_from_coco_items(
        te_items, COCO_VAL_DIR, rng, is_train=False, max_pos=2500, max_neg_same=1000, max_neg_mis=800, max_neg_nonveh=1000
    )
    b1_i, b1_l, b1_t, b2_i, b2_l, b2_t = _extract_bio_hard_negatives("te", rng, 600, 300, 300)
    te_s1_i += b1_i; te_s1_l += b1_l; te_s1_t += b1_t
    te_s2_i += b2_i; te_s2_l += b2_l; te_s2_t += b2_t
    te_x1, te_y1, te_t1, te_h1 = _dedup_against(te_s1_i, te_s1_l, te_s1_t, set())
    te_x2, te_y2, te_t2, te_h2 = _dedup_against(te_s2_i, te_s2_l, te_s2_t, set())

    # Val
    va_s1_i, va_s1_l, va_s1_t, va_s2_i, va_s2_l, va_s2_t = _extract_from_coco_items(
        va_items, RAW_TR_DIR, rng, is_train=False, max_pos=2500, max_neg_same=1000, max_neg_mis=800, max_neg_nonveh=1000
    )
    b1_i, b1_l, b1_t, b2_i, b2_l, b2_t = _extract_bio_hard_negatives("va", rng, 500, 250, 250)
    va_s1_i += b1_i; va_s1_l += b1_l; va_s1_t += b1_t
    va_s2_i += b2_i; va_s2_l += b2_l; va_s2_t += b2_t
    va_x1, va_y1, va_t1, va_h1 = _dedup_against(va_s1_i, va_s1_l, va_s1_t, te_h1)
    va_x2, va_y2, va_t2, va_h2 = _dedup_against(va_s2_i, va_s2_l, va_s2_t, te_h2)

    # Train
    tr_s1_i, tr_s1_l, tr_s1_t, tr_s2_i, tr_s2_l, tr_s2_t = _extract_from_coco_items(
        tr_items, RAW_TR_DIR, rng, is_train=True, max_pos=24000, max_neg_same=14000, max_neg_mis=10000, max_neg_nonveh=10000
    )
    b1_i, b1_l, b1_t, b2_i, b2_l, b2_t = _extract_bio_hard_negatives("tr", rng, 4500, 2500, 2500)
    tr_s1_i += b1_i; tr_s1_l += b1_l; tr_s1_t += b1_t
    tr_s2_i += b2_i; tr_s2_l += b2_l; tr_s2_t += b2_t
    tr_x1, tr_y1, tr_t1, tr_h1 = _dedup_against(tr_s1_i, tr_s1_l, tr_s1_t, te_h1 | va_h1)
    tr_x2, tr_y2, tr_t2, tr_h2 = _dedup_against(tr_s2_i, tr_s2_l, tr_s2_t, te_h2 | va_h2)

    assert len(tr_h1 & va_h1) == 0 and len(tr_h1 & te_h1) == 0 and len(va_h1 & te_h1) == 0
    assert len(tr_h2 & va_h2) == 0 and len(tr_h2 & te_h2) == 0 and len(va_h2 & te_h2) == 0

    np.savez_compressed(
        S1_NPZ,
        tr_x=tr_x1, tr_y=tr_y1, tr_tag=tr_t1,
        va_x=va_x1, va_y=va_y1, va_tag=va_t1,
        te_x=te_x1, te_y=te_y1, te_tag=te_t1,
    )
    np.savez_compressed(
        S2_NPZ,
        tr_x=tr_x2, tr_y=tr_y2, tr_tag=tr_t2,
        va_x=va_x2, va_y=va_y2, va_tag=va_t2,
        te_x=te_x2, te_y=te_y2, te_tag=te_t2,
    )
    print(f"\nSaved Stage-1 NPZ -> {S1_NPZ}")
    for nm, y, tg in [("tr", tr_y1, tr_t1), ("va", va_y1, va_t1), ("te", te_y1, te_t1)]:
        bc = np.bincount(tg, minlength=5)
        print(f"  S1 {nm}: total={len(y):6d} (pos={bc[0]}, same_bg={bc[1]}, mis={bc[2]}, nonveh={bc[3]}, bio={bc[4]})")
    print(f"Saved Stage-2 NPZ -> {S2_NPZ}")
    for nm, y, tg in [("tr", tr_y2, tr_t2), ("va", va_y2, va_t2), ("te", te_y2, te_t2)]:
        bc = np.bincount(tg, minlength=4)
        print(f"  S2 {nm}: total={len(y):6d} (pos={bc[0]}, bg={bc[1]}, shifted={bc[2]}, bio={bc[3]})")


def main() -> None:
    p = argparse.ArgumentParser(description="Fetch & build 3-way leak-free 2026 Car AF dataset for SA07 BED")
    sub = p.add_subparsers(dest="cmd", required=True)
    pd = sub.add_parser("download")
    pd.add_argument("--n-car", type=int, default=3800)
    pd.add_argument("--n-truck", type=int, default=700)
    pd.add_argument("--n-neg", type=int, default=1500)
    pd.add_argument("--workers", type=int, default=32)
    sub.add_parser("prepare")
    args = p.parse_args()
    if args.cmd == "download":
        cmd_download(args.n_car, args.n_truck, args.n_neg, args.workers)
    else:
        cmd_prepare()


if __name__ == "__main__":
    main()
