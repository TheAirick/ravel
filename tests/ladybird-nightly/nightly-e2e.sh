#!/usr/bin/env bash
# shellcheck disable=SC2015 # `cond && pass || fail`: pass never fails
# End-to-end test of scripts/ladybird-nightly.sh (RAV-59) with everything outside it faked: a fake
# Ladybird upstream (a local git repository), a fake pin updater, cloud-build.sh, cloud-test.sh and
# smoke, and a throwaway HOME, lock and VM-user directory. No network, no Nix builds, no cloud, and
# the real shared builder is never started or stopped (RUNIC_CLOUD_KEEP=1, a fake gcloud).
#
#   tests/ladybird-nightly/nightly-e2e.sh
#
# It runs the real main() of the nightly through every way a pass could be faked, and checks the
# verdict, the exit code, whether a branch was made, and what was cached:
#   a full run passes, holds the shared lock for every cloud step, and commits on main's tip;
#   cloud-test exiting 2/3/137/255 with no table, a missing row, PASS -> SKIP, a baseline that
#   didn't finish, a smoke that didn't run, --skip-tests/--skip-smoke/--no-baseline, a base that
#   isn't main's tip, main moving during the run, a rerun of a regressed pin, a busy builder with
#   --no-fallback, the own-VM daily cost cap, a --baseline-table of another commit, a failed build;
#   and a damaged cached baseline (tested again), the shared spend ledger (reserved before a VM,
#   settled after, worst case kept for a leftover, a damaged ledger refuses any VM), and a commit
#   that fails (its branch is deleted), every outcome of the Arch check, which must change nothing
#   but a line in the report, and a PC that can't copy the build back (RAV-393): the patch tests and both
#   smokes then run on a pretend builder, or the run says that it couldn't check. The own-VM path runs against the fake gcloud, which never
#   creates anything.
set -uo pipefail

SRC_ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/lbn-nightly-e2e-XXXXXX")
trap 'rm -rf "$T"' EXIT
fails=0
pass() { echo "ok   - $*"; }
fail() { echo "FAIL - $*"; fails=$((fails + 1)); }

export HOME="$T/home" GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
export GIT_AUTHOR_NAME=e2e GIT_AUTHOR_EMAIL=e2e@example.invalid GIT_COMMITTER_NAME=e2e GIT_COMMITTER_EMAIL=e2e@example.invalid
mkdir -p "$HOME" "$T/bin" "$T/src" "$T/active"
export RUNIC_CLOUD_ACTIVE="$T/active" RUNIC_CLOUD_KEEP=1 RUNIC_GCLOUD="$T/bin/gcloud" RUNIC_CLOUD_CONFIG=/dev/null
export RAVEL_CLOUD_LOCK="$T/cloud-build.lock" LBN_LOCK_WAIT=2
export RAVEL_SPOT_PROJECT=fake-project RAVEL_SPOT_ZONES=fake-zone
LEDGER="$HOME/.cache/ravel/spot-spend.tsv"
export LBN_CLOUD_BUILD="$T/bin/cloud-build" LBN_CLOUD_TEST="$T/bin/cloud-test" LBN_SMOKE="$T/bin/smoke"
export LBN_ARCH_CHECK="$T/bin/arch-check"
export LBN_UPDATE_PIN="$T/bin/update-pin" FAKE_SRC="$T/src" FAKE="$T"
unset RAVEL_CLOUD_LOCK_HELD LBN_DAILY_CAP

# ---- a fake Ladybird upstream: the current pin and one new commit --------------------------------
git init -q -b master "$T/upstream"
git -C "$T/upstream" commit -q --allow-empty -m "Meta: the current pin"
OLD=$(git -C "$T/upstream" rev-parse HEAD)
git -C "$T/upstream" commit -q --allow-empty -m "LibWeb: Fix a crash on deep pages"
NEW=$(git -C "$T/upstream" rev-parse HEAD)
export LBN_LADYBIRD_URL="file://$T/upstream"

# ---- a Ravel checkout with the nightly's scripts, pinned to OLD ----------------------------------
R="$T/ravel"
git init -q -b main "$R"
mkdir -p "$R/scripts/lib" "$R/pins/ladybird-patches" "$R/pins/patches"
cp "$SRC_ROOT/scripts/ladybird-nightly.sh" "$R/scripts/"
for f in ladybird-nightly.sh ladybird_nightly.py cloud-vm.sh spot-vm.sh test-steps.sh; do
  cp "$SRC_ROOT/scripts/lib/$f" "$R/scripts/lib/"
done
printf '{"rev": "%s", "commit_date": "2026-12-12T08:24:04Z"}\n' "$OLD" > "$R/pins/ladybird.json"
echo "queue" > "$R/pins/ladybird-patches/README.md"
git -C "$R" add -A && git -C "$R" commit -q -m "base one"
echo "two" > "$R/second.txt" && git -C "$R" add -A && git -C "$R" commit -q -m "base two"

# ---- fakes ---------------------------------------------------------------------------------------
cat > "$T/bin/gcloud" <<'EOF'
#!/usr/bin/env bash
echo "gcloud $*" >> "$FAKE/gcloud.log"
# FAKE_BUILDER=1: the shared builder starts and has an address.
if [ -n "${FAKE_BUILDER:-}" ]; then
  case "$*" in *"instances describe"*natIP*) echo 192.0.2.1; exit 0 ;; *"instances start"*) exit 0 ;; esac
fi
# FAKE_LEFTOVER=1: an instance with the run's label is still listed after the run.
if [ -n "${FAKE_LEFTOVER:-}" ] && [ "$1 $2 $3" = "compute instances list" ]; then
  echo "ravel-nightly-left us-west1-b RUNNING"; exit 0
fi
exit 1
EOF
cat > "$T/bin/update-pin" <<'EOF'
#!/usr/bin/env bash
while [ $# -gt 0 ]; do case "$1" in --root) root=$2; shift 2 ;; --rev) rev=$2; shift 2 ;; *) shift ;; esac; done
printf '{"rev": "%s", "commit_date": "2026-12-16T11:55:59Z"}\n' "$rev" > "$root/pins/ladybird.json"
echo "$FAKE_SRC"
EOF
# Every cloud step logs whether the shared lock is held (a fresh open can't take it) and whether
# the real cloud_vm_lock, run as a child, gets it from the inherited descriptor without waiting.
cat > "$T/bin/lockcheck" <<'EOF'
#!/usr/bin/env bash
state=free
flock -n "$RAVEL_CLOUD_LOCK" true || state=held
inh=no
timeout 5 bash -c '. "$1/scripts/lib/cloud-vm.sh"; cloud_vm_config; cloud_vm_lock' _ "$FAKE/ravel" 2>/dev/null && inh=yes
echo "$1 lock=$state inherited=$inh" >> "$FAKE/lock.log"
EOF
cat > "$T/bin/cloud-build" <<'EOF'
#!/usr/bin/env bash
"$FAKE/bin/lockcheck" "build-$2"
[ "${FAKE_BUILD_FAIL:-}" = "$2" ] && { echo "error: builder for $2 failed" >&2; exit 1; }
# FAKE_REFUSED=RC: built, but the copy back was refused: the paths named exist only on the fake builder
# (the fake ssh), and the exit code is the old runic-cloud-build's (0) or the new one's (65).
out=out real=out
[ -n "${FAKE_REFUSED:-}" ] && { out=refused real=builder-out; }
mkdir -p "$FAKE/$real/$2/bin"
[[ "$2" = ravel || "$2" = ravel-tests ]] && { printf '#!/bin/sh\n' > "$FAKE/$real/$2/bin/ravel-shell"; chmod +x "$FAKE/$real/$2/bin/ravel-shell"; }
echo "$FAKE/$out/$2"
exit "${FAKE_REFUSED:-0}"
EOF
cat > "$T/bin/cloud-test" <<'EOF'
#!/usr/bin/env bash
which=new label=worktree-x out=""
while [ $# -gt 0 ]; do
  case "$1" in
    --rev) which=base; label=$(git rev-parse --short "$2"); shift 2 ;;
    --out) out=$2; shift 2 ;;
    *) shift ;;
  esac
done
"$FAKE/bin/lockcheck" "test-$which"
echo "$which" >> "$FAKE/cloud-test-calls.log"
if [ "$which" = new ]; then table=${FAKE_NEW_TABLE:-$FAKE/t-base.md}; rc=${FAKE_NEW_RC:-1}
else table=${FAKE_BASE_TABLE:-$FAKE/t-base.md}; rc=${FAKE_BASE_RC:-1}
  o=out r=out
  [ -n "${FAKE_REFUSED:-}" ] && { o=refused r=builder-out; }
  mkdir -p "$FAKE/$r/ravel-base/bin"; printf '#!/bin/sh\n' > "$FAKE/$r/ravel-base/bin/ravel-shell"
  chmod +x "$FAKE/$r/ravel-base/bin/ravel-shell"; echo "RAVEL_OUT=$FAKE/$o/ravel-base"
fi
[ "$which" = new ] && [ -n "${FAKE_MOVE_MAIN:-}" ] && git -C "$FAKE/ravel" commit -q --allow-empty -m "someone merged"
[ "$table" != none ] && [ -n "$out" ] && { echo "Ravel cloud test of $label on fake, now"; cat "$table"; } > "$out"
exit "$rc"
EOF
cat > "$T/bin/smoke" <<'EOF'
#!/usr/bin/env bash
ravel="" out=""
while [ $# -gt 0 ]; do case "$1" in --ravel) ravel=$2; shift 2 ;; --out) out=$2; shift 2 ;; *) shift ;; esac; done
echo "$(basename "$ravel") on=${FAKE_ON:-pc} home=$HOME lock=$(flock -n "$RAVEL_CLOUD_LOCK" true && echo free || echo held)" >> "$FAKE/smoke.log"
[ -x "$ravel/bin/ravel-shell" ] || { echo "no ravel-shell" >&2; exit 2; }
case "$ravel" in *base*) table=${FAKE_SMOKE_BASE:-$FAKE/s-ok.md}; rc=${FAKE_SMOKE_BASE_RC:-0} ;;
                 *) table=${FAKE_SMOKE_NEW:-$FAKE/s-ok.md}; rc=${FAKE_SMOKE_NEW_RC:-0} ;; esac
[ "$table" != none ] && cp "$table" "$out"
exit "$rc"
EOF
cat > "$T/bin/arch-check" <<'EOF'
#!/usr/bin/env bash
"$FAKE/bin/lockcheck" arch-check
echo "$*" >> "$FAKE/arch-calls.log"
while [ $# -gt 0 ]; do case "$1" in --logs) logs=$2; shift 2 ;; *) shift ;; esac; done
rc=${FAKE_ARCH_RC:-0}
if [ "$rc" != 75 ]; then
  mkdir -p "$logs"; printf '%s\t%s\n' "$rc" "arch result $rc" > "$logs/result.txt"
  [ "$rc" != 10 ] || echo "shell/src/One.cpp:1:1: error: arch says no" > "$logs/errors.txt"
fi
exit "$rc"
EOF
# The builder: commands run here, with the refused builds in place only meanwhile. FAKE_SSH_LOST=PATTERN:
# the connection is lost when a command matches it.
mkdir "$T/ssh-bin"
cat > "$T/ssh-bin/ssh" <<'EOF'
#!/usr/bin/env bash
while [ $# -gt 0 ]; do case "$1" in -i|-o) shift 2 ;; *) break ;; esac; done
shift
[ -n "${FAKE_SSH_LOST:-}" ] && [[ "$*" == *$FAKE_SSH_LOST* ]] && exit 255
mkdir -p "$FAKE/builder-home"
[ -n "${FAKE_NOT_THERE:-}" ] || ln -sfn builder-out "$FAKE/refused"
cd "$FAKE/builder-home" && FAKE_ON=builder bash -c "$*"
rc=$?
rm -f "$FAKE/refused"
exit "$rc"
EOF
chmod +x "$T"/bin/* "$T/ssh-bin/ssh"

row() { printf '| %-34s | %-5s | %5ss | %s |\n' "$1" "$2" "$3" "${4:-x}"; }
{
  echo "| Step | Result | Time | Detail |"; echo "| --- | --- | --- | --- |"
  row "nix build .#ravel .#ravel-tests" PASS 600
  row "ravel-shell --smoke-test" PASS 20
  row "ravel-shell --verify-lifecycle" FAIL 90 "4b"
  row "ravel-shell --verify-reader" PASS 30
  row "cargo test --workspace" PASS 100
} > "$T/t-base.md"
grep -v -- '--verify-reader' "$T/t-base.md" > "$T/t-missing.md"
sed 's/^| ravel-shell --verify-reader \(.*\)| PASS  |/| ravel-shell --verify-reader \1| SKIP  |/' "$T/t-base.md" > "$T/t-skip.md"
sed 's/| FAIL  |/| PASS  |/' "$T/t-base.md" > "$T/t-allpass.md"
{
  echo "| Step | Result | Time | Detail |"; echo "| --- | --- | --- | --- |"
  row deep-dom-read-10000 PASS 2
  row site-read-example PASS 3
} > "$T/s-ok.md"

# nightly NAME [env...] -- [args...]: run it; sets OUT (stdout+stderr), LAST (the verdict line), RC.
n=0
nightly() {
  local name=$1; shift
  local envs=()
  while [ $# -gt 0 ] && [ "$1" != -- ]; do envs+=("$1"); shift; done
  [ "${1:-}" = -- ] && shift
  n=$((n + 1))
  rm -f "$T/lock.log" "$T/cloud-test-calls.log" "$T/arch-calls.log" "$T/smoke.log" "$T/patch-tests.log"
  OUT=$(env "${envs[@]}" "$R/scripts/ladybird-nightly.sh" --date "${RUN_DATE:-2030-01-$(printf %02d "$n")}" \
          --state-dir "$T/state-${STATE_NAME:-$name}" "$@" 2>&1)
  RC=$?
  LAST=$(printf '%s\n' "$OUT" | grep '^ladybird-nightly: verdict=' | tail -n1)
}
expect() { # description verdict exit branch(yes|no)
  local d=$1 v=$2 e=$3 b=$4 ok=1
  [[ "$LAST" == *"verdict=$v exit=$e "* ]] && [ "$RC" = "$e" ] || ok=0
  if [ "$b" = no ]; then [[ "$LAST" == *"branch=- "* ]] || ok=0; else [[ "$LAST" != *"branch=- "* ]] || ok=0; fi
  if [ "$ok" = 1 ]; then pass "$d"; else fail "$d (rc $RC; $LAST)"; printf '%s\n' "$OUT" | tail -n 12 | sed 's/^/      /'; fi
}
MAIN=$(git -C "$R" rev-parse main)

# ---- 1. a full run passes, on main's tip, with the shared lock held throughout --------------------
nightly full
expect "a complete run passes and makes a branch" pass 0 yes
[[ "$LAST" == *"base=$MAIN "* ]] && pass "the verdict line names the main commit it tested" || fail "no base=$MAIN in: $LAST"
[ "$(git -C "$R" rev-parse "ladybird-nightly/2030-01-01^")" = "$MAIN" ] \
  && pass "the bump branch is main's tip plus one commit (fast-forward only)" || fail "the branch is not on main's tip"
git -C "$R" show "ladybird-nightly/2030-01-01:pins/ladybird.json" | grep -q "$NEW" \
  && pass "the commit moves the pin" || fail "the pin was not moved"
[ "$(grep -c 'lock=held inherited=yes' "$T/lock.log")" = 6 ] && ! grep -q 'lock=free' "$T/lock.log" \
  && pass "all 3 builds, both cloud tests and the Arch check ran with the shared lock held, and could use it" \
  || { fail "the lock was not held for every cloud step"; sed 's/^/      /' "$T/lock.log"; }
flock -n "$RAVEL_CLOUD_LOCK" true && pass "the lock is free again after the run" || fail "the lock is still held"
[ -z "$(ls -A "$T/active")" ] && pass "the run no longer counts as a VM user" || fail "VM user files left: $(ls "$T/active")"
[ -n "$(find "$T/state-full/baselines" -name '*-smoke.md.sha256')" ] \
  && [ -n "$(find "$T/state-full/baselines" -name '*.md.sha256' ! -name '*-smoke*')" ] \
  && pass "the baseline table and baseline smoke are cached, with checksums" || fail "baselines not cached"
grep -q -P "^$NEW\t$MAIN\tpass\t" "$T/state-full/history.tsv" && pass "the run is in the history" || fail "no history line"

# ---- 1b. a damaged cached baseline is tested again -------------------------------------------------
cached=$(find "$T/state-full/baselines" -name '*.md' ! -name '*-smoke*')
head -n 4 "$cached" > "$cached.cut" && mv "$cached.cut" "$cached"
STATE_NAME=full nightly full-again
expect "(setup) a second full run" pass 0 yes
grep -qx base "$T/cloud-test-calls.log" && pass "a cut-short cached baseline is not used: the current pin is tested again" \
  || fail "the damaged cached baseline was used"
grep -q 'cached baseline was damaged' "$T"/state-full/runs/*/report.md && pass "the report says the cached baseline was damaged" \
  || fail "no note about the damaged baseline"
[ "$(grep -c '| PASS\|| FAIL' "$cached")" -ge 5 ] && pass "the baseline cache holds the full table again" || fail "the cache was not rewritten"

# ---- 2. cloud-test exits without a table ---------------------------------------------------------
for rc in 2 3 137 255; do
  nightly "notable-$rc" FAKE_NEW_RC=$rc FAKE_NEW_TABLE=none
  expect "cloud-test exit $rc with no table is infra-error" infra-error 12 no
done
nightly "rc3-table" FAKE_NEW_RC=3
expect "cloud-test exit 3 with a table is still infra-error" infra-error 12 no
nightly "rc0-failing" FAKE_NEW_RC=0
expect "cloud-test exit 0 with a failing row is infra-error" infra-error 12 no

# ---- 3. rows ---------------------------------------------------------------------------------------
nightly missing FAKE_NEW_TABLE="$T/t-missing.md"
expect "a step missing from the new table is tests-regressed" tests-regressed 11 no
nightly skip FAKE_NEW_TABLE="$T/t-skip.md"
expect "a step that passed and is now skipped is tests-regressed" tests-regressed 11 no

# ---- 4. the baseline -------------------------------------------------------------------------------
nightly basefail FAKE_BASE_RC=137 FAKE_BASE_TABLE=none
expect "a baseline cloud test that died is infra-error" infra-error 12 no
nightly basefail2 FAKE_BASE_RC=255
expect "a baseline cloud test with exit 255 is infra-error" infra-error 12 no
[ -z "$(find "$T"/state-basefail* -path '*/baselines/*.md' ! -name '*-smoke*.md')" ] \
  && pass "a baseline that didn't finish is not cached" || fail "a broken baseline was cached"
nightly nobase FAKE_NEW_RC=0 FAKE_NEW_TABLE="$T/t-allpass.md" -- --no-baseline
expect "--no-baseline is incomplete, never pass" incomplete 13 no
printf 'Ravel cloud test of %s on fake\n' "$(git -C "$R" rev-parse --short main~1)" > "$T/other-base.md"
cat "$T/t-base.md" >> "$T/other-base.md"
nightly wrongtable -- --baseline-table "$T/other-base.md"
[ "$RC" = 2 ] && pass "a --baseline-table of another commit is refused" || fail "--baseline-table of another commit: rc $RC"

# ---- 5. skipping on purpose --------------------------------------------------------------------------
nightly skiptests -- --skip-tests
expect "--skip-tests is incomplete and commits nothing" incomplete 13 no
[ ! -s "$T/cloud-test-calls.log" ] && pass "--skip-tests runs no cloud test" || fail "--skip-tests ran a cloud test"
nightly skipsmoke -- --skip-smoke
expect "--skip-smoke is incomplete" incomplete 13 no
nightly nosites -- --no-sites
expect "--no-sites is incomplete" incomplete 13 no

# ---- 6. the smoke --------------------------------------------------------------------------------------
nightly nosmoke FAKE_SMOKE_NEW=none FAKE_SMOKE_NEW_RC=2
expect "a smoke that couldn't run (no table, exit 2) is infra-error" infra-error 12 no
printf '| Step | Result | Time | Detail |\n| --- | --- | --- | --- |\n| deep-dom-read-10000 | CRASH | 2s | x |\n| site-read-example | PASS | 3s | ok |\n' > "$T/s-crash.md"
nightly smokecrash FAKE_SMOKE_NEW="$T/s-crash.md" FAKE_SMOKE_NEW_RC=1
expect "a smoke case that now crashes is tests-regressed" tests-regressed 11 no

# ---- 7. main ---------------------------------------------------------------------------------------------
nightly offmain -- --base main~1
expect "a base that isn't main's tip is incomplete (nothing to merge)" incomplete 13 no
nightly moved FAKE_MOVE_MAIN=1
expect "main moving during the run is infra-error, no branch" infra-error 12 no
printf '%s\n' "$OUT" | grep -q 'main moved from' && pass "the reason says main moved" || fail "no 'main moved' reason"
MAIN=$(git -C "$R" rev-parse main)

# ---- 8. a regressed pin is not tried again until --rerun --------------------------------------------------
STATE_NAME=again nightly again1 FAKE_NEW_TABLE="$T/t-missing.md"
expect "(setup) the pin regresses" tests-regressed 11 no
STATE_NAME=again nightly again2
expect "running the regressed pin again is refused" tests-regressed 11 no
[ ! -s "$T/cloud-test-calls.log" ] && pass "the refused rerun runs no cloud test" || fail "the refused rerun ran cloud tests"
STATE_NAME=again nightly again3 -- --rerun
expect "--rerun tests it again" pass 0 yes
grep -q 'Attempt 2 for this pin and base; earlier: tests-regressed' "$T"/state-again/runs/*/report.md \
  && pass "the report counts the attempts and names the earlier verdict" || fail "attempt count missing from the report"

# ---- 9. a busy shared builder ------------------------------------------------------------------------------
# Held here, on fd 7 of this shell (no child process to outlive the hold).
exec 7>"$RAVEL_CLOUD_LOCK"
flock 7
nightly busy -- --no-fallback
expect "a busy builder with --no-fallback is infra-error" infra-error 12 no
# The own-VM fallback, against the fake gcloud: the create fails, so nothing runs or costs.
rm -f "$T/gcloud.log" "$LEDGER"
nightly fallback
expect "(setup) a fallback whose VM can't be created is infra-error" infra-error 12 no
grep -q 'instances create' "$T/gcloud.log" && pass "(setup) the fallback tried to create a VM (fake gcloud)" || fail "no create attempt"
[ "$(grep -c . "$LEDGER")" = 1 ] && grep -q -P "\tspent\t-\t0\t0\.00$" "$LEDGER" \
  && pass "the reservation made before the create is replaced: no VM, no cost" || { fail "ledger after a failed create"; cat "$LEDGER"; }
nightly leftover FAKE_LEFTOVER=1
expect "(setup) a failed create that leaves an instance behind" infra-error 12 no
grep -q -P "\tleftover\t.*\t0\.95$" "$LEDGER" && pass "a VM left behind keeps its worst case in the ledger" \
  || { fail "the leftover's worst case is not recorded"; cat "$LEDGER"; }
rm -f "$T/gcloud.log"
STATE_NAME=other-state nightly cap
expect "falling back to an own VM over the daily cost cap is infra-error" infra-error 12 no
printf '%s\n' "$OUT" | grep -q 'daily cap' && pass "the reason names the daily cap (one ledger, whatever --state-dir)" || fail "no 'daily cap' reason"
! grep -q 'instances create' "$T/gcloud.log" 2>/dev/null && pass "no VM was created over the cap" || fail "a VM was created over the cap"
# A reservation from a run that died before settling still counts.
printf '%s\tdead-run\treserved\tt2d-standard-16\t135\t0.95\n' "$(date +%F)" > "$LEDGER"
nightly dead
expect "a dead run's reservation counts against the cap" infra-error 12 no
printf '%s\n' "$OUT" | grep -q 'daily cap' && pass "(the reason names the cap)" || fail "a dead run's reservation was ignored"
printf 'this is not a ledger line\n' > "$LEDGER"
rm -f "$T/gcloud.log"
nightly badledger
expect "a damaged spend ledger refuses any VM (fail closed)" infra-error 12 no
printf '%s\n' "$OUT" | grep -q "doesn't parse" && pass "the reason quotes the bad ledger line" || fail "no ledger reason"
! grep -q 'instances create' "$T/gcloud.log" 2>/dev/null && pass "no VM was created with a damaged ledger" || fail "a VM was created with a damaged ledger"
exec 7>&-
flock -n "$RAVEL_CLOUD_LOCK" true && pass "(setup) the lock is free again" || fail "the lock is still held"

# ---- 9b. a commit that fails leaves no branch behind --------------------------------------------------------
# shellcheck disable=SC2016 # expanded by the hook
printf '#!/bin/sh\n[ -z "$FAKE_COMMIT_FAIL" ]\n' > "$R/.git/hooks/pre-commit"
chmod +x "$R/.git/hooks/pre-commit"
RUN_DATE=2030-02-01 nightly commitfail FAKE_COMMIT_FAIL=1
expect "a commit that fails is infra-error" infra-error 12 no
! git -C "$R" show-ref --verify --quiet refs/heads/ladybird-nightly/2030-02-01 \
  && pass "the branch of a failed commit is deleted" || fail "ladybird-nightly/2030-02-01 was left behind"
RUN_DATE=2030-02-01 STATE_NAME=commitfail nightly commitfail-again -- --rerun
expect "the same day's next run can commit" pass 0 yes
rm -f "$R/.git/hooks/pre-commit"

# ---- 10. a build that fails ----------------------------------------------------------------------------------
nightly buildfail FAKE_BUILD_FAIL=ravel
expect "a failing build of .#ravel is build-broke" build-broke 10 no
grep -q 'error: builder for ravel failed' "$T"/state-buildfail/runs/*/report.md \
  && pass "the build-broke report includes the build error line" || fail "build error line missing from report"
# ---- 11. the Arch check is a line in the report, whatever it says ------------------------------------------------
arch_line() { # NAME TEXT DESCRIPTION
  grep -h '^Arch Linux: ' "$T/state-$1"/runs/*/report.md | grep -qF -- "$2" && pass "$3" \
    || fail "$3: $(grep -h '^Arch Linux: ' "$T/state-$1"/runs/*/report.md)"
}
arch_line full "arch result 0 (with the new pin)" "a passing run's report has the Arch line"
grep -q -- "--rev $MAIN " "$T/arch-calls.log" && pass "when the new pin doesn't build, the current pin is checked on Arch" \
  || fail "after a failed build the check was called with: $(cat "$T/arch-calls.log" 2>/dev/null)"
arch_line buildfail "with the current pin, as the new one doesn't build" "and the report says so"
for rc in 10 12 75 137; do
  nightly "arch$rc" FAKE_ARCH_RC=$rc
  expect "an Arch check that exits $rc changes nothing: pass, with a branch" pass 0 yes
done
arch_line arch10 '**Warning: arch result 10** (with the new pin). First of 1 error line(s): `shell/src/One.cpp:1:1: error: arch says no`' \
  "Ravel not compiling on Arch is a warning that names the error"
arch_line arch12 "not checked (with the new pin): arch result 12" "a machine problem is \"not checked\", not a warning"
arch_line arch75 "not checked (with the new pin): the check ended with exit 75" "so is a check that left nothing behind"
nightly archregress FAKE_ARCH_RC=0 FAKE_NEW_TABLE="$T/t-missing.md"
expect "a good Arch check doesn't make a regression better" tests-regressed 11 no
nightly archbroke FAKE_ARCH_RC=10 FAKE_BUILD_FAIL=ladybird-engine
expect "a build that fails stays build-broke with a bad Arch check" build-broke 10 no
nightly archnone LBN_ARCH_CHECK="$T/no-such-script"
expect "a Ravel without the check script passes as before" pass 0 yes

# ---- 12. a PC that can't copy the build back (RAV-393) --------------------------------------------------------------
# The queue gets a patch that no longer applies. Its test passes with FAKE/bug-gone, and says where it ran.
cp "$SRC_ROOT/scripts/lib/ladybird-builder-checks.sh" "$R/scripts/lib/"
cp "$T/bin/smoke" "$R/scripts/ladybird-smoke.sh" # sent to the builder from the checkout
mkdir -p "$R/tests/ladybird-regressions/fake"
cat > "$R/tests/ladybird-regressions/fake/run.sh" <<EOF
#!/usr/bin/env bash
echo "ravel=\$RAVEL_OUT home=\$HOME" >> $T/patch-tests.log
[[ "\$RAVEL_TESTS_OUT" = */ravel-tests && -x "\$RAVEL_TESTS_OUT/bin/ravel-shell" ]] || exit 77
[ -x "\$RAVEL_OUT/bin/ravel-shell" ] && [ -d "\$LADYBIRD_OUT" ] || exit 77
[ -e $T/bug-gone ]
EOF
chmod +x "$R/tests/ladybird-regressions/fake/run.sh"
cat > "$R/pins/ladybird-patches/0001-fake.patch" <<EOF
Why: fake.
Test: tests/ladybird-regressions/fake/run.sh
Drop-when: never.

diff --git a/none.cpp b/none.cpp
--- a/none.cpp
+++ b/none.cpp
@@ -1 +1 @@
-old
+new
EOF
git -C "$R" add -A && git -C "$R" commit -q -m "a queue, and what the builder needs"
REFUSED=(PATH="$T/ssh-bin:$PATH" FAKE_BUILDER=1 RUNIC_CLOUD_PROJECT=p RUNIC_CLOUD_ZONE=z RUNIC_CLOUD_VM=v RUNIC_CLOUD_USER=u)
report() { cat "$T/state-$1"/runs/*/report.md; }
nothing_left() { ! grep -qs "$T" /tmp/lbn-??????/patches/0001-fake.patch; }

touch "$T/bug-gone"
nightly here
expect "(setup) with the build on this PC, the patch's test passes and it is dropped" pass 0 yes
grep -q "ravel=$T/out/ravel " "$T/patch-tests.log" && [ "$(grep -c 'on=pc .* lock=free' "$T/smoke.log")" = 2 ] \
  && pass "both smokes ran here, with the builder's lock given back" || { fail "where it ran"; cat "$T/patch-tests.log" "$T/smoke.log"; }

for rc in 0 65; do
  nightly "refused$rc" "${REFUSED[@]}" FAKE_REFUSED=$rc
  expect "a refused copy (runic-cloud-build exit $rc): checked on the builder, and passes" pass 0 yes
  grep -q "ravel=$T/refused/ravel home=/tmp/" "$T/patch-tests.log" && pass "the patch's test ran there on the exact build, in a throwaway HOME" \
    || { fail "patch test"; cat "$T/patch-tests.log"; }
  [ "$(grep -c '^ravel\(-base\)\? on=builder home=/tmp/lbn-....../home lock=held' "$T/smoke.log")" = 2 ] && [ "$(grep -c . "$T/smoke.log")" = 2 ] \
    && pass "so did both pins' smokes, with the lock held" || { fail "smokes"; cat "$T/smoke.log"; }
  branch="ladybird-nightly/2030-01-$(printf %02d "$n")"
  git -C "$R" show "$branch:pins/ladybird.json" >/dev/null && ! git -C "$R" show "$branch:pins/ladybird-patches/0001-fake.patch" >/dev/null 2>&1 \
    && pass "the patch is dropped in the bump" || fail "the patch is still there"
done
[ -n "$(find "$T/state-refused0/baselines" -name '*-smoke-builder.md')" ] && [ -z "$(find "$T/state-refused0/baselines" -name '*-smoke.md')" ] \
  && pass "a smoke from the builder is cached apart from this PC's" || fail "smoke cache: $(ls "$T/state-refused0/baselines")"
report refused0 | grep -q 'use the one on the builder' && pass "the report says where they ran" || fail "no note in the report"
flock -n "$RAVEL_CLOUD_LOCK" true && [ -z "$(ls -A "$T/active")" ] && nothing_left \
  && pass "lock, VM user file and the directory on the builder are gone" || fail "something was left behind"
STATE_NAME=refused0 nightly refusedcached "${REFUSED[@]}" FAKE_REFUSED=0
expect "with the current pin's results from an earlier run" pass 0 yes
[ "$(cut -d' ' -f1 "$T/smoke.log")" = ravel ] && report refused0 | grep -q "current pin's smoke from an earlier run" \
  && pass "only the new pin's smoke runs, compared with the builder's cached one" || { fail "cached smoke"; cat "$T/smoke.log"; }
nightly refusedregress "${REFUSED[@]}" FAKE_REFUSED=0 FAKE_SMOKE_NEW="$T/s-crash.md" FAKE_SMOKE_NEW_RC=1
expect "a smoke that crashes on the builder is tests-regressed" tests-regressed 11 no
nightly refusedtests "${REFUSED[@]}" FAKE_REFUSED=0 FAKE_NEW_TABLE="$T/t-missing.md"
expect "a cloud-test regression is one there too" tests-regressed 11 no
nightly refusednosmoke "${REFUSED[@]}" FAKE_REFUSED=0 FAKE_SMOKE_NEW=none FAKE_SMOKE_NEW_RC=2
expect "a smoke that couldn't run its cases there is infra-error" infra-error 12 no
nightly refusedbuildfail "${REFUSED[@]}" FAKE_REFUSED=0 FAKE_BUILD_FAIL=ravel
expect "a build that really fails stays build-broke" build-broke 10 no

rm "$T/bug-gone"
nightly refusedbug "${REFUSED[@]}" FAKE_REFUSED=0
expect "a patch whose bug is still there on the builder is build-broke" build-broke 10 no
report refusedbug | grep -q '| conflict | .* | \*\*stop\*\*: .*still' && pass "with its test's result in the report" || { fail "queue row"; report refusedbug | grep 0001-; }
touch "$T/bug-gone"

never_checked() { # NAME: nothing was tested, dropped or blamed on the engine
  [ ! -e "$T/patch-tests.log" ] && [ ! -e "$T/smoke.log" ] && [ ! -e "$T/cloud-test-calls.log" ] && [ ! -e "$T/arch-calls.log" ] \
    && report "$1" | grep -q '| \*\*pending\*\*' && nothing_left && pass "nothing was tested without a build, and no patch dropped" \
    || { fail "$1: something ran, or was decided"; report "$1" | grep 0001-; }
}
nightly notthere "${REFUSED[@]}" FAKE_REFUSED=0 FAKE_NOT_THERE=1
expect "a build that is on neither machine is infra-error" infra-error 12 no
never_checked notthere
report notthere | grep -q 'neither on this PC nor on the builder' && pass "the reason says so" || fail "no reason"
nightly lostsend "${REFUSED[@]}" FAKE_REFUSED=65 FAKE_SSH_LOST=/src
expect "a builder that can't be sent the checks is infra-error" infra-error 12 no
never_checked lostsend
nightly lostpatch "${REFUSED[@]}" FAKE_REFUSED=0 FAKE_SSH_LOST=' patches '
expect "a connection lost during the patch tests is infra-error" infra-error 12 no
never_checked lostpatch
nightly lostsmoke "${REFUSED[@]}" FAKE_REFUSED=0 FAKE_SSH_LOST=' smoke-base '
expect "a connection lost during the current pin's smoke is infra-error" infra-error 12 no

echo
if [ "$fails" = 0 ]; then echo "nightly-e2e: all checks passed"; else echo "nightly-e2e: $fails check(s) failed"; fi
[ "$fails" = 0 ]
