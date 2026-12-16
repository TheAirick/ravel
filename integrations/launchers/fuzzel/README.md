# Fuzzel

`ravel launchers connect fuzzel` writes `~/.local/share/ravel/launchers/ravel-fuzzel` (runs
`fuzzel --dmenu` through the shared `ravel-dmenu`) and a "Ravel Tabs (Fuzzel)" app entry.

Bind it to a key, e.g. Hyprland `bind = SUPER, T, exec, ~/.local/share/ravel/launchers/ravel-fuzzel`,
Sway `bindsym $mod+t exec ~/.local/share/ravel/launchers/ravel-fuzzel`; or open Fuzzel and pick
"Ravel Tabs (Fuzzel)".
