# 方法 20：实时曝光波形图 V2 与直方图水平线叠加

[English](README.en.md) · [原生源码与构建说明](../../native/exposure-waveform-v2/README.md) · [布局清单](../../native/exposure-waveform-v2/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

本方法移植并适配自 [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) 的**实时曝光波形图 V2（Real-Time Exposure Waveform V2）**与 **`显示选项` 内的「直方图水平线」叠加开关**，针对 Sony ILCE-7M4（A7 IV）统一主线完成底层地址、纵横比与 OpenGate 3:2 感知、EVF/LCD DISP 可见性表及 34 语种原生 UXC 菜单适配（同源的副厂镜头白平衡矫正见[方法 27](../27-third-party-lens-wb/README.md)）。

---

## 实机展示

同时开启 `设置 → 显示选项` 中的 **「波形图显示」** 与 **「直方图水平线」** 后，实时取景 DISP 直方图页同步呈现右下角实时曝光波形图 V2（`0–50–100`）与画面中央原厂双轴电子水平仪：

![实时曝光波形图 V2 与原厂双轴电子水平仪同时显示实拍效果](images/waveform-v2-level-overlay.jpg)

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph CP["CP 侧：1200+ 分区 OPD 测光采样与 WFM3 打包 (cpapp-b.bin .stream @ 0x02AF8000)"]
        OPD["1. OPD 测光发布钩子 (0x002B402A) + VSYNC arm (0x00AA8A96)
按 A7M4 实测参数缩放 (OPD_SCALE_B2C=0x01A0C4C2, BLACK_FLOOR=5)
结合 10 种拍照纵横比 (0..3 原生 + 4..9 位于 0x0011D000)
与 OpenGate 3:2 视频状态 (0x00117100) 裁剪有效统计区"]
        VDF["2. VDF 分频钳位 (0x0062BCA2, <=2) & 通知尾包 (0x001A8CE6)
在实时取景直方图通知 pkt+0x10a 附加 748 B 'WFM3' 帧
超时自动清零；RW 状态位于 0x001178C0..0x00117EB4"]
        ORX["3. 机身方向接收钩子 (0x00425EFA, 队列 0x90030001)
接收 AP 下发 12 B 'WFMO' (0xe8) 横竖屏与翻转屏镜像方向"]
        OPD --> VDF
        ORX -.-> OPD
    end

    subgraph AP["AP 侧：实时波形图 V2 渲染、热切换与电子水平仪叠加 (appFw.so PH[28..29])"]
        RX["4. 实时直方图通知拦截 (0x035C1490 -> wfm2_ap_on_notify)
三缓冲解析 'WFM3' 帧，不干扰原厂直方图前段载荷"]
        UI["5. view_histogram_data::setup/update (0x018856FC / 0x018857D4)
开启时绘制实时曝光波形图 (10 种纵横比等比画框, 误差 <0.37%)
支持开/关即时热切换还原原厂直方图控件与图标
回放 Y/R/G/B 直方图 (geom_idx 5..8) 100% 保持原厂路径"]
        MENU["6. 设置 → 显示选项 (Group 0x3a, 34 份原生 UXC 0x0204E8C0..0x0204E8C7)
[11] 波形图显示 (MID 0x0443 / apid 0x081B)
[12] 直方图水平线 (MID 0x0446 / apid 0x081D, 替换休眠 MID 0x0444)"]
        LVL["7. DISP 直方图页电子水平仪叠加 (A7M4 EVF/LCD 独立钩子)
EVF @ 0x0218538C (5 列表, x1==30)
LCD @ 0x02195FE4 (8 列表, w1==5)"]
        RX --> UI
        MENU --> UI
        MENU --> LVL
    end

    VDF -->|"UIPC 直方图通知 + 748 B 'WFM3' 尾包"| RX
    UI -.->|"0xe8 'WFMO' (横屏 / CW90 / CCW90 / 翻转镜像 mapping==4)"| ORX
```

---

## 核心特性与 A7M4 专属适配

### 1. 实时曝光波形图 V2（`设置 → 显示选项 → 波形图显示`）

- **1200+ 分区真测光波形**：直接读取 CP 实时 OPD 分区测光矩阵（`smap`），在取景界面 DISP 直方图页实时绘制星点/条柱（Stars-and-Bars）亮度分布波形图，直观呈现画面从左到右各区域的曝光与高光裁切情况。
- **全纵横比与 OpenGate 3:2 适配**：
  - 完整支持 A7M4 原生 4 种纵横比（`3:2`、`16:9`、`4:3`、`1:1`）以及[方法 7 自定义纵横比](../07-custom-aspect-ratios/README.md)的 6 种画幅（`17:6`、`65:24`、`5:4`、`7:6`、`21:9 (7:3)`、`2.35:1 (47:20)`，读取 `0x0011D000`）；
  - 视频模式下自动读取 `0x00117100` OpenGate 状态，在 [OpenGate 3:2](../11-open-gate/README.md)（`4K / 5.7K / 3.5K OG`）下自动匹配 3:2 有效取景区；
  - 波形画框在 `217×101` 容器内按 10 种画幅等比自适应（比例误差 `< 0.37%`）。
- **横竖屏与翻转屏同步**：AP 监测机身方向寄存器与翻转屏镜像状态（`mapping == 4`），通过 `0xe8 "WFMO"` 消息实时通知 CP 旋转/镜像波形采样轴，横拍、左右竖拍（CW90/CCW90）及自拍翻转均保持左右对应。
- **即时热切换 + 关闭零 OPD 功耗门控 + 回放 100% 保持原厂**：
  - 菜单开关可即时热切换，关闭后自动还原原厂直方图控件与图标，无需重启；
  - `0xe8 "WFMO"` ver 2 同步向 CP 下发 `波形图显示` 开关位：关闭时 CP 直接跳过 `48×30` OPD 波形网格计算并清零 `WFM3` 尾包，降低待机与常规拍摄 CP 负载，同时保持原厂 128-bin 亮度直方图、直方图水平线与 STR 唤醒自愈重同步（详见[方法 24：待机功耗优化](../24-standby-power-optimization/README.md)）；
  - **回放界面 Y/R/G/B 四通道直方图（`geom_idx 5..8`）完全直通原厂**，不被波形图接管。

### 2. 「直方图水平线」叠加开关（`设置 → 显示选项 → 直方图水平线`）

- 位于 `设置 → 显示选项` 中 **`波形图显示` 正下方**（将原厂休眠槽位 `MID 0x0444` 与 `MID 0x0446` 交换至 `Group 0x3a[12]` 并同步更新 `TableA`，默认关闭以兼容出厂 NVRAM `0`）。
- 分别挂钩 A7M4 的 **EVF（`0x0218538c`，5 列可见性表 `x1 == 30`）** 与 **LCD（`0x02195fe4`，8 列可见性表 `w1 == 5`）** DISP 直方图列可见性检查（注意：A7M4 的 EVF/LCD 表结构与 A7R5 相反）。
- 开启后，无论是使用**原厂直方图**还是**实时曝光波形图 V2**，切到 DISP 直方图页都会同时叠加显示索尼原厂双轴电子水平仪；已将 `wfm2_native_081d_val` 绑定至 `APID 0x081d .set`（`0x07ff1a40`）、移除 `master_rules[0x0d03]` 省电互斥岛并解除 `MID 0x0446` 置灰，确保照片、视频待机以及 **视频录制期间** 均持续可见可用。
- CP 侧共享接收钩子 [`wfm2_cp_hooks.S`](../../native/exposure-waveform-v2/wfm2_cp_hooks.S)（`0x00425efa`）同步多路复用分发 `0xE8 "WFMO"`（波形图方向/开关）、`0xE7 "LWBC"`（[方法 27](../27-third-party-lens-wb/README.md)）、`0xE6 "BLBT"`（[方法 28](../28-bulb-timer/README.md)）与 `0xE9 "LTCT"`（[方法 30](../30-ltc-timecode-jam-sync/README.md)），零新增桥接开销。

### 3. 原生 34 语种 UXC 集成（零字体挂钩）

- 菜单标题与帮助文本直接写入全部 34 份共享 `string_*.uxc`（ID `0x0204E8C0..0x0204E8C7`，包含简中、繁中、日文与英文原生翻译），无需挂钩 `TextSprite::setString`。

---

## 使用方式

1. 进入 **`MENU → 设置 → 显示选项`**：
   - 将 **`波形图显示`** 设为 **`开`**（默认关闭时显示原厂直方图）；
   - 按需将正下方的 **`直方图水平线`** 设为 **`开`**。
2. 回到拍摄取景界面，按 **`DISP`** 键切换至直方图页面：
   - 可实时查看全画面横向曝光波形图，并在开启「直方图水平线」时同步使用原厂双轴电子水平仪；
   - 进入相册回放照片并按 **`DISP`** 切换信息页，仍保持原厂 Y/R/G/B 亮度与 RGB 直方图。

---

## 验证范围与已知边界

- **离线仿真验证**：
  - CP 侧（Unicorn ARM Thumb-2）：验证全部 5 处钩子、`"WFM3"` 尾包构造、10 种拍照纵横比与 OpenGate 3:2 边界、超时清零、以及 `0xe8 "WFMO"` 方向接收；
  - AP 侧（Unicorn ARM64 双 ASLR 基址 `0x7000000000` / `0x7f12340000`）：验证 `0x081b`/`0x081d` 参数校验器、EVF/LCD 电子水平仪叠加、回放 `geom_idx 5..8` 原厂直通、全纵横比 2938 矩形绘制、翻转屏 `mapping == 4` 镜像及 `开 → 关 → 开` 热切换；零非法重定位、零 Cortex-A53 不支持的 LSE 原子指令。
- **实机验证（Sony ILCE-7M4 统一主线 `6.39`）**：
  - 已在 ILCE-7M4 实机验证 `波形图显示`、`直方图水平线` 与自动检视修复三项功能全部正常，并经实机实时内存 `ulogio` 确认 4K FF 录制仍锁定 `0x5002`（`3504×2336`，STP `3504×2304`，零降级）。
- **边界说明**：
  - 仅适用于已核对的 Sony ILCE-7M4（A7 IV）`6.02` 衍生统一主线布局；
  - 波形数据来源于 CP 硬件 1200+ 分区 OPD 测光矩阵（近似实时曝光分布与高光趋势），并非像素级 10-bit SDI 外录波形示波器；
  - 同源的副厂镜头白平衡矫正功能独立成篇，见[方法 27：副厂镜头白平衡矫正](../27-third-party-lens-wb/README.md)。

## 致谢

核心架构、`"WFM3"` 协议与波形/水平仪叠加思路移植自 [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware)，特此致谢。
