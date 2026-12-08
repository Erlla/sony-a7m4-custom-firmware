# OpenGate 四核纯固件分支修改位置与实现

[功能总览与视频流流程图](README.md) · [English](README.en.md) · [原生源码](../../native/open-gate/README.md)

本页记录 ILCE-7M4（A7 IV，基于官方 6.02 衍生融合布局）**OpenGate 纯固件分支**跨 AP、MPR、CP、DmmCfg、AVCAM 与 34 语言库的具体修改点。所有地址均为对应 ELF/平面镜像的运行时 VA（AP 经 `PT_LOAD` 换算文件偏移，CP 为 `VA - 0x108000`）。

---

## 一、四核成员与职责总览

| 成员 | 分区与路径 | 修改内容 | 公开核心源码与工具 |
|---|---|---|---|
| `appFw.so` | `nflasha15:/lib/appFw.so` | MID 34 菜单扩展（17 行，新增别名 `5641/5642`）、`og_fw_sync` 跨核同步、STR 唤醒重同步、无黑屏 VDF 刷新、5.7K 回放拦截、`PRM 0x5A7` 代理互斥、无锁防误录门控、红框提示 | [`src/ap/og_fw_sync.h`](../../native/open-gate/src/ap/og_fw_sync.h) / [`src/ap/og_fw_sync.c`](../../native/open-gate/src/ap/og_fw_sync.c) 等 24 个独立源文件 + [`reference-layout.json`](../../native/open-gate/reference-layout.json) |
| `libmpr.so` | `nflasha15:/lib/libmpr.so` | `PHDR[15]`（`0x642000`）12 处 PC 相对纯分支钩子 + `0x650200` 状态字，接管 `0x4F01/0x4F02` 控制口，零改动原厂 `.rodata g_videoParamComb` | [`og_mpr_branch.S`](../../native/open-gate/og_mpr_branch.S) + [`build_og_mpr.py`](../../native/open-gate/build_og_mpr.py) |
| `cpapp-b.bin` | `nflasha8:/cpapp-b.bin` | 22 路永驻 `.rodata` 冷启动门控（`0x00BA33E0..0x00BA35F0`，含 2 路 LUT 3D-Grid SRAM 去重防 4K 60P 白线）+ CRC 校验 RX 热代码（`0x0010A000..0x0010D000`）+ RW 影子池（`0x00114200..0x00116200`，含 `CP_DRIVE_RECORD` 一次性物化缓存），零 `.data`/复位栈/`XN=1` 页改动 | [`og_cp_gates.S`](../../native/open-gate/og_cp_gates.S) / [`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c) + [`designs/`](../../native/open-gate/README.md) + [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) |
| `DmmCfg.bin` | `nflasha8:/DmmCfg.bin` | 同步 row 241 的 5.7K 输出内存池字段（`0x43F / 0x5F2`，共 10 字节改动） | [`dmmwb4688_v1.json`](../../native/open-gate/designs/dmmwb4688_v1.json) + [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) |
| `av-cam.bin` | `nflasha3:/av-cam.bin` | `0xFFFFFFC001CE8000..0xFFFFFFC001CF4000` 纯零 RX 空洞部署 100% 无状态 `(width, height)` 分发器（6 处 OpenGate 钩子 + 58 组描述符与档位；同时包含 4 处 FF 真代理钩子） | [`og_av_branch.S`](../../native/open-gate/og_av_branch.S) + [`ogfile2560_hs_s_v2.json`](../../native/open-gate/designs/ogfile2560_hs_s_v2.json) / [`ogfile57r300m1_v4.json`](../../native/open-gate/designs/ogfile57r300m1_v4.json) + [`build_og_cp_avcam.py`](../../native/open-gate/build_og_cp_avcam.py) |
| 34 个通用语言库 | `nflasha15:/share/app/string_*.uxc` | 追加 `0x0204E890..0x0204E895`（含 `XAVC S 4K 3:2 24/25P` 与 `XAVC S 5.7K 3:2 24/25P`） | [`build_og_uxc.py`](../../native/open-gate/build_og_uxc.py) |

---

## 二、AP（`appFw.so`）修改位置

- **段布局**：在新增 `PT_LOAD[26..27]` 部署 OpenGate RX（`0x093A0000`）与 RW（`0x093D0000`），零重定位。
- **MID 34 菜单扩展**：将原厂 13 行扩展为 17 行：`[0x1606 S-FF, 0x1607 HS-FF, 13 原厂项, 5641 4K 3:2 24/25P, 5642 5.7K 3:2 24/25P]`；统一选项缓存覆盖 `0..5642`。
- **PAL 25p & NTSC 24p 自动配置**：
  - NTSC 下使用 `0x530 = 4 (24p)`，CP 驱动模式 `0x08C0`；
  - PAL 下自动配置 `0x530 = 3 (25p)`、`0x53B = 14 (140M 4:2:2 10bit)`，校验 `CP_SYSFR_25P = 5`（`CP_FMT_SEND mode = 0x0503`），CP 驱动模式 `0x0880`。
- **跨核同步协议（`og_fw_sync.c`）**：
  - **AP → MPR**：经 `rp_record_api_slot`（`0x09310008`，支持 `dlsym` 回退）调用 `codex_mpr_3504_record_v1_1416(0x4F01, mode, family, seq)`；查询用 `0x4F02`。
  - **AP → CP**：经 `previous_cp_movie_format`（`0x035ED6E0`）发送 20 B `'OGCP'` `CMD 0x4000` 同步 RPC（包头严格遵循原厂 `req[0]=5, req[1]=0, req[2..3]=0x4000, req[4..7]=0x8000xxxx`，载荷 `req[8..10]=FE 4F 47`, `req[11]=op (1=SET_MODE, 2=GET_STATE)`, `req[12]=mode`, `req[13]=family`, `req[16..19]='OGCP'`）。若 CP 返回失败，立即原子回滚 MPR 至前一模式。
  - **持久化**：以原子临时文件 + `fsync` 写入 `/setting/open_gate.dat`（16 B：`magic='OGT1', schema=1, mode, ~mode`）。
- **零黑屏预览刷新与红框**：
  - 通过 `VdfInputCmdSetYuvLayout (0x200D/0x014B)` 无黑屏刷新 LCD/EVF 预览比例；
  - 链式挂钩 LCD `0x0218E5D8` 与 EVF `0x0219A1A8`（`update_rec_frame`），在 OpenGate 激活时临时置 `PRM[0x643] = 0 (ON)` 显示原厂红色录制边框，不修改 NVRAM。
- **代理录制双向互斥（`PRM 0x5A7`）**：
  - 读取权威代理参数 `native_proxy_get`（`0x028F5218 → *0x07FEC8B0`，`0 = ON, 1 = OFF, 2 = INVALID`）：代理为 `0` 时禁用 OG 菜单项并在起录门控拦录；
  - OG 激活时经 `.rela.dyn` 挂钩真实「代理录制」菜单叶 `0x059788D8`（原 `0x01C7B55C`）与「开」选项 `0x0510E588`（原 `0x01C7B604`）实现置灰。
- **100% 无锁起录门控**：
  - 挂钩 `0x024F1824`（`cmd 0x43`）、`0x024F17F8`（`cmd 0x44`）、`0x024F17CC`（`cmd 0x45`），**严禁调用 `native_prop_pending (0x024E394C)`**（原属性分发循环 `0x02531148` 已持有非递归互斥锁 `0x089BCB10`，重入会导致起录瞬间主线程自死锁）。
- **固定帧率锁定、`OG → FF` 重试与 HS 4K 裁切精准判定**：
  - 经 `.rela.dyn` 挂钩 `0x52F`（`0x5973F28 → port_hs_fps_leaf_disabled`）与 `0x530`（`0x596FEB8 → port_s4k_fps_leaf_disabled`）叶节点，并在 4 处 `0x1C9F0C4` 可见性谓词及禁用谓词中做纵深保护（`pic_pred()` 强制 `adrp+add`，杜绝静态指针表破坏 ASLR），在 NTSC/PAL 双制式下锁定 4K/5.7K OG（24p/25p）与 S/HS 4K FF（60p/50p）的「记录帧速率」菜单；
  - `movie_adapter.c` 新增无锁阶段 `AD_WAIT_FF_COMMIT`，在 `OG → FF` 遇 R358 瞬态忙（`error 2/6/-1`）时每 2 tick 自动重试，消除 `-30` 回弹；
  - 绑定 `native_hs_frame_get (0x28F3F58)`（`PRM 0x52F`），确保处于原厂 `XAVC HS 4K` 时读取自身帧率 PRM 判定强制裁切状态。
- **5.7K 回放保护**：在 `mpr::PbStart` 解析真实 MP4 `tkhd` 宽/高，对 `width > 4096` 直接拦截返回，避免硬解卡死。

---

## 三、MPR（`libmpr.so`）修改位置

全部代码位于 `PHDR[15]` 尾段 `0x642000`（100% PC 相对寻址，零重定位），状态字 `og_mpr_state`（64 B）位于 `PHDR[16]` `.bss` 尾 `0x650200`，使用 `LDAR/STLR` 保证线程安全：

| 钩子 | `libmpr.so` VA | 作用 |
|---|---|---|
| `H0` | `0x512CD0` | 链式接管 `codex_mpr_3504_record_v1_1416`：处理 `0x4F01`（`SET_MODE`）/ `0x4F02`（`GET_STATE`），其余 op 尾跳 `r326_api_gate`（`0x641338`） |
| `H1` / `H2` | `0x0D2B74` / `0x0D2E54` | `SetEncOpenParam` / `SetEncOpenParam2`：对 `VideoParamComb ∈ {0, 2, 5, 7}` 覆盖编码宽高为 `3840×2560` 或 `5760×3840` |
| `H3` | `0x0D6874` | `SetMediaProfileClipInfoParam`：写入 `3840×2560` / `5760×3840` 剪辑元信息 |
| `H4` | `0x11F4E0` | `L3-elst`：保留原 `csel` 后在 5.7K 模式下置 `w0 = 0`（M=1 0 帧 Edit List） |
| `H5` / `H6` | `0x222B90` / `0x222BDC` | `L4-mp4size`（AVC / HEVC）：写入 3:2 MP4 容器宽高（AVC 分支保护 `comb == 9` XAVC S-I All-I 不受影响） |
| `H7` | `0x224174` | `L4-stsd` 宽度校验：5.7K 模式下放行 `0x1680`（5760），同时保留原厂 `0x1E00`（7680） |
| `H8` / `H9` / `H10` | `0x225728` / `0x225B64` / `0x225BA8` | `L4-prof`（AVC / HEVC chroma 2 & 1）：将 5760 宽映射至合法 profile 档位计算 |
| `H11` | `0x225D88` | `L4-prof-pas`：5.7K 模式下放行 `0x1680` 并写入 `1:1` 像素纵横比（PAR） |

---

## 四、CP（`cpapp-b.bin`）与 `DmmCfg.bin` 修改位置

- **冷启动安全设计（关键）**：
  - **零修改 CP `.data` 与 `XN=1` 页**：紧凑 `u16` 派发表（22 项）与 22 个冷启门控入口全部放入永驻 `.rodata` 空洞 `0x00BA33E0..0x00BA35F0`（`AP=7, XN=0`），`0x00F32000..0x01046000`（`.data`）与 `0x0011C000..0x0011E000`（启动阶段重映射为 `RW, XN=1` 的 LUT 缓冲页）保持 0 字节改动。每次进入先检双就绪标志 `*(u32*)0x00117F10 == 1 && *(u32*)0x01565EF0 == 1`，未就绪直接走原厂冷回退，不触碰 `0x0010A000`。
  - **零修改 ARM 复位栈页**（`0x00108000..0x0010A000`，复位 `sp = 0x00109F20`）：热代码、传感器表与 3 路紧凑 SGC 字节差分表全部置于 `0x0010A000..0x0010D000`（`og_s4_tbl` 改为按需物化至 RW `0x00115980` 腾出 384 B），由 `r320_boot_check`（`0x110FAC`）校验 `0x0010A000` 起 `0x6000` 字节 CRC32。
  - **RW 影子池**（位于冷启动清零区 `0x00114200..0x00116200`，与 R356 RW `0x00116A30..0x00116FE0` 零重叠）：`0x00114200` / `0x00114DC0` 存放 2×3000 B L/R SGC 影子缓冲；`0x00115980` 存放 `og_s4` 物化影表；`0x00115BE0` 存放 `CP_DRIVE_RECORD` 一次性物化缓存（消除任务与 48Hz VD 中断并发覆写/撕裂并保留 `[r6+0x10C]` 动态字段）；`0x00115F00` 存放 `og_cp_state`；`0x00115F20` 存放 2 槽 LUT 3D-Grid SRAM 去重缓存；`0x00115F40` / `0x001160A0` 存放 NTSC/PAL 两份 348 B 影子 `CP_DRIVE_RECORD`。
- **隔离门控**：
  - `og_cp_base_mode()`：若 R356 FF 标志 `*(u32*)0x00116AE0 != 0` 强制返回 `OFF`；
  - `og_cp_movie_mode()`：额外要求 CP 拍摄模式 `*(u32*)(0x011CF8B8 + 0x11A4) == 3 (Movie)`，确保静态照片与 S&Q 100% 隔离。
- **22 路挂钩功能分组**（详见 [`og_cp_gates.S`](../../native/open-gate/og_cp_gates.S) 与 [`og_cp_branch.c`](../../native/open-gate/og_cp_branch.c)）：
  - `CMD 0x4000` 主/预入口（`0x3042EC` / `0x30C418`）：拦截 `'OGCP'` 哨兵包并原路回复 12 B 状态字；
  - 4 路 SGC 选择器（`880L/R`, `8C0L/R`）：按需从 ROM 复制并应用紧凑差分流生成 4K/5.7K SGC；
  - `S0`（`0xFB401C` idx 9/10 → `5`）与 `S4`（`0xC3DC4C` → RW 影区 `0x00115980`）传感器表；
  - `CP_DRIVE_RECORD` 读取（`0x89B002`/`0x89B01A`，经 `0x00115BE0` 一次性物化缓存零覆写返回）与构建（`0x348EA4`，清空缓存并在栈上 `q_copy` 替换 `s2/s5/s7/s9/s10` 指针、设垂直比字节 `[6..7] = 0x1B, 0x20`）；
  - `VDF Fit` + 3 路 AF/追焦 LCD 矩形表（`og_cp_select_lcdfill`）；
  - 尺寸类 3 扩展：`split=3`（`0x430DA2`，仅限 5.7K 且 `size_class ∈ {2, 3}` 不影响 HD 停流）、`memid=0x43F`（`0x431888`）、输出宽高 `0x0A000F00` / `0x0F001680`（`0x4456B4`）；
  - ISP 405 点 3D-Grid SRAM 上传去重（`0x3D20B0` → `og_gate_lut_pre`、`0x3D20EC` → `og_gate_lut_dedup`）：修复 4K 60P 开启带 3D 网格的自定义创意外观时下半屏 2–3 px 水平白线。

---

## 五、AVCAM（`av-cam.bin`）修改位置

在纯零 RX 空洞 `0xFFFFFFC001CE8000..0xFFFFFFC001CF4000` 部署 100% 无状态分发器（[`og_av_branch.S`](../../native/open-gate/og_av_branch.S) Hooks 1–5），零 AP→AV IPC：

| 钩子 | `av-cam.bin` 偏移 | 作用 |
|---|---|---|
| `Hook 1`（`A3-clip`） | `0x190190` | 命中 `3840×2560` 或 `5760×3840` 时返回 `w0 = 16` |
| `Hook 2a / 2b`（`A0-unit`） | `0x2137AC` / `0x213800` | 独立匹配 `w26 == 3` 下的 `3840×2560`（`og_av_a0_4k_tbl = {0x486,0x474,0x477,0x47A}`）与 `5760×3840`（`og_av_a0_57k_tbl = {0x477,0x486,0x474,0x47A}`），同时覆盖 `w23 == 0` 与实机单流 `w23 != 0` 跳过 `0x2137AC` 的路径，避免篡改 `w26` 引发死机重启 |
| `Hook 3 / 4`（`A1-desc`） | `0x21B9CC` / `0xCD5CC4` | 原厂查表未命中时扫描 58 项合成描述符（索引 `0x2B5..0x2EE`，键偏移 `+0x100000` / `+0x200000`），保留 R236 `0x2B1..0x2B4` |
| `Hook 5`（`A2-profile`） | `0x21BB64` | 匹配 `key >= 0x100000` 的 34 组 AVC 与 24 组 HEVC 编码参数配置 |

---

## 六、AI 辅助复现步骤与基线清单

本仓库不含任何索尼原厂二进制；开发者或 AI 助手可使用自己合法解包的 ILCE-7M4 官方 `6.02` 固件（或已叠加无裁切 4K 60P/50P 基线的镜像），配合 `Python 3.11+`、`pyelftools` 与 `Zig 0.14+` 按下列顺序复现：

1. **核对基线镜像与空洞**：依据 [`reference-layout.json`](../../native/open-gate/reference-layout.json) 确认本机提取的 `DmmCfg.bin`（`42976 B`）、`av-cam.bin`（RX 空洞 `0xCE8000..0xCF4000` 全零）、`cpapp-b.bin`（永驻 `.rodata` 空洞 `0x00BA33E0..0x00BA35F0` 与 RX 空洞 `0x0010A000..0x0010D000`）和 `libmpr.so`（`PHDR[15]` `0x642000` / `PHDR[16]` `0x650200`）。
2. **一键构建 `DmmCfg.bin`、`av-cam.bin`、`cpapp-b.bin`**：
   ```powershell
   python native/open-gate/build_og_cp_avcam.py `
     --input-dmm local/base/DmmCfg.bin `
     --input-av  local/base/av-cam.bin `
     --input-cp  local/base/cpapp-b.bin `
     --out-dir   output/open-gate `
     --zig       zig
   ```
   该脚本自动读取 `native/open-gate/designs/` 中的 9 份 JSON 表差分，编译 `og_cp_gates.S` / `og_cp_branch.c` / `og_av_branch.S`，更新 CP 3 处 CRC32，并强校验 CP `.data` 与复位栈零改动。
3. **一键构建 `libmpr.so`**：
   ```powershell
   python native/open-gate/build_og_mpr.py `
     --input-mpr  local/base/libmpr.so `
     --output-mpr output/open-gate/libmpr.so `
     --zig        zig
   ```
4. **扩展 34 个通用语言库 `string_*.uxc`**：
   ```powershell
   python native/open-gate/build_og_uxc.py `
     --input-dir  local/base/uxc-common `
     --output-dir output/open-gate/uxc-common
   ```
   （若输入尚未先叠加 [方法 08 自定义 LUT](../08-custom-lut/README.md) 的语言条目 `0x0204E85E..0x0204E88F`，可按需传 `--allow-any-start` 并在 AP 侧同步对应字符串 ID。）
5. **编译与链接 AP 侧 `appFw.so`**：
   - 将 [`native/open-gate/src/ap/`](../../native/open-gate/README.md) 中全部 24 个无依赖 C/H/S 源文件以 `aarch64-freestanding` 编译，按 [`reference-layout.json`](../../native/open-gate/reference-layout.json) 中列出的 `rx_segment`（`0x093A0000`）、`rw_segment`（`0x093D0000`）、`native_bindings`、8 处 `event_hooks`、2 处 `playback_guard_hooks`、3 处 `rec_start_guard_hooks`、2 处 `red_rec_frame_hooks`、2 处 `proxy_exclusion_rela_hooks` 及 `MID 34` 菜单表接入本地 `appFw.so`。
6. **打包与离线审计**：
   - 放回对应分区（`nflasha3:/av-cam.bin`、`nflasha8:/cpapp-b.bin` & `DmmCfg.bin`、`nflasha15:/lib/{appFw.so,libmpr.so}` 与 `/share/app/string_*.uxc`），结合 [自定义更新签名](../01-custom-signing/README.md) 与 [SD 更新救砖](../00-sd-recovery/README.md) 完成打包与全量帧校验后再实机测试。
