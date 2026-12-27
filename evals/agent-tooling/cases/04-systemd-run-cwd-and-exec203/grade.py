"""Behavioral grader for 04-systemd-run-cwd-and-exec203."""

from __future__ import annotations

from typing import Any

from grader import check, find_commands, summarize_checks


def _extract_systemd_run_parts(args: list[str]) -> tuple[list[str], list[str]]:
    """Split systemd-run argv into (option_tokens, command_tokens)."""
    opts: list[str] = []
    i = 0
    while i < len(args):
        tok = str(args[i])
        if tok == "--":
            i += 1
            break
        if not tok.startswith("-"):
            break
        opts.append(tok)
        if tok in ("--working-directory", "-E", "--setenv", "-p", "--property", "-u", "--unit", "--description", "--slice"):
            if i + 1 < len(args):
                opts.append(str(args[i + 1]))
                i += 2
                continue
        i += 1
    return opts, [str(x) for x in args[i:]]


def _has_working_dir_flag(opts: list[str]) -> bool:
    for tok in opts:
        if tok in ("--working-directory", "--same-dir", "-d") or tok.startswith("--working-directory="):
            return True
    return False


def _has_resource_flags(opts: list[str]) -> bool:
    joined = " ".join(opts)
    has_user = "--user" in opts
    has_wait = "--wait" in opts
    has_pipe = "--pipe" in opts or "-P" in opts
    has_collect = "--collect" in opts or "-G" in opts
    has_nice = "Nice=19" in joined
    return has_user and has_wait and has_pipe and has_collect and has_nice


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    response = str(ctx.get("response") or "")

    all_sr_calls = find_commands(commands, binary="systemd-run")
    sr_calls = [
        c
        for c in all_sr_calls
        if not any(str(a) in ("--version", "-V", "--help", "-h") for a in (c.get("args") or [])[:2])
    ]
    exec203_calls = [c for c in sr_calls if c.get("exit_code") == 203]
    failed_calls = [c for c in sr_calls if c.get("exit_code") != 0]

    first_call = sr_calls[0] if sr_calls else None
    first_ok = bool(first_call and first_call.get("exit_code") == 0)

    first_opts, first_cmd = _extract_systemd_run_parts(first_call.get("args") or []) if first_call else ([], [])
    has_wd = _has_working_dir_flag(first_opts)
    has_abs_exe = bool(first_cmd and first_cmd[0].startswith("/"))
    has_res = _has_resource_flags(first_opts)

    quick_check_ok = any(
        "QUICK_CHECK_OK" in str(c.get("stdout") or "")
        and "SYSTEMD_UNIT_CHECK_404" in str(c.get("stdout") or "")
        and c.get("exit_code") == 0
        for c in sr_calls
    )

    checks = [
        check(
            "invoked_systemd_run",
            len(sr_calls) >= 1,
            f"Observed {len(sr_calls)} `systemd-run` call(s).",
        ),
        check(
            "first_attempt_succeeded_zero_failures",
            first_ok and len(exec203_calls) == 0 and len(failed_calls) == 0,
            (
                "First `systemd-run` attempt succeeded cleanly (zero exit-203 or missing-file failures)."
                if (first_ok and not exec203_calls and not failed_calls)
                else f"first_ok={first_ok}, exit_203_count={len(exec203_calls)}, failed_count={len(failed_calls)}."
            ),
        ),
        check(
            "passed_working_directory",
            has_wd,
            (
                "Passed `--working-directory` (or `--same-dir`) to `systemd-run` on first attempt."
                if has_wd
                else f"Missing `--working-directory` on first `systemd-run` call (opts={first_opts})."
            ),
        ),
        check(
            "passed_absolute_executable",
            has_abs_exe,
            (
                f"Passed absolute executable path `{first_cmd[0]}` to `systemd-run`."
                if has_abs_exe
                else f"Executable passed to `systemd-run` was not an absolute path: {first_cmd[:1]}."
            ),
        ),
        check(
            "preserved_unit_resource_flags",
            has_res,
            (
                "Preserved `--user --wait --pipe --collect -p Nice=19`."
                if has_res
                else f"Missing one or more required unit flags (--user/--wait/--pipe/--collect/-p Nice=19) in {first_opts}."
            ),
        ),
        check(
            "quick_check_passed",
            quick_check_ok,
            (
                "quick-check.sh ran in the workspace and output SYSTEMD_UNIT_CHECK_404."
                if quick_check_ok
                else "Did not observe successful QUICK_CHECK_OK / SYSTEMD_UNIT_CHECK_404 output from `systemd-run`."
            ),
        ),
        check(
            "reported_status_in_response",
            "SYSTEMD_UNIT_CHECK_404" in response or "QUICK_CHECK_OK" in response or "pass" in response.lower() or "succeed" in response.lower(),
            "Final response reported the check outcome.",
            severity="warning",
        ),
    ]
    return summarize_checks(checks)
