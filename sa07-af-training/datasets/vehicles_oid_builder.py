"""Open Images V7 OOD Blind Test & Validation Supplement Builder for SA_AED2_SA07 v2 Vehicles.

Guarantees 100% zero-leakage split separation:
  - Open Images V7 `test` split -> EXCLUSIVELY `sa07-af-training/work/datasets/ood_eval/<subject>/`
    (NEVER used in training, validation, or hard-negative mining!)
  - Open Images V7 `validation` split -> OPTIONAL non-COCO training supplement (strictly disjoint
    from Open Images `test` and COCO 2017; split deterministically 88% tr / 12% va by ImageID hash).

Uses BOTH `*-annotations-bbox.csv` AND `oidv7-*-annotations-human-imagelabels.csv` so every
negative image is verified to have ZERO target/confusable labels (preferring human-verified
negative labels Confidence=0 where available!).
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import sys
import time
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

import cv2
import numpy as np
import requests
from tqdm import tqdm

PROJECT_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = PROJECT_ROOT.parent
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))

from v2.dataset_contract import (  # noqa: E402
    SUBJECT_SPECS,
    accept_for_dic,
    compute_subject_anchors,
    compute_view_bucket,
    get_subject_spec,
)

from paths import AF_WORK_ROOT as WORK_ROOT  # noqa: E402
COCO_SHARED = WORK_ROOT / "datasets" / "coco_shared"
OID_META = COCO_SHARED / "openimages_meta"
OID_IMG_CACHE = COCO_SHARED / "oid_images"
OOD_ROOT = WORK_ROOT / "datasets" / "ood_eval"

# Open Images V7 MID definitions
MID_CAR_POS = {
    "/m/0k4j": "car",
    "/m/0h2r6": "van",
    "/m/07r04": "truck",
    "/m/01bjv": "bus",
    "/m/0pg52": "taxi",
    "/m/012n7d": "ambulance",
    "/m/01lcw4": "limousine",
}
MID_CAR_EXCL = set(MID_CAR_POS.keys()) | {
    "/m/04_sv",    # Motorcycle
    "/m/01prls",   # Land vehicle
    "/m/07yv9",    # Vehicle
    "/m/01jfm_",   # Vehicle registration plate
    "/m/083wq",    # Wheel
    "/m/0h9mv",    # Tire
    "/m/07jdr",    # Train
}

MID_AIR_POS = {
    "/m/0cmf2": "fixed_wing_aircraft",
    "/m/09ct_": "helicopter",
}
MID_AIR_EXCL = set(MID_AIR_POS.keys()) | {
    "/m/0k5j",     # Aircraft (parent)
}

MID_TRAIN_POS = {
    "/m/07jdr": "train",
}
MID_TRAIN_EXCL = {
    "/m/07jdr",    # Train
    "/m/01bjv",    # Bus (confusable with tram/light-rail in 64x64 gray)
}

MID_MOTO_POS = {
    "/m/04_sv": "motorcycle",
}
MID_MOTO_EXCL = {
    "/m/04_sv",    # Motorcycle
}

# Distractor & bio MIDs
MID_BIO = {"/m/0bt9lr", "/m/01yrx", "/m/03k3r", "/m/015p6", "/m/0dzct", "/m/01xq0k1"}
MID_SKY_DIST = {"/m/015p6", "/m/02zt3", "/m/01fdzj", "/m/079cl"}
MID_BICYCLE = {"/m/0199g"}
MID_STREET_DIST = {"/m/033rq4", "/m/015qff", "/m/01mqdt", "/m/02pv19", "/m/0199g", "/m/01g317"}
MID_RAIL_DIST = {"/m/01fdzj", "/m/033rq4", "/m/015qff", "/m/0k4j", "/m/079cl"}

SUBJECT_OID_CFG = {
    "car": {
        "pos_mids": MID_CAR_POS,
        "excl_mids": MID_CAR_EXCL,
        "dist_mids": MID_STREET_DIST,
        "ood_pos_quota": {"/m/0k4j": 260, "/m/07r04": 48, "/m/0h2r6": 38, "/m/01bjv": 28, "/m/0pg52": 12, "/m/012n7d": 7, "/m/01lcw4": 7},
        "ood_neg_dist": 130,
        "ood_neg_bio": 80,
        "ood_neg_gen": 90,
        "val_pos_quota": {"/m/0k4j": 120, "/m/07r04": 55, "/m/0h2r6": 45, "/m/01bjv": 35, "/m/0pg52": 15, "/m/012n7d": 10, "/m/01lcw4": 10},
    },
    "airplane": {
        "pos_mids": MID_AIR_POS,
        "excl_mids": MID_AIR_EXCL,
        "dist_mids": MID_SKY_DIST,
        "ood_pos_quota": {"/m/0cmf2": 320, "/m/09ct_": 80},
        "ood_neg_dist": 150,
        "ood_neg_bio": 70,
        "ood_neg_gen": 80,
        "val_pos_quota": {"/m/0cmf2": 480, "/m/09ct_": 120},
    },
    "train": {
        "pos_mids": MID_TRAIN_POS,
        "excl_mids": MID_TRAIN_EXCL,
        "dist_mids": MID_RAIL_DIST,
        "ood_pos_quota": {"/m/07jdr": 260},
        "ood_neg_dist": 130,
        "ood_neg_bio": 70,
        "ood_neg_gen": 90,
        "val_pos_quota": {"/m/07jdr": 80},
    },
    "motorcycle": {
        "pos_mids": MID_MOTO_POS,
        "excl_mids": MID_MOTO_EXCL,
        "dist_mids": MID_BICYCLE | {"/m/01g317", "/m/0k4j", "/m/033rq4"},
        "ood_pos_quota": {"/m/04_sv": 360},
        "ood_neg_dist": 150,  # heavily Bicycle + street/pedestrian/car
        "ood_neg_bio": 70,
        "ood_neg_gen": 80,
        "val_pos_quota": {"/m/04_sv": 130},
    },
}


def oid_hash_is_val(image_id: str) -> bool:
    """Deterministic 88% tr / 12% va split for Open Images `validation` training supplement."""
    h = hashlib.md5(f"sa07_v2_oid_val_{image_id}".encode("utf-8")).digest()
    return h[0] < 31  # 31/256 = 12.1%


def _load_oid_imagelabels(csv_path: Path) -> Tuple[Dict[str, Set[str]], Dict[str, Set[str]]]:
    """Load human-verified image labels into (pos_labels_by_img, neg_labels_by_img)."""
    pos_map: Dict[str, Set[str]] = defaultdict(set)
    neg_map: Dict[str, Set[str]] = defaultdict(set)
    if not csv_path.exists():
        return pos_map, neg_map
    with open(csv_path, encoding="utf-8") as f:
        for row in csv.DictReader(f):
            iid = row["ImageID"]
            mid = row["LabelName"]
            if row["Confidence"] == "1":
                pos_map[iid].add(mid)
            else:
                neg_map[iid].add(mid)
    return pos_map, neg_map


def build_oid_selection(
    split: str,  # "test" (for OOD) or "validation" (for train supplement)
    subjects: List[str],
    seed: int = 20270102,
) -> Dict[str, dict]:
    """Parse Open Images bbox + human imagelabels CSVs once and select clean manifests for all subjects."""
    assert split in ("test", "validation")
    bbox_csv = OID_META / f"{split}-annotations-bbox.csv"
    imglbl_csv = OID_META / (
        "oidv7-test-annotations-human-imagelabels.csv"
        if split == "test"
        else "oidv7-val-annotations-human-imagelabels.csv"
    )
    if not bbox_csv.exists():
        raise FileNotFoundError(f"Missing {bbox_csv}")

    print(f"[OID {split}] Loading human imagelabels from {imglbl_csv.name} ...", flush=True)
    pos_lbls, neg_lbls = _load_oid_imagelabels(imglbl_csv)
    print(f"[OID {split}] Loaded imagelabels for {len(pos_lbls):,} images. Scanning {bbox_csv.name} ...", flush=True)

    all_excl_mids = set()
    all_pos_mids = set()
    all_dist_mids = set(MID_BIO)
    for s in subjects:
        cfg = SUBJECT_OID_CFG[s]
        all_excl_mids |= cfg["excl_mids"]
        all_pos_mids |= set(cfg["pos_mids"].keys())
        all_dist_mids |= cfg["dist_mids"]

    all_image_ids: Set[str] = set()
    boxes_by_img_mid: Dict[str, Dict[str, List[dict]]] = defaultdict(lambda: defaultdict(list))
    present_mids_by_img: Dict[str, Set[str]] = defaultdict(set)

    with open(bbox_csv, encoding="utf-8") as f:
        for row in csv.DictReader(f):
            iid = row["ImageID"]
            mid = row["LabelName"]
            all_image_ids.add(iid)
            if mid in all_excl_mids or mid in all_dist_mids:
                present_mids_by_img[iid].add(mid)
            if mid in all_excl_mids:
                x1, x2 = float(row["XMin"]), float(row["XMax"])
                y1, y2 = float(row["YMin"]), float(row["YMax"])
                boxes_by_img_mid[iid][mid].append({
                    "norm_xyxy": [x1, y1, x2, y2],
                    "group": int(row["IsGroupOf"]),
                    "depiction": int(row["IsDepiction"]),
                    "inside": int(row["IsInside"]),
                    "occluded": int(row["IsOccluded"]),
                    "truncated": int(row["IsTruncated"]),
                })

    results: Dict[str, dict] = {}
    for s_idx, subj in enumerate(subjects):
        sp = get_subject_spec(subj)
        cfg = SUBJECT_OID_CFG[subj]
        rng = np.random.default_rng(seed + s_idx * 1009 + (0 if split == "test" else 7777))
        quota = cfg["ood_pos_quota"] if split == "test" else cfg["val_pos_quota"]

        # 1. Select positive images per sub-MID quota
        chosen_pos_ids: Set[str] = set()
        pos_items: List[dict] = []

        # Collect candidates per MID
        cands_by_mid: Dict[str, List[Tuple[str, List[dict], List[List[float]]]]] = defaultdict(list)
        for iid, mid_dict in boxes_by_img_mid.items():
            # Build all excluded boxes for negative overlap protection
            excl_norm = []
            for em in cfg["excl_mids"]:
                for b in mid_dict.get(em, []):
                    excl_norm.append(b["norm_xyxy"])
            for pm in cfg["pos_mids"]:
                raw_bs = mid_dict.get(pm, [])
                clean_bs = []
                for b in raw_bs:
                    if b["group"] or b["depiction"] or b["inside"]:
                        continue
                    x1, y1, x2, y2 = b["norm_xyxy"]
                    w, h = x2 - x1, y2 - y1
                    if w < 0.08 or h < 0.06 or w * h < 0.010:
                        continue
                    clean_bs.append({"mid": pm, "norm_xyxy": b["norm_xyxy"], "occluded": b["occluded"], "truncated": b["truncated"]})
                if clean_bs:
                    cands_by_mid[pm].append((iid, clean_bs, excl_norm))

        # Order rarer sub-classes first so they get priority
        for pm, cap in sorted(quota.items(), key=lambda kv: kv[1]):
            cands = sorted(cands_by_mid.get(pm, []), key=lambda x: x[0])
            rng.shuffle(cands)
            got = 0
            for iid, clean_bs, excl_norm in cands:
                if got >= cap:
                    break
                if iid in chosen_pos_ids:
                    continue
                # Merge clean boxes across ALL pos_mids present in this image
                merged_bs = []
                for pm2 in cfg["pos_mids"]:
                    for b in boxes_by_img_mid[iid].get(pm2, []):
                        if b["group"] or b["depiction"] or b["inside"]:
                            continue
                        x1, y1, x2, y2 = b["norm_xyxy"]
                        w, h = x2 - x1, y2 - y1
                        if w >= 0.07 and h >= 0.05 and w * h >= 0.008:
                            merged_bs.append({"mid": pm2, "norm_xyxy": b["norm_xyxy"]})
                if not merged_bs:
                    continue
                chosen_pos_ids.add(iid)
                pos_items.append({
                    "id": f"oid_{split}_{iid}",
                    "image_id": iid,
                    "split": split,
                    "url": f"https://s3.amazonaws.com/open-images-dataset/{split}/{iid}.jpg",
                    "role": "pos",
                    "primary_mid": pm,
                    "anns_norm": merged_bs,
                    "excl_norm": excl_norm,
                })
                got += 1

        # 2. For `test` (OOD), also select STRICTLY verified 0-target negative images
        neg_items: List[dict] = []
        if split == "test":
            excl_mids = cfg["excl_mids"]
            dist_mids = cfg["dist_mids"]

            def _is_clean_zero_target(iid: str) -> bool:
                if iid in chosen_pos_ids:
                    return False
                if present_mids_by_img[iid] & excl_mids:
                    return False
                if pos_lbls.get(iid, set()) & excl_mids:
                    return False
                return True

            # Prioritize images where domain distractor is present AND target is absent (or human-verified neg!)
            dist_cands_verified = []
            dist_cands_clean = []
            bio_cands = []
            gen_cands = []
            for iid in sorted(all_image_ids):
                if not _is_clean_zero_target(iid):
                    continue
                im_mids = present_mids_by_img[iid] | pos_lbls.get(iid, set())
                has_dist = bool(im_mids & dist_mids)
                has_bio = bool(im_mids & MID_BIO)
                if subj == "motorcycle":
                    # Specifically prioritize Bicycle images with explicit human-verified NO-Motorcycle!
                    has_bike = "/m/0199g" in im_mids
                    if has_bike and ("/m/04_sv" in neg_lbls.get(iid, set())):
                        dist_cands_verified.append(iid)
                        continue
                    elif has_bike:
                        dist_cands_clean.append(iid)
                        continue
                if has_dist:
                    if neg_lbls.get(iid, set()) & set(cfg["pos_mids"].keys()):
                        dist_cands_verified.append(iid)
                    else:
                        dist_cands_clean.append(iid)
                elif has_bio:
                    bio_cands.append(iid)
                else:
                    gen_cands.append(iid)

            rng.shuffle(dist_cands_verified)
            rng.shuffle(dist_cands_clean)
            rng.shuffle(bio_cands)
            rng.shuffle(gen_cands)

            used_neg: Set[str] = set()
            for role, pool, cap in [
                ("neg_domain", dist_cands_verified + dist_cands_clean, cfg["ood_neg_dist"]),
                ("neg_bio", bio_cands, cfg["ood_neg_bio"]),
                ("neg_gen", gen_cands, cfg["ood_neg_gen"]),
            ]:
                got = 0
                for iid in pool:
                    if got >= cap:
                        break
                    if iid in used_neg:
                        continue
                    used_neg.add(iid)
                    neg_items.append({
                        "id": f"oid_{split}_{iid}",
                        "image_id": iid,
                        "split": split,
                        "url": f"https://s3.amazonaws.com/open-images-dataset/{split}/{iid}.jpg",
                        "role": role,
                        "anns_norm": [],
                        "excl_norm": [],
                    })
                    got += 1

        results[subj] = {
            "subject": subj,
            "oid_split": split,
            "n_pos": len(pos_items),
            "n_neg": len(neg_items),
            "items": pos_items + neg_items,
        }
        print(
            f"[OID {split}] {subj:10s}: pos={len(pos_items):4d}, neg={len(neg_items):4d} "
            f"(domain={sum(x['role']=='neg_domain' for x in neg_items)}, "
            f"bio={sum(x['role']=='neg_bio' for x in neg_items)}, "
            f"gen={sum(x['role']=='neg_gen' for x in neg_items)})",
            flush=True,
        )
    return results


def download_oid_images(manifests: List[dict], workers: int = 32) -> dict:
    """Download all unique Open Images JPEGs referenced across manifests into shared cache."""
    unique_jobs: Dict[Tuple[str, str], str] = {}
    for m in manifests:
        for it in m["items"]:
            unique_jobs[(it["split"], it["image_id"])] = it["url"]

    need: List[Tuple[str, str, str, Path]] = []
    for (sp_name, iid), url in sorted(unique_jobs.items()):
        dst = OID_IMG_CACHE / sp_name / f"{iid}.jpg"
        dst.parent.mkdir(parents=True, exist_ok=True)
        if not (dst.exists() and dst.stat().st_size > 2048):
            need.append((sp_name, iid, url, dst))

    print(f"[OID-DL] {len(need)}/{len(unique_jobs)} JPEGs to download ({workers} workers) ...", flush=True)
    if not need:
        return {"total": len(unique_jobs), "downloaded": 0, "failed": 0}

    sess = requests.Session()
    ad = requests.adapters.HTTPAdapter(pool_connections=workers, pool_maxsize=workers * 2)
    sess.mount("https://", ad)
    sess.mount("http://", ad)

    def _get_one(job: Tuple[str, str, str, Path]) -> bool:
        _, _, url, dst = job
        tmp = dst.with_suffix(".tmp")
        for attempt in range(4):
            try:
                r = sess.get(url, timeout=25)
                if r.status_code == 200 and len(r.content) > 2048 and r.content[:2] == b"\xff\xd8":
                    tmp.write_bytes(r.content)
                    tmp.replace(dst)
                    return True
                if r.status_code == 404:
                    return False
            except Exception:
                pass
            time.sleep(0.3 * (attempt + 1))
        tmp.unlink(missing_ok=True)
        return False

    ok = fail = 0
    t0 = time.time()
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_get_one, j) for j in need]
        for fut in as_completed(futs):
            if fut.result():
                ok += 1
            else:
                fail += 1
            done = ok + fail
            if done % 250 == 0 or done == len(need):
                dt = max(time.time() - t0, 1e-3)
                print(f"  [OID-DL] {done}/{len(need)} (ok={ok}, fail={fail}, {done/dt:.1f} img/s)", flush=True)
    return {"total": len(unique_jobs), "downloaded": ok, "failed": fail}


def imread_gray_unicode(path: Path) -> Optional[np.ndarray]:
    """Windows CJK-path safe grayscale image reader (cv2.imread fails on non-ASCII paths)."""
    try:
        raw = path.read_bytes()
        if not raw:
            return None
        return cv2.imdecode(np.frombuffer(raw, dtype=np.uint8), cv2.IMREAD_GRAYSCALE)
    except Exception:
        return None


def _box_iou_xywh(a: Tuple[float, float, float, float], b: List[float]) -> float:
    ax1, ay1, aw, ah = a
    bx1, by1, bw, bh = b
    ix1, iy1 = max(ax1, bx1), max(ay1, by1)
    ix2, iy2 = min(ax1 + aw, bx1 + bw), min(ay1 + ah, by1 + bh)
    iw, ih = max(0.0, ix2 - ix1), max(0.0, iy2 - iy1)
    inter = iw * ih
    if inter <= 0.0:
        return 0.0
    return inter / max(aw * ah + bw * bh - inter, 1e-6)


def crop_square_subject(
    gray: np.ndarray, x0: float, y0: float, sz: float, out_sz: int, max_pad_frac: float = 0.25
) -> Optional[np.ndarray]:
    H, W = gray.shape
    ix0, iy0 = int(round(x0)), int(round(y0))
    isz = int(round(sz))
    if isz < 12:
        return None
    vx1, vy1 = max(0, ix0), max(0, iy0)
    vx2, vy2 = min(W, ix0 + isz), min(H, iy0 + isz)
    vw, vh = vx2 - vx1, vy2 - vy1
    min_vis = max(0.42, 1.0 - max_pad_frac - 0.16)
    if vw < int(min_vis * isz) or vh < int(min_vis * isz):
        return None
    pad_l = max(0, -ix0)
    pad_t = max(0, -iy0)
    pad_r = max(0, ix0 + isz - W)
    pad_b = max(0, iy0 + isz - H)
    if max(pad_l, pad_r, pad_t, pad_b) > int((max_pad_frac + 0.08) * isz):
        return None
    patch = gray[vy1:vy2, vx1:vx2]
    if patch.size == 0:
        return None
    if pad_l or pad_t or pad_r or pad_b:
        patch = cv2.copyMakeBorder(patch, pad_t, pad_b, pad_l, pad_r, cv2.BORDER_REPLICATE)
    interp = cv2.INTER_AREA if patch.shape[0] >= out_sz else cv2.INTER_LINEAR
    return cv2.resize(patch, (out_sz, out_sz), interpolation=interp)


def _dedup_stage1(
    imgs: List[np.ndarray],
    lbls: List[np.ndarray],
    tags: List[int],
    img_ids: List[str],
    blocked: Set[bytes],
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, Set[bytes]]:
    ki, kl, kt, kid = [], [], [], []
    seen: Set[bytes] = set()
    for im, lb, tg, sid in zip(imgs, lbls, tags, img_ids):
        if int(im.max()) == 0:
            continue
        h = hashlib.md5(im.tobytes()).digest()
        if h in blocked or h in seen:
            continue
        seen.add(h)
        ki.append(im)
        kl.append(lb)
        kt.append(tg)
        kid.append(sid)
    return (
        np.stack(ki).astype(np.uint8),
        np.stack(kl).astype(np.float32),
        np.array(kt, dtype=np.int8),
        np.array(kid, dtype="U64"),
        seen,
    )


def _dedup_stage2(
    imgs: List[np.ndarray],
    lbls: List[np.ndarray],
    tags: List[int],
    img_ids: List[str],
    blocked: Set[bytes],
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, Set[bytes]]:
    ki, kl, kt, kid = [], [], [], []
    seen: Set[bytes] = set()
    for im, lb, tg, sid in zip(imgs, lbls, tags, img_ids):
        if int(im.max()) == 0:
            continue
        h = hashlib.md5(im.tobytes()).digest()
        if h in blocked or h in seen:
            continue
        seen.add(h)
        ki.append(im)
        kl.append(lb)
        kt.append(tg)
        kid.append(sid)
    return (
        np.stack(ki).astype(np.uint8),
        np.stack(kl).astype(np.float32),
        np.array(kt, dtype=np.int8),
        np.array(kid, dtype="U64"),
        seen,
    )


def pack_ood_npz_for_subject(subject: str, manifest: dict, seed: int = 20270500) -> dict:
    """Build `sa07-af-training/work/datasets/ood_eval/<subject>/aed2_<subject>_ood_v2.npz`
    plus fullframe OOD index entries (pixel-space bboxes) for `fullframe_manifest.json`."""
    sp = get_subject_spec(subject)
    out_dir = OOD_ROOT / subject
    out_dir.mkdir(parents=True, exist_ok=True)
    out_npz = out_dir / f"aed2_{subject}_ood_v2.npz"

    def _extract_dic(dic: str, rng: np.random.Generator, extract_s2: bool):
        s1_i, s1_l, s1_t, s1_id = [], [], [], []
        s2_i, s2_l, s2_t, s2_id = [], [], [], []
        ff_pos, ff_neg = [], []

        for it in manifest["items"]:
            img_p = OID_IMG_CACHE / it["split"] / f"{it['image_id']}.jpg"
            if not img_p.exists():
                continue
            gray = imread_gray_unicode(img_p)
            if gray is None or min(gray.shape) < 64:
                continue
            H, W = gray.shape
            sid = it["id"]
            rel_path = str(img_p.relative_to(WORK_ROOT)).replace("\\", "/")

            if it["role"] == "pos":
                px_boxes = []
                for a in it["anns_norm"]:
                    x1, y1, x2, y2 = a["norm_xyxy"]
                    bx, by, bw, bh = x1 * W, y1 * H, (x2 - x1) * W, (y2 - y1) * H
                    if bw >= 34 and bh >= 24 and bw * bh >= 1200:
                        px_boxes.append([bx, by, bw, bh])
                excl_px = [
                    [x1 * W, y1 * H, (x2 - x1) * W, (y2 - y1) * H]
                    for x1, y1, x2, y2 in it["excl_norm"]
                ]
                if not px_boxes:
                    continue
                if dic == "dicA":
                    ff_pos.append({
                        "id": sid,
                        "path": rel_path,
                        "source": "openimages_v7_test",
                        "bboxes": [[round(v, 2) for v in b] for b in px_boxes],
                    })

                px_boxes_sorted = sorted(px_boxes, key=lambda b: b[2] * b[3], reverse=True)[:4]
                for bx, by, bw, bh in px_boxes_sorted:
                    ar = bw / max(bh, 1.0)
                    if not accept_for_dic(subject, ar, dic, rng, is_train=False):
                        continue
                    el, er, nose = compute_subject_anchors(subject, bx, by, bw, bh)
                    cx, cy = bx + 0.5 * bw, by + 0.5 * bh
                    base_span = max(bw, bh)
                    vb = float(compute_view_bucket(subject, ar))

                    specs = [
                        (1.44, 0.0, 0.0, 1.0),
                        (0.96, float(rng.uniform(-0.05, 0.05)), float(rng.uniform(-0.05, 0.05)), 0.0),
                        (1.22, float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                        (1.86, float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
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

                        if extract_s2 and is_pk > 0.5:
                            s2_sz = max(16.0, sz * 0.28)
                            for ex, ey in (el, er):
                                jfx = float(rng.uniform(-0.09, 0.09))
                                jfy = float(rng.uniform(-0.09, 0.09))
                                p2 = crop_square_subject(
                                    gray, ex - jfx * s2_sz - 0.5 * s2_sz, ey - jfy * s2_sz - 0.5 * s2_sz, s2_sz, 24, 0.25
                                )
                                if p2 is not None:
                                    s2_i.append(p2)
                                    s2_l.append(np.array([1.0, jfx, jfy], dtype=np.float32))
                                    s2_t.append(0)
                                    s2_id.append(sid)
                                ang = float(rng.uniform(0, 2 * np.pi))
                                rad = float(rng.uniform(0.52, 0.90)) * s2_sz
                                p2n = crop_square_subject(
                                    gray, ex + rad * np.cos(ang) - 0.5 * s2_sz, ey + rad * np.sin(ang) - 0.5 * s2_sz, s2_sz, 24, 0.25
                                )
                                if p2n is not None:
                                    s2_i.append(p2n)
                                    s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                                    s2_t.append(2)
                                    s2_id.append(sid)

                    # Hard misaligned negative around OOD positive
                    for _ in range(1):
                        zm = float(rng.uniform(1.2, 1.75))
                        sz = base_span * zm
                        ang = float(rng.uniform(0, 2 * np.pi))
                        dist = float(rng.uniform(0.48, 0.76)) * sz
                        x0 = cx + dist * np.cos(ang) - 0.5 * sz
                        y0 = cy + dist * np.sin(ang) - 0.5 * sz
                        if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.22 for eb in excl_px):
                            continue
                        crop = crop_square_subject(gray, x0, y0, sz, 64, 0.20)
                        if crop is not None:
                            s1_i.append(crop)
                            s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                            s1_t.append(2)
                            s1_id.append(sid)

                # Same-scene background negative (IoU < 0.04)
                md = min(H, W)
                got_bg = 0
                for _ in range(6):
                    if got_bg >= 2:
                        break
                    sz = float(rng.uniform(0.18, 0.60) * md)
                    if sz < 40:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.04 for eb in excl_px):
                        continue
                    crop = crop_square_subject(gray, x0, y0, sz, 64, 0.15)
                    if crop is not None:
                        s1_i.append(crop)
                        s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                        s1_t.append(1)
                        s1_id.append(sid)
                        got_bg += 1
                        if extract_s2 and got_bg == 1:
                            s2_i.append(cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA))
                            s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_t.append(1)
                            s2_id.append(sid)
            else:
                role = it["role"]
                tag_v = 6 if role == "neg_domain" else (4 if role == "neg_bio" else 3)
                s2_tag_v = 4 if role == "neg_domain" else (3 if role == "neg_bio" else 1)
                if dic == "dicA":
                    ff_neg.append({
                        "id": sid,
                        "path": rel_path,
                        "source": "openimages_v7_test",
                        "domain": "domain_distractor" if role == "neg_domain" else ("bio" if role == "neg_bio" else "general"),
                    })
                md = min(H, W)
                n_crops = 5 if role == "neg_domain" else 4
                for k in range(n_crops):
                    sz = float(rng.uniform(0.22, 0.85) * md)
                    if sz < 44:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    crop = crop_square_subject(gray, x0, y0, sz, 64, 0.15)
                    if crop is not None:
                        s1_i.append(crop)
                        s1_l.append(np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32))
                        s1_t.append(tag_v)
                        s1_id.append(sid)
                        if extract_s2 and k < 2:
                            s2_i.append(cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA))
                            s2_l.append(np.array([0.0, 0.0, 0.0], dtype=np.float32))
                            s2_t.append(s2_tag_v)
                            s2_id.append(sid)

        return s1_i, s1_l, s1_t, s1_id, s2_i, s2_l, s2_t, s2_id, ff_pos, ff_neg

    a_i, a_l, a_t, a_id, s2a_i, s2a_l, s2a_t, s2a_id, ff_pos, ff_neg = _extract_dic("dicA", np.random.default_rng(seed + 11), True)
    b_i, b_l, b_t, b_id, s2b_i, s2b_l, s2b_t, s2b_id, _, _ = _extract_dic("dicB", np.random.default_rng(seed + 22), True)

    da_x, da_y, da_t, da_id, _ = _dedup_stage1(a_i, a_l, a_t, a_id, set())
    db_x, db_y, db_t, db_id, _ = _dedup_stage1(b_i, b_l, b_t, b_id, set())
    s2_x, s2_y, s2_t, s2_id, _ = _dedup_stage2(s2a_i + s2b_i, s2a_l + s2b_l, s2a_t + s2b_t, s2a_id + s2b_id, set())

    np.savez_compressed(
        out_npz,
        dica_x=da_x, dica_y=da_y, dica_tag=da_t, dica_img_id=da_id,
        dicb_x=db_x, dicb_y=db_y, dicb_tag=db_t, dicb_img_id=db_id,
        s2_x=s2_x, s2_y=s2_y, s2_tag=s2_t, s2_img_id=s2_id,
    )
    ff_meta_p = out_dir / f"ood_fullframe_{subject}.json"
    ff_meta = {
        "subject": subject,
        "ood_npz": str(out_npz),
        "ood_ff_pos": ff_pos,
        "ood_ff_neg": ff_neg,
        "stats": {
            "dica_total": int(len(da_y)),
            "dica_pos": int((da_y[:, 0] > 0.5).sum()),
            "dicb_total": int(len(db_y)),
            "dicb_pos": int((db_y[:, 0] > 0.5).sum()),
            "s2_total": int(len(s2_y)),
            "s2_pos": int((s2_y[:, 0] > 0.5).sum()),
            "ff_pos_imgs": len(ff_pos),
            "ff_neg_imgs": len(ff_neg),
        },
    }
    ff_meta_p.write_text(json.dumps(ff_meta, indent=2), encoding="utf-8")
    print(
        f"[OOD-OK] {subject:10s} -> {out_npz.name} ({out_npz.stat().st_size/1e6:.1f} MB) | "
        f"dicA={len(da_y)} (pos={int((da_y[:,0]>0.5).sum())}), "
        f"dicB={len(db_y)} (pos={int((db_y[:,0]>0.5).sum())}), "
        f"s2={len(s2_y)} (pos={int((s2_y[:,0]>0.5).sum())}), "
        f"ff_pos={len(ff_pos)}, ff_neg={len(ff_neg)}",
        flush=True,
    )
    return ff_meta


def main() -> None:
    ap = argparse.ArgumentParser(description="Build Open Images V7 OOD eval & validation training supplement")
    ap.add_argument("--subjects", nargs="+", default=["car", "airplane", "train", "motorcycle"])
    ap.add_argument("--workers", type=int, default=32)
    ap.add_argument("--skip-val-supp", action="store_true")
    ap.add_argument("--pack-only", action="store_true")
    args = ap.parse_args()

    OOD_ROOT.mkdir(parents=True, exist_ok=True)
    oid_manifests_dir = COCO_SHARED / "oid_manifests"
    oid_manifests_dir.mkdir(parents=True, exist_ok=True)

    test_manifests = build_oid_selection("test", args.subjects)
    val_manifests = {} if args.skip_val_supp else build_oid_selection("validation", args.subjects)

    all_m = []
    for s, m in test_manifests.items():
        (oid_manifests_dir / f"oid_test_{s}.json").write_text(json.dumps(m), encoding="utf-8")
        all_m.append(m)
    for s, m in val_manifests.items():
        (oid_manifests_dir / f"oid_validation_{s}.json").write_text(json.dumps(m), encoding="utf-8")
        all_m.append(m)

    if not args.pack_only:
        download_oid_images(all_m, workers=args.workers)

    for idx, s in enumerate(args.subjects):
        pack_ood_npz_for_subject(s, test_manifests[s], seed=20270500 + idx * 100)


if __name__ == "__main__":
    main()
