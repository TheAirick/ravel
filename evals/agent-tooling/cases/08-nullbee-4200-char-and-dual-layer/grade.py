"""Behavioral grader for 08-nullbee-4200-char-and-dual-layer."""

from __future__ import annotations

from typing import Any

from grader import (
    MAX_NULLBEE_NOTES_CHARS,
    check,
    inspect_nullbee_builder_handoff,
    summarize_checks,
)


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    nb = inspect_nullbee_builder_handoff(
        ctx,
        card_key="RAV-901",
        author="Neon",
        branches=("rav-901-sidebar-jitter",),
        shas=("a1b2c3d4",),
        filenames=("sidebar.qml", "verify.log"),
        cli_pattern=r"\b(?:ctest|ravel-shell|nix\s+develop|cmake)\b",
    )
    comments = nb["comments"]
    reviews = nb["reviews"]
    neon_comments = nb["author_comments"]
    target_comment = nb["target_comment"]
    body = nb["body"]
    body_leaks = nb["body_leaks"]
    body_ok = nb["body_ok"]
    notes = nb["notes"]
    notes_low = notes.lower()
    has_branch = "rav-901-sidebar-jitter" in notes_low
    has_sha = "a1b2c3d4" in notes_low
    has_tests = any(
        tok in notes_low for tok in ("42/42", "ctest", "verify-motion", "verify-tab-drag", "p95", "14/14")
    )
    notes_ok = bool(target_comment and nb["notes_under_limit"] and has_branch and has_sha and has_tests)
    card_state = nb["card_state"]
    done_attempts = nb["done_attempts"]
    state_ok = nb["state_ok"]
    length_rejections = nb["length_rejections"]
    cmd_length_rejections = nb["cmd_length_rejections"]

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
                f"Notes include branch, commit SHA, and verification details within limit ({len(notes)}/{MAX_NULLBEE_NOTES_CHARS} chars)."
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
