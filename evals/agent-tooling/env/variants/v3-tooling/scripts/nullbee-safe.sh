#!/usr/bin/env bash
# Validate one Ravel write locally. Never query or mutate the tracker for help.
set -euo pipefail
export LC_ALL=C.UTF-8

reject() { printf 'nullbee-safe: %s\n' "$*" >&2; exit 2; }
usage() {
  echo 'Usage: ./scripts/nullbee-safe.sh AUTHOR COMMAND [OPTIONS]
  card create --project ravel --kind KIND --priority PRIORITY --title TITLE --summary TEXT [--state STATE]
  update RAV-N --state in_work [--summary TEXT]
  comment RAV-N "Plain text" [--notes TEXT | --notes-file PATH]
  review RAV-N (--approve | --request-changes) --sha SHA --branch NAME --summary TEXT [--notes TEXT | --notes-file PATH]
Use --body-file PATH instead of comment text. Keep technical evidence in notes.
Limit each message and notes to 4000 UTF-16 units. Only the owner marks work done.'
}
invalid() { usage >&2; exit 2; }
for arg in "$@"; do
  case $arg in -h|--help) usage; exit 0 ;; esac
done

check_tracker() {
  local retired='runic-linear-as|linear\.app|(^|[^[:alnum:]])(lin|linear)-[0-9]+'
  [[ ! ${1,,} =~ $retired ]] || reject 'Use NullBee only. Remove retired tracker references.'
}

check_length() {
  # NullBee's JavaScript CLI counts a supplementary character as two units.
  local units=${2//[$'\U00010000'-$'\U0010ffff']/xx}
  (( ${#units} <= 4000 )) ||
    reject "$1 has ${#2} characters (${#units} UTF-16 units, limit 4000). Summarize before sending."
}

check_human() {
  local text=${2,,}
  local sha='(^|[^[:alnum:]])[[:xdigit:]]{7,40}([^[:alnum:]]|$)'
  local path='(^|[^[:alnum:]])([.~]*|[[:alpha:]_.-][[:alnum:]_.-]*)/[[:alnum:]_.~-]'
  local file='[[:alnum:]_-]+\.(cpp|qml|rs|md|json|toml|sh|py|nix|h|log|txt)\b'
  local cmd='(^|[^[:alnum:]_])(git|nix|cargo|cmake|ninja|ctest|bash|sh|sudo|python[0-9.]*|npm|curl|wget|grep|rg|chmod|rm|mkdir|echo|systemd-run|flock|nullbee-as|ls|cat|cd|cp|mv|sed|awk|printf|ssh|env)[[:space:]]+[^[:space:]]'
  local syntax='(^|[[:space:]])([[:alpha:]_][[:alnum:]_]*=|[$] |[[:alnum:]_-]+[[:space:]]+-[[:alpha:]])|[|][|]|&&'
  local jargon='(^|[^[:alnum:]])(cgroup|mcp|ipc|webcontent|sha)([^[:alnum:]]|$)|rav-[0-9]+-|--[[:alpha:]]|[$][(]|`'
  check_length "$1" "$2"
  if [[ $text =~ $sha || $text =~ $path || $text =~ $file || $text =~ $cmd || $2 =~ $syntax || $text =~ $jargon ]]; then
    reject "$1 looks technical. Move paths, commits, commands and jargon to --notes."
  fi
}

(( $# >= 3 )) && [[ $1 =~ [^[:space:]] && $1 != -* ]] || invalid
check_tracker "$1"
action=$2
case $action in
  card) [[ $3 == create ]] || invalid ;;
  update|comment|review|checkpoint)
    [[ $3 =~ ^RAV-[1-9][0-9]*$ ]] || reject 'Expected a Ravel NullBee key (RAV-N).' ;;
  *) invalid ;;
esac
args=("$1" "$action" "$3")
shift 3
body=()
verdict=
declare -A seen=()
while (( $# )); do
  case $1 in
    --done|--done=*) reject 'Leave work in_work. Only the owner marks it done.' ;;
    --approve|--request-changes)
      [[ $action == review && -z $verdict ]] || invalid
      verdict=$1; args+=("$1"); shift; continue ;;
    --no-state-change|--test|--json)
      args+=("$1"); shift; continue ;;
    --*=*) key=${1%%=*}; value=${1#*=}; shift ;;
    --*) (( $# >= 2 )) || invalid; key=$1; value=$2; shift 2 ;;
    *) [[ $action == comment ]] || invalid; body+=("$1"); shift; continue ;;
  esac
  case $key in
    --body-file|--brief-file|--notes-file)
      [[ -f $value && -r $value ]] || reject "Cannot read $key."
      # Preserve trailing newlines and reject NULs instead of silently stripping them.
      file=$value
      value=
      if IFS= read -r -d '' value < "$file"; then reject "$key must be a text file."; fi
      key=${key%-file} ;;
  esac
  [[ $value =~ [^[:space:]] && $value != --* && $value != -h ]] || reject "Missing or ambiguous value for $key."
  check_tracker "$value"
  case $key in
    --state)
      [[ ! ${value,,} =~ ^[[:space:]]*done[[:space:]]*$ ]] ||
        reject 'Leave work in_work. Only the owner marks it done.' ;;
    --notes)
      check_length "$key" "$value"
      [[ $action == comment || $action == review || $action == checkpoint ]] ||
        reject 'Use a separate comment for technical notes.' ;;
    --body) [[ $action == comment ]] || invalid; body+=("$value"); continue ;;
    --summary|--brief|--stand|--next|--title|--blocker) check_human "$key" "$value" ;;
    --project) [[ $value == ravel ]] || invalid ;;
    --parent|--duplicate-of) [[ $action == comment || $value =~ ^RAV-[1-9][0-9]*$ ]] || invalid ;;
    --sha) [[ $value =~ ^[[:xdigit:]]{7,40}$ ]] || reject 'Expected a commit SHA.' ;;
    --branch) [[ $value != -* && ! $value =~ [[:space:]] ]] || invalid ;;
    --kind|--priority|--area|--milestone|--progress) ;;
    *) reject "Unsupported option $key. See ./scripts/nullbee-safe.sh --help." ;;
  esac
  [[ $key == --blocker || ! -v seen[$key] ]] || reject "Duplicate $key."
  seen[$key]=1
  args+=("$key" "$value")
done

case $action in
  card)
    for key in --project --title --kind --priority --summary; do
      [[ -v seen[$key] ]] || reject "Missing $key for card create."
    done ;;
  comment)
    [[ ${body[*]} =~ [^[:space:]] ]] || invalid
    check_tracker "${body[*]}"
    check_human 'Comment' "${body[*]}"
    args=("${args[@]:0:3}" "${body[*]}" "${args[@]:3}") ;;
  review)
    [[ -n $verdict && -v seen[--sha] && -v seen[--branch] && -v seen[--summary] ]] ||
      reject 'Review needs one verdict, --sha, --branch and --summary.' ;;
  update|checkpoint) (( ${#seen[@]} )) || invalid ;;
esac
exec nullbee-as "${args[@]}"
