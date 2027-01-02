# SA_AED2_SA07 v2 Unified 5-Subject Dataset Contract (`schema_version = 2`)

> **Scope**: Single source of truth for all 5 Sony ILCE-7M4 (`Ver. 6.02`) SA07 `SA_AED2_SA07` custom AF subjects:
> `car`, `airplane`, `train`, `motorcycle`, `insect`.
> **Validator**: [`dataset_contract.py`](dataset_contract.py) — MUST pass with exit code `0` before GPU training begins.

---

## 1. Directory Layout (`sa07-af-training/work/datasets/`, gitignored)

- **Vehicles (`data-vehicles`)**:
  - Subject dir: `sa07-af-training/work/datasets/vehicles/<subject>/` (`car`, `airplane`, `train`, `motorcycle`)
  - External OOD dir: `sa07-af-training/work/datasets/ood_eval/<subject>/` (or `<subject_dir>/ood/`)
  - Shared cache & bio washout: `sa07-af-training/work/datasets/coco_shared/` (read-only reusable by `data-insect`)
- **Insect (`data-insect`)**:
  - Subject dir: `sa07-af-training/work/datasets/insect/`
  - External OOD dir: `sa07-af-training/work/datasets/insect/ood/`

### Required Artifacts per Subject `<subj>`

| File | Location | Purpose |
| :--- | :--- | :--- |
| `dataset_manifest.json` | `<SUBJ_DIR>/` | Master index linking all NPZs, OOD dir, split stats, MD5=0 proof, SHA-256 |
| `aed2_<subj>_dica_v2.npz` | `<SUBJ_DIR>/processed/` | Stage-1 64×64 dataset for **`dicA`** (3 SA cores: compact/front/rear/dorsal/3-4) |
| `aed2_<subj>_dicb_v2.npz` | `<SUBJ_DIR>/processed/` | Stage-1 64×64 dataset for **`dicB`** (2 SA cores: elongated/side/lateral/3-4) |
| `aed2_<subj>_s2_v2.npz` | `<SUBJ_DIR>/processed/` | Stage-2 **OV9 Q7** 24×24 anchor-refiner dataset (merged from both `dicA` & `dicB`) |
| `aed2_<subj>_dark_dots_500.npz` | `<SUBJ_DIR>/processed/` | Locked **500-image Dark-Double-Dot Adversarial Suite** (`s2f >= 0.98` gate = `0.0%`) |
| `fullframe_manifest.json` | `<SUBJ_DIR>/processed/` | Full-frame image paths + GT bboxes for pure-neg mining, split-pool `s2f`, and blind FF eval |
| `aed2_<subj>_ood_v2.npz` | `<OOD_DIR>/` | **100% External OOD Blind Test Set** (Open Images V7 / non-COCO; NEVER used in train/val/mining!) |

---

## 2. Exact NPZ Tensor Schemas

### 2.1 Stage-1 Dual-View NPZs (`aed2_<subj>_dica_v2.npz`, `aed2_<subj>_dicb_v2.npz`)

Splits: `tr` (train), `va` (validation / s2f calibration), `te` (in-domain locked blind test).

| Key | Dtype | Shape | Semantics |
| :--- | :--- | :--- | :--- |
| `{sp}_x` | `uint8` | `(N, 64, 64)` | 8-bit grayscale Y-channel (`[0, 255]`, `cv2.IMREAD_GRAYSCALE` / BT.601 Y) |
| `{sp}_y` | `float32` | `(N, 10)` | `[is_target, is_peak, elx, ely, erx, ery, nx, ny, aspect_ratio, view_id]` |
| `{sp}_tag` | `int8` | `(N,)` | Sample/negative source taxonomy (see §2.2) |
| `{sp}_img_id` | `U64` (str) or `int64` | `(N,)` | **Recommended**: original source image ID (enables automated ID-disjointness gate) |

#### Exact 10-Column Label Specification (`{sp}_y`) — NON-NEGOTIABLE AED2 Polarity!
Verified directly against official Sony ILCE-7M4 `aed2_dic1/dic2` OV8 microcode:
- `y[:, 0]` = `is_target`: `1.0` positive, `0.0` negative.
- `y[:, 1]` = `is_peak`: `1.0` canonical peak-centered positive (`zoom ~ 1.35..1.56`, `|jitter| <= 0.03`), `0.0` off-peak multi-scale/jittered positive or negative.
- `y[:, 2:4]` = `[elx, ely]`: **viewer-LEFT** anchor in normalized crop coords `[0.05, 0.95]` (`0.5` for negatives) -> hardware **`H3[0..1]`** & **`H1 (l_score)`**.
- `y[:, 4:6]` = `[erx, ery]`: **viewer-RIGHT** anchor in normalized crop coords `[0.05, 0.95]` (`0.5` for negatives) -> hardware **`H3[2..3]`** & **`H2 (r_score)`**.
- `y[:, 6:8]` = `[nx, ny]`: **center / nose** anchor in normalized crop coords `[0.05, 0.95]` (`0.5` for negatives) -> hardware **`H5[0..1]`**.
- `y[:, 8]` = `aspect_ratio`: original target bbox `bw / bh` (`1.0` for negatives).
- `y[:, 9]` = `view_id`: `0.0` (compact), `1.0` (3/4 overlap band), `2.0` (elongated/profile); `-1.0` for negatives.

**Hard Polarity & Symmetry Invariants (on 100% of positive rows `y[:, 0] > 0.5`)**:
1. **`elx < erx` strictly** (`erx - elx >= 0.04`) on **100.0%** of positives; `mean(elx) < 0.45` and `mean(erx) > 0.55`.
2. **Symmetry ratio**: `sym = min(d(el, nose), d(er, nose)) / max(d(el, nose), d(er, nose))` MUST satisfy `mean(sym) >= 0.92` and `min(sym) >= 0.80` (for unrotated crops `sym == 1.0`).
3. **Horizontal flip convention** (applied on-the-fly during training ONLY — NEVER duplicate flips in `va`/`te`/`ood`):
   `x' = 1 - x`, swap `(elx, ely, H1) <-> (erx, ery, H2)`, `nx' = 1 - nx`.

### 2.2 Stage-1 `{sp}_tag` Taxonomy (`int8`)

| Tag | Meaning | Notes |
| :---: | :--- | :--- |
| `0` | Positive target | Filtered by subject's `dicA`/`dicB` AR rule |
| `1` | Same-scene background | Random crop from target image with `IoU < 0.04` against ALL target & excluded-class boxes |
| `2` | Hard misaligned / partial | Off-center shifted (`0.46..0.76 * sz`) or tight partial (`0.20..0.38 * base_span`) crop (`IoU <= 0.24`) |
| `3` | Confirmed 0-target general scene | Random crops from verified 0-target non-target images |
| `4` | Cross-class biological washout | **Mandatory in tr/va/te**: AP-10K animal faces (priority!), CUB/COCO birds, WIDER/COCO human faces |
| `5` | *(Reserved for trainer)* | Online mined sliding-window hard negatives (do NOT emit in static NPZ) |
| `6` | Domain-specific hard distractor | **Strongly recommended**: birds/kites (airplane), bicycles (motorcycle), buses/tracks/signals (train), flowers/petals/leaves/buds/twigs (insect), bicycles/signs/carts (car) |

### 2.3 Stage-2 OV9 NPZ (`aed2_<subj>_s2_v2.npz`)

Extracted from peak Stage-1 positives at unified patch scale `s2_sz = max(16.0, sz * 0.28)` around `(el, er)` (matching camera runtime & full-frame sim!), plus shifted/bg/bio/domain negatives:

| Key | Dtype | Shape | Semantics |
| :--- | :--- | :--- | :--- |
| `{sp}_x` | `uint8` | `(N, 24, 24)` | 8-bit grayscale 24×24 patch (trainer augments at 24×24, then downsamples to 9×9!) |
| `{sp}_y` | `float32` | `(N, 3)` | `[is_anchor_pos, dx_norm, dy_norm]`; `dx_norm, dy_norm in [-0.25, +0.25]` (`cx2 = ex - dx_norm * s2_sz`); `[0, 0, 0]` for negs |
| `{sp}_tag` | `int8` | `(N,)` | `0=pos_anchor`, `1=bg`, `2=shifted_off_anchor (0.50..0.92*s2_sz)`, `3=bio_washout`, `4=domain_distractor` |

### 2.4 External OOD Blind Test NPZ (`aed2_<subj>_ood_v2.npz`)

100% disjoint external dataset (e.g. Open Images V7 — NEVER seen by xcsilent v1 OR our v2 training/val/mining!):
- `dica_x` `(Na, 64, 64)` `uint8`, `dica_y` `(Na, 10)` `float32`, `dica_tag` `(Na,)` `int8`, optional `dica_img_id`
- `dicb_x` `(Nb, 64, 64)` `uint8`, `dicb_y` `(Nb, 10)` `float32`, `dicb_tag` `(Nb,)` `int8`, optional `dicb_img_id`
- `s2_x` `(Ns, 24, 24)` `uint8`, `s2_y` `(Ns, 3)` `float32`, `s2_tag` `(Ns,)` `int8`
- Target size: `>= 400` OOD positive images per subject yielding `>= 800` positive crops + `>= 1,200` negative crops (tags `1, 2, 3, 4, 6`) per dic!

### 2.5 Dark-Double-Dot Adversarial NPZ (`aed2_<subj>_dark_dots_500.npz`)

- `dark_dots_x`: `uint8`, shape `(500, 64, 64)` — 500 darkened 0-target backgrounds (sourced STRICTLY from `te`/`ood` non-target crops!) with twin synthetic bright Gaussian light blobs (use `dataset_contract.make_dark_twin_dot_suite()`).
- Optional `adv_domain_x`: `uint8`, shape `(M, 64, 64)` — domain-specific adversarial patches (bright-sky dark blotches for airplane; bright specular bokeh/flower spots for insect; twin railway/streetlights for train/car/motorcycle).

---

## 3. Per-Subject `dicA` / `dicB` Aspect-Ratio Split & Anchor Geometry

All helper functions are implemented in `dataset_contract.py` (`SUBJECT_SPECS`, `compute_subject_anchors`, `compute_view_bucket`, `accept_for_dic`) — import them directly so every builder is 100% consistent!

| Subject | Valid AR `[min, max]` | `dicA` Primary / Overlap (`p=0.38` tr, `1.0` ev) | `dicB` Primary / Overlap (`p=0.38` tr, `1.0` ev) | `view_id` cuts `(v0/v1/v2)` | Anchor `dx_f` & `(eye_dy, nose_dy)` | Border Pad Cap | Train Rot | Pure-Neg Excluded Classes |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`car`** | `[0.45, 3.85]` | `<= 1.68` / `(1.68, 2.25]` | `>= 1.32` / `[0.82, 1.32)` | `1.45 / 1.85` | `0.25 / 0.24` (`ar<=1.55`), `(+0.03, -0.06)` | `22%` | `±8°` | `car, truck, bus, motorcycle` |
| **`airplane`** | `[0.40, 5.60]` | `<= 2.45` / `(2.45, 3.15]` | `>= 2.05` / `[1.35, 2.05)` | `2.05 / 2.75` | `0.24 / 0.23` (`ar<=2.30`), `(+0.01, -0.04)` | `42%` | `±14°` | `airplane` (all aircraft/heli) |
| **`train`** | `[0.45, 5.50]` | `<= 1.95` / `(1.95, 2.65]` | `>= 1.55` / `[1.00, 1.55)` | `1.55 / 2.20` | `0.25 / 0.24` (`ar<=1.80`), `(+0.02, -0.07)` | `42%` | `±8°` | `train` (+ tram/locomotive/subway) |
| **`motorcycle`** | `[0.38, 3.20]` | `<= 1.35` / `(1.35, 1.80]` | `>= 1.05` / `[0.68, 1.05)` | `1.05 / 1.45` | `0.24 / 0.25` (`ar<=1.30`), `(-0.04, -0.14)` | `25%` | `±14°` | `motorcycle` (+ scooter/motorbike) |
| **`insect`** | `[0.32, 4.50]` | `<= 1.50` / `(1.50, 2.05]` | `>= 1.20` / `[0.78, 1.20)` | `1.20 / 1.65` | `0.24 / 0.23` (`ar<=1.45`), `(0.00, -0.05)` | `32%` | `±20°` | ALL Insect/Arthropod/Butterfly/Bee/Beetle/Spider/Invertebrate |

> **Recommended Dataset Scale per Subject (to decisively beat v1!)**:
> - Stage-1 `tr` per dic: `22,000–32,000` positives + `28,000–40,000` negatives (incl. `>= 5,500` bio washout `tag=4` & `>= 4,000` domain distractors `tag=6`).
> - Stage-1 `va` per dic: `2,500–4,000` positives + `3,500–5,500` negatives (incl. `>= 800` bio washout).
> - Stage-1 `te` (locked in-domain) per dic: `2,000–4,000` positives + `3,000–5,500` negatives (incl. `>= 800` bio washout).
> - Stage-2 `tr / va / te`: `>= 25,000 / 3,500 / 3,500` patches (`~40–50%` positives, rest `bg + shifted + bio + domain`).

---

## 4. `fullframe_manifest.json` & `dataset_manifest.json` Schema

### `fullframe_manifest.json`
```json
{
  "schema_version": 2,
  "subject": "car",
  "tr_pure_neg": [
    {"id": "coco_tr_000000123456", "path": "datasets/vehicles/car/raw_neg/000000123456.jpg", "source": "coco_train2017", "domain": "general"}
  ],
  "va_cal_neg_gen": [
    {"id": "coco_tr_000000654321", "path": "...", "source": "coco_train2017_va", "domain": "general"}
  ],
  "va_cal_neg_domain": [
    {"id": "...", "path": "...", "source": "coco_train2017_va", "domain": "domain_distractor"}
  ],
  "te_ff_pos": [
    {"id": "coco_val_000000000139", "path": "...", "source": "coco_val2017", "bboxes": [[x, y, w, h]]}
  ],
  "te_ff_neg_gen": [
    {"id": "...", "path": "...", "source": "coco_val2017", "domain": "general"}
  ],
  "te_ff_neg_domain": [
    {"id": "...", "path": "...", "source": "coco_val2017", "domain": "domain_distractor"}
  ],
  "ood_ff_pos": [
    {"id": "oid_0001a2b3...", "path": "...", "source": "openimages_v7", "bboxes": [[x, y, w, h]]}
  ],
  "ood_ff_neg": [
    {"id": "oid_0009f8e7...", "path": "...", "source": "openimages_v7", "domain": "general_or_distractor"}
  ]
}
```
- **Pure-Neg Mining Pool Rule**: `tr_pure_neg` MUST contain `>= 800` (ideally `1,200–2,000`) **confirmed 0-target images** (0 annotations of target class or confusable unannotated target variants), strictly disjoint from `va_*`, `te_*`, and `ood_*`!
- **Split-Pool `s2f` Calibration Pools**: `va_cal_neg_gen` (`>= 100` imgs) + `va_cal_neg_domain` (`>= 50` imgs), strictly disjoint from `tr_pure_neg` and `te_*`/`ood_*`!
- **Full-Frame Blind Eval**: `te_ff_pos` (`>= 60`, ideally `80+`), `te_ff_neg_gen` (`>= 60`, ideally `80+`), `te_ff_neg_domain` (`>= 30`), `ood_ff_pos` (`>= 60`), `ood_ff_neg` (`>= 60`).
- **Path resolution**: Relative paths are resolved relative to (1) `manifest.parent`, (2) `sa07-af-training/work/`, (3) repo root. Absolute paths are also accepted.

### `dataset_manifest.json`
```json
{
  "schema_version": 2,
  "subject": "car",
  "dica_npz": "processed/aed2_car_dica_v2.npz",
  "dicb_npz": "processed/aed2_car_dicb_v2.npz",
  "s2_npz": "processed/aed2_car_s2_v2.npz",
  "dark_dots_npz": "processed/aed2_car_dark_dots_500.npz",
  "ood_npz": "../../ood_eval/car/aed2_car_ood_v2.npz",
  "fullframe_manifest": "processed/fullframe_manifest.json",
  "dedup_order": ["ood", "te", "va", "tr"],
  "md5_cross_split_overlap": 0,
  "image_id_cross_split_overlap": 0
}
```

---

## 5. Leakage, Elementwise Alignment & Deduplication Rules (MANDATORY)

1. **Master `image_id` Split First**: Split one master image-ID table per subject into `ood / te / va / tr` BEFORE extracting `dicA`, `dicB`, `s2`, and `fullframe_manifest.json`. Emit `{sp}_img_id` in **`dicA`, `dicB`, `s2`, AND `ood`** using the EXACT same ID namespace as `fullframe_manifest.json` so cross-dic and cross-stage leakage is mathematically provable (`0` overlaps everywhere, AND `tr_pure_neg` has `0` overlap with any positive or eval ID!).
2. **Crop MD5 Deduplication Order**: Always deduplicate in strict priority order:
   `ood -> te -> va -> tr` (0 overlapping MD5s both within each dic AND across `dicA <-> dicB`!).
3. **Elementwise Alignment**:
   - Stage-1: `(tag == 0) == (y[:, 0] > 0.5)` elementwise; negative rows MUST have `is_peak (y[:, 1]) == 0.0` and `view_id (y[:, 9]) == -1.0`.
   - Stage-2: `(tag == 0) == (y[:, 0] > 0.5)` elementwise; negative rows MUST have `dx/dy (y[:, 1:3]) == 0.0`.
4. **External OOD is MANDATORY** for all 5 subjects (critical for unbiased Car/Airplane head-to-head comparison vs xcsilent's COCO-trained baselines).
5. **Blind-Test Hygiene**: `dark_dots_500.npz` is derived strictly from `te`/`ood` non-target crops and is NEVER touched by `train_aed2_v2.py` during training or `s2f` calibration (calibration generates its own VA dark-dot pool from `va` negatives only).

Run validation after building:
```powershell
python sa07-af-training/v2/dataset_contract.py --subject car --dataset-dir sa07-af-training/work/datasets/vehicles/car --ood-dir sa07-af-training/work/datasets/ood_eval/car
```
