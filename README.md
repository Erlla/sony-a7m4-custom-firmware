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
> 以下为本项目面向 Sony ILCE-7M4（A7 IV）整理的 **38 项固件新增功能与底层扩展**，按使用场景分类排列。各功能源码与安装方式在独立文档中分别说明，组合集成请查看对应文档。
> 若需走 Fastboot 底层维护/救砖路线（需 **Multi 接口刷机线 + RP2040-Zero 启动桥**，普通 USB 线不可替代），请先完成[接线](docs/wiring.md)、[环境配置](docs/setup.md)与本机备份；更易焊接的 PCB 方案见 [Sony-Fastboot 工具板](https://oshwhub.com/erlla/project_qivjuwle?jlc_vid=QwIMXwUAR1VfBAEET1VYV1EER1VfBQZfQgVbBFUFT1YxVlNfQVBZVFJXT1lbVTtWKAkaExQVTU5BCBcOAAkbBUoFGAxRDQlbHxQMSQMF)。

### 🎬 视频拍摄与录制增强

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **机内 RAW 视频录制（CinemaDNG & `.SRAW v3`）** | 原生 4 行菜单支持两档压缩：**12-bit 无压缩 CinemaDNG**（`2.3K 16:9` 24–60p / `3.5K OG 3:2` 24/25/30/50p，直导 DaVinci Resolve）与 **Sony 硬件 RDC6 `.SRAW v3`**（`2.3K–7K 3:2 OG` 全 6 档分辨率，含 `3.5K OG 60p`，附多核 PC 转码器 `sraw_to_cdng.py`，格式兼容 `xcsilent/a7iv-video-extensions`）；支持 `X:/SONY_RAW/CDNGxxxx/` 根目录、Route B exFAT `QD=28` AIO / `UPIN` 异步 DNG + `O(1)` `0x206` 建文件、全 16 种白平衡色温/AB/GM 元数据、1-VD `Pre-DMA 1500 us` 防撕裂、2 MiB RU 对齐 BWF `.WAV`、2000 Hz Gyroflow `.gcsv`、APO 防省电抑制、我的菜单 16B 修复、录制后 **1296×864 相册预览卡片及删缩略图联动删除对应 RAW 文件夹**，以及 RAW 开启锁定 `MID 34` 与关闭自动还原开录前 Movie/S&Q 格式。 | [查看指南](methods/23-internal-raw-video-cinemadng-sraw/README.md) |
| **OpenGate 3:2 片门全开** | 原厂菜单直切 **4K (`3840×2560` 24/25p)**、**5.7K (`5760×3840` 24/25p)** 与 **3.5K (`3456×2304` 24–60p H.264/H.265 全码率，支持 S&Q 60p/50p)**；支持 S35 裁切下直接切换至全画幅自定义格式、四核纯固件分支、统一硬件 DDX、独立普通视频/S&Q 帧率码率记忆与 `MR1–3`/卡槽 `M1–4` 记忆、Movie↔S&Q 色彩与 50% 分屏 LUT 修复、HD 50p 异常脱困、统一精简命名、`RemotePresenter` 静态 HEIF 保护与 5.7K 回放保护。 | [查看指南](methods/11-open-gate/README.md) |
| **无裁切全画幅 4K 60P / 50P** | 待机与录制统一 `0x5002`（`3504×2336`）全画幅读出（`XAVC S / HS 4K FF` 共 10 档码率，支持 **S&Q 60p/50p** 与 **拍照模式直录 4K FF**）；支持 Log 拍摄 S-Log3 录制与 `显示 LUT` 监看分离、5.8K 后切回 Gate 8 保真、原生 720p/1080p 真代理、慢快门保护与 DDX 坏点校正。 | [查看指南](methods/12-uncropped-4k60-ff/README.md) |
| **5.8K 超采 PAL 50P 视频** | 启用 `0x0882`（`5760×3240`）SplitEE 双 EE 管线（移植自 `xcsilent/a7iv-video-extensions`），在 PAL 50P 下新增 `XAVC HS 5.8K->4K` 与 `XAVC S-I 5.8K->HD`（All-Intra），支持代理与原生回放。 | [查看指南](methods/17-oversampled-58k-pal50p/README.md) |
| **3.2K 100p 高帧率视频（含 100p 陀螺仪 / RTMD）** | 激活 IMX710 `0x5220`（`3200×1792`，约 1.1× 全宽）PAL 100p 高速读出（概念与陀螺仪半槽拆分移植自 `xcsilent/a7iv-video-extensions`），新增 `XAVC HS 3.2K 100p`（10-bit 4:2:0/4:2:2 HEVC），支持 50 Hz→100 fps LMB 陀螺仪/RTMD 元数据（Gyroflow / Catalyst 可用）、PCIe Gen2 自动升速、拍照直录、100p 快门角度与 BIG6 `1.1x` 角标。 | [查看指南](methods/35-32k-100p/README.md) |
| **S35 4K 3:2 片门全开视频（PAL 50p）** | 激活 IMX710 `0x0822`（`3840×2560` 真 3:2 Open-Gate，Super 35 / APS-C 读出，概念参考 `xcsilent/a7iv-video-extensions`），在 PAL 50p 下新增 `XAVC HS S35 4K 3:2`（10-bit 4:2:0/4:2:2 HEVC），支持 3:2 NRT 元数据、纯 CP 无闪烁 MR 直切与 VDF 3:2 自愈、拍照直录及 BIG6 `S35` 角标。 | [查看指南](methods/36-s35-4k32/README.md) |
| **3.5K 超采全画幅 1080P** | 复用全画幅真 `0x5002`（`3504×1972 → 1920×1080`）超采管线，新增 `XAVC S / HS 3.5K->HD`（24–60P，10-bit 4:2:2，支持 **S&Q 60p/50p** 且全拨盘移除 `120p/100p`），支持拍照预选、独立普通/S&Q 槽位记忆、代理录制、原生回放与专属 `XAVC HS HD` 相册角标。 | [查看指南](methods/15-oversampled-35k-1080p/README.md) |
| **3.5mm 麦口一键 LTC 时间码同步** | 在 `拍摄 → TC/UB` 新增原生「3.5mm LTC同步」一键 SMPTE 12M Jam-Sync（支持 23.976–30 fps 含 DF/NDF 及 50p/60p、左右声道独立解码、自动临时解除静音/风噪与无条件还原、待机 0% CPU），配套 **S&Q 退出 Free-Run 时间码自动追赶**（CP 只读 `0xE9 LTCT`，全面覆盖 RAW 关闭与开启、载波切换与快速切挡场景）与零依赖 Windows PC 声卡发生器 `pc_ltc_generator.py`。 | [查看指南](methods/30-ltc-timecode-jam-sync/README.md) |
| **USB-C 外置固态硬盘录制** | 启用机身 **USB-C 10 Gbps 主机模式**直连外置 SSD，支持 **UASP 32 流 `uas.ko`**、`noop` 队列调优与 1 MiB 零拷贝 Linux AIO / `UPIN 0x80200` 跨文件异步 DNG（含 `4 KiB` RU 分片直通与 `0x0239c0` VPG `pgMode` 保活），透明接管插槽 1 或插槽 2，含三层热拔盘保护、跨进程 `FUTEX` 低功耗守护、单口 PC MSC 修复、DMM `0x62A` 双分配互斥锁、实时型号/速率内联菜单与暖休眠联动。 | [查看指南](methods/19-usb-ssd-recording/README.md) |
| **解除视频 SD 卡速限制** | 单条 4 字节指令解除原厂、自定义与 S&Q 全格式卡速等级拦截，完整保留无卡、写保护、卡满与未格式化安全检测。 | [查看指南](methods/14-bypass-media-speed-check/README.md) |
| **快门角度（精确曝光）** | 在视频模式下启用 FX3 隐藏的`快门模式`（`速度` / `角度`）与`快门角度`（`360°`–`5.6°` 共 19 档），支持拨盘直调，并由 CP 执行**精确曝光时间 `角度 / (360 × 帧率)`**（如 180° 在 24p 为 `1/48 s`、60p 为 `1/120 s`），每次改角度、切换模式或改帧率都会重新计算；静态拍摄与 `P` / `A` 保持原厂快门。思路参考 `Himpq/Pilot`。 | [查看指南](methods/31-shutter-angle/README.md) |
| **BIG6 主屏幕** | 在视频模式下解锁 FX3 隐藏的电影机式 **BIG6 主屏幕**（`scr7286_0001`，六个大号磁贴，使用原厂选择界面），可通过任一视频自定义按键（`C1`–`C4`、`AEL`、控制拨轮）的 `HOME` 功能或 `拍摄画面 → 向下滑动 → 打开主屏幕` 打开；支持自定义扫描幅面角标（`FF` / `OG` / `1.2x` / `1.1x` / `S35`，控件 `0x1f` 放宽至 `54 px` 完整显示 `1.2x`/`1.1x`，3 条 UXC 字串、零新增菜单叶节点），向上滑动关闭，静态拍摄保持原厂行为。思路参考 `ira-koze/project-a7cii`。 | [查看指南](methods/32-big6-home/README.md) |
| **画幅参考线** | 把 `标记显示 → 宽高比标记` 改为 15 个可单独开 / 关的比例（原厂宽高比标记支持的全部比例，从 `9:16` 到 `2.39:1`），使用原厂标记线条与字串在实时取景画面上**同时显示**（例如 `16:9` + `9:16`，一次拍摄同时兼顾横屏与竖屏交付）。中心标记、安全区域与参考框关闭时最多同时显示 10 个；设置保存在 `/setting/frame_guides.dat`，不写入原厂设置，不新增字串。 | [查看指南](methods/33-frame-guides/README.md) |

### 🎨 色彩、LUT 与画面显示

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **自定义创意外观（自定义 LUT）** | SD / CFexpress 双路径（`CLOOK/` 与 `PRIVATE/M4ROOT/GENERAL/LUT/`）导入 16 槽 JSON LUT，紧邻原厂创意外观排列；支持触摸编号栏、8 项微调+强度、Fn 菜单、拍照四转盘、自动检视色彩同步与跨视频 Log/相册隔离，开启 PP/Log 时自动置灰并弹原厂提示。 | [查看指南](methods/08-custom-lut/README.md) |
| **原生 17³ 3D-LUT（Log 拍摄）** | 激活 A7 IV 原生硬件 VFX MLUT（移植自 `xcsilent/a7iv-video-extensions`），支持根目录 `LUT/` 与原厂目录双路径 `.cube` 导入（16 槽持久化）、含 4K FF 在内的 Log 拍摄监看分离、`PPLUT1–4` 烘焙直出，以及 `YC2RGB +0x00A0` 旁路零偏移色彩修复。 | [查看指南](methods/16-native-3d-lut/README.md) |
| **Cine EI / Cine EI Quick（双基准 ISO 800 / 3200）** | 激活原厂隐藏的电影机式 **`Cine EI`** 与 **`Cine EI Quick`** 模式（移植自 `xcsilent/a7iv-video-extensions`，零新增 UXC 字串），录制端锁定双原生基准 **ISO 800 / 3200**，监看端通过 `LUT1 op=5` 实时应用曝光指数（EI）补偿，含 4K FF 防烘焙保护与自定义 Log 单位增益门控。 | [查看指南](methods/34-cine-ei/README.md) |
| **原生 ISP 自定义 Log（ARRI / RED / V-Log / F-Log2 / F-Log2 C）** | 在 `Log 拍摄设置 → 色域` 新增 **5 档原生 Log 色彩空间**：**`ARRI LogC3 / AWG3`**、**`RED Log3G10 / RWG`**、**`V-Log / V-Gamut`**、**`F-Log2 / F-Gamut`** 与 **`F-Log2 C / F-Gamut C`**（基准 ISO 800），CP 原生前端直接输出 7 上下文 Gamma 与 13 光源 Q10 3×3 矩阵，支持 16 槽 Movie/S&Q MR 持久化、自动隐藏 S-Log3 内置 LUT 与相册 `0x41..0x45` 回放 3D-LUT 联动。 | [查看指南](methods/25-arri-red-custom-log/README.md) |
| **相册视频回放实时 17³ 3D-LUT** | 接通原厂 VEF `PathProcessPbResize` 硬件 MLUT 链路，相册回放 S-Log3 与 5 档自定义 Log (`0x41..0x45`) 影片时自动套用嵌入 LUT、外置侧车 `.cube` 或当前选择 LUT（含 `YC2RGB +0x00A0` 零偏移修复、热切换与冷开机直进相册，静态照片与非 Log 视频严格旁路）。 | [查看指南](methods/21-album-playback-3d-lut/README.md) |
| **副厂镜头白平衡矫正（`LENSWB.BIN`）** | 移植自 `Hearts-Ace/sony-a7r5-custom-firmware`；在 `镜头补偿` 新增原生「副厂矫正」开关，自动从卡根目录只读导入 `LENSWB.BIN`（兼容 `LensWB-Studio.html`，0 字节清空），按 EXIF `LensModel` 在 CP 透射率白平衡出口实时覆写 `(R_Q8, B_Q8)`（209..303 合法钳位），换镜自动识别与恢复。 | [查看指南](methods/27-third-party-lens-wb/README.md) |
| **FL2 / FL3 创意外观移植** | 移植 FX2 的 FL2、FL3 创意外观及色彩配置，RAW 内置两组备选参数供 Sony Edit 直接重选。 | [查看指南](methods/03-fl2-fl3/README.md) |
| **白平衡优先优化** | 沿用原有 AWB 优先入口，优化为：氛围优先 `−1`、标准 `0`、白色优先 `97`。 | [查看指南](methods/10-awb-priority/README.md) |
| **机内 LCD 屏幕校色** | 挂接 CP VPH P1 硬件色彩引擎（RGB 增益 + 列主序 3×3 `MTX2` + 49 点 Gamma），仅校准 LCD 且保持 EVF 原厂色、零 NV 写入；集成 60 fps 实拍对比调色工作台（支持 SD 配置文件开关、纯整数反分解微调与 `−50..+50` 滑块，布局参考 `nolan2628/ZVE10-Plugin`）。 | [查看指南](methods/18-display-color-calibration/README.md) |
| **实时曝光波形图 V2 与直方图水平线** | 移植自 `Hearts-Ace/sony-a7r5-custom-firmware`；在 `设置 → 显示选项` 原生新增「波形图显示」与「直方图水平线」开关，基于 CP 1200+ 分区 OPD 测光实时绘制波形图（适配全部 10 种拍照纵横比、OpenGate 3:2、横竖屏与翻转屏镜像，支持热切换、关闭时 CP 零 OPD 计算门控且保持回放 Y/R/G/B 原厂直方图），并支持在 EVF/LCD 直方图与波形图页（含视频录制期）叠加原厂双轴电子水平仪；新增「波形图位置 / 大小 / 平滑」可将波形图移至任意角落、按 1 / 1.5 / 2 倍显示并平滑列间过渡。 | [查看指南](methods/20-exposure-waveform-v2/README.md) |

### 📸 静态拍摄、声音与菜单交互

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **SA07 硬件字典 AI 主体识别（自定义 `.afm` 对焦模型）** | 移植自 `xcsilent/a7iv-video-extensions`（Apache-2.0），通过独立 `/usr/lib/libaf.so` 插件与 Stage 1C 桥接（**零 CP 修改**）扩展机身 SA07 硬件识别引擎；支持从 **CFexpress Type A 与 SD 卡统一根目录 `/AFM/`** 导入并热切换外部 `.afm` 对焦模型，新增「管理识别模型」菜单（兼容我的菜单）并融合被摄体选择、切换勾选框、自定义键/触控循环、Fn/取景动态图标及暖休眠排空。 | [查看指南](methods/37-sa07-ai-subject-recognition/README.md) |
| **高速连拍（全画幅 20 fps / APS-C 30 fps）** | 在 `拍摄 → 拍摄模式` 新增原生「高速连拍」开关，基于 IMX710 出厂 12-bit 读出模式（`0xA100` / `0xA130`，不超频传感器）解锁电子快门 `Hi+` **全画幅 20 fps / APS-C 30 fps**，支持压缩 RAW、无损压缩 S/M/L 与纯 JPEG，协同高速电子快门 `> 1/12800 s` 自动 12-bit 读出，连接 App/远控时自动暂退并断开恢复。 | [查看指南](methods/22-high-speed-burst-20-30fps/README.md) |
| **原生高速电子快门（1/10000–1/25600 秒）** | 100% 无状态 CP 动态快门上限引擎（零菜单开关）：静态电子快门/静音下 JPEG / HEIF / 压缩 RAW / 无损压缩 RAW 原生拨盘与 AE 直达 **`1/25600 s`**（`> 1/12800 s` 自动切换出厂 12-bit 读出），未压缩 RAW 保守封顶 **`1/10000 s`（始终 14-bit）**，机械/前帘快门与视频/S&Q 严格锁定原厂 `1/8000 s`。 | [查看指南](methods/29-fast-electronic-shutter/README.md) |
| **机内多重曝光与全屏取景重影辅助** | 参考 `Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay` 原生重写；在 `拍摄 → 拍摄模式` 与 **静态 Fn 快捷菜单** 新增原生「多重曝光」（平均 / 亮部 / 暗部 / 叠加 4 模式，仅限单张拍摄与含 JPEG 格式），独立流式 ARM64 NEON 守护进程 33 MP 无损加速合成（4B SWAR 码流、4:2:2 YCbCr NEON 平均、4×4 半 IDCT 重影、512 KiB 临时 `mmap`），支持硬件 Z-Order 全屏重影、非阻塞 OSD 进度胶囊与相册长按删除键手动双张合成。 | [查看指南](methods/26-double-exposure/README.md) |
| **机械 / 电子前帘 B 门定时器（2–900 秒）** | 在 `拍摄 → 拍摄模式` 激活原厂「BULB定时器设置」（`2–900 s`，复用全 34 语种原厂 UI 零新增字串），CP 31 kHz 硬件定时支持单次轻按起拍自动结束、再次按快门随时提前中止、精确 EXIF 与长曝光降噪（LENR）兼容，以及静音/电子快门/连拍/多重曝光自动互斥。 | [查看指南](methods/28-bulb-timer/README.md) |
| **自定义纵横比** | 新增 `17:6`、`65:24`、`5:4`、`7:6`、`21:9`、`2.35:1` 及对应菜单图标；JPEG / HEIF 按比例裁切，RAW 保留原始幅面，自动检视保持成片比例，并修复自定义比例机内相册剪裁（Trimming）异常（Issue #144）。 | [查看指南](methods/07-custom-aspect-ratios/README.md) |
| **自定义快门与对焦声音** | 支持根目录 `SOUND/` 与 `PRIVATE/M4ROOT/GENERAL/SOUNDS/` 双路径导入 WAV，机械/电子快门均可播放；快门声与对焦声独立音频/音量且最后触发优先，支持自定义键、Fn 菜单、CP 硬件曝光同步连拍重触发（并发 `.bss` 安全隔离）与 100 ms 低功耗策略节拍。 | [查看指南](methods/06-custom-sounds/README.md) |
| **去除常用提示弹窗** | 原地屏蔽开机「运行于 NTSC / PAL」提示（2 处）与 H.265 `4:2:2 10bit` 播放环境提示（31 处），可按需单独或合并启用。 | [查看指南](methods/13-suppress-ntsc-pal-popup/README.md) |

### 🔋 硬件兼容与附件扩展

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **副厂电池兼容** | 正常显示电池百分比并取消副厂弹窗警告，完整保留充电与温度保护（固件更新仍须使用原厂电池）。 | [查看指南](methods/04-third-party-battery/README.md) |
| **镜头 AF 能力过滤** | 保留副厂镜头上报的兼容能力与速度参数（不承诺额外对焦提速）。 | [查看指南](methods/05-third-party-lens-af/README.md) |

### 🛠️ 固件签名、调试与系统维护

| 功能 | 核心特性 | 详细文档 |
|---|---|---|
| **SD 更新救砖** | 从 Fastboot 触发机内 SD 卡恢复更新，保留同机设置。 | [查看指南](methods/00-sd-recovery/README.md) |
| **自定义更新签名（去验签补丁）** | 替换更新公钥并修改验签逻辑以支持自签固件包；附 `BODYDATA.DAT` 内置更新器直接补丁与 12 项深度校验工具。 | [查看指南](methods/01-custom-signing/README.md) |
| **固件版本显示** | 自定义相机报告的固件版本号，方便管理更新版本门。 | [查看指南](methods/02-firmware-version/README.md) |
| **Shell / SSH 调试终端** | 开启与集成网络 Telnet、USB Shell、SSH / SFTP（8 文件 RAM 有界日志升级）与 Multi UART root 终端。 | [查看指南](methods/09-shell-access/README.md) |
| **待机功耗优化与 RemotePresenter 待机降频** | 全链路事件驱动待机降功耗：AP 5 个自定义后台线程（移除废弃线程、CSND `FUTEX`、M4/DCP 10 Hz、自适应 `tick_worker` + 目录/SD 门控）、原厂 `RemotePresenter` 待机 `0.5 Hz` 降频（0 延迟唤醒 + STR 预热）、CP 波形图关闭门控及 USB-SSD `FUTEX` 守护与动态媒体检测周期。 | [查看指南](methods/24-standby-power-optimization/README.md) |

### 文档导航

| 要做什么 | 入口 |
|---|---|
| 准备刷机线与主机环境 | [接线说明](docs/wiring.md) · [环境与外部资源](docs/setup.md) |
| 备份、恢复与日常维护 | [进阶维护入口](advanced/) · [SD 更新救砖](methods/00-sd-recovery/README.md) |
| 组合功能与迁移安装 | [自定义 LUT 集成](methods/08-custom-lut/INTEGRATION.md) · [FL2 / FL3 的 SD 迁移](methods/03-fl2-fl3/sd-colour-preservation.md) |
| 查看界面与示例文件 | [LUT 界面](methods/08-custom-lut/README.md#实机界面) · [声音与示例音频](examples/custom-sounds/README.md) · [纵横比说明](methods/07-custom-aspect-ratios/README.md) |
| 训练与评估自定义滤镜 | [AI Agent 训练方法](docs/custom-lut-training/AGENT_TRAINING.md) · [当前15款滤镜误差报告](docs/custom-lut-training/README.md) |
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

## 三、LUT 训练方法

支持将不同来源的色彩 LUT 或全局调色配方拟合为 A7M4 自定义滤镜。在调色软件中打开提供的索尼大色卡 ARW，应用目标效果，导出原布局的 16 位 sRGB TIFF，再交给 AI Agent 使用 M4 模型训练并输出相机可导入的 JSON。训练在电脑中迭代，复现程度由拟合误差与最终拍摄效果评估。

**[训练入口、代码与素材](training/README.md)** · [AI Agent 执行指南](docs/custom-lut-training/AGENT_TRAINING.md) · [M4 模型说明](training/MODEL.md) · [大色卡与自定义目标](training/DATASETS.md)

模型与大色卡作为独立训练素材附件提供；Sony 参考文件由使用者自行取得。模型复现误差、滤镜匹配误差及实机验收分别记录。[已有训练评估](docs/custom-lut-training/README.md)保留其原始数据范围与时间，不作为新用户的精度保证。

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
