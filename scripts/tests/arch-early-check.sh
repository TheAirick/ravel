#!/usr/bin/env bash
# shellcheck disable=SC2015 # `cond && pass || fail`: pass never fails
# End-to-end test of scripts/arch-early-check.sh (RAV-347), offline and in seconds: the "machine" is a
# folder. A fake ssh runs the machine's part here, in a throwaway HOME; fakes of sudo, chroot, mount, pacman, nix,
# cmake, ninja and cargo stand in for the container. The PKGBUILD, the script and scripts/lib/arch-container.sh are
# the real ones, so a PKGBUILD whose build commands moved fails here.
#   scripts/tests/arch-early-check.sh
#
# It checks the exit code of every way a run can end (Ravel doesn't compile, against the machine or a download that
# fails), that the errors are named, and that nothing stays behind on the machine: after a normal end, after TERM,
# after the script here is killed outright, after the time limit, and after an earlier run that never cleaned up.
set -uo pipefail

SRC_ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
T=$(readlink -f "$(mktemp -d "${TMPDIR:-/tmp}/ravel-arch-check-test-XXXXXX")")
trap 'rm -rf "$T"' EXIT
fails=0
pass() { echo "ok   - $*"; }
fail() { echo "FAIL - $*"; fails=$((fails + 1)); }

export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid
export GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
unset RAVEL_CLOUD_LOCK_HELD
mkdir -p "$T/bin" "$T/mbin" "$T/engine"
: > "$T/key"

# ---- a small Ravel checkout with the real script and PKGBUILD -------------------------------------
R=$T/ravel
mkdir -p "$R/scripts/lib" "$R/packaging/aur/ravel-browser" "$R/shell"
cp "$SRC_ROOT/scripts/arch-early-check.sh" "$R/scripts/"
cp "$SRC_ROOT"/scripts/lib/{arch-container.sh,cloud-vm.sh,receive_artifacts.py} "$R/scripts/lib/"
cp "$SRC_ROOT/packaging/aur/ravel-browser/PKGBUILD" "$R/packaging/aur/ravel-browser/"
echo x > "$R/shell/x.cpp"
git init -q -b main "$R" && git -C "$R" add -A && git -C "$R" commit -q -m one

# ---- fakes: ssh here, the rest on the "machine" ------------------------------------------------------
cat > "$T/bin/ssh" <<'EOS'
#!/usr/bin/env bash
while [ $# -gt 0 ]; do case "$1" in -o|-i) shift 2 ;; *) break ;; esac; done
shift # the host
[ -z "${FAKE_NO_SSH:-}" ] || exit 255
cd "$M" || exit 1
export HOME=$M PATH="$FAKES/mbin:$PATH"
if [[ $* == *runner.sh* ]]; then
  if [ -n "${FAKE_PAUSE:-}" ]; then
    touch ready
    for _ in {1..200}; do [ ! -e ready ] && break; sleep 0.1; done
  fi
  case "${FAKE_REPLY:-}" in
    empty) exit 255 ;;
    dropped) bash -c "$*"; exit 255 ;;
    missing|malformed|stale|truncated)
      bash -c "$*" | tar -xf - || exit 1
      case "$FAKE_REPLY" in
        missing) rm out/result.txt ;;
        malformed) echo extra >> out/result.txt ;;
        stale) sed -i 's/arch-check-/old-/' out/result.txt ;;
        truncated) dd if=/dev/zero of=out/zzz bs=1024 count=20 2>/dev/null ;;
      esac
      tar --sort=name -cf reply.tar out
      if [ "$FAKE_REPLY" = truncated ]; then head -c -10240 reply.tar; else cat reply.tar; fi
      exit 0 ;;
  esac
fi
exec bash -c "$*"
EOS
cat > "$T/mbin/sudo" <<'EOS'
#!/usr/bin/env bash
case "$1 ${2:-}" in
  "mount "*) shift; echo "none ${*: -1} fake" >> "$ARCH_MOUNTS_FILE"; exit 0 ;;
  "umount "*) d=${*: -1}
    [ -z "${FAKE_STUCK_MOUNT:-}" ] || case "$d" in */proc) exit 1 ;; esac
    grep -vxF "none $d fake" "$ARCH_MOUNTS_FILE" > "$ARCH_MOUNTS_FILE.new"; mv "$ARCH_MOUNTS_FILE.new" "$ARCH_MOUNTS_FILE"; exit 0 ;;
  "tar --zstd") mkdir -p "$6/root.x86_64"/{etc,nix}; exit 0 ;;
  "cp -L") exit 0 ;;
  "chroot "*) shift; exec fake-chroot "$@" ;;
esac
exec "$@"
EOS
cat > "$T/mbin/fake-chroot" <<'EOS'
#!/usr/bin/env bash
root=$1; shift
work=$(dirname "$(dirname "$root")")/work
case "$*" in
  "pacman -Syu "*)
    echo "$*" >> "$M/pacman.log"
    case "${FAKE_PACMAN:-}" in
      gone) echo "error: target not found: qt6-svg"; exit 1 ;;
      down) echo "error: failed retrieving file 'core.db'"; exit 1 ;;
      flaky) [ "$(grep -c . "$M/pacman.log")" -gt 1 ] || { echo "error: failed retrieving file"; exit 1; } ;;
    esac ;;
  "pacman -Q "*) printf 'glibc 2.43-1\nopenssl 4.1.1-1\n' ;;
  "su - aurbuilder -c "*)
    # /work and /etc of the container are folders here: run copies of the scripts with those paths.
    mkdir -p "$M/scripts"
    for f in "$work"/*.sh; do
      sed "s#\([ =\"]\|^\)/work/\([a-z-]*[.]sh\)#\1$M/scripts/\2#g; s#\([ =\"]\|^\)/work/#\1$work/#g; s#/etc/makepkg#$FAKES/etc/makepkg#g" \
        "$f" > "$M/scripts/$(basename "$f").$$" && mv "$M/scripts/$(basename "$f").$$" "$M/scripts/$(basename "$f")"
    done
    exec bash "$M/scripts/${5#bash /work/}" ;;
esac
EOS
cat > "$T/mbin/nix" <<'EOS'
#!/usr/bin/env bash
case "$1" in
  eval) [ -z "${FAKE_NO_ENGINE:-}" ] && echo "$FAKES/engine" || echo "$FAKES/no-such-engine" ;;
  build) echo "$FAKES/engine" ;;
esac
EOS
printf '#!/bin/sh\necho "$2"\n' > "$T/mbin/nix-store"
# shellcheck disable=SC2016 # the fakes' own variables
printf '#!/bin/sh\ngrep -qxF "none $2 fake" "$ARCH_MOUNTS_FILE"\n' > "$T/mbin/mountpoint"
printf '#!/bin/sh\necho Avail\necho "${FAKE_DISK:-50}G"\n' > "$T/mbin/df"
cat > "$T/mbin/curl" <<'EOS'
#!/usr/bin/env bash
[ -z "$FAKE_NO_DOWNLOAD" ] || exit 22
case "${!#}" in
  */sha256sums.txt) echo "$(echo system | sha256sum | cut -d' ' -f1)  archlinux-bootstrap-x86_64.tar.zst" > "$5" ;;
  *) echo system > "$5" ;;
esac
EOS
printf '#!/bin/sh\n[ -z "$FAKE_BAD_SIGNATURE" ]\n' > "$T/mbin/gpgv"
cat > "$T/mbin/cmake" <<'EOS'
#!/usr/bin/env bash
echo "cmake $* | $CXXFLAGS" >> "$M/cmake.log"
if [ "$1" = --build ]; then
  [ -z "${FAKE_HANG:-}" ] || { echo $$ > "$M/hanging"; exec sleep 300; }
  case "${FAKE_BROWSER:-}" in
    error) echo "/work/src/ravel/shell/src/One.cpp:156:20: error: cannot initialize a variable"; exit 1 ;;
    disk) echo "fatal error: error in backend: IO failure on output stream: No space left on device"; exit 1 ;;
  esac
else
  mkdir -p "$4" && touch "$4/build.ninja"
fi
EOS
cat > "$T/mbin/ninja" <<'EOS'
#!/usr/bin/env bash
[ -z "${FAKE_NINJA_OK:-}" ] || { echo "diagnostic succeeded"; exit 0; }
echo "/work/src/ravel/shell/src/One.cpp:156:20: error: cannot initialize a variable"
[ "${FAKE_BROWSER:-}" != disk ] || { echo "error: No space left on device"; exit 1; }
printf '/work/src/ravel/shell/src/Two.cpp:9:1: error: \033[31mno such\033[0m\r\007 function\n'
exit 1
EOS
cat > "$T/mbin/cargo" <<'EOS'
#!/usr/bin/env bash
echo "cargo $*" >> "$M/cargo.log"
case "$1 ${FAKE_RUST:-}" in
  "fetch offline") echo "error: failed to download from crates.io"; exit 101 ;;
  "fetch lock") echo "error: the lock file /work/Cargo.lock needs to be updated but --locked was passed"; exit 101 ;;
  "test fail") echo "test paths::tests::one ... FAILED"; exit 101 ;;
esac
EOS
mkdir -p "$T/etc/makepkg.conf.d"
echo 'CXXFLAGS="-Werror=format-security"' > "$T/etc/makepkg.conf"
echo 'RUSTFLAGS="-Cforce-frame-pointers=yes"' > "$T/etc/makepkg.conf.d/rust.conf"
chmod +x "$T"/bin/* "$T"/mbin/*

# start NAME [ENV=VALUE...] -- [ARGS...]: run the check in the background, on a machine (folder) of its own, so that
# the runs of a part go side by side.
declare -A PIDS
start() {
  local name=$1; shift
  local vars=() options=(--no-lock --logs "$T/logs-$name")
  [ -z "${SHARED:-}" ] || options=()
  while [ "$1" != -- ]; do vars+=("$1"); shift; done
  shift
  M=$T/m-$name
  mkdir -p "$M"; touch "$M/mounts"
  OUT_FILE=$T/$name.out
  env "${vars[@]}" M="$M" FAKES="$T" ARCH_MOUNTS_FILE="$M/mounts" PATH="$T/bin:$PATH" HOME="$T/home" \
    ARCH_CHECK_SSH_TRIES=1 ARCH_CHECK_RETRY_WAIT=0 RUNIC_CLOUD_CONFIG=/dev/null RUNIC_CLOUD_ACTIVE="$T/active" \
    RUNIC_CLOUD_KEEP=1 RUNIC_GCLOUD=/bin/false RUNIC_CLOUD_KEY="$T/other-key" RAVEL_CLOUD_LOCK="$T/lock" \
    "${CHECKOUT:-$R}/scripts/arch-early-check.sh" --host fake@machine --key "$T/key" "${options[@]}" "$@" \
    > "$OUT_FILE" 2>&1 7>&- &
  PIDS[$name]=$!
}
# on NAME: the checks that follow are about that run: M is its machine, OUT_FILE what it said, PID its process.
on() { M=$T/m-$1 OUT_FILE=$T/$1.out PID=${PIDS[$1]}; }
# expect NAME DESCRIPTION EXIT RESULT WORDS: wait for that run and check how it ended.
expect() {
  local rc last
  on "$1"; shift
  wait "$PID"; rc=$?
  last=$(tail -n 1 "$OUT_FILE")
  if [ "$rc" = "$2" ] && [[ "$last" == "arch-early-check: result=$3 exit=$2 "*"$4"* ]]; then pass "$1"
  else fail "$1 (exit $rc; $last)"; sed 's/^/      /' "$OUT_FILE" | tail -n 15; fi
}
# clean DESCRIPTION: no run folder, no mount and no process left on the machine.
clean() {
  local left procs
  for _ in $(seq 1 60); do
    left=$(ls -A "$M/ravel-release-build/runs" 2>/dev/null; cat "$M/mounts")
    procs=$(find /proc/[0-9]*/cwd -maxdepth 0 -lname "$M/*" 2>/dev/null)
    [ -n "$left$procs" ] || { pass "$1: nothing is left on the machine"; return; }
    sleep 0.5
  done
  fail "$1: left on the machine: $left $procs"
}
has() { # DESCRIPTION FILE TEXT
  grep -qF -- "$3" "$2" 2>/dev/null && pass "$1" || fail "$1: no \"$3\" in $(basename "$2")"
}

# ---- 1. Ravel compiles; the PKGBUILD's own commands ran, with makepkg's flags ------------------------
start ok --
expect ok "a run where everything compiles" 0 compiles "OpenSSL 4.1.1"
clean "after a normal end"
has "the PKGBUILD's cmake command ran, with makepkg's compiler flags" "$M/cmake.log" "-DRAVEL_LADYBIRD_RUNTIME_PREFIX=/usr/lib/ravel/ladybird"
grep -q 'BUILT_WITH=Arch.*| -Werror=format-security' "$M/cmake.log" && pass "it is built the way the release is" || fail "flags: $(cat "$M/cmake.log")"
has "the Rust programs were compiled" "$M/cargo.log" "cargo build --release --locked --offline -p raveld -p ravel-cli"
has "the Rust tests ran" "$M/cargo.log" "cargo test --release --locked --offline --workspace"
has "the PKGBUILD's packages were installed" "$M/pacman.log" "qt6-shadertools"
has "the logs came back" "$T/logs-ok/versions.txt" "openssl 4.1.1-1"
[ -z "$(find "$M" -name '*.part.*')" ] && [ -s "$M/ravel-release-build/cache/archlinux-bootstrap-x86_64.tar.zst" ] \
  && pass "the download is kept for the next run" || fail "the download cache is wrong"

# A holds the normal lock while B queues. Both use the same default log folder.
SHARED=1 start first FAKE_PAUSE=1 --
for _ in {1..150}; do [ -e "$T/m-first/ready" ] && break; sleep 0.1; done
SHARED=1 start second FAKE_REPLY=empty --
for _ in {1..150}; do grep -q 'waiting for' "$T/second.out" && break; sleep 0.1; done
has "the second check queued behind the first" "$T/second.out" "waiting for"
rm -f "$T/m-first/ready"
expect first "the first check passed" 0 compiles "OpenSSL"
expect second "a lost connection cannot reuse the first success" 12 not-checked ""
has "the shared result records the failed connection" "$T/home/.cache/ravel/arch-early-check/result.txt" $'12\t'
clean "after the lost connection"
for reply in dropped missing malformed stale truncated; do start "$reply" FAKE_REPLY="$reply" --; done
for reply in dropped missing malformed stale truncated; do
  expect "$reply" "reject a $reply reply" 12 not-checked ""
  [ ! -e "$T/logs-$reply/versions.txt" ] && pass "no logs published for $reply" || fail "published $reply logs"
  clean "after a $reply reply"
done

# ---- 2. Ravel doesn't build: 10 ------------------------------------------------------------------------
start browser FAKE_BROWSER=error --
start retry FAKE_BROWSER=error FAKE_NINJA_OK=1 --
expect retry "a successful diagnostic cannot erase the failure" 10 broken "the browser does not compile"
has "the diagnostic actually succeeded" "$T/logs-retry/shell.log" "diagnostic succeeded"
start rusttest FAKE_RUST=fail --
start cargolock FAKE_RUST=lock --
start gone FAKE_PACMAN=gone --
start both FAKE_BROWSER=error FAKE_RUST=offline --
expect browser "a file that doesn't compile" 10 broken "the browser does not compile"
clean "after a compile error"
has "the first error is named" "$OUT_FILE" "shell/src/One.cpp:156:20: error: cannot initialize"
has "so is the one after it" "$OUT_FILE" "shell/src/Two.cpp:9:1: error: no such function"
expect rusttest "a Rust test that fails" 10 broken "the Rust programs do not compile"
has "the Rust test is named" "$OUT_FILE" "test paths::tests::one ... FAILED"
expect cargolock "a Cargo.lock that is out of date is ours" 10 broken "the Rust programs"
expect gone "a package that Arch no longer has" 10 broken "no longer has a package"
has "the package is named" "$OUT_FILE" "qt6-svg"
expect both "a compile error counts, even when a download fails too" 10 broken "the browser does not compile"

# ---- 3. the machine or a download: 12 ---------------------------------------------------------------------
start down FAKE_PACMAN=down --
start flaky FAKE_PACMAN=flaky --
start offline FAKE_RUST=offline --
start badsig FAKE_BAD_SIGNATURE=1 --
expect badsig "a bad bootstrap signature stops setup" 12 not-checked "could not be downloaded"
start nosystem FAKE_NO_DOWNLOAD=1 --
start disk FAKE_BROWSER=disk --
start small FAKE_DISK=3 --
start noengine FAKE_NO_ENGINE=1 --
start nossh FAKE_NO_SSH=1 --
start stuck FAKE_STUCK_MOUNT=1 --
expect down "a mirror that is down" 12 not-checked "installing the Arch packages failed"
clean "after a failed download"
[ "$(grep -c . "$M/pacman.log")" = 2 ] && pass "it was tried twice" || fail "pacman ran $(grep -c . "$M/pacman.log") times"
expect flaky "a download that works the second time" 0 compiles ""
expect offline "Rust libraries that can't be downloaded" 12 not-checked "could not be downloaded"
expect nosystem "an Arch system that can't be downloaded" 12 not-checked "could not be downloaded"
clean "after that"
expect disk "a full disk while compiling is not Ravel's fault" 12 not-checked "ran out of memory or disk"
expect small "a machine with a nearly full disk" 12 not-checked "only 3 GB"
expect noengine "an engine that isn't there is never built" 12 not-checked "engine of this commit is not on the machine"
expect nossh "a machine that doesn't answer" 12 not-checked "does not answer"
expect stuck "a mount that can't be undone is reported" 12 not-checked "could not clean up"
[ -d "$(echo "$M"/ravel-release-build/runs/*/arch-build)" ] && pass "and nothing is deleted through it" || fail "the folder with the mount was deleted"

# ---- 4. stopped halfway --------------------------------------------------------------------------------------
halfway() { # NAME: wait until that run is compiling the browser
  on "$1"
  for _ in $(seq 1 300); do [ -s "$M/hanging" ] && return 0; sleep 0.1; done
  fail "the run never got to compiling"; sed 's/^/      /' "$OUT_FILE"
}
start term FAKE_HANG=1 --
start kill FAKE_HANG=1 --
start limit FAKE_HANG=1 ARCH_CHECK_LIMIT=8 --
halfway term; kill -TERM "$PID"
halfway kill; kill -KILL "$PID"; wait "$PID" 2>/dev/null
halfway limit
expect term "TERM halfway" 143 stopped "stopped"
clean "after TERM"
on kill
clean "after the script here was killed outright"
expect limit "a run that takes too long" 12 not-checked "took longer than"
clean "after the time limit"

# ---- 5. what an interrupted run left is removed by the next one, and nothing else is ----------------------------
M=$T/m-sweep
old=$M/ravel-release-build/runs/arch-check-old
mkdir -p "$old/arch-build/rootfs/root.x86_64/proc" "$M/ravel-release-build/runs/a-release"
echo "none $old/arch-build/rootfs/root.x86_64/proc fake" > "$M/mounts"
start sweep --
expect sweep "a run after one that never cleaned up" 0 compiles ""
[ "$(ls "$M/ravel-release-build/runs")" = a-release ] && [ ! -s "$M/mounts" ] \
  && pass "the old leftovers are gone; a release's folder is not touched" || fail "runs: $(ls "$M/ravel-release-build/runs"); $(cat "$M/mounts")"

# ---- 6. the source ------------------------------------------------------------------------------------------------
cp -a "$R" "$T/moved"
sed -i 's/^  # 4\. Qt Quick shell/  # Four: Qt Quick shell/' "$T/moved/packaging/aur/ravel-browser/PKGBUILD"
CHECKOUT=$T/moved start moved -- --worktree
CHECKOUT=$T/moved start committed --
expect moved "a PKGBUILD whose build commands are not found says so" 12 not-checked "no longer finds the build commands"
expect committed "without --worktree, the commit is what counts" 0 compiles ""
"$R/scripts/arch-early-check.sh" --no-lock > /dev/null 2>&1; [ $? = 2 ] && pass "--no-lock without --host is refused" || fail "--no-lock alone"
"$R/scripts/arch-early-check.sh" --rev nonsense > /dev/null 2>&1; [ $? = 2 ] && pass "an unknown revision is refused" || fail "--rev nonsense"

# ---- 7. the release script uses the same container functions ---------------------------------------------------------
{ cat "$SRC_ROOT/scripts/lib/arch-container.sh"
  awk "/<<'REMOTE'\$/ {on = 1; next} /^REMOTE\$/ {on = 0} on" "$SRC_ROOT/scripts/build-release-assets.sh"; } > "$T/release-part.sh"
bash -n "$T/release-part.sh" && pass "the release script's part for the machine is whole" || fail "the release script's part doesn't parse"
for f in release_arch_workspace sweep_run_dirs ensure_arch_bootstrap mount_arch_rootfs init_arch_pacman close_arch_container; do
  [ "$(grep -c "^$f() {" "$T/release-part.sh")" = 1 ] && grep -qE "^ *$f( |\$)" "$T/release-part.sh" || fail "the release script: $f is missing, there twice, or not used"
done

echo
if [ "$fails" = 0 ]; then echo "arch-early-check: all checks passed"; else echo "arch-early-check: $fails check(s) failed"; fi
[ "$fails" = 0 ]
