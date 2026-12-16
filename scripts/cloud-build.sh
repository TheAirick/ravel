#!/usr/bin/env bash
# Build a flake attribute on the shared cloud builder: the way every Ravel worker builds in the cloud.
#
#   scripts/cloud-build.sh <flake-dir> <attr> [nix build args...]
#
# A wrapper around runic-cloud-build (which belongs to the RunicOS tools and isn't changed here):
#   1. counts itself as a user of the VM (runic-cloud-build's active directory) *before* queueing,
#      so the VM stays up while other builds wait, instead of stopping after each one;
#   2. waits for ~/.cache/ravel/cloud-build.lock, so only one Ravel build runs on the VM at a time;
#   3. runs runic-cloud-build; if the VM could not start (exit 69, e.g. it was still stopping), waits
#      for it to settle and retries up to 5 times (30 s, 60 s, 120 s, 240 s, 480 s);
#   4. stops counting itself at the end; the last user out stops the VM.
# Output and exit code are runic-cloud-build's (the built store paths on stdout).
# Configuration: see scripts/lib/cloud-vm.sh.
set -uo pipefail

main() {
  if [ $# -lt 2 ] || [ "$1" = -h ] || [ "$1" = --help ]; then
    sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'
    [ $# -ge 2 ] && return 0
    return 2
  fi
  command -v runic-cloud-build >/dev/null 2>&1 || { echo "cloud-build: runic-cloud-build not found" >&2; return 69; }
  # shellcheck source=scripts/lib/cloud-vm.sh
  . "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/lib/cloud-vm.sh"
  cloud_vm_config
  # Setup problems are permanent: report them now instead of retrying them as a busy VM.
  case "$1" in
    --local|--local-ref) ;;
    *)
      cloud_vm_configured || { echo "cloud-build: gcloud or the cloud VM settings are missing (see scripts/lib/cloud-vm.sh)" >&2; return 69; }
      [ -f "$CLOUD_KEY" ] || { echo "cloud-build: SSH key not found: $CLOUD_KEY" >&2; return 69; }
      ;;
  esac
  cloud_vm_register "ravel-cloud-build $1 $2"
  trap cloud_vm_release EXIT
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP
  cloud_vm_lock

  local delay=30 attempt rc=69
  for attempt in 0 1 2 3 4 5; do
    cloud_vm_configured && cloud_vm_wait_settled
    cloud_nolock runic-cloud-build "$@"
    rc=$?
    [ "$rc" = 69 ] || return "$rc"
    [ "$attempt" = 5 ] && break
    echo "cloud-build: cloud builder unavailable, retrying in ${delay}s" >&2
    sleep "$delay"
    delay=$((delay * 2))
  done
  return "$rc"
}

# Everything runs inside main(), so editing this file during a long build can't change what runs.
main "$@"; exit $?
