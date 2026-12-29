# shellcheck shell=bash
# shellcheck disable=SC2154 # the script this is sent with sets RUN, BASE and CACHE
# A clean Arch Linux container on the build machine: used by scripts/build-release-assets.sh (the packages) and
# scripts/arch-early-check.sh (does Ravel still compile on today's Arch?). Both send this file along and put it
# before their own part, so it runs there, with sudo, in bash with -e or without.
#
# The script that uses it provides:
#   BASE   its folder on the build machine      CACHE  downloads kept between runs
#   RUN    this run's own folder in $BASE/runs  log    a function that prints one line
# and calls release_arch_workspace when it ends, however it ends.
#
# pacman-key leaves a gpg-agent running inside each container. Unmounting lazily under it keeps the whole
# workspace alive (up to 20 GB of tmpfs) after the script is gone, so stop it first, unmount for real, and check
# at the end that nothing was left behind (RAV-196).
WORKSPACE_LEAK=0

# Every container, mount and temporary folder in use, so that release_arch_workspace finds them all.
ARCH_CONTAINERS=()
CLEANUP_MOUNTS=()
CLEANUP_DIRS=()

# procs_inside DIR: PIDs whose root, working directory, program or open files are in DIR.
procs_inside() {
  { sudo find /proc/[0-9]*/{root,cwd,exe,fd} -maxdepth 1 -type l \( -lname "$1" -o -lname "$1/*" \) \
      -printf '%h\n' 2>/dev/null || true; } | cut -d/ -f3 | sort -un
}

report_leak() {
  local p
  WORKSPACE_LEAK=1
  log "ERROR: $1"
  shift
  for p in "$@"; do log "  still running: PID $p ($(cat "/proc/$p/comm" 2>/dev/null || echo gone))"; done
}

# stop_arch_container ROOTFS: stop the container's own gpg-agent, and wait until nothing runs in there.
stop_arch_container() {
  local rootfs=$1 left=""
  if [ -x "$rootfs/usr/bin/gpgconf" ]; then
    sudo chroot "$rootfs" /usr/bin/gpgconf --homedir /etc/pacman.d/gnupg --kill all >/dev/null 2>&1 || true
  fi
  for _ in $(seq 1 20); do
    left=$(procs_inside "$rootfs")
    [ -n "$left" ] || return 0
    sleep 0.5
  done
  # shellcheck disable=SC2086 # one PID per word
  report_leak "processes are still running inside $rootfs" $left
}

# unmount_dir DIR: a real unmount; detaching a mount that is still in use counts as a leak.
unmount_dir() {
  mountpoint -q "$1" || return 0
  for _ in 1 2 3 4 5; do
    sudo umount "$1" 2>/dev/null && return 0
    sleep 1
  done
  report_leak "$1 is still in use; detached it"
  sudo umount -l "$1" 2>/dev/null || true
}

# mounts_in DIR: what is mounted on DIR or inside it, innermost first. (The offline test has a list of its own.)
mounts_in() {
  awk -v d="$1" 'index($2, d "/") == 1 || $2 == d {print $2}' "${ARCH_MOUNTS_FILE:-/proc/mounts}" | sort -r
}

# remove_dir DIR: delete it, unless something is still mounted in there: the container has the machine's own
# /dev and /proc mounted, and deleting through those would hit the machine itself.
remove_dir() {
  [ -e "$1" ] || return 0
  if [ -n "$(mounts_in "$1")" ]; then
    report_leak "not deleting $1: something is still mounted in it"
    return 0
  fi
  sudo chmod -R u+w "$1" 2>/dev/null || true
  sudo rm -rf "$1" 2>/dev/null || true
}

close_arch_container() {
  local rootfs=$1 m
  stop_arch_container "$rootfs"
  for m in "$rootfs/work" "$rootfs/dev/pts" "$rootfs/dev" "$rootfs/sys" "$rootfs/proc" "$rootfs"; do
    unmount_dir "$m"
  done
}

# tmpfs pages count as Shmem, so this shows whether an in-memory workspace was really given back.
shmem_mb() { awk '/^Shmem:/ {print int($2 / 1024)}' /proc/meminfo; }

check_workspace_released() {
  local left now=0
  left=$(procs_inside "$RUN/arch-build"; procs_inside "$RUN/verify-arch")
  # shellcheck disable=SC2086 # one PID per word
  [ -z "$left" ] || report_leak "processes still use the Arch workspace" $left
  for _ in $(seq 1 10); do
    now=$(shmem_mb)
    [ "$now" -gt $((SHMEM_START + 1024)) ] || break
    sleep 1
  done
  [ "$now" -le $((SHMEM_START + 1024)) ] \
    || report_leak "the in-memory workspace was not given back (shared memory ${SHMEM_START} MB before, ${now} MB now)"
  [ "$WORKSPACE_LEAK" = 1 ] \
    || log "Arch workspace released: no process left, shared memory ${SHMEM_START} MB before, ${now} MB now"
}

# sweep_run_dirs PATTERN: remove what interrupted runs left in $BASE/runs/PATTERN (unmounting first), never $RUN.
# Only while holding $BASE/run.lock, so that no other run is going on.
sweep_run_dirs() {
  local old old_rootfs m
  # shellcheck disable=SC2231 # PATTERN is a pattern on purpose
  for old in "$BASE"/runs/$1; do
    [ -e "$old" ] || continue
    [ "$old" = "$RUN" ] && continue
    for old_rootfs in "$old"/{arch-build,verify-arch}/rootfs/root.x86_64; do
      if [ -d "$old_rootfs" ]; then stop_arch_container "$old_rootfs"; fi
    done
    mounts_in "$old" | while IFS= read -r m; do
      sudo umount -l "$m" 2>/dev/null || true
    done
    remove_dir "$old"
  done
}

# release_arch_workspace: stop every container, unmount everything and delete the temporary folders.
# WORKSPACE_LEAK is 1 afterwards if something was left behind. Run it with -e off.
release_arch_workspace() {
  local i
  for i in "${ARCH_CONTAINERS[@]}"; do
    stop_arch_container "$i"
  done
  for (( i=${#CLEANUP_MOUNTS[@]}-1; i>=0; i-- )); do
    unmount_dir "${CLEANUP_MOUNTS[$i]}"
  done
  for (( i=${#CLEANUP_DIRS[@]}-1; i>=0; i-- )); do
    remove_dir "${CLEANUP_DIRS[$i]}"
  done
  [ "${#ARCH_CONTAINERS[@]}" = 0 ] || check_workspace_released
}

fetch_cached() {
  local url=$1 dest=$2
  if [ -s "$dest" ]; then
    return 0
  fi
  local tmp="${dest}.part.$$"
  curl -fsSL --proto '=https' -o "$tmp" -- "$url" || { rm -f "$tmp"; return 1; }
  mv -f "$tmp" "$dest"
}

# The builder provisions trusted distribution keyrings outside the checkout.
# Always recheck cached bytes before using them, including after mirror rotation.
verify_bootstrap() {
  local file=$1 sums=$2 expected
  expected=$(awk -v f="${file##*/}" '
    $2 == f || $2 == "*" f { print $1 }
    $1 == "SHA256" && $2 == "(" f ")" && $3 == "=" { print $4 }
  ' "$sums") || return 1
  [[ $expected =~ ^[0-9a-f]{64}$ ]] || return 1
  printf '%s  %s\n' "$expected" "$file" | sha256sum --check --status -
}

ensure_arch_bootstrap() {
  local base=https://geo.mirror.pkgbuild.com/iso/latest name=archlinux-bootstrap-x86_64.tar.zst
  local keyring=${RAVEL_ARCH_KEYRING:-/usr/share/pacman/keyrings/archlinux.gpg}
  curl -fsSL --proto '=https' -o "$RUN/sha256sums.txt" -- "$base/sha256sums.txt" || return 1
  curl -fsSL --proto '=https' -o "$RUN/$name.sig" -- "$base/$name.sig" || return 1
  if [ -f "$CACHE/$name" ] && ! verify_bootstrap "$CACHE/$name" "$RUN/sha256sums.txt"; then
    rm -f -- "$CACHE/$name" || return 1
  fi
  fetch_cached "$base/$name" "$CACHE/$name" &&
    verify_bootstrap "$CACHE/$name" "$RUN/sha256sums.txt" &&
    gpgv --keyring "$keyring" "$RUN/$name.sig" "$CACHE/$name"
}

mount_arch_rootfs() {
  local rootfs=$1 work_host=$2
  ARCH_CONTAINERS+=("$rootfs")
  sudo mount --bind "$rootfs" "$rootfs"
  CLEANUP_MOUNTS+=("$rootfs")
  sudo mkdir -p "$rootfs/work"
  sudo mount --bind /proc "$rootfs/proc"; CLEANUP_MOUNTS+=("$rootfs/proc")
  sudo mount --bind /sys "$rootfs/sys"; CLEANUP_MOUNTS+=("$rootfs/sys")
  sudo mount --bind /dev "$rootfs/dev"; CLEANUP_MOUNTS+=("$rootfs/dev")
  sudo mount --bind /dev/pts "$rootfs/dev/pts"; CLEANUP_MOUNTS+=("$rootfs/dev/pts")
  sudo mount --bind "$work_host" "$rootfs/work"; CLEANUP_MOUNTS+=("$rootfs/work")
  sudo cp -L /etc/resolv.conf "$rootfs/etc/resolv.conf"
}

init_arch_pacman() {
  local rootfs=$1
  sudo chroot "$rootfs" /bin/bash -euo pipefail -c '
    echo "Server = https://geo.mirror.pkgbuild.com/\$repo/os/\$arch" > /etc/pacman.d/mirrorlist
    sed -i "s/^#DisableSandbox/DisableSandbox/" /etc/pacman.conf || true
    grep -q "^DisableSandbox" /etc/pacman.conf || sed -i "/^\[options\]/a DisableSandbox" /etc/pacman.conf
    sed -i "s/^CheckSpace/#CheckSpace/" /etc/pacman.conf
    pacman-key --init >/dev/null 2>&1
    pacman-key --populate archlinux >/dev/null 2>&1
  '
}
