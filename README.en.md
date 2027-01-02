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
> **Due to different production batches and hardware variations across A7M4 bodies, while most cameras run normally after flashing, a small number of units may still experience unexpected issues or bugs—including but not limited to menu flickering, viewfinder (EVF) flickering, and unit-specific anomalies not observed by other users.**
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

**The installation baseline is a Sony ILCE-7M4 (A7 IV / A7M4). For a first installation, the camera must be running official Sony firmware V6.02. If it already runs an older custom build, see [Upgrading from an older custom build](no-fastboot-install/README.en.md#upgrading-from-an-older-custom-build).**

**Successful flashing has been reported on mainland China, Hong Kong, Japan and Canada-market A7M4 cameras. Compatibility is not guaranteed for regional variants other than mainland China.**

Provides installation without Fastboot, Fastboot maintenance tools and source for firmware modifications. Supported input hashes are documented in each method guide.

## 1. Install firmware without Fastboot

Use a normal USB data cable from a phone or computer to prepare the updater, then install `BODYDATA.DAT` from the camera's SD card—no Multi-port flashing cable, boot bridge, or Fastboot session required. The camera must boot normally and be set to `MENU → Setup → USB → USB Connection Mode → Mass Storage (MSC)`. Four methods are available, ordered from simplest to most automated:

### 1. Android (Recommended · No PC / No Drivers)

Uses the open-source **[A7IV USB Toolbox (`v0.2-release`)](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)** built by [@xcsilent](https://github.com/xcsilent). Connect the camera directly to an Android phone with a **USB-C OTG cable**—**no PC, no Android root access, and no Windows USB driver setup required**.

- **Highlights**: High-speed partition backup of `cnflasha1` / `nflasha2` straight to the camera's secondary SD card (`A7IV_BACKUP/` with automatic `.sha256`) or streamed to the phone; updater verifier & RSA-2048 public-key patching (`/dev/cnflasha1`, protected original backup, optional signature-bypass + cross-version 4-point patch, one-click restore); and report-version editing (`/setting/updater/dat4` with automatic `dat4.orig` backup).
- **Quick steps**:
  1. Download a compatible `BODYDATA.DAT` from [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases) and place it in the **root of the card in slot 1**.
  2. Install **[A7IV-USB-Tool-v0.2-release.apk](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)** on your Android phone, switch the camera to **USB Mass Storage (MSC)**, and connect via USB-C OTG.
  3. Back up `cnflasha1` and `nflasha2` first, then apply the updater patch (per the [v0.1.6 release notes](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.6), when installing from official `6.02` also set the version number to `6.00` first).
  4. Disconnect USB when prompted and run **Version / Software Update** on the camera.

**[APK release & notes](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)** · [Android tool source](https://github.com/xcsilent/a7iv-video-extensions/tree/main/tools/a7iv_android_tool)

### 2. Windows desktop application (M4 Camera Tool 1.04)

For Windows 10 / 11 (x64), version **1.04** ships an 18 KB precompiled persistent AArch64 RPC worker (zero runtime Zig compiler, ~60 MiB portable size), uses a native Windows SetupAPI + on-demand UAC `pnputil` driver engine (no Task Scheduler locks, supports multiple A7M4 bodies sequentially on one PC), and separates the workflow into **Enter Service Mode → Backup (USB streaming) / Flash (Step 1: Version → Step 2: Bypass) → Restore USB** with no 10-minute countdown:

1. Place a compatible `BODYDATA.DAT` in the **root of the card in slot 1**.
2. Set the camera to USB Mass Storage (MSC), connect one M4 to your PC, open `M4相机工具.exe`, and click **进入服务模式 (Enter Service Mode)** (approve UAC once if needed; stays online across subsequent actions).
3. (Optional) Stream partition backups over USB in the **备份 (Backup)** tab; then in the **刷写 (Flash)** tab run **Step 1: Set Version (`6.00`)** and **Step 2: Write Bypass Patch** (automatic full `p1` backup + compatibility check + independent full readback).
4. Click **恢复 USB (Restore USB)**, unplug USB, **reboot the camera once** (so the displayed version refreshes to `6.00`), and install through **Setup → Setup Option → Version → Software Update**.

**[Installation guide](no-fastboot-install/README.en.md)** · [Software guide (1.04)](no-fastboot-install/TOOL-1.0.0.md) · [Source and build](no-fastboot-install/software/README.en.md) · [Principle and patch locations](no-fastboot-install/IMPLEMENTATION.md)

### 3. macOS (Apple Silicon native port)

Uses the community-maintained **[sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)** ported by [@Sumu559](https://github.com/Sumu559), verified end-to-end on A7M4 hardware. **Requires an Apple Silicon Mac (M1/M2/M3+ arm64)**; Intel Macs are not supported.

- **Highlights**: Preserves this project's reviewed USB authentication, full p1 backup, patch-write, independent readback, and menu-preparation protocol unchanged, while using `libusb` natively on macOS without Windows driver replacement.
- **Quick steps**:
  1. Place a compatible `BODYDATA.DAT` in the **root of the card in slot 1**, then download and extract the latest archive from **[sony-a7m4-tool-mac Releases](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest)**.
  2. Double-click **`install.command`** once to set up the local environment (internet required, ~1–3 minutes; if Gatekeeper blocks launch, right-click → Open or run `xattr -cr <extracted-folder>`).
  3. Connect the camera in USB Mass Storage (MSC) mode and double-click **`启动.command`** (enter your macOS password in Terminal for `sudo` so `libusb` can detach the kernel mass-storage driver; running `诊断连接.command` first is recommended), then follow the GUI prompts to patch and update on the camera.

**[macOS tool repository & guide](https://github.com/Sumu559/sony-a7m4-tool-mac)** · [Latest release](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest)

### 4. AI Agent mode (Windows guided automation · 1.04)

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

**[Agent getting started (Chinese)](no-fastboot-install/agent/README.md)** · [Full operating instructions (Chinese)](no-fastboot-install/agent/PROMPT.zh-CN.md) · [Official runtime package (1.04)](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/M4%E7%9B%B8%E6%9C%BA%E5%B7%A5%E5%85%B7-v0.1.4) · [Agent source](no-fastboot-install/software/README.en.md)

---

Download firmware packages (`BODYDATA.DAT`) and the Windows M4 Camera Tool from [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases); they may be attached to different releases, and the version in the name of a tool release is not a firmware version. The Fastboot toolkit `A7M4-Fastboot-Windows-x64.zip` is currently attached to [v0.1.1](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.1). None of the host tools validate the firmware package on your SD card—always verify file hashes and prerequisites before updating.

<a id="2-modification-methods"></a>

## 2. New features

> [!NOTE]
> All **38 custom firmware features and extensions** for Sony ILCE-7M4 (A7 IV), grouped by shooting workflow. Detailed specs, usage instructions, and source code are in each feature's guide.
> The Fastboot maintenance/recovery route requires a **Multi-port flashing cable and an RP2040-Zero boot bridge** (a regular USB cable cannot substitute). Complete [wiring](docs/wiring.en.md), [setup](docs/setup.en.md), and a full backup first.

### 🎬 Video & Recording

| Feature | Highlights | Guide |
|---|---|---|
| **Internal RAW Video (CinemaDNG & `.SRAW`)** | Native menu with two recording formats: **12-bit Uncompressed CinemaDNG** (`2.3K 16:9` 24–60p, `3.5K 3:2 Open Gate` 24–50p, imports straight into DaVinci Resolve) and **hardware-compressed `.SRAW`** (6 resolutions from `2.3K` up to `7K 3:2 Open Gate`, including `3.5K 60p`, with the multi-core PC transcoder `sraw_to_cdng.py`). Clips write to `SONY_RAW/` on the card root alongside timecode-synced `.WAV` audio and 2000 Hz gyro data (Gyroflow ready), with accurate white-balance Kelvin/shift metadata, anti-tear protection, and auto-power-off prevention. **Generates a Playback preview card after recording (showing resolution, frame rate, duration, and color temperature on the left), and deleting that preview in Playback automatically deletes the matching RAW folder.** Supports My Menu and restores your previous video format when RAW is turned off. | [Guide](methods/23-internal-raw-video-cinemadng-sraw/README.en.md) |
| **OpenGate (3:2 Full-Sensor Video)** | Native menu selection for **4K (`3840×2560` 24/25p)**, **5.7K (`5760×3840` 24/25p)**, and **3.5K (`3456×2304` 24–60p, full H.264/H.265 bitrates + S&Q)**. Switch directly into full-frame custom formats even from S35 crop, with independent Movie and S&Q frame-rate/bitrate memory, `MR1–3` / Card `M1–4` recall, Movie↔S&Q color fixes, and 5.7K Playback protection. | [Guide](methods/11-open-gate/README.en.md) |
| **Uncropped Full-Frame 4K 60p / 50p** | True uncropped full-frame readout in both standby and recording (`XAVC S / HS 4K FF` across 10 bitrates, including **S&Q 60p/50p** and **direct movie-button 4K FF recording from Photo mode**). Supports recording Log footage while viewing a LUT on screen, native 720p/1080p proxies, slow-shutter stability protection, and automatic bad-pixel correction. | [Guide](methods/12-uncropped-4k60-ff/README.en.md) |
| **5.8K Oversampled PAL 50p Video** | Adds PAL 50p `XAVC HS 5.8K→4K` and `XAVC S-I 5.8K→HD` (All-Intra) oversampled modes for noticeably sharper detail, with full proxy recording and native in-camera playback. | [Guide](methods/17-oversampled-58k-pal50p/README.en.md) |
| **3.2K 100p High-Frame-Rate (with Gyro Data)** | Adds PAL `XAVC HS 3.2K 100p` (`3200×1792`, ~1.1× slight crop, 10-bit 4:2:0 / 4:2:2 HEVC) with full 100p gyro stabilization metadata (Gyroflow and Sony Catalyst ready), direct recording from Photo mode, exact 100p Shutter Angle support, and a `1.1x` crop badge on the BIG6 Home screen. | [Guide](methods/35-32k-100p/README.en.md) |
| **S35 4K 3:2 Open-Gate (PAL 50p)** | Adds PAL 50p `XAVC HS S35 4K 3:2` (`3840×2560` Super 35 true 3:2 Open Gate, 10-bit 4:2:0 / 4:2:2 HEVC), combining 50p slow motion with flexible horizontal/vertical reframing. Supports flicker-free MR switching, direct recording from Photo mode, proper 3:2 aspect metadata, and a BIG6 `S35` badge. | [Guide](methods/36-s35-4k32/README.en.md) |
| **3.5K Oversampled Full-Frame 1080p** | Adds full-frame 3.5K-oversampled `XAVC S / HS 3.5K→HD` (24–60p, 10-bit 4:2:2, with **S&Q 60p/50p**) for much cleaner 1080p than stock. Supports Photo-mode pre-selection, independent Movie/S&Q memory, proxy recording, native playback, and a dedicated `XAVC HS HD` album badge. | [Guide](methods/15-oversampled-35k-1080p/README.en.md) |
| **3.5mm Mic-In LTC Timecode Jam-Sync** | Adds `Shooting → TC/UB → 3.5mm LTC Sync`: plug in a timecode generator or a standard 3.5mm audio cable from a PC (zero-dependency Windows LTC generator included) for one-press multi-cam timecode sync (23.976–30 fps DF/NDF and 50p/60p). Temporarily adjusts and cleanly restores audio input with zero standby power draw, and **automatically catches up Free-Run timecode when returning from S&Q to Movie** (with RAW either On or Off). | [Guide](methods/30-ltc-timecode-jam-sync/README.en.md) |
| **External USB-C SSD Recording** | Enables the camera's **10 Gbps USB-C** port to connect directly to an external SSD, taking over Slot 1 or Slot 2 for photos, high-bitrate video, and RAW video while the other card slot keeps working normally. Shows live drive model and link speed in the menu, supports high-speed multi-stream transfers, unplug protection, and safe flush on power-off, and restores normal PC USB access when disabled. | [Guide](methods/19-usb-ssd-recording/README.en.md) |
| **Bypass Movie Card Speed Checks** | Lifts forced card speed-class blocks across all stock, custom, and S&Q video formats while keeping empty-slot, write-protect, full-card, and unformatted safety checks intact. | [Guide](methods/14-bypass-media-speed-check/README.en.md) |
| **Shutter Angle (Cinema-Style Exposure)** | Unlocks the FX3's `Shutter Mode` (`Speed` / `Angle`) and `Shutter Angle` (`360°`–`5.6°`, 19 steps) in video mode with full dial control and exact frame-rate exposure (e.g., `180°` automatically sets `1/48 s` at 24p and `1/120 s` at 60p), recalculating whenever frame rate changes. Photo modes and P/A keep Sony's stock shutter. | [Guide](methods/31-shutter-angle/README.en.md) |
| **BIG6 Home Screen** | Unlocks the FX3 cinema-line **BIG6 Home screen** (six large quick-setting tiles opening Sony's native pickers) in video mode. Open via any custom button assigned to `HOME` or by swiping down on the shooting screen, swipe up to close, and see accurate format badges (`FF` / `OG` / `1.2x` / `1.1x` / `S35`). | [Guide](methods/32-big6-home/README.en.md) |
| **Multi-Ratio Frame Guides** | Upgrades `Aspect Marker` so all 15 built-in aspect ratios can be toggled independently and **overlaid at the same time** (e.g., `16:9` + `9:16` together for simultaneous horizontal and vertical framing). Displays up to 10 guides at once when Center Marker, Safety Zone, and Guideframe are Off; saved separately without affecting stock settings. | [Guide](methods/33-frame-guides/README.en.md) |

### 🎨 Color, LUTs & Display

| Feature | Highlights | Guide |
|---|---|---|
| **Custom Creative Look (Custom Filters)** | Import up to 16 custom JSON looks from `CLOOK/` or Sony's card folder, placed right beside stock Creative Looks. Supports touch slot selection, 8 color adjustments + strength, Fn menu, Still dial control, consistent Auto Review colors, and automatic gray-out with stock prompt when PP or Log is active. | [Guide](methods/08-custom-lut/README.en.md) |
| **Native 3D-LUT (Log Shooting & Monitoring)** | Activates native in-camera 3D-LUT support with 16 `.cube` slots importable from card root `LUT/` or Sony's folder. Supports recording clean Log footage while monitoring with a LUT (including 4K FF), baking `PPLUT1–4` directly into footage, and fixing subtle color shift. | [Guide](methods/16-native-3d-lut/README.en.md) |
| **Cine EI / Cine EI Quick (Dual Base ISO)** | Unlocks cinema-line **`Cine EI`** and **`Cine EI Quick`** modes: locks recording to **Dual Base ISO 800 / 3200** for maximum dynamic range and clean shadows while previewing Exposure Index (EI) brightness changes live on the monitor without baking monitoring gain into footage. | [Guide](methods/34-cine-ei/README.en.md) |
| **In-Camera Custom Log (ARRI / RED / V-Log / F-Log2 / F-Log2 C)** | Adds **5 cinema Log color spaces** under `Log Shooting Setting → Color Gamut`: **`ARRI LogC3 / AWG3`**, **`RED Log3G10 / RWG`**, **`V-Log / V-Gamut`**, **`F-Log2 / F-Gamut`**, and **`F-Log2 C / F-Gamut C`** (Base ISO 800), outputting native Log curve and gamut directly in camera, saved per memory recall slot and automatically linked with Album 3D-LUT playback. | [Guide](methods/25-arri-red-custom-log/README.en.md) |
| **Real-Time Album Movie Playback 3D-LUT** | Automatically applies embedded LUTs, sidecar `.cube` files, or your active LUT in real time when playing back S-Log3 or any of the 5 Custom Log clips in Album. Supports live toggling and cold-boot playback, leaving photos and non-Log videos completely untouched. | [Guide](methods/21-album-playback-3d-lut/README.en.md) |
| **Third-Party Lens WB (`LENSWB.BIN`)** | Adds a `3rd-Party Lens WB` toggle under `Lens Comp.` that reads `LENSWB.BIN` from the card root and automatically corrects lens-specific color tint based on the mounted lens model, switching or reverting to stock WB whenever you change lenses. | [Guide](methods/27-third-party-lens-wb/README.en.md) |
| **FL2 / FL3 Creative Look Port** | Ports Sony FX2's FL2 and FL3 Creative Looks and color profiles; RAW files retain these alternative profiles so they can be re-selected directly in Sony Imaging Edge Edit. | [Guide](methods/03-fl2-fl3/README.en.md) |
| **White-Balance Priority Tuning** | Refines the existing Auto White Balance priority options: Ambience priority `−1`, Standard `0`, and White priority `97`. | [Guide](methods/10-awb-priority/README.en.md) |
| **In-Camera LCD Color Calibration** | Calibrates only the rear LCD (keeping the EVF factory-calibrated and never modifying factory calibration data), with a smooth live-view workbench and sliders for color temperature, RGB gain, fine color tuning, SD profile import/export, and one-tap reset to stock. | [Guide](methods/18-display-color-calibration/README.en.md) |
| **Real-Time Exposure Waveform & Level on Histogram** | Adds `Waveform Display` and `Level on Histogram` under `Setup → Display Option`: shows a real-time exposure waveform while shooting (supporting all 10 photo aspect ratios, OpenGate 3:2, portrait/landscape, and flip screen, with **customizable corner position, 1×/1.5×/2× size, and trace smoothing**, while keeping the stock Album histogram), and overlays Sony's dual-axis level on histogram/waveform views including during video recording. | [Guide](methods/20-exposure-waveform-v2/README.en.md) |

### 📸 Stills, Focus, Audio & Menu UI

| Feature | Highlights | Guide |
|---|---|---|
| **AI Subject Recognition Expansion (Custom `.afm` Models)** | Expands the camera's built-in hardware recognition engine: **place `.afm` models in card root `/AFM/` (works on both CFexpress Type A and SD cards)** to import and hot-swap additional recognition subjects from `Manage AF Models`. Integrates cleanly with Subject Selection, Switch Subject checkboxes, custom-button/touch cycling, Fn/HUD dynamic icons, and My Menu without affecting stock Human/Animal/Bird recognition. | [Guide](methods/37-sa07-ai-subject-recognition/README.en.md) |
| **High-Speed Burst (20 fps FF / 30 fps APS-C)** | Adds a `High-Speed Burst` toggle under `Shooting → Drive Mode`, using the sensor's factory 12-bit readout modes (no overclocking) to unlock **20 fps Full-Frame / 30 fps APS-C** in Electronic Shutter `Hi+` for Compressed RAW, Lossless S/M/L, and JPEG. Automatically pauses during App/PC Remote connections and resumes on disconnect. | [Guide](methods/22-high-speed-burst-20-30fps/README.en.md) |
| **Fast Electronic Shutter (up to 1/25600 s)** | Works automatically with no extra switch: in Electronic/Silent Still mode, unlocks shutter speeds up to **`1/25600 s`** for JPEG, HEIF, Compressed RAW, and Lossless RAW (automatically switching to 12-bit readout faster than `1/12800 s`), and **`1/10000 s`** for Uncompressed RAW (kept at 14-bit). Mechanical/EFCS and video stay at stock `1/8000 s`. | [Guide](methods/29-fast-electronic-shutter/README.en.md) |
| **In-Camera Double Exposure & Full-Screen Ghost Overlay** | Adds `Double Exposure` under `Shooting → Drive Mode` and the **Still Fn Menu** with **Average / Brighten / Darken / Additive** blend modes (Single Shooting + JPEG or RAW+JPEG; keeps both originals and saves a new blended JPEG). After the first shot, overlays a full-screen semi-transparent ghost on LCD/EVF to align composition (keeping HUD & AF boxes on top), with a non-blocking progress indicator and **manual two-photo blending by holding Delete in Playback**. | [Guide](methods/26-double-exposure/README.en.md) |
| **Mechanical / EFCS Bulb Timer (2–900 s)** | Unlocks Sony's native `BULB Timer Settings` (`2–900 s`, no remote cable required) under `Shooting → Drive Mode`. Press the shutter once for timed long exposure with automatic stop, or press again anytime to cancel early; supports accurate EXIF, Long Exposure NR, and safe interlocks with Silent/E-Shutter/Burst/Double Exposure. | [Guide](methods/28-bulb-timer/README.en.md) |
| **Custom Aspect Ratios** | Adds **`17:6`, `65:24`, `5:4`, `7:6`, `21:9`, and `2.35:1`** with matching menu/Fn icons. JPEG/HEIF files output in the chosen ratio while RAW keeps the full sensor area, Auto Review and playback zoom stay proportional, and in-camera playback trimming for custom-aspect photos is fixed (Issue #144). | [Guide](methods/07-custom-aspect-ratios/README.en.md) |
| **Custom Shutter & Focus Sounds** | Import custom WAV clips from card root `SOUND/` or Sony's folder for both mechanical and electronic shutters. Choose separate clips and volumes for shutter and focus sounds, with custom-button/Fn shortcuts and synchronized burst triggering. | [Guide](methods/06-custom-sounds/README.en.md) |
| **Suppress Common Popups** | Skips the startup "Running on NTSC / PAL" notice and the H.265 `4:2:2 10bit` playback warning to cut down on routine interruptions (each can be enabled separately or together). | [Guide](methods/13-suppress-ntsc-pal-popup/README.en.md) |

### 🔋 Hardware & Accessories

| Feature | Highlights | Guide |
|---|---|---|
| **Third-Party Battery Support** | Displays battery percentage normally and removes the third-party battery warning while keeping charging and temperature protection intact (note: firmware updates still require an official Sony battery). | [Guide](methods/04-third-party-battery/README.en.md) |
| **Lens AF Capability Filtering** | Retains lens-reported compatibility flags and speed profiles (no focus-speed improvement is promised). | [Guide](methods/05-third-party-lens-af/README.en.md) |

### 🛠️ Signing, Shell & Maintenance

| Feature | Highlights | Guide |
|---|---|---|
| **SD Update Recovery** | Triggers the camera's internal SD recovery updater via Fastboot when the camera cannot boot normally, preserving same-body settings. | [Guide](methods/00-sd-recovery/README.en.md) |
| **Custom Update Signing** | Replaces the update public key and adjusts verification to accept self-signed firmware packages, paired with an offline `BODYDATA.DAT` patcher and deep verification tool. | [Guide](methods/01-custom-signing/README.en.md) |
| **Firmware Version Display** | Customizes the firmware version number reported by the camera for flexible upgrade or rollback testing. | [Guide](methods/02-firmware-version/README.en.md) |
| **Shell / SSH Access** | Provides developer access via network Telnet, USB shell, SSH / SFTP (with bounded RAM logging), and UART console; disabled by default in clean release builds. | [Guide](methods/09-shell-access/README.en.md) |
| **Standby Power Optimization** | Switches custom background tasks, waveform metering, USB SSD monitoring, and idle remote polling to event-driven wakeups or low-frequency standby, reducing heat and battery drain without hurting responsiveness. | [Guide](methods/24-standby-power-optimization/README.en.md) |

### Documentation navigation

| Task | Links |
|---|---|
| Prepare hardware and the host | [Wiring](docs/wiring.en.md) · [Setup and external resources](docs/setup.en.md) |
| Back up, restore and maintain | [Advanced maintenance](advanced/) · [SD update recovery](methods/00-sd-recovery/README.en.md) |
| Combine features and migrate installs | [Custom LUT integration](methods/08-custom-lut/INTEGRATION.md) · [FL2 / FL3 SD migration](methods/03-fl2-fl3/sd-colour-preservation.md) |
| View interfaces and sample files | [LUT interface](methods/08-custom-lut/README.en.md#camera-photographs) · [Sound samples](examples/custom-sounds/README.en.md) · [Aspect ratios](methods/07-custom-aspect-ratios/README.en.md) |
| Train and evaluate custom looks | [AI Agent training method](docs/custom-lut-training/AGENT_TRAINING.en.md) · [Current 15-look error report](docs/custom-lut-training/README.en.md) |
| Train custom SA07 AF models | [SA07 AF training method](sa07-af-training/README.en.md) · [5-subject evaluation (Chinese)](sa07-af-training/EVALUATION.md) |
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

<a id="risk-and-mandatory-backups"></a>

<details>
<summary>Backup scope and recovery requirements</summary>

- Preserve all eMMC partitions, boot0 / boot1, the partition table and SHA-256 hashes, with an offline copy. Back up physical CP NOR separately for FL2 / FL3 work.
- Normal maintenance requires a complete backup of the eMMC partitions exposed by the payload from the current connection and full readback verification after writing. Separate CP NOR, other MCUs and some hardware state are excluded.
- Recovery's six-partition backup and the no-Fastboot tool's p1 backup are not complete eMMC / NOR backups. SD recovery requires an existing Fastboot connection and a supported updater layout.
- Backups cannot guarantee recovery from every failure. Fixed-offset patches apply only to their documented inputs, regardless of similar displayed version numbers.

</details>

## 3. LUT & SA07 AI AF training methods

### 1. Custom LUT look training

Fit colour LUTs from different sources or global grading recipes into A7M4 custom looks. Open the supplied Sony chart ARW in a grading application, apply the desired look, export a 16-bit sRGB TIFF with the original chart layout, and give it to an AI Agent to fit with the M4 model and produce camera-importable JSON. Iterations run on the computer. Fitting errors and final photographs establish the degree of reproduction.

**[Training source and assets](training/README.en.md)** · [Agent execution guide](docs/custom-lut-training/AGENT_TRAINING.en.md) · [M4 model](training/MODEL.en.md) · [Dense chart and targets](training/DATASETS.en.md)

Models/charts are separate training assets; users obtain Sony reference files independently. Model agreement, style error and physical acceptance remain separate. [Existing evaluations](docs/custom-lut-training/README.en.md) retain their original scope/date and are not new-user accuracy guarantees.

### 2. Custom SA07 AI subject AF model training (`.afm`)

Provides an offline `SA_AED2_SA07 v2` dual-dictionary QAT training, zero-leakage multi-source dataset builder, bit-exact pure `int64` zero-overflow/zero-saturation gate, custom `70×60` AFMI icon generator, and `.afm` packaging toolchain for [Method 37 (SA07 AI Subject Recognition)](methods/37-sa07-ai-subject-recognition/README.en.md), validated offline across **Car, Airplane, Train, Motorcycle, and Insect**.

**[SA07 training entry & SOP](sa07-af-training/README.en.md)** · [v2 design](sa07-af-training/v2/design_v2.md) · [Dataset contract](sa07-af-training/v2/schema.md) · [5-subject evaluation (Chinese)](sa07-af-training/EVALUATION.md)

Only open-source training scripts and verification gates are published here—no official Sony `sabin` dictionaries, dataset images, or trained `.afm` model binaries are bundled.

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
| [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) | Native colour parameters, grid lifecycle, LUT fitting and synthetic dense-chart research, plus upstream source & architecture for **Real-Time Exposure Waveform V2 & Histogram Level Overlay** (Method 20) and **Third-Party Lens WB Compensation `LENSWB.BIN` / `LensWB-Studio.html`** (Method 27). Special thanks to author **Hearts-Ace for substantial support with training methodology and firmware research**. |
| [Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay) | UX concept and full-screen live-view ghost overlay reference for in-camera Double Exposure (Method 26). |
| [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | Sony Edit RAW-development operators and Creative Look matrix/Gamma implementation, used for the native frontend of the M4 computer model. |
| [ArcaneLantern/a7iv-open-gate-test](https://github.com/ArcaneLantern/a7iv-open-gate-test/tree/2f2a02190808797a01b31a27d5eb17cfea3d4820) | Early A7 IV 3:2 OpenGate testing, sensor readout and video-pipeline exploration reference. |
| [leogenot/sony-a7m4-custom-firmware-open-gate](https://github.com/leogenot/sony-a7m4-custom-firmware-open-gate) | A7 IV OpenGate custom firmware design, sensor/codec table deltas and native menu integration reference. |
| [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) | Ported native 17³ VFX MLUT 3D-LUT support (Log Shooting, User LUT management, monitor-only split and `PPLUT1–4` baked output), **Cine EI / Cine EI Quick Dual Base ISO 800/3200 (Method 34)**, sensor `0x0882` 5.8K-oversampled PAL 50p video modes, **`0x5220` 3.2K 100p with 100p LMB Gyro/RTMD half-slot splitter (Method 35)**, **`0x0822` S35 4K 3:2 PAL 50p (Method 36)**, **SA07 hardware dictionary AI Subject Recognition plugin `libaf.so` (Apache-2.0, Method 37)**, **`.SRAW v3` container format compatibility & RDC6 transcoder reference (Apache-2.0, Method 23)**, and the recommended rootless **Android USB-C OTG toolbox (`A7IV USB Toolbox`)**. |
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

[![Join the Discord developer chat](https://img.shields.io/badge/Discord-Join%20Dev%20Chat-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/qj3AsyYvPx)
