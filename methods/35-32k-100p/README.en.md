# Method 35: 3.2K 100p High-Frame-Rate Video (`3200×1792` 1.1× with 100p Gyro / RTMD)

[中文](README.md) · [Four-Core Source & Builders](../../native/open-gate/README.md) · [Layout Manifest](../../native/open-gate/reference-layout.json) · [New features](../../README.en.md#2-new-features)

> **Upstream attribution**: The `0x5220` 3.2K 100p sensor mode and `libmpr.so` 50 Hz→100 fps LMB Gyro/RTMD half-slot splitter concepts are adapted from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (Apache-2.0) and integrated onto this project's pure firmware-branch four-core layout (`CP` / `AV-CAM` / `libmpr.so` / `appFw.so` Stage 1C `PH[28]`).

Official Sony ILCE-7M4 (A7 IV) firmware restricts 100p/120p recording to 1080p. This method unlocks the IMX710 **`0x5220`** high-speed readout mode under **PAL**, adding a native **`XAVC HS 3.2K 100p`** file format (**`3200×1792` 16:9, ~1.1× full-width readout, 10-bit 4:2:0 / 4:2:2 HEVC LongGOP**) together with full **100 fps per-frame Gyro / OIS / IBIS RTMD metadata** for Gyroflow and Sony Catalyst Browse, native in-camera Album playback, Photo-dial Direct Movie REC, exact 100p Shutter Angle exposure, and the BIG6 `1.1x` scan-mode badge.

---

## Four-Core Pure Firmware-Branch Architecture

```mermaid
flowchart TD
    subgraph AP["AP Side: Stage 1C PH[28] Extended-HS Control Plane (k32_100p_ap.c)"]
        MENU["MID 34 File Format adds XAVC HS 3.2K 100p (alias 5658, raw 0x80000009, dis 0xFFEF)
UXC 0x0204E937..0x0204E938 + BIG6 badge 0x0204E936 ('1.1x')
Strict guards: PAL only / Proxy Off / manual APS-C Off (NTSC caution prompts PAL)
8-slot MR persistence (/setting/og_k32_100p.dat) + switch/rec lock + Photo Direct REC
Boosts PCIe to Gen2 while active; cleanly restores Gen1 across all movie formats on exit"]
    end

    subgraph CP["CP Side: 0x5220 Pipeline, Dynamic STP Slot 15 & VDF Self-Heal (hs58k_* + og_cp_branch.c)"]
        PIPE["hs58k_catalog.c / hs58k_pipeline.c: token 9 (0xAC) -> 0x5220 (3200x1792 100p)
Dynamic STP slot[15] updater (zero ROM .data edits, shared safely with OG/S35)
Pure-CP VDF display aspect self-heal @ 0x001E59A8 eliminates aspect residue"]
    end

    subgraph AV["AV-CAM Side: 6 HEVC 100p Profiles & Real-Time Queue Hardening (og_av_branch.S)"]
        AVENC["6 synthetic 3200x1792 100p HEVC profiles (10-bit 4:2:0 / 4:2:2)
Hook 12 (0x140740): READY-queue 6-slot full oldest-frame eviction prevents stalls
Hook 13: right-sizes delay_vfc = 1 for SYSHS low-latency frame scheduling"]
    end

    subgraph MPR["libmpr.so Side: Muxing, Playback & 100p Gyro/RTMD Half-Slot Splitter (og_mpr_branch.S + libmpr_gyro_100p.c)"]
        MUX["H24..H29: HEVC Level, NRT VideoLayout, MP4 packed dimensions & Album key mapping (mode=9)"]
        GYRO["H30..H33 (libmpr_gyro_100p.c): unlocks 100p LMB Gyro/RTMD gate
Splits each 50 Hz (20 ms) hardware IMU/OIS/IBIS slot into paired 10 ms even/odd half-slots
with clamped +half_ms VSYNC synthesis and vsub compensation"]
    end

    MENU -->|"CMD 0x4000 (tag 0xAC) + 0x4F01 mode=9"| PIPE
    PIPE --> AVENC --> MUX
    GYRO --> MUX
```

---

## Key Capabilities & Interoperability

1. **High-Frame-Rate Image Quality**:
   - Captures **`3200×1792`** (16:9 at ~**1.1×** slight crop—substantially wider than 1.5× APS-C 4K 60p) at **`100 fps`** (PAL) in **10-bit 4:2:2 / 4:2:0 HEVC LongGOP**, fully compatible with **S-Log3, Native 17³ 3D-LUT, Cine EI, and Custom Log profiles ([Method 25](../25-arri-red-custom-log/README.en.md))**.
2. **Native 100p Gyro / RTMD Metadata (Gyroflow & Catalyst Ready)**:
   - [`libmpr_gyro_100p.c`](../../native/open-gate/libmpr_gyro_100p.c) installs 4 targeted `libmpr.so` hooks (`0x109CD0`, `0x1093E0`, `0x109404`, `0x10A924`) to unlock LMB ch0 at 100 fps and split every 50 Hz (20 ms) hardware IMU/OIS/IBIS batch into paired even/odd 10 ms half-slots with clamped VSYNC timestamps and `vsub` compensation.
3. **Reliability & Cross-Feature Integration**:
   - **Encoder & storage hardening**: AV-CAM enables `delay_vfc = 1` for `SYSHS` and evicts the oldest READY-queue frame when all 6 slots fill; AP boosts PCIe to Gen2 while 3.2K 100p is active and restores Gen1 across all movie formats on exit (leaving Photo mode Gen3 untouched).
   - **Race-free switching & Photo Direct REC**: Entry hooks on `og_rec_start_blocked_reason`, `og_tick_is_idle`, `finish_switch_cycle`, `fail_current_switch`, and `abort_active_phase` prevent premature recording during mode transitions; Still-dial **Photo Direct Movie REC** is fully supported via lock-free `k32_manual_apsc_on()`.
   - **Shutter Angle & BIG6**: [Method 31 (Shutter Angle)](../31-shutter-angle/README.en.md) maps 3.2K 100p to exact `100p` shutter times (e.g. `180° = 1/200 s`); [Method 32 (BIG6 Home)](../32-big6-home/README.en.md) renders the dedicated **`1.1x`** scan-mode badge.
   - **8-Slot MR Persistence**: Persists Movie Normal, Body `MR1–3`, and Card `M1–4` independently in `/setting/og_k32_100p.dat`.

---

## Usage

1. Set **`Setup → Area/Date → NTSC/PAL Selector`** to **`PAL`**.
2. Ensure **`Proxy Recording`** is **`Off`** and **`APS-C S35 Shooting`** is **`Off`** (or `Auto`).
3. Open **`MENU → Shooting → Image Quality/Rec → File Format`** and choose **`XAVC HS 3.2K 100p`** (select desired bitrate and 4:2:2 / 4:2:0 profile).
4. Clips play back natively in Album and include embedded 100p Gyro/RTMD metadata ready for Gyroflow or Catalyst Browse.

---

## Source Layout & Validation Scope

- **Source**:
  - AP: [`native/open-gate/src/ap/k32_100p_ap.c`](../../native/open-gate/src/ap/k32_100p_ap.c) (wired in [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py) for Stage 1C `PH[28]`).
  - MPR: [`native/open-gate/libmpr_gyro_100p.c`](../../native/open-gate/libmpr_gyro_100p.c) and [`native/open-gate/og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S) (built by [`build_og_mpr.py`](../../native/open-gate/build_og_mpr.py)).
  - CP & AV-CAM: [`native/open-gate/hs58k_catalog.c`](../../native/open-gate/hs58k_catalog.c), [`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c), [`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c), [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) (built by [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py)).
- **Validation**: Verified via 2× ASLR offline AP/CP/MPR Unicorn regressions and on-camera Sony ILCE-7M4 testing (continuous 3.2K 100p capture, Album playback, 100p Gyro/RTMD extraction, MR recall, Photo Direct REC, 100p Shutter Angle, and BIG6 `1.1x` badge).
- **Boundaries**: Requires **PAL**; incompatible with simultaneous Proxy Recording or forced manual APS-C crop; CFexpress Type A, fast V90 SD, or [Method 19 (USB-C External SSD)](../19-usb-ssd-recording/README.en.md) is recommended for sustained high-bitrate capture.
