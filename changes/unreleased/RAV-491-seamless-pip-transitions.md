---
kind: fixed
---
Moving a video into Picture-in-Picture and back to its tab now transitions more smoothly.

Picture-in-Picture waits for the resized video frame and window placement before fading in, keeps the last frame visible during resizes, and holds the tab transition cover until the returned page paints.
