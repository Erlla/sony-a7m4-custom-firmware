# 方法 35：3.2K 100p 高帧率视频（`3200×1792` 1.1× 含 100p 陀螺仪 / RTMD）

[English](README.en.md) · [四核源码与构建器](../../native/open-gate/README.md) · [布局清单](../../native/open-gate/reference-layout.json) · [返回新增功能](../../README.md#二新增功能)

> **上游致谢**：本方法的 `0x5220` 3.2K 100p 传感器读出模式与 `libmpr.so` 50 Hz→100 fps 陀螺仪/RTMD 半槽拆分引擎移植自 [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0），并完整重构至本项目的四核纯固件分支（`CP` / `AV-CAM` / `libmpr.so` / `appFw.so` Stage 1C `PH[28]`）。

Sony ILCE-7M4（A7 IV）原厂在 100p/120p 高帧率视频下仅支持 1080p，无法获得高于 HD 的慢动作分辨率。本方法激活 IMX710 传感器 **`0x5220`** 高速读出模式，在 **PAL 制式** 下新增原生菜单项 **`XAVC HS 3.2K 100p`**（**`3200×1792` 16:9，约 1.1× 全画幅宽度、10-bit 4:2:0 / 4:2:2 HEVC LongGOP**），同时打通 **100 fps 逐帧陀螺仪 / OIS / IBIS RTMD 元数据写入**，支持在 Gyroflow 与 Sony Catalyst Browse 中对 3.2K 100p 素材进行精准电子增稳，并完整兼容原厂相册回放、拍照直录视频、快门角度（100p 精确曝光）与 BIG6 `1.1x` 幅面角标。

---

## 四核纯固件分支架构

```mermaid
flowchart TD
    subgraph AP["AP 侧：Stage 1C PH[28] 扩展 HS 控制面 (k32_100p_ap.c)"]
        MENU["MID 34 文件格式新增 XAVC HS 3.2K 100p (alias 5658, raw 0x80000009, dis 0xFFEF)
UXC 0x0204E937..0x0204E938 + BIG6 角标 0x0204E936 ('1.1x')
严格门控：仅 PAL 制式 / 代理录制关 / 手动 APS-C 关 (NTSC 弹窗提示切换 PAL)
8 槽独立 MR 持久化 (/setting/og_k32_100p.dat) + 切换期防录锁 + 拍照直录支持
激活期 PCIe 升至 Gen2 保障 100p 持续写入，退出恢复所有视频格式 Gen1"]
    end

    subgraph CP["CP 侧：0x5220 管线、动态 STP 槽 15 与 VDF 自愈 (hs58k_* + og_cp_branch.c)"]
        PIPE["hs58k_catalog.c / hs58k_pipeline.c：token 9 (0xAC) -> 0x5220 (3200x1792 100p)
动态写入 STP slot[15] (兼容 OG/S35 零 ROM .data 改动)
0x001E59A8 纯 CP VDF 纵横比自愈，消除切换/直录画面比例残留"]
    end

    subgraph AV["AV-CAM 侧：6 组 100p HEVC 描述符与实时编码队列加固 (og_av_branch.S)"]
        AVENC["6 组 3200x1792 100p HEVC Profile (10-bit 4:2:0 / 4:2:2)
Hook 12 (0x140740)：READY 队列 6 槽满时淘汰最旧帧防高帧率堵死
Hook 13：SYSHS 右尺寸化 delay_vfc = 1 降低帧延迟"]
    end

    subgraph MPR["libmpr.so 侧：封装、回放与 100p 陀螺仪/RTMD 半槽拆分 (og_mpr_branch.S + libmpr_gyro_100p.c)"]
        MUX["H24..H29：HEVC Level、NRT VideoLayout、MP4 打包分辨率与相册回放键映射 (mode=9)"]
        GYRO["H30..H33 (libmpr_gyro_100p.c)：解锁 100p LMB 陀螺仪门控
将 50 Hz (20 ms) 硬件 IMU/OIS/IBIS 槽拆分为奇偶 10 ms 半槽 + 钳位 VSYNC/vsub 补偿"]
    end

    MENU -->|"CMD 0x4000 (tag 0xAC) + 0x4F01 mode=9"| PIPE
    PIPE --> AVENC --> MUX
    GYRO --> MUX
```

---

## 核心特性与联动细节

1. **画质与帧率**：
   - 分辨率 **`3200×1792`**（16:9，约 **1.1×** 轻微裁切，远优于原厂 1.5× APS-C 4K 60p 视场），帧率 **`100 fps`**（需 PAL 制式），支持 **HEVC 10-bit 4:2:2 / 4:2:0 LongGOP** 多档码率，原生支持 **S-Log3 / 3D-LUT / Cine EI / 自定义 Log（方法 25）**。
2. **原生 100p 陀螺仪 / RTMD（Gyroflow / Catalyst 可用）**：
   - [`libmpr_gyro_100p.c`](../../native/open-gate/libmpr_gyro_100p.c) 通过 4 处精准钩子（`0x109CD0`、`0x1093E0`、`0x109404`、`0x10A924`）放行 100p LMB 通道，把硬件 50 Hz（20 ms）陀螺仪数据槽无损拆分为奇偶成对 10 ms 半槽并合成平滑 VSYNC 时间戳与 `vsub` 补偿，实现 100 fps MP4 内置陀螺仪防抖元数据。
3. **高帧率稳定性与跨功能协同**：
   - **编码与存储加固**：AV-CAM 在 `SYSHS` 下启用 `delay_vfc = 1` 与 READY 队列 6 槽满淘汰最旧帧机制，AP 在 3.2K 100p 激活时将 PCIe 切至 Gen2（退出任何视频格式均自动恢复 Gen1，不影响静态拍照 Gen3）；
   - **切换期防抢录与拍照直录**：挂钩 `og_rec_start_blocked_reason`、`og_tick_is_idle`、`finish_switch_cycle` 等状态机入口消除快速切换后抢录竞态；完整支持 **拍照挡直接按录像键（Direct Movie REC）** 录制 3.2K 100p（使用无锁 `k32_manual_apsc_on()` 判断）；
   - **快门角度与 BIG6 联动**：[方法 31（快门角度）](../31-shutter-angle/README.md) 精确按 `100p` 计算快门时间（如 `180° = 1/200 s`）；[方法 32（BIG6 主屏幕）](../32-big6-home/README.md) 自动显示 **`1.1x`** 扫描幅面角标。
   - **独立 MR 记忆**：8 槽持久化文件 `/setting/og_k32_100p.dat` 独立记忆 Movie 普通挡、机身 `MR1–3` 与卡槽 `M1–4` 选择。

---

## 使用方式

1. 将相机 **`设置 → 区域/日期 → NTSC/PAL 选择器`** 设为 **`PAL`**。
2. 确认 **`代理录制`** 为 **`关`**、**`APS-C S35 拍摄`** 为 **`关`**（或 `自动`）。
3. 进入 **`MENU → 拍摄 → 影像质量/记录 → 文件格式`**，选择 **`XAVC HS 3.2K 100p`**（记录帧率自动锁定 100p，按需选择码率与 4:2:2 / 4:2:0）。
4. 录制完成后可直接在机身相册流畅回放，也可导入 Gyroflow / Catalyst Browse 读取内嵌 100p 陀螺仪数据增稳。

---

## 源码布局与验证范围

- **源码**：
  - AP：[`native/open-gate/src/ap/k32_100p_ap.c`](../../native/open-gate/src/ap/k32_100p_ap.c)（由 [`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py) 编入 Stage 1C `PH[28]`）；
  - MPR：[`native/open-gate/libmpr_gyro_100p.c`](../../native/open-gate/libmpr_gyro_100p.c) 与 [`native/open-gate/og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S)（由 [`build_og_mpr.py`](../../native/open-gate/build_og_mpr.py) 构建）；
  - CP & AV-CAM：[`native/open-gate/hs58k_catalog.c`](../../native/open-gate/hs58k_catalog.c)、[`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c)、[`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c)、[`og_av_branch.S`](../../native/open-gate/og_av_branch.S)（由 [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) 构建）。
- **验证**：已通过离线 2× ASLR AP/CP/MPR Unicorn 回归与 Sony ILCE-7M4 实机验证（含 3.2K 100p 连续录制、相册回放、100p RTMD 陀螺仪元数据、MR 切换、拍照直录、快门角度 100p 与 BIG6 `1.1x` 角标）。
- **边界**：仅支持 **PAL 制式**，不支持同时开启代理录制或强制手动 APS-C 裁切；高速率写入建议使用 CFexpress Type A、高速 V90 SD 卡或[方法 19（USB-C 外置 SSD）](../19-usb-ssd-recording/README.md)。
