# Method 33: Frame Guides (Several Aspect Markers at Once)

[中文](README.md) · [AP source](../../native/frame-guides/frame_guides_ap.c) · [New features](../../README.en.md#2-modification-methods)

Sony's Aspect Marker draws one ratio at a time. This method turns **Marker Display → Aspect Marker** into a page of On / Off items, one for each ratio Sony's Aspect Marker knows: `9:16`, `4:5`, `1:1`, `4:3`, `13:9`, `14:9`, `15:9`, `16:9`, `17:9`, `1.66:1`, `1.85:1`, `1.91:1`, `2:1`, `2.35:1` and `2.39:1`. Every ratio that is On is drawn on the live view at the same time. For example, `16:9` and `9:16` together frame one shot for both horizontal and vertical delivery. The page keeps Sony's name, order and strings in every language, and the guides use Sony's own marker lines.

---

## How It Works

```mermaid
flowchart LR
    MENU["Marker Display → Aspect Marker
15 On / Off items"]
    FILE["/setting/frame_guides.dat
one bit per ratio"]
    NOTE["setting-changed notice
for Aspect Marker (0x64a)"]
    UPD["view_marker_display update
0x018ad7fc"]
    TAIL["frame_guides_draw_tail
(tail jump at 0x018ad868)"]
    LINES["marker lines: Aspect Marker,
then free Center / Safety Zone / Guideframe"]
    MENU --> FILE
    MENU --> NOTE --> UPD --> TAIL --> LINES
    FILE -.-> TAIL
```

- **Drawing (AP)**: Sony's marker widget `view_marker_display` owns 20 lines: 0–7 Center Marker, 8–11 Aspect Marker, 12–15 Safety Zone, 16–19 Guideframe. Every update ends with a tail jump to the Guideframe draw at `0x018ad868`; the builder points that jump at `frame_guides_draw_tail`. That function runs the Guideframe draw, then puts each ratio that is On on a pair of lines:
  - first the two Aspect Marker pairs, which are always free since Sony's single-choice Aspect Marker is no longer in the menu;
  - then the Center Marker lines, if Center Marker is Off;
  - then the Safety Zone lines, if Safety Zone is Off;
  - then the Guideframe lines, if Guideframe is Off.

  That makes 2 guides with all three On and up to 10 with all three Off. Ratios that find no free pair are skipped from the end of the list. Aspect Marker lines that no ratio takes are hidden, so a ratio still set in Sony's own Aspect Marker setting never shows.

  Each guide is drawn like Sony's aspect marker (`0x018acf24`), with Sony's ratio values (`0x018acf84`): the ratio is corrected for the panel's pixel aspect, then drawn as two 4-px lines. Unlike Sony's marker, the lines run across the whole screen, not only the recording frame. In 16:9 recording the portrait ratios (`9:16`, `4:5`, `1:1`, `4:3`, …) therefore reach the top and bottom of the screen instead of stopping at the 16:9 band. Integer arithmetic replaces Sony's doubles, so in rare cases a line sits 1 px from where Sony would draw it.
- **Menu (AP tables)**: the page is Sony's hidden Time-lapse Settings page (key `0x78`). It takes the slot of Sony's Aspect Marker (key `0x1a5`) in the Marker Display group, and Sony's leaf takes the page's old slot and is hidden on the A7 IV. The page carries Sony's Aspect Marker title and help. Its 15 items reuse hidden Time-lapse `Record Setting` leaves (keys `0x89`–`0x97`), each with its own Off / On rows. Each item carries the label and help of Sony's matching Aspect Marker row, so the method adds no strings.
  - The items carry Sony's self-managed "no PRM" values (`0x3b98` / `0x4e21`), and their get / set / commit / disabled callbacks are ours.
  - Sony's menu maps keys `0x81`–`0x98` to the Record Setting leaf of the current Time-lapse format before acting on them (`0x01c076c0` resolver, `b.hi` at `0x01c0771c`). Without a change, OK on any item opened that other, disabled leaf. The A7 IV never shows Time-lapse, so the builder makes that `b.hi` a plain branch and every key resolves to itself.
- **Storage**: the 15 On / Off choices are one bit mask in `/setting/frame_guides.dat` ("FGD2", mask, inverted mask), initialized once via a 3-state atomic lazy loader (`UNINIT → LOADING → READY`) for concurrent render/menu safety. The file of the first Frame Guides page ("FGD1", eight different guides) is ignored. Both page `0x78` (`+0x18`) and all 15 leaves carry `NO_PRM` (`0x3b98`) with live `commit0..14` callbacks, so no Sony setting is written.
- **Redraw**: after each change the setter sends Sony's setting-changed notice for Aspect Marker (`0x0256c714(0x64a)`), as Sony's own marker setters do, so the guides appear as soon as you leave the menu.

---

## Usage

1. Switch to movie.
2. In the menu, open **Marker Display** and set **Marker Display** to `On`.
3. Optional: set **Center Marker**, **Safety Zone** and **Guideframe** to Off, which frees their lines for more ratios.
4. **Marker Display → Aspect Marker** → turn the ratios you want **On** (for example `16:9` and `9:16`).
5. Leave the menu: every ratio that is On is drawn at once. Turning one Off removes its lines on the next redraw.

---

## Source Layout & Validation Scope

- **Source**: [`native/frame-guides/frame_guides_ap.c`](../../native/frame-guides/frame_guides_ap.c), wired by `FRAME_GUIDES_*` in [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py):
  - `patch_frame_guides` changes the following, each checked against its stock bytes: the page (including `+0x18` patched to `NO_PRM` `0x3b98`), the two group slots, both key → group tables, Sony's Aspect Marker leaf, the 15 leaves and their 30 rows, and the Time-lapse key redirect.
  - 1 branch hook at `0x018ad868` (`FRAME_GUIDES_HOOK` → `void frame_guides_draw_tail`) and the leaf / page callbacks through RELA (`FRAME_GUIDES_RELA` with direct live `commit0..14`).
  - No new strings.
- **Validation** (on an A7 IV, on top of the v0.1.7-alpha2 package, in movie with 16:9 recording):
  - With the first Frame Guides page (eight guides), `16:9`, `9:16` and `1:1` were turned On one after another. Each change reached the setter and sent the Aspect Marker notice, and all enabled guides were drawn together on the live view. Traced: mask `0x0b` drawn, 8 free line pairs.
  - Lines across the whole screen: `9:16`, alone and with other guides, runs from the top to the bottom of the screen.
  - The merged Aspect Marker page: Marker Display → Aspect Marker opens the 15 On / Off items, and the ratios that are On are drawn together.
  - Open gate (Method 11) recording, the viewfinder, and restoring the choices after a power cycle.
  - In stills the page is not in the menu, like the rest of Sony's Marker Display group, which the A7 IV shows only in movie.
- **Boundaries**:
  - A shortcut to Aspect Marker in My Menu or on a custom key may still open Sony's single-choice leaf. This has not been checked.
  - The guides are measured from the frame Sony's marker uses. In 16:9 recording that is the 16:9 picture area (640 × 404 in the widget's 640 × 480 space).
  - HDMI output has not been checked.
  - Guides use Sony's single line style; per-ratio colors are not supported.
