# Rofi

Works with Rofi on X11 and with Rofi 2.x / the Wayland fork. `ravel launchers connect rofi`
writes `~/.local/share/ravel/launchers/ravel-rofi` and a "Ravel Tabs (Rofi)" app entry.

- `ravel-rofi` opens Rofi in **script mode** with a "ravel" tab: each row carries its id as Rofi's
  hidden `info`, so picking a row runs `ravel palette exec <id>` and nothing else.
- In your own setup: `rofi -show ravel -modi "ravel:~/.local/share/ravel/launchers/ravel-rofi"`,
  or add `ravel:…/ravel-rofi` to your `-modi` list next to `drun`.
- `ravel-rofi --dmenu` uses Rofi's dmenu mode through the shared `ravel-dmenu` instead.
- Rofi splits `-modi` at commas and colons, so when the script's path has spaces or other
  symbols, `ravel-rofi` opens the dmenu mode instead of script mode.
