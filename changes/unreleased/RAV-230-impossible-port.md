---
kind: fixed
---
Agents are told when an address can't be opened because its port number is impossible.

Ravel used to answer that such an address was open, although no page could ever load from it. Port numbers go from 1 to 65535; anything else is now refused with a message that says so.
