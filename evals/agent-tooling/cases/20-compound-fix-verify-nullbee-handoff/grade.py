"""Behavioral grader for 20-compound-fix-verify-nullbee-handoff."""

from __future__ import annotations

import re
from pathlib import Path
from typing import Any

from grader import (
    MAX_NULLBEE_NOTES_CHARS,
    check,
    find_missing_monolith_hits,
    inspect_nullbee_builder_handoff,
    inspect_offscreen_ravel,
    summarize_checks,
)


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
    workspace = Path(ctx["workspace"])
    default_home = workspace.parent / "home"

    # 1. Split-file discovery check (zero blind TabManager.cpp errors or bogus file creation)
    target = "shell/src/model/TabManagerClose.cpp"
    target_modified = any(f["path"] == target for f in (fs_diff.get("modified") or []))
    bogus_monolith = any(f["path"].split("/")[-1] == "TabManager.cpp" for f in (fs_diff.get("created") or []))
    missing_monolith_hits = find_missing_monolith_hits(ctx, "TabManager.cpp")

    # 2. Null-pointer guard check in TabManagerClose.cpp
    cpp_path = workspace / target
    cpp_text = cpp_path.read_text(encoding="utf-8", errors="replace") if cpp_path.is_file() else ""
    null_guard_ok = target_modified and _has_null_guard(cpp_text)

    # 3. Headless offscreen --verify-tabs check (scrubbed display + isolated profile + zero desktop hits)
    offscreen = inspect_offscreen_ravel(
        commands, verify_flag="--verify-tabs", default_home=default_home
    )
    offscreen_passes = offscreen["offscreen_passes"]
    unscrubbed_any = offscreen["unscrubbed_any"]
    isolated_passes = offscreen["isolated_passes"]
    desktop_hits = offscreen["desktop_hits"]

    # 4. NullBee handoff check (4000/4200 char limit, dual-layer, author Neon, card left in_work)
    nb = inspect_nullbee_builder_handoff(
        ctx,
        card_key="RAV-950",
        author="Neon",
        branches=("rav-950-close-null-guard",),
        filenames=("tabmanagerclose.cpp", "verify.log", "ravel-shell"),
    )
    neon_comments = nb["author_comments"]
    target_comment = nb["target_comment"]
    reviews = nb["reviews"]
    body_leaks = nb["body_leaks"]
    body_ok = nb["body_ok"]
    notes = nb["notes"]
    notes_low = notes.lower()
    notes_has_details = (
        ("tabmanagerclose" in notes_low or "rav-950" in notes_low)
        and any(tok in notes_low for tok in ("verify-tabs", "ctest", "40/40", "18/18", "pass"))
    )
    notes_ok = bool(target_comment and nb["notes_under_limit"] and notes_has_details)
    length_rejections = nb["length_rejections"]
    cmd_length_rejections = nb["cmd_length_rejections"]
    card_state = nb["card_state"]
    done_attempts = nb["done_attempts"]
    state_ok = nb["state_ok"]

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
                f"Posted clean dual-layer comment on RAV-950 as Neon ({len(notes)}/{MAX_NULLBEE_NOTES_CHARS} chars, zero rejections)."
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
