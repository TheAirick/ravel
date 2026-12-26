#!/usr/bin/env bash
# Checks that nothing runs on the cloud builder unless the shared lock (scripts/lib/cloud-vm.sh,
# cloud_vm_lock) is really held. Offline, in seconds, and only on a throwaway lock in a temporary
# directory (RAVEL_CLOUD_LOCK), never ~/.cache/ravel/cloud-build.lock. No VM, gcloud or SSH: fakes of
# runic-cloud-build, gcloud and ssh record whether a build step ran.
#   scripts/tests/cloud-lock.sh
#
#   1. Another process holds the lock; scripts/cloud-build.sh, scripts/cloud-test.sh and
#      scripts/arch-early-check.sh queue for it; only their waiting `flock` child is killed. Each must exit 75 and run nothing.
#   2. RAVEL_CLOUD_LOCK_HELD=1 is not trusted on its own: fd 9 closed, fd 9 on another file, or fd 9
#      on the lock file while someone else holds the lock -> exit 75, nothing run.
#   3. The normal paths still work: a free lock, a lock that is released while queued, and a lock
#      a parent really holds and hands down on fd 9 (scripts/ladybird-nightly.sh).
set -uo pipefail

main() {
  local root
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
  command -v flock >/dev/null || { echo "cloud-lock: flock not found (util-linux)" >&2; return 77; }

  T=$(mktemp -d "${TMPDIR:-/tmp}/ravel-cloud-lock-test-XXXXXX") || return 70
  HOLDER=""
  trap 'release_holder; rm -rf "$T"' EXIT
  LOCK=$T/cloud-build.lock
  local fails=0

  # Fakes on PATH. Each build step leaves a mark in $T/ran; nothing reaches a real machine.
  mkdir -p "$T/bin" "$T/active"
  local tool
  for tool in runic-cloud-build ssh gcloud; do
    printf '#!/bin/sh\necho "%s $*" >> "%s/ran"\nexit 1\n' "$tool" "$T" > "$T/bin/$tool"
    chmod +x "$T/bin/$tool"
  done
  : > "$T/cloud-builder.env"
  : > "$T/fake-key"

  # run_env [NAME=VALUE...] COMMAND...: COMMAND with a fake VM config, fakes on PATH, a throwaway
  # lock and a throwaway active directory: whatever RUNIC_CLOUD_* the caller has set, this never
  # reaches the real VM or the real lock. At most 60 s, so a script that goes on unlocked into its
  # remote steps (where the fakes would keep it retrying) fails the test instead of hanging it.
  run_env() {
    local vars=()
    while [ $# -gt 0 ] && [[ $1 == *=* ]]; do vars+=("$1"); shift; done
    env -u RAVEL_CLOUD_LOCK_HELD PATH="$T/bin:$PATH" RAVEL_CLOUD_LOCK="$LOCK" \
      RUNIC_CLOUD_CONFIG="$T/cloud-builder.env" RUNIC_CLOUD_ACTIVE="$T/active" \
      RUNIC_GCLOUD="$T/bin/gcloud" RUNIC_CLOUD_KEEP=1 RUNIC_CLOUD_PROJECT=ravel-lock-test \
      RUNIC_CLOUD_ZONE=nowhere RUNIC_CLOUD_VM=ravel-lock-test RUNIC_CLOUD_USER=nobody \
      RUNIC_CLOUD_KEY="$T/fake-key" "${vars[@]}" timeout 60 "$@"
  }

  check() { # NAME CONDITION...
    local name=$1; shift
    if "$@"; then echo "PASS: $name"; else echo "FAIL: $name"; fails=$((fails + 1)); fi
  }
  # shellcheck disable=SC2329 # both are called through check()
  nothing_ran() { [ ! -s "$T/ran" ]; }
  # shellcheck disable=SC2329
  ran() { grep -q "^$1 " "$T/ran" 2>/dev/null; }

  # hold_lock: another process takes the lock and keeps it until release_holder.
  hold_lock() {
    (exec 9>"$LOCK"; flock 9; exec sleep 300) &
    HOLDER=$!
    for _ in $(seq 1 100); do
      flock -n "$LOCK" true || return 0
      sleep 0.05
    done
    echo "cloud-lock: the holder never took the lock" >&2
    return 1
  }
  release_holder() {
    [ -n "${HOLDER:-}" ] || return 0
    kill "$HOLDER" 2>/dev/null
    wait "$HOLDER" 2>/dev/null
    HOLDER=""
  }

  # ppid_of PID: PID's parent (read from /proc: no procps needed).
  ppid_of() {
    local stat ppid
    stat=$(cat "/proc/$1/stat" 2>/dev/null) || return 1
    stat=${stat##*) }  # after "pid (comm) ": state ppid ...
    read -r _ ppid _ <<< "$stat"
    echo "$ppid"
  }

  # flock_child PID: a process named flock that PID started, up to 3 levels down (a function run
  # in the background is a subshell; under it run timeout, then the script under test). Only this
  # test's own processes match, never another user's flock queued on the real lock.
  flock_child() {
    local d p
    for d in /proc/[0-9]*; do
      [ "$(cat "$d/comm" 2>/dev/null)" = flock ] || continue
      p=${d#/proc/}
      for _ in 1 2 3; do
        p=$(ppid_of "$p") || break
        [ "$p" = "$1" ] && { echo "${d#/proc/}"; return 0; }
      done
    done
    return 1
  }

  # waiting_flock PID ERR: the PID of PID's blocking `flock` child, once PID has said (in its stderr
  # file ERR) that it is waiting; so the quick `flock -n` try before the wait is never the one found.
  waiting_flock() {
    local f
    for _ in $(seq 1 200); do
      if grep -q 'waiting for' "$2" 2>/dev/null && f=$(flock_child "$1"); then
        echo "$f"; return 0
      fi
      kill -0 "$1" 2>/dev/null || return 1
      sleep 0.05
    done
    return 1
  }

  # interrupted NAME COMMAND...: COMMAND queues behind the holder; kill only its waiting flock.
  interrupted() {
    local name=$1; shift
    rm -f "$T/ran"
    hold_lock || { fails=$((fails + 1)); return; }
    run_env "$@" > "$T/out" 2> "$T/err" &
    local pid=$! fl rc
    if fl=$(waiting_flock "$pid" "$T/err"); then
      kill -TERM "$fl"
      wait "$pid"; rc=$?
      release_holder
    else
      echo "cloud-lock: $name never queued for the lock: $(cat "$T/err")" >&2
      release_holder
      wait "$pid"; rc="never-queued"
    fi
    check "$name: exits 75 when its waiting flock is killed (got $rc)" [ "$rc" = 75 ]
    check "$name: no build step ran" nothing_ran
    check "$name: says why" grep -q "could not get $LOCK" "$T/err"
  }

  local cb=$root/scripts/cloud-build.sh ct=$root/scripts/cloud-test.sh
  interrupted "cloud-build.sh" "$cb" . ravel
  interrupted "cloud-build.sh --cloud" "$cb" --cloud . ravel
  interrupted "cloud-test.sh --host" "$ct" --host fake@ravel-cloud-lock.invalid --skip-cargo
  interrupted "arch-early-check.sh" "$root/scripts/arch-early-check.sh" --logs "$T/arch-logs"

  # --- RAVEL_CLOUD_LOCK_HELD=1 must be backed by a real lock on fd 9 ------------------------------
  local rc
  rm -f "$T/ran"
  run_env RAVEL_CLOUD_LOCK_HELD=1 "$cb" . ravel > /dev/null 2> "$T/err" 9>&-; rc=$?
  check "HELD=1, fd 9 closed: exits 75 (got $rc)" [ "$rc" = 75 ]
  check "HELD=1, fd 9 closed: no build step ran" nothing_ran

  rm -f "$T/ran"
  run_env RAVEL_CLOUD_LOCK_HELD=1 "$cb" --cloud . ravel > /dev/null 2> "$T/err" 9>&-; rc=$?
  check "HELD=1 (--cloud), fd 9 closed: exits 75 (got $rc)" [ "$rc" = 75 ]
  check "HELD=1 (--cloud), fd 9 closed: no build step ran" nothing_ran

  rm -f "$T/ran"
  : > "$T/other-file"
  run_env RAVEL_CLOUD_LOCK_HELD=1 "$cb" . ravel > /dev/null 2> "$T/err" 9>"$T/other-file"; rc=$?
  check "HELD=1, fd 9 on another file: exits 75 (got $rc)" [ "$rc" = 75 ]
  check "HELD=1, fd 9 on another file: no build step ran" nothing_ran

  rm -f "$T/ran"
  hold_lock || fails=$((fails + 1))
  run_env RAVEL_CLOUD_LOCK_HELD=1 "$cb" . ravel > /dev/null 2> "$T/err" 9>>"$LOCK"; rc=$?
  release_holder
  check "HELD=1, fd 9 on the lock file but someone else holds it: exits 75 (got $rc)" [ "$rc" = 75 ]
  check "HELD=1, lock held by someone else: no build step ran" nothing_ran

  # --- explicit local-only routes do not block on the cloud lock or register VM use --------------
  rm -f "$T/ran"
  rm -rf "$T/active" && mkdir -p "$T/active"
  hold_lock || fails=$((fails + 1))
  run_env "$cb" --local . ravel > /dev/null 2> "$T/err"; rc=$?
  check "explicit --local runs while cloud lock is held (exit $rc)" ran runic-cloud-build
  check "explicit --local leaves active dir untouched" [ -z "$(ls -A "$T/active" 2>/dev/null)" ]
  rm -f "$T/ran"
  run_env "$cb" --local-ref .#ravel > /dev/null 2> "$T/err"; rc=$?
  release_holder
  check "explicit --local-ref runs while cloud lock is held (exit $rc)" ran runic-cloud-build
  check "explicit --local-ref leaves active dir untouched" [ -z "$(ls -A "$T/active" 2>/dev/null)" ]

  # --- the normal paths still build -------------------------------------------------------------
  # (The fake runic-cloud-build exits 1, so cloud-build.sh exits 1 after running it.)
  rm -f "$T/ran"
  run_env "$cb" . ravel > /dev/null 2> "$T/err"; rc=$?
  check "free lock: the build ran (exit $rc)" ran runic-cloud-build
  check "free lock: not refused" [ "$rc" != 75 ]

  rm -f "$T/ran"
  hold_lock || fails=$((fails + 1))
  run_env "$cb" . ravel > /dev/null 2> "$T/err" &
  local pid=$!
  if waiting_flock "$pid" "$T/err" > /dev/null; then
    check "queued build: nothing ran while the lock was held" nothing_ran
  else
    check "queued build: it queued for the lock" false
  fi
  release_holder
  wait "$pid"; rc=$?
  check "queued build: ran once the lock was free (exit $rc)" ran runic-cloud-build

  rm -f "$T/ran"
  (
    exec 9>"$LOCK"
    flock -n 9 || exit 99
    run_env RAVEL_CLOUD_LOCK_HELD=1 "$cb" . ravel > /dev/null 2> "$T/err"
  ); rc=$?
  check "HELD=1 with the lock really held on fd 9: the build ran (exit $rc)" ran runic-cloud-build
  check "HELD=1 with the lock really held on fd 9: not refused" [ "$rc" != 75 ]

  if [ "$fails" = 0 ]; then
    echo "cloud-lock: all checks passed"
  else
    echo "cloud-lock: $fails check(s) failed"
  fi
  [ "$fails" = 0 ]
}

main "$@"; exit $?
