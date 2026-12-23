#!/usr/bin/env bash
# RAV-63 "normal day": about an hour of everyday use in Ravel, then the same hour in Helium, on this PC.
# What happens in that hour is written at the top of normal_day.py; the pages are in normal-day.tsv.
#
#   scripts/bench/tab-showcase/normal-day.sh --ravel /nix/store/...-ravel-0.1.0 --ravel-rev 13af707
#   scripts/bench/tab-showcase/normal-day.sh --ravel /nix/store/...-ravel-0.1.0 --test    # a few tabs, light on the PC
#
# Options:
#   --ravel PATH       the Ravel package to test, as its full /nix/store path
#   --ravel-rev REV    the commit it was built from, for the report
#   --helium PATH      Helium's executable (default: helium on PATH)
#   --browsers LIST    default ravel,helium (one after the other; one that already has results is skipped)
#   --date D           results go to ~/.cache/ravel/nday/D (default today)
#   --stop-by HH:MM    everything has ended by then (default 02:30); nothing starts that cannot finish
#   --blockers MODE    shipped (default: both browsers keep their built-in ad blocker on) or off
#   --test             3 quiet tabs, one short round, half-minute windows, low priority on CPUs 8-15, and it
#                      doesn't wait for a quiet PC. Proves the script, measures nothing worth keeping.
#                      On Erik's PC put this in front of a test (one heavy Ravel job at a time):
#                        flock ~/.cache/ravel/local-heavy.lock runic-build-slot normal-day -- taskset -c 8-15 nice -n 19
#   --report           afterwards write tables and a chart into docs/investigations/rav-63-tab-showcase/D-normal-day
#
# It waits until the PC is quiet (no builds or benchmarks, low load, 14 GB available, nobody at the keyboard for
# 5 minutes). It stops at once, and cleans up, if somebody uses the PC or available memory falls below 8 GB.
# Nothing opens on the desktop, nothing is heard, and no input is sent to the desktop.
set -uo pipefail

NIXPKGS=github:NixOS/nixpkgs/0e38b80e89954d74990f056730ca713b6d95cdd6 # the same as run.sh and local.sh

main() {
HERE=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
RAVEL="" RAVEL_REV="" HELIUM=$(command -v helium || true) BROWSERS=ravel,helium DATE=$(date +%Y-%m-%d)
STOP_BY=02:30 BLOCKERS=shipped TEST=0 REPORT=0 UNIT=""
while [ $# -gt 0 ]; do
  case "$1" in
    --ravel) RAVEL=$2; shift 2 ;;
    --ravel-rev) RAVEL_REV=$2; shift 2 ;;
    --helium) HELIUM=$2; shift 2 ;;
    --browsers) BROWSERS=$2; shift 2 ;;
    --date) DATE=$2; shift 2 ;;
    --stop-by) STOP_BY=$2; shift 2 ;;
    --blockers) BLOCKERS=$2; shift 2 ;;
    --test) TEST=1; shift ;;
    --report) REPORT=1; shift ;;
    -h|--help) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "normal-day: unknown argument: $1" >&2; return 2 ;;
  esac
done
case "$DATE" in *[!A-Za-z0-9._-]*|''|.*) echo "normal-day: bad --date '$DATE'" >&2; return 2 ;; esac
case "$RAVEL" in /nix/store/*-ravel-*) ;; *) echo "normal-day: --ravel must be a full /nix/store path" >&2; return 2 ;; esac
[ -x "$RAVEL/bin/ravel-shell" ] || { echo "normal-day: no ravel-shell in $RAVEL" >&2; return 2; }
HELIUM=$(readlink -f "$HELIUM") && [ -x "$HELIUM" ] || { echo "normal-day: helium not found" >&2; return 2; }
[ "$TEST" = 1 ] && DATE=test-$DATE
OUT=${RAVEL_NDAY_CACHE:-$HOME/.cache/ravel/nday}/$DATE
TOOLS=$HOME/.cache/ravel/tab-showcase/normal-day-tools
mkdir -p "$OUT" "$TOOLS" || return 70
exec 8> "$OUT/../lock" && flock -n 8 || { echo "normal-day: already running" >&2; return 75; }

local a STOP_AT total=0 b m rc fail=0 extra=() props=()
for a in xvfb xdg-dbus-proxy swayidle pulseaudio; do
  [ -e "$TOOLS/$a/bin" ] || nix build "$NIXPKGS#$a" --out-link "$TOOLS/$a" || return 70
done
[ -e "$TOOLS/alsa-plugins/lib" ] || nix build "$NIXPKGS#alsa-plugins" --out-link "$TOOLS/alsa-plugins" || return 70
[ -x "$TOOLS/py/bin/python3" ] || nix build --impure --out-link "$TOOLS/py" --expr \
  "(builtins.getFlake \"$NIXPKGS\").legacyPackages.\${builtins.currentSystem}.python3.withPackages (p: [ p.matplotlib p.numpy p.pillow ])" \
  || return 70

STOP_AT=$(date -d "$STOP_BY" +%s) || { echo "normal-day: bad --stop-by" >&2; return 2; }
[ "$STOP_AT" -gt "$(date +%s)" ] || STOP_AT=$(date -d "tomorrow $STOP_BY" +%s)
STOP_AT=$((STOP_AT - 120)) # two minutes to clean up
COMMON=(--ravel "$RAVEL" --helium-bin "$HELIUM" --tools-dir "$TOOLS" --blockers "$BLOCKERS")
if [ "$TEST" = 1 ]; then
  extra=(--test --ignore-owner --quiet-tabs 3 --open-every 7 --rounds 1 --round-s 100 --video-min 0.5 --settle-min 0.4
         --background-min 0.5 --saver-min 0.5 --interval 10 --min-available-gb "${RAVEL_NDAY_TEST_FLOOR_GB:-8}")
  props=(-p CPUAffinity=8-15 -p Nice=19)
fi
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

for b in ${BROWSERS//,/ }; do
  case "$b" in ravel|helium) ;; *) echo "normal-day: unknown browser $b" >&2; return 2 ;; esac
  has_results "$b" && continue
  m=$("$TOOLS/py/bin/python3" "$HERE/normal_day.py" --minutes --browser "$b" "${extra[@]}") || return 70
  total=$(awk -v a="$total" -v b="$m" 'BEGIN { print a + b + 2 }')
done
echo "normal-day: about ${total%.*} min for $BROWSERS; everything ends by $(date -d "@$((STOP_AT + 120))" '+%a %H:%M')" >&2

local first=1
for b in ${BROWSERS//,/ }; do
  if has_results "$b"; then echo "normal-day: $b already has results in $OUT/$b" >&2; continue; fi
  m=$("$TOOLS/py/bin/python3" "$HERE/normal_day.py" --minutes --browser "$b" "${extra[@]}")
  if [ "$TEST" = 0 ]; then
    # The first start needs both browsers' time; the second only its own, and a shorter look at the keyboard.
    [ "$first" = 1 ] && need=$total || need=$m
    unit_run gate --gate --start-by "$(awk -v s="$STOP_AT" -v n="$need" 'BEGIN { printf "%d", s - n * 60 }')" \
      $([ "$first" = 1 ] || echo "--owner-idle-min 1 --start-max-load 4") || { rc=$?; echo "normal-day: $b not started" >&2; return "$rc"; }
  fi
  first=0
  rm -rf "${OUT:?}/$b"; mkdir -p "$OUT/$b"
  echo "normal-day: $b started, about $m min (log $OUT/$b/run.log)" >&2
  unit_run "$b" --browser "$b" --out "$OUT/$b" --stop-at "$STOP_AT" --build-commit "$RAVEL_REV" "${extra[@]}"; rc=$?
  stop_leftovers "$b"
  echo "normal-day: $b finished with exit $rc" >&2
  [ "$rc" = 0 ] || { fail=1; grep -E 'stopping|ended early' "$OUT/$b/run.log" >&2; break; }
done
if [ "$REPORT" = 1 ]; then
  "$TOOLS/py/bin/python3" "$HERE/normal_day_report.py" --cache "$OUT" \
    --out "$ROOT/docs/investigations/rav-63-tab-showcase/$DATE-normal-day" || fail=1
fi
return "$fail"
}

has_results() { [ -f "$OUT/$1/results.json" ] && grep -q '"ok": true' "$OUT/$1/results.json"; }

# Run normal_day.py as a user service, so it and its browsers belong to no terminal; wait for its end.
unit_run() {
  local name=$1; shift
  local log=$OUT/$name.gate.log
  [ -d "$OUT/$name" ] && log=$OUT/$name/run.log
  UNIT=rav63-nday-$name
  systemd-run --user --quiet --collect --wait --unit="$UNIT" --same-dir -p TimeoutStopSec=90 -p KillMode=mixed "${props[@]}" \
    -p StandardOutput="append:$log" -p StandardError="append:$log" \
    --setenv=PATH="$PATH" --setenv=LANG=C.UTF-8 --setenv=PYTHONDONTWRITEBYTECODE=1 \
    --setenv=XDG_RUNTIME_DIR="/run/user/$(id -u)" --setenv=DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$(id -u)/bus" \
    --setenv=WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-}" \
    "$TOOLS/py/bin/python3" -u "$HERE/normal_day.py" "${COMMON[@]}" "$@" 8>&-
  local rc=$?
  UNIT=""
  return "$rc"
}

# Only the scopes this run wrote down as its own.
stop_leftovers() {
  local s
  while read -r s; do
    s=$(basename "$s")
    case "$s" in showcase-*.scope|ravel-tab-*.scope|app-*.scope) ;; *) continue ;; esac
    systemctl --user is-active --quiet "$s" && systemctl --user stop "$s"
  done < <(cat "$OUT/$1/cgroups.txt" 2>/dev/null)
  rm -rf "${OUT:?}/${1:?}/"{private,ravel-sandbox,helium-profile,x}
}

# shellcheck disable=SC2329 # run by the EXIT trap
cleanup() {
  local b
  [ -n "$UNIT" ] || return 0
  b=${UNIT#rav63-nday-}
  systemctl --user stop "$UNIT" 2>/dev/null
  [ "$b" = gate ] || stop_leftovers "$b"
}

main "$@"; exit $?
