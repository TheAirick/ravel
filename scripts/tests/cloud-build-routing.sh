#!/usr/bin/env bash
# Offline checks for scripts/cloud-build.sh and scripts/lib/cloud-vm.sh (RAV-343):
#   1. Explicit local routes (--local, --local-ref) and read-only queries (--where, --usage) never
#      register an active VM user, never wait on the cloud lock, never call gcloud, never retry
#      exit 69, work without cloud VM settings/SSH key, and close inherited fd 9.
#   2. Forced cloud routes (--cloud, RUNIC_BUILD_WHERE=cloud, RUNIC_CLOUD_NO_COPY=1) stop retrying
#      immediately (0 retries, 0s sleep) when runic-cloud-build --where structurally proves
#      place=pc and kind=fallback (e.g. monthly spending limit reached), and never parse the human
#      explanation field.
#   3. Genuine transient exit-69 failures retry with the documented 30..480s backoff (and succeed
#      when a later attempt recovers, or stop early if a later attempt hits pc/fallback).
#   4. Terminal non-69 errors (1, 2, 28, 75) and permanent setup errors (missing config/key) return
#      immediately with 0 retries.
#   5. Auto-routed calls preserve live-user registration before queuing and cloud-lock safety even
#      when --where currently says pc/away; cloud_vm_release protects live peers and stops only when
#      the last live user leaves.
#   6. Active directory and config resolution agree across workers with and without `runic-paths`
#      (and without `python3`) on PATH.
#
# Runs offline in seconds using only throwaway temp dirs and fakes; never touches real locks,
# real gcloud, real SSH, or the user's HOME/profile.
#   bash scripts/tests/cloud-build-routing.sh
set -uo pipefail

main() {
  local root cb
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
  cb=$root/scripts/cloud-build.sh
  command -v flock >/dev/null || { echo "cloud-build-routing: flock not found (util-linux)" >&2; return 77; }

  T=$(mktemp -d "${TMPDIR:-/tmp}/ravel-cloud-routing-test-XXXXXX") || return 70
  HOLDER=""
  PEER=""
  trap 'stop_bg; rm -rf "$T"' EXIT
  local fails=0

  mkdir -p "$T/bin" "$T/home" "$T/cache" "$T/config" "$T/active" "$T/tmp"
  : > "$T/cloud-builder.env"
  : > "$T/fake-key"

  check() { # NAME CONDITION...
    local name=$1; shift
    if "$@"; then echo "PASS: $name"; else echo "FAIL: $name"; fails=$((fails + 1)); fi
  }
  check_all() { # NAME CMD1... --and CMD2... [--and CMD3...]
    local name=$1; shift
    local -a cmd=()
    local arg ok=1 ran=0
    for arg in "$@"; do
      if [ "$arg" = "--and" ]; then
        if [ "${#cmd[@]}" -eq 0 ]; then
          echo "FAIL: $name (empty predicate before --and)"
          fails=$((fails + 1))
          return 0
        fi
        ran=1
        if ! "${cmd[@]}"; then ok=0; break; fi
        cmd=()
      else
        cmd+=("$arg")
      fi
    done
    if [ "$ok" = 1 ]; then
      if [ "${#cmd[@]}" -eq 0 ]; then
        echo "FAIL: $name (empty trailing predicate)"
        fails=$((fails + 1))
        return 0
      fi
      ran=1
      if ! "${cmd[@]}"; then ok=0; fi
    fi
    if [ "$ran" = 1 ] && [ "$ok" = 1 ]; then
      echo "PASS: $name"
    else
      echo "FAIL: $name"
      fails=$((fails + 1))
    fi
  }
  # shellcheck disable=SC2329 # passed as predicate to check()
  not() { ! "$@"; }

  # Self-check: prove check_all evaluates every predicate (a failing 2nd/3rd predicate increments fails).
  local _self_rc
  (
    fails=0
    check_all "self-second-fails" true --and false >/dev/null
    [ "$fails" = 1 ] || exit 1
    check_all "self-third-fails" true --and true --and false >/dev/null
    [ "$fails" = 2 ] || exit 1
    check_all "self-all-pass" true --and true --and true >/dev/null
    [ "$fails" = 2 ] || exit 1
  ); _self_rc=$?
  check "harness self-check: check_all fails when any compound predicate fails" [ "$_self_rc" = 0 ]

  # shellcheck disable=SC2329 # invoked by the EXIT trap
  stop_bg() {
    local p
    for p in "${HOLDER:-}" "${PEER:-}"; do
      [ -n "$p" ] || continue
      kill "$p" 2>/dev/null || true
      wait "$p" 2>/dev/null || true
    done
    HOLDER=""
    PEER=""
  }

  hold_lock() {
    (exec 9>"$T/cloud-build.lock"; flock 9; exec sleep 300) &
    HOLDER=$!
    local _
    for _ in $(seq 1 100); do
      flock -n "$T/cloud-build.lock" true || return 0
      sleep 0.05
    done
    echo "cloud-build-routing: lock holder never took lock" >&2
    return 1
  }

  release_holder() {
    [ -n "${HOLDER:-}" ] || return 0
    kill "$HOLDER" 2>/dev/null || true
    wait "$HOLDER" 2>/dev/null || true
    HOLDER=""
  }

  # Fake sleep records requested delays in $T/sleeps instead of actually sleeping.
  cat > "$T/bin/sleep" <<EOF
#!/bin/sh
echo "\$1" >> "$T/sleeps"
exit 0
EOF
  chmod +x "$T/bin/sleep"

  # Fake gcloud logs every invocation and answers describe with FAKE_GCLOUD_STATUS (default TERMINATED).
  cat > "$T/bin/gcloud" <<EOF
#!/bin/sh
echo "gcloud \$*" >> "$T/gcloud.log"
case "\$*" in
  *"instances describe"*)
    printf '%s\n' "\${FAKE_GCLOUD_STATUS:-TERMINATED}"
    exit 0
    ;;
esac
exit 0
EOF
  chmod +x "$T/bin/gcloud"

  # Fake runic-cloud-build:
  #   - handles --where via FAKE_WHERE_LINE / FAKE_WHERE_RC (or per-attempt FAKE_WHERE_SEQ)
  #   - handles --usage via FAKE_USAGE_LINE
  #   - logs every non-query build call to $T/rcb.log with active user count and fd 9 state
  #   - returns per-attempt exit codes from FAKE_RC_SEQ (space-separated) or FAKE_RC (default 0)
  cat > "$T/bin/runic-cloud-build" <<EOF
#!/bin/sh
if [ "\${1:-}" = "--where" ]; then
  n=0
  [ -f "$T/where.count" ] && n=\$(cat "$T/where.count")
  n=\$((n + 1))
  echo "\$n" > "$T/where.count"
  echo "where=\$n mode=\${RUNIC_BUILD_WHERE:-unset}" >> "$T/where.log"
  if [ -n "\${FAKE_WHERE_FILE:-}" ] && [ -f "\$FAKE_WHERE_FILE" ]; then
    line=\$(sed -n "\${n}p" "\$FAKE_WHERE_FILE")
    [ -n "\$line" ] || line=\$(tail -n1 "\$FAKE_WHERE_FILE")
    printf '%s\n' "\$line"
    exit "\${FAKE_WHERE_RC:-0}"
  fi
  if [ -n "\${FAKE_WHERE_LINE:-}" ]; then
    printf '%s\n' "\$FAKE_WHERE_LINE"
  fi
  exit "\${FAKE_WHERE_RC:-0}"
fi
if [ "\${1:-}" = "--usage" ]; then
  echo "usage args=\$*" >> "$T/usage.log"
  printf '%s\n' "\${FAKE_USAGE_LINE:-Google builder this month: 1.0 hours}"
  exit 0
fi
n=0
[ -f "$T/build.count" ] && n=\$(cat "$T/build.count")
n=\$((n + 1))
echo "\$n" > "$T/build.count"
act_cnt=0
if [ -d "\${RUNIC_CLOUD_ACTIVE:-$T/active}" ]; then
  act_cnt=\$(ls -1 "\${RUNIC_CLOUD_ACTIVE:-$T/active}" 2>/dev/null | wc -l | tr -d ' ')
fi
fd9=closed
if [ -e /dev/fd/9 ]; then fd9=open; fi
echo "call=\$n active=\$act_cnt fd9=\$fd9 act_dir=\${RUNIC_CLOUD_ACTIVE:-unset} args=\$*" >> "$T/rcb.log"
rc="\${FAKE_RC:-0}"
if [ -n "\${FAKE_RC_SEQ:-}" ]; then
  rc=\$(printf '%s\n' "\$FAKE_RC_SEQ" | awk -v i="\$n" '{ if (i <= NF) print \$i; else print \$NF }')
fi
[ "\$rc" = 0 ] && echo "/nix/store/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-fake-out"
exit "\$rc"
EOF
  chmod +x "$T/bin/runic-cloud-build"

  reset_logs() {
    rm -f "$T/rcb.log" "$T/sleeps" "$T/gcloud.log" "$T/where.log" "$T/usage.log" \
          "$T/build.count" "$T/where.count" "$T/out" "$T/err" "$T/where.seq"
    rm -rf "$T/active" && mkdir -p "$T/active"
  }

  run_cb() {
    local vars=()
    while [ $# -gt 0 ] && [[ $1 == *=* ]]; do vars+=("$1"); shift; done
    env -u RAVEL_CLOUD_LOCK_HELD -u RUNIC_BUILD_WHERE -u RUNIC_CLOUD_NO_COPY \
      HOME="$T/home" XDG_CACHE_HOME="$T/cache" XDG_CONFIG_HOME="$T/config" TMPDIR="$T/tmp" \
      PATH="$T/bin:$PATH" RAVEL_CLOUD_LOCK="$T/cloud-build.lock" \
      RUNIC_CLOUD_CONFIG="$T/cloud-builder.env" RUNIC_CLOUD_ACTIVE="$T/active" \
      RUNIC_GCLOUD="$T/bin/gcloud" RUNIC_CLOUD_KEEP=1 RUNIC_CLOUD_PROJECT=ravel-routing-test \
      RUNIC_CLOUD_ZONE=nowhere RUNIC_CLOUD_VM=ravel-routing-vm RUNIC_CLOUD_USER=nobody \
      RUNIC_CLOUD_KEY="$T/fake-key" "${vars[@]}" timeout 30 "$cb" "$@"
  }

  line_count() { [ -f "$1" ] && wc -l < "$1" | tr -d ' ' || echo 0; }
  sleep_sum() { [ -f "$T/sleeps" ] && awk '{s+=$1} END {print s+0}' "$T/sleeps" || echo 0; }
  sleeps_flat() { [ -f "$T/sleeps" ] && tr '\n' ' ' < "$T/sleeps" | sed 's/ $//' || echo ""; }

  local rc

  # === 1. Explicit local routes & query-only routes =============================================
  reset_logs
  hold_lock || fails=$((fails + 1))
  (
    exec 9>"$T/parent-fd9"
    run_cb RUNIC_BUILD_WHERE=cloud RUNIC_CLOUD_NO_COPY=1 RUNIC_CLOUD_PROJECT="" \
      RUNIC_CLOUD_KEY="$T/missing-key" --local . ravel >"$T/out" 2>"$T/err"
  ); rc=$?
  release_holder
  check "explicit --local: exits 0 even with lock held, cloud env set, and missing config/key (got $rc)" [ "$rc" = 0 ]
  check "explicit --local: 1 build call" [ "$(line_count "$T/rcb.log")" = 1 ]
  check "explicit --local: 0 active VM users seen during build" grep -q "active=0 " "$T/rcb.log"
  check "explicit --local: inherited fd 9 closed inside child" grep -q "fd9=closed " "$T/rcb.log"
  check "explicit --local: 0 gcloud calls" [ "$(line_count "$T/gcloud.log")" = 0 ]
  check "explicit --local: 0 retries (0s sleep)" [ "$(sleep_sum)" = 0 ]

  reset_logs
  hold_lock || fails=$((fails + 1))
  run_cb RUNIC_CLOUD_PROJECT="" RUNIC_CLOUD_KEY="$T/missing-key" --local-ref .#ravel >"$T/out" 2>"$T/err"; rc=$?
  release_holder
  check "explicit --local-ref: exits 0 with lock held and missing config/key (got $rc)" [ "$rc" = 0 ]
  check "explicit --local-ref: 0 active VM users" grep -q "active=0 " "$T/rcb.log"
  check "explicit --local-ref: 0 gcloud calls" [ "$(line_count "$T/gcloud.log")" = 0 ]
  check "explicit --local-ref: 0 retries" [ "$(sleep_sum)" = 0 ]

  reset_logs
  run_cb FAKE_RC=69 --local . ravel >"$T/out" 2>"$T/err"; rc=$?
  check "explicit --local returning 69: returns 69 immediately (got $rc)" [ "$rc" = 69 ]
  check_all "explicit --local returning 69: 1 call, 0 retries" \
    [ "$(line_count "$T/rcb.log")" = 1 ] --and [ "$(sleep_sum)" = 0 ]

  reset_logs
  hold_lock || fails=$((fails + 1))
  run_cb FAKE_WHERE_LINE=$'pc\taway\taway' --where >"$T/out" 2>"$T/err"; rc=$?
  check "--where: exits 0 while lock held (got $rc)" [ "$rc" = 0 ]
  check "--where: prints helper output" grep -q $'^pc\taway\taway$' "$T/out"
  check_all "--where: leaves active dir empty and 0 gcloud calls" \
    [ -z "$(ls -A "$T/active")" ] --and [ "$(line_count "$T/gcloud.log")" = 0 ]
  run_cb --usage >"$T/out" 2>"$T/err"; rc=$?
  release_holder
  check "--usage: exits 0 while lock held (got $rc)" [ "$rc" = 0 ]
  check "--usage: prints usage output" grep -q "Google builder this month" "$T/out"

  reset_logs
  run_cb --help >"$T/out" 2>"$T/err"; rc=$?
  check "--help: exits 0 (got $rc)" [ "$rc" = 0 ]
  run_cb --cloud . >"$T/out" 2>"$T/err"; rc=$?
  check "--cloud missing attr: exits 2 before locking or registering (got $rc)" [ "$rc" = 2 ]
  check_all "--cloud missing attr: 0 calls and 0 active users" \
    [ "$(line_count "$T/rcb.log")" = 0 ] --and [ -z "$(ls -A "$T/active")" ]

  # === 2. Forced cloud & proved permanent unavailable / monthly limit outcomes ==================
  reset_logs
  run_cb RUNIC_CLOUD_KEY="$T/missing-key" --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check "missing SSH key (--cloud): exits 69 immediately (got $rc)" [ "$rc" = 69 ]
  check_all "missing SSH key (--cloud): 0 build calls, 0 gcloud calls, 0 sleeps" \
    [ "$(line_count "$T/rcb.log")" = 0 ] --and [ "$(line_count "$T/gcloud.log")" = 0 ] --and [ "$(sleep_sum)" = 0 ]

  reset_logs
  # shellcheck disable=SC2016 # literal dollar amounts in fake human reason
  run_cb FAKE_RC=69 FAKE_WHERE_LINE=$'pc\tthis month'\''s Google limit is used up ($102.00 of $100.00)'$'\tfallback' \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check "forced --cloud + monthly limit (pc/fallback): exits 69 (got $rc)" [ "$rc" = 69 ]
  check "forced --cloud + pc/fallback: 1 build call (0 retries, was 6)" [ "$(line_count "$T/rcb.log")" = 1 ]
  check "forced --cloud + pc/fallback: 0s retry sleep (was 930s)" [ "$(sleep_sum)" = 0 ]
  check "forced --cloud + pc/fallback: probed --where in forced-cloud mode" grep -q "mode=cloud" "$T/where.log"
  check "forced --cloud + pc/fallback: active marker cleaned up on exit" [ -z "$(ls -A "$T/active")" ]

  reset_logs
  run_cb RUNIC_BUILD_WHERE=cloud FAKE_RC=69 FAKE_WHERE_LINE=$'pc\tlimit reached\tfallback' \
    . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "RUNIC_BUILD_WHERE=cloud + pc/fallback: exits 69 with 0 retries / 0s sleep" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 1 ] --and [ "$(sleep_sum)" = 0 ]

  reset_logs
  run_cb RUNIC_CLOUD_NO_COPY=1 FAKE_RC=69 FAKE_WHERE_LINE=$'pc\tlimit reached\tfallback' \
    . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "RUNIC_CLOUD_NO_COPY=1 + pc/fallback: exits 69 with 0 retries / 0s sleep" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 1 ] --and [ "$(sleep_sum)" = 0 ]

  # Prove we check structured place/kind only, never human strings in why.
  reset_logs
  run_cb FAKE_RC=69 FAKE_WHERE_LINE=$'cloud\tthis month'\''s Google limit is used up'$'\tcloud' \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "human string mentioning limit with place=cloud/kind=cloud still retries all 5 times (930s)" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 6 ] --and [ "$(sleep_sum)" = 930 ]

  reset_logs
  run_cb FAKE_RC=69 FAKE_WHERE_LINE=$'pc\towner away\taway' \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "place=pc with kind=away (not fallback) does not stop retries" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 6 ] --and [ "$(sleep_sum)" = 930 ]

  reset_logs
  run_cb FAKE_RC=69 FAKE_WHERE_RC=2 FAKE_WHERE_LINE="" \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "helper without --where support falls back safely to full retries (930s)" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 6 ] --and [ "$(sleep_sum)" = 930 ]

  reset_logs
  run_cb FAKE_RC=69 FAKE_WHERE_LINE=$'pc\tbad\tfallback\textra' \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "malformed 4-column --where reply is ignored and retries safely" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 6 ] --and [ "$(sleep_sum)" = 930 ]

  # === 3. Genuine transient retries & recovery ==================================================
  reset_logs
  run_cb FAKE_RC_SEQ="69 69 0" FAKE_WHERE_LINE=$'cloud\tforced\tcloud' \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check "transient 69 recovering on 3rd attempt: exits 0 (got $rc)" [ "$rc" = 0 ]
  check "transient recovery: 3 calls (2 retries)" [ "$(line_count "$T/rcb.log")" = 3 ]
  check "transient recovery: exact backoff 30 60" [ "$(sleeps_flat)" = "30 60" ]
  check_all "transient recovery: active_users=1 during build and 0 after" \
    grep -q "call=1 active=1 " "$T/rcb.log" --and [ -z "$(ls -A "$T/active")" ]

  reset_logs
  run_cb FAKE_RC=69 FAKE_WHERE_LINE=$'cloud\tforced\tcloud' \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "persistent transient 69: exits 69 after 6 calls (5 retries)" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 6 ]
  check_all "persistent transient 69: exact backoff 30 60 120 240 480 (930s)" \
    [ "$(sleeps_flat)" = "30 60 120 240 480" ] --and [ "$(sleep_sum)" = 930 ]

  reset_logs
  printf 'cloud\tforced\tcloud\npc\tlimit reached mid-retry\tfallback\n' > "$T/where.seq"
  run_cb FAKE_RC=69 FAKE_WHERE_FILE="$T/where.seq" \
    --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "transient then pc/fallback mid-retry: stops at 2 calls / 1 retry (30s)" \
    [ "$rc" = 69 ] --and [ "$(line_count "$T/rcb.log")" = 2 ] --and [ "$(sleeps_flat)" = "30" ]

  # === 4. Terminal non-69 errors (never retried) ================================================
  local term_rc
  for term_rc in 1 2 28 75; do
    reset_logs
    run_cb FAKE_RC="$term_rc" --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
    check_all "terminal exit $term_rc: returns $term_rc immediately with 1 call and 0 retries" \
      [ "$rc" = "$term_rc" ] --and [ "$(line_count "$T/rcb.log")" = 1 ] --and [ "$(sleep_sum)" = 0 ]
  done

  # === 5. Auto-routing safety, registration-before-queueing & peer-safe release =================
  reset_logs
  hold_lock || fails=$((fails + 1))
  run_cb FAKE_WHERE_LINE=$'pc\towner away\taway' . ravel >"$T/out" 2>"$T/err" &
  local qpid=$! queued_active=0 _
  for _ in $(seq 1 100); do
    if grep -q "waiting for" "$T/err" 2>/dev/null; then
      [ -n "$(ls -A "$T/active" 2>/dev/null)" ] && queued_active=1
      break
    fi
    sleep 0.05
  done
  check_all "auto-routed build with pc/away still queues on lock and registers active user before lock" \
    [ "$queued_active" = 1 ] --and [ "$(line_count "$T/rcb.log")" = 0 ]
  release_holder
  wait "$qpid"; rc=$?
  check_all "auto-routed build completes after lock released and cleans up active marker" \
    [ "$rc" = 0 ] --and [ "$(line_count "$T/rcb.log")" = 1 ] --and [ -z "$(ls -A "$T/active")" ]

  # Peer-safe cloud_vm_release: never stop VM while another live PID is registered; stop when last.
  reset_logs
  sleep 300 &
  PEER=$!
  echo "other-job 123" > "$T/active/$PEER"
  echo "stale-job 123" > "$T/active/999999999"
  run_cb RUNIC_CLOUD_KEEP="" . ravel >"$T/out" 2>"$T/err"; rc=$?
  check "release with live peer: does NOT call gcloud instances stop" \
    not grep -q "instances stop" "$T/gcloud.log"
  check_all "release with live peer: prunes dead PID but keeps live peer" \
    [ ! -e "$T/active/999999999" ] --and [ -e "$T/active/$PEER" ]
  kill "$PEER" 2>/dev/null || true
  wait "$PEER" 2>/dev/null || true
  PEER=""
  rm -f "$T/gcloud.log"
  run_cb RUNIC_CLOUD_KEEP="" . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "release as last live user: prunes now-dead peer and calls gcloud instances stop" \
    grep -q "instances stop ravel-routing-vm" "$T/gcloud.log" --and [ -z "$(ls -A "$T/active")" ]

  # === 6. Active directory & config resolution without runic-paths on PATH ======================
  local mhome="$T/minimal-home" mcache="$T/minimal-cache" mcfg="$T/minimal-cfg"
  mkdir -p "$mhome/Runic/config" "$mcache/runic/cloud/active" "$mcfg"
  cat > "$mhome/Runic/config/cloud-builder.env" <<'EOF'
RUNIC_CLOUD_PROJECT=from-env-file
RUNIC_CLOUD_ZONE=zone-from-file
RUNIC_CLOUD_VM=vm-from-file
RUNIC_CLOUD_USER=user-from-file
EOF

  # Minimal PATH with neither runic-paths nor python3 (only core POSIX tools via symlinked dir).
  mkdir -p "$T/minbin"
  local cmd cpath
  for cmd in sh bash dirname basename readlink sed head cat ls rm mkdir stat date flock tr wc grep awk sleep; do
    cpath=$(command -v "$cmd" 2>/dev/null || true)
    [ -n "$cpath" ] && ln -sf "$cpath" "$T/minbin/$cmd"
  done

  local resolved_act
  # shellcheck disable=SC2016 # variables expand inside the child shell
  resolved_act=$(env -i HOME="$mhome" XDG_CACHE_HOME="$mcache" XDG_CONFIG_HOME="$mcfg" \
    TMPDIR="$T/tmp" PATH="$T/minbin" \
    bash -c '. "$1/scripts/lib/cloud-vm.sh"; cloud_vm_config; printf "%s|%s|%s" "$CLOUD_ACT" "$RUNIC_CLOUD_ACTIVE" "$CLOUD_VM"' _ "$root")
  check "minimal PATH (no runic-paths, no python3): resolves XDG runic/cloud/active and exports it" \
    [ "${resolved_act%%|*}" = "$mcache/runic/cloud/active" ]
  check "minimal PATH: exported RUNIC_CLOUD_ACTIVE matches CLOUD_ACT" \
    [ "$(printf '%s' "$resolved_act" | cut -d'|' -f2)" = "$mcache/runic/cloud/active" ]
  check "minimal PATH: loads cloud-builder.env from Runic/config without runic-paths" \
    [ "$(printf '%s' "$resolved_act" | cut -d'|' -f3)" = "vm-from-file" ]

  # Legacy cache dir fallback (runic-cloud/active when runic/cloud/active does not exist).
  local lcache="$T/legacy-cache"
  mkdir -p "$lcache/runic-cloud/active"
  # shellcheck disable=SC2016
  resolved_act=$(env -i HOME="$mhome" XDG_CACHE_HOME="$lcache" XDG_CONFIG_HOME="$mcfg" \
    TMPDIR="$T/tmp" PATH="$T/minbin" \
    bash -c '. "$1/scripts/lib/cloud-vm.sh"; cloud_vm_config; printf "%s" "$CLOUD_ACT"' _ "$root")
  check "minimal PATH: picks existing legacy runic-cloud/active over /tmp" \
    [ "$resolved_act" = "$lcache/runic-cloud/active" ]

  # Cross-worker parity: Worker A (has runic-paths) vs Worker B (no runic-paths, no python3).
  mkdir -p "$T/rpbin"
  cat > "$T/rpbin/runic-paths" <<EOF
#!/bin/sh
if [ "\$1" = cache ] && [ "\$2" = cloud/active ]; then
  printf '%s\n' "$mcache/runic/cloud/active"
  exit 0
fi
exit 1
EOF
  chmod +x "$T/rpbin/runic-paths"
  local act_with_rp act_without_rp
  # shellcheck disable=SC2016
  act_with_rp=$(env -i HOME="$mhome" XDG_CACHE_HOME="$mcache" XDG_CONFIG_HOME="$mcfg" \
    TMPDIR="$T/tmp" PATH="$T/rpbin:$T/minbin" \
    bash -c '. "$1/scripts/lib/cloud-vm.sh"; cloud_vm_config; printf "%s" "$CLOUD_ACT"' _ "$root")
  # shellcheck disable=SC2016
  act_without_rp=$(env -i HOME="$mhome" XDG_CACHE_HOME="$mcache" XDG_CONFIG_HOME="$mcfg" \
    TMPDIR="$T/tmp" PATH="$T/minbin" \
    bash -c '. "$1/scripts/lib/cloud-vm.sh"; cloud_vm_config; printf "%s" "$CLOUD_ACT"' _ "$root")
  check_all "cross-worker parity: worker with runic-paths and worker without agree on CLOUD_ACT" \
    [ "$act_with_rp" = "$act_without_rp" ] --and [ "$act_without_rp" = "$mcache/runic/cloud/active" ]

  # python3 + runic_paths.py next to runic-cloud-build (mirroring runic-cloud-build's runic_path).
  mkdir -p "$T/pytree/tools" "$T/pytree/scripts" "$T/pybin"
  printf '#!/bin/sh\nexit 0\n' > "$T/pytree/tools/runic-cloud-build"
  chmod +x "$T/pytree/tools/runic-cloud-build"
  : > "$T/pytree/scripts/runic_paths.py"
  cat > "$T/pybin/python3" <<EOF
#!/bin/sh
if [ "\$1" = "$T/pytree/scripts/runic_paths.py" ] && [ "\$2" = cache ] && [ "\$3" = cloud/active ]; then
  printf '%s\n' "$T/from-runic-paths-py"
  exit 0
fi
exit 1
EOF
  chmod +x "$T/pybin/python3"
  # shellcheck disable=SC2016
  resolved_act=$(env -i HOME="$mhome" XDG_CACHE_HOME="$mcache" XDG_CONFIG_HOME="$mcfg" \
    TMPDIR="$T/tmp" PATH="$T/pytree/tools:$T/pybin:$T/minbin" \
    bash -c '. "$1/scripts/lib/cloud-vm.sh"; cloud_vm_config; printf "%s" "$CLOUD_ACT"' _ "$root")
  check "runic_paths.py next to runic-cloud-build is invoked via python3 when runic-paths is absent" \
    [ "$resolved_act" = "$T/from-runic-paths-py" ]

  # RUNIC_PATHS_BIN override takes precedence.
  cat > "$T/custom-rp" <<EOF
#!/bin/sh
printf '%s\n' "$T/from-runic-paths-bin"
EOF
  chmod +x "$T/custom-rp"
  # shellcheck disable=SC2016
  resolved_act=$(env -i HOME="$mhome" XDG_CACHE_HOME="$mcache" XDG_CONFIG_HOME="$mcfg" \
    TMPDIR="$T/tmp" PATH="$T/minbin" RUNIC_PATHS_BIN="$T/custom-rp" \
    bash -c '. "$1/scripts/lib/cloud-vm.sh"; cloud_vm_config; printf "%s" "$CLOUD_ACT"' _ "$root")
  check "RUNIC_PATHS_BIN override takes precedence" [ "$resolved_act" = "$T/from-runic-paths-bin" ]

  # Child runic-cloud-build receives exported RUNIC_CLOUD_ACTIVE in a minimal-PATH worker.
  reset_logs
  ln -sf "$T/bin/runic-cloud-build" "$T/minbin/runic-cloud-build"
  ln -sf "$T/bin/gcloud" "$T/minbin/gcloud"
  env -i HOME="$mhome" XDG_CACHE_HOME="$mcache" XDG_CONFIG_HOME="$mcfg" TMPDIR="$T/tmp" \
    PATH="$T/minbin" RAVEL_CLOUD_LOCK="$T/cloud-build.lock" RUNIC_GCLOUD="$T/bin/gcloud" \
    RUNIC_CLOUD_KEEP=1 RUNIC_CLOUD_KEY="$T/fake-key" \
    "$cb" --cloud . ravel >"$T/out" 2>"$T/err"; rc=$?
  check_all "minimal-PATH cloud-build.sh succeeds using cloud-builder.env and exports RUNIC_CLOUD_ACTIVE" \
    [ "$rc" = 0 ] --and grep -q "act_dir=$mcache/runic/cloud/active " "$T/rcb.log"

  if [ "$fails" = 0 ]; then
    echo "cloud-build-routing: all checks passed"
  else
    echo "cloud-build-routing: $fails check(s) failed"
  fi
  [ "$fails" = 0 ]
}

main "$@"; exit $?
