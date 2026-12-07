# Uncropped Full-Frame 4K 60P / 50P Native Source & Builders

Self-contained authored source across all five modified binaries (`appFw.so`, `libmpr.so`, `libInfraAvbbc.so`, `cpapp-b.bin`, `av-cam.bin`), plus standalone CLI builders for the 34 `string_*_f.uxc` language banks and R357 `libmpr.so`, and an exact `reference-layout.json` manifest. See [methods/12-uncropped-4k60-ff/README.md](../../methods/12-uncropped-4k60-ff/README.md) ([English](../../methods/12-uncropped-4k60-ff/README.en.md)) and [methods/12-uncropped-4k60-ff/IMPLEMENTATION.md](../../methods/12-uncropped-4k60-ff/IMPLEMENTATION.md).

## Contents

- `src/ap/`: `ack.h`, `r359_ap_ack.c`, `ap_ack.S` (R357–R359 dual-codec `0x1606`/`0x1607`, direct switch, lock-free race/REC guards, `dlsym@plt` cold-boot fix, zero crop-flash, red REC border, `NR_BEFORE_MISMATCH` fix).
- `src/mpr/`: `mpr_r357.S` + standalone `build_ff_mpr.py` (4 validation gates admitting all 7 AVC/HEVC 60P/50P profiles across NTSC/PAL + 2 R353 `-95` NOPs).
- `src/infra/`: `ack.h`, `infra_ack.c`, `infra_ack.S` (R333 `libInfraAvbbc.so` private ACK dispatcher with lazy `dlsym` lookup of `codex_mpr_3504_record_v1_1416`).
- `src/cp/`: `identity.h`, `irq.h`, `owner.h`, `r353_diag.h`, `r353_entry.S`, `r353_irq.c`, `r353_owner.c`, `r353_cp_delivery.S`, `r353_identity_entry.S`, `r353_identity.c`, `r353_mode_patch.S`, `r355_upm_patch.S`, `r356_cp_delivery.c` (`0x5002` `3504×2336` full-frame SGC guard, `IMYCO1` 16-px margin, `DST`/`VFX` unwritten-frame abort, REC-stop skip, DMM hold protection, Active EIS UPM parity).
- `src/av/`: `ack.h`, `av_identity.c`, `av_identity.S`, `av_identity_base.S` (R344 LIRO RTOS CPU-locked frame-identity table), paired with Hooks 6–9 in [`../open-gate/og_av_branch.S`](../open-gate/og_av_branch.S) (7.00 Real Proxy `SRC0` hooks routing `3824×2160 → 720p/1080p` via pool `0x487`).
- `build_ff_menu_uxc.py`: Standalone zero-dependency generator writing both `0x021C6E00` (`XAVC S 4K 60/50P FF`) and `0x021C6E01` (`XAVC HS 4K 60/50P FF`) into your 34 locally extracted `string_*_f.uxc` banks (`flags=8` and `flags=15`).
- `reference-layout.json`: Exact addresses, hooks, ELF segments, PRM IDs, CRC ranges and profile tables.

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

For `av-cam.bin` (`src/av/`), generate `free23_native.S` from your local `av-cam.bin` at the three stock ranges listed in `reference-layout.json` (`0x2713CC..0x2714D8`, `0x2710EC..0x2711B4`, `0x90E38..0x910BC`), then compile with Zig AArch64 freestanding and apply Hooks 6–9 via [`../open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) for real 720p/1080p Proxy support. No Sony firmware binaries are bundled here.
