{
  description = "A web browser composed for Linux, built on the independent Ladybird engine";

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
      shellInputs =
        { pkgs, ladybirdEngine, ladybirdSdk, devShell ? false }:
        let
          qtPackages = [
            pkgs.qt6.qtbase
            pkgs.qt6.qtdeclarative
            pkgs.qt6.qtwayland
            pkgs.qt6.qtsvg
          ];
          qtQmlPath = pkgs.lib.makeSearchPath pkgs.qt6.qtbase.qtQmlPrefix qtPackages;
          fontsConf = pkgs.makeFontsConf {
            fontDirectories = [
              pkgs.inter
              pkgs.dejavu_fonts
            ];
          };
        in
        {
          inherit qtPackages qtQmlPath fontsConf;
          buildTools = [
            pkgs.cmake
            pkgs.ninja
            pkgs.pkg-config
            pkgs.wayland-scanner
            pkgs.qt6.qtshadertools
          ];
          buildInputs =
            qtPackages
            ++ [
              pkgs.sqlite
              pkgs.wayland
              pkgs.wayland-protocols
              pkgs.libdrm
            ]
            # Only the packaged shell lists libglvnd explicitly.
            ++ pkgs.lib.optional (!devShell) pkgs.libglvnd
            ++ [
              pkgs.vulkan-headers
              pkgs.vulkan-loader
              pkgs.libxkbcommon
              pkgs.angle
              # RAV-57: config.toml parser (header-only, see shell/CMakeLists.txt).
              pkgs.tomlplusplus
              # RAV-130: encrypts the agents' saved logins (the engine links the same library).
              pkgs.openssl
              ladybirdEngine
              ladybirdSdk
            ];
        };

      ladybirdPin = builtins.fromJSON (builtins.readFile ./pins/ladybird.json);
      blockListsPin = builtins.fromJSON (builtins.readFile ./pins/content-blocker-lists.json);
      ravelVersion = "0.1.0";
      # RAV-82: sequential Ardia-style nightly number from changes/nightly.json.
      # Evaluated only for the final `ravel` symlinkJoin wrapper so bumping N never
      # rebuilds ladybirdEngine, ladybirdSdk, ravelShell, ravelRust, or ravelTests.
      nightlyMeta = builtins.fromJSON (builtins.readFile ./changes/nightly.json);
      nightlyNumber =
        assert nixpkgs.lib.assertMsg (
          builtins.isInt nightlyMeta.number && nightlyMeta.number >= 0
        ) "changes/nightly.json number must be a non-negative integer";
        nightlyMeta.number;
      nightlyBaseVersion = "${ravelVersion}-nightly.${toString nightlyNumber}";
      hasUnreleasedFragments =
        let
          dir = ./changes/unreleased;
          entries = if builtins.pathExists dir then builtins.readDir dir else { };
        in
        builtins.any (
          n:
          entries.${n} == "regular"
          && n != "README.md"
          && !(nixpkgs.lib.hasPrefix "." n)
          && nixpkgs.lib.hasSuffix ".md" n
        ) (builtins.attrNames entries);
      changelogFirstHeader =
        let
          lines = nixpkgs.lib.splitString "\n" (builtins.readFile ./CHANGELOG.md);
          headers = builtins.filter (l: nixpkgs.lib.hasPrefix "## " l) lines;
        in
        if headers == [ ] then "" else builtins.head headers;
      changelogHasNightly =
        nightlyNumber > 0
        && nixpkgs.lib.hasPrefix "## ${nightlyBaseVersion} · " changelogFirstHeader;
      isCleanNightlyRelease =
        (self ? rev)
        && (nightlyNumber > 0)
        && (!hasUnreleasedFragments)
        && changelogHasNightly;
      ravelBuildVersion =
        if nightlyNumber > 0 then
          (if isCleanNightlyRelease then nightlyBaseVersion else "${nightlyBaseVersion}+dev")
        else
          "${ravelVersion}+dev";
      # RAV-72: source commit date & short hash for Settings > About and CLI version output.
      # Only trust lastModified when Nix came from git (not path: file mtimes), and reject
      # Nix's synthetic 1970/1980 epochs (<= 1980-01-02T00:00:00Z = 315619200).
      ravelBuildEpoch =
        if
          (self ? rev || self ? dirtyRev)
          && self ? lastModified
          && builtins.isInt self.lastModified
          && self.lastModified > 315619200
        then
          toString self.lastModified
        else
          "";
      ravelBuildRev =
        if self ? shortRev then
          self.shortRev
        else if self ? dirtyShortRev then
          self.dirtyShortRev
        else
          "";
      # Headers the Ladybird SDK copies from Services/RequestServer in the engine's source, because the
      # engine doesn't install them. packaging/scripts/make-ladybird-sdk.sh copies the same ones.
      ladybirdSdkHeaders = "CacheLevel.h IsPrivate.h SiteBinding.h";

      # RAV-59 patch queue: pins/ladybird-patches/NNNN-short-name.patch, in name order.
      # The ordered queue also includes 0004 (request veto) and 0005 (email confirmation).
      # Includes 0003-webview-isolated-world-eval.patch for browser-owned scripts.
      ladybirdQueuePatches =
        let
          dir = ./pins/ladybird-patches;
          entries = if builtins.pathExists dir then builtins.readDir dir else { };
          names = builtins.sort builtins.lessThan (
            builtins.filter (
              n: entries.${n} == "regular" && builtins.match "[0-9][0-9][0-9][0-9]-.*\\.patch" n != null
            ) (builtins.attrNames entries)
          );
        in
        map (n: dir + "/${n}") names;
    in
    {
      packages = forAllSystems (
        { pkgs, ... }:
        let
          # makeBinaryWrapper clears the unqualified NIX_CFLAGS_COMPILE.
          # Use the compiler wrapper's target-specific flags, including canaries
          # for the tiny putenv/execv wrappers without local arrays.
          wrapperHardening = ''
            export NIX_CFLAGS_COMPILE_${builtins.replaceStrings [ "-" ] [ "_" ] pkgs.stdenv.hostPlatform.config}="''${NIX_CFLAGS_COMPILE:-} -fstack-protector-all -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fPIE -pie -Wl,-z,relro,-z,now,-z,noexecstack"
            export NIX_LDFLAGS="''${NIX_LDFLAGS:-} -z relro -z now -z noexecstack"
          '';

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
                # Header-only LLVM libc math headers required by upstream Ladybird AK
                # (matches Meta/CMake/vcpkg/overlay-ports/llvm-libc/portfile.cmake).
                llvmLibcSrc = pkgs.fetchFromGitHub {
                  owner = "llvm";
                  repo = "llvm-project";
                  rev = "e54169423e7ee5d8b41c2f1b6f7a59000c901ee0";
                  sparseCheckout = [ "libc" ];
                  hash = "sha256-rYvY2rTNwA3Ovy3y/hI3nTp9v8kJbhxB2gseLcZ5vWA=";
                };
                llvmLibcHeaders = pkgs.runCommand "llvm-libc-headers-e5416942" { } ''
                  set -euo pipefail
                  for dir in hdr include shared src/__support src/string/memory_utils; do
                    mkdir -p "$out/include/llvm-libc/$dir"
                    (cd "${llvmLibcSrc}/libc/$dir" && find . -name '*.h' -print0 | while IFS= read -r -d "" f; do
                      install -Dm644 "$f" "$out/include/llvm-libc/$dir/$f"
                    done)
                  done
                '';
                # RAV-165: Apply Ladybird's nghttp2 overlay patch straight from the pinned
                # source tree when present (ignore disallowed connection-specific HTTP/2
                # response headers instead of aborting the stream). Scoped only to the
                # engine's curl.
                ladybirdNghttp2 = pkgs.nghttp2.overrideAttrs (prev: {
                  # ignore-connection-specific-response-fields.patch intentionally relaxes
                  # RFC 9113 header rejection tested by test_nghttp2_http_mandatory_headers.
                  doCheck = false;
                  postPatch =
                    (prev.postPatch or "")
                    + ''
                      overlay_dir="${overriddenSrc}/Meta/CMake/vcpkg/overlay-ports/nghttp2"
                      if [ -d "$overlay_dir" ]; then
                        for p in "$overlay_dir"/*.patch; do
                          [ -f "$p" ] || continue
                          echo "Applying Ladybird nghttp2 overlay patch: $(basename "$p")"
                          patch -p1 < "$p"
                        done
                      fi
                    '';
                });
                # RAV-165: Official Ladybird builds patch curl from its vcpkg overlay port:
                #   - wake-all-pending-transfers.patch: defines LIBCURL_WAKES_ALL_PENDING_TRANSFERS
                #     so RequestServer enables CURLOPT_PIPEWAIT (HTTP/2 connection sharing instead
                #     of opening 6 connections per host on bursts);
                #   - wait-for-http2-stream-limit.patch: caps initial HTTP/2 streams to 10 before
                #     server SETTINGS arrive;
                #   - pass-through-unknown-content-codings.patch: Fetch-spec fallback for unknown
                #     Content-Encoding headers.
                # Match the overlay port's curl version via pins/ladybird.json (updated
                # automatically by scripts/update-ladybird-pin.sh) and apply every overlay
                # patch directly from the pinned source tree. Scoped only to .#ladybird-engine.
                ladybirdCurl =
                  (pkgs.curlFull.override { nghttp2 = ladybirdNghttp2; }).overrideAttrs (
                    finalAttrs: prev:
                    (pkgs.lib.optionalAttrs ((ladybirdPin.curl or null) != null) {
                      version = ladybirdPin.curl.version;
                      src = pkgs.fetchurl {
                        urls = [
                          ladybirdPin.curl.url
                          "https://github.com/curl/curl/releases/download/curl-${
                            builtins.replaceStrings [ "." ] [ "_" ] ladybirdPin.curl.version
                          }/curl-${ladybirdPin.curl.version}.tar.xz"
                        ];
                        sha256 = ladybirdPin.curl.sha256;
                      };
                    })
                    // {
                      postPatch =
                        (prev.postPatch or "")
                        + ''
                          overlay_dir="${overriddenSrc}/Meta/CMake/vcpkg/overlay-ports/curl"
                          if [ -d "$overlay_dir" ]; then
                            if [ -f "$overlay_dir/vcpkg.json" ]; then
                              expected_ver="$(sed -n -E 's/^[[:space:]]*"version"[[:space:]]*:[[:space:]]*"([^"]+)".*/\1/p' "$overlay_dir/vcpkg.json" | head -n1)"
                              if [ -n "$expected_ver" ] && [ "$expected_ver" != "${finalAttrs.version}" ]; then
                                echo "error: Ladybird curl overlay expects version $expected_ver, but building ${finalAttrs.version}; update pins/ladybird.json" >&2
                                exit 1
                              fi
                            fi
                            for p in "$overlay_dir"/*.patch; do
                              [ -f "$p" ] || continue
                              echo "Applying Ladybird curl overlay patch: $(basename "$p")"
                              patch -p1 < "$p"
                            done
                            if [ -f "$overlay_dir/wake-all-pending-transfers.patch" ] && ! grep -q 'LIBCURL_WAKES_ALL_PENDING_TRANSFERS' include/curl/curlver.h; then
                              echo "error: LIBCURL_WAKES_ALL_PENDING_TRANSFERS missing from include/curl/curlver.h after patching" >&2
                              exit 1
                            fi
                          fi
                        '';
                    }
                  );
                # RAV-317: Ladybird also patches Skia in its vcpkg overlay port, and counts on it:
                # its compositor lets Skia merge render passes on Vulkan only because
                # dont-merge-dmsaa-and-texture-barrier-ops-tasks.patch refuses the one merge that
                # drops every draw of a surface. Without it, tiles of pages that use
                # mix-blend-mode came out blank. nixpkgs builds the same Skia commit without it.
                # The port's other patches only fit vcpkg's build or other platforms, so they are
                # listed by name: a patch in neither list, or one that went away, stops the build
                # until someone has decided which it is. Scoped only to .#ladybird-engine.
                ladybirdSkiaPatchesApplied = [
                  "dont-merge-dmsaa-and-texture-barrier-ops-tasks"
                ];
                ladybirdSkiaPatchesNotNeeded = [
                  "bentleyottmann-build"
                  "graphite"
                  "vulkan-headers"
                  "pdfsubsetfont-uwp"
                  "skparagraph-dllexport"
                  "use-pkgconfig-to-find-gl"
                  "dont-use-response-file"
                  "fix-bsd"
                  "allow-disabling-lib-dl"
                  "always-build-pathops"
                  "skstrendswith-dllexport"
                  "dawn"
                  "skcms-dllexport"
                  "fix-direct3d"
                  "direct3d-plane-slice"
                  "metal-draw-uploads"
                  "direct3d-heap-size"
                ];
                ladybirdSkia = pkgs.skia.overrideAttrs (prev: {
                  postPatch =
                    (prev.postPatch or "")
                    + ''
                      overlay_dir="${overriddenSrc}/Meta/CMake/vcpkg/overlay-ports/skia"
                      applied=" "
                      for p in "$overlay_dir"/*.patch; do
                        name="$(basename "$p" .patch | sed -E 's/^[0-9]+-//')"
                        case " ${toString ladybirdSkiaPatchesApplied} " in
                          *" $name "*)
                            echo "Applying Ladybird Skia overlay patch: $(basename "$p")"
                            patch -p1 < "$p"
                            applied="$applied$name "
                            continue
                            ;;
                        esac
                        case " ${toString ladybirdSkiaPatchesNotNeeded} " in
                          *" $name "*) ;;
                          *)
                            echo "error: Ladybird has a Skia patch flake.nix doesn't know: $(basename "$p"); add it to ladybirdSkiaPatchesApplied or ladybirdSkiaPatchesNotNeeded" >&2
                            exit 1
                            ;;
                        esac
                      done
                      for name in ${toString ladybirdSkiaPatchesApplied}; do
                        case "$applied" in
                          *" $name "*) ;;
                          *)
                            echo "error: Ladybird no longer has the Skia patch $name; if the Skia built here includes it, drop it from ladybirdSkiaPatchesApplied" >&2
                            exit 1
                            ;;
                        esac
                      done
                    '';
                });
                fullEngine =
                  (pkgs.ladybird.override {
                    curlFull = ladybirdCurl;
                    skia = ladybirdSkia;
                  }).overrideAttrs (prev: {
                  version = ladybirdPin.version;
                  src = overriddenSrc;
                  cargoDeps = pkgs.rustPlatform.fetchCargoVendor {
                    pname = prev.pname;
                    version = ladybirdPin.version;
                    src = overriddenSrc;
                    hash = ladybirdPin.cargo_deps_hash;
                  };

                  patches =
                    (prev.patches or [ ])
                    ++ pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux [
                      # NixOS non-FHS distro packaging patch: allow read-only /nix/store and
                      # /run/opengl-driver in LibSandbox::add_gpu_driver_paths so ladybird-gpu
                      # and ladybird-video can load Vulkan/NVIDIA/VA-API drivers under Landlock.
                      ./pins/patches/nixos-landlock-driver-paths.patch
                    ]
                    # RAV-59: temporary engine fixes, applied in name order (see
                    # pins/ladybird-patches/README.md). Each patch is its own store path, so the
                    # engine changes only when the set of patches or their contents change.
                    ++ ladybirdQueuePatches;

                  postPatch = ''
                    # RAV-55: the CPU-baseline and LTO flags below must name real options.
                    for opt in LADYBIRD_BASELINE_CPU_TARGET LADYBIRD_ENABLE_LTO; do
                      if ! grep -q "option($opt " Meta/CMake/cmake_options.cmake; then
                        echo "error: pinned Ladybird no longer declares $opt; update flake.nix" >&2
                        exit 1
                      fi
                    done

                    # The SDK needs these after the engine is built; say so now if one is gone.
                    for hdr in ${ladybirdSdkHeaders}; do
                      if [ ! -e "Services/RequestServer/$hdr" ]; then
                        echo "error: pinned Ladybird no longer has Services/RequestServer/$hdr, which both SDK recipes copy: update ladybirdSdkHeaders in flake.nix and packaging/scripts/make-ladybird-sdk.sh" >&2
                        exit 1
                      fi
                    done

                    sed -i '/iconutil/d' UI/CMakeLists.txt

                    # RAV-59: since Dec 25 2026 upstream builds its Rust crates from a recording of
                    # cargo (LADYBIRD_CARGO_REPLAY). While recording, cargo runs
                    # Meta/CargoReplay/recorder.py itself, and its "#!/usr/bin/env python3" names a
                    # program the Nix sandbox doesn't have. Point the scripts there at this build's
                    # python3. Sources from before that don't have the folder.
                    if [ -d Meta/CargoReplay ]; then
                      patchShebangs --build Meta/CargoReplay
                      if find Meta/CargoReplay -type f -perm -0100 -exec head -qn1 {} + | grep -F '/usr/bin/env'; then
                        echo "error: a script in Ladybird's Meta/CargoReplay still starts through /usr/bin/env, which the sandbox doesn't have; is its interpreter in nativeBuildInputs? (flake.nix)" >&2
                        exit 1
                      fi
                    fi

                    # New Rust releases can deprecate APIs used by upstream crates.
                    substituteInPlace Meta/CMake/rust_crate.cmake \
                      --replace-fail 'set(RUSTC_TARGET_FLAGS -Dwarnings ' 'set(RUSTC_TARGET_FLAGS '

                    # Upstream suffixes its reduced FFmpeg build to coexist with system FFmpeg.
                    # Use nixpkgs' FFmpeg, which already provides the additional decoders.
                    substituteInPlace Meta/CMake/check_for_dependencies.cmake \
                      --replace-fail libavcodec-ladybird libavcodec \
                      --replace-fail libavutil-ladybird libavutil \
                      --replace-fail libswresample-ladybird libswresample

                    perl -0pi -e \
                      's/find_package\(ICU 78\.[0-9]+ EXACT REQUIRED COMPONENTS data i18n uc\)/find_package(ICU ${pkgs.icu78.version} EXACT REQUIRED COMPONENTS data i18n uc)/ or die "ICU dependency not found\n"' \
                      Meta/CMake/check_for_dependencies.cmake

                    # Install the same PDF viewer assets and integration patch as the vcpkg build.
                    # Upstream now discovers PDF.js via FindPDFJS.cmake (-DPDFJS_DIR).
                    cp -r ${pkgs.pdfjs}/share/pdf.js pdfjs
                    chmod -R u+w pdfjs
                    patch -d pdfjs -p1 < Meta/CMake/vcpkg/overlay-ports/pdfjs/0001-ladybird-embed.patch

                    # Don't set absolute paths in RPATH
                    substituteInPlace Meta/CMake/lagom_install_options.cmake \
                      --replace-fail "\''${CMAKE_INSTALL_BINDIR}" "bin" \
                      --replace-fail "\''${CMAKE_INSTALL_LIBDIR}" "lib"
                  '';

                  # RAV-59: files upstream's CMake downloads at configure time (since Dec 2026 the
                  # Noto color emoji font) can't be fetched inside the sandbox. pins/ladybird.json
                  # lists them (scripts/update-ladybird-pin.sh reads Meta/CMake/*.cmake), and they
                  # go into the cache directory nixpkgs points LADYBIRD_CACHE_DIR at.
                  preConfigure =
                    (prev.preConfigure or "")
                    + ''
                      cmakeFlagsArray+=("-DPDFJS_DIR=$PWD/pdfjs")
                    ''
                    + pkgs.lib.concatMapStrings (
                      f:
                      let
                        file = pkgs.fetchurl {
                          inherit (f) url sha256;
                          name = builtins.baseNameOf f.path;
                        };
                      in
                      ''
                        mkdir -p "build/Caches/$(dirname ${pkgs.lib.escapeShellArg f.path})"
                        cp ${file} build/Caches/${pkgs.lib.escapeShellArg f.path}
                      ''
                    ) (ladybirdPin.cache_files or [ ]);

                  nativeBuildInputs =
                    (prev.nativeBuildInputs or [ ])
                    ++ [
                      pkgs.brotli
                    ]
                    ++ pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux [
                      pkgs.wayland-scanner
                    ];

                  buildInputs =
                    (prev.buildInputs or [ ])
                    ++ [
                      llvmLibcHeaders
                      pkgs.libyuv
                    ]
                    ++ pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux [
                      pkgs.dbus
                      pkgs.libva
                      pkgs.libxcb-wm
                      pkgs.pipewire
                      pkgs.wayland
                    ];

                  # RAV-55: nixpkgs still passes ENABLE_LTO_FOR_RELEASE and ENABLE_CI_BASELINE_CPU,
                  # which the pinned source no longer reads. With no baseline option set, upstream
                  # compiles with -march=native (Meta/CMake/compile_options.cmake), so the engine
                  # only ran on CPUs like the build machine's (AVX-512 on the PC, SIGILL elsewhere).
                  # Drop the stale names and pass the real ones. LTO stays off on purpose for now.
                  cmakeFlags =
                    (builtins.filter (
                      flag:
                      !(
                        pkgs.lib.hasPrefix "-DENABLE_LTO_FOR_RELEASE" flag
                        || pkgs.lib.hasPrefix "-DENABLE_CI_BASELINE_CPU" flag
                      )
                    ) (prev.cmakeFlags or [ ]))
                    ++ [
                      (pkgs.lib.cmakeFeature "LLVM_LIBC_INCLUDE_DIR" "${llvmLibcHeaders}/include")
                      (pkgs.lib.cmakeBool "LADYBIRD_BASELINE_CPU_TARGET" true)
                      (pkgs.lib.cmakeBool "LADYBIRD_ENABLE_LTO" false)
                    ];

                  # Fail the build if upstream renames the options again or anything still asks
                  # for the build machine's CPU, instead of silently shipping a non-portable engine.
                  postConfigure = (prev.postConfigure or "") + ''
                    # grep exits 0 when it finds something, 1 when it doesn't, and with more when it
                    # couldn't read everything. Only 1 lets the build go on. No pipe into another
                    # grep: stdenv sets pipefail, which made a match look like nothing found.
                    refuseNativeCpu() {
                      local files status=0
                      files=$(grep -rlE -e '-march=native|target-cpu=native' "$@") || status=$?
                      if [ -n "$files" ]; then
                        echo "error: Ladybird build still uses -march=native / target-cpu=native in:" >&2
                        echo "$files" >&2
                        exit 1
                      elif [ "$status" != 1 ]; then
                        echo "error: could not check Ladybird's build for native CPU flags (grep exit $status)" >&2
                        exit 1
                      fi
                    }
                    refuseNativeCpu --include='*.ninja' .
                    # The Rust commands of LADYBIRD_CARGO_REPLAY are in scripts of their own. Builds
                    # without it don't have cargo/replay; one that has it must have the commands.
                    if [ -e cargo/replay ]; then
                      refuseNativeCpu cargo/replay/commands
                    fi
                  '';
                });
                # Dropping just the wrappers still ships every tool through
                # lib/ and the helpers' RPATHs. Filter the cached engine, then
                # relocate self-references (including those in ELF strings)
                # with an equal-length store hash. Fail on any leftover edge.
                ladybirdEngineUnwrapped = pkgs.runCommand fullEngine.name {
                  disallowedReferences = [ fullEngine ];
                } ''
                  cp -a "${fullEngine}" "$out"
                  chmod -R u+w "$out"
                  for tool in js wasm ladybird ladybird-driver headless-browser test262-runner; do
                    rm -f "$out/bin/$tool" "$out/bin/.$tool-wrapped"
                  done
                  old=$(basename "${fullEngine}")
                  new=$(basename "$out")
                  export LC_ALL=C
                  grep -ralZF "''${old:0:32}" "$out" \
                    | xargs -0 -r sed -i "s/''${old:0:32}/''${new:0:32}/g"
                '';
                # Upstream Linux helpers dlopen() FFmpeg (libavcodec/libswresample) and libva at
                # runtime instead of linking DT_NEEDED, so Nix's patchelf --shrink-rpath strips
                # their store paths and Process::helper_process_environment() strips parent
                # LD_LIBRARY_PATH. Wrap bin/* and libexec/* with the exact runtime library path.
                runtimeDlopenLibPath = pkgs.lib.makeLibraryPath (
                  [ pkgs.ffmpeg.lib ]
                  ++ pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux [ pkgs.libva ]
                );
              in
              pkgs.runCommand "ladybird-wrapped-${ladybirdPin.version}"
                {
                  nativeBuildInputs = [ pkgs.makeBinaryWrapper ];
                  passthru = {
                    inherit (fullEngine)
                      pname
                      version
                      src
                      cargoDeps
                      ;
                    unwrapped = ladybirdEngineUnwrapped;
                    curl = ladybirdCurl;
                    nghttp2 = ladybirdNghttp2;
                    skia = ladybirdSkia;
                  };
                }
                ''
                  set -eo pipefail
                  ${wrapperHardening}
                  mkdir -p "$out/bin" "$out/libexec"
                  for dir in include lib share; do
                    if [ -e "${ladybirdEngineUnwrapped}/$dir" ]; then
                      ln -s "${ladybirdEngineUnwrapped}/$dir" "$out/$dir"
                    fi
                  done
                  for dir in bin libexec; do
                    for exe in "${ladybirdEngineUnwrapped}/$dir/"*; do
                      [ -e "$exe" ] || continue
                      name="$(basename "$exe")"
                      makeWrapper "$exe" "$out/$dir/$name" \
                        --set LD_LIBRARY_PATH "${runtimeDlopenLibPath}"
                    done
                  done
                ''
            else
              throw "Unsupported pins/ladybird.json strategy: ${ladybirdPin.strategy}";

          # packaging/scripts/make-ladybird-sdk.sh is the same recipe for builds without Nix (AUR,
          # Flatpak). Change both; scripts/test_ladybird_sdk_scripts.py compares what they make.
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
                # only when upstream did not install it.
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

                # 1. Export.h headers omitted from upstream install (skipped if upstream already ships them)
                write_export_header LibCamera CAMERA_API
                write_export_header LibCore CORE_API
                write_export_header LibDatabase DATABASE_API
                write_export_header LibDevTools DEVTOOLS_API
                write_export_header LibGC GC_API
                write_export_header LibImageDecoderClient IMAGEDECODERCLIENT_API
                write_export_header LibMediaClient MEDIACLIENT_API
                write_export_header LibRequests REQUESTS_API
                write_export_header LibWeb WEB_API

                # 2. IPC endpoint headers installed under include/Libraries/<Lib>/ instead of service subdirs
                link_service_header() {
                  local service="$1"
                  local src_rel="$2"
                  if [ ! -e "${ladybirdEngine}/include/$src_rel" ]; then
                    return 0
                  fi
                  local fname
                  fname="$(basename "$src_rel")"
                  materialize_include_dir "$service"
                  ln -sf "${ladybirdEngine}/include/$src_rel" "$out/include/$service/$fname"
                }

                # Service IPC endpoints (present across Nov 2026 & Dec 2026 upstream builds)
                link_service_header Compositor Libraries/LibCompositing/CompositorControlClientEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorControlServerEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorPresentationClientEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorPresentationServerEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorWebContentClientEndpoint.h
                link_service_header Compositor Libraries/LibCompositing/CompositorWebContentServerEndpoint.h

                link_service_header MediaServer Libraries/LibMediaClient/MediaClientEndpoint.h
                link_service_header MediaServer Libraries/LibMediaClient/MediaServerEndpoint.h
                link_service_header MediaServer Libraries/LibMediaClient/MediaServerControlClientEndpoint.h
                link_service_header MediaServer Libraries/LibMediaClient/MediaServerControlEndpoint.h

                link_service_header RequestServer Libraries/LibRequests/RequestServerControlClientEndpoint.h
                link_service_header RequestServer Libraries/LibRequests/RequestServerControlEndpoint.h
                link_service_header RequestServer Libraries/LibRequests/RequestClientEndpoint.h
                link_service_header RequestServer Libraries/LibRequests/RequestServerEndpoint.h

                link_service_header AudioServer Libraries/LibAudio/AudioClientEndpoint.h
                link_service_header AudioServer Libraries/LibAudio/AudioServerEndpoint.h
                link_service_header AudioServer Libraries/LibAudio/AudioServerControlClientEndpoint.h
                link_service_header AudioServer Libraries/LibAudio/AudioServerControlEndpoint.h

                link_service_header CameraServer Libraries/LibCamera/CameraClientEndpoint.h
                link_service_header CameraServer Libraries/LibCamera/CameraServerEndpoint.h
                link_service_header CameraServer Libraries/LibCamera/CameraServerControlClientEndpoint.h
                link_service_header CameraServer Libraries/LibCamera/CameraServerControlEndpoint.h

                link_service_header ImageDecoder Libraries/LibImageDecoderClient/ImageDecoderClientEndpoint.h
                link_service_header ImageDecoder Libraries/LibImageDecoderClient/ImageDecoderServerEndpoint.h
                link_service_header ImageDecoder Libraries/LibImageDecoderClient/ImageDecoderControlClientEndpoint.h
                link_service_header ImageDecoder Libraries/LibImageDecoderClient/ImageDecoderControlEndpoint.h

                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderClientEndpoint.h
                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderServerEndpoint.h
                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderServerControlClientEndpoint.h
                link_service_header VideoDecoderServer Libraries/LibMediaCodecs/VideoDecoderServerControlEndpoint.h
                # From Ladybird 2026-12-16 the VideoDecoderServer control endpoints are generated in LibWebView.
                link_service_header VideoDecoderServer Libraries/LibWebView/VideoDecoderServerControlClientEndpoint.h
                link_service_header VideoDecoderServer Libraries/LibWebView/VideoDecoderServerControlEndpoint.h

                link_service_header WebContent Libraries/LibWebCommon/WebContentClientEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebContentServerEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebContentTestClientEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebContentTestServerEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebUIClientEndpoint.h
                link_service_header WebContent Libraries/LibWebCommon/WebUIServerEndpoint.h

                # Screen sharing (from Ladybird 2026-12-22): LibWebCommon generates these types.
                link_service_header LibScreenCapture Libraries/LibWebCommon/ScreenCaptureTypes.h
                link_service_header LibScreenCapture Libraries/LibWebCommon/DisplayCaptureRequest.h
                link_service_header ScreenCaptureServer Libraries/LibWebView/ScreenCaptureServerControlClientEndpoint.h
                link_service_header ScreenCaptureServer Libraries/LibWebView/ScreenCaptureServerControlEndpoint.h

                # 3. Services/RequestServer headers from upstream source
                materialize_include_dir RequestServer
                materialize_include_dir Services
                materialize_include_dir Services/RequestServer
                for hdr in ${ladybirdSdkHeaders}; do
                  cp "${ladybirdEngine.src}/Services/RequestServer/$hdr" "$out/include/RequestServer/$hdr"
                  ln -sf "$out/include/RequestServer/$hdr" "$out/include/Services/RequestServer/$hdr"
                done

                # 4. Generate LibURL/RustFFI.h hermetically from upstream LibURL/Rust sources
                materialize_include_dir LibURL
                if [ ! -e "$out/include/LibURL/RustFFI.h" ]; then
                  cbindgen \
                    --config "${ladybirdEngine.src}/Libraries/LibURL/Rust/cbindgen.toml" \
                    --output "$out/include/LibURL/RustFFI.h" \
                    "${ladybirdEngine.src}/Libraries/LibURL/Rust/src/lib.rs"
                fi

                # 5. Guard against stale or broken symlinks in the SDK overlay
                if find "$out/include" -xtype l | grep -q .; then
                  echo "error: broken symlinks found in ladybird-sdk:" >&2
                  find "$out/include" -xtype l >&2
                  exit 1
                fi
              '';

          inherit (shellInputs { inherit pkgs ladybirdEngine ladybirdSdk; })
            qtQmlPath fontsConf buildTools buildInputs;

          # Check compile flags and the ELF before stripping and wrapping. The test package
          # is a positive control for every marker checked in the public build.
          checkShellIsolation = tests: ''
            ${pkgs.binutils}/bin/nm -C --defined-only ravel-shell > shell-symbols
            ${pkgs.binutils}/bin/strings ravel-shell > shell-strings
            # QCommandLineOption stores the option name without its leading
            # dashes. QStringLiteral uses UTF-16, which plain strings misses.
            ${pkgs.binutils}/bin/strings -el ravel-shell > shell-wide-strings
            test -s shell-wide-strings
            test -s compile_commands.json
            test -s shell-symbols
            test -s shell-strings
            for marker in -DRAVEL_TIMING_FAULT_INJECTION -DRAVEL_MEDIA_WAKE_TEST_HOOK \
                          qrc_ravel_verify_fixtures.cpp RAVEL_TEST_MOTION_WORK_MS RAVEL_TEST_MOTION_WORK_EVERY_N \
                          RAVEL_TEST_SPACE_SWITCH_WORK_MS RAVEL_TEST_PALETTE_DELAY_MS \
                          setExtraYouTubeHostForTesting qInitResources_ravel_verify_fixtures; do
              if grep -Fq -- "$marker" compile_commands.json shell-symbols shell-strings; then
                present=yes
              else
                test "$?" = 1
                present=no
              fi
              echo "shell isolation: $marker present=$present"
              test "$present" = ${if tests then "yes" else "no"}
            done
            isolationFailed=0
            # Only the standalone C++ tests can inject close and prompt callbacks.
            if grep -E 'CloseHooksForTesting|requestExternalAppConfirmationForTesting' shell-symbols; then
              isolationFailed=1
            fi
            for marker in --verify- --verify-agent-bridge --record-motion --readme-shots MotionHarness ForTesting; do
              needle="$marker"
              case "$marker" in
                --verify-) ;;
                --*) needle="''${marker#--}" ;;
              esac
              if grep -Fq -- "$needle" shell-symbols shell-strings shell-wide-strings; then
                present=yes
              else
                test "$?" = 1
                present=no
              fi
              echo "shell isolation: $marker present=$present"
              if [ "$present" != ${if tests then "yes" else "no"} ]; then
                grep -Fm 60 -- "$needle" shell-symbols shell-strings shell-wide-strings | cut -c1-180 >&2 || true
                isolationFailed=1
              fi
            done
            test "$isolationFailed" = 0
          '';

          ravelShell = pkgs.stdenv.mkDerivation {
            pname = "ravel-shell";
            version = ravelVersion;
            # Only the test derivation consumes the second output. The public
            # package and its wrapper retain just the installed shell.
            outputs = [
              "out"
              "objects"
            ];

            src = pkgs.lib.fileset.toSource {
              root = ./shell;
              # RAV-483: the shipped shell has tests off. Editing only a C++
              # test or its fixtures must not invalidate the release shell.
              fileset = pkgs.lib.fileset.difference ./shell ./shell/tests;
            };

            nativeBuildInputs = buildTools ++ [
              pkgs.qt6.wrapQtAppsHook
              pkgs.makeBinaryWrapper
            ];

            inherit buildInputs;

            cmakeFlags = [
              (pkgs.lib.cmakeBool "CMAKE_EXPORT_COMPILE_COMMANDS" true)
              (pkgs.lib.cmakeFeature "RAVEL_LADYBIRD_SDK_DIR" "${ladybirdSdk}")
              (pkgs.lib.cmakeBool "RAVEL_BUILD_TESTS" false)
              (pkgs.lib.cmakeBool "RAVEL_EXPORT_SHELL_OBJECTS" true)
              (pkgs.lib.cmakeBool "RAVEL_EMBED_DEV_QT_PATHS" false)
              # RAV-51 Settings > About: the package source is shell/ only, so pass the pin facts in.
              (pkgs.lib.cmakeFeature "RAVEL_CHANNEL" "Nightly")
              (pkgs.lib.cmakeFeature "RAVEL_BUILT_WITH" "Nix")
              (pkgs.lib.cmakeFeature "RAVEL_LADYBIRD_REV" ladybirdPin.rev)
              (pkgs.lib.cmakeFeature "RAVEL_LADYBIRD_DATE" ladybirdPin.commit_date)
            ];

            preConfigure = ''
              export PKG_CONFIG_PATH="${pkgs.angle}/lib/pkgconfig''${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
            '';

            postBuild = checkShellIsolation false + ''
              install -Dm644 libravel-shell-common.a "$objects/libravel-shell-common.a"
            '';

            # wrapQtAppsHook compiles a real ELF binary wrapper via makeBinaryWrapper
            # (root-owned 0555 in /nix/store) and never modifies user PATH so host
            # wrappers such as /run/wrappers/bin/op remain first in PATH.
            # Host /run/opengl-driver Vulkan/VA-API/EGL discovery is handled inside
            # shell/src/main.cpp with existence checks so unset XDG_DATA_DIRS keeps
            # its standard /usr/local/share:/usr/share fallback.
            NIX_CFLAGS_COMPILE = "-ffile-prefix-map=/build/source=. -fmacro-prefix-map=/build/source=.";
            preFixup = wrapperHardening;
            qtWrapperArgs = [
              "--set"
              "QT_ENABLE_REGEXP_JIT"
              "0"
              "--set"
              "QV4_FORCE_INTERPRETER"
              "1"
              "--unset"
              "QT_QPA_GENERIC_PLUGINS"
              "--set"
              "QML_IMPORT_PATH"
              "${qtQmlPath}"
              "--set"
              "QML2_IMPORT_PATH"
              "${qtQmlPath}"
              "--set-default"
              "FONTCONFIG_FILE"
              "${fontsConf}"
              "--set"
              "LADYBIRD_PREFIX"
              "${ladybirdEngine}"
              "--set"
              "LADYBIRD_LIBEXEC_DIR"
              "${ladybirdEngine}/libexec"
              "--set"
              "RAVEL_CONTENT_BLOCKER_LISTS_DIR"
              "${ravelBlockLists}/share/ravel/content-blocking"
              # RAV-103: qmlcachegen and libQt6Qml come from the same Nix closure, so precompiled
              # QML AOT units always match runtime types (saves ~80-100 ms of start-up UI CPU).
              # main.cpp consumes this hint and applies QV4_SKIP_AOT_VALIDATION=1 via
              # HostEnvironment::setForRavelOnly so host programs Ravel launches never inherit it.
              "--set-default"
              "RAVEL_QML_SKIP_AOT_VALIDATION"
              "1"
            ];

            meta = {
              description = "A web browser composed for Linux, built on the independent Ladybird engine (Qt Quick / QML Wayland shell)";
              homepage = "https://ravelbrowser.com";
              license = [
                pkgs.lib.licenses.bsd2
                pkgs.lib.licenses.ofl # the bundled Inter font
                pkgs.lib.licenses.isc
                pkgs.lib.licenses.mit
                pkgs.lib.licenses.gpl3Plus
                pkgs.lib.licenses.cc-by-sa-30
              ];
              platforms = supportedSystems;
              mainProgram = "ravel-shell";
            };
          };

          ravelRust = pkgs.rustPlatform.buildRustPackage {
            pname = "ravel-rust";
            version = ravelVersion;

            src = pkgs.lib.fileset.toSource {
              root = ./.;
              fileset = pkgs.lib.fileset.unions [
                ./Cargo.toml
                ./Cargo.lock
                ./crates
                ./tests
                # RAV-60: `ravel launchers connect` embeds the launcher recipes.
                ./integrations/launchers
                # RAV-71: config::tests::rav71_example_config_matches_defaults_strictly parses the example config.
                ./docs/config.example.toml
              ];
            };

            cargoLock.lockFile = ./Cargo.lock;
            RUSTFLAGS = "--remap-path-prefix=/build/source=. -C link-arg=-Wl,-z,relro,-z,now";

            meta = {
              description = "Ravel CLI and opt-in local automation daemon";
              homepage = "https://ravelbrowser.com";
              license = pkgs.lib.licenses.bsd2;
              platforms = supportedSystems;
              mainProgram = "ravel";
            };
          };

          easylistSrc = pkgs.fetchFromGitHub {
            owner = "easylist";
            repo = "easylist";
            rev = blockListsPin.rev;
            hash = blockListsPin.src_hash;
          };

          # RAV-71: Offline bundled EasyList, EasyPrivacy, and EasyList Cookie List.
          # Built from the pinned easylist/easylist checkout and shipped as separate
          # data files under their own GPL-3.0-or-later / CC-BY-SA-3.0 licenses.
          ravelBlockLists =
            pkgs.runCommand
              "ravel-content-blocker-lists-${builtins.substring 0 8 blockListsPin.rev}"
              {
                nativeBuildInputs = [ pkgs.python3 ];
                meta = {
                  description = "Bundled offline content-blocking filter lists (EasyList, EasyPrivacy, EasyList Cookie List)";
                  homepage = "https://easylist.to/";
                  license = [
                    pkgs.lib.licenses.gpl3Plus
                    pkgs.lib.licenses.cc-by-sa-30
                  ];
                  platforms = supportedSystems;
                };
              }
              ''
                python3 ${./scripts/build-block-lists.py} \
                  --src ${easylistSrc} \
                  --pin ${./pins/content-blocker-lists.json} \
                  --licenses ${./packaging/content-blocking} \
                  --out "$out/share/ravel/content-blocking"
              '';

          ravelAssets = pkgs.runCommand "ravel-desktop-assets-${ravelVersion}" { } ''
            dest="$out/share/licenses/ravel"
            install -Dm644 ${./LICENSE} "$dest/LICENSE"
            install -Dm644 ${./shell/fonts/Inter-LICENSE.txt} "$dest/Inter-LICENSE.txt"
            install -Dm644 ${./shell/qml/licenses/lucide.txt} "$dest/lucide.txt"
            install -m644 ${./packaging/content-blocking}/*.txt "$dest"
            ${pkgs.python3}/bin/python3 ${./packaging/scripts/crate-notice.py} ${./Cargo.lock} > "$dest/Rust-crates.txt"
            install -Dm644 ${./packaging/com.ravelbrowser.ravel.desktop} "$out/share/applications/com.ravelbrowser.ravel.desktop"
            install -Dm644 ${./packaging/ravel.svg} "$out/share/icons/hicolor/scalable/apps/ravel.svg"
            install -Dm644 ${./packaging/icons/hicolor/64x64/apps/ravel.png} "$out/share/icons/hicolor/64x64/apps/ravel.png"
            install -Dm644 ${./packaging/icons/hicolor/128x128/apps/ravel.png} "$out/share/icons/hicolor/128x128/apps/ravel.png"
            install -Dm644 ${./packaging/icons/hicolor/256x256/apps/ravel.png} "$out/share/icons/hicolor/256x256/apps/ravel.png"
            install -Dm644 ${./packaging/icons/hicolor/512x512/apps/ravel.png} "$out/share/icons/hicolor/512x512/apps/ravel.png"
            install -Dm644 ${./packaging/icons/variants/ravel-carbon.png} "$out/share/ravel/icons/ravel-carbon.png"
            install -Dm644 ${./packaging/icons/variants/ravel-vapor.png} "$out/share/ravel/icons/ravel-vapor.png"
            install -Dm644 ${./packaging/icons/variants/ravel-slate.png} "$out/share/ravel/icons/ravel-slate.png"
            install -Dm644 ${./packaging/icons/variants/ravel-indigo.png} "$out/share/ravel/icons/ravel-indigo.png"
            # RAV-60: the launcher recipes, to read or copy by hand (`ravel launchers connect` has
            # its own copy). Plain text, about 30 KB.
            mkdir -p "$out/share/ravel"
            cp -r ${./integrations/launchers} "$out/share/ravel/launchers"
          '';

          # The shell built with RAVEL_BUILD_TESTS=ON: the C++ test binaries in libexec/ravel-tests and
          # a ravel-shell that can run the test-only gates (e.g. --verify-resume's fixture video).
          # scripts/cloud-test.sh builds and runs it on another machine; it is not part of `ravel`.
          #
          # Some tests read QML sources and shared fixtures through compile-time paths
          # (RAVEL_SHELL_SOURCE_DIR, RAVEL_REPO_ROOT_DIR), which normally point into the build
          # sandbox. Here they point at a store copy of exactly those files, so the installed test
          # binaries also work on the machine that runs them.
          ravelTestSource = pkgs.lib.fileset.toSource {
            root = ./.;
            fileset = pkgs.lib.fileset.unions [
              ./shell
              ./tests/fixtures
              ./crates/ravel-ipc/tests/fixtures
            ];
          };

          ravelTests = ravelShell.overrideAttrs (prev: {
            pname = "ravel-tests";
            outputs = [ "out" ];
            postBuild = checkShellIsolation true;
            src = pkgs.lib.fileset.toSource {
              root = ./shell;
              fileset = ./shell;
            };
            # RAV-58: ravel-actions-tests runs a private dbus-daemon for its stub desktop portal.
            nativeBuildInputs = prev.nativeBuildInputs ++ [ pkgs.dbus ];
            postPatch = (prev.postPatch or "") + ''
              substituteInPlace CMakeLists.txt \
                --replace-fail 'RAVEL_SHELL_SOURCE_DIR=\"''${CMAKE_CURRENT_SOURCE_DIR}\"' \
                               'RAVEL_SHELL_SOURCE_DIR=\"${ravelTestSource}/shell\"' \
                --replace-fail 'RAVEL_REPO_ROOT_DIR=\"''${CMAKE_CURRENT_SOURCE_DIR}/..\"' \
                               'RAVEL_REPO_ROOT_DIR=\"${ravelTestSource}\"'
            '';
            cmakeFlags = map (
              flag:
              if flag == pkgs.lib.cmakeBool "RAVEL_BUILD_TESTS" false then
                pkgs.lib.cmakeBool "RAVEL_BUILD_TESTS" true
              else if flag == pkgs.lib.cmakeBool "RAVEL_EXPORT_SHELL_OBJECTS" true then
                pkgs.lib.cmakeFeature "RAVEL_SHELL_ARCHIVE" "${ravelShell.objects}/libravel-shell-common.a"
              else
                flag
            ) prev.cmakeFlags;
            postInstall = (prev.postInstall or "") + ''
              # RAV-58 bug 2: the tests name ravelTestSource only in UTF-16 strings (QStringLiteral),
              # which Nix's reference scanner can't see, so it was missing from the closure on any
              # machine that didn't build it. Name it in plain text too.
              mkdir -p "$out/share/ravel-tests"
              echo "${ravelTestSource}" > "$out/share/ravel-tests/test-data-path"
              mkdir -p "$out/libexec/ravel-tests"
              for test in ravel-*-tests; do
                if [ -x "$test" ]; then
                  install -m755 "$test" "$out/libexec/ravel-tests/$test"
                fi
              done
              if [ -z "$(ls -A "$out/libexec/ravel-tests")" ]; then
                echo "error: RAVEL_BUILD_TESTS=ON produced no test binaries" >&2
                exit 1
              fi
            '';
            meta = prev.meta // {
              description = "Ravel shell with its C++ test binaries (for scripts/cloud-test.sh)";
            };
          });

          buildInfoArgs =
            pkgs.lib.optionals (ravelBuildVersion != "") [
              "--set"
              "RAVEL_BUILD_VERSION"
              ravelBuildVersion
            ]
            ++ pkgs.lib.optionals (ravelBuildEpoch != "") [
              "--set"
              "RAVEL_BUILD_TIMESTAMP"
              ravelBuildEpoch
            ]
            ++ pkgs.lib.optionals (ravelBuildRev != "") [
              "--set"
              "RAVEL_BUILD_REV"
              ravelBuildRev
            ];
          buildInfoFlags = pkgs.lib.escapeShellArgs buildInfoArgs;

          ravel = pkgs.symlinkJoin {
            name = "ravel-${ravelVersion}";
            paths = [
              ravelShell
              ravelRust
              ravelAssets
              ravelBlockLists
            ];
            nativeBuildInputs = [ pkgs.makeBinaryWrapper ];
            postBuild =
              pkgs.lib.optionalString (buildInfoArgs != [ ]) ''
                ${wrapperHardening}
                rm "$out/bin/ravel-shell"
                # --inherit-argv0 + RAVEL_LAUNCH_WRAPPER: keep UpdateWatcher matching the profile
                # symlink to this package while reusing the cached ravelShell derivation across commits.
                # Note: every commit (including docs-only) produces a new wrapper store path so
                # UpdateWatcher offers a restart to pick up the updated About build version, date, and hash.
                makeWrapper "${ravelShell}/bin/ravel-shell" "$out/bin/ravel-shell" --inherit-argv0 \
                  --set RAVEL_LAUNCH_WRAPPER "$out/bin/ravel-shell" \
                  ${buildInfoFlags}
                if ! grep -qaF "RAVEL_LAUNCH_WRAPPER" "$out/bin/ravel-shell" || ! grep -qaF "$out/bin/ravel-shell" "$out/bin/ravel-shell"; then
                  echo "error: the ravel wrapper does not pass RAVEL_LAUNCH_WRAPPER=$out/bin/ravel-shell" >&2
                  exit 1
                fi
                if ! grep -qaF "RAVEL_BUILD_VERSION" "$out/bin/ravel-shell" || ! grep -qaF "${ravelBuildVersion}" "$out/bin/ravel-shell"; then
                  echo "error: the ravel-shell wrapper is missing RAVEL_BUILD_VERSION=${ravelBuildVersion}" >&2
                  exit 1
                fi
                for bin in ravel raveld; do
                  rm "$out/bin/$bin"
                  makeWrapper "${ravelRust}/bin/$bin" "$out/bin/$bin" --inherit-argv0 \
                    ${buildInfoFlags}
                done
                if ! grep -qaF "${ravelBuildVersion}" "$out/bin/ravel"; then
                  echo "error: the ravel wrapper is missing RAVEL_BUILD_VERSION=${ravelBuildVersion}" >&2
                  exit 1
                fi
              '';
            passthru = {
              buildVersion = ravelBuildVersion;
              shell = ravelShell;
              rust = ravelRust;
              assets = ravelAssets;
              blockLists = ravelBlockLists;
              engine = ladybirdEngine;
              sdk = ladybirdSdk;
            };
            meta = {
              description = "A web browser composed for Linux, built on the independent Ladybird engine";
              homepage = "https://ravelbrowser.com";
              license = [
                pkgs.lib.licenses.bsd2
                pkgs.lib.licenses.ofl # the bundled Inter font
                pkgs.lib.licenses.isc
                pkgs.lib.licenses.mit
                pkgs.lib.licenses.gpl3Plus
                pkgs.lib.licenses.cc-by-sa-30
              ];
              platforms = supportedSystems;
              mainProgram = "ravel-shell";
            };
          };

          # RAV-58 bug 1: Ravel for Ubuntu, Fedora, Arch and other distros that aren't NixOS. A
          # Nix-built libglvnd only finds drivers in /run/opengl-driver, which only NixOS has, and it
          # can't load the host's Mesa or NVIDIA libraries (they need the host's glibc). This wrapper
          # names Mesa from this nixpkgs in RAVEL_FALLBACK_GL_DRIVER_DIR, which ravel-shell uses only
          # when /run/opengl-driver is missing: llvmpipe/lavapipe everywhere, and the Intel, AMD,
          # nouveau and virtio GPU drivers, which only need the kernel. Mesa and its LLVM add about
          # 820 MiB, so plain `ravel` (NixOS, RunicOS, the Home Manager module) leaves it out; there,
          # off NixOS, Ravel draws in software and says how to get GPU drawing.
          ravel-portable = pkgs.symlinkJoin {
            name = "ravel-portable-${ravelVersion}";
            paths = [ ravel ];
            nativeBuildInputs = [ pkgs.makeBinaryWrapper ];
            postBuild = ''
              ${wrapperHardening}
              rm "$out/bin/ravel-shell"
              # --inherit-argv0: UpdateWatcher finds the profile link (and so updates) through argv[0].
              # Wrap the shell directly so the normal wrapper cannot reset the restart path.
              makeWrapper "${ravelShell}/bin/ravel-shell" "$out/bin/ravel-shell" --inherit-argv0 \
                --set RAVEL_LAUNCH_WRAPPER "$out/bin/ravel-shell" \
                ${buildInfoFlags} \
                --set RAVEL_FALLBACK_GL_DRIVER_DIR "${pkgs.mesa}"
              if ! grep -qaF "${pkgs.mesa}" "$out/bin/ravel-shell" || ! grep -qaF "RAVEL_LAUNCH_WRAPPER" "$out/bin/ravel-shell" || ! grep -qaF "$out/bin/ravel-shell" "$out/bin/ravel-shell"; then
                echo "error: the ravel-portable wrapper is missing Mesa or RAVEL_LAUNCH_WRAPPER=$out/bin/ravel-shell" >&2
                exit 1
              fi
            '';
            passthru = ravel.passthru // {
              glDrivers = pkgs.mesa;
            };
            meta = ravel.meta // {
              description = ravel.meta.description + ", for distros other than NixOS (ships Mesa)";
            };
          };
        in
        {
          ladybird-engine = ladybirdEngine;
          ladybird-sdk = ladybirdSdk;
          ravel-shell = ravelShell;
          ravel-tests = ravelTests;
          ravel-rust = ravelRust;
          content-blocker-lists = ravelBlockLists;
          inherit ravel ravel-portable;
          # NixOS and RunicOS install `ravel`; other distros want `ravel-portable` (README).
          default = ravel;
        }
      );

      apps = forAllSystems (
        { system, ... }:
        {
          default = {
            type = "app";
            program = "${self.packages.${system}.ravel}/bin/ravel-shell";
            meta = {
              description = "A web browser composed for Linux, built on the independent Ladybird engine";
            };
          };
        }
      );

      devShells = forAllSystems (
        { system, pkgs }:
        let
          ladybirdEngine = self.packages.${system}.ladybird-engine;
          ladybirdSdk = self.packages.${system}.ladybird-sdk;
          ravelBlockLists = self.packages.${system}.content-blocker-lists;
          inherit (shellInputs {
            inherit pkgs ladybirdEngine ladybirdSdk;
            devShell = true;
          }) qtPackages qtQmlPath fontsConf buildTools buildInputs;
          qtPluginPath = pkgs.lib.makeSearchPath pkgs.qt6.qtbase.qtPluginPrefix qtPackages;
        in
        {
          default = pkgs.mkShell {
            name = "ravel-dev";

            nativeBuildInputs =
              [
                pkgs.rustc
                pkgs.cargo
                pkgs.clippy
                pkgs.rustfmt
              ]
              ++ buildTools
              ++ [
                pkgs.git # scripts/test_cloud_fast.py & scripts/test_changelog.py (RAV-495)
                pkgs.jq
                pkgs.python3 # scripts/changelog.py --check (AGENTS.md §4)
              ];

            inherit buildInputs;

            RUST_SRC_PATH = "${pkgs.rustPlatform.rustLibSrc}";
            LADYBIRD_PREFIX = "${ladybirdEngine}";
            LADYBIRD_SDK_DIR = "${ladybirdSdk}";
            LADYBIRD_INCLUDE_DIR = "${ladybirdSdk}/include";
            LADYBIRD_LIB_DIR = "${ladybirdSdk}/lib";
            LADYBIRD_LIBEXEC_DIR = "${ladybirdSdk}/libexec";
            LADYBIRD_PIN_REV = ladybirdPin.rev;
            LADYBIRD_PIN_VERSION = ladybirdPin.version;
            RAVEL_CONTENT_BLOCKER_LISTS_DIR = "${ravelBlockLists}/share/ravel/content-blocking";
            FONTCONFIG_FILE = "${fontsConf}";

            shellHook = ''
              export QT_PLUGIN_PATH="${qtPluginPath}''${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
              export QML2_IMPORT_PATH="${qtQmlPath}''${QML2_IMPORT_PATH:+:$QML2_IMPORT_PATH}"
              export QML_IMPORT_PATH="${qtQmlPath}''${QML_IMPORT_PATH:+:$QML_IMPORT_PATH}"
              export CMAKE_PREFIX_PATH="${ladybirdSdk}''${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
              export PKG_CONFIG_PATH="${pkgs.angle}/lib/pkgconfig''${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

              # Ensure host NixOS Vulkan ICDs and VA-API drivers remain discoverable by
              # ladybird-gpu, ladybird-video, and ladybird-probe even in minimal shells.
              if [ -d /run/opengl-driver/share/vulkan/icd.d ]; then
                case ":''${XDG_DATA_DIRS:-}:" in
                  *:/run/opengl-driver/share:*) ;;
                  *) export XDG_DATA_DIRS="''${XDG_DATA_DIRS:+$XDG_DATA_DIRS:}/run/opengl-driver/share" ;;
                esac
              fi
              if [ -d /run/opengl-driver/lib/dri ] && [ -z "''${LIBVA_DRIVERS_PATH:-}" ]; then
                export LIBVA_DRIVERS_PATH="/run/opengl-driver/lib/dri"
              fi
              if [ -d /run/opengl-driver/share/glvnd/egl_vendor.d ] && [ -z "''${__EGL_VENDOR_LIBRARY_DIRS:-}" ]; then
                export __EGL_VENDOR_LIBRARY_DIRS="/run/opengl-driver/share/glvnd/egl_vendor.d"
              fi
              if [ -d /run/opengl-driver/share/egl/egl_external_platform.d ] && [ -z "''${__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS:-}" ]; then
                export __EGL_EXTERNAL_PLATFORM_CONFIG_DIRS="/run/opengl-driver/share/egl/egl_external_platform.d"
              fi
            '';
          };
        }
      );

      homeModules = {
        ravel = import ./packaging/nix/home-manager-module.nix self;
        default = self.homeModules.ravel;
      };
      # Same modules under the name older Home-Manager docs use.
      # `nix flake check` prints one "unknown flake output 'homeManagerModules'" warning for it.
      homeManagerModules = self.homeModules;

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
            test -x "${ladybirdEngine}/libexec/ladybird-render" -o -x "${ladybirdEngine}/libexec/WebContent"
            test -x "${ladybirdEngine}/libexec/ladybird-net" -o -x "${ladybirdEngine}/libexec/RequestServer"
            test -x "${ladybirdEngine}/libexec/ladybird-gpu" -o -x "${ladybirdEngine}/libexec/Compositor"
            test -f "${ladybirdEngine}/include/LibWebView/ViewImplementation.h"
            test -f "${ladybirdSdk}/include/LibCore/Export.h"
            test -f "${ladybirdSdk}/include/LibRequests/Export.h"
            test -f "${ladybirdSdk}/include/LibURL/RustFFI.h"
            test -f "${ladybirdSdk}/include/RequestServer/SiteBinding.h"
            test -f "${ladybirdSdk}/include/Compositor/CompositorPresentationClientEndpoint.h"
            mkdir -p "$out"
            echo "${ladybirdPin.rev}" > "$out/rev"
          '';

          # Evaluates programs.ravel against minimal Home-Manager option stubs (no extra flake input).
          home-manager-module = import ./packaging/nix/home-manager-module-check.nix {
            inherit pkgs;
            module = self.homeModules.ravel;
          };
        }
      );
    };
}
