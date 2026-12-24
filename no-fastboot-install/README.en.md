# Install firmware without Fastboot

[中文](README.md) · [Patch locations](IMPLEMENTATION.md) · [M4 Camera Tool guide (1.04)](TOOL-1.0.0.md) · [Source and build](software/README.md)

> [!IMPORTANT]
> **Before a first installation, confirm that the camera is a Sony ILCE-7M4 (A7 IV / A7M4) running official Sony firmware V6.02.** If it already runs an older custom build, see [Upgrading from an older custom build](#upgrading-from-an-older-custom-build).
>
> **Newly made cameras, and cameras with a replaced mainboard, may not support installation without Fastboot.** If the tool reports `Camera returned 0x10000004`, see [USB-029 (Chinese)](agent/troubleshooting/connection.md#usb-029); changing cables or computers is unlikely to help.
>
> **Successful flashing has been reported on mainland China, Hong Kong, Japan and Canada-market A7M4 cameras. Compatibility is not guaranteed for regional variants other than mainland China.**

A normal USB data cable prepares the Sony ILCE-7M4 updater; the camera then installs `BODYDATA.DAT` from its SD card. This route needs no Multi-port flashing cable, boot bridge or Fastboot session. The camera must boot normally and support USB mass-storage mode. It is not a recovery route for an unbootable camera.

Download the firmware package for your camera and **M4 Camera Tool** from the project's [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases).

The tool updates the `p1` updater partition (`/dev/cnflasha1`) and the reported version file `/setting/updater/dat4`. Preserve your own backups, use an original battery, meet the updater's charge requirement and maintain stable power. Automatic `p1`/`dat4` backups are not a complete eMMC, calibration or CP NOR backup.

## 1. Android (Recommended · No PC / No Drivers)

Uses the open-source **[A7IV USB Toolbox (`v0.2-release`)](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)** by [@xcsilent](https://github.com/xcsilent) (source: [`tools/a7iv_android_tool`](https://github.com/xcsilent/a7iv-video-extensions/tree/main/tools/a7iv_android_tool)). Connects directly over USB-C OTG with no PC, no Android root, and no Windows USB driver setup:

1. Copy a compatible `BODYDATA.DAT` to the **root of the card in slot 1**.
2. Install `A7IV-USB-Tool-v0.2-release.apk` on your Android phone, set the camera to **USB Mass Storage (MSC)**, and connect via USB-C OTG.
3. Back up `cnflasha1` and `nflasha2` to the camera's secondary SD card (`A7IV_BACKUP/` with automatic `.sha256`) or to the phone first, then apply the updater verifier patch. Per the [v0.1.6 release notes](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.6), when installing from official `6.02` also set the version number to `6.00` first.
4. Disconnect USB when prompted and install through **Version / Software Update** on the camera.

## 2. Windows desktop application (M4 Camera Tool 1.04)

**What's new in 1.04**:
- **Persistent Service Mode + 4 decoupled modules**: **Enter Service Mode**, **Backup (USB streaming)**, **Flash (Step 1: Version → Step 2: Bypass)**, and **Restore USB**. Both **Enter Service Mode** and **Restore USB** stay independently available in the top bar (unless Windows reports a driver reboot requirement). Once Service Mode is active, all backup and flash steps reuse the live session with zero repeated driver switching.
- **No 10-minute RAM menu countdown**: Atomically sets `/setting/updater/dat4` to `6.00` alongside the 4-site `p1` updater bypass. Reboot the camera once and install from the native menu whenever ready.
- **Zero runtime compiler + native SetupAPI driver engine**: Ships an 18 KB precompiled persistent AArch64 RPC worker (`libJit_template.so`) and drops the ~200 MiB `tools/zig` runtime compiler (total package shrinks from ~255 MiB to ~60 MiB). Uses native Windows SetupAPI + on-demand UAC `pnputil` (no Task Scheduler, no `ProgramData` lockouts) and supports **multiple A7M4 bodies sequentially on one PC** with per-body backup folders (`backups/body_<8hex>/`).

### Step 1: Put the firmware on the card

Download `BODYDATA.DAT` from the Release and copy it directly to the **root of the card in slot 1**, outside any subfolder. Extract the tool separately to a short path such as `D:\M4`; it never reads, hashes or copies `BODYDATA.DAT` from your SD card.

### Step 2: Enter Service Mode

1. Insert a well-charged original battery (≥ 50%), turn on the camera, set `MENU → Setup → USB → USB Connection Mode` to **Mass Storage (MSC)**, and connect directly via USB (**one M4 connected at a time**).
2. Open `M4相机工具.exe` and click **进入服务模式 (Enter Service Mode)** in the top bar.
3. Approve the Windows UAC prompt once when WinUSB needs to be staged/bound (if WinUSB is already active, it is reused with zero UAC prompts).
4. Once the top status bar shows **已进入服务模式**, the persistent worker stays online for all subsequent operations.

### Step 3: (Optional) USB streaming backup

Switch to the **备份 (Backup)** tab to stream key partitions (`cnflasha1` + `nflasha2` + `nflasha8`) or any selected partition over USB at 256 KiB chunks (`< 1 MiB` camera tmpfs) with full-partition SHA-256 cross-check and automatic `.sha256` sidecars under `backups/body_<8hex>/`.

### Step 4: Flash (2 steps)

Switch to the **刷写 (Flash)** tab:

1. **Step 1 — Set version (`dat4`)**: Keep the default target **`6.00`** (lower than `6.01+` custom packages and official `6.02`) and click **第一步：修改版本号**. Your original `dat4` is automatically backed up to `backups/body_<8hex>/dat4_*.orig` before atomic update and readback verification.
2. **Step 2 — Updater bypass (`p1`)**: Click **第二步：写入免签补丁**. The tool streams and saves a full 25,100,288 B backup of `/dev/cnflasha1` as `p1_orig_*.bin` (`p1_patched_*.bin` if p1 already carried a bypass, `p1_unrecognized_*.bin` if the tool does not know it), verifies compatibility (zero writes if incompatible), applies the 4-site signature/version bypass, and runs an independent full readback check in the same session. (A safe local-backup restore control is available on the same tab. It preselects the newest `p1_orig_*.bin` in the folder of the connected camera; if there is none, choose by folder and date.)

### Step 5: Restore USB and install on the camera

1. Click **恢复 USB (Restore USB)** in the top bar and approve UAC if prompted. The tool cleanly exits the camera worker and Service Mode (`PID 0336 → PID 0DA5`), backs up and removes M4-only WinUSB OEM packages, and restores standard `USBSTOR` (with an automatic 8-second USB port-cycle nudge to avoid long Windows `pnputil` waits).
2. **Unplug the USB cable**.
3. **Power off and power on the camera once** so the displayed version refreshes to **`6.00`**.
4. Open **Setup → Setup Option → Version → Software Update** on the camera, verify the target version (e.g., `6.00 → custom 6.01`), select **Execute**, and wait for the update and automatic reboot to finish.

![Figure: Camera update confirmation example](images/camera-update.png)

## 3. macOS (Apple Silicon native port)

Uses the community-maintained **[Sumu559/sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)** by [@Sumu559](https://github.com/Sumu559), verified end-to-end on A7M4 hardware (**Apple Silicon arm64 Macs only**; Intel Macs are not supported):

1. Copy a compatible `BODYDATA.DAT` to the **root of the card in slot 1**, then download and extract the latest package from [Releases](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest).
2. Double-click **`install.command`** once to install dependencies and verify integrity (internet required, ~1–3 minutes; if Gatekeeper blocks launch, right-click → Open or run `xattr -cr <extracted-folder>`).
3. Connect the camera in **USB Mass Storage (MSC)** mode. Running **`诊断连接.command`** first for read-only diagnostics is recommended, then double-click **`启动.command`** (enter your macOS password in Terminal for `sudo` so `libusb` can claim the USB interface) and follow the GUI to back up, patch, and update on the camera.

## 4. AI Agent mode (Windows guided automation · 1.04)

**We recommend DeepSeek V4.1 Flash or a model with comparable or stronger reasoning, coding and tool-use capabilities. The Agent also needs internet access, local file access and command execution.** [DeepSeek V4.1 Flash](https://api-docs.deepseek.com/news/news261017/)

Copy the prompt from the [main README](../README.en.md#4-ai-agent-mode-windows-guided-automation--104) into a local AI Agent to download the tool package, guide you step by step through the 1.04 single-session flow (`dat4 -> 6.00` + `p1` 4-site bypass), or run standalone USB recovery. See **[Agent entry (Chinese)](agent/README.md)** · [Standalone USB recovery (Chinese)](agent/USB_RECOVERY.zh-CN.md) · [Agent source](software/README.en.md).

## Upgrading from an older custom build

Follow the notes of **the release you are about to install**. Check first whether they allow a direct upgrade:

- **v0.1.6**: the [release notes](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.6) say that a camera already running an older custom build (menu shows `6.01`) needs its version number set to `6.00` and can then upgrade directly; they do not ask you to return to official 6.02 first. The notes give this under the Android tool and do not say whether the same direct upgrade applies on Windows or macOS.
- **v0.1.4, v0.1.5, or any release or tool for which a direct upgrade is not mentioned**: return to official 6.02 first (next section), then follow the first-installation steps.

Custom builds usually keep showing `6.01` in the camera menu, so **the version number does not tell you whether the new build is installed**. Look for the menus or features added in that release.

## Return to official firmware

When the installed custom updater retains valid update handling, obtain a suitable unmodified official package with a higher version number (e.g., official `6.02` after setting `dat4` to `6.00`) and install via Sony's normal SD card update menu—no extra patching required. A return to official `6.02` has been verified on the tested camera; see [VALIDATION.md](VALIDATION.md).

## Mechanism and limits

The USB service path (`PID 0DA5 → PID 0336`) loads an 18 KB precompiled persistent AArch64 RPC worker, streams and backs up `/dev/cnflasha1`, atomically updates `/setting/updater/dat4` to `6.00`, patches 4 sites in the receiving `p1` updater with same-session independent full readback, and restores normal `USBSTOR`. The user reboots the camera once and runs the native SD update menu.

Signature verification returns success status **0**, while the version predicate returns Boolean **1**; two local rejection results in `chkFirmInfo_before` are forced to `0`. Exact bytes and constraints are in [IMPLEMENTATION.md](IMPLEMENTATION.md) and [patches.json](patches.json). Retaining original signature bytes does not make a modified DAT pass official RSA verification; acceptance relies on the receiving updater patch.

Download portable builds from [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases), or review and build from [no-fastboot-install/software](software/README.en.md).

## Acknowledgements

- Installation approach references [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools).
- Precompiled persistent RPC worker, 256 KiB streaming reads, `/setting/updater/dat4` version bypass, and Android OTG toolbox reference and credit [@xcsilent](https://github.com/xcsilent) ([a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions), GPLv3).
- Native Windows SetupAPI enumeration, WinUSB driver reuse, and service-mode cooldown concepts draw architectural inspiration from [QAQLeonard/a7c2-tools](https://github.com/QAQLeonard/a7c2-tools) (implemented independently).
- Thanks to [@Sumu559](https://github.com/Sumu559) for the native Apple Silicon macOS port [sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac).
