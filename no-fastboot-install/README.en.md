# Install firmware without Fastboot

[中文](README.md) · [Patch locations](IMPLEMENTATION.md) · [M4 Camera Tool guide](TOOL-1.0.0.md)

> [!IMPORTANT]
> **Before installation, confirm that the camera is a Sony ILCE-7M4 (A7 IV / A7M4) running official Sony firmware V6.02.**
>
> **Successful flashing has been reported on mainland China, Hong Kong, Japan and Canada-market A7M4 cameras. Compatibility is not guaranteed for regional variants other than mainland China.**

A normal USB data cable prepares the Sony ILCE-7M4 updater; the camera then installs `BODYDATA.DAT` from its SD card. This route needs no Multi-port flashing cable, boot bridge or Fastboot session. The camera must boot normally and support USB mass-storage mode. It is not a recovery route for an unbootable camera.

Download the firmware package for your camera and **M4 Camera Tool** from the project's [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases).

The tool writes the p1 updater partition. Preserve your own backups, use an original battery, meet the updater's charge requirement and maintain stable power. The automatic p1 backup is not a complete eMMC, calibration or CP NOR backup.

## 1. Android (Recommended · No PC / No Drivers)

Uses the open-source **[A7IV USB Toolbox (`v0.1-release`)](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.1-release)** by [@xcsilent](https://github.com/xcsilent) (source: [`tools/a7iv_android_tool`](https://github.com/xcsilent/a7iv-video-extensions/tree/main/tools/a7iv_android_tool)). Connects directly over USB-C OTG with no PC, no Android root, and no Windows USB driver setup:

1. Copy a compatible `BODYDATA.DAT` to the **root of the card in slot 1**.
2. Install `A7IV-USB-Tool-v0.1-release.apk` on your Android phone, set the camera to **USB Mass Storage (MSC)**, and connect via USB-C OTG.
3. Back up `cnflasha1` and `nflasha2` to the camera's secondary SD card (`A7IV_BACKUP/` with automatic `.sha256`) or to the phone first, then apply the updater verifier patch (and adjust the report version if needed).
4. Disconnect USB when prompted and install through **Version / Software Update** on the camera.

## 2. Windows desktop application (M4 Camera Tool 1.03)

### 1. Put the firmware on the card

Download `BODYDATA.DAT` from the Release and copy it directly to the **root of the card in slot 1**, outside any subfolder. The DAT does not need extraction. Download and extract the tool separately; it does not read, validate or copy the card's installation package.

### 2. Open the tool and write the patch

Extract the complete tool package to a short path, such as `D:\M4`. Turn on the camera, connect it to the computer in **USB mass-storage mode**, and open `M4相机工具.exe`.

**Administrator privileges are required: approve the Windows administrator prompt. First use installs the required drivers and may take some time; wait for it to finish.**

Figure 1 shows the initial screen. Confirm readiness, tick **相机已开机，USB 已连接，电量充足** (camera on, USB connected, battery sufficiently charged), then click **写入补丁** (Write patch) and wait.

![Figure 1: Initial screen; confirm readiness and select Write patch](images/tool-start.png)

The tool backs up the updater, checks compatibility, patches if necessary and verifies an independent full readback. If prompted during preparation, keep the camera on, unplug/replug USB and continue. Do not start the camera update yet.

### 3. Unplug when instructed and update on the camera

Wait until **可以拔下 USB 开始更新** (You can unplug USB and start the update) appears as in Figure 2. Keep the camera on, unplug USB, return to shooting, then open **Version / Software Update** on the camera.

![Figure 2: Preparation complete; unplug USB when instructed](images/ready-to-update.png)

Check the target version on the camera's update screen, shown in Figure 3. Select **执行** (Execute), then wait for installation and the automatic restart. The photo shows **6.02 → custom 6.01** as an example; 6.01 is this project's custom firmware label.

![Figure 3: Camera update confirmation, showing 6.02 to custom 6.01](images/camera-update.png)

The menu window lasts approximately **ten minutes**; start within the remaining time shown by the tool. **Once installation starts, do not turn off the camera or remove the card, even if the computer countdown expires.**

### 4. Reconnect USB after installation

After installation and a normal boot, check the version, shooting, saving and playback. Reconnect the camera to the computer and click **更新已结束** (Update finished) on the screen in Figure 2. In the dialog, confirm that the update has ended and the camera has returned to shooting.

The tool shows **本轮操作已结束** (This operation has ended), as in Figure 4. To restore the camera's storage connection to the computer, click **恢复普通 USB** (Restore normal USB) and follow the instructions.

![Figure 4: Operation ended; restore normal USB if needed](images/update-ended.png)

If **恢复任务仍在处理** (Recovery is still being processed) appears as in Figure 5, keep the camera on, unplug/replug USB as instructed, then click **恢复普通 USB** again and wait for confirmation.

![Figure 5: USB recovery pending; reconnect USB and select Restore normal USB again as instructed](images/usb-reconnect.png)

Update finished only records your confirmation. It requires no USB connection and does not automatically verify firmware installation. Reconnecting USB is for the subsequent storage-connection recovery; follow the status messages to confirm it has finished. Restore normal USB does not restore official firmware.

## 3. macOS (Apple Silicon native port)

Uses the community-maintained **[Sumu559/sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)** by [@Sumu559](https://github.com/Sumu559), verified end-to-end on A7M4 hardware (**Apple Silicon arm64 Macs only**; Intel Macs are not supported):

1. Copy a compatible `BODYDATA.DAT` to the **root of the card in slot 1**, then download and extract the latest package from [Releases](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest).
2. Double-click **`install.command`** once to install dependencies and verify integrity (internet required, ~1–3 minutes; if Gatekeeper blocks launch, right-click → Open or run `xattr -cr <extracted-folder>`).
3. Connect the camera in **USB Mass Storage (MSC)** mode. Running **`诊断连接.command`** first for read-only diagnostics is recommended, then double-click **`启动.command`** (enter your macOS password in Terminal for `sudo` so `libusb` can claim the USB interface) and follow the GUI to back up, patch, and update on the camera.

## 4. AI Agent mode (Windows guided automation · 1.03)

**We recommend DeepSeek V4.1 Flash or a model with comparable or stronger reasoning, coding and tool-use capabilities. The Agent also needs internet access, local file access and command execution.** [DeepSeek V4.1 Flash](https://api-docs.deepseek.com/news/news261017/)

Copy the prompt from the [main README](../README.en.md#4-ai-agent-mode-windows-guided-automation--103) into a local AI Agent to download the tool package, guide you step by step, or run standalone USB recovery. See **[Agent entry (Chinese)](agent/README.md)** · [Standalone USB recovery (Chinese)](agent/USB_RECOVERY.zh-CN.md) · [Official runtime package](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-Agent-ToolKit-V1.03) · [Agent source](software/README.en.md).

## Return to official firmware

The installed custom updater must retain correct handling of subsequent updates. With that condition met, obtain a suitable unmodified official package with an increasing target version and use Sony's normal update procedure. No further patch run is required. A return to official 6.02 has been accepted on the tested camera; see [VALIDATION.md](VALIDATION.md).

## Mechanism and limits

The normal USB service path runs a bounded native worker. The tool reads the complete current p1, patches its receiving updater if necessary, verifies a separate full readback, and temporarily changes two menu checks in RAM. The user performs the actual SD installation on the camera.

Signature verification returns success status **0**, while the version predicate returns Boolean **1**. Two additional local version-rejection results become success. Exact bytes and layout constraints are in [IMPLEMENTATION.md](IMPLEMENTATION.md) and [patches.json](patches.json). Retaining the original signature bytes does not make a modified DAT pass official RSA verification; acceptance relies on the receiving updater patch.

Compatibility follows actual reviewed contents and instruction layouts, without a displayed-version allowlist. This does not establish support for arbitrary firmware, cameras or packages. The tool keeps full backups, integrity checks, independent readback and unresolved-operation records. Normal operations do not run full ARM64 simulation or fault-injection regression tests.

Download the complete portable package from [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases). This directory also provides the method, recipe, guide and [software source and build instructions](software/README.en.md) for review or developer builds.

## Acknowledgements

- The installation approach references the research and implementation shared by [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools).
- Thanks to [@xcsilent](https://github.com/xcsilent) for the open-source Android USB-C OTG [A7IV USB Toolbox](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.1-release).
- Thanks to [@Sumu559](https://github.com/Sumu559) for the native Apple Silicon macOS port [sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac).
