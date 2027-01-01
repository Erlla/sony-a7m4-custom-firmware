# M4 Camera Tool 1.04 — Apple Silicon macOS Port (`a7m4-mac`)

Native Apple Silicon (`arm64`) macOS host tool matching the Windows `M4 Camera Tool 1.04` workflow, desktop UI, and safety invariants for Sony **ILCE-7M4 (A7 IV)** (`01030081`).

Reuses the repository's single-source-of-truth camera worker ([libJit_template.so](../software/app/rpc_worker/libJit_template.so)) and updater profile ([profile.json](../software/app/profiles/profile.json)) directly—zero duplicated camera binaries.

## Key Features & Stabilizations

- **Intuitive guided desktop UI (bilingual `EN` / `中文`):** Calm sage-green & white palette matching Windows 1.04, organized into two tabs:
  - **Guided Setup (Start Here):** Linear 4-step workflow (`1. Connect` → `2. Safety Backup` → `3. Prepare Updater (Step A + Step B)` → `4. Finish & Restore USB`) with live status badges and an inline mode-unlock helper whenever Read-Only mode protects Step 3.
  - **Tools & Recovery:** Detailed `BODYDATA.DAT` verifier, custom version presets (`6.00 / 6.01 / 6.02 / 0.00`), saved `dat4`/`p1` backup restore dropdowns, read-only `Check p1 Status`, custom partition backup selector, and 60s USB Stability Test.
  - Collapsible Activity Log that stays tucked away until opened (and auto-opens on error).
- **macOS 15.3+ USB reliability:**
  - Structured `ioreg -a` plist enumeration (`body_<serial_sha256[:8]>` independent of USB-C port).
  - Bounded `diskutil unmountDisk` retries + live kernel-driver detach + explicit `claim_interface(0)` + proper `usb.util.dispose_resources`.
  - On-demand elevation via `launchctl asuser <console_uid>` + `AF_UNIX` socket IPC (no blocking FIFOs, no orphaned root helpers, automatic owner `chown` back to the desktop user).
  - 5-second read-only idle `OP_PING` keepalive (prevents macOS USB-C / Service Mode idle drops) + `caffeinate` sleep guard + 60-second read-only USB Stability Test.
- **Safety & Verification:**
  - **Read-Only** (default) and **Dry-Run** modes physically block mutating RPC opcodes (`OP_WRITE_DAT4`, `OP_P1_COMMIT`, `OP_DUMP_TO_SD`).
  - Persistent `OUTCOME_UNKNOWN` safety latch across restarts if USB disconnects after a write commit is submitted.
  - Built-in read-only **BODYDATA.DAT verifier** (streaming SHA-256, Sony UFU `UDID` ILCE-7M4 model check, Sony UFU `DEND` CRC-32 check, and SD card `._BODYDATA.DAT` AppleDouble detection).
  - Pre-commit camera `/tmp_wbshd` free-space check, `p1` unmounted check, Mac free-disk check, and cross-process `tool.lock`.
- **Self-contained `.app` bundler (`build_app.py`):** Packages Apple Silicon Python + Tk, signs embedded Python with `com.apple.security.device.usb`, and signs the outer `.app` without `--deep`.

## Prerequisites (Apple Silicon macOS)

```bash
brew install squashfs-tools-ng
python3 -m venv .venv
.venv/bin/pip install -e .
```

## Quick Start

```bash
# 1. Read-only environment, pinned asset, and passive USB check (0 camera commands)
.venv/bin/a7m4-mac doctor

# 2. Verify BODYDATA.DAT (SHA-256, ILCE-7M4 UDID, Sony UFU DEND CRC-32)
.venv/bin/a7m4-mac verify-dat /path/to/BODYDATA.DAT

# 3. Launch the desktop GUI (starts in Read-Only mode by default)
.venv/bin/a7m4-mac gui

# 4. Run the offline mocked test suite (zero camera I/O)
.venv/bin/python -W error -m unittest discover -s tests -v

# 5. Build a signed standalone Apple Silicon .app bundle into dist/
.venv/bin/python build_app.py
```

## Verification Notes

- **Offline automated tests (54 tests total; 52 run without building `.app`, 0 camera I/O):** Covers IOKit plist parsing, BCD encoding, USB capture & libusb error translation, AF_UNIX IPC crash/EOF cleanup, real FAT16 + SquashFS `sqfs2tar`/`tar2sqfs` roundtrip, Read-Only/Dry-Run write blocks, mid-backup unplug partial cleanup, mid-commit `OUTCOME_UNKNOWN` persistence, `0x10000004` handling, idle keepalive, GUI bridge recovery, and live Tk 9.0 layout/badge/EN-ZH verification.
- **Cross-verification against Windows 1.04:** Tested locally by passing a Mac-generated `p1` candidate through `no-fastboot-install/software/app/receiver_stock/receiver.py:verify_patch_semantics` (550/550 windows matched).
- **Hardware testing (US ILCE-7M4, Apple Silicon macOS):** Verified `0DA5 -> 0336` Service Mode entry, verified USB streaming backups (`cnflasha1`, `cnflasha2`, `cnflasha8` matching camera whole-partition SHA-256), 60s USB stability soak test + 5-minute continuous idle keepalive with zero drops, full Dry-Run `dat4` + `p1` plan (0 bytes written), `0336 -> 0DA5` USB restore, and end-to-end live `dat4` (`6.02 -> 6.00`) + `p1` 4-site bypass commit + full 25.1 MiB readback verification followed by official SD-card firmware update to `v0.1.6`.

## License & Third-Party Notices

- Original code in `no-fastboot-install/macos-tool/` is contributed under **GNU GPLv3 (`GPL-3.0-only`)** matching the repository [LICENSE](../../LICENSE).
- `assets/sony_pmca/pmca/usb/constants.py` and `assets/sony_pmca/pmca/usb/crypto.py` are retained from [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) under the **MIT License**.
- `sqfs2tar` / `tar2sqfs` are provided externally at runtime/build time via `squashfs-tools-ng` (`GPL-3.0-or-later` / `LGPL-3.0-or-later`; see [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md)) and are not committed as prebuilt binaries in Git.
