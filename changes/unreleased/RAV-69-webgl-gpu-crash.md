---
kind: fixed
---
Pages that use 3D graphics no longer crash the browser's graphics helper.

Opening pages that start WebGL, including YouTube, used to restart the graphics helper on Linux and could fall back to slower software drawing for the rest of the session. Those pages now stay on the GPU without crashing.
