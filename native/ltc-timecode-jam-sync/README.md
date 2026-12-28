# 3.5 mm Mic-In LTC Timecode Jam-Sync & S&Q Free-Run TC Catch-Up Source

Self-contained authored C / ARM Thumb-2 / AArch64 sources, standalone zero-dependency PC LTC generator, and exact A7M4 layout manifest for **Method 30: 3.5 mm Mic-In One-Shot LTC Timecode Jam-Sync & S&Q Free-Run TC Catch-Up** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 30: 3.5 mm Mic-In LTC Timecode Jam-Sync](../../methods/30-ltc-timecode-jam-sync/README.md) ([English](../../methods/30-ltc-timecode-jam-sync/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Contents

- `ltc_proto.h`: Shared ABI, pure fixed-point SMPTE 12M helpers, ZQ ADT `0x827F0741` flow[5] audio tap constants, CP InfraBB `0x200D` Timecode & Audio front-end IPC (`0x0322`/`0x0334`/`0x0339`/`0x033F` & `0x0400`/`0x0401`/`0x0402`/`0x0404`), and read-only CP `0xE9` `"LTCT"` `GET_TC` wire protocol (`16 B` req / `32 B` rep).
- `ltc_sync_ap.c` & `ltc_sync_ap.h`: Freestanding AArch64 AP SMPTE 12M bi-phase mark decoder, one-shot jam-sync controller, and S&Q Free-Run TC catch-up engine compiled by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py) into `appFw.so` `PH[28..29]` (zero FP/SIMD, zero LSE):
  - Adds native `Setup -> TC/UB -> 3.5mm LTC Sync` (`Group 0x0A[6]`, `MID 170 / 0x00AA`, `pub_id 0x00A9`, 12 localized UXC strings `0x0204E918..0x0204E923`) with in-place `PRM 0x1B83` menu repaint.
  - Temporarily configures 3.5 mm external mic input (`0x05`), taps 48 kHz PCM from ZQ ADT `0x827F0741` flow[5], decodes SMPTE 12M frames (`23.976`/`24`/`25`/`29.97 NDF`/`29.97 DF`/`30`), applies pipeline latency compensation (`80 ms`), programs CP Timecode (`0x0400..0x0404`), and restores audio settings cleanly.
  - Tracks Free-Run Timecode across S&Q sessions via read-only CP `0xE9` `"LTCT"` queries and automatically catches up Free-Run TC upon returning from S&Q to Normal Movie (`vtable 0x59DC3A0` manual preset & `0x59DC3F0` TC Run hooks).
- `ltc_tc_cp.c`: Freestanding ARM Thumb-2 read-only CP `0xE9` `"LTCT"` `GET_TC` handler compiled by [`native/open-gate/build_og_cp_avcam.py`](../open-gate/build_og_cp_avcam.py) into `.cp_ext_stream` (boot-zeroed 32 B diagnostic state at `0x00117060..0x0011707F`, multiplexed inside [`../exposure-waveform-v2/wfm2_cp_hooks.S`](../exposure-waveform-v2/wfm2_cp_hooks.S) at +0 B bridge cost). Performs lock-free 2-pass tear-safe reads of CP InfraBB live TC (`0x0106B078`), `sTCMode` (`0x0121FCC0`), `fps_idx` (`0x0121FCC4`), and `StateManager+8` (`0x00F58100`).
- `pc_ltc_generator.py`: Zero-external-dependency Python 3 SMPTE 12M LTC generator supporting live Windows sound-card output (`winmm.dll` `waveOut` 4-buffer streaming) and cross-platform 48 kHz 16-bit stereo WAV export (`--wav`), with configurable frame rate (`23.976`/`24`/`25`/`29.97`/`29.97df`/`30`), `--wallclock` alignment, `-24 dBFS` Mic-In-safe default output level, and 30 µs rise-time slew shaping.

## PC LTC Generator Usage

```powershell
# List Windows audio output devices
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --list-devices

# Stream live 29.97 DF wall-clock LTC at -24 dBFS to a 3.5 mm audio output
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 29.97df --wallclock --dbfs -24

# Export an offline 10-second 23.976 NDF LTC WAV file
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 23.976 --start 01:00:00:00 --duration 10 --wav ltc_23976.wav
```

No Sony firmware binaries are bundled in this repository.
