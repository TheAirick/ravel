---
kind: fixed
---
Frozen tabs now give back almost all of their memory.

A frozen tab used to keep 70 to 260 MB that compressing could not reach; now it keeps a few MB, and its video decoder sleeps with it. A frozen tab still uses some memory; an unloaded one doesn't.
