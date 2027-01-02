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
> All **38 custom firmware features and system extensions** for Sony ILCE-7M4 (A7 IV), grouped by workflow. Source code and installation paths are documented per feature; see individual integration notes when combining them.
> The Fastboot maintenance/recovery route requires a **Multi-port flashing cable and an RP2040-Zero boot bridge** (a regular USB cable cannot substitute). Complete [wiring](docs/wiring.en.md), [setup](docs/setup.en.md), and a full backup first.

### 🎬 Video & Recording

| Feature | Highlights | Guide |
|---|---|---|
| **Internal RAW Video (CinemaDNG & `.SRAW v3`)** | Native 4-row menu offering 2 compression modes: **12-bit Uncompressed CinemaDNG** (`2.3K 16:9` 24–60p / `3.5K OG 3:2` 24/25/30/50p, native DaVinci Resolve import) and **Sony HW RDC6 `.SRAW v3`** (`2.3K–7K 3:2 OG` across all 6 resolutions incl. `3.5K OG 60p`, with multi-core PC transcoder `sraw_to_cdng.py` compatible with `xcsilent/a7iv-video-extensions`); writes to `X:/SONY_RAW/CDNGxxxx/` via Route B `QD=28` exFAT AIO or `UPIN` async DNG + `O(1)` `0x206` fast-create with live 16-mode WB Kelvin/AB/GM metadata, 1-VD `Pre-DMA 1500 us` anti-tear, 2 MiB RU-aligned BWF `.WAV`, 2000 Hz Gyroflow `.gcsv`, UPM APO inhibit, My Menu 16B fix, **post-REC 1296×864 Playback preview card & linked RAW folder deletion**, `RAW=ON` `MID 34` format lock, and automatic pre-RAW Movie/S&Q settings restore. | [Guide](methods/23-internal-raw-video-cinemadng-sraw/README.en.md) |
| **OpenGate (3:2 Full-Sensor Video)** | Native menu entries for **4K (`3840×2560` 24/25p)**, **5.7K (`5760×3840` 24/25p)**, and **3.5K (`3456×2304` 24–60p H.264/H.265 full bitrates + S&Q 60p/50p)**; supports direct S35-to-full-frame switching into custom formats, four-core pure firmware-branch, unified DDX, independent Normal/S&Q bitrate & FPS memory, `MR1–3`/Card `M1–4` recall, Movie↔S&Q color & 50% split-LUT fix, HD 50p wedge escape, streamlined naming, `RemotePresenter` Still HEIF guard, and 5.7K playback guard. | [Guide](methods/11-open-gate/README.en.md) |
| **Uncropped Full-Frame 4K 60P / 50P** | Unified STBY/REC `0x5002` (`3504×2336`) full-frame readout (`XAVC S / HS 4K FF`, 10 bitrate profiles, plus **S&Q 60p/50p** and **Still-dial Photo Direct REC 4K FF**); supports Log Shooting S-Log3 rec vs `Display LUT` monitor split, post-5.8K Gate 8 lock, native 720p/1080p real proxy, slow-shutter guard, and DDX. | [Guide](methods/12-uncropped-4k60-ff/README.en.md) |
| **5.8K Oversampled PAL 50p Video** | Enables `0x0882` (`5760×3240`) SplitEE dual-EE pipeline (ported from `xcsilent/a7iv-video-extensions`), adding PAL 50p `XAVC HS 5.8K→4K` and `XAVC S-I 5.8K→HD` (All-Intra) with proxy and native playback. | [Guide](methods/17-oversampled-58k-pal50p/README.en.md) |
| **3.2K 100p High-Frame-Rate (+ 100p Gyro / RTMD)** | Unlocks IMX710 `0x5220` (`3200×1792`, ~1.1× full-width) PAL 100p readout (mode & LMB gyro half-slot splitter adapted from `xcsilent/a7iv-video-extensions`), adding `XAVC HS 3.2K 100p` (10-bit 4:2:0/4:2:2 HEVC) with 50 Hz→100 fps Gyro/RTMD metadata (Gyroflow / Catalyst ready), automatic PCIe Gen2 boost, Photo Direct REC, exact 100p Shutter Angle, and BIG6 `1.1x` badge. | [Guide](methods/35-32k-100p/README.en.md) |
| **S35 4K 3:2 Open-Gate (PAL 50p)** | Unlocks IMX710 `0x0822` (`3840×2560` true 3:2 Open-Gate from Super 35 / APS-C readout, adapted from `xcsilent/a7iv-video-extensions`), adding PAL 50p `XAVC HS S35 4K 3:2` (10-bit 4:2:0/4:2:2 HEVC) with `"3:2"` NRT metadata, flicker-free pure-CP MR transitions & VDF 3:2 self-heal, Photo Direct REC, and BIG6 `S35` badge. | [Guide](methods/36-s35-4k32/README.en.md) |
| **3.5K Oversampled Full-Frame 1080p** | Reuses true `0x5002` (`3504×1972 → 1920×1080`) oversampling to add `XAVC S / HS 3.5K->HD` (24–60p, 10-bit 4:2:2, with **S&Q 60p/50p** and cross-dial `120p/100p` removal), Photo pre-selection, independent Normal/S&Q slot memory, proxy recording, native playback, and a custom `XAVC HS HD` album badge. | [Guide](methods/15-oversampled-35k-1080p/README.en.md) |
| **3.5mm Mic-In LTC Timecode Jam-Sync** | Adds native `Shooting → TC/UB → 3.5mm LTC Sync` one-shot SMPTE 12M jam-sync (23.976–30 fps NDF/DF + 50p/60p, dual-channel decoder, automatic audio front-end assist & restore, 0% idle CPU), **automatic S&Q-exit Free-Run TC catch-up** (read-only CP `0xE9 LTCT`, hardened across both RAW OFF & RAW ON carrier hops and rapid mode bounces), and zero-dependency Windows PC sound-card LTC generator `pc_ltc_generator.py`. | [Guide](methods/30-ltc-timecode-jam-sync/README.en.md) |
| **External USB-C SSD Recording** | Enables **10 Gbps USB-C Host mode** with **UASP 32-stream `uas.ko`**, `noop` queue tuning, 1 MiB zero-copy Linux AIO, and `UPIN 0x80200` cross-file async DNG (`4 KiB` sub-2MiB RU-split pass-through & `0x0239c0` VPG `pgMode` preservation) emulating Slot 1 or Slot 2 for photos, MP4, and RAW video; features 3-layer hot-unplug hardening, shared `FUTEX` idle daemon, single-port PC MSC fix, DMM `0x62A` deadlock mutex guard, live inline model/speed rows, and Warm Suspend/Resume hooks. | [Guide](methods/19-usb-ssd-recording/README.en.md) |
| **Bypass Movie Card Speed Checks** | Single 4-byte patch lifting SD/CFexpress speed-class blocks across all stock, custom, and S&Q formats while retaining empty-slot, write-protect, full, and unformatted safety checks. | [Guide](methods/14-bypass-media-speed-check/README.en.md) |
| **Shutter Angle (Exact Exposure)** | Enables the FX3's hidden `Shutter Mode` (`Speed` / `Angle`) and `Shutter Angle` (`360°`–`5.6°`, 19 steps) in movie with full dial control, and applies the **exact exposure time `angle / (360 × fps)`** on the CP (e.g. 180° = `1/48 s` at 24p, `1/120 s` at 60p), recomputed on every angle, mode and frame-rate change; stills and `P` / `A` keep Sony's shutter. Inspired by `Himpq/Pilot`. | [Guide](methods/31-shutter-angle/README.en.md) |
| **BIG6 Home Screen** | Unlocks the FX3's hidden cinema-line **BIG6 Home screen** (`scr7286_0001`, six large tiles with Sony's own pickers) in movie, opened by the `HOME` function on any movie custom button (`C1`–`C4`, `AEL`, Control Wheel) or by `Shooting Screen → Swipe Down → Open Home Screen`; displays accurate custom scan-mode badges (`FF` / `OG` / `1.2x` / `1.1x` / `S35`, widget `0x1f` widened to `54 px` so `1.2x`/`1.1x` render unclipped, 3 UXC strings and zero new menu leaves), swipe up closes it, and stills keep Sony's behavior. Inspired by `ira-koze/project-a7cii`. | [Guide](methods/32-big6-home/README.en.md) |
| **Frame Guides** | Turns `Marker Display → Aspect Marker` into 15 On / Off ratios (every ratio Sony's Aspect Marker knows, from `9:16` to `2.39:1`) drawn on the live view **at the same time** with Sony's own marker lines and strings (e.g. `16:9` + `9:16` for horizontal and vertical delivery from one shot). Up to 10 at once when Center Marker, Safety Zone and Guideframe are Off; stored in `/setting/frame_guides.dat`, no Sony settings written, no new strings. | [Guide](methods/33-frame-guides/README.en.md) |

### 🎨 Color, LUTs & Display

| Feature | Highlights | Guide |
|---|---|---|
| **Custom Creative Look (Custom LUTs)** | Dual-path SD/CFexpress import (`CLOOK/` & `PRIVATE/M4ROOT/GENERAL/LUT/`) for 16 replaceable JSON LUT slots directly after Creative Look; supports touch bar, 8 adjustments + strength, Fn menu, Still 4-dial support, Auto Review color parity, Video Log/Playback isolation, and auto gray-out with stock inhibit prompt under PP/Log. | [Guide](methods/08-custom-lut/README.en.md) |
| **Native 17³ 3D-LUT (Log Shooting)** | Activates native hardware VFX MLUT (ported from `xcsilent/a7iv-video-extensions`): dual-path root `LUT/` & stock folder `.cube` import (16 persistent slots), Log Shooting + `Display LUT` monitor split (including 4K FF), `PPLUT1–4` baked output, and `YC2RGB +0x00A0` zero-offset L1D bypass fix. | [Guide](methods/16-native-3d-lut/README.en.md) |
| **Cine EI / Cine EI Quick (Dual Base ISO 800 / 3200)** | Unlocks Sony's hidden cinema-line **`Cine EI`** and **`Cine EI Quick`** modes (adapted from `xcsilent/a7iv-video-extensions`, zero new UXC strings): locks physical sensor gain to **Dual Base ISO 800 / 3200** while applying live Exposure Index (EI) monitoring gain via `LUT1 op=5`, with 4K FF anti-bake and Custom Log unity EIGAIN guards. | [Guide](methods/34-cine-ei/README.en.md) |
| **Native ISP Custom Log (ARRI / RED / V-Log / F-Log2 / F-Log2 C)** | Adds **5 native Log profiles** inside `Log Shooting Setting → Color Gamut`: **`ARRI LogC3 / AWG3`**, **`RED Log3G10 / RWG`**, **`V-Log / V-Gamut`**, **`F-Log2 / F-Gamut`**, and **`F-Log2 C / F-Gamut C`** (Base ISO 800), applying native CP 7-context Gamma and 13-illuminant Q10 3×3 matrices with 16-slot Movie/S&Q MR persistence, S-Log3 built-in LUT gray-out, and Album `0x41..0x45` playback 3D-LUT support. | [Guide](methods/25-arri-red-custom-log/README.en.md) |
| **Album Movie Playback 17³ 3D-LUT** | Wires Sony's VEF `PathProcessPbResize` hardware MLUT path for real-time 3D-LUT viewing of S-Log3 and all 5 Custom Log (`0x41..0x45`) clips in Album (auto-selecting embedded LUT, SD sidecar `.cube`, or active `Select LUT`, with `YC2RGB +0x00A0` zero-offset fix, hot toggle, cold-boot support, and strict bypass on stills/non-Log clips). | [Guide](methods/21-album-playback-3d-lut/README.en.md) |
| **Third-Party Lens WB (`LENSWB.BIN`)** | Ported from `Hearts-Ace/sony-a7r5-custom-firmware`; adds native `Lens Comp. → 3rd-Party Lens WB` toggle auto-importing card-root `LENSWB.BIN` (compatible with `LensWB-Studio.html`, 0-byte clear), overriding CP lens-transmittance `(R_Q8, B_Q8)` (clamped `209..303`) by EXIF `LensModel` with automatic lens-swap restore. | [Guide](methods/27-third-party-lens-wb/README.en.md) |
| **FL2 / FL3 Creative Look Port** | Ports FX2 FL2/FL3 Creative Looks and color profiles, embedding two alternative parameter sets in RAW files for direct selection in Sony Edit. | [Guide](methods/03-fl2-fl3/README.en.md) |
| **White-Balance Priority Tuning** | Retunes existing AWB priority settings to Ambience `−1`, Standard `0`, and White priority `97`. | [Guide](methods/10-awb-priority/README.en.md) |
| **In-Camera LCD Color Calibration** | Hooks CP VPH P1 hardware color blocks (RGB gain + column-major 3×3 `MTX2` + 49-pt Gamma) for LCD-only calibration with untouched factory EVF and zero NV writes; adds a 60 fps workbench with SD profile toggle, pure-integer inverse decompose, and `−50..+50` sliders (UI inspired by `nolan2628/ZVE10-Plugin`). | [Guide](methods/18-display-color-calibration/README.en.md) |
| **Real-Time Exposure Waveform V2 & Level on Histogram** | Ported from `Hearts-Ace/sony-a7r5-custom-firmware`; adds native `Waveform Display` and `Level on Histogram` toggles under `Setup → Display Option`, rendering a 1200+ zone OPD waveform (10 aspect ratios + OpenGate 3:2 + landscape/portrait/flip sync, instant hot toggle, CP zero-OPD bypass gate when Off, 100% stock playback Y/R/G/B histogram) and overlaying Sony's dual-axis level on EVF/LCD histogram & waveform screens including active Movie recording; `Waveform Position` / `Size` / `Smoothing` rows move the waveform to any corner, draw it at 1× / 1.5× / 2×, and smooth the trace between columns. | [Guide](methods/20-exposure-waveform-v2/README.en.md) |

### 📸 Stills, Audio & Menu UI

| Feature | Highlights | Guide |
|---|---|---|
| **SA07 Hardware Dictionary AI Subject Recognition (Custom `.afm` Models)** | Ported from `xcsilent/a7iv-video-extensions` (Apache-2.0); extends the camera's native SA07 hardware detection engine via `/usr/lib/libaf.so` + Stage 1C bridge (**zero CP changes**) to import and hot-swap external `.afm` models from a **unified card root `/AFM/`** across both CFexpress Type A and SD cards, adding `Manage AF Models` (My Menu safe), `Switch Subject Detection` checkboxes, custom-key/touch cycling, dynamic Fn/OSD icons, and Warm Suspend drain. | [Guide](methods/37-sa07-ai-subject-recognition/README.en.md) |
| **High-Speed Continuous Burst (20 fps FF / 30 fps APS-C)** | Adds a native `Shooting → Drive Mode → High-Speed Burst` toggle unlocking **20 fps Full-Frame / 30 fps APS-C** in Electronic Shutter `Hi+` using IMX710's factory 12-bit modes (`0xA100` / `0xA130`, zero sensor overclocking) across cRAW, Lossless S/M/L, and Pure JPEG, interoperating with Fast E-Shutter `> 1/12800 s` auto 12-bit promotion and auto-suspending while connected to Apps/PC Remote. | [Guide](methods/22-high-speed-burst-20-30fps/README.en.md) |
| **Fast Electronic Shutter (1/10000–1/25600 s)** | 100% stateless CP dynamic shutter-ceiling engine (zero extra menu switches): unlocks native shutter dial & AE up to **`1/25600 s`** for JPEG / HEIF / cRAW / Lossless RAW in Electronic/Silent Still mode (auto 12-bit readout above `1/12800 s`), conservatively caps Uncompressed RAW at **`1/10000 s` (14-bit only)**, and keeps Mechanical/EFCS & Movie/S&Q strictly at stock `1/8000 s`. | [Guide](methods/29-fast-electronic-shutter/README.en.md) |
| **In-Camera Double Exposure & Full-Screen Ghost Overlay** | Inspired by `Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay` and natively rewritten for A7 IV; adds `Shooting → Drive Mode → Double Exposure` and **Still Fn Menu** customization (Average / Brighten / Darken / Additive; Single Shooting + JPEG/RAW+JPEG) powered by a lossless-accelerated streaming ARM64 NEON daemon (4B SWAR bitstream, 4:2:2 YCbCr NEON Avg, 4×4 half-IDCT ghost, 512 KiB transient `mmap`), hardware Z-order live-view ghost overlay, non-blocking OSD status pill, and Playback long-press Delete manual blending. | [Guide](methods/26-double-exposure/README.en.md) |
| **Mechanical / EFCS Bulb Timer (2–900 s)** | Unhides and relocates Sony's native `BULB Timer Settings` (`2–900 s`, reusing stock 34-language UI with zero new strings) under `Shooting → Drive Mode`, paired with a 31 kHz CP hardware timer supporting one-press start, instant 2nd-press early abort, accurate EXIF + LENR support, and Silent/E-Shutter/Burst/Double-Exposure interlocks. | [Guide](methods/28-bulb-timer/README.en.md) |
| **Custom Aspect Ratios** | Adds `17:6`, `65:24`, `5:4`, `7:6`, `21:9`, and `2.35:1` with matching icons; crops JPEG/HEIF while preserving full RAW area, aspect-matched automatic review, and fixed in-camera playback trimming (Issue #144). | [Guide](methods/07-custom-aspect-ratios/README.en.md) |
| **Custom Shutter & Focus Sounds** | Dual-path WAV import (`SOUND/` & `PRIVATE/M4ROOT/GENERAL/SOUNDS/`) for mechanical/electronic shutters; separate clips/volumes with last-trigger preemption, custom buttons, Fn menu, CP hardware exposure-synced async burst retrigger (`.bss`-isolated concurrent shutter/AF), and 100 ms idle policy cadence. | [Guide](methods/06-custom-sounds/README.en.md) |
| **Suppress Common Modal Popups** | In-place patches skipping the NTSC/PAL boot dialog (2 sites) and the XAVC HS 10-bit playback caution (31 sites), toggleable individually or together. | [Guide](methods/13-suppress-ntsc-pal-popup/README.en.md) |

### 🔋 Hardware & Accessories

| Feature | Highlights | Guide |
|---|---|---|
| **Third-Party Battery Support** | Displays battery percentage and suppresses the third-party caution while retaining charging and temperature protection (updates still require a Sony battery). | [Guide](methods/04-third-party-battery/README.en.md) |
| **Lens AF Capability Filtering** | Retains lens-reported compatibility flags and speed profiles (no focus-speed improvement is promised). | [Guide](methods/05-third-party-lens-af/README.en.md) |

### 🛠️ Signing, Shell & Maintenance

| Feature | Highlights | Guide |
|---|---|---|
| **SD Update Recovery** | Triggers the camera's internal SD recovery updater from Fastboot while preserving same-body settings. | [Guide](methods/00-sd-recovery/README.en.md) |
| **Custom Update Signing** | Replaces the update public key and key verifier for self-signed packages, plus a standalone `BODYDATA.DAT` embedded-updater patcher and 12-point deep verifier. | [Guide](methods/01-custom-signing/README.en.md) |
| **Firmware Version Display** | Sets the firmware version string reported by the camera. | [Guide](methods/02-firmware-version/README.en.md) |
| **Shell / SSH Access** | Enables network Telnet, USB shell, SSH / SFTP (8-file bounded RAM-log service), and Multi UART root terminals. | [Guide](methods/09-shell-access/README.en.md) |
| **Standby Power Optimization & RemotePresenter Idle Throttle** | End-to-end event-driven standby power reduction across 5 custom AP background workers, stock `RemotePresenter` (`0.5 Hz` idle throttle with 0-latency wake & STR warmup), CP Waveform V2 OFF bypass gate, and USB-SSD `FUTEX` daemon + dynamic media-detect polling. | [Guide](methods/24-standby-power-optimization/README.en.md) |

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

<a id="risk-and-mandatory-backups"></a>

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
