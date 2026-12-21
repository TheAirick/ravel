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

# RAV-163: Lossless list-build-time rewrites that move generic cosmetic rules out of
# adblock-rust's unindexed per-page `hide_selectors` list into its O(1) class/id index
# (`hidden_class_id_selectors`) while staying 100% in Ladybird's native user-origin CSS path.
# Bump this suffix whenever the rewrite pass changes so existing profiles refresh bundled lists.
OPTIMIZER_REV_SUFFIX = "rew1"

SECTION_BANNER_RE = re.compile(r"^!-{3,}.*-{3,}!$")
TAG_CLASS_RE = re.compile(r"^([a-zA-Z][a-zA-Z0-9-]*)(\.[A-Za-z_-][A-Za-z0-9_-]*)(.*)$")
TAG_ID_RE = re.compile(r"^([a-zA-Z][a-zA-Z0-9-]*)(#[A-Za-z_-][A-Za-z0-9_-]*)(.*)$")
NOT_COMMA_RE = re.compile(r"^([.#][A-Za-z_-][A-Za-z0-9_-]*):not\(([^()]+)\)$")
HEX_UNDERSCORE_LEAD_RE = re.compile(r"^([.#])\\5f ([A-Za-z0-9_-]+)(.*)$")
INVALID_IDENT_START_RE = re.compile(r"^[.#]-?[0-9]")


def is_adblock_indexed_generic_selector(sel: str) -> bool:
    """Return True iff `sel` starts with a plain unescaped `.class` or `#id` token and has
    no commas.

    Note: adblock-rust 0.13.5's `key_from_selector` already indexes leading `.class`/`#id`
    selectors even when they contain CSS hex escapes (such as `#\\5f ...`) or commas inside
    `:not(...)`. This narrower predicate identifies selectors that do not need canonicalization
    or tag-prefix rewriting; the `tag.class` / `tag#id` rewrites are the ones that actually
    move rules out of `misc_generic_selectors` (`hide_selectors`) into `hidden_class_id_selectors`.
    """
    if len(sel) < 2 or sel[0] not in (".", "#") or "," in sel:
        return False
    for i in range(1, len(sel)):
        ch = sel[i]
        if ch == "\\":
            return False
        if not (ch.isalnum() or ch in ("_", "-")):
            return i > 1
    return True


def rewrite_cosmetic_selector_lossless(sel: str) -> tuple[str | None, str | None]:
    """Rewrite a generic cosmetic CSS selector into a semantically identical CSS Selectors
    Level 4 form starting with a plain `.class` or `#id` token.

    - `tag.class<rest>` -> `.class:is(tag)<rest>` and `tag#id<rest>` -> `#id:is(tag)<rest>`
      move 283 rules out of adblock-rust's unindexed `misc_generic_selectors` (`hide_selectors`)
      into its O(1) `hidden_class_id_selectors` index.
    - Leading `\\5f ` hex escapes and `:not(a, b)` comma lists are already indexed by
      adblock-rust 0.13.5 (`key_from_selector` unescapes and ignores commas), so those 8
      rewrites are lossless canonicalizations with no runtime speed change.

    Returns `(rewritten_selector, rule_kind)` or `(None, None)` if no lossless rewrite applies.
    """
    if is_adblock_indexed_generic_selector(sel):
        return None, None

    # 1. Canonicalize leading CSS hex escape `\5f ` (ASCII `_`, valid unescaped ident start).
    m = HEX_UNDERSCORE_LEAD_RE.match(sel)
    if m and "," not in m.group(3):
        rew = f"{m.group(1)}_{m.group(2)}{m.group(3)}"
        if is_adblock_indexed_generic_selector(rew):
            return rew, "hex_underscore"

    # 2. Canonicalize `.foo:not(a, b, ...)` -> `.foo:not(a):not(b)...`.
    m = NOT_COMMA_RE.match(sel)
    if m and "," in m.group(2):
        parts = [p.strip() for p in m.group(2).split(",") if p.strip()]
        if parts:
            rew = m.group(1) + "".join(f":not({p})" for p in parts)
            if is_adblock_indexed_generic_selector(rew):
                return rew, "not_comma"

    # 3. `tag.class<rest>` -> `.class:is(tag)<rest>` (exact same element match in CSS4; moves
    #    the rule out of `misc_generic_selectors` into O(1) `hidden_class_id_selectors`).
    m = TAG_CLASS_RE.match(sel)
    if m and "," not in m.group(3) and not INVALID_IDENT_START_RE.match(m.group(2)):
        rew = f"{m.group(2)}:is({m.group(1)}){m.group(3)}"
        if is_adblock_indexed_generic_selector(rew):
            return rew, "tag_class_to_is"

    # 4. `tag#id<rest>` -> `#id:is(tag)<rest>` (exact same element match in CSS4; moves
    #    the rule out of `misc_generic_selectors` into O(1) `hidden_class_id_selectors`).
    m = TAG_ID_RE.match(sel)
    if m and "," not in m.group(3) and not INVALID_IDENT_START_RE.match(m.group(2)):
        rew = f"{m.group(2)}:is({m.group(1)}){m.group(3)}"
        if is_adblock_indexed_generic_selector(rew):
            return rew, "tag_id_to_is"

    return None, None


def optimize_list_lines(
    lines: list[str],
    *,
    upstream_url: str = "",
    rev: str = "",
    optimizer_rev: str = OPTIMIZER_REV_SUFFIX,
) -> tuple[list[str], dict[str, int]]:
    """Preserve the leading upstream header block, append a Ravel modification notice (required
    by GPLv3 s5(a) and CC-BY-SA 3.0 s4(b)), strip non-header comments/blanks/duplicates, and
    apply lossless cosmetic selector rewrites.

    Any `#@#` cosmetic exception targeting a rewritten selector also emits the rewritten
    exception form so domain exceptions continue to suppress the rewritten rule identically.
    """
    header_lines: list[str] = []
    idx = 0
    while idx < len(lines):
        s = lines[idx].strip()
        if not s:
            idx += 1
            continue
        if (s.startswith("[") or s.startswith("!")) and not SECTION_BANNER_RE.match(s):
            header_lines.append(s)
            idx += 1
            continue
        break

    rules_out: list[str] = []
    seen: set[str] = set()
    stats: dict[str, int] = {
        "header_lines_preserved": len(header_lines),
        "comments_or_blanks_stripped": 0,
        "duplicates_stripped": 0,
        "hex_underscore": 0,
        "not_comma": 0,
        "tag_class_to_is": 0,
        "tag_id_to_is": 0,
        "exceptions_mirrored": 0,
    }

    def emit(rule: str) -> None:
        if rule in seen:
            stats["duplicates_stripped"] += 1
            return
        seen.add(rule)
        rules_out.append(rule)

    for raw in lines[idx:]:
        s = raw.strip()
        if not s or s.startswith("!") or s.startswith("["):
            stats["comments_or_blanks_stripped"] += 1
            continue

        if s.startswith("##") and not s.startswith("##+js("):
            rew, kind = rewrite_cosmetic_selector_lossless(s[2:])
            if rew is not None and kind is not None:
                stats[kind] += 1
                emit("##" + rew)
                continue

        if "#@#" in s and "#@#?" not in s:
            dom, exc_sel = s.split("#@#", 1)
            rew, _ = rewrite_cosmetic_selector_lossless(exc_sel)
            emit(s)
            if rew is not None:
                stats["exceptions_mirrored"] += 1
                emit(f"{dom}#@#{rew}")
            continue

        emit(s)

    rewritten_total = (
        stats["hex_underscore"]
        + stats["not_comma"]
        + stats["tag_class_to_is"]
        + stats["tag_id_to_is"]
    )
    changes_parts = ["non-header comments/duplicates removed"]
    if rewritten_total > 0:
        changes_parts.append(f"{rewritten_total} generic hide rules rewritten to equivalent selectors")
    orig_ref = ""
    if upstream_url and rev:
        orig_ref = f"; original: {upstream_url}@{rev}"
    elif upstream_url:
        orig_ref = f"; original: {upstream_url}"
    elif rev:
        orig_ref = f"; original: {rev}"
    mod_notice = f"! Modified by Ravel ({optimizer_rev}): {', '.join(changes_parts)}{orig_ref}"

    out = [*header_lines, mod_notice, *rules_out]
    return out, stats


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

        opt_lines, opt_stats = optimize_list_lines(
            lines,
            upstream_url=item["upstream_url"],
            rev=pin["rev"],
            optimizer_rev=OPTIMIZER_REV_SUFFIX,
        )
        opt_payload = ("\n".join(opt_lines) + "\n").encode("utf-8")
        opt_digest = hashlib.sha256(opt_payload).hexdigest()
        dest = out_dir / item["filename"]
        dest.write_bytes(opt_payload)
        rewritten_total = (
            opt_stats["hex_underscore"]
            + opt_stats["not_comma"]
            + opt_stats["tag_class_to_is"]
            + opt_stats["tag_id_to_is"]
        )
        manifest_lists.append(
            {
                "id": item["id"],
                "name": item["name"],
                "filename": item["filename"],
                "upstream_url": item["upstream_url"],
                "license": item["license"],
                # Raw upstream expansion checksum/size (matched against pins/content-blocker-lists.json).
                "sha256": digest,
                "bytes": len(payload),
                "lines": len(lines),
                # Actual shipped file checksum/size after Ravel's build-time optimization pass.
                "optimized_sha256": opt_digest,
                "optimized_bytes": len(opt_payload),
                "optimized_lines": len(opt_lines),
                "rewritten_generic_rules": rewritten_total,
                "optimization_stats": opt_stats,
            }
        )

    for fname in REQUIRED_LICENSE_FILES:
        shutil.copyfile(licenses_dir / fname, out_dir / fname)

    manifest = {
        "repo": pin["repo"],
        "rev": f"{pin['rev']}:{OPTIMIZER_REV_SUFFIX}",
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
