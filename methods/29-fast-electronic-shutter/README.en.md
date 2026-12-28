# Method 29: Fast Electronic Shutter (Native 1/10000–1/25600 s Dial & Auto 12-Bit Readout)

[中文](README.md) · [Native Source & Architecture](../../native/fast-electronic-shutter/README.md) · [Layout Manifest](../../native/fast-electronic-shutter/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

Stock Sony ILCE-7M4 (A7 IV) firmware caps electronic-shutter still shooting at `1/8000 s` (`0x1D00`). This method introduces a **100% stateless CP dynamic shutter-ceiling engine** (0 B RW RAM, no extra menu switch, stacked-sensor flag untouched) that extends the native shutter dial and AE limits up to **`1/25600 s`** in **Electronic Shutter / Silent Still mode**, automatically promotes exposures faster than `1/12800 s` to IMX710's factory 12-bit readout (`0xA100` / `0xA130`), and conservatively caps **Uncompressed RAW** at **`1/10000 s` (14-bit only)**.

---

## Architecture & Dynamic Ceiling Policy

```mermaid
flowchart TD
    subgraph POLICY["Stateless CP Dynamic Max-Tv Engine (es_cp.c + es_cp_hooks.S, 0 B RW RAM)"]
        CHECK["10 CP Hooks (AE gate 0x0077E75C / LV AE / Manual dial 0x002E6A50 / Leaf getters)
Evaluates live LiroSeq Still mode, E-Shutter flags (0x010FE8FC/900), and dual-slot formats
Keeps stacked-sensor flag [0x0148A4CE+4] == 0 strictly untouched"]
        MECH["Mechanical / EFCS / Movie / S&Q
Strictly locked at stock 1/8000 s (0x1D00) — 100% stock passthrough"]
        UNCOMP["Electronic Shutter + Uncompressed RAW (pure, RAW+J/H, or dual-slot mixed)
Capped at 1/10000 s (0x1D55) in 1/3-stop / 1/8000 s in 1/2-stop
Always stays 14-bit (never promoted to 12-bit)"]
        FAST["Electronic Shutter + JPEG / HEIF / cRAW / Lossless RAW (S/M/L)
Unlocked up to 1/25600 s (0x1EAA; snaps to 1/24000 s in 1/2-stop)
Active across M / S / A / P / Auto-ISO and Single / Burst / Bracket"]
        CHECK --> MECH
        CHECK --> UNCOMP
        CHECK --> FAST
    end

    subgraph PROMO["Auto 12-Bit Readout Promotion (hsb_cp.c)"]
        BIT14["Tv <= 1/12800 s (<= 0x1DAA): keeps factory 14-bit readout (unless HSB is On)"]
        BIT12["Tv > 1/12800 s (> 0x1DAA, 1/16000..1/25600 s):
SyncTask and SelectStillSensorMode auto-promote to factory 12-bit (0xA100 FF / 0xA130 APS-C)
Works independently even when High-Speed Burst (Method 22) is Off; excludes multi-frame modes"]
        FAST --> BIT14
        FAST --> BIT12
    end
```

---

## Shutter Ceiling & Bit-Depth Matrix

| Mode & File Format | 1/3-Stop Ceiling | 1/2-Stop Ceiling | Sensor Readout Bit Depth |
|---|---:|---:|---|
| **Mechanical / EFCS / Movie / S&Q** | **`1/8000 s`** (stock) | **`1/8000 s`** (stock) | 100% stock |
| **E-Shutter + Uncompressed RAW** (incl. RAW+JPEG/HEIF & mixed dual-slot) | **`1/10000 s`** (`0x1D55`) | **`1/8000 s`** (`0x1D00`) | **Strictly 14-bit** |
| **E-Shutter + JPEG / HEIF / cRAW / Lossless RAW (S/M/L)** | **`1/25600 s`** (`0x1EAA`: `1/10000`, `1/12800`, `1/16000`, `1/20000`, `1/25600`) | **`1/24000 s`** (on-grid) | `<= 1/12800 s` stays 14-bit; **`> 1/12800 s` auto-promotes to 12-bit (`0xA100` / `0xA130`)** |

- **Zero Extra Menus, Native Dial Control**: Turning on Electronic Shutter / Silent Shooting extends both the manual shutter dial and `A / P / Auto-ISO` ceilings immediately; switching back to Mechanical/EFCS, Movie, or S&Q restores `1/8000 s` on the very first tick.
- **High-Speed Burst (Method 22) Interop**: `hsb_select12_override` (`inAsync`) and `hsb_sync_promote_12bit` (`inSync`) in [`hsb_cp.c`](../../native/high-speed-burst/hsb_cp.c) automatically promote exposures with `Tv > 1/12800 s` (excluding Uncompressed RAW and multi-frame modes) to factory 12-bit readout regardless of whether [Method 22 (High-Speed Burst)](../22-high-speed-burst-20-30fps/README.en.md) is enabled.
- **Flash Sync Preserved**: Preserves Sony's exact flash-sync override (`r3_ovr`) paths without relaxing flash sync ceilings.

---

## Usage

1. In Still mode, enable **Electronic Shutter** (or **Silent Mode**).
2. In **`M`** or **`S`** mode, dial shutter speed beyond `1/8000 s` up to **`1/10000`–`1/25600 s`** (capped at `1/10000 s` for **Uncompressed RAW**); **`A` / `P`** modes automatically use the extended ceiling in bright light.
3. Switching to Mechanical/EFCS, Movie, or S&Q automatically returns the maximum shutter speed to `1/8000 s`.

---

## Source Layout & Validation Scope

- **Native source**: [`native/fast-electronic-shutter/`](../../native/fast-electronic-shutter/README.md) (`es_cp.c`, `es_cp_hooks.S`, `reference-layout.json`) and 12-bit auto-promotion interop in [`native/high-speed-burst/`](../../native/high-speed-burst/README.md) (`hsb_cp.c`, `hsb_cp_hooks.S`).
- **Validation**:
  - CP ARMv7 Thumb-2 Unicorn regressions pass across all 10 CP hooks, tick-1 Mechanical/Movie/S&Q `1/8000 s` containment, Uncompressed RAW `1/10000 s` 14-bit capping, 1/3-stop & 1/2-stop grid alignment, flash-sync preservation, and `hsb_cp.c` `> 1/12800 s` 12-bit `inAsync`/`inSync` parity.
- **Boundaries**:
  - Offline emulation verified; exposure linearity and artificial-light flicker banding at `1/16000–1/25600 s` remain subject to IMX710's non-stacked rolling readout and on-camera field testing.
