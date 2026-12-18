# 自定义创意外观全 34 语言更名与 Fn 快捷菜单接入

[English](FN-MENU.en.md) · [自定义 LUT 总览](README.md) · [修改位置与实现](IMPLEMENTATION.md) · [原生源码与脚本](../../native/custom-lut/fn-menu/README.md)

本方法在已具备自定义 LUT 选择器、按键快捷键与英文语言资源的 ILCE-7M4 组合 AP / 语言库基础上，提供两项互不依赖 OpenGate 的界面升级：

1. **全 34 语言统一更名为「自定义创意外观」**：将 34 个共用语言库与 68 个横竖屏语言库（共 102 个 `.uxc`）中的旧名称「自定义 LUTS / 自定义 LUT / Custom LUTs」按索尼原厂「创意外观」（`0x021C6E35`）在 34 种语言中的术语统一更名。
2. **接入 `Fn 菜单设置` 与实时 Fn 12 宫格直达**：将 `MID 1589`（自定义创意外观）加入 Fn 菜单候选表「曝光/颜色 → 颜色/色调」分组，复用原厂「创意外观」图标，并通过 `port_fn_grid_req` 挂钩在 Fn 12 宫格按键或触控确认时直接拉起选择器。

---

## 一、全 34 语言更名（102 个 UXC）

- **34 个共用语言库**（`share/app/string_<lang>.uxc`，bank `0x27`）：替换 `0x0204E85E`。
- **68 个横竖屏菜单语言库**（`share/app/string_<lang>_{horizontal,vertical}.uxc`）：替换 `0x0200AB75`，保留前缀图标字形 `\ue662`。
- **替换策略**：采用原地 4 字节对齐非缩容拼接（`native/custom-lut/fn-menu/rename_uxc.py`），同步递增目标记录之后的 16 位索引偏移，完整保留去重记录及自定义声音、自定义纵横比与英文 LUT 其他 49 条文案。

完整 34 语种映射见 [`native/custom-lut/fn-menu/creative_look_names.json`](../../native/custom-lut/fn-menu/creative_look_names.json)，部分示例：

| 语言 | 更名后文字 |
|---|---|
| 简体中文 (`simplifiedchinese`) | `自定义创意外观` |
| 繁体中文 (`traditionalchinese`) | `自訂風格外觀` |
| 英文 (`english`) | `Custom Creative Look` |
| 日文 (`japanese`) | `カスタムクリエイティブルック` |
| 韩文 (`korean`) | `사용자 크리에이티브 룩` |

离线转换命令：

```powershell
python native/custom-lut/fn-menu/rename_uxc.py --input-dir local/uxc-in --output-dir output/uxc-renamed
```

---

## 二、将 `MID 1589` 接入 Fn 菜单设置与 Fn 12 宫格

以下地址均为 `appFw.so` 的 ELF VA，写入文件前按所在 `PT_LOAD` 换算为文件偏移 `p_offset + (VA - p_vaddr)`。前置要求：目标 AP 已集成 [自定义按键快捷键](IMPLEMENTATION.md#lut-shortcut)（即具备 `menu_request.S` 中对请求记录 `+0x12` 写入 `tag = 2` 拉起 `0x2217FD4(1589) → 0xD9` 的链路）。

### 1. 注册 Fn 菜单候选条目与静态图标

| 修改位置（AP ELF VA） | 原值校验 | 写入内容 | 说明 |
|---|---|---|---|
| `0x03F03208`（12 B） | `<3I>(21, 0x200604E, 6)` | `0x03F03210` 数量 `6 → 7` | Fn 菜单设置表 `0x03EFB588` 第 1 页（曝光/颜色）第 21 组（颜色/色调） |
| `0x03F03394`（64 B） | 全 0 空槽（槽位 6） | `<I>(1589)` + 复制 `0x03F03258..0x03F03293`（60 B） | 写入 `MID 1589` 并复用同组原厂「创意外观」（`MID 498` @ `0x03F03254`）的静态/视频双模式策略掩码 |
| `0x08F60060`（4 B） | `0xFFFFFFFF` | `0x02002290`（取自 `0x05923B08 + 0x60`） | 为 `MID 1589` 菜单叶设置原厂「创意外观」静态图标 |

### 2. 挂钩 Fn 12 宫格请求入口

| AP ELF VA | 原始指令 / 绑定 | 修改 | 作用 |
|---|---|---|---|
| `0x021AE62C` | `bl 0x021ADB9C` | `bl port_fn_grid_req` | 拦截 Fn 12 宫格确认/触控发出的页面请求 |
| `0x028F18F0` | `native_fn_grid_mid_ptr()` | 只读符号绑定 | 返回当前焦点 Fn 磁贴的菜单编号指针 |
| `0x021ADB9C` | `previous_fn_grid_req(...)` | 转发符号绑定 | 原厂 Fn 页面入队辅助函数 |

当 `*cur_mid == 1589` 且请求页 `*s1 == 0x16D` 时，[`fn_grid_req.c`](../../native/custom-lut/fn-menu/fn_grid_req.c) 将目标页重写为 `0x2D6` 调用 `previous_fn_grid_req`，并向 `scene_mgr = *(pres + 0x180)` 原队列尾 `old_tail = *(scene_mgr + 0x1C8)` 的 `+0x12` 写入 `tag = 2`（若与自定义声音 Fn 菜单共用该钩子，同时处理 `MID 1592/1595` 的 `tag = 3/4`）。其余原厂 Fn 磁贴全部原样透传。

---

## 三、拍照模式四转盘（前转盘 / 后转盘L / 后转盘R / 控制波轮）接入

在 **设置 → 转盘自定义 → （拍照模式）自定键/转盘设置** 中，前转盘、后转盘L、后转盘R（`menu_type = 0x0a`）与控制波轮（`menu_type = 0x0b`）的候选列表均由 `ds_menu_custom_key_setting_function`（`0x03F1DBC8`）Group 21 第 6 行（`0x03F450C8`，`MID 1589`）控制。

| 修改位置（AP ELF VA） | 原值校验 | 修改内容 | 作用 |
|---|---|---|---|
| `0x03F450C8`（284 B） | `<I>(1589)` + 20 槽 `[1,1,0,0,0,1,1,1,0,0,0,1,0,0]` | 20 槽均开启 `+2`（`0x0a`）与 `+4`（`0x0b`）为 `1` | 仅放行拍照模式四转盘（M 与 P/A/S/Auto），不改动视频转盘列（`0x10`/`0x11` 保持 `0`） |
| `0x01BE803C`（4 B） | `9f6e1671`（`cmp w20, #0x59b`） | `b port_dial_lock_custcl` | 将 `0x635` 纳入 `execute_dial_function` 转盘锁（`w25 != 0`）提示 `0x3EA` 白名单 |
| `0x01BE81EC`（4 B） | `a1f6ff54`（`b.ne 0x1be80c0`） | `b port_dial_exec_custcl` | 拨动已绑定 `0x635` 的任意四转盘时转入 `ap_dial_exec_custcl`（[`ap_lut_uipc.c`](../../native/open-gate/src/ap/ap_lut_uipc.c)） |

- **运行期行为**：实时取景下拨动绑定了 `0x635` 的任一转盘（`step != 0`）时，若开启了图片配置文件（PP）或 Log Shooting 则调用原厂转盘禁用提示（`0x0258271C → 0x026E898C → 0x0258272C`）；否则调用 `Shoot_controller::request_open_screen (0x01B8EC90)` 打开 `0x2D6`（返回 `0x351`）并写入队列标记 `old_tail[+0x12] = 2`，拉起自定义创意外观选择器 `0xD9`，随后由 [Issue #52 输入适配](INPUT.md) 接管全部四转盘直接滚动切换与实时预览。

---

## 四、验证范围与边界

- **已完成离线验证**：
  - 全 102 个 UXC（34 通用 + 68 横竖屏）原地替换后逐项解析比对，确认仅目标 ID 变化、其余全部字符串与去重记录字节一致，且无 16 位偏移溢出。
  - 在双 ASLR 加载偏移（`0x0` 与 `0x7100000000`）下执行 AArch64 指令级回放：验证 Fn Group 21 槽位 6 `MID 1589`、图标 `0x02002290`、`port_fn_grid_req` 对 `MID 1589` 重写 `0x16D → 0x2D6 + tag 2`，以及对原厂 `MID 318` / `498` 原样透传。
  - 完整打包审计（全量帧解码读回、CRC 校验与 `verifyKey` 深度校验）通过。
- **尚未实机验收**：以上更名文案（尤其是长语种在横竖屏上的截断/换行）及 Fn 12 宫格实机触控/按键拉起尚未完成实机拍照验收，不能将离线指令回放等同于实机验收通过。
