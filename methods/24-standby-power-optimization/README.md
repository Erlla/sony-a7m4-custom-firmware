# 方法 24：待机功耗优化与 RemotePresenter 待机降频（AP / CP / USB-SSD 全链路）

[English](README.en.md) · [AP 优化源码 (`ap_power_opt.c`)](../../native/open-gate/src/ap/ap_power_opt.c) · [布局清单](../../native/open-gate/reference-layout.json) · [返回新增功能](../../README.md#二新增功能)

在统一主线集成了自定义声音、自定义创意外观（LUT）、OpenGate、屏幕校色、波形图 V2、高速连拍、RAW 视频与 USB-C 外置 SSD 后，多个常驻后台线程与高频轮询循环会在空闲待机时持续唤醒 CPU 与 CP 协处理器。本方法在不削弱任何功能响应速度、不改动原厂关机/休眠时序的前提下，从 **AP 5 个后台线程 + 原厂 `RemotePresenter`（`tid=818`）+ CP 波形图 V2 门控 + USB-SSD 守护进程与媒体检测** 四个层面实现全链路事件驱动待机降功耗。

---

## 系统优化架构

```mermaid
flowchart TD
    subgraph AP["AP 侧：5 线程事件驱动 + RemotePresenter 0.5 Hz 待机降频 (ap_power_opt.c)"]
        T1["1. 移除废弃遗留线程 Uncropped video (tid=824)
0x09061ed4: bl uw_start -> mov w0,#0 (0 活跃调用者)"]
        T2["2. CSNDSysnd (tid=817) 事件唤醒
0x09049238: 停用空闲 2 Hz R_QUERY (保留冷启/STR)
0x08fb0410 + 0x08fb096c: 500 Hz -> Dekker FUTEX_WAIT_PRIVATE (100 ms / <0.1 ms 唤醒)"]
        T3["3. M4 JSON IO (tid=827) & Native DCP ctl (tid=823)
0x09032abc/0x09032acc: 稳态空闲跳过 2,400 B snapshot 重建并降至 10 Hz
0x09007a68: Native DCP 稳态空闲 100 Hz -> 10 Hz (保留 1 ms 活跃突发)"]
        T4["4. tick_worker (tid=776) 自适应步进 + 目录/SD 门控
20 ms 活跃 / 100 ms 空闲步进 (守护全部倒计时)
/tmp_wbshd 2 Hz newfstatat 门控 (0 空闲 *.req openat) + SD 换卡/30 s 门控"]
        T5["5. 原厂 RemotePresenter (tid=818) 0.5 Hz 待机降频
0x01f06418 -> port_rp_interval_hook (模型锁内返回 interval_us 至 0x01f0643c)
待机 92 ms (10.9 Hz) -> 2,000 ms (0.5 Hz), 3x 冷启 + 2x STR 预热 + 0 ms 连接唤醒"]
    end

    subgraph CP["CP 侧：波形图 V2 开关门控 (wfm2_protocol.h / wfm2_cp.c / wfm2_ap.c)"]
        WFM["0xe8 'WFMO' ver 2 实时下发波形图开关位
波形图显示=关 时跳过 48x30 OPD 计算并清零 WFM3 尾包
100% 保留原厂 128-bin 直方图、直方图水平线与 STR 自愈重同步"]
    end

    subgraph USB["USB-SSD 守护进程与媒体检测 (usb_ssd_daemon.c / media_detect_hook.c)"]
        DMN["usb_ssd_daemon: 跨进程共享 FUTEX_WAIT/FUTEX_WAKE (st->cmd_seq)
关闭态 1/60 Hz (0 fusb I/O) / 等待态 25 Hz (40 ms) / 就绪态 5 Hz / <1 ms 命令唤醒"]
        DET["InfraMediaDetectThreadRM: 动态调整 m_cycle_time
空闲 1,000 ms (1 Hz) / 活跃或切换态 100 ms (10 Hz)"]
    end
```

---

## 各层优化明细与钩子清单

### 1. AP 自定义 5 线程待机优化（`native/open-gate/src/ap/ap_power_opt.c`）

| 优化对象 | 修改位置 / 钩子 | 优化前 | 优化后 | 零延迟 / 无回归保障 |
|---|---|---|---|---|
| **废弃 `Uncropped video` 线程** | `0x09061ed4`（`2cfdff97 → 00008052`） | 常驻空转线程（已被纯分支主线取代） | 跳过 `uw_start`，零线程创建 | 保留 `n6_boot` / `n6_global_input` 与 `.rela.dyn` |
| **自定义声音 `CSNDSysnd`** | `0x09049238`（`e8050054 → 2f000014`）；`0x08fb0410`（`port_csnd_admit_wake`）；`0x08fb096c`（`port_csnd_worker_sleep`）；`0x09049108` / `0x08fb0cc4` / `0x08fb06d8`（100 ms 策略节拍对齐） | 500 Hz `usleep(2000)` + 2 Hz 空闲 `R_QUERY` CP IPC | Dekker 序 `FUTEX_WAIT_PRIVATE(100 ms)`（10 Hz 空闲，保留 100 ms 策略重扫且零额外唤醒）；取消空闲 2 Hz `R_QUERY` | 快门/对焦声 `admit()` 与 STR 唤醒 `< 0.1 ms` 立即 `FUTEX_WAKE_PRIVATE`；传输期保持 2 ms |
| **自定义 LUT `M4 JSON IO`** | `0x09032abc`（`port_m4_io_step`）；`0x09032acc`（`port_m4_sleep`） | 100 Hz 持续拷贝 2,400 B snapshot | 菜单关闭且队列/句柄全稳态时跳过 snapshot 并降至 `10 Hz`（`100 ms`） | 打开 LUT 界面、读写或恢复期间自动保持 100 Hz |
| **原生 DCP 控制 `Native DCP ctl`** | `0x09007a68`（`port_n6_worker_sleep`） | 100 Hz 空闲轮询 | 菜单关闭且 `p3`/`p4`/`n6` 全稳态时降至 `10 Hz`（`100 ms`） | 活跃 `WRITE` 突发期保持原厂 1 ms / 10 ms 节拍 |
| **主线调度 `tick_worker`** | `tick_runtime.c`、`movie_adapter.c`、`native_menu.c`、`ap_dcal_bridge.c`、`hsb_ap.c`、`cdng_ap_bridge.c` | 固定 50 Hz（20 ms）全量轮询 `*.req` 与 SD 卡 | 活跃 `20 ms` / 全模块稳态空闲 `100 ms`；`/tmp_wbshd` 2 Hz `newfstatat` 目录门控（含 3 tick 同 jiffy 追检，空闲 0 次 `*.req` openat）；SD 仅换卡/冷启/STR 及 30 s 兜底扫描 | 任一倒计时、录屏、切模式、校色 UI 打开时自动切回 20 ms |

### 2. 原厂 `RemotePresenter`（`tid=818`）`0.5 Hz` 待机降频与共享 App 在线检测

- **钩子入口**：`0x01f06418`（`9be2e497` `bl 0x0183ee84`）→ `port_rp_interval_hook` → `ap_rp_compute_interval_us()`，在索尼原厂全局模型锁（`0x02ee71e8..0x02ee6ec4`）内返回 `interval_us` 至 `x22` 后跳回 `0x01f0643c`。
- **待机与唤醒策略**：
  - 无远控/App/传输会话时，将更新周期从原厂 **`92 ms`（`10.9 Hz`）** 降至 **`2,000 ms`（`0.5 Hz`）**，仍保持 90 KB 跨进程 PTP 共享内存（`0x028ed488`）≤ 2 s 持续刷新；
  - 保留 **3 次冷启动预热**、**2 次 STR 唤醒预热**（经 `og_cp_power_ready() → ap_rp_on_power_ready()` 立即 0 ms 刷新）、**空闲→连接 0 ms 零延迟唤醒**，以及 **断开后 1 次原厂尾刷新**。
- **共享无锁 `ap_remote_app_active()`（零系统调用，复用于方法 22 高速连拍自动避让）**：
  - 严格基于 6 个经反汇编与实机 `/proc/502/mem` 待机核验的**正向活跃会话标量**（`ptp_session_num 0x0291c424 != 0`、`state_remote_app_connection 0x028ed410 != 0`、`pc_remote_connection_state 0x02909430 == 5`、`background_transfer_content_transfer_state 0x0292e8ac != 0`、`send_to_smartphone_by_transfer_only_mode_state 0x0292e99c != 0`、`usb_mfi_connection_state 0x02930f6c != 0`），并在 `ap_rp_compute_interval_us()` 中额外兼顾 PC Remote 握手与强制调试标志；
  - **绝不读取反向极性标量 `ptp_ip_connect_state`（`0x0292f5cc`，`0=已连接 / 1=未连接 / 2=初始化`）**，确保真实待机下稳定进入 0.5 Hz 且普通 Wi-Fi SSH / 蓝牙待机不误唤醒。

### 3. CP 波形图 V2 开关门控 & USB-SSD 事件驱动待机

- **CP 波形图 V2 门控**（[方法 20](../20-exposure-waveform-v2/README.md)）：`0xe8 "WFMO"` 升级至 ver 2 携带 `波形图显示` 实时开关位；关闭波形图时 CP 直接跳过 `48×30` OPD 网格计算并清零 `WFM3` 尾包，同时完整保留原厂 128-bin 亮度直方图、VSYNC arm、VDF 分频钳位、直方图水平线与 STR 唤醒自愈重同步。
- **USB-SSD 守护进程与媒体检测**（[方法 19](../19-usb-ssd-recording/README.md)）：
  - `usb_ssd_daemon.c` 以跨进程共享 `FUTEX_WAIT`/`FUTEX_WAKE`（监听 `st->cmd_seq`）替代 20/50 ms `usleep` 邮箱轮询：关闭态降至 `1/60 Hz` 且零 `fusb` I/O，等待态 `25 Hz`（`40 ms`，保持 CC1 `<250 ms` SuperSpeed 建链预算），就绪态 `5 Hz`，命令唤醒 `< 1 ms`；
  - `media_detect_hook.c` 动态切换 `InfraMediaDetectThreadRM::m_cycle_time`，稳定空闲时从 `100 ms` 降至 `1,000 ms`（`1 Hz`），插拔/切槽/活跃期即时恢复 `100 ms`。

---

## 验证范围与已知边界

- **离线仿真与静态核验**：
  - 独立反汇编与静态默认表核验确认全部模型读取函数均为无锁叶函数且严格满足空闲默认 `0`（零 `.data`、零动态重定位、零 ARMv8.1 LSE、零 FP/SIMD）；
  - 全套离线回归验证全部通过：含 Stage 1A 原生 mock-root 离线状态机测试套件（`FUTEX` 邮箱 / `noop` 队列 / VBUS 拔盘中止）与双 ASLR 基址 Unicorn 回归套件（AP 5 线程 + RemotePresenter 全分支 + 8 活跃标志 + 9 防误触守卫、CP WFM2 ver 2 门控、USB-SSD Stage 1B/1C、HSB、DCAL、Playback LUT 与 CDNG）。
- **实机验证（Sony ILCE-7M4）**：
  - 已在 ILCE-7M4 实机结合 `/proc/502/mem` 待机采样完成待机功耗优化（AP 5 线程 + CP WFM2 门控 + USB-SSD 守护/检测）、`RemotePresenter` 0.5 Hz 待机降频（修正 `0x0292f5cc` 极性后）以及 Creators' App / IEM / PC Remote 零延迟唤醒与高速连拍自动避让验证。
- **已知边界**：
  - 固定地址补丁与符号绑定仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局；
  - `RemotePresenter` 降频期间若无客户端连接，后台共享内存刷新周期为 `2.0 s`，一旦任意受支持 App / 传输 / PC Remote 连接即以 `0 ms` 延迟恢复原厂刷新率。
