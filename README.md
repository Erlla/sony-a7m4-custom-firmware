# Sony A7 IV 自定义固件与工具

> [!WARNING]
> **使用前必读 · 免责声明与使用许可**
>
> 本项目属于非官方独立研究，免费提供固件修改方法、工具和文档，供学习与技术交流。项目与索尼无隶属、授权或背书关系。
>
> **GPLv3 开源许可。** 本项目原创内容自本次许可变更起采用 [GNU GPLv3（GPL-3.0-only）](LICENSE)，允许使用、修改、分享及商业用途，包括商业摄影、软件销售和收费服务。分发适用程序或修改版本时，须按 GPLv3 保留许可与版权声明，并满足对应源代码的提供要求。历史 MIT 内容及第三方组件按各自许可处理。
>
> 作者免费提供本项目，不提供有偿代刷服务，也未授权任何人以作者名义开展收费业务。严禁冒充索尼官方、作者本人或授权服务商，或以这些身份宣传、收费和承诺保修。第三方收费行为由其自行负责。
>
> **开发基线与兼容范围**
>
> **本固件基于中国大陆国行 A7M4 机身及索尼原厂 FE 50mm F1.4 GM 镜头开发。非原厂镜头可能遇到未知的兼容性问题。**
>
> **由于 A7M4 存在不同生产批次及硬件差异，虽然大部分机身刷入后运行正常，但仍有小部分机身可能出现意想不到的异常或 Bug，包括但不限于菜单闪烁、取景器闪烁，以及其他用户未曾遇到过的特有问题。**
>
> 刷写或修改固件可能导致永久变砖、无法开机、反复重启、功能异常及照片、校准或配置丢失，也可能影响官方更新、保修或维修。接线错误可能损坏相机与电脑。写入成功及读回一致仍需通过实际启动和功能验证，恢复功能也可能无法救回相机。
>
> **任何写入前先备份自己的相机与重要数据。固件更新必须使用索尼原厂电池。** 写入期间保持稳定供电与连接，避免拔线、关机或移除存储卡。USB 插拔按工具明确提示执行。恢复本机应使用本机备份。
>
> **强烈建议在备妥可用的 Fastboot 工具、Multi 接口刷机线及 RP2040-Zero 启动桥后，再进行固件更新**，以便异常时进行维护与恢复。
>
> **安装方式建议**：优先推荐使用 **Android 手机端（免电脑、免驱动）**；若在 Windows 端遇到安装、驱动或 USB 连接问题，可借助 **AI Agent 模式**结合本项目文档、完整报错信息和运行日志进行排查与处理。
>
> **仅操作本人合法持有或已获明确授权的设备。** 请先理解操作流程并完成备份，自行承担设备损坏与维修风险。无法接受这些风险时请退出。

> [!TIP]
> **滤镜与音频下载**
>
> - **[α7 IV 滤镜库（M4 Color Lab）](https://erlla.github.io/sony-a7m4-custom-firmware/)** 与 **[R5 / M4 通用滤镜库（#m4）](https://hearts-ace.github.io/sony-a7r5-custom-firmware/#m4)** · 下载适用于 A7M4 的机身 JSON 滤镜（及 Lightroom XMP），查看滤镜误差与更新日期。
> - **[α7 IV 音频库](https://erlla.github.io/sony-a7m4-custom-firmware/sounds.html)** · 在线试听并下载自定义快门声和对焦声音（WAV）。

[English](README.en.md) · 中文

**机型与安装基线为 Sony ILCE-7M4（A7 IV / A7M4）。首次安装前，固件版本须为索尼官方 V6.02；已安装旧版自定义固件的相机，见[从旧版自定义固件升级](no-fastboot-install/README.md#从旧版自定义固件升级)。**

**目前已有国行、港版、日版和加拿大版 A7M4 机身刷入成功的反馈。除国行外，其他地区版本不保证兼容性。**

提供免 Fastboot 安装方法、Fastboot 维护工具与固件功能修改源码。各方法的适用基线以对应文档中的文件哈希为准。

## 一、免 Fastboot 安装固件

使用普通 USB 数据线即可在手机或电脑端准备更新环境，再由相机从 SD 卡安装 `BODYDATA.DAT`，无需 Multi 刷机线、启动桥或 Fastboot。操作前相机须能正常开机并进入 `MENU → 设置 → USB → USB连接模式 → 海量存储器（MSC）`。按上手门槛由低到高，提供以下四种方式：

### 1. Android 手机端（推荐 · 免电脑 / 免驱动）

使用 [@xcsilent](https://github.com/xcsilent) 开发的开源工具 **[A7IV USB Toolbox（`v0.2-release`）](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)**，只需一根 **USB-C OTG 数据线**即可在安卓手机上直接操作，**无需电脑、无需手机 Root、也无需折腾 Windows USB 驱动**。

- **核心能力**：支持将 `cnflasha1` / `nflasha2` 高速直写备份到相机副卡 `A7IV_BACKUP/`（自动校验 `.sha256`）或流式读回手机；支持修改更新器校验器 / 签名公钥（`/dev/cnflasha1`，首次自动保存不可覆盖原备份，支持免签 + 跨版本 4 点补丁与一键还原）及固件报告版本号（`/setting/updater/dat4`）。
- **简要步骤**：
  1. 从本项目 [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases) 下载适用的 `BODYDATA.DAT`，放入**卡槽 1 存储卡根目录**。
  2. 在安卓手机上安装 **[A7IV-USB-Tool-v0.2-release.apk](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)**，将相机设为 **USB 海量存储模式（MSC）**并通过 USB-C OTG 线连接手机。
  3. 先在工具中完成 `cnflasha1` 与 `nflasha2` 分区备份，再按提示执行更新器补丁（按 [v0.1.6 发布说明](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.6)，从官方 `6.02` 安装时还要先把版本号改为 `6.00`）。
  4. 按提示断开 USB，在相机「版本／软件更新」中执行安装并等待相机自动重启。

**[APK 下载与发布说明](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)** · [Android 工具源码](https://github.com/xcsilent/a7iv-video-extensions/tree/main/tools/a7iv_android_tool)

### 2. Windows 桌面端（M4 相机工具 1.04）

适用于 Windows 10 / 11（x64）桌面环境，1.04 内置 18 KB 预编译常驻相机工作器（免运行时编译，体积约 60 MiB），采用原生 SetupAPI 驱动管理（无计划任务，支持同一电脑逐台操作多台 M4），并将流程解耦为 **进入服务模式 → 备份（USB 流式） / 刷写（1.改版本号 → 2.免签） → 恢复 USB**，无 10 分钟倒计时限制：

1. 将适用的 `BODYDATA.DAT` 放入**卡槽 1 存储卡根目录**。
2. 相机设为 USB 海量存储模式（MSC）并直连电脑（一次仅连 1 台），打开 `M4相机工具.exe` 点击顶部 **「进入服务模式」**（按需确认一次 UAC 授权，保持在线无需反复切驱动）。
3. （可选）在 **「备份」** 页通过 USB 流式备份关键分区；随后在 **「刷写」** 页依次执行 **第一步：修改版本号（6.00）** 与 **第二步：写入免签补丁**（自动完整备份原厂 `p1` 并完成独立全读校验）。
4. 点击顶部 **「恢复 USB」** 还原普通存储连接，拔线并**重启相机一次**（刷新显示为 `6.00`），进入相机「设置 → 设置选项 → 版本 → 软件更新」手动完成安装。

**[安装指南](no-fastboot-install/README.md)** · [软件说明（1.04）](no-fastboot-install/TOOL-1.0.0.md) · [软件源码与构建](no-fastboot-install/software/README.md) · [原理与修改位置](no-fastboot-install/IMPLEMENTATION.md)

### 3. macOS 端（Apple Silicon 原生移植版）

使用社区开发者 [@Sumu559](https://github.com/Sumu559) 移植的 **[sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)**，已在 A7M4 实机完成全流程验证。**仅支持 Apple Silicon（M1/M2/M3 等 arm64）Mac**，不支持 Intel Mac。

- **特点**：完整保留本项目的 USB 认证、p1 完整备份、补丁写入、写后独立回读与菜单准备协议核心，底层改用 macOS `libusb` 直连相机，无需替换驱动。
- **简要步骤**：
  1. 将适用的 `BODYDATA.DAT` 放入**卡槽 1 存储卡根目录**；前往 **[sony-a7m4-tool-mac Releases](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest)** 下载压缩包并解压。
  2. 首次双击 **`install.command`** 自动配置本地环境（需联网，约 1–3 分钟；如遇 macOS 安全拦截，可右键打开或执行 `xattr -cr <解压目录>`）。
  3. 相机以 USB 海量存储模式连接 Mac，双击 **`启动.command`**（终端中需输入开机密码以 `sudo` 接管系统内核占用的相机 USB 接口；建议先运行 `诊断连接.command` 核验连接），按界面提示写入补丁并在相机端完成更新。

**[macOS 工具仓库与说明](https://github.com/Sumu559/sony-a7m4-tool-mac)** · [最新版本下载](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest)

### 4. AI Agent 模式（Windows 自动化辅助 · 1.04）

适合希望由 AI 逐步引导安装，或在 Windows 端遇到驱动/USB 连接问题时自动排查日志的用户。

**模型建议：使用 [DeepSeek V4.1 Flash](https://api-docs.deepseek.com/news/news261017/)，或推理、代码与工具调用能力不低于该级别的大模型；Agent 还须具备联网、本机文件访问和命令执行能力。**

把下面整段复制给能够联网、访问本机文件并执行命令的本地 AI Agent。它会下载正式工具、逐步提示操作，也支持单独恢复普通 USB。

```text
请先提醒我：建议使用 DeepSeek V4.1 Flash 或能力相当及以上的大模型，且 Agent 须支持联网、本机文件访问和命令执行。

请完整阅读并遵循项目最新的 Agent 操作说明：
https://github.com/Erlla/sony-a7m4-custom-firmware/blob/main/no-fastboot-install/agent/PROMPT.zh-CN.md

请帮助我操作 Sony A7M4。若我尚未说明目的，先询问本次是“安装固件”还是“仅恢复普通 USB”，然后执行对应流程。

安装固件时，请先询问我是否需要下载最新适用的魔改固件（BODYDATA.DAT），等待我选择后再下载。下载后告诉我文件位置和存储卡放置方法；LUT 和音频文件不再随 Release 打包提供，请告知我自行下载网址（LUT：https://hearts-ace.github.io/sony-a7r5-custom-firmware/#m4 与 https://erlla.github.io/sony-a7m4-custom-firmware/ ；音频：https://erlla.github.io/sony-a7m4-custom-firmware/sounds.html ）及存储卡放置目录；安装完成后按实际固件版本介绍功能用法。

安装准备时，请提示我进入相机 MENU → 设置 → USB → USB连接模式，设为“海量存储器（MSC）”，然后连接电脑，等待我确认设置和连接完成。

全程用简短中文说明当前进度和我需要做什么。实际写入补丁前等待我明确同意；需要系统授权、拔插 USB 或重启时，明确说明具体操作并等待回复。

出现问题时，请主动结合本轮日志、对应构建源码和历史问题排查，修复可验证的主机端问题并复查。确认旧任务已结束且未开始设备操作后，可保留原记录、归档失效状态并生成新的尝试；补丁已经完成时继续后续步骤。记录每次尝试的依据与结果，持续推进到完成或明确的具体阻塞。仅恢复 USB 时使用独立恢复流程。
```

**[Agent 使用入口](no-fastboot-install/agent/README.md)** · [完整操作提示词](no-fastboot-install/agent/PROMPT.zh-CN.md) · [正式运行包（1.04）](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/M4%E7%9B%B8%E6%9C%BA%E5%B7%A5%E5%85%B7-v0.1.4) · [Agent 源码](no-fastboot-install/software/README.md)

---

固件安装包（`BODYDATA.DAT`）和 Windows 版 M4 相机工具请前往 [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases) 下载，两者可能在不同的 Release 中，工具 Release 名称里的版本号也不代表固件版本。Fastboot 工具包 `A7M4-Fastboot-Windows-x64.zip` 目前附在 [v0.1.1](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.1)。各端工具均不会自动校验存储卡上的固件包内容，请务必核对文件来源、SHA-256 与安装前置条件。

<a id="二修改方法"></a>

## 二、新增功能

> [!NOTE]
> 以下为本项目面向 Sony ILCE-7M4（A7 IV）整理的 **38 项固件新增功能与扩展**，按使用场景分类排列。详细参数、使用方法与源码见各功能独立文档。
> 若需走 Fastboot 底层维护/救砖路线（需 **Multi 接口刷机线 + RP2040-Zero 启动桥**，普通 USB 线不可替代），请先完成[接线](docs/wiring.md)、[环境配置](docs/setup.md)与本机备份；更易焊接的 PCB 方案见 [Sony-Fastboot 工具板](https://oshwhub.com/erlla/project_qivjuwle?jlc_vid=QwIMXwUAR1VfBAEET1VYV1EER1VfBQZfQgVbBFUFT1YxVlNfQVBZVFJXT1lbVTtWKAkaExQVTU5BCBcOAAkbBUoFGAxRDQlbHxQMSQMF)。

### 🎬 视频拍摄与录制增强

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **机内 RAW 视频录制（CinemaDNG & `.SRAW`）** | 原生菜单提供两档格式：**12-bit 无压缩 CinemaDNG**（`2.3K 16:9` 24–60p、`3.5K 3:2 片门全开` 24–50p，可直接导入达芬奇剪辑）与 **硬件压缩 `.SRAW`**（覆盖 `2.3K` 至 `7K 3:2 片门全开` 共 6 档分辨率，含 `3.5K 60p`，附 PC 多核转码工具 `sraw_to_cdng.py`）。文件写入卡根目录 `SONY_RAW/`，同步录制高音质时间码 `.WAV` 音频与 2000 Hz 陀螺仪防抖数据（支持 Gyroflow），准确记录各白平衡模式色温与偏移，录制防撕裂与防自动关机；**录完自动在相册生成预览图卡片（左侧清晰展示分辨率、帧率、时长与色温），回放中删除该预览图会自动联动删除对应 RAW 文件夹**；支持添加到「我的菜单」，关闭 RAW 后自动还原开录前的视频格式。 | [查看指南](methods/23-internal-raw-video-cinemadng-sraw/README.md) |
| **OpenGate 3:2 片门全开** | 原厂菜单直选 **4K（`3840×2560` 24/25p）**、**5.7K（`5760×3840` 24/25p）** 与 **3.5K（`3456×2304` 24–60p，支持 H.264/H.265 全码率与 S&Q 升格）**；支持即使在 S35 裁切下也直接切回全画幅自定义格式、普通视频与 S&Q 帧率码率独立记忆、机身 `MR1–3` 与卡槽 `M1–4` 记忆召回，并修复视频/S&Q 切换色彩异常与 5.7K 相册回放保护。 | [查看指南](methods/11-open-gate/README.md) |
| **无裁切全画幅 4K 60P / 50P** | 待机与录制全程无裁切全画幅输出（新增 `XAVC S / HS 4K FF` 共 10 档码率，支持 **S&Q 60p/50p** 及 **拍照模式下直接按录像键录制 4K FF**）；支持 Log 拍摄录制原始灰片同时屏幕挂载 LUT 监看、原生 720p/1080p 代理录制、慢快门稳定保护与自动坏点校正。 | [查看指南](methods/12-uncropped-4k60-ff/README.md) |
| **5.8K 超采 PAL 50P 视频** | 在 PAL 50P 下新增 `XAVC HS 5.8K→4K` 与 `XAVC S-I 5.8K→HD`（全帧内编码）两档超采样格式，画质更锐利，完整支持代理录制与机内原生回放。 | [查看指南](methods/17-oversampled-58k-pal50p/README.md) |
| **3.2K 100p 高帧率视频（含陀螺仪防抖数据）** | 在 PAL 制式下新增 `XAVC HS 3.2K 100p`（`3200×1792`，约 1.1× 轻微裁切，10-bit 4:2:0 / 4:2:2 HEVC），完整记录 100p 陀螺仪防抖元数据（支持 Gyroflow 与索尼 Catalyst），支持拍照模式直录、100p 精确快门角度，并在 BIG6 主屏幕显示 `1.1x` 画幅角标。 | [查看指南](methods/35-32k-100p/README.md) |
| **S35 4K 3:2 片门全开视频（PAL 50p）** | 在 PAL 50p 下新增 `XAVC HS S35 4K 3:2`（`3840×2560` Super 35 真 3:2 片门全开，10-bit 4:2:0 / 4:2:2 HEVC），兼顾 50p 升格与横竖屏二次构图；支持模式记忆无闪烁直切、拍照模式直录、3:2 正确比例元数据及 BIG6 `S35` 角标。 | [查看指南](methods/36-s35-4k32/README.md) |
| **3.5K 超采全画幅 1080P** | 新增全画幅 3.5K 超采 `XAVC S / HS 3.5K→HD`（24–60p，10-bit 4:2:2，支持 **S&Q 60p/50p**），画质显著优于原生 1080P；支持拍照模式预选、普通视频与 S&Q 独立记忆、代理录制、原生回放与专属 `XAVC HS HD` 相册角标。 | [查看指南](methods/15-oversampled-35k-1080p/README.md) |
| **3.5mm 麦口一键 LTC 时间码同步** | 在 `拍摄 → TC/UB` 新增「3.5mm LTC 同步」，插入专业时间码器或用普通 3.5mm 音频线连接电脑（附零依赖 Windows 时间码发生器）即可一键同步多机位时间码（支持 23.976–30 fps 含丢帧/不丢帧及 50p/60p）；同步时自动临时调整音频输入并完整还原，待机零耗电，并支持 **S&Q 切回普通视频时自动追补流逝的自由运行时间码**（RAW 开/关均适用）。 | [查看指南](methods/30-ltc-timecode-jam-sync/README.md) |
| **USB-C 外置固态硬盘录制** | 启用机身 **USB-C 10 Gbps** 接口直连外置移动固态硬盘，可任选接管插槽 1 或插槽 2 直接拍摄照片、高码率视频与 RAW 视频（另一物理卡槽正常可用）；菜单内实时显示硬盘型号与连接速率，支持高速多流传输、意外拔盘数据保护、关机自动安全落盘，关闭后无缝恢复普通电脑 USB 读卡。 | [查看指南](methods/19-usb-ssd-recording/README.md) |
| **解除视频 SD 卡速限制** | 解除原厂、自定义与 S&Q 全视频格式对存储卡速度等级的强制拦截，同时完整保留无卡、写保护、卡满与未格式化安全检测。 | [查看指南](methods/14-bypass-media-speed-check/README.md) |
| **快门角度（电影机精确曝光）** | 在视频模式下解锁 FX3 同款「快门模式（速度 / 角度）」与「快门角度（`360°`–`5.6°` 共 19 档）」，支持拨盘直调并按帧率精确曝光（如 `180°` 在 24p 自动为 `1/48 s`、60p 为 `1/120 s`），切换帧率自动重算；静态拍照与 P/A 档保持原厂快门。 | [查看指南](methods/31-shutter-angle/README.md) |
| **BIG6 主屏幕** | 在视频模式下解锁 FX3 同款电影机 **BIG6 主屏幕**（六个大号常用参数卡片，直接调用原厂调节界面），可通过自定义按键 `HOME` 或取景画面向下滑动呼出、向上滑动关闭，并准确显示当前画幅角标（`FF` / `OG` / `1.2x` / `1.1x` / `S35`）。 | [查看指南](methods/32-big6-home/README.md) |
| **多比例画幅参考线** | 将「宽高比标记」升级为 15 种比例可独立开关并**同时叠加显示**（如同时显示 `16:9` 与 `9:16`，一次拍摄兼顾横竖屏构图），关闭中心标记、安全区域与参考框时最多可同时显示 10 组，设置独立保存不干扰原厂参数。 | [查看指南](methods/33-frame-guides/README.md) |

### 🎨 色彩、LUT 与画面显示

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **自定义创意外观（自定义滤镜）** | 支持从卡内 `CLOOK/` 或原厂目录导入 16 组自定义 JSON 滤镜，紧邻原厂创意外观排列；支持触摸编号栏、8 项色彩微调与强度控制、Fn 菜单、拍照四转盘直调、自动检视色彩一致；开启 PP 或 Log 时自动置灰并弹出原厂提示。 | [查看指南](methods/08-custom-lut/README.md) |
| **原生 3D-LUT（Log 拍摄与监看）** | 激活机身原生 3D-LUT 支持，可从卡根目录 `LUT/` 或原厂目录导入 16 组 `.cube` 文件；支持 Log 拍摄时录灰片同时屏幕挂载 LUT 监看（含 4K FF）、`PPLUT1–4` 机内直出烘焙，并修复画面轻微偏色问题。 | [查看指南](methods/16-native-3d-lut/README.md) |
| **Cine EI / Cine EI Quick（双原生基准 ISO）** | 解锁电影机式 **`Cine EI`** 与 **`Cine EI Quick`** 模式，录制端锁定 **ISO 800 / 3200 双原生基准** 以获得最佳动态范围与纯净度，监看端实时按曝光指数（EI）预览明暗变化，不把监看增益误烤进素材。 | [查看指南](methods/34-cine-ei/README.md) |
| **机内原生自定义 Log（ARRI / RED / V-Log / F-Log2 / F-Log2 C）** | 在 `Log 拍摄设置 → 色域` 中新增 **5 档专业电影机 Log 色彩空间**：**`ARRI LogC3 / AWG3`**、**`RED Log3G10 / RWG`**、**`V-Log / V-Gamut`**、**`F-Log2 / F-Gamut`** 与 **`F-Log2 C / F-Gamut C`**（基准 ISO 800），机内直接输出对应 Log 曲线与色域，支持模式记忆独立保存，并与相册 3D-LUT 回放自动联动。 | [查看指南](methods/25-arri-red-custom-log/README.md) |
| **相册视频回放实时 3D-LUT** | 在机内相册回放 S-Log3 及上述 5 档自定义 Log 视频时，自动实时套用嵌入 LUT、同目录 `.cube` 或当前所选 LUT 预览还原色彩，支持回放中热切换与冷开机直进相册；静态照片与非 Log 视频完全不受影响。 | [查看指南](methods/21-album-playback-3d-lut/README.md) |
| **副厂镜头白平衡矫正（`LENSWB.BIN`）** | 在「镜头补偿」中新增「副厂矫正」开关，自动读取卡根目录 `LENSWB.BIN` 配置文件，根据当前安装的副厂镜头型号实时矫正镜头偏色，更换镜头时自动识别切换或恢复原厂白平衡。 | [查看指南](methods/27-third-party-lens-wb/README.md) |
| **FL2 / FL3 创意外观移植** | 移植索尼 FX2 的 FL2、FL3 创意外观及色彩配置，拍摄的 RAW 文件保留对应备选风格，导入 Sony Imaging Edge Edit 可直接重选。 | [查看指南](methods/03-fl2-fl3/README.md) |
| **白平衡优先优化** | 沿用原厂自动白平衡优先选项，微调色彩倾向：氛围优先 `−1`、标准 `0`、白色优先 `97`。 | [查看指南](methods/10-awb-priority/README.md) |
| **机内 LCD 屏幕校色** | 仅校准机身 LCD 屏幕色彩（EVF 保持原厂且不改写机身出厂校准数据），内置流畅的实拍对比调色界面与滑块，支持色温、RGB 增益、色彩微调与 SD 卡配置导入导出，随时可一键恢复出厂色彩。 | [查看指南](methods/18-display-color-calibration/README.md) |
| **实时曝光波形图与直方图水平仪** | 在 `设置 → 显示选项` 新增「波形图显示」与「直方图水平线」开关：取景时实时显示曝光波形图（适配全部 10 种拍照比例、OpenGate 3:2、横竖屏与翻转屏，**可自定义四角位置、1×/1.5×/2× 大小与线条平滑**，相册保持原厂直方图），并支持在直方图/波形图界面（含录像中）同时叠加原厂双轴电子水平仪。 | [查看指南](methods/20-exposure-waveform-v2/README.md) |

### 📸 静态拍摄、对焦、声音与菜单交互

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **AI 主体识别扩展（自定义 `.afm` 对焦模型）** | 扩展机身内置硬件识别引擎，**将 `.afm` 对焦模型放入存储卡根目录 `/AFM/`（CFexpress Type A 与 SD 卡通用）** 即可在「管理识别模型」中导入并热切换更多主体识别类别；无缝融入原厂被摄体选择、切换勾选框、自定义键/触控循环及 Fn/取景器动态图标，兼容「我的菜单」，不影响原厂人/动物/鸟类识别。 | [查看指南](methods/37-sa07-ai-subject-recognition/README.md) |
| **高速连拍（全画幅 20 张/秒、APS-C 30 张/秒）** | 在 `拍摄 → 拍摄模式` 新增「高速连拍」开关，利用传感器出厂 12-bit 读出模式（不超频）在电子快门 `Hi+` 下解锁 **全画幅 20 fps / APS-C 30 fps** 连拍，支持压缩 RAW、无损压缩 S/M/L 与纯 JPEG；连接手机 App 或电脑远控时自动暂退，断开后恢复。 | [查看指南](methods/22-high-speed-burst-20-30fps/README.md) |
| **高速电子快门（最高 1/25600 秒）** | 无需额外开关：静态电子快门/静音拍摄下，JPEG、HEIF、压缩 RAW 与无损压缩 RAW 的快门速度直接解锁至 **`1/25600 秒`**（快于 `1/12800 秒` 自动切换 12-bit 读出），未压缩 RAW 保持 14-bit 并解锁至 **`1/10000 秒`**；机械/前帘快门与视频模式保持原厂 `1/8000 秒`。 | [查看指南](methods/29-fast-electronic-shutter/README.md) |
| **机内多重曝光与全屏取景重影辅助** | 在 `拍摄 → 拍摄模式` 与 **静态 Fn 快捷菜单** 新增「多重曝光」，提供 **平均 / 亮部 / 暗部 / 叠加** 4 种混合模式（支持单张拍摄 + JPEG / RAW+JPEG，保留两张原图并新生成合成 JPEG）；拍完第一张后取景器与屏幕自动叠加全屏半透明重影辅助对齐构图（参数与对焦框清晰置顶），支持顶部非阻塞合成进度提示，以及**相册单张回放长按删除键手动双张合成**。 | [查看指南](methods/26-double-exposure/README.md) |
| **机械 / 电子前帘 B 门定时器（2–900 秒）** | 在 `拍摄 → 拍摄模式` 解锁原厂「BULB 定时器设置」（`2–900 秒`，免快门线），单次轻按快门即可定时长曝光并自动结束，曝光途中再次按快门可随时提前停止；完整支持准确 EXIF 与长曝光降噪，自动与静音/电子快门/连拍/多重曝光互斥。 | [查看指南](methods/28-bulb-timer/README.md) |
| **自定义纵横比** | 新增 **`17:6`、`65:24`、`5:4`、`7:6`、`21:9`、`2.35:1`** 六种画幅比例及对应菜单/Fn 图标；JPEG / HEIF 按比例输出成片，RAW 完整保留原始画幅，自动检视与相册放大保持正确比例，并修复自定义比例照片机内相册剪裁异常（Issue #144）。 | [查看指南](methods/07-custom-aspect-ratios/README.md) |
| **自定义快门与对焦声音** | 支持从卡根目录 `SOUND/` 或原厂目录导入自定义 WAV 音频，机械与电子快门均可发声；快门声与对焦声独立选择音频和音量，支持自定义键、Fn 菜单快捷切换及连拍同步触发。 | [查看指南](methods/06-custom-sounds/README.md) |
| **去除常用提示弹窗** | 屏蔽开机「运行于 NTSC / PAL」提示弹窗与 H.265 `4:2:2 10bit` 播放环境提示弹窗，减少日常操作打断（支持单独或合并启用）。 | [查看指南](methods/13-suppress-ntsc-pal-popup/README.md) |

### 🔋 硬件兼容与附件扩展

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **副厂电池兼容** | 正常显示电池剩余百分比并取消副厂电池警告弹窗，完整保留充电与温度保护（注意：刷写固件更新仍须使用原厂电池）。 | [查看指南](methods/04-third-party-battery/README.md) |
| **镜头 AF 能力过滤** | 保留副厂镜头上报的兼容能力与速度参数（不承诺额外对焦提速）。 | [查看指南](methods/05-third-party-lens-af/README.md) |

### 🛠️ 固件签名、调试与系统维护

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **SD 更新救砖** | 在无法正常开机时通过 Fastboot 触发机内 SD 卡恢复更新，保留同机设置。 | [查看指南](methods/00-sd-recovery/README.md) |
| **自定义更新签名（去验签补丁）** | 替换更新公钥并调整校验逻辑以支持自签固件包；配套 `BODYDATA.DAT` 离线补丁与深度校验工具。 | [查看指南](methods/01-custom-signing/README.md) |
| **固件版本显示** | 自定义相机显示的固件版本号，便于跨版本升级或回退测试。 | [查看指南](methods/02-firmware-version/README.md) |
| **Shell / SSH 调试终端** | 为开发者提供网络 Telnet、USB Shell、SSH / SFTP（带内存上限保护）与串口调试入口；正式精简包默认不启用。 | [查看指南](methods/09-shell-access/README.md) |
| **待机功耗优化** | 将自定义后台任务、波形图、USB 硬盘监听及闲置远控轮询全部改为事件按需唤醒或低频待机，在不影响操作响应的前提下降低待机发热与耗电。 | [查看指南](methods/24-standby-power-optimization/README.md) |

### 文档导航

| 要做什么 | 入口 |
|---|---|
| 准备刷机线与主机环境 | [接线说明](docs/wiring.md) · [环境与外部资源](docs/setup.md) |
| 备份、恢复与日常维护 | [进阶维护入口](advanced/) · [SD 更新救砖](methods/00-sd-recovery/README.md) |
| 组合功能与迁移安装 | [自定义 LUT 集成](methods/08-custom-lut/INTEGRATION.md) · [FL2 / FL3 的 SD 迁移](methods/03-fl2-fl3/sd-colour-preservation.md) |
| 查看界面与示例文件 | [LUT 界面](methods/08-custom-lut/README.md#实机界面) · [声音与示例音频](examples/custom-sounds/README.md) · [纵横比说明](methods/07-custom-aspect-ratios/README.md) |
| 训练与评估自定义滤镜 | [AI Agent 训练方法](docs/custom-lut-training/AGENT_TRAINING.md) · [当前15款滤镜误差报告](docs/custom-lut-training/README.md) |
| 训练自定义 AI 对焦模型 | [SA07 对焦模型训练方法](sa07-af-training/README.md) · [5 类重训与对比报告](sa07-af-training/EVALUATION.md) |
| 查阅技术资料 | [色彩对比报告](docs/fl23-colour-comparison-20261018/README.md) · [验证说明](docs/validation.md) · [参考清单](REFERENCES.md) |
| 参与开发 | [贡献指南](CONTRIBUTING.md) · [第三方说明](THIRD_PARTY_NOTICES.md) |

### Fastboot 工具入口

相机端启动文件、RP2040 UF2、对应源码资料及进入／退出／维护／一键救砖脚本见 **[Fastboot 维护工具](fastboot/README.md)**。运行 `python tools/build_fastboot_release.py --output output/A7M4-Fastboot.zip` 可生成独立上传 Release 的压缩包。

**Windows x64 便携版自带 Python、依赖库、Fastboot、SquashFS 工具和 WinUSB 安装器，完整解压后直接运行 BAT。** 新电脑首次安装驱动需管理员授权，并按[驱动说明](fastboot/README.md#便携版)载入 Fastboot 预设。便携版构建器为 `tools/build_fastboot_portable.py`；运行时和工具只进入 Release ZIP。

支持完整备份、版本查看与设置、自签更新器构建、同机备份恢复和恢复官方验签。环境要求：**Windows 10 / 11、Python 3.11+**。

克隆仓库后，运行 `setup.bat` 安装依赖，再运行 `advanced/进阶维护菜单.bat`。外部工具与驱动按[环境说明](docs/setup.md)准备。

<details>
<summary>命令行安装与启动</summary>

```powershell
py -3 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -e .
# 纯模拟，不操作相机
.\.venv\Scripts\python.exe -m a7m4 --demo maintain
# 检查本地资源
.\.venv\Scripts\python.exe -m a7m4 doctor
# 实机维护：先进入 Fastboot 并完整备份
.\.venv\Scripts\python.exe -m a7m4 maintain
```

已进入 Fastboot 时可用 `maintain --already-fastboot`，仍需完成备份与写入计划确认。

</details>

<a id="先读风险与备份要求"></a>

<details>
<summary>备份范围与恢复条件</summary>

- 保存本机全部 eMMC 分区、boot0 / boot1、分区表和 SHA-256，另存离线副本；涉及 FL2 / FL3 时另行备份物理 CP NOR。
- 常规维护要求本次连接的完整 eMMC 分区备份，写后完整读回校验。范围为 payload 提供的分区，不包括独立 CP NOR、其他 MCU 或全部硬件状态。
- 救砖入口的六分区备份、免 Fastboot 工具的 p1 备份均不等于完整 eMMC / NOR 备份。SD 救砖要求已进入 Fastboot 且更新器匹配支持的布局。
- 备份不保证所有故障均可恢复。固定地址补丁只能用于对应基线，不能按相近版本号套用。

</details>

## 三、LUT 与 SA07 AI 对焦训练方法

### 1. 自定义 LUT 滤镜训练

支持将不同来源的色彩 LUT 或全局调色配方拟合为 A7M4 自定义滤镜。在调色软件中打开提供的索尼大色卡 ARW，应用目标效果，导出原布局的 16 位 sRGB TIFF，再交给 AI Agent 使用 M4 模型训练并输出相机可导入的 JSON。训练在电脑中迭代，复现程度由拟合误差与最终拍摄效果评估。

**[训练入口、代码与素材](training/README.md)** · [AI Agent 执行指南](docs/custom-lut-training/AGENT_TRAINING.md) · [M4 模型说明](training/MODEL.md) · [大色卡与自定义目标](training/DATASETS.md)

模型与大色卡作为独立训练素材附件提供；Sony 参考文件由使用者自行取得。模型复现误差、滤镜匹配误差及实机验收分别记录。[已有训练评估](docs/custom-lut-training/README.md)保留其原始数据范围与时间，不作为新用户的精度保证。

### 2. SA07 自定义 AI 主体对焦模型训练（`.afm`）

面向[方法 37（SA07 硬件字典 AI 主体识别扩展）](methods/37-sa07-ai-subject-recognition/README.md)提供离线 `SA_AED2_SA07 v2` 双字典 QAT 训练、零泄漏多源数据构建、纯 `int64` 零溢出/零饱和门禁、定制 `70×60` AFMI 图标生成与 `.afm` 自动打包工具链，已完成 **汽车、飞机、火车、摩托、昆虫** 5 类主体重训并与上游基线完成同测对比。

**[SA07 训练入口与 SOP](sa07-af-training/README.md)** · [v2 算法设计](sa07-af-training/v2/design_v2.md) · [数据集契约](sa07-af-training/v2/schema.md) · [5 类重训与对比报告](sa07-af-training/EVALUATION.md)

本仓库仅公开开源训练源码与验证门禁，不附带索尼官方 `sabin` 字典、公开数据集图片或训练好的 `.afm` 权重文件。

## 声明与许可

本项目为社区研究，与索尼公司无隶属关系。主要补丁基于 **A7M4 官方 6.02**，FL2 / FL3 色彩数据供体为 **FX2 1.01**；具体适用文件见各方法说明。

维护者明确授权发布自己此前使用的 [RSA 密钥对](keys/published/README.md)。**私钥已公开，任何人都能用它签名；使用此公钥的更新器不再能通过签名辨认发布者。** 请自行审核包内容；如需独立信任身份，生成自己的密钥并离线保存私钥。

本仓库公开原创主机源码、补丁配方、说明、指定公开密钥，以及用户授权公开的[三个 WAV 参考音频](examples/custom-sounds/README.md)。索尼固件、供体曲线/矩阵、个人校准、机身备份和外部驱动应由使用者自行取得。第三方内容依其原许可，见 [第三方说明](THIRD_PARTY_NOTICES.md)。启动文件及对应历史源码单独列明[来源与许可范围](fastboot/SOURCES.md)。

本项目原创内容自本次许可变更起采用 **GNU General Public License v3.0 only（GPL-3.0-only）**。允许商业和非商业使用、修改及分发。分发适用程序或其修改版本时，应按 GPLv3 保留版权及许可声明、标明修改，并满足对应源代码的提供要求。具体权利、义务及免责条款以英文协议原文为准。[完整许可](LICENSE)

截至提交 `468043977f9ca5fd0bf03b2002f6e40f35cbf667` 已按 MIT 发布的代码、文档及贡献继续享有原许可授予的权利，包括商业使用权。后续新增原创内容及修改按 GPLv3 授权。[历史 MIT 许可](LICENSE-MIT-LEGACY)


## 致谢

感谢以下项目公开研究成果，为本项目提供参考：

| 项目 | 参考内容 |
|---|---|
| [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools) | 免 Fastboot 安装方案的研究与实现思路。 |
| [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE) | 串行启动、RP2040 桥、Fastboot payload 与 eMMC 访问。 |
| [QAQLeonard/a7c2-fl23-research](https://github.com/QAQLeonard/a7c2-fl23-research) | FL2 / FL3 参数与安装研究。 |
| [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) | 原生色彩参数、网格生命周期、LUT 拟合思路与合成大色卡参考，以及**实时曝光波形图 V2 与「显示选项」直方图水平线叠加开关**（方法 20）和**副厂镜头白平衡矫正 `LENSWB.BIN` / `LensWB-Studio.html`**（方法 27）架构与协议移植来源；特别感谢项目作者 **Hearts-Ace 对训练方法与功能研究的大力支持**。 |
| [Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay) | 机内多重曝光与全屏实时取景重影辅助（方法 26）交互思路与体验设计参考。 |
| [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | Sony Edit 的 RAW 显影算子与创意外观矩阵/Gamma 实现，为 M4 电脑模型的原生处理前段提供运算基础。 |
| [ArcaneLantern/a7iv-open-gate-test](https://github.com/ArcaneLantern/a7iv-open-gate-test/tree/2f2a02190808797a01b31a27d5eb17cfea3d4820) | A7 IV 3:2 片门全开（OpenGate）早期测试、传感器读出与视频管线实验参考。 |
| [leogenot/sony-a7m4-custom-firmware-open-gate](https://github.com/leogenot/sony-a7m4-custom-firmware-open-gate) | A7 IV OpenGate 自定义固件设计、传感器/编码参数表差分与原生菜单集成参考。 |
| [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) | 移植 A7 IV 原生 17³ VFX MLUT 3D-LUT（Log 拍摄、用户 LUT 管理、监看分离与 `PPLUT1–4` 直出）、**Cine EI / Cine EI Quick 双原生基准 ISO 800/3200（方法 34）**、传感器 `0x0882` 5.8K 超采 PAL 50P、**`0x5220` 3.2K 100p 含 100p LMB 陀螺仪/RTMD 半槽拆分（方法 35）**、**`0x0822` S35 4K 3:2 PAL 50p（方法 36）**、**SA07 硬件字典 AI 主体识别插件 `libaf.so`（Apache-2.0，方法 37）**、**`.SRAW v3` 容器格式兼容与 PC 端 RDC6 转码器参考（Apache-2.0，方法 23）**，以及推荐使用的免电脑免 Root **Android USB-C OTG 工具箱（`A7IV USB Toolbox`）**。 |
| [Sumu559/sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac) | M4 相机工具的 Apple Silicon macOS 原生移植版（基于 `libusb` 直连，实机验证通过）。 |
| [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) | 机内 LCD 屏幕校色可视化调色工作台（方法 18）的界面布局与交互设计参考。 |
| [DavidBuchanan314/fwtool.py](https://github.com/DavidBuchanan314/fwtool.py/tree/a7iv) 与 [ma1co/fwtool.py](https://github.com/ma1co/fwtool.py) | 固件容器格式与解包方法。 |
| [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) | 索尼相机协议与固件研究。 |
| [q19032/Sony-firmware-unpacker](https://github.com/q19032/Sony-firmware-unpacker) | 固件解密与密钥推导研究。 |
| [DavidBuchanan314/Sony-ILCE-7M4-Linux](https://github.com/DavidBuchanan314/Sony-ILCE-7M4-Linux) | 平台 Linux 参考源码。 |

同时感谢所使用的开源工具与依赖。完整归属、用途及许可见[参考清单](REFERENCES.md)与[第三方说明](THIRD_PARTY_NOTICES.md)。

## 参与贡献

欢迎通过 Issue 或 Pull Request 提交问题与改进。新增基线请附输入哈希、地址映射与修改依据；请勿提交个人私钥、机身校准、备份或完整固件。详见[贡献指南](CONTRIBUTING.md)。

## 开发者交流 / Community

欢迎对索尼相机逆向感兴趣的开发者加入 Discord 频道交流排查经验。

**注：本群仅面向开发者技术讨论，不解决刷机时出现的问题、不提供一键刷机包或代刷服务**

[![加入 Discord 开发者交流群](https://img.shields.io/badge/Discord-Join%20Dev%20Chat-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/qj3AsyYvPx)
