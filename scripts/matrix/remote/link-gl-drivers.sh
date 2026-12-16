#!/usr/bin/env bash
# Gives a non-NixOS test VM the /run/opengl-driver a NixOS machine has, so the Nix-built shell can
# load an OpenGL/EGL/Vulkan driver (run as root):  link-gl-drivers.sh MESA_STORE_PATH
# - Mesa from Ravel's own nixpkgs (llvmpipe/lavapipe and the Mesa GPU drivers);
# - on an NVIDIA machine, the host's NVIDIA userspace libraries and their EGL/GBM/Vulkan manifests,
#   linked in by name. They must match the loaded kernel module, so they can only come from the host.
# Does nothing on NixOS (it already has /run/opengl-driver). Prints what it linked.
set -euo pipefail
mesa=$1
D=/run/opengl-driver
if [ -e "$D" ] && [ ! -e "$D/.ravel-matrix" ]; then
  echo "gl-drivers: $D already exists (NixOS); leaving it alone"
  exit 0
fi
rm -rf "$D"
mkdir -p "$D/lib/gbm" "$D/lib/dri" "$D/lib/vdpau" "$D/share/glvnd/egl_vendor.d" "$D/share/vulkan/icd.d" \
  "$D/share/egl/egl_external_platform.d"
touch "$D/.ravel-matrix"
# Mesa: everything under lib/ and share/ as symlinks (what NixOS's buildEnv makes).
link_tree() { # src dst
  local src=$1 dst=$2 f rel
  [ -d "$src" ] || return 0
  while IFS= read -r -d '' f; do
    rel=${f#"$src"/}
    mkdir -p "$dst/$(dirname "$rel")"
    ln -sfn "$f" "$dst/$rel"
  done < <(find "$src" \( -type f -o -type l \) -print0)
}
link_tree "$mesa/lib" "$D/lib"
link_tree "$mesa/share" "$D/share"
echo "gl-drivers: linked Mesa $(basename "$mesa")"

if command -v nvidia-smi >/dev/null && nvidia-smi -L >/dev/null 2>&1; then
  n=0
  # Every NVIDIA userspace library the host's loader knows (libEGL_nvidia, libGLX_nvidia,
  # libGLESv2_nvidia, libnvidia-*, libcuda), by soname and real name.
  while read -r so path; do
    [ -e "$path" ] || continue
    ln -sfn "$path" "$D/lib/$so"
    ln -sfn "$path" "$D/lib/$(basename "$(readlink -f "$path")")" 2>/dev/null || true
    n=$((n + 1))
  done < <(ldconfig -p | awk '/x86-64/ && /(nvidia|libcuda)/ { print $1, $NF }')
  for g in /usr/lib/x86_64-linux-gnu/gbm /usr/lib64/gbm /usr/lib/gbm; do
    for f in "$g"/nvidia-drm_gbm.so*; do [ -e "$f" ] && ln -sfn "$f" "$D/lib/gbm/$(basename "$f")"; done
  done
  for f in /usr/share/glvnd/egl_vendor.d/*nvidia*.json /etc/glvnd/egl_vendor.d/*nvidia*.json; do
    [ -e "$f" ] && ln -sfn "$f" "$D/share/glvnd/egl_vendor.d/$(basename "$f")"
  done
  for f in /usr/share/egl/egl_external_platform.d/*.json /etc/egl/egl_external_platform.d/*.json; do
    [ -e "$f" ] && ln -sfn "$f" "$D/share/egl/egl_external_platform.d/$(basename "$f")"
  done
  for f in /usr/share/vulkan/icd.d/nvidia*.json /etc/vulkan/icd.d/nvidia*.json; do
    [ -e "$f" ] && ln -sfn "$f" "$D/share/vulkan/icd.d/$(basename "$f")"
  done
  echo "gl-drivers: linked $n host NVIDIA libraries ($(nvidia-smi --query-gpu=driver_version --format=csv,noheader | head -n1))"
fi
