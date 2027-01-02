"""Download and extract kiyoonkim/LaPa (22,168 faces, 106-pt landmarks incl. exact pupils)."""
from __future__ import annotations

import sys
import tarfile
import time
import urllib.request
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import DATA_DIR  # noqa: E402

RAW = DATA_DIR / "pdn" / "raw"
DST = RAW / "LaPa.tar.gz"
OUT = RAW / "lapa"
URL = "https://huggingface.co/datasets/kiyoonkim/LaPa/resolve/main/LaPa.tar.gz"


def main() -> None:
    req = urllib.request.Request(URL, headers={"User-Agent": "Mozilla/5.0"})
    t0 = time.time()
    with urllib.request.urlopen(req, timeout=60) as r:
        total = int(r.headers.get("Content-Length") or 0)
        print(f"Downloading LaPa.tar.gz ({total/1e6:.1f} MB) ...", flush=True)
        if not (DST.exists() and total > 0 and DST.stat().st_size == total):
            tmp = DST.with_suffix(".gz.part")
            done = 0
            with open(tmp, "wb") as f:
                while True:
                    buf = r.read(1024 * 1024)
                    if not buf:
                        break
                    f.write(buf)
                    done += len(buf)
                    if done % (100 * 1024 * 1024) == 0:
                        print(f"  {done/1e6:.0f}/{total/1e6:.0f} MB ({done/1e6/max(time.time()-t0,1e-3):.1f} MB/s)", flush=True)
            if total > 0 and done != total:
                raise RuntimeError(f"Short read {done}/{total}")
            tmp.replace(DST)
            print(f"[OK] Downloaded {done/1e6:.1f} MB in {time.time()-t0:.1f}s", flush=True)
        else:
            print(f"[SKIP] LaPa.tar.gz already complete ({total/1e6:.1f} MB)", flush=True)

    marker = OUT / ".extracted"
    if not marker.exists():
        OUT.mkdir(parents=True, exist_ok=True)
        print(f"[UNZIP] Extracting images + landmarks from {DST} ...", flush=True)
        n_ext = 0
        with tarfile.open(DST, "r:gz") as tf:
            for mem in tf:
                # Only extract images/ and landmarks/ (skip bulky segmentation masks to save time & space!)
                if not mem.isfile():
                    continue
                nm = mem.name.replace("\\", "/")
                if "/images/" in nm or "/landmarks/" in nm or nm.endswith((".jpg", ".png", ".txt")):
                    if "/labels/" in nm:
                        continue
                    tf.extract(mem, OUT)
                    n_ext += 1
        marker.write_text(f"ok:{n_ext}", encoding="utf-8")
        print(f"[DONE] Extracted {n_ext} files (images + 106-pt landmarks) to {OUT}", flush=True)


if __name__ == "__main__":
    main()
