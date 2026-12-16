#!/usr/bin/env bash
# Bakes the two matrix images GCP has no current public image for, into the project as image families
# ravel-matrix-arch and ravel-matrix-nixos (labelled ravel-matrix-image=1):
#   - Arch Linux: the official Arch cloud image (geo.mirror.pkgbuild.com, checksum verified);
#   - NixOS: scripts/matrix/images (UEFI, systemd-repart), built on the shared cloud builder with
#     scripts/cloud-build.sh (shared lock), never locally.
# A throwaway Spot helper VM (labelled ravel-matrix=1) writes each image onto a blank disk, which then
# becomes the image. Every VM and disk is deleted on exit, Ctrl-C or TERM.
#
# Usage:
#   scripts/matrix/bake-images.sh [arch] [nixos]      default: both
#   scripts/matrix/bake-images.sh --delete [NAME...]  delete the baked images (default arch and nixos;
#                                                     NAME is the family ravel-matrix-NAME)
#   scripts/matrix/bake-images.sh --list              show them
set -uo pipefail

main() {
ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
HERE=$ROOT/scripts/matrix
WANT=()
MODE=bake
while [ $# -gt 0 ]; do
  case "$1" in
    [a-z]*) WANT+=("$1"); shift ;;
    --delete) MODE=delete; shift ;;
    --list) MODE=list; shift ;;
    -h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; return 0 ;;
    *) echo "bake: unknown argument $1" >&2; return 2 ;;
  esac
done
[ ${#WANT[@]} -gt 0 ] || WANT=(arch nixos)
if [ "$MODE" = bake ]; then
  for w in "${WANT[@]}"; do
    case "$w" in arch|nixos) ;; *) echo "bake: can only bake arch or nixos, not $w" >&2; return 2 ;; esac
  done
fi

# shellcheck source=scripts/lib/cloud-vm.sh
. "$ROOT/scripts/lib/cloud-vm.sh"
cloud_vm_config
# shellcheck source=scripts/matrix/lib/gce.sh
. "$HERE/lib/gce.sh"
# shellcheck disable=SC2034 # read by lib/gce.sh
MATRIX_PROJECT=${RAVEL_MATRIX_PROJECT:-$CLOUD_PROJECT}

if [ "$MODE" = list ] || [ "$MODE" = delete ]; then
  local name family created list w found=" " rc=0
  list=$(gce compute images list --no-standard-images --filter="labels.ravel-matrix-image=1" \
    --format='value(name,family,creationTimestamp.date("%Y-%m-%d"))') \
    || { echo "bake: could not list the matrix images" >&2; return 1; }
  # The list is tab-separated: name, family, creation date.
  while IFS=$'\t' read -r name family created; do
    [ -n "$name" ] || continue
    if [ "$MODE" = delete ]; then
      [[ " ${WANT[*]} " == *" ${family#ravel-matrix-} "* ]] || continue
      found+="${family#ravel-matrix-} "
      echo "bake: deleting image $name" >&2
      gce compute images delete "$name" >/dev/null || { echo "bake: could not delete image $name" >&2; rc=1; }
    else
      printf '%s\t%s\t%s\n' "$name" "$family" "$created"
    fi
  done <<< "$list"
  if [ "$MODE" = delete ]; then
    for w in "${WANT[@]}"; do
      [[ "$found" == *" $w "* ]] || echo "bake: no image in family ravel-matrix-$w" >&2
    done
  fi
  return $rc
fi

mkdir -p "$HOME/.cache/ravel"
exec 8>"$HOME/.cache/ravel/matrix.lock"
flock -n 8 || { echo "bake: a matrix run or bake holds ~/.cache/ravel/matrix.lock" >&2; return 75; }
RUN_ID=bake-$(date +%m%d-%H%M)-$(od -An -N2 -tx1 /dev/urandom | tr -d ' \n')
MATRIX_TMP=$(mktemp -d "${TMPDIR:-/tmp}/ravel-bake-XXXXXX")
chmod 700 "$MATRIX_TMP"
ZONE=us-west1-b
HELPER=$(gce_vm_name helper)
DISKS=()
AGENT_PID=""
cleanup() {
  local rc=$?
  trap '' INT TERM HUP
  gce_sweep_run
  local d
  for d in "${DISKS[@]}"; do gce compute disks delete "$d" --zone="$ZONE" >/dev/null 2>&1; done
  local left; left=$(gce_leftovers)
  if [ -n "$left" ]; then echo "bake: LEAK: still there after cleanup:" >&2; printf '%s\n' "$left" >&2; rc=4
  else echo "bake: leftovers check: nothing of $RUN_ID remains" >&2; gce_leftovers_note; fi
  [ -n "$AGENT_PID" ] && kill "$AGENT_PID" 2>/dev/null
  rm -rf "$MATRIX_TMP"
  cloud_vm_release
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

ssh-keygen -q -t ed25519 -N '' -C "ravel-matrix-$RUN_ID" -f "$MATRIX_TMP/id_ed25519" || return 70
eval "$(ssh-agent -s -a "$MATRIX_TMP/agent.sock")" > /dev/null || return 70
AGENT_PID=$SSH_AGENT_PID
ssh-add -q "$MATRIX_TMP/id_ed25519" 2>/dev/null || return 70
local VSSH_OPTS; mapfile -t VSSH_OPTS < <(vm_ssh_opts)

# ---- NixOS: build the raw image on the cloud builder -----------------------------------------------
local NIXOS_OUT=""
if [[ " ${WANT[*]} " == *" nixos "* ]]; then
  cloud_vm_register "ravel-matrix-bake $RUN_ID"
  cloud_vm_start || { echo "bake: the cloud builder could not start" >&2; return 69; }
  local want
  want=$(cd "$HERE/images" && nix eval --raw .#nixos-gce.outPath 2>/dev/null) || want=""
  if [ -n "$want" ] && cloud_nolock ssh -i "$CLOUD_KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
      -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 "$CLOUD_HOST" "nix path-info $want" >/dev/null 2>&1; then
    NIXOS_OUT=$want
    echo "bake: the NixOS image is already built on $CLOUD_VM" >&2
  else
    echo "bake: building the NixOS image on $CLOUD_VM (scripts/cloud-build.sh, shared lock)" >&2
    NIXOS_OUT=$(cd "$HERE/images" && RUNIC_CLOUD_NO_COPY=1 "$ROOT/scripts/cloud-build.sh" . nixos-gce 2> "$MATRIX_TMP/nixos-build.log" | tail -n1)
  fi
  case "$NIXOS_OUT" in /nix/store/*) ;; *) tail -n 30 "$MATRIX_TMP/nixos-build.log" >&2; echo "bake: NixOS image build failed" >&2; return 70 ;; esac
  echo "bake: NixOS image: $NIXOS_OUT" >&2
fi

# ---- the helper VM and one blank disk per image -----------------------------------------------------
local img disk_args=()
for img in "${WANT[@]}"; do
  local d="$HELPER-$img"
  d=${d:0:63}
  gce compute disks create "$d" --zone="$ZONE" --size=20GB --type=pd-balanced \
    --labels="ravel-matrix=1,ravel-matrix-run=$RUN_ID" >/dev/null || { echo "bake: disk create failed" >&2; return 70; }
  DISKS+=("$d")
  disk_args+=(--disk="name=$d,device-name=$img,auto-delete=yes")
done
echo "bake: helper VM $HELPER" >&2
date +%s > "$MATRIX_TMP/creating-$HELPER"
gce compute instances create "$HELPER" --zone="$ZONE" --machine-type=e2-standard-4 \
  --provisioning-model=SPOT --instance-termination-action=DELETE --max-run-duration=3600s \
  --labels="ravel-matrix=1,ravel-matrix-run=$RUN_ID,ravel-matrix-row=helper" \
  --metadata="ssh-keys=ravel:$(cat "$MATRIX_TMP/id_ed25519.pub"),block-project-ssh-keys=TRUE,enable-oslogin=FALSE" \
  --image-project=ubuntu-os-cloud --image-family=ubuntu-2404-lts-amd64 --boot-disk-size=30GB \
  --no-service-account --no-scopes "${disk_args[@]}" >/dev/null || { echo "bake: helper create failed" >&2; return 70; }
rm -f "$MATRIX_TMP/creating-$HELPER"
local ip iip
ip=$(gce_ip "$HELPER" "$ZONE"); iip=$(gce_ip "$HELPER" "$ZONE" internal)
vm_wait_ssh "ravel@$ip" 300 || { echo "bake: helper not reachable" >&2; return 70; }
local VS=(ssh "${VSSH_OPTS[@]}" "ravel@$ip")
"${VS[@]}" "sudo DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=600 -qq update && sudo DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=600 -qq install -y qemu-utils gdisk zstd >/dev/null" \
  || { echo "bake: helper setup failed" >&2; return 70; }

for img in "${WANT[@]}"; do
  local dev=/dev/disk/by-id/google-$img features
  case "$img" in
    arch)
      echo "bake: writing the Arch cloud image" >&2
      "${VS[@]}" "set -e; cd /tmp; base=https://geo.mirror.pkgbuild.com/images/latest
        curl -fsSLO \$base/Arch-Linux-x86_64-cloudimg.qcow2; curl -fsSLO \$base/Arch-Linux-x86_64-cloudimg.qcow2.SHA256
        sha256sum -c Arch-Linux-x86_64-cloudimg.qcow2.SHA256
        sudo qemu-img convert -O raw Arch-Linux-x86_64-cloudimg.qcow2 $dev
        sudo sgdisk -e $dev >/dev/null; sudo sync" || { echo "bake: Arch image failed" >&2; return 70; }
      features=VIRTIO_SCSI_MULTIQUEUE ;;
    nixos)
      echo "bake: copying the NixOS image from the builder" >&2
      SSH_AUTH_SOCK="$MATRIX_TMP/agent.sock" cloud_nolock ssh -A -i "$CLOUD_KEY" -o IdentitiesOnly=yes -o BatchMode=yes "$CLOUD_HOST" \
        "cat $NIXOS_OUT/*.raw | ssh -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR ravel@$iip 'sudo dd of=$dev bs=4M conv=fsync status=none && sudo sgdisk -e $dev >/dev/null && sudo sync'" \
        || { echo "bake: NixOS image copy failed" >&2; return 70; }
      features=UEFI_COMPATIBLE,VIRTIO_SCSI_MULTIQUEUE,GVNIC ;;
  esac
  local d="$HELPER-$img"; d=${d:0:63}
  gce compute instances detach-disk "$HELPER" --zone="$ZONE" --disk="$d" >/dev/null || { echo "bake: detach failed" >&2; return 70; }
  local name
  name=ravel-matrix-$img-$(date +%Y%m%d-%H%M)
  local old; old=$(gce compute images list --no-standard-images --filter="family=ravel-matrix-$img" --format='value(name)')
  gce compute images create "$name" --source-disk="$d" --source-disk-zone="$ZONE" --family="ravel-matrix-$img" \
    --labels=ravel-matrix-image=1 --guest-os-features="$features" --storage-location=us >/dev/null \
    || { echo "bake: image create failed" >&2; return 70; }
  echo "bake: image $name (family ravel-matrix-$img)" >&2
  local o; for o in $old; do gce compute images delete "$o" >/dev/null && echo "bake: deleted the previous image $o" >&2; done
done
return 0
}

main "$@"; exit $?
