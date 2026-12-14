#!/usr/bin/env python3
"""Generate packaging/flatpak/ravel-cargo-sources.json from Ravel's Cargo.lock.

Same format as upstream Ladybird's Meta/CMake/flatpak/generate-cargo-sources.py: every
crates.io crate becomes an archive source whose sha256 is the checksum Cargo.lock already
records, plus a shell step that wires up `cargo/vendor` as the offline crate source.
Run it whenever Cargo.lock changes; `--check` fails if the committed file is stale.
"""

import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
LOCK = ROOT / "Cargo.lock"
OUT = ROOT / "packaging/flatpak/ravel-cargo-sources.json"
PKG = re.compile(r'\[\[package\]\]\nname = "(.+?)"\nversion = "(.+?)"\n(source = "(.+?)"\n)?(checksum = "(.+?)"\n)?')


def generate() -> str:
    crates = []
    for m in PKG.finditer(LOCK.read_text()):
        name, version, source, checksum = m.group(1), m.group(2), m.group(4), m.group(6)
        if source is None:
            continue  # workspace member
        if not source.startswith("registry+https://github.com/rust-lang/crates.io-index") or not checksum:
            raise SystemExit(f"unsupported Cargo source for {name} {version}: {source}")
        crates.append((name, version, checksum))

    sources = [
        {
            "type": "archive",
            "archive-type": "tar-gzip",
            "url": f"https://static.crates.io/crates/{n}/{n}-{v}.crate",
            "sha256": c,
            "dest": f"cargo/vendor/{n}-{v}",
        }
        for n, v, c in crates
    ]
    commands = [
        f"echo '{json.dumps({'files': {}, 'package': c})}' > cargo/vendor/{n}-{v}/.cargo-checksum.json"
        for n, v, c in crates
    ]
    config = '[source.crates-io]\\nreplace-with = "vendored-sources"\\n\\n[source.vendored-sources]\\ndirectory = "cargo/vendor"\\n'
    commands += ["mkdir -p .cargo", f"printf '{config}' > .cargo/config.toml"]
    sources.append({"type": "shell", "commands": commands})
    return json.dumps(sources, indent=4) + "\n"


def main() -> int:
    text = generate()
    if sys.argv[1:] == ["--check"]:
        if not OUT.exists() or OUT.read_text() != text:
            print(f"{OUT.relative_to(ROOT)} is stale; run {pathlib.Path(__file__).name}", file=sys.stderr)
            return 1
        return 0
    OUT.write_text(text)
    print(f"wrote {OUT.relative_to(ROOT)} ({text.count('static.crates.io')} crates)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
