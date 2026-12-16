#!/bin/sh
# Ravel launcher recipe (vicinae). Installed by: ravel launchers connect vicinae
# @vicinae.schemaVersion 1
# @vicinae.title Ravel Tabs
# @vicinae.mode silent
# @vicinae.icon 🧶
# @vicinae.keywords ["ravel", "tabs", "browser"]
# @vicinae.description Search and switch Ravel tabs, Spaces and actions
# A Vicinae script command: it hands over to the ravel-vicinae script (Vicinae's dmenu mode) in
# the background, so this command finishes at once and Vicinae can show the list.
script="${XDG_DATA_HOME:-$HOME/.local/share}/ravel/launchers/ravel-vicinae"
[ -x "$script" ] || { echo "Ravel's Vicinae recipe is missing: run ravel launchers connect vicinae"; exit 1; }
nohup "$script" >/dev/null 2>&1 &
