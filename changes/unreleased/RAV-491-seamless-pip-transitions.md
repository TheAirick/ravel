---
kind: fixed
---
Moving a video into Picture-in-Picture and back to its tab no longer flashes black.

Picture-in-Picture now waits for the first resized video frame before fading in, keeps the last frame visible during window resizes, and holds the tab's transition cover until the full page has repainted on return.
