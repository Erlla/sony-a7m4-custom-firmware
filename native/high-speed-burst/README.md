# High-Speed Continuous Burst (20 fps FF / 30 fps APS-C) Source

Self-contained authored C / ARM Thumb-2 / AArch64 sources and exact A7M4 layout manifest for **Method 22: High-Speed Continuous Burst (20 fps Full-Frame / 30 fps APS-C)** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 22: High-Speed Continuous Burst](../../methods/22-high-speed-burst-20-30fps/README.md) ([English](../../methods/22-high-speed-burst-20-30fps/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `hsb_common.h`: Shared CP/AP ABI (`CMD 0x4000` tag `HSB1`, `28 B` `/setting/hsb.bin` CRC32 persistent config with zero NV Backup writes, `48 B` `/tmp_wbshd/hsb_state.bin` diagnostic snapshot, and IMX710 hardware interval bounds).
- `hsb_cp.c` & `hsb_cp_hooks.S`: Freestanding ARM Thumb-2 CP burst engine compiled by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) into `.cp_ext_stream` (32 B of bridges in `.cp_ext_text` via a shared `lr`-disambiguated dispatcher `hsb_opt_dispatch_bridge` also shared with [Method 29 Fast Electronic Shutter](../fast-electronic-shutter/README.md); `64 B` boot-zeroed RW state at `0x00117EC0..0x00117F00` + `4 B` telemetry at `0x00117EB8..0x00117EBC`):
  - **20 fps FF / 30 fps APS-C**: overrides Electronic Shutter Hi+ `CalcIntervalTime` (`0x00415EC0`) using post-`BOL_Decision` sensor mode (`0xA100` FF 12-bit `33.17 ms` -> `50 ms` / 20 fps; `0xA130` APS-C 12-bit `22.34 ms` -> `33 ms` / ~29–30 fps) across **12-bit cRAW**, **Lossless S/M/L** (reading Sony's uncollapsed per-slot `uc_StillRawFormat` at `ctx+0x53ED`/`0x53F5` & `sync+0x00D3`/`0x00E3`, plus inAsync/inSync 12-bit hooks `0x0041DF5A`/`0x0041DF9A`/`0x00445F18`/`0x00449776`, which also perform Fast Electronic Shutter `> 1/12800 s` 12-bit auto-promotion for cRAW/Lossless/JPEG/HEIF while keeping Uncompressed RAW strictly 14-bit), and **Pure JPEG** (plus opt-in 14-bit Lossless `HSB_FLAG_LOSSLESS_14BIT` and RAW+JPEG/HEIF `HSB_FLAG_ALLOW_RAW_PLUS_JPG`).
  - **Short-V Hook 8 (`0x0041062A` scoped arm + `0x00772CBA` `V_exp`/`SHR`)**: trims Shot 2..N inter-frame vertical lines strictly inside `Stage_CaptureInit` with div=2 IMX710 parity.
  - **SGC1 & stutter safeguards (Fixes A / B / C)**:
    - *Fix A*: NextCapExclusion AfterView margin trim (`0x00421092`, `10.0 ms -> 3.5 ms`), Timer 3 VD extend bypass (`0x00420B50`), native `SetBWLimit` OFF (`0x003F2CD8 -> 0x003F2D67`), and race-free DoubleEncode bypass (`0x004053F8` & `0x004050CA`);
    - *Fix B*: PreAlloc DMM retry `OS_Sleep(50 -> 2 ms)` (`0x003F3EAA`) and atomic `ReleaseLock(0x80)` missed-pulse recovery across `0x003F374E` / `0x00A0548C` / `0x003F19F6` / `0x00A05C96`;
    - *Fix C + APS-C 30 fps sleep skip*: Short-V floor tuned above worst-case SGC1 kick latency (`360` pairs = `4.90 ms` FF 12-bit, `312` pairs = `4.23 ms` APS-C 12-bit, `170` pairs = `4.92 ms` 14-bit) plus `Stage_EndRead0` `OS_Sleep(1)` skip (`0x00A0B356`).
- `hsb_ap.c`: Freestanding AArch64 AP bridge (in `appFw.so` `PH[26]`) managing `/setting/hsb.bin` persistence, STR wake reapply (`ap_hsb_on_power_on` / `ap_hsb_on_cp_ready`), App-connected auto-suppression (`hsb_remote_suppressed` polling lock-free `ap_remote_app_active()` in `ap_power_opt.c` to temporarily send `HSB_OP_SET_MODE(0)` while Creators' App / IEM / Smartphone Transfer / USB-MFi / PC Remote is connected without altering `/setting/hsb.bin`, and immediately restoring full config on disconnect), idle power gating (`ap_hsb_is_idle()`), tmpfs control (`/tmp_wbshd/hsb.req`), and SD trigger files (`PRIVATE/HSB/hsb_{on,bol2g,off}.txt`).
- `hsb_menu_hooks.c`: Freestanding AArch64 native `Shooting -> Drive Mode` menu integration compiled by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py) into `PH[28]`:
  - Activates `MID 0x0123` (`High-Speed Burst`, directly below `Drive Mode` in Group `0x05 @ 0x050FCE18`, exclusive option array `0x04019C70`, zero group-array edits or RELA moves, commit bypass at `0x050BBEC4`) with 4 localized UXC strings (`0x0204E8C8..0x0204E8CB`).

## Companion Burst Audio Sync

- [`native/custom-sounds/burst/async/cp_shutter_burst_handoff.c`](../custom-sounds/burst/async/cp_shutter_burst_handoff.c) locks continuous electronic shutter audio playback directly to CP hardware exposure-start timestamp `W(0x0143AC88)` so 20/30 fps bursts keep crisp, exposure-synchronized shutter audio.

## Verification

- Verified on-camera on ILCE-7M4 across 20 fps Full-Frame and ~29–30 fps APS-C in 12-bit cRAW, Lossless S/M/L, and Pure JPEG, including HW-exposure burst shutter sync, HEIF mode switching (`RemotePresenter 0x024506b8` safeguard), and automatic fallback to stock burst during active Creators' App / IEM / Transfer / PC Remote connections.

No Sony firmware binaries are bundled in this repository.
