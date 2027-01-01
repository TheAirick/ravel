#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "RavelWebApplication.h"
#include "RavelWebViewItemInternal.h"
#include "StringUtils.h"
#include "config/RavelConfig.h"
#include "engine/PrivateSessionOwner.h"
#include "model/UrlDisplayParts.h"

#include <LibWebCommon/ContentSecurityPolicy/Directives/NavigationType.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebCommon/HTML/UserNavigationInvolvement.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalNavigation.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/NavigationLoader.h>
#include <LibWebView/ViewImplementation.h>

#include <QCoreApplication>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <unordered_map>

namespace Ravel {

// Where a clicked link opens: this tab, a new tab, or Mini Ravel.

using namespace RavelWebViewItemInternal;

namespace {

RavelWebViewItem::CrossSiteLinkInterceptCallback s_crossSiteLinkInterceptCallback;

struct InspectedNavigation {
    Utf16String navigationId;
    QString targetUrl;
    bool userActivation { false };
    bool isFormSubmission { false };
    bool hasDocumentResource { false };
    // The same navigation, to make again in another view.
    Optional<Web::HTML::PreparedNavigationDescriptor> retry;
};

std::optional<InspectedNavigation> inspectUncommittedNavigation(WebView::CanonicalTraversable& traversable)
{
    auto nav = traversable.uncommitted_navigation();
    if (!nav || nav->started_in_browser_ui == WebView::StartedInBrowserUI::Yes)
        return std::nullopt;

    bool inspectable = false;
    auto userInvolvement = Web::HTML::UserNavigationInvolvement::None;
    auto cspNavType = Web::ContentSecurityPolicy::Directives::NavigationType::Other;
    bool hasDocumentResource = false;

    nav->state.visit(
        [&](WebView::CanonicalNavigation::CheckingIfUnloadingIsCanceled const& s) {
            inspectable = true;
            userInvolvement = s.start_request.user_involvement;
            cspNavType = s.start_request.csp_navigation_type;
            hasDocumentResource = !s.start_request.document_resource.has<Empty>();
        },
        [&](WebView::CanonicalNavigation::WaitingForWorker const& s) {
            inspectable = true;
            userInvolvement = s.start_request.user_involvement;
            cspNavType = s.start_request.csp_navigation_type;
            hasDocumentResource = !s.start_request.document_resource.has<Empty>();
        },
        [&](WebView::CanonicalNavigation::Populating const& s) {
            inspectable = true;
            auto const& req = s.loader->request();
            userInvolvement = req.user_involvement;
            cspNavType = req.csp_navigation_type;
            hasDocumentResource = !req.history_entry.document_state.resource.has<Empty>();
        },
        [&](WebView::CanonicalNavigation::EvaluatingJavaScriptURL const&) {},
        [&](WebView::CanonicalNavigation::Finalizing const&) {});

    if (!inspectable)
        return std::nullopt;

    return InspectedNavigation {
        .navigationId = nav->navigation_id,
        .targetUrl = qstring_from_ak_string(nav->url.serialize()),
        .userActivation = (userInvolvement == Web::HTML::UserNavigationInvolvement::Activation),
        .isFormSubmission = (cspNavType == Web::ContentSecurityPolicy::Directives::NavigationType::FormSubmission),
        .hasDocumentResource = hasDocumentResource,
        .retry = nav->retry,
    };
}

struct StagingNewTabView {
    OwnPtr<RavelPageView> view;
    u64 navigationListenerId { 0 };
    QPointer<QTimer> fallbackTimer;
    QString sourceUrl;
    QString sourceSpaceId;
    QPointer<RavelWebViewItem> sourceView;
    bool hadSourceView { false };
    quint64 sourceNavigationGeneration { 0 };
    std::shared_ptr<std::atomic<quint64>> stagingGenTracker { std::make_shared<std::atomic<quint64>>(0) };
    bool isPrivate { false };
    bool routeSameSiteToPeek { false };
    bool forceBoundaryFallbackToPeek { false };
    bool hasOpener { false };
    bool createdFromUserGesture { false };
    bool decided { false };
    RavelWebViewItem::LinkNavigation linkNavigation;
    std::optional<PendingAdoptedExternalUrlRequest> deferredExternalUrl;
    std::function<void(QString const& targetUrl, RavelWebViewItem::LinkNavigation navigation)> onRouteToPeek;
    std::function<void()> onPromoteToTab;
};

quint64 s_nextStagingNewTabId = 0;

std::unordered_map<quint64, std::unique_ptr<StagingNewTabView>>& stagingNewTabViews()
{
    static std::unordered_map<quint64, std::unique_ptr<StagingNewTabView>> s_views;
    return s_views;
}

void clearStagingEntryCallbacks(StagingNewTabView& entry)
{
    if (entry.fallbackTimer) {
        entry.fallbackTimer->stop();
        entry.fallbackTimer->deleteLater();
        entry.fallbackTimer.clear();
    }
    if (entry.view) {
        if (entry.navigationListenerId != 0) {
            entry.view->remove_navigation_listener(entry.navigationListenerId);
            entry.navigationListenerId = 0;
        }
        clearAllPageViewCallbacks(*entry.view);
        entry.view->detach_owner();
    }
}

void invalidateStagingDeferredExternalUrl(StagingNewTabView& entry)
{
    if (entry.stagingGenTracker)
        entry.stagingGenTracker->fetch_add(1);
    if (entry.deferredExternalUrl.has_value()) {
        auto pending = std::exchange(entry.deferredExternalUrl, std::nullopt);
        if (pending->onComplete)
            pending->onComplete(false);
    }
}

void releaseStagingNewTabEntry(std::unique_ptr<StagingNewTabView> entry)
{
    if (!entry)
        return;
    invalidateStagingDeferredExternalUrl(*entry);
    clearStagingEntryCallbacks(*entry);
    entry->view.clear();
}

void scheduleDropStagingView(quint64 id)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) {
        auto node = stagingNewTabViews().extract(id);
        if (!node.empty())
            releaseStagingNewTabEntry(std::move(node.mapped()));
        return;
    }
    QTimer::singleShot(0, app, [id]() {
        auto node = stagingNewTabViews().extract(id);
        if (!node.empty())
            releaseStagingNewTabEntry(std::move(node.mapped()));
    });
}

void schedulePromoteStagingView(quint64 id)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (!app)
        return;
    QTimer::singleShot(0, app, [id]() {
        auto node = stagingNewTabViews().extract(id);
        if (node.empty() || !node.mapped())
            return;
        auto entry = std::move(node.mapped());
        auto promoteCb = std::move(entry->onPromoteToTab);
        entry->onRouteToPeek = nullptr;
        clearStagingEntryCallbacks(*entry);
        if (entry->view) {
            // Re-validate opener and staged-document generation before handing a queued
            // external-URL request to adoption.
            if (entry->deferredExternalUrl.has_value()) {
                auto const& def = *entry->deferredExternalUrl;
                bool const genOk = entry->stagingGenTracker
                    && entry->stagingGenTracker->load() == def.expectedStagingGen;
                bool const openerOk = !entry->hadSourceView
                    || (entry->sourceView != nullptr
                        && !entry->sourceView->crashed()
                        && entry->sourceView->navigationGeneration() == entry->sourceNavigationGeneration
                        && entry->sourceView->workspaceId().trimmed() == entry->sourceSpaceId
                        && entry->sourceView->isPageViewPrivate() == entry->isPrivate);
                if (!genOk || !openerOk)
                    invalidateStagingDeferredExternalUrl(*entry);
            }
            s_pendingAdoptedPageView = move(entry->view);
            s_pendingAdoptedIsPrivate = entry->isPrivate;
            s_pendingAdoptedSpaceId = entry->sourceSpaceId;
            if (entry->deferredExternalUrl.has_value())
                s_pendingAdoptedExternalUrl = std::exchange(entry->deferredExternalUrl, std::nullopt);
        }
        if (promoteCb)
            promoteCb();
        if (s_pendingAdoptedExternalUrl.has_value()) {
            auto unconsumed = std::exchange(s_pendingAdoptedExternalUrl, std::nullopt);
            if (unconsumed->onComplete)
                unconsumed->onComplete(false);
        }
        if (s_pendingAdoptedPageView) {
            s_pendingAdoptedPageView.clear();
            s_pendingAdoptedIsPrivate.reset();
            s_pendingAdoptedSpaceId.reset();
        } else {
            s_pendingAdoptedSpaceId.reset();
        }
    });
}

void scheduleRouteStagingView(quint64 id, QString const& targetUrl)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (!app)
        return;
    QTimer::singleShot(0, app, [id, targetUrl]() {
        auto node = stagingNewTabViews().extract(id);
        if (node.empty() || !node.mapped())
            return;
        auto entry = std::move(node.mapped());
        auto routeCb = std::move(entry->onRouteToPeek);
        auto navigation = std::move(entry->linkNavigation);
        entry->onPromoteToTab = nullptr;
        releaseStagingNewTabEntry(std::move(entry));
        if (routeCb)
            routeCb(targetUrl, std::move(navigation));
    });
}

void decideStagingNewTabView(quint64 id)
{
    auto& map = stagingNewTabViews();
    auto it = map.find(id);
    if (it == map.end() || !it->second || it->second->decided)
        return;
    auto& entry = *it->second;
    if (!entry.view || !entry.view->has_traversable())
        return;
    auto inspected = inspectUncommittedNavigation(entry.view->traversable());
    if (!inspected.has_value())
        return;

    // FIX-04 (L4-02 / DIFF-02 / PREFIX-04 / UI-03): Block disallowed about:* WebUI, resource://,
    // ravel://, and cross-scheme file:// navigations inside StagingNewTabView before any promotion.
    if (is_blocked_page_initiated_url(inspected->targetUrl, entry.sourceUrl)) {
        entry.decided = true;
        if (entry.fallbackTimer)
            entry.fallbackTimer->stop();
        entry.view->traversable().did_cancel_navigation(inspected->navigationId);
        scheduleDropStagingView(id);
        return;
    }

    // Decide on the wrapper hop itself so link wrappers (e.g. google.com/url?q=...) never load
    // the destination twice, and ordinary same-site links (e.g. sign-in/SSO 302s) promote cleanly.
    QString const unwrapped = RavelConfig::unwrapCrossSiteRedirectWrapper(entry.sourceUrl, inspected->targetUrl);
    QString const effectiveUrl = unwrapped.isEmpty() ? inspected->targetUrl : unwrapped;
    if (is_blocked_page_initiated_url(effectiveUrl, entry.sourceUrl)) {
        entry.decided = true;
        if (entry.fallbackTimer)
            entry.fallbackTimer->stop();
        entry.view->traversable().did_cancel_navigation(inspected->navigationId);
        scheduleDropStagingView(id);
        return;
    }
    QString const lowerTarget = strip_ascii_tab_or_newline(effectiveUrl.trimmed()).trimmed().toLower();
    if (lowerTarget.isEmpty()
        || lowerTarget == QStringLiteral("about:blank")
        || lowerTarget.startsWith(QStringLiteral("about:blank#"))
        || lowerTarget.startsWith(QStringLiteral("about:blank?"))) {
        return;
    }

    entry.decided = true;
    if (entry.fallbackTimer)
        entry.fallbackTimer->stop();

    if (RavelConfig::registrableDomainForUrl(effectiveUrl).isEmpty()
        || inspected->isFormSubmission
        || inspected->hasDocumentResource) {
        schedulePromoteStagingView(id);
        return;
    }

    bool const isCrossSite = RavelConfig::isCrossSiteWebNavigation(entry.sourceUrl, effectiveUrl);
    // RAV-113: Protect sign-in / OAuth / SSO flows (unless forced by no-shared-Space sandbox boundary):
    // - Unnamed opener window navigating to an auth/OAuth URL stays a normal tab so window.opener works.
    // - Same-site Sign-In/SSO target=_blank links (e.g. /sso-start -> 302 IdP) stay in a normal tab.
    bool const openerStillAttached = entry.hasOpener
        && entry.view->traversable().active_browsing_context().opener_browsing_context() != nullptr;
    bool const looksAuth = RavelConfig::isLikelyAuthOrOAuthUrl(inspected->targetUrl)
        || (!unwrapped.isEmpty() && RavelConfig::isLikelyAuthOrOAuthUrl(effectiveUrl));
    if (!entry.forceBoundaryFallbackToPeek && looksAuth && (openerStillAttached || !isCrossSite)) {
        schedulePromoteStagingView(id);
        return;
    }

    bool const hasGesture = inspected->userActivation || entry.createdFromUserGesture;
    bool const shouldRoute = entry.forceBoundaryFallbackToPeek
        || (hasGesture && (isCrossSite || entry.routeSameSiteToPeek));

    if (shouldRoute) {
        if (inspected->retry.has_value())
            entry.linkNavigation = RavelWebViewItem::makeLinkNavigation(inspected->retry.release_value());
        entry.view->traversable().did_cancel_navigation(inspected->navigationId);
        scheduleRouteStagingView(id, effectiveUrl);
    } else {
        schedulePromoteStagingView(id);
    }
}

}

String RavelWebViewItem::createStagingPageViewForNewTab(
    WebView::CanonicalTraversable& traversable,
    QString const& sourceUrl,
    QString const& sourceSpaceId,
    RavelWebViewItem* sourceView,
    bool isPrivate,
    bool routeSameSiteToPeek,
    bool forceBoundaryFallbackToPeek,
    bool hasOpener,
    bool createdFromUserGesture,
    std::function<void(QString const& targetUrl, LinkNavigation navigation)> onRouteToPeek,
    std::function<void()> onPromoteToTab)
{
    if (!WebView::Application::is_initialized())
        return {};
    auto* cfg = RavelConfig::instance();
    bool const darkMode = cfg ? cfg->darkMode() : true;
    QColor const accentColor = cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));
    auto theme_or_error = RavelWebApplication::load_system_theme(darkMode, accentColor);
    if (theme_or_error.is_error())
        return {};

    auto const owner = isPrivate ? PrivateSessionOwner::claim(sourceSpaceId) : nullptr;
    if (isPrivate && (!owner || !sourceView || !sourceView->pageViewPtr() || &sourceView->pageViewPtr()->session() != owner.ptr()))
        return {};
    auto view_or_error = RavelPageView::try_create(
        /*owner=*/nullptr,
        theme_or_error.release_value(),
        Gfx::IntSize(1280, 720),
        1.0,
        isPrivate ? WebView::IsPrivate::Yes : WebView::IsPrivate::No,
        /*prefer_cpu_memory=*/true,
        Web::HTML::VisibilityState::Hidden,
        traversable);
    if (view_or_error.is_error())
        return {};

    quint64 const id = ++s_nextStagingNewTabId;
    auto entry = std::make_unique<StagingNewTabView>();
    entry->view = view_or_error.release_value();
    // Before promotion there is no TabEntry for this page. Apply the opener's
    // network policy until the destination tab has installed its own callback.
    entry->view->on_allow_network_request = [source = QPointer(sourceView), hadSource = sourceView != nullptr, binding = std::make_shared<int>()](URL::URL const& url, ByteString const& type, Function<void(bool)> decide) {
        auto const* page = source ? source->pageViewPtr() : nullptr;
        if (!page || !page->on_allow_network_request)
            return decide(!hadSource);
        page->on_allow_network_request(url, type, [weak = std::weak_ptr(binding), decide = std::move(decide)](bool allowed) {
            decide(allowed && !weak.expired());
        });
    };
    if (createdFromUserGesture)
        entry->view->allow_next_external_url_from_user_gesture();
    entry->sourceUrl = sourceUrl;
    entry->sourceSpaceId = sourceSpaceId.trimmed();
    entry->sourceView = sourceView;
    entry->hadSourceView = (sourceView != nullptr);
    entry->sourceNavigationGeneration = sourceView ? sourceView->navigationGeneration() : 0;
    entry->isPrivate = isPrivate;
    entry->routeSameSiteToPeek = routeSameSiteToPeek;
    entry->forceBoundaryFallbackToPeek = forceBoundaryFallbackToPeek;
    entry->hasOpener = hasOpener;
    entry->createdFromUserGesture = createdFromUserGesture;
    entry->onRouteToPeek = std::move(onRouteToPeek);
    entry->onPromoteToTab = std::move(onPromoteToTab);
    String const handle = entry->view->handle();

    if (QCoreApplication* app = QCoreApplication::instance()) {
        auto* timer = new QTimer(app);
        timer->setSingleShot(true);
        QObject::connect(timer, &QTimer::timeout, app, [id]() {
            auto& map = stagingNewTabViews();
            auto it = map.find(id);
            if (it == map.end() || !it->second || it->second->decided)
                return;
            auto& entry = *it->second;
            entry.decided = true;
            // FIX-04 (L4-58): Drop staged views whose uncommitted or current URL is a blocked
            // WebUI/resource scheme or which never left about:blank without an opener.
            if (entry.view && entry.view->has_traversable()) {
                QString const curUrl = qstring_from_ak_string(entry.view->url().serialize());
                if (is_blocked_page_initiated_url(curUrl, entry.sourceUrl)) {
                    scheduleDropStagingView(id);
                    return;
                }
                bool const openerAlive = entry.hasOpener
                    && entry.view->traversable().active_browsing_context().opener_browsing_context() != nullptr;
                QString const lowerCur = curUrl.trimmed().toLower();
                if (!openerAlive && !entry.deferredExternalUrl.has_value()
                    && (lowerCur.isEmpty() || lowerCur == QStringLiteral("about:blank"))) {
                    scheduleDropStagingView(id);
                    return;
                }
            }
            schedulePromoteStagingView(id);
        });
        entry->fallbackTimer = timer;
        timer->start(750);
    }

    RavelPageView* rawView = entry->view.ptr();
    auto handleStagingNavigationChange = [id]() {
        auto& map = stagingNewTabViews();
        auto it = map.find(id);
        if (it != map.end() && it->second)
            invalidateStagingDeferredExternalUrl(*it->second);
        decideStagingNewTabView(id);
    };
    entry->navigationListenerId = rawView->add_navigation_listener({
        .on_load_start = [handleStagingNavigationChange](URL::URL const&) { handleStagingNavigationChange(); },
        .on_load_finish = [](URL::URL const&) {},
    });
    rawView->on_load_start = [handleStagingNavigationChange]() { handleStagingNavigationChange(); };
    rawView->on_loading_state_change = [id](bool loading) {
        if (loading)
            decideStagingNewTabView(id);
    };
    rawView->on_request_external_url_confirmation = [id](
                                                      URL::URL const& url,
                                                      URL::Origin const& initiator_origin,
                                                      WebView::ExternalURLHandler const& handler,
                                                      Function<void(bool)> on_complete) {
        auto& map = stagingNewTabViews();
        auto it = map.find(id);
        if (it == map.end() || !it->second) {
            if (on_complete)
                on_complete(false);
            return;
        }
        auto& entry = *it->second;
        if (entry.hadSourceView
            && (!entry.sourceView
                || entry.sourceView->crashed()
                || entry.sourceView->navigationGeneration() != entry.sourceNavigationGeneration
                || entry.sourceView->workspaceId().trimmed() != entry.sourceSpaceId
                || entry.sourceView->isPageViewPrivate() != entry.isPrivate)) {
            if (on_complete)
                on_complete(false);
            return;
        }
        if (entry.deferredExternalUrl.has_value()) {
            auto prev = std::exchange(entry.deferredExternalUrl, std::nullopt);
            if (prev->onComplete)
                prev->onComplete(false);
        }
        quint64 const stagedGen = entry.stagingGenTracker ? entry.stagingGenTracker->load() : 0;
        entry.deferredExternalUrl = PendingAdoptedExternalUrlRequest {
            .url = url,
            .initiatorOrigin = initiator_origin,
            .handler = NonnullRefPtr<WebView::ExternalURLHandler>(const_cast<WebView::ExternalURLHandler&>(handler)),
            .onComplete = move(on_complete),
            .sourceSpaceId = entry.sourceSpaceId,
            .isPrivate = entry.isPrivate,
            .sourceView = entry.sourceView,
            .hadSourceView = entry.hadSourceView,
            .sourceNavigationGeneration = entry.sourceNavigationGeneration,
            .stagingGenTracker = entry.stagingGenTracker,
            .expectedStagingGen = stagedGen,
        };
        if (!entry.decided) {
            entry.decided = true;
            if (entry.fallbackTimer)
                entry.fallbackTimer->stop();
            schedulePromoteStagingView(id);
        }
    };
    rawView->on_close = [id]() {
        auto& map = stagingNewTabViews();
        auto it = map.find(id);
        if (it == map.end() || !it->second)
            return;
        invalidateStagingDeferredExternalUrl(*it->second);
        if (it->second->decided)
            return;
        it->second->decided = true;
        scheduleDropStagingView(id);
    };
    rawView->on_web_content_crashed = [id](WebView::ViewImplementation::WebContentCrashReason) {
        auto& map = stagingNewTabViews();
        auto it = map.find(id);
        if (it == map.end() || !it->second)
            return;
        invalidateStagingDeferredExternalUrl(*it->second);
        if (it->second->decided)
            return;
        it->second->decided = true;
        scheduleDropStagingView(id);
    };

    stagingNewTabViews().emplace(id, std::move(entry));
    return handle;
}

void RavelWebViewItem::clearStagingNewTabViews()
{
    s_pendingPeekNavigation.navigation = nullptr;
    if (s_pendingAdoptedExternalUrl.has_value()) {
        auto pending = std::exchange(s_pendingAdoptedExternalUrl, std::nullopt);
        if (pending->onComplete)
            pending->onComplete(false);
    }
    if (s_pendingAdoptedPageView) {
        s_pendingAdoptedPageView.clear();
        s_pendingAdoptedIsPrivate.reset();
        s_pendingAdoptedSpaceId.reset();
    } else {
        s_pendingAdoptedSpaceId.reset();
    }
    auto& map = stagingNewTabViews();
    while (!map.empty()) {
        auto node = map.extract(map.begin());
        releaseStagingNewTabEntry(std::move(node.mapped()));
    }
}

void RavelWebViewItem::setCrossSiteLinkInterceptCallback(CrossSiteLinkInterceptCallback callback)
{
    s_crossSiteLinkInterceptCallback = std::move(callback);
}

// RAV-357: a site can open a middle-clicked link itself with window.open, which always asks for a tab in front, and
// can take its time over it. Which click an opened link belongs to has to be worked out here:
// - While the page is answering a click, what it opens is that click's, whatever was pressed since.
// - Otherwise a script opens it late. It belongs to a click the page answered lately on a link, a middle-click first, or
//   to a middle-click anywhere when nothing else was pressed since (a page can make a link of anything).
// A click that waits for its answer may only be waiting for such a script to finish. So a late click on a link goes before
// one whose press is unanswered (sites open links at the release) and before a left-click that isn't on a link.
static constexpr qint64 kLateLinkMs = 1500;
static constexpr qint64 kLinkGestureMs = 2000;
static constexpr qint64 kPageAnswerMs = 30000; // as long as the engine lets a click wait for a busy page

bool RavelWebViewItem::pageStillAnswers(PageClick const& click) const
{
    return click.press > m_pageClickInputsAnswered || click.release > m_pageClickInputsAnswered;
}

void RavelWebViewItem::noteOtherPageInput()
{
    for (auto& click : m_pageClicks)
        click.otherInputSince = true;
}

void RavelWebViewItem::notePagePress(Web::UIEvents::MouseButton button, Qt::KeyboardModifiers modifiers)
{
    bool const plain = modifiers == Qt::NoModifier;
    if (!plain || button != Web::UIEvents::MouseButton::Middle)
        noteOtherPageInput();
    m_pageClicks.removeIf([this](PageClick const& click) {
        bool const waiting = click.release == 0 || pageStillAnswers(click);
        return click.age.elapsed() > (waiting ? kPageAnswerMs : kLateLinkMs);
    });
    PageClick click;
    click.button = button;
    click.plain = plain;
    click.press = ++m_pageClickInputs;
    click.age.start();
    if (button == Web::UIEvents::MouseButton::Primary || button == Web::UIEvents::MouseButton::Middle) {
        m_lastPopupInput = click.press;
        m_lastPopupGesture.start();
        click.popupGesture = m_lastPopupGesture;
    } else {
        clearPopupGestures();
    }
    m_pageClicks.append(click);
}

void RavelWebViewItem::notePageRelease(Web::UIEvents::MouseButton button, Qt::KeyboardModifiers modifiers)
{
    for (auto& click : m_pageClicks) {
        if (click.button != button || click.release != 0)
            continue;
        click.release = ++m_pageClickInputs;
        click.plain &= modifiers == Qt::NoModifier;
        click.age.start();
        click.linkGesture = m_lastLinkGestureTimer;
        return;
    }
}

void RavelWebViewItem::notePageAnswered(Web::UIEvents::MouseButton button, bool release)
{
    auto const it = std::find_if(m_pageClicks.begin(), m_pageClicks.end(), [&](PageClick const& click) {
        bool const pressAnswered = click.press <= m_pageClickInputsAnswered;
        return click.button == button && pageStillAnswers(click) && pressAnswered == release;
    });
    if (it == m_pageClicks.end())
        return;
    // All input before this has been answered too.
    m_pageClickInputsAnswered = release ? it->release : it->press;
    // The page says what the pointer is on once it draws again, which can be after it answered the press.
    it->onLink |= !m_hoveredUrl.isEmpty();
    if (release)
        it->age.start();
    m_pageClicks.removeIf([this](PageClick const& click) {
        if (click.release == 0 || pageStillAnswers(click))
            return false;
        bool const opensLinks = click.isPlain(Web::UIEvents::MouseButton::Middle)
            || (click.onLink && (click.button == Web::UIEvents::MouseButton::Primary || click.button == Web::UIEvents::MouseButton::Middle));
        return click.opened || !opensLinks;
    });
}

// The press was taken away from the page: no click comes of it, only what the page does at the press itself.
void RavelWebViewItem::dropPressedPageClicks()
{
    clearPopupGestures();
    for (auto& click : m_pageClicks) {
        if (click.release != 0)
            continue;
        click.release = click.press;
        click.opened = true;
    }
    m_pageClicks.removeIf([this](PageClick const& click) { return click.opened && !pageStillAnswers(click); });
}

// Another page has come: what the last one answered opens nothing any more.
void RavelWebViewItem::dropAnsweredPageClicks()
{
    clearPopupGestures();
    m_pageClicks.removeIf([this](PageClick const& click) { return click.release != 0 && !pageStillAnswers(click); });
}

QList<RavelWebViewItem::PageClick>::iterator RavelWebViewItem::clickForLink()
{
    using Web::UIEvents::MouseButton;
    auto const none = m_pageClicks.end();
    auto const findLate = [&](auto const& matches) {
        return std::find_if(m_pageClicks.begin(), none, [&](PageClick const& click) {
            return !pageStillAnswers(click) && !click.opened && click.age.elapsed() <= kLateLinkMs && matches(click);
        });
    };
    auto found = std::find_if(m_pageClicks.begin(), none, [this](PageClick const& click) {
        return pageStillAnswers(click) && click.age.elapsed() <= kPageAnswerMs;
    });
    bool const waiting = found != none;
    bool const atPress = waiting && found->press > m_pageClickInputsAnswered;
    if (!waiting || atPress || (!found->onLink && found->button != MouseButton::Middle)) {
        auto late = findLate([](PageClick const& click) { return click.onLink && click.isPlain(MouseButton::Middle); });
        if (late == none)
            late = findLate([](PageClick const& click) { return click.onLink; });
        if (late == none && !waiting)
            late = findLate([](PageClick const& click) { return click.isPlain(MouseButton::Middle) && !click.otherInputSince; });
        if (late != none)
            found = late;
    }
    return found;
}

void RavelWebViewItem::clearPopupGestures()
{
    m_consumedPopupInput = m_pageClickInputs;
    m_lastPopupGesture.invalidate();
}

bool RavelWebViewItem::takePopupGesture()
{
    if (m_lastPopupInput <= m_consumedPopupInput)
        return false;

    // A busy page can still be answering an earlier click. Match it the same way as
    // routing, without taking its modifiers. Once the page has answered the latest
    // press, older unused clicks cannot be saved up for a burst.
    auto input = m_lastPopupInput;
    auto gesture = m_lastPopupGesture;
    if (!m_pageClicks.isEmpty() && m_pageClicks.last().press == input && input > m_pageClickInputsAnswered) {
        auto const click = clickForLink();
        if (click != m_pageClicks.end()) {
            if (click->press <= m_consumedPopupInput)
                return false;
            input = click->press;
            gesture = click->popupGesture;
        }
    }
    m_consumedPopupInput = input;
    return gesture.isValid() && gesture.elapsed() <= kLinkGestureMs && !recentAutomationInput();
}

RavelWebViewItem::LinkClick RavelWebViewItem::takeClickForLink()
{
    using Web::UIEvents::MouseButton;
    auto found = clickForLink();
    if (found == m_pageClicks.end())
        return LinkClick::Other;

    auto result = LinkClick::Other;
    if (found->isPlain(MouseButton::Middle))
        result = LinkClick::PlainMiddle;
    else if (found->isPlain(MouseButton::Primary) && found->linkGesture.isValid() && found->linkGesture.elapsed() <= kLinkGestureMs)
        result = LinkClick::PlainLeft;
    // Still at the press: an earlier key can be what opens this, so the click keeps its own link until it ends.
    if (found->press > m_pageClickInputsAnswered)
        found->opened = true;
    else
        m_pageClicks.erase(found);
    return recentAutomationInput() ? LinkClick::Other : result;
}

bool RavelWebViewItem::recentClickHadCtrlOrMiddleModifier() const
{
    if (!m_lastMouseEventTimer.isValid() || m_lastMouseEventTimer.elapsed() > 1500)
        return false;
    return (m_lastMouseModifiers & (Qt::ControlModifier | Qt::ShiftModifier))
        || m_lastMouseButton == Qt::MiddleButton;
}

bool RavelWebViewItem::recentUserGestureForLinkRouting() const
{
    return m_lastLinkGestureTimer.isValid()
        && m_lastLinkGestureTimer.elapsed() <= kLinkGestureMs
        && !recentAutomationInput();
}

void RavelWebViewItem::consumeRecentUserGestureForLinkRouting()
{
    m_lastLinkGestureTimer.invalidate();
}

bool RavelWebViewItem::recentAutomationInput() const
{
    return m_lastAutomationKeyTimer.isValid() && m_lastAutomationKeyTimer.elapsed() <= 2000;
}

void RavelWebViewItem::clearPeekLoadStartSwallow()
{
    m_swallowViewLoadStartAfterPeekIntercept = false;
    m_swallowListenerLoadStartAfterPeekIntercept = false;
    ++m_peekInterceptSwallowGen;
}

bool RavelWebViewItem::maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource source)
{
    if (!m_pageView || !m_pageView->has_traversable() || m_tabId < 0
        || !s_crossSiteLinkInterceptCallback || m_interceptingNavigationForPeek
        || recentAutomationInput()) {
        return false;
    }
    auto inspected = inspectUncommittedNavigation(m_pageView->traversable());
    if (!inspected.has_value())
        return false;
    if (!inspected->userActivation || inspected->isFormSubmission || inspected->hasDocumentResource)
        return false;
    if (recentClickHadCtrlOrMiddleModifier())
        return false;

    // Decide on the wrapper hop itself so link wrappers (e.g. google.com/url?q=...) open the
    // destination once without fetching the wrapper or reloading the source tab, while plain
    // same-site links (e.g. sign-in/SSO 302s) stay in the tab.
    QString const unwrapped = RavelConfig::unwrapCrossSiteRedirectWrapper(m_url, inspected->targetUrl);
    QString const effectiveUrl = unwrapped.isEmpty() ? inspected->targetUrl : unwrapped;
    if (RavelConfig::registrableDomainForUrl(effectiveUrl).isEmpty())
        return false;

    auto navigation = inspected->retry.has_value() ? makeLinkNavigation(inspected->retry.release_value()) : nullptr;
    if (!s_crossSiteLinkInterceptCallback(m_tabId, effectiveUrl, std::move(navigation)))
        return false;

    // This activation already opened its destination in Mini Ravel.
    takePopupGesture();
    auto const navigationId = inspected->navigationId;
    struct Guard {
        bool& flag;
        explicit Guard(bool& f)
            : flag(f)
        {
            flag = true;
        }
        ~Guard() { flag = false; }
    } guard(m_interceptingNavigationForPeek);
    m_pageView->traversable().did_cancel_navigation(navigationId);
    if (source == PeekInterceptSource::LoadingState) {
        m_swallowViewLoadStartAfterPeekIntercept = true;
        m_swallowListenerLoadStartAfterPeekIntercept = true;
    } else if (source == PeekInterceptSource::ListenerLoadStart) {
        m_swallowViewLoadStartAfterPeekIntercept = true;
    } else if (source == PeekInterceptSource::ViewLoadStart) {
        m_swallowListenerLoadStartAfterPeekIntercept = true;
    }
    quint64 const swallowGen = ++m_peekInterceptSwallowGen;
    QPointer<RavelWebViewItem> safeThis(this);
    QTimer::singleShot(0, this, [safeThis, swallowGen]() {
        if (safeThis && safeThis->m_peekInterceptSwallowGen == swallowGen)
            safeThis->clearPeekLoadStartSwallow();
    });
    if (m_isLoading) {
        m_isLoading = false;
        emit isLoadingChanged();
    }
    return true;
}

} // namespace Ravel
