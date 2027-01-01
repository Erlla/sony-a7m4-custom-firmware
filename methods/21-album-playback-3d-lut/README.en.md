# Method 21: Album Movie Playback 17³ 3D-LUT (Embedded LUT / Sidecar `.cube` / Active Select LUT)

[中文](README.md) · [Native Source & Architecture](../../native/album-playback-3d-lut/README.md) · [Layout Manifest](../../native/album-playback-3d-lut/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

This method wires Sony ILCE-7M4's (A7 IV) intact **MPR Decode → CP VEF `PathProcessPbResize` → Hardware 17³ VFX MLUT → VDP/VPH → LCD / EVF / HDMI** playback pipeline so recorded S-Log3 / S-Log3.Cine clips display with real-time 3D-LUT color in Album playback while keeping shooting 3D-LUTs ([Method 16](../16-native-3d-lut/README.en.md)), stills, and non-Log videos strictly isolated.

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph AP["AP Side: Playback LUT Controller & Metadata Resolver (appFw.so: ap_playback_lut.c)"]
        META["1. Live Playback Metadata Gate (g_pb_content_info @ 0x7FCE108)
Strict gate: Album single/play mode (0xB/0xC) + Display LUT On + Movie content
Stills / Rec.709 / HLG / S-Cinetone clips bypass cleanly"]
        PRIO["2. Two-Tier LUT Resolution Priority
Priority 1: Embedded/linked LUT metadata (4 presets / User1..16 / SD sidecar .cube)
Priority 2: Unembedded S-Log3 / S-Log3.Cine (0x54/0x55) falls back to active Select LUT"]
        DMM["3. Auto DMM 0x62A Open & Slot Cache
Wraps 0x31C4044 (port_pblut_send_lut_dmm) for cold-boot direct-to-Album uploads
g_pblut_dmm_slot_key eliminates redundant User LUT disk reads"]
        STUBS["4. InfraBB Bridge & Lifecycle Hooks
0x35BF0D4 / 0x35BF0E4 / 0x35BF358 -> CMD 0x0166/0x0167/0x0165/0x0162
Pre-arms in port_mpr_pb_start (after 5.7K guard) + live toggle + STR cache reset"]
        META --> PRIO --> DMM --> STUBS
    end

    subgraph CP["CP Side: Isolated VEF Playback MLUT Engine (CPAPP-B.BIN: vfx_mlut.c)"]
        BASE["5. Safe SequenceAsync_SetBaseSetting Path (0x001A3812)
Skips Colorbar branch while preserving SendVEF_BaseSetting (monitor_lut=2) and VDP/HDMI sync"]
        VEF["6. VEF Channel Isolation & Dedicated DMA Callback (0x01566800..0x0156682F, 48 B)
Matches unique VEF callback cb=0x0064A3F7 separately from shooting DMA
Verifies live VFX_CH_TBL handle and honors per-port +0x6C LUT flags"]
        EI["7. Hardware MLUT EI-Gain Clip & YC2RGB Zero-Offset Guard
Locks +0x31C=0x7FFF upper clip; bypasses +0x300=0 for unity EI; zeros YC2RGB +0x00A0 on L1D bypass"]
        BASE --> VEF --> EI
    end

    STUBS -->|"InfraBB CMD 0x0166 -> 0x0167 -> 0x0165 -> 0x0162 (0xBB80 User LUT)"| BASE
    EI --> OUT["Real-Time 17³ 3D-LUT Movie Playback on LCD / EVF / HDMI"]
```

---

## Features & Resolution Priority

1. **Strict Scope & Bypass Safety**:
   - Active only when the camera is in **Album single/playback mode** (`g_system_mode ∈ {0xB, 0xC}`), **`Display LUT` is On** (`g_display_lut == 0`), and the item is a **movie clip** (`g_pb_content_info[0] ∈ {1, 2}`).
   - Stills (JPEG / ARW / HEIF), non-Log video (Rec.709 / xvYCC709 / BT.2020 / HLG / S-Cinetone), and `Display LUT = Off` always bypass cleanly to stock display rendering.
   - Guarded `5.7K OG` clips blocked by `playback_guard.c` never arm playback MLUT.
2. **Two-Tier LUT Priority**:
   - **Tier 1 (Embedded / Linked LUT)**: When `b_isLutDataEmbedded != 0`, resolves in order: (a) Sony's 4 built-in presets (`SL3SG3Ctos709.cube`, `SL3SG3tos709.cube`, `SL3SG3CtoR709-800.cube`, `SL3SG3toR709-800.cube`), (b) internal `User1–User16` slots (auto-opening DMM `0x62A` and sending the `0xBB80`-byte LUT payload), or (c) external SD sidecar `.cube` via `sequence_embedded_lut_apply`.
   - **Tier 2 (Active `Select LUT` Fallback)**: For unembedded **S-Log3 (`0x54`) / S-Log3.Cine (`0x55`)** and all **5 Custom Log profiles (`0x41` ARRI LogC3, `0x42` RED Log3G10, `0x43` V-Log, `0x44` F-Log2, `0x45` F-Log2 C)** ([Method 25](../25-arri-red-custom-log/README.en.md)) clips, [`ap_playback_lut.c`](../../native/album-playback-3d-lut/ap_playback_lut.c) applies the active `Select LUT` (S-Log3 allows built-in `s709`/`709(800%)` and `User1–User16`; Custom Log `0x41..0x45` suppresses S-Log3-only built-in presets and applies User `.cube` LUTs) while CP VEF zeroes `YC2RGB +0x00A0` on `L1D_A/B` bypass to prevent black-level color shift, bypassing cleanly on Log passthrough or empty slots.
   - **Playback/Shooting color isolation**: Album playback states (`C4/C5`) remain strictly isolated from shooting-side `Bulk4063` Custom Creative Look sync and color-gamut slot state so returning to Stills or Movie preserves both Custom Creative Looks and `Select LUT`.
3. **Hot Toggle, Cold-Boot Album Entry & Clean Return to Shooting**:
   - Supports toggling `Display LUT` or switching `Select LUT` during playback/pause with DMM slot caching.
   - Opening Album immediately after cold boot initializes DMM `0x62A` so User LUT playback works without visiting Live View first.
   - Exiting Album back to shooting clears VEF ownership and invalidates the shooting cache so Log monitoring, `PPLUT1–4`, 4KFF, and OpenGate reload cleanly on the first frame.

---

## Usage

1. Import `.cube` LUTs via [Method 16 (Native 17³ VFX MLUT 3D-LUT)](../16-native-3d-lut/README.en.md) and turn **`Display LUT`** On under `Setup → Display Option`.
2. Record S-Log3 clips (with or without `Embed LUT File`).
3. Press Playback and play the clip in Album—LCD, EVF, and HDMI display the real-time 3D-LUT automatically, reverting to stock display on stills and non-Log movies.

---

## Validation Scope & Boundaries

- **On-camera verified (ILCE-7M4)**: Verified built-in LUTs, embedded `User1–User16` LUTs, and clean S-Log3 fallback clips in Album playback, live hot toggling, and clean return to shooting.
- **Offline verified**: Dual-ASLR AP + CP Unicorn end-to-end protocol regression passes.
- **Boundaries**:
  - Display-only for S-Log3 / S-Log3.Cine and LUT-tagged video playback; recorded MP4 streams and still photos are untouched.
  - Bound to the verified ILCE-7M4 `6.02`-derived unified main layout.
