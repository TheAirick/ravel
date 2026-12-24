#!/usr/bin/env bash
# run.sh <name> <ravel-shell> <url> [secs]: throwaway Ravel + mock, in a private network with only loopback
set -u; name=$1 bin=$2 url=$3 secs=${4:-24}; W=$(cd "$(dirname "$0")" && pwd); R=/tmp/rav339-runs/$name; rm -rf "$R"; mkdir -p "$R"/{h,c,d,s,r,k}; chmod 700 "$R/r"
exec unshare -rn bash -c '
 ip link set lo up; R=$1 bin=$2 url=$3 secs=$4 W=$5
 python3 -I $W/mock.py /tmp/rav339-site $R/log & m=$!
 sleep 0.7; ip -br addr > $R/net
 env -u DISPLAY -u WAYLAND_DISPLAY -u DBUS_SESSION_BUS_ADDRESS HOME=$R/h XDG_CONFIG_HOME=$R/c XDG_DATA_HOME=$R/d XDG_STATE_HOME=$R/s XDG_RUNTIME_DIR=$R/r XDG_CACHE_HOME=$R/k QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 timeout -k 3 $secs $bin "$url" > $R/out 2>&1
 echo "exit $?" >> $R/out; kill $m' _ "$R" "$bin" "$url" "$secs" "$W"
