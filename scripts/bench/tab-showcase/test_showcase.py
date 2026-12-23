#!/usr/bin/env python3
"""Offline checks of showcase.py with a pretend browser: no browser, no window, no network, a few seconds.

  ~/.cache/ravel/tab-showcase/normal-day-tools/py/bin/python3 scripts/bench/tab-showcase/test_showcase.py

A stop signal (run.sh's --end-by, Ctrl-C, systemctl stop) ends the run at once wherever it lands, also inside the places
that shrug off a page error, and the cleanup always finishes (RAV-278). The real main() runs, with real signals.
"""

from __future__ import annotations

import contextlib
import json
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
import numpy as np
import showcase

SLOW_S = 1.5


class Browser:
    """slow = the call the stop signal should land in, by name and count: ("tab_states", 2) is its second call."""

    def __init__(self, slow: tuple[str, int]):
        self.slow, self.calls, self.inside = slow, [], threading.Event()
        self.cleaned_up = False

    def _call(self, name: str) -> None:
        self.calls.append(name)
        if (name, self.calls.count(name)) == self.slow:
            self.inside.set()
            time.sleep(SLOW_S)

    def alive(self) -> bool:
        return True

    def open_tab(self, url: str) -> str:
        self._call("open_tab")
        return url

    def tab_title(self, _tab: str) -> str:
        self._call("tab_title")
        return "title"

    def activate(self, _tab: str) -> None:
        self._call("activate")

    def key(self, _tab: str, _key: str) -> bool:
        self._call("key")
        return True

    def eval(self, _tab: str, _js: str) -> dict:
        self._call("eval")
        return {}

    def tab_states(self) -> dict:
        self._call("tab_states")
        return {}

    def stop(self) -> None:
        self._call("stop")
        self.cleaned_up = True


class Clock:
    """showcase.py's time module with short sleeps, so its waits don't make the test slow."""

    def __getattr__(self, name):
        return getattr(time, name)

    @staticmethod
    def sleep(s: float) -> None:
        time.sleep(min(s, 0.01))


class StopTest(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.out = Path(t.name) / "out"
        for s in (signal.SIGTERM, signal.SIGHUP):
            self.addCleanup(signal.signal, s, signal.getsignal(s))

    def run_main(self, slow: tuple[str, int], signals=(signal.SIGTERM,)) -> tuple[Browser, int, dict, float]:
        """main() with a pretend browser; the signals come while it is in the slow call."""
        b, disp = Browser(slow), types.SimpleNamespace(stop=mock.Mock(), frame=lambda *_: frame)
        frame = np.zeros((40, 40, 3), dtype=np.uint8)

        def setup(run):
            run.d, run.disp, run.box, run.servers, run.home = b, disp, None, [], "home"
            run.purls = {"probe": "http://probe/"}
            run.sites = [{"url": "https://a/", "name": "a"}, {"url": "https://b/", "name": "b"}]
            run.used = [{"key": "a", "url": "https://a/", "actions": ["scroll"]}]

        def nothing(*_a, **_kw):
            return None

        fakes = {n: nothing for n in ("wait_user_session", "start_balloon", "start_browser", "sampler", "check_blocking")}
        fakes |= {"setup": setup, "go_home": lambda *_a, **_kw: True, "sample": lambda _r: {}, "family": lambda _r: [],
                  "cpu_usage": lambda _r: {}, "proc_cpu": lambda _r: {},
                  "memory": lambda _r: dict.fromkeys(("pss", "swap_pss", "rss", "private", "procs", "lazyfree"), 0)}
        argv = ["showcase.py", "--browser", "firefox", "--tools-dir", "x", "--sites", "x", "--video", "x", "--ravel", "x",
                "--out", str(self.out), "--harness-commit", "test", "--dwell", "0",
                "--background-min", "0.002", "--idle-min", "0.001"]
        ended = threading.Event()

        def stopper():
            if b.inside.wait(20):
                for s in signals:
                    time.sleep(0.1)
                    if not ended.is_set():
                        os.kill(os.getpid(), s)

        th = threading.Thread(target=stopper)
        with (mock.patch.multiple(showcase.Run, **fakes), mock.patch.object(showcase, "time", Clock()),
              mock.patch.object(showcase.screen, "save_png", nothing), mock.patch.object(showcase, "log", nothing),
              mock.patch.object(showcase.screen, "watch_paint", lambda *_a, **_kw: {"first_content_ms": 1, "settled_ms": 1}),
              mock.patch.object(sys, "argv", argv), contextlib.redirect_stderr(None)):
            th.start()
            t0 = time.monotonic()
            try:
                rc = showcase.main()
            finally:
                took = time.monotonic() - t0
                ended.set()
                b.inside.set()
                th.join()
        return b, rc, json.loads((self.out / "results.json").read_text()), took

    def stopped_in(self, name: str, count: int = 1, signals=(signal.SIGTERM,)) -> None:
        b, rc, results, took = self.run_main((name, count), signals)
        self.assertEqual(b.calls.count(name), count, "the signal landed in the call it was meant for")
        self.assertEqual(b.calls[-2:], [name, "stop"], "nothing more is asked of the browser, only to close")
        self.assertTrue(b.cleaned_up)
        self.assertEqual(rc, 1)
        self.assertFalse(results["ok"])
        self.assertIn(f"stopped by signal {int(signals[0])}", results["error"])
        self.assertLess(took, SLOW_S, "it stops at once, not when the slow call is over")

    def test_while_opening_a_page(self):
        self.stopped_in("open_tab", 2)

    def test_while_reading_a_title(self):
        self.stopped_in("tab_title")

    def test_while_pressing_a_key(self):
        self.stopped_in("key", 5)

    def test_while_reading_the_page_after_using_it(self):
        self.stopped_in("eval")

    def test_while_reading_the_tab_list_before_the_idle_window(self):
        self.stopped_in("tab_states", 1)

    def test_while_reading_the_tab_list_after_the_idle_window(self):
        self.stopped_in("tab_states", 2)

    def test_a_hangup_stops_it_too(self):
        self.stopped_in("open_tab", signals=(signal.SIGHUP,))

    def test_a_signal_during_the_cleanup_does_not_break_it_off(self):
        b, rc, results, _ = self.run_main(("stop", 1), signals=(signal.SIGTERM, signal.SIGHUP))
        self.assertTrue(b.cleaned_up, "the browser was closed to the end")
        self.assertEqual(rc, 0, "the run itself was already complete")
        self.assertTrue(results["ok"])

    def test_without_a_signal_the_run_completes(self):
        b, rc, results, _ = self.run_main(("none", 1))
        self.assertEqual((rc, results["ok"], b.cleaned_up), (0, True, True))


if __name__ == "__main__":
    unittest.main(verbosity=2)
