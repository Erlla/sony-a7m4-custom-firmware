# OpenGate & 3.5K Oversampled Video Four-Core Pure Firmware-Branch Source & Builders

Self-contained authored source, table-delta design JSONs, standalone CLI builders and exact layout manifest for **OpenGate 3:2** (`4K 3840×2560`, `5.7K 5760×3840`, `3.5K H.264/H.265 3456×2304 24/25/30/50/60p`) and **3.5K Oversampled Full-Frame 1080P HD** (`XAVC S / HS 3.5K HD 1920×1080 24/25/30/50/60p`) on Sony ILCE-7M4 (A7 IV), aligned to unified main `7.29`.

See:
- [Method 11: OpenGate (3:2)](../../methods/11-open-gate/README.md) ([English](../../methods/11-open-gate/README.en.md)) · [IMPLEMENTATION.md](../../methods/11-open-gate/IMPLEMENTATION.md)
- [Method 12: Uncropped Full-Frame 4K 60P/50P](../../methods/12-uncropped-4k60-ff/README.md) ([English](../../methods/12-uncropped-4k60-ff/README.en.md))
- [Method 15: 3.5K Oversampled Full-Frame 1080P HD](../../methods/15-oversampled-35k-1080p/README.md) ([English](../../methods/15-oversampled-35k-1080p/README.en.md))

## Contents

- `designs/` (9 JSONs): Deterministic table/patch deltas for `DmmCfg.bin` (`dmmwb4688_v1.json`), CP SGC & sensor tables (`ogsq_v3.json`, `ogsq880_v1.json`, `og57n_v1.json`, `og57n880_v1.json`, `lcdfill_v2.json`, `stored_record.json`), and AVCAM legacy OG tables (`ogfile2560_hs_s_v2.json`, `ogfile57r300m1_v4.json`).
- `src/ap/` (24 files): Complete freestanding AP C/H/S sources (`og_config.h`, `og_fw_sync.c/.h`, `movie_adapter.c/.h`, `movie_format.c/.h`, `native_menu.c/.h`, `native_backend.c/.h`, `event_bridge.c/.S`, `event_log.c/.h`, `event_runtime.c/.h`, `cp_format_trace.c`, `movie_port.c/.h`, `playback_guard.c`, `og_sys.h`, `og.h`, `og_menu.h`) — including independent Movie `MR1/MR2/MR3` persistence (`/setting/og_mr_slots.dat`), zero-bounce boot/STR/MR recall, `VDF SET_YUV_MUTE (0x014d)` transition blanking, authoritative `exposure_mode` S&Q/Timelapse guard, `system_mode==4` post-USB/playback menu fix (`AD_DEFERRED_COMPLETE`), and bidirectional APS-C / Super 35mm (`PRM 0x5aa`) exclusion across all 8 custom movie formats (`5638/5639` + `5641..5646`) while leaving stock movie, stills and S&Q/Timelapse unrestricted.
- `og_mpr_branch.S`, `og_cp_branch.c`, `og_cp_gates.S`, `og_av_branch.S`: MPR (17 hooks + `comb=8` HEVC 1080p 4:2:2), CP (Bank-1 & Bank-2 permanent-RX gates, `H=375/V=4004` 24p dark-band fix, IRQ-save `drec` shadow cache, EVF/HDMI 3:2 + `27/32` tracking box, 2-stripe/4-stripe STP `slot[15]`, dual-point `0x449274`/`0x44e392` ClockControl guard, cold-boot-safe 3D-grid dedup), and AVCAM (93 synthetic descriptors, 40 HEVC / 53 AVC profiles, DFS `0xd80` threshold, FF Proxy `SRC0`) pure-branch sources.
- `build_og_cp_avcam.py`: Standalone builder for `DmmCfg.bin`, `av-cam.bin` and `cpapp-b.bin` (includes in-place CP variable LUT Gamma endpoint replacement from `native/custom-lut/gamma-endpoints/cp_gamma_endpoints.c`; pass `--no-gamma-endpoints` to keep fixed endpoints).
- `build_og_mpr.py`: Standalone builder for `libmpr.so` (17 hooks + `M1..M8` `comb=8` masks + `M9` card-speed bypass, optional via `--no-bypass-media-speed-check`).
- `build_og_uxc.py`: Standalone 34-language common `string_*.uxc` extender (`0x0204E890..0x0204E899`).
- `build_hs_hd_icon_uxc.py`: Standalone `/dev/ldec` RGBA4444 patcher synthesizing the native `XAVC HS HD` playback icon (`0x020024DC`) inside `image_01_{23,32}_IPSX.uxc`.
- `reference-layout.json`: Exact AP/MPR/CP/DmmCfg/AVCAM addresses, hooks, symbol bindings, `.rela.dyn` edits and CRC ranges.

## Reproduction Commands (Using Your Own Extracted Baseline Binaries)

```powershell
# 1. Build DmmCfg.bin, av-cam.bin and cpapp-b.bin (requires zig 0.14+ and pyelftools; includes CP variable LUT Gamma endpoints, pass --no-gamma-endpoints to omit)
python native/open-gate/build_og_cp_avcam.py `
  --input-dmm local/base/DmmCfg.bin `
  --input-av  local/base/av-cam.bin `
  --input-cp  local/base/cpapp-b.bin `
  --out-dir   output/open-gate `
  --zig       zig

# 2. Build libmpr.so (includes M1..M8 comb=8 & M9 card-speed bypass; pass --no-bypass-media-speed-check to keep stock speed checks)
python native/open-gate/build_og_mpr.py `
  --input-mpr  local/base/libmpr.so `
  --output-mpr output/open-gate/libmpr.so `
  --zig        zig

# 3. Extend 34 common string_*.uxc language banks (0x0204E890..0x0204E899)
python native/open-gate/build_og_uxc.py `
  --input-dir  local/base/uxc-common `
  --output-dir output/open-gate/uxc-common

# 4. Synthesize the native 'XAVC HS HD' album playback icon in image_01_{23,32}_IPSX.uxc
python native/open-gate/build_hs_hd_icon_uxc.py `
  --input-dir  local/base/uxc-images `
  --output-dir output/open-gate/uxc-images
```

AP compilation uses the freestanding sources in `src/ap/` linked to the RX/RW segments and bindings listed in `reference-layout.json`. No Sony firmware binaries are bundled in this repository.
