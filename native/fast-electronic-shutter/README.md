# Native Fast Electronic Shutter (1/10000–1/25600 s) Source

Self-contained authored C / ARM Thumb-2 sources and exact A7M4 layout manifest for **Method 29: Native Fast Electronic Shutter (1/10000–1/25600 s)** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 29: Fast Electronic Shutter (1/10000–1/25600 s)](../../methods/29-fast-electronic-shutter/README.md) ([English](../../methods/29-fast-electronic-shutter/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `es_cp.c` & `es_cp_hooks.S`: 100% stateless freestanding ARM Thumb-2 CP shutter-ceiling engine (`0 B` RW RAM, `0 B` `.data`/`.bss`) compiled by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) into `.cp_ext_stream` (8 BL sites reusing [`../high-speed-burst/hsb_cp_hooks.S`](../high-speed-burst/hsb_cp_hooks.S) `hsb_opt_dispatch_bridge` at +0 B `.cp_ext_text` cost + 2 leaf max-Tv getter bridges in `.og_cp_gates3`):
  - **Zero stacked-sensor (TD) contamination**: leaves `[0x0148A4CE + 0x04] == 0` in RAM at all times so stock non-TD sensor/exposure pipelines remain intact.
  - **Dynamic max-Tv policy across 10 CP hooks**:
    - *Mechanical / EFCS* or *Movie / S&Q*: strictly locked at stock `1/8000 s` (`0x1D00`).
    - *Electronic / Silent + Uncompressed RAW* (pure, RAW+JPEG/HEIF, or dual-slot mixed Uncompressed): capped at `1/10000 s` (`0x1D55` in 1/3-stop; `1/8000 s` in 1/2-stop), always 14-bit.
    - *Electronic / Silent + JPEG / HEIF / cRAW / Lossless RAW (S/M/L)*: unlocked up to `1/25600 s` (`0x1EAA`).
  - **12-bit Auto-Promotion Interop**: cooperates with [`../high-speed-burst/hsb_cp.c`](../high-speed-burst/hsb_cp.c) (`0x0041DF5A`/`0x0041DF9A` inAsync & `0x00445F18`/`0x00449776` inSync) to auto-promote exposures faster than `1/12800 s` (`0x1DAA`) to 12-bit IMX710 readout (`0xA100` FF / `0xA130` APS-C) for cRAW/Lossless/JPEG/HEIF while keeping Uncompressed RAW strictly 14-bit.

No Sony firmware binaries are bundled in this repository.
