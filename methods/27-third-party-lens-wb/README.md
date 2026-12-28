# 方法 27：副厂镜头白平衡矫正（`副厂矫正` / `LENSWB.BIN`）

[English](README.en.md) · [原生源码与实现说明](../../native/third-party-lens-wb/README.md) · [布局清单](../../native/third-party-lens-wb/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

> **上游致谢**：本方法的 `LWBC` v1 校准表格式、`0xE7 "LWBC"` 协议与 `LensWB-Studio.html` 生态移植自 [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware)，并针对 Sony ILCE-7M4（A7 IV）固件完成 CP/AP 地址适配、存储卡自动导入与实时热切换支持。

部分副厂 E 卡口镜头未向索尼机身准确上报光学透射率白平衡补偿参数（R/B 通道），在自动白平衡（AWB）下容易出现整体偏绿/偏黄或偏红紫。本方法在 **`拍摄 → 影像质量/记录 → 镜头补偿`** 内（`失真补偿` 下方）新增原生 **`副厂矫正`** 开关（`MID 169 / pub 0x0a8`），依据当前挂载镜头的 EXIF `LensModel` 自动匹配机内校准表，在 CP 镜头透射率白平衡读取出口实时覆写 `(R_Q8, B_Q8)` 补偿增益；关闭、无表或使用原厂/未匹配镜头时 100% 保持原厂透传。

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph SD["存储卡根目录 LENSWB.BIN (LWBC v1, 16..696 B)"]
        FILE["兼容 Hearts-Ace LensWB-Studio.html 生成的 LENSWB.BIN
最多 10 支镜头条目 (68 B/条: 64 B ASCII LensModel + R_Q8 + B_Q8) + IEEE CRC-32
Slot 1 优先于 Slot 2；0 字节 LENSWB.BIN 用于一键清空机内表"]
    end

    subgraph AP["AP 侧：盘符边沿检测、持久化与动态菜单 (lenswb_ap.c)"]
        IMPORT["零阻塞冷启 + 纯内存盘符边沿扫描 (~500 ms Fsys_GetDriveLetter)
覆盖延迟挂载、USB 断开重挂与换卡；热唤醒自动重扫一次
零冗余写入比对 -> 原子写入 /setting/LENSWB.BIN 与 /setting/LENSWB_CFG.BIN"]
        MENU["拍摄 -> 影像质量/记录 -> 镜头补偿 -> 副厂矫正 (MID 169 / pub 0x0a8)
34 语种 UXC 0x0204E911..0x0204E917
4 态动态帮助提示 + 换镜/导入后实时重绘菜单
原厂/未匹配镜头自动灰显为'关'并保留用户开关记忆"]
        IMPORT --> MENU
    end

    subgraph CP["CP 侧：无锁透射率白平衡覆写引擎 (lenswb_cp.c + lenswb_cp_hooks.S)"]
        RX["0xE7 'LWBC' OSAL IPC (队列 0x90030001, FNV-1a-32 校验)
op=1 LENS_NOTIFY (CP->AP, 80 B): 上报实时 EXIF LensModel + CRC-32
op=2 SET_WB (AP->CP, 24 B): 下发匹配增益 (合法钳位 209..303, 256=1.0x)
op=3 QUERY_LENS (AP->CP, 16 B): 查询/热唤醒重同步"]
        HOOK["无锁只读快路径出口钩子 (0x00982CF0)
校验 A7M4 BK4 PRM 0x01229218 合法边界 (209..303)
换镜前立即清零 active_override，未匹配/关闭 100% 原厂直通"]
        RX --> HOOK
    end

    FILE -->|"只读导入 (不删除卡内文件)"| IMPORT
    MENU <-->|"0xE7 'LWBC' (AP 0x80020002 <-> CP 0x90030001)"| RX
```

---

## 核心特性与 `LENSWB.BIN` 行为说明

1. **100% 兼容 `LensWB-Studio.html` 与 `LWBC v1` 格式**：
   - 二进制结构：16 字节头（`"LWBC"`、版本 `1`、单条 `68 B`、条目数 `0..10`、IEEE 802.3 CRC-32）+ 最多 10 条 68 字节记录（`name[64]` ASCII 规范化 `LensModel`、`r_q8`、`b_q8`，单位 `256 = 1.0x`）。
   - 解析接收 `180..350`，下发至 A7M4 CP 时严格按机身 AWB BK4 参数（`0x01229218`）合法边界钳位在 **`209..303`**（绝不越界）。
2. **存储卡自动识别、持久化与清空机制**：
   - 将 **`LENSWB.BIN`** 放在 **存储卡根目录**（插槽 1 优先于插槽 2），插入存储卡或开机/热唤醒后相机自动读取并原子持久化至机内 `/setting/LENSWB.BIN`，**绝不删除或修改存储卡原文件**；写入前与机内缓存逐字节比对，内容一致时零 eMMC 写入。
   - **一键清空机内表**：在存储卡根目录放置一个 **0 字节的空 `LENSWB.BIN`** 文件，机身检测到后会原子清空机内表并自动关闭开关。
   - 校准表导入机内后即常驻生效，更换其他不含 `LENSWB.BIN` 的存储卡仍正常保留。
3. **换镜自动识别与 4 态动态菜单提示**：
   - 在 `拍摄 → 影像质量/记录 → 镜头补偿 → 副厂矫正` 中提供实时 4 态说明：
     1. 未导入文件：`未导入校准文件（SD根目录LENSWB.BIN）`（灰显）；
     2. 无通信手动头：`当前镜头无型号信息，已禁用`（灰显）；
     3. 原厂或未收录镜头：`当前镜头无匹配校准数据，已禁用`（灰显，显示“关”且自动下发原厂直通，同时保留用户的开关记忆）；
     4. 已匹配副厂镜头：`已匹配当前镜头校准数据；开/关实时生效`（可选开/关，换回已校准副厂镜头时自动恢复先前的开启状态并实时刷新取景白平衡）。

---

## 使用方式

1. 使用上游工具 [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) 的 **`LensWB-Studio.html`** 测量并导出目标副厂镜头的 **`LENSWB.BIN`**。
2. 将 `LENSWB.BIN` 复制到 **存储卡根目录**（推荐卡槽 1），插入 A7M4 并开机（或在开机状态下插卡等待约 1 秒）。
3. 装上对应的副厂 E 卡口镜头，进入 **`MENU → 拍摄 → 影像质量/记录 → 镜头补偿 → 副厂矫正`**，将其设为 **`开`** 即可实时生效。
4. 后续如需更新校准参数，直接将新版 `LENSWB.BIN` 放入卡根目录插入机身即可自动覆盖；如需清空机内校准数据，放入一个 0 字节的 `LENSWB.BIN` 即可。

---

## 源码布局与验证边界

- **原生源码目录**：[`native/third-party-lens-wb/`](../../native/third-party-lens-wb/README.md)（含 `lenswb_proto.h`、`lenswb_ap.{c,h}`、`lenswb_cp.c`、`lenswb_cp_hooks.S`、`reference-layout.json`）。
- **验证范围**：
  - CP ARMv7 Thumb-2 与 AP 2× ASLR Unicorn 回归验证通过（覆盖 `0x00982cf0` 出口钩子、209..303 合法钳位、`0xE7 "LWBC"` 协议与 CRC/FNV-1a 校验、冷启零阻塞与盘符边沿重试、0 字节清空、零冗余 eMMC 写入、热休眠 `0 Hz`/热唤醒重扫以及原厂/副厂镜头热插拔自动恢复）。
- **边界说明**：
  - 当前为离线双 ASLR 仿真验证通过，具体镜头白平衡矫正效果取决于 `LENSWB.BIN` 实测标定精度与实机验收；
  - 仅作用于支持电子通信并上报 EXIF `LensModel` 的 E 卡口镜头，无触点纯手动镜头不匹配。

## 致谢

`LWBC v1` 二进制格式、`0xE7` 协议及 `LensWB-Studio.html` 校准生态移植自 [`Hearts-Ace/sony-a7r5-custom-firmware`](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware)，特此致谢。
