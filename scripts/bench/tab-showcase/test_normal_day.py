#!/usr/bin/env python3
"""Offline checks of normal_day.py with a pretend browser: no browser, no window, no network, about 35 seconds.

  ~/.cache/ravel/tab-showcase/normal-day-tools/py/bin/python3 scripts/bench/tab-showcase/test_normal_day.py

1. A stop (the owner is back, memory is short, time is up) ends the run wherever it lands, also inside the places that
   shrug off failures. 2. A still scene is not taken for a paused film.
3. The list of what to clean up holds this run's own scopes, from the first second, and no others.
"""

from __future__ import annotations

import contextlib
import os
import signal
import sys
import tempfile
import threading
import time
import types
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import normal_day as nd
import numpy as np

SITES = [{"role": "quiet", "name": "q", "url": "https://q/"}, {"role": "video", "name": "v", "url": "https://v/"}]


class Browser:
    """A player whose button and picture are set by the test. slow = the call the stop signal should land in."""

    def __init__(self, slow: str = ""):
        self.slow, self.playing, self.picture_moves, self.deaf, self.presses = slow, False, True, 0, 0
        self.inside = threading.Event()

    def _maybe_slow(self, name: str) -> None:
        if name == self.slow:
            self.inside.set()
            time.sleep(3)

    def alive(self) -> bool:
        return True

    def open_tab(self, _url: str) -> str:
        self._maybe_slow("open_tab")
        return "1"

    def tab_title(self, _tab: str) -> str:
        self._maybe_slow("tab_title")
        return ""

    def key(self, _tab: str, _key: str) -> bool:
        self._maybe_slow("key")
        return True

    def click(self, _tab: str, selector: str) -> bool:
        self._maybe_slow("click")
        if (selector == nd.PLAY) == self.playing:
            return False
        self.presses += 1
        if self.deaf:  # the press gets lost on the way
            self.deaf -= 1
        else:
            self.playing = not self.playing
        return True

    def offers(self, _tab: str, selector: str) -> bool:
        self._maybe_slow("offers")
        return (selector == nd.PAUSE) == self.playing


def day(browser: Browser, out: Path) -> nd.Day:
    d = nd.Day.__new__(nd.Day)  # without setting up screens and servers
    d.a = types.SimpleNamespace(open_every=0.0, browser="helium")
    d.d, d.out, d.results, d.events = browser, out, {}, []
    d.stop, d.stop_reason, d.ending, d.acts, d.stamp = threading.Event(), "", False, [0, 0], {}
    d.sites, d.busy, d.tab_of = SITES, {"video": SITES[1]}, {"https://v/": "1"}
    d.event = lambda name, **kw: d.events.append((name, kw))
    d.sound = list
    n = iter(range(10**9))
    d.content = lambda: np.full((40, 40, 3), (next(n) % 2) * 200 if browser.playing and browser.picture_moves else 0, dtype=np.uint8)
    (out / "shots").mkdir(exist_ok=True)
    return d


class StopTest(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.out = Path(t.name)
        self.addCleanup(signal.signal, signal.SIGTERM, signal.getsignal(signal.SIGTERM))

    def stopped_in(self, slow: str, work) -> None:
        b = Browser(slow)
        d = day(b, self.out)
        signal.signal(signal.SIGTERM, d.on_signal)

        def owner_returns():
            if b.inside.wait(10):
                time.sleep(0.1)
                d.halt("the owner is using the PC")

        th = threading.Thread(target=owner_returns)
        th.start()
        t0 = time.monotonic()
        try:
            with self.assertRaises(nd.Stop):
                work(d)
            took = time.monotonic() - t0
        finally:
            d.ending = True
            d.stop.set()
            th.join()
        self.assertTrue(b.inside.is_set())
        self.assertLess(took, 2.0, "it stops at once, not when the slow call is over")
        self.assertEqual(d.stop_reason, "the owner is using the PC")

    def test_while_pressing_a_key(self):
        self.stopped_in("key", lambda d: d.act("key", "1", "ArrowDown"))

    def test_while_starting_the_film(self):
        self.stopped_in("key", lambda d: d.play(True))

    def test_while_pressing_play(self):
        self.stopped_in("click", lambda d: d.play(True))

    def test_while_looking_at_the_button(self):
        self.stopped_in("offers", lambda d: d.offers(nd.PLAY))

    def test_while_opening_a_tab(self):
        self.stopped_in("open_tab", lambda d: d.open_all())

    def test_while_reading_a_title(self):
        self.stopped_in("tab_title", lambda d: d.open_all())

    def test_a_lost_stop_is_noticed_at_the_next_step(self):
        d = day(Browser(), self.out)
        d.stop_reason = "the owner is using the PC"
        for step in (lambda: d.at(time.monotonic()), lambda: d.play(True), d.open_all):
            with self.assertRaises(nd.Stop):
                step()

    def test_a_lost_signal_is_sent_again(self):
        d, seen = day(Browser(), self.out), []
        signal.signal(signal.SIGTERM, lambda *_: seen.append(1))  # somebody swallows it
        th = threading.Thread(target=d.halt, args=("time is up",))
        th.start()
        deadline = time.monotonic() + 8
        while len(seen) < 2 and time.monotonic() < deadline:
            time.sleep(0.1)
        d.ending = True
        d.stop.set()
        th.join(6)
        self.assertGreaterEqual(len(seen), 2)

    def test_a_second_signal_does_not_break_off_the_cleanup(self):
        d = day(Browser(), self.out)
        signal.signal(signal.SIGTERM, d.on_signal)
        d.ending = True
        os.kill(os.getpid(), signal.SIGTERM)
        time.sleep(0.05)


class FilmTest(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.b = Browser()
        self.d = day(self.b, Path(t.name))

    def test_a_still_scene_is_not_a_paused_film(self):
        """The press gets lost during a still scene: it must be pressed again, not believed."""
        self.b.playing, self.b.picture_moves, self.b.deaf = True, False, 1
        self.assertTrue(self.d.play(False))
        self.assertFalse(self.b.playing)
        self.assertEqual(self.b.presses, 2)

    def test_a_film_that_starts_in_a_still_scene_is_playing(self):
        self.b.picture_moves = False
        self.assertTrue(self.d.play(True))
        self.assertEqual(self.b.presses, 1)
        self.assertFalse(self.d.events[-1][1]["picture_moves"], "and the log says the picture was still")

    def test_plays_and_pauses(self):
        self.assertTrue(self.d.play(True))
        self.assertTrue(self.b.playing)
        self.assertTrue(self.d.play(False))
        self.assertFalse(self.b.playing)

    def test_no_answer_about_the_button_is_not_a_yes(self):
        def broken(*_):
            raise OSError("no answer")
        self.b.offers = broken
        with contextlib.redirect_stdout(None):
            self.assertFalse(self.d.offers(nd.PLAY))


class ScopeTest(unittest.TestCase):
    def test_only_its_own_scopes(self):
        d = nd.Day.__new__(nd.Day)
        d.d = types.SimpleNamespace(unit="showcase-helium-1", shell_pid=0, proc=types.SimpleNamespace(pid=77))
        self.assertTrue(d.own_scope("showcase-helium-1.scope"))
        self.assertTrue(d.own_scope("app-org.chromium.Chromium-77.scope"))
        self.assertFalse(d.own_scope("app-org.chromium.Chromium-177.scope"))
        self.assertFalse(d.own_scope("ravel-tab-process-77-1.scope"))
        d.d = types.SimpleNamespace(unit="showcase-ravel-1", shell_pid=88, proc=types.SimpleNamespace(pid=77))
        self.assertTrue(d.own_scope("ravel-tab-process-88-12.scope"))
        self.assertFalse(d.own_scope("ravel-tab-process-188-12.scope"))
        self.assertFalse(d.own_scope("ravel-tab-process-99-88.scope"))

    def test_heliums_own_scope_is_listed_as_soon_as_it_exists(self):
        """Before the first reading, and only the scope of this very process."""
        moved = "0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-org.chromium.Chromium-%d.scope\n"
        for pid, listed in ((77, True), (177, False)):
            with tempfile.TemporaryDirectory() as t:
                d = day(Browser(), Path(t))
                d.cgroups_seen = set()
                d.d = types.SimpleNamespace(unit="showcase-helium-1", shell_pid=0, proc=None)
                looks = iter(["0::/user.slice/app.slice/showcase-helium-1.scope\n"])  # it hasn't moved at the first look
                with mock.patch.object(nd, "read", lambda _p, looks=looks, pid=pid: next(looks, moved % pid)):
                    d.write_cgroups()
                    th = threading.Thread(target=d.note_moved_scope)
                    th.start()
                    d.d.proc = types.SimpleNamespace(pid=77)
                    th.join(1.5)
                    d.stop.set()
                    th.join()
                names = (Path(t) / "cgroups.txt").read_text().split()
                self.assertEqual("app-org.chromium.Chromium-77.scope" in names, listed)
                self.assertEqual(len(names), 1 + listed)


class WindowSamplingTest(unittest.TestCase):
    """Day.window() must sample memory across both halves of the window (RAV-464)."""

    def _run_window(self, minutes: float):
        class FakeTime:
            def __init__(self):
                self.t = 1000.0

            def monotonic(self) -> float:
                return self.t

            def sleep(self, s: float) -> None:
                self.t += s

        clock = FakeTime()
        sample_times: list[float] = []
        with tempfile.TemporaryDirectory() as td:
            d = day(Browser(), Path(td))
            d.event = lambda kind, **kw: d.events.append((kind, kw))
            d.quiet = threading.Event()
            d.phase = ""
            d.disp = types.SimpleNamespace(frame=lambda: np.zeros((40, 40, 3), dtype=np.uint8))
            d.states_now = lambda: {"quiet": {"loaded": 1}, "busy": {"video": "loaded"}}
            d.cpu_usage = lambda: {}
            d.proc_cpu = lambda: {}
            d.cpu_pct = lambda _c0, _c1: 0.5
            d.alone = lambda: {"alone_mb": 100.0}
            window_start: list[float] = []

            def fake_memory():
                elapsed = clock.monotonic() - window_start[0]
                sample_times.append(elapsed)
                # Drop memory in the second half so average/min prove steady state was measured.
                pss = 500.0 if elapsed <= (minutes * 60) / 2 else 200.0
                return {"pss": pss, "swap_pss": 0.0, "procs": 4}

            d.memory = fake_memory
            orig_set = d.quiet.set

            def mark_start():
                window_start.append(clock.monotonic())
                orig_set()

            d.quiet.set = mark_start
            with (
                mock.patch.object(nd, "time", clock),
                mock.patch.object(nd.screen, "save_png", lambda *_a, **_kw: None),
                mock.patch.object(nd.showcase, "memory_pressure", lambda: {}),
                mock.patch.object(nd, "log", lambda *_a, **_kw: None),
            ):
                d.window("steady", minutes)
            return sample_times, d.results["windows"]["steady"]

    def test_samples_span_first_and_second_halves(self):
        times, res = self._run_window(10.0)
        first_half = [t for t in times if t <= 300.0]
        second_half = [t for t in times if t > 300.0]
        self.assertEqual(len(times), 20)
        self.assertEqual(len(first_half), 10)
        self.assertEqual(len(second_half), 10)
        self.assertGreaterEqual(times[-1], 600.0)
        self.assertEqual(res["memory_mb"], 350.0)
        self.assertEqual(res["memory_mb_min"], 200.0)
        self.assertEqual(res["memory_mb_max"], 500.0)

    def test_short_window_still_records_memory_sample(self):
        times, res = self._run_window(0.2)
        self.assertGreaterEqual(len(times), 1)
        self.assertEqual(res["memory_mb"], 200.0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
