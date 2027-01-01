# Method 32: BIG6 Home Screen (Cinema-Line Home in Movie)

[中文](README.md) · [AP source](../../native/big6-home/big6_home_ap.S) · [New features](../../README.en.md#2-modification-methods)

The A7 IV firmware carries the FX3's **BIG6 Home screen**: the six large tiles for the main shooting settings, Sony's own pickers and setters behind them, the `HOME` custom-key function and the `Shooting Screen → Swipe Down → Open Home Screen` touch setting. All of it is switched off on this body. This method turns it on in movie mode, so the screen opens from an assigned button or a swipe down, as on Sony's cinema line. It draws nothing of its own: every tile, picker and value is Sony's. Inspired by [`ira-koze/project-a7cii`](https://github.com/ira-koze/project-a7cii), which unlocks the same screen on the a7C II.

---

## How It Works

```mermaid
flowchart LR
    KEY["Custom key → HOME
(slot 0x03f92e68, movie menu types)"]
    SWIPE["Swipe down on the shooting screen
(Swipe Down = Open Home Screen)"]
    EV["HOME events
0x02160028 / 0x02160029"]
    OPEN["open-Home routine 0x01bc3f84
reads home_screen_state +0x14"]
    REC["home_screen_state getter 0x02930d00
→ big6_home_state_ret: movie clears +0x14..+0x18"]
    SCR["Sony's BIG6 screen
scr7286_0001"]
    KEY --> EV
    SWIPE --> EV
    EV --> OPEN --> SCR
    REC -.-> OPEN
```

- **Screen (AP)**: the open-Home routine opens `scr7286_0001` only when the `home_screen_state` record's inhibit byte `+0x14` is 0, and Sony sets the inhibits (`+0x14`, `+0x16..+0x18`) at boot on this body. `big6_home_state_ret` replaces the `ret` of the record's getter (`0x02930d00`): in movie (system mode 3) it clears `+0x14..+0x18` before returning the record. In stills Sony's values stand, so the screen stays closed there and closes when you switch to stills.
- **HOME custom key (AP tables)**: the custom-key table lists each function per model and menu type. `HOME` (key `0x58a`, slot `0x03f92e68` in `Setup → Operation Customize`) has no menu type on the A7 IV. The builder sets its movie menu types 6, 7 and 11 (the movie counterparts of `Display My Menu`'s stills types 0, 1 and 5), so `HOME` appears in the movie lists of the custom buttons (`C1`–`C4`, `AEL`, the Control Wheel), between `Display Main Menu` and `Not set`. The stills lists are unchanged.
- **Swipe Down (AP tables)**: `Setup → Touch Operation → Shooting Screen` (container `0x0593bb90`), its `Swipe Down` item (`0x0593dab8`) and both rows (`Open Home Screen` / `Off`) are hidden on the A7 IV. The builder shows them, with `Swipe Down` as the page's only item: the page's other 8 items belong to touch functions this body doesn't have. `big6_swipe_down_ret` clears the item's inhibits (getter `0x028fa6d8`).
- **Swipe up**: a NOP at `0x02400aa4` lets a swipe up always close the screen.
- **Custom scan-mode badge (`FF` / `OG` / `1.2x` / `1.1x` / `S35`)**: stock `scr7286_0001_presenter::update_apsc_s35` (`0x02403374..0x024033f0`) only emits `S35` (`0x020064e2`) or `FF` (`0x020064e8`), causing uncropped 4K FF, OpenGate 3:2, 5.8K 1.2× and 3.2K 100p modes to display `S35` or lose crop distinction. `big6_scan_badge_ret` replaces the `ret` at `0x024033f0`, queries `og_movie_adapter_active_mode()` and `og_r358_ff_active()`, and writes the matching string ID at `[x0, #0x30]`:
  - OpenGate 3:2 (`mode 1..4`: 4K/5.7K/3.5K OG, including S&Q 3.5K OG and 3.5K/7K OG RAW) → `0x0204e934` (**`OG`**);
  - Full-frame oversampled / uncropped (`mode 5..6` 3.5K→HD and `mode == 0 && og_r358_ff_active() != 0` 4K FF in Normal Movie or True S&Q 50/60p) → `0x020064e8` (**`FF`**);
  - 5.8K 1.2× (`mode 7..8` 5.8K→4K / 5.8K→HD and 5.8K 1.2× RAW) → `0x0204e935` (**`1.2x`**);
  - 3.2K 100p (`mode 9`, [Method 35](../35-32k-100p/README.en.md)) → `0x0204e936` (**`1.1x`**);
  - S35 4K 3:2 (`mode 10`, [Method 36](../36-s35-4k32/README.en.md)) → `0x020064e2` (**`S35`**);
  - All stock modes (manual APS-C/S35, stock 4K 50/60p, S&Q 1–30 fps, Timelapse, and 2.3K/7K FF/S35 4.6K RAW) keep Sony's stock ResID untouched.
  - Both the translucent (`0x04295cbc`) and opaque (`0x042966e4`) layout tables widen widget `0x1f` (scan-mode badge `view_string`, 26 px font) from **`48 px`** (`0x30`) to **`54 px`** (`0x36`, at `0x04295ce8` and `0x04296710`) so `"1.2x"` / `"1.1x"` render without clipping while keeping a 2 px gap before the adjacent bitrate widget `[0x0f]` at `x=188`.

---

## Usage

1. Switch to movie.
2. Either:
   - **MENU → Setup → Operation Customize → Custom Key/Dial Set.** → choose a button (for example `C1`) → page `Operation Customize` → **`HOME`**, or
   - **MENU → Setup → Touch Operation → Shooting Screen → Swipe Down → `Open Home Screen`**.
3. Press that button, or swipe down on the shooting screen: the BIG6 screen opens. Touch a tile to change that setting with Sony's picker; swipe up to close the screen.
4. In stills the button does nothing and swiping down doesn't open the screen; an open screen closes when you switch to stills.

---

## Source Layout & Validation Scope

- **Source**: [`native/big6-home/big6_home_ap.S`](../../native/big6-home/big6_home_ap.S), wired by `BIG6_*` in [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py):
  - `patch_big6_home`: the `HOME` custom-key bytes, the Shooting Screen page, the `Swipe Down` item and its rows, 3 NOPs, and the two `48 → 54 px` width updates on widget `0x1f` (`0x04295ce8` / `0x04296710`), each checked against its stock bytes;
  - 3 raw `ret` branch hooks (`BIG6_HOOKS`: `big6_home_state_ret`, `big6_swipe_down_ret`, and `big6_scan_badge_ret @ 0x024033f0`) and 1 RELA redirect of the page's first child to `Swipe Down` (`BIG6_RELA`);
  - 3 shared UXC badge strings appended across all 34 `string_*.uxc` banks (`0x0204e934` `"OG"`, `0x0204e935` `"1.2x"`, and `0x0204e936` `"1.1x"`); no new menu leaves and no storage of its own. The NOPs at `0x02981800` and `0x02b218f8` drop the backup-save stores of `home_screen_state` and `Swipe Down`; the `Swipe Down` choice still came back after a power cycle on the test camera, so Sony keeps it through another path.
- **Validation** (on-camera A7 IV & 2× ASLR offline Unicorn regression):
  - The BIG6 screen opens in movie from a swipe down and from `HOME` assigned to a custom button; its tiles open Sony's pickers. Switching to stills closes it, and a swipe down in stills is refused (traced: the open-Home routine reads Sony's inhibits there).
  - `HOME` appears in the movie custom-key lists between `Display Main Menu` and `Not set`, and not in the stills lists (traced: both list checks pass for key `0x58a` on movie menu type `0x13`).
  - Scan-mode badge displays `FF` for 4K FF / 3.5K→HD, `OG` for OpenGate 3:2, and unclipped `1.2x` for 5.8K 1.2× while preserving stock `S35` / `FF` in all stock modes.
- **Boundaries**:
  - Shutter Angle (Method 31) on the shutter tile has not been checked yet.
