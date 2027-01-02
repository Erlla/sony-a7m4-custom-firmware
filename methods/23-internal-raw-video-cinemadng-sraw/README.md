# 方法 23：机内 RAW 视频录制（12-bit CinemaDNG 与 RDC6 `.SRAW v3`，2.3K–7K 全分辨率）

[English](README.en.md) · [原生源码与构建说明](../../native/cinemadng-raw-video/README.md) · [布局清单](../../native/cinemadng-raw-video/reference-layout.json) · [PC 端 SRAW 转码工具](../../native/cinemadng-raw-video/sraw_to_cdng.py) · [返回新增功能](../../README.md#二修改方法)

> **上游格式与代码致谢（Apache-2.0）**：本方法的 `.SRAW v3` 容器格式兼容规范与 PC 端转码器 [`native/cinemadng-raw-video/sraw_to_cdng.py`](../../native/cinemadng-raw-video/sraw_to_cdng.py) 的 RDC6 解码器/封装规格部分参考并衍生自 [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0，保留上游署名与修改声明，详见 [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md) 与 [REFERENCES.md](../../REFERENCES.md)）。机身端 CP RAW 钩子、AP PCIe eDMA + NEON 打包与异步写出引擎、Route B 零拷贝 exFAT AIO、UPIN 跨文件异步 DNG、同步 16-bit BWF WAV 录音及 2000 Hz Gyroflow 陀螺仪记录均为面向 A7M4 统一主线独立研发实现。

Sony ILCE-7M4（A7 IV）原厂不提供机内 RAW 视频录制能力。本方法直接打通 BIONZ XR **CP L0/L1 硬件线性 Bayer RAW（`ENC_TYPE=16`）与索尼硬件压缩 `RDC6`（`ENC_TYPE=6`）通路**，配合 **PCIe Gen3 eDMA（`/dev/pcidma`）→ 96 MiB AP DMM（`unit 0x81123`）→ 三核 ARM64 NEON 流水线**，在 **`拍摄 → 影像质量/记录`** 内集成 4 行原生菜单，实现 **2.3K 至 7K 3:2 片门全开** 机内 RAW 视频录制，并同步写出 **48 kHz 16-bit 立体声 BWF `.WAV` 音频**、**2000 Hz 硬件陀螺仪 `.gcsv`（Gyroflow v1.3）** 与逐帧 EXIF / 镜头 / SMPTE TimeCode 元数据。

---

## 系统架构与双路高速写入通路

```mermaid
flowchart TD
    subgraph UI["原生 4 行 RAW 视频菜单 (拍摄 -> 影像质量/记录, Group 0)"]
        M0["[12] MID 154 (0x09a): RAW视频 (关 / 开)"]
        M1["[13] MID  32 (0x020): RAW视频分辨率 (6 档动态过滤)"]
        M2["[14] MID  30 (0x01e): RAW视频帧率 (24/25/30/50/60p, 按制式与分辨率实时联动)"]
        M3["[15] MID  72 (0x048): RAW压缩比 (无压缩 DNG / RDC6压缩 SRAW)"]
    end

    subgraph CP["CP 侧：L0/L1 传感器 RAW 捕获与 8 槽环形描述符 (CPAPP-B.BIN: cdng_cp.c)"]
        HOOKS["Hook 1 (0x00431CFC): 无压缩模式切至 ENC_TYPE=16 (B2R=ON 保持干净取景)
Hook 2 (0x00A1FFE0): 自动升档 Movie 安全 DMM 池 (0x04C4 / 0x043E)
Hook 3 (0x0043B54C StartL2): 发布 64B 描述符至 0x01566580 (8 槽 + 双提交防撕裂)
同步刷出 CP 2000 Hz Mlog 陀螺仪环 (0x01A6167C) 与 DMM 覆写围栏"]
    end

    subgraph AP["AP 侧：PCIe eDMA + 三核 NEON 打包 + 双路落盘引擎 (cdng_ap_bridge.c)"]
        DMA["1. PCIe eDMA (/dev/pcidma ioctl 0x40185001)
96 MiB AP DMM (unit 0x81123) 双槽流水 DMA || NEON 打包重叠
64 B 快速轮询 + 相位预测休眠 + 打包提交即时 futex 唤醒"]
        PACK["2. 双模式高性能处理引擎 (CPU 0..2 绑核)
无压缩 DNG: 非临时 stnp q,q 12-bit NEON 打包 + 16 超行 L2 动态窃取 + 4096 B DNG 1.4 头
RDC6 SRAW: 3 核 NEON 256 KiB 分块拷贝 -> FRM3 帧封装 + 内联陀螺仪 LMB + A7M4INDX 尾索引"]
        SIDE["3. 同步伴生流 (独立单写者 + 2 MiB RU 对齐落盘)
ADT flow[5] -> 48 kHz 16-bit 立体声 BWF .WAV (MAP_POPULATE 4 MiB 环 + 256 KiB 64-bit 暂存 / USB 2 MiB RU)
CP Mlog -> 2000 Hz Gyroflow v1.3 .gcsv (1 MiB/16 s 缓写 + USB 4 MiB 双半环 2 MiB RU 对齐)"]
        WRITE["4. 高速写入与电源保护路径 (X:/SONY_RAW/CDNGxxxx/)
路径 A (PrFILE2 + UPIN 0x80200): 固定写环零拷贝异步 DNG (QD=24..28 + 4 KiB RU 分片直通 + O(1) 0x206 建文件)
路径 B (Route B exFAT): 直连 /dev/sda O_DIRECT Linux AIO (QD=28, 4 块 FIFO 子波, 44 MiB 预留) 写入 .SRAW
录制期抑制 UPM MSS/PSAVE 自动省电 (APO)，关机先停录再卸载 USB"]
        DMA --> PACK --> WRITE
        SIDE --> WRITE
    end

    UI -->|"CMD 0x4000 'CDNG' + REC 键拦截 (300 ms 去抖)"| CP
    CP -->|"PCIe Gen3 eDMA"| DMA
    WRITE --> PC["DaVinci Resolve 直接剪辑 .DNG
或使用 sraw_to_cdng.py 将 .SRAW 无损转码为 12/16-bit CinemaDNG"]
```

---

## 两档 RAW 压缩模式与 6 档分辨率支持矩阵

| `RAW压缩比` 档位 | 输出格式与每像素开销 | 可用分辨率（菜单自动动态过滤与提示） | 可用帧率（随 NTSC/PAL 制式切换） | 后期工作流 |
|---|---|---|---|---|
| **`无压缩 (DNG)`**（`compress_mode = 0`） | 12-bit 紧凑打包 linear CinemaDNG 1.4（`1.5 B/px` + 4 KiB 头，`Software = "ILCE-7M4 CDNG"`） | **`2.3K 16:9`**（`2334×1314`，全幅，约 `9.29 ms`）<br>**`3.5K OG 3:2`**（`3504×2336`，全幅，约 `11.85 ms`） | `2.3K 16:9`: `24/25/30/50/60p`<br>`3.5K OG 3:2`: `24/25/30/50p`（无压缩下移除 NTSC `60p`，提示 `0x0204E8FE`；`60p` 请选 `RDC6压缩 (SRAW)`） | **DaVinci Resolve 直接导入剪辑**（免转码，配套 `.WAV` + `.gcsv`） |
| **`RDC6压缩 (SRAW)`**（`compress_mode = 2`） | Sony 硬件 RDC6 压缩 `.SRAW v3` 容器（约 `1 B/px`，兼容 `xcsilent/a7iv-video-extensions` 规范） | **`2.3K 16:9`**（`2334×1314`）<br>**`3.5K OG 3:2`**（`3504×2336`）<br>**`S35 4.6K 16:9`**（`4672×2628`，约 `13.42 ms`）<br>**`5.8K 1.2x`**（`5760×3240`，约 `16.20 ms`）<br>**`7K FF 16:9`**（`7008×3942`，约 `26.80 ms`）<br>**`7K 3:2 OG`**（`7008×4672`，约 `26.80 ms`） | `2.3K / 3.5K OG / S35 4.6K`: `24/25/30/50/60p`<br>`5.8K 1.2x`: 仅 **PAL `50p`**<br>`7K FF 16:9`: `24/25/30p`<br>`7K 3:2 OG`: `24/25p` | 使用配套 [`sraw_to_cdng.py`](../../native/cinemadng-raw-video/sraw_to_cdng.py) 多核批量转为 12-bit 或 16-bit CinemaDNG |

---

## 存储卡 / USB-C SSD 目录结构

RAW 视频片段输出至存储卡或外置 SSD 根目录下的 **`SONY_RAW/`**，自动递增新建 `CDNG0001`、`CDNG0002`…，同时兼容 FAT32（8.3 短文件名 + 4 GiB 自动分卷）与 exFAT：

```text
X:/SONY_RAW/
├─ CDNG0001/                  # 无压缩 CinemaDNG 模式示例
│  ├─ F0000001.DNG            # 12-bit CinemaDNG 1.4 帧序列 (Software: "ILCE-7M4 CDNG")
│  ├─ F0000002.DNG
│  ├─ ...
│  ├─ C0001.WAV               # 同步 48 kHz 16-bit 立体声 BWF+iXML 1.52 实时时间码 WAV 音频
│  └─ C0001.gcsv              # 2000 Hz 硬件陀螺仪数据 (Gyroflow v1.3, FAT32 下为 .GCV)
└─ CDNG0002/                  # RDC6 .SRAW v3 模式示例
   ├─ C0002.SRAW              # .SRAW v3 主卷 (含实时 SMPTE 时间码, FAT32 超 4 GiB 自动分卷)
   ├─ C0002.WAV               # 同步 48 kHz 16-bit 立体声 BWF+iXML 1.52 实时时间码 WAV 音频
   └─ C0002.gcsv              # 2000 Hz 伴生陀螺仪侧车 (同时内嵌 FRM3 陀螺仪数据)
```

> **使用与介质建议**：
> - **白平衡元数据与防撕裂加固**：[`cdng_wb_meta.c`](../../native/cinemadng-raw-video/cdng_wb_meta.c) 覆盖全部 16 种索尼白平衡模式（手动色温/滤光片、9 档预设、CWB 1–3 与 AWB），实时向 `.SRAW v3` 文件头/帧头与 `.DNG` 写入准确色温 Kelvin 及 AB/GM 偏移；1-VD 防撕裂采用 `Pre-DMA 1500 us` 帧龄守卫消除剧烈运动画面撕裂；Table-2 16B 修复确保将 `RAW视频分辨率` 与 `RAW视频帧率` 添加至「我的菜单」时名称与条目完全准确。
> - **回放预览缩略图与联动删除 RAW 文件夹**：每次录制完成后，[`raw_thumb_ap.c`](../../native/cinemadng-raw-video/raw_thumb_ap.c) 通过守护进程 [`me_dbl_raw_thumb.c`](../../native/double-exposure/daemon/me_dbl_raw_thumb.c) 在后台零阻塞生成一张 **1296×864（16 px MCU 对齐，无底部紫线）** 预览 JPEG 并注册进原厂 DCF/SIDB 相册，在画面左侧无遮挡区域展示分辨率、帧率、时长、色温、格式与掉帧标记；在相册回放中**删除该 RAW 预览缩略图时，自动联动删除对应的 `X:/SONY_RAW/CDNGxxxx/` 视频文件夹**。
> - **双卡槽录制目标选择（插槽 1 / 插槽 2 / USB SSD）**：[`cdng_ap_bridge.c`](../../native/cinemadng-raw-video/cdng_ap_bridge.c) 自动读取机身原厂「摄像媒体设置」（`native_movie_rec_media_get`，`0x28f54c0`），透明支持录制至 **插槽 1（CFexpress Type A / SD）**、**插槽 2（SD）** 或被接管的 **USB-C SSD**，并在 exFAT Route B 遇空间不足（`ENOSPC`）时安全排空收尾；
> - **开启互锁与关闭自动还原**：开启 `RAW视频` 时，[`cdng_menu_hooks.c`](../../native/cinemadng-raw-video/cdng_menu_hooks.c) 与 [`cdng_ap_bridge.c`](../../native/cinemadng-raw-video/cdng_ap_bridge.c) 自动将开启前全部常规视频与 S&Q 格式/帧率/代理/APS-C 配置原子快照至 `/setting/cdng_prev.bin`（`'CDPR'` 校验），同时实时置灰锁定 `文件格式 (MID 34)`、动态影像设置、S&Q、代理与 APS-C 菜单项；关闭 `RAW视频` 后自动无损恢复原厂或自定义视频格式（不再重置回默认 XAVC S 4K），并严格保持原厂 MenuDB `0x03eb07a0` 表字节一致。
> - **2.3K 24/25/30p DNG** 或 **2.3K–3.5K RDC6 SRAW**：CFexpress Type A 或外置 10 Gbps USB-C SSD（[方法 19](../19-usb-ssd-recording/README.md)）均有充足裕度；
> - **3.5K OG 50p DNG** 或 **4.6K / 5.8K / 7K RDC6 SRAW**：强烈推荐使用 **CFexpress Type A** 或 **exFAT 格式化 10 Gbps USB-C SSD**（搭配 UASP 32 流 `uas.ko`、Route B 零拷贝 AIO 与 `UPIN 0x80200` 异步 DNG 写环）。

---

## PC 端 `.SRAW v3` 转码为 CinemaDNG（`sraw_to_cdng.py`）

配套纯 Python + NumPy 多核转码器位于 [`native/cinemadng-raw-video/sraw_to_cdng.py`](../../native/cinemadng-raw-video/sraw_to_cdng.py)（Apache-2.0，仅需 `Python 3.10+` 与 `numpy`），支持 FAT32 分卷自动拼接（`C0001.SRAW` + `C0001_01.SRAW`…）、批量扫描 `SONY_RAW/CDNG*`、复制伴生 `.WAV` 并导出 Gyroflow `.gcsv`：

```powershell
# 查看单个片段或整张卡 SONY_RAW 目录的解析元数据（不转码）
python native/cinemadng-raw-video/sraw_to_cdng.py X:\SONY_RAW\CDNG0002 --info

# 转为 16-bit 无损量化 CinemaDNG（默认 --bits 16，自动复制 WAV 与 .gcsv）
python native/cinemadng-raw-video/sraw_to_cdng.py X:\SONY_RAW\CDNG0002 -o D:\Exports\CDNG0002

# 转为体积更小的 12-bit 紧凑打包 CinemaDNG（指定并行进程数）
python native/cinemadng-raw-video/sraw_to_cdng.py X:\SONY_RAW --bits 12 --workers 8 -o D:\Exports\RAW_Batch
```

- 常用选项：`--bits {12,16}`（12-bit 紧凑打包或 16-bit 零重定量）、`--workers N`（多进程并行）、`--gyro-source {auto,sidecar,inline}`（优先伴生 `.gcsv`/`.GCV` 并自动回退内联陀螺仪）、`--active-offset X,Y`（覆盖偶对齐 Bayer 有效区起点）、`--verify-hash`（校验 `FRM3` FNV-1a64 帧头哈希）、`--no-wav` / `--no-gyro`。
- 转码输出的 DNG `Software` 标签（`0x0131`）为 `"ILCE-7M4 SRAW-to-CDNG"`，内置经过实机标定的 A7M4 双光源 `ColorMatrix1/2`、`ForwardMatrix1/2`、`AsShotNeutral = [1, 1, 1]`（BIONZ XR L1 已完成数字白平衡）与机身实时同步的 SMPTE 12M DF / ST 12-2 时间码（配套 `.WAV` 内嵌 64-bit 48 kHz BWF `bext` + `iXML 1.52` 时间码），可直接拖入 DaVinci Resolve 音画同步剪辑与调色。

---

## 验证范围与已知边界

- **已在 Sony ILCE-7M4 实机验收通过**：
  - 12-bit 无压缩 CinemaDNG（`2.3K 16:9` 24–60p / `3.5K OG 3:2` 锁定 PAL `50p` 与 24/25/30p，`ENC_TYPE=16` B2R=ON 干净取景、DNG 1.4 色彩与逐帧 EXIF/RTC/镜头元数据）与 Sony 硬件 `RDC6` `.SRAW v3`（`2.3K–7K 3:2 OG` 全 6 档分辨率，含 `3.5K OG 60p`）；
  - 精简两档压缩菜单（`无压缩 (DNG)` / `RDC6压缩 (SRAW)`，含 `3.5K OG` 无压缩禁用 NTSC 60p 提示 `0x0204E8FE`）、独立 `X:/SONY_RAW/CDNGxxxx/` 根目录与无版本号 `ILCE-7M4 CDNG` / `ILCE-7M4 SRAW-to-CDNG` 标签；
  - USB-C SSD Route B 零拷贝直连 `/dev/sda` exFAT `O_DIRECT` AIO（`QD=28` 4 块 FIFO 子波，`44 MiB` 预留解锁 3 槽 7K OG / 5 槽 5.8K 50p）、`UPIN 0x80200` 异步 DNG（`48 MiB` 预留 7–8 槽、`4 KiB` `USB_PIN_AIO_MIN_BYTES` 消除 `t=8s` 后 RU 分片掉帧、`0x0239c0` VPG `pgMode` 保活与新鲜目录 `O(1)` `Fsys_Open 0x206` 建文件）、16 超行 L2 动态窃取 + `256 KiB` 拷贝分块、2 MiB RU 对齐 BWF `.WAV`（`MAP_POPULATE` 预缺页 + 256 KiB 64-bit 暂存）与 2000 Hz Gyroflow `.gcsv`（1 MiB/16 s 缓写 + USB 4 MiB 双半环）、UPM `UPM_TSK_MSS` / `k_psave_api` 录制防自动省电（APO）及关机先停录后卸载 USB 排序，以及 `sraw_to_cdng.py` PC 端转码与静态 HEIF `RemotePresenter 0x024506b8` 兼容保护。
- **离线仿真与静态回归**：全套 2× ASLR Unicorn（含 Stage 1B/1C、Route B 19 项真 exFAT 10 点 fsck 套件、65,536 值 bit-exact NEON `stnp q,q` 与 0-LSE 扫描）全部通过。
- **限制**：
  - 仅在标准视频模式（Movie）下可用，S&Q 与缩时模式自动置灰；
  - `3.5K OG 3:2` 在无压缩 DNG 模式下仅支持 `24/25/30/50p`（NTSC `60p` 受存储持续带宽限制仅在 `RDC6压缩 (SRAW)` 下开放）；
  - 极高分辨率/高帧率 RAW 持续码率远高于普通 MP4，正式拍摄前请务必实测所用 CFexpress Type A 卡或 10 Gbps USB-C SSD 的持续写入余量；
  - 仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局。
