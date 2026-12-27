---
name: cua-driver
description: Drive a native GUI app (macOS, Windows, Linux) via the cua-driver CLI (default) or MCP server; snapshot its accessibility tree, act through snapshot-bound element tokens, native menu paths, exact window geometry, or pixel coordinates, and verify from fresh state.
---

# cua-driver

Operate one exact target, observe it narrowly, act by element, and verify the user's postcondition at checkpoints.

## Rules

1. Select the exact target on each action.
2. Observe before input and verify the outcome at checkpoints.
3. Keep background window actions non-interfering. Foreground delivery and desktop input require authorization for visible control; an unavailable route is not permission to escalate.
4. Keep one controller for a shared desktop. Distinct sessions/cursors do not isolate focus, keyboard input, application state, or snapshot caches.
