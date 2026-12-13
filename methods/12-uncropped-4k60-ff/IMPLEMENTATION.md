# 无裁切全画幅 4K 60P / 50P 全链路修改位置与实现

[功能总览与视频流流程图](README.md) · [English](README.en.md) · [原生源码](../../native/uncropped-4k60-ff/README.md)

本页记录 ILCE-7M4（A7 IV，基于官方 6.02 衍生主线融合布局，对齐 `6.20` 精简 / `6.01` 发布布局）**无裁切全画幅 4K 60P / 50P**（R333–R359 + 7.00–6.20 扩展码率、原生 CP `SRC2` 代理、统一 `0x5002` 等比预览、慢快门修复、DDX 坏点校正与槽位回收）跨 5 个二进制成员与 34 个语言库的具体修改位置与关键工程问题闭环。

---

## 一、跨核成员与修改分工

| 成员 | 分区与路径 | 关键改动 | 公开核心源码与工具 |
|---|---|---|---|
| `appFw.so` | `nflasha15:/lib/appFw.so` | MID 34 菜单扩展（`0x1606` S-FF、`0x1607` HS-FF，修复 `5638` `XAVC S 4K` 图标）、双编码 PRM 路由与跨模式码率记忆（`r359_target_rec60`）、H.264 `140M/50M` 扩展与 HDMI/Seq/inhibit 修复、拍照模式预选与 Fn/C1-C2 切换、`lineage_recycle.c` 退休槽位回收、原生代理连接/断开钩子、红框提示与 `6.20` 精简运行时 | [`src/ap/ack.h`](../../native/uncropped-4k60-ff/src/ap/ack.h) / [`src/ap/r359_ap_ack.c`](../../native/uncropped-4k60-ff/src/ap/r359_ap_ack.c) / [`src/ap/ap_ack.S`](../../native/uncropped-4k60-ff/src/ap/ap_ack.S) + [`lineage_recycle.c`](../../native/open-gate/src/ap/lineage_recycle.c) + [`reference-layout.json`](../../native/uncropped-4k60-ff/reference-layout.json) |
| `libmpr.so` | `nflasha15:/lib/libmpr.so` | 4 处编码参数校验点（`H17..H20`）放行全部 **10 组** AVC/HEVC 60P/50P 档位（含 AVC `140M/50M`）、`H21` MR `entries[16]` FIFO 槽位回收，保留 R353 `-95` 不中断 NOP | [`src/mpr/mpr_r357.S`](../../native/uncropped-4k60-ff/src/mpr/mpr_r357.S) / [`og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S) + [`build_ff_mpr.py`](../../native/uncropped-4k60-ff/build_ff_mpr.py) |
| `libInfraAvbbc.so` | `nflasha15:/lib/libInfraAvbbc.so` | R333 私有 ACK 分发器，经懒加载 `dlsym` 绑定 `codex_mpr_3504_record_v1_1416` 传递全画幅 60P/50P 身份 | [`src/infra/ack.h`](../../native/uncropped-4k60-ff/src/infra/ack.h) / [`src/infra/infra_ack.c`](../../native/uncropped-4k60-ff/src/infra/infra_ack.c) / [`src/infra/infra_ack.S`](../../native/uncropped-4k60-ff/src/infra/infra_ack.S) |
| `cpapp-b.bin` | `nflasha8:/cpapp-b.bin` | 待机/录制统一 `0x5002`（`3504×2336`）全幅 SGC 锁定、等比 `3824×2152` `IMYCO1` 预览（消除开录拉伸/位移）、原生 CP `SRC2` 1080p/720p 代理（RW 池迁离 N1WO 消除 HEVC 代理卡死）、`og_cp_ddx.c` `0x5002` 坏点校正、3520/3504 STP 表、双核 `SRC1` + `0xA329EE` DMM 持锁、Active EIS `UPM` 对齐 | [`src/cp/r356_cp_delivery.c`](../../native/uncropped-4k60-ff/src/cp/r356_cp_delivery.c) / [`src/cp/r353_cp_delivery.S`](../../native/uncropped-4k60-ff/src/cp/r353_cp_delivery.S) / [`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c) / [`og_cp_ddx.c`](../../native/open-gate/og_cp_ddx.c) 等 |
| `av-cam.bin` | `nflasha3:/av-cam.bin` | R344 LIRO RTOS CPU 锁 + **`av_identity_r344_slowshutter.c` 慢快门（`1/30 s`）防槽位窃占与 DMM `0x2d9` 泄漏修复** + 4 处 `FF Proxy SRC0` 纯分支钩子 | [`src/av/av_identity.c`](../../native/uncropped-4k60-ff/src/av/av_identity.c) / [`src/av/av_identity_r344_slowshutter.c`](../../native/uncropped-4k60-ff/src/av/av_identity_r344_slowshutter.c) / [`src/av/av_identity.S`](../../native/uncropped-4k60-ff/src/av/av_identity.S) + [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) |
| 34 个 `_f` 语言库 | `nflasha15:/share/app/string_*_f.uxc` | 新增 `0x021C6E00`（`XAVC S 4K 60/50P FF`）与 `0x021C6E01`（`XAVC HS 4K 60/50P FF`） | [`build_ff_menu_uxc.py`](../../native/uncropped-4k60-ff/build_ff_menu_uxc.py) |

---

## 二、CP（`cpapp-b.bin`）视频流水线核心修改

1. **消除偶发 2:1 LCD 横向拉伸（R349 / R356）**：
   - 原厂静态 `0x5002` SGC 表（`0x00C01A48`）为半宽 `1754×2336`（2:1 像素比），视频全幅 `0x5002` SGC 表（`0x001113B4`）为全宽 `3504×2336`（1:1 方形像素）。
   - 在 `r349_sgc_5002`（`0x255A74`）与 `is_5002_movie_context`（`0xA3052E/42/66`）中新增 `is_ff_movie_cp(active)`（判定 `*(u32*)0x00116AE0 != 0 && (is_movie_bank(active) || *(u32*)(0x011CF8B8 + 0x11A4) == 3)`），置于静态 `0x5002` 隔离检查之后，确保从任意模式切入 FF `0x5002` 时均锁定 `0x001113B4`（`3504×2336`），静态照片 `0x5002` 100% 隔离。
2. **双核 `SRC1` 缩放与 DMM 延迟释放锁（R339–R348）**：
   - 全幅 `3504×1971` 经双核 `SRC1` 实时缩放输出 `3840×2160`（10-bit 4:2:2）。挂钩 `0xA329EE` 实现输入+输出 DMM 缓冲持锁，并修复 `r320_pump` 在下游 Imola 未归还缓冲（`ID_HELD`）时的 12 槽位耗尽问题；配齐 `3520/3504` STP 表与 Active EIS `UPM` 参数（`0xA24E68` / `0x457C9C`，视野对齐至 `5946×3344`）。
3. **消除录制时 LCD 右边缘亮线与开录画面横向拉伸/偏移（R350 + `6.10` 等比 `3824×2152` 预览）**：
   - 在 `r323_prepare_open_gate`（`0xA20582`）与 `og_hot_r350_imyco1_tail`（`0x10E87C`）中，针对 `channel == 1`（`IMYCO1`）保持 `aligned_w × h = 3840×2160` 步长不变，并将显示裁切窗由 `3824×2160` 同步调整为严格 16:9 等比的 **`3824×2152`**（配合待机与录制统一运行在 `0x5002`、修复 `4K FF` LV `LR` `0x004302A3`），既保留 16 px 右边界防止 VFY 亮线，又彻底消除按下录制键瞬间的画面轻微横向拉伸与视角位移；主编码通道 `IMYCO0` 保持完整 `3840×2160` 零改动。
4. **原生 CP `SRC2` 真代理、RW 池避开 N1WO、`0x5002` DDX 坏点校正与退休槽位防退化（`6.05–6.19`）**：
   - 经 `0x110B8C` / `0x113AEE` / `0x44B7C0` 在 CP 侧启用原生 `SRC2` 1080p/720p 代理硬件缩放，并将 OpenGate/CP RW 影子池整体迁至 `0x00117100..0x001178BC`（彻底避开 R356 N1WO 槽区），消除 HEVC 代理开启卡死问题；
   - 新增 [`og_cp_ddx.c`](../../native/open-gate/og_cp_ddx.c)（Bank-3 门控 `0x7D9EA6`/`0x7DDA94`/`0x7DA8B2`）将本机 `idx0` 坏点表按 2×2 Bayer 保相映射至 `0x5002` 视频流；
   - 补齐非 CMD4000 / 重复提交保活钩子（`0x11231C..0x11A78C`）及 R356 HEAD CRC（`0x110018`），配合 AP [`lineage_recycle.c`](../../native/open-gate/src/ap/lineage_recycle.c) 与 MPR `H21` 自动回收退休槽位，根除连续 16 次模式/录停后由 `0x5002` 退化回 `0x0B20` 的问题。

---

## 三、AVCAM（`av-cam.bin`）编码与真代理修改

1. **R344 原生 LIRO RTOS CPU 锁与慢快门泄漏修复（[`av_identity_r344_slowshutter.c`](../../native/uncropped-4k60-ff/src/av/av_identity_r344_slowshutter.c)）**：
   - 经 `*(0xFFFFFFC001000020)` 调用索尼 LIRO 内核原语 `sns_ctx (+0x2D8)`、`sns_loc (+0x2E0)`、`loc_cpu (+0x2B8)`、`unl_cpu (+0x2C0)` 包裹帧映射锁，根除低优 `TSKVIDENC` 持锁期间被高优 `IMLENCSTAT`/`VDT` 同核抢占导致的死锁；
   - 新增 `av_identity_r344_slowshutter.c` 精准修复 `SS = 1/30 s` 等慢快门 60P 重复帧场景下的身份表槽位窃占与 DMM `0x2d9` 缓冲泄漏。
2. **7.00 真代理录制 `FF Proxy SRC0`（4 处纯分支钩子，位于 [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) Hooks 6–9）**：
   - 原厂拒绝对 `IMYCO1 = 3824×2160` 挂载 `SRC0` 缩放器（因 `3824 % 32 != 0` 且按 `3824` 算出的 720p 宽 `1274` 不满足 `SRC0 % 4 == 0`），且输出默认复用 `0x488`（13.27 MB）导致与 `RDIMG` 争池卡死。
   - 4 处精确无状态钩子闭环解决：
     - **`0x1DE350`（`og_av_ff_proxy_can_resize`）**：仅当输入为 `3824×2160`、输出为 `1280×720` 或 `1920×1080` 且 `fps <= 60` 时返回允许；
     - **`0x1C66A0`（`og_av_ff_proxy_rc_size`）**：将输入宽视为 `3840` 参与纵横比计算，产出精确 4 像素对齐的 `1280×720` / `1920×1080`；
     - **`0x1C69CC`（`og_av_ff_proxy_rc_alloc`）与 `0x1C75FC`（`og_av_ff_proxy_rc_comp`）**：当 `0x488` 输入缩放至 `<= 1920×1080` 时，将输出缓冲池改分配至原厂独立未占用的 `0x487`（3.31 MB × 8 缓冲池），零 `DmmCfg.bin` 改动、与主码流 `0x488` 零争用。

---

## 四、MPR（`libmpr.so`）与 AP（`appFw.so`）修改位置

### 1. `libmpr.so`（[`src/mpr/mpr_r357.S`](../../native/uncropped-4k60-ff/src/mpr/mpr_r357.S) / [`og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S)）
扩展 4 处校验点：`mg_apply (0x514730)`、`r310_mg_observe (0x56984C)`、`info_4912 (0x4912A0)`、`info_6011 (0x601150)`，放行 NTSC `fps=(7,5)` 与 PAL `fps=(5,4)` 下全部 **10 组** AVC（`VideoParamComb 0/2`，含新增 `140M 4:2:2 10bit`、`50M 4:2:2 10bit`、`50M 4:2:0 8bit`）与 HEVC（`VideoParamComb 5/7`）档位，并在统一主线叠加 `H21`（`0x5110D8`）实现 MR `entries[16]` FIFO 退休槽位回收。

### 2. `appFw.so`（[`src/ap/r359_ap_ack.c`](../../native/uncropped-4k60-ff/src/ap/r359_ap_ack.c) + [`src/ap/ap_ack.S`](../../native/uncropped-4k60-ff/src/ap/ap_ack.S)）
- **双编码菜单与 PRM 分离**：`0x1606`（`XAVC S 4K 60/50P FF`, `file=7`, 帧率 `0x530`, 码率 `0x53A`）与 `0x1607`（`XAVC HS 4K 60/50P FF`, `file=6`, 帧率 `0x52F`, 码率 `0x537`）注册于 `MID 34` 顶部并写入 4 棵菜单树。
- **零裁切闪变（R354 / R356）**：挂钩 `0x35EE7C8`（批量同步强制编码 `apsc = 0/FF`）与 `0x35A19F4`（`set_setting_load` 覆盖退出相册 `mode1=0x00` 与 MR 切转盘 `mode1=0x04`，前后抢先配对发送 `CMD 0x40A2/0x40A3 (FF)`，早于 `IMYCO0-BBYCI0` 47 ms 生效）。
- **直接互切与无锁竞态防护（R358 / R359 / 7.00 / 7.02）**：
  - `0x930A5B4` → `r358_movie_submit_private()`：在 `S-FF ↔ HS-FF` 直接互切时同步调用 `native_movie_revoke()` 清理 `rec_dirty / op.param_dirty` 后立刻提交目标编码；
  - `r359_switch_guard_active()`：100% 无锁实现（严禁调用持锁重入的 `native_prop_pending`），防止切编码期间旧帧率触发 `r326_flush` 误撤回；
  - `now()` 经 `bl dlsym@plt (0x17166A0)` 调用，根除 `appFw.so` 无 `DT_BIND_NOW` 下冷启动解引用 `.plt[0]` 的 `RTLD_LAZY` SIGSEGV；
  - `r357_snapshot_frame_get()` / `r357_snapshot_rec60_get()` 在 `op->param_dirty == 0`（`nu->before` 阶段）固定读原厂 `0x530/0x53A`，修复用过 OpenGate 后 `HS-FF → S-FF` 触发 `NR_BEFORE_MISMATCH (2)` 退回普通裁切 4K 的问题；
  - `r359_prepare_og_exit()` + `0x930A604` 置 `NOP`（`1F2003D5`），支持从 tick 线程切入的 FF 经 UI 线程原子退回至 OpenGate 或任意原厂模式，并清除持久化 `intent`。
- **扩展码率、Fn/C1-C2 快捷键、拍照模式预选与图标修复（`6.03–6.20`）**：与统一主线（[`native/open-gate/src/ap/`](../../native/open-gate/README.md)）联合集成时：
  - 新增 `r359_target_rec60` 跨模式码率记忆、4K FF H.264 `140M/50M` 录制设置映射、HDMI/Seq 断言修复（`0x3183068`/`0x3183384`/`0x3489F28`/`0x348A4E4`）与 inhibit 求解器 INT_MIN 崩溃修复（`0x24D1688`/`0x24D1D38`/`0x24D1E48`）；
  - 修复 Fn / C1-C2 自定义快捷键（`0x1BA5B94` / `0x1F064BC`）与我的菜单切换、`5638` 列表图标 `0x0200142A → 0x02002A74`（显示正确 `XAVC S 4K`），并开放拍照模式下预选全部 8 项自定义视频格式；
  - 经 `.rela.dyn` 挂钩 `0x52F`（`0x5973F28`）与 `0x530`（`0x596FEB8`）锁定 60p/50p；`MR1 / MR2 / MR3` 独立记录 `FF S4K / FF HS4K` 槽位；`0x35D9220`/`0x364B1B4`/`0x364B298` 同步原生 CP `SRC2` 代理生命周期并配合 `lineage_recycle.c` 回收退休槽位。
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
