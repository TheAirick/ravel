# Walker (Omarchy)

Walker 1.x/2.x gets its results from **Elephant**. `ravel launchers connect walker` writes
`~/.config/elephant/menus/ravel.lua`, a Lua menu for Elephant's `menus` provider:
`GetEntries()` runs `ravel --json palette list`, and choosing an entry calls `RavelOpen`, which
runs `ravel palette exec '<id>'` for well-formed ids only (so a title can never become a command).

Restart Elephant once so it loads the menu (`systemctl --user restart elephant`, or
`omarchy-restart-walker` on Omarchy), then open it with `walker --provider menus:ravel`, e.g.
Hyprland: `bind = SUPER, T, exec, walker --provider menus:ravel`.
