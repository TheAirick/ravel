#!/usr/bin/env bash
# RAV-63 tab showcase: Ravel vs Chromium vs Firefox with 100 real sites open, on the cloud builder.
#
#   scripts/bench/tab-showcase/run.sh                       # the whole comparison (about 11 h of VM time)
#   scripts/bench/tab-showcase/run.sh --browsers chromium   # one browser (results join the same date)
#   scripts/bench/tab-showcase/run.sh --quick               # a 6-site, 3-minute check of the harness
#   scripts/bench/tab-showcase/run.sh --report-only         # charts and tables from fetched results
#
# Options:
#   --browsers LIST     comma-separated, run in this order (default ravel,chromium,firefox,ravel-aggressive).
#                       ravel-as-installed keeps Ravel's ad blocker on: give it a --date of its own, since
#                       it is no comparison with browsers that run without one
#   --sites FILE        site list (default sites-100.tsv next to this script; sites-300.tsv for the big run)
#   --rev REV           Ravel commit to build and measure (default a6adec2, the RAV-48 sleeping-tab fixes)
#   --background-min N  minutes every browser is left alone after the tabs are used (default 130:
#                       Chromium's Memory Saver "Maximum" discards a tab after 2 h unused)
#   --idle-min N        the idle-CPU window, the last N of those minutes (default 5)
#   --dwell S           whole seconds each new tab is shown while opening (default 8)
#   --date D            results folder date (default today): docs/investigations/rav-63-tab-showcase/D
#   --limit N           open only the first N sites
#   --quick             --limit 6 --background-min 3 --idle-min 1 --dwell 4, results under a "quick-" date
#   --report-only       skip the runs; rebuild the report from results already fetched
#   --guard-gb N        emergency memory floor: no new tab while less than N GB is available (default 1).
#                       It only protects the machine. The first run used 8 GB, which kept every browser
#                       out of memory pressure, so pressure-based tab sleeping never had to act.
#   --reserve-gb N      hold N GB in an incompressible balloon for the whole run, so the machine acts as
#                       one with N GB less RAM (e.g. 16 on the 32 GB builder: a 16 GB machine). Every
#                       browser's own low-memory handling then gets its chance; results go under DATE-mem<N>.
#   --end-by HH:MM      never start a browser that can't end by then, and stop one still running then (for
#                       hours the shared machine belongs to another job, like the nightly Ladybird test)
#   --host USER@HOST    run on another SSH machine with Nix, cgroup v2 and a systemd user session (e.g. a
#                       smaller one) instead of the shared builder: no VM start, no shared lock.
#   --key FILE          SSH key for --host
#   --ravel-store PATH  with --host: Ravel's .#ravel store path, already on that machine (nix copy it there)
#   --allow-mixed-harness  let a date hold runs of different harness commits or Ravel commits (normally refused)
#
# What happens (nothing runs on this machine's browsers or display):
#   1. Counts itself as a user of the shared cloud builder (runic-builder) so the VM stays up, and
#      takes ~/.cache/ravel/cloud-build.lock for every step that uses the VM: other Ravel builds and
#      tests queue meanwhile. Between browsers the lock is released, so queued work can go in between.
#   2. Builds .#ravel of --rev through scripts/cloud-build.sh (it reuses the lock handed down on fd 9).
#   3. Gets Chromium, Firefox, Xvfb, ffmpeg and a Python with numpy/matplotlib/Pillow from the Nix
#      binary cache at one pinned nixpkgs (NIXPKGS below), user level, in ~/ravel-showcase/tools.
#      Nothing in the builder's system configuration changes.
#   4. Runs scripts/bench/tab-showcase/showcase.py once per browser, one after another (never two at
#      once), as a transient user service. The builder is a Spot VM that Compute Engine stops 4 h
#      after each start: a browser's run only starts when the VM has enough time left for it, and
#      otherwise waits (without the lock) for the VM's next start.
#   5. Copies each run's results back to ~/.cache/ravel/tab-showcase/<date>/<browser>, then
#      report.py writes the tables, charts, hero image and summary into the results folder.
# Ctrl-C stops the current browser's run on the VM too.
set -uo pipefail

# Chromium and Firefox come from this nixpkgs (nixos-unstable of 2026-12-14): Chromium 159.0.8154.58,
# Firefox 162.0. Change it only together with the report's versions.
NIXPKGS=github:NixOS/nixpkgs/0e38b80e89954d74990f056730ca713b6d95cdd6

main() {
HERE=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
BROWSERS=ravel,chromium,firefox,ravel-aggressive
SITES=$HERE/sites-100.tsv
REV=a6adec2
BG=130
IDLE=5
DWELL=8
DATE=$(date +%Y-%m-%d)
LIMIT=0
QUICK=0
REPORT_ONLY=0
GUARD=1
RESERVE=0
HOST_ARG=""
KEY_ARG=""
RAVEL_STORE=""
ALLOW_MIXED=0
END_BY=""
while [ $# -gt 0 ]; do
  case "$1" in
    --browsers) BROWSERS=$2; shift 2 ;;
    --sites) SITES=$(readlink -f "$2"); shift 2 ;;
    --rev) REV=$2; shift 2 ;;
    --background-min) BG=$2; shift 2 ;;
    --idle-min) IDLE=$2; shift 2 ;;
    --dwell) DWELL=$2; shift 2 ;;
    --date) DATE=$2; shift 2 ;;
    --limit) LIMIT=$2; shift 2 ;;
    --quick) QUICK=1; shift ;;
    --report-only) REPORT_ONLY=1; shift ;;
    --guard-gb) GUARD=$2; shift 2 ;;
    --reserve-gb) RESERVE=$2; shift 2 ;;
    --end-by) END_BY=$2; shift 2 ;;
    --host) HOST_ARG=$2; shift 2 ;;
    --key) KEY_ARG=$2; shift 2 ;;
    --ravel-store) RAVEL_STORE=$2; shift 2 ;;
    --allow-mixed-harness) ALLOW_MIXED=1; shift ;;
    -h|--help) sed -n '2,44p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "tab-showcase: unknown argument: $1" >&2; return 2 ;;
  esac
done
if [ "$QUICK" = 1 ]; then
  LIMIT=6; BG=3; IDLE=1; DWELL=4; DATE=quick-$DATE
fi
END_EPOCH=0
if [ -n "$END_BY" ]; then
  END_EPOCH=$(date -d "$END_BY" +%s) || { echo "tab-showcase: bad --end-by '$END_BY'" >&2; return 2; }
  [ "$END_EPOCH" -gt "$(date +%s)" ] || END_EPOCH=$(date -d "tomorrow $END_BY" +%s)
fi
case "$RESERVE" in 0|0.0) ;; *) case "$DATE" in *-mem*) ;; *) DATE=$DATE-mem$RESERVE ;; esac ;; esac
if [ -n "$HOST_ARG" ] && [ -z "$RAVEL_STORE" ] && [ "$REPORT_ONLY" = 0 ]; then
  echo "tab-showcase: --host needs --ravel-store (build .#ravel, then: nix copy --to ssh://$HOST_ARG <path>)" >&2; return 2
fi
case "$DATE" in *[!A-Za-z0-9._-]*|'') echo "tab-showcase: bad --date '$DATE'" >&2; return 2 ;; esac
for b in ${BROWSERS//,/ }; do
  case "$b" in ravel|ravel-aggressive|ravel-as-installed|chromium|firefox) ;; *) echo "tab-showcase: unknown browser $b" >&2; return 2 ;; esac
done
[ -r "$SITES" ] || { echo "tab-showcase: no site list $SITES" >&2; return 2; }
CACHE=${RAVEL_SHOWCASE_CACHE:-$HOME/.cache/ravel/tab-showcase}/$DATE
DOCS=$ROOT/docs/investigations/rav-63-tab-showcase/$DATE
mkdir -p "$CACHE" "$DOCS" || return 70
[ "$REPORT_ONLY" = 1 ] && { report; return $?; }

# One harness for every browser of a date: snapshot it now (later edits to the checkout can't leak into a
# run that is already going) and refuse to add browsers measured with another harness commit.
HARNESS_COMMIT=$(git -C "$ROOT" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
HARNESS_DIRTY=0
[ -n "$(git -C "$ROOT" status --porcelain -- "$HERE" 2>/dev/null)" ] && HARNESS_DIRTY=1
HARNESS_TAR=$(mktemp "${TMPDIR:-/tmp}/ravel-showcase-harness-XXXXXX.tar")
tar -C "$HERE" -cf "$HARNESS_TAR" showcase.py drivers.py probes.py screen.py sites.py "$(basename "$SITES")" || return 70
want="$HARNESS_COMMIT$([ "$HARNESS_DIRTY" = 1 ] && echo -dirty)"
if [ -f "$CACHE/harness.txt" ] && [ "$(cat "$CACHE/harness.txt")" != "$want" ] && [ "$ALLOW_MIXED" = 0 ]; then
  echo "tab-showcase: $DATE was measured with harness $(cat "$CACHE/harness.txt"), this is $want." >&2
  echo "tab-showcase: use a new --date for a comparison on one harness (or --allow-mixed-harness)" >&2
  rm -f "$HARNESS_TAR"; return 2
fi
[ -f "$CACHE/harness.txt" ] || echo "$want" > "$CACHE/harness.txt"

CLOUD_SSH_HOSTKEY_OPTS=()
SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ConnectTimeout=15 -o ServerAliveInterval=30)
if [ -n "$HOST_ARG" ]; then
  # Another machine: no shared VM to start or lock. cloud_nolock just runs its command.
  cloud_nolock() { "$@"; }
  cloud_vm_register() { :; }
  cloud_vm_release() { :; }
  [ -n "$KEY_ARG" ] && SSH_OPTS+=(-i "$KEY_ARG")
else
  # shellcheck source=scripts/lib/cloud-vm.sh
  . "$ROOT/scripts/lib/cloud-vm.sh"
  cloud_vm_config
  cloud_vm_configured || { echo "tab-showcase: no cloud VM configured (see scripts/lib/cloud-vm.sh)" >&2; return 69; }
  [ -f "$CLOUD_KEY" ] && SSH_OPTS+=(-i "$CLOUD_KEY")
fi
KEEPER=""
WORKTREE=""
UNIT=""
SSH=()
HAVE_LOCK=0
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
cloud_vm_register "ravel-tab-showcase $DATE" || { echo "tab-showcase: could not register as a VM user" >&2; return 70; }

SHA=$(git -C "$ROOT" rev-parse --verify "$REV^{commit}") || { echo "tab-showcase: unknown revision $REV" >&2; return 2; }
# One Ravel build for every Ravel run of a date, too.
if [ -f "$CACHE/ravel-commit.txt" ] && [ "$(cat "$CACHE/ravel-commit.txt")" != "$SHA" ] && [ "$ALLOW_MIXED" = 0 ]; then
  echo "tab-showcase: $DATE measured Ravel $(cat "$CACHE/ravel-commit.txt"), this is $SHA: use a new --date" >&2
  return 2
fi
[ -f "$CACHE/ravel-commit.txt" ] || echo "$SHA" > "$CACHE/ravel-commit.txt"
RAVEL=""
# Minutes one browser's run needs on the VM: setup and the copy back (10), opening every tab (dwell plus
# about 2 s each), the background time, then waking the tabs and a margin (10): 167 min for 100 sites.
NSITES=$(grep -vc '^#' "$SITES")
[ "$LIMIT" -gt 0 ] && [ "$LIMIT" -lt "$NSITES" ] && NSITES=$LIMIT
NEED=$(( 10 + (NSITES + 3) * (${DWELL%.*} + 2) / 60 + BG + 10 ))
fail=0
for b in ${BROWSERS//,/ }; do
  if [ -f "$CACHE/$b/results.json" ] && grep -q '"ok": true' "$CACHE/$b/results.json"; then
    echo "tab-showcase: $b already has results for $DATE (delete $CACHE/$b to run it again)" >&2
    continue
  fi
  if [ -n "$HOST_ARG" ]; then
    HOST=$HOST_ARG
    connect || { fail=1; break; }
    RAVEL=$RAVEL_STORE
    "${SSH[@]}" "nix-store -q --hash $RAVEL >/dev/null" \
      || { echo "tab-showcase: $RAVEL is not on $HOST (nix copy --to ssh://$HOST $RAVEL)" >&2; fail=1; break; }
  elif ! get_vm "$NEED"; then fail=1; break; fi
  if [ -z "$RAVEL" ]; then build_ravel || { release_lock; fail=1; break; }; fi
  prepare_tools || { release_lock; fail=1; break; }
  run_browser "$b" || fail=1
  release_lock
done
report || fail=1
return "$fail"
}

# shellcheck disable=SC2329 # run by the EXIT trap
cleanup() {
  [ -n "$UNIT" ] && [ "${#SSH[@]}" -gt 0 ] && "${SSH[@]}" "systemctl --user stop $UNIT" >/dev/null 2>&1
  stop_keeper
  [ -n "$WORKTREE" ] && git -C "$ROOT" worktree remove --force "$WORKTREE" 2>/dev/null
  [ -n "${HARNESS_TAR:-}" ] && rm -f "$HARNESS_TAR"
  cloud_vm_release
}

take_lock() {
  # cloud_vm_lock exits the script (75) if it can't really get the lock.
  cloud_vm_lock
  HAVE_LOCK=1
  echo "tab-showcase: holding $CLOUD_LOCK" >&2
}

release_lock() {
  [ "$HAVE_LOCK" = 1 ] || return 0
  flock -u 9 2>/dev/null
  exec 9>&-
  HAVE_LOCK=0
  echo "tab-showcase: released $CLOUD_LOCK" >&2
}

# Minutes until Compute Engine stops the VM (its maximum run duration), or 9999 if it has none.
vm_minutes_left() {
  local started max
  started=$(cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" \
    --zone="$CLOUD_ZONE" --format='value(lastStartTimestamp)' 2>/dev/null)
  max=$(cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" \
    --zone="$CLOUD_ZONE" --format='value(scheduling.maxRunDuration.seconds)' 2>/dev/null)
  # Unknown start time (gcloud failed): say 0, so a run waits and asks again rather than starting blind.
  [ -n "$started" ] || { echo 0; return; }
  if [ -z "$max" ] || [ "$max" = 0 ]; then echo 9999; return; fi
  local t0
  t0=$(date -d "$started" +%s 2>/dev/null) || { echo 0; return; }
  echo $(( (t0 + max - $(date +%s)) / 60 ))
}

# With --end-by: does a run of $1 minutes, started now, still end in time?
ends_in_time() {
  [ "$END_EPOCH" = 0 ] || [ $(( $(date +%s) + $1 * 60 )) -le "$END_EPOCH" ] && return 0
  echo "tab-showcase: a $1-min run can't end by $END_BY any more; not starting it" >&2
  return 1
}

window_left_ok() {
  local st
  st=$(cloud_vm_status)
  # A stopped VM starts with a full window; any other answer (or none: gcloud failed) needs the check.
  case "$st" in TERMINATED|STOPPED) return 0 ;; esac
  [ "$(vm_minutes_left)" -ge "$1" ]
}

# Wait (without the lock) until the VM is stopped or has at least $1 minutes left; then start it.
wait_for_window() {
  local need=$1 said=0 st
  while true; do
    ends_in_time "$need" || return 75
    st=$(cloud_vm_status)
    if [ "$st" = RUNNING ]; then
      [ "$(vm_minutes_left)" -ge "$need" ] && break
      [ "$said" = 0 ] && echo "tab-showcase: the VM stops itself in $(vm_minutes_left) min, too soon for a $need-min run; waiting for its next start" >&2
      said=1
      sleep 120
    elif [ "$st" = TERMINATED ] || [ "$st" = STOPPED ]; then
      break
    else
      sleep 30
    fi
  done
  cloud_vm_start || { echo "tab-showcase: VM $CLOUD_VM could not start" >&2; return 69; }
  HOST=$CLOUD_HOST
  return 0
}

# Hold the lock with the VM running and at least $1 minutes of its run time left, reachable over SSH.
# The VM may have stopped itself while we queued for the lock: then start it again (under the lock)
# and check the window once more. Gives up after 6 rounds.
get_vm() {
  local need=$1 round
  for round in 1 2 3 4 5 6; do
    wait_for_window "$need" || return 1
    take_lock || return 1
    ends_in_time "$need" || { release_lock; return 1; }
    if cloud_vm_start; then
      HOST=$CLOUD_HOST
      if window_left_ok "$need"; then
        connect && return 0
        echo "tab-showcase: round $round: $HOST not reachable, trying again" >&2
      else
        echo "tab-showcase: round $round: only $(vm_minutes_left) min of VM time left after queueing, waiting for its next start" >&2
      fi
    else
      echo "tab-showcase: round $round: VM $CLOUD_VM could not start" >&2
    fi
    release_lock
    sleep 60
  done
  return 1
}

stop_keeper() {
  [ -n "$KEEPER" ] || return 0
  kill "$KEEPER" 2>/dev/null
  wait "$KEEPER" 2>/dev/null
  KEEPER=""
}

# One open SSH session keeps the builder's systemd user manager (which runs the showcase unit and
# owns Ravel's tab scopes) alive; see scripts/soak/cloud-soak.sh.
connect() {
  SSH=(cloud_nolock ssh "${SSH_OPTS[@]}" "${CLOUD_SSH_HOSTKEY_OPTS[@]}" "$HOST")
  local ok=0
  for _ in $(seq 1 30); do
    if "${SSH[@]}" true 2>/dev/null; then ok=1; break; fi
    sleep 5
  done
  [ "$ok" = 1 ] || { echo "tab-showcase: $HOST not reachable over SSH" >&2; return 69; }
  stop_keeper
  ( kp=""
    trap '[ -n "$kp" ] && kill "$kp" 2>/dev/null; exit 0' TERM INT HUP
    while true; do
      ssh -N "${SSH_OPTS[@]}" "${CLOUD_SSH_HOSTKEY_OPTS[@]}" "$HOST" >/dev/null 2>&1 9>&- </dev/null &
      kp=$!
      wait "$kp"
      sleep 1
    done ) &
  KEEPER=$!
  return 0
}

build_ravel() {
  WORKTREE=$(mktemp -d "${TMPDIR:-/tmp}/ravel-showcase-src-XXXXXX")
  rmdir "$WORKTREE"
  git -C "$ROOT" worktree add --detach "$WORKTREE" "$SHA" >/dev/null 2>&1 || { echo "tab-showcase: worktree failed" >&2; return 70; }
  echo "tab-showcase: building .#ravel of $(git -C "$ROOT" rev-parse --short "$SHA") on the cloud builder" >&2
  RAVEL=$(RAVEL_CLOUD_LOCK_HELD=1 RUNIC_CLOUD_NO_COPY=1 "$ROOT/scripts/cloud-build.sh" "$WORKTREE" ravel | grep '^/nix/store/' | tail -n1)
  git -C "$ROOT" worktree remove --force "$WORKTREE" 2>/dev/null
  WORKTREE=""
  [ -n "$RAVEL" ] || { echo "tab-showcase: the Ravel build failed" >&2; return 1; }
  echo "tab-showcase: built $RAVEL" >&2
  # Keep it in the VM's store for the whole comparison (it may span several VM starts).
  # shellcheck disable=SC2029 # expanded here on purpose
  "${SSH[@]}" "mkdir -p ravel-showcase/gcroots && nix-store --add-root ravel-showcase/gcroots/ravel-$DATE -r $RAVEL >/dev/null" \
    || echo "tab-showcase: could not GC-root $RAVEL on the VM (it may still be there)" >&2
  return 0
}

prepare_tools() {
  echo "tab-showcase: getting browsers and tools on $HOST (binary cache)" >&2
  # shellcheck disable=SC2029
  "${SSH[@]}" "set -e; export NIX_CONFIG='experimental-features = nix-command flakes'; mkdir -p ravel-showcase/tools ravel-showcase/assets; cd ravel-showcase
    [ -x tools/chromium/bin/chromium ] && [ \"\$(cat tools/nixpkgs 2>/dev/null)\" = '$NIXPKGS' ] || {
      nice -n 10 nix build '$NIXPKGS#chromium' --out-link tools/chromium
      nice -n 10 nix build '$NIXPKGS#firefox' --out-link tools/firefox
      nice -n 10 nix build '$NIXPKGS#xvfb' --out-link tools/xvfb
      nice -n 10 nix build '$NIXPKGS#ffmpeg-headless' --out-link tools/ffmpeg
      nice -n 10 nix build --impure --out-link tools/py --expr \
        '(builtins.getFlake \"$NIXPKGS\").legacyPackages.x86_64-linux.python3.withPackages (p: [ p.matplotlib p.numpy p.pillow ])'
      echo '$NIXPKGS' > tools/nixpkgs; }
    if [ ! -s assets/video.webm ]; then
      nice -n 10 \$(ls tools/ffmpeg*/bin/ffmpeg | head -n1) -loglevel error -y -f lavfi -i testsrc2=size=640x360:rate=25 -t 1800 \
        -c:v libvpx -b:v 300k -deadline realtime -cpu-used 8 -an assets/video.tmp.webm
      mv assets/video.tmp.webm assets/video.webm
    fi
    tools/chromium/bin/chromium --version; tools/firefox/bin/firefox --version 2>/dev/null || true" > "$CACHE/tools.txt" 2>&1 \
    || { cat "$CACHE/tools.txt" >&2; echo "tab-showcase: tool setup failed" >&2; return 70; }
  return 0
}

run_browser() {
  local b=$1 rdir rc shown chunk body misses limit=()
  # The machine itself ends the run at --end-by too, should this script lose contact.
  [ "$END_EPOCH" = 0 ] || limit=(-p "RuntimeMaxSec=$((END_EPOCH - $(date +%s)))")
  rdir=ravel-showcase/runs/$DATE/$b
  UNIT=ravel-showcase-$(printf '%s-%s' "$DATE" "$b" | tr -c 'a-zA-Z0-9-' '-')
  echo "tab-showcase: $b: starting ($(grep -vc '^#' "$SITES") sites listed, limit ${LIMIT}, ${BG} min background)" >&2
  # shellcheck disable=SC2029
  "${SSH[@]}" "systemctl --user stop $UNIT 2>/dev/null; rm -rf $rdir && mkdir -p $rdir/scripts" || return 70
  "${SSH[@]}" "tar -C $rdir/scripts -xf -" < "$HARNESS_TAR" || return 70
  # The command goes in a file: systemd-run would expand $VARS in an inline command line itself.
  # shellcheck disable=SC2029
  "${SSH[@]}" "cat > $rdir/cmd.sh" <<EOC || return 70
cd \$HOME/$rdir || exit 70
\$HOME/ravel-showcase/tools/py/bin/python3 -u scripts/showcase.py --browser $b \\
  --tools-dir \$HOME/ravel-showcase/tools --ravel $RAVEL --sites scripts/$(basename "$SITES") \\
  --video \$HOME/ravel-showcase/assets/video.webm --out \$HOME/$rdir/out --run-id $(date +%H%M%S) \\
  --limit $LIMIT --dwell $DWELL --background-min $BG --idle-min $IDLE \\
  --min-available-gb $GUARD --reserve-gb $RESERVE --where $( [ -n "$HOST_ARG" ] && echo other-host || echo cloud ) \\
  --harness-commit $HARNESS_COMMIT $( [ "$HARNESS_DIRTY" = 1 ] && echo --harness-dirty ) --build-commit $SHA > run.log 2>&1
echo \$? > run.rc
EOC
  # shellcheck disable=SC2029
  "${SSH[@]}" "cd $rdir && : > run.log && systemd-run --user --quiet --collect --unit=$UNIT --same-dir \
      -p LimitNOFILE=65536:1048576 ${limit[*]} \
      --setenv=PATH=/nix/var/nix/profiles/default/bin:/usr/local/bin:/usr/bin:/bin --setenv=LANG=C.UTF-8 \
      --setenv=DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/\$(id -u)/bus --setenv=XDG_RUNTIME_DIR=/run/user/\$(id -u) \
      /bin/bash cmd.sh" \
    || { echo "tab-showcase: starting $b failed" >&2; return 70; }
  shown=0; rc=""; misses=0
  while [ -z "$rc" ]; do
    sleep 20
    if [ "$END_EPOCH" != 0 ] && [ "$(date +%s)" -ge "$END_EPOCH" ]; then
      echo "tab-showcase: $b still running at $END_BY; stopping it" >&2
      "${SSH[@]}" "systemctl --user stop $UNIT"
      UNIT=""
      return 75
    fi
    if chunk=$("${SSH[@]}" "tail -n +$((shown + 1)) $rdir/run.log; echo '@@RC@@'; cat $rdir/run.rc 2>/dev/null || true" 2>/dev/null); then
      misses=0
      body=${chunk%@@RC@@*}
      rc=$(printf '%s' "${chunk##*@@RC@@}" | tr -d '[:space:]')
      if [ -z "$rc" ] && [ -n "$body" ] && [ "${body: -1}" != $'\n' ]; then
        case "$body" in *$'\n'*) body=${body%$'\n'*}$'\n' ;; *) body="" ;; esac
      fi
      if [ -n "$body" ]; then
        printf '%s' "$body"
        shown=$((shown + $(printf '%s' "$body" | grep -c '')))
      fi
    else
      misses=$((misses + 1))
      [ "$misses" -ge 30 ] && { echo "tab-showcase: lost contact with $HOST for 10 minutes during $b" >&2; return 71; }
    fi
  done
  UNIT=""
  echo "tab-showcase: $b finished with exit $rc" >&2
  mkdir -p "$CACHE/$b"
  # Everything but the throwaway profiles.
  "${SSH[@]}" "tar -C $rdir/out --exclude='*-profile' --exclude=ravel-sandbox --exclude=home --exclude=x -cf - ." \
    | tar -C "$CACHE/$b" -xf - || { echo "tab-showcase: copying $b's results back failed" >&2; return 70; }
  "${SSH[@]}" "cat $rdir/run.log" > "$CACHE/$b/run.log" 2>/dev/null
  # shellcheck disable=SC2029
  "${SSH[@]}" "rm -rf $rdir/out/*-profile $rdir/out/ravel-sandbox $rdir/out/home" || true
  [ "$rc" = 0 ]
}

report() {
  echo "tab-showcase: writing the report into $DOCS" >&2
  # Light on this machine: two cores at most, lowest priority.
  nice -n 19 taskset -c 14,15 nix shell --impure --expr "(builtins.getFlake \"$NIXPKGS\").legacyPackages.\${builtins.currentSystem}.python3.withPackages (p: [ p.matplotlib p.numpy p.pillow ])" \
    --command python3 "$HERE/report.py" --cache "$CACHE" --out "$DOCS" --sites "$SITES" \
      --background-min "$BG" --idle-min "$IDLE" --dwell "$DWELL" \
      --ravel-rev "$(git -C "$ROOT" rev-parse --short "$REV" 2>/dev/null || echo "$REV")"
}

main "$@"; exit $?
