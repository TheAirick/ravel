#!/usr/bin/env bash
# RAV-57 break-it harness: one entry point that runs every chaos case and prints a results table.
#
# By default it runs on the shared cloud builder, the way scripts/cloud-test.sh does: it sends a
# commit (or the working tree) there, builds .#ravel, and runs scripts/chaos/chaos.py headless in
# throwaway HOME/XDG trees, under ~/.cache/ravel/cloud-build.lock (one Ravel job on the VM at a
# time). Before it starts, and again once it holds the lock, it waits while a cloud soak run is in
# progress on the VM (a ~/ravel-soak/runs/* directory without run.rc that was written to in the last
# 2 hours, or a cloud-soak process), so
# chaos cases never spoil the soak's memory numbers. A run is bounded by --budget (default 1500 s
# of cases, ~30 minutes with the build).
#
# Usage:
#   scripts/chaos/run.sh [--rev REV | --worktree] [--host USER@HOST] [--only RE] [--skip RE]
#                        [--budget SECONDS] [--out FILE] [--logs DIR] [--no-soak-wait]
#   scripts/chaos/run.sh --local --ravel /nix/store/...-ravel-0.1.0 [--only RE] [--skip RE] [--out FILE]
#
#     --rev REV       commit to test (default HEAD); --worktree sends uncommitted changes too
#     --host U@H      any SSH machine with Nix instead of the cloud VM (no start/stop, no shared lock
#                     or soak wait: it is yours); --key FILE is its SSH key
#     --ravel-path P  use the .#ravel store path P already on the host instead of building
#                     (scripts/chaos/spot-run.sh copies it to a throwaway Spot VM this way)
#     --local         run here instead, against --ravel (never touches your real ~/.config/ravel or
#                     running Ravel: every case has its own sandbox; no session bus unless --bus)
#     --only/--skip   regular expressions on case names (see: python3 scripts/chaos/chaos.py --list)
#     --out FILE      also write the results table to FILE
#     --logs DIR      copy the run's logs back into DIR (cloud runs)
# Exit status: 0 if every case passed or was skipped, 1 if any failed, crashed or hung, >1 on setup errors.
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
REV=HEAD
WORKTREE=0
HOST=""
LOCAL=0
RAVEL=""
ONLY=""
SKIPRE=""
BUDGET=1500
OUT=""
LOGS=""
SOAK_WAIT=1
BUS=""
HOST_KEY=""
RAVEL_PATH=""
while [ $# -gt 0 ]; do
  case "$1" in
    --rev) REV=$2; shift 2 ;;
    --worktree) WORKTREE=1; shift ;;
    --host) HOST=$2; shift 2 ;;
    --key) HOST_KEY=$2; shift 2 ;;
    --ravel-path) RAVEL_PATH=$2; shift 2 ;;
    --local) LOCAL=1; shift ;;
    --ravel) RAVEL=$2; shift 2 ;;
    --only) ONLY=$2; shift 2 ;;
    --skip) SKIPRE=$2; shift 2 ;;
    --budget) BUDGET=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --logs) LOGS=$2; shift 2 ;;
    --bus) BUS=$2; shift 2 ;;
    --no-soak-wait) SOAK_WAIT=0; shift ;;
    -h|--help) sed -n '2,29p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "chaos: unknown argument: $1" >&2; exit 2 ;;
  esac
done

CHAOS_ARGS=(--budget "$BUDGET")
[ -n "$ONLY" ] && CHAOS_ARGS+=(--only "$ONLY")
[ -n "$SKIPRE" ] && CHAOS_ARGS+=(--skip "$SKIPRE")

if [ "$LOCAL" = 1 ]; then
  [ -n "$RAVEL" ] && [ -x "$RAVEL/bin/ravel-shell" ] || { echo "chaos: --local needs --ravel <package dir with bin/ravel-shell>" >&2; exit 2; }
  command -v python3 >/dev/null || { echo "chaos: python3 not found" >&2; exit 2; }
  outdir=$(mktemp -d /tmp/ravel-chaos-XXXXXX)
  [ -n "$BUS" ] && CHAOS_ARGS+=(--bus "$BUS")
  python3 -I "$ROOT/scripts/chaos/chaos.py" --ravel "$RAVEL" --out "$outdir" "${CHAOS_ARGS[@]}"
  rc=$?
  [ -n "$OUT" ] && cp "$outdir/results.md" "$OUT"
  echo "chaos: logs in $outdir/logs" >&2
  exit $rc
fi

cd "$ROOT" || exit 2
if [ "$WORKTREE" = 1 ]; then
  LABEL="worktree-$(git rev-parse --short HEAD)"
else
  SHA=$(git rev-parse --verify "$REV^{commit}") || { echo "chaos: unknown revision $REV" >&2; exit 2; }
  LABEL=$(git rev-parse --short "$SHA")
fi

# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
cloud_vm_config
KEY=${HOST_KEY:-$CLOUD_KEY}
OWN_HOST=0
[ -n "$HOST" ] && OWN_HOST=1
cleanup() { cloud_vm_release; }
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ConnectTimeout=10 -o ServerAliveInterval=30)
[ -f "$KEY" ] && SSH_OPTS+=(-i "$KEY")
# A throwaway host's key goes next to its SSH key, not into ~/.ssh/known_hosts.
[ -n "$HOST" ] && [ -n "$HOST_KEY" ] && SSH_OPTS+=(-o UserKnownHostsFile="$(dirname "$HOST_KEY")/known_hosts")

if [ -z "$HOST" ]; then
  cloud_vm_configured || { echo "chaos: no cloud VM configured (set RUNIC_CLOUD_* or use --host)" >&2; exit 69; }
  cloud_vm_register "ravel-chaos $ROOT"
  cloud_vm_start || { echo "chaos: VM $CLOUD_VM could not start" >&2; exit 69; }
  HOST=$CLOUD_HOST
  SSH_OPTS+=("${CLOUD_SSH_HOSTKEY_OPTS[@]}")
fi
SSH=(cloud_nolock ssh "${SSH_OPTS[@]}" "$HOST")
ok=0
for _ in $(seq 1 30); do
  if "${SSH[@]}" true 2>/dev/null; then ok=1; break; fi
  sleep 5
done
[ "$ok" = 1 ] || { echo "chaos: $HOST not reachable over SSH" >&2; exit 69; }

# A soak run is active when a run directory has no run.rc yet, or a cloud-soak process exists.
soak_active() {
  # (A run directory nothing has written to for 2 hours is a dead run, not an active one.)
  "${SSH[@]}" 'for d in "$HOME"/ravel-soak/runs/*/; do [ -d "$d" ] && [ ! -e "$d/run.rc" ] && [ -n "$(find "$d" -newermt "-120 min" -print -quit 2>/dev/null)" ] && { echo "$d"; exit 0; }; done; pgrep -af "[c]loud-soak" | head -n1 | grep . && exit 0; exit 1' 2>/dev/null
  local rc=$?
  # Exit 1 means "no soak"; anything else (SSH trouble) counts as "maybe", so we wait.
  [ "$rc" = 1 ] && return 1
  [ "$rc" = 0 ] || echo "(could not check: ssh exit $rc)"
  return 0
}
wait_soak() {
  [ "$SOAK_WAIT" = 1 ] || return 0
  local waited=0 what
  while what=$(soak_active); do
    [ "$waited" = 0 ] && echo "chaos: a soak run is in progress on $HOST ($what); waiting..." >&2
    waited=$((waited + 60))
    [ "$waited" -ge 43200 ] && { echo "chaos: soak still running after 12 h; giving up" >&2; exit 75; }
    sleep 60
  done
}
# Wait for the soak, take the Ravel VM lock, and make sure no soak started meanwhile.
# (Only on the shared cloud builder: a --host machine is the caller's own, e.g. a throwaway VM.)
while [ "$OWN_HOST" = 0 ]; do
  wait_soak
  cloud_vm_lock
  if [ "$SOAK_WAIT" = 1 ] && soak_active >/dev/null; then
    flock -u 9; exec 9>&-
    continue
  fi
  break
done
echo "chaos: testing $LABEL on $HOST" >&2

REMOTE_DIR=ravel-chaos
RUN_DIR=$REMOTE_DIR/runs/$LABEL-$(date +%Y%m%d-%H%M%S)-$$
"${SSH[@]}" "mkdir -p $RUN_DIR/src" || { echo "chaos: remote setup failed" >&2; exit 70; }
if [ "$WORKTREE" = 1 ]; then
  git -C "$ROOT" ls-files -z -co --exclude-standard | tar -C "$ROOT" --null -T - -cf - | "${SSH[@]}" "tar -C $RUN_DIR/src -xf -"
else
  git -C "$ROOT" archive --format=tar "$SHA" | "${SSH[@]}" "tar -C $RUN_DIR/src -xf -"
fi
[ "${PIPESTATUS[0]}" = 0 ] || { echo "chaos: sending the source failed" >&2; exit 70; }

RUNNER=$(mktemp)
cat > "$RUNNER" <<'REMOTE'
set -uo pipefail
main() {
export NIX_CONFIG="experimental-features = nix-command flakes"
BASE=$HOME/ravel-chaos
cd "$RUN_DIR/src" || return 70
# Keep the newest 5 run directories.
find "$BASE/runs" -mindepth 1 -maxdepth 1 -type d -printf '%T@ %p\n' 2>/dev/null | sort -rn \
  | awk -v me="$RUN_DIR" '$2 != me { n++; if (n > 4) print $2 }' | while IFS= read -r old; do rm -rf "$old"; done
echo "[chaos] host: $(hostname), $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //'), $(nproc) CPUs, $(free -g | awk '/Mem:/ {print $2}') GB RAM"
start=$SECONDS
if [ -n "${RAVEL_PATH:-}" ]; then
  # A prebuilt .#ravel already copied to this machine (never rebuild the engine on a throwaway VM).
  [ -x "$RAVEL_PATH/bin/ravel-shell" ] || { echo "[chaos] FAIL: $RAVEL_PATH/bin/ravel-shell not on this machine"; return 1; }
  RAVEL=$RAVEL_PATH
  echo "[chaos] using prebuilt $RAVEL"
else
  if ! nix build -L --out-link "$RUN_DIR/result" .#ravel > "$RUN_DIR/build.log" 2>&1; then
    echo "[chaos] FAIL nix build .#ravel ($((SECONDS - start)) s)"; tail -n 30 "$RUN_DIR/build.log"; return 1
  fi
  RAVEL=$(readlink -f "$RUN_DIR/result")
  echo "[chaos] built $RAVEL in $((SECONDS - start)) s"
fi
if command -v python3 >/dev/null; then
  PY=$(dirname "$(dirname "$(command -v python3)")")
else
  PY=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#python3 2>/dev/null | head -n1)
fi
[ -x "$PY/bin/python3" ] || { echo "[chaos] FAIL: no python3"; return 1; }
BUS=/run/user/$(id -u)/bus
if [ ! -S "$BUS" ] && systemctl --user cat dbus.socket >/dev/null 2>&1; then systemctl --user start dbus.socket >/dev/null 2>&1 || true; fi
BUSARG=()
[ -S "$BUS" ] && BUSARG=(--bus "unix:path=$BUS")
# A desktop's limits: soft 1024, hard as the machine gives (often 512K). Only the soft one: bash's
# `ulimit -n` would lower the hard limit too, which no desktop does, and Ravel (which raises its soft
# limit to the hard one at start, RAV-56) and its engine processes would then run out of descriptors
# where they never do on a desktop (a page starting 200 downloads at once, RAV-57).
ulimit -Sn 1024 2>/dev/null || true
echo "[chaos] open-file soft limit $(ulimit -Sn), hard $(ulimit -Hn); session bus: ${BUSARG[*]:-none}"
# shellcheck disable=SC2086 # CHAOS_ARGS_Q is a pre-quoted word list
eval "set -- $CHAOS_ARGS_Q"
"$PY/bin/python3" -I scripts/chaos/chaos.py --ravel "$RAVEL" --out "$RUN_DIR/out" "${BUSARG[@]}" "$@"
}
main "$@"; exit $?
REMOTE
"${SSH[@]}" "cat > $RUN_DIR/run.sh" < "$RUNNER" || { rm -f "$RUNNER"; echo "chaos: sending the runner failed" >&2; exit 70; }
rm -f "$RUNNER"
CHAOS_ARGS_Q=$(printf '%q ' "${CHAOS_ARGS[@]}")
waited=0
until "${SSH[@]}" "flock -n $REMOTE_DIR/run.lock true"; do
  [ "$waited" = 0 ] && echo "chaos: a previous chaos run is still running on $HOST; waiting..." >&2
  waited=$((waited + 30))
  [ "$waited" -ge 3600 ] && { echo "chaos: the previous run did not end within an hour" >&2; exit 75; }
  sleep 30
done
"${SSH[@]}" "cd $RUN_DIR && : > run.log && { RUN_DIR=\$HOME/$RUN_DIR RAVEL_PATH=$(printf '%q' "$RAVEL_PATH") CHAOS_ARGS_Q=$(printf '%q' "$CHAOS_ARGS_Q") setsid flock \$HOME/$REMOTE_DIR/run.lock bash -c 'bash run.sh > run.log 2>&1; echo \$? > run.rc' < /dev/null > /dev/null 2>&1 & }" \
  || { echo "chaos: starting the run failed" >&2; exit 70; }
shown=0
rc=""
misses=0
while [ -z "$rc" ]; do
  sleep 15
  if chunk=$("${SSH[@]}" "tail -n +$((shown + 1)) $RUN_DIR/run.log; echo '@@RC@@'; cat $RUN_DIR/run.rc 2>/dev/null || true" 2>/dev/null); then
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
    [ "$misses" -ge 20 ] && { echo "chaos: lost contact with $HOST for 5 minutes" >&2; rc=71; }
  fi
done
if [ -n "$OUT" ]; then
  # A --host is usually a throwaway VM: keep its address out of a table that may be committed.
  where=$HOST; [ "$OWN_HOST" = 1 ] && where="the --host machine"
  { echo "Ravel chaos run of $LABEL on $where, $(date -u +%Y-%m-%dT%H:%MZ)"; echo
    "${SSH[@]}" "cat $RUN_DIR/out/results.md" 2>/dev/null; } > "$OUT"
fi
if [ -n "$LOGS" ]; then
  mkdir -p "$LOGS"
  "${SSH[@]}" "tar -C $RUN_DIR/out -cf - logs results.md results.json 2>/dev/null" | tar -C "$LOGS" -xf - \
    && echo "chaos: logs copied to $LOGS" >&2
fi
echo "chaos: remote run directory $RUN_DIR on $HOST" >&2
exit "$rc"
}

# On one line, so bash has read the exit before main runs: editing this file during a run is safe.
main "$@"; exit $?
