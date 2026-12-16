# KRunner (KDE Plasma)

A **D-Bus runner** (`org.kde.krunner1`: `Match`, `Run`, `Actions`, `Teardown`). `ravel launchers
connect krunner` writes:

- `~/.local/share/ravel/launchers/ravel-krunner`: the runner (Python, about 120 lines), started on
  demand by D-Bus and quitting after 10 idle minutes;
- `~/.local/share/dbus-1/services/org.ravelbrowser.krunner.service`: D-Bus activation;
- `~/.local/share/krunner/dbusplugins/ravel.desktop`: tells KRunner about it.

Type two or more letters in KRunner. If Ravel doesn't show up the first time, restart KRunner
once (`kquitapp6 krunner`; Plasma 5: `kquitapp5 krunner`). Needs python3 with dbus-python and
PyGObject (Fedora/Debian/Ubuntu: `python3-dbus python3-gi`; Arch: `python-dbus python-gobject`).

Test it without KRunner:
`gdbus call --session -d org.ravelbrowser.krunner -o /ravel -m org.kde.krunner1.Match github`.
