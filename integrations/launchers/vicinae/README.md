# Vicinae

Vicinae's extension API is TypeScript/React built with npm into a bundle: that would be compiled
code and a Node toolchain, so Ravel doesn't use it. Instead `ravel launchers connect vicinae`
writes:

- `~/.local/share/vicinae/scripts/ravel-tabs.sh`, a **script command** "Ravel Tabs" (run "Reload
  Script Directories" once), which opens
- `~/.local/share/ravel/launchers/ravel-vicinae`: Vicinae's **dmenu mode** (`vicinae dmenu`)
  through the shared `ravel-dmenu`. You can also bind this one to a key.
