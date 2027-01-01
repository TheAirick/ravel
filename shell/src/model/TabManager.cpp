#include "model/TabManager.h"
#include "model/TabManagerInternal.h"

#include "config/FallbackLauncher.h"
#include "config/ProblemReport.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialManager.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "model/SessionStore.h"
#include "model/UrlDisplayParts.h"

#include <LibWebView/Application.h>

#include <QClipboard>
#include <QMimeData>
#include <QDateTime>
#include <QGuiApplication>
#include <QWindow>
#include <QHash>
#include <QScopeGuard>
#include <QSet>
#include <QTimer>
#include <QVariantMap>

#include <algorithm>

namespace Ravel {

using namespace TabManagerInternal;

namespace {

constexpr int kAutoArchivePollIntervalMs = 5 * 60 * 1000;
constexpr int kArchiveNoticeDurationMs = 10 * 1000;
constexpr int kSessionAutoSaveDebounceMs = 300;


}

TabManager::TabManager(QObject* parent)
    : QAbstractListModel(parent)
    , m_sessionWriter(std::make_unique<SessionWriter>())
{
    WorkspaceEntry defaultSpace;
    defaultSpace.id = QStringLiteral("default");
    defaultSpace.name = QStringLiteral("Personal");
    defaultSpace.icon.clear();
    defaultSpace.accent = QColor();
    defaultSpace.lastActiveTabId = -1;
    defaultSpace.profileKey = QStringLiteral("space-default");
    m_workspaces.append(defaultSpace);
    m_currentWorkspaceId = defaultSpace.id;

    m_archiveNoticeTimer.setSingleShot(true);
    m_archiveNoticeTimer.setInterval(kArchiveNoticeDurationMs);
    connect(&m_archiveNoticeTimer, &QTimer::timeout, this, &TabManager::dismissArchiveNotice);

    m_tidyNoticeTimer.setSingleShot(true);
    m_tidyNoticeTimer.setInterval(kArchiveNoticeDurationMs);
    connect(&m_tidyNoticeTimer, &QTimer::timeout, this, &TabManager::dismissTidyNotice);

    m_autoArchiveTimer.setInterval(kAutoArchivePollIntervalMs);
    connect(&m_autoArchiveTimer, &QTimer::timeout, this, [this]() {
        runAutoArchivePass();
        emit structureChanged();
    });

    m_sessionSaveTimer.setSingleShot(true);
    m_sessionSaveTimer.setInterval(kSessionAutoSaveDebounceMs);
    connect(&m_sessionSaveTimer, &QTimer::timeout, this, [this]() {
        saveSessionInBackground();
    });
    m_startPageHandoffTimer.setSingleShot(true);
    m_startPageHandoffTimer.setInterval(1500);
    connect(&m_startPageHandoffTimer, &QTimer::timeout, this, &TabManager::finishStartPageHandoff);
    m_quitTimer.setSingleShot(true);
    connect(&m_quitTimer, &QTimer::timeout, this, &TabManager::onQuitTimeout);
    m_debugSessionSave = qEnvironmentVariableIntValue("RAVEL_DEBUG_SESSION_SAVE") > 0;

    m_activityTimer.setSingleShot(true);
    m_activityTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_activityTimer, &QTimer::timeout, this, &TabManager::publishSharingChange);
    m_sharingTimer.setInterval(1000);
    connect(&m_sharingTimer, &QTimer::timeout, this, [this] {
        refreshAutomationShares();
        if (m_sharingTimer.isActive())
            publishSharingChange();
    });
    connect(this, &TabManager::structureChanged, this, &TabManager::refreshAutomationShares);
    connect(this, &TabManager::structureChanged, this, &TabManager::returnTabsFromSplits);
    connect(this, &TabManager::structureChanged, this, &TabManager::syncCollapsedKeptTabs);
    connect(this, &TabManager::structureChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::activeTabChanged, this, [this] { setTabAttention(m_activeTabId, {}); });
    connect(this, &TabManager::activeTabChanged, this, &TabManager::scheduleSessionSave);
    // RAV-160: activeTabStateChanged fires on transient UI updates (hoveredUrl, loadProgress,
    // canGoBack/Forward, findInPage, fullscreen, zoom) that are not stored in session.json.
    // Persisted tab mutations already emit structureChanged/activeTabChanged/workspacesChanged.
    connect(this, &TabManager::structureChanged, this, [this]() {
        if (!m_structureChangeActiveTabOnly)
            emit activeSplitPanesChanged();
    });
    connect(this, &TabManager::activeTabChanged, this, &TabManager::activeSplitPanesChanged);
    connect(this, &TabManager::activeTabStateChanged, this, [this]() {
        if (activeTabIsSplit())
            emit activeSplitPanesChanged();
    });
    connect(this, &TabManager::splitRatiosChanged, this, &TabManager::activeSplitPanesChanged);
    connect(this, &TabManager::structureChanged, this, &TabManager::refreshActiveLayoutSignals);
    connect(this, &TabManager::activeTabChanged, this, &TabManager::refreshActiveLayoutSignals);
    connect(this, &TabManager::activeTabStateChanged, this, &TabManager::refreshActiveLayoutSignals);
    connect(this, &TabManager::pinnedCollapsedChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::activeWorkspaceChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::activeWorkspaceChanged, this, &TabManager::privateContextChanged);
    connect(this, &TabManager::workspacesChanged, this, &TabManager::privateContextChanged);
    connect(this, &TabManager::activeTabChanged, this, &TabManager::privateContextChanged);
    connect(this, &TabManager::workspacesChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::archiveNoticeChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::archiveChanged, this, &TabManager::scheduleSessionSave);

    if (qGuiApp)
        connect(qGuiApp, &QGuiApplication::focusWindowChanged, this, &TabManager::focusWindowChanged);

    connectConfigSignals();
}

QObject* TabManager::focusWindow() const
{
    return QGuiApplication::focusWindow();
}

void TabManager::connectConfigSignals()
{
    if (m_configChangedConn) {
        QObject::disconnect(m_configChangedConn);
        m_configChangedConn = {};
    }
    if (m_configSidebarWidthConn) {
        QObject::disconnect(m_configSidebarWidthConn);
        m_configSidebarWidthConn = {};
    }
    if (m_configSidebarCollapsedConn) {
        QObject::disconnect(m_configSidebarCollapsedConn);
        m_configSidebarCollapsedConn = {};
    }
    if (auto* cfg = effectiveConfig()) {
        m_lastAutomationSpaceConfigEnabled = cfg->automationSpaceEnabled();
        m_lastAutomationSpaceEffective = isAutomationSpaceEffectivelyEnabled();
        m_configChangedConn = QObject::connect(cfg, &RavelConfig::configChanged, this, [this]() {
            refreshAutomationShares();
            emit loginsPolicyAboutToApply();
            auto* curCfg = effectiveConfig();
            if (!curCfg || !curCfg->automationEnabled())
                clearAllAgentStates();
            syncAutomationSpaceState(/*createdOnEnableTransition=*/true);
            // Emit WorkspaceSandboxedRole updates for any Space whose effective logins mode changed
            // (including Automation Space when allow_agent_auth toggles while logins == "shared").
            // Sync privateSession synchronously on attached views so no request or read can observe
            // the stale session jar while waiting for QML bindings.
            QSet<QString> changedSpaces;
            QSet<QString> authRevokedSpaces;
            for (auto const& ws : m_workspaces) {
                bool const nowSandboxed = isWorkspaceSandboxed(ws.id);
                bool const prevSandboxed = m_lastWorkspaceSandboxed.value(ws.id, nowSandboxed);
                m_lastWorkspaceSandboxed.insert(ws.id, nowSandboxed);
                if (prevSandboxed != nowSandboxed) {
                    changedSpaces.insert(ws.id);
                    dismissWorkspaceMoveUndo();
                    dismissTidyNotice();
                    forgetArchivedTabsOf([&](QString const& id) { return id == ws.id; });
                    forgetClosedSteps([&](ClosedTabRecord const& rec) { return rec.workspaceId == ws.id; });
                    if (prevSandboxed && !nowSandboxed)
                        emit workspaceLeftSandbox(ws.id);
                }

                bool const nowAllowAuth = curCfg && curCfg->spaceAutomationAllowAuth(ws.id, ws.name);
                bool const prevAllowAuth = m_lastWorkspaceAllowAuth.value(ws.id, nowAllowAuth);
                m_lastWorkspaceAllowAuth.insert(ws.id, nowAllowAuth);
                if (prevAllowAuth && !nowAllowAuth)
                    authRevokedSpaces.insert(ws.id);
            }
            if (m_peekWebView && changedSpaces.contains(resolvedPeekWorkspaceId())) {
                m_peekWebView->unloadPageView();
                emit miniRavelPageMustClose();
            }
            QList<int> agentStateClearIds;
            for (int i = 0; i < m_tabs.size(); ++i) {
                int const tabId = m_tabs.at(i).id;
                QString const wsId = m_tabs.at(i).workspaceId;
                bool const isEssential = m_tabs.at(i).isEssential;
                if (isEssential && changedSpaces.contains(wsId) && isWorkspaceSandboxed(wsId)) {
                    m_tabs[i].workspaceId = defaultSharedWorkspaceId();
                    if (m_tabs[i].webView)
                        m_tabs[i].webView->setWorkspaceId(m_tabs.at(i).workspaceId);
                    emitRowDataChanged(i, { WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
                    continue;
                }
                bool const affectedBySpaceLogins = changedSpaces.contains(wsId);
                bool const wantSandboxed = isTabSandboxedSession(m_tabs.at(i));
                bool const viewMismatched = m_tabs.at(i).webView && m_tabs.at(i).webView->privateSession() != wantSandboxed;
                if (affectedBySpaceLogins || viewMismatched) {
                    unloadForSessionBoundary(tabId);
                    if (auto const* refreshed = tabById(tabId); refreshed && refreshed->webView && refreshed->webView->privateSession() != wantSandboxed)
                        refreshed->webView->setPrivateSession(wantSandboxed);
                    int const rowNow = findIndexById(tabId);
                    if (rowNow >= 0)
                        emitRowDataChanged(rowNow, { WorkspaceSandboxedRole });
                }
                if (!isEssential && authRevokedSpaces.contains(wsId)
                    && !isAutomationWorkspace(wsId) && !isWorkspaceSandboxed(wsId)) {
                    agentStateClearIds.append(tabId);
                }
            }
            for (int tid : agentStateClearIds) {
                setTabAgentActive(tid, false);
                setTabAgentBusy(tid, false);
                setTabAgentLive(tid, false);
            }
            if (!changedSpaces.isEmpty())
                emit structureChanged();
            if (auto const* ws = workspaceById(m_currentWorkspaceId);
                !ws || !ws->accent.isValid() || ws->accent.alpha() == 0) {
                emit activeWorkspaceChanged();
            }
            emit workspacesChanged();
        });
        resetWorkspacePolicySnapshots();
        m_configSidebarWidthConn = QObject::connect(cfg, &RavelConfig::sidebarWidthChanged, this, &TabManager::scheduleSessionSave);
        m_configSidebarCollapsedConn = QObject::connect(cfg, &RavelConfig::sidebarCollapsedChanged, this, &TabManager::scheduleSessionSave);
    }
}

TabManager::~TabManager()
{
    m_sessionSaveTimer.stop();
    m_autoArchiveTimer.stop();
    m_archiveNoticeTimer.stop();
    m_tidyNoticeTimer.stop();
    m_quitTimer.stop();
    for (PendingTabClose const& pending : std::as_const(m_pendingTabCloses)) {
        if (pending.timer) {
            pending.timer->stop();
            delete pending.timer.data();
        }
    }
    m_pendingTabCloses.clear();
    if (m_boundToWebApp) {
        CredentialManager::instance()->setIsTabSandboxedCallback({});
        RavelWebViewItem::setNewWebViewCallback({});
        RavelWebViewItem::setCrossSiteLinkInterceptCallback({});
        RavelWebViewItem::clearStagingNewTabViews();
        if (WebView::Application::is_initialized()) {
            RavelWebApplication::the().set_open_url_in_new_tab_handler({});
            RavelWebApplication::the().set_open_navigation_in_new_tab_handler({});
        }
    }
    for (auto& tab : m_tabs)
        disconnectTabConnections(tab);
    disconnect();
    m_tabs.drainRetired();
    m_groups.drainRetired();
    m_stacks.drainRetired();
    m_splitGroups.drainRetired();
    m_workspaces.drainRetired();
}

RavelConfig* TabManager::effectiveConfig() const
{
    return m_configOverride ? m_configOverride.data() : RavelConfig::instance();
}

void TabManager::setConfigForTesting(RavelConfig* cfg)
{
    m_configOverride = cfg;
    connectConfigSignals();
    migrateLegacySpaceAutomationKeys();
    syncAutomationSpaceState(/*createdOnEnableTransition=*/false);
    emit activeWorkspaceChanged();
    emit structureChanged();
}

int TabManager::rowCount(QModelIndex const& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(m_tabs.size());
}

QVariant TabManager::data(QModelIndex const& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_tabs.size())
        return {};

    TabEntry const& tab = m_tabs.at(index.row());
    switch (role) {
    case TabIdRole:
        return tab.id;
    case TitleRole:
        return tab.title;
    case UrlRole:
        return tab.url;
    case InitialUrlRole:
        return tab.initialUrl;
    case SkipStartPageRole:
        return tab.skipStartPage;
    case IsLoadingRole:
        return tab.isLoading;
    case LoadProgressRole:
        return tab.loadProgress;
    case CanGoBackRole:
        return tab.canGoBack;
    case CanGoForwardRole:
        return tab.canGoForward;
    case FaviconSourceRole:
        return tab.faviconSource;
    case ThemeColorRole:
        return tab.themeColor;
    case HoveredUrlRole:
        return tab.hoveredUrl;
    case IsActiveRole:
        return tab.isActive;
    case IsLoadedRole:
        return tab.isLoaded;
    case IsAudibleRole:
        return tab.isAudible;
    case IsMutedRole:
        return tab.isMuted;
    case IsInPipRole:
        return tab.isInPip;
    case InMiniRavelRole:
        return tab.inMiniRavel;
    case RecentlySpawnedRole:
        return tab.recentlySpawned;
    case IsEssentialRole:
        return tab.isEssential;
    case IsPinnedRole:
        return tab.isPinned;
    case StackIdRole:
        return tab.stackId;
    case SplitGroupIdRole:
        return tab.splitGroupId;
    case GroupIdRole:
        return tab.groupId;
    case WorkspaceIdRole:
        return tab.workspaceId;
    case WorkspaceProfileKeyRole:
        return profileKeyForWorkspace(tab.workspaceId);
    case InternalPageRole:
        return tab.internalPage;
    case LifecycleStateRole:
        return lifecycleStateToString(tab.lifecycleState);
    case AgentActiveRole:
        return tab.agentActive;
    case AgentPausedRole:
        return tab.agentPaused;
    case AgentOpenedRole:
        return tab.agentOpened;
    case AgentLiveRole:
        return tab.agentLive;
    case LeftForUserRole:
        return tab.leftForUser;
    case LeftByAgentRole:
        return tab.leftByAgent;
    case WorkspaceSandboxedRole:
        return isTabSandboxedSession(tab);
    case PaneIndexRole:
        return paneIndexForTab(tab.id);
    case ReaderStateRole:
        return tab.readerState;
    case ReaderOnRole:
        return tab.readerState == QStringLiteral("on");
    case IsDraftRole:
        return tab.isDraftTab;
    case ZoomLevelRole:
        return tab.zoomLevel;
    default:
        return {};
    }
}

QHash<int, QByteArray> TabManager::roleNames() const
{
    return {
        { TabIdRole, QByteArrayLiteral("tabId") },
        { TitleRole, QByteArrayLiteral("title") },
        { UrlRole, QByteArrayLiteral("url") },
        { InitialUrlRole, QByteArrayLiteral("initialUrl") },
        { SkipStartPageRole, QByteArrayLiteral("skipStartPage") },
        { IsLoadingRole, QByteArrayLiteral("isLoading") },
        { LoadProgressRole, QByteArrayLiteral("loadProgress") },
        { CanGoBackRole, QByteArrayLiteral("canGoBack") },
        { CanGoForwardRole, QByteArrayLiteral("canGoForward") },
        { FaviconSourceRole, QByteArrayLiteral("faviconSource") },
        { ThemeColorRole, QByteArrayLiteral("themeColor") },
        { HoveredUrlRole, QByteArrayLiteral("hoveredUrl") },
        { IsActiveRole, QByteArrayLiteral("isActive") },
        { IsLoadedRole, QByteArrayLiteral("isLoaded") },
        { IsAudibleRole, QByteArrayLiteral("isAudible") },
        { IsMutedRole, QByteArrayLiteral("isMuted") },
        { IsInPipRole, QByteArrayLiteral("isInPip") },
        { InMiniRavelRole, QByteArrayLiteral("inMiniRavel") },
        { RecentlySpawnedRole, QByteArrayLiteral("recentlySpawned") },
        { IsEssentialRole, QByteArrayLiteral("isEssential") },
        { IsPinnedRole, QByteArrayLiteral("isPinned") },
        { StackIdRole, QByteArrayLiteral("stackId") },
        { SplitGroupIdRole, QByteArrayLiteral("splitGroupId") },
        { GroupIdRole, QByteArrayLiteral("groupId") },
        { WorkspaceIdRole, QByteArrayLiteral("workspaceId") },
        { WorkspaceProfileKeyRole, QByteArrayLiteral("workspaceProfileKey") },
        { InternalPageRole, QByteArrayLiteral("internalPage") },
        { LifecycleStateRole, QByteArrayLiteral("lifecycleState") },
        { AgentActiveRole, QByteArrayLiteral("agentActive") },
        { AgentPausedRole, QByteArrayLiteral("agentPaused") },
        { AgentOpenedRole, QByteArrayLiteral("agentOpened") },
        { AgentLiveRole, QByteArrayLiteral("agentLive") },
        { LeftForUserRole, QByteArrayLiteral("leftForUser") },
        { LeftByAgentRole, QByteArrayLiteral("leftByAgent") },
        { WorkspaceSandboxedRole, QByteArrayLiteral("workspaceSandboxed") },
        { PaneIndexRole, QByteArrayLiteral("paneIndex") },
        { ReaderStateRole, QByteArrayLiteral("readerState") },
        { ReaderOnRole, QByteArrayLiteral("readerOn") },
        { IsDraftRole, QByteArrayLiteral("isDraft") },
        { ZoomLevelRole, QByteArrayLiteral("zoomLevel") },
    };
}

int TabManager::findIndexById(int tabId) const
{
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs.at(i).id == tabId)
            return i;
    }
    return -1;
}

TabEntry* TabManager::mutableTabById(int tabId)
{
    int const idx = findIndexById(tabId);
    return idx >= 0 ? &m_tabs[idx] : nullptr;
}

int TabManager::findGroupIndexById(QString const& groupId) const
{
    if (groupId.isEmpty())
        return -1;
    for (int i = 0; i < m_groups.size(); ++i) {
        if (m_groups.at(i).id == groupId)
            return i;
    }
    return -1;
}

TabGroupEntry* TabManager::mutableGroupById(QString const& groupId)
{
    int const idx = findGroupIndexById(groupId);
    return idx >= 0 ? &m_groups[idx] : nullptr;
}

TabGroupEntry const* TabManager::groupById(QString const& groupId) const
{
    int const idx = findGroupIndexById(groupId);
    return idx >= 0 ? &m_groups.at(idx) : nullptr;
}

int TabManager::findStackIndexById(QString const& stackId) const
{
    if (stackId.isEmpty())
        return -1;
    for (int i = 0; i < m_stacks.size(); ++i) {
        if (m_stacks.at(i).id == stackId)
            return i;
    }
    return -1;
}

TabStackEntry* TabManager::mutableStackById(QString const& stackId)
{
    int const idx = findStackIndexById(stackId);
    return idx >= 0 ? &m_stacks[idx] : nullptr;
}

TabStackEntry const* TabManager::stackById(QString const& stackId) const
{
    int const idx = findStackIndexById(stackId);
    return idx >= 0 ? &m_stacks.at(idx) : nullptr;
}

int TabManager::findSplitGroupIndexById(QString const& splitGroupId) const
{
    if (splitGroupId.isEmpty())
        return -1;
    for (int i = 0; i < m_splitGroups.size(); ++i) {
        if (m_splitGroups.at(i).id == splitGroupId)
            return i;
    }
    return -1;
}

SplitGroupEntry* TabManager::mutableSplitGroupById(QString const& splitGroupId)
{
    int const idx = findSplitGroupIndexById(splitGroupId);
    return idx >= 0 ? &m_splitGroups[idx] : nullptr;
}

SplitGroupEntry const* TabManager::splitGroupById(QString const& splitGroupId) const
{
    int const idx = findSplitGroupIndexById(splitGroupId);
    return idx >= 0 ? &m_splitGroups.at(idx) : nullptr;
}

int TabManager::findWorkspaceIndexById(QString const& workspaceId) const
{
    if (workspaceId.isEmpty())
        return -1;
    for (int i = 0; i < m_workspaces.size(); ++i) {
        if (m_workspaces.at(i).id == workspaceId)
            return i;
    }
    return -1;
}

WorkspaceEntry* TabManager::mutableWorkspaceById(QString const& workspaceId)
{
    int const idx = findWorkspaceIndexById(workspaceId);
    return idx >= 0 ? &m_workspaces[idx] : nullptr;
}

WorkspaceEntry const* TabManager::workspaceById(QString const& workspaceId) const
{
    int const idx = findWorkspaceIndexById(workspaceId);
    return idx >= 0 ? &m_workspaces.at(idx) : nullptr;
}

int TabManager::workspaceTabCount(QString const& workspaceId) const
{
    int count = 0;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == workspaceId)
            ++count;
    }
    return count;
}

qint64 TabManager::nextActivationTimestamp()
{
    qint64 const now = QDateTime::currentMSecsSinceEpoch();
    m_lastActivationStamp = std::max(now, m_lastActivationStamp + 1);
    return m_lastActivationStamp;
}

TabEntry const* TabManager::tabAt(int index) const
{
    if (index < 0 || index >= m_tabs.size())
        return nullptr;
    return &m_tabs.at(index);
}

TabEntry const* TabManager::tabById(int tabId) const
{
    int const idx = findIndexById(tabId);
    return idx >= 0 ? &m_tabs.at(idx) : nullptr;
}

int TabManager::indexOfTab(int tabId) const
{
    return findIndexById(tabId);
}

int TabManager::activeIndex() const
{
    return findIndexById(m_activeTabId);
}

QString TabManager::activeTitle() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->title : QString();
}

QString TabManager::activeUrl() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->url : QString();
}

QString TabManager::activeInternalPage() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->internalPage : QString();
}

bool TabManager::activeIsLoaded() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->isLoaded : false;
}

bool TabManager::activeIsLoading() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->isLoading : false;
}

qreal TabManager::activeLoadProgress() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->loadProgress : 0.0;
}

bool TabManager::activeCanGoBack() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab)
        return false;
    // RAV-51 §3.2: one Back for Settings; the sidebar mirrors the page header.
    if (tab->settingsLocalBack && tab->internalPage == QStringLiteral("settings"))
        return true;
    return tab->canGoBack;
}

bool TabManager::activeCanGoForward() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->canGoForward : false;
}

QString TabManager::activeHoveredUrl() const
{
    auto const* tab = tabById(activeHoveredTabId());
    return tab ? tab->hoveredUrl : QString();
}

int TabManager::activeHoveredTabId() const
{
    QString const activeSplitId = activeSplitGroupId();
    if (!activeSplitId.isEmpty()) {
        if (auto const* sg = splitGroupById(activeSplitId)) {
            if (m_hoveredPaneTabId >= 0 && sg->paneTabIds.contains(m_hoveredPaneTabId)) {
                if (auto const* hoveredTab = tabById(m_hoveredPaneTabId); hoveredTab && !hoveredTab->hoveredUrl.isEmpty())
                    return hoveredTab->id;
            }
            if (auto const* active = tabById(m_activeTabId); active && !active->hoveredUrl.isEmpty())
                return active->id;
            for (int paneId : sg->paneTabIds) {
                if (auto const* pane = tabById(paneId); pane && !pane->hoveredUrl.isEmpty())
                    return pane->id;
            }
        }
    }
    return m_activeTabId;
}

QString TabManager::activePresentationMode() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->presentationMode : QStringLiteral("none");
}

bool TabManager::activeHtmlFullscreen() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->htmlFullscreen : false;
}

double TabManager::activeZoomLevel() const
{
    return tabZoomLevel(m_activeTabId);
}

double TabManager::tabZoomLevel(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || !tab->internalPage.isEmpty())
        return RavelWebViewItem::kDefaultZoomLevel;
    return tab->webView ? tab->webView->zoomLevel() : tab->zoomLevel;
}

void TabManager::syncTabZoomLevel(int tabId, double zoomLevel)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (std::abs(m_tabs[row].zoomLevel - zoomLevel) < 0.001)
        return;
    m_tabs[row].zoomLevel = zoomLevel;
    emitRowDataChanged(row, { ZoomLevelRole });
    emit tabZoomChanged(tabId, zoomLevel);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

int TabManager::activeFindMatchIndex() const
{
    auto* view = activeWebView();
    return view ? view->findMatchIndex() : -1;
}

int TabManager::activeFindMatchCount() const
{
    auto* view = activeWebView();
    return view ? view->findMatchCount() : 0;
}

QString TabManager::activeSplitGroupId() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab || tab->splitGroupId.isEmpty())
        return {};
    auto const* sg = splitGroupById(tab->splitGroupId);
    if (!sg || sg->paneTabIds.size() < 2)
        return {};
    return sg->id;
}

bool TabManager::activeTabIsSplit() const
{
    return !activeSplitGroupId().isEmpty();
}

SplitLayout TabManager::shownSplitLayout(SplitLayout const& layout) const
{
    return layout.only([this](int id) {
        auto const* pane = tabById(id);
        return pane && pane->isLoaded;
    });
}

// What the canvas draws: for each page its share of its line, and its line's share of the split.
QVariantList TabManager::panesOnScreen(SplitLayout const& shown) const
{
    QVariantList out;
    for (int i = 0; i < shown.count(); ++i) {
        int const id = shown.paneTabIds.at(i);
        auto const* tab = tabById(id);
        if (!tab)
            continue;
        int const line = shown.lineOf(id);
        out.append(QVariantMap {
            { QStringLiteral("tabId"), id },
            { QStringLiteral("ratio"), shown.paneRatios.at(i) },
            { QStringLiteral("line"), line },
            { QStringLiteral("lineRatio"), shown.lineRatios.at(line) },
            { QStringLiteral("columns"), shown.columns },
            { QStringLiteral("paneIndex"), i },
            { QStringLiteral("paneCount"), shown.count() },
            { QStringLiteral("isActivePane"), id == m_activeTabId },
            { QStringLiteral("lastUsed"), tab->lastVisitedMs },
            { QStringLiteral("title"), tab->title },
            { QStringLiteral("url"), tab->url },
            { QStringLiteral("faviconSource"), tab->faviconSource },
            { QStringLiteral("isLoading"), tab->isLoading },
            { QStringLiteral("isLoaded"), tab->isLoaded },
        });
    }
    return out;
}

// The page or pages in front. Only the awake pages of a split are drawn: the others take the room of one
// that is unloaded, which stays in the split and dimmed in the sidebar (RAV-29). With all of them
// unloaded, the active one shows its sleeping card.
SplitLayout TabManager::frontLayout() const
{
    auto const* active = tabById(m_activeTabId);
    if (!active)
        return {};
    if (auto const* sg = active->splitGroupId.isEmpty() ? nullptr : splitGroupById(active->splitGroupId)) {
        if (SplitLayout const shown = shownSplitLayout(*sg); shown.count() > 0)
            return shown;
    }
    return SplitLayout::row({ active->id });
}

QVariantList TabManager::activeSplitPanes() const
{
    return panesOnScreen(frontLayout());
}

QVariantList TabManager::activeSplitPaneIds() const
{
    QVariantList ids;
    for (int const id : frontLayout().paneTabIds)
        ids.append(id);
    return ids;
}

int TabManager::paneIndexForTab(int tabId) const
{
    if (tabId < 0)
        return -1;
    if (activeHtmlFullscreen())
        return (m_activeTabId == tabId) ? 0 : -1;
    QVariantList const ids = activeSplitPaneIds();
    if (ids.size() < 2)
        return (m_activeTabId == tabId) ? 0 : -1;
    for (int i = 0; i < ids.size(); ++i) {
        if (ids.at(i).toInt() == tabId)
            return i;
    }
    return -1;
}

void TabManager::refreshActiveLayoutSignals()
{
    if (m_refreshingLayoutSignals) {
        m_layoutRefreshPending = true;
        return;
    }
    m_refreshingLayoutSignals = true;
    do {
        m_layoutRefreshPending = false;
        QVariantList const nextIds = activeSplitPaneIds();
        if (nextIds != m_cachedActiveSplitPaneIds) {
            m_cachedActiveSplitPaneIds = nextIds;
            emit activeSplitPaneIdsChanged();
        }
        bool const nextFs = activeHtmlFullscreen();
        if (nextFs != m_cachedActiveHtmlFullscreen) {
            m_cachedActiveHtmlFullscreen = nextFs;
            emit activeHtmlFullscreenChanged();
        }
        QHash<int, int> nextVisiblePanes;
        if (nextFs || nextIds.size() < 2) {
            if (m_activeTabId >= 0)
                nextVisiblePanes.insert(m_activeTabId, 0);
        } else {
            nextVisiblePanes.reserve(nextIds.size());
            for (int i = 0; i < nextIds.size(); ++i)
                nextVisiblePanes.insert(nextIds.at(i).toInt(), i);
        }
        if (nextVisiblePanes != m_cachedPaneIndices) {
            QVector<int> changedTabIds;
            for (auto it = m_cachedPaneIndices.cbegin(); it != m_cachedPaneIndices.cend(); ++it) {
                if (nextVisiblePanes.value(it.key(), -1) != it.value())
                    changedTabIds.append(it.key());
            }
            for (auto it = nextVisiblePanes.cbegin(); it != nextVisiblePanes.cend(); ++it) {
                if (m_cachedPaneIndices.value(it.key(), -1) != it.value())
                    changedTabIds.append(it.key());
            }
            m_cachedPaneIndices = std::move(nextVisiblePanes);
            for (int tid : changedTabIds) {
                int const row = findIndexById(tid);
                if (row >= 0 && row < m_tabs.size())
                    emitRowDataChanged(row, { PaneIndexRole });
            }
        }
    } while (m_layoutRefreshPending);
    m_refreshingLayoutSignals = false;
}

RavelWebViewItem* TabManager::activeWebView() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->webView.data() : nullptr;
}

void TabManager::setPinnedCollapsed(bool collapsed)
{
    if (m_pinnedCollapsed == collapsed)
        return;
    m_pinnedCollapsed = collapsed;
    emit pinnedCollapsedChanged();
    emit structureChanged();
}

void TabManager::togglePinnedCollapsed()
{
    setPinnedCollapsed(!m_pinnedCollapsed);
}

int TabManager::pinnedCount() const
{
    int count = 0;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && tab.isPinned)
            ++count;
    }
    return count;
}

int TabManager::todayCount() const
{
    int count = 0;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned && !tab.awayInMiniRavel())
            ++count;
    }
    return count;
}

int TabManager::createTabInternal(CreateTabOptions const& opts)
{
    // Ask before allocating an ID or calculating insertion positions. Making room
    // can itself move the primary window's page into a tab.
    if (opts.miniRavelLink && !admitMiniRavel())
        return -1;
    bool const shouldActivate = opts.activate && !opts.startUnloaded;
    int insertIdx = opts.insertIndex;
    if (shouldActivate && !opts.isDraftTab)
        removeUntouchedDraftTabs(insertIdx >= 0 ? &insertIdx : nullptr);

    int row = (insertIdx < 0 || insertIdx > m_tabs.size())
        ? static_cast<int>(m_tabs.size())
        : insertIdx;

    if (shouldActivate && m_activeTabId >= 0)
        exitTabHtmlFullscreen(m_activeTabId);
    int const prevActiveRow = shouldActivate ? findIndexById(m_activeTabId) : -1;
    int const prevNonDraftId = (prevActiveRow >= 0 && !m_tabs.at(prevActiveRow).isDraftTab)
        ? m_tabs.at(prevActiveRow).id
        : -1;
    int const savedDraftReturn = m_draftReturnTabId;

    TabEntry entry;
    entry.id = m_nextTabId++;
    entry.initialUrl = opts.url.trimmed();
    entry.url = entry.initialUrl;
    if (!opts.titleOverride.isEmpty()) {
        entry.title = opts.titleOverride;
    } else {
        entry.title = entry.initialUrl.isEmpty() ? QStringLiteral("New Tab") : displayHostForUrl(entry.initialUrl);
        if (entry.title.isEmpty())
            entry.title = QStringLiteral("New Tab");
    }
    if (!opts.faviconOverride.isEmpty())
        entry.faviconSource = opts.faviconOverride;
    entry.skipStartPage = opts.skipStartPage;
    entry.isActive = shouldActivate;
    entry.isLoaded = !opts.startUnloaded;
    entry.explicitlyUnloaded = opts.startUnloaded;
    entry.lifecycleState = opts.startUnloaded
        ? LifecycleState::Discarded
        : (shouldActivate ? LifecycleState::Active : LifecycleState::Awake);
    entry.isEssential = opts.isEssential;
    entry.isDraftTab = opts.isDraftTab;
    entry.automationUserOnly = opts.automationUserOnly || m_grants.contains("folder:" + opts.groupId)
        || m_researchOwners.contains(opts.groupId);
    entry.agentOpened = opts.agentOpened;
    entry.leftForUser = opts.leftForUser;
    entry.leftByAgent = opts.leftByAgent;
    entry.isMuted = opts.isMuted;
    entry.isPinned = opts.isEssential ? false : opts.isPinned;
    entry.groupId = opts.isEssential ? QString() : opts.groupId;
    entry.workspaceId = opts.workspaceId.isEmpty() ? m_currentWorkspaceId : opts.workspaceId;
    entry.spawnedFromTabId = opts.spawnedFromTabId;
    entry.recentlySpawned = opts.recentlySpawned && !shouldActivate;
    // RAV-67: keep monotonic lastActivatedMs for Recent sort and Palette ranking,
    // while userVisited/lastVisitedMs govern MRU close fallback.
    qint64 const stamp = nextActivationTimestamp();
    entry.lastActivatedMs = stamp;
    entry.lastUsedMs = (shouldActivate && !opts.isDraftTab) ? stamp : 0;
    entry.userVisited = shouldActivate && !opts.isDraftTab;
    entry.lastVisitedMs = entry.userVisited ? stamp : 0;
    entry.lastActiveMs = QDateTime::currentMSecsSinceEpoch();
    entry.lastIdleSinceMs = entry.lastActiveMs;
    applyInternalPageDefaults(entry);
    if (opts.miniRavelLink && entry.internalPage.isEmpty()) {
        entry.miniRavelLink = true;
        entry.inMiniRavel = true;
        entry.miniRavelAddress = entry.initialUrl;
        entry.explicitlyUnloaded = false;
        entry.lastUsedMs = stamp;
        m_miniRavelTabs.insert(entry.id);
        scheduleMiniRavelsChanged();
    }

    if (shouldActivate && prevActiveRow >= 0) {
        m_tabs[prevActiveRow].isActive = false;
        m_tabs[prevActiveRow].lastIdleSinceMs = QDateTime::currentMSecsSinceEpoch();
        if (m_tabs[prevActiveRow].lifecycleState == LifecycleState::Active)
            m_tabs[prevActiveRow].lifecycleState = m_tabs[prevActiveRow].isLoaded ? LifecycleState::Awake : LifecycleState::Discarded;
        emitRowDataChanged(prevActiveRow, { IsActiveRole, LifecycleStateRole });
    }

    if (opts.requestedMode && !opts.folderHandle.isEmpty()) {
        AgentMode const ceiling = resolvedFolderAgentMode(entry.workspaceId, entry.groupId);
        if (agentModeMaxBackingRank(*opts.requestedMode) > agentModeMaxBackingRank(ceiling))
            return -1;
    }
    if (!opts.folderHandle.isEmpty() && !admitNewFolderTab(entry, opts))
        return -1;
    if ((opts.requestedMode || m_agentModesEnabled) && entry.researchJob && isAutomationWorkspace(entry.workspaceId)) {
        entry.agentModeOverride = opts.requestedMode;
        // Reserve before publication. The shell cannot use a signed-out
        // snapshot as a credential-bearing page. No implicit engine wake.
        entry.agentPage.emplace();
        entry.isLoaded = false;
        entry.explicitlyUnloaded = true;
        entry.lifecycleState = LifecycleState::Discarded;
    }
    if (opts.askedByPerson)
        RavelWebViewItem::expectLoadAskedByPerson(entry.id);
    row = std::clamp<int>(row, 0, m_tabs.size());
    beginInsertRows(QModelIndex(), row, row);
    m_tabs.insert(row, entry);
    endInsertRows();

    if (entry.isEssential && tabById(entry.id))
        m_essentialSlots.append(essential_tab_slot_key(entry.id));

    emit countChanged();
    if (!tabById(entry.id))
        return -1;

    if (shouldActivate) {
        m_startPageHandoffTimer.stop();
        m_activeTabId = entry.id;
        recordActiveTabInCollapsedAncestors(entry.id);
        if (!entry.isEssential && !entry.isDraftTab) {
            if (auto* ws = mutableWorkspaceById(entry.workspaceId))
                ws->lastActiveTabId = entry.id;
        }
        bool stateChanged = false;
        if (opts.isDraftTab) {
            if (m_startPageState != QLatin1String("draft") || m_quietResting) {
                m_startPageState = QStringLiteral("draft");
                m_quietResting = false;
                stateChanged = true;
            }
        } else {
            m_previousVisitedTabId = (prevNonDraftId >= 0) ? prevNonDraftId : savedDraftReturn;
            if (m_startPageState != QLatin1String("none") || m_draftReturnTabId != -1 || m_quietResting) {
                m_startPageState = QStringLiteral("none");
                m_draftReturnTabId = -1;
                m_quietResting = false;
                stateChanged = true;
            }
        }
        emit activeTabChanged();
        emit activeTabStateChanged();
        if (stateChanged)
            emit startPageStateChanged();
    }

    emit workspacesChanged();
    emit structureChanged();
    emit tabCreated(entry.id, shouldActivate);

    if (entry.recentlySpawned) {
        int const spawnedId = entry.id;
        emit tabSpawnedInBackground(spawnedId);
        QPointer<TabManager> self(this);
        QTimer::singleShot(650, this, [self, spawnedId]() {
            if (!self)
                return;
            int const idx = self->findIndexById(spawnedId);
            if (idx < 0 || !self->m_tabs[idx].recentlySpawned)
                return;
            self->m_tabs[idx].recentlySpawned = false;
            self->emitRowDataChanged(idx, { RecentlySpawnedRole });
            emit self->structureChanged();
        });
    }

    return entry.id;
}

int TabManager::createTab(QString const& url, bool activate, int insertIndex, bool skipStartPage, bool askedByPerson)
{
    CreateTabOptions opts;
    opts.askedByPerson = askedByPerson;
    opts.url = url;
    opts.activate = activate;
    opts.insertIndex = insertIndex;
    opts.skipStartPage = skipStartPage;
    opts.workspaceId = m_currentWorkspaceId;
    return createTabInternal(opts);
}

int TabManager::openProblemReport(QString const& url)
{
    // No source tab, opener, routing rule, or inherited private session.
    if (!ProblemReport::isDraft(url))
        return -1;
    QString const space = defaultSharedWorkspaceId();
    if (space.isEmpty()) {
        emit internalPageErrorToast(tr("To report a problem, open a Space that shares your logins."));
        return -1;
    }
    int const id = createTabInWorkspace(space, url, true);
    if (id >= 0)
        emit problemReportOpened();
    return id;
}

int TabManager::createTabInWorkspace(QString const& workspaceId, QString const& url, bool activate)
{
    QString targetWorkspaceId = m_currentWorkspaceId;
    if (!workspaceId.isEmpty() && findWorkspaceIndexById(workspaceId) >= 0)
        targetWorkspaceId = workspaceId;

    bool const needsSwitch = (targetWorkspaceId != m_currentWorkspaceId);
    CreateTabOptions opts;
    opts.url = url;
    opts.activate = activate && !needsSwitch;
    opts.skipStartPage = !url.trimmed().isEmpty();
    opts.workspaceId = targetWorkspaceId;

    int const createdTabId = createTabInternal(opts);
    if (createdTabId < 0)
        return -1;

    if (needsSwitch && activate) {
        if (auto* targetWs = mutableWorkspaceById(targetWorkspaceId))
            targetWs->lastActiveTabId = createdTabId;
        switchWorkspace(targetWorkspaceId);
    }
    return createdTabId;
}

bool TabManager::copyTextToClipboard(QString const& text) const
{
    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;
    auto* mime = new QMimeData;
    mime->setText(text);
    if (isActiveContextSandboxed() || isPeekViewPrivate())
        mime->setData("x-kde-passwordManagerHint", "secret");
    clipboard->setMimeData(mime, QClipboard::Clipboard);
    return true;
}

void TabManager::requestOpenInPeek(QString const& url, bool focusUrl)
{
    RavelWebViewItem::setPendingPeekNavigation(url, nullptr, false);
    m_pendingPeekFromEssential = false;
    emit openInPeekRequested(url, focusUrl);
}

void TabManager::requestOpenInPeekForSpace(
    QString const& url,
    bool focusUrl,
    QString const& workspaceId,
    bool isPrivate,
    bool fromEssential,
    bool askedByPerson)
{
    RavelWebViewItem::setPendingPeekNavigation(url, nullptr, isPrivate);
    if (askedByPerson)
        expectPeekLoadAskedByPerson();
    m_pendingPeekFromEssential = fromEssential;
    emit openInPeekForSpaceRequested(url, focusUrl, workspaceId, isPrivate);
}

void TabManager::expectPeekLoadAskedByPerson()
{
    RavelWebViewItem::expectLoadAskedByPerson(-1);
}

void TabManager::openLinkInPeek(
    QString const& url,
    RavelWebViewItem::LinkNavigation navigation,
    QString const& workspaceId,
    bool isPrivate,
    bool fromEssential, int sourceTabId)
{
    RavelWebViewItem::setPendingPeekNavigation(url, std::move(navigation), isPrivate);
    m_pendingPeekFromEssential = fromEssential;
    emit openInPeekForSpaceRequested(url, false, workspaceId, isPrivate);
    emit linkRoutedToMiniRavel(sourceTabId);
}

bool TabManager::takePendingPeekFromEssential()
{
    bool const val = m_pendingPeekFromEssential;
    m_pendingPeekFromEssential = false;
    return val;
}

bool TabManager::isActiveContextSandboxed() const
{
    if (isWorkspaceSandboxed(m_currentWorkspaceId))
        return true;
    if (auto const* active = tabById(m_activeTabId))
        return isTabSandboxedSession(*active);
    return false;
}

void TabManager::resolvePeekTargetForTab(int sourceTabId, QString& spaceIdOut, bool& isPrivateOut) const
{
    if (sourceTabId >= 0) {
        if (auto const* src = tabById(sourceTabId)) {
            spaceIdOut = workspaceIdForTab(src->id);
            isPrivateOut = (src->webView && src->webView->isPageViewPrivate())
                || isTabSandboxedSession(*src);
            return;
        }
    }
    spaceIdOut = m_currentWorkspaceId;
    isPrivateOut = isActiveContextSandboxed();
}

void TabManager::openInPeekFromSource(QString const& url, bool focusUrl, int sourceTabId)
{
    QString const trimmed = url.trimmed();
    if ((trimmed.isEmpty() && !focusUrl)
        || (!trimmed.isEmpty() && (isInternalUrl(trimmed) || is_blocked_about_webui_url(trimmed, /*hasCertificateWarning=*/false)))) {
        return;
    }

    QString spaceId;
    bool isPrivate = false;
    bool fromEssential = false;
    if (sourceTabId >= 0) {
        if (auto const* src = tabById(sourceTabId))
            fromEssential = src->isEssential;
    }
    resolvePeekTargetForTab(sourceTabId, spaceId, isPrivate);
    requestOpenInPeekForSpace(trimmed, focusUrl, spaceId, isPrivate, fromEssential);
}

void TabManager::setPeekSupportsPrivate(bool supported)
{
    if (m_peekSupportsPrivate == supported)
        return;
    m_peekSupportsPrivate = supported;
    emit peekSupportsPrivateChanged();
}

bool TabManager::isTabPinned(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && !tab->isEssential && tab->isPinned;
}

bool TabManager::isTabAgentDriven(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab)
        return false;
    if (tab->agentActive || tab->agentOpened || tab->agentLive || tab->agentBusy)
        return true;
    return tab->webView && tab->webView->recentAutomationInput();
}

bool TabManager::maybeRouteCrossSiteLinkToPeek(
    int sourceTabId,
    QString const& targetUrl,
    RavelWebViewItem::LinkNavigation navigation)
{
    // Links in a page that is already in Mini Ravel stay in it, as for pages that started there. Not in
    // an Essential, which never leaves its own page (RAV-210): Mini Ravel puts it back in its tile
    // before it shows the link.
    if (auto const* shown = tabById(sourceTabId); shown && isTabInMiniRavel(sourceTabId) && !shown->isEssential)
        return false;
    if (sourceTabId < 0 || isInternalUrl(targetUrl) || is_blocked_about_webui_url(targetUrl, /*hasCertificateWarning=*/false))
        return false;
    auto const* cfg = effectiveConfig();
    if (!cfg || !cfg->peekEnabled())
        return false;
    if (isTabAgentDriven(sourceTabId))
        return false;

    auto const* sourceTab = tabById(sourceTabId);
    if (!sourceTab)
        return false;
    QString const sourceUrl = (sourceTab->webView && !sourceTab->webView->url().isEmpty())
        ? sourceTab->webView->url()
        : sourceTab->url;
    QString const unwrapped = RavelConfig::unwrapCrossSiteRedirectWrapper(sourceUrl, targetUrl);
    QString const effectiveUrl = unwrapped.isEmpty() ? targetUrl : unwrapped;
    if (isInternalUrl(effectiveUrl) || is_blocked_about_webui_url(effectiveUrl, /*hasCertificateWarning=*/false))
        return false;
    if (!RavelConfig::isCrossSiteWebNavigation(sourceUrl, effectiveUrl))
        return false;
    bool const isPinnedOrEssential = sourceTab->isEssential || sourceTab->isPinned;
    bool const fromEssential = sourceTab->isEssential;
    if (cfg->effectiveCrossSiteLinkBehavior(sourceUrl, isPinnedOrEssential) != QStringLiteral("peek"))
        return false;

    QString spaceId;
    bool isPrivate = false;
    resolvePeekTargetForTab(sourceTab->id, spaceId, isPrivate);
    if (isPrivate && !m_peekSupportsPrivate)
        return false;

    QPointer<TabManager> self(this);
    QMetaObject::invokeMethod(
        this,
        [self, effectiveUrl, navigation = std::move(navigation), spaceId, isPrivate, fromEssential, sourceTabId]() {
            if (!self)
                return;
            self->openLinkInPeek(effectiveUrl, navigation, spaceId, isPrivate, fromEssential, sourceTabId);
        },
        Qt::QueuedConnection);
    return true;
}

int TabManager::computeSpawnInsertIndex(
    int sourceTabId,
    QString& outGroupId,
    bool& outIsPinned,
    QString& outWorkspaceId) const
{
    outGroupId.clear();
    outIsPinned = false;
    outWorkspaceId = m_currentWorkspaceId;

    auto const* cfg = RavelConfig::instance();
    QString const linkPos = cfg ? cfg->linkOpenPosition() : QStringLiteral("below-active");
    bool const inheritFolder = cfg ? cfg->inheritFolder() : true;

    auto findTodayStart = [&]() -> int {
        int idx = 0;
        while (idx < m_tabs.size() && (m_tabs.at(idx).isPinned || m_tabs.at(idx).isEssential))
            ++idx;
        return idx;
    };

    int const sourceIdx = findIndexById(sourceTabId);
    if (sourceIdx < 0) {
        if (linkPos == QStringLiteral("top"))
            return findTodayStart();
        return static_cast<int>(m_tabs.size());
    }

    TabEntry const& source = m_tabs.at(sourceIdx);
    outWorkspaceId = source.isEssential ? defaultSharedWorkspaceId() : source.workspaceId;

    // RAV-6: When inherit_folder is enabled and the source tab lives inside a folder/Tab Group
    // (whether a Pinned folder like "Media" OR an unpinned Today folder), open the new tab
    // inside that exact folder inheriting its groupId and pinned state.
    if (inheritFolder && !source.groupId.isEmpty() && !source.isEssential) {
        auto const* group = groupById(source.groupId);
        outGroupId = source.groupId;
        outIsPinned = group ? group->isPinned : source.isPinned;

        auto inSameFolder = [&](TabEntry const& t) {
            return !t.isEssential
                && t.isPinned == outIsPinned
                && t.groupId == outGroupId
                && t.workspaceId == outWorkspaceId;
        };

        if (linkPos == QStringLiteral("top")) {
            for (int i = 0; i < m_tabs.size(); ++i) {
                if (inSameFolder(m_tabs.at(i)))
                    return i;
            }
            return sourceIdx;
        }

        if (linkPos == QStringLiteral("bottom")) {
            int lastInFolder = sourceIdx;
            for (int i = 0; i < m_tabs.size(); ++i) {
                if (inSameFolder(m_tabs.at(i)))
                    lastInFolder = i;
            }
            return lastInFolder + 1;
        }

        // Default "below-active": directly underneath the source tab inside the folder,
        // preserving A/B/C reading order across consecutive middle-clicks from the same source.
        int insertAt = sourceIdx + 1;
        while (insertAt < m_tabs.size()
               && inSameFolder(m_tabs.at(insertAt))
               && m_tabs.at(insertAt).spawnedFromTabId == sourceTabId) {
            ++insertAt;
        }
        return insertAt;
    }

    // Non-folder-inheriting spawn -> opens in Today honoring link_open_position.
    outGroupId.clear();
    outIsPinned = false;
    int const todayStart = findTodayStart();

    if (linkPos == QStringLiteral("bottom"))
        return static_cast<int>(m_tabs.size());

    if (linkPos == QStringLiteral("top"))
        return todayStart;

    // "below-active" for top-level Pinned/Essential -> top of Today preserving A/B/C chain order.
    if (source.isPinned || source.isEssential) {
        int insertAt = todayStart;
        while (insertAt < m_tabs.size()
               && !m_tabs.at(insertAt).isPinned
               && !m_tabs.at(insertAt).isEssential
               && m_tabs.at(insertAt).groupId.isEmpty()
               && m_tabs.at(insertAt).spawnedFromTabId == sourceTabId) {
            ++insertAt;
        }
        return insertAt;
    }

    // "below-active" for a Today tab (top-level, or inside a folder with inherit_folder = false).
    int insertAt = sourceIdx + 1;
    while (insertAt < m_tabs.size()
           && m_tabs.at(insertAt).spawnedFromTabId == sourceTabId
           && !m_tabs.at(insertAt).isPinned
           && !m_tabs.at(insertAt).isEssential
           && m_tabs.at(insertAt).groupId.isEmpty()) {
        ++insertAt;
    }
    return insertAt;
}

int TabManager::openUrlFromSource(QString const& url, bool activate, int sourceTabId, bool skipStartPage, bool askedByPerson)
{
    if (isInternalUrl(url))
        return -1;

    // RAV-42 §1.4 G4: Popups / target=_blank links spawned from a background Space or an
    // agent-driven/agent-opened tab must NEVER activate, steal focus, switch Space, or
    // launch an external fallback browser.
    bool backgroundAgentSpawn = false;
    bool sourceIsEssential = false;
    if (sourceTabId > 0) {
        if (auto const* src = tabById(sourceTabId)) {
            if (src->agentOpened || src->agentActive || src->agentBusy) {
                int count = 0;
                for (auto const& tab : m_tabs) {
                    if (tab.agentOpened && tab.workspaceId == src->workspaceId)
                        ++count;
                }
                if (count >= 8 || src->agentTakenOver || !src->webView
                    || (!url.isEmpty() && !src->webView->allowsAgentRequest(url, RavelWebViewItem::AgentRequest::Popup)))
                    return -1;
            }
            sourceIsEssential = src->isEssential;
            backgroundAgentSpawn = (!src->isEssential && src->workspaceId != m_currentWorkspaceId)
                || src->agentOpened
                || src->agentActive;
        }
    }

    auto const* sourceTab = (sourceTabId > 0) ? tabById(sourceTabId) : nullptr;
    bool const sourceIsPrivate = sourceTab
        ? isTabSandboxedSession(*sourceTab)
        : isWorkspaceSandboxed(m_currentWorkspaceId);
    if (backgroundAgentSpawn) {
        activate = false;
    } else if (!url.trimmed().isEmpty()
        && FallbackLauncher::instance()->tryAutoRedirect(url, /*fromNewTab=*/true, sourceTabId, activate, sourceIsPrivate, askedByPerson)) {
        return -1;
    }

    QString groupId;
    bool isPinned = false;
    QString workspaceId;
    int const insertIdx = computeSpawnInsertIndex(sourceTabId, groupId, isPinned, workspaceId);

    // RAV-120: Essential links belong to the shared login session and must never open in a
    // Sandboxed Space. If no non-sandboxed Space exists, fall back to a non-private Mini Ravel
    // only for a foreground user click (never for background middle-clicks or agent-driven tabs).
    if (sourceIsEssential && (workspaceId.isEmpty() || isWorkspaceSandboxed(workspaceId))) {
        QString const trimmed = url.trimmed();
        auto const* cfg = effectiveConfig();
        if (activate && !backgroundAgentSpawn && !isTabAgentDriven(sourceTabId)
            && !trimmed.isEmpty()
            && !is_blocked_about_webui_url(trimmed, /*hasCertificateWarning=*/false)
            && cfg && cfg->peekEnabled()) {
            requestOpenInPeekForSpace(trimmed, false, QString(), false, false, askedByPerson);
        }
        return -1;
    }

    int spawnedFrom = -1;
    if (sourceTabId > 0 && tabById(sourceTabId) != nullptr)
        spawnedFrom = sourceTabId;

    bool const needsWorkspaceSwitch = !workspaceId.isEmpty() && workspaceId != m_currentWorkspaceId;

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = activate && !needsWorkspaceSwitch;
    opts.insertIndex = insertIdx;
    opts.skipStartPage = skipStartPage;
    opts.isPinned = isPinned;
    opts.isEssential = false;
    opts.groupId = groupId;
    opts.workspaceId = workspaceId;
    opts.spawnedFromTabId = spawnedFrom;
    opts.recentlySpawned = !activate && !backgroundAgentSpawn;
    opts.askedByPerson = askedByPerson;
    opts.agentOpened = backgroundAgentSpawn;
    opts.isMuted = backgroundAgentSpawn;
    int const newTabId = createTabInternal(opts);
    if (newTabId >= 0 && needsWorkspaceSwitch && activate) {
        if (auto* targetWs = mutableWorkspaceById(workspaceId))
            targetWs->lastActiveTabId = newTabId;
        switchWorkspace(workspaceId);
    }
    return newTabId;
}

int TabManager::createTabInGroup(QString const& groupId, QString const& url, bool activate)
{
    auto const* group = groupById(groupId);
    if (!group)
        return createTab(url, activate);

    // A folder in a Space that isn't on screen (API, automation) gets the tab without making it
    // the active one; it becomes that Space's tab to show when the user switches there (RAV-56).
    bool const folderOnScreen = group->workspaceId == m_currentWorkspaceId;
    bool const isEmptyFolderDraft = url.trimmed().isEmpty() && activate && folderOnScreen;
    int draftReturnId = -1;
    if (isEmptyFolderDraft) {
        if (m_startPageState == QLatin1String("handoff"))
            finishStartPageHandoff();
        if (m_activeTabId >= 0) {
            if (auto const* active = tabById(m_activeTabId); active && !active->isDraftTab && isTabAwake(*active))
                draftReturnId = active->id;
        } else {
            draftReturnId = m_draftReturnTabId;
        }
        removeUntouchedDraftTabs();
    }

    int insertIdx = -1;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs.at(i).groupId == groupId)
            insertIdx = i + 1;
    }

    QString const folderWorkspaceId = group->workspaceId;
    CreateTabOptions opts;
    opts.url = url;
    opts.activate = activate && folderOnScreen;
    opts.insertIndex = insertIdx;
    opts.skipStartPage = isEmptyFolderDraft;
    opts.isPinned = group->isPinned;
    opts.isDraftTab = isEmptyFolderDraft;
    opts.groupId = group->id;
    opts.workspaceId = folderWorkspaceId;
    if (isEmptyFolderDraft) {
        m_draftReturnTabId = draftReturnId;
        m_quietResting = false;
    }
    int const createdId = createTabInternal(opts);
    if (createdId >= 0 && isEmptyFolderDraft) {
        emit draftStarted();
    } else if (createdId >= 0 && activate && !folderOnScreen) {
        if (auto* ws = mutableWorkspaceById(folderWorkspaceId))
            ws->lastActiveTabId = createdId;
    }
    return createdId;
}

int TabManager::duplicateTab(int tabId)
{
    int const sourceIdx = findIndexById(tabId);
    if (sourceIdx < 0)
        return -1;

    TabEntry const source = m_tabs.at(sourceIdx);
    // Only a tab on screen hands focus to its copy: duplicating a tab in another Space (API,
    // automation) must not make an off-screen tab the active one (RAV-56 note 11).
    if (source.isEssential && jarForTab(source) != jarFor(m_currentWorkspaceId, false))
        return -1;
    bool const sourceOnScreen = source.isEssential || source.workspaceId == m_currentWorkspaceId;
    if (!source.internalPage.isEmpty()) {
        if (sourceOnScreen)
            activateTab(tabId);
        return tabId;
    }
    CreateTabOptions opts;
    opts.url = source.url;
    opts.activate = sourceOnScreen;
    opts.insertIndex = sourceIdx + 1;
    opts.isPinned = source.isPinned;
    opts.isEssential = false;
    opts.automationUserOnly = automationRestricted(tabId);
    opts.groupId = source.groupId;
    opts.workspaceId = source.isEssential ? m_currentWorkspaceId : source.workspaceId;
    opts.titleOverride = source.title;
    opts.faviconOverride = source.faviconSource;
    return createTabInternal(opts);
}

bool TabManager::activateTab(int tabId)
{
    int const targetRow = findIndexById(tabId);
    if (targetRow < 0)
        return false;

    if (m_tabs.at(targetRow).isEssential && jarFor(m_currentWorkspaceId, false) != jarForTab(m_tabs.at(targetRow)))
        return false;

    // RAV-192: showing a tab whose page is in Mini Ravel brings the page back. The row returns to the
    // sidebar with this activation; the view changes window once its pane is on screen (below), so
    // the page is never hidden in between.
    bool const fromMiniRavel = isTabInMiniRavel(tabId);
    if (fromMiniRavel) {
        exitTabHtmlFullscreen(tabId);
        m_tabs[targetRow].inMiniRavel = false;
    }
    auto const bringBack = qScopeGuard([this, fromMiniRavel, tabId]() {
        if (!fromMiniRavel || !isTabInMiniRavel(tabId))
            return;
        endMiniRavelHosting(tabId, QStringLiteral("shown"));
        if (m_activeTabId == tabId)
            focusActiveWebView();
    });

    qsizetype const initialTabCount = m_tabs.size();

    int const prevActiveId = m_activeTabId;
    auto const* prevActiveEntry = (prevActiveId >= 0 && prevActiveId != tabId) ? tabById(prevActiveId) : nullptr;
    int const literalPrev = prevActiveEntry
        ? (prevActiveEntry->isDraftTab ? m_draftReturnTabId : prevActiveId)
        : (m_startPageState == QLatin1String("draft") ? m_draftReturnTabId : -1);

    // Switching to another tab discards any untouched draft tab silently.
    if (m_activeTabId >= 0 && m_activeTabId != tabId) {
        if (auto const* active = tabById(m_activeTabId); active && active->isDraftTab)
            removeUntouchedDraftTabs();
    }

    int updatedTargetRow = findIndexById(tabId);
    if (updatedTargetRow < 0)
        return false;

    // RAV-146: When the user selects a "left for you" tab, it becomes an ordinary saved tab
    // owned by the user (marker clears, agentOpened clears, logins follow the Space's rule).
    bool const claimedLeft = claimLeftForUserTabIfNeeded(tabId);
    updatedTargetRow = findIndexById(tabId);
    if (updatedTargetRow < 0)
        return false;

    // Watching is not a transfer of authority. Keep the same view and
    // leave the userInteracted and Pause paths responsible for stopping work.
    if (auto& tab = m_tabs[updatedTargetRow]; tab.agentPage) {
        if (tab.agentPage->backing != AgentMode::Visual) {
            tab.agentOpeningFullPage = !tab.isLoaded || tab.isLoading
                || !tab.webView || !tab.webView->hasLivePageView()
                || tab.webView->captureDisplayedFrameImage().isNull();
        }
        tab.agentPage->backing = AgentMode::Visual;
        if (tab.webView)
            tab.webView->setInteractiveAgentPage(false);
        publishSharingChange();
    }

    // Synchronously thaw the tab's WebContent PID BEFORE waking/showing it (< 5 ms wake).
    notifyBeforeTabWake(tabId);

    m_startPageHandoffTimer.stop();
    bool startPageChanged = false;
    bool const targetIsOverlayDraft = m_tabs.at(updatedTargetRow).isDraftTab && m_tabs.at(updatedTargetRow).splitGroupId.isEmpty();
    QString const desiredState = targetIsOverlayDraft ? QStringLiteral("draft") : QStringLiteral("none");
    if (m_startPageState != desiredState || (!targetIsOverlayDraft && m_draftReturnTabId != -1) || m_quietResting) {
        m_startPageState = desiredState;
        if (!targetIsOverlayDraft)
            m_draftReturnTabId = -1;
        m_quietResting = false;
        startPageChanged = true;
    }

    if (m_activeTabId == tabId) {
        bool const wasDeferred = !m_tabs[updatedTargetRow].isLoaded;
        bool const stateChanged = (m_tabs[updatedTargetRow].lifecycleState != LifecycleState::Active);
        if (wasDeferred && m_tabs[updatedTargetRow].initialUrl.isEmpty() && !m_tabs[updatedTargetRow].url.isEmpty()) {
            m_tabs[updatedTargetRow].initialUrl = m_tabs[updatedTargetRow].url;
            emitRowDataChanged(updatedTargetRow, { InitialUrlRole });
        }
        m_tabs[updatedTargetRow].isLoaded = true;
        m_tabs[updatedTargetRow].explicitlyUnloaded = false;
        m_tabs[updatedTargetRow].lifecycleState = LifecycleState::Active;
        qint64 const stamp = nextActivationTimestamp();
        m_tabs[updatedTargetRow].lastActivatedMs = stamp;
        if (!m_tabs[updatedTargetRow].isDraftTab) {
            m_tabs[updatedTargetRow].lastUsedMs = stamp;
            m_tabs[updatedTargetRow].userVisited = true;
            m_tabs[updatedTargetRow].lastVisitedMs = stamp;
        }
        m_tabs[updatedTargetRow].lastActiveMs = QDateTime::currentMSecsSinceEpoch();
        m_tabs[updatedTargetRow].lastIdleSinceMs = m_tabs[updatedTargetRow].lastActiveMs;
        if (!m_tabs[updatedTargetRow].stackId.isEmpty()) {
            if (auto* st = mutableStackById(m_tabs[updatedTargetRow].stackId))
                st->mruTabId = tabId;
        }
        if (m_tabs[updatedTargetRow].webView && m_tabs[updatedTargetRow].webView->deferredLoad())
            m_tabs[updatedTargetRow].webView->setDeferredLoad(false);
        bool const keptChanged = recordActiveTabInCollapsedAncestors(tabId);
        if (wasDeferred || stateChanged || keptChanged || claimedLeft) {
            if (wasDeferred || stateChanged || claimedLeft) {
                if (wasDeferred || stateChanged)
                    emitRowDataChanged(updatedTargetRow, { IsLoadedRole, LifecycleStateRole });
                if (stateChanged)
                    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Active));
                emit activeTabStateChanged();
            }
            emit structureChanged();
        }
        if (!m_tabs[updatedTargetRow].splitGroupId.isEmpty())
            wakeSplitGroupPanes(m_tabs[updatedTargetRow].splitGroupId);
        if (startPageChanged)
            emit startPageStateChanged();
        return true;
    }

    if (m_activeTabId >= 0)
        exitTabHtmlFullscreen(m_activeTabId);

    int const resolvedTargetRow = findIndexById(tabId);
    if (resolvedTargetRow < 0)
        return false;

    int const prevRow = findIndexById(m_activeTabId);
    bool const prevSimple = (prevRow < 0)
        || (m_tabs[prevRow].groupId.isEmpty() && m_tabs[prevRow].stackId.isEmpty()
            && m_tabs[prevRow].splitGroupId.isEmpty() && !m_tabs[prevRow].isDraftTab);
    if (prevRow >= 0) {
        m_tabs[prevRow].isActive = false;
        // Start background idle timer from the moment the user switches away (keeping lastActivatedMs strictly monotonic for MRU).
        m_tabs[prevRow].lastIdleSinceMs = QDateTime::currentMSecsSinceEpoch();
        LifecycleState const prevNextState = m_tabs[prevRow].isLoaded
            ? LifecycleState::Awake
            : LifecycleState::Discarded;
        bool const prevStateChanged = (m_tabs[prevRow].lifecycleState != prevNextState);
        m_tabs[prevRow].lifecycleState = prevNextState;
        emitRowDataChanged(prevRow, { IsActiveRole, LifecycleStateRole });
        if (prevStateChanged)
            emit tabLifecycleStateChanged(m_tabs[prevRow].id, lifecycleStateToString(prevNextState));
    }

    bool const wasDeferred = !m_tabs[resolvedTargetRow].isLoaded;
    bool const targetStateChanged = (m_tabs[resolvedTargetRow].lifecycleState != LifecycleState::Active);
    m_tabs[resolvedTargetRow].isActive = true;
    qint64 const stamp = nextActivationTimestamp();
    m_tabs[resolvedTargetRow].lastActivatedMs = stamp;
    if (!m_tabs[resolvedTargetRow].isDraftTab) {
        m_tabs[resolvedTargetRow].lastUsedMs = stamp;
        m_tabs[resolvedTargetRow].userVisited = true;
        m_tabs[resolvedTargetRow].lastVisitedMs = stamp;
        m_previousVisitedTabId = literalPrev;
    }
    m_tabs[resolvedTargetRow].lastActiveMs = QDateTime::currentMSecsSinceEpoch();
    m_tabs[resolvedTargetRow].lastIdleSinceMs = m_tabs[resolvedTargetRow].lastActiveMs;
    bool const initialUrlUpdated = wasDeferred && m_tabs[resolvedTargetRow].initialUrl.isEmpty() && !m_tabs[resolvedTargetRow].url.isEmpty();
    if (initialUrlUpdated)
        m_tabs[resolvedTargetRow].initialUrl = m_tabs[resolvedTargetRow].url;
    m_activeTabId = tabId;
    recordActiveTabInCollapsedAncestors(tabId);

    if (!m_tabs[resolvedTargetRow].stackId.isEmpty()) {
        if (auto* st = mutableStackById(m_tabs[resolvedTargetRow].stackId))
            st->mruTabId = tabId;
    }

    if (!m_tabs[resolvedTargetRow].isEssential && !m_tabs[resolvedTargetRow].isDraftTab) {
        if (auto* ws = mutableWorkspaceById(m_tabs[resolvedTargetRow].workspaceId))
            ws->lastActiveTabId = tabId;
    }

    // Emit activeTabChanged BEFORE waking a deferred tab so WebCanvasFrame flips
    // tabSlot.paneVisible & tabWebView.visible to true BEFORE ensurePageView() creates
    // RavelPageView — preventing VisibilityState::Hidden blank viewports on stacked Essentials (RAV-35).
    emitRowDataChanged(resolvedTargetRow, initialUrlUpdated ? QList<int> { IsActiveRole, InitialUrlRole } : QList<int> { IsActiveRole });
    emit activeTabChanged();

    int const wakeRow = findIndexById(tabId);
    if (wakeRow >= 0) {
        m_tabs[wakeRow].isLoaded = true;
        m_tabs[wakeRow].explicitlyUnloaded = false;
        m_tabs[wakeRow].lifecycleState = LifecycleState::Active;
        emitRowDataChanged(wakeRow, { IsLoadedRole, LifecycleStateRole });
        if (targetStateChanged)
            emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Active));

        if (m_tabs[wakeRow].webView && m_tabs[wakeRow].webView->deferredLoad())
            m_tabs[wakeRow].webView->setDeferredLoad(false);

        if (!m_tabs[wakeRow].splitGroupId.isEmpty())
            wakeSplitGroupPanes(m_tabs[wakeRow].splitGroupId);
    }

    bool const targetSimple = (wakeRow >= 0 && wakeRow < m_tabs.size())
        && m_tabs[wakeRow].groupId.isEmpty()
        && m_tabs[wakeRow].stackId.isEmpty()
        && m_tabs[wakeRow].splitGroupId.isEmpty()
        && !m_tabs[wakeRow].isDraftTab;
    bool const activeTabOnlyStructure = !wasDeferred && !startPageChanged && !claimedLeft && !fromMiniRavel
        && (m_tabs.size() == initialTabCount) && prevSimple && targetSimple;

    emit activeTabStateChanged();
    bool const prevActiveTabOnly = m_structureChangeActiveTabOnly;
    m_structureChangeActiveTabOnly = activeTabOnlyStructure;
    emit structureChanged();
    m_structureChangeActiveTabOnly = prevActiveTabOnly;
    if (startPageChanged)
        emit startPageStateChanged();
    return true;
}

bool TabManager::isTabAwake(TabEntry const& tab) const
{
    if (!tab.isLoaded)
        return false;
    return tab.lifecycleState == LifecycleState::Active
        || tab.lifecycleState == LifecycleState::Awake
        || tab.lifecycleState == LifecycleState::Dozing;
}

bool TabManager::isTabAwake(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && isTabAwake(*tab);
}

bool TabManager::isTabInCollapsedFolder(TabEntry const& tab) const
{
    if (tab.isEssential || tab.groupId.isEmpty())
        return false;
    QSet<QString> visited;
    QString gid = tab.groupId;
    while (!gid.isEmpty() && !visited.contains(gid)) {
        visited.insert(gid);
        auto const* grp = groupById(gid);
        if (!grp)
            break;
        if (!grp->isExpanded)
            return true;
        gid = grp->parentGroupId;
    }
    return false;
}

bool TabManager::isTabInCollapsedFolder(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && isTabInCollapsedFolder(*tab);
}

bool TabManager::isTabInGroupSubtree(TabEntry const& tab, QString const& groupId) const
{
    if (tab.isEssential || tab.groupId.isEmpty() || groupId.isEmpty())
        return false;
    QSet<QString> visited;
    QString gid = tab.groupId;
    while (!gid.isEmpty() && !visited.contains(gid)) {
        if (gid == groupId)
            return true;
        visited.insert(gid);
        auto const* grp = groupById(gid);
        if (!grp)
            break;
        gid = grp->parentGroupId;
    }
    return false;
}

TabGroupEntry const* TabManager::outermostCollapsedAncestor(TabEntry const& tab) const
{
    if (tab.isEssential || tab.groupId.isEmpty())
        return nullptr;
    TabGroupEntry const* outermost = nullptr;
    QSet<QString> visited;
    QString gid = tab.groupId;
    while (!gid.isEmpty() && !visited.contains(gid)) {
        visited.insert(gid);
        auto const* grp = groupById(gid);
        if (!grp)
            break;
        if (!grp->isExpanded)
            outermost = grp;
        gid = grp->parentGroupId;
    }
    return outermost;
}

QVector<int> TabManager::activeTabIdsInGroupSubtree(QString const& groupId) const
{
    QVector<int> out;
    if (m_activeTabId < 0)
        return out;
    auto const* active = tabById(m_activeTabId);
    if (!active || !isTabInGroupSubtree(*active, groupId))
        return out;
    out.append(active->id);
    if (!active->splitGroupId.isEmpty()) {
        if (auto const* sg = splitGroupById(active->splitGroupId)) {
            for (int paneId : sg->paneTabIds) {
                if (paneId == active->id || out.contains(paneId))
                    continue;
                if (auto const* pane = tabById(paneId); pane && isTabInGroupSubtree(*pane, groupId))
                    out.append(paneId);
            }
        }
    }
    return out;
}

bool TabManager::recordActiveTabInCollapsedAncestors(int tabId)
{
    QString const collapsedMode = effectiveConfig()
        ? effectiveConfig()->collapsedGroupShows()
        : QStringLiteral("active");
    if (collapsedMode == QStringLiteral("none"))
        return false;

    auto const* tab = tabById(tabId);
    if (!tab || tab->isEssential || tab->groupId.isEmpty())
        return false;

    QVector<int> idsToKeep;
    idsToKeep.append(tab->id);
    if (!tab->splitGroupId.isEmpty()) {
        if (auto const* sg = splitGroupById(tab->splitGroupId)) {
            for (int paneId : sg->paneTabIds) {
                if (paneId != tab->id && !idsToKeep.contains(paneId))
                    idsToKeep.append(paneId);
            }
        }
    }

    bool changed = false;
    QSet<QString> visited;
    QString gid = tab->groupId;
    while (!gid.isEmpty() && !visited.contains(gid)) {
        visited.insert(gid);
        auto* grp = mutableGroupById(gid);
        if (!grp)
            break;
        if (!grp->isExpanded) {
            for (int keepId : idsToKeep) {
                auto const* kt = tabById(keepId);
                if (!kt || kt->isEssential || kt->workspaceId != grp->workspaceId || !isTabInGroupSubtree(*kt, grp->id))
                    continue;
                if (!grp->collapsedKeptTabIds.contains(keepId)) {
                    grp->collapsedKeptTabIds.append(keepId);
                    changed = true;
                }
            }
        }
        gid = grp->parentGroupId;
    }
    return changed;
}

void TabManager::pruneCollapsedKeptTabs()
{
    for (auto& grp : m_groups) {
        if (grp.isExpanded) {
            grp.collapsedKeptTabIds.clear();
            continue;
        }
        if (grp.collapsedKeptTabIds.isEmpty())
            continue;
        QVector<int> cleaned;
        cleaned.reserve(grp.collapsedKeptTabIds.size());
        for (int id : grp.collapsedKeptTabIds) {
            if (cleaned.contains(id))
                continue;
            auto const* tab = tabById(id);
            if (!tab || tab->isEssential || tab->workspaceId != grp.workspaceId || !isTabInGroupSubtree(*tab, grp.id))
                continue;
            cleaned.append(id);
        }
        if (cleaned != grp.collapsedKeptTabIds)
            grp.collapsedKeptTabIds = std::move(cleaned);
    }
}

void TabManager::syncCollapsedKeptTabs()
{
    pruneCollapsedKeptTabs();
    if (m_activeTabId >= 0)
        recordActiveTabInCollapsedAncestors(m_activeTabId);
}

bool TabManager::isTabVisibleInCollapsedFolder(TabEntry const& tab, QString const& collapsedModeOverride) const
{
    QString const mode = !collapsedModeOverride.isEmpty()
        ? collapsedModeOverride
        : (effectiveConfig() ? effectiveConfig()->collapsedGroupShows() : QStringLiteral("active"));
    if (mode == QStringLiteral("none"))
        return false;
    auto const* outermostCollapsed = outermostCollapsedAncestor(tab);
    bool const kept = outermostCollapsed && outermostCollapsed->collapsedKeptTabIds.contains(tab.id);
    if (mode == QStringLiteral("active"))
        return tab.isActive || kept || tab.isAudible || tab.isInPip;
    return tab.isActive || kept || tab.isLoaded || tab.isAudible || tab.isInPip;
}

bool TabManager::isTabVisibleInCollapsedFolder(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && isTabVisibleInCollapsedFolder(*tab);
}

bool TabManager::isTabVisibleInSidebar(TabEntry const& tab, QString const& collapsedModeOverride) const
{
    if (tab.isDraftTab || tab.awayInMiniRavel())
        return false;
    if (tab.isEssential)
        return true;
    if (tab.workspaceId != m_currentWorkspaceId)
        return false;
    if (tab.isPinned && m_pinnedCollapsed)
        return false;
    if (isTabInCollapsedFolder(tab)) {
        if (isTabVisibleInCollapsedFolder(tab, collapsedModeOverride))
            return true;
        // A split row is emitted in SidebarListModel if any pane in the split passes collapsed visibility.
        if (!tab.splitGroupId.isEmpty()) {
            if (auto const* sg = splitGroupById(tab.splitGroupId)) {
                for (int paneId : sg->paneTabIds) {
                    if (auto const* pane = tabById(paneId); pane && isTabVisibleInCollapsedFolder(*pane, collapsedModeOverride))
                        return true;
                }
            }
        }
        return false;
    }
    return true;
}

bool TabManager::isTabVisibleInSidebar(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && isTabVisibleInSidebar(*tab);
}

void TabManager::registerWindowActiveTab(QString const& windowKey, int tabId)
{
    if (windowKey.isEmpty())
        return;
    if (tabId < 0)
        m_windowActiveTabs.remove(windowKey);
    else
        m_windowActiveTabs.insert(windowKey, tabId);
}

void TabManager::unregisterWindowActiveTab(QString const& windowKey)
{
    if (!windowKey.isEmpty())
        m_windowActiveTabs.remove(windowKey);
}

QSet<int> TabManager::activeTabIdsInOtherWindows(QString const& forWindowKey) const
{
    QSet<int> out;
    for (auto it = m_windowActiveTabs.cbegin(); it != m_windowActiveTabs.cend(); ++it) {
        if (it.key() != forWindowKey && it.value() >= 0)
            out.insert(it.value());
    }
    out |= m_miniRavelTabs;
    out.remove(m_landingMiniRavelTabId);
    return out;
}

int TabManager::pickNextTabId(
    QString const& workspaceId,
    QSet<int> const& exclude,
    int preferredSplitSiblingId,
    QString const& forWindowKey,
    bool allowEssentials,
    int immediatePreviousTabId,
    int closingTabId) const
{
    auto const targetJar = jarFor(workspaceId, false);
    QSet<int> const otherWindowTabs = activeTabIdsInOtherWindows(forWindowKey);

    auto qualifiesBase = [&](TabEntry const& cand) -> bool {
        if (cand.isDraftTab)
            return false;
        if (exclude.contains(cand.id) || otherWindowTabs.contains(cand.id))
            return false;
        bool const inSpace = !cand.isEssential && cand.workspaceId == workspaceId;
        bool const allowedEssential = allowEssentials && cand.isEssential && jarForTab(cand) == targetJar;
        if (!inSpace && !allowedEssential)
            return false;
        return isTabAwake(cand);
    };

    auto qualifiesPool = [&](TabEntry const& cand) -> bool {
        return qualifiesBase(cand) && !isTabInCollapsedFolder(cand);
    };

    // 1. Split View: closing the focused pane keeps its awake surviving sibling (even inside a collapsed folder).
    if (preferredSplitSiblingId >= 0) {
        if (auto const* sib = tabById(preferredSplitSiblingId); sib && qualifiesBase(*sib))
            return sib->id;
    }

    // 2. Decision 1: go back to an awake pinned tab or Essential ONLY when it was literally used just before.
    if (immediatePreviousTabId >= 0 && !exclude.contains(immediatePreviousTabId)) {
        if (auto const* prev = tabById(immediatePreviousTabId);
            prev && (prev->isPinned || prev->isEssential) && prev->userVisited && qualifiesPool(*prev)) {
            return prev->id;
        }
    }

    // 3. Decision 1: ordinary tabs fall back down the awake most-recently-visited list.
    int bestId = -1;
    qint64 bestVisited = 0;
    for (auto const& cand : m_tabs) {
        if (cand.isPinned || cand.isEssential || !cand.userVisited || cand.lastVisitedMs <= 0)
            continue;
        if (!qualifiesPool(cand))
            continue;
        if (cand.lastVisitedMs > bestVisited) {
            bestVisited = cand.lastVisitedMs;
            bestId = cand.id;
        }
    }
    if (bestId >= 0)
        return bestId;

    // 4. Decision 2: awake Ctrl+click child tabs that were never visited count before showing the Start Page.
    int fallbackChildId = -1;
    for (auto const& cand : m_tabs) {
        if (cand.isPinned || cand.isEssential || cand.userVisited || cand.agentOpened || cand.spawnedFromTabId < 0)
            continue;
        if (!qualifiesPool(cand))
            continue;
        if (closingTabId >= 0 && cand.spawnedFromTabId == closingTabId)
            return cand.id;
        if (fallbackChildId < 0)
            fallbackChildId = cand.id;
    }
    return fallbackChildId;
}

void TabManager::deactivateActiveTabInternal()
{
    if (m_activeTabId < 0)
        return;
    int const prevRow = findIndexById(m_activeTabId);
    if (prevRow >= 0) {
        m_tabs[prevRow].isActive = false;
        m_tabs[prevRow].lastIdleSinceMs = QDateTime::currentMSecsSinceEpoch();
        LifecycleState const nextState = m_tabs[prevRow].isLoaded
            ? LifecycleState::Awake
            : LifecycleState::Discarded;
        bool const stateChanged = (m_tabs[prevRow].lifecycleState != nextState);
        m_tabs[prevRow].lifecycleState = nextState;
        emitRowDataChanged(prevRow, { IsActiveRole, LifecycleStateRole });
        if (stateChanged)
            emit tabLifecycleStateChanged(m_tabs[prevRow].id, lifecycleStateToString(nextState));
    }
    m_activeTabId = -1;
    emit activeTabChanged();
    emit activeTabStateChanged();
}

void TabManager::showNextAfterLeaving(int preferredSplitSiblingId, QSet<int> const& exclude, bool quiet)
{
    int const literalPrev = (!exclude.contains(m_previousVisitedTabId) && tabById(m_previousVisitedTabId) != nullptr)
        ? m_previousVisitedTabId
        : -1;
    int const closingId = (m_activeTabId >= 0 && exclude.contains(m_activeTabId)) ? m_activeTabId : -1;
    int const nextId = m_tabs.isEmpty()
        ? -1
        : pickNextTabId(
              m_currentWorkspaceId,
              exclude,
              preferredSplitSiblingId,
              QStringLiteral("main"),
              true,
              literalPrev,
              closingId);
    if (nextId >= 0) {
        activateTab(nextId);
    } else {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(quiet);
    }
}

QVector<int> TabManager::visibleTabOrderForActiveWorkspace() const
{
    QVector<int> order;
    QSet<int> seen;

    // 1. Global Essentials in slot order (including all stack members in stack order).
    for (QString const& slotKey : m_essentialSlots) {
        if (slotKey.startsWith(QStringLiteral("tab:"))) {
            bool ok = false;
            int const id = slotKey.mid(4).toInt(&ok);
            if (auto const* tab = ok ? tabById(id) : nullptr; tab && isTabVisibleInSidebar(*tab) && !seen.contains(id)) {
                order.append(id);
                seen.insert(id);
            }
        } else if (slotKey.startsWith(QStringLiteral("stack:"))) {
            QString const sid = slotKey.mid(6);
            if (auto const* st = stackById(sid)) {
                for (int id : st->memberTabIds) {
                    if (auto const* tab = tabById(id); tab && isTabVisibleInSidebar(*tab) && !seen.contains(id)) {
                        order.append(id);
                        seen.insert(id);
                    }
                }
            }
        }
    }

    // 2. Current Workspace Pinned tabs.
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.isPinned && isTabVisibleInSidebar(tab) && !seen.contains(tab.id)) {
            order.append(tab.id);
            seen.insert(tab.id);
        }
    }

    // 3. Current Workspace Today tabs.
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && !tab.isPinned && isTabVisibleInSidebar(tab) && !seen.contains(tab.id)) {
            order.append(tab.id);
            seen.insert(tab.id);
        }
    }

    return order;
}

void TabManager::cycleNextTab()
{
    cycleTabBy(1);
}

void TabManager::cyclePreviousTab()
{
    cycleTabBy(-1);
}

void TabManager::cycleTabBy(int delta)
{
    QVector<int> const visible = visibleTabOrderForActiveWorkspace();
    QVector<int> cycleable;
    cycleable.reserve(visible.size());
    for (int id : visible) {
        auto const* tab = tabById(id);
        if (tab && (id == m_activeTabId || isTabAwake(*tab)))
            cycleable.append(id);
    }
    if (cycleable.isEmpty())
        return;
    if (cycleable.size() == 1 && cycleable.first() == m_activeTabId)
        return;
    int const idx = cycleable.indexOf(m_activeTabId);
    int const n = static_cast<int>(cycleable.size());
    int const next = idx < 0 ? (delta > 0 ? 0 : n - 1) : (idx + delta + n) % n;
    activateTab(cycleable.at(next));
}

void TabManager::navigateActive(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return;

    QString const lowerTrimmed = trimmed.toLower();
    if (lowerTrimmed.startsWith(QStringLiteral("about:settings?"))) {
        openSettings(QStringLiteral("ravel://settings"));
        return;
    }

    if (isInternalUrl(trimmed)) {
        QString const page = internalPageForUrl(trimmed);
        if (page.isEmpty()) {
            QString rest = trimmed;
            if (rest.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive))
                rest = rest.mid(8);
            qsizetype end = rest.size();
            for (char sep : { '/', '#', '?' }) {
                qsizetype const idx = rest.indexOf(QLatin1Char(sep));
                if (idx >= 0 && idx < end)
                    end = idx;
            }
            QString const unknownName = rest.left(end).trimmed();
            emit internalPageErrorToast(
                QStringLiteral("Ravel doesn't have a page called \u2018%1\u2019.")
                    .arg(unknownName.isEmpty() ? trimmed : unknownName));
            return;
        }
        int const curRow = activeIndex();
        if (curRow >= 0 && m_tabs[curRow].url.isEmpty() && m_tabs[curRow].internalPage.isEmpty()) {
            TabEntry& tab = m_tabs[curRow];
            if (tab.webView)
                tab.webView->unloadPageView();
            bool const wasDraft = tab.isDraftTab;
            if (wasDraft) {
                tab.isDraftTab = false;
                qint64 const stamp = nextActivationTimestamp();
                tab.lastActivatedMs = stamp;
                tab.lastUsedMs = stamp;
                tab.userVisited = true;
                tab.lastVisitedMs = stamp;
                if (!tab.isEssential) {
                    if (auto* ws = mutableWorkspaceById(tab.workspaceId))
                        ws->lastActiveTabId = tab.id;
                }
                if (m_draftReturnTabId >= 0) {
                    m_previousVisitedTabId = m_draftReturnTabId;
                    m_draftReturnTabId = -1;
                }
            }
            tab.url = normalizeInternalUrl(trimmed);
            applyInternalPageDefaults(tab);
            emitRowDataChanged(curRow, {
                InternalPageRole,
                InitialUrlRole,
                UrlRole,
                TitleRole,
                FaviconSourceRole,
                ThemeColorRole,
                IsLoadedRole,
                SkipStartPageRole,
                IsDraftRole,
            });
            if (wasDraft || m_startPageState != QLatin1String("none")) {
                m_startPageHandoffTimer.stop();
                m_startPageState = QStringLiteral("none");
                m_quietResting = false;
                emit startPageStateChanged();
            }
            emit activeTabStateChanged();
            emit structureChanged();
            scheduleSessionSave();
            emit internalPageFocusRequested(tab.id);
            return;
        }
        openSettings(normalizeInternalUrl(trimmed));
        return;
    }

    QString const resolvedUrl = RavelConfig::instance()->resolveAddressInput(trimmed);
    if (resolvedUrl.isEmpty())
        return;

    QString const fallbackCandidate = FallbackLauncher::candidateHttpUrlFromInput(resolvedUrl);
    auto const* activeTabForFallback = (m_activeTabId >= 0) ? tabById(m_activeTabId) : nullptr;
    bool const activeIsPrivate = activeTabForFallback
        ? isTabSandboxedSession(*activeTabForFallback)
        : isWorkspaceSandboxed(m_currentWorkspaceId);
    if (!fallbackCandidate.isEmpty()
        && FallbackLauncher::instance()->tryAutoRedirect(fallbackCandidate, /*fromNewTab=*/false, m_activeTabId, /*activateNewTab=*/true, activeIsPrivate, /*userActivated=*/true)) {
        return;
    }
    if (m_activeTabId < 0) {
        commitDraft(trimmed);
        return;
    }
    if (auto const* active = tabById(m_activeTabId); active && active->isDraftTab)
        promoteDraftTab(m_activeTabId);
    if (auto const* active = tabById(m_activeTabId); active && (active->agentActive || (active->agentPage && active->researchJob)))
        pauseAgentOnTab(m_activeTabId);
    // Only Ravel's own address bars, palette and Reader come here, never a page.
    RavelWebViewItem::expectLoadAskedByPerson(m_activeTabId);
    int const activeRow = activeIndex();
    if (activeRow >= 0 && !m_tabs[activeRow].internalPage.isEmpty()) {
        TabEntry& tab = m_tabs[activeRow];
        tab.internalPage.clear();
        tab.faviconSource.clear();
        tab.themeColor = QColor();
        tab.url = resolvedUrl;
        tab.initialUrl = resolvedUrl;
        tab.skipStartPage = true;
        tab.isLoaded = true;
        tab.explicitlyUnloaded = false;
        QString const host = displayHostForUrl(resolvedUrl);
        tab.title = host.isEmpty() ? resolvedUrl : host;
        tab.titleUrl.clear();
        emitRowDataChanged(activeRow, {
            InternalPageRole,
            InitialUrlRole,
            UrlRole,
            TitleRole,
            FaviconSourceRole,
            ThemeColorRole,
            IsLoadedRole,
            SkipStartPageRole,
        });
        emit activeTabStateChanged();
        emit structureChanged();
        scheduleSessionSave();
        return;
    }
    if (activeRow >= 0)
        notifyBeforeTabWake(m_tabs[activeRow].id);
    if (activeRow >= 0 && !m_tabs[activeRow].isLoaded) {
        m_tabs[activeRow].isLoaded = true;
        m_tabs[activeRow].explicitlyUnloaded = false;
        m_tabs[activeRow].lifecycleState = LifecycleState::Active;
        emitRowDataChanged(activeRow, { IsLoadedRole, LifecycleStateRole });
        emit tabLifecycleStateChanged(m_tabs[activeRow].id, lifecycleStateToString(LifecycleState::Active));
        emit activeTabStateChanged();
        emit structureChanged();
    }
    if (auto* view = activeWebView()) {
        if (view->deferredLoad())
            view->setDeferredLoad(false);
        view->loadUrlFromPerson(resolvedUrl); // waking the tab may have used up the mark
        return;
    }
    int const row = activeIndex();
    if (row >= 0) {
        QString const prevUrl = m_tabs[row].url;
        bool clearedFavicon = false;
        if (!m_tabs[row].faviconSource.isEmpty()
            && !prevUrl.isEmpty()
            && !RavelWebViewItem::isSameSiteForFavicon(prevUrl, resolvedUrl)) {
            m_tabs[row].faviconSource.clear();
            clearedFavicon = true;
        }
        m_tabs[row].url = resolvedUrl;
        m_tabs[row].initialUrl = resolvedUrl;
        QString const host = displayHostForUrl(resolvedUrl);
        if (!host.isEmpty()) {
            m_tabs[row].title = host;
            m_tabs[row].titleUrl.clear();
        }
        QList<int> changedRoles { UrlRole, InitialUrlRole, TitleRole };
        if (clearedFavicon)
            changedRoles.append(FaviconSourceRole);
        emitRowDataChanged(row, changedRoles);
        emit activeTabStateChanged();
        emit structureChanged();
    }
}

void TabManager::goBack()
{
    if (auto const* active = tabById(m_activeTabId); active && active->internalPage == QStringLiteral("settings")) {
        // The page clears its search or shows the narrow page list first, as its header Back does.
        if (active->settingsLocalBack)
            emit settingsBackRequested(m_activeTabId);
        else
            settingsBack(m_activeTabId);
        return;
    }
    if (m_activeTabId >= 0)
        notifyBeforeTabWake(m_activeTabId);
    if (auto* view = activeWebView())
        view->goBack();
}

void TabManager::goForward()
{
    if (auto const* active = tabById(m_activeTabId); active && active->internalPage == QStringLiteral("settings")) {
        settingsForward(m_activeTabId);
        return;
    }
    if (m_activeTabId >= 0)
        notifyBeforeTabWake(m_activeTabId);
    if (auto* view = activeWebView())
        view->goForward();
}

void TabManager::reload()
{
    int const activeRow = activeIndex();
    if (activeRow >= 0)
        notifyBeforeTabWake(m_tabs[activeRow].id);
    if (activeRow >= 0 && !m_tabs[activeRow].isLoaded) {
        activateTab(m_tabs[activeRow].id);
        return;
    }
    if (auto* view = activeWebView())
        view->reload();
}

void TabManager::stop()
{
    if (m_activeTabId >= 0)
        notifyBeforeTabWake(m_activeTabId);
    if (auto* view = activeWebView())
        view->stopLoading();
}

void TabManager::exitTabHtmlFullscreen(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    bool const wasFullscreen = m_tabs[row].htmlFullscreen;
    m_tabs[row].htmlFullscreen = false;
    if (auto* view = m_tabs[row].webView.data()) {
        if (view->htmlFullscreen())
            view->exitHtmlFullscreen();
    }
    if (wasFullscreen && m_activeTabId == tabId)
        emit activeTabStateChanged();
}

void TabManager::exitActiveHtmlFullscreen()
{
    if (m_activeTabId >= 0)
        exitTabHtmlFullscreen(m_activeTabId);
}

double TabManager::zoomInTab(int tabId, QString const& source)
{
    auto const* tab = tabById(tabId);
    if (!tab || !tab->internalPage.isEmpty() || !tab->webView)
        return RavelWebViewItem::kDefaultZoomLevel;
    return tab->webView->zoomIn(source);
}

double TabManager::zoomOutTab(int tabId, QString const& source)
{
    auto const* tab = tabById(tabId);
    if (!tab || !tab->internalPage.isEmpty() || !tab->webView)
        return RavelWebViewItem::kDefaultZoomLevel;
    return tab->webView->zoomOut(source);
}

double TabManager::resetZoomForTab(int tabId, QString const& source)
{
    auto const* tab = tabById(tabId);
    if (!tab || !tab->internalPage.isEmpty())
        return RavelWebViewItem::kDefaultZoomLevel;
    if (tab->webView)
        return tab->webView->resetZoom(source);
    syncTabZoomLevel(tabId, RavelWebViewItem::kDefaultZoomLevel);
    emit tabZoomResetRequested(tabId, tab->url, isTabSandboxedSession(*tab));
    emit tabZoomActionCompleted(tabId, RavelWebViewItem::kDefaultZoomLevel, source);
    return RavelWebViewItem::kDefaultZoomLevel;
}

double TabManager::zoomInActive(QString const& source)
{
    return zoomInTab(m_activeTabId, source);
}

double TabManager::zoomOutActive(QString const& source)
{
    return zoomOutTab(m_activeTabId, source);
}

double TabManager::resetZoomActive(QString const& source)
{
    return resetZoomForTab(m_activeTabId, source);
}

void TabManager::findInActivePage(QString const& query, bool caseSensitive)
{
    if (auto* view = activeWebView())
        view->findInPage(query, caseSensitive);
}

void TabManager::findNextInActivePage()
{
    if (auto* view = activeWebView())
        view->findNext();
}

void TabManager::findPreviousInActivePage()
{
    if (auto* view = activeWebView())
        view->findPrevious();
}

void TabManager::endFindInActivePage()
{
    if (auto* view = activeWebView())
        view->endFindInPage();
}

void TabManager::endFindInTab(int tabId)
{
    if (tabId < 0)
        return;
    if (auto const* tab = tabById(tabId); tab && tab->webView)
        tab->webView->endFindInPage();
}

bool TabManager::copyActiveUrl() const
{
    QString const u = activeUrl().trimmed();
    if (u.isEmpty() || u == QStringLiteral("about:blank"))
        return false;
    return copyTextToClipboard(u);
}

QString TabManager::sanitizedClipboardAddress() const
{
    auto const* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return {};
    return RavelConfig::sanitizePastedAddress(clipboard->text(QClipboard::Clipboard));
}

namespace {

QVariantMap prepareClipboardPasteWithReader(
    bool useSelection,
    bool supportsSelection,
    std::function<QString(QClipboard::Mode)> const& reader)
{
    QVariantMap out;
    QString raw;
    // UI-04: Choose the single target clipboard mode BEFORE reading so ordinary paste never reads
    // Selection and middle-click never reads Clipboard (0 reads if Selection is unsupported).
    if (useSelection) {
        if (supportsSelection && reader)
            raw = reader(QClipboard::Selection);
    } else if (reader) {
        raw = reader(QClipboard::Clipboard);
    }
    QString const clean = RavelConfig::sanitizePastedAddress(raw);
    bool const rawNonEmpty = !raw.isEmpty();
    out.insert(QStringLiteral("rawNonEmpty"), rawNonEmpty);
    out.insert(QStringLiteral("clean"), clean);
    out.insert(QStringLiteral("blocked"), rawNonEmpty && clean.isEmpty());
    return out;
}

}

QVariantMap TabManager::prepareClipboardPaste(bool useSelection) const
{
    auto const* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return prepareClipboardPasteWithReader(useSelection, false, {});
    return prepareClipboardPasteWithReader(
        useSelection,
        clipboard->supportsSelection(),
        [clipboard](QClipboard::Mode mode) { return clipboard->text(mode); });
}

#ifdef RAVEL_UNIT_TESTS
QVariantMap TabManager::prepareClipboardPasteWithReaderForTesting(
    bool useSelection,
    bool supportsSelection,
    std::function<QString(QClipboard::Mode)> const& reader)
{
    return prepareClipboardPasteWithReader(useSelection, supportsSelection, reader);
}
#endif

void TabManager::emitRowDataChanged(int row, QList<int> const& roles)
{
    if (row < 0 || row >= m_tabs.size())
        return;
    if (!m_grants.isEmpty() && (roles.isEmpty() || roles.contains(GroupIdRole) || roles.contains(StackIdRole)
            || roles.contains(IsEssentialRole) || roles.contains(IsPinnedRole) || roles.contains(WorkspaceIdRole)
            || roles.contains(UrlRole))) {
        int const id = m_tabs.at(row).id;
        if (m_grants.contains(automationTarget(m_tabs.at(row))) && !m_tabs.at(row).automationUserOnly)
            invalidateAutomation({ id });
        refreshAutomationShares();
        row = findIndexById(id);
        if (row < 0)
            return;
    }
    QModelIndex const idx = index(row, 0);
    // A direct dataChanged handler can close this tab or move another into its row.
    bool const inMiniRavel = m_tabs.at(row).inMiniRavel;
    emit dataChanged(idx, idx, roles);
    if (inMiniRavel)
        scheduleMiniRavelsChanged();
}


}
