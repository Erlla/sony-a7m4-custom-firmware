"""Fetch & prepare 3-way leak-free 2026 Dual-View + Sky/Twilight-Hardened Airplane dataset
for Sony ILCE-7M4 v6.02 SA_AED2_SA07 (Animal Eye AF v2 — Dual-Dictionary dicA + dicB + OV9).

Domain-tailored design for Airplane AF (based on COCO train2017/val2017 real AR statistics:
  train2017: 2,818 imgs / 4,306 anns, AR q10/q25/q50/q75/q90 = [1.18, 1.70, 2.49, 3.20, 3.86]):
  1. `aed2_airplane_dica_2026.npz` (`dicA`, mode=2, 3 SA cores in ALL / 1 core in RELIABLE):
       - Primary positives: Compact / Front / Approach / Climbing / Banking / 3/4 airplanes
         (`0.42 <= bw/bh <= 2.45`) + 38% smooth overlap on wider 3/4 views (`2.45 < bw/bh <= 3.15`).
  2. `aed2_airplane_dicb_2026.npz` (`dicB`, mode=3, 2 SA cores in ALL / 1 core in RELIABLE):
       - Primary positives: Side-profile / Cruise / Wide-wingspan / Takeoff-landing airplanes
         (`2.05 <= bw/bh <= 5.60`) + 38% smooth overlap on compact 3/4 views (`1.35 <= bw/bh < 2.05`).
  3. `aed2_airplane_s2_2026.npz` (`OV9 Stage-2` 24x24 -> 9x9 eye/anchor refiner):
       - Left/right fuselage/wing-root/cockpit anchor patches (`0.28 * sz`) across ALL views.

Hard-negative & anti-false-positive guarantees:
  - Strictly disjoint image IDs across `tr / va / te (locked_test)`:
      * `tr` / `va`: stratified 88% / 12% split of COCO `train2017` airplanes + sky bird/kite + general zero-airplane scenes.
      * `te` (`locked_test`): 100% disjoint local COCO `val2017` airplanes + val2017 birds/kites + general scenes
        + AP-10K val animals + CUB test birds + WIDER val faces.
  - Exact MD5 crop deduplication across `te -> va -> tr` (0 byte-identical overlap).
  - Heavy sky distractor suppression: dedicated COCO `bird` (16) + `kite` (38) zero-airplane images + CUB-200 birds,
    plus AP-10K animal faces (wipes official `aed2_dic1/dic2` animal priors) and WIDER human faces.
  - Viewer-space 3-anchor geometry strictly matching verified official Sony AED2 OV8 H3/H5:
      * H3[0..1] = `el` (viewer-LEFT fuselage/wing-root anchor, x < 0.5)  <-> H1 (`l_score`)
      * H3[2..3] = `er` (viewer-RIGHT fuselage/wing-root anchor, x > 0.5) <-> H2 (`r_score`)
      * H5[0..1] = `nose` (center fuselage/cockpit anchor)
      * Includes gentle +-14 deg banking rotation crops with exact rotated `(el, er, nose)` (`elx < erx`).

Label format (Stage-1, float32, len=10):
  [is_airplane, is_peak, elx, ely, erx, ery, nx, ny, aspect_ratio, view_id]
Neg tags (int8):
  0 = pos airplane, 1 = same_scene_bg (sky/runway/airport), 2 = hard_misaligned,
  3 = non_airplane_coco (sky birds/kites + general scenes), 4 = bio (AP-10K animal / CUB bird / WIDER face)
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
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

from datasets.fetch_bed_car_2026 import (  # noqa: E402
    COCO_ANN_ZIP,
    COCO_VAL_DIR,
    CUB_DIR,
    RAW_TR_DIR as CAR_RAW_TR_DIR,
    WIDER_VAL_DIR,
    _box_iou_xywh,
    _crop_square_reflect,
    _load_coco_ann_from_zip,
)
from paths import DATA_DIR  # noqa: E402

AED2_AIR_ROOT = DATA_DIR / "aed2_airplane"
RAW_TR_DIR = AED2_AIR_ROOT / "raw" / "coco_train2017_sub"
MANIFEST_JSON = AED2_AIR_ROOT / "raw" / "coco_train2017_manifest.json"
PROC_DIR = AED2_AIR_ROOT / "processed"
DICA_NPZ = PROC_DIR / "aed2_airplane_dica_2026.npz"
DICB_NPZ = PROC_DIR / "aed2_airplane_dicb_2026.npz"
S2_NPZ = PROC_DIR / "aed2_airplane_s2_2026.npz"

AP10K_POSE_DIR = DATA_DIR / "aed2" / "raw" / "ap10k" / "ap10k-pose"

# COCO category IDs
CAT_AIRPLANE = 5
CAT_BIRD = 16
CAT_KITE = 38
AIR_EXCLUDE_CATS = {CAT_AIRPLANE}
SKY_DISTRACTOR_CATS = {CAT_BIRD, CAT_KITE}


def _select_train2017_airplane_subset(n_sky_neg: int = 750, n_gen_neg: int = 1250) -> dict:
    d = _load_coco_ann_from_zip("annotations/instances_train2017.json")
    img_by_id = {im["id"]: im for im in d["images"]}
    air_anns: Dict[int, List[dict]] = {}
    excl_boxes: Dict[int, List[List[float]]] = {}
    all_air_ids = set()
    sky_ids = set()

    for a in d["annotations"]:
        cid = a["category_id"]
        iid = a["image_id"]
        if cid in AIR_EXCLUDE_CATS:
            all_air_ids.add(iid)
            excl_boxes.setdefault(iid, []).append([float(v) for v in a["bbox"]])
            if not a.get("iscrowd", 0):
                x, y, w, h = a["bbox"]
                ar = w / max(h, 1.0)
                if w >= 34 and h >= 22 and w * h >= 1100 and 0.40 <= ar <= 5.80:
                    air_anns.setdefault(iid, []).append(
                        {"cat": cid, "bbox": [float(x), float(y), float(w), float(h)]}
                    )
        elif cid in SKY_DISTRACTOR_CATS:
            sky_ids.add(iid)

    rng = np.random.default_rng(20260601)
    pos_ids = sorted(air_anns.keys())
    rng.shuffle(pos_ids)

    sky_neg_pool = sorted(iid for iid in sky_ids if iid not in all_air_ids)
    rng.shuffle(sky_neg_pool)
    sel_sky = sky_neg_pool[:n_sky_neg]
    sel_sky_set = set(sel_sky)

    # Prefer general non-airplane images already cached locally in bed_car to save bandwidth, plus random others
    car_cached = {p.name for p in CAR_RAW_TR_DIR.glob("*.jpg")} if CAR_RAW_TR_DIR.exists() else set()
    gen_cached = sorted(
        iid for iid in img_by_id
        if iid not in all_air_ids and iid not in sel_sky_set and img_by_id[iid]["file_name"] in car_cached
    )
    gen_other = sorted(
        iid for iid in img_by_id
        if iid not in all_air_ids and iid not in sel_sky_set and img_by_id[iid]["file_name"] not in car_cached
    )
    rng.shuffle(gen_cached)
    rng.shuffle(gen_other)
    n_from_cache = min(len(gen_cached), int(n_gen_neg * 0.65))
    sel_gen = gen_cached[:n_from_cache] + gen_other[: n_gen_neg - n_from_cache]

    items = []
    for iid in pos_ids:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "url": im["coco_url"],
            "role": "pos",
            "anns": air_anns[iid],
            "excl": excl_boxes.get(iid, []),
        })
    for iid in sel_sky:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "url": im["coco_url"],
            "role": "neg_sky",
            "anns": [],
            "excl": [],
        })
    for iid in sel_gen:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "url": im["coco_url"],
            "role": "neg_gen",
            "anns": [],
            "excl": [],
        })
    return {
        "items": items,
        "n_pos": len(pos_ids),
        "n_neg_sky": len(sel_sky),
        "n_neg_gen": len(sel_gen),
        "n_neg": len(sel_sky) + len(sel_gen),
    }


def _download_one(session: requests.Session, item: dict, out_dir: Path) -> Tuple[int, bool]:
    dst = out_dir / item["file_name"]
    if dst.exists() and dst.stat().st_size > 2048:
        return item["id"], True
    # Reuse cached COCO train2017 JPEG from bed_car if present!
    cached = CAR_RAW_TR_DIR / item["file_name"]
    if cached.exists() and cached.stat().st_size > 2048:
        try:
            shutil.copy2(cached, dst)
            return item["id"], True
        except Exception:
            pass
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


def cmd_download(n_sky_neg: int, n_gen_neg: int, workers: int) -> None:
    RAW_TR_DIR.mkdir(parents=True, exist_ok=True)
    if MANIFEST_JSON.exists():
        manifest = json.loads(MANIFEST_JSON.read_text(encoding="utf-8"))
        print(
            f"Loaded existing manifest: {manifest['n_pos']} pos + "
            f"{manifest['n_neg_sky']} neg_sky + {manifest['n_neg_gen']} neg_gen images"
        )
    else:
        print("Selecting stratified COCO train2017 airplane + sky(bird/kite) + general non-airplane subset...")
        manifest = _select_train2017_airplane_subset(n_sky_neg=n_sky_neg, n_gen_neg=n_gen_neg)
        MANIFEST_JSON.write_text(json.dumps(manifest), encoding="utf-8")
        print(
            f"Saved manifest: {manifest['n_pos']} pos + "
            f"{manifest['n_neg_sky']} neg_sky + {manifest['n_neg_gen']} neg_gen images"
        )

    items = manifest["items"]
    need = [
        it for it in items
        if not ((RAW_TR_DIR / it["file_name"]).exists() and (RAW_TR_DIR / it["file_name"]).stat().st_size > 2048)
    ]
    print(f"Fetching {len(need)}/{len(items)} JPEGs into {RAW_TR_DIR} ({workers} threads, reusing local cache)...")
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
        for fut in tqdm(as_completed(futs), total=len(futs), desc="COCO airplane"):
            _, ok = fut.result()
            if ok:
                ok_cnt += 1
            else:
                fail_cnt += 1
    print(f"Download finished: ok={ok_cnt}, failed={fail_cnt}, total_on_disk={len(list(RAW_TR_DIR.glob('*.jpg')))}")


def _airplane_anchors_aed2(
    bx: float, by: float, bw: float, bh: float
) -> Tuple[Tuple[float, float], Tuple[float, float], Tuple[float, float]]:
    """Viewer-space anchors matching VERIFIED official Sony AED2 OV8 H3/H5 geometry:
      el   = viewer-LEFT  (left wing-root/engine on head-on, nose/cockpit or tail on side) -> H3[0..1] (x < 0.5)
      er   = viewer-RIGHT (right wing-root/engine on head-on, nose/cockpit or tail on side) -> H3[2..3] (x > 0.5)
      nose = center       (fuselage center / cockpit canopy / dorsal spine) -> H5[0..1]
    Strictly symmetric: elx < erx, dist(el, nose) == dist(er, nose).
    """
    ar = bw / max(bh, 1.0)
    cx, cy = bx + 0.5 * bw, by + 0.5 * bh
    dx_f = 0.24 if ar <= 2.30 else 0.23
    el = (cx - dx_f * bw, cy + 0.01 * bh)
    er = (cx + dx_f * bw, cy + 0.01 * bh)
    nose = (cx, cy - 0.04 * bh)
    return el, er, nose


def _view_bucket(ar: float) -> int:
    if ar <= 2.05:
        return 0  # compact / front / approach / banking
    if ar <= 2.75:
        return 1  # 3/4 transition zone
    return 2      # elongated / wide-wingspan / side profile


def _accept_for_dic(ar: float, dic: str, rng: np.random.Generator, is_train: bool) -> bool:
    """View specialization tailored to real airplane AR distribution (median AR ~ 2.49)."""
    if dic == "all":
        return True
    if dic == "dicA":
        if ar <= 2.45:
            return True
        if ar <= 3.15:
            return (rng.random() < 0.38) if is_train else True
        return False
    if dic == "dicB":
        if ar >= 2.05:
            return True
        if ar >= 1.35:
            return (rng.random() < 0.38) if is_train else True
        return False
    raise ValueError(f"Unknown dic: {dic}")


def _crop_square_airplane(gray: np.ndarray, x0: float, y0: float, sz: float, out_sz: int) -> Optional[np.ndarray]:
    """Square crop with generous sky/ground border replication (up to 42% per side) so wide-wingspan
    airplanes (`bw ~ W > H`) in 3:2 photos are NEVER dropped by the 15% car limit!"""
    H, W = gray.shape
    ix0, iy0 = int(round(x0)), int(round(y0))
    isz = int(round(sz))
    if isz < 12:
        return None
    vx1, vy1 = max(0, ix0), max(0, iy0)
    vx2, vy2 = min(W, ix0 + isz), min(H, iy0 + isz)
    vw, vh = vx2 - vx1, vy2 - vy1
    if vw < int(0.50 * isz) or vh < int(0.42 * isz):
        return None
    pad_l = max(0, -ix0)
    pad_t = max(0, -iy0)
    pad_r = max(0, ix0 + isz - W)
    pad_b = max(0, iy0 + isz - H)
    patch = gray[vy1:vy2, vx1:vx2]
    if patch.size == 0:
        return None
    if pad_l or pad_t or pad_r or pad_b:
        patch = cv2.copyMakeBorder(patch, pad_t, pad_b, pad_l, pad_r, cv2.BORDER_REPLICATE)
    interp = cv2.INTER_AREA if patch.shape[0] >= out_sz else cv2.INTER_LINEAR
    return cv2.resize(patch, (out_sz, out_sz), interpolation=interp)


def _crop_rotated_square(
    gray: np.ndarray,
    cx: float,
    cy: float,
    sz: float,
    angle_deg: float,
    out_sz: int,
) -> Optional[Tuple[np.ndarray, np.ndarray]]:
    """Crop a rotated square around (cx, cy) with side `sz`, returning (crop_u8, 2x3 affine M to [0..out_sz])."""
    H, W = gray.shape
    if sz < 16 or abs(cx) > W * 1.15 or abs(cy) > H * 1.15:
        return None
    scale = float(out_sz) / float(sz)
    M = cv2.getRotationMatrix2D((cx, cy), angle_deg, scale)
    M[0, 2] += 0.5 * out_sz - cx
    M[1, 2] += 0.5 * out_sz - cy
    crop = cv2.warpAffine(
        gray, M, (out_sz, out_sz),
        flags=cv2.INTER_AREA if scale < 1.0 else cv2.INTER_LINEAR,
        borderMode=cv2.BORDER_REPLICATE,
    )
    return crop, M


def _build_val2017_locked_items_airplane() -> List[dict]:
    """100% disjoint locked_test from local COCO val2017: all airplanes + sky birds/kites + general scenes."""
    d = _load_coco_ann_from_zip("annotations/instances_val2017.json")
    img_by_id = {im["id"]: im for im in d["images"]}
    air_anns: Dict[int, List[dict]] = {}
    excl_boxes: Dict[int, List[List[float]]] = {}
    all_air_ids = set()
    sky_ids = set()

    for a in d["annotations"]:
        cid = a["category_id"]
        iid = a["image_id"]
        if cid in AIR_EXCLUDE_CATS:
            all_air_ids.add(iid)
            excl_boxes.setdefault(iid, []).append([float(v) for v in a["bbox"]])
            if not a.get("iscrowd", 0):
                x, y, w, h = a["bbox"]
                ar = w / max(h, 1.0)
                if w >= 32 and h >= 20 and w * h >= 1000 and 0.40 <= ar <= 5.80:
                    air_anns.setdefault(iid, []).append(
                        {"cat": cid, "bbox": [float(x), float(y), float(w), float(h)]}
                    )
        elif cid in SKY_DISTRACTOR_CATS:
            sky_ids.add(iid)

    items = []
    for iid in sorted(air_anns):
        im = img_by_id[iid]
        if (COCO_VAL_DIR / im["file_name"]).exists():
            items.append({
                "id": iid,
                "file_name": im["file_name"],
                "role": "pos",
                "anns": air_anns[iid],
                "excl": excl_boxes.get(iid, []),
            })

    sky_neg_ids = [
        iid for iid in sorted(sky_ids)
        if iid not in all_air_ids and (COCO_VAL_DIR / img_by_id[iid]["file_name"]).exists()
    ]
    sky_neg_set = set(sky_neg_ids)
    for iid in sky_neg_ids:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "role": "neg_sky",
            "anns": [],
            "excl": [],
        })

    gen_neg_ids = [
        iid for iid in sorted(img_by_id)
        if iid not in all_air_ids and iid not in sky_neg_set and (COCO_VAL_DIR / img_by_id[iid]["file_name"]).exists()
    ]
    rng = np.random.default_rng(20260602)
    rng.shuffle(gen_neg_ids)
    for iid in gen_neg_ids[:750]:
        im = img_by_id[iid]
        items.append({
            "id": iid,
            "file_name": im["file_name"],
            "role": "neg_gen",
            "anns": [],
            "excl": [],
        })
    return items


def _collect_bio_negatives_airplane(
    rng: np.random.Generator,
    split: str,
    n_s1: int,
    n_s2: int,
) -> Tuple[List[np.ndarray], List[np.ndarray]]:
    """Heavy bio & bird washout (45% AP-10K animals, 38% CUB-200 birds, 17% WIDER faces).
    CRITICAL for Airplane AED2:
      - AP-10K animals wash out official `aed2_dic1/dic2` animal priors.
      - Extra heavy CUB-200 birds crush flying-bird false locks in sky scenes!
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
            if use_ap10k_face and c1 < target_1:
                lbl_p = AP10K_POSE_DIR / "labels" / ("train" if "train" in str(p.parent) else "val") / (p.stem + ".txt")
                if lbl_p.exists():
                    for line in lbl_p.read_text(encoding="utf-8").splitlines()[:1]:
                        parts = line.split()
                        if len(parts) >= 14:
                            vals = [float(x) for x in parts[5:]]
                            lx, ly, lv = vals[0] * W, vals[1] * H, vals[2]
                            rx, ry, rv = vals[3] * W, vals[4] * H, vals[5]
                            nx, ny, nv = vals[6] * W, vals[7] * H, vals[8]
                            if lv >= 2 and rv >= 2 and nv >= 2:
                                d = float(np.hypot(lx - rx, ly - ry))
                                if d >= 10.0:
                                    cx, cy = (lx + rx + nx) / 3.0, (ly + ry + ny) / 3.0
                                    side = d * float(rng.uniform(2.5, 3.6))
                                    crop = _crop_square_reflect(g, cx - 0.5 * side, cy - 0.5 * side, side, 64)
                                    if crop is not None:
                                        s1_out.append(crop)
                                        c1 += 1
                                        if c2 < target_2:
                                            e_sz = max(14.0, side * 0.35)
                                            ep = _crop_square_reflect(g, lx - 0.5 * e_sz, ly - 0.5 * e_sz, e_sz, 24)
                                            if ep is not None:
                                                s2_out.append(ep)
                                                c2 += 1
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

    _sample_pool(ap_imgs, int(n_s1 * 0.45), int(n_s2 * 0.45), use_ap10k_face=True)
    _sample_pool(cub_imgs, int(n_s1 * 0.38), int(n_s2 * 0.38), use_ap10k_face=False)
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
    max_neg_nonair: int,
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
                if ar < 0.40 or ar > 5.60:
                    continue
                if not _accept_for_dic(ar, dic, rng, is_train):
                    continue

                el, er, nose = _airplane_anchors_aed2(bx, by, bw, bh)
                cx, cy = bx + 0.5 * bw, by + 0.5 * bh
                base_span = max(bw, bh)
                vb = float(_view_bucket(ar))

                if is_train:
                    max_zm = 2.55 if dic == "dicB" else 2.40
                    specs = [
                        (float(rng.uniform(1.30, 1.50)), float(rng.uniform(-0.03, 0.03)), float(rng.uniform(-0.03, 0.03)), 1.0),
                        (float(rng.uniform(0.82, 1.08)), float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                        (float(rng.uniform(1.08, 1.38)), float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
                        (float(rng.uniform(1.45, 1.92)), float(rng.uniform(-0.11, 0.11)), float(rng.uniform(-0.11, 0.11)), 0.0),
                        (float(rng.uniform(1.85, max_zm)), float(rng.uniform(-0.11, 0.11)), float(rng.uniform(-0.11, 0.11)), 0.0),
                    ]
                else:
                    specs = [
                        (1.42, 0.0, 0.0, 1.0),
                        (1.02, float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                        (1.85, float(rng.uniform(-0.09, 0.09)), float(rng.uniform(-0.09, 0.09)), 0.0),
                    ]

                for zm, jx, jy, is_pk in specs:
                    sz = base_span * zm
                    x0 = cx + jx * sz - 0.5 * sz
                    y0 = cy + jy * sz - 0.5 * sz
                    crop = _crop_square_airplane(gray, x0, y0, sz, 64)
                    if crop is None:
                        continue
                    elx, ely = (el[0] - x0) / sz, (el[1] - y0) / sz
                    erx, ery = (er[0] - x0) / sz, (er[1] - y0) / sz
                    nx, ny = (nose[0] - x0) / sz, (nose[1] - y0) / sz
                    if not (
                        0.06 <= elx <= 0.94 and 0.06 <= erx <= 0.94
                        and 0.06 <= ely <= 0.94 and 0.06 <= ery <= 0.94
                        and 0.06 <= nx <= 0.94 and 0.06 <= ny <= 0.94
                        and elx < erx
                    ):
                        continue
                    s1_imgs.append(crop)
                    s1_lbls.append(np.array([1.0, is_pk, elx, ely, erx, ery, nx, ny, ar, vb], dtype=np.float32))
                    s1_tags.append(0)
                    c_pos += 1

                    if extract_s2 and is_pk > 0.5:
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

                # Extra banking/climbing +-14 deg rotated positive crop in training!
                if is_train and c_pos < max_pos:
                    ang_deg = float(rng.uniform(-14.0, 14.0))
                    if abs(ang_deg) >= 4.0:
                        zm_r = float(rng.uniform(1.30, 1.85))
                        sz_r = base_span * zm_r
                        res_r = _crop_rotated_square(
                            gray,
                            cx + float(rng.uniform(-0.05, 0.05)) * sz_r,
                            cy + float(rng.uniform(-0.05, 0.05)) * sz_r,
                            sz_r,
                            ang_deg,
                            64,
                        )
                        if res_r is not None:
                            crop_r, M_r = res_r
                            pts = np.array([[el[0], el[1], 1.0], [er[0], er[1], 1.0], [nose[0], nose[1], 1.0]], dtype=np.float64)
                            tpts = (pts @ M_r.T) / 64.0
                            elx, ely = float(tpts[0, 0]), float(tpts[0, 1])
                            erx, ery = float(tpts[1, 0]), float(tpts[1, 1])
                            nx, ny = float(tpts[2, 0]), float(tpts[2, 1])
                            if (
                                0.06 <= elx <= 0.94 and 0.06 <= erx <= 0.94
                                and 0.06 <= ely <= 0.94 and 0.06 <= ery <= 0.94
                                and 0.06 <= nx <= 0.94 and 0.06 <= ny <= 0.94
                                and elx < erx - 0.08
                            ):
                                s1_imgs.append(crop_r)
                                s1_lbls.append(np.array([1.0, 0.0, elx, ely, erx, ery, nx, ny, ar, vb], dtype=np.float32))
                                s1_tags.append(0)
                                c_pos += 1

                # Hard misaligned Stage-1 negatives (partial wingtip/tailfin or shifted off-center)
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
                            sz = base_span * float(rng.uniform(0.20, 0.36))
                            x0 = bx + float(rng.uniform(0.0, max(1.0, bw - sz * 0.5))) - 0.25 * sz
                            y0 = by + float(rng.uniform(0.0, max(1.0, bh - sz * 0.5))) - 0.25 * sz
                        if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.22 for eb in excl):
                            continue
                        crop = _crop_square_reflect(gray, x0, y0, sz, 64)
                        if crop is not None:
                            s1_imgs.append(crop)
                            s1_lbls.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                            s1_tags.append(2)
                            c_mis += 1

            # Same-scene background negatives (sky/clouds/runway/airport buildings, IoU < 0.04)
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
            # Pure zero-airplane COCO image (neg_sky = bird/kite sky scenes; neg_gen = general outdoor/indoor)
            if c_non < max_neg_nonair:
                n_crops = (8 if it["role"] == "neg_sky" else 5) if is_train else (4 if it["role"] == "neg_sky" else 3)
                md = min(H, W)
                for _ in range(n_crops):
                    if c_non >= max_neg_nonair:
                        break
                    sz = float(rng.uniform(0.20, 0.85) * md)
                    if sz < 40:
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
        max_pos=20000, max_neg_same=8500, max_neg_mis=5500, max_neg_nonair=9500, extract_s2=extract_s2,
    )
    va_i, va_l, va_t, s2_va_i, s2_va_l, s2_va_t = _extract_split(
        va_items, RAW_TR_DIR, rng, False, dic,
        max_pos=2800, max_neg_same=1200, max_neg_mis=800, max_neg_nonair=1400, extract_s2=extract_s2,
    )
    te_i, te_l, te_t, s2_te_i, s2_te_l, s2_te_t = _extract_split(
        te_items, COCO_VAL_DIR, rng, False, dic,
        max_pos=2000, max_neg_same=900, max_neg_mis=600, max_neg_nonair=1400, extract_s2=extract_s2,
    )

    bio_tr1, bio_tr2 = _collect_bio_negatives_airplane(rng, "tr", 5500, 1800 if extract_s2 else 0)
    bio_va1, bio_va2 = _collect_bio_negatives_airplane(rng, "va", 900, 300 if extract_s2 else 0)
    bio_te1, bio_te2 = _collect_bio_negatives_airplane(rng, "te", 900, 300 if extract_s2 else 0)

    def _append_bio1(i_l, l_l, t_l, bio_l):
        for b in bio_l:
            i_l.append(b)
            l_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
            t_l.append(4)

    _append_bio1(tr_i, tr_l, tr_t, bio_tr1)
    _append_bio1(va_i, va_l, va_t, bio_va1)
    _append_bio1(te_i, te_l, te_t, bio_te1)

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
        return f"tot={len(y):,} (pos={p:,} [compact={v0:,}, 3/4={v1:,}, side={v2:,}], neg={len(y)-p:,} [bio={b:,}])"

    print(f"[OK] Saved {out_npz.name} ({out_npz.stat().st_size / 1e6:.1f} MB):")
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


def split_aed2_airplane_manifest() -> Tuple[List[dict], List[dict], List[dict], List[dict], List[dict]]:
    """Single source of truth for disjoint COCO train2017 `tr / va` split (0 image-ID overlap!).

    Returns `(tr_items, va_items, va_pos, va_neg_sky, va_neg_gen)`.
    """
    if not MANIFEST_JSON.exists():
        raise FileNotFoundError(f"Missing {MANIFEST_JSON} — run `fetch_aed2_airplane_2026.py download` first.")
    manifest = json.loads(MANIFEST_JSON.read_text(encoding="utf-8"))
    rng = np.random.default_rng(20260612)
    pos_items = [it for it in manifest["items"] if it["role"] == "pos" and (RAW_TR_DIR / it["file_name"]).exists()]
    sky_items = [it for it in manifest["items"] if it["role"] == "neg_sky" and (RAW_TR_DIR / it["file_name"]).exists()]
    gen_items = [it for it in manifest["items"] if it["role"] == "neg_gen" and (RAW_TR_DIR / it["file_name"]).exists()]
    for lst in (pos_items, sky_items, gen_items):
        lst.sort(key=lambda x: x["id"])
        rng.shuffle(lst)

    n_va_p = max(240, int(0.12 * len(pos_items)))
    n_va_s = max(85, int(0.12 * len(sky_items)))
    n_va_g = max(140, int(0.12 * len(gen_items)))

    va_pos = pos_items[:n_va_p]
    va_neg_sky = sky_items[:n_va_s]
    va_neg_gen = gen_items[:n_va_g]
    va_items = va_pos + va_neg_sky + va_neg_gen
    tr_items = pos_items[n_va_p:] + sky_items[n_va_s:] + gen_items[n_va_g:]
    return tr_items, va_items, va_pos, va_neg_sky, va_neg_gen


def cmd_prepare(force: bool) -> None:
    if not force and DICA_NPZ.exists() and DICB_NPZ.exists() and S2_NPZ.exists():
        print("All AED2 airplane NPZs already exist (pass --force to rebuild).")
        return

    tr_items, va_items, _, _, _ = split_aed2_airplane_manifest()
    te_items = _build_val2017_locked_items_airplane()

    print(f"Disjoint COCO split: tr={len(tr_items)} imgs, va={len(va_items)} imgs, locked_test={len(te_items)} imgs")
    assert set(x["id"] for x in tr_items).isdisjoint(set(x["id"] for x in va_items))
    assert set(x["id"] for x in tr_items).isdisjoint(set(x["id"] for x in te_items))
    assert set(x["id"] for x in va_items).isdisjoint(set(x["id"] for x in te_items))

    s2_a = _pack_s1_bundle(tr_items, va_items, te_items, "dicA", DICA_NPZ, seed=20260621, extract_s2=True)
    s2_b = _pack_s1_bundle(tr_items, va_items, te_items, "dicB", DICB_NPZ, seed=20260622, extract_s2=True)

    assert s2_a is not None and s2_b is not None
    te2_x, te2_y, te2_tg, te2_m = _dedup_split(
        s2_a["te"][0] + s2_b["te"][0], s2_a["te"][1] + s2_b["te"][1], s2_a["te"][2] + s2_b["te"][2], set()
    )
    va2_x, va2_y, va2_tg, va2_m = _dedup_split(
        s2_a["va"][0] + s2_b["va"][0], s2_a["va"][1] + s2_b["va"][1], s2_a["va"][2] + s2_b["va"][2], te2_m
    )
    tr2_x, tr2_y, tr2_tg, _ = _dedup_split(
        s2_a["tr"][0] + s2_b["tr"][0], s2_a["tr"][1] + s2_b["tr"][1], s2_a["tr"][2] + s2_b["tr"][2], te2_m | va2_m
    )

    np.savez_compressed(
        S2_NPZ,
        tr_x=tr2_x, tr_y=tr2_y, tr_tag=tr2_tg,
        va_x=va2_x, va_y=va2_y, va_tag=va2_tg,
        te_x=te2_x, te_y=te2_y, te_tag=te2_tg,
    )
    print(
        f"[OK] Saved {S2_NPZ.name} ({S2_NPZ.stat().st_size / 1e6:.1f} MB): "
        f"tr={len(tr2_y):,} (pos={int((tr2_y[:, 0] > 0.5).sum()):,}), "
        f"va={len(va2_y):,} (pos={int((va2_y[:, 0] > 0.5).sum()):,}), "
        f"te={len(te2_y):,} (pos={int((te2_y[:, 0] > 0.5).sum()):,})"
    )


def main() -> None:
    p = argparse.ArgumentParser(description="Download & build 3-way leak-free Dual-View AED2 Airplane datasets")
    sub = p.add_subparsers(dest="cmd", required=True)

    p_dl = sub.add_parser("download", help="Download COCO train2017 airplane + sky(bird/kite) + general neg JPEGs")
    p_dl.add_argument("--n-sky-neg", type=int, default=750)
    p_dl.add_argument("--n-gen-neg", type=int, default=1250)
    p_dl.add_argument("--workers", type=int, default=32)

    p_pr = sub.add_parser("prepare", help="Prepare dicA / dicB / OV9 Stage-2 MD5-deduped NPZs")
    p_pr.add_argument("--force", action="store_true")

    args = p.parse_args()
    if args.cmd == "download":
        cmd_download(args.n_sky_neg, args.n_gen_neg, args.workers)
    elif args.cmd == "prepare":
        cmd_prepare(args.force)


if __name__ == "__main__":
    main()
