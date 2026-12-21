#!/usr/bin/env bash
# Update Ravel's AUR PKGBUILD and .SRCINFO files for a release, or validate them.
# Never commits or pushes to GitHub or the AUR.
#
# Usage:
#   scripts/aur-update.sh <version> [--asset PATH] [--pkgrel N] [--only all|bin|source]
#   scripts/aur-update.sh --check
#
# Examples:
#   scripts/aur-update.sh 0.1.0-nightly.9
#   scripts/aur-update.sh 0.1.0-nightly.8 --asset /path/to/ravel-0.1.0-nightly.8-x86_64.pkg.tar.zst
#   scripts/aur-update.sh --check
#
# Notes:
#   - Converts release versions such as 0.1.0-nightly.9 to AUR pkgver 0.1.0nightly.9
#     (dropping the hyphen so pre-releases sort older than 0.1.0 in vercmp).
#   - Reads Ladybird and EasyList pins from the release git tag v<version> (never the
#     working tree), and fails clearly if that tag does not exist locally.
#   - Uses native makepkg when /etc/makepkg.conf exists, a sibling ../etc/makepkg.conf
#     next to makepkg otherwise, or Nix's nixpkgs#pacman as a fallback.
set -euo pipefail

ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
AUR_DIR="$ROOT/packaging/aur"
BIN_DIR="$AUR_DIR/ravel-browser-bin"
SRC_DIR="$AUR_DIR/ravel-browser"
TMP_DIR=""
MAKEPKG_METHOD=""
MAKEPKG_BIN=""
MAKEPKG_CONFIG=""
MAKEPKG_EXTRA_PATH=""
VERCMP_BIN=""

cleanup() {
  if [ -n "$TMP_DIR" ] && [ -d "$TMP_DIR" ]; then
    rm -rf "$TMP_DIR"
  fi
}
trap cleanup EXIT

ensure_tmpdir() {
  if [ -z "$TMP_DIR" ]; then
    TMP_DIR=$(mktemp -d)
  fi
}

rel_ver_to_pkgver() {
  local tmp="${1/-/}"
  printf '%s' "${tmp//-/.}"
}

usage() {
  sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
}

resolve_makepkg() {
  if [ -n "$MAKEPKG_BIN" ]; then
    return 0
  fi

  local candidate sibling_cfg sibling_vercmp pacman_dir ver
  if command -v makepkg >/dev/null 2>&1; then
    candidate=$(command -v makepkg)
    sibling_cfg="$(cd "$(dirname "$candidate")/.." && pwd)/etc/makepkg.conf"
    sibling_vercmp="$(dirname "$candidate")/vercmp"
    if [ -r /etc/makepkg.conf ]; then
      MAKEPKG_BIN="$candidate"
      MAKEPKG_CONFIG=""
      MAKEPKG_EXTRA_PATH=""
      VERCMP_BIN=$([ -x "$sibling_vercmp" ] && printf '%s' "$sibling_vercmp" || command -v vercmp || true)
      ver=$({ "$MAKEPKG_BIN" --version 2>/dev/null || true; } | head -n1)
      MAKEPKG_METHOD="host makepkg (${ver:-unknown})"
      return 0
    elif [ -r "$sibling_cfg" ]; then
      MAKEPKG_BIN="$candidate"
      MAKEPKG_CONFIG="$sibling_cfg"
      MAKEPKG_EXTRA_PATH="$(dirname "$candidate")"
      VERCMP_BIN=$([ -x "$sibling_vercmp" ] && printf '%s' "$sibling_vercmp" || command -v vercmp || true)
      ver=$({ "$MAKEPKG_BIN" --config "$MAKEPKG_CONFIG" --version 2>/dev/null || true; } | head -n1)
      MAKEPKG_METHOD="PATH makepkg with $MAKEPKG_CONFIG (${ver:-unknown})"
      return 0
    fi
  fi

  if command -v nix >/dev/null 2>&1; then
    pacman_dir=$(nix build --no-link --print-out-paths --inputs-from "$ROOT" nixpkgs#pacman)
    if [ -x "$pacman_dir/bin/makepkg" ] && [ -r "$pacman_dir/etc/makepkg.conf" ]; then
      MAKEPKG_BIN="$pacman_dir/bin/makepkg"
      MAKEPKG_CONFIG="$pacman_dir/etc/makepkg.conf"
      MAKEPKG_EXTRA_PATH="$pacman_dir/bin"
      VERCMP_BIN="$pacman_dir/bin/vercmp"
      ver=$({ PATH="$MAKEPKG_EXTRA_PATH:$PATH" "$MAKEPKG_BIN" --config "$MAKEPKG_CONFIG" --version 2>/dev/null || true; } | head -n1)
      MAKEPKG_METHOD="nix nixpkgs#pacman (${ver:-unknown})"
      return 0
    fi
  fi

  echo "aur-update: could not find makepkg (install pacman or nix)" >&2
  return 1
}

run_printsrcinfo() {
  local pkg_dir=$1 out_file=$2
  resolve_makepkg

  local args=(--printsrcinfo)
  local run_path=$PATH
  if [ -n "$MAKEPKG_CONFIG" ]; then
    args=(--config "$MAKEPKG_CONFIG" --printsrcinfo)
  fi
  if [ -n "$MAKEPKG_EXTRA_PATH" ]; then
    run_path="$MAKEPKG_EXTRA_PATH:$PATH"
  fi

  (
    cd "$pkg_dir"
    env -u RAVEL_GIT_URL -u RAVEL_GIT_REF -u RAVEL_BIN_URL -u RAVEL_BIN_SHA256 \
      -u PKGDEST -u SRCDEST -u SRCPKGDEST -u LOGDEST -u BUILDDIR \
      PATH="$run_path" \
      "$MAKEPKG_BIN" "${args[@]}"
  ) > "$out_file"
}

sha256_of() {
  sha256sum "$1" | awk '{print $1}'
}

validate_bin_pkgbuild() {
  local pkgbuild=$1 rel_ver=$2 pkgver=$3 pkgrel=$4 asset_name=$5 asset_sha=$6
  python3 - "$pkgbuild" "$rel_ver" "$pkgver" "$pkgrel" "$asset_name" "$asset_sha" <<'PY'
import re, sys
from pathlib import Path

path = Path(sys.argv[1])
rel_ver, pkgver, pkgrel, asset_name, asset_sha = sys.argv[2:]
text = path.read_text(encoding="utf-8")

def replace_once(src: str, pattern: str, repl: str, label: str) -> str:
    updated, count = re.subn(pattern, repl, src, flags=re.MULTILINE)
    if count != 1:
        raise SystemExit(f"aur-update: expected 1 match for {label} in {path}, found {count}")
    return updated

text = replace_once(text, r"^_release_ver=.*$", f"_release_ver={rel_ver}", "_release_ver")
text = replace_once(text, r"^pkgver=.*$", f"pkgver={pkgver}", "pkgver")
text = replace_once(text, r"^pkgrel=.*$", f"pkgrel={pkgrel}", "pkgrel")
text = replace_once(text, r"^_asset=.*$", f'_asset="{asset_name}"', "_asset")
text = replace_once(
    text,
    r"^source_x86_64=\(.*\)$",
    'source_x86_64=("${_asset}::https://github.com/TheAirick/ravel/releases/download/v${_release_ver}/${_asset}")',
    "source_x86_64",
)
text = replace_once(
    text,
    r"^sha256sums_x86_64=\(.*\)$",
    f"sha256sums_x86_64=('{asset_sha}')",
    "sha256sums_x86_64",
)

tmp = path.with_suffix(".PKGBUILD.tmp")
tmp.write_text(text, encoding="utf-8")
tmp.replace(path)
PY
}

update_src_pkgbuild() {
  local pkgbuild=$1 rel_ver=$2 pkgver=$3 pkgrel=$4 ladybird_rev=$5 easylist_rev=$6 easylist_sha=$7
  python3 - "$pkgbuild" "$rel_ver" "$pkgver" "$pkgrel" "$ladybird_rev" "$easylist_rev" "$easylist_sha" <<'PY'
import re, sys
from pathlib import Path

path = Path(sys.argv[1])
rel_ver, pkgver, pkgrel, ladybird_rev, easylist_rev, easylist_sha = sys.argv[2:]
text = path.read_text(encoding="utf-8")

def replace_once(src: str, pattern: str, repl: str, label: str) -> str:
    updated, count = re.subn(pattern, repl, src, flags=re.MULTILINE)
    if count != 1:
        raise SystemExit(f"aur-update: expected 1 match for {label} in {path}, found {count}")
    return updated

text = replace_once(text, r"^_release_ver=.*$", f"_release_ver={rel_ver}", "_release_ver")
text = replace_once(text, r"^pkgver=.*$", f"pkgver={pkgver}", "pkgver")
text = replace_once(text, r"^pkgrel=.*$", f"pkgrel={pkgrel}", "pkgrel")
text = replace_once(text, r"^_ladybird_rev=.*$", f"_ladybird_rev={ladybird_rev}", "_ladybird_rev")
text = replace_once(text, r"^_easylist_rev=.*$", f"_easylist_rev={easylist_rev}", "_easylist_rev")
if easylist_sha:
    text = replace_once(
        text,
        r"^sha256sums=\(.*\)$",
        f"sha256sums=('SKIP' 'SKIP' '{easylist_sha}')",
        "sha256sums",
    )

tmp = path.with_suffix(".PKGBUILD.tmp")
tmp.write_text(text, encoding="utf-8")
tmp.replace(path)
PY
}

read_src_easylist_state() {
  python3 - "$1" <<'PY'
import re, sys
from pathlib import Path

text = Path(sys.argv[1]).read_text(encoding="utf-8")
m_rev = re.search(r"(?m)^_easylist_rev=([0-9a-f]{40})$", text)
m_sha = re.search(r"(?m)^sha256sums=\('SKIP' 'SKIP' '([0-9a-f]{64})'\)$", text)
if not m_rev:
    raise SystemExit("aur-update: could not read _easylist_rev from PKGBUILD")
rev = m_rev.group(1)
sha = m_sha.group(1) if m_sha else ""
print(f"{rev} {sha}")
PY
}

check_mode() {
  local errors=0
  fail() {
    echo "aur-update --check: FAIL: $*" >&2
    errors=$((errors + 1))
  }

  if [ -e "$AUR_DIR/PKGBUILD" ]; then
    fail "legacy packaging/aur/PKGBUILD must not exist"
  fi
  if [ -e "$AUR_DIR/ravel-bin" ]; then
    fail "legacy packaging/aur/ravel-bin must not exist"
  fi

  local f
  for f in "$BIN_DIR/PKGBUILD" "$BIN_DIR/.SRCINFO" "$SRC_DIR/PKGBUILD" "$SRC_DIR/.SRCINFO"; do
    if [ ! -f "$f" ]; then
      fail "missing required file: ${f#"$ROOT/"}"
    fi
  done
  if [ "$errors" -gt 0 ]; then
    return 1
  fi

  if ! bash -n "$BIN_DIR/PKGBUILD"; then
    fail "bash -n failed on packaging/aur/ravel-browser-bin/PKGBUILD"
  fi
  if ! bash -n "$SRC_DIR/PKGBUILD"; then
    fail "bash -n failed on packaging/aur/ravel-browser/PKGBUILD"
  fi

  ensure_tmpdir
  local gen_bin="$TMP_DIR/ravel-browser-bin.SRCINFO"
  local gen_src="$TMP_DIR/ravel-browser.SRCINFO"
  run_printsrcinfo "$BIN_DIR" "$gen_bin"
  run_printsrcinfo "$SRC_DIR" "$gen_src"

  if ! diff -u "$BIN_DIR/.SRCINFO" "$gen_bin" >&2; then
    fail "packaging/aur/ravel-browser-bin/.SRCINFO is out of sync with PKGBUILD"
  fi
  if ! diff -u "$SRC_DIR/.SRCINFO" "$gen_src" >&2; then
    fail "packaging/aur/ravel-browser/.SRCINFO is out of sync with PKGBUILD"
  fi

  if ! python3 - "$ROOT" "$BIN_DIR" "$SRC_DIR" "$VERCMP_BIN" <<'PY'
import json, re, subprocess, sys
from pathlib import Path

root = Path(sys.argv[1])
bin_dir = Path(sys.argv[2])
src_dir = Path(sys.argv[3])
vercmp_bin = sys.argv[4]
errs = []

def rel_ver_to_pkgver(rel_ver: str) -> str:
    return rel_ver.replace("-", "", 1).replace("-", ".")

def parse_srcinfo(path: Path) -> dict[str, list[str]]:
    data: dict[str, list[str]] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if " = " not in line:
            errs.append(f"{path.relative_to(root)}: unparseable .SRCINFO line: {raw!r}")
            continue
        key, val = line.split(" = ", 1)
        data.setdefault(key, []).append(val)
    return data

def bad_entries(entries: list[str], allow_bare_ravel: bool) -> list[str]:
    bad = []
    for entry in entries:
        if entry == "ravel-bin" or entry.startswith("ravel-bin="):
            bad.append(entry)
        elif entry.startswith("ravel="):
            bad.append(entry)
        elif not allow_bare_ravel and entry == "ravel":
            bad.append(entry)
    return bad

def vercmp(a: str, b: str) -> int:
    out = subprocess.check_output([vercmp_bin, a, b], text=True).strip()
    return int(out)

bin_info = parse_srcinfo(bin_dir / ".SRCINFO")
src_info = parse_srcinfo(src_dir / ".SRCINFO")
bin_pkg = (bin_dir / "PKGBUILD").read_text(encoding="utf-8")
src_pkg = (src_dir / "PKGBUILD").read_text(encoding="utf-8")

# ravel-browser-bin checks
if bin_info.get("pkgbase") != ["ravel-browser-bin"]:
    errs.append(f"ravel-browser-bin: pkgbase must be ['ravel-browser-bin'], got {bin_info.get('pkgbase')}")
if bin_info.get("pkgname") != ["ravel-browser-bin"]:
    errs.append(f"ravel-browser-bin: pkgname must be ['ravel-browser-bin'], got {bin_info.get('pkgname')}")
if "ravel-browser" not in bin_info.get("provides", []):
    errs.append("ravel-browser-bin: provides must include 'ravel-browser'")
if "ravel-browser" not in bin_info.get("conflicts", []):
    errs.append("ravel-browser-bin: conflicts must include 'ravel-browser'")
if "ravel" not in bin_info.get("conflicts", []):
    errs.append("ravel-browser-bin: conflicts must include bare 'ravel'")
if bin_info.get("replaces"):
    errs.append(f"ravel-browser-bin: replaces must be empty, got {bin_info.get('replaces')}")
for field, allow_bare in (("provides", False), ("conflicts", True)):
    bad = bad_entries(bin_info.get(field, []), allow_bare_ravel=allow_bare)
    if bad:
        errs.append(f"ravel-browser-bin: forbidden {field} entries: {bad}")
if any("file://" in s for s in bin_info.get("source_x86_64", [])):
    errs.append("ravel-browser-bin: source_x86_64 must not contain file:// URLs")
if not any(re.match(r"^[^:]+::https://github\.com/TheAirick/ravel/releases/download/v", s) for s in bin_info.get("source_x86_64", [])):
    errs.append(f"ravel-browser-bin: source_x86_64 must use GitHub release HTTPS URL, got {bin_info.get('source_x86_64')}")
bin_sums = bin_info.get("sha256sums_x86_64", [])
if len(bin_sums) != 1 or not re.fullmatch(r"[0-9a-f]{64}", bin_sums[0]):
    errs.append(f"ravel-browser-bin: sha256sums_x86_64 must be a 64-hex SHA-256, got {bin_sums}")

# ravel-browser checks
if src_info.get("pkgbase") != ["ravel-browser"]:
    errs.append(f"ravel-browser: pkgbase must be ['ravel-browser'], got {src_info.get('pkgbase')}")
if src_info.get("pkgname") != ["ravel-browser"]:
    errs.append(f"ravel-browser: pkgname must be ['ravel-browser'], got {src_info.get('pkgname')}")
if "ravel-browser-bin" not in src_info.get("conflicts", []):
    errs.append("ravel-browser: conflicts must include 'ravel-browser-bin'")
if "ravel" not in src_info.get("conflicts", []):
    errs.append("ravel-browser: conflicts must include bare 'ravel'")
if src_info.get("replaces"):
    errs.append(f"ravel-browser: replaces must be empty, got {src_info.get('replaces')}")
for field, allow_bare in (("provides", False), ("conflicts", True)):
    bad = bad_entries(src_info.get(field, []), allow_bare_ravel=allow_bare)
    if bad:
        errs.append(f"ravel-browser: forbidden {field} entries: {bad}")
if any("file://" in s for s in src_info.get("source", [])):
    errs.append("ravel-browser: source must not contain file:// URLs")

# Release version & pkgver sync + vercmp ordering checks
m_bin_rel = re.search(r"(?m)^_release_ver=(\S+)$", bin_pkg)
m_src_rel = re.search(r"(?m)^_release_ver=(\S+)$", src_pkg)
bin_rel = m_bin_rel.group(1) if m_bin_rel else ""
src_rel = m_src_rel.group(1) if m_src_rel else ""
if not bin_rel or not src_rel:
    errs.append(f"missing _release_ver (bin={bin_rel!r}, src={src_rel!r})")
elif bin_rel != src_rel:
    errs.append(f"_release_ver mismatch: ravel-browser-bin={bin_rel!r} != ravel-browser={src_rel!r}")

bin_ver = bin_info.get("pkgver", [""])[0]
src_ver = src_info.get("pkgver", [""])[0]
if not bin_ver or "-" in bin_ver:
    errs.append(f"ravel-browser-bin: invalid pkgver {bin_ver!r}")
if bin_ver != src_ver:
    errs.append(f"pkgver mismatch: ravel-browser-bin={bin_ver!r} != ravel-browser={src_ver!r}")
if src_rel:
    expected_pkgver = rel_ver_to_pkgver(src_rel)
    if bin_ver != expected_pkgver:
        errs.append(f"pkgver ({bin_ver!r}) != expected AUR form ({expected_pkgver!r}) for _release_ver={src_rel!r}")
    expected_tag = f"v{src_rel}"
    ravel_sources = [s for s in src_info.get("source", []) if s.startswith("ravel::")]
    want_src = f"ravel::git+https://github.com/TheAirick/ravel.git#tag={expected_tag}"
    if ravel_sources != [want_src]:
        errs.append(f"ravel-browser: ravel:: source must be [{want_src!r}], got {ravel_sources}")

if not vercmp_bin:
    errs.append("vercmp binary not found (needed for pkgver ordering checks)")
else:
    chain = ["0.1.0nightly.8", "0.1.0nightly.9", "0.1.0nightly.10", "0.1.0", "0.1.1"]
    for lo, hi in zip(chain, chain[1:]):
        cmp = vercmp(lo, hi)
        if cmp >= 0:
            errs.append(f"vercmp ordering failed: expected {lo} < {hi}, got {cmp}")
    if src_rel and "-" in src_rel:
        base_ver = src_rel.split("-", 1)[0]
        cmp = vercmp(bin_ver, base_ver)
        if cmp >= 0:
            errs.append(f"pre-release pkgver must sort older than {base_ver}: vercmp({bin_ver}, {base_ver}) = {cmp}")

# Pin sync against the release tag v<_release_ver> (never the working tree)
tag_note = ""
lb_pin = el_pin = ""
if src_rel:
    tag_ref = f"refs/tags/v{src_rel}^{{commit}}"
    has_tag = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "--verify", "--quiet", tag_ref],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    ).returncode == 0
    if has_tag:
        lb_pin = json.loads(
            subprocess.check_output(["git", "-C", str(root), "show", f"v{src_rel}:pins/ladybird.json"], text=True)
        )["rev"]
        el_pin = json.loads(
            subprocess.check_output(["git", "-C", str(root), "show", f"v{src_rel}:pins/content-blocker-lists.json"], text=True)
        )["rev"]
        m_lb = re.search(r"(?m)^_ladybird_rev=([0-9a-f]{40})$", src_pkg)
        m_el = re.search(r"(?m)^_easylist_rev=([0-9a-f]{40})$", src_pkg)
        if not m_lb or m_lb.group(1) != lb_pin:
            errs.append(f"ravel-browser: _ladybird_rev ({m_lb.group(1) if m_lb else None}) != tag v{src_rel} pins/ladybird.json ({lb_pin})")
        if not m_el or m_el.group(1) != el_pin:
            errs.append(f"ravel-browser: _easylist_rev ({m_el.group(1) if m_el else None}) != tag v{src_rel} pins/content-blocker-lists.json ({el_pin})")
        tag_note = f"tag=v{src_rel} lb={lb_pin[:12]} el={el_pin[:12]}"
    else:
        tag_note = f"note: tag v{src_rel} not present locally; skipping tag pin comparison"

# Sanity check pkgname lines
if not re.search(r"(?m)^pkgname=ravel-browser-bin$", bin_pkg):
    errs.append("ravel-browser-bin/PKGBUILD missing pkgname=ravel-browser-bin")
if not re.search(r"(?m)^pkgname=ravel-browser$", src_pkg):
    errs.append("ravel-browser/PKGBUILD missing pkgname=ravel-browser")

if errs:
    for e in errs:
        print(f"aur-update --check: FAIL: {e}", file=sys.stderr)
    sys.exit(1)
print(f"pkgver={bin_ver} vercmp=ok {tag_note}")
PY
  then
    errors=$((errors + 1))
  fi

  if [ "$errors" -gt 0 ]; then
    return 1
  fi
  echo "aur-update --check: OK (generator: $MAKEPKG_METHOD)"
}

main() {
  local mode="update"
  local rel_ver=""
  local asset_path=""
  local pkgrel="1"
  local only="all"

  while [ $# -gt 0 ]; do
    case "$1" in
      --check)
        mode="check"
        shift
        ;;
      --asset)
        [ $# -ge 2 ] || { echo "aur-update: --asset requires a file path" >&2; return 2; }
        asset_path="$2"
        shift 2
        ;;
      --pkgrel)
        [ $# -ge 2 ] || { echo "aur-update: --pkgrel requires a positive integer" >&2; return 2; }
        pkgrel="$2"
        shift 2
        ;;
      --only)
        [ $# -ge 2 ] || { echo "aur-update: --only requires all, bin, or source" >&2; return 2; }
        only="$2"
        shift 2
        ;;
      -h|--help)
        usage
        return 0
        ;;
      -*)
        echo "aur-update: unknown option: $1" >&2
        return 2
        ;;
      *)
        if [ -n "$rel_ver" ]; then
          echo "aur-update: unexpected extra argument: $1" >&2
          return 2
        fi
        rel_ver="$1"
        shift
        ;;
    esac
  done

  if [ "$mode" = "check" ]; then
    if [ -n "$rel_ver" ] || [ -n "$asset_path" ] || [ "$only" != "all" ] || [ "$pkgrel" != "1" ]; then
      echo "aur-update: --check cannot be combined with a version or update flags" >&2
      return 2
    fi
    check_mode
    return $?
  fi

  if [ -z "$rel_ver" ]; then
    usage >&2
    return 2
  fi
  rel_ver="${rel_ver#v}"
  if [[ ! "$rel_ver" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z]+(\.[0-9A-Za-z]+)*)?$ ]]; then
    echo "aur-update: invalid release version '$rel_ver' (expected e.g. 0.1.0-nightly.9)" >&2
    return 2
  fi
  if [[ ! "$pkgrel" =~ ^[1-9][0-9]*$ ]]; then
    echo "aur-update: invalid --pkgrel '$pkgrel' (expected positive integer)" >&2
    return 2
  fi
  case "$only" in
    all|bin|source) ;;
    *) echo "aur-update: --only must be all, bin, or source (got '$only')" >&2; return 2 ;;
  esac

  local pkgver
  pkgver=$(rel_ver_to_pkgver "$rel_ver")
  local asset_name=""
  local asset_url=""
  local asset_sha=""
  local asset_note=""

  # Verify the release tag exists locally BEFORE touching any PKGBUILD or downloading assets.
  if [ "$only" = "all" ] || [ "$only" = "source" ]; then
    if ! git -C "$ROOT" rev-parse --verify --quiet "refs/tags/v${rel_ver}^{commit}" >/dev/null; then
      echo "aur-update: git tag 'v${rel_ver}' does not exist locally; fetch tags or tag the release first" >&2
      return 1
    fi
  fi

  ensure_tmpdir

  if [ "$only" = "all" ] || [ "$only" = "bin" ]; then
    local primary_asset="ravel-browser-bin-${rel_ver}-x86_64.pkg.tar.zst"
    local legacy_asset="ravel-${rel_ver}-x86_64.pkg.tar.zst"
    local base_url="https://github.com/TheAirick/ravel/releases/download/v${rel_ver}"

    if [ -n "$asset_path" ]; then
      if [ ! -r "$asset_path" ]; then
        echo "aur-update: asset file not readable: $asset_path" >&2
        return 1
      fi
      local given_base
      given_base=$(basename "$asset_path")
      if [ "$given_base" = "$primary_asset" ] || [ "$given_base" = "$legacy_asset" ]; then
        asset_name="$given_base"
        asset_note="local file: $asset_path"
      else
        asset_name="$primary_asset"
        asset_note="local file hashed ($asset_path); _asset set to $asset_name"
      fi
      asset_sha=$(sha256_of "$asset_path")
      asset_url="${base_url}/${asset_name}"
    else
      local dl_path="$TMP_DIR/release-asset.pkg.tar.zst"
      if curl -fsSL "${base_url}/${primary_asset}" -o "$dl_path"; then
        asset_name="$primary_asset"
      elif curl -fsSL "${base_url}/${legacy_asset}" -o "$dl_path"; then
        asset_name="$legacy_asset"
      else
        echo "aur-update: failed to download ${primary_asset} or ${legacy_asset} from ${base_url}" >&2
        return 1
      fi
      asset_sha=$(sha256_of "$dl_path")
      asset_url="${base_url}/${asset_name}"
      asset_note="downloaded from $asset_url"
    fi

    validate_bin_pkgbuild "$BIN_DIR/PKGBUILD" "$rel_ver" "$pkgver" "$pkgrel" "$asset_name" "$asset_sha"
    run_printsrcinfo "$BIN_DIR" "$TMP_DIR/ravel-browser-bin.SRCINFO"
    mv "$TMP_DIR/ravel-browser-bin.SRCINFO" "$BIN_DIR/.SRCINFO"
  fi

  local ladybird_rev="" easylist_rev=""
  if [ "$only" = "all" ] || [ "$only" = "source" ]; then
    ladybird_rev=$(git -C "$ROOT" show "v${rel_ver}:pins/ladybird.json" | python3 -c 'import json, sys; print(json.load(sys.stdin)["rev"])')
    easylist_rev=$(git -C "$ROOT" show "v${rel_ver}:pins/content-blocker-lists.json" | python3 -c 'import json, sys; print(json.load(sys.stdin)["rev"])')

    local cur_el_rev cur_el_sha new_el_sha=""
    read -r cur_el_rev cur_el_sha < <(read_src_easylist_state "$SRC_DIR/PKGBUILD")
    if [ "$cur_el_rev" != "$easylist_rev" ] || [ -z "$cur_el_sha" ]; then
      local el_tar="$TMP_DIR/easylist-${easylist_rev}.tar.gz"
      local el_url="https://github.com/easylist/easylist/archive/${easylist_rev}.tar.gz"
      echo "aur-update: downloading $el_url to compute sha256..." >&2
      curl -fsSL "$el_url" -o "$el_tar"
      new_el_sha=$(sha256_of "$el_tar")
    fi

    update_src_pkgbuild "$SRC_DIR/PKGBUILD" "$rel_ver" "$pkgver" "$pkgrel" "$ladybird_rev" "$easylist_rev" "$new_el_sha"
    run_printsrcinfo "$SRC_DIR" "$TMP_DIR/ravel-browser.SRCINFO"
    mv "$TMP_DIR/ravel-browser.SRCINFO" "$SRC_DIR/.SRCINFO"
  fi

  echo "Updated AUR metadata for release ${rel_ver} (pkgver=${pkgver}, pkgrel=${pkgrel})"
  echo "  .SRCINFO generator: ${MAKEPKG_METHOD}"
  if [ "$only" = "all" ] || [ "$only" = "bin" ]; then
    echo ""
    echo "ravel-browser-bin:"
    echo "  Asset URL: ${asset_url}"
    echo "  SHA-256:   ${asset_sha} (${asset_note})"
    echo "  Copy into ssh://aur@aur.archlinux.org/ravel-browser-bin.git:"
    echo "    packaging/aur/ravel-browser-bin/PKGBUILD"
    echo "    packaging/aur/ravel-browser-bin/.SRCINFO"
  fi
  if [ "$only" = "all" ] || [ "$only" = "source" ]; then
    echo ""
    echo "ravel-browser:"
    echo "  Ladybird rev: ${ladybird_rev}"
    echo "  EasyList rev: ${easylist_rev}"
    echo "  Copy into ssh://aur@aur.archlinux.org/ravel-browser.git:"
    echo "    packaging/aur/ravel-browser/PKGBUILD"
    echo "    packaging/aur/ravel-browser/.SRCINFO"
  fi
  echo ""
  echo "Nothing was committed or pushed."
}

main "$@"
