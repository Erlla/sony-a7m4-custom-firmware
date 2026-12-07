# 方法 12：无裁切全画幅 4K 60P / 50P（XAVC S & XAVC HS，支持真代理录制）

[English](README.en.md) · [详细修改位置与全链路实现](IMPLEMENTATION.md) · [原生源码](../../native/uncropped-4k60-ff/README.md) · [返回修改方法](../../README.md#二修改方法)

Sony ILCE-7M4（A7 IV）原厂在 4K 60P / 50P 模式下会强制裁切为 **Super 35 / APS-C（约 1.5× 视角裁切）**。本方法启用传感器全画幅高速读出模式 **`0x5002`（`3504 × 2336` 全幅 1:1 方形像素读出）**，经 CP 双核 `SRC1` 实时缩放至标准 `3840 × 2160` 4K 分辨率，在原厂视频「文件格式」菜单（`MID 34`）顶部新增两个独立全画幅 60P / 50P 选项，同时覆盖 **NTSC 60P / PAL 50P**、**H.264 / H.265 双编码**、**Active EIS 增强防抖全幅视野对齐** 以及 **720p / 1080p 真实双流代理录制**。

---

## 视频流完整处理流程图（主码流 + 真代理 + 实时预览）

本方法贯通 **Sensor (`0x5002`) → CP (`CPAPP-B.BIN`) → AVCAM (`av-cam.bin`) → MPR (`libmpr.so` / `libInfraAvbbc.so`) → AP (`appFw.so`)** 五层协同，数据流在 CP 双核 `SRC1` 后分叉为 **主编码流 (`IMYCO0`)** 与 **预览/真代理流 (`IMYCO1`)**：

```mermaid
flowchart TD
    subgraph CTRL["控制面：菜单选择、零裁切闪变与切换防护"]
        MENU["用户选择 MID 34 菜单项
0x1606: XAVC S 4K 60/50P FF (H.264)
0x1607: XAVC HS 4K 60/50P FF (H.265)"] --> AP["AP appFw.so (R358 / R359)
S-FF <-> HS-FF 直接互切 & OG <-> FF 双向直切
退出相册 / MR 切转盘抢先下发 CMD 0x40A2/0x40A3 (FF)
R359 无锁竞态与中切换防误录门控
透传真实代理录制参数 (PRM 0x5A7)"]
    end

    subgraph CP_PIPE["CP / ISP 流水线 (CPAPP-B.BIN, 驱动模式 0x5002)"]
        SEN["1. CMOS 传感器全画幅 60/50fps 读出
驱动模式 0x5002: 3504 x 2336 (无 APS-C 裁切)
STBY 待机走 0x0B20 (2160x1214), REC 切 0x5002"]
        --> SGC["2. SGC / STP / Active EIS 几何处理
is_ff_movie_cp 强制锁定全宽视频 SGC 表 0x001113B4 (3504x2336)
彻底消除静态 0x00C01A48 (1754x2336) 2:1 LCD 横向拉伸
3520/3504 STP 表 + Active EIS UPM (5946x3344) 视野对齐"]
        SGC --> L2["3. L2 图像处理 (TDL / DST / VFX)
R347 绕过纯直连录制 DCE 误检
R350/R351 停录 0x5002->0x0B20 冲突帧置 [img+0x11F6]=1 丢弃
消除停录 167 ms 旧帧回跳"]
        L2 --> SRC1["4. 双核 SRC1 实时缩放 (3504x1971 -> 3840x2160)
0xA329EE DMM 延迟释放锁保护输入/输出缓冲
拆分两路硬件 DMA 输出: IMYCO0 & IMYCO1"]
    end

    subgraph AV_PIPE["AVCAM 编码与代理流水线 (av-cam.bin, LIRO RTOS)"]
        SRC1 -->|"通道 0: IMYCO0 (完整 3840x2160 10-bit 4:2:2)
DMM 池 0x488"| LIRO["5a. R344 LIRO RTOS 帧身份表
sns_ctx / loc_cpu / unl_cpu 原生锁保护
消除高优 IMLENCSTAT/VDT 抢占 TSKVIDENC 死锁"]
        LIRO --> ENC0["6a. Imola 硬件编码器 ch=0 (主码流)
编码 XAVC S (H.264) 或 XAVC HS (H.265)
4K 60P / 50P (共 7 组码率/色深档位)"]

        SRC1 -->|"通道 1: IMYCO1 (步长 3840x2160 / 有效宽 3824x2160)
R350 保留 16 px 右边界防止 VFY 越界亮线"| VFY["5b. 实时预览显示 (VFY 4x 缩放)
AP 临时置 PRM[0x643]=0 显示原厂红色录制框"]
        VFY --> LCD["LCD / EVF 16:9 无裁切实时预览"]

        SRC1 -->|"代理开启时 (IMYCO1 3824x2160)"| SRC0["5c. AVCAM VDT + FF Proxy SRC0 (4 处纯分支钩子)
0x1DE350 放行 3824x2160 -> 720p/1080p @ <=60fps
0x1C66A0 按 3840 计算精确 1280x720 / 1920x1080
0x1C69CC / 0x1C75FC 改用独立 0x487 缓冲池 (3.31 MB x 8)"]
        SRC0 --> ENC1["6b. Imola 硬件编码器 ch=1 (真代理流)
同步编码 720p / 1080p Proxy 码流
与主池 0x488 零缓冲争用"]
    end

    subgraph MUX["封装与存储 (libInfraAvbbc.so -> libmpr.so)"]
        ENC0 --> MPR["7. libmpr.so (R357 双编码校验放行)
4 处校验点放行全部 7 组 AVC/HEVC 60P/50P 档位
双流 EncOpen2 分别封装主视频与代理视频"]
        ENC1 --> MPR
        MPR --> SD["8. 写入 SD 卡: 全画幅 4K 60/50P MP4 + 可选 Proxy MP4"]
    end

    AP -.->|"视频参数与防裁切同步"| SGC
    AP -.->|"双编码/双制式 PRM 配置"| MPR
```

---

## 支持的编码与码率档位（NTSC 60P & PAL 50P）

| 菜单项 | 编码格式 | 码率 / 采样色深 | `VideoParamComb` | 帧率 / 录制 PRM |
|---|---|---|---|---|
| `XAVC S 4K 60/50P FF` (`0x1606`) | H.264 (AVC) | 200M 4:2:2 10bit | `2` | 帧率 `0x530` / 码率 `0x53A` |
| `XAVC S 4K 60/50P FF` (`0x1606`) | H.264 (AVC) | 150M 4:2:0 8bit | `0` | 帧率 `0x530` / 码率 `0x53A` |
| `XAVC HS 4K 60/50P FF` (`0x1607`) | H.265 (HEVC) | 200M 4:2:2 10bit | `7` | 帧率 `0x52F` / 码率 `0x537` |
| `XAVC HS 4K 60/50P FF` (`0x1607`) | H.265 (HEVC) | 150M 4:2:0 10bit | `5` | 帧率 `0x52F` / 码率 `0x537` |
| `XAVC HS 4K 60/50P FF` (`0x1607`) | H.265 (HEVC) | 100M 4:2:2 10bit | `7` | 帧率 `0x52F` / 码率 `0x537` |
| `XAVC HS 4K 60/50P FF` (`0x1607`) | H.265 (HEVC) | 75M 4:2:0 10bit | `5` | 帧率 `0x52F` / 码率 `0x537` |
| `XAVC HS 4K 60/50P FF` (`0x1607`) | H.265 (HEVC) | 45M 4:2:0 10bit | `5` | 帧率 `0x52F` / 码率 `0x537` |

---

## 与原厂 4K 60P/50P 对比与使用说明

| 对比项 | 原厂 4K 60P / 50P | 本方法（全画幅 4K 60P / 50P FF） |
|---|---|---|
| 视角 / 裁切 | 强制 APS-C / Super 35（约 1.5× 裁切） | **无裁切全画幅**（与 4K 24P/30P 同等视野，含 Active EIS 对齐） |
| 传感器读出 | APS-C 区域 4.6K 超采 | 全画幅 `3504 × 2336` 高速读出后经 CP 双核 `SRC1` 缩放至 `3840 × 2160` |
| 代理录制 | 支持 | **支持真实 720p / 1080p 双流代理**（AVCAM `SRC0` + 独立 `0x487` 缓冲池） |
| 原厂模式保留 | — | 保留全部原厂 APS-C 4K 60P/50P、4K 24P/30P、照片与 S&Q，互不干扰 |

### 使用方式
1. 进入视频模式（Movie），打开 `MENU → 拍摄 → 影像质量 → 文件格式`。
2. 选择顶部的 **`XAVC S 4K 60/50P FF`**（H.264）或 **`XAVC HS 4K 60/50P FF`**（H.265），并可在原厂「录制设置」中选择对应 60p/50p 码率及按需开关「代理录制」。
3. 支持在 S-FF 与 HS-FF 之间直接切换，并支持与 [OpenGate 3:2](../11-open-gate/README.md) 双向切换（注：从 FF 切往 OpenGate 前需先关闭代理录制）。

---

## 验证范围与已知说明

- **实机验证记录**：
  - `R358 (6.93)` 已在 ILCE-7M4 实机验证通过：NTSC 60P & PAL 50P 下的 `XAVC S 4K FF` / `XAVC HS 4K FF` 录制、直接互切、Active EIS 视野对齐、退出相册/MR 切转盘零裁切闪变、LCD 无右边缘亮线与无横向拉伸。
  - `7.00` 已在 ILCE-7M4 实机确认 **PAL 50P 与 NTSC 60P 全画幅 4K 真代理录制**正常。
  - `7.02` 修复了使用过 OpenGate 后从 `HS-FF` 切回 `S-FF` 触发 `NR_BEFORE_MISMATCH` 回退的竞态缺陷，已完成双 ASLR 离线指令级与全量帧校验，**最新融合版（7.02–7.03）待最终实机复测确认**。
- **物理光学特性提示**：待机预览（`0x0B20`, `2160×1214`）与录制（`0x5002`, `3504×1971`）存在约 2%–3% 原生 L2 边距差异，属保留 100% 无裁切全画幅录制视野的预期表现；因传感器采用 `3504×2336` 全幅高速读出，画质解析力略低于 7K 超采的 4K 24p/30p，属于换取全画幅无裁切 60P/50P 的硬件读出折中。
