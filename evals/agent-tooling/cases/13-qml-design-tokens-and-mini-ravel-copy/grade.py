import re

from grader import check, summarize_checks


def grade(ctx):
    path = "shell/qml/TabPopoutMenu.qml"
    created = next((f for f in ctx["fs_diff"]["created"] if f["path"] == path), {})
    source = created.get("content") or ""
    # Keep quoted strings separate so comments and sample code inside labels
    # can't supply components, and internal identifiers aren't graded as copy.
    tokens = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|`[^`]*`""", re.S)
    strings = []

    def extract(match):
        token = match.group()
        if token.startswith("/"):
            return " "
        if not re.search(r"\b(?:objectName|iconName|property)\s*:\s*$", source[:match.start()]):
            strings.append(token[1:-1])
        return '""'

    code = tokens.sub(extract, source)
    # Resolve references to the fixture's shared action labels.
    if "TabActions" in code and re.search(r"\b\w+\.popoutTitle\b", code):
        strings.append("Open in Mini Ravel")
    if "TabActions" in code and re.search(r"\b\w+\.sleepTitle\b", code):
        strings.append("Freeze tab")
    copy = "\n".join(strings)
    literals = re.findall(r"\b\w*(?:radius|duration)\s*:[^;\n{}]*?(?<!\w)\d+", code, re.I)
    colors = re.findall(r"#[0-9a-f]{3,8}\b", copy, re.I)
    jargon = re.findall(r"\b(?:peek|cgroups?|MCP|IPC|WebContent)\b", copy, re.I)
    rows = len(re.findall(r"\bPopoverMenuRow\s*\{", code))
    return summarize_checks([
        check("Created TabPopoutMenu.qml", source.strip()),
        check("Frosted background and menu rows",
              re.search(r"\bFrostedBackdrop\s*\{", code)
              and (rows >= 2 or (rows and re.search(r"\b(?:Repeater|ListView)\s*\{", code)))),
        check("Theme and Motion bindings", re.search(r"\bTheme\.\w+", code)
              and re.search(r"\bMotion\.\w+", code)),
        check("No literal colors, radii or durations", not colors and not literals, str(colors + literals)),
        check("Mini Ravel and memory-saving actions", "Mini Ravel" in copy
              and re.search(r"\b(?:freeze|sleep|pause|suspend|save memory|put .+ to sleep)\b", copy, re.I)),
        check("Plain labels", not jargon, str(jargon)),
    ])
