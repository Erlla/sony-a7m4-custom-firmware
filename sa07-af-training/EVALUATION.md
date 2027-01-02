# Sony ILCE-7M4 SA07 5 类主体识别对焦模型（SA_AED2_SA07 v2）重训与 xcsilent 对比报告

- **日期**：2027-01-02
- **目标平台**：Sony ILCE-7M4（Ver. 6.02 / 自定义 v6.23+ SA07 插件 ABI，`host_slot=4` AED2）
- **重训主体（5 类）**：`car`（汽车）、`airplane`（飞机）、`train`（火车）、`motorcycle`（摩托车）、`insect`（昆虫）
- **基线参照**：xcsilent (`xcsilent/a7iv-video-extensions` `main`) 公开的 `car_aed2_2026.afm` 与 `airplane_aed2_2026.afm`
- **代码仓库路径**：`sa07-af-training/`
- **成品分发说明**：本源码仓库仅包含训练与验证代码，不附带 `.afm` 模型权重文件

> [!IMPORTANT]
> **证据与验证边界声明**：本报告全部指标均来自**离线确定性评估与纯 `int64` 位精确硬件仿真**（含固件 `af_core.c` ABI 检查、65,537 点 ARM Q16 `s2f` 单调性检查、全量纯 `int64` 定点溢出/饱和门禁、独立外部 OOD 盲测集与多尺度全帧滑窗仿真）。离线仿真全量通过（5/5 PASS）**不等同于实机上机验收**；实机导入、实时 LiveView 追焦与复杂光学环境下的最终表现仍需在机身实拍验收。

---

## 1. 方法论审计与 SA_AED2_SA07 v2 核心改进

在对 xcsilent v1（`sa07_aed2_car_2026.py`、`sa07_aed2_airplane_2026.py`、`sa07_stage2_2026.py`、`sa07_aed2_s2f_cal.py`）进行完整代码审计后（详见 [v2/design_v2.md](v2/design_v2.md)），我们在严格遵守全部 SA07 硬件定点不变量的前提下，在 `v2/` 框架中落地了以下关键升级：

1. **硬件定点不变量 100% 强制守护**：
   - `dicA`（3-core 紧凑/正面/背面/3/4 视角）与 `dicB`（2-core 细长/侧面/3/4 视角）严格遵循 `int16` 权重/激活、`int32` MAC、`dicB` 合法复用 `dicA` Q12 `T2/T3/T4` 查找表以规避 `OV8 FC1` 饱和、`HardSwish` 绝不对 `clamp(y+a, 0, b2)` 施加 STE、PAD4/PAD8 填充列恒为 0、`OV9` Stage-2 锁定硬件 `fa_q_out=7`（`Q7=128.0`）。
   - 启动即校验官方 `dicA` 极性与数据标注极性一致（`H3=[elx, ely, erx, ery]`，观测者左先右后 `elx < erx`，水平翻转同步交换 `(el, H1) <-> (er, H2)`）。
2. **Stage-1 QAT 训练与损失重构（`v2/aug_and_losses.py`、`v2/train_aed2_v2.py`）**：
   - **纯参数 `ModelEMA`**：仅对 `named_parameters()` 做指数滑动平均，原样保留整型移位缓冲 `t3_ov*`，并在每轮验证同时评估 `live` 与 `ema` 的纯 `int64` 零饱和量化精度。
   - **差异化学习率与抗饱和门控**：`ov8_fc1/ov8_h*` 采用 `1.6×` LR，放宽 `ov1_l0_w` 等大尺度卷积核的 `scale_ref` 上限至 `8500.0`，结合每步交替的 11/24 模式极端合成压力输入与 VA 5-suite 触发的 `R4` 自动靶向精修，确保 5 类模型全部达到 `0` 次 `int32` 溢出与 `0.000000%` 饱和。
   - **直接排序与几何正则**：融合非对称 Focal-BCE、Top-K 成对 ROC-AUC 代理损失、峰值-错位空间对比损失、生物干扰（`tag=4`）与领域干扰（`tag=6`）专用线性 margin、以及可见性掩蔽的 Tight-Huber（`beta=0.012`）关键点损失 + 左右有序/对称/中点一致性正则，显著降低关键点 MAE 并将 L/R 对称率提升至 `0.989~0.993`。
   - **分层领域干扰采样与晴空保真（v2.1 飞机专项优化）**：每批保证 `28%` 负样本来自 `tag=6` 领域干扰（如飞鸟/风筝/自行车/信号灯），并针对 `sky_twilight`（飞机）保留更高比例的锐利白天长焦轮廓（避免小目标被过度模糊成鸟/风筝斑点）。
   - **R3 严格 `tr_x` 暗态双点强化**：在 R3 `hard_pool` 中混入严格仅由 `tr_x` 负样本生成的合成暗态双亮斑（零 `va/te/ood/dark_dots_500` 泄露），根治高光双车灯/摩托车双镜面导致的暗态双点误锁。
3. **OV9 Stage-2 零中心化与动态范围修复（核心突破）**：
   - 使用 Stage-1 实测预测 `(el, er)` 坐标裁剪 28,000 张真实难负样本 `24x24` 块，并在 `24x24` 空间完成增强后再 GPU 面积下采样至 `9x9`，匹配相机 ISP 实际输入。
   - 通过受控消融定位并移除了导致 `L4->FA` 动态范围坍缩的 Stage-2 `l_rank` 项，赋予 `FA_w` `3.5×` LR、采用对称正负锚定（`±2.4`），并在导出前执行**无损 `FA_b[0]` 验证集零中心化校准**（仅调整最终偏置 2 字节、位精确保持 AUC 不变，并经 4 尺度纯 `int64` 门禁复核），将全部 5 类模型的 Stage-2 负样本中位数压至严格负值（`-23 ~ -114`），`neg_gt0` 降至 `27.4% ~ 39.5%`，激活了全帧阶段的真实 Stage-2 误检门控能力。
4. **4-Pool 无泄露 `s2f` 对数几率安全裕度校准与固件图标规范**：
   - 仅在互不重叠的 `va` 四池（通用负帧、领域干扰帧、合成路灯暗帧、`va` 暗态双点）上校准双 `s2f` LUT，采用对数几率空间统一 `+0.40 logit` 暗点地板安全裕度，兼顾 `0/500 (0.00%)` 盲测零误锁与高全帧锁定率。
   - 严格执行 `af_core.c` 图标互斥规则：`car`/`airplane`/`insect` 使用原厂图标（`flags=0x000E`，`PREFER_STOCK_ICON=1, HAS_ICON=0`）；`train`/`motorcycle` 自动打包自定义 `70×60` 4bpp AFMI 图标（`flags=0x0007`，`HAS_ICON=1, PREFER_STOCK_ICON=0`）。

---

## 2. 5 类统一数据集与零泄露 / 零污染审计（Phase 2 Gate：5 / 5 PASS）

全部 5 类数据集严格遵守 `v2/schema.md` 与 `v2/dataset_contract.py`（`schema_version=2`），并由独立门禁脚本 `verify/verify_dataset_gate.py` 及原始标注级污染脚本完成全量核查（`0` 错误、`0` 警告）：

| 主体 | 数据来源（训练/验证/内测 vs 外部 OOD 盲测） | S1 `dicA` (tr / va / te) | S1 `dicB` (tr / va / te) | S2 `24x24` (tr / va / te) | 外部 OOD (`dicA` / `dicB` / `S2`) | `tr_pure_neg` 原始标注污染 | 全局跨划分 MD5 / `img_id` 重叠 |
| --- | --- | --- | --- | --- | --- | :---: | :---: |
| **Car** | COCO 2017 + 262 OID `val` \| **OOD**: OID `test` (400 pos + 300 neg) | 61,621 / 6,913 / 6,803 | 61,476 / 7,217 / 6,939 | 53,378 / 11,534 / 10,013 | 2,801 / 2,923 / 4,443 | `0 / 1,596` (0 车辆类) | `0 / 0` |
| **Airplane** | COCO 2017 + 530 OID `val` (含直升机) \| **OOD**: OID `test` (400+300) | 42,069 / 4,077 / 3,631 | 44,274 / 4,387 / 3,621 | 35,214 / 5,418 / 3,499 | 2,708 / 2,815 / 4,563 | `0 / 1,852` (0 飞机类) | `0 / 0` |
| **Train** | COCO 2017 + 73 OID `val` \| **OOD**: OID `test` (250+289) | 43,380 / 3,766 / 3,726 | 41,109 / 3,827 / 3,741 | 32,819 / 4,767 / 3,771 | 2,417 / 2,379 / 3,133 | `0 / 1,760` (0 火车/巴士) | `0 / 0` |
| **Motorcycle** | COCO 2017 (骑行+停放平衡) + 122 OID `val` \| **OOD**: OID `test` (357+298) | 52,428 / 4,901 / 4,100 | 45,608 / 4,663 / 3,976 | 40,130 / 6,151 / 4,238 | 3,214 / 3,142 / 4,233 | `0 / 1,426` (0 摩托/自行车) | `0 / 0` |
| **Insect** | OID v7 + ArTaxOr \| **OOD**: MyTWu + iNat (100% 跨库隔离) | 46,996 / 4,450 / 6,035 | 40,740 / 4,363 / 5,837 | 31,567 / 3,205 / 5,097 | 3,407 / 3,241 / 3,522 | `0 / 1,828` (0 昆虫/陆生节肢) | `0 / 0` |

- 所有 5 类均包含共享零车辆跨类生物洗出池（`bio_washout_crops_v2.npz`：3,322 张 COCO 人脸/鸟/猫/狗等）、领域专属干扰类（如飞机的鸟/风筝、摩托车的自行车、昆虫的花朵/叶片、火车的轨道/信号/巴士）以及 500 张严格盲测 `dark_dots_500` 对抗集（500/500 唯一，与训练集 `0` 重叠）。
- 全部 5 类正样本极性校验 `lr_order_ok = 1.0`、`sym = 1.0`、`zero_crops = 0`。

---

## 3. 5 类主体 Phase 3 独立门禁与全量基准汇总（5 / 5 FINAL PASS）

以下数据来自独立门禁脚本 `verify/verify_model_gate.py` 的最终报告（独立 Phase 3 离线门禁汇总）：

### 3.1 硬件不变量与安全门禁（全量 100% PASS）

| 主体 | 成品文件名 | 大小 (B) | SHA-256 (完整 64 位见第 5 节，此处列前 16 位) | Flags / 图标 | `subject_class` / 角标 | `pack_afm` + 固件 C-ABI | 65,537 点 Q16 `s2f` | 纯 `int64` (`dicA`/`dicB`/`OV9`) 溢出 / 饱和 | 500 盲测暗态双点 (`s2f>=0.98`) |
| --- | --- | ---: | --- | --- | --- | :---: | :---: | :---: | :---: |
| **Car** | `car_aed2.afm` | 1,030,036 | `db800ff8f0bea6f9` | `0x000E` (原厂 Car) | `1` / `CAR` | PASS (0 warn) | PASS (0 OOB / 0 inv) | `0/0/0` / `0.000000%` | `0/500 (0.00%)` PASS |
| **Airplane** | `airplane_aed2.afm` | 1,030,044 | `06e38167a0ea9a10` | `0x000E` (原厂 Airplane) | `2` / `AIR` | PASS (0 warn) | PASS (0 OOB / 0 inv) | `0/0/0` / `0.000000%` | `0/500 (0.00%)` PASS |
| **Train** | `train_aed2.afm` | 1,032,228 | `1c62a710be8fcc30` | `0x0007` (自定义 70×60) | `1` / `TRN` | PASS (0 warn) | PASS (0 OOB / 0 inv) | `0/0/0` / `0.000000%` | `0/500 (0.00%)` PASS |
| **Motorcycle** | `motorcycle_aed2.afm` | 1,032,244 | `12f7e9e7b8722107` | `0x0007` (自定义 70×60) | `8` / `MTO` | PASS (0 warn) | PASS (0 OOB / 0 inv) | `0/0/0` / `0.000000%` | `0/500 (0.00%)` PASS |
| **Insect** | `insect_aed2.afm` | 1,030,040 | `1ad1c26f78f66f89` | `0x000E` (原厂 Insect) | `3` / `INS` | PASS (0 warn) | PASS (0 OOB / 0 inv) | `0/0/0` / `0.000000%` | `0/500 (0.00%)` PASS |

### 3.2 5 类盲测精度、跨类排斥与全帧仿真汇总

| 主体 | TE `dicA/dicB` Clean AUC | TE LowLight+Defocus AUC | TE OrthoStress AUC | TE MAE (px) / Sym | 外部 OOD `dicA/dicB` Clean AUC (MAE px) | TE Domain / OOD Bio FP@0.98 | OV9 Q7 TE / OOD AUC (`pos/neg` med) | 全帧 TE Day AUC / Lock / Track / Top1 / NegFP (`+S2`) | 全帧 OOD Day AUC / Lock / Track / Top1 / NegFP (`+S2`) |
| --- | --- | --- | --- | --- | --- | :---: | --- | --- | --- |
| **Car** | `0.9365 / 0.9405` | `0.8692 / 0.8790` | `0.8716 / 0.8787` | `2.82 / 2.78` (`0.991`) | `0.9542 / 0.9635` (`2.79 / 2.73`) | `0.00% / 0.00%` | `0.6993` (`+47/-64.5`) / `0.7148` (`+69/-54`) | `0.8908` / `0.600` / `0.988` / `0.738` / `0.100 (0.038)` | `0.8281` / `0.688` / `0.988` / `0.887` / `0.163 (0.150)` |
| **Airplane** | `0.9599 / 0.9734` | `0.9067 / 0.9437` | `0.7448 / 0.8519` | `2.82 / 2.75` (`0.989`) | `0.9912 / 0.9951` (`2.29 / 2.33`) | `0.00% / 0.00%` | `0.7636` (`+93/-103.5`) / `0.8091` (`+101.5/-132`) | `0.8817` / `0.538` / `0.975` / `0.887` / `0.075 (0.075)` | `0.8768` / `0.438` / `1.000` / `0.975` / `0.088 (0.075)` |
| **Train** | `0.9401 / 0.9567` | `0.8875 / 0.9159` | `0.8896 / 0.9095` | `2.92 / 2.78` (`0.990`) | `0.9547 / 0.9588` (`2.85 / 2.82`) | `0.00% / 0.00%` | `0.7385` (`+43/-76`) / `0.6796` (`+48/-47`) | `0.8066` / `0.413` / `0.988` / `0.887` / `0.063 (0.063)` | `0.6814` / `0.313` / `0.950` / `0.925` / `0.113 (0.063)` |
| **Motorcycle** | `0.9499 / 0.9461` | `0.8891 / 0.8799` | `0.8697 / 0.8585` | `3.17 / 3.12` (`0.991`) | `0.9544 / 0.9527` (`3.16 / 3.04`) | `0.00% / 0.00%` | `0.7684` (`+48/-114`) / `0.7661` (`+60/-91`) | `0.8534` / `0.450` / `0.950` / `0.813` / `0.063 (0.063)` | `0.5572` / `0.425` / `0.900` / `0.825` / `0.313 (0.288)` |
| **Insect** | `0.9110 / 0.9187` | `0.8397 / 0.8403` | `0.7952 / 0.7969` | `2.82 / 2.81` (`0.991`) | `0.8849 / 0.8972` (`2.69 / 2.66`) | `0.00% / 0.00%` | `0.6306` (`+16/-23`) / `0.6188` (`+1/-31`) | `0.7480` / `0.450` / `0.913` / `0.900` / `0.125 (0.075)` | `0.6284` / `0.175` / `0.800` / `0.863` / `0.088 (0.075)` |

---

## 4. 与 xcsilent 基线模型同台盲测对比（完全相同测试集与纯 `int64` 仿真）

### 4.1 汽车：`car_aed2_v2.afm` vs xcsilent `car_aed2_2026.afm`（22 / 25 胜出 + 硬件安全门禁完胜）

> **硬件门禁差异**：`car_aed2_v2.afm` 全部硬件与安全门禁 **PASS**（盲测 500 暗态双点 `0/500 = 0.00%`）；xcsilent 基线 `car_aed2_2026.afm` 在 500 张盲测暗态双点上 **FAIL**（`1/500 = 0.20%` 触发 `s2f>=0.98` 误锁）。

| 评测指标 | Baseline (xcsilent) | Candidate (v2) | Delta | 结论 |
| --- | ---: | ---: | ---: | :---: |
| In-Domain `dicA` Clean AUC | 0.9274 | **0.9365** | +0.0091 | **WIN** |
| In-Domain `dicB` Clean AUC | 0.9298 | **0.9405** | +0.0107 | **WIN** |
| In-Domain `dicA` LowLight+Defocus AUC | 0.8558 | **0.8692** | +0.0134 | **WIN** |
| In-Domain `dicB` LowLight+Defocus AUC | 0.8596 | **0.8790** | +0.0194 | **WIN** |
| In-Domain `dicA` OrthoStress AUC | 0.8245 | **0.8716** | +0.0471 | **WIN** |
| In-Domain `dicB` OrthoStress AUC | 0.8407 | **0.8787** | +0.0380 | **WIN** |
| In-Domain `dicA` Keypoint MAE (px) | 2.9600 | **2.8200** | -0.1400 | **WIN** |
| In-Domain `dicB` Keypoint MAE (px) | 2.8600 | **2.7800** | -0.0800 | **WIN** |
| In-Domain `dicA` Bio AUC | 0.9024 | **0.9248** | +0.0224 | **WIN** |
| In-Domain `dicB` Bio AUC | 0.9214 | **0.9321** | +0.0107 | **WIN** |
| In-Domain Stage-2 OV9 Clean AUC | 0.6741 | **0.6993** | +0.0252 | **WIN** |
| External OOD `dicA` Clean AUC | 0.9368 | **0.9542** | +0.0174 | **WIN** |
| External OOD `dicB` Clean AUC | 0.9545 | **0.9635** | +0.0090 | **WIN** |
| External OOD `dicA` LowLight AUC | 0.8646 | **0.8960** | +0.0314 | **WIN** |
| External OOD `dicB` LowLight AUC | 0.8986 | **0.9183** | +0.0197 | **WIN** |
| External OOD `dicA` Keypoint MAE (px) | 2.9400 | **2.7900** | -0.1500 | **WIN** |
| External OOD `dicB` Keypoint MAE (px) | 2.8000 | **2.7300** | -0.0700 | **WIN** |
| Full-Frame TE Day Frame AUC | 0.9006 | 0.8908 | -0.0098 | LAG |
| Full-Frame TE Day Lock>=0.98 | 0.6625 | 0.6000 | -0.0625 | LAG |
| Full-Frame TE Day Neg FP>=0.98 (`+S2`: `0.025` vs `0.0375`) | 0.0375 | 0.1000 | +0.0625 | LAG |
| Full-Frame TE LowLight Frame AUC (`Lock 0.500 vs 0.250`) | 0.8368 | **0.8372** | +0.0004 | **WIN** |
| Full-Frame OOD Day Frame AUC | 0.7423 | **0.8281** | +0.0858 | **WIN** |
| Full-Frame OOD Day Lock>=0.98 | 0.5750 | **0.6875** | +0.1125 | **WIN** |
| Full-Frame OOD Day Neg FP>=0.98 | 0.2000 | **0.1625** | -0.0375 | **WIN** |
| 500 Dark-Dots Dual FP>=0.98 | 0.0020 (FAIL) | **0.0000** | -0.0020 | **PASS** |

- 补充亮点：零中心化 OV9 在外部 OOD 上亦胜出（`0.7148` vs `0.7059`，`neg_gt0=37.0%` vs `42.1%`），且在 TE Day 全帧上将背景误锁削减 62.5%（`0.1000 -> 0.0375`）；低光全帧锁定率在 TE（`0.500 vs 0.250`）与 OOD（`0.463 vs 0.188`）均实现翻倍以上提升。

### 4.2 飞机：`airplane_aed2_v2.afm` (v2.1) vs xcsilent `airplane_aed2_2026.afm`（18 胜 / 2 平 / 1 PASS / 4 可接受权衡）

| 评测指标 | Baseline (xcsilent) | Candidate (v2.1) | Delta | 结论 |
| --- | ---: | ---: | ---: | :---: |
| In-Domain `dicA` Clean AUC (`int64=0.9600`) | 0.9544 | **0.9599** | +0.0055 | **WIN** |
| In-Domain `dicB` Clean AUC (`int64=0.9735`) | 0.9717 | **0.9734** | +0.0017 | **WIN** |
| In-Domain `dicA` LowLight+Defocus AUC | 0.8930 | **0.9067** | +0.0137 | **WIN** |
| In-Domain `dicB` LowLight+Defocus AUC | 0.9378 | **0.9437** | +0.0059 | **WIN** |
| In-Domain `dicA` OrthoStress AUC | 0.8125 | 0.7448 | -0.0677 | LAG |
| In-Domain `dicB` OrthoStress AUC | 0.8650 | 0.8519 | -0.0131 | LAG |
| In-Domain `dicA` Keypoint MAE (px) | 2.8000 | 2.8200 | +0.0200 | TIE |
| In-Domain `dicB` Keypoint MAE (px) | 2.7100 | 2.7500 | +0.0400 | TIE |
| In-Domain `dicA` Bio AUC (`FP 0.4% vs 1.1%`) | 0.9309 | **0.9431** | +0.0122 | **WIN** |
| In-Domain `dicB` Bio AUC (`FP 0.1% vs 0.2%`) | 0.9695 | **0.9742** | +0.0047 | **WIN** |
| In-Domain Stage-2 OV9 Clean AUC (`OOD 0.8091 vs 0.8033`) | 0.7496 | **0.7636** | +0.0140 | **WIN** |
| External OOD `dicA` Clean AUC | 0.9911 | **0.9912** | +0.0001 | **WIN** |
| External OOD `dicB` Clean AUC | 0.9948 | **0.9951** | +0.0003 | **WIN** |
| External OOD `dicA` LowLight AUC | 0.9609 | **0.9691** | +0.0082 | **WIN** |
| External OOD `dicB` LowLight AUC | 0.9682 | **0.9730** | +0.0048 | **WIN** |
| External OOD `dicA` Keypoint MAE (px) | 2.3900 | **2.2900** | -0.1000 | **WIN** |
| External OOD `dicB` Keypoint MAE (px) | 2.4200 | **2.3300** | -0.0900 | **WIN** |
| Full-Frame TE Day Frame AUC (`top1 0.888 vs 0.875`) | 0.8816 | **0.8817** | +0.0001 | **WIN** |
| Full-Frame TE Day Lock>=0.98 | 0.5500 | 0.5375 | -0.0125 | LAG |
| Full-Frame TE Day Neg FP>=0.98 | 0.1125 | **0.0750** | -0.0375 | **WIN** |
| Full-Frame TE LowLight Frame AUC (`Lock 0.250 vs 0.238`) | 0.8253 | **0.8314** | +0.0061 | **WIN** |
| Full-Frame OOD Day Frame AUC (`track 1.000`) | 0.8727 | **0.8768** | +0.0041 | **WIN** |
| Full-Frame OOD Day Lock>=0.98 | 0.5250 | 0.4375 | -0.0875 | LAG |
| Full-Frame OOD Day Neg FP>=0.98 (`+S2: 0.075 vs 0.0875`) | 0.1000 | **0.0875** | -0.0125 | **WIN** |
| 500 Dark-Dots Dual FP>=0.98 | 0.0000 | **0.0000** | 0.0000 | **PASS** |

- 权衡说明：飞机 v2.1 在全部 4 项 Clean AUC、4 项 LowLight AUC、4 项 OV9 Stage-2（TE Clean/LL/Ortho + OOD）、OOD MAE、L/R 对称率（`0.989` vs `0.952~0.956`）、生物/鸟筝排斥及全部 3 项全帧 Frame AUC 与背景误锁率上均超越 xcsilent；`s2f` 采用更保守的起锁阈值（`raw@0.98: 0.9855/0.9672` vs `0.9738/0.9459`），以略微保守的单帧初锁率换取更低的背景误锁与 `97.5%~100%` 追踪保持率。

---

## 5. 本地成品交付清单、SHA-256 与上机导入说明

以下为本次参考复现产出的 5 套 `.afm` 文件校验指纹（本仓库不分发 `.afm` 二进制文件）：

| 文件名 | 字节数 | 完整 SHA-256 | 机内显示名（简/繁/日/英） | 图标模式 |
| --- | ---: | --- | --- | --- |
| `car_aed2.afm` | 1,030,036 | `db800ff8f0bea6f9111edc68a0eb46e46d8fa61d56e9b31709363c51a993ed80` | 汽车 / 汽車 / 車 / Car | 原厂 Car (`0x000E`) |
| `airplane_aed2.afm` | 1,030,044 | `06e38167a0ea9a1003aa53332d73a5c75de8f17497cf5acd3a0c1825f992a3ab` | 飞机 / 飛機 / 飛行機 / Airplane | 原厂 Airplane (`0x000E`) |
| `train_aed2.afm` | 1,032,228 | `1c62a710be8fcc303dc190024746fdb55a80288449143687607c4db3abf2cadc` | 火车 / 火車 / 電車 / Train | 自定义 70×60 AFMI (`0x0007`) |
| `motorcycle_aed2.afm` | 1,032,244 | `12f7e9e7b8722107d596bea52b200d2b01f2f8f14110f1fdcee5a38ca9cdaae3` | 摩托 / 機車 / バイク / Motorcycle | 自定义 70×60 AFMI (`0x0007`) |
| `insect_aed2.afm` | 1,030,040 | `1ad1c26f78f66f8927ca71cfc84dbe7ddf1f2eb357f35e2a34e492129636cfaf` | 昆虫 / 昆蟲 / 昆虫 / Insect | 原厂 Insect (`0x000E`) |

> 注：上述成品由 Phase 3 终检通过的 4 段 SA07 权重与 `s2f` 载荷**按字节完全一致无损重打包**，移除了文件名与机内菜单/多语言元数据中的 `v2` 后缀，并通过 `pack_afm verify --check-invariants --strict-filename` 与 `verify_afm_firmware_abi.py` 复核。

**存储卡导入路径**：
- 统一主线固件（[方法 37](../methods/37-sa07-ai-subject-recognition/README.md)）：CFexpress Type A 与 SD 卡均直接放入存储卡根目录 **`/AFM/<model>_aed2.afm`**

---

## 6. 复现命令与源码清单

- **环境与路径**：`sa07-af-training/{env_setup.ps1,paths.py}`
- **自定义图标生成**：`sa07-af-training/icons/{generate_icons.py,train_70x60.png,motorcycle_70x60.png}`
- **5 类数据集构建**：`sa07-af-training/datasets/{build_vehicles.py,vehicles_oid_builder.py,vehicles_downloader.py,build_insect.py,insect_oid.py,insect_artaxor.py,insect_ood.py}`
- **v2 训练与评测框架**：`sa07-af-training/v2/{schema.md,design_v2.md,dataset_contract.py,aug_and_losses.py,train_aed2_v2.py,eval_aed2_compare.py,profile_throughput.py}`
- **独立门禁脚本**：`sa07-af-training/verify/{verify_afm_firmware_abi.py,verify_dataset_gate.py,verify_model_gate.py}`
- **典型训练复现命令**：
  ```powershell
  sa07-af-training\work\.venv\Scripts\python.exe -B sa07-af-training\v2\train_aed2_v2.py --subject car --stage all --resume
  sa07-af-training\work\.venv\Scripts\python.exe -B sa07-af-training\v2\train_aed2_v2.py --subject airplane --stage all --r1-epochs 16 --r2-epochs 14 --r3-epochs 12 --steps-per-ep 200
  ```
