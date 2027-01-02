# Method 23: Internal RAW Video Recording (12-bit CinemaDNG & RDC6 `.SRAW v3`, 2.3K–7K)

[中文](README.md) · [Native Source & Architecture](../../native/cinemadng-raw-video/README.md) · [Layout Manifest](../../native/cinemadng-raw-video/reference-layout.json) · [PC SRAW Transcoder](../../native/cinemadng-raw-video/sraw_to_cdng.py) · [New features](../../README.en.md#2-modification-methods)

> **Upstream Attribution (Apache-2.0)**: `.SRAW v3` container compatibility and parts of the RDC6 decoder / container specification in [`native/cinemadng-raw-video/sraw_to_cdng.py`](../../native/cinemadng-raw-video/sraw_to_cdng.py) are derived from [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) under the Apache License, Version 2.0 (see [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md) and [REFERENCES.md](../../REFERENCES.md)). The in-camera CP RAW capture hooks, AP PCIe eDMA + NEON packing/async writer engine, Route B zero-copy exFAT AIO writer, `UPIN 0x80200` cross-file async DNG path, synced 48 kHz 16-bit BWF WAV tap, and 2000 Hz Gyroflow logger are independently authored for unified A7M4 mainline.

Stock Sony ILCE-7M4 (A7 IV) firmware provides no internal RAW video capture. This method unlocks BIONZ XR's **CP L0/L1 linear Bayer RAW (`ENC_TYPE=16`) and native hardware `RDC6` (`ENC_TYPE=6`) channels**, pairing **PCIe Gen3 eDMA (`/dev/pcidma`) → 96 MiB AP DMM (`unit 0x81123`) → 3-core ARM64 NEON pipeline** with a native 4-row menu under **`Shooting → Image Quality/Rec`** to record **2.3K through 7K 3:2 Open Gate RAW video** internally alongside **synced 48 kHz 16-bit stereo BWF `.WAV` audio**, **2000 Hz Gyroflow v1.3 `.gcsv` gyro telemetry**, and per-frame EXIF / Lens / SMPTE TimeCode metadata.

---

## Architecture & Dual High-Speed Write Paths

```mermaid
flowchart TD
    subgraph UI["Native 4-Row RAW Video Menu (Shooting -> Image Quality/Rec, Group 0)"]
        M0["[12] MID 154 (0x09a): RAW Video (Off / On)"]
        M1["[13] MID  32 (0x020): RAW Video Resolution (6 modes, dynamically gated)"]
        M2["[14] MID  30 (0x01e): RAW Video Frame Rate (24/25/30/50/60p, NTSC/PAL + per-res)"]
        M3["[15] MID  72 (0x048): RAW Compression (Uncompressed DNG / RDC6 SRAW)"]
    end

    subgraph CP["CP Side: L0/L1 Bayer RAW Tap & 8-Slot Descriptor Ring (CPAPP-B.BIN: cdng_cp.c)"]
        HOOKS["Hook 1 (0x00431CFC): Selects ENC_TYPE=16 for Uncompressed (B2R=ON clean Live View)
Hook 2 (0x00A1FFE0): Promotes to Movie-safe DMM pools (0x04C4 / 0x043E)
Hook 3 (0x0043B54C StartL2): Publishes 64B descriptor to 0x01566580 (8 slots, torn-read guard)
Cleans 2000 Hz CP Mlog gyro ring (0x01A6167C) + two-stage DMM overwrite fence"]
    end

    subgraph AP["AP Side: PCIe eDMA + 3-Core NEON Pack + Dual Writer (cdng_ap_bridge.c)"]
        DMA["1. PCIe eDMA (/dev/pcidma ioctl 0x40185001)
96 MiB AP DMM (unit 0x81123) 2-slot pipelined DMA || NEON Pack overlap
64 B fast poll + phase-predictive sleep + immediate pack-commit futex wake"]
        PACK["2. Two-Mode High-Throughput Engine (CPU 0..2 Pinned)
Uncompressed DNG: non-temporal stnp q,q 12-bit NEON + 16-super-row L2 work-stealing + 4 KiB DNG 1.4 hdr
RDC6 SRAW: 3-core NEON 256 KiB tile copy -> FRM3 framing + inline gyro LMB + A7M4INDX tail index"]
        SIDE["3. Synchronized Companion Streams (Single-Writer + 2 MiB RU-Aligned)
ADT flow[5] -> 48 kHz 16-bit stereo BWF .WAV (MAP_POPULATE 4 MiB ring + 256 KiB 64-bit GPR / USB 2 MiB RU)
CP Mlog -> 2000 Hz Gyroflow v1.3 .gcsv (1 MiB/16 s defer + USB 4 MiB double-half 2 MiB RU ring)"]
        WRITE["4. High-Speed Storage & Power Guards (X:/SONY_RAW/CDNGxxxx/)
Path A (PrFILE2 + UPIN 0x80200): Pinned-wring async DNG (QD=24..28 + 4 KiB RU-split + O(1) 0x206 fast-create)
Path B (Route B exFAT): Direct /dev/sda O_DIRECT Linux AIO (QD=28, 4-chunk FIFO sub-waves, 44 MiB reserve)
Inhibits UPM MSS/PSAVE auto power-off during rec; stops rec before USB suspend on power-off"]
        DMA --> PACK --> WRITE
        SIDE --> WRITE
    end

    UI -->|"CMD 0x4000 'CDNG' + REC button intercept (300 ms debounce)"| CP
    CP -->|"PCIe Gen3 eDMA"| DMA
    WRITE --> PC["Direct DaVinci Resolve edit for .DNG
or batch-transcode .SRAW to 12/16-bit CinemaDNG via sraw_to_cdng.py"]
```

---

## Two-Mode RAW Compression & 6-Resolution Matrix

| `RAW Compression` Mode | Format & Footprint | Supported Resolutions (Dynamically Gated in Menu) | Supported Frame Rates (NTSC/PAL) | Post Workflow |
|---|---|---|---|---|
| **`Uncompressed (DNG)`** (`compress_mode = 0`) | 12-bit MSB-first packed linear CinemaDNG 1.4 (`1.5 B/px` + 4 KiB header, `Software = "ILCE-7M4 CDNG"`) | **`2.3K 16:9`** (`2334×1314`, FF, ~`9.29 ms` readout)<br>**`3.5K OG 3:2`** (`3504×2336`, FF, ~`11.85 ms` readout) | `2.3K 16:9`: `24/25/30/50/60p`<br>`3.5K OG 3:2`: `24/25/30/50p` (NTSC `60p` disabled under DNG -> caution `0x0204E8FE`; use `RDC6 (SRAW)` for `60p`) | **Native DaVinci Resolve import** (zero transcode, with synced `.WAV` + `.gcsv`) |
| **`RDC6 (SRAW)`** (`compress_mode = 2`) | Sony hardware RDC6 compressed `.SRAW v3` container (~`1 B/px`, compatible with `xcsilent/a7iv-video-extensions`) | **`2.3K 16:9`** (`2334×1314`)<br>**`3.5K OG 3:2`** (`3504×2336`)<br>**`S35 4.6K 16:9`** (`4672×2628`, ~`13.42 ms`)<br>**`5.8K 1.2x`** (`5760×3240`, ~`16.20 ms`)<br>**`7K FF 16:9`** (`7008×3942`, ~`26.80 ms`)<br>**`7K 3:2 OG`** (`7008×4672`, ~`26.80 ms`) | `2.3K / 3.5K OG / S35 4.6K`: `24/25/30/50/60p`<br>`5.8K 1.2x`: **PAL `50p` only**<br>`7K FF 16:9`: `24/25/30p`<br>`7K 3:2 OG`: `24/25p` | Transcode to 12-bit or 16-bit CinemaDNG with [`sraw_to_cdng.py`](../../native/cinemadng-raw-video/sraw_to_cdng.py) |

---

## Media Directory Layout

RAW clips are written under **`SONY_RAW/`** at the card or USB SSD root, auto-incrementing clip folders (`CDNG0001`, `CDNG0002`, ...) with full compatibility across both FAT32 (8.3 names + automatic 4 GiB multi-part splitting) and exFAT:

```text
X:/SONY_RAW/
├─ CDNG0001/                  # Uncompressed CinemaDNG clip
│  ├─ F0000001.DNG            # 12-bit CinemaDNG 1.4 frame sequence (Software: "ILCE-7M4 CDNG")
│  ├─ F0000002.DNG
│  ├─ ...
│  ├─ C0001.WAV               # Synced 48 kHz 16-bit stereo BWF+iXML 1.52 live-TC WAV audio
│  └─ C0001.gcsv              # 2000 Hz Gyroflow v1.3 IMU log (.GCV on FAT32)
└─ CDNG0002/                  # RDC6 .SRAW v3 clip
   ├─ C0002.SRAW              # .SRAW v3 roll (with live SMPTE TC; FAT32 auto-splits C0002_01.SRAW)
   ├─ C0002.WAV               # Synced 48 kHz 16-bit stereo BWF+iXML 1.52 live-TC WAV audio
   └─ C0002.gcsv              # 2000 Hz companion gyro sidecar (plus inline FRM3 gyro)
```

> **Usage & storage recommendations**:
> - **Live WB metadata, 1-VD anti-tear & My Menu fix**: [`cdng_wb_meta.c`](../../native/cinemadng-raw-video/cdng_wb_meta.c) resolves live Kelvin and AB/GM shifts across all 16 Sony WB modes (C.Temp./Filter, 9 presets, CWB 1–3, AWB) into `.SRAW v3` headers/frames and `.DNG` metadata; a `Pre-DMA 1500 us` 1-VD age guard eliminates fast-motion frame tearing; and a Table-2 16B fix keeps `RAW Video Resolution` and `RAW Video Frame Rate` properly mapped when added to My Menu.
> - **Playback preview thumbnail card & linked RAW folder deletion**: After each clip stops, [`raw_thumb_ap.c`](../../native/cinemadng-raw-video/raw_thumb_ap.c) and [`me_dbl_raw_thumb.c`](../../native/double-exposure/daemon/me_dbl_raw_thumb.c) render a **1296×864 (16 px MCU-aligned, zero purple bottom line)** preview JPEG in the background with an unobstructed left-side metadata card (resolution, FPS, duration, WB Kelvin, codec, drop badge) registered into native DCF/SIDB Playback; **deleting that preview thumbnail in Playback automatically deletes the linked `X:/SONY_RAW/CDNGxxxx/` clip folder**.
> - **Dual-slot media routing (Slot 1 / Slot 2 / USB SSD)**: [`cdng_ap_bridge.c`](../../native/cinemadng-raw-video/cdng_ap_bridge.c) queries Sony's Rec. Media Settings (`native_movie_rec_media_get`, `0x28f54c0`) to record transparently to **Slot 1 (CFexpress Type A / SD)**, **Slot 2 (SD)**, or a virtual **USB-C SSD** target slot, with clean Route B `ENOSPC` flush/drain on full media.
> - **Pre-RAW snapshot & restore + `MID 34` format lock**: Enabling `RAW Video` atomically snapshots prior Normal Movie & S&Q format/FPS/Proxy/APS-C settings into `/setting/cdng_prev.bin` (`'CDPR'` checksummed) via [`cdng_menu_hooks.c`](../../native/cinemadng-raw-video/cdng_menu_hooks.c) and [`cdng_ap_bridge.c`](../../native/cinemadng-raw-video/cdng_ap_bridge.c), locks and grays out `File Format (MID 34)`, Movie Settings, S&Q, Proxy, and APS-C live in-menu, and cleanly restores the exact pre-RAW stock/custom format when turned Off while keeping Sony's MenuDB `0x03eb07a0` table byte-identical.
> - **2.3K 24/25/30p DNG** or **2.3K–3.5K RDC6 SRAW**: Fast CFexpress Type A or a 10 Gbps USB-C SSD ([Method 19](../19-usb-ssd-recording/README.en.md)) provides generous margin.
> - **3.5K OG 50p DNG** or **4.6K / 5.8K / 7K RDC6 SRAW**: **CFexpress Type A** or an **exFAT 10 Gbps USB-C SSD** (with UASP 32-stream `uas.ko` + Route B zero-copy AIO / `UPIN 0x80200` async DNG) is strongly recommended.

---

## PC `.SRAW v3` → CinemaDNG Transcoder (`sraw_to_cdng.py`)

The standalone multi-core Python + NumPy transcoder [`native/cinemadng-raw-video/sraw_to_cdng.py`](../../native/cinemadng-raw-video/sraw_to_cdng.py) (Apache-2.0, requires only `Python 3.10+` and `numpy`) handles automatic FAT32 multi-part roll stitching (`C0001.SRAW` + `C0001_01.SRAW`...), recursive `SONY_RAW/CDNG*` batch discovery, companion `.WAV` copying, and Gyroflow `.gcsv` export:

```powershell
# Inspect parsed metadata for a clip or an entire SONY_RAW folder (no transcoding)
python native/cinemadng-raw-video/sraw_to_cdng.py X:\SONY_RAW\CDNG0002 --info

# Transcode to 16-bit uncompressed CinemaDNG (default --bits 16, copies WAV & .gcsv)
python native/cinemadng-raw-video/sraw_to_cdng.py X:\SONY_RAW\CDNG0002 -o D:\Exports\CDNG0002

# Batch-transcode an entire SONY_RAW folder to compact 12-bit packed CinemaDNG
python native/cinemadng-raw-video/sraw_to_cdng.py X:\SONY_RAW --bits 12 --workers 8 -o D:\Exports\RAW_Batch
```

- Key flags: `--bits {12,16}`, `--workers N`, `--gyro-source {auto,sidecar,inline}` (prefers valid `.gcsv`/`.GCV` sidecars and falls back to inline LMB gyro), `--active-offset X,Y` (even Bayer origin override), `--verify-hash` (`FRM3` FNV-1a64 payload check), `--no-wav`, and `--no-gyro`.
- Emits TIFF `Software` tag `"ILCE-7M4 SRAW-to-CDNG"`, calibrated dual-illuminant A7M4 `ColorMatrix1/2`, `ForwardMatrix1/2`, `AsShotNeutral = [1, 1, 1]` (matching BIONZ XR L1 pre-WB RAW), and exact SMPTE 12M DF / ST 12-2 TimeCodes matching live camera `.DNG` Tag 51043, `.SRAW` v3 headers, and companion `.WAV` BWF `bext` + `iXML 1.52` timecode chunks for sample-accurate DaVinci Resolve sync.

---

## Validation Scope & Boundaries

- **On-camera verified (Sony ILCE-7M4)**:
  - Uncompressed 12-bit CinemaDNG (`2.3K 16:9` 24–60p & `3.5K OG 3:2` locked PAL `50p` and 24/25/30p, `ENC_TYPE=16` B2R=ON clean Live View, DNG 1.4 color & per-frame EXIF/RTC/Lens metadata) and hardware `RDC6` `.SRAW v3` across all 6 resolutions (`2.3K` through `7K 3:2 OG`, including `3.5K OG 60p`);
  - Streamlined 2-mode `RAW Compression` menu (`Uncompressed (DNG)` / `RDC6 (SRAW)` with `0x0204E8FE` caution for 3.5K OG DNG 60p), `X:/SONY_RAW/CDNGxxxx/` root layout, and versionless `"ILCE-7M4 CDNG"` / `"ILCE-7M4 SRAW-to-CDNG"` Software tags;
  - USB-C SSD Route B zero-copy direct `/dev/sda` exFAT `O_DIRECT` AIO (`QD=28` 4-chunk FIFO sub-waves, `44 MiB` reserve unlocking 3-slot 7K OG / 5-slot 5.8K 50p), `UPIN 0x80200` async DNG (`48 MiB` reserve for 7–8 slots, `4 KiB` `USB_PIN_AIO_MIN_BYTES` eliminating post-`t=8s` RU-split drops, `0x0239c0` VPG `pgMode` preservation, `O(1)` `Fsys_Open 0x206` fast-create in fresh clip dirs), 16-super-row L2 work-stealing + `256 KiB` memcpy tiles, 2 MiB RU-aligned BWF `.WAV` (`MAP_POPULATE` pre-fault + 256 KiB 64-bit GPR staging) & 2000 Hz Gyroflow `.gcsv` (`1 MiB` / 16 s defer + 4 MiB USB double-half ring), UPM `UPM_TSK_MSS` / `k_psave_api` APO inhibit + power-off quiesce ordering, `sraw_to_cdng.py` transcoding, and `RemotePresenter 0x024506b8` Still HEIF coexistence.
- **Offline emulation & static regression**: Full 2× ASLR Unicorn suites (Stage 1B/1C, 19-case real-exFAT 10-point fsck suite, 65,536-value bit-exact NEON `stnp q,q` parity, and 0-LSE scan) pass.
- **Boundaries**:
  - Active in standard Movie mode only (disabled in S&Q and Timelapse).
  - Under `Uncompressed (DNG)`, `3.5K OG 3:2` supports `24/25/30/50p` only (NTSC `60p` requires `RDC6 (SRAW)`).
  - High-resolution / high-frame-rate RAW bitrates far exceed XAVC MP4—test your CFexpress Type A card or 10 Gbps USB-C SSD sustained write speed before critical shoots.
  - Bound to the verified ILCE-7M4 `6.02`-derived unified main layout.
