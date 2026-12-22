#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PIN_FILE="${ROOT_DIR}/pins/ladybird.json"

if [[ ! -f "${PIN_FILE}" ]]; then
    echo "error: pin file not found at ${PIN_FILE}" >&2
    exit 1
fi

if ! command -v jq >/dev/null 2>&1; then
    echo "error: jq is required (run inside 'nix develop')" >&2
    exit 1
fi

PIN_REPO="$(jq -r '.repo' "${PIN_FILE}")"
PIN_STRATEGY="$(jq -r '.strategy' "${PIN_FILE}")"
PIN_VERSION="$(jq -r '.version' "${PIN_FILE}")"
PIN_REV="$(jq -r '.rev' "${PIN_FILE}")"
PIN_DATE="$(jq -r '.commit_date' "${PIN_FILE}")"

echo "Verifying upstream Ladybird pin:"
echo "  repo:     ${PIN_REPO}"
echo "  strategy: ${PIN_STRATEGY}"
echo "  version:  ${PIN_VERSION}"
echo "  rev:      ${PIN_REV}"
echo "  date:     ${PIN_DATE}"

# Resolve LADYBIRD_PREFIX from nix develop env or build .#ladybird-engine
if [[ -z "${LADYBIRD_PREFIX:-}" ]]; then
    echo "LADYBIRD_PREFIX not set; resolving via nix build --no-link .#ladybird-engine..."
    LADYBIRD_PREFIX="$(nix build --no-link --print-out-paths "${ROOT_DIR}#ladybird-engine")"
fi

if [[ ! -d "${LADYBIRD_PREFIX}" ]]; then
    echo "error: LADYBIRD_PREFIX does not exist: ${LADYBIRD_PREFIX}" >&2
    exit 1
fi

# Verify flake derivation rev matches pins/ladybird.json
if [[ -n "${LADYBIRD_PIN_REV:-}" && "${LADYBIRD_PIN_REV}" != "${PIN_REV}" ]]; then
    echo "error: env LADYBIRD_PIN_REV (${LADYBIRD_PIN_REV}) != pins/ladybird.json (${PIN_REV})" >&2
    exit 1
fi

if command -v nix >/dev/null 2>&1; then
    FLAKE_REV="$(nix eval --raw "${ROOT_DIR}#packages.$(nix eval --impure --raw --expr builtins.currentSystem).ladybird-engine.src.rev")"
    if [[ "${FLAKE_REV}" != "${PIN_REV}" ]]; then
        echo "error: flake ladybird-engine src.rev (${FLAKE_REV}) != pins/ladybird.json (${PIN_REV})" >&2
        exit 1
    fi
    echo "  flake:    verified (${FLAKE_REV})"
fi

echo "  prefix:   ${LADYBIRD_PREFIX}"

# Verify shared libraries required for LibWebView embedding
REQUIRED_LIBS=(
    "lib/liblagom-webview.so"
    "lib/liblagom-core.so"
    "lib/liblagom-ipc.so"
    "lib/liblagom-gfx.so"
    "lib/liblagom-url.so"
    "lib/liblagom-compositing.so"
    "lib/liblagom-requests.so"
    "lib/liblagom-web.so"
)

for rel in "${REQUIRED_LIBS[@]}"; do
    if [[ ! -e "${LADYBIRD_PREFIX}/${rel}" ]]; then
        echo "error: missing required Ladybird library: ${LADYBIRD_PREFIX}/${rel}" >&2
        exit 1
    fi
done
echo "  libs:     ${#REQUIRED_LIBS[@]} core shared libraries verified"

# Verify multi-process helper binaries (post-Alpha ladybird-* naming, with fallback to pre-rename names)
if [[ -x "${LADYBIRD_PREFIX}/libexec/ladybird-render" ]]; then
    REQUIRED_HELPERS=(
        "libexec/ladybird-render"
        "libexec/ladybird-net"
        "libexec/ladybird-gpu"
        "libexec/ladybird-image"
        "libexec/ladybird-audio"
        "libexec/ladybird-media"
        "libexec/ladybird-video"
        "libexec/ladybird-camera"
        "libexec/ladybird-screen"
        "libexec/ladybird-hub"
        "libexec/ladybird-probe"
        "libexec/ladybird-webrtc"
    )
    RENDER_HELPER="libexec/ladybird-render"
    NET_HELPER="libexec/ladybird-net"
else
    REQUIRED_HELPERS=(
        "libexec/WebContent"
        "libexec/RequestServer"
        "libexec/Compositor"
        "libexec/ImageDecoder"
        "libexec/AudioServer"
        "libexec/MediaServer"
        "libexec/VideoDecoderServer"
        "libexec/WebWorker"
    )
    RENDER_HELPER="libexec/WebContent"
    NET_HELPER="libexec/RequestServer"
fi

for rel in "${REQUIRED_HELPERS[@]}"; do
    if [[ ! -x "${LADYBIRD_PREFIX}/${rel}" ]]; then
        echo "error: missing or non-executable helper binary: ${LADYBIRD_PREFIX}/${rel}" >&2
        exit 1
    fi
done
echo "  helpers:  ${#REQUIRED_HELPERS[@]} multi-process helper binaries verified"

# Verify key LibWebView embedding headers
REQUIRED_HEADERS=(
    "include/LibWebView/Application.h"
    "include/LibWebView/ViewImplementation.h"
    "include/LibWebView/HeadlessWebView.h"
    "include/LibWebView/Profile.h"
    "include/LibWebView/WebContentClient.h"
    "include/LibWebView/CompositorPresentationClient.h"
    "include/LibWebView/PageBackingStores.h"
    "include/LibWebView/RequestServerManager.h"
    "include/LibWebView/CookieJar.h"
    "include/LibWebView/AccessibilityTreeManager.h"
    "share/Ladybird/LadybirdConfig.cmake"
    "share/Ladybird/ladybirdTargets.cmake"
)

for rel in "${REQUIRED_HEADERS[@]}"; do
    if [[ ! -f "${LADYBIRD_PREFIX}/${rel}" ]]; then
        echo "error: missing required Ladybird SDK file: ${LADYBIRD_PREFIX}/${rel}" >&2
        exit 1
    fi
done
echo "  headers:  ${#REQUIRED_HEADERS[@]} key LibWebView headers & CMake configs verified"

# Smoke-check helper process execution
"${LADYBIRD_PREFIX}/${RENDER_HELPER}" --help >/dev/null
"${LADYBIRD_PREFIX}/${NET_HELPER}" --help >/dev/null
echo "  runtime:  $(basename "${RENDER_HELPER}") --help & $(basename "${NET_HELPER}") --help exited 0"

echo "OK: Pinned upstream Ladybird (${PIN_VERSION} @ ${PIN_REV}) verified."
