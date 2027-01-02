"""Canonical path resolution for SA07 AF offline training, codec, and verification tools.

All source code lives under `tools/sa07_af/` (version-controlled), while large
ignored runtime artifacts (`.venv/`, `data/`, `exports/`) live under
`<repo>/build/af_trainer/` (or `SA07_AF_WORK_ROOT` if overridden).

Works transparently in both standard checkouts and linked `git worktree`s.
"""
from __future__ import annotations

import os
import sys
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parent
_PROJECT_ROOT = TOOL_ROOT.parents[2]
if (_PROJECT_ROOT / "paths.py").is_file():
    if str(_PROJECT_ROOT) not in sys.path:
        sys.path.insert(0, str(_PROJECT_ROOT))
    import importlib.util as _ilu

    _spec = _ilu.spec_from_file_location("_sa07_project_paths", _PROJECT_ROOT / "paths.py")
    assert _spec is not None and _spec.loader is not None
    _proj = _ilu.module_from_spec(_spec)
    _spec.loader.exec_module(_proj)
    REPO_ROOT = _proj.REPO_ROOT
    COMMON_ROOT = _proj.COMMON_ROOT
    resolve_work_root = _proj.resolve_work_root
    AF_WORK_ROOT = _proj.AF_WORK_ROOT
    DATA_DIR = _proj.DATA_DIR
    EXPORT_DIR = _proj.EXPORT_DIR
    official_sabin_candidates = _proj.official_sabin_candidates
    locate_official_sabin_dir = _proj.locate_official_sabin_dir
    SABIN_DIR = _proj.SABIN_DIR
else:
    REPO_ROOT = TOOL_ROOT.parents[1]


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
                # Linked worktree gitdir is `<common>/.git/worktrees/<name>`
                if gitdir.parent.name == "worktrees" and gitdir.parents[1].name == ".git":
                    return gitdir.parents[2]
        return repo_root


    COMMON_ROOT = _resolve_git_common_root(REPO_ROOT)


    def resolve_work_root() -> Path:
        env = os.environ.get("SA07_AF_WORK_ROOT")
        if env:
            return Path(env).resolve()
        local = REPO_ROOT / "build" / "af_trainer"
        if local.exists():
            return local
        common = COMMON_ROOT / "build" / "af_trainer"
        if common.exists():
            return common
        return local


    AF_WORK_ROOT = resolve_work_root()
    DATA_DIR = AF_WORK_ROOT / "data"
    EXPORT_DIR = AF_WORK_ROOT / "exports"


    def official_sabin_candidates() -> list[Path]:
        roots = [REPO_ROOT] if COMMON_ROOT == REPO_ROOT else [REPO_ROOT, COMMON_ROOT]
        cands: list[Path] = []
        for root in roots:
            cands.append(root / "firmware" / "extracted" / "nflasha15" / "sabin")
            cands.append(root / "build" / "official" / "extracted" / "nflasha15" / "sabin")
        return cands


    def locate_official_sabin_dir() -> Path:
        for cand in official_sabin_candidates():
            if (cand / "pdn_dic.bin").exists():
                return cand
        return official_sabin_candidates()[0]


    SABIN_DIR = locate_official_sabin_dir()
