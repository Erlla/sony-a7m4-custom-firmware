# Method 36: S35 4K 3:2 Open-Gate Video (`3840×2560` PAL 50p)

[中文](README.md) · [Four-Core Source & Builders](../../native/open-gate/README.md) · [Layout Manifest](../../native/open-gate/reference-layout.json) · [New features](../../README.en.md#2-new-features)

> **Upstream attribution**: The `0x0822` Super 35 4K 3:2 readout concept is adapted from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (Apache-2.0) and integrated onto this project's pure firmware-branch four-core layout (`CP` / `AV-CAM` / `libmpr.so` / `appFw.so` Stage 1C `PH[28]`).

Full-frame 4K and 5.7K OpenGate ([Method 11](../11-open-gate/README.en.md)) are bounded to 24p/25p by full-sensor readout speed. This method enables the IMX710 Super 35 / APS-C high-speed **`0x0822`** readout mode under **PAL**, adding a native **`XAVC HS S35 4K 3:2`** file format (**`3840×2560` true 3:2 Open-Gate at 50p, 10-bit 4:2:0 / 4:2:2 HEVC LongGOP**) for combined slow-motion and vertical/anamorphic re-framing, with native Album playback, clean MR recall, Photo-dial Direct Movie REC, and BIG6 `S35` badge integration.

---

## Four-Core Pure Firmware-Branch Architecture

```mermaid
flowchart TD
    subgraph AP["AP Side: Stage 1C PH[28] Extended-HS Control Plane (k32_100p_ap.c)"]
        MENU["MID 34 File Format adds XAVC HS S35 4K 3:2 (alias 5659, raw 0x8000000a, dis 0xFFEE)
UXC 0x0204E939..0x0204E93A + stock BIG6 S35 badge (0x020064E2)
Guards: PAL only / Proxy Off / manual APS-C Off; keeps standard PCIe Gen1
8-slot MR persistence (/setting/og_k32_100p.dat) + switch/rec lock + Photo Direct REC"]
    end

    subgraph CP["CP Side: 0x0822 Pipeline, Direct Switch & VDF 3:2 Self-Heal (hs58k_* + og_cp_branch.c)"]
        PIPE["hs58k_catalog.c / hs58k_pipeline.c: token 7 (0xAB) -> 0x0822 (3840x2560 3:2 50p)
Dynamic STP slot[15] updater; exempts token 7 from !bp[+0x254] eliminating 0x0821 detour /
purple line / VDF flicker when switching MR 3.5K OG -> S35 4K 3:2
Pure-CP VDF aspect self-heal @ 0x001E59A8 keeps LCD/EVF/HDMI locked to 3:2"]
    end

    subgraph AV["AV-CAM Side: 6 S35 4K 3:2 50p HEVC Profiles (og_av_branch.S)"]
        AVENC["6 synthetic 3840x2560 50p HEVC profiles (10-bit 4:2:0 / 4:2:2)
Shares Hook 12 READY-queue 6-slot oldest-eviction & Hook 13 SYSHS delay_vfc = 1"]
    end

    subgraph MPR["libmpr.so Side: 3:2 Muxing Metadata & Native Playback (og_mpr_branch.S)"]
        MUX["H24..H29 + M10 (aspectRatio='3:2'): HEVC Level, NRT 3840x2560 VideoLayout, MP4 & playback keys (mode=10)"]
    end

    MENU -->|"CMD 0x4000 (tag 0xAB) + 0x4F01 mode=10"| PIPE
    PIPE --> AVENC --> MUX
```

---

## Key Capabilities & Clean Mode Transitions

1. **True 3:2 4K at 50p**:
   - Records **`3840×2560` (3:2, 50p, 10-bit 4:2:2 / 4:2:0 HEVC LongGOP)** from the Super 35 sensor area—ideal for APS-C lenses, extra telephoto reach, 50p slow motion, and simultaneous horizontal/vertical framing (pairs naturally with [Method 33 Multi-Aspect Frame Guides](../33-frame-guides/README.en.md)).
   - Supports **S-Log3, Native 17³ 3D-LUT, Cine EI, and Custom Log profiles ([Method 25](../25-arri-red-custom-log/README.en.md))** plus proper MP4 NRT `"3:2"` aspect-ratio metadata.
2. **Flicker-Free Pure-CP Transitions & Cross-Feature Support**:
   - **Direct MR recall, S35→FF direct switching & seq-0x71 resync**: [`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c) normalizes `token 7` (`0x0822`) variants and exempts `!bp[+0x254]`, paired with AP-side `seq 0x71` enter/exit resync and two-stage S35-to-full-frame direct switching (allowing selection of custom full-frame formats even while stock APS-C S35 is enabled), eliminating transient `0x0821` purple lines, residual 16:9 framing, HD 50p wedges, and VDF aspect bounce.
   - **Pure-CP VDF 3:2 self-heal**: Hook at `0x001E59A8` maintains accurate 3:2 display geometry across LCD, EVF, and HDMI.
   - **Photo Direct REC, Shutter Angle & BIG6**: Supports Still-dial **Photo Direct Movie REC**, exact `50p` Shutter Angle exposure (`180° = 1/100 s`, [Method 31](../31-shutter-angle/README.en.md)), and the **`S35`** scan-mode badge on [Method 32 (BIG6 Home)](../32-big6-home/README.en.md).

---

## Usage

1. Set **`Setup → Area/Date → NTSC/PAL Selector`** to **`PAL`**.
2. Ensure **`Proxy Recording`** is **`Off`** and **`APS-C S35 Shooting`** is **`Off`** (or `Auto`).
3. Open **`MENU → Shooting → Image Quality/Rec → File Format`** and choose **`XAVC HS S35 4K 3:2`** (50p, select desired 10-bit 4:2:2 / 4:2:0 bitrate).
4. Clips play back natively in Album and persist independently across Movie Normal, Body `MR1–3`, and Card `M1–4` in `/setting/og_k32_100p.dat`.

---

## Source Layout & Validation Scope

- **Source**:
  - AP: [`native/open-gate/src/ap/k32_100p_ap.c`](../../native/open-gate/src/ap/k32_100p_ap.c) (shared Stage 1C `PH[28]` Extended-HS subsystem wired in [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py)).
  - MPR: [`native/open-gate/og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S) (built by [`build_og_mpr.py`](../../native/open-gate/build_og_mpr.py)).
  - CP & AV-CAM: [`native/open-gate/hs58k_catalog.c`](../../native/open-gate/hs58k_catalog.c), [`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c), [`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c), [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) (built by [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py)).
- **Validation**: Verified via 2× ASLR offline AP/CP/MPR Unicorn regressions and on-camera Sony ILCE-7M4 testing (`3840×2560 50p` recording & Album playback, flicker-free `MR2 3.5K OG ↔ MR3 S35 4K 3:2` recall, Photo Direct REC, 50p Shutter Angle, and BIG6 `S35` badge).
- **Boundaries**: Requires **PAL** (50p); incompatible with simultaneous Proxy Recording or manual APS-C toggle.
