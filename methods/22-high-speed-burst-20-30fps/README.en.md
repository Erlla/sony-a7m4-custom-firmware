# Method 22: High-Speed Continuous Burst (E-Shutter Hi+: 20 fps FF / 30 fps APS-C)

[中文](README.md) · [Native Source & Architecture](../../native/high-speed-burst/README.md) · [Layout Manifest](../../native/high-speed-burst/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

The Sony ILCE-7M4 (A7 IV) **IMX710 (33 MP BSI-CMOS)** sensor already includes factory-calibrated 12-bit high-speed still readout modes—Full-Frame **`0xA100`** (`7008×4672`, **`33.17 ms` readout / `30.15 fps` ceiling**) and APS-C **`0xA130`** (`4608×3072`, **`22.34 ms` readout / `44.76 fps` ceiling**).

Without overclocking the sensor or modifying factory NV backups or sensor register tables, this method adds a native **`Shooting → Drive Mode → High-Speed Burst`** toggle unlocking **20 fps Full-Frame / 30 fps APS-C** in Electronic Shutter `Hi+` across **12-bit Compressed RAW (cRAW)**, **Lossless Compressed RAW (S/M/L)**, and **Pure JPEG**, while keeping Mechanical/EFCS shutter, Uncompressed RAW, Single, Bracket, and `Off` 100% stock.

---

## Architecture & Acceleration Pipeline

```mermaid
flowchart TD
    subgraph AP["AP Side: Native MenuDB & Persistence (appFw.so + 34 UXCs)"]
        MENU["Shooting -> Drive Mode -> High-Speed Burst (MID 0x123 / Group 0x05[4])
34-language UXC 0x0204E8C8..0x0204E8CB (Still mode only)
Direct On/Off toggle bypassing stock PRM writes via 0x050bbec4 (zero NVRAM wear)"]
        BRIDGE["hsb_ap.c (CMD 0x4000 'HSB1' @ 0x90030001)
Atomic /setting/hsb.bin persistence (28 B + IEEE CRC32)
Event-driven STR wake reapply (cp_ready + 10-tick settle)"]
        MENU --> BRIDGE
    end

    subgraph CP["CP Side: E-Shutter Hi+ Acceleration Engine (CPAPP-B.BIN: hsb_cp.c + hsb_cp_hooks.S)"]
        GATE["1. Strict Eligibility Gate & Uncollapsed Dual-Slot Resolver
E-Shutter (0x1408==1) + Continuous Hi+ (0x54==3) + authoritative [ctx+0x694] check
Reads uncollapsed per-slot (+0x53ED/+0x53F5): admits cRAW(0), Lossless S/M/L(2), Pure JPEG
Uncompressed RAW(1) / Mechanical / HEIF / Bracket stay 100% stock"]
        PROMO["2. Lossless S/M/L 12-bit Readout Promotion (Hook 10a/10b)
Promotes both SelectStillSensorMode and SyncTask to 0xA100/0xA130 (33.17 / 22.34 ms)"]
        TIMING["3. Multi-Stage Timing Pipeline (Single 8B lr-Disambiguated Bridge)
Hook 3 (0x00415EC0): Interval 100 ms -> 50 ms (FF) / 33 ms (APS-C)
Hook 4/5 (0x00421092/0x00420B50): NCE margin 10->4 ms + zero +20/+16.7 ms VD stalls
Hook 6/7 (0x004053F8/0x003F2CD8): Race-free DoubleEncode skip + lift 40% BWLimit
Hook 8a/8b (0x0041062A/0x00772CBA): Scoped Shot 2..N Short-V (div=2, SGC1-safe floor)
PreAlloc 50->2 ms (0x003F3EAA) + race-free ReleaseLock 0x80 pulse recovery"]
        GATE --> PROMO --> TIMING
    end

    BRIDGE -->|"CMD 0x4000 'HSB1'"| GATE
    TIMING --> OUT["E-Shutter Hi+ Burst: 20 fps FF / 30 fps APS-C
Pairs with hardware exposure-synced shutter sound (Method 06)"]
```

---

## Supported Formats & Target Cadence

| Crop Area | Sensor Readout Mode | Readout Time | Supported Formats (E-Shutter `Hi+`) | Target Rate / Period | Stock 490 MB RAW Pool (`DmmCfg.bin`) |
|---|---|---:|---|---|---|
| **Full-Frame (FF)** | `0xA100` (`7008×4672` 12-bit) | `33.17 ms` | Compressed RAW (cRAW), Lossless RAW (S/M/L), Pure JPEG | **20 fps** (`50 ms`) | `14 × 35 MB` (`0x50505`, sustained on CFexpress Type A) |
| **APS-C / Super 35** | `0xA130` (`4608×3072` 12-bit) | `22.34 ms` | Compressed RAW (cRAW), Lossless RAW (S/M/L), Pure JPEG | **30 fps** (`33.3 ms`) | `28 × 17.5 MB` (`0x50504`, sustained on CFexpress Type A) |
| Uncompressed RAW / Mechanical / Pure HEIF / Single / Bracket | Stock (`0xA000` / `0xA030`, etc.) | Stock | Untouched passthrough | **100% Stock** | 100% Stock |

- **Uncollapsed Lossless RAW (S/M/L) Detection**: Reads the uncollapsed per-slot stream headers (`+0x53E8/+0x53ED` and `+0x53F0/+0x53F5`) and promotes both `SelectStillSensorMode` and `SyncTask` to native 12-bit modes while safely keeping mixed dual-slot Uncompressed+Lossless configurations on stock 14-bit.
- **SGC1-Safe Short-V & Hardware Exposure Sound Sync**: Shot 1 always preserves stock mode-switch settling, while Shot 2..N uses scoped `div=2` Short-V (`360` pairs / `4.90 ms` FF, `312` pairs / `4.23 ms` APS-C) above SGC1 kick latency to prevent bottom banding, pairing cleanly with [Method 06 (Custom Shutter Sound)](../06-custom-sounds/README.en.md) CP hardware exposure-timestamp (`W(0x0143ac88)`) pacing.
- **Automatic Fallback to Stock Burst While Connected to Apps / PC Remote**: `hsb_ap.c` queries lock-free `ap_remote_app_active()` (6 verified positive session scalars in `ap_power_opt.c`, excluding inverted `ptp_ip_connect_state`) and automatically sends `HSB_OP_SET_MODE(0)` to CP while **Creators' App, Imaging Edge Mobile, Background/Transfer-Only Mode, wired USB-MFi, or PC Remote** is actively connected—without modifying the menu switch or `/setting/hsb.bin`—then immediately restores the saved HSB intervals/mode/flags on disconnect with zero idle CP IPC.
- **Fast Electronic Shutter ([Method 29](../29-fast-electronic-shutter/README.en.md)) 12-Bit Auto-Promotion Interop**: [`hsb_cp.c`](../../native/high-speed-burst/hsb_cp.c) and [`hsb_cp_hooks.S`](../../native/high-speed-burst/hsb_cp_hooks.S) automatically promote electronic-shutter exposures faster than `1/12800 s` (`> 0x1DAA`, excluding Uncompressed RAW and multi-frame modes) to IMX710 factory 12-bit readout (`0xA100` / `0xA130`) even when High-Speed Burst is Off, while sharing the same compact `lr`-disambiguated bridge with `es_cp.c`.

---

## Usage & Practical Notes

1. In Still mode, configure:
   - **Shutter Type**: **Electronic Shutter (Silent Shooting)**;
   - **Drive Mode**: **Cont. Shooting: Hi+**;
   - **File Format**: **Compressed RAW**, **Lossless Compressed RAW (S/M/L)**, or **Pure JPEG** (Uncompressed RAW and Mechanical shutter automatically remain stock).
2. Open **`MENU → Shooting → Drive Mode → High-Speed Burst`** and set it to **`On`** (persisted atomically in `/setting/hsb.bin`).
3. **Practical tips**:
   - Use shutter speeds **`>= 1/250 s`** so exposure time does not physically throttle the 50 ms / 33.3 ms cycle;
   - **CFexpress Type A** (or a 10 Gbps USB-C SSD) is recommended for deep sustained bursts;
   - Because IMX710 is a non-stacked BSI sensor, electronic rolling-shutter readout time remains `33.17 ms` (FF) / `22.34 ms` (APS-C), identical to stock silent shooting;
   - Uses Sony's native `Hi+` AfterView continuous pipeline (showing the just-captured image between shots with Sony's standard Hi+ AF/AE cadence).

---

## Validation Scope & Boundaries

- **On-camera verified (ILCE-7M4)**: Confirmed native menu toggle, 20 fps FF & 30 fps APS-C electronic-shutter `Hi+` bursts across cRAW, Lossless S/M/L, and Pure JPEG, zero SGC1 banding/stutter, clean coexistence with Still HEIF switching, and automatic fallback/restore during active Creators' App / IEM / Transfer / PC Remote sessions.
- **Offline verified**: All CP ARMv7 Thumb-2 and AP 2× ASLR Unicorn regression suites (including all 6 active flags, 9 false-positive guards, STR/menu edits while connected, and transient CP RPC retry) pass.
- **Boundaries**:
  - Applies strictly to Electronic Shutter `Hi+`; mechanical shutter remains hardware-limited to `10 fps`.
  - RAW+JPEG burst is excluded by default to avoid 33 MP JPEG encoder stalls; switching `High-Speed Burst` to `Off` restores 100% stock cadence immediately.
