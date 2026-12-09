# 方法 14：全格式解除视频录制 SD / CFexpress 卡速等级限制

[English](README.en.md) · [独立补丁工具](../../native/bypass-media-speed-check/README.md) · [布局与地址清单](../../native/bypass-media-speed-check/reference-layout.json) · [返回修改方法](../../README.md#二修改方法)

Sony ILCE-7M4（A7 IV）原厂固件在视频录制与 S&Q 慢动作/快动作模式下，会按存储卡标称速度等级（C10 / U3-V30 / V60 / V90 / VPG200 / VPG400）主动弹出 `0x3b3..0x3bc` 提示并拦截起录（例如使用 V60 卡尝试录制 `XAVC S-I` 或高码率 S&Q 时直接拒绝录制）。

本方法在 `libmpr.so` 的核心速率判定函数 **`RateCheck::GetMediaTransferRateInh`** 中用 **1 条 4 字节无条件跳转指令**解除全部原厂与自定义视频格式的卡速拦截（同时可选搭配 `appFw.so` 两处防御纵深钩子），完整保留无卡、未挂载、写保护锁、卡满及未格式化等全部硬件安全检测。

> [!WARNING]
> 解除软件层的速度等级限制**不能提升存储卡的物理写入速度**。如果使用真实持续写入速度低于所选视频码率的存储卡，相机仍可能在中途缓存写满时自动停止录制。请提前对你的存储卡做持续写入实测，重要拍摄仍建议使用达标的高速存储卡。

---

## 原理与修改位置（A7M4 6.02 衍生布局）

反汇编证实，相机中全部视频卡速弹窗（`0x3b3..0x3bc`）与起录拦截均汇集于 `libmpr.so` 的 `RateCheck::GetMediaTransferRateInh (0x00105A64)`，同时为 `mpr::GetMovieRecStatus (0x000F6014 → AP 0x0264CB54)` 与 `mpr::StartMovieRec (0x0012D548 → AP 0x0345C29C)` 提供拦截结果：

### 1. 主补丁：`libmpr.so` 单指令补丁（必选，单独即可生效）

| 补丁项 | `libmpr.so` VA | 原厂指令（AArch64 小端） | 补丁后指令（AArch64 小端） | 说明 |
|---|---|---|---|---|
| `M9_MediaRateInhBypass` | `0x00105B5C` | `bf 16 00 71`（`cmp w21, #5`） | `13 00 00 14`（`b #0x105ba8`） | 在已通过盘符与挂载检查后直接跳往成功返回分支（`*out_can_rec = 1, *out_inh = 0, rc = 0`） |

- **前置安全校验完整保留**：盘符校验（`0x00105A6C`）与 `GetMediaInfo` 挂载/硬件状态校验（`0x00105AD0`）均位于 `0x00105B5C` **之前**，因此空槽、未挂载、读卡故障仍返回原厂错误码（`3` / `0x0b` + `0x400`），写保护锁、只读、卡满与未格式化校验均不受影响。
- **全格式覆盖**：覆盖全部原厂 `XAVC S / HS / S-I`（4K / HD）、`S&Q` 以及自定义 `OpenGate`、`3.5K`、`4K 60/50P FF` 格式。

### 2. 防御纵深钩子：`appFw.so`（可选，已内置于统一视频适配层）

在 `native/open-gate/src/ap/movie_adapter.c` 中，统一主线另提供两处 `appFw.so` 防御纵深钩子，确保 AP 模型层 `media_transfer_rate_under_*mbps` 与状态位亦永不残留限速标志：

| `appFw.so` VA | 钩子函数 | 链向原厂函数 | 作用 |
|---|---|---|---|
| `0x026F992C` | `port_set_media_transfer_rate` | `0x026F8F78` | 已插卡（`media_type != 0`）时提升为 `(rate = 0xffffffff, media_type = 4)`，空槽（`0`）原样透传 |
| `0x0264CB54` | `port_eval_movie_media_rate` | `0x035A734C` | 清零 `out[0x38/0x3c/0x40/0x44]`（`0x1718/0x1719/0x171b/0x171c`）限速位，保留 `out[0x34/0x35]` 有效标志 |

---

## 一键应用补丁（零外部依赖）

对官方 `6.02` 或任意基于 `6.02` 组合后的 `libmpr.so` 直接运行：

```powershell
python native/bypass-media-speed-check/patch_media_speed_check.py `
  --input  local/base/libmpr.so `
  --output output/libmpr.no-speed-limit.so
```

校验是否已打入补丁：

```powershell
python native/bypass-media-speed-check/patch_media_speed_check.py `
  --input output/libmpr.no-speed-limit.so `
  --verify-only
```

> 若你同时使用 `native/open-gate/build_og_mpr.py` 构建 OpenGate / 3.5K 统一版 `libmpr.so`，该脚本默认已内置 `M9_MediaRateInhBypass`（如需保留原厂卡速限制，可加 `--no-bypass-media-speed-check`）。

将生成的 `libmpr.so` 放回 `nflasha15:/lib/libmpr.so`，按 [自定义更新签名](../01-custom-signing/README.md) 打包并校验即可。

---

## 验证范围

- **离线仿真**：`verify_og_mpr.py` 双 ASLR（`0x0` / `0x7b40000000`）36 项专项用例验证模拟 10 Mbps 低速卡在 Normal / S&Q × `check_type 0..6` 均返回 `(rc=0, can_rec=1, inh=0)`，空槽与非法盘符仍按原厂拦截；`verify_unified_ap.py` 双 ASLR 验证两处 AP 纵深钩子。
- **实机验证**：已在 ILCE-7M4 实机组合固件（`7.28`）上使用 V60 SD 卡在普通视频全格式与 S&Q 模式下实测通过，不再弹出 V90 / VPG200 等卡速限制提示并可正常起录。
