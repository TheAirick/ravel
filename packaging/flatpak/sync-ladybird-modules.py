#!/usr/bin/env python3
"""Vendor upstream Ladybird's pinned Flatpak modules for the Ravel manifest.

Reads Meta/CMake/flatpak/org.ladybird.Ladybird.json from a Ladybird checkout at the
pins/ladybird.json rev, copies every local file it references (keeping the same relative
layout so paths stay valid), and writes one nested module, ladybird-engine.json.

Only three things change from upstream, all in the Ladybird module:
  * it builds from the pinned git commit instead of a local dir;
  * it installs headers (ENABLE_INSTALL_HEADERS=ON) so Ravel can build its SDK overlay;
  * it installs the generated LibURL/RustFFI.h (the Flatpak SDK has no cbindgen).

Usage: sync-ladybird-modules.py <ladybird-source> [<repo-root>]
"""

import json
import pathlib
import shutil
import sys

UPSTREAM_FLATPAK_DIR = pathlib.Path("Meta/CMake/flatpak")
VENDOR_ROOT = pathlib.Path("packaging/flatpak/ladybird")


def main() -> int:
    if len(sys.argv) not in (2, 3):
        print(__doc__, file=sys.stderr)
        return 2
    src = pathlib.Path(sys.argv[1]).resolve()
    repo = pathlib.Path(sys.argv[2] if len(sys.argv) == 3 else ".").resolve()
    pin = json.loads((repo / "pins/ladybird.json").read_text())

    manifest_path = src / UPSTREAM_FLATPAK_DIR / "org.ladybird.Ladybird.json"
    manifest = json.loads(manifest_path.read_text())
    out_root = repo / VENDOR_ROOT
    if out_root.exists():
        shutil.rmtree(out_root)
    copied: set[str] = set()

    def vendor(rel: str) -> None:
        upstream_file = (src / UPSTREAM_FLATPAK_DIR / rel).resolve()
        repo_rel = upstream_file.relative_to(src)
        if str(repo_rel) in copied:
            return
        dest = out_root / repo_rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(upstream_file, dest)
        copied.add(str(repo_rel))
        if rel.endswith(".json"):
            for entry in json.loads(upstream_file.read_text()):
                visit_source(entry, base=pathlib.Path(rel).parent)

    def visit_source(source, base=pathlib.Path(".")) -> None:
        if isinstance(source, str):
            vendor(str(base / source))
            return
        for key in ("path", "paths"):
            value = source.get(key)
            if value is None:
                continue
            for item in value if isinstance(value, list) else [value]:
                if source.get("type") == "dir":
                    continue
                vendor(str(base / item))

    engine_modules = []
    for module in manifest["modules"]:
        if isinstance(module, str):
            raise SystemExit(f"unexpected external module reference: {module}")
        module = json.loads(json.dumps(module))
        if module.get("name") == "Ladybird":
            module["sources"] = [
                s for s in module["sources"] if not (isinstance(s, dict) and s.get("type") == "dir")
            ]
            module["sources"].insert(
                0,
                {
                    "type": "git",
                    "url": pin["url"] + ".git",
                    "commit": pin["rev"],
                },
            )
            module["config-opts"] = [
                "-DENABLE_INSTALL_HEADERS=ON" if o == "-DENABLE_INSTALL_HEADERS=OFF" else o
                for o in module["config-opts"]
            ]
            # The Flatpak SDK has no cbindgen: keep the header the LibURL build script generated.
            module.setdefault("post-install", []).append(
                "find . -path '*LibURL*' -name RustFFI.h -print -quit"
                " | xargs -r -I{} install -Dm644 {} /app/include/LibURL/RustFFI.h"
            )
        for source in module.get("sources", []):
            visit_source(source)
        engine_modules.append(module)

    engine = {
        "name": "ladybird-engine",
        "buildsystem": "simple",
        "build-commands": [],
        "modules": engine_modules,
    }
    (out_root / UPSTREAM_FLATPAK_DIR).mkdir(parents=True, exist_ok=True)
    (out_root / UPSTREAM_FLATPAK_DIR / "ladybird-engine.json").write_text(
        json.dumps(engine, indent=2) + "\n"
    )
    (out_root / "PIN").write_text(f"{pin['rev']}\n")
    print(f"vendored {len(copied)} files and {len(engine_modules)} modules at {pin['rev']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
