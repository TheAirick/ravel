#!/usr/bin/env bash
# shellcheck disable=SC2015,SC2016 # `cond && pass || fail`: pass never fails; the cases expand on the "machine"
# Checks how scripts/cloud-test.sh follows a run on the other machine (RAV-406): every log line is shown once and in
# order, the exit code is the run's own, and neither a lost connection nor a missing or broken exit code ever counts as
# a pass. Offline, in seconds: the "machine" is a folder, ssh is a fake that can refuse, cut or hang a connection, and
# `sleep` is sped up. Never the real lock, VM or SSH key.
#   scripts/tests/cloud-test-follow.sh            # CLOUD_TEST=FILE tests another copy of cloud-test.sh
set -uo pipefail

ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
T=$(readlink -f "$(mktemp -d "${TMPDIR:-/tmp}/ravel-cloud-follow-test-XXXXXX")")
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$T"' EXIT
fails=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; fails=$((fails + 1)); }

unset RAVEL_CLOUD_LOCK_HELD
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid
export GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
R=$T/ravel
mkdir -p "$R/scripts/lib" "$R/scripts/tests" "$T/bin"
cp "${CLOUD_TEST:-$ROOT/scripts/cloud-test.sh}" "$R/scripts/cloud-test.sh"
cp "$ROOT"/scripts/lib/{cloud-vm.sh,test-steps.sh} "$R/scripts/lib/"
cp "$ROOT/scripts/tests/cloud-test-steps.sh" "$R/scripts/tests/"
# The same script with 2 seconds instead of 2 minutes of patience, for the hung connection.
sed 's/read -r -t 120 /read -r -t 2 /' "$R/scripts/cloud-test.sh" > "$R/scripts/cloud-test-short.sh"
chmod +x "$R"/scripts/cloud-test*.sh
git init -q -b main "$R" && git -C "$R" add -A && git -C "$R" commit -q -m one

REAL_SLEEP=$(command -v sleep)
export REAL_SLEEP
cat > "$T/bin/sleep" <<'EOS'
#!/usr/bin/env bash
[ -z "${LOCAL_SIDE:-}" ] || echo "$1" >> "$M/local-sleeps"
ms=$(($1 * 1000 / ${SCALE:-100}))
exec "$REAL_SLEEP" "$((ms / 1000)).$(printf %03d $((ms % 1000)))"
EOS
# The fake ssh: runs the command here, in the machine's folder $M. The runner that is sent is replaced by the case's
# $RUN. FAULTS has a word for each connection that follows the log: refuse, hang, a number (cut after that many bytes)
# or ok; the last word goes for all the later ones.
cat > "$T/bin/ssh" <<'EOS'
#!/usr/bin/env bash
while [ $# -gt 0 ]; do case "$1" in -o|-i) shift 2 ;; *) break ;; esac; done
shift # the host
[ ! -e /proc/$$/fd/9 ] || touch "$M/lock-leaked"
cd "$M" || exit 1
unset LOCAL_SIDE
export HOME=$M
case "$*" in
  *": > run.log"*) ;;
  *run.log*)
    echo $$ >> follows
    read -ra faults <<< "${FAULTS:-ok}"
    n=$(($(wc -l < follows) - 1))
    [ "$n" -lt "${#faults[@]}" ] || n=$((${#faults[@]} - 1))
    if [ -n "${WAIT_DONE:-}" ]; then
      until [ -s "$(echo ravel-cloud-test/runs/*/run.rc)" ] || [ -e tampered ]; do "$REAL_SLEEP" 0.02; done
      if [ -n "${TAMPER:-}" ] && [ ! -e tampered ]; then (cd ravel-cloud-test/runs/* && eval "$TAMPER"); touch tampered; fi
    fi
    case "${faults[$n]}" in
      ok) exec cat < <(exec bash -c "$*") ;;
      refuse) exit 255 ;;
      hang) exec "$REAL_SLEEP" 60 ;;
      *) exec head -c "${faults[$n]}" < <(exec bash -c "$*") ;;
    esac ;;
  "cat > "*run.sh) cat > /dev/null; printf '%s\n' "$RUN" > "${*#cat > }"; exit ;;
esac
exec bash -c "$*"
EOS
chmod +x "$T"/bin/*

# start NAME [ENV=VALUE...]: a cloud test in the background, on a machine (folder) and with a lock of its own.
declare -A PIDS
start() {
  local name=$1 script=cloud-test.sh; shift
  case "$1" in SCRIPT=*) script=${1#SCRIPT=}; shift ;; esac
  M=$T/m-$name
  mkdir -p "$M"
  env --default-signal=INT M="$M" LOCAL_SIDE=1 PATH="$T/bin:$PATH" HOME="$T/home" RAVEL_CLOUD_LOCK="$M/lock" \
    RUNIC_CLOUD_CONFIG=/dev/null RUNIC_CLOUD_ACTIVE="$T/active" RUNIC_CLOUD_KEEP=1 RUNIC_GCLOUD=/bin/false \
    RUNIC_CLOUD_KEY="$T/no-key" "$@" \
    timeout --foreground 60 "$R/scripts/$script" --host fake@machine --out "$M/table" > "$M/out" 2> "$M/err" &
  PIDS[$name]=$!
}
follows() { if [ -e "$M/follows" ]; then wc -l < "$M/follows"; else echo 0; fi; }
# expect NAME DESCRIPTION EXIT CONNECTIONS ["no-log"]: that run's exit code, the number of connections that followed its
# log ("" for any), and that exactly its log was shown and written to --out.
expect() {
  local rc log="" n
  M=$T/m-$1
  wait "${PIDS[$1]}"; rc=$?
  n=$(follows)
  [ "$rc" = "$3" ] || { fail "$2: exit $rc, want $3: $(tail -n 2 "$M/err")"; return; }
  [ -z "$4" ] || [ "$n" = "$4" ] || { fail "$2: $n connections, want $4"; return; }
  if [ "${5:-}" != no-log ]; then
    # The last line of the log may have no newline; it is shown with one.
    log=$(cat "$M"/ravel-cloud-test/runs/*/run.log)
    [ "$(cat "$M/out")" = "$log" ] || { fail "$2: not the log: $(diff <(echo "$log") "$M/out" | head -n 5)"; return; }
    [ "$(tail -n +2 "$M/table")" = "$(grep -v '^RAVEL_OUT=' <<< "$log")" ] || { fail "$2: --out is not the log"; return; }
  fi
  [ ! -e "$M/lock-leaked" ] || { fail "$2: a connection had the lock's descriptor"; return; }
  pass "$2 (exit $rc, $n connections)"
}

# ---- 1. runs that end by themselves --------------------------------------------------------------
start quick RUN='echo one; echo RAVEL_OUT=/nix/store/x; echo two'
start partial RUN='for i in 1 2 3 4 5 6; do printf "half $i"; sleep 3; echo " whole $i"; sleep 1; done; printf "no newline"; exit 1'
start odd RUN='printf "%s\n" R0 E . L "" "  two  spaces  " "back\\slash \$x *" @@RC@@0 "R0 "; exit 1'
start quiet RUN='echo start; sleep 1100; echo end'
start burst RUN='seq 1 400; sleep 5; seq 401 800; exit 3'
expect quick "a quick run is shown over one connection" 0 1
expect partial "lines written in halves, and a last line without a newline" 1 1
expect odd "log lines that look like an exit code don't end the run" 1 1
expect burst "long output is shown once and in order" 3 1

# ---- 2. lost connections -------------------------------------------------------------------------
start cuts FAULTS="0 1 2 3 5 8 13 21 34 55 89 144 0 1 7 60 ok" SCALE=500 \
  RUN='for i in $(seq 1 60); do echo "line $i of the log"; sleep 2; done; exit 1'
expect cuts "16 connections cut anywhere lose or repeat no line" 1 ""
# A finished run answers "La", "Lb", "", "R143 ": 13 bytes. Cut it before each of them.
for at in {0..12}; do
  start "cut$at" WAIT_DONE=1 FAULTS="$at ok" RUN='echo a; echo b; exit 143'
done
for at in {0..12}; do
  expect "cut$at" "the last answer cut after $at bytes is asked for again" 143 2
done
start back FAULTS="$(printf 'refuse %.0s' {1..20}) ok" \
  RUN='echo a; exit 1'
start hung SCRIPT=cloud-test-short.sh FAULTS="hang ok" RUN='echo a; exit 1'
start gone FAULTS="4 refuse" RUN='echo a; sleep 1500'
start never FAULTS=refuse RUN='echo a; sleep 1500'
expect hung "a connection that says nothing for too long is replaced" 1 2
expect back "20 refused connections in a row, then it answers" 1 21
for name in gone never; do
  M=$T/m-$name
  wait "${PIDS[$name]}"; rc=$?
  waits=$(grep -cx 15 "$M/local-sleeps")
  [ "$rc" = 71 ] && [ "$waits" -ge 20 ] && [ "$waits" -le 21 ] && grep -q "lost contact" "$M/err" \
    && pass "given up only after 5 minutes without contact ($name: exit 71, $waits waits of 15 seconds)" \
    || fail "$name: exit $rc, $(follows) connections, $waits waits of 15 seconds"
done
expect quiet "18 quiet minutes (sped up) take 2 connections of about 10 minutes" 0 2

# ---- 3. missing or broken results are never a pass ----------------------------------------------------
i=0
declare -A BAD=()
for bad in abc '0 0' '0\n0' '0 x' 256 -1 ' ' '1e0'; do
  i=$((i + 1)); BAD[$i]=$bad
  start "bad$i" WAIT_DONE=1 TAMPER="printf '%b\\n' '$bad' > run.rc" RUN='echo a'
done
start nolog WAIT_DONE=1 TAMPER='rm run.log' RUN='echo a'
start norc WAIT_DONE=1 TAMPER=': > run.rc' RUN='echo a'
for i in "${!BAD[@]}"; do expect "bad$i" "exit code file with '${BAD[$i]}'" 70 1; done
expect nolog "an exit code of 0 but no log" 71 21 no-log
"$REAL_SLEEP" 1
M=$T/m-norc
kill -0 "${PIDS[norc]}" 2>/dev/null && [ "$(cat "$M/out")" = a ] && pass "an empty exit code file: still waiting, not passed" \
  || fail "an empty exit code file ended the wait"

# ---- 4. interrupted here: the connection goes, the run there goes on ---------------------------------------
watchers() { # processes of $M's watching loop
  local p n=0
  while IFS= read -r p; do
    ! { tr '\0' ' ' < "${p%/cwd}/cmdline"; } 2>/dev/null | grep -q 'wc -l' || n=$((n + 1))
  done < <(find /proc/[0-9]*/cwd -maxdepth 0 -lname "$M/ravel-cloud-test/runs/*" 2>/dev/null)
  echo "$n"
}
for name in term:TERM:143 int:INT:130; do
  IFS=: read -r name sig want <<< "$name"
  start "$name" RUN='echo a; for i in $(seq 1 20); do sleep 10; done; echo done > finished'
  M=$T/m-$name
  for _ in $(seq 1 200); do [ "$(cat "$M/out")" != a ] || break; "$REAL_SLEEP" 0.05; done
  # The script itself, not the timeout around it.
  read -r script < "/proc/${PIDS[$name]}/task/${PIDS[$name]}/children"
  was=$(watchers)
  before=$(date +%s%N)
  kill "-$sig" "${script% }"
  wait "${PIDS[$name]}"; rc=$?
  ms=$((($(date +%s%N) - before) / 1000000))
  conn=$(tail -n 1 "$M/follows")
  "$REAL_SLEEP" 0.6 # the watching loop there notices at its next sign of life
  watch=$was-$(watchers)
  [ "$rc" = "$want" ] && [ "$ms" -lt 2000 ] && ! kill -0 "$conn" 2>/dev/null && [ "$watch" = 1-0 ] \
    && pass "$sig: exit $want at once, no connection or watcher left" || fail "$sig: exit $rc after $ms ms, connection $conn, watchers before-after: $watch"
  for _ in $(seq 1 100); do [ ! -s "$(echo "$M"/ravel-cloud-test/runs/*/finished)" ] || break; "$REAL_SLEEP" 0.05; done
  [ -s "$(echo "$M"/ravel-cloud-test/runs/*/finished)" ] && pass "$sig: the run there went on to its end" || fail "$sig: the run there was stopped"
done

[ "$fails" = 0 ] && echo "cloud-test-follow: all checks passed" || echo "cloud-test-follow: $fails check(s) failed"
[ "$fails" = 0 ]
