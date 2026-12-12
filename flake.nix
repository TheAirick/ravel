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
              pkgs.ladybird
            else if ladybirdPin.strategy == "override" then
              pkgs.ladybird.overrideAttrs (prev: {
                version = ladybirdPin.version;
                src = pkgs.fetchFromGitHub {
                  owner = "LadybirdBrowser";
                  repo = "ladybird";
                  rev = ladybirdPin.rev;
                  hash = ladybirdPin.src_hash;
                };
                cargoDeps = pkgs.rustPlatform.fetchCargoVendor {
                  pname = prev.pname;
                  version = ladybirdPin.version;
                  src = pkgs.fetchFromGitHub {
                    owner = "LadybirdBrowser";
                    repo = "ladybird";
                    rev = ladybirdPin.rev;
                    hash = ladybirdPin.src_hash;
                  };
                  hash = ladybirdPin.cargo_deps_hash;
                };
              })
            else
              throw "Unsupported pins/ladybird.json strategy: ${ladybirdPin.strategy}";
        in
        {
          ladybird-engine = ladybirdEngine;
        }
      );

      devShells = forAllSystems (
        { system, pkgs }:
        let
          ladybirdEngine = self.packages.${system}.ladybird-engine;
          qtPackages = [
            pkgs.qt6.qtbase
            pkgs.qt6.qtdeclarative
            pkgs.qt6.qtwayland
            pkgs.qt6.qtsvg
          ];
          qtPluginPath = pkgs.lib.makeSearchPath pkgs.qt6.qtbase.qtPluginPrefix qtPackages;
          qtQmlPath = pkgs.lib.makeSearchPath pkgs.qt6.qtbase.qtQmlPrefix qtPackages;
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
            ];

            RUST_SRC_PATH = "${pkgs.rustPlatform.rustLibSrc}";
            LADYBIRD_PREFIX = "${ladybirdEngine}";
            LADYBIRD_INCLUDE_DIR = "${ladybirdEngine}/include";
            LADYBIRD_LIB_DIR = "${ladybirdEngine}/lib";
            LADYBIRD_LIBEXEC_DIR = "${ladybirdEngine}/libexec";
            LADYBIRD_PIN_REV = ladybirdPin.rev;
            LADYBIRD_PIN_VERSION = ladybirdPin.version;

            shellHook = ''
              export QT_PLUGIN_PATH="${qtPluginPath}''${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
              export QML2_IMPORT_PATH="${qtQmlPath}''${QML2_IMPORT_PATH:+:$QML2_IMPORT_PATH}"
              export QML_IMPORT_PATH="${qtQmlPath}''${QML_IMPORT_PATH:+:$QML_IMPORT_PATH}"
              export CMAKE_PREFIX_PATH="${ladybirdEngine}''${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
              export PKG_CONFIG_PATH="${pkgs.angle}/lib/pkgconfig''${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
            '';
          };
        }
      );

      checks = forAllSystems (
        { system, pkgs }:
        let
          ladybirdEngine = self.packages.${system}.ladybird-engine;
        in
        {
          ladybird-pin-check = pkgs.runCommand "ravel-ladybird-pin-check" { } ''
            test "${ladybirdEngine.src.rev}" = "${ladybirdPin.rev}"
            test -f "${ladybirdEngine}/lib/liblagom-webview.so"
            test -x "${ladybirdEngine}/libexec/WebContent"
            test -x "${ladybirdEngine}/libexec/RequestServer"
            test -x "${ladybirdEngine}/libexec/Compositor"
            test -f "${ladybirdEngine}/include/LibWebView/ViewImplementation.h"
            mkdir -p "$out"
            echo "${ladybirdPin.rev}" > "$out/rev"
          '';
        }
      );
    };
}
