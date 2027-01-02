# Sony ILCE-7M4 (v6.02) SA07 AF 识别神经网络离线训练与校验工具链

本目录存放 SA07 机内 AF 字典解包/回包、硬件精确 QAT 训练与 bit-exact `int64` 验包源码；全部大体积运行态目录（`.venv/`、`data/`、`exports/`）保留在受 `.gitignore` 忽略的 `build/af_trainer/`（可通过环境变量 `SA07_AF_WORK_ROOT` 覆盖），官方提取字典严格只读。

> **完整机内算法、v1 训练方法论、避坑复盘与插件打包知识库**：见 [xcsilent/a7iv-video-extensions `sa07-af-training-guide.md`](https://github.com/xcsilent/a7iv-video-extensions/blob/main/docs/technical/sa07-af-training-guide.md)（[English](https://github.com/xcsilent/a7iv-video-extensions/blob/main/docs/technical/en/sa07-af-training-guide.md)）。

## 目录结构

| 路径 | 职责 |
| :--- | :--- |
| `paths.py` | 按 `__file__` 推导仓库根目录、worktree 主仓路径、`build/af_trainer/` 与只读官方 `sabin/` 路径 |
| `sa07/codec.py` | 全 9 份官方字典（`AED2` 2×84+15 张量+`T2/T3/T4`、`s2f`、`BED` 76+15 张量、`PDN`、`FDN`）0 字节无损解包与回包 |
| `sa07/aed2_stage1.py` | **主力**：`SA_AED2_SA07` Stage-1（`OV1..OV8` 28 层 `HardSwish` + 逐通道 `T3` SE + 9 头）硬件精确 QAT 模型、纯 `int64` 零溢出/零饱和参考与 ARM `0x265CB8` `s2f` 标定器 |
| `sa07/bed_stage1.py` | 轻量：`SA_BED__SA07` Stage-1（`OV1..OV7` 28 层 `LeakyReLU` + 5 头）硬件精确 QAT 模型与纯 `int64` 参考 |
| `sa07/stress.py` | 硬件精确 `int16/int32` 与整数右移 STE、正交物理退化评测（泊松噪声/圆盘散焦/JPEG/暗角）及 GPU 训练增广 |
| `datasets/fetch_aed2_car_2026.py` | **主力**：`AED2` 双视角（`dicA` 正后/3/4、`dicB` 侧面/3/4）+ 生物洗权三路零泄漏 NPZ 构建（含 MD5 去重） |
| `datasets/fetch_bed_car_2026.py` | 下载 COCO 车辆/纯无车基础池（`AED2` 复用）+ 构建 `BED` 三路 Stage-1/2 NPZ |
| `datasets/` 其余脚本 | LaPa / COCO / WIDER / CUB / AP-10K 数据拉取与清单下载 |
| `train/sa07_aed2_car_2026.py` | **主力**：`SA_AED2_SA07 v1` 双字典 + 3 轮持久化纯无目标滑窗难负挖掘 + 反捷径夜间加固 + 单侧遮挡解耦 + `OV9` Q7 + Split-Pool `s2f` 标定 + 5 套件 `int64` 零饱和门禁 |
| `train/sa07_bed_car_2026.py` | 轻量：`SA_BED__SA07` 单字典两轮挖掘汽车追焦 QAT + `OV8` Q11 + 全图仿真 |
| `train/sa07_stage2_2026.py` | 共享 `OV8`（`BED`, Q11）与 `OV9`（`AED2`, Q7）Stage-2 硬件精确模块 `TrueSA07Stage2` |
| `train/sa07_pdn_local.py` / `sa07_pdn_2026.py` / `sa07_fdn_2026.py` | 人像 `PDN`（人眼）与 `FDN Front/Side`（正/侧人脸）v3 硬件精确 QAT 训练 |
| `train/sa07_aed2_s2f_cal.py` | 独立实验性 S2F LUT 标定辅助脚本（生产标定已集成至 `sa07_aed2_car_2026.py --recalibrate-s2f`） |
| `verify_2026_exports.py` | 全量 `locked_test` bit-exact `int64` 硬阈值、上尾分位、跨尺度、极端饱和与 `D1..D5` 盲测门禁 |
| `../af_plugin/pack_afm.py` | **`AFM1 v1` 插件容器打包与 SA07 硬件不变量验包**（支持 `aed2/bed/human_pdn/human_trio`、原生图标、多语言 `AFML`、`AFMX`） |
| `setup_env.ps1` / `requirements.txt` | 在 `build/af_trainer/.venv` 初始化 PyTorch CUDA 与训练依赖 |

## 当前状态（2026-12-30）

- **`SA_AED2_SA07 v1` 双字典汽车模型（主力推荐，已打包 `.afm v1`）**：
  - 全链路完成两次独立对抗性复核并关闭全部 P0/P1/P2 问题：`dicA` 盲测 `AUC = 0.9533`（夜+散焦 `0.8830`，`MAE = 3.10 px`）、`dicB` 盲测 `AUC = 0.9455`（夜+散焦 `0.8856`，`MAE = 2.95 px`）、`lrOK = 1.0000`、500 暗双点 `s2f` 误锁 `0.0%`、`OV9` Q7 盲测 `+68/-54`（夜 `+26/-79`）、5 套件纯 `int64` 零溢出与 `0.000000%` 饱和。
  - 已通过 `pack_afm.py` 打包为 `build/af_trainer/exports/car_aed2_2026.afm`（`1,029,916 B`，绑定索尼原生 `70×60` 汽车图标与中/英/日名称），通过 `--check-invariants --strict-filename` 验包。
- **`SA_BED__SA07` 单字典汽车模型（轻量方案，已真机实证）**：
  - `bed_dic1_car_2026_qat.bin` + `bed_dic2_car_2026_qat.bin` 盲测 `AUC = 0.9712`、`MAE = 2.65 px`、全 35 层 `int64` 零饱和，已在 ILCE-7M4 真机鸟类识别槽位实拍锁定与跟焦汽车。
- **人像三件套（待单点调优，未合入 `main`）**：
  - `pdn` / `fdn_front` / `fdn_side` 离线盲测通过，首次真机同时挂载可正常锁脸但体感劣于原厂 6.02；待单模型隔离排查。

## 常用命令（仓库根目录执行）

```powershell
# 1. 初始化虚拟环境与校验 9 份官方字典 0 字节无损回环
.\tools\sa07_af\setup_env.ps1
.\build\af_trainer\.venv\Scripts\python.exe tools\sa07_af\sa07\codec.py --verify-all

# 2. 主力路线：准备 AED2 双视角汽车数据集并执行 v1 全流程训练（支持 --stage dicA/dicB/finish 或 --recalibrate-s2f）
.\build\af_trainer\.venv\Scripts\python.exe tools\sa07_af\datasets\fetch_bed_car_2026.py download --n-car 3800 --n-truck 700 --n-neg 1500 --workers 32
.\build\af_trainer\.venv\Scripts\python.exe tools\sa07_af\datasets\fetch_aed2_car_2026.py
.\build\af_trainer\.venv\Scripts\python.exe tools\sa07_af\train\sa07_aed2_car_2026.py --r1-epochs 12 --r2-epochs 10 --r3-epochs 8 --s2-epochs 36 --batch-size 256 --lr 0.0045

# 3. 打包为插件 .afm v1 容器并强制硬件不变量验包（输出至 SD 卡 PRIVATE/SONY/PRO/AF/）
python -B tools/af_plugin/pack_afm.py pack --slot aed2 --aed2-dic1 build/af_trainer/exports/aed2_dic1_car_2026_qat.bin --aed2-dic2 build/af_trainer/exports/aed2_dic2_car_2026_qat.bin --aed2-dica-s2f build/af_trainer/exports/aed2_dica_s2f_car_2026.bin --aed2-dicb-s2f build/af_trainer/exports/aed2_dicb_s2f_car_2026.bin --name "Car" --desc "Detects cars and vehicles (AED2 v1)." --badge "CAR" --author "SilentX" --model-ver "1.0" --subject-class car_train --prefer-stock-icon --name-sc "汽车" --desc-sc "检测汽车与车辆目标（AED2 v1 双字典）。" --name-tc "汽車" --desc-tc "偵測汽車與車輛目標（AED2 v1 雙字典）。" --name-ja "車" --desc-ja "自動車・車両を検出します（AED2 v1）。" --ext-note "SA_AED2_SA07 v1 car dual-dict + Q7 OV9 + split-pool s2f" --ext-metrics "dicA_AUC=0.9533 dicB_AUC=0.9455 night_AUC=0.8830/0.8856 MAE=3.10/2.95px int64_sat=0" --out build/af_trainer/exports/car_aed2_2026.afm --manifest build/af_trainer/exports/car_aed2_2026.afm.json
python -B tools/af_plugin/pack_afm.py verify build/af_trainer/exports/car_aed2_2026.afm --check-invariants --strict-filename

# 4. 轻量 BED 单字典汽车路线
.\build\af_trainer\.venv\Scripts\python.exe tools\sa07_af\datasets\fetch_bed_car_2026.py prepare
.\build\af_trainer\.venv\Scripts\python.exe tools\sa07_af\train\sa07_bed_car_2026.py --r1-epochs 22 --r2-epochs 10 --s1-batch 128 --s1-lr 0.010 --s2-epochs 36 --s2-batch 256 --s2-lr 0.005 --sim-frames 50
```
