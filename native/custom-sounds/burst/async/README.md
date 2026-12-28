# 硬件安全异步连拍快门声重触发 / Hardware-Safe Async Burst Shutter Sound Retrigger

## 问题根因 / Root Cause

旧版同步连拍补丁（[上层目录 R2 方案](../README.md)）在连拍时先调用原生 `dma_stop(0)`（`0xa56c57`），紧接着微秒级内调用 `dma_start(0)`（`0xa55d73 -> 0xa56bb2`）。

在 ILCE-7M4 实机硬件上，`0xa56c57` 向 `0xf48a1c30` 写入停止命令 `0xbf` 后立即返回，而音频 DMA 硬件此时仍处于命令忙态（`0xf48a1c34 & 7 != 0`）且运行标志（`0xf48a1c1c & 3`）尚未降落。紧随其后的 `0xa56bb2` 检测到 `0xf48a1c34 != 0` 直接返回错误 `2`（`0xa55d73` 返回 `0x1003`），导致每次连拍触发都先截断前一声、再退化回原生 Stop + Sysnd 属性拆建（约 `110–150 ms` 静默），在 10 fps 电子快门与机械连拍下表现为稳定的 2:1 吞音。

On ILCE-7M4 silicon, `dma_stop(0)` (`0xa56c57`) writes stop command `0xbf` to `0xf48a1c30` and returns immediately while hardware keeps `0xf48a1c34` (command busy) and `0xf48a1c1c` (running) asserted until stop settles. Calling `dma_start(0)` (`0xa55d73 -> 0xa56bb2`) microseconds later fails with `0x1003`, chopping the active sound and falling back to slow native Stop + Sysnd property teardown/setup (~110–150 ms silence, producing ~2:1 dropped shots in Hi+ electronic and mechanical bursts).

## 修复方案 / Design

1. **CP 两阶段异步租约内重触发**（[cp_shutter_burst_handoff.c](cp_shutter_burst_handoff.c) · [cp_shutter_burst_handoff.S](cp_shutter_burst_handoff.S) · [cp_shutter_burst_handoff.ld](cp_shutter_burst_handoff.ld) · [cp_shutter_burst_reservation.c](cp_shutter_burst_reservation.c)）：
   - 在原生音频驱动轮询入口 `0xa55a48` 挂入 24 字节常驻门控 `audio_poll_gate`（`0xba52e8..0xba5300`，检查 `0x1565f08 == 1`，`bad_sound` 时直接回退至原厂 `0xa55a4c`），跳转至 `sound_audio_poll_hook`（`0x01045b00..0x01046000`，复用 CP 扩展启动已映射的可执行页尾部，与 `cp_ext .text 0x010457a0..0x01045b00` 严格不重叠）。
   - 同类自定义声音连拍触发时，仅发出 `0xbf` 而不释放 Sysnd 资源租约；在 `RW_STOPPING` 阶段屏蔽原生完成轮询，等待硬件 `0xf48a1c34 == 0 && 0xf48a1c1c == 0` 后，在原租约内清零 `0x145b070..7c` 并调用 `0xa55d73(0xfc6ad8, 0xfc6af4, 0)` 从第 0 采样点重播；在 `RW_POST_START` 阶段等待 `0xf48a1c1c != 0` 后再交还原生完成轮询。
   - 针对冷启动首张尚处于属性初始化（`B(0xf57bac) == 1`）时到达的第 2 张快门，新增 `RW_DEFERRED` 延迟重触发，首声出声后自动在租约内触发第 2 张，避免首轮连拍吞掉第 2 声。
   - 显式 Stop、`preparing()`、静音/关闭、跨类抢占（对焦↔快门）及硬件超时看门狗（>40 tick）均立即清零异步状态并交还原生流程；同步重算声音页 CRC（`0xba51ec = ~crc32(0x11e000..0x120000)`）。
   - **长时间拍摄防静默保护**：`busy()` 判据采用 `p[0] > 1u`（避免 `PIN[0]==1` 对焦常驻预约误判忙态），配合 100-tick 卡死忙态看门狗与强 CAS `drain()`。
   - **连拍节奏均匀度、开机/唤醒响应与自动检视兼容**：
     - **节奏均匀度**：在 `begin_in_lease_rewind()` 中结合 Layer-1 有界 MMIO 短自旋（`RW_IMMED_SPIN_MAX = 8192`）与 Layer-2 5 ms `sound_handoff_tick()` 步进 `step_in_lease_rewind_hw(..., 0)`，消除 20 ms 音频轮询网格量化与声尾截断抖动；
     - **开机/唤醒首拍响应**：AP 侧挂钩 `0x08fb0c00`（`port_csnd_reclaim_eligible`）、`0x08fb0710`（`port_csnd_resource_tick`）、`0x08fb4e28`（`port_csnd_private_start`，将 `CP_QUERY` 超时上限收紧至 +75 tick ≈ 155 ms），并将 `0x08fb25ac` 失败回收等待缩短至 25 tick（~52 ms），同时配合延迟冷启动初始化（`csnd_ensure_cold_init`）及双路径 SD + CFexpress Type A 扫描（[ap_media_dual_paths.c](../../../open-gate/src/ap/ap_media_dual_paths.c)）；
     - **自动检视兼容**：`.resgate` 上限收紧至 `0x00ba58e4`（36 B），完整保留紧邻其后 `0x00ba58e4..0x00ba5900`（28 B）的 `aspect_prereview_resident` 常驻跳板，保证自动检视 `0x1005`/`0x1012` YC PIN 构造链路正常。
   - **硬件曝光节拍连拍快门声同步（HW-Exposure Burst Shutter Sync）与 `.bss` 隔离 / 100 ms 策略节拍**：
     - 在已激活的 `kind=17` 连拍租约收到第 2 声后，通过 5 ms Sysnd 调度周期运行 `poll_exp_sync_tick()`，直接监测 CP 硬件曝光起始时间戳 `W(0x0143ac88)`（由 `RawCallbackCamCoreStart_Exposure @ 0x00414340` 写入，`EXP_ABSORB_TICKS = 2`），稳态连拍按物理曝光节拍触发租约内重播并抑制迟到的 AP 重复请求，同时完整保留单拍、对焦提示音、`preparing()` 与非曝光预览回退。
     - 将事件环容量由 `32` 调整为 `CAP=16` 并通过链接脚本严格断言 `.bss` 结束地址 `<= 0x01564fa0`（与 `0x01564fa0` 处 `buffer_audit` 严格无重叠）；同时在 AP Stage 1C 侧恢复 CSND `100 ms` 策略轮询节拍（`0x09049108` / `0x08fb0cc4` / `0x08fb06d8`），保障高速/低速连拍与菜单静音切换同步响应。
2. **AP 450.79 ms 静音尾延长**（[ap_shutter_pad_450ms.c](ap_shutter_pad_450ms.c) · [ap_shutter_pad_450ms.ld](ap_shutter_pad_450ms.ld)）：
   - 将 `pad_shutter`（`0x9048e00`，由 `0x8fb31f4` 调用，ASLR 安全）覆盖范围从 `<= 100 ms -> 200 ms` 扩展至 `<= 400 ms -> 450.79 ms`（`349` 块 = `11168 B` = `10819` 帧 @ 24 kHz），覆盖低速（3 fps）到高速（10 fps）连拍与较长自定义快门 WAV（如 255 ms）。slot 1 对焦声及超过 400 ms 的音频保持原样透传。
   - 刷入后建议在相机菜单中重新导入一次自定义快门 WAV，使 450 ms 静音尾生效。

## 编译与集成 / Build & Integration

CP 侧已直接集成进 [native/open-gate/build_og_cp_avcam.py](../../../open-gate/build_og_cp_avcam.py)（默认随 `--input-cp` 一起编译并应用，可用 `--no-shutter-burst` 关闭）。独立编译验证命令（需 Zig 0.14.1+）：

```powershell
# CP 模块（Thumb-2 soft-float，与 build_og_cp_avcam.py 一致）
zig cc -target thumb-freestanding-eabi -mcpu=cortex_a9-neon-vfp3 -mfloat-abi=soft -Oz -g `
  -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables `
  -fno-jump-tables -ffunction-sections -fdata-sections -Wall -Wextra -Werror -nostdlib `
  -Wl,--gc-sections -Wl,--build-id=none `
  -Wl,-u,admission_gate -Wl,-u,begin_gate -Wl,-u,app_admission_gate -Wl,-u,reserve_gate -Wl,-u,audio_poll_gate `
  -Wl,-T,native/custom-sounds/burst/async/cp_shutter_burst_handoff.ld `
  native/custom-sounds/burst/async/cp_shutter_burst_handoff.c `
  native/custom-sounds/burst/async/cp_shutter_burst_handoff.S `
  native/custom-sounds/burst/async/cp_shutter_burst_reservation.c `
  -o output/cp_shutter_burst.elf

# AP 450ms 补尾模块（AArch64，写入 0x9048e00..0x9049000）
zig cc -target aarch64-freestanding-none -Oz -g -ffreestanding -fno-builtin -fno-stack-protector `
  -mno-outline-atomics -nostdlib -Wall -Wextra -Werror -Wl,--build-id=none,-e,pad_shutter `
  -Wl,-T,native/custom-sounds/burst/async/ap_shutter_pad_450ms.ld `
  native/custom-sounds/burst/async/ap_shutter_pad_450ms.c `
  -o output/ap_shutter_pad_450ms.elf
```

## 验证状态 / Verification

- **离线硬件忙态 Unicorn 仿真**：在模拟 `0xf48a1c34`/`0xf48a1c1c` 忙态延迟下，负对照（旧 R2）复现 10 fps 20 连拍 `10/20`（9 次退化 Stop）；新方案在 4 组 `(stop_busy, start_busy)` 参数下全达到 `20/20`（1 次原生准入、0 次原生 Stop），8.7 fps 机械连拍 `7/7`，3 fps 慢速连拍 `8/8`，冷启动延迟重触发 `10/10`，全部生命周期/看门狗/`bad_sound` 回退及 AP 双 ASLR 测试通过。
- **实机验证**：已在 ILCE-7M4 实机验证，普通与 20/30fps 高速电子连拍每帧发声与硬件曝光节拍严格对齐，无吞音与调度抖动。完整地址与契约见 [reference-layout.json](reference-layout.json)。
