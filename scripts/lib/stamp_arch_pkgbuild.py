#!/usr/bin/env python3
"""Stamp release versions and upstream pins into Arch AUR PKGBUILD files.

Shared by `scripts/build-release-assets.sh` (default mode, stamping ravel-browser/PKGBUILD
from the checked-out pins/*.json) and `scripts/aur-update.sh` (bin/src PKGBUILD updates,
EasyList state reads, and version conversion).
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


def atomic_write_pkgbuild(pkgbuild: Path, text: str) -> None:
    tmp = pkgbuild.with_suffix(".PKGBUILD.tmp")
    tmp.write_text(text, encoding="utf-8")
    tmp.replace(pkgbuild)


def read_easylist_state(pkgbuild: Path) -> tuple[str, str]:
    text = pkgbuild.read_text(encoding="utf-8")
    m_cur_el = re.search(r"(?m)^_easylist_rev=([0-9a-f]{40})$", text)
    if not m_cur_el:
        raise SystemExit(f"stamp_arch_pkgbuild: could not read _easylist_rev from {pkgbuild}")
    m_cur_sha = re.search(r"(?m)^sha256sums=\('SKIP' 'SKIP' '([0-9a-f]{64})'\)$", text)
    return m_cur_el.group(1), (m_cur_sha.group(1) if m_cur_sha else "")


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


def stamp_bin_pkgbuild(
    pkgbuild: Path,
    rel_ver: str,
    pkgrel: str,
    asset_name: str,
    asset_sha: str,
    *,
    pkgver: str | None = None,
) -> str:
    resolved_pkgver = pkgver or rel_ver_to_pkgver(rel_ver)
    text = pkgbuild.read_text(encoding="utf-8")
    text = replace_once(text, r"^_release_ver=.*$", f"_release_ver={rel_ver}", "_release_ver", pkgbuild)
    text = replace_once(text, r"^pkgver=.*$", f"pkgver={resolved_pkgver}", "pkgver", pkgbuild)
    text = replace_once(text, r"^pkgrel=.*$", f"pkgrel={pkgrel}", "pkgrel", pkgbuild)
    text = replace_once(text, r"^_asset=.*$", f'_asset="{asset_name}"', "_asset", pkgbuild)
    text = replace_once(
        text,
        r"^source_x86_64=\(.*\)$",
        'source_x86_64=("${_asset}::https://github.com/TheAirick/ravel/releases/download/v${_release_ver}/${_asset}")',
        "source_x86_64",
        pkgbuild,
    )
    text = replace_once(
        text,
        r"^sha256sums_x86_64=\(.*\)$",
        f"sha256sums_x86_64=('{asset_sha}')",
        "sha256sums_x86_64",
        pkgbuild,
    )
    atomic_write_pkgbuild(pkgbuild, text)
    return (
        f"stamped bin PKGBUILD: _release_ver={rel_ver} pkgver={resolved_pkgver} "
        f"pkgrel={pkgrel} _asset={asset_name}"
    )


def stamp_src_pkgbuild(
    pkgbuild: Path,
    rel_ver: str,
    ladybird_rev: str,
    easylist_rev: str,
    easylist_sha: str = "",
    *,
    ravel_rev: str | None = None,
    pkgver: str | None = None,
    pkgrel: str | None = None,
) -> str:
    resolved_pkgver = pkgver or rel_ver_to_pkgver(rel_ver)
    text = pkgbuild.read_text(encoding="utf-8")
    text = replace_once(text, r"^_release_ver=.*$", f"_release_ver={rel_ver}", "_release_ver", pkgbuild)
    text = replace_once(text, r"^pkgver=.*$", f"pkgver={resolved_pkgver}", "pkgver", pkgbuild)
    if pkgrel is not None:
        text = replace_once(text, r"^pkgrel=.*$", f"pkgrel={pkgrel}", "pkgrel", pkgbuild)
    if ravel_rev is not None:
        if not HEX40.fullmatch(ravel_rev):
            raise SystemExit("expected a full Ravel commit")
        text = replace_once(text, r"^_ravel_rev=[0-9a-f]{40}$", f"_ravel_rev={ravel_rev}", "_ravel_rev", pkgbuild)
    text = replace_once(text, r"^_ladybird_rev=.*$", f"_ladybird_rev={ladybird_rev}", "_ladybird_rev", pkgbuild)
    text = replace_once(text, r"^_easylist_rev=.*$", f"_easylist_rev={easylist_rev}", "_easylist_rev", pkgbuild)
    if easylist_sha:
        text = replace_once(
            text,
            r"^sha256sums=\(.*\)$",
            f"sha256sums=('SKIP' 'SKIP' '{easylist_sha}')",
            "sha256sums",
            pkgbuild,
        )
    atomic_write_pkgbuild(pkgbuild, text)
    return (
        f"stamped PKGBUILD: _release_ver={rel_ver} pkgver={resolved_pkgver} "
        f"_ladybird_rev={ladybird_rev} _easylist_rev={easylist_rev}"
    )


def stamp_pkgbuild(
    root: Path,
    pkgbuild: Path,
    rel_ver: str,
    easylist_url_template: str = DEFAULT_EASYLIST_URL,
    ravel_rev: str | None = None,
) -> str:
    lb_rev = read_pin_rev(root / "pins" / "ladybird.json")
    el_rev = read_pin_rev(root / "pins" / "content-blocker-lists.json")
    pkgver = rel_ver_to_pkgver(rel_ver)

    cur_el_rev, cur_el_sha = read_easylist_state(pkgbuild)
    if el_rev != cur_el_rev or not HEX64.match(cur_el_sha):
        url = easylist_url_template.format(rev=el_rev)
        el_sha = fetch_sha256(url)
        sha_status = "refreshed"
    else:
        el_sha = cur_el_sha
        sha_status = "unchanged"

    stamp_src_pkgbuild(pkgbuild, rel_ver, lb_rev, el_rev, el_sha, pkgver=pkgver, ravel_rev=ravel_rev)
    return (
        f"stamped PKGBUILD: _release_ver={rel_ver} pkgver={pkgver} "
        f"_ladybird_rev={lb_rev} _easylist_rev={el_rev} "
        f"easylist_sha256={el_sha} ({sha_status})"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--mode",
        choices=("release-src", "stamp-bin", "stamp-src", "read-easylist", "pkgver"),
        default="release-src",
        help="Operation mode (default: release-src for build-release-assets.sh)",
    )
    parser.add_argument("--root", type=Path, help="Repository root containing pins/*.json")
    parser.add_argument("--pkgbuild", type=Path, help="Path to PKGBUILD")
    parser.add_argument("--rel-ver", help="Release version, e.g. 0.1.0-nightly.10")
    parser.add_argument("--pkgver", help="Explicit AUR pkgver (default: derived from --rel-ver)")
    parser.add_argument("--pkgrel", help="PKGBUILD pkgrel value")
    parser.add_argument("--asset-name", help="Release asset filename (for --mode stamp-bin)")
    parser.add_argument("--asset-sha", help="Release asset SHA-256 (for --mode stamp-bin)")
    parser.add_argument("--ravel-rev", help="Ravel commit SHA")
    parser.add_argument("--ladybird-rev", help="Ladybird commit SHA (for --mode stamp-src)")
    parser.add_argument("--easylist-rev", help="EasyList commit SHA (for --mode stamp-src)")
    parser.add_argument("--easylist-sha", default="", help="Optional EasyList archive SHA-256")
    parser.add_argument(
        "--easylist-url",
        default=DEFAULT_EASYLIST_URL,
        help="URL template (with {rev}) used when EasyList rev changes",
    )
    args = parser.parse_args(argv)

    if args.mode == "pkgver":
        if not args.rel_ver:
            parser.error("--mode pkgver requires --rel-ver")
        print(rel_ver_to_pkgver(args.rel_ver))
        return 0
    if args.mode == "read-easylist":
        if not args.pkgbuild:
            parser.error("--mode read-easylist requires --pkgbuild")
        rev, sha = read_easylist_state(args.pkgbuild)
        print(f"{rev} {sha}")
        return 0
    if args.mode == "stamp-bin":
        missing = [
            f
            for f, v in (
                ("--pkgbuild", args.pkgbuild),
                ("--rel-ver", args.rel_ver),
                ("--pkgrel", args.pkgrel),
                ("--asset-name", args.asset_name),
                ("--asset-sha", args.asset_sha),
            )
            if not v
        ]
        if missing:
            parser.error(f"--mode stamp-bin requires {', '.join(missing)}")
        print(
            stamp_bin_pkgbuild(
                args.pkgbuild,
                args.rel_ver,
                args.pkgrel,
                args.asset_name,
                args.asset_sha,
                pkgver=args.pkgver,
            )
        )
        return 0
    if args.mode == "stamp-src":
        missing = [
            f
            for f, v in (
                ("--pkgbuild", args.pkgbuild),
                ("--rel-ver", args.rel_ver),
                ("--pkgrel", args.pkgrel),
                ("--ladybird-rev", args.ladybird_rev),
                ("--easylist-rev", args.easylist_rev),
            )
            if not v
        ]
        if missing:
            parser.error(f"--mode stamp-src requires {', '.join(missing)}")
        print(
            stamp_src_pkgbuild(
                args.pkgbuild,
                args.rel_ver,
                args.ladybird_rev,
                args.easylist_rev,
                args.easylist_sha,
                ravel_rev=args.ravel_rev,
                pkgver=args.pkgver,
                pkgrel=args.pkgrel,
            )
        )
        return 0

    if not args.root or not args.pkgbuild or not args.rel_ver:
        parser.error("--mode release-src requires --root, --pkgbuild, and --rel-ver")
    print(stamp_pkgbuild(args.root, args.pkgbuild, args.rel_ver, args.easylist_url, args.ravel_rev))
    return 0


if __name__ == "__main__":
    sys.exit(main())
