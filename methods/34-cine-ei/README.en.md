# Method 34: Cine EI / Cine EI Quick (Dual Base ISO 800 / 3200)

[中文](README.md) · [Native Source & Architecture](../../native/cine-ei/README.md) · [Layout Manifest](../../native/cine-ei/reference-layout.json) · [New features](../../README.en.md#2-new-features)

> **Upstream attribution**: The Dual Base ISO (800 / 3200) Cine EI / Cine EI Quick workflow and CP VFX MLUT EI-gain bridge concepts are adapted from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (Apache-2.0) and integrated into the unified A7 IV Stage 1C `PH[28]` and four-core firmware layout.

Official Sony ILCE-7M4 (A7 IV) firmware hides Sony's FX3 / FX30 cinema-line **`Cine EI`** and **`Cine EI Quick`** modes inside `Log Shooting Setting`. This method unlocks Sony's native 34-language Cine EI menus and dual-base workflow with zero new UXC strings: physical sensor gain stays locked to **Base ISO 800 (Low)** or **Base ISO 3200 (High)** for optimal dynamic range and noise floor, while CP hardware VFX MLUT (`LUT1 op=5`) applies the chosen **Exposure Index (EI 160–51200)** gain in real time on LCD / EVF / HDMI monitoring—keeping the recorded video stream clean, un-baked Log.

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph AP["AP Side: Cine EI / Quick Menu & Sensor Base Lock (cine_ei_ap.c, Stage 1C PH[28])"]
        MENU["Exposure/Color -> Color/Tone -> Log Shooting Setting -> Log Shooting (PRMID 1438)
Off / On (Flexible ISO) / On (Cine EI Quick) / On (Cine EI)
Unlocks Base ISO (Low 800 / High 3200, PRMID 1636) & EI rows (PRMID 1637..1640)
Native 34-language UI, zero new UXC strings"]
        GATE["Strict Live-Movie Gate
Active only in live Movie mode (still_movie=1 & direct_rec=1 & shoot_mode=3)
Stills / Photo Direct REC / Album Playback 100% bypassed"]
        ISO["Physical Base ISO Lock & model_lock Guards
Locks PRMID 8074 to ISO 3200, clamps g_base_iso <= 1 and SwitchEI/EI bounds
Hooks ISO 0x4029 / Bulk 0x4063 / MR recall / SetLutParam / SetExposureIndex
Pins sensor ISO wire code to 800 (20) or 3200 (26)"]
        MENU --> GATE --> ISO
    end

    subgraph CP["CP Side: VFX MLUT Monitoring EI-Gain Engine (vfx_mlut.c + vfx_mlut_hooks.S)"]
        IPC["UIPC 'LUT1' op=5 (A7M4_MLUT_OP_SET_EI_GAIN)
Payload: { active, ei (160..51200), base_iso (800 | 3200) }"]
        GUARD["Hardware Safety Guards
1. 4K FF (0x5002) anti-bake guard: main IMYCO0 stays clean Log while IMYCO1 monitors EI+LUT
2. Custom Log (Method 25 modes 1..5) unity EIGAIN guard prevents non-S-Log3 curve distortion
3. +0x31C locked to 0x7FFF 15-bit clip; unity EI (+0x300=0) lossless bypass"]
        IPC --> GUARD
    end

    ISO -->|"UIPC 'LUT1' op=5"| IPC
    GUARD --> OUT["Recording: Clean Dual Base ISO 800/3200 Log
Monitoring: Live EI Offset + 3D-LUT"]
```

---

## Key Capabilities

1. **Dual Base ISO (800 / 3200) Workflow**:
   - **`On (Cine EI)`**: Manually select Low Base **`ISO 800`** or High Base **`ISO 3200`** and dial **`EI`** freely; monitoring tracks `EI / Base ISO` in real time while the recorded file preserves full Base ISO latitude.
   - **`On (Cine EI Quick)`**: Automatically switches between Base ISO `800` and `3200` according to the configured EI threshold (`PRMID 1637`).
   - **`On (Flexible ISO)`** and **`PPLUT1–4`** keep their normal behavior (`S-Log3` floor `ISO 800–102400`), and exiting Cine EI restores cached ISO/PP/DRO/Creative Look settings cleanly.
2. **Interoperability & Safety Guards**:
   - **4K FF Anti-Bake Guard**: Ensures `XAVC S / HS 4K FF` (`0x5002`) never bakes EI gain into the recorded `IMYCO0` stream while applying EI gain + 3D-LUT to `IMYCO1` monitoring.
   - **Custom Log Unity Guard**: When any Custom Log profile (ARRI LogC3 / RED Log3G10 / V-Log / F-Log2 / F-Log2 C, [Method 25](../25-arri-red-custom-log/README.en.md)) is active, hardware `EIGAIN` stays strictly at unity alongside `YC2RGB +0x00A0=0` zero-offset bypass for accurate color rendition.
   - **Mode Isolation**: Strictly inactive in Stills, Photo Direct REC, and Album Playback.

---

## Usage

1. Switch the mode dial to **Movie**.
2. Open **`MENU → Exposure/Color → Color/Tone → Log Shooting Setting → Log Shooting`** and select **`On (Cine EI)`** or **`On (Cine EI Quick)`**.
3. Choose Base ISO (`800` / `3200`) and target EI, and pair with **`Display LUT`** ([Method 16](../16-native-3d-lut/README.en.md)) for graded monitoring while recording clean Log.

---

## Source Layout & Validation Scope

- **Source**: [`native/cine-ei/cine_ei_ap.c`](../../native/cine-ei/cine_ei_ap.c) (wired in [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py) for Stage 1C `PH[28]`) and [`native/open-gate/vfx_mlut.c`](../../native/open-gate/vfx_mlut.c) / [`vfx_mlut_hooks.S`](../../native/open-gate/vfx_mlut_hooks.S) (built by [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) into CP `.cp_ext_stream`).
- **Validation**:
  - Offline 2× ASLR AP Unicorn regressions verify Dual Base ISO 800/3200 locking, `LUT1 op=5` IPC payloads, MR recall/exit restore, 6 HAITA availability stubs, and Stills/Direct REC/Playback isolation.
  - On-camera verified on Sony ILCE-7M4 for Base ISO switching, live EI monitoring, and clean Log recording.
- **Boundaries**:
  - Operates in live Movie mode only; Still mode and Photo Direct REC keep stock ISO control.
  - Bound to the verified ILCE-7M4 `6.02`-derived unified main layout.
