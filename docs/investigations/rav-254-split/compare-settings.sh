#!/usr/bin/env bash
# RAV-254: do two builds of Ravel read, change and save settings the same way, byte for byte?
#
#     nix develop --command docs/investigations/rav-254-split/compare-settings.sh <old tree> <new tree> [folder for the logs]
#
# Each tree is a Ravel checkout where `ravel-config-parity-tests` has been built in build/shell. The probe is linked
# with that tree's own settings objects, run in a throwaway folder of its own, and the two logs are compared.
# Exits 0 only if they are identical.
set -euo pipefail
ulimit -c 0
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
old=$(cd "$1" && pwd) new=$(cd "$2" && pwd)
out=${3:-$(mktemp -d)}
mkdir -p "$out"
out=$(cd "$out" && pwd)
scratch=$(mktemp -d /dev/shm/rav-254-probe.XXXXXX)
trap 'chmod -R u+w "$scratch"; rm -rf "$scratch"' EXIT

# Every short string literal of the settings file as it was before the split.
git -C "$here" show 15c05f3:shell/src/config/RavelConfig.cpp \
    | grep -oE 'QStringLiteral\("([^"\\%]|%s){1,60}"\)' | sed -E 's/^QStringLiteral\("//; s/"\)$//' | LC_ALL=C sort -u >"$out/words.txt"

run() { # <name> <tree>
    local name=$1 tree=$2 object="$out/probe-$1.o" binary="$out/probe-$1" commands compile link
    commands=$(ninja -C "$tree/build/shell" -t commands ravel-config-parity-tests)
    compile=$(grep -E -- '-c [^ ]*test_config_parity\.cpp' <<<"$commands" | sed -E \
        "s#-c [^ ]*test_config_parity\.cpp#-c $here/settings-probe.cpp#; s# -o [^ ]+# -o $object#; s# -M[TF] [^ ]+##g; s# -MD##")
    link=$(tail -1 <<<"$commands" | sed -E \
        "s#[^ ]*test_config_parity\.cpp\.o#$object#; s# -o ravel-config-parity-tests# -o $binary#")
    (cd "$tree/build/shell" && eval "$compile" && eval "$link")
    local part parts=() place
    for part in files values rest; do
        place="$scratch/$name-$part"
        mkdir -p "$place/home"
        timeout 120 env -i HOME="$place/home" XDG_RUNTIME_DIR="$place/home" PATH=/nonexistent QT_QPA_PLATFORM=offscreen \
            QT_FORCE_STDERR_LOGGING=1 LC_ALL=C.UTF-8 \
            "$binary" "$out/words.txt" "$here/samples" "$new/tests/fixtures/config-parity" "$place" $part 2>"$out/$name-$part.err" \
            | sed "s#$place#/scratch#g" >"$out/$name-$part.log" &
        parts+=($!)
    done
    for part in "${parts[@]}"; do wait "$part" || { cat "$out/$name"-*.err >&2; return 1; }; done
    cat "$out/$name"-{files,values,rest}.log >"$out/$name.log"
    cat "$out/$name"-{files,values,rest}.err >"$out/$name.err"
    echo "$name: $(wc -l <"$out/$name.log") lines, $(grep -c '^saved after' "$out/$name.log") saves, $(grep -c '^#####' "$out/$name.log") cases, sha256 $(sha256sum "$out/$name.log" | cut -c1-16)"
}
run old "$old" & run_old=$!
run new "$new" & run_new=$!
wait $run_old
wait $run_new
if cmp "$out/old.log" "$out/new.log" && cmp "$out/old.err" "$out/new.err"; then
    echo "OK: identical ($(wc -l <"$out/words.txt") words tried on every setting; logs in $out)"
else
    diff "$out/old.log" "$out/new.log" | head -40
    exit 1
fi
