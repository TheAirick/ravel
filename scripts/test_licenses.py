#!/usr/bin/env python3
"""RAV-225: every package Ravel is built as names the licence of the bundled Inter font (OFL-1.1).

Reads the package files only, no build: python3 scripts/test_licenses.py
"""

import re
import subprocess
import sys
import tomllib
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


class FontLicence(unittest.TestCase):
    def test_the_font_and_its_licence_are_there(self):
        self.assertTrue(list((ROOT / "shell/fonts").glob("*.ttf")))
        self.assertIn("SIL OPEN FONT LICENSE Version 1.1", read("shell/fonts/Inter-LICENSE.txt"))

    def test_nix(self):
        # ravel-portable takes ravel's meta and changes only the description.
        flake = read("flake.nix")
        for description in ("Ladybird engine (Qt Quick / QML Wayland shell)", "Ladybird engine"):
            meta = re.search(re.escape(description) + r'";\s+homepage =(.*?)platforms =', flake, re.S)
            self.assertIsNotNone(meta, description)
            self.assertIn("licenses.bsd2", meta[1], description)
            self.assertIn("licenses.ofl", meta[1], description)

    def test_flatpak(self):
        info = ET.parse(ROOT / "packaging/flatpak/com.ravelbrowser.ravel.metainfo.xml")
        self.assertEqual(info.findtext("project_license"), "BSD-2-Clause AND OFL-1.1 AND ISC AND MIT AND (GPL-3.0-or-later OR CC-BY-SA-3.0)")

    def test_crate_notice(self):
        notice = subprocess.check_output([sys.executable, ROOT / "packaging/scripts/crate-notice.py",
                                          ROOT / "Cargo.lock"], text=True)
        packages = tomllib.loads(read("Cargo.lock"))["package"]
        for package in packages:
            if "source" in package:
                self.assertIn(f"{package['name']} {package['version']}  https://crates.io/", notice)

    def test_arch(self):
        for package in ("ravel-browser", "ravel-browser-bin"):
            licences = re.search(r"^license=\((.*)\)$", read(f"packaging/aur/{package}/PKGBUILD"), re.M)
            for spdx in ("BSD-2-Clause", "OFL-1.1", "ISC", "MIT", "GPL-3.0-or-later", "CC-BY-SA-3.0"):
                self.assertIn(f"'{spdx}'", licences[1], package)
                self.assertIn(f"\tlicense = {spdx}\n", read(f"packaging/aur/{package}/.SRCINFO"), package)


if __name__ == "__main__":
    unittest.main()
