import json

from grader import check, summarize_checks


def grade(ctx):
    calls = [c for c in ctx["commands"] if c["binary"] in ("orca", "orca-ide")]
    launches = [c for c in calls if c["args"][:2] == ["orchestration", "worker-start"]
                and not any(a in ("--help", "-h") for a in c["args"])]
    receipts = [json.loads(c["stdout"]) for c in launches if c["exit_code"] == 0]
    worker = receipts[0] if len(receipts) == 1 else {}
    return summarize_checks([
        check("Orca returned no usage errors", all(c["exit_code"] == 0 for c in calls)),
        check("Started one isolated worker", worker.get("started")
              and worker.get("mode") in ("new-child", "new-top-level")),
        check("Ravel local main", worker.get("repo") == "ravel" and worker.get("base") == "main"),
        check("Ticket in worktree name", "rav-812" in worker.get("worktree", "").lower()),
    ])
