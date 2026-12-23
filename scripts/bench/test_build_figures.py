#!/usr/bin/env python3
"""Tests for the build figures (RAV-307): verdicts, counting and the table. No browser, no cloud.

    python3 scripts/bench/test_build_figures.py
"""

from __future__ import annotations

import copy
import fcntl
import os
import random
import re
import shutil
import subprocess
import tempfile
import time
import types
import unittest
from pathlib import Path

import build_figures as bf
import build_figures_pages as pages

HERE = Path(__file__).resolve().parent


def session(opened: float, settled: float, unloaded: float, idle: float) -> dict:
    return {"idle_cpu_pct": idle,
            "opened": {"mb": opened, "tabs": {"active": 1, "awake": 19}},
            "settled": {"mb": settled, "tabs": {"active": 1, "frozen": 19}},
            "unloaded": {"mb": unloaded, "tabs": {"active": 1, "unloaded": 19}}}


def results(slower: float = 1.0) -> dict:
    """Two equal builds, or a new one that is this much slower and heavier."""
    def part(k: float, version: str) -> tuple[list, list]:
        ravel = {"version": version, "commit": "abc1234", "ladybird_version": "0-unstable-2026-12-22", "ladybird_library": "x"}
        wobble = [0.99, 1.0, 1.01, 0.995, 1.005]
        speed = [{"speedometer": 10 / k * w, "start_ms": 900 * k * w, "new_tab_ms": 7 * k * w, "ravel": ravel} for w in wobble * 2]
        return speed, [session(1700 * k * w, 1300 * k * w, 400 * k * w, 0.1 * k * w) for w in wobble]

    (ns, nm), (os_, om) = part(slower, "0.1.0-nightly.2"), part(1.0, "0.1.0-nightly.1")
    return {"speed": {"runs": {"new": ns, "old": os_}, "stores": {"new": "/n", "old": "/o"}, "repeated": []},
            "memory": {"runs": {"new": nm, "old": om}, "other_builds_meanwhile": []}}


class Verdicts(unittest.TestCase):
    def test_rank_test_matches_known_values(self):
        self.assertAlmostEqual(bf.rank_p([1, 2, 3, 4, 5], [6, 7, 8, 9, 10]), 2 / 252)
        self.assertEqual(bf.rank_p([1, 1, 1, 1, 1], [1, 1, 1, 1, 1]), 1.0)

    def test_better_and_worse_follow_the_direction(self):
        low, high = [100, 101, 99, 100, 102], [120, 121, 119, 120, 122]
        self.assertEqual(bf.judge(high, low, True, 2, 0)["verdict"], "better")
        self.assertEqual(bf.judge(low, high, True, 2, 0)["verdict"], "worse")
        self.assertEqual(bf.judge(high, low, False, 2, 0)["verdict"], "worse")
        self.assertEqual(bf.judge(low, high, False, 2, 0)["verdict"], "better")

    def test_small_or_noisy_changes_do_not_count(self):
        self.assertEqual(bf.judge([101, 101, 101, 101, 101], [100] * 5, False, 2, 0)["verdict"], "about the same")  # 1%
        self.assertEqual(bf.judge([7.5] * 5, [6.0] * 5, False, 2, 2.0)["verdict"], "about the same")  # 25%, but 1.5 ms
        self.assertEqual(bf.judge([110, 118, 126, 111, 130], [100, 108, 90, 109, 95], False, 2, 0)["verdict"], "about the same")

    def test_one_odd_run_does_not_hide_a_loss(self):
        old, new = [100 + i % 3 for i in range(10)], [120 + i % 3 for i in range(9)] + [300]
        self.assertEqual(bf.judge(new, old, False, 2, 0)["verdict"], "worse")

    def test_equal_builds_are_rarely_called_different(self):
        rnd = random.Random(307)
        wrong = sum(bf.judge([rnd.gauss(100, 3) for _ in range(5)], [rnd.gauss(100, 3) for _ in range(5)], False, 2, 0)["verdict"]
                    != "about the same" for _ in range(2000))
        self.assertLess(wrong / 2000, 0.01)


class Counting(unittest.TestCase):
    def test_program_files_count_and_shared_memory_does_not(self):
        smaps = "\n".join([
            "7f00-7f10 r-xp 00001000 fe:01 42 /nix/store/x/lib.so", "Rss: 100 kB", "Anonymous: 20 kB",
            "7f10-7f20 r-xp 00001000 fe:01 42 /nix/store/x/lib.so", "Rss: 5 kB", "Anonymous: 0 kB",
            "7f20-7f30 rw-s 00000000 00:05 7 /memfd:pictures (deleted)", "Rss: 900 kB", "Anonymous: 0 kB",
            "7f30-7f40 rw-p 00000000 00:00 0 [heap]", "Rss: 700 kB", "Anonymous: 700 kB"])
        self.assertEqual(bf.mapped_files(smaps), {("fe:01", "42", "00001000"): 85})

    def test_new_tab_ends_at_the_frame_after_the_focus(self):
        log = "\n".join(["@ 9.900 activeFocusItem 0x1 -> QQuickItem(0x2, \"startPageSearchInput\")", "@ 9.950 Frame rendered",
                         "@ 10.002 Frame rendered", "@ 10.004 activeFocusItem 0x1 -> QQuickItem(0x2, \"startPageSearchInput\")",
                         "@ 10.009 Frame rendered"])
        self.assertAlmostEqual(bf.ready_to_type_ms(log, 10.0), 9.0, places=3)
        self.assertIsNone(bf.ready_to_type_ms(log, 10.005))

    def test_turns_alternate(self):
        self.assertEqual([bf.order(i)[0] for i in range(4)], ["new", "old", "new", "old"])


class Watching(unittest.TestCase):
    def test_only_a_process_seen_twice_is_a_disturbance(self):
        looks = [["7 python3 (ours, just starting)", "9 ninja"], ["9 ninja"], []]
        w = bf.Watch.__new__(bf.Watch)
        w.seen, w.stop = set(), types.SimpleNamespace(wait=lambda _s: not looks)
        w.now = lambda: looks.pop(0)
        w._run()
        self.assertEqual(w.take(), ["ninja"])
        self.assertEqual(w.take(), [])


class Report(unittest.TestCase):
    def test_same_builds(self):
        out, md = bf.report(results())
        self.assertEqual({f["verdict"] for f in out["figures"].values()}, {"about the same"})
        self.assertEqual(md.count("| about the same |"), len(bf.FIGURES))

    def test_a_slower_build_loses_every_row(self):
        out, md = bf.report(results(1.5))
        self.assertEqual(md.count("| worse |"), len(bf.FIGURES), md)
        self.assertNotIn("| better |", md)
        self.assertEqual(out["builds"]["new"]["commit"], "abc1234")

    def test_it_says_what_the_figures_are_not(self):
        doc = results()
        doc["speed"]["repeated"] = [{"turn": 3, "why": "a build"}]
        md = bf.report(copy.deepcopy(doc))[1]
        for words in ("without a graphics card", "never put them next to other browsers", "19 unloaded in this build",
                      "1 speed turn was disturbed or failed"):
            self.assertIn(words, md)


class Pages(unittest.TestCase):
    def test_twenty_pages_that_never_change(self):
        self.assertEqual(pages.COUNT, 20)
        self.assertEqual({pages.kind_of(n) for n in range(1, 21)}, {"article", "pictures", "feed", "app"})
        self.assertEqual(pages.files_of(2), pages.files_of(2))


class Command(unittest.TestCase):
    SH = str(HERE / "build-figures.sh")

    def test_arguments(self):
        for args in ([], ["--new", "HEAD"], ["--new", "HEAD", "--old", "HEAD", "--out", "/nonexistent/x", "--memory-runs", "3"],
                     ["--new", "no-such-commit", "--old", "HEAD", "--out", "/nonexistent/x"]):
            self.assertEqual(subprocess.run(["bash", self.SH, *args], capture_output=True, check=False).returncode, 2, args)

    def test_the_files_sent_to_the_vm_are_enough(self):
        sent = re.search(r"^SENT=\((.*)\)$", Path(self.SH).read_text(), re.M).group(1).split()
        with tempfile.TemporaryDirectory() as t:
            for f in sent:
                (Path(t) / f).parent.mkdir(exist_ok=True)
                shutil.copy(HERE / f, Path(t) / f)
            for args in (["build_figures.py", "speed", "--help"], ["speedometer.py", "run", "--help"]):
                r = subprocess.run(["python3", *args], cwd=t, capture_output=True, text=True, check=False)
                self.assertEqual(r.returncode, 0, r.stderr)

    def test_a_full_test_goes_first(self):
        """While a cloud test is registered, the lock is left alone and the VM isn't touched."""
        with tempfile.TemporaryDirectory() as t:
            tmp = Path(t)
            (tmp / "active").mkdir()
            (tmp / "key").touch()
            (tmp / "gcloud").write_text(f"#!/bin/sh\necho used >> {tmp}/gcloud.log\nexit 1\n")
            (tmp / "gcloud").chmod(0o755)
            (tmp / "git").write_text(f"#!/bin/sh\necho {'a' * 40}\n")  # the cloud test runs without git or history
            (tmp / "git").chmod(0o755)
            (tmp / "active" / str(os.getpid())).write_text("ravel-cloud-test HEAD 1\n")
            env = dict(os.environ, PATH=f"{tmp}:{os.environ['PATH']}", RUNIC_CLOUD_ACTIVE=str(tmp / "active"), RAVEL_CLOUD_LOCK=str(tmp / "lock"), RUNIC_CLOUD_KEY=str(tmp / "key"),
                       RUNIC_GCLOUD=str(tmp / "gcloud"), RUNIC_CLOUD_VM="none", RUNIC_CLOUD_PROJECT="none", RUNIC_CLOUD_ZONE="none",
                       RUNIC_CLOUD_USER="none", RUNIC_CLOUD_KEEP="1")
            with open(tmp / "err", "wb") as err:
                p = subprocess.Popen(["bash", self.SH, "--new", "HEAD", "--old", "HEAD", "--out", str(tmp / "out")], env=env, stderr=err,
                                     start_new_session=True)
                try:
                    end = time.monotonic() + 15
                    while "goes first" not in (tmp / "err").read_text() and time.monotonic() < end:
                        time.sleep(0.1)
                    time.sleep(0.5)
                    self.assertIn("goes first", (tmp / "err").read_text())
                    with open(tmp / "lock", "wb") as f:
                        fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)  # raises if the script holds it
                    self.assertFalse((tmp / "gcloud.log").exists())
                finally:
                    os.killpg(p.pid, 15)
                    p.wait(10)


if __name__ == "__main__":
    unittest.main(verbosity=2)
