# OpenGate 与 3.5K 超采四核纯固件分支修改位置与实现

[OpenGate 功能总览与流程图](README.md) · [English](README.en.md) · [3.5K 超采 1080P](../15-oversampled-35k-1080p/README.md) · [原生源码](../../native/open-gate/README.md)

本页记录 ILCE-7M4（A7 IV，基于官方 6.02 衍生主线融合布局，对齐 `6.20` 精简 / `6.01` 发布布局）**OpenGate（4K / 5.7K / 3.5K OG）与 3.5K 超采 1080P（3.5K S/HS HD）纯固件分支**跨 AP、MPR、CP、DmmCfg、AVCAM、34 通用语言库与 2 图像图标库的具体修改点。所有地址均为对应 ELF/平面镜像的运行时 VA（AP 经 `PT_LOAD` 换算文件偏移，CP 为 `VA - 0x108000`）。

---

## 一、四核成员与职责总览

| 成员 | 分区与路径 | 修改内容 | 公开核心源码与工具 |
|---|---|---|---|
| `appFw.so` | `nflasha15:/lib/appFw.so` | `MID 34` 菜单扩展（21 行，新增 `5641..5646`）、独立 `MR1/2/3` 持久化、拍照模式预选视频格式、Fn/C1-C2 快捷键与我的菜单切换修复、4K FF H.264 `140M/50M` 扩展、代理互斥 + 专属弹窗（`0x0204E89B`）、图片配置文件 + 自定义创意外观防卡死（`0x0204E89A`）、全 8 项自定义格式禁用 APS-C/S35（`PRM 0x5aa`）、`lineage_recycle.c` 槽位回收、`tick_runtime.c` 50 Hz 精简运行时（摘除 7 处追踪/空转钩子，启用 `--gc-sections`）、真 `VDF SET_YUV_MUTE` 防黄闪与 `XAVC HS HD` 角标 | [`src/ap/`](../../native/open-gate/README.md) 全部独立源文件 + [`reference-layout.json`](../../native/open-gate/reference-layout.json) |
| `libmpr.so` | `nflasha15:/lib/libmpr.so` | `PHDR[15]`（`0x642000`）**22 处** PC 相对纯分支钩子（`H0..H21`：含 `H17..H20` 4K FF AVC `140M/50M` 放行与 `H21` MR `entries[16]` FIFO 回收）+ `0x650200` 状态字、`M1..M8` `comb=8` 位掩码、默认内置 `M9` 卡速限制解除（可选关闭），零改动原厂 `.rodata g_videoParamComb` | [`og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S) + [`build_og_mpr.py`](../../native/open-gate/build_og_mpr.py) |
| `cpapp-b.bin` | `nflasha8:/cpapp-b.bin` | Bank-1（`0x00BA33E0..0x00BA35F0`）、Bank-2（`0x00BA6594..0x00BA66E8`）与 **Bank-3（`0x00F31E40..0x00F32000`）** 永驻 `.rodata` 冷启动门控（共 **50 路**钩子）+ CRC 校验 RX 热代码（`0x0010A000..0x0010D000`）+ 重定位 RW 影子池（`0x001141C0`/`0x00114FC0` + `0x00117100..0x001178BC`）；涵盖统一 DDX 坏点校正（`og_cp_ddx.c`）、原生 CP `SRC2` 4K FF 代理、等比 `3824×2152` `IMYCO1` 预览、`3.5K OG`、`H=375/V=4004` 24p、`27/32` 追焦框、STP `slot[15]`、双点 ClockControl 保护与 3D-Grid 去重；零 `.data`/复位栈/`XN=1` 页改动 | [`og_cp_gates.S`](../../native/open-gate/og_cp_gates.S) / [`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c) / [`og_cp_ddx.c`](../../native/open-gate/og_cp_ddx.c) + [`designs/`](../../native/open-gate/README.md) + [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) |
| `DmmCfg.bin` | `nflasha8:/DmmCfg.bin` | 同步 row 241 的 5.7K 输出内存池字段（`0x43F / 0x5F2`）与 `dmmwb4688_v1` | [`dmmwb4688_v1.json`](../../native/open-gate/designs/dmmwb4688_v1.json) + [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) |
| `av-cam.bin` | `nflasha3:/av-cam.bin` | `0xFFFFFFC001CE8000..0xFFFFFFC001CF4000` 纯零 RX 空洞部署 100% 无状态分发器（**103 组**合成描述符、**46 HEVC / 57 AVC** 档位、4 处 FF 真代理钩子）+ 2 处 DFS 4K 编码时钟门限（`0x1633C8`/`0x171EF4`: `0xF00 → 0xD80`） | [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) + [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) |
| 34 通用语言库 + 2 图标库 | `nflasha15:/share/app/string_*.uxc` & `image_01_{23,32}_IPSX.uxc` | 追加 `0x0204E890..0x0204E89B` 全部 **12 条**菜单与提示文案（含奇数条目 `h3` 表头编码修复）；经 `/dev/ldec` RGBA4444 原地合成 `0x020024DC` 为 `XAVC HS HD` 专属回放图标 | [`build_og_uxc.py`](../../native/open-gate/build_og_uxc.py) + [`build_hs_hd_icon_uxc.py`](../../native/open-gate/build_hs_hd_icon_uxc.py) |

---

## 二、AP（`appFw.so`）修改位置

- **段布局**：在 `PT_LOAD[26..27]` 部署 RX（`0x093A0000`）与 RW（`0x093D0000`），零重定位、静态 ASLR 零指针表。
- **21 行 `MID 34` 菜单扩展**：`[0x1606 S-FF, 0x1607 HS-FF, 13 原厂项, 5641 4K OG, 5642 5.7K OG, 5643 3.5K HS OG, 5644 3.5K S OG, 5645 3.5K S HD, 5646 3.5K HS HD]`；统一选项缓存覆盖 `0..5646`。
- **独立 `MR1 / MR2 / MR3` 持久化与一步直达切换（`7.18 ~ 7.20`）**：
  - `og_fw_sync.c` 新增 28 字节 `'OMR1'` 校验表 `/setting/og_mr_slots.dat`（`.tmp → fsync → rename → 目录 fsync`），独立记录 `slot[0..3]`（`M` 与 `MR1/2/3`），首次升级自动从旧 `/setting/open_gate.dat` 迁移 `slot[0]`；
  - 挂钩 `0x35A19B4 → port_og_set_setting_save`（`CMD 0x4058`）、`0x35A19F4 → port_35k_set_setting_load`（`CMD 0x4057`）、`0x35A1A74 → port_og_mr_batch_pre`（SD 卡 MR 批量前撤回）与 `0x34818D4 → port_og_mr_cp_pre`（机内 MR1/2/3 发送 `CP_FMT_SEND` 前预同步）；
  - `cp_format_trace.c` 在首包 `CP_FMT_SEND` 前调用 `og_movie_adapter_before_cp_format()` 实现冷启/STR 唤醒/切回视频一步直达零跳动；`maybe_auto_reconcile_idle()` 设 500 ms 载体失配防抖并支持 FF 槽位待机主动拉起；
  - `3.5K HD` 手动切换使用全画幅 `ALIAS_XAVC_S_I_HD (140)` 停靠并同步对齐 `PRM 0x533`（`0x28F3FF8`/`0x1CCB4AC`），消除开机/切换缩放与 30p 瞬闪。
- **真硬件黑屏遮罩防黄闪（`7.26`）**：
  - 挂钩原厂唯一 `SET_YUV_MUTE` 调用点 `0x035990C4 → port_vdf_set_yuv_mute`（链向 `0x035BFBA8`，`VDF cmd 0x014d`）：切离 Legacy OG（`4K/5.7K OG`）时于 `og_fw_apply` 与 `CMD 0x4000` 之前无锁发送纯黑静音，过渡期拦截原厂提前 `mute=0`，待 `MR_LOAD` + `MPR 0x1030` 稳帧 `24` 拍（原厂/FF `30` 拍，硬超时 `110` 拍防常黑）后恢复实时画面。
- **无锁起录门控、代理互斥、固定帧率锁与红框**：
  - 挂钩 5 处上层起录入口（`0x271A6A8`/`0x271A734`/`0x271A81C`/`0x271A914 → port_rec_start_entry`、`0x272EB4C → port_rec_start_entry_alt`）及 3 处底层入口（`cmd 0x43/44/45`），严禁调用 `native_prop_pending (0x24E394C)`；`event_bridge.c` 仅在 `MPR_CB 0x1007 payload[2]==0` 时置 `writer_busy=1`，错误回报立即清零；
  - 代理互斥挂钩真实 `PRM 0x5A7`（`0x59788D8` / `0x510E588`），OG 模式（`1..4`）与代理严格双向互斥，`3.5K HD`（`5..6`）开放代理录制（`port_mpr_set_movie_param_1/2` 仅改写主流 `+0x178/+0x17c`，保持代理流 `+0x1a6/+0x1a8/+0x1ac` 原样）；
  - 固定帧率锁挂钩 `.rela.dyn` `0x5973F28`（`0x52F`）与 `0x596FEB8`（`0x530`）及 4 处 `0x1C9F0C4` 可见性谓词（强制 `adrp+add`），锁定 4K/5.7K OG（24/25p）与 S/HS 4K FF（60/50p），并在 `3.5K HD` 下隐藏/禁用 100/120p；
  - 全部 6 个自定义模式（`1..6`）经 `0x218E5D8`/`0x219A1A8` 启用原厂红色录制边框。
- **权威 S&Q 防护与 `7.29` USB 拔线/回放进菜单修复（`7.27 ~ 7.29`）**：
  - 绑定权威无锁参数 `native_exposure_mode (0x02909CC8)`：`og_sq_mode_active()` 仅判定 S&Q（`10..14, 16`）与 Timelapse（`24..29`），全路径置灰并拦截全部 8 项自定义格式（`5638, 5639, 5641..5646`）；
  - `og_movie_dial_active()`（`!og_sq_mode_active() && system_mode != 1 && exposure_mode ∈ {5..9, 15}`）修复 `system_mode == 4`（USB 存储器拔线 / 回放直进菜单）误置灰问题，并补齐非取景态延迟提交 `AD_DEFERRED_COMPLETE`；
  - `port_set_media_transfer_rate (0x026F992C)` 与 `port_eval_movie_media_rate (0x0264CB54)` 提供卡速解除纵深防护。
- **全 8 项新增自定义视频格式禁用 APS-C / Super 35mm 拍摄（`PRM 0x5aa`）**：
  - `movie_adapter.c` 新增 `og_apsc_forbidden()`，仅在普通视频模式且任一自定义格式（`5638/5639` FF 或 `5641..5646` OG/3.5K）活跃或切换中返回 `1`（原厂视频格式、静态照片与 S&Q/Timelapse 均返回 `0` 不受限制）；
  - 重定向 `.rela.dyn` `0x05916030`（原 `0x01C7B214`）→ `port_apsc_leaf_disabled`（禁用主菜单 / 我的菜单 / Fn 菜单叶节点）及 `0x0510E5E0 / 0x0510E5E8 / 0x0510E5F0`（原 `0x01C7B2BC / 0x01C7B284 / 0x01C7B24C`）+ `og_native_option_predicate` 索引 `0x23b..0x23d` → `port_apsc_opt_{on,auto,off}_disabled`；
  - 挂钩 `0x02598514 → port_toggle_super_35mm`（原 `0x02598470`，拦截两路自定义按键切换）与 `0x025CA0C0 → port_set_super_35mm`（原 `0x025C9F90`，拦截命令设置）；
  - 反向互斥：`og_manual_apsc_crop_active()` 接入 `5638/5639`（`og_native_menu_disabled_ff_{s4k,hs4k}` 及 `port_{,cached_}option_disabled`），手动开启 APS-C=On 时全部 8 项自定义格式统一置灰，同时保留原厂 4K 60/50p 强制裁切直切进入与 `FF ↔ FF` 互切。
- **`6.03–6.20` 关键 AP 增强与运行时精简**：
  - **退休槽位自动回收（[`lineage_recycle.c`](../../native/open-gate/src/ap/lineage_recycle.c)）**：挂钩 `0x09303F68`（`port_fj_note_set_alloc`）、`0x09302D00`（`port_fd_registered_reclaim`）与 `0x093015C8`（`port_po_factory_reclaim`），与 MPR `H21` 配合防止 FJ/MR/FD/PO 16 槽耗尽触发 `0x5002 → 0x0b20` 退化；
  - **原生 CP `SRC2` 代理控制面与 500 ms 超时**：新增 `0x35D9220`/`0x364B1B4`/`0x364B298` 代理连接/断开生命周期钩子，并将 LUT（`0x0900558C`）与纵横比（`0x09061D80`）控制通道接收超时由 `50 ms` 调至 `500 ms`；`port_cp_movie_format` 改用零栈偏移 + 尾钩 `0x35F8E44`，完整兼容 R310 164B `CMD 0x4000` 扩展；
  - **拍照模式预选、Fn/C1-C2 快捷键、4K FF 扩展码率与图标修复**：开放拍照模式下选择全部 8 项自定义视频格式；新增 `0x1BA5B94`（`port_fn_dial_commit_mid34`）与 `0x1F064BC`（`port_ui_post_transition_dispatch`）修复 Fn/C1-C2/我的菜单/回放延迟切换；补齐 4K FF H.264 `140M/50M` 录制设置映射、HDMI/Seq 断言修复（`0x3183068`/`0x3183384`/`0x3489F28`/`0x348A4E4`）与 inhibit 求解器 INT_MIN 崩溃修复（`0x24D1688`/`0x24D1D38`/`0x24D1E48`）；修复 `5638`（`XAVC S 4K 60/50P FF`）列表图标 `0x0200142A → 0x02002A74`（`0x906208C`/`0x9382DEC`）；
  - **专属弹窗与防卡死**：代理开启时点击片门全开格式经 `0x1C14F50`/`0x1922420` + `.rela.dyn`（`0x5886690`/`0x5886668`/`0x58F7CD0`/`0x58F8880`）显示 `0x0204E89B`；图片配置文件开启时操作自定义创意外观经 `0x09006460`/`0x0903E118`/`0x0904ED00` 显示 `0x0204E89A` 消除永久「处理中」卡死；
  - **`6.20` 精简运行时（[`tick_runtime.c`](../../native/open-gate/src/ap/tick_runtime.c)）**：移除 16 KB 事件环形队列与 `/tmp_wbshd` 盘写逻辑，仅保留 41 行 50 Hz 极简工作线程（仅 `dlsym` `pthread_create` + `nanosleep`），摘除 7 处热路径追踪/空转钩子并启用 `--gc-sections`（`RX -14.4%`，自定义 `.bss -80.7%`）。
- **`XAVC HS 3.5K HD` 相册回放与专属角标（`7.07 ~ 7.10`）**：
  - `0x34BFBA8 → port_convert_codec_type_str` 映射 4 条 `HEVC_1920_1080_*` 字符串；`0x360556C`/`0x3605618`/`0x360CC88` 对 1080p HEVC 返回 `5` 确保流畅回放；3 处 UI 视图调用点（`0x3612B34`/`0x3613D74`/`0x3614FB4 → og_hevc_hd_ui_fmt_54dc`）返回 `6` 命中定制 `XAVC HS HD` 图标（`0x020024DC`）。

---

## 三、MPR（`libmpr.so`）修改位置

全部代码位于 `PHDR[15]` 尾段 `0x642000`（零重定位），状态字 `og_mpr_state`（64 B）位于 `PHDR[16]` `.bss` 尾 `0x650200`：

- **22 处单指令 `B` 钩子（`H0..H21`）**：
  - `H0`（`0x512CD0`）：接管 `0x4F01/0x4F02`（支持 `mode 0..6`）；
  - `H1..H6`（`0x0D2B74`/`0x0D2E54`/`0x0D6874`/`0x11F4E0`/`0x222B90`/`0x222BDC`）：写入 4K/5.7K/`3456×2304` 宽高与 5.7K `elst=0`；
  - `H7..H11`（`0x224158`/`0x225728`/`0x225B64`/`0x225BA8`/`0x225D6C`）：放行 `3456` 与 `5760` 宽度、HEVC 4:2:2（含 `1920` 与 `3456`）及 1:1 PAR；
  - `H12`（`0x10CD68`）：相册回放白名单，无条件将 `3456` 与 `3504` 映射至 4K 帧率表 `0x10CE5C`；
  - `H13`（`0x0D22B4`）：`GetVideoResolution` 为 `comb == 8` 返回 `2 (FHD)`；
  - `H14..H16`（`0x11985C`/`0x250544`/`0x2466E8`）：`comb == 8` MPF PQL 映射（`0x2C`/`0x2E`）与 `HEVC_1920_1080_*` 合成枚举/NRT XML 字符串；
  - `H17..H20`（`0x514730`/`0x56984C`/`0x4912A0`/`0x601150`）：放行 4K FF 新增 H.264 `140M 4:2:2 10bit`、`50M 4:2:2 10bit`、`50M 4:2:0 8bit` 校验档位；
  - `H21`（`0x5110D8`）：MR `entries[16]` FIFO 退休槽位自动回收。
- **9 处原地指令补丁（`M1..M9`）**：
  - `M1..M8`（`0x0D213C` 等 8 处）：补齐 `VideoParamComb == 8`（bit 8 = `0x0100`）位掩码与 NRT HEVC High Tier，彻底消除 `XAVC HS 3.5K HD` 4:2:2 10-bit 录制看门狗重启；
  - `M9`（`0x105B5C`）：`RateCheck::GetMediaTransferRateInh` 单指令解除卡速限制（详见[方法 14](../14-bypass-media-speed-check/README.md)，可通过 `--no-bypass-media-speed-check` 关闭）。

---

## 四、CP（`cpapp-b.bin`）与 `DmmCfg.bin` 修改位置

- **严格零修改红线**：ARM 冷复位栈（`0x00108000..0x0010A000`）、CP `.data`（`0x00F32000..0x01046000`）、LUT `XN=1` 页（`0x0011C000..0x0011E000`）均为 **0 字节改动**；`og_s4`（`0x001171A0`）与 3 组 `og_lcdfill`（`0x00117480`）均动态物化至冷启动清零 RW 池，且全量 RW 池已避开 R356 N1WO 槽区。
- **重定位 RW 影子池布局（`0x001141C0`/`0x00114FC0` + `0x00117100..0x001178BC`）**：
  - `0x001141C0` / `0x00114FC0`：2×3000 B L/R SGC 影子缓冲；
  - `0x00117100` / `0x00117120` / `0x00117140`：`og_cp_state`、2 槽 3D-Grid 去重缓存、DDX 运行态控制块；
  - `0x00117180` / `0x0011718C` / `0x00117190`：3 槽一次性 `drec` 缓存 + IRQ-save 自旋锁（`mrs cpsr + cpsid i + ldrex/strex + dmb ish`）+ `pending_24p`；
  - `0x00117194` / `0x00117198` / `0x0011719C`：原生 CP `SRC2` 代理状态（`proxy_mode` / `proxy_dirty` / `proxy_frame`）；
  - `0x001171A0` / `0x00117320` / `0x00117480` / `0x00117600` / `0x00117760`：`og_s4`、`0x5002 24P` 348 B `CP_DRIVE_RECORD` 影区、3×120 B `og_lcdfill` 与 Legacy NTSC/PAL 影区。
- **永驻 `.rodata` 冷启动门控 Bank-1（`0x00BA33E0..0x00BA35F0`）+ Bank-2（`0x00BA6594..0x00BA66E8`）+ Bank-3（`0x00F31E40..0x00F32000`），共 50 路钩子**：
  - Bank-1（22 路）：`CMD 0x4000` 主/预入口、4 路 SGC、S0/S4、3 路 `drec`、`0x1E4B78` VDF fit 入口、3 路 AF/LCD 矩形表、`split`/`memid`/`outwh`、以及 `0x3D20B0`/`0x3D20EC` 3D-Grid 去重；
  - Bank-2（15 路）：`0x43029C`/`0x430A30`/`0x430B64`/`0xA1C7D0`（`0x5002` 选模，含 `og_hot_rec60_mode` 恢复 R356 `0x4303BE` `r6`）、`0x89B03A`（`og_5002_24p_b0_time` `H=375, V=4004`）、`0x4458F2`/`0x445DE6`/`0x445E72`（3.5K OG 三点无侵入 3:2 覆写）、`0xA1E49A`/`0xA1E51E`/`0x9FFCDE`（24p 跨节拍停启与原子提交）、`0x1E4DA0`（EVF/HDMI 3:2）、`0x5B08B2`（追焦框 `27/32`）、`0x449274` + `0x44E392`（双点 ClockControl 高频保护）；
  - Bank-3 & R356 协同钩子（13 路）：统一 DDX 坏点校正（`0x7D9EA6`/`0x7DDA94`/`0x7DA8B2`，[`og_cp_ddx.c`](../../native/open-gate/og_cp_ddx.c)）、原生 CP `SRC2` 代理（`0x110B8C`/`0x113AEE`/`0x44B7C0`）、等比 `3824×2152` `IMYCO1` 预览（`0x10E85C`/`0x10E87C`）、非 CMD4000 / 重复提交保活钩子（`0x11231C..0x11A78C`）、`3.5K HD` `size_class=5` 修复（`0x011D0A5C`）与 R356 HEAD CRC 重算（`0x110018`）；
  - `og_cp_ensure_stp_slot15()`：动态向 `0x0100C454` 全部 7 张 STP 子表空闲槽 `[15]` 注册 `3456×2304`（2-stripe）、`3840×2560`（2-stripe）与 `5760×3840`（4-stripe）。

---

## 五、AVCAM（`av-cam.bin`）修改位置

在纯零 RX 空洞 `0xFFFFFFC001CE8000..0xFFFFFFC001CF4000` 部署 100% 无状态分发器（[`og_av_branch.S`](../../native/open-gate/og_av_branch.S)）：

| 位置 | `av-cam.bin` 偏移 | 作用 |
|---|---|---|
| `A3-clip` | `0x190190` | 放行 `3840×2560`、`5760×3840` 与 `3456×2304`（返回 4K 类 `16`） |
| `A0-unit` | `0x2137AC` / `0x213800` | 独立匹配 `4K OG`、`5.7K OG` 与 `3.5K OG`（兼容单流 `w23 != 0` 路径） |
| `A1-desc` / `A2-profile` | `0x21B9CC` / `0xCD5CC4` / `0x21BB64` | 扫描 **103 项合成描述符**（58 Legacy OG + 45 组 `3456×2304` 全帧率 AVC/HEVC，含 60p/50p 140M/50M）与 **46 HEVC / 57 AVC** 档位 |
| `FF Proxy SRC0` | `0x1DE350` / `0x1C66A0` / `0x1C69CC` / `0x1C75FC` | 4K 60P/50P FF 720p/1080p 真代理缩放与独立 `0x487` 缓冲池 |
| DFS 4K 时钟门限 | `0x1633C8` / `0x171EF4` | `cmp w9, #0xF00 (3840)` → `#0xD80 (3456)`，确保 `3456×2304@60p/50p` 走 4K 硬件编码器频率 |

---

## 六、AI 辅助复现步骤

使用本地合法解包的 ILCE-7M4 官方 `6.02` 衍生基线文件，配合 `Python 3.11+`、`pyelftools` 与 `Zig 0.14+` 按下列顺序构建：

1. **构建 `DmmCfg.bin`、`av-cam.bin`、`cpapp-b.bin`**（自动编译链接 `og_cp_gates.S` + `og_cp_branch.c` + `og_cp_ddx.c` 并重算全部 4 处 CP CRC）：
   ```powershell
   python native/open-gate/build_og_cp_avcam.py `
     --input-dmm local/base/DmmCfg.bin `
     --input-av  local/base/av-cam.bin `
     --input-cp  local/base/cpapp-b.bin `
     --out-dir   output/open-gate `
     --zig       zig
   ```
2. **构建 `libmpr.so`**（含 22 钩子 `H0..H21` + `M1..M8` `comb=8` + 默认 `M9` 卡速解除）：
   ```powershell
   python native/open-gate/build_og_mpr.py `
     --input-mpr  local/base/libmpr.so `
     --output-mpr output/open-gate/libmpr.so `
     --zig        zig
   ```
3. **扩展 34 个通用语言库 `string_*.uxc`（`0x0204E890..0x0204E89B`）并合成 `XAVC HS HD` 图标**：
   ```powershell
   python native/open-gate/build_og_uxc.py `
     --input-dir  local/base/uxc-common `
     --output-dir output/open-gate/uxc-common

   python native/open-gate/build_hs_hd_icon_uxc.py `
     --input-dir  local/base/uxc-images `
     --output-dir output/open-gate/uxc-images
   ```
4. **编译链接 AP 侧 `appFw.so`**：使用 [`native/open-gate/src/ap/`](../../native/open-gate/README.md) 全部无依赖精简源文件（启用 `-ffunction-sections -fdata-sections -Wl,--gc-sections`，默认使用 `tick_runtime.c`），按 [`reference-layout.json`](../../native/open-gate/reference-layout.json) 中列出的 `rx_segment` / `rw_segment`、全部钩子、`.rela.dyn` 挂接与 21 行 `MID 34` 菜单表接入本地 `appFw.so`；按需叠加[方法 13 弹窗去除](../13-suppress-ntsc-pal-popup/README.md)。
5. **打包与校验**：将上述产物放回对应分区后，按 [自定义更新签名](../01-custom-signing/README.md) 完成打包与 12 项深度校验后再实机测试。
