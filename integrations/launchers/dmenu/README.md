# Shared dmenu script

`ravel-dmenu LAUNCHER [ARGS...]` lists Ravel's tabs, Spaces and actions on the launcher's stdin,
maps the line you pick back to its id and runs `ravel palette exec <id>`. Nothing the launcher
prints is ever run: the chosen text is only looked up in the list Ravel gave. Repeated titles get
" (2)", " (3)" so every line is unique. Needs a POSIX shell, awk and `ravel`.

Any dmenu-style launcher works, e.g. `ravel-dmenu dmenu -i -l 15` or `ravel-dmenu walker --dmenu`.
`ravel-tabs.desktop` is the "Ravel Tabs (<launcher>)" app entry that `connect` adds for each of them.
