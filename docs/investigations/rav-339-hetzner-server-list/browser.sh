#!/usr/bin/env bash
# browser.sh <name> <chromium|firefox> <url> [secs]: a stock browser as control, throwaway profile, loopback-only network
name=$1 kind=$2 url=$3 secs=${4:-12}; W=$(cd "$(dirname "$0")" && pwd); R=/tmp/rav339-runs/$name; rm -rf "$R"; mkdir -p "$R"/{h,p,r}; chmod 700 "$R/r"
exec unshare -rn bash -c '
 ip link set lo up; R=$1 kind=$2 url=$3 secs=$4 W=$5
 python3 -I $W/mock.py /tmp/rav339-site $R/log & m=$!; sleep 0.7
 E="env -u DISPLAY -u WAYLAND_DISPLAY -u DBUS_SESSION_BUS_ADDRESS HOME=$R/h XDG_CONFIG_HOME=$R/h/c XDG_CACHE_HOME=$R/h/k XDG_DATA_HOME=$R/h/d XDG_RUNTIME_DIR=$R/r"
 if [ $kind = chromium ]; then $E timeout -k 3 $secs $(ls /nix/store/ini1ifgvcsvw48x4mxawrv9jvbdwn70p-chromium-155.0.8059.79/bin/chromium*|head -1) --headless=new --no-sandbox --disable-gpu --user-data-dir=$R/p --no-first-run --remote-debugging-port=0 "$url"
 else $E timeout -k 3 $secs /nix/store/5bvppkbc14zch2a160dynn43bxr5289w-firefox-162.0.1/bin/firefox --headless --no-remote --profile $R/p "$url"; fi > $R/out 2>&1
 echo "exit $?" >> $R/out; kill $m' _ "$R" "$kind" "$url" "$secs" "$W"
