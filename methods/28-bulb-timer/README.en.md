# Method 28: Mechanical / EFCS Bulb Timer (`BULB Timer Settings`, 2–900 s)

[中文](README.md) · [Native Source & Architecture](../../native/bulb-timer/README.md) · [Layout Manifest](../../native/bulb-timer/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

Official Sony ILCE-7M4 (A7 IV) firmware hides its built-in `BULB Timer Settings` submenu (`MID 0x01bc / 0x01bd / 0x01be`) and stubs out the AP→CP timer IPC. This method unhides and relocates the native **Bulb Timer** submenu to **`Shooting → Drive Mode → BULB Timer Settings`** (`Group 0x05`, right after Double Exposure, using Sony's existing 34-language strings with zero new UXC entries) and pairs it with a CP 31 kHz hardware timer engine supporting **2–900 s** timed Bulb exposures—press and release the shutter once to start, with automatic stop at the target duration or instant early abort on a second shutter press.

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph AP["AP Side: Menu Relocation, Effective Mirroring & Persistence (blbt_ap.c)"]
        MENU["Shooting -> Drive Mode -> BULB Timer Settings (Group 0x05[11], MID 0x01bc)
├─ BULB Timer (MID 0x01bd, PRM 0x065e: 0=On, 1=Off)
└─ Exposure Time (MID 0x01be, PRM 0x23d7: 2..900 s, native scr 0x96 3-digit input)
Zero new UXC strings (reuses stock 34-language resources)"]
        GUARD["Runtime Interlocks & Effective PRM Mirroring
Silent Mode(0x0604=0) / E-Shutter(0x060a=1) / Burst & Bracket(0x05e3) / Double Exp(MID 499)
Mirrors effective PRM 0x065e=Off while blocked (preserving saved user preference)
Atomic /setting/BULB_TIMER.BIN persistence (16 B 'BLBT' + FNV-1a-32)"]
        STUB["Hooks sequence_set_bulb_timer (0x035E7AA0) & cancel (0x035E7AA8)
Sends 16 B 0xE6 'BLBT' (OP_SET / OP_CANCEL) to CP 0x90030001
Warm Suspend 0 Hz / Warm Resume zero-eMMC-I/O auto-resync"]
        MENU --> GUARD --> STUB
    end

    subgraph CP["CP Side: 31 kHz Hardware Bulb Timer FSM (bulb_timer_cp.c + bulb_timer_cp_hooks.S)"]
        RX["0xE6 'BLBT' OSAL IPC RX (queue 0x90030001)
Boot-zeroed 32 B RW state @ 0x00117040..0x0011705F"]
        GATE["CaptureStart (0x003F079A) / CaptureEnd (0x003F0B84) Guards
Strict gate: Mechanical/EFCS + live Tv in Bulb range [0x0A00, 0x0B00)
Suppresses 1st S2 release; 2nd S2 press or OP_CANCEL aborts immediately"]
        TIMER["Dual Exposure-Path Timing (31,000 ticks/s) + Accurate EXIF / LENR
Path A Split Bulb (0x00407674) & Path B Non-Split (0x0040754A)
Normal expiry keeps exact target EXIF; early abort saves live HW elapsed ticks
Long Exposure NR dark frames strictly isolated; EndRawSequence clears S2 latch"]
        RX --> GATE --> TIMER
    end

    STUB -->|"16 B 0xE6 'BLBT'"| RX
```

---

## Key Capabilities & Interlocks

1. **Native Menu Activation (Zero New UXC Strings)**:
   - Relocates Sony's dormant `BULB Timer Settings` (`MID 0x01bc`) into **`Shooting → Drive Mode`** (`Group 0x05`), enables all 5 `col19` flags, and reuses Sony's native 34-language labels and 3-digit `scr 0x96` duration picker (**`2–900 s`**).
   - Atomically saves `(en, sec)` to `/setting/BULB_TIMER.BIN` (`16 B` `'BLBT'` with FNV-1a-32), even when duration is edited while the toggle is Off or temporarily blocked.
2. **Mechanical / EFCS Hardware Timing & Clean Abort**:
   - **One-press start**: In `M` mode with shutter set to **`BULB`**, tap and release the shutter once (compatible with Single Self-Timer `2s / 5s / 10s` for shake-free starts).
   - **Instant early abort**: Pressing the shutter a second time (or canceling / powering off) ends exposure immediately and records true elapsed hardware exposure time in EXIF; normal expiry records the exact target duration and works cleanly with **Long Exposure NR (LENR)**.
   - **Normal shutter isolation**: Strictly gated on Mechanical/EFCS shutter and live Bulb Tv (`[0x0A00, 0x0B00)`); timed shutters (`30 s..1/8000 s`) and Movie/S&Q pass through 100% untouched.
3. **Automatic Interlocks & Non-Destructive Restore**:
   - Automatically grays out and mirrors effective `PRM 0x065e = Off` whenever **Silent Mode**, **Electronic Shutter**, **Continuous Shooting / Single or Continuous Bracketing** (`BLBT_DRIVE_DISALLOW_MASK = 0x0007FFDE`, permitting only Single Shooting & Self-Timer Single), or [Method 26 (Double Exposure)](../26-double-exposure/README.en.md) is active, preserving the user's saved configuration and automatically restoring it once unblocked.

---

## Usage

1. In Still mode, ensure **Mechanical** or **EFCS** shutter is active (Silent Mode Off) and Drive Mode is **Single Shooting** (or **Self-Timer: Single**).
2. Open **`MENU → Shooting → Drive Mode → BULB Timer Settings`**:
   - Set **`BULB Timer`** to **`On`**;
   - Open **`Exposure Time`** and enter the target duration (`2`–`900` seconds).
3. Switch the mode dial to **`M`** and turn the shutter dial past `30"` to **`BULB`**.
4. Tap and release the shutter to begin the timed exposure; press the shutter again at any time to stop early.

---

## Source Layout & Validation Scope

- **Native source**: [`native/bulb-timer/`](../../native/bulb-timer/README.md) (`blbt_proto.h`, `blbt_ap.{c,h}`, `bulb_timer_cp.c`, `bulb_timer_cp_hooks.S`, `reference-layout.json`).
- **Validation**:
  - CP ARMv7 Thumb-2 and AP 2× ASLR Unicorn regressions pass (Group `0x05[11]` relocation + `TableA`/`TableB` sync, `0xE6 "BLBT"` IPC, Path A Split & Path B Non-Split timing, 2nd-press abort, LENR isolation, rejected-capture rollback, `EndRawSequence` S2 latch cleanup, effective PRM mirroring, and Warm Suspend/Resume sync).
- **Boundaries**:
  - Offline dual-ASLR emulation verified; final field timing behavior is subject to on-camera verification.
  - Supports Mechanical and EFCS shutters only (Sony's electronic shutter does not support Bulb mode).
