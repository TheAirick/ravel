#!/usr/bin/env bash
# Offline tests for scripts/run-ravel.sh (RAV-384).
# Uses fake cmake, nix, and nproc inside throwaway temp roots — never invokes real Nix or CMake.
#   scripts/tests/run-ravel.sh
set -uo pipefail

main() {
    local src_root
    src_root="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)"
    local run_script="${src_root}/scripts/run-ravel.sh"

    TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/ravel-run-ravel-test-XXXXXX")" || return 70
    trap 'rm -rf "${TMP_DIR:-}"' EXIT
    local tmp="${TMP_DIR}"

    local fails=0
    check() {
        local name="$1"
        shift
        if "$@"; then
            echo "PASS: ${name}"
        else
            echo "FAIL: ${name}"
            fails=$((fails + 1))
        fi
    }

    local fake_bin="${tmp}/bin"
    mkdir -p "${fake_bin}"

    # Fake nproc controlled by FAKE_NPROC (defaults to 16).
    cat > "${fake_bin}/nproc" <<'EOF'
#!/usr/bin/env bash
if [[ "${FAKE_NPROC_FAIL:-0}" == "1" ]]; then
    exit 1
fi
printf '%s\n' "${FAKE_NPROC:-16}"
EOF
    chmod +x "${fake_bin}/nproc"

    # Fake getconf controlled by FAKE_GETCONF (used only when nproc fails).
    cat > "${fake_bin}/getconf" <<'EOF'
#!/usr/bin/env bash
if [[ "${FAKE_GETCONF_FAIL:-0}" == "1" ]]; then
    exit 1
fi
printf '%s\n' "${FAKE_GETCONF:-6}"
EOF
    chmod +x "${fake_bin}/getconf"

    # Fake cmake: logs every invocation (NUL-separated via printf '%q') and creates build.ninja
    # on configure or a fake ravel-shell binary on --build.
    cat > "${fake_bin}/cmake" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
log_file="${FAKE_LOG_DIR}/cmake.log"
{
    printf 'ENV_JOBS=%s' "${CMAKE_BUILD_PARALLEL_LEVEL:-<unset>}"
    for arg in "$@"; do
        printf ' | %s' "${arg}"
    done
    printf '\n'
} >> "${log_file}"

if [[ "${1:-}" == "-S" ]]; then
    echo "fake-cmake-configure-stdout"
    if [[ "${FAKE_CMAKE_CONFIGURE_FAIL:-0}" != "0" ]]; then
        exit "${FAKE_CMAKE_CONFIGURE_FAIL}"
    fi
    build_dir=""
    prev=""
    for arg in "$@"; do
        if [[ "${prev}" == "-B" ]]; then
            build_dir="${arg}"
            break
        fi
        prev="${arg}"
    done
    mkdir -p "${build_dir}"
    printf '# sdk=%s\n' "${LADYBIRD_SDK_DIR:-none}" > "${build_dir}/build.ninja"
elif [[ "${1:-}" == "--build" ]]; then
    echo "fake-cmake-build-stdout"
    if [[ "${FAKE_CMAKE_BUILD_FAIL:-0}" != "0" ]]; then
        exit "${FAKE_CMAKE_BUILD_FAIL}"
    fi
    build_dir="${2:-}"
    mkdir -p "${build_dir}"
    cat > "${build_dir}/ravel-shell" <<'EOS'
#!/usr/bin/env bash
set -euo pipefail
{
    printf 'SDK=%s\n' "${LADYBIRD_SDK_DIR:-<unset>}"
    printf 'INTERNAL=%s\n' "${_RAVEL_RUN_IN_NIX_DEVELOP:-<unset>}"
    printf 'ENV_JOBS=%s\n' "${CMAKE_BUILD_PARALLEL_LEVEL:-<unset>}"
    printf 'ARGC=%s\n' "$#"
    i=1
    for arg in "$@"; do
        printf 'ARG%d=%s\n' "$i" "$arg"
        i=$((i + 1))
    done
} > "${FAKE_LOG_DIR}/shell.log"
echo "fake-ravel-shell-stdout"
exit "${FAKE_SHELL_EXIT:-0}"
EOS
    chmod +x "${build_dir}/ravel-shell"
else
    echo "unexpected fake cmake args: $*" >&2
    exit 99
fi
EOF
    chmod +x "${fake_bin}/cmake"

    # Fake nix: verifies `nix develop <root> --command ...`, logs call, sets LADYBIRD_SDK_DIR
    # unless FAKE_NIX_NO_SDK=1, and execs the payload.
    cat > "${fake_bin}/nix" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
log_file="${FAKE_LOG_DIR}/nix.log"
{
    printf 'NIX'
    for arg in "$@"; do
        printf ' | %s' "${arg}"
    done
    printf '\n'
} >> "${log_file}"

if [[ "${FAKE_NIX_FAIL:-0}" != "0" ]]; then
    echo "fake nix failed" >&2
    exit "${FAKE_NIX_FAIL}"
fi

if [[ "${1:-}" != "develop" ]]; then
    echo "expected 'nix develop', got: $*" >&2
    exit 98
fi
shift 2 # develop <root>
if [[ "${1:-}" != "--command" ]]; then
    echo "expected '--command', got: $*" >&2
    exit 97
fi
shift
if [[ "${FAKE_NIX_NO_SDK:-0}" != "1" ]]; then
    export LADYBIRD_SDK_DIR="${FAKE_NIX_SDK:-/fake/nix/sdk-v1}"
fi
exec "$@"
EOF
    chmod +x "${fake_bin}/nix"

    make_root() {
        local root="$1"
        mkdir -p "${root}/scripts" "${root}/shell"
        cp "${run_script}" "${root}/scripts/run-ravel.sh"
        chmod +x "${root}/scripts/run-ravel.sh"
    }

    reset_logs() {
        local logs="$1"
        rm -rf "${logs}"
        mkdir -p "${logs}"
    }

    line_count() {
        local file="$1"
        if [[ -f "${file}" ]]; then
            wc -l < "${file}" | tr -d ' '
        else
            echo 0
        fi
    }

    # --- 1. Already-in-dev path: fresh configure + target selection + bounded default jobs + args ---
    local root1="${tmp}/repo-dev"
    local logs1="${tmp}/logs-1"
    make_root "${root1}"
    reset_logs "${logs1}"

    env -u CMAKE_BUILD_PARALLEL_LEVEL -u _RAVEL_RUN_IN_NIX_DEVELOP \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs1}" \
        FAKE_NPROC=16 \
        LADYBIRD_SDK_DIR="/fake/sdk/v1" \
        "${root1}/scripts/run-ravel.sh" --url "https://example.test/hello world" --flag=1 \
        > "${logs1}/stdout" 2> "${logs1}/stderr"
    local rc=$?

    check "in-dev fresh: exits 0 (got ${rc})" test "${rc}" -eq 0
    check "in-dev fresh: nix not invoked" test ! -e "${logs1}/nix.log"
    check "in-dev fresh: cmake invoked twice (configure + build)" test "$(line_count "${logs1}/cmake.log")" -eq 2
    check "in-dev fresh: configure uses Ninja without disabling tests" \
        grep -Fq " | -S | ${root1}/shell | -B | ${root1}/build/shell | -G | Ninja" "${logs1}/cmake.log"
    check "in-dev fresh: configure does not pass RAVEL_BUILD_TESTS=OFF" \
        bash -c "! grep -Fq 'RAVEL_BUILD_TESTS=OFF' '${logs1}/cmake.log'"
    check "in-dev fresh: build targets only ravel-shell with bounded default 4 on 16 CPUs" \
        grep -Fq "ENV_JOBS=4 | --build | ${root1}/build/shell | --target | ravel-shell | --parallel | 4" "${logs1}/cmake.log"
    check "in-dev fresh: cmake output goes to stderr, not stdout" \
        bash -c "grep -Fq 'fake-cmake-configure-stdout' '${logs1}/stderr' && grep -Fq 'fake-cmake-build-stdout' '${logs1}/stderr' && ! grep -Fq 'fake-cmake-' '${logs1}/stdout'"
    check "in-dev fresh: ravel-shell stdout preserved" \
        grep -Fxq "fake-ravel-shell-stdout" "${logs1}/stdout"
    check "in-dev fresh: CLI args with spaces preserved" \
        bash -c "grep -Fxq 'ARGC=3' '${logs1}/shell.log' && grep -Fxq 'ARG1=--url' '${logs1}/shell.log' && grep -Fxq 'ARG2=https://example.test/hello world' '${logs1}/shell.log' && grep -Fxq 'ARG3=--flag=1' '${logs1}/shell.log'"
    check "in-dev fresh: internal guard and build job override not leaked to ravel-shell" \
        bash -c "grep -Fxq 'INTERNAL=<unset>' '${logs1}/shell.log' && grep -Fxq 'ENV_JOBS=<unset>' '${logs1}/shell.log'"

    # --- 2. Already-in-dev warm build skips configure; SDK change triggers refresh ---
    reset_logs "${logs1}"
    env -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs1}" \
        FAKE_NPROC=16 \
        LADYBIRD_SDK_DIR="/fake/sdk/v1" \
        "${root1}/scripts/run-ravel.sh" > "${logs1}/stdout" 2> "${logs1}/stderr"
    rc=$?
    check "in-dev warm: exits 0 (got ${rc})" test "${rc}" -eq 0
    check "in-dev warm: skips configure (only 1 cmake call)" test "$(line_count "${logs1}/cmake.log")" -eq 1
    check "in-dev warm: still targets ravel-shell" \
        grep -Fq " | --build | ${root1}/build/shell | --target | ravel-shell | --parallel | 4" "${logs1}/cmake.log"

    reset_logs "${logs1}"
    env -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs1}" \
        FAKE_NPROC=16 \
        LADYBIRD_SDK_DIR="/fake/sdk/v2" \
        "${root1}/scripts/run-ravel.sh" > "${logs1}/stdout" 2> "${logs1}/stderr"
    rc=$?
    check "in-dev SDK refresh: exits 0 (got ${rc})" test "${rc}" -eq 0
    check "in-dev SDK refresh: re-runs configure + build (2 cmake calls)" test "$(line_count "${logs1}/cmake.log")" -eq 2
    check "in-dev SDK refresh: updated build.ninja with new SDK" \
        grep -Fq "/fake/sdk/v2" "${root1}/build/shell/build.ninja"

    # --- 3. nix develop path: fresh, SDK refresh, target selection, explicit jobs, args ---
    local root2="${tmp}/repo-nix"
    local logs2="${tmp}/logs-2"
    make_root "${root2}"
    reset_logs "${logs2}"

    env -u LADYBIRD_SDK_DIR -u CMAKE_BUILD_PARALLEL_LEVEL -u _RAVEL_RUN_IN_NIX_DEVELOP \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs2}" \
        FAKE_NPROC=4 \
        FAKE_NIX_SDK="/fake/nix/sdk-v1" \
        "${root2}/scripts/run-ravel.sh" --tab "one two" \
        > "${logs2}/stdout" 2> "${logs2}/stderr"
    rc=$?

    check "nix develop fresh: exits 0 (got ${rc})" test "${rc}" -eq 0
    check "nix develop fresh: nix invoked once with root dir" \
        bash -c "test '$(line_count "${logs2}/nix.log")' -eq 1 && grep -Fq 'NIX | develop | ${root2} | --command | ' '${logs2}/nix.log'"
    check "nix develop fresh: configure + build (2 cmake calls)" test "$(line_count "${logs2}/cmake.log")" -eq 2
    check "nix develop fresh: build targets only ravel-shell with bounded default 2 on 4 CPUs" \
        grep -Fq "ENV_JOBS=2 | --build | ${root2}/build/shell | --target | ravel-shell | --parallel | 2" "${logs2}/cmake.log"
    check "nix develop fresh: args with spaces preserved and internal guard unset" \
        bash -c "grep -Fxq 'ARGC=2' '${logs2}/shell.log' && grep -Fxq 'ARG1=--tab' '${logs2}/shell.log' && grep -Fxq 'ARG2=one two' '${logs2}/shell.log' && grep -Fxq 'INTERNAL=<unset>' '${logs2}/shell.log'"

    # nix develop SDK refresh + explicit CMAKE_BUILD_PARALLEL_LEVEL
    reset_logs "${logs2}"
    env -u LADYBIRD_SDK_DIR \
        CMAKE_BUILD_PARALLEL_LEVEL=7 \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs2}" \
        FAKE_NPROC=16 \
        FAKE_NIX_SDK="/fake/nix/sdk-v2" \
        "${root2}/scripts/run-ravel.sh" > "${logs2}/stdout" 2> "${logs2}/stderr"
    rc=$?
    check "nix develop refresh + explicit jobs: exits 0 (got ${rc})" test "${rc}" -eq 0
    check "nix develop refresh + explicit jobs: re-configures on new SDK" test "$(line_count "${logs2}/cmake.log")" -eq 2
    check "nix develop refresh + explicit jobs: respects explicit CMAKE_BUILD_PARALLEL_LEVEL=7" \
        grep -Fq "ENV_JOBS=7 | --build | ${root2}/build/shell | --target | ravel-shell | --parallel | 7" "${logs2}/cmake.log"

    # nix develop recursion guard if nix does not export LADYBIRD_SDK_DIR
    reset_logs "${logs2}"
    env -u LADYBIRD_SDK_DIR -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs2}" \
        FAKE_NPROC=8 \
        FAKE_NIX_NO_SDK=1 \
        "${root2}/scripts/run-ravel.sh" > "${logs2}/stdout" 2> "${logs2}/stderr"
    rc=$?
    check "nix develop without SDK var: no infinite recursion (nix called once, exits 0)" \
        bash -c "test '${rc}' -eq 0 && test '$(line_count "${logs2}/nix.log")' -eq 1"

    # --- 4. Default job bounds across CPU counts and invalid CMAKE_BUILD_PARALLEL_LEVEL ---
    local cpu expected
    for pair in 1:1 2:1 3:1 4:2 6:3 8:4 16:4 32:4; do
        cpu="${pair%%:*}"
        expected="${pair##*:}"
        reset_logs "${logs1}"
        env -u CMAKE_BUILD_PARALLEL_LEVEL \
            PATH="${fake_bin}:${PATH}" \
            FAKE_LOG_DIR="${logs1}" \
            FAKE_NPROC="${cpu}" \
            LADYBIRD_SDK_DIR="/fake/sdk/v2" \
            "${root1}/scripts/run-ravel.sh" > "${logs1}/stdout" 2> "${logs1}/stderr"
        rc=$?
        check "default jobs for nproc=${cpu} -> ${expected} (rc=${rc})" \
            bash -c "test '${rc}' -eq 0 && grep -Fq 'ENV_JOBS=${expected} | --build | ${root1}/build/shell | --target | ravel-shell | --parallel | ${expected}' '${logs1}/cmake.log'"
    done

    local bad_jobs
    for bad_jobs in "" "0" "-2" "04" "abc" "4 "; do
        reset_logs "${logs1}"
        env CMAKE_BUILD_PARALLEL_LEVEL="${bad_jobs}" \
            PATH="${fake_bin}:${PATH}" \
            FAKE_LOG_DIR="${logs1}" \
            FAKE_NPROC=6 \
            LADYBIRD_SDK_DIR="/fake/sdk/v2" \
            "${root1}/scripts/run-ravel.sh" > "${logs1}/stdout" 2> "${logs1}/stderr"
        rc=$?
        check "invalid CMAKE_BUILD_PARALLEL_LEVEL='${bad_jobs}' falls back to bounded default 3" \
            bash -c "test '${rc}' -eq 0 && grep -Fq 'ENV_JOBS=3 | --build | ${root1}/build/shell | --target | ravel-shell | --parallel | 3' '${logs1}/cmake.log'"
    done

    reset_logs "${logs1}"
    env -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs1}" \
        FAKE_NPROC_FAIL=1 \
        FAKE_GETCONF=6 \
        LADYBIRD_SDK_DIR="/fake/sdk/v2" \
        "${root1}/scripts/run-ravel.sh" > "${logs1}/stdout" 2> "${logs1}/stderr"
    rc=$?
    check "default jobs falls back to getconf when nproc fails (6 -> 3)" \
        bash -c "test '${rc}' -eq 0 && grep -Fq 'ENV_JOBS=3 | --build | ${root1}/build/shell | --target | ravel-shell | --parallel | 3' '${logs1}/cmake.log'"

    reset_logs "${logs1}"
    env -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs1}" \
        FAKE_NPROC_FAIL=1 \
        FAKE_GETCONF_FAIL=1 \
        LADYBIRD_SDK_DIR="/fake/sdk/v2" \
        "${root1}/scripts/run-ravel.sh" > "${logs1}/stdout" 2> "${logs1}/stderr"
    rc=$?
    check "default jobs falls back to 1 when both nproc and getconf fail" \
        bash -c "test '${rc}' -eq 0 && grep -Fq 'ENV_JOBS=1 | --build | ${root1}/build/shell | --target | ravel-shell | --parallel | 1' '${logs1}/cmake.log'"

    reset_logs "${logs1}"
    env CMAKE_BUILD_PARALLEL_LEVEL=1 \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs1}" \
        FAKE_NPROC=16 \
        LADYBIRD_SDK_DIR="/fake/sdk/v2" \
        "${root1}/scripts/run-ravel.sh" > "${logs1}/stdout" 2> "${logs1}/stderr"
    rc=$?
    check "explicit CMAKE_BUILD_PARALLEL_LEVEL=1 respected on in-dev path" \
        bash -c "test '${rc}' -eq 0 && grep -Fq 'ENV_JOBS=1 | --build | ${root1}/build/shell | --target | ravel-shell | --parallel | 1' '${logs1}/cmake.log'"

    # --- 5. Paths with spaces on both paths ---
    local space_root="${tmp}/ravel repo with spaces/sub dir"
    local logs_space="${tmp}/logs-space"
    make_root "${space_root}"
    reset_logs "${logs_space}"

    env -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs_space}" \
        FAKE_NPROC=8 \
        LADYBIRD_SDK_DIR="/fake/sdk with spaces/v1" \
        "${space_root}/scripts/run-ravel.sh" "arg with spaces" \
        > "${logs_space}/stdout" 2> "${logs_space}/stderr"
    rc=$?
    check "paths with spaces (in-dev): exits 0 and quotes paths cleanly" \
        bash -c "test '${rc}' -eq 0 && grep -Fq ' | -S | ${space_root}/shell | -B | ${space_root}/build/shell | -G | Ninja' '${logs_space}/cmake.log' && grep -Fq ' | --build | ${space_root}/build/shell | --target | ravel-shell | --parallel | 4' '${logs_space}/cmake.log' && grep -Fxq 'ARG1=arg with spaces' '${logs_space}/shell.log'"

    reset_logs "${logs_space}"
    env -u LADYBIRD_SDK_DIR -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs_space}" \
        FAKE_NPROC=8 \
        FAKE_NIX_SDK="/fake/sdk with spaces/v2" \
        "${space_root}/scripts/run-ravel.sh" "nix arg with spaces" \
        > "${logs_space}/stdout" 2> "${logs_space}/stderr"
    rc=$?
    check "paths with spaces (nix develop): exits 0, refreshes SDK, and quotes paths cleanly" \
        bash -c "test '${rc}' -eq 0 && grep -Fq 'NIX | develop | ${space_root} | --command | ' '${logs_space}/nix.log' && test '$(line_count "${logs_space}/cmake.log")' -eq 2 && grep -Fxq 'ARG1=nix arg with spaces' '${logs_space}/shell.log'"

    # --- 6. Failure and error-code propagation ---
    local root_fail="${tmp}/repo-fail"
    local logs_fail="${tmp}/logs-fail"
    make_root "${root_fail}"

    # Configure failure (in-dev)
    reset_logs "${logs_fail}"
    env -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs_fail}" \
        FAKE_CMAKE_CONFIGURE_FAIL=23 \
        LADYBIRD_SDK_DIR="/fake/sdk/v1" \
        "${root_fail}/scripts/run-ravel.sh" > "${logs_fail}/stdout" 2> "${logs_fail}/stderr"
    rc=$?
    check "failure: configure error propagates exit 23 and stops before build/exec" \
        bash -c "test '${rc}' -eq 23 && test '$(line_count "${logs_fail}/cmake.log")' -eq 1 && test ! -e '${logs_fail}/shell.log'"

    # Build failure (nix develop)
    reset_logs "${logs_fail}"
    env -u LADYBIRD_SDK_DIR -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs_fail}" \
        FAKE_CMAKE_BUILD_FAIL=17 \
        "${root_fail}/scripts/run-ravel.sh" > "${logs_fail}/stdout" 2> "${logs_fail}/stderr"
    rc=$?
    check "failure: build error in nix develop propagates exit 17 and does not exec ravel-shell" \
        bash -c "test '${rc}' -eq 17 && test ! -e '${logs_fail}/shell.log'"

    # Nix develop failure
    reset_logs "${logs_fail}"
    env -u LADYBIRD_SDK_DIR -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs_fail}" \
        FAKE_NIX_FAIL=19 \
        "${root_fail}/scripts/run-ravel.sh" > "${logs_fail}/stdout" 2> "${logs_fail}/stderr"
    rc=$?
    check "failure: nix develop error propagates exit 19 and never invokes cmake" \
        bash -c "test '${rc}' -eq 19 && test ! -e '${logs_fail}/cmake.log' && test ! -e '${logs_fail}/shell.log'"

    # ravel-shell exit code propagation
    reset_logs "${logs_fail}"
    env -u CMAKE_BUILD_PARALLEL_LEVEL \
        PATH="${fake_bin}:${PATH}" \
        FAKE_LOG_DIR="${logs_fail}" \
        FAKE_SHELL_EXIT=42 \
        LADYBIRD_SDK_DIR="/fake/sdk/v1" \
        "${root_fail}/scripts/run-ravel.sh" > "${logs_fail}/stdout" 2> "${logs_fail}/stderr"
    rc=$?
    check "failure: ravel-shell exit 42 propagates directly" test "${rc}" -eq 42

    if [[ "${fails}" -eq 0 ]]; then
        echo "run-ravel: all checks passed"
    else
        echo "run-ravel: ${fails} check(s) failed"
    fi
    [[ "${fails}" -eq 0 ]]
}

main "$@"
exit $?
