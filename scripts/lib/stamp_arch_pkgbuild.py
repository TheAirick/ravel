#!/usr/bin/env python3
"""Stamp the tested commit's release version and upstream pins into ravel-browser/PKGBUILD.

Used by scripts/build-release-assets.sh inside the Arch build container so releases
built after a Ladybird or EasyList pin bump match the commit's pins/*.json rather than
the previous release tag committed in packaging/aur/ravel-browser/PKGBUILD.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import urllib.request
from pathlib import Path

HEX40 = re.compile(r"^[0-9a-f]{40}$")
HEX64 = re.compile(r"^[0-9a-f]{64}$")
DEFAULT_EASYLIST_URL = "https://github.com/easylist/easylist/archive/{rev}.tar.gz"


def rel_ver_to_pkgver(rel_ver: str) -> str:
    return rel_ver.replace("-", "", 1).replace("-", ".")


def read_pin_rev(path: Path) -> str:
    rev = json.loads(path.read_text(encoding="utf-8"))["rev"]
    if not isinstance(rev, str) or not HEX40.match(rev):
        raise SystemExit(f"stamp_arch_pkgbuild: invalid rev {rev!r} in {path}")
    return rev


def replace_once(src: str, pattern: str, repl: str, label: str, path: Path) -> str:
    updated, count = re.subn(pattern, repl, src, flags=re.MULTILINE)
    if count != 1:
        raise SystemExit(
            f"stamp_arch_pkgbuild: expected 1 match for {label} in {path}, found {count}"
        )
    return updated


def fetch_sha256(url: str) -> str:
    req = urllib.request.Request(url, headers={"User-Agent": "ravel-release-builder"})
    digest = hashlib.sha256()
    with urllib.request.urlopen(req, timeout=60) as resp:
        while True:
            chunk = resp.read(65536)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def stamp_pkgbuild(
    root: Path,
    pkgbuild: Path,
    rel_ver: str,
    easylist_url_template: str = DEFAULT_EASYLIST_URL,
) -> str:
    lb_rev = read_pin_rev(root / "pins" / "ladybird.json")
    el_rev = read_pin_rev(root / "pins" / "content-blocker-lists.json")
    pkgver = rel_ver_to_pkgver(rel_ver)

    text = pkgbuild.read_text(encoding="utf-8")
    m_cur_el = re.search(r"(?m)^_easylist_rev=([0-9a-f]{40})$", text)
    if not m_cur_el:
        raise SystemExit(f"stamp_arch_pkgbuild: could not read _easylist_rev from {pkgbuild}")
    cur_el_rev = m_cur_el.group(1)

    m_cur_sha = re.search(r"(?m)^sha256sums=\('SKIP' 'SKIP' '([0-9a-f]{64})'\)$", text)
    cur_el_sha = m_cur_sha.group(1) if m_cur_sha else ""

    if el_rev != cur_el_rev or not HEX64.match(cur_el_sha):
        url = easylist_url_template.format(rev=el_rev)
        el_sha = fetch_sha256(url)
        sha_status = "refreshed"
    else:
        el_sha = cur_el_sha
        sha_status = "unchanged"

    text = replace_once(text, r"^_release_ver=.*$", f"_release_ver={rel_ver}", "_release_ver", pkgbuild)
    text = replace_once(text, r"^pkgver=.*$", f"pkgver={pkgver}", "pkgver", pkgbuild)
    text = replace_once(text, r"^_ladybird_rev=.*$", f"_ladybird_rev={lb_rev}", "_ladybird_rev", pkgbuild)
    text = replace_once(text, r"^_easylist_rev=.*$", f"_easylist_rev={el_rev}", "_easylist_rev", pkgbuild)
    text = replace_once(
        text,
        r"^sha256sums=\(.*\)$",
        f"sha256sums=('SKIP' 'SKIP' '{el_sha}')",
        "sha256sums",
        pkgbuild,
    )

    tmp = pkgbuild.with_suffix(".PKGBUILD.tmp")
    tmp.write_text(text, encoding="utf-8")
    tmp.replace(pkgbuild)

    return (
        f"stamped PKGBUILD: _release_ver={rel_ver} pkgver={pkgver} "
        f"_ladybird_rev={lb_rev} _easylist_rev={el_rev} "
        f"easylist_sha256={el_sha} ({sha_status})"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True, help="Repository root containing pins/*.json")
    parser.add_argument("--pkgbuild", type=Path, required=True, help="Path to ravel-browser/PKGBUILD")
    parser.add_argument("--rel-ver", required=True, help="Release version, e.g. 0.1.0-nightly.10")
    parser.add_argument(
        "--easylist-url",
        default=DEFAULT_EASYLIST_URL,
        help="URL template (with {rev}) used when EasyList rev changes",
    )
    args = parser.parse_args(argv)
    print(stamp_pkgbuild(args.root, args.pkgbuild, args.rel_ver, args.easylist_url))
    return 0


if __name__ == "__main__":
    sys.exit(main())
