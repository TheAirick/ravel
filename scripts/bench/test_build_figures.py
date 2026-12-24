#!/usr/bin/env python3
"""Tests for the build figures (RAV-307): verdicts, counting and the table. No browser, no cloud.

    python3 scripts/bench/test_build_figures.py
"""

from __future__ import annotations

import copy
import fcntl
import io
import json
import os
import random
import re
import resource
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import types
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

import build_figures as bf
import build_figures_pages as pages

resource.setrlimit(resource.RLIMIT_CORE, (0, 0))  # the crashes made here on purpose leave no core dumps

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
            "memory": {"runs": {"new": nm, "old": om}, "stores": {"new": "/n", "old": "/o"}, "other_builds_meanwhile": []}}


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
        doc["speed"]["repeated"] = [{"turn": 3, "build": "", "crashed": False, "why": "a build"}]
        md = bf.report(copy.deepcopy(doc))[1]
        for words in ("without a graphics card", "never put them next to other browsers", "19 unloaded in this build",
                      "- 1 speed turn was disturbed by something else on the machine; that turn was measured again.\n"):
            self.assertIn(words, md)


    def test_it_says_what_about_the_same_can_hide(self):
        out, md = bf.report(results())
        for words in ("a real 5% loss there is missed about two times in three", "2 ms for a new tab", "0.05 points for processor use"):
            self.assertIn(words, md)
        self.assertEqual([f["can_miss_a_loss_under"] for f in out["figures"].values()],
                         ["3%", "5%", "2.2 ms (31%)", "4%", "4%", "10%", "0.07 points (70%)"])
        self.assertNotIn("differed more than usual", md)
        doc = results()
        for i, x in enumerate(doc["speed"]["runs"]["old"]):
            x["start_ms"] += 60 * (i % 2)
        self.assertRegex(bf.report(doc)[1], r"- \"Start until the window[^\"]*\" differed more than usual from run to run: a loss smaller than \d+ ms can't")

    def test_a_builds_own_failures_are_named(self):
        doc = results()
        doc["speed"]["repeated"] = ([{"turn": 2, "build": "new", "crashed": True, "why": "x"}] * 3 + [{"turn": 4, "build": "new", "crashed": False, "why": "x"}]
                                    + [{"turn": 5, "build": "old", "crashed": True, "why": "x"}, {"turn": 6, "build": "", "crashed": False, "why": "x"}])
        md = bf.report(doc)[1]
        self.assertIn("- This build crashed in 3 speed turns and failed in 1 speed turn; those turns were measured again.\n"
                      "- The last build crashed in 1 speed turn; that turn was measured again.\n"
                      "- 1 speed turn was disturbed by something else on the machine; that turn was measured again.\n", md)
        # The results of Dec 23, 2026 name the build only at the start of the reason.
        doc["speed"]["repeated"] = [{"turn": 0, "why": "new: Ravel did not come up"}, {"turn": 0, "why": "python3 (benchmark)"}]
        self.assertIn("- This build failed in 1 speed turn; that turn was measured again.\n- 1 speed turn was disturbed", bf.report(doc)[1])

    def test_tabs_unloaded_too_early_give_no_verdict(self):
        doc = results(1.5)
        doc["memory"]["runs"]["new"][0]["settled"]["tabs"] = {"active": 1, "frozen": 9, "unloaded": 10}
        out, md = bf.report(doc)
        self.assertEqual(out["figures"]["mem_settled_mb"]["verdict"], "can't tell")
        self.assertIn("0 to 10 tabs had already unloaded in this build and 0 in the last", md)

    def website(self, doc: dict, cut_off: int = 0) -> tuple[dict, str]:
        """The website's entry and the table, both read back from the files that report writes."""
        with tempfile.TemporaryDirectory() as t, redirect_stdout(io.StringIO()):
            for k in ("speed", "memory"):
                (Path(t) / f"{k}.json").write_text(json.dumps(doc[k]))
            bf.cmd_report(types.SimpleNamespace(dir=Path(t), new="", old="", cut_off=cut_off))
            (entry,) = json.loads((Path(t) / "website.json").read_text()).values()
            return entry, (Path(t) / "build-figures.md").read_text()

    def test_every_warning_reaches_the_website(self):
        def turns(d):
            d["speed"]["repeated"] = [{"turn": 2, "build": "new", "crashed": True, "why": "x"}, {"turn": 3, "build": "old", "crashed": False, "why": "x"},
                                      {"turn": 4, "build": "", "crashed": False, "why": "x"}]

        def uneven(d):
            for i, x in enumerate(d["speed"]["runs"]["old"]):
                x["start_ms"] += 60 * (i % 2)

        def tabs(when, states):
            return lambda d: d["memory"]["runs"]["new"][0][when].update(tabs=states)

        def other(d):
            d["memory"]["other_builds_meanwhile"] = ["cargo"]

        early = tabs("settled", {"active": 1, "frozen": 9, "unloaded": 10})
        cases = {  # what happened: (how, how often a part was cut off, the words of each warning)
            "nothing": (lambda d: None, 0, []),
            "turns": (turns, 0, ["This build crashed in 1 speed turn;", "The last build failed in 1 speed turn;", "1 speed turn was disturbed by something else"]),
            "cut off": (lambda d: None, 1, ["The cloud machine went away during the measurement;"]),
            "another build": (other, 0, ["Another project was building on the machine"]),
            "uneven runs": (uneven, 0, ["\"Start until the window shows its page and answers\" differed more than usual"]),
            "unloaded early": (early, 0, ["\"Memory, 20 tabs settled, before unloading\" can't be compared: before that moment, 0 to 10 tabs"]),
            "awake": (tabs("settled", {"active": 1, "awake": 19}), 0, ["0 to 19 of 20 were frozen in this build and 19 in the last"]),
            "never unloaded": (tabs("unloaded", {"active": 1, "frozen": 19}), 0, ["0 to 19 of 20 in this build and 19 in the last"]),
            "all": (lambda d: (turns(d), other(d), uneven(d), early(d)), 2,
                    ["This build crashed", "The last build failed", "1 speed turn was", "The cloud machine", "Another project", "can't be compared", "differed more"]),
        }
        for what, (change, cut_off, words) in cases.items():
            with self.subTest(what):
                doc = results()
                change(doc)
                entry, md = self.website(doc, cut_off)
                self.assertEqual(len(entry["warnings"]), len(words), entry["warnings"])
                for said, w in zip(entry["warnings"], words):
                    self.assertIn(w, said)
                    self.assertTrue(said.endswith("."))
                # The table has the same ones, and no others.
                self.assertEqual([line[2:] for line in md.splitlines() if line.startswith("- ")], entry["warnings"])
                # A row is only ever missing when a warning names it.
                gone = {name for _, name, *_ in bf.FIGURES} - {x["what"] for x in entry["rows"]}
                self.assertEqual(gone, {"Memory, 20 tabs settled, before unloading"} if what in ("unloaded early", "all") else set())
                for name in gone:
                    self.assertTrue(any(name in w for w in entry["warnings"]))

    def test_no_row_disappears_without_a_word(self):
        out = bf.report(results())[0]
        out["figures"]["start_ms"]["verdict"] = "can't tell"
        with self.assertRaisesRegex(SystemExit, "Start until .* has no verdict, and no warning says why"):
            bf.website_entry(out)

    def test_the_website_gets_our_verdicts(self):
        for slower, verdict in ((1.0, "about the same"), (1.5, "worse"), (0.5, "better")):
            entry, md = self.website(results(slower))
            table = {c[1].strip(): c[5].strip() for c in (line.split("|") for line in md.splitlines()) if len(c) == 8}
            self.assertEqual(len(entry["rows"]), len(bf.FIGURES))
            for row in entry["rows"]:
                self.assertEqual(row["verdict"], table[row["what"]])
                self.assertEqual(row["better"], "higher" if "higher is better" in row["what"] else "lower")
            self.assertLessEqual(sum(x["verdict"] != verdict for x in entry["rows"]), 1, entry)  # (0.05 points is a lot for idle use)

    def test_results_of_other_builds_are_refused(self):
        doc = results()
        doc["memory"]["stores"] = {"new": "/other", "old": "/o"}
        with self.assertRaisesRegex(SystemExit, "different builds"):
            bf.report(doc)
        with self.assertRaisesRegex(SystemExit, "the new build should be fff"):
            bf.report(results(), {"new": "f" * 40, "old": "abc1234" + "0" * 33})
        bf.report(results(), {"new": "abc1234" + "0" * 33, "old": "abc1234" + "0" * 33})
        doc = results()
        doc["speed"]["runs"]["old"][3] = {**doc["speed"]["runs"]["old"][3], "ravel": {**NEW_RAVEL}}
        with self.assertRaisesRegex(SystemExit, "the old build are not all of the same Ravel"):
            bf.report(doc)


NEW_RAVEL = {"version": "0.1.0-nightly.21", "commit": "aaaaaaa", "ladybird_version": "0-unstable-2026-12-30", "ladybird_library": "n"}
OLD_RAVEL = {"version": "0.1.0-nightly.20", "commit": "bbbbbbb", "ladybird_version": "0-unstable-2026-12-29", "ladybird_library": "o"}
RAW = {  # two different builds: the new one is faster to start and slower on pages, and uses more memory after unloading
    "new": {"ravel": NEW_RAVEL, "speedometer": 9.0, "start_ms": 800.0, "new_tab_ms": 7.0, "mb": (1500.0, 1400.0, 500.0), "idle": 0.30},
    "old": {"ravel": OLD_RAVEL, "speedometer": 10.0, "start_ms": 1000.0, "new_tab_ms": 6.0, "mb": (1510.0, 1700.0, 400.0), "idle": 0.10}}
TABLE = """\
This build: Ravel 0.1.0-nightly.21 (aaaaaaa), Ladybird of 2026-12-30

Last build: Ravel 0.1.0-nightly.20 (bbbbbbb), Ladybird of 2026-12-29

| Figure | This build | Last build | Change | Verdict | Can miss a loss under |
| --- | --- | --- | --- | --- | --- |
| Page speed (Speedometer 3.1, higher is better) | 9.04 (9.00 to 9.09) | 10.04 (10.00 to 10.09) | -10.0% | worse | 3% |
| Start until the window shows its page and answers | 804 ms (800 to 809) | 1004 ms (1000 to 1009) | -19.9% | better | 5% |
| New tab until you can type in it | 7.0 ms (7.0 to 7.0) | 6.0 ms (6.0 to 6.0) | +16.7% | about the same | 2.2 ms (37%) |
| Memory, 20 tabs just opened | 1502 MB (1500 to 1504) | 1512 MB (1510 to 1514) | -0.7% | about the same | 4% |
| Memory, 20 tabs settled, before unloading | 1402 MB (1400 to 1404) | 1702 MB (1700 to 1704) | -17.6% | better | 4% |
| Memory, after background tabs unloaded | 502 MB (500 to 504) | 402 MB (400 to 404) | +24.9% | worse | 10% |
| Processor use, 20 tabs left alone (% of one core) | 0.30% (0.30 to 0.30) | 0.10% (0.10 to 0.10) | +200.0% | worse | 0.07 points (70%) |

"""


def raw_speed(b: str, i: int) -> dict:
    x = RAW[b]
    return {"speedometer": round(x["speedometer"] + i / 100, 3), "start_ms": x["start_ms"] + i, "new_tab_ms": x["new_tab_ms"], "ravel": x["ravel"]}


def raw_session(b: str, i: int) -> dict:
    opened, settled, unloaded = RAW[b]["mb"]
    return session(opened + i, settled + i, unloaded + i, RAW[b]["idle"])


class FromRawToTable(unittest.TestCase):
    """The whole way, with two builds that differ in every row: swapping the columns anywhere on it must fail."""

    def test_each_result_goes_to_its_own_build(self):
        stores = {"new": "/store/new", "old": "/store/old"}
        which = {v: k for k, v in stores.items()}
        seen: dict[str, int] = {"new": -1, "old": -1}  # the warm-up turn is number -1

        def speedometer(store, _work):
            b = which[store]
            seen[b] += 1
            x = raw_speed(b, max(0, seen[b] - 1))
            return {"speedometer": x["speedometer"], "ravel": x["ravel"], "disturbed_by": []}

        def start(_site, store, _work, name):
            self.assertTrue(name.startswith(which[store]))
            x = raw_speed(which[store], max(0, seen[which[store]] - 1))
            return {"start_ms": x["start_ms"], "new_tab_ms": x["new_tab_ms"]}

        class FakeSession(threading.Thread):
            def __init__(self, _site, store, build, pair, _cpus, _work, _start, _all, _quiet):
                super().__init__()
                self.build, self.pair, self.error = build, pair, ""
                self.out = {k: v if k == "idle_cpu_pct" else {**v, "after_s": 1} for k, v in raw_session(which[store], pair).items()}
                self.d = types.SimpleNamespace(unit="none", work="/nonexistent/x")

            def run(self):
                pass

        with tempfile.TemporaryDirectory() as t, redirect_stdout(io.StringIO()), quiet_machine(), \
                mock.patch.object(bf, "speedometer_run", speedometer), mock.patch.object(bf, "start_run", start), \
                mock.patch.object(bf, "Session", FakeSession), mock.patch.object(bf, "allow_swap"), mock.patch.object(bf.drivers, "stop_scope"):
            a = types.SimpleNamespace(runs=10, work=Path(t))
            (Path(t) / "speed.json").write_text(json.dumps({"stores": stores, **bf.cmd_speed(a, stores)}))
            a.runs = 5
            (Path(t) / "memory.json").write_text(json.dumps({"stores": stores, **bf.cmd_memory(a, stores)}))
            bf.cmd_report(types.SimpleNamespace(dir=Path(t), new="a" * 40, old="b" * 40, cut_off=0))
            self.assertEqual((Path(t) / "build-figures.md").read_text()[:len(TABLE)], TABLE)
            out = json.loads((Path(t) / "build-figures.json").read_text())
            site = json.loads((Path(t) / "website.json").read_text())
        self.assertEqual((out["builds"]["new"]["commit"], out["builds"]["new"]["store_path"]), ("aaaaaaa", "/store/new"))
        self.assertEqual((out["builds"]["old"]["commit"], out["builds"]["old"]["store_path"]), ("bbbbbbb", "/store/old"))
        self.assertEqual(out["figures"]["start_ms"]["difference"], -200)
        self.assertEqual(list(site), [out["builds"]["new"]["version"]])
        entry = site[out["builds"]["new"]["version"]]
        self.assertEqual(entry["against"], out["builds"]["old"]["version"])
        self.assertEqual([r["what"] for r in entry["rows"]], [name for _, name, *_ in bf.FIGURES])
        self.assertEqual([x["verdict"] for x in entry["rows"]], [line.split("|")[5].strip() for line in TABLE.splitlines() if line.count("|") == 7][2:])
        for row, (key, *_) in zip(entry["rows"], bf.FIGURES):
            f = out["figures"][key]
            for side, b in (("before", "old"), ("after", "new")):
                self.assertAlmostEqual(float(re.match(r"[\d.]+", row[side]["value"]).group()), f[b]["median"], delta=0.5, msg=f"{key} {side}")
                self.assertEqual(row[side]["runs"], f[b]["runs"])


def quiet_machine():
    """cmd_speed and cmd_memory without the machine around them: no waiting, no test pages, no look at other builds."""
    class NoWatch:
        now = staticmethod(list)
        take = staticmethod(list)

    return mock.patch.multiple(bf, Watch=NoWatch, pages=types.SimpleNamespace(Site=mock.Mock, COUNT=20, url_of=pages.url_of),
                               os=mock.Mock(wraps=os, sched_setaffinity=mock.Mock(), environ=os.environ),
                               time=mock.Mock(wraps=time, sleep=lambda s: time.sleep(min(s, 0.01))))


class Crashes(unittest.TestCase):
    """A Ravel that is gone, or that can't be read, must fail the run: nothing is less memory than none."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.work = Path(self.tmp.name)

    def session(self, at: dict) -> "bf.Session":
        """The real Session on a stand-in Ravel (a sleeping process) and a clock that needs no waiting.
        at: what happens to it, by seconds since its tabs were opened."""
        test = self
        clock = types.SimpleNamespace(now=1000.0)

        class StandIn(bf.Ravel):
            def __init__(self, _store, work, name):  # noqa: super().__init__ would write a profile
                self.work, self.unit, self.sid, self.label = work, name, name, name
                self.sb, self.log_path = work / "sb", test.work / "ravel.log"
                (self.sb / "data" / "ravel").mkdir(parents=True)
                (self.sb / "data" / "ravel" / "crash-log.json").write_text('{"version":1,"crashes":[]}')
                self.log_path.write_text("")
                self.proc, self.opened_at, self.tabs = None, None, 20

            def launch(self, _cpus, **_kw):
                self.proc = test.process("pass")

            def wait_answer(self, timeout=60.0):
                return clock.now

            def _find_shell_pid(self):
                return self.proc.pid

            def activate(self, tab):
                if tab == "1":
                    self.opened_at = clock.now

            def tab_states(self):
                if not self.alive():
                    raise ConnectionRefusedError(111, "Connection refused")
                past = clock.now - self.opened_at
                rest = "unloaded" if past > 900 else "frozen" if past > 130 else "awake"
                return {str(n): "active" if n == 1 else rest for n in range(1, self.tabs + 1)}

        class StandInCounter(bf.Counter):
            def family(self):
                return [self.d.proc.pid] if self.d.alive() else []

            def cpu_usage(self):
                return {str(bf.drivers.scope_path(self.d.unit)): int(clock.now * 1000)}

        def sleep(s):
            clock.now += s
            for when in [w for w in at if d.opened_at and clock.now - d.opened_at >= w]:
                at.pop(when)(d)

        site = types.SimpleNamespace(wait_ready=lambda *_a: (clock.now, '{"pics": 2, "of": 2}'))
        with mock.patch.object(bf, "Ravel", StandIn):
            s = bf.Session(site, "/store", "new", 0, "0", self.work, 0.0, threading.Barrier(1), threading.Barrier(1))
        d = s.d
        with mock.patch.object(bf, "Counter", StandInCounter), \
                mock.patch.object(bf, "time", types.SimpleNamespace(monotonic=lambda: clock.now, sleep=sleep)):
            s.run()
        return s

    @staticmethod
    def die(d) -> None:
        d.proc.send_signal(signal.SIGSEGV)
        d.proc.wait()

    def test_a_whole_session_is_counted(self):
        s = self.session({})
        self.assertEqual(s.error, "")
        self.assertEqual(s.out["unloaded"]["tabs"], {"active": 1, "unloaded": 19})
        self.assertGreater(s.out["unloaded"]["mb"], 0)

    def test_a_crash_just_after_the_last_tab_unloaded_fails(self):
        s = self.session({915: self.die})
        self.assertRegex(s.error, r"the new build, session 1: .*Ravel crashed \(SIGSEGV\)")
        self.assertNotIn("unloaded", s.out)

    def test_a_crash_at_any_other_time_fails(self):
        for when in (10, 100, 300, 700):
            with self.subTest(when):
                self.assertRegex(self.session({when: self.die}).error, r"Ravel crashed \(SIGSEGV\)")
                self.tmp.cleanup()
                self.work.mkdir()

    def test_a_ravel_that_cannot_start_says_why(self):
        with mock.patch.object(bf.Ravel, "prepare"), mock.patch.object(bf.Ravel, "launch", side_effect=FileNotFoundError("no such program")), \
                self.assertRaisesRegex(FileNotFoundError, "no such program"):
            bf.start_run(mock.Mock(), "/store/x", self.work / "start", "new-start-1")

    def test_ending_quietly_fails_too(self):
        def end(d):
            d.proc.kill()
            d.proc.wait()
            d.proc.returncode = 0

        self.assertIn("Ravel ended by itself", self.session({915: end}).error)

    def test_a_crashed_page_or_a_missing_tab_fails(self):
        def page(d):
            (d.sb / "data" / "ravel" / "crash-log.json").write_text('{"version":1,"crashes":[{"reason":"SIGSEGV"}]}')

        self.assertIn("a page crashed in Ravel", self.session({915: page}).error)
        self.tmp.cleanup()
        self.work.mkdir()
        self.assertIn("19 tabs instead of 20", self.session({915: lambda d: setattr(d, "tabs", 19)}).error)

    def test_a_session_that_failed_gives_no_result(self):
        class Failing(threading.Thread):
            def __init__(self, _site, _store, build, pair, *_a):
                super().__init__()
                self.build, self.pair, self.error, self.out = build, pair, "", {"idle_cpu_pct": 0, **{k: {"mb": 0, "tabs": {}, "after_s": 0} for k in ("opened", "settled", "unloaded")}}
                self.d = types.SimpleNamespace(unit="none", work="/nonexistent/x")

            def run(self):
                if self.build == "new" and self.pair == 4:
                    self.error = "the new build, session 5: Ravel crashed"

        with redirect_stdout(io.StringIO()), quiet_machine(), mock.patch.object(bf, "Session", Failing), mock.patch.object(bf, "allow_swap"), \
                mock.patch.object(bf.drivers, "stop_scope"), self.assertRaisesRegex(RuntimeError, "the new build, session 5: Ravel crashed"):
            bf.cmd_memory(types.SimpleNamespace(runs=5, work=self.work), {"new": "/n", "old": "/o"})

    def process(self, code: str) -> subprocess.Popen:
        """A Python process that has run this code and now waits."""
        p = subprocess.Popen([sys.executable, "-c", code + "; print('ready', flush=True); import time; time.sleep(60)"], stdout=subprocess.PIPE)
        self.addCleanup(p.stdout.close)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        p.stdout.readline()
        return p

    def count(self, code: str) -> dict:
        p = self.process(code)
        c = bf.Counter(types.SimpleNamespace(proc=p, shell_pid=p.pid))
        with mock.patch.object(c, "family", lambda: [p.pid]):
            return c.total_mb()

    def test_memory_is_counted(self):
        got = self.count("x = b'x' * 100_000_000")
        self.assertTrue(95 < got["mb"] < 140, got)
        self.assertEqual(got["processes"], 1)

    @unittest.skipIf(os.geteuid() == 0, "root can read everything")
    def test_memory_that_cannot_be_read_fails(self):
        with self.assertRaisesRegex(RuntimeError, "can't read the memory of process"):
            self.count("x = b'x' * 100_000_000; import ctypes; ctypes.CDLL(None).prctl(4, 0, 0, 0, 0)")  # PR_SET_DUMPABLE

    def test_own_shared_swapped_and_program_memory_add_up_and_an_ended_process_is_left_out(self):
        rollup = "Rss: 9 kB\nPss_Anon: 1024 kB\nPss_Shmem: 2048 kB\nSwapPss: 4096 kB\n"
        smaps = "7f00-7f10 r-xp 00001000 fe:01 42 /nix/store/x/lib.so\nRss: 8192 kB\nAnonymous: 0 kB\n"
        c = bf.Counter(types.SimpleNamespace())
        with mock.patch.object(c, "family", lambda: [1, 2, 3]), \
                mock.patch.object(bf, "proc_text", lambda p, name: None if p == 3 else rollup if name == "smaps_rollup" else smaps):
            self.assertEqual(c.total_mb(), {"mb": 22.0, "swap_mb": 8.0, "files_mb": 8.0, "processes": 2})  # the file counts once
        with mock.patch.object(c, "family", lambda: [1]), mock.patch.object(bf, "proc_text", lambda _p, _n: "Rss: 9 kB\n"), \
                self.assertRaisesRegex(RuntimeError, "Pss_Anon"):
            c.total_mb()

    def speed(self, new_ravel: str) -> str:
        """The error of a speed part whose new build is this shell script, and whose old build is fine."""
        store = self.work / "store" / "bin"
        store.mkdir(parents=True)
        (store / "ravel-shell").write_text("#!/bin/sh\n" + new_ravel + "\n")
        (store / "ravel-shell").chmod(0o755)
        (store / "raveld").write_text("#!/bin/sh\n")  # checks the settings file
        (store / "raveld").chmod(0o755)
        real, stores = bf.start_run, {"new": str(store.parent), "old": "/old"}

        def start(site, s, work, name):
            return real(site, s, work, name) if s == stores["new"] else {"start_ms": 1.0, "new_tab_ms": 1.0}

        with redirect_stdout(io.StringIO()), quiet_machine(), mock.patch.object(bf, "start_run", start), mock.patch.object(bf, "SPEED_CPUS", "0"), \
                mock.patch.object(bf, "speedometer_run", lambda _s, _w: {"speedometer": 1.0, "ravel": OLD_RAVEL, "disturbed_by": []}), \
                self.assertRaises(RuntimeError) as e:
            bf.cmd_speed(types.SimpleNamespace(runs=10, work=self.work / "w"), stores)
        return str(e.exception)

    def test_a_crash_in_the_speed_part_names_the_build(self):
        said = self.speed("echo half a word; kill -SEGV $$")
        self.assertIn("This build crashed in 7 speed turns.", said)
        self.assertRegex(said, r"the new build: Ravel crashed \(SIGSEGV\): half a word")
        self.assertNotIn("disturbed", said)

    def test_a_crash_during_speedometer_names_it_too(self):
        r = types.SimpleNamespace(returncode=1, stderr="run 1 ravel FAILED: browser exited early (code -11):\n")
        with mock.patch.object(bf.subprocess, "run", return_value=r), self.assertRaisesRegex(RuntimeError, r"^Ravel crashed \(SIGSEGV\) during Speedometer"):
            bf.speedometer_run("/store", self.work)
        r.stderr = "timed out after 120s"
        with mock.patch.object(bf.subprocess, "run", return_value=r), self.assertRaisesRegex(RuntimeError, "^Speedometer failed"):
            bf.speedometer_run("/store", self.work)


class PretendCloud(unittest.TestCase):
    """build-figures.sh from its arguments to the table, on a cloud machine that is only a folder here."""

    def run_it(self, fail: str = "", first: str = "", busy: str = "", built: str = "", until: str = "") -> tuple[int, Path, str]:
        """fail: a part that fails. first: what the first part meets: the machine goes away ("gone"), or another job takes
        the machine's run lock just before it ("taken"). busy: another job has that lock when it all begins, and
        ends once somebody waits for it ("ends") or never ("stays"). built: the commit that is really built. until: what
        the machine says about how long it stays up."""
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        tmp = Path(t.name)
        bench, vm, out = tmp / "repo" / "scripts" / "bench", tmp / "vm", tmp / "out"
        lock = vm / "ravel-cloud-test" / "run.lock"
        shutil.copytree(HERE, bench, ignore=shutil.ignore_patterns("__pycache__"))
        shutil.copytree(HERE.parent / "lib", bench.parent / "lib")
        (bench / "build_figures.py").rename(bench / "real_figures.py")
        raw = {k: {b: [f(b, i) for i in range(n)] for b in RAW} for k, f, n in (("speed", raw_speed, 10), ("memory", raw_session, 5))}
        # On the "cloud machine" it hands out known figures, by the program it is told to measure; here it is the real one.
        (bench / "build_figures.py").write_text(f"""import json, runpy, sys
from pathlib import Path
part, a = sys.argv[1], dict(zip(sys.argv[2::2], sys.argv[3::2]))
if part == "report":
    runpy.run_path(str(Path(__file__).with_name("real_figures.py")), run_name="__main__")
print("measuring", part)
import fcntl
try:
    fcntl.flock(open("../../ravel-cloud-test/run.lock", "a"), fcntl.LOCK_EX | fcntl.LOCK_NB)
    sys.exit("anyone could take the run lock during the measurement")
except BlockingIOError:
    pass
raw = json.loads({json.dumps(raw)!r})[part]
which = lambda store: "new" if store.startswith("/nix/store/aaaa") else "old"
Path(a["--out"]).mkdir(exist_ok=True)
Path(a["--out"], part + ".json").write_text(json.dumps({{"stores": {{b: a["--" + b] for b in ("new", "old")}},
    "runs": {{b: raw[which(a["--" + b])] for b in ("new", "old")}}, "repeated": [], "other_builds_meanwhile": []}}))
if part == {fail!r}:
    print("the new build, session 1: Ravel crashed")
    sys.exit(1)
""")
        fakes = {
            "git": """case "$*" in *rev-parse*NEW*) printf 'a%.0s' $(seq 40) ;; *rev-parse*OLD*) printf 'b%.0s' $(seq 40) ;;
*"worktree add"*) mkdir -p "$6"; echo "$7" > "$6/commit" ;; *"worktree remove"*) rm -rf "$6" ;; esac""",
            "gcloud": f"""case "$*" in *natIP*) echo 192.0.2.1 ;; *csv*) echo "{until or '$(date -Is),14400'}" ;; *status*) echo RUNNING ;; esac""",
            "ssh": f"""while [ $# -gt 0 ]; do case "$1" in -N) exec {shutil.which('sleep')} 60 ;; *@*) shift; break ;; esac; shift; done
cmd=${{*//\\/tmp\\/ravel-figures-/{vm}/tmp/ravel-figures-}}; cd {vm} && HOME={vm} exec bash -c "$cmd" """,
            "systemd-run": f"""while [ "$1" != /bin/bash ]; do shift; done
[ -e {tmp}/not-first ] || {{ touch {tmp}/not-first; case "{first}" in gone) exit 0 ;; taken) exec flock {lock} "$@" ;; esac; }}; "$@" """,
            "systemctl": "echo inactive", "nix-store": "", "nix": "exit 1", "sleep": f"[ $1 != 30 ] || touch {tmp}/waited",
            "python3": f"""[ "$1" = -c ] && exit 0; exec {sys.executable} "$@" """}
        (tmp / "bin").mkdir()
        (vm / "ravel-figures" / "git" / "bin").mkdir(parents=True)
        (vm / "ravel-figures" / "git" / "bin" / "git").write_text("#!/bin/sh\n")
        (vm / "ravel-figures" / "git" / "bin" / "git").chmod(0o755)
        (bench.parent / "cloud-build.sh").write_text("#!/usr/bin/env bash\necho /nix/store/" + (built or "$(cat $1/commit)") + "-ravel-0.1.0\n")
        (bench.parent / "cloud-build.sh").chmod(0o755)
        for name, body in fakes.items():
            (tmp / "bin" / name).write_text("#!/usr/bin/env bash\n" + body + "\n")
            (tmp / "bin" / name).chmod(0o755)
        (tmp / "key").touch()
        env = dict(os.environ, PATH=f"{tmp / 'bin'}:{os.environ['PATH']}", TMPDIR=str(tmp), RUNIC_CLOUD_ACTIVE=str(tmp / "active"), RAVEL_CLOUD_LOCK=str(tmp / "lock"),
                   RUNIC_CLOUD_KEY=str(tmp / "key"), RUNIC_GCLOUD=str(tmp / "bin" / "gcloud"), RUNIC_CLOUD_VM="none", RUNIC_CLOUD_PROJECT="none",
                   RUNIC_CLOUD_ZONE="none", RUNIC_CLOUD_USER="none", RUNIC_CLOUD_KEEP="1")
        if busy:
            sh = bench / "build-figures.sh"
            self.assertIn("RUN_LOCK_WAIT=90 ", sh.read_text())
            sh.write_text(sh.read_text().replace("RUN_LOCK_WAIT=90 ", "RUN_LOCK_WAIT=2 " if busy == "stays" else "RUN_LOCK_WAIT=9999 "))
            lock.parent.mkdir()
            other = open(lock, "w")  # noqa: SIM115 (the other job)
            self.addCleanup(other.close)
            fcntl.flock(other, fcntl.LOCK_EX)

            def end():
                give_up = time.monotonic() + 40
                while not (tmp / "waited").exists() and time.monotonic() < give_up:
                    time.sleep(0.02)
                self.measured_meanwhile = (tmp / "not-first").exists()
                fcntl.flock(other, fcntl.LOCK_UN)

            if busy == "ends":
                threading.Thread(target=end, daemon=True).start()
        r = subprocess.run(["bash", str(bench / "build-figures.sh"), "--new", "NEW", "--old", "OLD", "--out", str(out)], env=env, capture_output=True,
                           text=True, timeout=60, check=False)
        return r.returncode, out, r.stderr

    def test_the_finished_table(self):
        code, out, said = self.run_it()
        self.assertEqual(code, 0, said)
        self.assertEqual((out / "build-figures.md").read_text()[:len(TABLE)], TABLE)
        self.assertEqual(self.warned(out), [])

    def warned(self, out: Path) -> list[str]:
        (entry,) = json.loads((out / "website.json").read_text()).values()
        return entry["warnings"]

    def test_a_part_that_was_cut_off_is_told(self):
        code, out, said = self.run_it(first="gone")
        self.assertEqual(code, 0, said)
        self.assertEqual(self.warned(out), ["The cloud machine went away during the measurement; the part that was cut off was measured again "
                                            "from its beginning."])

    def test_another_job_on_the_machine_is_waited_for(self):
        code, out, said = self.run_it(busy="ends")
        self.assertEqual(code, 0, said)
        self.assertIn("another job is running on the VM", said)
        self.assertFalse(self.measured_meanwhile)
        self.assertEqual((out / "build-figures.md").read_text()[:len(TABLE)], TABLE)
        code, out, said = self.run_it(busy="stays")
        self.assertNotEqual(code, 0)
        self.assertIn("did not end within 2 minutes", said)
        self.assertNotIn("measuring", said)
        self.assertFalse((out / "build-figures.md").exists())

    def test_a_job_that_comes_just_before_a_part_is_waited_for(self):
        code, out, said = self.run_it(first="taken")
        self.assertEqual(code, 0, said)
        self.assertIn("took its run lock first", said)
        self.assertEqual(said.count("measuring speed"), 1)
        self.assertEqual((out / "build-figures.md").read_text()[:len(TABLE)], TABLE)

    def test_a_table_of_another_build_is_refused(self):
        code, out, said = self.run_it(built="b" * 40)  # both columns would be the old build
        self.assertNotEqual(code, 0)
        self.assertIn("the new build should be aaaa", said)
        self.assertFalse((out / "build-figures.md").exists())

    def test_an_unknown_end_of_the_machine_is_not_a_long_time(self):
        code, _, said = self.run_it(until=",")
        self.assertNotEqual(code, 0)
        self.assertIn("can't find out how long the VM stays up", said)

    def test_a_failed_part_gives_no_table(self):
        for part in ("speed", "memory"):
            code, out, said = self.run_it(part)
            self.assertNotEqual(code, 0)
            self.assertIn("the new build, session 1: Ravel crashed", said)
            self.assertFalse((out / "build-figures.md").exists())


class Pages(unittest.TestCase):
    def test_twenty_pages_that_never_change(self):
        self.assertEqual(pages.COUNT, 20)
        self.assertEqual({pages.kind_of(n) for n in range(1, 21)}, {"article", "pictures", "feed", "app"})
        self.assertEqual(pages.files_of(2), pages.files_of(2))


class Command(unittest.TestCase):
    SH = str(HERE / "build-figures.sh")

    def test_the_builds_asked_for_are_the_ones_measured(self):
        for part in ("speed", "memory"):
            with tempfile.TemporaryDirectory() as t, redirect_stdout(io.StringIO()), mock.patch.object(bf.signal, "signal"), \
                    mock.patch.object(bf.showcase.Run, "wait_user_session"), mock.patch.object(bf.showcase, "machine_info", dict), \
                    mock.patch.object(bf, f"cmd_{part}", lambda _a, stores: {"measured": stores}), \
                    mock.patch.object(sys, "argv", ["x", part, "--new", "/store/n/", "--old", "/store/o", "--out", t]):
                self.assertEqual(bf.main(), 0)
                doc = json.loads((Path(t) / f"{part}.json").read_text())
            self.assertEqual(doc["measured"], {"new": "/store/n", "old": "/store/o"})
            self.assertEqual(doc["stores"], doc["measured"])

    def test_arguments(self):
        for args in ([], ["--new", "HEAD"], ["--new", "HEAD", "--old", "HEAD", "--out", "/nonexistent/x", "--speed-runs", "9"],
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
