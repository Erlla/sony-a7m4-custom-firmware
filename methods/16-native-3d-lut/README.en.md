# Method 16: Native 17³ VFX MLUT 3D-LUT (Log Shooting, User `.cube` LUTs, Monitor Split & `PPLUT1–4`)

[中文](README.md) · [Four-core unified implementation](../11-open-gate/IMPLEMENTATION.md) · [Native source](../../native/open-gate/README.md) · [Back to methods](../../README.en.md#2-modification-methods)

> **Upstream attribution**: The AP UIPC/ISP synchronization bridge and CP VFX MLUT engine are ported from [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) (Apache-2.0) and adapted for unified A7 IV main firmware integration with Color/Tone menu reorganization, `Select LUT` Fn/Custom Key binding, Custom Creative Look mutual exclusion, and stability fixes.

Official Sony ILCE-7M4 (A7 IV) firmware retains most of Sony's FX3/FX30-style User 3D-LUT framework inside `appFw.so` and `CPAPP-B.BIN`, but disables it via `col19` menu masks, HAITA availability tables, no-op `Set*Lut` stubs, and an unwired CP MLUT engine. This method enables and hardens the **native 17×17×17 hardware VFX MLUT 3D-LUT** pipeline:

- **Native Log Shooting (Flexible ISO)**: Enables `S-Log3` (`S-Gamut3.Cine` / `S-Gamut3`) with native Base ISO 800 (`pp_min=20` ~ `pp_max=41 / ISO 102400`). Footage records in clean S-Log3 while `Display LUT` toggles real-time 3D-LUT monitoring on LCD / EVF / HDMI.
- **Built-in LUTs & 16 User `.cube` slots**: Supports Sony built-in `s709`, `709tone`, and `709(800%)`, plus importing standard **`17×17×17` or `33×33×33` `.cube`** files (up to 8 MB) via `Manage User LUTs`, persisted internally under the 500 MiB `/log/lut` partition with automatic disk cleanup on slot deletion.
- **`PPLUT1–4` baked output**: With Log Shooting OFF, selecting `PPLUT1–4` under Picture Profile bakes the linked User LUT directly into recorded footage (locked to `S-Gamut3.Cine` input gamut).
- **Reorganized Color/Tone menu & shortcuts**: Moves `Log Shooting Setting` into `Exposure/Color → Color/Tone` (Page 21), enables binding **`Select LUT` (`MID 501 / 0x1F5`)** to the Movie Fn Menu and Custom Keys, and grays out Custom Creative Look (`MID 1589`) with Sony's exact inhibit-reason caution whenever Picture Profile or Log Shooting is active.

---

## Control Plane & Hardware 3D-LUT Pipeline

```mermaid
flowchart TD
    subgraph AP["AP Control Plane (appFw.so: ap_lut_uipc.c + Menu/HAITA/Storage patches)"]
        MENU["Exposure/Color -> Color/Tone (Page 21, 9 rows)
DRO -> Creative Look -> Custom Creative Look -> Picture Profile
-> Log Shooting Setting -> Select LUT (Fn/Custom Key) -> Manage User LUTs -> Soft Skin"]
        STORAGE["Card .cube Import (17^3 / 33^3, <= 8 MB)
SD Card: PRIVATE/SONY/PRO/LUT/
CFexpress Type A: SONY/PRO/LUT/
MountLut/UmountLut -> persistent /log/lut (500 MiB)
0x3527420 delete hook unlinks all 9 per-slot files"]
        STUBS["4 Set*Lut Stubs (0x35E7A60..0x35E7A78)
Sends 56B 'LUT1' UIPC -> CP Task 160 (0x92AE085A)"]
        ISP["8 ISP Sync Hooks (PP 0x4056 / CL 0x402F / DRO 0x4010 / ISO 0x4029 / Bulk 0x4063)
Caches & restores DRO/CL/PP/ISO on exit or MR recall
Disables Custom Creative Look under Log/PP with stock 0x01C0EC78 inhibit popup"]
        MENU --> STUBS
        MENU --> ISP
        STORAGE --> STUBS
    end

    subgraph CP["CP Hardware Engine (CPAPP-B.BIN Extension @ 0x02AF8000 RX)"]
        LOADER["CP Extension Loader (.boot_entry @ 0x1086D4 -> .stream @ 0x02AF8000 RX, W^X)
Auto-zeroed .bss @ 0x01566000 (single-writer DMA counters + Display OFF flag)"]
        ENGINE["vfx_mlut.c + vfx_mlut_hooks.S (10 hooks)
17x17x17 hardware VFX MLUT DMA load & per-frame apply
MLUT_DISPLAY_OFF keeps g[0xB98] strictly binary (0=PPLUT, 1=Log)
PPLUT1..4 forced to S-Gamut3.Cine; k60_mlut_dma_done heals late SMP IRQ"]
        LOADER --> ENGINE
    end

    subgraph OUT["Output Paths"]
        ENGINE -->|"Log Shooting + Display LUT ON"| MON["Real-time 3D-LUT preview on LCD / EVF / HDMI
Recorded video remains clean S-Log3 (optional embedded LUT)"]
        ENGINE -->|"PPLUT1–4"| BAKE["3D-LUT baked directly into recorded video & preview"]
    end

    STUBS -->|"UIPC 'LUT1'"| ENGINE
    ISP -->|"CMD 0x4056 / 0x4029 / 0x4063"| ENGINE
```

---

## Menu Layout & Mutual Exclusions

Unified main relocates `Page 0` (`Shooting → Image Quality/Rec`, `30 → 29` rows) and `Page 21` (`Exposure/Color → Color/Tone`, `8 → 9` rows) via exact 1-to-1 `.rela.dyn` moves so `Color/Tone` appears in the following order:

1. D-Range Optimizer (`0x1F1`)
2. Creative Look (`0x1F2`)
3. **Custom Creative Look (`0x635`)** — placed directly after Creative Look; **automatically grayed out when Picture Profile or Log Shooting is ON**, routing clicks through `0x01C0EC78` (`port_custcl_disabled_caution`) to stock Creative Look `vt[0]` (arg `0x0690`) for Sony's exact inhibit-reason popup.
4. Picture Profile (`0x1F4`, with `PPLUT1–4` enabled)
5. **Log Shooting Setting (`0x09B`)** — `Log Shooting`, `Color Gamut`, `Embed LUT File`
6. **Select LUT (`0x1F5`)** — enabled in Movie **Fn Menu Settings (`0x3F03351`)** and **Custom Key Settings (`0x3F44F9E`)**
7. **Manage User LUTs (`0x1F6`)** — import, edit, and delete `User1–User16`
8. Soft Skin Effect (`0x1F9`)

> `Display LUT (0x43C)` is also enabled in `Setup → Display Option`.

---

## Usage (Note Different Folders for SD vs CFexpress!)

### 1. Preparing & Importing `.cube` Files

Sony's native `appFw.so` parser (`model_user_lut_files`) scans **different root paths** depending on card type:

| Card type | `.cube` folder from card root | Format & limits |
|---|---|---|
| **SD card** (`media_type == 3`) | `PRIVATE/SONY/PRO/LUT/` | Standard `.cube` 3D LUT, `LUT_3D_SIZE` must be **`17` or `33`**, max **`8 MB`**, values `[0.0, 1.0]` |
| **CFexpress Type A** (`media_type == 9`) | `SONY/PRO/LUT/` (**no `PRIVATE` prefix**) | Same limits; ASCII alphanumeric/underscore filenames without spaces recommended |

1. Copy `.cube` files into the matching folder, insert the card, and switch to **Movie mode**.
2. Open `MENU → Exposure/Color → Color/Tone → Manage User LUTs → Import/Edit`, choose a `User1–User16` slot, and import from the card. Imported LUTs are persisted internally under `/log/lut` (`/dev/nflasha11`, 500 MiB VFAT RW with ample room for all 16 `33³` `.cube` LUTs) and survive card swaps/formatting; deleting a slot in `Manage User LUTs` removes its files from disk immediately.

### 2. Two Shooting Workflows

- **Workflow A (Log Shooting + Monitor-only LUT)**:
  1. Open `Exposure/Color → Color/Tone → Log Shooting Setting`, set `Log Shooting` to **On (Flexible ISO)**, and select `S-Gamut3.Cine` or `S-Gamut3`.
  2. Pick a LUT in `Select LUT` (or via Fn / Custom Key) and enable `Display LUT`.
  3. LCD / EVF / HDMI show the graded preview while the recorded file stays clean S-Log3.
- **Workflow B (`PPLUT1–4` Baked Output)**:
  1. Keep `Log Shooting` **Off**.
  2. In `Picture Profile`, choose `PPLUT1`–`PPLUT4` and assign your desired User LUT to bake the 3D-LUT directly into recorded clips.

> **Difference from [Method 08 (Custom Creative Look)](../08-custom-lut/README.en.md)**: Method 08 uses converted JSON looks through Sony's Creative Look pipeline and works for **both Stills and Video** with 8 fine-tuning parameters + strength. Method 16 enables Sony's native **video hardware 17³ VFX MLUT** for direct `.cube` import, S-Log3 monitor split, and `PPLUT1–4` baking. Both coexist with automatic mutual exclusion.

---

## Key Fixes & Validation Scope

- **On-camera verified (`6.21 / 6.04 / 6.07 / 6.08 / 6.09`)**:
  - `.cube` import (SD & CFexpress Type A), Log Shooting + `Display LUT` monitoring, `PPLUT1–4` baking, Page 21 `Color/Tone` reorganization, and `Select LUT` Fn/Custom Key binding.
  - `6.07`: Fixed `MR1 (Custom CL ON, PP OFF) → M (PP ON)` Custom Creative Look oversaturation (`ap_lut_sync_custcl_domain`).
  - `6.08`: Added `DmmCfg.bin` `Pool 0xaa` (`8 × 28.875 MB`), eliminating severe stuttering in **5.7K OpenGate + S-Log3 / 3D-LUT** caused by DMM `0xFFFF8026` 6-buffer exhaustion.
  - `6.09`: Wired `0x01C0EC78` (`port_custcl_disabled_caution`) so disabled Custom Creative Look clicks display Sony's exact inhibit-reason popup.
- **`6.10` deep audit fixes (boot-verified on camera + offline CP/AP Unicorn dual-ASLR emulation)**:
  1. Unconditionally overrides S-Log3 PP when Log Shooting / `PPLUT1..4` activates even if `PP1..PP11` was previously on, and caches/restores `DRO (0x4010)`, `CL (0x402F)`, `PP1..PP11 (0x4056)`, and PP-tagged `ISO (0x4029)` on exit.
  2. `ap_lut_sync_after_mr_load()` invalidates stale previous-slot caches before syncing after MR recall.
  3. CP `MLUT_DISPLAY_OFF (0x0156601C)` keeps `g[0xB98]` strictly binary (`0=PPLUT, 1=Log`) so toggling `Display LUT OFF → ON` with a User LUT takes effect on the next VD.
  4. Forces `PPLUT1..4` to `S-Gamut3.Cine` across AP (`a1[7]=0`) and CP.
  5. Splits CP MLUT DMA tracking into single-writer `MLUT_DMA_SENT` (`0x01566010`) / `MLUT_DMA_DONE` (`0x01566014`) with `k60_mlut_dma_done` healing late SMP interrupts.
- **`6.11` User 3D-LUT storage & delete cleanup fix (on-camera verified on `6.12` + offline Unicorn dual-ASLR emulation)**:
  1. **Migrated User 3D-LUT persistence from `/setting` to `/log/lut`**: `/setting` (`/dev/nflasha2`) is a 20 MiB FAT12 partition with only ~3.8 MiB free, filling up after 3–4 `33³` `.cube` imports. Both `MountLut` and all 12 path literals in the `0x8F80000` User LUT persistence module now target `/log/lut` (`/dev/nflasha11`, 500 MiB VFAT RW, > 480 MiB free), leaving Custom Creative Look (`/setting/clut/looks`) untouched.
  2. **Preserved SHF_MERGE `"AAA\0"` tail at `0x04B95C67`**: Stock `0x04B95C59..0x04B95C6A` (`"/usr/data/lut/AAA\0"`) shares its `"AAA\0"` suffix at `0x04B95C67` with UXEngine startup layer creation (`0x01869A84 → ux::core::ID::genID("AAA") → createLayer()`). Zero-padding across `0x04B95C67` causes a boot-time NULL dereference at `0x01869AA4`; writing `b'/log/lut/AAA\x00\x00AAA\x00'` (18 bytes) preserves `"AAA\0"` verbatim.
  3. **Added single-slot delete disk cleanup (`0x3527420 → port_user_lut_delete_cleanup`)**: Unlinks all 9 per-slot files (`LUT%03d.{LUT,cube}{,.bak,.tmp}` and `.slot%03d.{bin,tmp,bak}`) under `/log/lut/` so deleted slots reclaim disk space immediately and never resurrect on reboot.
- **`6.12` `PPLUT4 → MR1` color overlay & concurrent sync IPC deadlock fix (on-camera rapid-switching + 13-recording stress-test verified, 0 errors)**:
  1. **Eliminated `M(PPLUT4) → MR1(PP OFF + Custom Creative Look)` color overlay**: Switched CP `vfx_mlut.c` `CP_LOCK_MTX` from non-blocking `0x00549F50` (`pol_mtx`, silently dropping `LUT1` OFF messages under Mutex 30 contention) to Sony's blocking `0x00549D64` (`loc_mtx`); gated `mlut_desired_lookname()` on `g[0x200 / 4] != 0` (`pp_enable`); cleared `*MLUT_FW_LOOK` in `k60_mlut_off()`; tightened `drain_hold` (`g[0x60 / 4] == 0`), added `MLUT_OFF_STAGE 2 -> 1` retry reset, unconditionally cleared `g[0x60]` on `op=2 mode=2`, and made AP `ap_lut_sync_after_mr_load()` always push live `LUT1 op=2/1` to CP Task 160 on every MR recall.
  2. **Eliminated stock `ap_infra_exec_wait` (`0x035ED6E0`) AB-BA promise-steal deadlock**: Hooked `0x035ED798` (`port_infra_sync_enter`) and `0x035ED8E4` (`port_infra_sync_exit`) to serialize `reply != NULL` callers with `.bss` mutex `og_infra_sync_mtx` before RB-tree `0x8A99AE0` insertion and unlock LIFO after `0x8A999C8`, preventing permanent hang when the 50 Hz worker and `Seq 0xF3` call `CMD 0x4000` concurrently during rapid dial switching (verified on camera across 17 rapid dial switches in 4 s, 4 OpenGate transitions, and 13 recordings with 161/161 `cp_format` replies and `A=0` across all key UIPC queues).
- **Boundaries**:
  - Native 3D-LUT operates in **Movie / S&Q dial modes** only (Still mode and Direct Rec from Photo remain untouched).
  - Bound to the verified ILCE-7M4 `6.02`-derived unified layout (sources and builders in [`native/open-gate/README.md`](../../native/open-gate/README.md) and [`reference-layout.json`](../../native/open-gate/reference-layout.json)).

---

## Root `LUT/` Scanning, 4K FF Monitor Split & Album Playback

- **Dual-path `.cube` import**: Alongside Sony's SD `PRIVATE/SONY/PRO/LUT/` and CFexpress `SONY/PRO/LUT/` directories, unified mainline (`ap_media_dual_paths.c`) scans a unified root **`LUT/`** folder on both card types (on-camera verified).
- **`4K FF` (`0x5002`) Log monitor split**: In `XAVC S / HS 4K FF` with Log Shooting + `Display LUT` On, Main Rec (`IMYCO0 / SRC1`) records clean S-Log3 while LCD/EVF/HDMI monitoring (`IMYCO1`) routes through LUT-applied `SRC2` (or `SRC3` when 720p proxy occupies `SRC2`) (on-camera verified).
- **Album Movie Playback 17³ 3D-LUT**: Real-time 3D-LUT viewing for recorded S-Log3 and all 5 Custom Log (`0x41..0x45`) clips in Album; see [Method 21: Album Movie Playback 17³ 3D-LUT](../21-album-playback-3d-lut/README.en.md).
- **VFX MLUT `YC2RGB +0x00A0` zero-offset fix**: Explicitly clears `YC2RGB +0x00A0` whenever `L1D_A/B` is bypassed in both Camera Shooting and VEF Album Playback, eliminating shadow/black-level color shift with Custom Log LUTs.
- **Cine EI / Cine EI Quick & 5-profile Custom Log integration**: `Log Shooting Setting` now includes Dual Base ISO 800/3200 Cine EI / Cine EI Quick (see [Method 34](../34-cine-ei/README.en.md)) and 5 native ISP Custom Log profiles (ARRI LogC3, RED Log3G10, Panasonic V-Log, FUJIFILM F-Log2 & F-Log2 C; see [Method 25](../25-arri-red-custom-log/README.en.md)), automatically graying out S-Log3-only built-in LUTs and preventing bogus `SL3SG3*.cube` embedding while keeping Video `Select LUT` strictly isolated from Still Custom Creative Look ([Method 08](../08-custom-lut/README.en.md)) across mode and Album transitions.
