{
  description = "Ravel — Composed for Linux (standalone Linux browser on pinned upstream Ladybird)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
  };

  outputs =
    { self, nixpkgs }:
    let
      supportedSystems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems =
        f:
        nixpkgs.lib.genAttrs supportedSystems (
          system:
          f {
            inherit system;
            pkgs = import nixpkgs { inherit system; };
          }
        );
      ladybirdPin = builtins.fromJSON (builtins.readFile ./pins/ladybird.json);
    in
    {
      packages = forAllSystems (
        { pkgs, ... }:
        let
          ladybirdEngine =
            if ladybirdPin.strategy == "nixpkgs-cached" then
              assert pkgs.lib.assertMsg (pkgs.ladybird.src.rev == ladybirdPin.rev)
                "pins/ladybird.json rev (${ladybirdPin.rev}) does not match nixpkgs pkgs.ladybird.src.rev (${pkgs.ladybird.src.rev}); update pins/ladybird.json or switch strategy to \"override\".";
              assert pkgs.lib.assertMsg (pkgs.ladybird.src.outputHash == ladybirdPin.src_hash)
                "pins/ladybird.json src_hash (${ladybirdPin.src_hash}) does not match nixpkgs pkgs.ladybird.src.outputHash (${pkgs.ladybird.src.outputHash}); update pins/ladybird.json.";
              assert pkgs.lib.assertMsg (
                pkgs.ladybird.cargoDeps.vendorStaging.outputHash == ladybirdPin.cargo_deps_hash
              )
                "pins/ladybird.json cargo_deps_hash (${ladybirdPin.cargo_deps_hash}) does not match nixpkgs pkgs.ladybird.cargoDeps.vendorStaging.outputHash (${pkgs.ladybird.cargoDeps.vendorStaging.outputHash}); update pins/ladybird.json.";
              pkgs.ladybird
            else if ladybirdPin.strategy == "override" then
              let
                overriddenSrc = pkgs.fetchFromGitHub {
                  owner = "LadybirdBrowser";
                  repo = "ladybird";
                  rev = ladybirdPin.rev;
                  hash = ladybirdPin.src_hash;
                };
              in
              pkgs.ladybird.overrideAttrs (prev: {
                version = ladybirdPin.version;
                src = overriddenSrc;
                cargoDeps = pkgs.rustPlatform.fetchCargoVendor {
                  pname = prev.pname;
                  version = ladybirdPin.version;
                  src = overriddenSrc;
                  hash = ladybirdPin.cargo_deps_hash;
                };
              })
            else
              throw "Unsupported pins/ladybird.json strategy: ${ladybirdPin.strategy}";

          ladybirdSdk =
            pkgs.runCommand "ravel-ladybird-sdk-${ladybirdPin.version}"
              {
                nativeBuildInputs = [ pkgs.rust-cbindgen ];
                passthru = {
                  engine = ladybirdEngine;
                  rev = ladybirdPin.rev;
                };
              }
              ''
                set -euo pipefail

                mkdir -p "$out/include"
                for dir in bin lib libexec share; do
                  if [ -e "${ladybirdEngine}/$dir" ]; then
                    ln -s "${ladybirdEngine}/$dir" "$out/$dir"
                  fi
                done

                # Symlink all top-level include entries from upstream Ladybird
                for entry in "${ladybirdEngine}/include/"*; do
                  name="$(basename "$entry")"
                  ln -s "$entry" "$out/include/$name"
                done

                # Helper to turn a symlinked include subdir into a writable dir of symlinks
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

                # Helper to emit a standard CMake GenerateExportHeader-compatible Export.h shim
                write_export_header() {
                  local lib="$1"
                  local macro="$2"
                  local upper
                  upper="$(printf '%s' "$lib" | tr '[:lower:]' '[:upper:]')"
                  materialize_include_dir "$lib"
                  cat > "$out/include/$lib/Export.h" <<EOF
#ifndef ''${macro}_H
#define ''${macro}_H

#ifdef ''${upper}_STATIC_DEFINE
#  define ''${macro}
#  define ''${upper}_NO_EXPORT
#else
#  ifndef ''${macro}
#    define ''${macro} __attribute__((visibility("default")))
#  endif
#  ifndef ''${upper}_NO_EXPORT
#    define ''${upper}_NO_EXPORT __attribute__((visibility("hidden")))
#  endif
#endif

#ifndef ''${upper}_DEPRECATED
#  define ''${upper}_DEPRECATED __attribute__((__deprecated__))
#endif

#ifndef ''${upper}_DEPRECATED_EXPORT
#  define ''${upper}_DEPRECATED_EXPORT ''${macro} ''${upper}_DEPRECATED
#endif

#ifndef ''${upper}_DEPRECATED_NO_EXPORT
#  define ''${upper}_DEPRECATED_NO_EXPORT ''${upper}_NO_EXPORT ''${upper}_DEPRECATED
#endif

#endif /* ''${macro}_H */
EOF
                }

                # 1. Six standard Export.h headers omitted from upstream install
                write_export_header LibCore CORE_API
                write_export_header LibDatabase DATABASE_API
                write_export_header LibDevTools DEVTOOLS_API
                write_export_header LibGC GC_API
                write_export_header LibRequests REQUESTS_API
                write_export_header LibWeb WEB_API

                # 2. IPC endpoint headers installed under include/Libraries/<Lib>/ instead of service subdirs
                link_service_header() {
                  local service="$1"
                  local src_rel="$2"
                  local fname
                  fname="$(basename "$src_rel")"
                  materialize_include_dir "$service"
                  ln -sf "${ladybirdEngine}/include/$src_rel" "$out/include/$service/$fname"
                }

                # Core 8 documented in docs/LADYBIRD_PIN.md + remaining service IPC endpoints
                link_service_header Compositor Libraries/LibCompositing/CompositorControlClientEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorControlServerEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorPresentationClientEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorPresentationServerEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorWebContentClientEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorWebContentServerEndpoint.h

                link_service_header MediaServer Libraries/LibMediaClient/MediaClientEndpoint.h
                link_service_header MediaServer Libraries/LibMediaClient/MediaServerEndpoint.h

                link_service_header RequestServer Libraries/LibRequests/RequestServerControlClientEndpoint.h
                link_service_header RequestServer Libraries/LibRequests/RequestServerControlEndpoint.h
                link_service_header RequestServer Libraries/LibRequests/RequestClientEndpoint.h
                link_service_header RequestServer Libraries/LibRequests/RequestServerEndpoint.h

                link_service_header AudioServer Libraries/LibAudio/AudioClientEndpoint.h
                link_service_header AudioServer Libraries/LibAudio/AudioServerEndpoint.h
                link_service_header AudioServer Libraries/LibAudio/AudioServerControlClientEndpoint.h
                link_service_header AudioServer Libraries/LibAudio/AudioServerControlEndpoint.h

                link_service_header ImageDecoder Libraries/LibImageDecoderClient/ImageDecoderClientEndpoint.h
                link_service_header ImageDecoder Libraries/LibImageDecoderClient/ImageDecoderServerEndpoint.h

                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderClientEndpoint.h
                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderServerEndpoint.h
                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderServerControlClientEndpoint.h
                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderServerControlEndpoint.h

                link_service_header WebContent Libraries/LibWebCommon/WebContentClientEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebContentServerEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebContentTestClientEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebContentTestServerEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebUIClientEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebUIServerEndpoint.h

                # 3. Four Services/RequestServer headers from upstream source
                materialize_include_dir RequestServer
                materialize_include_dir Services
                materialize_include_dir Services/RequestServer
                for hdr in CacheLevel.h IsPrivate.h RequestType.h SiteBinding.h; do
                  cp "${ladybirdEngine.src}/Services/RequestServer/$hdr" "$out/include/RequestServer/$hdr"
                  ln -sf "$out/include/RequestServer/$hdr" "$out/include/Services/RequestServer/$hdr"
                done

                # 4. Generate LibURL/RustFFI.h hermetically from upstream LibURL/Rust sources
                materialize_include_dir LibURL
                cbindgen \
                  --config "${ladybirdEngine.src}/Libraries/LibURL/Rust/cbindgen.toml" \
                  --output "$out/include/LibURL/RustFFI.h" \
                  "${ladybirdEngine.src}/Libraries/LibURL/Rust/src/lib.rs"
              '';
        in
        {
          ladybird-engine = ladybirdEngine;
          ladybird-sdk = ladybirdSdk;
        }
      );

      devShells = forAllSystems (
        { system, pkgs }:
        let
          ladybirdEngine = self.packages.${system}.ladybird-engine;
          ladybirdSdk = self.packages.${system}.ladybird-sdk;
          qtPackages = [
            pkgs.qt6.qtbase
            pkgs.qt6.qtdeclarative
            pkgs.qt6.qtwayland
            pkgs.qt6.qtsvg
          ];
          qtPluginPath = pkgs.lib.makeSearchPath pkgs.qt6.qtbase.qtPluginPrefix qtPackages;
          qtQmlPath = pkgs.lib.makeSearchPath pkgs.qt6.qtbase.qtQmlPrefix qtPackages;
          fontsConf = pkgs.makeFontsConf {
            fontDirectories = [ pkgs.dejavu_fonts ];
          };
        in
        {
          default = pkgs.mkShell {
            name = "ravel-dev";

            nativeBuildInputs = [
              # Rust toolchain
              pkgs.rustc
              pkgs.cargo
              pkgs.clippy
              pkgs.rustfmt

              # C++ / Qt 6 build tooling
              pkgs.cmake
              pkgs.ninja
              pkgs.pkg-config

              # Verification utilities
              pkgs.jq
            ];

            buildInputs = qtPackages ++ [
              pkgs.wayland
              pkgs.wayland-protocols
              pkgs.libxkbcommon
              pkgs.angle
              ladybirdEngine
              ladybirdSdk
            ];

            RUST_SRC_PATH = "${pkgs.rustPlatform.rustLibSrc}";
            LADYBIRD_PREFIX = "${ladybirdEngine}";
            LADYBIRD_SDK_DIR = "${ladybirdSdk}";
            LADYBIRD_INCLUDE_DIR = "${ladybirdSdk}/include";
            LADYBIRD_LIB_DIR = "${ladybirdSdk}/lib";
            LADYBIRD_LIBEXEC_DIR = "${ladybirdSdk}/libexec";
            LADYBIRD_PIN_REV = ladybirdPin.rev;
            LADYBIRD_PIN_VERSION = ladybirdPin.version;
            FONTCONFIG_FILE = "${fontsConf}";

            shellHook = ''
              export QT_PLUGIN_PATH="${qtPluginPath}''${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
              export QML2_IMPORT_PATH="${qtQmlPath}''${QML2_IMPORT_PATH:+:$QML2_IMPORT_PATH}"
              export QML_IMPORT_PATH="${qtQmlPath}''${QML_IMPORT_PATH:+:$QML_IMPORT_PATH}"
              export CMAKE_PREFIX_PATH="${ladybirdSdk}''${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
              export PKG_CONFIG_PATH="${pkgs.angle}/lib/pkgconfig''${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
            '';
          };
        }
      );

      checks = forAllSystems (
        { system, pkgs }:
        let
          ladybirdEngine = self.packages.${system}.ladybird-engine;
          ladybirdSdk = self.packages.${system}.ladybird-sdk;
        in
        {
          ladybird-pin-check = pkgs.runCommand "ravel-ladybird-pin-check" { } ''
            test "${ladybirdEngine.src.rev}" = "${ladybirdPin.rev}"
            test -f "${ladybirdEngine}/lib/liblagom-webview.so"
            test -x "${ladybirdEngine}/libexec/WebContent"
            test -x "${ladybirdEngine}/libexec/RequestServer"
            test -x "${ladybirdEngine}/libexec/Compositor"
            test -f "${ladybirdEngine}/include/LibWebView/ViewImplementation.h"
            test -f "${ladybirdSdk}/include/LibCore/Export.h"
            test -f "${ladybirdSdk}/include/LibURL/RustFFI.h"
            test -f "${ladybirdSdk}/include/RequestServer/SiteBinding.h"
            test -f "${ladybirdSdk}/include/Compositor/CompositorPresentationClientEndpoint.h"
            mkdir -p "$out"
            echo "${ladybirdPin.rev}" > "$out/rev"
          '';
        }
      );
    };
}
