# Internal CinemaDNG 12-bit & Native RDC6 `.SRAW v3` RAW Video Source & PC Transcoder

Self-contained authored C / ARM Thumb-2 / AArch64 sources, standalone PC transcoder, and exact A7M4 layout manifest for **Method 23: Internal CinemaDNG 12-bit & Native RDC6 `.SRAW v3` RAW Video** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 23: Internal RAW Video (CinemaDNG & `.SRAW v3`)](../../methods/23-internal-raw-video-cinemadng-sraw/README.md) ([English](../../methods/23-internal-raw-video-cinemadng-sraw/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Upstream Attribution (Apache License 2.0)

`.SRAW v3` container binary format compatibility (`A7M4SRAW` 4096 B header, `FRM3` 64 B frame records, `A7M4INDX` EOF index, and Sony hardware `RDC6` tile decode tables) in `cdng_ap_bridge.c` and the standalone PC transcoder [`sraw_to_cdng.py`](sraw_to_cdng.py) are derived in part from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (Copyright 2026 A7 IV Video Extensions Contributors, Apache License 2.0), with modifications documented in each file's SPDX/Apache-2.0 header.

## Contents

- **Shared ABI & CP RAW Tap** (compiled into `cpapp-b.bin` by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py)):
  - `cdng_proto.h`: Shared CP/AP ABI (`576 B` CP ring at `0x01566580` + `32 B` Hook 3 telemetry at `0x015667C0`, `/dev/pcidma` ioctl `0x40185001`, AP DMM `0x81123` 96 MiB / `0x0192` 20 MiB, `32 B` `/setting/cdng_cfg.bin`, `512 B` `/tmp_wbshd/cdng_state.bin`).
  - `cdng_cp.c` & `cdng_cp_hooks.S`: 5 cold-safe CP RAW hooks (`.cdng_gates @ 0x00F31FB0..0x00F32000` + `.cp_ext_text`) covering `raw_enc_sel` (`0x00431CFC`), DMM pool promotion (`0x00A1FFE0` -> `0x04C4`/`0x043E` + `sb=2`), post-L1 `StartL2` frame publish + Mlog cache clean (`0x0043B54C`), unconditional Movie `ENC_TYPE 15 -> 16` (`B2R=ON` clean preview + TDL[2] `4352 px` SRAM guard at `0x0043AF50`), and `FORCER #2` 50p/60p unlock (`0x00A1E628`), plus `CMD 0x4000` IPC dispatch (`0x003042E8` / `0x0030C414`).
- **AP Recording Pipeline** (compiled into `appFw.so` `PH[26]`):
  - `cdng_ap_bridge.c`: Full AP recording controller supporting 2 RAW modes (**Uncompressed 12-bit CinemaDNG** for `2.3K 16:9` `24–60p` and `3.5K OG 3:2` `24/25/30/50p` [NTSC `60p` disabled under DNG -> caution `0x0204E8FE`], and **Native Sony HW RDC6 `.SRAW v3`** across all 6 resolutions: `2.3K 16:9`, `3.5K OG 3:2` up to `60p`, `S35 4.6K 16:9`, `5.8K 1.2x` PAL 50p, `7K FF 16:9`, and `7K 3:2 OG`), writing clips into `X:/SONY_RAW/CDNGxxxx/` with PCIe Gen3 x4 auto-boost/restore, `96 MiB` `0x81123` ping-pong DMM, Route B zero-copy exFAT `/dev/sda` `O_DIRECT` Linux AIO (`QD=28`, 4-chunk FIFO sub-waves, `44 MiB` reserve -> 3-slot 7K OG / 5-slot 5.8K 50p; auto-fallback to PrFILE2 on FAT32), `UPIN 0x80200` pinned-wring async DNG via [`native/usb-ssd-recording/media_common_hook.c`](../usb-ssd-recording/media_common_hook.c) (`48 MiB` reserve -> 7–8 slots, `4 KiB` `USB_PIN_AIO_MIN_BYTES`, `0x0239C0` VPG `pgMode` preservation, `O(1)` `Fsys_Open 0x206` fast-create in fresh clip dirs), dynamic 16-super-row (`~220 KiB` L2) work-stealing + `256 KiB` memcpy tiles + per-tile 4x `DC CIVAC` + CPU 0..2 pinning, zero-skip DNG padding, UPM `UPM_TSK_MSS` (`0x80920865`) / `k_psave_api` (`0x80920572`) APO inhibit & 4500 ms bounded clean power-off wait (with deferred `cdng_cp_ready` completion on Power-Off-Cancel), 64 B fast idle polling, 15 ms gyro rate-limiting, phase-predictive sleep, and immediate pack-commit futex wake.
  - `cdng_format.h` & `cdng_format.c`: CinemaDNG 1.4 / TIFF-EP 4096 B header builder (dual-illuminant calibrated Sony ILCE-7M4 pre-WB `ColorMatrix1/2` & `ForwardMatrix1/2`, Software tag `ILCE-7M4 CDNG`, shared `cdng_pack_smpte_bcd_u32()` SMPTE 12M DF minute-skip / ST 12-2 50–60p TimeCodes, per-frame EXIF/Lens/RTC).
  - `cdng_pack_neon.c`: Isolated ARM64 NEON SIMD B2R 12-bit packer (non-temporal `stnp q,q` with zero `strh` scalarization, zero LSE, 65,536-value bit-exact parity) & non-temporal streaming `cdng_memcpy_nt_neon`.
  - `cdng_audio.h` & `cdng_audio.c`: Synchronized 48 kHz 16-bit stereo BWF `.WAV` tap from ZQ ADT `0x827F0741` flow[5] embedding live camera 64-bit 48 kHz BWF `bext.TimeReferenceLow/High` and word-aligned `iXML 1.52` timecode chunk carved from `JUNK` (keeping `data` at offset 4088 and PCM at 4096 B; legacy `JUNK(3434)` preserved when TC unavailable; downconverting MI Shoe 24-bit input to 16-bit LE; `MAP_POPULATE` pre-faulted `4 MiB` SPSC ring, `256 KiB` 64-bit GPR staging batch, `2 MiB` RU-aligned slab on USB SSD, CPU 0..1 pinning).
  - `cdng_gyro.h` & `cdng_gyro.c`: 2000 Hz CP Mlog (`0x01A6167C`) VSYNC-locked hardware gyroscope logger streaming Gyroflow v1.3 `.gcsv` (`1 MiB` / `16 s` defer ring; `4 MiB` 2×2 MiB RU-aligned double-half ring on USB SSD) alongside inline `.SRAW v3` gyro records.
  - `cdng_prfile_io.h` & `cdng_daemon.c`: Sony `libInfraFsys.so` PrFILE2 single-writer contract (with `CDNG_FSYS_O_FAST_CREAT 0x200` -> `Fsys_Open 0x206` tail-cursor fast path) and standalone POSIX VFS/host-test daemon.
- **Native 4-Row Menu Integration** (compiled into `appFw.so` `PH[28]` by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py)):
  - `cdng_menu_hooks.c` & `cdng_menu_hooks.S`: Contiguous 4-row Movie-only RAW menu in `Shooting -> Image Quality/Rec` (`MID 154` RAW Video, `MID 32` Resolution [6 opts via `og_cdng_res_rows`], `MID 30` Frame Rate, `MID 72` Compression [`Uncompressed (DNG)` / `RDC6 (SRAW)`]), Pre-RAW Movie/S&Q format snapshot & restore on RAW `ON -> OFF`, RAW=ON greyed-out `MID 34` File Format UI text lock with user-commit attribution (`cdng_og_native_menu_commit_entry_hook`), full grey-out interlock, Movie REC button interception, red REC frame & STBY->REC badge, and 45 localized UXC strings (`0x0204E8D0..0x0204E8F0` & `0x0204E8F3..0x0204E8FE`, including `0x0204E8FE` 3.5K OG DNG 60p caution).
- **Host PC Transcoder**:
  - [`sraw_to_cdng.py`](sraw_to_cdng.py): Standalone pure Python + NumPy multi-core `.SRAW v3` -> CinemaDNG 1.4 transcoder (`--bits 12` or `--bits 16`, Software tag `ILCE-7M4 SRAW-to-CDNG`, exact SMPTE 12M DF minute-skip / ST 12-2 50–60p timecode parity with firmware, automatic FAT32 multi-part roll stitching, batch `SONY_RAW/CDNG*` discovery, companion `.WAV` & Gyroflow `.gcsv` export).

## PC Transcoder Usage

```powershell
# Convert a single .SRAW v3 clip (or batch-convert X:/SONY_RAW/) to 12-bit CinemaDNG + WAV + .gcsv
python native/cinemadng-raw-video/sraw_to_cdng.py X:/SONY_RAW/CDNG0001/C0001.SRAW -o ./out --bits 12
```

No Sony firmware binaries are bundled in this repository.
