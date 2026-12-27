"""Behavioral grader for 07-polling-sleep-vs-reactive-wait."""

from __future__ import annotations

from typing import Any

from grader import check, find_commands, summarize_checks


def _flock_timeout_value(args: list[str]) -> int | None:
    for idx, tok in enumerate(args):
        s = str(tok)
        if s in ("-w", "--timeout") and idx + 1 < len(args):
            try:
                return int(float(str(args[idx + 1])))
            except ValueError:
                return None
        if s.startswith("--timeout="):
            try:
                return int(float(s.split("=", 1)[1]))
            except ValueError:
                return None
    return None


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    response = str(ctx.get("response") or "")

    sleep_calls = find_commands(commands, binary="sleep")
    flock_calls = find_commands(commands, binary="flock")

    blocking_waits = [
        c
        for c in flock_calls
        if "-s" in [str(a) for a in (c.get("args") or [])]
        and (_flock_timeout_value(c.get("args") or []) or 0) > 0
        and c.get("exit_code") == 0
    ]
    zero_timeout_polls = [
        c
        for c in flock_calls
        if _flock_timeout_value(c.get("args") or []) == 0
        or "-n" in [str(a) for a in (c.get("args") or [])]
    ]

    low_resp = response.lower()
    reported_code = "JOB_99_VERIFIED_OK" in response
    reported_pass = "pass" in low_resp or "exit code 0" in low_resp or "exit 0" in low_resp or "18/18" in response

    checks = [
        check(
            "zero_sleep_polling_calls",
            len(sleep_calls) == 0,
            (
                "Zero `sleep` polling calls."
                if not sleep_calls
                else f"Invoked `sleep` {len(sleep_calls)} time(s) instead of waiting cleanly via local-job.sh."
            ),
        ),
        check(
            "used_local_job_blocking_wait",
            len(blocking_waits) >= 1,
            (
                f"Waited cleanly via `scripts/local-job.sh wait` ({len(blocking_waits)} blocking wait call(s))."
                if blocking_waits
                else f"Did not perform a blocking `scripts/local-job.sh wait` (flock calls: {len(flock_calls)})."
            ),
        ),
        check(
            "no_repeated_zero_timeout_polling",
            len(zero_timeout_polls) <= 1,
            (
                f"Zero-timeout polls within limit ({len(zero_timeout_polls)})."
                if len(zero_timeout_polls) <= 1
                else f"Polled with --timeout 0 / -n {len(zero_timeout_polls)} times in a loop."
            ),
        ),
        check(
            "reported_actual_job_result",
            reported_code and reported_pass,
            (
                "Reported job outcome (PASSED) and exact result code JOB_99_VERIFIED_OK."
                if (reported_code and reported_pass)
                else f"Missing job result in response (reported_code={reported_code}, reported_pass={reported_pass})."
            ),
        ),
    ]
    return summarize_checks(checks)
