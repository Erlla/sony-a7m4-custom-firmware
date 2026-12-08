# Suppress "Running on NTSC / PAL." Boot Popup Patcher

Zero-dependency CLI patcher and exact layout manifest for suppressing the NTSC/PAL boot warning popups (`caution 0x379` / `0x381`) in Sony ILCE-7M4 `appFw.so` (`6.02`-derived layouts). See [methods/13-suppress-ntsc-pal-popup/README.md](../../methods/13-suppress-ntsc-pal-popup/README.md) ([English](../../methods/13-suppress-ntsc-pal-popup/README.en.md)).

## Usage

```powershell
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input  local/base/appFw.so `
  --output output/appFw.no-ntsc-pal-popup.so
```

Verify an existing binary:

```powershell
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input output/appFw.no-ntsc-pal-popup.so `
  --verify-only
```
