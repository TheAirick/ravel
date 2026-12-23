#!/usr/bin/env bash
# Build the Ravel Ladybird SDK overlay outside Nix (AUR, Flatpak, manual builds).
# Mirrors the `ladybirdSdk` derivation in flake.nix step for step; keep the two in sync
# (scripts/test_ladybird_sdk_scripts.py runs both and compares the results).
#
# Usage: make-ladybird-sdk.sh <engine-prefix> <engine-source> <out-dir>
#   engine-prefix  installed upstream Ladybird (has include/, lib/, libexec/)
#   engine-source  the matching upstream Ladybird source checkout (pins/ladybird.json rev)
#   out-dir        new, empty directory for the SDK overlay
set -euo pipefail

if [ "$#" -ne 3 ]; then
  echo "usage: $0 <engine-prefix> <engine-source> <out-dir>" >&2
  exit 2
fi

engine="$(cd "$1" && pwd)"
src="$(cd "$2" && pwd)"
out="$3"

if [ ! -f "$engine/include/LibWebView/ViewImplementation.h" ]; then
  echo "error: $engine is not an installed Ladybird prefix" >&2
  exit 1
fi
if [ -e "$out" ] && [ -n "$(ls -A "$out" 2>/dev/null)" ]; then
  echo "error: $out exists and is not empty" >&2
  exit 1
fi
mkdir -p "$out/include"
out="$(cd "$out" && pwd)"

for dir in bin lib libexec share; do
  if [ -e "$engine/$dir" ]; then
    ln -s "$engine/$dir" "$out/$dir"
  fi
done

for entry in "$engine/include/"*; do
  ln -s "$entry" "$out/include/$(basename "$entry")"
done

materialize_include_dir() {
  local rel="$1"
  local target="$out/include/$rel"
  if [ -L "$target" ]; then
    local orig
    orig="$(readlink "$target")"
    rm "$target"
    mkdir -p "$target"
    for item in "$orig/"*; do
      [ -e "$item" ] || continue
      ln -s "$item" "$target/$(basename "$item")"
    done
  else
    mkdir -p "$target"
  fi
}

write_export_header() {
  local lib="$1"
  local macro="$2"
  local upper
  upper="$(printf '%s' "$lib" | tr '[:lower:]' '[:upper:]')"
  materialize_include_dir "$lib"
  if [ -e "$out/include/$lib/Export.h" ]; then
    return 0
  fi
  cat > "$out/include/$lib/Export.h" <<EOF
#ifndef ${macro}_H
#define ${macro}_H

#ifdef ${upper}_STATIC_DEFINE
#  define ${macro}
#  define ${upper}_NO_EXPORT
#else
#  ifndef ${macro}
#    define ${macro} __attribute__((visibility("default")))
#  endif
#  ifndef ${upper}_NO_EXPORT
#    define ${upper}_NO_EXPORT __attribute__((visibility("hidden")))
#  endif
#endif

#ifndef ${upper}_DEPRECATED
#  define ${upper}_DEPRECATED __attribute__((__deprecated__))
#endif

#ifndef ${upper}_DEPRECATED_EXPORT
#  define ${upper}_DEPRECATED_EXPORT ${macro} ${upper}_DEPRECATED
#endif

#ifndef ${upper}_DEPRECATED_NO_EXPORT
#  define ${upper}_DEPRECATED_NO_EXPORT ${upper}_NO_EXPORT ${upper}_DEPRECATED
#endif

#endif /* ${macro}_H */
EOF
}

write_export_header LibCamera CAMERA_API
write_export_header LibCore CORE_API
write_export_header LibDatabase DATABASE_API
write_export_header LibDevTools DEVTOOLS_API
write_export_header LibGC GC_API
write_export_header LibImageDecoderClient IMAGEDECODERCLIENT_API
write_export_header LibMediaClient MEDIACLIENT_API
write_export_header LibRequests REQUESTS_API
write_export_header LibWeb WEB_API

link_service_header() {
  local service="$1"
  local src_rel="$2"
  if [ ! -e "$engine/include/$src_rel" ]; then
    return 0
  fi
  materialize_include_dir "$service"
  ln -sf "$engine/include/$src_rel" "$out/include/$service/$(basename "$src_rel")"
}

for h in ControlClient ControlServer PresentationClient PresentationServer WebContentClient WebContentServer; do
  link_service_header Compositor "Libraries/LibCompositing/Compositor${h}Endpoint.h"
done
for h in MediaClient MediaServer MediaServerControlClient MediaServerControl; do
  link_service_header MediaServer "Libraries/LibMediaClient/${h}Endpoint.h"
done
for h in RequestServerControlClient RequestServerControl RequestClient RequestServer; do
  link_service_header RequestServer "Libraries/LibRequests/${h}Endpoint.h"
done
for h in AudioClient AudioServer AudioServerControlClient AudioServerControl; do
  link_service_header AudioServer "Libraries/LibAudio/${h}Endpoint.h"
done
for h in CameraClient CameraServer CameraServerControlClient CameraServerControl; do
  link_service_header CameraServer "Libraries/LibCamera/${h}Endpoint.h"
done
for h in ImageDecoderClient ImageDecoderServer ImageDecoderControlClient ImageDecoderControl; do
  link_service_header ImageDecoder "Libraries/LibImageDecoderClient/${h}Endpoint.h"
done
for h in VideoDecoderClient VideoDecoderServer VideoDecoderServerControlClient VideoDecoderServerControl; do
  link_service_header VideoDecoderServer "Libraries/LibMediaCodecs/${h}Endpoint.h"
done
# From Ladybird 2026-12-16 the VideoDecoderServer control endpoints are generated in LibWebView.
for h in VideoDecoderServerControlClient VideoDecoderServerControl; do
  link_service_header VideoDecoderServer "Libraries/LibWebView/${h}Endpoint.h"
done
for h in WebContentClient WebContentServer WebContentTestClient WebContentTestServer WebUIClient WebUIServer; do
  link_service_header WebContent "Libraries/LibWebCommon/${h}Endpoint.h"
done
# Screen sharing (from Ladybird 2026-12-22): LibWebCommon generates these types.
for h in ScreenCaptureTypes DisplayCaptureRequest; do
  link_service_header LibScreenCapture "Libraries/LibWebCommon/${h}.h"
done
for h in ScreenCaptureServerControlClient ScreenCaptureServerControl; do
  link_service_header ScreenCaptureServer "Libraries/LibWebView/${h}Endpoint.h"
done

materialize_include_dir RequestServer
materialize_include_dir Services
materialize_include_dir Services/RequestServer
for hdr in CacheLevel.h IsPrivate.h SiteBinding.h; do
  if [ ! -e "$src/Services/RequestServer/$hdr" ]; then
    echo "error: this Ladybird has no Services/RequestServer/$hdr, which both SDK recipes copy: update this script and ladybirdSdkHeaders in flake.nix" >&2
    exit 1
  fi
  cp "$src/Services/RequestServer/$hdr" "$out/include/RequestServer/$hdr"
  ln -sf "$out/include/RequestServer/$hdr" "$out/include/Services/RequestServer/$hdr"
done

materialize_include_dir LibURL
if [ ! -e "$out/include/LibURL/RustFFI.h" ]; then
  cbindgen \
    --config "$src/Libraries/LibURL/Rust/cbindgen.toml" \
    --output "$out/include/LibURL/RustFFI.h" \
    "$src/Libraries/LibURL/Rust/src/lib.rs"
fi

if find "$out/include" -xtype l | grep -q .; then
  echo "error: broken symlinks found in ladybird-sdk:" >&2
  find "$out/include" -xtype l >&2
  exit 1
fi
echo "ladybird-sdk overlay ready at $out"
