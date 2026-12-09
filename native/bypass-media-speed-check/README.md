# Standalone SD / CFexpress Card Speed-Check Bypass Patcher (`libmpr.so`)

Zero-dependency ELF64 patcher for Sony ILCE-7M4 (`6.02`-derived `libmpr.so`) applying `M9_MediaRateInhBypass` (`0x00105B5C: bf 16 00 71 -> 13 00 00 14`) inside `RateCheck::GetMediaTransferRateInh`.

See [methods/14-bypass-media-speed-check/README.md](../../methods/14-bypass-media-speed-check/README.md) ([English](../../methods/14-bypass-media-speed-check/README.en.md)).

## Usage

```powershell
# Apply the single-instruction bypass to libmpr.so
python native/bypass-media-speed-check/patch_media_speed_check.py `
  --input  local/base/libmpr.so `
  --output output/libmpr.no-speed-limit.so

# Verify an already-patched libmpr.so
python native/bypass-media-speed-check/patch_media_speed_check.py `
  --input output/libmpr.no-speed-limit.so `
  --verify-only
```

> Note: When building the unified OpenGate / 3.5K `libmpr.so` via `native/open-gate/build_og_mpr.py`, `M9_MediaRateInhBypass` is included by default (and can be disabled with `--no-bypass-media-speed-check`).
