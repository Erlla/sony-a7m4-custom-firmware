"""Resumable downloader for 2026 Animal (AP-10K) & Bird (CUB-200-2011) eye/keypoint datasets."""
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

from paths import AF_WORK_ROOT as AF_ROOT  # noqa: E402

TARGETS = [
    (
        AF_ROOT / "data" / "bed" / "raw" / "CUB_200_2011.tgz",
        "https://data.caltech.edu/records/65de6-vp158/files/CUB_200_2011.tgz",
        AF_ROOT / "data" / "bed" / "raw" / "cub200",
    ),
    (
        AF_ROOT / "data" / "aed2" / "raw" / "ap10k-pose.zip",
        "https://huggingface.co/datasets/LibreYOLO/ap10k-pose/resolve/main/ap10k-pose.zip",
        AF_ROOT / "data" / "aed2" / "raw" / "ap10k",
    ),
]


def download(url: str, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
    t0 = time.time()
    with urllib.request.urlopen(req, timeout=60) as r:
        total = int(r.headers.get("Content-Length") or 0)
        if dst.exists() and total > 0 and dst.stat().st_size == total:
            print(f"[SKIP] {dst.name} already complete ({total/1e6:.1f} MB)", flush=True)
            return
        print(f"[DL]   {dst.name} ({total/1e6:.1f} MB) ...", flush=True)
        tmp = dst.with_suffix(dst.suffix + ".part")
        done = 0
        with open(tmp, "wb") as f:
            while True:
                buf = r.read(1024 * 1024)
                if not buf:
                    break
                f.write(buf)
                done += len(buf)
                if done % (200 * 1024 * 1024) == 0:
                    print(f"  {dst.name}: {done/1e6:.0f}/{total/1e6:.0f} MB ({done/1e6/max(time.time()-t0,1e-3):.1f} MB/s)", flush=True)
        if total > 0 and done != total:
            raise RuntimeError(f"Short read {dst.name}: {done}/{total}")
        tmp.replace(dst)
        print(f"[OK]   {dst.name}: {done/1e6:.1f} MB in {time.time()-t0:.1f}s", flush=True)


def extract(arc: Path, out_dir: Path) -> None:
    marker = out_dir / ".extracted"
    if marker.exists():
        print(f"[SKIP] already extracted {arc.name}", flush=True)
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    print(f"[UNZIP] {arc.name} -> {out_dir} ...", flush=True)
    if arc.name.endswith(".tgz") or arc.name.endswith(".tar.gz"):
        with tarfile.open(arc, "r:gz") as tf:
            tf.extractall(out_dir)
    else:
        with zipfile.ZipFile(arc, "r") as zf:
            zf.extractall(out_dir)
    marker.write_text("ok", encoding="utf-8")
    print(f"[DONE]  extracted {arc.name}", flush=True)


def main() -> None:
    for dst, url, out_dir in TARGETS:
        download(url, dst)
        extract(dst, out_dir)


if __name__ == "__main__":
    main()
