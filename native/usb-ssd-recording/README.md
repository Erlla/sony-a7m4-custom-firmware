# External USB-C SSD Recording (Stage 1A / 1B / 1C + UASP Kernel Module) Source & Builders

Self-contained authored C / ARM64 assembly sources, standalone CLI builders, and exact layout manifest for **Method 19: External USB-C SSD Recording** on Sony ILCE-7M4 (A7 IV). `build_usb_ssd_ap_uxc.py` also co-hosts native menu integration in `appFw.so` `PH[28..29]` and shared UXC string banks for [Method 20: Waveform V2 & Level on Histogram](../exposure-waveform-v2/README.md), [Method 22: High-Speed Continuous Burst](../high-speed-burst/README.md), and [Method 23: Internal CinemaDNG & `.SRAW v3` RAW Video](../cinemadng-raw-video/README.md).

See:
- [Method 19: External USB-C SSD Recording](../../methods/19-usb-ssd-recording/README.md) ([English](../../methods/19-usb-ssd-recording/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `usb_ssd_proto.h`: Shared cross-process ABI (`64 B` `/setting/usb_ssd.bin` persistent config + `512 B` `/tmp_wbshd/usb_ssd_state.bin` `mmap` state & command mailbox, `USB_SSD_FLAG_HW_DISCONNECTED` hot-unplug flag, zero pointers, `-mgeneral-regs-only` safe).
- `build_uas_kmod.py` (**UASP Kernel Module Builder**, no binary `.ko` bundled): Reproducible CLI builder and 8-gate binary/ABI auditor for `/usr/kmod/uas.ko` targeting Sony `4.9.337-scel` (`cxd90057_fpu_set_defconfig`). Stages two read-only patches against a user-supplied Sony GPL kernel tree: removes the reverted `0x0bda:0x9210` RTL9210B blacklist entry in `unusual_uas.h` and configures `uas_host_template.max_sectors = 2048` (`1024 KiB`) + `.use_clustering = ENABLE_CLUSTERING` (`64 KiB` SG segments) to stay inside A7M4 `xhci-hcd.ko`'s 2-segment stream rings (509 free TRBs) and non-coherent 384 KiB ARM64 `atomic_pool`. Verifies 54/54 shipping kernel struct offsets, zero ARMv8.1 LSE, zero FP/NEON, and zero `R_AARCH64_ADR_PREL_PG_HI21` erratum-843419 relocations.
- `usb_ssd_daemon.c` & `build_usb_ssd_daemon.py` (**Stage 1A**): Static AArch64 Cortex-A53 hotplug & Type-C host daemon (`/usr/ssh/usb_ssd_daemon`). Drives Sony's `beets` Type-C PD/DRP controller (`CC1`/`CC2` 10 Gbps orientation), `dwc3` host/device role switching (`f10c0000.usb`), auto-loads `/usr/kmod/uas.ko` (32-stream UASP at `1024 KiB`) with automatic BOT `4096 KiB` fallback, waits cancelably for `/sys/block/sda/queue/*` readiness (aborting cleanly on VBUS drop) before tuning `nr_requests=128`, `rq_affinity=1`, and `noop` scheduler, uses cross-process shared `FUTEX_WAIT`/`FUTEX_WAKE` on `st->cmd_seq` (OFF 1/60 Hz with 0 `fusb` I/O, WAITING 25 Hz / 40 ms, READY 5 Hz, `<1 ms` wake), performs bounded 1x 480 Mbps USB 2.0 auto-retrain before mount, signals `USB_SSD_FLAG_HW_DISCONNECTED` on physical pull, and cleanly quiesces across Warm Suspend/Resume.
- `media_common_hook.c`, `media_detect_hook.c` & `build_usb_ssd_media.py` (**Stage 1B**):
  - `libInfraMediaCommon.so`: Freestanding PIC AArch64 hooks (`mcmn_drv_rm_mount/open/reject` plus `mcmn_drv_default_updatepginfo_write @ 0x0239c0` preserving `dev+0x67c` `pgMode` on owned USB-SSD slots), `16 MiB` `max_io_bytes`, zero-copy `1 MiB` UASP-aligned `O_DIRECT` Linux AIO with zero `memcpy_plt`, `pg_mode == 0` real `fsync`, virtual CFexpress Type A VPG200 on Slot 1 or SDXC UHS-II V90 on Slot 2, exact LBA-overlap coherency, and hot-unplug `-ENODEV` fast-fail. Exposes the fixed 24 B `.text.upin_abi` dispatch table (`"UPIN"`) at VA `0x80200` for zero-copy pinned-wring cross-file async CinemaDNG writes (`USB_PIN_QD_CAP = 28`, `USB_PIN_SUBWAVE_MIN = 4` sliding-window `QD = 24..28`, `USB_PIN_AIO_MIN_BYTES = 4096` keeping sub-2 MiB RU-split DNG fragments 100% async).
  - `libInfraMediaDetect.so`: Zero extra threads (reuses `CyclicHander @ 0xc4a0` with dynamic `1000 ms` idle / `100 ms` active `m_cycle_time`), online-gated takeover, 300 ms handoff settle gap, and 3-layer hot-unplug hardening (bounded `active_open_count` wait up to `50 × 100 ms`).
- `usb_ssd_ap.c`, `usb_ssd_hooks.S` & `build_usb_ssd_ap_uxc.py` (**Stage 1C**): Pure native A7M4 menu integration (`appFw.so` `PH[28..29]` compiled with `--gc-sections`, invoking `main_cp_power_suspend` strictly before `USB_SSD_CMD_SUSPEND` on power-off and locking USB menus while `ap_cdng_is_recording()`, plus **84 localized strings** across all 34 shared `string_*.uxc` banks: 27 for Method 19 `0x0204E8A5..0x0204E8BF`, 8 for Method 20 `0x0204E8C0..0x0204E8C7`, 4 for Method 22 `0x0204E8C8..0x0204E8CB`, and 45 for Method 23 `0x0204E8D0..0x0204E8F0` & `0x0204E8F3..0x0204E8FE`).

## Reproduction Commands (Using Your Own Extracted Baseline Binaries)

```powershell
# 1. Cross-compile static AArch64 usb_ssd_daemon (Stage 1A, requires zig 0.14+)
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

# 4. Layer Stage 1C onto unified main appFw.so and extend 34 shared string_*.uxc banks (84 strings)
python native/usb-ssd-recording/build_usb_ssd_ap_uxc.py `
  --input-appfw   local/unified/appFw.so `
  --main-symbols  local/unified/ap_build.json `
  --output-appfw  output/usb-ssd-recording/lib/appFw.so `
  --input-uxc-dir local/unified/uxc-common `
  --output-uxc-dir output/usb-ssd-recording/share/app `
  --zig           zig
```

No Sony firmware binaries or compiled `.ko` modules are bundled in this repository.
