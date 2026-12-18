---
kind: fixed
---
Opening many tabs quickly no longer fills memory or swap.

Ravel now watches its own memory use and swap space, unloading the largest sleeping tabs early when needed, compresses sleeping tabs faster, unloads ordinary tabs after 15 minutes instead of 30, and lets stale form-result tabs unload safely.
