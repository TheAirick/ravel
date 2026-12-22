# Upstream draft: a closing tab's `navigator.sendBeacon()` is dropped if it is still connecting (RAV-106, RAV-213)

**Status:** not filed yet (Bird files it). Ravel does **not** carry a patch for it in
`pins/ladybird-patches/`: the bug isn't a crash or a security problem, and a patch means a full engine
rebuild for everyone. Whether to carry one anyway is open on RAV-213.

**Test:** `tests/ladybird-regressions/closing-beacon/run.sh --engine <.#ladybird-engine>` (exit 1 while the
bug is there). On `ab7e603064be` it failed 3 of 3 times; with a server that accepts at once (`--fast`) the
beacon arrived 3 of 3 times.

**In Ravel's own checks:** `--verify-before-unload` lost beacons this way on a busy PC (8 of 20 runs). Its
pages now wait in `pagehide` until the server has the beacon, so the gate checks Ravel (does Leave,
closing or quitting run `pagehide`?) and no longer races this bug. The test above covers the bug itself.

## Duplicate check (2026-12-21)

Searched `LadybirdBrowser/ladybird` issues and PRs for `sendBeacon`, `beacon keepalive`,
`keepalive fetch close`, `pagehide beacon` and `RequestServer client disconnected request`. No open or
closed issue describes this. The `sendBeacon` hits are #5611 (CSP), #16273 (preflight) and Rust ports.

---

## Issue to post

**Title:** LibWebView+WebContent: `sendBeacon()` from `pagehide` is lost when the last tab of an origin closes

### Summary

When a tab closes, its page gets `pagehide` and can call `navigator.sendBeacon()`. The beacon is a
keepalive fetch, and `Document::abort()` deliberately leaves keepalive fetches running. But when no other
page uses that WebContent process, the process is ended right after the page is gone, and the fetch goes
with it:

1. `LocalTraversableNavigable::run_ui_traversable_close_unload_task()` unloads the document (`pagehide`,
   `sendBeacon()`), destroys it, and `PageClient::page_did_close()` tells the UI process.
2. `WebContentPage::did_close_browsing_context()` unregisters the page, and
   `WebContentClient::close_server_if_unused()` sends `close_server`.
3. `ConnectionFromClient::close_server()` calls `shutdown()`, and `die()` ends the process at once.
4. RequestServer sees the connection close, and `Server::client_disconnected()` drops all of that client's
   requests, including the beacon.

So a beacon only gets out if it is written to the network before steps 1 to 4 finish. A beacon that first
has to connect to a server that isn't nearby doesn't make it. On loopback it usually wins
the race on an idle machine and often loses it on a busy one.

Sites use this for "save the draft", "leave the room" and "mark as offline".

### Operating system

Linux

### Distro/package (if Linux)

NixOS (x86_64)

### Architecture

x86_64

### Commit hash

`ab7e603064beec0e8f8b0df70f2cdae7b4c0e7d4` (master, 2026-12-20)

### Steps to reproduce

1. Run a page server and a beacon server on different origins from any other open tab. Make the beacon
   server slow to connect (any server that isn't on the same machine will do).
2. Open this page in a tab, with no other tab of its origin open, and close the tab:

   ```html
   <!doctype html>
   <script>
   addEventListener("pagehide", () => navigator.sendBeacon("http://SLOW-SERVER/beacon", "bye"));
   </script>
   ```

Our automated version is `server.py` and `run.sh` in Ravel's
`tests/ladybird-regressions/closing-beacon/`: loopback only, `--headless=manual`, with a beacon port whose
full accept queue makes the connection take one second.

### Expected behavior

The beacon request arrives. The Fetch Standard's keepalive flag exists so that a request can outlive the
page that made it.

### Actual behavior

`pagehide` runs and `sendBeacon()` returns `true`, but the server never gets the request. If another tab of
the same origin is open, so that the process stays, the request arrives.

### Possible fix (not built or tested)

Keep the process until its keepalive fetches are done. `ConnectionFromClient::close_server()` could look at
the main thread agent's `fetch_controller_registry.controllers()` and put off `shutdown()` while one with
`is_keepalive()` has an ongoing `control_block()`. The UI process already ends a process that hasn't gone
`close_server_exit_timeout_ms` (5 s) after `close_server`, so a server that never answers can't hold it
longer than that. Letting RequestServer finish keepalive requests of a disconnected client would work too,
but it needs the flag in `start_request`.
