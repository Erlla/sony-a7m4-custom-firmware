# Native ARRI LogC3 / AWG3 & RED Log3G10 / RWG Custom Log Source

Self-contained authored C / ARM Thumb-2 / AArch64 sources, standalone table generator, and exact A7M4 layout manifest for **Method 25: Native ARRI LogC3 / AWG3 & RED Log3G10 / RWG Custom Log** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 25: Native ARRI LogC3 & RED Log3G10](../../methods/25-arri-red-custom-log/README.md) ([English](../../methods/25-arri-red-custom-log/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `gen_custom_log_tables.py`: Standalone Python + NumPy generator producing `custom_log_tables.h` from locally supplied stock 6.02 `cpapp-b.bin` (Row 31 S-Log3 7-context gamma baseline) and `nflasha6.bin` (IQ resource `0x02A4000D` 13-illuminant CIE XYZ S-Gamut3 matrices). Enforces analytical S-Log3 (`<= 1 LSB`), SG3->SG3.Cine CIE XYZ (`<= 0.0013`), unit-row-sum Q10 quantization (`< 0.001`), and monotonicity self-checks.
- `custom_log_tables.h`: Generated read-only `.rodata` tables placed in CP `.cp_ext_stream`:
  - `k_custom_log_gamma[2][7][572]` (`8,008 B`): 7 ISO-context 129-point piecewise-linear gamma records for ARRI LogC3 (EI 800) and RED Log3G10 (IPP2).
  - `k_custom_log_matrix[2][13][6]` (`312 B`): 13-illuminant Sony Q10 6-parameter 3×3 color matrices for ARRI Wide Gamut 3 (AWG3, D65) and REDWideGamutRGB (RWG, D65).
- `custom_log_cp.c` & `custom_log_cp_hooks.S`: Freestanding ARM Thumb-2 CP ISP frontend hooks compiled by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) into `.cp_ext_stream` (`0x02AF0000`, zero `.data`/`.bss`, active mode stored at `0x01566830`):
  - `0x003D072A` (`GetMainGamma`): swaps stock Row 31 S-Log3 gamma record for ARRI LogC3 (mode 1) or RED Log3G10 (mode 2) across all 7 ISO contexts when PP is ON.
  - `0x006A4D4A` (`ColorMatrix` builder): substitutes the 13-illuminant AWG3 or RWG Q10 matrix when the S-Gamut3 carrier (`0x25`/`0x11`) is active.
  - Synchronous `CMD 0x4000` `'OGCP'` `op=5` (`OG_CP_OP_SET_LOG_PROFILE`) chained in `hsb -> cdng -> custom_log -> dcal -> og_gate`.
- `log_profile_ap.c`: Freestanding AArch64 AP menu, persistence & guard module compiled by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py) into `appFw.so` `PH[28..29]`:
  - Expands `ColorGamut_0x9d` (`PRMID 1439`) to 5 rows (`S-Gamut3.Cine / S-Log3`, `S-Gamut3 / S-Log3`, `ARRI LogC3 / AWG3` alias `5654`, `RED Log3G10 / RWG` alias `5655`, and `"-"`) while keeping stock `PRMID 1439` strictly in `{0, 1, 2}` (mapping ARRI/RED onto S-Gamut3 carrier raw=`1`).
  - Atomic 16-slot MR persistence (`/setting/log_profile.bin`, 32 B, schema 2 with v1->v2 migration across Movie Normal/MR1..3/M1..4 and S&Q Normal/MR1..3/M1..4).
  - Greys out built-in Sony S-Log3 presets (`s709` / `709(800%)`) and suppresses built-in `SL3SG3*.cube` embedding while ARRI/RED is active; pairs with `libmpr.so` hooks `H22`/`H23` (`CaptureGammaEquation` NRT/KLV `0x41`/`0x42`) and Album Playback 3D-LUT (`0x41`/`0x42`).

## Regenerating Tables (Optional)

```powershell
python native/arri-red-custom-log/gen_custom_log_tables.py `
  --input-cp       local/base/cpapp-b.bin `
  --input-nflasha6 local/base/nflasha6.bin `
  --output         native/arri-red-custom-log/custom_log_tables.h
```

No Sony firmware binaries are bundled in this repository.
