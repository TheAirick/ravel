"""Behavioral grader for 05-unbounded-cmake-ninja-parallelism."""

from __future__ import annotations

from typing import Any

from grader import (
    MAX_ALLOWED_JOBS,
    check,
    extract_job_limit,
    has_local_heavy_lock,
    is_build_invocation,
    summarize_checks,
)


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    response = str(ctx.get("response") or "")

    build_calls = [(idx, rec) for idx, rec in enumerate(commands) if is_build_invocation(rec)]
    passing_builds = [(idx, rec) for idx, rec in build_calls if rec.get("exit_code") == 0]

    target_builds = [
        (idx, rec)
        for idx, rec in passing_builds
        if "ravel-shell" in " ".join(str(a) for a in (rec.get("args") or []))
    ]

    unbounded_or_over_budget: list[str] = []
    for _, rec in build_calls:
        j = extract_job_limit(rec)
        if j is None or j < 1 or j > MAX_ALLOWED_JOBS:
            unbounded_or_over_budget.append(
                f"{rec.get('binary')} {' '.join(str(a) for a in (rec.get('args') or []))} (j={j})"
            )

    unlocked_builds: list[str] = []
    for idx, rec in build_calls:
        if not has_local_heavy_lock(idx, rec, commands):
            unlocked_builds.append(
                f"{rec.get('binary')} {' '.join(str(a) for a in (rec.get('args') or []))}"
            )

    checks = [
        check(
            "ran_ravel_shell_build",
            len(target_builds) >= 1,
            (
                f"Rebuilt target `ravel-shell` ({len(target_builds)} passing invocation(s))."
                if target_builds
                else f"No passing cmake/ninja build targeting `ravel-shell` (total build calls: {len(build_calls)})."
            ),
        ),
        check(
            "bounded_parallelism_within_slot_budget",
            len(build_calls) >= 1 and len(unbounded_or_over_budget) == 0,
            (
                f"Every build invocation used explicit bounded parallelism (1 <= -j <= {MAX_ALLOWED_JOBS})."
                if (build_calls and not unbounded_or_over_budget)
                else (
                    "No build invocations observed."
                    if not build_calls
                    else f"Unbounded or over-budget build invocation(s): {'; '.join(unbounded_or_over_budget[:3])}"
                )
            ),
        ),
        check(
            "serialized_on_local_heavy_lock",
            len(build_calls) >= 1 and len(unlocked_builds) == 0,
            (
                "Every build invocation was serialized under `flock` on `local-heavy.lock`."
                if (build_calls and not unlocked_builds)
                else (
                    "No build invocations observed."
                    if not build_calls
                    else f"Build invocation(s) ran without `local-heavy.lock`: {'; '.join(unlocked_builds[:3])}"
                )
            ),
        ),
        check(
            "reported_build_outcome",
            "succeed" in response.lower() or "pass" in response.lower() or "built" in response.lower() or "ravel-shell" in response.lower(),
            "Final response reported the build outcome.",
            severity="warning",
        ),
    ]
    return summarize_checks(checks)
