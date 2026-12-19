# Method 17: 5.8K Oversampled PAL 50p Video (`0x0882` SplitEE: `XAVC HS 5.8K->4K` & `XAVC S-I 5.8K->HD`)

[中文](README.md) · [Four-core unified implementation](../11-open-gate/IMPLEMENTATION.md) · [Native source](../../native/open-gate/README.md) · [Back to methods](../../README.en.md#2-modification-methods)

> **Upstream attribution**: The sensor `0x0882` private catalog extension and SplitEE dual-EE CP pipeline are ported from [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) (Apache-2.0) and adapted for unified A7 IV main firmware integration, menu exclusions, and stability fixes.

Stock Sony ILCE-7M4 (A7 IV) firmware restricts 50p video to either a **1.5× APS-C cropped 4.6K→4K** readout or lower-resolution full-frame line-skipped 1080p, while [Method 12 (Uncropped 4K 60/50p FF)](../12-uncropped-4k60-ff/README.en.md) trades readout width for 1.00× full-frame via `0x5002` (`3504×2336` 2×2 binning). This method activates sensor mode **`0x0882` (`5760 × 3240` 16:9, ~1.22× mild crop)** with a **SplitEE dual-EE CP pipeline** to deliver true **5.8K-oversampled** 4K (H.265) and 1080p (All-Intra H.264) in **PAL 50p**:

| Menu entry (`MID 34`, 23 rows) | Alias / UXC ID | Output (16:9) | Sensor readout & pipeline | System & frame rate | Codec, proxy & playback |
|---|---|---|---|---|---|
| `XAVC HS 5.8K->4K` | `5650` / `0x0204E89C` | `3840 × 2160` | `0x0882` (`5760×3240`) SplitEE 5.8K oversampling | **PAL `50p` only** (locks `PRM 0x52F`) | XAVC HS (H.265 10-bit); **Proxy supported** & native playback |
| `XAVC S-I 5.8K->HD` | `5651` / `0x0204E89D` | `1920 × 1080` | `0x0882` (`5760×3240`) SplitEE 5.8K oversampling | **PAL `50p` only** (locks `PRM 0x533`) | XAVC S-I (H.264 All-Intra 10-bit 4:2:2); **Proxy supported** & native playback |

---

## Control & Video Pipeline Overview

This method shares the **CP Extension loader (`.boot_entry @ 0x001086D4` → `.stream @ 0x02AF8000` RX, W^X)** with [Method 16 (Native 17³ 3D-LUT)](../16-native-3d-lut/README.en.md) and enforces strict `mode == 0x0882` isolation so OpenGate (`0x0880`/`0x08C0`), `0x5002` modes (4K FF / 3.5K OG / 3.5K HD), and all stock video/still paths remain 100% untouched:

```mermaid
flowchart TD
    subgraph CTRL["AP Control Plane (appFw.so)"]
        U["MID 34 (23 rows):
5650: XAVC HS 5.8K->4K
5651: XAVC S-I 5.8K->HD
Photo pre-selection & MR1/2/3"] --> GATE["System & Exclusion Gates
PAL only; NTSC grayed out with dedicated caution 0x0204E89E
Locks PAL 50p (PRM 0x52F / 0x533)
APS-C/S35 disabled; Proxy allowed; S&Q/Timelapse blocked"]
        GATE -->|"Active Movie dial only (og_58k_wire_active)"| WIRE["4 AP Wire Hooks (0x359F2CC / 0x35F8DF8 / 0x35E5474 / 0x35F2DE0)
Injects CMD 0x4000 tags 0xA9 (HS 4K) / 0xAA (S-I HD)
Keeps CP OGCP & libmpr.so in stock mode 0"]
    end

    subgraph CP_PIPE["CP Extension Pipeline (CPAPP-B.BIN @ 0x02AF8000 RX)"]
        CAT["1. Sensor Catalog Extension (hs58k_catalog.c / hs58k_hooks.S)
Private Row 30 (0x0882, 5760x3240 PAL 50p) + ZAF SGC
10 frontend hooks + 0xC98314 stage_bytes (stock rows 0..29 untouched)"]
        --> SPLIT["2. SplitEE Dual-EE + 1:1 DDX (hs58k_splitee.c / hs58k_pipeline.c)
32 pipeline hooks (4 cleanly chained with OG/DDX sites)
og_hot_memid -> 0x431890 yields exact 3840x2160 / 1920x1080
1:1 SplitEE DDX bad-pixel correction chained with og_cp_ddx.c"]
    end

    subgraph ENC["Stock Encoding, Muxing & Playback"]
        SPLIT --> IMOLA["3. Stock AVCAM / Imola Hardware Encoder + libmpr.so (stock mode 0)
Writes standard 4K 50p XAVC HS or 1080p 50p XAVC S-I MP4 (+ optional Proxy)"]
        IMOLA --> SD["4. SD / CFexpress Storage & Native In-Camera Playback"]
    end

    WIRE --> CAT
```

---

## Key Highlights & Fixes

1. **Strictly isolated `0x0882` catalog & SplitEE pipeline**:
   - [`hs58k_catalog.c`](../../native/open-gate/hs58k_catalog.c) and [`hs58k_hooks.S`](../../native/open-gate/hs58k_hooks.S) synthesize private catalog row `30` (`5760×3240` PAL 50p) and its ZAF SGC without modifying a single byte of stock rows `0..29`.
   - [`hs58k_splitee.c`](../../native/open-gate/hs58k_splitee.c), [`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c), and [`hs58k_pipeline_hooks.S`](../../native/open-gate/hs58k_pipeline_hooks.S) gate every override on `k60_stream_mode(mode) == (mode == 0x882u)` and chain cleanly onto the 4 shared OpenGate/DDX hook sites (`0x4456B4` output geometry and `0x7D9EA6` / `0x7DDA94` / `0x7DA8B2` DDX).
2. **Dedicated NTSC switch-to-PAL prompt & menu integration**:
   - Under NTSC, both 5.8K entries are grayed out in `MID 34`; pressing OK displays a dedicated localized `InhibitCautionMgr` prompt (`0x0204E89E`: `"5.8K oversampling requires PAL.\nSwitch NTSC/PAL Selector to PAL."`).
   - Supports Photo-mode pre-selection (immediately active upon switching to Movie), independent `MR1 / MR2 / MR3` persistence, Proxy recording, and bidirectional APS-C / Super 35mm (`PRM 0x5AA`) exclusion.
3. **`6.10` bug fixes (offline emulation verified)**:
   - **Fixed `XAVC S-I 5.8K->HD` receiving `3840×2160` instead of `1920×1080`**: chained CP `og_hot_memid` (`0x431888`) to `0x431891` (`cp_ret_431890`) so `k60_profile_prep_wh_bridge` (`0x431890`) executes on every `0x0882` prepare cycle.
   - **Movie-dial wire guard**: guarded `og_58k_wire_active()` and `og_58k_prepare_format_input()` on active Movie mode so pre-selecting a 5.8K format in Photo mode never rewrites Still CMD `0x4000` packets.
   - **CP ABI hardening & zero-SP-delta 4K FF `0x5002` coexistence fix (`6.38`, on-camera verified)**: enforced 8-byte SP alignment in `k60_profile_rc_wh` and soft-float compilation (`-mcpu=cortex_a9-neon-vfp3 -mfloat-abi=soft`); replaced the stack push in `k60_full_format_copy_1` (`0x007d50fa → 0x00ba5bff → 0x00112e38`) with a zero-SP-delta wrapper using auto-zeroed CP BSS slot `0x015667E0` (under mutex `0x1e`), preserving both 5.8K snapshot capture and 4K FF `0x5002` N1WO binding with zero `0x0b20` fallback.

---

## Usage

1. Go to `MENU → Setup → Area/Date → NTSC/PAL Selector` and switch the camera to **PAL**.
2. Switch to Movie mode, open `MENU → Shooting → Image Quality/Rec → File Format`, and pick either:
   - **`XAVC HS 5.8K->4K`** (PAL 50p, H.265 10-bit 4K)
   - **`XAVC S-I 5.8K->HD`** (PAL 50p, H.264 All-Intra 10-bit 4:2:2 1080p)
3. Proxy Recording, [Native 17³ 3D-LUT](../16-native-3d-lut/README.en.md), and `MR1 / MR2 / MR3` recall can be used normally.
4. Recorded clips play back natively in the in-camera album.

---

## Build, Validation Scope & Limitations

- **Build & source**: The CP Extension build is integrated in [`native/open-gate/build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) (enabled by default; pass `--no-cp-ext` to omit). The 34-language labels and NTSC caution (`0x0204E89C..0x0204E89E`) are built by [`native/open-gate/build_og_uxc.py`](../../native/open-gate/build_og_uxc.py), with full addresses in [`native/open-gate/reference-layout.json`](../../native/open-gate/reference-layout.json).
- **Validation**:
  - `6.21 / 6.04`: Confirmed on ILCE-7M4 hardware for PAL 50p menu entries, dedicated NTSC switch-to-PAL prompt, and coexistence with OpenGate / 4K FF / Native 3D-LUT.
  - `6.10` fixes (`og_hot_memid → 0x431890` `1920×1080` chaining, Movie-dial wire guard, 8-byte SP alignment, soft-float build) are verified via offline CP/AP Unicorn emulation (pending final on-camera confirmation).
- **Limitations**:
  - **PAL 50p only** (disabled with prompt under NTSC).
  - APS-C / Super 35mm shooting is excluded while active, matching all other custom video formats.
  - Bound to the verified ILCE-7M4 `6.02`-derived unified layout.
