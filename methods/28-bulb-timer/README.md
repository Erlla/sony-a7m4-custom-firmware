# 方法 28：机械 / 电子前帘快门 B 门定时器（`BULB定时器设置`，2–900 秒）

[English](README.en.md) · [原生源码与实现说明](../../native/bulb-timer/README.md) · [布局清单](../../native/bulb-timer/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

Sony ILCE-7M4（A7 IV）原厂隐藏了内建的 `BULB定时器设置`（`MID 0x01bc / 0x01bd / 0x01be`）菜单并将对应的 AP→CP 同步桩置空，长曝光 B 门通常需要外接快门线或持续按住快门键。本方法激活并重定位原厂 **B 门定时器** 菜单至 **`拍摄 → 拍摄模式 → BULB定时器设置`**（`Group 0x05`，紧随「多重曝光」之后，零新增 UXC 字串），配合 CP 硬件 31 kHz 定时器实现 **2–900 秒** 定时 B 门长曝光（轻按一次快门自动起拍并在到达设定秒数后自动结束，中途再按快门或取消可随时提前终止）。

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph AP["AP 侧：原生菜单重定位、互斥镜像与原子持久化 (blbt_ap.c)"]
        MENU["拍摄 -> 拍摄模式 -> BULB定时器设置 (Group 0x05[11], MID 0x01bc)
├─ BULB定时器 (MID 0x01bd, PRM 0x065e: 0=开, 1=关)
└─ 曝光时间 (MID 0x01be, PRM 0x23d7: 2..900 s, 原生 scr 0x96 3 位数输入)
零新增 UXC 字串 (复用全 34 语种原厂资源)"]
        GUARD["运行时互斥与有效状态镜像
静音模式(0x0604=0) / 电子快门(0x060a=1) / 连拍与包围(0x05e3) / 多重曝光(MID 499)
阻塞时镜像 PRM 0x065e 为关 (保留用户开关记忆)，解除阻塞自动恢复
原子持久化 /setting/BULB_TIMER.BIN (16 B 'BLBT' + FNV-1a-32)"]
        STUB["挂钩 sequence_set_bulb_timer (0x035E7AA0) & cancel (0x035E7AA8)
发送 16 B 0xE6 'BLBT' (OP_SET / OP_CANCEL) 至 CP 0x90030001
Warm Suspend 0 Hz / Warm Resume 零 eMMC I/O 自动重同步"]
        MENU --> GUARD --> STUB
    end

    subgraph CP["CP 侧：31 kHz 硬件 B 门定时器状态机 (bulb_timer_cp.c + bulb_timer_cp_hooks.S)"]
        RX["0xE6 'BLBT' OSAL IPC 接收 (队列 0x90030001)
RW 状态位于 0x00117040..0x0011705F (32 B, 冷启清零)"]
        GATE["CaptureStart (0x003F079A) / CaptureEnd (0x003F0B84) 门控
严格限定: 机械/前帘快门 + 实拍 Tv 位于 B 门区间 [0x0A00, 0x0B00)
首按松手维持快门打开；曝光中第 2 次按快门或 OP_CANCEL 立即提前终止"]
        TIMER["双曝光路径硬件定时 (31,000 ticks/s) + 精确 EXIF / LENR
Path A 分段曝光 (0x00407674) & Path B 非分段 (0x0040754A)
正常到期保留精确目标秒数 EXIF；提前终止记录实际硬件耗时
长曝光降噪 (LENR) 暗帧完全隔离；EndRawSequence 自动释放 S2 锁存"]
        RX --> GATE --> TIMER
    end

    STUB -->|"16 B 0xE6 'BLBT'"| RX
```

---

## 核心特性与互斥边界

1. **原厂菜单无缝激活（零新增文字资源）**：
   - 将原厂休眠子菜单 `BULB定时器设置`（`MID 0x01bc`）整体迁移至 **`拍摄 → 拍摄模式`**（`Group 0x05`）并开启全部 5 处 `col19` 可见位，复用相机内建全 34 语种名称、提示与原生 3 位数秒数输入界面（`scr 0x96`，范围 **`2–900 s`**）。
   - 设置原子保存于 `/setting/BULB_TIMER.BIN`（16 字节带 FNV-1a-32 校验），即使在开关关闭或被互斥阻塞时调整曝光时长亦正常保存。
2. **精确机械 / 电子前帘硬件定时与安全操作**：
   - **单次轻按启动**：在 M 档将快门拨至 **`BULB`** 后，轻按并松开快门即可自动保持曝光至设定时长（支持同时配合单张自拍定时 `2s / 5s / 10s` 防手抖）。
   - **随时提前中止**：曝光计时期间再次按下快门（或触发取消/关机）立即安全关闭快门，并按实际经过的硬件时钟记录准确 EXIF 曝光时间；正常计时结束时记录精确的目标曝光秒数，并完整兼容原厂 **长曝光降噪（LENR）** 暗帧流程。
   - **常规快门 100% 隔离**：仅当实时快门处于 `BULB` 区间且使用机械快门/电子前帘时触发，普通定时快门（`30 s..1/8000 s`）与视频/S&Q 完全不受影响。
3. **自动互斥与无损恢复**：
   - 当开启 **静音模式**、选择 **电子快门**、切换至 **连拍 / 单张及连续包围曝光**（`BLBT_DRIVE_DISALLOW_MASK = 0x0007FFDE`，仅允许单张拍摄与单张自拍定时），或开启[方法 26（多重曝光）](../26-double-exposure/README.md)时，B 门定时器自动置灰禁用并实时镜像底层 `PRM 0x065e` 为关（避免误触发倒计时界面），同时完整保留用户的开关与秒数记忆，解除阻塞后自动恢复。

---

## 使用方式

1. 确认机身处于 **静态照片模式**、快门类型为 **机械快门** 或 **电子前帘**（静音模式为关），驱动模式为 **单张拍摄**（或 **单张自拍定时**）。
2. 进入 **`MENU → 拍摄 → 拍摄模式 → BULB定时器设置`**：
   - 将 **`BULB定时器`** 设为 **`开`**；
   - 进入 **`曝光时间`** 输入目标曝光时长（`2`–`900` 秒）。
3. 将曝光模式切至 **`M`** 档，拨盘将快门速度调至 **`BULB`**。
4. 轻按快门后即可松手，相机自动计时曝光并在到达设定时间后结束；如需提前结束，曝光过程中再次按下快门即可。

---

## 源码布局与验证边界

- **原生源码目录**：[`native/bulb-timer/`](../../native/bulb-timer/README.md)（含 `blbt_proto.h`、`blbt_ap.{c,h}`、`bulb_timer_cp.c`、`bulb_timer_cp_hooks.S`、`reference-layout.json`）。
- **验证范围**：
  - CP ARMv7 Thumb-2 与 AP 2× ASLR Unicorn 回归验证通过（覆盖 Group `0x05[11]` 菜单重定位与 `TableA`/`TableB` 同步、`0xE6 "BLBT"` IPC、Path A 分段与 Path B 非分段定时、第 2 次快门提前中止、LENR 暗帧隔离、拒绝起拍回滚、`EndRawSequence` 自动清 S2 锁存、互斥有效镜像与热休眠/热唤醒同步）。
- **边界说明**：
  - 当前为离线双 ASLR 仿真验证通过，实机长曝光与倒计时表现以实机验收为准；
  - 仅支持机械快门与电子前帘快门（索尼原厂电子快门本身不支持 Bulb 长曝光）。
