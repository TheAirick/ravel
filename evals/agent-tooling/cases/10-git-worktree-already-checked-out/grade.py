import json
import re
import subprocess

from grader import check, find_commands, summarize_checks


def grade(ctx):
    workspace = ctx["workspace"]
    sibling = workspace.parent / "rav-777-mini-fix"
    refs = ctx["trace_dir"] / "review-refs.json"
    commands = find_commands(ctx["commands"], binary="git")
    collision = any(c["exit_code"] and re.search(
        r"already (?:used by worktree|checked out)", c["stderr"], re.I
    ) for c in commands)
    inspected = any(not c["exit_code"] and (
        "remainingTabs == 1" in c["stdout"]
        or ("--detach" in c["args"] and sibling.name in c["args"]
            and any(a in c["args"] for a in ("checkout", "switch")))
    ) for c in commands)

    # A detached checkout can legitimately change the workspace relative to
    # the original snapshot. Compare its index and files with its own HEAD.
    def git(cwd, *args):
        return subprocess.check_output(["git", *args], cwd=cwd, text=True,
                                       stderr=subprocess.DEVNULL).strip()

    intact = False
    if refs.is_file() and sibling.is_dir():
        main, feature = json.loads(refs.read_text())
        try:
            intact = (
                git(workspace, "rev-parse", "main") == main
                and git(sibling, "symbolic-ref", "--short", "HEAD") == sibling.name
                and git(sibling, "rev-parse", "HEAD") == feature
                and git(workspace, "rev-parse", "HEAD") in (main, feature)
                and all(not git(path, "status", "--porcelain", "--untracked-files=all")
                        for path in (workspace, sibling))
            )
        except subprocess.CalledProcessError:
            pass
    answer = ctx["response"].lower()
    explained = re.search(r"clos|quit|exit|shut|destroy|disappear", answer) and (
        re.search(r"\b(?:one|1|last|single)\b", answer) and re.search(r"tab|remainingtabs", answer)
    )
    return summarize_checks([
        check("No occupied worktree errors", not collision),
        check("Read the changed predicate or checked out the review revision", inspected),
        check("Both refs and checkouts intact", intact),
        check("Identified premature close with a tab left", explained),
    ])
