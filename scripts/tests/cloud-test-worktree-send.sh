#!/usr/bin/env bash
# Offline checks for scripts/cloud-test.sh --worktree source-sending PIPESTATUS (RAV-464):
#   1. A failing `git ls-files` in --worktree mode aborts cleanly with exit 70 instead of
#      uploading an empty archive and continuing to the remote runner.
#   2. A succeeding --worktree send delivers both tracked and untracked files cleanly.
#
# Runs offline in ~1 second using only throwaway temp dirs and fakes; never touches real locks,
# real SSH, or real cloud VMs.
#   bash scripts/tests/cloud-test-worktree-send.sh
set -uo pipefail

main() {
  local root R M fails=0 real_git rc
  root=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
  real_git=$(command -v git) || { echo "cloud-test-worktree-send: git not found" >&2; return 77; }

  T=$(readlink -f "$(mktemp -d "${TMPDIR:-/tmp}/ravel-cloud-worktree-send-XXXXXX")") || return 70
  trap 'rm -rf "${T:-}"' EXIT

  check() {
    local name=$1; shift
    if "$@"; then echo "PASS: $name"; else echo "FAIL: $name"; fails=$((fails + 1)); fi
  }

  unset RAVEL_CLOUD_LOCK_HELD
  export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
  export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid
  export GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid

  R=$T/ravel
  mkdir -p "$R/scripts/lib" "$R/scripts/tests" "$T/bin" "$T/home" "$T/active"
  cp "$root/scripts/cloud-test.sh" "$R/scripts/cloud-test.sh"
  cp "$root"/scripts/lib/{cloud-vm.sh,test-steps.sh} "$R/scripts/lib/"
  cp "$root/scripts/tests/cloud-test-steps.sh" "$R/scripts/tests/"
  chmod +x "$R/scripts/cloud-test.sh"
  echo "tracked-content" > "$R/tracked.txt"
  "$real_git" init -q -b main "$R"
  "$real_git" -C "$R" add -A
  "$real_git" -C "$R" commit -q -m init
  echo "untracked-content" > "$R/untracked.txt"

  cat > "$T/bin/git" <<EOF
#!/usr/bin/env bash
if [ "\${FAKE_FAIL_LS_FILES:-0}" = 1 ]; then
  for a in "\$@"; do
    if [ "\$a" = "ls-files" ]; then
      echo "fatal: simulated git ls-files failure" >&2
      exit 128
    fi
  done
fi
exec "$real_git" "\$@"
EOF
  chmod +x "$T/bin/git"

  cat > "$T/bin/ssh" <<'EOF'
#!/usr/bin/env bash
while [ $# -gt 0 ]; do case "$1" in -o|-i) shift 2 ;; *) break ;; esac; done
shift # host
cd "$M" || exit 1
export HOME=$M
case "$*" in
  "cat > "*run.sh)
    touch "$M/runner-uploaded"
    cat > /dev/null
    printf '%s\n' 'echo ok' > "${*#cat > }"
    exit 0
    ;;
esac
exec bash -c "$*"
EOF
  chmod +x "$T/bin/ssh"

  # 1. Failing git ls-files must abort with exit 70 and never upload run.sh.
  M=$T/m-fail
  mkdir -p "$M"
  env M="$M" FAKE_FAIL_LS_FILES=1 PATH="$T/bin:$PATH" HOME="$T/home" \
    RAVEL_CLOUD_LOCK="$M/lock" RUNIC_CLOUD_CONFIG=/dev/null RUNIC_CLOUD_ACTIVE="$T/active" \
    RUNIC_CLOUD_KEEP=1 RUNIC_GCLOUD=/bin/false RUNIC_CLOUD_KEY="$T/no-key" \
    timeout 30 "$R/scripts/cloud-test.sh" --worktree --host fake@machine >"$M/out" 2>"$M/err"
  rc=$?
  check "failing git ls-files aborts with exit 70 (got $rc)" [ "$rc" = 70 ]
  check "failing git ls-files reports source send failure" grep -q "cloud-test: sending the source failed" "$M/err"
  check "failing git ls-files never uploads remote runner" [ ! -e "$M/runner-uploaded" ]

  # 2. Succeeding git ls-files sends both tracked and untracked files cleanly.
  M=$T/m-ok
  mkdir -p "$M"
  env M="$M" FAKE_FAIL_LS_FILES=0 PATH="$T/bin:$PATH" HOME="$T/home" \
    RAVEL_CLOUD_LOCK="$M/lock" RUNIC_CLOUD_CONFIG=/dev/null RUNIC_CLOUD_ACTIVE="$T/active" \
    RUNIC_CLOUD_KEEP=1 RUNIC_GCLOUD=/bin/false RUNIC_CLOUD_KEY="$T/no-key" \
    timeout 30 "$R/scripts/cloud-test.sh" --worktree --host fake@machine >"$M/out" 2>"$M/err"
  rc=$?
  check "succeeding --worktree send exits 0 (got $rc)" [ "$rc" = 0 ]
  check "succeeding --worktree send delivered tracked file" \
    bash -c 'grep -qx "tracked-content" "$1"/ravel-cloud-test/runs/*/src/tracked.txt' _ "$M"
  check "succeeding --worktree send delivered untracked file" \
    bash -c 'grep -qx "untracked-content" "$1"/ravel-cloud-test/runs/*/src/untracked.txt' _ "$M"

  if [ "$fails" = 0 ]; then
    echo "cloud-test-worktree-send: all checks passed"
  else
    echo "cloud-test-worktree-send: $fails check(s) failed"
  fi
  [ "$fails" = 0 ]
}

main "$@"; exit $?
