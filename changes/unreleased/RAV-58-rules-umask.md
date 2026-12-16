---
kind: fixed
---
Rules files on Ubuntu, Debian and Fedora no longer get a false "other users can change it" warning.

These systems make new files writable by a group that only you are in. Ravel now accepts that, and still ignores run hooks in a file that other people really can change.
