{
  # RAV-60 launcher test matrix: the "nixpkgs" row's real launchers and the headless desktop they
  # run on. Test infrastructure only; nothing here is part of Ravel. Built (substituted from
  # cache.nixos.org) on the cloud builder by scripts/launchers/run.sh and shipped to the test VM.
  description = "Ravel launcher test matrix: nixpkgs launchers";

  # The nixpkgs revision of Ravel's own flake.lock, so this shares most of Ravel's closure.
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/aa994752b26810444f71141fd14eb427c0748824";

  outputs =
    { nixpkgs, ... }:
    let
      pkgs = nixpkgs.legacyPackages.x86_64-linux;
    in
    {
      packages.x86_64-linux.launchers-env = pkgs.buildEnv {
        name = "ravel-launcher-matrix-env";
        paths = with pkgs; [
          walker
          elephant
          vicinae
          anyrun
          ulauncher
          fuzzel
          wofi
          tofi
          bemenu
          rofi
          sway
          wtype
          dbus
          glib # gdbus
          (python3.withPackages (p: [
            p.dbus-python
            p.pygobject3
          ]))
          adwaita-icon-theme
          dejavu_fonts
        ];
        pathsToLink = [
          "/bin"
          "/lib"
          "/share"
        ];
        # Ulauncher's own Python modules, for calling the extension API directly.
        postBuild = ''
          ln -s ${pkgs.ulauncher} $out/ulauncher-pkg
        '';
      };
    };
}
