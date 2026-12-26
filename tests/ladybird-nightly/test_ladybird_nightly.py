#!/usr/bin/env python3
"""Offline unit tests for scripts/lib/ladybird_nightly.py (RAV-59): verdicts and exit codes,
patch keep/drop/stop decisions, patch headers, results-table comparison, area grouping and the
run assembly. No network, no Nix, no cloud.

    python3 tests/ladybird-nightly/test_ladybird_nightly.py
"""

import contextlib
import io
import json
import shutil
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


# Every piece of evidence a pass rests on: the build, a cloud-test table that agrees with its exit
# code, the current pin's table, and the smoke.
FULL = dict(build_rc=0, test_rc=0, tests_rows=6, tests_failing=0, baseline_rows=6, smoke_rc=0, smoke_rows=5)


class Verdicts(unittest.TestCase):
    def v(self, **facts):
        return ln.verdict(facts)[0]

    def full(self, **changes):
        f = dict(FULL)
        for k, val in changes.items():
            if val is None:
                f.pop(k, None)
            else:
                f[k] = val
        return self.v(**f)

    def test_exit_codes(self):
        self.assertEqual(ln.EXIT_CODES, {"pass": 0, "up-to-date": 0, "build-broke": 10,
                                         "tests-regressed": 11, "infra-error": 12, "incomplete": 13})

    def test_pass(self):
        self.assertEqual(self.full(regressions=[]), "pass")

    def test_failing_tests_that_failed_before_still_pass(self):
        # cloud-test exits 1 because --verify-lifecycle fails, but it failed on the current pin too.
        self.assertEqual(self.full(test_rc=1, tests_failing=1, regressions=[]), "pass")

    def test_up_to_date(self):
        self.assertEqual(self.v(up_to_date=True), "up-to-date")

    def test_infra_wins_over_everything_else(self):
        self.assertEqual(self.v(infra="no network", build_rc=1, regressions=["x"]), "infra-error")

    def test_build_rc_65_is_infra(self):
        self.assertEqual(ln.verdict({"build_rc": 65, "build_step": "x"})[0], "infra-error")

    def test_build_rc_69_is_infra(self):
        self.assertEqual(self.v(build_rc=69), "infra-error")

    def test_other_build_failure_is_build_broke(self):
        self.assertEqual(self.v(build_rc=1, build_step="the cloud build of .#ravel"), "build-broke")

    def test_patch_stop_is_build_broke(self):
        self.assertEqual(self.full(patch_stop="0001-x no longer applies"), "build-broke")

    def test_patch_header_problems_are_build_broke(self):
        self.assertEqual(self.full(patch_header_problems=["0001-x.patch: missing Test:"]), "build-broke")

    def test_patch_left_out_without_decision_is_never_pass(self):
        self.assertEqual(self.full(patch_unresolved=["0001-x.patch (pending)"]), "infra-error")

    def test_lost_vm_during_tests_is_infra(self):
        self.assertEqual(self.full(test_rc=71), "infra-error")

    def test_cloud_test_build_failure_is_build_broke(self):
        self.assertEqual(self.full(test_rc=1, tests_failing=1, test_build_failed=True), "build-broke")

    def test_regression(self):
        self.assertEqual(self.full(test_rc=1, tests_failing=1, regressions=["ravel-shell --verify-reader"]),
                         "tests-regressed")

    def test_no_baseline_failures(self):
        self.assertEqual(self.full(test_rc=1, tests_failing=1, new_failures_no_baseline=["x"]),
                         "tests-regressed")

    def test_smoke_regression(self):
        self.assertEqual(self.full(smoke_regressions=["site-read-example"]), "tests-regressed")

    def test_kept_patch_test_failing(self):
        self.assertEqual(self.full(patch_tests_failed=["0001-x.patch"]), "tests-regressed")

    def test_already_regressed_on_this_base(self):
        self.assertEqual(self.full(already_regressed="regressed in run 1; pass --rerun"), "tests-regressed")

    def test_no_build_is_infra(self):
        self.assertEqual(self.v(), "infra-error")

    def test_tests_not_run_is_never_pass(self):
        self.assertEqual(self.full(test_rc=None), "infra-error")

    # ---- every way a pass could be faked ----

    def test_cloud_test_crash_without_table_is_never_pass(self):
        # A script error, a killed run, ssh dying: an exit code with no table to read.
        for rc in (2, 3, 137, 255):
            self.assertEqual(self.full(test_rc=rc, tests_rows=0), "infra-error", rc)

    def test_unexpected_exit_with_a_table_is_never_pass(self):
        for rc in (2, 3, 137, 255):
            self.assertEqual(self.full(test_rc=rc), "infra-error", rc)

    def test_exit_0_or_1_without_a_table_is_never_pass(self):
        for rc in (0, 1):
            self.assertEqual(self.full(test_rc=rc, tests_rows=0, tests_failing=0), "infra-error", rc)

    def test_exit_and_table_must_agree(self):
        self.assertEqual(self.full(test_rc=0, tests_failing=2), "infra-error")
        self.assertEqual(self.full(test_rc=1, tests_failing=0), "infra-error")

    def test_missing_row_is_a_regression(self):
        self.assertEqual(self.full(regressions=["ravel-shell --verify-reader (missing)"]), "tests-regressed")

    def test_no_baseline_is_never_pass(self):
        self.assertEqual(self.full(baseline_rows=0), "infra-error")
        self.assertEqual(self.full(baseline_rows=None), "infra-error")

    def test_smoke_not_run_is_never_pass(self):
        self.assertEqual(self.full(smoke_rc=None, smoke_rows=None), "infra-error")

    def test_smoke_without_table_is_never_pass(self):
        self.assertEqual(self.full(smoke_rc=0, smoke_rows=0), "infra-error")

    def test_smoke_that_could_not_start_is_never_pass(self):
        self.assertEqual(self.full(smoke_rc=2), "infra-error")

    def test_skipping_anything_is_incomplete_not_pass(self):
        for part, drop in (("tests", ("test_rc", "tests_rows", "tests_failing", "baseline_rows")),
                           ("baseline", ("baseline_rows",)),
                           ("smoke", ("smoke_rc", "smoke_rows")),
                           ("sites", ())):
            changes = {k: None for k in drop}
            self.assertEqual(self.full(skipped=[part], **changes), "incomplete", part)
        self.assertEqual(ln.EXIT_CODES["incomplete"], 13)

    def test_base_not_main_tip_is_incomplete(self):
        self.assertEqual(self.full(off_main="tested on x, not main's tip"), "incomplete")

    def test_main_moved_is_never_pass(self):
        self.assertEqual(self.full(main_moved="main moved from a to b"), "infra-error")

    def test_main_moved_does_not_hide_a_regression(self):
        self.assertEqual(self.full(main_moved="moved", regressions=["x"]), "tests-regressed")

    def test_skipping_does_not_hide_a_regression(self):
        self.assertEqual(self.full(skipped=["smoke"], smoke_rc=None, smoke_rows=None,
                                   regressions=["ravel-shell --verify-reader"]), "tests-regressed")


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

    def test_pass_to_skip_is_a_regression(self):
        base = ln.parse_table(TABLE_BASE)
        new = ln.parse_table(table(**{"ravel-shell --verify-reader": ("SKIP", 0)}))
        self.assertEqual(ln.compare(base, new)["regressions"], ["ravel-shell --verify-reader (now skipped)"])

    def test_skip_that_was_skipped_before_is_fine(self):
        base = ln.parse_table(table(**{"ravel-shell --verify-reader": ("SKIP", 0)}))
        self.assertEqual(ln.compare(base, base)["regressions"], [])

    def test_missing_row_is_a_regression(self):
        base = ln.parse_table(TABLE_BASE)
        new = ln.parse_table("\n".join(l for l in TABLE_BASE.splitlines() if "--verify-reader" not in l))
        c = ln.compare(base, new)
        self.assertEqual(c["regressions"], ["ravel-shell --verify-reader (missing)"])
        self.assertEqual(c["missing_steps"], ["ravel-shell --verify-reader"])

    def test_missing_row_that_failed_before_is_still_a_regression(self):
        # A failing gate that drops out of the table must not turn the run green.
        base = ln.parse_table(TABLE_BASE)
        new = ln.parse_table("\n".join(l for l in TABLE_BASE.splitlines() if "--verify-lifecycle" not in l))
        self.assertEqual(ln.compare(base, new)["regressions"], ["ravel-shell --verify-lifecycle (missing)"])

    def test_new_failing_step_blocks(self):
        base = ln.parse_table(TABLE_BASE)
        new = ln.parse_table(TABLE_BASE + "| ravel-shell --verify-new | FAIL | 3s | x |\n")
        self.assertEqual(ln.compare(base, new)["new_failures_no_baseline"], ["ravel-shell --verify-new"])


class Retries(unittest.TestCase):
    R = "ravel-shell: verify-motion OK (retried once: first run exit 1, budget x at load 3.1; first log logs/a)"

    def rows(self, **st):
        rows = ln.parse_table(TABLE_BASE)
        for name, detail in st.items():
            rows[name] = {"status": "PASS", "secs": 1, "detail": detail}
        return rows

    def test_retried_on_the_new_pin_only(self):
        base = self.rows(**{"--verify-motion": "verify-motion: all checks passed"})
        new = self.rows(**{"--verify-motion": self.R})
        self.assertEqual(ln.retried_new_only(base, new), ["--verify-motion"])

    def test_retried_on_both_or_failing_is_not_warned(self):
        both = self.rows(**{"--verify-motion": self.R})
        self.assertEqual(ln.retried_new_only(both, both), [])
        self.assertEqual(ln.retried_new_only(None, both), [])

    def test_two_nights_in_a_row(self):
        hist = "2026-12-14\t--verify-motion\n2026-12-15\t--verify-motion\n2026-12-15\t--verify-crash\n"
        self.assertEqual(ln.retried_last_night(hist, "2026-12-16", ["--verify-motion", "--verify-reader"]),
                         ["--verify-motion"])
        # Only the latest earlier night counts, and the same day doesn't.
        self.assertEqual(ln.retried_last_night("2026-12-14\tx\n2026-12-15\ty\n", "2026-12-16", ["x"]), [])
        self.assertEqual(ln.retried_last_night("2026-12-16\tx\n", "2026-12-16", ["x"]), [])


class Ledger(unittest.TestCase):
    def setUp(self):
        self.path = Path(tempfile.mkdtemp()) / "spot-spend.tsv"

    def reserve(self, run_id, worst=0.95, date="2026-12-16", cap=1.00):
        return ln.spend_reserve(self.path, run_id, date, "t2d-standard-16", 135, worst, cap)

    def test_reserve_then_settle(self):
        self.assertEqual(self.reserve("run-1"), 0.0)
        self.assertIn("\treserved\t", self.path.read_text())
        ln.spend_settle(self.path, "run-1", "spent", "t2d-standard-8", 31, 0.11)
        rows = ln.parse_ledger(self.path.read_text())
        self.assertEqual([(r["status"], r["machine"], r["minutes"], r["cost"]) for r in rows],
                         [("spent", "t2d-standard-8", 31, 0.11)])
        self.assertEqual(self.reserve("run-2", worst=0.85), 0.11)

    def test_reservation_counts_until_settled(self):
        # A run that died (SIGKILL) before settling keeps its worst case counted.
        self.reserve("run-1")
        with self.assertRaises(ln.LedgerError) as e:
            self.reserve("run-2", worst=0.10)
        self.assertIn("daily cap", str(e.exception))
        self.assertEqual(len(ln.parse_ledger(self.path.read_text())), 1)

    def test_leftover_keeps_worst_case(self):
        self.reserve("run-1")
        ln.spend_settle(self.path, "run-1", "leftover", "t2d-standard-16", 40, 0.20)
        rows = ln.parse_ledger(self.path.read_text())
        self.assertEqual((rows[0]["status"], rows[0]["cost"]), ("leftover", 0.95))

    def test_other_days_do_not_count(self):
        self.reserve("run-1", date="2026-12-15")
        self.assertEqual(self.reserve("run-2"), 0.0)

    def test_damaged_ledger_fails_closed(self):
        for bad in ("2026-12-16\trun\tspent\tt2d\t30\n",               # a field missing
                    "2026-12-16\trun\tspent\tt2d\t30\tabc\n",          # not a number
                    "2026-12-16\trun\tspent\tt2d\t30\tnan\n",
                    "2026-12-16\trun\tspent\tt2d\t30\t-1.00\n",        # negative
                    "yesterday\trun\tspent\tt2d\t30\t0.10\n",
                    "2026-12-16\trun\tpaid\tt2d\t30\t0.10\n"):         # unknown status
            self.path.write_text("2026-12-16\tok\tspent\tt2d\t30\t0.10\n" + bad)
            with self.assertRaises(ln.LedgerError, msg=bad):
                self.reserve("run-x", worst=0.10)
            self.assertNotIn("run-x", self.path.read_text())

    def test_settle_without_reservation(self):
        with self.assertRaises(ln.LedgerError):
            ln.spend_settle(self.path, "nope", "spent", "m", 1, 0.1)

    def test_cli(self):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            rc = ln.main(["spend-reserve", str(self.path), "--id", "r", "--date", "2026-12-16", "--machine", "m",
                          "--minutes", "135", "--worst", "0.95", "--cap", "1.00"])
            rc2 = ln.main(["spend-reserve", str(self.path), "--id", "r2", "--date", "2026-12-16", "--machine", "m",
                           "--minutes", "135", "--worst", "0.95", "--cap", "1.00"])
            rc3 = ln.main(["spend-settle", str(self.path), "--id", "r", "--status", "spent", "--machine", "m",
                           "--minutes", "20", "--cost", "0.14"])
        self.assertEqual((rc, rc2, rc3), (0, 1, 0))
        self.assertTrue(out.getvalue().startswith("0.00\n"))
        self.assertIn("over the daily cap", out.getvalue())


class TableCheck(unittest.TestCase):
    def test_complete_run(self):
        self.assertEqual(ln.table_problem(TABLE_BASE, 1), "")
        self.assertEqual(ln.table_problem(table(**{"ravel-shell --verify-lifecycle": ("PASS", 90)}), 0), "")

    def test_untrustworthy(self):
        self.assertEqual(ln.table_problem("", 0), "no results table")
        self.assertEqual(ln.table_problem(TABLE_BASE, 137), "exit 137")
        self.assertIn("failing", ln.table_problem(TABLE_BASE, 0))
        self.assertIn("truncated", ln.table_problem(table(**{"ravel-shell --verify-lifecycle": ("PASS", 90)}), 1))
        self.assertEqual(ln.table_problem(table(**{"nix build .#ravel .#ravel-tests": ("FAIL", 9)}), 1),
                         "its build failed")

    def test_known_bug_rows_are_not_failures(self):
        smoke = "| known-upstream-innertext-60000 | KNOWN-BUG | 3s | x |\n| deep-dom-read-10000 | PASS | 2s | ok |\n"
        self.assertEqual(ln.table_problem(smoke, 0), "")

    def test_cli(self):
        d = Path(tempfile.mkdtemp())
        (d / "t.md").write_text(TABLE_BASE)
        with contextlib.redirect_stdout(io.StringIO()) as stdout:
            self.assertEqual(ln.main(["table-check", str(d / "t.md"), "--rc", "1"]), 0)
            self.assertEqual(ln.main(["table-check", str(d / "missing.md"), "--rc", "0"]), 1)
        self.assertEqual(stdout.getvalue(), "no results table\n")


class Smoke(unittest.TestCase):
    BASE = {"deep-dom-read-10000": "PASS", "chaos fork-bomb": "PASS", "site-read-example": "PASS",
            "known-upstream-innertext-60000": "KNOWN-BUG"}

    @staticmethod
    def rows(d):
        return {k: {"status": v, "secs": 1, "detail": ""} for k, v in d.items()}

    def blocking(self, new, base=BASE, fresh=True):
        return ln.smoke_regressions(self.rows(base) if base is not None else None, self.rows(new), fresh)

    def test_same_results_do_not_block(self):
        self.assertEqual(self.blocking(self.BASE), [])

    def test_local_case_that_breaks_blocks(self):
        self.assertEqual(self.blocking(dict(self.BASE, **{"chaos fork-bomb": "FAIL"})), ["chaos fork-bomb"])

    def test_local_case_now_skipped_or_missing_blocks(self):
        self.assertEqual(self.blocking(dict(self.BASE, **{"chaos fork-bomb": "SKIP"})),
                         ["chaos fork-bomb (now skipped)"])
        new = dict(self.BASE)
        del new["deep-dom-read-10000"]
        self.assertEqual(self.blocking(new), ["deep-dom-read-10000 (missing)"])

    def test_site_failure_blocks_only_against_a_fresh_baseline(self):
        new = dict(self.BASE, **{"site-read-example": "FAIL"})
        self.assertEqual(self.blocking(new, fresh=True), ["site-read-example"])
        self.assertEqual(self.blocking(new, fresh=False), [])

    def test_crash_always_blocks_even_on_a_site(self):
        new = dict(self.BASE, **{"site-read-example": "CRASH"})
        self.assertEqual(self.blocking(new, fresh=False), ["site-read-example (CRASH)"])

    def test_without_baseline_crash_and_hang_block(self):
        new = {"deep-dom-read-10000": "HANG", "site-read-example": "FAIL", "chaos x": "PASS"}
        self.assertEqual(self.blocking(new, base=None), ["deep-dom-read-10000 (HANG)"])

    def test_known_bug_never_blocks(self):
        self.assertEqual(self.blocking(self.BASE, base=dict(self.BASE, **{
            "known-upstream-innertext-60000": "PASS"})), [])

    def test_sentinel_never_blocks_even_when_it_hangs(self):
        # A half-fixed upstream bug may hang instead of crashing: the sentinel still only reports.
        for st in ("HANG", "CRASH", "FAIL", "KNOWN-BUG"):
            new = dict(self.BASE, **{"known-upstream-innertext-60000": st})
            self.assertEqual(self.blocking(new), [], st)
            self.assertEqual(self.blocking(new, base=None), [], st)
        new = dict(self.BASE)
        del new["known-upstream-innertext-60000"]
        self.assertEqual(self.blocking(new), [])

    def test_local_fail_without_baseline_blocks(self):
        # A broken headless read fails every local case; with no smoke baseline that must block.
        new = {"deep-dom-read-10000": "FAIL", "chaos fork-bomb": "PASS", "site-read-example": "FAIL"}
        self.assertEqual(self.blocking(new, base=None), ["deep-dom-read-10000 (FAIL, no current-pin result)"])

    def test_new_local_case_failing_blocks(self):
        new = dict(self.BASE, **{"chaos new-case": "FAIL", "site-read-new": "FAIL", "chaos skipped": "SKIP"})
        self.assertEqual(self.blocking(new), ["chaos new-case (FAIL, no current-pin result)"])

    def test_crash_that_crashed_before_does_not_block(self):
        both = dict(self.BASE, **{"chaos fork-bomb": "CRASH"})
        self.assertEqual(self.blocking(both, base=both), [])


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


class CurlPin(unittest.TestCase):
    def make_source(self, version="8.24.0", flatpak_ver="8.24.0", with_patch=True):
        d = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: shutil.rmtree(d, ignore_errors=True))
        overlay = d / "Meta" / "CMake" / "vcpkg" / "overlay-ports" / "curl"
        overlay.mkdir(parents=True)
        if version is not None:
            (overlay / "vcpkg.json").write_text(json.dumps({"name": "curl", "version": version}))
        if with_patch:
            (overlay / "wake-all-pending-transfers.patch").write_text("--- a/x\n+++ b/x\n")
        if flatpak_ver is not None:
            fp = d / "Meta" / "CMake" / "flatpak"
            fp.mkdir(parents=True)
            (fp / "org.ladybird.Ladybird.json").write_text(json.dumps({
                "modules": [{
                    "name": "curl",
                    "sources": [{
                        "type": "archive",
                        "url": f"https://curl.se/download/curl-{flatpak_ver}.tar.xz",
                        "sha256": "ab" * 32,
                    }],
                }]
            }))
        return d

    def test_matches_flatpak_sha(self):
        src = self.make_source("8.24.0", "8.24.0")
        self.assertEqual(ln.curl_pin(src), {
            "version": "8.24.0",
            "url": "https://curl.se/download/curl-8.24.0.tar.xz",
            "sha256": "ab" * 32,
        })

    def test_mismatched_flatpak_returns_empty_sha_for_prefetch(self):
        src = self.make_source("8.25.0", "8.24.0")
        self.assertEqual(ln.curl_pin(src), {
            "version": "8.25.0",
            "url": "https://curl.se/download/curl-8.25.0.tar.xz",
            "sha256": "",
        })

    def test_no_overlay_patches_returns_none(self):
        src = self.make_source("8.24.0", "8.24.0", with_patch=False)
        self.assertIsNone(ln.curl_pin(src))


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
    SMOKE = "| deep-dom-read-10000 | PASS | 2s | ok |\n| site-read-example | PASS | 3s | ok |\n"

    def full(self, **files):
        """A complete run (exit 1: --verify-lifecycle fails on both pins); files override it."""
        run = {"build.tsv": self.BUILD, "test_rc.txt": "1\n", "tests-new.md": TABLE_BASE,
               "tests-base.md": TABLE_BASE, "smoke_rc.txt": "0\n", "smoke-new.md": self.SMOKE,
               "smoke-base.md": self.SMOKE, "meta.env": "smoke_base_fresh=1\n"}
        for k, v in files.items():
            if v is None:
                run.pop(k, None)
            else:
                run[k] = v
        return ln.assemble(self.run_dir(run))

    def test_pass_and_report(self):
        f = self.full(**{"upstream.log": "b\t2026-12-16\tLibWeb: Fix a crash\n",
                         "highlights.txt": "- Pages with very deep nesting no longer crash.\n",
                         "meta.env": "smoke_base_fresh=1\nbase_sha=%s\nmain_ref=main\nattempt=2\n"
                                     "earlier=tests-regressed (run x)\nbackend=runic-builder\n" % ("c" * 40),
                         "queue.tsv": "0001-a.patch\tapplies\tpass\tkeep\tapplies cleanly\t\n"
                                      "0002-b.patch\tupstream\tpass\tdrop\tupstream already contains it\t\n"})
        self.assertEqual(f["verdict"], "pass", f["reason"])
        self.assertEqual(f["exit_code"], 0)
        md = ln.render_report(f)
        self.assertIn("## Engine highlights", md)
        self.assertIn("Pages with very deep nesting no longer crash.", md)
        self.assertIn("| `0002-b.patch` | upstream | passes | **drop**", md)
        self.assertIn("Tested on Ravel `cccccccccccc` (main's tip when the run started), on runic-builder. "
                      "Attempt 2 for this pin and base; earlier: tests-regressed (run x).", md)
        self.assertEqual(ln.render_fragment(f["highlights"]),
                         "---\nkind: engine\n---\n- Pages with very deep nesting no longer crash.\n")

    def arch(self, tsv, result=None, errors=None, **files):
        """A complete run (or files) with what scripts/arch-early-check.sh left."""
        run = {"build.tsv": self.BUILD, "test_rc.txt": "1\n", "tests-new.md": TABLE_BASE,
               "tests-base.md": TABLE_BASE, "smoke_rc.txt": "0\n", "smoke-new.md": self.SMOKE,
               "smoke-base.md": self.SMOKE, "meta.env": "smoke_base_fresh=1\n", "arch_check.tsv": tsv}
        run.update(files)
        d = self.run_dir(run)
        (d / "arch-check").mkdir()
        for name, text in (("result.txt", result), ("errors.txt", errors)):
            if text is not None:
                (d / "arch-check" / name).write_bytes(text if isinstance(text, bytes) else text.encode())
        f = ln.assemble(d)
        line = [x for x in ln.render_report(f).splitlines() if x.startswith("Arch Linux: ")]
        self.assertEqual(len(line), 1)
        return f, line[0]

    def test_arch_check_is_only_a_line(self):
        plain = self.full()
        self.assertNotIn("Arch Linux", ln.render_report(plain))
        cases = [("new\t0\t300\n", "0\tRavel compiles on today's Arch\n", None, "compiles", "compiles on today's Arch (with the new pin)"),
                 ("new\t10\t300\n", "10\tthe browser does not compile\n", "a.cpp:1: error: `x`\nb\n", "broken",
                  "**Warning: the browser does not compile** (with the new pin). First of 2 error line(s): `a.cpp:1: error: 'x'`"),
                 ("new\t12\t9\n", "12\tthe mirror is down\n", None, "not-checked", "not checked (with the new pin): the mirror is down"),
                 ("new\t75\t9\n", None, None, "not-checked", "the check ended with exit 75"),
                 # Words that belong to another exit code are not believed, and rubbish never stops the report.
                 ("new\t137\t9\n", "0\tRavel compiles\n", None, "not-checked", "the check ended with exit 137"),
                 ("new\n", "", None, "not-checked", "exit ?"),
                 ("new\tx\t\u00b2\n", b"\xff\xfe\x00", b"\xff", "not-checked", "exit x")]
        for tsv, result, errors, state, words in cases:
            with self.subTest(tsv=tsv):
                f, line = self.arch(tsv, result, errors)
                self.assertEqual((f["verdict"], f["reason"], f["exit_code"]), (plain["verdict"], plain["reason"], 0))
                self.assertEqual(f["arch"]["state"], state)
                self.assertIn(words, line)
                self.assertIn("does not count for the verdict", line)

    def test_arch_check_on_the_current_pin_after_build_broke(self):
        f, line = self.arch("base\t0\t300\n", "0\tRavel compiles\n", **{"build.tsv": "ladybird-engine\t1\t1200\t\n"})
        self.assertEqual((f["verdict"], f["exit_code"]), ("build-broke", 10))
        self.assertIn("with the current pin, as the new one doesn't build", line)

    def test_regressed(self):
        f = self.full(**{"tests-new.md": table(**{"ravel-shell --verify-reader": ("FAIL", 30)})})
        self.assertEqual((f["verdict"], f["exit_code"]), ("tests-regressed", 11))

    def test_cloud_test_died_without_table(self):
        for rc in ("2", "3", "137", "255"):
            f = self.full(**{"test_rc.txt": rc + "\n", "tests-new.md": None})
            self.assertEqual((f["verdict"], f["exit_code"]), ("infra-error", 12), rc)

    def test_cloud_test_rc_missing(self):
        self.assertEqual(self.full(**{"test_rc.txt": None})["verdict"], "infra-error")

    def test_missing_row(self):
        new = "\n".join(l for l in TABLE_BASE.splitlines() if "--verify-reader" not in l) + "\n"
        f = self.full(**{"tests-new.md": new})
        self.assertEqual(f["verdict"], "tests-regressed")
        self.assertIn("--verify-reader (missing)", f["reason"])

    def test_pass_to_skip(self):
        f = self.full(**{"tests-new.md": table(**{"ravel-shell --verify-reader": ("SKIP", 0)})})
        self.assertEqual(f["verdict"], "tests-regressed")
        self.assertIn("(now skipped)", f["reason"])

    def test_no_baseline(self):
        all_pass = table(**{"ravel-shell --verify-lifecycle": ("PASS", 90)})
        f = self.full(**{"tests-base.md": None, "test_rc.txt": "0\n", "tests-new.md": all_pass})
        self.assertEqual(f["verdict"], "infra-error")
        self.assertIn("no baseline", f["reason"])
        # A failing step with a baseline that didn't run: it may have failed before too.
        self.assertEqual(self.full(**{"tests-base.md": None})["verdict"], "infra-error")
        # With the baseline left out on purpose, a failure counts (and it's never a pass).
        f = self.full(**{"tests-base.md": None, "meta.env": "skipped=baseline\n"})
        self.assertEqual(f["verdict"], "tests-regressed")

    def test_skipped_parts_are_incomplete(self):
        f = self.full(**{"meta.env": "skipped=tests,baseline\n", "test_rc.txt": None,
                         "tests-new.md": None, "tests-base.md": None})
        self.assertEqual((f["verdict"], f["exit_code"]), ("incomplete", 13))
        f = self.full(**{"meta.env": "skipped=smoke\n", "smoke_rc.txt": None, "smoke-new.md": None})
        self.assertEqual(f["verdict"], "incomplete")

    def test_build_broke(self):
        log = "\n".join([
            "ladybird> [72/2618] Building CXX object AK/CMakeFiles/AK.dir/kmalloc.cpp.o",
            "ladybird> FAILED: [code=1] AK/CMakeFiles/AK.dir/kmalloc.cpp.o",
            "ladybird> /nix/store/gcc/bin/g++ " + ("-DFOO " * 60),
            "ladybird> /build/source/AK/kmalloc.cpp: In function 'void ak_kmalloc_did_fork()':",
            "ladybird> \x1b[01m/build/source/AK/kmalloc.cpp:205:5:\x1b[m \x1b[01;31merror:\x1b[m 'mi_thread_reseed_heaps' was not declared in this scope",
            "ladybird>   205 |     mi_thread_reseed_heaps();",
            "ladybird>       |     ^~~~~~~~~~~~~~~~~~~~~~",
            "ladybird> At global scope:",
            "ladybird> cc1plus: note: unrecognized command-line option",
        ] + [
            "ladybird> [%d/2618] Building CXX object AK/CMakeFiles/AK.dir/F%d.cpp.o" % (i, i)
            for i in range(73, 105)
        ] + [
            "ladybird> ninja: build stopped: subcommand failed.",
            "error: Cannot build '/nix/store/aaa-ladybird.drv'.",
            "       Last 25 log lines:",
            "       > [90/2618] Building CXX object AK/CMakeFiles/AK.dir/F90.cpp.o",
            "       > ninja: build stopped: subcommand failed.",
            "error: Cannot build '/nix/store/bbb-ladybird-wrapped.drv'.",
            "       Reason: 1 dependency failed.",
        ]) + "\n"
        d = self.run_dir({
            "build.tsv": "ladybird-engine\t1\t86\t\n",
            "build-ladybird-engine.log": log,
            "queue-check.tsv": "0001-a.patch\tapplies\t\n0002-b.patch\tconflict\terror: patch failed: Seccomp.cpp:172\n",
        })
        f = ln.assemble(d)
        self.assertEqual((f["verdict"], f["exit_code"]), ("build-broke", 10))
        self.assertIn(".#ladybird-engine", f["reason"])
        md = ln.render_report(f)
        # Compiler error is extracted even when >30 lines of parallel ninja jobs + Nix wrapper follow it.
        self.assertIn("'mi_thread_reseed_heaps' was not declared in this scope", md)
        self.assertNotIn("\x1b[", md)
        # Patch queue table reflects queue-check.tsv instead of claiming the queue is empty.
        self.assertNotIn("No patches in `pins/ladybird-patches/`", md)
        self.assertIn("| `0001-a.patch` | applies | not needed | **keep**", md)
        self.assertIn("| `0002-b.patch` | conflict | not run | **pending**", md)
        self.assertIn("Seccomp.cpp:172", md)

    def test_extract_build_errors_modes(self):
        # Non-verbose Nix output where the compiler error only appears inside 'Last 25 log lines:'
        nix_only = "\n".join([
            "error: Cannot build '/nix/store/aaa-ladybird.drv'.",
            "       Last 25 log lines:",
            "       > /build/src/a.cpp:10:3: error: unknown type name 'Foo'",
            "       >    10 |   Foo x;",
            "       >       |   ^~~",
            "       > ninja: build stopped: subcommand failed.",
        ])
        errs = ln.extract_build_errors(nix_only)
        self.assertTrue(any("unknown type name 'Foo'" in e for e in errs), errs)
        # Rustc error preserves pointer lines
        rustc = "\n".join([
            "ladybird> error[E0425]: cannot find value `bar` in this scope",
            "ladybird>  --> src/lib.rs:4:5",
            "ladybird>   |",
            "ladybird> 4 |     bar",
            "ladybird>   |     ^^^ not found in this scope",
        ])
        rerrs = ln.extract_build_errors(rustc)
        self.assertEqual(len(rerrs), 5)
        # Fallback to tail when no error keyword matches
        plain = "\n".join("line %d" % i for i in range(40))
        self.assertEqual(ln.extract_build_errors(plain, max_lines=5), ["line %d" % i for i in range(35, 40)])

    def test_build_broke_ravel(self):
        d = self.run_dir({"build.tsv": "ladybird-engine\t0\t1200\t/nix/store/e\nravel\t1\t200\t\n"})
        f = ln.assemble(d)
        self.assertEqual((f["verdict"], f["exit_code"]), ("build-broke", 10))
        self.assertIn(".#ravel", f["reason"])

    def test_patch_stop(self):
        d = self.run_dir({"build.tsv": self.BUILD, "patch_stop.txt": "patch 0003-c.patch: still fails\n"})
        self.assertEqual(ln.assemble(d)["verdict"], "build-broke")

    def test_built_but_checks_could_not_run(self):
        """RAV-393: a build this PC can't have is no engine fault, and its patches aren't called unbuilt."""
        d = self.run_dir({"build.tsv": self.BUILD, "infra.txt": "the patch tests could not run: no build here\n",
                          "queue-check.tsv": "0001-a.patch\tapplies\t\n0002-b.patch\tconflict\tx\n"})
        f = ln.assemble(d)
        self.assertEqual((f["verdict"], f["exit_code"]), ("infra-error", 12))
        self.assertEqual([(p["decision"], p["test"]) for p in f["patches"]], [("keep", "none"), ("pending", "none")])
        md = ln.render_report(f)
        self.assertIn("the run stopped before its test", md)
        self.assertNotIn("did not finish", md)

    def test_infra(self):
        d = self.run_dir({"infra.txt": "could not fetch Ladybird master\n"})
        f = ln.assemble(d)
        self.assertEqual((f["verdict"], f["exit_code"]), ("infra-error", 12))

    def test_up_to_date(self):
        d = self.run_dir({"meta.env": "up_to_date=1\n"})
        self.assertEqual(ln.assemble(d)["verdict"], "up-to-date")

    def test_smoke_not_run(self):
        self.assertEqual(self.full(**{"smoke_rc.txt": None, "smoke-new.md": None})["verdict"], "infra-error")

    def test_smoke_without_table(self):
        self.assertEqual(self.full(**{"smoke_rc.txt": "2\n", "smoke-new.md": None})["verdict"], "infra-error")

    def test_smoke_site_failure_without_baseline_does_not_block(self):
        smoke = "| deep-dom-read-10000 | PASS | 2s | ok |\n| site-read-example | FAIL | 3s | offline |\n"
        f = self.full(**{"smoke_rc.txt": "1\n", "smoke-new.md": smoke, "smoke-base.md": None})
        self.assertEqual(f["verdict"], "pass", f["reason"])

    def test_smoke_crash_without_baseline_blocks(self):
        smoke = "| deep-dom-read-10000 | CRASH | 2s | crashed |\n"
        f = self.full(**{"smoke_rc.txt": "1\n", "smoke-new.md": smoke, "smoke-base.md": None})
        self.assertEqual(f["verdict"], "tests-regressed")

    def test_smoke_regression_blocks(self):
        f = self.full(**{"smoke_rc.txt": "1\n",
                         "smoke-new.md": "| deep-dom-read-10000 | FAIL | 2s | wrong text |\n"
                                         "| site-read-example | PASS | 3s | ok |\n"})
        self.assertEqual(f["verdict"], "tests-regressed")
        self.assertIn("deep-dom-read-10000", ln.render_report(f))

    def test_patch_header_problems(self):
        f = self.full(**{"patch_headers.txt": "0001-a.patch: missing Test:\n"})
        self.assertEqual(f["verdict"], "build-broke")

    def test_patch_left_out_without_drop(self):
        f = self.full(**{"queue.tsv": "0001-a.patch\tconflict\tnone\tpending\tnot tested\t\n"})
        self.assertEqual(f["verdict"], "infra-error")

    def test_patch_left_out_and_never_decided(self):
        f = self.full(**{"queue-check.tsv": "0001-a.patch\tapplies\t\n0002-b.patch\tconflict\tx\n"})
        self.assertEqual(f["verdict"], "infra-error")
        self.assertIn("0002-b.patch (conflict, never tested)", f["reason"])

    def test_off_main_and_main_moved(self):
        f = self.full(**{"meta.env": "smoke_base_fresh=1\noff_main=1\nbase_sha=%s\nmain_ref_name=main\n" % ("d" * 40)})
        self.assertEqual(f["verdict"], "incomplete")
        self.assertIn("dddddddddddd, which is not the tip of main", f["reason"])
        f = self.full(**{"main_moved.txt": "main moved from a to b during the run\n"})
        self.assertEqual((f["verdict"], f["exit_code"]), ("infra-error", 12))

    def test_retry_warnings_in_report(self):
        retried = TABLE_BASE.replace("| ravel-shell --verify-reader        | PASS  |    30s | ok |",
                                     "| ravel-shell --verify-reader | PASS | 30s | ok (retried once: first run exit 1) |")
        self.assertNotEqual(retried, TABLE_BASE)
        f = self.full(**{"tests-new.md": retried, "retries-before.tsv": "2026-12-15\travel-shell --verify-reader\n"})
        self.assertEqual(f["verdict"], "pass", f["reason"])
        self.assertEqual(f["retried_new_only"], ["ravel-shell --verify-reader"])
        self.assertEqual(f["retried_two_nights"], ["ravel-shell --verify-reader"])
        md = ln.render_report(f)
        self.assertIn("Warning: retried on the new pin only", md)
        self.assertIn("two nights in a row; file a backlog issue", md)

    def test_already_regressed(self):
        f = self.full(**{"already_regressed.txt": "this pin regressed on this base in run x\n"})
        self.assertEqual(f["verdict"], "tests-regressed")

    def test_cli_assemble(self):
        d = self.run_dir({"infra.txt": "x\n"})
        out = d / "facts.json"
        with contextlib.redirect_stdout(io.StringIO()) as stdout:
            self.assertEqual(ln.main(["assemble", str(d), "--out", str(out)]), 0)
        self.assertTrue(stdout.getvalue().startswith("infra-error\t12\t"))
        self.assertEqual(json.loads(out.read_text())["verdict"], "infra-error")


if __name__ == "__main__":
    unittest.main(verbosity=1)
