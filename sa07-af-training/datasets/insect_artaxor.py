#!/usr/bin/env python3
"""Fetch & curate order-balanced ArTaxOr (HichTala/artaxor) macro wildlife insects.

Covers all 6 true insect orders in DSLR macro/wildlife photography:
  0: Coleoptera  (Beetles / Ladybugs)
  1: Diptera     (Flies / Hoverflies / Robber flies)
  2: Hymenoptera (Bees / Wasps / Ants)
  3: Hemiptera   (Cicadas / True bugs / Shield bugs / Leafhoppers)
  4: Lepidoptera (Butterflies / Moths)
  6: Odonata     (Dragonflies / Damselflies)
Strictly drops category 5 (Araneae = Spiders)!

Split mapping (100% disjoint by source split & image_id):
  - ArTaxOr `train`      -> stratified 88% `tr` / 12% `va` (balanced across all 6 orders)
  - ArTaxOr `validation` -> 100% locked in-domain `te` (balanced across all 6 orders)
  - External OOD uses completely different sources (iNaturalist + field insect repos).

Windows CJK-path safe: NEVER calls cv2.imread/cv2.imwrite; always uses cv2.imdecode + Path.write_bytes.
"""
from __future__ import annotations

import argparse
import json
import sys
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

import cv2
import numpy as np
import requests

PROJECT_ROOT = Path(__file__).resolve().parents[1]
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))

from paths import DATASETS_DIR  # noqa: E402

INSECT_ROOT = DATASETS_DIR / "insect"
RAW_ARTAXOR_DIR = INSECT_ROOT / "raw" / "artaxor"
ARTAXOR_MANIFEST_JSON = INSECT_ROOT / "raw" / "artaxor_manifest.json"

ORDER_NAMES: Dict[int, str] = {
    0: "Coleoptera",
    1: "Diptera",
    2: "Hymenoptera",
    3: "Hemiptera",
    4: "Lepidoptera",
    6: "Odonata",
}
SPIDER_CAT = 5
VALID_CATS = set(ORDER_NAMES.keys())

API_BASE = "https://datasets-server.huggingface.co/rows"


def _make_session(workers: int = 12) -> requests.Session:
    sess = requests.Session()
    adapter = requests.adapters.HTTPAdapter(pool_connections=workers, pool_maxsize=workers * 2)
    sess.mount("http://", adapter)
    sess.mount("https://", adapter)
    sess.headers["User-Agent"] = "SA07-AF-Research-DatasetBuilder/1.0"
    return sess


def _get_json_retry(sess: requests.Session, url: str, retries: int = 5, timeout: int = 25) -> Optional[dict]:
    for attempt in range(retries):
        try:
            r = sess.get(url, timeout=timeout)
            if r.status_code == 200:
                return r.json()
            if r.status_code in (429, 500, 502, 503, 504):
                time.sleep(1.5 * (attempt + 1))
                continue
            return None
        except Exception:
            time.sleep(1.2 * (attempt + 1))
    return None


def _decode_resize_jpeg(raw: bytes, max_edge: int = 1024) -> Optional[Tuple[bytes, int, int]]:
    if len(raw) < 2048:
        return None
    arr = np.frombuffer(raw, dtype=np.uint8)
    img = cv2.imdecode(arr, cv2.IMREAD_COLOR)
    if img is None:
        return None
    h, w = img.shape[:2]
    if min(h, w) < 96:
        return None
    if max(h, w) > max_edge:
        sc = float(max_edge) / float(max(h, w))
        nw, nh = max(1, int(round(w * sc))), max(1, int(round(h * sc)))
        img = cv2.resize(img, (nw, nh), interpolation=cv2.INTER_AREA)
        ok, enc = cv2.imencode(".jpg", img, [int(cv2.IMWRITE_JPEG_QUALITY), 92])
        return (enc.tobytes(), nw, nh) if ok else None
    if raw[:2] == b"\xff\xd8":
        return raw, w, h
    ok, enc = cv2.imencode(".jpg", img, [int(cv2.IMWRITE_JPEG_QUALITY), 92])
    return (enc.tobytes(), w, h) if ok else None


def _download_artaxor_one(sess: requests.Session, item: dict, out_dir: Path) -> Tuple[str, bool]:
    dst = out_dir / f"{item['id']}.jpg"
    if dst.exists() and dst.stat().st_size > 2048:
        return item["id"], True
    url = item["src_url"]
    tmp = dst.with_suffix(".tmp")
    for attempt in range(4):
        try:
            r = sess.get(url, timeout=35)
            if r.status_code == 200 and len(r.content) > 2048:
                res = _decode_resize_jpeg(r.content, max_edge=1024)
                if res is not None:
                    data, _, _ = res
                    tmp.write_bytes(data)
                    tmp.replace(dst)
                    return item["id"], True
            elif r.status_code in (403, 404, 410):
                break
        except Exception:
            time.sleep(1.0 * (attempt + 1))
    if tmp.exists():
        tmp.unlink(missing_ok=True)
    return item["id"], False


def _collect_and_download_split(
    sess: requests.Session,
    hf_split: str,
    per_order_target: int,
    max_rows_scan: int,
    max_dim_pref: int,
    workers: int,
    existing_by_id: Dict[str, dict],
) -> List[dict]:
    """Page through ArTaxOr split, pick order-balanced non-spider insects, and download immediately while presigned URLs are valid."""
    RAW_ARTAXOR_DIR.mkdir(parents=True, exist_ok=True)
    order_items: Dict[int, List[dict]] = {c: [] for c in sorted(VALID_CATS)}
    seen_ids: Set[str] = set()

    # Seed from already cached items in existing_by_id
    for eid, it in existing_by_id.items():
        if it.get("artaxor_split") == hf_split and (RAW_ARTAXOR_DIR / f"{eid}.jpg").exists():
            cat = it.get("order_id")
            if cat in order_items and len(order_items[cat]) < per_order_target:
                order_items[cat].append(it)
                seen_ids.add(eid)

    def _all_full() -> bool:
        return all(len(v) >= per_order_target for v in order_items.values())

    if _all_full():
        print(f"[ArTaxOr {hf_split}] Already satisfied from local cache ({sum(len(v) for v in order_items.values())} imgs).", flush=True)
        return [it for v in order_items.values() for it in v]

    t0 = time.time()
    page_size = 100
    for pass_idx, dim_cap in enumerate((max_dim_pref, 3200, 99999)):
        if _all_full():
            break
        for offset in range(0, max_rows_scan, page_size):
            if _all_full():
                break
            url = f"{API_BASE}?dataset=HichTala/artaxor&config=default&split={hf_split}&offset={offset}&length={page_size}"
            data = _get_json_retry(sess, url)
            if not data or not data.get("rows"):
                break

            batch_cands: List[dict] = []
            for entry in data["rows"]:
                row = entry["row"]
                img_id = int(row["image_id"])
                uid = f"artaxor_{hf_split}_{img_id}"
                if uid in seen_ids:
                    continue
                W = int(row["width"])
                H = int(row["height"])
                if min(W, H) < 200 or max(W, H) > dim_cap:
                    continue
                objs = row.get("objects") or {}
                cats = objs.get("category") or []
                bboxes = objs.get("bbox") or []
                if not cats or not bboxes or len(cats) != len(bboxes):
                    continue
                # Strictly exclude any image containing a spider (Araneae=5)
                if any(int(c) == SPIDER_CAT for c in cats):
                    continue
                # Pick primary order from first valid box
                nboxes: List[List[float]] = []
                excl_nboxes: List[List[float]] = []
                valid_orders: List[int] = []
                for c, bb in zip(cats, bboxes):
                    ci = int(c)
                    if ci not in VALID_CATS:
                        continue
                    bx, by, bw, bh = [float(v) for v in bb]
                    x1 = max(0.0, min(1.0, bx / W))
                    y1 = max(0.0, min(1.0, by / H))
                    x2 = max(0.0, min(1.0, (bx + bw) / W))
                    y2 = max(0.0, min(1.0, (by + bh) / H))
                    nw, nh = x2 - x1, y2 - y1
                    if nw <= 0.01 or nh <= 0.01:
                        continue
                    excl_nboxes.append([x1, y1, x2, y2])
                    ar = (nw * W) / max(nh * H, 1.0)
                    if nw >= 0.04 and nh >= 0.04 and nw * nh >= 0.004 and 0.32 <= ar <= 4.50:
                        nboxes.append([x1, y1, x2, y2])
                        valid_orders.append(ci)
                if not nboxes:
                    continue
                prim_cat = valid_orders[0]
                if len(order_items[prim_cat]) >= per_order_target:
                    continue
                src_url = (row.get("image") or {}).get("src", "")
                if not src_url:
                    continue
                seen_ids.add(uid)
                batch_cands.append({
                    "id": uid,
                    "artaxor_id": img_id,
                    "artaxor_split": hf_split,
                    "source": f"artaxor_{hf_split}",
                    "role": "pos",
                    "order_id": prim_cat,
                    "domain": ORDER_NAMES[prim_cat],
                    "orig_w": W,
                    "orig_h": H,
                    "nboxes": nboxes,
                    "excl_nboxes": excl_nboxes,
                    "src_url": src_url,
                })

            if not batch_cands:
                continue

            # Trim per order to remaining quota
            to_dl: List[dict] = []
            pending_cnt = Counter()
            for it in batch_cands:
                c = it["order_id"]
                if len(order_items[c]) + pending_cnt[c] < per_order_target:
                    to_dl.append(it)
                    pending_cnt[c] += 1

            if not to_dl:
                continue

            with ThreadPoolExecutor(max_workers=workers) as ex:
                fut_map = {ex.submit(_download_artaxor_one, sess, it, RAW_ARTAXOR_DIR): it for it in to_dl}
                for fut in as_completed(fut_map):
                    it = fut_map[fut]
                    _, ok = fut.result()
                    if ok:
                        it_clean = {k: v for k, v in it.items() if k != "src_url"}
                        order_items[it["order_id"]].append(it_clean)

            tot_now = sum(len(v) for v in order_items.values())
            dt = max(time.time() - t0, 0.1)
            counts_s = " ".join(f"{ORDER_NAMES[c][:3]}={len(order_items[c])}" for c in sorted(VALID_CATS))
            print(
                f"  [ArTaxOr {hf_split} p{pass_idx} off={offset:5d}] {tot_now}/{per_order_target*6} "
                f"({tot_now/dt:.2f} imgs/s) | {counts_s}",
                flush=True,
            )

    return [it for c in sorted(VALID_CATS) for it in order_items[c]]


def main() -> None:
    ap = argparse.ArgumentParser(description="Fetch order-balanced ArTaxOr macro wildlife insect images")
    ap.add_argument("--train-per-order", type=int, default=160, help="Images per order from ArTaxOr train (x6 orders)")
    ap.add_argument("--val-per-order", type=int, default=40, help="Images per order from ArTaxOr validation (x6 orders)")
    ap.add_argument("--max-dim-pref", type=int, default=2100, help="Prefer crisp <=2100px photos on pass 0 for fast download")
    ap.add_argument("--workers", type=int, default=12)
    args = ap.parse_args()

    existing_by_id: Dict[str, dict] = {}
    if ARTAXOR_MANIFEST_JSON.exists():
        old = json.loads(ARTAXOR_MANIFEST_JSON.read_text(encoding="utf-8"))
        for it in old.get("items", []):
            existing_by_id[it["id"]] = it

    sess = _make_session(workers=args.workers)
    tr_va_raw = _collect_and_download_split(
        sess, "train", args.train_per_order, max_rows_scan=12300,
        max_dim_pref=args.max_dim_pref, workers=args.workers, existing_by_id=existing_by_id,
    )
    te_raw = _collect_and_download_split(
        sess, "validation", args.val_per_order, max_rows_scan=1538,
        max_dim_pref=args.max_dim_pref, workers=args.workers, existing_by_id=existing_by_id,
    )

    # Stratified 88% tr / 12% va split by order_id & image_id (deterministic seed)
    rng = np.random.default_rng(20270103)
    by_order: Dict[int, List[dict]] = {c: [] for c in sorted(VALID_CATS)}
    for it in tr_va_raw:
        by_order[it["order_id"]].append(it)

    items: List[dict] = []
    for c in sorted(VALID_CATS):
        lst = sorted(by_order[c], key=lambda x: x["artaxor_id"])
        rng.shuffle(lst)
        n_va = max(12, int(round(0.12 * len(lst))))
        for it in lst[:n_va]:
            items.append({**it, "split": "va"})
        for it in lst[n_va:]:
            items.append({**it, "split": "tr"})
    for it in te_raw:
        items.append({**it, "split": "te"})

    # Assert 0 cross-split ID overlap
    sp_ids = {s: {it["id"] for it in items if it["split"] == s} for s in ("tr", "va", "te")}
    assert sp_ids["tr"].isdisjoint(sp_ids["va"])
    assert sp_ids["tr"].isdisjoint(sp_ids["te"])
    assert sp_ids["va"].isdisjoint(sp_ids["te"])

    summary = Counter((it["split"], it["domain"]) for it in items)
    manifest = {
        "schema": "artaxor_insect_v1",
        "total_items": len(items),
        "counts": {f"{sp}:{dom}": cnt for (sp, dom), cnt in sorted(summary.items())},
        "items": items,
    }
    ARTAXOR_MANIFEST_JSON.parent.mkdir(parents=True, exist_ok=True)
    ARTAXOR_MANIFEST_JSON.write_text(json.dumps(manifest), encoding="utf-8")
    print(f"[DONE] Saved {ARTAXOR_MANIFEST_JSON} ({len(items)} total order-balanced ArTaxOr images):", flush=True)
    for sp in ("tr", "va", "te"):
        n_sp = sum(1 for it in items if it["split"] == sp)
        print(f"  {sp}: {n_sp} imgs", flush=True)


if __name__ == "__main__":
    main()
