#!/usr/bin/env python3
"""Tests of scripts/python-checks.sh: it runs exactly the Python checks AGENTS.md lists, each once, and hides no failure.

Uses throwaway folders with pretend checks, and only lists the real ones: python3 scripts/test_python_checks.py
"""

import os
import re
import shutil
import socket
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = "scripts/python-checks.sh"
PIN = "0123abcd"
# What every pretend check does: note that it ran, with its arguments and what it can see.
NOTE = """import os, sys
with open(os.environ["RAN"], "a") as f:
    f.write(" ".join([os.path.basename(sys.argv[0]), *sys.argv[1:], os.getcwd(), os.environ.get("LEAK", "-")]) + "\\n")
"""


class Checkout(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="ravel-python-checks-")
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name).resolve()
        self.root = self.tmp / "checkout"
        (self.root / "scripts").mkdir(parents=True)
        (self.root / "pins").mkdir()
        (self.root / "pins/ladybird.json").write_text(f'{{\n  "rev": "{PIN}"\n}}\n')
        shutil.copy(ROOT / SCRIPT, self.root / SCRIPT)
        # A nix that only notes it was started.
        (self.tmp / "bin").mkdir()
        nix = self.tmp / "bin/nix"
        nix.write_text(f'#!/bin/sh\necho started >> "{self.tmp}/nix"\n')
        nix.chmod(0o755)

    def agents(self, *lines, after=""):
        self.root.joinpath("AGENTS.md").write_text(
            "## 3. Before\nnix develop --command python3 scripts/before.py\n## 4. Checks\n```sh\n# python3 in a comment\n"
            + "\n".join(lines) + f"\n```\n## 5. After\nnix develop --command python3 scripts/after.py\n{after}")

    def check(self, name, body=""):
        self.root.joinpath("scripts", name).write_text(NOTE + body)
        return f"nix develop --command python3 scripts/{name}"

    def run_script(self, *args, pin=PIN, cwd=None, path=os.environ["PATH"], **more):
        env = dict(os.environ, RAN=str(self.tmp / "ran"), PATH=f"{self.tmp / 'bin'}:{path}")
        env.pop("LADYBIRD_PIN_REV", None)
        if pin:
            env["LADYBIRD_PIN_REV"] = pin
        r = subprocess.run([self.root / SCRIPT, *args], env=env, cwd=cwd or self.root, text=True, capture_output=True,
                           timeout=60, **more)
        self.assertFalse((self.tmp / "nix").exists(), "it started nix")
        return r

    def ran(self):
        p = self.tmp / "ran"
        return p.read_text().splitlines() if p.exists() else []

    def test_every_check_runs_once_in_order_from_the_top_folder(self):
        self.agents(self.check("a.py"), "cargo test", self.check("b.py") + " --check", self.check("a.py"))
        r = self.run_script(cwd=self.tmp)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.ran(), [f"a.py {self.root} -", f"b.py --check {self.root} -"])
        self.assertIn("2 checks, 0 failed", r.stdout)

    def test_failures_are_named_and_stop_nothing(self):
        self.agents(self.check("a.py", "print('why it failed', file=sys.stderr); sys.exit(3)"),
                    self.check("b.py", "os.kill(os.getpid(), 9)"),
                    "nix develop --command python3 scripts/missing.py", self.check("c.py"))
        r = self.run_script()
        self.assertEqual(r.returncode, 1)
        self.assertEqual([line.split()[0] for line in self.ran()], ["a.py", "b.py", "c.py"])
        self.assertIn("why it failed", r.stderr)
        for want in (r"FAIL \(exit 3\) .* scripts/a\.py", r"FAIL \(exit 137\) .* scripts/b\.py",
                     r"FAIL \(exit 2\) .* scripts/missing\.py", r"PASS .* scripts/c\.py", r"4 checks, 3 failed"):
            self.assertRegex(r.stdout, want)

    def test_only_the_last_check_failing_still_fails(self):
        self.agents(self.check("a.py"), self.check("b.py", "sys.exit(1)"))
        self.assertEqual(self.run_script().returncode, 1)

    def test_a_check_changes_nothing_for_the_next(self):
        self.agents(self.check("a.py", "os.environ['LEAK'] = 'yes'; os.chdir('/')"), self.check("b.py"))
        self.assertEqual(self.run_script().returncode, 0)
        self.assertEqual(self.ran()[1], f"b.py {self.root} -")

    def test_a_check_it_cannot_read_stops_it(self):
        for line in ("nix develop --command python3 scripts/b.py --name=x", "nix develop -c python3 scripts/b.py",
                     "python3 scripts/b.py", "nix develop --command env A=1 python3 scripts/b.py"):
            with self.subTest(line=line):
                self.agents(self.check("a.py"), line)
                r = self.run_script()
                self.assertEqual((r.returncode, self.ran()), (2, []))
                self.assertIn(line, r.stderr)

    def test_no_checks_or_an_unknown_option_is_no_pass(self):
        self.agents("cargo test")
        self.assertEqual(self.run_script().returncode, 2)
        self.agents(self.check("a.py"))
        self.assertEqual((self.run_script("--lst").returncode, self.ran()), (2, []))

    def test_it_refuses_outside_this_checkouts_dev_shell(self):
        self.agents(self.check("a.py"))
        for pin in (None, "another"):
            with self.subTest(pin=pin):
                r = self.run_script(pin=pin)
                self.assertEqual((r.returncode, self.ran()), (2, []))
                self.assertIn(PIN, r.stderr)
                self.assertIn(pin or "not set", r.stderr)
                self.assertIn("can start a Ladybird engine build", r.stderr)
                self.assertIn("scripts/python-checks.sh --list", r.stderr)

    def test_no_nix_command_is_offered_as_safe(self):
        self.agents(self.check("a.py"))
        item = re.search(r"^# 1h\..*?(?=^nix develop)", (ROOT / "AGENTS.md").read_text(encoding="utf-8"), re.S | re.M)[0]
        header = (ROOT / SCRIPT).read_text(encoding="utf-8").split("\nset -")[0]
        for text in (self.run_script(pin=None).stderr, header, item):
            self.assertNotRegex(text, r"nix develop -|builds nothing|never builds|no-build")
        self.assertIn("`--max-jobs 0` doesn't rule it", item)

    def test_looking_things_up_starts_no_nix_even_without_the_tools(self):
        # Only what the script itself needs: no python3, no shellcheck.
        few = self.tmp / "few"
        few.mkdir()
        for tool in ("env", "bash", "sed", "awk", "grep", "readlink", "dirname"):
            (few / tool).symlink_to(shutil.which(tool))
        self.agents(self.check("a.py"))
        r = self.run_script("--list", pin=None, path=few)
        self.assertEqual((r.returncode, r.stdout, r.stderr), (0, "python3 scripts/a.py\n", ""))
        self.assertEqual(self.run_script(pin=None, path=few).returncode, 2)
        look = re.search(r"^# `(command -v [^`]+)`", (ROOT / "AGENTS.md").read_text(encoding="utf-8"), re.M)[1]
        r = subprocess.run([few / "bash", "-c", look], env={"PATH": f"{self.tmp / 'bin'}:{few}"}, text=True,
                           stdin=subprocess.DEVNULL, capture_output=True)
        self.assertEqual((r.returncode, r.stdout, r.stderr), (1, "", ""))
        self.assertFalse((self.tmp / "nix").exists(), "it started nix")
        self.assertEqual(self.ran(), [])

    def test_checks_have_nothing_on_stdin(self):
        self.agents(self.check("a.py", "sys.exit(0 if os.path.samefile('/dev/stdin', '/dev/null') else 1)"))
        ours, theirs = socket.socketpair()
        with ours, theirs:
            self.assertEqual(self.run_script(stdin=theirs).returncode, 0)


class SameListAsCloudTest(unittest.TestCase):
    def test_the_real_list(self):
        listed = subprocess.run([ROOT / SCRIPT, "--list"], text=True, capture_output=True, check=True).stdout.splitlines()
        section = re.search(r"^## 4\..*?^## 5\.", (ROOT / "AGENTS.md").read_text(encoding="utf-8"), re.S | re.M)[0]
        # cloud-test's own rule, taken from its text, so changing it there alone fails here.
        rule = re.search(r"^mapfile -t PY_CHECKS < <\(sed -n -E '([^']+)'",
                         (ROOT / "scripts/cloud-test.sh").read_text(encoding="utf-8"), re.M)[1]
        cloud = subprocess.run(["sed", "-n", "-E", rule], input=section, text=True, capture_output=True, check=True).stdout
        self.assertEqual(listed, list(dict.fromkeys(cloud.splitlines())))
        self.assertIn("python3 scripts/test_python_checks.py", listed)


if __name__ == "__main__":
    unittest.main()
