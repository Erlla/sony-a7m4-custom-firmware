# Custom Creative Look Renaming & Fn-Menu Activation Source

This directory provides the authored source for two composable UI updates documented in [FN-MENU.md](../../../methods/08-custom-lut/FN-MENU.md) ([English](../../../methods/08-custom-lut/FN-MENU.en.md)) and [methods/06-custom-sounds/IMPLEMENTATION.md](../../../methods/06-custom-sounds/IMPLEMENTATION.md#sound-fn-menu):

- `creative_look_names.json` and `rename_uxc.py`: In-place DWORD-aligned replacement of `0x0204E85E` across all 34 common `share/app/string_<lang>.uxc` banks and `0x0200AB75` (retaining the `\ue662` icon prefix) across all 68 `share/app/string_<lang>_{horizontal,vertical}.uxc` banks, aligning the menu title with Sony's native Creative Look terminology across 34 languages.
- `fn_grid_req.c`: Freestanding AArch64 C implementation of `port_fn_grid_req`, hooked at `appFw.so` VA `0x021AE62C` (`bl 0x021ADB9C`). When a custom tile (`MID 1589` Custom Creative Look, `MID 1592` Custom Shutter Sound, or `MID 1595` Custom Focus Sound) is selected from the 12-tile Fn grid, it rewrites the page request to `0x2D6` and writes tag `2`, `3`, or `4` into `+0x12` of the queued scene-manager record so the existing `native/custom-lut/shortcuts/menu_request.S` path opens the corresponding page cleanly.

## Usage

### 1. Rename UXC banks offline

```powershell
python native/custom-lut/fn-menu/rename_uxc.py --input-dir local/uxc-in --output-dir output/uxc-renamed --report output/uxc-rename-report.json
```

`--input-dir` should contain locally extracted `string_<lang>.uxc` (34 common banks with LUT UI language resources) and/or `string_<lang>_{horizontal,vertical}.uxc` (68 orientation banks). Existing deduplicated records, sound strings, aspect strings and unrelated entries remain byte-identical.

### 2. Compile `fn_grid_req.c`

```powershell
zig cc -target aarch64-freestanding-none -O2 -fno-lto -mgeneral-regs-only -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -c native/custom-lut/fn-menu/fn_grid_req.c -o output/fn_grid_req.o
```

Link `fn_grid_req.o` with your combined AP RX segment, providing `native_fn_grid_mid_ptr = 0x028F18F0` and `previous_fn_grid_req = 0x021ADB9C`, then patch `0x021AE62C` to `bl port_fn_grid_req` alongside the Fn-menu table and icon edits in [FN-MENU.md](../../../methods/08-custom-lut/FN-MENU.md) and [methods/06-custom-sounds/IMPLEMENTATION.md](../../../methods/06-custom-sounds/IMPLEMENTATION.md#sound-fn-menu).
