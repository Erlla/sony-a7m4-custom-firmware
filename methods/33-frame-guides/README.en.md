# Method 33: Frame Guides (Several Aspect-Ratio Guides at Once)

[中文](README.md) · [AP source](../../native/frame-guides/frame_guides_ap.c) · [New features](../../README.en.md#2-modification-methods)

Sony's Aspect Marker draws one ratio at a time. This method adds **Marker Display → Frame Guides**: a page of eight On / Off guides (`16:9`, `9:16`, `4:5`, `1:1`, `4:3`, `17:9`, `1.85:1`, `2.39:1`). Every guide that is On is drawn on the live view at the same time. For example, `16:9` and `9:16` together frame one shot for both horizontal and vertical delivery. The guides use Sony's own marker lines, so they look and behave like the stock Aspect Marker.

---

## How It Works

```mermaid
flowchart LR
    MENU["Marker Display → Frame Guides
8 On / Off items"]
    FILE["/setting/frame_guides.dat
one bit per guide"]
    NOTE["setting-changed notice
for Aspect Marker (0x64a)"]
    UPD["view_marker_display update
0x018ad7fc"]
    TAIL["frame_guides_draw_tail
(tail jump at 0x018ad868)"]
    LINES["free marker lines
Center / Safety Zone / Guideframe"]
    MENU --> FILE
    MENU --> NOTE --> UPD --> TAIL --> LINES
    FILE -.-> TAIL
```

- **Drawing (AP)**: Sony's marker widget `view_marker_display` owns 20 lines: 0–7 Center Marker, 8–11 Aspect Marker, 12–15 Safety Zone, 16–19 Guideframe. Every update ends with a tail jump to the Guideframe draw at `0x018ad868`; the builder points that jump at `frame_guides_draw_tail`. That function runs the Guideframe draw, then puts each enabled guide on a free pair of lines:
  - first the Center Marker lines, if Center Marker is Off;
  - then the Safety Zone lines, if Safety Zone is Off;
  - then the Guideframe lines, if Guideframe is Off.

  With all three Off, all 8 guides fit next to Sony's own Aspect Marker. Guides that find no free pair are skipped from the end of the list. Each guide is drawn like Sony's aspect marker (`0x018acf24`): the ratio is corrected for the panel's pixel aspect, then drawn as two 4-px lines. Unlike Sony's marker, the lines run across the whole screen, not only the recording frame, so in 16:9 recording the portrait guides (`9:16`, `4:5`, `1:1`, `4:3`) reach the top and bottom of the screen instead of stopping at the 16:9 band. Integer arithmetic replaces Sony's doubles, so in rare cases a line sits 1 px from where Sony would draw it.
- **Menu (AP tables)**: the Frame Guides page reuses Sony's hidden Time-lapse Settings page (key `0x78`), moved to the end of the Marker Display group. The eight items reuse its hidden `Record Setting` leaves (keys `0x89`–`0x92`), each with its own Off / On rows. They carry Sony's self-managed "no PRM" values (`0x3b98` / `0x4e21`), and their get / set / commit / disabled callbacks are ours.
  - Sony's menu maps keys `0x81`–`0x98` to the Record Setting leaf of the current Time-lapse format before acting on them (`0x01c076c0` resolver, `b.hi` at `0x01c0771c`). Without a change, OK on any guide opened that other, disabled leaf.
  - The A7 IV never shows Time-lapse, so the builder makes that `b.hi` a plain branch and every key resolves to itself.
- **Storage**: the eight On / Off choices are one bit mask in `/setting/frame_guides.dat` ("FGD1", mask, inverted mask). It is read once and restored after a power cycle. The builder skips Sony's setting commit for these leaves (`frame_guides_menu_commit_bypass`), so no Sony setting is written.
- **Redraw**: after each change the setter sends Sony's setting-changed notice for Aspect Marker (`0x0256c714(0x64a)`), as Sony's own marker setters do, so the guides appear as soon as you leave the menu.

---

## Usage

1. Switch to movie.
2. In the menu, open **Marker Display** and set **Marker Display** to `On`.
3. Optional: set **Center Marker**, **Safety Zone** and **Guideframe** to Off, which frees their lines for more guides.
4. **Marker Display → Frame Guides** → turn the guides you want **On** (for example `16:9` and `9:16`).
5. Leave the menu: every guide that is On is drawn at once. Turning one Off removes its lines on the next redraw.

---

## Source Layout & Validation Scope

- **Source**: [`native/frame-guides/frame_guides_ap.c`](../../native/frame-guides/frame_guides_ap.c) and [`frame_guides_hooks.S`](../../native/frame-guides/frame_guides_hooks.S), wired by `FRAME_GUIDES_*` in [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py):
  - `patch_frame_guides`: the page, its group slot, both key → group tables, the 8 leaves and their 16 rows, and the Time-lapse key redirect. Each change is checked against its stock bytes.
  - 1 branch hook at `0x018ad868` (`FRAME_GUIDES_HOOK`) and the leaf / page callbacks through RELA (`FRAME_GUIDES_RELA`). The leaf callbacks chain into the Stage 1C menu commit bypass.
  - 13 new strings (`0x0204e936`–`0x0204e942`) in all 34 language banks.
- **Validation** (on an A7 IV, on top of the v0.1.7-alpha2 package):
  - In movie with 16:9 recording, `16:9`, `9:16` and `1:1` were turned On one after another. Each change reached the setter, sent the Aspect Marker notice, and all enabled guides were drawn together on the live view. Traced: mask `0x0b` drawn, 8 free line pairs.
- **Boundaries**:
  - The guides are measured from the frame Sony's marker uses. In 16:9 recording that is the 16:9 picture area (640 × 404 in the widget's 640 × 480 space). Open gate (Method 11) has not been checked: if Sony keeps a 16:9 frame there, the guides would follow it rather than the full 3:2 sensor area.
  - Restoring the guides after a power cycle, stills, the EVF and HDMI output have not been checked.
  - Guides use Sony's single line style; per-guide colors are not supported.
