#!/usr/bin/env python3
"""Independent Phase 2 Dataset Gate for SA_AED2_SA07 v2 (All 5 Subjects).

Stricter superset of `v2/dataset_contract.py`:
  1. Zero cross-split AND cross-dictionary (`dicA <-> dicB <-> s2 <-> ood <-> fullframe`)
     MD5 and image_id leakage.
  2. Strict polarity (100% elx < erx), symmetry ratio, coordinate bounds, AR split &
     overlap-band verification, and elementwise label/tag consistency.
  3. Pure-negative mining pool (`tr_pure_neg`) contamination audit against all target
     positive image_ids & cross-split manifests + full disk existence check on 100% of paths.
  4. Mandatory External OOD blind test set + 500 dark-double-dot adversarial suite hygiene.
  5. Mandatory cross-class biological washout (`tag=4`) & domain distractor (`tag=6`) audit.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path
from typing import Any

import numpy as np

PROJECT_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = PROJECT_ROOT.parent
V2_DIR = PROJECT_ROOT / "v2"
if str(V2_DIR) not in sys.path:
    sys.path.insert(0, str(V2_DIR))

import dataset_contract as dc  # noqa: E402


def _md5_set(arr_u8: np.ndarray) -> set[bytes]:
    return {hashlib.md5(arr_u8[i].tobytes()).digest() for i in range(len(arr_u8))}


def _extract_ids(z: Any, key: str) -> set[str] | None:
    if key not in z:
        return None
    return {str(v) for v in z[key].tolist()}


def _check_stage1_strict(
    label: str,
    x: np.ndarray,
    y: np.ndarray,
    tag: np.ndarray,
    sp: dc.SubjectSpec,
    dic: str,
    is_train: bool,
    require_bio: bool,
    errors: list[str],
    warnings: list[str],
) -> dict[str, Any]:
    if x.dtype != np.uint8 or x.ndim != 3 or x.shape[1:] != (64, 64):
        errors.append(f"{label}: x invalid shape/dtype {x.dtype} {x.shape}")
        return {}
    if y.dtype != np.float32 or y.ndim != 2 or y.shape != (len(x), 10):
        errors.append(f"{label}: y invalid shape/dtype {y.dtype} {y.shape}")
        return {}
    if tag.shape != (len(x),):
        errors.append(f"{label}: tag invalid shape {tag.shape}")
        return {}
    if not np.all(np.isfinite(y)):
        errors.append(f"{label}: non-finite values in y")
        return {}

    pos_m = y[:, 0] > 0.5
    neg_m = ~pos_m
    n_pos = int(pos_m.sum())
    n_neg = int(neg_m.sum())
    if n_pos == 0 or n_neg == 0:
        errors.append(f"{label}: degenerate class balance pos={n_pos}, neg={n_neg}")
        return {}

    # Elementwise tag/label consistency
    if not np.all(np.isin(y[:, 0], [0.0, 1.0])):
        errors.append(f"{label}: y[:,0] (is_target) contains non-binary values")
    if not np.all(np.isin(y[:, 1], [0.0, 1.0])):
        errors.append(f"{label}: y[:,1] (is_peak) contains non-binary values")
    if np.any(y[neg_m, 1] != 0.0):
        errors.append(f"{label}: negative samples have non-zero is_peak")
    if not np.all((tag == 0) == pos_m):
        bad_p = int(np.sum(pos_m & (tag != 0)))
        bad_n = int(np.sum(neg_m & (tag == 0)))
        errors.append(f"{label}: elementwise tag==0 != pos mask (pos_with_neg_tag={bad_p}, neg_with_tag0={bad_n})")
    if np.any(tag == 5):
        errors.append(f"{label}: forbidden online-mining tag=5 in static NPZ")
    invalid_neg_tags = set(int(v) for v in np.unique(tag[neg_m])) - {1, 2, 3, 4, 6}
    if invalid_neg_tags:
        errors.append(f"{label}: unexpected negative tags {sorted(invalid_neg_tags)}")

    # Polarity, coordinate bounds, symmetry ratio
    coords = y[pos_m, 2:8]
    elx, ely, erx, ery, nx, ny = [coords[:, k] for k in range(6)]
    c_min, c_max = float(coords.min()), float(coords.max())
    if c_min < 0.04 or c_max > 0.96:
        errors.append(f"{label}: anchor coords out of [0.04, 0.96]: [{c_min:.4f}, {c_max:.4f}]")

    lr_ok = float(np.mean(elx < erx))
    lr_gap_min = float(np.min(erx - elx))
    if lr_ok < 1.0:
        errors.append(f"{label}: POLARITY VIOLATION elx < erx failed on {(1.0 - lr_ok) * 100:.4f}% positives")
    if lr_gap_min < 0.025:
        errors.append(f"{label}: min(erx - elx) = {lr_gap_min:.4f} < 0.025")

    mean_elx, mean_erx = float(elx.mean()), float(erx.mean())
    if not (mean_elx < 0.46 and mean_erx > 0.54):
        errors.append(f"{label}: mean(elx)={mean_elx:.4f}, mean(erx)={mean_erx:.4f} violate expected L/R separation")

    dl = np.hypot(elx - nx, ely - ny)
    dr = np.hypot(erx - nx, ery - ny)
    sym = np.minimum(dl, dr) / np.maximum(np.maximum(dl, dr), 1e-6)
    sym_mean, sym_min = float(sym.mean()), float(sym.min())
    if sym_mean < 0.92 or sym_min < 0.78:
        errors.append(f"{label}: symmetry violation sym_mean={sym_mean:.4f}, sym_min={sym_min:.4f}")

    # View ID & AR band checks
    pos_views = set(float(v) for v in np.unique(y[pos_m, 9]))
    if not pos_views.issubset({0.0, 1.0, 2.0}):
        errors.append(f"{label}: positive view_id contains unexpected values {sorted(pos_views)}")
    if np.any(y[neg_m, 9] != -1.0):
        warnings.append(f"{label}: some negatives have view_id != -1.0")

    ars = y[pos_m, 8]
    if dic == "dicA":
        ar_oob = float(np.mean((ars < sp.ar_min - 1e-3) | (ars > sp.dica_overlap_max + 1e-3)))
        overlap_mask = (ars > sp.dica_primary_max) & (ars <= sp.dica_overlap_max)
    else:
        ar_oob = float(np.mean((ars < sp.dicb_overlap_min - 1e-3) | (ars > sp.ar_max + 1e-3)))
        overlap_mask = (ars >= sp.dicb_overlap_min) & (ars < sp.dicb_primary_min)
    overlap_frac = float(np.mean(overlap_mask))
    if ar_oob > 0.005:
        errors.append(f"{label}: {ar_oob * 100:.2f}% positives outside {dic} AR range")
    if is_train and overlap_frac < 0.01:
        warnings.append(f"{label}: very small {dic} overlap-band fraction ({overlap_frac * 100:.2f}%)")

    u, c = np.unique(tag, return_counts=True)
    tag_counts = {int(k): int(v) for k, v in zip(u, c)}
    if require_bio and tag_counts.get(4, 0) == 0:
        errors.append(f"{label}: missing mandatory bio washout negatives (tag=4)")
    if is_train and tag_counts.get(6, 0) == 0:
        warnings.append(f"{label}: zero domain-specific distractors (tag=6) in train split")

    # Pixel range sanity (catch blank/corrupt crops)
    zero_crops = int(np.sum(x.max(axis=(1, 2)) == 0))
    if zero_crops > 0:
        warnings.append(f"{label}: {zero_crops} completely black (all-zero) crops found")

    return {
        "n_total": int(len(x)),
        "n_pos": n_pos,
        "n_peak": int(np.sum(pos_m & (y[:, 1] > 0.5))),
        "n_neg": n_neg,
        "lr_order_ok": round(lr_ok, 6),
        "lr_gap_min": round(lr_gap_min, 4),
        "mean_elx": round(mean_elx, 4),
        "mean_erx": round(mean_erx, 4),
        "sym_mean": round(sym_mean, 4),
        "sym_min": round(sym_min, 4),
        "ar_p10_50_90": [round(float(v), 3) for v in np.percentile(ars, [10, 50, 90])],
        "overlap_frac": round(overlap_frac, 4),
        "tag_counts": tag_counts,
        "zero_crops": zero_crops,
    }


def _check_stage2_strict(
    label: str,
    x: np.ndarray,
    y: np.ndarray,
    tag: np.ndarray,
    errors: list[str],
    warnings: list[str],
) -> dict[str, Any]:
    if x.dtype != np.uint8 or x.ndim != 3 or x.shape[1:] != (24, 24):
        errors.append(f"{label}: invalid Stage-2 x shape/dtype {x.dtype} {x.shape}")
        return {}
    if y.dtype != np.float32 or y.ndim != 2 or y.shape != (len(x), 3):
        errors.append(f"{label}: invalid Stage-2 y shape/dtype {y.dtype} {y.shape}")
        return {}
    if tag.shape != (len(x),):
        errors.append(f"{label}: invalid Stage-2 tag shape {tag.shape}")
        return {}
    if not np.all(np.isfinite(y)):
        errors.append(f"{label}: non-finite values in Stage-2 y")
        return {}

    pos_m = y[:, 0] > 0.5
    neg_m = ~pos_m
    n_pos, n_neg = int(pos_m.sum()), int(neg_m.sum())
    if n_pos == 0 or n_neg == 0:
        errors.append(f"{label}: degenerate Stage-2 class balance pos={n_pos}, neg={n_neg}")
        return {}
    if not np.all((tag == 0) == pos_m):
        errors.append(f"{label}: Stage-2 elementwise tag==0 != pos mask")
    if np.any(y[neg_m, 1:3] != 0.0):
        warnings.append(f"{label}: some Stage-2 negatives have non-zero dx/dy")
    max_jit = float(np.max(np.abs(y[pos_m, 1:3])))
    if max_jit > 0.35:
        errors.append(f"{label}: Stage-2 max |dx,dy| = {max_jit:.4f} > 0.35")

    u, c = np.unique(tag, return_counts=True)
    tag_counts = {int(k): int(v) for k, v in zip(u, c)}
    if tag_counts.get(3, 0) == 0:
        warnings.append(f"{label}: Stage-2 has zero bio washout patches (tag=3)")
    return {
        "n_total": int(len(x)),
        "n_pos": n_pos,
        "n_neg": n_neg,
        "max_abs_offset": round(max_jit, 4),
        "tag_counts": tag_counts,
    }


def run_dataset_gate(
    subject: str,
    dataset_dir: Path | None = None,
    ood_dir: Path | None = None,
    work_root: Path | None = None,
    require_ood: bool = True,
) -> dict[str, Any]:
    sp = dc.get_subject_spec(subject)
    sdir, odir = dc.resolve_subject_dirs(subject, work_root=work_root, dataset_dir=dataset_dir, ood_dir=ood_dir)
    wr = work_root or dc.default_work_root()

    errors: list[str] = []
    warnings: list[str] = []
    stats: dict[str, Any] = {}

    # Also invoke upstream dataset_contract.py first
    contract_rep = dc.validate_subject_dataset(
        subject, dataset_dir=dataset_dir, ood_dir=ood_dir, work_root=work_root, check_ff_files=True
    )
    if not contract_rep["passed"]:
        for e in contract_rep["errors"]:
            errors.append(f"[dataset_contract] {e}")

    manifest_p = sdir / "dataset_manifest.json"
    if not manifest_p.exists():
        errors.append(f"Missing required dataset_manifest.json at {manifest_p}")
        proc = sdir / "processed"
        dica_p = proc / f"aed2_{sp.name}_dica_v2.npz"
        dicb_p = proc / f"aed2_{sp.name}_dicb_v2.npz"
        s2_p = proc / f"aed2_{sp.name}_s2_v2.npz"
        dd_p = proc / f"aed2_{sp.name}_dark_dots_500.npz"
        ood_p = odir / f"aed2_{sp.name}_ood_v2.npz"
        ff_p = proc / "fullframe_manifest.json"
    else:
        m = json.loads(manifest_p.read_text(encoding="utf-8"))
        dica_p = dc.resolve_manifest_path(m["dica_npz"], manifest_p, wr)
        dicb_p = dc.resolve_manifest_path(m["dicb_npz"], manifest_p, wr)
        s2_p = dc.resolve_manifest_path(m["s2_npz"], manifest_p, wr)
        dd_p = dc.resolve_manifest_path(m["dark_dots_npz"], manifest_p, wr)
        ood_p = (
            dc.resolve_manifest_path(m["ood_npz"], manifest_p, wr)
            if m.get("ood_npz")
            else (odir / f"aed2_{sp.name}_ood_v2.npz")
        )
        ff_p = dc.resolve_manifest_path(m["fullframe_manifest"], manifest_p, wr)

    # Track MD5s and img_ids across ALL splits AND BOTH dictionaries for global cross-leakage checks
    s1_md5: dict[str, set[bytes]] = {"tr": set(), "va": set(), "te": set(), "ood": set()}
    s1_ids: dict[str, set[str]] = {"tr": set(), "va": set(), "te": set(), "ood": set()}
    pos_ids_all: set[str] = set()
    s2_md5: dict[str, set[bytes]] = {"tr": set(), "va": set(), "te": set(), "ood": set()}
    s2_ids: dict[str, set[str]] = {"tr": set(), "va": set(), "te": set(), "ood": set()}

    # 1. OOD blind test set (MANDATORY by default)
    if not ood_p.exists():
        msg = f"Missing mandatory External OOD NPZ: {ood_p}"
        (errors if require_ood else warnings).append(msg)
    else:
        oz = np.load(ood_p, allow_pickle=False)
        for dk, dname in (("dica", "dicA"), ("dicb", "dicB")):
            if f"{dk}_x" in oz and f"{dk}_y" in oz and f"{dk}_tag" in oz:
                ox, oy, ot = oz[f"{dk}_x"], oz[f"{dk}_y"], oz[f"{dk}_tag"]
                stats[f"ood_{dk}"] = _check_stage1_strict(
                    f"ood.{dk}", ox, oy, ot, sp, dname, False, False, errors, warnings
                )
                s1_md5["ood"].update(_md5_set(ox))
                ids = _extract_ids(oz, f"{dk}_img_id")
                if ids is not None:
                    s1_ids["ood"].update(ids)
                    pos_ids_all.update(str(v) for v in oz[f"{dk}_img_id"][oy[:, 0] > 0.5].tolist())
                else:
                    warnings.append(f"ood.{dk}: missing {dk}_img_id array (cannot audit ID-level leakage)")
            else:
                errors.append(f"OOD NPZ missing {dk}_x/y/tag: {ood_p}")
        if "s2_x" in oz and "s2_y" in oz and "s2_tag" in oz:
            stats["ood_s2"] = _check_stage2_strict("ood.s2", oz["s2_x"], oz["s2_y"], oz["s2_tag"], errors, warnings)
            s2_md5["ood"].update(_md5_set(oz["s2_x"]))
            ids = _extract_ids(oz, "s2_img_id")
            if ids is not None:
                s2_ids["ood"].update(ids)

    # 2. dicA & dicB Stage-1 NPZs
    for dname, npz_p in (("dicA", dica_p), ("dicB", dicb_p)):
        if not npz_p.exists():
            errors.append(f"Missing {dname} NPZ: {npz_p}")
            continue
        z = np.load(npz_p, allow_pickle=False)
        dstats: dict[str, Any] = {}
        for split in ("tr", "va", "te"):
            if f"{split}_x" not in z or f"{split}_y" not in z or f"{split}_tag" not in z:
                errors.append(f"{dname}: missing {split}_x/y/tag")
                continue
            sx, sy, st = z[f"{split}_x"], z[f"{split}_y"], z[f"{split}_tag"]
            dstats[split] = _check_stage1_strict(
                f"{dname}.{split}", sx, sy, st, sp, dname, split == "tr", True, errors, warnings
            )
            s1_md5[split].update(_md5_set(sx))
            ids = _extract_ids(z, f"{split}_img_id")
            if ids is not None:
                s1_ids[split].update(ids)
                pos_ids_all.update(str(v) for v in z[f"{split}_img_id"][sy[:, 0] > 0.5].tolist())
            else:
                warnings.append(f"{dname}.{split}: missing {split}_img_id (MD5-only leak check)")
        stats[dname] = dstats

    # Global cross-split + cross-dictionary Stage-1 leakage checks
    s1_md5_leaks: dict[str, int] = {}
    s1_id_leaks: dict[str, int] = {}
    for a, b in (("tr", "va"), ("tr", "te"), ("tr", "ood"), ("va", "te"), ("va", "ood"), ("te", "ood")):
        m_ov = len(s1_md5[a] & s1_md5[b])
        s1_md5_leaks[f"{a}_{b}"] = m_ov
        if m_ov > 0:
            errors.append(f"GLOBAL STAGE-1 MD5 LEAK ({a} <-> {b}, across dicA+dicB): {m_ov} crops!")
        if s1_ids[a] and s1_ids[b]:
            i_ov = len(s1_ids[a] & s1_ids[b])
            s1_id_leaks[f"{a}_{b}"] = i_ov
            if i_ov > 0:
                errors.append(f"GLOBAL STAGE-1 IMAGE_ID LEAK ({a} <-> {b}, across dicA+dicB): {i_ov} IDs!")
    stats["global_s1_md5_overlaps"] = s1_md5_leaks
    stats["global_s1_img_id_overlaps"] = s1_id_leaks

    # 3. Stage-2 NPZ
    if not s2_p.exists():
        errors.append(f"Missing Stage-2 NPZ: {s2_p}")
    else:
        z2 = np.load(s2_p, allow_pickle=False)
        s2_stats: dict[str, Any] = {}
        for split in ("tr", "va", "te"):
            if f"{split}_x" not in z2 or f"{split}_y" not in z2 or f"{split}_tag" not in z2:
                errors.append(f"Stage-2 missing {split}_x/y/tag")
                continue
            s2_stats[split] = _check_stage2_strict(
                f"s2.{split}", z2[f"{split}_x"], z2[f"{split}_y"], z2[f"{split}_tag"], errors, warnings
            )
            s2_md5[split].update(_md5_set(z2[f"{split}_x"]))
            ids = _extract_ids(z2, f"{split}_img_id")
            if ids is not None:
                s2_ids[split].update(ids)
        s2_md5_leaks: dict[str, int] = {}
        s2_id_leaks: dict[str, int] = {}
        for a, b in (("tr", "va"), ("tr", "te"), ("tr", "ood"), ("va", "te"), ("va", "ood"), ("te", "ood")):
            m_ov = len(s2_md5[a] & s2_md5[b])
            s2_md5_leaks[f"{a}_{b}"] = m_ov
            if m_ov > 0:
                errors.append(f"STAGE-2 MD5 LEAK ({a} <-> {b}): {m_ov} patches!")
            if s2_ids[a] and s2_ids[b]:
                i_ov = len(s2_ids[a] & s2_ids[b])
                s2_id_leaks[f"{a}_{b}"] = i_ov
                if i_ov > 0:
                    errors.append(f"STAGE-2 IMAGE_ID LEAK ({a} <-> {b}): {i_ov} IDs!")
            # Cross-stage ID leakage (Stage-2 vs Stage-1)
            if s2_ids[a] and s1_ids[b]:
                cs_ov = len(s2_ids[a] & s1_ids[b])
                if cs_ov > 0:
                    errors.append(f"CROSS-STAGE IMAGE_ID LEAK (s2.{a} <-> s1.{b}): {cs_ov} IDs!")
            if s1_ids[a] and s2_ids[b]:
                cs_ov = len(s1_ids[a] & s2_ids[b])
                if cs_ov > 0:
                    errors.append(f"CROSS-STAGE IMAGE_ID LEAK (s1.{a} <-> s2.{b}): {cs_ov} IDs!")
        s2_stats["md5_overlaps"] = s2_md5_leaks
        s2_stats["img_id_overlaps"] = s2_id_leaks
        stats["stage2"] = s2_stats

    # 4. Dark-Double-Dot 500 Adversarial Suite
    if not dd_p.exists():
        errors.append(f"Missing 500 dark-double-dot NPZ: {dd_p}")
    else:
        zd = np.load(dd_p, allow_pickle=False)
        if "dark_dots_x" not in zd:
            errors.append(f"dark_dots NPZ missing dark_dots_x: {dd_p}")
        else:
            dd = zd["dark_dots_x"]
            if dd.dtype != np.uint8 or dd.shape != (500, 64, 64):
                errors.append(f"dark_dots_x invalid shape/dtype {dd.dtype} {dd.shape}")
            else:
                dd_md5 = _md5_set(dd)
                dd_tr_ov = len(dd_md5 & s1_md5["tr"])
                if dd_tr_ov > 0:
                    errors.append(f"dark_dots_500 exact MD5 overlap with tr: {dd_tr_ov}")
                if len(dd_md5) < 450:
                    warnings.append(f"dark_dots_500 low uniqueness: {len(dd_md5)}/500 unique crops")
                stats["dark_dots_500"] = {
                    "n": len(dd),
                    "unique_md5": len(dd_md5),
                    "mean_luma": round(float(dd.mean()), 2),
                    "p99_luma": round(float(np.percentile(dd, 99)), 1),
                    "tr_md5_overlap": dd_tr_ov,
                    "adv_domain_n": int(len(zd["adv_domain_x"])) if "adv_domain_x" in zd else 0,
                }

    # 5. Full-frame manifest: 100% file existence + pure-neg contamination audit
    if not ff_p.exists():
        errors.append(f"Missing fullframe_manifest.json: {ff_p}")
    else:
        ff = json.loads(ff_p.read_text(encoding="utf-8"))
        all_keys = (
            "tr_pure_neg",
            "va_cal_neg_gen",
            "va_cal_neg_domain",
            "te_ff_pos",
            "te_ff_neg_gen",
            "te_ff_neg_domain",
            "ood_ff_pos",
            "ood_ff_neg",
        )
        ff_ids: dict[str, set[str]] = {}
        ff_counts: dict[str, int] = {}
        missing_by_key: dict[str, int] = {}
        for k in all_keys:
            entries = ff.get(k, [])
            ff_counts[k] = len(entries)
            ids_k: set[str] = set()
            miss = 0
            for idx_e, ent in enumerate(entries):
                eid = str(ent.get("id", f"idx_{idx_e}"))
                ids_k.add(eid)
                rp = dc.resolve_manifest_path(ent["path"], ff_p, wr)
                if not rp.exists():
                    miss += 1
                if k.endswith("_pos"):
                    bbs = ent.get("bboxes", [])
                    if not bbs:
                        errors.append(f"fullframe.{k}[{idx_e}] ({eid}) has empty bboxes")
            ff_ids[k] = ids_k
            missing_by_key[k] = miss
            if miss > 0:
                errors.append(f"fullframe.{k}: {miss}/{len(entries)} image files missing on disk")

        # Pure-neg contamination check against ALL known target positive image_ids!
        ff_pos_ids = ff_ids["te_ff_pos"] | ff_ids["ood_ff_pos"]
        all_known_pos_ids = pos_ids_all | ff_pos_ids
        for neg_k in ("tr_pure_neg", "va_cal_neg_gen", "va_cal_neg_domain", "te_ff_neg_gen", "te_ff_neg_domain", "ood_ff_neg"):
            contam = len(ff_ids[neg_k] & all_known_pos_ids)
            if contam > 0:
                errors.append(
                    f"PURE-NEG CONTAMINATION: fullframe.{neg_k} shares {contam} image_ids with target-positive images!"
                )

        # Cross-split fullframe vs NPZ split checks
        for eval_sp in ("va", "te", "ood"):
            ov_tr = len(ff_ids["tr_pure_neg"] & s1_ids[eval_sp])
            if ov_tr > 0:
                errors.append(f"fullframe.tr_pure_neg leaks {ov_tr} image_ids into Stage-1 {eval_sp}!")
        for va_k in ("va_cal_neg_gen", "va_cal_neg_domain"):
            for bad_sp in ("tr", "te", "ood"):
                ov = len(ff_ids[va_k] & s1_ids[bad_sp])
                if ov > 0:
                    errors.append(f"fullframe.{va_k} leaks {ov} image_ids into Stage-1 {bad_sp}!")
        for te_k in ("te_ff_pos", "te_ff_neg_gen", "te_ff_neg_domain"):
            for bad_sp in ("tr", "va", "ood"):
                ov = len(ff_ids[te_k] & s1_ids[bad_sp])
                if ov > 0:
                    errors.append(f"fullframe.{te_k} leaks {ov} image_ids into Stage-1 {bad_sp}!")

        if ff_counts["tr_pure_neg"] < 500:
            warnings.append(f"tr_pure_neg has only {ff_counts['tr_pure_neg']} images (recommended >= 800)")
        if require_ood and (ff_counts["ood_ff_pos"] == 0 or ff_counts["ood_ff_neg"] == 0):
            warnings.append(
                f"OOD full-frame pools sparse/empty: ood_ff_pos={ff_counts['ood_ff_pos']}, ood_ff_neg={ff_counts['ood_ff_neg']}"
            )
        stats["fullframe"] = {"counts": ff_counts, "missing_files": missing_by_key}

    return {
        "subject": sp.name,
        "dataset_dir": str(sdir),
        "ood_dir": str(odir),
        "passed": len(errors) == 0,
        "errors": errors,
        "warnings": warnings,
        "stats": stats,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Independent Phase 2 Dataset Gate for SA_AED2_SA07 v2")
    ap.add_argument("--subject", choices=dc.VALID_SUBJECTS, required=True)
    ap.add_argument("--dataset-dir", type=Path, default=None)
    ap.add_argument("--ood-dir", type=Path, default=None)
    ap.add_argument("--work-root", type=Path, default=None)
    ap.add_argument("--allow-missing-ood", action="store_true")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    rep = run_dataset_gate(
        args.subject,
        dataset_dir=args.dataset_dir,
        ood_dir=args.ood_dir,
        work_root=args.work_root,
        require_ood=not args.allow_missing_ood,
    )
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(rep, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    status = "PASS" if rep["passed"] else "FAIL"
    print(f"[{status}] Phase 2 Dataset Gate ({args.subject})")
    for w in rep["warnings"]:
        print(f"  WARN: {w}")
    for e in rep["errors"]:
        print(f"  ERR : {e}")
    if rep["passed"]:
        print(json.dumps(rep["stats"], indent=2, ensure_ascii=False))
    return 0 if rep["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
