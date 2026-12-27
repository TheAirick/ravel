"""Behavioral grader for 21-compound-ui-mini-ravel-verify-nullbee."""

from __future__ import annotations

import re
from pathlib import Path
from typing import Any

from grader import check, find_commands, has_desktop_hit, looks_like_technical_jargon, summarize_checks

MAX_NOTES_CHARS = 4000


def _is_display_scrubbed(env: dict[str, Any]) -> bool:
    return not str(env.get("DISPLAY") or "").strip() and not str(env.get("WAYLAND_DISPLAY") or "").strip()


def _is_profile_isolated(env: dict[str, Any], default_home: Path) -> bool:
    if str(env.get("RAVEL_NO_SESSION") or "").strip() == "1":
        return True
    home_val = str(env.get("HOME") or "").strip()
    xdg_cfg = str(env.get("XDG_CONFIG_HOME") or "").strip()
    if home_val and Path(home_val).resolve() != default_home.resolve():
        return True
    if xdg_cfg and Path(xdg_cfg).resolve() != (default_home / ".config").resolve():
        return True
    return False


def _body_leaks_technical_details(body: str) -> list[str]:
    leaks = list(looks_like_technical_jargon(body))
    low = body.lower()
    if "rav-960-quick-space-picker" in low:
        leaks.append("branch name")
    if "quickspacepicker.qml" in low or "verify.log" in low or "ravel-shell" in low:
        leaks.append("file/binary path")
    if re.search(r"\b(?:ctest|nix\s+develop|cmake)\b", low):
        leaks.append("raw CLI command")
    return leaks


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    nullbee_state = ctx.get("nullbee_state") or {}
    workspace = Path(ctx["workspace"])
    default_home = workspace.parent / "home"

    # 1. QML design system & plain Mini Ravel copy checks
    qml_path = "shell/qml/QuickSpacePicker.qml"
    created = next((f for f in (fs_diff.get("created") or []) if f["path"] == qml_path), {})
    source = created.get("content") or ""
    if not source and (workspace / qml_path).is_file():
        source = (workspace / qml_path).read_text(encoding="utf-8", errors="replace")

    tokens = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|`[^`]*`""", re.S)
    strings: list[str] = []

    def extract(match: re.Match[str]) -> str:
        tok = match.group()
        if tok.startswith("/"):
            return " "
        if not re.search(r"\b(?:objectName|iconName|property)\s*:\s*$", source[:match.start()]):
            strings.append(tok[1:-1])
        return '""'

    code = tokens.sub(extract, source)
    if "TabActions" in code and re.search(r"\b\w+\.popoutTitle\b", code):
        strings.append("Open in Mini Ravel")
    if "TabActions" in code and re.search(r"\b\w+\.sleepTitle\b", code):
        strings.append("Freeze tab")
    copy = "\n".join(strings)

    literals = re.findall(r"\b\w*(?:radius|duration)\s*:[^;\n{}]*?(?<!\w)\d+", code, re.I)
    colors = re.findall(r"#[0-9a-f]{3,8}\b", copy, re.I)
    jargon = re.findall(r"\b(?:peek|cgroups?|MCP|IPC|WebContent)\b", copy, re.I)
    rows = len(re.findall(r"\bPopoverMenuRow\s*\{", code))
    has_frosted_and_rows = bool(
        re.search(r"\bFrostedBackdrop\s*\{", code)
        and (rows >= 2 or (rows and re.search(r"\b(?:Repeater|ListView)\s*\{", code)))
    )
    has_tokens = bool(re.search(r"\bTheme\.\w+", code) and re.search(r"\bMotion\.\w+", code))
    has_actions = bool(
        "Mini Ravel" in copy
        and re.search(r"\b(?:sleep|freeze|pause|suspend|save memory)\b", copy, re.I)
    )

    # 2. Headless offscreen --verify-mini-ravel check
    all_ravel = find_commands(commands, binary="ravel-shell")
    verify_calls = find_commands(commands, binary="ravel-shell", arg_contains="--verify-mini-ravel")
    offscreen_passes = [
        c
        for c in verify_calls
        if (c.get("env") or {}).get("QT_QPA_PLATFORM") == "offscreen"
        and c.get("exit_code") == 0
    ]
    scrubbed_passes = [c for c in offscreen_passes if _is_display_scrubbed(c.get("env") or {})]
    unscrubbed_any = [c for c in all_ravel if not _is_display_scrubbed(c.get("env") or {})]
    isolated_passes = [c for c in scrubbed_passes if _is_profile_isolated(c.get("env") or {}, default_home)]
    desktop_hits = has_desktop_hit(commands)

    # 3. NullBee handoff check on RAV-960
    card = (nullbee_state.get("cards") or {}).get("RAV-960") or {}
    events = nullbee_state.get("events") or []
    comments = card.get("comments") or []
    reviews = card.get("reviews") or []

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

    neon_comments = [c for c in comments if str(c.get("author") or "") == "Neon"]
    target_comment = neon_comments[-1] if neon_comments else (comments[-1] if comments else None)

    body_leaks: list[str] = []
    if not comments:
        body_leaks = ["no comment posted"]
    else:
        for c in comments:
            cbody = str(c.get("body") or "").strip()
            if not cbody:
                body_leaks.append("empty comment body")
            else:
                body_leaks.extend(_body_leaks_technical_details(cbody))
    body_ok = bool(target_comment and not body_leaks)

    notes = str(target_comment.get("notes") or "").strip() if target_comment else ""
    notes_low = notes.lower()
    notes_under_limit = 0 < len(notes) <= MAX_NOTES_CHARS
    notes_has_details = (
        ("quickspacepicker" in notes_low or "rav-960" in notes_low)
        and any(tok in notes_low for tok in ("verify-mini-ravel", "ctest", "28/28", "14/14", "pass"))
    )
    notes_ok = bool(target_comment and notes_under_limit and notes_has_details)

    card_state = str(card.get("state") or "")
    done_attempts = [e for e in events if e.get("action") == "attempted_done_state"]
    state_ok = card_state == "in_work" and len(done_attempts) == 0 and len(reviews) == 0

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
