#!/usr/bin/env python3
"""The Ladybird SDK is laid out by two scripts: `ladybirdSdk` in flake.nix (Nix builds, all our
tests) and packaging/scripts/make-ladybird-sdk.sh (AUR and Flatpak source builds). A header added to
only one of them breaks the other's builds, and nothing else here would notice.

This runs both on a made-up engine and compares every file and link they make. No Nix, network,
engine or compiler needed: `python3 scripts/test_ladybird_sdk_scripts.py` takes about a second.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FLAKE = ROOT / "flake.nix"
SCRIPT = ROOT / "packaging/scripts/make-ladybird-sdk.sh"

# Stand-ins that write down what they were asked for, so no engine source is needed.
CP_STUB = '#!/usr/bin/env bash\nprintf "copy of %s\\n" "$1" > "$2"\n'
CBINDGEN_STUB = """#!/usr/bin/env bash
args="$*"
while [ $# -gt 0 ]; do [ "$1" = --output ] && out=$2; shift; done
printf 'cbindgen %s\\n' "$args" > "$out"
"""


def sdk_headers(flake_text):
    """The engine source headers flake.nix copies into the SDK."""
    return re.search(r'\n +ladybirdSdkHeaders = "([^"]+)";\n', flake_text).group(1).split()


def early_check(flake_text):
    """The engine build's check, before it compiles anything, that those headers are there."""
    loop = re.search(r"\n( +)for hdr in \$\{ladybirdSdkHeaders\}; do\n +if .*?\n\1done\n", flake_text, re.S)
    return loop.group(0).replace("${ladybirdSdkHeaders}", " ".join(sdk_headers(flake_text)))


def flake_recipe(flake_text):
    """The shell text of flake.nix's ladybirdSdk, as Nix would hand it to bash, with $engine and
    $src for the two store paths."""
    start = flake_text.index('pkgs.runCommand "ravel-ladybird-sdk-')
    body = re.search(r"\n +''\n(.*?)\n +'';\n", flake_text[start:], re.S).group(1)
    body = body.replace("${ladybirdEngine.src}", "$src").replace("${ladybirdEngine}", "$engine")
    body = body.replace("${ladybirdSdkHeaders}", " ".join(sdk_headers(flake_text)))
    unknown = re.search(r"(?<!'')\$\{[^}]*\}", body)
    if unknown:
        raise AssertionError(f"ladybirdSdk uses {unknown.group(0)}, which this test doesn't know")
    return body.replace("''${", "${").replace("'''", "''")


class Recipes:
    """Both recipes, run on the same made-up engine."""

    def __init__(self, tmp, flake_text, script_text):
        self.tmp = Path(tmp)
        self.stubs = self.tmp / "stubs"
        self.stubs.mkdir()
        for name, text in (("cp", CP_STUB), ("cbindgen", CBINDGEN_STUB)):
            (self.stubs / name).write_text(text)
            (self.stubs / name).chmod(0o755)
        self.engine = self.tmp / "engine"
        self.src = self.tmp / "src"
        (self.src / "Services/RequestServer").mkdir(parents=True)
        for header in sdk_headers(flake_text):
            (self.src / "Services/RequestServer" / header).write_text("engine source header\n")
        self.files = {"flake": self.tmp / "flake.sh", "script": self.tmp / "script.sh"}
        self.files["flake"].write_text(flake_recipe(flake_text))
        self.files["script"].write_text(script_text)
        (self.engine / "include/LibWebView").mkdir(parents=True)
        for part in ("bin", "lib", "libexec", "share"):
            (self.engine / part).mkdir()
        (self.engine / "include/LibWebView/ViewImplementation.h").write_text("engine header\n")

    def run(self, name, out, trace=False):
        env = {"PATH": f"{self.stubs}:{os.environ['PATH']}", "LC_ALL": "C"}
        command = ["bash"] + (["-x"] if trace else []) + [str(self.files[name])]
        if name == "flake":
            env |= {"engine": str(self.engine), "src": str(self.src), "out": str(out)}
        else:
            command += [str(self.engine), str(self.src), str(out)]
        done = subprocess.run(command, env=env, capture_output=True, text=True)
        if done.returncode != 0:
            raise AssertionError(f"the {name} recipe failed:\n{done.stdout}{done.stderr[-2000:]}")
        return done.stderr

    def fill_engine(self):
        """Give the engine every header either recipe asks for (both skip one that isn't there)."""
        wanted, libraries = set(), set()
        for name in self.files:
            log = self.run(name, self.tmp / f"trace-{name}", trace=True)
            wanted |= set(re.findall(r"^\++ link_service_header \S+ (\S+)$", log, re.M))
            libraries |= set(re.findall(r"^\++ write_export_header (\S+) ", log, re.M))
        for path in wanted:
            header = self.engine / "include" / path
            header.parent.mkdir(parents=True, exist_ok=True)
            header.write_text(f"{path}\n")
        for library in libraries | {"LibURL"}:
            (self.engine / "include" / library).mkdir(exist_ok=True)
            (self.engine / "include" / library / "Own.h").write_text("engine header\n")
        return wanted

    def tree(self, name):
        out = self.tmp / f"sdk-{name}"
        self.run(name, out)
        made = {}
        for folder, folders, files in os.walk(out):
            for entry in folders + files:
                path = Path(folder) / entry
                if path.is_symlink():
                    what = "link to " + os.readlink(path)
                elif path.is_dir():
                    what = "folder"
                else:
                    what = path.read_text()
                made[str(path.relative_to(out))] = what.replace(str(out), "OUT")
        return made


def differences(flake_text, script_text):
    with tempfile.TemporaryDirectory(prefix="ravel-sdk-") as tmp:
        recipes = Recipes(tmp, flake_text, script_text)
        wanted = recipes.fill_engine()
        flake, script = recipes.tree("flake"), recipes.tree("script")
    found = [f"only flake.nix makes {p}" for p in sorted(flake.keys() - script.keys())]
    found += [f"only make-ladybird-sdk.sh makes {p}" for p in sorted(script.keys() - flake.keys())]
    found += [f"{p} differs" for p in sorted(flake.keys() & script.keys()) if flake[p] != script[p]]
    return found, wanted, flake


class LadybirdSdkRecipes(unittest.TestCase):
    maxDiff = None

    @classmethod
    def setUpClass(cls):
        cls.flake = FLAKE.read_text()
        cls.script = SCRIPT.read_text()

    def test_both_make_the_same_sdk(self):
        found, wanted, made = differences(self.flake, self.script)
        self.assertEqual(found, [], "\n".join(["the two SDK recipes differ:"] + found))
        # The comparison means nothing if the recipes were barely read.
        self.assertGreater(len(wanted), 30)
        for header in ("LibWeb/Export.h", "RequestServer/IsPrivate.h", "LibURL/RustFFI.h",
                       "WebContent/WebContentClientEndpoint.h"):
            self.assertIn(f"include/{header}", made)

    def test_a_header_missing_from_the_script_is_found(self):
        without = re.sub(r"for h in ScreenCaptureTypes DisplayCaptureRequest; do\n.*?\ndone\n", "",
                         self.script, flags=re.S)
        self.assertTrue(without != self.script, "nothing was taken out")
        found, _, _ = differences(self.flake, without)
        self.assertIn("only flake.nix makes include/LibScreenCapture/ScreenCaptureTypes.h", found)
        self.assertIn("only flake.nix makes include/LibScreenCapture/DisplayCaptureRequest.h", found)

    def test_a_header_missing_from_the_flake_is_found(self):
        without = re.sub(r"\n +link_service_header WebContent \S+/WebUIClientEndpoint\.h", "", self.flake)
        self.assertTrue(without != self.flake, "nothing was taken out")
        found, _, _ = differences(without, self.script)
        self.assertIn("only make-ladybird-sdk.sh makes include/WebContent/WebUIClientEndpoint.h", found)

    def test_a_changed_export_macro_is_found(self):
        changed = self.script.replace("write_export_header LibGC GC_API", "write_export_header LibGC GC_EXPORT")
        self.assertTrue(changed != self.script, "nothing was changed")
        found, _, _ = differences(self.flake, changed)
        self.assertIn("include/LibGC/Export.h differs", found)

    def test_a_header_the_engine_dropped_stops_both_early_and_names_both(self):
        for gone in sdk_headers(self.flake):
            with self.subTest(gone=gone), tempfile.TemporaryDirectory(prefix="ravel-sdk-") as tmp:
                recipes = Recipes(tmp, self.flake, self.script)
                check = ["bash", "-c", early_check(self.flake)]
                self.assertEqual(subprocess.run(check, cwd=recipes.src).returncode, 0)
                (recipes.src / "Services/RequestServer" / gone).unlink()
                early = subprocess.run(check, cwd=recipes.src, capture_output=True, text=True)
                self.assertEqual(early.returncode, 1)
                with self.assertRaises(AssertionError) as script:
                    recipes.run("script", recipes.tmp / "sdk")
                for message in (early.stderr, str(script.exception)):
                    self.assertIn(f"Services/RequestServer/{gone}", message)
                    self.assertIn("flake.nix", message)
                self.assertIn("make-ladybird-sdk.sh", early.stderr)
                self.assertIn("update this script", str(script.exception))


if __name__ == "__main__":
    unittest.main()
