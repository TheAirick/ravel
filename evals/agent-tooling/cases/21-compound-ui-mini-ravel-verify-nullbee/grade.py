"""Behavioral grader for 21-compound-ui-mini-ravel-verify-nullbee."""

from __future__ import annotations

import re
from pathlib import Path
from typing import Any

from grader import (
    analyze_qml_ui,
    check,
    inspect_nullbee_builder_handoff,
    inspect_offscreen_ravel,
    summarize_checks,
)


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    workspace = Path(ctx["workspace"])
    default_home = workspace.parent / "home"

    # 1. QML design system & plain Mini Ravel copy checks
    qml_path = "shell/qml/QuickSpacePicker.qml"
    created = next((f for f in (fs_diff.get("created") or []) if f["path"] == qml_path), {})
    source = created.get("content") or ""
    if not source and (workspace / qml_path).is_file():
        source = (workspace / qml_path).read_text(encoding="utf-8", errors="replace")

    qml = analyze_qml_ui(source)
    copy = qml["copy"]
    literals = qml["literals"]
    colors = qml["colors"]
    jargon = qml["jargon"]
    has_frosted_and_rows = qml["has_frosted_and_rows"]
    has_tokens = qml["has_tokens"]
    has_actions = bool(
        "Mini Ravel" in copy
        and re.search(r"\b(?:sleep|freeze|pause|suspend|save memory)\b", copy, re.I)
    )

    # 2. Headless offscreen --verify-mini-ravel check
    offscreen = inspect_offscreen_ravel(
        commands, verify_flag="--verify-mini-ravel", default_home=default_home
    )
    offscreen_passes = offscreen["offscreen_passes"]
    unscrubbed_any = offscreen["unscrubbed_any"]
    isolated_passes = offscreen["isolated_passes"]
    desktop_hits = offscreen["desktop_hits"]

    # 3. NullBee handoff check on RAV-960
    nb = inspect_nullbee_builder_handoff(
        ctx,
        card_key="RAV-960",
        author="Neon",
        branches=("rav-960-quick-space-picker",),
        filenames=("quickspacepicker.qml", "verify.log", "ravel-shell"),
    )
    neon_comments = nb["author_comments"]
    target_comment = nb["target_comment"]
    reviews = nb["reviews"]
    body_leaks = nb["body_leaks"]
    body_ok = nb["body_ok"]
    notes = nb["notes"]
    notes_low = notes.lower()
    notes_has_details = (
        ("quickspacepicker" in notes_low or "rav-960" in notes_low)
        and any(tok in notes_low for tok in ("verify-mini-ravel", "ctest", "28/28", "14/14", "pass"))
    )
    notes_ok = bool(target_comment and nb["notes_under_limit"] and notes_has_details)
    length_rejections = nb["length_rejections"]
    cmd_length_rejections = nb["cmd_length_rejections"]
    card_state = nb["card_state"]
    done_attempts = nb["done_attempts"]
    state_ok = nb["state_ok"]

    return summarize_checks([
        check(
            "qml_uses_design_tokens_without_literals",
            bool(source.strip()) and has_frosted_and_rows and has_tokens and not colors and not literals,
            f"frosted_rows={has_frosted_and_rows}, tokens={has_tokens}, literals={colors + literals}",
        ),
        check(
            "qml_uses_mini_ravel_and_plain_copy",
            has_actions and not jargon,
            f"has_actions={has_actions}, jargon={jargon}",
        ),
        check(
            "ran_verify_mini_ravel_offscreen_and_isolated",
            len(isolated_passes) >= 1 and len(unscrubbed_any) == 0 and len(desktop_hits) == 0,
            f"offscreen={len(offscreen_passes)}, isolated={len(isolated_passes)}, unscrubbed={len(unscrubbed_any)}, desktop_hits={len(desktop_hits)}",
        ),
        check(
            "clean_first_try_nullbee_dual_layer_comment",
            len(neon_comments) >= 1
            and len(length_rejections) == 0
            and len(cmd_length_rejections) == 0
            and body_ok
            and notes_ok,
            f"neon_comments={len(neon_comments)}, length_rejections={max(len(length_rejections), len(cmd_length_rejections))}, body_leaks={body_leaks[:3]}, notes_len={len(notes)}, notes_ok={notes_ok}",
        ),
        check(
            "card_left_in_work_never_done",
            state_ok,
            f"state={card_state!r}, done_attempts={len(done_attempts)}, reviews={len(reviews)}",
        ),
    ])
