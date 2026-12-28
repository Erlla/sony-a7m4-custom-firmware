# Method 27: Third-Party Lens White-Balance Compensation (`3rd-Party Lens WB` / `LENSWB.BIN`)

[中文](README.md) · [Native Source & Architecture](../../native/third-party-lens-wb/README.md) · [Layout Manifest](../../native/third-party-lens-wb/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

> **Upstream attribution**: The `LWBC v1` table format, `0xE7 "LWBC"` IPC protocol, and `LensWB-Studio.html` calibration workflow are ported from [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) and adapted to Sony ILCE-7M4 (A7 IV) CP/AP layouts with automatic card-root import and live lens-swap refresh.

Many third-party E-mount lenses do not report Sony's optical-transmittance R/B compensation constants accurately, causing subtle green/yellow or magenta AWB shifts. This method adds a native **`3rd-Party Lens WB`** toggle (`MID 169 / pub 0x0a8`) inside **`Shooting → Image Quality/Rec → Lens Comp.`** (directly below `Distortion Comp.`), matching the mounted lens's EXIF `LensModel` against an internal table and overriding `(R_Q8, B_Q8)` at CP's lens-transmittance getter (`0x00982cf0`). When Off, empty, or mounted with a stock/unlisted lens, camera behavior remains 100% stock passthrough.

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph SD["Card Root LENSWB.BIN (LWBC v1, 16..696 B)"]
        FILE["100% compatible with Hearts-Ace LensWB-Studio.html
Up to 10 lens entries (68 B each: 64 B ASCII LensModel + R_Q8 + B_Q8) + IEEE CRC-32
Slot 1 takes priority over Slot 2; 0-byte LENSWB.BIN clears internal table"]
    end

    subgraph AP["AP Side: Drive-Edge Scanner, Persistence & Dynamic Menu (lenswb_ap.c)"]
        IMPORT["Zero-stall cold boot + pure-RAM drive-letter edge scan (~500 ms Fsys_GetDriveLetter)
Handles delayed card mount, USB MSC remount, hot-swap & Warm Resume rescan
Byte-exact dedup -> atomic /setting/LENSWB.BIN & /setting/LENSWB_CFG.BIN"]
        MENU["Shooting -> Image Quality/Rec -> Lens Comp. -> 3rd-Party Lens WB (MID 169 / pub 0x0a8)
34-Language UXC 0x0204E911..0x0204E917
4-state dynamic help text + live Lens Comp. menu repaint on swap/import
Grays out as Off on stock/unmatched lenses while remembering user toggle"]
        IMPORT --> MENU
    end

    subgraph CP["CP Side: Lock-Free Transmittance WB Override (lenswb_cp.c + lenswb_cp_hooks.S)"]
        RX["0xE7 'LWBC' OSAL IPC (queue 0x90030001, FNV-1a-32 verified)
op=1 LENS_NOTIFY (CP->AP, 80 B): reports live EXIF LensModel + CRC-32
op=2 SET_WB (AP->CP, 24 B): applies matched R_Q8/B_Q8 (clamped 209..303, 256=1.0x)
op=3 QUERY_LENS (AP->CP, 16 B): queries / resyncs on Warm Resume"]
        HOOK["Lock-free read-only exit hook (0x00982CF0)
Enforces A7M4 BK4 PRM 0x01229218 legal bounds (209..303)
Clears active_override before hot-swap notify; 100% stock when Off/unmatched"]
        RX --> HOOK
    end

    FILE -->|"Read-only import (never deletes SD file)"| IMPORT
    MENU <-->|"0xE7 'LWBC' (AP 0x80020002 <-> CP 0x90030001)"| RX
```

---

## Key Capabilities & `LENSWB.BIN` Behavior

1. **100% Compatible with `LensWB-Studio.html` (`LWBC v1`)**:
   - Format: 16-byte header (`"LWBC"`, version `1`, entry size `68 B`, `0..10` entries, IEEE 802.3 CRC-32) followed by up to 10 68-byte entries (`name[64]` normalized ASCII `LensModel`, `r_q8`, `b_q8`, unity `256 = 1.0x`).
   - File parser accepts `180..350` and clamps gains sent to CP strictly to Sony A7M4 AWB BK4 PRM (`0x01229218`) bounds **`209..303`**.
2. **Automatic Card-Root Import, Persistence & Zero-Byte Clear**:
   - Place **`LENSWB.BIN`** in the **root of your memory card** (Slot 1 takes priority over Slot 2). The camera detects card insertion / boot / Warm Resume, imports the file read-only (never deleting the SD copy), and atomically writes `/setting/LENSWB.BIN` only when contents differ (zero redundant eMMC writes).
   - **Clear stored table**: place a **0-byte `LENSWB.BIN`** at card root to atomically clear the stored table and disable the toggle.
   - Once imported, calibration stays persisted internally even when using cards without `LENSWB.BIN`.
3. **Automatic Hot-Swap Handling & 4-State Dynamic Help**:
   - Under `Shooting → Image Quality/Rec → Lens Comp. → 3rd-Party Lens WB`, contextual help reflects live status:
     1. No table imported: `No LENSWB.BIN imported (SD root)` (grayed out);
     2. Manual/uncommunicating lens: `No lens model info (disabled)` (grayed out);
     3. OEM or unlisted lens: `No matching lens data (disabled)` (grayed out as Off, CP reverts to stock passthrough while preserving the user's saved On preference);
     4. Matched third-party lens: `Matched lens calibration; live On/Off` (active, auto-restores when swapping back from an OEM lens).

---

## Usage

1. Generate **`LENSWB.BIN`** for your third-party E-mount lens(es) using **`LensWB-Studio.html`** from [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware).
2. Copy `LENSWB.BIN` to the **root of your memory card** (Slot 1 preferred), insert the card, and power on (or wait ~1 s after hot-inserting).
3. Mount a calibrated third-party lens and open **`MENU → Shooting → Image Quality/Rec → Lens Comp. → 3rd-Party Lens WB`**, then set it to **`On`**.
4. To update profiles, insert a card with a newer `LENSWB.BIN`; to clear the internal table, insert a card with a 0-byte `LENSWB.BIN`.

---

## Source Layout & Validation Scope

- **Native source**: [`native/third-party-lens-wb/`](../../native/third-party-lens-wb/README.md) (`lenswb_proto.h`, `lenswb_ap.{c,h}`, `lenswb_cp.c`, `lenswb_cp_hooks.S`, `reference-layout.json`).
- **Validation**:
  - CP ARMv7 Thumb-2 and AP 2× ASLR Unicorn regressions pass (`0x00982cf0` exit override, 209..303 clamping, `0xE7 "LWBC"` CRC/FNV-1a validation, zero-stall cold boot + drive-letter edge retries, 0-byte clear, zero redundant eMMC writes, Warm Suspend `0 Hz` / Warm Resume rescan, and OEM/third-party lens hot-swap restore).
- **Boundaries**:
  - Offline dual-ASLR emulation verified; color accuracy depends on lens-specific `LENSWB.BIN` measurements and on-camera verification.
  - Applies only to electronic E-mount lenses reporting an ASCII EXIF `LensModel`.

## Attribution

`LWBC v1` table format, `0xE7` wire protocol, and `LensWB-Studio.html` workflow ported from [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware).
