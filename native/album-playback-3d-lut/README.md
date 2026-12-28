# Album Movie Playback Real-Time 17³ 3D-LUT Source

Self-contained authored freestanding AArch64 C source and exact A7M4 layout manifest for **Method 21: Album Movie Playback Real-Time 17³ 3D-LUT**.

See:
- [Method 21: Album Movie Playback Real-Time 17³ 3D-LUT](../../methods/21-album-playback-3d-lut/README.md) ([English](../../methods/21-album-playback-3d-lut/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `ap_playback_lut.c`: Freestanding AArch64 AP controller bridging Album Movie Playback (`g_system_mode == 0xB || 0xC`, Movie clips `g_pb_content_info[0] == 1 || 2`, `Display LUT == On`) to Sony's live CP InfraBB -> VEF `PathProcessPbResize` 17³ 3D-LUT pipeline (QID `0x92840747`, commands `0x0166` -> `0x0167` -> `0x0165` -> `0x0162`):
  - **Priority 1 (Embedded LUT metadata)**: matches the 4 built-in Sony preset `.cube` names (`SL3SG3Ctos709`, `SL3SG3tos709`, `SL3SG3CtoR709-800`, `SL3SG3toR709-800`), registered User LUT slots 1..16 (`/log/lut/LUT%03d.LUT` uploaded via DMM `0x62A` `dword_8A8B0FC` with slot-key DMM caching), or external SD sidecars (`/PRIVATE/M4ROOT/GENERAL/LUT/<name>.cube`) uploaded by Sony's `sequence_embedded_lut_apply` (wrapped at `0x031C4044` to auto-open DMM `0x62A` on cold-boot playback).
  - **Priority 2 (S-Log3 / S-Log3.Cine / ARRI LogC3 / RED Log3G10 without embedded LUT)**: applies the active `Select LUT` (`s709`, `709(800%)`, or User 1..16) based on `CaptureGammaEquation` (`0x54`/`0x55` S-Log3, `0x41` ARRI LogC3, `0x42` RED Log3G10) and `ColorPrimaries` (`0x34`/`0x35`), splitting shooting-mode state (`g_shoot_mode`) from playback gamma (`g_pb_gamma_enum`) so Album `Select LUT` previews never overwrite the shooting DMM slot.
  - **Strict isolation**: Still photos, non-Log movies (Rec.709 / HLG / S-Cinetone / Standard), `Display LUT == Off`, and shooting mode always force VEF LUT OFF (`{0, 0, 0, 0}`).
  - **Minimal hook footprint**: hooks the 3 active `infra_wrapper_bb` entry points (`0x035BF0D4`, `0x035BF0E4`, `0x035BF358`) plus cold-boot DMM `0x62A` open (`0x031C4044`).

## Companion CP Pipeline

The CP-side VEF playback MLUT driver lives in [`native/open-gate/vfx_mlut.c`](../open-gate/vfx_mlut.c) and is built by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py):

- **Isolated VEF playback state** (`0x01566800..0x0156682F`, 48 B) and dedicated DMA callback (`0x0064A3F7`) keeping Album playback isolated from Camera shooting MLUT state.
- **Colorbar `0x0167` deadlock bypass** (`0x001A3812`: `04d1` -> `04e0`): skips `SendVEF_SetEffectColorbar(wait=1)` caused by Sony's stale `0x10` shadow path mode during `CMD 0x0167`.
- **MLUT EI-gain upper clip** (`+0x31C = 0x7FFF`, `+0x300 = 0` unity bypass when `ei == base_iso`): matches Sony's ROM unity EI-gain table so VEF playback outputs clean 17³ LUT-graded frames.

## Verification

- Verified on-camera on ILCE-7M4 across built-in presets, User LUT slots 1..16, and external SD `.cube` sidecars, and backed by 2x-ASLR CP+AP E2E Unicorn emulation.

No Sony firmware binaries are bundled in this repository.
