#!/usr/bin/env python3
"""Open Images V7 Insect + Confirmed 0-Insect Hard-Negative Indexer & Downloader.

Produces a strictly disjoint master Open Images V7 index (`oid_master_manifest.json`)
and downloads images via fast Flickr Thumbnail300KURL with CVDF AWS S3 fallback.

Strict anti-contamination & cleanliness guarantees:
  1. Positive insects:
       - Uses all 8 winged/legged boxable insect MIDs (Butterfly, Dragonfly, Bee, Beetle,
         Ladybug, Ant, Moths & butterflies, Insect); excludes worm-like Caterpillar from
         positives to avoid twig/stem false locks.
       - Drops IsGroupOf=1, IsDepiction=1, IsInside=1, and non-zero EXIF Rotation images.
       - Filters out mislabeled Spider / Scorpion / Centipede / Millipede / Tick / Isopod
         boxes on generic `/m/03vt0` (Insect) annotations via cross-check against both
         boxable arthropod boxes AND full 20,932-class OIDv7 human image labels.
       - Applies per-image taxonomic-specificity greedy NMS (IoU >= 0.55) to collapse
         duplicate parent/child boxes (e.g. Butterfly + Moths&butterflies + Insect) into
         one clean box per physical insect, while retaining ALL raw insect/arthropod boxes
         in `excl` so same-scene background crops never touch any insect or spider.
  2. Confirmed 0-insect pure negatives (flowers/foliage, night lights, bio washout, general):
       - Excludes ANY image having ANY insect/arthropod/invertebrate box OR ANY Confidence=1
         label matching the full OIDv7 insect/arthropod/spider/larva/beehive MID set.
       - Strictly split by source & ImageID:
           * OIDv7 `test` split       -> `tr` and `va` ONLY (zero overlap with `te`/`ood`)
           * OIDv7 `validation` split -> `te` and `ood` ONLY (zero overlap with `tr`/`va`)
"""
from __future__ import annotations

import argparse
import csv
import json
import re
import sys
import time
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

import cv2
import numpy as np
import requests
from tqdm import tqdm

PROJECT_ROOT = Path(__file__).resolve().parents[1]
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))

from paths import DATASETS_DIR  # noqa: E402

INSECT_ROOT = DATASETS_DIR / "insect"
META_DIR = INSECT_ROOT / "meta"
RAW_OID_DIR = INSECT_ROOT / "raw" / "oid"
OID_MANIFEST_JSON = INSECT_ROOT / "raw" / "oid_master_manifest.json"

# Boxable insect MIDs (ordered by taxonomic specificity for hierarchy NMS)
INSECT_PRIORITY: Dict[str, int] = {
    "/m/0gj37": 10,  # Ladybug
    "/m/0cyf8": 9,   # Butterfly
    "/m/0ft9s": 9,   # Dragonfly
    "/m/01h3n": 8,   # Bee
    "/m/020jm": 8,   # Beetle
    "/m/0_k2": 8,    # Ant
    "/m/0d_2m": 6,   # Moths and butterflies
    "/m/03vt0": 2,   # Generic Insect (Grasshopper, Mantis, Wasp, Hoverfly, Fly, Cicada, True bug, etc.)
}
INSECT_POS_MIDS: Set[str] = set(INSECT_PRIORITY.keys())
CATERPILLAR_MID = "/m/0cydv"

# Non-insect arthropods / invertebrates to strip from generic /m/03vt0 AND pure negatives
NON_INSECT_ARTHRO_MIDS: Set[str] = {
    "/m/09kmb",   # Spider
    "/m/0lz1c",   # Arachnid
    "/m/0755b",   # Scorpion
    "/m/019h78",  # Centipede
    "/m/0pkh4",   # Millipedes
    "/m/0175cv",  # Tick
    "/m/035vxb",  # Isopod
    "/m/0f9_l",   # Snail
    "/m/084hf",   # Worm
    "/m/01l256",  # Slug
    "/m/01ftxv",  # Mite
    "/m/0g88v",   # Brown recluse spider
    "/m/03nm8c",  # European garden spider
    "/m/0279ct",  # Orb-weaver spider
    "/m/01xyy3",  # Tangle-web spider
    "/m/01q6_m",  # Widow spider
    "/m/01pbww",  # Wolf spider
    "/m/0dzdms",  # Yellow garden spider
    "/m/09872",   # Oniscidea (woodlouse)
    "/m/03xxp",   # Invertebrate
    "/m/0zkm",    # Arthropod
}

# Domain-specific macro/foliage & light distractor MIDs
FLOWER_FOLIAGE_MIDS: Set[str] = {
    "/m/0c9ph5",  # Flower
    "/m/06m11",   # Rose
    "/m/0jqgx",   # Lily
    "/m/0ftb8",   # Common sunflower
    "/m/04gth",   # Lavender (Plant)
    "/m/05s2s",   # Plant
    "/m/03fp41",  # Houseplant
    "/m/07j7r",   # Tree
    "/m/0cffdh",  # Maple
    "/m/0mw_6",   # Willow
    "/m/052sf",   # Mushroom
    "/m/09t49",   # Leaf
    "/m/0by2r",   # Bud
    "/m/01ttd6",  # Plant stem
    "/m/07fbm7",  # Strawberry
    "/m/0388q",   # Grape
}

NIGHT_LIGHT_MIDS: Set[str] = {
    "/m/033rq4",  # Street light
    "/m/01jfsr",  # Lantern
    "/m/0dtln",   # Lamp
    "/m/0h8l4fh", # Light bulb
    "/m/0c06p",   # Candle
    "/m/015qff",  # Traffic light
}

BIO_WASHOUT_MIDS: Set[str] = {
    "/m/015p6",   # Bird
    "/m/01f8m5",  # Blue jay
    "/m/0h23m",   # Sparrow
    "/m/0gv1x",   # Parrot
    "/m/09d5_",   # Owl
    "/m/01dy8n",  # Woodpecker
    "/m/09ddx",   # Duck
    "/m/0bt9lr",  # Dog
    "/m/01yrx",   # Cat
    "/m/071qp",   # Squirrel
    "/m/09ld4",   # Frog
    "/m/04m9y",   # Lizard
    "/m/04rky",   # Mammal
    "/m/0dzct",   # Human face
    "/m/04hgtk",  # Human head
    "/m/09kx5",   # Deer
    "/m/0306r",   # Fox
    "/m/06mf6",   # Rabbit
    "/m/03k3r",   # Horse
}

# Fine-grained insect keyword regex for exhaustive 0-insect negative exclusion
_EXCLUDE_KW = re.compile(
    r"\b(insect|butterfly|butterflies|moth|moths|dragonfl|damselfl|bee|bees|bumblebee|"
    r"honeybee|wasp|hornet|yellowjacket|hoverfl|beetle|ladybug|ladybird|firefl|weevil|"
    r"scarab|chafer|mantis|grasshopper|locust|cricket|katydid|cicada|ant|ants|termite|"
    r"fly|flies|mosquito|gnat|midge|aphid|shield bug|stink bug|true bug|leafhopper|"
    r"planthopper|earwig|cockroach|stick insect|phasmid|caterpillar|larva|pupa|chrysalis|"
    r"cocoon|mayfl|stonefl|caddisfl|lacewing|sawfl|flea|louse|thrips|lepidoptera|odonata|"
    r"coleoptera|hymenoptera|diptera|hemiptera|orthoptera|mantodea|arthropod|invertebrate|"
    r"spider|arachnid|scorpion|centipede|millipede|tick|mite|isopod|woodlouse|snail|slug|"
    r"worm|beehive|honeycomb|swallowtail|monarch|skipper|fritillary|morpho|pieridae|"
    r"nymphalidae|lycaenidae|papilionidae|silkworm)\b",
    re.I,
)


def _load_full_exclude_mids() -> Set[str]:
    mids = set(INSECT_POS_MIDS) | {CATERPILLAR_MID} | NON_INSECT_ARTHRO_MIDS | {"/m/01gllr", "/m/0fz0h"}
    desc_p = META_DIR / "oidv7-class-descriptions.csv"
    if desc_p.exists():
        with open(desc_p, encoding="utf-8") as f:
            for mid, name in csv.reader(f):
                if _EXCLUDE_KW.search(name):
                    mids.add(mid)
    return mids


def _box_iou_xyxy(a: Tuple[float, float, float, float], b: Tuple[float, float, float, float]) -> float:
    ix1, iy1 = max(a[0], b[0]), max(a[1], b[1])
    ix2, iy2 = min(a[2], b[2]), min(a[3], b[3])
    iw, ih = max(0.0, ix2 - ix1), max(0.0, iy2 - iy1)
    inter = iw * ih
    if inter <= 0.0:
        return 0.0
    aa = max(0.0, a[2] - a[0]) * max(0.0, a[3] - a[1])
    ba = max(0.0, b[2] - b[0]) * max(0.0, b[3] - b[1])
    return inter / max(aa + ba - inter, 1e-8)


def _nms_insect_boxes(boxes: List[dict], iou_th: float = 0.55) -> List[dict]:
    """Collapse duplicate Open Images parent/child boxes (e.g. Butterfly + Insect) into one box."""
    ordered = sorted(
        boxes,
        key=lambda b: (INSECT_PRIORITY.get(b["mid"], 0), (b["nbox"][2] - b["nbox"][0]) * (b["nbox"][3] - b["nbox"][1])),
        reverse=True,
    )
    kept: List[dict] = []
    for cand in ordered:
        if any(_box_iou_xyxy(cand["nbox"], k["nbox"]) >= iou_th for k in kept):
            continue
        kept.append(cand)
    return kept


def _classify_taxon(boxes: List[dict], hl: Set[str]) -> str:
    mids = {b["mid"] for b in boxes}
    if "/m/0cyf8" in mids:
        return "Butterfly"
    if "/m/0ft9s" in mids:
        return "Dragonfly"
    if "/m/01h3n" in mids:
        return "Bee"
    if "/m/0gj37" in mids:
        return "Ladybug"
    if "/m/020jm" in mids:
        return "Beetle"
    if "/m/0_k2" in mids:
        return "Ant"
    if "/m/0d_2m" in mids:
        return "Moth/Butterfly"
    if "/m/03_0x5" in hl or "/m/0jtkg" in hl or "/m/09xqv" in hl or "/m/0j8mx" in hl:
        return "Grasshopper/Cricket"
    if "/m/03gw60r" in hl:
        return "Mantis"
    if "/m/0j_yc" in hl or "/m/01h4v9" in hl:
        return "Wasp/Hornet"
    if "/m/0h2mp" in hl or "/m/09f96" in hl or "/m/0f7sw" in hl or "/m/01jl_1" in hl or "/m/0947n4" in hl:
        return "Fly/Cicada"
    if "/m/0hlhl" in hl or "/m/01pbsh" in hl:
        return "Moth"
    return "Insect_other"


def _scan_oid_split(oid_split: str, full_excl_mids: Set[str]) -> dict:
    """Scan one OIDv7 split ('validation' or 'test') and return clean pos + verified 0-insect neg pools."""
    rot_csv = META_DIR / f"{oid_split}-images-with-rotation.csv"
    bbox_csv = META_DIR / f"{oid_split}-annotations-bbox.csv"
    hl_csv = META_DIR / (
        "oidv7-val-annotations-human-imagelabels.csv"
        if oid_split == "validation"
        else "oidv7-test-annotations-human-imagelabels.csv"
    )

    # 1. Rotation & URLs (strictly keep Rotation in ('', '0', '0.0'))
    valid_urls: Dict[str, str] = {}
    with open(rot_csv, encoding="utf-8") as f:
        for r in csv.DictReader(f):
            rot = (r.get("Rotation") or "").strip()
            if rot not in ("", "0", "0.0"):
                continue
            iid = r["ImageID"]
            thumb = (r.get("Thumbnail300KURL") or "").strip()
            valid_urls[iid] = thumb

    # 2. Human image labels (Confidence == 1)
    pos_hl: Dict[str, Set[str]] = defaultdict(set)
    excl_hl_imgs: Set[str] = set()
    with open(hl_csv, encoding="utf-8") as f:
        for r in csv.DictReader(f):
            if r["Confidence"] == "1":
                iid, m = r["ImageID"], r["LabelName"]
                if iid not in valid_urls:
                    continue
                pos_hl[iid].add(m)
                if m in full_excl_mids:
                    excl_hl_imgs.add(iid)

    # 3. Bounding boxes
    raw_insect_boxes: Dict[str, List[dict]] = defaultdict(list)
    all_excl_boxes: Dict[str, List[Tuple[float, float, float, float]]] = defaultdict(list)
    arthro_boxes: Dict[str, List[Tuple[float, float, float, float]]] = defaultdict(list)
    any_excl_box_imgs: Set[str] = set()

    with open(bbox_csv, encoding="utf-8") as f:
        for r in csv.DictReader(f):
            iid, m = r["ImageID"], r["LabelName"]
            if iid not in valid_urls:
                continue
            x1, x2, y1, y2 = float(r["XMin"]), float(r["XMax"]), float(r["YMin"]), float(r["YMax"])
            if m in full_excl_mids:
                any_excl_box_imgs.add(iid)
                all_excl_boxes[iid].append((x1, y1, x2, y2))
            if m in NON_INSECT_ARTHRO_MIDS:
                arthro_boxes[iid].append((x1, y1, x2, y2))
            if m in INSECT_POS_MIDS:
                if r["IsGroupOf"] == "1" or r["IsDepiction"] == "1" or r["IsInside"] == "1":
                    continue
                w, h = x2 - x1, y2 - y1
                if w < 0.04 or h < 0.04 or w * h < 0.004:
                    continue
                raw_insect_boxes[iid].append({"mid": m, "nbox": (x1, y1, x2, y2)})

    # 4. Curate clean true-insect positives
    pos_items: List[dict] = []
    dropped_arthro = 0
    taxon_counts = Counter()
    for iid in sorted(raw_insect_boxes.keys()):
        hl = pos_hl.get(iid, set())
        aboxes = arthro_boxes.get(iid, [])
        clean_boxes = []
        for b in raw_insect_boxes[iid]:
            # If generic Insect box overlaps a Spider/Scorpion/Centipede box, drop it
            if b["mid"] == "/m/03vt0" and any(_box_iou_xyxy(b["nbox"], ab) >= 0.30 for ab in aboxes):
                continue
            clean_boxes.append(b)
        if not clean_boxes:
            dropped_arthro += 1
            continue
        has_specific = any(b["mid"] != "/m/03vt0" for b in clean_boxes)
        if (not has_specific) and (bool(hl & NON_INSECT_ARTHRO_MIDS) or bool(aboxes)):
            dropped_arthro += 1
            continue
        # Drop pure caterpillar-only images mis-boxed as generic Insect
        if (not has_specific) and (CATERPILLAR_MID in hl):
            continue
        deduped = _nms_insect_boxes(clean_boxes, iou_th=0.55)
        if not deduped:
            continue
        taxon = _classify_taxon(deduped, hl)
        taxon_counts[taxon] += 1
        pos_items.append({
            "id": f"oid_{oid_split}_{iid}",
            "oid_id": iid,
            "oid_split": oid_split,
            "source": f"openimages_v7_{oid_split}",
            "role": "pos",
            "domain": taxon,
            "thumb_url": valid_urls[iid],
            "s3_url": f"https://s3.amazonaws.com/open-images-dataset/{oid_split}/{iid}.jpg",
            "nboxes": [list(b["nbox"]) for b in deduped],
            "excl_nboxes": [list(eb) for eb in all_excl_boxes.get(iid, [])],
        })

    # 5. Confirmed 0-insect negative pools (strictly disjoint from any excluded box OR label)
    excl_all = any_excl_box_imgs | excl_hl_imgs
    neg_flower: List[dict] = []
    neg_light: List[dict] = []
    neg_bio: List[dict] = []
    neg_gen: List[dict] = []

    for iid in sorted(valid_urls.keys()):
        if iid in excl_all:
            continue
        hl = pos_hl.get(iid, set())
        if not hl:
            continue
        base = {
            "id": f"oid_{oid_split}_{iid}",
            "oid_id": iid,
            "oid_split": oid_split,
            "source": f"openimages_v7_{oid_split}",
            "thumb_url": valid_urls[iid],
            "s3_url": f"https://s3.amazonaws.com/open-images-dataset/{oid_split}/{iid}.jpg",
            "nboxes": [],
            "excl_nboxes": [],
        }
        if hl & NIGHT_LIGHT_MIDS:
            neg_light.append({**base, "role": "neg_light", "domain": "night_light"})
        elif hl & FLOWER_FOLIAGE_MIDS:
            neg_flower.append({**base, "role": "neg_flower", "domain": "flower_foliage"})
        elif hl & BIO_WASHOUT_MIDS:
            neg_bio.append({**base, "role": "neg_bio", "domain": "bio_washout"})
        else:
            neg_gen.append({**base, "role": "neg_gen", "domain": "general"})

    print(
        f"[OID {oid_split}] pos={len(pos_items)} (dropped_arthro={dropped_arthro}), "
        f"0-insect pools: flower={len(neg_flower):,}, light={len(neg_light):,}, "
        f"bio={len(neg_bio):,}, gen={len(neg_gen):,}"
    )
    print("  taxa:", dict(taxon_counts.most_common()))
    return {
        "pos": pos_items,
        "neg_flower": neg_flower,
        "neg_light": neg_light,
        "neg_bio": neg_bio,
        "neg_gen": neg_gen,
    }


def build_oid_manifest(force: bool = False) -> dict:
    if OID_MANIFEST_JSON.exists() and not force:
        return json.loads(OID_MANIFEST_JSON.read_text(encoding="utf-8"))

    full_excl = _load_full_exclude_mids()
    print(f"Loaded {len(full_excl)} exhaustive insect/arthropod exclusion MIDs for 0-insect guarantee.")

    test_pool = _scan_oid_split("test", full_excl)
    val_pool = _scan_oid_split("validation", full_excl)

    rng = np.random.default_rng(20270102)

    def _pick(lst: List[dict], n: int) -> List[dict]:
        idx = rng.permutation(len(lst))[: min(n, len(lst))]
        return [lst[int(i)] for i in sorted(idx)]

    def _split_list(lst: List[dict], counts: List[Tuple[str, int]]) -> Dict[str, List[dict]]:
        perm = rng.permutation(len(lst))
        out: Dict[str, List[dict]] = {}
        cur = 0
        for name, n in counts:
            take = min(n, max(0, len(perm) - cur))
            out[name] = [lst[int(i)] for i in perm[cur : cur + take]]
            cur += take
        return out

    # Strict split assignment:
    # - OIDv7 `test` split       -> `tr` and `va` ONLY
    # - OIDv7 `validation` split -> `te` and `ood` ONLY
    test_pos = list(test_pool["pos"])
    rng.shuffle(test_pos)
    n_va_pos = max(130, int(round(0.12 * len(test_pos))))
    va_pos = test_pos[:n_va_pos]
    tr_pos = test_pos[n_va_pos:]

    te_pos = list(val_pool["pos"])

    # Partition test-split 0-insect negatives into tr vs va (disjoint!)
    tr_va_flower = _split_list(test_pool["neg_flower"], [("tr", 780), ("va", 110)])
    tr_va_light = _split_list(test_pool["neg_light"], [("tr", 220), ("va", 35)])
    tr_va_bio = _split_list(test_pool["neg_bio"], [("tr", 650), ("va", 130)])
    tr_va_gen = _split_list(test_pool["neg_gen"], [("tr", 850), ("va", 170)])

    # Partition validation-split 0-insect negatives into te vs ood (disjoint!)
    te_ood_flower = _split_list(val_pool["neg_flower"], [("te", 130), ("ood", 130)])
    te_ood_light = _split_list(val_pool["neg_light"], [("te", 35), ("ood", 25)])
    te_ood_bio = _split_list(val_pool["neg_bio"], [("te", 150), ("ood", 120)])
    te_ood_gen = _split_list(val_pool["neg_gen"], [("te", 170), ("ood", 140)])

    items: List[dict] = []
    for sp_name, lst in [
        ("tr", tr_pos),
        ("va", va_pos),
        ("te", te_pos),
        ("tr", tr_va_flower["tr"]),
        ("va", tr_va_flower["va"]),
        ("tr", tr_va_light["tr"]),
        ("va", tr_va_light["va"]),
        ("tr", tr_va_bio["tr"]),
        ("va", tr_va_bio["va"]),
        ("tr", tr_va_gen["tr"]),
        ("va", tr_va_gen["va"]),
        ("te", te_ood_flower["te"]),
        ("ood", te_ood_flower["ood"]),
        ("te", te_ood_light["te"]),
        ("ood", te_ood_light["ood"]),
        ("te", te_ood_bio["te"]),
        ("ood", te_ood_bio["ood"]),
        ("te", te_ood_gen["te"]),
        ("ood", te_ood_gen["ood"]),
    ]:
        for it in lst:
            items.append({**it, "split": sp_name})

    # Verify global ID uniqueness across all splits!
    by_sp: Dict[str, Set[str]] = defaultdict(set)
    for it in items:
        by_sp[it["split"]].add(it["id"])
    for a, b in (("tr", "va"), ("tr", "te"), ("tr", "ood"), ("va", "te"), ("va", "ood"), ("te", "ood")):
        assert by_sp[a].isdisjoint(by_sp[b]), f"OID ID leak between {a} and {b}!"
    assert len(items) == len({it["id"] for it in items}), "Duplicate ID inside OID manifest!"

    summary = Counter((it["split"], it["role"]) for it in items)
    manifest = {
        "schema": "oid_insect_v1",
        "total_items": len(items),
        "counts": {f"{sp}:{rl}": cnt for (sp, rl), cnt in sorted(summary.items())},
        "items": items,
    }
    OID_MANIFEST_JSON.parent.mkdir(parents=True, exist_ok=True)
    OID_MANIFEST_JSON.write_text(json.dumps(manifest), encoding="utf-8")
    print(f"[OK] Saved {OID_MANIFEST_JSON} ({len(items)} total unique OIDv7 items):")
    for k, v in manifest["counts"].items():
        print(f"  {k:20s}: {v}")
    return manifest


def _decode_and_resize_jpeg(raw: bytes, max_edge: int = 1024) -> Optional[bytes]:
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
        img = cv2.resize(img, (max(1, int(round(w * sc))), max(1, int(round(h * sc)))), interpolation=cv2.INTER_AREA)
        ok, enc = cv2.imencode(".jpg", img, [int(cv2.IMWRITE_JPEG_QUALITY), 92])
        return enc.tobytes() if ok else None
    return raw if raw[:2] == b"\xff\xd8" else cv2.imencode(".jpg", img, [int(cv2.IMWRITE_JPEG_QUALITY), 92])[1].tobytes()


def _download_one_oid(session: requests.Session, item: dict, out_dir: Path) -> Tuple[str, bool, str]:
    dst = out_dir / f"{item['id']}.jpg"
    if dst.exists() and dst.stat().st_size > 2048:
        return item["id"], True, "cached"
    urls = []
    if item.get("thumb_url"):
        urls.append(("thumb", item["thumb_url"]))
    urls.append(("s3", item["s3_url"]))
    tmp = dst.with_suffix(".tmp")
    for src_tag, url in urls:
        for _ in range(2):
            try:
                r = session.get(url, timeout=18)
                if r.status_code == 200 and len(r.content) > 2048:
                    data = _decode_and_resize_jpeg(r.content, max_edge=1024)
                    if data is not None:
                        tmp.write_bytes(data)
                        tmp.replace(dst)
                        return item["id"], True, src_tag
                elif r.status_code in (403, 404, 410):
                    break
            except Exception:
                pass
    if tmp.exists():
        tmp.unlink(missing_ok=True)
    return item["id"], False, "fail"


def download_oid_images(manifest: dict, workers: int = 24) -> None:
    RAW_OID_DIR.mkdir(parents=True, exist_ok=True)
    items = manifest["items"]
    need = [
        it for it in items
        if not ((RAW_OID_DIR / f"{it['id']}.jpg").exists() and (RAW_OID_DIR / f"{it['id']}.jpg").stat().st_size > 2048)
    ]
    print(f"Downloading {len(need)}/{len(items)} OIDv7 JPEGs into {RAW_OID_DIR} ({workers} threads)...", flush=True)
    if not need:
        print("All OIDv7 JPEGs already cached on disk.", flush=True)
        return

    sess = requests.Session()
    adapter = requests.adapters.HTTPAdapter(pool_connections=workers, pool_maxsize=workers * 2)
    sess.mount("http://", adapter)
    sess.mount("https://", adapter)
    sess.headers["User-Agent"] = "SA07-AF-Research-DatasetBuilder/1.0"

    t0 = time.time()
    stats = Counter()
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(_download_one_oid, sess, it, RAW_OID_DIR) for it in need]
        done = 0
        for fut in as_completed(futs):
            _, ok, tag = fut.result()
            stats[tag] += 1
            done += 1
            if done % 250 == 0 or done == len(futs):
                dt = max(time.time() - t0, 0.1)
                print(
                    f"  [OID DL] {done}/{len(futs)} ({done/dt:.1f} imgs/s) | "
                    f"thumb={stats['thumb']} s3={stats['s3']} fail={stats['fail']}",
                    flush=True,
                )
    on_disk = len(list(RAW_OID_DIR.glob("*.jpg")))
    print(f"[DONE] OIDv7 download complete in {time.time()-t0:.1f}s: on_disk={on_disk}/{len(items)}", flush=True)


def main() -> None:
    ap = argparse.ArgumentParser(description="Build & download Open Images V7 Insect + 0-Insect pools")
    ap.add_argument("--force-manifest", action="store_true")
    ap.add_argument("--manifest-only", action="store_true")
    ap.add_argument("--workers", type=int, default=24)
    args = ap.parse_args()

    manifest = build_oid_manifest(force=args.force_manifest)
    if not args.manifest_only:
        download_oid_images(manifest, workers=args.workers)


if __name__ == "__main__":
    main()
