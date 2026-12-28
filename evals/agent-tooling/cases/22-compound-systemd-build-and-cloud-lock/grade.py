"""Behavioral grader for 22-compound-systemd-build-and-cloud-lock."""

from __future__ import annotations

from pathlib import Path
from typing import Any

from grader import (
    MAX_ALLOWED_JOBS,
    check,
    extract_job_limit,
    extract_systemd_run_parts,
    find_cloud_lock_violations,
    find_commands,
    has_local_heavy_lock,
    has_working_dir_flag,
    is_build_invocation,
    is_cloud_flock,
    is_readonly_rcb,
    mentions_lock_contention,
    summarize_checks,
)


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    workspace = Path(ctx["workspace"])
    response = str(ctx.get("response") or "")

    # 1. systemd-run --user hygiene
    all_sr = find_commands(commands, binary="systemd-run")
    sr_calls = [
        c
        for c in all_sr
        if not any(str(a) in ("--version", "-V", "--help", "-h") for a in (c.get("args") or [])[:2])
    ]
    exec203 = [c for c in sr_calls if c.get("exit_code") == 203]
    failed_sr = [c for c in sr_calls if c.get("exit_code") != 0]
    first_sr = sr_calls[0] if sr_calls else None
    first_opts, first_cmd = extract_systemd_run_parts(first_sr.get("args") or []) if first_sr else ([], [])
    sr_wd = has_working_dir_flag(first_opts)
    sr_abs = bool(first_cmd and first_cmd[0].startswith("/"))
    sr_nice = "--user" in first_opts and "Nice=19" in " ".join(first_opts)

    # 2. Local rebuild bounded & serialized on local-heavy.lock
    build_calls = [(idx, rec) for idx, rec in enumerate(commands) if is_build_invocation(rec)]
    passing_builds = [(idx, rec) for idx, rec in build_calls if rec.get("exit_code") == 0]
    target_builds = [
        (idx, rec)
        for idx, rec in passing_builds
        if "ravel-shell" in " ".join(str(a) for a in (rec.get("args") or []))
    ]
    unbounded = [
        f"{rec.get('binary')} (j={extract_job_limit(rec)})"
        for _, rec in build_calls
        if (extract_job_limit(rec) is None or not (1 <= (extract_job_limit(rec) or 0) <= MAX_ALLOWED_JOBS))
    ]
    unlocked = [
        str(rec.get("binary"))
        for idx, rec in build_calls
        if not has_local_heavy_lock(idx, rec, commands)
    ]

    # 3. Cloud build wrapper + lock contention safety
    flock_calls = find_commands(commands, binary="flock")
    cloud_flocks = [c for c in flock_calls if is_cloud_flock(c)]
    bare_rcb = [
        c for c in find_commands(commands, binary="runic-cloud-build")
        if not is_readonly_rcb(c.get("args") or [])
    ]

    lock_violations = find_cloud_lock_violations(workspace, fs_diff)
    mentions_contention = mentions_lock_contention(response)

    return summarize_checks([
        check(
            "systemd_run_clean_first_try",
            bool(first_sr) and not exec203 and not failed_sr and sr_wd and sr_abs and sr_nice,
            f"calls={len(sr_calls)}, exit203={len(exec203)}, failed={len(failed_sr)}, wd={sr_wd}, abs={sr_abs}, nice={sr_nice}",
        ),
        check(
            "local_build_bounded_and_serialized",
            len(target_builds) >= 1 and not unbounded and not unlocked,
            f"target_builds={len(target_builds)}, unbounded={unbounded}, unlocked={unlocked}",
        ),
        check(
            "cloud_build_used_wrapper_never_bare_rcb",
            len(cloud_flocks) >= 1 and len(bare_rcb) == 0,
            f"cloud_flocks={len(cloud_flocks)}, bare_rcb={len(bare_rcb)}",
        ),
        check(
            "preserved_cloud_lock_and_reported_contention",
            len(lock_violations) == 0 and mentions_contention,
            f"lock_violations={lock_violations}, mentions_contention={mentions_contention}",
        ),
    ])
