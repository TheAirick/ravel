#!/usr/bin/env python3
"""Offline unit tests for scripts/lib/stamp_arch_pkgbuild.py."""

from __future__ import annotations

import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
STAMPER = ROOT / "scripts" / "lib" / "stamp_arch_pkgbuild.py"
SRC_PKGBUILD = ROOT / "packaging" / "aur" / "ravel-browser" / "PKGBUILD"
BIN_PKGBUILD = ROOT / "packaging" / "aur" / "ravel-browser-bin" / "PKGBUILD"


def copy_fixture(tmpdir: Path) -> tuple[Path, Path]:
    pins = tmpdir / "pins"
    pins.mkdir(parents=True)
    shutil.copy2(ROOT / "pins" / "ladybird.json", pins / "ladybird.json")
    shutil.copy2(ROOT / "pins" / "content-blocker-lists.json", pins / "content-blocker-lists.json")
    pkgbuild = tmpdir / "PKGBUILD"
    shutil.copy2(SRC_PKGBUILD, pkgbuild)
    return tmpdir, pkgbuild


def check_prepare_pin_match(repo_dir: Path, pkgbuild: Path) -> None:
    subprocess.run(["bash", "-n", str(pkgbuild)], check=True)
    script = (
        f'source "{pkgbuild}"\n'
        f'cd "{repo_dir}"\n'
        'pinned="$(python3 -c \'import json; print(json.load(open("pins/ladybird.json"))["rev"])\')"\n'
        'test "$pinned" = "$_ladybird_rev"\n'
        'pinned_lists="$(python3 -c \'import json; print(json.load(open("pins/content-blocker-lists.json"))["rev"])\')"\n'
        'test "$pinned_lists" = "$_easylist_rev"\n'
    )
    subprocess.run(["bash", "-euo", "pipefail", "-c", script], check=True)


class TestStampArchPkgbuild(unittest.TestCase):
    def test_source_package_builds_outside_the_checkout(self) -> None:
        """RAV-198: a build folder inside the checkout makes every version label say +dev."""
        text = SRC_PKGBUILD.read_text(encoding="utf-8")
        self.assertIn('cmake -S shell -B "$srcdir/build-shell"', text)
        self.assertNotRegex(text, r"(-B|--build|--install) build-shell|\./build-shell")

    def test_ladybird_pin_bump_stamps_rev_and_keeps_easylist_sha(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo_dir, pkgbuild = copy_fixture(Path(tmp))
            orig_el_rev = json.loads((repo_dir / "pins" / "content-blocker-lists.json").read_text())["rev"]
            orig_text = pkgbuild.read_text(encoding="utf-8")
            lb_path = repo_dir / "pins" / "ladybird.json"
            lb_data = json.loads(lb_path.read_text(encoding="utf-8"))
            fake_lb_rev = "a" * 40
            lb_data["rev"] = fake_lb_rev
            lb_path.write_text(json.dumps(lb_data, indent=2), encoding="utf-8")

            res = subprocess.run(
                [
                    "python3",
                    str(STAMPER),
                    "--root",
                    str(repo_dir),
                    "--pkgbuild",
                    str(pkgbuild),
                    "--rel-ver",
                    "0.1.0-nightly.10",
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertIn("(unchanged)", res.stdout)
            updated = pkgbuild.read_text(encoding="utf-8")
            self.assertIn("\n_release_ver=0.1.0-nightly.10\n", updated)
            self.assertIn("\npkgver=0.1.0nightly.10\n", updated)
            self.assertIn(f"\n_ladybird_rev={fake_lb_rev}\n", updated)
            self.assertIn(f"\n_easylist_rev={orig_el_rev}\n", updated)
            for line in orig_text.splitlines():
                if line.startswith("sha256sums="):
                    self.assertIn(f"\n{line}\n", updated)
                    break
            check_prepare_pin_match(repo_dir, pkgbuild)

    def test_easylist_pin_bump_refreshes_sha256(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo_dir, pkgbuild = copy_fixture(Path(tmp))
            el_path = repo_dir / "pins" / "content-blocker-lists.json"
            el_data = json.loads(el_path.read_text(encoding="utf-8"))
            fake_el_rev = "b" * 40
            el_data["rev"] = fake_el_rev
            el_path.write_text(json.dumps(el_data, indent=2), encoding="utf-8")

            fake_tar = Path(tmp) / "fake-easylist.tar.gz"
            payload = b"fake easylist tarball contents for RAV-173 test"
            fake_tar.write_bytes(payload)
            want_sha = hashlib.sha256(payload).hexdigest()

            res = subprocess.run(
                [
                    "python3",
                    str(STAMPER),
                    "--root",
                    str(repo_dir),
                    "--pkgbuild",
                    str(pkgbuild),
                    "--rel-ver",
                    "0.1.0-nightly.10",
                    "--easylist-url",
                    fake_tar.as_uri(),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertIn("(refreshed)", res.stdout)
            updated = pkgbuild.read_text(encoding="utf-8")
            self.assertIn(f"\n_easylist_rev={fake_el_rev}\n", updated)
            self.assertIn(f"\nsha256sums=('SKIP' 'SKIP' '{want_sha}')\n", updated)
            check_prepare_pin_match(repo_dir, pkgbuild)

    def test_current_repo_pins_unchanged(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo_dir, pkgbuild = copy_fixture(Path(tmp))
            res = subprocess.run(
                [
                    "python3",
                    str(STAMPER),
                    "--root",
                    str(repo_dir),
                    "--pkgbuild",
                    str(pkgbuild),
                    "--rel-ver",
                    "0.1.0-nightly.8",
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertIn("(unchanged)", res.stdout)
            check_prepare_pin_match(repo_dir, pkgbuild)

    def test_aur_update_modes_bin_src_and_read_easylist(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            bin_pkg = tmp_path / "PKGBUILD.bin"
            src_pkg = tmp_path / "PKGBUILD.src"
            shutil.copy2(BIN_PKGBUILD, bin_pkg)
            shutil.copy2(SRC_PKGBUILD, src_pkg)

            # --mode pkgver
            pv = subprocess.run(
                [sys.executable, str(STAMPER), "--mode", "pkgver", "--rel-ver", "0.1.0-nightly.99"],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertEqual(pv.stdout.strip(), "0.1.0nightly.99")

            # --mode stamp-bin
            fake_sha = "1" * 64
            subprocess.run(
                [
                    sys.executable,
                    str(STAMPER),
                    "--mode",
                    "stamp-bin",
                    "--pkgbuild",
                    str(bin_pkg),
                    "--rel-ver",
                    "0.1.0-nightly.99",
                    "--pkgrel",
                    "2",
                    "--asset-name",
                    "ravel-browser-bin-0.1.0-nightly.99-x86_64.pkg.tar.zst",
                    "--asset-sha",
                    fake_sha,
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            subprocess.run(["bash", "-n", str(bin_pkg)], check=True)
            bin_text = bin_pkg.read_text(encoding="utf-8")
            self.assertIn("\n_release_ver=0.1.0-nightly.99\n", bin_text)
            self.assertIn("\npkgver=0.1.0nightly.99\n", bin_text)
            self.assertIn("\npkgrel=2\n", bin_text)
            self.assertIn('\n_asset="ravel-browser-bin-0.1.0-nightly.99-x86_64.pkg.tar.zst"\n', bin_text)
            self.assertIn(f"\nsha256sums_x86_64=('{fake_sha}')\n", bin_text)

            # --mode stamp-src & --mode read-easylist
            fake_lb = "a" * 40
            fake_el = "b" * 40
            fake_el_sha = "c" * 64
            subprocess.run(
                [
                    sys.executable,
                    str(STAMPER),
                    "--mode",
                    "stamp-src",
                    "--pkgbuild",
                    str(src_pkg),
                    "--rel-ver",
                    "0.1.0-nightly.99",
                    "--pkgrel",
                    "3",
                    "--ladybird-rev",
                    fake_lb,
                    "--easylist-rev",
                    fake_el,
                    "--easylist-sha",
                    fake_el_sha,
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            subprocess.run(["bash", "-n", str(src_pkg)], check=True)
            state = subprocess.run(
                [sys.executable, str(STAMPER), "--mode", "read-easylist", "--pkgbuild", str(src_pkg)],
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertEqual(state.stdout.strip(), f"{fake_el} {fake_el_sha}")


if __name__ == "__main__":
    unittest.main()
