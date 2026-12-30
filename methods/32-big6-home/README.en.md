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
  - `patch_big6_home`: the `HOME` custom-key bytes, the Shooting Screen page, the `Swipe Down` item and its rows, and 3 NOPs, each checked against its stock bytes;
  - 2 raw branch hooks on the record getters' `ret` (`BIG6_HOOKS`) and 1 RELA redirect of the page's first child to `Swipe Down` (`BIG6_RELA`).
  - No new strings, no new menu leaves, no storage of its own. The NOPs at `0x02981800` and `0x02b218f8` drop the backup-save stores of `home_screen_state` and `Swipe Down`; the `Swipe Down` choice still came back after a power cycle on the test camera, so Sony keeps it through another path.
- **Validation** (on an A7 IV, on top of the v0.1.7-alpha2 package):
  - The BIG6 screen opens in movie from a swipe down and from `HOME` assigned to a custom button; its tiles open Sony's pickers. Switching to stills closes it, and a swipe down in stills is refused (traced: the open-Home routine reads Sony's inhibits there).
  - `HOME` appears in the movie custom-key lists between `Display Main Menu` and `Not set`, and not in the stills lists (traced: both list checks pass for key `0x58a` on movie menu type `0x13`).
- **Boundaries**:
  - Shutter Angle (Method 31) on the shutter tile has not been checked yet.
