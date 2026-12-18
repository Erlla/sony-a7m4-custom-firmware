# 34-Language Custom Creative Look Renaming & Fn-Menu Integration

[中文](FN-MENU.md) · [Custom LUT overview](README.en.md) · [Implementation](IMPLEMENTATION.md) · [Native source and script](../../native/custom-lut/fn-menu/README.md)

This method adds two UI improvements on top of an ILCE-7M4 combined AP and language-bank set that already includes the custom LUT selector, custom button shortcuts and localized LUT resources:

1. **Rename across all 34 languages to "Custom Creative Look"**: Replaces the older "Custom LUTs / 自定义LUTS" title across all 34 common UXC banks and 68 horizontal/vertical UXC banks (102 files total) using Sony's native Creative Look (`0x021C6E35`) terminology in each language.
2. **Expose `MID 1589` in Fn Menu Settings and the 12-tile Fn grid**: Registers `MID 1589` under Exposure/Color → Color/Tone, assigns the stock Creative Look icon, and routes confirmation/touch from the live Fn grid into the existing selector flow via `port_fn_grid_req`.

## 1. 34-language renaming (102 UXC banks)

- **34 common banks** (`share/app/string_<lang>.uxc`, bank `0x27`): replaces `0x0204E85E`.
- **68 orientation banks** (`share/app/string_<lang>_{horizontal,vertical}.uxc`): replaces `0x0200AB75` while preserving the leading `\ue662` icon glyph.
- **Splicing rule**: [`native/custom-lut/fn-menu/rename_uxc.py`](../../native/custom-lut/fn-menu/rename_uxc.py) performs an in-place 4-byte-aligned non-shrinking splice and shifts subsequent 16-bit record offsets, preserving deduplicated records and all unrelated LUT, sound and aspect-ratio strings.

The full 34-language table is stored in [`native/custom-lut/fn-menu/creative_look_names.json`](../../native/custom-lut/fn-menu/creative_look_names.json). Offline command:

```powershell
python native/custom-lut/fn-menu/rename_uxc.py --input-dir local/uxc-in --output-dir output/uxc-renamed
```

## 2. Fn Menu Settings registration and Fn-grid routing

All addresses below are `appFw.so` ELF VAs (map via containing `PT_LOAD`: `p_offset + (VA - p_vaddr)`). Prerequisite: the target AP already includes the [custom-button shortcut path](IMPLEMENTATION.md#lut-shortcut) (`menu_request.S`, where request record `+0x12 = 2` invokes `0x2217FD4(1589) → 0xD9`).

### Menu table and icon edits

| AP ELF VA | Expected original | Replacement | Purpose |
|---|---|---|---|
| `0x03F03208` (12 B) | `<3I>(21, 0x200604E, 6)` | `0x03F03210` count `6 → 7` | Fn Menu Settings (`0x03EFB588`) Page 1 Group 21 (Color/Tone) |
| `0x03F03394` (64 B) | zeroed slot 6 | `<I>(1589)` + 60 B mask copied from `0x03F03258..0x03F03293` | Register `MID 1589` with the exact Still+Movie policy mask of stock Creative Look (`MID 498` @ `0x03F03254`) |
| `0x08F60060` (4 B) | `0xFFFFFFFF` | `0x02002290` (copied from `0x05923B08 + 0x60`) | Static Creative Look icon for the `MID 1589` menu leaf |

### Fn-grid request hook

Hook `0x021AE62C` (`bl 0x021ADB9C` → `bl port_fn_grid_req`) using [`native/custom-lut/fn-menu/fn_grid_req.c`](../../native/custom-lut/fn-menu/fn_grid_req.c), bound to `native_fn_grid_mid_ptr = 0x028F18F0` and `previous_fn_grid_req = 0x021ADB9C`. When `*cur_mid == 1589` and `*s1 == 0x16D`, the hook rewrites the requested page to `0x2D6` and writes `tag = 2` to `+0x12` of the old tail record in `scene_mgr = *(pres + 0x180)` (`*(scene_mgr + 0x1C8)`). When combined with custom sound Fn tiles, the same hook also handles `MID 1592` (`tag = 3`) and `MID 1595` (`tag = 4`). All stock Fn items pass through untouched.

## 3. Still-Photo 4-Dial (Front / Rear L / Rear R / Control Wheel) Assignment

In **Setup → Dial Customize → Custom Key/Dial Set. (Still)**, candidate functions for Front Dial, Rear Dial L, Rear Dial R (`menu_type = 0x0a`) and Control Wheel (`menu_type = 0x0b`) are controlled by `ds_menu_custom_key_setting_function` (`0x03F1DBC8`) Group 21 row 6 (`0x03F450C8`, `MID 1589`).

| AP ELF VA | Expected original | Replacement | Purpose |
|---|---|---|---|
| `0x03F450C8` (284 B) | `<I>(1589)` + 20 slots `[1,1,0,0,0,1,1,1,0,0,0,1,0,0]` | Set `+2` (`0x0a`) & `+4` (`0x0b`) to `1` across all 20 slots | Expose Custom Creative Look on all 4 Still-Photo dials (M and P/A/S/Auto) while keeping Movie dial cols (`0x10`/`0x11`) at `0` |
| `0x01BE803C` (4 B) | `9f6e1671` (`cmp w20, #0x59b`) | `b port_dial_lock_custcl` | Include `0x635` in `execute_dial_function` Operation Lock (`0x3EA`) caution whitelist |
| `0x01BE81EC` (4 B) | `a1f6ff54` (`b.ne 0x1be80c0`) | `b port_dial_exec_custcl` | Dispatch `0x635` to `ap_dial_exec_custcl` ([`ap_lut_uipc.c`](../../native/open-gate/src/ap/ap_lut_uipc.c)) |

Turning any bound dial in Live View (`step != 0`) checks `ap_custcl_menu_disabled()` (displaying stock dial-inhibit caution `0x026E898C` when Picture Profile or Log Shooting is On); otherwise it calls `Shoot_controller::request_open_screen (0x01B8EC90)` with `0x2D6`/`0x351` and tags `old_tail[+0x12] = 2`, opening the `0xD9` Custom Creative Look selector where [Issue #52 input routing](INPUT.en.md) maps all 4 dials directly to scroll looks with live preview.

## 4. Validation limits

- Verified offline across all 102 renamed UXC banks (full round-trip parsing, unchanged unrelated entries, no 16-bit offset overflow) and under dual-ASLR AArch64 emulation (`0x0` and `0x7100000000`) confirming Group 21 slot 6, icon `0x02002290`, `MID 1589` tag-2 rewrite, and stock `MID 318` / `498` pass-through.
- **Not yet camera-verified**: on-body rendering, truncation/wrapping in longer languages, and physical Fn-grid confirmation/touch remain pending hardware acceptance.
