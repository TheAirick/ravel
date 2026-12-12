#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/shell"
BIN="${BUILD_DIR}/ravel-shell"

run_in_env() {
    if [[ -n "${LADYBIRD_SDK_DIR:-}" ]]; then
        "$@"
    else
        nix develop "${ROOT_DIR}" --command "$@"
    fi
}

if [[ ! -x "${BIN}" ]]; then
    echo "Building ravel-shell..."
    run_in_env cmake -S "${ROOT_DIR}/shell" -B "${BUILD_DIR}" -G Ninja
    run_in_env cmake --build "${BUILD_DIR}"
fi

exec run_in_env "${BIN}" "$@"
