#!/usr/bin/env python3
"""Overlay environment resolver for evals/agent-tooling.

Combines four clear layers (lowest to highest precedence):
1. Frozen baseline files and scripts from the pinned revision
2. Explicitly inherited files and directories from the working tree
3. evals/agent-tooling/env/variants/<variant>/ (or an explicit directory path)
4. Deletions listed in variant env.json["delete"]
"""

from __future__ import annotations

import io
import json
import os
import stat
import subprocess
import tarfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any


HARNESS_DIR = Path(__file__).resolve().parent
EVAL_ROOT = HARNESS_DIR.parent
REPO_ROOT = EVAL_ROOT.parent.parent

IGNORED_NAMES = {"__pycache__", ".DS_Store", ".git", "target", "build", ".pytest_cache"}
IGNORED_SUFFIXES = {".pyc", ".pyo", ".swp", "~"}


@dataclass
class FileEntry:
    content: bytes
    mode: int = 0o644
    source: str = "baseline"


@dataclass
class ResolvedEnv:
    variant_name: str
    description: str
    system_prompt: str
    claude_md: str
    agents_md: str
    skills: dict[str, FileEntry] = field(default_factory=dict)
    scripts: dict[str, FileEntry] = field(default_factory=dict)
    tools: dict[str, FileEntry] = field(default_factory=dict)
    shims: dict[str, FileEntry] = field(default_factory=dict)
    env_vars: dict[str, str] = field(default_factory=dict)
    provenance: dict[str, str] = field(default_factory=dict)
    baseline_dir: Path = field(default_factory=lambda: EVAL_ROOT / "env" / "baseline")
    variant_dir: Path | None = None

    def to_manifest(self) -> dict[str, Any]:
        return {
            "variant": self.variant_name,
            "description": self.description,
            "baseline_dir": str(self.baseline_dir),
            "variant_dir": str(self.variant_dir) if self.variant_dir else None,
            "env_vars": dict(self.env_vars),
            "skills": sorted(self.skills.keys()),
            "scripts_count": len(self.scripts),
            "tools": sorted(self.tools.keys()),
            "shims": sorted(self.shims.keys()),
            "provenance": dict(sorted(self.provenance.items())),
        }


def _read_json_if_exists(path: Path) -> dict[str, Any]:
    if not path.is_file():
        return {}
    return json.loads(path.read_text(encoding="utf-8"))


def _read_file_entry(path: Path, source: str) -> FileEntry:
    st = path.stat()
    mode = stat.S_IMODE(st.st_mode)
    return FileEntry(content=path.read_bytes(), mode=mode, source=source)


def _walk_tree(root: Path, source: str) -> dict[str, FileEntry]:
    result: dict[str, FileEntry] = {}
    if not root.is_dir():
        return result
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in IGNORED_NAMES)
        for fname in sorted(filenames):
            if fname in IGNORED_NAMES or any(fname.endswith(s) for s in IGNORED_SUFFIXES):
                continue
            full = Path(dirpath) / fname
            if not full.is_file():
                continue
            rel = full.relative_to(root).as_posix()
            result[rel] = _read_file_entry(full, source)
    return result


def _pinned_scripts(revision: str) -> dict[str, FileEntry]:
    """Read the original scripts without checking out files or duplicating the tree."""
    try:
        data = subprocess.check_output(
            ["git", "archive", "--format=tar", f"{revision}:scripts"], cwd=REPO_ROOT,
        )
    except subprocess.CalledProcessError as exc:
        raise RuntimeError(f"Baseline needs local Git history containing {revision}") from exc
    result = {}
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        for item in archive:
            if item.isfile():
                mode = 0o755 if item.mode & 0o111 else 0o644
                result[item.name] = FileEntry(archive.extractfile(item).read(), mode, f"git:{revision}")
    return result


def resolve_variant_dir(variant: str, eval_root: Path) -> tuple[str, Path | None]:
    if not variant or variant == "baseline":
        return "baseline", None
    candidate_path = Path(variant)
    if candidate_path.is_dir():
        return candidate_path.name, candidate_path.resolve()
    variants_dir = eval_root / "env" / "variants" / variant
    if variants_dir.is_dir():
        return variant, variants_dir.resolve()
    raise FileNotFoundError(
        f"Variant {variant!r} not found. Looked in {variants_dir} and as a directory path."
    )


def resolve_env(
    variant: str = "baseline",
    *,
    eval_root: Path | None = None,
    repo_root: Path | None = None,
) -> ResolvedEnv:
    eval_root = (eval_root or EVAL_ROOT).resolve()
    repo_root = (repo_root or REPO_ROOT).resolve()
    baseline_dir = (eval_root / "env" / "baseline").resolve()
    if not baseline_dir.is_dir():
        raise FileNotFoundError(f"Baseline env directory missing: {baseline_dir}")

    variant_name, variant_dir = resolve_variant_dir(variant, eval_root)

    base_cfg = _read_json_if_exists(baseline_dir / "env.json")
    var_cfg = _read_json_if_exists(variant_dir / "env.json") if variant_dir else {}

    description = str(
        var_cfg.get("description")
        or base_cfg.get("description")
        or f"Overlay environment ({variant_name})"
    )

    provenance: dict[str, str] = {}
    skills: dict[str, FileEntry] = {}
    scripts: dict[str, FileEntry] = {}
    tools: dict[str, FileEntry] = {}
    shims: dict[str, FileEntry] = {}

    system_prompt = ""
    claude_md = ""
    agents_md = ""

    def apply_layer(layer_dir: Path, tag: str) -> None:
        nonlocal system_prompt, claude_md, agents_md

        sp = layer_dir / "system_prompt.md"
        if sp.is_file():
            system_prompt = sp.read_text(encoding="utf-8")
            provenance["system_prompt.md"] = tag

        sp_append = layer_dir / "system_prompt_append.md"
        if sp_append.is_file():
            extra = sp_append.read_text(encoding="utf-8").strip()
            if extra:
                system_prompt = (system_prompt.rstrip() + "\n\n" + extra + "\n") if system_prompt.strip() else (extra + "\n")
                prev = provenance.get("system_prompt.md")
                provenance["system_prompt.md"] = f"{prev}+{tag}:append" if prev else f"{tag}:append"

        cm = layer_dir / "CLAUDE.md"
        if cm.is_file():
            claude_md = cm.read_text(encoding="utf-8")
            provenance["CLAUDE.md"] = tag

        am = layer_dir / "AGENTS.md"
        if am.is_file():
            agents_md = am.read_text(encoding="utf-8")
            provenance["AGENTS.md"] = tag

        for bucket_name, bucket in (
            ("skills", skills),
            ("scripts", scripts),
            ("tools", tools),
            ("shims", shims),
        ):
            for k, entry in _walk_tree(layer_dir / bucket_name, tag).items():
                bucket[k] = entry
                provenance[f"{bucket_name}/{k}"] = tag

    inherit_files = var_cfg.get("inherit_repo_files", base_cfg.get("inherit_repo_files", []))
    inherit_dirs = var_cfg.get("inherit_repo_dirs", base_cfg.get("inherit_repo_dirs", []))

    # A live scripts directory replaces the pinned tree, including file removals.
    if base_cfg.get("scripts_revision") and "scripts" not in inherit_dirs:
        scripts.update(_pinned_scripts(base_cfg["scripts_revision"]))
        provenance.update({f"scripts/{k}": entry.source for k, entry in scripts.items()})
    apply_layer(baseline_dir, "baseline")

    # Explicit live inputs must win over frozen instructions. Fail if a requested
    # input disappears rather than quietly evaluating the old instructions.
    for rel in inherit_files:
        if rel == "AGENTS.md":
            agents_md = (repo_root / rel).read_text(encoding="utf-8")
        elif rel == "CLAUDE.md":
            claude_md = (repo_root / rel).read_text(encoding="utf-8")
        else:
            raise ValueError(f"Unsupported repository file: {rel}")
        provenance[rel] = "repo"

    buckets = {"skills": skills, "scripts": scripts, "tools": tools}
    for rel in inherit_dirs:
        name = "skills" if rel == ".agents/skills" else rel
        if name not in buckets:
            raise ValueError(f"Unsupported repository directory: {rel}")
        if not (repo_root / rel).is_dir():
            raise FileNotFoundError(repo_root / rel)
        for k, entry in _walk_tree(repo_root / rel, "repo").items():
            buckets[name][k] = entry
            provenance[f"{name}/{k}"] = "repo"

    # Layer 3: variant overlay
    if variant_dir is not None:
        apply_layer(variant_dir, f"variant:{variant_name}")

    # Layer 4: explicit deletions from variant env.json["delete"]
    deletes = list(var_cfg.get("delete", []))
    for rel in deletes:
        norm = rel.strip("/")
        if norm == "system_prompt.md":
            system_prompt = ""
            provenance.pop("system_prompt.md", None)
        elif norm == "CLAUDE.md":
            claude_md = ""
            provenance.pop("CLAUDE.md", None)
        elif norm == "AGENTS.md":
            agents_md = ""
            provenance.pop("AGENTS.md", None)
        elif norm.startswith("skills/"):
            sub = norm[len("skills/"):]
            skills.pop(sub, None)
            provenance.pop(norm, None)
        elif norm.startswith("scripts/"):
            sub = norm[len("scripts/"):]
            scripts.pop(sub, None)
            provenance.pop(norm, None)
        elif norm.startswith("tools/"):
            sub = norm[len("tools/"):]
            tools.pop(sub, None)
            provenance.pop(norm, None)
        elif norm.startswith("shims/"):
            sub = norm[len("shims/"):]
            shims.pop(sub, None)
            provenance.pop(norm, None)

    env_vars: dict[str, str] = {}
    for k, v in (base_cfg.get("env_vars") or {}).items():
        env_vars[str(k)] = str(v)
    for k, v in (var_cfg.get("env_vars") or {}).items():
        if v is None:
            env_vars.pop(str(k), None)
        else:
            env_vars[str(k)] = str(v)

    return ResolvedEnv(
        variant_name=variant_name,
        description=description,
        system_prompt=system_prompt,
        claude_md=claude_md,
        agents_md=agents_md,
        skills=skills,
        scripts=scripts,
        tools=tools,
        shims=shims,
        env_vars=env_vars,
        provenance=provenance,
        baseline_dir=baseline_dir,
        variant_dir=variant_dir,
    )
