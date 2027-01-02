#!/usr/bin/env python3
"""SA_AED2_SA07 v2 Multi-Subject Vehicle Dataset Builder (Car, Airplane, Train, Motorcycle).

Also builds the shared, zero-vehicle, read-only biological washout pool under:
  `sa07-af-training/work/datasets/coco_shared/bio_washout/`
so all 4 vehicle subjects AND `@data-insect` can reuse it with zero duplicate downloads
and mathematically guaranteed zero cross-split leakage.

Strict zero-leakage architecture:
  - COCO `train2017` -> deterministic MD5 hash split by `image_id` (88% `tr` / 12% `va`).
  - Open Images V7 `validation` -> deterministic MD5 hash split by `ImageID` (88% `tr` / 12% `va`).
  - COCO `val2017` -> 100% `te` (in-domain locked blind test, NEVER in train/val/mining).
  - Open Images V7 `test` -> 100% `ood` (external non-COCO blind test, NEVER in train/val/te/mining).
  - Crop-level MD5 deduplication in strict priority order: `ood -> te -> va -> tr`.
  - Viewer-space 3-anchor geometry, dual-view AR splits, dark-double-dot 500 suite,
    and full schema validation imported directly from `v2/dataset_contract.py`.

Usage:
  python build_vehicles.py bio --workers 48
  python build_vehicles.py build --subjects car airplane --workers 48
  python build_vehicles.py build --subjects train motorcycle --workers 48
  python build_vehicles.py all --workers 48
"""
from __future__ import annotations

import argparse
import gc
import hashlib
import json
import sys
import time
import zipfile
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Set, Tuple

import cv2
import numpy as np
import requests
from tqdm import tqdm

PROJECT_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = PROJECT_ROOT.parent
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))
if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from v2.dataset_contract import (  # noqa: E402
    SCHEMA_VERSION,
    accept_for_dic,
    compute_subject_anchors,
    compute_view_bucket,
    get_subject_spec,
    make_dark_twin_dot_suite,
    validate_subject_dataset,
)
from vehicles_oid_builder import (  # noqa: E402
    OID_IMG_CACHE,
    OOD_ROOT,
    _box_iou_xywh,
    _dedup_stage1,
    _dedup_stage2,
    build_oid_selection,
    crop_square_subject,
    download_oid_images,
    imread_gray_unicode,
    oid_hash_is_val,
    pack_ood_npz_for_subject,
)

from paths import AF_WORK_ROOT as WORK_ROOT  # noqa: E402
COCO_SHARED = WORK_ROOT / "datasets" / "coco_shared"
COCO_ANN_ZIP = COCO_SHARED / "annotations_trainval2017.zip"
COCO_IMG_TR = COCO_SHARED / "images" / "train2017"
COCO_IMG_VAL = COCO_SHARED / "images" / "val2017"
BIO_DIR = COCO_SHARED / "bio_washout"
BIO_NPZ = BIO_DIR / "bio_washout_crops_v2.npz"
BIO_INDEX_JSON = BIO_DIR / "bio_washout_index.json"
VEHICLES_ROOT = WORK_ROOT / "datasets" / "vehicles"

# Standard COCO 2017 category IDs
CAT_PERSON = 1
CAT_BICYCLE = 2
CAT_CAR = 3
CAT_MOTORCYCLE = 4
CAT_AIRPLANE = 5
CAT_BUS = 6
CAT_TRUCK = 8
CAT_TRAIN = 7
CAT_TRAFFIC_LIGHT = 10
CAT_STOP_SIGN = 13  # Note: verified dynamically from categories[] in JSON!
CAT_BIRD = 16
CAT_CAT = 17
CAT_DOG = 18
CAT_HORSE = 19
CAT_SHEEP = 20
CAT_COW = 21
CAT_BEAR = 23
CAT_ZEBRA = 24
CAT_GIRAFFE = 25
CAT_KITE = 38

ALL_VEHICLE_CATS = {CAT_CAR, CAT_MOTORCYCLE, CAT_AIRPLANE, CAT_BUS, CAT_TRAIN, CAT_TRUCK}
BIO_ANIMAL_CATS = {
    CAT_BIRD: "bird",
    CAT_CAT: "cat",
    CAT_DOG: "dog",
    CAT_HORSE: "horse",
    CAT_SHEEP: "sheep",
    CAT_COW: "cow",
    CAT_BEAR: "bear",
    CAT_ZEBRA: "zebra",
    CAT_GIRAFFE: "giraffe",
}

SUBJECT_COCO_CFG = {
    "car": {
        "pos_cats": {CAT_CAR, CAT_TRUCK, CAT_BUS},
        "pos_quotas": {CAT_CAR: 4200, CAT_TRUCK: 950, CAT_BUS: 550},
        "excl_cats": {CAT_CAR, CAT_TRUCK, CAT_BUS, CAT_MOTORCYCLE, CAT_TRAIN},
        "pure_neg_excl_cats": {CAT_CAR, CAT_TRUCK, CAT_BUS, CAT_MOTORCYCLE, CAT_TRAIN},
        "domain_dist_cats": {CAT_BICYCLE, CAT_TRAFFIC_LIGHT, 13, CAT_PERSON},  # 13 = stop sign
        "min_w": 38, "min_h": 28, "min_area": 1400,
        "n_tr_neg_domain": 550, "n_tr_neg_gen": 1250,
        "n_val_neg_domain": 140, "n_val_neg_gen": 360,
        "max_pos_tr": 27000, "max_neg_same_tr": 10000, "max_neg_mis_tr": 7000,
        "max_neg_gen_tr": 9000, "max_neg_dom_tr": 5000, "bio_tr": 6000,
        "seed": 20270110,
    },
    "airplane": {
        "pos_cats": {CAT_AIRPLANE},
        "pos_quotas": {CAT_AIRPLANE: 3500},  # all ~2986 COCO train2017 airplanes!
        "excl_cats": {CAT_AIRPLANE},
        "pure_neg_excl_cats": {CAT_AIRPLANE},
        "domain_dist_cats": {CAT_BIRD, CAT_KITE},
        "min_w": 32, "min_h": 20, "min_area": 1000,
        "n_tr_neg_domain": 850, "n_tr_neg_gen": 1250,
        "n_val_neg_domain": 220, "n_val_neg_gen": 320,
        "max_pos_tr": 26000, "max_neg_same_tr": 9000, "max_neg_mis_tr": 6500,
        "max_neg_gen_tr": 8500, "max_neg_dom_tr": 6000, "bio_tr": 6000,
        "seed": 20270210,
    },
    "train": {
        "pos_cats": {CAT_TRAIN},
        "pos_quotas": {CAT_TRAIN: 4000},  # all ~3588 COCO train2017 trains!
        "excl_cats": {CAT_TRAIN, CAT_BUS},
        "pure_neg_excl_cats": {CAT_TRAIN, CAT_BUS},
        "domain_dist_cats": {CAT_TRAFFIC_LIGHT, 13, CAT_CAR, CAT_TRUCK, 85},  # 85 = clock (station clocks/signals)
        "min_w": 38, "min_h": 26, "min_area": 1400,
        "n_tr_neg_domain": 700, "n_tr_neg_gen": 1250,
        "n_val_neg_domain": 160, "n_val_neg_gen": 340,
        "max_pos_tr": 26000, "max_neg_same_tr": 10500, "max_neg_mis_tr": 6500,
        "max_neg_gen_tr": 8500, "max_neg_dom_tr": 5500, "bio_tr": 6000,
        "seed": 20270310,
    },
    "motorcycle": {
        "pos_cats": {CAT_MOTORCYCLE},
        "pos_quotas": {CAT_MOTORCYCLE: 4000},  # all ~3502 COCO train2017 motorcycles!
        "excl_cats": {CAT_MOTORCYCLE},
        # Automated sliding-window mining strictly excludes BOTH motorcycle & bicycle
        # (zero risk of mislabeled scooters/mopeds poisoning online mining);
        # verified zero-motorcycle bicycles enter as controlled tag=6 domain distractors!
        "pure_neg_excl_cats": {CAT_MOTORCYCLE, CAT_BICYCLE},
        "domain_dist_cats": {CAT_BICYCLE, CAT_CAR, CAT_PERSON},
        "min_w": 32, "min_h": 28, "min_area": 1200,
        "n_tr_neg_domain": 750, "n_tr_neg_gen": 1250,
        "n_val_neg_domain": 180, "n_val_neg_gen": 320,
        "max_pos_tr": 26000, "max_neg_same_tr": 9500, "max_neg_mis_tr": 6500,
        "max_neg_gen_tr": 8500, "max_neg_dom_tr": 5500, "bio_tr": 6000,
        "seed": 20270410,
    },
}


# ---------------------------------------------------------------------------
# Global Deterministic Split & Shared COCO Downloader
# ---------------------------------------------------------------------------
def coco_train_is_va(image_id: int) -> bool:
    """Global deterministic 88% tr / 12% va split on COCO train2017 image_id.

    Because every subject AND bio-washout uses this identical hash, an image_id
    can NEVER appear in `tr` for one component and `va` for another.
    """
    h = hashlib.md5(f"sa07_v2_coco_tr_{image_id}".encode("utf-8")).digest()
    return h[0] < 31  # 31/256 = 12.11%


def load_coco_json(member: str) -> dict:
    if not COCO_ANN_ZIP.exists():
        raise FileNotFoundError(f"Missing {COCO_ANN_ZIP}; run vehicles_downloader.py first.")
    with zipfile.ZipFile(COCO_ANN_ZIP, "r") as zf:
        return json.loads(zf.read(member))


def download_coco_jpegs(jobs: List[Tuple[str, str, Path]], workers: int = 48, label: str = "COCO") -> dict:
    """Download unique COCO JPEGs into shared cache (`coco_shared/images/{train2017,val2017}`)."""
    uniq: Dict[Path, str] = {}
    for _, url, dst in jobs:
        uniq[dst] = url

    need = [(url, dst) for dst, url in sorted(uniq.items()) if not (dst.exists() and dst.stat().st_size > 2048)]
    for _, dst in need:
        dst.parent.mkdir(parents=True, exist_ok=True)

    print(f"[{label}-DL] {len(need)}/{len(uniq)} JPEGs to download ({workers} workers) ...", flush=True)
    if not need:
        return {"total": len(uniq), "downloaded": 0, "failed": 0}

    sess = requests.Session()
    ad = requests.adapters.HTTPAdapter(pool_connections=workers, pool_maxsize=workers * 2)
    sess.mount("http://", ad)
    sess.mount("https://", ad)

    def _get(pair: Tuple[str, Path]) -> bool:
        url, dst = pair
        tmp = dst.with_suffix(".tmp")
        for attempt in range(4):
            try:
                r = sess.get(url, timeout=20)
                if r.status_code == 200 and len(r.content) > 2048 and r.content[:2] == b"\xff\xd8":
                    tmp.write_bytes(r.content)
                    tmp.replace(dst)
                    return True
            except Exception:
                pass
            time.sleep(0.3 * (attempt + 1))
        tmp.unlink(missing_ok=True)
        return False

    ok = fail = 0
    t0 = time.time()
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_get, pair) for pair in need]
        for fut in as_completed(futs):
            if fut.result():
                ok += 1
            else:
                fail += 1
            done = ok + fail
            if done % 300 == 0 or done == len(need):
                dt = max(time.time() - t0, 1e-3)
                print(f"  [{label}-DL] {done}/{len(need)} (ok={ok}, fail={fail}, {done/dt:.1f} img/s)", flush=True)
    return {"total": len(uniq), "downloaded": ok, "failed": fail}


def _crop_rotated_square(
    gray: np.ndarray, cx: float, cy: float, sz: float, angle_deg: float, out_sz: int
) -> Optional[Tuple[np.ndarray, np.ndarray]]:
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


def _make_domain_adv_suite(subject: str, neg_imgs_u8: np.ndarray, seed: int, n: int = 250) -> np.ndarray:
    """Domain-specific adversarial patches (bright-sky blotches for airplane; triple night lamps/signals for others)."""
    rng = np.random.default_rng(seed)
    idx_sel = rng.choice(len(neg_imgs_u8), size=n, replace=(len(neg_imgs_u8) < n))
    yy, xx = np.mgrid[0:64, 0:64].astype(np.float32)
    out = np.empty((n, 64, 64), dtype=np.uint8)
    if subject == "airplane":
        # Bright overcast/sky-gradient backgrounds with dark bird/dust/cloud blotches
        for i, k in enumerate(idx_sel):
            base_v = float(rng.uniform(175.0, 238.0))
            grad = float(rng.uniform(-28.0, 28.0)) * (yy / 64.0)
            src = neg_imgs_u8[int(k)].astype(np.float32)
            f = 0.80 * (np.full((64, 64), base_v, dtype=np.float32) + grad) + 0.20 * cv2.GaussianBlur(src, (11, 11), 3.0)
            for _ in range(int(rng.integers(1, 4))):
                cx, cy = float(rng.uniform(14.0, 50.0)), float(rng.uniform(14.0, 50.0))
                sx, sy = float(rng.uniform(2.0, 7.5)), float(rng.uniform(1.5, 5.0))
                amp = float(rng.uniform(70.0, 175.0))
                f -= amp * np.exp(-((xx - cx) ** 2 / (2.0 * sx * sx) + (yy - cy) ** 2 / (2.0 * sy * sy)))
            f += rng.normal(0.0, 3.5, (64, 64)).astype(np.float32)
            out[i] = np.clip(np.round(f), 0, 255).astype(np.uint8)
    else:
        # Dark night scenes with 1..3 bright signal/streetlight/window blobs (vertical & horizontal clusters)
        for i, k in enumerate(idx_sel):
            im = neg_imgs_u8[int(k)].astype(np.float32)
            f = ((im / 255.0) ** 1.75) * 255.0 * float(rng.uniform(0.20, 0.34))
            n_b = int(rng.integers(1, 4))
            for _ in range(n_b):
                cx, cy = float(rng.uniform(14.0, 50.0)), float(rng.uniform(14.0, 50.0))
                sig = float(rng.uniform(1.8, 4.5))
                amp = float(rng.uniform(120.0, 240.0))
                f += amp * np.exp(-((xx - cx) ** 2 + (yy - cy) ** 2) / (2.0 * sig * sig))
            f += rng.normal(0.0, 6.0, (64, 64)).astype(np.float32)
            out[i] = np.clip(np.round(f), 0, 255).astype(np.uint8)
    return out


# ---------------------------------------------------------------------------
# Phase 1: Shared Cross-Class Biological Washout Pool (Reusable by data-insect!)
# ---------------------------------------------------------------------------
def build_shared_bio_washout(workers: int = 48, force: bool = False) -> dict:
    """Build shared COCO biological washout pool (`person_face`, `bird`, `dog`, `cat`,
    `horse`, `cow`, `sheep`, `bear`, `zebra`, `giraffe`) with ZERO vehicle annotations
    and strict deterministic `tr / va / te` split!

    Saved to `sa07-af-training/work/datasets/coco_shared/bio_washout/`:
      - `bio_washout_crops_v2.npz`: pre-cropped 64x64 Stage-1 + 24x24 Stage-2 patches
        with `{tr,va,te}_s1_x`, `{tr,va,te}_s1_img_id`, `{tr,va,te}_s1_cls`,
        `{tr,va,te}_s2_x`, `{tr,va,te}_s2_cls`.
      - `bio_washout_index.json`: full image list + split counts + class breakdown.
    """
    BIO_DIR.mkdir(parents=True, exist_ok=True)
    if not force and BIO_NPZ.exists() and BIO_INDEX_JSON.exists():
        info = json.loads(BIO_INDEX_JSON.read_text(encoding="utf-8"))
        print(f"[BIO-SKIP] Shared bio-washout already exists at {BIO_NPZ}", flush=True)
        return info

    print("[BIO] Indexing COCO train2017 & val2017 zero-vehicle biological images ...", flush=True)
    rng = np.random.default_rng(20270001)

    def _select_coco_bio(split_name: str, inst_member: str, kp_member: str, quotas: Dict[str, int]) -> List[dict]:
        inst = load_coco_json(inst_member)
        kp = load_coco_json(kp_member)
        img_by_id = {im["id"]: im for im in inst["images"]}

        veh_img_ids: Set[int] = set()
        animal_boxes: Dict[int, List[Tuple[str, List[float]]]] = defaultdict(list)
        for a in inst["annotations"]:
            cid = a["category_id"]
            iid = a["image_id"]
            if cid in ALL_VEHICLE_CATS:
                veh_img_ids.add(iid)
            elif cid in BIO_ANIMAL_CATS and not a.get("iscrowd", 0):
                x, y, w, h = a["bbox"]
                if w >= 42 and h >= 42 and w * h >= 2200:
                    animal_boxes[iid].append((BIO_ANIMAL_CATS[cid], [float(x), float(y), float(w), float(h)]))

        # Extract human face keypoints (COCO keypoints: 0=nose, 1=left_eye, 2=right_eye, 3=left_ear, 4=right_ear)
        face_kps: Dict[int, List[dict]] = defaultdict(list)
        for a in kp["annotations"]:
            iid = a["image_id"]
            if iid in veh_img_ids or a.get("iscrowd", 0):
                continue
            kpts = a.get("keypoints", [])
            if len(kpts) >= 15:
                nx, ny, nv = kpts[0], kpts[1], kpts[2]
                lx, ly, lv = kpts[3], kpts[4], kpts[5]
                rx, ry, rv = kpts[6], kpts[7], kpts[8]
                if nv >= 2 and lv >= 2 and rv >= 2:
                    ed = float(np.hypot(lx - rx, ly - ry))
                    if ed >= 10.0:
                        face_kps[iid].append({
                            "nose": [float(nx), float(ny)],
                            "le": [float(lx), float(ly)],
                            "re": [float(rx), float(ry)],
                            "eye_dist": ed,
                        })

        cands_by_cls: Dict[str, List[int]] = defaultdict(list)
        for iid in sorted(face_kps):
            if iid not in veh_img_ids:
                cands_by_cls["person_face"].append(iid)
        for iid, blist in sorted(animal_boxes.items()):
            if iid in veh_img_ids:
                continue
            seen_c = set()
            for cname, _ in blist:
                if cname not in seen_c:
                    cands_by_cls[cname].append(iid)
                    seen_c.add(cname)

        chosen: Set[int] = set()
        items: List[dict] = []
        img_dir = COCO_IMG_TR if split_name == "train2017" else COCO_IMG_VAL

        for cname, cap in quotas.items():
            pool = list(cands_by_cls.get(cname, []))
            rng.shuffle(pool)
            got = 0
            for iid in pool:
                if got >= cap:
                    break
                if iid in chosen:
                    continue
                chosen.add(iid)
                im = img_by_id[iid]
                sp_tag = "te" if split_name == "val2017" else ("va" if coco_train_is_va(iid) else "tr")
                items.append({
                    "id": f"coco_{'val' if split_name == 'val2017' else 'tr'}_{iid:012d}",
                    "coco_id": iid,
                    "coco_split": split_name,
                    "split": sp_tag,
                    "file_name": im["file_name"],
                    "url": im["coco_url"],
                    "path": str((img_dir / im["file_name"]).relative_to(WORK_ROOT)).replace("\\", "/"),
                    "primary_cls": cname,
                    "faces": face_kps.get(iid, [])[:3],
                    "animals": animal_boxes.get(iid, [])[:3],
                })
                got += 1
        return items

    trval_quotas = {
        "person_face": 480,
        "bird": 420,
        "dog": 400,
        "cat": 400,
        "horse": 220,
        "cow": 170,
        "sheep": 160,
        "bear": 160,
        "zebra": 160,
        "giraffe": 160,
    }
    te_quotas = {
        "person_face": 110,
        "bird": 90,
        "dog": 85,
        "cat": 85,
        "horse": 45,
        "cow": 40,
        "sheep": 35,
        "bear": 35,
        "zebra": 40,
        "giraffe": 40,
    }
    bio_items = (
        _select_coco_bio("train2017", "annotations/instances_train2017.json", "annotations/person_keypoints_train2017.json", trval_quotas)
        + _select_coco_bio("val2017", "annotations/instances_val2017.json", "annotations/person_keypoints_val2017.json", te_quotas)
    )

    jobs = [
        (it["id"], it["url"], (COCO_IMG_TR if it["coco_split"] == "train2017" else COCO_IMG_VAL) / it["file_name"])
        for it in bio_items
    ]
    download_coco_jpegs(jobs, workers=workers, label="BIO")

    # Extract crops per split (te -> va -> tr MD5 dedup)
    raw_s1 = {sp: ([], [], []) for sp in ("tr", "va", "te")}  # imgs, img_ids, cls_names
    raw_s2 = {sp: ([], [], []) for sp in ("tr", "va", "te")}  # imgs, img_ids, cls_names

    for it in tqdm(bio_items, desc="Extract Bio Washout"):
        p = WORK_ROOT / it["path"]
        if not p.exists():
            continue
        gray = imread_gray_unicode(p)
        if gray is None or min(gray.shape) < 48:
            continue
        H, W = gray.shape
        sp = it["split"]
        sid = it["id"]
        cname = it["primary_cls"]

        # 1) Human faces (centered precisely on eyes+nose -> directly hits AED2 face/eye prior!)
        for fk in it["faces"][:2]:
            nx, ny = fk["nose"]
            lx, ly = fk["le"]
            rx, ry = fk["re"]
            ed = fk["eye_dist"]
            cx, cy = (lx + rx + nx) / 3.0, (ly + ry + ny) / 3.0
            side = ed * float(rng.uniform(2.8, 4.2))
            c = crop_square_subject(gray, cx - 0.5 * side, cy - 0.5 * side, side, 64, 0.25)
            if c is not None:
                raw_s1[sp][0].append(c); raw_s1[sp][1].append(sid); raw_s1[sp][2].append("person_face")
                e_sz = max(14.0, side * 0.32)
                for ex, ey in ((lx, ly), (rx, ry)):
                    ep = crop_square_subject(gray, ex - 0.5 * e_sz, ey - 0.5 * e_sz, e_sz, 24, 0.25)
                    if ep is not None:
                        raw_s2[sp][0].append(ep); raw_s2[sp][1].append(sid); raw_s2[sp][2].append("person_face")

        # 2) Animals & birds: BOTH full-body crop AND head-biased upper crop (hits official Sony Animal Eye AF!)
        for an_cls, (bx, by, bw, bh) in it["animals"][:2]:
            cx, cy = bx + 0.5 * bw, by + 0.5 * bh
            span = max(bw, bh)
            # Full-animal centered square
            sz1 = span * float(rng.uniform(1.15, 1.55))
            c1 = crop_square_subject(gray, cx - 0.5 * sz1, cy - 0.5 * sz1, sz1, 64, 0.28)
            if c1 is not None:
                raw_s1[sp][0].append(c1); raw_s1[sp][1].append(sid); raw_s1[sp][2].append(an_cls)
            # Head-biased upper crop (animals' heads/eyes sit in upper-center or upper-left/right!)
            head_sz = max(36.0, min(bw, bh) * float(rng.uniform(0.68, 0.98)))
            hx = bx + bw * float(rng.choice([0.28, 0.50, 0.72]))
            hy = by + bh * float(rng.uniform(0.20, 0.38))
            c2 = crop_square_subject(gray, hx - 0.5 * head_sz, hy - 0.5 * head_sz, head_sz, 64, 0.25)
            if c2 is not None:
                raw_s1[sp][0].append(c2); raw_s1[sp][1].append(sid); raw_s1[sp][2].append(an_cls)
                ep = crop_square_subject(gray, hx - 0.25 * head_sz, hy - 0.25 * head_sz, max(16.0, 0.5 * head_sz), 24, 0.25)
                if ep is not None:
                    raw_s2[sp][0].append(ep); raw_s2[sp][1].append(sid); raw_s2[sp][2].append(an_cls)

        # Fallback random center crop if neither list triggered
        if not it["faces"] and not it["animals"]:
            md = min(H, W)
            sz = float(rng.uniform(0.55, 0.90) * md)
            c = crop_square_subject(gray, 0.5 * (W - sz), 0.5 * (H - sz), sz, 64, 0.15)
            if c is not None:
                raw_s1[sp][0].append(c); raw_s1[sp][1].append(sid); raw_s1[sp][2].append(cname)

    # Strict cross-split MD5 dedup: te -> va -> tr
    def _dedup_bio(imgs, ids, clss, blocked):
        ki, kid, kc = [], [], []
        seen = set()
        for im, sid, cl in zip(imgs, ids, clss):
            if int(im.max()) == 0:
                continue
            h = hashlib.md5(im.tobytes()).digest()
            if h in blocked or h in seen:
                continue
            seen.add(h)
            ki.append(im); kid.append(sid); kc.append(cl)
        return np.stack(ki).astype(np.uint8), np.array(kid, dtype="U64"), np.array(kc, dtype="U24"), seen

    te1_x, te1_id, te1_c, h1_te = _dedup_bio(*raw_s1["te"], set())
    va1_x, va1_id, va1_c, h1_va = _dedup_bio(*raw_s1["va"], h1_te)
    tr1_x, tr1_id, tr1_c, h1_tr = _dedup_bio(*raw_s1["tr"], h1_te | h1_va)

    te2_x, te2_id, te2_c, h2_te = _dedup_bio(*raw_s2["te"], set())
    va2_x, va2_id, va2_c, h2_va = _dedup_bio(*raw_s2["va"], h2_te)
    tr2_x, tr2_id, tr2_c, h2_tr = _dedup_bio(*raw_s2["tr"], h2_te | h2_va)

    assert len(h1_tr & h1_va) == 0 and len(h1_tr & h1_te) == 0 and len(h1_va & h1_te) == 0
    assert len(h2_tr & h2_va) == 0 and len(h2_tr & h2_te) == 0 and len(h2_va & h2_te) == 0

    np.savez_compressed(
        BIO_NPZ,
        tr_s1_x=tr1_x, tr_s1_img_id=tr1_id, tr_s1_cls=tr1_c,
        va_s1_x=va1_x, va_s1_img_id=va1_id, va_s1_cls=va1_c,
        te_s1_x=te1_x, te_s1_img_id=te1_id, te_s1_cls=te1_c,
        tr_s2_x=tr2_x, tr_s2_img_id=tr2_id, tr_s2_cls=tr2_c,
        va_s2_x=va2_x, va_s2_img_id=va2_id, va_s2_cls=va2_c,
        te_s2_x=te2_x, te_s2_img_id=te2_id, te_s2_cls=te2_c,
    )

    info = {
        "schema_version": SCHEMA_VERSION,
        "bio_npz": str(BIO_NPZ),
        "zero_vehicle_verified": True,
        "split_rule": "COCO train2017 deterministic MD5 hash (88% tr / 12% va); COCO val2017 = 100% te",
        "image_counts": {sp: sum(1 for it in bio_items if it["split"] == sp) for sp in ("tr", "va", "te")},
        "s1_counts": {"tr": int(len(tr1_x)), "va": int(len(va1_x)), "te": int(len(te1_x))},
        "s2_counts": {"tr": int(len(tr2_x)), "va": int(len(va2_x)), "te": int(len(te2_x))},
        "tr_class_breakdown": dict(Counter(tr1_c.tolist())),
        "va_class_breakdown": dict(Counter(va1_c.tolist())),
        "te_class_breakdown": dict(Counter(te1_c.tolist())),
        "md5_cross_split_overlap": 0,
        "items": [{"id": it["id"], "split": it["split"], "path": it["path"], "primary_cls": it["primary_cls"]} for it in bio_items],
    }
    BIO_INDEX_JSON.write_text(json.dumps(info, indent=2), encoding="utf-8")
    print(
        f"[BIO-OK] Saved {BIO_NPZ.name} ({BIO_NPZ.stat().st_size/1e6:.1f} MB) | "
        f"S1 tr={len(tr1_x):,} va={len(va1_x):,} te={len(te1_x):,} | "
        f"S2 tr={len(tr2_x):,} va={len(va2_x):,} te={len(te2_x):,}",
        flush=True,
    )
    return info


# ---------------------------------------------------------------------------
# Phase 2: Per-Subject Vehicle Dataset Builder
# ---------------------------------------------------------------------------
def _select_coco_subject_items(
    subject: str, coco_tr: dict, coco_val: dict
) -> Tuple[List[dict], List[dict], List[dict], dict]:
    """Select stratified, zero-leakage COCO items split into (tr_items, va_items, te_items)."""
    cfg = SUBJECT_COCO_CFG[subject]
    sp = get_subject_spec(subject)
    rng = np.random.default_rng(cfg["seed"])

    def _parse_split(d: dict, split_name: str) -> Tuple[List[dict], List[dict], List[dict], dict]:
        img_by_id = {im["id"]: im for im in d["images"]}
        pos_anns: Dict[int, List[dict]] = defaultdict(list)
        excl_boxes: Dict[int, List[List[float]]] = defaultdict(list)
        person_boxes: Dict[int, List[List[float]]] = defaultdict(list)
        excl_ids: Set[int] = set()
        pure_excl_ids: Set[int] = set()
        dist_ids: Set[int] = set()
        bicycle_with_person_ids: Set[int] = set()
        bicycle_ids: Set[int] = set()

        for a in d["annotations"]:
            cid = a["category_id"]
            iid = a["image_id"]
            if cid in cfg["excl_cats"]:
                excl_ids.add(iid)
                excl_boxes[iid].append([float(v) for v in a["bbox"]])
            if cid in cfg["pure_neg_excl_cats"]:
                pure_excl_ids.add(iid)
            if cid in cfg["domain_dist_cats"]:
                dist_ids.add(iid)
            if cid == CAT_PERSON and not a.get("iscrowd", 0):
                person_boxes[iid].append([float(v) for v in a["bbox"]])
            if cid == CAT_BICYCLE and not a.get("iscrowd", 0):
                bicycle_ids.add(iid)
            if cid in cfg["pos_cats"] and not a.get("iscrowd", 0):
                x, y, w, h = a["bbox"]
                ar = w / max(h, 1.0)
                if w >= cfg["min_w"] and h >= cfg["min_h"] and w * h >= cfg["min_area"] and sp.ar_min <= ar <= sp.ar_max:
                    pos_anns[iid].append({"cat": cid, "bbox": [float(x), float(y), float(w), float(h)]})

        # For motorcycle: track ridden vs parked status AND clean cyclist distractors!
        ridden_count = parked_count = 0
        if subject == "motorcycle":
            for iid in bicycle_ids:
                if iid in person_boxes and iid not in excl_ids:
                    bicycle_with_person_ids.add(iid)
            for iid, anns in pos_anns.items():
                pboxes = person_boxes.get(iid, [])
                for a in anns:
                    bx, by, bw, bh = a["bbox"]
                    # Rider sits on or slightly above the motorcycle bbox
                    rider_zone = (bx - 0.1 * bw, max(0.0, by - 0.7 * bh), 1.2 * bw, 1.7 * bh)
                    is_ridden = any(_box_iou_xywh(rider_zone, pb) > 0.12 for pb in pboxes)
                    a["has_rider"] = is_ridden
                    if is_ridden:
                        ridden_count += 1
                    else:
                        parked_count += 1

        img_dir = COCO_IMG_TR if split_name == "train2017" else COCO_IMG_VAL
        prefix = "coco_tr" if split_name == "train2017" else "coco_val"

        # 1) Positives (stratified by pos_quotas on train2017; ALL on val2017!)
        pos_items: List[dict] = []
        if split_name == "val2017":
            for iid in sorted(pos_anns):
                im = img_by_id[iid]
                pos_items.append({
                    "id": f"{prefix}_{iid:012d}",
                    "coco_id": iid,
                    "source": f"coco_{split_name}",
                    "file_name": im["file_name"],
                    "url": im["coco_url"],
                    "local_path": str((img_dir / im["file_name"]).relative_to(WORK_ROOT)).replace("\\", "/"),
                    "role": "pos",
                    "anns": pos_anns[iid],
                    "excl": excl_boxes.get(iid, []),
                })
        else:
            # Stratified quotas (rarer sub-classes like bus/truck picked first!)
            chosen_pos: Set[int] = set()
            by_cat: Dict[int, List[int]] = defaultdict(list)
            for iid, anns in pos_anns.items():
                cats_here = {a["cat"] for a in anns}
                for c in cats_here:
                    by_cat[c].append(iid)
            for cid, cap in sorted(cfg["pos_quotas"].items(), key=lambda kv: kv[1]):
                pool = sorted(by_cat.get(cid, []))
                rng.shuffle(pool)
                got = 0
                for iid in pool:
                    if got >= cap:
                        break
                    if iid in chosen_pos:
                        continue
                    chosen_pos.add(iid)
                    im = img_by_id[iid]
                    pos_items.append({
                        "id": f"{prefix}_{iid:012d}",
                        "coco_id": iid,
                        "source": f"coco_{split_name}",
                        "file_name": im["file_name"],
                        "url": im["coco_url"],
                        "local_path": str((img_dir / im["file_name"]).relative_to(WORK_ROOT)).replace("\\", "/"),
                        "role": "pos",
                        "anns": pos_anns[iid],
                        "excl": excl_boxes.get(iid, []),
                    })
                    got += 1

        # 2) Domain distractors (zero-target images containing domain_dist_cats)
        n_dom = cfg["n_tr_neg_domain"] if split_name == "train2017" else cfg["n_val_neg_domain"]
        n_gen = cfg["n_tr_neg_gen"] if split_name == "train2017" else cfg["n_val_neg_gen"]

        if subject == "motorcycle":
            # Mix ~50% verified cyclists (bicycle + person, 0 motorcycle) + 50% street/car/pedestrian (0 moto, 0 bicycle)
            cands_bike = sorted(bicycle_with_person_ids)
            cands_other_dom = sorted(iid for iid in dist_ids if iid not in pure_excl_ids and iid not in bicycle_with_person_ids)
            rng.shuffle(cands_bike)
            rng.shuffle(cands_other_dom)
            half = n_dom // 2
            sel_dom = cands_bike[:half] + cands_other_dom[: n_dom - min(len(cands_bike), half)]
            # Mark which ones are strictly clean for automated mining (`mining_safe = iid not in pure_excl_ids`)
        else:
            cands_dom = sorted(iid for iid in dist_ids if iid not in pure_excl_ids)
            rng.shuffle(cands_dom)
            sel_dom = cands_dom[:n_dom]
        sel_dom_set = set(sel_dom)

        # 3) Confirmed 0-target general negatives (strictly excluding pure_neg_excl_cats!)
        # Prefer already-cached clean zero-target JPEGs (up to 70%) to save bandwidth across subjects!
        cached_names = {p.name for p in img_dir.glob("*.jpg")} if img_dir.exists() else set()
        cands_gen_cached = sorted(
            iid for iid in img_by_id
            if iid not in pure_excl_ids and iid not in sel_dom_set and img_by_id[iid]["file_name"] in cached_names
        )
        cands_gen_fresh = sorted(
            iid for iid in img_by_id
            if iid not in pure_excl_ids and iid not in sel_dom_set and img_by_id[iid]["file_name"] not in cached_names
        )
        rng.shuffle(cands_gen_cached)
        rng.shuffle(cands_gen_fresh)
        n_reuse = min(len(cands_gen_cached), int(n_gen * 0.70))
        sel_gen = cands_gen_cached[:n_reuse] + cands_gen_fresh[: n_gen - n_reuse]

        dom_items = []
        for iid in sel_dom:
            im = img_by_id[iid]
            dom_items.append({
                "id": f"{prefix}_{iid:012d}",
                "coco_id": iid,
                "source": f"coco_{split_name}",
                "file_name": im["file_name"],
                "url": im["coco_url"],
                "local_path": str((img_dir / im["file_name"]).relative_to(WORK_ROOT)).replace("\\", "/"),
                "role": "neg_domain",
                "mining_safe": iid not in pure_excl_ids,
                "anns": [],
                "excl": [],
            })

        gen_items = []
        for iid in sel_gen:
            im = img_by_id[iid]
            gen_items.append({
                "id": f"{prefix}_{iid:012d}",
                "coco_id": iid,
                "source": f"coco_{split_name}",
                "file_name": im["file_name"],
                "url": im["coco_url"],
                "local_path": str((img_dir / im["file_name"]).relative_to(WORK_ROOT)).replace("\\", "/"),
                "role": "neg_gen",
                "mining_safe": True,
                "anns": [],
                "excl": [],
            })

        extra_meta = {}
        if subject == "motorcycle":
            extra_meta = {"ridden_boxes": ridden_count, "parked_boxes": parked_count}
        return pos_items, dom_items, gen_items, extra_meta

    tr_pos, tr_dom, tr_gen, tr_meta = _parse_split(coco_tr, "train2017")
    te_pos, te_dom, te_gen, te_meta = _parse_split(coco_val, "val2017")

    tr_items, va_items = [], []
    for it in tr_pos + tr_dom + tr_gen:
        if coco_train_is_va(it["coco_id"]):
            va_items.append(it)
        else:
            tr_items.append(it)
    te_items = te_pos + te_dom + te_gen
    return tr_items, va_items, te_items, {"train2017": tr_meta, "val2017": te_meta}


def load_or_select_coco_subject_items(
    subject: str, coco_tr: Optional[dict], coco_val: Optional[dict], force: bool = False
) -> Tuple[List[dict], List[dict], List[dict], dict]:
    """Select or load cached deterministic COCO subject manifest so prefetch & build match 100%."""
    subj_dir = VEHICLES_ROOT / subject
    subj_dir.mkdir(parents=True, exist_ok=True)
    m_path = subj_dir / "coco_manifest.json"
    if not force and m_path.exists():
        m = json.loads(m_path.read_text(encoding="utf-8"))
        return m["tr"], m["va"], m["te"], m.get("extra", {})
    if coco_tr is None:
        coco_tr = load_coco_json("annotations/instances_train2017.json")
    if coco_val is None:
        coco_val = load_coco_json("annotations/instances_val2017.json")
    tr_c, va_c, te_c, extra = _select_coco_subject_items(subject, coco_tr, coco_val)
    m_path.write_text(json.dumps({"subject": subject, "tr": tr_c, "va": va_c, "te": te_c, "extra": extra}), encoding="utf-8")
    return tr_c, va_c, te_c, extra


def _load_oid_val_supplement_items(subject: str) -> Tuple[List[dict], List[dict]]:
    """Load Open Images `validation` positive supplement items (split deterministically 88% tr / 12% va)."""
    m_path = COCO_SHARED / "oid_manifests" / f"oid_validation_{subject}.json"
    if not m_path.exists():
        return [], []
    m = json.loads(m_path.read_text(encoding="utf-8"))
    tr_supp, va_supp = [], []
    for it in m["items"]:
        if it["role"] != "pos":
            continue
        img_p = OID_IMG_CACHE / it["split"] / f"{it['image_id']}.jpg"
        if not img_p.exists():
            continue
        ent = {
            "id": it["id"],
            "source": "openimages_v7_val",
            "local_path": str(img_p.relative_to(WORK_ROOT)).replace("\\", "/"),
            "role": "pos_oid_norm",
            "anns_norm": it["anns_norm"],
            "excl_norm": it["excl_norm"],
        }
        if oid_hash_is_val(it["image_id"]):
            va_supp.append(ent)
        else:
            tr_supp.append(ent)
    return tr_supp, va_supp


def _extract_subject_split(
    subject: str,
    items: List[dict],
    rng: np.random.Generator,
    is_train: bool,
    dic: str,
    max_pos: int,
    max_neg_same: int,
    max_neg_mis: int,
    max_neg_gen: int,
    max_neg_dom: int,
    extract_s2: bool = True,
) -> Tuple[List[np.ndarray], List[np.ndarray], List[int], List[str], List[np.ndarray], List[np.ndarray], List[int], List[str]]:
    sp = get_subject_spec(subject)
    s1_i, s1_l, s1_t, s1_id = [], [], [], []
    s2_i, s2_l, s2_t, s2_id = [], [], [], []
    c_pos = c_same = c_mis = c_gen = c_dom = 0

    order = list(items)
    rng.shuffle(order)

    for it in tqdm(order, desc=f"{subject}:{dic}:{'tr' if is_train else 'ev'}"):
        p = WORK_ROOT / it["local_path"]
        if not p.exists():
            continue
        gray = imread_gray_unicode(p)
        if gray is None or min(gray.shape) < 64:
            continue
        H, W = gray.shape
        sid = it["id"]
        role = it["role"]

        if role in ("pos", "pos_oid_norm"):
            if role == "pos":
                anns_boxes = [a["bbox"] for a in it["anns"]]
                excl_boxes = it["excl"]
            else:
                anns_boxes = []
                for a in it["anns_norm"]:
                    x1, y1, x2, y2 = a["norm_xyxy"]
                    bw, bh = (x2 - x1) * W, (y2 - y1) * H
                    if bw >= 32 and bh >= 22 and bw * bh >= 1100:
                        anns_boxes.append([x1 * W, y1 * H, bw, bh])
                excl_boxes = [
                    [x1 * W, y1 * H, (x2 - x1) * W, (y2 - y1) * H]
                    for x1, y1, x2, y2 in it["excl_norm"]
                ]

            anns_sorted = sorted(anns_boxes, key=lambda b: b[2] * b[3], reverse=True)[:4]
            for bx, by, bw, bh in anns_sorted:
                if c_pos >= max_pos:
                    break
                ar = bw / max(bh, 1.0)
                if not accept_for_dic(subject, ar, dic, rng, is_train):
                    continue

                el, er, nose = compute_subject_anchors(subject, bx, by, bw, bh)
                cx, cy = bx + 0.5 * bw, by + 0.5 * bh
                base_span = max(bw, bh)
                vb = float(compute_view_bucket(subject, ar))

                if is_train:
                    max_zm = 2.50 if subject in ("airplane", "train") else (2.35 if dic == "dicB" else 2.20)
                    specs = [
                        (float(rng.uniform(1.36, 1.54)), float(rng.uniform(-0.025, 0.025)), float(rng.uniform(-0.025, 0.025)), 1.0),
                        (float(rng.uniform(0.88, 1.14)), float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                        (float(rng.uniform(1.14, 1.42)), float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
                        (float(rng.uniform(1.48, 1.90)), float(rng.uniform(-0.11, 0.11)), float(rng.uniform(-0.11, 0.11)), 0.0),
                        (float(rng.uniform(1.82, max_zm)), float(rng.uniform(-0.11, 0.11)), float(rng.uniform(-0.11, 0.11)), 0.0),
                    ]
                else:
                    if subject in ("airplane", "train", "motorcycle"):
                        specs = [
                            (1.44, 0.0, 0.0, 1.0),
                            (0.96, float(rng.uniform(-0.05, 0.05)), float(rng.uniform(-0.05, 0.05)), 0.0),
                            (1.22, float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                            (1.86, float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
                        ]
                    else:
                        specs = [
                            (1.44, 0.0, 0.0, 1.0),
                            (1.04, float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                            (1.84, float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
                        ]

                for zm, jx, jy, is_pk in specs:
                    sz = base_span * zm
                    x0 = cx + jx * sz - 0.5 * sz
                    y0 = cy + jy * sz - 0.5 * sz
                    crop = crop_square_subject(gray, x0, y0, sz, 64, sp.border_pad_max_frac)
                    if crop is None:
                        continue
                    elx, ely = (el[0] - x0) / sz, (el[1] - y0) / sz
                    erx, ery = (er[0] - x0) / sz, (er[1] - y0) / sz
                    nx, ny = (nose[0] - x0) / sz, (nose[1] - y0) / sz
                    if not (
                        0.06 <= elx <= 0.94 and 0.06 <= erx <= 0.94
                        and 0.06 <= ely <= 0.94 and 0.06 <= ery <= 0.94
                        and 0.06 <= nx <= 0.94 and 0.06 <= ny <= 0.94
                        and erx - elx >= 0.04
                    ):
                        continue
                    s1_i.append(crop)
                    s1_l.append(np.array([1.0, is_pk, elx, ely, erx, ery, nx, ny, ar, vb], dtype=np.float32))
                    s1_t.append(0)
                    s1_id.append(sid)
                    c_pos += 1

                    if extract_s2 and is_pk > 0.5:
                        s2_sz = max(16.0, sz * 0.28)
                        for ex, ey in (el, er):
                            jfx = float(rng.uniform(-0.14, 0.14) if is_train else rng.uniform(-0.08, 0.08))
                            jfy = float(rng.uniform(-0.14, 0.14) if is_train else rng.uniform(-0.08, 0.08))
                            p2 = crop_square_subject(
                                gray, ex - jfx * s2_sz - 0.5 * s2_sz, ey - jfy * s2_sz - 0.5 * s2_sz, s2_sz, 24, 0.25
                            )
                            if p2 is not None:
                                s2_i.append(p2)
                                s2_l.append(np.array([1.0, jfx, jfy], dtype=np.float32))
                                s2_t.append(0)
                                s2_id.append(sid)
                            ang = float(rng.uniform(0, 2 * np.pi))
                            rad = float(rng.uniform(0.50, 0.92)) * s2_sz
                            p2n = crop_square_subject(
                                gray, ex + rad * np.cos(ang) - 0.5 * s2_sz, ey + rad * np.sin(ang) - 0.5 * s2_sz, s2_sz, 24, 0.25
                            )
                            if p2n is not None:
                                s2_i.append(p2n)
                                s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                                s2_t.append(2)
                                s2_id.append(sid)

                # Rotated banking / lean crop in training (exact affine-transformed anchors!)
                if is_train and c_pos < max_pos and sp.train_rot_deg >= 6.0:
                    ang_deg = float(rng.uniform(-sp.train_rot_deg, sp.train_rot_deg))
                    if abs(ang_deg) >= 3.0:
                        sz_r = base_span * float(rng.uniform(1.28, 1.85))
                        res_r = _crop_rotated_square(
                            gray,
                            cx + float(rng.uniform(-0.05, 0.05)) * sz_r,
                            cy + float(rng.uniform(-0.05, 0.05)) * sz_r,
                            sz_r, ang_deg, 64,
                        )
                        if res_r is not None:
                            crop_r, M_r = res_r
                            pts = np.array([[el[0], el[1], 1.0], [er[0], er[1], 1.0], [nose[0], nose[1], 1.0]], dtype=np.float64)
                            tpts = (pts @ M_r.T) / 64.0
                            elx, ely = float(tpts[0, 0]), float(tpts[0, 1])
                            erx, ery = float(tpts[1, 0]), float(tpts[1, 1])
                            nx, ny = float(tpts[2, 0]), float(tpts[2, 1])
                            dl = float(np.hypot(elx - nx, ely - ny))
                            dr = float(np.hypot(erx - nx, ery - ny))
                            sym = min(dl, dr) / max(dl, dr, 1e-6)
                            if (
                                0.06 <= elx <= 0.94 and 0.06 <= erx <= 0.94
                                and 0.06 <= ely <= 0.94 and 0.06 <= ery <= 0.94
                                and 0.06 <= nx <= 0.94 and 0.06 <= ny <= 0.94
                                and erx - elx >= 0.06 and sym >= 0.92
                            ):
                                s1_i.append(crop_r)
                                s1_l.append(np.array([1.0, 0.0, elx, ely, erx, ery, nx, ny, ar, vb], dtype=np.float32))
                                s1_t.append(0)
                                s1_id.append(sid)
                                c_pos += 1

                # Hard misaligned / partial negative (tag=2)
                if c_mis < max_neg_mis:
                    for _ in range(2 if is_train else 1):
                        if rng.random() < 0.60:
                            sz = base_span * float(rng.uniform(1.2, 1.8))
                            ang = float(rng.uniform(0, 2 * np.pi))
                            dist = float(rng.uniform(0.46, 0.76)) * sz
                            x0 = cx + dist * np.cos(ang) - 0.5 * sz
                            y0 = cy + dist * np.sin(ang) - 0.5 * sz
                        else:
                            sz = base_span * float(rng.uniform(0.20, 0.36))
                            x0 = bx + float(rng.uniform(0.0, max(1.0, bw - sz * 0.5))) - 0.25 * sz
                            y0 = by + float(rng.uniform(0.0, max(1.0, bh - sz * 0.5))) - 0.25 * sz
                        if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.22 for eb in excl_boxes):
                            continue
                        crop = crop_square_subject(gray, x0, y0, sz, 64, 0.20)
                        if crop is not None:
                            s1_i.append(crop)
                            s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                            s1_t.append(2)
                            s1_id.append(sid)
                            c_mis += 1

            # Same-scene background negative (tag=1, IoU < 0.04; captures tracks/wires/roads/runways!)
            if c_same < max_neg_same:
                n_try = (5 if subject == "train" else 4) if is_train else 2
                md = min(H, W)
                got = 0
                for _ in range(n_try * 3):
                    if got >= n_try or c_same >= max_neg_same:
                        break
                    sz = float(rng.uniform(0.18, 0.65) * md)
                    if sz < 40:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.04 for eb in excl_boxes):
                        continue
                    crop = crop_square_subject(gray, x0, y0, sz, 64, 0.15)
                    if crop is not None:
                        s1_i.append(crop)
                        s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                        s1_t.append(1)
                        s1_id.append(sid)
                        c_same += 1
                        got += 1
                        if extract_s2 and got == 1:
                            s2_i.append(cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA))
                            s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_t.append(1)
                            s2_id.append(sid)

        elif role == "neg_domain":
            if c_dom < max_neg_dom:
                n_crops = 8 if is_train else 4
                md = min(H, W)
                for k in range(n_crops):
                    if c_dom >= max_neg_dom:
                        break
                    sz = float(rng.uniform(0.20, 0.85) * md)
                    if sz < 40:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    crop = crop_square_subject(gray, x0, y0, sz, 64, 0.15)
                    if crop is not None:
                        s1_i.append(crop)
                        s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                        s1_t.append(6)
                        s1_id.append(sid)
                        c_dom += 1
                        if extract_s2 and k < 2:
                            s2_i.append(cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA))
                            s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_t.append(4)
                            s2_id.append(sid)

        elif role == "neg_gen":
            if c_gen < max_neg_gen:
                n_crops = 7 if is_train else 4
                md = min(H, W)
                for k in range(n_crops):
                    if c_gen >= max_neg_gen:
                        break
                    sz = float(rng.uniform(0.22, 0.85) * md)
                    if sz < 44:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    crop = crop_square_subject(gray, x0, y0, sz, 64, 0.15)
                    if crop is not None:
                        s1_i.append(crop)
                        s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                        s1_t.append(3)
                        s1_id.append(sid)
                        c_gen += 1
                        if extract_s2 and k < 2:
                            s2_i.append(cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA))
                            s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_t.append(1)
                            s2_id.append(sid)

    return s1_i, s1_l, s1_t, s1_id, s2_i, s2_l, s2_t, s2_id


def _sample_bio_from_shared(
    bio_npz: dict, split: str, n_s1: int, n_s2: int, rng: np.random.Generator, bird_boost: bool = False
) -> Tuple[List[np.ndarray], List[str], List[np.ndarray], List[str]]:
    x1 = bio_npz[f"{split}_s1_x"]
    id1 = bio_npz[f"{split}_s1_img_id"]
    c1 = bio_npz[f"{split}_s1_cls"]
    x2 = bio_npz[f"{split}_s2_x"]
    id2 = bio_npz[f"{split}_s2_img_id"]

    # Optional extra bird weighting for airplane
    if bird_boost:
        w = np.where(c1 == "bird", 2.2, 1.0)
        w /= w.sum()
        idx1 = rng.choice(len(x1), size=min(n_s1, len(x1)), replace=False, p=w)
    else:
        idx1 = rng.choice(len(x1), size=min(n_s1, len(x1)), replace=False)

    idx2 = rng.choice(len(x2), size=min(n_s2, len(x2)), replace=False) if n_s2 > 0 else np.array([], dtype=np.int64)
    return (
        [x1[int(k)] for k in idx1],
        [str(id1[int(k)]) for k in idx1],
        [x2[int(k)] for k in idx2],
        [str(id2[int(k)]) for k in idx2],
    )


def build_subject_dataset(
    subject: str,
    coco_tr: dict,
    coco_val: dict,
    bio_data: dict,
    workers: int = 48,
) -> dict:
    cfg = SUBJECT_COCO_CFG[subject]
    subj_dir = VEHICLES_ROOT / subject
    proc_dir = subj_dir / "processed"
    proc_dir.mkdir(parents=True, exist_ok=True)
    ood_dir = OOD_ROOT / subject
    ood_npz_p = ood_dir / f"aed2_{subject}_ood_v2.npz"
    ood_ff_p = ood_dir / f"ood_fullframe_{subject}.json"

    if not ood_npz_p.exists():
        raise FileNotFoundError(f"Missing external OOD NPZ {ood_npz_p}; run vehicles_oid_builder.py first!")

    print(f"\n================ Building subject: {subject.upper()} ================", flush=True)
    tr_coco, va_coco, te_coco, coco_extra = load_or_select_coco_subject_items(subject, coco_tr, coco_val)

    # Download needed COCO JPEGs into shared cache
    jobs = [
        (it["id"], it["url"], WORK_ROOT / it["local_path"])
        for it in (tr_coco + va_coco + te_coco)
    ]
    download_coco_jpegs(jobs, workers=workers, label=f"COCO-{subject}")

    # Filter to present files on disk + append Open Images validation training supplement
    tr_oid, va_oid = _load_oid_val_supplement_items(subject)
    tr_items = [it for it in tr_coco if (WORK_ROOT / it["local_path"]).exists()] + tr_oid
    va_items = [it for it in va_coco if (WORK_ROOT / it["local_path"]).exists()] + va_oid
    te_items = [it for it in te_coco if (WORK_ROOT / it["local_path"]).exists()]

    # Verify strict ID disjointness before cropping!
    tr_ids = {it["id"] for it in tr_items}
    va_ids = {it["id"] for it in va_items}
    te_ids = {it["id"] for it in te_items}
    assert tr_ids.isdisjoint(va_ids) and tr_ids.isdisjoint(te_ids) and va_ids.isdisjoint(te_ids)

    print(
        f"[{subject}] Split images: tr={len(tr_items)} (oid_supp={len(tr_oid)}), "
        f"va={len(va_items)} (oid_supp={len(va_oid)}), te={len(te_items)}",
        flush=True,
    )

    # Load COMBINED OOD MD5s FIRST (read each array ONCE to avoid repeated zip decompression!)
    with np.load(ood_npz_p, allow_pickle=False) as oz:
        ood_da_x = oz["dica_x"]
        ood_db_x = oz["dicb_x"]
        ood_s2_x = oz["s2_x"]
        ood_da_tag = oz["dica_tag"]
    ood_md5_all = (
        {hashlib.md5(ood_da_x[i].tobytes()).digest() for i in range(len(ood_da_x))}
        | {hashlib.md5(ood_db_x[i].tobytes()).digest() for i in range(len(ood_db_x))}
    )
    ood_md5_s2 = {hashlib.md5(ood_s2_x[i].tobytes()).digest() for i in range(len(ood_s2_x))}
    ood_pure_neg = ood_da_x[np.isin(ood_da_tag, [3, 6])].copy()
    del ood_da_x, ood_db_x, ood_s2_x, ood_da_tag

    s2_pools = {"tr": ([], [], [], []), "va": ([], [], [], []), "te": ([], [], [], [])}
    raw_dics = {}
    bird_boost = (subject == "airplane")

    for dic_idx, dic in enumerate(("dicA", "dicB")):
        rng = np.random.default_rng(cfg["seed"] + 500 + dic_idx * 77)
        tr_i, tr_l, tr_t, tr_id, s2_tr_i, s2_tr_l, s2_tr_t, s2_tr_id = _extract_subject_split(
            subject, tr_items, rng, True, dic,
            max_pos=cfg["max_pos_tr"], max_neg_same=cfg["max_neg_same_tr"],
            max_neg_mis=cfg["max_neg_mis_tr"], max_neg_gen=cfg["max_neg_gen_tr"],
            max_neg_dom=cfg["max_neg_dom_tr"], extract_s2=True,
        )
        va_i, va_l, va_t, va_id, s2_va_i, s2_va_l, s2_va_t, s2_va_id = _extract_subject_split(
            subject, va_items, rng, False, dic,
            max_pos=3800, max_neg_same=1500, max_neg_mis=1000, max_neg_gen=1500, max_neg_dom=1000, extract_s2=True,
        )
        te_i, te_l, te_t, te_id, s2_te_i, s2_te_l, s2_te_t, s2_te_id = _extract_subject_split(
            subject, te_items, rng, False, dic,
            max_pos=4200, max_neg_same=1600, max_neg_mis=1000, max_neg_gen=1600, max_neg_dom=1000, extract_s2=True,
        )

        # Append shared biological washout negatives (tag=4 for S1, tag=3 for S2)
        for split_k, (i_l, l_l, t_l, id_l), (s2i, s2l, s2t, s2id), n1, n2 in [
            ("tr", (tr_i, tr_l, tr_t, tr_id), (s2_tr_i, s2_tr_l, s2_tr_t, s2_tr_id), cfg["bio_tr"], 1800),
            ("va", (va_i, va_l, va_t, va_id), (s2_va_i, s2_va_l, s2_va_t, s2_va_id), 1000, 350),
            ("te", (te_i, te_l, te_t, te_id), (s2_te_i, s2_te_l, s2_te_t, s2_te_id), 1000, 350),
        ]:
            b1_x, b1_id, b2_x, b2_id = _sample_bio_from_shared(bio_data, split_k, n1, n2, rng, bird_boost=bird_boost)
            neg_lbl = np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32)
            for im, sid in zip(b1_x, b1_id):
                i_l.append(im); l_l.append(neg_lbl); t_l.append(4); id_l.append(sid)
            s2_neg_lbl = np.array([0.0, 0.0, 0.0], dtype=np.float32)
            for im2, sid2 in zip(b2_x, b2_id):
                s2i.append(im2); s2l.append(s2_neg_lbl); s2t.append(3); s2id.append(sid2)

        raw_dics[dic] = {
            "te": (te_i, te_l, te_t, te_id),
            "va": (va_i, va_l, va_t, va_id),
            "tr": (tr_i, tr_l, tr_t, tr_id),
        }
        s2_pools["tr"][0].extend(s2_tr_i); s2_pools["tr"][1].extend(s2_tr_l); s2_pools["tr"][2].extend(s2_tr_t); s2_pools["tr"][3].extend(s2_tr_id)
        s2_pools["va"][0].extend(s2_va_i); s2_pools["va"][1].extend(s2_va_l); s2_pools["va"][2].extend(s2_va_t); s2_pools["va"][3].extend(s2_va_id)
        s2_pools["te"][0].extend(s2_te_i); s2_pools["te"][1].extend(s2_te_l); s2_pools["te"][2].extend(s2_te_t); s2_pools["te"][3].extend(s2_te_id)

    # GLOBAL cross-dic MD5 deduplication in strict priority order: ood_all -> te_all -> va_all -> tr_all!
    te_dedup = {}
    te_md5_all: Set[bytes] = set()
    for dic in ("dicA", "dicB"):
        te_x, te_y, te_tg, te_sid, h_te = _dedup_stage1(*raw_dics[dic]["te"], ood_md5_all)
        te_dedup[dic] = (te_x, te_y, te_tg, te_sid)
        te_md5_all |= h_te

    va_dedup = {}
    va_md5_all: Set[bytes] = set()
    for dic in ("dicA", "dicB"):
        va_x, va_y, va_tg, va_sid, h_va = _dedup_stage1(*raw_dics[dic]["va"], ood_md5_all | te_md5_all)
        va_dedup[dic] = (va_x, va_y, va_tg, va_sid)
        va_md5_all |= h_va

    tr_dedup = {}
    tr_md5_all: Set[bytes] = set()
    for dic in ("dicA", "dicB"):
        tr_x, tr_y, tr_tg, tr_sid, h_tr = _dedup_stage1(*raw_dics[dic]["tr"], ood_md5_all | te_md5_all | va_md5_all)
        tr_dedup[dic] = (tr_x, tr_y, tr_tg, tr_sid)
        tr_md5_all |= h_tr

    assert len(tr_md5_all & va_md5_all) == 0 and len(tr_md5_all & te_md5_all) == 0 and len(va_md5_all & te_md5_all) == 0
    assert len(tr_md5_all & ood_md5_all) == 0 and len(va_md5_all & ood_md5_all) == 0 and len(te_md5_all & ood_md5_all) == 0

    dic_summaries = {}
    te_pure_neg_crops: List[np.ndarray] = []
    for dic, out_name in (("dicA", f"aed2_{subject}_dica_v2.npz"), ("dicB", f"aed2_{subject}_dicb_v2.npz")):
        tr_x, tr_y, tr_tg, tr_sid = tr_dedup[dic]
        va_x, va_y, va_tg, va_sid = va_dedup[dic]
        te_x, te_y, te_tg, te_sid = te_dedup[dic]
        out_npz = proc_dir / out_name
        np.savez_compressed(
            out_npz,
            tr_x=tr_x, tr_y=tr_y, tr_tag=tr_tg, tr_img_id=tr_sid,
            va_x=va_x, va_y=va_y, va_tag=va_tg, va_img_id=va_sid,
            te_x=te_x, te_y=te_y, te_tag=te_tg, te_img_id=te_sid,
        )
        dic_summaries[dic] = {
            "path": str(out_npz.relative_to(subj_dir)).replace("\\", "/"),
            "size_mb": round(out_npz.stat().st_size / 1e6, 2),
            "tr": {"total": int(len(tr_y)), "pos": int((tr_y[:, 0] > 0.5).sum()), "neg": int((tr_y[:, 0] < 0.5).sum())},
            "va": {"total": int(len(va_y)), "pos": int((va_y[:, 0] > 0.5).sum()), "neg": int((va_y[:, 0] < 0.5).sum())},
            "te": {"total": int(len(te_y)), "pos": int((te_y[:, 0] > 0.5).sum()), "neg": int((te_y[:, 0] < 0.5).sum())},
        }
        print(
            f"[{subject}:{dic}] Saved {out_npz.name} ({out_npz.stat().st_size/1e6:.1f} MB) | "
            f"tr={len(tr_y):,} (pos={int((tr_y[:,0]>0.5).sum()):,}), "
            f"va={len(va_y):,} (pos={int((va_y[:,0]>0.5).sum()):,}), "
            f"te={len(te_y):,} (pos={int((te_y[:,0]>0.5).sum()):,})",
            flush=True,
        )
        if dic == "dicA":
            pure_m = np.isin(te_tg, [3, 6])
            te_pure_neg_crops.extend(te_x[pure_m])

    # Merge & dedup Stage-2 OV9 NPZ (`ood -> te -> va -> tr`) with img_ids!
    te2_x, te2_y, te2_t, te2_sid, h2_te = _dedup_stage2(*s2_pools["te"], ood_md5_s2)
    va2_x, va2_y, va2_t, va2_sid, h2_va = _dedup_stage2(*s2_pools["va"], ood_md5_s2 | h2_te)
    tr2_x, tr2_y, tr2_t, tr2_sid, h2_tr = _dedup_stage2(*s2_pools["tr"], ood_md5_s2 | h2_te | h2_va)
    s2_npz = proc_dir / f"aed2_{subject}_s2_v2.npz"
    np.savez_compressed(
        s2_npz,
        tr_x=tr2_x, tr_y=tr2_y, tr_tag=tr2_t, tr_img_id=tr2_sid,
        va_x=va2_x, va_y=va2_y, va_tag=va2_t, va_img_id=va2_sid,
        te_x=te2_x, te_y=te2_y, te_tag=te2_t, te_img_id=te2_sid,
    )
    print(
        f"[{subject}:S2] Saved {s2_npz.name} ({s2_npz.stat().st_size/1e6:.1f} MB) | "
        f"tr={len(tr2_y):,} (pos={int((tr2_y[:,0]>0.5).sum()):,}), "
        f"va={len(va2_y):,} (pos={int((va2_y[:,0]>0.5).sum()):,}), "
        f"te={len(te2_y):,} (pos={int((te2_y[:,0]>0.5).sum()):,})",
        flush=True,
    )

    # Build 500 Dark-Double-Dot Adversarial Suite strictly from `te` + `ood` 0-target backgrounds!
    adv_bg = np.concatenate([np.stack(te_pure_neg_crops), ood_pure_neg], axis=0)
    dark_dots_500 = make_dark_twin_dot_suite(adv_bg, seed=cfg["seed"] + 808, n=500)
    adv_domain_250 = _make_domain_adv_suite(subject, adv_bg, seed=cfg["seed"] + 909, n=250)
    dd_npz = proc_dir / f"aed2_{subject}_dark_dots_500.npz"
    np.savez_compressed(dd_npz, dark_dots_x=dark_dots_500, adv_domain_x=adv_domain_250)

    # Build `fullframe_manifest.json` (100% disjoint tr_pure_neg / va_cal_* / te_ff_* / ood_ff_*)
    tr_pure_neg = [
        {
            "id": it["id"],
            "path": it["local_path"],
            "source": it["source"],
            "domain": "domain_distractor" if it["role"] == "neg_domain" else "general",
        }
        for it in tr_coco
        if it["role"] in ("neg_gen", "neg_domain") and it.get("mining_safe", True) and (WORK_ROOT / it["local_path"]).exists()
    ]
    va_cal_gen = [
        {"id": it["id"], "path": it["local_path"], "source": "coco_train2017_va", "domain": "general"}
        for it in va_coco
        if it["role"] == "neg_gen" and (WORK_ROOT / it["local_path"]).exists()
    ]
    va_cal_dom = [
        {"id": it["id"], "path": it["local_path"], "source": "coco_train2017_va", "domain": "domain_distractor"}
        for it in va_coco
        if it["role"] == "neg_domain" and (WORK_ROOT / it["local_path"]).exists()
    ]
    te_ff_pos = [
        {
            "id": it["id"],
            "path": it["local_path"],
            "source": "coco_val2017",
            "bboxes": [[round(v, 2) for v in a["bbox"]] for a in it["anns"]],
        }
        for it in te_coco
        if it["role"] == "pos" and (WORK_ROOT / it["local_path"]).exists()
    ][:120]
    te_ff_neg_gen = [
        {"id": it["id"], "path": it["local_path"], "source": "coco_val2017", "domain": "general"}
        for it in te_coco
        if it["role"] == "neg_gen" and (WORK_ROOT / it["local_path"]).exists()
    ][:120]
    te_ff_neg_dom = [
        {"id": it["id"], "path": it["local_path"], "source": "coco_val2017", "domain": "domain_distractor"}
        for it in te_coco
        if it["role"] == "neg_domain" and (WORK_ROOT / it["local_path"]).exists()
    ][:80]

    ood_ff_meta = json.loads(ood_ff_p.read_text(encoding="utf-8")) if ood_ff_p.exists() else {}
    ff_manifest = {
        "schema_version": SCHEMA_VERSION,
        "subject": subject,
        "tr_pure_neg": tr_pure_neg,
        "va_cal_neg_gen": va_cal_gen,
        "va_cal_neg_domain": va_cal_dom,
        "te_ff_pos": te_ff_pos,
        "te_ff_neg_gen": te_ff_neg_gen,
        "te_ff_neg_domain": te_ff_neg_dom,
        "ood_ff_pos": ood_ff_meta.get("ood_ff_pos", [])[:120],
        "ood_ff_neg": ood_ff_meta.get("ood_ff_neg", [])[:120],
    }
    ff_p = proc_dir / "fullframe_manifest.json"
    ff_p.write_text(json.dumps(ff_manifest, indent=2), encoding="utf-8")

    # Build `dataset_manifest.json`
    ds_manifest = {
        "schema_version": SCHEMA_VERSION,
        "subject": subject,
        "dica_npz": f"processed/aed2_{subject}_dica_v2.npz",
        "dicb_npz": f"processed/aed2_{subject}_dicb_v2.npz",
        "s2_npz": f"processed/aed2_{subject}_s2_v2.npz",
        "dark_dots_npz": f"processed/aed2_{subject}_dark_dots_500.npz",
        "ood_npz": f"../../ood_eval/{subject}/aed2_{subject}_ood_v2.npz",
        "fullframe_manifest": "processed/fullframe_manifest.json",
        "shared_bio_washout": "../../coco_shared/bio_washout/bio_washout_crops_v2.npz",
        "dedup_order": ["ood", "te", "va", "tr"],
        "md5_cross_split_overlap": 0,
        "image_id_cross_split_overlap": 0,
        "stage1_summary": dic_summaries,
        "stage2_summary": {
            "tr": {"total": int(len(tr2_y)), "pos": int((tr2_y[:, 0] > 0.5).sum())},
            "va": {"total": int(len(va2_y)), "pos": int((va2_y[:, 0] > 0.5).sum())},
            "te": {"total": int(len(te2_y)), "pos": int((te2_y[:, 0] > 0.5).sum())},
        },
        "ood_summary": ood_ff_meta.get("stats", {}),
        "extra_meta": coco_extra,
    }
    ds_m_p = subj_dir / "dataset_manifest.json"
    ds_m_p.write_text(json.dumps(ds_manifest, indent=2), encoding="utf-8")

    # Immediately run official v2 contract validator!
    rep = validate_subject_dataset(subject, dataset_dir=subj_dir, ood_dir=ood_dir, work_root=WORK_ROOT)
    val_out = proc_dir / "contract_validation_report.json"
    val_out.write_text(json.dumps(rep, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if not rep["passed"]:
        print(f"[FAIL] Contract validation failed for {subject}:", flush=True)
        for e in rep["errors"]:
            print(f"  ERR: {e}", flush=True)
        raise RuntimeError(f"Contract validation failed for {subject}")
    print(f"[CONTRACT-PASS] {subject.upper()} passed ALL SA_AED2_SA07 v2 checks with 0 errors!", flush=True)
    return rep


def main() -> None:
    ap = argparse.ArgumentParser(description="Build SA_AED2_SA07 v2 datasets for Car, Airplane, Train, Motorcycle")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_bio = sub.add_parser("bio", help="Build shared COCO zero-vehicle bio washout pool")
    p_bio.add_argument("--workers", type=int, default=48)
    p_bio.add_argument("--force", action="store_true")

    p_oid = sub.add_parser("oid", help="Build Open Images V7 OOD eval + validation train supplement")
    p_oid.add_argument("--subjects", nargs="+", default=["car", "airplane", "train", "motorcycle"])
    p_oid.add_argument("--workers", type=int, default=32)

    p_pre = sub.add_parser("prefetch-coco", help="Pre-download COCO train2017/val2017 JPEGs for specified subjects")
    p_pre.add_argument("--subjects", nargs="+", default=["car", "airplane", "train", "motorcycle"])
    p_pre.add_argument("--workers", type=int, default=36)

    p_b = sub.add_parser("build", help="Build specified vehicle subjects (requires bio + oid ready)")
    p_b.add_argument("--subjects", nargs="+", default=["car", "airplane", "train", "motorcycle"])
    p_b.add_argument("--workers", type=int, default=48)

    p_all = sub.add_parser("all", help="Run bio + oid + build for all 4 vehicle subjects")
    p_all.add_argument("--subjects", nargs="+", default=["car", "airplane", "train", "motorcycle"])
    p_all.add_argument("--workers", type=int, default=48)

    args = ap.parse_args()

    if args.cmd == "bio":
        build_shared_bio_washout(workers=args.workers, force=args.force)
        return

    if args.cmd == "oid":
        oid_manifests_dir = COCO_SHARED / "oid_manifests"
        oid_manifests_dir.mkdir(parents=True, exist_ok=True)
        t_m = build_oid_selection("test", args.subjects)
        v_m = build_oid_selection("validation", args.subjects)
        all_m = []
        for s, m in t_m.items():
            (oid_manifests_dir / f"oid_test_{s}.json").write_text(json.dumps(m), encoding="utf-8")
            all_m.append(m)
        for s, m in v_m.items():
            (oid_manifests_dir / f"oid_validation_{s}.json").write_text(json.dumps(m), encoding="utf-8")
            all_m.append(m)
        download_oid_images(all_m, workers=args.workers)
        for idx, s in enumerate(args.subjects):
            pack_ood_npz_for_subject(s, t_m[s], seed=20270500 + idx * 100)
        return

    if args.cmd == "prefetch-coco":
        print("[COCO] Loading instances_train2017.json & instances_val2017.json for prefetch ...", flush=True)
        coco_tr = load_coco_json("annotations/instances_train2017.json")
        coco_val = load_coco_json("annotations/instances_val2017.json")
        for s in args.subjects:
            tr_c, va_c, te_c, _ = load_or_select_coco_subject_items(s, coco_tr, coco_val)
            jobs = [(it["id"], it["url"], WORK_ROOT / it["local_path"]) for it in (tr_c + va_c + te_c)]
            download_coco_jpegs(jobs, workers=args.workers, label=f"PREFETCH-{s}")
        return

    if args.cmd in ("build", "all"):
        if args.cmd == "all":
            build_shared_bio_washout(workers=args.workers)
            oid_manifests_dir = COCO_SHARED / "oid_manifests"
            oid_manifests_dir.mkdir(parents=True, exist_ok=True)
            t_m = build_oid_selection("test", args.subjects)
            v_m = build_oid_selection("validation", args.subjects)
            all_m = []
            for s, m in t_m.items():
                (oid_manifests_dir / f"oid_test_{s}.json").write_text(json.dumps(m), encoding="utf-8")
                all_m.append(m)
            for s, m in v_m.items():
                (oid_manifests_dir / f"oid_validation_{s}.json").write_text(json.dumps(m), encoding="utf-8")
                all_m.append(m)
            download_oid_images(all_m, workers=min(args.workers, 32))
            for idx, s in enumerate(args.subjects):
                pack_ood_npz_for_subject(s, t_m[s], seed=20270500 + idx * 100)

        if not BIO_NPZ.exists():
            build_shared_bio_washout(workers=args.workers)

        bio_data = dict(np.load(BIO_NPZ, allow_pickle=False))
        need_coco_json = any(not (VEHICLES_ROOT / s / "coco_manifest.json").exists() for s in args.subjects)
        if need_coco_json:
            print("[COCO] Loading instances_train2017.json & instances_val2017.json ...", flush=True)
            coco_tr = load_coco_json("annotations/instances_train2017.json")
            coco_val = load_coco_json("annotations/instances_val2017.json")
        else:
            coco_tr = coco_val = None

        for s in args.subjects:
            build_subject_dataset(s, coco_tr, coco_val, bio_data, workers=args.workers)
            gc.collect()


if __name__ == "__main__":
    main()
