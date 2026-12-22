#include "engine/FailedHostLookups.h"

#include <LibURL/Site.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/RequestServerManager.h>

#include <QCoreApplication>
#include <QTimer>

#include <memory>
#include <string>
#include <unordered_set>

namespace Ravel {

namespace {

// Far more than anyone retries; keeps a page that walks through bad links from growing it for ever.
constexpr size_t kMostNotes = 256;

std::unordered_set<std::string>& notes()
{
    static std::unordered_set<std::string> s_notes;
    return s_notes;
}

quint64 s_lookups = 0;

bool hasLookedUpHost(URL::URL const& url)
{
    if (!url.scheme().is_one_of("http"sv, "https"sv) || !url.host().has_value())
        return false;
    return url.host()->is_domain();
}

std::string keyFor(WebView::BrowsingSession const& session, URL::URL const& url)
{
    auto const host = url.serialized_host().to_byte_string();
    return std::to_string(session.id()) + '|' + std::string(host.characters(), host.length());
}

// The network process that loads the site's pages. Each has its own memory of addresses, and one that
// isn't running has none.
RefPtr<WebView::RequestServerInstance> networkProcessFor(WebView::BrowsingSession const& session, URL::URL const& url)
{
    auto& manager = WebView::Application::request_server_manager();
    Optional<Utf16String> site;
    if (manager.uses_site_request_servers())
        site = URL::Site::serialize_for_partitioning(url.origin());
    RefPtr<WebView::RequestServerInstance> found;
    manager.for_each_instance([&](WebView::RequestServerInstance& instance) {
        if (instance.is_retired() || &instance.session() != &session || instance.site() != site)
            return IterationDecision::Continue;
        found = instance;
        return IterationDecision::Break;
    });
    return found;
}

}

void FailedHostLookups::noteFailed(WebView::BrowsingSession const& session, URL::URL const& url)
{
    if (!hasLookedUpHost(url))
        return;
    if (notes().size() >= kMostNotes)
        notes().clear();
    notes().insert(keyFor(session, url));
}

void FailedHostLookups::noteLoaded(WebView::BrowsingSession const& session, URL::URL const& url)
{
    if (!notes().empty() && hasLookedUpHost(url))
        notes().erase(keyFor(session, url));
}

bool FailedHostLookups::anyNoted()
{
    return !notes().empty();
}

bool FailedHostLookups::isNoted(WebView::BrowsingSession const& session, URL::URL const& url)
{
    return !notes().empty() && hasLookedUpHost(url) && notes().contains(keyFor(session, url));
}

void FailedHostLookups::askAgain(WebView::BrowsingSession const& session, URL::URL const& url, std::function<void()> done)
{
    auto pending = std::make_shared<std::function<void()>>(std::move(done));
    auto finish = [pending]() {
        if (auto callback = std::exchange(*pending, nullptr))
            callback();
    };
    auto* app = QCoreApplication::instance();
    RefPtr<WebView::RequestServerInstance> instance;
    if (WebView::Application::is_initialized() && hasLookedUpHost(url))
        instance = networkProcessFor(session, url);
    if (!instance || !instance->ui_client().is_open()) {
        QTimer::singleShot(0, app, finish);
        return;
    }
    ++s_lookups;
    QTimer::singleShot(kLongestWaitMs, app, finish);
    instance->ui_client().resolve_host(url.serialized_host().to_byte_string(), Requests::RequestClient::HostCacheUse::Bypass,
        [finish](Vector<ByteString>, ByteString) {
            if (auto* running = QCoreApplication::instance())
                QTimer::singleShot(0, running, finish);
        });
}

quint64 FailedHostLookups::lookupsForTesting()
{
    return s_lookups;
}

}
