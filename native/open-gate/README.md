# OpenGate & 3.5K Oversampled Video Four-Core Pure Firmware-Branch Source & Builders

Self-contained authored source, table-delta design JSONs, standalone CLI builders and exact layout manifest for **OpenGate 3:2** (`4K 3840×2560`, `5.7K 5760×3840`, `3.5K H.264/H.265 3456×2304 24/25/30/50/60p`) and **3.5K Oversampled Full-Frame 1080P HD** (`XAVC S / HS 3.5K HD 1920×1080 24/25/30/50/60p`) on Sony ILCE-7M4 (A7 IV), aligned to unified main `6.20` slim / `6.01` release.

See:
- [Method 11: OpenGate (3:2)](../../methods/11-open-gate/README.md) ([English](../../methods/11-open-gate/README.en.md)) · [IMPLEMENTATION.md](../../methods/11-open-gate/IMPLEMENTATION.md)
- [Method 12: Uncropped Full-Frame 4K 60P/50P](../../methods/12-uncropped-4k60-ff/README.md) ([English](../../methods/12-uncropped-4k60-ff/README.en.md))
- [Method 15: 3.5K Oversampled Full-Frame 1080P HD](../../methods/15-oversampled-35k-1080p/README.md) ([English](../../methods/15-oversampled-35k-1080p/README.en.md))

## Contents

- `designs/` (9 JSONs): Deterministic table/patch deltas for `DmmCfg.bin` (`dmmwb4688_v1.json`), CP SGC & sensor tables (`ogsq_v3.json`, `ogsq880_v1.json`, `og57n_v1.json`, `og57n880_v1.json`, `lcdfill_v2.json`, `stored_record.json`), and AVCAM legacy OG tables (`ogfile2560_hs_s_v2.json`, `ogfile57r300m1_v4.json`).
- `src/ap/` (25 files): Complete freestanding AP C/H/S sources (`tick_runtime.c`, `lineage_recycle.c`, `og_config.h`, `og_fw_sync.c/.h`, `movie_adapter.c/.h`, `movie_format.c/.h`, `native_menu.c/.h`, `event_bridge.c/.S`, `cp_format_trace.c`, `movie_port.c/.h`, `playback_guard.c`, `og_sys.h`, `og.h`, `og_menu.h`, plus optional diagnostic `event_log.c/.h` and `event_runtime.c/.h`). Production slim builds link `tick_runtime.c` (50 Hz background tick with zero tmpfs/file I/O, `-ffunction-sections -fdata-sections -Wl,--gc-sections`) and include:
  - Independent Movie `MR1/MR2/MR3` persistence (`/setting/og_mr_slots.dat`), zero-bounce boot/STR/MR recall, `VDF SET_YUV_MUTE (0x014d)` transition blanking, and photo-mode custom video format selection;
  - Authoritative `exposure_mode` S&Q/Timelapse guard, `system_mode==4` post-USB/playback menu fix, Fn / C1-C2 / My Menu deferred 4K FF switching fixes, and bidirectional APS-C / Super 35mm (`PRM 0x5aa`) exclusion across all 8 custom movie formats;
  - Dedicated Proxy-on OpenGate caution (`0x0204E89B` via `InhibitCautionMgr`), Picture Profile + Custom Creative Look hang fix & status prompt (`0x0204E89A`), 4K FF H.264 140M/50M bitrate support & bitrate preservation across mode switches, `5638` XAVC S 4K icon fix, and `lineage_recycle.c` retired FJ/FD/PO slot reclamation.
- `og_mpr_branch.S`, `og_cp_branch.c`, `og_cp_gates.S`, `og_cp_ddx.c`, `og_av_branch.S`:
  - **MPR**: 22 hooks (`H0..H21`, including `H17..H20` 4K FF H.264 140M/50M validation and `H21` MR FIFO slot reclamation) + `M1..M8` `comb=8` HEVC FHD 4:2:2 + optional `M9` card-speed bypass;
  - **CP**: Bank-1/2/3 permanent-RX `.rodata` gates (`0x00F31E40..0x00F32000` Bank-3), unified **hardware bad-pixel correction (`og_cp_ddx.c`)** across Legacy OG (`0x8000` BASE redirect) and `0x5002` (real-time 2×2 Bayer phase-preserving projection), native CP **SRC2 1080p/720p proxy output** for 4K FF, `3824×2152` proportional `IMYCO1` preview, non-CMD4000 & repeat-commit `0x5002` preservation, relocated RW shadow pool (`0x1141c0`, `0x114fc0`, `0x117100..0x1178bc`) clear of R356 N1WO slots, `H=375/V=4004` 24p dark-band fix, EVF/HDMI 3:2 + `27/32` tracking box, STP `slot[15]`, dual-point ClockControl guard, and 3D-grid dedup;
  - **AVCAM**: 103 synthetic descriptors (**46 HEVC / 57 AVC** profiles, including 3.5K OG 60p/50p 140M/50M), DFS `0xd80` threshold, and FF Proxy `SRC0` hooks (paired with `native/uncropped-4k60-ff/src/av/av_identity_r344_slowshutter.c` for slow-shutter DMM `0x2d9` leak prevention).
- `build_og_cp_avcam.py`: Standalone builder for `DmmCfg.bin`, `av-cam.bin` and `cpapp-b.bin` (includes unified DDX, native CP SRC2 proxy, 103 AVCAM descriptors, and CP variable LUT Gamma endpoints; pass `--no-gamma-endpoints` to keep fixed endpoints).
- `build_og_mpr.py`: Standalone builder for `libmpr.so` (22 hooks `H0..H21` + `M1..M8` `comb=8` masks + optional `M9` card-speed bypass via `--no-bypass-media-speed-check`).
- `build_og_uxc.py`: Standalone 34-language common `string_*.uxc` extender (`0x0204E890..0x0204E89B`, including `0x0204E89A`/`0x0204E89B` cautions and exact Sony `libObj.so` odd/even `h3` header encoding `(((n + 1) // 2) << 13) | n`).
- `build_hs_hd_icon_uxc.py`: Standalone `/dev/ldec` RGBA4444 patcher synthesizing the native `XAVC HS HD` playback icon (`0x020024DC`) inside `image_01_{23,32}_IPSX.uxc`.
- `reference-layout.json`: Exact AP/MPR/CP/DmmCfg/AVCAM addresses, hooks, symbol bindings, `.rela.dyn` edits and CRC ranges.

## Reproduction Commands (Using Your Own Extracted Baseline Binaries)

```powershell
# 1. Build DmmCfg.bin, av-cam.bin and cpapp-b.bin (requires zig 0.14+ and pyelftools)
python native/open-gate/build_og_cp_avcam.py `
  --input-dmm local/base/DmmCfg.bin `
  --input-av  local/base/av-cam.bin `
  --input-cp  local/base/cpapp-b.bin `
  --out-dir   output/open-gate `
  --zig       zig

# 2. Build libmpr.so (22 hooks + M1..M8 comb=8 & optional M9 card-speed bypass)
python native/open-gate/build_og_mpr.py `
  --input-mpr  local/base/libmpr.so `
  --output-mpr output/open-gate/libmpr.so `
  --zig        zig

# 3. Extend 34 common string_*.uxc language banks (0x0204E890..0x0204E89B)
python native/open-gate/build_og_uxc.py `
  --input-dir  local/base/uxc-common `
  --output-dir output/open-gate/uxc-common

# 4. Synthesize the native 'XAVC HS HD' album playback icon in image_01_{23,32}_IPSX.uxc
python native/open-gate/build_hs_hd_icon_uxc.py `
  --input-dir  local/base/uxc-images `
  --output-dir output/open-gate/uxc-images
```

AP compilation uses the freestanding sources in `src/ap/` linked to the RX/RW segments and bindings listed in `reference-layout.json`. No Sony firmware binaries are bundled in this repository.
