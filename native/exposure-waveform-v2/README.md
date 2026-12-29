# Real-Time Exposure Waveform V2 & Histogram Level Overlay Source

Self-contained authored C / ARM Thumb-2 / ARM64 assembly sources and exact A7M4 layout manifest for **Method 20: Real-Time Exposure Waveform V2 & Histogram Level Overlay**, ported and adapted from [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) for Sony ILCE-7M4 (A7 IV) (LensWB is packaged separately in [`native/third-party-lens-wb/`](../third-party-lens-wb/README.md)).

See:
- [Method 20: Real-Time Exposure Waveform V2 & Histogram Level Overlay](../../methods/20-exposure-waveform-v2/README.md) ([English](../../methods/20-exposure-waveform-v2/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `wfm2_protocol.h`: Shared CP/AP binary wire format (`748 B` `"WFM3"` frame appended at LiveView histogram notify `+0x10a`, 10 A7M4 aspect ratio IDs `0..9`, and `12 B` `"WFMO"` `0xe8` ver 2 orientation + Waveform-enable gate IPC).
- `wfm2_cp.c` & `wfm2_cp_hooks.S`: CP Thumb-2 OPD 1200+ zone metering collector & `"WFM3"` packer, compiled by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) into `.cp_ext_text` / `.stream` (`0x02AF0000`) with boot-zeroed RW state at `0x001178c0..0x00117eb4`:
  - Uses verified A7M4 constants (`OPD_SCALE_B2C_VA = 0x01a0c4c2`, `OPD_RUN_STATE_VA = 0x01451ac8`, `OPD_BLACK_FLOOR = 5`);
  - Reads both native aspect ratios (`0..3`) and A7M4's 6 custom aspect ratios (`4..9` at `0x0011d000`: `17:6`, `65:24`, `5:4`, `7:6`, `7:3`, `47:20`) plus OpenGate 3:2 Movie state (`0x00117100`);
  - Honors the `0xe8` ver 2 enable gate from AP: skips 48×30 OPD waveform compute and zeroes the `WFM3` tail whenever `Waveform Display` is OFF, preserving stock 128-bin Y histogram, VSYNC arm, VDF clamp, `Level on Histogram`, and STR resync;
  - Multiplexes early CP queue `0x90030001` RX dispatch (`wfm2_cp_orient_rx_hook @ 0x00425efa`) across `0xe9` (`"LTCT"` GET_TC), `0xe8` (`"WFMO"` orientation + enable gate), `0xe7` (`"LWBC"` LensWB), and `0xe6` (`"BLBT"` Bulb Timer) at +0 B extra bridge cost.
- `wfm2_ap.c` & `wfm2_ap_hooks.S`: AP AArch64 V2 renderer, hot-toggle controller, and EVF/LCD DISP Histogram electronic level overlay hooks, compiled by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py) into `appFw.so` `PH[28..29]`:
  - Hooks `view_histogram_data::setup` (`0x018856fc`) & `update` (`0x018857d4`) and LiveView histogram notify (`0x035c1490`), preserving Playback Y/R/G/B histogram (`geom_idx 5..8`) 100% stock;
  - Adds native `Setup → Display Option` toggles `Waveform Display` (`MID 0x0443` / `apid 0x081b`) and `Level on Histogram` (`MID 0x0446` / `apid 0x081d`, reading `.set` at `0x07ff1a40` so Movie REC HAITA overrides of `.act` at `0x07ff1a38` never clear the level overlay; swapped into `Group 0x3a[12]` right below `Waveform Display` with matching TableA entry swap), localized across all 34 shared `string_*.uxc` banks (`0x0204e8c0..0x0204e8c7`, zero `TextSprite::setString` hook needed);
  - Hooks A7M4's EVF (`0x0218538c`, 5-column table `x1 == 30`) and LCD (`0x02195fe4`, 8-column table `w1 == 5`) DISP Histogram level visibility checks;
  - Adds `Waveform Position` (4 corners), `Waveform Size` (1× / 1.5× / 2×, drawn at display resolution) and `Waveform Smoothing` (blended sub-columns) on dormant leaves `MID 0x043f` / `0x043d` / `0x0442` moved to `Group 0x3a[9..11]`. `wfm2_menu_*` callbacks persist them in `/setting/wfm2_layout.dat`, and `wfm2_menu_commit_bypass` (chained ahead of the `0x050bbec4` commit-bypass head) skips Sony's PRM commit for those leaves; strings `0x0204e924..0x0204e933`.

## Build Integration

Both CP and AP layers are built automatically by the existing unified standalone CLI builders:

1. **CP (`cpapp-b.bin`)**: built via [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) (pass `--no-wfm2` to omit Waveform V2 CP hooks).
2. **AP (`appFw.so` + 34 shared `string_*.uxc` banks)**: built via [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py).

No Sony firmware binaries are bundled in this repository.
