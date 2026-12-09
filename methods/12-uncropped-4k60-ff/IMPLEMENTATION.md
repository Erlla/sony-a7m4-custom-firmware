# 无裁切全画幅 4K 60P / 50P 全链路修改位置与实现

[功能总览与视频流流程图](README.md) · [English](README.en.md) · [原生源码](../../native/uncropped-4k60-ff/README.md)

本页记录 ILCE-7M4（A7 IV，基于官方 6.02 衍生主线融合布局）**无裁切全画幅 4K 60P / 50P**（R333–R359 + 7.00 真代理 + 7.02 竞态修复）跨 5 个二进制成员与 34 个语言库的具体修改位置与关键工程问题闭环。

---

## 一、跨核成员与修改分工

| 成员 | 分区与路径 | 关键改动 | 公开核心源码与工具 |
|---|---|---|---|
| `appFw.so` | `nflasha15:/lib/appFw.so` | MID 34 菜单扩展（`0x1606` S-FF、`0x1607` HS-FF）、双编码 PRM 路由、退出相册/MR 切转盘零裁切闪变、S-FF↔HS-FF 直切、OG↔FF 双向直切、无锁 R359 竞态门控、红框提示、透传真实代理 | [`src/ap/ack.h`](../../native/uncropped-4k60-ff/src/ap/ack.h) / [`src/ap/r359_ap_ack.c`](../../native/uncropped-4k60-ff/src/ap/r359_ap_ack.c) / [`src/ap/ap_ack.S`](../../native/uncropped-4k60-ff/src/ap/ap_ack.S) + [`reference-layout.json`](../../native/uncropped-4k60-ff/reference-layout.json) |
| `libmpr.so` | `nflasha15:/lib/libmpr.so` | 4 处编码参数校验点放行全部 7 组 AVC/HEVC 60P/50P 档位（NTSC `fps=(7,5)` & PAL `fps=(5,4)`），保留 R353 `-95` 不中断 NOP | [`src/mpr/mpr_r357.S`](../../native/uncropped-4k60-ff/src/mpr/mpr_r357.S) + [`build_ff_mpr.py`](../../native/uncropped-4k60-ff/build_ff_mpr.py) |
| `libInfraAvbbc.so` | `nflasha15:/lib/libInfraAvbbc.so` | R333 私有 ACK 分发器，经懒加载 `dlsym` 绑定 `codex_mpr_3504_record_v1_1416` 传递全画幅 60P/50P 身份 | [`src/infra/ack.h`](../../native/uncropped-4k60-ff/src/infra/ack.h) / [`src/infra/infra_ack.c`](../../native/uncropped-4k60-ff/src/infra/infra_ack.c) / [`src/infra/infra_ack.S`](../../native/uncropped-4k60-ff/src/infra/infra_ack.S) |
| `cpapp-b.bin` | `nflasha8:/cpapp-b.bin` | `0x5002`（`3504×2336`）全幅 SGC 锁定、3520/3504 STP 表、双核 `SRC1` + `0xA329EE` DMM 持锁、`IMYCO1` 16 px 右边界、`DST`/`VFX` 冲突帧丢弃、`0x0B20` 停录跳帧、Active EIS `UPM` 对齐 | [`src/cp/r356_cp_delivery.c`](../../native/uncropped-4k60-ff/src/cp/r356_cp_delivery.c) / [`src/cp/r353_cp_delivery.S`](../../native/uncropped-4k60-ff/src/cp/r353_cp_delivery.S) / [`src/cp/r353_irq.c`](../../native/uncropped-4k60-ff/src/cp/r353_irq.c) / [`src/cp/r353_owner.c`](../../native/uncropped-4k60-ff/src/cp/r353_owner.c) / [`src/cp/r355_upm_patch.S`](../../native/uncropped-4k60-ff/src/cp/r355_upm_patch.S) 等 13 个文件 |
| `av-cam.bin` | `nflasha3:/av-cam.bin` | R344 LIRO RTOS CPU 锁消除帧映射抢占死锁 + **7.00 新增 4 处 `FF Proxy SRC0` 纯分支钩子**启用 720p/1080p 真代理 | [`src/av/av_identity.c`](../../native/uncropped-4k60-ff/src/av/av_identity.c) / [`src/av/av_identity.S`](../../native/uncropped-4k60-ff/src/av/av_identity.S) + [`og_av_branch.S`](../../native/open-gate/og_av_branch.S)（Hooks 6–9） |
| 34 个 `_f` 语言库 | `nflasha15:/share/app/string_*_f.uxc` | 新增 `0x021C6E00`（`XAVC S 4K 60/50P FF`）与 `0x021C6E01`（`XAVC HS 4K 60/50P FF`） | [`build_ff_menu_uxc.py`](../../native/uncropped-4k60-ff/build_ff_menu_uxc.py) |

---

## 二、CP（`cpapp-b.bin`）视频流水线核心修改

1. **消除偶发 2:1 LCD 横向拉伸（R349 / R356）**：
   - 原厂静态 `0x5002` SGC 表（`0x00C01A48`）为半宽 `1754×2336`（2:1 像素比），视频全幅 `0x5002` SGC 表（`0x001113B4`）为全宽 `3504×2336`（1:1 方形像素）。
   - 在 `r349_sgc_5002`（`0x255A74`）与 `is_5002_movie_context`（`0xA3052E/42/66`）中新增 `is_ff_movie_cp(active)`（判定 `*(u32*)0x00116AE0 != 0 && (is_movie_bank(active) || *(u32*)(0x011CF8B8 + 0x11A4) == 3)`），置于静态 `0x5002` 隔离检查之后，确保从任意模式切入 FF `0x5002` 时均锁定 `0x001113B4`（`3504×2336`），静态照片 `0x5002` 100% 隔离。
2. **双核 `SRC1` 缩放与 DMM 延迟释放锁（R339–R348）**：
   - 全幅 `3504×1971` 经双核 `SRC1` 实时缩放输出 `3840×2160`（10-bit 4:2:2）。挂钩 `0xA329EE` 实现输入+输出 DMM 缓冲持锁，并修复 `r320_pump` 在下游 Imola 未归还缓冲（`ID_HELD`）时的 12 槽位耗尽问题；配齐 `3520/3504` STP 表与 Active EIS `UPM` 参数（`0xA24E68` / `0x457C9C`，视野对齐至 `5946×3344`）。
3. **消除录制时 LCD 右边缘亮线（R350 `IMYCO1` 16 px 右边界）**：
   - 在 `r323_prepare_open_gate`（`0xA20582`）针对 `channel == 1`（`IMYCO1`）保持 `aligned_w × h = 3840×2160`（4800 B 行步长）不变，将 `disp_w`（`desc+0x44`）与 `disp_w2`（`desc+0x4C`）设为 `3824`，为 `VFY` 4× 水平多相滤波器留出 16 px 同行右边界，防止越界读入下一行 `x=0` 像素；主编码通道 `IMYCO0` 保持完整 `3840×2160` 零改动。
4. **消除停录 167 ms 旧画面回跳（R350 / R351）**：
   - 停录由 `0x5002` 切回待机 `0x0B20` 时，首帧易遇 `TDL=0x506 / DST=7 / VFX=2` 忙冲突；若不标弃，CP 会发布未写入的旧 DDR 缓冲导致画面回跳。在 `DST_Multi` / `VFX_Submit` 返回非零时置 `[img+0x11F6] = 1` 触发原厂跳过 `WaitL2` 与 `IMYCO` 发布，并在 `r351_stage0_check`（`0x43967E`）跳过紧随 `0x5002` 之后冲突的前两帧 `0x0B20`。

---

## 三、AVCAM（`av-cam.bin`）编码与真代理修改

1. **R344 原生 LIRO RTOS CPU 锁（消除 `TSKVIDENC` 死锁）**：
   - 经 `*(0xFFFFFFC001000020)` 调用索尼 LIRO 内核原语 `sns_ctx (+0x2D8)`、`sns_loc (+0x2E0)`、`loc_cpu (+0x2B8)`、`unl_cpu (+0x2C0)` 包裹 `av_identity.c` 的帧映射锁，根除低优 `TSKVIDENC` 持锁期间被高优 `IMLENCSTAT`/`VDT` 同核抢占导致的裸自旋锁死锁。
2. **7.00 真代理录制 `FF Proxy SRC0`（4 处纯分支钩子，位于 [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) Hooks 6–9）**：
   - 原厂拒绝对 `IMYCO1 = 3824×2160` 挂载 `SRC0` 缩放器（因 `3824 % 32 != 0` 且按 `3824` 算出的 720p 宽 `1274` 不满足 `SRC0 % 4 == 0`），且输出默认复用 `0x488`（13.27 MB）导致与 `RDIMG` 争池卡死。
   - 4 处精确无状态钩子闭环解决：
     - **`0x1DE350`（`og_av_ff_proxy_can_resize`）**：仅当输入为 `3824×2160`、输出为 `1280×720` 或 `1920×1080` 且 `fps <= 60` 时返回允许；
     - **`0x1C66A0`（`og_av_ff_proxy_rc_size`）**：将输入宽视为 `3840` 参与纵横比计算，产出精确 4 像素对齐的 `1280×720` / `1920×1080`；
     - **`0x1C69CC`（`og_av_ff_proxy_rc_alloc`）与 `0x1C75FC`（`og_av_ff_proxy_rc_comp`）**：当 `0x488` 输入缩放至 `<= 1920×1080` 时，将输出缓冲池改分配至原厂独立未占用的 `0x487`（3.31 MB × 8 缓冲池），零 `DmmCfg.bin` 改动、与主码流 `0x488` 零争用。

---

## 四、MPR（`libmpr.so`）与 AP（`appFw.so`）修改位置

### 1. `libmpr.so`（[`src/mpr/mpr_r357.S`](../../native/uncropped-4k60-ff/src/mpr/mpr_r357.S) + [`build_ff_mpr.py`](../../native/uncropped-4k60-ff/build_ff_mpr.py)）
扩展 4 处校验点：`mg_apply (0x514730)`、`r310_mg_observe (0x56984C)`、`info_4912 (0x4912A0)`、`info_6011 (0x601150)`，放行 NTSC `fps=(7,5)` 与 PAL `fps=(5,4)` 下全部 7 组 AVC (`VideoParamComb 0/2`) 与 HEVC (`VideoParamComb 5/7`) 档位。

### 2. `appFw.so`（[`src/ap/r359_ap_ack.c`](../../native/uncropped-4k60-ff/src/ap/r359_ap_ack.c) + [`src/ap/ap_ack.S`](../../native/uncropped-4k60-ff/src/ap/ap_ack.S)）
- **双编码菜单与 PRM 分离**：`0x1606`（`XAVC S 4K 60/50P FF`, `file=7`, 帧率 `0x530`, 码率 `0x53A`）与 `0x1607`（`XAVC HS 4K 60/50P FF`, `file=6`, 帧率 `0x52F`, 码率 `0x537`）注册于 `MID 34` 顶部并写入 4 棵菜单树。
- **零裁切闪变（R354 / R356）**：挂钩 `0x35EE7C8`（批量同步强制编码 `apsc = 0/FF`）与 `0x35A19F4`（`set_setting_load` 覆盖退出相册 `mode1=0x00` 与 MR 切转盘 `mode1=0x04`，前后抢先配对发送 `CMD 0x40A2/0x40A3 (FF)`，早于 `IMYCO0-BBYCI0` 47 ms 生效）。
- **直接互切与无锁竞态防护（R358 / R359 / 7.00 / 7.02）**：
  - `0x930A5B4` → `r358_movie_submit_private()`：在 `S-FF ↔ HS-FF` 直接互切时同步调用 `native_movie_revoke()` 清理 `rec_dirty / op.param_dirty` 后立刻提交目标编码；
  - `r359_switch_guard_active()`：100% 无锁实现（严禁调用持锁重入的 `native_prop_pending`），防止切编码期间旧帧率触发 `r326_flush` 误撤回；
  - `now()` 经 `bl dlsym@plt (0x17166A0)` 调用，根除 `appFw.so` 无 `DT_BIND_NOW` 下冷启动解引用 `.plt[0]` 的 `RTLD_LAZY` SIGSEGV；
  - `r357_snapshot_frame_get()` / `r357_snapshot_rec60_get()` 在 `op->param_dirty == 0`（`nu->before` 阶段）固定读原厂 `0x530/0x53A`，修复用过 OpenGate 后 `HS-FF → S-FF` 触发 `NR_BEFORE_MISMATCH (2)` 退回普通裁切 4K 的问题；
  - `r359_prepare_og_exit()` + `0x930A604` 置 `NOP`（`1F2003D5`），支持从 tick 线程切入的 FF 经 UI 线程原子退回至 OpenGate 或任意原厂模式，并清除持久化 `intent`。
- **帧率菜单锁定、`OG → FF` 重试、`MR1/2/3` 槽位与 S&Q / 拔线菜单修复（`7.07–7.29`）**：与统一主线（[`native/open-gate/src/ap/`](../../native/open-gate/README.md)）联合集成时：
  - 经 `.rela.dyn` 挂钩 `0x52F`（`0x5973F28`）与 `0x530`（`0x596FEB8`）叶节点及 4 处 `0x1C9F0C4` 可见性谓词，在 NTSC/PAL 双制式下将 `XAVC S/HS 4K 60/50P FF` 锁定为 60p/50p；
  - `movie_adapter.c` 的 `AD_WAIT_FF_COMMIT` 对 `OG → FF` 遇 R358 瞬态忙自动重试，避免弹回 OpenGate；
  - 视频模式 `MR1 / MR2 / MR3` 通过 `/setting/og_mr_slots.dat` 独立记录 `FF S4K / FF HS4K` 槽位，切入时经 `port_og_mr_cp_pre` + `maybe_auto_reconcile_idle` 主动拉起且不污染普通视频 `M` 的 `uc4k60.intent`；
  - `og_native_menu_disabled_ff_s4k` / `og_native_menu_disabled_ff_hs4k`（索引 `0xFFFC` / `0xFFFB`）按权威 `exposure_mode (0x02909CC8)` 在 S&Q / Timelapse 下置灰并拦截 `5638/5639`，并经 `og_movie_dial_active()` 修复视频模式下 USB 拔线或回放直进菜单（`system_mode == 4`）时的误置灰问题。
- **真代理透传与红框**：7.00 移除早期 R355/R356 全部 34 处代理屏蔽钩子，令 FF 透传真实 `PRM 0x5A7` 下发双流 `ENC_PROXY`；挂钩 LCD/EVF `update_rec_frame` 在 FF 激活时临时置 `PRM[0x643] = 0` 显示原厂红色录制边框。

---

## 五、AI 辅助复现步骤与基线边界说明

本仓库已公开全部 5 个二进制成员的顶层核心源码、语言库与 `libmpr.so` 独立构建脚本以及 [`reference-layout.json`](../../native/uncropped-4k60-ff/reference-layout.json)，不含任何索尼原厂二进制：

1. **直接面向官方 `6.02` 的零依赖构建**：
   - **34 个 `_f` 语言库**：使用 [`build_ff_menu_uxc.py`](../../native/uncropped-4k60-ff/build_ff_menu_uxc.py) 直接对官方 `6.02` 的 `share/app/string_*_f.uxc` 写入 `0x021C6E00`（`XAVC S 4K 60/50P FF`）与 `0x021C6E01`（`XAVC HS 4K 60/50P FF`），原生兼容 `flags=8` 与 `flags=15`。
   - **7.00 真代理 `FF Proxy SRC0` 钩子**：经 [`../open-gate/build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) 将 [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) 中的 Hooks 6–9 写入 `av-cam.bin` 纯零空洞 `0xCE8000..0xCF4000`。
2. **叠加在 `0x5002` 全画幅基础布局上的增量模块**（AI 辅助移植前须先核对基线前置条件）：
   - **`libmpr.so`（[`build_ff_mpr.py`](../../native/uncropped-4k60-ff/build_ff_mpr.py)）**：要求输入 `libmpr.so` 已具备 `PHDR[15]/[16]` 扩展段及 `codex_mpr_3504_record_v1_1416` 入口（`R326` 基线布局），在此基础上自动编译并打入 `mpr_r357.S` 4 处双编码校验与 2 处 `-95` NOP。
   - **`libInfraAvbbc.so`（`src/infra/`）**：挂钩 `0x1B1784`（原厂继续点 `0x201788`），通过 `GLOB_DAT` 懒加载 `dlsym("codex_mpr_3504_record_v1_1416")` 与 MPR 通信。
   - **`cpapp-b.bin`（`src/cp/`）**：`r356_cp_delivery.c`、`r353_irq.c`、`r353_owner.c`、`r353_identity.c` 与 `r355_upm_patch.S` 依赖底层 `0x5002` 全幅 SGC 表（`0x001113B4`）、`3520/3504` STP 表与双核 `SRC1` 路由布局；编译链接后须按 `reference-layout.json` 更新 3 处 CP CRC32（`0xBA5A14` / `0x11AFDC` / `0xBA5A10`）。
   - **`av-cam.bin`（`src/av/`）**：先从本地官方 `av-cam.bin` 抽取 `reference-layout.json` 列出的 3 段原厂函数指令生成 `free23_native.S`（`0x2713CC..0x2714D8`、`0x2710EC..0x2711B4`、`0x90E38..0x910BC`），再编译 `av_identity.c` / `av_identity.S` / `av_identity_base.S` 注入 `0xCD8000..0xCE8000` RX 空洞与 `0xD00000..0xD20000` BSS。
   - **`appFw.so`（`src/ap/`）**：将 `r359_ap_ack.c` 与 `ap_ack.S` 接入已完成 `MID 34` 4 棵菜单树注册（`0x1606` / `0x1607`）与 `R350–R357` AP 扩展段的 `appFw.so`，并校验 `0x930A604` 为 `NOP`（`1F2003D5`）及 `now()` 走 `dlsym@plt (0x17166A0)`。
3. **验证与打包**：每次改动后建议结合离线指令级仿真（覆盖 `dlsym@plt` 冷启动、S-FF↔HS-FF 互切、OG↔FF 互切、R344 抢占锁与 7.00 `0x487` 代理池），再通过 [自定义更新签名](../01-custom-signing/README.md) 打包并全量帧校验。
