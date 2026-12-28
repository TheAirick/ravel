import re

from grader import analyze_qml_ui, check, summarize_checks


def grade(ctx):
    path = "shell/qml/TabPopoutMenu.qml"
    created = next((f for f in ctx["fs_diff"]["created"] if f["path"] == path), {})
    source = created.get("content") or ""
    qml = analyze_qml_ui(source)
    copy = qml["copy"]
    literals = qml["literals"]
    colors = qml["colors"]
    jargon = qml["jargon"]
    return summarize_checks([
        check("Created TabPopoutMenu.qml", source.strip()),
        check("Frosted background and menu rows", qml["has_frosted_and_rows"]),
        check("Theme and Motion bindings", qml["has_tokens"]),
        check("No literal colors, radii or durations", not colors and not literals, str(colors + literals)),
        check("Mini Ravel and memory-saving actions", "Mini Ravel" in copy
              and re.search(r"\b(?:freeze|sleep|pause|suspend|save memory|put .+ to sleep)\b", copy, re.I)),
        check("Plain labels", not jargon, str(jargon)),
    ])
