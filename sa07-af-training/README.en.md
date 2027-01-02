# SA07 Custom AI Subject AF Model Training (`SA_AED2_SA07 v2`)

[中文](README.md) · [v2 Design & Improvements](v2/design_v2.md) · [Dataset Contract](v2/schema.md) · [5-Subject Benchmark & Comparison (Chinese)](EVALUATION.md) · [Method 37 Camera Plugin](../methods/37-sa07-ai-subject-recognition/README.en.md)

Offline fixed-point QAT training, bit-exact `int64` hardware verification, and `.afm` packaging toolchain for Sony ILCE-7M4 (Ver. 6.02 baseline + [Method 37](../methods/37-sa07-ai-subject-recognition/README.en.md) `libaf.so` plugin). Built upon the `SA_AED2_SA07` dual-dictionary codec and architecture from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (Apache-2.0, [upstream training guide](https://github.com/xcsilent/a7iv-video-extensions/blob/main/docs/technical/en/sa07-af-training-guide.md)), extending it into a unified 5-subject v2 training & benchmarking pipeline validated across **Car, Airplane, Train, Motorcycle, and Insect**.

> [!IMPORTANT]
> **No proprietary assets or model weights are included**: this directory contains open-source training scripts, dataset builders, custom icon generators, and independent verification gates only. Users must supply their own read-only Sony ILCE-7M4 Ver. 6.02 `nflasha15/sabin/` dictionaries and download public datasets (COCO 2017, Open Images V7, ArTaxOr, iNaturalist) locally. Passing offline bit-exact `int64` simulation and blind benchmarks is not a substitute for on-camera acceptance testing.

---

## 1. Key Upgrades Over Upstream v1 (`v2/`)

Full engineering audit and ablation notes are in [v2/design_v2.md](v2/design_v2.md); full 5-subject results and head-to-head comparisons against xcsilent's published Car & Airplane models are in [EVALUATION.md](EVALUATION.md):

1. **Strict SA07 Hardware Fixed-Point Invariants**: `int16` weights/activations, zero `int32` MAC overflows, `0.000000%` pure `int64` intermediate clamp saturation, no STE on `HardSwish` `clamp`, verified viewer-space left-before-right polarity (`H3=[elx,ely,erx,ery]`, synchronized `(el,H1) <-> (er,H2)` horizontal flips), `dicB` legally reusing `dicA` Q12 tables, and `OV9` locked to `Q7=128`.
2. **Parameter-Only `ModelEMA` & Composite Ranking/Geometry Losses**: averages floating-point weights without touching integer `T3` shift buffers; combines asymmetric Focal-BCE, Top-K ROC-AUC surrogate, peak-vs-misaligned contrast, single-side occlusion decoupling, dedicated `tag=4` biological washout & `tag=6` domain-distractor margins, and Tight-Huber + symmetry/order regularizers.
3. **Stratified Domain-Distractor Sampling & Crisp Sky Preservation**: guarantees `28%` domain hard negatives per batch (birds/kites, rail signals, bicycles, flowers/foliage), preserves crisp daytime silhouettes for small telephoto aircraft, and injects strictly `tr_x`-only synthetic dark twin-dots during R3 polish.
4. **Zero-Centered `OV9 Q7` Stage-2 Refinement**: extracts 28,000 real Stage-1 predicted `(el,er)` hard-negative `24×24` patches, removes the Stage-2 ranking term that caused `L4->FA` dynamic-range collapse, and performs lossless VA-calibrated `FA_b[0]` zero-centering (preserving AUC bit-identically while pushing negative medians to `-23..-114` for active full-frame FP gating).
5. **4-Pool Zero-Leakage Logit-Margin `s2f` Calibration**: strictly isolates blind `dark_dots_500.npz`, achieving `0/500 (0.00%)` blind dark-dot false locks and full 65,537-point Q16 monotonicity across all 5 subjects.
6. **Firmware Icon Mutual-Exclusion Guard & Custom 70×60 AFMI Icons**: enforces [af_core.c](../native/sa07-ai-subject-recognition/src/af_core.c)'s mutual exclusion between `HAS_ICON` and `PREFER_STOCK_ICON`, and includes [icons/generate_icons.py](icons/generate_icons.py) for high-contrast `70×60` Train and Motorcycle silhouettes.

---

## 2. Quickstart (Run from Repository Root)

1. Place read-only official Sony Ver. 6.02 `nflasha15/sabin/` dictionaries into `sa07-af-training/work/official_sabin/` (or set `SA07_OFFICIAL_SABIN_DIR`).
2. Initialize the CUDA virtual environment (supports CUDA 12.8 / Blackwell `sm_120`) and verify lossless 9-dictionary codec round-trip:
   ```powershell
   .\sa07-af-training\env_setup.ps1
   .\sa07-af-training\work\.venv\Scripts\python.exe -B sa07-af-training\upstream\src\sa07_af\sa07\codec.py --verify-all
   ```
3. Build zero-leakage datasets (with external non-COCO OOD blind test sets) and run the independent dataset gate:
   ```powershell
   $py = ".\sa07-af-training\work\.venv\Scripts\python.exe"
   & $py -B sa07-af-training\datasets\build_vehicles.py all --subjects car airplane train motorcycle
   & $py -B sa07-af-training\datasets\build_insect.py   # after insect_oid.py / insect_artaxor.py / insect_ood.py
   & $py -B sa07-af-training\verify\verify_dataset_gate.py --subject car
   ```
4. Train and auto-pack `<subject>_aed2.afm`:
   ```powershell
   & $py -B sa07-af-training\v2\train_aed2_v2.py --subject car --stage all --resume
   & $py -B sa07-af-training\v2\train_aed2_v2.py --subject airplane --stage all --r1-epochs 16 --r2-epochs 14 --r3-epochs 12 --steps-per-ep 200
   & $py -B sa07-af-training\v2\train_aed2_v2.py --subject insect --stage all --r1-epochs 12 --r2-epochs 10 --r3-epochs 8 --s2-epochs 36
   ```
5. Run independent container, firmware C-ABI, pure `int64`, and head-to-head comparison gates:
   ```powershell
   & $py -B sa07-af-training\verify\verify_afm_firmware_abi.py sa07-af-training\work\exports\aed2_car_v2\car_aed2.afm
   & $py -B sa07-af-training\verify\verify_model_gate.py --afm sa07-af-training\work\exports\aed2_car_v2\car_aed2.afm --subject car
   ```
6. Copy verified `<subject>_aed2.afm` files to `/AFM/` on your CFexpress Type A or SD card and import via **`MENU → Focus → Face/Eye AF → Manage AF Models`** (see [Method 37](../methods/37-sa07-ai-subject-recognition/README.en.md#usage)).

---

## 3. Summary of Offline Results (All 5/5 PASS)

- **Hardware & Safety Gates**: `0` `int32` overflows, **`0.000000%` pure `int64` clamp saturation**, **`0/500 (0.00%)`** blind dark-double-dot false locks, and 65,537-point monotonic `s2f` across all 5 subjects.
- **Car vs xcsilent `car_aed2_2026.afm`**: wins **22 / 25** metrics (in-domain `0.9365/0.9405` vs `0.9274/0.9298`, external OOD `0.9542/0.9635` vs `0.9368/0.9545`, OV9 `0.6993/0.7148` vs `0.6741/0.7059`, OOD full-frame day AUC `+0.0858`, dark-dots `0/500` vs baseline `1/500`).
- **Airplane vs xcsilent `airplane_aed2_2026.afm`**: **18 wins / 2 ties / 1 PASS** (beats baseline across all 4 Clean AUCs, 4 LowLight AUCs, 4 OV9 Stage-2 AUCs, OOD MAE, and all full-frame Frame AUCs & background FP rates).
- **Train / Motorcycle / Insect**: in-domain & OOD Clean AUCs of `0.940–0.959` (Train), `0.946–0.954` (Motorcycle), and `0.885–0.919` (Insect), with **`0.00%`** in-domain false-lock rate on domain distractors (rail signals / bicycles / flowers & foliage) at `s2f >= 0.98`.

---

## 4. Attribution & License

- Newly authored training engine, dataset builders, custom icon generator, and independent verification gates follow the repository's [GNU GPLv3 (GPL-3.0-only)](../LICENSE).
- `upstream/` vendors the pinned Apache-2.0 reference codec and `pack_afm.py` from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (`9afeaf8b`), preserving [upstream/LICENSE](upstream/LICENSE), [upstream/NOTICE](upstream/NOTICE), and [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md).
