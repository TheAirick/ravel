#!/usr/bin/env python3
"""Offline checks for how scripts/chaos/chaos.py scores the headless hostile-page rows (RAV-59).

The engine's memory limit ending /membomb is the right outcome and scores PASS; a real renderer
crash on the same page, or the memory limit on any other page, still scores CRASH.

    python3 scripts/chaos/test_chaos_scoring.py
"""

import os
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import chaos  # noqa: E402

GPU = ("22625.302 ladybird-gpu(1080744): Failed to allocate shared GPU backing store (no supported DRM "
       "format modifiers for shared image), falling back to shareable bitmaps\n")
NEAR = "ladybird-render process 1080694 is near its memory limit: it uses 11.6 GiB, and the limit is 15.4 GiB\n"
ENDING = "Ending ladybird-render process 1080694: it uses 16.6 GiB of memory, and the limit is 15.4 GiB\n"
VIEW_LIMIT = ("\x1b[31;1mWebContent process was ended for its memory use!\x1b[0m Last page loaded: "
              "http://127.0.0.1:34643/membomb\n")
VIEW_CRASH = "\x1b[31;1mWebContent process crashed!\x1b[0m Last page loaded: http://127.0.0.1:34643/membomb\n"
DIED = '{"ok":false,"error":"WebContent process crashed during headless load"}\n'
TAIL = ("22640.169 ladybird-gpu(1080744): Handling message while connection closed: "
        "CompositorControlServer::SetContextScalesFramesToFit\n")

# Output of the 2026-12-21 nightly's new pin on /membomb (the run's chaos log, verbatim apart from the URL).
MEMORY_LIMIT = GPU + NEAR + ENDING + VIEW_LIMIT + DIED + TAIL
# What the current pin printed: the page was still filling memory at the runner's 20 s timeout.
TIMED_OUT = GPU + '{"ok":false,"error":"Timed out waiting for headless page load"}\n'


def score(path, out, rc=1, mode="headless-read"):
    return chaos.score_headless(path, mode, rc, out, 15.0)


class MemoryLimit(unittest.TestCase):
    def test_memory_limit_on_membomb_passes(self):
        for mode in ("headless-read", "headless-snapshot"):
            result, detail = score("/membomb", MEMORY_LIMIT, mode=mode)
            self.assertEqual(result, chaos.PASS, detail)
            self.assertIn("memory limit", detail)

    def test_timeout_on_membomb_still_passes(self):
        self.assertEqual(score("/membomb", TIMED_OUT)[0], chaos.PASS)

    def test_real_crash_on_membomb_is_crash(self):
        self.assertEqual(score("/membomb", GPU + VIEW_CRASH + DIED)[0], chaos.CRASH)

    def test_crash_line_beside_memory_limit_is_crash(self):
        self.assertEqual(score("/membomb", GPU + ENDING + VIEW_LIMIT + VIEW_CRASH + DIED)[0], chaos.CRASH)

    def test_assertion_beside_memory_limit_is_crash(self):
        for extra in ("VERIFY(m_ptr) failed\n", "ASSERTION FAILED: !is_null()\n", "Segmentation fault (core dumped)\n",
                      "AddressSanitizer: heap-use-after-free\n", "thread 'main' panicked at src/lib.rs:1\n"):
            out = GPU + NEAR + ENDING + extra + VIEW_LIMIT + DIED
            self.assertEqual(score("/membomb", out)[0], chaos.CRASH, extra)

    def test_limit_lines_alone_are_not_enough(self):
        self.assertEqual(score("/membomb", GPU + ENDING + DIED)[0], chaos.CRASH)
        self.assertEqual(score("/membomb", GPU + VIEW_LIMIT + DIED)[0], chaos.CRASH)
        self.assertEqual(score("/membomb", GPU + NEAR + VIEW_LIMIT + DIED)[0], chaos.CRASH)

    def test_shell_killed_by_signal_is_crash(self):
        self.assertEqual(score("/membomb", MEMORY_LIMIT, rc=-9)[0], chaos.CRASH)
        self.assertEqual(score("/membomb", MEMORY_LIMIT, rc=-11)[0], chaos.CRASH)

    def test_shell_hang_is_hang(self):
        self.assertEqual(score("/membomb", MEMORY_LIMIT, rc="TIMEOUT")[0], chaos.HANG)

    def test_other_error_result_is_crash(self):
        out = GPU + ENDING + VIEW_LIMIT + '{"ok":false,"error":"WebContent process crashed while reading"}\n'
        self.assertEqual(score("/membomb", out)[0], chaos.CRASH)

    def test_memory_limit_on_other_pages_is_crash(self):
        for path in ("/bigdom", "/deepdom", "/bigimg", "/storage-bomb"):
            self.assertEqual(score(path, MEMORY_LIMIT)[0], chaos.CRASH, path)

    def test_crash_elsewhere_unchanged(self):
        self.assertEqual(score("/deepdom", GPU + VIEW_CRASH + DIED)[0], chaos.CRASH)
        self.assertEqual(score("/bigdom", GPU + '{"ok":true,"status":true}\n', rc=0)[0], chaos.PASS)
        self.assertEqual(score("/bigdom", GPU, rc=0)[0], chaos.FAIL)

    def test_membomb_rows_exist(self):
        names = {c["name"] for c in chaos.CASES}
        self.assertIn("headless-read-membomb", names)
        self.assertIn("headless-snapshot-membomb", names)


class PostCaseCrashMarkerScan(unittest.TestCase):
    """Post-case crash-marker scan must catch markers even when --keep is false (RAV-464)."""

    def _run_with_log(self, log_line, *, keep=False, expected_crashes=False):
        with tempfile.TemporaryDirectory(prefix="chaos-marker-test-") as td:
            out_dir = os.path.join(td, "out")
            tmp_dir = os.path.join(td, "tmp")
            os.makedirs(os.path.join(out_dir, "logs"), exist_ok=True)
            os.makedirs(tmp_dir, exist_ok=True)
            fake_args = types.SimpleNamespace(
                out=out_dir, tmp=tmp_dir, keep=keep, bus=None, ravel=td,
            )
            created_roots = []

            def case_fn(ctx):
                if expected_crashes:
                    ctx.expected_crashes = True
                sb = ctx.sandbox()
                created_roots.append(sb.root)
                log_path = sb.p("shell-1.log")
                pr = chaos.Proc(
                    sb,
                    [sys.executable, "-c", "import sys; print(sys.argv[1], flush=True)", log_line],
                    log_path,
                )
                pr.label = "ravel-shell"
                ctx.procs.append(pr)
                pr.p.wait(timeout=10)
                return chaos.PASS, "case returned pass"

            case = {"name": "marker-scan-case", "group": "test", "timeout": 15, "fn": case_fn}
            with mock.patch.object(chaos, "ARGS", fake_args, create=True):
                status, detail, _ = chaos.run_case(case)

            root_still_exists = os.path.exists(created_roots[0])
            saved_log = os.path.join(out_dir, "logs", "marker-scan-case.shell-1.log")
            saved_exists = os.path.exists(saved_log)
            return status, detail, root_still_exists, saved_exists

    def test_crash_markers_caught_when_keep_is_false(self):
        markers = (
            "ASSERTION FAILED: !m_ptr.is_null()",
            "VERIFY(index < size()) failed",
            "Received SIGSEGV in renderer",
            "ERROR: AddressSanitizer: heap-use-after-free",
            "thread 'main' panicked at crates/raveld/src/main.rs:42",
        )
        for marker in markers:
            with self.subTest(marker=marker):
                status, detail, root_exists, saved_exists = self._run_with_log(marker, keep=False)
                self.assertFalse(root_exists, "sandbox root should be deleted when --keep is false")
                self.assertTrue(saved_exists, "process log should still be preserved in out/logs")
                self.assertEqual(status, chaos.CRASH, detail)
                self.assertIn("crash output in ravel-shell log:", detail)
                self.assertIn(marker[:40], detail)

    def test_expected_crashes_still_passes(self):
        status, _, root_exists, _ = self._run_with_log(
            "ASSERTION FAILED: intentional", keep=False, expected_crashes=True,
        )
        self.assertFalse(root_exists)
        self.assertEqual(status, chaos.PASS)

    def test_clean_log_passes_when_keep_is_false(self):
        status, _, root_exists, _ = self._run_with_log("normal startup message", keep=False)
        self.assertFalse(root_exists)
        self.assertEqual(status, chaos.PASS)


if __name__ == "__main__":
    unittest.main(verbosity=1)
