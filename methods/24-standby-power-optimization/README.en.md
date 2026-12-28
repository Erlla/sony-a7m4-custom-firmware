# Method 24: Standby Power Optimization & RemotePresenter Idle Throttle (AP / CP / USB-SSD)

[中文](README.md) · [AP Optimization Source (`ap_power_opt.c`)](../../native/open-gate/src/ap/ap_power_opt.c) · [Layout Manifest](../../native/open-gate/reference-layout.json) · [New features](../../README.en.md#2-new-features)

Combining Custom Sounds, Custom Creative Looks, OpenGate, LCD Color Calibration, Waveform V2, High-Speed Burst, Internal RAW Video, and USB-C External SSD support introduces multiple resident background workers and polling loops that otherwise keep the AP and CP cores awake during idle standby. This method implements end-to-end event-driven idle power reduction across **5 AP custom workers + stock `RemotePresenter` (`tid=818`) + CP Waveform V2 OPD gating + USB-SSD daemon & media detection** without degrading active responsiveness or altering stock power-off/STR semantics.

---

## Optimization Architecture

```mermaid
flowchart TD
    subgraph AP["AP Side: 5-Worker Event Wakeup + RemotePresenter 0.5 Hz Idle Throttle (ap_power_opt.c)"]
        T1["1. Remove Dead Legacy Thread Uncropped video (tid=824)
0x09061ed4: bl uw_start -> mov w0,#0 (zero active callers)"]
        T2["2. CSNDSysnd (tid=817) Event Wakeup
0x09049238: disable idle 2 Hz R_QUERY (keep cold-boot & STR)
0x08fb0410 + 0x08fb096c: 500 Hz -> Dekker FUTEX_WAIT_PRIVATE (100 ms / <0.1 ms wake)"]
        T3["3. M4 JSON IO (tid=827) & Native DCP ctl (tid=823)
0x09032abc/0x09032acc: skip idle 2,400 B snapshot rebuild & drop to 10 Hz
0x09007a68: Native DCP 100 Hz -> 10 Hz when settled (keeps 1 ms active bursts)"]
        T4["4. tick_worker (tid=776) Adaptive Cadence + Dir/SD Gates
20 ms active / 100 ms idle sleep (guarding all active countdowns)
2 Hz /tmp_wbshd newfstatat gate (0 idle *.req opens) + drive-change/30 s SD gate"]
        T5["5. Stock RemotePresenter (tid=818) 0.5 Hz Idle Throttle
0x01f06418 -> port_rp_interval_hook (inside model lock, returns interval_us -> 0x01f0643c)
Idle 92 ms (10.9 Hz) -> 2,000 ms (0.5 Hz), 3x cold + 2x STR warmup + 0 ms connect wake"]
    end

    subgraph CP["CP Side: Waveform V2 Enable Gate (wfm2_protocol.h / wfm2_cp.c / wfm2_ap.c)"]
        WFM["0xe8 'WFMO' ver 2 carries live Waveform Display enable flag
When Waveform Display=OFF, CP skips 48x30 OPD compute & zeroes WFM3 tail
Preserves stock 128-bin Y histogram, Level on Histogram & STR resync"]
    end

    subgraph USB["USB-SSD Daemon & Media Detection (usb_ssd_daemon.c / media_detect_hook.c)"]
        DMN["usb_ssd_daemon: cross-process shared FUTEX_WAIT/FUTEX_WAKE (st->cmd_seq)
OFF 1/60 Hz (0 fusb I/O) / WAITING 25 Hz (40 ms) / READY 5 Hz / <1 ms cmd wake"]
        DET["InfraMediaDetectThreadRM: dynamic m_cycle_time
1,000 ms (1 Hz) idle / 100 ms (10 Hz) active or transitioning"]
    end
```

---

## Layer-by-Layer Changes & Hook Map

### 1. AP 5-Worker Idle Optimization (`native/open-gate/src/ap/ap_power_opt.c`)

| Target | Patch / Hook Sites | Before | After | Zero-Regression Safeguard |
|---|---|---|---|---|
| **Dead `Uncropped video` thread** | `0x09061ed4` (`2cfdff97 → 00008052`) | Idle legacy thread (superseded by pure firmware branch) | Skips `uw_start` (`mov w0, #0`), zero thread spawn | Preserves `n6_boot`, `n6_global_input`, and `.rela.dyn` |
| **Custom Sound `CSNDSysnd`** | `0x09049238` (`e8050054 → 2f000014`); `0x08fb0410` (`port_csnd_admit_wake`); `0x08fb096c` (`port_csnd_worker_sleep`); `0x09049108` / `0x08fb0cc4` / `0x08fb06d8` (100 ms policy cadence) | 500 Hz `usleep(2000)` + 2 Hz idle `R_QUERY` CP IPC | Dekker-ordered `FUTEX_WAIT_PRIVATE(100 ms)` (10 Hz idle retaining 100 ms policy rescan with zero extra wakeups); idle 2 Hz `R_QUERY` disabled | `< 0.1 ms` `FUTEX_WAKE_PRIVATE` on shutter/focus `admit()` or STR wake; active transfers stay 2 ms |
| **Custom LUT `M4 JSON IO`** | `0x09032abc` (`port_m4_io_step`); `0x09032acc` (`port_m4_sleep`) | 100 Hz unconditional 2,400 B snapshot copy | Skips idle snapshot & drops to `10 Hz` (`100 ms`) when LUT UI is closed and settled | Automatically returns to 100 Hz while UI is open or queues/handshakes are active |
| **Native DCP `Native DCP ctl`** | `0x09007a68` (`port_n6_worker_sleep`) | 100 Hz idle polling | Drops to `10 Hz` (`100 ms`) when `p3`/`p4`/`n6` are settled | Preserves exact 1 ms healthy `WRITE` burst & 10 ms active cadence |
| **Unified `tick_worker`** | `tick_runtime.c`, `movie_adapter.c`, `native_menu.c`, `ap_dcal_bridge.c`, `hsb_ap.c`, `cdng_ap_bridge.c` | Fixed 50 Hz (20 ms) full `*.req` & SD polling | Adaptive `20 ms` active / `100 ms` idle; 2 Hz `/tmp_wbshd` `newfstatat` dir gate (with 3-tick same-jiffy followup, 0 idle `*.req` opens); drive-change/STR/30 s SD poll gate | Stays at 20 ms whenever any countdown, recording, mode switch, or DCAL UI is active |

### 2. Stock `RemotePresenter` (`tid=818`) `0.5 Hz` Idle Throttle & Shared Active-App Detector

- **Hook site**: `0x01f06418` (`9be2e497` `bl 0x0183ee84`) → `port_rp_interval_hook` → `ap_rp_compute_interval_us()`, executed inside Sony's global model lock (`0x02ee71e8..0x02ee6ec4`), returning `interval_us` in `x22` before resuming at `0x01f0643c`.
- **Cadence & wake policy**:
  - Drops inactive cadence from stock **`92 ms` (`10.9 Hz`)** to **`2,000 ms` (`0.5 Hz`)**, keeping the 90 KB cross-process PTP SHM (`0x028ed488`) fresh within `≤ 2 s`;
  - Preserves **3× cold-boot warmup**, **2× STR-resume warmup** (immediate 0 ms refresh via `og_cp_power_ready() → ap_rp_on_power_ready()`), **0-latency inactive→active wakeup**, and **1 trailing stock update** on disconnect.
- **Lock-free shared `ap_remote_app_active()` (0 syscalls, also used by Method 22 HSB auto-suppression)**:
  - Reads 6 statically and live-`/proc/502/mem`-verified **positive active-session scalars** (`ptp_session_num 0x0291c424 != 0`, `state_remote_app_connection 0x028ed410 != 0`, `pc_remote_connection_state 0x02909430 == 5`, `background_transfer_content_transfer_state 0x0292e8ac != 0`, `send_to_smartphone_by_transfer_only_mode_state 0x0292e99c != 0`, `usb_mfi_connection_state 0x02930f6c != 0`), with `ap_rp_compute_interval_us()` also honoring PC Remote startup/debug force flags;
  - **Intentionally excludes inverted-polarity `ptp_ip_connect_state` (`0x0292f5cc`: `0=connected`, `1=disconnected`, `2=init`)**, guaranteeing the 0.5 Hz idle throttle engages in real standby without false-triggering on home Wi-Fi SSH or BT-only links.

### 3. CP Waveform V2 Enable Gate & USB-SSD Event-Driven Standby

- **CP Waveform V2 gate** ([Method 20](../20-exposure-waveform-v2/README.en.md)): `0xe8 "WFMO"` ver 2 passes the live `Waveform Display` enable bit to CP; when OFF, CP skips 48×30 OPD waveform compute and zeroes the `WFM3` tail while keeping the stock 128-bin Y histogram, VSYNC arm, VDF clamp, `Level on Histogram`, and STR resync untouched.
- **USB-SSD daemon & media detection** ([Method 19](../19-usb-ssd-recording/README.en.md)):
  - `usb_ssd_daemon.c` replaces its 20/50 ms `usleep` mailbox loop with cross-process shared `FUTEX_WAIT`/`FUTEX_WAKE` on `st->cmd_seq`: `1/60 Hz` with zero `fusb` I/O when OFF, `25 Hz` (`40 ms`) when WAITING (staying inside CC1's `<250 ms` SuperSpeed link budget), `5 Hz` when READY, and `< 1 ms` command wakeup;
  - `media_detect_hook.c` dynamically adjusts `InfraMediaDetectThreadRM::m_cycle_time` between `1,000 ms` (`1 Hz`) idle and `100 ms` (`10 Hz`) active.

---

## Validation Scope & Boundaries

- **Offline emulation & static disassembly verification**:
  - Independent disassembly and `model_init_defaults` table verification confirmed all active-session getters are lock-free leaf functions with strict idle default `0` (zero `.data`, zero runtime relocations, zero ARMv8.1 LSE, zero FP/SIMD).
  - Full offline regression suites pass: native mock-root offline state-machine harness for USB-SSD Stage 1A (`FUTEX` mailbox, `noop` queue tuning, VBUS-drop abort) plus dual-ASLR Unicorn regression suites covering AP 5 workers + RemotePresenter + all 8 active flags + 9 false-positive guards, CP WFM2 ver 2 gate, USB-SSD Stage 1B/1C, HSB, DCAL, Playback LUT, and CDNG.
- **On-camera verification (Sony ILCE-7M4)**:
  - Verified on ILCE-7M4 hardware alongside live `/proc/502/mem` standby inspection for AP 5-worker / CP WFM2 / USB-SSD standby power optimization, `RemotePresenter` 0.5 Hz idle throttle (with inverted `0x0292f5cc` excluded), 0-latency Creators' App / IEM / PC Remote wakeup, and App-connected HSB auto-suppression.
- **Boundaries**:
  - Fixed-offset hooks and symbol bindings apply strictly to the verified Sony ILCE-7M4 `6.02`-derived unified main layout;
  - While idle with no remote client connected, background `RemotePresenter` SHM refreshes at `2.0 s` intervals and immediately resumes stock cadence (`0 ms` wake) on any active App, Transfer, or PC Remote session.
