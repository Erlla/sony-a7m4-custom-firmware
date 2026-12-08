# Method 13: Suppress "Running on NTSC / PAL." Boot Popup

[中文](README.md) · [Standalone Patcher](../../native/suppress-ntsc-pal-popup/README.md) · [Layout Manifest](../../native/suppress-ntsc-pal-popup/reference-layout.json) · [Modification methods](../../README.en.md#2-modification-methods)

When a Sony ILCE-7M4 (A7 IV) is switched away from its factory TV system (NTSC ↔ PAL), every power-on displays a blocking **"Running on NTSC."** (`caution 0x379`, string `0x0200A1B7`) or **"Running on PAL."** (`caution 0x381`, string `0x0200A1B6`) modal dialog that requires a button press before entering live view.

This method patches **two AArch64 branch instructions (8 bytes total)** inside `rep_boot_controller::init` (`cons/rep_boot_controller.cpp`) in `appFw.so` so both NTSC/PAL caution blocks are skipped unconditionally while keeping mutex unlocks and all other boot cautions intact.

## Patch Sites (A7M4 6.02-Derived Layout)

| Site | `appFw.so` Runtime VA | Stock Instruction (LE) | Patched Instruction (LE) | Effect |
|---|---|---|---|---|
| Site 1 | `0x02108AD0` | `15 02 00 34` (`cbz w21, #0x2108b10`) | `10 00 00 14` (`b #0x2108b10`) | Unconditionally skips first NTSC/PAL caution block |
| Site 2 | `0x02108FDC` | `f5 01 00 34` (`cbz w21, #0x2109018`) | `0f 00 00 14` (`b #0x2109018`) | Unconditionally skips second NTSC/PAL caution block |

- **Fully orthogonal**: Modifies only 8 in-place code bytes, adds no ELF segments or relocations, and composes cleanly with Custom LUTs, Custom Sounds, Custom Aspect Ratios, OpenGate, and Uncropped 4K 60P/50P.

## Usage (Zero External Dependencies)

The standalone patcher maps VAs to file offsets through `appFw.so`'s ELF64 `PT_LOAD` headers and verifies exact stock bytes before writing:

```powershell
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input  local/base/appFw.so `
  --output output/appFw.no-ntsc-pal-popup.so
```

Verify an already-patched binary:

```powershell
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input output/appFw.no-ntsc-pal-popup.so `
  --verify-only
```

Place the patched `appFw.so` back at `nflasha15:/lib/appFw.so` and package/sign via [Method 01: Custom Update Signing](../01-custom-signing/README.en.md).

## Validation Scope

- Verified statically and confirmed on physical ILCE-7M4 hardware (`7.05+` integrated builds): power-on enters live view directly with no NTSC/PAL warning modal while preserving NTSC/PAL switching and other system cautions.
- Fixed VAs apply only to verified ILCE-7M4 `6.02`-derived `appFw.so` layouts; mismatched stock bytes are rejected automatically.
