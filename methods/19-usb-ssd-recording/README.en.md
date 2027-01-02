# Method 19: External USB-C SSD Recording (Direct Photo & Movie Capture to USB SSD)

[中文](README.md) · [Native Source & Builders](../../native/usb-ssd-recording/README.md) · [Reference Layout Manifest](../../native/usb-ssd-recording/reference-layout.json) · [Back to methods](../../README.en.md#2-modification-methods)

Stock Sony ILCE-7M4 (A7 IV) firmware restricts the camera's USB-C port strictly to USB Device roles (MSC / MTP / PC Remote / Streaming) and provides no USB Host support for recording to external SSDs. This method coordinates three cleanly layered components—**Stage 1A hardware host/hotplug daemon + Stage 1B dual-slot symmetric media proxy + Stage 1C pure-native Setup menu integration**—so the camera enumerates an external USB-C SSD at up to **10 Gbps (USB 3.2 Gen 2)**, transparently takes over **Slot 1 or Slot 2**, and records photos and all stock/custom movie formats (including 4K 60p FF, OpenGate 3:2, and 5.8K PAL 50p) straight to the SSD while keeping the other physical card slot 100% usable.

---

## On-Camera Preview

With **USB SSD Recording** turned On, all 7 visible items fit on a single native `Setup → USB` page: the three stock USB rows above are automatically grayed out, while the inline rows below show the active target slot (`Slot 1`), live SSD model (`WDS500G2B0C-00PXH0`), and negotiated link speed (`10 Gbps`):

![Setup > USB native menu showing USB SSD Recording On, Slot 1 takeover, live SSD model and 10 Gbps link speed](images/setup-usb-ssd-menu.jpg)

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph UI["Stage 1C: Pure Native Setup Menu & Power Hooks (appFw.so + 34 UXCs)"]
        MENU["Setup → USB (Group 0x3d, all 7 visible rows fit on 1 page)
[5] USB SSD Recording (MID 0x45d: On / Off)
[6] USB SSD Target Slot (MID 0x45c: Slot 1 / Slot 2)
[7] USB SSD Name (MID 0x45b: live model / '-', read-only)
[8] USB Link Speed (MID 0x45e: 10 Gbps / 5 Gbps / 480 Mbps / '-')"]
        LOCK["Global Interlock & Compatibility Guards
Grays out USB Connection Mode (1113), LUN (1120), Power Supply (1121) while On
Single-port 0x449 guard preserves stock PC USB MSC
4x 0x1b97d78 hooks keep menu open across hotplug/slot switches
Warm Suspend/Resume vtable hooks (0x59cd9f8/0x59cdb10/0x59cdac0)"]
        MENU --> LOCK
    end

    subgraph DAEMON["Stage 1A: USB-C Host & Hotplug Daemon (/usr/ssh/usb_ssd_daemon)"]
        IPC["Shared ABI (usb_ssd_proto.h)
/setting/usb_ssd.bin (64 B persistent config)
/tmp_wbshd/usb_ssd_state.bin (512 B mmap mailbox)"]
        HW["Beets Type-C DRP/Host + CC1/CC2 orientation (10 Gbps)
DWC3 f10c0000.usb host/device switching & xHCI enumeration
Reads /sys/block/sda SCSI model, capacity, link speed
Warm Suspend quiesce: sync, stop xHCI, revert to Sink/Device"]
        IPC <--> HW
    end

    subgraph PROXY["Stage 1B: Dual-Slot Media Proxy (libInfraMediaCommon.so + libInfraMediaDetect.so)"]
        DET["libInfraMediaDetect.so (zero extra threads)
Reuses native 100 ms CyclicHander @ 0xc4a0
Online-gated takeover (enabled=1 && media_online=1 only)
300 ms physical card <-> SSD settle gap"]
        CMN["libInfraMediaCommon.so (mcmn_drv_rm_mount/open/reject)
Opens /dev/sda with O_DIRECT + Linux AIO (4 MiB max_io)
Slot 1 virtual CFexpress Type A (0x8701 / VPG200)
Slot 2 virtual SDXC UHS-II (0x8202 / V90)
Full pg_ctl 0..10 handler (mount/format/recording)"]
        DET --> CMN
    end

    MENU <-->|"mmap state & command mailbox"| IPC
    LOCK -.->|"MPR 0x1006/0x1007 recording_busy lock"| IPC
    IPC -->|"online / target_slot"| DET
    CMN -->|"Transparently reuses stock Rec. Media Settings (MID 190/191)"| APP["Stock Photo / Movie Recording / Playback / Format"]
    HW <-->|"USB-C 10 Gbps /dev/sda"| SSD["External USB-C SSD"]
```

---

## Menu Layout & Usage

Open **`MENU → Setup → USB`**. Four native inline rows are added directly below Sony's three stock USB settings (all 7 visible items fit on a single page with zero popups or custom OSD):

1. **`USB SSD Recording`** (`On` / `Off`):
   - **On**: Arms the USB-C host stack to auto-detect an external SSD and globally grays out **`USB Connection Mode`**, **`USB LUN Setting`**, and **`USB Power Supply`** (showing a localized inhibit prompt if clicked).
   - **Off**: Waits until recording stops and all open handles close, safely unmounts the SSD, shuts down xHCI and VBUS, and restores stock USB settings (including normal PC USB MSC transfer).
   - **Online-gated takeover**: Enabling the toggle without an SSD attached does **not** eject your internal card—the selected slot hands off to USB only once an external SSD actually comes online.
2. **`USB SSD Target Slot`** (`Slot 1` / `Slot 2`):
   - Selects which camera card slot the external SSD emulates (grayed out while USB SSD Recording is Off or actively recording).
   - Stock **`Shooting → Media → Rec. Media Settings`** (`MID 190` / `MID 191`) stays 100% untouched: assigning USB SSD to **Slot 1** routes any Slot 1 photo/movie recording, formatting, and playback directly to the external SSD while **Slot 2** continues operating normally with an internal SD card (and vice versa).
3. **`USB SSD Name`** (inline read-only row):
   - Synced white/gray with `USB SSD Recording`, focusable for inspection, and completely non-clickable in both On and Off states (`0x4cf` silent route). Displays **`-`** when Off, the live SSD model string (e.g. `WDC WDS500G2B0C-00PXH0`) via Sony's native `0x1c07fd0` (`${v1}`) when connected, or `Linking` / `Ejected` / `Not Connected`.
4. **`USB Link Speed`** (inline read-only row):
   - Synced white/gray and non-clickable; displays **`-`** when Off or the live negotiated speed (**`10 Gbps`** / **`5 Gbps`** / **`480 Mbps`**) when connected.

---

## Safety & Practical Notes

- **Back up your drive first / test on a blank SSD**: The camera accesses `/dev/sda` as a raw storage block device and formats/mounts it using standard camera media layout. **Never attach an SSD containing irreplaceable unbacked-up files.**
- **Cable & bus power**:
  - Use a short full-featured **USB 3.2 Gen 2 (10 Gbps)** USB-C cable.
  - Camera USB-C bus power is limited; avoid high-draw enclosures without external power for long high-bitrate recordings. If link speed falls back to `480 Mbps`, try another 10 Gbps cable.
- **Safe removal**: Stop recording and switch **`USB SSD Recording`** to `Off` (or power off the camera normally) before unplugging the SSD.
- **Standby power & Warm Suspend/Resume**: When `USB SSD Recording` is Off, xHCI and VBUS remain powered down. When On, power-off hooks cleanly flush, stop xHCI, and return `dwc3`/`beets` to stock Device/Sink states before Warm Suspend so power-on remains fast with no double-boot.

---

## Validation Scope & Limitations

- **Offline verification**:
  - Stage 1A (`usb_ssd_daemon.c`): mock-root state-machine suite (CC1/CC2 link bring-up, unexpected disconnect, `recording_busy` guard, safe eject, slot switching, Warm Suspend/Resume).
  - Stage 1B (`media_common_hook.c` / `media_detect_hook.c`): ARM64 Unicorn suite verifying zero dynamic relocations, pure Cortex-A53 ARMv8.0 codegen, symmetric Slot 1/2 proxying, and `pg_ctl 0..10`.
  - Stage 1C (`usb_ssd_ap.c` / `usb_ssd_hooks.S` / 34 shared UXCs): ARM64 Unicorn suite verifying the 9-item Setup > USB table, global interlock, single-port `0x449` MSC fix, `0x1c07fd0` dynamic value text, untouched stock `MID 0x461` (`0x3ff9070`), and Warm Suspend/Resume vtable hooks.
- **On-camera verification (Sony ILCE-7M4 unified main `6.25`–`6.38`)**:
  - `6.25`: Bus-powered USB-C SSD mount, photo capture, and continuous high-bitrate movie recording (~`9.72 GiB` written, `last_errno = 0`).
  - `6.29`: Stock PC USB MSC connectivity verified when `USB SSD Recording` is Off.
  - `6.30`: Online-gated takeover (physical card stays mounted until SSD connects) and menu stay-open on media switches.
  - `6.31`: Warm Suspend/Resume quiesce verified (eliminates double-boot / cold-start delay).
  - `6.36` / `6.38`: Live inline SSD model name & `10 Gbps` speed display, stock `USB Power Supply = On`, and coexistence with verified `0x5002` 4K FF & 3.5K OG recording.
- **Limitations**:
  - Targets a single external SCSI block device (`/dev/sda`); multi-drive USB hubs are not supported.
  - Bound to the verified ILCE-7M4 `6.02`-derived unified main layout and matching `libInfraMediaCommon.so` / `libInfraMediaDetect.so` / `appFw.so` baselines.

---

## UASP 32-Stream Acceleration, Zero-Copy AIO, VPG Preservation & Event-Driven Standby

- **UASP 32-stream kernel module (`uas.ko`) & race-free queue tuning (on-camera verified)**: Standalone builder [`build_uas_kmod.py`](../../native/usb-ssd-recording/build_uas_kmod.py) produces `/usr/kmod/uas.ko` matching A7M4 `4.9.337-scel` (54/54 symbol ABI), automatically enabling 32-stream UASP queues (falling back to BOT `4096 KiB` tuning for non-UASP enclosures); `usb_ssd_daemon.c` waits cancelably via `wait_sda_queue_ready_cancelable()` for Linux 4.9 `blk_register_queue()` sysfs readiness (aborting cleanly if VBUS drops) before setting `max_sectors_kb = 1024`, `nr_requests = 128`, `rq_affinity = 1`, and `noop` scheduler, plus a 1-shot link retrain if initially negotiated at `480 Mbps`.
- **Zero-copy Linux AIO, `UPIN 0x80200` sub-2 MiB RU-split pass-through & `0x0239c0` VPG `pgMode` preservation**: `media_common_hook.c` uses 1 MiB UASP-aligned zero-copy Linux AIO (0 `mmap` / 0 `memcpy`, 16 MiB `max_io_bytes`, real `fsync` when `pg_mode == 0`), exposes fixed-offset **`UPIN 0x80200`** pinned-wring cross-file async DNG hooks (sliding window `QD = 24..28`, `USB_PIN_AIO_MIN_BYTES = 4 KiB` so RU-misaligned PrFILE2 DNG splits such as `1.5 MiB + 10 MiB + 0.5 MiB` remain 100% async), and hooks `mcmn_drv_default_updatepginfo_write` (`0x0239c0`) so owned USB-SSD slots update directory/range state without clearing `dev+0x67c` (`pgMode`), powering [Method 23 (Internal RAW Video)](../23-internal-raw-video-cinemadng-sraw/README.en.md) alongside Route B direct exFAT AIO.
- **Three-layer hot-unplug fast-fail, power-off quiesce ordering & shared `FUTEX` standby (on-camera verified)**:
  - Coordinated guards in `usb_ssd_daemon.c`, `media_detect_hook.c`, and `media_common_hook.c` immediately return `-ENODEV` on disconnect; Stage 1C `usb_power_off_run_hook` invokes `main_cp_power_suspend` (`og_cp_power_suspend`) strictly before `USB_SSD_CMD_SUSPEND` and checks `ap_cdng_is_recording()` to lock USB menus so active RAW recording cleanly stops before USB teardown.
  - `usb_ssd_daemon.c` uses an ARMv8.0 LL/SC cross-process seqlock (with 100 ms stalled-odd recovery) and shared `FUTEX_WAIT`/`FUTEX_WAKE` (`1/60 Hz` with 0 `fusb` I/O when Off, `25 Hz` Waiting, `5 Hz` Ready, `< 1 ms` wake), enforces a `128 KiB` log cap, and supports `--no-log` (compile-time `-DUSB_SSD_NO_LOG`) for silent release builds; `media_detect_hook.c` switches dynamically between `1,000 ms` idle and `100 ms` active polling (see [Method 24: Standby Power Optimization](../24-standby-power-optimization/README.en.md)).
- **Shared Stage 1C MenuDB, 256 KiB `PH[28]` expansion, DMM `0x62A` lock guard & power-chain integrity**: [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py), [`stage1c_util.c`](../../native/usb-ssd-recording/stage1c_util.c), [`usb_ssd_ap.c`](../../native/usb-ssd-recording/usb_ssd_ap.c), and [`usb_ssd_hooks.S`](../../native/usb-ssd-recording/usb_ssd_hooks.S) coexist cleanly with Methods 25–37 on the shared Stage 1C segment (`PH[28]` expanded to 256 KiB / `0x40000`, `PH[29]` at `0x09440000`, built globally with `-fno-omit-frame-pointer` and enforced by a build-time Capstone `x29`/`fp` guardrail), unified `s1c_dmm62a_open_safe` / `s1c_dmm62a_close_safe` serialization (preventing DMM `0x62A` double-allocation deadlocks across USB MSC / Photo / Playback collisions), 150-string 34-language UXC bank, and Warm Suspend/Resume chain while keeping Sony's stock MenuDB `0x03eb07a0` (`opt→owner_mid`) table byte-identical.
