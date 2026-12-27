#!/usr/bin/env bash
# Common NullBee writes. Validate locally, then send exactly the checked text once.
set -euo pipefail
export LC_ALL=C.UTF-8

reject() { printf 'nullbee-safe: %s\n' "$*" >&2; exit 2; }
usage() {
  reject 'Usage: scripts/nullbee-safe.sh AUTHOR {comment KEY "body" | update KEY | checkpoint KEY | review KEY | card create} [OPTIONS]'
}

check_length() {
  # The NullBee CLI counts JavaScript UTF-16 units (two for a supplementary character).
  local units=${2//[$'\U00010000'-$'\U0010ffff']/xx}
  (( ${#units} <= 4000 )) || reject "$1 exceeds 4000 characters. Summarize the evidence before posting."
}

check_human() {
  local sha='(^|[^[:alnum:]])[[:xdigit:]]{7,40}([^[:alnum:]]|$)'
  local path='(^|[^[:alnum:]])([.~]*|[[:alnum:]_.-]+)/[[:alnum:]_.-]+'
  local file='[[:alnum:]_-]+\.(cpp|qml|rs|md|json|toml|sh|py|nix|h|log|txt)\b'
  local cmd='(^|[[:space:]])(git (diff|show|commit|status)|nix (develop|build)|cargo test|cmake --build|--verify-|rav-[0-9]+-)'
  check_length "$1" "$2"
  if [[ $2 =~ $sha || $2 =~ $path || $2 =~ $file || $2 =~ $cmd || $2 == *\`* ]]; then
    reject "$1 looks technical. Keep it in everyday English and move paths, commits, branches and commands to --notes."
  fi
}

(( $# >= 3 )) && [[ -n $1 && $1 != -* && $3 != -* ]] || usage
action=$2
case $action in
  card) [[ $3 == create ]] || usage ;;
  update|comment|checkpoint|review) ;;
  *) usage ;;
esac
args=("$1" "$action" "$3")
shift 3
body=()
while (( $# )); do
  case $1 in
    --done|--done=*) reject 'Builders leave work in_work. Only the owner marks it done.' ;;
    --approve|--request-changes|--no-state-change|--test|--json)
      args+=("$1"); shift; continue ;;
    --*=*) key=${1%%=*}; value=${1#*=}; shift ;;
    --*) (( $# >= 2 )) || usage; key=$1; value=$2; shift 2 ;;
    *) [[ $action == comment ]] || usage; body+=("$1"); shift; continue ;;
  esac
  case $key in
    --body-file|--brief-file|--notes-file)
      [[ -f $value && -r $value ]] || reject "Cannot read $key."
      value=$(<"$value")
      key=${key%-file} ;;
  esac
  [[ $value != --* ]] || reject "Missing or ambiguous value for $key."
  case $key in
    --state)
      [[ ! ${value,,} =~ ^[[:space:]]*done[[:space:]]*$ ]] ||
        reject 'Builders leave work in_work. Only the owner marks it done.' ;;
    --notes) check_length "$key" "$value" ;;
    --body) [[ $action == comment ]] || usage; body+=("$value"); continue ;;
    --summary|--brief|--stand|--next|--title|--blocker) check_human "$key" "$value" ;;
    --project|--kind|--priority|--area|--milestone|--parent|--progress|--duplicate-of|--branch|--sha) ;;
    *) reject "Unsupported option $key. Check nullbee --help." ;;
  esac
  args+=("$key" "$value")
done
if [[ $action == comment ]]; then
  [[ -n ${body[*]} ]] || usage
  check_human 'Comment' "${body[*]}"
  args=("${args[@]:0:3}" "${body[*]}" "${args[@]:3}")
fi
exec nullbee-as "${args[@]}"
