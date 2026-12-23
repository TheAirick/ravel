#!/usr/bin/env python3
"""Offline checks of report.py's figures: which samples they come from, and what counts as level.

  ~/.cache/ravel/tab-showcase/normal-day-tools/py/bin/python3 scripts/bench/tab-showcase/test_report.py
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import report


def sample(t, pss_gb, swap_gb=0.0, phase="open"):
    return {"run_s": str(t), "phase": phase, "pss_mb": str(pss_gb * 1024), "swap_pss_mb": str(swap_gb * 1024)}


def browser(**kw):
    return {"ok": True, "total_rest_gb": 1.0, "pss_last_gb": 1.0, "wakes": 10, **kw}


class FiguresTest(unittest.TestCase):
    def test_ram_and_swap_of_the_peak_are_of_the_same_moment(self):
        with tempfile.TemporaryDirectory() as t:
            d = {"dir": Path(t), "results": {}, "wakes": [], "opened": [], "events": [],
                 "samples": [sample(30, 9, 1), sample(60, 6, 6.5), sample(90, 3, 0)]}
            s = report.summarise({"ravel": d})["ravel"]
        self.assertEqual((s["peak_total_gb"], s["peak_pss_gb"]), (12.5, 6.0))

    def test_memory_at_a_moment_lies_between_the_samples_around_it(self):
        xs = [sample(290, 10), sample(310, 12, 2)]
        self.assertEqual(report.total_gb_at(xs, 300), 12.0)
        self.assertIsNone(report.total_gb_at(xs, 400))

    def test_the_harness_own_page_is_left_out_of_chromium_kin_only(self):
        xs = [sample(0, 12), sample(30, 12), sample(31, 14.5), sample(60, 12)]
        for b, n in (("chromium", 3), ("helium", 3), ("ravel", 4), ("firefox", 4)):
            self.assertEqual(len(report.own_samples(b, xs)), n, b)

    def test_up_to_ten_percent_is_level(self):
        s = {"ravel": browser(peak_total_gb=11.57, early_gb=11.4), "chromium": browser(peak_total_gb=12.65, early_gb=4.9)}
        wins, losses, level = report.verdict(s)
        self.assertIn("peak memory (with Chromium)", level)
        self.assertTrue(any(x.startswith("memory 5 min") for x in losses))
        s["chromium"]["peak_total_gb"] = 13.0
        self.assertIn("peak memory", report.verdict(s)[0])

    def test_ram_is_named_beside_the_total_only_when_something_was_swapped(self):
        s = {"ravel": browser(total_rest_gb=0.6, pss_last_gb=0.6), "chromium": browser(total_rest_gb=2.0, pss_last_gb=2.0)}
        self.assertNotIn("memory in RAM at rest", report.verdict(s)[0])
        s["ravel"] |= {"total_rest_gb": 2.7, "pss_last_gb": 1.1}
        self.assertIn("memory in RAM at rest", report.verdict(s)[0])

    def test_wake_times_on_the_tabs_chromium_had_discarded(self):
        def d(states, ms):
            return {"results": {}, "wakes": [{"key": k, "url": k, "state_before": st, "first_content_ms": m, "settled_ms": m * 2}
                                             for k, st, m in zip("abc", states, ms)]}
        chromium = d(("unloaded", "awake", "unloaded"), (100, 1, 200))
        chromium["results"] = {"chrome_discards_table": [["x"]]}
        got = report.same_tabs_wake({"ravel": d(("unloaded",) * 3, (300, 900, 500)), "chromium": chromium})
        self.assertEqual(got, {"ravel": (2, 400, 800), "chromium": (2, 150, 300)})


if __name__ == "__main__":
    unittest.main(verbosity=2)
