#!/usr/bin/env bash
# RAV-60: prepares the throwaway Ubuntu test VM (run as root): Docker, one image per distro with
# that distro's real launcher packages, and the directories the driver uses. Ravel and the nixpkgs
# launchers arrive separately as Nix store paths (scripts/matrix/remote/receive-closure.sh).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
USER_NAME=${1:?user}
DISTROS=${2:-arch fedora ubuntu}
uid=$(id -u "$USER_NAME"); gid=$(id -g "$USER_NAME")
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq >/dev/null
apt-get install -y -qq docker.io python3 gawk >/dev/null
systemctl start docker
usermod -aG docker "$USER_NAME"
declare -A BASE=([arch]=archlinux:latest [fedora]=fedora:latest [ubuntu]=ubuntu:24.04)
pids=()
for d in $DISTROS; do
  ( docker build -q --build-arg BASE="${BASE[$d]}" --build-arg DISTRO="$d" --build-arg UID="$uid" --build-arg GID="$gid" \
      -t "rav60-$d" -f "$HERE/Dockerfile" "$HERE" > "/tmp/rav60-build-$d.log" 2>&1 \
      && echo "setup: image rav60-$d ready" || { echo "setup: image rav60-$d FAILED"; tail -n 20 "/tmp/rav60-build-$d.log"; exit 1; } ) &
  pids+=($!)
done
rc=0
for p in "${pids[@]}"; do wait "$p" || rc=1; done
mkdir -p /srv/rav60 && chown "$uid:$gid" /srv/rav60
exit $rc
