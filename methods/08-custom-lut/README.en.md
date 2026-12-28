# Custom LUTs: SD import and independent adjustments

[中文](README.md) · [Implementation](IMPLEMENTATION.md) · [JSON contract](FORMAT.md) · [Integration](INTEGRATION.md) · [Training results](../../docs/custom-lut-training/README.en.md) · [Agent training method](../../docs/custom-lut-training/AGENT_TRAINING.en.md) · [Interface language resources](UI-LANGUAGES.en.md) · [Joystick and dial input](INPUT.en.md) · [34-language rename & Fn menu](FN-MENU.en.md)

See the [runtime cleanup method](RUNTIME-CLEANUP.en.md) for the source reductions and current component identities. The maintainer tested the cleaned integrated firmware and reported normal operation with no observed problems.

Adds Custom LUTS under Exposure/Color → Color/Tone on the Sony A7 IV (ILCE-7M4).

- Import individually converted **JSON LUT files from an SD card**, one file per look.
- Each look has **eight native adjustments plus one strength control**. The preview shows eight values; the detailed editor shows all nine.
- The **first use after powering on takes approximately one second to load** with timing varying by file, card and camera state.
- **16 custom slots**, replaceable whenever needed. Imported looks and per-slot settings persist internally, so later use does not require the original SD file.

## Operation

On builds with the shortcut, open Custom Key/Dial Set. for stills or movies and assign Custom LUTS / Custom Creative Look under Color/Tone to a camera button. On builds with [34-language renaming and Fn-menu integration](FN-MENU.en.md), the menu title is aligned across all 34 languages (e.g., "Custom Creative Look") and `MID 1589` can also be added under Fn Menu Settings → Exposure/Color → Color/Tone. The custom-button route was confirmed on an ILCE-7M4; the 34-language rename and Fn-grid activation have passed offline dual-ASLR emulation and remain pending on-camera verification. [Shortcut registration and routing](IMPLEMENTATION.md#lut-shortcut)

Put converted `.json` files in `PRIVATE/M4ROOT/GENERAL/LUT/`. Open Custom LUTS, press Left to enter import, choose the card and file, and follow the on-camera import/replacement flow. Select a look using direction keys, the joystick, a dial or the left touch column. Press Right for the detailed editor, select a control with Left/Right, and change it with Up/Down, a dial or the on-screen controls. A right dial turn moves down in lists or increases the selected adjustment; a left turn does the reverse. Confirm saves; Cancel restores the previous selection/settings. Reset restores the look's defaults and 100% strength. The deletion page supports removing the current look or clearing all looks.

Contrast, highlights, shadows and saturation range from −9 to +9; fade, sharpness and clarity from 0 to 9; sharpness range from 1 to 5. Strength runs from 10% to 100% in 10% steps. Lower strength approaches **fixed factory ST defaults**, independently of the user's current ST adjustments.

Each slot independently retains its eight adjustments and strength. Ordinary `.cube` or DCP files must first be converted to the native JSON contract; renaming a file is not conversion. Format validity does not establish color-match quality.

Compiled base results persist internally for reuse after power-on. All eight adjustments and strength remain available and independently saved.

## File size and count requirements

| Item | Current requirement |
| --- | --- |
| Each look file | A valid, nonempty UTF-8 native JSON, **at most 128 KiB (131,072 bytes, inclusive)**; measured per extracted file, not by archive size |
| SD import directory | **At most 256 directory entries** in `PRIVATE/M4ROOT/GENERAL/LUT/`; non-JSON files and subdirectories count too. Subdirectories are not scanned recursively |
| Stored in camera | **16 custom-look slots**, replaceable or deletable; Off does not occupy a look slot |
| Filename | **At most 63 UTF-8 bytes including `.json`**; multibyte names are limited by bytes, not character count. Extension matching is case-insensitive |

Extract the look package first and place the desired JSON files directly in that directory. Exceeding the entry limit **fails the scan rather than showing only the first 256 entries**. Add files in batches and keep archives, documentation and unnecessary subdirectories elsewhere. The camera still stores at most 16 looks at once; the card can hold more import candidates.

An oversized or invalid JSON file can cause the scan or import to fail. Firmware built with [SD import list fast scan](../../native/lut-sd-read/README.md) lists candidates by filename and reports these errors when you select the file and confirm the import. If a file is missing, check its name, native format and location. These are separate limits for each file, the designated import directory and camera slots—not a limit on the total files on the SD card.

## Camera photographs

Supplied and authorized by the maintainer. Displayed look names are examples, not distributed presets or claims of commercial-preset equivalence.

| Menu entry | Preview |
| --- | --- |
| ![Menu entry](images/menu-location.png) | ![Preview](images/preview.png) |
| Nine-control editor | Strength |
| ![Adjustments](images/adjustments.png) | ![Strength](images/strength.png) |
| Card selection | JSON selection |
| ![Card](images/card-selection.png) | ![File](images/file-selection.png) |

## Implementation resources

Includes implementation and modification locations, component identities, a [CP atomic cache core](../../native/custom-lut/README.md), an [AP compiled-result cache](../../native/persistent-cache/README.md), and camera UI photographs. It does not distribute complete manufacturer programs, color tables or firmware packages, and does not add a complete one-command firmware builder.

Follow the [integration notes](INTEGRATION.md) when combining methods.

## Touch selection

Touch the left number column to select Off or slots 01–16; the look name and preview follow the selection. OK saves, while MENU cancels back to the committed choice. Empty slots remain selectable for import. The maintainer confirmed the reported number-column touch issue is resolved.

See the authored source and exact [menu UI components](../../native/menu-ui-fixes/README.md) and the [integration order](INTEGRATION.md).

## 4K 60P Horizontal White-Line Fix (CP 3D-Grid SRAM Upload Dedup)

When using a 3D-grid Custom Creative Look in 4K 60P video, `grid_bind.c` unconditionally sets `param[0x24] = 1` on every frame, causing `0x3D20EC → 0x6DB6EA` to assert `[mmio+0xAD40] = 1` (CPU SRAM lockout for the 405-point 3D-grid SRAM) at 60 Hz during active scanout (`y ≈ 1745..1800`) and producing a 2–3 px full-width bright line.

- **Fix**: Implemented in [`native/open-gate/og_cp_branch.c`](../../native/open-gate/og_cp_branch.c), [`og_cp_gates.S`](../../native/open-gate/og_cp_gates.S), and [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py). Two cold-boot-safe permanent-RX gates in `0x00BA33E0..0x00BA35F0` (strictly keeping `0x0011C000..0x0011E000` untouched because boot remaps it `RW, XN=1`) hook `0x3D20B0` (`0x6DB656`) and `0x3D20EC` (`0x6DB6EA`) with a 2-slot per-MMIO 64-bit hash cache at `0x00117120`: unchanged grids skip redundant SRAM lockouts, while any look/strength/mode change or ISP reset uploads immediately.

## Picture Profile / Log Shooting Exclusion, Inhibit Caution & `MR → PP` Oversaturation Fix

On earlier builds, selecting a Custom Creative Look while a Picture Profile was enabled left the UI stuck on "Processing...", and switching from `MR1` (Custom CL ON, PP OFF) to `M` (PP ON) could leave the Custom Creative Look color domain active and cause oversaturated video.

- **Fixes & upgrades (`6.19–6.10`)**:
  - **Menu placement & automatic gray-out (`6.04 / 6.07`)**: Moves `Custom Creative Look (MID 1589 / 0x635)` directly after stock `Creative Look (0x1F2)` in `Exposure/Color → Color/Tone`. Whenever Picture Profile or [Native Log Shooting (Method 16)](../16-native-3d-lut/README.en.md) is ON, Custom Creative Look is automatically grayed out and its `n6` domain is cleared (`ap_lut_sync_custcl_domain` / `port_lut_n6_effective_pp`), eliminating `MR1 → M (PP ON)` oversaturation.
  - **Stock inhibit-reason popup (`6.08 / 6.09`)**: Sets `MID 1589` leaf `+0x68 = 0x3E89` and hooks `0x01C0EC78` (`port_custcl_disabled_caution`) to route clicks on grayed-out Custom Creative Look through stock Creative Look `vt[0]` (arg `0x0690`), displaying Sony's exact inhibit-reason dialog (verified on-camera on `6.09`).
  - **Fallback hang guard retained (`6.19 / 6.20`)**: Retains `0x09006460` / `0x0903E118` / `0x0904ED00` and localized UXC notice `0x0204E89A` (*"Picture Profile On: Look inactive"*) while preserving all stock Creative Look hints when Picture Profile is Off.

## Variable Gamma Endpoints (AP + CP)

Earlier builds hardcoded factory Gamma curve endpoints (`122844` for live, `130944` / `130945` for photo), rejecting migrated native parameter JSONs whose valid curve ends at another 18-bit value (e.g., `130944` on live or `131071` on photo) with AP `p4_json_compile` returning `-11 (P4J_NATIVE)`.

- **Fix**: See [variable Gamma endpoints source & guide](../../native/custom-lut/gamma-endpoints/README.md) ([layout manifest](../../native/custom-lut/gamma-endpoints/reference-layout.json)). Fixed-endpoint checks are removed on both AP (`lut_gamma_endpoints.c`, replacing `0x0903bab8` `live_valid` and `0x0903d158` `gamma_valid`) and CP (`cp_gamma_endpoints.c` + `cp_gamma.ld`, in-place replacement of `0x00126070` / `0x001262a8` / `0x00126710` with CRC `0x00ba5a14` recomputed), allowing any nonzero 18-bit endpoint (`1..262143`) while keeping strict validation of `Y[0] == 0`, monotonicity, 128 intervals, `0x220 == Y[128]`, non-endpoint template bytes, and CP `10%..100%` strength blend bounds. Verified offline across dual-ASLR AP emulation and full-range CP emulation.

## Auto Review Custom Creative Look Fallback-to-ST Fix

When shooting stills with Custom Creative Look ON and Auto Review enabled on earlier builds (`≤ 6.38`), the saved photo carried the Custom Creative Look color while the immediate Auto Review preview fell back to stock **ST (Standard)** color.

- **Root cause (`cpapp-b.bin`)**: Mechanical-shutter Auto Review runs through the PreReview pipeline (`0x0041fe30..0x00420238`), which missed two Custom Creative Look hooks:
  1. The PreReview Tone/Gamma builder at `0x0079d918` did not call `p3_photo_tone_defaults` (`0x00119805`).
  2. The 3D-LUT grid bind site at `0x0022325c` calls `p3_grid_bind_frame` (`0x0011c4cd`), which only admitted main still frames (`q[12] == 6, meta[11] == 3`) and rejected PreReview frames (`q[12] == 0x0b, meta[11] == 1`).
- **Fix**: Implemented in [`native/open-gate/autoreview_cl.c`](../../native/open-gate/autoreview_cl.c) and [`autoreview_cl_hooks.S`](../../native/open-gate/autoreview_cl_hooks.S) (built into the CP Extension by [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py)):
  - Hooks `0x0079d918` to invoke `p3_photo_tone_defaults` on PreReview Tone/Gamma builds;
  - Hooks `0x0022325c` to pass stack-copied `q_copy[12] = 6, meta_copy[11] = 3` into `0x0011c4cd`, write `ready[1] = enable`, and resume `0x002233a9` with the exact stock register contract (non-PreReview frames chain unchanged to `0x00ba55c1`);
  - Zero bytes touched inside `0x00118000..0x0011e000` (zero CRC impact). Verified via CP Unicorn emulation and on-camera testing on ILCE-7M4 (`6.39`).

## Dual-Path Root `CLOOK/` Import & Cross-Mode Color Isolation

- **Dual-path root `CLOOK/` import**: Alongside `PRIVATE/M4ROOT/GENERAL/LUT/` (and CFexpress `M4ROOT/GENERAL/LUT/`), unified mainline (`ap_media_dual_paths.c`) scans a root **`CLOOK/`** folder on both SD and CFexpress Type A cards with case-insensitive deduplication (`CLOOK/` takes precedence).
- **Isolation across Video Log Shooting & Album Playback**: When returning to Still mode after Movie Log Shooting (including S-Log3 and [Method 25: ARRI / RED Log](../25-arri-red-custom-log/README.en.md)) or Album playback, `ap_lut_uipc.c` gates `Bulk4063` Custom CL resync strictly to live shooting (`REC_STILL` / `REC_MOVIE`) and restores Still Custom Creative Look state cleanly via `CMD 0x4057` without cross-contaminating Video `Select LUT`.
