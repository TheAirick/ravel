#!/usr/bin/env python3
"""Produce the same third-party Rust inventory for all package formats."""
import sys
import tomllib
from pathlib import Path

print("Third-party Rust packages in Ravel's lockfile")
print("Source, authors and licensing information for each version:\n")
for crate in tomllib.loads(Path(sys.argv[1]).read_text())["package"]:
    if "source" in crate:
        name, version = crate["name"], crate["version"]
        print(f"{name} {version}  https://crates.io/crates/{name}/{version}")
