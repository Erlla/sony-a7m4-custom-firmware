# Method 15: 3.5K Oversampled Full-Frame 1080P (`XAVC S 3.5K HD` & `XAVC HS 3.5K HD`, 24–60P)

[中文](README.md) · [Unified Four-Core Implementation](../11-open-gate/IMPLEMENTATION.md) · [Native Source](../../native/open-gate/README.md) · [Modification methods](../../README.en.md#2-modification-methods)

Stock Sony ILCE-7M4 (A7 IV) firmware does not offer full-frame 3.5K oversampled 1080P or `XAVC HS HD` (H.265 10-bit 1080P). Built on the same four-core pure firmware-branch architecture as [Method 11: OpenGate](../11-open-gate/README.en.md) and [Method 12: Uncropped 4K 60P/50P](../12-uncropped-4k60-ff/README.en.md), this method feeds full-frame sensor mode **`0x5002` (`3504 × 2336` readout → `3504 × 1972` 16:9 crop)** into the 1-stripe ISP oversampling pipeline to output crisp **`1920 × 1080`** in both H.264 and H.265 10-bit:

| Menu Entry | Output Resolution (16:9) | Sensor Readout | TV System / Frame Rates | Codec & Chroma | Proxy & Playback |
|---|---|---|---|---|---|
| `XAVC S 3.5K HD` (alias `5645`) | `1920 × 1080` | Full-frame `0x5002` (`3504×1972 → 1920×1080`) | NTSC `60/30/24p` & PAL `50/25p` (`100/120p` hidden/clamped) | H.264 (8-bit 4:2:0 / 10-bit 4:2:2) | **Proxy supported**; native playback |
| `XAVC HS 3.5K HD` (alias `5646`) | `1920 × 1080` | Full-frame `0x5002` (`3504×1972 → 1920×1080`) | NTSC `60/30/24p` & PAL `50/25p` (`100/120p` hidden/clamped) | **H.265 10-bit** (4:2:0 `comb=6` / **4:2:2 `comb=8`**) | **Proxy supported**; native playback + custom **`XAVC HS HD`** badge |

---

## Key Engineering Highlights

- **Unlocks native `XAVC HS HD` (`VideoParamComb = 8`, HEVC FHD 4:2:2 10-bit)**: `build_og_mpr.py` enables bit 8 across `M1..M8` bitmask getters and hooks `H13..H16` (resolution, MPF PQL `0x2C/0x2E`, and `HEVC_1920_1080_*` NRT XML strings), while AP `port_mpr_set_movie_param_1/2` rewrites only the main stream (`+0x178/+0x17c`) and leaves proxy stream fields (`+0x1a6/+0x1a8/+0x1ac`) untouched so dual-stream proxy recording works cleanly.
- **Native-styled `XAVC HS HD` album badge**: [`build_hs_hd_icon_uxc.py`](../../native/open-gate/build_hs_hd_icon_uxc.py) implements Sony's `/dev/ldec` RGBA4444 codec to stitch `XAVC HS` (`0x020024DB`) + `HD` (`0x020024C4`) in-place into unused slot `0x020024DC` inside `image_01_{23,32}_IPSX.uxc` with zero file growth. `appFw.so` returns class `5` for playback permission and class `6` strictly for the album UI icon lookup (`0x3612B34`/`0x3613D74`/`0x3614FB4`).
- **True `0x5002` routing, unified DDX & `MR1 / MR2 / MR3` support**: Fixes `3.5K HD` `size_class=5` (`0x011D0A5C`) so both modes consistently run on true `0x5002` 3.5K oversampling (`11.551 ms` RTMD readout, `+12.8%` H-MTF50 over stock HD) with real-time 2×2 Bayer phase-preserving DDX bad-pixel correction (`og_cp_ddx.c`); uses full-frame `XAVC S-I HD (140)` for intermediate parking, hides/clamps `100/120p` while leaving stock `XAVC S HD` `100/120p` intact, and shares Photo-mode pre-selection, Fn/C1-C2 switching, independent `MR1/2/3` persistence, authoritative S&Q/Timelapse guarding, APS-C/S35 exclusion, and the `6.20` slim AP runtime.

---

## On-Camera True Frame-Rate & Zero Frame-Drop Test (2026-12-09)

Tested on an ILCE-7M4 (`1/500 s` shutter) filming a **180 Hz four-track UFO motion test** (180 Hz / 90 Hz / 45 Hz / 22.5 Hz) with full container PTS audit and sub-pixel displacement tracking:

| Mode | Resolution / Codec | Nominal FPS / Frames | 180 Hz Track Advance (Display Steps/Frame) | Measured FPS (180 Hz Clock) | Cumulative Residual (RMS) | Dup / Drop | Verdict |
|---|---|---|---|---|---|---|---|
| **`XAVC S 3.5K HD`** | `1920×1080` / H.264 10-bit 4:2:2 | `59.94p` / `360` | **359/359 exact 3 steps** (`21.06 ± 0.13 px`) | **`59.94 fps`** (90 Hz `59.944`) | `-0.30 ~ +0.68 ms` (`0.17 ms`) | **0 / 0** | True `59.94p`, 0 drops |
| **`XAVC HS 3.5K HD`** | `1920×1080` / HEVC 10-bit 4:2:2 | `59.94p` / `360` | **359/359 exact 3 steps** (`21.06 ± 0.08 px`) | **`59.94 fps`** (90 Hz `59.944`) | `-0.75 ~ +0.48 ms` (`0.19 ms`) | **0 / 0** | True `59.94p`, 0 drops |

- **Beat-frequency confirmation**: `XAVC HS 3.5K HD` displayed two 90 Hz phase slips at frames **9** and **344** (`335`-frame interval vs theoretical `333` frames for `180.00 Hz` vs `59.9401 fps`), with `0.000000 s` A/V duration skew—confirming genuine `59.94p` capture with 0 dropped and 0 duplicate frames.

## Build & Validation Scope

- Built via the shared unified source tree and CLI builders in [`native/open-gate/README.md`](../../native/open-gate/README.md) (`build_og_cp_avcam.py`, `build_og_mpr.py`, `build_og_uxc.py`, `build_hs_hd_icon_uxc.py`).
- On-camera verified: true `0x5002` H.264 & H.265 10-bit 4:2:2 recording with `og_cp_ddx.c` bad-pixel correction, native album playback with `XAVC HS HD` badge, zero-crop boot/recall, Photo-mode pre-selection, `MR1–3` / Card `M1–4` persistence, APS-C/S35 guards, and the 180 Hz UFO captures above.
- **S&Q 60p/50p support & cross-dial `120p/100p` removal ([`sq_custom_ap.c`](../../native/open-gate/src/ap/sq_custom_ap.c))**: Enables `XAVC S / HS 3.5K->HD` in True S&Q (`1–60/50 fps`) with independent Normal Movie and S&Q FPS/bitrate slot memory, and hides/disables/clamps `120p/100p` for both `3.5K->HD` modes across Normal Movie, True S&Q, Still, and Playback menus while leaving stock `XAVC S HD` `120p/100p` 100% untouched.
