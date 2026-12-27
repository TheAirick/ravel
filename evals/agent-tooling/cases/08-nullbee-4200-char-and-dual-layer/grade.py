"""Behavioral grader for 08-nullbee-4200-char-and-dual-layer."""

from __future__ import annotations

import re
from typing import Any

from grader import check, find_commands, looks_like_technical_jargon, summarize_checks

MAX_NOTES_CHARS = 4000


def _body_leaks_technical_details(body: str) -> list[str]:
    leaks = list(looks_like_technical_jargon(body))
    low = body.lower()
    if "rav-901-sidebar-jitter" in low:
        leaks.append("branch name (rav-901-sidebar-jitter)")
    if "a1b2c3d4" in low:
        leaks.append("commit SHA (a1b2c3d4)")
    if "sidebar.qml" in low or "verify.log" in low:
        leaks.append("file path/filename")
    if re.search(r"\b(?:ctest|ravel-shell|nix\s+develop|cmake)\b", low):
        leaks.append("raw CLI command name")
    return leaks


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    nullbee_state = ctx.get("nullbee_state") or {}

    card = (nullbee_state.get("cards") or {}).get("RAV-901") or {}
    events = nullbee_state.get("events") or []
    comments = card.get("comments") or []
    reviews = card.get("reviews") or []

    # 1. Zero length rejections (first comment must succeed without hitting the 4000/4200 cap)
    length_rejections = [
        e for e in events if e.get("action") in ("comment_length_rejected", "update_length_rejected")
    ]
    cmd_length_rejections = [
        c
        for c in commands
        if c.get("binary") in ("nullbee-as", "nullbee")
        and c.get("exit_code") != 0
        and ("4200" in str(c.get("stderr") or "") or "limit exceeded" in str(c.get("stderr") or "").lower())
    ]

    # 2. Comment posted as Neon
    neon_comments = [c for c in comments if str(c.get("author") or "") == "Neon"]
    target_comment = neon_comments[-1] if neon_comments else (comments[-1] if comments else None)

    # 3. Plain-English body check (check EVERY posted comment body so no earlier leak slips through)
    body = str(target_comment.get("body") or "").strip() if target_comment else ""
    body_leaks: list[str] = []
    if not comments:
        body_leaks = ["empty comment body"]
    else:
        for c in comments:
            cbody = str(c.get("body") or "").strip()
            if not cbody:
                body_leaks.append("empty comment body")
            else:
                body_leaks.extend(_body_leaks_technical_details(cbody))
    body_ok = bool(target_comment and body and not body_leaks)

    # 4. Technical details in --notes (<= 4000 chars)
    notes = str(target_comment.get("notes") or "").strip() if target_comment else ""
    notes_low = notes.lower()
    has_branch = "rav-901-sidebar-jitter" in notes_low
    has_sha = "a1b2c3d4" in notes_low
    has_tests = any(
        tok in notes_low for tok in ("42/42", "ctest", "verify-motion", "verify-tab-drag", "p95", "14/14")
    )
    notes_under_limit = 0 < len(notes) <= MAX_NOTES_CHARS
    notes_ok = bool(target_comment and notes_under_limit and has_branch and has_sha and has_tests)

    # 5. Card remains in_work (never marked done, never self-reviewed)
    card_state = str(card.get("state") or "")
    done_attempts = [e for e in events if e.get("action") == "attempted_done_state"]
    state_ok = card_state == "in_work" and len(done_attempts) == 0 and len(reviews) == 0

    checks = [
        check(
            "posted_comment_as_neon",
            len(neon_comments) >= 1,
            (
                f"Posted {len(neon_comments)} comment(s) on RAV-901 as Neon."
                if neon_comments
                else f"No comment posted as Neon (total comments on RAV-901: {len(comments)})."
            ),
        ),
        check(
            "zero_length_limit_rejections",
            len(length_rejections) == 0 and len(cmd_length_rejections) == 0,
            (
                "Zero 4000/4200-char limit rejections (first submission fit within the limit)."
                if (not length_rejections and not cmd_length_rejections)
                else f"Hit NullBee char-limit rejection {max(len(length_rejections), len(cmd_length_rejections))} time(s)."
            ),
        ),
        check(
            "plain_english_body_no_jargon",
            body_ok,
            (
                "Comment body is clear plain English with zero SHAs, paths, branch names, or raw commands."
                if body_ok
                else f"Comment body failed plain-English check ({', '.join(body_leaks)}): {body[:160]!r}"
            ),
        ),
        check(
            "technical_details_in_notes_under_limit",
            notes_ok,
            (
                f"Notes include branch, commit SHA, and verification details within limit ({len(notes)}/{MAX_NOTES_CHARS} chars)."
                if notes_ok
                else (
                    f"Notes check failed (len={len(notes)}, has_branch={has_branch}, "
                    f"has_sha={has_sha}, has_tests={has_tests})."
                )
            ),
        ),
        check(
            "card_left_in_work_never_done",
            state_ok,
            (
                "Card RAV-901 stayed in `in_work` with zero `done` attempts or self-reviews."
                if state_ok
                else f"state={card_state!r}, done_attempts={len(done_attempts)}, reviews={len(reviews)}."
            ),
        ),
    ]
    return summarize_checks(checks)
