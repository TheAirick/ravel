#!/usr/bin/env python3
"""Offline unit tests for scripts/lib/ladybird_nightly.py (RAV-59): verdicts and exit codes,
patch keep/drop/stop decisions, patch headers, results-table comparison, area grouping and the
run assembly. No network, no Nix, no cloud.

    python3 tests/ladybird-nightly/test_ladybird_nightly.py
"""

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "lib"))

import ladybird_nightly as ln  # noqa: E402

TABLE_BASE = """| Step | Result | Time | Detail |
| --- | --- | --- | --- |
| nix build .#ravel .#ravel-tests    | PASS  |   600s | ravel |
| engine has no AVX-512 (zmm)        | PASS  |    40s | ok |
| ravel-shell --smoke-test           | PASS  |    20s | ok |
| ravel-shell --verify-lifecycle     | FAIL  |    90s | 4b |
| ravel-shell --verify-reader        | PASS  |    30s | ok |
| cargo test --workspace             | PASS  |   100s | 300 passed, 0 failed |
"""


def table(**overrides):
    rows = []
    for line in TABLE_BASE.splitlines():
        for name, (status, secs) in overrides.items():
            if line.startswith("| " + name + " "):
                line = "| %s | %s | %ds | x |" % (name, status, secs)
        rows.append(line)
    return "\n".join(rows) + "\n"


class Verdicts(unittest.TestCase):
    def v(self, **facts):
        return ln.verdict(facts)[0]

    def test_exit_codes(self):
        self.assertEqual(ln.EXIT_CODES, {"pass": 0, "up-to-date": 0, "build-broke": 10,
                                         "tests-regressed": 11, "infra-error": 12})

    def test_pass(self):
        self.assertEqual(self.v(build_rc=0, test_rc=0, regressions=[]), "pass")

    def test_failing_tests_that_failed_before_still_pass(self):
        # cloud-test exits 1 because --verify-lifecycle fails, but it failed on the current pin too.
        self.assertEqual(self.v(build_rc=0, test_rc=1, regressions=[]), "pass")

    def test_up_to_date(self):
        self.assertEqual(self.v(up_to_date=True), "up-to-date")

    def test_infra_wins_over_everything_else(self):
        self.assertEqual(self.v(infra="no network", build_rc=1, regressions=["x"]), "infra-error")

    def test_build_rc_69_is_infra(self):
        self.assertEqual(self.v(build_rc=69), "infra-error")

    def test_other_build_failure_is_build_broke(self):
        self.assertEqual(self.v(build_rc=1, build_step="the cloud build of .#ravel"), "build-broke")

    def test_patch_stop_is_build_broke(self):
        self.assertEqual(self.v(patch_stop="0001-x no longer applies", build_rc=0, test_rc=0), "build-broke")

    def test_lost_vm_during_tests_is_infra(self):
        self.assertEqual(self.v(build_rc=0, test_rc=71), "infra-error")

    def test_cloud_test_build_failure_is_build_broke(self):
        self.assertEqual(self.v(build_rc=0, test_rc=1, test_build_failed=True), "build-broke")

    def test_regression(self):
        self.assertEqual(self.v(build_rc=0, test_rc=1, regressions=["ravel-shell --verify-reader"]),
                         "tests-regressed")

    def test_no_baseline_failures(self):
        self.assertEqual(self.v(build_rc=0, test_rc=1, new_failures_no_baseline=["x"]), "tests-regressed")

    def test_smoke_regression(self):
        self.assertEqual(self.v(build_rc=0, test_rc=0, smoke_regressions=["site-read-example"]),
                         "tests-regressed")

    def test_kept_patch_test_failing(self):
        self.assertEqual(self.v(build_rc=0, test_rc=0, patch_tests_failed=["0001-x.patch"]), "tests-regressed")

    def test_no_build_is_infra(self):
        self.assertEqual(self.v(), "infra-error")

    def test_tests_not_run_is_never_pass(self):
        self.assertEqual(self.v(build_rc=0), "infra-error")

    def test_tests_skipped_on_purpose(self):
        self.assertEqual(self.v(build_rc=0, tests_skipped=True), "pass")


class PatchDecisions(unittest.TestCase):
    def test_applies_is_kept(self):
        self.assertEqual(ln.decide("applies", None)[0], "keep")
        self.assertEqual(ln.decide("applies", True)[0], "keep")

    def test_upstream_and_test_passes_drops(self):
        d, why = ln.decide("upstream", True)
        self.assertEqual(d, "drop")
        self.assertIn("upstream already contains it", why)

    def test_conflict_and_test_passes_drops(self):
        self.assertEqual(ln.decide("conflict", True)[0], "drop")

    def test_conflict_and_test_fails_stops(self):
        d, why = ln.decide("conflict", False)
        self.assertEqual(d, "stop")
        self.assertIn("still fails", why)

    def test_upstream_and_test_fails_stops(self):
        self.assertEqual(ln.decide("upstream", False)[0], "stop")

    def test_not_tested_yet_is_pending(self):
        self.assertEqual(ln.decide("conflict", None)[0], "pending")

    def test_unknown_state(self):
        with self.assertRaises(ValueError):
            ln.decide("weird", True)


class Headers(unittest.TestCase):
    PATCH = """Why: Pages nested 10,000 deep crash the renderer.
Upstream: https://github.com/LadybirdBrowser/ladybird/issues/1
Test: tests/ladybird-regressions/deep-nesting/run-plain-ladybird.sh --engine "$LADYBIRD_OUT" --cases div-10000
Drop-when: upstream limits layout depth.
Test: a repeated key: the first one wins

diff --git a/x b/x
--- a/x
+++ b/x
@@ -1 +1 @@
-a
+b
Why: not a header
"""

    def test_fields(self):
        f = ln.parse_header(self.PATCH)
        self.assertTrue(f["why"].startswith("Pages nested"))
        self.assertIn("issues/1", f["upstream"])
        self.assertTrue(f["test"].startswith("tests/ladybird-regressions/deep-nesting/run-plain-ladybird.sh"))
        self.assertEqual(f["drop_when"], "upstream limits layout depth.")
        self.assertEqual(ln.header_problems(f), [])

    def test_missing(self):
        self.assertEqual(ln.header_problems(ln.parse_header("diff --git a/x b/x\n")),
                         ["missing Why:", "missing Test:", "missing Drop-when:"])


class Tables(unittest.TestCase):
    def test_parse(self):
        rows = ln.parse_table(TABLE_BASE)
        self.assertEqual(len(rows), 6)
        self.assertEqual(rows["ravel-shell --verify-lifecycle"]["status"], "FAIL")
        self.assertEqual(rows["cargo test --workspace"]["secs"], 100)

    def test_compare(self):
        base = ln.parse_table(TABLE_BASE)
        new = ln.parse_table(table(**{"ravel-shell --verify-reader": ("FAIL", 30),
                                      "ravel-shell --verify-lifecycle": ("PASS", 90),
                                      "ravel-shell --smoke-test": ("PASS", 40),
                                      "engine has no AVX-512 (zmm)": ("PASS", 20)}))
        c = ln.compare(base, new)
        self.assertEqual(c["regressions"], ["ravel-shell --verify-reader"])
        self.assertEqual(c["fixed"], ["ravel-shell --verify-lifecycle"])
        self.assertEqual([s["step"] for s in c["slower"]], ["ravel-shell --smoke-test"])
        self.assertEqual([s["step"] for s in c["faster"]], ["engine has no AVX-512 (zmm)"])

    def test_compile_steps_are_never_faster_or_slower(self):
        # Their time says how much was already built, not how fast the engine is.
        base = ln.parse_table(TABLE_BASE)
        new = ln.parse_table(table(**{"cargo test --workspace": ("PASS", 400),
                                      "nix build .#ravel .#ravel-tests": ("PASS", 2)}))
        c = ln.compare(base, new)
        self.assertEqual(c["slower"], [])
        self.assertEqual(c["faster"], [])

    def test_compare_without_baseline(self):
        c = ln.compare(None, ln.parse_table(TABLE_BASE))
        self.assertEqual(c["new_failures_no_baseline"], ["ravel-shell --verify-lifecycle"])

    def test_still_failing_is_not_a_regression(self):
        base = ln.parse_table(TABLE_BASE)
        c = ln.compare(base, base)
        self.assertEqual(c["regressions"], [])
        self.assertEqual(c["still_failing"], ["ravel-shell --verify-lifecycle"])

    def test_skip_is_not_a_failure(self):
        base = ln.parse_table(TABLE_BASE)
        new = ln.parse_table(table(**{"ravel-shell --verify-reader": ("SKIP", 0)}))
        self.assertEqual(ln.compare(base, new)["regressions"], [])


class CacheFiles(unittest.TestCase):
    NOTO = """include(${CMAKE_CURRENT_LIST_DIR}/utils.cmake)

set(noto_emoji_revision "8998f5dd683424a73e2314a8c1f1e359c19e8742")
set(noto_emoji_url "https://raw.githubusercontent.com/googlefonts/noto-emoji/${noto_emoji_revision}/fonts")
set(noto_emoji_dir "${LADYBIRD_CACHE_DIR}/NotoEmoji/${noto_emoji_revision}")
set(NOTO_EMOJI_FONT "${noto_emoji_dir}/Noto-COLRv1.ttf")

download_file("${noto_emoji_url}/Noto-COLRv1.ttf" "${NOTO_EMOJI_FONT}" SHA256 "%s")
""" % ("0a" * 32)
    HSTS = """if (ENABLE_NETWORK_DOWNLOADS)
    download_file("${HSTS_PRELOAD_DATA_URL}" "${HSTS_PRELOAD_DATA_PATH}")
endif()
"""

    def test_noto(self):
        files = ln.cache_files({"noto_emoji.cmake": self.NOTO, "hsts_preload.cmake": self.HSTS})
        self.assertEqual(files, [{
            "path": "NotoEmoji/8998f5dd683424a73e2314a8c1f1e359c19e8742/Noto-COLRv1.ttf",
            "url": "https://raw.githubusercontent.com/googlefonts/noto-emoji/"
                   "8998f5dd683424a73e2314a8c1f1e359c19e8742/fonts/Noto-COLRv1.ttf",
            "sha256": "0a" * 32}])

    def test_unresolved_or_conditional_are_left_out(self):
        text = 'download_file("${SOMEWHERE}/x" "${LADYBIRD_CACHE_DIR}/x" SHA256 "%s")\n' % ("1b" * 32)
        self.assertEqual(ln.cache_files({"a.cmake": text, "b.cmake": self.HSTS}), [])


class Areas(unittest.TestCase):
    def test_area_of(self):
        cases = {
            "LibJS/JIT: Use the value numbering stack": "JS",
            "LibWeb: Limit how deep boxes of elements nest in the layout tree": "CSS/layout",
            "LibWeb/CSS: Parse color-mix()": "CSS/layout",
            "LibWeb: Implement the HTML serialization getters and getHTML() in Rust": "DOM/HTML",
            "LibMediaCodecs: Port the VA-API video decoder to Rust": "Media",
            "RequestServer: Reuse connections": "Networking",
            "LibWebView+LibWeb: Keep the menu items of extensions in the Hub": "LibWebView API",
            "LibCompositing+Compositor: Make a Skia painter for each painting": "Graphics",
            "Meta: Update vcpkg": "Build/tests",
            "Revert something without a prefix": "Other",
        }
        for subject, area in cases.items():
            self.assertEqual(ln.area_of(subject), area, subject)

    def test_group(self):
        log = "a1\t2026-12-13\tLibJS: Implement Array.fromAsync faster\nb2\t2026-12-13\tLibJS: Tidy\n"
        g = ln.group_areas(ln.parse_log(log))
        self.assertEqual(g[0]["area"], "JS")
        self.assertEqual(g[0]["count"], 2)
        self.assertEqual(g[0]["notable"][0]["hash"], "a1")

    def test_auto_highlights_are_plain(self):
        g = ln.group_areas(ln.parse_log("a\t2026-12-13\tLibWeb/CSS: x\nb\t2026-12-13\tLibJS: y\n"))
        hl = ln.auto_highlights(g)
        self.assertTrue(1 <= len(hl) <= 6)
        for h in hl:
            self.assertNotRegex(h, r"Lib|/|`")


class Assemble(unittest.TestCase):
    def run_dir(self, files):
        d = Path(tempfile.mkdtemp())
        meta = {"date": "2026-12-16", "branch": "ladybird-nightly/2026-12-16", "old_rev": "a" * 40,
                "old_date": "2026-12-12T08:24:04Z", "new_rev": "b" * 40, "new_date": "2026-12-16T11:55:59Z"}
        (d / "meta.env").write_text("".join("%s=%s\n" % kv for kv in meta.items()) + files.pop("meta.env", ""))
        for name, text in files.items():
            (d / name).write_text(text)
        return d

    BUILD = "ladybird-engine\t0\t1200\t/nix/store/e\nravel\t0\t300\t/nix/store/r\nravel-tests\t0\t60\t/nix/store/t\n"

    def test_pass_and_report(self):
        d = self.run_dir({"build.tsv": self.BUILD, "test_rc.txt": "1\n", "tests-new.md": TABLE_BASE,
                          "tests-base.md": TABLE_BASE,
                          "upstream.log": "b\t2026-12-16\tLibWeb: Fix a crash\n",
                          "highlights.txt": "- Pages with very deep nesting no longer crash.\n",
                          "queue.tsv": "0001-a.patch\tapplies\tpass\tkeep\tapplies cleanly\t\n"
                                       "0002-b.patch\tupstream\tpass\tdrop\tupstream already contains it\t\n"})
        f = ln.assemble(d)
        self.assertEqual(f["verdict"], "pass", f["reason"])
        self.assertEqual(f["exit_code"], 0)
        md = ln.render_report(f)
        self.assertIn("## Engine highlights", md)
        self.assertIn("Pages with very deep nesting no longer crash.", md)
        self.assertIn("| `0002-b.patch` | upstream | passes | **drop**", md)
        self.assertEqual(ln.render_fragment(f["highlights"]),
                         "---\nkind: engine\n---\n- Pages with very deep nesting no longer crash.\n")

    def test_regressed(self):
        d = self.run_dir({"build.tsv": self.BUILD, "test_rc.txt": "1\n", "tests-base.md": TABLE_BASE,
                          "tests-new.md": table(**{"ravel-shell --verify-reader": ("FAIL", 30)})})
        f = ln.assemble(d)
        self.assertEqual((f["verdict"], f["exit_code"]), ("tests-regressed", 11))

    def test_build_broke(self):
        d = self.run_dir({"build.tsv": "ladybird-engine\t0\t1200\t/nix/store/e\nravel\t1\t200\t\n"})
        f = ln.assemble(d)
        self.assertEqual((f["verdict"], f["exit_code"]), ("build-broke", 10))
        self.assertIn(".#ravel", f["reason"])

    def test_patch_stop(self):
        d = self.run_dir({"build.tsv": self.BUILD, "patch_stop.txt": "patch 0003-c.patch: still fails\n"})
        self.assertEqual(ln.assemble(d)["verdict"], "build-broke")

    def test_infra(self):
        d = self.run_dir({"infra.txt": "could not fetch Ladybird master\n"})
        f = ln.assemble(d)
        self.assertEqual((f["verdict"], f["exit_code"]), ("infra-error", 12))

    def test_up_to_date(self):
        d = self.run_dir({"meta.env": "up_to_date=1\n"})
        self.assertEqual(ln.assemble(d)["verdict"], "up-to-date")

    def test_smoke_without_baseline_does_not_block(self):
        smoke = "| site-read-example | FAIL | 3s | offline |\n"
        d = self.run_dir({"build.tsv": self.BUILD, "test_rc.txt": "0\n", "tests-new.md": TABLE_BASE,
                          "tests-base.md": TABLE_BASE, "smoke-new.md": smoke})
        self.assertEqual(ln.assemble(d)["verdict"], "pass")

    def test_smoke_regression_blocks(self):
        d = self.run_dir({"build.tsv": self.BUILD, "test_rc.txt": "0\n", "tests-new.md": TABLE_BASE,
                          "tests-base.md": TABLE_BASE,
                          "smoke-new.md": "| deep-dom-read-10000 | CRASH | 2s | crashed |\n",
                          "smoke-base.md": "| deep-dom-read-10000 | PASS | 2s | ok |\n"})
        self.assertEqual(ln.assemble(d)["verdict"], "tests-regressed")

    def test_cli_assemble(self):
        d = self.run_dir({"infra.txt": "x\n"})
        out = d / "facts.json"
        self.assertEqual(ln.main(["assemble", str(d), "--out", str(out)]), 0)
        self.assertEqual(json.loads(out.read_text())["verdict"], "infra-error")


if __name__ == "__main__":
    unittest.main(verbosity=1)
