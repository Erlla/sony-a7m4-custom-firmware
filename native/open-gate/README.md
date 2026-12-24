# OpenGate, 3.5K/5.8K Oversampled Video & Native 3D-LUT Four-Core Pure Firmware-Branch Source & Builders

Self-contained authored source, table-delta design JSONs, standalone CLI builders and exact layout manifest for **OpenGate 3:2** (`XAVC S 4K OG` `3840×2560`, `XAVC S 5.7K OG` `5760×3840`, `XAVC HS / S 3.5K OG` `3456×2304 24/25/30/50/60p`), **3.5K Oversampled Full-Frame 1080P HD** (`XAVC S / HS 3.5K->HD`), **Native 17³ VFX MLUT 3D-LUT** (`.cube` import / Log Shooting / Display LUT / `PPLUT1..4` / Album Playback), **5.8K Oversampled PAL 50p** (`0x0882` SplitEE `XAVC HS 5.8K->4K` & `XAVC S-I 5.8K->HD`), and **In-Camera LCD Display Color Calibration** (`VPH P1`) on Sony ILCE-7M4 (A7 IV).

See:
- [Method 11: OpenGate (3:2)](../../methods/11-open-gate/README.md) ([English](../../methods/11-open-gate/README.en.md)) · [IMPLEMENTATION.md](../../methods/11-open-gate/IMPLEMENTATION.md)
- [Method 12: Uncropped Full-Frame 4K 60P/50P](../../methods/12-uncropped-4k60-ff/README.md) ([English](../../methods/12-uncropped-4k60-ff/README.en.md))
- [Method 15: 3.5K Oversampled Full-Frame 1080P HD](../../methods/15-oversampled-35k-1080p/README.md) ([English](../../methods/15-oversampled-35k-1080p/README.en.md))
- [Method 16: Native 17³ VFX MLUT 3D-LUT](../../methods/16-native-3d-lut/README.md) ([English](../../methods/16-native-3d-lut/README.en.md))
- [Method 17: 5.8K Oversampled PAL 50p (4K & 1080P)](../../methods/17-oversampled-58k-pal50p/README.md) ([English](../../methods/17-oversampled-58k-pal50p/README.en.md))
- [Method 18: In-Camera LCD Display Color Calibration](../../methods/18-display-color-calibration/README.md) ([English](../../methods/18-display-color-calibration/README.en.md)) · [DCAL Native Source](../display-color-calibration/README.md)
- [Method 19: External USB-C SSD Recording](../../methods/19-usb-ssd-recording/README.md) ([English](../../methods/19-usb-ssd-recording/README.en.md)) · [USB SSD Native Source](../usb-ssd-recording/README.md)
- [Method 20: Real-Time Exposure Waveform V2 & Histogram Level Overlay](../../methods/20-exposure-waveform-v2/README.md) ([English](../../methods/20-exposure-waveform-v2/README.en.md)) · [Waveform V2 Native Source](../exposure-waveform-v2/README.md)

## Contents

- `designs/` (9 JSONs): Deterministic table/patch deltas for `DmmCfg.bin` (`dmmwb4688_v1.json`), CP SGC & sensor tables (`ogsq_v3.json`, `ogsq880_v1.json`, `og57n_v1.json`, `og57n880_v1.json`, `lcdfill_v2.json`, `stored_record.json`), and AVCAM legacy OG tables (`ogfile2560_hs_s_v2.json`, `ogfile57r300m1_v4.json`).
- `src/ap/` (29 files): Complete freestanding AP C/H/S sources (`ap_common_util.h`, `ap_media_dual_paths.c`, `ap_media_dual_paths_stub.S`, `ap_lut_uipc.c`, `tick_runtime.c`, `lineage_recycle.c`, `og_config.h`, `og_fw_sync.c/.h`, `movie_adapter.c/.h`, `movie_format.c/.h`, `native_menu.c/.h`, `event_bridge.c/.S`, `cp_format_trace.c`, `movie_port.c/.h`, `playback_guard.c`, `og_sys.h`, `og.h`, `og_menu.h`, plus optional diagnostic `event_log.c/.h` and `event_runtime.c/.h`). Production lean builds link `tick_runtime.c` (50 Hz background tick with zero tmpfs/file I/O, `-ffunction-sections -fdata-sections -Wl,--gc-sections`) and include:
  - Native 17³ 3D-LUT UIPC bridge (`ap_lut_uipc.c`), S-Log3 Base ISO 800 & PP/CL/DRO/ISO cache+restore across Log Shooting / `PPLUT1..4` / unconditional MR recall sync, Album Playback 3D-LUT sync (`ap_pblut_sync` / `ap_pblut_force_off` / `ap_pblut_on_pb_start` in `playback_guard.c`), `/log/lut` 500 MiB storage + single-slot delete cleanup (`0x3527420`), Color/Tone Page 21 reorganization, `Select LUT` Fn/Custom Key binding, stock inhibit-reason caution routing (`0x01C0EC78`) when Custom Creative Look is disabled by Picture Profile or Log Shooting, and **Still-Photo 4-Dial (Front Dial, Rear Dial L, Rear Dial R, Control Wheel) Custom Creative Look** (`0x03F450C8` `menu_type 0x0a/0x0b` + `execute_dial_function` hooks `0x01BE803C` / `0x01BE81EC` → `ap_dial_exec_custcl`);
  - **Dual-path SD (`kind=3`) + CFexpress Type A (`kind=9`) scanner/importer** (`ap_media_dual_paths.c`, `ap_media_dual_paths_stub.S`, shared helpers in `ap_common_util.h`) for Custom Creative Look (CLOOK), Native 3D-LUT (LUT), and Custom Sound (SOUND), plus deferred CSND cold-boot initialization (`csnd_ensure_cold_init`, `0x08f98228`/`0x08f938b8`, `+0x74 -> 0x1086`);
  - **PTP `RemotePresenter` MenuDB filter** (`og_remote_presenter_is_menu_supported_hook @ 0x024506b8` in `event_bridge.S`): filters all 12 custom-repurposed MenuDB leaves out of Sony's PTP `RemotePresenter::is_menu_supported` (zero in-camera MenuDB UI callers), preventing PTP `0xD203`/`0xD252` `set_data_enum<u8, 4u>` overflow when switching Still Format to HEIF;
  - **STR Suspend / Boot / Resume lifecycle hooks** (`0x34b84dc`, `0x317ac44`, `0x34ba614`, `0x34ba54c` in `event_bridge.c` + `og_cp_sync_reply_observed` in `event_bridge.S`), plus VDF `0x014b` aspect refresh preservation across `Menu -> LiveView` exit transitions in `4KFF -> 4KOG` (`movie_adapter.c`);
  - Synchronous `ap_infra_exec_wait (0x035ED6E0)` serialization hooks (`0x035ED798` `port_infra_sync_enter` / `0x035ED8E4` `port_infra_sync_exit` + `.bss og_infra_sync_mtx` in `event_bridge.S`) eliminating the stock RB-tree `0x8A99AE0` AB-BA promise-steal deadlock on concurrent `CMD 0x4000` calls;
  - `0x0882` 5.8K PAL 50p wire hooks (`MID 34` 23 rows: `5650`/`5651`), dedicated NTSC switch-to-PAL caution (`0x0204E89E`), Movie-dial wire gating, Photo-mode pre-selection, and `og_cdng_res_rows[6]` (`MID 32` aliases `5652`/`5653`) live disable/caution wiring (`native_menu.c`, `movie_port.c`);
  - Independent Movie `MR1/MR2/MR3` & SD Card `M1–M4` persistence (`/setting/og_mr_slots.dat`, `0x26ae568 port_og_save_expand_mr`), independent carrier bitrate & FPS slots (`ad_s4k_fps_slots` / `ad_s4k_qual_slots` / `ad_shd_qual_slots`), forced VDF layout refresh on `4K/5.7K OG → non-OG` exit, Photo Direct Rec deferred OGCP retirement (`ad_mpr_entered`), cold-boot/STR 2-stage LCD VDF 3:2 aspect refresh, bidirectional `VDF SET_YUV_MUTE (0x014d)` transition blanking, CP-level HD park (`og_fw_cp_hd_park`) for clean PAL `MR3 (4K OG 25p) <-> AUTO (Stock 4K 25p)` transitions, event-driven DCAL wake (`ap_dcal_on_power_on` / `ap_dcal_on_cp_ready` / `ap_dcal_on_cp_alive`), and custom sound STR reclaim & fast boot startup (`0x8fb0c00`/`0x8fb0710`/`0x8fb4e28`/`0x8fb25ac`);
  - Authoritative `exposure_mode` S&Q/Timelapse guard, `system_mode==4` post-USB/playback menu fix, Fn / C1-C2 / My Menu deferred 4K FF switching fixes, bidirectional APS-C / Super 35mm (`PRM 0x5aa`) exclusion across all 10 custom movie formats, dedicated Proxy-on OpenGate caution (`0x0204E89B`), 4K FF H.264 140M/50M bitrate support, `5638` XAVC S 4K icon fix, and `lineage_recycle.c` retired FJ/FD/PO slot reclamation.
- `og_mpr_branch.S`, `og_cp_branch.c`, `og_cp_gates.S`, `og_cp_ddx.c`, `og_av_branch.S`, plus CP Extension (`cp_ext_boot.S`, `vfx_mlut.c`, `vfx_mlut_hooks.S`, `hs58k_catalog.c/.h`, `hs58k_hooks.S`, `hs58k_splitee.c/.h`, `hs58k_pipeline.c`, `hs58k_pipeline_hooks.S` — ported from `xcsilent/a7iv-video-extensions` under Apache-2.0 — plus `autoreview_cl.c/.S`, `../display-color-calibration/dcal_cp.c/.S`, `../exposure-waveform-v2/wfm2_cp.c/.S`, and optional HSB / CinemaDNG CP extensions):
  - **MPR**: 22 hooks (`H0..H21`, including `H8..H10` unconditional `3456/3504` [& `1920` in `H9`] width mapping so `3.5K OG` S/HS & `3.5K HS HD 4:2:2` clips play back cleanly in Photo mode and any Movie format, `H17..H20` 4K FF H.264 140M/50M validation, and `H21` MR FIFO slot reclamation) + `M1..M8` `comb=8` HEVC FHD 4:2:2 + optional `M9` card-speed bypass;
  - **CP**: Soft-float (`-mcpu=cortex_a9-neon-vfp3 -mfloat-abi=soft`) with 8-byte SP alignment across all stubs; Bank-1/2/3 permanent-RX `.rodata` gates (`0x00F31E40..0x00F32000` Bank-3); unified **hardware bad-pixel correction (`og_cp_ddx.c`)** + 5.8K 1:1 SplitEE DDX; **4K FF slow-shutter `< 1/25s` guard** (`0x10e66c -> 0x10ff40`); **5.7K OG S-Log3 / 3D-LUT DMM Pool `0xaa`** (`8 × 28.875 MB`) + HSB Pool `0x0b`/`0x0c` expansion (`key=1578` end `0x3f84`); **CP Extension** (`.boot_entry @ 0x1086D4`, `.stream @ 0x02AF8000` RX) running **Native 17³ VFX MLUT 3D-LUT** (blocking `loc_mtx` `0x00549D64`, `PP=OFF` hard bypass gate, single-writer DMA counters, **4KFF S/HS Log Shooting + Display LUT split** via `k60_4kff_apply_4slot` / `k60_4kff_tcalc_patch` & `og_proxy_frame` routing `IMYCO0` to pure S-Log3 `3840×2160` SRC1 and `IMYCO1` LCD/EVF to LUT-applied `1920×1080` SRC2, and **VEF Album Playback 3D-LUT** isolation + Colorbar `0x0167` bypass `0x001A3812` + EI-gain `+0x31C=0x7FFF` upper clip), **`0x0882` 5.8K PAL 50p SplitEE** (`og_hot_memid` chained to `0x431890` for exact `1920×1080` `XAVC S-I 5.8K->HD`, zero-SP-delta `k60_full_format_copy_1 @ 0x007d50fa` using CP BSS slot `0x015667E0`, and unconditional tail-call `k60_stream_select @ 0x00a1e48e -> 0x0042feb5` preserving original SP/r7/LR for R356 Gate 8), **Auto Review (PreReview) Custom Creative Look** (`autoreview_cl.c/.S`, hooks `0x0079d918` + `0x0022325c`), **Real-Time Exposure Waveform V2 OPD collector** (`../exposure-waveform-v2/wfm2_cp.c/.S`), and unified `CMD 0x4000` chain (`hsb -> cdng -> dcal_tramp -> og_gate`); native CP **SRC2 1080p/720p proxy output**; `3824×2152` proportional `IMYCO1` preview; `0x00D3458C` bits[10:8] `0x700` live-mode gate & post-sleep ClockControl guard (`0x449274`/`0x44E392`); `H=375/V=4004` 24p dark-band fix; EVF/HDMI 3:2 + `27/32` tracking box; STP `slot[15]`; and 3D-grid dedup;
  - **AVCAM**: 103 synthetic descriptors (**46 HEVC / 57 AVC** profiles, including 3.5K OG 60p/50p 140M/50M), DFS `0xd80` threshold, and FF Proxy `SRC0` hooks (paired with `native/uncropped-4k60-ff/src/av/av_identity_r344_slowshutter.c` for slow-shutter DMM `0x2d9` leak prevention).
- `build_og_cp_avcam.py`: Standalone builder for `DmmCfg.bin` (Pool `0x0b`/`0x0c` + Pool `0xaa`), `av-cam.bin`, and `cpapp-b.bin` (pass `--no-gamma-endpoints` / `--no-cp-ext` / `--no-shutter-burst` / `--no-autoreview-cl` / `--no-wfm2` / `--no-hsb` / `--no-cdng` to omit optional layers).
- `build_og_mpr.py`: Standalone builder for `libmpr.so` (22 hooks `H0..H21` + `M1..M8` `comb=8` masks + optional `M9` card-speed bypass via `--no-bypass-media-speed-check`).
- `build_og_uxc.py`: Standalone 34-language common `string_*.uxc` extender (`0x0204E890..0x0204E8A4`, including Movie Format labels `XAVC S 4K OG`, `XAVC S 5.7K OG`, `XAVC HS / S 3.5K OG`, `XAVC S / HS 3.5K->HD`, `XAVC HS 5.8K->4K`, `XAVC S-I 5.8K->HD`, cautions `0x0204E89A/B/E`, LCD Calibration menu `0x0204E89F..0x0204E8A4`, and exact Sony `libObj.so` odd/even `h3` header encoding `(((n + 1) // 2) << 13) | n`).
- `build_hs_hd_icon_uxc.py`: Standalone `/dev/ldec` RGBA4444 patcher synthesizing the native `XAVC HS HD` playback icon (`0x020024DC`) inside `image_01_{23,32}_IPSX.uxc` (using exact `h3 & 0x1FFF` header decoding).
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

# 3. Extend 34 common string_*.uxc language banks (0x0204E890..0x0204E89E)
python native/open-gate/build_og_uxc.py `
  --input-dir  local/base/uxc-common `
  --output-dir output/open-gate/uxc-common

# 4. Synthesize the native 'XAVC HS HD' album playback icon in image_01_{23,32}_IPSX.uxc
python native/open-gate/build_hs_hd_icon_uxc.py `
  --input-dir  local/base/uxc-images `
  --output-dir output/open-gate/uxc-images
```

AP compilation uses the freestanding sources in `src/ap/` linked to the RX/RW segments and bindings listed in `reference-layout.json`. No Sony firmware binaries are bundled in this repository.
