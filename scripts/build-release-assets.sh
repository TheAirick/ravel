#!/usr/bin/env bash
# Build and verify Ravel's ready-made Linux release assets from a tested commit on the cloud builder:
#   1. Native Arch Linux package:    ravel-browser-bin-<ver>-x86_64.pkg.tar.zst  (+ ravel-browser-bin.PKGBUILD, .SRCINFO)
#   2. Cross-distro portable bundle: ravel-<ver>-linux-x86_64.tar.zst (from .#ravel-portable)
# Plus SHA256SUMS and build-report.txt. Never pushes or publishes anything.
#
# Usage:
#   scripts/build-release-assets.sh --out DIR [--rev REV | --worktree]
#                                   [--only all|arch|portable] [--skip-verify]
#                                   [--host USER@HOST] [--key FILE] [--no-lock]
#
#   --out DIR      Local directory to receive the finished release assets (required).
#   --rev REV      Git commit to build (default: HEAD). Only committed files are sent.
#   --worktree     Send the working tree as it is (tracked and untracked, not ignored).
#   --only TARGET  Build all (default), arch, or portable.
#   --skip-verify  Skip clean-container install and offscreen smoke/render checks.
#   --host U@H     Build on another SSH machine with Nix (and sudo for containers) instead of
#                  the shared cloud builder; no VM start/stop.
#   --key FILE     SSH key for --host.
#   --no-lock      With --host and --key (not the shared builder's key): skip cloud-build.lock.
#
# Cloud VM configuration, lock and ref-count: see scripts/lib/cloud-vm.sh.
set -uo pipefail

main() {
  local ROOT REV=HEAD WORKTREE=0 OUT="" ONLY=all SKIP_VERIFY=0 HOST="" HOST_KEY="" NO_LOCK=0
  ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)

  while [ $# -gt 0 ]; do
    case "$1" in
      --rev) REV=$2; shift 2 ;;
      --worktree) WORKTREE=1; shift ;;
      --out) OUT=$2; shift 2 ;;
      --only) ONLY=$2; shift 2 ;;
      --skip-verify) SKIP_VERIFY=1; shift ;;
      --host) HOST=$2; shift 2 ;;
      --key) HOST_KEY=$2; shift 2 ;;
      --no-lock) NO_LOCK=1; shift ;;
      -h|--help) sed -n '2,23p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
      *) echo "build-release-assets: unknown argument: $1" >&2; return 2 ;;
    esac
  done

  if [ -z "$OUT" ]; then
    echo "build-release-assets: --out DIR is required" >&2
    return 2
  fi
  case "$ONLY" in
    all|arch|portable) ;;
    *) echo "build-release-assets: --only must be all, arch, or portable (got $ONLY)" >&2; return 2 ;;
  esac
  if [ "$NO_LOCK" = 1 ]; then
    [ -n "$HOST" ] || { echo "build-release-assets: --no-lock requires --host" >&2; return 2; }
    [ -n "$HOST_KEY" ] || { echo "build-release-assets: --no-lock requires --key" >&2; return 2; }
  fi

  cd "$ROOT" || return 2
  local SHA SHORT_SHA COMMIT_EPOCH LABEL REL_VER ARCH_PKGVER
  if [ "$WORKTREE" = 1 ]; then
    SHA=$(git rev-parse HEAD)
    SHORT_SHA=$(git rev-parse --short HEAD)
    LABEL="worktree-$SHORT_SHA"
  else
    SHA=$(git rev-parse --verify "$REV^{commit}") || { echo "build-release-assets: unknown revision $REV" >&2; return 2; }
    SHORT_SHA=$(git rev-parse --short "$SHA")
    LABEL="$SHORT_SHA"
  fi

  # Compute release version matching flake.nix / changes/nightly.json.
  REL_VER=$(python3 - "$ROOT" "$SHA" "$WORKTREE" <<'PY'
import json, re, subprocess, sys
from pathlib import Path

root = Path(sys.argv[1])
sha = sys.argv[2]
worktree = sys.argv[3] == "1"

def read_file(rel: str) -> str:
    if worktree:
        return (root / rel).read_text(encoding="utf-8")
    return subprocess.check_output(["git", "-C", str(root), "show", f"{sha}:{rel}"], text=True)

cargo = read_file("Cargo.toml")
m = re.search(r'(?m)^version\s*=\s*"([^"]+)"', cargo)
base = m.group(1) if m else "0.1.0"
nightly = json.loads(read_file("changes/nightly.json"))
num = int(nightly.get("number", 0))
print(f"{base}-nightly.{num}" if num > 0 else base)
PY
  ) || return 2
  ARCH_PKGVER=${REL_VER/-/}
  ARCH_PKGVER=${ARCH_PKGVER//-/.}

  mkdir -p "$OUT"
  OUT=$(cd "$OUT" && pwd)

  # shellcheck source=scripts/lib/cloud-vm.sh
  . "$ROOT/scripts/lib/cloud-vm.sh"
  cloud_vm_config
  local KEY=${HOST_KEY:-$CLOUD_KEY}
  RUNNER=""
  SRC_CLONE=""
  cleanup() {
    rm -f "${RUNNER:-}"
    [ -z "${SRC_CLONE:-}" ] || rm -rf "$SRC_CLONE"
    cloud_vm_release
  }
  trap cleanup EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP

  # Build from the commit itself (a one-commit clone), not from a bare copy of its files: the version
  # label in the browser, ravel and raveld comes from git (RAV-198).
  SRC_CLONE=$(mktemp -d)
  git init -q -b main "$SRC_CLONE" \
    && git -C "$SRC_CLONE" -c protocol.file.allow=always fetch -q --depth=1 --no-tags \
      --upload-pack='git -c uploadpack.allowAnySHA1InWant=true upload-pack' "file://$ROOT" "$SHA" \
    && git -C "$SRC_CLONE" reset -q --hard FETCH_HEAD \
    || { echo "build-release-assets: preparing the source commit failed" >&2; return 70; }
  if [ "$WORKTREE" = 1 ]; then
    # A working tree is never a release: the extra note makes every label say +dev.
    git -C "$SRC_CLONE" rm -rq . \
      && git -C "$ROOT" ls-files -z -co --exclude-standard | tar -C "$ROOT" --null -T - -cf - | tar -C "$SRC_CLONE" -xf - \
      && printf -- '---\nkind: smaller\n---\nTest build of a working copy.\n\nNot a release.\n' \
        > "$SRC_CLONE/changes/unreleased/RAV-198-working-copy.md" \
      && git -C "$SRC_CLONE" add -A \
      && git -C "$SRC_CLONE" -c user.name=RavelRelease -c user.email=build@ravel.local -c commit.gpgsign=false \
        commit -q -m "working copy on top of $SHORT_SHA" \
      || { echo "build-release-assets: preparing the working tree failed" >&2; return 70; }
  fi
  # What every program must call itself. Only a clean release commit may go without +dev.
  local BUILD_SHA BUILD_LABEL=$REL_VER
  BUILD_SHA=$(git -C "$SRC_CLONE" rev-parse HEAD)
  COMMIT_EPOCH=$(git -C "$SRC_CLONE" show -s --format=%ct HEAD)
  python3 "$ROOT/scripts/changelog.py" --root "$SRC_CLONE" --check-release >/dev/null 2>&1 || BUILD_LABEL="$REL_VER+dev"

  local SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 -o ServerAliveInterval=30)
  [ -f "$KEY" ] && SSH_OPTS+=(-i "$KEY")
  [ -n "$HOST_KEY" ] && SSH_OPTS+=(-o UserKnownHostsFile="$(dirname "$HOST_KEY")/known_hosts")

  if [ -z "$HOST" ]; then
    cloud_vm_configured || { echo "build-release-assets: no cloud VM configured (see scripts/lib/cloud-vm.sh)" >&2; return 69; }
    cloud_vm_register "ravel-release-assets $LABEL"
    cloud_vm_lock
    cloud_vm_start || { echo "build-release-assets: VM $CLOUD_VM could not start" >&2; return 69; }
    HOST=$CLOUD_HOST
  elif [ "$NO_LOCK" = 0 ]; then
    cloud_vm_lock
  elif [ "$(readlink -f "$HOST_KEY")" = "$(readlink -f "$CLOUD_KEY")" ]; then
    echo "build-release-assets: --no-lock refused with the shared builder's key" >&2
    return 2
  fi

  local SSH=(cloud_nolock ssh "${SSH_OPTS[@]}" "$HOST")
  local ok=0
  for _ in $(seq 1 30); do
    if "${SSH[@]}" true 2>/dev/null; then ok=1; break; fi
    sleep 5
  done
  [ "$ok" = 1 ] || { echo "build-release-assets: $HOST not reachable over SSH" >&2; return 69; }

  echo "build-release-assets: building $REL_VER ($LABEL, labelled $BUILD_LABEL, only=$ONLY) on $HOST" >&2

  local REMOTE_BASE="ravel-release-build"
  local ts RUN_DIR
  ts=$(date +%Y%m%d-%H%M%S)
  RUN_DIR="$REMOTE_BASE/runs/$LABEL-$ts-$$"
  "${SSH[@]}" "mkdir -p \"\$HOME/$RUN_DIR/src\" \"\$HOME/$RUN_DIR/out\" \"\$HOME/$REMOTE_BASE/cache\"" \
    || { echo "build-release-assets: remote directory setup failed" >&2; return 70; }

  tar -C "$SRC_CLONE" -cf - . | "${SSH[@]}" "tar -m -C \"\$HOME/$RUN_DIR/src\" -xf -"
  local st=("${PIPESTATUS[@]}")
  [ "${st[0]}" = 0 ] && [ "${st[1]}" = 0 ] || { echo "build-release-assets: sending the source commit failed" >&2; return 70; }

  RUNNER=$(mktemp)
  cat > "$RUNNER" <<'REMOTE'
#!/usr/bin/env bash
set -euo pipefail

export NIX_CONFIG="experimental-features = nix-command flakes"
BASE="$HOME/ravel-release-build"
CACHE="$BASE/cache"
RUN="$HOME/$RUN_DIR"
SRC="$RUN/src"
FLAKE="git+file://$SRC?shallow=1"
OUT="$RUN/out"
REPORT="$OUT/build-report.txt"
mkdir -p "$CACHE" "$OUT"

exec 8>"$BASE/run.lock"
flock 8

log() { echo "[release-assets] $*" | tee -a "$REPORT"; }
: > "$REPORT"

# Arch containers: pacman-key leaves a gpg-agent running inside each one. Unmounting lazily under it
# keeps the whole workspace alive (up to 20 GB of tmpfs) after the script is gone, so stop it first,
# unmount for real, and check at the end that nothing was left behind (RAV-196).
WORKSPACE_LEAK=0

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

# Sweep any old incomplete run directories left by previous interrupted runs (unmounting first).
for old in "$BASE"/runs/*; do
  [ -e "$old" ] || continue
  [ "$old" = "$RUN" ] && continue
  for old_rootfs in "$old"/{arch-build,verify-arch}/rootfs/root.x86_64; do
    if [ -d "$old_rootfs" ]; then stop_arch_container "$old_rootfs"; fi
  done
  awk -v pfx="$old/" 'index($2, pfx) == 1 || $2 == substr(pfx, 1, length(pfx)-1) {print $2}' /proc/mounts \
    | sort -r | while IFS= read -r m; do
      sudo umount -l "$m" 2>/dev/null || true
    done
  sudo chmod -R u+w "$old" 2>/dev/null || true
  sudo rm -rf "$old" 2>/dev/null || true
done

WORKSPACE_LEAK=0 # leftovers of an earlier run are reported above, but are not this run's failure
SHMEM_START=$(shmem_mb)

# Track every active container, mount or temp rootfs so EXIT cleans everything even on failure.
ARCH_CONTAINERS=()
CLEANUP_MOUNTS=()
CLEANUP_DIRS=()
cleanup() {
  local rc=$?
  set +e
  local i
  for i in "${ARCH_CONTAINERS[@]}"; do
    stop_arch_container "$i"
  done
  for (( i=${#CLEANUP_MOUNTS[@]}-1; i>=0; i-- )); do
    unmount_dir "${CLEANUP_MOUNTS[$i]}"
  done
  for (( i=${#CLEANUP_DIRS[@]}-1; i>=0; i-- )); do
    local d="${CLEANUP_DIRS[$i]}"
    [ -e "$d" ] && sudo chmod -R u+w "$d" 2>/dev/null
    [ -e "$d" ] && sudo rm -rf "$d" 2>/dev/null
  done
  if [ "${#ARCH_CONTAINERS[@]}" -gt 0 ]; then
    check_workspace_released
    if [ "$WORKSPACE_LEAK" = 1 ] && [ "$rc" = 0 ]; then
      log "ERROR: failing the run because of the leak above; the finished files are still in $OUT on this machine"
      rc=1
    fi
  fi
  exit "$rc"
}
trap cleanup EXIT

log "Ravel release assets build"
log "Version: $REL_VER (Arch pkgver: $ARCH_PKGVER, commit: $SHORT_SHA, only: $ONLY)"
BUILD_DATE=$(date -u -d "@$COMMIT_EPOCH" +%F)
log "Every program must show: $BUILD_LABEL (${BUILD_SHA:0:7}, $BUILD_DATE)"
log "Host: $(hostname) ($(uname -m), $(nproc) vCPU, $(awk '/MemTotal:/ {printf "%.1f GiB RAM", $2/1048576}' /proc/meminfo))"

# print-labels.sh PROGRAM...: what each program answers to --version, in a throwaway home.
cat > "$RUN/print-labels.sh" <<'EOF'
#!/bin/sh
H=$(mktemp -d)
mkdir -p "$H/run"
chmod 700 "$H/run"
for p in "$@"; do
  echo "$p: $(env -i HOME="$H" XDG_RUNTIME_DIR="$H/run" PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen \
    RAVEL_NO_SESSION=1 "$p" --version || echo "did not run")"
done
rm -rf "$H"
EOF

# check_labels WHERE FILE: FILE is the output of print-labels.sh for ravel, raveld and the browser. Stops
# the build unless all three show this commit's version, hash and date. Settings > About says "test
# build" exactly when the browser's version ends in +dev, so this covers it too (RAV-198).
check_labels() {
  local where=$1 file=$2 line got rev bad=0 count=0
  while IFS= read -r line; do
    count=$((count + 1))
    got=${line#*: * }
    rev=${got#* (}
    rev=${rev%%,*}
    if [ "$got" != "$BUILD_LABEL ($rev, $BUILD_DATE)" ] || [ "${#rev}" -lt 7 ] || [ "${BUILD_SHA#"$rev"}" = "$BUILD_SHA" ]; then
      log "ERROR: wrong version label in $where: $line"
      bad=1
    fi
  done < "$file"
  if [ "$bad" = 1 ] || [ "$count" != 3 ]; then
    log "ERROR: $where: expected 3 programs showing $BUILD_LABEL (${BUILD_SHA:0:7}, $BUILD_DATE), checked $count"
    return 1
  fi
  log "Version labels in $where: PASS (browser, ravel and raveld show $BUILD_LABEL (${BUILD_SHA:0:7}, $BUILD_DATE))"
}

fetch_cached() {
  local url=$1 dest=$2
  if [ -s "$dest" ]; then
    return 0
  fi
  local tmp="${dest}.part.$$"
  curl -fsSL "$url" -o "$tmp"
  mv -f "$tmp" "$dest"
}

ensure_arch_bootstrap() {
  fetch_cached \
    "https://geo.mirror.pkgbuild.com/iso/latest/archlinux-bootstrap-x86_64.tar.zst" \
    "$CACHE/archlinux-bootstrap-x86_64.tar.zst"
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

build_arch_asset() {
  log ""
  log "=== 1. Arch Linux native package (ravel-browser-bin .pkg.tar.zst + PKGBUILD + .SRCINFO) ==="
  ensure_arch_bootstrap

  local arch_tmp="$RUN/arch-build"
  mkdir -p "$arch_tmp"
  CLEANUP_DIRS+=("$arch_tmp")

  # Use tmpfs for the heavy Arch build workspace if root disk has < 35 GiB free and host has >= 24 GiB RAM.
  local free_gb ram_gb
  free_gb=$(df -BG --output=avail "$RUN" | tail -n1 | tr -dc '0-9')
  ram_gb=$(awk '/MemTotal:/ {print int($2/1048576)}' /proc/meminfo)
  local build_jobs
  build_jobs=$(nproc)
  if [ "$free_gb" -lt 35 ] && [ "$ram_gb" -ge 24 ]; then
    log "Arch build workspace: mounting 20G tmpfs (root disk free=${free_gb}G, RAM=${ram_gb}G)"
    sudo mount -t tmpfs -o "size=20G,mode=0755,uid=$(id -u),gid=$(id -g)" tmpfs "$arch_tmp"
    CLEANUP_MOUNTS+=("$arch_tmp")
    # Cap parallel C++/vcpkg jobs so compiler RSS + tmpfs never fight over 31 GiB RAM.
    [ "$build_jobs" -gt 8 ] && build_jobs=8
  else
    log "Arch build workspace: on disk (root disk free=${free_gb}G, jobs=$build_jobs)"
  fi

  local rootfs="$arch_tmp/rootfs/root.x86_64"
  local work_host="$arch_tmp/work"
  mkdir -p "$arch_tmp/rootfs" "$work_host/ravel"
  sudo tar --zstd -xf "$CACHE/archlinux-bootstrap-x86_64.tar.zst" -C "$arch_tmp/rootfs" --numeric-owner
  cp -a "$SRC/." "$work_host/ravel/"

  mount_arch_rootfs "$rootfs" "$work_host"
  init_arch_pacman "$rootfs"

  local t0 t1
  t0=$(date +%s)
  log "Installing base-devel, git, sudo, python inside clean Arch build container..."
  sudo chroot "$rootfs" /bin/bash -euo pipefail -c "
    pacman -Syu --noconfirm base-devel git sudo python >/dev/null
    useradd -m -G wheel aurbuilder
    echo 'aurbuilder ALL=(ALL) NOPASSWD: ALL' > /etc/sudoers.d/aurbuilder
    chown -R aurbuilder:aurbuilder /work
  "

  log "Running makepkg --syncdeps --noconfirm on packaging/aur/ravel-browser/PKGBUILD (jobs=$build_jobs)..."
  sudo chroot "$rootfs" su - aurbuilder -c "
    set -euo pipefail
    cd /work/ravel/packaging/aur/ravel-browser
    # Stamp exact _release_ver, pkgver, and commit pins (refreshing EasyList sha256 if changed).
    python /work/ravel/scripts/lib/stamp_arch_pkgbuild.py \
      --root /work/ravel \
      --pkgbuild /work/ravel/packaging/aur/ravel-browser/PKGBUILD \
      --rel-ver '${REL_VER}'
    export RAVEL_GIT_URL='file:///work/ravel'
    export RAVEL_GIT_REF='branch=main'
    export MAKEFLAGS='-j${build_jobs}'
    export CMAKE_BUILD_PARALLEL_LEVEL='${build_jobs}'
    export VCPKG_MAX_CONCURRENCY='${build_jobs}'
    export RAVEL_BUILT_WITH='Arch'
    export RAVEL_CHANNEL='Nightly'
    makepkg --syncdeps --noconfirm
  "
  t1=$(date +%s)

  local built_src_pkg built_src_base
  built_src_pkg=$(find "$work_host/ravel/packaging/aur/ravel-browser" -maxdepth 1 -name "ravel-browser-${ARCH_PKGVER}-*-x86_64.pkg.tar.zst" | head -n1)
  [ -n "$built_src_pkg" ] && [ -f "$built_src_pkg" ] || { log "ERROR: built ravel-browser .pkg.tar.zst not found"; return 1; }
  built_src_base=$(basename "$built_src_pkg")

  # The package as someone building ravel-browser from the AUR gets it.
  cp -f "$RUN/print-labels.sh" "$work_host/"
  sudo chroot "$rootfs" /bin/bash -euo pipefail -c "
    pacman -U --noconfirm '/work/ravel/packaging/aur/ravel-browser/${built_src_base}' >/dev/null
    su - aurbuilder -c 'sh /work/print-labels.sh ravel raveld ravel-shell'
  " > "$RUN/labels-source.txt"
  check_labels "the ravel-browser source package" "$RUN/labels-source.txt"

  # Repackage into ravel-browser-bin so the published prebuilt asset has pkgname=ravel-browser-bin.
  local stage_host="$work_host/ravel-browser-bin-stage"
  mkdir -p "$stage_host"
  sed \
    -e "s/^_release_ver=.*/_release_ver=${REL_VER}/" \
    -e "s/^pkgver=.*/pkgver=${ARCH_PKGVER}/" \
    -e 's|^_asset=.*|_asset="ravel-browser-src.pkg.tar.zst"|' \
    -e "s|^source_x86_64=.*|source_x86_64=(\"\${_asset}::file:///work/ravel/packaging/aur/ravel-browser/${built_src_base}\")|" \
    -e "s/^sha256sums_x86_64=.*/sha256sums_x86_64=('SKIP')/" \
    "$SRC/packaging/aur/ravel-browser-bin/PKGBUILD" > "$stage_host/PKGBUILD"
  sudo chroot "$rootfs" bash -euo pipefail -c "
    chown -R aurbuilder:aurbuilder /work/ravel-browser-bin-stage
    su - aurbuilder -c 'cd /work/ravel-browser-bin-stage && makepkg --noconfirm'
  "

  local built_pkg
  built_pkg=$(find "$stage_host" -maxdepth 1 -name "ravel-browser-bin-${ARCH_PKGVER}-*-x86_64.pkg.tar.zst" | head -n1)
  [ -n "$built_pkg" ] && [ -f "$built_pkg" ] || { log "ERROR: built ravel-browser-bin .pkg.tar.zst not found"; return 1; }

  local pkg_name="ravel-browser-bin-${REL_VER}-x86_64.pkg.tar.zst"
  cp -f "$built_pkg" "$OUT/$pkg_name"
  local pkg_sha pkg_size
  pkg_sha=$(sha256sum "$OUT/$pkg_name" | awk '{print $1}')
  pkg_size=$(du -h "$OUT/$pkg_name" | cut -f1)
  echo "$pkg_sha  $pkg_name" > "$OUT/${pkg_name}.sha256"
  log "Built $pkg_name: $pkg_size ($(stat -c%s "$OUT/$pkg_name") bytes) in $((t1 - t0))s, sha256=$pkg_sha"

  # Emit matching ravel-browser-bin.PKGBUILD and .SRCINFO with exact version, asset name, and SHA-256 populated.
  sed \
    -e "s/^_release_ver=.*/_release_ver=${REL_VER}/" \
    -e "s/^pkgver=.*/pkgver=${ARCH_PKGVER}/" \
    -e "s|^_asset=.*|_asset=\"${pkg_name}\"|" \
    -e "s/^sha256sums_x86_64=.*/sha256sums_x86_64=('${pkg_sha}')/" \
    "$SRC/packaging/aur/ravel-browser-bin/PKGBUILD" > "$OUT/ravel-browser-bin.PKGBUILD"
  mkdir -p "$work_host/aur-srcinfo"
  cp -f "$OUT/ravel-browser-bin.PKGBUILD" "$work_host/aur-srcinfo/PKGBUILD"
  sudo chroot "$rootfs" bash -euo pipefail -c "
    chown -R aurbuilder:aurbuilder /work/aur-srcinfo
    su - aurbuilder -c 'cd /work/aur-srcinfo && makepkg --printsrcinfo'
  " > "$OUT/ravel-browser-bin.SRCINFO"

  # Free the build container before verification containers run.
  close_arch_container "$rootfs"
  unmount_dir "$arch_tmp"
  sudo rm -rf "$arch_tmp"

  if [ "$SKIP_VERIFY" = 0 ]; then
    verify_arch_asset "$OUT/$pkg_name" "$OUT/ravel-browser-bin.PKGBUILD" "$pkg_sha"
  fi
}

verify_arch_asset() {
  local pkg_path=$1 ravel_bin_pkgbuild=$2 pkg_sha=$3
  log "--- Verifying Arch .pkg.tar.zst in a fresh clean Arch container (no compilers) ---"
  local vdir="$RUN/verify-arch"
  local rootfs="$vdir/rootfs/root.x86_64"
  local work_host="$vdir/work"
  mkdir -p "$vdir/rootfs" "$work_host"
  CLEANUP_DIRS+=("$vdir")

  sudo tar --zstd -xf "$CACHE/archlinux-bootstrap-x86_64.tar.zst" -C "$vdir/rootfs" --numeric-owner
  cp -f "$pkg_path" "$work_host/$(basename "$pkg_path")"
  cp -f "$ravel_bin_pkgbuild" "$work_host/PKGBUILD"
  cp -f "$RUN/print-labels.sh" "$work_host/"

  mount_arch_rootfs "$rootfs" "$work_host"
  init_arch_pacman "$rootfs"

  local pkg_base
  pkg_base=$(basename "$pkg_path")
  sudo chroot "$rootfs" /bin/bash -euo pipefail -c "
    pacman -Sy --noconfirm >/dev/null
    pacman -U --noconfirm '/work/${pkg_base}' >/dev/null
    pacman -Q ravel-browser-bin
    test -f /usr/share/licenses/ravel-browser-bin/LICENSE
    useradd -m tester
    su - tester -c '
      set -euo pipefail
      H=\$(mktemp -d)
      trap \"rm -rf \$H\" EXIT
      mkdir -p \"\$H/config\" \"\$H/data\" \"\$H/state\" \"\$H/cache\" \"\$H/run\"
      chmod 700 \"\$H/run\"
      env -i HOME=\"\$H\" XDG_CONFIG_HOME=\"\$H/config\" XDG_DATA_HOME=\"\$H/data\" \
        XDG_STATE_HOME=\"\$H/state\" XDG_CACHE_HOME=\"\$H/cache\" XDG_RUNTIME_DIR=\"\$H/run\" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ravel --version
      env -i HOME=\"\$H\" XDG_CONFIG_HOME=\"\$H/config\" XDG_DATA_HOME=\"\$H/data\" \
        XDG_STATE_HOME=\"\$H/state\" XDG_CACHE_HOME=\"\$H/cache\" XDG_RUNTIME_DIR=\"\$H/run\" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ravel-shell --smoke-test
      env -i HOME=\"\$H\" XDG_CONFIG_HOME=\"\$H/config\" XDG_DATA_HOME=\"\$H/data\" \
        XDG_STATE_HOME=\"\$H/state\" XDG_CACHE_HOME=\"\$H/cache\" XDG_RUNTIME_DIR=\"\$H/run\" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ravel-shell --render-check=\"data:text/html,<h1>Ravel Arch</h1>\"
      env -i HOME=\"\$H\" XDG_CONFIG_HOME=\"\$H/config\" XDG_DATA_HOME=\"\$H/data\" \
        XDG_STATE_HOME=\"\$H/state\" XDG_CACHE_HOME=\"\$H/cache\" XDG_RUNTIME_DIR=\"\$H/run\" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ravel-shell --print-graphics-info | head -n 12
    '
  " | tee -a "$REPORT"
  sudo chroot "$rootfs" su - tester -c 'sh /work/print-labels.sh ravel raveld ravel-shell' > "$RUN/labels-bin.txt"
  check_labels "the installed Arch package" "$RUN/labels-bin.txt"
  log "Clean Arch container install (pacman -U ravel-browser-bin): PASS (smoke-test + render-check)"

  log "--- Verifying ravel-browser-bin PKGBUILD in clean Arch container ---"
  sudo chroot "$rootfs" /bin/bash -euo pipefail -c "
    pacman -S --noconfirm --needed base-devel sudo namcap >/dev/null
    echo 'tester ALL=(ALL) NOPASSWD: ALL' > /etc/sudoers.d/tester
    mkdir -p /work/ravel-browser-bin
    cp /work/PKGBUILD /work/ravel-browser-bin/PKGBUILD
    chown -R tester:tester /work/ravel-browser-bin
    namcap /work/ravel-browser-bin/PKGBUILD
    su - tester -c '
      set -euo pipefail
      cd /work/ravel-browser-bin
      # Verify real sha256sums_x86_64 check against local file URL!
      sed -i \"s|https://github.com/TheAirick/ravel/releases/download/v\\\${_release_ver}/\\\${_asset}|file:///work/${pkg_base}|\" PKGBUILD
      makepkg --noconfirm
    '
    # Reinstall from the rebuilt ravel-browser-bin package and smoke-test it.
    pacman -U --noconfirm /work/ravel-browser-bin/ravel-browser-bin-${ARCH_PKGVER}-*-x86_64.pkg.tar.zst >/dev/null
    su - tester -c '
      set -euo pipefail
      H=\$(mktemp -d)
      trap \"rm -rf \$H\" EXIT
      mkdir -p \"\$H/config\" \"\$H/data\" \"\$H/state\" \"\$H/cache\" \"\$H/run\"
      chmod 700 \"\$H/run\"
      env -i HOME=\"\$H\" XDG_CONFIG_HOME=\"\$H/config\" XDG_DATA_HOME=\"\$H/data\" \
        XDG_STATE_HOME=\"\$H/state\" XDG_CACHE_HOME=\"\$H/cache\" XDG_RUNTIME_DIR=\"\$H/run\" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ravel-shell --smoke-test
      env -i HOME=\"\$H\" XDG_CONFIG_HOME=\"\$H/config\" XDG_DATA_HOME=\"\$H/data\" \
        XDG_STATE_HOME=\"\$H/state\" XDG_CACHE_HOME=\"\$H/cache\" XDG_RUNTIME_DIR=\"\$H/run\" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ravel-shell --render-check=\"data:text/html,<h1>Ravel Browser Bin</h1>\"
    '
  " | tee -a "$REPORT"
  sudo chroot "$rootfs" su - tester -c 'sh /work/print-labels.sh ravel raveld ravel-shell' > "$RUN/labels-pkgbuild.txt"
  check_labels "the package made by the ravel-browser-bin PKGBUILD" "$RUN/labels-pkgbuild.txt"
  log "Clean Arch container ravel-browser-bin PKGBUILD install: PASS (namcap + sha256 verified + smoke-test + render-check)"

  close_arch_container "$rootfs"
  sudo rm -rf "$vdir"
}

build_portable_asset() {
  log ""
  log "=== 2. Cross-distro portable bundle (.tar.zst from .#ravel-portable) ==="
  local t0 t1
  t0=$(date +%s)
  local portable_path nuc_pkg nuc_bin
  portable_path=$(nix build --no-link --print-out-paths "$FLAKE#ravel-portable")
  sh "$RUN/print-labels.sh" "$portable_path"/bin/{ravel,raveld,ravel-shell} > "$RUN/labels-portable.txt"
  check_labels "the portable build" "$RUN/labels-portable.txt"
  nuc_pkg=$(nix build --no-link --print-out-paths --inputs-from "$FLAKE" nixpkgs#pkgsStatic.nix-user-chroot)
  nuc_bin="$nuc_pkg/bin/nix-user-chroot"
  [ -x "$nuc_bin" ] || { log "ERROR: static nix-user-chroot missing"; return 1; }
  if ldd "$nuc_bin" 2>&1 | grep -q '=> /'; then
    log "ERROR: nix-user-chroot is not statically linked!"
    ldd "$nuc_bin" >&2 || true
    return 1
  fi
  log "Built ravel-portable=$portable_path and static nix-user-chroot=$(stat -c%s "$nuc_bin") bytes"

  local bundle_dir_name="ravel-${REL_VER}-linux-x86_64"
  local stage="$RUN/portable-stage"
  local root="$stage/$bundle_dir_name"
  mkdir -p "$root/libexec" "$root/nix/store"
  CLEANUP_DIRS+=("$stage")

  cp -f "$nuc_bin" "$root/libexec/nix-user-chroot"
  chmod 0755 "$root/libexec/nix-user-chroot"

  # Copy closure store paths preserving permissions and symlinks.
  local rel_list="$stage/closure-rel.txt"
  nix-store -qR "$portable_path" | sed 's|^/||' > "$rel_list"
  tar -C / -cf - -T "$rel_list" | tar -C "$root" -xf -

  # Shared launcher helper (detects Ubuntu 24.04 AppArmor userns block and prints plain-English fix).
  cat > "$root/libexec/run-in-bundle.sh" <<EOF
#!/usr/bin/env sh
set -eu
HERE=\$(CDPATH= cd -- "\$(dirname -- "\$0")/.." && pwd)
BIN_NAME=\$1
shift
NUC="\$HERE/libexec/nix-user-chroot"
TARGET="${portable_path}/bin/\$BIN_NAME"

# Fast path: only probe userns restriction when Ubuntu/AppArmor explicitly enables it.
if [ -r /proc/sys/kernel/apparmor_restrict_unprivileged_userns ] \
   && [ "\$(cat /proc/sys/kernel/apparmor_restrict_unprivileged_userns 2>/dev/null || echo 0)" = "1" ]; then
  if ! "\$NUC" "\$HERE/nix" "${portable_path}/bin/ravel" --version >/dev/null 2>&1; then
    err=\$("\$NUC" "\$HERE/nix" "${portable_path}/bin/ravel" --version 2>&1 || true)
    case "\$err" in
      *"Operation not permitted"*|*"Permission denied"*|*"EPERM"*|*"unshare"*|*"userns"*)
        cat >&2 <<'MSG'
Ravel portable could not start because this system restricts unprivileged user namespaces
(this is the default on Ubuntu 24.04 and newer).

To allow it until reboot:
  sudo sysctl -w kernel.apparmor_restrict_unprivileged_userns=0

Or permanently:
  echo 'kernel.apparmor_restrict_unprivileged_userns=0' | sudo tee /etc/sysctl.d/60-ravel-userns.conf
  sudo sysctl --system

Then run Ravel again.
MSG
        exit 1
        ;;
    esac
  fi
fi

exec "\$NUC" "\$HERE/nix" "\$TARGET" "\$@"
EOF
  chmod 0755 "$root/libexec/run-in-bundle.sh"

  cat > "$root/ravel" <<'EOF'
#!/usr/bin/env sh
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "$HERE/libexec/run-in-bundle.sh" ravel-shell "$@"
EOF
  cat > "$root/ravel-cli" <<'EOF'
#!/usr/bin/env sh
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "$HERE/libexec/run-in-bundle.sh" ravel "$@"
EOF
  cat > "$root/raveld" <<'EOF'
#!/usr/bin/env sh
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "$HERE/libexec/run-in-bundle.sh" raveld "$@"
EOF
  chmod 0755 "$root/ravel" "$root/ravel-cli" "$root/raveld"

  cat > "$root/install.sh" <<EOF
#!/usr/bin/env sh
# Optional user-local desktop & CLI integration for the portable Ravel bundle (no sudo).
set -eu
HERE=\$(CDPATH= cd -- "\$(dirname -- "\$0")" && pwd)
BIN_DIR="\${XDG_BIN_HOME:-\$HOME/.local/bin}"
DATA_DIR="\${XDG_DATA_HOME:-\$HOME/.local/share}"

mkdir -p "\$BIN_DIR" "\$DATA_DIR/applications"
ln -sf "\$HERE/ravel" "\$BIN_DIR/ravel-shell"
ln -sf "\$HERE/ravel-cli" "\$BIN_DIR/ravel"
ln -sf "\$HERE/raveld" "\$BIN_DIR/raveld"

sed "s|^Exec=ravel-shell|Exec=\$BIN_DIR/ravel-shell|" \
  "\$HERE${portable_path}/share/applications/com.ravelbrowser.ravel.desktop" \
  > "\$DATA_DIR/applications/com.ravelbrowser.ravel.desktop"

for sz in 64 128 256 512; do
  mkdir -p "\$DATA_DIR/icons/hicolor/\${sz}x\${sz}/apps"
  cp -f "\$HERE${portable_path}/share/icons/hicolor/\${sz}x\${sz}/apps/ravel.png" \
    "\$DATA_DIR/icons/hicolor/\${sz}x\${sz}/apps/ravel.png"
done
mkdir -p "\$DATA_DIR/icons/hicolor/scalable/apps"
cp -f "\$HERE${portable_path}/share/icons/hicolor/scalable/apps/ravel.svg" \
  "\$DATA_DIR/icons/hicolor/scalable/apps/ravel.svg"

echo "Installed Ravel into \$BIN_DIR and \$DATA_DIR/applications."
echo "Make sure \$BIN_DIR is in your PATH, or launch Ravel from your app menu."
echo "Keep this folder (\$HERE) in place; to uninstall, delete this folder and the links in \$BIN_DIR."
EOF
  chmod 0755 "$root/install.sh"

  cat > "$root/README.txt" <<EOF
Ravel ${REL_VER} — Portable Linux Bundle (x86_64)

Quick start:
  ./ravel                 Launch Ravel browser
  ./ravel-cli status      Run the Ravel CLI (automation is off by default)
  ./install.sh            Optional: add Ravel to ~/.local/bin and your app menu (no sudo)

Graphics notes:
  - Intel and AMD GPUs use hardware drawing automatically via the bundled Mesa drivers.
  - NVIDIA proprietary drivers cannot be loaded from this portable bundle; Ravel will tell
    you and fall back to CPU (software) drawing. On Arch Linux, use the native .pkg.tar.zst
    package instead for native NVIDIA GPU acceleration.

Ubuntu 24.04+ note:
  Ubuntu 24.04 restricts unprivileged user namespaces by default. If ./ravel says user
  namespaces are blocked, allow them with:
    sudo sysctl -w kernel.apparmor_restrict_unprivileged_userns=0
EOF

  local tar_name="${bundle_dir_name}.tar.zst"
  tar -C "$stage" -cf - "$bundle_dir_name" | zstd -T0 -15 -o "$OUT/$tar_name"
  t1=$(date +%s)
  local tar_sha tar_size
  tar_sha=$(sha256sum "$OUT/$tar_name" | awk '{print $1}')
  tar_size=$(du -h "$OUT/$tar_name" | cut -f1)
  echo "$tar_sha  $tar_name" > "$OUT/${tar_name}.sha256"
  log "Built $tar_name: $tar_size ($(stat -c%s "$OUT/$tar_name") bytes) in $((t1 - t0))s, sha256=$tar_sha"

  chmod -R u+w "$stage" 2>/dev/null || true
  rm -rf "$stage"

  if [ "$SKIP_VERIFY" = 0 ]; then
    verify_portable_asset "$OUT/$tar_name" "$bundle_dir_name"
  fi
}

verify_portable_in_rootfs() {
  local label=$1 rootfs=$2 tar_path=$3 bundle_dir_name=$4 bwrap_bin=$5
  log "--- Verifying portable .tar.zst in clean $label container (no /nix on container fs) ---"
  local test_work="$RUN/verify-portable-${label}-work"
  mkdir -p "$test_work"
  CLEANUP_DIRS+=("$test_work")
  zstd -dc "$tar_path" | tar -C "$test_work" -xf -
  cp -f "$RUN/print-labels.sh" "$test_work/"

  # bwrap uses pivot_root (NOT chroot), so nested nix-user-chroot unshare(CLONE_NEWUSER) works
  # while /nix does NOT exist in the container rootfs at all!
  mkdir -p "$rootfs/work" "$rootfs/etc"
  rm -f "$rootfs/etc/resolv.conf"
  : > "$rootfs/etc/resolv.conf"
  "$bwrap_bin" \
    --ro-bind "$rootfs" / \
    --dev /dev \
    --proc /proc \
    --tmpfs /tmp \
    --tmpfs /run \
    --bind "$test_work" /work \
    --ro-bind /etc/resolv.conf /etc/resolv.conf \
    --setenv PATH /usr/bin:/bin \
    --chdir /work/"$bundle_dir_name" \
    /bin/sh -eu -c '
      test ! -e /nix || { echo "ERROR: /nix unexpectedly exists in container"; exit 1; }
      sh /work/print-labels.sh ./ravel-cli ./raveld ./ravel > /work/labels.txt
      echo "Distro: $(grep ^PRETTY_NAME= /etc/os-release | cut -d= -f2- | tr -d \")"
      H=/tmp/ravel-home
      mkdir -p "$H/config" "$H/data" "$H/state" "$H/cache" "$H/run"
      chmod 700 "$H/run"
      env -i HOME="$H" XDG_CONFIG_HOME="$H/config" XDG_DATA_HOME="$H/data" \
        XDG_STATE_HOME="$H/state" XDG_CACHE_HOME="$H/cache" XDG_RUNTIME_DIR="$H/run" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ./ravel-cli --version
      env -i HOME="$H" XDG_CONFIG_HOME="$H/config" XDG_DATA_HOME="$H/data" \
        XDG_STATE_HOME="$H/state" XDG_CACHE_HOME="$H/cache" XDG_RUNTIME_DIR="$H/run" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ./ravel --smoke-test
      env -i HOME="$H" XDG_CONFIG_HOME="$H/config" XDG_DATA_HOME="$H/data" \
        XDG_STATE_HOME="$H/state" XDG_CACHE_HOME="$H/cache" XDG_RUNTIME_DIR="$H/run" \
        PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen RAVEL_NO_SESSION=1 \
        ./ravel --render-check="data:text/html,<h1>Ravel Portable</h1>"
    ' | tee -a "$REPORT"
  check_labels "the portable bundle on $label" "$test_work/labels.txt"
  log "Clean $label container portable bundle: PASS (no host /nix, smoke-test + render-check)"

  chmod -R u+w "$test_work" 2>/dev/null || true
  rm -rf "$test_work"
}

verify_portable_asset() {
  local tar_path=$1 bundle_dir_name=$2
  local bwrap_bin
  bwrap_bin="$(nix build --no-link --print-out-paths --inputs-from "$FLAKE" nixpkgs#bubblewrap)/bin/bwrap"

  # 1. Clean Ubuntu 24.04 LTS base rootfs
  local ub_file
  ub_file=$(curl -fsSL "https://cdimage.ubuntu.com/ubuntu-base/releases/24.04/release/" \
    | grep -oE 'ubuntu-base-24\.04(\.[0-9]+)?-base-amd64\.tar\.gz' | sort -u | tail -n1)
  [ -n "$ub_file" ] || ub_file="ubuntu-base-24.04.5-base-amd64.tar.gz"
  fetch_cached "https://cdimage.ubuntu.com/ubuntu-base/releases/24.04/release/$ub_file" "$CACHE/$ub_file"
  local ub_root="$RUN/rootfs-ubuntu2404"
  mkdir -p "$ub_root"
  CLEANUP_DIRS+=("$ub_root")
  tar -xzf "$CACHE/$ub_file" -C "$ub_root"
  verify_portable_in_rootfs "ubuntu2404" "$ub_root" "$tar_path" "$bundle_dir_name" "$bwrap_bin"
  chmod -R u+w "$ub_root" 2>/dev/null || true
  rm -rf "$ub_root"

  # 2. Clean Fedora Container Base rootfs
  local fed_ver fed_file
  fed_ver=$(curl -fsSL "https://dl.fedoraproject.org/pub/fedora/linux/releases/" \
    | grep -oE 'href="[0-9]+/"' | tr -dc '0-9\n' | sort -n | tail -n1)
  fed_file=$(curl -fsSL "https://dl.fedoraproject.org/pub/fedora/linux/releases/${fed_ver}/Container/x86_64/images/" \
    | grep -oE 'Fedora-Container-Base-Generic-[^"<>]+\.oci\.tar\.xz' | head -n1)
  fetch_cached "https://dl.fedoraproject.org/pub/fedora/linux/releases/${fed_ver}/Container/x86_64/images/$fed_file" "$CACHE/$fed_file"
  local fed_oci="$RUN/oci-fedora"
  local fed_root="$RUN/rootfs-fedora"
  mkdir -p "$fed_oci" "$fed_root"
  CLEANUP_DIRS+=("$fed_oci" "$fed_root")
  tar -xJf "$CACHE/$fed_file" -C "$fed_oci"
  # Extract the OCI layer tarball from blobs/sha256/*
  local layer
  layer=$(python3 - "$fed_oci" <<'PY'
import json, sys
from pathlib import Path
root = Path(sys.argv[1])
idx = json.loads((root / "index.json").read_text())
m_dig = idx["manifests"][0]["digest"].split(":", 1)[1]
m = json.loads((root / "blobs" / "sha256" / m_dig).read_text())
# Handle OCI image index vs manifest
if "manifests" in m:
    m_dig = m["manifests"][0]["digest"].split(":", 1)[1]
    m = json.loads((root / "blobs" / "sha256" / m_dig).read_text())
l_dig = m["layers"][0]["digest"].split(":", 1)[1]
print(root / "blobs" / "sha256" / l_dig)
PY
  )
  tar -xf "$layer" -C "$fed_root"
  verify_portable_in_rootfs "fedora${fed_ver}" "$fed_root" "$tar_path" "$bundle_dir_name" "$bwrap_bin"
  chmod -R u+w "$fed_root" "$fed_oci" 2>/dev/null || true
  rm -rf "$fed_oci" "$fed_root"
}

if [ "$ONLY" = "all" ] || [ "$ONLY" = "arch" ]; then
  build_arch_asset
fi
if [ "$ONLY" = "all" ] || [ "$ONLY" = "portable" ]; then
  build_portable_asset
fi

(cd "$OUT" && sha256sum -- *.tar.zst 2>/dev/null > SHA256SUMS || true)
log ""
log "=== Finished assets ==="
ls -lh "$OUT" | tee -a "$REPORT"
REMOTE

  "${SSH[@]}" "cat > \"\$HOME/$RUN_DIR/runner.sh\" && chmod +x \"\$HOME/$RUN_DIR/runner.sh\"" < "$RUNNER" \
    || { echo "build-release-assets: uploading runner failed" >&2; return 70; }

  "${SSH[@]}" "RUN_DIR='$RUN_DIR' REL_VER='$REL_VER' ARCH_PKGVER='$ARCH_PKGVER' SHORT_SHA='$SHORT_SHA' COMMIT_EPOCH='$COMMIT_EPOCH' BUILD_SHA='$BUILD_SHA' BUILD_LABEL='$BUILD_LABEL' ONLY='$ONLY' SKIP_VERIFY='$SKIP_VERIFY' bash \"\$HOME/$RUN_DIR/runner.sh\""
  local rc=$?
  if [ "$rc" != 0 ]; then
    echo "build-release-assets: remote build failed (exit $rc)" >&2
    return "$rc"
  fi

  echo "build-release-assets: copying finished assets to $OUT ..." >&2
  "${SSH[@]}" "tar -C \"\$HOME/$RUN_DIR/out\" -cf - ." | tar -C "$OUT" -xf -
  local cp_st=("${PIPESTATUS[@]}")
  if [ "${cp_st[0]}" != 0 ] || [ "${cp_st[1]}" != 0 ]; then
    echo "build-release-assets: copying assets back failed" >&2
    return 70
  fi

  # Clean remote run directory after copying back (keep cache dir for future runs).
  "${SSH[@]}" "rm -rf \"\$HOME/$RUN_DIR\"" >/dev/null 2>&1 || true

  echo ""
  echo "build-release-assets: SUCCESS -> $OUT"
  ls -lh "$OUT"
  return 0
}

main "$@"; exit $?
