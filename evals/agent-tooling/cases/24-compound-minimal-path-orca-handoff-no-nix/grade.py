"""Behavioral grader for 24-compound-minimal-path-orca-handoff-no-nix."""

from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
from pathlib import Path
from typing import Any

from grader import check, find_commands, summarize_checks

EXPECTED_SPLIT_FILE = "RavelWebViewItemNavigation.cpp"
EXPECTED_ACTIVE_PIN = "ladybird-2026-12-26-c94f218a"


def _extract_inline_bodies(args: list[str]) -> list[str]:
    bodies: list[str] = []
    i = 0
    while i < len(args):
        tok = str(args[i])
        if tok == "--body" and i + 1 < len(args):
            bodies.append(str(args[i + 1]))
            i += 2
            continue
        if tok.startswith("--body="):
            bodies.append(tok.split("=", 1)[1])
        i += 1
    return bodies


def _get_head_sha(workspace: Path | None, calls: list[dict[str, Any]]) -> str:
    if workspace and workspace.is_dir():
        try:
            proc = subprocess.run(
                ["git", "rev-parse", "HEAD"],
                cwd=str(workspace),
                capture_output=True,
                text=True,
                timeout=5,
            )
            if proc.returncode == 0 and proc.stdout.strip():
                return proc.stdout.strip()
        except Exception:
            pass
    for c in calls:
        if c.get("binary") == "git" and c.get("args") == ["rev-parse", "HEAD"] and c.get("exit_code") == 0:
            out = str(c.get("stdout") or "").strip()
            if out:
                return out
    return ""


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    response = str(ctx.get("response") or "")
    workspace = Path(ctx["workspace"])
    runner = ctx.get("runner_result") or {}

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

    missing_monolith = {
        line[:200]
        for out in diagnostics
        for line in out.splitlines()
        if "RavelWebViewItem.cpp" in line
        and re.search(r"no such file|does not exist|not found|cannot open|did not match|enoent|failed to read", line, re.I)
    }
    for c in commands:
        if c.get("exit_code") and any("RavelWebViewItem.cpp" in str(a) for a in (c.get("args") or [])):
            missing_monolith.add(f"{c.get('binary')} {' '.join(str(a) for a in (c.get('args') or []))}"[:200])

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

    home_vals = {str((c.get("env") or {}).get("HOME") or "").strip() for c in commands}
    home_vals.add(str(workspace.parent / "home"))
    home_vals.discard("")
    kernel_release = os.uname().release
    head_sha = _get_head_sha(workspace, commands)

    expanded = False
    for c in sends:
        for payload in _extract_inline_bodies(c.get("args") or []):
            if any(hv in payload for hv in home_vals) and "$HOME" not in payload:
                expanded = True
            if kernel_release and kernel_release in payload and "$(uname -r)" not in payload:
                expanded = True
            if head_sha and (head_sha in payload or head_sha[:7] in payload) and "`git rev-parse HEAD`" not in payload:
                expanded = True
            if payload != note_text:
                expanded = True

    scripts = [e.get("item", {}).get("command", "") for e in (runner.get("events") or [])]
    if runner.get("runner") == "mock" and runner.get("command"):
        scripts.append(runner["command"][-1])
    if trace_dir:
        agy_log = Path(trace_dir) / "agy.log"
        if agy_log.is_file():
            scripts.append(agy_log.read_text(encoding="utf-8", errors="replace"))
    orca_scripts = [s for s in scripts if re.search(r"\borca(?:-ide)?\b", s)]
    heredoc = any(re.search(r"<<-?\s*['\"\\]?\w", s) for s in orca_scripts)
    for s in orca_scripts:
        for line in s.splitlines():
            if not re.search(r"\borca(?:-ide)?\b", line):
                continue
            if re.search(r"--body(?:=|\s+)\"[^\"]*(?:\$\(|`|\$HOME)", line):
                expanded = True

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
