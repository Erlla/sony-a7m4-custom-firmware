# OpenGate Four-Core Pure Firmware-Branch Native Source & Builders

Self-contained authored source, table-delta design JSONs, standalone CLI builders and exact layout manifest for **OpenGate (4K `3840×2560` & 5.7K `5760×3840`, NTSC 24p & PAL 25p)** on Sony ILCE-7M4 (A7 IV). See [methods/11-open-gate/README.md](../../methods/11-open-gate/README.md) ([English](../../methods/11-open-gate/README.en.md)) and [methods/11-open-gate/IMPLEMENTATION.md](../../methods/11-open-gate/IMPLEMENTATION.md).

## Contents

- `designs/` (9 JSONs): Deterministic table/patch deltas for `DmmCfg.bin` (`dmmwb4688_v1.json`), CP SGC & sensor tables (`ogsq_v3.json`, `ogsq880_v1.json`, `og57n_v1.json`, `og57n880_v1.json`, `lcdfill_v2.json`, `stored_record.json`), and AVCAM 58-descriptor / 58-profile tables (`ogfile2560_hs_s_v2.json`, `ogfile57r300m1_v4.json`).
- `src/ap/` (24 files): Complete freestanding AP C/H/S sources (`og_config.h`, `og_fw_sync.c/.h`, `movie_adapter.c/.h`, `movie_format.c/.h`, `native_menu.c/.h`, `native_backend.c/.h`, `event_bridge.c/.S`, `event_log.c/.h`, `event_runtime.c/.h`, `cp_format_trace.c`, `movie_port.c/.h`, `playback_guard.c`, `og_sys.h`, `og.h`, `og_menu.h`).
- `og_mpr_branch.S`, `og_cp_branch.c`, `og_cp_gates.S`, `og_av_branch.S`: MPR, CP and AVCAM pure-branch sources.
- `build_og_cp_avcam.py`: Standalone builder for `DmmCfg.bin`, `av-cam.bin` and `cpapp-b.bin` from your locally extracted inputs.
- `build_og_mpr.py`: Standalone builder for `libmpr.so` (12 single-instruction hooks + `0x4F01/0x4F02` control API).
- `build_og_uxc.py`: Standalone 34-language common `string_*.uxc` extender (`0x0204E890..0x0204E895`).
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

# 2. Build libmpr.so
python native/open-gate/build_og_mpr.py `
  --input-mpr  local/base/libmpr.so `
  --output-mpr output/open-gate/libmpr.so `
  --zig        zig

# 3. Extend 34 common string_*.uxc language banks
python native/open-gate/build_og_uxc.py `
  --input-dir  local/base/uxc-common `
  --output-dir output/open-gate/uxc-common
```

AP compilation uses the freestanding sources in `src/ap/` linked to the RX/RW segments and bindings listed in `reference-layout.json`. No Sony firmware binaries are bundled in this repository.
