# Keyboard checks

The test build includes `ravel-shell --verify-shortcuts`. It starts with a
single tab, sends Ctrl+T through the Qt event loop and checks the selected
tab and count. It works with the offscreen platform plugin.
