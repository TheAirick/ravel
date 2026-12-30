---
kind: fixed
---
Pages that wait for a network fetch before finishing their start-up no longer stall on a blank page.

A fetch that completes after the page has started now resumes the script that was waiting on it, so
single-page apps boot instead of hanging with nothing rendered and no error reported.
