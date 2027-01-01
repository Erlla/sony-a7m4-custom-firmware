# Native Cine EI / Cine EI Quick (Dual Base ISO 800 / 3200) Source

Self-contained freestanding AArch64 AP runtime source and layout manifest for **Method 34: Cine EI / Cine EI Quick (Dual Base ISO 800 / 3200)** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 34: Cine EI / Cine EI Quick](../../methods/34-cine-ei/README.md) ([English](../../methods/34-cine-ei/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Upstream Attribution

The Dual Base ISO (800 / 3200) Cine EI / Cine EI Quick architecture and CP VFX MLUT EI-gain bridge concepts are adapted from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (Apache-2.0) and integrated into the unified A7 IV Stage 1C `PH[28]` AP runtime and CP `.cp_ext_stream` extension.

## Contents

- `cine_ei_ap.c`: Freestanding AArch64 AP module compiled into `appFw.so` `PH[28..29]` by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py):
  - Enables Sony's native `On (Cine EI)` and `On (Cine EI Quick)` rows under `Log Shooting Setting → Log Shooting` (`PRMID 1438`), plus `Base ISO` (`Low 800` / `High 3200`, `PRMID 1636`), `Switch Base ISO` (`PRMID 1637`), `Exposure Index` (`PRMID 1638..1640`), and latitude offsets (`PRMID 8085..8087`) with `PRMID 8074` locked to ISO 3200 under Sony's `model_lock` (`0x02ee71e8` / `0x02ee6ec4`).
  - Strictly gated to live Movie mode (`g_still_movie_switch && g_direct_rec && g_shoot_mode == 3`), leaving Stills, Photo Direct REC, and Album Playback untouched.
  - Locks physical sensor ISO to Base ISO `800` (wire `20`) or `3200` (wire `26`) across `ISO 0x4029`, `Bulk 0x4063`, `MR` recall, and `SetLutParam`, while dispatching `'LUT1'` `op = 5` (`CINE_EI_MLUT_OP_SET_EI_GAIN`) to CP [`../open-gate/vfx_mlut.c`](../open-gate/vfx_mlut.c) so monitoring previews the selected Exposure Index without baking EI gain into the recorded Log stream (including 4K FF anti-bake protection and unity EIGAIN guard when Custom Log profiles 1..5 are active).
  - Also co-hosts the two compact Double Exposure Still Fn Menu assembly hooks (`me_dbl_fn_belt_gate_hook @ 0x021ae194` and `me_dbl_fn_tile_icon_hook @ 0x021af3ec`) for [Method 26](../double-exposure/README.md).
- `reference-layout.json`: Exact AP/CP hooks, PRMIDs, IPC ABI, and verification summary.

No Sony firmware binaries are bundled in this repository.
