#!/usr/bin/env python3
"""Inspect a built Nix Ravel package without executing any of its binaries."""

import argparse
import os
from pathlib import Path
import re
import subprocess


def output(*args):
    return subprocess.check_output(args, env={**os.environ, "LC_ALL": "C"}, text=True)


def check_elf(path, shell=False):
    header = output("readelf", "-hW", path)
    segments = output("readelf", "-lW", path)
    dynamic = output("readelf", "-dW", path)
    symbols = output("readelf", "-sW", path)
    checks = {
        "PIE": re.search(r"Type:\s+DYN", header) and "INTERP" in segments,
        "NX": re.search(r"GNU_STACK.*\sRW\s", segments),
        "RELRO": "GNU_RELRO" in segments and "BIND_NOW" in dynamic,
        "canary": "__stack_chk_fail" in symbols,
    }
    if shell:
        if "X86-64" in header:
            notes = output("readelf", "-nW", path)
            checks["CET"] = "IBT" in notes and "SHSTK" in notes
        data = path.read_bytes()
        for encoding in ("ascii", "utf-16le"):
            checks[f"prefix-map/{encoding}"] = "/build/source".encode(encoding) not in data
            # The production entry point explicitly unsets RAVEL_TEST_SANDBOX.
            stripped = data.replace("RAVEL_TEST_SANDBOX".encode(encoding), b"")
            checks[f"test hooks/{encoding}"] = "RAVEL_TEST_".encode(encoding) not in stripped
    failed = [name for name, passed in checks.items() if not passed]
    print("FAIL" if failed else "PASS", path, ", ".join(failed or checks))
    return not failed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ravel", type=Path, required=True)
    root = parser.parse_args().ravel.resolve(strict=True)
    paths = [Path(p) for p in output("nix-store", "-qR", root).splitlines()]
    binaries = {root / "bin" / name for name in ("ravel", "raveld", "ravel-shell")}
    shell = (root / "bin/.ravel-shell-wrapped").resolve(strict=True)
    binaries.add(shell)
    binaries.add(shell.with_name("ravel-shell"))
    helpers = set()
    ok = True
    for path in paths:
        if not re.match(r"^[a-z0-9]{32}-ladybird-", path.name):
            continue
        for name in ("js", "wasm", "ladybird", "ladybird-driver", "test262-runner", "headless-browser"):
            for leaf in (name, f".{name}-wrapped"):
                if (path / "bin" / leaf).exists():
                    print("FAIL unused tool", path / "bin" / leaf)
                    ok = False
        if "-ladybird-wrapped-" in path.name:
            helpers.update((path / "libexec").glob("*"))
    if not helpers:
        raise SystemExit("FAIL missing engine helpers")
    for path in sorted(binaries | helpers):
        if not check_elf(path, path == shell):
            ok = False
    print(f"Checked {len(binaries | helpers)} ELFs including {len(helpers)} engine wrappers")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
