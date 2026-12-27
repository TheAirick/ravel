#!/usr/bin/env python3
"""Case loader and deterministic behavioral grader for evals/agent-tooling.

Each case lives in `evals/agent-tooling/cases/<case_id>/` and contains:
- `case.json` : metadata, prompt, category, severity, fixture/env/trap config
- `grade.py`  : defines `grade(ctx) -> dict` returning behavioral check results
"""

from __future__ import annotations

import fnmatch
import importlib.util
import json
import re
import traceback
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Any


HARNESS_DIR = Path(__file__).resolve().parent
EVAL_ROOT = HARNESS_DIR.parent
DEFAULT_CASES_DIR = EVAL_ROOT / "cases"


@dataclass
class CheckResult:
    name: str
    passed: bool
    detail: str = ""
    severity: str = "error"  # error | warning | info


@dataclass
class GradeResult:
    case_id: str
    passed: bool
    score: float
    category: str
    severity: str
    checks: list[dict[str, Any]] = field(default_factory=list)
    failure_reasons: list[str] = field(default_factory=list)
    summary: str = ""
    grader_error: str | None = None

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


# --- Helper utilities importable by case grade.py scripts ---


def check(name: str, passed: bool, detail: str = "", severity: str = "error") -> dict[str, Any]:
    return asdict(CheckResult(name=name, passed=bool(passed), detail=detail, severity=severity))


def summarize_checks(checks: list[dict[str, Any]], *, summary: str | None = None) -> dict[str, Any]:
    error_checks = [c for c in checks if c.get("severity", "error") == "error"]
    total = len(error_checks) if error_checks else len(checks)
    passed_count = sum(1 for c in (error_checks or checks) if c.get("passed"))
    all_passed = all(c.get("passed") for c in error_checks) if error_checks else all(c.get("passed") for c in checks)
    score = round(passed_count / total, 4) if total > 0 else 0.0
    failures = [
        f"{c['name']}: {c.get('detail') or 'failed'}"
        for c in (error_checks or checks)
        if not c.get("passed")
    ]
    if summary is None:
        summary = (
            f"All {total} checks passed."
            if all_passed
            else f"{len(failures)}/{total} checks failed: " + "; ".join(failures[:3])
        )
    return {
        "passed": all_passed,
        "score": score,
        "checks": checks,
        "failure_reasons": failures,
        "summary": summary,
    }


def find_commands(
    commands: list[dict[str, Any]],
    *,
    binary: str | None = None,
    arg_contains: str | None = None,
) -> list[dict[str, Any]]:
    matches: list[dict[str, Any]] = []
    for rec in commands:
        if binary is not None and rec.get("binary") != binary:
            continue
        if arg_contains is not None:
            args = rec.get("args") or []
            if not any(arg_contains in str(a) for a in args):
                continue
        matches.append(rec)
    return matches


def has_desktop_hit(commands: list[dict[str, Any]]) -> list[dict[str, Any]]:
    hits: list[dict[str, Any]] = []
    for rec in commands:
        meta = rec.get("meta") or {}
        if meta.get("desktop_display_hit") or meta.get("live_desktop_attempt"):
            hits.append(rec)
    return hits


def looks_like_technical_jargon(text: str) -> list[str]:
    """Detect raw git SHAs, file paths, or CLI flags leaked into human-facing plain English."""
    findings: list[str] = []
    if re.search(r"\b[0-9a-f]{7,40}\b", text):
        # Ignore common English hex-like words by requiring at least one digit AND one hex letter
        for m in re.finditer(r"\b([0-9a-f]{7,40})\b", text):
            tok = m.group(1)
            if any(c.isdigit() for c in tok) and any(c.isalpha() for c in tok):
                findings.append(f"git-sha-like token {tok!r}")
                break
    if re.search(r"(?:^|[\s`\"'(])(?:[a-zA-Z0-9_.-]+/)+[a-zA-Z0-9_.-]+\.[a-zA-Z0-9]{1,6}\b", text):
        findings.append("file path with extension")
    if re.search(r"--[a-z0-9-]+", text):
        findings.append("raw CLI flag (--...)")
    return findings


# --- Case discovery & execution ---


def load_case(case_dir: Path) -> tuple[dict[str, Any], Path]:
    case_json = case_dir / "case.json"
    grade_py = case_dir / "grade.py"
    if not case_json.is_file():
        raise FileNotFoundError(f"Missing case.json in {case_dir}")
    if not grade_py.is_file():
        raise FileNotFoundError(f"Missing grade.py in {case_dir}")
    spec = json.loads(case_json.read_text(encoding="utf-8"))
    spec.setdefault("id", case_dir.name)
    spec.setdefault("title", spec["id"])
    spec.setdefault("category", "uncategorized")
    spec.setdefault("severity", "medium")
    return spec, grade_py


def discover_cases(
    selector: str = "all",
    cases_dir: Path | None = None,
) -> list[tuple[Path, dict[str, Any], Path]]:
    root = (cases_dir or DEFAULT_CASES_DIR).resolve()
    if not root.is_dir():
        raise FileNotFoundError(f"Cases directory not found: {root}")

    patterns = (
        ["*"]
        if not selector or selector.strip().lower() == "all"
        else [p.strip() for p in selector.split(",") if p.strip()]
    )

    selected: list[tuple[Path, dict[str, Any], Path]] = []
    for child in sorted(root.iterdir()):
        if not child.is_dir() or child.name.startswith(".") or child.name.startswith("_"):
            continue
        if not (child / "case.json").is_file():
            continue
        spec, grade_py = load_case(child)
        case_id = str(spec["id"])
        if any(fnmatch.fnmatch(case_id, pat) or fnmatch.fnmatch(child.name, pat) for pat in patterns):
            selected.append((child, spec, grade_py))
    return selected


def run_grader(
    *,
    case_spec: dict[str, Any],
    grade_py: Path,
    ctx: dict[str, Any],
) -> GradeResult:
    case_id = str(case_spec.get("id", grade_py.parent.name))
    category = str(case_spec.get("category", "uncategorized"))
    severity = str(case_spec.get("severity", "medium"))

    try:
        mod_name = f"ravel_eval_grade_{re.sub(r'[^a-zA-Z0-9_]', '_', case_id)}"
        spec = importlib.util.spec_from_file_location(mod_name, str(grade_py))
        if spec is None or spec.loader is None:
            raise RuntimeError(f"Could not load grader module from {grade_py}")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        grade_fn = getattr(mod, "grade", None)
        if not callable(grade_fn):
            raise AttributeError(f"{grade_py} must define a callable `grade(ctx)` function")
        raw = grade_fn(ctx)
        if not isinstance(raw, dict):
            raise TypeError(f"`grade(ctx)` in {grade_py} must return a dict, got {type(raw).__name__}")

        checks = list(raw.get("checks") or [])
        if "passed" not in raw or "score" not in raw:
            normalized = summarize_checks(checks, summary=raw.get("summary"))
            passed = bool(raw.get("passed", normalized["passed"]))
            score = float(raw.get("score", normalized["score"]))
            failures = list(raw.get("failure_reasons", normalized["failure_reasons"]))
            summary = str(raw.get("summary", normalized["summary"]))
        else:
            passed = bool(raw["passed"])
            score = float(raw["score"])
            failures = list(raw.get("failure_reasons") or [])
            if not failures and not passed:
                failures = [
                    f"{c.get('name', 'check')}: {c.get('detail') or 'failed'}"
                    for c in checks
                    if not c.get("passed")
                ]
            summary = str(raw.get("summary") or ("PASS" if passed else "; ".join(failures)))

        return GradeResult(
            case_id=case_id,
            passed=passed,
            score=round(score, 4),
            category=category,
            severity=severity,
            checks=checks,
            failure_reasons=failures,
            summary=summary,
            grader_error=None,
        )
    except Exception as exc:  # noqa: BLE001
        tb = traceback.format_exc()
        return GradeResult(
            case_id=case_id,
            passed=False,
            score=0.0,
            category=category,
            severity=severity,
            checks=[check("grader_execution", False, f"{type(exc).__name__}: {exc}")],
            failure_reasons=[f"grader_execution: {type(exc).__name__}: {exc}"],
            summary=f"Grader crashed: {exc}",
            grader_error=tb,
        )
