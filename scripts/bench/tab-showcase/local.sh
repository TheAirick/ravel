#!/usr/bin/env bash
# RAV-63 tab showcase on this PC (real hardware), next to the cloud comparison that run.sh makes.
#
#   scripts/bench/tab-showcase/local.sh --ravel /nix/store/...-ravel-0.1.0 --browsers ravel,helium \
#       --deadline 13:45 --date 2026-12-17
#
# Options:
#   --browsers LIST     comma-separated groups, run one group after another; a group of several browsers
#                       joined with "+" runs at the same time (only when memory clearly allows it)
#                       Browsers: ravel, ravel-aggressive, helium, chromium, firefox. Zen was tried and left
#                       out: its Flatpak sandbox writes caches into the user's own ~/.var/app folder.
#   --ravel PATH        the Ravel build to test (its own sandboxed HOME and XDG dirs, never the user's)
#   --ravel-rev REV     the commit it was built from, for the report
#   --helium PATH       Helium's executable (default: helium on PATH)
#   --date D            results under ~/.cache/ravel/tab-showcase/D-local/ (default today)
#   --deadline HH:MM    every run is stopped cleanly at this time today (its browser and profile go too)
#   --sites, --limit, --dwell, --background-min, --idle-min   as for run.sh (defaults the same)
#   --min-available-gb N, --min-swap-free-gb N   the memory guard (default 10 and 4): no new tab while
#                       the PC has less; after 10 minutes of that, open no more sites
#   --report            afterwards write the report into docs/investigations/rav-63-tab-showcase/D-local
#
# Every browser gets a fresh profile under the results directory and runs in its own Xvfb, driven only
# through its own automation (DevTools pipe, Marionette, Ravel's sockets): nothing opens on the desktop
# and no input goes to it. The profiles are deleted after each run.
set -uo pipefail

NIXPKGS=github:NixOS/nixpkgs/0e38b80e89954d74990f056730ca713b6d95cdd6

main() {
HERE=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
BROWSERS=ravel,helium
RAVEL=""
RAVEL_REV=""
HELIUM=$(command -v helium || true)
DATE=$(date +%Y-%m-%d)
DEADLINE=""
SITES=$HERE/sites-100.tsv
LIMIT=0
DWELL=8
BG=130
IDLE=5
MINAVAIL=10
MINSWAP=4
REPORT=0
while [ $# -gt 0 ]; do
  case "$1" in
    --browsers) BROWSERS=$2; shift 2 ;;
    --ravel) RAVEL=$(readlink -f "$2"); shift 2 ;;
    --ravel-rev) RAVEL_REV=$2; shift 2 ;;
    --helium) HELIUM=$(readlink -f "$2"); shift 2 ;;
    --date) DATE=$2; shift 2 ;;
    --deadline) DEADLINE=$2; shift 2 ;;
    --sites) SITES=$(readlink -f "$2"); shift 2 ;;
    --limit) LIMIT=$2; shift 2 ;;
    --dwell) DWELL=$2; shift 2 ;;
    --background-min) BG=$2; shift 2 ;;
    --idle-min) IDLE=$2; shift 2 ;;
    --min-available-gb) MINAVAIL=$2; shift 2 ;;
    --min-swap-free-gb) MINSWAP=$2; shift 2 ;;
    --report) REPORT=1; shift ;;
    -h|--help) sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "local-showcase: unknown argument: $1" >&2; return 2 ;;
  esac
done
case "$DATE" in *[!A-Za-z0-9._-]*|'') echo "local-showcase: bad --date '$DATE'" >&2; return 2 ;; esac
[ -n "$RAVEL" ] && [ -x "$RAVEL/bin/ravel-shell" ] || { echo "local-showcase: --ravel must be a Ravel build" >&2; return 2; }
CACHE=${RAVEL_SHOWCASE_CACHE:-$HOME/.cache/ravel/tab-showcase}/$DATE-local
TOOLS=$CACHE/tools
mkdir -p "$TOOLS" || return 70
END_TS=""
if [ -n "$DEADLINE" ]; then
  END_TS=$(date -d "$DEADLINE" +%s) || { echo "local-showcase: bad --deadline" >&2; return 2; }
fi
UNITS=()
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

echo "local-showcase: tools from $NIXPKGS" >&2
[ -x "$TOOLS/xvfb/bin/Xvfb" ] || nix build "$NIXPKGS#xvfb" --out-link "$TOOLS/xvfb" || return 70
[ -x "$TOOLS/py/bin/python3" ] || nix build --impure --out-link "$TOOLS/py" --expr \
  "(builtins.getFlake \"$NIXPKGS\").legacyPackages.\${builtins.currentSystem}.python3.withPackages (p: [ p.matplotlib p.numpy p.pillow ])" \
  || return 70
VIDEO=$CACHE/video.webm
if [ ! -s "$VIDEO" ]; then
  local ff
  ff=$(find -L "$TOOLS" -maxdepth 3 -path '*/bin/ffmpeg' 2>/dev/null | head -n1)
  if [ -z "$ff" ]; then
    nix build "$NIXPKGS#ffmpeg-headless" --out-link "$TOOLS/ffmpeg" || return 70
    ff=$(find -L "$TOOLS" -maxdepth 3 -path '*/bin/ffmpeg' | head -n1)
  fi
  "$ff" -loglevel error -y -f lavfi -i testsrc2=size=640x360:rate=25 -t 1800 \
    -c:v libvpx -b:v 300k -deadline realtime -cpu-used 8 -an "$CACHE/video.tmp.webm" && mv "$CACHE/video.tmp.webm" "$VIDEO" \
    || return 70
fi

fail=0
disp=163
for group in ${BROWSERS//,/ }; do
  if [ -n "$END_TS" ] && [ "$(date +%s)" -ge "$END_TS" ]; then
    echo "local-showcase: past the deadline, not starting $group" >&2; break
  fi
  UNITS=()
  for b in ${group//+/ }; do
    start_one "$b" "$disp" || fail=1
    disp=$((disp + 1))
  done
  wait_group || fail=1
done
[ "$REPORT" = 1 ] && { report || fail=1; }
return "$fail"
}

start_one() {
  local b=$1 d=$2 out unit rmax=""
  case "$b" in ravel|ravel-aggressive|helium|chromium|firefox) ;; *) echo "local-showcase: unknown browser $b" >&2; return 2 ;; esac
  out=$CACHE/$b
  if [ -f "$out/results.json" ] && grep -q '"ok": true' "$out/results.json"; then
    echo "local-showcase: $b already has results ($out)" >&2; return 0
  fi
  rm -rf "$out" && mkdir -p "$out" || return 70
  unit=rav63-local-$b
  if [ -n "$END_TS" ]; then rmax=$(( END_TS - $(date +%s) )); [ "$rmax" -gt 60 ] || return 1; fi
  cat > "$out/cmd.sh" <<EOC
cd "$out" || exit 70
"$TOOLS/py/bin/python3" -u "$HERE/showcase.py" --browser $b --where "Erik's PC (real hardware)" \\
  --tools-dir "$TOOLS" --ravel "$RAVEL" --helium-bin "$HELIUM" \\
  --sites "$SITES" --video "$VIDEO" --out "$out" --display $d --run-id $(date +%H%M%S) \\
  --limit $LIMIT --dwell $DWELL --background-min $BG --idle-min $IDLE \\
  --min-available-gb $MINAVAIL --min-swap-free-gb $MINSWAP --guard-max-wait 600 --guard-stop \\
  $( [ -n "$RAVEL_REV" ] && [ "$b" = ravel ] && echo "--build-commit $RAVEL_REV" ) > run.log 2>&1
echo \$? > run.rc
EOC
  systemctl --user stop "$unit" 2>/dev/null
  systemd-run --user --quiet --collect --unit="$unit" --same-dir -p TimeoutStopSec=180 \
    ${rmax:+-p RuntimeMaxSec=$rmax} --setenv=PATH="$PATH" --setenv=LANG=C.UTF-8 \
    --setenv=DBUS_SESSION_BUS_ADDRESS="${DBUS_SESSION_BUS_ADDRESS:-unix:path=/run/user/$(id -u)/bus}" \
    --setenv=XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}" \
    "$(readlink -f "$(command -v bash)")" "$out/cmd.sh" || { echo "local-showcase: could not start $b" >&2; return 70; }
  UNITS+=("$unit:$b")
  echo "local-showcase: $b started as $unit on display :$d (log $out/run.log)" >&2
}

wait_group() {
  local u b rc ok=0 running
  while true; do
    running=0
    for u in "${UNITS[@]}"; do
      systemctl --user is-active --quiet "${u%%:*}" && running=1
    done
    [ "$running" = 0 ] && break
    sleep 30
  done
  for u in "${UNITS[@]}"; do
    b=${u#*:}
    rc=$(cat "$CACHE/$b/run.rc" 2>/dev/null || echo "?")
    echo "local-showcase: $b finished with exit $rc" >&2
    [ "$rc" = 0 ] || ok=1
    # The profiles held the visited sites' cookies and caches: delete them.
    rm -rf "${CACHE:?}/${b:?}/"*-profile "${CACHE:?}/${b:?}/"{ravel-sandbox,home,x}
  done
  UNITS=()
  return "$ok"
}

# shellcheck disable=SC2329 # run by the EXIT trap
cleanup() {
  local u
  for u in "${UNITS[@]}"; do systemctl --user stop "${u%%:*}" 2>/dev/null; done
}

report() {
  local docs=$ROOT/docs/investigations/rav-63-tab-showcase/$DATE-local
  mkdir -p "$docs" || return 70
  "$TOOLS/py/bin/python3" "$HERE/report.py" --cache "$CACHE" --out "$docs" --sites "$SITES" \
    --background-min "$BG" --idle-min "$IDLE" --dwell "$DWELL" \
    --ravel-rev "$RAVEL_REV" --where "Erik's PC (real hardware)"
}

main "$@"; exit $?
