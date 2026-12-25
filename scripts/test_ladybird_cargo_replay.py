#!/usr/bin/env python3
"""Ladybird builds its Rust crates from a recording of cargo (LADYBIRD_CARGO_REPLAY, its default since
Dec 25 2026). Two things in Ravel's engine recipes depend on how it does that (RAV-59):

- cargo starts Meta/CargoReplay/recorder.py itself, and the Nix sandbox has no /usr/bin/env for its
  first line. flake.nix points it at the build's python3; without that the engine doesn't configure.
- The Rust commands, with their CPU flags, are in cargo/replay/commands/*.sh, not in the ninja files.
  The check that nothing is built for the build machine's own CPU (RAV-55) has to read both, in
  flake.nix and in the AUR package.

This takes those pieces of shell out of the real files and runs them on small made-up folders. No Nix,
network, engine or compiler needed: `python3 scripts/test_ladybird_cargo_replay.py` takes about a second.
It doesn't show that the engine builds; only building it does.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FLAKE = ROOT / "flake.nix"
PKGBUILD = ROOT / "packaging/aur/ravel-browser/PKGBUILD"

ENV_LINE = "#!/usr/bin/env python3"
STORE_LINE = "#!/nix/store/made-up-python3/bin/python3"
# What nixpkgs' patchShebangs does to such a line. Like the real one, it takes only executable files, and
# leaves the line as it is, without an error, when the interpreter isn't on the PATH.
PATCH_SHEBANGS = f"""
patchShebangs() {{
  printf '%s\\n' "$*" >> "$CALLS"
  shift
  [ -z "${{NO_PYTHON:-}}" ] || return 0
  find "$@" -type f -perm -0100 -exec sed -i '1s|^{ENV_LINE}$|{STORE_LINE}|' {{}} +
}}
"""


def piece(text, first_line, what):
    """The `if` that starts with first_line (a regex), up to the `fi` with the same indent."""
    found = re.findall(rf"^(?P<all>(?P<indent> +){first_line}\n.*?^(?P=indent)fi\n)", text, re.M | re.S)
    if len(found) != 1:
        raise AssertionError(f"expected one {what}, found {len(found)}; has it moved? Update this test")
    if "${" in found[0][0]:
        raise AssertionError(f"{what} uses a Nix value, which this test doesn't know")
    return found[0][0]


def flake_interpreter_fix():
    return piece(FLAKE.read_text(), r"if \[ -d Meta/CargoReplay \]; then", "fix for Meta/CargoReplay in flake.nix")


def cpu_checks():
    """Each recipe's check, and the folder it expects the build in."""
    flake = piece(FLAKE.read_text(), r"if grep [^\n]*target-cpu=native[^\n]*; then", "CPU check in flake.nix")
    package = piece(PKGBUILD.read_text(), r"if \{", "CPU check in the PKGBUILD")
    return {"flake.nix": (flake, "."), "PKGBUILD": (package, "Build/release")}


def run(shell, cwd, **env):
    # In a function, as in both recipes: the PKGBUILD's stops with `return`.
    script = f"{PATCH_SHEBANGS}\nrecipe() {{\n{shell}\n}}\nrecipe || exit 1\n"
    return subprocess.run(["bash", "-c", script], cwd=cwd, capture_output=True, text=True,
                          env={"PATH": os.environ["PATH"], "LC_ALL": "C", **env})


class Folder(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="ravel-cargo-replay-")
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)

    def write(self, path, text, mode=0o644):
        file = self.tmp / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(text)
        file.chmod(mode)
        return file


class Interpreter(Folder):
    def setUp(self):
        super().setUp()
        self.calls = self.tmp / "calls"
        self.source = self.tmp / "source"
        self.source.mkdir()

    def add_replay(self):
        for name in ("generate.py", "record.py", "recorder.py"):
            self.write(f"source/Meta/CargoReplay/{name}", f"{ENV_LINE}\nprint('{name}')\n", 0o755)
        self.write("source/Meta/CargoReplay/units.py", "# Only imported.\n")
        self.write("source/Meta/ladybird.py", f"{ENV_LINE}\n", 0o755)

    def fix(self, **env):
        return run(flake_interpreter_fix(), self.source, CALLS=str(self.calls), **env)

    def test_a_source_without_the_folder_is_left_alone(self):
        self.write("source/Meta/ladybird.py", f"{ENV_LINE}\n", 0o755)
        done = self.fix()
        self.assertEqual((done.returncode, done.stderr), (0, ""))
        self.assertFalse(self.calls.exists())

    def test_the_scripts_cargo_starts_get_the_builds_python(self):
        self.add_replay()
        done = self.fix()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.calls.read_text(), "--build Meta/CargoReplay\n")
        recorder = self.source / "Meta/CargoReplay/recorder.py"
        self.assertEqual(recorder.read_text(), f"{STORE_LINE}\nprint('recorder.py')\n")
        self.assertTrue(os.access(recorder, os.X_OK))
        # Nothing else in the source changes.
        self.assertEqual((self.source / "Meta/ladybird.py").read_text(), f"{ENV_LINE}\n")

    def test_a_script_that_still_cannot_start_stops_the_build_and_says_why(self):
        self.add_replay()
        done = self.fix(NO_PYTHON="1")
        self.assertEqual(done.returncode, 1)
        self.assertIn("Meta/CargoReplay still starts through /usr/bin/env", done.stderr)

    def test_replay_stays_on(self):
        for recipe in (FLAKE, PKGBUILD):
            self.assertNotRegex(recipe.read_text(), r'LADYBIRD_CARGO_REPLAY(:BOOL)?(=|" )(OFF|FALSE|false|0)')


class CpuCheck(Folder):
    PORTABLE = "clang++ -march=x86-64-v2 -c a.cpp\n"

    def result(self, recipe, ninja, replay=None):
        shell, build = cpu_checks()[recipe]
        self.write(f"{recipe}/{build}/build.ninja", ninja)
        if replay is not None:
            self.write(f"{recipe}/{build}/cargo/replay/commands/0123456789abcdef.sh", replay)
        done = run(shell, self.tmp / recipe)
        self.assertEqual("still uses -march=native" in done.stderr, done.returncode != 0, done.stderr)
        return done.returncode

    def test_portable_builds_pass(self):
        for recipe in cpu_checks():
            with self.subTest(recipe=recipe, build="cargo"):
                self.assertEqual(self.result(recipe, self.PORTABLE), 0)
            with self.subTest(recipe=recipe, build="cargo replay"):
                self.assertEqual(self.result(recipe, self.PORTABLE, "rustc -Ctarget-cpu=x86-64-v2 lib.rs\n"), 0)

    def test_native_cpp_in_the_ninja_files_is_found(self):
        for recipe in cpu_checks():
            with self.subTest(recipe=recipe):
                self.assertEqual(self.result(recipe, "clang++ -march=native -c a.cpp\n"), 1)

    def test_native_rust_in_the_ninja_files_is_found(self):
        for recipe in cpu_checks():
            with self.subTest(recipe=recipe):
                self.assertEqual(self.result(recipe, "env RUSTFLAGS=-Ctarget-cpu=native cargo rustc\n"), 1)

    def test_native_rust_in_the_replayed_commands_is_found(self):
        for recipe in cpu_checks():
            with self.subTest(recipe=recipe):
                self.assertEqual(self.result(recipe, self.PORTABLE, "rustc -Ctarget-cpu=native lib.rs\n"), 1)


if __name__ == "__main__":
    unittest.main()
