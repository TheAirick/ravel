#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/shell"
BIN="${BUILD_DIR}/ravel-shell"

build_shell() {
    if [[ ! -f "${BUILD_DIR}/build.ninja" ]] || { [[ -n "${LADYBIRD_SDK_DIR:-}" ]] && ! grep -Fq "${LADYBIRD_SDK_DIR}" "${BUILD_DIR}/build.ninja"; }; then
        cmake -S "${ROOT_DIR}/shell" -B "${BUILD_DIR}" -G Ninja >&2
    fi
    cmake --build "${BUILD_DIR}" >&2
}

if [[ -n "${LADYBIRD_SDK_DIR:-}" ]]; then
    build_shell
    exec "${BIN}" "$@"
else
    exec nix develop "${ROOT_DIR}" --command bash -c '
        set -euo pipefail
        ROOT_DIR="$1"
        BUILD_DIR="$2"
        BIN="$3"
        shift 3
        if [[ ! -f "${BUILD_DIR}/build.ninja" ]] || { [[ -n "${LADYBIRD_SDK_DIR:-}" ]] && ! grep -Fq "${LADYBIRD_SDK_DIR}" "${BUILD_DIR}/build.ninja"; }; then
            cmake -S "${ROOT_DIR}/shell" -B "${BUILD_DIR}" -G Ninja >&2
        fi
        cmake --build "${BUILD_DIR}" >&2
        exec "${BIN}" "$@"
    ' _ "${ROOT_DIR}" "${BUILD_DIR}" "${BIN}" "$@"
fi
