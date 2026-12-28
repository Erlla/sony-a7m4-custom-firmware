# Third-Party Lens WB Transmittance Calibration (LENSWB) Source

Self-contained authored C / ARM Thumb-2 / AArch64 sources and exact A7M4 layout manifest for **Method 27: Third-Party Lens WB Transmittance Calibration (`LENSWB`)** on Sony ILCE-7M4 (A7 IV), ported from [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) with 100% `LENSWB.BIN` (`LWBC` v1) file format compatibility.

See:
- [Method 27: Third-Party Lens WB Calibration](../../methods/27-third-party-lens-wb/README.md) ([English](../../methods/27-third-party-lens-wb/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `lenswb_proto.h`: Shared binary format and IPC ABI:
  - `LENSWB.BIN` (`LWBC` v1, 16..696 B, up to 10 lenses × 68 B with IEEE CRC-32, compatible with upstream `LensWB-Studio.html`), auto-imported from SD/CFexpress root to `/setting/LENSWB.BIN`.
  - `/setting/LENSWB_CFG.BIN` (16 B atomic CRC-32 toggle state).
  - Bidirectional `0xE7` `"LWBC"` OSAL IPC (`FNV-1a-32` authenticated) over CP queue `0x90030001` / AP queue `0x80020002` (`OP_LENS_NOTIFY` 80 B, `OP_SET_WB` 24 B, `OP_QUERY_LENS` 16 B).
- `lenswb_cp.c` & `lenswb_cp_hooks.S`: Freestanding ARM Thumb-2 CP optical-transmittance hook compiled by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) into `.cp_ext_stream` (boot-zeroed 32 B RW state at `0x00117020..0x0011703F`):
  - Hooks E-mount lens WB transmittance return at `0x00982CF0` via `.og_cp_gates3` (`lenswb_wb_bridge -> lenswb_cp_wb_tramp -> lenswb_cp_on_lens_wb`).
  - Lock-free fast path clamping Q8 R/B transmittance gains strictly inside A7M4's verified AWB BK4 PRM (`0x01229218`) legal bounds `209..303` (unity = `256`).
  - Reads E-mount `BL_LENS_DATA + 0x17B` `LensModel` string (`EXIF 0xA434`) and publishes `OP_LENS_NOTIFY` to AP on hot-swap / `OP_QUERY_LENS`; `0xE7` RX is multiplexed inside [`../exposure-waveform-v2/wfm2_cp_hooks.S`](../exposure-waveform-v2/wfm2_cp_hooks.S).
- `lenswb_ap.c` & `lenswb_ap.h`: Freestanding AArch64 AP controller compiled by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py) into `appFw.so` `PH[28..29]`:
  - Adds native `Shooting -> Lens Compensation -> 3rd-Party Lens WB` (`MID 169 / 0x00A9`, `pub_id 0x00A8`) with dynamic contextual help text (`0x0204E911..0x0204E917`) reflecting file import, lens model availability, and match state.
  - Auto-detects and imports `LENSWB.BIN` from SD/CFexpress root, matches the active lens model against the table, pushes `OP_SET_WB` to CP immediately on toggle/lens-swap/STR-wake, and cleanly handles Warm Suspend/Resume.

No Sony firmware binaries are bundled in this repository.
