# Method 11: OpenGate (3:2 Full-Sensor Video: 4K / 5.7K / 3.5K 60P, NTSC & PAL)

[中文](README.md) · [Implementation & Four-Core Architecture](IMPLEMENTATION.md) · [Native Source](../../native/open-gate/README.md) · [Modification methods](../../README.en.md#2-modification-methods)

Adds **four native 3:2 OpenGate** recording modes directly to the Sony ILCE-7M4 (A7 IV) Movie File Format menu (`MID 34`), using the full 3:2 sensor height with a pure four-core firmware-branch architecture, independent Movie `MR1 / MR2 / MR3` slot recall, and seamless direct switching alongside stock 16:9 modes, [Uncropped Full-Frame 4K 60P/50P](../12-uncropped-4k60-ff/README.en.md), and [3.5K Oversampled Full-Frame 1080P](../15-oversampled-35k-1080p/README.en.md):

| Menu Entry | Output Resolution (3:2) | Sensor Readout | TV System / Frame Rate | Codec Pipeline | In-Camera Playback |
|---|---|---|---|---|---|
| `XAVC S 4K 3:2 24/25P` | `3840 × 2560` | Full-frame `0x08C0` / `0x0880` | NTSC `24p` / PAL `25p` (locked) | XAVC S (H.264, e.g. 100M/140M 4:2:2 10-bit) | Supported |
| `XAVC S 5.7K 3:2 24/25P` | `5760 × 3840` | Full-frame `0x08C0` / `0x0880` | NTSC `24p` / PAL `25p` (locked) | XAVC S / HEVC-ready (`M=1`, `elst=0`) | Guarded in-camera to prevent HW decoder deadlock; play/edit on PC |
| `XAVC HS 3.5K OG` | `3456 × 2304` | Full-frame 2×2 binned `0x5002` (`3504×2336`) | NTSC `60/30/24p` & PAL `50/25p` | XAVC HS (H.265 10-bit, 4:2:0 / 4:2:2) | **Supported** |
| `XAVC S 3.5K OG` | `3456 × 2304` | Full-frame 2×2 binned `0x5002` (`3504×2336`) | NTSC `60/30/24p` & PAL `50/25p` | XAVC S (H.264 8-bit 4:2:0 / 10-bit 4:2:2) | **Supported** |

> `3.5K OG` outputs exact `3456 × 2304` (3:2, 128-px aligned on both axes to satisfy BIONZ XR `tcalc_isp` `yccomp=2` `unit=32` and 2-stripe TDL/STP alignment; clean `1.014×` downscale from `3504×2336` with zero cropping, letterboxing, or vertical stretch).

---

## Video Pipeline & Cross-Core Control Flow

```mermaid
flowchart TD
    subgraph CTRL["Control Plane: Four-Core Pure Firmware-Branch Sync"]
        U["User selects MID 34 entry (21 rows)
4K OG (5641) / 5.7K OG (5642)
3.5K HS OG (5643) / 3.5K S OG (5644)"] --> AP_MENU["AP appFw.so (6.20 slim runtime)
Independent MR1/2/3 /setting/og_mr_slots.dat + Photo-mode pre-select
Proxy exclusion (PRM 0x5A7 + caution 0x0204E89B) + real S&Q guard
50 Hz tick_runtime.c + lineage_recycle.c retired-slot reclamation
VDF SET_YUV_MUTE (0x014d) blackout on Legacy OG exit"]
        AP_MENU -->|"In-process call 0x4F01/0x4F02 (~20 ns)"| MPR_CTRL["libmpr.so
og_mpr_state (0x650200)
mode = 0..6 (incl. 3.5K OG/HD)"]
        AP_MENU -->|"Pre-first-frame sync & CMD 0x4000 'OGCP' (<1 ms)
Atomic MPR rollback if CP fails"| CP_CTRL["CPAPP-B.BIN
og_cp_state (0x00117100)
Auto-reconcile via GET_STATE after STR resume"]
    end

    subgraph DATA["Data Plane: End-to-End 3:2 Video Stream"]
        SEN["1. Full-Frame 3:2 Sensor Readout
4K/5.7K OG: PAL 0x0880 / NTSC 0x08C0 (S0..S10 shadows)
3.5K OG: Full-frame 0x5002 (3504x2336) + 24p H=375/V=4004
IRQ-save spinlock 3-slot materialize-once drec cache (0x117180)"]
        --> CP_SGC["2. CP / ISP Geometry, Clock & Bad-Pixel Correction (DDX)
4K/5.7K: ROM delta SGC (0x1141C0/0x114FC0) + 0x8000 BASE DDX
3.5K OG: Movie 0x5002 SGC (0x1113B4) + 2x2 Bayer DDX (og_cp_ddx.c)
0x449274 + 0x44E392 dual-point ClockControl guard"]
        CP_SGC --> CP_OUT["3. CP Size-Class 3 Output, Stripes & STP slot[15]
4K OG: 3840x2560 (2-stripe STP)
5.7K OG: split=3 + DmmCfg (0x43F/0x5F2) -> 5760x3840 (4-stripe STP)
3.5K OG: 3456x2304 (2-stripe TZ Calc + STP)"]

        CP_OUT -->|"Live-View Branch"| DISP_AF["4a. Preview Geometry & Tracking Box Fix
0x1E4B78 + 0x1E4DA0 map LCD/EVF/HDMI to 3:2
0x5B08B2 scales tracking box height by 27/32 centered
Dynamic og_lcdfill (0x117480) + red border PRM[0x643]=0"]
        DISP_AF --> LCD["LCD / EVF / HDMI 3:2 Live View"]

        CP_OUT -->|"Encode Branch"| AV_DISP["4b. AVCAM (av-cam.bin) Stateless (W, H) Dispatch
A3-clip & A0-unit (w23!=0 safe)
103 synthetic descriptors + 46 HEVC / 57 AVC profiles
DFS 4K clock width threshold lowered to 3456 (0xD80)"]
        AV_DISP --> IMOLA["5. Imola Hardware Video Encoder
Compresses 3840x2560 / 5760x3840 / 3456x2304"]
        IMOLA --> MPR_MUX["6. libmpr.so Pure-Branch Muxer (22 hooks H0..H21)
SetEncOpenParam / ClipInfo / MP4 stsd accept 3456 & 5760
5.7K forces elst=0 (M=1) and 1:1 PAR
H12 playback whitelist + H21 MR entries[16] FIFO reclaim"]
        MPR_MUX --> SD["7. Standard 3:2 MP4 Written to SD Card"]
    end

    subgraph PB["Playback Safety Guard"]
        SD -->|"Album playback reads tkhd"| PB_GUARD["mpr::PbStart width guard
3.5K OG & 4K OG play back natively
Blocks width > 4096 (5.7K) safely"]
    end

    CP_CTRL -.->|"Gated: Movie mode & FF==0"| CP_SGC
    MPR_CTRL -.->|"Mode gate"| MPR_MUX
```

---

## Key Capabilities & Fixes (Aligned to Main `6.21` Lean No-SSH Layout)

- **Cold-boot safety & unified hardware bad-pixel correction (DDX)**: Permanent-RX `.rodata` gates in Bank-1 (`0x00BA33E0..0x00BA35F0`), Bank-2 (`0x00BA6594..0x00BA66E8`), and Bank-3 (`0x00F31E40..0x00F32000`), CRC-verified RX code (`0x0010A000..0x0010D000`), relocated RW shadow pool (`0x00117100..0x001178BC`, completely clear of R356 N1WO slots), and **0 bytes modified** in ARM reset stack (`0x00108000..0x0010A000`), CP `.data` (`0x00F32000..0x01046000`), or LUT `XN=1` RW pages (`0x0011C000..0x0011E000`). `og_cp_ddx.c` hooks `0x7D9EA6`/`0x7DDA94`/`0x7DA8B2` for Legacy OG `0x8000` BASE redirect and real-time 2×2 Bayer phase-preserving `0x5002` projection from the camera's own factory+user (`idx0`) defect map (still `0x5002` isolated).
- **3.5K OG (`3456×2304` 24–60p) hardware closure & expanded profiles**: Dedicated `H=375, V=4004 < 4096` NTSC 24p timing eliminates the `-0.85 EV` fast-shutter dark band; AVCAM expands to **103 synthetic descriptors** (**46 HEVC / 57 AVC**, adding 3.5K OG 60p/50p AVC 50M and HEVC 140M/50M); IRQ-save 3-slot `drec` shadow cache (`0x00117180`) + `0xA1E49A`/`0xA1E51E`/`0x9FFCDE` deliver clean `24p ↔ 30/60p` restarts; dynamic STP `slot[15]` registration eliminates `-14` `STP_ERROR` across `3.5K OG` (2-stripe), `4K OG` (2-stripe), and `5.7K OG` (4-stripe).
- **EVF/HDMI 3:2 geometry & `27/32` tracking box (`7.16`)**: Unifies LCD, EVF, and HDMI under 3:2 projection (`0x1E4B78` + `0x1E4DA0`) and scales touch/subject tracking frames vertically by `27/32` centered (`0x5B08B2`).
- **Independent Movie `MR1 / MR2 / MR3` recall, Photo-mode pre-selection, Fn/C1-C2 shortcuts & dedicated Proxy caution (`7.18–6.19`)**: Atomic 28-byte `'OMR1'` `/setting/og_mr_slots.dat` preserving Legacy OG 24p/25p bitrates across mode switches; all 8 custom movie formats are selectable directly from Photo mode (matching stock behavior) and via Fn / C1-C2 (`scr7036_0009`) / My Menu; clicking any greyed-out OpenGate entry while Proxy is On shows the dedicated caution `0x0204E89B` via `InhibitCautionMgr` hooks (`0x1922420`/`0x1C14F50`), with odd-count UXC `h3` header encoding fixed in `build_og_uxc.py`; `lineage_recycle.c` + MPR `H21` reclaim retired FJ/MR/FD/PO slots to eliminate degradation after 16 transitions; dual-layer AP `VDF SET_YUV_MUTE` + CP ClockControl guard eliminate Legacy OG exit yellow flash.
- **Real S&Q / Timelapse guard, APS-C/S35 exclusion & lean AP runtime**: Authoritative `exposure_mode (0x02909CC8)` disables all custom formats in S&Q/Timelapse; APS-C / Super 35mm (`PRM 0x5aa`) is disabled across all 10 custom movie formats with bidirectional manual APS-C=On exclusion; lean production builds use 41-line 50 Hz `tick_runtime.c` with `--gc-sections` (`RX -14.4%`, custom `.bss -80.7%`).
- **5.7K OG + S-Log3 / 3D-LUT 8-buffer DMM fix (`6.08`, on-camera verified)**: Adds dedicated `DmmCfg.bin` `Pool 0xaa` (`parent=0x712`, `8 × 28.875 MB = 231 MB`, unit `0x43f → 0x8ff`, dropping 17 dead single-key unit rows to keep exact 42,976 B) to eliminate `0xFFFF8026` DMM starvation stuttering in 5.7K OG + S-Log3 / 3D-LUT.
- **OG → Photo band/flash & post-sleep ClockControl fixes (`6.05 / 6.06`, on-camera verified)**: Uses `0x00D3458C` bits[10:8] `0x700` live-mode gate, guards `0x449274` sleep transitions, aligns STR wake, and defers Photo OGCP retirement until post-`0x1031` `before_cp_format`, eliminating the 20% top band, mid-stream false-color flash, and post-sleep 5.7K OG hang.
- **CP/AP stability hardening (`6.10 / 6.12`, offline emulation + on-camera verified)**: Soft-float `og_cp.elf` build (`-mcpu=cortex_a9-neon-vfp3 -mfloat-abi=soft`, 0 VFP/NEON insns) + 8-byte SP alignment across 12 `og_cp_gates.S` stubs; preserves deferred Legacy OG retirement flags across double `SET_MODE(0)`; always sets `sync_stock = 1u` for `OG_SHADOW_5002_24P`; resets `adapter_engine.phase` in `commit_deferred`, recovers `OG_SWITCH_FAULT` in Photo mode, adds acquire fence to `maybe_trigger_lcd_refresh`, and serializes `og_record_save` with a spinlock; **`6.12` adds `ap_infra_exec_wait (0x035ED6E0)` sync-call serialization (`0x035ED798` / `0x035ED8E4` + `og_infra_sync_mtx`)**, preserving the exact stack frame for R310 `0x093091F8` while eliminating the RB-tree AB-BA promise-steal deadlock on concurrent `CMD 0x4000` during rapid dial switching.
- **PAL `MR3 ↔ AUTO` CP HD park, Photo Direct Rec, boot 3:2 stretch & cold-boot wake fixes (`6.13–6.19`, on-camera verified)**:
  - **PAL `MR3 (4K OG 25p) ↔ AUTO (Stock 4K 25p)` yellow-blue color fix (`6.18`)**: Adds `og_fw_cp_hd_park(int ntsc)` (`CMD 0x4000 size=5`) + `ad_last_cp_size` inside `port_og_mr_cp_pre` / `port_og_mr_batch_pre` whenever a live Movie dial/MR switch crosses the Legacy OG boundary onto a non-HD target, mirroring the menu path's clean HD park to bypass CP's `30 ms` same-format fast path without touching CP's VD ISR;
  - **Photo Direct Rec OG stop & 4K FF recovery (`6.05 / 6.09 / 6.10`)**: Gates Photo OGCP retirement on `ad_mpr_entered` (cleared only in `on_exit_rec 0x1031`) and reclaims stale non-private AVCAM R344 slots/maps on stop-EOS to prevent permanent `state.exhausted=1`;
  - **Cold-boot 4K OG stretch & independent XAVC S 4K FPS (`6.09`)**: Arms a 2-stage zero-blink post-`0x1030` LCD VDF refresh (`+150 ms` / `+600 ms`) for pre-applied 3:2 OG and maintains independent `ad_s4k_fps_slots[3]` across Stock S4K and 3.5K OG;
  - **Zero-idle-IPC boot/STR hardening (`6.19`)**: Replaces blind 0.5 s DCAL `CMD 0x4000` polling with event-driven `ap_dcal_on_power_on` + `ap_dcal_on_cp_ready` gated behind `ad_mr_loading`, eliminating cold-boot live-view freeze hazards and removing obsolete experimental CP hooks.
- **Bitrate isolation, 4K/5.7K OG exit VDF refresh, Card `M1–M4` MR recall & sound/AutoReview fixes (`6.20–6.21`)**:
  - **Independent carrier bitrate slots (`6.20`)**: Tracks per-format bitrates (`ad_s4k_qual_slots` / `ad_shd_qual_slots`) so changing one OpenGate format's bitrate no longer mutates other OG modes;
  - **Clean 16:9 live-view exit from `4K/5.7K OG` (`6.20`)**: Forces an immediate VDF layout refresh when switching from 4K/5.7K OG back to non-OG 16:9 formats in menu (no longer stays stuck in 3:2 until entering/exiting Playback);
  - **SD Card `M1–M4` custom slot save/recall (`6.20`)**: Hooks `0x26ae568` (`port_og_save_expand_mr`) and extends `/setting/og_mr_slots.dat` across Card `M1–M4` slots so custom OG/3.5K/5.8K formats save and recall cleanly instead of reverting to XAVC S 4K;
  - **`3.5K OG (S/HS)` & `3.5K HS HD 4:2:2` Photo-mode / cross-mode in-camera playback fix (`6.26 / 6.01`)**: `libmpr.so` hooks `H8/H9/H10` (`0x225728`/`0x225b64`/`0x225ba8` inside `fn 0x2256fc`) previously gated width remapping on `og_mpr_state.mode ∈ {3, 4}` (and `mode == 6` for `H9` `1920`), causing `IntegPlayGetRecordInfoFromMp4 (0x228d4c)` / `GetRecordInfoFromMp4 (0x228fa8)` to fail when playing 3.5K OG clips in Photo mode (`mode == 0`) or another Movie format; `H8..H10` now unconditionally map `3456`/`3504` (and `1920` in `H9`) → `3840` while keeping `5760` gated on `mode == 2`;
  - **Custom shutter burst cadence, boot/STR startup latency & AutoReview burst hang fix (`6.20–6.21`)**: See [Method 06: Custom Sounds](../06-custom-sounds/README.en.md#shutter-sound-during-high-speed-bursts).

---

## On-Camera True Frame-Rate & Zero Frame-Drop Test (2026-12-09)

All four OpenGate modes were tested on an ILCE-7M4 (`1/500 s` shutter) filming a **180 Hz four-track UFO motion test** (180 Hz / 90 Hz / 45 Hz / 22.5 Hz) with full container PTS audit, per-frame sub-pixel displacement tracking, and cumulative timing residual analysis:

| Mode | Resolution / Codec | Nominal FPS / Frames | 180 Hz Track Advance (Display Steps/Frame) | Measured FPS (180 Hz Clock) | Cumulative Residual (RMS) | Dup / Drop | Verdict |
|---|---|---|---|---|---|---|---|
| **`XAVC S 4K 3:2 24/25P`** | `3840×2560` / H.264 10-bit 4:2:2 | `23.976p` / `156` | Strict **7 (77×) / 8 (78×)** alternation | **`23.99 fps`** (`23.990`) | `-4.20 ~ +5.07 ms` (`2.70 ms`) | **0 / 0** | True `23.976p`, 0 drops |
| **`XAVC S 5.7K 3:2 24/25P`** | `5760×3840` / H.264 10-bit 4:2:2 | `23.976p` / `180` | Strict **7 (87×) / 8 (92×)** alternation | **`23.96 fps`** (`23.955`) | `-6.30 ~ +5.72 ms` (`2.68 ms`) | **0 / 0** | True `23.976p`, 0 drops |
| **`XAVC S 3.5K OG`** | `3456×2304` / H.264 10-bit 4:2:2 | `59.94p` / `420` | **419/419 exact 3 steps** (`37.95 ± 0.09 px`) | **`59.95 fps`** (90 Hz `59.952`) | `-0.74 ~ +0.56 ms` (`0.27 ms`) | **0 / 0** | True `59.94p`, 0 drops |
| **`XAVC HS 3.5K OG`** | `3456×2304` / HEVC 10-bit 4:2:2 | `59.94p` / `420` | **419/419 exact 3 steps** (`37.95 ± 0.06 px`) | **`60.05 fps`** (22.5 Hz `60.048`) | `-0.75 ~ +0.72 ms` (`0.35 ms`) | **0 / 0** | True `59.94p`, 0 drops |

- **Beat-frequency confirmation**: Both 24p modes exhibited half-step phase flips every **66–67 frames** (matching `0.5 / (180/23.976 - 7.5) = 66.6` frames), and both 60p modes showed exact 3-step advances across all 838 intervals with `0.000000 s` A/V duration skew.

## Validation Scope

- On-camera verified (`7.13–7.28`): `3.5K OG` H.264/H.265 24/30/60p (`1/125 s` zero dark band; 22/22 cross-format switches + 53 consecutive rec/stop cycles with 0 `STP_ERROR` / 0 `FACE TIMEOUT`), `5.7K OG` 25 s 600-frame capture with 0 `STP_ERROR`, `MR1/2/3` recall without yellow flash, real S&Q guard, and all 4 UFO frame-rate captures above.
- On-camera verified (`6.03–6.09`): unified hardware DDX bad-pixel correction, expanded 3.5K OG 60/50p bitrates, Photo-mode custom format pre-selection, Fn/C1-C2 & My Menu switching, dedicated Proxy-on OpenGate caution (`0x0204E89B`), APS-C/S35 bidirectional exclusion, retired-slot reclamation, `6.05/6.06` zero-band/zero-flash OG→Photo & post-sleep recovery, and `6.08` 5.7K OG + S-Log3 / 3D-LUT smooth capture via `Pool 0xaa`.
- On-camera verified (`6.10–6.12`): soft-float CP build & 8-byte SP alignment, `OG_SWITCH_FAULT` recovery, `og_record_save` spinlock, `/log/lut` persistence, and `6.12` `ap_infra_exec_wait (0x035ED6E0)` sync serialization + CP `loc_mtx` / `PP=OFF` MLUT guard verified under rapid-switching stress testing (17 dial switches in 4 s, 4 OpenGate switches, 13 recordings, 161/161 `cp_format` pairs, 0 `ULOGIO` errors, `A=0` across all key UIPC queues).
- On-camera verified (`6.13–6.19`): PAL `MR3 (4K OG 25p) ↔ AUTO (Stock 4K 25p)` zero-color-glitch switching via CP HD park, Photo Direct Rec 4K/5.7K OG stop recovery, cold-boot 4K OG 3:2 aspect refresh, independent XAVC S 4K FPS memory, and clean `6.19` cold battery-pull / STR-wake startup.

---

## Unified Menu Naming & System Compatibility Guards

- **Streamlined menu labels across all 68 UXC banks**: Displays **`XAVC S 4K OG`**, **`XAVC S 5.7K OG`**, **`XAVC HS 3.5K OG`**, **`XAVC S 3.5K OG`**, **`XAVC S 3.5K->HD`**, **`XAVC HS 3.5K->HD`**, **`XAVC S 4K FF`**, and **`XAVC HS 4K FF`**.
- **Menu-exit 3:2 refresh & Still HEIF `RemotePresenter` guard**: Preserves `VDF 0x014b` 3:2 aspect layout refresh across `4K FF → 4K OG` Menu-to-LiveView exits, and hooks `remote_presenter::is_menu_supported` (`0x024506b8`) to filter all 12 custom-reclaimed dormant `pub_id`s so Still HEIF format switching never triggers PTP `RemotePresenter` enum assertions while keeping camera MenuDB UI 100% intact (on-camera verified).
- **Standby power optimization & `RemotePresenter` idle throttle**: Unified mainline integrates `ap_power_opt.c` (adaptive `20 ms / 100 ms` `tick_worker`, 5-worker event wakeup, and stock `RemotePresenter` `0x01f06418` `0.5 Hz` idle throttle with 0-latency connect wake); see [Method 24: Standby Power Optimization & RemotePresenter Idle Throttle](../24-standby-power-optimization/README.en.md).
- **S&Q 60p/50p support, independent Normal/S&Q slot memory & cross-dial `3.5K->HD` 120p/100p removal ([`sq_custom_ap.c`](../../native/open-gate/src/ap/sq_custom_ap.c))**:
  - **S&Q 60p/50p custom modes**: Enables **`XAVC HS/S 3.5K OG`**, **`XAVC S/HS 3.5K->HD`**, and **`XAVC S/HS 4K FF`** in True S&Q (`1–60 fps` NTSC / `1–50 fps` PAL capture rates, including all 6 S&Q 4K XAVC S 4K 60p/50p 140M/50M AVC encoder profiles; Timelapse, 4K/5.7K 24p OG, and 5.8K PAL 50p remain safely disabled).
  - **Dual-table Normal/S&Q slot isolation & 15-slot MR persistence**: `/setting/og_mr_slots.dat` (15-slot v3 with v2/v1 backward compatibility) persists custom formats across both Normal Movie (`M`, `MR1–3`, Card `M1–4`) and S&Q (`MR1–3`, Card `M1–4`); Normal Movie carrier FPS/bitrates (`/setting/og_carrier_slots.dat`) and S&Q 9-slot Rec-FPS/bitrates (`/setting/og_sq_slots.dat`) persist independently on `MR0`, while temporary `MR1–3` / Card `M1–4` edits remain isolated in volatile RAM without mutating `MR0`.
  - **Cross-dial `3.5K->HD` 120p/100p removal**: Hides, disables, and clamps `120p/100p` for both `XAVC S/HS 3.5K->HD` across Normal Movie, True S&Q, Still, and Playback menus while leaving stock `XAVC S HD` `120p/100p` completely untouched.
