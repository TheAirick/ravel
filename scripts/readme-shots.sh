#!/usr/bin/env bash
# RAV-139: README and GitHub images from the real browser, made the same way every release.
#
#   scripts/readme-shots.sh                       # capture + compose in a new private folder
#   scripts/readme-shots.sh --out DIR             # somewhere else
#   scripts/readme-shots.sh --only hero,palette   # just some shots (names: hero hero-alt palette
#                                                 #   settings reader organizer start split player mini)
#   scripts/readme-shots.sh --compose-only        # re-compose DIR/raw without capturing again
#   scripts/readme-shots.sh --offline             # styled local pages instead of live sites (pipeline check)
#   scripts/readme-shots.sh --publish             # also write the approved set to docs/screenshots
#   scripts/readme-shots.sh --shell PATH          # use this ravel-shell (default: build/shell, built if missing)
#
# 1. ravel-shell --readme-shots stages a demo profile (Spaces Personal, Work and Reading, Essentials,
#    Pinned tabs, a folder, Today tabs) inside its own throwaway sandbox, loads real public pages and
#    saves raw window grabs at 2x (QT_SCALE_FACTOR=2), offscreen. It runs with a throwaway HOME, XDG
#    dirs and runtime dir, no desktop session bus and no Wayland or X display, so it can't reach a
#    running Ravel, its config, or the desktop. Window buttons are hidden and Automation stays off.
# 2. scripts/readme-shots/compose.qml puts each grab on a wallpaper drawn from the brand palette,
#    with the wallpaper blurred behind the glass sidebar, rounded corners and a soft shadow, makes the
#    banner (also the GitHub social preview), and a contact sheet. It needs Qt Quick's GPU renderer
#    (offscreen OpenGL); without one it warns and the effects are missing.
# 3. contact-sheet.html lists every image with its size, for review.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

usage() {
    sed -n '2,22p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

main() {
    local out="" only="" offline=0 compose_only=0 publish=0 shell_bin=""
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --out) out="$2"; shift 2 ;;
            --only) only="$2"; shift 2 ;;
            --offline) offline=1; shift ;;
            --compose-only) compose_only=1; shift ;;
            --publish) publish=1; shift ;;
            --shell) shell_bin="$2"; shift 2 ;;
            -h|--help) usage; exit 0 ;;
            *) echo "readme-shots: unknown option $1" >&2; usage >&2; exit 2 ;;
        esac
    done
    [[ -n $out ]] || out=$(mktemp -d "${TMPDIR:-/tmp}/ravel-readme-shots.XXXXXX")
    [[ ! -L $out ]] || exit 2
    mkdir -p "$out"
    [[ -O $out && ! -L $out/raw && ! -L $out/composed ]] || exit 2
    out="$(cd "$out" && pwd)"

    # Everything below needs the dev shell (Qt, the Ladybird SDK, fonts).
    if [[ -z "${LADYBIRD_SDK_DIR:-}" ]]; then
        local args=(--out "$out")
        [[ -n "$only" ]] && args+=(--only "$only")
        [[ $offline -eq 1 ]] && args+=(--offline)
        [[ $compose_only -eq 1 ]] && args+=(--compose-only)
        [[ $publish -eq 1 ]] && args+=(--publish)
        [[ -n "$shell_bin" ]] && args+=(--shell "$shell_bin")
        exec nix develop "$ROOT_DIR" --command bash "$ROOT_DIR/scripts/readme-shots.sh" "${args[@]}"
    fi

    if [[ $compose_only -eq 0 ]]; then
        capture "$out" "$only" "$offline" "$shell_bin"
    fi
    compose "$out"
    contact_sheet "$out"
    if [[ $publish -eq 1 ]]; then
        publish_set "$out"
    fi
    echo "readme-shots: done. Review $out/contact-sheet.html (or contact-sheet.png)"
}

capture() {
    local out="$1" only="$2" offline="$3" shell_bin="$4"
    if [[ -z "$shell_bin" ]]; then
        shell_bin="$ROOT_DIR/build/shell/ravel-shell"
        if [[ ! -f "$ROOT_DIR/build/shell/build.ninja" ]]; then
            cmake -S "$ROOT_DIR/shell" -B "$ROOT_DIR/build/shell" -G Ninja >&2
        fi
        cmake --build "$ROOT_DIR/build/shell" --target ravel-shell >&2
    fi
    [[ -x "$shell_bin" ]] || { echo "readme-shots: no ravel-shell at $shell_bin" >&2; exit 1; }

    local sandbox
    sandbox="$(mktemp -d /tmp/ravel-readme-sandbox.XXXXXX)"
    # shellcheck disable=SC2064
    trap "rm -rf '$sandbox'" EXIT
    mkdir -p "$sandbox"/{home,config,data,state,cache,run}
    chmod 700 "$sandbox/run"
    rm -rf "$out/raw"
    mkdir -p "$out/raw"

    echo "readme-shots: capturing with $shell_bin (sandbox $sandbox)" >&2
    local rc=0
    env -u DBUS_SESSION_BUS_ADDRESS -u WAYLAND_DISPLAY -u DISPLAY -u WAYLAND_SOCKET \
        HOME="$sandbox/home" XDG_CONFIG_HOME="$sandbox/config" XDG_DATA_HOME="$sandbox/data" \
        XDG_STATE_HOME="$sandbox/state" XDG_CACHE_HOME="$sandbox/cache" XDG_RUNTIME_DIR="$sandbox/run" \
        DBUS_SESSION_BUS_ADDRESS="disabled:" RAVEL_NO_SESSION=1 \
        QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR=2 QT_FORCE_STDERR_LOGGING=1 \
        RAVEL_README_SHOTS_ONLY="$only" RAVEL_README_SHOTS_OFFLINE="$offline" ${RAVEL_README_SHOTS_GLASS:+RAVEL_README_SHOTS_GLASS="$RAVEL_README_SHOTS_GLASS"} \
        "$shell_bin" --readme-shots "$out/raw" || rc=$?
    if [[ $rc -ne 0 ]]; then
        echo "readme-shots: capture failed (exit $rc)" >&2
        exit "$rc"
    fi
}

compose() {
    local out="$1"
    [[ -f "$out/raw/manifest.json" ]] || { echo "readme-shots: no $out/raw/manifest.json; capture first" >&2; exit 1; }
    rm -rf "$out/composed"
    mkdir -p "$out/composed"
    # GPU renderer offscreen (the effects need it); Ravel's own capture above stays CPU-only.
    # The offscreen platform gets its OpenGL context through an X display, so give it a private,
    # invisible one (Xvfb): nothing ever reaches the desktop's own display.
    local xvfb
    xvfb="$(nix build --no-link --print-out-paths --inputs-from "$ROOT_DIR" nixpkgs#xvfb-run)"
    env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u XAUTHORITY \
        QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=rhi QSG_RHI_BACKEND=opengl QT_SCALE_FACTOR=1 \
        QT_FORCE_STDERR_LOGGING=1 QML_XHR_ALLOW_FILE_READ=1 \
        "$xvfb/bin/xvfb-run" -a -s "-screen 0 640x480x24 -nolisten tcp" \
        qml "$ROOT_DIR/scripts/readme-shots/compose.qml" -- "$out/raw" "$out/composed" "$ROOT_DIR"
}

contact_sheet() {
    local out="$1"
    python3 - "$out" <<'PY'
import html, json, os, struct, sys
out = sys.argv[1]
composed = os.path.join(out, "composed")

def png_size(path):
    with open(path, "rb") as f:
        head = f.read(24)
    return struct.unpack(">II", head[16:24])

notes = {
    "banner": "Header image for the top of the README and the GitHub social preview (2:1).",
    "banner-flat": "Header alternative: the window shown flat instead of angled.",
    "hero-dark": "The whole window on hyprland.org (the header uses this one).",
    "hero-alt-dark": "Main README shot: the whole window on ladybird.org, the engine Ravel runs on.",
    "start-dark": "Start page (new tab).",
    "palette-dark": "Command palette over the Hyprland page.",
    "split-dark": "Split View: Wikipedia beside Ravel's GitHub page.",
    "mini-dark": "Mini Ravel floating over the main window.",
    "player-dark": "Sidebar player card with the funnel to the Reading Space where the video plays.",
    "player-detail-dark": "Close-up of the player card and the Space dots.",
    "settings-dark": "Settings, Appearance page: theme, accent, app icons, glass.",
    "reader-dark": "Reader Mode on a Wikipedia article.",
    "organizer-dark": "Space organizer: two Spaces side by side (not in the README).",
    "hero-light": "Hero in the light theme.",
    "hero-alt-light": "Main shot in the light theme (collapsed under the dark one).",
    "palette-light": "Command palette in the light theme.",
    "settings-light": "Settings, Appearance page in the light theme.",
}
order = list(notes)
files = sorted((f for f in os.listdir(composed) if f.endswith(".png") and f != "contact-sheet.png"),
               key=lambda f: (order.index(f[:-4]) if f[:-4] in order else 99, f))
rows = []
for f in files:
    p = os.path.join(composed, f)
    w, h = png_size(p)
    kb = os.path.getsize(p) // 1024
    rows.append(f'<figure><a href="composed/{html.escape(f)}"><img src="composed/{html.escape(f)}" loading="lazy"></a>'
                f'<figcaption><b>{html.escape(f)}</b> · {w}×{h} · {kb} KB<br>{html.escape(notes.get(f[:-4], ""))}</figcaption></figure>')
manifest = json.load(open(os.path.join(out, "raw", "manifest.json")))
slow = [p for p in manifest.get("pages", []) if not p.get("title") or not p.get("favicon")]
warn = ""
if manifest.get("offline"):
    warn += "<p class=warn>Offline run: stand-in pages, not for publishing.</p>"
if slow:
    warn += "<p class=warn>Pages without a title or favicon: " + ", ".join(html.escape(p["key"]) for p in slow) + "</p>"
doc = f"""<!doctype html><meta charset=utf-8><title>Ravel README shots</title>
<style>
body{{margin:0;padding:40px;background:#060709;color:#E6E7E9;font:15px/1.5 Inter,system-ui,sans-serif}}
h1{{font-weight:650;letter-spacing:-.02em;margin:0 0 4px}} .sub{{color:#858A92;margin:0 0 28px}}
.grid{{display:grid;grid-template-columns:repeat(auto-fill,minmax(560px,1fr));gap:28px}}
figure{{margin:0;background:#171A21;border-radius:14px;overflow:hidden}} img{{width:100%;display:block}}
figcaption{{padding:12px 16px 16px;color:#B9BCC2}} b{{color:#E6E7E9}} .warn{{color:#E3A857}}
</style>
<h1>Ravel README shots</h1><p class=sub>{len(files)} images, generated by scripts/readme-shots.sh. Click one for full size.</p>
{warn}<div class=grid>{''.join(rows)}</div>"""
open(os.path.join(out, "contact-sheet.html"), "w").write(doc)
print(f"readme-shots: contact sheet with {len(files)} images")
PY
}

# The set Erik approved for the README (RAV-139). Each line: composed name, published name.
# WebP keeps them small; the PNG is GitHub's social preview.
PUBLISH_SET=(
    "banner.png banner.webp"
    "banner.png social-preview.png"
    "hero-alt-dark.png hero.webp"
    "hero-alt-light.png hero-light.webp"
    "palette-dark.png command-palette.webp"
    "palette-light.png command-palette-light.webp"
    "start-dark.png start-page.webp"
    "split-dark.png split-view.webp"
    "mini-dark.png mini-ravel.webp"
    "reader-dark.png reader-mode.webp"
    "player-dark.png sidebar-player.webp"
    "player-detail-dark.png sidebar-player-closeup.webp"
    "settings-dark.png settings-appearance.webp"
    "settings-light.png settings-appearance-light.webp"
)

publish_set() {
    # RAVEL_README_SHOTS_PUBLISH_DIR writes somewhere else (to check sizes before the set is approved).
    local out="$1" dest="${RAVEL_README_SHOTS_PUBLISH_DIR:-$ROOT_DIR/docs/screenshots}" line src name tools
    if grep -q '"offline": *true' "$out/raw/manifest.json" 2>/dev/null; then
        echo "readme-shots: $out was captured offline (stand-in pages); not publishing it" >&2
        exit 1
    fi
    tools="$(nix build --no-link --print-out-paths --inputs-from "$ROOT_DIR" nixpkgs#libwebp.bin nixpkgs#oxipng nixpkgs#pngquant 2>/dev/null)" \
        || tools="$(nix build --no-link --print-out-paths --inputs-from "$ROOT_DIR" nixpkgs#libwebp nixpkgs#oxipng nixpkgs#pngquant)"
    local p
    for p in $tools; do PATH="$p/bin:$PATH"; done
    mkdir -p "$dest"
    for line in "${PUBLISH_SET[@]}"; do
        read -r src name <<<"$line"
        [[ -f "$out/composed/$src" ]] || { echo "readme-shots: missing $src, not published" >&2; continue; }
        case "$name" in
            *.webp) cwebp -quiet -q 90 -m 6 -resize 2000 0 "$out/composed/$src" -o "$dest/$name" ;;
            *.png)
                # GitHub's social preview: 1280x640, PNG, well under its 1 MB limit.
                local tmp
                tmp="$(mktemp -d)"
                cwebp -quiet -lossless -resize 1280 640 "$out/composed/$src" -o "$tmp/s.webp"
                dwebp -quiet "$tmp/s.webp" -o "$tmp/s.png"
                pngquant --force --quality 80-95 --speed 1 --output "$dest/$name" "$tmp/s.png"
                oxipng -q -o 4 --strip safe "$dest/$name"
                rm -rf "$tmp" ;;
        esac
        echo "readme-shots: published $name ($(( $(stat -c %s "$dest/$name") / 1024 )) KB)"
    done
}

main "$@"
