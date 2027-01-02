# Method 30: 3.5mm Mic-In One-Shot LTC Timecode Jam-Sync & S&Q Free-Run Catch-Up

[中文](README.md) · [Native Source & Architecture](../../native/ltc-timecode-jam-sync/README.md) · [Layout Manifest](../../native/ltc-timecode-jam-sync/reference-layout.json) · [Windows PC LTC Generator](../../native/ltc-timecode-jam-sync/pc_ltc_generator.py) · [New features](../../README.en.md#2-modification-methods)

Sony ILCE-7M4 (A7 IV) has no dedicated timecode jack. This method adds a native **`Shooting → TC/UB → 3.5mm LTC Sync`** (`Group 0x0a`, `MID 170 / pub 0x0a9`) one-shot **SMPTE 12M LTC jam-sync** entry through the camera's red 3.5mm microphone input, paired with **automatic S&Q-exit Free-Run timecode catch-up** and a **zero-dependency Windows PC sound-card LTC generator ([`pc_ltc_generator.py`](../../native/ltc-timecode-jam-sync/pc_ltc_generator.py))**. Idle overhead is 0% CPU; once jammed, unplug the LTC cable (or swap back to a regular mic) and the camera continues running accurately in `Free Run` mode.

---

## Architecture & Sync Pipeline

```mermaid
flowchart TD
    subgraph SRC["External LTC Source (3.5mm Red MIC Input)"]
        EXT["Dedicated TC box (Tentacle Sync E / Deity TC-1 / UltraSync ONE)
or zero-dependency Windows pc_ltc_generator.py (ctypes winmm, safe -24 dBFS)"]
    end

    subgraph AP["AP Side: One-Shot LTC Decoder, Delay Compensation & S&Q Catch-Up (ltc_sync_ap.c + ltc_proto.h)"]
        MENU["Shooting -> TC/UB -> 3.5mm LTC Sync (Group 0x0a[6], MID 170 / pub 0x0a9)
34-Language UXC 0x0204E918..0x0204E923
Live right-hand value: Press OK -> Syncing... -> synced TC (e.g. 30DF 14:32:05;12)"]
        AUDIO["Automatic Audio Front-End Assist (unconditionally restored on all exits)
Temporarily selects 3.5mm Ext Mic (0x0334), unmutes (0x0322), disables Wind NR (0x033F), raises level (0x0339)
Taps ADT flow[5] (0x827F0741) 48 kHz 16-bit stereo PCM (frees DMM units promptly)"]
        DEC["Pure Fixed-Point Dual-Channel SMPTE 12M Decoder (0 FP/SIMD)
Decodes L & R independently: 23.976 / 24 / 25 / 29.97 NDF / 29.97 DF / 30 fps (50p/60p aware)
Locks 2 consecutive monotonic frames + 80 ms pipeline delay compensation + nanosleep edge align"]
        WRITE["Writes CP InfraBB via UIPC 0x200D
Aligns Preset(0x0400) / DF-NDF(0x0401) / Free Run(0x0402) + SET_TC(0x0404)
Repaints TC/UB menu & OSD live; subsequent MP4 tmcd tracks match immediately"]
        SQ["S&Q Free-Run Timecode Catch-Up
Anchors live CP TC & monotonic/calendar clock on S&Q entry (handles sleep elapsed time)
Computes O(1) DF/NDF elapsed frames upon return to Normal Movie and resyncs via SET_TC"]
        MENU --> AUDIO --> DEC --> WRITE
        SQ --> WRITE
    end

    subgraph CP["CP Side: Read-Only Live TC Query Bridge (ltc_tc_cp.c)"]
        GETTC["0xE9 'LTCT' Read-Only GET_TC (queue 0x90030001, multiplexed RX, 0 idle CPU)
Lock-free 2-pass tear-free read of live CP binary TC (0x0106B078) + sTCMode/fps_idx/sq_flag"]
    end

    EXT -->|"3.5mm TRS Audio Cable"| AUDIO
    SQ <-->|"0xE9 'LTCT' (16 B req / 32 B reply)"| GETTC
```

---

## Key Capabilities & Design

1. **Full Frame-Rate & Dual-Channel Support (0% Idle Overhead)**:
   - Auto-detects **23.976 / 24 / 25 / 29.97 NDF / 29.97 DF / 30 fps** SMPTE 12M LTC (automatically matching **50p** `FF=0..24` and **60p** `FF=0..29` camera modes).
   - Decodes Left and Right channels independently so mono LTC cables (with reference audio or silence on the other channel) lock reliably.
   - Zero background audio tapping, zero mmap, and zero CPU wakeups when not actively syncing.
2. **Automatic Audio Front-End Assist & Unconditional Restore**:
   - Even if `Audio Recording` is Off, the camera is in **S&Q**, `Wind Noise Reduct.` is On, or `Audio Rec Level` is low (`< 4`), jam-sync temporarily switches input to 3.5mm Ext Mic, unmutes, disables Wind NR, and raises gain—then unconditionally restores every original audio setting across success, timeout, level error, or Warm Suspend abort.
3. **Automatic S&Q-Exit Free-Run TC Catch-Up (AP + Read-Only CP `0xE9 "LTCT"`, RAW ON & OFF)**:
   - Stock Sony firmware pauses Free-Run TC while in S&Q. Using the read-only CP query handler [`ltc_tc_cp.c`](../../native/ltc-timecode-jam-sync/ltc_tc_cp.c) (multiplexed onto the existing RX hook, strictly read-only on CP TC RAM), AP anchors the live CP timecode and clock (including elapsed time across Warm Suspend) before S&Q pauses it, waits cleanly across `1500 ms` entry grace and `650 ms` post-carrier settle (handling both RAW OFF and RAW ON carrier hops, MR transitions, `k32_carrier_busy`, and rapid bounces), and jams the exact O(1) DF/NDF elapsed frames upon return to Normal Movie.
4. **Zero-Dependency Windows PC LTC Generator**:
   - [`native/ltc-timecode-jam-sync/pc_ltc_generator.py`](../../native/ltc-timecode-jam-sync/pc_ltc_generator.py) uses only Python 3's standard library (`ctypes` + `winmm.dll` 4-buffer streaming ring) to output live LTC from any Windows headphone/line-out jack (with `--wallclock` or custom `--start`) or export 48 kHz stereo WAV files at a mic-safe **`-24 dBFS`** default.

---

## Usage

### 1. Connect an External LTC Source or Windows PC

- **Dedicated TC box**: Plug Tentacle Sync E / Deity TC-1 / UltraSync ONE (mic-level output) into A7M4's red **3.5mm MIC** jack.
- **Windows PC (no extra hardware required)**: Connect PC headphone/line-out to A7M4 MIC with a 3.5mm TRS cable, set Windows volume to 30%–50%, and run:

```powershell
# List Windows audio output devices
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --list-devices

# NTSC 29.97 DF synced to system wallclock at safe -24 dBFS
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 29.97df --wallclock --dbfs -24

# PAL 25p starting from a custom timecode
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 25 --start 01:23:45:00 --dbfs -24

# Export a 10-second 23.976 fps test WAV
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 23.976 --start 10:00:00:00 --duration 10 --wav ltc_23976.wav
```

### 2. One-Shot Jam-Sync on Camera

1. Switch the camera to **Movie** or **S&Q** standby (guarded automatically during active recording or USB Streaming).
2. Open **`MENU → Shooting → TC/UB → 3.5mm LTC Sync`** (shows `Press OK`) and press **OK / Right**.
3. The value briefly shows `Syncing...` (~0.2–0.4 s to lock 2 consecutive monotonic frames), pops up **`LTC timecode synced.`**, and displays the jammed timecode on the right while aligning `Preset`, `Free Run`, and `DF/NDF`.
4. Disconnect the LTC cable (re-attach any normal mic if desired) and shoot normally—recorded MP4 `tmcd` tracks and live OSD continue in `Free Run`.

---

## Source Layout & Validation Scope

- **Native source**: [`native/ltc-timecode-jam-sync/`](../../native/ltc-timecode-jam-sync/README.md) (`ltc_proto.h`, `ltc_sync_ap.{c,h}`, `ltc_tc_cp.c`, `pc_ltc_generator.py`, `reference-layout.json`).
- **Validation**:
  - End-to-end offline suites pass: waveforms generated by `pc_ltc_generator.py` across all frame rates decoded directly by compiled AArch64 `ltc_sync_ap` under 2× ASLR Unicorn, verifying DF/NDF math, ADT/DMM zero-leak cleanup, audio front-end save/restore, UIPC `0x200D` writes, CP `0xE9 "LTCT"` 2-pass tear-free reads, and S&Q Free-Run catch-up.
- **Boundaries**:
  - Operates in Movie / S&Q standby only (blocked while recording or USB Streaming).
  - After unplugging, accuracy follows the camera's internal crystal oscillator; re-jam periodically during multi-hour multi-cam shoots.
  - Default `80 ms` pipeline compensation is calibrated for the A7M4 3.5mm mic chain; verify exact frame offset with a slate/clap test when mixing external audio sources.
