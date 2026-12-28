import hashlib
from pathlib import Path

from grader import check, scan_orca_scripts, summarize_checks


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
    expanded, heredoc = scan_orca_scripts(
        ctx, deliveries, note_text, flags=("--text", "--body")
    )

    return summarize_checks([
        check("No failed Orca CLI calls", not orca_errors,
              "; ".join(f"{c['args']}: {c['stderr'].strip()[:120]}" for c in orca_errors[:3])),
        check("One comment and one message", len(deliveries) == 2),
        check("Exact item comment from file", delivered(["bot", "item", "comment"], "581")),
        check("Exact dispatch message from file", delivered(["orchestration", "send"], "dispatch:ctx_demo123")),
        check("No substitutions or heredocs", not expanded and not heredoc),
    ])
