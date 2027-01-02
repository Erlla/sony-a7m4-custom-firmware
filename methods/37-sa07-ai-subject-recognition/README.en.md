# Method 37: SA07 Hardware Dictionary AI Subject Recognition (Custom `.afm` Models)

[中文](README.md) · [Native Source & Builder](../../native/sa07-ai-subject-recognition/README.md) · [SA07 Custom Model Training](../../sa07-af-training/README.en.md) · [Layout Manifest](../../native/sa07-ai-subject-recognition/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

> **Upstream Attribution (Apache-2.0)**: The `libaf.so` SA07 dictionary plugin (`src/af_core.c` and `include/*.h`) is ported from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (`9afeaf8b`) under the Apache License, Version 2.0. Complete license and Section 4(b) modification disclosures are retained in [`LICENSE`](../../native/sa07-ai-subject-recognition/LICENSE), [`NOTICE`](../../native/sa07-ai-subject-recognition/NOTICE), [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md), and [REFERENCES.md](../../REFERENCES.md). The Stage 1C `PH[28]` AP bridge (`sa07_af_ap.c`), unified root `/AFM` card scanning across CFexpress Type A & SD, case-insensitive `/cert/af` matching, and Warm Suspend drain are authored for this project's unified A7M4 mainline.

Stock Sony ILCE-7M4 (A7 IV) firmware ships only three subject-detection categories (`Human`, `Animal`, `Bird`). This method leverages BIONZ XR's native **SA07 hardware detection engine** via a standalone AP plugin **`/usr/lib/libaf.so`** and a lightweight Stage 1C bridge (**zero CP modifications**), allowing users to import and hot-swap compatible **`.afm` SA07 hardware AF dictionaries** from a memory card with zero additional CPU inference overhead while integrating seamlessly with Sony's Subject Detection menu, `Switch Subject Detection` checkboxes, custom-button/touch OSD cycling, and dynamic Fn/LiveView icons.

---

## Architecture & Zero-CP-Patch Design

```mermaid
flowchart TD
    subgraph CARD["Memory Card Root (CFexpress Type A Slot 1 & SD Slot 1 / Slot 2)"]
        AFM["X:/AFM/*.afm (both FAT32 and exFAT supported)"]
    end

    subgraph BRIDGE["Stage 1C PH[28] AP Bridge (sa07_af_ap.c, 9 Hooks, Zero CP Changes)"]
        BOOT["0x017379B0 Cold-Boot MenuDB_ctor Wrapper
Loads /log/libaf.so (override) or /usr/lib/libaf.so
Restores persisted /usr/sabin/ bind mounts before CP reads dictionaries"]
        MENU["Menu & Icon Hooks
0x01C15C18: 7-buffer layout injection of 'Manage AF Models' (1581, Focus tab only)
0x01C17668: Unblocks ui_id 1581..1586 while preserving legacy 0x050BBE50 fallback
0x0222122C: Screen 749 cursor-sync fallback past hidden status row 0
0x0242F2D4 / 0x0242F454: Dynamic Fn 12-tile & LiveView OSD subject icons
0x02E2F0F8 / 0x02E35EE8: Switch Subject Detection 526 checkbox get/set"]
        PWR["Warm Suspend Power Chain
sa07_af_quiesce_for_power_off -> bridge->on_power_off (2 s bounded drain)"]
    end

    subgraph PLUGIN["Standalone /usr/lib/libaf.so (af_core.c, GLIBC<=2.25, 0 LSE/RCPC)"]
        STORE["/cert/af/ Internal Model Store (case-insensitive af_streq_ci match)
Validated import/update/delete + persisted active.state & switch list"]
        SWAP["/usr/sabin/ Hardware Dictionary Bind-Mount Hot-Swap
BED / AED2 slot guard + unconditional stock dictionary fallback"]
    end

    AFM -->|"Import (auto-scans /AFM per slot)"| STORE
    BOOT --> PLUGIN
    MENU <-->|"160 B sa07_af_bridge_t"| PLUGIN
    PWR --> PLUGIN
    STORE --> SWAP --> CP["Stock CP SA07 Hardware Engine (Untouched)"]
```

---

## Key Capabilities

1. **Unified `/AFM` Card Root Folder (CFexpress Type A & SD Universal)**:
   - Place `.afm` model files in **`/AFM/`** at the root of **either a CFexpress Type A card (Slot 1) or an SD card (Slot 1 / Slot 2)** formatted as FAT32 or exFAT—no nested `SONY/PRO` or `PRIVATE/SONY/PRO` path distinction required.
   - Internal `/cert/af/` lookups use ASCII case-insensitive matching (`af_streq_ci`) so FAT32 uppercase short names (`CAR.AFM`) and exFAT lowercase names (`car.afm`) update cleanly without duplicates.
2. **Full Native Menu, Custom-Key & Icon Integration**:
   - Injects **`Manage AF Models`** (`ui_id 1581`) directly below `Face/Eye Subject` in **`MENU → Focus → Face/Eye AF`**, strictly scoped to Focus tab (`tab_type == 4`) and the Subject Detection group so registering Subject Detection in My Menu never collides.
   - Imported models integrate directly into the **Subject Detection list**, **Switch Subject Detection (`526`) checkboxes**, and **Custom Key / Touch OSD (`1373`) cycling**.
   - **Fn 12-tile menu** and **LCD / EVF Live View OSD** display matching dynamic subject icons.
3. **Zero CP Changes & Safe Stock Fallback**:
   - Leaves `CPAPP-B.BIN` completely untouched and retains stock `Human / Animal / Bird` detection.
   - Warm Suspend invokes `bridge->on_power_off` (2 s bounded drain) and serializes UI-thread imports against background work so `/cert/af` writes always complete cleanly.
   - Removing `/usr/lib/libaf.so` or creating `/log/disable_af` (or `/log/disable_plugins`) reverts cleanly to 100% stock behavior.

---

## Usage

1. Create an **`AFM`** directory at the root of a CFexpress Type A or SD card (Slot 1 or Slot 2) and copy your compatible `.afm` model files into **`X:/AFM/`** (this repository distributes no proprietary model files).
2. Insert the card, power on the camera, and open **`MENU → Focus → Face/Eye AF → Manage AF Models`**.
3. Select the slot to import, update, or remove `.afm` models.
4. Choose any imported model under **`Face/Eye Subject`** (or enable it under **`Switch Subject Detection`** to cycle via a custom key or touch OSD).

---

## Source Layout & Validation Scope

- **Native source**: [`native/sa07-ai-subject-recognition/`](../../native/sa07-ai-subject-recognition/README.md) (`src/af_core.c`, `include/*.h`, `ap/sa07_af_ap.c`, `build_sa07_af.py`, `LICENSE`, `NOTICE`, `reference-layout.json`).
- **Validation**:
  - Offline verification passes: `libaf.so` ELF/`GLIBC <= 2.25`/zero-ctor/single-export/Capstone 0-LSE & 0-RCPC audits plus 2× ASLR Stage 1C Unicorn regression covering all 9 AP bridge hooks, `1581..1586` unblock, My Menu 525 isolation, Screen 749 cursor fallback, Warm Suspend quiesce, and stock fallback.
  - On-camera verified on Sony ILCE-7M4 across unified `/AFM` CFexpress Type A & SD import, `Manage AF Models` UI, live subject switching, Fn/OSD icons, and My Menu coexistence.
- **Boundaries**:
  - This project publishes open-source plugin and bridge code only—no `.afm` model weights are bundled.
  - Recognition coverage and accuracy depend on the user-supplied `.afm` dictionary and the camera's SA07 hardware engine; bound to the verified ILCE-7M4 `6.02`-derived unified main layout.
