# 方法 37：SA07 硬件字典 AI 主体识别扩展（自定义 `.afm` 对焦模型）

[English](README.en.md) · [原生源码与构建说明](../../native/sa07-ai-subject-recognition/README.md) · [SA07 自定义模型训练方法](../../sa07-af-training/README.md) · [布局清单](../../native/sa07-ai-subject-recognition/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

> **上游致谢（Apache-2.0）**：本方法的 SA07 硬件字典管理插件 `libaf.so`（`src/af_core.c` 与 `include/*.h`）移植自 [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0，提交 `9afeaf8b`），并完整保留上游许可与修改声明（详见 [`LICENSE`](../../native/sa07-ai-subject-recognition/LICENSE)、[`NOTICE`](../../native/sa07-ai-subject-recognition/NOTICE)、[THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md) 与 [REFERENCES.md](../../REFERENCES.md)）。Stage 1C `PH[28]` AP 桥接层（`sa07_af_ap.c`）、根目录 `/AFM` 双卡通用扫描、FAT12 大小写不敏感匹配与暖休眠安全排空为本项目统一主线适配实现。

Sony ILCE-7M4（A7 IV）原厂被摄体识别仅内置「人 / 动物 / 鸟类」三类字典。本方法利用机身 BIONZ XR 既有 **SA07 硬件检测引擎** 的 `/usr/sabin/` 字典加载机制，通过独立 AP 插件 **`/usr/lib/libaf.so`** 与轻量 Stage 1C 桥接层（**零 CP 修改**），在不增加 CPU 推理负担的前提下支持从存储卡导入并热切换外部 **`.afm` SA07 硬件对焦识别模型**（如飞机、汽车/火车、昆虫等兼容模型），并与原厂被摄体选择菜单、`切换被摄体检测设置` 勾选框、自定义键/触控 OSD 循环及 Fn/取景器动态图标无缝融合。

---

## 系统架构与零 CP 修改设计

```mermaid
flowchart TD
    subgraph CARD["存储卡根目录 (CFexpress Type A 插槽1 / SD 插槽1 & 插槽2 通用)"]
        AFM["X:/AFM/*.afm (FAT32 与 exFAT 均支持)"]
    end

    subgraph BRIDGE["Stage 1C PH[28] AP 桥接层 (sa07_af_ap.c, 9 处钩子, 零 CP 修改)"]
        BOOT["0x017379B0 冷启 MenuDB_ctor 包装
优先加载 /log/libaf.so 或 /usr/lib/libaf.so
在 CP 读取 /usr/sabin/ 前恢复持久化绑定挂载"]
        MENU["菜单与图标桥接
0x01C15C18: 7 缓冲菜单布局注入 '管理识别模型' (1581, 仅限对焦页签避免我的菜单冲突)
0x01C17668: 放行 ui_id 1581..1586 并保留既有拦截回退
0x0222122C: Screen 749 光标同步防隐藏行回退
0x0242F2D4 / 0x0242F454: Fn 12 宫格与取景 OSD 动态主体图标
0x02E2F0F8 / 0x02E35EE8: 切换被摄体检测 526 勾选框读写"]
        PWR["暖休眠电源链集成
sa07_af_quiesce_for_power_off -> bridge->on_power_off (2 s 有界排空)"]
    end

    subgraph PLUGIN["独立插件 /usr/lib/libaf.so (af_core.c, GLIBC<=2.25, 0 LSE/RCPC)"]
        STORE["/cert/af/ 内部模型库 (FAT12 大小写不敏感匹配 af_streq_ci)
同步校验与导入 / 删除 / 持久化 active.state 与切换列表"]
        SWAP["/usr/sabin/ 硬件字典 bind-mount 热切换
BED / AED2 槽位守护 + 异常无条件回退原厂字典"]
    end

    AFM -->|"导入 (按插槽自动扫描 /AFM)"| STORE
    BOOT --> PLUGIN
    MENU <-->|"160 B sa07_af_bridge_t"| PLUGIN
    PWR --> PLUGIN
    STORE --> SWAP --> CP["原厂 CP SA07 硬件识别引擎 (零修改)"]
```

---

## 核心特性

1. **统一 `/AFM` 卡根目录，CFA 与 SD 卡通用**：
   - 无论使用 **CFexpress Type A（插槽 1）** 还是 **SD 卡（插槽 1 / 插槽 2）**，亦无论 **FAT32** 或 **exFAT** 格式，只需将 `.afm` 模型文件放入存储卡根目录 **`/AFM/`** 即可被机内自动发现与导入。
   - `/cert/af/` 内部库采用 ASCII 大小写不敏感匹配（`af_streq_ci`），避免 FAT32 大写短文件名（如 `CAR.AFM`）与 exFAT 小写文件名（`car.afm`）跨卡更新产生重复项。
2. **原生菜单、自定义键与动态图标全链路融合**：
   - 在 **`MENU → 对焦 → 人脸/眼部AF`** 中紧邻「人脸/眼部被摄体检测」下方新增 **`管理识别模型`**（`ui_id 1581`，严格限定对焦页签 `tab_type == 4` 与主体检测分组，不会在「我的菜单」中重复或错位）；
   - 已导入的模型自动出现在 **被摄体检测列表**、**切换被摄体检测设置（526）勾选框** 及 **自定义键 / 触控循环（1373）** 中；
   - **Fn 快捷菜单** 与 **LCD / EVF 实时取景 OSD** 实时显示当前激活模型的对应主体图标。
3. **零 CP 修改与安全回退机制**：
   - 不改动 `CPAPP-B.BIN` 任何指令，完整保留原厂「人 / 动物 / 鸟类」识别能力；
   - 内置暖休眠 `on_power_off` 2 秒有界排空与导入互斥锁，确保关机前完成 `/cert/af` 落盘；
   - 若删除 `/usr/lib/libaf.so` 或在 `/log/` 下放置空文件 `disable_af` / `disable_plugins`，桥接层自动静默回退至 100% 原厂行为。

---

## 使用方式

1. 在存储卡（CFexpress Type A 或 SD 卡，插槽 1 或插槽 2 均可）根目录新建 **`AFM`** 文件夹，将获取到的合法 `.afm` 模型文件拷贝至 **`X:/AFM/`**（本仓库不包含任何专有模型权重文件）。
2. 将存储卡插入相机并开机，进入 **`MENU → 对焦 → 人脸/眼部AF → 管理识别模型`**。
3. 选择对应卡槽导入 `.afm` 模型（也可在此页面查看、更新或删除已导入模型）。
4. 返回 **`人脸/眼部被摄体检测`**（或通过 **`切换被摄体检测设置`** 勾选后使用自定义键 / 触控一键循环）即可切换启用对应的自定义识别模型。

---

## 源码布局与验证边界

- **原生源码目录**：[`native/sa07-ai-subject-recognition/`](../../native/sa07-ai-subject-recognition/README.md)（含 `src/af_core.c`、`include/*.h`、`ap/sa07_af_ap.c`、`build_sa07_af.py`、`LICENSE`、`NOTICE`、`reference-layout.json`）。
- **验证范围**：
  - 离线通过 `libaf.so` 完整 ELF / `GLIBC <= 2.25` / 零 `.init_array` / 单导出 `a7iv_plugin_init` / Capstone 0-LSE / 0-RCPC 审计与 Stage 1C 2× ASLR Unicorn 9 钩子回归验证；
  - 已在 Sony ILCE-7M4 实机验证 `/AFM` 目录 CFexpress Type A 与 SD 卡通用导入、`管理识别模型` 菜单、模型热切换、Fn/OSD 图标显示及我的菜单兼容性。
- **边界说明**：
  - 本项目仅提供开源固件插件与桥接代码，不分发任何第三方 `.afm` 识别模型文件；
  - 模型识别类别与精度取决于用户自行提供的 `.afm` 字典文件与机身 SA07 硬件能力，仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局。
