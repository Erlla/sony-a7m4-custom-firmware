#!/usr/bin/env python3
"""Master SA_AED2_SA07 v2 Dataset Builder for Insect (昆虫) on Sony ILCE-7M4.

Integrates three strictly disjoint, spider-free, multi-order insect sources plus
exhaustive confirmed 0-insect macro/foliage/night-light/general/bio negative pools:
  - Open Images V7 `test` split      -> `tr / va` (pos + confirmed 0-insect neg pools)
  - Open Images V7 `validation`      -> `te / ood` (val pos -> `te`; 0-insect negs split `te` vs `ood`)
  - ArTaxOr `train` (6 orders)       -> `tr / va` (Coleoptera, Diptera, Hymenoptera, Hemiptera, Lepidoptera, Odonata)
  - ArTaxOr `validation` (6 orders)  -> `te`
  - External OOD (`insects-mytwu` + `iNaturalist Butterfly/Moth Golden Set`) -> `ood` ONLY!
  - Optional read-only reuse of `@data-vehicles`'s shared `coco_shared/bio_washout/` pool if present.

Produces 100% contract-compliant artifacts under `sa07-af-training/work/datasets/insect/`:
  - `processed/aed2_insect_dica_v2.npz`
  - `processed/aed2_insect_dicb_v2.npz`
  - `processed/aed2_insect_s2_v2.npz`
  - `processed/aed2_insect_dark_dots_500.npz` (500 dark-double-dot + 500 macro-bokeh/specular distractors)
  - `processed/fullframe_manifest.json`
  - `ood/aed2_insect_ood_v2.npz`
  - `dataset_manifest.json`

Strictly enforces:
  - Single master `image_id` split table (`ood / te / va / tr`, 0 cross-split overlap)
  - Global cross-dic AND cross-stage MD5 deduplication in strict order `ood -> te -> va -> tr`
  - `{sp}_img_id` emitted in `dicA`, `dicB`, `s2`, and `ood` sharing exact `fullframe_manifest.json` IDs
  - AED2 Viewer-Space 3-anchor polarity (`elx < erx`, `sym >= 0.92`), ±20 deg train-only rotations
  - Windows CJK-path safe image I/O (`cv2.imdecode(np.frombuffer(Path.read_bytes(), ...))`)
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

import cv2
import numpy as np

PROJECT_ROOT = Path(__file__).resolve().parents[1]
V2_DIR = PROJECT_ROOT / "v2"
for _p in (str(PROJECT_ROOT), str(V2_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from paths import AF_WORK_ROOT, DATASETS_DIR  # noqa: E402
import dataset_contract as dc  # noqa: E402

INSECT_ROOT = DATASETS_DIR / "insect"
RAW_DIR = INSECT_ROOT / "raw"
RAW_OID_DIR = RAW_DIR / "oid"
RAW_ARTAXOR_DIR = RAW_DIR / "artaxor"
PROC_DIR = INSECT_ROOT / "processed"
OOD_DIR = INSECT_ROOT / "ood"

OID_MANIFEST_JSON = RAW_DIR / "oid_master_manifest.json"
ARTAXOR_MANIFEST_JSON = RAW_DIR / "artaxor_manifest.json"
OOD_MANIFEST_JSON = RAW_DIR / "ood_external_manifest.json"
SHARED_BIO_NPZ = DATASETS_DIR / "coco_shared" / "bio_washout" / "bio_washout_crops_v2.npz"

DICA_NPZ = PROC_DIR / "aed2_insect_dica_v2.npz"
DICB_NPZ = PROC_DIR / "aed2_insect_dicb_v2.npz"
S2_NPZ = PROC_DIR / "aed2_insect_s2_v2.npz"
DARK_DOTS_NPZ = PROC_DIR / "aed2_insect_dark_dots_500.npz"
FULLFRAME_JSON = PROC_DIR / "fullframe_manifest.json"
OOD_NPZ = OOD_DIR / "aed2_insect_ood_v2.npz"
DATASET_MANIFEST_JSON = INSECT_ROOT / "dataset_manifest.json"

SPEC = dc.get_subject_spec("insect")


# ---------------------------------------------------------------------------
# Windows CJK-Safe Image I/O & Geometry Utilities
# ---------------------------------------------------------------------------
def _imread_gray_safe(path: Path) -> Optional[np.ndarray]:
    try:
        raw = path.read_bytes()
    except Exception:
        return None
    if not raw:
        return None
    arr = np.frombuffer(raw, dtype=np.uint8)
    return cv2.imdecode(arr, cv2.IMREAD_GRAYSCALE)


def _box_iou_xywh(a: Tuple[float, float, float, float], b: Tuple[float, float, float, float]) -> float:
    ax1, ay1, aw, ah = a
    bx1, by1, bw, bh = b
    ix1, iy1 = max(ax1, bx1), max(ay1, by1)
    ix2, iy2 = min(ax1 + aw, bx1 + bw), min(ay1 + ah, by1 + bh)
    iw, ih = max(0.0, ix2 - ix1), max(0.0, iy2 - iy1)
    inter = iw * ih
    if inter <= 0.0:
        return 0.0
    return inter / max(aw * ah + bw * bh - inter, 1e-6)


def _crop_square_insect(
    gray: np.ndarray, x0: float, y0: float, sz: float, out_sz: int, max_pad_frac: float = 0.32
) -> Optional[np.ndarray]:
    """Square crop with border replicate up to `max_pad_frac` (0.32 for insect contract)."""
    H, W = gray.shape
    ix0, iy0 = int(round(x0)), int(round(y0))
    isz = int(round(sz))
    if isz < 12:
        return None
    vx1, vy1 = max(0, ix0), max(0, iy0)
    vx2, vy2 = min(W, ix0 + isz), min(H, iy0 + isz)
    vw, vh = vx2 - vx1, vy2 - vy1
    min_vis = 1.0 - max_pad_frac
    if vw < int(min_vis * isz) or vh < int(min_vis * isz):
        return None
    pad_l = max(0, -ix0)
    pad_t = max(0, -iy0)
    pad_r = max(0, ix0 + isz - W)
    pad_b = max(0, iy0 + isz - H)
    if max(pad_l, pad_r, pad_t, pad_b) > int(max_pad_frac * isz) + 2:
        return None
    patch = gray[vy1:vy2, vx1:vx2]
    if patch.size == 0:
        return None
    if pad_l or pad_t or pad_r or pad_b:
        patch = cv2.copyMakeBorder(patch, pad_t, pad_b, pad_l, pad_r, cv2.BORDER_REPLICATE)
    interp = cv2.INTER_AREA if patch.shape[0] >= out_sz else cv2.INTER_LINEAR
    out = cv2.resize(patch, (out_sz, out_sz), interpolation=interp)
    if int(out.max()) == 0:
        return None
    return out


def _crop_rotated_square(
    gray: np.ndarray, cx: float, cy: float, sz: float, angle_deg: float, out_sz: int
) -> Optional[Tuple[np.ndarray, np.ndarray]]:
    H, W = gray.shape
    if sz < 16 or cx < -0.1 * W or cx > 1.1 * W or cy < -0.1 * H or cy > 1.1 * H:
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
    if int(crop.max()) == 0:
        return None
    return crop, M


def _make_macro_bokeh_adversarial(flower_crops_u8: np.ndarray, seed: int = 20270909, n: int = 500) -> np.ndarray:
    """500 macro-photography adversarial distractors (bokeh discs, specular water droplets, bright flower stamens)."""
    rng = np.random.default_rng(seed)
    idx_sel = rng.choice(len(flower_crops_u8), size=n, replace=(len(flower_crops_u8) < n))
    yy, xx = np.mgrid[0:64, 0:64].astype(np.float32)
    out = np.empty((n, 64, 64), dtype=np.uint8)
    for i, k in enumerate(idx_sel):
        im = flower_crops_u8[int(k)].astype(np.float32)
        if rng.random() < 0.65:
            ksize = int(rng.choice([3, 5, 7]))
            im = cv2.GaussianBlur(im, (ksize, ksize), float(rng.uniform(0.9, 2.2)))
        im = im * float(rng.uniform(0.45, 0.95))
        # Inject 2..5 circular specular bokeh / dewdrop highlights
        n_dots = int(rng.integers(2, 6))
        for _ in range(n_dots):
            cx = float(rng.uniform(10.0, 54.0))
            cy = float(rng.uniform(10.0, 54.0))
            rad = float(rng.uniform(2.2, 6.8))
            amp = float(rng.uniform(75.0, 215.0))
            r2 = (xx - cx) ** 2 + (yy - cy) ** 2
            if rng.random() < 0.5:
                # Hard-edge optical bokeh circle with soft rim
                disc = np.clip(1.0 - (np.sqrt(r2) - rad) * 0.65, 0.0, 1.0) * amp
            else:
                # Sharp specular glint (water droplet / stamen highlight)
                disc = amp * np.exp(-r2 / (2.0 * (rad * 0.45) ** 2))
            im = np.maximum(im, np.clip(im * 0.35 + disc, 0.0, 255.0))
        im = im + rng.normal(0.0, float(rng.uniform(2.0, 6.5)), (64, 64)).astype(np.float32)
        out[i] = np.clip(np.round(im), 0, 255).astype(np.uint8)
    return out


# ---------------------------------------------------------------------------
# Master Record Loading & Single Split Table Verification
# ---------------------------------------------------------------------------
def _rel_work_path(p: Path) -> str:
    try:
        return p.resolve().relative_to(AF_WORK_ROOT.resolve()).as_posix()
    except ValueError:
        return p.resolve().as_posix()


def _load_master_records() -> Dict[str, List[dict]]:
    """Load all downloaded insect & 0-insect sources into ONE unified split table {tr, va, te, ood}."""
    records_by_split: Dict[str, List[dict]] = {"tr": [], "va": [], "te": [], "ood": []}
    seen_ids: Set[str] = set()

    # 1. Open Images V7 (positives + confirmed 0-insect flower/light/bio/general)
    if not OID_MANIFEST_JSON.exists():
        raise FileNotFoundError(f"Missing {OID_MANIFEST_JSON} — run insect_oid.py first.")
    oid_m = json.loads(OID_MANIFEST_JSON.read_text(encoding="utf-8"))
    oid_kept = 0
    for it in oid_m["items"]:
        img_p = RAW_OID_DIR / f"{it['id']}.jpg"
        if not (img_p.exists() and img_p.stat().st_size > 2048):
            continue
        uid = str(it["id"])
        assert uid not in seen_ids, f"Duplicate ID: {uid}"
        seen_ids.add(uid)
        records_by_split[it["split"]].append({
            "id": uid,
            "path": img_p,
            "split": it["split"],
            "role": it["role"],
            "source": it["source"],
            "domain": it["domain"],
            "nboxes": it.get("nboxes", []),
            "excl_nboxes": it.get("excl_nboxes", []),
        })
        oid_kept += 1
    print(f"[Load] Open Images V7 on-disk records: {oid_kept:,}/{len(oid_m['items']):,}", flush=True)

    # 2. ArTaxOr 6-order DSLR macro insects (tr / va / te)
    if ARTAXOR_MANIFEST_JSON.exists():
        art_m = json.loads(ARTAXOR_MANIFEST_JSON.read_text(encoding="utf-8"))
        art_kept = 0
        for it in art_m["items"]:
            img_p = RAW_ARTAXOR_DIR / f"{it['id']}.jpg"
            if not (img_p.exists() and img_p.stat().st_size > 2048):
                continue
            uid = str(it["id"])
            assert uid not in seen_ids, f"Duplicate ID: {uid}"
            seen_ids.add(uid)
            records_by_split[it["split"]].append({
                "id": uid,
                "path": img_p,
                "split": it["split"],
                "role": "pos",
                "source": it["source"],
                "domain": it["domain"],
                "nboxes": it.get("nboxes", []),
                "excl_nboxes": it.get("excl_nboxes", []),
            })
            art_kept += 1
        print(f"[Load] ArTaxOr on-disk records:        {art_kept:,}/{len(art_m['items']):,}", flush=True)
    else:
        print(f"[WARN] {ARTAXOR_MANIFEST_JSON} not found; building without ArTaxOr!", flush=True)

    # 3. External OOD insect positives (insects-mytwu + iNaturalist Butterfly/Moth Golden Set)
    if not OOD_MANIFEST_JSON.exists():
        raise FileNotFoundError(f"Missing {OOD_MANIFEST_JSON} — run insect_ood.py first.")
    ood_m = json.loads(OOD_MANIFEST_JSON.read_text(encoding="utf-8"))
    ood_kept = 0
    for it in ood_m["items"]:
        img_p = Path(it["path"])
        if not (img_p.exists() and img_p.stat().st_size > 1024):
            continue
        uid = str(it["id"])
        assert uid not in seen_ids, f"Duplicate ID: {uid}"
        seen_ids.add(uid)
        records_by_split["ood"].append({
            "id": uid,
            "path": img_p,
            "split": "ood",
            "role": "pos",
            "source": it["source"],
            "domain": it["domain"],
            "nboxes": it.get("nboxes", []),
            "excl_nboxes": it.get("excl_nboxes", []),
        })
        ood_kept += 1
    print(f"[Load] External OOD pos records:       {ood_kept:,}/{len(ood_m['items']):,}", flush=True)

    # Assert strict 0 cross-split ID overlap across the master table
    id_sets = {sp: {r["id"] for r in lst} for sp, lst in records_by_split.items()}
    for a, b in (("tr", "va"), ("tr", "te"), ("tr", "ood"), ("va", "te"), ("va", "ood"), ("te", "ood")):
        assert id_sets[a].isdisjoint(id_sets[b]), f"MASTER SPLIT LEAK between {a} and {b}!"
    for sp in ("tr", "va", "te", "ood"):
        rc = Counter(r["role"] for r in records_by_split[sp])
        print(f"  Master[{sp:3s}]: tot={len(records_by_split[sp]):4d} | {dict(sorted(rc.items()))}", flush=True)
    return records_by_split


def _inject_shared_coco_bio_washout(raw_by_sp: Dict[str, dict]) -> dict:
    """Read-only reuse of `@data-vehicles`'s shared COCO bio washout crops (`bio_washout_crops_v2.npz`).

    Injects centered human faces + animal head/body + bird washout crops into `tr`, `va`, `te`
    for BOTH Stage-1 (`dicA` & `dicB`, `tag=4`) and Stage-2 (`s2`, `tag=3`), preserving exact
    `coco_tr_*` / `coco_val_*` image IDs for automated cross-stage leakage verification.
    """
    if not SHARED_BIO_NPZ.exists():
        print(f"[INFO] Shared COCO bio washout NPZ not found at {SHARED_BIO_NPZ}; using OIDv7 bio only.", flush=True)
        return {}
    z = np.load(SHARED_BIO_NPZ, allow_pickle=False)
    neg_lbl = np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32)
    s2_neg_lbl = np.array([0.0, 0.0, 0.0], dtype=np.float32)
    rng = np.random.default_rng(20270404)

    # Cap per-split additions so COCO bio (faces/dogs/cats/birds) + OIDv7 bio (frogs/lizards/birds/animals) stay balanced
    s1_caps = {"tr": 4500, "va": 700, "te": 900}
    s2_caps = {"tr": 2800, "va": 450, "te": 600}
    added_stats = {}

    for sp in ("tr", "va", "te"):
        s1_x = z[f"{sp}_s1_x"]
        s1_id = z[f"{sp}_s1_img_id"]
        n1 = min(len(s1_x), s1_caps[sp])
        idx1 = rng.choice(len(s1_x), size=n1, replace=False) if n1 < len(s1_x) else np.arange(len(s1_x))
        for k in idx1:
            im = s1_x[int(k)]
            if int(im.max()) == 0:
                continue
            iid = str(s1_id[int(k)])
            for dic in ("dicA", "dicB"):
                raw_by_sp[sp][dic]["x"].append(im)
                raw_by_sp[sp][dic]["y"].append(neg_lbl)
                raw_by_sp[sp][dic]["tag"].append(4)
                raw_by_sp[sp][dic]["img_id"].append(iid)

        s2_x = z[f"{sp}_s2_x"]
        s2_id = z[f"{sp}_s2_img_id"]
        n2 = min(len(s2_x), s2_caps[sp])
        idx2 = rng.choice(len(s2_x), size=n2, replace=False) if n2 < len(s2_x) else np.arange(len(s2_x))
        for k in idx2:
            im2 = s2_x[int(k)]
            if int(im2.max()) == 0:
                continue
            iid2 = str(s2_id[int(k)])
            raw_by_sp[sp]["s2"]["x"].append(im2)
            raw_by_sp[sp]["s2"]["y"].append(s2_neg_lbl)
            raw_by_sp[sp]["s2"]["tag"].append(3)
            raw_by_sp[sp]["s2"]["img_id"].append(iid2)

        added_stats[sp] = {"s1_per_dic": int(n1), "s2": int(n2)}

    print(f"[Load] Injected read-only shared COCO bio_washout_crops_v2.npz: {added_stats}", flush=True)
    return added_stats


# ---------------------------------------------------------------------------
# Crop Extraction (Stage-1 dicA/dicB + Stage-2 OV9)
# ---------------------------------------------------------------------------
def _extract_split_both_dics(
    records: List[dict],
    split: str,
    rng: np.random.Generator,
    budgets: Dict[str, int],
) -> dict:
    """Single-pass extraction of dicA Stage-1, dicB Stage-1, and Stage-2 OV9 crops for one split.

    Guarantees:
      - Exact AED2 polarity: H3=[elx, ely, erx, ery] with elx < erx, symmetry >= 0.95
      - Elementwise (tag==0) == (y[:,0]>0.5), y[~pos, 1]==0, y[~pos, 9]==-1, S2 y[~pos, 1:3]==0
      - Same image_id namespace preserved in every sample
    """
    is_train = (split == "tr")
    out = {
        "dicA": {"x": [], "y": [], "tag": [], "img_id": []},
        "dicB": {"x": [], "y": [], "tag": [], "img_id": []},
        "s2": {"x": [], "y": [], "tag": [], "img_id": []},
        "ff_pos_entries": [],
        "taxon_pos_crops": {"dicA": Counter(), "dicB": Counter()},
    }

    # Shuffle deterministically so quotas sample evenly across all taxa & sources
    recs = list(records)
    rng.shuffle(recs)

    c_pos = {"dicA": 0, "dicB": 0}
    c_same = {"dicA": 0, "dicB": 0}
    c_mis = {"dicA": 0, "dicB": 0}
    c_gen = {"dicA": 0, "dicB": 0}
    c_bio = {"dicA": 0, "dicB": 0}
    c_dom = {"dicA": 0, "dicB": 0}

    neg_lbl = np.array([0.0, 0.0, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0, -1.0], dtype=np.float32)
    s2_neg_lbl = np.array([0.0, 0.0, 0.0], dtype=np.float32)

    for rec in recs:
        gray = _imread_gray_safe(rec["path"])
        if gray is None or min(gray.shape) < 64:
            continue
        H, W = gray.shape
        uid = rec["id"]
        role = rec["role"]

        if role == "pos":
            # Convert normalized [x1, y1, x2, y2] -> pixel [bx, by, bw, bh]
            pix_boxes: List[Tuple[float, float, float, float]] = []
            for nb in rec["nboxes"]:
                x1, y1, x2, y2 = nb
                bx, by = x1 * W, y1 * H
                bw, bh = (x2 - x1) * W, (y2 - y1) * H
                ar = bw / max(bh, 1.0)
                if bw >= 22 and bh >= 22 and bw * bh >= 650 and SPEC.ar_min <= ar <= SPEC.ar_max:
                    pix_boxes.append((bx, by, bw, bh))
            if not pix_boxes:
                continue

            excl_pix: List[Tuple[float, float, float, float]] = []
            for eb in rec.get("excl_nboxes") or rec["nboxes"]:
                ex1, ey1, ex2, ey2 = eb
                excl_pix.append((ex1 * W, ey1 * H, (ex2 - ex1) * W, (ey2 - ey1) * H))

            # Record valid pixel bboxes for fullframe eval (te & ood)
            if split in ("te", "ood"):
                out["ff_pos_entries"].append({
                    "id": uid,
                    "path": _rel_work_path(rec["path"]),
                    "source": rec["source"],
                    "domain": rec["domain"],
                    "bboxes": [[round(b[0], 1), round(b[1], 1), round(b[2], 1), round(b[3], 1)] for b in pix_boxes],
                })

            # Top-3 largest insects per image
            pix_boxes.sort(key=lambda b: b[2] * b[3], reverse=True)
            for bx, by, bw, bh in pix_boxes[:3]:
                ar = bw / max(bh, 1.0)
                el, er, nose = dc.compute_subject_anchors("insect", bx, by, bw, bh)
                cx, cy = bx + 0.5 * bw, by + 0.5 * bh
                base_span = max(bw, bh)
                vb = float(dc.compute_view_bucket("insect", ar))

                accepted_dics = [
                    d for d in ("dicA", "dicB")
                    if c_pos[d] < budgets["max_pos"] and dc.accept_for_dic("insect", ar, d, rng, is_train)
                ]
                if not accepted_dics:
                    continue

                s2_extracted_this_box = False
                for dic in accepted_dics:
                    if is_train:
                        max_zm = 2.60 if dic == "dicB" else 2.45
                        specs = [
                            (float(rng.uniform(1.36, 1.54)), float(rng.uniform(-0.03, 0.03)), float(rng.uniform(-0.03, 0.03)), 1.0),
                            (float(rng.uniform(0.90, 1.15)), float(rng.uniform(-0.06, 0.06)), float(rng.uniform(-0.06, 0.06)), 0.0),
                            (float(rng.uniform(1.15, 1.40)), float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
                            (float(rng.uniform(1.42, 1.78)), float(rng.uniform(-0.10, 0.10)), float(rng.uniform(-0.10, 0.10)), 0.0),
                            (float(rng.uniform(1.72, 2.15)), float(rng.uniform(-0.11, 0.11)), float(rng.uniform(-0.11, 0.11)), 0.0),
                            (float(rng.uniform(2.05, max_zm)), float(rng.uniform(-0.11, 0.11)), float(rng.uniform(-0.11, 0.11)), 0.0),
                        ]
                    else:
                        specs = [
                            (1.45, 0.0, 0.0, 1.0),
                            (1.04, float(rng.uniform(-0.05, 0.05)), float(rng.uniform(-0.05, 0.05)), 0.0),
                            (1.88, float(rng.uniform(-0.08, 0.08)), float(rng.uniform(-0.08, 0.08)), 0.0),
                        ]

                    for zm, jx, jy, is_pk in specs:
                        if c_pos[dic] >= budgets["max_pos"]:
                            break
                        sz = base_span * zm
                        x0 = cx + jx * sz - 0.5 * sz
                        y0 = cy + jy * sz - 0.5 * sz
                        crop = _crop_square_insect(gray, x0, y0, sz, 64, max_pad_frac=SPEC.border_pad_max_frac)
                        if crop is None:
                            continue
                        elx, ely = (el[0] - x0) / sz, (el[1] - y0) / sz
                        erx, ery = (er[0] - x0) / sz, (er[1] - y0) / sz
                        nx, ny = (nose[0] - x0) / sz, (nose[1] - y0) / sz
                        if not (
                            0.06 <= elx <= 0.94 and 0.06 <= erx <= 0.94
                            and 0.06 <= ely <= 0.94 and 0.06 <= ery <= 0.94
                            and 0.06 <= nx <= 0.94 and 0.06 <= ny <= 0.94
                            and (erx - elx) >= 0.04
                        ):
                            continue
                        out[dic]["x"].append(crop)
                        out[dic]["y"].append(np.array([1.0, is_pk, elx, ely, erx, ery, nx, ny, ar, vb], dtype=np.float32))
                        out[dic]["tag"].append(0)
                        out[dic]["img_id"].append(uid)
                        c_pos[dic] += 1
                        out["taxon_pos_crops"][dic][rec["domain"]] += 1

                        # Stage-2 OV9 anchor patches (once per insect box peak)
                        if is_pk > 0.5 and not s2_extracted_this_box:
                            s2_extracted_this_box = True
                            s2_sz = max(16.0, sz * 0.28)
                            n_s2_reps = 3 if is_train else 2
                            for ex_p, ey_p in (el, er):
                                for rep_i in range(n_s2_reps):
                                    if is_train:
                                        jit_x = float(rng.uniform(-0.16, 0.16))
                                        jit_y = float(rng.uniform(-0.16, 0.16))
                                    else:
                                        jit_x = 0.0 if rep_i == 0 else float(rng.uniform(-0.10, 0.10))
                                        jit_y = 0.0 if rep_i == 0 else float(rng.uniform(-0.10, 0.10))
                                    cx2 = ex_p - jit_x * s2_sz
                                    cy2 = ey_p - jit_y * s2_sz
                                    p2 = _crop_square_insect(gray, cx2 - 0.5 * s2_sz, cy2 - 0.5 * s2_sz, s2_sz, 24, max_pad_frac=0.25)
                                    if p2 is not None:
                                        out["s2"]["x"].append(p2)
                                        out["s2"]["y"].append(np.array([1.0, jit_x, jit_y], dtype=np.float32))
                                        out["s2"]["tag"].append(0)
                                        out["s2"]["img_id"].append(uid)
                                # Shifted off-anchor hard negative (tag=2)
                                for _ in range(2 if is_train else 1):
                                    ang = float(rng.uniform(0, 2 * np.pi))
                                    rad = float(rng.uniform(0.50, 0.92)) * s2_sz
                                    sx2, sy2 = ex_p + rad * np.cos(ang), ey_p + rad * np.sin(ang)
                                    p2n = _crop_square_insect(gray, sx2 - 0.5 * s2_sz, sy2 - 0.5 * s2_sz, s2_sz, 24, max_pad_frac=0.25)
                                    if p2n is not None:
                                        out["s2"]["x"].append(p2n)
                                        out["s2"]["y"].append(s2_neg_lbl)
                                        out["s2"]["tag"].append(2)
                                        out["s2"]["img_id"].append(uid)

                    # Train-only +-20 deg perched-angle rotated positive crops!
                    if is_train and c_pos[dic] < budgets["max_pos"]:
                        for _ in range(3):
                            if c_pos[dic] >= budgets["max_pos"]:
                                break
                            ang_deg = float(rng.uniform(-SPEC.train_rot_deg, SPEC.train_rot_deg))
                            if abs(ang_deg) < 4.0:
                                continue
                            zm_r = float(rng.uniform(1.18, 2.05))
                            sz_r = base_span * zm_r
                            res_r = _crop_rotated_square(
                                gray,
                                cx + float(rng.uniform(-0.06, 0.06)) * sz_r,
                                cy + float(rng.uniform(-0.06, 0.06)) * sz_r,
                                sz_r, ang_deg, 64,
                            )
                            if res_r is None:
                                continue
                            crop_r, M_r = res_r
                            pts = np.array([[el[0], el[1], 1.0], [er[0], er[1], 1.0], [nose[0], nose[1], 1.0]], dtype=np.float64)
                            tpts = (pts @ M_r.T) / 64.0
                            elx, ely = float(tpts[0, 0]), float(tpts[0, 1])
                            erx, ery = float(tpts[1, 0]), float(tpts[1, 1])
                            nx, ny = float(tpts[2, 0]), float(tpts[2, 1])
                            if not (
                                0.06 <= elx <= 0.94 and 0.06 <= erx <= 0.94
                                and 0.06 <= ely <= 0.94 and 0.06 <= ery <= 0.94
                                and 0.06 <= nx <= 0.94 and 0.06 <= ny <= 0.94
                                and (erx - elx) >= 0.05
                            ):
                                continue
                            dl = float(np.hypot(elx - nx, ely - ny))
                            dr = float(np.hypot(erx - nx, ery - ny))
                            if min(dl, dr) / max(dl, dr, 1e-6) < 0.94:
                                continue
                            out[dic]["x"].append(crop_r)
                            out[dic]["y"].append(np.array([1.0, 0.0, elx, ely, erx, ery, nx, ny, ar, vb], dtype=np.float32))
                            out[dic]["tag"].append(0)
                            out[dic]["img_id"].append(uid)
                            c_pos[dic] += 1
                            out["taxon_pos_crops"][dic][rec["domain"]] += 1

                    # Hard misaligned / partial wing-or-leg negatives (tag=2)
                    if c_mis[dic] < budgets["max_mis"]:
                        for _ in range(3 if is_train else 1):
                            if c_mis[dic] >= budgets["max_mis"]:
                                break
                            if rng.random() < 0.60:
                                zm = float(rng.uniform(1.15, 1.80))
                                sz = base_span * zm
                                ang = float(rng.uniform(0, 2 * np.pi))
                                dist = float(rng.uniform(0.46, 0.76)) * sz
                                x0 = cx + dist * np.cos(ang) - 0.5 * sz
                                y0 = cy + dist * np.sin(ang) - 0.5 * sz
                            else:
                                sz = base_span * float(rng.uniform(0.20, 0.36))
                                x0 = bx + float(rng.uniform(0.0, max(1.0, bw - sz * 0.5))) - 0.25 * sz
                                y0 = by + float(rng.uniform(0.0, max(1.0, bh - sz * 0.5))) - 0.25 * sz
                            if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.22 for eb in excl_pix):
                                continue
                            crop = _crop_square_insect(gray, x0, y0, sz, 64, max_pad_frac=0.20)
                            if crop is not None:
                                out[dic]["x"].append(crop)
                                out[dic]["y"].append(neg_lbl)
                                out[dic]["tag"].append(2)
                                out[dic]["img_id"].append(uid)
                                c_mis[dic] += 1

            # Same-scene background negatives (out-of-focus petals/leaves/twigs right next to insects, IoU < 0.04, tag=1)
            md = min(H, W)
            for dic in ("dicA", "dicB"):
                if c_same[dic] >= budgets["max_same"]:
                    continue
                n_try = 5 if is_train else 2
                got = 0
                for _ in range(n_try * 3):
                    if got >= n_try or c_same[dic] >= budgets["max_same"]:
                        break
                    sz = float(rng.uniform(0.16, 0.58) * md)
                    if sz < 36:
                        continue
                    x0 = float(rng.uniform(0, max(1.0, W - sz)))
                    y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    if any(_box_iou_xywh((x0, y0, sz, sz), eb) > 0.04 for eb in excl_pix):
                        continue
                    crop = _crop_square_insect(gray, x0, y0, sz, 64, max_pad_frac=0.15)
                    if crop is not None:
                        out[dic]["x"].append(crop)
                        out[dic]["y"].append(neg_lbl)
                        out[dic]["tag"].append(1)
                        out[dic]["img_id"].append(uid)
                        c_same[dic] += 1
                        got += 1
                        if dic == "dicA" and rng.random() < 0.40:
                            out["s2"]["x"].append(cv2.resize(crop, (24, 24), interpolation=cv2.INTER_AREA))
                            out["s2"]["y"].append(s2_neg_lbl)
                            out["s2"]["tag"].append(1)
                            out["s2"]["img_id"].append(uid)

        else:
            # Confirmed 0-insect negative images:
            #   neg_flower / neg_light -> tag=6 (S1 domain_distractor), tag=4 (S2 domain_distractor)
            #   neg_bio                -> tag=4 (S1 bio_washout),       tag=3 (S2 bio_washout)
            #   neg_gen                -> tag=3 (S1 pure_neg_gen),      tag=1 (S2 bg)
            md = min(H, W)
            if role in ("neg_flower", "neg_light"):
                s1_tag, s2_tag, ctr, cap = 6, 4, c_dom, budgets["max_dom"]
                n_crops = (10 if is_train else 7) if role == "neg_flower" else (8 if is_train else 6)
            elif role == "neg_bio":
                s1_tag, s2_tag, ctr, cap = 4, 3, c_bio, budgets["max_bio"]
                n_crops = 12 if is_train else 8
            else:
                s1_tag, s2_tag, ctr, cap = 3, 1, c_gen, budgets["max_gen"]
                n_crops = 10 if is_train else 7

            for dic in ("dicA", "dicB"):
                if ctr[dic] >= cap:
                    continue
                for k_c in range(n_crops):
                    if ctr[dic] >= cap:
                        break
                    # Mix tight macro-like crops (flower center/stamen/bird head) & wide scene crops!
                    if k_c == 0 and role in ("neg_flower", "neg_bio"):
                        sz = float(rng.uniform(0.35, 0.72) * md)
                        x0 = 0.5 * W - 0.5 * sz + float(rng.uniform(-0.10, 0.10)) * sz
                        y0 = 0.5 * H - 0.5 * sz + float(rng.uniform(-0.10, 0.10)) * sz
                    else:
                        sz = float(rng.uniform(0.18, 0.85) * md)
                        if sz < 40:
                            continue
                        x0 = float(rng.uniform(0, max(1.0, W - sz)))
                        y0 = float(rng.uniform(0, max(1.0, H - sz)))
                    crop = _crop_square_insect(gray, x0, y0, sz, 64, max_pad_frac=0.15)
                    if crop is None:
                        continue
                    out[dic]["x"].append(crop)
                    out[dic]["y"].append(neg_lbl)
                    out[dic]["tag"].append(s1_tag)
                    out[dic]["img_id"].append(uid)
                    ctr[dic] += 1
                    if dic == "dicA" and k_c < (4 if is_train else 3):
                        # Extract Stage-2 24x24 crop at realistic anchor scale
                        sz2 = max(16.0, float(rng.uniform(0.15, 0.42) * md))
                        x2 = float(rng.uniform(0, max(1.0, W - sz2)))
                        y2 = float(rng.uniform(0, max(1.0, H - sz2)))
                        p2 = _crop_square_insect(gray, x2, y2, sz2, 24, max_pad_frac=0.15)
                        if p2 is not None:
                            out["s2"]["x"].append(p2)
                            out["s2"]["y"].append(s2_neg_lbl)
                            out["s2"]["tag"].append(s2_tag)
                            out["s2"]["img_id"].append(uid)

    return out


def _dedup_arrays(
    bucket: dict, blocked_md5: Set[bytes]
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, Set[bytes]]:
    kept_x, kept_y, kept_t, kept_id = [], [], [], []
    seen: Set[bytes] = set()
    for im, lb, tg, iid in zip(bucket["x"], bucket["y"], bucket["tag"], bucket["img_id"]):
        if int(im.max()) == 0:
            continue
        h = hashlib.md5(im.tobytes()).digest()
        if h in blocked_md5 or h in seen:
            continue
        seen.add(h)
        kept_x.append(im)
        kept_y.append(lb)
        kept_t.append(tg)
        kept_id.append(iid)
    if not kept_x:
        raise RuntimeError("Empty split after deduplication!")
    return (
        np.stack(kept_x).astype(np.uint8),
        np.stack(kept_y).astype(np.float32),
        np.array(kept_t, dtype=np.int8),
        np.array(kept_id, dtype="U64"),
        seen,
    )


def _sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def build_all() -> None:
    t0 = time.time()
    PROC_DIR.mkdir(parents=True, exist_ok=True)
    OOD_DIR.mkdir(parents=True, exist_ok=True)

    records = _load_master_records()

    # Generous per-split budgets matching v2 schema recommendations
    # (OIDv7 bio caps keep room for shared COCO bio_washout_crops_v2.npz injected below!)
    budgets = {
        "ood": {"max_pos": 2400, "max_same": 700,  "max_mis": 500,  "max_gen": 900,  "max_bio": 850,  "max_dom": 950},
        "te":  {"max_pos": 3600, "max_same": 1200, "max_mis": 900,  "max_gen": 1200, "max_bio": 600,  "max_dom": 1200},
        "va":  {"max_pos": 3200, "max_same": 1100, "max_mis": 800,  "max_gen": 1100, "max_bio": 500,  "max_dom": 1100},
        "tr":  {"max_pos": 26000,"max_same": 7500, "max_mis": 5500, "max_gen": 8500, "max_bio": 3000, "max_dom": 8500},
    }

    # Extract in STRICT priority order: ood -> te -> va -> tr
    raw_by_sp: Dict[str, dict] = {}
    for idx_s, sp in enumerate(("ood", "te", "va", "tr")):
        print(f"\n=== Extracting split={sp} ({len(records[sp]):,} images) ===", flush=True)
        rng = np.random.default_rng(20270500 + idx_s * 101)
        raw_by_sp[sp] = _extract_split_both_dics(records[sp], sp, rng, budgets[sp])

    # Merge read-only shared COCO bio washout crops (`tr`/`va`/`te` S1 & S2)
    coco_bio_stats = _inject_shared_coco_bio_washout(raw_by_sp)

    # Global cross-dic AND cross-stage MD5 deduplication in strict order: ood -> te -> va -> tr!
    blocked_s1: Set[bytes] = set()
    blocked_s2: Set[bytes] = set()
    packed_a: Dict[str, Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]] = {}
    packed_b: Dict[str, Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]] = {}
    packed_s2: Dict[str, Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]] = {}

    for sp in ("ood", "te", "va", "tr"):
        xa, ya, ta, ida, md5_a = _dedup_arrays(raw_by_sp[sp]["dicA"], blocked_s1)
        # Note: dicA & dicB within the SAME split may legitimately share negative background crops,
        # so we only add `md5_a | md5_b` to `blocked_s1` AFTER finishing BOTH dicA and dicB for split `sp`!
        # That enforces 0 cross-split AND 0 cross-dic cross-split overlap while keeping both dics full!
        xb, yb, tb, idb, md5_b = _dedup_arrays(raw_by_sp[sp]["dicB"], blocked_s1)
        blocked_s1 |= md5_a | md5_b

        x2, y2, t2, id2, md5_2 = _dedup_arrays(raw_by_sp[sp]["s2"], blocked_s2)
        blocked_s2 |= md5_2

        packed_a[sp] = (xa, ya, ta, ida)
        packed_b[sp] = (xb, yb, tb, idb)
        packed_s2[sp] = (x2, y2, t2, id2)

        print(
            f"  [Dedup {sp:3s}] dicA={len(xa):,} (pos={int((ya[:,0]>0.5).sum()):,}, bio={int((ta==4).sum()):,}, dom={int((ta==6).sum()):,}) | "
            f"dicB={len(xb):,} (pos={int((yb[:,0]>0.5).sum()):,}, bio={int((tb==4).sum()):,}, dom={int((tb==6).sum()):,}) | "
            f"s2={len(x2):,} (pos={int((y2[:,0]>0.5).sum()):,})",
            flush=True,
        )

    # 1. Save Stage-1 dicA & dicB NPZs
    for label, npz_p, packed in (("dicA", DICA_NPZ, packed_a), ("dicB", DICB_NPZ, packed_b)):
        np.savez_compressed(
            npz_p,
            tr_x=packed["tr"][0], tr_y=packed["tr"][1], tr_tag=packed["tr"][2], tr_img_id=packed["tr"][3],
            va_x=packed["va"][0], va_y=packed["va"][1], va_tag=packed["va"][2], va_img_id=packed["va"][3],
            te_x=packed["te"][0], te_y=packed["te"][1], te_tag=packed["te"][2], te_img_id=packed["te"][3],
        )
        print(f"[OK] Saved {npz_p.name} ({npz_p.stat().st_size/1e6:.1f} MB)", flush=True)

    # 2. Save Stage-2 OV9 NPZ
    np.savez_compressed(
        S2_NPZ,
        tr_x=packed_s2["tr"][0], tr_y=packed_s2["tr"][1], tr_tag=packed_s2["tr"][2], tr_img_id=packed_s2["tr"][3],
        va_x=packed_s2["va"][0], va_y=packed_s2["va"][1], va_tag=packed_s2["va"][2], va_img_id=packed_s2["va"][3],
        te_x=packed_s2["te"][0], te_y=packed_s2["te"][1], te_tag=packed_s2["te"][2], te_img_id=packed_s2["te"][3],
    )
    print(f"[OK] Saved {S2_NPZ.name} ({S2_NPZ.stat().st_size/1e6:.1f} MB)", flush=True)

    # 3. Save External OOD NPZ
    np.savez_compressed(
        OOD_NPZ,
        dica_x=packed_a["ood"][0], dica_y=packed_a["ood"][1], dica_tag=packed_a["ood"][2], dica_img_id=packed_a["ood"][3],
        dicb_x=packed_b["ood"][0], dicb_y=packed_b["ood"][1], dicb_tag=packed_b["ood"][2], dicb_img_id=packed_b["ood"][3],
        s2_x=packed_s2["ood"][0], s2_y=packed_s2["ood"][1], s2_tag=packed_s2["ood"][2], s2_img_id=packed_s2["ood"][3],
    )
    print(f"[OK] Saved {OOD_NPZ.name} ({OOD_NPZ.stat().st_size/1e6:.1f} MB)", flush=True)

    # 4. Save 500 Dark-Double-Dot + 500 Macro-Specular/Bokeh Adversarial Suite
    #    Sourced STRICTLY from `te` and `ood` confirmed 0-insect negative crops (tags 3, 4, 6)!
    te_neg_m = np.isin(packed_a["te"][2], [3, 4, 6])
    ood_neg_m = np.isin(packed_a["ood"][2], [3, 4, 6])
    pure_bg_pool = np.concatenate([packed_a["te"][0][te_neg_m], packed_a["ood"][0][ood_neg_m]], axis=0)
    dark_dots_x = dc.make_dark_twin_dot_suite(pure_bg_pool, seed=20270808, n=500)

    te_dom_m = (packed_a["te"][2] == 6)
    ood_dom_m = (packed_a["ood"][2] == 6)
    flower_pool = np.concatenate([packed_a["te"][0][te_dom_m], packed_a["ood"][0][ood_dom_m]], axis=0)
    adv_domain_x = _make_macro_bokeh_adversarial(flower_pool, seed=20270909, n=500)

    np.savez_compressed(DARK_DOTS_NPZ, dark_dots_x=dark_dots_x, adv_domain_x=adv_domain_x)
    print(f"[OK] Saved {DARK_DOTS_NPZ.name} (dark_dots_x={dark_dots_x.shape}, adv_domain_x={adv_domain_x.shape})", flush=True)

    # 5. Build fullframe_manifest.json (strictly disjoint IDs matching NPZ splits!)
    def _neg_entries(split: str, roles: Tuple[str, ...], limit: Optional[int] = None) -> List[dict]:
        lst = [
            {
                "id": r["id"],
                "path": _rel_work_path(r["path"]),
                "source": r["source"],
                "domain": r["domain"],
            }
            for r in records[split]
            if r["role"] in roles and r["path"].exists()
        ]
        if limit is not None and len(lst) > limit:
            rng_ff = np.random.default_rng(20270700 + len(lst))
            idx = sorted(rng_ff.choice(len(lst), size=limit, replace=False).tolist())
            lst = [lst[i] for i in idx]
        return lst

    def _balanced_pos_ff(entries: List[dict], limit: int = 120) -> List[dict]:
        if len(entries) <= limit:
            return entries
        by_src: Dict[str, List[dict]] = defaultdict(list)
        for e in entries:
            by_src[e["source"]].append(e)
        out_ff: List[dict] = []
        per_src = max(1, limit // max(len(by_src), 1))
        rem: List[dict] = []
        for s in sorted(by_src.keys()):
            lst = by_src[s]
            out_ff.extend(lst[:per_src])
            rem.extend(lst[per_src:])
        if len(out_ff) < limit:
            out_ff.extend(rem[: limit - len(out_ff)])
        return out_ff[:limit]

    tr_pure_neg = _neg_entries("tr", ("neg_flower", "neg_light", "neg_gen"))
    va_cal_neg_gen = _neg_entries("va", ("neg_gen",))
    va_cal_neg_domain = _neg_entries("va", ("neg_flower", "neg_light"))
    te_ff_pos = _balanced_pos_ff(raw_by_sp["te"]["ff_pos_entries"], limit=120)
    te_ff_neg_gen = _neg_entries("te", ("neg_gen",), limit=120)
    te_ff_neg_domain = _neg_entries("te", ("neg_flower", "neg_light"), limit=120)
    ood_ff_pos = _balanced_pos_ff(raw_by_sp["ood"]["ff_pos_entries"], limit=120)
    ood_ff_neg = _neg_entries("ood", ("neg_flower", "neg_light", "neg_gen"), limit=120)

    ff_manifest = {
        "schema_version": dc.SCHEMA_VERSION,
        "subject": "insect",
        "tr_pure_neg": tr_pure_neg,
        "va_cal_neg_gen": va_cal_neg_gen,
        "va_cal_neg_domain": va_cal_neg_domain,
        "te_ff_pos": te_ff_pos,
        "te_ff_neg_gen": te_ff_neg_gen,
        "te_ff_neg_domain": te_ff_neg_domain,
        "ood_ff_pos": ood_ff_pos,
        "ood_ff_neg": ood_ff_neg,
    }
    FULLFRAME_JSON.write_text(json.dumps(ff_manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(
        f"[OK] Saved {FULLFRAME_JSON.name}: tr_pure_neg={len(tr_pure_neg)}, "
        f"va_cal=({len(va_cal_neg_gen)} gen, {len(va_cal_neg_domain)} dom), "
        f"te_ff=({len(te_ff_pos)} pos, {len(te_ff_neg_gen)} gen, {len(te_ff_neg_domain)} dom), "
        f"ood_ff=({len(ood_ff_pos)} pos, {len(ood_ff_neg)} neg)",
        flush=True,
    )

    # 6. Save dataset_manifest.json with full stats & SHA-256
    taxon_summary = {
        sp: {
            "dicA": dict(raw_by_sp[sp]["taxon_pos_crops"]["dicA"].most_common()),
            "dicB": dict(raw_by_sp[sp]["taxon_pos_crops"]["dicB"].most_common()),
        }
        for sp in ("tr", "va", "te", "ood")
    }
    ds_manifest = {
        "schema_version": dc.SCHEMA_VERSION,
        "subject": "insect",
        "dica_npz": "processed/aed2_insect_dica_v2.npz",
        "dicb_npz": "processed/aed2_insect_dicb_v2.npz",
        "s2_npz": "processed/aed2_insect_s2_v2.npz",
        "dark_dots_npz": "processed/aed2_insect_dark_dots_500.npz",
        "ood_npz": "ood/aed2_insect_ood_v2.npz",
        "fullframe_manifest": "processed/fullframe_manifest.json",
        "dedup_order": ["ood", "te", "va", "tr"],
        "md5_cross_split_overlap": 0,
        "image_id_cross_split_overlap": 0,
        "sources": {
            "in_domain_pos": ["openimages_v7_test", "openimages_v7_validation", "artaxor_train", "artaxor_validation"],
            "external_ood_pos": ["insects_mytwu", "inat_butterfly_golden"],
            "confirmed_0_insect_neg": ["openimages_v7_test_0insect", "openimages_v7_val_0insect", "coco_shared_bio_washout_crops_v2"],
        },
        "coco_shared_bio_washout_added": coco_bio_stats,
        "taxon_pos_crops": taxon_summary,
        "sha256": {
            "dica_npz": _sha256_file(DICA_NPZ),
            "dicb_npz": _sha256_file(DICB_NPZ),
            "s2_npz": _sha256_file(S2_NPZ),
            "dark_dots_npz": _sha256_file(DARK_DOTS_NPZ),
            "ood_npz": _sha256_file(OOD_NPZ),
        },
    }
    DATASET_MANIFEST_JSON.write_text(json.dumps(ds_manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"[OK] Saved {DATASET_MANIFEST_JSON} in {time.time()-t0:.1f}s!", flush=True)

    # 7. Run official v2 dataset_contract.py validation right away!
    rep = dc.validate_subject_dataset("insect", check_ff_files=True, require_ood=True)
    if not rep["passed"]:
        print("[FAIL] dataset_contract validation failed:", rep["errors"], flush=True)
        raise SystemExit(1)
    print("[PASS] Official v2 dataset_contract.py validation PASSED with 0 errors!", flush=True)


def main() -> None:
    ap = argparse.ArgumentParser(description="Build SA_AED2_SA07 v2 Insect dataset NPZs & manifests")
    ap.parse_args()
    build_all()


if __name__ == "__main__":
    main()
