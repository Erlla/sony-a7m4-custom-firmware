# External USB-C SSD Recording (Stage 1A / 1B / 1C + UASP Kernel Module) Source & Builders

Self-contained authored C / ARM64 assembly sources, standalone CLI builders, and exact layout manifest for **Method 19: External USB-C SSD Recording** on Sony ILCE-7M4 (A7 IV). `build_usb_ssd_ap_uxc.py` also co-hosts Stage 1C `appFw.so` `PH[28..29]` (expanded 256 KiB `PH[28]` @ `0x09400000`, `PH[29]` @ `0x09440000`) native menu/runtime integration and shared UXC string banks for [Method 20: Waveform V2 & Level on Histogram](../exposure-waveform-v2/README.md), [Method 22: High-Speed Continuous Burst](../high-speed-burst/README.md), [Method 23: Internal CinemaDNG & `.SRAW v3` RAW Video](../cinemadng-raw-video/README.md), [Method 25: 5-Profile Custom Log](../arri-red-custom-log/README.md), [Method 26: Double Exposure](../double-exposure/README.md), [Method 27: Third-Party Lens WB](../third-party-lens-wb/README.md), [Method 28: Bulb Timer](../bulb-timer/README.md), [Method 30: 3.5mm LTC Timecode Jam-Sync](../ltc-timecode-jam-sync/README.md), [Method 31: Shutter Angle](../../methods/31-shutter-angle/README.en.md) ([`shutter_angle_ap.S`](../shutter-angle/shutter_angle_ap.S)), [Method 32: BIG6 Home Screen](../../methods/32-big6-home/README.en.md) ([`big6_home_ap.S`](../big6-home/big6_home_ap.S)), [Method 33: Frame Guides](../../methods/33-frame-guides/README.en.md) ([`frame_guides_ap.c`](../frame-guides/frame_guides_ap.c)), [Method 34: Cine EI / Cine EI Quick](../cine-ei/README.md) ([`cine_ei_ap.c`](../cine-ei/cine_ei_ap.c)), [Methods 35–36: 3.2K 100p & S35 4K 3:2](../open-gate/README.md) ([`k32_100p_ap.c`](../open-gate/src/ap/k32_100p_ap.c)), S&Q custom format slot policy ([`sq_custom_ap.c`](../open-gate/src/ap/sq_custom_ap.c)), and Still-dial Photo Direct REC 4KFF ([`direct_rec_4kff_ap.c`](../uncropped-4k60-ff/src/ap/direct_rec_4kff_ap.c)).

See:
- [Method 19: External USB-C SSD Recording](../../methods/19-usb-ssd-recording/README.md) ([English](../../methods/19-usb-ssd-recording/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `usb_ssd_proto.h`: Shared cross-process ABI (`64 B` `/setting/usb_ssd.bin` persistent config + `512 B` `/tmp_wbshd/usb_ssd_state.bin` `mmap` state & command mailbox, `USB_SSD_FLAG_HW_DISCONNECTED` hot-unplug flag, zero pointers, `-mgeneral-regs-only` safe).
- `build_uas_kmod.py` (**UASP Kernel Module Builder**, no binary `.ko` bundled): Reproducible CLI builder and 8-gate binary/ABI auditor for `/usr/kmod/uas.ko` targeting Sony `4.9.337-scel` (`cxd90057_fpu_set_defconfig`). Stages two read-only patches against a user-supplied Sony GPL kernel tree: removes the reverted `0x0bda:0x9210` RTL9210B blacklist entry in `unusual_uas.h` and configures `uas_host_template.max_sectors = 2048` (`1024 KiB`) + `.use_clustering = ENABLE_CLUSTERING` (`64 KiB` SG segments) to stay inside A7M4 `xhci-hcd.ko`'s 2-segment stream rings (509 free TRBs) and non-coherent 384 KiB ARM64 `atomic_pool`. Verifies 54/54 shipping kernel struct offsets, zero ARMv8.1 LSE, zero FP/NEON, and zero `R_AARCH64_ADR_PREL_PG_HI21` erratum-843419 relocations.
- `usb_ssd_daemon.c` & `build_usb_ssd_daemon.py` (**Stage 1A**): Static AArch64 Cortex-A53 hotplug & Type-C host daemon (`/usr/ssh/usb_ssd_daemon`). Drives Sony's `beets` Type-C PD/DRP controller (`CC1`/`CC2` 10 Gbps orientation), `dwc3` host/device role switching (`f10c0000.usb`), auto-loads `/usr/kmod/uas.ko` (32-stream UASP at `1024 KiB`) with automatic BOT `4096 KiB` fallback, waits cancelably for `/sys/block/sda/queue/*` readiness (aborting cleanly on VBUS drop) before tuning `nr_requests=128`, `rq_affinity=1`, and `noop` scheduler, uses an ARMv8.0 LL/SC cross-process seqlock (with 100 ms stalled-odd CAS recovery) + shared `FUTEX_WAIT`/`FUTEX_WAKE` on `st->cmd_seq` (OFF 1/60 Hz with 0 `fusb` I/O, WAITING 25 Hz / 40 ms, READY 5 Hz, `<1 ms` wake), enforces a 128 KiB log cap and supports `--no-log` (`-DUSB_SSD_NO_LOG`) silent release builds, performs bounded 1x 480 Mbps USB 2.0 auto-retrain before mount, signals `USB_SSD_FLAG_HW_DISCONNECTED` on physical pull, and cleanly quiesces across Warm Suspend/Resume.
- `media_common_hook.c`, `media_detect_hook.c` & `build_usb_ssd_media.py` (**Stage 1B**):
  - `libInfraMediaCommon.so`: Freestanding PIC AArch64 hooks (`mcmn_drv_rm_mount/open/reject` plus `mcmn_drv_default_updatepginfo_write @ 0x0239c0` preserving `dev+0x67c` `pgMode` on owned USB-SSD slots), `16 MiB` `max_io_bytes`, zero-copy `1 MiB` UASP-aligned `O_DIRECT` Linux AIO with zero `memcpy_plt`, `pg_mode == 0` real `fsync`, virtual CFexpress Type A VPG200 on Slot 1 or SDXC UHS-II V90 on Slot 2, exact LBA-overlap coherency, and hot-unplug `-ENODEV` fast-fail. Exposes the fixed 24 B `.text.upin_abi` dispatch table (`"UPIN"`) at VA `0x80200` for zero-copy pinned-wring cross-file async CinemaDNG writes (`USB_PIN_QD_CAP = 28`, `USB_PIN_SUBWAVE_MIN = 4` sliding-window `QD = 24..28`, `USB_PIN_AIO_MIN_BYTES = 4096` keeping sub-2 MiB RU-split DNG fragments 100% async).
  - `libInfraMediaDetect.so`: Zero extra threads (reuses `CyclicHander @ 0xc4a0` with dynamic `1000 ms` idle / `100 ms` active `m_cycle_time`), online-gated takeover, 300 ms handoff settle gap, and 3-layer hot-unplug hardening (bounded `active_open_count` wait up to `50 × 100 ms`).
- `stage1c_util.h`, `stage1c_util.c`, `usb_ssd_ap.c`, `usb_ssd_hooks.S` & `build_usb_ssd_ap_uxc.py` (**Stage 1C**): Pure native A7M4 menu & runtime integration (`appFw.so` expanded 256 KiB `PH[28]` @ `0x09400000` / `PH[29]` @ `0x09440000`, compiled globally with `-fno-omit-frame-pointer`, `-Oz` + selective machine-outliner, `--gc-sections`, shared in-`PH[28]` `stage1c_util` helpers with zero `PH[26]` cross-calls, zero `compiler_rt` `memcpy`/`memset`/`memmove` NEON leaks, zero LSE, zero RCPC, and a self-tested Capstone `x29`/`w29`/`fp` guardrail verifying zero non-FP `x29` writes across all `PH[28]` functions, valid FP frame setup before `cdng_og_native_menu_commit_orig_cont`, and balanced `drec_es_flush_pre_hook` save/restore; enforces MenuDB `0x03EB07A0..0x03EBB658` immutability, WFM2/Level TableA swap, BIG6 scan-mode badge hook `0x024033f0` & `48 -> 54 px` widget `0x1f` width patch, `drec_ue_check_file7_hook` `0x0A` mask unblock, CSND `100 ms` policy cadence patches `0x09049108`/`0x08FB0CC4`/`0x08FB06D8`, `main_cp_power_suspend` strictly before `USB_SSD_CMD_SUSPEND`, and locking USB menus while `ap_cdng_is_recording()`, plus **150 localized strings** across all 34 shared `string_*.uxc` banks: `0x0204E8A5..0x0204E940` with sparse `0x0204E8CC..CF` & `0x0204E8F1..F2`).

## Reproduction Commands (Using Your Own Extracted Baseline Binaries)

```powershell
# 1. Cross-compile static AArch64 usb_ssd_daemon (Stage 1A, requires zig 0.14+; add --no-log for silent release build)
python native/usb-ssd-recording/build_usb_ssd_daemon.py `
  --output output/usb-ssd-recording/usb_ssd_daemon `
  --zig    zig

# 2. (Optional) Build & 8-gate audit /usr/kmod/uas.ko against Sony 4.9.337-scel GPL kernel source
python native/usb-ssd-recording/build_uas_kmod.py `
  --kernel-dir  local/sony_linux_kernel/linux-kernel `
  --output      output/usb-ssd-recording/kmod/uas.ko `
  --vmlinux     local/base/vmlinux.bin `
  --scsi-mod    local/base/scsi_mod.ko `
  --usb-storage local/base/usb-storage.ko `
  --xhci-hcd    local/base/xhci-hcd.ko `
  --zig         zig

# 3. Patch stock 6.02 libInfraMediaCommon.so & libInfraMediaDetect.so (Stage 1B)
python native/usb-ssd-recording/build_usb_ssd_media.py `
  --input-common local/base/libInfraMediaCommon.so `
  --input-detect local/base/libInfraMediaDetect.so `
  --out-dir      output/usb-ssd-recording/lib `
  --zig          zig

# 4. Layer Stage 1C onto unified main appFw.so and extend 34 shared string_*.uxc banks (150 strings)
python native/usb-ssd-recording/build_usb_ssd_ap_uxc.py `
  --input-appfw     local/unified/appFw.so `
  --main-symbols    local/unified/ap_build.json `
  --main-module-elf local/unified/module.elf `
  --output-appfw    output/usb-ssd-recording/lib/appFw.so `
  --input-uxc-dir   local/unified/uxc-common `
  --output-uxc-dir  output/usb-ssd-recording/share/app `
  --zig             zig
```

No Sony firmware binaries or compiled `.ko` modules are bundled in this repository.
