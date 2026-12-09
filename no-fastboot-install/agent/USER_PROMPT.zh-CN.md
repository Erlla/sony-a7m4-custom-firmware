# 给 AI Agent 的用户提示词

**模型建议：使用 [DeepSeek V4.1 Flash](https://api-docs.deepseek.com/news/news260910/)，或推理、代码与工具调用能力不低于该级别的大模型；Agent 还须具备联网、本机文件访问和命令执行能力。**

复制以下整段到能够联网、读写本机文件和运行命令的本地 AI Agent。详细规则以链接内的最新操作说明为准。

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
