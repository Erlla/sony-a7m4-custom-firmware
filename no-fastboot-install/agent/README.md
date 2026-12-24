# M4 Agent 工具 1.04

**模型建议：使用 [DeepSeek V4.1 Flash](https://api-docs.deepseek.com/news/news260910/)，或推理、代码与工具调用能力不低于该级别的大模型；Agent 还须具备联网、本机文件访问和命令执行能力。**

让本地 AI Agent 下载工具、检查连接、准备相机更新环境，并逐步提示你操作。也可只恢复 Windows 普通 USB 驱动。支持 Windows x64；电脑无需预装 Python、Git 或编译器。云端聊天无法直接操作本机 USB。

[正式运行包（1.04）](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/M4%E7%9B%B8%E6%9C%BA%E5%B7%A5%E5%85%B7-v0.1.4) · [完整操作提示词](PROMPT.zh-CN.md) · [资源清单](resources.json) · [源码与构建](../software/README.md)

## 复制给 Agent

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

也可以分享[这段用户提示词](USER_PROMPT.zh-CN.md)。完整操作说明仍使用原链接，后续无需换入口。

## 你需要做什么

1. 安装固件时，告诉 Agent 相机版本和机身地区，选择是否下载最新适用固件 `BODYDATA.DAT`；LUT 与音频素材由用户前往在线滤镜库与音频库自行下载；使用范围见[安装指南](../README.md)。
2. 按提示把适用的 `BODYDATA.DAT` 放入卡槽 1 根目录，用原厂电池保持电量充足。进入相机 MENU → 设置 → USB → USB连接模式，设为“海量存储器（MSC）”，再连接电脑并告诉 Agent 已完成。
3. Agent 先解释备份、按需补丁和回读，再等待你明确同意。系统授权与拔插等操作也由你确认。
4. 工具确认 `dat4` 已设为 `6.00`、`p1` 四点免签放行与独立回读通过后，按提示拔下 USB、**关闭相机并重新开机一次**（刷新显示为 `6.00`，无 10 分钟倒计时限制），再进入「设置 → 设置选项 → 版本 → 软件更新」手动安装。完成后检查版本、拍摄、保存和回放。

下载工具只核对整份 ZIP 的大小和 SHA-256；不要另外逐文件重复校验。程序自身的启动完整性检查仍会运行。固件和素材下载与你的选择分开处理，不自动写入 SD 卡。

**仅恢复 USB：** 直接告诉 Agent“只恢复普通 USB，不安装固件”，按[独立恢复流程](USB_RECOVERY.zh-CN.md)执行。此路径先查询 `status`，再进入 `recover-usb`；不要先调用会建立补丁待办的 `doctor`。有未结束任务时先核对原任务，不能删除记录强制解锁。

## 历史 1.00–1.03 旧任务处理

1.04 已采用单会话 `dat4 -> 6.00` + `p1` 四点免签放行，彻底取消旧版 600 秒 RAM 菜单窗口与二次菜单续接流程。若本机目录仍有旧版 1.00–1.03 未结束任务，可按[历史旧任务处理说明](PROMPT.zh-CN.md#历史-100103-旧任务处理104-已移除-600-秒菜单阶段)先执行 `--agent status <原job>` 核对状态；1.04 对历史构建任务仅放行 `recover-usb` 恢复普通 USB，新写入请创建新的 1.04 任务。

## 命令与资源

正式入口是运行包中的 `M4相机工具.exe --agent`，核心由包内 Python 执行。原生启动器提供完整性检查、受保护运行目录和按需 Windows 授权（1.04 已改用原生 SetupAPI 驱动引擎，不再创建 `ProgramData` 计划任务）。正常安装使用已构建运行包，入口故障按[自主排障规则](PROMPT.zh-CN.md#8-自主诊断修复与恢复)追踪源码并进行定向修复。

| 命令 | 用途 |
|---|---|
| `doctor` | 只读检查环境与枚举；空闲且检测到单台相机时建立写入确认待办 |
| `status [job]` | 查询任务与允许操作；`status <job> --watch` 可持续输出最多 45 秒 JSONL 进度 |
| `start <job> <pending.id>` | 用户明确同意当前待办后开始单会话 `dat4` + `p1` 补丁流程 |
| `resume <job> <pending.id> <answer>` | 提交当前待办的用户回复（如 `windows-restarted`、`usb-replugged`）以继续恢复 |
| `recover-usb [job] [pending.id]` | 独立恢复普通 USB 驱动；无参数先生成或展示确认 |

具体参数以工具 JSON 的 `commands` 为准；不要照抄其他任务的编号。补丁完成（`p1_operation_complete`）、相机可安装就绪（`ready_for_camera_install`、`dat4_version`）、用户反馈安装结束、普通 USB 恢复分别记录。查询成功和退出码 0 不等于相机安装成功。命令等待超时后查询原派发，核对终止证据后按自主排障规则归档或恢复。

维护者可使用 [Get-M4Agent.ps1](Get-M4Agent.ps1) 从[资源清单](resources.json)下载锁定 ZIP。脚本只下载并解压，不启动设备操作；下载失败最多三次，摘要不符停止，已有同构建目录保留记录。普通用户把上面的提示词交给 Agent 即可。

## 验证范围与问题处理

当前正式发布版本为 **M4 Agent 1.04**（构建标识 `1.04-agent-20261223-r1`，发布标签 [`M4相机工具-v0.1.4`](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/M4%E7%9B%B8%E6%9C%BA%E5%B7%A5%E5%85%B7-v0.1.4)，压缩包约 `22.4 MiB` / 解压约 `60.3 MiB`），取消了旧版 600 秒 RAM 菜单窗口与二次续接复杂度，统一为单会话 `dat4 -> 6.00` + `p1` 四点免签放行流程（含 18 KB 预编译常驻工作器，零运行时 Zig）。下载地址、大小与 SHA-256 已固定在 [resources.json](resources.json)。

[历史问题库](troubleshooting/README.md)按阶段与诊断码检索，并要求核对本轮证据。默认只分享诊断摘要，备份、机身标识和私人日志留在本机。Windows 重启、相机重启、USB 拔插分别提示；不关闭安全软件、不代替用户确认 UAC。

macOS 端已有社区原生移植版 [Sumu559/sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac)（Apple Silicon），详见[平台说明](MACOS.md)。桌面与 Agent 共用 [统一源码](../software/README.md) 构建；旧版 1.00–1.03 历史任务仍按具体 `build_id` 区分。

