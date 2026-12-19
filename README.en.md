# Sony A7 IV custom firmware and tools

> [!WARNING]
> **Read before use · Disclaimer and license**
>
> This independent community research project provides firmware modification methods, tools and documentation free of charge for learning and technical exchange. Sony has no affiliation with, authorization of or endorsement of this project.
>
> **GPLv3 open-source license.** Original project material released from this license change uses [GNU GPLv3 (GPL-3.0-only)](LICENSE), permitting use, modification, sharing and commercial activities, including commercial photography, software sales and paid services. Distribution of covered programs or modified versions must preserve license and copyright notices and meet the GPLv3 requirements for providing Corresponding Source. Historical MIT material and third-party components follow their respective licenses.
>
> The author provides this project free of charge, offers no paid flashing service and has authorized no one to offer paid services in the author's name. Impersonating Sony, the author or an authorized provider, including claims of warranty coverage under those identities, is prohibited. Third parties are responsible for their own paid activities.
>
> **Development baseline and compatibility**
>
> **This firmware was developed using a mainland-China-market A7M4 camera and an original Sony FE 50mm F1.4 GM lens. Third-party lenses may encounter unknown compatibility issues.**
>
> Writing or modifying firmware can permanently brick the camera, prevent booting, cause boot loops or malfunctions, and destroy photographs, calibration or settings. Official updates, warranty coverage and repairs may also be affected. Incorrect wiring can damage the camera and computer. Successful writes and matching readbacks still require actual boot and functional validation. Recovery functions can also fail to restore the camera.
>
> **Back up your own camera and important data before any write. Use an original Sony battery for firmware updates.** Maintain stable power and connections throughout writes, and avoid unplugging, powering off or removing the card. Follow explicit tool prompts for USB reconnection. Restore your camera using its own backup.
>
> **We strongly recommend having working Fastboot tools, a Multi-port flashing cable and an RP2040-Zero boot bridge ready before updating firmware**, so maintenance and recovery are available if something goes wrong.
>
> **Recommended installation path**: **Android (no PC, no drivers)** is the recommended starting option. If you use Windows and run into driver, installation, or USB connection issues, **AI Agent mode** can help investigate and resolve them using the project documentation, error messages, and runtime logs.
>
> **Operate only equipment you lawfully own or have explicit permission to modify.** Understand the procedure and complete backups first. You bear the risks of device damage and repair costs. Stop if you cannot accept those risks.

> [!TIP]
> **Filter and sound downloads**
>
> - **[α7 IV filter library (M4 Color Lab)](https://erlla.github.io/sony-a7m4-custom-firmware/)** & **[R5 / M4 filter library (#m4)](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#m4)** · Download camera JSON looks for A7M4 (and Lightroom XMP profiles) and check color-error metrics and update dates.
> - **[α7 IV sound library](https://erlla.github.io/sony-a7m4-custom-firmware/sounds.html)** · Preview and download WAV files for custom shutter and focus sounds.

English · [中文](README.md)

**The installation baseline is a Sony ILCE-7M4 (A7 IV / A7M4) running official Sony firmware V6.02 before installation.**

**Successful flashing has been reported on mainland China, Hong Kong, Japan and Canada-market A7M4 cameras. Compatibility is not guaranteed for regional variants other than mainland China.**

Provides installation without Fastboot, Fastboot maintenance tools and source for firmware modifications. Supported input hashes are documented in each method guide.

## 1. Install firmware without Fastboot

Use a normal USB data cable from a phone or computer to prepare the updater, then install `BODYDATA.DAT` from the camera's SD card—no Multi-port flashing cable, boot bridge, or Fastboot session required. The camera must boot normally and be set to `MENU → Setup → USB → USB Connection Mode → Mass Storage (MSC)`. Four methods are available, ordered from simplest to most automated:

### 1. Android (Recommended · No PC / No Drivers)

Uses the open-source **[A7IV USB Toolbox (`v0.1-release`)](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.1-release)** built by [@xcsilent](https://github.com/xcsilent). Connect the camera directly to an Android phone with a **USB-C OTG cable**—**no PC, no Android root access, and no Windows USB driver setup required**.

- **Highlights**: High-speed partition backup of `cnflasha1` / `nflasha2` straight to the camera's secondary SD card (`A7IV_BACKUP/` with automatic `.sha256`) or streamed to the phone; updater verifier & RSA-2048 public-key patching (`/dev/cnflasha1`, protected original backup, optional signature-bypass + cross-version 4-point patch, one-click restore); and report-version editing (`/setting/updater/dat4` with automatic `dat4.orig` backup).
- **Quick steps**:
  1. Download a compatible `BODYDATA.DAT` from [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases) and place it in the **root of the card in slot 1**.
  2. Install **[A7IV-USB-Tool-v0.1-release.apk](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.1-release)** on your Android phone, switch the camera to **USB Mass Storage (MSC)**, and connect via USB-C OTG.
  3. Back up `cnflasha1` and `nflasha2` first, then apply the updater patch (and adjust the report version or enable cross-version patching as needed).
  4. Disconnect USB when prompted and run **Version / Software Update** on the camera.

**[APK release & notes](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.1-release)** · [Android tool source](https://github.com/xcsilent/a7iv-video-extensions/tree/main/tools/a7iv_android_tool)

### 2. Windows desktop application (M4 Camera Tool 1.03)

For Windows 10 / 11 (x64) using the project's portable **M4 Camera Tool** GUI with full p1 backup, patching, and independent readback:

1. Place a compatible `BODYDATA.DAT` in the **root of the card in slot 1**.
2. Set the camera to USB Mass Storage (MSC), connect it to your PC with a normal USB cable, run `M4相机工具.exe` as administrator, and click **写入补丁 (Write patch)** (first run installs drivers and may take a few minutes).
3. Wait until the tool explicitly says you can unplug USB and start updating, disconnect USB, and install through the camera's **Version / Software Update** menu. Afterwards, use **恢复普通 USB (Restore normal USB)** if needed.

**[Installation guide](no-fastboot-install/README.en.md)** · [Software guide](no-fastboot-install/TOOL-1.0.0.md) · [Source and build](no-fastboot-install/software/README.en.md) · [Principle and patch locations](no-fastboot-install/IMPLEMENTATION.md)

### 3. macOS (Apple Silicon native port)

Uses the community-maintained **[sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)** ported by [@Sumu559](https://github.com/Sumu559), verified end-to-end on A7M4 hardware. **Requires an Apple Silicon Mac (M1/M2/M3+ arm64)**; Intel Macs are not supported.

- **Highlights**: Preserves this project's reviewed USB authentication, full p1 backup, patch-write, independent readback, and menu-preparation protocol unchanged, while using `libusb` natively on macOS without Windows driver replacement.
- **Quick steps**:
  1. Place a compatible `BODYDATA.DAT` in the **root of the card in slot 1**, then download and extract the latest archive from **[sony-a7m4-tool-mac Releases](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest)**.
  2. Double-click **`install.command`** once to set up the local environment (internet required, ~1–3 minutes; if Gatekeeper blocks launch, right-click → Open or run `xattr -cr <extracted-folder>`).
  3. Connect the camera in USB Mass Storage (MSC) mode and double-click **`启动.command`** (enter your macOS password in Terminal for `sudo` so `libusb` can detach the kernel mass-storage driver; running `诊断连接.command` first is recommended), then follow the GUI prompts to patch and update on the camera.

**[macOS tool repository & guide](https://github.com/Sumu559/sony-a7m4-tool-mac)** · [Latest release](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest)

### 4. AI Agent mode (Windows guided automation · 1.03)

Recommended when you want step-by-step guided installation on Windows or automated troubleshooting of USB/driver logs.

**We recommend DeepSeek V4.1 Flash or a model with comparable or stronger reasoning, coding and tool-use capabilities. The Agent also needs internet access, local file access and command execution.** [DeepSeek V4.1 Flash](https://api-docs.deepseek.com/news/news261017/)

Copy the entire prompt below into a local AI Agent with those capabilities. It will download the official tool package and guide you through the steps. It also supports restoring normal USB connectivity on its own.

```text
First, remind me that DeepSeek V4.1 Flash or a model with comparable or stronger capabilities is recommended, and that the Agent needs internet access, local file access and command execution.

Read and follow the project's latest Agent operating instructions in full. The instructions are written in Chinese. Communicate with me in English throughout this task.
https://github.com/Erlla/sony-a7m4-custom-firmware/blob/main/no-fastboot-install/agent/PROMPT.zh-CN.md

Help me operate my Sony A7M4. If I have not stated my goal, first ask whether I want to install firmware or only restore normal USB connectivity, then follow the appropriate workflow.

For firmware installation, first ask whether I want to download the latest compatible custom firmware (BODYDATA.DAT). Wait for my selection before downloading. After downloading, tell me where the firmware file is and how to place it on the memory card. LUT and sound packs are no longer bundled in Releases—provide the self-download links (LUTs: https://hearts-ace.github.io/sony-a7r5-custom-firmware/#m4 and https://erlla.github.io/sony-a7m4-custom-firmware/ ; Sounds: https://erlla.github.io/sony-a7m4-custom-firmware/sounds.html ) and their SD card folders. After installation, explain how to use the features available in the firmware version actually installed.

During installation preparation, ask me to open the camera's MENU → Setup → USB → USB Connection Mode, select Mass Storage (MSC), and then connect the camera to the computer. Wait for me to confirm that the setting and connection are ready.

Use concise English to explain progress and what I need to do. Wait for my explicit approval before writing the patch. When system authorization, USB reconnection or a restart is needed, explain the exact action and wait for my reply.

If a problem occurs, actively investigate using this session's logs, the source matching the tool build and previous issues. Fix verifiable host-side problems and check the result. After confirming that the old task has ended and device operations have not started, preserve its records, archive stale state and create a new attempt as appropriate. If patching is already complete, continue with the remaining steps. Record the basis and result of each attempt, and keep working until completion or a specific blocker is identified. For USB-only recovery, use the independent recovery workflow.
```

**[Agent getting started (Chinese)](no-fastboot-install/agent/README.md)** · [Full operating instructions (Chinese)](no-fastboot-install/agent/PROMPT.zh-CN.md) · [Official runtime package](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-Agent-ToolKit-V1.03) · [Agent source](no-fastboot-install/software/README.en.md)

---

Download firmware packages (`BODYDATA.DAT`), the Windows M4 Camera Tool, and the Fastboot toolkit from [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases). None of the host tools validate the firmware package on your SD card—always verify file hashes and prerequisites before updating.

## 2. Modification methods

The Fastboot route requires a **Multi-port flashing cable and an RP2040-Zero boot bridge**; a normal USB cable is insufficient. Complete [wiring](docs/wiring.en.md), [setup](docs/setup.en.md) and your camera's backup before using a method below. Feature source and installation routes are documented separately; consult each method's integration notes when combining features.

| Method | Function | Guide |
|---|---|---|
| SD update recovery | Trigger the camera's SD recovery updater from Fastboot while preserving same-body settings. | [Instructions](methods/00-sd-recovery/README.en.md) |
| Custom update signing | Replace the update key and modify key verification for self-signed packages, plus a standalone `BODYDATA.DAT` embedded-updater patch and 12-point deep-verify tool. | [Instructions](methods/01-custom-signing/README.en.md) |
| Firmware version display | Set the firmware version reported by the camera. | [Instructions](methods/02-firmware-version/README.en.md) |
| FL2 / FL3 port | Port FX2 FL2/FL3 Creative Looks and colour configuration, and embed two alternative parameter sets in RAW files for direct selection in Edit. | [Instructions](methods/03-fl2-fl3/README.en.md) |
| Third-party batteries | Show battery percentage and suppress the caution while retaining charging and temperature protection. Updates still require a Sony battery. | [Instructions](methods/04-third-party-battery/README.en.md) |
| Lens AF capability filtering | Retain lens-reported capabilities and speed profiles; no focus-speed improvement is promised. | [Instructions](methods/05-third-party-lens-af/README.en.md) |
| Custom sounds | Import WAVs from SD for mechanical/electronic shutters; focus and shutter sounds preempt each other with separate clips/volumes, custom buttons and Fn-menu (Shutter/Silent) support, plus `6.17` focus-reservation deadlock fix and hardware-safe async burst retrigger. May take a few seconds to activate after power-on. | [Instructions](methods/06-custom-sounds/README.en.md) |
| Custom aspect ratios | Add 17:6, 65:24, 5:4, 7:6, 21:9 and 2.35:1 with matching menu icons and JPEG / HEIF cropping; preserve RAW area and photo proportions in normal automatic review. | [Instructions](methods/07-custom-aspect-ratios/README.en.md) |
| Custom LUTs (Custom Creative Look) | Import converted JSON LUTs individually from SD; 16 replaceable slots placed directly after Creative Look with touch selection, 8 adjustments + strength, 34-language renaming, Fn-menu integration, auto gray-out & Sony inhibit-reason popup under PP/Log (`MR → PP` oversaturation fixed), and ~1 s first load. | [Instructions](methods/08-custom-lut/README.en.md) |
| Shell / SSH | Activation and integration of network Telnet, USB shell, SSH / SFTP (including the 8-file bounded RAM-log upgrade) and Multi UART root terminals. | [Instructions](methods/09-shell-access/README.en.md) |
| White-balance tuning | Set Ambience to −1, retain Standard at 0, and set White priority to 97 using the existing AWB settings. | [Instructions](methods/10-awb-priority/README.en.md) |
| OpenGate (3:2 full-sensor video) | Native Movie File Format entries for 4K (3840×2560, 24/25p), 5.7K (5760×3840, 24/25p), and **3.5K (3456×2304, 24–60p H.264/H.265 full bitrates)** 3:2 OpenGate; four-core pure firmware-branch, unified DDX, `DmmCfg` Pool `0xaa` 8-buffer 5.7K+S-Log3 fix, PAL `MR3 <-> AUTO` CP HD-park fix, Photo Direct Rec stop color fix, cold-boot 3:2 stretch & post-sleep fixes, independent S4K FPS slots, `MR1/2/3`, and 5.7K playback guard. | [Instructions](methods/11-open-gate/README.en.md) |
| Uncropped Full-Frame 4K 60P / 50P | Unified STBY/REC full-frame `0x5002` (3504×2336) and dual-core `SRC1` scaling adding `XAVC S` (5 H.264 profiles incl. `140M/50M`) and `XAVC HS` (5 H.265 profiles) 4K 60P/50P with proportional `3824×2152` zero-shift preview, native CP `SRC2` 720p/1080p proxy, `< 1/25s` slow-shutter CP guard & DMM fix, DDX, and retired-slot reclamation. | [Instructions](methods/12-uncropped-4k60-ff/README.en.md) |
| Suppress common modal popups | In-place `appFw.so` patches skipping the "Running on NTSC / PAL." boot dialogs (2 sites) and the XAVC HS 4:2:2 10bit playback environment caution `0x45c` (**31 sites**, incl. all Recording Setting option rows), selectable individually or together. | [Instructions](methods/13-suppress-ntsc-pal-popup/README.en.md) |
| Bypass movie card speed checks | Single 4-byte `libmpr.so` patch (`RateCheck::GetMediaTransferRateInh`) bypassing SD/CFexpress speed-class limits across all stock, custom, and S&Q movie formats while preserving empty-slot, write-protect, full, and unformatted safety checks. | [Instructions](methods/14-bypass-media-speed-check/README.en.md) |
| 3.5K oversampled full-frame 1080P | Reuses true full-frame `0x5002` (3504×1972 → 1920×1080, with unified DDX bad-pixel correction) oversampling to add `XAVC S 3.5K HD` (H.264) and `XAVC HS 3.5K HD` (H.265 10-bit 4:2:2 `comb=8`) at 24–60P with Photo-mode pre-selection, proxy recording, native playback, and a custom `XAVC HS HD` album badge. | [Instructions](methods/15-oversampled-35k-1080p/README.en.md) |
| Native 17³ 3D-LUT (Log Shooting & User LUTs) | Enables native 17×17×17 hardware VFX MLUT (ported from `xcsilent/a7iv-video-extensions`): direct `17³/33³ .cube` import (16 persistent slots), Log Shooting (Flexible ISO / S-Log3 Base ISO 800) + `Display LUT` monitor split, `PPLUT1–4` baked output, Color/Tone menu reorg, `Select LUT` Fn/Custom Key binding, and `6.10` restore fixes. | [Instructions](methods/16-native-3d-lut/README.en.md) |
| 5.8K oversampled PAL 50p video | Enables sensor `0x0882` (`5760×3240`) SplitEE dual-EE pipeline (ported from `xcsilent/a7iv-video-extensions`) adding PAL 50p `XAVC HS 5.8K->4K` (H.265 4K) and `XAVC S-I 5.8K->HD` (All-Intra 1080p) with dedicated NTSC switch-to-PAL prompt, 1:1 SplitEE DDX, Photo pre-selection, proxy recording, and native playback. | [Instructions](methods/17-oversampled-58k-pal50p/README.en.md) |
| In-camera LCD color calibration | Hooks CP VPH P1 post-blend hardware color blocks (RGB gain + column-major 3×3 `MTX2` + 49-pt 3-ch Gamma) for LCD-only calibration with untouched factory EVF and zero NV writes; adds a 60 fps zero-flicker playback-photo workbench under Setup Menu (`MID 0x42c`, UI inspired by `nolan2628/ZVE10-Plugin`), event-driven boot/STR reapply, and SD colorimeter profile import. | [Instructions](methods/18-display-color-calibration/README.en.md) |
| External USB-C SSD recording | Enables 10 Gbps USB-C Host mode via `usb_ssd_daemon` and a symmetric dual-slot AIO/`O_DIRECT` media proxy (`libInfraMediaCommon.so` + `libInfraMediaDetect.so`) emulating Slot 1 (CFexpress VPG200) or Slot 2 (SDXC V90) for direct photo and movie recording; adds 4 pure-native inline rows under `Setup → USB` (toggle + global interlock, target slot, live SSD model name & link speed), single-port PC MSC fix, menu stay-open, and Warm Suspend/Resume hooks. | [Instructions](methods/19-usb-ssd-recording/README.en.md) |

### Documentation navigation

| Task | Links |
|---|---|
| Prepare hardware and the host | [Wiring](docs/wiring.en.md) · [Setup and external resources](docs/setup.en.md) |
| Back up, restore and maintain | [Advanced maintenance](advanced/) · [SD update recovery](methods/00-sd-recovery/README.en.md) |
| Combine features and migrate installs | [Custom LUT integration](methods/08-custom-lut/INTEGRATION.md) · [FL2 / FL3 SD migration](methods/03-fl2-fl3/sd-colour-preservation.md) |
| View interfaces and sample files | [LUT interface](methods/08-custom-lut/README.en.md#camera-photographs) · [Sound samples](examples/custom-sounds/README.en.md) · [Aspect ratios](methods/07-custom-aspect-ratios/README.en.md) |
| Train and evaluate custom looks | [AI Agent training method](docs/custom-lut-training/AGENT_TRAINING.en.md) · [Current 15-look error report](docs/custom-lut-training/README.en.md) |
| Read technical references | [Colour comparison](docs/fl23-colour-comparison-20261018/README.md) · [Validation notes](docs/validation.md) · [Reference register](REFERENCES.md) |
| Contribute | [Contribution guide](CONTRIBUTING.md) · [Third-party notices](THIRD_PARTY_NOTICES.md) |

### Fastboot tools

The **[Fastboot toolkit](fastboot/README.md)** includes the camera boot assets, RP2040 UF2, corresponding source material, and scripts for entering and exiting Fastboot, maintenance and SD recovery. Run `python tools/build_fastboot_release.py --output output/A7M4-Fastboot.zip` to generate a standalone archive for upload to Releases.

**The Windows x64 portable archive includes Python, its dependencies, Fastboot, SquashFS tools and a WinUSB installer. Extract it completely and run the BAT entries.** First-time driver installation on a new computer requires administrator approval. Load the Fastboot preset as described in the driver instructions. The portable builder is `tools/build_fastboot_portable.py`, and runtime binaries and tools are distributed in the Release ZIP. [Driver instructions (Chinese)](fastboot/README.md#便携版)

Includes complete backups, version inspection and editing, custom updater preparation, same-camera restoration and restoration of official verification. Requires **Windows 10 / 11 and Python 3.11+**.

After cloning, run `setup.bat` to install dependencies, then `advanced/进阶维护菜单.bat`. Prepare external tools and drivers using the [setup guide](docs/setup.en.md).

<details>
<summary>Command-line installation and launch</summary>

```powershell
py -3 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -e .
# Simulation only: no camera operations
.\.venv\Scripts\python.exe -m a7m4 --demo maintain
# Check local resources
.\.venv\Scripts\python.exe -m a7m4 doctor
# Hardware maintenance: enter Fastboot and complete a full backup first
.\.venv\Scripts\python.exe -m a7m4 maintain
```

Use `maintain --already-fastboot` if already connected in Fastboot. Backup and write-plan confirmation remain required.

</details>

<details>
<summary>Backup scope and recovery requirements</summary>

- Preserve all eMMC partitions, boot0 / boot1, the partition table and SHA-256 hashes, with an offline copy. Back up physical CP NOR separately for FL2 / FL3 work.
- Normal maintenance requires a complete backup of the eMMC partitions exposed by the payload from the current connection and full readback verification after writing. Separate CP NOR, other MCUs and some hardware state are excluded.
- Recovery's six-partition backup and the no-Fastboot tool's p1 backup are not complete eMMC / NOR backups. SD recovery requires an existing Fastboot connection and a supported updater layout.
- Backups cannot guarantee recovery from every failure. Fixed-offset patches apply only to their documented inputs, regardless of similar displayed version numbers.

</details>

## 3. LUT training methods

Fit colour LUTs from different sources or global grading recipes into A7M4 custom looks. Open the supplied Sony chart ARW in a grading application, apply the desired look, export a 16-bit sRGB TIFF with the original chart layout, and give it to an AI Agent to fit with the M4 model and produce camera-importable JSON. Iterations run on the computer. Fitting errors and final photographs establish the degree of reproduction.

**[Training source and assets](training/README.en.md)** · [Agent execution guide](docs/custom-lut-training/AGENT_TRAINING.en.md) · [M4 model](training/MODEL.en.md) · [Dense chart and targets](training/DATASETS.en.md)

Models/charts are separate training assets; users obtain Sony reference files independently. Model agreement, style error and physical acceptance remain separate. [Existing evaluations](docs/custom-lut-training/README.en.md) retain their original scope/date and are not new-user accuracy guarantees.

## Disclaimer and licensing

This community project is not affiliated with Sony. Most recipes derive from **official A7M4 6.02**, with **FX2 1.01** as the FL2 / FL3 colour-data donor. See each method for its supported inputs.

The maintainer explicitly authorized publication of their previously used RSA key pair. **The private key is public. Anyone can sign with it, so an updater using this public key cannot authenticate the publisher through signatures.** Review package contents yourself. For an independent signing identity, generate your own key pair and keep the private key offline. [Published RSA key pair](keys/published/README.md)

This repository publishes original host code, patch recipes, documentation, the specified public keys and [three user-authorized WAV samples](examples/custom-sounds/README.en.md). Obtain Sony firmware, donor curves/matrices, camera calibration, backups and external drivers separately. Third-party material follows its own terms, described in [third-party notices](THIRD_PARTY_NOTICES.md). Boot assets and historical source material have separate [source and licensing notes](fastboot/SOURCES.md).

Original project material released from this license change uses the **GNU General Public License v3.0 only (GPL-3.0-only)**. Commercial and noncommercial use, modification and distribution are permitted. Distribution of covered programs or modified versions must preserve copyright and license notices, identify changes and meet the GPLv3 requirements for providing Corresponding Source. The original English license text defines the rights, obligations and disclaimers. [Full license](LICENSE)

Code, documentation and contributions already published under MIT through commit `468043977f9ca5fd0bf03b2002f6e40f35cbf667` retain their original grants, including commercial-use rights. Subsequent original material and changes are licensed under GPLv3. [Historical MIT license](LICENSE-MIT-LEGACY)


## Acknowledgements

Thanks to the following projects for sharing the research referenced here:

| Project | Reference |
|---|---|
| [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools) | Research and implementation approach for installation without Fastboot. |
| [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE) | Serial boot, RP2040 bridge, Fastboot payload and eMMC access. |
| [QAQLeonard/a7c2-fl23-research](https://github.com/QAQLeonard/a7c2-fl23-research) | FL2 / FL3 parameters and installation research. |
| [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) | Native colour parameters, grid lifecycle, LUT fitting and synthetic dense-chart research. Special thanks to author **Hearts-Ace for substantial support with the training methodology**. |
| [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | Sony Edit RAW-development operators and Creative Look matrix/Gamma implementation, used for the native frontend of the M4 computer model. |
| [ArcaneLantern/a7iv-open-gate-test](https://github.com/ArcaneLantern/a7iv-open-gate-test/tree/2f2a02190808797a01b31a27d5eb17cfea3d4820) | Early A7 IV 3:2 OpenGate testing, sensor readout and video-pipeline exploration reference. |
| [leogenot/sony-a7m4-custom-firmware-open-gate](https://github.com/leogenot/sony-a7m4-custom-firmware-open-gate) | A7 IV OpenGate custom firmware design, sensor/codec table deltas and native menu integration reference. |
| [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) | Ported native 17³ VFX MLUT 3D-LUT support (Log Shooting, User LUT management, monitor-only split and `PPLUT1–4` baked output), sensor `0x0882` 5.8K-oversampled PAL 50p video modes, and the recommended rootless **Android USB-C OTG toolbox (`A7IV USB Toolbox`)**. |
| [Sumu559/sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac) | Native Apple Silicon macOS port of M4 Camera Tool using `libusb`, verified end-to-end on A7M4 hardware. |
| [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) | UI layout and interactive workbench design reference for Method 18 (In-Camera LCD Display Color Calibration). |
| [DavidBuchanan314/fwtool.py](https://github.com/DavidBuchanan314/fwtool.py/tree/a7iv) and [ma1co/fwtool.py](https://github.com/ma1co/fwtool.py) | Firmware container formats and extraction. |
| [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) | Sony camera protocols and firmware research. |
| [q19032/Sony-firmware-unpacker](https://github.com/q19032/Sony-firmware-unpacker) | Firmware decryption and key derivation research. |
| [DavidBuchanan314/Sony-ILCE-7M4-Linux](https://github.com/DavidBuchanan314/Sony-ILCE-7M4-Linux) | Platform Linux reference source. |

Thanks also to the open-source tools and dependencies used by this project. Full attribution, roles and licensing are listed in the [reference register](REFERENCES.md) and [third-party notices](THIRD_PARTY_NOTICES.md).

## Contributing

Issues and pull requests are welcome. For new baselines, include input hashes, address maps and the basis for changes. Do not submit personal private keys, camera calibration, backups or complete firmware. See the [contribution guide](CONTRIBUTING.md).

## Developer community

Developers interested in reverse engineering Sony cameras are welcome to join the Discord channel and share troubleshooting experience.

**Note: This community is for technical discussion among developers. It does not troubleshoot firmware flashing issues or provide one-click firmware packages or flashing services.**

[![Join the Discord developer chat](https://img.shields.io/badge/Discord-Join%20Dev%20Chat-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/BjNct7Czt)
