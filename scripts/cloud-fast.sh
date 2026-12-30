#!/usr/bin/env bash
# Tier 1. Run --help for options. See AGENTS.md §5 for scope and examples.
set -euo pipefail

main() {
  local root
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
  cd "$root"
  source scripts/lib/cloud-vm.sh
  scratch=$(mktemp -d)
  runner=
  cleanup() {
    trap '' HUP INT TERM
    if [[ -n $runner ]]; then
      kill "$runner" 2>/dev/null || true
      wait "$runner" 2>/dev/null || true
    fi
    cloud_vm_release
    rm -rf -- "$scratch"
  }
  trap cleanup EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP
  python3 scripts/lib/cloud_fast.py plan "$scratch" "$@"
  [[ -f $scratch/options ]] || return 0 # --help or --dry-run
  # Only validated names, hashes and integers, quoted by the planner.
  source "$scratch/options"
  out=$(<"$scratch/output")
  mkdir "$scratch/stage"
  if (( worktree )); then
    # Ignore tracked deletions. Never recurse into an ignored directory that
    # replaced a tracked file, or dereference a symlink replacing its parent.
    git ls-files -zco --exclude-standard | python3 -c '
import os, sys
from pathlib import Path
for name in sorted(set(sys.stdin.buffer.read().split(b"\0")) - {b""}):
    p = Path(os.fsdecode(name))
    if not any(q.is_symlink() for q in p.parents) and (p.is_symlink() or p.is_file()):
        sys.stdout.buffer.write(name + b"\0")' |
      tar --no-recursion --null -T - -cf - | tar -C "$scratch/stage" -xf -
  else
    git archive "$sha" | tar -C "$scratch/stage" -xf -
  fi
  mkdir -p "$out"
  python3 scripts/lib/cloud_fast.py manifest "$scratch/stage" > "$out/manifest-sha256.txt"
  digest=$(sha256sum < "$out/manifest-sha256.txt" | cut -d' ' -f1)
  echo "local SHA-256 $digest"
  cp scripts/lib/{cloud_fast.py,cloud-fast-run.sh} "$scratch/"
  echo "$digest" > "$scratch/expected"

  cloud_vm_config
  cloud_vm_configured || { echo 'No configured cloud VM' >&2; exit 69; }
  unset RUNIC_CLOUD_KEEP
  cloud_vm_register "ravel-cloud-fast $key"
  cloud_vm_lock
  cloud_vm_start || exit 69
  local -a remote=(ssh -o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no
    -o ConnectTimeout=10 -o ConnectionAttempts=15 -o ServerAliveInterval=15 -i "$CLOUD_KEY" "${CLOUD_SSH_HOSTKEY_OPTS[@]}" "$CLOUD_HOST")
  local run="ravel-fast/.run-${scratch##*/}" rc=0
  # Unique transport directory. Serialize sync, pruning and build on the VM too,
  # even if an earlier SSH client disappeared without its job exiting.
  tar -C "$scratch" -czf - stage cloud_fast.py cloud-fast-run.sh options expected changed |
    cloud_nolock "${remote[@]}" "set -e; umask 022; test ! -L ravel-fast; mkdir -p ravel-fast; mkdir $run; cd $run; tar -mxzf -"
  echo "Synced in ${SECONDS}s including VM start. Checking remote inventory..."
  # wait is interruptible even when the supervisor signals just this shell.
  "${remote[@]}" "cd $run && flock -o -w 180 -E 75 ../run.lock bash cloud-fast-run.sh" 9>&- </dev/null &
  runner=$!
  wait "$runner" || rc=$?
  runner=
  if ((rc == 75)); then
    echo 'Remote build lock busy. Deferred.' >&2
    return 75
  fi
  cloud_nolock "${remote[@]}" "cd $run && tar -cf - logs summary.md && cd .. && rm -rf -- ${run##*/}" |
    python3 scripts/lib/receive_artifacts.py fast "$out"
  printf '\nElapsed including VM startup and transfer: %ss. Runner exit: %s.\n' "$SECONDS" "$rc" >> "$out/summary.md"
  cat "$out/summary.md"
  echo "Evidence: $out"
  (( rc == 0 )) || return "$rc"
  grep -qx 'All selected steps passed.' "$out/summary.md"
}
main "$@"; exit $?
