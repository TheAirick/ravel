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
#   environment, else from cloud-builder.env (RUNIC_CLOUD_CONFIG, else runic-cloud-build's path
#   resolution for `config cloud-builder.env`), else runic-cloud-build's own defaults; RUNIC_GCLOUD
#   (the gcloud binary); RUNIC_CLOUD_ACTIVE (the active directory, else resolved via RUNIC_PATHS_BIN,
#   `runic-paths`, `runic_paths.py`, or the matching RunicOS XDG cache layout before falling back to
#   `${XDG_CACHE_HOME:-$HOME/.cache}/ravel/cloud-active`), RUNIC_CLOUD_KEEP=1 (never stop the VM);
#   RAVEL_CLOUD_LOCK (default ~/.cache/ravel/cloud-build.lock).
#
# Limitation (RAV-343 / active directory parity): Ravel scripts export RUNIC_CLOUD_ACTIVE to child
# runic-cloud-build processes so both share the exact same directory even in minimal-PATH workers.
# An unrelated RunicOS caller running runic-cloud-build directly with neither RUNIC_CLOUD_ACTIVE,
# runic-paths nor python3 on PATH still uses runic-cloud-build's own ${TMPDIR:-/tmp} fallback.

# _cloud_extra_bin_path: standard user and Nix bin directories searched by runic-cloud-build when a
# worker inherits a minimal PATH.
_cloud_extra_bin_path() {
  local u="${USER:-$(id -un 2>/dev/null || true)}" p=""
  if [ -n "${HOME:-}" ]; then
    p="$HOME/.local/bin:$HOME/.nix-profile/bin:$HOME/.local/state/nix/profile/bin"
  fi
  [ -n "$u" ] && p="${p:+${p}:}/etc/profiles/per-user/$u/bin"
  p="${p:+${p}:}/nix/var/nix/profiles/default/bin:/run/current-system/sw/bin"
  printf '%s' "$p"
}

# _cloud_runic_path ACCESSOR NAME [RCB_PATH]: resolve a RunicOS path the same way runic-cloud-build's
# runic_path() does, so Ravel and RunicOS agree on the active directory and config file even when
# `runic-paths` (or `python3`) is missing from a worker's PATH.
_cloud_runic_path() {
  local accessor=$1 name=$2 rcb=${3:-} helper py py_helper found_py=0 search_path
  search_path="${PATH:+$PATH:}$(_cloud_extra_bin_path)"

  if [ -n "${RUNIC_PATHS_BIN:-}" ] && [ -x "$RUNIC_PATHS_BIN" ]; then
    "$RUNIC_PATHS_BIN" "$accessor" "$name" && return 0
  fi
  helper=$(PATH="$search_path" command -v runic-paths 2>/dev/null || true)
  if [ -n "$helper" ] && [ -x "$helper" ]; then
    "$helper" "$accessor" "$name" && return 0
  fi

  local rcb_py=""
  [ -n "$rcb" ] && rcb_py="$(dirname "$(dirname "$rcb")")/scripts/runic_paths.py"
  py=$(PATH="$search_path" command -v python3 2>/dev/null || true)
  for py_helper in \
    "${RUNIC_PATHS_PY:-}" \
    "$rcb_py" \
    "${HOME:+$HOME/.local/lib/chios/helpers/scripts/runic_paths.py}" \
    "/run/current-system/sw/lib/runic/runic_paths.py"; do
    if [ -n "$py_helper" ] && [ -f "$py_helper" ]; then
      found_py=1
      if [ -n "$py" ] && [ -x "$py" ]; then
        "$py" "$py_helper" "$accessor" "$name" && return 0
      fi
    fi
  done

  # Fallback when neither runic-paths nor python3 is available on PATH: mirror runic_paths.py's
  # DataHome lookup order for the two paths cloud-vm.sh uses.
  case "${HOME:-}" in
    /*) ;;
    *) return 1 ;;
  esac
  local cand
  case "$accessor:$name" in
    cache:cloud/active)
      local cache_home="$HOME/.cache"
      case "${XDG_CACHE_HOME:-}" in /*) cache_home=$XDG_CACHE_HOME ;; esac
      for cand in \
        "$cache_home/runic/cloud/active" \
        "$cache_home/chios/cloud/active" \
        "$cache_home/chios-cloud/active" \
        "$cache_home/runic-cloud/active"; do
        if [ -e "$cand" ] || [ -L "$cand" ]; then
          printf '%s\n' "$cand"
          return 0
        fi
      done
      if [ "$found_py" = 1 ]; then
        printf '%s\n' "$cache_home/runic/cloud/active"
        return 0
      fi
      ;;
    config:cloud-builder.env)
      local config_home="$HOME/.config" default_root="$HOME/Runic" legacy_root="$HOME/Chi"
      local target_root="$default_root" data_root val="${RUNIC_DATA_HOME:-}"
      case "${XDG_CONFIG_HOME:-}" in /*) config_home=$XDG_CONFIG_HOME ;; esac
      if [ -n "$val" ]; then
        case "$val" in
          /*) target_root=$val ;;
          *)
            case "/$val/" in
              *//*|*/./*|*/../*) target_root=$default_root ;;
              *) target_root="$HOME/$val" ;;
            esac
            ;;
        esac
      fi
      if [ "$target_root" = "$default_root" ] && ! { [ -e "$default_root/.chios" ] || [ -L "$default_root/.chios" ]; } \
          && { [ -e "$legacy_root" ] || [ -L "$legacy_root" ]; }; then
        data_root=$legacy_root
      else
        data_root=$target_root
      fi
      for cand in \
        "$data_root/config/cloud-builder.env" \
        "$config_home/runic/cloud-builder.env" \
        "$config_home/chios/cloud-builder.env"; do
        if [ -e "$cand" ] || [ -L "$cand" ]; then
          printf '%s\n' "$cand"
          return 0
        fi
      done
      ;;
  esac
  return 1
}

# _cloud_load_env_file [RCB_PATH]: cloud-builder.env, with runic-cloud-build's rules (env wins).
_cloud_load_env_file() {
  local rcb=${1:-} cfg line key val
  cfg=${RUNIC_CLOUD_CONFIG:-$(_cloud_runic_path config cloud-builder.env "$rcb" 2>/dev/null || true)}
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
  local rcb
  rcb=$(command -v runic-cloud-build 2>/dev/null || true)
  [ -n "$rcb" ] && rcb=$(readlink -f "$rcb" 2>/dev/null || printf '%s' "$rcb")
  _cloud_load_env_file "$rcb"
  _cloud_rcb_default() { # runic-cloud-build's default for NAME=${ENV:-default}
    [ -n "$rcb" ] && [ -r "$rcb" ] || return 0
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
  CLOUD_ACT=${RUNIC_CLOUD_ACTIVE:-$(_cloud_runic_path cache cloud/active "$rcb" 2>/dev/null || printf '%s' "${XDG_CACHE_HOME:-$HOME/.cache}/ravel/cloud-active")}
  export RUNIC_CLOUD_ACTIVE=$CLOUD_ACT
  if [ -n "${RUNIC_GCLOUD:-}" ] && [ -x "$RUNIC_GCLOUD" ]; then
    GCLOUD=$RUNIC_GCLOUD
  else
    # shellcheck disable=SC2012 # a Nix store path has no unusual characters
    GCLOUD=$(command -v gcloud 2>/dev/null || ls /nix/store/*-google-cloud-sdk-*/bin/gcloud 2>/dev/null | head -n1)
  fi
  CLOUD_ME=""
}

# cloud_rcb_where_cloud: query runic-cloud-build's documented --where API ("place<TAB>why<TAB>kind")
# in forced-cloud mode (RUNIC_BUILD_WHERE=cloud). Presence and game checks are skipped in forced-cloud
# mode, so place=pc and kind=fallback proves the cloud builder is unavailable by rule (for example,
# this month's spending limit is used up) without parsing the human-readable why field. Sets
# CLOUD_WHERE_PLACE, CLOUD_WHERE_WHY and CLOUD_WHERE_KIND and returns 0 only on a valid 3-column
# reply; returns 1 otherwise so callers fall back safely to normal transient retry handling.
cloud_rcb_where_cloud() {
  # shellcheck disable=SC2034 # read by callers such as scripts/cloud-build.sh
  CLOUD_WHERE_PLACE=""
  # shellcheck disable=SC2034
  CLOUD_WHERE_WHY=""
  # shellcheck disable=SC2034
  CLOUD_WHERE_KIND=""
  local out line place rest why kind
  out=$(RUNIC_BUILD_WHERE=cloud cloud_nolock runic-cloud-build --where 2>/dev/null) || return 1
  line=${out%%$'\n'*}
  case "$line" in
    *$'\t'*$'\t'*) ;;
    *) return 1 ;;
  esac
  place=${line%%$'\t'*}
  rest=${line#*$'\t'}
  why=${rest%%$'\t'*}
  kind=${rest#*$'\t'}
  case "$kind" in
    *$'\t'*) return 1 ;;
  esac
  case "$place:$kind" in
    cloud:cloud|pc:fallback|pc:away)
      # shellcheck disable=SC2034
      CLOUD_WHERE_PLACE=$place
      # shellcheck disable=SC2034
      CLOUD_WHERE_WHY=$why
      # shellcheck disable=SC2034
      CLOUD_WHERE_KIND=$kind
      return 0
      ;;
  esac
  return 1
}

cloud_vm_configured() {
  [ -n "$CLOUD_PROJECT" ] && [ -n "$CLOUD_ZONE" ] && [ -n "$CLOUD_VM" ] && [ -n "$CLOUD_USER" ] && [ -n "$GCLOUD" ]
}

# cloud_vm_register LABEL: count this process ($$) as a user of the VM.
cloud_vm_register() {
  mkdir -p -m 700 -- "$CLOUD_ACT" && [ ! -L "$CLOUD_ACT" ] && [ -O "$CLOUD_ACT" ] &&
    chmod 700 -- "$CLOUD_ACT" || _cloud_no_lock "unsafe active directory"
  (set -C; echo "$1 $(date +%s)" > "$CLOUD_ACT/$$") || _cloud_no_lock "cannot register this process"
  CLOUD_ME="$CLOUD_ACT/$$"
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

# The NAT address can change on every start. Use only a pre-existing pin for
# this instance. Otherwise leave strict SSH checking the address as usual.
cloud_vm_ssh_hostkey_opts() {
  local id pins="${HOME:-}/.ssh/google_compute_known_hosts"
  CLOUD_SSH_HOSTKEY_OPTS=()
  [ -n "${HOME:-}" ] && [ -f "$pins" ] || return 0
  id=$(cloud_nolock "$GCLOUD" compute instances describe "$CLOUD_VM" --project="$CLOUD_PROJECT" --zone="$CLOUD_ZONE" \
    --format='value(id)' 2>/dev/null) || return 0
  [[ $id =~ ^[0-9]+$ ]] || return 0
  if ssh-keygen -F "compute.$id" -f "$pins" 2>/dev/null |
      awk -v host="compute.$id" '($1 == host || $1 ~ /^\|1\|/) && NF >= 3 { found=1 } END { exit !found }'; then
    # shellcheck disable=SC2034 # used by the shared builder's SSH clients
    CLOUD_SSH_HOSTKEY_OPTS=(-o "HostKeyAlias=compute.$id" -o "UserKnownHostsFile=$pins")
  fi
}

# cloud_vm_start: start the VM and set CLOUD_HOST=user@ip and CLOUD_SSH_HOSTKEY_OPTS.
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
        cloud_vm_ssh_hostkey_opts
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
