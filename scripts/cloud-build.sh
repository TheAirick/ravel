#!/usr/bin/env bash
# Build a flake attribute on the shared cloud builder: the way every Ravel worker builds in the cloud.
#
#   scripts/cloud-build.sh <flake-dir> <attr> [nix build args...]
#   scripts/cloud-build.sh --cloud <flake-dir> <attr> [nix build args...]
#   scripts/cloud-build.sh --local <flake-dir> <attr> [nix build args...]
#   scripts/cloud-build.sh --local-ref <installable-ref> [nix build args...]
#   scripts/cloud-build.sh --where | --usage | --disk-check-dry-run
#
# A wrapper around runic-cloud-build (which belongs to the RunicOS tools and isn't changed here):
#   - Explicit local-only builds (--local, --local-ref) and read-only queries (--where, --usage) go
#     straight to runic-cloud-build with fd 9 closed: no cloud VM registration, no cloud lock wait,
#     no gcloud check, and no exit-69 retry loop.
#   - Cloud-eligible builds (auto-routed, --cloud, RUNIC_BUILD_WHERE=cloud, RUNIC_CLOUD_NO_COPY=1,
#     --disk-check-dry-run):
#     1. fail fast (exit 69) on permanent missing-config / missing-key setup errors before reserving
#        the VM or taking the lock;
#     2. count this process as a user of the VM (runic-cloud-build's active directory) *before*
#        queueing, so the VM stays up while other builds wait instead of stopping after each one;
#     3. wait for ~/.cache/ravel/cloud-build.lock, so only one Ravel build runs on the VM at a time;
#     4. run runic-cloud-build; on exit 69, check runic-cloud-build's documented --where API under
#        RUNIC_BUILD_WHERE=cloud — if it proves pc/fallback (e.g. this month's spending limit is
#        used up), stop immediately instead of sleeping 930 s; otherwise wait for the VM to settle
#        and retry up to 5 times (30 s, 60 s, 120 s, 240 s, 480 s);
#     5. stop counting this process at the end; the last user out stops the VM.
#
# Limitation (auto-routing safety): an auto-routed call without --local / --local-ref can flip
# between PC and Google builder if presence or game state changes before runic-cloud-build runs, and
# runic-cloud-build has no lock/release callback. To avoid bypassing the cloud lock on a route that
# could start cloud work (without parsing human stderr text), auto-routed calls still hold the lock
# and active marker; pass --local or --local-ref when you explicitly want a local-only build.
#
# Output and exit code are runic-cloud-build's (the built store paths on stdout).
# Configuration: see scripts/lib/cloud-vm.sh.
set -uo pipefail

_cloud_build_usage() {
  sed -n '2,/^set -uo/p' "$0" | sed '$d; s/^# \{0,1\}//'
}

main() {
  if [ $# -lt 1 ] || [ "$1" = -h ] || [ "$1" = --help ]; then
    _cloud_build_usage
    [ "${1:-}" = -h ] || [ "${1:-}" = --help ] && return 0
    return 2
  fi
  command -v runic-cloud-build >/dev/null 2>&1 || { echo "cloud-build: runic-cloud-build not found" >&2; return 69; }

  # Explicit local-only builds and read-only queries never touch the cloud VM: do not register as an
  # active VM user, do not queue on the cloud lock, do not call gcloud, and do not retry exit 69.
  case "$1" in
    --local|--local-ref|--where|--usage)
      runic-cloud-build "$@" 9>&-
      return $?
      ;;
  esac

  local label
  case "$1" in
    --cloud)
      if [ $# -lt 3 ]; then
        _cloud_build_usage
        return 2
      fi
      label="ravel-cloud-build $2 $3"
      ;;
    --disk-check-dry-run)
      if [ $# -ne 1 ]; then
        _cloud_build_usage
        return 2
      fi
      label="ravel-cloud-build --disk-check-dry-run"
      ;;
    *)
      if [ $# -lt 2 ]; then
        _cloud_build_usage
        return 2
      fi
      label="ravel-cloud-build $1 $2"
      ;;
  esac

  # shellcheck source=scripts/lib/cloud-vm.sh
  . "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/lib/cloud-vm.sh"
  cloud_vm_config
  # Setup problems are permanent: report them now instead of reserving the VM or retrying them.
  cloud_vm_configured || { echo "cloud-build: gcloud or the cloud VM settings are missing (see scripts/lib/cloud-vm.sh)" >&2; return 69; }
  [ -f "$CLOUD_KEY" ] || { echo "cloud-build: SSH key not found: $CLOUD_KEY" >&2; return 69; }

  cloud_vm_register "$label"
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
    if cloud_rcb_where_cloud && [ "$CLOUD_WHERE_PLACE" = pc ] && [ "$CLOUD_WHERE_KIND" = fallback ]; then
      echo "cloud-build: cloud builder unavailable permanently ($CLOUD_WHERE_PLACE/$CLOUD_WHERE_KIND); not retrying" >&2
      return 69
    fi
    echo "cloud-build: cloud builder unavailable, retrying in ${delay}s" >&2
    sleep "$delay"
    delay=$((delay * 2))
  done
  return "$rc"
}

# Everything runs inside main(), so editing this file during a long build can't change what runs.
main "$@"; exit $?
