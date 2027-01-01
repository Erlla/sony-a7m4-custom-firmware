# 方法 21：相册视频回放实时 17³ 3D-LUT（嵌入 LUT / 外置 `.cube` / 当前选择 LUT）

[English](README.en.md) · [原生源码与布局说明](../../native/album-playback-3d-lut/README.md) · [布局清单](../../native/album-playback-3d-lut/reference-layout.json) · [返回新增功能](../../README.md#二修改方法)

本方法在 Sony ILCE-7M4（A7 IV）上接通原厂保留的 **MPR 解码 → CP VEF `PathProcessPbResize` → 硬件 17³ VFX MLUT → VDP/VPH → LCD / EVF / HDMI** 视频回放色彩管线，使相册内回放 S-Log3 / S-Log3.Cine 影片时能够实时应用 3D-LUT 还原色彩，并与拍摄态 3D-LUT（[方法 16](../16-native-3d-lut/README.md)）、静态照片回放及非 Log 影片严格隔离。

---

## 系统架构与数据通路

```mermaid
flowchart TD
    subgraph AP["AP 侧：回放 LUT 控制器与元数据解析 (appFw.so: ap_playback_lut.c)"]
        META["1. 实时读取相册媒体元数据 (g_pb_content_info @ 0x7FCE108)
严格门控: 相册单张/播放态 (0xB/0xC) + Display LUT 开 + 内容类型为视频
静态照片 / Rec.709 / HLG / S-Cinetone 视频严格旁路"]
        PRIO["2. 两级 LUT 优先级解析
优先: 嵌入/关联 LUT 元数据 (内置 4 组 / User1..16 / SD 外置侧车 .cube)
回退: 无嵌入 LUT 的 S-Log3 / S-Log3.Cine (0x54/0x55) 套用当前 Select LUT"]
        DMM["3. DMM 0x62A 自动初始化与槽位缓存
包装 0x31C4044 (port_pblut_send_lut_dmm) 支持冷开机直进相册上传
g_pblut_dmm_slot_key 缓存已加载 User LUT 消除冗余读盘"]
        STUBS["4. InfraBB 桥接与生命周期同步
0x35BF0D4 / 0x35BF0E4 / 0x35BF358 -> CMD 0x0166/0x0167/0x0165/0x0162
port_mpr_pb_start 预武装 (避开 5.7K 拦截) + 回放热切换 + 休眠唤醒清缓存"]
        META --> PRIO --> DMM --> STUBS
    end

    subgraph CP["CP 侧：VEF 独立回放 MLUT 引擎 (CPAPP-B.BIN: vfx_mlut.c)"]
        BASE["5. SequenceAsync_SetBaseSetting 安全路径 (0x001A3812)
跳过 Colorbar 分支，完整保留 SendVEF_BaseSetting (monitor_lut=2) 与 VDP/HDMI 同步"]
        VEF["6. VEF 通道隔离与独立 DMA 回调 (0x01566800..0x0156682F, 48 B)
匹配唯一 VEF 回调 cb=0x0064A3F7，与拍摄态 DMA 计数完全隔离
核验 VFX_CH_TBL 存活句柄并按每端口 +0x6C 标志精确启用 MLUT"]
        EI["7. MLUT EI Gain 硬件钳位与 YC2RGB 零偏移保护
+0x31C 锁定原厂 ROM 上限 0x7FFF；单位增益保持 +0x300=0 旁路；L1D 旁路清零 YC2RGB +0x00A0"]
        BASE --> VEF --> EI
    end

    STUBS -->|"InfraBB CMD 0x0166 -> 0x0167 -> 0x0165 -> 0x0162 (0xBB80 用户 LUT)"| BASE
    EI --> OUT["LCD / EVF / HDMI 实时 17³ 3D-LUT 影片回放"]
```

---

## 核心特性与优先级规则

1. **严格生效边界（零误伤照片与非 Log 视频）**：
   - 仅当机身处于**相册单张/视频播放态**（`g_system_mode ∈ {0xB, 0xC}`）、原厂 **`显示 LUT` 为开**（`g_display_lut == 0`），且当前浏览对象为**视频片段**（`g_pb_content_info[0] ∈ {1, 2}`）时启用；
   - 静态照片（JPG / ARW / HEIF）、非 Log 视频（Rec.709 / xvYCC709 / BT.2020 / HLG / S-Cinetone）或 `显示 LUT = 关` 时自动旁路，100% 保持原厂显示；
   - 被回放保护拦截的 `5.7K OG` 片段不会误触发 LUT 武装。
2. **两级 LUT 解析优先级**：
   - **第一优先级（嵌入/关联 LUT）**：若影片记录了嵌入 LUT 元数据（`b_isLutDataEmbedded != 0`），依次匹配：
     1. 索尼内置 4 组预设（`SL3SG3Ctos709.cube`、`SL3SG3tos709.cube`、`SL3SG3CtoR709-800.cube`、`SL3SG3toR709-800.cube`）；
     2. 机身已导入的 `User1–User16` 槽位（自动打开 DMM `0x62A` 并上传 `0xBB80` 载荷）；
     3. 存储卡外置侧车 `.cube` 文件（配合 `sequence_embedded_lut_apply` 路径）。
   - **第二优先级（当前选择 LUT 回退）**：对于未嵌入 LUT 的纯净 **S-Log3（`0x54`） / S-Log3.Cine（`0x55`）** 及 **5 档自定义 Log（`0x41` ARRI LogC3、`0x42` RED Log3G10、`0x43` V-Log、`0x44` F-Log2、`0x45` F-Log2 C）**（[方法 25](../25-arri-red-custom-log/README.md)）影片，[`ap_playback_lut.c`](../../native/album-playback-3d-lut/ap_playback_lut.c) 自动套用当前「选择 LUT」（S-Log3 支持内置 `s709` / `709(800%)` 与 `User1–User16`；自定义 Log `0x41..0x45` 自动屏蔽仅限 S-Log3 的内置预设并优先套用用户 `.cube` LUT），并在 CP VEF 路径 `L1D_A/B` 旁路时显式清零 `YC2RGB +0x00A0` 消除暗部偏色；选择 Log 直通或空槽位时保持旁路。
   - **相册切回拍摄色彩隔离**：回放态（`C4/C5`）严格隔离拍摄侧 `Bulk4063` 自定义创意外观同步与色域槽位，确保从相册返回照片/视频拍摄时自定义创意外观与 `Select LUT` 均不互相覆盖。
3. **热切换、冷开机与切回拍摄隔离**：
   - 支持在相册播放/暂停态实时开关 `显示 LUT` 或切换 `选择 LUT`，并带 DMM 槽位缓存避免冗余读盘；
   - 冷开机未进入取景直接按回放键亦可自动初始化 DMM `0x62A` 上传用户 `.cube`；
   - 退出相册返回拍摄时主动清除 VEF 通道占用与拍摄侧缓存，确保拍摄态 Log 监看、`PPLUT1–4`、4KFF 与 OpenGate 首帧即刻恢复自身 LUT 配置。

---

## 使用方式

1. 按[方法 16：原生 17³ VFX MLUT 3D-LUT](../16-native-3d-lut/README.md)导入所需的 `.cube` LUT，并在 `设置 → 显示选项` 中开启 **`显示 LUT`**。
2. 录制 S-Log3 影片（可开启「嵌入 LUT 文件」，也可录制纯净 S-Log3 后在 `选择 LUT` 指定监看 LUT）。
3. 按机身回放键进入相册浏览或播放影片，LCD / EVF / HDMI 将实时应用对应的 3D-LUT 色彩；切换至静态照片或 Rec.709 / HLG / S-Cinetone 影片时自动还原原厂显示。

---

## 验证范围与已知边界

- **实机验证（ILCE-7M4）**：已实机验收内置 LUT、机身 `User1–User16` 嵌入 LUT 与纯净 S-Log3 影片回放显示正常、热切换流畅，以及回放退出返回拍摄零干扰。
- **离线验证**：CP/AP 双 ASLR Unicorn 回归与全链路协议验证通过。
- **限制**：
  - 仅作用于 S-Log3 / S-Log3.Cine 及携带有效嵌入 LUT 元数据的视频回放，不改变 MP4 原始录制文件，也不对静态照片应用 3D-LUT；
  - 仅适用于已核对的 ILCE-7M4 `6.02` 衍生统一主线布局。
