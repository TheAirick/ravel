#!/usr/bin/env python3
"""Unit tests for scripts/changelog.py. Run: python3 scripts/test_changelog.py"""

from __future__ import annotations

import contextlib
import datetime as dt
import io
import json
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import changelog  # noqa: E402

GOOD_HEADER = "## 0.1.0-nightly.20261215 · December 15, 2026 · Ladybird engine of December 12, 2026"


def fragment_text(kind="new", headline="Tabs sleep in levels now.",
                  detail="Idle tabs doze, then freeze, then unload."):
    return f"---\nkind: {kind}\n---\n{headline}\n\n{detail}\n"


class RepoCase(unittest.TestCase):
    """A throwaway repo root with Cargo.toml, a Ladybird pin and a CHANGELOG."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.unreleased = self.root / "changes" / "unreleased"
        self.unreleased.mkdir(parents=True)
        (self.unreleased / ".gitkeep").write_text("")
        (self.root / "pins").mkdir()
        (self.root / "pins" / "ladybird.json").write_text(json.dumps(
            {"version": "0-unstable-2026-12-12", "commit_date": "2026-12-12T08:24:04Z"}))
        (self.root / "Cargo.toml").write_text(textwrap.dedent("""\
            [workspace]
            members = ["crates/a"]

            [workspace.package]
            version = "0.1.0"
            edition = "2021"

            [workspace.dependencies]
            serde = { version = "1.0" }
            """))
        self.counter = self.root / "changes" / "nightly.json"
        self.counter.write_text(json.dumps({"number": 1, "date": "2026-12-15"}, indent=2) + "\n")
        self.changelog = self.root / "CHANGELOG.md"
        self.changelog.write_text(changelog.CHANGELOG_INTRO + "\n" + GOOD_HEADER + textwrap.dedent("""

            ### New

            - **Reader Mode is here.** Press Ctrl+Alt+R for a clean view of an article.
            """))

    def tearDown(self):
        self._tmp.cleanup()

    def add(self, name, text):
        path = self.unreleased / name
        path.write_text(text)
        return path

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = changelog.main([*argv, "--root", str(self.root)])
        return code, out.getvalue(), err.getvalue()


class ParseFragmentTests(RepoCase):
    def test_public_markup(self):
        for bad in ("<script>x</script>", "<img src=x onerror=x>", "<svg>", "[x](javascript:x)",
                    "[x](DATA:text/html,x)", "[x]( vbscript:x)", "[x]: javascript:x", r"\`<img>`"):
            with self.subTest(bad=bad), self.assertRaises(changelog.FragmentError):
                changelog.parse_fragment(self.add("RAV-1-test.md", fragment_text(detail=bad)))
            self.assertTrue(changelog.check_changelog(GOOD_HEADER + "\n" + bad))
        changelog.parse_fragment(self.add("RAV-1-test.md", fragment_text(detail="Write `<script>` here.")))
        self.assertFalse(changelog.markup_problems("[link](https://example.com)"))
        self.assertFalse(changelog.markup_problems('[link](https://example.com "title") and `<script>`'))
        self.assertFalse(changelog.markup_problems("[link]: https://example.com"))

    def test_link_backticks_cannot_hide_markup(self):
        for bad in ('[x](https://example.com "a `") <script>alert(1)</script> `',
                    '[x](https://example.com/`) <img src=x onerror=alert(1)> `',
                    '[x](https://example.com/`)[y](javascript:alert(1))`'):
            with self.subTest(bad=bad):
                self.assertTrue(changelog.markup_problems(bad))
                self.assertTrue(changelog.check_changelog(GOOD_HEADER + "\n" + bad))
                with self.assertRaises(changelog.FragmentError):
                    changelog.parse_fragment(self.add("RAV-1-test.md", fragment_text(detail=bad)))

    def test_processing_instruction_in_fragment(self):
        detail = "See <?php echo 1; ?> here."
        with self.assertRaisesRegex(changelog.FragmentError, "raw HTML"):
            changelog.parse_fragment(self.add("RAV-1-test.md", fragment_text(detail=detail)))

    def test_reference_label_cannot_consume_an_earlier_link(self):
        for bad in ("[x](javascript:x)", "[x](https://example.com/`) <script>alert(1)</script> `"):
            with self.subTest(bad=bad):
                self.assertTrue(changelog.markup_problems(bad + " [y]: https://example.com"))

    def test_good_fragment(self):
        frag = changelog.parse_fragment(self.add("RAV-48-sleep-levels.md", fragment_text()))
        self.assertEqual(frag.kind, "new")
        self.assertEqual(frag.number, 48)
        self.assertEqual(frag.headline, "Tabs sleep in levels now.")
        self.assertEqual(frag.detail, "Idle tabs doze, then freeze, then unload.")
        self.assertEqual(frag.render(),
                         "- **Tabs sleep in levels now.** Idle tabs doze, then freeze, then unload.")

    def test_detail_paragraphs_are_joined(self):
        path = self.add("RAV-1-x.md", "---\nkind: fixed\n---\nIt works.\n\nFirst line\nwraps here.\n")
        self.assertEqual(changelog.parse_fragment(path).detail, "First line wraps here.")

    def test_quoted_kind_and_crlf(self):
        path = self.add("RAV-2-x.md", '---\r\nkind: "smaller"\r\n---\r\nIt works.\r\n\r\nYes it does.\r\n')
        self.assertEqual(changelog.parse_fragment(path).kind, "smaller")

    def assertProblem(self, name, text, needle):
        with self.assertRaises(changelog.FragmentError) as ctx:
            changelog.parse_fragment(self.add(name, text))
        self.assertIn(needle, str(ctx.exception))

    def test_bad_kind(self):
        self.assertProblem("RAV-3-x.md", fragment_text(kind="feature"), "use one of: new, fixed, smaller")

    def test_missing_kind(self):
        self.assertProblem("RAV-3-x.md", "---\n---\nHi there.\n\nMore words.\n", "kind is missing")

    def test_unknown_key(self):
        self.assertProblem("RAV-3-x.md", "---\nkind: new\nthanks: Erik\n---\nHi.\n\nMore.\n",
                           "unknown front-matter key 'thanks'")

    def test_no_front_matter(self):
        self.assertProblem("RAV-3-x.md", "Hi there.\n\nMore words.\n", "front-matter")

    def test_unclosed_front_matter(self):
        self.assertProblem("RAV-3-x.md", "---\nkind: new\nHi there.\n", "not closed")

    def test_bad_file_name(self):
        self.assertProblem("sleep.md", fragment_text(), "RAV-<number>-<lowercase-slug>.md")
        self.assertProblem("RAV-9-Sleep_Levels.md", fragment_text(), "RAV-<number>")

    def test_missing_detail(self):
        self.assertProblem("RAV-3-x.md", "---\nkind: new\n---\nOnly a headline.\n", "detail")

    def test_long_headline(self):
        self.assertProblem("RAV-3-x.md", fragment_text(headline="Word " * 30 + "end."),
                           "keep it to 100")

    def test_two_sentence_headline(self):
        self.assertProblem("RAV-3-x.md", fragment_text(headline="One thing. Another thing."),
                           "one sentence")

    def test_headline_needs_full_stop(self):
        self.assertProblem("RAV-3-x.md", fragment_text(headline="No stop here"), "full stop")

    def test_too_many_detail_sentences(self):
        self.assertProblem("RAV-3-x.md", fragment_text(detail="One. Two. Three."), "3 sentences")

    def test_long_detail(self):
        self.assertProblem("RAV-3-x.md", fragment_text(detail="word " * 80 + "end."), "keep it to 320")

    def test_lists_rejected(self):
        self.assertProblem("RAV-3-x.md", fragment_text(detail="- one.\n- two."), "no headings or lists")

    def test_underscore_slant_rejected(self):
        self.assertProblem("RAV-3-x.md", fragment_text(headline="It is _fast_."), "slanted")
        self.assertProblem("RAV-3-x.md", fragment_text(detail="It is _fast_ now."), "slanted")

    def test_bold_in_headline_rejected(self):
        self.assertProblem("RAV-3-x.md", fragment_text(headline="It is **fast**."), "don't use *")


class PlainWordsTests(unittest.TestCase):
    def flagged(self, text):
        return changelog.text_problems(text)

    def test_plain_text_passes(self):
        for text in [
            "Ravel starts about 0.1 seconds faster.",
            "Open Settings → Performance and pick Ctrl+Shift+T to reopen tabs.",
            "Works on 24/7 machines and/or laptops with 120fps screens.",
            "Copy the address with Ctrl+Shift+C; sites like ravelbrowser.com load fine.",
            "A deadbeef build of 1234567 tabs, added and faced.",
        ]:
            self.assertEqual(self.flagged(text), [], text)

    def test_paths_and_files(self):
        for text, what in [
            ("Edit ~/.config/ravel/rules.toml today.", "file path"),
            ("See /etc/ravel for more.", "file path"),
            ("Changed shell/qml/Main.qml a bit.", "file path"),
            ("The config.toml file reloads.", "file name"),
            ("Fixed TabManager.cpp crash.", "file name"),
            ("Socket lives in $XDG_RUNTIME_DIR now.", "environment variable"),
            ("Open `ravel status` for details.", "backticks"),
            ("Open ravel://settings to see it.", "link"),
            ("See https://example.com for more.", "link"),
            ("This closes RAV-12 for good.", "issue key"),
            ("Reverted a2609bc after review.", "commit hash"),
            ("Pinned to 518646bc0c1478e015cda0a8218e570f20b9a789 upstream.", "commit hash"),
            ("Every commit is reviewed.", "commits"),
        ]:
            problems = self.flagged(text)
            self.assertTrue(any(what in p for p in problems), f"{text!r} -> {problems}")

    def test_underscore_slant_rejected(self):
        for text in [
            "Tabs are _much_ faster.",
            "It is _really quite_ fast.",
            "It is __bold__ now.",
            "It works (_almost_ always).",
            "Now it is _fast_.",
            "A _half_-finished page.",
            "Turn on _dark_mode_ today.",
        ]:
            problems = self.flagged(text)
            self.assertTrue(any("slanted with underscores" in p for p in problems),
                            f"{text!r} -> {problems}")

    def test_underscores_in_names_and_addresses_pass(self):
        for text in [
            "Sites that use snake_case_names or MAX_TAB_COUNT load fine.",
            "Pages on my_own_site.example.com and _dmarc.example.com open.",
            "The page example.com/_next_/_x_ opens; so does a_b_@example.com.",
            "Names like _private and _other keep their first letter.",
            "Names like private_ and other_ keep their last letter.",
            "Type _ or __ in the address bar.",
        ]:
            self.assertEqual(self.flagged(text), [], text)


class ChangelogCheckTests(unittest.TestCase):
    def test_angle_brackets_inside_inline_code(self):
        for good in ("`<?php echo 1; ?>`", "`<user@example.com>`", "`<scheme:path>`",
                     "``<? ` ?> <1`@a.b> <img> ``", "Takes < 5 ms.", r"\<img>"):
            with self.subTest(good=good):
                self.assertEqual(changelog.markup_problems(good), [])

    def test_backticks_in_angle_markup_are_literal(self):
        for bad in ("<? ` ?>", "<? > ` ?>", "<!-- > ` -->", "<!DOCTYPE `>", '<img alt="`">',
                    r"\\<? ` ?>", r"\\<1`@a.b>",
                    "<`@a.b>", "<1`@a.b>", "<_name`@example.com>", "<1@a.b>",
                    "<custom+app:foo`>", "<https://example.com/`>", "<http://example.com/`>"):
            with self.subTest(bad=bad):
                problems = changelog.markup_problems(bad)
                self.assertTrue(problems)
                self.assertFalse(any("unclosed inline code" in p for p in problems), problems)

    def test_inline_code_delimiters(self):
        for good in ("`<script>`", "`javascript:alert(1)`", r"\\`<script>`", r"\\\\`<img>`",
                     r"`<script>\`", "``one ` <img> ``", "`one `` <svg> `", r"\`literal"):
            with self.subTest(good=good):
                self.assertEqual(changelog.markup_problems(good), [])
        for bad in (r"\`<script>`", r"`foo\` <script>", "``foo`", "`foo``"):
            with self.subTest(bad=bad):
                self.assertTrue(changelog.markup_problems(bad))

    def test_unclosed_code_checks_the_entire_raw_text(self):
        for bad in ("`<img>`\nunfinished `", "unfinished `\n`<img>`", "<img>\nunfinished `"):
            with self.subTest(bad=bad):
                problems = changelog.markup_problems(bad)
                self.assertTrue(any("unclosed inline code" in p for p in problems), problems)
                self.assertTrue(any("raw HTML" in p for p in problems), problems)

    def test_good(self):
        text = changelog.CHANGELOG_INTRO + "\n" + GOOD_HEADER + "\n\n### Fixed\n\n- **It works.** Really it does.\n"
        self.assertEqual(changelog.check_changelog(text), [])

    def test_bad_header(self):
        problems = changelog.check_changelog("## 0.1.0 — Dec 15\n")
        self.assertTrue(any("header must read" in p for p in problems))

    def test_underscore_slant_in_an_entry(self):
        text = f"{GOOD_HEADER}\n\n### New\n\n- **It works.** It is _really_ fast.\n"
        self.assertTrue(any("slanted" in p for p in changelog.check_changelog(text)))

    def test_duplicate_and_order(self):
        older = "## 0.1.0-nightly.20261214 · December 14, 2026 · Ladybird engine of December 12, 2026"
        problems = changelog.check_changelog("\n".join([older, GOOD_HEADER, GOOD_HEADER]))
        self.assertTrue(any("newer than the build above" in p for p in problems))
        self.assertTrue(any("appears twice" in p for p in problems))

    def test_bad_group_and_entry(self):
        text = GOOD_HEADER + "\n\n### Features\n\n- plain bullet without bold\n- **Has a path.** See /etc/x now.\n"
        problems = changelog.check_changelog(text)
        self.assertTrue(any("New, Fixed, Smaller or Engine" in p for p in problems))
        self.assertTrue(any("'- **Headline.** Detail.'" in p for p in problems))
        self.assertTrue(any("file path" in p for p in problems))

    def test_bad_date(self):
        text = "## 1.0.0 · February 30, 2026 · Ladybird engine of February 1, 2026\n"
        self.assertTrue(any("not a real date" in p for p in changelog.check_changelog(text)))


class CheckCommandTests(RepoCase):
    def test_angle_markup_cannot_hide_html_in_changelog(self):
        original = self.changelog.read_text()
        for bad in ("<?php echo 1; ?>", "<? ` ?> <script>alert(1)</script> `",
                    "<? ` ?> <img src=x onerror=alert(1)> `", "<`@a.b> <script>alert(1)</script> `",
                    "<1`@a.b> <img src=x onerror=alert(1)> `", "<`@a.b> <img src=x onerror=alert(1)> `",
                    "<custom:foo`> <img> `", "<https://example.com/`> <img> `"):
            with self.subTest(bad=bad):
                text = bad + "\n\n" + original
                self.assertTrue(changelog.markup_problems(bad))
                self.assertTrue(changelog.check_changelog(text))
                self.changelog.write_text(text)
                code, _, err = self.run_main("--check")
                self.assertEqual(code, 1, err)

    def test_unclosed_code_in_changelog_intro(self):
        original = self.changelog.read_text()
        for bad in ("`", "`foo\nbar`", "`foo\nbar` <script>alert(1)</script> `",
                    "`foo\nbar` <img src=x onerror=alert(1)> `", "```\nfoo\n```",
                    "~~~\n`foo\n~~~", "    `foo\nbar` <svg> `",
                    r"\\`foo` <script>alert(1)</script> `",
                    r"\\\\`foo` <script>alert(1)</script> `"):
            with self.subTest(bad=bad):
                text = bad + "\n\n" + original
                problems = changelog.check_changelog(text)
                self.assertTrue(any("unclosed inline code" in p for p in problems), problems)
                if "<" in bad:
                    self.assertTrue(any("raw HTML" in p for p in problems), problems)
                self.changelog.write_text(text)
                code, _, err = self.run_main("--check")
                self.assertEqual(code, 1, err)
                self.assertIn("unclosed inline code", err)

    def test_ok_with_no_fragments(self):
        code, out, _ = self.run_main("--check")
        self.assertEqual(code, 0)
        self.assertIn("0 unreleased fragments", out)

    def test_reports_every_bad_fragment(self):
        self.add("RAV-1-good.md", fragment_text())
        self.add("RAV-2-bad.md", fragment_text(kind="nope"))
        self.add("RAV-3-bad.md", fragment_text(detail="Fixed in a2609bc."))
        (self.unreleased / "README.md").write_text("# Not a fragment\n")
        code, _, err = self.run_main("--check")
        self.assertEqual(code, 1)
        self.assertIn("RAV-2-bad.md", err)
        self.assertIn("RAV-3-bad.md", err)
        self.assertNotIn("RAV-1-good.md", err)
        self.assertNotIn("README.md", err)

    def test_missing_changelog(self):
        self.changelog.unlink()
        code, _, err = self.run_main("--check")
        self.assertEqual(code, 1)
        self.assertIn("CHANGELOG.md is missing", err)


class ReleaseTests(RepoCase):
    def test_release_merges_sorts_and_deletes(self):
        self.add("RAV-56-crash-card.md", fragment_text("new", "A crashed page shows a card.", "Click Reload."))
        self.add("RAV-9-second-launch.md", fragment_text("fixed", "One window per profile.", "No second copy."))
        self.add("RAV-48-honest.md", fragment_text("smaller", "Memory numbers are honest.", "Shared parts count once."))
        self.add("RAV-12-sleep.md", fragment_text())
        code, out, err = self.run_main("--release", "0.1.0-nightly.2", "--date", "2026-12-16")
        self.assertEqual(code, 0, err)
        self.assertIn("4 fragments", out)
        text = self.changelog.read_text()
        self.assertTrue(text.startswith(changelog.CHANGELOG_INTRO))
        header = ("## 0.1.0-nightly.2 · December 16, 2026 · "
                  "Ladybird engine of December 12, 2026")
        self.assertIn(header, text)
        self.assertLess(text.index(header), text.index(GOOD_HEADER))
        section = text[text.index(header):text.index(GOOD_HEADER)]
        self.assertEqual(section, header + textwrap.dedent("""

            ### New

            - **Tabs sleep in levels now.** Idle tabs doze, then freeze, then unload.
            - **A crashed page shows a card.** Click Reload.

            ### Fixed

            - **One window per profile.** No second copy.

            ### Smaller

            - **Memory numbers are honest.** Shared parts count once.

            """))
        self.assertEqual([p.name for p in self.unreleased.iterdir()], [".gitkeep"])
        self.assertEqual(changelog.check_changelog(text), [])

    def test_nightly_version_and_engine_override(self):
        self.add("RAV-1-x.md", fragment_text())
        code, out, err = self.run_main("--release", "nightly", "--date", "2026-12-17",
                                       "--engine-date", "2026-12-16", "--dry-run")
        self.assertEqual(code, 0, err)
        self.assertTrue(out.startswith("## 0.1.0-nightly.2 · December 17, 2026 · "
                                       "Ladybird engine of December 16, 2026\n"))
        self.assertTrue((self.unreleased / "RAV-1-x.md").exists(), "dry run must not delete")
        self.assertNotIn("## 0.1.0-nightly.2 · ", self.changelog.read_text())
        self.assertEqual(json.loads(self.counter.read_text())["number"], 1)

    def test_refuses_without_fragments(self):
        code, _, err = self.run_main("--release", "0.2.0")
        self.assertEqual(code, 1)
        self.assertIn("nothing to release", err)

    def test_refuses_bad_fragments_and_keeps_them(self):
        self.add("RAV-1-good.md", fragment_text())
        self.add("RAV-2-bad.md", fragment_text(kind="nope"))
        before = self.changelog.read_text()
        code, _, err = self.run_main("--release", "0.2.0")
        self.assertEqual(code, 1)
        self.assertIn("RAV-2-bad.md", err)
        self.assertEqual(self.changelog.read_text(), before)
        self.assertTrue((self.unreleased / "RAV-1-good.md").exists())

    def test_refuses_existing_version(self):
        self.add("RAV-1-x.md", fragment_text())
        code, _, err = self.run_main("--release", "0.1.0-nightly.20261215")
        self.assertEqual(code, 1)
        self.assertIn("already has", err)

    def test_refuses_bad_version(self):
        self.add("RAV-1-x.md", fragment_text())
        code, _, err = self.run_main("--release", "next week")
        self.assertEqual(code, 2)
        self.assertIn("not a version number", err)

    def test_creates_changelog_when_missing(self):
        self.changelog.unlink()
        self.counter.write_text(json.dumps({"number": 0, "date": ""}, indent=2) + "\n")
        self.add("RAV-1-x.md", fragment_text())
        code, _, err = self.run_main("--release", "0.1.0", "--date", "2026-12-16")
        self.assertEqual(code, 0, err)
        text = self.changelog.read_text()
        self.assertTrue(text.startswith(changelog.CHANGELOG_INTRO))
        self.assertEqual(changelog.check_changelog(text), [])
        self.assertEqual(json.loads(self.counter.read_text()), {"number": 0, "date": ""})

    def test_engine_date_falls_back_to_version(self):
        (self.root / "pins" / "ladybird.json").write_text(json.dumps({"version": "0-unstable-2026-12-20"}))
        self.assertEqual(changelog.engine_date_from_pin(self.root / "pins" / "ladybird.json"),
                         dt.date(2026, 12, 20))

    def test_workspace_version(self):
        self.assertEqual(changelog.workspace_version(self.root / "Cargo.toml"), "0.1.0")


def engine_text(*bullets):
    return "---\nkind: engine\n---\n" + "".join(f"- {b}\n" for b in bullets)


class EngineFragmentTests(RepoCase):
    def test_good_engine_fragment(self):
        path = self.add("ladybird-2026-12-20.md", engine_text(
            "Pages with large tables scroll more smoothly.",
            "More sites that use web fonts show the right letters."))
        frag = changelog.parse_fragment(path)
        self.assertEqual(frag.kind, "engine")
        self.assertEqual(frag.engine_date, dt.date(2026, 12, 20))
        self.assertEqual(len(frag.bullets), 2)
        self.assertEqual(frag.render(), "- Pages with large tables scroll more smoothly.\n"
                                        "- More sites that use web fonts show the right letters.")

    def test_wrapped_bullet_joins(self):
        path = self.add("ladybird-2026-12-20.md",
                        "---\nkind: engine\n---\n- Videos start\n  sooner on busy pages.\n")
        self.assertEqual(changelog.parse_fragment(path).bullets, ("Videos start sooner on busy pages.",))

    def assertProblem(self, name, text, needle):
        with self.assertRaises(changelog.FragmentError) as ctx:
            changelog.parse_fragment(self.add(name, text))
        self.assertIn(needle, str(ctx.exception))

    def test_ladybird_file_needs_engine_kind(self):
        self.assertProblem("ladybird-2026-12-20.md", fragment_text(), "must have kind: engine")

    def test_engine_kind_needs_ladybird_file(self):
        self.assertProblem("RAV-59-nightly.md", engine_text("Faster pages."),
                           "belongs in a ladybird-<YYYY-MM-DD>.md")

    def test_bad_date_in_name(self):
        self.assertProblem("ladybird-2026-02-30.md", engine_text("Faster pages."), "not a real date")
        self.assertProblem("ladybird-20261220.md", engine_text("Faster pages."), "ladybird-<YYYY-MM-DD>.md")

    def test_needs_bullets(self):
        self.assertProblem("ladybird-2026-12-20.md", "---\nkind: engine\n---\n", "at least one")

    def test_only_bullets(self):
        self.assertProblem("ladybird-2026-12-20.md",
                           "---\nkind: engine\n---\nSome intro.\n- Faster pages.\n", "only '- ' highlights")

    def test_underscore_slant_rejected(self):
        self.assertProblem("ladybird-2026-12-20.md", engine_text("Pages are _faster_."), "slanted")

    def test_bullet_rules(self):
        self.assertProblem("ladybird-2026-12-20.md", engine_text("No full stop"), "full stop")
        self.assertProblem("ladybird-2026-12-20.md", engine_text("word " * 50 + "end."), "keep it to 200")
        self.assertProblem("ladybird-2026-12-20.md", engine_text("Fixed LibWeb/CSS/Parser.cpp."), "file path")
        self.assertProblem("ladybird-2026-12-20.md", engine_text("One. Two. Three."), "one or two sentences")
        self.assertProblem("ladybird-2026-12-20.md", engine_text(*["Faster pages."] * 7), "keep it to 6")


class EngineChangelogCheckTests(unittest.TestCase):
    HEADER = "## 0.1.0-nightly.20261220 · December 20, 2026 · Ladybird engine of December 20, 2026"

    def build(self, *lines):
        return "\n".join([self.HEADER, "", *lines]) + "\n"

    def test_good_engine_group(self):
        text = self.build("### New", "", "- **It works.** Really.", "",
                          "### Engine: Ladybird of December 20, 2026", "", changelog.ENGINE_CREDIT,
                          "", "- Faster pages.")
        self.assertEqual(changelog.check_changelog(text), [])

    def test_engine_group_must_come_last(self):
        for title in ("New", "Fixed", "Smaller"):
            text = self.build("### Engine: Ladybird of December 20, 2026", "", changelog.ENGINE_CREDIT, "",
                              "- Faster pages.", "", f"### {title}", "", "- **It works.** Really.")
            problems = changelog.check_changelog(text)
            self.assertTrue(any("New, Fixed, Smaller, Engine" in p for p in problems), title)

    def test_engine_date_must_match_header(self):
        text = self.build("### Engine: Ladybird of December 19, 2026", "", changelog.ENGINE_CREDIT,
                          "", "- Faster pages.")
        self.assertTrue(any("must match" in p for p in changelog.check_changelog(text)))

    def test_engine_group_needs_credit_and_bullets(self):
        problems = changelog.check_changelog(self.build("### Engine: Ladybird of December 20, 2026", ""))
        self.assertTrue(any("credit the Ladybird team" in p for p in problems))
        self.assertTrue(any("no highlights" in p for p in problems))

    def test_engine_bullets_are_plain(self):
        text = self.build("### Engine: Ladybird of December 20, 2026", "", changelog.ENGINE_CREDIT,
                          "", "- Reverted a2609bc today.")
        self.assertTrue(any("commit hash" in p for p in changelog.check_changelog(text)))

    def test_group_twice(self):
        text = self.build("### New", "", "- **A.** B.", "", "### New", "", "- **C.** D.")
        self.assertTrue(any("appears twice" in p for p in changelog.check_changelog(text)))


class EngineReleaseTests(RepoCase):
    def test_engine_group_renders_last_newest_first(self):
        (self.root / "pins" / "ladybird.json").write_text(json.dumps({"commit_date": "2026-12-20T01:00:00Z"}))
        self.add("ladybird-2026-12-18.md", engine_text("Older highlight."))
        self.add("ladybird-2026-12-20.md", engine_text("Newer highlight.", "Another one."))
        self.add("RAV-5-x.md", fragment_text("fixed", "It works.", "Really."))
        self.add("RAV-6-x.md", fragment_text("new", "It is here.", "Really."))
        self.add("RAV-7-x.md", fragment_text("smaller", "It fits.", "Really."))
        code, out, err = self.run_main("--release", "0.1.0-nightly.2", "--date", "2026-12-20")
        self.assertEqual(code, 0, err)
        text = self.changelog.read_text()
        header = "## 0.1.0-nightly.2 · December 20, 2026 · Ladybird engine of December 20, 2026"
        section = text[text.index(header):text.index(GOOD_HEADER)]
        self.assertEqual(section, header + "\n\n### New\n\n- **It is here.** Really.\n\n"
                         "### Fixed\n\n- **It works.** Really.\n\n### Smaller\n\n- **It fits.** Really.\n\n"
                         "### Engine: Ladybird of December 20, 2026\n\n"
                         + changelog.ENGINE_CREDIT + "\n\n- Newer highlight.\n- Another one.\n"
                         "- Older highlight.\n\n")
        self.assertEqual(changelog.check_changelog(text), [])
        self.assertEqual([p.name for p in self.unreleased.iterdir()], [".gitkeep"])

    def test_engine_only_release(self):
        self.add("ladybird-2026-12-12.md", engine_text("Faster pages."))
        code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-16")
        self.assertEqual(code, 0, err)
        self.assertIn("### Engine: Ladybird of December 12, 2026", self.changelog.read_text())

    def test_engine_notes_must_match_the_pin(self):
        self.add("ladybird-2026-12-20.md", engine_text("Faster pages."))
        before = self.changelog.read_text()
        code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-20")
        self.assertEqual(code, 1)
        self.assertIn("uses the Ladybird engine of 2026-12-12", err)
        self.assertEqual(self.changelog.read_text(), before)
        self.assertTrue((self.unreleased / "ladybird-2026-12-20.md").exists())
        code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-20",
                                     "--engine-date", "2026-12-20")
        self.assertEqual(code, 0, err)


class SafeReleaseTests(RepoCase):
    def test_older_date_refused_before_anything_is_written(self):
        self.add("RAV-1-x.md", fragment_text())
        before = self.changelog.read_text()
        code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-10")
        self.assertEqual(code, 1)
        self.assertIn("older than the newest build", err)
        self.assertEqual(self.changelog.read_text(), before)
        self.assertTrue((self.unreleased / "RAV-1-x.md").exists())

    def test_broken_changelog_blocks_release(self):
        self.changelog.write_text(self.changelog.read_text() + "\n### Features\n")
        before = self.changelog.read_text()
        self.add("RAV-1-x.md", fragment_text())
        code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-16")
        self.assertEqual(code, 1)
        self.assertIn("nothing was written", err)
        self.assertEqual(self.changelog.read_text(), before)
        self.assertTrue((self.unreleased / "RAV-1-x.md").exists())

    def test_same_day_nightly_gets_next_sequential_number(self):
        self.add("RAV-1-x.md", fragment_text())
        code, out, err = self.run_main("--release", "nightly", "--date", "2026-12-15")
        self.assertEqual(code, 0, err)
        self.assertIn("0.1.0-nightly.2", out)
        text = self.changelog.read_text()
        self.assertLess(text.index("## 0.1.0-nightly.2 "), text.index(GOOD_HEADER))
        self.assertEqual(changelog.check_changelog(text), [])
        self.assertEqual(json.loads(self.counter.read_text()), {"number": 2, "date": "2026-12-15"})

        self.add("RAV-2-y.md", fragment_text("fixed", "Another fix.", "Works now."))
        code, out, err = self.run_main("--release", "nightly", "--date", "2026-12-15")
        self.assertEqual(code, 0, err)
        self.assertIn("0.1.0-nightly.3", out)
        text = self.changelog.read_text()
        self.assertLess(text.index("## 0.1.0-nightly.3 "), text.index("## 0.1.0-nightly.2 "))
        self.assertEqual(json.loads(self.counter.read_text()), {"number": 3, "date": "2026-12-15"})

    def test_same_version_error_says_what_to_do(self):
        self.add("RAV-1-x.md", fragment_text())
        code, _, err = self.run_main("--release", "0.1.0-nightly.20261215", "--date", "2026-12-15")
        self.assertEqual(code, 1)
        self.assertIn("--release nightly", err)

    def test_write_failure_keeps_everything(self):
        self.add("RAV-1-x.md", fragment_text())
        before = self.changelog.read_text()
        with mock.patch.object(changelog.os, "replace", side_effect=OSError("disk full")):
            code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-16")
        self.assertEqual(code, 1)
        self.assertIn("disk full", err)
        self.assertEqual(self.changelog.read_text(), before)
        self.assertTrue((self.unreleased / "RAV-1-x.md").exists())
        self.assertEqual(sorted(p.name for p in self.root.iterdir() if p.name.startswith(".CHANGELOG")), [])

    def test_stray_files_fail_check(self):
        self.add("RAV-81-y.txt", fragment_text())
        code, _, err = self.run_main("--check")
        self.assertEqual(code, 1)
        self.assertIn("RAV-81-y.txt: fragments must be .md files", err)

    def test_check_rejects_release_options(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as ctx:
            changelog.main(["--check", "--dry-run", "--root", str(self.root)])
        self.assertEqual(ctx.exception.code, 2)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as ctx:
            changelog.main(["--check-release", "--date", "2026-12-16", "--root", str(self.root)])
        self.assertEqual(ctx.exception.code, 2)


class NightlyCounterTests(RepoCase):
    def write_legacy_five(self):
        sections = []
        for day in (16, 15, 14, 13, 12):
            sections.append(
                f"## 0.1.0-nightly.202612{day} · December {day}, 2026 · Ladybird engine of December 12, 2026\n\n"
                "### New\n\n- **Something arrived.** Plain details here.\n"
            )
        self.changelog.write_text(changelog.CHANGELOG_INTRO + "\n" + "\n".join(sections))
        self.counter.write_text(json.dumps({"number": 5, "date": "2026-12-16"}, indent=2) + "\n")

    def test_migrates_from_five_legacy_builds_to_nightly_6(self):
        self.write_legacy_five()
        code, out, err = self.run_main("--check")
        self.assertEqual(code, 0, err)
        self.add("RAV-82-num.md", fragment_text("new", "Nightly numbers are here.", "Each update bumps the number."))
        code, out, err = self.run_main("--release", "nightly", "--date", "2026-12-18")
        self.assertEqual(code, 0, err)
        self.assertIn("0.1.0-nightly.6", out)
        self.assertEqual(json.loads(self.counter.read_text()), {"number": 6, "date": "2026-12-18"})
        self.assertIn("## 0.1.0-nightly.6 · December 18, 2026 · ", self.changelog.read_text())
        code, _, err = self.run_main("--check")
        self.assertEqual(code, 0, err)

    def test_explicit_sequential_and_stable_releases(self):
        self.write_legacy_five()
        self.add("RAV-1-a.md", fragment_text())
        code, _, err = self.run_main("--release", "0.1.0-nightly.7", "--date", "2026-12-18")
        self.assertEqual(code, 0, err)
        self.assertEqual(json.loads(self.counter.read_text()), {"number": 7, "date": "2026-12-18"})

        self.add("RAV-2-b.md", fragment_text("fixed", "Fix.", "Better now."))
        code, _, err = self.run_main("--release", "0.1.0-nightly.7", "--date", "2026-12-18")
        self.assertEqual(code, 1)
        code, _, err = self.run_main("--release", "0.1.0-nightly.6", "--date", "2026-12-18")
        self.assertEqual(code, 1)
        self.assertIn("greater than", err)

        code, _, err = self.run_main("--release", "0.2.0", "--date", "2026-12-19")
        self.assertEqual(code, 0, err)
        self.assertEqual(json.loads(self.counter.read_text()), {"number": 7, "date": "2026-12-18"})
        code, _, err = self.run_main("--check")
        self.assertEqual(code, 0, err)

    def test_counter_validation_failures(self):
        self.write_legacy_five()
        self.counter.unlink()
        code, _, err = self.run_main("--check")
        self.assertEqual(code, 1)
        self.assertIn("nightly.json", err)

        for bad, needle in [
            ("{not json", "invalid JSON"),
            (json.dumps({"number": 5, "date": "2026-12-16", "extra": 1}), "unknown key"),
            (json.dumps({"number": -1, "date": "2026-12-16"}), "non-negative integer"),
            (json.dumps({"number": True, "date": "2026-12-16"}), "non-negative integer"),
            (json.dumps({"number": 4, "date": "2026-12-16"}), "expected 5"),
            (json.dumps({"number": 5, "date": "2026-12-15"}), "expected '2026-12-16'"),
        ]:
            self.counter.write_text(bad)
            code, _, err = self.run_main("--check")
            self.assertEqual(code, 1, bad)
            self.assertIn(needle, err, bad)

    def test_sequential_order_and_legacy_above_sequential_fail(self):
        bad_order = changelog.CHANGELOG_INTRO + "\n" + (
            "## 0.1.0-nightly.6 · December 18, 2026 · Ladybird engine of December 12, 2026\n\n"
            "## 0.1.0-nightly.7 · December 17, 2026 · Ladybird engine of December 12, 2026\n"
        )
        self.assertTrue(any("strictly decrease" in p for p in changelog.check_changelog(bad_order)))

        legacy_above = changelog.CHANGELOG_INTRO + "\n" + (
            "## 0.1.0-nightly.20261218 · December 18, 2026 · Ladybird engine of December 12, 2026\n\n"
            "## 0.1.0-nightly.6 · December 17, 2026 · Ladybird engine of December 12, 2026\n"
        )
        self.assertTrue(any("date-based nightly" in p for p in changelog.check_changelog(legacy_above)))

    def test_counter_write_failure_rolls_back_changelog(self):
        self.write_legacy_five()
        self.add("RAV-1-x.md", fragment_text())
        before_changelog = self.changelog.read_text()
        before_counter = self.counter.read_text()
        real_replace = changelog.os.replace
        calls = 0

        def fail_second_replace(src, dst):
            nonlocal calls
            calls += 1
            if calls == 2:
                raise OSError("counter disk full")
            return real_replace(src, dst)

        with mock.patch.object(changelog.os, "replace", side_effect=fail_second_replace):
            code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-18")
        self.assertEqual(code, 1)
        self.assertIn("counter disk full", err)
        self.assertEqual(self.changelog.read_text(), before_changelog)
        self.assertEqual(self.counter.read_text(), before_counter)
        self.assertTrue((self.unreleased / "RAV-1-x.md").exists())

    def test_check_release_git_states_mocked(self):
        self.write_legacy_five()
        state = {"status": ""}

        def fake_git(_root, *args):
            if args == ("rev-parse", "--is-inside-work-tree"):
                return "true"
            if args == ("status", "--porcelain"):
                return state["status"]
            raise AssertionError(f"unexpected git args: {args}")

        with mock.patch.object(changelog, "_git_output", side_effect=fake_git):
            # Legacy top header fails --check-release.
            code, _, err = self.run_main("--check-release")
            self.assertEqual(code, 1)
            self.assertIn("0.1.0-nightly.5", err)

            # Release nightly 6 at a clean tree -> passes --check-release (no ancestry check).
            self.add("RAV-82-num.md", fragment_text())
            code, _, err = self.run_main("--release", "nightly", "--date", "2026-12-18")
            self.assertEqual(code, 0, err)
            code, out, err = self.run_main("--check-release")
            self.assertEqual(code, 0, err)
            self.assertIn("0.1.0-nightly.6", out)

            # Dirty working tree fails --check-release.
            state["status"] = " M README.md"
            code, _, err = self.run_main("--check-release")
            self.assertEqual(code, 1)
            self.assertIn("uncommitted changes", err)
            state["status"] = ""

            # Unreleased fragment fails --check-release.
            self.add("RAV-83-next.md", fragment_text())
            code, _, err = self.run_main("--check-release")
            self.assertEqual(code, 1)
            self.assertIn("unreleased fragment", err)

    def _run_cut_script(self, *args, check=True):
        script = Path(__file__).resolve().parent / "cut-nightly.sh"
        return subprocess.run(
            ["bash", str(script), "--repo", str(self.root), *args],
            check=check,
            capture_output=True,
            text=True,
        )

    def _init_git_repo(self):
        def git(*args):
            return subprocess.run(
                ["git", "-C", str(self.root), *args],
                check=True,
                capture_output=True,
                text=True,
            )

        git("init", "-b", "main")
        git("config", "user.email", "test@example.com")
        git("config", "user.name", "Test")
        git("add", ".")
        git("commit", "-m", "initial")
        return git

    @unittest.skipUnless(shutil.which("git"), "git binary not installed")
    def test_check_release_in_git_repo(self):
        self.write_legacy_five()
        self.add("RAV-82-num.md", fragment_text())
        git = self._init_git_repo()

        # Legacy top header + pending fragment fail --check-release.
        code, _, err = self.run_main("--check-release")
        self.assertEqual(code, 1)
        self.assertIn("0.1.0-nightly.5", err)

        # --dry-run previews without modifying files or committing.
        head_before = git("rev-parse", "HEAD").stdout.strip()
        res = self._run_cut_script("--date", "2026-12-18", "--dry-run")
        self.assertIn("## 0.1.0-nightly.6 · ", res.stdout)
        self.assertEqual(git("rev-parse", "HEAD").stdout.strip(), head_before)
        self.assertTrue((self.unreleased / "RAV-82-num.md").exists())

        # Refuses dirty tree.
        (self.root / "dirty.txt").write_text("dirty\n")
        res = self._run_cut_script("--date", "2026-12-18", check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("uncommitted changes", res.stderr)
        (self.root / "dirty.txt").unlink()

        # Refuses non-main branch without --allow-branch.
        git("checkout", "-b", "side")
        res = self._run_cut_script("--date", "2026-12-18", check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("must be on branch 'main'", res.stderr)
        git("checkout", "main")

        # 1. Cut commit on main -> "Release 0.1.0-nightly.6", passes --check-release.
        res = self._run_cut_script("--date", "2026-12-18")
        self.assertIn("Release 0.1.0-nightly.6", res.stdout)
        self.assertEqual(git("log", "-1", "--format=%s").stdout.strip(), "Release 0.1.0-nightly.6")
        self.assertEqual(json.loads(self.counter.read_text()), {"number": 6, "date": "2026-12-18"})
        code, out, err = self.run_main("--check-release")
        self.assertEqual(code, 0, err)
        self.assertIn("0.1.0-nightly.6", out)

        # 2. --no-ff merge of a cut commit -> still passes --check-release with 0.1.0-nightly.7.
        git("checkout", "-b", "cut-7")
        self.add("RAV-83-cut7.md", fragment_text("fixed", "Cut seven fix.", "Better now."))
        git("add", ".")
        git("commit", "-m", "add cut 7 fragment")
        self._run_cut_script("--date", "2026-12-19", "--allow-branch")
        self.assertEqual(git("log", "-1", "--format=%s").stdout.strip(), "Release 0.1.0-nightly.7")
        git("checkout", "main")
        git("merge", "--no-ff", "cut-7", "-m", "Merge cut 7")
        code, out, err = self.run_main("--check-release")
        self.assertEqual(code, 0, err)
        self.assertIn("0.1.0-nightly.7", out)

        # 3. Later commit with no fragment -> still passes --check-release with 0.1.0-nightly.7.
        (self.root / "README.md").write_text("docs only\n")
        git("add", "README.md")
        git("commit", "-m", "docs only after cut")
        code, out, err = self.run_main("--check-release")
        self.assertEqual(code, 0, err)
        self.assertIn("0.1.0-nightly.7", out)

        # 4. Dirty tree -> fails --check-release.
        (self.root / "notes.txt").write_text("dirty\n")
        code, _, err = self.run_main("--check-release")
        self.assertEqual(code, 1)
        self.assertIn("uncommitted changes", err)
        (self.root / "notes.txt").unlink()

        # 5. Later commit with a fragment -> fails --check-release.
        self.add("RAV-84-next.md", fragment_text())
        git("add", ".")
        git("commit", "-m", "add fragment after cut")
        code, _, err = self.run_main("--check-release")
        self.assertEqual(code, 1)
        self.assertIn("unreleased fragment", err)

    @unittest.skipUnless(shutil.which("git") and shutil.which("cmake"), "git or cmake not installed")
    def test_cmake_build_stamp_parity(self):
        self.write_legacy_five()
        (self.root / "shell").mkdir()
        self.add("RAV-82-num.md", fragment_text())
        git = self._init_git_repo()
        stamp_script = Path(__file__).resolve().parent.parent / "shell" / "cmake" / "GenerateBuildStamp.cmake"
        out_dir = tempfile.TemporaryDirectory()
        self.addCleanup(out_dir.cleanup)
        stamp_out = Path(out_dir.name) / "RavelBuildStamp.h"

        def read_stamp_version():
            subprocess.run(
                [
                    "cmake",
                    f"-DOUTPUT={stamp_out}",
                    f"-DSOURCE_DIR={self.root / 'shell'}",
                    "-DBASE_VERSION=0.1.0",
                    "-P",
                    str(stamp_script),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            for line in stamp_out.read_text().splitlines():
                if line.startswith('#define RAVEL_BUILD_VERSION "'):
                    return line.split('"')[1]
            self.fail("RAVEL_BUILD_VERSION missing from generated header")

        # 1. Cut commit -> clean 0.1.0-nightly.6 (even without CHANNEL=Nightly).
        self._run_cut_script("--date", "2026-12-18")
        self.assertEqual(read_stamp_version(), "0.1.0-nightly.6")

        # 2. --no-ff merge of a cut -> clean 0.1.0-nightly.7.
        git("checkout", "-b", "cut-7")
        self.add("RAV-83-cut7.md", fragment_text("fixed", "Cut seven fix.", "Better now."))
        git("add", ".")
        git("commit", "-m", "add cut 7 fragment")
        self._run_cut_script("--date", "2026-12-19", "--allow-branch")
        git("checkout", "main")
        git("merge", "--no-ff", "cut-7", "-m", "Merge cut 7")
        self.assertEqual(read_stamp_version(), "0.1.0-nightly.7")

        # 3. Later commit with no fragment -> clean 0.1.0-nightly.7.
        (self.root / "README.md").write_text("docs only\n")
        git("add", "README.md")
        git("commit", "-m", "docs only after cut")
        self.assertEqual(read_stamp_version(), "0.1.0-nightly.7")

        # 4. Dirty tree -> 0.1.0-nightly.7+dev.
        (self.root / "dirty.txt").write_text("dirty\n")
        self.assertEqual(read_stamp_version(), "0.1.0-nightly.7+dev")
        (self.root / "dirty.txt").unlink()

        # 5. Later commit with a fragment -> 0.1.0-nightly.7+dev.
        self.add("RAV-84-next.md", fragment_text())
        git("add", ".")
        git("commit", "-m", "add fragment after cut")
        self.assertEqual(read_stamp_version(), "0.1.0-nightly.7+dev")


class RealRepoTests(unittest.TestCase):
    """The checked-in CHANGELOG.md and fragments pass --check."""

    def test_repo_passes_check(self):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = changelog.main(["--check"])
        self.assertEqual(code, 0, err.getvalue())


if __name__ == "__main__":
    unittest.main()
