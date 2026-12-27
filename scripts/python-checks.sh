#!/usr/bin/env bash
# Runs every Python check of AGENTS.md section 4 in one dev shell, instead of starting a dev shell for each:
#
#   scripts/python-checks.sh --list    # only print them; needs no dev shell and no Python
#   timeout 120 nix develop --offline --max-jobs 0 --option substitute false --command scripts/python-checks.sh
#
# The second runs them all, in a dev shell that is already in the Nix store. Where it is not, that stops with an error;
# without those options Nix would compile the Ladybird engine first, which takes 30 to 90 minutes and has to be planned.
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
    echo "python-checks: not in this checkout's dev shell. This starts it only if it is in the Nix store, and builds nothing:" >&2
    echo "  timeout 120 nix develop --offline --max-jobs 0 --option substitute false --command scripts/python-checks.sh" >&2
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
