# Anyrun

Anyrun's plugins are compiled `.so` libraries, but it ships a plain **stdin** plugin
(`libstdin.so`) that turns it into a dmenu-style picker. So Ravel needs no plugin of its own:
`ravel launchers connect anyrun` writes `~/.local/share/ravel/launchers/ravel-anyrun`
(`anyrun --plugins libstdin.so` through the shared `ravel-dmenu`) and a "Ravel Tabs (Anyrun)" app entry.
If your Anyrun keeps plugins elsewhere, edit the wrapper to give the full path of `libstdin.so`.
