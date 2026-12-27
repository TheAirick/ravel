#!/usr/bin/env bash
# Runs every Python check of AGENTS.md section 4 in the dev shell you are in, instead of starting one for each:
#
#   scripts/python-checks.sh           # in this checkout's dev shell, already entered: run them all
#   scripts/python-checks.sh --list    # anywhere: only print them, without Nix or Python
#
# It only compares the Ladybird revision of the dev shell with pins/ladybird.json. A dev shell with the same revision but
# other packages or settings is not noticed. Entering a new dev shell can start a Ladybird engine build.
#
# The list is read from AGENTS.md of this checkout with cloud-test's rule, so a new check needs no change here. Each
# check is its own process, started in the checkout's top folder with nothing to read on stdin: from a program that
# gives its commands a socket there, bash starts the way a remote login does and reads ~/.bashrc, which changes the PATH
# a check has set. A failure never stops the ones after it.
# Exit 1: a check failed. Exit 2: nothing was run, and the message says why. It never starts Nix itself.
set -uo pipefail

main() {
  local root section unread pin check start ms rc failed=0 n=0
  local -a checks words results=()
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd) && cd "$root" || return 2

  section=$(sed -n '/^## 4\./,/^## 5\./p' AGENTS.md) || return 2
  # The same rule as PY_CHECKS in scripts/cloud-test.sh; scripts/test_python_checks.py compares the two.
  mapfile -t checks < <(sed -n -E 's/^nix develop --command (python3 scripts\/[A-Za-z0-9_.\/-]+\.py( --[a-z0-9-]+)*) *$/\1/p' \
    <<< "$section" | awk '!seen[$0]++')
  # A Python line that rule can't read would be left out without a word: stop instead.
  unread=$(grep -v '^ *#' <<< "$section" | grep -w python3 \
    | grep -v -E '^nix develop --command python3 scripts/[A-Za-z0-9_./-]+\.py( --[a-z0-9-]+)* *$')
  if [ -n "$unread" ]; then
    printf 'python-checks: AGENTS.md section 4 has a Python check this script cannot read:\n%s\n' "$unread" >&2
    return 2
  elif [ "${#checks[@]}" -eq 0 ]; then
    echo "python-checks: no Python checks found in AGENTS.md section 4" >&2
    return 2
  fi

  case "${1-}" in
    "") ;;
    --list) printf '%s\n' "${checks[@]}"; return 0 ;;
    *) echo "python-checks: unknown option: $1 (only --list)" >&2; return 2 ;;
  esac

  pin=$(sed -n -E 's/^ *"rev": *"([0-9a-f]+)".*/\1/p' pins/ladybird.json)
  if [ -z "$pin" ] || [ "${LADYBIRD_PIN_REV-}" != "$pin" ]; then
    echo "python-checks: needs a dev shell with this checkout's Ladybird revision (${pin:-not found in pins/ladybird.json})," >&2
    echo "but LADYBIRD_PIN_REV is ${LADYBIRD_PIN_REV:-not set}. Run scripts/python-checks.sh in this checkout's dev shell." >&2
    echo "Entering a dev shell can start a Ladybird engine build. To only see the checks: scripts/python-checks.sh --list" >&2
    return 2
  fi

  trap 'exit 130' INT
  trap 'exit 143' TERM
  for check in "${checks[@]}"; do
    n=$((n + 1))
    echo "[python-checks] $n/${#checks[@]} $check"
    read -ra words <<< "$check"
    start=${EPOCHREALTIME/[.,]/}
    "${words[@]}" < /dev/null
    rc=$?
    ms=$(((${EPOCHREALTIME/[.,]/} - start) / 1000))
    if [ "$rc" = 0 ]; then
      results+=("PASS          $ms ms  $check")
    else
      results+=("FAIL (exit $rc) $ms ms  $check")
      failed=$((failed + 1))
    fi
  done
  printf '\n'
  printf '[python-checks] %s\n' "${results[@]}"
  echo "[python-checks] ${#checks[@]} checks, $failed failed"
  [ "$failed" = 0 ]
}

# In main(), so editing this file during a run can't change what runs.
main "$@"; exit $?
