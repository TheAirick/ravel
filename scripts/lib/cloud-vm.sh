# shellcheck shell=bash
# Shared cloud-builder helpers for scripts/cloud-build.sh and scripts/cloud-test.sh (sourced).
#
# The shared VM is started and stopped by whoever uses it, with a ref-count: every user writes a
# file named after its PID into the "active" directory, and the last one out stops the VM. Ravel
# work also holds one lock (~/.cache/ravel/cloud-build.lock) so only one Ravel build runs on the VM
# at a time. Register in the active directory *before* waiting for the lock: then the VM stays up
# while a queue exists, instead of being stopped after every build and restarted by the next.
#
# Configuration, with the same names runic-cloud-build reads (unset values default to its own):
#   RUNIC_CLOUD_VM, RUNIC_CLOUD_PROJECT, RUNIC_CLOUD_ZONE, RUNIC_CLOUD_USER, RUNIC_CLOUD_KEY,
#   RUNIC_CLOUD_ACTIVE (the active directory), RUNIC_CLOUD_KEEP=1 (never stop the VM);
#   RAVEL_CLOUD_LOCK (default ~/.cache/ravel/cloud-build.lock).

cloud_vm_config() {
  local rcb
  rcb=$(command -v runic-cloud-build 2>/dev/null || true)
  [ -n "$rcb" ] && rcb=$(readlink -f "$rcb")
  _cloud_rcb_default() { # runic-cloud-build's default for NAME=${ENV:-default}
    [ -n "$rcb" ] || return 0
    sed -n "s/^$1=\${$2:-\(.*\)}\$/\1/p" "$rcb" | head -n1
  }
  CLOUD_PROJECT=${RUNIC_CLOUD_PROJECT:-$(_cloud_rcb_default P RUNIC_CLOUD_PROJECT)}
  CLOUD_ZONE=${RUNIC_CLOUD_ZONE:-$(_cloud_rcb_default Z RUNIC_CLOUD_ZONE)}
  CLOUD_VM=${RUNIC_CLOUD_VM:-$(_cloud_rcb_default VM RUNIC_CLOUD_VM)}
  CLOUD_USER=${RUNIC_CLOUD_USER:-$(_cloud_rcb_default BUSER RUNIC_CLOUD_USER)}
  # shellcheck disable=SC2034 # used by scripts/cloud-test.sh
  CLOUD_KEY=${RUNIC_CLOUD_KEY:-$HOME/.ssh/runic_builder}
  CLOUD_LOCK=${RAVEL_CLOUD_LOCK:-$HOME/.cache/ravel/cloud-build.lock}
  # Resolve the active directory exactly as runic-cloud-build does, and hand it the result.
  CLOUD_ACT=${RUNIC_CLOUD_ACTIVE:-$(runic-paths cache cloud/active 2>/dev/null || printf '%s' "${TMPDIR:-/tmp}/runic-cloud-active")}
  export RUNIC_CLOUD_ACTIVE=$CLOUD_ACT
  GCLOUD=$(command -v gcloud 2>/dev/null || ls /nix/store/*-google-cloud-sdk-*/bin/gcloud 2>/dev/null | head -n1)
  CLOUD_ME=""
}

cloud_vm_configured() {
  [ -n "$CLOUD_PROJECT" ] && [ -n "$CLOUD_ZONE" ] && [ -n "$CLOUD_VM" ] && [ -n "$CLOUD_USER" ] && [ -n "$GCLOUD" ]
}

# cloud_vm_register LABEL: count this process ($$) as a user of the VM.
cloud_vm_register() {
  mkdir -p "$CLOUD_ACT"
  CLOUD_ME="$CLOUD_ACT/$$"
  echo "$1 $(date +%s)" > "$CLOUD_ME"
}

# cloud_vm_release: stop counting this process; the last user out stops the VM.
cloud_vm_release() {
  [ -n "${CLOUD_ME:-}" ] || return 0
  rm -f "$CLOUD_ME"
  CLOUD_ME=""
  local f b
  for f in "$CLOUD_ACT"/*; do
    [ -e "$f" ] || continue
    b=$(basename "$f")
    case "$b" in *[!0-9]*) continue ;; esac
    kill -0 "$b" 2>/dev/null || rm -f "$f"
  done
  if [ -z "${RUNIC_CLOUD_KEEP:-}" ] && [ -z "$(ls -A "$CLOUD_ACT" 2>/dev/null)" ] && cloud_vm_configured; then
    "$GCLOUD" compute instances stop "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" --quiet --async >/dev/null 2>&1 || true
  fi
}

# cloud_vm_lock: wait for the one-Ravel-build-at-a-time lock (held on fd 9 until exit).
cloud_vm_lock() {
  mkdir -p "$(dirname "$CLOUD_LOCK")"
  exec 9>"$CLOUD_LOCK"
  if ! flock -n 9; then
    echo "cloud: waiting for $CLOUD_LOCK (another Ravel build is using the VM)..." >&2
    flock 9
  fi
}

cloud_vm_status() {
  "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" \
    --format='value(status)' 2>/dev/null
}

# cloud_vm_wait_settled: wait (up to 5 minutes) while the VM is stopping or suspending, so that a
# start right after someone else's asynchronous stop doesn't fail.
cloud_vm_wait_settled() {
  local i status
  for i in $(seq 1 60); do
    status=$(cloud_vm_status)
    case "$status" in
      STOPPING|SUSPENDING|PROVISIONING|STAGING|REPAIRING) ;;
      *) return 0 ;;
    esac
    [ "$i" = 1 ] && echo "cloud: VM is $status, waiting for it to settle..." >&2
    sleep 5
  done
  return 0
}

# cloud_vm_start: start the VM (retrying with backoff) and set CLOUD_HOST=user@ip.
cloud_vm_start() {
  local delay=30 attempt ip
  for attempt in 0 1 2 3 4 5; do
    cloud_vm_wait_settled
    if "$GCLOUD" compute instances start "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" --quiet >/dev/null 2>&1; then
      ip=$("$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" \
        --format='value(networkInterfaces[0].accessConfigs[0].natIP)' 2>/dev/null)
      if [ -n "$ip" ]; then
        # shellcheck disable=SC2034 # used by scripts/cloud-test.sh
        CLOUD_HOST="$CLOUD_USER@$ip"
        return 0
      fi
    fi
    [ "$attempt" = 5 ] && break
    echo "cloud: VM $CLOUD_VM did not start, retrying in ${delay}s" >&2
    sleep "$delay"
    delay=$((delay * 2))
  done
  return 69
}
