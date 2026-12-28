# Uncropped Full-Frame 4K 60P / 50P Native Source & Builders

Self-contained authored source across all five modified binaries (`appFw.so`, `libmpr.so`, `libInfraAvbbc.so`, `cpapp-b.bin`, `av-cam.bin`), plus standalone CLI builders for the 34 `string_*_f.uxc` language banks and R357 `libmpr.so`, and an exact `reference-layout.json` manifest. See [methods/12-uncropped-4k60-ff/README.md](../../methods/12-uncropped-4k60-ff/README.md) ([English](../../methods/12-uncropped-4k60-ff/README.en.md)) and [methods/12-uncropped-4k60-ff/IMPLEMENTATION.md](../../methods/12-uncropped-4k60-ff/IMPLEMENTATION.md).

## Contents

- `src/ap/`: `ack.h`, `r359_ap_ack.c`, `ap_ack.S`, `direct_rec_4kff_ap.c` (dual-codec `0x1606`/`0x1607`, bitrate preservation across mode switches via `r359_target_rec60`, expanded H.264 140M/50M bitrates, Still-dial Photo Direct REC 4KFF -> `0x5002` state machine with `drec_ue_check_file7_hook` `0x0A` mask unblock in `Stage 1C PH[28]`, S&Q 4KFF support paired with `../open-gate/src/ap/sq_custom_ap.c` and CP R356 Gate `0x10`/`0x11` patch, Fn/C1-C2/My Menu deferred commit handling, lock-free race/REC guards, `dlsym@plt` cold-boot resolution, zero crop-flash, `5638` XAVC S 4K icon, red REC border, pinned `r357_menu34_array @ 0x9382de0`, paired with `../open-gate/src/ap/lineage_recycle.c` for FJ/FD/PO slot reclamation).
- `src/mpr/`: `mpr_r357.S` + standalone `build_ff_mpr.py` (paired with `../open-gate/og_mpr_branch.S` `H17..H21` admitting all 10 AVC/HEVC 60P/50P profiles including H.264 140M/50M + MR FIFO reclamation).
- `src/infra/`: `ack.h`, `infra_ack.c`, `infra_ack.S` (`libInfraAvbbc.so` private ACK dispatcher with lazy `dlsym` lookup of `codex_mpr_3504_record_v1_1416`).
- `src/cp/`: `identity.h`, `irq.h`, `owner.h`, `r353_diag.h`, `r353_entry.S`, `r353_irq.c`, `r353_owner.c`, `r353_cp_delivery.S`, `r353_identity_entry.S`, `r353_identity.c`, `r353_mode_patch.S`, `r355_upm_patch.S`, `r356_cp_delivery.c` (`0x5002` `3504×2336` full-frame SGC guard, unified STBY/REC `0x5002`, `3824×2152` proportional `IMYCO1` preview, native CP **SRC2 1080p/720p proxy**, Log Shooting + Display LUT `IMYCO1 -> SRC2` split in `../open-gate/vfx_mlut.c`, unconditional tail-call `k60_stream_select` Gate 8 provenance in `../open-gate/hs58k_pipeline_hooks.S`, unified `0x5002` DDX bad-pixel projection in `../open-gate/og_cp_ddx.c`, `DST`/`VFX` unwritten-frame abort, REC-stop skip, DMM hold protection, Active EIS UPM parity).
- `src/av/`: `ack.h`, `av_identity.c`, `av_identity_r344_slowshutter.c` (slow-shutter `SS=1/30` slot ownership & DMM `0x2d9` leak guard), `av_identity.S`, `av_identity_base.S`, paired with Hooks 6–9 in [`../open-gate/og_av_branch.S`](../open-gate/og_av_branch.S).
- `build_ff_menu_uxc.py`: Standalone zero-dependency generator writing titles `0x021C6E00` (`XAVC S 4K FF`) and `0x021C6E01` (`XAVC HS 4K FF`) into your 34 locally extracted `string_*_f.uxc` banks (`flags=8` and `flags=15`).
- `reference-layout.json`: Exact addresses, hooks, ELF segments, PRM IDs, CRC ranges and 10-profile table.

## Standalone Builder Commands

```powershell
# 1. Patch all 34 string_*_f.uxc menu language banks from your official 6.02 backup
python native/uncropped-4k60-ff/build_ff_menu_uxc.py `
  --input-dir  local/base/uxc-f `
  --output-dir output/ff-4k60/uxc-f

# 2. Build R357 Dual-Codec libmpr.so (requires zig 0.14+ and pyelftools)
python native/uncropped-4k60-ff/build_ff_mpr.py `
  --input-mpr  local/base/libmpr.so `
  --output-mpr output/ff-4k60/libmpr.so `
  --zig        zig
```

For `av-cam.bin` (`src/av/`), generate `free23_native.S` from your local `av-cam.bin` at the three stock ranges listed in `reference-layout.json` (`0x2713CC..0x2714D8`, `0x2710EC..0x2711B4`, `0x90E38..0x910BC`), compile `av_identity_r344_slowshutter.c` with `av_identity.S` using Zig AArch64 freestanding (preventing slow-shutter `SS=1/30` DMM `0x2d9` leaks), and apply [`../open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py). No Sony firmware binaries are bundled here.
