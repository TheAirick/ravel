#!/usr/bin/env bash
# Run the deep-nesting pages through plain Ladybird (no Ravel): `ladybird --headless=text`, one
# throwaway HOME, one temporary profile per page. RAV-59 / RAV-57 C2.
#
#   tests/ladybird-regressions/deep-nesting/run-plain-ladybird.sh --engine ENGINE [--cases LIST]
#                                                                 [--timeout S] [--keep DIR]
#
#   --engine ENGINE  a built .#ladybird-engine (the wrapped one: its libexec/ helpers set the
#                    FFmpeg/libva library path)
#   --cases LIST     comma-separated page names without .html (default: a depth sweep)
#   --timeout S      seconds per page (default 30)
#
# Nix's ladybird starts its helpers from the unwrapped store path, where they can't load FFmpeg
# (it is dlopen()ed and the helper environment drops LD_LIBRARY_PATH), and the renderer then fails
# at start. So this builds a small prefix: the real ladybird-hub binary next to the wrapped
# helpers, which Ladybird finds relative to its own executable.
#
# Per page it prints: name, OK (the text came back), EMPTY (it loaded and exited cleanly, but the
# text is too deep for the engine to lay out, so it isn't in the dump) or NO-RESULT (timeout: the
# headless view restarts a crashed renderer and waits for a load that never finishes), seconds, and how many
# renderer core dumps systemd-coredump saw meanwhile (when coredumpctl is there).
# Exit status: 0 if every page came back, 1 otherwise.
set -uo pipefail

main() {
  local here engine="" cases="" timeout=30 keep=""
  here=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)
  while [ $# -gt 0 ]; do
    case "$1" in
      --engine) engine=$(readlink -f "${2:-}"); shift 2 ;;
      --cases) cases=${2:-}; shift 2 ;;
      --timeout) timeout=${2:-}; shift 2 ;;
      --keep) keep=${2:-}; shift 2 ;;
      -h|--help) sed -n '2,21p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "run-plain-ladybird: unknown argument: $1" >&2; return 2 ;;
    esac
  done
  [ -d "$engine/libexec" ] || { echo "run-plain-ladybird: --engine must be a built .#ladybird-engine" >&2; return 2; }
  local unwrapped
  unwrapped=$(dirname "$(readlink -f "$engine/share")")
  [ -x "$unwrapped/libexec/.ladybird-hub-wrapped" ] || [ -x "$unwrapped/libexec/ladybird-hub" ] \
    || { echo "run-plain-ladybird: no ladybird-hub in $unwrapped" >&2; return 2; }

  local work
  work=${keep:-$(mktemp -d "${TMPDIR:-/tmp}/plain-ladybird-XXXXXX")}
  mkdir -p "$work/prefix/libexec" "$work/home/run" "$work/pages" "$work/out"
  chmod 700 "$work/home/run"
  local hub="$unwrapped/libexec/.ladybird-hub-wrapped"
  [ -x "$hub" ] || hub="$unwrapped/libexec/ladybird-hub"
  cp "$hub" "$work/prefix/libexec/ladybird-hub-real"
  local f n
  for f in "$engine"/libexec/*; do
    n=$(basename "$f")
    [ "$n" = ladybird-hub ] || cp "$f" "$work/prefix/libexec/$n"
  done
  chmod -R u+w "$work/prefix"
  ln -sfn "$unwrapped/share" "$work/prefix/share"
  ln -sfn "$unwrapped/lib" "$work/prefix/lib"
  # The wrapped helpers carry the FFmpeg/libva path; the hub needs it too.
  local ldpath
  ldpath=$(strings "$engine/libexec/ladybird-render" 2>/dev/null | grep -m1 -o -E '/nix/store/[^:[:space:]]+-ffmpeg-[^:[:space:]]+/lib' || true)

  python3 "$here/make-cases.py" "$work/pages" >/dev/null || return 2
  [ -n "$cases" ] || cases="div-500,div-1000,div-2000,div-3000,div-5000,div-8000,div-10000,div-20000,div-100000,span-100000,table-3000,script-div-1000,script-div-5000,script-div-20000,script-div-100000,script-clone-20000"

  local fails=0 name start rc cores_before cores_after result
  local cdc=""
  command -v coredumpctl >/dev/null 2>&1 && cdc=coredumpctl
  printf '%-22s %-10s %5s  %s\n' page result secs "renderer core dumps"
  for name in ${cases//,/ }; do
    [ -f "$work/pages/$name.html" ] || { echo "run-plain-ladybird: no page $name" >&2; continue; }
    cores_before=$([ -n "$cdc" ] && $cdc list --no-legend --no-pager 2>/dev/null | grep -c 'ladybird-render' || echo -)
    start=$SECONDS
    env -i HOME="$work/home" XDG_RUNTIME_DIR="$work/home/run" XDG_CONFIG_HOME="$work/home/config" \
      XDG_DATA_HOME="$work/home/data" XDG_CACHE_HOME="$work/home/cache" PATH=/run/current-system/sw/bin:/usr/bin:/bin \
      LD_LIBRARY_PATH="$ldpath" timeout "$timeout" "$work/prefix/libexec/ladybird-hub-real" \
      --headless=text --temporary-profile "file://$work/pages/$name.html" > "$work/out/$name.txt" 2>&1
    rc=$?
    cores_after=$([ -n "$cdc" ] && $cdc list --no-legend --no-pager 2>/dev/null | grep -c 'ladybird-render' || echo -)
    if [ "$rc" = 0 ] && grep -q deep "$work/out/$name.txt"; then
      result=OK
    elif [ "$rc" = 0 ]; then
      # Loaded and exited cleanly, but the text isn't in the dump: from Ladybird 2026-12-14 on,
      # elements deeper than its layout cap (600 boxes) get no box, so their text isn't shown.
      result=EMPTY
    else
      result=NO-RESULT
      fails=$((fails + 1))
    fi
    if [ "$cores_before" = - ]; then
      printf '%-22s %-10s %5s  %s\n' "$name" "$result" $((SECONDS - start)) "-"
    else
      printf '%-22s %-10s %5s  %s\n' "$name" "$result" $((SECONDS - start)) $((cores_after - cores_before))
    fi
  done
  [ -n "$keep" ] || rm -rf "$work"
  [ "$fails" = 0 ]
}

main "$@"; exit $?
