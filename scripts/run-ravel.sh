#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/shell"
BIN="${BUILD_DIR}/ravel-shell"

if [[ ! -x "${BIN}" ]]; then
    echo "Building ravel-shell..."
    if [[ -n "${LADYBIRD_SDK_DIR:-}" ]]; then
        cmake -S "${ROOT_DIR}/shell" -B "${BUILD_DIR}" -G Ninja
        cmake --build "${BUILD_DIR}"
    else
        nix develop "${ROOT_DIR}" --command bash -c '
            set -euo pipefail
            cmake -S "$1/shell" -B "$2" -G Ninja
            cmake --build "$2"
        ' _ "${ROOT_DIR}" "${BUILD_DIR}"
    fi
fi

if [[ -n "${LADYBIRD_SDK_DIR:-}" ]]; then
    exec "${BIN}" "$@"
else
    exec nix develop "${ROOT_DIR}" --command "${BIN}" "$@"
fi
