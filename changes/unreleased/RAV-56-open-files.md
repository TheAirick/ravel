---
kind: fixed
---
Ravel no longer runs out of open files with dozens of tabs.

It starts with the highest open-file limit your system allows, and saving your session still works, or fails gently, when that limit is reached.
