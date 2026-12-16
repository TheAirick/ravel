# shellcheck shell=bash
# Shared cloud-builder helpers for scripts/cloud-build.sh and scripts/cloud-test.sh (sourced).
#
# The shared VM is started and stopped by whoever uses it, with a ref-count: every user writes a
# file named after its PID into the "active" directory, and the last one out stops the VM. Ravel
# work also holds one lock (~/.cache/ravel/cloud-build.lock) so only one Ravel build runs on the VM
# at a time. Register in the active directory *before* waiting for the lock: then the VM stays up
# while a queue exists, instead of being stopped after every build and restarted by the next.
#
# Configuration, read the way runic-cloud-build reads it, so both always use the same VM:
#   RUNIC_CLOUD_VM, RUNIC_CLOUD_PROJECT, RUNIC_CLOUD_ZONE, RUNIC_CLOUD_USER, RUNIC_CLOUD_KEY from the
#   environment, else from cloud-builder.env (RUNIC_CLOUD_CONFIG, else `runic-paths config
#   cloud-builder.env`), else runic-cloud-build's own defaults; RUNIC_GCLOUD (the gcloud binary);
#   RUNIC_CLOUD_ACTIVE (the active directory), RUNIC_CLOUD_KEEP=1 (never stop the VM);
#   RAVEL_CLOUD_LOCK (default ~/.cache/ravel/cloud-build.lock).

# _cloud_load_env_file: cloud-builder.env, with runic-cloud-build's rules (the environment wins).
_cloud_load_env_file() {
  local cfg line key val
  cfg=${RUNIC_CLOUD_CONFIG:-$(runic-paths config cloud-builder.env 2>/dev/null || true)}
  [ -n "$cfg" ] && [ -r "$cfg" ] || return 0
  while IFS= read -r line || [ -n "$line" ]; do
    case "$line" in ''|\#*) continue ;; esac
    key=${line%%=*}
    val=${line#*=}
    val=${val%\"}; val=${val#\"}
    val=${val%\'}; val=${val#\'}
    case "$key" in
      RUNIC_CLOUD_PROJECT) [ -z "${RUNIC_CLOUD_PROJECT:-}" ] && RUNIC_CLOUD_PROJECT=$val ;;
      RUNIC_CLOUD_ZONE)    [ -z "${RUNIC_CLOUD_ZONE:-}" ] && RUNIC_CLOUD_ZONE=$val ;;
      RUNIC_CLOUD_VM)      [ -z "${RUNIC_CLOUD_VM:-}" ] && RUNIC_CLOUD_VM=$val ;;
      RUNIC_CLOUD_KEY)     [ -z "${RUNIC_CLOUD_KEY:-}" ] && RUNIC_CLOUD_KEY=$val ;;
      RUNIC_CLOUD_USER)    [ -z "${RUNIC_CLOUD_USER:-}" ] && RUNIC_CLOUD_USER=$val ;;
    esac
  done < "$cfg"
  return 0
}

cloud_vm_config() {
  _cloud_load_env_file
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
  if [ -n "${RUNIC_GCLOUD:-}" ] && [ -x "$RUNIC_GCLOUD" ]; then
    GCLOUD=$RUNIC_GCLOUD
  else
    # shellcheck disable=SC2012 # a Nix store path has no unusual characters
    GCLOUD=$(command -v gcloud 2>/dev/null || ls /nix/store/*-google-cloud-sdk-*/bin/gcloud 2>/dev/null | head -n1)
  fi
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
    cloud_nolock "$GCLOUD" compute instances stop "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" --quiet --async >/dev/null 2>&1 || true
  fi
}

# cloud_nolock COMMAND...: run COMMAND without the lock's fd 9, so nothing it leaves running in
# the background can keep holding the lock after this script exits.
cloud_nolock() {
  "$@" 9>&-
}

# _cloud_fd9_is_lock: fd 9 is open on the lock file itself (same device and inode, so a lock file
# deleted or replaced since fd 9 was opened doesn't count).
_cloud_fd9_is_lock() {
  local fd file
  fd=$(stat -L -c '%d:%i' /dev/fd/9 2>/dev/null) || return 1
  file=$(stat -L -c '%d:%i' "$CLOUD_LOCK" 2>/dev/null) || return 1
  [ -n "$fd" ] && [ "$fd" = "$file" ]
}

# _cloud_no_lock REASON: refuse to go on without the lock. Exits the script (75, EX_TEMPFAIL): a
# build that runs anyway runs unlocked next to another one, which has wedged the VM before.
_cloud_no_lock() {
  echo "cloud: could not get $CLOUD_LOCK ($1); not building" >&2
  exit 75
}

# cloud_vm_lock: wait for the one-Ravel-build-at-a-time lock (held on fd 9 until exit). If the wait
# fails for any reason (the waiting flock killed or interrupted, the file can't be opened), the
# script exits 75 and runs nothing on the VM.
# RAVEL_CLOUD_LOCK_HELD=1: a parent (scripts/ladybird-nightly.sh) already holds the lock on the fd 9
# it handed down, for a series of builds and tests that must not be split by other users' work.
# That inherited descriptor is used as it is (flock on the same open file succeeds at once); opening
# the file again would wait for the parent forever. The env var alone is never trusted: fd 9 must be
# open on the lock file and the lock must be ours (flock -n on it succeeds), else the script exits 75.
cloud_vm_lock() {
  if [ "${RAVEL_CLOUD_LOCK_HELD:-}" = 1 ]; then
    _cloud_fd9_is_lock || _cloud_no_lock "RAVEL_CLOUD_LOCK_HELD=1, but fd 9 is not open on the lock file"
    flock -n 9 || _cloud_no_lock "RAVEL_CLOUD_LOCK_HELD=1, but the lock on fd 9 belongs to someone else"
    return 0
  fi
  mkdir -p "$(dirname "$CLOUD_LOCK")" || _cloud_no_lock "cannot create its directory"
  { exec 9>"$CLOUD_LOCK"; } 2>/dev/null || _cloud_no_lock "cannot open it"
  if ! flock -n 9; then
    echo "cloud: waiting for $CLOUD_LOCK (another Ravel build is using the VM)..." >&2
    flock 9 || _cloud_no_lock "the wait for it was interrupted (flock exit $?)"
  fi
  _cloud_fd9_is_lock || _cloud_no_lock "fd 9 is no longer the lock file"
}

cloud_vm_status() {
  cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" \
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
    if cloud_nolock "$GCLOUD" compute instances start "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" --quiet >/dev/null 2>&1; then
      ip=$(cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" \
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
