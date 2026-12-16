# NixOS for the RAV-58 hardware matrix on Google Compute Engine: UEFI, a systemd-repart disk image
# (systemd-boot + a unified kernel image; no VM needed to build it), the GCE guest agent (users and
# SSH keys from instance metadata), Mesa, the NVIDIA driver for the GPU rows, and the compositors the
# matrix runs headless (Weston, Sway, Hyprland). The root partition grows to the disk at first boot.
{
  config,
  lib,
  pkgs,
  modulesPath,
  ...
}:
let
  efiArch = pkgs.stdenv.hostPlatform.efiArch;
in
{
  imports = [
    "${modulesPath}/virtualisation/google-compute-config.nix"
    "${modulesPath}/image/repart.nix"
  ];

  system.stateVersion = "25.11";
  nixpkgs.config.allowUnfree = true; # the NVIDIA driver

  # Boot: the firmware runs systemd-boot from the ESP, which starts the UKI in /EFI/Linux.
  boot.loader.grub.enable = lib.mkForce false;
  boot.initrd.availableKernelModules = [
    "virtio_scsi"
    "virtio_pci"
    "nvme"
    "gve"
    "virtio_net"
  ];
  # The matrix unpacks Ravel's closure into /nix/store with tar (no Nix daemon involved).
  boot.nixStoreMountOpts = [
    "nodev"
    "nosuid"
  ];

  image.repart = {
    enable = true;
    name = "ravel-matrix-nixos";
    partitions = {
      "10-esp" = {
        contents = {
          "/EFI/BOOT/BOOT${lib.toUpper efiArch}.EFI".source =
            "${pkgs.systemd}/lib/systemd/boot/efi/systemd-boot${efiArch}.efi";
          "/EFI/Linux/${config.system.boot.loader.ukiFile}".source =
            "${config.system.build.uki}/${config.system.boot.loader.ukiFile}";
          "/loader/loader.conf".source = pkgs.writeText "loader.conf" "timeout 0\n";
        };
        repartConfig = {
          Type = "esp";
          Format = "vfat";
          Label = "ESP";
          SizeMinBytes = "256M";
        };
      };
      "20-root" = {
        storePaths = [ config.system.build.toplevel ];
        repartConfig = {
          Type = "root";
          Format = "ext4";
          Label = "nixos";
          Minimize = "guess";
        };
      };
    };
  };

  # Graphics: Mesa everywhere; the NVIDIA driver (open kernel modules: Turing and newer) on GPU rows.
  hardware.graphics.enable = true;
  # Hyprland opens the GPU's KMS device through a seat; scripts/matrix/remote/setup.sh adds the test
  # user to the "seat" group.
  services.seatd.enable = true;
  services.xserver.videoDrivers = [ "nvidia" ];
  hardware.nvidia = {
    open = true;
    modesetting.enable = true;
    package = config.boot.kernelPackages.nvidiaPackages.production;
  };

  environment.systemPackages = with pkgs; [
    weston
    sway
    hyprland
    python3
    zstd
    pciutils
    util-linux
  ];

  # --verify-lifecycle 4b needs swap or zram to reclaim a frozen tab's memory into.
  zramSwap.enable = true;
  zramSwap.memoryPercent = 50;

  services.dbus.enable = true;
  nix.settings.experimental-features = [ "nix-command" "flakes" ];
  documentation.enable = false;
}
