# 方法 19：USB-C 外置固态硬盘录制（照片与视频直录外置 SSD）

[English](README.en.md) · [原生源码与构建脚本](../../native/usb-ssd-recording/README.md) · [布局清单](../../native/usb-ssd-recording/reference-layout.json) · [返回修改方法](../../README.md#二修改方法)

Sony ILCE-7M4（A7 IV）原厂 USB-C 接口仅支持作为 USB 从设备（Device：MSC / MTP / PC 遥控 / 流式传输），未开放 USB 主机（Host）直连外置移动固态硬盘录制的固件支持。本方法通过 **Stage 1A 硬件建链守护进程 + Stage 1B 双槽对称媒体代理 + Stage 1C 纯原生菜单联动** 三层协同，使相机通过机身 **USB-C 10 Gbps（USB 3.2 Gen 2）** 接口直接识别、格式化并读写外置 USB-C 固态硬盘，无缝接管**插槽 1 或插槽 2**，透明支持照片连拍与全部原厂/自定义视频格式（含 4K 60P FF、OpenGate 3:2、5.8K PAL 50P 等）直录外置硬盘，且另一物理卡槽保持 100% 原厂可用。

---

## 实机展示

开启「USB硬盘外录」后，`设置 → USB` 单页原生内联显示全部 7 项：上方 3 项原厂 USB 选项自动置灰锁定，下方实时展示接管插槽（`插槽1`）、外接硬盘型号（`WDS500G2B0C-00PXH0`）与握手速率（`10 Gbps`）：

![设置 → USB 原生内联界面：USB硬盘外录开启、接管插槽1、实时显示硬盘型号与 10 Gbps 速率](images/setup-usb-ssd-menu.jpg)

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph UI["Stage 1C：纯原生控制菜单与电源联动 (appFw.so + 34 份 UXC)"]
        MENU["设置 → USB (Group 0x3d, 单页 7 项完整显示)
[5] USB硬盘外录 (MID 0x45d: 开/关)
[6] USB硬盘接管插槽 (MID 0x45c: 插槽1/插槽2)
[7] USB硬盘名称 (MID 0x45b: 实时型号 / '-', 只读不可点)
[8] USB连接速率 (MID 0x45e: 10 Gbps / 5 Gbps / 480 Mbps / '-')"]
        LOCK["全局互斥与兼容保护
开启外录时置灰 USB连接模式(1113) / LUN(1120) / 电源供给(1121)
单口 0x449 拦截恢复原厂 PC MSC 行为
4 处 0x1b97d78 钩子确保插拔盘/切槽留在当前菜单
暖休眠/唤醒虚表钩子 (0x59cd9f8/0x59cdb10/0x59cdac0)"]
        MENU --> LOCK
    end

    subgraph DAEMON["Stage 1A：硬件主机建链与热插拔守护进程 (/usr/ssh/usb_ssd_daemon)"]
        IPC["共享协议 (usb_ssd_proto.h)
/setting/usb_ssd.bin (64 B 持久化)
/tmp_wbshd/usb_ssd_state.bin (512 B mmap 邮箱)"]
        HW["Beets Type-C DRP/Host + CC1/CC2 方向切换 (10 Gbps)
DWC3 f10c0000.usb 主从角色切换 & xHCI 枚举
读取 /sys/block/sda 型号 / 容量 / 速率
暖休眠前 sync 落盘、关停 xHCI 并回退 Sink/Device"]
        IPC <--> HW
    end

    subgraph PROXY["Stage 1B：双槽对称媒体代理 (libInfraMediaCommon.so + libInfraMediaDetect.so)"]
        DET["libInfraMediaDetect.so (零额外线程)
复用 100 ms CyclicHander @ 0xc4a0
仅在 enabled=1 && media_online=1 时接管目标槽
300 ms 物理卡 <-> SSD 切换防抖窗口"]
        CMN["libInfraMediaCommon.so (mcmn_drv_rm_mount/open/reject)
以 O_DIRECT + Linux AIO (4 MiB) 直连 /dev/sda
插槽 1 模拟 CFexpress Type A (0x8701 / VPG200)
插槽 2 模拟 SDXC UHS-II (0x8202 / V90)
完整响应 pg_ctl 0..10 (格式化/挂载/录制)"]
        DET --> CMN
    end

    MENU <-->|"mmap 状态与命令邮箱"| IPC
    LOCK -.->|"MPR 0x1006/0x1007 录像忙锁"| IPC
    IPC -->|"online / target_slot"| DET
    CMN -->|"透明复用原厂 摄像媒体设置 (MID 190/191)"| APP["原生拍照 / 视频录制 / 回放 / 格式化管线"]
    HW <-->|"USB-C 10 Gbps /dev/sda"| SSD["外置 USB-C 固态硬盘"]
```

---

## 菜单逻辑与使用方式

进入 **`MENU → 设置 → USB`**，在原厂 3 项下方新增 4 行 100% 原生内联条目（全页共 7 行，无需翻页）：

1. **`USB硬盘外录`**（`开` / `关`）：
   - **开启后**：自动启用 USB-C 主机模式侦测外接固态硬盘，同时自动置灰锁定上方的 **`USB连接模式`**、**`USB LUN设定`** 与 **`USB电源供给`**（避免与外录冲突），点击时弹出原厂禁用提示；
   - **关闭后**：等待录制及打开句柄完全归零，安全卸载硬盘、关停 xHCI 并切断 VBUS，同时恢复原厂 `USB连接模式`（如连接电脑 MSC 读卡）、`USB LUN设定` 与 `USB电源供给` 的正常设置与使用；
   - **未插盘保护（仅上线接管）**：即使开启了 `USB硬盘外录`，只要尚未插入外置硬盘，机身原有物理存储卡仍保持正常挂载与拍摄；仅在检测到外置硬盘真正上线后，才将目标插槽切换至 USB 硬盘。
2. **`USB硬盘接管插槽`**（`插槽1` / `插槽2`）：
   - 外录开启时可切换由外置硬盘接管的机身槽位（录像进行中锁定不可切）；
   - 原厂 **`拍摄 → 媒体 → 摄像媒体设置`**（照片/视频记录槽位）保持 100% 原厂未改动——例如将接管插槽设为 **`插槽 1`** 后，选择往「插槽 1」写入即直录外置 USB 硬盘，同时「插槽 2」仍可正常插卡使用（反之亦然），也支持直接用机身原生「格式化」与相册回放管理外置硬盘。
3. **`USB硬盘名称`**（只读展示行）：
   - 与 `USB硬盘外录` 同步白/灰显示，光标可选中但**开/关状态下均不可点击**（无弹窗）；外录关闭显示 **`-`**，开启并连盘后实时显示读取到的硬盘型号（如 `WDC WDS500G2B0C-00PXH0`），未就绪时显示 `连接中` / `已弹出` / `未连接`。
4. **`USB连接速率`**（只读展示行）：
   - 与 `USB硬盘外录` 同步白/灰显示且不可点击；外录关闭显示 **`-`**，连盘后实时显示当前握手速率（**`10 Gbps`** / **`5 Gbps`** / **`480 Mbps`**）。

---

## 使用注意事项与数据安全

- **首次使用请先备份盘内数据并优先用空白测试盘**：相机直接以块设备（`/dev/sda`）接管整盘并按相机存储卡规范挂载/格式化，**切勿直接接入存有重要未备份数据的移动硬盘**。
- **供电与线材要求**：
  - 建议使用支持 **USB 3.2 Gen 2（10 Gbps）** 的短款全功能 USB-C 数据线；
  - 机身 USB-C 口对无外部供电的便携 NVMe SSD 盒供电能力有限，高功耗盘体或长时高码率录制时请留意功耗与供电稳定；若仅协商到 `480 Mbps`，请检查线材方向或更换支持 10 Gbps 的数据线。
- **安全拔盘**：请先停止录制并关闭 `USB硬盘外录`（或正常关机等待机身完成休眠落盘）后再拔下硬盘，避免录像写入途中热拔导致文件系统损坏。
- **低功耗与开关机**：关闭 `USB硬盘外录` 后，后台守护进程处于休眠空闲态并完全关闭 xHCI/VBUS；开启外录时关机前会自动执行落盘并回退 USB 硬件至原厂暖休眠态，避免二次开机或冷启延迟。

---

## 验证范围与已知边界

- **离线验证**：
  - Stage 1A（`usb_ssd_daemon.c`）：通过 mock-root 全状态机仿真测试（CC1/CC2 建链、断线恢复、录像忙锁、安全卸载、插槽切换、暖休眠/唤醒）；
  - Stage 1B（`media_common_hook.c` / `media_detect_hook.c`）：通过 ARM64 Unicorn 离线回归，校验零动态重定位、纯 Cortex-A53 ARMv8.0 指令集、双槽对称代理与 `pg_ctl 0..10`；
  - Stage 1C（`usb_ssd_ap.c` / `usb_ssd_hooks.S` / 34 份 UXC）：通过 ARM64 Unicorn 回归，校验菜单 9 项布局、全局 USB 置灰、单口 `0x449` 拦截、`0x1c07fd0` 动态名称/速率显示、`MID 0x461` 原厂数组隔离及暖休眠虚表钩子。
- **实机验证（Sony ILCE-7M4 统一主线 `6.25`–`6.38`）**：
  - `6.25`：实机验证无外接供电 USB-C SSD 识别挂载、拍照与高码率视频连续写入（实测写入约 `9.72 GiB`，`last_errno = 0`）；
  - `6.29`：实机验证关闭外录后直连电脑 USB MSC 读卡恢复 100% 正常；
  - `6.30`：实机验证未插盘时物理卡不被热拔出（仅上线接管），以及插拔盘/开关外录/切槽留在当前菜单不退回取景界面；
  - `6.31`：实机验证开启外录下的暖休眠关机与快速开机，彻底消除二次启动/慢速冷启；
  - `6.36` / `6.38`：实机验证 `USB硬盘名称` 正确显示实时硬盘型号、`USB连接速率` 显示 `10 Gbps`、`USB电源供给` 原厂显示「开」、并与修复后的 4K FF `0x5002` / 3.5K OG 录制正常共存。
- **限制**：
  - 当前按单一外置 SCSI 块设备 `/dev/sda` 实现，不支持通过 USB Hub 同时挂载多块硬盘；
  - 仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局与对应基线 `libInfraMediaCommon.so` / `libInfraMediaDetect.so` / `appFw.so`。

---

## UASP 32 流加速、零拷贝 AIO、VPG 保活与事件驱动待机

- **UASP 32 流内核模块（`uas.ko`）与防竞态队列调优（已实机验收）**：配套 [`build_uas_kmod.py`](../../native/usb-ssd-recording/build_uas_kmod.py) 构建精准匹配 A7M4 `4.9.337-scel` 内核 54/54 符号 ABI 的 `/usr/kmod/uas.ko`，连接支持 UASP 的硬盘盒时自动启用 32 流并发队列（不支持时回退 BOT `4096 KiB` 优化）；`usb_ssd_daemon.c` 在写 sysfs 队列参数前通过可取消的 `wait_sda_queue_ready_cancelable()` 消除 Linux 4.9 `blk_register_queue()` 竞态（拔盘掉 VBUS 时立即中止挂载并清理），同步配置 `max_sectors_kb = 1024`、`nr_requests = 128`、`rq_affinity = 1` 与 `noop` 调度器，并在初次降速 `480 Mbps` 时执行 1 次链路重训练。
- **零拷贝 Linux AIO、`UPIN 0x80200` RU 分片直通与 `0x0239c0` VPG `pgMode` 保活**：`media_common_hook.c` 采用 1 MiB UASP 对齐零拷贝 Linux AIO（0 `mmap` / 0 `memcpy`，16 MiB 单次上限，`pg_mode == 0` 真实 `fsync`），暴露固定偏移 **`UPIN 0x80200`** 跨文件异步写环（滑窗并发维持 `QD = 24..28`，`USB_PIN_AIO_MIN_BYTES = 4 KiB` 使 PrFILE2 RU 非对齐分片如 `1.5 MiB + 10 MiB + 0.5 MiB` 全程保持零拷贝异步写入），并挂钩 `mcmn_drv_default_updatepginfo_write`（`0x0239c0`）在更新目录槽/写范围时保持 `dev+0x67c`（`pgMode`）不被原厂清零，与 Route B exFAT 直写共同支撑[方法 23：机内 RAW 视频录制](../23-internal-raw-video-cinemadng-sraw/README.md)。
- **三层热拔盘快退、关机停录排序与跨进程 `FUTEX` 待机节能（已实机验收）**：
  - `usb_ssd_daemon.c`、`media_detect_hook.c` 与 `media_common_hook.c` 协同在意外断盘时立即向在途 I/O 返回 `-ENODEV`；Stage 1C `usb_power_off_run_hook` 在执行 `USB_SSD_CMD_SUSPEND` 前严格先调用 `main_cp_power_suspend`（`og_cp_power_suspend`）并结合 `ap_cdng_is_recording()` 锁定菜单，确保 RAW 录制期间关机先安全落盘停录再卸载 USB；
  - `usb_ssd_daemon.c` 采用 ARMv8.0 LL/SC 跨进程顺序锁（含 100 ms 异常奇数槽恢复）与共享 `FUTEX_WAIT`/`FUTEX_WAKE`（关闭态 `1/60 Hz` 零 `fusb` I/O、等待态 `25 Hz`、就绪态 `5 Hz`、命令唤醒 `< 1 ms`），内置 `128 KiB` 日志上限并支持 `--no-log`（编译期 `-DUSB_SSD_NO_LOG`）无日志发布模式；`media_detect_hook.c` 动态切换 `1,000 ms` 空闲 / `100 ms` 活跃检测周期（详见[方法 24：待机功耗优化](../24-standby-power-optimization/README.md)）。
- **Stage 1C 统一菜单表、256 KiB `PH[28]` 扩展、DMM `0x62A` 互斥锁与电源链兼容**：[`build_usb_ssd_ap_uxc.py`](../../native/usb-ssd-recording/build_usb_ssd_ap_uxc.py)、[`stage1c_util.c`](../../native/usb-ssd-recording/stage1c_util.c)、[`usb_ssd_ap.c`](../../native/usb-ssd-recording/usb_ssd_ap.c) 与 [`usb_ssd_hooks.S`](../../native/usb-ssd-recording/usb_ssd_hooks.S) 与方法 25–37 共享同一套 Stage 1C 扩展段（`PH[28]` 扩容至 256 KiB / `0x40000`，`PH[29]` 位于 `0x09440000`，全局 `-fno-omit-frame-pointer` 与构建期 Capstone `x29`/`fp` 帧链守卫）、统一 `s1c_dmm62a_open_safe` / `s1c_dmm62a_close_safe` 互斥锁（消除 USB MSC / 拍照 / 回放并发时的 DMM `0x62A` 双分配卡死）、34 语种共享 UXC 扩展表（150 条自定义字串）及串行 Warm Suspend/Resume 电源链，同时严格保持原厂 MenuDB `0x03eb07a0`（`opt→owner_mid` 映射表）与常规视频/拍照菜单 0 字节冲突。
