# Method 26: In-Camera Double Exposure & Full-Screen Live View Ghost Overlay (4 Blend Modes)

[中文](README.md) · [Native Source & Architecture](../../native/double-exposure/README.md) · [Layout Manifest](../../native/double-exposure/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

> **Upstream attribution**: The full-screen live-view ghost overlay and in-camera double-exposure workflow is inspired by [`Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay`](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay), natively re-architected and authored from scratch for Sony ILCE-7M4 (A7 IV).

Stock Sony ILCE-7M4 (A7 IV) firmware lacks an in-camera double-exposure feature. This method adds a native 5-mode **`Shooting → Drive Mode → Double Exposure`** entry (`Group 0x05`, `MID 499 / 0x1f3`) plus **Still Fn Menu** customization (with Off/On tile icon state and crisp full-text sublist), providing **Average / Brighten / Darken / Additive** lossless-accelerated streaming NEON JPEG blending, a **hardware Z-order full-screen ghost overlay** (keeping HUD, AF boxes, waveform, and electronic level crisp on top), a **non-blocking OSD synthesis status pill**, and **manual Album single-playback long-press Delete blending**.

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph AP["AP Side: Native Menu, Ghost Layer, OSD Pill & Event FSM (me_dbl_ap / ghost / banner)"]
        MENU["Shooting -> Drive Mode -> Double Exposure (Group 0x05, MID 499 / 0x1f3) + Still Fn Menu
5 Modes: Off / Average / Brighten / Darken / Additive (/setting/me_dbl.dat)
34-Language UXC 0x0204E903..0x0204E910
Single Shooting only (0x0007FFFE) + JPEG/RAW+JPEG (grays out Main & Fn menus otherwise)"]
        GHOST["Hardware Z-Order Full-Screen Ghost Overlay (me_dbl_ghost.c)
Lazily inserts ZGH layer before 'AAA' (GPE composites HUD/AF cleanly on top)
Supports LCD 640x480 & EVF 640x428, landscape/CW/CCW portrait & flip mirror
Lock-free Dekker double-slot swap + /setting/ghost8.on power-cycle resume"]
        BANNER["Non-Blocking OSD Status Pill (me_dbl_banner.c)
Multiplexes libObj.so PRE_TRAMP (coexists cleanly with LCD Color Calibration)
Direct RGBA4444/8888 landscape & portrait toast: Blending / Saved / Failed / Size Mismatch"]
        FSM["0 Hz Event-Driven Worker (me_dbl_ap.c)
Hooks MPR StillWriteFinished + Playback ReadStillImage Delete long-press (>=0.9 s)
Stages via PrFILE2 -> Unix Socket /tmp_wbshd/me_dbl.sock
Writes new DCF JPEG to target slot and registers sidb + DcfNamer bitmap"]
        MENU --> FSM
        FSM --> GHOST
        FSM --> BANNER
    end

    subgraph DAEMON["Standalone AP Linux Daemon (/usr/ssh/me_dbl_daemon)"]
        RENDER["3-Tier Fast Ghost Renderer (me_dbl_ghost_render.c)
Tier 1 APP2 MPF preview (~30 ms) -> Tier 2 4x4 half-IDCT -> Tier 3 full decode
Emits 1,843,264 B 'MGH1' (Land/CW/CCW 3 planes, 4x4 Bayer RGBA4444)"]
        BLEND["Lossless-Accelerated ARM64 NEON 4-Mode JPEG Blender (me_dbl_jpeg.c + me_dbl_exif.c)
4B SWAR bitstream / 4:2:2 YCbCr NEON Avg fast path / 512 KiB transient mmap I/O
Supports SOF0/SOF1 & 4:4:4/4:2:2/4:2:0/4:4:0/gray (~1.4 MiB peak RAM at 33 MP)
Preserves EXIF/ICC, strips stale MPF, rebuilds 160x120 thumbnail, atomic write"]
    end

    FSM <-->|"800 B MED1 RPC / 64 B resp (/tmp_wbshd/me_dbl.sock)"| RENDER
    FSM <-->|"OP_BLEND_2SHOT"| BLEND
    RENDER -->|"mmap /tmp_wbshd/me_dbl_ghost.bin"| GHOST
    BLEND -->|"Standard JPEG + immediate Album visibility"| CARD["Originals 1 & 2 preserved + blended photo added in same slot"]
```

---

## Blend Modes & Interlocks

| Mode | Pixel Formula | Typical Use |
|---|---|---|
| **`Off`** | Stock passthrough (zero overhead) | Normal shooting |
| **`Average`** | `(A + B + 1) >> 1` | Balanced 50/50 double exposures and portraits |
| **`Brighten`** | `max(A, B)` | Bright highlights, light trails, or fireworks on dark scenes |
| **`Darken`** | `min(A, B)` | Silhouettes and dark textures over bright backgrounds |
| **`Additive`** | `min(255, A + B)` | Film-like cumulative exposure stacking |

- **Shooting interlocks & safety**:
  - **File format**: Requires JPEG output (`JPEG`, `RAW+JPEG`, or dual-slot Sort with at least one slot writing JPEG). In RAW-only or HEIF modes both Main Menu and Still Fn Menu gray out (even if currently ON) with `JPEG or RAW+JPEG only`.
  - **Drive mode guard**: Strictly requires **Single Shooting** (`ME_DBL_CONT_BURST_MASK = 0x0007FFFE`). In **Self-Timer, Continuous Shooting (Lo/Mid/Hi/Hi+/HSB), and Bracketing** modes, both Main Menu and Still Fn Menu gray out (34-language `Unavailable in this Drive Mode`) and runtime capture silently suppresses blending while preserving the saved mode for automatic resumption back in Single Shooting.
  - **Off-toggle & concurrency hardening**: Generation counters (`cfg_flushed_gen` and `session_gen`) and power-off flush ensure toggling Off mid-session or powering off cleanly cancels pending pairs, unlocks menus, and flushes state deterministically.
  - **Bulb Timer exclusion**: Mutually exclusive with [Method 28 (Mechanical/EFCS Bulb Timer)](../28-bulb-timer/README.en.md).
  - **Non-destructive output**: Both original shots (and any accompanying RAW files) remain intact. The blended JPEG is written to the next unused DCF number in the same card slot and registered directly in `sidb` and `DcfNamer` for instant Album playback; Simultaneous dual-slot recording is deduplicated automatically.

---

## Usage

### 1. Live Two-Shot Automatic Blending (with Full-Screen Ghost Overlay)

1. Set still file format to **`JPEG`** or **`RAW+JPEG`** and Drive Mode to **`Single Shooting`**.
2. Open **`MENU → Shooting → Drive Mode → Double Exposure`** (or assign it to the **Still Fn Menu** under `Setup → Operation Customize → Fn Menu Settings`) and select **`Average`**, **`Brighten`**, **`Darken`**, or **`Additive`**.
3. Capture Shot 1: LCD and EVF display a translucent full-screen ghost of Shot 1 underneath all live-view HUD icons, AF frames, waveform, and level gauge (automatically tracking landscape/portrait/flip orientation).
4. Align and capture Shot 2: the ghost hides immediately, a non-blocking status pill displays `DBL EXP BLENDING...`, and on completion `DBL EXP SAVED` confirms the new blended JPEG in the active slot.

### 2. Manual Album Playback Blending (Long-Press Delete)

- With any blend mode selected (even if Drive Mode is currently Continuous Shooting), open **single-image Album playback**:
  - **Short press Delete (`< 0.9 s`)**: normal stock delete behavior.
  - **Long press Delete (`>= 0.9 s`)**: suppresses deletion and blends the current JPEG with the previous same-dimension JPEG using the active blend mode (dimension mismatches report `SIZE MISMATCH` via the status pill).

> **State & kill switch**: `/setting/ghost8.on` persists pending Shot-1 metadata across power cycles/sleep; creating `/setting/ghost8.off` disables the ghost overlay layer on demand without changing menu settings.

---

## Source Layout & Validation Scope

- **Native source**: [`native/double-exposure/`](../../native/double-exposure/README.md) (`me_dbl_proto.h`, `ap/me_dbl_{ap,banner,ghost}.{c,h}`, `daemon/me_dbl_{daemon,exif,ghost_render,jpeg,raw_thumb}.{c,h}`, `daemon/build_me_dbl_daemon.py`, `reference-layout.json`; the daemon also co-hosts 1296×864 Playback preview card rendering for [Method 23: Internal RAW Video](../23-internal-raw-video-cinemadng-sraw/README.en.md)).
- **Validation**:
  - Host & 33 MP real-photo JPEG benchmarks pass (`~1.4 MiB` peak working RAM at `7008×4672`, `~30 ms` Tier-1 MPF ghost render, bit-exact 4-mode ARM64 NEON parity, plus `--no-log` production daemon build audit).
  - Dual-ASLR AP Unicorn regressions pass across `MID 499` (`Group 0x05`) and 34×14 UXC strings, burst/format/Bulb Timer interlocks, full LCD/EVF DISP allowlists with 6-arg EVF scaling, OSD status pill & LCD Calibration coexistence, `sidb`/`DcfNamer` registration, and Playback Delete long-press.
- **Boundaries**:
  - Offline emulation and host 33 MP benchmarks pass; full field acceptance depends on on-camera testing.
  - Requires matching-resolution JPEG inputs (`JPEG` or `RAW+JPEG`); pure RAW and HEIF pixel blending are not supported.

## Attribution

Full-screen ghost overlay and in-camera double-exposure UX inspired by [`Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay`](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay).
