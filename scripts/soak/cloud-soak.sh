#!/usr/bin/env bash
# RAV-48 cloud soak: a live, long run of a real Ravel build on the shared cloud builder.
#
#   scripts/soak/cloud-soak.sh --run A            # 1 hour, every sleep state (the "near 0 MB" proof)
#   scripts/soak/cloud-soak.sh --run B            # overnight stability soak with tab churn (7 h)
#   scripts/soak/cloud-soak.sh --attach LABEL     # follow a run that is already going, then fetch it
#   scripts/soak/cloud-soak.sh --fetch LABEL      # copy a finished run's results back and chart them
#
# Options:
#   --rev REV        commit whose .#ravel is soaked (default: main)
#   --ravel PATH     soak this .#ravel store path (already on the VM) instead of building
#   --minutes N      soak length after every tab was opened (A: 60, B: 420)
#   --label NAME     run name (default: run-<A|B>-<commit>-<time>)
#   --out DIR        where results go locally (default: docs/investigations/rav-48-cloud-soak/<label>)
#   --soak-args "…"  extra arguments for scripts/soak/soak.py
#   --nofile N       soft open-files limit for the browser (default 65536; 1024 is the usual desktop
#                    default, which Ravel exhausts with about 25 tabs: see the RAV-48 soak report)
#
# What happens:
#   1. this script counts itself as a VM user (a PID file in runic-cloud-build's active directory)
#      before anything else, so the VM stays up from the build to the end of the soak, and keeps one
#      SSH session open so the builder's systemd user manager (which owns the tab scopes) keeps running;
#   2. .#ravel of REV is built through scripts/cloud-build.sh (the only step that takes
#      ~/.cache/ravel/cloud-build.lock) and stays in the VM's store, GC-rooted there;
#   3. weston, a Python with matplotlib and a long test video come from the Nix binary cache
#      (user level, in ~/ravel-soak/tools on the VM);
#   4. scripts/soak/soak.py runs on the VM as a transient user service at nice 10, detached, so a
#      dropped connection does not stop it; this side follows its log;
#   5. the results (CSV, JSONL, logs) and charts are copied back to --out.
# Never runs anything on this machine's browser. Configuration of the VM: scripts/lib/cloud-vm.sh.
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
RUN=""
REV=main
RAVEL=""
MINUTES=""
LABEL=""
OUT=""
SOAK_ARGS=""
NOFILE=65536
MODE=run
while [ $# -gt 0 ]; do
  case "$1" in
    --run) RUN=$2; shift 2 ;;
    --rev) REV=$2; shift 2 ;;
    --ravel) RAVEL=$2; shift 2 ;;
    --minutes) MINUTES=$2; shift 2 ;;
    --label) LABEL=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --soak-args) SOAK_ARGS=$2; shift 2 ;;
    --nofile) NOFILE=$2; shift 2 ;;
    --attach) MODE=attach; LABEL=$2; shift 2 ;;
    --fetch) MODE=fetch; LABEL=$2; shift 2 ;;
    -h|--help) sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "cloud-soak: unknown argument: $1" >&2; return 2 ;;
  esac
done
cd "$ROOT" || return 2
# Labels go into remote shell commands, unit names and paths: plain characters only.
case "$LABEL" in *[!A-Za-z0-9._-]*) echo "cloud-soak: bad label '$LABEL' (use A-Z a-z 0-9 . _ -)" >&2; return 2 ;; esac

case "$MODE:$RUN" in
  run:A) MINUTES=${MINUTES:-60} ;;
  run:B) MINUTES=${MINUTES:-420}
         SOAK_ARGS="--churn --churn-every 3 --wake-every 4 $SOAK_ARGS" ;;
  run:*) echo "cloud-soak: --run A or --run B (or --attach/--fetch LABEL)" >&2; return 2 ;;
esac

# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
cloud_vm_config
cloud_vm_configured || { echo "cloud-soak: no cloud VM configured (see scripts/lib/cloud-vm.sh)" >&2; return 69; }
SSH_OPTS=(-a -o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ConnectTimeout=15 -o ServerAliveInterval=30)
[ -f "$CLOUD_KEY" ] && SSH_OPTS+=(-i "$CLOUD_KEY")
KEEPER=""
WORKTREE=""
# One open SSH session keeps the builder's systemd user manager (and so the soak unit and the tab
# scopes) running: the builder user does not linger, and logind stops the manager 10 s after the
# last session ends. `ssh -N` holds a login session with no remote process (nothing is left on the
# VM when it goes), reconnects 1 s after a drop, and is killed with the loop.
stop_keeper() {
  [ -n "$KEEPER" ] || return 0
  kill "$KEEPER" 2>/dev/null
  wait "$KEEPER" 2>/dev/null
  KEEPER=""
}
start_keeper() {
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
}
cleanup() {
  stop_keeper
  [ -n "$WORKTREE" ] && git -C "$ROOT" worktree remove --force "$WORKTREE" 2>/dev/null
  cloud_vm_release
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

# The VM stays up while this script runs: count as a VM user before the build, so the build's own
# "last one out stops the VM" (scripts/cloud-build.sh) can't stop it between the build and the soak.
cloud_vm_register "ravel-cloud-soak ${LABEL:-$RUN}" || { echo "cloud-soak: could not register as a VM user" >&2; return 70; }

# ---- 2. build (the only step under the Ravel build lock; cloud-build.sh takes it) ----------------
if [ "$MODE" = run ] && [ -z "$RAVEL" ]; then
  SHA=$(git rev-parse --verify "$REV^{commit}") || { echo "cloud-soak: unknown revision $REV" >&2; return 2; }
  WORKTREE=$(mktemp -d "${TMPDIR:-/tmp}/ravel-soak-src-XXXXXX")
  rmdir "$WORKTREE"
  git -C "$ROOT" worktree add --detach "$WORKTREE" "$SHA" >/dev/null 2>&1 || { echo "cloud-soak: worktree failed" >&2; return 70; }
  echo "cloud-soak: building .#ravel of $(git rev-parse --short "$SHA") on the cloud builder" >&2
  RAVEL=$(RUNIC_CLOUD_NO_COPY=1 "$ROOT/scripts/cloud-build.sh" "$WORKTREE" ravel | grep '^/nix/store/' | tail -n1)
  git -C "$ROOT" worktree remove --force "$WORKTREE" 2>/dev/null
  WORKTREE=""
  [ -n "$RAVEL" ] || { echo "cloud-soak: the build failed" >&2; return 1; }
  echo "cloud-soak: built $RAVEL" >&2
fi
if [ "$MODE" = run ]; then
  SHORT=$(git rev-parse --short "${SHA:-$REV}" 2>/dev/null || echo custom)
  LABEL=${LABEL:-run-$RUN-$SHORT-$(date +%Y%m%d-%H%M)}
fi
OUT=${OUT:-$ROOT/docs/investigations/rav-48-cloud-soak/$LABEL}

# ---- the VM -----------------------------------------------------------------------------------------
cloud_vm_start || { echo "cloud-soak: VM $CLOUD_VM could not start" >&2; return 69; }
HOST=$CLOUD_HOST
SSH=(cloud_nolock ssh "${SSH_OPTS[@]}" "${CLOUD_SSH_HOSTKEY_OPTS[@]}" "$HOST")

# The builder is a Spot VM with a maximum run duration (4 h at the time of RAV-48): Compute Engine
# stops it that long after it started, whoever is using it. A soak that would outlast that is cut
# short to end (with its report) 25 min before the stop; nothing here changes the VM's settings.
vm_stop_epoch() {
  local started max
  started=$(cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" \
    --zone="$CLOUD_ZONE" --format='value(lastStartTimestamp)' 2>/dev/null)
  max=$(cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" \
    --zone="$CLOUD_ZONE" --format='value(scheduling.maxRunDuration.seconds)' 2>/dev/null)
  [ -n "$started" ] && [ -n "$max" ] && [ "$max" -gt 0 ] 2>/dev/null || return 1
  echo $(( $(date -d "$started" +%s) + max ))
}
if [ "$MODE" = run ] && STOP_AT=$(vm_stop_epoch); then
  left=$(( (STOP_AT - $(date +%s)) / 60 ))
  fit=$(( left - 25 ))
  echo "cloud-soak: the VM stops itself at $(date -d "@$STOP_AT" '+%H:%M') (maximum run duration), in $left min" >&2
  if [ "$fit" -lt 20 ]; then
    echo "cloud-soak: too little time left before that stop for a soak; start again after it restarts" >&2
    return 69
  fi
  if [ "$MINUTES" -gt "$fit" ]; then
    echo "cloud-soak: soak cut from $MINUTES to $fit min to end before the stop" >&2
    MINUTES=$fit
  fi
  # And an absolute end, which also covers a load phase stretched by the memory guard.
  SOAK_ARGS="--deadline-epoch $((STOP_AT - 25 * 60)) $SOAK_ARGS"
fi
# Run A ends with a quiet stretch (no actions) for the steady-state numbers: 10 min, or a third of
# a short run so a short run still wakes and reads.
if [ "$MODE" = run ] && [ "$RUN" = A ]; then
  QT=$(( MINUTES / 3 < 10 ? MINUTES / 3 : 10 ))
  SOAK_ARGS="--quiet-tail $QT $SOAK_ARGS"
fi
ok=0
for _ in $(seq 1 30); do
  if "${SSH[@]}" true 2>/dev/null; then ok=1; break; fi
  sleep 5
done
[ "$ok" = 1 ] || { echo "cloud-soak: $HOST not reachable over SSH" >&2; return 69; }
start_keeper
BASE=ravel-soak
RDIR=$BASE/runs/$LABEL

if [ "$MODE" = run ]; then
  # ---- 3. tools from the binary cache (same nixpkgs as the Ravel flake) and the test video ------
  NIXPKGS=$(python3 -c 'import json,sys; l=json.load(open(sys.argv[1])); n=l["nodes"]; k=n["root"]["inputs"]["nixpkgs"]; x=n[k]["locked"]; print("github:" + x["owner"] + "/" + x["repo"] + "/" + x["rev"])' "$ROOT/flake.lock") \
    || { echo "cloud-soak: could not read nixpkgs from flake.lock" >&2; return 70; }
  mkdir -p "$(dirname "$OUT")" || return 70
  "${SSH[@]}" "mkdir -p $RDIR/scripts $RDIR/out $BASE/tools $BASE/assets" || return 70
  tar -C "$ROOT/scripts/soak" -cf - soak.py probe_server.py profile.py report.py vm-activity-logger.sh memstat-logger.sh \
    | "${SSH[@]}" "tar -C $RDIR/scripts -xf -" || return 70
  "${SSH[@]}" "cat > $BASE/assets/fixture.webm" < "$ROOT/shell/tests/fixtures/resume-fixture.webm" || return 70
  echo "cloud-soak: preparing tools on $HOST" >&2
  # shellcheck disable=SC2029 # expanded here on purpose
  "${SSH[@]}" "set -e; export NIX_CONFIG='experimental-features = nix-command flakes'; cd $BASE
    [ -x tools/weston/bin/weston ] || nice -n 10 nix build '$NIXPKGS#weston' --out-link tools/weston
    [ -x tools/py/bin/python3 ] || nice -n 10 nix build --impure --out-link tools/py --expr \
      '(builtins.getFlake \"$NIXPKGS\").legacyPackages.x86_64-linux.python3.withPackages (p: [ p.matplotlib ])'
    if [ ! -s assets/video.webm ]; then
      if nice -n 10 nix build '$NIXPKGS#ffmpeg-headless' --out-link tools/ffmpeg \
         && nice -n 10 \$(ls tools/ffmpeg*/bin/ffmpeg | head -n1) -loglevel error -y -f lavfi -i testsrc2=size=320x180:rate=10 -t 3600 \
              -c:v libvpx -b:v 40k -deadline realtime -cpu-used 8 -an assets/video.tmp.webm; then
        mv assets/video.tmp.webm assets/video.webm
      fi
    fi
    [ -s assets/video.webm ] && echo video=3600 || echo video=fixture" > "$OUT.prep.log" 2>&1 || {
      cat "$OUT.prep.log" >&2; echo "cloud-soak: tool setup failed" >&2; return 70; }
  if grep -q 'video=3600' "$OUT.prep.log"; then VIDEO=assets/video.webm; VSECS=3600; else VIDEO=assets/fixture.webm; VSECS=100; fi
  rm -f "$OUT.prep.log"
  "${SSH[@]}" "test -x $RAVEL/bin/ravel-shell" || { echo "cloud-soak: $RAVEL is not on the VM" >&2; return 70; }

  # ---- 4. start the soak, detached, as a transient user service at nice 10 ------------------------
  UNIT=ravel-soak-$(printf '%s' "$LABEL" | tr -c 'a-zA-Z0-9-' '-')
  # shellcheck disable=SC2029
  "${SSH[@]}" "cd $RDIR && : > run.log && rm -f run.rc && systemd-run --user --quiet --collect --unit=$UNIT \
      --same-dir -p Nice=10 -p CPUWeight=50 -p IOWeight=50 -p LimitNOFILE=$NOFILE:1048576 \
      --setenv=PATH=/nix/var/nix/profiles/default/bin:/usr/local/bin:/usr/bin:/bin --setenv=LANG=C.UTF-8 \
      bash -c 'python3 -u scripts/soak.py --ravel $RAVEL --weston \$HOME/$BASE/tools/weston/bin/weston \
        --video \$HOME/$BASE/$VIDEO --video-seconds $VSECS --out \$HOME/$RDIR/out --label $LABEL \
        --minutes $MINUTES $SOAK_ARGS > run.log 2>&1; echo \$? > run.rc'" \
    || { echo "cloud-soak: starting the soak failed" >&2; return 70; }
  # Read-only side logs at nice 19: other workers' cloud-tests next to the soak, and the memory
  # counters of frozen tab scopes. They stop with the soak (or after its time plus an hour).
  # shellcheck disable=SC2029
  "${SSH[@]}" "cd $RDIR && for l in activity memstat; do systemctl --user stop $UNIT-\$l 2>/dev/null; \
      systemd-run --user --quiet --collect --unit=$UNIT-\$l -p Nice=19 -p RuntimeMaxSec=$(( (MINUTES + 60) * 60 )) \
        bash \$HOME/$RDIR/scripts/\$( [ \$l = activity ] && echo vm-activity-logger.sh || echo memstat-logger.sh ) \
        \$HOME/$RDIR/\$( [ \$l = activity ] && echo activity.csv || echo memstat.log ) $UNIT.service; done" \
    || echo "cloud-soak: the side logs did not start (the soak runs anyway)" >&2
  echo "cloud-soak: $LABEL started on $HOST (unit $UNIT, $MINUTES min soak); follow: --attach $LABEL" >&2
fi

# ---- follow the log until the run ends -------------------------------------------------------------
boot_id() { "${SSH[@]}" 'cat /proc/sys/kernel/random/boot_id' 2>/dev/null; }
# The VM went away (Spot stop, maximum run duration): start it again (its disk keeps the run's data,
# up to the last sample before the stop) so the partial results can be fetched.
vm_came_back() {
  local st
  st=$(cloud_vm_status)
  case "$st" in RUNNING) ;; *)
    echo "cloud-soak: the VM is $st; starting it again to fetch the results" >&2
    cloud_vm_start || return 1 ;;
  esac
  HOST=$CLOUD_HOST
  SSH=(cloud_nolock ssh "${SSH_OPTS[@]}" "${CLOUD_SSH_HOSTKEY_OPTS[@]}" "$HOST")
  for _ in $(seq 1 30); do "${SSH[@]}" true 2>/dev/null && { start_keeper; return 0; }; sleep 5; done
  return 1
}
if [ "$MODE" != fetch ]; then
  shown=0; rc=""; misses=0
  BOOT=$(boot_id)
  while [ -z "$rc" ]; do
    sleep 30
    if chunk=$("${SSH[@]}" "tail -n +$((shown + 1)) $RDIR/run.log; echo '@@RC@@'; cat $RDIR/run.rc 2>/dev/null || true" 2>/dev/null); then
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
      st=$(cloud_vm_status)
      if [ "$st" != RUNNING ] || [ "$misses" -ge 4 ]; then
        if vm_came_back && [ "$(boot_id)" != "$BOOT" ]; then
          echo "cloud-soak: the VM was stopped by Compute Engine during $LABEL; the run ended at its last sample" >&2
          rc=72
          break
        fi
      fi
      [ "$misses" -ge 40 ] && { echo "cloud-soak: lost contact with $HOST for 20 minutes" >&2; return 71; }
    fi
  done
  echo "cloud-soak: $LABEL finished with exit $rc" >&2
  # shellcheck disable=SC2029
  "${SSH[@]}" "systemctl --user stop ravel-soak-$(printf '%s' "$LABEL" | tr -c 'a-zA-Z0-9-' '-')-activity \
    ravel-soak-$(printf '%s' "$LABEL" | tr -c 'a-zA-Z0-9-' '-')-memstat 2>/dev/null; true"
fi

# ---- 5. results and charts back here ----------------------------------------------------------------
mkdir -p "$OUT"
# The current report.py, and the side logs (scripts/soak/*-logger.sh) if they ran next to the soak.
"${SSH[@]}" "mkdir -p $RDIR/scripts && cat > $RDIR/scripts/report.py" < "$ROOT/scripts/soak/report.py" \
  || { echo "cloud-soak: copying report.py to the VM failed" >&2; return 70; }
# shellcheck disable=SC2029
"${SSH[@]}" "cd $RDIR && for f in activity.csv memstat.log; do [ -f \$f ] && cp -f \$f out/; done; \
  grep -h 'memory pressure (' out/shell-*.log > out/psi-discards.txt 2>/dev/null; \
  \$HOME/$BASE/tools/py/bin/python3 scripts/report.py out > out/report.log 2>&1; \
  tar -C out --exclude=sandbox -cf - ." | tar -C "$OUT" -xf - || { echo "cloud-soak: copying results back failed" >&2; return 70; }
"${SSH[@]}" "cat $RDIR/run.log" > "$OUT/run.log" 2>/dev/null
# The browser's throwaway profile (~300 MB) is not needed once a finished run's results are here
# (run.rc exists only after soak.py ended); the run's data stays on the VM.
# shellcheck disable=SC2029
"${SSH[@]}" "if [ -e \$HOME/$RDIR/run.rc ]; then rm -rf -- \$HOME/$RDIR/out/sandbox; fi" || echo "cloud-soak: could not remove the run's browser profile on the VM" >&2
echo "cloud-soak: results in $OUT" >&2
return "${rc:-0}"
}

main "$@"; exit $?
