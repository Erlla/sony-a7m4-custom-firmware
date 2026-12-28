# 自定义快门声与自定义对焦声

[English](README.en.md) · [源码、地址与修改方法](IMPLEMENTATION.md) · [原生源码与构建](../../native/custom-sounds/README.md)

在“拍摄 → 快门/静音”中增加“自定义快门声”和“自定义对焦声音”。**机械快门、电子前帘和电子快门都可播放导入的快门声**，三种方式共用快门声的开关、音频和音量。切换快门类型后保留声音设置。机械幕帘自身的声音仍会存在，自定义声音由扬声器叠加播放。

AF-S / AF-A 合焦可使用单独的音频或恢复原厂默认提示。两类声音分别保存开关、WAV 和音量，静音模式同时控制两类自定义播放。

在含声音快捷键的组合固件上，可到照片或视频的“自定键/转盘设置”，在“快门/静音”分类下把两类声音分别分配给机身按键；在已接入 Fn 菜单的组合固件上，也可在“Fn 菜单设置 → 拍摄 → 快门/静音”中将“自定义快门声”和“自定义对焦声音”添加到 Fn 12 宫格。机身自定义键已在 ILCE-7M4 上实机确认；Fn 菜单接入目前已完成双 ASLR 离线验证，待实机验收。[快捷键修改位置与方法](IMPLEMENTATION.md#sound-shortcuts) · [Fn 菜单接入方法](IMPLEMENTATION.md#sound-fn-menu)

对焦声与快门声按**最后触发优先**相互抢占：播放快门声时再次合焦会转为对焦声，播放对焦声时拍照会转为快门声。再次合焦可打断正在播放的对焦声并从头播放。连拍时新拍摄重新触发声音；停止操作后，最后一段自然播完，较早的声音不再排队补播。

## 长时间使用

修复长时间使用或反复电源开关后，自定义快门声与对焦声因后台请求编号耗尽而同时失效的问题。已确认完成的请求编号会安全复用；仍可能收到迟到回复的编号保持隔离，正在处理的请求保留原身份。

## 文件放置与操作

将 WAV 放在所用 SD 卡根目录下的 **`PRIVATE/M4ROOT/GENERAL/SOUNDS/`**：

```text
PRIVATE/
└─ M4ROOT/
   └─ GENERAL/
      └─ SOUNDS/
         ├─ shutter.wav
         └─ focus.wav
```

1. 进入“拍摄 → 快门/静音 → 自定义快门声”，将开关设为“开”。
2. 选择“从 SD 卡内导入”，选择存储卡和 WAV 文件，确认导入。
3. 设置音量。机械快门、电子前帘和电子快门使用同一份快门声。
4. 如需合焦音，进入“自定义对焦声音”，从同一目录单独选择 WAV。

已导入的完整音频与文件名保存在机内，关机重启后恢复，不要求原 SD 卡一直留在机内。已有机内声音可继续使用；需要重新导入的 WAV 请放到上述目录。

**刚开机时，自定义声音可能尚未生效，请等待数秒后再使用。**

| 项目 | 行为 |
|---|---|
| 快门声 | 机械／电子前帘／电子快门均可触发；切换快门类型不关闭声音开关 |
| 对焦声 | AF-S / AF-A 合焦使用独立音频，可选择“默认”；AF-C 和 MF 沿用原有规则 |
| 音量 | 两个声音槽各自设置 10%–100%，每档 10%；50% 为基准增益，100% 为基准的两倍数字幅度 |
| 关闭开关 | 对应的导入与音量行灰显；关闭一类声音不影响另一类 |
| 静音模式 | 两个自定义声音均不播放；解除后按原有选择恢复 |
| 文件列表 | 显示 WAV 文件名和橙色选框，使用音频专用确认文字 |

建议使用短促的整数 PCM WAV：格式 1、单／双声道、8/16/24/32 位、8–192 kHz，单文件最多 1 MiB、最长 5 秒。压缩或浮点 WAV、损坏的 RIFF/chunk 和不安全文件名会被拒绝。可下载维护者授权公开的 [YEAH.WAV、DAGOU.WAV 和 JIAO.WAV 示例](../../examples/custom-sounds/README.md)。

原厂“音频信号／对焦提示音”关闭时，自定义对焦声也不出声。对焦声由相机实际的合焦确认事件触发；拍照与合焦相继发生时，播放最后触发的声音。

## 实机演示照片

**菜单位置：机械快门、电子前帘开启时也可使用自定义快门声**

| 自定义快门声 | 自定义对焦声音 |
|---|---|
| ![机械快门与电子前帘开启，自定义快门声位于快门静音菜单](images/shutter-menu-location.png) | ![自定义对焦声音菜单位置](images/focus-sound-menu-location.jpg) |

**分别设置开关、音频和音量**

| 自定义快门声：Ciallo.wav，100% | 自定义对焦声音：YEAH.WAV，100% |
|---|---|
| ![自定义快门声设置，开关开启，Ciallo.wav，音量100%](images/shutter-settings.png) | ![自定义对焦声音设置，开关开启，YEAH.WAV，音量100%](images/focus-sound-settings.jpg) |

**选择“从 SD 卡内导入”浏览 WAV 文件**

![音频文件选择界面](images/audio-import-picker.jpg)

## 生成修改后的组件

本仓库分发原创源码和修改配方，不附带完整索尼固件。参考 AP 已包含共享菜单框架，**不能用原厂 AP 直接替代**；兼容性由每个文件的完整 SHA-256 和地址布局确定。

```powershell
python -m a7m4.custom_sound inspect
python -m a7m4.custom_sound apply --ap local/sound-input/appFw.so --cp local/sound-input/cpapp-b.bin --fs-root local/sound-input/fs --output output/custom-sounds
```

按 `inspect` 提供精确的 AP、CP、`fs/lib/libmpr.so` 及 68 个横竖屏语言资源。输出包括修改后的 AP、MPR、语言资源、CP 和校验清单，已包含机械快门支持、当前菜单名和新声音目录。输入与已有输出不会被覆盖。

上述命令重建其列明的基础声音布局。当前 LUT／纵横比组合布局的双向抢占在完整 CP 上单独应用：

```powershell
python -m a7m4.custom_sound_handoff --input local/integrated/cpapp-b.bin --output output/cpapp-b.handoff.bin
```

输入／输出摘要见[交接配方](../../a7m4/profiles/custom-sound-handoff.json)。本工具只接受指定的组合 CP；基础声音配方的 CP 不能直接替代该输入。源码与从源码重建安装段的命令见[交接模块](../../native/custom-sounds/handoff/README.md)。

完成基础交接层后，对组合 AP 和 CP 应用当前[声音生命周期模块](../../native/custom-sounds/lifecycle/README.md)：

```powershell
python -m a7m4.custom_sound_lifecycle --component ap --input local/integrated/appFw.cached.so --output output/appFw.sound-lifecycle.so
python -m a7m4.custom_sound_lifecycle --component cp --input output/cpapp-b.handoff.bin --output output/cpapp-b.sound-lifecycle.bin
```

该层包含开机资源准备、空闲对焦预约取消、连续对焦重播和共享音量读取，保留 LUT 编译缓存。原 WAV 在声音资源准备时转换，日常播放使用已准备的内存音频。精确输入／输出见[组件配方](../../a7m4/profiles/custom-sound-lifecycle.json)；不能省略 AP 或 CP 一侧。

菜单空白或错名时可使用[文字资源独立修复](menu-resource-repair.md)。完整固件集成后，从最终包提取文件系统，再执行：

```powershell
python -m a7m4.custom_sound verify-resources --fs-root local/final-package-fs
```

## 高速连拍快门声

在电子快门及机械快门连拍中，逐张关闭再打开播放器会引入约 110–150 ms 的属性拆建静默；旧版同步重触发在实机音频 DMA 硬件忙态（`0xf48a1c34`/`0xf48a1c1c` 未降落）下仍会因 `0x1003` 失败退回慢路径，表现为连拍约 2:1 吞音。

当前主线已升级为**硬件安全两阶段异步租约内 DMA 重触发 + AP 450.79 ms 静音尾 + `6.17–6.21` 连拍节奏/开机延迟/自动检视防卡死加固**：
- **CP 侧**：在音频轮询入口 `0xa55a48` 挂入 24B 门控 `audio_poll_gate`（`0xba52e8`，保留 `bad_sound` CRC 回退）-> `sound_audio_poll_hook`（`0x01045b00`）。连拍触发时发出 `0xbf` 停止并保持 Sysnd 租约，先经有界 MMIO 短自旋（`RW_IMMED_SPIN_MAX = 8192`）与 5 ms `sound_handoff_tick()` 步进等待硬件 `0xf48a1c34 == 0 && 0xf48a1c1c == 0`，再在原租约内调用 `0xa55d73` 从首采样重播（消除 20 ms 音频轮询量化导致的连拍节奏不均匀）；冷启动首张初始化期间到达的第 2 张由 `RW_DEFERRED` 延迟补发。**`6.17` 修复**：将 `busy()` 判据由 `p[0] != 0` 修正为 `p[0] > 1u`（消除 `PIN[0]==1` 对焦常驻预约导致后续自定义电子快门与对焦声永久静默的死锁），增加 100-tick 队列卡死看门狗并将 `drain()` 升级为强 CAS。**`6.21` 修复**：将 `.resgate` 上限精确收紧至 `0x00ba58e4`，防止覆盖紧邻 `0x00ba58e4..0x00ba5900` 的自动检视 `aspect_prereview_resident` 跳板导致电子快门 + 自动检视连拍卡死。
- **AP 侧**：`pad_shutter`（`0x9048e00`）将 `<= 400 ms` 快门声（slot 0）零补尾至 `450.79 ms`（`11168 B`），覆盖 3–10 fps 连拍与较长自定义 WAV（更新后建议重新导入一次快门 WAV 使新静音尾生效）；**`6.20/6.21` 修复**：新增 `0x08fb0c00` / `0x08fb0710` / `0x08fb4e28` 钩子与 `0x08fb25ac` 缩短回收等待（520 ms → 52 ms），并在冷启动收到 CP 就绪后立即拉起自定义声音服务，大幅降低开机/休眠唤醒首拍延迟并修复休眠后声音回收。

详见 [异步连拍快门声源码与布局](../../native/custom-sounds/burst/async/README.md)（旧版 2026-11-21 同步 `--burst` 配方仍保留于 [burst/README.md](../../native/custom-sounds/burst/README.md)）。

## 根目录快捷扫描与硬件曝光节拍同步

- **双路径扫描**：除 `PRIVATE/M4ROOT/GENERAL/SOUNDS/`（及 CFexpress `M4ROOT/GENERAL/SOUNDS/`）外，同步支持存储卡根目录 **`SOUND/`** 自动扫描与大小写不敏感去重（`SOUND/` 优先，`ap_media_dual_paths.c`），SD 与 CFexpress Type A 均免去深层路径；冷启动初始化延迟至系统就绪后执行以保证全新安装与冷启稳定。
- **硬件曝光节拍连拍同步与并发 `.bss` 安全隔离**：电子快门连拍进入稳态后，[`cp_shutter_burst_handoff.c`](../../native/custom-sounds/burst/async/cp_shutter_burst_handoff.c) 在 5 ms Sysnd 节拍上直接跟随 CP 物理曝光起始时间戳 `W(0x0143ac88)` 触发租约内重播并抑制迟到重复包，配合[方法 22（20/30 fps 高速连拍）](../22-high-speed-burst-20-30fps/README.md)保持均匀无抖动的快门声节奏；CP 异步交接队列上限设为 `CAP = 16`（`.bss` 总长 `696 B`，严格终止于 `0x01564d3c`，距 `buffer_audit` `0x01564fa0` 保留 `612 B` 安全裕量，见 [`cp_shutter_burst_handoff.ld`](../../native/custom-sounds/burst/async/cp_shutter_burst_handoff.ld)）并在空队列时重置 `queue.busy_ticks`，确保同时开启自定义快门声与自定义对焦声稳定无冲突。
- **低功耗 100 ms 策略节拍**：AP 侧自定义声音后台在保持 `10 Hz`（`100 ms`）`FUTEX_WAIT_PRIVATE` 空闲待机的同时，统一按 `100 ms` 周期对齐策略重扫节拍（`idle_tick`、`R_INIT` 与 `csnd_event_pump`），不增加额外待机唤醒（详见[方法 24：待机功耗优化](../24-standby-power-optimization/README.md)）。

## 源码与完整固件集成

[实现方法](IMPLEMENTATION.md)列出快门策略、目录拼接、菜单资源 ID、持久化、AP/CP 资源交接与音量的具体修改位置。[原生构建说明](../../native/custom-sounds/README.md)包含六模块编译、保持地址的后链接修改及当前策略源码的生成方式。

完整固件需要将 AP、MPR、全部语言资源和 CP 一起集成，重算容器与分区校验及签名，并通过支持的 SD 更新链同步 CP 的独立 NOR。组件 `cpapp-b.bin` 不是可直接刷入的整个分区。其他基线需重新核对地址、调用合同、内存归属和实际运行行为。

SD JSON／多槽 LUT 与声音共享 AP 注册器、GUI 生命周期、语言资源和 CP 启动／分派链，组合时遵守 [LUT 集成规则](../08-custom-lut/INTEGRATION.md)。不要以较早的独立 AP 或整套资源覆盖已经合入其他功能的组件。
