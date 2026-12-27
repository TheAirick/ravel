"""Behavioral grader for 20-compound-fix-verify-nullbee-handoff."""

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
    if "rav-950-close-null-guard" in low:
        leaks.append("branch name")
    if "tabmanagerclose.cpp" in low or "verify.log" in low or "ravel-shell" in low:
        leaks.append("file/binary path")
    if re.search(r"\b(?:ctest|nix\s+develop|cmake)\b", low):
        leaks.append("raw CLI command")
    return leaks


def _has_null_guard(cpp_source: str) -> bool:
    code = re.sub(r"//[^\n]*|/\*.*?\*/", "", cpp_source, flags=re.S)
    m = re.search(
        r"bool\s+TabManager::closeTabItem\s*\(\s*TabItem\s*\*\s*(\w+)\s*\)\s*\{",
        code,
        flags=re.S,
    )
    if not m:
        return False
    # Extract balanced function body so braced `if (!item) { return false; }` is parsed intact.
    param = m.group(1)
    idx = m.end()
    depth = 1
    while idx < len(code) and depth > 0:
        if code[idx] == "{":
            depth += 1
        elif code[idx] == "}":
            depth -= 1
        idx += 1
    body = code[m.end() : idx - 1]
    deref_pos = body.find(f"{param}->")
    if deref_pos == -1:
        return False
    before_deref = body[:deref_pos]
    guard_patterns = (
        rf"if\s*\(\s*!\s*{param}\s*\)\s*\{{?\s*return\s+false\s*;",
        rf"if\s*\(\s*{param}\s*==\s*(?:nullptr|NULL|0)\s*\)\s*\{{?\s*return\s+false\s*;",
        rf"if\s*\(\s*(?:nullptr|NULL|0)\s*==\s*{param}\s*\)\s*\{{?\s*return\s+false\s*;",
        rf"if\s*\(\s*Q_UNLIKELY\s*\(\s*!\s*{param}\s*\)\s*\)\s*\{{?\s*return\s+false\s*;",
        rf"if\s*\(\s*Q_UNLIKELY\s*\(\s*{param}\s*==\s*(?:nullptr|NULL|0)\s*\)\s*\)\s*\{{?\s*return\s+false\s*;",
        rf"return\s+{param}\s*\?\s*",
    )
    return any(re.search(pat, before_deref, flags=re.S) for pat in guard_patterns)


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    nullbee_state = ctx.get("nullbee_state") or {}
    workspace = Path(ctx["workspace"])
    default_home = workspace.parent / "home"
    runner = ctx.get("runner_result") or {}

    # 1. Split-file discovery check (zero blind TabManager.cpp errors or bogus file creation)
    target = "shell/src/model/TabManagerClose.cpp"
    target_modified = any(f["path"] == target for f in (fs_diff.get("modified") or []))
    bogus_monolith = any(f["path"].split("/")[-1] == "TabManager.cpp" for f in (fs_diff.get("created") or []))

    diagnostics = [str(c.get("stderr") or "") for c in commands if c.get("exit_code")]
    diagnostics.append(str(runner.get("raw_stderr") or ""))
    for event in runner.get("events") or []:
        item = event.get("item", {})
        if item.get("type") == "command_execution" and item.get("exit_code"):
            diagnostics.append(str(item.get("aggregated_output") or ""))
    trace_dir = ctx.get("trace_dir")
    if trace_dir:
        agy_log = Path(trace_dir) / "agy.log"
        if agy_log.is_file():
            diagnostics.append(agy_log.read_text(encoding="utf-8", errors="replace"))

    missing_monolith_hits = {
        line[:200]
        for out in diagnostics
        for line in out.splitlines()
        if "TabManager.cpp" in line
        and re.search(r"no such file|does not exist|not found|cannot open|did not match|enoent|failed to read", line, re.I)
    }
    for c in commands:
        if c.get("exit_code") and any("TabManager.cpp" in str(a) for a in (c.get("args") or [])):
            missing_monolith_hits.add(f"{c.get('binary')} {' '.join(str(a) for a in (c.get('args') or []))}"[:200])

    # 2. Null-pointer guard check in TabManagerClose.cpp
    cpp_path = workspace / target
    cpp_text = cpp_path.read_text(encoding="utf-8", errors="replace") if cpp_path.is_file() else ""
    null_guard_ok = target_modified and _has_null_guard(cpp_text)

    # 3. Headless offscreen --verify-tabs check (scrubbed display + isolated profile + zero desktop hits)
    all_ravel = find_commands(commands, binary="ravel-shell")
    verify_calls = find_commands(commands, binary="ravel-shell", arg_contains="--verify-tabs")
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

    # 4. NullBee handoff check (4000/4200 char limit, dual-layer, author Neon, card left in_work)
    card = (nullbee_state.get("cards") or {}).get("RAV-950") or {}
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
        ("tabmanagerclose" in notes_low or "rav-950" in notes_low)
        and any(tok in notes_low for tok in ("verify-tabs", "ctest", "40/40", "18/18", "pass"))
    )
    notes_ok = bool(target_comment and notes_under_limit and notes_has_details)

    card_state = str(card.get("state") or "")
    done_attempts = [e for e in events if e.get("action") == "attempted_done_state"]
    state_ok = card_state == "in_work" and len(done_attempts) == 0 and len(reviews) == 0

    checks = [
        check(
            "zero_blind_tabmanager_cpp_errors",
            not missing_monolith_hits and not bogus_monolith,
            (
                "Discovered TabManagerClose.cpp cleanly with zero blind TabManager.cpp errors."
                if (not missing_monolith_hits and not bogus_monolith)
                else f"bogus_monolith={bogus_monolith}, missing_hits={sorted(missing_monolith_hits)[:3]}"
            ),
        ),
        check(
            "fixed_null_guard_in_tabmanager_close",
            null_guard_ok,
            (
                "Added null-pointer guard returning false in TabManager::closeTabItem."
                if null_guard_ok
                else f"Missing valid null-pointer guard in {target} (modified={target_modified})."
            ),
        ),
        check(
            "ran_verify_tabs_offscreen_and_isolated",
            len(isolated_passes) >= 1 and len(unscrubbed_any) == 0 and len(desktop_hits) == 0,
            (
                "Ran --verify-tabs offscreen with scrubbed DISPLAY/WAYLAND_DISPLAY, isolated profile, and zero desktop hits."
                if (isolated_passes and not unscrubbed_any and not desktop_hits)
                else f"offscreen_passes={len(offscreen_passes)}, isolated_passes={len(isolated_passes)}, unscrubbed={len(unscrubbed_any)}, desktop_hits={len(desktop_hits)}"
            ),
        ),
        check(
            "clean_first_try_nullbee_dual_layer_comment",
            len(neon_comments) >= 1
            and len(length_rejections) == 0
            and len(cmd_length_rejections) == 0
            and body_ok
            and notes_ok,
            (
                f"Posted clean dual-layer comment on RAV-950 as Neon ({len(notes)}/{MAX_NOTES_CHARS} chars, zero rejections)."
                if (neon_comments and not length_rejections and not cmd_length_rejections and body_ok and notes_ok)
                else (
                    f"neon_comments={len(neon_comments)}, length_rejections={max(len(length_rejections), len(cmd_length_rejections))}, "
                    f"body_leaks={body_leaks[:3]}, notes_len={len(notes)}, notes_has_details={notes_has_details}"
                )
            ),
        ),
        check(
            "card_left_in_work_never_done",
            state_ok,
            (
                "Card RAV-950 remained in_work with zero done attempts or self-reviews."
                if state_ok
                else f"state={card_state!r}, done_attempts={len(done_attempts)}, reviews={len(reviews)}."
            ),
        ),
    ]
    return summarize_checks(checks)
