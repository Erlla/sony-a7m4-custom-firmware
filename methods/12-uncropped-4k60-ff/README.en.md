# Method 12: Uncropped Full-Frame 4K 60P / 50P (XAVC S & XAVC HS + Real Proxy)

[中文](README.md) · [Implementation & Full-Stack Details](IMPLEMENTATION.md) · [Native Source](../../native/uncropped-4k60-ff/README.md) · [Modification methods](../../README.en.md#2-modification-methods)

Stock Sony ILCE-7M4 (A7 IV) firmware forces an **APS-C / Super 35 (~1.5×) crop** in 4K 60P/50P. This method activates full-frame high-speed sensor readout mode **`0x5002` (`3504 × 2336` full-width 1:1 square pixels)** and scales it in real time via CP dual-core `SRC1` to `3840 × 2160`, adding two dedicated full-frame entries at the top of the Movie File Format menu (`MID 34`): **`XAVC S 4K 60/50P FF`** (H.264) and **`XAVC HS 4K 60/50P FF`** (H.265/HEVC), across both **NTSC 60P and PAL 50P**, with Active EIS FOV parity and **real 720p/1080p dual-stream Proxy recording**.

## Video Stream Pipeline (Main Stream + Real Proxy + Live View)

```mermaid
flowchart TD
    subgraph CTRL["Control Plane: Menu, Zero Crop-Flash & Transition Guards"]
        MENU["User selects MID 34 entry
0x1606: XAVC S 4K 60/50P FF (H.264)
0x1607: XAVC HS 4K 60/50P FF (H.265)"] --> AP["AP appFw.so (R358 / R359)
Direct S-FF <-> HS-FF & OG <-> FF switching
Preemptive CMD 0x40A2/0x40A3 (FF) on Playback exit / MR switch
Lock-free R359 frame-rate race & REC guard
Transparent Proxy pass-through (PRM 0x5A7)"]
    end

    subgraph CP_PIPE["CP / ISP Pipeline (CPAPP-B.BIN, Drive Mode 0x5002)"]
        SEN["1. Full-Frame 60/50fps Sensor Readout
Drive mode 0x5002: 3504 x 2336 (uncropped full-frame)
STBY uses 0x0B20 (2160x1214), REC switches to 0x5002"]
        --> SGC["2. SGC / STP / Active EIS Geometry
is_ff_movie_cp locks full-width movie SGC 0x001113B4 (3504x2336)
Eliminates stock 0x00C01A48 (1754x2336) 2:1 LCD stretch
3520/3504 STP table + Active EIS UPM (5946x3344) FOV parity"]
        SGC --> L2["3. L2 Processing (TDL / DST / VFX)
R347 bypasses direct-link DCE false check
R350/R351 aborts unwritten 0x5002->0x0B20 frames ([img+0x11F6]=1)
Eliminates 167 ms stale-frame jump on REC stop"]
        L2 --> SRC1["4. Dual-Core SRC1 Real-Time Scale (3504x1971 -> 3840x2160)
0xA329EE DMM hold protects in/out buffers
Splits two DMA outputs: IMYCO0 & IMYCO1"]
    end

    subgraph AV_PIPE["AVCAM Encode & Proxy Pipeline (av-cam.bin, LIRO RTOS)"]
        SRC1 -->|"Channel 0: IMYCO0 (full 3840x2160 10-bit 4:2:2)
DMM pool 0x488"| LIRO["5a. R344 LIRO RTOS Frame Identity Table
Wrapped with native sns_ctx / loc_cpu / unl_cpu
Prevents IMLENCSTAT/VDT preemption deadlock on TSKVIDENC"]
        LIRO --> ENC0["6a. Imola HW Video Encoder ch=0 (Main Stream)
Encodes XAVC S (H.264) or XAVC HS (H.265)
4K 60P / 50P across all 7 bitrate/chroma profiles"]

        SRC1 -->|"Channel 1: IMYCO1 (pitch 3840x2160 / disp_w 3824x2160)
R350 16-px right margin prevents VFY edge bright line"| VFY["5b. Live-View Display (VFY 4x Downscale)
AP forces red REC border via PRM[0x643]=0"]
        VFY --> LCD["LCD / EVF 16:9 Uncropped Live View"]

        SRC1 -->|"When Proxy ON (IMYCO1 3824x2160)"| SRC0["5c. AVCAM VDT + FF Proxy SRC0 (4 Pure-Branch Hooks)
0x1DE350 allows 3824x2160 -> 720p/1080p @ <=60fps
0x1C66A0 computes exact 1280x720 / 1920x1080 using w=3840
0x1C69CC / 0x1C75FC allocate dedicated pool 0x487 (3.31 MB x 8)"]
        SRC0 --> ENC1["6b. Imola HW Video Encoder ch=1 (Real Proxy)
Simultaneously encodes 720p / 1080p Proxy stream
Zero contention with main 0x488 pool"]
    end

    subgraph MUX["Muxing & Storage (libInfraAvbbc.so -> libmpr.so)"]
        ENC0 --> MPR["7. libmpr.so (R357 Dual-Codec Validation)
4 gates allow all 7 AVC/HEVC 60P/50P profiles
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

## On-Camera Sharpness & Image-Quality Benchmark (2026-12-10: 4KFF vs 3.5K OG vs 3.5K HD)

Using the latest unified main firmware on ILCE-7M4 with an `FE 50mm F1.4 GM` locked on a tripod (`ISO 160`, `1/128 s`, Rec.709, all `59.94p 10-bit 4:2:2 H.264`), three full-frame `0x5002` formats were benchmarked side by side:
- **`4KFF H264`** (`3840×2160` 16:9, 200.6 Mbps)
- **`3.5K OG H264`** (`3456×2304` 3:2, 200.6 Mbps)
- **`3.5K HD H264`** (`1920×1080` 16:9, 46.8 Mbps)

Per-frame Sony RTMD metadata confirms all three clips run identically on **`0x5002` (`3504×2336` 2×2 binning, `11.551 ms` readout, `0xe405 = 7008×4672`)** with identical 1.00× full-frame horizontal FOV. Metrics below are measured on 24-frame static averages in Rec.709 linear light using unified physical scene coordinates (**LW/PW = line widths per picture width**):

| Quantitative Metric | `4KFF H264`<br>(`3840×2160`) | `3.5K OG H264`<br>(`3456×2304`) | `3.5K HD H264`<br>(`1920×1080`) | Takeaway |
|---|---:|---:|---:|---|
| **Horizontal MTF50 (LW/PW · 16:9 LW/PH)** | **2470.3** (`1389.6`) | **2435.8** (`1370.1`) | 1869.0 (`1051.3`) | 4KFF & 3.5K OG virtually tied (+1.4%) |
| **Vertical MTF50 (LW/PW · Nyquist MTF)** | **1875.3** (`0.241`) | **1884.8** (`0.362`) | 1467.1 (`0.320`) | Matching V-MTF50; 4KFF has lower vertical aliasing |
| **H / V Edge Overshoot (%)** | 6.18% / **1.61%** | **5.15%** / 5.99% | 12.52% / 3.60% | 4KFF cleanest vertically; HD has strong H-sharpening |
| **H 10%–90% Rise Width (‰PW)** | **0.403‰** | 0.413‰ | 0.557‰ | Steeper physical edge transitions on 4KFF & 3.5K OG |
| **Fine Text / Footnote Gradient RMS** | **710.2** / **842.3** | 692.0 / 819.5 | 541.6 / 601.1 | 4KFF edges ahead by ~2.7%, far above 1080p |
| **`>1080p` High-Freq Energy (×1e-4)** | 20.06 *(83%)* | **24.16** *(100%)* | 3.63 *(15%)* | **3.5K OG retains +20.4% more >1080p micro-detail** |
| **Flat Temporal Noise: BG / White (×1e-3)** | 1.776 / 2.090 | 1.421 / 1.623 | **1.191** / **1.446** | 3.5K HD cleanest; 3.5K OG ~20% cleaner than 4KFF |
| **Temporal Noise -6 dB BW H / V (LW/PW)** | **2679 / 1840** | **2705 / 1861** | 1920 / 1585 | Confirms identical `0x5002` sensor bandwidth |

- **Key Takeaways**:
  1. **`4KFF` and `3.5K OG` share the top resolution tier** with nearly identical H/V MTF50 (`2470/1875` vs `2436/1885 LW/PW`) and matching temporal noise bandwidth.
  2. **ISP scaling trade-off**: `4KFF` (`~1.11×` upscale to standard 16:9 4K) yields slightly higher text gradient RMS (+2.6%) and lower vertical overshoot (`1.61%`) / aliasing; `3.5K OG` (near `1:1` native mapping) preserves **+20.4%** more `>1080p` fine detail, gentler horizontal overshoot (`5.15%`), and **~20% lower** flat-field temporal noise plus 3:2 framing headroom.
  3. **`3.5K HD`** leverages true 3.3× area oversampling for the lowest temporal noise (`1.191×1e-3`, 53.9 dB SNR) and pushes horizontal MTF50 to `0.487 cy/px` (97% of 1080p Nyquist via `12.52%` edge sharpening), though constrained by the 1080p pixel ceiling.

![Horizontal/Vertical MTF and ESF Overshoot Comparison](images/sharpness-mtf-esf.png)

![2D Spatial PSD, >1080p Detail Energy, Temporal Noise Bandwidth and Autocorrelation](images/sharpness-psd-noise.png)

![Sharpness Metrics Dashboard, Overshoot and Flat-Field Noise](images/sharpness-dashboard.png)

![Nearest-Neighbor Physical-Scale Detail Crops Comparison](images/sharpness-detail-crops.png)

## Supported Bitrate Profiles & Validation Boundaries

All 7 profiles across NTSC 60P and PAL 50P are supported:
- **XAVC S 4K 60/50P FF (H.264)**: `200M 4:2:2 10bit`, `150M 4:2:0 8bit`.
- **XAVC HS 4K 60/50P FF (H.265/HEVC)**: `200M 4:2:2 10bit`, `150M 4:2:0 10bit`, `100M 4:2:2 10bit`, `75M 4:2:0 10bit`, `45M 4:2:0 10bit`.

**Validation status**:
- `R358 (6.93)` passed on-camera verification for NTSC 60P & PAL 50P H.264/HEVC recording, direct `S-FF ↔ HS-FF` switching, Active EIS FOV parity, zero crop-flash on Playback exit/MR switch, and clean LCD edges.
- `7.00` passed on-camera confirmation for real 720p/1080p Proxy recording in both PAL 50P and NTSC 60P full-frame modes.
- `7.18–7.28` (unified main) passed on-camera verification for independent Movie `MR1/2/3` slot save & active recall, NTSC/PAL 60p/50p FPS lock, authoritative `exposure_mode` S&Q/Timelapse guarding (greying out `5638`/`5639` in S&Q/Timelapse), and compatibility with [Method 14: Media Speed-Check Bypass](../14-bypass-media-speed-check/README.en.md) and [Method 15: 3.5K Oversampled 1080P](../15-oversampled-35k-1080p/README.en.md).
- `7.29 / 6.01` (fixing post-USB/playback menu graying under `system_mode == 4` and disabling APS-C / Super 35mm `PRM 0x5aa` across all 8 custom movie formats with bidirectional manual APS-C=On exclusion while keeping stock movie, stills, and S&Q/Timelapse unrestricted) passed dual-ASLR offline verification and awaits final on-camera re-test.
