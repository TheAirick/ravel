#pragma once

#include "StringUtils.h"

#include <AK/Vector.h>
#include <LibHTTP/Header.h>
#include <QString>

namespace Ravel {

// The document's status and public-read guard must follow the same request.
// A redirect has no document to start a child navigation. Its successor
// gets a new request ID, even when the engine rewrites the Location URL.
struct HeadlessDocumentRequest {
    Optional<u64> request_id;
    Optional<u32> http_status;
    int redirect_hops { 0 };

    bool is_redirect() const
    {
        return http_status.has_value() && *http_status >= 300 && *http_status < 400;
    }

    bool started(u64 id, URL::URL const& url, bool is_navigation)
    {
        if (!is_navigation || (request_id.has_value() && !is_redirect()))
            return false;
        if (is_redirect())
            ++redirect_hops;
        request_id = id;
        m_url = url;
        http_status.clear();
        return true;
    }

    void received_headers(u64 id, u32 status, Vector<HTTP::Header> const& headers, bool public_web, auto const& allow_public_hop)
    {
        if (!request_id.has_value() || id != *request_id)
            return;
        http_status = status;
        if (!public_web || !is_redirect())
            return;

        // Check in the response callback, before following the redirect.
        // Resolve relative locations against this request, just as Fetch does.
        for (auto const& header : headers) {
            if (!header.name.view().trim_whitespace().equals_ignoring_ascii_case("location"sv))
                continue;
            auto const location = URL::Parser::basic_parse(header.value.view(), *m_url);
            allow_public_hop(location.has_value() ? qstring_from_ak_string(location->serialize()) : QString());
            return;
        }
    }

private:
    Optional<URL::URL> m_url;
};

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
