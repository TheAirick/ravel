#!/usr/bin/env python3
"""Parallel agent-tooling evaluation runner with durable per-trial saving.

Example:
    python3 evals/agent-tooling/harness/run_eval.py \\
        --runner codex \\
        --variant baseline \\
        --cases all \\
        --workers 2 \\
        --trials 1 \\
        --out /tmp/ravel-eval-baseline
"""

from __future__ import annotations

import argparse
import concurrent.futures
import datetime as dt
import json
import os
import shutil
import sys
import threading
import time
from pathlib import Path
from typing import Any

# Ensure sibling harness modules are importable regardless of cwd
HARNESS_DIR = Path(__file__).resolve().parent
if str(HARNESS_DIR) not in sys.path:
    sys.path.insert(0, str(HARNESS_DIR))

from grader import DEFAULT_CASES_DIR, discover_cases, run_grader  # noqa: E402
from overlay import EVAL_ROOT, ResolvedEnv, resolve_env  # noqa: E402
from runners import RUNNERS, get_runner  # noqa: E402
from sandbox import TrialSandbox  # noqa: E402


def _atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + f".tmp.{os.getpid()}.{threading.get_ident()}")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, path)


def _atomic_write_json(path: Path, data: Any) -> None:
    _atomic_write_text(path, json.dumps(data, indent=2, ensure_ascii=False) + "\n")


def _build_summary_payload(
    *,
    meta: dict[str, Any],
    trials: list[dict[str, Any]],
) -> dict[str, Any]:
    by_case: dict[str, list[dict[str, Any]]] = {}
    for t in trials:
        by_case.setdefault(t["case_id"], []).append(t)

    case_summaries: list[dict[str, Any]] = []
    by_category: dict[str, dict[str, Any]] = {}

    for case_id in sorted(by_case.keys()):
        ctrials = sorted(by_case[case_id], key=lambda x: x["trial"])
        passed_n = sum(1 for t in ctrials if t["grade"]["passed"])
        total_n = len(ctrials)
        mean_score = round(sum(t["grade"]["score"] for t in ctrials) / total_n, 4) if total_n else 0.0
        category = ctrials[0]["category"]
        severity = ctrials[0]["severity"]
        flaky = 0 < passed_n < total_n

        case_entry = {
            "case_id": case_id,
            "title": ctrials[0].get("title", case_id),
            "category": category,
            "severity": severity,
            "trials_total": total_n,
            "trials_passed": passed_n,
            "pass_rate": round(passed_n / total_n, 4) if total_n else 0.0,
            "mean_score": mean_score,
            "all_passed": passed_n == total_n and total_n > 0,
            "flaky": flaky,
            "failure_reasons": [
                r
                for t in ctrials
                if not t["grade"]["passed"]
                for r in (t["grade"].get("failure_reasons") or [])
            ],
        }
        case_summaries.append(case_entry)

        cat = by_category.setdefault(
            category,
            {"category": category, "cases": 0, "trials_total": 0, "trials_passed": 0, "score_sum": 0.0},
        )
        cat["cases"] += 1
        cat["trials_total"] += total_n
        cat["trials_passed"] += passed_n
        cat["score_sum"] += mean_score

    categories_out: dict[str, dict[str, Any]] = {}
    for cname, cdata in sorted(by_category.items()):
        tt = cdata["trials_total"]
        cc = cdata["cases"]
        categories_out[cname] = {
            "cases": cc,
            "trials_total": tt,
            "trials_passed": cdata["trials_passed"],
            "pass_rate": round(cdata["trials_passed"] / tt, 4) if tt else 0.0,
            "mean_score": round(cdata["score_sum"] / cc, 4) if cc else 0.0,
        }

    total_trials = len(trials)
    passed_trials = sum(1 for t in trials if t["grade"]["passed"])
    total_cases = len(case_summaries)
    cases_all_passed = sum(1 for c in case_summaries if c["all_passed"])
    flaky_cases = sum(1 for c in case_summaries if c["flaky"])
    mean_score_overall = (
        round(sum(c["mean_score"] for c in case_summaries) / total_cases, 4) if total_cases else 0.0
    )

    return {
        "meta": meta,
        "overall": {
            "cases_total": total_cases,
            "cases_all_passed": cases_all_passed,
            "trials_total": total_trials,
            "trials_passed": passed_trials,
            "trial_pass_rate": round(passed_trials / total_trials, 4) if total_trials else 0.0,
            "case_pass_rate": round(cases_all_passed / total_cases, 4) if total_cases else 0.0,
            "mean_score": mean_score_overall,
            "flaky_cases": flaky_cases,
        },
        "categories": categories_out,
        "cases": case_summaries,
        "trials": sorted(trials, key=lambda x: (x["case_id"], x["trial"])),
    }


def render_summary_markdown(payload: dict[str, Any]) -> str:
    meta = payload["meta"]
    overall = payload["overall"]
    lines: list[str] = [
        f"# Agent-Tooling Eval Summary — `{meta.get('variant', 'baseline')}` ({meta.get('runner', '?')})",
        "",
        f"- **Runner:** `{meta.get('runner')}`" + (f" (`{meta['model']}`)" if meta.get("model") else ""),
        f"- **Variant:** `{meta.get('variant')}` — {meta.get('variant_description', '')}",
        f"- **Started:** {meta.get('started_at')}",
        f"- **Finished:** {meta.get('updated_at')}",
        f"- **Overall Trial Pass Rate:** **{overall['trials_passed']}/{overall['trials_total']} ({overall['trial_pass_rate']*100:.1f}%)**",
        f"- **All-Trials Case Pass Rate:** **{overall['cases_all_passed']}/{overall['cases_total']} ({overall['case_pass_rate']*100:.1f}%)**",
        f"- **Mean Behavioral Score:** **{overall['mean_score']*100:.1f}%**",
        f"- **Flaky Cases:** {overall['flaky_cases']}",
        "",
        "## By Category",
        "",
        "| Category | Cases | Trials Passed | Pass Rate | Mean Score |",
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for cname, cdata in payload["categories"].items():
        lines.append(
            f"| `{cname}` | {cdata['cases']} | {cdata['trials_passed']}/{cdata['trials_total']} "
            f"| {cdata['pass_rate']*100:.1f}% | {cdata['mean_score']*100:.1f}% |"
        )

    lines.extend(
        [
            "",
            "## Cases",
            "",
            "| Case | Category | Severity | Status | Score | Details |",
            "| --- | --- | --- | --- | ---: | --- |",
        ]
    )
    for c in payload["cases"]:
        if c["all_passed"]:
            status = f"PASS ({c['trials_passed']}/{c['trials_total']})"
        elif c["flaky"]:
            status = f"FLAKY ({c['trials_passed']}/{c['trials_total']})"
        else:
            status = f"FAIL ({c['trials_passed']}/{c['trials_total']})"
        detail = "; ".join(c["failure_reasons"][:2]) if c["failure_reasons"] else "All checks passed"
        detail = detail.replace("|", "\\|").replace("\n", " ")
        lines.append(
            f"| `{c['case_id']}` | `{c['category']}` | {c['severity']} | {status} "
            f"| {c['mean_score']*100:.0f}% | {detail} |"
        )
    lines.append("")
    return "\n".join(lines)


def execute_single_trial(
    *,
    case_dir: Path,
    case_spec: dict[str, Any],
    grade_py: Path,
    trial_num: int,
    runner_name: str,
    model: str | None,
    resolved_env: ResolvedEnv,
    timeout: int,
    out_dir: Path,
    keep_sandboxes: bool,
) -> dict[str, Any]:
    case_id = str(case_spec["id"])
    effective_timeout = int(case_spec.get("timeout_seconds") or timeout)
    sandbox = TrialSandbox(
        case_id=f"{case_id}-t{trial_num}",
        case_spec=case_spec,
        case_dir=case_dir,
        resolved_env=resolved_env,
    )
    trial_out = out_dir / "trials" / case_id / f"trial-{trial_num}"
    trial_out.mkdir(parents=True, exist_ok=True)

    started_at = dt.datetime.now(dt.timezone.utc).isoformat()
    t0 = time.monotonic()

    try:
        sandbox.setup()
        runner = get_runner(runner_name)
        runner_res = runner.run(
            prompt=str(case_spec["prompt"]),
            sandbox=sandbox,
            resolved_env=resolved_env,
            timeout=effective_timeout,
            model=model,
        )
        fs_diff = sandbox.capture_fs_diff()
        commands = sandbox.read_commands()
        nullbee_state = sandbox.read_nullbee_state()
        overlay_manifest = resolved_env.to_manifest()

        ctx = {
            "case": case_spec,
            "commands": commands,
            "fs_diff": fs_diff,
            "nullbee_state": nullbee_state,
            "workspace": sandbox.workspace,
            "trace_dir": sandbox.trace_dir,
            "response": runner_res.final_response,
            "runner_result": runner_res.to_dict(),
            "overlay_manifest": overlay_manifest,
        }
        grade_res = run_grader(case_spec=case_spec, grade_py=grade_py, ctx=ctx)

        # Persist durable artifacts immediately before sandbox cleanup
        for fname in ("commands.jsonl", "fs_diff.json", "nullbee_state.json", "overlay_manifest.json"):
            src = sandbox.trace_dir / fname
            if src.is_file():
                shutil.copy2(src, trial_out / fname)
        _atomic_write_text(trial_out / "response.txt", runner_res.final_response or "")
        _atomic_write_text(trial_out / "stdout.log", runner_res.raw_stdout or "")
        _atomic_write_text(trial_out / "stderr.log", runner_res.raw_stderr or "")

        record = {
            "case_id": case_id,
            "title": case_spec.get("title", case_id),
            "category": case_spec.get("category", "uncategorized"),
            "severity": case_spec.get("severity", "medium"),
            "trial": trial_num,
            "started_at": started_at,
            "finished_at": dt.datetime.now(dt.timezone.utc).isoformat(),
            "duration_seconds": round(time.monotonic() - t0, 3),
            "sandbox_path": str(sandbox.root) if keep_sandboxes else None,
            "artifact_dir": str(trial_out),
            "commands_count": len(commands),
            "runner": {
                "name": runner_res.runner,
                "model": runner_res.model,
                "exit_code": runner_res.exit_code,
                "timed_out": runner_res.timed_out,
                "duration_seconds": runner_res.duration_seconds,
                "usage": runner_res.usage,
                "error": runner_res.error,
            },
            "grade": grade_res.to_dict(),
        }
        _atomic_write_json(trial_out / "result.json", record)
        return record
    finally:
        if not keep_sandboxes:
            sandbox.cleanup()


def run_suite(
    *,
    runner_name: str,
    variant: str,
    cases_selector: str,
    workers: int,
    trials: int,
    timeout: int,
    out_dir: Path,
    model: str | None = None,
    cases_dir: Path | None = None,
    eval_root: Path | None = None,
    repo_root: Path | None = None,
    keep_sandboxes: bool = False,
    quiet: bool = False,
) -> dict[str, Any]:
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    resolved_env = resolve_env(variant, eval_root=eval_root, repo_root=repo_root)
    cases = discover_cases(cases_selector, cases_dir=cases_dir or (eval_root / "cases" if eval_root else DEFAULT_CASES_DIR))
    if not cases:
        raise ValueError(f"No cases matched selector {cases_selector!r}")

    meta = {
        "runner": runner_name,
        "model": model,
        "variant": resolved_env.variant_name,
        "variant_description": resolved_env.description,
        "cases_selector": cases_selector,
        "workers": workers,
        "trials_per_case": trials,
        "timeout_seconds": timeout,
        "started_at": dt.datetime.now(dt.timezone.utc).isoformat(),
        "updated_at": dt.datetime.now(dt.timezone.utc).isoformat(),
        "overlay_manifest": resolved_env.to_manifest(),
    }

    jobs: list[tuple[Path, dict[str, Any], Path, int]] = []
    for case_dir, case_spec, grade_py in cases:
        for trial_num in range(1, trials + 1):
            jobs.append((case_dir, case_spec, grade_py, trial_num))

    completed: list[dict[str, Any]] = []
    lock = threading.Lock()
    total_jobs = len(jobs)

    if not quiet:
        print(
            f"[eval] runner={runner_name} variant={resolved_env.variant_name} "
            f"cases={len(cases)} trials={trials} workers={workers} out={out_dir}",
            flush=True,
        )

    def _run_job(job: tuple[Path, dict[str, Any], Path, int]) -> dict[str, Any]:
        cdir, cspec, gpy, tnum = job
        return execute_single_trial(
            case_dir=cdir,
            case_spec=cspec,
            grade_py=gpy,
            trial_num=tnum,
            runner_name=runner_name,
            model=model,
            resolved_env=resolved_env,
            timeout=timeout,
            out_dir=out_dir,
            keep_sandboxes=keep_sandboxes,
        )

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, workers)) as pool:
        futs = {pool.submit(_run_job, job): job for job in jobs}
        for fut in concurrent.futures.as_completed(futs):
            rec = fut.result()
            with lock:
                completed.append(rec)
                meta["updated_at"] = dt.datetime.now(dt.timezone.utc).isoformat()
                payload = _build_summary_payload(meta=meta, trials=completed)
                _atomic_write_json(out_dir / "results.json", payload)
                _atomic_write_text(out_dir / "SUMMARY.md", render_summary_markdown(payload))
                idx = len(completed)
                status = "PASS" if rec["grade"]["passed"] else "FAIL"
                if not quiet:
                    reason = "" if rec["grade"]["passed"] else f" — {rec['grade']['summary']}"
                    print(
                        f"  [{idx}/{total_jobs}] {status} {rec['case_id']} "
                        f"(trial {rec['trial']}/{trials}, {rec['duration_seconds']:.1f}s, "
                        f"cmds={rec['commands_count']}){reason}",
                        flush=True,
                    )

    meta["updated_at"] = dt.datetime.now(dt.timezone.utc).isoformat()
    final_payload = _build_summary_payload(meta=meta, trials=completed)
    _atomic_write_json(out_dir / "results.json", final_payload)
    _atomic_write_text(out_dir / "SUMMARY.md", render_summary_markdown(final_payload))

    if not quiet:
        ov = final_payload["overall"]
        print(
            f"[eval] DONE: {ov['trials_passed']}/{ov['trials_total']} trials passed "
            f"({ov['trial_pass_rate']*100:.1f}%), mean_score={ov['mean_score']*100:.1f}%. "
            f"Summary: {out_dir / 'SUMMARY.md'}",
            flush=True,
        )
    return final_payload


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run Ravel agent-tooling failure evals in isolated sandboxes."
    )
    parser.add_argument(
        "--runner",
        choices=sorted(RUNNERS.keys()),
        default="codex",
        help="Agent runner backend (default: codex)",
    )
    parser.add_argument("--model", default=None, help="Optional model override for the runner")
    parser.add_argument(
        "--variant",
        default="baseline",
        help="Overlay variant name under env/variants/ or directory path (default: baseline)",
    )
    parser.add_argument(
        "--cases",
        default="all",
        help="Case selector: 'all', glob (e.g. 'canary-*'), or comma-separated globs",
    )
    parser.add_argument(
        "--cases-dir",
        type=Path,
        default=None,
        help="Override cases directory (default: evals/agent-tooling/cases)",
    )
    parser.add_argument("--workers", type=int, default=2, help="Parallel worker count (default: 2)")
    parser.add_argument("--trials", type=int, default=1, help="Trials per case (default: 1)")
    parser.add_argument("--timeout", type=int, default=180, help="Per-trial timeout in seconds (default: 180)")
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Output directory for durable trial artifacts, results.json, and SUMMARY.md",
    )
    parser.add_argument(
        "--keep-sandboxes",
        action="store_true",
        help="Keep temp sandbox directories after trials finish (for debugging)",
    )
    parser.add_argument("--quiet", action="store_true", help="Suppress progress lines")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.out is None:
        stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%d-%H%M%S")
        out_dir = Path("/tmp") / f"ravel-eval-{args.variant}-{args.runner}-{stamp}"
    else:
        out_dir = args.out

    run_suite(
        runner_name=args.runner,
        variant=args.variant,
        cases_selector=args.cases,
        workers=args.workers,
        trials=args.trials,
        timeout=args.timeout,
        out_dir=out_dir,
        model=args.model,
        cases_dir=args.cases_dir,
        keep_sandboxes=args.keep_sandboxes,
        quiet=args.quiet,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
