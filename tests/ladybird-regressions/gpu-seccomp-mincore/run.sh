#!/usr/bin/env bash
# Regression test for pins/ladybird-patches/0002-allow-gpu-mincore.patch (RAV-69).
#
#   tests/ladybird-regressions/gpu-seccomp-mincore/run.sh [--engine ENGINE] [--timeout S]
#
#   --engine ENGINE  a built .#ladybird-engine (default: $LADYBIRD_OUT, as the nightly passes it)
#   --timeout S      seconds for the headless page load (default 30)
#
# The bug: creating a WebGL context calls ANGLE -> libglvnd eglGetDisplay() -> mincore(), which
# is absent from Ladybird's Linux GPU seccomp allowlist. ladybird-gpu dies with SIGSYS
# ("Sandbox violation in .ladybird-gpu-w: disallowed syscall ... (27)") and restarts. After 3
# crashes in a session, Ladybird permanently falls back to CPU painting.
#
# Exit 0: a WebGL context was created (WEBGL_OK) with zero sandbox violations and zero ladybird-gpu crashes.
# Exit 1: ladybird-gpu hit a sandbox violation or died while loading the WebGL page.
# Exit 77: the test could not run (missing engine, page did not finish loading, or WebGL is unavailable here).
# Runs locally only; it never uses the cloud builder.
set -uo pipefail

main() {
  local engine=${LADYBIRD_OUT:-} timeout=30
  while [ $# -gt 0 ]; do
    case "$1" in
      --engine) engine=${2:-}; shift 2 ;;
      --timeout) timeout=${2:-}; shift 2 ;;
      -h|--help) sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "gpu-seccomp-mincore: unknown argument: $1" >&2; return 2 ;;
    esac
  done

  if [ -z "$engine" ] || [ ! -d "$engine/libexec" ]; then
    echo "gpu-seccomp-mincore: no ladybird-engine (pass --engine or set LADYBIRD_OUT to a built .#ladybird-engine)" >&2
    return 77
  fi
  engine=$(readlink -f "$engine")
  local unwrapped
  unwrapped=$(dirname "$(readlink -f "$engine/share")")
  local hub="$unwrapped/libexec/.ladybird-hub-wrapped"
  [ -x "$hub" ] || hub="$unwrapped/libexec/ladybird-hub"
  if [ ! -x "$hub" ]; then
    echo "gpu-seccomp-mincore: no ladybird-hub in $unwrapped" >&2
    return 77
  fi

  local work
  work=$(mktemp -d "${TMPDIR:-/tmp}/gpu-seccomp-mincore-XXXXXX") || return 77
  # shellcheck disable=SC2064
  trap "rm -rf '$work'" RETURN
  mkdir -p "$work/prefix/libexec" "$work/home" "$work/config" "$work/data" "$work/state" "$work/cache" "$work/run" "$work/tmp"
  chmod 700 "$work/run"

  cp "$hub" "$work/prefix/libexec/ladybird-hub-real"
  local f n
  for f in "$engine"/libexec/*; do
    n=$(basename "$f")
    [ "$n" = ladybird-hub ] || cp "$f" "$work/prefix/libexec/$n"
  done
  chmod -R u+w "$work/prefix"
  ln -sfn "$unwrapped/share" "$work/prefix/share"
  ln -sfn "$unwrapped/lib" "$work/prefix/lib"

  local ldpath
  ldpath=$(strings "$engine/libexec/ladybird-render" 2>/dev/null | grep -m1 -o -E '/nix/store/[^:[:space:]]+-ffmpeg-[^:[:space:]]+/lib' || true)

  cat > "$work/webgl.html" <<'HTML'
<!doctype html>
<html>
<head><meta charset="utf-8"><title>WebGL mincore regression test</title></head>
<body>
<canvas id="c" width="64" height="64"></canvas>
<p id="out">PENDING</p>
<script>
const canvas = document.getElementById("c");
let status = "WEBGL_NULL";
try {
  const gl = canvas.getContext("webgl") || canvas.getContext("experimental-webgl");
  if (gl) {
    gl.clearColor(0.2, 0.4, 0.8, 1.0);
    gl.clear(gl.COLOR_BUFFER_BIT);
    status = "WEBGL_OK:" + String(gl.getParameter(gl.RENDERER) || "unknown");
  }
} catch (err) {
  status = "WEBGL_ERR:" + String(err);
}
document.getElementById("out").textContent = "WEBGL_DONE:" + status;
</script>
</body>
</html>
HTML

  local out_log="$work/stdout.txt" err_log="$work/stderr.txt" status
  env -i \
    HOME="$work/home" \
    XDG_CONFIG_HOME="$work/config" \
    XDG_DATA_HOME="$work/data" \
    XDG_STATE_HOME="$work/state" \
    XDG_CACHE_HOME="$work/cache" \
    XDG_RUNTIME_DIR="$work/run" \
    TMPDIR="$work/tmp" \
    PATH="/run/current-system/sw/bin:/usr/bin:/bin" \
    LD_LIBRARY_PATH="$ldpath" \
    QT_QPA_PLATFORM=offscreen \
    DBUS_SESSION_BUS_ADDRESS=disabled: \
    timeout --kill-after=10 "$timeout" \
    "$work/prefix/libexec/ladybird-hub-real" \
      --headless=text --temporary-profile "file://$work/webgl.html" \
    >"$out_log" 2>"$err_log"
  status=$?

  if grep -qE 'Sandbox violation|Compositor process died' "$err_log"; then
    echo "gpu-seccomp-mincore: FAIL (ladybird-gpu crashed on WebGL context creation; exit $status)" >&2
    grep -E 'Sandbox violation|Compositor process died' "$err_log" >&2
    return 1
  fi

  if [ "$status" -ne 0 ] || ! grep -q 'WEBGL_DONE:' "$out_log"; then
    echo "gpu-seccomp-mincore: page did not finish loading (exit $status); can't tell" >&2
    tail -n 30 "$err_log" >&2
    return 77
  fi

  local line
  line=$(grep -m1 'WEBGL_DONE:' "$out_log")
  if ! printf '%s\n' "$line" | grep -q 'WEBGL_DONE:WEBGL_OK:'; then
    echo "gpu-seccomp-mincore: WebGL context not created here ($line); can't tell" >&2
    return 77
  fi
  echo "gpu-seccomp-mincore: PASS ($line, 0 compositor crashes)"
  return 0
}

main "$@"
