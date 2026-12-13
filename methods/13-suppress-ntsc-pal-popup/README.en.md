# Method 13: Suppress Common Modal Popups (NTSC/PAL Boot & XAVC HS 4:2:2 10bit)

[中文](README.md) · [Standalone Patcher](../../native/suppress-ntsc-pal-popup/README.md) · [Layout Manifest](../../native/suppress-ntsc-pal-popup/reference-layout.json) · [Modification methods](../../README.en.md#2-modification-methods)

This method performs small in-place AArch64 instruction patches in `appFw.so` (no new ELF segments or `.rela.dyn` edits) to suppress two repetitive modal dialogs, selectable independently or together:

1. **"Running on NTSC." / "Running on PAL." boot popup** (2 sites, 8 bytes): skips both boot-time TV-system confirmation modals (`caution 0x379` / `0x381`) inside `rep_boot_controller::init`.
2. **XAVC HS 4:2:2 10bit (H.265) playback environment popup** (**31 sites, 124 bytes**): completely suppresses *"Playback of movies recorded in XAVC HS 4:2:2 10bit requires an appropriate environment."* (`caution_id = 0x45c`, UXC string `0x0200A480`, `screen_caution_data_tbl @ 0x59B71C8`) across File Format, all Recording Setting option rows (incl. 200M/100M), Fn, S&Q, and Timelapse menus.

---

## 1. NTSC/PAL Boot Popup (2 Sites, `--mode ntsc-pal`)

| Site | `appFw.so` VA | Stock Instruction (LE) | Patched Instruction (LE) | Effect |
|---|---|---|---|---|
| Site 1 | `0x02108AD0` | `15 02 00 34` (`cbz w21, #0x2108b10`) | `10 00 00 14` (`b #0x2108b10`) | Unconditionally skips first NTSC/PAL caution block |
| Site 2 | `0x02108FDC` | `f5 01 00 34` (`cbz w21, #0x2109018`) | `0f 00 00 14` (`b #0x2109018`) | Unconditionally skips second NTSC/PAL caution block |

## 2. XAVC HS 4:2:2 10bit Popup (31 Sites, `--mode hs10bit`)

- **2 direct caution-push skip branches**:
  - `0x01B491D4`: `e1 02 00 37` → `17 00 00 14` (`b #0x1b49230`, Rec Setting select)
  - `0x01B4C160`: `41 04 00 54` → `22 00 00 14` (`b #0x1b4c1e8`, File Format `0xe8` select)
- **11 caution getters** (`mov w*, #0x45c` → `mov w*, #0x4cf` `CAUTION_ID_NO_CAUTION_DISPLAY`):
  - `0x01CDD8D0` (`w1`), `0x01CDDA5C` (`w20`), `0x01CDDB08` (`w20`), `0x01CDDB44` (`w0`), `0x01CDDB90` (`w0`), `0x01CDDBF0` (`w0`), `0x01CDDC40` (`w0`), `0x01CDDC7C` (`w1`), `0x01CDDCEC` (`w0`), `0x01CDDD3C` (`w0`), `0x01CDDD78` (`w1`).
- **18 Recording Setting `.rodata` option-row `caution_id` fields** (`5c 04 00 00` → `cf 04 00 00`):
  - `0x04066588`, `0x04066688`, `0x04066888`, `0x04066988`, `0x0406AD08`, `0x0406AE08`, `0x0406E788`, `0x0406E888`, `0x0406EA88`, `0x0406EB88`, `0x04071788`, `0x04071A08`, `0x04071B08`, `0x04074E88`, `0x04077488`, `0x04077588`, `0x04079E08`, `0x04079F08` — exact hex bytes listed in [reference-layout.json](../../native/suppress-ntsc-pal-popup/reference-layout.json).

---

## Usage (Zero External Dependencies)

```powershell
# Apply both popup suppressions (default: --mode all)
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input  local/base/appFw.so `
  --output output/appFw.no-popups.so

# Or apply only one group (--mode ntsc-pal or --mode hs10bit)
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --mode   hs10bit `
  --input  local/base/appFw.so `
  --output output/appFw.no-hs10bit-popup.so

# Verify an already-patched binary
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input output/appFw.no-popups.so `
  --verify-only
```

Place the patched `appFw.so` back at `nflasha15:/lib/appFw.so` and package/sign via [Method 01: Custom Update Signing](../01-custom-signing/README.en.md).

## Validation Scope

- Verified statically and on physical ILCE-7M4 hardware:
  - `7.05+` builds confirmed no NTSC/PAL modal on power-on while preserving all other system cautions;
  - `7.22 / 6.19+` builds confirmed no XAVC HS 4:2:2 10bit modal across both File Format and all Recording Setting option rows (incl. 200M/100M).
- Fixed VAs apply only to verified ILCE-7M4 `6.02`-derived `appFw.so` layouts; mismatched bytes are rejected automatically.
