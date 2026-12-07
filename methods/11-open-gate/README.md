# 方法 11：OpenGate（3:2 片门全开视频：4K / 5.7K，NTSC 24p & PAL 25p）

[English](README.en.md) · [详细修改位置与四核架构](IMPLEMENTATION.md) · [原生源码](../../native/open-gate/README.md) · [返回修改方法](../../README.md#二修改方法)

在 Sony ILCE-7M4（A7 IV）原厂视频「文件格式」菜单（`MID 34`）中直接新增两项 **3:2 全画幅片门全开（OpenGate）** 录制规格，完整利用传感器 3:2 垂直高度，无需依赖外部运行期内存注入脚本，可与原厂 16:9 格式及[无裁切全画幅 4K 60P/50P](../12-uncropped-4k60-ff/README.md) 共存并双向直切：

| 菜单项 | 输出分辨率（3:2） | 制式与帧率 | 编码与位深（依机内录制设置） | 机内相册回放 |
|---|---|---|---|---|
| `XAVC S 4K 3:2 24/25P` | `3840 × 2560` | NTSC `24p` / PAL `25p` | XAVC S（H.264，如 100M/140M 4:2:2 10bit） | 支持正常机内回放 |
| `XAVC S 5.7K 3:2 24/25P` | `5760 × 3840` | NTSC `24p` / PAL `25p` | XAVC S（H.264 / HEVC 兼容管线，M=1 `elst=0`） | 机内主动拦截防卡死，请在电脑端回放与剪辑 |

---

## 视频流与跨核控制流流程图

OpenGate 采用 **AP / MPR / CP / AVCAM 四核纯固件分支架构**（零 `/dev/mem` 或运行期内存补丁，原厂 ROM/RAM 表零改动）。控制面由 AP 经原生通道原子同步至 MPR 与 CP，AVCAM 保持 100% 无状态按帧尺寸自动分发；数据面完整流经传感器、CP ISP、DMM、AVCAM 硬件编码器、MPR 封包与 VDF 预览链路：

```mermaid
flowchart TD
    subgraph CTRL["控制面：四核纯固件分支同步"]
        U["用户选择 MID 34 菜单项
4K 3:2 (5641) / 5.7K 3:2 (5642)"] --> AP_MENU["AP appFw.so
代理互斥校验 (PRM 0x5A7)
无锁防误录门控 (cmd 0x43/44/45)
持久化 /setting/open_gate.dat"]
        AP_MENU -->|"同进程调用 0x4F01/0x4F02 (~20 ns)"| MPR_CTRL["libmpr.so
og_mpr_state (0x650200)
mode = OFF / 4K_32 / 57K_32"]
        AP_MENU -->|"同步 IPC CMD 0x4000 'OGCP' (<1 ms)
CP 失败时原子回滚 MPR"| CP_CTRL["CPAPP-B.BIN
og_cp_state (0x00115F00)
STR 休眠唤醒后经 GET_STATE 自动重同步"]
    end

    subgraph DATA["数据面：OpenGate 3:2 视频流完整处理路径"]
        SEN["1. CMOS 传感器全幅 3:2 读出
基于 PAL 0x0880 / NTSC 0x08C0
影子 CP_DRIVE_RECORD + S0/S2/S4/S5/S7/S9/S10 传感器表"]
        --> CP_SGC["2. CP / ISP 几何与阴影表处理
og_cp_select_sgc 从 ROM 差分物化 3000B L/R SGC 缓冲
(0x114200 / 0x114DC0，零改动 .data 与复位栈)"]
        CP_SGC --> CP_OUT["3. CP 尺寸类 3 输出与分块控制
4K OG: 3840x2560
5.7K OG: split=3 (0x430DA2) + DmmCfg row241 (0x43F/0x5F2) -> 5760x3840"]

        CP_OUT -->|"实时取景分支"| DISP_AF["4a. 预览与 AF 坐标校正
og_cp_select_lcdfill 映射 3:2 追焦框
AP 发零黑屏 VdfInputCmdSetYuvLayout (0x200D/0x014B)
录制期强制红框 PRM[0x643]=0"]
        DISP_AF --> LCD["LCD / EVF 3:2 无黑屏实时预览"]

        CP_OUT -->|"编码主通路 (DMM 4K:0x486 / 5.7K:0x43F,0x477)"| AV_DISP["4b. AVCAM (av-cam.bin) 无状态 (W, H) 分发
A3-clip 放行 3840x2560 & 5760x3840
A0-unit 静态表 (0x486 / 0x477，兼容 w23!=0)
A1-desc 58 项描述符 + A2-profile (34 AVC / 24 HEVC)"]
        AV_DISP --> IMOLA["5. Imola 硬件视频编码器
实时压缩 3840x2560 或 5760x3840 视频码流"]
        IMOLA --> MPR_MUX["6. libmpr.so 纯分支封包
SetEncOpenParam / ClipInfo 写入 3:2 宽高
MP4 stsd 与尺寸校验放行 5760 宽
5.7K 强制 elst=0 (M=1) 与 1:1 PAR"]
        MPR_MUX --> SD["7. 写入 SD 卡标准 3:2 MP4 文件"]
    end

    subgraph PB["回放安全保护"]
        SD -->|"机内回放读取 tkhd"| PB_GUARD["mpr::PbStart 宽高门控
width > 4096 时安全拦截
防止 5.7K 硬解死锁"]
    end

    CP_CTRL -.->|"门控切换 (仅 Movie 且非 FF)"| CP_SGC
    MPR_CTRL -.->|"门控切换"| MPR_MUX
```

---

## 核心特性与安全边界

1. **四核纯固件分支（无运行期注入）**：
   - `CPAPP-B.BIN` 所有冷启动门控位于永驻 `.rodata` 空洞（`0x00BA33E0..0x00BA35F0`），热代码位于 CRC 校验 RX 区（`0x0010A000..0x0010D000`），严格避开 ARM 冷复位栈（`0x00108000..0x0010A000`）与 `.data` 区（`0x00F32000..0x01046000`），实现冷启动零误写、零 bootloop。
   - 严格模式隔离：非视频模式（照片/S&Q）或无裁切 4K 60P/50P FF 激活时，CP 与 MPR 全部自动回落至原厂路径。
2. **与代理录制严格双向互斥**：
   - OpenGate 3:2 画幅不走原厂 16:9 代理管线；通过权威参数 `PRM 0x5A7`（`0 = 代理开, 1 = 代理关`）实现严格双向置灰：开启代理录制时禁用 4K/5.7K OpenGate 菜单项并兜底拦录；处于 OpenGate 模式时禁用「代理录制」菜单及开启选项。
3. **无黑屏预览刷新与 STR 休眠恢复**：
   - 切换 OpenGate 时使用 `VdfInputCmdSetYuvLayout (0x200D/0x014B)` 刷新取景比例，避免开关面板导致的黑屏闪烁。
   - 休眠唤醒（STR resume）或冷开机进入视频模式后，AP 经 `'OGCP'` `GET_STATE` 与 MPR `0x4F02` 自动对账重同步状态。
4. **5.7K 机内回放保护与中切换防误录**：
   - 机身硬件解码器不支持超过 4096 宽度的 MP4，AP/MPR 在 `mpr::PbStart` 解析真实 MP4 `tkhd` 宽高并对 `> 4096` 主动拦截，防止误播 5.7K 成片卡死机器。
   - 挂钩全部 3 处起录命令入口（`cmd 0x43/0x44/0x45`）实现 100% 无锁防误录门控，避免格式切换尚未落稳时误按 REC 导致卡死或误录 HD。

---

## 使用方式

1. 进入视频模式（Movie），确认「代理录制」为 **关**。
2. 打开 `MENU → 拍摄 → 影像质量 → 文件格式`，在列表底部选择：
   - **`XAVC S 4K 3:2 24/25P`**（`3840×2560`）
   - **`XAVC S 5.7K 3:2 24/25P`**（`5760×3840`）
3. 等待片刻待画面切换为 3:2 完整构图后即可正常录制（录制中 LCD/EVF 自动显示红色录制框）。
4. 录制完成后，4K 3:2 可直接在机内回放；5.7K 3:2 请取出存储卡在电脑端播放或导入后期软件剪辑。

---

## 验证范围与已知限制

- **已完成验证**：
  - 全四核离线指令级与跨核联合 Unicorn 仿真通过：`verify_og_mpr.py`（1,478 项）、`verify_og_av.py`（87 项配置 + `w23!=0` 直入路径）、`verify_og_cp.py`（含冷复位栈脏写保护、CP `.data` 0 字节修改校验、7 项模式隔离矩阵与 26 项影子 `CP_DRIVE_RECORD`）、`verify_unified_ap.py`（双 ASLR `0x0` / `0x7100000000` 全回归）。
  - 历史实机验证已覆盖 6.97–7.00 冷启动、NTSC 24p / PAL 25p 切换、5.7K 回放保护与 4K OG 修复前的取证闭环；7.01–7.03（修正 `PRM 0x5A7` 代理极性与最新融合版）已完成全量离线指令级与 739,727 帧打包审计，**仍需按实际部署版本完成最终实机复测**。
- **限制**：
  - 5.7K 3:2 暂不支持机内相册回放（机内会安全拦截）；
  - OpenGate 模式下不支持同时开启代理录制；
  - 仅针对已核对的 ILCE-7M4 6.02 衍生主线布局，不可直接套用于未知固件版本。
