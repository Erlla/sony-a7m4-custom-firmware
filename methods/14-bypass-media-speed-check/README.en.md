# Method 14: Bypass Movie SD / CFexpress Card Speed-Class Restrictions

[中文](README.md) · [Standalone Patcher](../../native/bypass-media-speed-check/README.md) · [Layout Manifest](../../native/bypass-media-speed-check/reference-layout.json) · [Modification methods](../../README.en.md#2-modification-methods)

Stock Sony ILCE-7M4 (A7 IV) firmware enforces card speed-class gates (C10 / U3-V30 / V60 / V90 / VPG200 / VPG400) across movie and S&Q modes, displaying cautions `0x3b3..0x3bc` and blocking recording (for example, refusing `XAVC S-I` or high-bitrate S&Q on a V60 SD card).

This method patches **a single 4-byte AArch64 instruction** in `libmpr.so` (`RateCheck::GetMediaTransferRateInh`) to bypass software speed-class restrictions across all stock and custom movie formats—optionally paired with two defense-in-depth `appFw.so` hooks—while preserving empty-slot, unmounted, write-protect lock, card-full, and unformatted checks.

> [!WARNING]
> Bypassing software speed-class checks **does not increase a memory card's physical write speed**. If a card's real sustained write throughput is lower than the chosen video bitrate, recording may still stop once the internal buffer fills. Always test sustained recording on your card beforehand.

---

## Root Cause & Patch Locations (A7M4 6.02-Derived Layout)

All movie card-speed modals (`0x3b3..0x3bc`) and recording blocks trace back to `RateCheck::GetMediaTransferRateInh (0x00105A64)` inside `libmpr.so`, which feeds both `mpr::GetMovieRecStatus (0x000F6014 → AP 0x0264CB54)` and `mpr::StartMovieRec (0x0012D548 → AP 0x0345C29C)`:

### 1. Primary Patch: `libmpr.so` (1 instruction, self-sufficient)

| Patch | `libmpr.so` VA | Stock Instruction (LE) | Patched Instruction (LE) | Effect |
|---|---|---|---|---|
| `M9_MediaRateInhBypass` | `0x00105B5C` | `bf 16 00 71` (`cmp w21, #5`) | `13 00 00 14` (`b #0x105ba8`) | Branches directly to success return (`*out_can_rec = 1, *out_inh = 0, rc = 0`) after drive & mount checks pass |

- **Hardware safety checks preserved**: Drive-letter validation (`0x00105A6C`) and `GetMediaInfo`/mount checks (`0x00105AD0`) run **before** `0x00105B5C`, so missing, unmounted, unreadable, write-protected, full, or unformatted cards continue to be rejected normally.
- **Applies globally**: Covers all stock `XAVC S / HS / S-I` (4K/HD), `S&Q`, and custom `OpenGate`, `3.5K`, and `4K 60/50P FF` modes.

### 2. Optional Defense-in-Depth Hooks: `appFw.so`

Included in the unified AP layer (`native/open-gate/src/ap/movie_adapter.c`) to ensure AP-side rate properties and status flags also stay clear:

| `appFw.so` VA | Hook | Chain Target | Behavior |
|---|---|---|---|
| `0x026F992C` | `port_set_media_transfer_rate` | `0x026F8F78` | Elevates mounted cards (`media_type != 0`) to `(rate = 0xffffffff, media_type = 4)`; empty slots (`0`) pass through unchanged |
| `0x0264CB54` | `port_eval_movie_media_rate` | `0x035A734C` | Clears `out[0x38/0x3c/0x40/0x44]` (`0x1718/0x1719/0x171b/0x171c`) inhibit flags while preserving `out[0x34/0x35]` validity flags |

---

## Usage (Zero External Dependencies)

```powershell
python native/bypass-media-speed-check/patch_media_speed_check.py `
  --input  local/base/libmpr.so `
  --output output/libmpr.no-speed-limit.so

# Verify an already-patched binary
python native/bypass-media-speed-check/patch_media_speed_check.py `
  --input output/libmpr.no-speed-limit.so `
  --verify-only
```

> When building the unified OpenGate / 3.5K `libmpr.so` with `native/open-gate/build_og_mpr.py`, `M9_MediaRateInhBypass` is enabled by default (pass `--no-bypass-media-speed-check` to keep stock checks).

Place the patched `libmpr.so` back at `nflasha15:/lib/libmpr.so` and package/sign via [Method 01: Custom Update Signing](../01-custom-signing/README.en.md).

## Validation Scope

- **Offline emulation**: Dual-ASLR (`0x0` / `0x7b40000000`) Unicorn tests confirmed a simulated 10 Mbps card returns `(rc=0, can_rec=1, inh=0)` across Normal and S&Q `check_type 0..6`, while empty slots and invalid drive letters remain rejected; AP hooks verified under dual ASLR.
- **On-camera verification**: Confirmed on physical ILCE-7M4 hardware (`7.28`) with a V60 SD card across all stock movie and S&Q formats—no V90/VPG200 speed warnings appear and recording starts normally.
