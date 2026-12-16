{
  # RAV-58 hardware matrix: the NixOS test image for Google Compute Engine. Test infrastructure only;
  # nothing here is part of Ravel. Built by scripts/matrix/bake-images.sh on the cloud builder.
  description = "Ravel hardware matrix: NixOS GCE test image";

  # The nixpkgs revision of Ravel's own flake.lock, so the image shares most of Ravel's closure.
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/aa994752b26810444f71141fd14eb427c0748824";

  outputs =
    { self, nixpkgs }:
    {
      nixosConfigurations.matrix = nixpkgs.lib.nixosSystem {
        system = "x86_64-linux";
        modules = [ ./nixos.nix ];
      };
      packages.x86_64-linux = {
        nixos-gce = self.nixosConfigurations.matrix.config.system.build.image;
        # What NixOS links at /run/opengl-driver (hardware.graphics.package): the matrix links it there
        # on other distros too, so the Nix-built shell can find an OpenGL/EGL/Vulkan driver.
        gl-drivers = nixpkgs.legacyPackages.x86_64-linux.mesa;
      };
    };
}
