#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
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

build_shell() {
    if [[ ! -f "${BUILD_DIR}/build.ninja" ]] || { [[ -n "${LADYBIRD_SDK_DIR:-}" ]] && ! grep -Fq "${LADYBIRD_SDK_DIR}" "${BUILD_DIR}/build.ninja"; }; then
        cmake -S "${ROOT_DIR}/shell" -B "${BUILD_DIR}" -G Ninja >&2
    fi
    cmake --build "${BUILD_DIR}" >&2
}

if [[ -n "${LADYBIRD_SDK_DIR:-}" ]]; then
    configure_graphics_env
    build_shell
    exec "${BIN}" "$@"
else
    exec nix develop "${ROOT_DIR}" --command bash -c '
        set -euo pipefail
        ROOT_DIR="$1"
        BUILD_DIR="$2"
        BIN="$3"
        shift 3
        if [[ -d /run/opengl-driver/share/vulkan/icd.d ]]; then
            case ":${XDG_DATA_DIRS:-}:" in
                *:/run/opengl-driver/share:*) ;;
                *) export XDG_DATA_DIRS="${XDG_DATA_DIRS:+${XDG_DATA_DIRS}:}/run/opengl-driver/share" ;;
            esac
        fi
        if [[ -d /run/opengl-driver/lib/dri && -z "${LIBVA_DRIVERS_PATH:-}" ]]; then
            export LIBVA_DRIVERS_PATH="/run/opengl-driver/lib/dri"
        fi
        if [[ ! -f "${BUILD_DIR}/build.ninja" ]] || { [[ -n "${LADYBIRD_SDK_DIR:-}" ]] && ! grep -Fq "${LADYBIRD_SDK_DIR}" "${BUILD_DIR}/build.ninja"; }; then
            cmake -S "${ROOT_DIR}/shell" -B "${BUILD_DIR}" -G Ninja >&2
        fi
        cmake --build "${BUILD_DIR}" >&2
        exec "${BIN}" "$@"
    ' _ "${ROOT_DIR}" "${BUILD_DIR}" "${BIN}" "$@"
fi
