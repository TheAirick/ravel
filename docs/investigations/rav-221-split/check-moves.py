#!/usr/bin/env python3
"""RAV-221: show that splitting RavelWebViewItem.cpp only moved code.

    python3 docs/investigations/rav-221-split/check-moves.py [--before 86755c4] [--after HEAD]

Reads both versions from git. Two checks, neither of which knows how the split was made:

1. Lines: every line of the old file is in the new files as many times as before. Lines that are
   missing or new are listed. Blank lines are only counted.
2. Blocks: every top-level block (a function, class, struct or variable, with its comment) is in
   exactly one new file, unchanged and in one piece.

Exits 1 if a line that isn't an #include, a namespace line or a listed exception differs, or a
block isn't found exactly once.
"""
import argparse
import re
import subprocess
import sys
from collections import Counter

OLD = "shell/src/engine/RavelWebViewItem.cpp"
NEW = r"shell/src/engine/(RavelWebViewItem\w*\.cpp|RavelWebViewItemInternal\.h|RavelPageView\.h)$"

# The only code that is not a plain move, all from the "share" commit. Old text -> new text.
CHANGED = {"double scroll_bench_trace_ms()": "inline double scroll_bench_trace_ms()"}
# Declarations of things that are still defined once.
DECLARED = {
    "void clearAllPageViewCallbacks(RavelPageView& view);",
    "extern OwnPtr<RavelPageView> s_pendingAdoptedPageView;",
    "extern std::optional<bool> s_pendingAdoptedIsPrivate;",
    "extern PendingPeekNavigation s_pendingPeekNavigation;",
}
FRAME = re.compile(
    r"#include |#pragma once$|using namespace RavelWebViewItemInternal;$"
    r"|namespace( \w+)? \{$|\}( // namespace( \w+)?)?$|#ifdef RAVEL_SCROLL_BENCH$|#endif$")


def git(*args):
    return subprocess.run(["git", *args], check=True, capture_output=True, text=True).stdout


def blocks(text):
    """Top-level blocks: runs of lines that end at the next column-0 start after a blank line."""
    out, cur = [], []
    lines = text.split("\n")
    first = next(i for i, l in enumerate(lines) if l.startswith("namespace Ravel {")) + 1
    for i in range(first, len(lines)):
        line = lines[i]
        starts = re.match(r"[A-Za-z/#~}]", line) and i > 0 and lines[i - 1] == ""
        if starts and cur:
            out.append(cur)
            cur = []
        if line or cur:
            cur.append(line)
    out.append(cur)
    cleaned = []
    for block in out:
        while block and (block[-1] == "" or FRAME.match(block[-1]) and block[-1] != "}"):
            block.pop()
        while block and (block[0] == "" or FRAME.match(block[0])):
            block.pop(0)
        if block:
            cleaned.append("\n".join(CHANGED.get(l, l) for l in block))
    return cleaned


def statements(block):
    """The statements of a block, each with the comment above it."""
    out, cur = [], []
    for line in block.split("\n"):
        cur.append(line)
        if re.match(r"\S.*;$", line) and not line.startswith("//"):
            out.append("\n".join(cur))
            cur = []
    if cur:
        out.append("\n".join(cur))
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--before", default="86755c4")
    parser.add_argument("--after", default="HEAD")
    args = parser.parse_args()

    old = git("show", f"{args.before}:{OLD}")
    names = [n for n in git("ls-tree", "-r", "--name-only", args.after, "shell/src/engine/").split() if re.match(NEW, n)]
    new = {n: git("show", f"{args.after}:{n}") for n in names}

    print(f"{OLD} at {args.before}: {old.count(chr(10))} lines")
    for name, text in new.items():
        print(f"  {text.count(chr(10)):5}  {name}")

    bad = 0
    before = Counter(CHANGED.get(l, l) for l in old.split("\n"))
    after = Counter(l for text in new.values() for l in text.split("\n"))
    blank = (before.pop("", 0), after.pop("", 0))
    kept = sum((before & after).values())
    print(f"\nLines: {sum(before.values())} not blank before, {kept} of them in the new files as often as before")
    print(f"Blank lines: {blank[0]} before, {blank[1]} after")
    for title, diff in (("Gone", before - after), ("New", after - before)):
        print(f"\n{title}:")
        frame = Counter({l: n for l, n in diff.items() if FRAME.match(l)})
        includes = sum(n for l, n in frame.items() if l.startswith("#include"))
        print(f"  {includes} #include lines, {sum(frame.values()) - includes} namespace, using and guard lines")
        if title == "Gone":
            print("  " + ", ".join(sorted(l[9:] for l in frame if l.startswith("#include"))) + " (not used)")
        for line, count in diff.items():
            if line in frame:
                continue
            allowed = title == "New" and (line in DECLARED or line.startswith("// "))
            bad += not allowed
            print(f"  {'      ' if allowed else 'WRONG '}{count}x {line}")

    def places(block):
        return [n for n, text in new.items() for _ in range(("\n" + text).count("\n" + block + "\n"))]

    old_blocks = blocks(old)
    whole = 0
    print()
    for block in old_blocks:
        if len(places(block)) == 1:
            whole += 1
            continue
        # Variables declared line after line that were separated: look for each on its own.
        parts = statements(block)
        wrong = [p for p in parts if len(places(p)) != 1]
        bad += len(wrong) + (len(parts) < 2)
        for part in wrong or ([block] if len(parts) < 2 else []):
            print(f"WRONG: in {len(places(part))} places: {part.splitlines()[0]}")
        if not wrong and len(parts) > 1:
            print("Neighbours that no longer stand together, each found once and unchanged:")
            for part in parts:
                print(f"  {places(part)[0].rsplit('/', 1)[1]}: {part.splitlines()[-1] if part[-1] == ';' and part[0] == '/' else part.splitlines()[0]}")
    print(f"\nBlocks: {len(old_blocks)}, of which {whole} are in exactly one new file, whole and unchanged")
    for old_line, new_line in CHANGED.items():
        print(f"Changed on purpose: '{old_line}' -> '{new_line}'")
    print("\nOK: moves only" if not bad else f"\n{bad} differences")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
