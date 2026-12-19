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

## On-Camera Sharpness & Image-Quality Benchmark (2026-12-11: 8-Format Custom vs Stock Shootout)

Using the latest unified main firmware on ILCE-7M4 with an `FE 50mm F1.4 GM` locked on a tripod (byte-identical aperture `0x8000=d05f`, focus `0x8001=d1ad`, `ISO 250`, `1/128 s`, Rec.709, all 8 clips in **10-bit 4:2:2 H.264**, tripod drift `< 0.10 px`), 5 custom modes and 3 stock modes were benchmarked side by side:

| Format | Container / Bitrate | RTMD Readout (`0xe40e`) | Underlying Sensor Readout | Horizontal FOV |
|---|---|---:|---|---:|
| **`4KFF (3.5K Upscale)`** | `3840×2160` 59.94p · 200.7M | `11.551 ms` | `0x5002` Full-Frame 3.5K 2×2 Binning | 1.00× Full-Frame |
| **`4KOG`** | `3840×2560` 23.98p · 97.6M | `31.758 ms` | Full-Frame 7K 3:2 Full Readout | 1.00× Full-Frame |
| **`5.7KOG`** | `5760×3840` 23.98p · 298.1M | `31.758 ms` | Full-Frame 7K 3:2 Full Readout | 1.00× Full-Frame |
| **`3.5KOG`** | `3456×2304` 23.98p · 97.1M | `12.168 ms` | Full-Frame 3.5K 3:2 2×2 Binning | 1.00× Full-Frame |
| **`3.5K→HD`** | `1920×1080` 59.94p · 46.7M | `11.551 ms` | `0x5002` Full-Frame 3.5K → 1080p Oversampled | 1.00× Full-Frame |
| **`Stock 4K24P (7K)`** | `3840×2160` 23.98p · 96.9M | `26.797 ms` | Stock Full-Frame 7K 16:9 Full Readout | 1.00× Full-Frame |
| **`Stock 4K60P (Crop)`** | `3840×2160` 59.94p · 201.5M | `12.996 ms` | Stock APS-C 4.6K (`4672×2628`) Crop | **1.50× APS-C** |
| **`Stock HD 60P`** | `1920×1080` 59.94p · 46.8M | `8.910 ms` | Stock `0x0b20` 2.3K (`2334×1314`) Skip/Bin | 1.00× Full-Frame |

Metrics below are measured on **16-frame static averages in Rec.709 linear light** using unified physical coordinates (**LW/PW = line widths per picture width**). For **`Stock 4K60P (1.50× Crop)`**, MTF50, rise width, and temporal noise bandwidth are evaluated in its **recorded frame width (`W=3840`)** to fairly measure intrinsic 4K sharpness, while text gradient RMS and `>1080p` energy report **same-subject physical coordinates (`FF-PW`)** alongside frame-scaled reference values in parentheses:

| Quantitative Metric | `4KFF`<br>(`3840×2160` 60p) | `4KOG`<br>(`3840×2560` 24p) | `5.7KOG`<br>(`5760×3840` 24p) | `3.5KOG`<br>(`3456×2304` 24p) | `3.5K→HD`<br>(`1920×1080` 60p) | `Stock 4K24P`<br>(`3840×2160` 24p) | `Stock 4K60P Crop`<br>(`3840×2160` 60p, 1.5×) | `Stock HD 60P`<br>(`1920×1080` 60p) | Takeaway |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| **H MTF50 (LW/PW · 16:9 LW/PH)** | 2552.6 (`1435.8`) | **3198.5** (`1799.2`) | **3529.0** (`1985.0`) | 2440.6 (`1372.9`) | 1754.0 (`986.6`) | **3188.5** (`1793.6`) | 2749.7 (`1546.7`) | 1554.7 (`874.5`) | 5.7KOG #1; 4KOG ≈ Stock 4K24P; 4KFF reaches 93% of cropped 4K60P; 3.5K→HD beats Stock HD by `+12.8%` |
| **V MTF50 (LW/PW · Nyquist MTF)** | 2149.8 (`0.139`) | 2554.0 (`0.155`) | **3132.7** (`0.135`) | 2701.4\* (`0.374`) | 1484.3 (`0.293`) | 2575.3 (`0.242`) | 2605.1 (`0.227`) | 1501.5 (`0.334`) | 5.7KOG #1 & lowest aliasing; 4KFF clean (`0.139`); 3.5KOG nominal V-MTF50 boosted by vertical aliasing (`0.374`)\* |
| **H / V Edge Overshoot (%)** | 5.46% / **1.77%** | 7.04% / 5.69% | **1.39%** / 1.28% | 4.39% / 7.45% | 8.65% / 6.63% | 7.44% / **0.61%** | **2.50%** / 2.12% | 10.56% / 5.55% | 5.7KOG & Stock 4K60P most natural; Stock 4K24P cleanest vertically; Stock HD strongest H-haloing (`10.56%`) |
| **H 10%–90% Rise Width (‰PW)** | 0.401‰ | **0.318‰** | **0.308‰** | 0.415‰ | 0.576‰ | **0.321‰** | 0.405‰ | 0.646‰ | Steepest on 5.7KOG/4KOG/Stock 4K24P; 4KFF matches cropped 4K60P; 3.5K→HD clearly steeper than Stock HD |
| **Fine Text / Footnote Grad RMS** | 706.9 / 857.3 | 790.6 / 966.1 | **843.6 / 1056.9** | 682.0 / 823.5 | 538.8 / 608.4 | 769.1 / 951.1 | **867.8 / 1103.9** *(frame 578.8/736.2)* | 491.0 / 555.5 | Full-frame: 5.7KOG > 4KOG > Stock 4K24P > 4KFF > 3.5KOG > 3.5K→HD > Stock HD; Crop 4K60P gains 1.5× reach |
| **`>1080p` High-Freq Energy (×1e-4)** | 22.04 *(51%)* | **43.38** *(100%)* | **43.38** *(>4K: 4.49)* | 24.29 *(56%)* | 4.07 *(9%)* | 41.52 *(96%)* | **58.92** *(1.5× crop; frame 19.83)* | 1.83 *(4%)* | 7K oversampled modes lead FF; 3.5KOG keeps `+10.2%` more than 4KFF; 3.5K→HD has `2.22×` Stock HD |
| **Flat Temporal Noise: BG / White (×1e-3)** | 1.891 / 2.130 | 2.603 / 2.877 | 3.259 / 3.642 | 1.809 / 2.071 | 1.542 / 1.711 | 2.586 / 2.903 | 3.744 / 4.185 ⚠️ | **1.215 / 1.393** | HD modes cleanest; 4KFF/3.5KOG ~28% cleaner than 7K 4K and **~50% cleaner** than cropped Stock 4K60P |
| **Temporal Noise -6 dB BW H / V (LW/PW)** | 2751 / 2013 | 3191 / 2893 | **4194 / 3614** | 2890 / 1935 | 1920 / 1720 | 3262 / 3009 | 3051 / 2484 | 1758 / 1479 | Clearly separates readout tiers: 5.7K (4.2K) > 7K 4K (3.2K) ≈ 4.6K crop (3.1K) > 3.5K (2.8K) > 1080p |

*\*Note: `3.5KOG`'s nominal V-MTF50 (`2701.4`) is lifted by vertical Nyquist aliasing (`0.374`) and vertical sharpening overshoot (`7.45%`); its true vertical temporal-noise bandwidth (`1935 LW/PW`) and vertical text gradient (`405.1`) remain slightly below `4KFF` (`2013 LW/PW` / `412.5`).*

- **Key Takeaways**:
  1. **Overall per-frame resolution ranking (`LW/PW`)**: **`5.7KOG` > `4KOG` ≈ `Stock 4K24P` > `Stock 4K60P (Crop)` > `4KFF` ≳ `3.5KOG` >> `3.5K→HD` > `Stock HD 60P`**.
  2. **`4KOG` matches `Stock 4K24P`**: Both derive from full-frame 7K readout with virtually identical H/V MTF50 (`3198.5` vs `3188.5`), rise width, and temporal noise; `4KOG` adds 3:2 Open Gate framing and `+2.8%–4.5%` fine-text energy while `Stock 4K24P` has the lowest vertical overshoot (`0.61%`) and 16% faster rolling-shutter readout.
  3. **`4KFF (60p)` vs `Stock 4K60P (1.5× APS-C Crop)`**: Stock cropped 4K60P has `+7.7%` higher H-MTF50 (`2749.7` vs `2552.6`) and `+21.2%` higher V-MTF50 per frame width, at the cost of losing 55% of sensor area and suffering **nearly 2× higher temporal noise** (`3.744` vs `1.891 ×1e-3`). `4KFF` keeps 1.00× full-frame FOV, achieves **92.8%** of Stock 4K60P's horizontal sharpness with matching rise width, and cuts noise in half.
  4. **`3.5K→HD` decisively outperforms `Stock HD 60P`**: Running on `0x5002` 3.5K oversampling (`11.551 ms`) vs stock `0x0b20` (`8.910 ms`), `3.5K→HD` leads by **`+12.8%` H-MTF50**, **`~9.6%` text/footnote gradient**, **`2.22×` `>1080p` residual energy**, and gentler horizontal edge overshoot (`8.65%` vs `10.56%`).

![8-Format Horizontal/Vertical MTF, Small-Text 2D PSD and MTF50 Comparison](images/sharpness-mtf-psd.png)

![8-Format ESF Overshoot, Physical Rise Width, Flat Temporal Noise and -6 dB Bandwidth](images/sharpness-noise-esf.png)

![Nearest-Neighbor Tiny Ingredient Text Comparison Across All 8 Formats](images/sharpness-tiny-text.png)

![Nearest-Neighbor Ultra-Fine Footnote Text Comparison Across All 8 Formats](images/sharpness-footnote.png)

![Nearest-Neighbor EAN-13 Barcode Resolution, Overshoot and Moire Comparison](images/sharpness-barcode.png)

## Supported Bitrate Profiles & Validation Boundaries

All **10 profiles** across NTSC 60P and PAL 50P are supported (with custom bitrates preserved across mode switches):
- **XAVC S 4K 60/50P FF (H.264)**: `200M 4:2:2 10bit`, `150M 4:2:0 8bit`, **`140M 4:2:2 10bit`**, **`50M 4:2:2 10bit`**, **`50M 4:2:0 8bit`**.
- **XAVC HS 4K 60/50P FF (H.265/HEVC)**: `200M 4:2:2 10bit`, `150M 4:2:0 10bit`, `100M 4:2:2 10bit`, `75M 4:2:0 10bit`, `45M 4:2:0 10bit`.

**Validation status**:
- `R358 (6.93)` / `7.00` / `7.18–7.28`: on-camera verified for NTSC 60P & PAL 50P H.264/HEVC recording, direct `S-FF ↔ HS-FF` switching, Active EIS FOV parity, `MR1/2/3` recall, real S&Q guarding, and card-speed bypass.
- `6.03–6.09` (unified slim main): on-camera verified for expanded H.264 `140M / 50M` bitrates, **unified STBY/REC `0x5002` + proportional `3824×2152` `IMYCO1` preview (zero REC-start framing shift or horizontal stretch)**, native CP `SRC2` 1080p/720p proxy with zero HEVC freeze, **`1/30 s` slow-shutter DMM `0x2d9` leak fix (`av_identity_r344_slowshutter.c`) + `< 1/25 s` CP `r320_failed → r324_completed_failure` guard (`0x10E66C → 0x10FF40`, `6.03`)**, retired-slot reclamation (`lineage_recycle.c` + MPR `H21`, eliminating `0x5002 → 0x0b20` fallback after 16 transitions), `0x5002` DDX bad-pixel correction, Fn/C1-C2 & Photo-mode selection, `5638` `XAVC S 4K` list icon fix, and the lean AP runtime.
- `6.10` (offline emulation verified; pending final on-camera confirmation): fixed `proxy_routes_idle()` so turning Proxy OFF outside Live Movie is no longer blocked during `rebuilding == 1`, and guarded `og_cp_select_sgc` on `R356_FF_FLAG_ADDR != 0`.
- `6.38` (**verified via both Unicorn emulation and on-camera testing**): fixed a CP stack-shift regression introduced when combining 5.8K PAL 50p where `k60_full_format_copy_1` (`0x007d50fa → 0x00ba5bff → 0x00112e38`) pushed `16 B` onto `SP`, shifting `0x00112e96: ldr r2, [sp, #0x108]` off caller `frame_id` (`[SP_4484bc + 0xB0]`) and causing 4K FF N1WO binding to fail (`GetInfo.cpp:1891` + fallback to `0x0b20`). Replaced the stack push with a zero-SP-delta wrapper backed by auto-zeroed CP BSS slot `0x015667E0` (serialized under mutex `0x1e` and compile-time guarded by `dcal_cp.c` `_Static_assert`). Confirmed on ILCE-7M4 with fixed-tripod `4K FF → 3.5K OG → 4K FF` recordings and live `ulogio`: sensor locked at `0x5002` (`3504×2336`), STP input `3504×2304`, zero runtime `GetInfo.cpp:1891`, and `HFOV(4K FF / 3.5K OG) = 1.0000` (`r = 0.99027`).
