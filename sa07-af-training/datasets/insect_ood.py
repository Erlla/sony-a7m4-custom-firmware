#!/usr/bin/env python3
"""Fetch & curate 100% Cross-Source External OOD Insect Blind Test Set.

Completely disjoint by dataset source from Open Images V7 and ArTaxOr (NEVER used in tr/va/te/mining):
  1. `Greg908/butterfly_detection_inaturalist` (CC0-1.0 iNaturalist Butterfly & Moth Golden Set):
       - Real wildlife butterflies & moths on flowers/foliage (`len(boxes) > 0` ONLY;
         skips unlabeled negatives because 48 of them are non-butterfly insects!).
  2. `Francesco/insects-mytwu` (CC-BY-4.0 Roboflow-100 real-world field insects, 37 MB tar.gz):
       - Keeps ONLY true adult insect classes (legume blister beetle, rice gall midge,
         rice leaf roller, rice leafhopper, rice water weevil, wheat phloeothrips,
         white backed plant hopper, yellow rice borer).
       - Strictly EXCLUDES `red spider` (not an insect) and `army worm` (larva/worm).

Windows CJK-path safe: NEVER calls cv2.imread/cv2.imwrite; always uses cv2.imdecode + Path.write_bytes.
"""
from __future__ import annotations

import argparse
import json
import sys
import tarfile
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import cv2
import numpy as np
import requests

PROJECT_ROOT = Path(__file__).resolve().parents[1]
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))

from paths import DATASETS_DIR  # noqa: E402

INSECT_ROOT = DATASETS_DIR / "insect"
RAW_OOD_DIR = INSECT_ROOT / "raw" / "ood_sources"
OOD_MANIFEST_JSON = INSECT_ROOT / "raw" / "ood_external_manifest.json"

INAT_BASE = "https://huggingface.co/datasets/Greg908/butterfly_detection_inaturalist"
MYTWU_TAR_URL = "https://huggingface.co/datasets/Francesco/insects-mytwu/resolve/main/dataset.tar.gz"

# Exclude red spider & army worm from insects-mytwu
MYTWU_EXCLUDE_SUBSTR = ("spider", "worm", "larva")


def _make_session(workers: int = 12) -> requests.Session:
    sess = requests.Session()
    adapter = requests.adapters.HTTPAdapter(pool_connections=workers, pool_maxsize=workers * 2)
    sess.mount("http://", adapter)
    sess.mount("https://", adapter)
    sess.headers["User-Agent"] = "SA07-AF-Research-DatasetBuilder/1.0"
    return sess


def _decode_resize_jpeg(raw: bytes, max_edge: int = 1024) -> Optional[Tuple[bytes, int, int]]:
    if len(raw) < 1024:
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


def _fetch_inat_butterflies(sess: requests.Session, max_imgs: int = 240, workers: int = 12) -> List[dict]:
    out_dir = RAW_OOD_DIR / "inat_butterfly"
    out_dir.mkdir(parents=True, exist_ok=True)
    ann_url = f"{INAT_BASE}/raw/main/annotations/golden_annotations.jsonl"
    print("[OOD-iNat] Fetching golden_annotations.jsonl & file size list...", flush=True)

    ann_text = None
    for attempt in range(5):
        try:
            r = sess.get(ann_url, timeout=25)
            if r.status_code == 200:
                ann_text = r.text
                break
        except Exception:
            time.sleep(1.5 * (attempt + 1))
    if not ann_text:
        print("[OOD-iNat] Failed to fetch annotations!", flush=True)
        return []

    # Optional size map so we prefer crisp <=1.4MB images first (faster download)
    size_by_name: Dict[str, int] = {}
    try:
        rt = sess.get(
            "https://huggingface.co/api/datasets/Greg908/butterfly_detection_inaturalist/tree/main/data/validation/images",
            timeout=20,
        )
        if rt.status_code == 200:
            for ent in rt.json():
                size_by_name[Path(ent["path"]).name] = int(ent.get("size", 0))
    except Exception:
        pass

    cands: List[dict] = []
    for line in ann_text.splitlines():
        line = line.strip()
        if not line:
            continue
        rec = json.loads(line)
        boxes = rec.get("boxes") or []
        if not boxes or rec.get("error"):
            continue
        pid = int(rec["photo_id"])
        nboxes: List[List[float]] = []
        excl: List[List[float]] = []
        for b in boxes:
            x1 = max(0.0, min(1.0, float(b["left"])))
            y1 = max(0.0, min(1.0, float(b["top"])))
            bw = float(b["width"])
            bh = float(b["height"])
            x2 = max(0.0, min(1.0, x1 + bw))
            y2 = max(0.0, min(1.0, y1 + bh))
            nw, nh = x2 - x1, y2 - y1
            if nw <= 0.01 or nh <= 0.01:
                continue
            excl.append([x1, y1, x2, y2])
            if nw >= 0.04 and nh >= 0.04 and nw * nh >= 0.004:
                nboxes.append([x1, y1, x2, y2])
        if not nboxes:
            continue
        fn = f"{pid}.jpg"
        cands.append({
            "id": f"inat_bf_{pid}",
            "photo_id": pid,
            "file_size": size_by_name.get(fn, 9999999),
            "url": f"{INAT_BASE}/resolve/main/data/validation/images/{fn}",
            "nboxes": nboxes,
            "excl_nboxes": excl,
        })

    # Prefer smaller/crisp files first so download completes rapidly while staying diverse
    cands.sort(key=lambda x: (x["file_size"], x["photo_id"]))
    sel = cands[:max_imgs]
    print(
        f"[OOD-iNat] Selected {len(sel)}/{len(cands)} positive butterfly/moth images "
        f"(est {sum(x['file_size'] for x in sel if x['file_size'] < 9000000)/1e6:.1f} MB)...",
        flush=True,
    )

    def _dl_one(it: dict) -> Optional[dict]:
        dst = out_dir / f"{it['id']}.jpg"
        if dst.exists() and dst.stat().st_size > 2048:
            return {
                "id": it["id"],
                "path": str(dst),
                "split": "ood",
                "role": "pos",
                "source": "inat_butterfly_golden",
                "domain": "Lepidoptera_iNat",
                "nboxes": it["nboxes"],
                "excl_nboxes": it["excl_nboxes"],
            }
        tmp = dst.with_suffix(".tmp")
        for attempt in range(4):
            try:
                r = sess.get(it["url"], timeout=35)
                if r.status_code == 200 and len(r.content) > 2048:
                    res = _decode_resize_jpeg(r.content, max_edge=1024)
                    if res is not None:
                        data, _, _ = res
                        tmp.write_bytes(data)
                        tmp.replace(dst)
                        return {
                            "id": it["id"],
                            "path": str(dst),
                            "split": "ood",
                            "role": "pos",
                            "source": "inat_butterfly_golden",
                            "domain": "Lepidoptera_iNat",
                            "nboxes": it["nboxes"],
                            "excl_nboxes": it["excl_nboxes"],
                        }
                elif r.status_code in (403, 404):
                    break
            except Exception:
                time.sleep(1.2 * (attempt + 1))
        if tmp.exists():
            tmp.unlink(missing_ok=True)
        return None

    kept: List[dict] = []
    t0 = time.time()
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_dl_one, it) for it in sel]
        done = 0
        for fut in as_completed(futs):
            res = fut.result()
            if res is not None:
                kept.append(res)
            done += 1
            if done % 40 == 0 or done == len(futs):
                print(f"  [OOD-iNat] {done}/{len(futs)} -> kept={len(kept)} ({time.time()-t0:.1f}s)", flush=True)
    return kept


def _download_file_chunked(sess: requests.Session, url: str, dst: Path, chunk_mb: int = 2, workers: int = 8) -> bool:
    """Resilient parallel HTTP Range downloader (avoids single-stream stalls on HuggingFace CDN)."""
    r_head = None
    for attempt in range(4):
        try:
            r_head = sess.head(url, allow_redirects=True, timeout=20)
            if r_head.status_code == 200 and r_head.headers.get("Content-Length"):
                break
        except Exception:
            time.sleep(1.5 * (attempt + 1))
    if r_head is None or not r_head.headers.get("Content-Length"):
        return False
    final_url = r_head.url
    total = int(r_head.headers["Content-Length"])
    chunk_sz = chunk_mb * 1024 * 1024
    ranges = [(s, min(total - 1, s + chunk_sz - 1)) for s in range(0, total, chunk_sz)]
    parts: List[Optional[bytes]] = [None] * len(ranges)

    def _get_part(idx: int) -> bool:
        s, e = ranges[idx]
        expected = e - s + 1
        for attempt in range(6):
            try:
                r = sess.get(final_url, headers={"Range": f"bytes={s}-{e}"}, timeout=25)
                if r.status_code in (200, 206) and len(r.content) == expected:
                    parts[idx] = r.content
                    return True
            except Exception:
                time.sleep(1.2 * (attempt + 1))
        return False

    t0 = time.time()
    ok_cnt = 0
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_get_part, i) for i in range(len(ranges))]
        for fut in as_completed(futs):
            if fut.result():
                ok_cnt += 1
    if ok_cnt != len(ranges) or any(p is None for p in parts):
        print(f"  [chunked] incomplete: {ok_cnt}/{len(ranges)} chunks", flush=True)
        return False
    tmp = dst.with_suffix(".tmp")
    with open(tmp, "wb") as f:
        for p in parts:
            f.write(p)  # type: ignore[arg-type]
    tmp.replace(dst)
    print(f"  [chunked] Downloaded {total/1e6:.1f} MB in {time.time()-t0:.1f}s", flush=True)
    return True


def _fetch_mytwu_insects(sess: requests.Session) -> List[dict]:
    out_dir = RAW_OOD_DIR / "mytwu"
    out_dir.mkdir(parents=True, exist_ok=True)
    tar_p = out_dir / "dataset.tar.gz"
    if not (tar_p.exists() and tar_p.stat().st_size > 30_000_000):
        print(f"[OOD-mytwu] Downloading {MYTWU_TAR_URL} (37 MB via 8-thread Range chunks)...", flush=True)
        _download_file_chunked(sess, MYTWU_TAR_URL, tar_p, chunk_mb=2, workers=8)

    if not tar_p.exists():
        print("[OOD-mytwu] Archive download failed!", flush=True)
        return []

    extract_dir = out_dir / "extracted"
    if not (extract_dir.exists() and any(extract_dir.rglob("*.json"))):
        extract_dir.mkdir(parents=True, exist_ok=True)
        print("[OOD-mytwu] Extracting archive...", flush=True)
        with tarfile.open(tar_p, "r:gz") as tf:
            tf.extractall(extract_dir)

    items: List[dict] = []
    taxon_cnt = Counter()
    seen_img_names = set()
    for ann_json in sorted(extract_dir.rglob("_annotations.coco.json")):
        sp_dir = ann_json.parent
        sp_name = sp_dir.name
        d = json.loads(ann_json.read_text(encoding="utf-8"))
        cat_name = {c["id"]: c["name"] for c in d.get("categories", [])}
        img_by_id = {im["id"]: im for im in d.get("images", [])}
        anns_by_img: Dict[int, List[dict]] = {}
        for a in d.get("annotations", []):
            anns_by_img.setdefault(a["image_id"], []).append(a)

        for iid, anns in sorted(anns_by_img.items()):
            im = img_by_id.get(iid)
            if not im:
                continue
            fn = im["file_name"]
            if fn in seen_img_names:
                continue
            img_p = sp_dir / fn
            if not img_p.exists():
                continue
            # Check raw image readable via imdecode
            raw = img_p.read_bytes()
            arr = cv2.imdecode(np.frombuffer(raw, dtype=np.uint8), cv2.IMREAD_COLOR)
            if arr is None:
                continue
            H, W = arr.shape[:2]
            if min(H, W) < 96:
                continue

            # Reject image if it contains spider or worm annotations
            cname_list = [cat_name.get(a["category_id"], "").lower() for a in anns]
            if any(any(ex in cn for ex in MYTWU_EXCLUDE_SUBSTR) for cn in cname_list):
                continue

            nboxes: List[List[float]] = []
            excl: List[List[float]] = []
            prim_name = None
            for a in anns:
                bx, by, bw, bh = [float(v) for v in a["bbox"]]
                x1 = max(0.0, min(1.0, bx / W))
                y1 = max(0.0, min(1.0, by / H))
                x2 = max(0.0, min(1.0, (bx + bw) / W))
                y2 = max(0.0, min(1.0, (by + bh) / H))
                nw, nh = x2 - x1, y2 - y1
                if nw <= 0.01 or nh <= 0.01:
                    continue
                excl.append([x1, y1, x2, y2])
                ar = (nw * W) / max(nh * H, 1.0)
                if nw >= 0.05 and nh >= 0.05 and nw * nh >= 0.005 and 0.32 <= ar <= 4.50:
                    nboxes.append([x1, y1, x2, y2])
                    if prim_name is None:
                        prim_name = cat_name.get(a["category_id"], "field_insect")
            if not nboxes:
                continue
            seen_img_names.add(fn)
            uid = f"mytwu_{sp_name}_{iid}"
            taxon_cnt[prim_name or "field_insect"] += 1
            items.append({
                "id": uid,
                "path": str(img_p),
                "split": "ood",
                "role": "pos",
                "source": f"insects_mytwu_{sp_name}",
                "domain": f"Field_{prim_name}",
                "nboxes": nboxes,
                "excl_nboxes": excl,
            })

    print(f"[OOD-mytwu] Curated {len(items)} clean adult field insect images (spiders/worms excluded):", flush=True)
    print("  taxa:", dict(taxon_cnt.most_common()), flush=True)
    return items


def main() -> None:
    ap = argparse.ArgumentParser(description="Fetch 100% cross-source External OOD Insect blind test images")
    ap.add_argument("--max-inat", type=int, default=240)
    ap.add_argument("--workers", type=int, default=12)
    args = ap.parse_args()

    sess = _make_session(workers=args.workers)
    mytwu_items = _fetch_mytwu_insects(sess)
    inat_items = _fetch_inat_butterflies(sess, max_imgs=args.max_inat, workers=args.workers)

    items = mytwu_items + inat_items
    assert len(items) == len({it["id"] for it in items}), "Duplicate ID in OOD manifest!"
    manifest = {
        "schema": "ood_external_insect_v1",
        "total_items": len(items),
        "n_mytwu": len(mytwu_items),
        "n_inat": len(inat_items),
        "items": items,
    }
    OOD_MANIFEST_JSON.parent.mkdir(parents=True, exist_ok=True)
    OOD_MANIFEST_JSON.write_text(json.dumps(manifest), encoding="utf-8")
    print(f"[DONE] Saved {OOD_MANIFEST_JSON}: {len(items)} total External OOD insect images (mytwu={len(mytwu_items)}, iNat={len(inat_items)})", flush=True)


if __name__ == "__main__":
    main()
