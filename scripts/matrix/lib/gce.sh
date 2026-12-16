# shellcheck shell=bash
# Throwaway test VMs for the hardware matrix (sourced by scripts/matrix/run.sh and bake-images.sh).
#
# Every VM is Spot, deletes itself when it stops or after MATRIX_MAX_RUN (<= 2 h), and carries the
# labels ravel-matrix=1, ravel-matrix-run=<run id> and ravel-matrix-row=<row id>. Nothing here
# touches any VM, disk, firewall, network or IAM setting it didn't create.
#
# Needs: GCLOUD, MATRIX_PROJECT, RUN_ID, MATRIX_TMP (per-run temp dir holding the SSH key).

MATRIX_MAX_RUN=${MATRIX_MAX_RUN:-7200s}

gce() { "$GCLOUD" --project="$MATRIX_PROJECT" --quiet "$@"; }

# gce_vm_name ROW: ravel-matrix-<run>-<row>, at most 63 characters.
gce_vm_name() { printf 'ravel-matrix-%s-%s' "$RUN_ID" "$1" | cut -c1-63 | sed 's/-*$//'; }

# gce_create NAME ZONE ROW MACHINE MIN_CPU GPU IMAGE_PROJECT IMAGE_FAMILY DISK_GB SSH_USER LOG
# Returns 0 when created; 75 for "no capacity / not offered here" (try another zone); 76 when the
# account itself may not create this (e.g. GPUs on a free-tier billing account: no zone will do); 77
# over a project quota that other VMs share (wait and retry); 78 over a quota of 0; else 1.
gce_create() {
  local name=$1 zone=$2 row=$3 machine=$4 min_cpu=$5 gpu=$6 iproj=$7 ifam=$8 disk=$9 user=${10} log=${11}
  local pub; pub=$(cat "$MATRIX_TMP/id_ed25519.pub")
  local args=(compute instances create "$name" --zone="$zone" --machine-type="$machine"
    --provisioning-model=SPOT --instance-termination-action=DELETE --max-run-duration="$MATRIX_MAX_RUN"
    --labels="ravel-matrix=1,ravel-matrix-run=$RUN_ID,ravel-matrix-row=$row"
    --metadata="ssh-keys=$user:$pub,block-project-ssh-keys=TRUE,enable-oslogin=FALSE"
    --image-project="$iproj" --image-family="$ifam" --boot-disk-size="${disk}GB" --boot-disk-type=pd-balanced
    --no-service-account --no-scopes)
  [ -n "$min_cpu" ] && args+=(--min-cpu-platform="$min_cpu")
  [ -n "$gpu" ] && args+=(--accelerator="type=$gpu,count=1" --maintenance-policy=TERMINATE)
  # shellcheck disable=SC2054 # one flag whose value has commas
  case "$machine" in
    c3-*|g2-*) args+=(--network-interface=network=default,nic-type=GVNIC) ;;
  esac
  date +%s > "$MATRIX_TMP/creating-$name"
  gce "${args[@]}" > "$log" 2>&1
  local rc=$?
  rm -f "$MATRIX_TMP/creating-$name"
  [ $rc = 0 ] && return 0
  # Whatever half-exists after a failed create is deleted (by label, at the latest by the sweep).
  gce_delete "$name" "$zone" >/dev/null 2>&1
  if grep -q -i -E 'billing account is currently in the free tier|upgrade to a paid billing account' "$log"; then
    return 76
  fi
  # Project quota (e.g. CPUS_ALL_REGIONS, shared with every other VM in the project): wait and retry.
  # A quota of 0 (e.g. GPUS_ALL_REGIONS never raised) won't free up: that's 78, no waiting.
  if grep -q -E 'QUOTA_EXCEEDED|Quota .* exceeded' "$log"; then
    grep -q -E 'Limit: 0(\.0)?[^0-9.]' "$log" && return 78
    return 77
  fi
  if grep -q -i -E 'ZONE_RESOURCE_POOL_EXHAUSTED|resource pool|does not have enough resources|stockout|not available in (the )?zone|is not supported in|does not exist in zone|Invalid value for field .resource\.(machineType|guestAccelerators)|unsupported|not found.*acceleratorTypes' "$log"; then
    return 75
  fi
  return 1
}

gce_delete() { # name zone
  gce compute instances delete "$1" --zone="$2" --delete-disks=all > /dev/null 2>&1
}

gce_ip() { # name zone [internal]
  local field='networkInterfaces[0].accessConfigs[0].natIP'
  [ "${3:-}" = internal ] && field='networkInterfaces[0].networkIP'
  gce compute instances describe "$1" --zone="$2" --format="value($field)" 2>/dev/null
}

gce_status() { # name zone -> RUNNING, ... or GONE
  gce compute instances describe "$1" --zone="$2" --format='value(status)' 2>/dev/null || echo GONE
}

# gce_list FILTER: "name zone" lines of the instances matching FILTER.
gce_list() {
  gce compute instances list --filter="$1" --format='value(name,zone.basename())' 2>/dev/null
}

# gce_delete_matching FILTER: delete every instance matching FILTER (in parallel); prints them.
gce_delete_matching() {
  local name zone pids=()
  while read -r name zone; do
    [ -n "$name" ] || continue
    echo "matrix: deleting $name ($zone)" >&2
    gce_delete "$name" "$zone" &
    pids+=($!)
  done < <(gce_list "$1")
  [ ${#pids[@]} -gt 0 ] && wait "${pids[@]}"
  return 0
}

# gce_sweep_run: delete every VM of this run, including ones whose create was still in flight when
# we were interrupted (the API finishes a create even if gcloud is killed): keep looking until no
# create has started in the last 150 s and none is left, for at most 10 minutes (then the leftovers
# check reports whatever is still there, and each VM still deletes itself at MATRIX_MAX_RUN).
gce_sweep_run() {
  local left newest now f end=$((SECONDS + 600))
  while :; do
    gce_delete_matching "labels.ravel-matrix-run=$RUN_ID"
    left=$(gce_list "labels.ravel-matrix-run=$RUN_ID")
    newest=0
    for f in "$MATRIX_TMP"/creating-*; do
      [ -e "$f" ] || continue
      [ "$(cat "$f")" -gt "$newest" ] && newest=$(cat "$f")
    done
    now=$(date +%s)
    [ -z "$left" ] && [ $((now - newest)) -ge 150 ] && break
    [ $SECONDS -ge $end ] && { echo "matrix: gave up sweeping run $RUN_ID after 10 minutes" >&2; break; }
    sleep 10
  done
  gce_delete_disks "(labels.ravel-matrix-run=$RUN_ID OR name~^ravel-matrix-$RUN_ID-) AND -users:*"
}

# gce_delete_disks FILTER: delete the (unattached) disks the filter matches.
gce_delete_disks() {
  local name zone
  while read -r name zone; do
    [ -n "$name" ] || continue
    echo "matrix: deleting disk $name ($zone)" >&2
    gce compute disks delete "$name" --zone="$zone" >/dev/null 2>&1
  done < <(gce compute disks list --filter="$1" --format='value(name,zone.basename())' 2>/dev/null)
}

# gce_sweep_all (scripts/matrix/run.sh --clean only): delete every matrix VM and unattached disk,
# whatever run made it, including another machine's run that is still going. Boot disks carry no
# labels, so disks are also matched by name.
gce_sweep_all() {
  gce_delete_matching "labels.ravel-matrix=1"
  gce_delete_disks "(labels.ravel-matrix=1 OR name~^ravel-matrix-) AND -users:*"
}

# gce_leftovers [all]: print this run's VMs and disks that still exist (should print nothing);
# with "all", every matrix VM and disk of any run.
gce_leftovers() {
  if [ "${1:-}" = all ]; then
    gce_list "labels.ravel-matrix=1"
    gce compute disks list --filter="labels.ravel-matrix=1 OR name~^ravel-matrix-" --format='value(name,zone.basename())' 2>/dev/null
  else
    gce_list "labels.ravel-matrix-run=$RUN_ID"
    gce compute disks list --filter="labels.ravel-matrix-run=$RUN_ID OR name~^ravel-matrix-$RUN_ID-" --format='value(name,zone.basename())' 2>/dev/null
  fi
}

# gce_leftovers_note: after a run's own check, say whether anything of other runs is labelled too
# (another run in progress, perhaps from another machine, or a leak for run.sh --clean).
gce_leftovers_note() {
  local others
  others=$(gce_leftovers all | grep -c .)
  if [ "$others" -gt 0 ]; then
    echo "matrix: note: $others other VM(s)/disk(s) of the matrix exist (another run, or a leak: scripts/matrix/run.sh --clean)" >&2
  else
    echo "matrix: nothing labelled ravel-matrix=1 remains" >&2
  fi
}

# SSH to a matrix VM with the run's throwaway key.
vm_ssh_opts() {
  printf '%s\n' -i "$MATRIX_TMP/id_ed25519" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=no \
    -o "UserKnownHostsFile=$MATRIX_TMP/known_hosts" -o ConnectTimeout=10 -o ServerAliveInterval=30 -o LogLevel=ERROR
}

vm_wait_ssh() { # user@ip seconds
  local opts; mapfile -t opts < <(vm_ssh_opts)
  local end=$((SECONDS + $2))
  while [ $SECONDS -lt $end ]; do
    ssh "${opts[@]}" "$1" true 2>/dev/null && return 0
    sleep 5
  done
  return 1
}
