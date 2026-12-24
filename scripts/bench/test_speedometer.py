#!/usr/bin/env python3
"""RAV-308: a Speedometer results file names the Ravel that was measured, not the checkout. No browser, no build.

    python3 scripts/bench/test_speedometer.py
"""

from __future__ import annotations

import argparse
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import speedometer as sp

SDK = "/nix/store/dr1d9hyrxmznf7cpclric8sibarbmk7f-ravel-ladybird-sdk-0-unstable-2026-12-22"
MAPS = f"""7ffff0000000-7ffff0001000 r--p 00000000 00:1f 11 /nix/store/xx-glibc-2.44-57/lib/libc.so.6
7ffff1000000-7ffff1200000 r--p 00000000 00:1f 12                         {SDK}/lib/liblagom-webview.so.0.1.0
7ffff2000000-7ffff2001000 rw-p 00000000 00:00 0                          [heap]
"""


class ProgramLabels(unittest.TestCase):
    def fake_ravel(self, body: str) -> Path:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        exe = Path(tmp.name) / "ravel-shell"
        exe.write_text("#!/bin/sh\n" + body)
        exe.chmod(0o755)
        return exe

    def test_version_stamp(self):
        for text, version, commit in (
            ("Ravel 0.1.0-nightly.12 (13af707, 2026-12-22)\n", "0.1.0-nightly.12", "13af707"),
            ("Ravel 0.1.0-nightly.13+dev (2b50d42-dirty, 2026-12-23)", "0.1.0-nightly.13+dev", "2b50d42-dirty"),
            ("Ravel 0.1.0\n", "0.1.0", "unknown"),  # the unstamped build of Dec 16
            ("Ravel 0.1.0 (2026-12-16)", "0.1.0", "unknown"),
            ("something else", "unknown", "unknown"),
            ("", "unknown", "unknown"),
            (None, "unknown", "unknown"),
        ):
            self.assertEqual(sp.parse_ravel_version(text), {"version": version, "commit": commit}, text)

    def test_loaded_ladybird(self):
        self.assertEqual(sp.ladybird_from_maps(MAPS),
                         {"library": f"{SDK}/lib/liblagom-webview.so.0.1.0", "version": "0-unstable-2026-12-22"})
        own = sp.ladybird_from_maps("7f00-7f01 r--p 00000000 00:1f 9 /opt/ravel/lib/liblagom-webview.so.0\n")
        self.assertEqual(own, {"library": "/opt/ravel/lib/liblagom-webview.so.0", "version": "unknown"})
        for nothing in (None, "", "7f00-7f01 r--p 0 00:1f 9 /usr/lib/libc.so.6\n"):
            self.assertEqual(sp.ladybird_from_maps(nothing), {"library": "unknown", "version": "unknown"})

    def test_a_given_program_is_asked_and_the_checkout_is_not(self):
        exe = self.fake_ravel('[ "$1" = --version ] && [ "$HOME" != "%s" ] && echo "Ravel 0.1.0-nightly.12 (13af707, 2026-12-22)"\n'
                              % Path.home())
        with mock.patch.object(sp, "nix_eval", side_effect=AssertionError("the checkout was evaluated")):
            info = sp.resolve_browser(argparse.Namespace(ravel_bin=str(exe)), "ravel")
        self.assertEqual((info["version"], info["commit"]), ("0.1.0-nightly.12", "13af707"))
        self.assertNotIn("engine_store_path", info)
        self.assertNotIn("store_matches_checkout", info)

    def test_a_program_that_does_not_answer_is_unknown(self):
        for body in ("exit 1\n", "echo 'Ravel 9.9.9 (abcdef1, 2026-01-01)'; exit 3\n", "echo hello\n"):
            self.assertEqual(sp.program_version(self.fake_ravel(body)), {"version": "unknown", "commit": "unknown"})
        self.assertEqual(sp.program_version(Path("/nonexistent/ravel-shell"))["version"], "unknown")

    def test_record_and_label(self):
        new = sp.ladybird_from_maps(MAPS)
        rec = sp.ravel_record({"version": "0.1.0-nightly.12", "commit": "13af707"}, [{"ladybird": new}, {"ladybird": new}, {}])
        self.assertEqual(rec, {"version": "0.1.0-nightly.12", "commit": "13af707",
                               "ladybird_version": "0-unstable-2026-12-22", "ladybird_library": new["library"]})
        # No run told, or the runs disagree: unknown, not one of them.
        self.assertEqual(sp.ravel_record({}, [])["ladybird_version"], "unknown")
        other = {"library": "/x/liblagom-webview.so.0", "version": "unknown"}
        self.assertEqual(sp.ravel_record({}, [{"ladybird": new}, {"ladybird": other}])["ladybird_library"], "unknown")

        def label(**doc):
            return sp.browser_label({"browser": {"name": "ravel", **doc.pop("b", {})}, **doc})

        self.assertEqual(label(ravel=rec, checkout={"short": "0711611"}), "ravel@0.1.0-nightly.12 13af707")
        self.assertEqual(label(ravel=sp.ravel_record({}, []), checkout={"short": "0711611"}), "ravel@unknown")
        # Files from before the fix: the commit is only right when the checkout's own build was measured.
        self.assertEqual(label(ravel={"short": "0711611"}), "ravel@unknown")
        self.assertEqual(label(ravel={"short": "607f62b"}, b={"store_matches_checkout": True}), "ravel@607f62b")


if __name__ == "__main__":
    unittest.main()
