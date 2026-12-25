# 方法 18：机内 LCD 屏幕校色（VPH P1 硬件管线与实时可视化调色工作台）

[English](README.en.md) · [VPH P1 硬件核验报告](../../native/display-color-calibration/dcal_stage0_hw_report.md) · [原生源码与工具](../../native/display-color-calibration/README.md) · [返回修改方法](../../README.md#二修改方法)

> **界面设计致谢**：机内底部暗色校色工作台的界面布局与交互思路参考了 [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin)。A7M4 的 CP 硬件钩子、AP 持久化与 `libObj.so` 原位无闪烁叠加渲染均为面向 Sony ILCE-7M4（A7 IV）独立编写的 C / 汇编 / Python 实现，未复制上游源码。

Sony ILCE-7M4（A7 IV）原厂系统仅提供取景器色温微调，不支持对背面 LCD 屏幕做白平衡、色调、饱和度、对比度或 1D Gamma 硬件校准。本方法直接挂接 BIONZ XR **CP 侧 VPH P1 后混叠显示色彩引擎**，并在设置菜单中集成一套基于实拍照片回放对比的 **60 fps 零闪烁可视化校色工作台**：

- **仅校准 LCD（`L=0`），EVF 保持 100% 原厂出厂色彩**（CP 钩子入口按逻辑屏 ID 严格隔离）；
- **零 NV 风险**：绝不写入原厂出厂校准 NV 备份区（`0x66`/`0x5F`/`0x60`），所有校色参数以 712 字节 CRC32 校验格式（`'DCL2'`）原子持久化于 `/setting/dcal.bin`，支持一键重置及 SD 卡离线档案导入/紧急恢复；
- **冷启动 / 休眠唤醒事件驱动自动重应用**：严格在 CP 就绪事件后重下发，待机/休眠期间零后台 `CMD 0x4000` 轮询，不阻塞原生指令队列；
- **支持校色仪离线工作流**：配套主机端 CLI（[`dcal_calibrate.py`](../../native/display-color-calibration/dcal_calibrate.py)）支持导入 ArgyllCMS / DisplayCAL `.cal` 1D LUT 与实测面板色度坐标拟合 sRGB D65 3×3 `MTX2` 矩阵。

---

## 系统架构与零闪烁渲染管线

```mermaid
flowchart TD
    subgraph UI["AP 菜单与 60fps 零闪烁工作台 (appFw.so + libObj.so)"]
        MENU["设置 → 取景器/显示屏 → 屏幕校色 (MID 0x42c)
0x0204E89F..0x0204E8A4 (简中 / 繁中 / 英文)
选项 1: 开始调色 · 选项 2: 恢复出厂色彩"] --> PB["切入实拍照片回放对比
叠加底部暗色工作台 (ap_dcal_ui.c)
顶栏: < 校色 | 开/关 | 预设 ▼ | 按住对比原色"]
        PB -->|"触摸 / 波轮 / 方向键实时调节"| LIBOBJ["libObj.so 原位补丁 (零体积增长)
PRE_TRAMP (0x0F3D8C) + PUSH_TRAMP (0x242790)
非阻塞 0x0F2E18 背压检查 + 官方 0x0F3BAC/0x0F3D10 握手"]
        PB -->|"无锁邮箱 + 原子保存 /setting/dcal.bin"| BRIDGE["AP 校色桥接层 (ap_dcal_bridge.c)
事件驱动: ap_dcal_on_power_on + ap_dcal_on_cp_ready
SD 卡导入 PRIVATE/DCAL/dcal.bin & dcal_reset.txt"]
    end

    subgraph CP["CP VPH P1 硬件校准管线 (CPAPP-B.BIN @ 0x02AF8000 RX)"]
        BRIDGE -->|"CMD 0x4000 'DCAL' RPC (Ops 1..16)"| RPC["dcal_cp.c / dcal_cp_hooks.S
严格隔离: 仅逻辑屏 L=0 (LCD) 生效, EVF (L=2) 原厂透传"]
        RPC --> G["1. 0x00AC25E2 RGB Gain (0xF42A7328)
与出厂 NV 增益相乘, 硬件 BGR 序打包"]
        RPC --> M["2. 0x004C06EC 3×3 MTX2 (0xF42A7300..7310)
Q9 有符号 11-bit, 硬件列主序与索尼矩阵复合"]
        RPC --> GAM["3. 0x004C06FC 49 点 3 通道 Gamma SRAM
0x7400(R)/0x7480(G)/0x7C00(B) 缩放或直通替换"]
    end

    G & M & GAM --> LCD["背面 LCD 物理面板 (Post-Blend 写入即刻生效)"]
```

---

## 机内可视化校色使用方式

1. 先拍摄一张包含灰阶、肤色或标准色卡的照片，以便与电脑/手机参考屏目视对比。
2. 进入 **`MENU → 设置 → 取景器/显示屏 → 屏幕校色`**（位于原厂「取景器色温」下方；中英文及繁体中文自动适配）：
   - 选择 **「开始调色」**：自动切入照片回放并在屏幕底部呼出校色工作台；
   - 选择 **「恢复出厂色彩」**：立即清除 `/setting/dcal.bin` 并恢复 100% 原厂 LCD 色彩。
3. **校色工作台操作**：
   - **顶栏快捷区**：`< 校色`（保存并退出）｜`开/关`（总开关）｜`预设 ▼`（快速切换内置预设）｜`按住对比原色`（长按或切换即时透传原厂色 A/B 对比）；
   - **底部参数滑块**：支持**色温、色调、饱和度、亮度、对比度、红/绿/蓝独立增益**实时微调，硬件写入即时生效、零闪烁；
   - **双模操控**：支持手指直接点击切换参数/拖动滑块，也支持方向键与机身波轮精细微调；
   - **退出与持久化**：点击 `< 校色` 或半按快门退出，参数自动原子保存至 `/setting/dcal.bin`，断电拔电池冷启动或休眠唤醒后自动重应用。

---

## SD 卡离线档案导入与主机校色仪工具

除机内目视调色外，也可使用 [`native/display-color-calibration/dcal_calibrate.py`](../../native/display-color-calibration/dcal_calibrate.py) 在电脑端生成 712 字节 CRC32 校验的 `dcal.bin`：

```powershell
# 示例 1：用 RGB 增益与 Gamma 指数生成离线档案
python native/display-color-calibration/dcal_calibrate.py build `
  --lcd-gain 1.0,0.98,0.94 --lcd-gamma-exp 1.04 --out output/dcal.bin

# 示例 2：结合校色仪实测面板 xy 色度与 DisplayCAL .cal 1D LUT 拟合 sRGB D65 3×3 MTX2
python native/display-color-calibration/dcal_calibrate.py fit-xyz `
  --disp lcd --red 0.64,0.33 --green 0.30,0.60 --blue 0.15,0.06 --white 0.3127,0.3290 `
  --cal my_lcd.cal --out output/dcal.bin

# 校验档案头、参数与 CRC32
python native/display-color-calibration/dcal_calibrate.py inspect output/dcal.bin
```

- **导入**：将生成的 `dcal.bin` 放入 SD 卡 **`PRIVATE/DCAL/dcal.bin`**，插入相机开机后 AP 会校验魔数与 CRC32、自动导入至 `/setting/dcal.bin` 并即时生效。
- **紧急恢复**：若需从 SD 卡强制清零校色，在卡上新建空文件 **`PRIVATE/DCAL/dcal_reset.txt`** 插入开机即可自动删除 `/setting/dcal.bin` 并恢复原厂色。

---

## 验证范围与已知边界

- **离线验证**：CP 三路 VPH P1 钩子（BGR 增益、列主序 `MTX2`、49 点 3 通道 Gamma、EVF `L=2` 零改动隔离）、712 字节 `'DCL2'` 编解码与 CRC32 校验、AP 事件驱动唤醒重应用（无空闲 `CMD 0x4000` 轮询）、双 ASLR `libObj.so` 原位补丁与官方 `0x0F3BAC`/`0x0F3D10` 握手、以及工作台 UI 状态机均已通过离线 Unicorn / pytest 回归验证。
- **实机验证（ILCE-7M4 主线 `6.19`）**：已实机验收设置菜单 `MID 0x42c` 入口、简中/繁中/英文显示、照片回放底部工作台触控与波轮调节、长按对比原色、饱和度/色调/色温/亮度/对比度实时硬件生效、拔电池冷启动与休眠唤醒自动重应用（无卡死），以及 EVF 原厂色隔离。
- **限制**：
  - 仅校准背面 LCD，不修改照片/视频录制文件本身，也不修改 EVF 色彩；
  - `VPH P1` 为 Post-Blend 后混叠模块，极端校色参数会同步作用于 LCD 取景画面与白色菜单文字；
  - 仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局与对应基线 `libObj.so`。

---

## SD 配置文件开关、纯整数反分解微调与伽马显示辅助复合

- **顶栏 `■ 配置文件` 开关**：工作台顶栏提供 5 项快捷区（`< 校色 | ■ 开/关 | 预设 ▼ | ■ 配置文件 | 按住对比原色`），绿灯表示与 SD 校色档案严格一致，红灯表示已关闭/已手动微调/未检测到档案，点击可一键开关或即时重扫 `PRIVATE/DCAL/dcal.bin`（配合动态 PrFILE2 盘符解析，已实机验收）。
- **纯整数逆向分解与宽范围微调**：`ap_dcal_ui.c` 支持将导入的外部校色仪档案（RGB 增益 + 3×3 `MTX2` + 49 点 Gamma）以零浮点纯整数算法反向分解至底部 8 项滑块并叠加无损增量微调，8 项参数调节范围覆盖 **`−50..+50`**（已实机验收）。
- **伽马显示辅助（Gamma Display Assist）1D LUT 复合**：索尼在 PP8（S-Log3）等模式下开启「伽马显示辅助」时，CP 会通过 `VPH_RT[L=0]+0x28`（`1..20`）切换 VPH P1 的 49 点 Gamma SRAM。`dcal_cp.c` 在检测到 `VPH_RT[0]+0x28 != 0` 时，不再直接覆盖索尼的 `stock_gam`，而是按索尼 VPH 硬件分段节点轴（`0x00AB2172`：`i=0..16` 步长 `16` 覆盖 `0..256`，`i=16..48` 步长 `32` 覆盖 `256..1280`）通过 `dcal_eval_vph_lut()` 将 `DCAL_F_GAMMA_DIRECT` / `DCAL_F_GAMMA_SCALE` 校色曲线复合在索尼伽马辅助曲线之后，同时保留伽马显示辅助影调还原与 LCD 色彩校准；`dcal_calibrate.py` 的 `.cal` / Gamma 采样亦同步对齐至该 `16/32` 硬件节点轴（CP Unicorn 离线仿真验证通过，待实机复核）。
