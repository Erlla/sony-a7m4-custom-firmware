# Method 31: Shutter Angle (FX3-Style Shutter Mode with Exact Exposure)

[中文](README.md) · [AP source](../../native/shutter-angle/shutter_angle_ap.S) · [CP source](../../native/shutter-angle/shutter_angle_cp.S) · [New features](../../README.en.md#2-modification-methods)

The A7 IV firmware already carries the FX3's shutter-angle code: the `Shutter Mode` item (`Speed` / `Angle`), the `Shutter Angle` item and its labels, the angle drive and the dial path. All of it is switched off on this body. This method turns it on in movie mode, lets the front/rear dials step the angle, and makes the exposure follow it: the A7 IV's CP has no angle exposure of its own, so the AP sends the **exact exposure time `angle / (360 × frame rate)`** and the CP applies it, as cinema cameras do. Inspired by the shutter-angle module of [`Himpq/Pilot`](https://github.com/Himpq/Pilot/tree/main/modules/shutter_angle) (A6700).

---

## How It Works

```mermaid
flowchart LR
    subgraph AP["AP (appFw.so): shutter_angle_ap.S"]
        MENU["MENU → Exposure → Shutter Mode / Shutter Angle
(MID 441 / 443 enabled in movie)"]
        DIAL["Dial step → Sony's direct angle setter
(0x026e8c68)"]
        CODE["shutter_angle_code: APEX code
0x1000 + 256·log2(fps) + 256·log2(360/angle)"]
        SEND["set_shut_drive builder 0x035f60ac
→ 0x401C with flag 0xA5 + code"]
        MENU --> DIAL --> CODE --> SEND
    end
    subgraph CP["CP (cpapp-b.bin): shutter_angle_cp.S"]
        HANDLER["set_shut_drive handler 0x00305100
flag 0xA5: store code · other: clear, run Sony's"]
        OVR["Sony's dormant shutter override
0x0148b9be → exposure function 0x002e5982"]
        HANDLER --> OVR
    end
    SEND --> HANDLER
```

- **Menu & dials (AP)**: unhides `Shutter Mode` and the 19 angle rows `360°…5.6°` of `Shutter Angle` in movie, answers "available" from the angle-availability getter (HAITA `0x281`) and the angle value's `+0x16` flag in movie on `Angle`, and steps the angle from the dials through Sony's direct setter (the FX3 state machine never applies the step on this body).
- **Exposure (AP → CP)**: the CP's shutter is a 16-bit APEX code (`0x1000` = 1 s, 256 per stop) that the AP normally only nudges by relative steps (`set_shut_drive`, CP command `0x401C`); Sony's angle sequence sends a step of 0. In movie on `Angle`, every `0x401C` that Sony builds (after each angle change, each mode change, each frame-rate change) carries the absolute code instead, marked by `0xA5` in the flag byte. The Shutter Mode commit sends it too (`0` = off for `Speed`).
- **Exposure (CP)**: the hooked `set_shut_drive` handler stores the code in a word that Sony's exposure function already reads as a shutter override (`0x0148b9be`, boot-zeroed BSS), and the manual (bank) path's exit is redirected through that override block. Any step Sony sends itself clears the word, so the override never outlives the angle: switching to stills, or to `P` / `A`, gives Sony's shutter back at once.

---

## Angle → Exposure Time

| Angle | 24p | 25p | 30p | 50p | 60p | 100p | 120p |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 360° | 1/24 | 1/25 | 1/30 | 1/50 | 1/60 | 1/100 | 1/120 |
| 300° | 1/28.8 | 1/30 | 1/36 | 1/60 | 1/72 | 1/120 | 1/144 |
| 270° | 1/32 | 1/33.3 | 1/40 | 1/66.7 | 1/80 | 1/133 | 1/160 |
| 240° | 1/36 | 1/37.5 | 1/45 | 1/75 | 1/90 | 1/150 | 1/180 |
| 216° | 1/40 | 1/41.7 | 1/50 | 1/83.3 | 1/100 | 1/167 | 1/200 |
| 210° | 1/41.1 | 1/42.9 | 1/51.4 | 1/85.7 | 1/103 | 1/171 | 1/206 |
| **180°** | **1/48** | **1/50** | **1/60** | **1/100** | **1/120** | **1/200** | **1/240** |
| 172.8° | 1/50 | 1/52.1 | 1/62.5 | 1/104 | 1/125 | 1/208 | 1/250 |
| 150° | 1/57.6 | 1/60 | 1/72 | 1/120 | 1/144 | 1/240 | 1/288 |
| 144° | 1/60 | 1/62.5 | 1/75 | 1/125 | 1/150 | 1/250 | 1/300 |
| 120° | 1/72 | 1/75 | 1/90 | 1/150 | 1/180 | 1/300 | 1/360 |
| 90° | 1/96 | 1/100 | 1/120 | 1/200 | 1/240 | 1/400 | 1/480 |
| 86.4° | 1/100 | 1/104 | 1/125 | 1/208 | 1/250 | 1/417 | 1/500 |
| 72° | 1/120 | 1/125 | 1/150 | 1/250 | 1/300 | 1/500 | 1/600 |
| 45° | 1/192 | 1/200 | 1/240 | 1/400 | 1/480 | 1/800 | 1/960 |
| 30° | 1/288 | 1/300 | 1/360 | 1/600 | 1/720 | 1/1200 | 1/1440 |
| 22.5° | 1/384 | 1/400 | 1/480 | 1/800 | 1/960 | 1/1600 | 1/1920 |
| 11.25° | 1/768 | 1/800 | 1/960 | 1/1600 | 1/1920 | 1/3200 | 1/3840 |
| 5.6° | 1/1543 | 1/1607 | 1/1929 | 1/3214 | 1/3857 | 1/6429 | 1/7714 |

- Each term of the code is rounded to 1/256 stop; NTSC rates (23.976, 29.97, 59.94…) use the integer rate, a 1/1.001 difference of 0.4/256 stop.
- S&Q uses its capture rate (1–240 fps) instead of the record rate.
- Under **3.2K 100p** ([Method 35](../35-32k-100p/README.en.md), which runs over an XAVC HS 4K PAL 50p carrier), `shutter_angle_ap.S` automatically maps to the true **`100p`** frame rate (e.g. `180° = 1/200 s`).

---

## Usage

1. Switch to movie (or S&Q) and choose exposure mode **`S`** or **`M`**.
2. **MENU → Exposure/Color → Exposure → Shutter Mode → `Angle`**.
3. Turn the shutter dial (or set **Shutter Angle** in the menu): the exposure changes with the angle, in live view and in the recording. Changing the frame rate keeps the angle and recomputes the time.
4. In `P` / `A`, Sony switches `Shutter Mode` back to `Speed` by itself; in stills the shutter speed is Sony's as usual. `Angle` returns when you come back to movie in `S` / `M`.

---

## Source Layout & Validation Scope

- **Source**:
  - AP: [`native/shutter-angle/shutter_angle_ap.S`](../../native/shutter-angle/shutter_angle_ap.S), wired by `SHUTTER_ANGLE_*` in [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py) (menu tables `patch_shutter_angle_menu`, 4 raw branch hooks, 4 RELA callback redirects).
  - CP: [`native/shutter-angle/shutter_angle_cp.S`](../../native/shutter-angle/shutter_angle_cp.S), built by `build_shutter_angle_cp` in [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) (40 B in the zero gap `0x00ba4980..0x00ba4a00`, B.W at `0x00305100` and `0x002e6752`, each checked against its stock bytes; outside every CRC range; `--no-shutter-angle` omits it).
- **Validation** (on an A7 IV, on top of the v0.1.7-alpha2 package):
  - Per-frame exposure read back from the clips' camera metadata (`exiftool -ee -ExposureTime`): 180° at 4K 23.976p = `1/48` on all 84 frames, 180° at 4K 59.94p = `1/120` on all 240 frames; turning the dial while recording ramps the exposure frame by frame.
  - Movie → stills on `Angle` returns Sony's shutter immediately (dial adjustable); stills → movie and power-on in movie on `Angle` apply the angle's time without touching the dial; frame-rate changes recompute it; `P` / `A` fall back to `Speed`.
  - Unicorn emulation of the AP code (codes for every angle, movie rate and S&Q rate, the `0x401C` bytes, the commit) and of the CP handler (store, clear, Sony fallback).
- **Boundaries**:
  - S&Q has not been checked on camera yet. With S&Q at 120–240 fps, the smallest angles ask for more than `1/8000 s` (up to about `1/15000 s`); the CP clamps at Sony's own `0x1F00`.
  - The package changes `cpapp-b.bin`, which the SD updater also writes to the CP NOR; recover with the Fastboot route if an install fails.
