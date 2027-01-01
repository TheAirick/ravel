#!/usr/bin/env bash
# Remote body. All input except the source tree comes from the invoking checkout.
set -euo pipefail
run=$PWD
source "$run/options"
slot=$HOME/ravel-fast/$key
build=$slot/build
logs=$run/logs
summary=$run/summary.md
mkdir "$logs"
echo "# Focused checks for $sha (worktree=$worktree, base=$base)" > "$summary"
expected=$(<expected)
python3 cloud_fast.py sync stage "$key" "$expected" > "$logs/sync.log" 2>&1 || {
  cat "$logs/sync.log" >&2
  echo 'Source verification failed. No build ran.' >> "$summary"
  exit 70
}
printf '\nLocal and remote SHA-256 match: %s\n\nTargets: %s\n\n' "$expected" "$targets" >> "$summary"
cd "$slot/src"
if (( clean )); then rm -rf -- "$build"; fi
export NIX_CONFIG='experimental-features = nix-command flakes'
timeout -k 5 "$timeout" nix print-dev-env > "$run/dev-env" 2>"$logs/dev-env.log" || {
  echo 'Could not enter the dev shell.' >> "$summary"
  cat "$logs/dev-env.log" >&2
  exit 1
}
set +u
source "$run/dev-env"
set -eu
export CARGO_TARGET_DIR="$build/cargo"
echo '| Step | Result | Seconds | QML diagnostic lines | Gate warning count |' >> "$summary"
echo '| --- | --- | ---: | ---: | ---: |' >> "$summary"

compile() {
  local -a requested
  read -ra requested <<< "$targets"
  timeout -k 5 "$timeout" cmake -S shell -B "$build" -G Ninja || return
  # A cold shell has hundreds of objects. Give each bounded batch its own
  # watchdog and still ask Ninja for the complete requested targets at the end.
  timeout -k 5 "$timeout" ninja -C "$build" -n "${requested[@]}" > "$run/plan" || return
  local -a objects
  mapfile -t objects < <(sed -nE 's/^.*Building CXX object ([^ ]+\.o)$/\1/p' "$run/plan")
  local i
  for ((i=0; i+80<${#objects[@]}; i+=80)); do
    echo "Building object batch $i of ${#objects[@]}" >&3
    timeout -k 5 "$timeout" ninja -C "$build" -j16 "${objects[@]:i:80}" || return
  done
  timeout -k 5 "$timeout" ninja -C "$build" -j16 "${requested[@]}" || return
  # Both gates exercise the real CLI, and agent-bridge also needs the raveld
  # Lightweight worker binary. Build both from the same checkout even when the
  # caller requested just one gate without the Rust test suite.
  if [[ " $gates " == *" agent-bridge "* || " $gates " == *" palette "* ]]; then
    timeout -k 5 "$timeout" cargo build --locked -p ravel-cli -p raveld
  fi
}

isolated() (
  set -e
  temp=$(mktemp -d) || exit 70
  trap 'rm -rf -- "$temp"' EXIT
  mkdir -m 700 "$temp"/{bin,cwd,home,config,data,state,cache,run,tmp} || exit 70
  cd "$temp/cwd" || exit 70
  # Keep mock sockets available to the C++ tests. Only the browser gets
  # integration kill switches.
  unset RAVEL_CLI_BIN
  export DBUS_SESSION_BUS_ADDRESS=disabled:
  if [[ $1 == */ravel-shell ]]; then
    export RAVEL_DISABLE_MPRIS=1 RAVEL_DISABLE_HYPRLAND_PIP_IPC=1
    if [[ ${2:-} == --verify-agent-bridge || ${2:-} == --verify-palette ]]; then
      export RAVEL_CLI_BIN="$CARGO_TARGET_DIR/debug/ravel"
    fi
    if [[ ${2:-} == --verify-agent-bridge ]]; then
      # As in cloud-test, the freeze checks need the VM's user systemd.
      export DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$UID/bus"
    fi
  else
    # Qt searches beside the executable as well as in cwd. The generated
    # Ravel/Shell/qmldir points at resources only the shell embeds (RAV-482).
    local binary=$temp/bin/${1##*/}
    cp -- "$1" "$binary" || exit 70
    if [[ $1 == */ravel-lifecycle-tests ]]; then
      cp -- "$build/ravel-helper-launcher" "$temp/bin/" || exit 70
    fi
    shift
    set -- "$binary" "$@"
  fi
  env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u XAUTHORITY \
    HOME="$temp/home" XDG_CONFIG_HOME="$temp/config" XDG_DATA_HOME="$temp/data" \
    XDG_STATE_HOME="$temp/state" XDG_CACHE_HOME="$temp/cache" XDG_RUNTIME_DIR="$temp/run" \
    TMPDIR="$temp/tmp" QT_QPA_PLATFORM=offscreen \
    timeout -k 5 "$timeout" "$@"
)

failed=0
step() {
  local name=$1 log=$logs/$1.log start=$SECONDS rc=0 result=PASS qml=- reported=-
  shift
  echo "Running $name"
  "$@" 3>&1 > "$log" 2>&1 || rc=$?
  if [[ $1 == isolated ]]; then
    qml=$(grep -aE '^QML warning|\.qml:[0-9]+|QQml[A-Za-z]*|qt\.qml\.|ReferenceError|TypeError|Binding loop|Unable to assign' "$log" |
      grep -avcE '^PASS([ :]|$)|^ravel-shell: verify-[a-z0-9-]+ \[.*\] PASS' || :)
    if [[ $name == verify-* ]]; then
      reported=$(grep -aoE 'warnings=[0-9]+' "$log" | tail -1 | cut -d= -f2 || :)
    fi
    if grep -aqE '^FAIL([^A-Za-z]|$)|^ravel-shell: verify-[a-z0-9-]+ \[.*\] FAIL' "$log"; then rc=1; fi
  fi
  if ((rc)); then
    result="FAIL ($rc)"
    failed=1
    tail -25 "$log" >&2
  fi
  echo "| $name | $result | $((SECONDS-start)) | $qml | ${reported:--} |" | tee -a "$summary"
}

step build compile
python3 - "$run/changed" "$logs/build.log" "$summary" <<'PY'
import json, pathlib, re, sys
changed, log, summary = map(pathlib.Path, sys.argv[1:])
paths = set(json.loads(changed.read_text()))
warnings = [line for line in log.read_text(errors="replace").splitlines() if "warning:" in line]
def modified(line):
    file = re.split(r":\d+:|: warning:", line, maxsplit=1)[0]
    return any(file == p or file.endswith("/" + p) for p in paths)
with summary.open("a") as output:
    print(f"| Compiler warnings | {sum(map(modified, warnings))} on changed files, {len(warnings)} total | | | |", file=output)
PY
if ((changelog)); then step changelog timeout -k 5 "$timeout" python3 scripts/changelog.py --check; fi
if grep -q '^| build | PASS ' "$summary"; then
  for test in $tests; do step "$test" isolated "$build/$test"; done
  for gate in $gates; do step "verify-$gate" isolated "$build/ravel-shell" "--verify-$gate"; done
fi
if ((rust)); then
  step fmt timeout -k 5 "$timeout" cargo fmt --all -- --check
  step clippy timeout -k 5 "$timeout" cargo clippy --workspace --all-targets -- -D warnings
  step cargo-test timeout -k 5 "$timeout" cargo test --workspace
fi
((failed == 0)) || exit 1
printf '\nAll selected steps passed.\n' >> "$summary"
