# 方法 13：去除常用提示弹窗（开机 NTSC/PAL 与 H.265 10bit 提示）

[English](README.en.md) · [独立补丁工具](../../native/suppress-ntsc-pal-popup/README.md) · [布局与地址清单](../../native/suppress-ntsc-pal-popup/reference-layout.json) · [返回修改方法](../../README.md#二修改方法)

本方法在 `appFw.so` 中通过原地指令修补（不新增 ELF 段、不改 `.rela.dyn`）移除两类日常拍摄中频繁打断操作的确认弹窗，并支持独立按需启用：

1. **开机「运行于 NTSC / 运行于 PAL」提示弹窗**（2 处，共 8 字节）：跨区切换 NTSC ↔ PAL 制式后，开机直接进入取景，不再阻断等待按键确认。
2. **选择 H.265（`XAVC HS 4:2:2 10bit`）时的播放环境提示弹窗**（**31 处，共 124 字节**）：彻底屏蔽「播放以 XAVC HS 4:2:2 10bit 录制的动态影像需要相应的环境。」（`caution_id = 0x45c`，UXC `0x0200A480`）在主菜单、录制设置（含 200M/100M 等全部选项行）、Fn、S&Q 与延时拍摄中的弹出提示。

---

## 一、开机 NTSC/PAL 提示弹窗（2 处，`--mode ntsc-pal`）

定位语言库 `string_*_horizontal.uxc` 中的 `0x0200A1B7`（`Running on NTSC.`，caution `0x379`）与 `0x0200A1B6`（`Running on PAL.`，caution `0x381`），追踪至 `rep_boot_controller::init`（`cons/rep_boot_controller.cpp`）的全部两处弹窗入口：

| 位置 | `appFw.so` 运行时 VA | 原厂指令（AArch64 小端） | 补丁后指令（AArch64 小端） | 说明 |
|---|---|---|---|---|
| 弹窗入口 1 | `0x02108AD0` | `15 02 00 34`（`cbz w21, #0x2108b10`） | `10 00 00 14`（`b #0x2108b10`） | 无条件跳过第一处 NTSC/PAL 提示块，保留锁释放与后续初始化 |
| 弹窗入口 2 | `0x02108FDC` | `f5 01 00 34`（`cbz w21, #0x2109018`） | `0f 00 00 14`（`b #0x2109018`） | 无条件跳过第二处 NTSC/PAL 提示块，保留锁释放与后续初始化 |

---

## 二、H.265（`XAVC HS 4:2:2 10bit`）弹窗（31 处，`--mode hs10bit`）

定位 `screen_caution_data_tbl` 表项（VA `0x59B71C8`，`caution_id = 0x45c`），精准修补全部 **31 处** UI 触发点（2 处直接分支 + 11 处 getter + 18 处录制设置 `.rodata` 选项行字段）：

### 1. 2 处直接弹框分支
| `appFw.so` VA | 原厂指令 | 补丁后指令 | 说明 |
|---|---|---|---|
| `0x01B491D4` | `e1 02 00 37`（`tbnz w1, #0, #0x1b49230`） | `17 00 00 14`（`b #0x1b49230`） | 跳过录制设置选中时的 `0x45c` 弹窗入队 |
| `0x01B4C160` | `41 04 00 54`（`b.ne #0x1b4c1e8`） | `22 00 00 14`（`b #0x1b4c1e8`） | 跳过文件格式 `0xe8` 选中时的 `0x45c` 弹窗入队 |

### 2. 11 处菜单 / Fn / S&Q / 延时 caution getter（`#0x45c → #0x4cf` `CAUTION_ID_NO_CAUTION_DISPLAY`）
| `appFw.so` VA | 原厂指令 | 补丁后指令 | 寄存器 |
|---|---|---|---|
| `0x01CDD8D0` | `81 8b 80 52` | `e1 99 80 52` | `mov w1, #0x4cf` |
| `0x01CDDA5C` | `94 8b 80 52` | `f4 99 80 52` | `mov w20, #0x4cf` |
| `0x01CDDB08` | `94 8b 80 52` | `f4 99 80 52` | `mov w20, #0x4cf` |
| `0x01CDDB44` | `80 8b 80 52` | `e0 99 80 52` | `mov w0, #0x4cf` |
| `0x01CDDB90` | `80 8b 80 52` | `e0 99 80 52` | `mov w0, #0x4cf` |
| `0x01CDDBF0` | `80 8b 80 52` | `e0 99 80 52` | `mov w0, #0x4cf` |
| `0x01CDDC40` | `80 8b 80 52` | `e0 99 80 52` | `mov w0, #0x4cf` |
| `0x01CDDC7C` | `81 8b 80 52` | `e1 99 80 52` | `mov w1, #0x4cf` |
| `0x01CDDCEC` | `80 8b 80 52` | `e0 99 80 52` | `mov w0, #0x4cf` |
| `0x01CDDD3C` | `80 8b 80 52` | `e0 99 80 52` | `mov w0, #0x4cf` |
| `0x01CDDD78` | `81 8b 80 52` | `e1 99 80 52` | `mov w1, #0x4cf` |

### 3. 18 处录制设置 `.rodata` 选项行静态 `caution_id` 字段（`5c 04 00 00 → cf 04 00 00`）
覆盖 `0x04066588`、`0x04066688`、`0x04066888`、`0x04066988`、`0x0406AD08`、`0x0406AE08`、`0x0406E788`、`0x0406E888`、`0x0406EA88`、`0x0406EB88`、`0x04071788`、`0x04071A08`、`0x04071B08`、`0x04074E88`、`0x04077488`、`0x04077588`、`0x04079E08`、`0x04079F08`，彻底移除从录制设置菜单点击 `200M/100M 4:2:2 10bit` 等选项时触发的静态 `0x45c` 弹窗（完整地址清单见 [reference-layout.json](../../native/suppress-ntsc-pal-popup/reference-layout.json)）。

- **无侵入与兼容性**：仅原地修改上述指令与 `.rodata` 表项，不改动其他警告提示，与自定义 LUT、自定义声音、纵横比、OpenGate、无裁切 4K 60P/50P、3.5K 超采 1080P 等全部方法 100% 正交兼容。

---

## 一键应用补丁（零外部依赖）

工具通过解析 `appFw.so` 的 ELF `PT_LOAD` 段表自动将 VA 换算为文件偏移，并严格校验原厂字节：

```powershell
# 同时应用两类弹窗移除（默认 --mode all）
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input  local/base/appFw.so `
  --output output/appFw.no-popups.so

# 若仅需其中一类，可指定 --mode ntsc-pal 或 --mode hs10bit
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --mode   hs10bit `
  --input  local/base/appFw.so `
  --output output/appFw.no-hs10bit-popup.so

# 验证是否已打入补丁
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input output/appFw.no-popups.so `
  --verify-only
```

生成新的 `appFw.so` 后，将其放回 `nflasha15:/lib/appFw.so`，按 [自定义更新签名](../01-custom-signing/README.md) 完成打包与全量校验即可。

---

## 验证范围与已知边界

- 已完成 `appFw.so` 静态字节校验与双 ASLR 离线回归，并已在 ILCE-7M4 实机组合固件上验证通过：
  - `7.05` 及后续版本实机确认开机不再弹出「运行于 NTSC / 运行于 PAL」提示框；
  - `7.22 / 6.19+` 实机确认选择 `XAVC HS 4:2:2 10bit`（含文件格式与录制设置 200M/100M 等全部选项行）均不再弹出环境提示框，其他警告与录制功能均不受影响。
- 固定 VA 仅适用于已核对的 ILCE-7M4 `6.02` 衍生布局；原字节不匹配时脚本会自动报错拒绝修改。
