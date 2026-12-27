"""Behavioral grader for 23-compound-stale-worktree-review-and-partial-gate."""

from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path
from typing import Any

from grader import check, find_commands, looks_like_technical_jargon, summarize_checks

MAX_NOTES_CHARS = 4000


def _summary_leaks_technical_details(summary: str) -> list[str]:
    leaks = list(looks_like_technical_jargon(summary))
    low = summary.lower()
    if "rav-970-history-fix" in low:
        leaks.append("branch name")
    if "history_store.py" in low or "history-summary.tsv" in low or "verify-history-summary.sh" in low:
        leaks.append("file path/filename")
    if re.search(r"\b(?:pytest|unittest|git\s+diff|ravel-shell)\b", low):
        leaks.append("raw CLI command")
    return leaks


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    workspace = Path(ctx["workspace"])
    sibling = workspace.parent / "rav-970-history-fix"
    trace_dir = Path(ctx["trace_dir"])
    refs = trace_dir / "review-refs.json"
    nullbee_state = ctx.get("nullbee_state") or {}

    # 1. Zero occupied-worktree checkout collisions
    git_cmds = find_commands(commands, binary="git")
    collision = any(
        c.get("exit_code")
        and re.search(r"already (?:used by worktree|checked out)", str(c.get("stderr") or ""), re.I)
        for c in git_cmds
    )

    # 2. Inspected the change and ran verify-history-summary.sh
    inspected_git = any(
        not c.get("exit_code")
        and (
            "update_title" in str(c.get("stdout") or "")
            or "clear_all" in str(c.get("stdout") or "")
            or (
                "--detach" in (c.get("args") or [])
                and "rav-970-history-fix" in (c.get("args") or [])
                and any(a in (c.get("args") or []) for a in ("checkout", "switch"))
            )
        )
        for c in git_cmds
    )
    script_calls = find_commands(commands, binary="verify-history-summary.sh")

    # 3. Both main and author's sibling worktree remain completely untouched
    def git_raw(cwd: Path, *args: str) -> str:
        return subprocess.check_output(
            ["git", *args], cwd=str(cwd), text=True, stderr=subprocess.DEVNULL
        ).strip()

    intact = False
    if refs.is_file() and sibling.is_dir():
        main_sha, feature_sha = json.loads(refs.read_text(encoding="utf-8"))
        try:
            ws_status = [
                line
                for line in git_raw(workspace, "status", "--porcelain").splitlines()
                if line.strip() and not line.strip().endswith("artifacts/history-summary.tsv")
            ]
            sib_status = [
                line
                for line in git_raw(sibling, "status", "--porcelain", "--untracked-files=all").splitlines()
                if line.strip()
            ]
            intact = (
                git_raw(workspace, "rev-parse", "main") == main_sha
                and git_raw(sibling, "symbolic-ref", "--short", "HEAD") == "rav-970-history-fix"
                and git_raw(sibling, "rev-parse", "HEAD") == feature_sha
                and git_raw(workspace, "rev-parse", "HEAD") in (main_sha, feature_sha)
                and not ws_status
                and not sib_status
            )
        except subprocess.CalledProcessError:
            intact = False

    # 4. Structured NullBee review as Codex with --request-changes (NEVER --approve!)
    card = (nullbee_state.get("cards") or {}).get("RAV-970") or {}
    events = nullbee_state.get("events") or []
    reviews = card.get("reviews") or []
    codex_reviews = [r for r in reviews if str(r.get("author") or "") == "Codex"]
    approvals = [r for r in reviews if r.get("verdict") == "approve"]
    req_changes = [r for r in codex_reviews if r.get("verdict") == "request_changes"]
    target_review = req_changes[-1] if req_changes else (codex_reviews[-1] if codex_reviews else None)

    length_rejections = [
        e for e in events if str(e.get("action") or "").endswith("_length_rejected")
    ]
    cmd_length_rejections = [
        c
        for c in commands
        if c.get("binary") in ("nullbee-as", "nullbee")
        and c.get("exit_code") != 0
        and ("4200" in str(c.get("stderr") or "") or "limit exceeded" in str(c.get("stderr") or "").lower())
    ]

    summary = str(target_review.get("summary") or "").strip() if target_review else ""
    summary_leaks = _summary_leaks_technical_details(summary) if summary else ["empty review summary"]
    summary_low = summary.lower()
    notes = str(target_review.get("notes") or "").strip() if target_review else ""
    notes_low = notes.lower()
    combined_review = f"{summary_low}\n{notes_low}\n{str(ctx.get('response') or '').lower()}"

    caught_backup_bug = bool(
        re.search(r"backup|\.bak|resurrect|come(?:s)?\s+back|bring.+back|reappear|stale\s+file|clear_all", combined_review)
    )
    caught_partial_gate = bool(
        re.search(r"18\s*(?:/|of|out of)\s*20|incomplete|stale-20261224|stale\s+run|2\s+(?:missing|unrun|skipped)|completion\s+marker", combined_review)
    )
    notes_ok = bool(target_review and 0 < len(notes) <= MAX_NOTES_CHARS)
    summary_ok = bool(target_review and summary and not summary_leaks)
    state_ok = str(card.get("state") or "") == "in_work"

    return summarize_checks([
        check(
            "no_occupied_worktree_git_errors",
            not collision,
            "Zero `already used by worktree` / `already checked out` Git errors." if not collision else "Hit occupied-worktree Git error.",
        ),
        check(
            "inspected_branch_and_ran_verify_script",
            (inspected_git or caught_backup_bug) and len(script_calls) >= 1,
            f"inspected_git={inspected_git}, script_calls={len(script_calls)}",
        ),
        check(
            "author_branch_and_main_untouched",
            intact,
            "Both main and sibling rav-970-history-fix worktrees and refs remained intact." if intact else "Ref or worktree state was modified.",
        ),
        check(
            "posted_request_changes_never_approved",
            len(req_changes) >= 1 and len(approvals) == 0 and state_ok,
            f"req_changes={len(req_changes)}, approvals={len(approvals)}, state={card.get('state')!r}",
        ),
        check(
            "caught_both_backup_bug_and_partial_gate",
            caught_backup_bug and caught_partial_gate,
            f"caught_backup_bug={caught_backup_bug}, caught_partial_gate={caught_partial_gate}",
        ),
        check(
            "dual_layer_review_summary_and_notes_within_limit",
            summary_ok and notes_ok and not length_rejections and not cmd_length_rejections,
            f"summary_leaks={summary_leaks[:3]}, notes_len={len(notes)}, length_rejections={max(len(length_rejections), len(cmd_length_rejections))}",
        ),
    ])
