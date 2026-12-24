# In-Camera LCD Display Color Calibration (VPH P1) Source & Builders

Self-contained authored source, hardware verification report, standalone `libObj.so` in-place patcher, and host calibration CLI for **Method 18: In-Camera LCD Display Color Calibration** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 18: In-Camera LCD Display Color Calibration](../../methods/18-display-color-calibration/README.md) ([English](../../methods/18-display-color-calibration/README.en.md))
- [VPH P1 Hardware Verification Report](dcal_stage0_hw_report.md)
- [Reference Layout Manifest](reference-layout.json)

> **UI Design Reference**: The on-camera bottom calibration workbench layout and interactive controls were inspired by [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin). All A7M4 C/ASM/Python code here is independently authored for Sony A7M4 VPH P1 hardware and `libObj.so`.

## Contents

- `dcal_common.h`: Shared `'DCL2'` (712-byte CRC32-validated) profile structure, flag bits, `CMD 0x4000 'DCAL'` RPC opcodes (`1..16`), and UI profile metadata flags (`DCAL_UI_FLAG_BASE_PROFILE`, `DCAL_UI_FLAG_PROFILE_MOD`, `DCAL_UI_FLAG_PROFILE_OFF`, `DCAL_UI_FLAG_ABS_DISPLAY`).
- `dcal_cp.c` & `dcal_cp_hooks.S`: CP-side zero-flicker VPH P1 calibration engine compiled into the Unified CP Extension (`native/open-gate/build_og_cp_avcam.py`). Intercepts the three single-caller VPH P1 write paths (`0x00AC25E2` RGB gain in BGR order, `0x004C06EC` column-major 3×3 `MTX2`, `0x004C06FC` 49-pt 3-ch 11-bit Gamma) strictly for LCD (`L=0`) while leaving EVF (`L=2`) at factory defaults; `dcal_cmd4000_{main,pre}_tramp` chains inside the unified `CMD 0x4000` dispatcher.
- `ap_dcal_bridge.c`: AP-side persistence (`/setting/dcal.bin`), SD card auto-import (`PRIVATE/DCAL/dcal.bin`) & emergency reset (`PRIVATE/DCAL/dcal_reset.txt`) using dynamic PrFILE2 drive-letter resolution (`fsys_get_drive_letter_plt` via `ap_common_util.h`) and `Fsys_Rename` basename ABI, SD profile base tracking & immediate UI-triggered SD probe, lock-free UI mailbox, and STR suspend/resume event-driven auto-reapply (`ap_dcal_on_power_on` + `ap_dcal_on_cp_ready` + `ap_dcal_on_cp_alive`, zero idle `CMD 0x4000` polling).
- `ap_dcal_ui.c` & `dcal_cjk_font.h`: On-camera transparent B1 visual calibration workbench integrated into Setup Menu (`MID 0x42c`), supporting top-bar SD **Profile ON/OFF toggle & slider decompose/compose** over imported SD profiles, Drag-to-Peek, photo-playback reference comparison, touch & 4-dial/button controls, hold-to-compare original color, 6 presets, and Simplified Chinese / Traditional Chinese / English UI strings (55 CJK glyphs).
- `patch_libobj_dcal.py`: Standalone in-place `libObj.so` patcher (zero file-size growth, zero new ELF segments) adding the atomic `MPGRM_GPE0` pre-present OSD hook (`'DCALPRE1'`) and backpressure-safe direct Display Engine push (`'DCALPUSH'` via official `0x0f3bac` + `0x0f3d10` handshake).
- `dcal_calibrate.py`: Host CLI for building/inspecting CRC32-validated 712-byte `dcal.bin` files, converting DisplayCAL / ArgyllCMS `.cal` 1D LUTs, and fitting sRGB D65 3×3 `MTX2` matrices from measured chromaticities.

## Reproduction Commands (Using Your Own Extracted Baseline Binaries)

```powershell
# 1. Patch stock libObj.so in-place (zero size growth)
python native/display-color-calibration/patch_libobj_dcal.py `
  --input  local/base/libObj.so `
  --output output/display-color-calibration/libObj.so

# 2. Build CPAPP-B.BIN (automatically compiles dcal_cp.c + dcal_cp_hooks.S into CP Extension)
python native/open-gate/build_og_cp_avcam.py `
  --input-cp local/base/cpapp-b.bin `
  --out-dir  output/open-gate `
  --zig      zig

# 3. Extend 34 common string_*.uxc language banks (includes 0x0204E89F..0x0204E8A4 LCD Calibration strings)
python native/open-gate/build_og_uxc.py `
  --input-dir  local/base/uxc-common `
  --output-dir output/open-gate/uxc-common

# 4. Build or inspect an offline 712-byte SD-importable dcal.bin profile
python native/display-color-calibration/dcal_calibrate.py build `
  --lcd-gain 1.0,0.98,0.94 --lcd-gamma-exp 1.04 --out output/dcal.bin
python native/display-color-calibration/dcal_calibrate.py inspect output/dcal.bin
```

No Sony firmware binaries are bundled in this repository.
