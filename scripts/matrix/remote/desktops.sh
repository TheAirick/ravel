# shellcheck shell=bash
# shellcheck disable=SC2034 # WL_SOCK, COMP_HOW and COMP_WHY are read by row.sh
# Start and stop each desktop's compositor headless, for scripts/matrix/remote/row.sh (sourced).
#
# desktop_start NAME LOGDIR: starts the compositor in its own session with a private runtime dir and
# sets WL_SOCK (absolute path of its Wayland socket, usable as WAYLAND_DISPLAY), COMP_PID, COMP_HOW
# (how it was started, e.g. "weston 14.0.1, headless, GL renderer") and COMP_WHY on failure.
# desktop_stop: stops it and everything it started.
# A machine with an NVIDIA GPU sets HAS_NVIDIA=1. MATRIX_WORK is the row's work dir (setup.sh markers).

COMP_PID=""
COMP_DIR=""
COMP_VKMS=0 # 1 while desktops.sh has vkms loaded for Hyprland
COMP_UDMABUF="" # what desktops.sh did to /dev/udmabuf for KWin: "", "loaded", or "mode NNN"

_comp_wait_socket() { # glob-dir seconds -> prints the socket path
  local dir=$1 secs=$2 i s
  for i in $(seq 1 $((secs * 5))); do
    for s in "$dir"/wl-ravel "$dir"/wayland-[0-9]*; do
      case "$s" in *.lock) continue ;; esac
      [ -S "$s" ] && { printf '%s' "$s"; return 0; }
    done
    kill -0 "$COMP_PID" 2>/dev/null || return 1
    sleep 0.2
  done
  return 1
}

_comp_launch() { # log command... (env from COMP_ENV)
  local log=$1; shift
  # shellcheck disable=SC2086
  setsid env XDG_RUNTIME_DIR="$COMP_DIR" ${COMP_ENV:-} "$@" < /dev/null > "$log" 2>&1 &
  COMP_PID=$!
}

_comp_version() { "$@" 2>&1 | head -n 1 | tr -d '\r' | cut -c1-60; }

desktop_start() { # name logdir
  local name=$1 logdir=$2
  # Short on purpose: compositors put sockets under it, and a socket path is limited to 107 bytes.
  COMP_DIR=$(mktemp -d "/tmp/rc-XXXXXX")
  chmod 700 "$COMP_DIR"
  WL_SOCK="" COMP_HOW="" COMP_WHY="" COMP_ENV=""
  local log=$logdir/compositor.log
  case "$name" in
    weston)
      command -v weston >/dev/null || { COMP_WHY="weston is not installed"; return 1; }
      local ver renderer
      ver=$(_comp_version weston --version)
      for renderer in gl pixman; do
        if weston --help 2>&1 | grep -q -- '--renderer'; then
          _comp_launch "$log" weston --backend=headless --renderer="$renderer" --width=1280 --height=800 \
            --shell=kiosk --socket=wl-ravel --idle-time=0
        elif [ "$renderer" = gl ]; then
          _comp_launch "$log" weston --backend=headless-backend.so --use-gl --width=1280 --height=800 \
            --shell=kiosk-shell.so --socket=wl-ravel --idle-time=0
        else
          _comp_launch "$log" weston --backend=headless-backend.so --width=1280 --height=800 \
            --shell=kiosk-shell.so --socket=wl-ravel --idle-time=0
        fi
        if WL_SOCK=$(_comp_wait_socket "$COMP_DIR" 20); then
          COMP_HOW="$ver, headless backend, $renderer renderer"
          [ "$renderer" = pixman ] && COMP_HOW="$COMP_HOW (GL renderer did not start)"
          return 0
        fi
        cp "$log" "$logdir/compositor-$renderer-failed.log" 2>/dev/null
        desktop_stop
        # Short on purpose: compositors put sockets under it, and a socket path is limited to 107 bytes.
  COMP_DIR=$(mktemp -d "/tmp/rc-XXXXXX"); chmod 700 "$COMP_DIR"
      done
      COMP_WHY="weston headless did not start: $(grep -i -m1 -E 'error|fail|fatal' "$log" | cut -c1-100)"
      return 1 ;;
    sway)
      command -v sway >/dev/null || { COMP_WHY="sway is not installed"; return 1; }
      cat > "$COMP_DIR/sway.conf" <<'EOF'
output HEADLESS-1 resolution 1280x800 position 0,0
default_border none
focus_follows_mouse no
EOF
      local extra=() ver
      ver=$(_comp_version sway --version)
      [ "${HAS_NVIDIA:-0}" = 1 ] && extra+=(--unsupported-gpu)
      COMP_ENV="WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1"
      _comp_launch "$log" sway "${extra[@]}" -c "$COMP_DIR/sway.conf"
      if WL_SOCK=$(_comp_wait_socket "$COMP_DIR" 30); then
        COMP_HOW="$ver, wlroots headless backend, renderer $(grep -o -m1 -E 'Using (GLES2|Vulkan|Pixman|pixman)[^,]*|renderer: [a-z0-9]+' "$log" | head -n1)"
        return 0
      fi
      COMP_WHY="sway headless did not start: $(grep -m1 -E '\[ERROR\]|error|Unable' "$log" | cut -c1-110)"
      return 1 ;;
    kde)
      command -v kwin_wayland >/dev/null || { COMP_WHY="kwin_wayland is not installed"; return 1; }
      local ver opts=()
      ver=$(_comp_version kwin_wayland --version)
      kwin_wayland --help 2>&1 | grep -q -- '--no-lockscreen' && opts+=(--no-lockscreen)
      kwin_wayland --help 2>&1 | grep -q -- '--no-global-shortcuts' && opts+=(--no-global-shortcuts)
      kwin_wayland --help 2>&1 | grep -q -- '--no-kactivities' && opts+=(--no-kactivities)
      COMP_ENV="QT_QPA_PLATFORM=offscreen KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 QT_FORCE_STDERR_LOGGING=1 QT_LOGGING_RULES=kwin_*.debug=true"
      # KWin 6 composites only with OpenGL (its QPainter compositor is gone). With no DRM render node
      # its one software render device is /dev/udmabuf (llvmpipe drawing into udmabuf buffers);
      # without that, KWin logs "Found no render device!" and never paints anything, for any client
      # (RAV-58 bug 5; minimal repro in docs/investigations/rav-58-kwin-repro). A real Plasma session
      # always has its KMS device to fall back on, so give the headless --virtual session the device
      # it needs, only while KWin runs (like vkms for Hyprland).
      local kmajor kdev_note=""
      kmajor=$(printf '%s' "$ver" | grep -o -m1 -E '[0-9]+' | head -n1)
      if [ "${kmajor:-0}" -ge 6 ] && ! ls /dev/dri/renderD* >/dev/null 2>&1; then
        if [ ! -e /dev/udmabuf ] && sudo -n modprobe udmabuf 2>/dev/null; then
          COMP_UDMABUF=loaded
          udevadm settle 2>/dev/null || sleep 1
        fi
        if [ -e /dev/udmabuf ] && { [ ! -r /dev/udmabuf ] || [ ! -w /dev/udmabuf ]; }; then
          local mode
          mode=$(stat -c %a /dev/udmabuf)
          # A module this script loaded is unloaded again on stop; otherwise put the mode back.
          sudo -n chmod a+rw /dev/udmabuf 2>/dev/null && [ -z "$COMP_UDMABUF" ] && COMP_UDMABUF="mode $mode"
        fi
        if [ -r /dev/udmabuf ] && [ -w /dev/udmabuf ]; then
          kdev_note=", software render device /dev/udmabuf (no DRM render node)"
        else
          kdev_note=", no render device (no DRM render node, no usable /dev/udmabuf): KWin 6 won't composite"
        fi
      fi
      if command -v dbus-run-session >/dev/null; then
        _comp_launch "$log" dbus-run-session -- kwin_wayland --virtual --width 1280 --height 800 \
          --socket wl-ravel "${opts[@]}"
      else
        _comp_launch "$log" kwin_wayland --virtual --width 1280 --height 800 --socket wl-ravel "${opts[@]}"
      fi
      if WL_SOCK=$(_comp_wait_socket "$COMP_DIR" 40); then
        sleep 2  # kwin creates the socket before its outputs are ready
        COMP_HOW="$ver, virtual backend$kdev_note"
        return 0
      fi
      COMP_WHY="kwin_wayland --virtual did not start: $(grep -i -m1 -E 'fatal|error|fail|abort' "$log" | cut -c1-110)"
      return 1 ;;
    gnome)
      command -v mutter >/dev/null || { COMP_WHY="mutter is not installed"; return 1; }
      local ver opts=(--headless --virtual-monitor 1280x800 --wayland-display wl-ravel) help
      ver=$(_comp_version mutter --version)
      help=$(mutter --help 2>&1)
      printf '%s' "$help" | grep -q -- '--wayland ' && opts+=(--wayland)
      printf '%s' "$help" | grep -q -- '--no-x11' && opts+=(--no-x11)
      if command -v dbus-run-session >/dev/null; then
        _comp_launch "$log" dbus-run-session -- mutter "${opts[@]}"
      else
        _comp_launch "$log" mutter "${opts[@]}"
      fi
      if WL_SOCK=$(_comp_wait_socket "$COMP_DIR" 40); then
        sleep 2
        COMP_HOW="$ver, headless with a 1280x800 virtual monitor"
        return 0
      fi
      COMP_WHY="mutter --headless did not start: $(grep -i -m1 -E 'fatal|error|fail|abort|critical' "$log" | cut -c1-110)"
      return 1 ;;
    hyprland)
      local bin
      bin=$(command -v Hyprland || command -v hyprland) || { COMP_WHY="Hyprland is not installed"; return 1; }
      # Hyprland (Aquamarine) can't run headless on its own: its headless outputs borrow the
      # allocator of a KMS device (a GPU, or the vkms virtual display), which it opens through a seat.
      # GPU-less rows: load the vkms virtual display just for Hyprland (see setup.sh).
      if ! ls /sys/class/drm/card*-* >/dev/null 2>&1 && [ -e "${MATRIX_WORK:-.}/use-vkms" ] \
        && sudo -n modprobe vkms 2>/dev/null; then
        COMP_VKMS=1
        udevadm settle 2>/dev/null || sleep 2
      fi
      if ! ls /sys/class/drm/card*-* >/dev/null 2>&1; then
        COMP_WHY="Hyprland needs a KMS device (/dev/dri/card*: a GPU or the vkms virtual display); this machine has none"
        return 1
      fi
      if [ ! -S /run/seatd.sock ]; then
        COMP_WHY="Hyprland needs a seat for the KMS device and seatd is not running"
        return 1
      fi
      cat > "$COMP_DIR/hyprland.conf" <<'EOF'
monitor = , preferred, auto, 1
misc {
  disable_hyprland_logo = true
  disable_splash_rendering = true
  force_default_wallpaper = 0
}
ecosystem {
  no_update_news = true
  no_donation_nag = true
}
debug {
  disable_logs = false
  enable_stdout_logs = true
}
EOF
      local ver
      ver=$(_comp_version "$bin" --version)
      local card kms_what
      # The first card with display connectors (vgem also makes a card node, with none).
      card=$(for c in /sys/class/drm/card*-*; do [ -e "$c" ] && basename "${c%%-*}"; done | head -n1)
      card=/dev/dri/$card
      kms_what=$(basename "$(readlink -f "/sys/class/drm/$(basename "$card")/device/driver" 2>/dev/null)" 2>/dev/null)
      COMP_ENV="LIBSEAT_BACKEND=seatd AQ_DRM_DEVICES=$card HYPRLAND_NO_SD_NOTIFY=1 HYPRLAND_NO_CRASHREPORTER=1"
      _comp_launch "$log" "$bin" --config "$COMP_DIR/hyprland.conf"
      local ok=0
      if WL_SOCK=$(_comp_wait_socket "$COMP_DIR" 40); then
        sleep 2
        # With no connected output (a GPU with no monitor), add a headless one so windows can map.
        local sig
        sig=$(basename "$(ls -d "$COMP_DIR"/hypr/*/ 2>/dev/null | head -n1)" 2>/dev/null)
        if [ -n "$sig" ] && command -v hyprctl >/dev/null; then
          XDG_RUNTIME_DIR="$COMP_DIR" HYPRLAND_INSTANCE_SIGNATURE=$sig hyprctl monitors 2>/dev/null | grep -q '^Monitor' \
            || XDG_RUNTIME_DIR="$COMP_DIR" HYPRLAND_INSTANCE_SIGNATURE=$sig hyprctl output create headless >/dev/null 2>&1
        fi
        COMP_HOW="$ver, on $card (${kms_what:-unknown driver}) through seatd"
        ok=1
      fi
      [ "$ok" = 1 ] && return 0
      COMP_WHY="Hyprland did not start: $(grep -i -m1 -E 'CRIT|what\(\)' "$log" | cut -c1-110)"
      return 1 ;;
    *)
      COMP_WHY="unknown desktop $name"; return 1 ;;
  esac
}

desktop_stop() {
  if [ -n "$COMP_PID" ]; then
    # The compositor runs in its own session (setsid), so its process group is its PID.
    kill -TERM -- "-$COMP_PID" 2>/dev/null || kill -TERM "$COMP_PID" 2>/dev/null
    local i
    for i in $(seq 1 50); do kill -0 "$COMP_PID" 2>/dev/null || break; sleep 0.2; done
    kill -KILL -- "-$COMP_PID" 2>/dev/null || true
    wait "$COMP_PID" 2>/dev/null
  fi
  COMP_PID=""
  if [ "$COMP_VKMS" = 1 ]; then
    sudo -n modprobe -r vkms 2>/dev/null || true
    COMP_VKMS=0
  fi
  case "$COMP_UDMABUF" in
    loaded) sudo -n modprobe -r udmabuf 2>/dev/null || true ;;
    "mode "*) sudo -n chmod "${COMP_UDMABUF#mode }" /dev/udmabuf 2>/dev/null || true ;;
  esac
  COMP_UDMABUF=""
  [ -n "$COMP_DIR" ] && rm -rf "$COMP_DIR"
  COMP_DIR=""
}
