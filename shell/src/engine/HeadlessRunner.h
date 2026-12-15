#pragma once

#include <QString>

namespace Ravel {

// Runs an offscreen HeadlessWebView against `rawUrl` without creating any
// QQuickWindow or GUI surface, prints JSON to stdout, and cleanly terminates
// all spawned helper processes before returning.
int run_headless_check(char const* argv0, QString const& rawUrl, int timeoutSeconds = 15);

// Loads `rawUrl` in an offscreen HeadlessWebView, extracts clean structured
// Markdown, prints `{ "ok": true, "url": ..., "title": ..., "markdown": ... }`,
// and exits cleanly with zero orphaned helpers.
int run_headless_read(char const* argv0, QString const& rawUrl, int timeoutSeconds = 20);

// Loads `rawUrl` in an offscreen HeadlessWebView, walks the live DOM and
// interactive/landmark elements assigning deterministic `@e1`, `@e2`, ... refs,
// prints `{ "ok": true, "url": ..., "title": ..., "elements": [...] }`, and
// exits cleanly with zero orphaned helpers.
int run_headless_snapshot(char const* argv0, QString const& rawUrl, int timeoutSeconds = 20);

// RAV-49: like run_headless_read, in a fresh temporary (logged-out) profile, but only for
// PUBLIC http(s) sites. The first URL, every top-level redirect hop, every URL change and the
// final URL must pass the public-web guard (no localhost, loopback, private, link-local or
// internal hosts, no non-http(s) schemes, DNS answers checked). A refused hop stops the load
// and prints `{ "ok": false, "blocked": true, "reason": ..., "error": ..., "blocked_url": ... }`.
int run_headless_public_read(char const* argv0, QString const& rawUrl, int timeoutSeconds = 20);

}
