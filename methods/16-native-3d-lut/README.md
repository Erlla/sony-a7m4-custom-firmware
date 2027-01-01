# 方法 16：原生 17³ VFX MLUT 3D-LUT（Log 拍摄、用户 `.cube` LUT、监看分离与 `PPLUT1–4`）

[English](README.en.md) · [四核统一实现细节](../11-open-gate/IMPLEMENTATION.md) · [原生源码](../../native/open-gate/README.md) · [返回修改方法](../../README.md#二修改方法)

> **上游致谢**：本方法的 AP UIPC/ISP 同步桥与 CP VFX MLUT 引擎移植自 [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0），并针对 A7 IV 统一主线固件完成「曝光/颜色 → 颜色/色调」菜单重组、`选择 LUT` Fn/自定义键绑定、与自定义创意外观互斥及多项稳定性修复。

Sony ILCE-7M4（A7 IV）原厂 `appFw.so` 与 `CPAPP-B.BIN` 内保留了大部分 FX3 / FX30 风格的用户 3D-LUT 框架，但出厂被 `col19` 菜单屏蔽、HAITA 可用表关闭、`Set*Lut` 空桩与 CP MLUT 引擎未接通所隐藏。本方法完整激活并重构 **原生 17×17×17 硬件 VFX MLUT 3D-LUT** 管线：

- **原生 Log 拍摄（灵活 ISO）**：支持 `S-Log3`（`S-Gamut3.Cine` / `S-Gamut3`）与原生基准 `ISO 800`（`pp_min=20` ~ `pp_max=41 / ISO 102400`），录制的视频文件保持纯净 Log，同时可自由开关 `显示 LUT` 实现 **监看与录制分离**；
- **内置 LUT 与 16 个用户 `.cube` LUT 槽位**：支持原厂内置 `s709` / `709tone` / `709(800%)`，并通过「管理用户 LUT」直接从存储卡导入标准 **`17×17×17` 或 `33×33×33` `.cube`** 文件（上限 8 MB，持久化保存于 500 MiB `/log/lut` 分区，且删除单槽时同步清理磁盘文件）；
- **`PPLUT1–4` 直出烘焙**：保持 Log 拍摄关闭时，可在「图片配置文件」中选择 `PPLUT1–4` 并关联用户 LUT，将 3D-LUT 直接烘焙进成片（固定使用 `S-Gamut3.Cine` 输入域）；
- **统一色彩菜单与快捷键**：将「Log 拍摄设置」从拍摄页迁入 `曝光/颜色 → 颜色/色调`（Page 21），支持将 **`选择 LUT`（`MID 501 / 0x1F5`）** 绑定到视频 Fn 快捷菜单与自定义按键；开启 Log 拍摄或图片配置文件时自动置灰「自定义创意外观」并弹出原厂禁用原因提示。

---

## 控制面与硬件 3D-LUT 流水线架构

```mermaid
flowchart TD
    subgraph AP["AP 控制面 (appFw.so: ap_lut_uipc.c + 菜单/HAITA/Storage 补丁)"]
        MENU["曝光/颜色 -> 颜色/色调 (Page 21, 9 项)
DRO -> 创意外观 -> 自定义创意外观 -> 图片配置文件
-> Log拍摄设置 -> 选择LUT (支持Fn/自定义键) -> 管理用户LUT -> 美肤效果"]
        STORAGE["存储卡 .cube 导入 (17^3 / 33^3, <= 8 MB)
SD 卡: PRIVATE/SONY/PRO/LUT/
CFexpress A 卡: SONY/PRO/LUT/
MountLut/UmountLut -> 持久化 /log/lut (500 MiB)
0x3527420 删除钩子同步清理单槽 9 个文件"]
        STUBS["4 处 Set*Lut 桩 (0x35E7A60..0x35E7A78)
发送 56B 'LUT1' UIPC -> CP Task 160 (0x92AE085A)"]
        ISP["8 处 ISP 同步钩子 (PP 0x4056 / CL 0x402F / DRO 0x4010 / ISO 0x4029 / Bulk 0x4063)
缓存并在退出 Log/PPLUT 或 MR 召回后完整恢复原厂状态
Log/PP 开启时禁用自定义创意外观并路由 0x01C0EC78 禁用原因弹窗"]
        MENU --> STUBS
        MENU --> ISP
        STORAGE --> STUBS
    end

    subgraph CP["CP 硬件引擎 (CPAPP-B.BIN 扩展区 @ 0x02AF8000 RX)"]
        LOADER["CP 扩展加载器 (.boot_entry @ 0x1086D4 -> .stream @ 0x02AF8000 RX, W^X)
自动清零 .bss @ 0x01566000 (单写者 DMA 计数 + 显示开关状态)"]
        ENGINE["vfx_mlut.c + vfx_mlut_hooks.S (10 处钩子)
17x17x17 硬件 VFX MLUT DMA 加载与逐帧应用
MLUT_DISPLAY_OFF 保持 g[0xB98] 二值语义 (0=PPLUT, 1=Log)
PPLUT1..4 强制 S-Gamut3.Cine; k60_mlut_dma_done 容错迟到 SMP 中断"]
        LOADER --> ENGINE
    end

    subgraph OUT["输出路径"]
        ENGINE -->|"Log 拍摄 + 显示 LUT 开"| MON["屏幕 / EVF / HDMI 实时加载 3D-LUT 监看
录制码流保持纯净 S-Log3 (可选嵌入 LUT 元数据)"]
        ENGINE -->|"PPLUT1–4"| BAKE["3D-LUT 直接烘焙至录制视频与实时预览"]
    end

    STUBS -->|"UIPC 'LUT1'"| ENGINE
    ISP -->|"CMD 0x4056 / 0x4029 / 0x4063"| ENGINE
```

---

## 菜单布局与互斥规则

统一主线对 `Page 0`（拍摄 → 影像质量/记录，条目 `30 → 29`）与 `Page 21`（曝光/颜色 → 颜色/色调，条目 `8 → 9`）进行了精确的 1 对 1 `.rela.dyn` 指针迁移，最终 `颜色/色调` 顺序为：

1. 动态范围优化（`0x1F1`）
2. 创意外观（`0x1F2`）
3. **自定义创意外观（`0x635`）** —— 紧随原厂创意外观之后；**开启「图片配置文件」或「Log 拍摄」后自动置灰禁用**，点击时通过 `0x01C0EC78`（`port_custcl_disabled_caution`）复用原厂创意外观 `vt[0]`（参数 `0x0690`），准确弹出「该操作或设定无法如下进行。/ 图片配置文件 开」或 Log 拍摄禁用原因弹窗。
4. 图片配置文件（`0x1F4`，含解锁的 `PPLUT1–4`）
5. **Log 拍摄设置（`0x09B`）** —— 原生 `Log 拍摄` / `色域` / `嵌入 LUT 文件`
6. **选择 LUT（`0x1F5`）** —— 已同步开启视频 **Fn 快捷菜单（`0x3F03351`）** 与 **自定义按键（`0x3F44F9E`）** 绑定
7. **管理用户 LUT（`0x1F6`）** —— 导入、重命名与删除 `User1–User16`
8. 美肤效果（`0x1F9`）

> 另可在 `设置 → 显示选项` 中控制原生 `显示 LUT（0x43C）` 开关。

---

## 使用方式（注意 SD 卡与 CFexpress 卡目录不同！）

### 1. 准备与导入 `.cube` 文件

Sony `appFw.so` 原生解析器（`model_user_lut_files`）对两种存储卡使用**不同的根目录**：

| 存储卡类型 | `.cube` 存放目录（卡根目录起） | 格式与限制 |
|---|---|---|
| **SD 卡**（`media_type == 3`） | `PRIVATE/SONY/PRO/LUT/` | 标准 `.cube` 3D LUT，`LUT_3D_SIZE` 必须为 **`17` 或 `33`**，单文件上限 **`8 MB`**，数值范围 `[0.0, 1.0]` |
| **CFexpress Type A 卡**（`media_type == 9`） | `SONY/PRO/LUT/`（**无 `PRIVATE` 层**） | 同上；建议文件名使用纯英文/数字/下划线且不含空格 |

1. 将 `.cube` 文件放入对应目录，插卡并切换到 **视频模式（Movie）**。
2. 打开 `MENU → 曝光/颜色 → 颜色/色调 → 管理用户 LUT → 导入/编辑`，选择 `User1–User16` 槽位与存储卡文件确认导入。导入后保存在机内 `/log/lut`（`/dev/nflasha11`，500 MiB VFAT 持久分区，充裕容纳全部 16 个 33³ `.cube` LUT），换卡或格式化存储卡不会丢失；在「管理用户 LUT」中删除槽位时会同步删除机内磁盘文件。

### 2. 两种拍摄工作流

- **工作流 A（Log 拍摄 + 实时 LUT 监看分离）**：
  1. 进入 `曝光/颜色 → 颜色/色调 → Log 拍摄设置`，将 `Log 拍摄` 设为 **开（灵活 ISO）**，按需选择 `S-Gamut3.Cine` 或 `S-Gamut3`。
  2. 在 `选择 LUT`（或绑定的 Fn / 自定义键）选择已导入的 LUT，并确认 `显示 LUT` 为 **开**。
  3. 屏幕 / EVF / HDMI 实时套用 3D-LUT 监看，录制文件保持纯净 S-Log3。
- **工作流 B（`PPLUT1–4` 机内直接烘焙出片）**：
  1. 保持 `Log 拍摄` 为 **关**。
  2. 进入 `图片配置文件`，选择 `PPLUT1`～`PPLUT4` 并将其关联到目标用户 LUT，录制出的视频直接带有 3D-LUT 色彩。

> **与「自定义创意外观（方法 08）」的区别**：[方法 08](../08-custom-lut/README.md) 使用转换后的 JSON 滤镜驱动相机原厂创意外观管线，**照片与视频均可用**且支持 8 项微调与强度滑块；本方法（方法 16）激活 Sony 原生 **视频硬件 17³ VFX MLUT**，可直接导入标准 `.cube` 文件并支持 S-Log3 监看分离与 `PPLUT1–4` 烘焙。两者共存且自动互斥。

---

## 关键修复与验证范围

- **实机验证通过（`6.21 / 6.04 / 6.07 / 6.08 / 6.09`）**：
  - 原生 `.cube` 导入（SD & CFexpress A）、Log 拍摄与 `显示 LUT` 监看、`PPLUT1–4` 烘焙、`颜色/色调` Page 21 菜单重组、`选择 LUT` Fn/自定义键绑定；
  - `6.07` 修复从 `MR1`（自定义创意外观开、PP 关）切到 `M`（PP 开）时自定义创意外观色域残留导致画面过饱和的问题（`ap_lut_sync_custcl_domain`）；
  - `6.08` 扩容 `DmmCfg.bin` `Pool 0xaa`（`8 × 28.875 MB`），彻底解决 **5.7K OpenGate + S-Log3 / 3D-LUT 预览与录制严重卡顿（DMM `0xFFFF8026` 内存耗尽）**；
  - `6.09` 修复 `自定义创意外观` 禁用点击弹出精确原厂原因提示（`0x01C0EC78`）。
- **`6.10` 全量排查深度修复（实机开机验证通过 + 离线 CP/AP Unicorn 双 ASLR 仿真验证）**：
  1. 修复已有 `PP1..PP11` 开启再启用 Log 拍摄 / `PPLUT1..4` 时未强制覆盖 S-Log3 PP 的问题，并在退出 Log / `PPLUT` 时自动恢复原先缓存的 `DRO (0x4010)`、`CL (0x402F)`、`PP1..PP11 (0x4056)` 与带 PP 标记的 `ISO (0x4029)`；
  2. 修复 `MR` 槽位召回后旧槽位 LUT 缓存残留（`ap_lut_sync_after_mr_load()` 在同步前清空陈旧缓存）；
  3. 修复 CP `MLUT_DISPLAY_OFF (0x0156601C)` 语义，保持 `g[0xB98]` 严格二值（`0=PPLUT, 1=Log`），确保 `显示 LUT 关 → 开` 搭配用户 LUT 在下一帧 VD 即刻生效；
  4. 强制 `PPLUT1..4` 使用 `S-Gamut3.Cine`（AP `a1[7]=0` + CP 匹配）；
  5. 将 CP MLUT DMA 计数器拆分为单写者 `MLUT_DMA_SENT`（`0x01566010`）/ `MLUT_DMA_DONE`（`0x01566014`），并由 `k60_mlut_dma_done` 兜底修复 SMP 迟到中断竞态。
- **`6.11` 3D-LUT 存储与删除根治修复（已在 `6.12` 实机验收 + 离线 Unicorn 双 ASLR 仿真验证）**：
  1. **迁移全部用户 3D-LUT 持久化存储至 `/log/lut`**：原 `/setting`（`/dev/nflasha2`）仅为 20 MiB FAT12 分区，剩余约 3.8 MiB，导入 3–4 个 33³ `.cube` 后即耗尽报错；现将 `MountLut` 与 `0x8F80000` 用户 LUT 持久化模块全部 12 处路径统一迁至 `/log/lut`（`/dev/nflasha11`，500 MiB VFAT 可读写持久分区，可用 > 480 MiB），不影响 `/setting/clut/looks`（自定义创意外观）。
  2. **保留 `0x04B95C67` 原厂 SHF_MERGE 后缀 `"AAA\0"`**：原厂 `0x04B95C59..0x04B95C6A`（`"/usr/data/lut/AAA\0"`）尾部 `0x04B95C67` 被 UXEngine 启动代码 `0x01869A84` 复用为首图层名 `"AAA"`（`ux::core::ID::genID` → `createLayer`）；若直接对短路径零填充覆盖 `0x04B95C67` 会导致开机空指针黑屏重启。补丁精确写入 `b'/log/lut/AAA\x00\x00AAA\x00'`（18 字节），完整保留 `"AAA\0"`。
  3. **修复删除用户 LUT 不释放磁盘空间与重启复活**：挂钩原厂单槽删除流程 `0x3527420`（`port_user_lut_delete_cleanup`），在保留原厂日志输出后同步 `remove()` 该槽位在 `/log/lut/` 下的全部 9 个文件（`LUT%03d.{LUT,cube}{,.bak,.tmp}` 与 `.slot%03d.{bin,tmp,bak}`）。
- **`6.12` `PPLUT4 → MR1` 颜色叠加与并发 IPC 死锁根治（实机快速切槽 + 13 次录制验收通过，零报错）**：
  1. **修复 `M(PPLUT4) → MR1(PP 关 + 自定义创意外观)` 色彩叠加**：将 CP `vfx_mlut.c` 的 `CP_LOCK_MTX` 从非阻塞 `0x00549F50`（`pol_mtx`，Mutex 30 竞争时静默丢包）改为原厂阻塞锁 `0x00549D64`（`loc_mtx`）；在 `mlut_desired_lookname()` 增加 `g[0x200 / 4] != 0`（`pp_enable`）硬门控；`k60_mlut_off()` 同步清零 `MLUT_FW_LOOK`；收紧 `drain_hold`（要求 `g[0x60 / 4] == 0`）并补齐 `MLUT_OFF_STAGE 2 -> 1` 复位、`op=2 mode=2` 无条件清 `g[0x60]`；AP `ap_lut_sync_after_mr_load()` 每次 MR 召回均无条件向 CP Task 160 推送实时 `LUT1 op=2/1`。
  2. **修复原厂 `ap_infra_exec_wait`（`0x035ED6E0`）并发同步 IPC AB-BA 死锁**：挂钩 `0x035ED798`（`port_infra_sync_enter`）与 `0x035ED8E4`（`port_infra_sync_exit`），对 `reply != NULL` 调用在插入红黑树 `0x8A99AE0` 之前以 `.bss` 互斥锁 `og_infra_sync_mtx` 串行化并在解锁 `0x8A999C8` 后 LIFO 释放，消除 50 Hz 后台轮询与拨盘切换 `Seq 0xF3` 并发调用 `CMD 0x4000` 引发的永久卡死（实机 4 秒内 17 次连续切槽 + 4 次 OpenGate 切流 + 13 次录制全程零异常、关键队列全为 `A=0`）。
- **已知边界**：
  - 原生 3D-LUT 仅在 **视频 / S&Q 挡位** 生效（静态拍照与拍照挡直接按录像键 Direct Rec 保持原厂色彩路径，不干预照片）；
  - 仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局（源码与构建器见 [`native/open-gate/README.md`](../../native/open-gate/README.md) 与 [`reference-layout.json`](../../native/open-gate/reference-layout.json)）。

---

## 根目录 `LUT/` 扫描、4K FF 监看分离与相册回放联动

- **双路径 `.cube` 扫描**：除原厂 SD `PRIVATE/SONY/PRO/LUT/` 与 CFexpress `SONY/PRO/LUT/` 外，统一主线（`ap_media_dual_paths.c`）支持从存储卡根目录 **`LUT/`** 直接扫描导入 `.cube`（两种卡型统一根目录，已实机验收）。
- **`4K FF`（`0x5002`）Log 拍摄监看分离**：在 `XAVC S / HS 4K FF` 开启 Log 拍摄 + `显示 LUT` 时，主录制流（`IMYCO0 / SRC1`）保持纯净 S-Log3，LCD / EVF / HDMI 监看流（`IMYCO1`）独立路由至已套用 3D-LUT 的 `SRC2`（720p 代理时分流 `SRC3`）（已实机验收）。
- **相册视频回放 17³ 3D-LUT**：支持在相册回放 S-Log3 及 5 档自定义 Log（`0x41..0x45`）影片时实时应用嵌入 LUT、外置 `.cube` 或当前选择 LUT，详见[方法 21：相册视频回放实时 17³ 3D-LUT](../21-album-playback-3d-lut/README.md)。
- **VFX MLUT `YC2RGB +0x00A0` 旁路零偏移修复**：在实拍与相册回放的 `L1D_A/B` 旁路路径中显式清零硬件 `YC2RGB +0x00A0` 偏移寄存器，消除自定义 Log 与回放 3D-LUT 链路中的暗部偏色。
- **Cine EI / Cine EI Quick 与 5 档自定义 Log 扩展**：`Log 拍摄设置` 已扩展支持双基准 ISO 800/3200（详见[方法 34：Cine EI / Cine EI Quick](../34-cine-ei/README.md)）及 5 档原生 ISP 自定义 Log（ARRI LogC3 / RED Log3G10 / V-Log / F-Log2 / F-Log2 C，详见[方法 25](../25-arri-red-custom-log/README.md)）；启用自定义 Log 时自动置灰 S-Log3 专用内置 LUT 并防止误嵌 `SL3SG3*.cube`，同时在照片/视频/回放切换间保持 `Select LUT` 与照片自定义创意外观（[方法 08](../08-custom-lut/README.md)）严格隔离不互相覆盖。
