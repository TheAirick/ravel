---
kind: fixed
---
A link opened while Ravel is still starting now opens, exactly once.

Opening Ravel or a link a second time during a slow start could fail with an error, or open the link more than once. Now it waits up to 30 seconds for the first Ravel, and says so if that one is stuck.
