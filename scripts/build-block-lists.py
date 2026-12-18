#!/usr/bin/env python3
"""Assemble offline content-blocker filter lists from a pinned easylist/easylist checkout.

Usage:
  scripts/build-block-lists.py --src <repo> --pin pins/content-blocker-lists.json \
      --licenses packaging/content-blocking --out <dest-dir>
  scripts/build-block-lists.py --check-pin pins/content-blocker-lists.json
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil
import sys

INCLUDE_RE = re.compile(r"^%include\s+([^:]+):(.+)%$")
SHA_RE = re.compile(r"^[0-9a-f]{40}$")
REQUIRED_LICENSE_FILES = (
    "NOTICE.txt",
    "LICENSE-GPL-3.0.txt",
    "LICENSE-CC-BY-SA-3.0.txt",
)


def parse_commit_timestamp(commit_date: str) -> str:
    raw = commit_date.strip()
    if raw.endswith("Z"):
        raw = raw[:-1] + "+00:00"
    dt = datetime.fromisoformat(raw).astimezone(timezone.utc)
    return dt.strftime("%d %b %Y %H:%M UTC")


def validate_pin(pin: dict) -> list[str]:
    errors: list[str] = []
    if pin.get("repo") != "easylist/easylist":
        errors.append(f"unexpected repo: {pin.get('repo')!r}")
    rev = str(pin.get("rev", ""))
    if not SHA_RE.match(rev):
        errors.append(f"rev must be a 40-char lowercase hex SHA, got {rev!r}")
    commit_date = str(pin.get("commit_date", ""))
    try:
        parse_commit_timestamp(commit_date)
    except ValueError as exc:
        errors.append(f"invalid commit_date {commit_date!r}: {exc}")
    src_hash = str(pin.get("src_hash", ""))
    if not src_hash.startswith("sha256-"):
        errors.append(f"src_hash must be an SRI sha256- hash, got {src_hash!r}")
    lists = pin.get("lists")
    if not isinstance(lists, list) or len(lists) != 3:
        errors.append("pin must define exactly 3 lists (easyList, easyPrivacy, easyListCookie)")
        return errors
    seen_ids: set[str] = set()
    seen_files: set[str] = set()
    for item in lists:
        for field in ("id", "name", "template", "filename", "upstream_url", "license"):
            if not isinstance(item.get(field), str) or not item[field].strip():
                errors.append(f"list entry missing non-empty {field}: {item!r}")
        lid = str(item.get("id", ""))
        fname = str(item.get("filename", ""))
        if lid in seen_ids:
            errors.append(f"duplicate list id: {lid}")
        if fname in seen_files:
            errors.append(f"duplicate filename: {fname}")
        seen_ids.add(lid)
        seen_files.add(fname)
    return errors


def safe_resolve(root: Path, rel: str) -> Path:
    rel_path = Path(rel)
    if rel_path.is_absolute():
        raise ValueError(f"absolute include path rejected: {rel}")
    resolved = (root / rel_path).resolve()
    root_resolved = root.resolve()
    if resolved != root_resolved and root_resolved not in resolved.parents:
        raise ValueError(f"path escapes source root: {rel}")
    if not resolved.is_file():
        raise FileNotFoundError(f"included filter file not found: {rel}")
    return resolved


def expand_template(
    src_root: Path,
    file_path: Path,
    timestamp: str,
    stack: tuple[Path, ...],
) -> list[str]:
    resolved = file_path.resolve()
    if resolved in stack:
        chain = " -> ".join(str(p) for p in (*stack, resolved))
        raise ValueError(f"include cycle detected: {chain}")
    next_stack = (*stack, resolved)
    out: list[str] = []
    text = resolved.read_text(encoding="utf-8", errors="strict")
    for raw_line in text.splitlines():
        line = raw_line.replace("%timestamp%", timestamp)
        m = INCLUDE_RE.match(line.strip())
        if m:
            repo_alias, rel = m.groups()
            if repo_alias != "easylist":
                raise ValueError(
                    f"unsupported %include repo {repo_alias!r} in {resolved}: {line}"
                )
            inc_path = safe_resolve(src_root, rel.strip())
            out.extend(expand_template(src_root, inc_path, timestamp, next_stack))
        else:
            out.append(line)
    return out


def build_lists(src_dir: Path, pin_path: Path, licenses_dir: Path, out_dir: Path) -> None:
    pin = json.loads(pin_path.read_text(encoding="utf-8"))
    errors = validate_pin(pin)
    if errors:
        raise ValueError("invalid pin:\n  " + "\n  ".join(errors))

    for fname in REQUIRED_LICENSE_FILES:
        if not (licenses_dir / fname).is_file():
            raise FileNotFoundError(f"required license file missing: {licenses_dir / fname}")

    timestamp = parse_commit_timestamp(pin["commit_date"])
    out_dir.mkdir(parents=True, exist_ok=True)

    manifest_lists = []
    for item in pin["lists"]:
        tmpl_path = safe_resolve(src_dir, item["template"])
        lines = expand_template(src_dir, tmpl_path, timestamp, ())
        if len(lines) < 1000:
            raise ValueError(
                f"{item['filename']} expanded to unexpectedly few lines ({len(lines)})"
            )
        rendered = "\n".join(lines) + "\n"
        payload = rendered.encode("utf-8")
        dest = out_dir / item["filename"]
        dest.write_bytes(payload)
        digest = hashlib.sha256(payload).hexdigest()
        expected_sha256 = item.get("sha256")
        if expected_sha256 and digest != expected_sha256:
            raise ValueError(
                f"checksum mismatch for {item['filename']}: expected {expected_sha256}, got {digest}"
            )
        expected_bytes = item.get("bytes")
        if expected_bytes is not None and len(payload) != int(expected_bytes):
            raise ValueError(
                f"size mismatch for {item['filename']}: expected {expected_bytes}, got {len(payload)}"
            )
        manifest_lists.append(
            {
                "id": item["id"],
                "name": item["name"],
                "filename": item["filename"],
                "upstream_url": item["upstream_url"],
                "license": item["license"],
                "sha256": digest,
                "bytes": len(payload),
                "lines": len(lines),
            }
        )

    for fname in REQUIRED_LICENSE_FILES:
        shutil.copyfile(licenses_dir / fname, out_dir / fname)

    manifest = {
        "repo": pin["repo"],
        "rev": pin["rev"],
        "commit_date": pin["commit_date"],
        "lists": manifest_lists,
    }
    (out_dir / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build bundled Ravel content-blocker lists")
    parser.add_argument("--src", type=Path, help="Path to easylist/easylist source checkout")
    parser.add_argument("--pin", type=Path, help="Path to pins/content-blocker-lists.json")
    parser.add_argument("--licenses", type=Path, help="Path to packaging/content-blocking")
    parser.add_argument("--out", type=Path, help="Output directory for built lists and licenses")
    parser.add_argument("--check-pin", type=Path, help="Validate a pin JSON file without building")
    args = parser.parse_args(argv)

    if args.check_pin is not None:
        pin = json.loads(args.check_pin.read_text(encoding="utf-8"))
        errors = validate_pin(pin)
        if errors:
            print("build-block-lists: invalid pin:", file=sys.stderr)
            for err in errors:
                print(f"  - {err}", file=sys.stderr)
            return 1
        print(f"build-block-lists: pin OK ({pin['rev']} @ {pin['commit_date']})")
        return 0

    if not all([args.src, args.pin, args.licenses, args.out]):
        parser.error("--src, --pin, --licenses, and --out are all required unless using --check-pin")

    build_lists(args.src, args.pin, args.licenses, args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
