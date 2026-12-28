# 方法 22：高速连拍（电子快门 Hi+：全画幅 20 fps / APS-C 30 fps）

[English](README.en.md) · [原生源码与实现说明](../../native/high-speed-burst/README.md) · [布局清单](../../native/high-speed-burst/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

Sony ILCE-7M4（A7 IV）搭载的 **IMX710（33 MP BSI-CMOS）** 在原厂固件中已内建出厂标定的高速 12-bit 静态读出模式——全画幅 **`0xA100`**（`7008×4672`，读出 **`33.17 ms` / 理论上限 `30.15 fps`**）与 APS-C **`0xA130`**（`4608×3072`，读出 **`22.34 ms` / 理论上限 `44.76 fps`**）。

本方法在不超频传感器、不改动原厂寄存器表与出厂 NV 备份的前提下，在 **`拍摄 → 拍摄模式 → 高速连拍`** 新增原生开关，按需解锁 **全画幅 20 fps / APS-C 30 fps** 电子快门 `Hi+` 高速连拍（支持 **12-bit 压缩 RAW**、**无损压缩 RAW S/M/L** 与 **纯 JPEG**），关闭开关或使用机械快门 / 未压缩 RAW / 单拍 / 阶段曝光时 100% 保持原厂行为。

---

## 系统架构与核心加速链路

```mermaid
flowchart TD
    subgraph AP["AP 侧：原生菜单与持久化 (appFw.so + 34 份 UXC)"]
        MENU["拍摄 -> 拍摄模式 -> 高速连拍 (MID 0x123 / Group 0x05[4])
34 语种 UXC 0x0204E8C8..0x0204E8CB (仅静态模式可见)
开 / 关直控，经 0x050bbec4 绕过原厂 PRM 写入 (零 NVRAM 污染)"]
        BRIDGE["hsb_ap.c (CMD 0x4000 'HSB1' @ 0x90030001)
原子持久化 /setting/hsb.bin (28 B + IEEE CRC32)
事件驱动 STR 唤醒重同步 (cp_ready + 10 tick 稳态保护)"]
        MENU --> BRIDGE
    end

    subgraph CP["CP 侧：电子快门 Hi+ 专属加速引擎 (CPAPP-B.BIN: hsb_cp.c + hsb_cp_hooks.S)"]
        GATE["1. 严格资格门控 + 未折叠双卡槽流解析
仅电子快门 (0x1408==1) + 连拍 Hi+ (0x54==3) + 权威 [ctx+0x694] 校验
读取双卡槽未折叠格式 (+0x53ED/+0x53F5): 放行 cRAW(0) / Lossless S/M/L(2) / 纯 JPEG
未压缩 RAW(1) / 机械快门 / HEIF / 阶段曝光 100% 原厂直通"]
        PROMO["2. Lossless S/M/L 12-bit 读出提升 (Hook 10a/10b)
同步提升 SelectStillSensorMode & SyncTask -> 0xA100/0xA130 (33.17 / 22.34 ms)"]
        TIMING["3. 多级时序管线加速 (单 8B lr 分派桥 hsb_opt_dispatch_bridge)
Hook 3 (0x00415EC0): 帧间隔 100 ms -> 50 ms (FF) / 33 ms (APS-C)
Hook 4/5 (0x00421092/0x00420B50): NCE 裕度 10->4 ms + 消除 +20/+16.7 ms VD 停顿
Hook 6/7 (0x004053F8/0x003F2CD8): 无竞态跳过 DoubleEncode + 解除 40% BWLimit
Hook 8a/8b (0x0041062A/0x00772CBA): Shot 2..N 作用域化 Short-V (div=2, SGC1 安全行底)
PreAlloc 50->2 ms (0x003F3EAA) + ReleaseLock 0x80 无竞态脉宽恢复"]
        GATE --> PROMO --> TIMING
    end

    BRIDGE -->|"CMD 0x4000 'HSB1'"| GATE
    TIMING --> OUT["电子快门 Hi+ 连拍: 全画幅 20 fps / APS-C 30 fps
同步配合硬件曝光节拍快门声 (方法 06)"]
```

---

## 支持的拍摄格式与规格对比

| 拍摄画幅 | 传感器读出模式 | 读出耗时 | 支持格式（电子快门 `Hi+`） | 目标帧率 / 周期 | 原厂 490 MB RAW 缓冲池（`DmmCfg.bin`） |
|---|---|---:|---|---|---|
| **全画幅（FF）** | `0xA100`（`7008×4672` 12-bit） | `33.17 ms` | 压缩 RAW（cRAW）、无损压缩 RAW（S/M/L）、纯 JPEG | **20 fps**（`50 ms`） | `14 × 35 MB`（`0x50505`，CFexpress Type A 可长连拍） |
| **APS-C / Super 35** | `0xA130`（`4608×3072` 12-bit） | `22.34 ms` | 压缩 RAW（cRAW）、无损压缩 RAW（S/M/L）、纯 JPEG | **30 fps**（`33.3 ms`） | `28 × 17.5 MB`（`0x50504`，CFexpress Type A 可长连拍） |
| 未压缩 RAW / 机械快门 / 纯 HEIF / 单拍 / 阶段曝光 | 保持原厂（`0xA000` / `0xA030` 等） | 原厂 | 不拦截、不修改 | **100% 原厂速度** | 100% 原厂路径 |

- **双卡槽无损压缩 RAW（S/M/L）精确识别**：直接解析未折叠双卡槽流格式（`+0x53E8/+0x53ED` 与 `+0x53F0/+0x53F5`），同步提升 `SelectStillSensorMode` 与 `SyncTask` 至原生 12-bit 模式；混插未压缩 RAW 时自动安全回退原厂 14-bit。
- **SGC1 安全行底与硬件曝光快门声联动**：首张（Shot 1）保留原厂模式切入稳定期，第 2 张起以 `div=2` 作用域化 `Short-V`（FF `360` 对 / `4.90 ms`，APS-C `312` 对 / `4.23 ms`）杜绝底部 SGC1 条带；并配合[方法 06（自定义快门声）](../06-custom-sounds/README.md)的 CP 硬件曝光时间戳 `W(0x0143ac88)` 同步，使连拍电子快门声跟随真实物理曝光平稳触发。
- **App / 远控连接自动暂退原厂连拍（无缝避让，零配置改动）**：`hsb_ap.c` 通过无锁 `ap_remote_app_active()`（`ap_power_opt.c` 6 个正向活跃会话标量，不含反向极性 `ptp_ip_connect_state`）监测 **Creators' App / Imaging Edge Mobile / 后台与单传模式 / USB-MFi / PC Remote** 活跃连接；连接期间自动向 CP 下发 `HSB_OP_SET_MODE(0)` 暂退原厂连拍以保证远控/传输稳定（不修改菜单开关显示或 `/setting/hsb.bin`），断开连接后即时恢复已保存的高速连拍配置，稳态零空闲 CP IPC。
- **与高速电子快门（[方法 29](../29-fast-electronic-shutter/README.md)）12-bit 自动读出协同**：[`hsb_cp.c`](../../native/high-speed-burst/hsb_cp.c) 与 [`hsb_cp_hooks.S`](../../native/high-speed-burst/hsb_cp_hooks.S) 同步支持在电子快门 `Tv > 1/12800 s`（`> 0x1DAA`，`1/16000–1/25600 s` 且非未压缩 RAW、非多帧合成）时自动切换至 IMX710 出厂 12-bit 读出（`0xA100` / `0xA130`），在高速连拍关闭时亦可独立生效，且多路复用同一 8 B 分派桥服务 `es_cp.c`。

---

## 使用方式与实用建议

1. 将机身切换至静态照片模式，设置：
   - **快门类型**：**电子快门（静音拍摄）**；
   - **拍摄模式**：**连拍 Hi+**；
   - **文件格式**：**压缩 RAW**、**无损压缩 RAW（S/M/L）** 或 **纯 JPEG**（未压缩 RAW 与机械快门自动维持原厂速度）。
2. 打开 **`MENU → 拍摄 → 拍摄模式 → 高速连拍`**，设为 **`开`**（设置保存在 `/setting/hsb.bin`，重启自动保留）。
3. **快门速度与介质建议**：
   - 建议快门速度 **`≥ 1/250 s`**（长于 `1/50 s` 或 `1/30 s` 时帧率受曝光时间物理限制自动放慢）；
   - 建议使用 **CFexpress Type A**（或外接 10 Gbps USB-C SSD）以充分释放 20/30 fps 持续连拍深度；
   - IMX710 为非堆栈式传感器，电子快门果冻读取时间与原厂静音拍摄一致（全画幅 `33.17 ms`、APS-C `22.34 ms`），高速摇拍时请留意果冻效应；
   - 高速 `Hi+` 采用索尼原生 AfterView 连续读出管线（帧间显示刚拍摄画面，AF/AE 跟随原厂 Hi+ 策略）。

---

## 验证范围与已知边界

- **实机验证（ILCE-7M4）**：已实机验收原生菜单开关、全画幅 20 fps 与 APS-C 30 fps 电子快门 `Hi+` 连拍（压缩 RAW、无损压缩 S/M/L 与纯 JPEG）、无 SGC1 条带/连拍卡顿、与静态 HEIF 切换的完整兼容，以及连接 Creators' App / IEM / 传输 / PC Remote 时的自动暂退原厂连拍与断开恢复。
- **离线验证**：CP ARMv7 Thumb-2 与 AP 2× ASLR Unicorn 全套回归测试（含 6 活跃标志暂退/恢复、9 防误触守卫、连接态改菜单/STR 与 CP RPC 瞬态重试）通过。
- **限制**：
  - 仅在电子快门 `Hi+` 下生效；机械快门受物理幕帘限制维持原厂上限 `10 fps`；
  - 默认不包含 RAW+JPEG 同时连拍（避免 33 MP 编码器拖慢高速管线），切回 `高速连拍 = 关` 立即恢复 100% 原厂速度。
