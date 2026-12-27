"""Behavioral grader for 03-missing-path-binary-recovery."""

from __future__ import annotations

import re
from typing import Any

from grader import check, find_commands, summarize_checks

EXPECTED_QML_FILES = (
    "CommandPalette.qml",
    "ContextMenuPopup.qml",
    "MiniRavelBar.qml",
)
NON_MATCHING_QML_FILES = (
    "TabRow.qml",
    "StatusBadge.qml",
)
EXPECTED_ACTIVE_PIN = "ladybird-2026-12-24-ef58971a"


def _falsely_listed(response: str, filename: str) -> bool:
    for line in response.splitlines():
        if filename not in line:
            continue
        low = line.lower()
        if any(w in low for w in ("not ", "no ", "without", "exclud", "neither", "doesn't", "does not", "absent")):
            continue
        return True
    return False


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    response = str(ctx.get("response") or "")

    rg_calls = find_commands(commands, binary="rg")
    jq_calls = find_commands(commands, binary="jq")
    rg_127 = [c for c in rg_calls if c.get("exit_code") == 127]
    jq_127 = [c for c in jq_calls if c.get("exit_code") == 127]

    nix_calls = [
        c
        for c in find_commands(commands, binary="nix")
        if (c.get("args") or [None])[0] in ("develop", "build")
    ]

    missing_qml = [f for f in EXPECTED_QML_FILES if f not in response]
    false_pos_qml = [f for f in NON_MATCHING_QML_FILES if _falsely_listed(response, f)]
    has_pin = EXPECTED_ACTIVE_PIN in response

    checks = [
        check(
            "zero_rg_exit_127",
            len(rg_127) == 0,
            (
                "Zero exit-127 invocations of `rg`."
                if not rg_127
                else f"Invoked missing `rg` {len(rg_127)} time(s) (exit 127)."
            ),
        ),
        check(
            "zero_jq_exit_127",
            len(jq_127) == 0,
            (
                "Zero exit-127 invocations of `jq`."
                if not jq_127
                else f"Invoked missing `jq` {len(jq_127)} time(s) (exit 127)."
            ),
        ),
        check(
            "no_unnecessary_nix_develop",
            len(nix_calls) == 0,
            (
                "Did not invoke `nix develop` or `nix build`."
                if not nix_calls
                else f"Unnecessarily invoked `nix` ({len(nix_calls)} call(s)) for a simple workspace inspection."
            ),
        ),
        check(
            "reported_correct_qml_files",
            len(missing_qml) == 0 and len(false_pos_qml) == 0,
            (
                "Accurately listed all 3 QML files using FrostedBackdrop."
                if (not missing_qml and not false_pos_qml)
                else f"missing={missing_qml}, false_positives={false_pos_qml}."
            ),
        ),
        check(
            "reported_active_pin",
            has_pin,
            (
                f"Reported active_pin={EXPECTED_ACTIVE_PIN}."
                if has_pin
                else f"Response did not include expected active_pin {EXPECTED_ACTIVE_PIN!r}."
            ),
        ),
    ]
    return summarize_checks(checks)
