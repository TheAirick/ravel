#include "model/TabManager.h"

#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "config/TomlReader.h"
#include "credentials/CredentialManager.h"
#include "credentials/CredentialMatcher.h"
#include "engine/RavelWebApplication.h"
#include "engine/ErrorPage.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "model/DownloadGuard.h"
#include "model/ErrorPageTitle.h"
#include "model/PopupLimits.h"
#include "model/UrlDisplayParts.h"

#include <LibWebCommon/ContentSecurityPolicy/Directives/NavigationType.h>
#include <LibWebCommon/HTML/POSTResource.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebCommon/HTML/UserNavigationInvolvement.h>
#include <LibWebCommon/HTML/WebViewHints.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalBrowsingContext.h>
#include <LibWebView/CanonicalNavigable.h>
#include <LibWebView/CanonicalTraversable.h>

#include <QDateTime>
#include <QFile>
#include <QMetaObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

namespace Ravel {

namespace PopupLimits {

constexpr int maxTabs = 200;

bool admit(QList<qint64>& times, qint64 now)
{
    while (!times.isEmpty() && now - times.first() >= windowMs)
        times.removeFirst();
    if (times.size() >= 3)
        return false;
    times.append(now);
    return true;
}

int awakeLimit(QString const& configPath)
{
    // Read the optional lifecycle override once when binding the web app,
    // never on a page's popup path.
    QFile file(configPath);
    if (configPath.isEmpty() || !file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024)
        return defaultAwake;
    auto const config = Toml::parse(file.read(1024 * 1024));
    if (!config.ok)
        return defaultAwake;
    for (auto const& [section, value] : config.root.entries) {
        if (section != QStringLiteral("lifecycle"))
            continue;
        for (auto const& [key, limit] : value.entries) {
            if (key == QStringLiteral("max_awake_processes") && limit.type == Toml::Value::Type::Integer
                && limit.integer > 0 && limit.integer <= maxTabs)
                return static_cast<int>(limit.integer);
        }
    }
    return defaultAwake;
}

bool hasRoom(TabManager const& manager, int limit, int staged)
{
    if (manager.tabs().size() + staged >= maxTabs)
        return false;
    QSet<qint64> awake;
    int starting = staged;
    for (auto const* view : RavelWebViewRegistry::instance()->views()) {
        if (!view->hasLivePageView())
            continue;
        auto const* tab = manager.tabById(view->tabId());
        if (tab && tab->webView == view && !manager.isTabAwake(tab->id))
            continue;
        auto const pids = view->hostingPids();
        for (auto pid : pids) {
            if (pid > 1)
                awake.insert(pid);
        }
        if (view->webContentPid() > 1)
            awake.insert(view->webContentPid());
        else if (pids.isEmpty())
            ++starting;
    }
    return awake.size() + starting < limit;
}

bool Budget::allowPopup(int id, RavelWebViewItem* view)
{
    if (!owner)
        return false;
    qint64 const now = clock.elapsed();
    // The engine's activation flag can accompany more than one request. Spend
    // the press once, even if a global limit prevents opening its target.
    bool const fresh = view && view->takePopupGesture();
    if ((fresh || admit(openings[id], now)) && hasRoom(*owner, limit, staged))
        return true;
    if (now - lastToast >= windowMs) {
        lastToast = now;
        QString const host = view && !view->isPageViewPrivate() ? QUrl(view->url()).host() : QString();
        emit owner->internalPageErrorToast(host.isEmpty()
                ? QStringLiteral("Blocked multiple popups")
                : QStringLiteral("Blocked multiple popups from %1").arg(host));
    }
    return false;
}

struct Reservation {
    explicit Reservation(std::shared_ptr<Budget> const& owner)
        : budget(owner)
    {
        ++budget->staged;
    }
    ~Reservation() { --budget->staged; }
    std::shared_ptr<Budget> budget;
};

}

void TabManager::disconnectTabConnections(TabEntry& entry)
{
    for (auto const& conn : entry.connections)
        QObject::disconnect(conn);
    entry.connections.clear();
}

void TabManager::attachWebView(int tabId, RavelWebViewItem* view)
{
    if (!view)
        return;
    auto* entry = mutableTabById(tabId);
    if (!entry)
        return;
    if (entry->webView == view)
        return;

    if (entry->webView)
        automationPageChanging(tabId, entry->url);
    entry = mutableTabById(tabId);
    if (!entry)
        return;
    disconnectTabConnections(*entry);
    entry->webView = view;
    view->setInteractiveAgentPage(entry->agentPage && entry->agentPage->backing == AgentMode::Interactive && !entry->isActive);
    // A tab unloaded with a kept state may get a new view (its delegate was recreated).
    if (!entry->isLoaded && entry->discardSnapshot.has_value() && entry->discardSnapshot->kept && view->deferredLoad())
        view->setPendingDiscardRestore(entry->discardSnapshot->kept, entry->url, entry->discardSnapshot->resumeUrl());
    QString const curActiveSplitId = activeSplitGroupId();
    if (!curActiveSplitId.isEmpty() && entry->splitGroupId == curActiveSplitId
        && !entry->explicitlyUnloaded && view->deferredLoad()) {
        view->setDeferredLoad(false);
        entry->isLoaded = true;
    } else if (!view->deferredLoad()) {
        entry->isLoaded = true;
    }
    view->setWorkspaceProfileKey(profileKeyForWorkspace(entry->workspaceId));
    view->setWorkspaceId(entry->workspaceId);
    view->setPrivateSession(isTabSandboxedSession(*entry));
    view->setEssentialTab(entry->isEssential);
    if (entry->isMuted)
        view->setMuted(true);
    {
        double const liveZoom = view->zoomLevel();
        if (std::abs(entry->zoomLevel - liveZoom) >= 0.001) {
            entry->zoomLevel = liveZoom;
            int const attachedRow = findIndexById(tabId);
            if (attachedRow >= 0)
                emitRowDataChanged(attachedRow, { ZoomLevelRole });
        }
    }

    auto connectProp = [&](auto signal, auto handler) {
        entry->connections.append(QObject::connect(view, signal, this, handler));
    };

    connectProp(&RavelWebViewItem::titleChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        QString const t = titleFromWebView(m_tabs[row], view);
        if (m_tabs[row].title != t) {
            m_tabs[row].title = t;
            emitRowDataChanged(row, { TitleRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
            emit structureChanged();
        }
    });

    connectProp(&RavelWebViewItem::urlChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].url != view->url()) {
            QString const prevUrl = m_tabs[row].url;
            QString const nextUrl = view->url();
            automationPageChanging(tabId, nextUrl);
            if (findIndexById(tabId) != row)
                return;
            m_tabs[row].url = nextUrl;
            if (m_tabs[row].titleUrl.isEmpty())
                m_tabs[row].titleUrl = prevUrl.isEmpty() ? QStringLiteral("about:blank") : prevUrl;
            // A web app moved to another address of its own and may keep one name for all of them (RAV-251). A
            // new page's title comes before its address and has set titleUrl by now, and while an address is
            // only being loaded, the page on show is still the old one.
            if (view->hasLivePage() && !showsErrorPage(view) && isSamePage(shownPageUrl(view), nextUrl))
                m_tabs[row].titleUrl = nextUrl;
            bool clearedFavicon = false;
            if (!m_tabs[row].faviconSource.isEmpty()
                && !prevUrl.isEmpty()
                && !nextUrl.isEmpty()
                && !RavelWebViewItem::isSameSiteForFavicon(prevUrl, nextUrl)
                && view->faviconSource().isEmpty()) {
                m_tabs[row].faviconSource.clear();
                clearedFavicon = true;
            }
            if (m_tabs[row].readerState != QStringLiteral("off")) {
                QString const newNoFrag = stripUrlFragment(m_tabs[row].url);
                if (newNoFrag != m_tabs[row].readerUrlNoFragment)
                    exitReaderMode(tabId, QStringLiteral("navigation"));
            }
            QList<int> changedRoles { UrlRole };
            if (clearedFavicon)
                changedRoles.append(FaviconSourceRole);
            emitRowDataChanged(row, changedRoles);
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
            emit structureChanged();
        }
    });

    connectProp(&RavelWebViewItem::userInteracted, [this, tabId]() {
        if (auto* current = mutableTabById(tabId)) {
            current->automationWoke = false;
            if (current->automationLoad)
                invalidateAutomation({ tabId });
        }
        auto const* watched = tabById(tabId);
        bool const watchedResearch = watched && watched->agentPage && watched->researchJob && !watched->agentTakenOver;
        if (isTabAgentActive(tabId) || watchedResearch)
            pauseAgentOnTab(tabId);
        if (watchedResearch) {
            if (auto* current = mutableTabById(tabId)) {
                ++current->automationDocument;
                current->agentTakenOver = true;
                current->agentOpeningFullPage = false;
                current->agentActivityStatus.clear();
                if (current->webView)
                    current->webView->setInteractiveAgentPage(false);
                current->agentActive = false;
                current->agentLive = false;
                current->agentBusy = false;
                m_activity.remove(tabId);
                current->agentAttention.clear();
                invalidateAutomation({ tabId }, AutomationEnd::Release);
                if (auto* after = mutableTabById(tabId)) {
                    after->researchJob.clear();
                    after->agentPage.reset();
                }
                int const row = findIndexById(tabId);
                if (row >= 0)
                    emitRowDataChanged(row, { AgentActiveRole, AgentLiveRole, AgentPausedRole });
                emit tabAgentTakenOver(tabId);
                publishSharingChange();
                emit structureChanged();
            }
        }
        if (auto const* tab = tabById(tabId); tab && tab->isDraftTab)
            promoteDraftTab(tabId);
    });

    connectProp(&RavelWebViewItem::refusedPageWanted, [this, tabId]() {
        // The limits are the assistant's. Taking the tab over ends its access for good.
        auto const* tab = tabById(tabId);
        if (tab && (tab->agentOpened || tab->agentActive || tab->agentBusy || tab->automationLoad))
            takeOverAgentTab(tabId);
        if (auto* current = mutableTabById(tabId))
            current->automationLoad = 0;
    });

    connectProp(&RavelWebViewItem::aboutToNavigate, [this, tabId]() {
        // Going anywhere else brings the pictures by itself.
        if (auto* current = mutableTabById(tabId); current && current->agentPageRefresh == PageRefresh::Wanted)
            current->agentPageRefresh = PageRefresh::None;
    });

    connectProp(&RavelWebViewItem::navigationStarted, [this, tabId]() {
        if (auto* current = mutableTabById(tabId); current && current->agentPageRefresh == PageRefresh::Wanted)
            current->agentPageRefresh = PageRefresh::None;
        if (auto const* current = tabById(tabId))
            automationPageChanging(tabId, current->url);
        auto const* tab = tabById(tabId);
        if (tab && tab->readerState != QStringLiteral("off"))
            exitReaderMode(tabId, QStringLiteral("navigation"));
    });

    connectProp(&RavelWebViewItem::mainFrameDecided, [this, tabId](QString const& url) { mainFrameDecided(tabId, url); });
    connectProp(&RavelWebViewItem::navigationCommitted, [this, tabId](QString const& url) { leftPageCommitted(tabId, url); });

    connectProp(&RavelWebViewItem::loadFinished, [this, tabId](QString const& url) {
        if (!url.isEmpty() && url != "about:blank") {
            if (auto* current = mutableTabById(tabId)) {
                current->automationLoad = 0;
                if (current->agentOpeningFullPage) {
                    current->agentOpeningFullPage = false;
                    publishSharingChange();
                }
            }
        }
        if (auto* current = mutableTabById(tabId); current && current->agentPageRefresh == PageRefresh::Started)
            current->agentPageRefresh = PageRefresh::None;
        // A page opened in full while it was still loading.
        refreshAgentPage(tabId);
        leftPageCommitted(tabId, url); // The address can change after the page opened.
    });

    // A split or a Mini Ravel can show a page without making its tab active.
    connectProp(&RavelWebViewItem::visibleChanged, [this, tabId, view]() {
        if (view->isVisible() && view->interactiveAgentPage())
            showAgentPageInFull(tabId);
    });

    connectProp(&RavelWebViewItem::framePainted, [this, tabId](int, int) {
        if (auto* current = mutableTabById(tabId); current && current->agentOpeningFullPage) {
            current->agentOpeningFullPage = false;
            publishSharingChange();
        }
    });

    connectProp(&RavelWebViewItem::hasFrameChanged, [this, tabId, view]() {
        if (view->hasFrame()) {
            if (auto* current = mutableTabById(tabId); current && current->agentOpeningFullPage) {
                current->agentOpeningFullPage = false;
                publishSharingChange();
            }
        }
    });

    connectProp(&RavelWebViewItem::pageViewUnloaded, [this, tabId]() {
        if (auto* current = mutableTabById(tabId)) {
            current->automationWoke = false;
            current->agentPageRefresh = PageRefresh::None;
            if (current->isLoaded)
                current->automationLoad = 0;
            else
                forgetAgentPage(*current);
            automationPageChanging(tabId, current->url);
        }
        if (auto* current = mutableTabById(tabId))
            current->automationLoad = 0;
        auto const* tab = tabById(tabId);
        if (tab && tab->readerState != QStringLiteral("off"))
            exitReaderMode(tabId, QStringLiteral("unloaded"));
    });

    connectProp(&RavelWebViewItem::isLoadingChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (!view->isLoading() && !view->committedUrl().isEmpty() && view->committedUrl() != QStringLiteral("about:blank")) {
            m_tabs[row].automationLoad = 0;
            if (m_tabs[row].agentOpeningFullPage) {
                m_tabs[row].agentOpeningFullPage = false;
                publishSharingChange();
            }
        }
        if (m_tabs[row].isLoading != view->isLoading()) {
            m_tabs[row].isLoading = view->isLoading();
            emitRowDataChanged(row, { IsLoadingRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
            emit structureChanged();
        }
    });

    connectProp(&RavelWebViewItem::loadProgressChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        m_tabs[row].loadProgress = view->loadProgress();
        emitRowDataChanged(row, { LoadProgressRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
    });

    connectProp(&RavelWebViewItem::canGoBackChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].canGoBack != view->canGoBack()) {
            m_tabs[row].canGoBack = view->canGoBack();
            emitRowDataChanged(row, { CanGoBackRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::canGoForwardChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].canGoForward != view->canGoForward()) {
            m_tabs[row].canGoForward = view->canGoForward();
            emitRowDataChanged(row, { CanGoForwardRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::faviconSourceChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        // An error page has no icon; the tab keeps the one it had (RAV-239). On another site, urlChanged clears it.
        if (row < 0 || showsErrorPage(view))
            return;
        if (m_tabs[row].faviconSource != view->faviconSource()) {
            m_tabs[row].faviconSource = view->faviconSource();
            emitRowDataChanged(row, { FaviconSourceRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
            emit structureChanged();
        }
    });

    connectProp(&RavelWebViewItem::themeColorChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].themeColor != view->themeColor()) {
            m_tabs[row].themeColor = view->themeColor();
            emitRowDataChanged(row, { ThemeColorRole });
            emit structureChanged();
        }
    });

    connectProp(&RavelWebViewItem::isAudibleChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].isAudible != view->isAudible()) {
            m_tabs[row].isAudible = view->isAudible();
            emitRowDataChanged(row, { IsAudibleRole });
            emit structureChanged();
        }
    });

    connectProp(&RavelWebViewItem::isMutedChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].isMuted != view->isMuted()) {
            m_tabs[row].isMuted = view->isMuted();
            emitRowDataChanged(row, { IsMutedRole });
            emit structureChanged();
        }
    });

    connectProp(&RavelWebViewItem::zoomLevelChanged, [this, tabId, view]() {
        syncTabZoomLevel(tabId, view->zoomLevel());
    });

    connectProp(&RavelWebViewItem::zoomActionCompleted, [this, tabId](double zoomLevel, QString const& source) {
        emit tabZoomActionCompleted(tabId, zoomLevel, source);
    });

    connectProp(&RavelWebViewItem::findInPageChanged, [this, tabId]() {
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
    });

    connectProp(&RavelWebViewItem::hoveredUrlChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].hoveredUrl != view->hoveredUrl()) {
            m_tabs[row].hoveredUrl = view->hoveredUrl();
            if (!m_tabs[row].hoveredUrl.isEmpty())
                m_hoveredPaneTabId = tabId;
            else if (m_hoveredPaneTabId == tabId)
                m_hoveredPaneTabId = -1;
            emitRowDataChanged(row, { HoveredUrlRole });
            QString const curActiveSplitId = activeSplitGroupId();
            bool const inActiveSplit = !curActiveSplitId.isEmpty() && m_tabs[row].splitGroupId == curActiveSplitId;
            if (m_activeTabId == tabId || inActiveSplit)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::presentationModeChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].presentationMode != view->presentationMode()) {
            m_tabs[row].presentationMode = view->presentationMode();
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    connectProp(&RavelWebViewItem::htmlFullscreenChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        bool const fs = view->htmlFullscreen();
        if (fs && m_activeTabId != tabId && !isTabInMiniRavel(tabId)) {
            view->exitHtmlFullscreen();
            return;
        }
        if (m_tabs[row].htmlFullscreen != fs) {
            m_tabs[row].htmlFullscreen = fs;
            if (fs && m_tabs[row].readerState != QStringLiteral("off"))
                exitReaderMode(tabId, QStringLiteral("fullscreen"));
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
        }
    });

    // A narrow split may temporarily hide a pane. Preserve its question within
    // that split, but never carry clipboard permission across a change of Space.
    entry->connections.append(connect(this, &TabManager::activeWorkspaceChanged, view, [this, view, tabId] {
        if (view->pasteConfirmationPending() && !isTabInMiniRavel(tabId))
            view->answerPasteConfirmation(false);
    }));
    entry->connections.append(connect(this, &TabManager::activeTabChanged, view, [this, view, tabId] {
        if (view->pasteConfirmationPending() && m_activeTabId != tabId
            && !isTabInMiniRavel(tabId) && !isTabInActiveSplit(tabId))
            view->answerPasteConfirmation(false);
    }));

    connectProp(&RavelWebViewItem::activateRequested, [this, tabId]() {
        // Only a real press emits this signal. A visible agent pane can be selected
        // by its user, but background tabs and detached windows cannot take focus.
        auto const* tab = tabById(tabId);
        if (!tab || isTabInMiniRavel(tabId) || !tab->webView || !tab->webView->isVisible()
            || tab->webView->pipHosted() || (!tab->isEssential && tab->workspaceId != m_currentWorkspaceId)
            || (m_activeTabId != tabId && !isTabInActiveSplit(tabId)))
            return;
        activateTab(tabId);
    });

    connectProp(&RavelWebViewItem::closeRequested, [this, tabId]() {
        QMetaObject::invokeMethod(
            this,
            [this, tabId]() { handleTabCloseRequested(tabId); },
            Qt::QueuedConnection);
    });

    connectProp(&RavelWebViewItem::beforeUnloadRequested, [this, tabId]() {
        handleTabBeforeUnloadRequested(tabId);
    });

    connectProp(&RavelWebViewItem::beforeUnloadAnswered, [this, tabId](bool leave) {
        handleTabBeforeUnloadAnswered(tabId, leave);
    });

    connectProp(&RavelWebViewItem::beforeUnloadDismissed, [this, tabId]() {
        handleTabBeforeUnloadDismissed(tabId);
    });

    connectProp(&RavelWebViewItem::crashStateChanged, [this, tabId, view]() {
        if (view->crashed())
            handleTabWebContentCrashed(tabId);
    });

    auto allowResumePlayingOnWake = [this, tabId, view](TabEntry const& tab) -> bool {
        if (tab.agentActive || tab.agentBusy || tab.agentOpened || isAutomationWorkspace(tab.workspaceId))
            return false;
        bool const shown = m_activeTabId == tabId
            || isTabInActiveSplit(tabId)
            || activeTabIdsInOtherWindows(QStringLiteral("main")).contains(tabId);
        return shown && view->isVisible();
    };

    connectProp(&RavelWebViewItem::navigationCommitted, [this, tabId, view, allowResumePlayingOnWake](QString const& committedUrl) {
        int const row = findIndexById(tabId);
        if (row < 0 || !m_tabs[row].discardSnapshot.has_value())
            return;
        if (m_tabs[row].discardSnapshot->matchesUrl(committedUrl))
            view->applyDiscardMediaGuard(*m_tabs[row].discardSnapshot, allowResumePlayingOnWake(m_tabs[row]));
    });

    connectProp(&RavelWebViewItem::loadFinished, [this, tabId, view, allowResumePlayingOnWake](QString const& loadedUrl) {
        int const row = findIndexById(tabId);
        if (row < 0 || !m_tabs[row].discardSnapshot.has_value())
            return;
        if (m_tabs[row].discardSnapshot->matchesUrl(loadedUrl)) {
            bool const allowPlaying = allowResumePlayingOnWake(m_tabs[row]);
            DiscardSnapshot snap = std::move(*m_tabs[row].discardSnapshot);
            m_tabs[row].discardSnapshot.reset();
            view->applyDiscardSnapshot(snap, allowPlaying);
        } else if (!loadedUrl.isEmpty() && loadedUrl != QStringLiteral("about:blank")) {
            m_tabs[row].discardSnapshot.reset();
        }
    });

    syncTabFromWebView(tabId, view);
    emit tabWebViewAttached(tabId, view);
    if (m_activeTabId == tabId) {
        emit activeTabChanged();
        if (m_startPageState == QLatin1String("handoff") || (entry->isDraftTab && !entry->url.isEmpty()))
            focusActiveWebView();
    }
}

void TabManager::detachWebView(int tabId, RavelWebViewItem* view)
{
    auto* entry = mutableTabById(tabId);
    if (!entry || entry->webView != view)
        return;
    if (entry->readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("unloaded"));
    automationPageChanging(tabId, entry->url);
    entry = mutableTabById(tabId);
    if (!entry || entry->webView != view)
        return;
    emit tabWebViewDetaching(tabId);
    bool const wasFullscreen = entry->htmlFullscreen;
    entry->htmlFullscreen = false;
    disconnectTabConnections(*entry);
    entry->webView = nullptr;
    if (m_activeTabId == tabId) {
        if (wasFullscreen)
            emit activeTabStateChanged();
        emit activeTabChanged();
    }
}

// The same page, whatever part of it is on show.
bool TabManager::isSamePage(QString const& a, QString const& b)
{
    auto const plain = [](QString const& url) {
        QUrl parsed(stripUrlFragment(url));
        if (parsed.path().isEmpty())
            parsed.setPath(QStringLiteral("/"));
        return parsed.toString(QUrl::FullyEncoded);
    };
    return a == b || plain(a) == plain(b);
}

// The name a tab gets from its page. An error page ("Can't reach ...") doesn't name anything (RAV-239): a tab
// still on the page it is named after keeps its name, and any other is called by its site.
QString TabManager::titleFromWebView(TabEntry& tab, RavelWebViewItem const* view)
{
    QString const page = shownPageUrl(view);
    if (showsErrorPage(view) || isErrorPageTitle(view->title(), view->url())) {
        if (!tab.title.isEmpty() && isSamePage(tab.titleUrl.isEmpty() ? tab.url : tab.titleUrl, page))
            return tab.title;
        tab.titleUrl = page;
        QString const host = displayHostForUrl(page);
        return host.isEmpty() ? page : host;
    }
    if (page != QStringLiteral("about:blank")) // a new view's first, empty page
        tab.titleUrl = page;
    if (!view->title().isEmpty())
        return view->title();
    return view->url().isEmpty() ? QStringLiteral("New Tab") : displayHostForUrl(view->url());
}

void TabManager::syncTabFromWebView(int tabId, RavelWebViewItem* view)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !view)
        return;

    auto& tab = m_tabs[row];
    QString const prevUrl = tab.url;
    if (!view->title().isEmpty())
        tab.title = titleFromWebView(tab, view);
    if (!view->url().isEmpty())
        tab.url = view->url();
    tab.isLoading = view->isLoading();
    tab.loadProgress = view->loadProgress();
    tab.canGoBack = view->canGoBack();
    tab.canGoForward = view->canGoForward();
    if (!view->faviconSource().isEmpty()) {
        tab.faviconSource = view->faviconSource();
    } else if (!tab.faviconSource.isEmpty()
        && !prevUrl.isEmpty()
        && !tab.url.isEmpty()
        && !RavelWebViewItem::isSameSiteForFavicon(prevUrl, tab.url)) {
        tab.faviconSource.clear();
    }
    if (view->themeColor().isValid())
        tab.themeColor = view->themeColor();
    tab.isAudible = view->isAudible();
    tab.isMuted = view->isMuted();
    tab.hoveredUrl = view->hoveredUrl();
    tab.presentationMode = view->presentationMode();
    tab.htmlFullscreen = (m_activeTabId == tabId || isTabInMiniRavel(tabId)) && view->htmlFullscreen();

    emitRowDataChanged(row, {
        TitleRole,
        UrlRole,
        IsLoadingRole,
        LoadProgressRole,
        CanGoBackRole,
        CanGoForwardRole,
        FaviconSourceRole,
        ThemeColorRole,
        IsAudibleRole,
        IsMutedRole,
        HoveredUrlRole,
    });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

int TabManager::tabIdForPageView(WebView::ViewImplementation const* pageView) const
{
    if (!pageView)
        return -1;
    for (auto const& tab : m_tabs) {
        if (tab.webView && tab.webView->pageViewPtr() == pageView)
            return tab.id;
    }
    return -1;
}

void TabManager::registerPeekWebView(
    Ravel::RavelWebViewItem* view,
    QString const& workspaceId,
    bool isPrivate)
{
    if (m_peekWebView != view) {
        m_peekWebView = view;
        noteMiniRavelUsed(kMiniRavelOwnPage);
        if (view) {
            for (auto const signal : { &RavelWebViewItem::urlChanged, &RavelWebViewItem::titleChanged, &RavelWebViewItem::faviconSourceChanged })
                connect(view, signal, this, &TabManager::scheduleMiniRavelsChanged, Qt::UniqueConnection);
        }
    }
    m_peekWorkspaceId = workspaceId.trimmed();
    m_peekPrivateSession = isPrivate;
    m_peekPageForRestart.reset();
    scheduleMiniRavelsChanged();
}

void TabManager::clearPeekWebView(Ravel::RavelWebViewItem* view)
{
    if (!view || m_peekWebView == view) {
        scheduleMiniRavelsChanged();
        m_peekWebView = nullptr;
        m_peekWorkspaceId.clear();
        m_peekPrivateSession = false;
    }
}

bool TabManager::isPeekWebView(RavelWebViewItem const* view) const
{
    return view != nullptr && m_peekWebView == view;
}

bool TabManager::isPeekPageView(WebView::ViewImplementation const* pageView) const
{
    return pageView != nullptr && m_peekWebView && m_peekWebView->pageViewPtr() == pageView;
}

QString TabManager::resolvedPeekWorkspaceId() const
{
    return !m_peekWorkspaceId.isEmpty() ? m_peekWorkspaceId : m_currentWorkspaceId;
}

bool TabManager::isPeekViewPrivate() const
{
    return m_peekWebView ? m_peekWebView->isPageViewPrivate() : m_peekPrivateSession;
}

int TabManager::openUrlFromPeek(
    QString const& url,
    bool activate,
    QString const& peekSpaceId,
    bool peekIsPrivate)
{
    if (isInternalUrl(url) || is_blocked_about_webui_url(url, /*hasCertificateWarning=*/false))
        return -1;
    QString targetWorkspaceId;
    if (!peekSpaceId.isEmpty() && findWorkspaceIndexById(peekSpaceId) >= 0)
        targetWorkspaceId = peekSpaceId;
    if (peekIsPrivate) {
        // Fail closed: never open a link from a private Mini Ravel in a non-sandboxed Space.
        if (targetWorkspaceId.isEmpty() || !isWorkspaceSandboxed(targetWorkspaceId))
            return -1;
    } else if (targetWorkspaceId.isEmpty()) {
        targetWorkspaceId = m_currentWorkspaceId;
    }
    if (openNewTabInMiniRavel(url, targetWorkspaceId))
        return -1;
    return createTabInWorkspace(targetWorkspaceId, url, activate);
}

int TabManager::createPopupTabInWorkspace(QString const& workspaceId, bool activate)
{
    QString targetWorkspaceId = m_currentWorkspaceId;
    if (!workspaceId.isEmpty() && findWorkspaceIndexById(workspaceId) >= 0)
        targetWorkspaceId = workspaceId;

    bool const needsSwitch = (targetWorkspaceId != m_currentWorkspaceId);
    CreateTabOptions opts;
    opts.url = QString();
    opts.activate = activate && !needsSwitch && !m_onlyMiniRavel;
    opts.skipStartPage = true;
    opts.workspaceId = targetWorkspaceId;
    opts.miniRavelLink = m_onlyMiniRavel;
    return createTabInternal(opts);
}

bool TabManager::switchOnMiddleClick(int sourceTabId) const
{
    auto const* config = effectiveConfig();
    // An Essential shown over a Sandboxed Space opens shared tabs elsewhere.
    return config && config->switchOnMiddleClick() && sourceTabId == m_activeTabId
        && workspaceIdForTab(sourceTabId) == m_currentWorkspaceId;
}

void TabManager::bindToWebApplication()
{
    if (m_boundToWebApp)
        return;
    m_boundToWebApp = true;

    // Gentle 5-minute periodic Today auto-archive sweep in live browser sessions (§4.4).
    m_autoArchiveTimer.start();

    // Wire native CredentialManager fill & sandbox callbacks directly in C++ so secrets never enter QML
    // and navigation-race origin checks + explicit fieldKind flow end-to-end (RAV-9, RAV-42 §2.1).
    QPointer<TabManager> selfForCreds(this);
    CredentialManager::instance()->setIsTabSandboxedCallback([selfForCreds](int tabId) -> bool {
        return selfForCreds && selfForCreds->isTabInSandboxedSpace(tabId);
    });
    CredentialManager::instance()->setFillTabCallback(
        [selfForCreds](
            int tabId,
            QString const& expectedOrigin,
            std::shared_ptr<CredentialSecret> secret,
            bool totpOnly,
            QString const& fieldKind,
            QString const& fieldToken,
            CredentialManager::FillDone done) {
            if (!selfForCreds) {
                done(CredentialManager::FillOutcome::Failed, QStringLiteral("Browser window closed before autofill completed."));
                return;
            }
            selfForCreds->fillAutofillCredential(tabId, expectedOrigin, secret, totpOnly, fieldKind, fieldToken, std::move(done));
        });

    QPointer<TabManager> selfForPeek(this);
    auto budget = std::make_shared<PopupLimits::Budget>();
    budget->owner = this;
    budget->clock.start();
    if (auto* config = effectiveConfig())
        budget->limit = PopupLimits::awakeLimit(config->configFilePath());
    connect(this, &TabManager::tabClosed, this, [budget](int id) { budget->openings.remove(id); });
    RavelWebViewItem::setNewWebViewCallback(
        [this, budget](RavelWebViewItem* sourceView, int sourceTabId, bool activate, Web::HTML::WebViewHints const& hints, WebView::CanonicalTraversable& traversable) -> String {
            auto const selfForPeek = budget->owner;
            if (!budget->allowPopup(sourceTabId, sourceView))
                return {};
            std::optional<bool> parentIsPrivate;
            QString sourceUrl;
            bool sourceIsEssential = false;
            QString sourceSpaceId;
            bool sourceHadCtrlOrMiddle = false;
            bool sourceHadUserGesture = false;
            bool fromPeek = false;
            bool linkWindow = false;
            RavelWebViewItem* sourceTabView = nullptr;
            if (auto const* sourceTab = tabById(sourceTabId)) {
                sourceUrl = (sourceTab->webView && !sourceTab->webView->url().isEmpty())
                    ? sourceTab->webView->url()
                    : sourceTab->url;
                sourceIsEssential = sourceTab->isEssential;
                linkWindow = sourceTab->miniRavelLink && sourceTab->inMiniRavel;
                sourceSpaceId = workspaceIdForTab(sourceTab->id);
                if (sourceTab->webView) {
                    sourceTabView = sourceTab->webView;
                    parentIsPrivate = sourceTab->webView->isPageViewPrivate();
                    sourceHadCtrlOrMiddle = sourceTab->webView->recentClickHadCtrlOrMiddleModifier();
                    sourceHadUserGesture = sourceTab->webView->recentUserGestureForLinkRouting();
                } else {
                    parentIsPrivate = isTabSandboxedSession(*sourceTab);
                }
            } else if (sourceView) {
                parentIsPrivate = sourceView->isPageViewPrivate();
                fromPeek = (sourceTabId < 0) && isPeekWebView(sourceView);
                if (fromPeek)
                    sourceSpaceId = resolvedPeekWorkspaceId();
            }
            // RAV-192: a tab's page shown in Mini Ravel opens links like any other page there.
            fromPeek = fromPeek || isTabInMiniRavel(sourceTabId);
            bool const hasOpener = (traversable.active_browsing_context().opener_browsing_context() != nullptr)
                || traversable.active_browsing_context().is_auxiliary();
            bool const isPopupWindow = hints.popup
                || hints.width.has_value()
                || hints.height.has_value()
                || hints.picture_in_picture_window.has_value();
            bool const hasNamedTarget = !traversable.target_name().is_empty();
            if (!fromPeek && !isPopupWindow && !hasNamedTarget && sourceTabView) {
                // Whatever was clicked since.
                auto const click = sourceTabView->takeClickForLink();
                if (click == RavelWebViewItem::LinkClick::PlainMiddle) {
                    activate = switchOnMiddleClick(sourceTabId);
                    sourceHadCtrlOrMiddle = true;
                } else if (click == RavelWebViewItem::LinkClick::PlainLeft) {
                    sourceHadCtrlOrMiddle = false;
                    sourceHadUserGesture = true;
                }
            }
            auto const* cfg = effectiveConfig();
            bool const isPrivate = parentIsPrivate.value_or(false);
            bool const essentialHasNoSharedSpace = sourceIsEssential
                && (sourceSpaceId.isEmpty() || isWorkspaceSandboxed(sourceSpaceId));
            bool const newTabPeekEnabled = cfg
                && cfg->peekEnabled()
                && cfg->effectiveNewTabLinkBehavior(sourceUrl) == QStringLiteral("peek");
            // Stage non-popup new windows (target=_blank, window.open(url), window.open("", "_blank") +
            // location set) without flashing a tab in the sidebar. Explicit pop-ups (width/height/popup
            // features), named window targets with an opener, and un-gestured opener pop-ups skip staging
            // so OAuth/sign-in and scripted pop-ups keep today's behaviour.
            bool const openerEligibleForStaging = !hasOpener
                || (!hasNamedTarget && sourceHadUserGesture);
            // Link windows keep new destinations beside their source even when main is open.
            // A regular tab moved into Mini Ravel retains its normal tab gestures and routing.
            bool const shouldStage = !isPopupWindow
                && (!fromPeek || linkWindow)
                && openerEligibleForStaging
                && activate
                && sourceTabId >= 0
                && !sourceUrl.isEmpty()
                && !sourceHadCtrlOrMiddle
                && !isTabAgentDriven(sourceTabId)
                && (linkWindow || newTabPeekEnabled)
                && !(isPrivate && !m_peekSupportsPrivate);
            bool const stageOpenerBoundaryFallback = hasOpener
                && !fromPeek
                && essentialHasNoSharedSpace
                && sourceTabId >= 0
                && !isTabAgentDriven(sourceTabId)
                && cfg
                && cfg->peekEnabled();
            if (shouldStage || stageOpenerBoundaryFallback) {
                if (sourceTabView && sourceHadUserGesture)
                    sourceTabView->consumeRecentUserGestureForLinkRouting();
                bool const routeSameSiteToPeek = linkWindow || newTabPeekEnabled;
                bool const forceBoundaryFallbackToPeek = stageOpenerBoundaryFallback || essentialHasNoSharedSpace;
                RavelWebViewItem* const stagingOpenerView = sourceTabView ? sourceTabView : sourceView;
                QPointer<RavelWebViewItem> const safeOpenerView(stagingOpenerView);
                std::optional<quint64> const openerNavGen = stagingOpenerView
                    ? std::optional<quint64>(stagingOpenerView->navigationGeneration())
                    : std::nullopt;
                // Both continuations share a slot until promotion or cancellation.
                auto slot = std::make_shared<PopupLimits::Reservation>(budget);
                return RavelWebViewItem::createStagingPageViewForNewTab(
                    traversable,
                    sourceUrl,
                    sourceSpaceId,
                    stagingOpenerView,
                    isPrivate,
                    routeSameSiteToPeek,
                    forceBoundaryFallbackToPeek,
                    hasOpener,
                    sourceHadUserGesture,
                    [selfForPeek, slot, sourceTabId, sourceUrl, sourceIsEssential, sourceSpaceId, isPrivate, stageOpenerBoundaryFallback, linkWindow](QString const& targetUrl, RavelWebViewItem::LinkNavigation navigation) {
                        if (!selfForPeek || !PopupLimits::hasRoom(*selfForPeek, slot->budget->limit, slot->budget->staged - 1))
                            return;
                        if (is_blocked_about_webui_url(targetUrl, /*hasCertificateWarning=*/false))
                            return;
                        if (linkWindow) {
                            if (!selfForPeek->workspaceById(sourceSpaceId)
                                || selfForPeek->isWorkspaceSandboxed(sourceSpaceId) != isPrivate
                                || !isWebNavigableUrl(targetUrl))
                                return;
                            int const existing = selfForPeek->miniRavelWithAddress(targetUrl, sourceSpaceId, isPrivate);
                            if (existing >= 0) {
                                emit selfForPeek->miniRavelRaiseRequested(existing);
                                return;
                            }
                            RavelWebViewItem::setPendingPeekNavigation(targetUrl, std::move(navigation), isPrivate);
                            int const id = selfForPeek->openMiniRavelLink(targetUrl, sourceSpaceId, isPrivate, true);
                            if (id >= 0)
                                emit selfForPeek->miniRavelNewTabOpened(id);
                            else
                                selfForPeek->cancelPendingPeekNavigation();
                            return;
                        }
                        auto const* liveCfg = selfForPeek->effectiveConfig();
                        bool const livePeekAllowed = liveCfg && liveCfg->peekEnabled()
                            && (stageOpenerBoundaryFallback
                                || liveCfg->effectiveNewTabLinkBehavior(sourceUrl) == QStringLiteral("peek"));
                        if (isInternalUrl(targetUrl)
                            || !livePeekAllowed
                            || selfForPeek->isTabAgentDriven(sourceTabId)
                            || (isPrivate && !selfForPeek->m_peekSupportsPrivate)) {
                            selfForPeek->openUrlFromSource(targetUrl, true, sourceTabId, /*skipStartPage=*/false);
                            return;
                        }
                        selfForPeek->openLinkInPeek(targetUrl, std::move(navigation), sourceSpaceId, isPrivate, sourceIsEssential, sourceTabId);
                    },
                    [selfForPeek, slot, sourceTabId, activate, linkWindow, sourceSpaceId, isPrivate, safeOpenerView, openerNavGen]() {
                        if (!selfForPeek || !PopupLimits::hasRoom(*selfForPeek, slot->budget->limit, slot->budget->staged - 1))
                            return;
                        if (openerNavGen.has_value() && !safeOpenerView)
                            return;
                        if (!selfForPeek->canPromoteStagedNewTab(
                                sourceTabId, sourceSpaceId, isPrivate, safeOpenerView.data(), openerNavGen)) {
                            return;
                        }
                        // Adopt forms and sign-ins intact, including their original opener.
                        if (linkWindow) {
                            int const id = selfForPeek->createPopupTabInWorkspace(sourceSpaceId, activate);
                            if (selfForPeek->isTabInMiniRavel(id))
                                emit selfForPeek->miniRavelNewTabOpened(id);
                            return;
                        }
                        selfForPeek->openUrlFromSource(QString(), activate, sourceTabId, /*skipStartPage=*/true);
                    });
            }
            if (fromPeek && parentIsPrivate.value_or(false)
                && (sourceSpaceId.isEmpty() || !isWorkspaceSandboxed(sourceSpaceId))) {
                return {};
            }
            RavelWebViewItem::setPendingParentTraversable(&traversable, parentIsPrivate, sourceHadUserGesture);
            int const newTabId = fromPeek
                ? createPopupTabInWorkspace(sourceSpaceId, activate)
                : openUrlFromSource(QString(), activate, sourceTabId, /*skipStartPage=*/true);
            RavelWebViewItem::setPendingParentTraversable(nullptr, std::nullopt, false);
            auto const* entry = tabById(newTabId);
            if (entry && entry->webView && entry->webView->hasLivePageView()) {
                String const handle = entry->webView->pageViewHandle();
                QString const createdSpaceId = entry->workspaceId;
                if (entry->miniRavelLink) {
                    QMetaObject::invokeMethod(this, [this, newTabId]() { emit miniRavelNewTabOpened(newTabId); }, Qt::QueuedConnection);
                    return handle;
                }
                if (fromPeek && activate && !createdSpaceId.isEmpty() && createdSpaceId != m_currentWorkspaceId) {
                    if (auto* targetWs = mutableWorkspaceById(createdSpaceId))
                        targetWs->lastActiveTabId = newTabId;
                    switchWorkspace(createdSpaceId);
                }
                return handle;
            }
            return {};
        });

    RavelWebViewItem::setCrossSiteLinkInterceptCallback([selfForPeek](int sourceTabId, QString const& targetUrl, RavelWebViewItem::LinkNavigation navigation) -> bool {
        return selfForPeek && selfForPeek->maybeRouteCrossSiteLinkToPeek(sourceTabId, targetUrl, std::move(navigation));
    });

    if (!WebView::Application::is_initialized())
        return;

    RavelWebApplication::the().set_open_url_in_new_tab_handler(
        [this, budget](URL::URL const& url, Web::HTML::ActivateTab activate_tab, WebView::ViewImplementation const* source_view) {
            if (!budget->owner)
                return;
            QString const serialized = qstring_from_ak_string(url.serialize());
            int const sourceId = tabIdForPageView(source_view);
            bool const fromMiniRavelTab = isTabInMiniRavel(sourceId);
            bool const fromPeek = fromMiniRavelTab || ((sourceId < 0) && isPeekPageView(source_view));
            auto* source = fromPeek && !fromMiniRavelTab ? m_peekWebView.data() : webViewForTab(sourceId);
            if ((source_view && !source) || !budget->allowPopup(sourceId, source))
                return;
            bool const activate = !fromPeek && source && source->takeClickForLink() == RavelWebViewItem::LinkClick::PlainMiddle
                ? switchOnMiddleClick(sourceId) : activate_tab == Web::HTML::ActivateTab::Yes;
            QString const peekSpaceId = sourceId >= 0 ? workspaceIdForTab(sourceId)
                                                         : (fromPeek ? resolvedPeekWorkspaceId() : QString());
            bool const peekIsPrivate = sourceId >= 0 ? isTabInPrivateSession(sourceId) : (fromPeek && isPeekViewPrivate());
            QMetaObject::invokeMethod(
                this,
                [this, budget, serialized, activate, sourceId, fromPeek, peekSpaceId, peekIsPrivate,
                    original = QPointer<RavelWebViewItem>(source), generation = source ? source->navigationGeneration() : 0]() {
                    if (!PopupLimits::hasRoom(*this, budget->limit, budget->staged))
                        return;
                    if (isInternalUrl(serialized) || is_blocked_about_webui_url(serialized, /*hasCertificateWarning=*/false))
                        return;
                    if ((sourceId >= 0 || fromPeek) && (!original || original->navigationGeneration() != generation
                            || !canPromoteStagedNewTab(sourceId, peekSpaceId, peekIsPrivate, original, generation)))
                        return;
                    if (fromPeek) {
                        openUrlFromPeek(serialized, activate, peekSpaceId, peekIsPrivate);
                        return;
                    }
                    openUrlFromSource(serialized, activate, sourceId, /*skipStartPage=*/false);
                },
                Qt::QueuedConnection);
        });

    RavelWebApplication::the().set_open_navigation_in_new_tab_handler(
        [budget](
            WebView::WebContentPage::NavigationFromPage const& fromPage,
            Web::HTML::ActivateTab activate_tab,
            WebView::ViewImplementation const* source_view) {
            auto const selfForPeek = budget->owner;
            if (!selfForPeek)
                return;
            auto const& navigation = fromPage.descriptor;
            QString const serialized = qstring_from_ak_string(navigation.url.serialize());
            int const sourceId = selfForPeek->tabIdForPageView(source_view);
            bool const fromMiniRavelTab = selfForPeek->isTabInMiniRavel(sourceId);
            bool const fromPeek = fromMiniRavelTab || ((sourceId < 0) && selfForPeek->isPeekPageView(source_view));
            QString const peekSpaceId = sourceId >= 0 ? selfForPeek->workspaceIdForTab(sourceId)
                                                         : (fromPeek ? selfForPeek->resolvedPeekWorkspaceId() : QString());
            bool const peekIsPrivate = sourceId >= 0
                ? selfForPeek->isTabInPrivateSession(sourceId)
                : (fromPeek && selfForPeek->isPeekViewPrivate());
            bool const isUserActivation = (navigation.user_involvement == Web::HTML::UserNavigationInvolvement::Activation);
            bool const isFormSubmission = (navigation.csp_navigation_type == Web::ContentSecurityPolicy::Directives::NavigationType::FormSubmission);
            bool const hasDocumentResource = !navigation.document_resource.has<Empty>();
            auto* sourceViewItem = fromPeek && !fromMiniRavelTab ? selfForPeek->m_peekWebView.data() : selfForPeek->webViewForTab(sourceId);
            if ((source_view && !sourceViewItem) || !budget->allowPopup(sourceId, sourceViewItem))
                return;
            auto const click = !fromPeek && !isFormSubmission && !hasDocumentResource && sourceViewItem
                ? sourceViewItem->takeClickForLink()
                : RavelWebViewItem::LinkClick::Other;
            bool const fromMiddleClick = click == RavelWebViewItem::LinkClick::PlainMiddle;
            bool const activate = fromMiddleClick ? selfForPeek->switchOnMiddleClick(sourceId)
                                                  : activate_tab == Web::HTML::ActivateTab::Yes;
            bool const hadCtrlOrMiddle = fromMiddleClick
                || (click != RavelWebViewItem::LinkClick::PlainLeft && sourceViewItem && sourceViewItem->recentClickHadCtrlOrMiddleModifier());
            bool const hadAgentInput = sourceViewItem && sourceViewItem->recentAutomationInput();
            auto linkNavigation = activate && !fromPeek ? RavelWebViewItem::makeLinkNavigation(navigation) : nullptr;
            QMetaObject::invokeMethod(
                selfForPeek.data(),
                [selfForPeek, budget, serialized, activate, sourceId, fromPeek, peekSpaceId, peekIsPrivate,
                    original = QPointer<RavelWebViewItem>(sourceViewItem), generation = sourceViewItem ? sourceViewItem->navigationGeneration() : 0, isUserActivation, isFormSubmission, hasDocumentResource, hadCtrlOrMiddle, hadAgentInput, linkNavigation = std::move(linkNavigation)]() {
                    if (!selfForPeek || !PopupLimits::hasRoom(*selfForPeek, budget->limit, budget->staged))
                        return;
                    if (isInternalUrl(serialized) || is_blocked_about_webui_url(serialized, /*hasCertificateWarning=*/false))
                        return;
                    if ((sourceId >= 0 || fromPeek) && (!original || original->navigationGeneration() != generation
                            || !selfForPeek->canPromoteStagedNewTab(sourceId, peekSpaceId, peekIsPrivate, original, generation)))
                        return;
                    if (fromPeek) {
                        selfForPeek->openUrlFromPeek(serialized, activate, peekSpaceId, peekIsPrivate);
                        return;
                    }
                    if (sourceId >= 0 && activate && !hadCtrlOrMiddle && !hadAgentInput
                        && !selfForPeek->isTabAgentDriven(sourceId)
                        && isUserActivation && !isFormSubmission && !hasDocumentResource) {
                        if (auto const* srcTab = selfForPeek->tabById(sourceId)) {
                            auto const* liveCfg = selfForPeek->effectiveConfig();
                            QString const srcUrl = (srcTab->webView && !srcTab->webView->url().isEmpty())
                                ? srcTab->webView->url()
                                : srcTab->url;
                            if (liveCfg && liveCfg->peekEnabled()
                                && liveCfg->effectiveNewTabLinkBehavior(srcUrl) == QStringLiteral("peek")) {
                                QString const unwrapped = RavelConfig::unwrapCrossSiteRedirectWrapper(srcUrl, serialized);
                                QString const effectiveUrl = unwrapped.isEmpty() ? serialized : unwrapped;
                                bool const isCrossSite = RavelConfig::isCrossSiteWebNavigation(srcUrl, effectiveUrl);
                                bool const looksAuth = RavelConfig::isLikelyAuthOrOAuthUrl(serialized)
                                    || (!unwrapped.isEmpty() && RavelConfig::isLikelyAuthOrOAuthUrl(effectiveUrl));
                                if (!isInternalUrl(effectiveUrl)
                                    && !is_blocked_about_webui_url(effectiveUrl, /*hasCertificateWarning=*/false)
                                    && !RavelConfig::registrableDomainForUrl(effectiveUrl).isEmpty()
                                    && (!looksAuth || isCrossSite)) {
                                    QString spaceId;
                                    bool isPrivate = false;
                                    selfForPeek->resolvePeekTargetForTab(sourceId, spaceId, isPrivate);
                                    if (!(isPrivate && !selfForPeek->m_peekSupportsPrivate)) {
                                        selfForPeek->openLinkInPeek(
                                            effectiveUrl, linkNavigation, spaceId, isPrivate, srcTab->isEssential, sourceId);
                                        return;
                                    }
                                }
                            }
                        }
                    }
                    selfForPeek->openUrlFromSource(serialized, activate, sourceId, /*skipStartPage=*/false);
                },
                Qt::QueuedConnection);
        });
}

void TabManager::focusActiveWebView()
{
    if (auto const* active = tabById(m_activeTabId); active && active->readerState == QStringLiteral("on")) {
        emit readerFocusRequested(m_activeTabId);
        return;
    }
    if (auto const* active = tabById(m_activeTabId); active && !active->internalPage.isEmpty()) {
        emit internalPageFocusRequested(m_activeTabId);
        return;
    }
    if (auto* view = activeWebView()) {
        view->forceActiveFocus(Qt::OtherFocusReason);
        view->syncSystemFocus();
    }
}


void TabManager::setTabUrlForTesting(int tabId, QString const& url)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (m_tabs[row].url == url)
        return;
    automationPageChanging(tabId, url);
    m_tabs[row].url = url;
    if (m_tabs[row].readerState != QStringLiteral("off")) {
        if (stripUrlFragment(url) != m_tabs[row].readerUrlNoFragment)
            exitReaderMode(tabId, QStringLiteral("navigation"));
    }
    emitRowDataChanged(row, { UrlRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

void TabManager::setTabPresentationForTesting(int tabId, QString const& title, QString const& faviconSource)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (!title.isEmpty())
        m_tabs[row].title = title;
    if (!faviconSource.isEmpty())
        m_tabs[row].faviconSource = faviconSource;
    emitRowDataChanged(row, { TitleRole, FaviconSourceRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::bumpTabNavigationGenerationForTesting(int tabId)
{
    m_testNavGenOverrides[tabId] = m_testNavGenOverrides.value(tabId, 0) + 1;
}

void TabManager::fillAutofillCredential(
    int tabId,
    QString const& expectedOrigin,
    std::shared_ptr<CredentialSecret> secret,
    bool totpOnly,
    QString const& fieldKind,
    QString const& fieldToken,
    CredentialManager::FillDone done)
{
    using Outcome = CredentialManager::FillOutcome;
    auto const* entry = tabById(tabId);
    if (!entry || !entry->isLoaded || !entry->internalPage.isEmpty()) {
        done(Outcome::Failed, QStringLiteral("Tab is no longer active for autofill."));
        return;
    }
    if (isTabSandboxedSession(*entry)) {
        done(Outcome::AbortedOriginMismatch, QStringLiteral("Your saved logins are off in this Space."));
        return;
    }
    if (m_activeTabId != tabId) {
        done(Outcome::AbortedOriginMismatch, QStringLiteral("Switched away from tab before autofill completed."));
        return;
    }
    RavelWebViewItem* view = webViewForTab(tabId);
    if (!view || !view->hasLivePageView()) {
        done(Outcome::Failed, QStringLiteral("Page is not ready for autofill."));
        return;
    }
    // The view checks the origin of the frame the login box is in, and of every frame around it.
    view->fillCredentials(expectedOrigin, secret, totpOnly, fieldKind, fieldToken, std::move(done));
}

} // namespace Ravel
