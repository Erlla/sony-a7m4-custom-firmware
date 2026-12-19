# 方法 17：5.8K 超采 PAL 50P 视频（`0x0882` SplitEE：`XAVC HS 5.8K->4K` & `XAVC S-I 5.8K->HD`）

[English](README.en.md) · [四核统一实现细节](../11-open-gate/IMPLEMENTATION.md) · [原生源码](../../native/open-gate/README.md) · [返回修改方法](../../README.md#二修改方法)

> **上游致谢**：本方法的传感器 `0x0882` 目录扩展与双 EE（SplitEE）CP 流水线移植自 [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0），并针对 A7 IV 统一主线固件完成跨核集成、菜单互斥与稳定性修复。

Sony ILCE-7M4（A7 IV）原厂在 50P 模式下仅提供 **APS-C 1.5× 裁切 4.6K→4K**（画幅损失较大）或全幅低分辨率跳行 1080P；本项目的[方法 12（全画幅 4K 60/50P FF）](../12-uncropped-4k60-ff/README.md) 使用 `0x5002`（`3504×2336` 2×2 Binning）换取 1.00× 全画幅视野。本方法启用更高带宽的 **`0x0882`（`5760 × 3240` 16:9，约 1.22× 轻裁切）** 传感器读出模式与 **SplitEE 双 EE 管线**，在 **PAL 50P** 下以真实 **5.8K 超采**输出高解析力 4K（H.265）与 1080P（All-Intra H.264）：

| 菜单项（`MID 34` 23 行） | 别名 / UXC ID | 输出分辨率（16:9） | 传感器读出与处理管线 | 制式与帧率 | 编码与代理 / 回放 |
|---|---|---|---|---|---|
| `XAVC HS 5.8K->4K` | `5650` / `0x0204E89C` | `3840 × 2160` | `0x0882`（`5760×3240`）SplitEE 5.8K 超采 | **仅 PAL `50p`**（锁定 `PRM 0x52F`） | XAVC HS（H.265 10-bit）；**支持代理录制**与原生机内回放 |
| `XAVC S-I 5.8K->HD` | `5651` / `0x0204E89D` | `1920 × 1080` | `0x0882`（`5760×3240`）SplitEE 5.8K 超采 | **仅 PAL `50p`**（锁定 `PRM 0x533`） | XAVC S-I（H.264 All-Intra 10-bit 4:2:2）；**支持代理录制**与原生机内回放 |

---

## 视频流与控制流架构

本方法复用了与[方法 16（原生 17³ 3D-LUT）](../16-native-3d-lut/README.md) 共用的 **CP 扩展加载器（`.boot_entry @ 0x001086D4` → `.stream @ 0x02AF8000` RX，W^X）**，并通过严格的 `mode == 0x0882` 隔离边界，保证与 OpenGate（`0x0880`/`0x08C0`）、`0x5002`（4K FF / 3.5K OG / 3.5K HD）及全部原厂视频/拍照模式 100% 互不干扰：

```mermaid
flowchart TD
    subgraph CTRL["AP 控制面 (appFw.so)"]
        U["MID 34 (23 行):
5650: XAVC HS 5.8K->4K
5651: XAVC S-I 5.8K->HD
支持拍照模式预选 & MR1/2/3"] --> GATE["制式 / 互斥门控
仅 PAL 启用; NTSC 置灰并弹专属提示 0x0204E89E
锁定 PAL 50p (PRM 0x52F / 0x533)
禁用 APS-C/S35; 允许代理录制; S&Q/Timelapse 禁用"]
        GATE -->|"仅视频挡位有效 (og_58k_wire_active)"| WIRE["4 处 AP 线缆钩子 (0x359F2CC / 0x35F8DF8 / 0x35E5474 / 0x35F2DE0)
CMD 0x4000 注入 0xA9 (HS 4K) / 0xAA (S-I HD)
同时保持 OGCP & libmpr.so 处于原厂 mode 0"]
    end

    subgraph CP_PIPE["CP 扩展管线 (CPAPP-B.BIN @ 0x02AF8000 RX)"]
        CAT["1. 传感器目录扩展 (hs58k_catalog.c / hs58k_hooks.S)
私有 Row 30 (0x0882, 5760x3240 PAL 50p) + ZAF SGC
10 处前端钩子 + 0xC98314 stage_bytes (原厂行 0..29 零改动)"]
        --> SPLIT["2. SplitEE 双 EE + 1:1 DDX (hs58k_splitee.c / hs58k_pipeline.c)
32 处流水线钩子 (含 4 处与 OG/DDX 干净串联点)
og_hot_memid -> 0x431890 输出精准 3840x2160 / 1920x1080
独立 1:1 SplitEE DDX 坏点校正与 og_cp_ddx.c 串联"]
    end

    subgraph ENC["原厂编码、封装与回放"]
        SPLIT --> IMOLA["3. 原厂 AVCAM / Imola 硬件编码器 + libmpr.so (stock mode 0)
生成标准 4K 50p XAVC HS 或 1080p 50p XAVC S-I MP4 (+ 可选 Proxy)"]
        IMOLA --> SD["4. SD / CFexpress 存储与原生机内回放"]
    end

    WIRE --> CAT
```

---

## 核心特性与关键修复

1. **严格隔离的 `0x0882` 传感器目录与 SplitEE 管线**：
   - [`hs58k_catalog.c`](../../native/open-gate/hs58k_catalog.c) 与 [`hs58k_hooks.S`](../../native/open-gate/hs58k_hooks.S) 仅在私有表项 `index = 30` 构造 `5760×3240` PAL 50P 读出与 ZAF SGC，保持原厂行 `0..29` 字节零修改；
   - [`hs58k_splitee.c`](../../native/open-gate/hs58k_splitee.c)、[`hs58k_pipeline.c`](../../native/open-gate/hs58k_pipeline.c) 与 [`hs58k_pipeline_hooks.S`](../../native/open-gate/hs58k_pipeline_hooks.S) 通过 `k60_stream_mode(mode) == (mode == 0x882u)` 门控与 OpenGate / `0x5002` 共享的 4 处钩子点（`0x4456B4` 输出宽高及 `0x7D9EA6` / `0x7DDA94` / `0x7DA8B2` DDX）干净串联，非 `0x0882` 路径零副作用。
2. **NTSC 制式专属提示与完整菜单交互**：
   - 在 NTSC 制式下，两项 5.8K 格式在 `MID 34` 菜单自动置灰，点击时经原厂 `InhibitCautionMgr` 弹出专属多语言提示 `0x0204E89E`（「当前为NTSC制式，请切换至PAL制式以使用5.8K超采功能」/ `"5.8K oversampling requires PAL.\nSwitch NTSC/PAL Selector to PAL."`）；
   - 支持在拍照模式下预选两项 5.8K 格式（切回视频模式自动拉起）、支持存入视频转盘 `MR1 / MR2 / MR3`、允许开启代理录制，并与 APS-C / Super 35mm（`PRM 0x5AA`）双向互斥。
3. **`6.10` 关键缺陷修复（离线仿真验证）**：
   - **修复 `XAVC S-I 5.8K->HD` 输出宽高回落为 4K 的问题**：修正 CP `og_hot_memid`（`0x431888`）返回目标从 `0x43188D` 改为 `0x431891`（`cp_ret_431890`），使其正确串联至 `k60_profile_prep_wh_bridge`（`0x431890`），确保 `XAVC S-I 5.8K->HD` 精准配置为 `1920×1080` 而非 `3840×2160`；
   - **修复非视频挡位误触发 5.8K 线缆改写**：为 `og_58k_wire_active()` 与 `og_58k_prepare_format_input()` 增加严格视频挡位守卫，防止拍照模式预选 5.8K 时污染拍照态 CMD `0x4000`；
   - **CP ABI 加固与 4K FF `0x5002` 零栈偏移共生修复（`6.38` 已实机验证）**：`k60_profile_rc_wh` 与全部 CP 钩子统一 8 字节栈对齐并强制软浮点编译（`-mcpu=cortex_a9-neon-vfp3 -mfloat-abi=soft`）；`k60_full_format_copy_1`（`0x007d50fa → 0x00ba5bff → 0x00112e38`）改用互斥锁 `0x1e` 保护下的 CP BSS 保存槽 `0x015667E0` 实现零 `SP` 偏移，确保同时保留 5.8K 快照捕获与 4K FF `0x5002` N1WO 绑定（消除 `0x0b20` 退化）。

---

## 使用方式

1. 进入 `MENU → 设置 → 区域/日期 → NTSC/PAL 选择器`，将机身切换至 **PAL** 制式。
2. 进入视频模式（Movie），打开 `MENU → 拍摄 → 影像质量 → 文件格式`，在列表底部选择：
   - **`XAVC HS 5.8K->4K`**（PAL 50P，H.265 10-bit 4K）
   - **`XAVC S-I 5.8K->HD`**（PAL 50P，H.264 All-Intra 10-bit 4:2:2 1080P）
3. 可按需开启「代理录制」、开启[原生 17³ 3D-LUT](../16-native-3d-lut/README.md) 或将格式保存至 `MR1 / MR2 / MR3`。
4. 录制完成后可直接在机内相册正常回放。

---

## 构建、验证范围与已知限制

- **构建与源码**：CP 扩展构建已集成于 [`native/open-gate/build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py)（默认启用，可传 `--no-cp-ext` 跳过），34 语言菜单与 NTSC 提示写入 [`native/open-gate/build_og_uxc.py`](../../native/open-gate/build_og_uxc.py)（`0x0204E89C..0x0204E89E`），完整地址与钩子清单见 [`native/open-gate/reference-layout.json`](../../native/open-gate/reference-layout.json)。
- **验证范围**：
  - `6.21 / 6.04`：已在 ILCE-7M4 实机确认 PAL 50P `5.8K` 菜单项、NTSC 专属切制式提示、以及与 OpenGate / 4K FF / 原生 3D-LUT 的共存切换；
  - `6.10` 修复（`og_hot_memid → 0x431890` `1920×1080` 串联、Movie 挡位线缆守卫、8 字节栈对齐与软浮点编译）已完成 CP/AP 离线 Unicorn 仿真回归验证（待实机最终复测）。
- **限制**：
  - 仅支持 **PAL 50P**（NTSC 下自动置灰并提示切换制式）；
  - 与全部自定义视频模式一致，激活期间禁用 APS-C / Super 35mm 菜单及自定义键切换；
  - 仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局。
