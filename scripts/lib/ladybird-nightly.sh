# shellcheck shell=bash
# Patch-queue helpers for scripts/ladybird-nightly.sh (RAV-59), sourced. No network, no Nix:
# tests/ladybird-nightly/patch-queue-e2e.sh runs them against small fake patches.
#
# The queue is pins/ladybird-patches/NNNN-short-name.patch, applied in name order on top of the
# pinned Ladybird source (flake.nix). On a bump each patch is checked against the new source:
#   applies   it applies cleanly after the patches before it: kept, built in;
#   upstream  it reverse-applies, so upstream already has the change;
#   conflict  neither.
# A patch that doesn't apply is left out of the build, and its regression test (the patch
# header's `Test:` command) runs against the engine built without it: if the test passes the
# patch is dropped (the bug is fixed upstream); if it fails the run stops with build-broke.

LBN_LIB_DIR=$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")

lbn_py() {
  python3 "$LBN_LIB_DIR/ladybird_nightly.py" "$@"
}

# lbn_patch_files DIR: the queue's patches, in the order they apply.
lbn_patch_files() {
  [ -d "$1" ] || return 0
  find "$1" -maxdepth 1 -type f -name '[0-9][0-9][0-9][0-9]-*.patch' -printf '%f\n' | LC_ALL=C sort
}

# lbn_patch_targets PATCH: the source files a patch reads or writes (a/ and b/ sides).
lbn_patch_targets() {
  sed -n -E 's#^(---|\+\+\+) [ab]/([^[:space:]]+).*#\2#p' "$1" | LC_ALL=C sort -u
}

# lbn_header_field PATCH FIELD: one header field (why, upstream, test, drop_when).
lbn_header_field() {
  lbn_py header "$1" | python3 -c 'import json,sys; print(json.load(sys.stdin).get(sys.argv[1], ""))' "$2"
}

# lbn_check_queue SRC PATCH_DIR OUT_TSV [FIRST_PATCH...]: classify every patch against source tree
# SRC. FIRST_PATCHes are the patches flake.nix applies before the queue (pins/patches/*.patch):
# they are applied first, as in the build, so a queue patch that touches the same file is checked
# against what the build sees. Writes "name<TAB>state<TAB>detail" lines. Only the files the patches
# touch are copied, so a read-only store path works as SRC. Returns 0 unless the check itself could
# not run.
lbn_check_queue() {
  local src=$1 dir=$2 out=$3 scratch name f p state detail first
  shift 3
  : > "$out"
  [ -d "$src" ] || { echo "ladybird-nightly: source tree not found: $src" >&2; return 1; }
  scratch=$(mktemp -d "${TMPDIR:-/tmp}/lbn-queue-XXXXXX") || return 1
  mkdir -p "$scratch/tree"
  while IFS= read -r p; do
    while IFS= read -r f; do
      [ -n "$f" ] && [ -e "$src/$f" ] && [ ! -e "$scratch/tree/$f" ] || continue
      mkdir -p "$scratch/tree/$(dirname "$f")"
      cp "$src/$f" "$scratch/tree/$f" && chmod u+w "$scratch/tree/$f"
    done < <(lbn_patch_targets "$p")
  done < <([ $# -gt 0 ] && printf '%s\n' "$@"; lbn_patch_files "$dir" | sed "s#^#$dir/#")
  for first in "$@"; do
    if ! (cd "$scratch/tree" && GIT_CEILING_DIRECTORIES="$scratch" git apply "$first" 2>"$scratch/err"); then
      # The build applies it too, so it will fail there: say so, and check the queue without it.
      echo "ladybird-nightly: $(basename "$first") (applied before the queue) does not apply: $(head -n1 "$scratch/err")" >&2
    fi
  done
  while IFS= read -r name; do
    p="$dir/$name"
    detail=""
    # git apply outside any repository: strict (no fuzz), so "applies" means exactly.
    if (cd "$scratch/tree" && GIT_CEILING_DIRECTORIES="$scratch" git apply --check "$p" 2>"$scratch/err"); then
      (cd "$scratch/tree" && GIT_CEILING_DIRECTORIES="$scratch" git apply "$p") || return 1
      state=applies
    elif (cd "$scratch/tree" && GIT_CEILING_DIRECTORIES="$scratch" git apply -R --check "$p" 2>/dev/null); then
      state=upstream
    else
      state=conflict
      detail=$(head -n 2 "$scratch/err" | tr '\t\n' '  ')
    fi
    printf '%s\t%s\t%s\n' "$name" "$state" "$detail" >> "$out"
  done < <(lbn_patch_files "$dir")
  rm -rf "$scratch"
  return 0
}

# lbn_run_patch_test PATCH LOG: run a patch's regression test (its `Test:` command) against the
# engine built without it, from LBN_TEST_ROOT (the bump's checkout; default the current directory),
# offscreen, in a throwaway HOME/XDG tree (never ~/.config/ravel). RAVEL_OUT / LADYBIRD_OUT name the
# built .#ravel and .#ladybird-engine. 0 = the test passes (the bug is not there); 77 = the test
# could not run (missing engine, no page server, ...), which never counts as a pass.
lbn_run_patch_test() {
  local p=$1 log=$2 cmd sb rc
  cmd=$(lbn_header_field "$p" test)
  if [ -z "$cmd" ]; then
    echo "patch has no Test: line" > "$log"
    return 2
  fi
  echo "\$ $cmd" > "$log"
  sb=$(mktemp -d "${TMPDIR:-/tmp}/lbn-patch-test-XXXXXX") || return 77
  mkdir -p "$sb"/{home,config,data,state,cache,run,tmp}
  chmod 700 "$sb/run"
  (cd "${LBN_TEST_ROOT:-.}" && env -i PATH="$PATH" HOME="$sb/home" XDG_CONFIG_HOME="$sb/config" \
    XDG_DATA_HOME="$sb/data" XDG_STATE_HOME="$sb/state" XDG_CACHE_HOME="$sb/cache" \
    XDG_RUNTIME_DIR="$sb/run" TMPDIR="$sb/tmp" QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
    RAVEL_OUT="${RAVEL_OUT:-}" LADYBIRD_OUT="${LADYBIRD_OUT:-}" \
    timeout "${LBN_PATCH_TEST_TIMEOUT:-900}" bash -c "$cmd") >> "$log" 2>&1
  rc=$?
  rm -rf "$sb"
  return "$rc"
}

# lbn_check_headers PATCH_DIR OUT: "name: problem; problem" for every patch whose header lacks
# Why:, Test: or Drop-when: (pins/ladybird-patches/README.md). Empty OUT = all complete.
lbn_check_headers() {
  local dir=$1 out=$2 name problems
  : > "$out"
  while IFS= read -r name; do
    problems=$(lbn_py header "$dir/$name" | python3 -c 'import json,sys; print("; ".join(json.load(sys.stdin)["problems"]))')
    [ -n "$problems" ] && printf '%s: %s\n' "$name" "$problems" >> "$out"
  done < <(lbn_patch_files "$dir")
  return 0
}

# lbn_resolve_queue COPIES_DIR QUEUE_TSV OUT_TSV LOG_DIR: run every patch's regression test against
# the engine just built (RAVEL_OUT / LADYBIRD_OUT in the environment) and decide keep / drop /
# stop. COPIES_DIR holds the patch files as they were before any was left out of the build.
# OUT_TSV lines: name, state, test (pass/fail/error/none), decision, why, upstream URL.
# Returns 10 when a patch stops the run, else 0. LBN_TEST_APPLIED=0 skips the tests of patches
# that apply (when nothing was built with them, as in --check-patches).
lbn_resolve_queue() {
  local copies=$1 queue=$2 out=$3 logs=$4 name state _detail test decision why upstream stop=0
  : > "$out"
  mkdir -p "$logs"
  while IFS=$'\t' read -r name state _detail; do
    [ -n "$name" ] || continue
    test=none
    if [ "$state" = applies ] && [ "${LBN_TEST_APPLIED:-1}" = 0 ]; then
      :
    elif [ -n "$(lbn_header_field "$copies/$name" test)" ]; then
      lbn_run_patch_test "$copies/$name" "$logs/$name.log"
      case $? in
        0) test=pass ;;
        77) test=error ;;
        *) test=fail ;;
      esac
    fi
    if [ "$state" = applies ]; then
      IFS=$'\t' read -r decision why < <(lbn_decide applies none)
      [ "$test" = fail ] && why="applies, but its regression test fails with it applied"
      [ "$test" = error ] && why="applies, but its regression test could not run (exit 77)"
    elif [ "$test" = error ]; then
      decision=stop; why="it does not apply and its regression test could not run (exit 77), so nothing shows the bug is gone"
    else
      IFS=$'\t' read -r decision why < <(lbn_decide "$state" "$test")
      [ "$test" = none ] && { decision=stop; why="it does not apply and has no Test: line to decide with"; }
    fi
    upstream=$(lbn_header_field "$copies/$name" upstream)
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$state" "$test" "$decision" "$why" "$upstream" >> "$out"
    [ "$decision" = stop ] && stop=1
  done < "$queue"
  [ "$stop" = 0 ] || return 10
  return 0
}

# lbn_decide STATE TEST(pass|fail|none): "decision<TAB>why".
lbn_decide() {
  lbn_py decide "$1" "$2"
}

# lbn_verdict_exit VERDICT: the exit code automation acts on.
lbn_verdict_exit() {
  case "$1" in
    pass|up-to-date) echo 0 ;;
    build-broke) echo 10 ;;
    tests-regressed) echo 11 ;;
    infra-error) echo 12 ;;
    incomplete) echo 13 ;;
    *) echo 12 ;;
  esac
}

# lbn_prune_roots DIR KEEP: delete the local GC roots of nightly runs (ladybird-nightly-<date>-*)
# except those of the newest KEEP dates, so old engines can be collected.
lbn_prune_roots() {
  local dir=$1 keep=$2 d
  [ -d "$dir" ] || return 0
  while IFS= read -r d; do
    [ -n "$d" ] && rm -f "$dir/ladybird-nightly-$d-"*
  done < <(find "$dir" -maxdepth 1 -name 'ladybird-nightly-*' -printf '%f\n' \
             | sed -n 's/^ladybird-nightly-\([0-9]\{4\}-[0-9]\{2\}-[0-9]\{2\}\)-.*/\1/p' | sort -u | head -n -"$keep")
  return 0
}
