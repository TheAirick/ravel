#!/usr/bin/env bash
set -euo pipefail

# Dev-time helper to vendor MIT Wonder Icons from upstream aquila-lab/wonder-icons
# at a pinned commit. Outputs are committed in-tree so Nix builds stay 100% offline.

PIN="c9ba998895f7b553e3d4cff9811aa9d765e91160"
REPO="aquila-lab/wonder-icons"

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd -- "${SCRIPT_DIR}/../.." && pwd)"
OUT_DIR="${ROOT_DIR}/qml/icons/wonder/upstream"

GLYPHS=(
    sidebar
    sidebar-right
    chevron-left
    chevron-right
    chevron-down
    arrow-left
    arrow-right
    arrow-down
    refresh
    close
    minus
    plus
    settings
    download
    sun
    theme-dark
    theme-system
    play
    pause
    copy
    check
    folder
    search
    warning
    more
    external-link
    lightning-bolt
    archive
    globe
    collapsed-tabs
    app-window-play
    keyboard-shortcuts
)

SIZES=(16 20 24)

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

echo "Fetching ${REPO} @ ${PIN}..."
gh api "repos/${REPO}/tarball/${PIN}" > "${TMP_DIR}/wonder.tar.gz"
tar -xzf "${TMP_DIR}/wonder.tar.gz" -C "${TMP_DIR}"

SRC_ROOT="$(find "${TMP_DIR}" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
if [[ -z "${SRC_ROOT}" || ! -d "${SRC_ROOT}/icons" ]]; then
    echo "error: extracted tarball missing icons/ directory" >&2
    exit 1
fi

for size in "${SIZES[@]}"; do
    mkdir -p "${OUT_DIR}/${size}"
    for g in "${GLYPHS[@]}"; do
        src="${SRC_ROOT}/icons/${size}/${g}.svg"
        if [[ ! -f "${src}" ]]; then
            echo "error: missing upstream glyph ${size}/${g}.svg" >&2
            exit 1
        fi
        cp "${src}" "${OUT_DIR}/${size}/${g}.svg"
    done
done

echo "Vendored ${#GLYPHS[@]} glyphs x ${#SIZES[@]} sizes into ${OUT_DIR}"
