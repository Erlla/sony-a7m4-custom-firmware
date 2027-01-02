# 方法 26：机内多重曝光与全屏取景重影辅助（4 混合模式）

[English](README.en.md) · [原生源码与实现说明](../../native/double-exposure/README.md) · [布局清单](../../native/double-exposure/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

> **上游致谢**：本方法的全屏取景重影辅助与机内双重曝光交互思路参考自 [`Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay`](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay)，并针对 Sony ILCE-7M4（A7 IV）固件与显示架构完全原生重写。

Sony ILCE-7M4（A7 IV）原厂未提供机内多重曝光功能。本方法在 **`拍摄 → 拍摄模式 → 多重曝光`**（`Group 0x05`，`MID 499 / 0x1f3`）以及 **静态照片 Fn 快捷菜单** 新增原生 5 档控制项（支持 Off/On 状态磁贴图标与全文本选择列表），支持 **平均 / 亮部 / 暗部 / 叠加** 四种流式 NEON 无损加速机内 JPEG 合成模式、**全屏硬件 Z-Order 实时取景重影叠加（HUD 与波形图/水平仪清晰置顶）**、**非阻塞 OSD 合成进度/结果提示胶囊**，以及 **相册单张回放长按删除键手动双张合成**。

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph AP["AP 侧：原生菜单、全屏重影、OSD 胶囊与事件状态机 (me_dbl_ap / ghost / banner)"]
        MENU["拍摄 -> 拍摄模式 -> 多重曝光 (Group 0x05, MID 499 / 0x1f3) + 静态 Fn 快捷菜单
5 档模式: 关 / 平均 / 亮部 / 暗部 / 叠加 (持久化 /setting/me_dbl.dat)
34 语种 UXC 0x0204E903..0x0204E910
仅限单张拍摄 (0x0007FFFE) + JPEG/RAW+JPEG (非单张或纯 RAW/HEIF 时主菜单与 Fn 均置灰)"]
        GHOST["全屏硬件 Z-Order 重影层 (me_dbl_ghost.c)
惰性创建 ZGH 图层并插入 'AAA' 之前 (GPE 硬件合成, HUD/AF框置顶)
适配 LCD 640x480 与 EVF 640x428, 横竖屏 CW/CCW 与翻转屏镜像
双槽 Dekker 无锁切换 + /setting/ghost8.on 断点续传"]
        BANNER["非阻塞 OSD 状态胶囊 (me_dbl_banner.c)
复用 libObj.so PRE_TRAMP 回调 (与屏幕校色无缝共存)
横竖屏 RGBA4444/8888 直绘: 合成中动画 / 合成完成 / 失败 / 尺寸不符"]
        FSM["0 Hz 事件驱动工作线程 (me_dbl_ap.c)
挂钩 MPR StillWriteFinished + 回放 ReadStillImage 长按删除键 (>=0.9 s)
经 PrFILE2 暂存 -> Unix Socket /tmp_wbshd/me_dbl.sock
写回目标卡槽新 DCF 编号并更新 sidb + DcfNamer 位图"]
        MENU --> FSM
        FSM --> GHOST
        FSM --> BANNER
    end

    subgraph DAEMON["独立 AP Linux 守护进程 (/usr/ssh/me_dbl_daemon)"]
        RENDER["3 级快速重影渲染器 (me_dbl_ghost_render.c)
Tier 1 APP2 MPF 预览 (~30 ms) -> Tier 2 4x4 半 IDCT -> Tier 3 全尺寸解码
生成 1,843,264 B 'MGH1' (横屏/CW/CCW 3 平面 4x4 Bayer RGBA4444)"]
        BLEND["流式 ARM64 NEON 无损加速 4 模式 JPEG 合成器 (me_dbl_jpeg.c + me_dbl_exif.c)
4B SWAR 码流写入 / 4:2:2 YCbCr NEON 平均快路径 / 512 KiB 临时 mmap I/O
支持 SOF0/SOF1 与 4:4:4/4:2:2/4:2:0/4:4:0/灰度, 33 MP 峰值内存 ~1.4 MiB
保留主图 EXIF/ICC、剥离旧 MPF、重建 160x120 缩略图并原子落盘"]
    end

    FSM <-->|"800 B MED1 RPC / 64 B 响应 (/tmp_wbshd/me_dbl.sock)"| RENDER
    FSM <-->|"OP_BLEND_2SHOT"| BLEND
    RENDER -->|"mmap /tmp_wbshd/me_dbl_ghost.bin"| GHOST
    BLEND -->|"标准 JPEG + 实时相册可见"| CARD["原图 1 & 2 完整保留 + 卡槽同目录新建合成照片"]
```

---

## 四种混合模式与互锁规则

| 菜单档位 | 像素混合公式 | 典型适用场景 |
|---|---|---|
| **`关`（Off）** | 原厂直通（0 额外开销） | 常规拍摄 |
| **`平均`（Average）** | `(A + B + 1) >> 1` | 均衡曝光双重影、人像与风景叠影 |
| **`亮部`（Brighten）** | `max(A, B)` | 暗背景叠加星轨、烟花、光绘或高光轮廓 |
| **`暗部`（Darken）** | `min(A, B)` | 亮背景剪影叠加暗部纹理 |
| **`叠加`（Additive）** | `min(255, A + B)` | 胶片式曝光叠加增强高亮层次 |

- **拍摄端互锁与自动保护**：
  - **格式要求**：要求输出包含 JPEG（`JPEG` 或 `RAW+JPEG`，或在双卡分类记录下至少一个卡槽输出 JPEG）；在纯 `RAW` 或 `HEIF` 模式下（即使当前已开启多重曝光）主菜单与静态 Fn 菜单均自动置灰并弹出 `仅限JPG/RAW+JPG` 提示。
  - **驱动模式互锁**：严格限定为 **单张拍摄**（`ME_DBL_CONT_BURST_MASK = 0x0007FFFE`）；在 **自拍定时、连拍（Lo/Mid/Hi/Hi+/高速连拍）与各类包围曝光** 模式下主菜单与静态 Fn 菜单均自动置灰（34 语种提示 `当前拍摄模式下不可用`）并在运行时自动静默退让，保留已保存的模式设置，切回单张拍摄后自动恢复。
  - **开关并发与关机落盘加固**：`cfg_flushed_gen` 与 `session_gen` 世代号防护确保中途切换为「关」或热关机/休眠时立即安全中止在途配对、解锁菜单并完整落盘状态。
  - **与 B 门定时器互斥**：与[方法 28（机械/前帘 B 门定时器）](../28-bulb-timer/README.md)双向互斥。
  - **双卡与原图保护**：始终完整保留原始第 1 张与第 2 张照片（及对应 RAW），合成结果自动分配同目录下一个未占用的 DCF 编号并实时注册至机内相册数据库（`sidb` + `DcfNamer`），无需重启即可在相册查看；同时记录（Simult）模式下自动去重避免重复合成。

---

## 使用方式

### 1. 实拍双张自动合成（带全屏取景重影）

1. 将照片文件格式设为 **`JPEG`** 或 **`RAW+JPEG`**，驱动模式设为 **`单张拍摄`**。
2. 进入 **`MENU → 拍摄 → 拍摄模式 → 多重曝光`**（或将其加入 **`设置 → 操作自定义 → Fn 菜单设置（静态）`** 快速调用），选择 **`平均` / `亮部` / `暗部` / `叠加`**。
3. 拍下第 1 张照片后，LCD 与 EVF 实时取景画面会自动叠加上一张的半透明全屏重影（取景参数、对焦框、波形图与水平仪均清晰显示在重影之上，并随横竖屏和翻转屏自动适配）。
4. 构图对齐后拍下第 2 张照片，重影立即隐藏，屏幕顶部弹出非阻塞状态胶囊显示 `多重曝光 合成中...`，完成后提示 `多重曝光 合成完成` 并在当前卡槽生成新合成 JPEG。

### 2. 相册单张回放长按删除键手动合成

- 即使在连拍模式下，只要已选定任一多重曝光混合模式，进入**相册单张回放**界面即可随时手动合成：
  - **短按删除键（`< 0.9 s`）**：保持原厂删除行为；
  - **长按删除键（`≥ 0.9 s`）**：抑制删除，直接将当前浏览照片与上一张同尺寸 JPEG 按当前选定混合模式合成为新照片（若两张分辨率尺寸不一致，状态胶囊会提示 `多重曝光 尺寸不符`）。

> **应急开关**：机内 `/setting/ghost8.on` 保存待配对第 1 张的断点信息（支持关机或休眠后恢复重影）；如需临时仅关闭重影叠加层，可创建空文件 `/setting/ghost8.off`（删除后恢复）。

---

## 源码布局与验证边界

- **原生源码目录**：[`native/double-exposure/`](../../native/double-exposure/README.md)（含 `me_dbl_proto.h`、`ap/me_dbl_{ap,banner,ghost}.{c,h}`、`daemon/me_dbl_{daemon,exif,ghost_render,jpeg,raw_thumb}.{c,h}`、`daemon/build_me_dbl_daemon.py`、`reference-layout.json`；守护进程同时为[方法 23（机内 RAW 视频）](../23-internal-raw-video-cinemadng-sraw/README.md)提供 1296×864 相册预览卡片渲染服务）。
- **验证范围**：
  - 宿主与实拍 33 MP JPEG 基准测试通过（`7008×4672` 2-Shot 流式合成峰值工作内存 `~1.4 MiB`，Tier 1 MPF 重影渲染 `~30 ms`，4 模式 ARM64 NEON 逐像素一致，支持精简 `--no-log` 守护进程构建）。
  - AP 侧 2× ASLR Unicorn 回归验证通过（覆盖 `MID 499` Group `0x05` 菜单与 34×14 UXC、连拍/格式/B 门定时器互斥、LCD/EVF 全 DISP 白名单与 6 参 EVF 硬件缩放、非阻塞 OSD 状态胶囊及与屏幕校色共存、`sidb`/`DcfNamer` 更新与回放长按删除键）。
- **边界说明**：
  - 当前离线仿真与宿主实拍基准全部通过，实机综合体验以刷机实测为准；
  - 合成输入需为同尺寸 JPEG（支持 `JPEG` 与 `RAW+JPEG` 中的 JPEG 帧），不支持纯 RAW 或 HEIF 像素直接混合。

## 致谢

全屏取景重影与机内双重曝光交互设计参考自 [`Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay`](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay)，特此致谢。
