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

Usage:
    scripts/changelog.py --check
        Check every fragment (kind, length, plain words) and the headers of
        CHANGELOG.md. Exits non-zero on any problem.

    scripts/changelog.py --release VERSION [--date YYYY-MM-DD]
                         [--engine-date YYYY-MM-DD] [--dry-run]
        Merge the fragments into a new section at the top of CHANGELOG.md and
        delete them. VERSION may be "nightly", which means
        <Cargo workspace version>-nightly.<YYYYMMDD of --date>. The engine date
        defaults to the commit date in pins/ladybird.json. --dry-run prints the
        section and changes nothing.

Only the Python standard library is used, so this runs anywhere (no build needed).
"""

from __future__ import annotations

import argparse
import datetime as _dt
import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

KINDS = ("new", "fixed", "smaller")
SECTION_TITLES = {"new": "New", "fixed": "Fixed", "smaller": "Smaller"}

HEADLINE_MAX = 100
DETAIL_MAX = 320
DETAIL_MAX_SENTENCES = 2

FRAGMENT_NAME = re.compile(r"^RAV-(\d+)-[a-z0-9]+(?:-[a-z0-9]+)*\.md$")
VERSION_RE = re.compile(r"^\d+\.\d+\.\d+(?:-[0-9A-Za-z]+(?:\.[0-9A-Za-z]+)*)?$")
HEADER_RE = re.compile(
    r"^## (?P<version>\S+) · (?P<date>[A-Z][a-z]+ \d{1,2}, \d{4}) · "
    r"Ladybird engine of (?P<engine>[A-Z][a-z]+ \d{1,2}, \d{4})$"
)
ENTRY_RE = re.compile(r"^- \*\*(?P<headline>[^*]+)\*\* (?P<detail>.+)$")

CHANGELOG_INTRO = """# What's new in Ravel

Every Ravel build, newest first, in plain words. Each build names the Ladybird
engine it was built with.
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
]
_HASH_LEN = (7, 40)

_SENTENCE_END = re.compile(r"[.!?](?:[\"')\]]*)(?=\s|$)")


@dataclass
class Fragment:
    path: Path
    number: int
    kind: str
    headline: str
    detail: str

    def render(self) -> str:
        return f"- **{self.headline}** {self.detail}"


class FragmentError(Exception):
    pass


def _sentences(text: str) -> int:
    return len(_SENTENCE_END.findall(text))


def text_problems(text: str) -> list[str]:
    """Plain-words checks shared by fragments and CHANGELOG.md entries."""
    problems = []
    seen = set()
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


def parse_fragment(path: Path) -> Fragment:
    """Parse and validate one fragment; raise FragmentError listing every problem."""
    problems = []
    name_match = FRAGMENT_NAME.match(path.name)
    if not name_match:
        problems.append("file name must look like RAV-<number>-<lowercase-slug>.md")

    try:
        raw = path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as err:
        raise FragmentError(f"{path.name}: can't read it ({err})") from err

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
            if kind not in KINDS:
                shown = repr(kind) if kind else "missing"
                problems.append(f"kind is {shown}; use one of: {', '.join(KINDS)}")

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


def load_fragments(unreleased: Path) -> tuple[list[Fragment], list[str]]:
    fragments, errors = [], []
    for path in fragment_paths(unreleased):
        try:
            fragments.append(parse_fragment(path))
        except FragmentError as err:
            errors.append(str(err))
    fragments.sort(key=lambda f: (KINDS.index(f.kind), f.number, f.path.name))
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
    return "\n".join(out) + "\n"


def check_changelog(text: str) -> list[str]:
    """Headers are well formed, versions unique, dates newest first, entries plain."""
    problems = []
    versions, dates = set(), []
    section = None
    for number, line in enumerate(text.splitlines(), 1):
        if line.startswith("## "):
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
            try:
                day = _dt.datetime.strptime(match.group("date"), "%B %d, %Y").date()
                _dt.datetime.strptime(match.group("engine"), "%B %d, %Y")
            except ValueError:
                problems.append(f"CHANGELOG.md:{number}: a date in the header is not a real date")
                continue
            if dates and day > dates[-1]:
                problems.append(f"CHANGELOG.md:{number}: {version} is newer than the build above it")
            dates.append(day)
            section = version
        elif line.startswith("### "):
            title = line[4:].strip()
            if section and title not in SECTION_TITLES.values():
                problems.append(
                    f"CHANGELOG.md:{number}: group {title!r} should be New, Fixed or Smaller"
                )
        elif line.startswith("- ") and section:
            match = ENTRY_RE.match(line)
            if not match:
                problems.append(f"CHANGELOG.md:{number}: entry must read '- **Headline.** Detail.'")
                continue
            for problem in check_headline(match.group("headline")) + check_detail(match.group("detail")):
                problems.append(f"CHANGELOG.md:{number}: {problem}")
    return problems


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
        errors += check_changelog(changelog.read_text(encoding="utf-8"))
    else:
        errors.append("CHANGELOG.md is missing")
    if errors:
        print("Release notes need fixing:\n" + "\n".join(errors), file=sys.stderr)
        return 1
    count = len(fragment_paths(root / "changes" / "unreleased"))
    print(f"changelog: OK ({count} unreleased fragment{'s' if count != 1 else ''})")
    return 0


def run_release(root: Path, version: str, day: _dt.date, engine: _dt.date | None,
                dry_run: bool) -> int:
    if version == "nightly":
        version = f"{workspace_version(root / 'Cargo.toml')}-nightly.{day.strftime('%Y%m%d')}"
    if not VERSION_RE.match(version):
        print(f"error: {version!r} is not a version number (e.g. 0.1.0-nightly.20261216)",
              file=sys.stderr)
        return 2
    unreleased = root / "changes" / "unreleased"
    fragments, errors = load_fragments(unreleased)
    if errors:
        print("Release notes need fixing first:\n" + "\n".join(errors), file=sys.stderr)
        return 1
    if not fragments:
        print("error: no fragments in changes/unreleased; nothing to release", file=sys.stderr)
        return 1
    changelog_path = root / "CHANGELOG.md"
    changelog = changelog_path.read_text(encoding="utf-8") if changelog_path.exists() else ""
    if re.search(rf"^## {re.escape(version)} ", changelog, re.MULTILINE):
        print(f"error: CHANGELOG.md already has {version}", file=sys.stderr)
        return 1
    if engine is None:
        engine = engine_date_from_pin(root / "pins" / "ladybird.json")

    section = render_section(version, day, engine, fragments)
    if dry_run:
        print(section, end="")
        return 0
    changelog_path.write_text(insert_section(changelog, section), encoding="utf-8")
    for fragment in fragments:
        fragment.path.unlink()
    print(f"changelog: released {version} with {len(fragments)} entr"
          f"{'ies' if len(fragments) != 1 else 'y'}")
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
                      help="validate fragments and CHANGELOG.md")
    mode.add_argument("--release", metavar="VERSION",
                      help='merge fragments into a new CHANGELOG.md section ("nightly" for '
                           "<version>-nightly.<date>)")
    parser.add_argument("--date", type=_date_arg, default=None,
                        help="build date for --release (default: today)")
    parser.add_argument("--engine-date", type=_date_arg, default=None,
                        help="Ladybird engine date (default: from pins/ladybird.json)")
    parser.add_argument("--dry-run", action="store_true",
                        help="with --release, print the section and change nothing")
    parser.add_argument("--root", type=Path, default=ROOT, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)

    if args.check:
        return run_check(args.root)
    return run_release(args.root, args.release, args.date or _dt.date.today(),
                       args.engine_date, args.dry_run)


if __name__ == "__main__":
    sys.exit(main())
