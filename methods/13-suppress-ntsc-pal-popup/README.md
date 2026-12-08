# 方法 13：去除开机「运行于 NTSC / 运行于 PAL」提示弹窗

[English](README.en.md) · [独立补丁工具](../../native/suppress-ntsc-pal-popup/README.md) · [布局与地址清单](../../native/suppress-ntsc-pal-popup/reference-layout.json) · [返回修改方法](../../README.md#二修改方法)

Sony ILCE-7M4（A7 IV）在将制式切换为与出厂区域不同的制式（例如国行/PAL 机切换至 NTSC，或美版/NTSC 机切换至 PAL）后，每次开机都会在屏幕弹出 **「运行于NTSC。」（`Running on NTSC.`）** 或 **「运行于PAL。」（`Running on PAL.`）** 确认提示，必须按一次按键才能进入取景。

本方法在 `appFw.so` 的开机控制器 `rep_boot_controller::init` 中用 **2 条无条件跳转指令（共 8 字节）** 精确跳过这两处制式提示弹窗，同时完整保留互斥锁释放及其他开机警告（如电池、卡槽、系统提示）。

---

## 修改位置与指令对照（A7M4 6.02 衍生布局）

定位语言库 `string_*_horizontal.uxc` 中的 `0x0200A1B7`（`Running on NTSC.`，caution `0x379`）与 `0x0200A1B6`（`Running on PAL.`，caution `0x381`），向上追踪至 `rep_boot_controller::init`（`cons/rep_boot_controller.cpp`）的全部两处弹窗入口：

| 位置 | `appFw.so` 运行时 VA | 原厂指令（AArch64 小端） | 补丁后指令（AArch64 小端） | 说明 |
|---|---|---|---|---|
| 弹窗入口 1 | `0x02108AD0` | `15 02 00 34`（`cbz w21, #0x2108b10`） | `10 00 00 14`（`b #0x2108b10`） | 无条件跳过第一处 NTSC/PAL 制式提示块，直达锁释放与后续初始化 |
| 弹窗入口 2 | `0x02108FDC` | `f5 01 00 34`（`cbz w21, #0x2109018`） | `0f 00 00 14`（`b #0x2109018`） | 无条件跳过第二处 NTSC/PAL 制式提示块，直达锁释放与后续初始化 |

- **无侵入与兼容性**：仅修改原厂代码段内的 2 条条件跳转为无条件跳转，不新增 ELF 段、不改动 `.rela.dyn`、与自定义 LUT、自定义声音、纵横比、OpenGate、无裁切 4K 60P/50P 等全部方法 100% 正交兼容。

---

## 一键应用补丁（零外部依赖）

工具通过解析 `appFw.so` 的 ELF `PT_LOAD` 段表自动将 VA 换算为文件偏移，并严格校验两处原厂字节，支持官方 `6.02` 及任意基于 `6.02` 组合后的 `appFw.so`：

```powershell
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input  local/base/appFw.so `
  --output output/appFw.no-ntsc-pal-popup.so
```

验证是否已打入补丁：

```powershell
python native/suppress-ntsc-pal-popup/patch_ntsc_pal_popup.py `
  --input output/appFw.no-ntsc-pal-popup.so `
  --verify-only
```

生成新的 `appFw.so` 后，将其放回 `nflasha15:/lib/appFw.so`，按 [自定义更新签名](../01-custom-signing/README.md) 完成打包与全量校验即可。

---

## 验证范围与已知边界

- 已完成 `appFw.so` 静态字节校验与双 ASLR 离线回归，并已在 ILCE-7M4 实机组合固件（`7.05` 及后续版本）上确认开机不再弹出「运行于 NTSC / 运行于 PAL」提示框，且其他开机警告、NTSC/PAL 制式切换与录制功能均不受影响。
- 固定 VA 仅适用于已核对的 ILCE-7M4 `6.02` 布局；请勿套用于其他机型或未核对的固件版本（脚本在原字节不匹配时会直接报错拒绝修改）。
