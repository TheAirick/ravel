---
kind: fixed
---
Big tabs that never finish loading now unload on time.

A tab still loading when it was due to unload used to stay loaded and frozen for good. Ravel now stops its load and, if it still won't finish, unloads it a minute later; when memory runs low, big tabs go first.
