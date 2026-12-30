#!/usr/bin/env bash
# One Ladybird bump, start to finish (RAV-59): newest upstream master -> pin -> patch queue -> cloud
# build -> full cloud test -> smoke -> report -> a commit on ladybird-nightly/<date> when it passes.
#
# Usage:
#   scripts/ladybird-nightly.sh [options]
#   scripts/ladybird-nightly.sh --check-patches --source DIR [--patch-dir DIR] [--ravel P] [--engine P]
#
# Options:
#   --rev REV              Ladybird commit or branch to bump to (default: newest master)
#   --date YYYY-MM-DD      date in the branch, report and fragment names (default: today)
#   --main-ref REF         the branch a passing bump is merged into (default: main)
#   --base REF             Ravel commit the bump goes on top of (default: --main-ref). A base that
#                          isn't that branch's tip gives at best "incomplete": nothing to merge
#   --highlights FILE      3 to 6 plain-English engine highlights, one per line, for the report and
#                          the release-notes fragment (default: counted per area)
#   --baseline-table FILE  the current pin's cloud-test table (scripts/cloud-test.sh --rev <base>
#                          --out) instead of testing it again; its header must name the base commit.
#                          A table for the same pin and base from an earlier run is reused anyway
#   --rerun                test a pin again that already regressed on this base (the report counts
#                          the attempts); without it such a run stops at once with tests-regressed
#   --no-baseline, --skip-tests, --skip-smoke, --no-sites
#                          leave out the current pin's cloud test, every cloud test, the smoke, or
#                          the smoke's real sites: for trying things out. The verdict is then at best
#                          "incomplete" (exit 13), never "pass", and nothing is committed
#   --chaos-dir DIR        the RAV-57 chaos harness for the smoke (default: the base's scripts/chaos)
#   --state-dir DIR        work, runs, baselines and history (default: ~/.cache/ravel/ladybird-nightly);
#                          own-VM spending is always in ~/.cache/ravel/spot-spend.tsv
#   --keep-worktree        keep the scratch checkout of the run
#   --dry-run              resolve, update the pin and check the patch queue; build nothing
#
# Where it builds and tests: on the shared cloud builder, holding ~/.cache/ravel/cloud-build.lock
# for all its cloud steps (it waits its turn like every other Ravel build). If the lock isn't free
# within --lock-wait minutes, it uses a throwaway GCP Spot VM of its own instead, within a daily
# cost cap:
#   --lock-wait MIN        how long to wait for the shared builder (default 45)
#   --no-fallback          never use an own VM: a busy shared builder is infra-error
#   --own-vm               use an own Spot VM straight away (scripts/lib/spot-vm.sh): no lock, no
#                          queue; ephemeral SSH key, deleted when the run ends or at --vm-duration
#   --daily-cap DOLLARS    own-VM spending per day (default 1.00, or LBN_DAILY_CAP): a run whose VM
#                          could take today's estimated spend over it doesn't start one (infra-error).
#                          Each VM's worst case is reserved in ~/.cache/ravel/spot-spend.tsv before it
#                          is created and replaced by its cost after; a ledger line that doesn't
#                          parse stops any VM being created
#   --vm-machine TYPES     machine types for the own VM, tried in order (default
#                          t2d-standard-16,t2d-standard-8: the 8-CPU one when the project's
#                          32-CPU quota can't fit 16 more)
#   --vm-duration D        hard limit for the own VM, GCP --max-run-duration (default 135m, at most 180m)
#   --vm-disk GB           boot disk for the own VM (default 120)
#
#   --check-patches        only classify pins/ladybird-patches against the source tree --source
#                          (with pins/patches/*.patch applied first, as flake.nix does; or each
#                          --first-patch FILE), run the regression tests of patches that don't apply
#                          (against --ravel / --engine, exported as RAVEL_OUT / LADYBIRD_OUT), and
#                          print the decisions; --apply-drops (needs --ravel and --engine) also
#                          deletes the dropped patch files. Exit 0, or 10 if a patch stops the run.
#
# Steps: resolve the commit (a treeless mirror in the state dir has the log) -> scratch git worktree
# of --base -> scripts/update-ladybird-pin.sh -> patch queue (scripts/lib/ladybird-nightly.sh) ->
# scripts/cloud-build.sh of .#ladybird-engine, .#ravel, .#ravel-tests (each GC-rooted on the builder
# and here, under ~/.cache/ravel/gc-roots/ladybird-nightly-<date>-*, the newest 7 dates kept) ->
# patch regression tests -> scripts/cloud-test.sh --worktree (and the same on --base for the
# baseline, with --copy-back) -> scripts/arch-early-check.sh -> scripts/ladybird-smoke.sh on both
# builds -> report. The patch tests and the smoke run here; when this PC can't copy the build back (it only
# takes signed packages, say), they run on the shared builder instead, both smokes there, under the same lock.
#
# scripts/arch-early-check.sh (RAV-347: does Ravel still compile on today's Arch Linux?) is one line in
# the report. It never changes the verdict or the exit code, whatever comes out of it. It runs on the new
# pin; when the new pin doesn't build, on the current one, if that engine is on the machine.
#
# A pass needs all of it: both builds, a cloud-test table of the new pin that agrees with its exit
# code, the current pin's table, every step that passed there still passing (a missing row or
# PASS -> SKIP is a regression), the smoke with no blocking case, every left-out patch dropped, and
# --main-ref still at the base it tested. The run records that base (base= in the last line), and
# the bump branch is that commit plus one, so it merges fast-forward only.
#
# Output: docs/investigations/ladybird-nightly/<date>.md and .json and
# changes/unreleased/ladybird-<date>.md (kind: engine), committed on ladybird-nightly/<date> only
# when the run passes; a copy of the report always stays in the run directory. Never pushes.
# The last line is the verdict, for automation:
#   ladybird-nightly: verdict=<v> exit=<n> branch=<b|-> base=<sha> report=<path>
# Merge only when exit=0 and branch is not "-": `git merge --ff-only <branch>` on --main-ref.
# Exit codes:
#   0   pass (or up-to-date: the pin already is that commit)
#   10  build-broke: the engine or the shell does not build, or a patch no longer applies and
#       the bug it fixes is still there (or its header or test is incomplete)
#   11  tests-regressed: it builds, but a check that passed on the current pin fails now
#   12  infra-error: network, Nix, the cloud builder, a busy/locked state, missing results, a build that
#       is nowhere the remaining checks can run, or main moved during the run; try again later
#   13  incomplete: part of the run was skipped on purpose, or the base isn't main's tip
#   2   usage
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
# shellcheck source=scripts/lib/ladybird-nightly.sh
. "$ROOT/scripts/lib/ladybird-nightly.sh"
# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
# shellcheck source=scripts/lib/spot-vm.sh
. "$ROOT/scripts/lib/spot-vm.sh"

local REV="" DATE="" BASE="" MAIN_REF=main HIGHLIGHTS="" BASELINE_TABLE="" NO_BASELINE=0 SKIP_TESTS=0
local SKIP_SMOKE=0 NO_SITES=0 CHAOS_DIR="" KEEP_WT=0 DRY_RUN=0 RERUN=0 LOCK_WAIT_MIN=45 NO_FALLBACK=0
local CHECK_ONLY=0 SOURCE="" PATCH_DIR="" RAVEL_ARG="" ENGINE_ARG="" APPLY_DROPS=0 FIRST_PATCHES=()
# Read by finish() and the EXIT trap, after main's locals are gone: global.
STATE="$HOME/.cache/ravel/ladybird-nightly" SPEND_LEDGER="$HOME/.cache/ravel/spot-spend.tsv" SPEND_RESERVED="" OWN_VM=0 SHARED=0 RUN="" WT="" BASE_SHA=""
VM_MACHINE=t2d-standard-16,t2d-standard-8 VM_DURATION=135m VM_DISK=120 DAILY_CAP=${LBN_DAILY_CAP:-1.00}
while [ $# -gt 0 ]; do
  case "$1" in
    --rev) REV=${2:-}; shift 2 ;;
    --date) DATE=${2:-}; shift 2 ;;
    --base) BASE=${2:-}; shift 2 ;;
    --main-ref) MAIN_REF=${2:-}; shift 2 ;;
    --highlights) HIGHLIGHTS=$(readlink -f "${2:-}"); shift 2 ;;
    --baseline-table) BASELINE_TABLE=$(readlink -f "${2:-}"); shift 2 ;;
    --rerun) RERUN=1; shift ;;
    --no-baseline) NO_BASELINE=1; shift ;;
    --skip-tests) SKIP_TESTS=1; shift ;;
    --skip-smoke) SKIP_SMOKE=1; shift ;;
    --no-sites) NO_SITES=1; shift ;;
    --chaos-dir) CHAOS_DIR=$(readlink -f "${2:-}"); shift 2 ;;
    --state-dir) STATE=${2:-}; shift 2 ;;
    --keep-worktree) KEEP_WT=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    --lock-wait) LOCK_WAIT_MIN=${2:-}; shift 2 ;;
    --no-fallback) NO_FALLBACK=1; shift ;;
    --own-vm) OWN_VM=1; shift ;;
    --daily-cap) DAILY_CAP=${2:-}; shift 2 ;;
    --vm-machine) VM_MACHINE=${2:-}; shift 2 ;;
    --vm-duration) VM_DURATION=${2:-}; shift 2 ;;
    --vm-disk) VM_DISK=${2:-}; shift 2 ;;
    --check-patches) CHECK_ONLY=1; shift ;;
    --source) SOURCE=$(readlink -f "${2:-}"); shift 2 ;;
    --patch-dir) PATCH_DIR=$(readlink -f "${2:-}"); shift 2 ;;
    --first-patch) FIRST_PATCHES+=("$(readlink -f "${2:-}")"); shift 2 ;;
    --ravel) RAVEL_ARG=${2:-}; shift 2 ;;
    --engine) ENGINE_ARG=${2:-}; shift 2 ;;
    --apply-drops) APPLY_DROPS=1; shift ;;
    -h|--help) sed -n '2,/^set -uo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "ladybird-nightly: unknown argument: $1 (see --help)" >&2; return 2 ;;
  esac
done

if [ "$CHECK_ONLY" = 1 ]; then
  check_patches_only
  return $?
fi

[[ "$LOCK_WAIT_MIN" =~ ^[0-9]+$ ]] || { echo "ladybird-nightly: --lock-wait takes whole minutes" >&2; return 2; }
[[ "$DAILY_CAP" =~ ^[0-9]+(\.[0-9]+)?$ ]] || { echo "ladybird-nightly: --daily-cap takes dollars, e.g. 1.00" >&2; return 2; }
local vm_minutes
vm_minutes=$(spot_duration_minutes "$VM_DURATION") \
  || { echo "ladybird-nightly: --vm-duration takes a duration such as 135m or 2h" >&2; return 2; }
if [ "$vm_minutes" -gt 180 ]; then
  echo "ladybird-nightly: --vm-duration $VM_DURATION is over the 180-minute limit; using 180m" >&2
  VM_DURATION=180m
fi

DATE=${DATE:-$(date +%F)}
[[ "$DATE" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] || { echo "ladybird-nightly: --date must be YYYY-MM-DD" >&2; return 2; }
local BRANCH="ladybird-nightly/$DATE"
mkdir -p "$STATE/runs" "$STATE/work" "$STATE/baselines" || return 12
RUN="$STATE/runs/$DATE-$(date +%H%M%S)-$$"
mkdir -p "$RUN"
: > "$RUN/notes.txt"
META_branch=$BRANCH; META_date=$DATE
log() { echo "[ladybird-nightly $(date +%H:%M:%S)] $*" >&2; }
note() { echo "$*" >> "$RUN/notes.txt"; }
trap on_exit EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# One nightly at a time (fd 8; the cloud steps get it closed, so a leftover child can't hold it).
exec 8>"$STATE/nightly.lock"
flock -n 8 || { echo "another ladybird-nightly is running" > "$RUN/infra.txt"; finish; return $?; }

cd "$ROOT" || return 12
local MAIN_SHA
MAIN_SHA=$(git rev-parse --verify --quiet "$MAIN_REF^{commit}") || { echo "ladybird-nightly: unknown --main-ref $MAIN_REF" >&2; return 2; }
BASE=${BASE:-$MAIN_REF}
BASE_SHA=$(git rev-parse --verify --quiet "$BASE^{commit}") || { echo "ladybird-nightly: unknown --base $BASE" >&2; return 2; }
META_base_sha=$BASE_SHA
# shellcheck disable=SC2034 # META_* are read by finish() as ${!name}
META_main_ref_name=$MAIN_REF
if [ "$BASE_SHA" = "$MAIN_SHA" ]; then
  META_main_ref=$MAIN_REF
else
  # shellcheck disable=SC2034 # read by finish() as ${!name}
  META_off_main=1
  note "The base ${BASE_SHA:0:12} is not the tip of $MAIN_REF (${MAIN_SHA:0:12}), so a passing run is not mergeable."
fi
if [ -n "$BASELINE_TABLE" ]; then
  local problem
  problem=$(baseline_table_problem "$BASELINE_TABLE") \
    || { echo "ladybird-nightly: --baseline-table $BASELINE_TABLE: $problem" >&2; return 2; }
fi
local skipped=()
[ "$SKIP_TESTS" = 1 ] && skipped+=(tests)
[ "$SKIP_TESTS" = 0 ] && [ "$NO_BASELINE" = 1 ] && skipped+=(baseline)
[ "$SKIP_SMOKE" = 1 ] && skipped+=(smoke)
[ "$SKIP_SMOKE" = 0 ] && [ "$NO_SITES" = 1 ] && skipped+=(sites)
# shellcheck disable=SC2034 # read by finish() as ${!name}
META_skipped=$(IFS=,; echo "${skipped[*]}")
if git show-ref --verify --quiet "refs/heads/$BRANCH"; then
  echo "branch $BRANCH already exists; delete it or pass another --date" > "$RUN/infra.txt"
  finish; return $?
fi
local pin_json
pin_json=$(git show "$BASE_SHA:pins/ladybird.json") || return 12
META_old_rev=$(printf '%s' "$pin_json" | python3 -c 'import json,sys; print(json.load(sys.stdin)["rev"])')
META_old_date=$(printf '%s' "$pin_json" | python3 -c 'import json,sys; print(json.load(sys.stdin)["commit_date"])')

# ---- 1. resolve the commit ----------------------------------------------------------------------
local MIRROR="$STATE/ladybird.git" URL=${LBN_LADYBIRD_URL:-https://github.com/LadybirdBrowser/ladybird}
log "resolving ${REV:-master} on $URL"
if [ ! -d "$MIRROR" ]; then
  git clone --quiet --bare --filter=tree:0 "$URL" "$MIRROR" 2>"$RUN/mirror.log" \
    || { echo "could not clone $URL" > "$RUN/infra.txt"; finish; return $?; }
fi
git -C "$MIRROR" fetch --quiet --filter=tree:0 origin '+refs/heads/master:refs/heads/master' 2>>"$RUN/mirror.log" \
  || { echo "could not fetch Ladybird master" > "$RUN/infra.txt"; finish; return $?; }
local NEW
if [ -z "$REV" ]; then
  NEW=$(git -C "$MIRROR" rev-parse master)
else
  NEW=$(git -C "$MIRROR" rev-parse --verify --quiet "$REV^{commit}") \
    || { git -C "$MIRROR" fetch --quiet --filter=tree:0 origin "$REV" 2>>"$RUN/mirror.log" \
         && NEW=$(git -C "$MIRROR" rev-parse --verify --quiet FETCH_HEAD); } \
    || { echo "ladybird-nightly: unknown Ladybird revision $REV" >&2; return 2; }
fi
META_new_rev=$NEW
META_new_date=$(TZ=UTC git -C "$MIRROR" log -1 --date=format-local:%Y-%m-%dT%H:%M:%SZ --format=%cd "$NEW")
if [ "$NEW" = "$META_old_rev" ]; then
  log "the pin already is $NEW"
  # shellcheck disable=SC2034 # read by finish() as ${!name}
  META_up_to_date=1
  finish; return $?
fi

# Earlier runs of this pin on this base. A pin that regressed is not tried again until someone
# says so (--rerun): running it until a flaky check happens to pass would hide the regression.
local HIST="$STATE/history.tsv" prior_regressed=""
if [ -s "$HIST" ]; then
  # shellcheck disable=SC2034 # read by finish() as ${!name}
  META_earlier=$(awk -F'\t' -v n="$NEW" -v b="$BASE_SHA" '$1 == n && $2 == b { printf "%s%s (%s)", sep, $3, $4; sep = ";" }' "$HIST")
  META_attempt=$(( $(awk -F'\t' -v n="$NEW" -v b="$BASE_SHA" '$1 == n && $2 == b' "$HIST" | grep -c .) + 1 ))
  prior_regressed=$(awk -F'\t' -v n="$NEW" -v b="$BASE_SHA" '$1 == n && $2 == b && $3 == "tests-regressed" { r = $4 } END { print r }' "$HIST")
else
  META_attempt=1
fi
if [ -n "$prior_regressed" ] && [ "$RERUN" = 0 ]; then
  echo "Ladybird ${NEW:0:12} already regressed on Ravel ${BASE_SHA:0:12} (run $prior_regressed); reduce the failing case, or pass --rerun when it is fixed or shown to be a flake" \
    > "$RUN/already_regressed.txt"
  finish; return $?
fi

git -C "$MIRROR" log --format='%H%x09%cs%x09%s' "$META_old_rev..$NEW" > "$RUN/upstream.log" 2>/dev/null \
  || note "The upstream log could not be read (the current pin is not an ancestor of the new commit)."
META_commit_count=$(grep -c . "$RUN/upstream.log")
log "bumping ${META_old_rev:0:12} ($META_old_date) -> ${NEW:0:12} ($META_new_date): $META_commit_count commits; attempt $META_attempt"
if [ -n "$HIGHLIGHTS" ]; then
  grep -v '^[[:space:]]*$' "$HIGHLIGHTS" > "$RUN/highlights.txt"
fi

# ---- 2. scratch checkout and the pin ------------------------------------------------------------
WT="$STATE/work/$DATE-$$"
git worktree add --quiet --detach "$WT" "$BASE_SHA" 2>"$RUN/worktree.log" \
  || { echo "could not create the scratch worktree $WT" > "$RUN/infra.txt"; finish; return $?; }
log "pin update in $WT"
local SRC
SRC=$("${LBN_UPDATE_PIN:-$ROOT/scripts/update-ladybird-pin.sh}" --root "$WT" --rev "$NEW" --print-source 2>"$RUN/pin.log" | tail -n1)
if [ -z "$SRC" ] || [ ! -d "$SRC" ]; then
  echo "updating pins/ladybird.json failed (see $RUN/pin.log)" > "$RUN/infra.txt"
  finish; return $?
fi
cat "$RUN/pin.log" >&2

# ---- 3. patch queue -----------------------------------------------------------------------------
local QDIR="$WT/pins/ladybird-patches" name state detail first=() f
mkdir -p "$RUN/patches"
cp "$QDIR"/[0-9][0-9][0-9][0-9]-*.patch "$RUN/patches/" 2>/dev/null || true
lbn_check_headers "$QDIR" "$RUN/patch_headers.txt"
if [ -s "$RUN/patch_headers.txt" ]; then
  finish; return $?
fi
for f in "$WT"/pins/patches/*.patch; do [ -e "$f" ] && first+=("$f"); done
lbn_check_queue "$SRC" "$QDIR" "$RUN/queue-check.tsv" "${first[@]}" \
  || { echo "checking the patch queue failed" > "$RUN/infra.txt"; finish; return $?; }
while IFS=$'\t' read -r name state detail; do
  log "patch $name: $state${detail:+ ($detail)}"
  if [ "$state" != applies ]; then
    git -C "$WT" rm --quiet "pins/ladybird-patches/$name"
  fi
done < "$RUN/queue-check.tsv"
if [ "$DRY_RUN" = 1 ]; then
  log "dry run: pin and patch queue checked, nothing built"
  cat "$RUN/queue-check.tsv" >&2
  git -C "$WT" diff --stat >&2
  [ "$KEEP_WT" = 1 ] || cleanup_worktree
  echo "ladybird-nightly: verdict=dry-run exit=0 branch=- base=$BASE_SHA report=-"
  return 0
fi

# ---- 4. where: the shared builder (its lock held for every cloud step), else an own VM ---------
local TEST_HOST=()
if [ "$OWN_VM" = 0 ]; then
  shared_take
  case $? in
    0) ;;
    2) echo "the shared cloud builder is not configured (gcloud or the RUNIC_CLOUD_* settings are missing)" > "$RUN/infra.txt"
       finish; return $? ;;
    *)
      if [ "$NO_FALLBACK" = 1 ]; then
        echo "the shared cloud builder's lock was not free within $LOCK_WAIT_MIN minutes (--no-fallback)" > "$RUN/infra.txt"
        finish; return $?
      fi
      note "The shared cloud builder was busy for $LOCK_WAIT_MIN minutes, so this run used a Spot VM of its own."
      OWN_VM=1 ;;
  esac
fi
if [ "$OWN_VM" = 1 ]; then
  own_vm_budget || { finish; return $?; }
  own_vm_up || { finish; return $?; }
  TEST_HOST=(--host "$SPOT_HOST" --key "$SPOT_KEY" --no-lock)
fi

# ---- 5. build -----------------------------------------------------------------------------------
local GCROOTS="$HOME/.cache/ravel/gc-roots" attr out rc start RAVEL_NEW="" ENGINE_NEW="" TESTS_NEW="" ON_BUILDER=0
mkdir -p "$GCROOTS"
: > "$RUN/build.tsv"
for attr in ladybird-engine ravel ravel-tests; do
  start=$SECONDS
  if [ "$OWN_VM" = 1 ]; then
    log "build .#$attr on the run's own VM"
    out=$(vm_build "$attr" "$RUN/build-$attr.log")
    rc=$?
    if [ "$rc" = 0 ] && [ -n "$out" ] && ! vm_copy_back "$out"; then
      echo "the run's own VM built .#$attr, but this PC could not copy it back (see $RUN/vm-copy.log), and the patch tests and the smoke need it here" \
        > "$RUN/infra.txt"
    fi
  else
    log "cloud build .#$attr (shared builder, lock held)"
    # pipefail: the status is cloud-build.sh's when it fails.
    out=$("${LBN_CLOUD_BUILD:-$ROOT/scripts/cloud-build.sh}" "$WT" "$attr" 2>"$RUN/build-$attr.log" 8>&- | tail -n1)
    rc=$?
    # runic-cloud-build's "built, but the copy back failed or was refused"; older ones exit 0 for that.
    [ "$rc" = 65 ] && [ -n "$out" ] && rc=0
  fi
  [ "$rc" = 0 ] && [ -z "$out" ] && rc=1
  printf '%s\t%s\t%s\t%s\n' "$attr" "$rc" $((SECONDS - start)) "$out" >> "$RUN/build.tsv"
  if [ "$rc" != 0 ]; then
    note "Full .#$attr build log: $RUN/build-$attr.log"
    case "$rc" in 65|69|70|71|75) ;; *) arch_check base ;; esac # not when the machine itself is the problem
    finish; return $?
  fi
  if [ -s "$RUN/infra.txt" ]; then
    finish; return $?
  fi
  if [ -e "$out" ]; then
    nix-store --add-root "$GCROOTS/ladybird-nightly-$DATE-$attr" --indirect --realise "$out" >/dev/null 2>&1 \
      || note "Could not GC-root $out locally."
  else
    log ".#$attr was built, but this PC doesn't have it (see $RUN/build-$attr.log)"
    ON_BUILDER=1
  fi
  case "$attr" in
    ladybird-engine) ENGINE_NEW=$out ;;
    ravel) RAVEL_NEW=$out ;;
    ravel-tests) TESTS_NEW=$out ;;
  esac
done
lbn_prune_roots "$GCROOTS" 7
if [ "$ON_BUILDER" = 1 ]; then
  note "This PC could not copy the new build back from the builder, so the patch tests and the smoke use the one on the builder."
fi

# ---- 6. patch regression tests ------------------------------------------------------------------
if [ -s "$RUN/queue-check.tsv" ]; then
  log "running the patch regression tests"
  local qrc
  if [ "$ON_BUILDER" = 1 ]; then
    on_builder "patch tests" patches "$RAVEL_NEW" "$ENGINE_NEW" "$TESTS_NEW" || { finish; return $?; }
    qrc=$(cat "$RUN/patches.rc")
  else
    LBN_TEST_ROOT=$WT RAVEL_OUT=$RAVEL_NEW RAVEL_TESTS_OUT=$TESTS_NEW LADYBIRD_OUT=$ENGINE_NEW lbn_resolve_queue "$RUN/patches" \
      "$RUN/queue-check.tsv" "$RUN/queue.tsv" "$RUN/patch-tests" 9>&-
    qrc=$?
  fi
  while IFS=$'\t' read -r name state _ decision why _; do
    log "patch $name: $decision ($why)"
    [ "$decision" = drop ] && note "Dropped $name: $why."
    [ "$decision" = stop ] && echo "patch $name: $why (log: $RUN/patch-tests/$name.log)" >> "$RUN/patch_stop.txt"
  done < "$RUN/queue.tsv"
  if [ "$qrc" = 10 ]; then
    arch_check base
    finish; return $?
  fi
fi

# ---- 7. full cloud test, new pin and current pin ------------------------------------------------
local CLOUD_TEST=${LBN_CLOUD_TEST:-$WT/scripts/cloud-test.sh}
local base_key="${META_old_rev:0:12}-${BASE_SHA:0:12}"
if [ "$SKIP_TESTS" = 1 ]; then
  note "The cloud test was skipped (--skip-tests), so this run can't pass."
else
  log "full cloud test of the new pin"
  (cd "$WT" && "$CLOUD_TEST" --worktree "${TEST_HOST[@]}" --out "$RUN/tests-new.md") \
    > "$RUN/cloud-test-new.log" 2>&1 8>&-
  echo $? > "$RUN/test_rc.txt"
  local cached="$STATE/baselines/$base_key.md" why
  # A cached baseline is used only if it is still the complete table that was cached (a cut-short
  # copy or a hand edit would quietly shrink the rows a missing step is checked against); otherwise
  # test it again.
  if [ -s "$cached" ] && ! why=$(cache_problem "$cached"); then
    note "The cached baseline was damaged ($why), so the current pin was tested again."
    rm -f "$cached" "$cached.sha256"
  fi
  if [ -n "$BASELINE_TABLE" ]; then
    cp "$BASELINE_TABLE" "$RUN/tests-base.md"
    META_baseline_label="the current pin's table from $(basename "$BASELINE_TABLE")"
  elif [ "$NO_BASELINE" = 1 ]; then
    note "No baseline (--no-baseline), so this run can't pass."
  elif [ -s "$cached" ]; then
    cp "$cached" "$RUN/tests-base.md"
    META_baseline_label="the current pin (${META_old_rev:0:12}) on Ravel ${BASE_SHA:0:12}, from an earlier run"
  else
    log "full cloud test of the current pin (baseline)"
    if [ -n "${VM_SEED_PID:-}" ]; then
      wait "$VM_SEED_PID" || note "Seeding the VM with the current pin's builds failed (see vm-seed.log)."
      VM_SEED_PID=""
    fi
    (cd "$WT" && "$CLOUD_TEST" --rev "$BASE_SHA" "${TEST_HOST[@]}" --copy-back --out "$RUN/tests-base.md") \
      > "$RUN/cloud-test-base.log" 2>&1 8>&-
    local brc=$?
    # Kept (and cached for later runs) only when it is a complete run: a table that agrees with
    # cloud-test's exit code, and a build that worked.
    if why=$(lbn_py table-check "$RUN/tests-base.md" --rc "$brc"); then
      cache_put "$RUN/tests-base.md" "$cached"
      # shellcheck disable=SC2034 # read by finish() as ${!name}
      META_baseline_label="the current pin (${META_old_rev:0:12}) on Ravel ${BASE_SHA:0:12}, tested in this run"
    else
      rm -f "$RUN/tests-base.md"
      note "The baseline cloud test of the current pin gave no usable results (exit $brc: $why), so nothing can be compared."
    fi
  fi
fi

arch_check new

# The cloud part is over: let the shared builder go (or delete the own VM). The smoke runs here,
# unless this PC doesn't have the build: then both smokes run on the builder, still under its lock.
if [ "$ON_BUILDER" = 0 ]; then
  shared_release
  [ "$OWN_VM" = 1 ] && own_vm_down
fi

# ---- 8. smoke -----------------------------------------------------------------------------------
local SMOKE=${LBN_SMOKE:-$ROOT/scripts/ladybird-smoke.sh}
if [ "$SKIP_SMOKE" = 0 ]; then
  # Smokes from the builder and from here are never compared with each other: each has its own cache.
  local smoke_args=() smoke_cached="$STATE/baselines/$base_key-smoke" sbrc why
  [ "$NO_SITES" = 1 ] && { smoke_args+=(--no-sites); smoke_cached+=-nosites; }
  [ "$ON_BUILDER" = 1 ] && smoke_cached+=-builder
  smoke_cached+=.md
  log "smoke on the new pin"
  if [ "$ON_BUILDER" = 1 ]; then
    on_builder "smoke of the new pin" smoke smoke-new "$RAVEL_NEW" "${smoke_args[@]}" || { finish; return $?; }
    cp "$RUN/smoke-new.rc" "$RUN/smoke_rc.txt"
  else
    smoke_args+=(--chaos-dir "${CHAOS_DIR:-$WT/scripts/chaos}")
    "$SMOKE" --ravel "$RAVEL_NEW" --out "$RUN/smoke-new.md" --logs "$RUN/smoke-new" \
      "${smoke_args[@]}" > "$RUN/smoke-new.log" 2>&1 8>&- 9>&-
    echo $? > "$RUN/smoke_rc.txt"
  fi
  local RAVEL_BASE="" base_ran=0
  RAVEL_BASE=$(sed -n 's/^RAVEL_OUT=//p' "$RUN/cloud-test-base.log" 2>/dev/null | tail -n1)
  if [ -z "$RAVEL_BASE" ] && [ "$ON_BUILDER" = 1 ]; then
    RAVEL_BASE=$(lbn_table_ravel "$RUN/tests-base.md") # the very build an earlier run tested there
  fi
  if [ -z "$RAVEL_BASE" ]; then
    RAVEL_BASE=$(nix eval --raw "git+file://$ROOT?rev=$BASE_SHA#ravel.outPath" 2>/dev/null)
  fi
  if [ -n "$RAVEL_BASE" ] && [ "$ON_BUILDER" = 1 ]; then
    log "smoke on the current pin"
    on_builder "smoke of the current pin" smoke smoke-base "$RAVEL_BASE" "${smoke_args[@]}"
    case $? in
      0) base_ran=1; sbrc=$(cat "$RUN/smoke-base.rc") ;;
      72) rm -f "$RUN/infra.txt"; note "The current pin's Ravel ($RAVEL_BASE) is no longer on the builder." ;;
      *) finish; return $? ;;
    esac
  elif [ -n "$RAVEL_BASE" ] && [ -x "$RAVEL_BASE/bin/ravel-shell" ]; then
    log "smoke on the current pin"
    "$SMOKE" --ravel "$RAVEL_BASE" --out "$RUN/smoke-base.md" --logs "$RUN/smoke-base" \
      "${smoke_args[@]}" > "$RUN/smoke-base.log" 2>&1 8>&- 9>&-
    sbrc=$?
    base_ran=1
  fi
  if [ "$base_ran" = 1 ]; then
    if why=$(lbn_py table-check "$RUN/smoke-base.md" --rc "$sbrc"); then
      # shellcheck disable=SC2034 # read by finish() as ${!name}
      META_smoke_base_fresh=1
      cache_put "$RUN/smoke-base.md" "$smoke_cached"
    else
      rm -f "$RUN/smoke-base.md"
      note "The smoke of the current pin gave no usable results (exit $sbrc: $why)."
    fi
  fi
  if [ ! -s "$RUN/smoke-base.md" ] && [ -s "$smoke_cached" ] && ! why=$(cache_problem "$smoke_cached"); then
    note "The cached smoke of the current pin was damaged ($why) and was not used."
    rm -f "$smoke_cached" "$smoke_cached.sha256"
  fi
  if [ ! -s "$RUN/smoke-base.md" ] && [ -s "$smoke_cached" ]; then
    cp "$smoke_cached" "$RUN/smoke-base.md"
    note "The smoke is compared with the current pin's smoke from an earlier run (real sites then block only on a crash or a hang)."
  elif [ ! -s "$RUN/smoke-base.md" ]; then
    note "No smoke results of the current pin: a crash, a hang or a failing local case blocks; real sites don't."
  fi
else
  note "The smoke was skipped (--skip-smoke), so this run can't pass."
fi

finish
return $?
}

# on_builder WHAT CHECK ARG...: run one check on the shared builder (lbn_builder_check), its results in $RUN.
# Anything that keeps it from running is written to infra.txt: it says nothing about the engine.
# 0 = it ran; 72 = the build it needs isn't on the builder either; 1 = the machine.
on_builder() {
  local what=$1 rc
  shift
  log "$what: on the shared builder"
  if ! lbn_builder_open "$RUN" "$WT" "${CHAOS_DIR:-$WT/scripts/chaos}" 2>>"$RUN/builder.log" 8>&-; then
    echo "this PC doesn't have the build, and the $what could not run on the builder: $(tail -n 1 "$RUN/builder.log")" > "$RUN/infra.txt"
    return 1
  fi
  lbn_builder_check "$RUN" "$@" >>"$RUN/builder.log" 2>&1 8>&-
  rc=$?
  case "$rc" in
    0) return 0 ;;
    72) echo "the $what could not run: the build is neither on this PC nor on the builder" > "$RUN/infra.txt"; return 72 ;;
    *) echo "the $what did not finish on the builder (exit $rc; see $RUN/builder.log)" > "$RUN/infra.txt"; return 1 ;;
  esac
}

# arch_check new|base: scripts/arch-early-check.sh on the bump (new) or on the current pin (base), on the machine
# this run already has. Leaves arch_check.tsv (which, exit code, seconds) and its logs for the report. Always 0:
# it must not touch the verdict.
arch_check() {
  local script=${LBN_ARCH_CHECK:-$WT/scripts/arch-early-check.sh} args=(--worktree) rc start=$SECONDS
  if [ ! -x "$script" ]; then
    note "This Ravel has no scripts/arch-early-check.sh, so Arch Linux was not checked."
    return 0
  fi
  [ "$1" = new ] || args=(--rev "$BASE_SHA")
  log "does Ravel compile on today's Arch Linux? ($1 pin; only a line in the report)"
  (cd "$WT" && "$script" "${args[@]}" "${TEST_HOST[@]}" --logs "$RUN/arch-check") > "$RUN/arch-check.log" 2>&1 8>&-
  rc=$?
  printf '%s\t%s\t%s\n' "$1" "$rc" $((SECONDS - start)) > "$RUN/arch_check.tsv"
  log "Arch Linux: $(tail -n 1 "$RUN/arch-check.log")"
  return 0
}

# cache_put FILE CACHE: cache a complete results table, with its checksum next to it.
cache_put() {
  cp "$1" "$2" && (cd "$(dirname "$2")" && sha256sum "$(basename "$2")" > "$(basename "$2").sha256")
}

# cache_problem CACHE: why a cached table can't be used (prints it, returns 1): it changed since
# it was cached (no checksum, or a different one), or it isn't a complete table.
cache_problem() {
  if ! (cd "$(dirname "$1")" && sha256sum --quiet --status -c "$(basename "$1").sha256" 2>/dev/null); then
    echo "it changed since it was cached"
    return 1
  fi
  lbn_py table-check "$1" || return 1
}

# baseline_table_problem FILE: why FILE can't stand for the current pin on BASE_SHA (prints it,
# returns 1), else 0. Its header ("Ravel cloud test of <commit> on ...", scripts/cloud-test.sh
# --out) must name the base commit, and the table must be a complete run.
baseline_table_problem() {
  local label
  [ -s "$1" ] || { echo "no such file"; return 1; }
  label=$(head -n1 "$1" | sed -n 's/^Ravel cloud test of \([0-9a-f]\{7,40\}\) on .*/\1/p')
  if [ -z "$label" ]; then
    echo "its first line doesn't name the commit tested (a table of a commit, from scripts/cloud-test.sh --rev <base> --out FILE)"
    return 1
  fi
  if [ "${BASE_SHA#"$label"}" = "$BASE_SHA" ]; then
    echo "it is a table of $label, not of the base ${BASE_SHA:0:12}"
    return 1
  fi
  lbn_py table-check "$1" || return 1
}

# shared_take: count as a user of the shared builder and wait (--lock-wait) for its lock; on
# success keep holding it on fd 9 for every cloud step (RAVEL_CLOUD_LOCK_HELD=1 tells
# scripts/cloud-build.sh and scripts/cloud-test.sh to use the descriptor they inherit). 0 = held,
# 1 = not free in time, 2 = no shared builder configured.
shared_take() {
  cloud_vm_config
  if [ -z "${LBN_CLOUD_BUILD:-}" ]; then
    cloud_vm_configured || return 2
  fi
  cloud_vm_register "ravel-ladybird-nightly $DATE"
  SHARED=1
  mkdir -p "$(dirname "$CLOUD_LOCK")"
  exec 9>"$CLOUD_LOCK"
  local wait=${LBN_LOCK_WAIT:-$((LOCK_WAIT_MIN * 60))}
  log "waiting up to $((wait / 60)) min $((wait % 60)) s for the shared cloud builder ($CLOUD_LOCK)"
  if flock -w "$wait" 9; then
    export RAVEL_CLOUD_LOCK_HELD=1
    if ! grep -q RAVEL_CLOUD_LOCK_HELD "$WT/scripts/lib/cloud-vm.sh" 2>/dev/null; then
      # The base's scripts/cloud-test.sh would wait for this very lock: give it back, and let each
      # cloud step queue for it on its own.
      exec 9>&-
      unset RAVEL_CLOUD_LOCK_HELD
      note "The base's cloud-test.sh can't use a lock held for it, so each cloud step queued for the lock on its own."
    fi
    META_backend="the shared cloud builder"
    return 0
  fi
  shared_release
  return 1
}

# shared_release: give the lock back and stop counting as a VM user (the last one out stops it).
shared_release() {
  [ "${SHARED:-0}" = 1 ] || return 0
  lbn_builder_close
  exec 9>&-
  unset RAVEL_CLOUD_LOCK_HELD
  cloud_vm_release
  SHARED=0
}

# shellcheck disable=SC2329 # the EXIT trap
on_exit() {
  [ "${OWN_VM:-0}" = 1 ] && own_vm_down
  shared_release
}

# finish: assemble the facts, write the report (and on pass the commit), print the verdict.
finish() {
  local k facts="$RUN/facts.json" verdict code reason report_md report_json frag now
  [ "${OWN_VM:-0}" = 1 ] && own_vm_down
  shared_release
  # What was tested must still be what gets merged into.
  if [ -n "${META_main_ref:-}" ]; then
    now=$(git -C "$ROOT" rev-parse --verify --quiet "$META_main_ref^{commit}")
    if [ "$now" != "$META_base_sha" ]; then
      echo "$META_main_ref moved from ${META_base_sha:0:12} to ${now:0:12} during the run, so the bump tested on ${META_base_sha:0:12} is not merged; run again" \
        > "$RUN/main_moved.txt"
    fi
  fi
  {
    for k in date branch old_rev old_date new_rev new_date commit_count baseline_label up_to_date skipped \
             base_sha main_ref main_ref_name off_main backend attempt earlier smoke_base_fresh; do
      local v="META_$k"
      [ -n "${!v:-}" ] && printf '%s=%s\n' "$k" "${!v}"
    done
  } > "$RUN/meta.env"
  [ -s "$STATE/retries.tsv" ] && cp "$STATE/retries.tsv" "$RUN/retries-before.tsv"
  IFS=$'\t' read -r verdict code reason < <(lbn_py assemble "$RUN" --out "$facts")
  # Steps retried on the new pin only, for the two-nights-in-a-row warning of later runs.
  python3 -c 'import json, sys
f = json.load(open(sys.argv[1]))
for st in f.get("retried_new_only") or []:
    print("%s\t%s" % (f["date"], st))' "$facts" >> "$STATE/retries.tsv" 2>/dev/null
  [ -n "$verdict" ] || { verdict=infra-error; code=12; reason="the report could not be assembled"; }
  report_md="$RUN/report.md"
  lbn_py report "$facts" --md "$report_md" --json "$RUN/report.json" --fragment "$RUN/fragment.md" \
    || echo "ladybird-nightly: writing the report failed" >&2
  local branch_out=- report_out=$report_md
  if [ "$verdict" = pass ] && [ -n "${WT:-}" ]; then
    report_md="$WT/docs/investigations/ladybird-nightly/$META_date.md"
    report_json="$WT/docs/investigations/ladybird-nightly/$META_date.json"
    frag="$WT/changes/unreleased/ladybird-${META_new_date:0:10}.md"
    mkdir -p "$(dirname "$report_md")" "$(dirname "$frag")"
    cp "$RUN/report.md" "$report_md"; cp "$RUN/report.json" "$report_json"
    [ -s "$RUN/fragment.md" ] && cp "$RUN/fragment.md" "$frag"
    local msg="$RUN/commit-msg.txt"
    {
      echo "RAV-59: Ladybird nightly $META_date: ${META_old_rev:0:12} -> ${META_new_rev:0:12}"
      echo
      echo "Bump the Ladybird pin to upstream master of ${META_new_date:0:10} ($META_commit_count commits since"
      echo "${META_old_date:0:10}). Verdict: pass. $reason."
      echo "Tested on Ravel ${META_base_sha:0:12} ($META_main_ref's tip), ${META_backend:-?}; attempt ${META_attempt:-1}."
      if [ -s "$RUN/highlights.txt" ] || [ -s "$RUN/fragment.md" ]; then
        echo
        echo "Engine highlights:"
        grep '^- ' "$RUN/fragment.md"
      fi
      echo
      echo "Report: docs/investigations/ladybird-nightly/$META_date.md"
    } > "$msg"
    now=$(git -C "$ROOT" rev-parse --verify --quiet "$META_main_ref^{commit}")
    if [ "$now" != "$META_base_sha" ]; then
      verdict=infra-error; code=12
      reason="$META_main_ref moved to ${now:0:12} while the report was written; run again"
    elif git -C "$WT" switch --quiet -c "$META_branch" \
      && git -C "$WT" add -A pins/ladybird.json pins/ladybird-patches "docs/investigations/ladybird-nightly" changes/unreleased \
      && git -C "$WT" commit --quiet -F "$msg"; then
      branch_out=$META_branch
      report_out="docs/investigations/ladybird-nightly/$META_date.md on $META_branch (copy: $RUN/report.md)"
    else
      verdict=infra-error; code=12
      reason="committing the bump failed"
      # A branch left at the base would make every later run of the day "branch already exists".
      if git -C "$WT" symbolic-ref --quiet HEAD >/dev/null 2>&1; then
        git -C "$WT" switch --quiet --detach "$META_base_sha" 2>/dev/null
      fi
      if git -C "$ROOT" show-ref --verify --quiet "refs/heads/$META_branch" \
         && [ "$(git -C "$ROOT" rev-parse "$META_branch")" = "$META_base_sha" ]; then
        git -C "$ROOT" branch -D "$META_branch" >/dev/null 2>&1 \
          || echo "ladybird-nightly: could not delete $META_branch; delete it before the next run" >&2
      fi
      echo "ladybird-nightly: committing the bump failed" >&2
    fi
  fi
  if [ -n "${META_new_rev:-}" ] && [ -z "${META_up_to_date:-}" ] && [ ! -s "$RUN/already_regressed.txt" ]; then
    printf '%s\t%s\t%s\t%s\t%s\n' "$META_new_rev" "$META_base_sha" "$verdict" "$(basename "$RUN")" "$(date -u +%FT%TZ)" \
      >> "$STATE/history.tsv"
  fi
  if [ "$verdict" = pass ] && [ -n "${SPOT_USED:-}" ]; then
    seed_shared_builder "$(awk -F'\t' '$1 == "ladybird-engine" { print $4 }' "$RUN/build.tsv")"
  fi
  [ "${KEEP_WT:-0}" = 1 ] || cleanup_worktree
  echo "ladybird-nightly: $reason" >&2
  echo "ladybird-nightly: verdict=$verdict exit=$code branch=$branch_out base=${BASE_SHA:--} report=$report_out"
  return "$code"
}

# ---- own VM -------------------------------------------------------------------------------------
# own_vm_budget: reserve the VM's worst case (the largest --vm-machine for the whole --vm-duration)
# in the one spend ledger every nightly shares (~/.cache/ravel/spot-spend.tsv, under its flock),
# or refuse the VM: when that would take today's own-VM spend over --daily-cap, or when the
# ledger can't be read (it fails closed). own_vm_down replaces the reservation with the real cost.
own_vm_budget() {
  local mins worst=0 m c today
  mins=$(spot_duration_minutes "$VM_DURATION")
  for m in ${VM_MACHINE//,/ }; do
    c=$(spot_vm_cost "$m" "$mins" "$VM_DISK")
    worst=$(python3 -c 'import sys; print("%.2f" % max(map(float, sys.argv[1:])))' "$worst" "$c")
  done
  if ! today=$(lbn_py spend-reserve "$SPEND_LEDGER" --id "$(basename "$RUN")" --date "$(date +%F)" \
       --machine "${VM_MACHINE%%,*}" --minutes "$mins" --worst "$worst" --cap "$DAILY_CAP"); then
    echo "no own VM: ${today:-the spend ledger $SPEND_LEDGER could not be read}; run again when the shared builder is free" \
      > "$RUN/infra.txt"
    return 12
  fi
  SPEND_RESERVED=$(basename "$RUN")
  note "Own-VM budget: \$$worst reserved for this run (\$$today already counted today; cap \$$DAILY_CAP a day)."
  return 0
}

# spend_settle: replace this run's reservation. A VM that may still be running (a delete that
# failed) keeps its worst case; one that never got created costs nothing.
spend_settle() {
  [ -n "${SPEND_RESERVED:-}" ] || return 0
  local out
  if [ -n "${SPOT_LEFTOVERS:-}" ]; then
    out=$(lbn_py spend-settle "$SPEND_LEDGER" --id "$SPEND_RESERVED" --status leftover --machine "${SPOT_MACHINE:-}")
  else
    out=$(lbn_py spend-settle "$SPEND_LEDGER" --id "$SPEND_RESERVED" --status spent --machine "${SPOT_MACHINE:--}" \
            --minutes "${SPOT_MINUTES:-0}" --cost "${1:-0}")
  fi || note "WARNING: the spend ledger could not be updated ($out); this run's worst case stays counted."
  SPEND_RESERVED=""
}

# own_vm_up: create and provision the VM, send the scratch checkout, and seed the current pin's
# builds from the local store (in the background, while the new engine compiles), so the baseline
# cloud test doesn't compile the old engine again. Deleted by own_vm_down (finish, or the EXIT trap).
own_vm_up() {
  spot_vm_init || { echo "no GCP project or gcloud for an own VM" > "$RUN/infra.txt"; return 12; }
  log "creating the run's own Spot VM ($VM_MACHINE, at most $VM_DURATION)"
  spot_vm_up ravel-nightly "$VM_MACHINE" "$VM_DURATION" "$VM_DISK" 2>"$RUN/vm.log" \
    || { cat "$RUN/vm.log" >&2; echo "the Spot VM could not be created (see $RUN/vm.log)" > "$RUN/infra.txt"; return 12; }
  SPOT_USED=1
  # shellcheck disable=SC2034 # read by finish() as ${!name}
  META_backend="its own Spot VM ($SPOT_MACHINE)"
  note "Ran on its own Spot VM: $SPOT_MACHINE in $SPOT_ZONE (max $VM_DURATION, deleted at the end)."
  log "provisioning the VM (Nix, D-Bus user session, zram)"
  spot_vm_provision >>"$RUN/vm.log" 2>&1 \
    || { echo "provisioning the Spot VM failed (see $RUN/vm.log)" > "$RUN/infra.txt"; return 12; }
  VMSSH=(ssh "${SPOT_SSH[@]}" "$SPOT_HOST")
  "${VMSSH[@]}" 'rm -rf nightly && mkdir -p nightly/src' || { echo "the Spot VM stopped answering" > "$RUN/infra.txt"; return 12; }
  # The same files scripts/cloud-test.sh --worktree sends, so its builds are the ones made here.
  git -C "$WT" ls-files -z -co --exclude-standard | tar -C "$WT" --null -T - -cf - | "${VMSSH[@]}" 'tar -C nightly/src -xf -' \
    || { echo "sending the checkout to the Spot VM failed" > "$RUN/infra.txt"; return 12; }
  local seeds=() p a
  # A rerun (say, after a shell fix) has the new engine here already: send it first, so the VM
  # doesn't compile it again.
  p=$(nix eval --raw "path:$WT#ladybird-engine.outPath" 2>/dev/null)
  if [ -n "$p" ] && [ -e "$p" ]; then
    log "the new engine is in the local store; sending it to the VM"
    if spot_copy_to "$p" >"$RUN/vm-seed-new.log" 2>&1; then
      note "The new engine came from the local store (built by an earlier run), not compiled on the VM."
    else
      note "Sending the new engine to the VM failed; it was compiled there."
    fi
  fi
  # The current pin's builds only matter when this run tests it again.
  local base_tested=1
  if [ -n "$BASELINE_TABLE" ] || [ "$NO_BASELINE" = 1 ] || [ "$SKIP_TESTS" = 1 ] \
     || [ -s "$STATE/baselines/${META_old_rev:0:12}-${BASE_SHA:0:12}.md" ]; then
    base_tested=0
  fi
  for a in ladybird-engine ladybird-sdk ravel ravel-tests; do
    [ "$base_tested" = 1 ] || break
    p=$(nix eval --raw "git+file://$ROOT?rev=$BASE_SHA#$a.outPath" 2>/dev/null)
    [ -n "$p" ] && [ -e "$p" ] && seeds+=("$p")
  done
  if [ "$base_tested" = 0 ]; then
    :
  elif [ "${#seeds[@]}" -gt 0 ]; then
    log "seeding the VM with the current pin's builds (${#seeds[@]} closures, in the background)"
    spot_copy_to "${seeds[@]}" >"$RUN/vm-seed.log" 2>&1 &
    VM_SEED_PID=$!
  else
    note "The current pin's Ravel was not in the local store; the baseline cloud test compiled it on the VM."
  fi
  return 0
}

# vm_build ATTR LOG: nix build on the VM, detached there so a dropped SSH connection doesn't stop it;
# prints the out path. 1 if the build failed, 70 if the VM couldn't be reached.
vm_build() {
  local attr=$1 logf=$2 r="" misses=0
  # shellcheck disable=SC2016 # expanded on the VM
  "${VMSSH[@]}" "cd nightly/src && rm -f ../$attr.rc && setsid nohup bash -c 'nix build .#$attr --no-link --print-out-paths -L > ../$attr.out 2> ../$attr.log; echo \$? > ../$attr.rc' >/dev/null 2>&1 < /dev/null &" \
    || return 70
  while [ -z "$r" ]; do
    sleep 30
    if ! r=$("${VMSSH[@]}" "cat nightly/$attr.rc 2>/dev/null || true"); then
      misses=$((misses + 1)); r=""
      [ "$misses" -lt 10 ] || return 70
    fi
  done
  "${VMSSH[@]}" "cat nightly/$attr.log" > "$logf" 2>/dev/null
  [ "$r" = 0 ] || return 1
  "${VMSSH[@]}" "tail -n1 nightly/$attr.out"
}

vm_copy_back() {
  # This VM's ephemeral Nix key is separate from the release key. Trust it for
  # this copy only, after authenticating the VM via its guest attributes.
  local path pub
  for path; do [[ $path =~ ^/nix/store/[a-z0-9]{32}-[A-Za-z0-9._+-]+$ ]] || return 1; done
  pub=$("${VMSSH[@]}" 'set -e; umask 077
    if [ ! -f nightly/key ]; then nix key generate-secret --key-name ravel-nightly > nightly/key; fi
    nix key convert-secret-to-public < nightly/key') || return 1
  [[ $pub =~ ^ravel-nightly:[A-Za-z0-9+/]+=*$ ]] || return 1
  "${VMSSH[@]}" "nix store sign --recursive --key-file nightly/key $*" || return 1
  NIX_SSHOPTS="${SPOT_SSH[*]}" nix copy --extra-trusted-public-keys "$pub" --from "ssh-ng://$SPOT_HOST?ssh-key=$SPOT_KEY" "$@" \
    >>"$RUN/vm-copy.log" 2>&1
}

# own_vm_down: delete the VM (once), check for leftovers, and record its minutes and estimated
# cost in the report and the spend ledger (spend_settle).
own_vm_down() {
  [ -n "${SPOT_CREATED:-}${SPOT_KEYDIR:-}${SPOT_LABEL:-}" ] || { spend_settle 0; return 0; }
  [ -n "${VM_SEED_PID:-}" ] && kill "$VM_SEED_PID" 2>/dev/null
  VM_SEED_PID=""
  spot_vm_down 2>>"$RUN/vm.log"
  [ -n "${SPOT_LEFTOVERS:-}" ] && note "WARNING: instances labelled ravel-nightly=1 were still there after the run: $SPOT_LEFTOVERS"
  if [ -z "${SPOT_MINUTES:-}" ]; then
    spend_settle 0
    return 0
  fi
  local cost
  cost=$(spot_vm_cost "$SPOT_MACHINE" "$SPOT_MINUTES" "$VM_DISK")
  spend_settle "$cost"
  note "The VM ran $SPOT_MINUTES minutes; estimated cost \$$cost, from list Spot prices."
  log "VM deleted after $SPOT_MINUTES minutes (about \$$cost)"
  return 0
}

# seed_shared_builder ENGINE: after a pass on an own VM, copy the new engine to the shared builder
# and GC-root it there, so the first cloud test of main after the merge doesn't compile it again.
# Best effort, and only while the builder is already up for other users (never started for this).
seed_shared_builder() {
  local engine=$1 others
  [ -n "$engine" ] && [ -e "$engine" ] || return 0
  cloud_vm_config
  cloud_vm_configured || return 0
  others=$(find "$CLOUD_ACT" -maxdepth 1 -type f -name '[0-9]*' 2>/dev/null | grep -c .)
  if [ "$(cloud_vm_status)" != RUNNING ] || [ "$others" = 0 ]; then
    log "the shared builder is not running, so the new engine was not copied there"
    return 0
  fi
  if (
    cloud_vm_register "ravel-ladybird-nightly seed $DATE"
    trap cloud_vm_release EXIT
    exec 9>"$CLOUD_LOCK"
    flock -w "${LBN_SEED_WAIT:-600}" 9 || exit 1
    cloud_vm_start || exit 1
    # The shared builder must already trust this dedicated nightly key.
    [ -n "${RAVEL_NIGHTLY_SIGNING_KEY:-}" ] || { echo "missing RAVEL_NIGHTLY_SIGNING_KEY"; exit 1; }
    [[ $engine =~ ^/nix/store/[a-z0-9]{32}-[A-Za-z0-9._+-]+$ ]] || exit 1
    nix store sign --recursive --key-file "$RAVEL_NIGHTLY_SIGNING_KEY" "$engine" || exit 1
    local builder_opts=(-i "$CLOUD_KEY" -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o BatchMode=yes
      "${CLOUD_SSH_HOSTKEY_OPTS[@]}")
    NIX_SSHOPTS="${builder_opts[*]}" nix copy --substitute-on-destination \
      --to "ssh-ng://$CLOUD_HOST?ssh-key=$CLOUD_KEY" "$engine" 9>&- || exit 1
    cloud_nolock ssh "${builder_opts[@]}" "$CLOUD_HOST" \
      "mkdir -p ravel-gc-roots && nix-store --add-root ravel-gc-roots/ladybird-nightly-$DATE-engine --indirect -r $engine >/dev/null"
  ) >>"$RUN/seed-builder.log" 2>&1; then
    log "copied the new engine to the shared builder and rooted it there"
  else
    log "copying the new engine to the shared builder failed (see $RUN/seed-builder.log)"
  fi
  return 0
}

cleanup_worktree() {
  [ -n "${WT:-}" ] && [ -d "$WT" ] || return 0
  git -C "$ROOT" worktree remove --force "$WT" >/dev/null 2>&1 || true
  WT=""
}

# check_patches_only: --check-patches mode (also what tests/ladybird-nightly/patch-queue-e2e.sh runs).
check_patches_only() {
  [ -d "$SOURCE" ] || { echo "ladybird-nightly: --check-patches needs --source DIR" >&2; return 2; }
  if [ "$APPLY_DROPS" = 1 ] && { [ -z "$RAVEL_ARG" ] || [ -z "$ENGINE_ARG" ]; }; then
    echo "ladybird-nightly: --apply-drops needs --ravel and --engine (built without the patches that don't apply): a drop must rest on a test that ran" >&2
    return 2
  fi
  local dir=${PATCH_DIR:-$ROOT/pins/ladybird-patches} tmp name state _d test decision why _u rc f
  if [ -z "$PATCH_DIR" ] && [ "${#FIRST_PATCHES[@]}" = 0 ]; then
    for f in "$ROOT"/pins/patches/*.patch; do [ -e "$f" ] && FIRST_PATCHES+=("$f"); done
  fi
  tmp=$(mktemp -d "${TMPDIR:-/tmp}/lbn-check-XXXXXX")
  mkdir -p "$tmp/patches"
  cp "$dir"/[0-9][0-9][0-9][0-9]-*.patch "$tmp/patches/" 2>/dev/null || true
  lbn_check_headers "$dir" "$tmp/headers.txt"
  lbn_check_queue "$SOURCE" "$dir" "$tmp/check.tsv" "${FIRST_PATCHES[@]}" || { rm -rf "$tmp"; return 12; }
  LBN_TEST_APPLIED=0 RAVEL_OUT=$RAVEL_ARG LADYBIRD_OUT=$ENGINE_ARG lbn_resolve_queue "$tmp/patches" "$tmp/check.tsv" "$tmp/queue.tsv" "$tmp/logs"
  rc=$?
  printf '%-36s %-9s %-5s %-5s %s\n' patch state test decision why
  while IFS=$'\t' read -r name state test decision why _u; do
    printf '%-36s %-9s %-5s %-5s %s\n' "$name" "$state" "$test" "$decision" "$why"
    if [ "$APPLY_DROPS" = 1 ] && [ "$decision" = drop ]; then
      rm -f "$dir/$name"
    fi
  done < "$tmp/queue.tsv"
  if [ -s "$tmp/headers.txt" ]; then
    echo "incomplete patch headers (pins/ladybird-patches/README.md):"
    sed 's/^/  /' "$tmp/headers.txt"
    rc=10
  fi
  rm -rf "$tmp"
  return "$rc"
}

# On one line, so bash has read the exit before main runs: editing this file during a run is safe.
main "$@"; exit $?
