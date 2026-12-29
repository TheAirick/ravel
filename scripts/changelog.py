#!/usr/bin/env python3
"""Ravel release notes: check change fragments and fold them into CHANGELOG.md.

Every branch that changes something users can notice adds one small file,
changes/unreleased/RAV-<n>-<slug>.md, holding its own release-note entry:

    ---
    kind: new
    ---
    One sentence about what changed for the user.

    One or two sentences of detail.

`kind` is one of: new, fixed, smaller. The first paragraph is the headline (it is
shown in bold); the rest is the detail. Write for everyone: no file names, paths,
commit hashes, issue keys or code.

Engine updates (the nightly Ladybird bump) add changes/unreleased/ladybird-<YYYY-MM-DD>.md
with kind: engine and a short list of plain-English highlights from the Ladybird team:

    ---
    kind: engine
    ---
    - Pages with large tables scroll more smoothly.
    - More sites that use web fonts show the right letters.

They render last in a build, after Ravel's own news, under
"Engine: Ladybird of <date>", credited to the Ladybird team.

Usage:
    scripts/changelog.py --check
        Check every fragment (kind, length, plain words), changes/nightly.json,
        and the headers of CHANGELOG.md. Exits non-zero on any problem.

    scripts/changelog.py --check-release
        Same as --check, and also confirm this tree is a clean nightly release
        (no unreleased fragments, top CHANGELOG.md header matches
        <version>-nightly.<N>, and clean git working tree when in a git repo).

    scripts/changelog.py --release VERSION [--date YYYY-MM-DD]
                         [--engine-date YYYY-MM-DD] [--dry-run]
        Merge the fragments into a new section at the top of CHANGELOG.md and
        delete them. VERSION may be "nightly", which means
        <Cargo workspace version>-nightly.<N> (incrementing changes/nightly.json
        by one on every cut). The engine date defaults to the commit date in
        pins/ladybird.json and --date defaults to today in UTC. Nothing is
        written unless the new CHANGELOG.md passes --check, and fragments are
        only deleted after CHANGELOG.md and changes/nightly.json are written.
        --dry-run prints the section and changes nothing.

Only the Python standard library is used, so this runs anywhere (no build needed).
"""

from __future__ import annotations

import argparse
import contextlib
import datetime as _dt
import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NIGHTLY_COUNTER_REL = Path("changes") / "nightly.json"

KINDS = ("new", "fixed", "smaller")
ENGINE_KIND = "engine"
ALL_KINDS = (ENGINE_KIND,) + KINDS
SECTION_TITLES = {"new": "New", "fixed": "Fixed", "smaller": "Smaller"}
ENGINE_TITLE = "Engine: Ladybird of {date}"
ENGINE_CREDIT = "Highlights from the Ladybird team's work on the engine:"

HEADLINE_MAX = 100
DETAIL_MAX = 320
DETAIL_MAX_SENTENCES = 2
ENGINE_BULLET_MAX = 200
ENGINE_BULLETS_MAX = 6

FRAGMENT_NAME = re.compile(r"^RAV-(\d+)-[a-z0-9]+(?:-[a-z0-9]+)*\.md$")
ENGINE_NAME = re.compile(r"^ladybird-(\d{4}-\d{2}-\d{2})\.md$")
VERSION_RE = re.compile(r"^\d+\.\d+\.\d+(?:-[0-9A-Za-z]+(?:\.[0-9A-Za-z]+)*)?$")
LEGACY_NIGHTLY_RE = re.compile(r"^\d+\.\d+\.\d+-nightly\.(\d{8})(?:\.[2-9]\d*)?$")
SEQ_NIGHTLY_RE = re.compile(r"^\d+\.\d+\.\d+-nightly\.([1-9]\d*)$")
HEADER_RE = re.compile(
    r"^## (?P<version>\S+) · (?P<date>[A-Z][a-z]+ \d{1,2}, \d{4}) · "
    r"Ladybird engine of (?P<engine>[A-Z][a-z]+ \d{1,2}, \d{4})$"
)
ENTRY_RE = re.compile(r"^- \*\*(?P<headline>[^*]+)\*\* (?P<detail>.+)$")
ENGINE_TITLE_RE = re.compile(r"^Engine: Ladybird of (?P<date>[A-Z][a-z]+ \d{1,2}, \d{4})$")

CHANGELOG_INTRO = """# What's new in Ravel

Every Ravel build, newest first, in plain words. Each build names the Ladybird
engine it was built with, and a build with a newer engine also has highlights
from the Ladybird team's work on it.
"""

# Things that don't belong in notes written for everyone.
_CODE_EXT = (
    "rs|cpp|cc|cxx|c|h|hpp|qml|js|mjs|ts|py|sh|nix|toml|json|md|txt|cmake|lock|"
    "yml|yaml|desktop|conf|ini|xml|svg|png|so|patch|diff"
)
FORBIDDEN = [
    (re.compile(r"https?://\S+|\b[a-z][a-z0-9+.-]*://\S*"), "a link or internal address"),
    (re.compile(r"(?:^|[\s(\"'])(?:~|\.{1,2})?/[\w.-]"), "a file path"),
    (re.compile(r"\b[\w-]+/[\w./-]*\.\w+"), "a file path"),
    (re.compile(r"\b[\w.-]+\.(?:%s)\b" % _CODE_EXT, re.IGNORECASE), "a file name"),
    (re.compile(r"\$[A-Za-z_{]"), "an environment variable"),
    (re.compile(r"`"), "code formatting (backticks)"),
    (re.compile(r"\bRAV-\d+\b", re.IGNORECASE), "an issue key"),
    (re.compile(r"\b(?:[0-9a-f]*\d[0-9a-f]*[a-f][0-9a-f]*|[0-9a-f]*[a-f][0-9a-f]*\d[0-9a-f]*)\b"),
     "a commit hash"),
    (re.compile(r"\bcommit\b", re.IGNORECASE), "talk of commits"),
    # _slanted_ or __bold__ words; underscores inside a name (snake_case) or an address are fine.
    (re.compile(r"(?<![\w/.:@=&?#%+~\\])_+(?=[^\s_]).*?[^\s_\\]_+(?![\w/@=&?#%+~])(?![.:]\w)"),
     "text slanted with underscores, which the website can't show (use plain words)"),
]
_HASH_LEN = (7, 40)

_SENTENCE_END = re.compile(r"[.!?](?:[\"')\]]*)(?=\s|$)")


@dataclass
class Fragment:
    path: Path
    number: int  # RAV number; 0 for engine fragments
    kind: str
    headline: str = ""
    detail: str = ""
    bullets: tuple = ()
    engine_date: _dt.date | None = None

    def render(self) -> str:
        if self.kind == ENGINE_KIND:
            return "\n".join(f"- {b}" for b in self.bullets)
        return f"- **{self.headline}** {self.detail}"


class FragmentError(Exception):
    pass


def _sentences(text: str) -> int:
    return len(_SENTENCE_END.findall(text))


def text_problems(text: str) -> list[str]:
    """Plain-words checks shared by fragments and CHANGELOG.md entries."""
    problems = []
    seen = set()
    # A literal tag is safe to demonstrate in inline code.
    text = re.sub(r"(?<![\\`])`<[a-zA-Z/!][^`\n]*>`(?!`)", "example", text)
    for pattern, what in FORBIDDEN:
        for match in pattern.finditer(text):
            found = match.group(0).strip(" (\"'")
            if what == "a commit hash" and not (_HASH_LEN[0] <= len(found) <= _HASH_LEN[1]):
                continue
            if what not in seen:
                problems.append(f"contains {what}: {found!r}")
                seen.add(what)
            break
    return problems


def check_headline(headline: str) -> list[str]:
    problems = []
    if not headline:
        return ["the headline (first paragraph) is empty"]
    if "\n" in headline:
        problems.append("the headline must be a single line")
    if len(headline) > HEADLINE_MAX:
        problems.append(f"the headline is {len(headline)} characters; keep it to {HEADLINE_MAX}")
    if not re.search(r"[.!?]$", headline):
        problems.append("the headline must end with a full stop")
    elif _sentences(headline) != 1:
        problems.append("the headline must be one sentence")
    if "*" in headline:
        problems.append("don't use * in the headline (it is made bold for you)")
    return problems + text_problems(headline)


def check_detail(detail: str) -> list[str]:
    problems = []
    if not detail:
        return ["add one or two sentences of detail after the headline"]
    if len(detail) > DETAIL_MAX:
        problems.append(f"the detail is {len(detail)} characters; keep it to {DETAIL_MAX}")
    if not re.search(r"[.!?][\"')\]]*$", detail):
        problems.append("the detail must end with a full stop")
    count = _sentences(detail)
    if count > DETAIL_MAX_SENTENCES:
        problems.append(f"the detail has {count} sentences; keep it to {DETAIL_MAX_SENTENCES}")
    return problems + text_problems(detail)


def check_engine_bullet(bullet: str) -> list[str]:
    problems = []
    if not bullet:
        return ["an engine highlight is empty"]
    if len(bullet) > ENGINE_BULLET_MAX:
        problems.append(
            f"an engine highlight is {len(bullet)} characters; keep it to {ENGINE_BULLET_MAX}"
        )
    if not re.search(r"[.!?][\"')\]]*$", bullet):
        problems.append("each engine highlight must end with a full stop")
    elif _sentences(bullet) > DETAIL_MAX_SENTENCES:
        problems.append("keep each engine highlight to one or two sentences")
    if "*" in bullet:
        problems.append("don't use * in engine highlights")
    return problems + text_problems(bullet)


def _engine_bullets(body: str) -> tuple[list[str], list[str]]:
    """Split an engine fragment body into bullets; indented lines continue a bullet."""
    bullets, problems = [], []
    for line in body.splitlines():
        stripped = line.strip()
        if not stripped:
            continue
        if stripped.startswith("- "):
            bullets.append(stripped[2:].strip())
        elif bullets and line[:1].isspace():
            bullets[-1] += " " + stripped
        else:
            problems.append(f"engine fragments hold only '- ' highlights; found {stripped[:40]!r}")
    if not bullets:
        problems.append("add at least one '- ' highlight from the Ladybird team")
    elif len(bullets) > ENGINE_BULLETS_MAX:
        problems.append(f"{len(bullets)} engine highlights; keep it to {ENGINE_BULLETS_MAX}")
    for bullet in bullets:
        problems += check_engine_bullet(bullet)
    return bullets, problems


# In a Markdown link, a backtick in the destination or title is literal.
# Scan from each closing bracket. Matching a reference label from its opening
# bracket can swallow an earlier inline link on the same line.
_LINK_START = re.compile(r"\](?:\s*\(|:)")
_REFERENCE_END = re.compile(r"$", re.M)
_INLINE_END = re.compile(r"\)")
_LINK_TARGET = re.compile(
    r"""[ \t]*https?://[^\s`<>()\\]+(?:[ \t]+(?:"[^"`\\\n]*"|'[^'`\\\n]*'|\([^`()\\\n]*\)))?[ \t]*""",
    re.I,
)

# Every URI scheme starts with an ASCII letter, so the HTML prefix also
# rejects URI autolinks (including HTTP and HTTPS). Email can start with
# punctuation. Match the first @ after one character to avoid backtracking
# over every possible separator in a malformed address.
_ANGLE_MARKUP = re.compile(r"<[a-zA-Z/!?]|<[^\s<>][^\s<>@]*@[^\s<>]+>")


def _scan_inline(line: str) -> tuple[bool, bool]:
    """Return whether the line contains forbidden markup and an unclosed span."""
    forbidden = False
    width = 0
    i = 0
    while i < len(line):
        if line[i] == "`":
            start = i
            while i < len(line) and line[i] == "`":
                i += 1
            if not width:
                width = i - start
            elif i - start == width:
                width = 0
        elif width:
            # Backslashes are literal in code, even just before its closing run.
            i += 1
        elif line[i] == "<" and _ANGLE_MARKUP.match(line, i):
            # The opening angle bracket wins over backticks inside the construct.
            forbidden = True
            terminator = ">"
            if line.startswith("<?", i):
                terminator = "?>"
            elif line.startswith("<!--", i):
                terminator = "-->"
            end = line.find(terminator, i + 1)
            if end == -1:
                break
            i = end + len(terminator)
        else:
            # Consume each escape pair together, including a doubled backslash.
            i += 2 if line[i] == "\\" else 1
    return forbidden, bool(width)


def markup_problems(text: str) -> list[str]:
    problems = []
    # Inspect every link on the original input, including reference definitions.
    # Never let a code span starting in a malformed link hide later markup.
    for start in _LINK_START.finditer(text):
        target = _LINK_TARGET.match(text, start.end())
        closing = _REFERENCE_END if start[0] == "]:" else _INLINE_END
        if not target or not closing.match(text, target.end()):
            problems.append("use only simple HTTP or HTTPS links without backticks")
            break
    # Markdown can carry a span across lines. If any delimiter is ambiguous,
    # validate the whole original text, including previously matched spans.
    forbidden = False
    for number, line in enumerate(text.splitlines(), 1):
        has_markup, unclosed = _scan_inline(line)
        forbidden |= has_markup
        if unclosed:
            problems.append(f"line {number}: unclosed inline code span (close it on the same line)")
            break
    if forbidden or (problems and _ANGLE_MARKUP.search(text)):
        problems.append("raw HTML and angle-bracket links are not allowed outside inline code")
    return problems


def parse_fragment(path: Path) -> Fragment:
    """Parse and validate one fragment; raise FragmentError listing every problem."""
    problems = []
    name_match = FRAGMENT_NAME.match(path.name)
    engine_match = ENGINE_NAME.match(path.name)
    engine_date = None
    if engine_match:
        try:
            engine_date = _dt.date.fromisoformat(engine_match.group(1))
        except ValueError:
            problems.append(f"{engine_match.group(1)} in the file name is not a real date")
    elif not name_match:
        problems.append("file name must look like RAV-<number>-<lowercase-slug>.md "
                        "(or ladybird-<YYYY-MM-DD>.md for an engine update)")

    try:
        raw = path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as err:
        raise FragmentError(f"{path.name}: can't read it ({err})") from err

    problems.extend(markup_problems(raw))
    lines = raw.replace("\r\n", "\n").split("\n")
    kind = ""
    body = ""
    if not lines or lines[0].strip() != "---":
        problems.append("must start with a front-matter block (---, kind: ..., ---)")
    else:
        try:
            end = next(i for i in range(1, len(lines)) if lines[i].strip() == "---")
        except StopIteration:
            end = None
            problems.append("the front-matter block is not closed with ---")
        if end is not None:
            for line in lines[1:end]:
                if not line.strip():
                    continue
                key, sep, value = line.partition(":")
                key, value = key.strip(), value.strip().strip("\"'")
                if not sep:
                    problems.append(f"front-matter line is not 'key: value': {line.strip()!r}")
                elif key == "kind":
                    kind = value
                else:
                    problems.append(f"unknown front-matter key {key!r} (only 'kind' is used)")
            body = "\n".join(lines[end + 1:]).strip()
            if kind not in ALL_KINDS:
                shown = repr(kind) if kind else "missing"
                problems.append(f"kind is {shown}; use one of: {', '.join(KINDS)} "
                                "(or engine, in a ladybird-<YYYY-MM-DD>.md file)")
            elif engine_match and kind != ENGINE_KIND:
                problems.append("a ladybird-<date>.md fragment must have kind: engine")
            elif not engine_match and kind == ENGINE_KIND:
                problems.append("kind: engine belongs in a ladybird-<YYYY-MM-DD>.md fragment")

    if engine_match:
        bullets, bullet_problems = _engine_bullets(body)
        problems += bullet_problems
        if problems:
            raise FragmentError(f"{path.name}:\n" + "\n".join(f"  - {p}" for p in problems))
        return Fragment(path, 0, ENGINE_KIND, bullets=tuple(bullets), engine_date=engine_date)

    paragraphs = [p.strip() for p in re.split(r"\n\s*\n", body) if p.strip()]
    if re.search(r"^\s*(?:#|[-*+] |\d+\. )", body, re.MULTILINE):
        problems.append("write plain sentences (no headings or lists)")
    headline = paragraphs[0] if paragraphs else ""
    detail = " ".join(" ".join(p.split()) for p in paragraphs[1:])
    problems += check_headline(headline)
    problems += check_detail(detail)

    if problems:
        raise FragmentError(f"{path.name}:\n" + "\n".join(f"  - {p}" for p in problems))
    return Fragment(path, int(name_match.group(1)), kind, headline, detail)


def fragment_paths(unreleased: Path) -> list[Path]:
    if not unreleased.is_dir():
        return []
    return sorted(
        p for p in unreleased.iterdir()
        if p.is_file() and p.suffix == ".md" and not p.name.startswith(".")
        and p.name != "README.md"
    )


def stray_files(unreleased: Path) -> list[str]:
    """Files in changes/unreleased that aren't fragments and would be silently skipped."""
    if not unreleased.is_dir():
        return []
    return sorted(
        f"{p.name}: fragments must be .md files (this one would be ignored)"
        for p in unreleased.iterdir()
        if not p.name.startswith(".") and (not p.is_file() or p.suffix != ".md")
    )


def load_fragments(unreleased: Path) -> tuple[list[Fragment], list[str]]:
    fragments, errors = [], stray_files(unreleased)
    for path in fragment_paths(unreleased):
        try:
            fragments.append(parse_fragment(path))
        except FragmentError as err:
            errors.append(str(err))

    def order(f: Fragment):
        if f.kind == ENGINE_KIND:  # after Ravel's own news, newest engine update first
            return (len(KINDS), -f.engine_date.toordinal(), f.path.name)
        return (KINDS.index(f.kind), f.number, f.path.name)

    fragments.sort(key=order)
    return fragments, errors


def human_date(day: _dt.date) -> str:
    return f"{day.strftime('%B')} {day.day}, {day.year}"


def render_section(version: str, day: _dt.date, engine: _dt.date,
                   fragments: list[Fragment]) -> str:
    out = [f"## {version} · {human_date(day)} · Ladybird engine of {human_date(engine)}"]
    for kind in KINDS:
        entries = [f for f in fragments if f.kind == kind]
        if not entries:
            continue
        out += ["", f"### {SECTION_TITLES[kind]}", ""]
        out += [f.render() for f in entries]
    engine_notes = [f for f in fragments if f.kind == ENGINE_KIND]
    if engine_notes:
        out += ["", f"### {ENGINE_TITLE.format(date=human_date(engine))}", "", ENGINE_CREDIT, ""]
        out += [f.render() for f in engine_notes]
    return "\n".join(out) + "\n"


def _parse_human_date(text: str) -> _dt.date:
    return _dt.datetime.strptime(text, "%B %d, %Y").date()


def sequential_nightly_number(version: str) -> int | None:
    """Return N for `<ver>-nightly.<N>`, or None for legacy 8-digit date nightlies and others."""
    if LEGACY_NIGHTLY_RE.match(version):
        return None
    match = SEQ_NIGHTLY_RE.match(version)
    return int(match.group(1)) if match else None


def read_nightly_counter(root: Path) -> tuple[int, str]:
    """Read and validate changes/nightly.json as (number, iso_date_or_empty)."""
    path = root / NIGHTLY_COUNTER_REL
    if not path.is_file():
        raise ValueError(f"{NIGHTLY_COUNTER_REL.as_posix()} is missing")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as err:
        raise ValueError(f"{NIGHTLY_COUNTER_REL.as_posix()}: invalid JSON ({err})") from err
    if not isinstance(data, dict):
        raise ValueError(f"{NIGHTLY_COUNTER_REL.as_posix()}: expected a JSON object")
    extra = sorted(set(data) - {"number", "date"})
    if extra:
        raise ValueError(
            f"{NIGHTLY_COUNTER_REL.as_posix()}: unknown key(s): {', '.join(extra)}"
        )
    if "number" not in data or "date" not in data:
        raise ValueError(f"{NIGHTLY_COUNTER_REL.as_posix()}: must contain 'number' and 'date'")
    number = data["number"]
    date_str = data["date"]
    if isinstance(number, bool) or not isinstance(number, int) or number < 0:
        raise ValueError(
            f"{NIGHTLY_COUNTER_REL.as_posix()}: 'number' must be a non-negative integer"
        )
    if not isinstance(date_str, str):
        raise ValueError(f"{NIGHTLY_COUNTER_REL.as_posix()}: 'date' must be a YYYY-MM-DD string")
    if date_str != "":
        try:
            if _dt.date.fromisoformat(date_str).isoformat() != date_str:
                raise ValueError("not canonical YYYY-MM-DD")
        except ValueError as err:
            raise ValueError(
                f"{NIGHTLY_COUNTER_REL.as_posix()}: 'date' {date_str!r} is not a YYYY-MM-DD date"
            ) from err
    return number, date_str


def _parse_changelog_headers(text: str) -> list[tuple[str, _dt.date]]:
    headers: list[tuple[str, _dt.date]] = []
    for line in text.splitlines():
        match = HEADER_RE.match(line)
        if not match:
            continue
        try:
            headers.append((match.group("version"), _parse_human_date(match.group("date"))))
        except ValueError:
            continue
    return headers


def check_nightly_counter(root: Path, changelog_text: str) -> list[str]:
    """Validate changes/nightly.json matches the builds recorded in CHANGELOG.md."""
    try:
        number, date_str = read_nightly_counter(root)
    except ValueError as err:
        return [str(err)]

    headers = _parse_changelog_headers(changelog_text)
    seq = [
        (n, day)
        for version, day in headers
        if (n := sequential_nightly_number(version)) is not None
    ]
    legacy = [
        (version, day) for version, day in headers if LEGACY_NIGHTLY_RE.match(version)
    ]

    problems: list[str] = []
    if seq:
        expected_num = seq[0][0]
        if number != expected_num:
            problems.append(
                f"{NIGHTLY_COUNTER_REL.as_posix()}: number is {number}, expected {expected_num} "
                "to match the newest sequential nightly in CHANGELOG.md"
            )
        if sequential_nightly_number(headers[0][0]) is not None:
            expected_date = seq[0][1].isoformat()
            if date_str != expected_date:
                problems.append(
                    f"{NIGHTLY_COUNTER_REL.as_posix()}: date is {date_str!r}, "
                    f"expected {expected_date!r} to match CHANGELOG.md"
                )
    elif legacy:
        expected_num = len(legacy)
        expected_date = legacy[0][1].isoformat()
        if number != expected_num:
            problems.append(
                f"{NIGHTLY_COUNTER_REL.as_posix()}: number is {number}, expected {expected_num} "
                "to match the legacy nightly builds in CHANGELOG.md"
            )
        if date_str != expected_date:
            problems.append(
                f"{NIGHTLY_COUNTER_REL.as_posix()}: date is {date_str!r}, "
                f"expected {expected_date!r} to match CHANGELOG.md"
            )
    else:
        if number != 0:
            problems.append(
                f"{NIGHTLY_COUNTER_REL.as_posix()}: number is {number}, expected 0 when "
                "CHANGELOG.md has no nightly builds"
            )
        if date_str != "":
            problems.append(
                f"{NIGHTLY_COUNTER_REL.as_posix()}: date is {date_str!r}, expected '' when "
                "CHANGELOG.md has no nightly builds"
            )
    return problems


def check_changelog(text: str) -> list[str]:
    """Headers well formed, versions unique, newest first, groups in order, entries plain."""
    problems = markup_problems(text)
    versions, dates = set(), []
    seq_numbers: list[int] = []
    seen_legacy_nightly = False
    section = None  # version of the build being read
    engine_day = None  # its engine date
    group = None  # "engine" or a KINDS key
    groups_seen: list[str] = []
    engine_bullets = 0
    engine_credit = False

    def end_engine_group(number: int) -> None:
        if group == ENGINE_KIND:
            if not engine_credit:
                problems.append(f"CHANGELOG.md:{number}: the Engine group must credit "
                                "the Ladybird team")
            if not engine_bullets:
                problems.append(f"CHANGELOG.md:{number}: the Engine group has no highlights")

    lines = text.splitlines()
    for number, line in enumerate(lines, 1):
        if line.startswith("## ") or line.startswith("### "):
            end_engine_group(number)
        if line.startswith("## "):
            group, groups_seen = None, []
            match = HEADER_RE.match(line)
            if not match:
                problems.append(
                    f"CHANGELOG.md:{number}: header must read "
                    "'## <version> · <Month D, YYYY> · Ladybird engine of <Month D, YYYY>'"
                )
                section = None
                continue
            version = match.group("version")
            if not VERSION_RE.match(version):
                problems.append(f"CHANGELOG.md:{number}: {version!r} is not a version number")
            if version in versions:
                problems.append(f"CHANGELOG.md:{number}: version {version} appears twice")
            versions.add(version)
            seq_num = sequential_nightly_number(version)
            if seq_num is not None:
                if seen_legacy_nightly:
                    problems.append(
                        f"CHANGELOG.md:{number}: date-based nightly cannot appear above "
                        f"sequential nightly {version}"
                    )
                if seq_numbers and seq_num >= seq_numbers[-1]:
                    problems.append(
                        f"CHANGELOG.md:{number}: sequential nightly {version} must strictly "
                        "decrease below the build above it"
                    )
                seq_numbers.append(seq_num)
            elif LEGACY_NIGHTLY_RE.match(version):
                seen_legacy_nightly = True
            try:
                day = _parse_human_date(match.group("date"))
                engine_day = _parse_human_date(match.group("engine"))
            except ValueError:
                problems.append(f"CHANGELOG.md:{number}: a date in the header is not a real date")
                section = None
                continue
            if dates and day > dates[-1]:
                problems.append(f"CHANGELOG.md:{number}: {version} is newer than the build above it")
            dates.append(day)
            section = version
        elif line.startswith("### "):
            title = line[4:].strip()
            if not section:
                continue
            engine_match = ENGINE_TITLE_RE.match(title)
            if engine_match:
                group = ENGINE_KIND
                engine_bullets, engine_credit = 0, False
                try:
                    if _parse_human_date(engine_match.group("date")) != engine_day:
                        problems.append(f"CHANGELOG.md:{number}: the Engine group's date must "
                                        "match the build's Ladybird engine date")
                except ValueError:
                    problems.append(f"CHANGELOG.md:{number}: the Engine date is not a real date")
            elif title in SECTION_TITLES.values():
                group = next(k for k, v in SECTION_TITLES.items() if v == title)
            else:
                problems.append(f"CHANGELOG.md:{number}: group {title!r} should be "
                                "New, Fixed, Smaller or Engine: Ladybird of <date>")
                group = None
                continue
            order = list(KINDS) + [ENGINE_KIND]
            if group in groups_seen:
                problems.append(f"CHANGELOG.md:{number}: group {title!r} appears twice in {section}")
            elif groups_seen and order.index(group) < order.index(groups_seen[-1]):
                problems.append(f"CHANGELOG.md:{number}: groups go in the order "
                                "New, Fixed, Smaller, Engine")
            groups_seen.append(group)
        elif not section or not line.strip():
            continue
        elif group == ENGINE_KIND:
            if line.startswith("- "):
                engine_bullets += 1
                for problem in check_engine_bullet(line[2:].strip()):
                    problems.append(f"CHANGELOG.md:{number}: {problem}")
            elif "Ladybird team" in line:
                engine_credit = True
        elif line.startswith("- "):
            match = ENTRY_RE.match(line)
            if not match:
                problems.append(f"CHANGELOG.md:{number}: entry must read '- **Headline.** Detail.'")
                continue
            for problem in check_headline(match.group("headline")) + check_detail(match.group("detail")):
                problems.append(f"CHANGELOG.md:{number}: {problem}")
    end_engine_group(len(lines))
    return problems


def newest_build(text: str) -> tuple[str, _dt.date] | None:
    """The version and date of the first (newest) build header, if any."""
    for line in text.splitlines():
        match = HEADER_RE.match(line)
        if match:
            try:
                return match.group("version"), _parse_human_date(match.group("date"))
            except ValueError:
                return None
    return None


def insert_section(changelog: str, section: str) -> str:
    if not changelog.strip():
        changelog = CHANGELOG_INTRO
    lines = changelog.splitlines(keepends=True)
    for index, line in enumerate(lines):
        if line.startswith("## "):
            return "".join(lines[:index]) + section + "\n" + "".join(lines[index:])
    return changelog.rstrip("\n") + "\n\n" + section


def engine_date_from_pin(pin: Path) -> _dt.date:
    data = json.loads(pin.read_text(encoding="utf-8"))
    stamp = data.get("commit_date") or ""
    match = re.match(r"(\d{4}-\d{2}-\d{2})", stamp)
    if not match:
        version = data.get("version", "")
        match = re.search(r"(\d{4}-\d{2}-\d{2})$", version)
    if not match:
        raise ValueError(f"no engine date in {pin}")
    return _dt.date.fromisoformat(match.group(1))


def workspace_version(cargo_toml: Path) -> str:
    in_package = False
    for line in cargo_toml.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if stripped.startswith("["):
            in_package = stripped in ("[workspace.package]", "[package]")
            continue
        match = re.match(r'version\s*=\s*"([^"]+)"', stripped)
        if in_package and match:
            return match.group(1)
    raise ValueError(f"no version in {cargo_toml}")


def run_check(root: Path) -> int:
    _, errors = load_fragments(root / "changes" / "unreleased")
    changelog = root / "CHANGELOG.md"
    if changelog.exists():
        changelog_text = changelog.read_text(encoding="utf-8")
        errors += check_changelog(changelog_text)
        errors += check_nightly_counter(root, changelog_text)
    else:
        errors.append("CHANGELOG.md is missing")
    if errors:
        print("Release notes need fixing:\n" + "\n".join(errors), file=sys.stderr)
        return 1
    count = len(fragment_paths(root / "changes" / "unreleased"))
    print(f"changelog: OK ({count} unreleased fragment{'s' if count != 1 else ''})")
    return 0


def _git_output(root: Path, *args: str) -> str | None:
    try:
        result = subprocess.run(
            ["git", "-C", str(root), *args],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError:
        return None
    if result.returncode != 0:
        return None
    return result.stdout.strip()


def run_check_release(root: Path) -> int:
    _, errors = load_fragments(root / "changes" / "unreleased")
    changelog = root / "CHANGELOG.md"
    changelog_text = ""
    if changelog.exists():
        changelog_text = changelog.read_text(encoding="utf-8")
        errors += check_changelog(changelog_text)
        errors += check_nightly_counter(root, changelog_text)
    else:
        errors.append("CHANGELOG.md is missing")

    pending = fragment_paths(root / "changes" / "unreleased")
    if pending:
        errors.append(
            f"{len(pending)} unreleased fragment{'s' if len(pending) != 1 else ''} still in "
            "changes/unreleased; run scripts/changelog.py --release nightly first"
        )

    expected_version = ""
    try:
        number, _ = read_nightly_counter(root)
        base_ver = workspace_version(root / "Cargo.toml")
    except (OSError, ValueError) as err:
        errors.append(f"can't work out the expected nightly version ({err})")
    else:
        if number <= 0:
            errors.append(
                f"{NIGHTLY_COUNTER_REL.as_posix()}: number must be positive for a nightly release"
            )
        else:
            expected_version = f"{base_ver}-nightly.{number}"
            newest = newest_build(changelog_text) if changelog_text else None
            if not newest or newest[0] != expected_version:
                found = newest[0] if newest else "none"
                errors.append(
                    f"CHANGELOG.md top build is {found!r}, expected {expected_version!r}; "
                    "run scripts/changelog.py --release nightly first"
                )

    if _git_output(root, "rev-parse", "--is-inside-work-tree") == "true":
        status = _git_output(root, "status", "--porcelain")
        if status is None:
            errors.append("could not inspect git status")
        elif status:
            errors.append("working tree has uncommitted changes")

    if errors:
        print("Not a clean nightly release:\n" + "\n".join(errors), file=sys.stderr)
        return 1
    print(f"changelog: clean nightly release {expected_version}")
    return 0


def _has_version(changelog: str, version: str) -> bool:
    return re.search(rf"^## {re.escape(version)} ", changelog, re.MULTILINE) is not None


def _render_nightly_counter(number: int, day: _dt.date) -> str:
    return json.dumps({"number": number, "date": day.isoformat()}, indent=2) + "\n"


def _write_atomically(path: Path, text: str) -> None:
    fd, tmp = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as handle:
            handle.write(text)
        if path.exists():
            os.chmod(tmp, path.stat().st_mode & 0o777)
        os.replace(tmp, path)
    except BaseException:
        with contextlib.suppress(OSError):
            os.unlink(tmp)
        raise


def _fail(message: str, code: int = 1) -> int:
    print(f"error: {message}", file=sys.stderr)
    return code


def run_release(root: Path, version: str, day: _dt.date, engine: _dt.date | None,
                dry_run: bool) -> int:
    changelog_path = root / "CHANGELOG.md"
    counter_path = root / NIGHTLY_COUNTER_REL
    try:
        changelog = changelog_path.read_text(encoding="utf-8") if changelog_path.exists() else ""
    except OSError as err:
        return _fail(f"can't read CHANGELOG.md ({err})")

    try:
        current_num, _ = read_nightly_counter(root)
    except ValueError as err:
        return _fail(str(err))

    newest = newest_build(changelog)
    if newest and day < newest[1]:
        return _fail(f"the build date {day} is older than the newest build in CHANGELOG.md "
                     f"({newest[0]}, {newest[1]}); builds go newest first")

    new_counter: tuple[int, _dt.date] | None = None
    if version == "nightly":
        try:
            next_num = current_num + 1
            version = f"{workspace_version(root / 'Cargo.toml')}-nightly.{next_num}"
        except (OSError, ValueError) as err:
            return _fail(f"can't work out the nightly version ({err})")
        new_counter = (next_num, day)
    else:
        seq_num = sequential_nightly_number(version)
        if seq_num is not None:
            if seq_num <= current_num:
                return _fail(
                    f"{version} must be greater than the current nightly number {current_num} "
                    "(use --release nightly to pick the next number)"
                )
            new_counter = (seq_num, day)
    if not VERSION_RE.match(version):
        return _fail(f"{version!r} is not a version number (e.g. 0.1.0-nightly.6)", 2)
    if _has_version(changelog, version):
        return _fail(f"CHANGELOG.md already has {version}. Use --release nightly to pick the "
                     "next sequential nightly number, or pass a newer version")

    unreleased = root / "changes" / "unreleased"
    fragments, errors = load_fragments(unreleased)
    if errors:
        print("Release notes need fixing first:\n" + "\n".join(errors), file=sys.stderr)
        return 1
    if not fragments:
        return _fail("no fragments in changes/unreleased; nothing to release")
    if engine is None:
        try:
            engine = engine_date_from_pin(root / "pins" / "ladybird.json")
        except (OSError, ValueError) as err:
            return _fail(f"can't read the Ladybird engine date ({err}); pass --engine-date")
    engine_notes = [f for f in fragments if f.kind == ENGINE_KIND]
    if engine_notes and engine_notes[0].engine_date != engine:
        return _fail(f"the newest engine notes ({engine_notes[0].path.name}) are for "
                     f"{engine_notes[0].engine_date}, but this build uses the Ladybird engine of "
                     f"{engine}; fix the pin or pass --engine-date")

    section = render_section(version, day, engine, fragments)
    updated = insert_section(changelog, section)
    problems = check_changelog(updated)
    if problems:
        print("The new CHANGELOG.md would not pass --check, so nothing was written:\n"
              + "\n".join(problems), file=sys.stderr)
        return 1
    if dry_run:
        print(section, end="")
        return 0
    try:
        _write_atomically(changelog_path, updated)
    except OSError as err:
        return _fail(f"can't write CHANGELOG.md ({err}); it and the fragments are unchanged")
    if new_counter is not None:
        try:
            _write_atomically(counter_path, _render_nightly_counter(*new_counter))
        except OSError as err:
            with contextlib.suppress(OSError):
                if changelog:
                    _write_atomically(changelog_path, changelog)
                else:
                    changelog_path.unlink(missing_ok=True)
            return _fail(
                f"can't write {NIGHTLY_COUNTER_REL.as_posix()} ({err}); "
                "CHANGELOG.md and the fragments were restored"
            )
    left = []
    for fragment in fragments:
        try:
            fragment.path.unlink()
        except OSError as err:
            left.append(f"{fragment.path.name} ({err})")
    if left:
        return _fail(f"released {version}, but couldn't delete these fragments; delete them "
                     "by hand so they aren't released twice: " + ", ".join(left))
    print(f"changelog: released {version} with {len(fragments)} fragment"
          f"{'s' if len(fragments) != 1 else ''}")
    return 0


def _date_arg(value: str) -> _dt.date:
    try:
        return _dt.date.fromisoformat(value)
    except ValueError as err:
        raise argparse.ArgumentTypeError(f"{value!r} is not a YYYY-MM-DD date") from err


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Check change fragments and fold them into CHANGELOG.md."
    )
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true",
                      help="validate fragments, changes/nightly.json, and CHANGELOG.md")
    mode.add_argument("--check-release", action="store_true",
                      help="verify this commit is a clean cut nightly release")
    mode.add_argument("--release", metavar="VERSION",
                      help='merge fragments into a new CHANGELOG.md section ("nightly" for '
                           "<version>-nightly.<N>)")
    parser.add_argument("--date", type=_date_arg, default=None,
                        help="build date for --release (default: today in UTC)")
    parser.add_argument("--engine-date", type=_date_arg, default=None,
                        help="Ladybird engine date (default: from pins/ladybird.json)")
    parser.add_argument("--dry-run", action="store_true",
                        help="with --release, print the section and change nothing")
    parser.add_argument("--root", type=Path, default=ROOT, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if (args.check or args.check_release) and (args.dry_run or args.date or args.engine_date):
        parser.error("--dry-run, --date and --engine-date only go with --release")

    if args.check:
        return run_check(args.root)
    if args.check_release:
        return run_check_release(args.root)
    return run_release(
        args.root,
        args.release,
        args.date or _dt.datetime.now(_dt.timezone.utc).date(),
        args.engine_date,
        args.dry_run,
    )


if __name__ == "__main__":
    sys.exit(main())
