# 方法 25：原生 ISP 前端 5 档自定义 Log 色彩配置（ARRI LogC3 / RED Log3G10 / V-Log / F-Log2 / F-Log2 C）

[English](README.en.md) · [原生源码与实现说明](../../native/arri-red-custom-log/README.md) · [布局清单](../../native/arri-red-custom-log/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

本方法在 Sony ILCE-7M4（A7 IV）原有 **Log 拍摄** 管线中直接扩展 CP 原生 ISP 前端 Gamma 与 13 光源色温插值 3×3 色彩矩阵，在 **`曝光/颜色 → 颜色/色调 → Log 拍摄设置 → 色域`** 中新增 **5 档原生 Log 色彩空间**（基准 ISO 800）：**`ARRI LogC3 / AWG3`**、**`RED Log3G10 / RWG`**、**`V-Log / V-Gamut`**（Panasonic）、**`F-Log2 / F-Gamut`**（FUJIFILM）与 **`F-Log2 C / F-Gamut C`**（FUJIFILM），实现视频录制端直出标准电影机 Log 编码，并完整支持用户 3D-LUT 监看（含 `YC2RGB +0x00A0` 旁路零偏移修复与 Cine EI 单位增益门控）及相册 `0x41..0x45` 回放。

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph AP["AP 侧：扩展 8 行色域菜单与 16 槽持久化 (log_profile_ap.c)"]
        MENU["曝光/颜色 -> 颜色/色调 -> Log 拍摄设置 -> 色域 (PRMID 1439)
[0] S-Gamut3.Cine / S-Log3 (原厂 raw=0)
[1] S-Gamut3 / S-Log3 (原厂 raw=1)
[2] ARRI LogC3 / AWG3 (alias 5654, UXC 0x0204E8FF..0x0204E900)
[3] RED Log3G10 / RWG (alias 5655, UXC 0x0204E901..0x0204E902)
[4] V-Log / V-Gamut (alias 5656, UXC 0x0204E93B..0x0204E93C)
[5] F-Log2 / F-Gamut (alias 5657, UXC 0x0204E93D..0x0204E93E)
[6] F-Log2 C / F-Gamut C (alias 5660, UXC 0x0204E93F..0x0204E940)
[7] '-' (原厂占位 raw=2)"]
        STORE["16 槽原子持久化 (/setting/log_profile.bin, 'OLP1' 32 B)
Movie 普通 + 机身 MR1..3 + 卡槽 M1..M4
S&Q 普通 + 机身 MR1..3 + 卡槽 M1..M4
原厂 PRMID 1439 始终保持 {0, 1, 2} 零模型污染"]
        GUARD["Select LUT 与嵌入 LUT 保护
激活任一自定义 Log (模式 1..5) 时自动置灰 S-Log3 内置 LUT (s709 / 709(800%))
抑制误嵌 SL3SG3*.cube，保留用户导入的 17^3/33^3 .cube LUT 监看与嵌入"]
        MENU --> STORE
        MENU --> GUARD
    end

    subgraph CP["CP 侧：原生 ISP 前端 Gamma 与 3x3 矩阵引擎 (custom_log_cp.c + custom_log_tables.h)"]
        IPC["CMD 0x4000 'OGCP' op=5 (队列 0x90030001)
原子同步模式至 0x01566830 (0=S-Log3, 1=ARRI, 2=RED, 3=V-Log, 4=F-Log2, 5=F-Log2 C)"]
        GAMMA["Hook 1: GetMainGamma (0x003D072A)
仅在视频 Log/PP 开且命中 Row 31 (S-Log3) 时按 ISO 上下文 (c0..c6)
切换 572 B 原生 129 点 LogC3 / Log3G10 / V-Log / F-Log2 曲线表 (4x7x572 B = 16016 B)"]
        MAT["Hook 2: Color Matrix Builder (0x006A4D4A) + VFX MLUT 护栏
命中 S-Gamut3 载体 (0x25 / 0x11) 时按 13 光源断点插值 5 组 Q10 矩阵 (5x13x6 = 780 B)
L1D 旁路清零 YC2RGB +0x00A0 偏移；自定义 Log 激活时保持 EIGAIN 单位增益"]
        IPC --> GAMMA
        IPC --> MAT
    end

    subgraph REC["录制元数据与相册回放 (libmpr.so + ap_playback_lut.c)"]
        MPR["MP4 / NRT / KLV 元数据标记 (op 0x4F03 模式 0..5)
ARRI->0x41(user1) / RED->0x42(user2) / V-Log->0x43(user3) / F-Log2->0x44(user4) / F-Log2 C->0x45(user5)
不误标为 S-Log3，避免相册自动套用 S-Log3 内置 LUT"]
        PB["相册视频回放 3D-LUT 联动
识别 0x41..0x45 片段，优先应用嵌入或用户当前选择的对应还原 LUT"]
        MPR --> PB
    end

    STORE -->|"CMD 0x4000 'OGCP' op=5"| IPC
    GAMMA --> MPR
    MAT --> MPR
```

---

## 核心特性与设计说明

1. **原生 ISP 前端编码（5 档曲线与色域）**：
   - 配套离线生成器 [`gen_custom_log_tables.py`](../../native/arri-red-custom-log/gen_custom_log_tables.py) 以原厂 CP Row 31（7 档 ISO 上下文 S-Log3）和 13 光源色温矩阵为基准，通过精确 CIE XYZ（D65）色域变换推导生成 **ARRI LogC3 (EI 800) + AWG3**、**RED Log3G10 (IPP2) + RWG**、**Panasonic V-Log + V-Gamut**、**FUJIFILM F-Log2 + F-Gamut** 及 **FUJIFILM F-Log2 C + F-Gamut C**（模式 4/5 共享 F-Log2 1D 曲线）的全套原生 Gamma（`4 × 7 × 572 B = 16,016 B`）和 13 光源 Q10 单位行和色彩矩阵（`5 × 13 × 6 × 2 B = 780 B`）。
   - CP 侧（[`custom_log_cp.c`](../../native/arri-red-custom-log/custom_log_cp.c) / [`custom_log_cp_hooks.S`](../../native/arri-red-custom-log/custom_log_cp_hooks.S)）仅在视频/S&Q Log 拍摄启用且命中 S-Gamut3 / S-Log3 载体时生效；同时在 `vfx_mlut.c` 的 `L1D_A/B` 旁路路径清零 `YC2RGB +0x00A0` 消除暗部偏色，并在自定义 Log 激活时保持 Cine EI `EIGAIN` 为单位增益旁路。静态照片与普通视频 100% 原厂直通。
2. **原生 8 行菜单与 16 槽 MR 独立记忆**：
   - AP 侧（[`log_profile_ap.c`](../../native/arri-red-custom-log/log_profile_ap.c)）扩展 `色域` 选项表为 8 行（`alias 5654 / 5655 / 5656 / 5657 / 5660`，UXC `0x0204E8FF..0x0204E902` 与 `0x0204E93B..0x0204E940`），同时将原厂底层参数 `PRMID 1439` 严格限制在 `{0, 1, 2}`（以 S-Gamut3 作为安全载体），不污染机身出厂备份与原厂互斥求解器。
   - 独立原子持久化文件 `/setting/log_profile.bin`（`32 B` `'OLP1'` 校验）分别保存 **Movie（普通 / 机身 `MR1–3` / 卡槽 `M1–4`）** 与 **S&Q（普通 / 机身 `MR1–3` / 卡槽 `M1–4`）** 共 16 个槽位的色彩空间选择（模式 `0..5`）。
3. **3D-LUT 监看与相册回放隔离**：
   - 启用任一自定义 Log 模式（1..5）后，原生「选择 LUT」自动置灰仅适用于 S-Log3 的内置 `s709` 与 `709(800%)`，并阻止「嵌入 LUT 文件」误写 `SL3SG3*.cube`，同时完整支持用户经[方法 16（原生 3D-LUT）](../16-native-3d-lut/README.md)导入的对应官方 `.cube` 还原 LUT 实时监看与嵌入；
   - 录制文件在 NRT（`user1..user5`）与 KLV（`0x0401..0x0405`）元数据中以 `0x41..0x45` 区分于 S-Log3，并与[方法 21（相册视频回放 3D-LUT）](../21-album-playback-3d-lut/README.md)无缝联动。

---

## 使用方式

1. 将相机切换至 **视频（Movie）** 或 **S&Q** 模式。
2. 进入 **`MENU → 曝光/颜色 → 颜色/色调 → Log 拍摄设置`**：
   - 将 **`Log 拍摄`** 设为 **`开（灵活 ISO）`**；
   - 进入 **`色域`**，按需选择 **`ARRI LogC3 / AWG3`**、**`RED Log3G10 / RWG`**、**`V-Log / V-Gamut`**、**`F-Log2 / F-Gamut`** 或 **`F-Log2 C / F-Gamut C`**。
3. （推荐）提前通过 **`管理用户 LUT`** 从存储卡 `LUT/` 导入对应色彩空间的官方还原 `.cube` 文件，在 **`选择 LUT`** 中选中该用户 LUT 并开启 **`显示 LUT`**，即可获得准确监看并保持录制码流为纯净 Log。
4. 后期在 DaVinci Resolve / Premiere Pro 等软件中按对应的色彩空间进行 CST / LUT 还原。

---

## 源码布局与验证边界

- **原生源码目录**：[`native/arri-red-custom-log/`](../../native/arri-red-custom-log/README.md)（含 `gen_custom_log_tables.py`、`custom_log_tables.h`、`custom_log_cp.c`、`custom_log_cp_hooks.S`、`log_profile_ap.c`、`reference-layout.json`）。
- **验证范围**：
  - 数学与表精度审计：确认原厂 7×129 点 S-Log3 拟合误差 `≤ 1 LSB`，13 光源 Q10 矩阵单位行和误差 `< 0.001`，Gamma 单调非递减覆盖 `[0..131071]`。
  - 离线仿真验证：CP ARMv7 Thumb-2 与 AP 2× ASLR Unicorn 回归验证 5 行菜单回调、16 槽 MR 持久化、内置 S-Log3 LUT 置灰/防误嵌与相册 `0x41`/`0x42` 映射通过。
- **边界说明**：
  - 仅在视频 / S&Q 模式的 Log 拍摄（灵活 ISO）下生效，不影响静态照片、`PPLUT1–4` 或普通创意外观；
  - 色彩响应由 Sony A7 IV 传感器经精确色度学变换映射至 AWG3 / RWG 与 LogC3 / Log3G10 编码空间，实际高光滚落与传感宽容度仍以 IMX710 硬件特性为准。
