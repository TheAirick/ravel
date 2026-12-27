#!/usr/bin/env bash
# Development launcher for Ravel.
#
# Scoped to dev launch only:
# - Requests only the `ravel-shell` build target (which explicitly depends on
#   `ravel-helper-launcher` and the shell's other runtime build dependencies in
#   shell/CMakeLists.txt), avoiding unit-test binaries on fresh launches.
# - Leaves CMake configure defaults intact (`RAVEL_BUILD_TESTS=ON`), so full
#   builds (`cmake --build build/shell`) and `ctest --test-dir build/shell`
#   keep working in the same build directory.
# - Applies a conservative bounded parallel job default (`min(4, max(1, cpus / 2))`)
#   to launch builds outside RunicOS as well, while respecting any explicit valid
#   `CMAKE_BUILD_PARALLEL_LEVEL`.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT_PATH="${SCRIPT_DIR}/$(basename "${BASH_SOURCE[0]}")"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/shell"
BIN="${BUILD_DIR}/ravel-shell"

configure_graphics_env() {
    # Keep host NixOS Vulkan ICDs and VA-API drivers discoverable by ladybird-gpu,
    # ladybird-video, and ladybird-probe even when launched outside a login shell.
    if [[ -d /run/opengl-driver/share/vulkan/icd.d ]]; then
        case ":${XDG_DATA_DIRS:-}:" in
            *:/run/opengl-driver/share:*) ;;
            *) export XDG_DATA_DIRS="${XDG_DATA_DIRS:+${XDG_DATA_DIRS}:}/run/opengl-driver/share" ;;
        esac
    fi
    if [[ -d /run/opengl-driver/lib/dri && -z "${LIBVA_DRIVERS_PATH:-}" ]]; then
        export LIBVA_DRIVERS_PATH="/run/opengl-driver/lib/dri"
    fi
}

resolve_build_jobs() {
    local explicit="${CMAKE_BUILD_PARALLEL_LEVEL:-}"
    if [[ "${explicit}" =~ ^[1-9][0-9]*$ ]]; then
        printf '%s\n' "${explicit}"
        return 0
    fi

    local cpus=""
    if command -v nproc >/dev/null 2>&1; then
        cpus="$(nproc 2>/dev/null || true)"
    fi
    if [[ ! "${cpus}" =~ ^[1-9][0-9]*$ ]] && command -v getconf >/dev/null 2>&1; then
        cpus="$(getconf _NPROCESSORS_ONLN 2>/dev/null || true)"
    fi
    if [[ ! "${cpus}" =~ ^[1-9][0-9]*$ ]]; then
        printf '1\n'
        return 0
    fi

    local jobs=$(( cpus / 2 ))
    if (( jobs < 1 )); then
        jobs=1
    elif (( jobs > 4 )); then
        jobs=4
    fi
    printf '%s\n' "${jobs}"
}

build_shell() {
    if [[ ! -f "${BUILD_DIR}/build.ninja" ]] || { [[ -n "${LADYBIRD_SDK_DIR:-}" ]] && ! grep -Fq -- "${LADYBIRD_SDK_DIR}" "${BUILD_DIR}/build.ninja"; }; then
        cmake -S "${ROOT_DIR}/shell" -B "${BUILD_DIR}" -G Ninja >&2
    fi
    local jobs
    jobs="$(resolve_build_jobs)"
    CMAKE_BUILD_PARALLEL_LEVEL="${jobs}" cmake --build "${BUILD_DIR}" --target ravel-shell --parallel "${jobs}" >&2
}

if [[ -n "${LADYBIRD_SDK_DIR:-}" || "${_RAVEL_RUN_IN_NIX_DEVELOP:-0}" == "1" ]]; then
    unset _RAVEL_RUN_IN_NIX_DEVELOP
    configure_graphics_env
    build_shell
    exec "${BIN}" "$@"
else
    exec nix develop "${ROOT_DIR}" --command env _RAVEL_RUN_IN_NIX_DEVELOP=1 bash "${SCRIPT_PATH}" "$@"
fi
