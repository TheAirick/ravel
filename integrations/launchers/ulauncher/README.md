# Ulauncher

A Python **extension** (extension API 2: Ulauncher 5, and Ulauncher 6's API 2 support).
`ravel launchers connect ulauncher` writes `~/.local/share/ulauncher/extensions/com.ravelbrowser.tabs/`
(`manifest.json`, `main.py`, `images/icon.svg`). Restart Ulauncher once, then type `rt ` and a few
letters (the keyword can be changed in Ulauncher's extension settings). The manifest's `_ravel`
key is Ravel's header; Ulauncher ignores it.
