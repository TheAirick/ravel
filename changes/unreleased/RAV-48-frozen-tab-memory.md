---
kind: fixed
---
Frozen tabs now give back almost all of their memory, and big ones unload on time.

A frozen tab used to keep 70 to 260 MB that compressing could not reach; now it keeps a few MB. Its video decoder sleeps with it, and a big tab that froze while still loading unloads first when memory runs low.
