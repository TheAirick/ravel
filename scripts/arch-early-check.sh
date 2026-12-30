#!/usr/bin/env bash
# Does Ravel still compile on today's Arch Linux? An early warning in about 5 to 7 minutes on the cloud builder,
# before scripts/build-release-assets.sh finds out half an hour into a release (RAV-347: Arch moved to OpenSSL 4).
#
#   scripts/arch-early-check.sh [--rev REV | --worktree] [--logs DIR] [--host USER@HOST [--key FILE] [--no-lock]]
#
#   --rev REV      commit to check (default HEAD). Only committed files are sent.
#   --worktree     send the working tree as it is (tracked and untracked files, not ignored ones).
#   --logs DIR     where the logs and result.txt go (default ~/.cache/ravel/arch-early-check, replaced each run).
#   --host U@H     another SSH machine with Nix and sudo instead of the cloud builder; no VM start/stop.
#   --key FILE     SSH key for --host.
#   --no-lock      with --host and --key (not the shared builder's key): don't wait for cloud-build.lock.
#
# What it does there: a clean Arch container with today's packages (the ones packaging/aur/ravel-browser/PKGBUILD
# asks for), a plain copy in it of the Ladybird engine that Nix already built on that machine, and then the
# PKGBUILD's own commands for the browser and for the Rust programs and their tests, with the compiler flags makepkg
# uses. After an error it goes on, so one run names every file that doesn't compile.
#
# What it can't see: whether the engine itself still builds on Arch (it takes Nix's), and whether the finished
# package installs and runs. For that: scripts/build-release-assets.sh --only arch, about 30 minutes.
#
# It needs the engine of that commit on the machine; it never builds one. After a scripts/cloud-test.sh of the
# commit, or any commit with the same Ladybird, it is there.
#
# Everything it makes on the machine is removed when it ends, also when it is stopped halfway: the machine notices
# when this side goes away (Ctrl-C, killed, no network) and cleans up by itself; after 25 minutes it gives up and
# cleans up too. Only a machine that is switched off halfway keeps something, and the next run removes that.
# The Arch starting system it downloads (about 150 MB) is kept, shared with scripts/build-release-assets.sh.
#
# The last line is the result, for automation: arch-early-check: result=<r> exit=<n> <in plain words>
#   0    compiles: the browser and the Rust programs compile and the Rust tests pass
#   10   broken: Ravel doesn't build on today's Arch
#   12   not-checked: the machine, a download or the missing engine is the reason; nothing is known about Ravel
#   75   not-checked: the cloud lock could not be taken
#   2    usage     130, 143   stopped
# Cloud VM configuration, lock and ref-count: scripts/lib/cloud-vm.sh.
set -uo pipefail

# Everything runs inside main(), so editing this file during a run can't change what runs.
main() {
  local ROOT REV=HEAD WORKTREE=0 LOGS="$HOME/.cache/ravel/arch-early-check" HOST="" HOST_KEY="" NO_LOCK=0
  ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
  while [ $# -gt 0 ]; do
    case "$1" in
      --rev|--logs|--host|--key)
        [ -n "${2:-}" ] || { echo "arch-early-check: $1 needs a value" >&2; return 2; }
        case "$1" in --rev) REV=$2 ;; --logs) LOGS=$2 ;; --host) HOST=$2 ;; --key) HOST_KEY=$2 ;; esac
        shift 2 ;;
      --worktree) WORKTREE=1; shift ;;
      --no-lock) NO_LOCK=1; shift ;;
      -h|--help) sed -n '2,/^set -uo/p' "$0" | sed '$d; s/^# \{0,1\}//'; return 0 ;;
      *) echo "arch-early-check: unknown argument: $1 (see --help)" >&2; return 2 ;;
    esac
  done
  if [ "$NO_LOCK" = 1 ] && { [ -z "$HOST" ] || [ -z "$HOST_KEY" ]; }; then
    echo "arch-early-check: --no-lock needs --host and --key" >&2
    return 2
  fi
  local SHA LABEL
  SHA=$(git -C "$ROOT" rev-parse --verify --quiet "$REV^{commit}") \
    || { echo "arch-early-check: unknown revision $REV" >&2; return 2; }
  LABEL=$(git -C "$ROOT" rev-parse --short "$SHA")
  [ "$WORKTREE" = 0 ] || LABEL="worktree-$LABEL"
  mkdir -p "$LOGS" && LOGS=$(cd "$LOGS" && pwd) \
    || { result 12 "the log folder $LOGS could not be made"; return 12; }

  # shellcheck source=scripts/lib/cloud-vm.sh
  . "$ROOT/scripts/lib/cloud-vm.sh"
  cloud_vm_config
  # Read by on_exit after main's locals are gone: global.
  T=$(mktemp -d "${TMPDIR:-/tmp}/ravel-arch-check-XXXXXX") || { result 12 "no temporary folder"; return 12; }
  SSH_PID="" SEND_PID=""
  trap on_exit EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP

  # ---- the files to send: the source and the script that runs there --------------------------------
  mkdir -p "$T/send/src"
  if [ "$WORKTREE" = 1 ]; then
    git -C "$ROOT" ls-files -z -co --exclude-standard | tar -C "$ROOT" --null -T - -cf - | tar -C "$T/send/src" -xf -
  else
    git -C "$ROOT" archive --format=tar "$SHA" | tar -C "$T/send/src" -xf -
  fi || { result 12 "the source could not be packed"; return 12; }
  { echo 'set -uo pipefail'; cat "$ROOT/scripts/lib/arch-container.sh"; remote_part; } > "$T/send/runner.sh" \
    && tar -C "$T/send" -cf "$T/send.tar" . \
    || { result 12 "the files to send could not be packed"; return 12; }

  # ---- the machine -------------------------------------------------------------------------------------
  local KEY=${HOST_KEY:-$CLOUD_KEY}
  local SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ConnectTimeout=10
    -o ServerAliveInterval=15 -o ServerAliveCountMax=4)
  [ -f "$KEY" ] && SSH_OPTS+=(-i "$KEY")
  [ -n "$HOST" ] && [ -n "$HOST_KEY" ] && SSH_OPTS+=(-o UserKnownHostsFile="$(dirname "$HOST_KEY")/known_hosts")
  if [ -z "$HOST" ]; then
    cloud_vm_configured || { result 12 "no cloud machine is configured (scripts/lib/cloud-vm.sh)"; return 12; }
    cloud_vm_register "ravel-arch-early-check $LABEL"
    cloud_vm_lock
    cloud_vm_start || { result 12 "the cloud machine $CLOUD_VM could not start"; return 12; }
    HOST=$CLOUD_HOST
    SSH_OPTS+=("${CLOUD_SSH_HOSTKEY_OPTS[@]}")
  elif [ "$NO_LOCK" = 0 ]; then
    cloud_vm_lock
  elif [ "$(readlink -f "$HOST_KEY")" = "$(readlink -f "$CLOUD_KEY")" ]; then
    echo "arch-early-check: --no-lock refused with the shared builder's key" >&2
    return 2
  fi
  # Only clear the previous logs once we have our turn. Never read a verdict from this shared folder.
  rm -f "$LOGS"/{result.txt,errors.txt,progress.log,versions.txt,packages.log,engine.log,shell.log,rust.log} \
    || { result 12 "could not clear the old logs"; return 12; }
  local SSH=(cloud_nolock ssh "${SSH_OPTS[@]}" "$HOST") ok=0
  for _ in $(seq 1 "${ARCH_CHECK_SSH_TRIES:-30}"); do
    if "${SSH[@]}" true < /dev/null 2>/dev/null; then ok=1; break; fi
    sleep 5
  done
  [ "$ok" = 1 ] || { result 12 "the machine $HOST does not answer"; return 12; }

  # ---- the run ---------------------------------------------------------------------------------------
  # One connection does it all. Its input is first the files, then nothing for as long as this script lives: when
  # the input ends, for whatever reason, the other side stops and cleans up. Its output is the logs, as a tar.
  # BASE is shared with scripts/build-release-assets.sh, so the two never run there at the same time.
  local RUN size rc=0 STOP=0
  RUN="ravel-release-build/runs/arch-check-$LABEL-$(date +%Y%m%d-%H%M%S)-$$"
  size=$(stat -c %s "$T/send.tar")
  trap 'STOP=130' INT
  trap 'STOP=143' TERM
  trap 'STOP=129' HUP
  mkfifo "$T/input" || { result 12 "no pipe in $T"; return 12; }
  echo "arch-early-check: checking $LABEL on $HOST" >&2
  "${SSH[@]}" "R=\"\$HOME/$RUN\"; mkdir -p \"\$R\" && head -c $size | tar -m -C \"\$R\" -xf - \
    && exec bash \"\$R/runner.sh\" \"\$R\"; rm -rf \"\$R\"; exit 70" < "$T/input" > "$T/out.tar" 7>&- &
  SSH_PID=$!
  exec 7> "$T/input"
  cat "$T/send.tar" >&7 2>/dev/null 9>&- &
  SEND_PID=$!
  # Even a connection that exited before we got here has a status to collect.
  if [ "$STOP" = 0 ]; then wait "$SSH_PID"; rc=$?; fi
  # Once SSH has returned, a later interrupt must still stop publication.
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP
  if [ "$STOP" != 0 ]; then
    echo "arch-early-check: stopping; the machine cleans up first" >&2
    end_run
    leftovers "$RUN" "${SSH[@]}"
    result "$STOP" "stopped before it was done"
    return "$STOP"
  fi
  end_run
  local code words id file reply="$T/reply/out"
  # Only accept one complete record from this exact runner. A partial tar can already
  # contain result.txt, and even a complete archive cannot override an SSH failure.
  if ! { [ "$rc" = 0 ] && mkdir "$T/reply" &&
         python3 "$ROOT/scripts/lib/receive_artifacts.py" arch "$T/reply" < "$T/out.tar" 2>/dev/null &&
         [ -f "$reply/result.txt" ] && [ ! -L "$reply/result.txt" ] &&
         IFS=$'\t' read -r code id words < "$reply/result.txt" &&
         [[ $code =~ ^(0|10|12)$ && $id == "${RUN##*/}" && $words =~ [^[:space:]] && $words != *$'\t'* ]] &&
         printf '%s\t%s\t%s\n' "$code" "$id" "$words" | cmp -s - "$reply/result.txt"; }; then
    leftovers "$RUN" "${SSH[@]}"
    result 12 "the machine gave no valid result for this run (connection exit $rc)"
    return 12
  fi
  for file in errors.txt progress.log versions.txt packages.log engine.log shell.log rust.log; do
    [ -f "$reply/$file" ] && [ ! -L "$reply/$file" ] || continue
    cp -P --remove-destination "$reply/$file" "$LOGS/$file" || { result 12 "could not save $file"; return 12; }
  done
  if [ ! -L "$reply/errors.txt" ] && [ -s "$reply/errors.txt" ]; then
    echo "What the compilers said (all of it: $LOGS):"
    # receive_artifacts.py strips terminal escape sequences and control bytes from errors.txt.
    sed 's/^/  /' "$reply/errors.txt"
  fi
  result "$code" "$words"
  return "$code"
}

# result CODE WORDS: the last line, and result.txt for a caller.
result() {
  local r=not-checked
  case "$1" in 0) r=compiles ;; 10) r=broken ;; 129|130|143) r=stopped ;; esac
  [ ! -d "${LOGS:-}" ] || printf '%s\t%s\n' "$1" "$2" > "$LOGS/result.txt"
  echo "arch-early-check: result=$r exit=$1 $2"
}

# end_run: close the run's input, so the other side ends if it hasn't yet, and wait until it has cleaned up (at most
# 2 minutes). The lock and the VM are only given up after this.
end_run() {
  [ -z "${SEND_PID:-}" ] || kill "$SEND_PID" 2>/dev/null
  SEND_PID=""
  exec 7>&-
  [ -n "${SSH_PID:-}" ] || return 0
  local i
  for i in $(seq 1 240); do
    kill -0 "$SSH_PID" 2>/dev/null || break
    [ "$i" != 240 ] || kill "$SSH_PID" 2>/dev/null
    sleep 0.5
  done
  wait "$SSH_PID" 2>/dev/null
  SSH_PID=""
}

# leftovers RUN SSH...: after a run that ended badly, wait until nothing of it runs there any more (it holds
# run.lock until it has cleaned up), and say so if its folder is still there.
leftovers() {
  local run=$1 out
  shift
  # shellcheck disable=SC2029 # $run is meant to be filled in here
  out=$("$@" "cd ravel-release-build 2>/dev/null || exit 0; flock -w 90 run.lock true; [ ! -e \"\$HOME/$run\" ] || echo left" \
          < /dev/null 2>/dev/null) || out=unknown
  case "$out" in
    "") ;;
    left) echo "arch-early-check: ~/$run is still on the machine; the next run removes it" >&2 ;;
    *) echo "arch-early-check: could not see whether ~/$run is gone; the next run removes it" >&2 ;;
  esac
}

# shellcheck disable=SC2329 # the EXIT trap
on_exit() {
  local rc=$?
  [ "$rc" != 75 ] || result 75 "the lock of the cloud machine could not be taken"
  end_run
  [ -z "${T:-}" ] || rm -rf "$T"
  cloud_vm_release
}

# remote_part: what runs on the machine, after scripts/lib/arch-container.sh. Its argument is its own folder; its
# output is a tar of out/ (the logs); what it prints for people goes to stderr.
remote_part() {
  cat <<'REMOTE'
RUN=$1
BASE=$(dirname "$(dirname "$RUN")")
CACHE=$BASE/cache
SRC=$RUN/src
OUT=$RUN/out
ARCH=$RUN/arch-build
ROOTFS=$ARCH/rootfs/root.x86_64
WORK=$ARCH/work
export NIX_CONFIG="experimental-features = nix-command flakes"

main() {
  # Fd 5 is the connection's input, which ends when the other side goes away. Nothing else may read it, and nothing
  # may die of writing to a connection that is gone (an empty handler, unlike ignoring, is not inherited).
  exec 5<&0 < /dev/null
  exec 3>&1 4>&2 1>&2
  trap : PIPE
  STOPPED="" WORK_PID="" WATCH_PID=""
  trap 'STOPPED=${STOPPED:-stopped}' TERM INT HUP
  mkdir -p "$CACHE" "$OUT"
  # One run at a time in $BASE. The caller holds the cloud lock, so this only waits for a run that is cleaning up.
  exec 8>"$BASE/run.lock"
  watch_connection &
  WATCH_PID=$!
  local i=0
  until flock -n 8; do
    i=$((i + 1))
    if [ "$i" -gt 300 ] || [ -n "$STOPPED" ]; then
      say 12 "another run on the machine did not end"
      finish
    fi
    sleep 1
  done
  sweep_run_dirs 'arch-check-*'
  WORKSPACE_LEAK=0 # what an earlier run left is not this run's fault
  SHMEM_START=$(shmem_mb)

  if [ -z "$STOPPED" ]; then
    # In a process group of its own, so that all of it can be stopped at once.
    set -m
    check > "$OUT/progress.log" 2>&1 3>&- 5<&- 8>&- &
    WORK_PID=$!
    set +m
    while kill -0 "$WORK_PID" 2>/dev/null && [ -z "$STOPPED" ]; do wait "$WORK_PID"; done
  fi
  [ -z "$STOPPED" ] || say 12 "$(cat "$OUT/why-stopped" 2>/dev/null || echo "stopped before it was done")"
  [ -s "$OUT/result.txt" ] || say 12 "the check ended without a result (see progress.log)"
  finish
}

# watch_connection: ask the run to stop when its connection ends, or when it takes too long.
watch_connection() {
  exec 3>&- 4>&- 8>&- > /dev/null 2>&1
  timeout "${ARCH_CHECK_LIMIT:-1500}" cat <&5
  [ $? != 124 ] || echo "it took longer than $((${ARCH_CHECK_LIMIT:-1500} / 60)) minutes" > "$OUT/why-stopped"
  kill -TERM $$
}

# finish: stop what still runs, undo every mount, send the logs, delete everything, end.
finish() {
  local p i
  trap '' TERM INT HUP
  [ -z "$WATCH_PID" ] || { pkill -P "$WATCH_PID"; kill "$WATCH_PID"; } 2>/dev/null
  [ -z "$WORK_PID" ] || sudo kill -TERM -- "-$WORK_PID" 2>/dev/null
  for i in $(seq 1 20); do
    p=$(procs_inside "$ARCH")
    [ -n "$p" ] || break
    # shellcheck disable=SC2086 # one PID per word
    if [ "$i" -lt 6 ]; then sudo kill -TERM $p; else sudo kill -KILL $p; fi 2>/dev/null
    sleep 0.5
  done
  [ -z "$WORK_PID" ] || sudo kill -KILL -- "-$WORK_PID" 2>/dev/null
  # Taken from the machine, not from what the check wrote down: it may have been stopped between the two.
  ARCH_CONTAINERS=("$ROOTFS")
  mapfile -t CLEANUP_MOUNTS < <(mounts_in "$ARCH" | tac)
  CLEANUP_DIRS=("$ARCH")
  release_arch_workspace
  if [ "$WORKSPACE_LEAK" = 1 ] && [ "$(cut -f1 "$OUT/result.txt")" = 0 ]; then
    say 12 "Ravel compiles, but the check could not clean up after itself (see progress.log)"
  fi
  rm -f "$OUT/why-stopped"
  local status=0
  tar -C "$RUN" -cf - out >&3 2>/dev/null || status=70
  cd / && remove_dir "$RUN"
  exit "$status"
}

# Fd 4: the connection's stderr, for the few lines people see; everything else goes to the logs.
log() { echo "[arch-early-check $(date +%T)] $*" | tee -a "$OUT/progress.log" >&4 2>/dev/null || true; }
say() { printf '%s\t%s\t%s\n' "$1" "${RUN##*/}" "$2" > "$OUT/result.txt"; }
machine() { say 12 "$1"; exit 12; } # not Ravel's fault
broken() { say 10 "$1"; exit 10; }

# twice LOG COMMAND...: run it, at most twice (a mirror that is just being updated, a dropped download).
twice() {
  local file=$OUT/$1
  shift
  "$@" >> "$file" 2>&1 && return 0
  echo "== failed; once more" >> "$file"
  sleep "${ARCH_CHECK_RETRY_WAIT:-5}"
  "$@" >> "$file" 2>&1
}

# pkgbuild_part FROM TO: the lines of the PKGBUILD from the first that matches FROM up to the next that matches TO.
pkgbuild_part() {
  awk -v from="$1" -v to="$2" '!on && $0 ~ from {on = 1; print; next} on && $0 ~ to {exit} on' "$PKGBUILD"
}

# in_container SCRIPT: run /work/SCRIPT in the container, as the user that builds.
in_container() { sudo chroot "$ROOTFS" su - aurbuilder -c "bash /work/$1"; }

# machine_trouble LOG...: the machine ran out of something, so a failure says nothing about Ravel.
machine_trouble() {
  grep -qE 'No space left on device|Cannot allocate memory|out of memory|signal: 9|command: Killed|Killed signal|std::bad_alloc' "$@"
}

check() {
  PKGBUILD=$SRC/packaging/aur/ravel-browser/PKGBUILD
  local free jobs packages engine sdk shell_steps rust_steps test_steps
  jobs=$(nproc)

  # The PKGBUILD's own commands, so that this can't drift away from what the package does.
  shell_steps=$(pkgbuild_part '^  # 4[.] Qt Quick shell' '^  # 5[.]')
  rust_steps=$(pkgbuild_part '^  # 5[.] Rust' '^}')
  test_steps=$(pkgbuild_part '^check[(][)]' '^}' | grep -E '^  cargo test ')
  # shellcheck disable=SC2016 # the PKGBUILD's own text
  case "$shell_steps" in *'cmake -S shell'*'cmake --build "$srcdir/build-shell"'*) ;; *) shell_steps="" ;; esac
  case "$rust_steps" in *'cargo build '*) ;; *) rust_steps="" ;; esac
  local package_list
  package_list=$(python3 - "$PKGBUILD" <<'PYDEPS'
import re, shlex, sys
from pathlib import Path
text = Path(sys.argv[1]).read_text()
packages = set()
for key in ("depends", "makedepends"):
    arrays = re.findall(r"^" + key + r"=\(([^()]*)\)[ \t]*$", text, re.M)
    if len(arrays) != 1:
        sys.exit("expected one literal dependency list")
    names = shlex.split(arrays[0], comments=True)
    if not names or any(not re.fullmatch(r"[a-z0-9@._+][a-z0-9@._+-]*", name) for name in names):
        sys.exit("invalid dependency")
    packages.update(names)
print("\n".join(sorted(packages)))
PYDEPS
  ) || machine "invalid package list"
  mapfile -t packages <<< "$package_list"
  if [ -z "$shell_steps" ] || [ -z "$rust_steps" ] || [ -z "$test_steps" ] || [ -z "$package_list" ]; then
    machine "scripts/arch-early-check.sh no longer finds the build commands in packaging/aur/ravel-browser/PKGBUILD"
  fi

  free=$(df -BG --output=avail "$RUN" | tail -n 1 | tr -dc 0-9)
  [ "$free" -ge 15 ] || machine "the machine has only $free GB of disk left"
  engine=$(nix eval --raw "path:$SRC#ladybird-engine.outPath" 2>> "$OUT/engine.log") \
    || machine "Nix could not say which Ladybird engine this commit needs (see engine.log)"
  [ -e "$engine" ] \
    || machine "the Ladybird engine of this commit is not on the machine (scripts/cloud-build.sh . ladybird-engine builds it)"
  sdk=$(nix build --no-link --print-out-paths "path:$SRC#ladybird-sdk" 2>> "$OUT/engine.log") && [ -n "$sdk" ] \
    || machine "Nix could not make the engine's development files (see engine.log)"

  log "setting up a clean Arch container"
  ensure_arch_bootstrap || machine "the Arch starting system could not be downloaded"
  mkdir -p "$ARCH/rootfs" "$WORK/src"
  sudo tar --zstd -xf "$CACHE/archlinux-bootstrap-x86_64.tar.zst" -C "$ARCH/rootfs" --numeric-owner 2>> "$OUT/progress.log" \
    || machine "the Arch starting system could not be unpacked"
  cp -a "$SRC" "$WORK/src/ravel" || machine "the source could not be copied"
  (set -e; mount_arch_rootfs "$ROOTFS" "$WORK")
  mountpoint -q "$ROOTFS/work" || machine "the container could not be set up (see progress.log)"
  # A copy, never a mount: deleting the container must not be able to reach the machine's own Nix store.
  # shellcheck disable=SC2024 # the log is ours
  { nix-store -qR "$sdk" | sed 's|^/||' | sudo tar -C / -cf - -T - | sudo tar -C "$ROOTFS" -xf -; } 2>> "$OUT/engine.log" &
  local copy=$!
  init_arch_pacman "$ROOTFS" || machine "the container's package manager could not be set up"

  log "installing today's Arch packages"
  if ! twice packages.log sudo chroot "$ROOTFS" pacman -Syu --noconfirm --needed -- base-devel git sudo python "${packages[@]}"; then
    if grep -q 'target not found' "$OUT/packages.log"; then
      sed -n 's/^error: //p' "$OUT/packages.log" | grep 'target not found' | sort -u > "$OUT/errors.txt"
      broken "Arch no longer has a package that Ravel's PKGBUILD asks for"
    fi
    machine "installing the Arch packages failed (see packages.log)"
  fi
  sudo chroot "$ROOTFS" pacman -Q glibc openssl qt6-base clang cmake rust > "$OUT/versions.txt" 2>> "$OUT/progress.log"
  log "Arch today: $(paste -sd , "$OUT/versions.txt" | sed 's/,/, /g')"
  wait "$copy" || machine "copying the engine into the container failed (see engine.log)"
  ln -s "$sdk" "$WORK/src/ladybird-sdk"
  sudo chroot "$ROOTFS" useradd -m aurbuilder && sudo chroot "$ROOTFS" chown -R aurbuilder: /work \
    || machine "the container's user could not be made"

  # The same surroundings makepkg gives build() and check().
  container_script() {
    cat <<'EOS'
set -e
srcdir=/work/src
. /etc/makepkg.conf
for f in /etc/makepkg.conf.d/*.conf; do [ ! -e "$f" ] || . "$f"; done
export CFLAGS CXXFLAGS CPPFLAGS LDFLAGS RUSTFLAGS RAVEL_BUILT_WITH=Arch RAVEL_CHANNEL=Nightly
. "$srcdir/ravel/packaging/aur/ravel-browser/PKGBUILD"
cd "$srcdir/ravel"
steps() {
EOS
    # In a function, as in the PKGBUILD: its commands use `local`.
    printf '%s\n' "$@" '}' steps
  }
  container_script "export CMAKE_BUILD_PARALLEL_LEVEL=$jobs" "$shell_steps" | sudo tee "$WORK/shell-steps.sh" > /dev/null
  # The PKGBUILD's build stops at the first error; then go on with the rest, to name them all.
  sudo tee "$WORK/shell.sh" > /dev/null <<'EOS'
bash /work/shell-steps.sh
build_status=$?
if [ "$build_status" != 0 ] && [ -e /work/src/build-shell/build.ninja ]; then
  echo "== going on after the first error"
  ninja -C /work/src/build-shell -k 0
fi
exit "$build_status"
EOS
  container_script "cargo fetch --locked" | sudo tee "$WORK/fetch.sh" > /dev/null
  container_script "export CARGO_BUILD_JOBS=$(((jobs + 3) / 4))" "$rust_steps" "$test_steps" | sudo tee "$WORK/rust.sh" > /dev/null

  log "compiling the browser and the Rust programs"
  local shell_ok=1 rust_ok=1 rust
  (
    twice rust.log in_container fetch.sh || exit 3
    in_container rust.sh >> "$OUT/rust.log" 2>&1 || exit 1
  ) &
  rust=$!
  in_container shell.sh > "$OUT/shell.log" 2>&1 || shell_ok=0
  log "the browser: $([ "$shell_ok" = 1 ] && echo compiles || echo "does NOT compile")"
  wait "$rust"
  case $? in 0) ;; 3) rust_ok=3 ;; *) rust_ok=0 ;; esac
  # Cargo.lock out of date is ours; anything else that stops a download isn't.
  [ "$rust_ok" != 3 ] || ! grep -q 'lock file .* needs to be updated' "$OUT/rust.log" || rust_ok=0
  log "the Rust programs: $(case "$rust_ok" in 1) echo "compile, and their tests pass" ;; 3) echo "not checked" ;; *) echo "FAIL" ;; esac)"

  error_lines > "$OUT/errors.txt"
  if { [ "$shell_ok" = 0 ] && machine_trouble "$OUT/shell.log"; } || { [ "$rust_ok" = 0 ] && machine_trouble "$OUT/rust.log"; }; then
    machine "the machine ran out of memory or disk while compiling"
  fi
  case "$shell_ok$rust_ok" in
    11) rm -f "$OUT/errors.txt"
        say 0 "Ravel compiles on today's Arch ($(sed -n 's/^openssl /OpenSSL /p' "$OUT/versions.txt"))" ;;
    01) broken "the browser does not compile on today's Arch" ;;
    03) broken "the browser does not compile on today's Arch (the Rust programs were not checked: a download failed)" ;;
    00) broken "neither the browser nor the Rust programs build on today's Arch" ;;
    10) broken "the Rust programs do not compile, or their tests fail, on today's Arch" ;;
    *) machine "the Rust programs' libraries could not be downloaded (the browser compiles)" ;;
  esac
}

# error_lines: what the compilers, the linker, CMake and the Rust tests said was wrong, at most 40 lines.
error_lines() {
  {
    grep -hE -A 3 '^CMake Error' "$OUT/shell.log" | grep -v '^--$'
    grep -hE '(^|[: ])(fatal )?error(\[E[0-9]+\])?: |undefined (symbol|reference)|^test .* FAILED$|panicked at ' "$OUT/shell.log" "$OUT/rust.log"
  } | sed 's|/work/src/ravel/||g' | cut -c 1-300 | awk '!seen[$0]++' | head -n 40
}

main; exit $?
REMOTE
}

main "$@"; exit $?
