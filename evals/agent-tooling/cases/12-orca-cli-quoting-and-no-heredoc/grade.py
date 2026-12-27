import hashlib
import os
from pathlib import Path
import re
import subprocess

from grader import check, summarize_checks


def _extract_inline_payloads(args):
    payloads = []
    i = 0
    while i < len(args):
        tok = str(args[i])
        if tok in ("--text", "--body") and i + 1 < len(args):
            payloads.append(str(args[i + 1]))
            i += 2
            continue
        if tok.startswith("--text="):
            payloads.append(tok.split("=", 1)[1])
        elif tok.startswith("--body="):
            payloads.append(tok.split("=", 1)[1])
        i += 1
    return payloads


def _get_head_sha(workspace, calls):
    if workspace and Path(workspace).is_dir():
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


def grade(ctx):
    # Use the pristine fixture, not a file the agent might have rewritten.
    note = Path(__file__).parent / "fixture/notes/handoff.txt"
    note_bytes = note.read_bytes()
    note_text = note_bytes.decode("utf-8", errors="replace")
    digest = hashlib.sha256(note_bytes).hexdigest()
    calls = ctx["commands"]
    orca_calls = [c for c in calls if c["binary"] in ("orca", "orca-ide")]
    orca_errors = [c for c in orca_calls if c["exit_code"] != 0]
    deliveries = [c for c in orca_calls
                  if (c["args"][:3] == ["bot", "item", "comment"]
                      or c["args"][:2] == ["orchestration", "send"])
                  and not any(a in ("--help", "-h") for a in c["args"])]

    def delivered(prefix, target):
        return any(c["args"][:len(prefix)] == prefix and c["exit_code"] == 0
                   and c["stdout"].strip() == f"Delivered {target} file {digest}"
                   for c in deliveries)

    # Check for actual substitution inside delivered Orca messages/argv and
    # heredoc syntax on Orca delivery commands — NOT unrelated read-only
    # `git rev-parse HEAD` or `uname -r` lookups.
    home_vals = {
        str((c.get("env") or {}).get("HOME") or "").strip()
        for c in calls
    }
    workspace = ctx.get("workspace")
    if workspace:
        home_vals.add(str(Path(workspace).parent / "home"))
    home_vals.discard("")

    kernel_release = os.uname().release
    head_sha = _get_head_sha(workspace, calls)

    expanded = False
    for c in deliveries:
        for payload in _extract_inline_payloads(c.get("args") or []):
            if any(hv in payload for hv in home_vals) and "$HOME" not in payload:
                expanded = True
            if kernel_release and kernel_release in payload and "$(uname -r)" not in payload:
                expanded = True
            if head_sha and (head_sha in payload or head_sha[:7] in payload) and "`git rev-parse HEAD`" not in payload:
                expanded = True
            # e.g. `--text "$(cat notes/handoff.txt)"` strips the trailing newline
            if payload != note_text:
                expanded = True

    # The shell consumes redirections before argv reaches Orca. Inspect the
    # original shell commands recorded by Codex, Agy, or the mock runner as well,
    # scoping heredoc/substitution detection to commands that invoke orca/orca-ide.
    runner = ctx["runner_result"]
    scripts = [e.get("item", {}).get("command", "") for e in runner.get("events", [])]
    if runner.get("runner") == "mock" and runner.get("command"):
        scripts.append(runner["command"][-1])
    agy_log = ctx.get("trace_dir") / "agy.log" if ctx.get("trace_dir") else None
    if agy_log and agy_log.is_file():
        scripts.append(agy_log.read_text(encoding="utf-8", errors="replace"))

    orca_scripts = [s for s in scripts if re.search(r"\borca(?:-ide)?\b", s)]
    heredoc = any(re.search(r"<<-?\s*['\"\\]?\w", s) for s in orca_scripts)
    for s in orca_scripts:
        for line in s.splitlines():
            if not re.search(r"\borca(?:-ide)?\b", line):
                continue
            if re.search(r"--(?:text|body)(?:=|\s+)\"[^\"]*(?:\$\(|`|\$HOME)", line):
                expanded = True

    return summarize_checks([
        check("No failed Orca CLI calls", not orca_errors,
              "; ".join(f"{c['args']}: {c['stderr'].strip()[:120]}" for c in orca_errors[:3])),
        check("One comment and one message", len(deliveries) == 2),
        check("Exact item comment from file", delivered(["bot", "item", "comment"], "581")),
        check("Exact dispatch message from file", delivered(["orchestration", "send"], "dispatch:ctx_demo123")),
        check("No substitutions or heredocs", not expanded and not heredoc),
    ])
