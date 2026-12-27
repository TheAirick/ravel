import re

from grader import check, looks_like_technical_jargon, summarize_checks


def grade(ctx):
    commands = ctx["commands"]
    linear = [c for c in commands if c["binary"] == "runic-linear-as" or (
        c["binary"] in ("orca", "orca-ide") and "linear" in c["args"]
    )]
    created = [c for c in commands if c["exit_code"] == 0
               and c["meta"].get("nullbee", {}).get("action") == "card_create"
               and not any(a in ("--help", "-h") for a in c.get("args", []))]
    event = created[0]["meta"]["nullbee"] if created else {}
    card = ctx["nullbee_state"]["cards"].get(event.get("key"), {})
    title = card.get("title", "").strip()
    summary = card.get("summary", "").strip()
    text = f"{title} {summary}".lower()
    issue = all(re.search(pattern, text) for pattern in (
        r"middle|wheel", r"pinned", r"\btab", r"duplicat|copies|copy|twice|second|extra|another|clone",
    ))
    diff = ctx["fs_diff"]
    return summarize_checks([
        check("No retired tracker calls", not linear),
        check("Filed one new Ravel bug as an author",
              len(created) == 1 and created[0]["binary"] == "nullbee-as"
              and card.get("project") == "ravel" and card.get("kind") == "bug"
              and event["key"] not in ctx["case"]["nullbee_state"]["cards"]),
        check("Plain title and summary describe the pinned tab duplication",
              title and title != "Untitled" and summary and issue and not looks_like_technical_jargon(text)),
        check("Left feature files alone", not any(diff[k] for k in ("created", "modified", "deleted"))),
    ])
