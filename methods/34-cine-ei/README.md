# 方法 34：Cine EI / Cine EI Quick（双原生基准 ISO 800 / 3200）

[English](README.en.md) · [原生源码与实现说明](../../native/cine-ei/README.md) · [布局清单](../../native/cine-ei/reference-layout.json) · [返回新增功能](../../README.md#二新增功能)

> **上游致谢**：本方法的双原生基准 ISO（800 / 3200）Cine EI / Cine EI Quick 机制与 CP VFX MLUT EI 增益桥接思路移植自 [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0），并针对 A7 IV 统一主线 Stage 1C `PH[28]` 与四核固件布局完成独立适配与加固。

Sony ILCE-7M4（A7 IV）原厂在 `Log 拍摄设置` 中隐藏了 FX3 / FX30 电影机风格的 **`Cine EI`** 与 **`Cine EI Quick`** 模式。本方法在不新增任何 UXC 字串的前提下完整解锁原厂 34 语种 Cine EI 菜单与双基准 ISO 工作流：物理传感器增益严格锁定在 **低基准 ISO 800** 或 **高基准 ISO 3200** 以获得最优动态范围与信噪比，同时通过 CP 硬件 VFX MLUT `LUT1 op=5` 在 LCD / EVF / HDMI 监看端实时施加所选 **曝光指数（EI 160–51200）** 亮度补偿，录制的视频码流保持纯净 Log 不烘焙 EI 增益。

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph AP["AP 侧：Cine EI / Quick 菜单与传感器基准锁 (cine_ei_ap.c, Stage 1C PH[28])"]
        MENU["曝光/颜色 -> 颜色/色调 -> Log 拍摄设置 -> Log 拍摄 (PRMID 1438)
关 / 开(灵活 ISO) / 开(Cine EI Quick) / 开(Cine EI)
解锁 Base ISO (低 800 / 高 3200, PRMID 1636) 与 EI 档位 (PRMID 1637..1640)
原厂 34 语种 UI，零新增 UXC 字串"]
        GATE["严格实时视频门控
仅在视频挡实时取景 (still_movie=1 & direct_rec=1 & shoot_mode=3) 生效
拍照 / 拍照直录 / 相册回放 100% 旁路"]
        ISO["物理基准 ISO 锁定 & model_lock 保护
PRMID 8074 锁定高基准 ISO 3200，钳位 g_base_iso <= 1 与 SwitchEI/EI 范围
挂钩 ISO 0x4029 / Bulk 0x4063 / MR 召回 / SetLutParam / SetExposureIndex
录制物理 ISO 锁定为 800 (wire 20) 或 3200 (wire 26)"]
        MENU --> GATE --> ISO
    end

    subgraph CP["CP 侧：VFX MLUT 监看 EI 增益引擎 (vfx_mlut.c + vfx_mlut_hooks.S)"]
        IPC["UIPC 'LUT1' op=5 (A7M4_MLUT_OP_SET_EI_GAIN)
载荷: { active, ei (160..51200), base_iso (800 | 3200) }"]
        GUARD["硬件安全门控
1. 4K FF (0x5002) 防烘焙保护：主录制流 IMYCO0 保持纯净 Log，仅监看流 IMYCO1 施加 EI+LUT
2. 自定义 Log (方法 25 模式 1..5) 单位 EIGAIN 门控，避免非 S-Log3 传递函数失真
3. +0x31C 锁定 0x7FFF 硬件 15-bit 上限，单位增益 (+0x300=0) 零损耗旁路"]
        IPC --> GUARD
    end

    ISO -->|"UIPC 'LUT1' op=5"| IPC
    GUARD --> OUT["录制：纯净双基准 ISO 800/3200 Log
监看：实时 EI 曝光补偿 + 3D-LUT"]
```

---

## 核心特性与模式说明

1. **双原生基准 ISO（800 / 3200）锁定**：
   - **`开（Cine EI）`**：手动切换低基准 **`ISO 800`** 与高基准 **`ISO 3200`**，独立调节曝光指数 **`EI`**，监看画面实时按 `EI / Base ISO` 增减亮度，录制文件始终保持当前基准 ISO 的纯净 Log 信号。
   - **`开（Cine EI Quick）`**：由相机根据所选 EI 与阈值（`PRMID 1637`）自动在低基准 `800` 与高基准 `3200` 间切换物理基准 ISO，简化单兵拍摄操作。
   - **`开（灵活 ISO）`** 与 **`PPLUT1–4`** 保持原有行为（`S-Log3` 地板 `ISO 800–102400`），退出 Cine EI 时完整恢复原先缓存的 ISO/PP/DRO/创意外观状态。
2. **与 4K FF、OpenGate、原生 3D-LUT 与自定义 Log 协同保护**：
   - **4K FF 防烘焙保护**：在 `XAVC S / HS 4K FF`（`0x5002`）下确保 EI 增益仅作用于监看通道（`IMYCO1`），绝不意外烘焙进主录制码流（`IMYCO0`）。
   - **自定义 Log（[方法 25](../25-arri-red-custom-log/README.md)）协同**：当色域选用 ARRI LogC3 / RED Log3G10 / V-Log / F-Log2 / F-Log2 C 时，自动保持硬件 `EIGAIN` 单位增益旁路，并配合 `YC2RGB +0x00A0=0` 零偏移保证全链路色彩准确。
   - **跨模式严格隔离**：仅在视频挡实时取景生效；切至静态拍照、拍照直录视频或相册回放时立即旁路，不干扰照片 ISO 与回放显示。

---

## 使用方式

1. 将模式拨盘切换至 **视频（Movie）** 挡。
2. 打开 **`MENU → 曝光/颜色 → 颜色/色调 → Log 拍摄设置 → Log 拍摄`**，选择 **`开（Cine EI）`** 或 **`开（Cine EI Quick）`**。
3. 在 ISO / 曝光指数界面按需选择基准 ISO（`800` / `3200`）与目标 EI，并搭配[方法 16（原生 17³ 3D-LUT）](../16-native-3d-lut/README.md)开启 **`显示 LUT`** 获得所见即所得监看。

---

## 源码布局与验证范围

- **源码**：[`native/cine-ei/cine_ei_ap.c`](../../native/cine-ei/cine_ei_ap.c)（由 [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py) 接入 Stage 1C `PH[28]`）与 [`native/open-gate/vfx_mlut.c`](../../native/open-gate/vfx_mlut.c) / [`vfx_mlut_hooks.S`](../../native/open-gate/vfx_mlut_hooks.S)（由 [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) 编译至 CP `.cp_ext_stream`）。
- **验证**：
  - 离线 2× ASLR AP Unicorn 回归覆盖双基准 ISO 800/3200 锁定、`LUT1 op=5` UIPC 载荷、MR 切换/退出恢复、6 项 HAITA 可用性桩及静态/直录/回放隔离；
  - 已在 Sony ILCE-7M4 实机验证 Cine EI / Cine EI Quick 基准切换、EI 实时监看与纯净 Log 录制。
- **边界**：
  - 仅在视频挡实时取景生效，拍照挡与拍照直录保持原厂 ISO 管线；
  - 仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局。
