# External USB-C SSD Recording (Stage 1A / 1B / 1C) Source & Builders

Self-contained authored C / ARM64 assembly sources, standalone CLI builders, and exact layout manifest for **Method 19: External USB-C SSD Recording** on Sony ILCE-7M4 (A7 IV), aligned to unified main `6.39` (with `build_usb_ssd_ap_uxc.py` also co-hosting [Method 20: Real-Time Exposure Waveform V2 & Histogram Level Overlay](../exposure-waveform-v2/README.md) in `appFw.so` `PH[28..29]` and UXC `0x0204E8C0..0x0204E8C7`).

See:
- [Method 19: External USB-C SSD Recording](../../methods/19-usb-ssd-recording/README.md) ([English](../../methods/19-usb-ssd-recording/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `usb_ssd_proto.h`: Shared cross-process ABI (`64 B` `/setting/usb_ssd.bin` persistent config + `512 B` `/tmp_wbshd/usb_ssd_state.bin` `mmap` state & command mailbox, zero pointers, `-mgeneral-regs-only` safe).
- `usb_ssd_daemon.c` & `build_usb_ssd_daemon.py` (**Stage 1A**): Static AArch64 Cortex-A53 hotplug & Type-C host daemon (`/usr/ssh/usb_ssd_daemon`). Drives Sony's `beets` Type-C PD/DRP controller (`CC1`/`CC2` 10 Gbps orientation), `dwc3` host/device role switching (`f10c0000.usb`), `/sys/block/sda` SCSI model/capacity/speed discovery, `recording_busy` unmount protection, safe eject with VBUS shutoff, and Warm Suspend/Resume quiesce.
- `media_common_hook.c`, `media_detect_hook.c` & `build_usb_ssd_media.py` (**Stage 1B**): Freestanding PIC AArch64 hooks for `libInfraMediaCommon.so` (`mcmn_drv_rm_mount/open/reject`, `O_DIRECT` + Linux AIO 4 MiB I/O, virtual CFexpress Type A VPG200 on Slot 1 or SDXC UHS-II V90 on Slot 2, full `pg_ctl` commands `0..10`) and `libInfraMediaDetect.so` (zero extra threads — reuses `CyclicHander @ 0xc4a0` 100 ms timer, online-gated takeover so the physical card stays mounted while no SSD is attached, and 300 ms handoff settle gap).
- `usb_ssd_ap.c`, `usb_ssd_hooks.S` & `build_usb_ssd_ap_uxc.py` (**Stage 1C**): Pure native A7M4 Setup > USB menu integration (`appFw.so` `PH[28..29]` + 35 localized strings `0x0204E8A5..0x0204E8C7` across all 34 shared `string_*.uxc` banks — 27 for USB SSD + 8 for co-hosted Method 20 Waveform V2 & Histogram Level Overlay) with zero custom OSD or popups:
  - `MID 0x45d` (`USB SSD Recording`), `MID 0x45c` (`USB SSD Target Slot`), `MID 0x45b` (`USB SSD Name`, inline read-only via `0x1c07fd0`), and `MID 0x45e` (`USB Link Speed`, inline read-only via `0x1c07fd0` with exclusive option array `0x405fbf0` preserving stock `USB Power Supply` `0x3ff9070`);
  - Global interlock graying out `USB Connection Mode` (`1113`), `USB LUN Setting` (`1120`), and `USB Power Supply` (`1121`) while enabled;
  - Single-port PC USB fix (`0x449` dual-port probe → `0`), menu stay-open on USB media mount/unmount (`0x1b97d78` callers), and Warm Suspend/Resume vtable hooks (`0x59cd9f8`/`0x59cdb10`/`0x59cdac0`).

## Reproduction Commands (Using Your Own Extracted Baseline Binaries)

```powershell
# 1. Cross-compile static AArch64 usb_ssd_daemon (Stage 1A, requires zig 0.14+)
python native/usb-ssd-recording/build_usb_ssd_daemon.py `
  --output output/usb-ssd-recording/usb_ssd_daemon `
  --zig    zig

# 2. Patch stock 6.02 libInfraMediaCommon.so & libInfraMediaDetect.so (Stage 1B, requires pyelftools & capstone)
python native/usb-ssd-recording/build_usb_ssd_media.py `
  --input-common local/base/libInfraMediaCommon.so `
  --input-detect local/base/libInfraMediaDetect.so `
  --out-dir      output/usb-ssd-recording/lib `
  --zig          zig

# 3. Layer Stage 1C onto unified main appFw.so and extend 34 shared string_*.uxc banks
python native/usb-ssd-recording/build_usb_ssd_ap_uxc.py `
  --input-appfw   local/unified/appFw.so `
  --output-appfw  output/usb-ssd-recording/lib/appFw.so `
  --input-uxc-dir local/unified/uxc-common `
  --output-uxc-dir output/usb-ssd-recording/share/app `
  --zig           zig
```

Launch `/usr/ssh/usb_ssd_daemon daemon >/tmp_wbshd/usb_ssd_daemon.log 2>&1 &` from your `nflasha15` startup launcher right after `/tmp_wbshd` mounts. No Sony firmware binaries are bundled in this repository.
