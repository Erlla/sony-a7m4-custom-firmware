# SA07 自定义 AI 主体对焦模型训练方法（SA_AED2_SA07 v2）

[English](README.en.md) · [算法设计与改进](v2/design_v2.md) · [数据集契约](v2/schema.md) · [5 类重训与对比报告](EVALUATION.md) · [方法 37 机身插件说明](../methods/37-sa07-ai-subject-recognition/README.md)

面向 Sony ILCE-7M4（Ver. 6.02 基线 + [方法 37](../methods/37-sa07-ai-subject-recognition/README.md) `libaf.so` 插件）的 **SA07 硬件字典离线 QAT 训练、纯 `int64` 位精确验证与 `.afm` 打包工具链**。基于 [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0，[训练指南](https://github.com/xcsilent/a7iv-video-extensions/blob/main/docs/technical/sa07-af-training-guide.md)）的 `SA_AED2_SA07` 双字典架构与编解码器进一步改进，已完成 **汽车、飞机、火车、摩托、昆虫** 5 类主体模型的端到端复现与离线对比验收。

> [!IMPORTANT]
> **不包含专有资产与模型权重**：本目录仅公开开源训练脚本、数据构建器、定制图标生成脚本与独立验证门禁。索尼官方 Ver. 6.02 `nflasha15/sabin/` 字典须由使用者从自有固件备份中只读提取；训练数据集由脚本从公开数据集（COCO 2017、Open Images V7、ArTaxOr、iNaturalist 等）自行拉取；离线纯 `int64` 仿真与盲测通过不等同于实机上机验收。

---

## 1. 相比上游 v1 的核心改进（`v2/`）

完整消融与设计细节见 [v2/design_v2.md](v2/design_v2.md)，离线评测与 xcsilent 公开汽车/飞机模型同测对比见 [EVALUATION.md](EVALUATION.md)：

1. **硬件定点不变量全链路守护**：严格遵守 `int16` 权重/激活、`int32` MAC 零溢出、全层纯 `int64` `0.000000%` 钳位饱和、`HardSwish` 绝不对 `clamp` 套 STE、观测者左先右后极性（`H3=[elx,ely,erx,ery]` 且水平翻转同步互换 `(el,H1) <-> (er,H2)`）、`dicB` 合法复用 `dicA` Q12 表与 `OV9` `Q7=128` 标度。
2. **仅参数 `ModelEMA` + 复合排序/几何损失**：仅平均浮点权重而不改动整型 `T3` 移位 buffer；结合非对称 Focal-BCE、Top-K ROC-AUC 代理损失、峰值-错位对比、单侧遮挡解耦、`tag=4` 生物洗出与 `tag=6` 领域干扰专用线性 margin 及紧致 Huber + 对称/有序正则。
3. **分层领域干扰采样与晴空保真**：每批保证 `28%` 领域困难负样本（飞鸟/风筝、铁轨/信号灯、自行车、花朵/枝叶），针对高空长焦飞机保留锐利白天轮廓，并将 R3 严格 `tr_x` 合成暗态双亮斑纳入难负池。
4. **零中心化 `OV9 Q7` Stage-2 精修**：使用 Stage-1 实测预测 `(el, er)` 裁切 28,000 张真实难负 `24×24` 块，移除导致 `L4->FA` 动态范围塌缩的 Stage-2 排序项，并在导出前做无损验证集 `FA_b[0]` 零点居中校准（保持 AUC 位精确不变，使负样本中位值稳定落至 `-23 ~ -114`，显著提升全帧误检过滤）。
5. **4 池无泄漏 Logit 安全裕度 `s2f` 标定**：完全隔离盲测 `dark_dots_500.npz`，全部 5 类达成 `0/500 (0.00%)` 暗态双点误锁与 `65,537` 点 Q16 单调非降。
6. **固件图标互斥防呆与定制 70×60 AFMI 图标**：严格遵守 [af_core.c](../native/sa07-ai-subject-recognition/src/af_core.c) 的 `HAS_ICON` / `PREFER_STOCK_ICON` 互斥规则，内置 [icons/generate_icons.py](icons/generate_icons.py) 生成火车与摩托高对比度 `70×60` 轮廓图标。

---

## 2. 目录结构

| 路径 | 职责 |
| :--- | :--- |
| `env_setup.ps1` / `paths.py` | 一键初始化 CUDA Python 虚拟环境（支持 Blackwell `sm_120` / `cu128`）与统一路径解析（默认运行目录 `sa07-af-training/work/`，可通过 `SA07_AF_WORK_ROOT` 覆盖） |
| `v2/schema.md` / `v2/dataset_contract.py` | 5 类统一零泄漏数据集契约、几何三锚点/双字典长宽比分工与跨阶段 MD5/`img_id` 校验器 |
| `v2/aug_and_losses.py` | `ModelEMA`、ISP Y 通道增广、反捷径暗斑、复合损失与 11/24 模式极端抗饱和压力库 |
| `v2/train_aed2_v2.py` | 统一断点续训 5 类 `SA_AED2_SA07 v2` QAT 训练器（支持 `--stage dicA\|dicB\|stage2\|s2f\|pack\|all`） |
| `v2/eval_aed2_compare.py` | 统一纯 `int64` + GPU 横向同测脚本（支持将新 `.afm` 与基线 `.afm` 在相同域内/外部 OOD 盲测集逐项对比） |
| `datasets/build_vehicles.py` 等 | 汽车、飞机、火车、摩托四类 COCO 2017 + Open Images V7（含独立外部 OOD 盲测集与共享生物洗出池）构建器 |
| `datasets/build_insect.py` 等 | 昆虫类 Open Images V7 + ArTaxOr 6 目微距 + iNaturalist/MyTWu 独立 OOD 与花草纯负干扰池构建器 |
| `icons/` | 火车与摩托 `70×60` 透明 PNG 图标与 8× 超采样生成脚本 |
| `verify/` | 独立三阶段门禁：`verify_afm_firmware_abi.py`（固件 C-ABI）、`verify_dataset_gate.py`（零泄漏）、`verify_model_gate.py`（纯 `int64` 与全帧盲测） |
| `upstream/` | 固定版本的 [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0 `9afeaf8b`）编解码器、`pack_afm.py` 与上游参考，完整保留 [LICENSE](upstream/LICENSE) 与 [NOTICE](upstream/NOTICE) |

---

## 3. 端到端复现步骤（在仓库根目录运行）

### 第 1 步：初始化 CUDA 环境并验证官方 9 字典无损回环

先将从自有 Sony ILCE-7M4 Ver. 6.02 备份中只读提取的 `nflasha15/sabin/` 放入 `sa07-af-training/work/official_sabin/`（或通过环境变量 `SA07_OFFICIAL_SABIN_DIR` 指定）：

```powershell
.\sa07-af-training\env_setup.ps1
.\sa07-af-training\work\.venv\Scripts\python.exe -B sa07-af-training\upstream\src\sa07_af\sa07\codec.py --verify-all
```

### 第 2 步：拉取并构建零泄漏数据集 + 独立数据集门禁校验

```powershell
$py = ".\sa07-af-training\work\.venv\Scripts\python.exe"

# 1) 共享跨类生物洗出池 + 车辆四类（car / airplane / train / motorcycle）与独立 OID OOD 盲测集
& $py -B sa07-af-training\datasets\build_vehicles.py all --subjects car airplane train motorcycle

# 2) 昆虫类（Open Images V7 + ArTaxOr + iNaturalist/MyTWu 独立 OOD + 花草干扰池）
& $py -B sa07-af-training\datasets\insect_oid.py --workers 24
& $py -B sa07-af-training\datasets\insect_artaxor.py --train-per-order 200 --val-per-order 40 --workers 12
& $py -B sa07-af-training\datasets\insect_ood.py --max-inat 240 --workers 12
& $py -B sa07-af-training\datasets\build_insect.py

# 3) 独立 Phase 2 零泄漏与极性校验（可按类别逐一执行）
& $py -B sa07-af-training\verify\verify_dataset_gate.py --subject car
```

### 第 3 步：执行 `SA_AED2_SA07 v2` QAT 训练与自动 `.afm` 打包

```powershell
# 常规主体（car / train / motorcycle）
& $py -B sa07-af-training\v2\train_aed2_v2.py --subject car --stage all --resume

# 飞机推荐超参（强化晴空轮廓与飞鸟/风筝干扰抑制）
& $py -B sa07-af-training\v2\train_aed2_v2.py --subject airplane --stage all --r1-epochs 16 --r2-epochs 14 --r3-epochs 12 --steps-per-ep 200

# 昆虫推荐超参（适配紧凑正样本规模，防过拟合）
& $py -B sa07-af-training\v2\train_aed2_v2.py --subject insect --stage all --r1-epochs 12 --r2-epochs 10 --r3-epochs 8 --s2-epochs 36
```

生成的 `<subject>_aed2.afm` 默认输出至 `sa07-af-training/work/exports/aed2_<subject>_v2/`（机内菜单干净显示为 `汽车 / 飞机 / 火车 / 摩托 / 昆虫`，不带 `v2` 后缀）。

### 第 4 步：独立硬件门禁验收与横向同测对比

```powershell
# 1) 独立固件 C-ABI 与容器不变量校验
& $py -B sa07-af-training\upstream\src\af_plugin\pack_afm.py verify sa07-af-training\work\exports\aed2_car_v2\car_aed2.afm --check-invariants --strict-filename
& $py -B sa07-af-training\verify\verify_afm_firmware_abi.py sa07-af-training\work\exports\aed2_car_v2\car_aed2.afm

# 2) 全量纯 int64 零饱和、65,537 点 s2f、500 暗双点与外部 OOD 同测对比
& $py -B sa07-af-training\verify\verify_model_gate.py `
  --afm sa07-af-training\work\exports\aed2_car_v2\car_aed2.afm `
  --baseline sa07-af-training\work\baseline_models\car_aed2_2026.afm `
  --subject car `
  --json-out sa07-af-training\work\reports\phase3_car.json `
  --md-out sa07-af-training\work\reports\phase3_car.md
```

### 第 5 步：机内导入使用

按 [方法 37 使用说明](../methods/37-sa07-ai-subject-recognition/README.md#使用方式)，将通过验收的 `<subject>_aed2.afm` 拷贝至存储卡根目录 **`/AFM/`**（CFexpress Type A 与 SD 卡通用），在机身 **`MENU → 对焦 → 人脸/眼部AF → 管理识别模型`** 导入后即可切换使用。

---

## 4. 5 类离线评测结果速览

完整数据与逐项对比表见 [EVALUATION.md](EVALUATION.md)：

- **全部 5 类硬件安全门禁 100% PASS**：`0` 次 `int32` 溢出、全层纯 `int64` **`0.000000%` 饱和**、500 盲测暗态双点 **`0/500 (0.00%)`**、`65,537` 点 Q16 `s2f` 严格单调。
- **汽车 vs xcsilent `car_aed2_2026.afm`**：**22 / 25 项胜出**（域内 `0.9365/0.9405` vs `0.9274/0.9298`；外部 OOD `0.9542/0.9635` vs `0.9368/0.9545`；OV9 `0.6993/0.7148` vs `0.6741/0.7059`；OOD 整帧日间 AUC `+0.0858`；500 暗双点 `0/500` vs 基线 `1/500`）。
- **飞机 vs xcsilent `airplane_aed2_2026.afm`**：**18 胜 / 2 平 / 1 PASS**（全部 4 项 Clean AUC、4 项 LowLight AUC、4 项 OV9 Stage-2、OOD MAE 及全帧 Frame AUC 与背景误锁率全面胜出）。
- **火车 / 摩托 / 昆虫**：域内与外部 OOD Clean AUC 分别达到 `0.940–0.959`（火车）、`0.946–0.954`（摩托）、`0.885–0.919`（昆虫），各自专属域干扰（铁轨信号灯 / 自行车 / 花草枝叶）在 `s2f >= 0.98` 下域内误锁率均为 **`0.00%`**。

---

## 5. 致谢与许可

- 本目录新增原创训练框架、数据构建器、定制图标生成脚本与独立门禁采用仓库根目录 [GNU GPLv3（GPL-3.0-only）](../LICENSE)。
- `upstream/` 保留自 [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions)（Apache-2.0，提交 `9afeaf8b`），完整保留 [upstream/LICENSE](upstream/LICENSE) 与 [upstream/NOTICE](upstream/NOTICE) 及第三方说明（见 [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)）。
