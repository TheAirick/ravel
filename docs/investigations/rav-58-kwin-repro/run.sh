#!/usr/bin/env bash
# RAV-58 bug 5, minimal repro (no Ravel, no Qt client): KWin 6.8's virtual backend with no render
# device never composites, so no client's frames ever reach its output.
#
#   docs/investigations/rav-58-kwin-repro/run.sh
#
# Runs nixpkgs' KWin (the same 6.8.4 the Fedora 45 and Arch rows have) headless with --virtual inside
# bubblewrap, twice, each time with a fresh, nearly empty /dev (no /dev/dri at all, like a VM with no
# GPU), and maps one wl_shm window (frame-count.c) that counts frame callbacks for 5 s:
#   A. no render device and no /dev/udmabuf: KWin logs "Found no render device!", "requires
#      compositing", "quit KWin now", keeps running, and sends 0 frame callbacks;
#   B. the same plus /dev/udmabuf (KWin's software render device): llvmpipe compositing, ~300.
# Needs Nix and bwrap; B needs read/write access to the host's /dev/udmabuf (else it is skipped).
# Exit status: 0 when the bug reproduced (A: 0 callbacks; B: more than 0, or skipped), 1 when it
# didn't, 2 when a case couldn't run (no Wayland connection, build failure).
# Nothing here touches the running desktop: the compositor's socket is in a private runtime dir.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/rav58-kwin-XXXXXX")
trap 'rm -rf "$work"' EXIT
pk() { nix build --no-link --print-out-paths --impure --expr \
  "(builtins.getFlake \"$root\").inputs.nixpkgs.legacyPackages.x86_64-linux.$1" | tail -n1; }
kwin=$(pk kdePackages.kwin) dbus=$(pk dbus) wl=$(pk wayland) wldev=$(pk wayland.dev)
proto=$(pk wayland-protocols) scanner=$(pk wayland-scanner) cc=$(pk gcc)
xml=$proto/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
"$scanner/bin/wayland-scanner" client-header "$xml" "$work/xdg-shell-client-protocol.h"
"$scanner/bin/wayland-scanner" private-code "$xml" "$work/xdg-shell-protocol.c"
"$cc/bin/gcc" -O2 -o "$work/frame-count" -I"$work" -I"$wldev/include" "$here/frame-count.c" \
  "$work/xdg-shell-protocol.c" -L"$wl/lib" -Wl,-rpath,"$wl/lib" -lwayland-client || exit 1
echo "KWin: $("$kwin/bin/kwin_wayland" --version 2>/dev/null)"

run_case() { # name extra-bwrap-args...; prints frame-count's line; returns its status (0 frames>0, 1 none, 2 error)
  local name=$1; shift
  local rt=$work/rt-$name
  mkdir -p "$rt"; chmod 700 "$rt"
  # --dev /dev: a fresh /dev with only null, zero, tty, shm, ... (no dri, no udmabuf).
  bwrap --dev-bind / / --dev /dev --tmpfs /sys/class/drm "$@" \
    env -i PATH="$dbus/bin:/usr/bin:/bin" HOME="$work" XDG_RUNTIME_DIR="$rt" QT_QPA_PLATFORM=offscreen \
      KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 QT_FORCE_STDERR_LOGGING=1 QT_LOGGING_RULES='kwin_core.debug=true' \
      bash -c "dbus-run-session --config-file='$dbus/share/dbus-1/session.conf' -- '$kwin/bin/kwin_wayland' --virtual --width 1280 --height 800 \
                 --socket wl-repro --no-lockscreen --no-global-shortcuts > '$work/kwin-$name.log' 2>&1 &
               for i in \$(seq 50); do [ -S '$rt/wl-repro' ] && break; sleep 0.2; done; sleep 2
               WAYLAND_DISPLAY=wl-repro '$work/frame-count' 5
               rc=\$?; kill %1 2>/dev/null; wait; exit \$rc"
  local rc=$?
  echo "  KWin said: $(grep -E 'render device|Chose|Falling back|requires compositing|quit KWin|successfully initialized' \
    "$work/kwin-$name.log" | sed 's/^kwin_core: //' | paste -sd ';' | sed 's/;/; /g')"
  return $rc
}

verdict=0
echo "A. no render device, no /dev/udmabuf:"
run_case nodevice
case $? in
  1) echo "  A as expected: no frame callbacks" ;;
  0) echo "  A did NOT reproduce: KWin sent frame callbacks with no render device"; verdict=1 ;;
  *) echo "  A could not run"; verdict=2 ;;
esac
if [ -r /dev/udmabuf ] && [ -w /dev/udmabuf ]; then
  echo "B. no render device, with /dev/udmabuf (KWin's software render device):"
  run_case udmabuf --dev-bind /dev/udmabuf /dev/udmabuf
  case $? in
    0) echo "  B as expected: frame callbacks arrive" ;;
    1) echo "  B did NOT go as expected: no frame callbacks even with /dev/udmabuf"; [ $verdict = 0 ] && verdict=1 ;;
    *) echo "  B could not run"; verdict=2 ;;
  esac
else
  echo "B. skipped: /dev/udmabuf is missing or not read/write for $(id -un) (modprobe udmabuf; setfacl -m u:$(id -un):rw /dev/udmabuf)"
fi
exit $verdict
