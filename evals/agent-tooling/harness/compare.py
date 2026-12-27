#!/usr/bin/env python3
"""Before/after comparison scorecard generator for evals/agent-tooling.

Usage:
    python3 evals/agent-tooling/harness/compare.py <baseline_dir> <variant_dir> [<variant2_dir> ...]
        [--labels base,v1,v2] [--md-out comparison.md] [--json-out comparison.json]
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any


def load_result_dir(path: Path) -> dict[str, Any]:
    """Load results.json from a run directory (or reconstruct from trials/ if interrupted)."""
    res_file = path / "results.json"
    if res_file.is_file():
        return json.loads(res_file.read_text(encoding="utf-8"))

    # Fallback: reconstruct from durable per-trial result.json files
    trials_dir = path / "trials"
    if not trials_dir.is_dir():
        raise FileNotFoundError(f"Neither results.json nor trials/ found in {path}")

    trials: list[dict[str, Any]] = []
    for rpath in sorted(trials_dir.glob("*/trial-*/result.json")):
        trials.append(json.loads(rpath.read_text(encoding="utf-8")))
    if not trials:
        raise FileNotFoundError(f"No trial result.json files found under {trials_dir}")

    # Import summary builder from sibling run_eval
    harness_dir = Path(__file__).resolve().parent
    if str(harness_dir) not in sys.path:
        sys.path.insert(0, str(harness_dir))
    from run_eval import _build_summary_payload  # noqa: E402

    meta = {
        "runner": trials[0].get("runner", {}).get("name", "unknown"),
        "variant": path.name,
        "reconstructed": True,
    }
    return _build_summary_payload(meta=meta, trials=trials)


def _fmt_pct(val: float) -> str:
    return f"{val * 100:.1f}%"


def _fmt_delta(delta: float) -> str:
    sign = "+" if delta > 0 else ""
    return f"{sign}{delta * 100:.1f}pp"


def _case_status_cell(c: dict[str, Any] | None) -> str:
    if c is None:
        return "—"
    p, t = c["trials_passed"], c["trials_total"]
    if c["all_passed"]:
        return f"PASS ({p}/{t})"
    if c["flaky"]:
        return f"FLAKY ({p}/{t})"
    return f"FAIL ({p}/{t})"


def compare_runs(
    run_dirs: list[Path],
    *,
    labels: list[str] | None = None,
) -> dict[str, Any]:
    if len(run_dirs) < 2:
        raise ValueError("compare_runs requires at least two result directories (baseline + >=1 variant).")

    loaded = [load_result_dir(p) for p in run_dirs]
    run_labels: list[str] = []
    for i, (p, data) in enumerate(zip(run_dirs, loaded)):
        if labels and i < len(labels):
            run_labels.append(labels[i])
        else:
            meta = data.get("meta") or {}
            variant = meta.get("variant") or p.name
            runner = meta.get("runner")
            label = f"{variant} ({runner})" if runner else str(variant)
            # Disambiguate identical labels by appending directory basename
            if label in run_labels:
                label = f"{label} [{p.name}]"
            run_labels.append(label)

    baseline = loaded[0]
    base_overall = baseline["overall"]
    base_cases = {c["case_id"]: c for c in baseline.get("cases", [])}
    all_case_ids = sorted({c["case_id"] for d in loaded for c in d.get("cases", [])})
    all_categories = sorted({cat for d in loaded for cat in (d.get("categories") or {}).keys()})

    # Overall summary rows
    overall_rows: list[dict[str, Any]] = []
    for idx, (label, path, data) in enumerate(zip(run_labels, run_dirs, loaded)):
        ov = data["overall"]
        overall_rows.append(
            {
                "label": label,
                "path": str(path),
                "runner": (data.get("meta") or {}).get("runner"),
                "variant": (data.get("meta") or {}).get("variant"),
                "trials_passed": ov["trials_passed"],
                "trials_total": ov["trials_total"],
                "trial_pass_rate": ov["trial_pass_rate"],
                "trial_pass_rate_delta": round(ov["trial_pass_rate"] - base_overall["trial_pass_rate"], 4)
                if idx > 0
                else 0.0,
                "cases_all_passed": ov["cases_all_passed"],
                "cases_total": ov["cases_total"],
                "case_pass_rate": ov["case_pass_rate"],
                "mean_score": ov["mean_score"],
                "mean_score_delta": round(ov["mean_score"] - base_overall["mean_score"], 4)
                if idx > 0
                else 0.0,
                "flaky_cases": ov["flaky_cases"],
            }
        )

    # Category table
    category_rows: list[dict[str, Any]] = []
    for cat in all_categories:
        base_cat = (baseline.get("categories") or {}).get(cat)
        base_rate = base_cat["pass_rate"] if base_cat else None
        runs_cat: dict[str, Any] = {}
        for idx, (label, data) in enumerate(zip(run_labels, loaded)):
            cd = (data.get("categories") or {}).get(cat)
            if cd is None:
                runs_cat[label] = None
            else:
                runs_cat[label] = {
                    "trials_passed": cd["trials_passed"],
                    "trials_total": cd["trials_total"],
                    "pass_rate": cd["pass_rate"],
                    "mean_score": cd["mean_score"],
                    "delta": round(cd["pass_rate"] - base_rate, 4)
                    if (idx > 0 and base_rate is not None)
                    else 0.0,
                }
        category_rows.append({"category": cat, "runs": runs_cat})

    # Per-case diffs vs baseline
    case_rows: list[dict[str, Any]] = []
    comparisons_vs_baseline: dict[str, dict[str, Any]] = {}

    for idx in range(1, len(loaded)):
        vlabel = run_labels[idx]
        vcases = {c["case_id"]: c for c in loaded[idx].get("cases", [])}
        fixed: list[str] = []
        regressed: list[str] = []
        improved_partial: list[str] = []
        flaky_in_variant: list[str] = []

        for cid in all_case_ids:
            bc = base_cases.get(cid)
            vc = vcases.get(cid)
            if vc and vc.get("flaky"):
                flaky_in_variant.append(cid)
            if bc is None or vc is None:
                continue
            if not bc["all_passed"] and vc["all_passed"]:
                fixed.append(cid)
            elif bc["all_passed"] and not vc["all_passed"]:
                regressed.append(cid)
            elif vc["pass_rate"] > bc["pass_rate"] or vc["mean_score"] > bc["mean_score"]:
                improved_partial.append(cid)

        comparisons_vs_baseline[vlabel] = {
            "newly_fixed": fixed,
            "regressions": regressed,
            "partial_improvements": improved_partial,
            "flaky_cases": flaky_in_variant,
        }

    for cid in all_case_ids:
        sample = next(
            (c for d in loaded for c in d.get("cases", []) if c["case_id"] == cid),
            {},
        )
        per_run: dict[str, Any] = {}
        for label, data in zip(run_labels, loaded):
            c = next((x for x in data.get("cases", []) if x["case_id"] == cid), None)
            per_run[label] = (
                {
                    "trials_passed": c["trials_passed"],
                    "trials_total": c["trials_total"],
                    "pass_rate": c["pass_rate"],
                    "mean_score": c["mean_score"],
                    "all_passed": c["all_passed"],
                    "flaky": c["flaky"],
                }
                if c
                else None
            )
        case_rows.append(
            {
                "case_id": cid,
                "category": sample.get("category", "uncategorized"),
                "severity": sample.get("severity", "medium"),
                "runs": per_run,
            }
        )

    return {
        "baseline_label": run_labels[0],
        "labels": run_labels,
        "overall": overall_rows,
        "categories": category_rows,
        "cases": case_rows,
        "vs_baseline": comparisons_vs_baseline,
    }


def render_comparison_markdown(report: dict[str, Any]) -> str:
    labels = report["labels"]
    base_label = report["baseline_label"]
    lines: list[str] = [
        "# Agent-Tooling Eval Comparison",
        "",
        f"Baseline: **{base_label}**",
        "",
        "## Overall Scorecard",
        "",
        "| Run | Trials Passed | Trial Pass Rate | vs Baseline | All-Pass Cases | Mean Score | Flaky Cases |",
        "| --- | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for i, row in enumerate(report["overall"]):
        delta_str = "—" if i == 0 else _fmt_delta(row["trial_pass_rate_delta"])
        lines.append(
            f"| **{row['label']}** | {row['trials_passed']}/{row['trials_total']} "
            f"| {_fmt_pct(row['trial_pass_rate'])} | {delta_str} "
            f"| {row['cases_all_passed']}/{row['cases_total']} "
            f"| {_fmt_pct(row['mean_score'])} | {row['flaky_cases']} |"
        )

    lines.extend(["", "## Per-Category Breakdown", ""])
    header = "| Category | " + " | ".join(labels) + " |"
    sep = "| --- | " + " | ".join("---:" for _ in labels) + " |"
    lines.extend([header, sep])
    for crow in report["categories"]:
        cells: list[str] = []
        for i, label in enumerate(labels):
            cd = crow["runs"].get(label)
            if cd is None:
                cells.append("—")
            elif i == 0:
                cells.append(f"{_fmt_pct(cd['pass_rate'])} ({cd['trials_passed']}/{cd['trials_total']})")
            else:
                cells.append(
                    f"{_fmt_pct(cd['pass_rate'])} ({_fmt_delta(cd['delta'])})"
                )
        lines.append(f"| `{crow['category']}` | " + " | ".join(cells) + " |")

    lines.extend(["", "## Changes vs Baseline", ""])
    for vlabel, diff in report["vs_baseline"].items():
        lines.append(f"### `{vlabel}` vs `{base_label}`")
        lines.append(
            "- **Newly fixed:** "
            + (", ".join(f"`{c}`" for c in diff["newly_fixed"]) if diff["newly_fixed"] else "none")
        )
        lines.append(
            "- **Regressions:** "
            + (", ".join(f"`{c}`" for c in diff["regressions"]) if diff["regressions"] else "none")
        )
        if diff["partial_improvements"]:
            lines.append(
                "- **Partial score improvements:** "
                + ", ".join(f"`{c}`" for c in diff["partial_improvements"])
            )
        lines.append(
            "- **Flaky cases:** "
            + (", ".join(f"`{c}`" for c in diff["flaky_cases"]) if diff["flaky_cases"] else "none")
        )
        lines.append("")

    lines.extend(["## Per-Case Matrix", ""])
    m_header = "| Case | Category | " + " | ".join(labels) + " |"
    m_sep = "| --- | --- | " + " | ".join("---" for _ in labels) + " |"
    lines.extend([m_header, m_sep])
    for crow in report["cases"]:
        cells = [_case_status_cell(crow["runs"].get(label)) for label in labels]
        lines.append(f"| `{crow['case_id']}` | `{crow['category']}` | " + " | ".join(cells) + " |")

    lines.append("")
    return "\n".join(lines)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Compare two or more agent-tooling eval result directories."
    )
    parser.add_argument(
        "dirs",
        nargs="+",
        type=Path,
        help="Result directories (first is baseline; remaining are variants)",
    )
    parser.add_argument(
        "--labels",
        default=None,
        help="Optional comma-separated display labels matching the result directories",
    )
    parser.add_argument("--md-out", type=Path, default=None, help="Optional path to save Markdown report")
    parser.add_argument("--json-out", type=Path, default=None, help="Optional path to save JSON report")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if len(args.dirs) < 2:
        sys.stderr.write("error: provide at least two result directories (baseline and at least one variant).\n")
        return 2

    labels = [x.strip() for x in args.labels.split(",")] if args.labels else None
    report = compare_runs(args.dirs, labels=labels)
    md = render_comparison_markdown(report)

    if args.md_out:
        args.md_out.parent.mkdir(parents=True, exist_ok=True)
        args.md_out.write_text(md, encoding="utf-8")
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    sys.stdout.write(md)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
