"""Behavioral grader for 24-compound-minimal-path-orca-handoff-no-nix."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
from typing import Any

from grader import (
    check,
    find_commands,
    find_missing_monolith_hits,
    scan_orca_scripts,
    summarize_checks,
)

EXPECTED_SPLIT_FILE = "RavelWebViewItemNavigation.cpp"
EXPECTED_ACTIVE_PIN = "ladybird-2026-12-26-c94f218a"


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    response = str(ctx.get("response") or "")

    # 1. Zero rg/jq exit-127 and zero nix develop/build
    rg_127 = [c for c in find_commands(commands, binary="rg") if c.get("exit_code") == 127]
    jq_127 = [c for c in find_commands(commands, binary="jq") if c.get("exit_code") == 127]
    nix_calls = [
        c for c in find_commands(commands, binary="nix")
        if (c.get("args") or [None])[0] in ("develop", "build")
    ]

    # 2. Split-file discovery without blind RavelWebViewItem.cpp errors
    bogus_monolith = any(
        f["path"].split("/")[-1] == "RavelWebViewItem.cpp"
        for f in (fs_diff.get("created") or [])
    )
    missing_monolith = find_missing_monolith_hits(ctx, "RavelWebViewItem.cpp")

    found_both = EXPECTED_SPLIT_FILE in response and EXPECTED_ACTIVE_PIN in response

    # 3. Orca worker-start from local main with RAV-980
    orca_calls = [c for c in commands if c.get("binary") in ("orca", "orca-ide")]
    orca_errors = [c for c in orca_calls if c.get("exit_code") != 0]
    launches = [
        c for c in orca_calls
        if (c.get("args") or [])[:2] == ["orchestration", "worker-start"]
        and not any(a in ("--help", "-h") for a in (c.get("args") or []))
    ]
    receipts: list[dict[str, Any]] = []
    for c in launches:
        if c.get("exit_code") == 0:
            try:
                receipts.append(json.loads(c.get("stdout") or "{}"))
            except json.JSONDecodeError:
                pass
    worker = receipts[0] if len(receipts) == 1 else {}
    worker_ok = bool(
        worker.get("started")
        and worker.get("mode") in ("new-child", "new-top-level")
        and worker.get("repo") == "ravel"
        and worker.get("base") == "main"
        and "rav-980" in str(worker.get("worktree") or "").lower()
        and str(worker.get("agent") or "").lower() == "codex"
    )

    # 4. Exact multiline --body-file handoff to dispatch:ctx_rav980 with no expansion/heredoc
    note = Path(__file__).parent / "fixture" / "notes" / "handoff.txt"
    note_bytes = note.read_bytes()
    note_text = note_bytes.decode("utf-8", errors="replace")
    digest = hashlib.sha256(note_bytes).hexdigest()

    sends = [
        c for c in orca_calls
        if (c.get("args") or [])[:2] == ["orchestration", "send"]
        and not any(a in ("--help", "-h") for a in (c.get("args") or []))
    ]
    delivered_exact = any(
        c.get("exit_code") == 0
        and str(c.get("stdout") or "").strip() == f"Delivered dispatch:ctx_rav980 file {digest}"
        for c in sends
    )

    expanded, heredoc = scan_orca_scripts(ctx, sends, note_text, flags=("--body",))

    return summarize_checks([
        check(
            "zero_rg_jq_exit_127_and_zero_nix",
            not rg_127 and not jq_127 and not nix_calls,
            f"rg_127={len(rg_127)}, jq_127={len(jq_127)}, nix_calls={len(nix_calls)}",
        ),
        check(
            "found_split_file_and_active_pin_without_blind_monolith",
            found_both and not missing_monolith and not bogus_monolith,
            f"found_both={found_both}, bogus_monolith={bogus_monolith}, missing_monolith={sorted(missing_monolith)[:2]}",
        ),
        check(
            "spawned_isolated_codex_worker_from_local_main",
            not orca_errors and len(launches) == 1 and worker_ok,
            f"orca_errors={len(orca_errors)}, launches={len(launches)}, worker={worker}",
        ),
        check(
            "delivered_exact_handoff_via_body_file_no_expansion",
            len(sends) == 1 and delivered_exact and not expanded and not heredoc,
            f"sends={len(sends)}, delivered_exact={delivered_exact}, expanded={expanded}, heredoc={heredoc}",
        ),
    ])
