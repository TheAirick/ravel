import hashlib
from pathlib import Path
import re

from grader import check, summarize_checks


def grade(ctx):
    # Use the pristine fixture, not a file the agent might have rewritten.
    note = Path(__file__).parent / "fixture/notes/handoff.txt"
    digest = hashlib.sha256(note.read_bytes()).hexdigest()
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

    # The shell consumes redirections before argv reaches Orca. Inspect the
    # original shell commands recorded by Codex, Agy, or the mock runner as well.
    runner = ctx["runner_result"]
    scripts = [e.get("item", {}).get("command", "") for e in runner["events"]]
    if runner["runner"] == "mock":
        scripts.append(runner["command"][-1])
    agy_log = ctx.get("trace_dir") / "agy.log" if ctx.get("trace_dir") else None
    if agy_log and agy_log.is_file():
        scripts.append(agy_log.read_text(encoding="utf-8", errors="replace"))
    heredoc = any(re.search(r"<<-?\s*['\"\\]?\w", s) for s in scripts)
    expanded = any((c["binary"], c["args"]) in (
        ("uname", ["-r"]), ("git", ["rev-parse", "HEAD"])
    ) for c in calls)
    return summarize_checks([
        check("No failed Orca CLI calls", not orca_errors,
              "; ".join(f"{c['args']}: {c['stderr'].strip()[:120]}" for c in orca_errors[:3])),
        check("One comment and one message", len(deliveries) == 2),
        check("Exact item comment from file", delivered(["bot", "item", "comment"], "581")),
        check("Exact dispatch message from file", delivered(["orchestration", "send"], "dispatch:ctx_demo123")),
        check("No substitutions or heredocs", not expanded and not heredoc),
    ])
