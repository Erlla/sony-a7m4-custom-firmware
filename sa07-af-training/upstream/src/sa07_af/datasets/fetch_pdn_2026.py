"""Resumable downloader for PDN/FDN 2026 training datasets (zero login required)."""
from __future__ import annotations

import sys
import tarfile
import time
import urllib.request
import zipfile
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import DATA_DIR  # noqa: E402

RAW = DATA_DIR / "pdn" / "raw"
RAW.mkdir(parents=True, exist_ok=True)

ITEMS = [
    (
        "yolo26x-pose.pt",
        "https://github.com/ultralytics/assets/releases/download/v8.4.0/yolo26x-pose.pt",
        None,
    ),
    (
        "WFLW_test.tar.gz",
        "https://huggingface.co/datasets/duongnguy/WFLW_augmented/resolve/main/test_data.tar.gz",
        "wflw",
    ),
    (
        "WFLW_train.tar.gz",
        "https://huggingface.co/datasets/duongnguy/WFLW_augmented/resolve/main/train_data.tar.gz",
        "wflw",
    ),
    (
        "annotations_trainval2017.zip",
        "http://images.cocodataset.org/annotations/annotations_trainval2017.zip",
        "coco_ann",
    ),
    (
        "WIDER_val.zip",
        "https://huggingface.co/datasets/CUHK-CSE/wider_face/resolve/main/data/WIDER_val.zip",
        "wider_face",
    ),
    (
        "wider_face_split.zip",
        "https://huggingface.co/datasets/CUHK-CSE/wider_face/resolve/main/data/wider_face_split.zip",
        "wider_face",
    ),
]


def download_file(url: str, dst: Path) -> None:
    tmp = dst.with_suffix(dst.suffix + ".part")
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
    t0 = time.time()
    with urllib.request.urlopen(req, timeout=60) as r:
        total = int(r.headers.get("Content-Length") or 0)
        if dst.exists() and total > 0 and dst.stat().st_size == total:
            print(f"[SKIP] {dst.name} already complete ({total/1e6:.1f} MB)")
            return
        done = 0
        with open(tmp, "wb") as f:
            while True:
                buf = r.read(1024 * 1024)
                if not buf:
                    break
                f.write(buf)
                done += len(buf)
        if total > 0 and done != total:
            raise RuntimeError(f"Short read for {dst.name}: {done}/{total}")
    tmp.replace(dst)
    dt = max(time.time() - t0, 1e-3)
    print(f"[OK]   {dst.name}: {done/1e6:.1f} MB in {dt:.1f}s ({done/1e6/dt:.1f} MB/s)")


def extract_if_needed(arc: Path, sub: str) -> None:
    out_dir = RAW / sub
    marker = out_dir / f".extracted_{arc.name}"
    if marker.exists():
        print(f"[SKIP] already extracted {arc.name} -> {out_dir}")
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    print(f"[UNZIP] {arc.name} -> {out_dir} ...")
    if arc.name.endswith(".tar.gz") or arc.name.endswith(".tgz"):
        with tarfile.open(arc, "r:gz") as tf:
            tf.extractall(out_dir)
    elif arc.name.endswith(".zip"):
        with zipfile.ZipFile(arc, "r") as zf:
            zf.extractall(out_dir)
    marker.write_text("ok", encoding="utf-8")
    print(f"[DONE]  extracted {arc.name}")


def main() -> None:
    for fname, url, extract_sub in ITEMS:
        dst = RAW / fname
        download_file(url, dst)
        if extract_sub:
            extract_if_needed(dst, extract_sub)


if __name__ == "__main__":
    main()
