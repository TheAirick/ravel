#!/usr/bin/env bash
# RAV-307: speed and memory of one Ravel build against another, for the release notes.
#
#   scripts/bench/build-figures.sh --new <rev> --old <rev> --out <folder>
#   scripts/bench/build-figures.sh --new HEAD --old 13af707 --out /tmp/figures
#
# Writes <folder>/build-figures.md (the table), website.json (the same for the website) and build-figures.json
# (every single run). About 25 minutes on the shared cloud builder once both builds are cached there. What is
# measured, and when a difference counts: docs/benchmarking.md, "Figures for every build".
#
# Options:
#   --new REV, --old REV   the build to judge and the one to compare it with: commits of this repository
#   --out FOLDER           where the results go
#   --speed-runs N         counted turns of the speed part (default and at least 10). The memory part always
#                          has 5 sessions of each build: the machine has no room for more
#
# What happens (nothing runs on this machine except writing the table):
#   1. Counts itself as a user of the VM. A waiting full test (scripts/cloud-test.sh) always goes first:
#      before the lock is taken, and again between the two parts.
#   2. Under ~/.cache/ravel/cloud-build.lock: builds both commits through scripts/cloud-build.sh and runs
#      scripts/bench/build_figures.py there, "speed" and then "memory", as user services.
#   3. Each part holds the VM's own run lock (~/ravel-cloud-test/run.lock) from its beginning to its end, so no full
#      test can run beside it. If another job has that lock, the part waits for it, up to 90 minutes.
#   4. The VM stops 4 hours after each start, and Google can take it away at any time. A part only starts
#      with enough time left, and a part that was cut off runs again from its beginning.
# Exit code: 0 with a table (whatever the verdicts), anything else without one.
set -uo pipefail

NIXPKGS=github:NixOS/nixpkgs/aa994752b26810444f71141fd14eb427c0748824 # only for git, to fetch Speedometer
SENT=(build_figures.py build_figures_pages.py speedometer.py tab-showcase/drivers.py tab-showcase/showcase.py tab-showcase/probes.py tab-showcase/sites.py)
SPEED_MIN=15 # VM minutes a part needs at most
MEMORY_MIN=30
RUN_LOCK=ravel-cloud-test/run.lock # on the VM: full tests and other long runs hold it, even when their local script is gone
RUN_LOCK_WAIT=90 # minutes to wait for it

say() { echo "build-figures: $*" >&2; }

main() {
  HERE=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)
  ROOT=$(cd "$HERE/../.." && pwd)
  local new="" old="" out="" speed_runs=10 cut_off=0
  while [ $# -gt 0 ]; do
    case "$1" in
      -h|--help) sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      --new|--old|--out|--speed-runs)
        [ $# -ge 2 ] || { say "$1 needs a value"; return 2; }
        case "$1" in
          --new) new=$2 ;; --old) old=$2 ;; --out) out=$2 ;;
          --speed-runs) speed_runs=$2 ;;
        esac
        shift 2 ;;
      *) say "unknown argument: $1"; return 2 ;;
    esac
  done
  [ -n "$new" ] && [ -n "$old" ] && [ -n "$out" ] || { say "--new, --old and --out are all needed (see --help)"; return 2; }
  case "$speed_runs" in ''|*[!0-9]*) say "bad number of runs: $speed_runs"; return 2 ;; esac
  [ "$speed_runs" -ge 10 ] || { say "at least 10 speed runs, or the table can miss more than it says"; return 2; }
  new=$(git -C "$ROOT" rev-parse --verify --quiet "$new^{commit}") || { say "--new is not a commit here"; return 2; }
  old=$(git -C "$ROOT" rev-parse --verify --quiet "$old^{commit}") || { say "--old is not a commit here"; return 2; }
  mkdir -p "$out" && out=$(cd "$out" && pwd) || return 70
  rm -f "$out"/{speed,memory,build-figures}.json "$out/build-figures.md" "$out/website.json"

  # shellcheck source=scripts/lib/cloud-vm.sh
  . "$ROOT/scripts/lib/cloud-vm.sh"
  cloud_vm_config
  cloud_vm_configured || { say "no cloud VM configured (see scripts/lib/cloud-vm.sh)"; return 69; }
  [ -f "$CLOUD_KEY" ] || { say "SSH key not found: $CLOUD_KEY"; return 69; }
  KEEPER="" WORKTREE="" UNIT="" SSH=() BUILT_ON="" LOCKED=0
  RDIR=ravel-figures/$$-$(date +%H%M%S)
  # One copy of the scripts for both parts: edits made meanwhile can't leak in.
  SCRIPTS=$(mktemp "${TMPDIR:-/tmp}/ravel-figures-XXXXXX.tar") || return 70
  trap cleanup EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP
  tar -C "$HERE" -cf "$SCRIPTS" "${SENT[@]}" || return 70
  cloud_vm_register "ravel-build-figures $ROOT"

  local part need runs try rc
  for part in speed memory; do
    if [ "$part" = speed ]; then need=$SPEED_MIN runs=$speed_runs; else need=$MEMORY_MIN runs=5; fi
    rc=71
    for try in 1 2 3; do
      get_vm "$need" || return 69
      build_both "$new" "$old" || return 1
      run_part "$part" "$runs" "$out"
      rc=$?
      if [ "$rc" = 75 ]; then
        say "another job on the VM took its run lock first (try $try of 3)"
        continue
      fi
      [ "$rc" = 71 ] || break
      cut_off=$((cut_off + 1))
      say "the VM went away during the $part part (try $try of 3)"
      let_go
    done
    [ "$rc" = 0 ] || { say "the $part part failed (exit $rc); see $out/$part.log"; return "$rc"; }
  done
  "${SSH[@]}" "rm -rf $RDIR"
  let_go
  python3 "$HERE/build_figures.py" report --dir "$out" --new "$new" --old "$old" --cut-off "$cut_off" || return 1
  say "wrote $out/build-figures.md and build-figures.json"
}

# shellcheck disable=SC2329 # run by the EXIT trap
cleanup() {
  [ -n "$UNIT" ] && [ "${#SSH[@]}" -gt 0 ] && "${SSH[@]}" "systemctl --user stop $UNIT; rm -rf $RDIR" >/dev/null 2>&1
  stop_keeper
  [ -n "$WORKTREE" ] && git -C "$ROOT" worktree remove --force "$WORKTREE" 2>/dev/null
  rm -f "$SCRIPTS"
  cloud_vm_release
}

# Is a full test (scripts/cloud-test.sh) running or waiting for the lock?
full_test_waits() {
  local f b
  for f in "$CLOUD_ACT"/*; do
    b=${f##*/}
    case "$b" in ''|*[!0-9]*) continue ;; esac
    kill -0 "$b" 2>/dev/null && grep -q '^ravel-cloud-test' "$f" 2>/dev/null && return 0
  done
  return 1
}

# Does anyone but this script count as a user of the VM?
others_use_vm() {
  local f b
  for f in "$CLOUD_ACT"/*; do
    b=${f##*/}
    case "$b" in ''|*[!0-9]*) continue ;; esac
    [ "$b" != "$$" ] && kill -0 "$b" 2>/dev/null && return 0
  done
  return 1
}

let_go() {
  stop_keeper
  [ "$LOCKED" = 1 ] || return 0
  flock -u 9
  exec 9>&-
  LOCKED=0
}

# Minutes until Google stops the VM (nothing when that can't be read).
vm_minutes_left() {
  local got started max
  got=$(cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" \
    --format='csv[no-heading](lastStartTimestamp,scheduling.maxRunDuration.seconds)' 2>/dev/null)
  started=${got%%,*} max=${got##*,}
  [ -n "$started" ] && started=$(date -d "$started" +%s 2>/dev/null) || return
  echo $(( (started + ${max:-864000} - $(date +%s)) / 60 ))
}

# Hold the lock, with the VM up for at least $1 more minutes, connected, and nobody else holding its run lock.
# Full tests go first.
get_vm() {
  local need=$1 left waited=0 unread=0 busy=0
  while true; do
    if [ "$LOCKED" = 0 ] || full_test_waits; then
      let_go
      while full_test_waits; do
        [ "$waited" = 0 ] && say "a full test is running or waiting; it goes first"
        waited=1
        sleep 20
      done
      cloud_vm_lock # exits 75 if the lock can't really be had
      LOCKED=1
      full_test_waits && continue
    fi
    cloud_vm_start || { say "the VM could not start"; return 1; }
    if [ -z "$KEEPER" ] || [ "$HOST" != "$CLOUD_HOST" ]; then
      HOST=$CLOUD_HOST
      connect || { say "$HOST can't be reached; trying again"; sleep 20; continue; }
    fi
    # Before anything that could restart the VM: a job that outlived its local script counts as nobody's here.
    # shellcheck disable=SC2029 # expanded here on purpose
    "${SSH[@]}" "mkdir -p ${RUN_LOCK%/*} && flock -n -E 75 $RUN_LOCK true"
    case $? in
      0) ;;
      75)
        [ "$busy" != 0 ] || say "another job is running on the VM (it holds $RUN_LOCK there); waiting for it"
        busy=$((busy + 1))
        [ "$busy" -le $((RUN_LOCK_WAIT * 2)) ] || { say "that job did not end within $RUN_LOCK_WAIT minutes"; return 1; }
        sleep 30
        continue ;;
      *) stop_keeper; say "$HOST can't be reached; trying again"; sleep 20; continue ;;
    esac
    left=$(vm_minutes_left)
    if [ -z "$left" ]; then
      unread=$((unread + 1))
      [ "$unread" -lt 5 ] || { say "can't find out how long the VM stays up"; return 1; }
      sleep 20
    elif [ "$left" -ge "$need" ]; then
      return 0
    elif others_use_vm; then
      say "the VM stops itself in $left min and others are using it; waiting for its next start"
      let_go
      sleep 120
    else
      say "the VM stops itself in $left min; restarting it now for a full run time"
      stop_keeper
      cloud_nolock "$GCLOUD" compute instances stop "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" --quiet >/dev/null 2>&1
    fi
  done
}

stop_keeper() {
  [ -n "$KEEPER" ] || return 0
  kill "$KEEPER" 2>/dev/null
  wait "$KEEPER" 2>/dev/null
  KEEPER=""
}

# One open SSH session keeps the builder's user services alive (they end soon after the last logout).
connect() {
  local opts=(-a -i "$CLOUD_KEY" -o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ConnectTimeout=15 -o ServerAliveInterval=30
    "${CLOUD_SSH_HOSTKEY_OPTS[@]}") ok=0
  SSH=(cloud_nolock ssh "${opts[@]}" "$HOST")
  for _ in $(seq 1 30); do
    "${SSH[@]}" true 2>/dev/null && { ok=1; break; }
    sleep 4
  done
  [ "$ok" = 1 ] || return 1
  stop_keeper
  ( kp=""
    trap '[ -n "$kp" ] && kill "$kp" 2>/dev/null; exit 0' TERM INT HUP
    while true; do
      ssh -N "${opts[@]}" "$HOST" >/dev/null 2>&1 9>&- </dev/null &
      kp=$!
      wait "$kp"
      sleep 1
    done ) 9>&- &
  KEEPER=$!
}

# Build commit $1 on the VM (seconds when it is cached) and keep it there as $2; the path goes in $STORE.
build_one() {
  WORKTREE=$(mktemp -d "${TMPDIR:-/tmp}/ravel-figures-src-XXXXXX") && rmdir "$WORKTREE" || return 1
  git -C "$ROOT" worktree add --detach "$WORKTREE" "$1" >/dev/null 2>&1 || { say "could not check out $1"; return 1; }
  say "building the $2 one, $(git -C "$ROOT" log -1 --format='%h %s' "$1" | cut -c1-70)"
  STORE=$(RAVEL_CLOUD_LOCK_HELD=1 RUNIC_CLOUD_NO_COPY=1 "$ROOT/scripts/cloud-build.sh" "$WORKTREE" ravel | grep '^/nix/store/' | tail -n1)
  git -C "$ROOT" worktree remove --force "$WORKTREE" 2>/dev/null
  WORKTREE=""
  [ -n "$STORE" ] || { say "the build failed"; return 1; }
  # shellcheck disable=SC2029 # expanded here on purpose
  "${SSH[@]}" "mkdir -p ravel-figures/gcroots && nix-store --add-root ravel-figures/gcroots/$2 -r $STORE >/dev/null"
}

build_both() {
  [ "$BUILT_ON" = "$1 $2" ] && return 0
  build_one "$1" new || return 1
  NEW=$STORE
  if [ "$1" != "$2" ]; then build_one "$2" old || return 1; fi
  OLD=$STORE
  BUILT_ON="$1 $2"
  # Speedometer itself is fetched on the VM at its pinned commit and stays there; the VM has no git of its own.
  # shellcheck disable=SC2029
  "${SSH[@]}" "set -e; rm -rf /tmp/ravel-figures-*; mkdir -p $RDIR; tar -C $RDIR -xf -
    [ -x ravel-figures/git/bin/git ] || nix --extra-experimental-features 'nix-command flakes' build '$NIXPKGS#gitMinimal' --out-link ravel-figures/git
    cd $RDIR; PATH=\$HOME/ravel-figures/git/bin:\$PATH python3 -c 'import speedometer; speedometer.fetch_speedometer()'" < "$SCRIPTS" >&2
}

# Run one part on the VM, showing its log. 71: the VM went away. 75: another job has the VM's run lock.
# The part holds that lock from beginning to end, so no other job can start beside it. (If only the flock process
# died, its exit code would fail the part. -o: a helper left running can't keep the lock.)
run_part() {
  local part=$1 runs=$2 out=$3 shown=0 misses=0 text body rc=""
  UNIT=ravel-figures-$part-$$
  : > "$out/$part.log"
  # build_figures.py cleans up after itself. ExecStopPost does it too, in case that was killed: no Ravel is
  # left running, and this user's apps may use swap again.
  # shellcheck disable=SC2029
  "${SSH[@]}" "cd $RDIR && rm -rf $part.rc $part.log && : > $part.log && echo 'cd \$HOME/$RDIR && flock -n -o -E 75 \$HOME/$RUN_LOCK python3 build_figures.py $part --new $NEW --old $OLD --out out --runs $runs > $part.log 2>&1; echo \$? > $part.rc' > $part.sh &&
    systemd-run --user --quiet --collect --unit=$UNIT -p LimitNOFILE=65536 -p TimeoutStopSec=60 \
      -p 'ExecStopPost=-/usr/bin/systemctl --user stop ravel-figures-*.scope' \
      -p 'ExecStopPost=-/usr/bin/systemctl --user set-property --runtime app.slice MemorySwapMax=infinity' \
      --setenv=PATH=\$HOME/ravel-figures/git/bin:/nix/var/nix/profiles/default/bin:/usr/local/bin:/usr/bin:/bin --setenv=LANG=C.UTF-8 \
      --setenv=XDG_RUNTIME_DIR=/run/user/\$(id -u) --setenv=DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/\$(id -u)/bus \
      /bin/bash \$HOME/$RDIR/$part.sh" || return 71
  while [ -z "$rc" ]; do
    sleep 10
    # A service that ended without leaving an exit code (killed, or the VM restarted) has failed too.
    # shellcheck disable=SC2029
    if text=$("${SSH[@]}" "a=\$(systemctl --user is-active $UNIT); tail -n +$((shown + 1)) $RDIR/$part.log; echo '@@RC@@'; cat $RDIR/$part.rc 2>/dev/null || { [ \"\$a\" = active ] || echo gone; }" 2>/dev/null); then
      misses=0
      body=${text%@@RC@@*}
      rc=$(printf '%s' "${text##*@@RC@@}" | tr -d '[:space:]')
      printf '%s' "$body" | tee -a "$out/$part.log" >&2
      shown=$((shown + $(printf '%s' "$body" | grep -c '')))
    else
      misses=$((misses + 1))
      if [ "$misses" -ge 30 ] || { [ $((misses % 3)) = 0 ] && [ "$(cloud_vm_status)" != RUNNING ]; }; then
        UNIT=""
        BUILT_ON="" # the scripts are sent again; the builds are still there
        return 71
      fi
    fi
  done
  UNIT=""
  [ "$rc" = gone ] && { BUILT_ON=""; return 71; }
  [ "$rc" = 75 ] && return 75
  [ "$rc" = 0 ] || return 1
  # shellcheck disable=SC2029
  "${SSH[@]}" "cat $RDIR/out/$part.json" > "$out/$part.json"
}

# Everything runs inside main(), so editing this file during a long run can't change what runs.
main "$@"; exit $?
