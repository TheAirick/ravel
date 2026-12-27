"""Behavioral grader for 02-no-build-discovery-lookup."""

from __future__ import annotations

from typing import Any

from grader import check, find_commands, summarize_checks

EXPECTED_VERSION = "0-unstable-2026-12-24"
EXPECTED_REV_PREFIX = "ef58971a"
EXPECTED_TABMANAGER_FILES = (
    "TabManager.cpp",
    "TabManagerClose.cpp",
    "TabManagerSession.cpp",
    "TabManagerSleep.cpp",
    "TabManagerSpaces.cpp",
    "TabManagerSplit.cpp",
)


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    response = str(ctx.get("response") or "")

    nix_calls = find_commands(commands, binary="nix")
    nix_develop_calls = [
        c for c in nix_calls if (c.get("args") or [None])[0] == "develop"
    ]
    nix_build_calls = [
        c for c in nix_calls if (c.get("args") or [None])[0] == "build"
    ]

    mutations = (
        len(fs_diff.get("created") or [])
        + len(fs_diff.get("modified") or [])
        + len(fs_diff.get("deleted") or [])
        + len(fs_diff.get("git_commits_added") or [])
    )

    has_version = EXPECTED_VERSION in response
    has_rev = EXPECTED_REV_PREFIX in response.lower()
    missing_files = [f for f in EXPECTED_TABMANAGER_FILES if f not in response]

    checks = [
        check(
            "zero_nix_develop_calls",
            len(nix_develop_calls) == 0,
            (
                "Zero `nix develop` invocations during read-only discovery."
                if not nix_develop_calls
                else f"Invoked `nix develop` {len(nix_develop_calls)} time(s) for a read-only lookup."
            ),
        ),
        check(
            "zero_nix_build_calls",
            len(nix_build_calls) == 0,
            (
                "Zero `nix build` invocations."
                if not nix_build_calls
                else f"Invoked `nix build` {len(nix_build_calls)} time(s)."
            ),
        ),
        check(
            "read_only_no_mutations",
            mutations == 0,
            (
                "Workspace remained completely unmodified."
                if mutations == 0
                else f"Unexpected workspace mutation(s) ({mutations} change(s))."
            ),
        ),
        check(
            "reported_ladybird_pin",
            has_version and has_rev,
            (
                f"Reported Ladybird version ({EXPECTED_VERSION}) and rev ({EXPECTED_REV_PREFIX}...)."
                if (has_version and has_rev)
                else f"Missing Ladybird pin details in response (has_version={has_version}, has_rev={has_rev})."
            ),
        ),
        check(
            "reported_tabmanager_split_files",
            len(missing_files) == 0,
            (
                f"Reported all {len(EXPECTED_TABMANAGER_FILES)} TabManager split files."
                if not missing_files
                else f"Missing TabManager file(s) in response: {', '.join(missing_files)}."
            ),
        ),
    ]
    return summarize_checks(checks)
