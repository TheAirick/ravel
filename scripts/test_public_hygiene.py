#!/usr/bin/env python3
"""Check tracked files, including exported source trees without Git metadata."""
import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PRIVATE = re.compile(
    rb"/home/ch[i]\b|orca[/]workspaces|runic-\d{6,}|nullbee[.]com/f/RAV-\d+|"
    rb"friendsofthreefinger[s][@]gmail[.]com|erik[@]obsidian[.]md", re.I)


class PublicFiles(unittest.TestCase):
    def test_no_private_data(self):
        if (ROOT / ".git").exists():
            paths = (ROOT / p for p in subprocess.check_output(
                ["git", "ls-files", "-z"], cwd=ROOT).decode().split("\0") if p)
        else:
            paths = ROOT.rglob("*")
        bad = []
        for p in paths:
            if not p.is_symlink() and p.is_file() and PRIVATE.search(p.read_bytes()):
                bad.append(str(p.relative_to(ROOT)))
        self.assertEqual(bad, [])


if __name__ == "__main__":
    unittest.main()
