# Mechanical / EFCS Bulb Timer (2–900 s) Source

Self-contained authored C / ARM Thumb-2 / AArch64 sources and exact A7M4 layout manifest for **Method 28: Mechanical / EFCS Bulb Timer (2–900 s)** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 28: Mechanical / EFCS Bulb Timer](../../methods/28-bulb-timer/README.md) ([English](../../methods/28-bulb-timer/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `blbt_proto.h`: Shared ABI (`16 B` atomic `/setting/BULB_TIMER.BIN` persistence with `FNV-1a-32`, `16 B` `0xE6` `"BLBT"` AP->CP OSAL IPC on queue `0x90030001` with `OP_SET` / `OP_CANCEL`, `2..900 s` bounds, and Sony stock `sequence_set_bulb_timer` `0x035E7AA0` request struct).
- `bulb_timer_cp.c` & `bulb_timer_cp_hooks.S`: Freestanding ARM Thumb-2 CP Bulb Timer engine compiled by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) into `.cp_ext_stream` (boot-zeroed 32 B RW state at `0x00117040..0x0011705F`, 7 bridges in `.og_cp_gates3` + 1 inline 2 B `nop` at `0x00407740`, `0xE6` IPC multiplexed in [`../exposure-waveform-v2/wfm2_cp_hooks.S`](../exposure-waveform-v2/wfm2_cp_hooks.S)):
  - Drives Sony HW Timer ch=0 (`hw_id=12`, `0xF104E000`, `31,000 ticks/s`) across both CP Bulb paths: **Path A Split Bulb** (`0x00407674` + `0x00407740`) and **Path B Non-Split Bulb** (`0x0040754A`).
  - Strictly gated to Mechanical / EFCS (`[r4+0x988] == 0 && !es_is_elec_shutter()`) and live Bulb Tv (`*(u16*)0x010FC0E4` in `[0x0A00, 0x0B00)`).
  - Supports single-press hands-free timed Bulb exposure (`CaptureStart` `0x003F079A` / `CaptureEnd` `0x003F0B84` first-release suppression), second-press early abort, exact EXIF `ExposureTime` and Long Exposure NR parity (`0x00A0BAA4`), rejection cleanup (`0x003F0AD8`), and immediate `EndRawSequence` S2 latch cleanup (`0x003F14E8`).
- `blbt_ap.c` & `blbt_ap.h`: Freestanding AArch64 AP controller compiled by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py) into `appFw.so` `PH[28..29]`:
  - Relocates Sony's dormant native 34-language `BULB Timer Settings` submenu (`MID 0x01BC`, `On/Off` `MID 0x01BD` PRM `0x065E`, `Exposure Time` `MID 0x01BE` PRM `0x23D7`) into `Shooting -> Drive Mode` (`Group 0x05[11]`), requiring zero new UXC strings (reusing shared `0x0204E910` for the Continuous Shooting interlock).
  - Enforces mutual exclusion with Double Exposure, Electronic Shutter, and Continuous Shooting; persists settings atomically to `/setting/BULB_TIMER.BIN`; and cleanly cancels/resyncs across Warm Suspend/Resume.

No Sony firmware binaries are bundled in this repository.
