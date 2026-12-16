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
#   --base REF             Ravel commit the bump goes on top of (default: HEAD)
#   --highlights FILE      3 to 6 plain-English engine highlights, one per line, for the report and
#                          the release-notes fragment (default: counted per area)
#   --baseline-table FILE  the current pin's cloud-test table (scripts/cloud-test.sh --out) instead
#                          of testing it again; a table for the same pin and base is reused anyway
#   --no-baseline          don't test the current pin; any failing step then counts as broken
#   --skip-tests           build only (no cloud test); the verdict is then never "pass"
#   --skip-smoke           leave out scripts/ladybird-smoke.sh
#   --no-sites             smoke without real sites
#   --chaos-dir DIR        the RAV-57 chaos harness for the smoke (default: scripts/chaos)
#   --state-dir DIR        work, runs and baselines (default: ~/.cache/ravel/ladybird-nightly)
#   --keep-worktree        keep the scratch checkout of the run
#   --dry-run              resolve, update the pin and check the patch queue; build nothing
#   --own-vm               build and run both cloud tests on a throwaway GCP Spot VM of its own
#                          (scripts/lib/spot-vm.sh) instead of the shared cloud builder: no lock, no
#                          queue; ephemeral SSH key, deleted when the run ends or at --vm-duration
#   --vm-machine TYPES     machine types for --own-vm, tried in order (default
#                          t2d-standard-16,t2d-standard-8: the 8-CPU one when the project's
#                          32-CPU quota can't fit 16 more)
#   --vm-duration D        hard limit for --own-vm, GCP --max-run-duration (default 135m)
#   --vm-disk GB           boot disk for --own-vm (default 120)
#
#   --check-patches        only classify pins/ladybird-patches against the source tree --source,
#                          run the regression tests of patches that don't apply (against --ravel /
#                          --engine, exported as RAVEL_OUT / LADYBIRD_OUT), and print the decisions;
#                          --apply-drops also deletes the dropped patch files. Exit 0, or 10 if a
#                          patch stops the run.
#
# Steps: resolve the commit (a treeless mirror in the state dir has the log) -> scratch git worktree
# of --base -> scripts/update-ladybird-pin.sh -> patch queue (scripts/lib/ladybird-nightly.sh) ->
# scripts/cloud-build.sh of .#ladybird-engine, .#ravel, .#ravel-tests (each GC-rooted on the builder
# and here, under ~/.cache/ravel/gc-roots/ladybird-nightly-<date>-*) -> patch regression tests ->
# scripts/cloud-test.sh --worktree (and the same on --base for the baseline, with --copy-back) ->
# scripts/ladybird-smoke.sh on both builds -> report. Every cloud step waits for
# ~/.cache/ravel/cloud-build.lock; with --own-vm the same builds (nix build on the VM) and both
# cloud tests (scripts/cloud-test.sh --host --key --no-lock) run on the run's own VM instead, and the
# report gives its minutes and an estimated cost.
#
# Output: docs/investigations/ladybird-nightly/<date>.md and .json and
# changes/unreleased/ladybird-<date>.md (kind: engine), committed on ladybird-nightly/<date> only
# when the run passes; a copy of the report always stays in the run directory. Never pushes.
# The last line is the verdict, for automation:
#   ladybird-nightly: verdict=<v> exit=<n> branch=<b|-> report=<path>
# Exit codes:
#   0   pass (or up-to-date: the pin already is that commit)
#   10  build-broke: the engine or the shell does not build, or a patch no longer applies and
#       the bug it fixes is still there
#   11  tests-regressed: it builds, but a check that passed on the current pin fails now
#   12  infra-error: network, Nix, the cloud builder or a busy/locked state; try again later
#   2   usage
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
# shellcheck source=scripts/lib/ladybird-nightly.sh
. "$ROOT/scripts/lib/ladybird-nightly.sh"

local REV="" DATE="" BASE=HEAD HIGHLIGHTS="" BASELINE_TABLE="" NO_BASELINE=0 SKIP_TESTS=0 SKIP_SMOKE=0
local NO_SITES=0 CHAOS_DIR="" STATE="$HOME/.cache/ravel/ladybird-nightly" KEEP_WT=0 DRY_RUN=0
local CHECK_ONLY=0 SOURCE="" PATCH_DIR="" RAVEL_ARG="" ENGINE_ARG="" APPLY_DROPS=0
OWN_VM=0 VM_MACHINE=t2d-standard-16,t2d-standard-8 VM_DURATION=135m VM_DISK=120
while [ $# -gt 0 ]; do
  case "$1" in
    --rev) REV=${2:-}; shift 2 ;;
    --date) DATE=${2:-}; shift 2 ;;
    --base) BASE=${2:-}; shift 2 ;;
    --highlights) HIGHLIGHTS=$(readlink -f "${2:-}"); shift 2 ;;
    --baseline-table) BASELINE_TABLE=$(readlink -f "${2:-}"); shift 2 ;;
    --no-baseline) NO_BASELINE=1; shift ;;
    --skip-tests) SKIP_TESTS=1; shift ;;
    --skip-smoke) SKIP_SMOKE=1; shift ;;
    --no-sites) NO_SITES=1; shift ;;
    --chaos-dir) CHAOS_DIR=$(readlink -f "${2:-}"); shift 2 ;;
    --state-dir) STATE=${2:-}; shift 2 ;;
    --keep-worktree) KEEP_WT=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    --own-vm) OWN_VM=1; shift ;;
    --vm-machine) VM_MACHINE=${2:-}; shift 2 ;;
    --vm-duration) VM_DURATION=${2:-}; shift 2 ;;
    --vm-disk) VM_DISK=${2:-}; shift 2 ;;
    --check-patches) CHECK_ONLY=1; shift ;;
    --source) SOURCE=$(readlink -f "${2:-}"); shift 2 ;;
    --patch-dir) PATCH_DIR=$(readlink -f "${2:-}"); shift 2 ;;
    --ravel) RAVEL_ARG=${2:-}; shift 2 ;;
    --engine) ENGINE_ARG=${2:-}; shift 2 ;;
    --apply-drops) APPLY_DROPS=1; shift ;;
    -h|--help) sed -n '2,61p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "ladybird-nightly: unknown argument: $1 (see --help)" >&2; return 2 ;;
  esac
done

if [ "$CHECK_ONLY" = 1 ]; then
  check_patches_only
  return $?
fi

DATE=${DATE:-$(date +%F)}
[[ "$DATE" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] || { echo "ladybird-nightly: --date must be YYYY-MM-DD" >&2; return 2; }
local BRANCH="ladybird-nightly/$DATE"
mkdir -p "$STATE/runs" "$STATE/work" "$STATE/baselines" || return 12
RUN="$STATE/runs/$DATE-$(date +%H%M%S)-$$"
mkdir -p "$RUN"
WT=""
: > "$RUN/notes.txt"
META_branch=$BRANCH; META_date=$DATE
log() { echo "[ladybird-nightly $(date +%H:%M:%S)] $*" >&2; }
note() { echo "$*" >> "$RUN/notes.txt"; }

# One nightly at a time (fd 8; the cloud steps get it closed, so a leftover child can't hold it).
exec 8>"$STATE/nightly.lock"
flock -n 8 || { echo "another ladybird-nightly is running" > "$RUN/infra.txt"; finish; return $?; }

cd "$ROOT" || return 12
local BASE_SHA
BASE_SHA=$(git rev-parse --verify "$BASE^{commit}" 2>/dev/null) || { echo "ladybird-nightly: unknown --base $BASE" >&2; return 2; }
if git show-ref --verify --quiet "refs/heads/$BRANCH"; then
  echo "branch $BRANCH already exists; delete it or pass another --date" > "$RUN/infra.txt"
  finish; return $?
fi
local pin_json
pin_json=$(git show "$BASE_SHA:pins/ladybird.json") || return 12
META_old_rev=$(printf '%s' "$pin_json" | python3 -c 'import json,sys; print(json.load(sys.stdin)["rev"])')
META_old_date=$(printf '%s' "$pin_json" | python3 -c 'import json,sys; print(json.load(sys.stdin)["commit_date"])')

# ---- 1. resolve the commit ----------------------------------------------------------------------
local MIRROR="$STATE/ladybird.git" URL="https://github.com/LadybirdBrowser/ladybird"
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
git -C "$MIRROR" log --format='%H%x09%cs%x09%s' "$META_old_rev..$NEW" > "$RUN/upstream.log" 2>/dev/null \
  || note "The upstream log could not be read (the current pin is not an ancestor of the new commit)."
META_commit_count=$(grep -c . "$RUN/upstream.log")
log "bumping ${META_old_rev:0:12} ($META_old_date) -> ${NEW:0:12} ($META_new_date): $META_commit_count commits"
if [ -n "$HIGHLIGHTS" ]; then
  grep -v '^[[:space:]]*$' "$HIGHLIGHTS" > "$RUN/highlights.txt"
fi

# ---- 2. scratch checkout and the pin ------------------------------------------------------------
WT="$STATE/work/$DATE-$$"
git worktree add --quiet --detach "$WT" "$BASE_SHA" 2>"$RUN/worktree.log" \
  || { echo "could not create the scratch worktree $WT" > "$RUN/infra.txt"; finish; return $?; }
log "pin update in $WT"
local SRC
SRC=$("$ROOT/scripts/update-ladybird-pin.sh" --root "$WT" --rev "$NEW" --print-source 2>"$RUN/pin.log" | tail -n1)
if [ -z "$SRC" ] || [ ! -d "$SRC" ]; then
  echo "updating pins/ladybird.json failed (see $RUN/pin.log)" > "$RUN/infra.txt"
  finish; return $?
fi
cat "$RUN/pin.log" >&2

# ---- 3. patch queue -----------------------------------------------------------------------------
local QDIR="$WT/pins/ladybird-patches" name state detail
mkdir -p "$RUN/patches"
cp "$QDIR"/[0-9][0-9][0-9][0-9]-*.patch "$RUN/patches/" 2>/dev/null || true
lbn_check_queue "$SRC" "$QDIR" "$RUN/queue-check.tsv" \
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
  echo "ladybird-nightly: verdict=dry-run exit=0 branch=- report=-"
  return 0
fi

# ---- 4. cloud build -----------------------------------------------------------------------------
local GCROOTS="$HOME/.cache/ravel/gc-roots" attr out rc start RAVEL_NEW="" ENGINE_NEW=""
mkdir -p "$GCROOTS"
: > "$RUN/build.tsv"
local TEST_HOST=()
if [ "$OWN_VM" = 1 ]; then
  own_vm_up || { finish; return $?; }
  TEST_HOST=(--host "$SPOT_HOST" --key "$SPOT_KEY" --no-lock)
fi
for attr in ladybird-engine ravel ravel-tests; do
  start=$SECONDS
  if [ "$OWN_VM" = 1 ]; then
    log "build .#$attr on the run's own VM"
    out=$(vm_build "$attr" "$RUN/build-$attr.log")
    rc=$?
    [ "$rc" = 0 ] && [ -n "$out" ] && [ "$attr" != ravel-tests ] && { vm_copy_back "$out" || rc=70; }
  else
    log "cloud build .#$attr (waits for the shared lock)"
    # pipefail: the status is cloud-build.sh's when it fails.
    out=$("$ROOT/scripts/cloud-build.sh" "$WT" "$attr" 2>"$RUN/build-$attr.log" 8>&- | tail -n1)
    rc=$?
  fi
  [ "$rc" = 0 ] && [ -z "$out" ] && rc=1
  printf '%s\t%s\t%s\t%s\n' "$attr" "$rc" $((SECONDS - start)) "$out" >> "$RUN/build.tsv"
  if [ "$rc" != 0 ]; then
    note "Last lines of the .#$attr build log:"
    tail -n 25 "$RUN/build-$attr.log" | sed 's/^/    /' >> "$RUN/notes.txt"
    finish; return $?
  fi
  nix-store --add-root "$GCROOTS/ladybird-nightly-$DATE-$attr" --indirect --realise "$out" >/dev/null 2>&1 \
    || note "Could not GC-root $out locally."
  case "$attr" in
    ladybird-engine) ENGINE_NEW=$out ;;
    ravel) RAVEL_NEW=$out ;;
  esac
done

# ---- 5. patch regression tests ------------------------------------------------------------------
if [ -s "$RUN/queue-check.tsv" ]; then
  log "running the patch regression tests"
  RAVEL_OUT=$RAVEL_NEW LADYBIRD_OUT=$ENGINE_NEW lbn_resolve_queue "$RUN/patches" "$RUN/queue-check.tsv" \
    "$RUN/queue.tsv" "$RUN/patch-tests"
  local qrc=$?
  while IFS=$'\t' read -r name state _ decision why _; do
    log "patch $name: $decision ($why)"
    [ "$decision" = drop ] && note "Dropped $name: $why."
    [ "$decision" = stop ] && echo "patch $name: $why (log: $RUN/patch-tests/$name.log)" >> "$RUN/patch_stop.txt"
  done < "$RUN/queue.tsv"
  if [ "$qrc" = 10 ]; then
    finish; return $?
  fi
fi

# ---- 6. full cloud test, new pin and current pin ------------------------------------------------
if [ "$SKIP_TESTS" = 1 ]; then
  # shellcheck disable=SC2034 # read by finish() as ${!name}
  META_tests_skipped=1
  note "The cloud test was skipped (--skip-tests)."
else
  log "full cloud test of the new pin"
  (cd "$WT" && "$WT/scripts/cloud-test.sh" --worktree "${TEST_HOST[@]}" --out "$RUN/tests-new.md") \
    > "$RUN/cloud-test-new.log" 2>&1 8>&-
  echo $? > "$RUN/test_rc.txt"
  local cached="$STATE/baselines/${META_old_rev:0:12}-${BASE_SHA:0:12}.md"
  if [ -n "$BASELINE_TABLE" ]; then
    cp "$BASELINE_TABLE" "$RUN/tests-base.md"
    META_baseline_label="the current pin's table from $(basename "$BASELINE_TABLE")"
  elif [ "$NO_BASELINE" = 1 ]; then
    META_baseline_label=""
    note "No baseline (--no-baseline): every failing step counts as broken."
  elif [ -s "$cached" ]; then
    cp "$cached" "$RUN/tests-base.md"
    META_baseline_label="the current pin (${META_old_rev:0:12}) on Ravel ${BASE_SHA:0:12}, from an earlier run"
  else
    log "full cloud test of the current pin (baseline)"
    if [ -n "${VM_SEED_PID:-}" ]; then
      wait "$VM_SEED_PID" || note "Seeding the VM with the current pin's builds failed (see vm-seed.log)."
      VM_SEED_PID=""
    fi
    (cd "$WT" && "$WT/scripts/cloud-test.sh" --rev "$BASE_SHA" "${TEST_HOST[@]}" --copy-back --out "$RUN/tests-base.md") \
      > "$RUN/cloud-test-base.log" 2>&1 8>&-
    local brc=$?
    # shellcheck disable=SC2034 # META_* are read by finish() as ${!name}
    if [ -s "$RUN/tests-base.md" ] && ! grep -q '^| nix build .* | FAIL ' "$RUN/tests-base.md"; then
      cp "$RUN/tests-base.md" "$cached"
      META_baseline_label="the current pin (${META_old_rev:0:12}) on Ravel ${BASE_SHA:0:12}, tested in this run"
    else
      rm -f "$RUN/tests-base.md"
      note "The baseline cloud test of the current pin did not finish (exit $brc); results are compared with nothing."
    fi
  fi
fi

# The smoke runs here, so the VM can go now.
[ "$OWN_VM" = 1 ] && own_vm_down

# ---- 7. smoke -----------------------------------------------------------------------------------
if [ "$SKIP_SMOKE" = 0 ]; then
  local smoke_args=()
  [ "$NO_SITES" = 1 ] && smoke_args+=(--no-sites)
  [ -n "$CHAOS_DIR" ] && smoke_args+=(--chaos-dir "$CHAOS_DIR")
  log "smoke on the new pin"
  "$ROOT/scripts/ladybird-smoke.sh" --ravel "$RAVEL_NEW" --out "$RUN/smoke-new.md" --logs "$RUN/smoke-new" \
    "${smoke_args[@]}" > "$RUN/smoke-new.log" 2>&1
  local RAVEL_BASE=""
  RAVEL_BASE=$(sed -n 's/^RAVEL_OUT=//p' "$RUN/cloud-test-base.log" 2>/dev/null | tail -n1)
  if [ -z "$RAVEL_BASE" ]; then
    RAVEL_BASE=$(nix eval --raw "git+file://$ROOT?rev=$BASE_SHA#ravel.outPath" 2>/dev/null)
  fi
  if [ -n "$RAVEL_BASE" ] && [ -x "$RAVEL_BASE/bin/ravel-shell" ]; then
    log "smoke on the current pin"
    "$ROOT/scripts/ladybird-smoke.sh" --ravel "$RAVEL_BASE" --out "$RUN/smoke-base.md" --logs "$RUN/smoke-base" \
      "${smoke_args[@]}" > "$RUN/smoke-base.log" 2>&1
  else
    note "The current pin's Ravel is not in the local store, so smoke results are not compared."
  fi
else
  note "The smoke was skipped (--skip-smoke)."
fi

finish
return $?
}

# finish: assemble the facts, write the report (and on pass the commit), print the verdict.
finish() {
  local k facts="$RUN/facts.json" verdict code reason report_md report_json frag
  [ "${OWN_VM:-0}" = 1 ] && own_vm_down
  {
    for k in date branch old_rev old_date new_rev new_date commit_count baseline_label up_to_date tests_skipped; do
      local v="META_$k"
      [ -n "${!v:-}" ] && printf '%s=%s\n' "$k" "${!v}"
    done
  } > "$RUN/meta.env"
  IFS=$'\t' read -r verdict code reason < <(lbn_py assemble "$RUN" --out "$facts")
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
      if [ -s "$RUN/highlights.txt" ] || [ -s "$RUN/fragment.md" ]; then
        echo
        echo "Engine highlights:"
        grep '^- ' "$RUN/fragment.md"
      fi
      echo
      echo "Report: docs/investigations/ladybird-nightly/$META_date.md"
    } > "$msg"
    if git -C "$WT" switch --quiet -c "$META_branch" \
      && git -C "$WT" add -A pins/ladybird.json pins/ladybird-patches "docs/investigations/ladybird-nightly" changes/unreleased \
      && git -C "$WT" commit --quiet -F "$msg"; then
      branch_out=$META_branch
      report_out="docs/investigations/ladybird-nightly/$META_date.md on $META_branch (copy: $RUN/report.md)"
    else
      verdict=infra-error; code=12
      echo "ladybird-nightly: committing the bump failed" >&2
    fi
  fi
  [ "${KEEP_WT:-0}" = 1 ] || cleanup_worktree
  echo "ladybird-nightly: $reason" >&2
  echo "ladybird-nightly: verdict=$verdict exit=$code branch=$branch_out report=$report_out"
  return "$code"
}

# ---- --own-vm ----------------------------------------------------------------------------------
# own_vm_up: create and provision the VM, send the scratch checkout, and seed the current pin's
# builds from the local store (in the background, while the new engine compiles), so the baseline
# cloud test doesn't compile the old engine again. Deleted by own_vm_down (finish, or the EXIT trap).
own_vm_up() {
  # shellcheck source=scripts/lib/spot-vm.sh
  . "$ROOT/scripts/lib/spot-vm.sh"
  spot_vm_init || { echo "no GCP project or gcloud for --own-vm" > "$RUN/infra.txt"; return 12; }
  trap 'own_vm_down' EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  log "creating the run's own Spot VM ($VM_MACHINE, at most $VM_DURATION)"
  spot_vm_up ravel-nightly "$VM_MACHINE" "$VM_DURATION" "$VM_DISK" 2>"$RUN/vm.log" \
    || { cat "$RUN/vm.log" >&2; echo "the Spot VM could not be created (see $RUN/vm.log)" > "$RUN/infra.txt"; return 12; }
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
  NIX_SSHOPTS="${SPOT_SSH[*]}" nix copy --no-check-sigs --from "ssh-ng://$SPOT_HOST?ssh-key=$SPOT_KEY" "$@" \
    >>"$RUN/vm-copy.log" 2>&1
}

# own_vm_down: delete the VM (once), check for leftovers, and note its minutes and estimated cost.
own_vm_down() {
  [ -n "${SPOT_CREATED:-}" ] || { [ -n "${SPOT_KEYDIR:-}" ] && spot_vm_down; return 0; }
  [ -n "${VM_SEED_PID:-}" ] && kill "$VM_SEED_PID" 2>/dev/null
  spot_vm_down 2>>"$RUN/vm.log"
  local cost
  cost=$(python3 - "${SPOT_MACHINE:-${VM_MACHINE%%,*}}" "$SPOT_MINUTES" "$VM_DISK" <<'PY'
import sys
# GCP list Spot prices, us-west1, December 2026 (per vCPU-hour, per GiB-hour); balanced PD per GB-month.
rates = {"t2d": (0.0165, 0.002212), "n2d": (0.01452, 0.001946)}
shapes = {"standard": 4, "highcpu": 1, "highmem": 8}
machine, minutes, disk = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
family, shape, cpus = machine.split("-")
cpu, ram = rates.get(family, rates["t2d"])
per_hour = int(cpus) * cpu + int(cpus) * shapes.get(shape, 4) * ram + disk * 0.10 / 730
print(f"{per_hour * minutes / 60:.2f} (at {per_hour:.2f} $/h)")
PY
  )
  note "The VM ran $SPOT_MINUTES minutes; estimated cost \$$cost, from list Spot prices."
  [ -n "${SPOT_LEFTOVERS:-}" ] && note "WARNING: instances labelled ravel-nightly=1 were still there after the run: $SPOT_LEFTOVERS"
  log "VM deleted after $SPOT_MINUTES minutes (about \$$cost)"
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
  local dir=${PATCH_DIR:-$ROOT/pins/ladybird-patches} tmp name state _d test decision why _u rc
  tmp=$(mktemp -d "${TMPDIR:-/tmp}/lbn-check-XXXXXX")
  mkdir -p "$tmp/patches"
  cp "$dir"/[0-9][0-9][0-9][0-9]-*.patch "$tmp/patches/" 2>/dev/null || true
  lbn_check_queue "$SOURCE" "$dir" "$tmp/check.tsv" || { rm -rf "$tmp"; return 12; }
  LBN_TEST_APPLIED=0 RAVEL_OUT=$RAVEL_ARG LADYBIRD_OUT=$ENGINE_ARG lbn_resolve_queue "$tmp/patches" "$tmp/check.tsv" "$tmp/queue.tsv" "$tmp/logs"
  rc=$?
  printf '%-36s %-9s %-5s %-5s %s\n' patch state test decision why
  while IFS=$'\t' read -r name state test decision why _u; do
    printf '%-36s %-9s %-5s %-5s %s\n' "$name" "$state" "$test" "$decision" "$why"
    if [ "$APPLY_DROPS" = 1 ] && [ "$decision" = drop ]; then
      rm -f "$dir/$name"
    fi
  done < "$tmp/queue.tsv"
  rm -rf "$tmp"
  return "$rc"
}

# On one line, so bash has read the exit before main runs: editing this file during a run is safe.
main "$@"; exit $?
