#!/usr/bin/env python3
"""Offline Flatpak permission, provenance and patch parity checks."""
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "packaging/flatpak"
VENDOR = APP / "ladybird"
MODULES = VENDOR / "Meta/CMake/flatpak"
MANIFEST = (APP / "com.ravelbrowser.ravel.yml").read_text()


def objects(node):
    if isinstance(node, dict):
        yield node
        node = node.values()
    elif not isinstance(node, list):
        return
    for child in node:
        yield from objects(child)


class Flatpak(unittest.TestCase):
    def test_permissions(self):
        flags = MANIFEST.split("finish-args:")[1].split("cleanup:")[0]
        self.assertEqual(re.findall(r"--filesystem=\S+", flags), ["--filesystem=xdg-download"])
        self.assertNotRegex(flags, r"--allow=devel|--talk-name=org.freedesktop.Flatpak|--socket=session-bus")

    def test_pins_and_patches(self):
        rev = json.loads((ROOT / "pins/ladybird.json").read_text())["rev"]
        self.assertEqual((VENDOR / "PIN").read_text().strip(), rev)
        self.assertIn(f"commit: {rev}\n        dest: ladybird-src", MANIFEST)
        engine = json.loads((MODULES / "ladybird-engine.json").read_text())
        sources = next(m["sources"] for m in engine["modules"] if m["name"] == "Ladybird")
        self.assertEqual(sources[0]["commit"], rev)
        patches = [MODULES / s["path"] for s in sources if isinstance(s, dict) and s["type"] == "patch"]
        expected = sorted((ROOT / "pins/ladybird-patches").glob("[0-9][0-9][0-9][0-9]-*.patch"))
        self.assertEqual([(p.name, p.read_bytes()) for p in patches], [(p.name, p.read_bytes()) for p in expected])
        self.assertIn(json.loads((ROOT / "pins/content-blocker-lists.json").read_text())["rev"], MANIFEST)
        self.assertIn("--out /app/share/ravel/content-blocking", MANIFEST)

    def test_rust_flags(self):
        rust = MANIFEST.split("- name: ravel-rust")[1].split("build-commands:")[0]
        self.assertIn("RUSTFLAGS: --remap-path-prefix=/run/build/ravel-rust=. -C link-arg=-Wl,-z,relro,-z,now", rust)

    def test_git_sources(self):
        sources = [s for p in MODULES.rglob("*.json") for s in objects(json.loads(p.read_text()))
                   if s.get("type") == "git"]
        self.assertGreaterEqual(len(sources), 19)
        for source in sources:
            self.assertRegex(source.get("commit", ""), r"^[0-9a-f]{40}$", source)
            self.assertFalse({"tag", "branch"} & source.keys(), source)


if __name__ == "__main__":
    unittest.main()
