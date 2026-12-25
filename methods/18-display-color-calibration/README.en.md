# Method 18: In-Camera LCD Display Color Calibration (VPH P1 Hardware Pipeline & Visual Workbench)

[中文](README.md) · [VPH P1 Hardware Verification Report](../../native/display-color-calibration/dcal_stage0_hw_report.md) · [Native Source & Builders](../../native/display-color-calibration/README.md) · [Back to methods](../../README.en.md#2-modification-methods)

> **UI Design Attribution**: The dark bottom calibration workbench layout and interactive flow were inspired by [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin). All A7M4 CP hooks, AP persistence/UI logic, and in-place `libObj.so` rendering code are independently authored in C/ASM/Python for Sony ILCE-7M4 (A7 IV) with no upstream source copied.

Stock Sony ILCE-7M4 (A7 IV) firmware offers viewfinder color-temperature tuning only and provides no hardware calibration for the rear LCD panel. This method hooks BIONZ XR's **CP-side VPH P1 post-blend display color engine** and integrates a **60 fps zero-flicker visual calibration workbench** into the Setup menu for side-by-side grading against a real playback photograph:

- **LCD-only (`L=0`), EVF stays 100% stock**: CP hooks strictly filter on logical display `L=0`, leaving EVF (`L=2`) completely untouched at factory defaults.
- **Zero NV risk**: Never touches factory NV calibration backups (`0x66`/`0x5F`/`0x60`). Profiles persist atomically in `/setting/dcal.bin` as a 712-byte CRC32-validated `'DCL2'` blob, with one-tap factory reset and SD card import/emergency-reset support.
- **Event-driven cold-boot & STR-wake reapply**: Re-pushes saved calibration strictly after Sony's CP-ready signal (`ap_dcal_on_power_on` + `ap_dcal_on_cp_ready`), with zero idle/STR background `CMD 0x4000` polling.
- **Colorimeter-ready host CLI**: [`dcal_calibrate.py`](../../native/display-color-calibration/dcal_calibrate.py) builds and inspects 712-byte `dcal.bin` files, imports ArgyllCMS / DisplayCAL `.cal` 1D LUTs, and fits sRGB D65 3×3 `MTX2` matrices from measured xy chromaticities.

---

## Architecture & Zero-Flicker Rendering Pipeline

```mermaid
flowchart TD
    subgraph UI["AP Menu & 60fps Zero-Flicker Workbench (appFw.so + libObj.so)"]
        MENU["Setup → Finder/Monitor → LCD Calibration (MID 0x42c)
0x0204E89F..0x0204E8A4 (Simplified/Traditional Chinese & English)
Option 1: Start Calibration · Option 2: Reset to Stock"] --> PB["Opens playback photo for visual comparison
Draws bottom dark workbench (ap_dcal_ui.c)
Top bar: < Cal | On/Off | Preset ▼ | Hold to Compare"]
        PB -->|"Touch / Dial / D-pad real-time grading"| LIBOBJ["In-place libObj.so patch (zero size growth)
PRE_TRAMP (0x0F3D8C) + PUSH_TRAMP (0x242790)
Non-blocking 0x0F2E18 guard + official 0x0F3BAC/0x0F3D10 handshake"]
        PB -->|"Lock-free mailbox + atomic /setting/dcal.bin"| BRIDGE["AP Calibration Bridge (ap_dcal_bridge.c)
Event-driven: ap_dcal_on_power_on + ap_dcal_on_cp_ready
SD import PRIVATE/DCAL/dcal.bin & dcal_reset.txt"]
    end

    subgraph CP["CP VPH P1 Hardware Pipeline (CPAPP-B.BIN @ 0x02AF8000 RX)"]
        BRIDGE -->|"CMD 0x4000 'DCAL' RPC (Ops 1..16)"| RPC["dcal_cp.c / dcal_cp_hooks.S
Strictly gated to L=0 (LCD); EVF (L=2) passes through stock"]
        RPC --> G["1. 0x00AC25E2 RGB Gain (0xF42A7328)
Multiplies over factory NV gain, packed in hardware BGR order"]
        RPC --> M["2. 0x004C06EC 3×3 MTX2 (0xF42A7300..7310)
Signed 11-bit Q9, column-major composition with Sony matrix"]
        RPC --> GAM["3. 0x004C06FC 49-pt 3-ch Gamma SRAM
0x7400(R)/0x7480(G)/0x7C00(B) scale or direct replacement"]
    end

    G & M & GAM --> LCD["Rear LCD Panel (Post-Blend, immediate effect)"]
```

---

## In-Camera Visual Calibration Usage

1. Capture a reference photo (neutral gray, skin tones, or a chart) to compare your camera LCD side by side with a calibrated reference display.
2. Open **`MENU → Setup → Finder/Monitor → LCD Calibration`** (located directly below Viewfinder Color Temp; automatically localized for Simplified Chinese, Traditional Chinese, and English):
   - **`Start Calibration`**: Opens photo playback and displays the dark calibration workbench along the bottom of the LCD.
   - **`Reset to Stock`**: Deletes `/setting/dcal.bin` and immediately restores 100% factory LCD colors.
3. **Workbench Controls**:
   - **Top bar**: `< Cal` (save & exit) | `On/Off` (master toggle) | `Preset ▼` (built-in presets) | `Hold to Compare` (instant original-color bypass for A/B comparison).
   - **Sliders**: Adjust **Temperature, Tint, Saturation, Brightness, Contrast, and R/G/B gains** with immediate hardware update and zero flicker.
   - **Dual input**: Tap parameters or drag sliders on the touchscreen, or use the D-pad and control dials for fine stepping.
   - **Persistence**: Exit via `< Cal` or half-press shutter; changes save atomically to `/setting/dcal.bin` and automatically reapply after cold battery-pull boot or sleep/STR wake.

---

## Offline SD Profile Import & Host Colorimeter CLI

You can also generate 712-byte CRC32-verified `dcal.bin` profiles offline with [`native/display-color-calibration/dcal_calibrate.py`](../../native/display-color-calibration/dcal_calibrate.py):

```powershell
# Example 1: Build a profile from RGB multipliers and a gamma exponent
python native/display-color-calibration/dcal_calibrate.py build `
  --lcd-gain 1.0,0.98,0.94 --lcd-gamma-exp 1.04 --out output/dcal.bin

# Example 2: Fit an sRGB D65 3x3 MTX2 from measured panel chromaticities + DisplayCAL .cal LUT
python native/display-color-calibration/dcal_calibrate.py fit-xyz `
  --disp lcd --red 0.64,0.33 --green 0.30,0.60 --blue 0.15,0.06 --white 0.3127,0.3290 `
  --cal my_lcd.cal --out output/dcal.bin

# Inspect header, parameters and CRC32
python native/display-color-calibration/dcal_calibrate.py inspect output/dcal.bin
```

- **SD auto-import**: Copy `dcal.bin` to **`PRIVATE/DCAL/dcal.bin`** on the SD card; on boot AP verifies the magic and CRC32, persists it to `/setting/dcal.bin`, and applies it immediately.
- **Emergency SD reset**: Place an empty file at **`PRIVATE/DCAL/dcal_reset.txt`** on the SD card and power on to erase `/setting/dcal.bin` and restore stock LCD colors.

---

## Validation Scope & Limitations

- **Offline verification**: All three CP VPH P1 hooks (BGR gain, column-major `MTX2`, 49-pt 3-ch Gamma, and EVF `L=2` bypass), 712-byte `'DCL2'` CRC32 codec, event-driven AP boot/STR reapply (zero idle `CMD 0x4000` traffic), dual-ASLR `libObj.so` in-place trampolines with `0x0F3BAC`/`0x0F3D10` handshake, and workbench UI state transitions are verified via Unicorn emulation and `pytest`.
- **On-camera verification (ILCE-7M4 unified main `6.19`)**: Confirmed on hardware for Setup Menu `MID 0x42c`, localized Chinese/English UI, playback-photo workbench touch + dial control, hold-to-compare bypass, live Temperature/Tint/Saturation/Brightness/Contrast/RGB adjustments, cold battery-pull boot and STR-wake automatic reapply without hang, and untouched factory EVF color.
- **Limitations**:
  - Calibrates the rear LCD preview/playback display only; captured photos/videos and EVF output are completely unaffected.
  - Because VPH P1 operates post-blend, extreme calibration settings tint both the image and white OSD overlays uniformly.
  - Bound to the verified ILCE-7M4 `6.02`-derived unified main layout and matching `libObj.so` baseline.

---

## SD Profile Toggle, Pure-Integer Inverse-Decompose Tuning & Gamma Display Assist Composition

- **Top-bar `■ Profile` control**: The workbench top bar provides 5 slots (`< Cal | ■ On/Off | Preset ▼ | ■ Profile | Hold to Compare`)—green indicates an exact match to the loaded SD calibration profile, while red indicates toggled off / manually adjusted / absent—supporting one-tap toggling or immediate re-probing of `PRIVATE/DCAL/dcal.bin` via dynamic PrFILE2 drive resolution (on-camera verified).
- **Pure-integer inverse decomposition & `−50..+50` range**: `ap_dcal_ui.c` decomposes arbitrary imported colorimeter profiles (RGB gain + 3×3 `MTX2` + 49-pt Gamma) back onto the 8 sliders using zero-FP integer math for loss-free delta fine-tuning across **`−50..+50`** (on-camera verified).
- **Gamma Display Assist 1D LUT composition**: When Sony's Gamma Display Assist is enabled (e.g., PP8 S-Log3), CP switches `VPH_RT[L=0]+0x28` (`1..20`) and writes Sony's S-Log/HLG-to-Rec.709 tone curve into VPH P1 Gamma SRAM. When `lcd_vph_mode() != 0`, `dcal_cp.c` composes the panel calibration 1D LUT *after* Sony's active `stock_gam` via `dcal_eval_vph_lut()` on Sony's verified `16/32` piecewise hardware knot grid (`0x00AB2172`: `i=0..16` step `16` over `0..256`, `i=16..48` step `32` over `256..1280`) instead of overwriting `stock_gam`, preserving both Gamma Display Assist and LCD calibration simultaneously; `dcal_calibrate.py` is also aligned to this `16/32` hardware grid (offline CP Unicorn verified; pending on-camera verification).
