#!/usr/bin/env bash
# Read-only discovery, including on bare worker shells.
set -euo pipefail

usage() {
  printf '%s\n' \
    'Usage: scripts/ravel-doctor.sh [source path regex]' \
    '       scripts/ravel-doctor.sh --search REGEX [DIR]' \
    '       scripts/ravel-doctor.sh --json FILE [dotted.key]' \
    'Paths are relative to the caller. Use numeric components for array indices.' \
    'JSON prints raw strings or JSON values. Omit the key for the whole document.' \
    'Set RAVEL_DOCTOR_NO_PYTHON=1 for the awk reader (no Unicode escapes).'
}

# A PATH entry may be a stub. Resolve symlinks, restrict interpreter locations
# and check the standard library in isolation before handing it a file.
probe_python() {
  local candidate python result
  for candidate in "$@"; do
    [[ -f $candidate && -x $candidate ]] || continue
    python=$(readlink -f "$candidate" 2>/dev/null) || continue
    case $python in
      /usr/bin/python3*|/usr/local/bin/python3*|/nix/store/*/bin/python3*) ;;
      *) continue ;;
    esac
    result=$("$python" -IS -c 'import json; print(json.loads("42"))' 2>/dev/null) || continue
    if [[ $result == 42 ]]; then
      printf '%s\n' "$python"
      return 0
    fi
  done
  return 1
}

find_python() {
  [[ ${RAVEL_DOCTOR_NO_PYTHON:-0} != 1 ]] || return 1
  # Only scan the store if the normal system and PATH candidates failed.
  probe_python "$(type -P python3 || :)" /usr/bin/python3 /run/current-system/sw/bin/python3 ||
    probe_python /nix/store/*-python3-[0-9]*.[0-9]*.[0-9]*/bin/python3
}

# Parse a small document before printing anything. Track the current path so
# duplicate leaf names in other objects and JSON-looking text cannot match.
json_awk() {
  LC_ALL=C JSON_KEY="$2" awk '
    function fail(message) { print "JSON: " message > "/dev/stderr"; exit 1 }
    function space() { sub(/^[ \t\r\n]+/, "", rest) }
    function take(c) {
      if (substr(rest,1,1) != c) return 0
      rest = substr(rest,2)
      return 1
    }
    function string(    c,s,i) {
      if (!take("\"")) fail("expected string")
      while (!take("\"")) {
        c = substr(rest,1,1)
        if (!length(c) || c ~ /[[:cntrl:]]/) fail("invalid string")
        rest = substr(rest,2)
        if (c == "\\") {
          c = substr(rest,1,1)
          if (c == "u") fail("Unicode escapes require Python")
          i = index("\"\\/bfnrt", c)
          if (!i || !length(c)) fail("invalid escape")
          c = substr("\"\\/\b\f\n\r\t",i,1)
          rest = substr(rest,2)
        }
        s = s c
      }
      return s
    }
    function value(depth,matched,    start,obj,end,k,n,quoted,s) {
      if (depth > 128) fail("nesting too deep")
      space()
      start = length(rest)
      obj = take("{")
      if (obj || take("[")) {
        end = obj ? "}" : "]"
        space()
        if (!take(end)) {
          do {
            space()
            if (obj) {
              k = string()
              space()
              if (!take(":")) fail("expected colon")
            } else k = n++
            value(depth+1, matched && depth < count && ("x" k == "x" key[depth+1]))
            space()
          } while (take(","))
          if (!take(end)) fail("missing closing delimiter")
        }
      } else if (substr(rest,1,1) == "\"") {
        quoted = 1
        s = string()
      } else if (match(rest,/^(true|false|null|-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?)/)) {
        rest = substr(rest,RLENGTH+1)
      } else fail("invalid value")
      if (matched && depth == count) {
        found = 1
        result = quoted && count ? s : substr(doc,length(doc)-start+1,start-length(rest))
      }
    }
    { doc = doc $0 "\n" }
    END {
      count = split(ENVIRON["JSON_KEY"],key,/[.]/)
      rest = doc
      value(0,1)
      space()
      if (length(rest)) fail("trailing data")
      if (!found) fail("key not found")
      print result
    }
  ' < "$1"
}

json_read() {
  local python
  [[ -f $1 && -r $1 ]] || { echo "Cannot read JSON file: $1" >&2; return 1; }
  if python=$(find_python); then
    "$python" -IS -c '
import json, sys
try:
    with open(sys.argv[1], encoding="utf-8") as stream:
        value = json.load(stream)
    path = sys.argv[2]
    if path:
        for key in path.split("."):
            if isinstance(value, list) and key.isdecimal() and str(int(key)) == key:
                value = value[int(key)]
            elif isinstance(value, dict):
                value = value[key]
            else:
                raise KeyError(key)
    print(value if path and isinstance(value, str) else json.dumps(value))
except (OSError, ValueError, LookupError, RecursionError) as error:
    sys.exit(f"JSON: {error}")
' "$1" "$2"
  else
    json_awk "$1" "$2"
  fi
}

case ${1:-} in
  -h|--help) usage; exit 0 ;;
  --json|--search)
    (( $# == 2 || $# == 3 )) || { usage >&2; exit 2; }
    if [[ $1 == --search ]]; then
      exec grep -rnE -e "$2" -- "${3:-.}"
    fi
    json_read "$2" "${3:-}"
    exit 0 ;;
  *) (( $# <= 1 )) || { usage >&2; exit 2; } ;;
esac

for tool in grep find awk git; do
  printf '%-8s %s\n' "$tool" "$(command -v "$tool" || echo missing)"
done

cd "$(dirname "${BASH_SOURCE[0]}")/.."
root=$(pwd -P)
branch=unknown
base=unknown
if command -v git >/dev/null && top=$(git rev-parse --show-toplevel 2>/dev/null); then
  root=$top
  cd "$root"
  branch=$(git branch --show-current 2>/dev/null || echo unknown)
  if [[ -z $branch ]]; then
    branch="detached at $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
  fi
  for ref in main origin/main; do
    if common=$(git merge-base HEAD "$ref" 2>/dev/null); then
      base="$ref at $common"
      break
    fi
  done
fi
printf 'Repository root: %s\nBranch: %s\nBase: %s\n' "$root" "$branch" "$base"

pin=pins/ladybird.json
rev=$(json_read "$pin" rev 2>/dev/null) || rev=
printf 'Ladybird pin (%s): %s\n' "$pin" "${rev:-unavailable}"

echo 'Source files:'
if [[ ! -d shell/src ]]; then
  echo 'shell/src unavailable'
  exit 0
fi
pattern=${1:-'/(TabManager|RavelConfig|RavelWebViewItem)[^/]*$'}
find shell/src -type f \( -name '*.cpp' -o -name '*.h' \) | sort | {
  grep -Ei -e "$pattern" || {
    rc=$?
    if (( rc == 1 )); then echo 'No matching source files.'; else exit "$rc"; fi
  }
}
