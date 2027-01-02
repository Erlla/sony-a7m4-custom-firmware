"""Canonical path resolution for the SA07 5-subject AF retraining project.

Code and scripts live under:
  sa07-af-training/

All large runtime artifacts (.venv, official_sabin, upstream_xcsilent,
baseline_models, datasets, runs, exports, reports, cache) live under:
  sa07-af-training/work/   (gitignored; override via SA07_AF_WORK_ROOT)

Works transparently inside linked git worktrees and standard checkouts.
"""
from __future__ import annotations

import os
from pathlib import Path
from typing import Dict, List

PROJECT_ROOT = Path(__file__).resolve().parent
REPO_ROOT = PROJECT_ROOT.parent


def _resolve_git_common_root(repo_root: Path) -> Path:
    """Resolve the main repository root when running inside a linked git worktree."""
    dot_git = repo_root / ".git"
    if dot_git.is_file():
        text = dot_git.read_text(encoding="utf-8").strip()
        if text.startswith("gitdir:"):
            raw = text[len("gitdir:") :].strip()
            gitdir = Path(raw)
            if not gitdir.is_absolute():
                gitdir = (repo_root / gitdir).resolve()
            if gitdir.parent.name == "worktrees" and gitdir.parents[1].name == ".git":
                return gitdir.parents[2]
    return repo_root


COMMON_ROOT = _resolve_git_common_root(REPO_ROOT)


def resolve_work_root() -> Path:
    env = os.environ.get("SA07_AF_WORK_ROOT")
    if env:
        return Path(env).resolve()
    local = PROJECT_ROOT / "work"
    if local.exists():
        return local
    common = COMMON_ROOT / "sa07-af-training" / "work"
    if common.exists():
        return common
    return local


AF_WORK_ROOT = resolve_work_root()
WORK_ROOT = AF_WORK_ROOT

# Upstream read-only reference copy (Apache-2.0)
UPSTREAM_ROOT = PROJECT_ROOT / "upstream"
UPSTREAM_SA07_ROOT = UPSTREAM_ROOT / "src" / "sa07_af"
PACK_AFM_SCRIPT = UPSTREAM_ROOT / "src" / "af_plugin" / "pack_afm.py"

# Runtime directories under sa07-af-training/work/
VENV_DIR = AF_WORK_ROOT / ".venv"
VENV_PYTHON = VENV_DIR / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
UPSTREAM_CLONE_DIR = AF_WORK_ROOT / "upstream_xcsilent"
BASELINE_MODELS_DIR = AF_WORK_ROOT / "baseline_models"
BASELINE_UNPACKED_DIR = BASELINE_MODELS_DIR / "unpacked"
BASELINE_CAR_AFM = BASELINE_MODELS_DIR / "car_aed2_2026.afm"
BASELINE_AIRPLANE_AFM = BASELINE_MODELS_DIR / "airplane_aed2_2026.afm"

DATASETS_DIR = AF_WORK_ROOT / "datasets"
DATA_DIR = DATASETS_DIR  # compatibility alias for upstream scripts
EXPORT_DIR = AF_WORK_ROOT / "exports"
EXPORTS_DIR = EXPORT_DIR
RUNS_DIR = AF_WORK_ROOT / "runs"
REPORTS_DIR = AF_WORK_ROOT / "reports"
CACHE_DIR = AF_WORK_ROOT / "cache"

# Exact official ILCE-7M4 Ver. 6.02 SA07 dictionary byte sizes (matches af_abi.h)
OFFICIAL_TARGET_SIZES: Dict[str, int] = {
    "pdn_dic.bin": 72988,
    "fdn_front_dict.bin": 103316,
    "fdn_side_dict.bin": 103316,
    "aed2_dic1.bin": 460032,
    "aed2_dic2.bin": 568000,
    "aed2_dica_s2f.bin": 580,
    "aed2_dicb_s2f.bin": 580,
    "bed_dic1.bin": 460032,
    "bed_dic2.bin": 78828,
}


def official_sabin_candidates() -> List[Path]:
    cands: List[Path] = []
    env_sabin = os.environ.get("SA07_OFFICIAL_SABIN_DIR")
    if env_sabin:
        cands.append(Path(env_sabin).resolve())
    cands.append(AF_WORK_ROOT / "official_sabin")
    roots = [REPO_ROOT] if COMMON_ROOT == REPO_ROOT else [REPO_ROOT, COMMON_ROOT]
    for root in roots:
        cands.append(root / "sa07-af-training" / "work" / "official_sabin")
    return cands


def locate_official_sabin_dir() -> Path:
    for cand in official_sabin_candidates():
        if (cand / "aed2_dic1.bin").exists() and (cand / "pdn_dic.bin").exists():
            return cand
    return official_sabin_candidates()[0]


OFFICIAL_SABIN_DIR = locate_official_sabin_dir()
SABIN_DIR = OFFICIAL_SABIN_DIR  # compatibility alias for upstream scripts


def ensure_work_dirs() -> None:
    """Create standard runtime directories under sa07-af-training/work/."""
    for d in (
        AF_WORK_ROOT,
        OFFICIAL_SABIN_DIR,
        BASELINE_MODELS_DIR,
        BASELINE_UNPACKED_DIR,
        DATASETS_DIR,
        EXPORT_DIR,
        RUNS_DIR,
        REPORTS_DIR,
        CACHE_DIR,
    ):
        d.mkdir(parents=True, exist_ok=True)


if __name__ == "__main__":
    print(f"PROJECT_ROOT         = {PROJECT_ROOT}")
    print(f"REPO_ROOT            = {REPO_ROOT}")
    print(f"COMMON_ROOT          = {COMMON_ROOT}")
    print(f"AF_WORK_ROOT         = {AF_WORK_ROOT}")
    print(f"OFFICIAL_SABIN_DIR   = {OFFICIAL_SABIN_DIR} (exists={OFFICIAL_SABIN_DIR.exists()})")
    print(f"BASELINE_MODELS_DIR  = {BASELINE_MODELS_DIR} (exists={BASELINE_MODELS_DIR.exists()})")
    print(f"VENV_PYTHON          = {VENV_PYTHON} (exists={VENV_PYTHON.exists()})")
