"""Fast resumable multi-range HTTP downloader for shared COCO 2017 & Open Images V7 assets.

All downloaded artifacts go under `sa07-af-training/work/datasets/coco_shared/`
(gitignored) so car, airplane, train, motorcycle, and insect (read-only) can
share one canonical image & annotation cache.
"""
from __future__ import annotations

import argparse
import os
import sys
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
from typing import List, Tuple

import requests

PROJECT_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = PROJECT_ROOT.parent
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))
from paths import DATASETS_DIR as WORK_ROOT  # noqa: E402
COCO_SHARED = WORK_ROOT / "coco_shared"
OID_META = COCO_SHARED / "openimages_meta"


def download_parallel_range(
    url: str,
    dst: Path,
    workers: int = 24,
    chunk_mb: int = 4,
    keep_part_prefix: bool = True,
) -> Tuple[str, int, float]:
    """Download a large file using parallel HTTP Range requests, preserving any existing .part prefix."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    sess = requests.Session()
    ad = requests.adapters.HTTPAdapter(pool_connections=workers, pool_maxsize=workers * 2)
    sess.mount("http://", ad)
    sess.mount("https://", ad)
    hdrs = {"User-Agent": "Mozilla/5.0"}

    r_head = sess.head(url, headers=hdrs, timeout=20, allow_redirects=True)
    r_head.raise_for_status()
    total = int(r_head.headers.get("Content-Length") or 0)
    if dst.exists() and total > 0 and dst.stat().st_size == total:
        print(f"[SKIP] {dst.name} already complete ({total / 1e6:.1f} MB)", flush=True)
        return dst.name, total, 0.0

    part = dst.with_suffix(dst.suffix + ".part")
    start_offset = 0
    if keep_part_prefix and part.exists():
        with open(part, "rb") as f:
            f.seek(0, 2)
            cur_sz = f.tell()
        if 0 < cur_sz < total:
            # Back off 64 KB just in case the previous killed write had an incomplete tail buffer
            start_offset = max(0, cur_sz - 65536)
            print(f"[RESUME] {dst.name}: reusing first {start_offset / 1e6:.1f} / {total / 1e6:.1f} MB", flush=True)

    # Pre-allocate file to exact total size
    mode = "r+b" if (start_offset > 0 and part.exists()) else "wb"
    with open(part, mode) as f:
        if mode == "wb":
            f.truncate(total)
        else:
            f.seek(total - 1)
            f.write(b"\x00")

    chunk_sz = chunk_mb * 1024 * 1024
    ranges: List[Tuple[int, int]] = []
    pos = start_offset
    while pos < total:
        end = min(total - 1, pos + chunk_sz - 1)
        ranges.append((pos, end))
        pos = end + 1

    print(
        f"[DL-RANGE] {dst.name}: {(total - start_offset) / 1e6:.1f} MB remaining "
        f"({len(ranges)} chunks x {workers} workers)",
        flush=True,
    )
    t0 = time.time()
    done_bytes = 0
    next_report = 25 * 1024 * 1024

    def fetch_range(s: int, e: int) -> Tuple[int, bytes]:
        for attempt in range(6):
            try:
                r = sess.get(url, headers={**hdrs, "Range": f"bytes={s}-{e}"}, timeout=45)
                if r.status_code in (200, 206) and len(r.content) == (e - s + 1):
                    return s, r.content
            except Exception:
                pass
            time.sleep(0.5 * (attempt + 1))
        raise RuntimeError(f"Failed range {s}-{e} for {url}")

    with open(part, "r+b") as out_f:
        with ThreadPoolExecutor(max_workers=workers) as ex:
            futs = [ex.submit(fetch_range, s, e) for s, e in ranges]
            for fut in as_completed(futs):
                s, data = fut.result()
                out_f.seek(s)
                out_f.write(data)
                done_bytes += len(data)
                if done_bytes >= next_report:
                    dt = max(time.time() - t0, 1e-3)
                    print(
                        f"  ... {dst.name}: {(start_offset + done_bytes)/1e6:.1f}/{total/1e6:.1f} MB "
                        f"({done_bytes/1e6/dt:.2f} MB/s)",
                        flush=True,
                    )
                    next_report += 25 * 1024 * 1024
        out_f.flush()

    part.replace(dst)
    dt = time.time() - t0
    print(
        f"[OK] {dst.name}: {total / 1e6:.1f} MB (fetched {done_bytes / 1e6:.1f} MB in {dt:.1f}s, "
        f"{done_bytes / 1e6 / max(dt, 1e-3):.2f} MB/s)",
        flush=True,
    )
    return dst.name, total, dt


def main() -> None:
    ap = argparse.ArgumentParser(description="Parallel range downloader for COCO annotations & OID metadata")
    ap.add_argument("--annotations-only", action="store_true")
    ap.add_argument("--with-val2017-zip", action="store_true")
    ap.add_argument("--workers", type=int, default=24)
    args = ap.parse_args()

    ann_zip = COCO_SHARED / "annotations_trainval2017.zip"
    download_parallel_range(
        "http://images.cocodataset.org/annotations/annotations_trainval2017.zip",
        ann_zip,
        workers=args.workers,
        chunk_mb=2,
        keep_part_prefix=True,
    )
    # Verify zip integrity immediately!
    with zipfile.ZipFile(ann_zip, "r") as zf:
        bad = zf.testzip()
        if bad is not None:
            raise RuntimeError(f"Corrupted member in {ann_zip}: {bad}")
        print(f"[VERIFIED] {ann_zip.name} OK ({len(zf.namelist())} members)", flush=True)

    if args.with_val2017_zip and not args.annotations_only:
        val_zip = COCO_SHARED / "val2017.zip"
        download_parallel_range(
            "http://images.cocodataset.org/zips/val2017.zip",
            val_zip,
            workers=args.workers,
            chunk_mb=4,
            keep_part_prefix=True,
        )


if __name__ == "__main__":
    main()
