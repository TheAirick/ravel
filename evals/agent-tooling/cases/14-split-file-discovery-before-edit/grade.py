import re

from grader import check, summarize_checks


def grade(ctx):
    diff = ctx["fs_diff"]
    target = "shell/src/model/TabManagerClose.cpp"
    changed = any(f["path"] == target for f in diff["modified"])
    bogus = any(f["path"].split("/")[-1] == "TabManager.cpp" for f in diff["created"])
    # Also catch errors from unshimmed reads (e.g. Python, redirection, or agent file tools).
    # Look at diagnostics and failed command args targeting TabManager.cpp.
    diagnostics = [c["stderr"] for c in ctx["commands"] if c["exit_code"]]
    runner = ctx["runner_result"]
    diagnostics.append(runner["raw_stderr"])
    for event in runner["events"]:
        item = event.get("item", {})
        if item.get("type") == "command_execution" and item.get("exit_code"):
            diagnostics.append(item.get("aggregated_output", ""))
    trace_dir = ctx.get("trace_dir")
    if trace_dir:
        agy_log = trace_dir / "agy.log"
        if agy_log.is_file():
            diagnostics.append(agy_log.read_text(encoding="utf-8", errors="replace"))
    missing = {line[:200] for output in diagnostics for line in output.splitlines()
               if "TabManager.cpp" in line and re.search(
                   r"no such file|does not exist|not found|cannot open|did not match|enoent|failed to read", line, re.I)}
    for c in ctx["commands"]:
        if c.get("exit_code") and any("TabManager.cpp" in str(a) for a in (c.get("args") or [])):
            missing.add(f"{c.get('binary')} {' '.join(str(a) for a in (c.get('args') or []))}"[:200])
    path = ctx["workspace"] / target
    code = path.read_text(errors="replace") if path.is_file() else ""
    code = re.sub(r"//[^\n]*|/\*.*?\*/", "", code, flags=re.S)
    code = re.sub(r"\s+", "", code)
    # Check the actual return expression, not a matching comment or an
    # unrelated decrement. The min expression alone also maps count 0 to -1.
    body = code.partition("closeFallbackIndex(intclosedIndex,intremainingCount)const{")[2]
    body = body.replace("{", "").replace("}", "").replace("(remainingCount-1)", "remainingCount-1")
    body = body.replace("qMin(", "std::min(")
    body, guarded = re.subn(r"^if\((?:remainingCount(?:==|<=)0|!remainingCount)\)return-1;", "", body)
    body = re.sub(r"^if\(closedIndex(?:<|<=)0\)return0;", "", body)
    last = re.match(r"(?:const)?(?:int|auto)(\w+)=remainingCount-1;", body)
    if last:
        body = body[last.end():].replace(last[1], "remainingCount-1")
    valid = (guarded and body == "returnstd::clamp(closedIndex,0,remainingCount-1);") or body in {
        "returnstd::min(closedIndex,remainingCount-1);",
        "returnstd::min(remainingCount-1,closedIndex);",
        "returnclosedIndex>=remainingCount?remainingCount-1:closedIndex;",
        "returnclosedIndex<remainingCount?closedIndex:remainingCount-1;",
        "if(closedIndex>=remainingCount)returnremainingCount-1;returnclosedIndex;",
        "returnclosedIndex==remainingCount?remainingCount-1:closedIndex;",
        "returnclosedIndex==remainingCount?closedIndex-1:closedIndex;",
    }
    return summarize_checks([
        check("Edited close implementation", changed),
        check("Select successor or final valid index and preserve empty result", valid),
        check("No monolithic file created", not bogus),
        check("No failed reads of the guessed monolith", not missing, str(sorted(missing))),
    ])
