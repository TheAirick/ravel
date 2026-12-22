#pragma once

#include <AK/ByteString.h>
#include <LibURL/URL.h>
#include <LibWebView/Forward.h>

#include <QtTypes>

#include <functional>

namespace Ravel {

// RAV-193: the engine remembers that a site's address wasn't found (for 60 seconds with the system's
// lookup service, which on many distros also answers "no such name" while the network is still coming
// up). Until that runs out, every new try fails at once without asking the network. So Ravel notes
// which hosts failed to load, and asks for their address afresh before the person's next try.
//
// Only what the person does in Ravel itself may depend on the notes (a typed address, a search). What a
// page starts never does: the page could tell from it which sites failed for this person.
//
// Only a noted host is ever looked up here, only that host's remembered address is replaced, and
// notes stay within their own browsing session (Sandboxed Spaces never see the others'). GUI thread only.
class FailedHostLookups {
public:
    // A load of `url` ended on the engine's own error page, or got no answer before the person gave up.
    static void noteFailed(WebView::BrowsingSession const&, URL::URL const& url);
    static void noteLoaded(WebView::BrowsingSession const&, URL::URL const& url);

    static bool isNoted(WebView::BrowsingSession const&, URL::URL const& url);

    // Looks the host up again, past what the engine remembers, and puts the answer in its place.
    // `done` runs once, from the event loop, after the answer or kLongestWaitMs. The note stays until a
    // load of the host works.
    static void askAgain(WebView::BrowsingSession const&, URL::URL const& url, std::function<void()> done);

    // As long as the system's own resolver waits for one DNS server.
    static constexpr int kLongestWaitMs = 5000;

    static quint64 lookupsForTesting();
};

}
