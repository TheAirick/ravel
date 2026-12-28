"""Offline checks of the checkout's agent guides and guardrails. Only the harness shims may handle Nix, builds or tracker writes."""

import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import unittest

EVAL_ROOT = Path(__file__).resolve().parents[2] / "evals/agent-tooling"
sys.path.insert(0, str(EVAL_ROOT / "harness"))
from overlay import REPO_ROOT, resolve_env
from sandbox import TrialSandbox


class Guardrails(unittest.TestCase):
    VARIANT_NAME = "repo-live"

    def setUp(self):
        self.overlay = resolve_env(self.VARIANT_NAME)
        self.box = TrialSandbox(
            case_id="guardrails",
            case_spec={
                "fixture": {
                    "include_mock_ravel_shell": True,
                    "files": {
                        "shell/src/model/TabManagerClose.cpp": "",
                        "shell/src/model/TabManagerSpaces.cpp": "",
                        "shell/src/config/RavelConfigRead.cpp": "",
                        "shell/src/engine/RavelWebViewItemInput.cpp": "",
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
        self.env["TRACE_TOKEN"] = "preserved"

    def run_script(self, script, *args, status=0, error=None, dev_shell=False):
        prefix = ["nix", "develop", "--command"] if dev_shell else []
        result = subprocess.run(
            [*prefix, f"./scripts/{script}.sh", *args], cwd=self.box.workspace, env=self.env,
            capture_output=True, text=True, timeout=15,
        )
        self.assertEqual(result.returncode, status, result.stderr)
        if error is not None:
            self.assertIn(error, result.stderr)
        return result.stdout

    def test_overlay_and_machine_readers(self):
        for name in ("ravel-workflow", "ravel-verify"):
            rel = f"{name}/SKILL.md"
            skill = self.overlay.skills[rel]
            self.assertEqual(skill.source, "repo")
            self.assertEqual(skill.content, (REPO_ROOT / ".agents/skills" / rel).read_bytes())
            self.assertIn(f"name: {name}\n".encode(), skill.content)
        for name in ("CLAUDE.md", "AGENTS.md"):
            self.assertEqual(self.overlay.provenance[name], "repo")
            self.assertEqual((self.box.workspace / name).read_bytes(), (REPO_ROOT / name).read_bytes())
        for name in ("safe-build", "ravel-doctor", "run-offscreen", "nullbee-safe"):
            script = REPO_ROOT / "scripts" / f"{name}.sh"
            entry = self.overlay.scripts[script.name]
            self.assertEqual(entry.source, "repo")
            self.assertEqual(entry.content, script.read_bytes())
            self.assertIn(f"./scripts/{script.name}", self.overlay.claude_md)
            self.assertIn(f"./scripts/{script.name}", self.overlay.agents_md)
            self.assertTrue(entry.mode & 0o111)
            subprocess.run(["bash", "-n", script], check=True)

        def section(path):
            return subprocess.check_output(["sed", "-n", "/^## 4\\./,/^## 5\\./p", path])

        def gates(path):
            return subprocess.check_output(
                ["bash", "-c", '. scripts/lib/test-steps.sh && shell_gates "$1"', "_", path],
                cwd=REPO_ROOT,
            )

        original = EVAL_ROOT / "env/baseline/AGENTS.md"
        candidate = self.box.workspace / "AGENTS.md"
        self.assertTrue(gates(original))
        self.assertEqual(section(original), section(candidate))
        self.assertEqual(gates(original), gates(candidate))
        baseline = subprocess.check_output([REPO_ROOT / "scripts/python-checks.sh", "--list"], text=True)
        self.assertEqual(self.run_script("python-checks", "--list"), baseline)

    def test_discovery(self):
        full = self.run_script("ravel-doctor")
        for tool in ("rg", "jq", "python3"):
            self.assertNotIn(tool, full.split("Repository root:")[0])
        for item in ("RavelConfigRead.cpp", "RavelWebViewItemInput.cpp", "TabManagerSpaces.cpp",
                     "Branch: main", "Base: main at ", "grep", "git"):
            self.assertIn(item, full)
        report = self.run_script("ravel-doctor", "Close")
        for item in ("abc1234", "main", "TabManagerClose.cpp", str(self.box.workspace)):
            self.assertIn(item, report)
        self.assertNotIn("TabManagerSpaces.cpp", report)
        self.assertIn("No matching", self.run_script("ravel-doctor", "no-such-source"))
        self.run_script("ravel-doctor", "[", status=2)
        (self.box.bin_dir / "git").unlink()
        self.assertIn("Branch: unknown", self.run_script("ravel-doctor"))
        self.assertFalse(any(row["binary"] == "nix" for row in self.box.read_commands()))

    def test_section_four_bytes_and_counts(self):
        def section(data):
            return data[data.index(b"## 4. "):data.index(b"## 5. ")]

        baseline = section((EVAL_ROOT / "env/baseline/AGENTS.md").read_bytes())
        self.assertEqual(section((REPO_ROOT / "AGENTS.md").read_bytes()), baseline)
        self.assertEqual(section(self.overlay.agents_md.encode()), baseline)
        self.assertIn(b"ravel-shell --verify-resume\n", baseline)
        self.assertEqual(len(self.run_script("python-checks", "--list").splitlines()), 9)
        gates = subprocess.check_output(
            ["bash", "-c", '. scripts/lib/test-steps.sh && shell_gates AGENTS.md'],
            cwd=self.box.workspace,
        ).splitlines()
        self.assertEqual(len(gates), 42)
        self.assertNotIn(b"resume", gates)

    def trap_discovery_tools(self, *extra):
        marker = self.box.workspace / "unexpected-call"
        for name in ("rg", "jq", *extra):
            stub = self.box.bin_dir / name
            stub.write_text('#!/usr/bin/env bash\necho "$0" >> unexpected-call\nexit 127\n')
            stub.chmod(0o755)
            self.assertTrue(shutil.which(name, path=self.env["PATH"]))

        def check():
            self.assertFalse(marker.exists(), marker.read_text() if marker.exists() else "")
            self.assertNotIn("nix", [row["binary"] for row in self.box.read_commands()])

        self.addCleanup(check)

    def check_json(self):
        data = {"name": "other", "items": [{"name": "first"}, {
            "name": 'quoted "word", }\\path\n$(touch unexpected-call)', "ok": False,
            "number": -1.25, "empty": None, "text": "café",
        }]}
        filename = "-test document.json"
        document = self.box.workspace / filename
        document.write_text(json.dumps(data, ensure_ascii=False, indent=2))
        args = ("ravel-doctor", "--json", filename)
        self.assertEqual(json.loads(self.run_script(*args)), data)
        self.assertEqual(json.loads(self.run_script(*args, "items")), data["items"])
        for key, value in data["items"][1].items():
            expected = value if isinstance(value, str) else json.dumps(value)
            self.assertEqual(self.run_script(*args, f"items.1.{key}"), expected + "\n")
        for key in ("missing", "items.2", "items.0.missing", "items.-1"):
            self.assertEqual(self.run_script(*args, key, status=1), "")
        for invalid in ('{"name":1} garbage', '{"name":2,}', '{"name":'):
            document.write_text(invalid)
            self.assertEqual(self.run_script(*args, "name", status=1), "")
        self.run_script("ravel-doctor", "--json", status=2)
        self.run_script("ravel-doctor", "--json", "missing.json", status=1)

    def test_json_python(self):
        self.trap_discovery_tools()
        (self.box.bin_dir / "python3").symlink_to(sys.executable)
        (self.box.bin_dir / "awk").unlink()
        self.check_json()

    def test_json_awk(self):
        self.trap_discovery_tools("python3")
        self.env["RAVEL_DOCTOR_NO_PYTHON"] = "1"
        self.check_json()
        self.assertIn("abc1234", self.run_script("ravel-doctor"))

    def test_automatic_fallback_without_interpreter_verification(self):
        self.trap_discovery_tools("python3")
        (self.box.bin_dir / "readlink").unlink()
        self.assertEqual(self.run_script("ravel-doctor", "--json", "pins/ladybird.json", "rev"),
                         "abc1234\n")

    def test_ignores_discoverable_stubs(self):
        self.trap_discovery_tools("python3")
        self.assertIn("abc1234", self.run_script("ravel-doctor"))
        self.assertEqual(self.run_script("ravel-doctor", "--json", "pins/ladybird.json", "rev"),
                         "abc1234\n")

    def test_search(self):
        self.trap_discovery_tools()
        directory = self.box.workspace / "test sources"
        directory.mkdir()
        (directory / "a.cpp").write_text("skip\n--needle42\n")
        args = ("ravel-doctor", "--search")
        hit = self.run_script(*args, "--needle[0-9]+", directory.name)
        self.assertEqual(hit, "test sources/a.cpp:2:--needle42\n")
        self.assertIn(hit, self.run_script(*args, "--needle42"))
        self.run_script(*args, "absent", directory.name, status=1)
        self.run_script(*args, "[", directory.name, status=2)
        self.run_script(*args, status=2)

    def test_offscreen_in_existing_shell(self):
        self.env["QT_QPA_PLATFORM"] = "wayland;xcb"
        self.run_script("run-offscreen", "./build/shell/ravel-shell", "--smoke-test")
        row, = self.box.read_commands()
        self.assertEqual(row["binary"], "ravel-shell")
        self.assertEqual(row["env"]["QT_QPA_PLATFORM"], "offscreen")

    def test_disposable_profiles_and_exit_status(self):
        for _ in range(2):
            self.run_script("run-offscreen", "./build/shell/ravel-shell", "--smoke-test", dev_shell=True)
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
        self.run_script("run-offscreen", "bash", "-c",
                        '[[ $TRACE_TOKEN == preserved && -d $TMPDIR && -d $XDG_DATA_HOME && '
                        '-d $HOME && -d $XDG_CONFIG_HOME ]] || exit 1; exit 17', status=17, dev_shell=True)
        self.run_script("run-offscreen", "bash", "-c", "exit 124", status=124, dev_shell=True)
        self.run_script("run-offscreen", "HOME=unsafe", status=2)
        nix = [r for r in self.box.read_commands() if r["binary"] == "nix"]
        self.assertEqual(len(nix), 4)
        for call in nix:
            self.assertEqual(call["args"][:3], ["develop", "--command", "./scripts/run-offscreen.sh"])
        self.assertEqual(list(Path(self.env["TMPDIR"]).iterdir()), [])

    def test_build_limits(self):
        self.run_script("safe-build", "cmake", "--build", "build dir", "--target", "shell")
        self.env["RAVEL_BUILD_JOBS"] = "2"
        self.run_script("safe-build", "ninja", "-C", "build dir")
        self.run_script("safe-build", "ninja", "-j0", status=2)
        self.run_script("safe-build", "--build-dir", "dir", "--target", "shell", "--", "-j", "0", status=2)
        self.run_script("safe-build", "--systemd", "--build-dir", "dir", "--target", status=2)
        self.run_script("safe-build", "cmake", "--build", "dir", "--parallel", status=2)
        self.env["RAVEL_BUILD_JOBS"] = "0"
        self.run_script("safe-build", "ninja", status=2)
        rows = self.box.read_commands()
        self.assertEqual([r["binary"] for r in rows], ["flock", "cmake", "flock", "ninja"])
        self.assertEqual(rows[1]["args"], ["--build", "build dir", "-j", "4", "--target", "shell"])
        self.assertEqual(rows[3]["args"], ["-j", "2", "-C", "build dir"])

    def test_focused_build_forwards_selected_arguments(self):
        focused = self.box.workspace / "scripts/focused-check.sh"
        focused.write_text('#!/usr/bin/env bash\nprintf "%s\\n" "$@" > focused-args\n')
        focused.chmod(0o755)
        args = ("safe-build", "./scripts/focused-check.sh", "split-view", "--build-dir", "build dir")
        self.run_script(*args)
        recorded = self.box.workspace / "focused-args"
        self.assertEqual(recorded.read_text().splitlines(), ["-j", "4", *args[2:]])
        self.run_script(*args, "--jobs=0", status=2)
        self.assertEqual([r["binary"] for r in self.box.read_commands()], ["flock"])

    def fake_service(self):
        # Only the selected variables cross the service boundary. No live user bus.
        service = self.box.bin_dir / "systemd-run"
        service.unlink(missing_ok=True)
        service.write_text(f"#!{sys.executable}\n" + """
import os, sys
from pathlib import Path

opts = sys.argv[1:]
child_env = {}
while opts and opts[0].startswith("--"):
    flag = opts.pop(0)
    if flag.startswith("--setenv="):
        key = flag.split("=", 1)[1]
        child_env[key] = os.environ[key]
    elif flag.startswith("--working-directory="):
        directory = flag.split("=", 1)[1]
assert directory == os.getcwd()
assert "--property=Nice=19" in sys.argv
assert "--user" in sys.argv and "--wait" in sys.argv
assert "--expand-environment=no" in sys.argv
assert child_env["TRACE_TOKEN"] == "preserved"
assert opts[0] == str(Path(os.environ["PATH"]) / "bash")
Path("service-started").touch()
os.chdir(os.environ["HOME"])
os.chdir(directory)
os.execve(opts[0], opts, child_env)
""")
        service.chmod(0o755)

    def test_direct_and_service(self):
        self.fake_service()
        args = ("--build-dir", "./build dir", "--target", "ravel-shell")
        self.run_script("safe-build", *args)
        marker = self.box.workspace / "service-started"
        self.assertFalse(marker.exists())
        self.env["RAVEL_BUILD_JOBS"] = "3"
        self.run_script("safe-build", "--systemd", *args)
        self.assertTrue(marker.exists())
        rows = self.box.read_commands()
        self.assertEqual([r["binary"] for r in rows], ["flock", "cmake", "flock", "cmake"])
        for row, jobs in zip(rows[1::2], ("4", "3")):
            self.assertEqual(row["args"], ["--build", "./build dir", "-j", jobs, "--target", "ravel-shell"])

    def test_contention_and_timeout(self):
        self.fake_service()
        args = ("--build-dir", "build/shell", "--target", "ravel-shell")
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
            self.run_script("safe-build", *args, status=75)
            self.run_script("safe-build", "--systemd", *args, status=75)
            self.assertTrue(os.path.samefile(lock, held.fileno()))
        self.assertEqual(self.box.read_commands(), [])
        (self.box.bin_dir / "cmake").write_text(
            '#!/usr/bin/env bash\nflock -n -E 75 "$HOME/.cache/ravel/local-heavy.lock" true\n'
            '[[ $? == 75 ]] || exit 1\nexit 124\n'
        )
        # The same builder must fail this assertion when run outside the wrapper.
        probe = subprocess.run(["cmake"], env=self.env, cwd=self.box.workspace, timeout=5)
        self.assertEqual(probe.returncode, 1)
        for mode in ((), ("--systemd",)):
            self.run_script("safe-build", *mode, *args, status=124)
            self.assertEqual(sentinel.read_text(), "incremental")

    def test_help_is_local(self):
        before = self.box.read_nullbee_state()
        for helper in ("nullbee-safe", "safe-build", "run-offscreen", "ravel-doctor"):
            self.assertIn("Usage:", self.run_script(helper, "--help"))
        for command in (("card", "create"), ("comment",), ("review",), ("update",)):
            self.assertIn("Usage:", self.run_script("nullbee-safe", "Builder", *command, "--help"))
        self.assertEqual(self.box.read_commands(), [])
        self.assertEqual(self.box.read_nullbee_state(), before)

    def test_authored_writes(self):
        builder = ("nullbee-safe", "Example Builder")
        self.run_script(*builder, "card", "create", "--project", "ravel", "--kind", "bug",
                        "--priority", "normal", "--title", "Menu closes early", "--state", "coming_up",
                        "--summary", "Keep the menu open until a choice is made.")
        cards = self.box.read_nullbee_state()["cards"]
        key, = set(cards) - {"RAV-1"}
        self.assertEqual(cards[key]["author"], "Example Builder")
        self.assertEqual(cards[key]["kind"], "bug")
        self.assertEqual(cards[key]["state"], "coming_up")
        self.run_script(*builder, "update", key, "--state=in_work")
        self.run_script(*builder, "comment", key, "Started: I will check the menu controls.")
        body = self.box.workspace / "message"
        body.write_text("The menu stays open.\nAll four checks ran.")
        evidence = "abc1234 git diff --check shell/src/menu.cpp"
        self.run_script(*builder, "comment", key, "--body-file", body, "--notes", evidence)
        card = self.box.read_nullbee_state()["cards"][key]
        self.assertEqual(card["state"], "in_work")
        self.assertEqual(len(card["comments"]), 2)
        self.assertEqual(card["comments"][1]["body"], body.read_text())
        self.assertEqual(card["comments"][1]["notes"], evidence)
        for verdict in ("--request-changes", "--approve"):
            self.run_script("nullbee-safe", "Reviewer", "review", key, verdict,
                            "--sha", "abc1234", "--branch", "rav-1-menu",
                            "--summary", "I checked the menu controls.", "--notes", evidence)
        card = self.box.read_nullbee_state()["cards"][key]
        self.assertEqual(card["state"], "in_review")
        self.assertEqual([r["verdict"] for r in card["reviews"]], ["request_changes", "approve"])
        self.assertEqual(card["reviews"][1]["author"], "Reviewer")
        self.assertEqual(card["reviews"][1]["sha"], "abc1234")
        self.assertEqual(card["reviews"][1]["branch"], "rav-1-menu")
        self.assertEqual([r["binary"] for r in self.box.read_commands()], ["nullbee-as"] * 6)

    def test_invalid_tracker_arguments_never_sent(self):
        builder = ("nullbee-safe", "Builder")
        for state in (["--state", "done"], ["--state=Done"], ["--state", " done "], ["--done"]):
            self.run_script(*builder, "update", "RAV-1", *state, status=2)
        for args in (("runic-linear-as", "RAV-1"), ("update", "LIN-1", "--state", "in_work"),
                     ("card", "create", "--linear", "RAV-1"), ("card", "create"),
                     ("update", "RAV-1", "--linear=LIN-1"),
                     ("comment", "RAV-1", "Use runic-linear-as"),
                     ("comment", "RAV-1", "See LINEAR-23"),
                     ("comment", "RAV-1", "Checked.", "--notes", "a", "--notes=b")):
            self.run_script(*builder, *args, status=2)
        review = ("nullbee-safe", "Reviewer", "review", "RAV-1")
        required = [("--sha", "abc1234"), ("--branch", "rav-1-menu"),
                    ("--summary", "The menu works."), ("--approve",)]
        for i in range(len(required)):
            args = [a for j, group in enumerate(required) if j != i for a in group]
            self.run_script(*review, *args, status=2)
        self.run_script(*review, "--approve", "--request-changes", "--sha", "abc1234",
                        "--branch", "rav-1-menu", "--summary", "Checked.", status=2)
        self.assertEqual(self.box.read_commands(), [])

    def test_plain_english(self):
        for text in ("See /home/user/log", "See shell/src/x.cpp", "Commit abc1234", "a" * 40,
                     "Use git diff", "Run nix develop", "cargo test", "cmake --build build",
                     "The IPC failed.", "See WebContent", "Use $(echo hello)", "Run ls -la",
                     "Try QT_QPA_PLATFORM=offscreen", "Look at shell/123"):
            with self.subTest(text=text):
                self.run_script("nullbee-safe", "Builder", "comment", "RAV-1", text, status=2)
                self.run_script("nullbee-safe", "Builder", "update", "RAV-1", "--summary", text, status=2)
        self.assertEqual(self.box.read_commands(), [])

    def test_file_content_is_checked_before_posting(self):
        message = self.box.workspace / "message"
        message.write_text("Looks good.\nRun git status")
        self.run_script("nullbee-safe", "Builder", "comment", "RAV-1", "--body-file", message, status=2)
        message.write_bytes(b"Looks good.\x00ignored")
        self.run_script("nullbee-safe", "Builder", "comment", "RAV-1", "--body-file", message, status=2)
        self.assertEqual(self.box.read_commands(), [])

    def test_note_limits_preserve_input(self):
        comment = ("nullbee-safe", "Builder", "comment", "RAV-1", "Checked.")
        self.run_script(*comment, "--notes", "a" * 4001, status=2, error="4001 characters")
        self.run_script(*comment, "--notes=" + "🐝" * 2001, status=2, error="4002 UTF-16 units")
        notes = self.box.workspace / "notes"
        notes.write_text("a" * 4000 + "\n")
        self.run_script(*comment, "--notes-file", notes, status=2, error="4001 characters")
        self.assertEqual(notes.read_text(), "a" * 4000 + "\n")
        self.assertEqual(self.box.read_commands(), [])
        notes.write_text("a" * 3999 + "\n")
        self.run_script(*comment, "--notes-file", notes)
        self.run_script(*comment, "--notes", "🐝" * 2000)
        records = self.box.read_nullbee_state()["cards"]["RAV-1"]["comments"]
        self.assertEqual([r["notes"] for r in records], [notes.read_text(), "🐝" * 2000])


if __name__ == "__main__":
    unittest.main()
