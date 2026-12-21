#!/usr/bin/env python3
"""Offline checks for how scripts/chaos/chaos.py scores the headless hostile-page rows (RAV-59).

The engine's memory limit ending /membomb is the right outcome and scores PASS; a real renderer
crash on the same page, or the memory limit on any other page, still scores CRASH.

    python3 scripts/chaos/test_chaos_scoring.py
"""

import os
import sys
import unittest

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


if __name__ == "__main__":
    unittest.main(verbosity=1)
