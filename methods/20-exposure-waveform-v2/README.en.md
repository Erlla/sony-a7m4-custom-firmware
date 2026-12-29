# Method 20: Real-Time Exposure Waveform V2 & Histogram Level Overlay

[中文](README.md) · [Native Source & Builders](../../native/exposure-waveform-v2/README.md) · [Layout Manifest](../../native/exposure-waveform-v2/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

Ports and adapts **Real-Time Exposure Waveform V2** and the **Display Option "Level on Histogram" overlay switch** from [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) to the Sony ILCE-7M4 (A7 IV) unified main firmware, with A7M4-verified CP/AP addresses, 10-aspect-ratio + OpenGate 3:2 awareness, A7M4 EVF/LCD DISP visibility tables, and native 34-language UXC menu strings (third-party LensWB from the same upstream is documented separately in [Method 27](../27-third-party-lens-wb/README.en.md)).

---

## On-Camera Preview

With both **Waveform Display** and **Level on Histogram** enabled under `Setup → Display Option`, the Live View DISP Histogram screen renders the real-time exposure waveform V2 (`0–50–100`, bottom right) simultaneously with Sony's native dual-axis electronic level gauge in the center:

![Real-Time Exposure Waveform V2 overlaid simultaneously with Sony's dual-axis electronic level in Live View](images/waveform-v2-level-overlay.jpg)

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph CP["CP Side: 1200+ Zone OPD Metering & WFM3 Packing (cpapp-b.bin .stream @ 0x02AF8000)"]
        OPD["1. OPD Publish Hook (0x002B402A) + VSYNC Arm (0x00AA8A96)
Scaled with A7M4 constants (OPD_SCALE_B2C=0x01A0C4C2, BLACK_FLOOR=5)
Crops active region across all 10 still aspect ratios (0..3 stock + 4..9 @ 0x0011D000)
and OpenGate 3:2 Movie state (0x00117100)"]
        VDF["2. VDF Divider Clamp (0x0062BCA2, <=2) & Notify Tail (0x001A8CE6)
Appends 748 B 'WFM3' frame at LiveView histogram notify pkt+0x10a
Stale-tick auto-zeroing; boot-zeroed RW state @ 0x001178C0..0x00117EB4"]
        ORX["3. Orientation RX Hook (0x00425EFA, queue 0x90030001)
Receives 12 B 'WFMO' (0xe8) landscape/portrait/flip orientation from AP"]
        OPD --> VDF
        ORX -.-> OPD
    end

    subgraph AP["AP Side: V2 Waveform Renderer, Hot Toggle & Electronic Level Overlay (appFw.so PH[28..29])"]
        RX["4. LiveView Histogram Notify Hook (0x035C1490 -> wfm2_ap_on_notify)
Triple-buffers 'WFM3' tail while passing stock histogram payload untouched"]
        UI["5. view_histogram_data::setup/update (0x018856FC / 0x018857D4)
Draws real-time Stars-and-Bars waveform (10 aspect plot boxes, <0.37% error)
Supports instant ON/OFF hot-toggle restoring stock histogram widget & icon
Playback Y/R/G/B histograms (geom_idx 5..8) stay 100% stock"]
        MENU["6. Setup -> Display Option (Group 0x3a, 34 native UXCs 0x0204E8C0..0x0204E8C7, 0x0204E924..0x0204E933)
[8] Waveform Display (MID 0x0443 / apid 0x081B)
[9..11] Waveform Position / Size / Smoothing (dormant MIDs 0x043F / 0x043D / 0x0442, no PRM commit)
[12] Level on Histogram (MID 0x0446 / apid 0x081D, swapped with dormant MID 0x0444)"]
        LVL["7. DISP Histogram Electronic Level Overlay (A7M4 EVF/LCD Hooks)
EVF @ 0x0218538C (5-col table, x1==30)
LCD @ 0x02195FE4 (8-col table, w1==5)"]
        RX --> UI
        MENU --> UI
        MENU --> LVL
    end

    VDF -->|"UIPC histogram notify + 748 B 'WFM3' tail"| RX
    UI -.->|"0xe8 'WFMO' (Landscape / CW90 / CCW90 / Flip mirror mapping==4)"| ORX
```

---

## Features & A7M4 Adaptations

### 1. Real-Time Exposure Waveform V2 (`Setup → Display Option → Waveform Display`)

- **1200+ Zone Live OPD Waveform**: Samples CP's real-time hardware OPD metering grid (`smap`) and renders a Stars-and-Bars luminance exposure waveform directly on the Live View DISP Histogram screen, showing horizontal exposure distribution and highlight clipping across the frame.
- **Full 10-Aspect-Ratio & OpenGate 3:2 Support**:
  - Covers all 4 native still aspect ratios (`3:2`, `16:9`, `4:3`, `1:1`) plus all 6 custom ratios from [Method 7](../07-custom-aspect-ratios/README.en.md) (`17:6`, `65:24`, `5:4`, `7:6`, `21:9 (7:3)`, `2.35:1 (47:20)` via `0x0011D000`);
  - Reads OpenGate state (`0x00117100`) in Movie mode so [OpenGate 3:2](../11-open-gate/README.en.md) (`4K / 5.7K / 3.5K OG`) automatically matches the 3:2 active frame;
  - Scales the waveform plot proportionally inside the `217×101` histogram container (`< 0.37%` aspect error).
- **Orientation & Flip-Screen Sync**: Monitors camera orientation and flip-screen mirror state (`mapping == 4`) and sends `0xe8 "WFMO"` updates to CP so landscape, CW90/CCW90 portrait, and selfie flip views stay left-to-right aligned.
- **Instant Hot Toggle, Zero-OPD OFF Gate & 100% Stock Playback**:
  - Toggling `Waveform Display` immediately switches between Waveform V2 and the restored factory histogram without rebooting;
  - `0xe8 "WFMO"` ver 2 conveys the live `Waveform Display` enable bit to CP: when OFF, CP skips the 48×30 OPD grid computation and zeroes the `WFM3` tail to save CP standby/shooting power while preserving the stock 128-bin Y histogram, `Level on Histogram`, and STR resync (see [Method 24: Standby Power Optimization](../24-standby-power-optimization/README.en.md));
  - **Playback Y/R/G/B histograms (`geom_idx 5..8`) bypass the hook completely** and remain 100% stock.

### 2. Waveform Position, Size & Smoothing (`Setup → Display Option`)

- Three rows directly below `Waveform Display` reuse dormant Display Option leaves (`MID 0x043f` / `0x043d` / `0x0442` in `Group 0x3a[9..11]`). Their get/set/commit callbacks point at `wfm2_menu_*`, and `wfm2_menu_commit_bypass` skips Sony's PRM commit for them, so their stock apids (`0x0817` / `0x0815` / `0x081a`) are never written:
  - **Waveform Position**: `Bottom Right` (default, stock placement) / `Bottom Left` / `Top Right` / `Top Left` moves the Live View waveform to that screen corner.
  - **Waveform Size**: `Small` (default, stock `217×101`) / `Medium` (1.5×) / `Large` (2×). The box, ticks, guides and digits are drawn at display resolution while 1-px lines stay 1 px, so larger sizes stay sharp instead of being pixel-doubled.
  - **Waveform Smoothing**: `On` / `Off` (default Off). At Medium and Large, each of the 48 OPD columns is drawn as up to 4 sub-columns whose samples are blended toward the neighbouring column, so the trace slides between columns instead of stepping. The sub-column count drops automatically when a frame would exceed the 2938-rect Sprite budget; Small is unaffected.
- The choices persist in `/setting/wfm2_layout.dat` (8 bytes with magic and checksum; no NV parameter writes). `Bottom Right` + `Small` + `Off` draws exactly the stock Waveform V2 layout, and Playback histograms are untouched.

### 3. "Level on Histogram" Overlay Switch (`Setup → Display Option → Level on Histogram`)

- Placed after the Waveform rows inside `Setup → Display Option` (swaps dormant `MID 0x0444` with `MID 0x0446` in `Group 0x3a[12]` and live `TableA`; defaults to Off to match stock NVRAM `0`).
- Hooks A7M4's **EVF (`0x0218538c`, 5-column visibility table `x1 == 30`)** and **LCD (`0x02195fe4`, 8-column visibility table `w1 == 5`)** DISP Histogram visibility checks (note: A7M4's EVF/LCD table structures are swapped relative to A7R5).
- When enabled, Sony's native dual-axis electronic level gauge overlays cleanly on the DISP Histogram screen for both the standard histogram and Waveform V2. Binding `wfm2_native_081d_val` to `APID 0x081d .set` (`0x07ff1a40`), clearing `master_rules[0x0d03]` power-save islands, and un-graying `MID 0x0446` keeps the level overlay active across Stills, Movie standby, and **active Movie recording**.
- CP's shared RX hook [`wfm2_cp_hooks.S`](../../native/exposure-waveform-v2/wfm2_cp_hooks.S) (`0x00425efa`) cleanly multiplexes `0xE8 "WFMO"` alongside `0xE7 "LWBC"` ([Method 27](../27-third-party-lens-wb/README.en.md)), `0xE6 "BLBT"` ([Method 28](../28-bulb-timer/README.en.md)), and `0xE9 "LTCT"` ([Method 30](../30-ltc-timecode-jam-sync/README.en.md)) with zero extra bridge overhead.

### 4. Native 34-Language UXC Localization

- Menu labels and help text are written directly into all 34 shared `string_*.uxc` banks (`0x0204E8C0..0x0204E8C7`, plus `0x0204E924..0x0204E933` for Waveform Position / Size / Smoothing, with native Simplified Chinese, Traditional Chinese, Japanese, and English strings), avoiding any `TextSprite::setString` runtime hook.

---

## Usage

1. Open **`MENU → Setup → Display Option`**:
   - Set **`Waveform Display`** to **`On`** (set to `Off` to restore the stock histogram);
   - Optionally pick a **`Waveform Position`** corner, a **`Waveform Size`**, and turn **`Waveform Smoothing`** **`On`** for a smoother trace at Medium and Large;
   - Optionally set **`Level on Histogram`** to **`On`**.
2. Return to Live View and cycle **`DISP`** to the Histogram screen to view the live exposure waveform (and electronic level overlay when enabled). Playback `DISP` screens retain Sony's original Y/R/G/B histograms.

---

## Validation & Boundaries

- **Offline Emulation**:
  - CP (Unicorn ARM Thumb-2): verified all 5 hooks, `"WFM3"` packing, 10 aspect ratios + OpenGate 3:2, stale-tick zeroing, and `0xe8 "WFMO"` orientation reception.
  - AP (Unicorn ARM64 across dual ASLR bases `0x7000000000` and `0x7f12340000`): verified `0x081b`/`0x081d` validators, EVF/LCD level overlay, stock Playback `geom_idx 5..8` passthrough, 2938-rect waveform draw across custom aspects, flip-screen mirror `mapping == 4`, and `ON → OFF → ON` hot-toggle; zero forbidden relocations and zero Cortex-A53 LSE atomics.
- **On-Camera Verification (Sony ILCE-7M4 Unified Main `6.39`)**:
  - Confirmed working on ILCE-7M4 alongside the Auto Review Custom Creative Look fix; live RAM `ulogio` capture confirmed 4K FF recording remains locked on `0x5002` (`3504×2336`, STP `3504×2304`, zero degradation).
- **Waveform Position / Size / Smoothing**:
  - Host-compiled renderer harness: `Bottom Right` + `Small` + `Off` matches the previous renderer rect for rect in every scenario; every preset (with Smoothing On and Off) keeps all rects inside the container and the container on screen; Smoothing never truncates the waveform within the 2938-rect budget.
  - On camera (ILCE-7M4, `0.1.7-alpha2` with only the waveform module and these menu rows rebuilt): all four positions, all three sizes, and Smoothing On / Off confirmed working.
- **Boundaries**:
  - Applies only to the verified Sony ILCE-7M4 `6.02`-derived unified main layout;
  - Waveform readings derive from CP's 1200+ zone OPD metering grid rather than a pixel-exact 10-bit SDI video monitor;
  - Third-party LensWB from the same upstream is now provided independently in [Method 27: Third-Party Lens WB](../27-third-party-lens-wb/README.en.md).

## Attribution

Core architecture, `"WFM3"` wire protocol, and Waveform V2 / Histogram Level Overlay concepts are ported from [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware).
