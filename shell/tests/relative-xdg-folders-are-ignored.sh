#!/usr/bin/env bash
# RAV-224: XDG_CONFIG_HOME, XDG_DATA_HOME, XDG_STATE_HOME and XDG_CACHE_HOME must be full paths, and the
# XDG rules say to ignore one that isn't. Ravel must start, use the usual folders in the home folder,
# and make nothing relative to the folder it was started in.
#
# Usage: relative-xdg-folders-are-ignored.sh /path/to/ravel-shell
#   exit 0 = pass, 1 = fail
#
# Safety: HOME, the runtime folder and the start folder are in a fresh mktemp folder, D-Bus/Wayland/X
# are unset and Qt runs offscreen, so nothing touches the user's real browser or profile.
set -u
SHELL_BIN=$(realpath "${1:?usage: $0 /path/to/ravel-shell}")
T=$(mktemp -d /tmp/ravel-relative-xdg-XXXXXX)
PID=
cleanup() {
  [ -n "$PID" ] && { kill -TERM "$PID" 2>/dev/null; wait "$PID" 2>/dev/null; }
  rm -rf "$T"
}
trap cleanup EXIT
fail() { echo "FAIL: $*"; echo "--- Ravel:"; tail -8 "$T/log"; exit 1; }
mkdir -p "$T/home" "$T/run" "$T/start"
chmod 700 "$T/run"
# A file somebody already has in such a folder: never moved or changed.
mkdir -p "$T/start/my/config/ravel"
echo 'not = "read"' > "$T/start/my/config/ravel/config.toml"

(cd "$T/start" && exec env -u RAVEL_NO_SESSION -u DBUS_SESSION_BUS_ADDRESS -u WAYLAND_DISPLAY -u DISPLAY \
  HOME="$T/home" XDG_CONFIG_HOME=my/config XDG_DATA_HOME=my/data XDG_STATE_HOME=./state XDG_CACHE_HOME=cache \
  XDG_RUNTIME_DIR="$T/run" QT_QPA_PLATFORM=offscreen RAVEL_DISABLE_MPRIS=1 "$SHELL_BIN" >"$T/log" 2>&1) &
PID=$!
for _ in $(seq 1 480); do
  [ -S "$T/run/ravel/shell-handoff.sock" ] && break
  kill -0 "$PID" 2>/dev/null || { PID=; fail "Ravel quit instead of starting"; }
  sleep 0.25
done
[ -S "$T/run/ravel/shell-handoff.sock" ] || fail "Ravel did not start"
# It saves the open tabs when it quits.
kill -TERM "$PID"; wait "$PID" 2>/dev/null; PID=

for folder in .config .local/share/ravel/profile .local/state/ravel .cache; do
  [ -d "$T/home/$folder" ] || fail "the usual folder ~/$folder was not used"
done
[ -s "$T/home/.local/state/ravel/session.json" ] || fail "the open tabs were not saved in the usual folder"
made=$(cd "$T/start" && find . -type f -o -type d | sort | tr '\n' ' ')
[ "$made" = ". ./my ./my/config ./my/config/ravel ./my/config/ravel/config.toml " ] || fail "made something where Ravel was started: $made"
[ "$(cat "$T/start/my/config/ravel/config.toml")" = 'not = "read"' ] || fail "changed a file in the relative folder"
says() { # variable value folder-used-instead
  [ "$(grep -c "XDG_$1_HOME" "$T/log")" = 1 ] || fail "did not mention XDG_$1_HOME exactly once"
  grep -qxF "ravel-shell: ignored XDG_$1_HOME=\"$2\" because it isn't a full path (one that starts with /). Using $T/home/$3 instead." "$T/log" \
    || fail "did not say that XDG_$1_HOME is ignored and $3 used"
}
says CONFIG my/config .config
says DATA my/data .local/share
says STATE ./state .local/state
says CACHE cache .cache
echo "PASS: relative XDG folders are ignored, the usual ones are used, and nothing was made where Ravel started"
