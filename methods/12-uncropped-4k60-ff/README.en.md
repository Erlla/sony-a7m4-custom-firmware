# Method 12: Uncropped Full-Frame 4K 60P / 50P (XAVC S & XAVC HS + Real Proxy)

[中文](README.md) · [Implementation & Full-Stack Details](IMPLEMENTATION.md) · [Native Source](../../native/uncropped-4k60-ff/README.md) · [Modification methods](../../README.en.md#2-modification-methods)

Stock Sony ILCE-7M4 (A7 IV) firmware forces an **APS-C / Super 35 (~1.5×) crop** in 4K 60P/50P. This method activates full-frame high-speed sensor readout mode **`0x5002` (`3504 × 2336` full-width 1:1 square pixels)** and scales it in real time via CP dual-core `SRC1` to `3840 × 2160`, adding two dedicated full-frame entries at the top of the Movie File Format menu (`MID 34`): **`XAVC S 4K 60/50P FF`** (H.264) and **`XAVC HS 4K 60/50P FF`** (H.265/HEVC), across both **NTSC 60P and PAL 50P**, with Active EIS FOV parity and **real 720p/1080p dual-stream Proxy recording**.

## Video Stream Pipeline (Main Stream + Real Proxy + Live View)

```mermaid
flowchart TD
    subgraph CTRL["Control Plane: Menu, Zero Crop-Flash & Transition Guards"]
        MENU["User selects MID 34 entry (incl. Photo-mode pre-select & Fn/C1-C2)
0x1606: XAVC S 4K 60/50P FF (H.264, XAVC S 4K icon)
0x1607: XAVC HS 4K 60/50P FF (H.265)"] --> AP["AP appFw.so (R358 / R359 + 6.20 slim main)
Direct S-FF <-> HS-FF & cross-mode bitrate preservation
lineage_recycle.c + MPR H21 retired-slot reclamation
Proxy lifecycle hooks (0x35D9220 / 0x364B1B4 / 0x364B298)"]
    end

    subgraph CP_PIPE["CP / ISP Pipeline (CPAPP-B.BIN, Unified 0x5002)"]
        SEN["1. Full-Frame 60/50fps Sensor Readout
Unified STBY & REC on 0x5002 (3504 x 2336, zero REC framing shift)
og_cp_ddx.c 2x2 Bayer phase-preserving bad-pixel correction"]
        --> SGC["2. SGC / STP / Active EIS Geometry
Locks full-width movie SGC 0x001113B4 (3504x2336)
Eliminates stock 0x00C01A48 2:1 LCD stretch
3520/3504 STP table + Active EIS UPM (5946x3344) FOV parity"]
        SGC --> L2["3. L2 Processing (TDL / DST / VFX)
R347 bypasses direct-link DCE false check
Native CP SRC2 1080p/720p proxy scaling (0x110B8C/0x113AEE)"]
        L2 --> SRC1["4. Dual-Core SRC1 Real-Time Scale (3504x1971 -> 3840x2160)
0xA329EE DMM hold protects in/out buffers
Splits two DMA outputs: IMYCO0 & IMYCO1"]
    end

    subgraph AV_PIPE["AVCAM Encode & Proxy Pipeline (av-cam.bin, LIRO RTOS)"]
        SRC1 -->|"Channel 0: IMYCO0 (full 3840x2160 10-bit 4:2:2)
DMM pool 0x488"| LIRO["5a. R344 LIRO RTOS Identity Table + Slow-Shutter Fix
av_identity_r344_slowshutter.c fixes 1/30s slot theft & DMM 0x2d9 leak"]
        LIRO --> ENC0["6a. Imola HW Video Encoder ch=0 (Main Stream)
Encodes XAVC S (H.264) or XAVC HS (H.265)
4K 60P / 50P across all 10 bitrate/chroma profiles"]

        SRC1 -->|"Channel 1: IMYCO1 (proportional 3824x2152 / pitch 3840x2160)
0x10E87C keeps exact 16:9 aspect, zero REC-start stretch"| VFY["5b. Live-View Display (VFY 4x Downscale)
AP forces red REC border via PRM[0x643]=0"]
        VFY --> LCD["LCD / EVF 16:9 Uncropped Live View"]

        SRC1 -->|"When Proxy ON (Native CP SRC2 / AVCAM SRC0)"| SRC0["5c. Native CP SRC2 + AVCAM FF Proxy Coordination
1080p / 720p real dual-stream proxy, CP RW pool clear of N1WO
Eliminates HEVC proxy freeze & buffer contention"]
        SRC0 --> ENC1["6b. Imola HW Video Encoder ch=1 (Real Proxy)
Simultaneously encodes 720p / 1080p Proxy stream
Zero contention with main 0x488 pool"]
    end

    subgraph MUX["Muxing & Storage (libInfraAvbbc.so -> libmpr.so)"]
        ENC0 --> MPR["7. libmpr.so (H17..H21 Validation & Reclaim)
4 gates allow all 10 AVC/HEVC 60P/50P profiles
Dual-stream EncOpen2 muxes main + proxy clips"]
        ENC1 --> MPR
        MPR --> SD["8. Written to SD Card: Full-Frame 4K 60/50P MP4 + Optional Proxy MP4"]
    end

    AP -.->|"Movie params & FF crop sync"| SGC
    AP -.->|"Dual-codec / NTSC-PAL PRMs"| MPR
```

## On-Camera Frame-Drop & Duplicate-Frame Test (2026-12-07)

To verify that the full-frame `0x5002` + dual-core `SRC1` pipeline produces genuine 59.94p capture with no container frame drops and no repeated frames, both codecs were recorded continuously for ~1 minute (`3,630` frames / `60.5605 s` at `60000/1001`, `1/500 s` shutter) on an ILCE-7M4 filming a **180 Hz monitor running the Blur Busters UFO test** (180 Hz / 90 Hz / 45 Hz tracks), followed by full-clip PTS audit and per-frame phase-correlation motion tracking:

| Metric | `XAVC S 4K 60P FF` (H.264 4:2:2 10-bit) | `XAVC HS 4K 60P FF` (H.265 4:2:2 10-bit) |
|---|---|---|
| Frames / Duration / Bitrate | `3,630` frames / `60.5605 s` / ~221.7 Mbps | `3,630` frames / `60.5605 s` / ~221.7 Mbps |
| Container PTS / Duration gaps | **0** (exact `1001/60000 s` cadence) | **0** (exact `1001/60000 s` cadence) |
| Duplicate frames (`dx ≈ 0`) | **0** (min frame-to-frame `MAD = 13.86`) | **0** (min frame-to-frame `MAD = 20.75`) |
| Full dropped frames (6-step jump) | **0** | **0** |
| 180 Hz track total steps / mean | `10,887` ÷ `3,629` intervals = **`3.000000` steps/frame** | `10,887` ÷ `3,629` intervals = **`3.000000` steps/frame** |

- **Verdict**: Total motion steps over all `3,629` inter-frame intervals are conserved exactly (`10,887 = 3,629 × 3`; rare zero-sum `(2, 4)` / `(1, 5)` pairs were confirmed via cross-track frame inspection as 180 Hz display-side VSync jitter). Both H.264 and H.265 full-frame 4K 60P deliver **100% true 59.94p independent exposures with 0 dropped frames and 0 duplicate frames**. (Tested at the higher-throughput NTSC 60P rate; PAL 50P recording and real proxy were verified on-camera separately without a dedicated 180 Hz track capture.)

## On-Camera Sharpness & Resolution Benchmark (2026-12-19: 13-Mode Quantitative Shootout, Creative Look ST)

Using the latest unified main firmware on ILCE-7M4 with an `FE 50mm F1.4 GM` locked on a tripod (RTMD confirmed identical aperture `0x8000 = 49151` and focus distance `0x8001 = 53732` across all 13 clips, with stable sensor fields from first to last frame), **10 custom modes and 3 stock modes** were benchmarked side by side in **Creative Look ST (`CaptureGammaEquation=rec709`, `CaptureColorPrimaries=rec709`)**:

- **Equal Physical FOV Normalization (`LW/FFW`)**: Actual FOV was calibrated from the same EAN-13 barcode's width fraction `bc_w_frac` (full-frame median reference = `0.10847`; barcode aspect ratio `0.5347–0.5385` consistent across all clips):
  - All 10 full-frame modes measure `bc_w_frac = 0.10840–0.10899` (`4KFF S/HS` = `0.10899`, `+0.5%`; the other 8 full-frame modes = `0.10840–0.10851`, `< 0.1%` variance).
  - `5.8K->4K HS` and `5.8K->HD` measure `0.13184` (**`1.215×` crop**, matching RTMD `e405 = 5760×3240`).
  - `Stock 4K 50P Crop` measures `0.16264` (**`1.499×` crop**, matching RTMD `e405 = 4672×2628`).
  - Alongside native `LW/PW`, all cross-format rankings, spatial frequency axes, fine-text PSD bands, and noise bandwidths are normalized to **`LW/FFW` (line widths per equivalent full-frame width)**: `LW/FFW = LW/PW × (bc_w_frac / 0.10847)`.

### 1. Clip Specs, Codecs & RTMD Sensor Modes

| Mode Label | Output | FPS | Codec / Depth | Avg Bitrate | RTMD Sensor `e405` | Readout `e40e` (µs) | `e425` | `e51b` Active Window | `bc_w_frac` | Equiv. Crop |
| :--- | :--- | ---: | :--- | ---: | :--- | ---: | ---: | :--- | ---: | ---: |
| **4KFF S** | 3840×2160 | 59.94p | H.264 4:2:2 10b | 358.29 Mbps | `7008×4672` | 11551 | 3692 | `6807×3829` | 0.10899 | 1.005× |
| **4KFF HS** | 3840×2160 | 59.94p | HEVC 4:2:2 10b | 358.29 Mbps | `7008×4672` | 11551 | 3692 | `6807×3829` | 0.10898 | 1.005× |
| **4K OG** | 3840×2560 | 23.98p | H.264 4:2:0 8b | 179.51 Mbps | `7008×3942` | 31758 | 3692 | `6807×3829` | 0.10847 | 1.000× |
| **5.7K OG** | 5760×3840 | 23.98p | H.264 4:2:0 8b | 179.51 Mbps | `7008×3942` | 31758 | 3692 | `6807×3829` | 0.10851 | 1.000× |
| **3.5KOG S** | 3456×2304 | 59.94p | H.264 4:2:2 10b | 358.29 Mbps | `7008×4672` | 11551 | 4383 | `6807×4538` | 0.10846 | 1.000× |
| **3.5KOG HS** | 3456×2304 | 59.94p | HEVC 4:2:2 10b | 358.29 Mbps | `7008×4672` | 11551 | 4383 | `6807×4538` | 0.10845 | 1.000× |
| **3.5KOG HD S** | 1920×1080 | 59.94p | H.264 4:2:2 10b | 215.42 Mbps | `7008×4672` | 11551 | 3692 | `6807×3829` | 0.10845 | 1.000× |
| **3.5KOG HD HS** | 1920×1080 | 59.94p | HEVC 4:2:2 10b | 215.42 Mbps | `7008×4672` | 11551 | 3692 | `6807×3829` | 0.10844 | 1.000× |
| **5.8K->4K HS** | 3840×2160 | 50p | HEVC 4:2:2 10b | 224.62 Mbps | `5760×3240` | 18898 | 3031 | `5457×3069` | 0.13184 | 1.215× |
| **5.8K->HD** | 1920×1080 | 50p | H.264 4:2:2 Intra | 187.18 Mbps | `5760×3240` | 18898 | 3031 | `5457×3069` | 0.13183 | 1.215× |
| **Stock 4K 50P Crop** | 3840×2160 | 50p | H.264 4:2:2 10b | 373.59 Mbps | `4672×2628` | 13012 | 2456 | `4397×2473` | 0.16264 | 1.499× |
| **Stock 4K 25P FF** | 3840×2160 | 25p | H.264 4:2:2 10b | 187.18 Mbps | `7008×3942` | 26727 | 3691 | `6804×3827` | 0.10840 | 0.999× |
| **Stock HD 50P** | 1920×1080 | 50p | H.264 4:2:2 10b | 187.18 Mbps | `7002×3942` | 8910 | 3689 | `6798×3824` | 0.10841 | 0.999× |

### 2. Equal-FOV Sharpness Ranking (`LW/FFW`, 5-Timestamp Median H/V-MTF50)

| Rank | Mode | Native H-MTF50 (LW/PW) | **H-MTF50 (LW/FFW)** | Native V-MTF50 (LW/PW) | **V-MTF50 (LW/FFW)\*** | vs Stock 4K 25P (H / V) | 1-mod CTF | Peak MTF H / V |
| ---: | :--- | ---: | ---: | ---: | ---: | :--- | ---: | :---: |
| 1 | **5.7K OG** | 2919 | **2920** | 2957 | **2959** | +34.9% / +50.9% | 0.964 | 1.00 / 1.00 |
| 2 | **4K OG** | 2499 | **2499** | 2372 | **2372** | +15.4% / +20.9% | 0.993 | 1.00 / 1.00 |
| 3 | **Stock 4K 50P Crop** | 1606 | **2408** | 1575 | **2361** | +11.2% / +20.4% | 0.935 | 1.00 / 1.00 |
| 4 | **5.8K->4K HS** | 1828 | **2221** | 1677 | **2038** | +2.6% / +4.0% | 0.965 | 1.00 / 1.00 |
| 5 | **Stock 4K 25P FF** | 2166 | **2165** | 1962 | **1961** | +0.0% / +0.0% | 0.977 | 1.00 / 1.00 |
| 6 | **4KFF S** | 2052 | **2062** | 1861 | **1870** | -4.7% / -4.6% | 1.066 | 1.00 / 1.00 |
| 7 | **4KFF HS** | 2041 | **2051** | 2051 | **2061** | -5.3% / +5.1% | 1.054 | 1.00 / 1.00 |
| 8 | **3.5KOG HS** | 2026 | **2026** | 1893 | **1893** | -6.4% / -3.5% | 1.024 | 1.00 / 1.00 |
| 9 | **3.5KOG S** | 2018 | **2018** | 1488 | **1487** | -6.8% / -24.1% | 1.026 | 1.00 / 1.00 |
| 10 | **3.5KOG HD S** | 1680 | **1680** | 1265 | **1265** | -22.4% / -35.5% | 1.177 | 1.27 / 1.00 |
| 11 | **3.5KOG HD HS** | 1668 | **1668** | 1308 | **1307** | -23.0% / -33.3% | 1.178 | 1.27 / 1.00 |
| 12 | **5.8K->HD** | 1317 | **1600** | 1268 | **1541** | -26.1% / -21.4% | 1.106 | 1.02 / 1.00 |
| 13 | **Stock HD 50P** | 1374 | **1373** | 1287 | **1286** | -36.6% / -34.4% | 0.894 | 1.37 / 1.00 |

> \*Note: H/V-MTF50 values are the median of 5 timestamps (`15% / 35% / 55% / 72% / 86%` clip duration) via ISO 12233 slanted-edge MTF. Because the horizontal top edge of the barcode is nearly parallel to the pixel grid, sub-pixel phase shifts can swing nominal V-MTF50 by ±25% (e.g., `3.5KOG S/HS` 1487 vs 1893 despite identical vertical fine-text PSD `-10.86 / -10.85 dB`); use the `Fine Text V 1500–1900 dB` band below as the authoritative vertical sharpness metric.

### 3. Fine-Text High-Frequency PSD, DataMatrix & Noise Bandwidth

| Mode | Text H 800–1500 (dB) | Text H 1500–1900 (dB) | Text H 2500–3400 (dB) | Text V 1500–1900 (dB) | DM Grad Mean/P95 | Noise -6dB BW H / V (LW/FFW) | Noise AC_H(1,2) | Temporal Noise std |
| :--- | ---: | ---: | ---: | ---: | :--- | :--- | :--- | ---: |
| **4KFF S** | -2.19 | -5.82 | -19.90 | -11.00 | 52.9 / 305.3 | 2006 / 1715 | 0.566 / 0.207 | 0.00309 |
| **4KFF HS** | -2.16 | -5.77 | -19.88 | -10.94 | 52.6 / 305.8 | 2118 / 1579 | 0.575 / 0.165 | 0.00324 |
| **4K OG** | -1.42 | -3.63 | -15.13 | -6.92 | 58.6 / 377.4 | 2540 / 2526 | 0.404 / 0.110 | 0.00382 |
| **5.7K OG** | -1.74 | -4.05 | -13.19 | -7.48 | 58.9 / 440.2 | 2557 / 2887 | 0.490 / 0.202 | 0.00390 |
| **3.5KOG S** | -1.98 | -5.69 | -19.07 | -10.86 | 50.4 / 284.5 | 1940 / 1800 | 0.538 / 0.198 | 0.00313 |
| **3.5KOG HS** | -2.00 | -5.72 | -19.13 | -10.85 | 51.3 / 291.2 | 1808 / 1614 | 0.570 / 0.211 | 0.00303 |
| **3.5KOG HD S** | -1.65 | -9.03 | — | -14.09 | 44.2 / 197.9 | 1684 / 1379 | 0.346 / -0.002 | 0.00299 |
| **3.5KOG HD HS** | -1.63 | -9.02 | — | -13.82 | 44.0 / 197.2 | 1520 / 1465 | 0.389 / 0.030 | 0.00286 |
| **5.8K->4K HS** | -1.48 | -4.84 | -16.36 | -7.36 | 57.5 / 398.8 | 3092 / 2930 | 0.487 / 0.064 | 0.00602 |
| **5.8K->HD** | -1.28 | -7.11 | -18.05 | -8.11 | 49.2 / 243.0 | 2334 / 2334 | 0.180 / -0.058 | 0.00452 |
| **Stock 4K 50P Crop** | -2.13 | -4.97 | -14.88 | -7.36 | 59.1 / 451.7 | 3898 / 3135 | 0.391 / 0.062 | 0.00490 |
| **Stock 4K 25P FF** | -1.68 | -4.52 | -17.80 | -7.97 | 56.7 / 365.2 | 2798 / 2715 | 0.350 / 0.015 | 0.00356 |
| **Stock HD 50P** | -5.74 | -19.05 | — | -17.04 | 40.3 / 180.1 | 1495 / 1372 | 0.364 / 0.059 | 0.00184 |

> Fine-text PSD is referenced to `0 dB` over physical `200–600 LW/FFW`; 1080p Nyquist sits around `1920 LW/FFW`, so `2500–3400` is marked `—`.

### 4. Key Takeaways

1. **Top tier (`2165–2920 LW/FFW`)**: **`5.7K OG` (`2920`) > `4K OG` (`2499`) > `Stock 4K 50P Crop` (`2408`, 1.50×) > `5.8K->4K HS` (`2221`, 1.22×) ≈ `Stock 4K 25P FF` (`2165`)**. `5.7K OG` leads both horizontally and vertically with zero overshoot (`1.00 / 1.00`); `5.8K->4K HS` beats Stock 4K 25P in equal-FOV sharpness (`+2.6% / +4.0%`) at 50p.
2. **`4KFF S / HS` restored to ~95% of Stock 4K 25P (`2062 / 2051 LW/FFW`)**: Following the `6.38` CP `k60_full_format_copy_1` zero-SP-delta fix, `4KFF S/HS` locks onto `0x5002` full-height readout (RTMD `7008×4672`, `11551 µs`, `e425=3692`, `e55f=0`—byte-identical to `3.5KOG HD`), jumping **+52%** over the regressed `7002×3942 / 8910 µs` path (~1350 LW/FFW), with zero overshoot (`1.00 / 1.00`) and markedly lower temporal noise (`0.00309 / 0.00324`) than cropped Stock 4K 50P (`0.00490`) or `5.8K->4K HS` (`0.00602`).
3. **`3.5KOG S / HS` (59.94p) closely matches `4KFF S / HS`**: `2018 / 2026 LW/FFW` (93–94% of Stock 4K 25P) with matching fine-text PSD (`-5.69 / -5.72 dB` H, `-10.86 / -10.85 dB` V) and full 3:2 vertical framing (`e51b = 6807×4538`).
4. **1080p group (`3.5KOG HD` > `5.8K->HD` >> `Stock HD 50P`)**: `3.5KOG HD S/HS` (`1680 / 1668 LW/FFW`) leads Stock HD 50P (`1373 LW/FFW`) by **+10 dB** in horizontal fine-text detail (`-9.03` vs `-19.05 dB`); `5.8K->HD` has the cleanest edge overshoot (`1.02`) and widest noise bandwidth (`2334 LW/FFW`); `Stock HD 50P` remains on `7002×3942 / 8910 µs / e55f=1` with heavy edge haloing (`1.37`) and aggressive detail smoothing.
5. **H.264 (`S`) vs HEVC (`HS`) parity**: Across all three matched 10-bit 4:2:2 pairs (`4KFF`, `3.5KOG`, `3.5KOG HD`), H-MTF50 differs by `≤ 0.7%` and fine-text H/V PSD differs by `≤ 0.05 dB`—codec choice has no discernible sharpness penalty at these bitrates (215–358 Mbps).

### 5. Quantitative Charts & 1:1 Nearest-Neighbor Crops

![13-Mode MTF, Fine-Text Horizontal PSD and Temporal Noise PSD Quad Chart](images/sharpness-mtf-psd.png)

![13-Mode Equal-FOV Sharpness and High-Frequency Ranking Bar Chart](images/sharpness-ranking.png)

![ROI 1 Tiny Ingredient Text Across All 13 Modes](images/sharpness-tiny-text.png)

![ROI 2 EAN-13 Barcode Vertical Lines Across All 13 Modes](images/sharpness-barcode.png)

![ROI 3 DataMatrix Code and Caption Text Across All 13 Modes](images/sharpness-datamatrix.png)

![ROI 4 Red Text and Horizontal Divider Across All 13 Modes](images/sharpness-red-text.png)

> **Methodology & Boundaries**: Results derive from offline analysis of recorded MP4 clips (not internal firmware registers); RTMD fields are observational evidence only. All 13 modes were shot in the same Rec.709 ST Look, tripod position, aperture, and focus. For 1080p clips, 1 barcode module is ~2.2–2.9 px (near Nyquist), so overshoot and CTF values are not strictly apples-to-apples with 4K; `LW/FFW` for cropped modes depends on barcode FOV calibration (`±0.2%`).

## Supported Bitrate Profiles & Validation Boundaries

All **10 profiles** across NTSC 60P and PAL 50P are supported (with custom bitrates preserved across mode switches):
- **XAVC S 4K 60/50P FF (H.264)**: `200M 4:2:2 10bit`, `150M 4:2:0 8bit`, **`140M 4:2:2 10bit`**, **`50M 4:2:2 10bit`**, **`50M 4:2:0 8bit`**.
- **XAVC HS 4K 60/50P FF (H.265/HEVC)**: `200M 4:2:2 10bit`, `150M 4:2:0 10bit`, `100M 4:2:2 10bit`, `75M 4:2:0 10bit`, `45M 4:2:0 10bit`.

**Validation status**:
- `R358 (6.93)` / `7.00` / `7.18–7.28`: on-camera verified for NTSC 60P & PAL 50P H.264/HEVC recording, direct `S-FF ↔ HS-FF` switching, Active EIS FOV parity, `MR1/2/3` recall, real S&Q guarding, and card-speed bypass.
- `6.03–6.09` (unified slim main): on-camera verified for expanded H.264 `140M / 50M` bitrates, **unified STBY/REC `0x5002` + proportional `3824×2152` `IMYCO1` preview (zero REC-start framing shift or horizontal stretch)**, native CP `SRC2` 1080p/720p proxy with zero HEVC freeze, **`1/30 s` slow-shutter DMM `0x2d9` leak fix (`av_identity_r344_slowshutter.c`) + `< 1/25 s` CP `r320_failed → r324_completed_failure` guard (`0x10E66C → 0x10FF40`, `6.03`)**, retired-slot reclamation (`lineage_recycle.c` + MPR `H21`, eliminating `0x5002 → 0x0b20` fallback after 16 transitions), `0x5002` DDX bad-pixel correction, Fn/C1-C2 & Photo-mode selection, `5638` `XAVC S 4K` list icon fix, and the lean AP runtime.
- `6.10` (offline emulation verified; pending final on-camera confirmation): fixed `proxy_routes_idle()` so turning Proxy OFF outside Live Movie is no longer blocked during `rebuilding == 1`, and guarded `og_cp_select_sgc` on `R356_FF_FLAG_ADDR != 0`.
- `6.38` / `6.39` (**verified via both Unicorn emulation and on-camera testing**): fixed a CP stack-shift regression introduced when combining 5.8K PAL 50p where `k60_full_format_copy_1` (`0x007d50fa → 0x00ba5bff → 0x00112e38`) pushed `16 B` onto `SP`, shifting `0x00112e96: ldr r2, [sp, #0x108]` off caller `frame_id` (`[SP_4484bc + 0xB0]`) and causing 4K FF N1WO binding to fail (`GetInfo.cpp:1891` + fallback to `0x0b20`). Replaced the stack push with a zero-SP-delta wrapper backed by auto-zeroed CP BSS slot `0x015667E0` (serialized under mutex `0x1e` and compile-time guarded by `dcal_cp.c` `_Static_assert`). Confirmed on ILCE-7M4 on both `6.38` (`4K FF → 3.5K OG → 4K FF`) and `6.39` (with Auto Review CL fix & Method 20 Waveform V2 / Level Overlay) via live RAM `ulogio`: sensor locked at `0x5002` (`3504×2336`), STP input `3504×2304`, zero `0x5002 → 0x0b20` degradation, zero runtime `GetInfo.cpp:1891`, and `HFOV(4K FF / 3.5K OG) = 1.0000` (`r = 0.99027`).

---

## Log Monitor Split & Cross-Mode Safeguards

- **Log Shooting S-Log3 vs `Display LUT` split**: In `XAVC S 4K FF` / `XAVC HS 4K FF` with Log Shooting and `Display LUT` On, `k60_4kff_apply_4slot` keeps Main Rec (`IMYCO0 / SRC1`, `3840×2160`) clean S-Log3 while routing LCD/EVF/HDMI monitoring (`IMYCO1`) through LUT-applied `SRC2` (or `SRC3` when 720p proxy uses `SRC2`) (on-camera verified).
- **Streamlined labels & cross-mode `0x5002` lock**: Menu labels display **`XAVC S 4K FF`** and **`XAVC HS 4K FF`** across all 34 `_f` UXC banks; CP `k60_stream_select` uses a zero-SP-delta tail-call to stock `0x0042feb5` on non-5.8K paths so R356 Gate 8 (`0x00112a8e`) keeps `4K FF` locked on `0x5002` even after shooting 5.8K PAL 50p, and `4K FF → 4K OG` preserves `VDF 0x014b` 3:2 refresh on menu exit (on-camera verified).
- **Still-dial Photo Direct REC `4K FF` (`0x5002`, [`direct_rec_4kff_ap.c`](../../native/uncropped-4k60-ff/src/ap/direct_rec_4kff_ap.c))**: Pressing the movie REC button directly from Still mode (when `XAVC S/HS 4K FF` is pre-selected, outside MR slots and manual APS-C) stages a 64-bit atomic LL/SC state machine that unblocks `ue_check_file7`'s `0x0A` pre-rec standby mask (preserving all card-write and per-value checks), commits full-frame `0x5002` before recording starts, and cleanly disarms on return to Still live view without interfering with normal Movie-dial transitions.
- **S&Q 60p/50p support ([`sq_custom_ap.c`](../../native/open-gate/src/ap/sq_custom_ap.c))**: Enables full-frame **`XAVC S 4K FF`** and **`XAVC HS 4K FF`** at `60/50 fps` capture in True S&Q (cleanly suspending without losing `4K FF` intent in Timelapse or lower S&Q capture rates), backed by independent S&Q 9-slot FPS/bitrate persistence.
