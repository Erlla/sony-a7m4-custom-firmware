# 方法 36：S35 4K 3:2 片门全开视频（`3840×2560` PAL 50p）

[English](README.en.md) · [四核源码与构建器](../../native/open-gate/README.md) · [布局清单](../../native/open-gate/reference-layout.json) · [返回新增功能](../../README.md#二新增功能)

> **上游致谢**：本方法的 `0x0822` Super 35 4K 3:2 传感器读出概念参考自 [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0），并完整重构至本项目的四核纯固件分支（`CP` / `AV-CAM` / `libmpr.so` / `appFw.so` Stage 1C `PH[28]`）。

全画幅 4K/5.7K OpenGate（[方法 11](../11-open-gate/README.md)）受限于整片传感器读出速度，最高仅能以 24p/25p 录制 3:2 原生 4K。本方法启用 IMX710 传感器 Super 35 / APS-C 高速 **`0x0822`** 读出，在 **PAL 制式** 下新增原生菜单项 **`XAVC HS S35 4K 3:2`**（**`3840×2560` 真 3:2 Open-Gate、50p 高帧率、10-bit 4:2:0 / 4:2:2 HEVC LongGOP**），同时满足高帧率慢动作与 3:2 竖屏/变形宽银幕二次构图需求，并与全画幅 OpenGate、原生相册回放、MR 快捷切槽、拍照直录及 BIG6 `S35` 角标无缝协同。

---

## 四核纯固件分支架构

```mermaid
flowchart TD
    subgraph AP["AP 侧：Stage 1C PH[28] 扩展 HS 控制面 (k32_100p_ap.c)"]
        MENU["MID 34 文件格式新增 XAVC HS S35 4K 3:2 (alias 5659, raw 0x8000000a, dis 0xFFEE)
UXC 0x0204E939..0x0204E93A + BIG6 原厂 S35 角标 (0x020064E2)
门控：PAL 制式 / 代理录制关 / 手动 APS-C 关；保持 PCIe Gen1
8 槽独立 MR 持久化 (/setting/og_k32_100p.dat) + 切换期防录锁 + 拍照直录支持"]
    end

    subgraph CP["CP 侧：0x0822 管线、无绕道直切与 VDF 3:2 自愈 (hs58k_* + og_cp_branch.c)"]
        PIPE["hs58k_catalog.c / hs58k_pipeline.c：token 7 (0xAB) -> 0x0822 (3840x2560 3:2 50p)
动态更新 STP slot[15]；豁免 token 7 的 !bp[+0x254] 检查消除 MR 3.5K OG -> S35 4K 3:2 时的 0x0821 过渡紫线与画面闪烁
0x001E59A8 纯 CP VDF 纵横比自愈确保 LCD/EVF/HDMI 精确 3:2 显示"]
    end

    subgraph AV["AV-CAM 侧：6 组 S35 4K 3:2 50p HEVC 描述符 (og_av_branch.S)"]
        AVENC["6 组 3840x2560 50p HEVC Profile (10-bit 4:2:0 / 4:2:2)
共享 Hook 12 READY 队列 6 槽满淘汰最旧帧 + Hook 13 SYSHS delay_vfc = 1"]
    end

    subgraph MPR["libmpr.so 侧：3:2 封装元数据与原生相册回放 (og_mpr_branch.S)"]
        MUX["H24..H29 + M10 (aspectRatio='3:2')：HEVC Level、NRT 3840x2560 VideoLayout、MP4 封装与回放键映射 (mode=10)"]
    end

    MENU -->|"CMD 0x4000 (tag 0xAB) + 0x4F01 mode=10"| PIPE
    PIPE --> AVENC --> MUX
```

---

## 核心特性与切换优化

1. **50p 高帧率真 3:2 4K 录制**：
   - 原生输出 **`3840×2560`（3:2，50p，HEVC 10-bit 4:2:2 / 4:2:0 LongGOP）**，搭配 Super 35 视场既适合 APS-C 镜头与望远增距，也能兼顾 50p 升格与横竖屏二次构图（可配合[方法 33（多比例画幅参考线）](../33-frame-guides/README.md)同时监看 `16:9` 与 `9:16`）。
   - 完整兼容 **S-Log3 / 原生 17³ 3D-LUT / Cine EI / 自定义 Log（方法 25）** 与 **MP4 NRT `"3:2"` 纵横比元数据**。
2. **纯 CP 无闪烁直切与跨模式稳定**：
   - **MR 跨模式直切优化**：在 [`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c) 中豁免 `token 7`（`0x0822`）对 `!bp[+0x254]` 的拦截（由 AP 无锁 `k32_manual_apsc_on()` 统一门控手动 APS-C），彻底消除从全画幅 `3.5K OG`（如 `MR2`）直接切往 `S35 4K 3:2`（如 `MR3`）时触发 `0x0821` 过渡绕道导致的紫线、画面闪烁与 VDF 比例回弹；
   - **纯 CP VDF 3:2 自愈**：`0x001E59A8` 钩子自动同步 LCD / EVF / HDMI 3:2 显示比例；
   - **拍照直录与快门角度**：完整支持 **拍照挡直接按录像键（Direct Movie REC）** 录制 `S35 4K 3:2`；[方法 31（快门角度）](../31-shutter-angle/README.md)按 `50p` 精确计算曝光时间（`180° = 1/100 s`），[方法 32（BIG6 主屏幕）](../32-big6-home/README.md)显示 **`S35`** 幅面角标。

---

## 使用方式

1. 将相机 **`设置 → 区域/日期 → NTSC/PAL 选择器`** 设为 **`PAL`**。
2. 确认 **`代理录制`** 为 **`关`**、**`APS-C S35 拍摄`** 为 **`关`**（或 `自动`）。
3. 进入 **`MENU → 拍摄 → 影像质量/记录 → 文件格式`**，选择 **`XAVC HS S35 4K 3:2`**（记录帧率 50p，按需选择 10-bit 4:2:2 / 4:2:0 码率）。
4. 录制后可直接在相册原生回放，亦可在机身 `MR1–3` 与卡槽 `M1–4` 独立保存召回。

---

## 源码布局与验证范围

- **源码**：
  - AP：[`native/open-gate/src/ap/k32_100p_ap.c`](../../native/open-gate/src/ap/k32_100p_ap.c)（与方法 35 共享 Stage 1C `PH[28]` 扩展 HS 子系统，由 [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py) 接入）；
  - MPR：[`native/open-gate/og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S)（由 [`build_og_mpr.py`](../../native/open-gate/build_og_mpr.py) 构建）；
  - CP & AV-CAM：[`native/open-gate/hs58k_catalog.c`](../../native/open-gate/hs58k_catalog.c)、[`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c)、[`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c)、[`og_av_branch.S`](../../native/open-gate/og_av_branch.S)（由 [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) 构建）。
- **验证**：已通过离线 2× ASLR AP/CP/MPR Unicorn 回归与 Sony ILCE-7M4 实机验证（含 `3840×2560 50p` 录制与相册回放、`MR2 3.5K OG ↔ MR3 S35 4K 3:2` 零闪烁直切、拍照直录、快门角度 50p 与 BIG6 `S35` 角标）。
- **边界**：仅支持 **PAL 制式**（50p），不支持同时开启代理录制或手动 APS-C 开关。
