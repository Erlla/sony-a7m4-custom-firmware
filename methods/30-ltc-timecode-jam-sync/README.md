# 方法 30：3.5mm 麦口一键 LTC 时间码同步与 S&Q Free-Run 追赶

[English](README.en.md) · [原生源码与实现说明](../../native/ltc-timecode-jam-sync/README.md) · [布局清单](../../native/ltc-timecode-jam-sync/reference-layout.json) · [Windows PC LTC 发生器](../../native/ltc-timecode-jam-sync/pc_ltc_generator.py) · [返回新增功能](../../README.md#二修改方法)

Sony ILCE-7M4（A7 IV）原厂无专用时间码接口，多机位拍摄通常只能将音频 LTC 录进音轨再后期转码对齐。本方法在 **`拍摄 → TC/UB → 3.5mm LTC同步`**（`Group 0x0a`，`MID 170 / pub 0x0a9`）新增一键式 **3.5mm 麦克风口 SMPTE 12M LTC 时间码 Jam-Sync** 功能，并配套 **S&Q 退出自动 Free-Run 时间码追赶** 与 **零依赖 Windows PC 声卡 LTC 发生器（[`pc_ltc_generator.py`](../../native/ltc-timecode-jam-sync/pc_ltc_generator.py)）**，待机 0% CPU 占用，同步完成后拔掉时间码线即可自由连接常规麦克风并继续由机身晶振保持 `Free Run` 时间码运行。

---

## 系统架构与同步链路

```mermaid
flowchart TD
    subgraph SRC["外部 LTC 时间码源 (3.5mm 红色麦克风口)"]
        EXT["专业时间码器 (Tentacle Sync E / Deity TC-1 / UltraSync ONE)
或零依赖 Windows 工具 pc_ltc_generator.py (ctypes winmm, -24 dBFS 安全电平)"]
    end

    subgraph AP["AP 侧：一键 LTC 解码、延迟补偿与 S&Q 追赶引擎 (ltc_sync_ap.c + ltc_proto.h)"]
        MENU["拍摄 -> TC/UB -> 3.5mm LTC同步 (Group 0x0a[6], MID 170 / pub 0x0a9)
34 语种 UXC 0x0204E918..0x0204E923
右侧实时显示: 按OK同步 -> 检测中... -> 已同步时间码 (如 30DF 14:32:05;12)"]
        AUDIO["音频前端自动辅助 (全路径无条件还原)
临时切换 3.5mm 外置麦输入 (0x0334) / 解除静音 (0x0322) / 关闭风噪 (0x033F) / 抬升电平 (0x0339)
借用 ADT flow[5] (0x827F0741) 采集 48 kHz 16-bit 立体声 PCM (同步释放 DMM 单元)"]
        DEC["纯定点双声道 SMPTE 12M 双向解码器 (0 FP/SIMD)
左右声道独立解码 23.976 / 24 / 25 / 29.97 NDF / 29.97 DF / 30 fps (兼容 50p/60p)
锁定连续 2 帧单调 LTC + 80 ms 标定流水线延迟补偿 + nanosleep 帧边沿对齐"]
        WRITE["同步写入 CP InfraBB (UIPC 0x200D)
自动对齐 Preset(0x0400) / DF-NDF(0x0401) / Free Run(0x0402) + SET_TC(0x0404)
实时重绘 TC/UB 菜单与 OSD，后续 MP4 tmcd 轨道即时生效"]
        SQ["S&Q Free-Run 时间码自动追赶
记录离开普通视频时的精准实时时间码与时钟锚点 (支持休眠跨天 udate 差值)
从 S&Q 返回普通视频并稳定后自动计算真实流逝帧数并补发 SET_TC 追平"]
        MENU --> AUDIO --> DEC --> WRITE
        SQ --> WRITE
    end

    subgraph CP["CP 侧：只读实时时间码查询桥 (ltc_tc_cp.c)"]
        GETTC["0xE9 'LTCT' 只读 GET_TC (队列 0x90030001, 复用现有 RX 钩子, 0 空闲 CPU)
无锁双通防撕裂读取 CP 实时二进制 TC (0x0106B078) 与 sTCMode/fps_idx/sq_flag"]
    end

    EXT -->|"3.5mm TRS 音频线"| AUDIO
    SQ <-->|"0xE9 'LTCT' (16 B 请求 / 32 B 回复)"| GETTC
```

---

## 核心特性与设计说明

1. **全帧率与双声道兼容（待机 0% 额外功耗）**：
   - 自动识别 **23.976 / 24 / 25 / 29.97 NDF / 29.97 DF / 30 fps** 标准 SMPTE 12M LTC 信号（并自动匹配机内 **50p** `FF=0..24` 与 **60p** `FF=0..29`）。
   - 左右声道完全独立解码，支持单声道 LTC 线（另一声道接参考麦或悬空）。
   - 未点击同步时零音频流挂载、零 mmap、零 CPU 唤醒。
2. **音频前端自动辅助与全路径安全还原**：
   - 即使机身关闭了 `音频录制`、处于 **S&Q** 模式、开启了 `减少风声噪点`，或将麦口录音电平调得很低（`< 4`），点击同步时均自动临时切换 3.5mm 外麦并解除静音/关闭风噪/抬升增益；无论同步成功、检测超时、电平异常还是热休眠中断，都会无条件恢复原始音频参数。
3. **S&Q 退出 Free-Run 时间码自动追赶（AP + CP 只读 `0xE9 "LTCT"`，兼容 RAW 开关与载波切换）**：
   - 原厂相机进入 S&Q 时会暂停 CP Free-Run 时间码递增；通过 CP 侧只读查询通道 [`ltc_tc_cp.c`](../../native/ltc-timecode-jam-sync/ltc_tc_cp.c)（复用既有接收钩子，对 CP 时间码全局内存严格只读），AP 在切入 S&Q 前锚定真实时间码与单调/日历时钟（包含关机/暖休眠期间流逝时长），切回普通视频模式后经 `1500 ms` 入口宽限与 `650 ms` 载波切换稳态等待（同时监听 RAW 开启/关闭、MR 切换与扩展模式忙态 `k32_carrier_busy`，支持快速往返切挡与 `FIRING` 重试），自动以 O(1) DF/NDF 算法补齐流逝帧数，维持多机位 `Free Run` 连续性。
4. **配套零依赖 Windows PC 声卡 LTC 发生器**：
   - [`native/ltc-timecode-jam-sync/pc_ltc_generator.py`](../../native/ltc-timecode-jam-sync/pc_ltc_generator.py) 仅使用 Python 3 标准库（`ctypes` + `winmm.dll` 4 缓冲环形输出），支持直连电脑耳机口发实时时间码（含 `--wallclock` 对齐本机时钟）或导出 48 kHz WAV 测试文件，默认 **`-24 dBFS`** 对相机 3.5mm 麦口安全不削波。

---

## 使用方式

### 1. 外部硬件时间码器或 PC 声卡连接

- **专业时间码器**：将 Tentacle Sync E / Deity TC-1 / UltraSync ONE 等设备的 3.5mm 线（麦克风电平输出）接入 A7M4 红色 **3.5mm 麦克风口（MIC）**。
- **Windows 电脑直连（无需专业硬件）**：用一根 3.5mm TRS 公对公音频线连接电脑耳机口与相机 MIC 口，电脑音量设为 30%–50%，运行：

```powershell
# 查看音频输出设备
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --list-devices

# NTSC 29.97 DF（实时同步电脑系统时间，安全电平 -24 dBFS）
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 29.97df --wallclock --dbfs -24

# PAL 25p（从指定时间码开始）
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 25 --start 01:23:45:00 --dbfs -24

# 导出 10 秒 23.976 fps 测试 WAV 文件
python native/ltc-timecode-jam-sync/pc_ltc_generator.py --fps 23.976 --start 10:00:00:00 --duration 10 --wav ltc_23976.wav
```

### 2. 在相机上一键同步

1. 将相机切至 **视频（Movie）** 或 **S&Q** 待机模式（录像中或 USB 流式传输开启时自动拦截提示）。
2. 进入 **`MENU → 拍摄 → TC/UB → 3.5mm LTC同步`**（右侧显示 `按OK同步`），按下 **OK / 右键**。
3. 右侧短暂显示 `检测中...`（约 0.2–0.4 秒锁定连续 2 帧），随后弹出 **`LTC时间码同步成功`** 并将右侧数值刷新为已同步的时间码（自动切换至 `Preset` + `Free Run` + 对应 `DF/NDF`）。
4. 拔下时间码线（可换回外接麦克风），直接开始拍摄，后续 MP4 的 `tmcd` 轨道与取景 OSD 均按同步后的 `Free Run` 时间码连续运行。

---

## 源码布局与验证边界

- **原生源码目录**：[`native/ltc-timecode-jam-sync/`](../../native/ltc-timecode-jam-sync/README.md)（含 `ltc_proto.h`、`ltc_sync_ap.{c,h}`、`ltc_tc_cp.c`、`pc_ltc_generator.py`、`reference-layout.json`）。
- **验证范围**：
  - 端到端离线回归验证通过：由 `pc_ltc_generator.py` 生成全帧率矩阵波形送入真实编译的 AArch64 `ltc_sync_ap`（2× ASLR Unicorn）完成双声道解码、DF/NDF 校验、ADT/DMM 零泄漏、音频前端保存/恢复、UIPC `0x200D` 写入、CP `0xE9 "LTCT"` 双通无撕裂读取及 S&Q 退出 Free-Run 追赶验证。
- **边界说明**：
  - 仅支持视频 / S&Q 待机模式，不支持在录制中或开启 USB 流式传输时同步；
  - 同步完成后时间码由机身内部晶振保持运行（存在常规机身晶振温漂，建议长时间多机位拍摄每隔数小时重新一键 Jam-Sync 一次）；
  - 不同外部音源的输出延迟略有差异，已按 A7M4 3.5mm 麦口链默认标定 `80 ms` 流水线补偿，具体帧级精度以实际多机位实拍打板核验为准。
