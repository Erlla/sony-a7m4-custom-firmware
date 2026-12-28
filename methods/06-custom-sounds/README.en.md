# Custom shutter and focus sounds

[中文](README.md) · [Implementation map](IMPLEMENTATION.md) · [Native source and build](../../native/custom-sounds/README.md)

Adds **Custom Shutter Sound** and **Custom Focus Sound** under Shooting → Shutter/Silent. **Mechanical, electronic front-curtain and electronic shutter modes can all play the imported shutter sound.** They share the shutter slot’s switch, WAV and volume. Switching shutter types preserves the setting. The mechanical shutter’s physical sound remains audible; the custom sound plays through the speaker.

AF-S / AF-A focus confirmation uses a separate clip or the stock default. Each sound slot stores its own switch, WAV and volume. Silent mode suppresses both custom sounds.

On builds with sound shortcuts, open Custom Key/Dial Set. for stills or movies, then assign Custom Shutter Sound and Custom Focus Sound to buttons under Shutter/Silent. On builds with Fn-menu integration, both items can also be added under Fn Menu Settings → Shooting → Shutter/Silent. Hardware buttons have been confirmed on an ILCE-7M4; Fn-menu integration has passed dual-ASLR offline emulation and remains pending on-camera verification. [Shortcut patch locations and method](IMPLEMENTATION.md#sound-shortcuts) · [Fn-menu integration](IMPLEMENTATION.md#sound-fn-menu)

Focus and shutter sounds **preempt each other, with the latest trigger taking priority**. Focus confirmation interrupts a playing shutter clip; taking a photo interrupts the focus clip. Another focus confirmation can interrupt and restart the focus clip. During a burst, each new exposure retriggers the sound. After activity stops, the final clip finishes naturally without replaying older requests.

## Long sessions

Addresses both custom sounds becoming unavailable after prolonged use or repeated power-switch cycles when background request identifiers are exhausted. Identifiers of completed requests are safely reused. Requests that may still receive a late reply remain isolated, and requests in progress retain their original identity.

## Files and operation

Place WAV files in **`PRIVATE/M4ROOT/GENERAL/SOUNDS/`** from the SD card root:

```text
PRIVATE/
└─ M4ROOT/
   └─ GENERAL/
      └─ SOUNDS/
         ├─ shutter.wav
         └─ focus.wav
```

1. Open Shooting → Shutter/Silent → Custom Shutter Sound and enable it.
2. Select Import from SD, choose the card and a WAV, then confirm.
3. Set the volume. Mechanical, electronic front-curtain and electronic shutters share this clip.
4. To customize focus confirmation, select a separate WAV under Custom Focus Sound, using the same directory.

Imported audio and filenames are saved internally and restored after power-on. The original card need not remain inserted. Existing saved clips remain usable; files for a new import belong in the directory above.

**Custom sounds may not take effect immediately after power-on. Wait a few seconds before use.**

| Item | Behaviour |
|---|---|
| Shutter sound | Available with mechanical, electronic front-curtain and electronic shutters; changing shutter type preserves its switch |
| Focus sound | Separate AF-S / AF-A clip or Default; AF-C and MF retain their existing rules |
| Volume | Independent 10%–100% levels in 10% steps; 50% is reference gain, 100% doubles the reference digital amplitude |
| Switch off | Disables that slot’s import and volume rows without disabling the other slot |
| Silent mode | Suppresses both custom sounds; existing selections resume when silence is disabled |
| File picker | WAV filenames, orange selection highlight and audio-specific confirmation |

Use short integer PCM WAV files: format 1, mono/stereo, 8/16/24/32 bits, 8–192 kHz, at most 1 MiB and 5 seconds. Compressed/floating-point WAV, damaged RIFF/chunks and unsafe filenames are rejected. User-authorized [YEAH.WAV, DAGOU.WAV and JIAO.WAV examples](../../examples/custom-sounds/README.en.md) are available.

The stock focus-signal setting also controls custom focus playback. Focus sound requires an actual focus-confirmation event. When focus and capture events arrive in succession, the latest trigger takes priority.

## Camera demo photos

**Menu location: custom shutter sound with mechanical shutter and electronic front-curtain enabled**

| Custom shutter sound | Custom focus sound |
|---|---|
| ![Mechanical shutter and electronic front-curtain enabled with the Custom Shutter Sound menu](images/shutter-menu-location.png) | ![Custom Focus Sound menu location](images/focus-sound-menu-location.jpg) |

**Independent switches, clips and volume**

| Shutter sound: Ciallo.wav, 100% | Focus sound: YEAH.WAV, 100% |
|---|---|
| ![Custom Shutter Sound enabled with Ciallo.wav and volume at 100%](images/shutter-settings.png) | ![Custom Focus Sound enabled with YEAH.WAV and volume at 100%](images/focus-sound-settings.jpg) |

**Select Import from SD to browse WAV files**

![Audio file picker](images/audio-import-picker.jpg)

## Reconstruct modified components

The repository distributes authored source and change recipes, without complete Sony firmware. The reference AP already contains the shared menu framework; **stock AP is not interchangeable**. Complete per-file SHA-256 hashes and the address layout establish compatibility.

```powershell
python -m a7m4.custom_sound inspect
python -m a7m4.custom_sound apply --ap local/sound-input/appFw.so --cp local/sound-input/cpapp-b.bin --fs-root local/sound-input/fs --output output/custom-sounds
```

Supply the exact AP, CP, `fs/lib/libmpr.so` and all 68 horizontal/vertical language resources listed by `inspect`. Outputs contain AP, MPR, resources, CP and a verification manifest, including mechanical shutter support, the current menu name and sound directory. Input files and existing outputs are preserved.

That command reconstructs its pinned basic sound layout. Apply mutual preemption separately to the complete CP in the current LUT/aspect integration layout:

```powershell
python -m a7m4.custom_sound_handoff --input local/integrated/cpapp-b.bin --output output/cpapp-b.handoff.bin
```

The [handoff recipe](../../a7m4/profiles/custom-sound-handoff.json) lists exact input/output hashes. The basic sound recipe's CP is not interchangeable with this integrated input. See the [handoff module](../../native/custom-sounds/handoff/README.md) for source and reproducible section builds.

After the base handoff, apply the current [sound lifecycle layer](../../native/custom-sounds/lifecycle/README.md) to both integrated components:

```powershell
python -m a7m4.custom_sound_lifecycle --component ap --input local/integrated/appFw.cached.so --output output/appFw.sound-lifecycle.so
python -m a7m4.custom_sound_lifecycle --component cp --input output/cpapp-b.handoff.bin --output output/cpapp-b.sound-lifecycle.bin
```

This layer covers startup preparation, idle focus-reservation cancellation, repeated focus playback and shared gain reads. Base LUT compilation caching stays enabled. Saved WAV audio is converted when playback resources are prepared; normal playback uses the prepared memory data. The [recipe](../../a7m4/profiles/custom-sound-lifecycle.json) pins complete component identities. Both AP and CP changes are required.

For missing or incorrect menu text, see the [resource-only repair](menu-resource-repair.md). After full-package integration, extract the final filesystem and run:

```powershell
python -m a7m4.custom_sound verify-resources --fs-root local/final-package-fs
```

## Shutter sound during high-speed bursts

Closing and reopening the player per shot incurs ~110–150 ms of Sysnd property teardown/setup silence, and the earlier synchronous DMA stop+start retrigger failed with `0x1003` on real silicon while `0xf48a1c34` (command busy) / `0xf48a1c1c` (running) were still settling, causing ~2:1 dropped shots in Hi+ electronic and mechanical bursts.

The current mainline fix upgrades this to a **hardware-safe two-phase async in-lease DMA retrigger + 450.79 ms AP silent tail + `6.17–6.21` burst cadence / boot latency / AutoReview safety hardening**:
- **CP**: hooks the native audio poll entry `0xa55a48` via a 24-byte `bad_sound`-gated trampoline `audio_poll_gate` (`0xba52e8`) into `sound_audio_poll_hook` (`0x01045b00`). On each same-kind burst shot it issues `0xbf` without releasing the Sysnd lease, waits for `0xf48a1c34 == 0 && 0xf48a1c1c == 0` using a bounded Layer-1 MMIO spin (`RW_IMMED_SPIN_MAX = 8192`) plus a Layer-2 5 ms `sound_handoff_tick()` step (eliminating 20 ms audio-poll grid quantization jitter), then restarts DMA in-lease via `0xa55d73`; a second shot arriving during cold-start property setup (`B(0xf57bac) == 1`) is deferred (`RW_DEFERRED`) instead of dropped. **`6.17` fix**: tightens `busy()` from `p[0] != 0` to `p[0] > 1u`, adds a 100-tick stuck-busy queue watchdog, and upgrades `drain()` to strong CAS. **`6.21` fix**: tightens `.resgate` upper bound to `0x00ba58e4` (36 B exact) so the adjacent 28-byte `aspect_prereview_resident` stub at `0x00ba58e4..0x00ba5900` is never zeroed (fixing the Electronic Shutter + Auto Review continuous burst hang).
- **AP**: `pad_shutter` (`0x9048e00`) pads shutter-slot clips up to ~400 ms to `450.79 ms` (`11168 B`), keeping 3–10 fps bursts and longer custom WAV clips inside the active lease (re-import your shutter WAV after updating to apply the 450 ms tail); **`6.20/6.21` fixes**: add `0x08fb0c00` / `0x08fb0710` / `0x08fb4e28` hooks, shorten `0x08fb25ac` retire wait (520 ms → 52 ms), and eagerly invoke `csnd_event_startup` on cold-boot CP ready to cut boot/STR first-shot sound delay and fix STR reclaim.

See [async burst shutter source and layout](../../native/custom-sounds/burst/async/README.md) (the legacy 2026-11-21 synchronous `--burst` recipe remains archived at [burst/README.md](../../native/custom-sounds/burst/README.md)).

## Root-Folder Scanning & Hardware Exposure-Synced Burst Audio

- **Dual-path scanning**: Alongside `PRIVATE/M4ROOT/GENERAL/SOUNDS/` (and CFexpress `M4ROOT/GENERAL/SOUNDS/`), `ap_media_dual_paths.c` scans a root **`SOUND/`** folder with case-insensitive deduplication (`SOUND/` takes precedence) on both SD and CFexpress Type A cards, with deferred post-CamReady cold-boot initialization for reliable startup.
- **Hardware exposure-start cadence sync & concurrent `.bss` safety**: During steady-state electronic-shutter bursts, [`cp_shutter_burst_handoff.c`](../../native/custom-sounds/burst/async/cp_shutter_burst_handoff.c) drives 5 ms Sysnd in-lease rewinds directly from CP's hardware exposure timestamp `W(0x0143ac88)` while suppressing late duplicate AP packets, delivering rock-steady cadence even during [Method 22 (20/30 fps High-Speed Burst)](../22-high-speed-burst-20-30fps/README.en.md). The CP handoff queue uses `CAP = 16` (`696 B` `.bss` ending at `0x01564d3c`, leaving a `612 B` guard margin below `buffer_audit` at `0x01564fa0` enforced in [`cp_shutter_burst_handoff.ld`](../../native/custom-sounds/burst/async/cp_shutter_burst_handoff.ld)) and resets `queue.busy_ticks` when empty so concurrent Custom Shutter + Custom AF sounds operate cleanly without memory overlap.
- **Idle-friendly 100 ms policy cadence**: AP custom-sound policy rescanning (`idle_tick`, `R_INIT`, and `csnd_event_pump`) aligns cleanly to the `100 ms` (`10 Hz`) `FUTEX_WAIT_PRIVATE` idle cadence with zero extra standby wakeups (see [Method 24: Standby Power Optimization](../24-standby-power-optimization/README.en.md)).

## Source and firmware integration

The [implementation map](IMPLEMENTATION.md) identifies shutter policy, directory construction, menu resource IDs, persistence, AP/CP ownership and volume changes. The [native build guide](../../native/custom-sounds/README.md) covers all six modules, address-preserving post-link edits and generation of current-policy sources.

A complete firmware build integrates AP, MPR, all language resources and CP together, recalculates container/partition checksums and signatures, and synchronizes the independent CP NOR through the supported SD update path. The component `cpapp-b.bin` is not a whole partition image. Different layouts require renewed address, calling-contract, memory-ownership and runtime checks.

SD JSON/multi-slot LUTs share AP registration, GUI lifecycle, language banks and CP boot/dispatch with sound. Follow the [LUT integration rules](../08-custom-lut/INTEGRATION.md); preserve already-composed features when modifying components.
