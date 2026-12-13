# Standalone Popup Suppression Patcher (`appFw.so`)

Zero-dependency ELF64 patcher for Sony ILCE-7M4 (`6.02`-derived `appFw.so`) supporting:

1. **`ntsc-pal`** (2 sites, 8 bytes): skips "Running on NTSC." (`0x379`) and "Running on PAL." (`0x381`) boot confirmation popups inside `rep_boot_controller::init`.
2. **`hs10bit`** (31 sites, 124 bytes): completely suppresses the "Playback of movies recorded in XAVC HS 4:2:2 10bit requires an appropriate environment." (`0x45c`) modal everywhere — 2 direct push skip branches, 11 menu/Fn/S&Q/Timelapse caution getters, and all 18 Recording Setting option-row `.rodata` caution descriptors (`0x45c -> 0x4cf`).

See [methods/13-suppress-ntsc-pal-popup/README.md](../../methods/13-suppress-ntsc-pal-popup/README.md) ([English](../../methods/13-suppress-ntsc-pal-popup/README.en.md)).

## Usage

```powershell
# Patch both NTSC/PAL boot popups and XAVC HS 4:2:2 10bit popups (default: --mode all)
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input  local/base/appFw.so `
  --output output/appFw.no-popups.so

# Patch only one group (--mode ntsc-pal or --mode hs10bit)
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --mode   hs10bit `
  --input  local/base/appFw.so `
  --output output/appFw.no-hs10bit-popup.so

# Verify an already-patched appFw.so
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input output/appFw.no-popups.so `
  --verify-only
```
