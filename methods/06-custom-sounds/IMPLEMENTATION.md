# 修改位置与实现方法

本说明对应[精确文件配方](../../a7m4/profiles/custom-sounds-reference.json)和[原生源码](../../native/custom-sounds/README.md)。以下地址均属于该参考布局的运行时 VA，不能当成其他程序的文件偏移；AP 必须通过 ELF `PT_LOAD` 映射，CP 平面文件偏移为 `VA - 0x108000`。协议 schema、资源 ID、会话代次与表 ID 是运行数据，不是报告的固件版本。

菜单资源遗漏的独立修复与最终包验证见 [menu-resource-repair.md](menu-resource-repair.md)。`a7m4.custom_sound` 的 `repair-resources` 只生成68个UXC资源，`verify-resources` 对最终提取目录核验全部哈希与文字；不覆盖已合并AP／CP／MPR。修复配方目标与现有完整声音配方相同，输入则绑定已确认的合并菜单资源布局。

## 文件与源码分工

| 修改对象 | 公开源码 / 配方 | 修改内容 |
|---|---|---|
| `/lib/appFw.so` | [runtime](../../native/custom-sounds/runtime/src)、[worker](../../native/custom-sounds/worker/src)、[volume](../../native/custom-sounds/volume/src)、[ui](../../native/custom-sounds/ui/src) | 菜单、SD WAV 导入、持久化、异步工作线程、事件去重、PCM 转码、资源恢复、音量及完成刷新 |
| `/lib/libmpr.so` | 文件配方中 `kind=fs,path=lib/libmpr.so` | 追加/暴露声音菜单字符串资源范围；不替换整个原厂资源系统 |
| `/share/app/string_*_horizontal.uxc` 与 `_vertical.uxc` | 文件配方的 68 个 UXC 条目 | 横竖语言银行新增标题、开关/默认/导入提示、音量标签；保持原有字符串索引语义 |
| `cpapp-b.bin` | [owner](../../native/custom-sounds/owner/src)、[cp-gain](../../native/custom-sounds/cp-gain/src)与文件配方 | 原厂事件旁路采样、私有交易/消息路由、原生短音资源覆盖、焦点回退和私有音量标量 |
| `updater/dat4` | 不在本方法允许的文件集合中 | 不修改、不读取、不生成内部固件版本号 |

## 1. 菜单接入与可选状态

将“自定义快门声”“自定义对焦声音”作为独立父项放入“拍摄 → 快门/静音”。两个父页分别绑定专有状态，不能直接把原厂 User 槽标题当作开关枚举，否则会出现未展开的 `User${v1}` 或“此功能当前被禁止”。

菜单不是只添加字符串：需要同时补齐 parent/leaf/option/profile 注册表、别名、枚举值到显示 ID 的映射、回调地址和 `R_AARCH64_RELATIVE` 项。导入/音量的 availability 读取已提交开关，默认对焦项仅对焦槽拥有。音量枚举的 1–10 对应 10%–100%，不是旧 User 槽编号。

AP 新代码/状态的主要分区：

| 模块 | 代码 VA | 状态 VA | 备注 |
|---|---|---|---|
| 菜单/存储 runtime | `0x8F92000` 起 | 链接计划列明 | 原厂 controller、文件列表与 POSIX/Fsys 适配 |
| 声音 worker | `0x8FB0000`–`0x8FB8000` | `0x8FF7000` 起 | 当前代码 29584 B、BSS 3992 B |
| 音量 sidecar | `0x8FB8000` 起 | `0x8FFF000` 起 | 独立 CRC 音量记录与原生菜单回调 |
| GUI 完成刷新 | `0x8FB9400` 起 | `0x8FFF100` 起 | 312 B 代码、8 B BSS |

原通用事件入口 `0x19D7998` 先完整执行原处理；只在私有声音父页 `1592/1595`、私有控制器 `0x2D7` 的周期事件 `0x20F0000` 检查异步提交完成。随后更新开关、导入、音量三个 profile（原更新入口 `0x1C1E98C`），调用原父页刷新 `0x221D418`。刷新只消费一次，不伪造方向键，不从存储线程调用 GUI。这样选择“关”后文字与灰色状态一起更新。

<a id="sound-shortcuts"></a>

### 自定键打开快门声和对焦声设置页

此修改适用于已包含声音菜单、两个按键绑定和菜单分派逻辑的 ILCE-7M4 组合 AP。故障表现为两项都能分配给机身按键，但从拍摄画面按下任一键，画面仍停在原处。

**定位实际注册的菜单。** 普通菜单分组保留了两个旧的两项描述。相机启动时，`/lib/appFw.so` 的子菜单注册代码（VA `0x08F90078`）从 `0x08FC0A60` 起读取两条 16 字节记录，每条的前 4 字节是菜单编号，`+0x08` 为描述指针。对照 ELF 动态表 `DT_RELA` 中指针位置的 `R_AARCH64_RELATIVE` 条目，取其 addend 作为描述的 ELF VA。快门声（1592）得到 `0x08FF8000`，对焦声（1595）得到 `0x08FF86E0`。两份描述在 `+0x64` 的子项数都是 3，对应开关、导入和音量。实体键读取这些描述的 `+0x68`；修复前两处均为无动作事件 `0x20000001`。

**修改四个小端 32 位字段。** 提取 `/lib/appFw.so`，确认其 SHA-256 为 `300a7fc678bcb1c427077281814711e6fb4ec49c365ce1f9b20fe12fdbe3c167`，在副本上按下表替换。文件偏移相对该 ELF 的开头，由包含目标 VA 的 `PT_LOAD` 按 `p_offset + (VA - p_vaddr)` 换算。

| 菜单 | 描述字段 | ELF VA | 文件偏移 | 原字节 | 新字节 |
|---|---|---|---|---|---|
| 快门声 1592 | 快捷键目标页 `+0x10` | `0x08FF8010` | `0x05E48010` | `CF 04 00 00` | `D7 02 00 00` |
| 快门声 1592 | 按下事件 `+0x68` | `0x08FF8068` | `0x05E48068` | `01 00 00 20` | `FE 00 16 02` |
| 对焦声 1595 | 快捷键目标页 `+0x10` | `0x08FF86F0` | `0x05E486F0` | `CF 04 00 00` | `D7 02 00 00` |
| 对焦声 1595 | 按下事件 `+0x68` | `0x08FF8748` | `0x05E48748` | `01 00 00 20` | `FF 00 16 02` |

写入后，两个键共用声音子菜单页 `0x2D7`；按下事件 `0x021600FE` 和 `0x021600FF` 分别选择快门声和对焦声。输出 AP 的 SHA-256 应为 `10c91a1c7f1c5d6504e5e7d66c70af5fbad5b273dc0622e1f47b2ca04b41646e`。回退时，在匹配此输出摘要的副本上恢复表中四处原字节，可得到原输入摘要。

**验证范围。** 从成品读回 AP，按实际重定位执行注册与实体键转换。离线回放覆盖照片和视频模式、两个父页及各自的开关、导入和音量入口。机身实测确认两个已绑定的快捷键分别打开对应声音设置页。

<a id="sound-fn-menu"></a>

### 将自定义快门声与对焦声接入 Fn 快捷菜单（快门/静音组）

在已具备自定义声音菜单与上述快捷键链路（`menu_request.S` 支持请求队列记录 `+0x12` 写入 `tag = 3 / 4` 分别拉起 `0x2217FD4(0x638)` 与 `0x2217FD4(0x63B)`）的组合 AP 上，可将两个声音父项加入 `Fn 菜单设置` 中与主菜单一致的「拍摄 → 快门/静音」分组：

| 修改位置（AP ELF VA） | 原值校验 | 写入内容 | 说明 |
|---|---|---|---|
| `0x03EFDCE0`（12 B） | `<3I>(7, 0x200607C, 6)` | `0x03EFDCE8` 数量 `6 → 8` | `Fn 菜单设置` 表 `0x03EFB588` 第 0 页（拍摄）第 7 组（快门/静音），原含 6 项 `[325, 327, 333, 335, 344, 345]` |
| `0x03EFDE6C`（64 B） | 全 0 空槽（槽位 6） | `<I>(1592)` + 60 B 静态/视频策略掩码（取自 `0x03F03258..0x03F03293`） | 登记自定义快门声（`MID 1592 / 0x638`） |
| `0x03EFDEAC`（64 B） | 全 0 空槽（槽位 7） | `<I>(1595)` + 同上 60 B 策略掩码 | 登记自定义对焦声（`MID 1595 / 0x63B`） |
| `0x08FC0408`、`0x08FF8008`（各 4 B） | 原文件夹描述符 `+0x08` 图标字段 | `0x02002F7D`（取自 `0x05962CC0 + 0x60`） | 绑定原厂「快门类型」图标 |
| `0x08FC0718`、`0x08FF86E8`（各 4 B） | 原文件夹描述符 `+0x08` 图标字段 | `0x02001D02`（取自 `0x05927610 + 0x60`） | 绑定原厂「对焦模式」图标 |
| `0x021AE62C`（4 B） | `bl 0x021ADB9C` | `bl port_fn_grid_req` | 与自定义创意外观共用 [`native/custom-lut/fn-menu/fn_grid_req.c`](../../native/custom-lut/fn-menu/fn_grid_req.c) |

当 Fn 12 宫格焦点项为 `1592` 或 `1595` 且请求页 `*s1 == 0x2D7` 时，`port_fn_grid_req` 将请求重写为 `0x2D6`，并在 `scene_mgr = *(pres + 0x180)` 原队列尾 `+0x12` 写入 `tag = 3`（快门声）或 `tag = 4`（对焦声）；其余原厂 `0x2D7` 菜单项原样透传。

**验证范围。** 已完成静态表与图标核对及双 ASLR（`0x0` / `0x7100000000`）离线指令回放，确认 `MID 1592/1595` 分别写入 `tag 3/4`、原厂 `MID 318/498` 原样透传，以及 Page 4 Group 60（声音选项）保持原厂状态；机身实测待验收。

## 2. WAV 文件列表与导入

安装后的 SD backend 使用原厂媒体信息与 Fsys，从当前卡的 `/PRIVATE/M4ROOT/GENERAL/SOUNDS/` 枚举 WAV。固定链接输入位于 `runtime/src/ap_sd_backend.c`，目录与内联长度修订由 `build-plan.json` 的 runtime 后链接操作明确应用。媒体状态是原生枚举，不可当成简单的 true/false；`FindFirst/FindNext` 对象需要独立 4 KiB 缓冲，不能用不足大小的栈对象。

保留原列表的移动、取消和确认调用合同；在原列表完成刷新后更新模型，避免“实际索引已变、橙色框未动”。声音页面隐藏旧 LUT 的日期/时间列，确认文字绑定音频文件和声音槽，不沿用“导入 LUT 到 UserN”。文件名显示来自已提交槽元数据。

输入由 `runtime/src/sound_core.c::ss_parse_wav` 严格解析 RIFF/chunk 长度、PCM 格式、采样率、通道、对齐与帧数。验证完成后才提交候选状态；不允许路径分隔符、目录跳转或格式错误内容冒充 WAV。导入后把完整 WAV 与名称保存到内部设置，不依赖下次开机仍插有同一张卡。

## 3. 持久化与提交边界

`ss_state` 保存两个槽的开关、名称、波形摘要/字节和 generation；序列化记录不含进程指针。`ap_runtime.c` 使用：

```text
/setting/csnd/settings.bin
/setting/csnd/settings.tmp
/setting/csnd/settings.bak
```

先写完整临时记录、检查实际写入和 fsync，再备份/改名并同步目录；失败保持原已提交状态。启动核验 schema、总长度、CRC、每槽波形 SHA-256、名称和 RIFF；主记录坏时尝试核验备份，不把坏数据标成成功。

音量使用同目录 `volume.bin/.tmp/.bak` 独立 sidecar，双槽初值为 50%。成功保存或恢复后才通知声音 worker。GUI 只排队，卡 I/O、转换和持久化不在合焦或快门中断/回调里执行。

## 4. 事件接入与播放格式

机械、电子前帘和电子快门共用曝光消息产生快门声音 job，使用同一声音槽、音频和音量。机械模式不再被 `ss_plan` 拦截；不能将快门按键、合焦回调或通知函数返回零直接当成曝光消息。`worker/src/event_runtime.c` 对 28 B 消息检查长度、类型和字段，再用槽、照片序号、成员和 ordinal 去重；32 项队列与 64 项去重缓存均有界，旧 revision/generation 的 job 不再播放。

合焦通道保持原生提示流程：原厂合焦音资源 ID 为 17，电子短音使用独立资源 4。照片同时合焦时二者不应共用一个槽。原厂路径能直接播放时不再由 AP 重复排队；回退路径只有在通过对应策略/资源合同后才替换。

不能直接把 WAV 文件头送给 Sysnd，也不能把录像/视频回放的 PCM 接口当成原厂短提示音接口。最终 `worker/src/convert.c` 把 PCM 混为单声道，用 Q24 FIR 重采样到 24 kHz，再编码成 format 0 的 f0 块：每 31 个样本用 1 B 块指数＋31 B 量化样本，尾部补齐并保留 64 B guard。输入、暂存和描述符不得重叠；转换不分配活动 DMA 资源、不使用浮点/SIMD。

### 转换结果缓存

组合 AP 的 `convert_tick` 调用原 `csnd_pcm_f0_volume`，按各槽保存的 WAV 和音量准备播放数据；随后沿原 PCM 拷贝和 AP/CP 交易完成发布。

当前组合 AP 通过[声音生命周期层](../../native/custom-sounds/lifecycle/README.md)保留原 WAV 转换入口。取得 PREPARED 后执行转换，再沿 COPY／COMMIT 发布；日常播放复用已经准备的内存音频。持久 F0 缓存包装不在当前声音调用路径中，LUT 基础编译缓存继续有效。

## 5. AP/CP 资源交易与重启恢复

CP 文件中 `0xBA5C80` 起的 owner 模块只处理私有协议；原回复消费、队列返回与资源注册表保持原调用合同。其 BSS 从 `0x1564840` 起。相关短音原入口包括播放 `0xA55998`、配置 `0xA55926`、停止 `0xA55F80` 与回调 `0x5DEB18`；所有跳板均需保留被覆盖原指令和 ARM/Thumb 状态。

每个声音槽使用三段连续 51200 B 原生 DMM 单元，两个槽共六个租约。执行顺序为：

```text
申请并核验六个新 CLAIM ACK
→ BIND（句柄/范围/容量/相邻/唯一性）
→ PREPARE（等待原生播放退休，不覆盖活动数据）
→ COPY（分段传输并统计长度/CRC）
→ COMMIT（核验 generation、长度、CRC、guard 与缓存清理）
→ POLICY/原生 Start → 原回复消费及自然退休
```

正常 OFF→ON 不一定清掉 AP 保存的数字句柄，而 CP 池可能已经重建。故障的关键是“旧数字还存在”不等于“仍归声音所有”。`worker/src/resource.c::reclaim_eligible` 只把完整 owner=0/phase=0、无有效旧租约、所有探测齐全的失效/异容量结果当作放弃旧引用的负面证据，再申请六个新租约。

尤其是编号被别的容量资源复用时，不释放、不读写、不借用这个旧编号。新 CLAIM ACK 与后续 BIND 才是新所有权依据。失败、BUSY 和超时走有界状态机，不通过清共享计数或缩短等待伪造成功，以免重现写卡不结束和 OFF/ON 失效。

## 6. 音量一致与原厂回退

`convert.c::csnd_pcm_f0_volume` 对两个槽采用同一数字增益：`volume_step/5` 乘以当前基准；50% 对应 1 倍、100% 对应 2 倍，并有整段峰值控制。增加幅度不等于任意录音的主观响度都相同。

原厂对焦和独立电子声还经过不同的 CP 音量消费者。`cp-gain/src/gain_scalar.S` 在 `0x1905E4` 的原消费者附近只对已认证私有 descriptor/cookie 选择一致标量；不能全局抬高原厂提示、录像或视频声音。新增采样/标量代码位于 `0xBA5000` 起，BSS 位于 `0x1564900`，结束 `0x1564A84`；相应映射/冷启动清零上界随之更新。只写 BSS 变量而不检查原清零循环会在再次开机时失败。

静音优先于两类播放。切换机械／电子快门不再持久关闭声音开关；用户手动关闭仍有效。原厂对焦提示、自定义对焦开关与“默认”按原有静音和 AF 模式规则工作。默认回退不依赖自定义资源必须成功初始化。

## 7. 机械快门、当前菜单与目录的具体修改

当前文件配方、原生 `installed.elf` 和下表采用同一套修改。固定 VA 的源码输入继续保留原布局，`build-plan.json` 的后链接操作在完整原编译段校验后应用策略和目录变更，避免缩短函数导致其他调用者地址移动。当前策略的等效 C 源可用 `tools/prepare_current_sound_sources.py` 生成；移植到其他布局时，应重新链接并核对全部调用者。

| 原 AP VA | 修改 | 作用 |
|---|---|---|
| `0x8F990F4` | 跳到 `0x8F99100` | 合法机械／前帘模式也可开启快门声 |
| `0x8F99430` | 跳到 `0x8F99498` | `ss_native_shutter_changed` 保留开关和持久化代次 |
| `0x8F996DC` | `NOP` | 曝光播放策略接受机械／前帘／电子模式 |
| `0x8F928F0` | 待处理关闭标志写入值改为零 | 快门类型通知不再排队自动关闭声音 |
| `0x8F98228` | `b.ne` 改为 `b.hi` | 菜单确认接受原生机械 0／电子 1，继续拒绝未知值 |
| `0x8F93378` / `0x8F936CC` | 前缀复制长度 25 → 31 | 扫描与读取都复制完整新目录 |
| `0x8F9338C` / `0x8F936DC` | 文件名起点 27 → 33 | 通配符和所选 WAV 接在新目录之后 |
| `0x8F9339C` / `0x8F936F8` | NUL 结束位置同步后移 | 保持字符串完整终止 |
| `0x8F9A18F` | `/PRIVATE/M4ROOT/GENERAL/SOUNDS/` | 使用共享常量后的原零填充空间，不扩大段或缓冲区 |

原生 `0x60A` 值 0 是机械快门（包含前帘选择），1 是电子快门。原 getter、枚举校验、静音规则和两个声音槽的布局保持。`SS_ELECTRONIC` 等既有内部枚举名作为 ABI 保留，当前含义是共用快门声音槽。

文字资源使用 `0x0200AB5C` 作为快门声菜单标题，`0x0200AB61` 作为音频导入确认。简体为“自定义快门声”，繁体为“自訂快門聲”，其他语言银行使用“Custom Shutter Sound”。在 68 份 UXC 中缩短对应文本并填零，保留索引、其他文字和文件大小。完整配方与资源独立修复输出相同目标文字；`verify-resources` 使用新的标题约定。

对已具有完整声音功能的精确 AP，可使用独立工具应用这组代码／目录修改：

```powershell
python -m a7m4.custom_sound_policy --input local/appFw.so --output output/appFw.sound-policy.so
```

支持的完整输入／输出 SHA-256 见 [策略配方](../../a7m4/profiles/custom-sound-policy.json)。本命令只输出 AP；标题更新仍需同步 68 个资源。`a7m4.custom_sound apply` 已包含本节的 AP／资源改动。与 LUT 组合时遵守 [AP 组件修改链](../08-custom-lut/reference-layout.json)，保留关闭页诊断入口移除和其他功能。

## 8. 对焦／快门双向抢占与连拍

当前组合布局使用 [handoff 源码](../../native/custom-sounds/handoff)与[精确 CP 配方](../../a7m4/profiles/custom-sound-handoff.json)。两个声音使用同一原生通道，交接必须先停止当前播放并完成释放，再设置下一段的资源和增益。

| CP 入口／区域 | 作用 |
|---|---|
| `0x5DDC24` | PIN 请求入口，在原仲裁前保存快门请求 |
| `0x5DEC74` | APP 请求入口，在原厂提前拒绝分支之前保存对焦请求 |
| `0x5DDD08` | 公共 begin 入口，保留从其他原生调用者进入的合同 |
| `0xBA55E0..0xBA5640` | 常驻门，只有声音可选页 READY 才进入新增代码 |
| `0x11EA10` / `0x11FB00` | 交接逻辑与三个入口包装，当前分别为 1440 / 84 字节 |
| `0x1564A84..0x1564F98` | 1300 字节交接状态，使用原 BODY 清零；不得覆盖 `0x1565000` 起的 Gamma 回退表 |

kind 4 和 17 的新 Start 都取消较早等待的这两类请求，以原 E005 回包结算。若当前对焦／快门声仍为 Start，则发同类型原生 Stop；如果已进入 Stop，只等原生 actor、属性回调和忙状态释放。Sysnd 原线程的周期回调随后派发最新一次，最多保留一个待播请求。没有新的触发时，最后一段自然结束，既不补播历史声音，也不另加松键强停。

APP、PIN 和 begin 请求保留各自入口。尤其不能只挂 common begin：原 APP admission 在另一声音活跃时可以直接返回，根本不调用它。延后 APP 请求仍调用原 APP admission，让原方法计算 mode 和处理参数。对象低两位只用于保存入口标签，派发和取消前均去掉标签。

`F57BAC` 是操作码，1 为 Start，2 为 Stop。原消费分支只处理 1；完成后的 Stop 残留不能当作待播声音，否则交接会永久等待。不通过清共享 busy、抢写活动缓冲或提前改增益来促成交接。

```powershell
python tools/build_sound_handoff.py --arm-gcc C:/tools/arm/bin/arm-none-eabi-gcc.exe --output output/sound-handoff
python -m a7m4.custom_sound_handoff --input local/integrated/cpapp-b.bin --output output/cpapp-b.handoff.bin
```

构建器核对公开源码、段布局、编译段摘要和未解析符号；组件工具核对完整输入、每个原字节范围、输出摘要及声音页预检 CRC。该入口仅用于配方列明的组合 CP，基础声音配方和其他布局必须先完成移植与原生生命周期核对。

## 9. 启动资源交接、预约取消与共享增益

当前组合在基础交接层之后应用 `a7m4.custom_sound_lifecycle`，同时修改 AP 与 CP，精确输入与输出见[配方](../../a7m4/profiles/custom-sound-lifecycle.json)。AP 的 `resource_policy.c` 保留临时策略读取失败时已有的资源租约，并通过原 OFF 事务取消已 PREPARED 的内容；每次实际播放的策略门继续使用原调用。

AP `prepare_resource.c` 在 PREPARE 返回 BUSY 时发原异步 focus Stop，即使该槽尚为 OFF；原 pending 计数确认结束后才重试。原生播放 Stop 不等同于 PIN 预约取消。CP 对资源准备期间的空闲 kind4 预约（state1、active0、四个 AudioIO actor 均0）调用原取消入口 `0x5DF43E`，让原属性与回调完成退休。

预约入口 `0x5DF3CE` 的检查到发布由共享 reader 覆盖；PREPARE writer 与它互斥，避免检查后再次发布预约。常驻门位于 `0xBA58C0`，只有声音可选页 READY 才进入新逻辑；未 READY 时走原厂函数。既有已接收 Start 在原属性回调中保持其资源租约，不因后到的准备动作而丢失完成路径。

连续对焦重播使用原 DMA Stop/Start 重置首采样，不重新设定已在使用的 PCM 和增益。增益读取复用同一共享 reader，独立释放只减一，保留外层 reader；音量百分比仍由原 WAV 转换器应用。没有清原生 busy、伪造完成回包或覆盖活动波形。

AP 扩展使用 `0x9049000`、`0x904A000`，原 `0x9030000` RX LOAD 在既有预留内延长。CP 交接逻辑、原生已接收回调、busy 检查与共享 reader 位于声音可选页的既有空间，新增 BSS 为0。`busy_reply.c` 只在 PREPARE/BUSY 回复中附带状态快照，不改变回复状态；标记覆盖 bit31，该位不能当成独立忙原因。不得占用 `0xBA5718` 的镜头 AF 辅助函数或 `0x1565000` 起的 Gamma 表。

```powershell
python tools/build_sound_lifecycle.py --arm-gcc C:/tools/arm/bin/arm-none-eabi-gcc.exe --zig C:/tools/zig/zig.exe --output output/sound-lifecycle
python -m a7m4.custom_sound_lifecycle --component ap --input local/integrated/appFw.cached.so --output output/appFw.sound-lifecycle.so
python -m a7m4.custom_sound_lifecycle --component cp --input output/cpapp-b.handoff.bin --output output/cpapp-b.sound-lifecycle.bin
```

English: apply the AP/CP lifecycle layer after the base handoff. AP preparation retains existing leases through transient policy-read failures and waits for native Stop completion. An idle focus reservation is cancelled through the original PIN API, while a shared reader covers reservation admission through publication. Repeated focus restarts native DMA with the same immutable waveform and gain. Gain readers release their own share without clearing an outer reader. Saved WAV conversion remains active, persistent F0-result reuse is disabled, and base LUT caching is preserved. Custom sounds may take a few seconds to become active after power-on.

## 10. 请求编号安全复用

`token_reuse.c`接入实际资源control的私有请求构建入口。原协议只有一个资源worker，每个请求只发送一次；原回复被消费、消息释放完成且动态队列排空后，才能进入下一请求的READY状态。

分配器只在READY且attempted为0时复用编号。已超时但逻辑退休的只读QUERY，其编号永久留在现有隔离表中，后续分配始终跳过；迟到回复继续由原消费路径识别并丢弃。正在进行或状态不确定的事务不改编号、不重发，原队列、会话、隔离表及资源租约不被清空。

这修正了后台请求到达16位编号上界后，声音管理器进入全局暂停、两类声音一起失效且切回AF也无法恢复的问题。MF的正常播放策略保持：它抑制对焦提示，快门声音继续由曝光事件控制。

| AP VA | 接入 |
|---|---|
| `0x8FB5B84` | 私有请求构建入口跳转 |
| `0x904B000` | 212字节编号分配及原入口trampoline |
| `0x8FB5B88` | 执行被保留的原栈指令后返回原函数 |

此层沿用现有RX预留，不新增BSS，也不修改CP协议。完整AP输出身份及LUT共享LOAD长度见[组件配方](../../a7m4/profiles/custom-sound-lifecycle.json)与[组合布局](../08-custom-lut/reference-layout.json)。构建与应用沿用第9节命令，使用当前公开源码和配方一起生成组件。

English: the allocator reuses identifiers only after the original ACK, free and queue-drain completion boundary. Timed-out read-only queries retain permanently excluded tokens, and late replies remain under the existing discard path. Pending and uncertain transactions retain their identity and are never resent. The AP-only change addresses both custom sounds entering a global pause when the private request counter reaches its boundary; it preserves the CP protocol and normal MF policy.

## 11. 硬件安全异步连拍快门声重触发（主线 6.03+）

旧版同步连拍重触发在 `restart_same_clip()` 中连续调用 `dma_stop(0)`（`0xa56c57`）与 `dma_start(0)`（`0xa55d73 -> 0xa56bb2`）。实机硬件执行 `0xbf` 停止命令期间会置起 `0xf48a1c34`（命令忙）并保持 `0xf48a1c1c`（运行中），导致紧邻的 `0xa56bb2` 返回错误 `2`（`0xa55d73` 返回 `0x1003`），被迫经 `retire_pair()` 退化至原生 Stop 与属性拆建（约 110–150 ms 静默），造成电子/机械连拍约 2:1 吞音。

新实现改为两阶段异步租约内重触发并延长 AP 静音尾（源码见 [native/custom-sounds/burst/async/](../../native/custom-sounds/burst/async/README.md)）：

| 侧 | 地址 / 范围 | 作用 |
|---|---|---|
| CP | `0x00A55A48` | 原生音频轮询跳转 `b.w audio_poll_gate`（原指令 `00f000b8`） |
| CP | `0x00BA52E8..0x00BA5300` | 24B 常驻门控 `.pollgate`（检查 `0x1565f08 == 1`，`bad_sound` 时直接回退 `0x00A55A4C`） |
| CP | `0x01045B00..0x01046000` | `.shutter_ext`（`sound_audio_poll_hook` / `begin_in_lease_rewind` / `issue_dma_start_in_lease` / `sound_handoff_tick`，位于 CP 扩展启动映射页尾部，与 `cp_ext .text 0x010457A0..0x01045B00` 隔离） |
| CP | `0x0011EA10..0x0011F000` / `0x00BA51EC` | 声音页核心交接代码与重算后的声音页 CRC（`~crc32(0x11e000..0x120000)`） |
| CP | `0x01564A84..0x01564FA8` | 既有声音 BSS 尾部新增 16B 异步重播状态（`RW_IDLE/RW_STOPPING/RW_DEFERRED/RW_POST_START`） |
| AP | `0x09048E00..0x09049000` | `pad_shutter`（由 `0x08FB31F4` 调用，ASLR 安全）：将 slot 0 中 `<= 310` 块（约 400 ms）快门声零补尾至 `349` 块（`11168 B` / `450.79 ms @ 24 kHz`），slot 1 对焦声透传 |

English: replaces synchronous `dma_stop(0) + dma_start(0)` with an async poll-driven in-lease DMA rewind hooked at `0x00A55A48 -> audio_poll_gate (0x00BA52E8) -> sound_audio_poll_hook (0x01045B00)` while preserving the `0x01565F08 == 1` `bad_sound` CRC gate (`0x00BA51EC`), plus extends AP `pad_shutter` (`0x09048E00`) to `450.79 ms` (`11168 B`) for shutter clips up to ~400 ms. Verified in hardware-busy Unicorn emulation and confirmed on an ILCE-7M4 camera.

## 配方复核方法与验证边界

`a7m4/custom_sound.py` 对每个输入先做完整 SHA-256，再重建 COPY/ADD 操作，核对完整输出 SHA-256。所有文件预检通过才建立新输出目录。`tools/build_custom_sound_native.py` 则从公开源码构建六个 ELF，检查已定义符号、每个分配段地址/长度与源编译摘要；应用已列明 post-link 细补丁后再核对最终安装段摘要。

runtime 与 CP owner 的少量后链接差异已单列在 `build-plan.json` 的 `post_link_ops`，不能忽略它们而把较早 C 源直接替代当前安装段。完整镜像配方还包括菜单元数据、重定位表、原生消息跳板与语言银行，不是六个 ELF 的简单拼接。

证据 → 结论 → 使用路径：公开源码清单/模块验证和 71 个完整文件摘要证明此配方能复现列明参考布局的声音实现；C/Python 测试证明覆盖的解析、策略、持久化拒绝与输出保护行为；机内听音/重启反馈属于既有单机测试。新的地址布局或与其他补丁重新组合，仍需重新完成 AP/CP 原指令验证、完整包检查与实机验收。
