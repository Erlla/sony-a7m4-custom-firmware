# 免 Fastboot 安装固件

[English](README.en.md) · [修改原理与位置](IMPLEMENTATION.md) · [M4 相机工具说明（1.04）](TOOL-1.0.0.md) · [软件源码与构建](software/README.md)

> [!IMPORTANT]
> **首次安装前，请确认机型为 Sony ILCE-7M4（A7 IV / A7M4），固件版本为索尼官方 V6.02。** 已安装旧版自定义固件的相机，见[从旧版自定义固件升级](#从旧版自定义固件升级)。
>
> **新生产或更换过主板的机身可能无法使用免 Fastboot 安装。** 如果工具报 `Camera returned 0x10000004`，见 [USB-029](agent/troubleshooting/connection.md#usb-029)，不必反复更换数据线或电脑。
>
> **目前已有国行、港版、日版和加拿大版 A7M4 机身刷入成功的反馈。除国行外，其他地区版本不保证兼容性。**

使用普通 USB 数据线准备 Sony ILCE-7M4 的更新环境，再由相机从 SD 卡安装 `BODYDATA.DAT`。此流程无需 Multi 接口刷机线、启动桥或进入 Fastboot。相机须能正常开机并进入 USB 海量存储模式；它不替代无法开机时的救砖工具。

从项目 [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases) 下载适用于本机的固件安装包和 **M4 相机工具**。

软件会修改更新环境分区 `p1`（`/dev/cnflasha1`）与机身报告版本号 `/setting/updater/dat4`。操作前请保留本机自动备份，使用原厂电池并满足更新器电量要求，保持稳定供电。工具自动备份的 `p1`/`dat4` 不等于全部 eMMC、校准或独立 CP NOR 备份。

## 1. Android 手机端（推荐 · 免电脑 / 免驱动）

使用 [@xcsilent](https://github.com/xcsilent) 开发的 **[A7IV USB Toolbox（`v0.2-release`）](https://github.com/xcsilent/a7iv-video-extensions/releases/tag/v0.2-release)**（源码见 [`tools/a7iv_android_tool`](https://github.com/xcsilent/a7iv-video-extensions/tree/main/tools/a7iv_android_tool)），通过 USB-C OTG 线直连安卓手机与相机，无需电脑、无需手机 Root、也无需折腾 Windows USB 驱动：

1. 将适用的 `BODYDATA.DAT` 放入**卡槽 1 存储卡根目录**。
2. 手机安装 `A7IV-USB-Tool-v0.2-release.apk`，相机进入 USB 海量存储模式（MSC）后通过 USB-C OTG 线连接。
3. 在工具中先将 `cnflasha1` 与 `nflasha2` 备份到相机副卡 `A7IV_BACKUP/`（自动生成 `.sha256`）或手机，再执行更新器校验器补丁。按 [v0.1.6 发布说明](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.6)，从官方 `6.02` 安装时还要先把版本号改为 `6.00`。
4. 按工具提示断开 USB，在相机「版本／软件更新」中完成安装。

## 2. Windows 桌面端（M4 相机工具 1.04）

**1.04 主要升级**：
- **常驻服务模式 + 四模块解耦**：整个软件精简为 **「进入服务模式」「备份」「刷写」「恢复 USB」**；顶部「进入服务模式」与「恢复 USB」独立常驻（除非 Windows 驱动报错需重启电脑，否则随时可用），进入服务模式后保持连接在线，后续多次备份与刷写无需反复切换驱动。
- **取消 10 分钟菜单倒计时**：改用持久化原子修改 `/setting/updater/dat4`（设为 `6.00`）+ `p1` 四点免签跨版本放行；重启相机一次后随时可在原生菜单安装，无倒计时压力。
- **轻量免编译 + 原生 SetupAPI 驱动引擎**：内置 18 KB 预编译常驻相机工作器（移除 200 MiB `tools/zig`，成品体积约 60 MiB）；采用 Windows 原生 SetupAPI + 按需 UAC `pnputil`，彻底取消旧版 `ProgramData` 计划任务与单机身永久绑定，**支持同一电脑逐台操作多台 M4**（备份自动按机身指纹分目录存放）。

### 步骤 1：将固件放入存储卡

从 Release 下载 `BODYDATA.DAT`，直接放入**卡槽 1 存储卡根目录**，无需解压，不要放在子文件夹内。相机工具另外下载并解压至较短目录（例如 `D:\M4`）；工具不会读取、校验或复制卡上的安装包。

### 步骤 2：进入服务模式

1. 相机装入电量充足的原厂电池（建议 ≥ 50%），开机后进入 `MENU → 设置 → USB → USB连接模式` 设为 **大容量存储器（Mass Storage / MSC）**，用普通 USB 数据线直连电脑（**一次仅连接 1 台 M4**）。
2. 双击打开 `M4相机工具.exe`，点击顶部 **「进入服务模式」**。
3. 首次使用或当前为普通存储驱动时，会弹出一次 Windows 管理员（UAC）窗口用于安装/切换 WinUSB 驱动，请确认授权；若已安装 WinUSB 则直接复用、零弹窗接入。
4. 顶部状态栏变为 **「● 已进入服务模式（机身 body_xxxxxxxx | 版本 6.02 | …）」** 后，相机将保持在线，接下来可直接进行备份或刷写。

### 步骤 3：（可选）USB 流式备份

切换到 **「备份（USB 流式备份）」** 页，可直接点 **「USB 备份关键分区 (p1+p2+p8)」** 或选中任意分区备份到电脑。工具以 256 KiB 分块流式读回（相机内存占用 `< 1 MiB`），自动核对全分区 SHA-256 并生成 `.sha256` 校验文件，默认保存在 `backups/body_<8位指纹>/`。

### 步骤 4：刷写（分两步）

切换到 **「刷写（1.改版本号 → 2.免签）」** 页，按顺序点击两步：

1. **第一步：修改版本号**：目标版本保持默认的 **`6.00`**（低于 `6.01+` 自定义包与 `6.02` 官方包），点击 **「第一步：修改版本号」**。软件会先自动备份原版本号到 `backups/body_<指纹>/dat4_*.orig`，再原子改写 `/setting/updater/dat4` 并回读验证。
2. **第二步：免签**：点击 **「第二步：写入免签补丁」**。软件会先流式备份完整 25,100,288 B `/dev/cnflasha1` 到 `backups/body_<指纹>/p1_orig_*.bin`（p1 已带有免签补丁时命名为 `p1_patched_*.bin`，无法识别时命名为 `p1_unrecognized_*.bin`）并核验更新器兼容性（不兼容则 0 字节写入安全中止），随后写入四点免签跨版本放行补丁，并立即在同一会话内完成独立完整回读校验。
   - 若后续需要还原原厂 `p1`，同一页面可直接选择本地备份还原；列表会自动选中当前相机目录里最新的 `p1_orig_*.bin`；目录里没有时不自动选择，请按机身目录和日期自己选。

### 步骤 5：恢复 USB 并回相机手动安装

1. 两步均显示完成后，点击顶部 **「恢复 USB」**（确认一次 UAC 授权）。软件会自动退出相机工作器与服务模式（`PID 0336 → PID 0DA5`），备份并卸载 M4 专属 WinUSB 驱动包，恢复 Windows 普通 `USBSTOR` 存储连接（卸载超过 8 秒时会自动软重枚举相机 USB 端口加速恢复）。
2. **拔下 USB 数据线**。
3. **关闭相机并重新开机一次**（使机身显示版本号刷新为 **`6.00`**）。
4. 进入相机 **「设置 → 设置选项 → 版本 → 软件更新」**，核对目标版本（例如 `6.00 → 自定义 6.01`），选择 **「执行」** 并等待更新完成、相机自动重启。

![图：相机机身更新确认界面示例](images/camera-update.png)

> [!TIP]
> 1.04 不再有 10 分钟菜单倒计时限制；只要重启相机一次，随时都可以进入相机菜单完成更新。更新开始后请勿关机、拔电池或拔出存储卡。

## 3. macOS 端（Apple Silicon 原生移植版）

使用 [@Sumu559](https://github.com/Sumu559) 移植并经 A7M4 实机全流程验证的 **[Sumu559/sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)**（仅支持 Apple Silicon M1/M2/M3 等 arm64 Mac，不支持 Intel Mac）：

1. 将适用的 `BODYDATA.DAT` 放入**卡槽 1 存储卡根目录**；前往 [Releases](https://github.com/Sumu559/sony-a7m4-tool-mac/releases/latest) 下载压缩包并解压。
2. 首次双击 **`install.command`** 自动安装依赖并校验完整性（需联网，约 1–3 分钟；遇系统拦截可右键打开或执行 `xattr -cr <解压目录>`）。
3. 相机以 USB 海量存储模式（MSC）连接 Mac，建议先双击 **`诊断连接.command`** 做只读核验，再双击 **`启动.command`**（终端中需输入开机密码通过 `sudo` 接管系统内核占用的 USB 接口），按界面提示完成备份、补丁写入与相机端更新。

## 4. AI Agent 模式（Windows 自动化辅助 · 1.04）

**模型建议：使用 [DeepSeek V4.1 Flash](https://api-docs.deepseek.com/news/news261017/)，或推理、代码与工具调用能力不低于该级别的大模型；Agent 还须具备联网、本机文件访问和命令执行能力。**

使用能联网、访问本机文件和执行命令的本地 AI Agent，复制[用户提示词](agent/USER_PROMPT.zh-CN.md)即可开始。Agent 会按[完整操作说明](agent/PROMPT.zh-CN.md)下载工具、检查环境、询问是否下载最新适用的固件包，并告知 LUT 与音频素材的在线自行下载地址，逐步提示用户操作；实际写入前等待明确同意。1.04 Agent 同步切至单会话 `dat4 -> 6.00` + `p1` 四点放行流程，不再需要 600 秒倒计时与二次菜单续接。

只需恢复电脑的普通 USB 连接时，直接说明“仅恢复普通 USB”，不进入固件安装流程。详见 **[Agent 入口](agent/README.md)** · [独立恢复](agent/USB_RECOVERY.zh-CN.md) · [源码与构建](software/README.md)。

## 从旧版自定义固件升级

以**要安装的那一版 Release 说明**为准，先看它是否写明可以从旧版直接升级：

- **v0.1.6**：[发布说明](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/A7M4-ToolKit-v0.1.6)写明，已安装旧版自定义固件（菜单显示 `6.01`）的相机先把版本号改为 `6.00`，再直接升级；说明中没有要求先刷回官方 6.02。这一条写在 Android 工具部分，Windows 与 macOS 端能否同样直接升级，发布说明没有单独写明。
- **v0.1.4、v0.1.5，或没有写明可以直接升级的版本与工具**：先按下一节恢复官方 6.02，再按首次安装操作。

自定义固件在相机菜单中通常一直显示 `6.01`，所以**不能用版本号判断新版是否装上**，请查看该版新增的菜单或功能。

## 恢复官方固件

自定义目标包的更新器保留正确的再次更新逻辑时，自行取得适用且版本号高于当前机身显示版本的官方原包（例如将版本号设为 `6.00` 后刷入官方 `6.02`），直接按索尼官方 SD 卡更新流程安装即可，无需再次运行补丁工具；刷完官方包后原厂更新器与版本号均会恢复。本机已完成返回官方 6.02 的验收；具体条件见 [验证说明](VALIDATION.md)。

## 原理

普通 USB 服务入口（`PID 0DA5 → PID 0336`）加载 18 KB 预编译常驻 AArch64 RPC 工作器 → 256 KiB 流式读取并完整备份 `/dev/cnflasha1` → 原子改写 `/setting/updater/dat4` 为 `6.00` → 修补当前 `p1` 更新环境四处校验点并同会话独立完整回读 → 恢复普通 USB → 用户重启相机一次后在原生菜单执行 SD 卡更新。

当前接收端的签名状态返回成功 **0**，版本布尔判断返回真 **1**，另有两处局部版本拒绝结果改为成功。完整偏移、字节与协议细节见 [IMPLEMENTATION.md](IMPLEMENTATION.md) 及 [patches.json](patches.json)。

保留 DAT 中原官方签名字节，不代表修改后的内容仍通过官方 RSA 验签。安装修改包依赖当前接收端补丁，不涉及索尼私钥，也没有生成新的有效官方签名。

## 兼容性与软件状态

工具按实际更新器、指令和布局判断兼容性，不按相机显示的版本号设置白名单。改变版本标签通常不需更换软件；关键代码不同仍会中止且零字节写入。没有验证任意版本、任意机型或任意 DAT 都能安装。

完整便携包从 [Releases](https://github.com/Erlla/sony-a7m4-custom-firmware/releases) 下载。本目录另提供方法、配方、软件说明与 [软件源码及构建入口](software/README.md)，供开发者审查或自行构建。

## 致谢

- 免 Fastboot 安装方案参考了 [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools) 的研究与实现思路。
- 预编译单模板常驻 RPC 工作器、256 KiB 流式分块读、`/setting/updater/dat4` 持久化版本绕过以及 Android 端方案参考并致谢 [@xcsilent](https://github.com/xcsilent) 的 [a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions)（GPLv3）。
- Windows 原生 SetupAPI 枚举、按需复用 WinUSB 驱动与服务模式冷却重试设计参考了 [QAQLeonard/a7c2-tools](https://github.com/QAQLeonard/a7c2-tools) 的公开架构思路（独立实现，未复制其受不同许可约束的源码）。
- 感谢 [@Sumu559](https://github.com/Sumu559) 提供 Apple Silicon macOS 原生移植版 [sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)。
