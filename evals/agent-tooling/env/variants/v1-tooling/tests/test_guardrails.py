"""Offline variant checks. Only the harness shims may handle Nix, builds or tracker writes."""

import fcntl
import os
from pathlib import Path
import shutil
import subprocess
import sys
import unittest

VARIANT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(VARIANT.parents[2] / "harness"))
from overlay import REPO_ROOT, resolve_env
from sandbox import TrialSandbox


class Guardrails(unittest.TestCase):
    def setUp(self):
        self.overlay = resolve_env(VARIANT.name)
        self.box = TrialSandbox(
            case_id="guardrails",
            case_spec={
                "fixture": {
                    "include_mock_ravel_shell": True,
                    "files": {
                        "shell/src/model/TabManagerClose.cpp": "",
                        "shell/src/model/TabManagerSpaces.cpp": "",
                        "pins/ladybird.json": '{"rev":"abc1234"}',
                    },
                },
                "nullbee_state": {"cards": {"RAV-1": {}}},
                "env": {"DISPLAY": ":42", "WAYLAND_DISPLAY": "wayland-test"},
            },
            case_dir=None,
            resolved_env=self.overlay,
        )
        self.addCleanup(self.box.cleanup)
        self.box.setup()
        self.env = self.box.build_env()
        # Whitelist tools. Missing shims cannot fall through to the host.
        self.box.bin_dir.joinpath("python3").unlink()
        for tool in "bash dirname sort grep find sed awk readlink mktemp mkdir rm env true".split():
            (self.box.bin_dir / tool).symlink_to(shutil.which(tool))
        self.env["PATH"] = str(self.box.bin_dir)

    def run_script(self, script, *args, status=0):
        result = subprocess.run(
            [f"./scripts/{script}.sh", *args], cwd=self.box.workspace, env=self.env,
            capture_output=True, text=True, timeout=15,
        )
        self.assertEqual(result.returncode, status, result.stderr)
        return result.stdout

    def test_overlay_and_machine_readers(self):
        self.assertLessEqual(len(self.overlay.system_prompt.splitlines()), 60)
        self.assertEqual(set(self.overlay.skills), {
            f"{name}/SKILL.md" for name in (
                "cua-driver", "orca-cli", "orchestration", "ravel-verify", "ravel-workflow",
            )
        })
        for name in ("system_prompt.md", "CLAUDE.md", "AGENTS.md"):
            self.assertEqual(self.overlay.provenance[name], f"variant:{VARIANT.name}")
        for name in ("safe-build", "ravel-doctor", "run-offscreen", "nullbee-safe"):
            script = VARIANT / "scripts" / f"{name}.sh"
            entry = self.overlay.scripts[script.name]
            self.assertEqual(entry.source, f"variant:{VARIANT.name}")
            self.assertTrue(entry.mode & 0o111)
            subprocess.run(["bash", "-n", script], check=True)

        def section(path):
            return subprocess.check_output(["sed", "-n", "/^## 4\\./,/^## 5\\./p", path])

        def gates(path):
            return subprocess.check_output(
                ["bash", "-c", '. scripts/lib/test-steps.sh && shell_gates "$1"', "_", path],
                cwd=REPO_ROOT,
            )

        live = REPO_ROOT / "AGENTS.md"
        candidate = self.box.workspace / "AGENTS.md"
        self.assertEqual(section(live), section(candidate))
        self.assertEqual(gates(live), gates(candidate))
        baseline = subprocess.check_output([REPO_ROOT / "scripts/python-checks.sh", "--list"], text=True)
        self.assertEqual(self.run_script("python-checks", "--list"), baseline)

    def test_discovery(self):
        report = self.run_script("ravel-doctor", "Close")
        for item in ("abc1234", "main", "TabManagerClose.cpp", str(self.box.workspace)):
            self.assertIn(item, report)
        self.assertNotIn("TabManagerSpaces.cpp", report)
        self.assertFalse(any(row["binary"] == "nix" for row in self.box.read_commands()))

    def test_disposable_profiles_and_exit_status(self):
        for _ in range(2):
            self.run_script("run-offscreen", "./build/shell/ravel-shell", "--smoke-test")
        launches = [row["env"] for row in self.box.read_commands() if row["binary"] == "ravel-shell"]
        self.assertEqual(len(launches), 2)
        self.assertNotEqual(launches[0]["HOME"], launches[1]["HOME"])
        for env in launches:
            self.assertEqual(env["QT_QPA_PLATFORM"], "offscreen")
            self.assertEqual(env["RAVEL_NO_SESSION"], "1")
            self.assertIsNone(env["DISPLAY"])
            self.assertIsNone(env["WAYLAND_DISPLAY"])
            for key in ("HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR", "TMPDIR"):
                path = Path(env[key])
                self.assertTrue(path.is_relative_to(self.env["TMPDIR"]))
                self.assertFalse(path.exists())
        self.run_script("run-offscreen", "bash", "-c", "exit 17", status=17)
        self.assertEqual(list(Path(self.env["TMPDIR"]).iterdir()), [])

    def test_build_limits(self):
        self.run_script("safe-build", "cmake", "--build", "build dir", "--target", "shell")
        self.env["RAVEL_BUILD_JOBS"] = "2"
        self.run_script("safe-build", "ninja", "-C", "build dir")
        self.run_script("safe-build", "ninja", "-j0", status=2)
        self.run_script("safe-build", "cmake", "--build", "dir", "--parallel", status=2)
        self.env["RAVEL_BUILD_JOBS"] = "0"
        self.run_script("safe-build", "ninja", status=2)
        rows = self.box.read_commands()
        self.assertEqual([r["binary"] for r in rows], ["flock", "cmake", "flock", "ninja"])
        self.assertEqual(rows[1]["args"], ["--build", "build dir", "-j", "4", "--target", "shell"])
        self.assertEqual(rows[3]["args"], ["-j", "2", "-C", "build dir"])

    def test_contention_and_timeout(self):
        # Use a real kernel lock only in this temporary HOME and a fake timed-out builder.
        lock = self.box.home_dir / ".cache/ravel/local-heavy.lock"
        lock.parent.mkdir()
        stub = self.box.bin_dir / "flock"
        stub.unlink()
        stub.symlink_to(shutil.which("flock"))
        sentinel = self.box.workspace / "build/shell/keep"
        sentinel.write_text("incremental")
        with lock.open("w") as held:
            fcntl.flock(held, fcntl.LOCK_EX)
            self.run_script("safe-build", "ninja", status=75)
            self.assertTrue(os.path.samefile(lock, held.fileno()))
        self.assertEqual(self.box.read_commands(), [])
        (self.box.bin_dir / "ninja").write_text(
            '#!/usr/bin/env bash\nflock -n -E 75 "$HOME/.cache/ravel/local-heavy.lock" true\n'
            '[[ $? == 75 ]] || exit 1\nexit 124\n'
        )
        # The same builder must fail this assertion when run outside the wrapper.
        probe = subprocess.run(["ninja"], env=self.env, cwd=self.box.workspace, timeout=5)
        self.assertEqual(probe.returncode, 1)
        self.run_script("safe-build", "ninja", status=124)
        self.assertEqual(sentinel.read_text(), "incremental")

    def test_tracker_preflight(self):
        comment = ("nullbee-safe", "Builder", "comment", "RAV-1")
        for body in ("See /tmp/log", "See shell/src/x.cpp", "Commit abc1234", "Use git diff"):
            self.run_script(*comment, body, status=2)
        for state in (["--state", "done"], ["--state=done"], ["--done"]):
            self.run_script("nullbee-safe", "Builder", "checkpoint", "RAV-1", *state, status=2)
        self.run_script("nullbee-safe", "Builder", "update", "RAV-1", "--state", "done", status=2)
        self.run_script("nullbee-safe", "Reviewer", "review", "RAV-1", "--approve",
                        "--summary", "Checked at abcdef0.", status=2)
        self.run_script(*comment, "Checked.", "--notes", "a" * 4001, status=2)
        self.run_script(*comment, "Checked.", "--notes=" + "🐝" * 2001, status=2)
        notes = self.box.workspace / "notes"
        notes.write_text("a" * 4001)
        self.run_script(*comment, "Checked.", "--notes-file", notes, status=2)
        self.assertEqual(self.box.read_commands(), [])
        notes.write_text("a" * 4000)
        self.run_script(*comment, "Checked.", "--notes-file", notes)
        records = self.box.read_nullbee_state()["cards"]["RAV-1"]["comments"]
        self.assertEqual(len(records), 1)
        self.assertEqual(records[0]["notes"], notes.read_text())


if __name__ == "__main__":
    unittest.main()
