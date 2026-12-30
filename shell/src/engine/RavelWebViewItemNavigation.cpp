#include "RavelWebViewItem.h"

#include "AgentSessionGate.h"
#include "ContentBlockerBridge.h"
#include "ErrorPage.h"
#include "RavelPageView.h"
#include "RavelWebViewItemInternal.h"
#include "StringUtils.h"
#include "lifecycle/DiscardBridge.h"
#include "model/UrlDisplayParts.h"

#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/WebContentPage.h>

#include <QCoreApplication>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <iostream>

namespace Ravel {

// Loading: addresses, back, forward, reload, and a link's load handed on to Mini Ravel.

using namespace RavelWebViewItemInternal;

namespace RavelWebViewItemInternal {

PendingPeekNavigation s_pendingPeekNavigation;

} // namespace RavelWebViewItemInternal

namespace {

// RAV-193: tabs (-1: Mini Ravel) whose next load the person asked for in Ravel itself.
QSet<int> s_loadsAskedByPerson;
int s_liveLinkNavigations = 0;

}

RavelWebViewItem::LinkNavigation RavelWebViewItem::makeLinkNavigation(Web::HTML::PreparedNavigationDescriptor navigation)
{
    // The engine makes no request for a navigation whose source document it can't find, so look it up now:
    // the tab may close before Mini Ravel loads.
    auto const& fetchClient = navigation.source_snapshot_params.fetch_client;
    if (!fetchClient.has_value() || !navigation.source_page_id.has_value())
        return nullptr;
    auto sourcePage = WebView::WebContentPage::page_with_id(*navigation.source_page_id);
    if (!sourcePage)
        return nullptr;
    NonnullRefPtr<WebView::WebContentClient> client = sourcePage->client();
    auto source = WebView::WebContentPage::find_source_of_navigation(client, *fetchClient);
    if (!source.has_value())
        return nullptr;

    // It replaced the new tab's blank page; in a Mini Ravel that is already open it is a new page.
    navigation.history_handling = Web::Bindings::NavigationHistoryBehavior::Auto;
    auto blobUrl = WebView::BlobURLHandle::for_url(client->session().blob_url_store.ptr(), navigation.url);
    ++s_liveLinkNavigations;
    return LinkNavigation(
        new HeldLinkNavigation { { move(navigation), source.release_value(), move(blobUrl) }, move(client) },
        [](HeldLinkNavigation const* held) {
            delete held;
            --s_liveLinkNavigations;
        });
}

int RavelWebViewItem::liveLinkNavigationsForTesting()
{
    return s_liveLinkNavigations;
}

int RavelWebViewItem::endedPageProcessesForTesting()
{
    int ended = 0;
    WebView::WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
        ended += client.is_open() ? 0 : 1;
        return IterationDecision::Continue;
    });
    return ended;
}

void RavelWebViewItem::setPendingPeekNavigation(QString const& url, LinkNavigation navigation, bool isPrivate)
{
    quint64 const generation = s_pendingPeekNavigation.generation + 1;
    // An unwrapped redirect link opens an address the page never named, so it gets no referrer.
    if (navigation && qstring_from_ak_string(navigation->from_page.descriptor.url.serialize()) != url)
        navigation = nullptr;
    bool const pending = navigation != nullptr;
    s_pendingPeekNavigation = {
        .url = pending ? url : QString(),
        .navigation = std::move(navigation),
        .isPrivate = isPrivate,
        .generation = generation,
    };
    s_loadsAskedByPerson.remove(-1);
    if (QCoreApplication* app = QCoreApplication::instance(); app && pending) {
        // Mini Ravel loads it at once; don't keep the source page around if it never does.
        QTimer::singleShot(10000, app, [generation]() {
            if (s_pendingPeekNavigation.generation == generation)
                s_pendingPeekNavigation.navigation = nullptr;
        });
    }
}

// A second internal link has its own tab-backed window. Only its view may
// consume the source page's navigation descriptor and user gesture.
void RavelWebViewItem::targetPendingPeekNavigation(int tabId)
{
    s_pendingPeekNavigation.tabId = tabId;
    if (s_loadsAskedByPerson.remove(-1))
        s_loadsAskedByPerson.insert(tabId);
}

RavelWebViewItem::LinkNavigation RavelWebViewItem::takePendingPeekNavigation(QString const& url) const
{
    if (m_tabId != s_pendingPeekNavigation.tabId)
        return nullptr;
    auto navigation = std::exchange(s_pendingPeekNavigation.navigation, nullptr);
    if (!navigation || s_pendingPeekNavigation.url != url
        || s_pendingPeekNavigation.isPrivate != isPageViewPrivate()) {
        return nullptr;
    }
    return navigation;
}

void RavelWebViewItem::releaseSettledLinkNavigationsSoon()
{
    if (!m_pageView || !m_pageView->holds_link_navigations())
        return;
    // Not from inside the engine's callback: this can destroy the client of a process that is gone.
    QTimer::singleShot(0, this, [this]() {
        if (m_pageView)
            m_pageView->release_settled_link_navigations();
    });
}

void RavelWebViewItem::setLoadProgress(qreal value)
{
    qreal const clamped = std::clamp(value, 0.0, 1.0);
    if (std::abs(m_loadProgress - clamped) < 0.0001)
        return;
    m_loadProgress = clamped;
    emit loadProgressChanged();
}

bool RavelWebViewItem::isNavigationOnHold() const
{
    // RAV-130: pages with the agents' logins also wait until those are unlocked.
    return ContentBlockerBridge::isStartupPolicyPending() || (m_privateSession && AgentSessionGate::isPending());
}

void RavelWebViewItem::setLoadHeldForLookup(bool held)
{
    if (m_loadHeldForLookup == held)
        return;
    bool const wasLoading = isLoading();
    m_loadHeldForLookup = held;
    if (isLoading() != wasLoading)
        emit isLoadingChanged();
}

void RavelWebViewItem::setStartupNavigationHeld(bool held)
{
    if (m_startupNavigationHeld == held)
        return;
    bool const wasLoading = isLoading();
    m_startupNavigationHeld = held;
    if (isLoading() != wasLoading)
        emit isLoadingChanged();
}

void RavelWebViewItem::dispatchInitialOrPendingNavigation()
{
    if (!m_pageView || isNavigationOnHold())
        return;

    m_hasDispatchedInitialNavigation = true;

    // RAV-48 smart resume: a tab Ravel unloaded comes back from what upstream kept for it (its
    // sessionStorage, mute state and back/forward history, with where the user was in each
    // entry), unless it is being sent somewhere else.
    auto pendingRestore = std::exchange(m_pendingRestore, nullptr);
    QString const restorePageUrl = std::exchange(m_pendingRestorePageUrl, QString());
    QString const restoreResumeUrl = std::exchange(m_pendingRestoreResumeUrl, QString());
    m_lastLoadRestoredKeptState = false;
    bool const restoreStillWanted = pendingRestore && m_pendingHtml.isEmpty() && m_pendingUrl.isEmpty()
        && (m_initialUrl.isEmpty()
            || DiscardSnapshot::normalizeOriginAndPath(m_initialUrl) == DiscardSnapshot::normalizeOriginAndPath(restorePageUrl));

    if (!m_pendingHtml.isEmpty()) {
        auto html = m_pendingHtml;
        m_pendingHtml.clear();
        m_pendingUrlFromAgent = false;
        loadHtml(html);
    } else if (!m_pendingUrl.isEmpty()) {
        auto url = m_pendingUrl;
        bool const fromAgent = std::exchange(m_pendingUrlFromAgent, false);
        m_pendingUrl.clear();
        loadUrlInternal(url, fromAgent);
    } else if (restoreStillWanted && m_pageView->discard_bridge().restore(*pendingRestore, restoreResumeUrl)) {
        m_pageView->has_committed_document = true;
        m_pendingNavigationUnverified = false;
        m_lastLoadRestoredKeptState = true;
        updateConnectionSecure();
        // Ravel's own mute setting is the tab's; upstream restored the page's earlier one.
        m_pageView->set_page_mute_state(m_isMuted ? Web::HTML::MuteState::Muted : Web::HTML::MuteState::Unmuted);
        setCanGoBack(m_pageView->can_navigate_back());
        setCanGoForward(m_pageView->can_navigate_forward());
    } else if (!m_initialUrl.isEmpty()) {
        loadUrl(m_initialUrl);
    } else if (!m_url.isEmpty()) {
        loadUrl(m_url);
    } else {
        setStartupNavigationHeld(false);
    }
}

void RavelWebViewItem::flushPendingStartupNavigation()
{
    if (!m_pageView || isNavigationOnHold())
        return;
    if (std::exchange(m_pendingStartupReload, false)) {
        if (m_pendingHtml.isEmpty() && m_pendingUrl.isEmpty() && !m_pendingRestore) {
            reload();
            return;
        }
    }
    if (!m_pendingHtml.isEmpty() || !m_pendingUrl.isEmpty() || m_pendingRestore
        || (!m_hasDispatchedInitialNavigation && (!m_initialUrl.isEmpty() || !m_url.isEmpty()))) {
        dispatchInitialOrPendingNavigation();
    } else {
        setStartupNavigationHeld(false);
    }
}

void RavelWebViewItem::setInitialUrl(QString const& url)
{
    if (m_initialUrl == url)
        return;
    m_initialUrl = url;
    emit initialUrlChanged();
    if (m_pageView && !m_initialUrl.isEmpty() && !m_hasDispatchedInitialNavigation)
        loadUrl(m_initialUrl);
}

void RavelWebViewItem::loadUrl(QString const& url)
{
    loadUrlInternal(url, /*fromAgent=*/false);
}

void RavelWebViewItem::loadUrlFromPerson(QString const& url)
{
    expectLoadAskedByPerson(m_tabId);
    loadUrl(url);
}

void RavelWebViewItem::expectLoadAskedByPerson(int tabId)
{
    s_loadsAskedByPerson.insert(tabId);
}

void RavelWebViewItem::loadUrlFromAgent(QString const& url)
{
    loadUrlInternal(url, /*fromAgent=*/true);
}

bool RavelWebViewItem::blockIfDisallowedAboutWebUi(QString const& serializedUrl)
{
    bool const hasCertWarning = m_pageView && m_pageView->certificate_warning().has_value();
    if (!is_blocked_about_webui_url(serializedUrl, hasCertWarning))
        return false;
    if (m_pageView)
        m_pageView->stop_loading();
    if (!m_blockingAboutWebUi) {
        m_blockingAboutWebUi = true;
        QPointer<RavelWebViewItem> safeThis(this);
        QTimer::singleShot(0, this, [safeThis]() {
            if (!safeThis)
                return;
            safeThis->m_blockingAboutWebUi = false;
            if (safeThis->m_pageView && safeThis->m_pageView->has_traversable()) {
                safeThis->m_pageView->load_from_browser_ui(
                    URL::about_blank(),
                    Web::Bindings::NavigationHistoryBehavior::Replace);
            }
        });
    }
    return true;
}

void RavelWebViewItem::invalidateConnectionSecure()
{
    m_pendingNavigationUnverified = true;
    bool const nextHasError = m_crashed;
    if (m_connectionSecure || m_hasTlsOrLoadError != nextHasError) {
        m_connectionSecure = false;
        m_hasTlsOrLoadError = nextHasError;
        emit connectionSecureChanged();
    }
}

void RavelWebViewItem::updateConnectionSecure()
{
    // UI-06: Default unverified (false). Never fall back to URL-only secure status when no
    // committed matching HTTPS document exists in a live, error-free page view.
    bool nextHasError = m_crashed;
    bool nextSecure = false;
    if (m_pageView && m_pageView->has_traversable()) {
        bool const errorPage = showsErrorPage(this);
        bool const certWarning = m_pageView->certificate_warning().has_value();
        nextHasError = nextHasError || errorPage || certWarning;
        if (!nextHasError && !m_pendingNavigationUnverified && m_pageView->has_committed_document
            && m_pageView->url().scheme() == "https"sv) {
            QString const displayedOrigin = canonical_origin_key(m_url);
            QString const committedOrigin = canonical_origin_key(qstring_from_ak_string(m_pageView->url().serialize()));
            nextSecure = !displayedOrigin.isEmpty() && displayedOrigin == committedOrigin;
        }
    }

    if (m_connectionSecure != nextSecure || m_hasTlsOrLoadError != nextHasError) {
        m_connectionSecure = nextSecure;
        m_hasTlsOrLoadError = nextHasError;
        emit connectionSecureChanged();
    }
}

#ifdef RAVEL_UNIT_TESTS
void RavelWebViewItem::setConnectionStateForTesting(QString const& url, bool hasCommittedHttps, bool hasErrorOrCertWarning)
{
    bool const urlChangedFlag = (m_url != url);
    m_pendingNavigationUnverified = !hasCommittedHttps;
    bool const nextHasError = m_crashed || hasErrorOrCertWarning;
    QString const origin = canonical_origin_key(url);
    bool const nextSecure = !nextHasError && hasCommittedHttps
        && !origin.isEmpty() && origin.startsWith(QStringLiteral("https://"));
    bool const secChanged = (m_connectionSecure != nextSecure || m_hasTlsOrLoadError != nextHasError);
    m_connectionSecure = nextSecure;
    m_hasTlsOrLoadError = nextHasError;
    if (urlChangedFlag) {
        m_url = url;
        emit urlChanged();
    }
    if (secChanged)
        emit connectionSecureChanged();
}
#endif

void RavelWebViewItem::loadUrlInternal(QString const& url, bool fromAgent)
{
    clearPeekLoadStartSwallow();
    auto const trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return;

    auto parsed = parse_user_url(trimmed);
    // Any Mini Ravel load uses up the waiting link, so a later load can't.
    auto linkNavigation = takePendingPeekNavigation(parsed.has_value() ? qstring_from_ak_string(parsed->serialize()) : QString());
    bool const askedByPerson = s_loadsAskedByPerson.remove(m_tabId);

    bool const hasCertWarning = m_pageView && m_pageView->certificate_warning().has_value();
    if (is_blocked_about_webui_url(trimmed, hasCertWarning)
        || (parsed.has_value()
            && is_blocked_about_webui_url(qstring_from_ak_string(parsed->serialize()), hasCertWarning))) {
        setStartupNavigationHeld(false);
        return;
    }

    if (!m_pageView || isNavigationOnHold()) {
        // This same load comes back here once the page view is ready.
        if (linkNavigation)
            s_pendingPeekNavigation.navigation = std::move(linkNavigation);
        if (askedByPerson)
            s_loadsAskedByPerson.insert(m_tabId);
        m_pendingUrl = trimmed;
        m_pendingHtml.clear();
        m_pendingUrlFromAgent = fromAgent;
        if (m_pageView && isNavigationOnHold())
            setStartupNavigationHeld(true);
        invalidateConnectionSecure();
        QString const prevUrl = m_url;
        if (m_url != trimmed) {
            m_url = trimmed;
            clearFaviconIfCrossSite(prevUrl, trimmed);
            emit urlChanged();
        } else {
            clearFaviconIfCrossSite(prevUrl, trimmed);
        }
        return;
    }

    if (!parsed.has_value()) {
        setStartupNavigationHeld(false);
        std::cerr << "ravel-shell: could not parse URL: " << trimmed.toStdString() << '\n';
        return;
    }

    if (!fromAgent && !isVisible() && !m_pipHosted && needsBeforeUnloadCheck()) {
        // Upstream LibWeb skips beforeunload prompts whenever VisibilityState is Hidden and
        // navigates silently. Refuse hidden non-agent navigations on a dirty page rather than
        // discarding unsaved work without asking.
        return;
    }

    if (!fromAgent)
        emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (!m_pageView)
        return;
    if (fromAgent) {
        m_autoAcceptAgentNavigationBeforeUnload = true;
        m_agentNavBeforeUnloadTimer.start();
    } else {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
    }
    auto const normalized = qstring_from_ak_string(parsed->serialize());
    invalidateConnectionSecure();
    QString const prevUrl = m_url;
    if (m_url != normalized) {
        m_url = normalized;
        clearFaviconIfCrossSite(prevUrl, normalized);
        emit urlChanged();
    } else {
        clearFaviconIfCrossSite(prevUrl, normalized);
    }
    if (linkNavigation && !fromAgent) {
        m_pageView->drop_held_load();
        m_pageView->load_link(std::move(linkNavigation));
        return;
    }
    if (askedByPerson && !fromAgent && m_pageView->failed_before(*parsed)) {
        m_pageView->load_after_fresh_lookup(*parsed, [this, target = *parsed]() {
            m_pageView->load_from_browser_ui(target);
        });
        return;
    }
    m_pageView->drop_held_load();
    m_pageView->load_from_browser_ui(*parsed);
}

void RavelWebViewItem::loadHtml(QString const& html)
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    invalidateConnectionSecure();
    if (!m_faviconSource.isEmpty()) {
        m_faviconSource.clear();
        m_faviconUrl.clear();
        emit faviconSourceChanged();
    }

    if (!m_pageView || isNavigationOnHold()) {
        m_pendingHtml = html;
        m_pendingUrl.clear();
        m_pendingUrlFromAgent = false;
        if (m_pageView && isNavigationOnHold())
            setStartupNavigationHeld(true);
        return;
    }

    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (!m_pageView)
        return;
    m_autoAcceptAgentNavigationBeforeUnload = false;
    m_agentNavBeforeUnloadTimer.stop();
    m_pageView->drop_held_load();
    auto const utf8 = ak_byte_string_from_qstring(html);
    m_pageView->load_html(utf8.view());
}

void RavelWebViewItem::goBack()
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    if (!m_pageView || !m_canGoBack)
        return;
    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (m_pageView) {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        m_pageView->drop_held_load();
        m_pageView->traverse_the_history_by_delta(-1);
    }
}

void RavelWebViewItem::goForward()
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    if (!m_pageView || !m_canGoForward)
        return;
    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (m_pageView) {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        m_pageView->drop_held_load();
        m_pageView->traverse_the_history_by_delta(1);
    }
}

void RavelWebViewItem::reload()
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    if (!m_pageView)
        return;
    if (isNavigationOnHold()) {
        m_pendingStartupReload = true;
        setStartupNavigationHeld(true);
        return;
    }
    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (m_pageView) {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        if (m_pageView->shows_unreachable_page()) {
            m_pageView->load_after_fresh_lookup(m_pageView->url(), [this]() { m_pageView->reload(); });
            return;
        }
        m_pageView->drop_held_load();
        m_pageView->reload();
    }
}

void RavelWebViewItem::stopLoading()
{
    if (!m_pageView || m_pageView->drop_held_load())
        return;
    m_pageView->note_load_abandoned();
    m_pageView->stop_loading();
}

void RavelWebViewItem::setPendingUrlForNavigationRaceTesting(QString const& pendingUrl)
{
    m_url = pendingUrl;
}

void RavelWebViewItem::setCanGoBack(bool value)
{
    if (m_canGoBack == value)
        return;
    m_canGoBack = value;
    emit canGoBackChanged();
}

void RavelWebViewItem::setCanGoForward(bool value)
{
    if (m_canGoForward == value)
        return;
    m_canGoForward = value;
    emit canGoForwardChanged();
}

} // namespace Ravel
