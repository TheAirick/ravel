#include "model/TabManager.h"
#include "model/UrlDisplayParts.h"

#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialManager.h"
#include "credentials/CredentialMatcher.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "importer/ImportSafety.h"
#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/DiscardBridge.h"
#include "model/DownloadGuard.h"
#include "model/SessionStore.h"
#include "model/SettingsRoutes.h"
#include "reader/ReaderArticleModel.h"
#include "reader/ReaderExtractor.h"

#include <LibWebView/Application.h>

#include <QDate>
#include <QClipboard>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <iostream>

namespace Ravel {

namespace {

constexpr qint64 kHourMs = 3600LL * 1000LL;
constexpr qint64 kDayMs = 24LL * kHourMs;
constexpr int kAutoArchivePollIntervalMs = 5 * 60 * 1000;
constexpr int kArchiveNoticeDurationMs = 10 * 1000;
constexpr int kSessionAutoSaveDebounceMs = 300;

int numeric_suffix_for_prefix(QString const& value, QString const& prefix)
{
    if (!value.startsWith(prefix))
        return 0;
    bool ok = false;
    int const parsed = value.mid(prefix.size()).toInt(&ok);
    return (ok && parsed > 0) ? parsed : 0;
}

QColor parse_optional_color(QString const& hex)
{
    QString const trimmed = hex.trimmed();
    if (trimmed.isEmpty())
        return {};
    QColor const c(trimmed);
    return (c.isValid() && c.alpha() > 0) ? c : QColor();
}

QString normalize_start_page_shortcut_url(QString const& raw)
{
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    QString candidate = trimmed;
    if (!candidate.contains(QStringLiteral("://"))) {
        if (candidate.contains(QLatin1Char(':')) || candidate.contains(QLatin1Char(' ')) || !candidate.contains(QLatin1Char('.')))
            return {};
        candidate = QStringLiteral("https://") + candidate;
    }
    if (!TabManager::isWebNavigableUrl(candidate))
        return {};
    QUrl const parsed = QUrl::fromUserInput(candidate);
    if (!parsed.isValid())
        return {};
    QString const scheme = parsed.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
        return {};
    if (parsed.host().trimmed().isEmpty())
        return {};
    return parsed.toString(QUrl::RemoveUserInfo);
}

QString configured_new_tab_page(RavelConfig const* cfg)
{
    return cfg ? cfg->newTabPage() : QStringLiteral("start-page");
}

QString configured_new_tab_url(RavelConfig const* cfg)
{
    return cfg ? cfg->newTabUrl() : QString();
}

QString sanitize_session_url(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.compare(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive) == 0
        || trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0) {
        return {};
    }
    return trimmed;
}

QString normalized_http_host(QString const& rawUrl)
{
    QUrl const parsed(rawUrl.trimmed());
    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = parsed.host().toLower();
    if (host.startsWith(QStringLiteral("www.")) && host.size() > 4)
        host = host.mid(4);
    return host;
}

QString essential_tab_slot_key(int tabId)
{
    return QStringLiteral("tab:%1").arg(tabId);
}

QString essential_stack_slot_key(QString const& stackId)
{
    return QStringLiteral("stack:%1").arg(stackId);
}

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

    connect(this, &TabManager::structureChanged, this, &TabManager::syncCollapsedKeptTabs);
    connect(this, &TabManager::structureChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::activeTabChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::activeTabStateChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::structureChanged, this, &TabManager::activeSplitPanesChanged);
    connect(this, &TabManager::activeTabChanged, this, &TabManager::activeSplitPanesChanged);
    connect(this, &TabManager::activeTabStateChanged, this, &TabManager::activeSplitPanesChanged);
    connect(this, &TabManager::splitRatiosChanged, this, &TabManager::activeSplitPanesChanged);
    connect(this, &TabManager::structureChanged, this, &TabManager::refreshActiveLayoutSignals);
    connect(this, &TabManager::activeTabChanged, this, &TabManager::refreshActiveLayoutSignals);
    connect(this, &TabManager::activeTabStateChanged, this, &TabManager::refreshActiveLayoutSignals);
    connect(this, &TabManager::pinnedCollapsedChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::activeWorkspaceChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::workspacesChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::archiveNoticeChanged, this, &TabManager::scheduleSessionSave);
    connect(this, &TabManager::archiveChanged, this, &TabManager::scheduleSessionSave);

    connectConfigSignals();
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
            if (auto* curCfg = effectiveConfig(); !curCfg || !curCfg->automationEnabled())
                clearAllAgentStates();
            syncAutomationSpaceState(/*createdOnEnableTransition=*/true);
            // Emit WorkspaceSandboxedRole updates for any Space whose logins mode changed
            // so declarative privateSession bindings recreate views in the new jar (RAV-42 §2.2).
            QSet<QString> changedSpaces;
            for (auto const& ws : m_workspaces) {
                bool const nowSandboxed = isWorkspaceSandboxed(ws.id);
                bool const prevSandboxed = m_lastWorkspaceSandboxed.value(ws.id, false);
                m_lastWorkspaceSandboxed.insert(ws.id, nowSandboxed);
                if (prevSandboxed != nowSandboxed)
                    changedSpaces.insert(ws.id);
            }
            if (!changedSpaces.isEmpty()) {
                for (int i = 0; i < m_tabs.size(); ++i) {
                    if (!m_tabs.at(i).isEssential && changedSpaces.contains(m_tabs.at(i).workspaceId))
                        emitRowDataChanged(i, { WorkspaceSandboxedRole });
                }
            }
            if (auto const* ws = workspaceById(m_currentWorkspaceId);
                !ws || !ws->accent.isValid() || ws->accent.alpha() == 0) {
                emit activeWorkspaceChanged();
            }
            emit workspacesChanged();
        });
        m_lastWorkspaceSandboxed.clear();
        for (auto const& ws : m_workspaces)
            m_lastWorkspaceSandboxed.insert(ws.id, isWorkspaceSandboxed(ws.id));
        m_configSidebarWidthConn = QObject::connect(cfg, &RavelConfig::sidebarWidthChanged, this, &TabManager::scheduleSessionSave);
        m_configSidebarCollapsedConn = QObject::connect(cfg, &RavelConfig::sidebarCollapsedChanged, this, &TabManager::scheduleSessionSave);
    }
}

void TabManager::syncAutomationSpaceState(bool createdOnEnableTransition)
{
    auto* cfg = effectiveConfig();
    bool const nowCfgAutoSpace = cfg && cfg->automationSpaceEnabled();
    bool const nowEffective = isAutomationSpaceEffectivelyEnabled();
    bool const toggledAutoSpaceOn = createdOnEnableTransition
        && nowEffective
        && !m_lastAutomationSpaceConfigEnabled
        && nowCfgAutoSpace;

    m_lastAutomationSpaceConfigEnabled = nowCfgAutoSpace;
    m_lastAutomationSpaceEffective = nowEffective;

    if (!nowEffective) {
        // If user is currently viewing the disabled/hidden Automation Space, switch cleanly
        // to the first visible non-automation Space (creating a default Personal Space as
        // defense-in-depth if none exists so activeWorkspaceId is never stranded).
        if (isAutomationWorkspace(m_currentWorkspaceId)) {
            QString fallbackNonAutoId;
            for (auto const& ws : m_workspaces) {
                if (!isAutomationWorkspace(ws.id)) {
                    fallbackNonAutoId = ws.id;
                    break;
                }
            }
            if (fallbackNonAutoId.isEmpty()) {
                WorkspaceEntry defaultSpace;
                defaultSpace.id = workspaceById(QStringLiteral("default"))
                    ? QStringLiteral("space-%1").arg(m_nextWorkspaceId++)
                    : QStringLiteral("default");
                defaultSpace.name = QStringLiteral("Personal");
                defaultSpace.icon.clear();
                defaultSpace.accent = QColor();
                defaultSpace.lastActiveTabId = -1;
                defaultSpace.profileKey = QStringLiteral("space-") + defaultSpace.id;
                m_workspaces.prepend(defaultSpace);
                fallbackNonAutoId = defaultSpace.id;
                emit workspacesChanged();
                scheduleSessionSave();
            }
            switchWorkspace(fallbackNonAutoId);
        }

        // Unload background tabs in the Automation Space cleanly so it consumes zero
        // background WebContent RAM while off, preserving tabs and config non-destructively.
        QVector<int> autoTabIds;
        for (auto const& tab : m_tabs) {
            if (!tab.isEssential && isAutomationWorkspace(tab.workspaceId))
                autoTabIds.append(tab.id);
        }
        for (int tid : autoTabIds) {
            setTabAgentLive(tid, false);
            setTabAgentActive(tid, false);
            setTabAgentBusy(tid, false);
            if (auto const* t = tabById(tid); t && t->isLoaded && t->internalPage.isEmpty())
                unloadTab(tid);
        }
        for (auto const& ws : m_workspaces) {
            if (isAutomationWorkspace(ws.id))
                clearSpaceAttention(ws.id);
        }
        return;
    }

    if (toggledAutoSpaceOn)
        ensureAutomationSpace();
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
        if (WebView::Application::is_initialized())
            RavelWebApplication::the().set_open_url_in_new_tab_handler({});
    }
    for (auto& tab : m_tabs)
        disconnectTabConnections(tab);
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
    case WorkspaceSandboxedRole:
        return !tab.isEssential && isWorkspaceSandboxed(tab.workspaceId);
    case PaneIndexRole:
        return paneIndexForTab(tab.id);
    case ReaderStateRole:
        return tab.readerState;
    case ReaderOnRole:
        return tab.readerState == QStringLiteral("on");
    case IsDraftRole:
        return tab.isDraftTab;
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
        { WorkspaceSandboxedRole, QByteArrayLiteral("workspaceSandboxed") },
        { PaneIndexRole, QByteArrayLiteral("paneIndex") },
        { ReaderStateRole, QByteArrayLiteral("readerState") },
        { ReaderOnRole, QByteArrayLiteral("readerOn") },
        { IsDraftRole, QByteArrayLiteral("isDraft") },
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

QVector<qreal> TabManager::normalizeSplitRatios(QVector<qreal> const& ratios, int count)
{
    if (count <= 0)
        return {};
    if (count == 1)
        return { 1.0 };

    qreal const minR = std::min(kMinSplitPaneRatio, 1.0 / static_cast<qreal>(count));
    QVector<qreal> vals(count, 1.0 / static_cast<qreal>(count));
    if (ratios.size() == count) {
        for (int i = 0; i < count; ++i) {
            qreal const v = ratios.at(i);
            vals[i] = (std::isfinite(v) && v > 0.0) ? v : minR;
        }
    }

    QVector<bool> locked(count, false);
    for (int iter = 0; iter < count; ++iter) {
        int lockedCount = 0;
        qreal unlockedSum = 0.0;
        for (int i = 0; i < count; ++i) {
            if (locked.at(i))
                ++lockedCount;
            else
                unlockedSum += vals.at(i);
        }
        qreal const remainingBudget = std::max<qreal>(0.0, 1.0 - static_cast<qreal>(lockedCount) * minR);
        int const unlockedCount = count - lockedCount;
        if (unlockedCount <= 0)
            break;

        bool anyNewlyLocked = false;
        for (int i = 0; i < count; ++i) {
            if (locked.at(i))
                continue;
            qreal const scaled = (unlockedSum > 0.0)
                ? (vals.at(i) / unlockedSum) * remainingBudget
                : (remainingBudget / static_cast<qreal>(unlockedCount));
            if (scaled < minR - 1e-9) {
                vals[i] = minR;
                locked[i] = true;
                anyNewlyLocked = true;
            } else {
                vals[i] = scaled;
            }
        }
        if (!anyNewlyLocked)
            break;
    }

    qreal sum = 0.0;
    for (qreal v : vals)
        sum += v;
    if (sum > 0.0 && std::abs(sum - 1.0) > 1e-9) {
        vals.last() = std::max(minR, vals.last() + (1.0 - sum));
    }
    return vals;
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
    QString const activeSplitId = activeSplitGroupId();
    if (!activeSplitId.isEmpty()) {
        if (auto const* sg = splitGroupById(activeSplitId)) {
            if (m_hoveredPaneTabId >= 0 && sg->paneTabIds.contains(m_hoveredPaneTabId)) {
                if (auto const* hoveredTab = tabById(m_hoveredPaneTabId); hoveredTab && !hoveredTab->hoveredUrl.isEmpty())
                    return hoveredTab->hoveredUrl;
            }
            if (auto const* active = tabById(m_activeTabId); active && !active->hoveredUrl.isEmpty())
                return active->hoveredUrl;
            for (int paneId : sg->paneTabIds) {
                if (auto const* pane = tabById(paneId); pane && !pane->hoveredUrl.isEmpty())
                    return pane->hoveredUrl;
            }
            return {};
        }
    }
    auto const* tab = tabById(m_activeTabId);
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

QString TabManager::activeFaviconSource() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->faviconSource : QString();
}

bool TabManager::activeHtmlFullscreen() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->htmlFullscreen : false;
}

double TabManager::activeZoomLevel() const
{
    auto* view = activeWebView();
    return view ? view->zoomLevel() : RavelWebViewItem::kDefaultZoomLevel;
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

QVariantList TabManager::activeSplitPanes() const
{
    QVariantList out;
    auto const* active = tabById(m_activeTabId);
    if (!active)
        return out;

    auto makePaneMap = [&](TabEntry const& tab, qreal ratio, qreal startRatio, int paneIndex, int paneCount, int splitPaneIndex) {
        QVariantMap m;
        m.insert(QStringLiteral("tabId"), tab.id);
        m.insert(QStringLiteral("ratio"), ratio);
        m.insert(QStringLiteral("startRatio"), startRatio);
        m.insert(QStringLiteral("paneIndex"), paneIndex);
        m.insert(QStringLiteral("paneCount"), paneCount);
        m.insert(QStringLiteral("splitPaneIndex"), splitPaneIndex);
        m.insert(QStringLiteral("isActivePane"), tab.id == m_activeTabId);
        m.insert(QStringLiteral("title"), tab.title);
        m.insert(QStringLiteral("url"), tab.url);
        m.insert(QStringLiteral("faviconSource"), tab.faviconSource);
        m.insert(QStringLiteral("isLoading"), tab.isLoading);
        m.insert(QStringLiteral("isLoaded"), tab.isLoaded);
        return m;
    };

    if (!active->splitGroupId.isEmpty()) {
        if (auto const* sg = splitGroupById(active->splitGroupId); sg && sg->paneTabIds.size() >= 2) {
            // Render ONLY awake (loaded) panes on the canvas so unloading a split sibling lets the
            // remaining awake pane(s) expand smoothly to fill 100% of the canvas width while the
            // sleeping pane stays paired & dimmed in SplitTabRow (RAV-29).
            QVector<TabEntry const*> awakePanes;
            QVector<qreal> rawRatios;
            QVector<int> origIndices;
            for (int i = 0; i < sg->paneTabIds.size(); ++i) {
                if (auto const* pane = tabById(sg->paneTabIds.at(i)); pane && pane->isLoaded) {
                    awakePanes.append(pane);
                    rawRatios.append(i < sg->paneRatios.size() ? sg->paneRatios.at(i) : (1.0 / static_cast<qreal>(sg->paneTabIds.size())));
                    origIndices.append(i);
                }
            }
            if (awakePanes.size() >= 2) {
                QVector<qreal> const normRatios = normalizeSplitRatios(rawRatios, static_cast<int>(awakePanes.size()));
                qreal acc = 0.0;
                int const count = static_cast<int>(awakePanes.size());
                for (int i = 0; i < count; ++i) {
                    out.append(makePaneMap(*awakePanes.at(i), normRatios.at(i), acc, i, count, origIndices.at(i)));
                    acc += normRatios.at(i);
                }
                return out;
            }
            if (awakePanes.size() == 1) {
                out.append(makePaneMap(*awakePanes.first(), 1.0, 0.0, 0, 1, origIndices.first()));
                return out;
            }
            // All panes in this split group are explicitly unloaded: show a single clean sleeping reload card for the active pane.
            int const activeOrigIdx = sg->paneTabIds.indexOf(active->id);
            out.append(makePaneMap(*active, 1.0, 0.0, 0, 1, activeOrigIdx >= 0 ? activeOrigIdx : 0));
            return out;
        }
    }

    out.append(makePaneMap(*active, 1.0, 0.0, 0, 1, 0));
    return out;
}

QVariantList TabManager::activeSplitPaneIds() const
{
    QVariantList ids;
    auto const* active = tabById(m_activeTabId);
    if (!active)
        return ids;
    if (!active->splitGroupId.isEmpty()) {
        if (auto const* sg = splitGroupById(active->splitGroupId); sg && sg->paneTabIds.size() >= 2) {
            for (int tid : sg->paneTabIds) {
                if (auto const* pane = tabById(tid); pane && pane->isLoaded)
                    ids.append(tid);
            }
            if (!ids.isEmpty())
                return ids;
        }
    }
    ids.append(active->id);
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
        QHash<int, int> nextPaneMap;
        nextPaneMap.reserve(m_tabs.size());
        QVector<int> changedRows;
        for (int i = 0; i < m_tabs.size(); ++i) {
            int const tid = m_tabs.at(i).id;
            int const nextPane = paneIndexForTab(tid);
            nextPaneMap.insert(tid, nextPane);
            if (m_cachedPaneIndices.value(tid, -2) != nextPane)
                changedRows.append(i);
        }
        m_cachedPaneIndices = std::move(nextPaneMap);
        for (int row : changedRows) {
            if (row >= 0 && row < m_tabs.size())
                emitRowDataChanged(row, { PaneIndexRole });
        }
    } while (m_layoutRefreshPending);
    m_refreshingLayoutSignals = false;
}

RavelWebViewItem* TabManager::activeWebView() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->webView.data() : nullptr;
}

QString TabManager::activeWorkspaceName() const
{
    auto const* ws = workspaceById(m_currentWorkspaceId);
    return ws ? ws->name : QStringLiteral("Personal");
}

QColor TabManager::activeWorkspaceAccent() const
{
    auto const* ws = workspaceById(m_currentWorkspaceId);
    if (ws && ws->accent.isValid() && ws->accent.alpha() > 0)
        return ws->accent;
    auto* cfg = effectiveConfig();
    return cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));
}

int TabManager::activeWorkspaceIndex() const
{
    return findWorkspaceIndexById(m_currentWorkspaceId);
}

QString TabManager::profileKeyForWorkspace(QString const& workspaceId) const
{
    if (auto const* ws = workspaceById(workspaceId); ws && !ws->profileKey.isEmpty())
        return ws->profileKey;
    return QStringLiteral("space-default");
}

bool TabManager::spaceNeedsAttention(QString const& workspaceId) const
{
    return !m_spaceAttention.value(workspaceId).isEmpty();
}

QString TabManager::spaceAttentionReason(QString const& workspaceId) const
{
    return m_spaceAttention.value(workspaceId);
}

void TabManager::setSpaceAttention(QString const& workspaceId, QString const& reason)
{
    if (workspaceId.isEmpty() || findWorkspaceIndexById(workspaceId) < 0)
        return;
    QString const cleanReason = reason.trimmed().isEmpty() ? QStringLiteral("attention") : reason.trimmed();
    if (m_spaceAttention.value(workspaceId) == cleanReason)
        return;
    m_spaceAttention.insert(workspaceId, cleanReason);
    emit spaceAttentionChanged(workspaceId);
}

void TabManager::clearSpaceAttention(QString const& workspaceId)
{
    if (m_spaceAttention.remove(workspaceId) > 0)
        emit spaceAttentionChanged(workspaceId);
}

void TabManager::setWorkspaceLastActiveTab(QString const& workspaceId, int tabId)
{
    auto* ws = mutableWorkspaceById(workspaceId);
    auto const* tab = tabById(tabId);
    if (!ws || !tab || tab->isEssential || tab->workspaceId != workspaceId)
        return;
    ws->lastActiveTabId = tabId;
}

bool TabManager::isWorkspaceSandboxed(QString const& workspaceId) const
{
    auto* cfg = effectiveConfig();
    if (!cfg || workspaceId.isEmpty())
        return false;
    QString wsName;
    if (auto const* ws = workspaceById(workspaceId))
        wsName = ws->name;
    return cfg->spaceLoginsMode(workspaceId, wsName) == QStringLiteral("sandboxed");
}

bool TabManager::isAutomationWorkspace(QString const& workspaceId) const
{
    // Identify the dedicated system Automation Space strictly by its canonical workspace ID
    // ("automation"), never by an arbitrary user Space's display name.
    QString const target = workspaceId.trimmed();
    return !target.isEmpty() && target.compare(QStringLiteral("automation"), Qt::CaseInsensitive) == 0;
}

bool TabManager::isTabInSandboxedSpace(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->isEssential)
        return false;
    return isWorkspaceSandboxed(tab->workspaceId);
}

bool TabManager::hasAnySandboxedSpace() const
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    for (auto const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        if (isWorkspaceSandboxed(ws.id))
            return true;
    }
    return false;
}

void TabManager::clearSandbox()
{
    if (WebView::Application::is_initialized())
        RavelWebApplication::the().reset_private_browsing_session();
    // RAV-54: let PrivateSessionKeeper drop the wiped jar before the views below are recreated.
    emit privateSessionReset();
    for (auto const& tab : m_tabs) {
        if (tab.isEssential || !tab.internalPage.isEmpty())
            continue;
        if (!isWorkspaceSandboxed(tab.workspaceId))
            continue;
        if (tab.webView && tab.webView->hasLivePageView())
            tab.webView->recreatePageView();
    }
}

QString TabManager::sessionJarForWorkspace(QString const& workspaceId) const
{
    return isWorkspaceSandboxed(workspaceId) ? QStringLiteral("sandbox") : QStringLiteral("shared");
}

TabManager::SessionJar TabManager::jarFor(QString const& workspaceId, bool essential) const
{
    if (essential)
        return SessionJar::Shared;
    return isWorkspaceSandboxed(workspaceId) ? SessionJar::Sandbox : SessionJar::Shared;
}

TabManager::SessionJar TabManager::jarForTab(TabEntry const& t) const
{
    return jarFor(t.workspaceId, t.isEssential);
}

bool TabManager::sameSpaceOrEssentialSource(TabEntry const& dragged, QString const& targetWs) const
{
    return dragged.isEssential || dragged.workspaceId == targetWs;
}

void TabManager::unloadForSessionBoundary(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return;

    bool const wasLoaded = m_tabs[row].isLoaded;
    if (wasLoaded)
        notifyBeforeTabWake(tabId);
    exitTabHtmlFullscreen(tabId);
    if (auto const* pre = tabById(tabId); pre && pre->readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("space-move"));

    int const resolvedRow = findIndexById(tabId);
    if (resolvedRow < 0)
        return;

    TabEntry& target = m_tabs[resolvedRow];
    if (!target.url.isEmpty())
        target.initialUrl = target.url;
    target.isLoaded = false;
    // B3: explicitlyUnloaded stays false so wakeSplitGroupPanes wakes sibling panes together.
    target.explicitlyUnloaded = false;
    target.lifecycleState = LifecycleState::Discarded;
    target.discardSnapshot.reset();
    target.isLoading = false;
    target.loadProgress = 0.0;
    target.isAudible = false;
    target.isInPip = false;
    target.hoveredUrl.clear();

    // B2: synchronously mark the web view deferred BEFORE any workspaceId/isEssential flip.
    // The tab's kept sessionStorage and history belong to the session it leaves.
    if (target.webView) {
        target.webView->setPendingDiscardRestore(nullptr, {}, {});
        target.webView->setDeferredLoad(true);
    }

    emitRowDataChanged(resolvedRow, {
        IsLoadedRole,
        LifecycleStateRole,
        IsLoadingRole,
        LoadProgressRole,
        IsAudibleRole,
        IsInPipRole,
        HoveredUrlRole,
        InitialUrlRole,
    });
    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Discarded));
    if (wasLoaded)
        emit tabUnloaded(tabId);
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
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned)
            ++count;
    }
    return count;
}

int TabManager::createTabInternal(CreateTabOptions const& opts)
{
    bool const shouldActivate = opts.activate;
    int insertIdx = opts.insertIndex;
    if (shouldActivate && !opts.isDraftTab)
        removeUntouchedDraftTabs(insertIdx >= 0 ? &insertIdx : nullptr);

    int const row = (insertIdx < 0 || insertIdx > m_tabs.size())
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
    entry.isLoaded = true;
    entry.lifecycleState = shouldActivate ? LifecycleState::Active : LifecycleState::Awake;
    entry.isEssential = opts.isEssential;
    entry.isDraftTab = opts.isDraftTab;
    entry.isPinned = opts.isEssential ? false : opts.isPinned;
    entry.groupId = opts.isEssential ? QString() : opts.groupId;
    entry.workspaceId = opts.workspaceId.isEmpty() ? m_currentWorkspaceId : opts.workspaceId;
    entry.spawnedFromTabId = opts.spawnedFromTabId;
    entry.recentlySpawned = opts.recentlySpawned && !shouldActivate;
    // RAV-67: keep monotonic lastActivatedMs for Recent sort and Palette ranking,
    // while userVisited/lastVisitedMs govern MRU close fallback.
    qint64 const stamp = nextActivationTimestamp();
    entry.lastActivatedMs = stamp;
    entry.userVisited = shouldActivate && !opts.isDraftTab;
    entry.lastVisitedMs = entry.userVisited ? stamp : 0;
    entry.lastActiveMs = QDateTime::currentMSecsSinceEpoch();
    entry.lastIdleSinceMs = entry.lastActiveMs;
    applyInternalPageDefaults(entry);

    if (shouldActivate && prevActiveRow >= 0) {
        m_tabs[prevActiveRow].isActive = false;
        m_tabs[prevActiveRow].lastIdleSinceMs = QDateTime::currentMSecsSinceEpoch();
        if (m_tabs[prevActiveRow].lifecycleState == LifecycleState::Active)
            m_tabs[prevActiveRow].lifecycleState = m_tabs[prevActiveRow].isLoaded ? LifecycleState::Awake : LifecycleState::Discarded;
        emitRowDataChanged(prevActiveRow, { IsActiveRole, LifecycleStateRole });
    }

    beginInsertRows(QModelIndex(), row, row);
    m_tabs.insert(row, entry);
    endInsertRows();

    if (entry.isEssential)
        m_essentialSlots.append(essential_tab_slot_key(entry.id));

    emit countChanged();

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

int TabManager::createTab(QString const& url, bool activate, int insertIndex, bool skipStartPage)
{
    CreateTabOptions opts;
    opts.url = url;
    opts.activate = activate;
    opts.insertIndex = insertIndex;
    opts.skipStartPage = skipStartPage;
    opts.workspaceId = m_currentWorkspaceId;
    return createTabInternal(opts);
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

int TabManager::createAgentTab(QString const& workspaceId, QString const& url)
{
    QString const targetWorkspaceId = workspaceId.trimmed();
    if (targetWorkspaceId.isEmpty() || findWorkspaceIndexById(targetWorkspaceId) < 0)
        return -1;
    if (isInternalUrl(url))
        return -1;

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = false;
    opts.skipStartPage = true;
    opts.recentlySpawned = false;
    opts.workspaceId = targetWorkspaceId;
    int const tabId = createTabInternal(opts);
    if (tabId < 0)
        return -1;
    setTabAgentOpened(tabId, true);
    // RAV-42 §1.2: Agent-opened tabs start muted so background tasks never produce surprise audio.
    setTabMuted(tabId, true);
    return tabId;
}

bool TabManager::copyTextToClipboard(QString const& text) const
{
    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;
    clipboard->setText(text, QClipboard::Clipboard);
    return true;
}

void TabManager::requestOpenInPeek(QString const& url, bool focusUrl)
{
    emit openInPeekRequested(url, focusUrl);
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
    outWorkspaceId = source.isEssential ? m_currentWorkspaceId : source.workspaceId;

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

int TabManager::openUrlFromSource(QString const& url, bool activate, int sourceTabId, bool skipStartPage)
{
    if (isInternalUrl(url))
        return -1;

    // RAV-42 §1.4 G4: Popups / target=_blank links spawned from a background Space or an
    // agent-driven/agent-opened tab must NEVER activate, steal focus, switch Space, or
    // launch an external fallback browser.
    bool backgroundAgentSpawn = false;
    if (sourceTabId > 0) {
        if (auto const* src = tabById(sourceTabId)) {
            backgroundAgentSpawn = (!src->isEssential && src->workspaceId != m_currentWorkspaceId)
                || src->agentOpened
                || src->agentActive;
        }
    }

    if (backgroundAgentSpawn) {
        activate = false;
    } else if (!url.trimmed().isEmpty()
        && FallbackLauncher::instance()->tryAutoRedirect(url, /*fromNewTab=*/true, sourceTabId, activate)) {
        return -1;
    }

    QString groupId;
    bool isPinned = false;
    QString workspaceId;
    int const insertIdx = computeSpawnInsertIndex(sourceTabId, groupId, isPinned, workspaceId);

    int spawnedFrom = -1;
    if (sourceTabId > 0 && tabById(sourceTabId) != nullptr)
        spawnedFrom = sourceTabId;

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = activate;
    opts.insertIndex = insertIdx;
    opts.skipStartPage = skipStartPage;
    opts.isPinned = isPinned;
    opts.isEssential = false;
    opts.groupId = groupId;
    opts.workspaceId = workspaceId;
    opts.spawnedFromTabId = spawnedFrom;
    opts.recentlySpawned = !activate && !backgroundAgentSpawn;
    int const newTabId = createTabInternal(opts);
    if (newTabId >= 0 && backgroundAgentSpawn) {
        setTabAgentOpened(newTabId, true);
        setTabMuted(newTabId, true);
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

    int const prevActiveId = m_activeTabId;
    auto const* prevActiveEntry = (prevActiveId >= 0 && prevActiveId != tabId) ? tabById(prevActiveId) : nullptr;
    int const literalPrev = (prevActiveId >= 0 && prevActiveId != tabId)
        ? ((prevActiveEntry && prevActiveEntry->isDraftTab) ? m_draftReturnTabId : prevActiveId)
        : (m_startPageState == QLatin1String("draft") ? m_draftReturnTabId : -1);

    // Switching to another tab discards any untouched draft tab silently.
    if (m_activeTabId >= 0 && m_activeTabId != tabId) {
        if (auto const* active = tabById(m_activeTabId); active && active->isDraftTab)
            removeUntouchedDraftTabs();
    }

    int const updatedTargetRow = findIndexById(tabId);
    if (updatedTargetRow < 0)
        return false;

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
        if (wasDeferred || stateChanged || keptChanged) {
            if (wasDeferred || stateChanged) {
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
        m_tabs[resolvedTargetRow].userVisited = true;
        m_tabs[resolvedTargetRow].lastVisitedMs = stamp;
        m_previousVisitedTabId = literalPrev;
    }
    m_tabs[resolvedTargetRow].lastActiveMs = QDateTime::currentMSecsSinceEpoch();
    m_tabs[resolvedTargetRow].lastIdleSinceMs = m_tabs[resolvedTargetRow].lastActiveMs;
    if (wasDeferred && m_tabs[resolvedTargetRow].initialUrl.isEmpty() && !m_tabs[resolvedTargetRow].url.isEmpty())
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
    emitRowDataChanged(resolvedTargetRow, { IsActiveRole, InitialUrlRole });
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

    emit activeTabStateChanged();
    emit structureChanged();
    if (startPageChanged)
        emit startPageStateChanged();
    return true;
}

bool TabManager::activateTabAt(int index)
{
    if (index < 0 || index >= m_tabs.size())
        return false;
    return activateTab(m_tabs.at(index).id);
}

void TabManager::removeEssentialSlotKey(QString const& slotKey)
{
    m_essentialSlots.removeAll(slotKey);
}

void TabManager::removeTabFromStackInternal(int tabId, bool insertBesideInEssentials)
{
    int const tabRow = findIndexById(tabId);
    if (tabRow < 0)
        return;

    QString const stackId = m_tabs.at(tabRow).stackId;
    if (stackId.isEmpty())
        return;

    int const stackIdx = findStackIndexById(stackId);
    m_tabs[tabRow].stackId.clear();
    emitRowDataChanged(tabRow, { StackIdRole });

    if (stackIdx < 0)
        return;

    TabStackEntry& stack = m_stacks[stackIdx];
    bool const isEssentialStack = stack.isEssential;
    stack.memberTabIds.removeAll(tabId);

    QString const stackSlotKey = essential_stack_slot_key(stackId);
    int const slotIdx = isEssentialStack ? m_essentialSlots.indexOf(stackSlotKey) : -1;

    if (isEssentialStack && insertBesideInEssentials) {
        QString const tabSlotKey = essential_tab_slot_key(tabId);
        m_essentialSlots.removeAll(tabSlotKey);
        if (slotIdx >= 0)
            m_essentialSlots.insert(slotIdx + 1, tabSlotKey);
        else
            m_essentialSlots.append(tabSlotKey);
    }

    if (stack.memberTabIds.size() <= 1) {
        int const remainingId = stack.memberTabIds.isEmpty() ? -1 : stack.memberTabIds.first();
        if (remainingId >= 0) {
            int const remRow = findIndexById(remainingId);
            if (remRow >= 0) {
                m_tabs[remRow].stackId.clear();
                emitRowDataChanged(remRow, { StackIdRole });
            }
            if (isEssentialStack) {
                QString const remKey = essential_tab_slot_key(remainingId);
                int const curStackSlot = m_essentialSlots.indexOf(stackSlotKey);
                if (curStackSlot >= 0)
                    m_essentialSlots[curStackSlot] = remKey;
                else if (!m_essentialSlots.contains(remKey))
                    m_essentialSlots.append(remKey);
            }
        } else if (isEssentialStack) {
            m_essentialSlots.removeAll(stackSlotKey);
        }
        m_stacks.remove(stackIdx);
        return;
    }

    if (stack.mruTabId == tabId)
        stack.mruTabId = stack.memberTabIds.first();
}

void TabManager::removeTabFromSplitInternal(int tabId)
{
    int const tabRow = findIndexById(tabId);
    if (tabRow < 0)
        return;

    QString const splitId = m_tabs.at(tabRow).splitGroupId;
    if (splitId.isEmpty())
        return;

    m_tabs[tabRow].splitGroupId.clear();
    emitRowDataChanged(tabRow, { SplitGroupIdRole });

    int const sgIdx = findSplitGroupIndexById(splitId);
    if (sgIdx < 0)
        return;

    SplitGroupEntry& sg = m_splitGroups[sgIdx];
    int const paneIdx = sg.paneTabIds.indexOf(tabId);
    if (paneIdx >= 0) {
        sg.paneTabIds.remove(paneIdx);
        if (paneIdx < sg.paneRatios.size())
            sg.paneRatios.remove(paneIdx);
    }

    if (sg.paneTabIds.size() <= 1) {
        if (!sg.paneTabIds.isEmpty()) {
            int const remRow = findIndexById(sg.paneTabIds.first());
            if (remRow >= 0) {
                m_tabs[remRow].splitGroupId.clear();
                emitRowDataChanged(remRow, { SplitGroupIdRole });
            }
        }
        m_splitGroups.remove(sgIdx);
        return;
    }

    sg.paneRatios = normalizeSplitRatios(sg.paneRatios, static_cast<int>(sg.paneTabIds.size()));
}

void TabManager::wakeSplitGroupPanes(QString const& splitGroupId)
{
    auto const* sg = splitGroupById(splitGroupId);
    if (!sg)
        return;

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const pRow = findIndexById(paneId);
        if (pRow < 0)
            continue;
        if (m_tabs[pRow].explicitlyUnloaded)
            continue;
        notifyBeforeTabWake(paneId);
        bool const wasDeferred = !m_tabs[pRow].isLoaded;
        LifecycleState const nextState = m_tabs[pRow].isActive ? LifecycleState::Active : LifecycleState::Awake;
        bool const stateChanged = (m_tabs[pRow].lifecycleState != nextState);
        m_tabs[pRow].isLoaded = true;
        m_tabs[pRow].lifecycleState = nextState;
        m_tabs[pRow].lastActiveMs = nowMs;
        if (m_tabs[pRow].webView && m_tabs[pRow].webView->deferredLoad())
            m_tabs[pRow].webView->setDeferredLoad(false);
        if (wasDeferred || stateChanged) {
            emitRowDataChanged(pRow, { IsLoadedRole, LifecycleStateRole });
            if (stateChanged)
                emit tabLifecycleStateChanged(paneId, lifecycleStateToString(nextState));
        }
    }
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
    if (tab.isDraftTab)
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
    bool const sandboxed = isWorkspaceSandboxed(workspaceId);
    QSet<int> const otherWindowTabs = activeTabIdsInOtherWindows(forWindowKey);

    auto qualifiesBase = [&](TabEntry const& cand) -> bool {
        if (cand.isDraftTab)
            return false;
        if (exclude.contains(cand.id) || otherWindowTabs.contains(cand.id))
            return false;
        bool const inSpace = !cand.isEssential && cand.workspaceId == workspaceId;
        bool const allowedEssential = allowEssentials && !sandboxed && cand.isEssential;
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

int TabManager::pickFallbackTabIdForWorkspace(QString const& workspaceId) const
{
    return pickFallbackTabIdForWorkspace(workspaceId, {});
}

int TabManager::pickFallbackTabIdForWorkspace(QString const& workspaceId, QSet<int> const& exclude) const
{
    return pickNextTabId(workspaceId, exclude, -1, QStringLiteral("main"), !isWorkspaceSandboxed(workspaceId));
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

void TabManager::activateFallbackOnScreen(QSet<int> const& leaving, bool quiet)
{
    showNextAfterLeaving(-1, leaving, quiet);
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

void TabManager::setCloseHooksForTesting(CloseHooksForTesting hooks)
{
    m_closeHooksForTesting = std::move(hooks);
}

void TabManager::setCloseTimeoutMsForTesting(int timeoutMs)
{
    m_closeTimeoutMs = (timeoutMs > 0) ? timeoutMs : kDefaultCloseTimeoutMs;
}

void TabManager::notifyBeforeUnloadRequestedForTesting(int tabId)
{
    handleTabBeforeUnloadRequested(tabId);
}

void TabManager::notifyBeforeUnloadAnsweredForTesting(int tabId, bool leave)
{
    handleTabBeforeUnloadAnswered(tabId, leave);
}

void TabManager::notifyEngineClosedForTesting(int tabId)
{
    handleTabCloseRequested(tabId);
}

void TabManager::notifyPreflightCompletedForTesting(int tabId, bool approved)
{
    handleQuitPreflightResult(tabId, m_quitPreflightGeneration, approved);
}

void TabManager::notifyWebContentCrashedForTesting(int tabId)
{
    handleTabWebContentCrashed(tabId);
}

void TabManager::notifyBeforeUnloadDismissedForTesting(int tabId)
{
    handleTabBeforeUnloadDismissed(tabId);
}

bool TabManager::isLiveWebTab(TabEntry const& tab) const
{
    if (m_closeHooksForTesting.isLiveWebTab)
        return m_closeHooksForTesting.isLiveWebTab(tab.id);
    return tab.internalPage.isEmpty() && tab.isLoaded && tab.lifecycleState != LifecycleState::Discarded
        && tab.webView != nullptr && tab.webView->hasLivePage();
}

bool TabManager::needsBeforeUnloadCheckForTab(TabEntry const& tab) const
{
    if (m_closeHooksForTesting.needsBeforeUnloadCheck)
        return m_closeHooksForTesting.needsBeforeUnloadCheck(tab.id);
    return tab.webView != nullptr && tab.webView->needsBeforeUnloadCheck();
}

void TabManager::focusTabForBeforeUnload(int tabId)
{
    auto const* tab = tabById(tabId);
    if (!tab)
        return;
    if (!tab->isEssential && tab->workspaceId != m_currentWorkspaceId)
        switchWorkspace(tab->workspaceId);
    activateTab(tabId);
}

void TabManager::cancelPendingTabCloseTimer(int tabId)
{
    auto it = m_pendingTabCloses.find(tabId);
    if (it == m_pendingTabCloses.end())
        return;
    QPointer<QTimer> timer = it.value().timer;
    m_pendingTabCloses.erase(it);
    if (timer) {
        timer->stop();
        timer->deleteLater();
    }
}

void TabManager::cancelSingleTabPendingCloses(QSet<int> const* filterIds)
{
    QList<int> const pendingIds = m_pendingTabCloses.keys();
    for (int const pendingId : pendingIds) {
        if (filterIds && !filterIds->contains(pendingId))
            continue;
        cancelPendingTabCloseTimer(pendingId);
        if (auto const* tab = tabById(pendingId); tab && tab->webView && tab->webView->beforeUnloadPending())
            tab->webView->cancelPendingBeforeUnload(true, false, /*notifyDismissed=*/false);
    }
}

void TabManager::handleTabCloseRequested(int tabId)
{
    if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.contains(tabId)) {
        finishDrainedQuitTab(tabId);
        return;
    }
    closeTab(tabId);
}

void TabManager::handleTabBeforeUnloadRequested(int tabId)
{
    bool const isPendingClose = m_pendingTabCloses.contains(tabId);
    bool const isCurrentQuitPreflight = (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId);
    if (!isPendingClose && !isCurrentQuitPreflight)
        return;

    if (isPendingClose) {
        PendingTabClose& pending = m_pendingTabCloses[tabId];
        pending.promptShowing = true;
        if (pending.timer)
            pending.timer->stop();
    }
    if (isCurrentQuitPreflight)
        m_quitTimer.stop();

    focusTabForBeforeUnload(tabId);
    emit beforeUnloadPromptShown(tabId);
}

void TabManager::handleTabBeforeUnloadAnswered(int tabId, bool leave)
{
    if (m_pendingTabCloses.contains(tabId)) {
        if (!leave) {
            cancelPendingTabCloseTimer(tabId);
        } else {
            PendingTabClose& pending = m_pendingTabCloses[tabId];
            pending.promptShowing = false;
            if (pending.timer)
                pending.timer->start(m_closeTimeoutMs);
        }
    }
    if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId && leave)
        m_quitTimer.start(m_closeTimeoutMs);
}

void TabManager::handleTabBeforeUnloadDismissed(int tabId)
{
    if (m_pendingTabCloses.contains(tabId))
        cancelPendingTabCloseTimer(tabId);
    if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId) {
        auto const* tab = tabById(tabId);
        bool const promptVisible = tab && tab->webView && tab->webView->beforeUnloadPending();
        if (!promptVisible)
            m_quitTimer.start(m_closeTimeoutMs);
    }
}

void TabManager::handleTabWebContentCrashed(int tabId)
{
    if (m_pendingTabCloses.contains(tabId)) {
        cancelPendingTabCloseTimer(tabId);
        closeTab(tabId);
    }
    if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId) {
        m_quitTimer.stop();
        m_quitTimedOutTabs.insert(tabId);
        m_quitCurrentTabId = -1;
        ++m_quitPreflightGeneration;
        advanceQuitPreflight();
    } else if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.contains(tabId)) {
        finishDrainedQuitTab(tabId);
    }
}

void TabManager::advanceQuitPreflight()
{
    while (!m_quitPreflightQueue.isEmpty()) {
        int const tabId = m_quitPreflightQueue.takeFirst();
        auto const* tab = tabById(tabId);
        if (!tab || !isLiveWebTab(*tab))
            continue;
        if (!needsBeforeUnloadCheckForTab(*tab))
            continue;

        m_quitCurrentTabId = tabId;
        quint64 const generation = ++m_quitPreflightGeneration;
        notifyBeforeTabWake(tabId);
        m_quitTimer.start(m_closeTimeoutMs);

        if (m_closeHooksForTesting.requestClosePreflight) {
            m_closeHooksForTesting.requestClosePreflight(tabId);
        } else if (tab->webView) {
            QPointer<TabManager> safeThis(this);
            tab->webView->requestClosePreflight([safeThis, tabId, generation](bool approved) {
                if (safeThis)
                    safeThis->handleQuitPreflightResult(tabId, generation, approved);
            });
        } else {
            handleQuitPreflightResult(tabId, generation, true);
        }
        return;
    }

    beginQuitDrain();
}

void TabManager::handleQuitPreflightResult(int tabId, quint64 generation, bool approved)
{
    if (m_quitPhase != QuitPhase::Preflight || m_quitCurrentTabId != tabId || generation != m_quitPreflightGeneration)
        return;

    m_quitTimer.stop();
    m_quitCurrentTabId = -1;

    if (!approved) {
        BatchCloseKind const kind = m_batchCloseKind;
        std::function<void()> cancelCb = std::move(m_batchCancelAction);
        m_quitPhase = QuitPhase::Idle;
        m_batchCloseKind = BatchCloseKind::None;
        m_batchTargetTabIds.clear();
        m_batchCommitAction = {};
        m_batchCancelAction = {};
        m_quitPreflightQueue.clear();
        m_quitTimedOutTabs.clear();
        m_quitDrainingTabs.clear();
        if (kind == BatchCloseKind::BulkClose) {
            emit bulkCloseCancelled();
        } else {
            if (cancelCb)
                cancelCb();
            emit windowCloseCancelled();
        }
        return;
    }

    advanceQuitPreflight();
}

void TabManager::beginQuitDrain()
{
    m_quitDrainingTabs.clear();
    QVector<int> idsToDrain;
    QVector<int> cleanDetachedBulkIds;
    if (m_batchCloseKind == BatchCloseKind::BulkClose) {
        for (int const tid : m_batchTargetTabIds) {
            if (m_quitTimedOutTabs.contains(tid))
                continue;
            auto const* tab = tabById(tid);
            if (!tab || !isLiveWebTab(*tab))
                continue;
            if (!needsBeforeUnloadCheckForTab(*tab)) {
                cleanDetachedBulkIds.append(tid);
            } else {
                idsToDrain.append(tid);
                m_quitDrainingTabs.insert(tid);
            }
        }
    } else {
        for (auto const& tab : m_tabs) {
            if (!m_quitTimedOutTabs.contains(tab.id) && isLiveWebTab(tab)) {
                idsToDrain.append(tab.id);
                m_quitDrainingTabs.insert(tab.id);
            }
        }
    }

    for (int const tid : cleanDetachedBulkIds) {
        notifyBeforeTabWake(tid);
        auto const* tab = tabById(tid);
        if (m_closeHooksForTesting.requestClose)
            m_closeHooksForTesting.requestClose(tid);
        else if (tab && tab->webView)
            tab->webView->detachForCleanClose(m_closeTimeoutMs);
    }

    if (idsToDrain.isEmpty()) {
        finishBatchClose();
        return;
    }

    m_quitPhase = QuitPhase::Draining;
    m_quitTimer.start(m_closeTimeoutMs);

    for (int const tabId : idsToDrain) {
        if (!m_quitDrainingTabs.contains(tabId))
            continue;
        auto const* tab = tabById(tabId);
        if (!tab || !isLiveWebTab(*tab)) {
            m_quitDrainingTabs.remove(tabId);
            continue;
        }
        notifyBeforeTabWake(tabId);
        if (m_closeHooksForTesting.requestCloseWithoutPrompting)
            m_closeHooksForTesting.requestCloseWithoutPrompting(tabId);
        else if (tab->webView)
            tab->webView->requestCloseWithoutPrompting();
    }

    if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
        finishBatchClose();
}

void TabManager::finishDrainedQuitTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row >= 0) {
        notifyBeforeTabWake(tabId);
        clearReaderModelSilent(m_tabs[row]);
        if (m_batchCloseKind == BatchCloseKind::RestartCallback) {
            if (!m_restartDrainedTabIds.contains(tabId))
                m_restartDrainedTabIds.append(tabId);
            if (m_tabs[row].webView) {
                if (m_tabs[row].webView->deferredLoad())
                    m_tabs[row].webView->unloadPageView();
                else
                    m_tabs[row].webView->setDeferredLoad(true);
            }
        } else {
            disconnectTabConnections(m_tabs[row]);
            if (m_tabs[row].webView)
                m_tabs[row].webView->shutdown();
        }
    }
    m_quitDrainingTabs.remove(tabId);
    if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
        finishBatchClose();
}

void TabManager::finishBatchClose()
{
    BatchCloseKind const kind = m_batchCloseKind;
    std::function<void()> commitCb = std::move(m_batchCommitAction);
    m_quitTimer.stop();
    m_quitCurrentTabId = -1;
    m_batchTargetTabIds.clear();
    m_batchCommitAction = {};
    m_batchCancelAction = {};
    m_quitPreflightQueue.clear();
    m_quitDrainingTabs.clear();
    m_quitTimedOutTabs.clear();

    if (kind == BatchCloseKind::BulkClose) {
        m_quitPhase = QuitPhase::Idle;
        m_batchCloseKind = BatchCloseKind::None;
        if (commitCb)
            commitCb();
        return;
    }

    m_quitPhase = QuitPhase::Approved;
    m_batchCloseKind = BatchCloseKind::None;
    if (kind == BatchCloseKind::RestartCallback) {
        if (commitCb)
            commitCb();
        return;
    }
    emit windowCloseApproved();
}

void TabManager::onQuitTimeout()
{
    if (m_quitPhase == QuitPhase::Preflight) {
        if (m_quitCurrentTabId >= 0) {
            int const timedOutTabId = m_quitCurrentTabId;
            m_quitTimedOutTabs.insert(timedOutTabId);
            if (auto const* tab = tabById(timedOutTabId); tab && tab->webView)
                tab->webView->cancelPendingBeforeUnload(false);
            m_quitCurrentTabId = -1;
            ++m_quitPreflightGeneration;
        }
        advanceQuitPreflight();
        return;
    }

    if (m_quitPhase == QuitPhase::Draining) {
        QVector<int> const remaining(m_quitDrainingTabs.begin(), m_quitDrainingTabs.end());
        for (int const tabId : remaining)
            finishDrainedQuitTab(tabId);
        if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
            finishBatchClose();
    }
}

bool TabManager::requestCloseTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    TabEntry const& tab = m_tabs.at(row);
    if (!isLiveWebTab(tab))
        return closeTab(tabId);

    if (m_pendingTabCloses.contains(tabId)) {
        PendingTabClose const& pending = m_pendingTabCloses.value(tabId);
        bool const promptVisible = tab.webView ? tab.webView->beforeUnloadPending() : pending.promptShowing;
        if (promptVisible) {
            focusTabForBeforeUnload(tabId);
            return true;
        }
        if (pending.timer && pending.timer->isActive())
            return true;
        cancelPendingTabCloseTimer(tabId);
    }

    if (!needsBeforeUnloadCheckForTab(tab)) {
        notifyBeforeTabWake(tabId);
        if (m_closeHooksForTesting.requestClose)
            m_closeHooksForTesting.requestClose(tabId);
        else if (tab.webView)
            tab.webView->detachForCleanClose(m_closeTimeoutMs);
        return (findIndexById(tabId) >= 0) ? closeTab(tabId) : true;
    }

    notifyBeforeTabWake(tabId);

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    m_pendingTabCloses.insert(tabId, PendingTabClose { timer, false });
    connect(timer, &QTimer::timeout, this, [this, tabId]() {
        if (!m_pendingTabCloses.contains(tabId))
            return;
        cancelPendingTabCloseTimer(tabId);
        if (auto const* tab = tabById(tabId); tab && tab->webView)
            tab->webView->cancelPendingBeforeUnload(false);
        closeTab(tabId);
    });
    timer->start(m_closeTimeoutMs);

    if (m_closeHooksForTesting.requestClose)
        m_closeHooksForTesting.requestClose(tabId);
    else if (tab.webView)
        tab.webView->requestClose();
    return true;
}

bool TabManager::answerBeforeUnload(int tabId, bool leave)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    if (m_closeHooksForTesting.answerBeforeUnload) {
        m_closeHooksForTesting.answerBeforeUnload(tabId, leave);
        handleTabBeforeUnloadAnswered(tabId, leave);
        return true;
    }

    auto const& tab = m_tabs.at(row);
    if (tab.webView && tab.webView->beforeUnloadPending()) {
        tab.webView->answerBeforeUnload(leave);
        return true;
    }
    return false;
}

TabManager::BatchStartOutcome TabManager::startQuitOrRestartBatch(
    BatchCloseKind kind,
    std::function<void()> onApproved,
    std::function<void()> onCancelled)
{
    if (m_quitPhase == QuitPhase::Approved)
        return BatchStartOutcome::NoLiveTabsImmediate;

    if (m_quitPhase == QuitPhase::Preflight && m_batchCloseKind == BatchCloseKind::BulkClose) {
        m_quitTimer.stop();
        if (m_quitCurrentTabId >= 0) {
            if (auto const* tab = tabById(m_quitCurrentTabId); tab && tab->webView && tab->webView->beforeUnloadPending())
                tab->webView->cancelPendingBeforeUnload(true, false, /*notifyDismissed=*/false);
        }
        m_quitCurrentTabId = -1;
        ++m_quitPreflightGeneration;
        m_quitPhase = QuitPhase::Idle;
        m_batchCloseKind = BatchCloseKind::None;
        m_batchTargetTabIds.clear();
        m_batchCommitAction = {};
        m_batchCancelAction = {};
        m_quitPreflightQueue.clear();
        m_quitTimedOutTabs.clear();
        m_quitDrainingTabs.clear();
        emit bulkCloseCancelled();
    } else if (m_quitPhase == QuitPhase::Draining && m_batchCloseKind == BatchCloseKind::BulkClose) {
        QVector<int> const remaining(m_quitDrainingTabs.begin(), m_quitDrainingTabs.end());
        for (int const tabId : remaining)
            finishDrainedQuitTab(tabId);
        if (m_quitPhase == QuitPhase::Draining)
            finishBatchClose();
    }

    if (m_quitPhase == QuitPhase::Preflight) {
        if (m_quitCurrentTabId >= 0) {
            if (auto const* tab = tabById(m_quitCurrentTabId); tab && tab->webView && tab->webView->beforeUnloadPending())
                focusTabForBeforeUnload(m_quitCurrentTabId);
        }
        return BatchStartOutcome::AsyncInFlight;
    }
    if (m_quitPhase == QuitPhase::Draining)
        return BatchStartOutcome::AsyncInFlight;

    QVector<int> liveIds;
    if (auto const* active = tabById(m_activeTabId); active && isLiveWebTab(*active))
        liveIds.append(active->id);
    for (auto const& tab : m_tabs) {
        if (tab.id != m_activeTabId && isLiveWebTab(tab))
            liveIds.append(tab.id);
    }

    if (liveIds.isEmpty())
        return BatchStartOutcome::NoLiveTabsImmediate;

    cancelSingleTabPendingCloses(nullptr);

    m_quitPhase = QuitPhase::Preflight;
    m_batchCloseKind = kind;
    m_batchTargetTabIds = liveIds;
    m_batchCommitAction = std::move(onApproved);
    m_batchCancelAction = std::move(onCancelled);
    m_quitPreflightQueue = std::move(liveIds);
    m_quitTimedOutTabs.clear();
    m_quitDrainingTabs.clear();
    m_restartDrainedTabIds.clear();
    m_quitCurrentTabId = -1;
    advanceQuitPreflight();
    return (m_quitPhase == QuitPhase::Approved)
        ? BatchStartOutcome::CompletedSynchronously
        : BatchStartOutcome::AsyncInFlight;
}

bool TabManager::prepareWindowClose()
{
    return startQuitOrRestartBatch(BatchCloseKind::WindowClose, {}, {}) != BatchStartOutcome::AsyncInFlight;
}

bool TabManager::prepareQuitForCallback(std::function<void()> onApproved, std::function<void()> onCancelled)
{
    BatchStartOutcome const outcome = startQuitOrRestartBatch(
        BatchCloseKind::RestartCallback,
        std::move(onApproved),
        std::move(onCancelled));
    return outcome == BatchStartOutcome::NoLiveTabsImmediate;
}

void TabManager::recoverFromFailedRestart()
{
    if (m_quitPhase != QuitPhase::Approved && m_restartDrainedTabIds.isEmpty())
        return;

    m_quitPhase = QuitPhase::Idle;
    m_batchCloseKind = BatchCloseKind::None;
    m_quitTimer.stop();
    m_quitCurrentTabId = -1;
    m_quitPreflightQueue.clear();
    m_quitDrainingTabs.clear();
    m_quitTimedOutTabs.clear();
    m_batchTargetTabIds.clear();
    m_batchCommitAction = {};
    m_batchCancelAction = {};

    QSet<int> visibleIds;
    if (m_activeTabId >= 0)
        visibleIds.insert(m_activeTabId);
    QString const activeSplitId = activeSplitGroupId();
    if (!activeSplitId.isEmpty()) {
        if (auto const* sg = splitGroupById(activeSplitId)) {
            for (int const paneId : sg->paneTabIds)
                visibleIds.insert(paneId);
        }
    }

    QVector<int> const drained = std::exchange(m_restartDrainedTabIds, {});
    for (int const tabId : drained) {
        int const row = findIndexById(tabId);
        if (row < 0)
            continue;
        TabEntry& tab = m_tabs[row];
        if (tab.initialUrl.isEmpty() && !tab.url.isEmpty())
            tab.initialUrl = tab.url;

        bool const reloadNow = visibleIds.contains(tabId);
        if (reloadNow) {
            tab.isLoaded = true;
            tab.lifecycleState = LifecycleState::Active;
            if (tab.webView)
                tab.webView->setDeferredLoad(false);
            emitRowDataChanged(row, { IsLoadedRole, LifecycleStateRole, InitialUrlRole });
        } else {
            tab.isLoaded = false;
            tab.lifecycleState = LifecycleState::Discarded;
            tab.isLoading = false;
            tab.loadProgress = 0.0;
            tab.isAudible = false;
            tab.isInPip = false;
            tab.hoveredUrl.clear();
            if (tab.webView)
                tab.webView->setDeferredLoad(true);
            emitRowDataChanged(row, {
                IsLoadedRole,
                LifecycleStateRole,
                IsLoadingRole,
                LoadProgressRole,
                IsAudibleRole,
                IsInPipRole,
                HoveredUrlRole,
                InitialUrlRole,
            });
            emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Discarded));
        }
        if (m_closeHooksForTesting.restoreDrainedTab)
            m_closeHooksForTesting.restoreDrainedTab(tabId, reloadNow);
    }

    emit activeTabStateChanged();
    emit structureChanged();
}

bool TabManager::requestBulkClose(QVector<int> candidateTabIds, std::function<void()> commitAction)
{
    if (m_quitPhase != QuitPhase::Idle) {
        if (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId >= 0) {
            if (auto const* tab = tabById(m_quitCurrentTabId); tab && tab->webView && tab->webView->beforeUnloadPending())
                focusTabForBeforeUnload(m_quitCurrentTabId);
        }
        return false;
    }

    QVector<int> liveIds;
    QSet<int> seen;
    if (candidateTabIds.contains(m_activeTabId)) {
        if (auto const* active = tabById(m_activeTabId); active && isLiveWebTab(*active)) {
            liveIds.append(active->id);
            seen.insert(active->id);
        }
    }
    for (int const tid : candidateTabIds) {
        if (seen.contains(tid))
            continue;
        auto const* tab = tabById(tid);
        if (tab && isLiveWebTab(*tab)) {
            liveIds.append(tid);
            seen.insert(tid);
        }
    }

    if (liveIds.isEmpty()) {
        if (commitAction)
            commitAction();
        return true;
    }

    bool anyNeedsCheck = false;
    for (int const tid : liveIds) {
        if (auto const* tab = tabById(tid); tab && needsBeforeUnloadCheckForTab(*tab)) {
            anyNeedsCheck = true;
            break;
        }
    }

    cancelSingleTabPendingCloses(&seen);

    if (!anyNeedsCheck) {
        for (int const tid : liveIds) {
            notifyBeforeTabWake(tid);
            auto const* tab = tabById(tid);
            if (m_closeHooksForTesting.requestClose)
                m_closeHooksForTesting.requestClose(tid);
            else if (tab && tab->webView)
                tab->webView->detachForCleanClose(m_closeTimeoutMs);
        }
        if (commitAction)
            commitAction();
        return true;
    }

    m_quitPhase = QuitPhase::Preflight;
    m_batchCloseKind = BatchCloseKind::BulkClose;
    m_batchTargetTabIds = liveIds;
    m_batchCommitAction = std::move(commitAction);
    m_batchCancelAction = {};
    m_quitPreflightQueue = liveIds;
    m_quitTimedOutTabs.clear();
    m_quitDrainingTabs.clear();
    m_restartDrainedTabIds.clear();
    m_quitCurrentTabId = -1;
    advanceQuitPreflight();
    return true;
}

bool TabManager::closeTab(int tabId)
{
    return closeTabInternal(tabId, /*quiet=*/false);
}

bool TabManager::closeTabFromAgent(int tabId)
{
    return closeTabInternal(tabId, /*quiet=*/true);
}

bool TabManager::closeTabInternal(int tabId, bool quiet)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    cancelPendingTabCloseTimer(tabId);
    m_quitPreflightQueue.removeAll(tabId);
    m_batchTargetTabIds.removeAll(tabId);
    m_quitDrainingTabs.remove(tabId);
    bool const wasCurrentQuitPreflight = (m_quitPhase == QuitPhase::Preflight && m_quitCurrentTabId == tabId);
    if (wasCurrentQuitPreflight) {
        m_quitTimer.stop();
        m_quitCurrentTabId = -1;
        ++m_quitPreflightGeneration;
    }

    bool const wasActive = (m_activeTabId == tabId);
    bool const wasEssential = m_tabs.at(row).isEssential;
    bool const wasDraftTab = m_tabs.at(row).isDraftTab;
    QString const activeSplitBefore = activeSplitGroupId();

    // Capture a Reopen Closed Tab record (Ctrl+Shift+T, RAV-35) for real non-internal web tabs,
    // stripping URL credentials and fragments before storage so secrets never linger in memory.
    std::optional<ClosedTabRecord> closedRecord;
    {
        TabEntry const& closing = m_tabs.at(row);
        QString const trimmedUrl = closing.url.trimmed();
        // RAV-42 §1.2 & RAV-67: Agent-opened and untouched draft tabs skip m_closedTabs so
        // Ctrl+Shift+T never resurrects them.
        if (!closing.agentOpened
            && !closing.isDraftTab
            && closing.internalPage.isEmpty()
            && !trimmedUrl.isEmpty()
            && !isInternalUrl(trimmedUrl)
            && trimmedUrl != QStringLiteral("about:blank")
            && !trimmedUrl.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive)
            && !trimmedUrl.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
            QUrl const parsedClosed(trimmedUrl);
            QString const sanitizedUrl = parsedClosed.isValid()
                ? parsedClosed.toString(QUrl::RemoveUserInfo | QUrl::RemoveFragment)
                : trimmedUrl;
            if (!sanitizedUrl.isEmpty()) {
                ClosedTabRecord rec;
                rec.url = sanitizedUrl;
                rec.title = closing.title;
                rec.faviconSource = closing.faviconSource;
                rec.workspaceId = closing.workspaceId;
                rec.groupId = closing.groupId;
                if (!closing.stackId.isEmpty()) {
                    rec.stackId = closing.stackId;
                    if (auto const* st = stackById(closing.stackId)) {
                        rec.stackName = st->name;
                        rec.stackMemberIndex = static_cast<int>(st->memberTabIds.indexOf(tabId));
                        for (int memberId : st->memberTabIds) {
                            if (memberId != tabId) {
                                rec.stackSiblingTabId = memberId;
                                break;
                            }
                        }
                    }
                }
                rec.isPinned = closing.isPinned;
                rec.isEssential = closing.isEssential;
                rec.index = row;
                rec.closedAtMs = QDateTime::currentMSecsSinceEpoch();
                closedRecord = std::move(rec);
            }
        }
    }

    exitTabHtmlFullscreen(tabId);
    int const refreshedRow = findIndexById(tabId);
    if (refreshedRow < 0)
        return false;

    int splitSiblingFallbackId = -1;
    QString const closingSplitId = m_tabs.at(refreshedRow).splitGroupId;
    if (!closingSplitId.isEmpty()) {
        if (auto const* sg = splitGroupById(closingSplitId)) {
            int const pIdx = sg->paneTabIds.indexOf(tabId);
            if (pIdx >= 0) {
                if (pIdx + 1 < sg->paneTabIds.size())
                    splitSiblingFallbackId = sg->paneTabIds.at(pIdx + 1);
                else if (pIdx - 1 >= 0)
                    splitSiblingFallbackId = sg->paneTabIds.at(pIdx - 1);
            }
        }
        removeTabFromSplitInternal(tabId);
    }

    if (!m_tabs.at(refreshedRow).stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
    else if (wasEssential)
        removeEssentialSlotKey(essential_tab_slot_key(tabId));

    // Re-fetch row after stack cleanup (indices haven't changed, but stay defensive).
    int const removeRow = findIndexById(tabId);
    if (removeRow < 0)
        return false;

    // Synchronously thaw BEFORE tearing down WebContent so IPC/exit never stalls on a frozen process.
    notifyBeforeTabWake(tabId);
    clearReaderModelSilent(m_tabs[removeRow]);
    m_testNavGenOverrides.remove(tabId);
    disconnectTabConnections(m_tabs[removeRow]);
    if (m_tabs[removeRow].webView)
        m_tabs[removeRow].webView->shutdown();

    beginRemoveRows(QModelIndex(), removeRow, removeRow);
    m_tabs.remove(removeRow);
    endRemoveRows();
    pruneCollapsedKeptTabs();

    if (closedRecord.has_value()) {
        m_closedTabs.append(std::move(*closedRecord));
        while (m_closedTabs.size() > kMaxClosedTabs)
            m_closedTabs.removeFirst();
        ++m_closedTabsRevision;
        emit closedTabsChanged();
    }

    for (auto& ws : m_workspaces) {
        if (ws.lastActiveTabId == tabId)
            ws.lastActiveTabId = -1;
    }
    int const literalPrev = (m_previousVisitedTabId != tabId && tabById(m_previousVisitedTabId) != nullptr)
        ? m_previousVisitedTabId
        : -1;
    if (m_previousVisitedTabId == tabId)
        m_previousVisitedTabId = -1;
    if (m_hoveredPaneTabId == tabId)
        m_hoveredPaneTabId = -1;

    emit countChanged();
    emit tabClosed(tabId);
    emit workspacesChanged();

    auto maybeOpenWebsiteDraftOnClose = [&]() -> bool {
        if (quiet || wasDraftTab)
            return false;
        auto const* cfg = effectiveConfig();
        if (configured_new_tab_page(cfg) != QLatin1String("website"))
            return false;
        QString const websiteUrl = RavelConfig::normalizeNewTabUrl(configured_new_tab_url(cfg));
        if (websiteUrl.isEmpty())
            return false;
        m_startPageHandoffTimer.stop();
        m_draftReturnTabId = -1;
        m_quietResting = false;
        if (createDraftWebsiteTab(websiteUrl) >= 0) {
            emit draftStarted();
            return true;
        }
        return false;
    };

    if (m_tabs.isEmpty()) {
        if (wasActive) {
            deactivateActiveTabInternal();
            emit structureChanged();
            if (!maybeOpenWebsiteDraftOnClose())
                enterRestingStartPage(quiet);
            if (wasDraftTab)
                emit draftCancelled();
        } else {
            emit structureChanged();
            if (quiet && m_startPageState == QLatin1String("resting") && !m_quietResting) {
                m_quietResting = true;
                emit startPageStateChanged();
            }
        }
        if (wasCurrentQuitPreflight)
            advanceQuitPreflight();
        else if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
            finishBatchClose();
        return true;
    }

    if (wasActive) {
        // RAV-67: Use shared awake-MRU rule (split sibling first, immediate-previous awake pinned/Essential,
        // MRU awake ordinary tab, or awake Ctrl+click child; never wake sleeping tabs or collapsed folders).
        int const nextId = pickNextTabId(
            m_currentWorkspaceId,
            {},
            splitSiblingFallbackId,
            QStringLiteral("main"),
            true,
            literalPrev,
            tabId);
        if (nextId >= 0) {
            activateTab(nextId);
        } else {
            deactivateActiveTabInternal();
            emit structureChanged();
            if (!maybeOpenWebsiteDraftOnClose())
                enterRestingStartPage(quiet);
        }
        if (wasDraftTab)
            emit draftCancelled();
    } else {
        if (!closingSplitId.isEmpty() && closingSplitId == activeSplitBefore)
            emit activeTabStateChanged();
        emit structureChanged();
    }

    if (wasCurrentQuitPreflight)
        advanceQuitPreflight();
    else if (m_quitPhase == QuitPhase::Draining && m_quitDrainingTabs.isEmpty())
        finishBatchClose();

    return true;
}

int TabManager::reopenLastClosedTab()
{
    if (m_closedTabs.isEmpty())
        return -1;

    // Scope Ctrl+Shift+T strictly to the active Space (plus non-sandboxed global Essentials
    // and tabs orphaned by a deleted Space) so reopening in Space A never yanks the user into Space B (RAV-35).
    bool const activeSandboxed = isWorkspaceSandboxed(m_currentWorkspaceId);
    int matchIdx = -1;
    for (int i = static_cast<int>(m_closedTabs.size()) - 1; i >= 0; --i) {
        ClosedTabRecord const& candidate = m_closedTabs.at(i);
        if (candidate.workspaceId == m_currentWorkspaceId
            || (!activeSandboxed && (candidate.isEssential || workspaceById(candidate.workspaceId) == nullptr))) {
            matchIdx = i;
            break;
        }
    }
    if (matchIdx < 0)
        return -1;
    return reopenClosedRecordAtIndex(matchIdx);
}

int TabManager::reopenClosedTabAt(int closedIndex)
{
    if (closedIndex < 0 || closedIndex >= m_closedTabs.size())
        return -1;
    return reopenClosedRecordAtIndex(closedIndex);
}

int TabManager::reopenClosedRecordAtIndex(int closedIdx)
{
    if (closedIdx < 0 || closedIdx >= m_closedTabs.size())
        return -1;

    bool const fromStartPage = (m_activeTabId < 0
        && (m_startPageState == QLatin1String("resting") || m_startPageState == QLatin1String("draft")));

    ClosedTabRecord const rec = m_closedTabs.takeAt(closedIdx);
    ++m_closedTabsRevision;
    emit closedTabsChanged();

    QString targetWorkspace = workspaceById(rec.workspaceId) ? rec.workspaceId : m_currentWorkspaceId;
    if (targetWorkspace.isEmpty())
        targetWorkspace = QStringLiteral("default");

    QString targetGroup;
    if (!rec.groupId.isEmpty()) {
        if (auto const* grp = groupById(rec.groupId); grp && grp->workspaceId == targetWorkspace)
            targetGroup = rec.groupId;
    }

    CreateTabOptions opts;
    opts.url = rec.url;
    opts.activate = true;
    opts.insertIndex = (rec.index >= 0 && rec.index <= m_tabs.size()) ? rec.index : -1;
    opts.skipStartPage = true;
    opts.isPinned = rec.isPinned && !rec.isEssential;
    // The folder may have moved between Pinned and Today since the tab closed: the tab takes
    // the folder's kind, never its own stale flag (RAV-56 bug 9).
    if (!rec.isEssential && !targetGroup.isEmpty()) {
        if (auto const* grp = groupById(targetGroup))
            opts.isPinned = grp->isPinned;
    }
    opts.isEssential = rec.isEssential;
    opts.groupId = rec.isEssential ? QString() : targetGroup;
    opts.workspaceId = targetWorkspace;
    opts.titleOverride = rec.title;
    opts.faviconOverride = rec.faviconSource;
    int const reopenedId = createTabInternal(opts);
    if (reopenedId >= 0 && fromStartPage) {
        m_startPageState = QStringLiteral("handoff");
        m_startPageHandoffTimer.start();
        emit startPageStateChanged();
    }
    if (reopenedId < 0 || rec.stackId.isEmpty())
        return reopenedId;

    // Re-attach back into its original Essential or Pinned Stack when still alive
    // (or recreate the 2-tab stack with its surviving sibling if closing dissolved it, RAV-35).
    if (auto* existingStack = mutableStackById(rec.stackId)) {
        bool const compatible = (existingStack->isEssential == rec.isEssential)
            && (existingStack->isEssential || (existingStack->workspaceId == targetWorkspace && opts.isPinned))
            && existingStack->memberTabIds.size() < kMaxStackMembers;
        if (compatible) {
            if (rec.isEssential)
                removeEssentialSlotKey(essential_tab_slot_key(reopenedId));
            int const insertPos = (rec.stackMemberIndex >= 0 && rec.stackMemberIndex <= existingStack->memberTabIds.size())
                ? rec.stackMemberIndex
                : static_cast<int>(existingStack->memberTabIds.size());
            if (!existingStack->memberTabIds.contains(reopenedId))
                existingStack->memberTabIds.insert(insertPos, reopenedId);
            existingStack->mruTabId = reopenedId;
            if (int const newRow = findIndexById(reopenedId); newRow >= 0) {
                m_tabs[newRow].stackId = existingStack->id;
                if (!rec.isEssential) {
                    for (int siblingId : existingStack->memberTabIds) {
                        if (siblingId == reopenedId)
                            continue;
                        if (auto const* sib = tabById(siblingId)) {
                            m_tabs[newRow].groupId = sib->groupId;
                            break;
                        }
                    }
                }
                emitRowDataChanged(newRow, { StackIdRole, GroupIdRole });
            }
            emit structureChanged();
            scheduleSessionSave();
        }
    } else if (rec.stackSiblingTabId >= 0) {
        if (auto const* sib = tabById(rec.stackSiblingTabId);
            sib != nullptr
            && sib->isEssential == rec.isEssential
            && sib->isPinned == opts.isPinned
            && (rec.isEssential || sib->workspaceId == targetWorkspace)) {
            QString const recreatedId = stackTabs(rec.stackSiblingTabId, reopenedId);
            if (!recreatedId.isEmpty()) {
                if (auto* st = mutableStackById(recreatedId)) {
                    if (!rec.stackName.isEmpty())
                        st->name = rec.stackName;
                    if (rec.stackMemberIndex == 0 && st->memberTabIds.size() >= 2 && st->memberTabIds.last() == reopenedId) {
                        st->memberTabIds.removeAll(reopenedId);
                        st->memberTabIds.prepend(reopenedId);
                    }
                    st->mruTabId = reopenedId;
                }
                emit structureChanged();
                scheduleSessionSave();
            }
        }
    }
    return reopenedId;
}

QString TabManager::formatClosedRelativeTime(qint64 closedAtMs, qint64 nowMs)
{
    if (closedAtMs <= 0)
        return QStringLiteral("Just now");
    qint64 const now = (nowMs > 0) ? nowMs : QDateTime::currentMSecsSinceEpoch();
    qint64 const deltaSec = std::max<qint64>(0, (now - closedAtMs) / 1000LL);
    if (deltaSec < 60)
        return QStringLiteral("Just now");
    qint64 const mins = deltaSec / 60;
    if (mins < 60)
        return QStringLiteral("%1m ago").arg(mins);
    qint64 const hours = mins / 60;
    if (hours < 24)
        return QStringLiteral("%1h ago").arg(hours);
    qint64 const days = hours / 24;
    return QStringLiteral("%1d ago").arg(days);
}

QVariantList TabManager::closedTabsForWorkspace(QString const& workspaceId, int limit) const
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    if (isWorkspaceSandboxed(wsId))
        return {};
    int const maxRows = std::max(0, limit);
    if (maxRows == 0 || m_closedTabs.isEmpty())
        return {};
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVariantList out;
    out.reserve(std::min<int>(maxRows, static_cast<int>(m_closedTabs.size())));
    for (int i = static_cast<int>(m_closedTabs.size()) - 1; i >= 0 && out.size() < maxRows; --i) {
        ClosedTabRecord const& rec = m_closedTabs.at(i);
        if (rec.workspaceId != wsId && !(rec.isEssential || workspaceById(rec.workspaceId) == nullptr))
            continue;
        QVariantMap row;
        row.insert(QStringLiteral("index"), i);
        row.insert(QStringLiteral("url"), rec.url);
        QString const host = displayHostForUrl(rec.url);
        row.insert(QStringLiteral("host"), host);
        row.insert(QStringLiteral("title"), rec.title.isEmpty() ? (host.isEmpty() ? rec.url : host) : rec.title);
        row.insert(QStringLiteral("faviconSource"), rec.faviconSource);
        row.insert(QStringLiteral("closedAtMs"), rec.closedAtMs);
        row.insert(QStringLiteral("relativeTime"), formatClosedRelativeTime(rec.closedAtMs, nowMs));
        out.append(row);
    }
    return out;
}

void TabManager::clearClosedTabsForTesting()
{
    if (m_closedTabs.isEmpty())
        return;
    m_closedTabs.clear();
    ++m_closedTabsRevision;
    emit closedTabsChanged();
}

void TabManager::cycleNextTab()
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
    int const next = (idx < 0) ? 0 : (idx + 1) % static_cast<int>(cycleable.size());
    activateTab(cycleable.at(next));
}

void TabManager::cyclePreviousTab()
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
    int const prev = (idx <= 0) ? (n - 1) : (idx - 1);
    activateTab(cycleable.at(prev));
}

void TabManager::navigateActive(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return;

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
    if (!fallbackCandidate.isEmpty()
        && FallbackLauncher::instance()->tryAutoRedirect(fallbackCandidate, /*fromNewTab=*/false, m_activeTabId, /*activateNewTab=*/true)) {
        return;
    }
    if (m_activeTabId < 0) {
        commitDraft(trimmed);
        return;
    }
    if (auto const* active = tabById(m_activeTabId); active && active->isDraftTab)
        promoteDraftTab(m_activeTabId);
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
        view->loadUrl(resolvedUrl);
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
        if (!host.isEmpty())
            m_tabs[row].title = host;
        QList<int> changedRoles { UrlRole, InitialUrlRole, TitleRole };
        if (clearedFavicon)
            changedRoles.append(FaviconSourceRole);
        emitRowDataChanged(row, changedRoles);
        emit activeTabStateChanged();
        emit structureChanged();
    }
}

int TabManager::newTabInsertIndexForWorkspace(QString const& workspaceId) const
{
    auto const* cfg = effectiveConfig();
    if (cfg && cfg->newTabPosition() == QLatin1String("top")) {
        for (int i = 0; i < m_tabs.size(); ++i) {
            auto const& t = m_tabs.at(i);
            if (!t.isEssential && !t.isPinned && t.workspaceId == workspaceId)
                return i;
        }
        return static_cast<int>(m_tabs.size());
    }
    return -1;
}

void TabManager::removeUntouchedDraftTabs(int* adjustIndex)
{
    bool clearedActive = false;
    for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
        if (!m_tabs.at(i).isDraftTab)
            continue;
        int const tabId = m_tabs.at(i).id;
        QString const splitId = m_tabs.at(i).splitGroupId;
        if (!splitId.isEmpty())
            removeTabFromSplitInternal(tabId);
        int const row = findIndexById(tabId);
        if (row < 0)
            continue;
        if (adjustIndex && *adjustIndex > row)
            --(*adjustIndex);
        notifyBeforeTabWake(tabId);
        clearReaderModelSilent(m_tabs[row]);
        m_testNavGenOverrides.remove(tabId);
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();
        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        for (auto& ws : m_workspaces) {
            if (ws.lastActiveTabId == tabId)
                ws.lastActiveTabId = -1;
        }
        if (m_activeTabId == tabId) {
            m_activeTabId = -1;
            clearedActive = true;
        }
        emit countChanged();
        emit tabClosed(tabId);
    }
    if (clearedActive) {
        emit activeTabChanged();
        emit activeTabStateChanged();
    }
}

int TabManager::createDraftWebsiteTab(QString const& url)
{
    QString const normalized = RavelConfig::normalizeNewTabUrl(url);
    if (normalized.isEmpty())
        return -1;
    CreateTabOptions opts;
    opts.url = normalized;
    opts.activate = true;
    opts.insertIndex = newTabInsertIndexForWorkspace(m_currentWorkspaceId);
    opts.skipStartPage = true;
    opts.isDraftTab = true;
    opts.workspaceId = m_currentWorkspaceId;
    return createTabInternal(opts);
}

void TabManager::enterRestingStartPage(bool quiet)
{
    m_startPageHandoffTimer.stop();
    bool const changed = (m_startPageState != QLatin1String("resting"))
        || (m_draftReturnTabId != -1)
        || (m_quietResting != quiet);
    m_startPageState = QStringLiteral("resting");
    m_draftReturnTabId = -1;
    m_previousVisitedTabId = -1;
    m_quietResting = quiet;
    if (changed)
        emit startPageStateChanged();
}

void TabManager::beginDraft()
{
    if (m_startPageState == QLatin1String("draft")) {
        emit draftFocusRequested();
        return;
    }
    if (m_startPageState == QLatin1String("handoff"))
        finishStartPageHandoff();

    auto const* cfg = effectiveConfig();
    QString const mode = configured_new_tab_page(cfg);
    int returnId = -1;
    if (m_activeTabId >= 0) {
        if (auto const* active = tabById(m_activeTabId); active && !active->isDraftTab && isTabAwake(*active))
            returnId = active->id;
    }

    if (mode == QLatin1String("website")) {
        QString const websiteUrl = RavelConfig::normalizeNewTabUrl(configured_new_tab_url(cfg));
        if (!websiteUrl.isEmpty()) {
            m_draftReturnTabId = returnId;
            m_quietResting = false;
            if (createDraftWebsiteTab(websiteUrl) >= 0) {
                emit draftStarted();
                return;
            }
        }
    }

    m_startPageHandoffTimer.stop();
    m_draftReturnTabId = returnId;
    m_quietResting = false;
    deactivateActiveTabInternal();
    bool const changed = (m_startPageState != QLatin1String("draft"));
    m_startPageState = QStringLiteral("draft");
    if (changed)
        emit startPageStateChanged();
    emit structureChanged();
    emit draftStarted();
}

void TabManager::promoteRestingToDraft()
{
    if (m_startPageState != QLatin1String("resting"))
        return;
    m_startPageHandoffTimer.stop();
    m_draftReturnTabId = -1;
    m_quietResting = false;
    m_startPageState = QStringLiteral("draft");
    emit startPageStateChanged();
    emit structureChanged();
    emit draftStarted();
}

int TabManager::commitDraft(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return -1;

    if (isInternalUrl(trimmed)) {
        QString const prevState = m_startPageState;
        int const prevReturn = m_draftReturnTabId;
        navigateActive(trimmed);
        if (m_activeTabId >= 0) {
            m_startPageHandoffTimer.stop();
            m_draftReturnTabId = -1;
            m_quietResting = false;
            if (m_startPageState != QLatin1String("none")) {
                m_startPageState = QStringLiteral("none");
                emit startPageStateChanged();
            }
        } else if (prevState == QLatin1String("draft")) {
            m_draftReturnTabId = prevReturn;
            m_quietResting = false;
            if (m_startPageState != QLatin1String("draft")) {
                m_startPageState = QStringLiteral("draft");
                emit startPageStateChanged();
            }
        } else {
            enterRestingStartPage(/*quiet=*/false);
        }
        return m_activeTabId;
    }

    auto* cfg = effectiveConfig();
    QString const resolvedUrl = cfg
        ? cfg->resolveAddressInput(trimmed)
        : RavelConfig::instance()->resolveAddressInput(trimmed);
    if (resolvedUrl.isEmpty())
        return -1;

    QString const fallbackCandidate = FallbackLauncher::candidateHttpUrlFromInput(resolvedUrl);
    if (!fallbackCandidate.isEmpty()
        && FallbackLauncher::instance()->tryAutoRedirect(fallbackCandidate, /*fromNewTab=*/true, m_draftReturnTabId, /*activateNewTab=*/true)) {
        cancelDraft();
        return -1;
    }

    if (m_activeTabId >= 0) {
        if (auto const* active = tabById(m_activeTabId); active && active->isDraftTab) {
            promoteDraftTab(m_activeTabId);
            navigateActive(resolvedUrl);
            focusActiveWebView();
            return m_activeTabId;
        }
    }

    CreateTabOptions opts;
    opts.url = resolvedUrl;
    opts.activate = true;
    opts.insertIndex = newTabInsertIndexForWorkspace(m_currentWorkspaceId);
    opts.skipStartPage = true;
    opts.workspaceId = m_currentWorkspaceId;
    int const createdId = createTabInternal(opts);
    if (createdId >= 0) {
        m_startPageState = QStringLiteral("handoff");
        m_draftReturnTabId = -1;
        m_quietResting = false;
        m_startPageHandoffTimer.start();
        emit startPageStateChanged();
        focusActiveWebView();
    }
    return createdId;
}

void TabManager::finishStartPageHandoff()
{
    m_startPageHandoffTimer.stop();
    if (m_startPageState != QLatin1String("handoff"))
        return;
    m_startPageState = QStringLiteral("none");
    emit startPageStateChanged();
}

bool TabManager::cancelDraft()
{
    if (m_startPageState != QLatin1String("draft"))
        return false;

    int const returnId = m_draftReturnTabId;
    int const savedPrevVisited = m_previousVisitedTabId;
    removeUntouchedDraftTabs();

    auto canReturnToTab = [&](int tid) -> bool {
        if (tid < 0)
            return false;
        auto const* t = tabById(tid);
        if (!t || t->isDraftTab)
            return false;
        if (!t->isEssential && t->workspaceId != m_currentWorkspaceId)
            return false;
        if (t->isEssential && isWorkspaceSandboxed(m_currentWorkspaceId))
            return false;
        return isTabAwake(*t);
    };

    if (canReturnToTab(returnId)) {
        activateTab(returnId);
        m_previousVisitedTabId = (savedPrevVisited != returnId) ? savedPrevVisited : -1;
        focusActiveWebView();
    } else {
        deactivateActiveTabInternal();
        enterRestingStartPage(/*quiet=*/true);
        emit structureChanged();
    }
    emit draftCancelled();
    return true;
}

bool TabManager::promoteDraftTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs.at(row).isDraftTab)
        return false;
    m_tabs[row].isDraftTab = false;
    qint64 const stamp = nextActivationTimestamp();
    m_tabs[row].lastActivatedMs = stamp;
    m_tabs[row].userVisited = true;
    m_tabs[row].lastVisitedMs = stamp;
    if (!m_tabs.at(row).isEssential) {
        if (auto* ws = mutableWorkspaceById(m_tabs.at(row).workspaceId))
            ws->lastActiveTabId = tabId;
    }
    if (m_activeTabId == tabId)
        m_previousVisitedTabId = m_draftReturnTabId;
    if (m_activeTabId == tabId && m_startPageState == QLatin1String("draft")) {
        m_startPageState = QStringLiteral("none");
        m_draftReturnTabId = -1;
        m_quietResting = false;
        emit startPageStateChanged();
    }
    emitRowDataChanged(row, { IsDraftRole });
    emit activeTabStateChanged();
    emit structureChanged();
    scheduleSessionSave();
    return true;
}

bool TabManager::addStartPageShortcut(
    QString const& url,
    QString const& title,
    QString const& faviconSource,
    QString const& workspaceId)
{
    QString const normalized = normalize_start_page_shortcut_url(url);
    if (normalized.isEmpty())
        return false;
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    auto* ws = mutableWorkspaceById(wsId);
    if (!ws)
        return false;

    QString cleanTitle = title.trimmed();
    if (cleanTitle.isEmpty())
        cleanTitle = displayHostForUrl(normalized);
    if (cleanTitle.isEmpty())
        cleanTitle = normalized;

    for (auto& existing : ws->startPageShortcuts) {
        if (existing.url == normalized) {
            existing.title = cleanTitle;
            if (!faviconSource.trimmed().isEmpty())
                existing.faviconSource = faviconSource.trimmed();
            ++m_startPageShortcutsRevision;
            emit startPageShortcutsChanged();
            emit workspacesChanged();
            scheduleSessionSave();
            return true;
        }
    }
    if (ws->startPageShortcuts.size() >= kMaxStartPageShortcuts)
        return false;

    StartPageShortcut entry;
    entry.url = normalized;
    entry.title = cleanTitle;
    entry.faviconSource = faviconSource.trimmed();
    ws->startPageShortcuts.append(std::move(entry));
    ++m_startPageShortcutsRevision;
    emit startPageShortcutsChanged();
    emit workspacesChanged();
    scheduleSessionSave();
    return true;
}

bool TabManager::addTabToStartPage(int tabId)
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->isDraftTab || !tab->internalPage.isEmpty())
        return false;
    QString const targetWs = tab->isEssential ? m_currentWorkspaceId : tab->workspaceId;
    return addStartPageShortcut(tab->url, tab->title, tab->faviconSource, targetWs);
}

bool TabManager::removeStartPageShortcut(QString const& url, QString const& workspaceId)
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    auto* ws = mutableWorkspaceById(wsId);
    if (!ws)
        return false;
    QString const normalized = normalize_start_page_shortcut_url(url);
    QString const target = normalized.isEmpty() ? url.trimmed() : normalized;
    for (int i = 0; i < ws->startPageShortcuts.size(); ++i) {
        if (ws->startPageShortcuts.at(i).url == target || ws->startPageShortcuts.at(i).url == url.trimmed()) {
            ws->startPageShortcuts.remove(i);
            ++m_startPageShortcutsRevision;
            emit startPageShortcutsChanged();
            emit workspacesChanged();
            scheduleSessionSave();
            return true;
        }
    }
    return false;
}

bool TabManager::isUrlOnStartPage(QString const& url, QString const& workspaceId) const
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    auto const* ws = workspaceById(wsId);
    if (!ws)
        return false;
    QString const normalized = normalize_start_page_shortcut_url(url);
    QString const target = normalized.isEmpty() ? url.trimmed() : normalized;
    if (target.isEmpty())
        return false;
    for (auto const& s : ws->startPageShortcuts) {
        if (s.url == target)
            return true;
    }
    return false;
}

QVariantList TabManager::startPageShortcutsForWorkspace(QString const& workspaceId) const
{
    QString const wsId = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    auto const* ws = workspaceById(wsId);
    if (!ws)
        return {};
    QVariantList out;
    out.reserve(ws->startPageShortcuts.size());
    for (auto const& s : ws->startPageShortcuts) {
        QVariantMap item;
        item.insert(QStringLiteral("url"), s.url);
        QString const host = displayHostForUrl(s.url);
        item.insert(QStringLiteral("host"), host);
        item.insert(QStringLiteral("title"), s.title.isEmpty() ? host : s.title);
        item.insert(QStringLiteral("faviconSource"), s.faviconSource);
        out.append(item);
    }
    return out;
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

double TabManager::zoomInActive()
{
    if (auto* view = activeWebView())
        return view->zoomIn();
    return RavelWebViewItem::kDefaultZoomLevel;
}

double TabManager::zoomOutActive()
{
    if (auto* view = activeWebView())
        return view->zoomOut();
    return RavelWebViewItem::kDefaultZoomLevel;
}

double TabManager::resetZoomActive()
{
    if (auto* view = activeWebView())
        return view->resetZoom();
    return RavelWebViewItem::kDefaultZoomLevel;
}

double TabManager::setZoomActive(double zoom)
{
    if (auto* view = activeWebView())
        return view->setZoomLevel(zoom);
    return RavelWebViewItem::kDefaultZoomLevel;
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

void TabManager::setTabPinned(int tabId, bool pinned)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;

    if (m_tabs.at(row).isEssential) {
        // B6: unload before crossing Shared (Essential) -> Sandboxed Space jar.
        bool const crossedJar = (jarForTab(m_tabs.at(row)) != jarFor(m_currentWorkspaceId, false));
        if (crossedJar)
            unloadForSessionBoundary(tabId);
        int const r = findIndexById(tabId);
        if (r < 0)
            return;
        // Demote from Essential to Pinned or Today in current workspace.
        if (!m_tabs.at(r).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else
            removeEssentialSlotKey(essential_tab_slot_key(tabId));
        m_tabs[r].isEssential = false;
        m_tabs[r].workspaceId = m_currentWorkspaceId;
        m_tabs[r].isPinned = pinned;
        m_tabs[r].groupId.clear();
        emitRowDataChanged(r, { IsEssentialRole, IsPinnedRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole, GroupIdRole, StackIdRole });
        if (crossedJar)
            emit sessionBoundaryUnloaded(tabId, false);
        emit workspacesChanged();
        emit structureChanged();
        return;
    }

    if (!m_tabs.at(row).splitGroupId.isEmpty()) {
        setSplitGroupPinned(m_tabs.at(row).splitGroupId, pinned);
        return;
    }

    if (m_tabs[row].isPinned == pinned)
        return;

    // Unstack if unpinning a member of a Pinned stack (Today tabs never stack).
    if (!pinned && !m_tabs[row].stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);

    m_tabs[row].isPinned = pinned;

    QList<int> changedRoles { IsPinnedRole };
    if (!m_tabs[row].groupId.isEmpty()) {
        if (auto const* grp = groupById(m_tabs[row].groupId); grp && grp->isPinned != pinned) {
            m_tabs[row].groupId.clear();
            changedRoles.append(GroupIdRole);
        }
    }
    emitRowDataChanged(row, changedRoles);
    emit structureChanged();
}

void TabManager::setTabGroup(int tabId, QString const& groupId)
{
    int row = findIndexById(tabId);
    if (row < 0)
        return;

    TabGroupEntry const* grp = nullptr;
    if (!groupId.isEmpty()) {
        grp = groupById(groupId);
        if (!grp)
            return;
        // One-door rule (§2.4): refuse silent cross-Space moves for non-Essential tabs.
        if (!sameSpaceOrEssentialSource(m_tabs.at(row), grp->workspaceId))
            return;
    }

    bool crossedJar = false;
    if (m_tabs.at(row).isEssential && grp) {
        // Demoting the active Essential into a folder of a Space that isn't on screen (API,
        // automation) picks a new active tab on screen first (RAV-56 fuzz).
        if (tabId == m_activeTabId && grp->workspaceId != m_currentWorkspaceId) {
            QString const targetGroupId = grp->id;
            activateFallbackOnScreen({ tabId });
            grp = groupById(targetGroupId);
            row = findIndexById(tabId);
            if (!grp || row < 0)
                return;
        }
        crossedJar = (jarForTab(m_tabs.at(row)) != jarFor(grp->workspaceId, false));
        if (crossedJar)
            unloadForSessionBoundary(tabId);
        row = findIndexById(tabId);
        if (row < 0)
            return;
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else
            removeEssentialSlotKey(essential_tab_slot_key(tabId));
        m_tabs[row].isEssential = false;
    }

    if (!m_tabs.at(row).splitGroupId.isEmpty()) {
        setSplitGroupFolder(m_tabs.at(row).splitGroupId, groupId);
        return;
    }

    // Essentials never sit in a folder, so "no folder" leaves an Essential (and its stack and
    // Essential slot) exactly as it is (RAV-56 note 11).
    if (!grp && m_tabs.at(row).isEssential)
        return;

    bool nextPinned = m_tabs[row].isPinned;
    QString nextWorkspace = m_tabs[row].workspaceId;
    if (grp) {
        nextPinned = grp->isPinned;
        nextWorkspace = grp->workspaceId;
    }

    // A Pinned stack lives in one folder: re-foldering one member moves the whole stack
    // (RAV-56 note 11). Moving a member to a Today folder still takes it out of the stack.
    if (QString const stackId = m_tabs.at(row).stackId; nextPinned && !stackId.isEmpty()) {
        if (auto const* st = stackById(stackId); st && !st->isEssential) {
            bool changed = false;
            for (int memberId : st->memberTabIds) {
                int const memberRow = findIndexById(memberId);
                if (memberRow < 0 || m_tabs.at(memberRow).groupId == groupId)
                    continue;
                m_tabs[memberRow].groupId = groupId;
                emitRowDataChanged(memberRow, { GroupIdRole });
                changed = true;
            }
            if (changed) {
                emit workspacesChanged();
                emit structureChanged();
            }
            return;
        }
    }

    if (!nextPinned && !m_tabs[row].stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);

    if (m_tabs[row].groupId == groupId
        && m_tabs[row].isPinned == nextPinned
        && m_tabs[row].workspaceId == nextWorkspace) {
        return;
    }

    m_tabs[row].groupId = groupId;
    m_tabs[row].isPinned = nextPinned;
    m_tabs[row].workspaceId = nextWorkspace;
    emitRowDataChanged(row, { GroupIdRole, IsPinnedRole, IsEssentialRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(tabId, false);
    emit workspacesChanged();
    emit structureChanged();
}

void TabManager::setTabLoaded(int tabId, bool loaded)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isLoaded == loaded)
        return;
    if (!loaded && !m_tabs[row].internalPage.isEmpty())
        return;
    if (!loaded && m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("unloaded"));
    notifyBeforeTabWake(tabId);
    m_tabs[row].isLoaded = loaded;
    if (loaded)
        m_tabs[row].explicitlyUnloaded = false;
    LifecycleState const nextState = loaded
        ? (m_tabs[row].isActive ? LifecycleState::Active : LifecycleState::Awake)
        : LifecycleState::Discarded;
    m_tabs[row].lifecycleState = nextState;
    if (m_tabs[row].webView)
        m_tabs[row].webView->setDeferredLoad(!loaded);
    emitRowDataChanged(row, { IsLoadedRole, LifecycleStateRole });
    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(nextState));
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

bool TabManager::isTabUnloaded(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? !tab->isLoaded : false;
}

void TabManager::setTabAgentActive(int tabId, bool active)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (active) {
        if (m_tabs[row].agentTakenOver)
            return;
        notifyBeforeTabWake(tabId);
    }
    bool const prevActive = m_tabs[row].agentActive;
    bool const prevPaused = m_tabs[row].agentPaused;
    if (prevActive == active && (active || !prevPaused))
        return;
    m_tabs[row].agentActive = active;
    if (active && effectiveConfig() && effectiveConfig()->automationEnabled()
        && m_tabs[row].readerState != QStringLiteral("off")) {
        exitReaderMode(tabId, QStringLiteral("agent"));
    }
    QList<int> changedRoles { AgentActiveRole };
    if (!active && m_tabs[row].agentPaused) {
        m_tabs[row].agentPaused = false;
        changedRoles.append(AgentPausedRole);
    }
    emitRowDataChanged(row, changedRoles);
    if (prevActive != active)
        emit tabAgentActiveChanged(tabId, active);
    if (prevPaused && !m_tabs[row].agentPaused)
        emit tabAgentPausedChanged(tabId, false);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

bool TabManager::isTabAgentActive(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentActive : false;
}

bool TabManager::isTabAgentPaused(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentPaused : false;
}

bool TabManager::isTabAgentTakenOver(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentTakenOver : false;
}

void TabManager::setTabAgentOpened(int tabId, bool opened)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentOpened == opened)
        return;
    m_tabs[row].agentOpened = opened;
    emitRowDataChanged(row, { AgentOpenedRole });
    emit structureChanged();
}

bool TabManager::isTabAgentOpened(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentOpened : false;
}

void TabManager::setTabAgentLive(int tabId, bool live)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentLive == live)
        return;
    m_tabs[row].agentLive = live;
    emitRowDataChanged(row, { AgentLiveRole });
}

bool TabManager::isTabAgentLive(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentLive : false;
}

void TabManager::setTabAgentBusy(int tabId, bool busy)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentBusy == busy)
        return;
    if (busy)
        notifyBeforeTabWake(tabId);
    m_tabs[row].agentBusy = busy;
}

bool TabManager::isTabAgentBusy(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->agentBusy : false;
}

void TabManager::pauseAgentOnTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].agentPaused)
        return;
    m_tabs[row].agentPaused = true;
    emitRowDataChanged(row, { AgentPausedRole });
    emit tabAgentPausedChanged(tabId, true);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::resumeAgentOnTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].agentPaused)
        return;
    m_tabs[row].agentPaused = false;
    emitRowDataChanged(row, { AgentPausedRole });
    emit tabAgentPausedChanged(tabId, false);
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::takeOverAgentTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    bool const wasActive = m_tabs[row].agentActive;
    bool const wasPaused = m_tabs[row].agentPaused;
    bool const wasOpened = m_tabs[row].agentOpened;
    bool const wasLive = m_tabs[row].agentLive;
    m_tabs[row].agentActive = false;
    m_tabs[row].agentPaused = false;
    m_tabs[row].agentTakenOver = true;
    m_tabs[row].agentOpened = false;
    m_tabs[row].agentLive = false;
    m_tabs[row].agentBusy = false;
    QList<int> changedRoles;
    if (wasActive)
        changedRoles.append(AgentActiveRole);
    if (wasPaused)
        changedRoles.append(AgentPausedRole);
    if (wasOpened)
        changedRoles.append(AgentOpenedRole);
    if (wasLive)
        changedRoles.append(AgentLiveRole);
    if (!changedRoles.isEmpty())
        emitRowDataChanged(row, changedRoles);
    if (wasOpened)
        setTabMuted(tabId, false);
    if (wasActive)
        emit tabAgentActiveChanged(tabId, false);
    if (wasPaused)
        emit tabAgentPausedChanged(tabId, false);
    emit tabAgentTakenOver(tabId);
    activateTab(tabId);
    focusActiveWebView();
    emit structureChanged();
}

void TabManager::clearAgentTakeOver(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].agentTakenOver)
        return;
    m_tabs[row].agentTakenOver = false;
    emit structureChanged();
}

void TabManager::clearAllAgentStates()
{
    bool anyChanged = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        bool const wasActive = m_tabs[i].agentActive;
        bool const wasPaused = m_tabs[i].agentPaused;
        bool const wasOpened = m_tabs[i].agentOpened;
        bool const wasLive = m_tabs[i].agentLive;
        bool const wasBusy = m_tabs[i].agentBusy;
        if (!wasActive && !wasPaused && !m_tabs[i].agentTakenOver && !wasOpened && !wasLive && !wasBusy)
            continue;
        int const tid = m_tabs[i].id;
        m_tabs[i].agentActive = false;
        m_tabs[i].agentPaused = false;
        m_tabs[i].agentTakenOver = false;
        m_tabs[i].agentOpened = false;
        m_tabs[i].agentLive = false;
        m_tabs[i].agentBusy = false;
        QList<int> roles;
        if (wasActive)
            roles.append(AgentActiveRole);
        if (wasPaused)
            roles.append(AgentPausedRole);
        if (wasOpened) {
            roles.append(AgentOpenedRole);
            if (m_tabs[i].isMuted) {
                m_tabs[i].isMuted = false;
                if (m_tabs[i].webView)
                    m_tabs[i].webView->setMuted(false);
                roles.append(IsMutedRole);
            }
        }
        if (wasLive)
            roles.append(AgentLiveRole);
        if (!roles.isEmpty())
            emitRowDataChanged(i, roles);
        if (wasActive)
            emit tabAgentActiveChanged(tid, false);
        if (wasPaused)
            emit tabAgentPausedChanged(tid, false);
        anyChanged = true;
    }
    if (!m_spaceAttention.isEmpty()) {
        QStringList const attentionSpaces = m_spaceAttention.keys();
        m_spaceAttention.clear();
        for (QString const& wsId : attentionSpaces)
            emit spaceAttentionChanged(wsId);
        anyChanged = true;
    }
    if (anyChanged) {
        emit activeTabStateChanged();
        emit structureChanged();
    }
}

QString TabManager::tabLifecycleState(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? lifecycleStateToString(tab->lifecycleState) : QStringLiteral("awake");
}

void TabManager::setTabLifecycleState(int tabId, LifecycleState state)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].lifecycleState == state)
        return;
    m_tabs[row].lifecycleState = state;
    emitRowDataChanged(row, { LifecycleStateRole });
    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(state));
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

namespace {

// Validates a (level, unloadAfter) pair from QML or session.json. An empty level clears it.
bool normalizeSleepPair(QString const& levelIn, QString const& unloadIn, QString& levelOut, QString& unloadOut)
{
    QString const level = levelIn.trimmed().toLower();
    if (level.isEmpty()) {
        levelOut.clear();
        unloadOut.clear();
        return true;
    }
    auto const parsed = SleepPolicy::levelFromString(level);
    if (!parsed)
        return false;
    levelOut = SleepPolicy::levelToString(*parsed);
    unloadOut.clear();
    if (*parsed == SleepLevel::Unload && !unloadIn.trimmed().isEmpty()) {
        qint64 const ms = SleepPolicy::parseDuration(unloadIn.trimmed().toLower());
        if (ms <= 0)
            return false;
        unloadOut = SleepPolicy::formatDuration(ms);
    }
    return true;
}

}

bool TabManager::setTabSleepLevel(int tabId, QString const& level, QString const& unloadAfter)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    QString nextLevel;
    QString nextUnload;
    if (!normalizeSleepPair(level, unloadAfter, nextLevel, nextUnload))
        return false;
    TabEntry& tab = m_tabs[row];
    if (tab.sleepLevel == nextLevel && tab.sleepUnloadAfter == nextUnload)
        return true;
    tab.sleepLevel = nextLevel;
    tab.sleepUnloadAfter = nextUnload;
    emit sleepLevelsChanged();
    emit structureChanged();
    return true;
}

QString TabManager::tabSleepLevel(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->sleepLevel : QString();
}

QString TabManager::tabSleepUnloadAfter(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->sleepUnloadAfter : QString();
}

bool TabManager::setGroupSleepLevel(QString const& groupId, QString const& level, QString const& unloadAfter)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    QString nextLevel;
    QString nextUnload;
    if (!normalizeSleepPair(level, unloadAfter, nextLevel, nextUnload))
        return false;
    if (grp->sleepLevel == nextLevel && grp->sleepUnloadAfter == nextUnload)
        return true;
    grp->sleepLevel = nextLevel;
    grp->sleepUnloadAfter = nextUnload;
    emit sleepLevelsChanged();
    emit structureChanged();
    return true;
}

QString TabManager::groupSleepLevel(QString const& groupId) const
{
    auto const* grp = groupById(groupId);
    return grp ? grp->sleepLevel : QString();
}

QString TabManager::groupSleepUnloadAfter(QString const& groupId) const
{
    auto const* grp = groupById(groupId);
    return grp ? grp->sleepUnloadAfter : QString();
}

SleepFacts TabManager::sleepFactsForTab(int tabId) const
{
    SleepFacts facts;
    auto const* tab = tabById(tabId);
    if (!tab)
        return facts;
    if (tab->isEssential)
        facts.kind = TabKind::Essential;
    else if (tab->isPinned || !tab->groupId.isEmpty())
        facts.kind = TabKind::Pinned; // folder tabs count as pinned (design §4.3)
    else
        facts.kind = TabKind::Today;
    facts.tab = SleepPolicy::settingFromStrings(tab->sleepLevel, tab->sleepUnloadAfter);

    // Nearest folder first, then its parents (nested folders). Bounded against cycles.
    QString groupId = tab->groupId;
    QSet<QString> seen;
    while (!groupId.isEmpty() && !seen.contains(groupId) && seen.size() < 32) {
        seen.insert(groupId);
        auto const* grp = groupById(groupId);
        if (!grp)
            break;
        facts.folderChain.append(SleepPolicy::settingFromStrings(grp->sleepLevel, grp->sleepUnloadAfter));
        facts.folderNames.append(grp->name);
        groupId = grp->parentGroupId;
    }
    return facts;
}

void TabManager::setBeforeTabWakeCallback(std::function<void(int tabId)> callback)
{
    m_beforeTabWakeCallback = std::move(callback);
}

void TabManager::notifyBeforeTabWake(int tabId)
{
    if (m_beforeTabWakeCallback && tabId >= 0)
        m_beforeTabWakeCallback(tabId);
}

bool TabManager::isTabInActiveSplit(int tabId) const
{
    QString const activeSplit = activeSplitGroupId();
    if (activeSplit.isEmpty())
        return false;
    auto const* tab = tabById(tabId);
    return tab && tab->splitGroupId == activeSplit;
}

bool TabManager::isTabEssential(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && tab->isEssential;
}

bool TabManager::isTabStacked(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && !tab->stackId.isEmpty();
}

bool TabManager::discardTabWithSnapshot(int tabId, DiscardSnapshot snapshot)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].isLoaded || !m_tabs[row].internalPage.isEmpty())
        return false;
    if (m_activeTabId == tabId || isTabInActiveSplit(tabId))
        return false;

    if (m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("unloaded"));

    notifyBeforeTabWake(tabId);

    int const resolvedRow = findIndexById(tabId);
    if (resolvedRow < 0 || !m_tabs[resolvedRow].isLoaded)
        return false;

    TabEntry& target = m_tabs[resolvedRow];
    if (!target.url.isEmpty())
        target.initialUrl = target.url;
    target.isLoaded = false;
    target.explicitlyUnloaded = false;
    target.lifecycleState = LifecycleState::Discarded;
    if (snapshot.valid || snapshot.kept) {
        // Smart resume: with upstream's kept history the next page view restores it (its URL gets
        // the site's time parameter); without, the tab reloads its URL with that parameter.
        if (snapshot.url.isEmpty())
            snapshot.url = target.url;
        QString const resumeUrl = snapshot.resumeUrl();
        if (!keptStateHasHistory(snapshot.kept.get()) && !resumeUrl.isEmpty())
            target.initialUrl = resumeUrl;
        if (target.webView)
            target.webView->setPendingDiscardRestore(snapshot.kept, target.url, resumeUrl);
        target.discardSnapshot = std::move(snapshot);
    } else {
        target.discardSnapshot.reset();
        if (target.webView)
            target.webView->setPendingDiscardRestore(nullptr, {}, {});
    }
    target.isLoading = false;
    target.loadProgress = 0.0;
    target.isAudible = false;
    target.isInPip = false;
    target.hoveredUrl.clear();

    if (target.webView)
        target.webView->setDeferredLoad(true);

    emitRowDataChanged(resolvedRow, {
        IsLoadedRole,
        LifecycleStateRole,
        IsLoadingRole,
        LoadProgressRole,
        IsAudibleRole,
        IsInPipRole,
        HoveredUrlRole,
        InitialUrlRole,
    });

    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Discarded));
    emit tabUnloaded(tabId);
    emit structureChanged();
    return true;
}

bool TabManager::canUnloadTab(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && canUnloadEntry(*tab);
}

bool TabManager::unloadTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !canUnloadEntry(m_tabs[row]))
        return false;

    notifyBeforeTabWake(tabId);
    exitTabHtmlFullscreen(tabId);
    if (auto const* pre = tabById(tabId); pre && pre->readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("unloaded"));

    int const resolvedRow = findIndexById(tabId);
    if (resolvedRow < 0 || !m_tabs[resolvedRow].isLoaded)
        return false;

    TabEntry& target = m_tabs[resolvedRow];
    bool const wasActive = (m_activeTabId == tabId);
    QString const targetWorkspaceId = target.workspaceId;
    QString const targetSplitGroupId = target.splitGroupId;

    if (!target.url.isEmpty())
        target.initialUrl = target.url;
    target.isLoaded = false;
    target.explicitlyUnloaded = true;
    target.lifecycleState = LifecycleState::Discarded;
    target.discardSnapshot.reset();
    if (target.webView)
        target.webView->setPendingDiscardRestore(nullptr, {}, {});
    target.isLoading = false;
    target.loadProgress = 0.0;
    target.isAudible = false;
    target.isInPip = false;
    target.hoveredUrl.clear();

    if (target.webView)
        target.webView->setDeferredLoad(true);

    emitRowDataChanged(resolvedRow, {
        IsLoadedRole,
        LifecycleStateRole,
        IsLoadingRole,
        LoadProgressRole,
        IsAudibleRole,
        IsInPipRole,
        HoveredUrlRole,
        InitialUrlRole,
    });
    emit tabLifecycleStateChanged(tabId, lifecycleStateToString(LifecycleState::Discarded));

    if (wasActive) {
        int preferredSplitSib = -1;
        if (!targetSplitGroupId.isEmpty()) {
            if (auto const* sg = splitGroupById(targetSplitGroupId)) {
                for (int paneId : sg->paneTabIds) {
                    if (paneId != tabId) {
                        preferredSplitSib = paneId;
                        break;
                    }
                }
            }
        }
        int const literalPrev = (m_previousVisitedTabId != tabId && tabById(m_previousVisitedTabId) != nullptr)
            ? m_previousVisitedTabId
            : -1;
        int const nextAwakeTabId = pickNextTabId(
            targetWorkspaceId,
            { tabId },
            preferredSplitSib,
            QStringLiteral("main"),
            /*allowEssentials=*/true,
            literalPrev,
            tabId);
        if (nextAwakeTabId >= 0) {
            activateTab(nextAwakeTabId);
        } else {
            emit activeTabStateChanged();
            emit structureChanged();
        }
    } else {
        if (!targetSplitGroupId.isEmpty() && targetSplitGroupId == activeSplitGroupId())
            emit activeTabStateChanged();
        emit structureChanged();
    }

    emit tabUnloaded(tabId);
    return true;
}

bool TabManager::toggleTabMuted(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return false;
    return setTabMuted(tabId, !m_tabs[row].isMuted);
}

bool TabManager::setTabMuted(int tabId, bool muted)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return false;
    if (m_tabs[row].isMuted == muted) {
        if (m_tabs[row].webView)
            m_tabs[row].webView->setMuted(muted);
        return muted;
    }
    m_tabs[row].isMuted = muted;
    if (m_tabs[row].webView)
        m_tabs[row].webView->setMuted(muted);
    emitRowDataChanged(row, { IsMutedRole });
    emit structureChanged();
    return muted;
}

void TabManager::setTabInPip(int tabId, bool inPip)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isInPip == inPip)
        return;
    m_tabs[row].isInPip = inPip;
    if (inPip && m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("pip"));
    emitRowDataChanged(row, { IsInPipRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

RavelWebViewItem* TabManager::webViewForTab(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || !tab->internalPage.isEmpty())
        return nullptr;
    return tab->webView.data();
}

void TabManager::setTabAudibleForTesting(int tabId, bool audible)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isAudible == audible)
        return;
    m_tabs[row].isAudible = audible;
    emitRowDataChanged(row, { IsAudibleRole });
    emit structureChanged();
}

void TabManager::setTabHtmlFullscreenForTesting(int tabId, bool fullscreen)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (fullscreen && m_activeTabId != tabId)
        return;
    if (auto* view = m_tabs[row].webView.data()) {
        view->setHtmlFullscreenForTesting(fullscreen);
        return;
    }
    if (m_tabs[row].htmlFullscreen == fullscreen)
        return;
    m_tabs[row].htmlFullscreen = fullscreen;
    if (fullscreen && m_tabs[row].readerState != QStringLiteral("off"))
        exitReaderMode(tabId, QStringLiteral("fullscreen"));
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

void TabManager::setTabFaviconForTesting(int tabId, QString const& faviconSource, QColor const& themeColor)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    m_tabs[row].faviconSource = faviconSource;
    m_tabs[row].themeColor = themeColor;
    emitRowDataChanged(row, { FaviconSourceRole, ThemeColorRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit structureChanged();
}

void TabManager::setTabLastActiveMsForTesting(int tabId, qint64 lastActiveMs)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    m_tabs[row].lastActiveMs = lastActiveMs;
    emit structureChanged();
}

void TabManager::setDiscardBlockersHookForTesting(std::function<quint32(int tabId)> hook)
{
    m_discardBlockersHookForTesting = std::move(hook);
}

void TabManager::setTabLastActivatedMsForTesting(int tabId, qint64 lastActivatedMs)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    m_tabs[row].lastActivatedMs = lastActivatedMs;
    m_tabs[row].lastIdleSinceMs = lastActivatedMs;
}

void TabManager::restartTabIdleTimer(int tabId, qint64 nowMs)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isActive)
        return;
    m_tabs[row].lastIdleSinceMs = nowMs;
}

bool TabManager::wakeTabInBackground(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !m_tabs[row].internalPage.isEmpty())
        return false;
    if (m_tabs[row].isLoaded) {
        // Thaws a frozen (or dozing) tab at once (< 5 ms); nothing to do for an awake one.
        notifyBeforeTabWake(tabId);
    } else {
        // Loads it again in the background, in its own view. The view's session is its Space's
        // (WebCanvasFrame binds privateSession to the Space), so a Sandboxed tab never reloads
        // through a shared-session view. setTabLoaded thaws first and keeps the smart-resume
        // snapshot, which the next loadFinished applies.
        setTabLoaded(tabId, true);
    }
    restartTabIdleTimer(tabId, QDateTime::currentMSecsSinceEpoch());
    return true;
}

double TabManager::tabResumeMediaSeconds(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->isLoaded || !tab->discardSnapshot.has_value())
        return -1.0;
    return tab->discardSnapshot->primaryMediaSeconds();
}

bool TabManager::setResumePlaybackOnRestore(int tabId, bool play, quint64 seq)
{
    auto* tab = mutableTabById(tabId);
    if (!tab || !tab->discardSnapshot.has_value())
        return false;
    tab->discardSnapshot->resumePlayback = play;
    tab->discardSnapshot->resumePlaybackSeq = play ? seq : 0;
    return true;
}

// ============================================================================
// Essentials & Stacks (§2.5, §3.1–§3.6)
// ============================================================================

void TabManager::setTabEssential(int tabId, bool essential)
{
    int row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).isEssential == essential)
        return;

    // B6: Essentials always run in the Shared jar; unload before crossing Sandboxed <-> Essential.
    SessionJar const beforeJar = jarForTab(m_tabs.at(row));
    SessionJar const afterJar = essential ? SessionJar::Shared : jarFor(m_currentWorkspaceId, false);
    bool const crossedJar = (beforeJar != afterJar);
    if (crossedJar)
        unloadForSessionBoundary(tabId);

    row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).isEssential == essential)
        return;

    QString const activeSplitBefore = activeSplitGroupId();
    bool affectedActiveSplit = false;

    if (essential) {
        if (!m_tabs.at(row).splitGroupId.isEmpty()) {
            affectedActiveSplit = (!activeSplitBefore.isEmpty() && m_tabs.at(row).splitGroupId == activeSplitBefore);
            removeTabFromSplitInternal(tabId);
        }
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        m_tabs[row].isEssential = true;
        m_tabs[row].isPinned = false;
        m_tabs[row].groupId.clear();
        m_tabs[row].stackId.clear();
        m_tabs[row].splitGroupId.clear();
        QString const slotKey = essential_tab_slot_key(tabId);
        if (!m_essentialSlots.contains(slotKey))
            m_essentialSlots.append(slotKey);
    } else {
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else
            removeEssentialSlotKey(essential_tab_slot_key(tabId));
        m_tabs[row].isEssential = false;
        m_tabs[row].isPinned = false;
        m_tabs[row].groupId.clear();
        m_tabs[row].stackId.clear();
        m_tabs[row].workspaceId = m_currentWorkspaceId;
    }

    emitRowDataChanged(row, { IsEssentialRole, IsPinnedRole, GroupIdRole, StackIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(tabId, beforeJar == SessionJar::Sandbox);
    if (affectedActiveSplit || activeSplitGroupId() != activeSplitBefore)
        emit activeTabStateChanged();
    emit workspacesChanged();
    emit structureChanged();
}

bool TabManager::promoteTabToEssentialAt(int tabId, int targetSlotIndex)
{
    if (findIndexById(tabId) < 0)
        return false;

    setTabEssential(tabId, true);

    QString const slotKey = essential_tab_slot_key(tabId);
    int const curIdx = m_essentialSlots.indexOf(slotKey);
    if (curIdx < 0)
        return false;

    if (targetSlotIndex >= 0 && !m_essentialSlots.isEmpty()) {
        int const clamped = std::clamp(targetSlotIndex, 0, static_cast<int>(m_essentialSlots.size()) - 1);
        if (clamped != curIdx)
            reorderEssentialSlot(curIdx, clamped);
    }
    return true;
}

QString TabManager::stackTabs(int targetTabId, int draggedTabId)
{
    if (targetTabId == draggedTabId)
        return {};

    int const targetRow = findIndexById(targetTabId);
    int const draggedRow = findIndexById(draggedTabId);
    if (targetRow < 0 || draggedRow < 0)
        return {};

    TabEntry const& target = m_tabs.at(targetRow);
    TabEntry const& dragged = m_tabs.at(draggedRow);

    bool const bothEssential = target.isEssential && dragged.isEssential;
    bool const bothPinnedSameSpace = !target.isEssential && !dragged.isEssential
        && target.isPinned && dragged.isPinned
        && target.workspaceId == dragged.workspaceId;

    if (!bothEssential && !bothPinnedSameSpace)
        return {};

    // Cleanly unsplit either tab first so Stacks and Split Groups never conflict (RAV-29).
    QString const activeSplitBefore = activeSplitGroupId();
    bool affectedActiveSplit = false;
    if (!target.splitGroupId.isEmpty()) {
        if (!activeSplitBefore.isEmpty() && target.splitGroupId == activeSplitBefore)
            affectedActiveSplit = true;
        removeTabFromSplitInternal(targetTabId);
    }
    if (auto const* dTab = tabById(draggedTabId); dTab && !dTab->splitGroupId.isEmpty()) {
        if (!activeSplitBefore.isEmpty() && dTab->splitGroupId == activeSplitBefore)
            affectedActiveSplit = true;
        removeTabFromSplitInternal(draggedTabId);
    }

    int const refreshedTargetRow = findIndexById(targetTabId);
    int const refreshedDraggedRow = findIndexById(draggedTabId);
    if (refreshedTargetRow < 0 || refreshedDraggedRow < 0)
        return {};

    TabEntry const& targetRef = m_tabs.at(refreshedTargetRow);
    TabEntry const& draggedRef = m_tabs.at(refreshedDraggedRow);

    if (!targetRef.stackId.isEmpty() && targetRef.stackId == draggedRef.stackId)
        return targetRef.stackId;

    // Collect members being dragged (stacks never nest: merging stacks flattens into one).
    QVector<int> incomingIds;
    QString const oldDraggedStackId = draggedRef.stackId;
    if (!oldDraggedStackId.isEmpty()) {
        if (auto const* dragStack = stackById(oldDraggedStackId))
            incomingIds = dragStack->memberTabIds;
    }
    if (incomingIds.isEmpty())
        incomingIds.append(draggedTabId);

    QString const existingTargetStackId = targetRef.stackId;
    int existingCount = 1;
    if (!existingTargetStackId.isEmpty()) {
        if (auto const* targetStack = stackById(existingTargetStackId))
            existingCount = static_cast<int>(targetStack->memberTabIds.size());
    }

    if (existingCount + static_cast<int>(incomingIds.size()) > kMaxStackMembers)
        return {};

    // Detach dragged stack (if any) and clean its slot entry.
    if (!oldDraggedStackId.isEmpty()) {
        if (bothEssential)
            removeEssentialSlotKey(essential_stack_slot_key(oldDraggedStackId));
        int const oldIdx = findStackIndexById(oldDraggedStackId);
        if (oldIdx >= 0)
            m_stacks.remove(oldIdx);
    } else if (bothEssential) {
        removeEssentialSlotKey(essential_tab_slot_key(draggedTabId));
    }

    QString resultStackId;
    QString const targetGroupId = bothPinnedSameSpace ? target.groupId : QString();

    if (!existingTargetStackId.isEmpty()) {
        auto* targetStack = mutableStackById(existingTargetStackId);
        if (!targetStack)
            return {};
        resultStackId = targetStack->id;
        for (int memberId : incomingIds) {
            if (!targetStack->memberTabIds.contains(memberId))
                targetStack->memberTabIds.append(memberId);
            if (int const mRow = findIndexById(memberId); mRow >= 0) {
                m_tabs[mRow].stackId = resultStackId;
                if (bothPinnedSameSpace)
                    m_tabs[mRow].groupId = targetGroupId;
                emitRowDataChanged(mRow, { StackIdRole, GroupIdRole });
            }
            if (memberId == m_activeTabId)
                targetStack->mruTabId = m_activeTabId;
        }
    } else {
        TabStackEntry newStack;
        newStack.id = QStringLiteral("stack-%1").arg(m_nextStackId++);
        newStack.name = QStringLiteral("Stack");
        newStack.isEssential = bothEssential;
        newStack.workspaceId = bothEssential ? QString() : target.workspaceId;
        newStack.memberTabIds.append(targetTabId);
        for (int memberId : incomingIds) {
            if (!newStack.memberTabIds.contains(memberId))
                newStack.memberTabIds.append(memberId);
        }
        newStack.mruTabId = newStack.memberTabIds.contains(m_activeTabId) ? m_activeTabId : targetTabId;
        resultStackId = newStack.id;
        m_stacks.append(newStack);

        if (bothEssential) {
            QString const oldTargetSlot = essential_tab_slot_key(targetTabId);
            QString const newStackSlot = essential_stack_slot_key(resultStackId);
            int const slotIdx = m_essentialSlots.indexOf(oldTargetSlot);
            if (slotIdx >= 0)
                m_essentialSlots[slotIdx] = newStackSlot;
            else
                m_essentialSlots.append(newStackSlot);
        }

        for (int memberId : newStack.memberTabIds) {
            if (int const mRow = findIndexById(memberId); mRow >= 0) {
                m_tabs[mRow].stackId = resultStackId;
                if (bothPinnedSameSpace)
                    m_tabs[mRow].groupId = targetGroupId;
                emitRowDataChanged(mRow, { StackIdRole, GroupIdRole });
            }
        }
    }

    if (affectedActiveSplit || activeSplitGroupId() != activeSplitBefore)
        emit activeTabStateChanged();
    emit structureChanged();
    return resultStackId;
}

bool TabManager::unstackTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).stackId.isEmpty())
        return false;

    bool const isPinned = m_tabs.at(row).isPinned && !m_tabs.at(row).isEssential;
    QString const stackId = m_tabs.at(row).stackId;

    // For Pinned stacks, note the position after the last member so the unstacked tab sits beside the stack.
    int lastStackMemberRow = -1;
    if (isPinned) {
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (m_tabs.at(i).stackId == stackId && m_tabs.at(i).id != tabId)
                lastStackMemberRow = i;
        }
    }

    removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/true);

    if (isPinned && lastStackMemberRow >= 0) {
        int const curRow = findIndexById(tabId);
        int targetRow = lastStackMemberRow;
        if (curRow >= 0 && curRow > lastStackMemberRow)
            targetRow = lastStackMemberRow + 1;
        if (curRow >= 0 && curRow != targetRow && targetRow >= 0 && targetRow < m_tabs.size()) {
            int const destRow = (curRow < targetRow) ? (targetRow + 1) : targetRow;
            beginMoveRows(QModelIndex(), curRow, curRow, QModelIndex(), destRow);
            m_tabs.move(curRow, targetRow);
            endMoveRows();
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::unstackAll(QString const& stackId)
{
    int const stackIdx = findStackIndexById(stackId);
    if (stackIdx < 0)
        return false;

    TabStackEntry const stack = m_stacks.at(stackIdx);
    m_stacks.remove(stackIdx);

    if (stack.isEssential) {
        QString const stackSlotKey = essential_stack_slot_key(stackId);
        int const slotIdx = m_essentialSlots.indexOf(stackSlotKey);
        if (slotIdx >= 0) {
            m_essentialSlots.removeAt(slotIdx);
            int insertAt = slotIdx;
            for (int memberId : stack.memberTabIds) {
                QString const tabKey = essential_tab_slot_key(memberId);
                m_essentialSlots.removeAll(tabKey);
                m_essentialSlots.insert(insertAt++, tabKey);
            }
        } else {
            for (int memberId : stack.memberTabIds) {
                QString const tabKey = essential_tab_slot_key(memberId);
                if (!m_essentialSlots.contains(tabKey))
                    m_essentialSlots.append(tabKey);
            }
        }
    }

    for (int memberId : stack.memberTabIds) {
        if (int const mRow = findIndexById(memberId); mRow >= 0) {
            m_tabs[mRow].stackId.clear();
            emitRowDataChanged(mRow, { StackIdRole });
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::renameStack(QString const& stackId, QString const& newName)
{
    QString const trimmed = newName.trimmed();
    if (trimmed.isEmpty())
        return false;
    auto* st = mutableStackById(stackId);
    if (!st)
        return false;
    if (st->name == trimmed)
        return true;
    st->name = trimmed;
    emit structureChanged();
    return true;
}

bool TabManager::closeStack(QString const& stackId)
{
    int const stackIdx = findStackIndexById(stackId);
    if (stackIdx < 0)
        return false;

    TabStackEntry const stack = m_stacks.at(stackIdx);
    m_stacks.remove(stackIdx);
    if (stack.isEssential)
        removeEssentialSlotKey(essential_stack_slot_key(stackId));

    QSet<int> memberSet(stack.memberTabIds.begin(), stack.memberTabIds.end());
    QVector<int> memberRows;
    bool closedActive = false;
    int firstClosedRow = -1;

    for (int i = 0; i < m_tabs.size(); ++i) {
        if (memberSet.contains(m_tabs.at(i).id)) {
            if (firstClosedRow < 0)
                firstClosedRow = i;
            if (m_tabs.at(i).id == m_activeTabId)
                closedActive = true;
            memberRows.append(i);
        }
    }

    for (int idx = static_cast<int>(memberRows.size()) - 1; idx >= 0; --idx) {
        int const row = memberRows.at(idx);
        int const tabId = m_tabs.at(row).id;
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();

        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        emit tabClosed(tabId);
    }

    for (auto& ws : m_workspaces) {
        if (memberSet.contains(ws.lastActiveTabId))
            ws.lastActiveTabId = -1;
    }

    if (!memberRows.isEmpty())
        emit countChanged();
    emit workspacesChanged();

    if (m_tabs.isEmpty()) {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/false);
        return true;
    }

    if (closedActive) {
        showNextAfterLeaving();
    } else {
        emit structureChanged();
    }

    return true;
}

bool TabManager::requestCloseStack(QString const& stackId)
{
    auto const* stack = stackById(stackId);
    if (!stack)
        return false;
    QPointer<TabManager> safeThis(this);
    return requestBulkClose(stack->memberTabIds, [safeThis, stackId]() {
        if (safeThis)
            safeThis->closeStack(stackId);
    });
}

TabEntry const* TabManager::representativeTabForStack(TabStackEntry const& stack) const
{
    TabEntry const* firstTab = nullptr;
    TabEntry const* mruTab = nullptr;
    TabEntry const* activeTab = nullptr;
    TabEntry const* bestLoadedTab = nullptr;

    for (int memberId : stack.memberTabIds) {
        auto const* member = tabById(memberId);
        if (!member)
            continue;
        if (!firstTab)
            firstTab = member;
        if (member->id == stack.mruTabId)
            mruTab = member;
        if (member->isActive)
            activeTab = member;
        if (member->isLoaded && !member->explicitlyUnloaded) {
            if (!bestLoadedTab
                || member->lastActivatedMs > bestLoadedTab->lastActivatedMs
                || (member->lastActivatedMs == bestLoadedTab->lastActivatedMs
                    && member->lastActiveMs > bestLoadedTab->lastActiveMs)) {
                bestLoadedTab = member;
            }
        }
    }
    if (!firstTab)
        return nullptr;
    if (activeTab)
        return activeTab;
    if (mruTab && mruTab->isLoaded && !mruTab->explicitlyUnloaded)
        return mruTab;
    if (bestLoadedTab)
        return bestLoadedTab;
    if (mruTab)
        return mruTab;
    return firstTab;
}

bool TabManager::activateStack(QString const& stackId)
{
    auto const* st = stackById(stackId);
    if (!st || st->memberTabIds.isEmpty())
        return false;
    auto const* target = representativeTabForStack(*st);
    if (!target)
        return false;
    return activateTab(target->id);
}

QVariantList TabManager::stackMembers(QString const& stackId) const
{
    QVariantList out;
    auto const* st = stackById(stackId);
    if (!st)
        return out;
    for (int memberId : st->memberTabIds) {
        auto const* tab = tabById(memberId);
        if (!tab)
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("tabId"), tab->id);
        m.insert(QStringLiteral("title"), tab->title);
        m.insert(QStringLiteral("url"), tab->url);
        m.insert(QStringLiteral("faviconSource"), tab->faviconSource);
        m.insert(QStringLiteral("isActive"), tab->isActive);
        m.insert(QStringLiteral("isLoaded"), tab->isLoaded);
        out.append(m);
    }
    return out;
}

bool TabManager::reorderEssentialSlot(int fromSlotIndex, int toSlotIndex)
{
    if (fromSlotIndex < 0 || fromSlotIndex >= m_essentialSlots.size()
        || toSlotIndex < 0 || toSlotIndex >= m_essentialSlots.size()) {
        return false;
    }
    if (fromSlotIndex == toSlotIndex)
        return true;
    m_essentialSlots.move(fromSlotIndex, toSlotIndex);
    emit structureChanged();
    return true;
}

// ============================================================================
// Drag-and-Drop Moves & Reordering (§3.6)
// ============================================================================

bool TabManager::moveTabToPinned(int tabId, int targetIndex, QString const& workspaceId)
{
    int row = findIndexById(tabId);
    if (row < 0)
        return false;

    bool const wasEssential = m_tabs.at(row).isEssential;
    QString const targetWs = workspaceId.isEmpty()
        ? (wasEssential ? m_currentWorkspaceId : m_tabs.at(row).workspaceId)
        : workspaceId;

    if (!workspaceById(targetWs))
        return false;
    if (!wasEssential && targetWs != m_tabs.at(row).workspaceId)
        return false;

    if (!m_tabs.at(row).splitGroupId.isEmpty())
        return setSplitGroupPinned(m_tabs.at(row).splitGroupId, true);

    bool crossedJar = false;
    if (wasEssential) {
        crossedJar = (jarForTab(m_tabs.at(row)) != jarFor(targetWs, false));
        if (crossedJar)
            unloadForSessionBoundary(tabId);
        row = findIndexById(tabId);
        if (row < 0)
            return false;
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        else
            removeEssentialSlotKey(essential_tab_slot_key(tabId));
        m_tabs[row].isEssential = false;
        m_tabs[row].workspaceId = targetWs;
    }

    m_tabs[row].isPinned = true;
    if (!m_tabs[row].groupId.isEmpty()) {
        if (auto const* grp = groupById(m_tabs[row].groupId); grp && !grp->isPinned)
            m_tabs[row].groupId.clear();
    }
    emitRowDataChanged(row, { IsEssentialRole, IsPinnedRole, GroupIdRole, StackIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(tabId, false);

    if (targetIndex >= 0 && targetIndex < m_tabs.size()) {
        row = findIndexById(tabId);
        if (row >= 0 && row != targetIndex) {
            int const destRow = (row < targetIndex) ? (targetIndex + 1) : targetIndex;
            beginMoveRows(QModelIndex(), row, row, QModelIndex(), destRow);
            m_tabs.move(row, targetIndex);
            endMoveRows();
        }
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

bool TabManager::moveTabToToday(int tabId, int targetIndex, QString const& workspaceId)
{
    int row = findIndexById(tabId);
    if (row < 0)
        return false;

    bool const wasEssential = m_tabs.at(row).isEssential;
    QString const targetWs = workspaceId.isEmpty()
        ? (wasEssential ? m_currentWorkspaceId : m_tabs.at(row).workspaceId)
        : workspaceId;

    if (!workspaceById(targetWs))
        return false;
    if (!wasEssential && targetWs != m_tabs.at(row).workspaceId)
        return false;

    if (!m_tabs.at(row).splitGroupId.isEmpty())
        return setSplitGroupPinned(m_tabs.at(row).splitGroupId, false);

    bool crossedJar = false;
    if (wasEssential) {
        crossedJar = (jarForTab(m_tabs.at(row)) != jarFor(targetWs, false));
        if (crossedJar)
            unloadForSessionBoundary(tabId);
        row = findIndexById(tabId);
        if (row < 0)
            return false;
    }

    if (!m_tabs.at(row).stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
    else if (m_tabs.at(row).isEssential)
        removeEssentialSlotKey(essential_tab_slot_key(tabId));

    row = findIndexById(tabId);
    if (row < 0)
        return false;

    m_tabs[row].isEssential = false;
    m_tabs[row].isPinned = false;
    m_tabs[row].workspaceId = targetWs;
    if (!m_tabs[row].groupId.isEmpty()) {
        if (auto const* grp = groupById(m_tabs[row].groupId); grp && grp->isPinned)
            m_tabs[row].groupId.clear();
    }
    emitRowDataChanged(row, { IsEssentialRole, IsPinnedRole, GroupIdRole, StackIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(tabId, false);

    if (targetIndex >= 0 && targetIndex < m_tabs.size()) {
        if (row != targetIndex) {
            int const destRow = (row < targetIndex) ? (targetIndex + 1) : targetIndex;
            beginMoveRows(QModelIndex(), row, row, QModelIndex(), destRow);
            m_tabs.move(row, targetIndex);
            endMoveRows();
        }
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

bool TabManager::moveTabIntoGroup(int tabId, QString const& groupId)
{
    auto const* grp = groupById(groupId);
    if (!grp)
        return false;
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    if (!sameSpaceOrEssentialSource(m_tabs.at(row), grp->workspaceId))
        return false;
    setTabGroup(tabId, groupId);
    return true;
}

bool TabManager::moveStackIntoGroup(QString const& stackId, QString const& groupId)
{
    auto const* st = stackById(stackId);
    auto const* grp = groupById(groupId);
    // Only Pinned stacks can move into a Pinned group in the same workspace (Today tabs never stack, M3).
    if (!st || st->isEssential || !grp || !grp->isPinned || st->workspaceId != grp->workspaceId)
        return false;

    for (int memberId : st->memberTabIds) {
        int const row = findIndexById(memberId);
        if (row < 0)
            continue;
        if (m_tabs[row].groupId != groupId) {
            m_tabs[row].groupId = groupId;
            emitRowDataChanged(row, { GroupIdRole });
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::reorderStackRelative(QString const& draggedStackId, int targetTabId, bool insertAfter)
{
    auto const* st = stackById(draggedStackId);
    if (!st || st->isEssential || st->memberTabIds.isEmpty())
        return false;

    int const targetRowInit = findIndexById(targetTabId);
    if (targetRowInit < 0)
        return false;

    TabEntry const targetCopy = m_tabs.at(targetRowInit);
    if (targetCopy.isEssential || !targetCopy.isPinned || targetCopy.workspaceId != st->workspaceId)
        return false;
    if (targetCopy.stackId == draggedStackId)
        return false;

    QVector<int> const memberIds = st->memberTabIds;
    QString const targetGroupId = targetCopy.groupId;

    // Align groupId across all stack members so the whole stack moves cleanly as one unit.
    for (int memberId : memberIds) {
        int const row = findIndexById(memberId);
        if (row >= 0 && m_tabs[row].groupId != targetGroupId) {
            m_tabs[row].groupId = targetGroupId;
            emitRowDataChanged(row, { GroupIdRole });
        }
    }

    // Anchor on the first (for before) or last (for after) member of targetTab's stack if target is stacked.
    int anchorTabId = targetTabId;
    if (!targetCopy.stackId.isEmpty()) {
        if (auto const* targetStack = stackById(targetCopy.stackId); targetStack && !targetStack->memberTabIds.isEmpty()) {
            anchorTabId = insertAfter ? targetStack->memberTabIds.last() : targetStack->memberTabIds.first();
        }
    }

    // Move each stack member in order via beginMoveRows/endMoveRows so WebViews stay alive and stack stays intact.
    for (int i = 0; i < memberIds.size(); ++i) {
        int const memberId = memberIds.at(i);
        int const fromRow = findIndexById(memberId);
        int const refRow = findIndexById(i == 0 ? anchorTabId : memberIds.at(i - 1));
        if (fromRow < 0 || refRow < 0)
            continue;

        bool const placeAfterRef = (i == 0) ? insertAfter : true;
        int desiredRow = placeAfterRef ? (refRow + 1) : refRow;
        if (fromRow < desiredRow)
            --desiredRow;
        desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);

        if (fromRow != desiredRow) {
            int const destRow = (fromRow < desiredRow) ? (desiredRow + 1) : desiredRow;
            beginMoveRows(QModelIndex(), fromRow, fromRow, QModelIndex(), destRow);
            m_tabs.move(fromRow, desiredRow);
            endMoveRows();
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::reorderTabRelative(int draggedTabId, int targetTabId, bool insertAfter)
{
    if (draggedTabId == targetTabId)
        return false;
    int fromRow = findIndexById(draggedTabId);
    int targetRow = findIndexById(targetTabId);
    if (fromRow < 0 || targetRow < 0)
        return false;

    TabEntry const targetCopy = m_tabs.at(targetRow);
    if (targetCopy.isEssential)
        return false;

    // One-door rule (§2.4): refuse silent cross-Space moves for non-Essential tabs.
    if (!sameSpaceOrEssentialSource(m_tabs.at(fromRow), targetCopy.workspaceId))
        return false;
    // Demoting the active Essential into a Space that isn't on screen (API, automation) must not
    // leave an off-screen active tab: pick a new one on screen first, as moveTabToWorkspace does
    // (RAV-56 fuzz).
    if (m_tabs.at(fromRow).isEssential && draggedTabId == m_activeTabId && targetCopy.workspaceId != m_currentWorkspaceId) {
        activateFallbackOnScreen({ draggedTabId });
        fromRow = findIndexById(draggedTabId);
        targetRow = findIndexById(targetTabId);
        if (fromRow < 0 || targetRow < 0)
            return false;
    }

    if (!m_tabs.at(fromRow).splitGroupId.isEmpty())
        return reorderSplitGroupRelative(m_tabs.at(fromRow).splitGroupId, targetTabId, insertAfter);

    bool crossedJar = false;
    if (m_tabs.at(fromRow).isEssential) {
        crossedJar = (jarForTab(m_tabs.at(fromRow)) != jarFor(targetCopy.workspaceId, false));
        if (crossedJar)
            unloadForSessionBoundary(draggedTabId);
        fromRow = findIndexById(draggedTabId);
        if (fromRow < 0)
            return false;
        if (!m_tabs.at(fromRow).stackId.isEmpty())
            removeTabFromStackInternal(draggedTabId, /*insertBesideInEssentials=*/false);
        else
            removeEssentialSlotKey(essential_tab_slot_key(draggedTabId));
        m_tabs[fromRow].isEssential = false;
    } else if (!m_tabs.at(fromRow).stackId.isEmpty() && m_tabs.at(fromRow).stackId != targetCopy.stackId) {
        removeTabFromStackInternal(draggedTabId, /*insertBesideInEssentials=*/false);
    }

    fromRow = findIndexById(draggedTabId);
    targetRow = findIndexById(targetTabId);
    if (fromRow < 0 || targetRow < 0)
        return false;

    m_tabs[fromRow].isPinned = targetCopy.isPinned;
    m_tabs[fromRow].groupId = targetCopy.groupId;
    m_tabs[fromRow].workspaceId = targetCopy.workspaceId;
    emitRowDataChanged(fromRow, { IsEssentialRole, IsPinnedRole, GroupIdRole, StackIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    if (crossedJar)
        emit sessionBoundaryUnloaded(draggedTabId, false);

    // If target belongs to a split group, anchor before its first pane or after its last pane.
    if (!targetCopy.splitGroupId.isEmpty()) {
        if (auto const* targetSg = splitGroupById(targetCopy.splitGroupId); targetSg && !targetSg->paneTabIds.isEmpty()) {
            int anchorRow = targetRow;
            for (int i = 0; i < m_tabs.size(); ++i) {
                if (m_tabs.at(i).splitGroupId == targetCopy.splitGroupId) {
                    anchorRow = insertAfter ? std::max(anchorRow, i) : std::min(anchorRow, i);
                }
            }
            targetRow = anchorRow;
        }
    }

    int desiredRow = insertAfter ? (targetRow + 1) : targetRow;
    if (fromRow < desiredRow)
        --desiredRow;
    desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);

    if (fromRow != desiredRow) {
        int const destRow = (fromRow < desiredRow) ? (desiredRow + 1) : desiredRow;
        beginMoveRows(QModelIndex(), fromRow, fromRow, QModelIndex(), destRow);
        m_tabs.move(fromRow, desiredRow);
        endMoveRows();
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

// ============================================================================
// Spaces: Moving Tabs & Folders (RAV-47)
// ============================================================================

TabManager::MoveUnit TabManager::collectMoveUnit(QString const& kind, QString const& id) const
{
    MoveUnit unit;
    QString const normalizedKind = kind.trimmed().toLower();

    if (normalizedKind == QLatin1String("tab")) {
        bool ok = false;
        int const tabId = id.toInt(&ok);
        if (!ok)
            return unit;
        auto const* tab = tabById(tabId);
        if (!tab)
            return unit;
        // I1: a tab in a split carries the whole split; a non-Essential stacked tab carries the whole stack.
        if (!tab->splitGroupId.isEmpty())
            return collectMoveUnit(QStringLiteral("split"), tab->splitGroupId);
        if (!tab->isEssential && !tab->stackId.isEmpty())
            return collectMoveUnit(QStringLiteral("stack"), tab->stackId);

        unit.kind = QStringLiteral("tab");
        unit.tabIds.append(tabId);
        unit.sourceEssential = tab->isEssential;
        unit.sourceWorkspaceId = tab->isEssential ? QString() : tab->workspaceId;
        unit.isPinned = tab->isEssential ? false : tab->isPinned;
        return unit;
    }

    if (normalizedKind == QLatin1String("stack")) {
        auto const* st = stackById(id);
        // I2: Essential stacks cannot be moved.
        if (!st || st->isEssential || st->memberTabIds.isEmpty())
            return unit;
        QSet<int> memberSet(st->memberTabIds.begin(), st->memberTabIds.end());
        for (auto const& tab : m_tabs) {
            if (memberSet.contains(tab.id))
                unit.tabIds.append(tab.id);
        }
        if (unit.tabIds.isEmpty())
            return unit;
        unit.kind = QStringLiteral("stack");
        unit.stackIds.append(st->id);
        unit.sourceWorkspaceId = st->workspaceId;
        unit.isPinned = true;
        return unit;
    }

    if (normalizedKind == QLatin1String("split")) {
        auto const* sg = splitGroupById(id);
        if (!sg || sg->paneTabIds.isEmpty())
            return unit;
        QSet<int> paneSet(sg->paneTabIds.begin(), sg->paneTabIds.end());
        for (auto const& tab : m_tabs) {
            if (paneSet.contains(tab.id))
                unit.tabIds.append(tab.id);
        }
        if (unit.tabIds.isEmpty())
            return unit;
        unit.kind = QStringLiteral("split");
        unit.splitGroupIds.append(sg->id);
        unit.sourceWorkspaceId = sg->workspaceId;
        unit.isPinned = sg->isPinned;
        return unit;
    }

    if (normalizedKind == QLatin1String("group")) {
        auto const* grp = groupById(id);
        if (!grp)
            return unit;
        unit.kind = QStringLiteral("group");
        unit.isGroupMove = true;
        unit.leadGroupId = grp->id;
        unit.sourceWorkspaceId = grp->workspaceId;
        unit.isPinned = grp->isPinned;
        unit.groupIds.append(grp->id);
        for (auto const& g : m_groups) {
            if (g.parentGroupId == grp->id)
                unit.groupIds.append(g.id);
        }
        QSet<QString> const groupSet(unit.groupIds.begin(), unit.groupIds.end());
        QSet<int> tabSet;
        for (auto const& tab : m_tabs) {
            if (!tab.isEssential && groupSet.contains(tab.groupId))
                tabSet.insert(tab.id);
        }
        // I4: Expand to whole stacks and splits until fixed point.
        QSet<QString> stackSet;
        QSet<QString> splitSet;
        bool changed = true;
        while (changed) {
            changed = false;
            QVector<int> const currentIds(tabSet.begin(), tabSet.end());
            for (int tid : currentIds) {
                auto const* tab = tabById(tid);
                if (!tab)
                    continue;
                if (!tab->stackId.isEmpty() && !stackSet.contains(tab->stackId)) {
                    if (auto const* st = stackById(tab->stackId); st && !st->isEssential) {
                        stackSet.insert(st->id);
                        unit.stackIds.append(st->id);
                        for (int mid : st->memberTabIds) {
                            if (!tabSet.contains(mid) && tabById(mid)) {
                                tabSet.insert(mid);
                                changed = true;
                            }
                        }
                    }
                }
                if (!tab->splitGroupId.isEmpty() && !splitSet.contains(tab->splitGroupId)) {
                    if (auto const* sg = splitGroupById(tab->splitGroupId)) {
                        splitSet.insert(sg->id);
                        unit.splitGroupIds.append(sg->id);
                        for (int pid : sg->paneTabIds) {
                            if (!tabSet.contains(pid) && tabById(pid)) {
                                tabSet.insert(pid);
                                changed = true;
                            }
                        }
                    }
                }
            }
        }
        for (auto const& tab : m_tabs) {
            if (tabSet.contains(tab.id))
                unit.tabIds.append(tab.id);
        }
        return unit;
    }

    return unit;
}

QVariantMap TabManager::validateMoveToWorkspace(
    MoveUnit const& unit,
    QString const& dest,
    QVariantMap const& options,
    bool preflightOnly) const
{
    auto makeResult = [&](bool ok,
                          QString const& code,
                          bool crossing,
                          QString const& fromJar,
                          QString const& toJar,
                          bool needsConfirm = false) -> QVariantMap {
        QVariantMap res;
        res.insert(QStringLiteral("ok"), ok);
        res.insert(QStringLiteral("code"), code);
        res.insert(QStringLiteral("movedTabIds"), QVariantList {});
        res.insert(QStringLiteral("workspaceId"), dest);
        res.insert(QStringLiteral("crossedBoundary"), crossing);
        res.insert(QStringLiteral("fromJar"), fromJar);
        res.insert(QStringLiteral("toJar"), toJar);
        res.insert(QStringLiteral("needsConfirm"), needsConfirm);
        res.insert(QStringLiteral("tabCount"), static_cast<int>(unit.tabIds.size()));
        res.insert(QStringLiteral("isGroup"), unit.isGroupMove);
        if (auto const* ws = workspaceById(dest)) {
            res.insert(QStringLiteral("destName"), ws->name);
            res.insert(QStringLiteral("destSandboxed"), isWorkspaceSandboxed(ws->id));
        } else {
            res.insert(QStringLiteral("destName"), QString());
            res.insert(QStringLiteral("destSandboxed"), false);
        }
        return res;
    };

    auto jarToString = [](SessionJar jar) -> QString {
        return jar == SessionJar::Sandbox ? QStringLiteral("sandbox") : QStringLiteral("shared");
    };

    if (unit.tabIds.isEmpty() && unit.groupIds.isEmpty())
        return makeResult(false, QStringLiteral("not-found"), false, QString(), QString());

    SessionJar fromJar = unit.sourceEssential
        ? SessionJar::Shared
        : jarFor(unit.sourceWorkspaceId, false);
    SessionJar const destJar = jarFor(dest, false);
    QString fromJarStr = jarToString(fromJar);
    QString const toJarStr = jarToString(destJar);

    auto const* destWs = workspaceById(dest);
    if (!destWs)
        return makeResult(false, QStringLiteral("invalid-destination"), false, fromJarStr, toJarStr);

    if (isAutomationWorkspace(dest))
        return makeResult(false, QStringLiteral("automation-destination"), false, fromJarStr, toJarStr);

    for (int tid : unit.tabIds) {
        auto const* tab = tabById(tid);
        if (tab && tab->agentActive && !tab->agentTakenOver)
            return makeResult(false, QStringLiteral("assistant-active"), false, fromJarStr, toJarStr);
    }

    bool const hasAnchor = options.contains(QStringLiteral("anchorTabId"))
        && options.value(QStringLiteral("anchorTabId")).toInt() > 0;
    QString const targetGroupId = options.value(QStringLiteral("targetGroupId")).toString();
    bool const hasTargetGroup = !targetGroupId.isEmpty();
    QString const section = options.value(QStringLiteral("section")).toString().trimmed().toLower();
    bool const hasSection = (section == QLatin1String("pinned") || section == QLatin1String("today"));
    bool const hasPlacement = hasAnchor || hasTargetGroup || hasSection;

    if (!unit.sourceEssential && dest == unit.sourceWorkspaceId && !hasPlacement)
        return makeResult(false, QStringLiteral("same-space"), false, fromJarStr, toJarStr);

    QSet<int> const unitTabSet(unit.tabIds.begin(), unit.tabIds.end());
    if (hasAnchor) {
        int const anchorId = options.value(QStringLiteral("anchorTabId")).toInt();
        auto const* anchorTab = tabById(anchorId);
        if (!anchorTab || anchorTab->isEssential || anchorTab->workspaceId != dest || unitTabSet.contains(anchorId))
            return makeResult(false, QStringLiteral("invalid-anchor"), false, fromJarStr, toJarStr);
    }

    if (hasTargetGroup) {
        if (unit.isGroupMove)
            return makeResult(false, QStringLiteral("invalid-anchor"), false, fromJarStr, toJarStr);
        auto const* targetGrp = groupById(targetGroupId);
        if (!targetGrp || targetGrp->workspaceId != dest)
            return makeResult(false, QStringLiteral("invalid-anchor"), false, fromJarStr, toJarStr);
    }

    bool crossing = false;
    for (int tid : unit.tabIds) {
        if (auto const* tab = tabById(tid)) {
            SessionJar const tabJar = jarForTab(*tab);
            if (tabJar != destJar) {
                crossing = true;
                fromJar = tabJar;
                fromJarStr = jarToString(fromJar);
                break;
            }
        }
    }

    bool const confirmBoundary = options.value(QStringLiteral("confirmBoundary")).toBool();
    if (crossing && !confirmBoundary) {
        if (preflightOnly)
            return makeResult(true, QStringLiteral("needs-confirm"), true, fromJarStr, toJarStr, true);
        return makeResult(false, QStringLiteral("needs-confirm"), true, fromJarStr, toJarStr, true);
    }

    return makeResult(true, QStringLiteral("ok"), crossing, fromJarStr, toJarStr, false);
}

QVariantMap TabManager::checkMoveToWorkspace(
    QString const& kind,
    QString const& id,
    QString const& workspaceId) const
{
    MoveUnit const unit = collectMoveUnit(kind, id);
    return validateMoveToWorkspace(unit, workspaceId, {}, /*preflightOnly=*/true);
}

QVariantMap TabManager::moveTabToWorkspace(
    int tabId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("tab"), QString::number(tabId));
    return applyWorkspaceMove(unit, workspaceId, options);
}

QVariantMap TabManager::moveStackToWorkspace(
    QString const& stackId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("stack"), stackId);
    return applyWorkspaceMove(unit, workspaceId, options);
}

QVariantMap TabManager::moveSplitGroupToWorkspace(
    QString const& splitGroupId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("split"), splitGroupId);
    return applyWorkspaceMove(unit, workspaceId, options);
}

QVariantMap TabManager::moveGroupToWorkspace(
    QString const& groupId,
    QString const& workspaceId,
    QVariantMap const& options)
{
    MoveUnit const unit = collectMoveUnit(QStringLiteral("group"), groupId);
    return applyWorkspaceMove(unit, workspaceId, options);
}

QVariantMap TabManager::applyWorkspaceMove(
    MoveUnit const& unit,
    QString const& dest,
    QVariantMap const& options)
{
    // Step 1: Validate with zero mutation prior to this point.
    QVariantMap validation = validateMoveToWorkspace(unit, dest, options, /*preflightOnly=*/false);
    if (!validation.value(QStringLiteral("ok")).toBool())
        return validation;

    bool const crossing = validation.value(QStringLiteral("crossedBoundary")).toBool();
    bool const activateOption = options.value(QStringLiteral("activate")).toBool();
    int const previouslyActiveTabId = m_activeTabId;

    bool const hasAnchor = options.contains(QStringLiteral("anchorTabId"))
        && options.value(QStringLiteral("anchorTabId")).toInt() > 0;
    int const anchorTabId = hasAnchor ? options.value(QStringLiteral("anchorTabId")).toInt() : -1;
    bool const insertAfter = options.value(QStringLiteral("insertAfter"), true).toBool();
    QString const targetGroupId = options.value(QStringLiteral("targetGroupId")).toString();
    bool const hasTargetGroup = !targetGroupId.isEmpty();
    QString const section = options.value(QStringLiteral("section")).toString().trimmed().toLower();

    QSet<int> const unitTabSet(unit.tabIds.begin(), unit.tabIds.end());
    QSet<QString> const unitGroupSet(unit.groupIds.begin(), unit.groupIds.end());

    // Step 2: Snapshot for single-level undo.
    WorkspaceMoveUndoState undoSnap;
    undoSnap.valid = true;
    undoSnap.sourceWorkspaceId = unit.sourceWorkspaceId;
    if (auto const* srcWs = workspaceById(unit.sourceWorkspaceId))
        undoSnap.sourcePrevLastActiveTabId = srcWs->lastActiveTabId;
    undoSnap.destWorkspaceId = dest;
    if (auto const* dstWs = workspaceById(dest))
        undoSnap.destPrevLastActiveTabId = dstWs->lastActiveTabId;
    undoSnap.crossedBoundary = crossing;

    QSet<QString> recordedStackIds;
    QSet<int> recordedSiblingIds;
    for (int tid : unit.tabIds) {
        int const row = findIndexById(tid);
        if (row < 0)
            continue;
        TabEntry const& t = m_tabs.at(row);
        WorkspaceMoveUndoTab ut;
        ut.tabId = t.id;
        ut.workspaceId = t.workspaceId;
        ut.isPinned = t.isPinned;
        ut.groupId = t.groupId;
        ut.stackId = t.stackId;
        ut.splitGroupId = t.splitGroupId;
        ut.isEssential = t.isEssential;
        ut.row = row;
        if (t.isEssential) {
            QString const key = t.stackId.isEmpty()
                ? essential_tab_slot_key(t.id)
                : essential_stack_slot_key(t.stackId);
            ut.essentialSlotKey = key;
            ut.essentialSlotIndex = m_essentialSlots.indexOf(key);
            if (!t.stackId.isEmpty() && !recordedStackIds.contains(t.stackId)) {
                if (auto const* essSt = stackById(t.stackId)) {
                    recordedStackIds.insert(t.stackId);
                    WorkspaceMoveUndoStack us;
                    us.entry = *essSt;
                    undoSnap.stacks.append(us);
                    for (int sibId : essSt->memberTabIds) {
                        if (!unitTabSet.contains(sibId) && !recordedSiblingIds.contains(sibId)) {
                            recordedSiblingIds.insert(sibId);
                            WorkspaceMoveUndoStackSibling sib;
                            sib.tabId = sibId;
                            sib.prevStackId = essSt->id;
                            undoSnap.stackSiblings.append(sib);
                        }
                    }
                }
            }
        }
        undoSnap.tabs.append(ut);
    }
    for (int gi = 0; gi < m_groups.size(); ++gi) {
        TabGroupEntry const& g = m_groups.at(gi);
        if (unitGroupSet.contains(g.id)) {
            WorkspaceMoveUndoGroup ug;
            ug.groupId = g.id;
            ug.workspaceId = g.workspaceId;
            ug.parentGroupId = g.parentGroupId;
            ug.isPinned = g.isPinned;
            ug.groupIndex = gi;
            undoSnap.groups.append(ug);
        }
        if (!g.isExpanded) {
            bool relevant = unitGroupSet.contains(g.id);
            if (!relevant) {
                for (int keptId : g.collapsedKeptTabIds) {
                    if (unitTabSet.contains(keptId)) {
                        relevant = true;
                        break;
                    }
                }
            }
            if (relevant)
                undoSnap.groupPrevCollapsedKept.insert(g.id, g.collapsedKeptTabIds);
        }
    }
    for (QString const& sid : unit.stackIds) {
        if (recordedStackIds.contains(sid))
            continue;
        if (auto const* st = stackById(sid)) {
            recordedStackIds.insert(sid);
            WorkspaceMoveUndoStack us;
            us.entry = *st;
            undoSnap.stacks.append(us);
        }
    }
    for (QString const& sgId : unit.splitGroupIds) {
        if (auto const* sg = splitGroupById(sgId)) {
            WorkspaceMoveUndoSplit usg;
            usg.splitGroupId = sg->id;
            usg.workspaceId = sg->workspaceId;
            usg.isPinned = sg->isPinned;
            usg.groupId = sg->groupId;
            undoSnap.splits.append(usg);
        }
    }
    if (!unitGroupSet.isEmpty() && dest != unit.sourceWorkspaceId) {
        for (auto const& arch : m_archivedTabs) {
            if (unitGroupSet.contains(arch.groupId) && arch.workspaceId != dest)
                undoSnap.archivedPrevWorkspace.insert(arch.archiveId, arch.workspaceId);
        }
    }

    // Step 3: Exit transient state.
    for (int tid : unit.tabIds)
        exitTabHtmlFullscreen(tid);
    if (unitTabSet.contains(m_hoveredPaneTabId))
        m_hoveredPaneTabId = -1;
    QString const activeSplitBefore = activeSplitGroupId();
    bool const affectedActiveSplit = !activeSplitBefore.isEmpty() && unit.splitGroupIds.contains(activeSplitBefore);

    // Step 4: Active-tab fallback before mutating/unloading so WebCanvasFrame never flashes.
    if (!activateOption && dest != m_currentWorkspaceId && unitTabSet.contains(m_activeTabId))
        showNextAfterLeaving(-1, unitTabSet, /*quiet=*/false);

    // Step 5: Boundary unload synchronously BEFORE workspaceId/isEssential flips (B1-B3).
    if (crossing) {
        for (int tid : unit.tabIds)
            unloadForSessionBoundary(tid);
    }

    // Step 6: Rewrite membership.
    bool targetPinned = unit.sourceEssential ? false : unit.isPinned;
    QString destGroupId;
    if (hasTargetGroup) {
        if (auto const* tg = groupById(targetGroupId)) {
            targetPinned = tg->isPinned;
            destGroupId = tg->id;
        }
    } else if (hasAnchor) {
        if (auto const* at = tabById(anchorTabId)) {
            targetPinned = at->isPinned;
            destGroupId = at->groupId;
        }
    } else if (section == QLatin1String("pinned")) {
        targetPinned = true;
    } else if (section == QLatin1String("today")) {
        targetPinned = false;
    }

    if (unit.sourceEssential) {
        for (int tid : unit.tabIds) {
            int const r = findIndexById(tid);
            if (r < 0)
                continue;
            if (!m_tabs.at(r).stackId.isEmpty())
                removeTabFromStackInternal(tid, /*insertBesideInEssentials=*/false);
            else
                removeEssentialSlotKey(essential_tab_slot_key(tid));
        }
    }

    // Moving a pinned stack into Today dissolves the stack (Today tabs never stack).
    if (!targetPinned && !unit.stackIds.isEmpty()) {
        for (QString const& sid : unit.stackIds) {
            int const sIdx = findStackIndexById(sid);
            if (sIdx >= 0) {
                QVector<int> const members = m_stacks.at(sIdx).memberTabIds;
                m_stacks.remove(sIdx);
                for (int mid : members) {
                    if (int const mr = findIndexById(mid); mr >= 0)
                        m_tabs[mr].stackId.clear();
                }
            }
        }
    } else {
        for (QString const& sid : unit.stackIds) {
            if (auto* st = mutableStackById(sid))
                st->workspaceId = dest;
        }
    }

    for (QString const& gid : unit.groupIds) {
        if (auto* g = mutableGroupById(gid)) {
            g->workspaceId = dest;
            g->isPinned = targetPinned;
            if (gid == unit.leadGroupId && dest != unit.sourceWorkspaceId)
                g->parentGroupId.clear();
        }
    }

    for (QString const& sgId : unit.splitGroupIds) {
        if (auto* sg = mutableSplitGroupById(sgId)) {
            sg->workspaceId = dest;
            sg->isPinned = targetPinned;
            if (unit.isGroupMove) {
                if (!unitGroupSet.contains(sg->groupId))
                    sg->groupId = unit.leadGroupId;
            } else {
                sg->groupId = destGroupId;
            }
        }
    }

    for (int tid : unit.tabIds) {
        int const r = findIndexById(tid);
        if (r < 0)
            continue;
        m_tabs[r].workspaceId = dest;
        m_tabs[r].isEssential = false;
        m_tabs[r].isPinned = targetPinned;
        if (unit.isGroupMove) {
            if (!unitGroupSet.contains(m_tabs[r].groupId))
                m_tabs[r].groupId = unit.leadGroupId;
        } else {
            m_tabs[r].groupId = destGroupId;
        }
    }

    // Step 7: Reposition in m_tabs using beginMoveRows/endMoveRows only (keeps WebViews alive).
    if (!unit.tabIds.isEmpty()) {
        int resolvedAnchorId = -1;
        bool resolvedInsertAfter = true;

        if (hasAnchor) {
            resolvedAnchorId = anchorTabId;
            resolvedInsertAfter = insertAfter;
            if (auto const* at = tabById(anchorTabId)) {
                if (!at->splitGroupId.isEmpty()) {
                    int edgeRow = findIndexById(anchorTabId);
                    for (int i = 0; i < m_tabs.size(); ++i) {
                        if (m_tabs.at(i).splitGroupId == at->splitGroupId)
                            edgeRow = insertAfter ? std::max(edgeRow, i) : std::min(edgeRow, i);
                    }
                    if (edgeRow >= 0 && edgeRow < m_tabs.size())
                        resolvedAnchorId = m_tabs.at(edgeRow).id;
                } else if (!at->stackId.isEmpty()) {
                    int edgeRow = findIndexById(anchorTabId);
                    for (int i = 0; i < m_tabs.size(); ++i) {
                        if (m_tabs.at(i).stackId == at->stackId)
                            edgeRow = insertAfter ? std::max(edgeRow, i) : std::min(edgeRow, i);
                    }
                    if (edgeRow >= 0 && edgeRow < m_tabs.size())
                        resolvedAnchorId = m_tabs.at(edgeRow).id;
                }
            }
        } else {
            // Default placement: after the last row in targetGroup (if given), else last row of dest in same section, else last row of dest.
            if (hasTargetGroup) {
                for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
                    auto const& cand = m_tabs.at(i);
                    if (!unitTabSet.contains(cand.id) && !cand.isEssential
                        && cand.workspaceId == dest && cand.groupId == destGroupId) {
                        resolvedAnchorId = cand.id;
                        break;
                    }
                }
            }
            if (resolvedAnchorId < 0) {
                for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
                    auto const& cand = m_tabs.at(i);
                    if (!unitTabSet.contains(cand.id) && !cand.isEssential
                        && cand.workspaceId == dest && cand.isPinned == targetPinned) {
                        resolvedAnchorId = cand.id;
                        break;
                    }
                }
            }
            if (resolvedAnchorId < 0) {
                for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
                    auto const& cand = m_tabs.at(i);
                    if (!unitTabSet.contains(cand.id) && !cand.isEssential && cand.workspaceId == dest) {
                        resolvedAnchorId = cand.id;
                        break;
                    }
                }
            }
            resolvedInsertAfter = true;
        }

        if (resolvedAnchorId >= 0) {
            for (int i = 0; i < unit.tabIds.size(); ++i) {
                int const tid = unit.tabIds.at(i);
                int const fromRow = findIndexById(tid);
                int const refRow = findIndexById(i == 0 ? resolvedAnchorId : unit.tabIds.at(i - 1));
                if (fromRow < 0 || refRow < 0)
                    continue;
                bool const placeAfterRef = (i == 0) ? resolvedInsertAfter : true;
                int desiredRow = placeAfterRef ? (refRow + 1) : refRow;
                if (fromRow < desiredRow)
                    --desiredRow;
                desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);
                if (fromRow != desiredRow) {
                    int const destRow = (fromRow < desiredRow) ? (desiredRow + 1) : desiredRow;
                    beginMoveRows(QModelIndex(), fromRow, fromRow, QModelIndex(), destRow);
                    m_tabs.move(fromRow, desiredRow);
                    endMoveRows();
                }
            }
        } else {
            // Destination has no other tabs: move unit rows to the end of m_tabs in relative order.
            for (int tid : unit.tabIds) {
                int const fromRow = findIndexById(tid);
                int const desiredRow = static_cast<int>(m_tabs.size()) - 1;
                if (fromRow >= 0 && fromRow != desiredRow) {
                    beginMoveRows(QModelIndex(), fromRow, fromRow, QModelIndex(), desiredRow + 1);
                    m_tabs.move(fromRow, desiredRow);
                    endMoveRows();
                }
            }
        }
    }

    // Move carried TabGroupEntry items to the end of m_groups so empty folders append last.
    if (!unitGroupSet.isEmpty() && dest != unit.sourceWorkspaceId) {
        QVector<TabGroupEntry> carried;
        QVector<TabGroupEntry> remaining;
        remaining.reserve(m_groups.size());
        for (auto const& g : m_groups) {
            if (unitGroupSet.contains(g.id))
                carried.append(g);
            else
                remaining.append(g);
        }
        remaining.append(carried);
        m_groups = std::move(remaining);
    }

    // Step 8: Space bookkeeping.
    if (!unit.sourceEssential && dest != unit.sourceWorkspaceId) {
        if (auto* srcWs = mutableWorkspaceById(unit.sourceWorkspaceId);
            srcWs && unitTabSet.contains(srcWs->lastActiveTabId)) {
            srcWs->lastActiveTabId = -1;
        }
    }
    if (unitTabSet.contains(previouslyActiveTabId)) {
        if (auto* dstWs = mutableWorkspaceById(dest))
            dstWs->lastActiveTabId = previouslyActiveTabId;
    }
    if (!unitGroupSet.isEmpty() && dest != unit.sourceWorkspaceId) {
        bool archivedChanged = false;
        for (auto& arch : m_archivedTabs) {
            if (unitGroupSet.contains(arch.groupId) && arch.workspaceId != dest) {
                arch.workspaceId = dest;
                archivedChanged = true;
            }
        }
        for (auto& closed : m_closedTabs) {
            if (unitGroupSet.contains(closed.groupId) && closed.workspaceId != dest)
                closed.workspaceId = dest;
        }
        if (archivedChanged)
            emit archiveChanged();
    }
    if (hasTidyUndo()) {
        bool tidyAffected = false;
        for (auto const& b : m_tidyUndoState.tabBackups) {
            if (unitTabSet.contains(b.tabId)) {
                tidyAffected = true;
                break;
            }
        }
        if (!tidyAffected) {
            for (QString const& cg : m_tidyUndoState.createdGroupIds) {
                if (unitGroupSet.contains(cg)) {
                    tidyAffected = true;
                    break;
                }
            }
        }
        if (tidyAffected)
            dismissTidyNotice();
    }

    // Record post-move fingerprints for I-1 undo mutation detection & dissolved stack sibling restore.
    for (auto& ut : undoSnap.tabs) {
        if (auto const* t = tabById(ut.tabId)) {
            ut.postWorkspaceId = t->workspaceId;
            ut.postIsPinned = t->isPinned;
            ut.postGroupId = t->groupId;
            ut.postStackId = t->stackId;
            ut.postSplitGroupId = t->splitGroupId;
            ut.postIsEssential = t->isEssential;
        }
    }
    for (auto& ug : undoSnap.groups) {
        if (auto const* g = groupById(ug.groupId)) {
            ug.postWorkspaceId = g->workspaceId;
            ug.postParentGroupId = g->parentGroupId;
            ug.postIsPinned = g->isPinned;
        }
    }
    for (auto& usg : undoSnap.splits) {
        if (auto const* sg = splitGroupById(usg.splitGroupId)) {
            usg.postWorkspaceId = sg->workspaceId;
            usg.postIsPinned = sg->isPinned;
            usg.postGroupId = sg->groupId;
            usg.postPaneTabIds = sg->paneTabIds;
        }
    }
    for (auto& us : undoSnap.stacks) {
        if (auto const* st = stackById(us.entry.id)) {
            us.existedPostMove = true;
            us.postWorkspaceId = st->workspaceId;
            us.postMemberTabIds = st->memberTabIds;
        } else {
            us.existedPostMove = false;
            us.postWorkspaceId.clear();
            us.postMemberTabIds.clear();
        }
    }
    for (auto& sib : undoSnap.stackSiblings) {
        if (auto const* t = tabById(sib.tabId)) {
            sib.postWorkspaceId = t->workspaceId;
            sib.postIsPinned = t->isPinned;
            sib.postGroupId = t->groupId;
            sib.postStackId = t->stackId;
            sib.postSplitGroupId = t->splitGroupId;
            sib.postIsEssential = t->isEssential;
            if (t->isEssential && t->stackId.isEmpty()) {
                QString const standaloneKey = essential_tab_slot_key(t->id);
                if (m_essentialSlots.contains(standaloneKey))
                    sib.tempStandaloneEssentialKey = standaloneKey;
            }
        }
    }

    m_workspaceMoveUndo = std::move(undoSnap);
    m_lastWorkspaceMoveKind = unit.kind;

    // Step 9: Emit signals.
    QList<int> changedRoles {
        IsEssentialRole,
        IsPinnedRole,
        GroupIdRole,
        StackIdRole,
        SplitGroupIdRole,
        WorkspaceIdRole,
        WorkspaceProfileKeyRole,
        WorkspaceSandboxedRole,
    };
    if (crossing) {
        changedRoles.append({
            IsLoadedRole,
            LifecycleStateRole,
            IsLoadingRole,
            LoadProgressRole,
            IsAudibleRole,
            IsInPipRole,
            HoveredUrlRole,
            InitialUrlRole,
        });
    }
    QVariantList movedIds;
    movedIds.reserve(unit.tabIds.size());
    for (int tid : unit.tabIds) {
        movedIds.append(tid);
        if (int const r = findIndexById(tid); r >= 0)
            emitRowDataChanged(r, changedRoles);
    }

    QString leadTitle;
    if (unit.isGroupMove) {
        if (auto const* grp = groupById(unit.leadGroupId))
            leadTitle = grp->name;
    } else if (!unit.tabIds.isEmpty()) {
        if (auto const* lead = tabById(unit.tabIds.first()))
            leadTitle = lead->title;
    }

    emit workspaceMoveUndoChanged();
    emit workspacesChanged();
    emit structureChanged();
    if (affectedActiveSplit || activeSplitGroupId() != activeSplitBefore)
        emit activeTabStateChanged();
    emit tabsMovedToWorkspace(dest, movedIds, leadTitle, crossing);

    // Step 10: Optional activate ("Move & go").
    if (activateOption) {
        switchWorkspace(dest);
        if (!unit.tabIds.isEmpty())
            activateTab(unit.tabIds.first());
    }

    validation.insert(QStringLiteral("ok"), true);
    validation.insert(QStringLiteral("code"), QStringLiteral("ok"));
    validation.insert(QStringLiteral("movedTabIds"), movedIds);
    return validation;
}

bool TabManager::openTabInSpace(int tabId)
{
    auto const* tab = tabById(tabId);
    if (!tab)
        return false;
    if (tab->isEssential)
        return activateTab(tabId);
    QString const targetWs = tab->workspaceId;
    if (!targetWs.isEmpty() && targetWs != m_currentWorkspaceId) {
        if (!switchWorkspace(targetWs))
            return false;
    }
    return activateTab(tabId);
}

bool TabManager::openStackInSpace(QString const& stackId)
{
    auto const* st = stackById(stackId);
    if (!st || st->memberTabIds.isEmpty())
        return false;
    if (!st->isEssential && !st->workspaceId.isEmpty() && st->workspaceId != m_currentWorkspaceId) {
        if (!switchWorkspace(st->workspaceId))
            return false;
    }
    return activateStack(stackId);
}

QVariantList TabManager::moveDestinationsFor(QString const& kind, QString const& id) const
{
    QVariantList result;
    if (nonAutomationWorkspaceCount() < 2)
        return result;

    MoveUnit const unit = collectMoveUnit(kind, id);
    if (unit.tabIds.isEmpty() && unit.groupIds.isEmpty())
        return result;

    auto* cfg = effectiveConfig();
    QColor const defaultAccent = cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));

    for (auto const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id))
            continue;
        if (!unit.sourceEssential && ws.id == unit.sourceWorkspaceId)
            continue;
        QVariantMap const pre = validateMoveToWorkspace(unit, ws.id, {}, /*preflightOnly=*/true);
        QVariantMap entry;
        entry.insert(QStringLiteral("workspaceId"), ws.id);
        entry.insert(QStringLiteral("name"), ws.name);
        entry.insert(QStringLiteral("icon"), ws.icon);
        entry.insert(QStringLiteral("accent"), (ws.accent.isValid() && ws.accent.alpha() > 0) ? ws.accent : defaultAccent);
        entry.insert(QStringLiteral("isSandboxed"), isWorkspaceSandboxed(ws.id));
        entry.insert(QStringLiteral("needsConfirm"), pre.value(QStringLiteral("needsConfirm")).toBool());
        entry.insert(QStringLiteral("blockedReason"), pre.value(QStringLiteral("ok")).toBool() ? QString() : pre.value(QStringLiteral("code")).toString());
        result.append(entry);
    }
    return result;
}

bool TabManager::undoLastWorkspaceMove()
{
    if (!m_workspaceMoveUndo.valid)
        return false;

    // I-2: Validate source and destination Spaces still exist before mutating anything.
    if (m_workspaceMoveUndo.destWorkspaceId.isEmpty() || !workspaceById(m_workspaceMoveUndo.destWorkspaceId)) {
        dismissWorkspaceMoveUndo();
        return false;
    }
    if (!m_workspaceMoveUndo.sourceWorkspaceId.isEmpty() && !workspaceById(m_workspaceMoveUndo.sourceWorkspaceId)) {
        dismissWorkspaceMoveUndo();
        return false;
    }

    QSet<int> snapTabIds;
    for (auto const& ut : m_workspaceMoveUndo.tabs)
        snapTabIds.insert(ut.tabId);
    QSet<QString> snapGroupIds;
    for (auto const& ug : m_workspaceMoveUndo.groups)
        snapGroupIds.insert(ug.groupId);
    QSet<QString> snapSplitIds;
    for (auto const& usg : m_workspaceMoveUndo.splits)
        snapSplitIds.insert(usg.splitGroupId);
    QSet<QString> snapStackIds;
    for (auto const& us : m_workspaceMoveUndo.stacks)
        snapStackIds.insert(us.entry.id);

    // I-1: Validate all snapshot entities still exist AND match their post-move fingerprints.
    for (auto const& ut : m_workspaceMoveUndo.tabs) {
        int const row = findIndexById(ut.tabId);
        if (row < 0) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        TabEntry const& cur = m_tabs.at(row);
        if (cur.workspaceId != ut.postWorkspaceId
            || cur.isPinned != ut.postIsPinned
            || cur.groupId != ut.postGroupId
            || cur.stackId != ut.postStackId
            || cur.splitGroupId != ut.postSplitGroupId
            || cur.isEssential != ut.postIsEssential) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        if (!ut.workspaceId.isEmpty() && !workspaceById(ut.workspaceId)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        if (!ut.groupId.isEmpty() && !snapGroupIds.contains(ut.groupId)) {
            auto const* oldFolder = groupById(ut.groupId);
            // A stacked or split tab cannot simply follow its old folder to the other section
            // (stacks are Pinned-only, splits carry their own flag), so that undo is refused.
            if (!oldFolder
                || (oldFolder->isPinned != ut.isPinned && (!ut.stackId.isEmpty() || !ut.splitGroupId.isEmpty()))) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
        if (!ut.splitGroupId.isEmpty() && !snapSplitIds.contains(ut.splitGroupId) && !splitGroupById(ut.splitGroupId)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }
    for (auto const& ug : m_workspaceMoveUndo.groups) {
        auto const* curG = groupById(ug.groupId);
        if (!curG
            || curG->workspaceId != ug.postWorkspaceId
            || curG->parentGroupId != ug.postParentGroupId
            || curG->isPinned != ug.postIsPinned
            || (!ug.workspaceId.isEmpty() && !workspaceById(ug.workspaceId))
            || (!ug.parentGroupId.isEmpty() && !snapGroupIds.contains(ug.parentGroupId) && !groupById(ug.parentGroupId))) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }
    for (auto const& usg : m_workspaceMoveUndo.splits) {
        auto const* curSg = splitGroupById(usg.splitGroupId);
        if (!curSg
            || curSg->workspaceId != usg.postWorkspaceId
            || curSg->isPinned != usg.postIsPinned
            || curSg->groupId != usg.postGroupId
            || curSg->paneTabIds != usg.postPaneTabIds) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }
    for (auto const& us : m_workspaceMoveUndo.stacks) {
        auto const* curSt = stackById(us.entry.id);
        if (us.existedPostMove) {
            if (!curSt
                || curSt->workspaceId != us.postWorkspaceId
                || curSt->memberTabIds != us.postMemberTabIds) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        } else {
            if (curSt != nullptr) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }
    for (auto const& sib : m_workspaceMoveUndo.stackSiblings) {
        auto const* curSib = tabById(sib.tabId);
        if (!curSib
            || curSib->workspaceId != sib.postWorkspaceId
            || curSib->isPinned != sib.postIsPinned
            || curSib->groupId != sib.postGroupId
            || curSib->stackId != sib.postStackId
            || curSib->splitGroupId != sib.postSplitGroupId
            || curSib->isEssential != sib.postIsEssential) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        if (!sib.tempStandaloneEssentialKey.isEmpty()
            && !m_essentialSlots.contains(sib.tempStandaloneEssentialKey)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
    }

    // Probes B2/B3: Refuse undo if any non-snapshot tab, subgroup, split group, or stack
    // now references a moved folder ID or moved tab ID (prevents cross-Space dangling refs).
    if (!snapGroupIds.isEmpty()) {
        for (auto const& tab : m_tabs) {
            if (!snapTabIds.contains(tab.id) && !tab.groupId.isEmpty() && snapGroupIds.contains(tab.groupId)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
        for (auto const& grp : m_groups) {
            if (!snapGroupIds.contains(grp.id) && !grp.parentGroupId.isEmpty() && snapGroupIds.contains(grp.parentGroupId)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }
    for (auto const& sg : m_splitGroups) {
        if (snapSplitIds.contains(sg.id))
            continue;
        if (!sg.groupId.isEmpty() && snapGroupIds.contains(sg.groupId)) {
            dismissWorkspaceMoveUndo();
            return false;
        }
        for (int pid : sg.paneTabIds) {
            if (snapTabIds.contains(pid)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }
    for (auto const& st : m_stacks) {
        if (snapStackIds.contains(st.id))
            continue;
        for (int mid : st.memberTabIds) {
            if (snapTabIds.contains(mid)) {
                dismissWorkspaceMoveUndo();
                return false;
            }
        }
    }

    WorkspaceMoveUndoState const snap = std::move(m_workspaceMoveUndo);
    m_workspaceMoveUndo = {};
    emit workspaceMoveUndoChanged();

    // If the active tab goes back to a Space that is not on screen, pick a new active tab in
    // the Space on screen first, as moveTabToWorkspace does (RAV-56 bug 10).
    for (auto const& ut : snap.tabs) {
        if (ut.tabId != m_activeTabId || ut.isEssential || ut.workspaceId == m_currentWorkspaceId)
            continue;
        activateFallbackOnScreen(snapTabIds);
        break;
    }

    // B-1: Compare current jar against restored jar for EVERY restored tab and unload before flipping.
    bool anyUnloadedOnUndo = false;
    for (auto const& ut : snap.tabs) {
        auto const* curTab = tabById(ut.tabId);
        if (!curTab)
            continue;
        SessionJar const currentJar = jarForTab(*curTab);
        SessionJar const restoredJar = jarFor(ut.workspaceId, ut.isEssential);
        if (currentJar != restoredJar) {
            unloadForSessionBoundary(ut.tabId);
            anyUnloadedOnUndo = true;
        }
    }

    // Restore groups.
    for (auto const& ug : snap.groups) {
        if (auto* g = mutableGroupById(ug.groupId)) {
            g->workspaceId = ug.workspaceId;
            g->parentGroupId = ug.parentGroupId;
            g->isPinned = ug.isPinned;
        }
    }
    if (!snap.groups.isEmpty()) {
        QVector<WorkspaceMoveUndoGroup> sortedGroups = snap.groups;
        std::sort(sortedGroups.begin(), sortedGroups.end(), [](auto const& a, auto const& b) {
            return a.groupIndex < b.groupIndex;
        });
        for (auto const& ug : sortedGroups) {
            int const curIdx = findGroupIndexById(ug.groupId);
            if (curIdx < 0)
                continue;
            int const targetIdx = std::clamp(ug.groupIndex, 0, static_cast<int>(m_groups.size()) - 1);
            if (curIdx != targetIdx)
                m_groups.move(curIdx, targetIdx);
        }
    }

    // Restore stacks.
    for (auto const& us : snap.stacks) {
        if (auto* existing = mutableStackById(us.entry.id)) {
            *existing = us.entry;
        } else {
            m_stacks.append(us.entry);
        }
    }

    // Restore remaining sibling(s) of any Essential/Pinned stack dissolved by the move (I-1 Probe E).
    for (auto const& sib : snap.stackSiblings) {
        int const sibRow = findIndexById(sib.tabId);
        if (sibRow >= 0)
            m_tabs[sibRow].stackId = sib.prevStackId;
        if (!sib.tempStandaloneEssentialKey.isEmpty()) {
            QString const stackKey = essential_stack_slot_key(sib.prevStackId);
            int const tempSlotIdx = m_essentialSlots.indexOf(sib.tempStandaloneEssentialKey);
            if (tempSlotIdx >= 0) {
                if (m_essentialSlots.contains(stackKey))
                    m_essentialSlots.removeAt(tempSlotIdx);
                else
                    m_essentialSlots[tempSlotIdx] = stackKey;
            }
        }
    }

    // Restore splits.
    for (auto const& usg : snap.splits) {
        if (auto* sg = mutableSplitGroupById(usg.splitGroupId)) {
            sg->workspaceId = usg.workspaceId;
            sg->isPinned = usg.isPinned;
            sg->groupId = usg.groupId;
        }
    }

    // Restore tab metadata and Essential slots.
    QSet<int> snapTabSet;
    for (auto const& ut : snap.tabs) {
        snapTabSet.insert(ut.tabId);
        int const r = findIndexById(ut.tabId);
        if (r < 0)
            continue;
        m_tabs[r].workspaceId = ut.workspaceId;
        m_tabs[r].isPinned = ut.isPinned;
        // The old folder may have moved between Pinned and Today while the Undo toast was up:
        // the tab takes the folder's kind (RAV-56 bug 9). Folders in the snapshot are already back.
        if (!ut.isEssential && !ut.groupId.isEmpty()) {
            if (auto const* folder = groupById(ut.groupId))
                m_tabs[r].isPinned = folder->isPinned;
        }
        m_tabs[r].groupId = ut.groupId;
        m_tabs[r].stackId = ut.stackId;
        m_tabs[r].splitGroupId = ut.splitGroupId;
        m_tabs[r].isEssential = ut.isEssential;
        if (ut.isEssential && !ut.essentialSlotKey.isEmpty() && !m_essentialSlots.contains(ut.essentialSlotKey)) {
            int const insertAt = (ut.essentialSlotIndex >= 0)
                ? std::clamp(ut.essentialSlotIndex, 0, static_cast<int>(m_essentialSlots.size()))
                : static_cast<int>(m_essentialSlots.size());
            m_essentialSlots.insert(insertAt, ut.essentialSlotKey);
        }
    }

    // Restore exact row order via beginMoveRows/endMoveRows.
    if (!snap.tabs.isEmpty()) {
        QVector<int> desiredOrder;
        desiredOrder.reserve(m_tabs.size());
        for (auto const& tab : m_tabs) {
            if (!snapTabSet.contains(tab.id))
                desiredOrder.append(tab.id);
        }
        QVector<WorkspaceMoveUndoTab> sortedTabs = snap.tabs;
        std::sort(sortedTabs.begin(), sortedTabs.end(), [](auto const& a, auto const& b) {
            return a.row < b.row;
        });
        for (auto const& ut : sortedTabs) {
            int const pos = std::clamp(ut.row, 0, static_cast<int>(desiredOrder.size()));
            desiredOrder.insert(pos, ut.tabId);
        }
        for (int targetPos = 0; targetPos < desiredOrder.size(); ++targetPos) {
            int const curPos = findIndexById(desiredOrder.at(targetPos));
            if (curPos < 0 || curPos == targetPos)
                continue;
            int const destRow = (curPos < targetPos) ? (targetPos + 1) : targetPos;
            beginMoveRows(QModelIndex(), curPos, curPos, QModelIndex(), destRow);
            m_tabs.move(curPos, targetPos);
            endMoveRows();
        }
    }

    // Restore workspace lastActiveTabId and archived entries.
    if (auto* srcWs = mutableWorkspaceById(snap.sourceWorkspaceId))
        srcWs->lastActiveTabId = snap.sourcePrevLastActiveTabId;
    if (auto* dstWs = mutableWorkspaceById(snap.destWorkspaceId))
        dstWs->lastActiveTabId = snap.destPrevLastActiveTabId;
    if (!snap.archivedPrevWorkspace.isEmpty()) {
        bool archivedChanged = false;
        for (auto& arch : m_archivedTabs) {
            auto it = snap.archivedPrevWorkspace.constFind(arch.archiveId);
            if (it != snap.archivedPrevWorkspace.constEnd()) {
                arch.workspaceId = it.value();
                archivedChanged = true;
            }
        }
        if (archivedChanged)
            emit archiveChanged();
    }

    // RAV-4 review nit: restore pre-move collapsed-folder kept tabs on undo.
    if (!snap.groupPrevCollapsedKept.isEmpty()) {
        QSet<QString> movedGroupIds;
        for (auto const& ug : snap.groups)
            movedGroupIds.insert(ug.groupId);
        for (auto it = snap.groupPrevCollapsedKept.constBegin(); it != snap.groupPrevCollapsedKept.constEnd(); ++it) {
            auto* g = mutableGroupById(it.key());
            if (!g || g->isExpanded)
                continue;
            if (movedGroupIds.contains(g->id)) {
                g->collapsedKeptTabIds = it.value();
            } else {
                for (int keptId : it.value()) {
                    if (snapTabSet.contains(keptId) && !g->collapsedKeptTabIds.contains(keptId))
                        g->collapsedKeptTabIds.append(keptId);
                }
            }
        }
    }

    QList<int> roles {
        IsEssentialRole,
        IsPinnedRole,
        GroupIdRole,
        StackIdRole,
        SplitGroupIdRole,
        WorkspaceIdRole,
        WorkspaceProfileKeyRole,
        WorkspaceSandboxedRole,
    };
    if (anyUnloadedOnUndo) {
        roles.append({
            IsLoadedRole,
            LifecycleStateRole,
            IsLoadingRole,
            LoadProgressRole,
            IsAudibleRole,
            IsInPipRole,
            HoveredUrlRole,
            InitialUrlRole,
        });
    }
    for (auto const& ut : snap.tabs) {
        if (int const r = findIndexById(ut.tabId); r >= 0)
            emitRowDataChanged(r, roles);
    }
    for (auto const& sib : snap.stackSiblings) {
        if (int const r = findIndexById(sib.tabId); r >= 0)
            emitRowDataChanged(r, { StackIdRole });
    }

    emit workspacesChanged();
    emit structureChanged();
    emit activeTabStateChanged();
    return true;
}

void TabManager::dismissWorkspaceMoveUndo()
{
    if (!m_workspaceMoveUndo.valid)
        return;
    m_workspaceMoveUndo = {};
    emit workspaceMoveUndoChanged();
}

// ============================================================================
// Multi-Pane Split View (RAV-29)
// ============================================================================

QString TabManager::splitTabs(int targetTabId, int draggedTabId, bool insertBefore, bool activate)
{
    if (targetTabId == draggedTabId)
        return {};

    int const targetRowInit = findIndexById(targetTabId);
    int const draggedRowInit = findIndexById(draggedTabId);
    if (targetRowInit < 0 || draggedRowInit < 0)
        return {};

    TabEntry const targetInit = m_tabs.at(targetRowInit);
    TabEntry const draggedInit = m_tabs.at(draggedRowInit);

    if (targetInit.isEssential || draggedInit.isEssential)
        return {};
    // One-door rule (§2.4): refuse cross-Space split creation.
    if (targetInit.workspaceId != draggedInit.workspaceId)
        return {};
    if (!targetInit.stackId.isEmpty() || !draggedInit.stackId.isEmpty())
        return {};
    if (!targetInit.splitGroupId.isEmpty() && targetInit.splitGroupId == draggedInit.splitGroupId)
        return {};

    if (!targetInit.splitGroupId.isEmpty()) {
        auto const* existingSg = splitGroupById(targetInit.splitGroupId);
        if (existingSg && existingSg->paneTabIds.size() >= kMaxSplitPanes)
            return {};
    }

    // Detach draggedTabId from any previous split group cleanly before joining target.
    if (!draggedInit.splitGroupId.isEmpty())
        removeTabFromSplitInternal(draggedTabId);

    int const targetRow = findIndexById(targetTabId);
    int const draggedRow = findIndexById(draggedTabId);
    if (targetRow < 0 || draggedRow < 0)
        return {};

    QString const targetWorkspace = m_tabs.at(targetRow).workspaceId;
    bool const targetPinned = m_tabs.at(targetRow).isPinned;
    QString const targetGroupId = m_tabs.at(targetRow).groupId;
    QString const existingTargetSplitId = m_tabs.at(targetRow).splitGroupId;

    // Align dragged tab's Space, Pinned state, and folder to match target tab.
    m_tabs[draggedRow].workspaceId = targetWorkspace;
    m_tabs[draggedRow].isPinned = targetPinned;
    m_tabs[draggedRow].groupId = targetGroupId;
    emitRowDataChanged(draggedRow, { WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole, IsPinnedRole, GroupIdRole });

    QString resultSplitId;
    if (!existingTargetSplitId.isEmpty()) {
        auto* sg = mutableSplitGroupById(existingTargetSplitId);
        if (!sg || sg->paneTabIds.size() >= kMaxSplitPanes)
            return {};
        if (insertBefore)
            sg->paneTabIds.prepend(draggedTabId);
        else
            sg->paneTabIds.append(draggedTabId);
        sg->paneRatios = normalizeSplitRatios({}, static_cast<int>(sg->paneTabIds.size()));
        sg->workspaceId = targetWorkspace;
        sg->isPinned = targetPinned;
        sg->groupId = targetGroupId;
        resultSplitId = sg->id;

        m_tabs[draggedRow].splitGroupId = resultSplitId;
        emitRowDataChanged(draggedRow, { SplitGroupIdRole });
    } else {
        SplitGroupEntry sg;
        sg.id = QStringLiteral("split-%1").arg(m_nextSplitGroupId++);
        if (insertBefore)
            sg.paneTabIds = { draggedTabId, targetTabId };
        else
            sg.paneTabIds = { targetTabId, draggedTabId };
        sg.paneRatios = { 0.5, 0.5 };
        sg.workspaceId = targetWorkspace;
        sg.isPinned = targetPinned;
        sg.groupId = targetGroupId;
        resultSplitId = sg.id;
        m_splitGroups.append(sg);

        m_tabs[targetRow].splitGroupId = resultSplitId;
        m_tabs[draggedRow].splitGroupId = resultSplitId;
        emitRowDataChanged(targetRow, { SplitGroupIdRole });
        emitRowDataChanged(draggedRow, { SplitGroupIdRole });
    }

    // Keep dragged tab adjacent to target split group in m_tabs so Ctrl+Tab order matches pane order.
    if (auto const* sg = splitGroupById(resultSplitId); sg && sg->paneTabIds.size() >= 2) {
        int const peerId = insertBefore
            ? sg->paneTabIds.at(1)
            : sg->paneTabIds.at(sg->paneTabIds.size() - 2);
        int const curDraggedRow = findIndexById(draggedTabId);
        int const peerRow = findIndexById(peerId);
        if (curDraggedRow >= 0 && peerRow >= 0) {
            int desiredRow = insertBefore ? peerRow : (peerRow + 1);
            if (curDraggedRow < desiredRow)
                --desiredRow;
            desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);
            if (curDraggedRow != desiredRow) {
                int const destRow = (curDraggedRow < desiredRow) ? (desiredRow + 1) : desiredRow;
                beginMoveRows(QModelIndex(), curDraggedRow, curDraggedRow, QModelIndex(), destRow);
                m_tabs.move(curDraggedRow, desiredRow);
                endMoveRows();
            }
        }
    }

    // Activate newly joined pane only when requested AND in the active Space
    // (RAV-42 G1: background agent splits; RAV-47 I-3: organizer splits never activate non-active Space tabs).
    bool const shouldActivate = activate && (targetInit.workspaceId == m_currentWorkspaceId);
    if (shouldActivate)
        activateTab(draggedTabId);
    wakeSplitGroupPanes(resultSplitId);
    if (shouldActivate)
        emit activeTabStateChanged();
    emit workspacesChanged();
    emit structureChanged();
    return resultSplitId;
}

int TabManager::createSplitWithNewTab(int sourceTabId, QString const& url, bool activate)
{
    int const sourceRow = findIndexById(sourceTabId);
    if (sourceRow < 0)
        return -1;

    TabEntry const source = m_tabs.at(sourceRow);
    if (source.isEssential || !source.stackId.isEmpty())
        return -1;

    if (!source.splitGroupId.isEmpty()) {
        auto const* sg = splitGroupById(source.splitGroupId);
        if (sg && sg->paneTabIds.size() >= kMaxSplitPanes)
            return -1;
    }

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = false;
    opts.insertIndex = sourceRow + 1;
    opts.skipStartPage = true;
    opts.isDraftTab = url.trimmed().isEmpty();
    opts.isPinned = source.isPinned;
    opts.isEssential = false;
    opts.groupId = source.groupId;
    opts.workspaceId = source.workspaceId;

    int const newTabId = createTabInternal(opts);
    if (newTabId < 0)
        return -1;

    QString const sgId = splitTabs(sourceTabId, newTabId, /*insertBefore=*/false, activate);
    if (sgId.isEmpty()) {
        closeTab(newTabId);
        return -1;
    }
    return newTabId;
}

bool TabManager::setSplitPaneRatios(QString const& splitGroupId, QVariantList const& ratios, bool commitSession)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || sg->paneTabIds.size() < 2 || ratios.size() != sg->paneTabIds.size())
        return false;

    QVector<qreal> raw;
    raw.reserve(ratios.size());
    for (QVariant const& v : ratios)
        raw.append(v.toReal());

    sg->paneRatios = normalizeSplitRatios(raw, static_cast<int>(sg->paneTabIds.size()));
    emit splitRatiosChanged();
    if (commitSession)
        scheduleSessionSave();
    return true;
}

bool TabManager::setVisibleSplitPaneRatios(
    QString const& splitGroupId,
    QVariantList const& visibleTabIds,
    QVariantList const& visibleRatios,
    bool commitSession)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || sg->paneTabIds.size() < 2 || visibleTabIds.size() != visibleRatios.size() || visibleTabIds.size() < 2)
        return false;
    if (visibleTabIds.size() == sg->paneTabIds.size())
        return setSplitPaneRatios(splitGroupId, visibleRatios, commitSession);

    QVector<qreal> fullRatios = normalizeSplitRatios(sg->paneRatios, static_cast<int>(sg->paneTabIds.size()));
    QVector<int> visIndices;
    QVector<qreal> visRaw;
    visIndices.reserve(visibleTabIds.size());
    visRaw.reserve(visibleRatios.size());
    for (int i = 0; i < visibleTabIds.size(); ++i) {
        int const tid = visibleTabIds.at(i).toInt();
        int const origIdx = sg->paneTabIds.indexOf(tid);
        if (origIdx < 0)
            return false;
        visIndices.append(origIdx);
        visRaw.append(visibleRatios.at(i).toReal());
    }
    QVector<qreal> const visNorm = normalizeSplitRatios(visRaw, static_cast<int>(visIndices.size()));
    qreal sleepingSum = 0.0;
    for (int i = 0; i < fullRatios.size(); ++i) {
        if (!visIndices.contains(i))
            sleepingSum += fullRatios.at(i);
    }
    qreal const awakeBudget = std::max(0.2, 1.0 - sleepingSum);
    for (int i = 0; i < visIndices.size(); ++i)
        fullRatios[visIndices.at(i)] = visNorm.at(i) * awakeBudget;

    sg->paneRatios = normalizeSplitRatios(fullRatios, static_cast<int>(sg->paneTabIds.size()));
    emit splitRatiosChanged();
    if (commitSession)
        scheduleSessionSave();
    return true;
}

void TabManager::commitSplitPaneRatios()
{
    scheduleSessionSave();
}

bool TabManager::resetSplitPaneRatios(QString const& splitGroupId)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg || sg->paneTabIds.size() < 2)
        return false;

    sg->paneRatios = normalizeSplitRatios({}, static_cast<int>(sg->paneTabIds.size()));
    emit splitRatiosChanged();
    scheduleSessionSave();
    return true;
}

bool TabManager::swapSplitPanes(QString const& splitGroupId, int indexA, int indexB)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg)
        return false;
    int const n = static_cast<int>(sg->paneTabIds.size());
    if (indexA < 0 || indexA >= n || indexB < 0 || indexB >= n || indexA == indexB)
        return false;

    std::swap(sg->paneTabIds[indexA], sg->paneTabIds[indexB]);
    if (activeSplitGroupId() == splitGroupId)
        emit activeTabStateChanged();
    emit structureChanged();
    return true;
}

bool TabManager::unsplitTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs.at(row).splitGroupId.isEmpty())
        return false;

    QString const splitId = m_tabs.at(row).splitGroupId;
    QString const activeSplitBefore = activeSplitGroupId();

    // Find the last surviving member row so the detached tab lands directly below the split group.
    int lastRemainingPeerId = -1;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs.at(i).splitGroupId == splitId && m_tabs.at(i).id != tabId)
            lastRemainingPeerId = m_tabs.at(i).id;
    }

    removeTabFromSplitInternal(tabId);

    if (lastRemainingPeerId >= 0) {
        int const curRow = findIndexById(tabId);
        int const peerRow = findIndexById(lastRemainingPeerId);
        if (curRow >= 0 && peerRow >= 0) {
            int desiredRow = (curRow < peerRow) ? peerRow : (peerRow + 1);
            desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);
            if (curRow != desiredRow) {
                int const destRow = (curRow < desiredRow) ? (desiredRow + 1) : desiredRow;
                beginMoveRows(QModelIndex(), curRow, curRow, QModelIndex(), destRow);
                m_tabs.move(curRow, desiredRow);
                endMoveRows();
            }
        }
    }

    if (splitId == activeSplitBefore)
        emit activeTabStateChanged();
    emit structureChanged();
    return true;
}

bool TabManager::closeSplitGroup(QString const& splitGroupId)
{
    int const sgIdx = findSplitGroupIndexById(splitGroupId);
    if (sgIdx < 0)
        return false;

    SplitGroupEntry const sg = m_splitGroups.at(sgIdx);
    m_splitGroups.remove(sgIdx);

    QSet<int> memberSet(sg.paneTabIds.begin(), sg.paneTabIds.end());
    for (int paneId : sg.paneTabIds)
        exitTabHtmlFullscreen(paneId);

    QVector<int> memberRows;
    bool closedActive = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (memberSet.contains(m_tabs.at(i).id)) {
            m_tabs[i].splitGroupId.clear();
            if (m_tabs.at(i).id == m_activeTabId)
                closedActive = true;
            memberRows.append(i);
        }
    }

    for (int idx = static_cast<int>(memberRows.size()) - 1; idx >= 0; --idx) {
        int const row = memberRows.at(idx);
        int const tabId = m_tabs.at(row).id;
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();

        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        emit tabClosed(tabId);
    }

    for (auto& ws : m_workspaces) {
        if (memberSet.contains(ws.lastActiveTabId))
            ws.lastActiveTabId = -1;
    }
    if (memberSet.contains(m_hoveredPaneTabId))
        m_hoveredPaneTabId = -1;

    if (!memberRows.isEmpty())
        emit countChanged();
    emit workspacesChanged();

    if (m_tabs.isEmpty()) {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/false);
        return true;
    }

    if (closedActive) {
        showNextAfterLeaving();
    } else {
        emit activeTabStateChanged();
        emit structureChanged();
    }

    return true;
}

bool TabManager::requestCloseSplitGroup(QString const& splitGroupId)
{
    auto const* sg = splitGroupById(splitGroupId);
    if (!sg)
        return false;
    QPointer<TabManager> safeThis(this);
    return requestBulkClose(sg->paneTabIds, [safeThis, splitGroupId]() {
        if (safeThis)
            safeThis->closeSplitGroup(splitGroupId);
    });
}

bool TabManager::setSplitGroupPinned(QString const& splitGroupId, bool pinned)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg)
        return false;

    bool clearGroup = false;
    if (!sg->groupId.isEmpty()) {
        if (auto const* grp = groupById(sg->groupId); grp && grp->isPinned != pinned)
            clearGroup = true;
    }

    sg->isPinned = pinned;
    if (clearGroup)
        sg->groupId.clear();

    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const row = findIndexById(paneId);
        if (row < 0)
            continue;
        m_tabs[row].isPinned = pinned;
        if (clearGroup)
            m_tabs[row].groupId.clear();
        emitRowDataChanged(row, { IsPinnedRole, GroupIdRole });
    }

    emit structureChanged();
    return true;
}

bool TabManager::setSplitGroupFolder(QString const& splitGroupId, QString const& groupId)
{
    auto* sg = mutableSplitGroupById(splitGroupId);
    if (!sg)
        return false;

    bool nextPinned = sg->isPinned;
    QString nextWorkspace = sg->workspaceId;
    if (!groupId.isEmpty()) {
        auto const* grp = groupById(groupId);
        if (!grp)
            return false;
        // One-door rule (§2.4): refuse moving a split group into a folder in another Space.
        if (grp->workspaceId != sg->workspaceId)
            return false;
        nextPinned = grp->isPinned;
        nextWorkspace = grp->workspaceId;
    }

    sg->groupId = groupId;
    sg->isPinned = nextPinned;
    sg->workspaceId = nextWorkspace;

    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const row = findIndexById(paneId);
        if (row < 0)
            continue;
        m_tabs[row].groupId = groupId;
        m_tabs[row].isPinned = nextPinned;
        m_tabs[row].workspaceId = nextWorkspace;
        emitRowDataChanged(row, { GroupIdRole, IsPinnedRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

bool TabManager::reorderSplitGroupRelative(QString const& draggedSplitGroupId, int targetTabId, bool insertAfter)
{
    auto* sg = mutableSplitGroupById(draggedSplitGroupId);
    if (!sg || sg->paneTabIds.isEmpty())
        return false;

    int const targetRowInit = findIndexById(targetTabId);
    if (targetRowInit < 0)
        return false;

    TabEntry const targetCopy = m_tabs.at(targetRowInit);
    if (targetCopy.isEssential || targetCopy.splitGroupId == draggedSplitGroupId)
        return false;
    // One-door rule (§2.4): refuse cross-Space split reorder.
    if (targetCopy.workspaceId != sg->workspaceId)
        return false;

    sg->isPinned = targetCopy.isPinned;
    sg->groupId = targetCopy.groupId;
    sg->workspaceId = targetCopy.workspaceId;

    QVector<int> const paneIds = sg->paneTabIds;
    for (int paneId : paneIds) {
        int const row = findIndexById(paneId);
        if (row >= 0) {
            m_tabs[row].isPinned = targetCopy.isPinned;
            m_tabs[row].groupId = targetCopy.groupId;
            m_tabs[row].workspaceId = targetCopy.workspaceId;
            emitRowDataChanged(row, { IsPinnedRole, GroupIdRole, WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
        }
    }

    int anchorTabId = targetTabId;
    if (!targetCopy.splitGroupId.isEmpty()) {
        if (auto const* targetSg = splitGroupById(targetCopy.splitGroupId); targetSg && !targetSg->paneTabIds.isEmpty())
            anchorTabId = insertAfter ? targetSg->paneTabIds.last() : targetSg->paneTabIds.first();
    } else if (!targetCopy.stackId.isEmpty()) {
        if (auto const* targetStack = stackById(targetCopy.stackId); targetStack && !targetStack->memberTabIds.isEmpty())
            anchorTabId = insertAfter ? targetStack->memberTabIds.last() : targetStack->memberTabIds.first();
    }

    for (int i = 0; i < paneIds.size(); ++i) {
        int const paneId = paneIds.at(i);
        int const fromRow = findIndexById(paneId);
        int const refRow = findIndexById(i == 0 ? anchorTabId : paneIds.at(i - 1));
        if (fromRow < 0 || refRow < 0)
            continue;

        bool const placeAfterRef = (i == 0) ? insertAfter : true;
        int desiredRow = placeAfterRef ? (refRow + 1) : refRow;
        if (fromRow < desiredRow)
            --desiredRow;
        desiredRow = std::clamp(desiredRow, 0, static_cast<int>(m_tabs.size()) - 1);

        if (fromRow != desiredRow) {
            int const destRow = (fromRow < desiredRow) ? (desiredRow + 1) : desiredRow;
            beginMoveRows(QModelIndex(), fromRow, fromRow, QModelIndex(), destRow);
            m_tabs.move(fromRow, desiredRow);
            endMoveRows();
        }
    }

    emit workspacesChanged();
    emit structureChanged();
    return true;
}

void TabManager::focusNextSplitPane()
{
    QString const sgId = activeSplitGroupId();
    if (sgId.isEmpty())
        return;
    auto const* sg = splitGroupById(sgId);
    if (!sg || sg->paneTabIds.size() < 2)
        return;
    int const idx = sg->paneTabIds.indexOf(m_activeTabId);
    if (idx < 0)
        return;
    int const nextIdx = (idx + 1) % static_cast<int>(sg->paneTabIds.size());
    activateTab(sg->paneTabIds.at(nextIdx));
    focusActiveWebView();
}

void TabManager::focusPreviousSplitPane()
{
    QString const sgId = activeSplitGroupId();
    if (sgId.isEmpty())
        return;
    auto const* sg = splitGroupById(sgId);
    if (!sg || sg->paneTabIds.size() < 2)
        return;
    int const idx = sg->paneTabIds.indexOf(m_activeTabId);
    if (idx < 0)
        return;
    int const n = static_cast<int>(sg->paneTabIds.size());
    int const prevIdx = (idx - 1 + n) % n;
    activateTab(sg->paneTabIds.at(prevIdx));
    focusActiveWebView();
}

// ============================================================================
// Workspaces / Spaces (§4.3)
// ============================================================================

QString TabManager::createWorkspace(QString const& name, QString const& icon, QColor const& accent)
{
    QString const trimmedName = name.trimmed();
    QSet<QString> usedIds;
    for (WorkspaceEntry const& existing : m_workspaces)
        usedIds.insert(existing.id);
    if (auto* cfg = effectiveConfig()) {
        for (QString const& key : cfg->configuredAutomationSpaceKeys())
            usedIds.insert(key);
    }

    QString candidateId;
    do {
        candidateId = QStringLiteral("space-%1").arg(m_nextWorkspaceId++);
    } while (usedIds.contains(candidateId));

    WorkspaceEntry ws;
    ws.id = candidateId;
    ws.name = trimmedName.isEmpty() ? QStringLiteral("Space %1").arg(m_workspaces.size() + 1) : trimmedName;
    ws.icon = icon.trimmed();
    ws.accent = (accent.isValid() && accent.alpha() > 0) ? accent : QColor();
    ws.lastActiveTabId = -1;
    ws.profileKey = ws.id;

    m_workspaces.append(ws);
    emit workspacesChanged();
    return ws.id;
}

void TabManager::migrateLegacySpaceAutomationKeys()
{
    auto* cfg = effectiveConfig();
    if (!cfg)
        return;
    QStringList const configuredKeys = cfg->configuredAutomationSpaceKeys();
    if (configuredKeys.isEmpty())
        return;

    QSet<QString> existingIds;
    for (WorkspaceEntry const& ws : m_workspaces)
        existingIds.insert(ws.id);

    for (WorkspaceEntry const& ws : m_workspaces) {
        if (configuredKeys.contains(ws.id))
            continue;
        QString const slug = RavelConfig::slugifySpaceName(ws.name);
        if (slug.isEmpty() || slug == ws.id || existingIds.contains(slug))
            continue;
        if (configuredKeys.contains(slug))
            cfg->migrateSpaceAutomationPolicy(slug, ws.id);
    }
}

bool TabManager::hasAutomationSpace() const
{
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id))
            return true;
    }
    return false;
}

bool TabManager::isAutomationSpaceEffectivelyEnabled() const
{
    auto* cfg = effectiveConfig();
    return cfg && cfg->automationEnabled() && cfg->automationSpaceEnabled();
}

int TabManager::visibleWorkspaceCount() const
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    int count = 0;
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        ++count;
    }
    return count;
}

QString TabManager::ensureAutomationSpace()
{
    for (WorkspaceEntry& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id)) {
            bool iconHealed = false;
            if (ws.icon == QStringLiteral("sparkle")) {
                ws.icon.clear();
                iconHealed = true;
            }
            if (auto* cfg = effectiveConfig(); cfg && !cfg->rawSpaceAutomationPolicy(ws.id).has_value())
                cfg->configureAutomationSpaceDefaults(ws.id);
            if (iconHealed) {
                emit workspacesChanged();
                scheduleSessionSave();
            }
            return ws.id;
        }
    }

    WorkspaceEntry ws;
    ws.id = QStringLiteral("automation");
    ws.name = QStringLiteral("Automation");
    ws.icon = QString();
    ws.accent = QColor(QStringLiteral("#7AA2F7"));
    ws.lastActiveTabId = -1;
    ws.profileKey = ws.id;

    // Configure Automation defaults BEFORE emitting workspacesChanged() so newly-created
    // SettingsAutomation Space cards immediately render Read-only + allow_agent_auth = true.
    if (auto* cfg = effectiveConfig())
        cfg->configureAutomationSpaceDefaults(ws.id);

    m_workspaces.append(ws);
    emit workspacesChanged();
    scheduleSessionSave();
    return ws.id;
}

bool TabManager::updateWorkspace(QString const& id, QString const& name, QString const& icon, QColor const& accent)
{
    auto* ws = mutableWorkspaceById(id);
    if (!ws)
        return false;

    // Migrate any legacy name-keyed automation entry for the previous name to this Space's ID
    // before changing the display name so neither this Space nor any future Space loses/inherits policy (S6/S7).
    if (auto* cfg = effectiveConfig()) {
        QString const oldSlug = RavelConfig::slugifySpaceName(ws->name);
        if (!oldSlug.isEmpty() && oldSlug != ws->id && !cfg->rawSpaceAutomationPolicy(ws->id).has_value()) {
            bool collidesWithId = false;
            for (WorkspaceEntry const& other : m_workspaces) {
                if (other.id == oldSlug) {
                    collidesWithId = true;
                    break;
                }
            }
            if (!collidesWithId)
                cfg->migrateSpaceAutomationPolicy(oldSlug, ws->id);
        }
    }

    QString const trimmedName = name.trimmed();
    if (!trimmedName.isEmpty())
        ws->name = trimmedName;
    ws->icon = icon.trimmed();
    ws->accent = (accent.isValid() && accent.alpha() > 0) ? accent : QColor();

    emit workspacesChanged();
    if (id == m_currentWorkspaceId)
        emit activeWorkspaceChanged();
    emit structureChanged();
    return true;
}

bool TabManager::deleteWorkspace(QString const& id)
{
    if (m_workspaces.size() <= 1)
        return false;
    int const wsIdx = findWorkspaceIndexById(id);
    if (wsIdx < 0)
        return false;

    // Never allow deleting the last non-automation user Space (even while the dedicated
    // Automation Space is visible), so disabling Automation can never strand the user.
    if (!isAutomationWorkspace(id) && nonAutomationWorkspaceCount() <= 1)
        return false;

    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    QString fallbackVisibleId;
    for (int i = 0; i < m_workspaces.size(); ++i) {
        if (i == wsIdx)
            continue;
        WorkspaceEntry const& candidate = m_workspaces.at(i);
        if (isAutomationWorkspace(candidate.id) && !autoSpaceVisible)
            continue;
        if (fallbackVisibleId.isEmpty() || !isAutomationWorkspace(candidate.id)) {
            fallbackVisibleId = candidate.id;
            if (!isAutomationWorkspace(candidate.id))
                break;
        }
    }

    // I-2: Invalidate any pending workspace-move undo before deleting a Space.
    dismissWorkspaceMoveUndo();

    if (id == m_currentWorkspaceId) {
        if (!fallbackVisibleId.isEmpty()) {
            switchWorkspace(fallbackVisibleId);
        } else {
            int const nextIdx = (wsIdx > 0) ? (wsIdx - 1) : 1;
            switchWorkspace(m_workspaces.at(nextIdx).id);
        }
    }

    // Reassign any surviving global Essential tabs/stacks that carried this workspaceId
    // to a live Space so they never hold a deleted workspaceId.
    QString liveFallbackWsId = m_currentWorkspaceId;
    if (liveFallbackWsId.isEmpty() || liveFallbackWsId == id) {
        for (WorkspaceEntry const& ws : m_workspaces) {
            if (ws.id != id) {
                liveFallbackWsId = ws.id;
                break;
            }
        }
    }
    if (!liveFallbackWsId.isEmpty()) {
        for (TabStackEntry& st : m_stacks) {
            if (st.isEssential && st.workspaceId == id)
                st.workspaceId = liveFallbackWsId;
        }
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == id) {
                m_tabs[i].workspaceId = liveFallbackWsId;
                emitRowDataChanged(i, { WorkspaceIdRole, WorkspaceProfileKeyRole, WorkspaceSandboxedRole });
            }
        }
    }

    // Remove Pinned stacks, split groups, and groups scoped to the deleted workspace.
    m_stacks.erase(
        std::remove_if(m_stacks.begin(), m_stacks.end(), [&](TabStackEntry const& st) {
            return !st.isEssential && st.workspaceId == id;
        }),
        m_stacks.end());
    m_splitGroups.erase(
        std::remove_if(m_splitGroups.begin(), m_splitGroups.end(), [&](SplitGroupEntry const& sg) {
            return sg.workspaceId == id;
        }),
        m_splitGroups.end());
    m_groups.erase(
        std::remove_if(m_groups.begin(), m_groups.end(), [&](TabGroupEntry const& g) {
            return g.workspaceId == id;
        }),
        m_groups.end());

    // Close non-Essential tabs belonging to the deleted workspace.
    QVector<int> rowsToRemove;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (!m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == id)
            rowsToRemove.append(i);
    }
    for (int idx = static_cast<int>(rowsToRemove.size()) - 1; idx >= 0; --idx) {
        int const row = rowsToRemove.at(idx);
        int const tabId = m_tabs.at(row).id;
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();
        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        emit tabClosed(tabId);
    }
    if (!rowsToRemove.isEmpty())
        emit countChanged();

    // The active tab can live in a Space that is not on screen (an API move or undo): if it
    // was closed with the deleted Space, pick a new one in the Space on screen (RAV-56 bug 10).
    if (m_activeTabId >= 0 && tabById(m_activeTabId) == nullptr) {
        m_activeTabId = -1;
        emit activeTabChanged();
        emit activeTabStateChanged();
        activateFallbackOnScreen();
    }

    // Remove archived entries belonging to deleted workspace.
    qsizetype const archivedBefore = m_archivedTabs.size();
    m_archivedTabs.erase(
        std::remove_if(m_archivedTabs.begin(), m_archivedTabs.end(), [&](ArchivedTabEntry const& entry) {
            return entry.workspaceId == id;
        }),
        m_archivedTabs.end());
    if (m_archivedTabs.size() != archivedBefore)
        emit archiveChanged();

    int const removeWsIdx = findWorkspaceIndexById(id);
    if (removeWsIdx >= 0)
        m_workspaces.remove(removeWsIdx);

    if (auto* cfg = effectiveConfig())
        cfg->removeSpaceAutomationPolicy(id);

    emit workspacesChanged();
    emit activeWorkspaceChanged();
    emit structureChanged();
    return true;
}

bool TabManager::requestDeleteWorkspace(QString const& id)
{
    if (m_workspaces.size() <= 1 || findWorkspaceIndexById(id) < 0)
        return false;
    if (!isAutomationWorkspace(id) && nonAutomationWorkspaceCount() <= 1)
        return false;

    QVector<int> candidateIds;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == id)
            candidateIds.append(tab.id);
    }

    QPointer<TabManager> safeThis(this);
    return requestBulkClose(candidateIds, [safeThis, id]() {
        if (safeThis)
            safeThis->deleteWorkspace(id);
    });
}

bool TabManager::switchWorkspace(QString const& id)
{
    if (id.isEmpty() || findWorkspaceIndexById(id) < 0)
        return false;
    if (isAutomationWorkspace(id) && !isAutomationSpaceEffectivelyEnabled())
        return false;
    if (m_currentWorkspaceId == id)
        return true;

    if (m_activeTabId >= 0)
        exitTabHtmlFullscreen(m_activeTabId);

    removeUntouchedDraftTabs();

    // Save outgoing workspace's last active non-Essential tab.
    if (auto const* active = tabById(m_activeTabId); active && !active->isEssential && !active->isDraftTab && active->workspaceId == m_currentWorkspaceId) {
        if (auto* prevWs = mutableWorkspaceById(m_currentWorkspaceId))
            prevWs->lastActiveTabId = active->id;
    }

    m_currentWorkspaceId = id;
    m_previousVisitedTabId = -1;
    dismissWorkspaceMoveUndo();
    clearSpaceAttention(id);
    emit activeWorkspaceChanged();
    emit workspacesChanged();
    emit startPageShortcutsChanged();

    // RAV-67: Activate incoming workspace's lastActiveTabId or MRU tab ONLY if already awake
    // and not in a collapsed folder; never wake a sleeping tab on Space switch.
    int targetTabId = -1;
    QSet<int> const otherWindowTabs = activeTabIdsInOtherWindows(QStringLiteral("main"));
    if (auto const* nextWs = workspaceById(id); nextWs && nextWs->lastActiveTabId >= 0) {
        if (auto const* t = tabById(nextWs->lastActiveTabId);
            t && !t->isEssential && !t->isDraftTab && t->workspaceId == id
            && isTabAwake(*t) && !isTabInCollapsedFolder(*t) && !otherWindowTabs.contains(t->id)) {
            targetTabId = t->id;
        }
    }
    if (targetTabId < 0)
        targetTabId = pickNextTabId(id, {}, -1, QStringLiteral("main"), /*allowEssentials=*/false);
    if (targetTabId < 0 && isAutomationWorkspace(id)) {
        // Live Peek into Automation Space: show the newest awake agent tab instead of a Start Page,
        // while still never waking any sleeping tab.
        qint64 bestStamp = 0;
        for (auto const& t : m_tabs) {
            if (t.isEssential || t.isDraftTab || t.workspaceId != id)
                continue;
            if (!isTabAwake(t) || isTabInCollapsedFolder(t) || otherWindowTabs.contains(t.id))
                continue;
            if (t.lastActivatedMs >= bestStamp) {
                bestStamp = t.lastActivatedMs;
                targetTabId = t.id;
            }
        }
    }

    if (targetTabId >= 0) {
        activateTab(targetTabId);
    } else {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/true);
    }
    return true;
}

bool TabManager::switchWorkspaceByIndex(int index)
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    QStringList visibleIds;
    visibleIds.reserve(m_workspaces.size());
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        visibleIds.append(ws.id);
    }
    if (index < 0 || index >= visibleIds.size())
        return false;
    return switchWorkspace(visibleIds.at(index));
}

void TabManager::nextWorkspace()
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    QStringList visibleIds;
    visibleIds.reserve(m_workspaces.size());
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        visibleIds.append(ws.id);
    }
    if (visibleIds.size() <= 1)
        return;
    int const idx = static_cast<int>(visibleIds.indexOf(m_currentWorkspaceId));
    if (idx < 0) {
        switchWorkspace(visibleIds.first());
        return;
    }
    switchWorkspace(visibleIds.at((idx + 1) % visibleIds.size()));
}

void TabManager::previousWorkspace()
{
    bool const autoSpaceVisible = isAutomationSpaceEffectivelyEnabled();
    QStringList visibleIds;
    visibleIds.reserve(m_workspaces.size());
    for (WorkspaceEntry const& ws : m_workspaces) {
        if (isAutomationWorkspace(ws.id) && !autoSpaceVisible)
            continue;
        visibleIds.append(ws.id);
    }
    if (visibleIds.size() <= 1)
        return;
    int const idx = static_cast<int>(visibleIds.indexOf(m_currentWorkspaceId));
    int const n = static_cast<int>(visibleIds.size());
    if (idx < 0) {
        switchWorkspace(visibleIds.first());
        return;
    }
    switchWorkspace(visibleIds.at((idx - 1 + n) % n));
}

// ============================================================================
// Today Tab Auto-Archive (§4.4)
// ============================================================================

qint64 TabManager::archiveThresholdMsForSetting(QString const& archiveAfter)
{
    if (archiveAfter == QStringLiteral("12h"))
        return 12LL * kHourMs;
    if (archiveAfter == QStringLiteral("24h"))
        return 24LL * kHourMs;
    if (archiveAfter == QStringLiteral("7d"))
        return 7LL * kDayMs;
    if (archiveAfter == QStringLiteral("30d"))
        return 30LL * kDayMs;
    return -1;
}

void TabManager::computeArchiveWarning(
    TabEntry const& tab,
    qint64 nowMs,
    qreal& outFraction,
    int& outMinutesRemaining) const
{
    outFraction = 0.0;
    outMinutesRemaining = -1;

    if (tab.isEssential || tab.isPinned)
        return;

    auto* cfg = effectiveConfig();
    qint64 const thresholdMs = archiveThresholdMsForSetting(cfg ? cfg->archiveAfter() : QStringLiteral("12h"));
    if (thresholdMs <= 0)
        return;

    qint64 const elapsed = std::max<qint64>(0, nowMs - tab.lastActiveMs);
    qint64 const remaining = thresholdMs - elapsed;
    if (remaining <= 0 || remaining > kHourMs)
        return;

    if (isProtectedFromAutoArchive(tab, activeSplitGroupId()))
        return;

    outMinutesRemaining = std::clamp(static_cast<int>(std::ceil(static_cast<double>(remaining) / 60000.0)), 1, 60);
    outFraction = std::clamp(1.0 - (static_cast<double>(remaining) / static_cast<double>(kHourMs)), 0.01, 1.0);
}

bool TabManager::isProtectedFromAutoArchive(TabEntry const& tab, QString const& activeSplitId) const
{
    if (tab.id == m_activeTabId || tab.isAudible || tab.isInPip || tab.agentActive || tab.agentBusy)
        return true;
    if (m_pendingTabCloses.contains(tab.id))
        return true;
    if ((m_quitPhase == QuitPhase::Preflight || m_quitPhase == QuitPhase::Draining)
        && (m_quitCurrentTabId == tab.id || m_quitPreflightQueue.contains(tab.id) || m_quitDrainingTabs.contains(tab.id))) {
        return true;
    }
    if (!activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId)
        return true;
    if (DownloadGuard::instance()->hasActiveDownloadForTab(tab.id))
        return true;
    if (tab.webView
        && (DownloadGuard::instance()->promptPending(tab.webView)
            || tab.webView->pasteConfirmationPending()
            || tab.webView->beforeUnloadPending())) {
        return true;
    }

    quint32 rawBlockers = DiscardBlocker::None;
    if (m_discardBlockersHookForTesting)
        rawBlockers = m_discardBlockersHookForTesting(tab.id);
    else if (tab.isLoaded && tab.webView && tab.webView->hasLivePageView())
        rawBlockers = tab.webView->discardBlockers(DiscardReason::Inactivity);

    return (DiscardBlocker::relevant(rawBlockers)
               & ~quint32(DiscardBlocker::MayShowNotifications | DiscardBlocker::Loading))
        != DiscardBlocker::None;
}

int TabManager::runAutoArchivePass(qint64 nowMs)
{
    qint64 const now = (nowMs >= 0) ? nowMs : QDateTime::currentMSecsSinceEpoch();

    auto* cfg = effectiveConfig();
    QString const setting = cfg ? cfg->archiveAfter() : QStringLiteral("12h");
    qint64 const thresholdMs = archiveThresholdMsForSetting(setting);
    if (thresholdMs <= 0)
        return 0;

    // Track per-workspace Today order so Undo restores exact relative order.
    QHash<QString, int> todayOrderCounter;
    QVector<int> rowsToArchive;
    QVector<ArchivedTabEntry> newEntries;

    QString const activeSplitId = activeSplitGroupId();
    for (int i = 0; i < m_tabs.size(); ++i) {
        TabEntry const& tab = m_tabs.at(i);
        if (tab.isEssential || tab.isPinned)
            continue;
        int const orderInWorkspace = todayOrderCounter[tab.workspaceId]++;
        if (isProtectedFromAutoArchive(tab, activeSplitId))
            continue;
        if ((now - tab.lastActiveMs) < thresholdMs)
            continue;

        rowsToArchive.append(i);
        // Idle internal pages (e.g. Settings) close cleanly without entering the Archive (§3.1).
        if (!tab.internalPage.isEmpty())
            continue;

        ArchivedTabEntry archived;
        archived.archiveId = QStringLiteral("archive-%1").arg(m_nextArchiveId++);
        archived.title = tab.title;
        archived.url = tab.url;
        archived.faviconSource = tab.faviconSource;
        archived.groupId = tab.groupId;
        archived.workspaceId = tab.workspaceId;
        archived.sandboxed = isWorkspaceSandboxed(tab.workspaceId);
        archived.archivedAtMs = now;
        archived.originalTodayOrder = orderInWorkspace;
        newEntries.append(archived);
    }

    if (rowsToArchive.isEmpty())
        return 0;

    for (int idx = static_cast<int>(rowsToArchive.size()) - 1; idx >= 0; --idx) {
        int const row = rowsToArchive.at(idx);
        int const tabId = m_tabs.at(row).id;
        if (!m_tabs.at(row).splitGroupId.isEmpty())
            removeTabFromSplitInternal(tabId);
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();

        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        emit tabClosed(tabId);
    }

    if (!newEntries.isEmpty()) {
        m_lastArchivedIds.clear();
        m_lastArchiveReason = QStringLiteral("archived");
        for (auto const& entry : newEntries) {
            m_archivedTabs.append(entry);
            m_lastArchivedIds.append(entry.archiveId);
        }
        m_archiveNoticeTimer.start();
    }

    emit countChanged();
    emit workspacesChanged();
    if (!newEntries.isEmpty()) {
        emit archiveChanged();
        emit archiveNoticeChanged();
    }
    if (activeSplitGroupId() != activeSplitId)
        emit activeTabStateChanged();
    emit structureChanged();
    return static_cast<int>(newEntries.size());
}

int TabManager::undoLastArchive()
{
    if (m_lastArchivedIds.isEmpty())
        return 0;

    m_archiveNoticeTimer.stop();
    QStringList const idsToRestore = m_lastArchivedIds;
    m_lastArchivedIds.clear();

    QVector<ArchivedTabEntry> batch;
    for (QString const& id : idsToRestore) {
        for (int i = 0; i < m_archivedTabs.size(); ++i) {
            if (m_archivedTabs.at(i).archiveId == id) {
                batch.append(m_archivedTabs.at(i));
                m_archivedTabs.remove(i);
                break;
            }
        }
    }

    // Sort by originalTodayOrder ascending so inserting in sequence reproduces original order.
    std::stable_sort(batch.begin(), batch.end(), [](ArchivedTabEntry const& a, ArchivedTabEntry const& b) {
        if (a.workspaceId != b.workspaceId)
            return a.workspaceId < b.workspaceId;
        return a.originalTodayOrder < b.originalTodayOrder;
    });

    int restored = 0;
    for (auto const& entry : batch) {
        // Compute target index in m_tabs corresponding to originalTodayOrder among Today tabs of entry.workspaceId.
        int insertAt = static_cast<int>(m_tabs.size());
        int seenTodayInWs = 0;
        for (int i = 0; i < m_tabs.size(); ++i) {
            TabEntry const& t = m_tabs.at(i);
            if (!t.isEssential && !t.isPinned && t.workspaceId == entry.workspaceId) {
                if (seenTodayInWs == entry.originalTodayOrder) {
                    insertAt = i;
                    break;
                }
                ++seenTodayInWs;
            }
        }

        CreateTabOptions opts;
        opts.url = entry.url;
        opts.activate = false;
        opts.insertIndex = insertAt;
        opts.isPinned = false;
        opts.isEssential = false;
        opts.workspaceId = workspaceById(entry.workspaceId) ? entry.workspaceId : m_currentWorkspaceId;
        if (!entry.groupId.isEmpty()) {
            if (auto const* grp = groupById(entry.groupId);
                grp && !grp->isPinned && grp->workspaceId == opts.workspaceId) {
                opts.groupId = entry.groupId;
            }
        }
        opts.titleOverride = entry.title;
        opts.faviconOverride = entry.faviconSource;
        createTabInternal(opts);
        ++restored;
    }

    emit archiveChanged();
    emit archiveNoticeChanged();
    emit structureChanged();
    return restored;
}

int TabManager::restoreArchivedTab(QString const& archiveId)
{
    int foundIdx = -1;
    for (int i = 0; i < m_archivedTabs.size(); ++i) {
        if (m_archivedTabs.at(i).archiveId == archiveId) {
            foundIdx = i;
            break;
        }
    }
    if (foundIdx < 0)
        return -1;

    ArchivedTabEntry const entry = m_archivedTabs.at(foundIdx);
    m_archivedTabs.remove(foundIdx);
    bool const noticeAffected = m_lastArchivedIds.removeAll(archiveId) > 0;

    QString const targetWorkspace = workspaceById(entry.workspaceId) ? entry.workspaceId : m_currentWorkspaceId;
    if (targetWorkspace != m_currentWorkspaceId)
        switchWorkspace(targetWorkspace);

    // Top of Today in the target workspace (right after Pinned/Essential tabs).
    int insertAt = 0;
    while (insertAt < m_tabs.size() && (m_tabs.at(insertAt).isEssential || m_tabs.at(insertAt).isPinned))
        ++insertAt;

    CreateTabOptions opts;
    opts.url = entry.url;
    opts.activate = true;
    opts.insertIndex = insertAt;
    opts.isPinned = false;
    opts.isEssential = false;
    opts.workspaceId = targetWorkspace;
    if (!entry.groupId.isEmpty()) {
        if (auto const* grp = groupById(entry.groupId);
            grp && !grp->isPinned && grp->workspaceId == targetWorkspace) {
            opts.groupId = entry.groupId;
        }
    }
    opts.titleOverride = entry.title;
    opts.faviconOverride = entry.faviconSource;
    int const restoredId = createTabInternal(opts);

    emit archiveChanged();
    if (noticeAffected)
        emit archiveNoticeChanged();
    emit structureChanged();
    return restoredId;
}

bool TabManager::forgetArchivedTab(QString const& archiveId)
{
    for (int i = 0; i < m_archivedTabs.size(); ++i) {
        if (m_archivedTabs.at(i).archiveId == archiveId) {
            m_archivedTabs.remove(i);
            bool const noticeAffected = m_lastArchivedIds.removeAll(archiveId) > 0;
            emit archiveChanged();
            if (noticeAffected)
                emit archiveNoticeChanged();
            emit structureChanged();
            return true;
        }
    }
    return false;
}

void TabManager::dismissArchiveNotice()
{
    m_archiveNoticeTimer.stop();
    if (m_lastArchivedIds.isEmpty())
        return;
    m_lastArchivedIds.clear();
    emit archiveNoticeChanged();
    emit structureChanged();
}

QVariantList TabManager::archivedTabs(QString const& filterQuery) const
{
    QString const needle = filterQuery.trimmed().toLower();

    QVector<ArchivedTabEntry const*> matching;
    matching.reserve(m_archivedTabs.size());
    for (auto const& entry : m_archivedTabs) {
        if (!needle.isEmpty()) {
            if (!entry.title.toLower().contains(needle) && !entry.url.toLower().contains(needle))
                continue;
        }
        matching.append(&entry);
    }

    std::stable_sort(matching.begin(), matching.end(), [](ArchivedTabEntry const* a, ArchivedTabEntry const* b) {
        return a->archivedAtMs > b->archivedAtMs;
    });

    QDate const todayDate = QDate::currentDate();
    QDate const yesterdayDate = todayDate.addDays(-1);

    QVariantList result;
    result.reserve(matching.size());
    for (auto const* entry : matching) {
        QDateTime const dt = QDateTime::fromMSecsSinceEpoch(entry->archivedAtMs);
        QDate const d = dt.date();
        QString dayGroup;
        if (d == todayDate)
            dayGroup = QStringLiteral("Today");
        else if (d == yesterdayDate)
            dayGroup = QStringLiteral("Yesterday");
        else
            dayGroup = dt.toString(QStringLiteral("ddd MMM d"));

        QVariantMap item;
        item.insert(QStringLiteral("archiveId"), entry->archiveId);
        item.insert(QStringLiteral("title"), entry->title);
        item.insert(QStringLiteral("url"), entry->url);
        item.insert(QStringLiteral("faviconSource"), entry->faviconSource);
        item.insert(QStringLiteral("workspaceId"), entry->workspaceId);
        item.insert(QStringLiteral("archivedAtMs"), entry->archivedAtMs);
        item.insert(QStringLiteral("sandboxed"), entry->sandboxed);
        item.insert(QStringLiteral("dayGroup"), dayGroup);
        item.insert(QStringLiteral("timeLabel"), dt.toString(QStringLiteral("HH:mm")));
        result.append(item);
    }
    return result;
}

// ============================================================================
// Tab Groups (§2.6 & §4.1)
// ============================================================================

QString TabManager::createGroup(
    QString const& name,
    bool isPinned,
    QColor const& color,
    QString const& parentGroupId)
{
    return createGroupInWorkspace(name, isPinned, color, parentGroupId, m_currentWorkspaceId);
}

QString TabManager::createGroupInWorkspace(
    QString const& name,
    bool isPinned,
    QColor const& color,
    QString const& parentGroupId,
    QString const& workspaceId)
{
    bool resolvedPinned = isPinned;
    QString resolvedWorkspace = (!workspaceId.isEmpty() && workspaceById(workspaceId))
        ? workspaceId
        : m_currentWorkspaceId;

    if (!parentGroupId.isEmpty()) {
        auto const* parent = groupById(parentGroupId);
        // Reject unknown parent or nesting deeper than 2 levels (§2.6).
        if (!parent || !parent->parentGroupId.isEmpty())
            return {};
        resolvedPinned = parent->isPinned;
        resolvedWorkspace = parent->workspaceId;
    }

    QString const trimmed = name.trimmed();
    TabGroupEntry group;
    group.id = QStringLiteral("group-%1").arg(m_nextGroupId++);
    group.name = trimmed.isEmpty() ? QStringLiteral("New Group") : trimmed;
    group.color = color;
    group.isPinned = resolvedPinned;
    group.isExpanded = true;
    group.parentGroupId = parentGroupId;
    group.workspaceId = resolvedWorkspace;

    m_groups.append(group);
    emit structureChanged();
    return group.id;
}

bool TabManager::renameGroup(QString const& groupId, QString const& newName)
{
    QString const trimmed = newName.trimmed();
    if (trimmed.isEmpty())
        return false;
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    if (grp->name == trimmed)
        return true;
    grp->name = trimmed;
    emit structureChanged();
    return true;
}

bool TabManager::setGroupColor(QString const& groupId, QColor const& color)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    QColor const normalized = (color.isValid() && color.alpha() > 0) ? color : QColor();
    if (grp->color == normalized)
        return true;
    grp->color = normalized;
    emit structureChanged();
    return true;
}

bool TabManager::toggleGroupExpanded(QString const& groupId)
{
    auto const* grp = groupById(groupId);
    if (!grp)
        return false;
    return setGroupExpanded(groupId, !grp->isExpanded);
}

bool TabManager::setGroupExpanded(QString const& groupId, bool expanded)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    if (expanded) {
        if (grp->isExpanded && grp->collapsedKeptTabIds.isEmpty())
            return true;
        grp->isExpanded = true;
        grp->collapsedKeptTabIds.clear();
        emit structureChanged();
        return true;
    }

    QString const collapsedMode = effectiveConfig()
        ? effectiveConfig()->collapsedGroupShows()
        : QStringLiteral("active");
    QVector<int> nextKept = (collapsedMode == QStringLiteral("none"))
        ? QVector<int>{}
        : activeTabIdsInGroupSubtree(groupId);
    if (!grp->isExpanded && grp->collapsedKeptTabIds == nextKept)
        return true;
    grp->isExpanded = false;
    grp->collapsedKeptTabIds = std::move(nextKept);
    emit structureChanged();
    return true;
}

bool TabManager::setGroupViewMode(QString const& groupId, QString const& mode)
{
    bool valid = false;
    QString const normalized = normalizeGroupViewMode(mode, &valid);
    if (!valid)
        return false;
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    if (grp->viewMode == normalized)
        return true;
    grp->viewMode = normalized;
    emit structureChanged();
    return true;
}

bool TabManager::toggleGroupViewMode(QString const& groupId)
{
    auto const* grp = groupById(groupId);
    if (!grp)
        return false;
    return setGroupViewMode(
        groupId,
        grp->viewMode == QLatin1String("grid") ? QStringLiteral("list") : QStringLiteral("grid"));
}

QString TabManager::groupViewMode(QString const& groupId) const
{
    auto const* grp = groupById(groupId);
    return grp ? grp->viewMode : QString();
}

bool TabManager::setGroupPinned(QString const& groupId, bool pinned)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;

    QSet<QString> affectedGroupIds;
    affectedGroupIds.insert(groupId);
    for (auto const& candidate : m_groups) {
        if (candidate.parentGroupId == groupId)
            affectedGroupIds.insert(candidate.id);
    }

    if (!grp->parentGroupId.isEmpty()) {
        if (auto const* parent = groupById(grp->parentGroupId); parent && parent->isPinned != pinned)
            grp->parentGroupId.clear();
    }

    for (auto& g : m_groups) {
        if (affectedGroupIds.contains(g.id))
            g.isPinned = pinned;
    }

    for (auto& sg : m_splitGroups) {
        if (affectedGroupIds.contains(sg.groupId))
            sg.isPinned = pinned;
    }

    for (int i = 0; i < m_tabs.size(); ++i) {
        if (affectedGroupIds.contains(m_tabs[i].groupId) && m_tabs[i].isPinned != pinned) {
            if (!pinned && !m_tabs[i].stackId.isEmpty())
                removeTabFromStackInternal(m_tabs[i].id, /*insertBesideInEssentials=*/false);
            m_tabs[i].isPinned = pinned;
            emitRowDataChanged(i, { IsPinnedRole });
        }
    }

    emit structureChanged();
    return true;
}

bool TabManager::closeGroup(QString const& groupId)
{
    if (findGroupIndexById(groupId) < 0)
        return false;

    QSet<QString> closingGroups;
    closingGroups.insert(groupId);
    for (auto const& g : m_groups) {
        if (g.parentGroupId == groupId)
            closingGroups.insert(g.id);
    }

    m_groups.erase(
        std::remove_if(m_groups.begin(), m_groups.end(), [&](TabGroupEntry const& g) {
            return closingGroups.contains(g.id);
        }),
        m_groups.end());

    QVector<int> memberRows;
    bool closedActive = false;
    int firstClosedRow = -1;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (closingGroups.contains(m_tabs.at(i).groupId)) {
            if (firstClosedRow < 0)
                firstClosedRow = i;
            if (m_tabs.at(i).id == m_activeTabId)
                closedActive = true;
            memberRows.append(i);
        }
    }

    for (int idx = static_cast<int>(memberRows.size()) - 1; idx >= 0; --idx) {
        int const row = memberRows.at(idx);
        int const tabId = m_tabs.at(row).id;
        if (!m_tabs.at(row).splitGroupId.isEmpty())
            removeTabFromSplitInternal(tabId);
        if (!m_tabs.at(row).stackId.isEmpty())
            removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();

        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        emit tabClosed(tabId);
    }

    if (!memberRows.isEmpty())
        emit countChanged();
    emit workspacesChanged();

    if (m_tabs.isEmpty()) {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/false);
        return true;
    }

    if (closedActive) {
        showNextAfterLeaving();
    } else {
        emit structureChanged();
    }

    return true;
}

bool TabManager::requestCloseGroup(QString const& groupId)
{
    if (findGroupIndexById(groupId) < 0)
        return false;

    QSet<QString> closingGroups;
    closingGroups.insert(groupId);
    for (auto const& g : m_groups) {
        if (g.parentGroupId == groupId)
            closingGroups.insert(g.id);
    }

    QVector<int> candidateIds;
    for (auto const& tab : m_tabs) {
        if (closingGroups.contains(tab.groupId))
            candidateIds.append(tab.id);
    }

    QPointer<TabManager> safeThis(this);
    return requestBulkClose(candidateIds, [safeThis, groupId]() {
        if (safeThis)
            safeThis->closeGroup(groupId);
    });
}

QString TabManager::addTabToNewGroup(int tabId, QString const& name)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return {};

    if (m_tabs.at(row).isEssential)
        setTabEssential(tabId, false);

    int const updatedRow = findIndexById(tabId);
    if (updatedRow < 0)
        return {};

    if (!m_tabs.at(updatedRow).stackId.isEmpty())
        removeTabFromStackInternal(tabId, /*insertBesideInEssentials=*/false);

    // Tab Groups live above the dashed divider as Pinned folders (Ardia / Zen layout).
    // Create the group in the tab's own Space (RAV-47 §2.4).
    QString const tabWorkspaceId = m_tabs.at(updatedRow).workspaceId;
    QString const groupId = createGroupInWorkspace(name, /*isPinned=*/true, QColor(), QString(), tabWorkspaceId);
    if (groupId.isEmpty())
        return {};

    int const finalRow = findIndexById(tabId);
    if (finalRow < 0)
        return {};

    // If tab belongs to a split group, move ALL panes together into the new pinned folder (RAV-29).
    QString const splitId = m_tabs.at(finalRow).splitGroupId;
    if (!splitId.isEmpty()) {
        if (m_pinnedCollapsed && tabWorkspaceId == m_currentWorkspaceId) {
            m_pinnedCollapsed = false;
            emit pinnedCollapsedChanged();
        }
        setSplitGroupFolder(splitId, groupId);
        return groupId;
    }

    m_tabs[finalRow].isPinned = true;
    m_tabs[finalRow].groupId = groupId;
    emitRowDataChanged(finalRow, { IsPinnedRole, GroupIdRole });

    if (m_pinnedCollapsed && tabWorkspaceId == m_currentWorkspaceId) {
        m_pinnedCollapsed = false;
        emit pinnedCollapsedChanged();
    }

    emit structureChanged();
    return groupId;
}

QVariantList TabManager::groupsForPicker(QString const& workspaceId) const
{
    QString const targetWs = workspaceId.isEmpty() ? m_currentWorkspaceId : workspaceId;
    QVariantList result;
    for (auto const& g : m_groups) {
        if (g.workspaceId != targetWs)
            continue;
        QVariantMap item;
        item.insert(QStringLiteral("groupId"), g.id);
        item.insert(QStringLiteral("name"), g.name);
        item.insert(QStringLiteral("color"), (g.color.isValid() && g.color.alpha() > 0) ? g.color : QColor(0, 0, 0, 0));
        item.insert(QStringLiteral("isPinned"), g.isPinned);
        item.insert(QStringLiteral("parentGroupId"), g.parentGroupId);
        item.insert(QStringLiteral("viewMode"), g.viewMode);
        result.append(item);
    }
    return result;
}

QString TabManager::groupWorkspaceId(QString const& groupId) const
{
    auto const* grp = groupById(groupId);
    return grp ? grp->workspaceId : QString();
}

QString TabManager::workspaceNameForId(QString const& workspaceId) const
{
    auto const* ws = workspaceById(workspaceId);
    return ws ? ws->name : QString();
}

QColor TabManager::workspaceAccentForId(QString const& workspaceId) const
{
    auto const* ws = workspaceById(workspaceId);
    if (ws && ws->accent.isValid() && ws->accent.alpha() > 0)
        return ws->accent;
    auto* cfg = effectiveConfig();
    return cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));
}

int TabManager::nonAutomationWorkspaceCount() const
{
    int count = 0;
    for (auto const& ws : m_workspaces) {
        if (!isAutomationWorkspace(ws.id))
            ++count;
    }
    return count;
}

int TabManager::clearTodayTabs()
{
    return clearTodayTabsByIds(nullptr, -1);
}

bool TabManager::requestClearTodayTabs()
{
    QVector<int> candidateIds;
    QString const activeSplitId = activeSplitGroupId();
    for (auto const& tab : m_tabs) {
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.isPinned)
            continue;
        if (tab.id == m_activeTabId || tab.isAudible)
            continue;
        if (!activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId)
            continue;
        candidateIds.append(tab.id);
    }

    int const restoreActiveTabId = m_activeTabId;
    QSet<int> const targetIds(candidateIds.begin(), candidateIds.end());
    QPointer<TabManager> safeThis(this);
    return requestBulkClose(candidateIds, [safeThis, targetIds, restoreActiveTabId]() {
        if (safeThis)
            safeThis->clearTodayTabsByIds(&targetIds, restoreActiveTabId);
    });
}

int TabManager::clearTodayTabsByIds(QSet<int> const* onlyTabIds, int restoreActiveTabId)
{
    qint64 const now = QDateTime::currentMSecsSinceEpoch();
    QVector<int> rowsToArchive;
    QVector<ArchivedTabEntry> newEntries;
    int orderInWorkspace = 0;

    QString const activeSplitId = activeSplitGroupId();
    bool closedActive = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        TabEntry const& tab = m_tabs.at(i);
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.isPinned)
            continue;
        int const curOrder = orderInWorkspace++;
        if (onlyTabIds) {
            if (!onlyTabIds->contains(tab.id))
                continue;
        } else {
            // Safe Clear: never wipe the currently active tab, its split siblings, or an audible tab!
            if (tab.id == m_activeTabId || tab.isAudible)
                continue;
            if (!activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId)
                continue;
        }
        if (tab.id == m_activeTabId)
            closedActive = true;

        ArchivedTabEntry archived;
        archived.archiveId = QStringLiteral("archive-%1").arg(m_nextArchiveId++);
        archived.title = tab.title;
        archived.url = tab.url;
        archived.faviconSource = tab.faviconSource;
        archived.groupId = tab.groupId;
        archived.workspaceId = tab.workspaceId;
        archived.sandboxed = isWorkspaceSandboxed(tab.workspaceId);
        archived.archivedAtMs = now;
        archived.originalTodayOrder = curOrder;
        rowsToArchive.append(i);
        newEntries.append(archived);
    }

    int const clearedCount = static_cast<int>(rowsToArchive.size());
    if (clearedCount == 0)
        return 0;

    for (int idx = clearedCount - 1; idx >= 0; --idx) {
        int const row = rowsToArchive.at(idx);
        int const tabId = m_tabs.at(row).id;
        cancelPendingTabCloseTimer(tabId);
        if (!m_tabs.at(row).splitGroupId.isEmpty())
            removeTabFromSplitInternal(tabId);
        disconnectTabConnections(m_tabs[row]);
        if (m_tabs[row].webView)
            m_tabs[row].webView->shutdown();

        beginRemoveRows(QModelIndex(), row, row);
        m_tabs.remove(row);
        endRemoveRows();
        emit tabClosed(tabId);
    }

    // Prune now-empty unpinned Today groups (pinned folders above divider stay intact).
    m_groups.erase(
        std::remove_if(m_groups.begin(), m_groups.end(), [&](TabGroupEntry const& g) {
            if (g.workspaceId != m_currentWorkspaceId || g.isPinned)
                return false;
            for (auto const& tab : m_tabs) {
                if (tab.groupId == g.id)
                    return false;
            }
            return true;
        }),
        m_groups.end());

    m_lastArchivedIds.clear();
    m_lastArchiveReason = QStringLiteral("cleared");
    for (auto const& entry : newEntries) {
        m_archivedTabs.append(entry);
        m_lastArchivedIds.append(entry.archiveId);
    }

    m_archiveNoticeTimer.start();

    emit countChanged();
    emit workspacesChanged();
    emit archiveChanged();
    emit archiveNoticeChanged();
    if (activeSplitGroupId() != activeSplitId)
        emit activeTabStateChanged();

    if (m_tabs.isEmpty()) {
        deactivateActiveTabInternal();
        emit structureChanged();
        enterRestingStartPage(/*quiet=*/false);
    } else if (closedActive) {
        if (restoreActiveTabId >= 0 && tabById(restoreActiveTabId) != nullptr && restoreActiveTabId != m_activeTabId)
            activateTab(restoreActiveTabId);
        else
            showNextAfterLeaving();
    } else {
        emit structureChanged();
    }
    return clearedCount;
}

void TabManager::sortTodayTabs(QString const& mode)
{
    if (mode != QStringLiteral("manual")
        && mode != QStringLiteral("recent")
        && mode != QStringLiteral("domain")) {
        return;
    }

    m_todaySortMode = mode;
    if (mode == QStringLiteral("manual")) {
        emit structureChanged();
        return;
    }

    QVector<int> todayTabIds;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned)
            todayTabIds.append(tab.id);
    }

    if (todayTabIds.size() <= 1) {
        emit structureChanged();
        return;
    }

    if (mode == QStringLiteral("recent")) {
        std::stable_sort(todayTabIds.begin(), todayTabIds.end(), [&](int aId, int bId) {
            auto const* a = tabById(aId);
            auto const* b = tabById(bId);
            if (!a || !b)
                return false;
            return a->lastActivatedMs > b->lastActivatedMs;
        });
    } else if (mode == QStringLiteral("domain")) {
        std::stable_sort(todayTabIds.begin(), todayTabIds.end(), [&](int aId, int bId) {
            auto const* a = tabById(aId);
            auto const* b = tabById(bId);
            if (!a || !b)
                return false;
            QString const hostA = displayHostForUrl(a->url).toLower();
            QString const hostB = displayHostForUrl(b->url).toLower();
            if (hostA.isEmpty() != hostB.isEmpty())
                return !hostA.isEmpty();
            if (hostA != hostB)
                return hostA < hostB;
            return a->title.compare(b->title, Qt::CaseInsensitive) < 0;
        });
    }

    for (int targetPos = 0; targetPos < todayTabIds.size(); ++targetPos) {
        int const desiredId = todayTabIds.at(targetPos);

        int slotIndex = -1;
        int seenToday = 0;
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (!m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == m_currentWorkspaceId && !m_tabs.at(i).isPinned) {
                if (seenToday == targetPos) {
                    slotIndex = i;
                    break;
                }
                ++seenToday;
            }
        }
        int const currentIndex = findIndexById(desiredId);
        if (slotIndex < 0 || currentIndex < 0 || currentIndex == slotIndex)
            continue;

        int const destRow = (currentIndex < slotIndex) ? (slotIndex + 1) : slotIndex;
        beginMoveRows(QModelIndex(), currentIndex, currentIndex, QModelIndex(), destRow);
        m_tabs.move(currentIndex, slotIndex);
        endMoveRows();
    }

    emit structureChanged();
}

QString TabManager::tidyGroupNameForHost(QString const& normalizedHost)
{
    if (normalizedHost == QStringLiteral("github.com"))
        return QStringLiteral("GitHub");
    if (normalizedHost == QStringLiteral("youtube.com"))
        return QStringLiteral("YouTube");
    if (normalizedHost == QStringLiteral("gitlab.com"))
        return QStringLiteral("GitLab");
    if (normalizedHost == QStringLiteral("nixos.org"))
        return QStringLiteral("NixOS");
    if (normalizedHost == QStringLiteral("stackoverflow.com"))
        return QStringLiteral("Stack Overflow");
    if (normalizedHost == QStringLiteral("reddit.com"))
        return QStringLiteral("Reddit");
    if (normalizedHost == QStringLiteral("kagi.com"))
        return QStringLiteral("Kagi");
    if (normalizedHost == QStringLiteral("amazon.com"))
        return QStringLiteral("Amazon");
    if (normalizedHost == QStringLiteral("nullbee.com"))
        return QStringLiteral("NullBee");
    if (normalizedHost == QStringLiteral("linear.app"))
        return QStringLiteral("Linear");
    if (normalizedHost == QStringLiteral("twitch.tv"))
        return QStringLiteral("Twitch");
    if (normalizedHost == QStringLiteral("news.ycombinator.com"))
        return QStringLiteral("Hacker News");
    if (normalizedHost == QStringLiteral("wikipedia.org") || normalizedHost.endsWith(QStringLiteral(".wikipedia.org")))
        return QStringLiteral("Wikipedia");

    QStringList const parts = normalizedHost.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    QString label = (parts.size() >= 2) ? parts.at(parts.size() - 2) : normalizedHost;
    if (!label.isEmpty())
        label[0] = label.at(0).toUpper();
    return label;
}

int TabManager::tidyTodayTabs()
{
    // Snapshot current Today tabs before mutating so 1-click Undo reverts everything cleanly.
    TidyUndoState snapshot;
    snapshot.workspaceId = m_currentWorkspaceId;
    snapshot.prevSortMode = m_todaySortMode;

    QVector<int> ungroupedIds;
    for (int i = 0; i < m_tabs.size(); ++i) {
        TabEntry const& tab = m_tabs.at(i);
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.isPinned)
            continue;
        snapshot.tabBackups.append(TidyTabBackup { tab.id, tab.isPinned, tab.groupId, i });
        bool const hasValidGroup = !tab.groupId.isEmpty() && groupById(tab.groupId) != nullptr;
        if (!hasValidGroup && tab.splitGroupId.isEmpty())
            ungroupedIds.append(tab.id);
    }

    if (ungroupedIds.isEmpty())
        return 0;

    // 1. Build domain -> existing folder affinity map across ALL folders in current Space
    //    (including Pinned folders above the divider such as "Media").
    QHash<QString, QHash<QString, int>> domainGroupCounts;
    for (auto const& tab : m_tabs) {
        if (tab.isEssential || tab.workspaceId != m_currentWorkspaceId || tab.groupId.isEmpty())
            continue;
        auto const* grp = groupById(tab.groupId);
        if (!grp || grp->workspaceId != m_currentWorkspaceId)
            continue;
        QString const host = normalized_http_host(tab.url);
        if (!host.isEmpty())
            domainGroupCounts[host][grp->id] += 1;
    }

    QHash<QString, QString> affinityGroupForHost;
    for (auto it = domainGroupCounts.constBegin(); it != domainGroupCounts.constEnd(); ++it) {
        QString bestGroupId;
        int bestCount = -1;
        bool bestPinned = false;
        int bestOrder = 0x7fffffff;
        for (auto gIt = it.value().constBegin(); gIt != it.value().constEnd(); ++gIt) {
            int const gIdx = findGroupIndexById(gIt.key());
            if (gIdx < 0)
                continue;
            bool const gPinned = m_groups.at(gIdx).isPinned;
            int const cnt = gIt.value();
            if (cnt > bestCount
                || (cnt == bestCount && gPinned && !bestPinned)
                || (cnt == bestCount && gPinned == bestPinned && gIdx < bestOrder)) {
                bestCount = cnt;
                bestPinned = gPinned;
                bestOrder = gIdx;
                bestGroupId = gIt.key();
            }
        }
        if (!bestGroupId.isEmpty())
            affinityGroupForHost.insert(it.key(), bestGroupId);
    }

    // 2. Move stray Today tabs matching an existing folder's domain directly into that folder!
    QSet<int> movedTabIds;
    QHash<QString, int> movedToExistingByFolderName;
    int movedToExistingCount = 0;
    bool movedIntoPinned = false;

    QHash<QString, QVector<int>> remainingHostBuckets;
    QStringList remainingHostOrder;

    for (int tabId : ungroupedIds) {
        int const row = findIndexById(tabId);
        if (row < 0)
            continue;
        QString const host = normalized_http_host(m_tabs.at(row).url);
        if (host.isEmpty())
            continue;

        auto affIt = affinityGroupForHost.constFind(host);
        if (affIt != affinityGroupForHost.constEnd()) {
            auto const* folder = groupById(affIt.value());
            if (folder) {
                m_tabs[row].isPinned = folder->isPinned;
                m_tabs[row].groupId = folder->id;
                emitRowDataChanged(row, { IsPinnedRole, GroupIdRole });
                movedTabIds.insert(tabId);
                ++movedToExistingCount;
                movedToExistingByFolderName[folder->name] += 1;
                if (folder->isPinned)
                    movedIntoPinned = true;
                continue;
            }
        }

        if (!remainingHostBuckets.contains(host))
            remainingHostOrder.append(host);
        remainingHostBuckets[host].append(tabId);
    }

    // 3. Group remaining 2+ same-domain Today tabs into clean Pinned folders above the divider.
    for (QString const& host : remainingHostOrder) {
        auto const& ids = remainingHostBuckets[host];
        if (ids.size() < 2)
            continue;

        QString const groupName = tidyGroupNameForHost(host);
        QString targetGroupId;
        for (auto const& g : m_groups) {
            if (g.workspaceId == m_currentWorkspaceId && g.parentGroupId.isEmpty()
                && g.name.compare(groupName, Qt::CaseInsensitive) == 0) {
                targetGroupId = g.id;
                break;
            }
        }
        if (targetGroupId.isEmpty()) {
            targetGroupId = createGroup(groupName, /*isPinned=*/true);
            if (!targetGroupId.isEmpty())
                snapshot.createdGroupIds.append(targetGroupId);
        }

        auto const* folder = groupById(targetGroupId);
        bool const folderPinned = folder ? folder->isPinned : true;
        if (folderPinned)
            movedIntoPinned = true;

        for (int tabId : ids) {
            int const row = findIndexById(tabId);
            if (row >= 0) {
                m_tabs[row].isPinned = folderPinned;
                m_tabs[row].groupId = targetGroupId;
                emitRowDataChanged(row, { IsPinnedRole, GroupIdRole });
                movedTabIds.insert(tabId);
            }
        }
    }

    // 4. Sort remaining singleton Today tabs alphabetically by domain.
    QVector<int> remainingBefore;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned
            && (tab.groupId.isEmpty() || groupById(tab.groupId) == nullptr)) {
            remainingBefore.append(tab.id);
        }
    }

    sortTodayTabs(QStringLiteral("domain"));

    QVector<int> remainingAfter;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == m_currentWorkspaceId && !tab.isPinned
            && (tab.groupId.isEmpty() || groupById(tab.groupId) == nullptr)) {
            remainingAfter.append(tab.id);
        }
    }

    int sortedMovedCount = 0;
    if (remainingBefore != remainingAfter)
        sortedMovedCount = static_cast<int>(remainingAfter.size());

    int const totalAffected = static_cast<int>(movedTabIds.size()) + sortedMovedCount;
    if (totalAffected > 0) {
        snapshot.affectedCount = totalAffected;
        if (movedToExistingCount == totalAffected && movedToExistingByFolderName.size() == 1) {
            QString const folderName = movedToExistingByFolderName.constBegin().key();
            snapshot.summaryText = (movedToExistingCount == 1)
                ? QStringLiteral("Moved 1 tab to %1").arg(folderName)
                : QStringLiteral("Moved %1 tabs to %2").arg(movedToExistingCount).arg(folderName);
        } else {
            snapshot.summaryText = (totalAffected == 1)
                ? QStringLiteral("Tidied 1 tab")
                : QStringLiteral("Tidied %1 tabs").arg(totalAffected);
        }

        m_tidyUndoState = snapshot;
        m_tidyNoticeTimer.start();

        if (movedIntoPinned && m_pinnedCollapsed) {
            m_pinnedCollapsed = false;
            emit pinnedCollapsedChanged();
        }
        emit tidyNoticeChanged();
    }

    emit structureChanged();
    return totalAffected;
}

int TabManager::undoLastTidy()
{
    m_tidyNoticeTimer.stop();
    if (!hasTidyUndo())
        return 0;

    TidyUndoState const snapshot = m_tidyUndoState;
    m_tidyUndoState = TidyUndoState {};

    int restored = 0;
    for (auto const& backup : snapshot.tabBackups) {
        int const row = findIndexById(backup.tabId);
        if (row < 0)
            continue;
        QString const restoredGroup = (!backup.prevGroupId.isEmpty() && groupById(backup.prevGroupId) != nullptr)
            ? backup.prevGroupId
            : QString();
        if (m_tabs[row].isPinned != backup.wasPinned || m_tabs[row].groupId != restoredGroup) {
            if (!backup.wasPinned && !m_tabs[row].stackId.isEmpty())
                removeTabFromStackInternal(backup.tabId, /*insertBesideInEssentials=*/false);
            int const curRow = findIndexById(backup.tabId);
            if (curRow >= 0) {
                m_tabs[curRow].isPinned = backup.wasPinned;
                m_tabs[curRow].groupId = restoredGroup;
                emitRowDataChanged(curRow, { IsPinnedRole, GroupIdRole });
            }
        }
        ++restored;
    }

    // Restore original relative Today tab order cleanly via beginMoveRows.
    QVector<int> liveIdsInOrigOrder;
    for (auto const& backup : snapshot.tabBackups) {
        if (findIndexById(backup.tabId) >= 0)
            liveIdsInOrigOrder.append(backup.tabId);
    }
    for (int targetPos = 0; targetPos < liveIdsInOrigOrder.size(); ++targetPos) {
        int const desiredId = liveIdsInOrigOrder.at(targetPos);
        int slotIndex = -1;
        int seen = 0;
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (!m_tabs.at(i).isEssential && m_tabs.at(i).workspaceId == snapshot.workspaceId && !m_tabs.at(i).isPinned) {
                if (seen == targetPos) {
                    slotIndex = i;
                    break;
                }
                ++seen;
            }
        }
        int const curIdx = findIndexById(desiredId);
        if (slotIndex < 0 || curIdx < 0 || curIdx == slotIndex)
            continue;
        int const destRow = (curIdx < slotIndex) ? (slotIndex + 1) : slotIndex;
        beginMoveRows(QModelIndex(), curIdx, curIdx, QModelIndex(), destRow);
        m_tabs.move(curIdx, slotIndex);
        endMoveRows();
    }

    // Remove newly created Tidy folders that are now empty.
    if (!snapshot.createdGroupIds.isEmpty()) {
        QSet<QString> const createdSet(snapshot.createdGroupIds.begin(), snapshot.createdGroupIds.end());
        m_groups.erase(
            std::remove_if(m_groups.begin(), m_groups.end(), [&](TabGroupEntry const& g) {
                if (!createdSet.contains(g.id))
                    return false;
                for (auto const& tab : m_tabs) {
                    if (tab.groupId == g.id)
                        return false;
                }
                return true;
            }),
            m_groups.end());
    }

    if (!snapshot.prevSortMode.isEmpty())
        m_todaySortMode = snapshot.prevSortMode;

    emit tidyNoticeChanged();
    emit structureChanged();
    return restored;
}

void TabManager::dismissTidyNotice()
{
    m_tidyNoticeTimer.stop();
    if (!hasTidyUndo())
        return;
    m_tidyUndoState = TidyUndoState {};
    emit tidyNoticeChanged();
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

    disconnectTabConnections(*entry);
    entry->webView = view;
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
    if (entry->isMuted)
        view->setMuted(true);

    auto connectProp = [&](auto signal, auto handler) {
        entry->connections.append(QObject::connect(view, signal, this, handler));
    };

    connectProp(&RavelWebViewItem::titleChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        QString const t = view->title().isEmpty()
            ? (view->url().isEmpty() ? QStringLiteral("New Tab") : displayHostForUrl(view->url()))
            : view->title();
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
            m_tabs[row].url = nextUrl;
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
        if (auto const* tab = tabById(tabId); tab && tab->isDraftTab)
            promoteDraftTab(tabId);
    });

    connectProp(&RavelWebViewItem::navigationStarted, [this, tabId]() {
        auto const* tab = tabById(tabId);
        if (tab && tab->readerState != QStringLiteral("off"))
            exitReaderMode(tabId, QStringLiteral("navigation"));
    });

    connectProp(&RavelWebViewItem::pageViewUnloaded, [this, tabId]() {
        auto const* tab = tabById(tabId);
        if (tab && tab->readerState != QStringLiteral("off"))
            exitReaderMode(tabId, QStringLiteral("unloaded"));
    });

    connectProp(&RavelWebViewItem::isLoadingChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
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
        if (row < 0)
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

    connectProp(&RavelWebViewItem::zoomLevelChanged, [this, tabId]() {
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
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
        if (fs && m_activeTabId != tabId) {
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

    connectProp(&RavelWebViewItem::activateRequested, [this, tabId]() {
        // RAV-42 §1.4 G5: A page's window.focus() must NEVER pull the user across Spaces
        // or steal focus from an agent-driven / agent-opened tab.
        auto const* tab = tabById(tabId);
        if (!tab)
            return;
        if ((!tab->isEssential && tab->workspaceId != m_currentWorkspaceId)
            || tab->agentOpened
            || tab->agentActive) {
            return;
        }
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

    connectProp(&RavelWebViewItem::loadFinished, [this, tabId, view](QString const& loadedUrl) {
        int const row = findIndexById(tabId);
        if (row < 0 || !m_tabs[row].discardSnapshot.has_value())
            return;
        if (m_tabs[row].discardSnapshot->matchesUrl(loadedUrl)) {
            DiscardSnapshot snap = std::move(*m_tabs[row].discardSnapshot);
            m_tabs[row].discardSnapshot.reset();
            view->applyDiscardSnapshot(snap);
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

void TabManager::syncTabFromWebView(int tabId, RavelWebViewItem* view)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !view)
        return;

    auto& tab = m_tabs[row];
    QString const prevUrl = tab.url;
    if (!view->title().isEmpty())
        tab.title = view->title();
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
    tab.htmlFullscreen = (m_activeTabId == tabId) && view->htmlFullscreen();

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
            CredentialSecret const& secret,
            bool totpOnly,
            QString const& fieldKind,
            QString& detailOut) -> CredentialManager::FillOutcome {
            if (!selfForCreds) {
                detailOut = QStringLiteral("Browser window closed before autofill completed.");
                return CredentialManager::FillOutcome::Failed;
            }
            return selfForCreds->fillAutofillCredential(tabId, expectedOrigin, secret, totpOnly, fieldKind, detailOut);
        });

    RavelWebViewItem::setNewWebViewCallback(
        [this](int sourceTabId, bool activate, WebView::CanonicalTraversable& traversable) -> String {
            std::optional<bool> parentIsPrivate;
            if (auto const* sourceTab = tabById(sourceTabId); sourceTab && sourceTab->webView)
                parentIsPrivate = sourceTab->webView->isPageViewPrivate();
            RavelWebViewItem::setPendingParentTraversable(&traversable, parentIsPrivate);
            int const newTabId = openUrlFromSource(QString(), activate, sourceTabId, /*skipStartPage=*/true);
            RavelWebViewItem::setPendingParentTraversable(nullptr, std::nullopt);
            auto const* entry = tabById(newTabId);
            if (entry && entry->webView)
                return entry->webView->pageViewHandle();
            return {};
        });

    if (!WebView::Application::is_initialized())
        return;

    RavelWebApplication::the().set_open_url_in_new_tab_handler(
        [this](URL::URL const& url, Web::HTML::ActivateTab activate_tab, WebView::ViewImplementation const* source_view) {
            QString const serialized = qstring_from_ak_string(url.serialize());
            bool const activate = (activate_tab == Web::HTML::ActivateTab::Yes);
            int const sourceId = tabIdForPageView(source_view);
            QMetaObject::invokeMethod(
                this,
                [this, serialized, activate, sourceId]() {
                    if (isInternalUrl(serialized))
                        return;
                    openUrlFromSource(serialized, activate, sourceId, /*skipStartPage=*/false);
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

QString TabManager::stripUrlFragment(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    qsizetype const hash = trimmed.indexOf(QLatin1Char('#'));
    return hash >= 0 ? trimmed.left(hash) : trimmed;
}

QString TabManager::urlOrigin(QString const& rawUrl)
{
    QUrl const u(rawUrl.trimmed(), QUrl::TolerantMode);
    if (!u.isValid() || u.isRelative())
        return {};
    QString const scheme = u.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
    if (host.isEmpty())
        return {};
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    int const port = u.port(-1);
    bool const isDefaultPort = (port == -1)
        || (scheme == QStringLiteral("http") && port == 80)
        || (scheme == QStringLiteral("https") && port == 443);
    if (isDefaultPort)
        return scheme + QStringLiteral("://") + host;
    return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
}

bool TabManager::isReaderAvailableForTab(TabEntry const& tab, QString* unavailableCodeOut) const
{
    auto setCode = [&](QString const& code) {
        if (unavailableCodeOut)
            *unavailableCodeOut = code;
        return false;
    };

    if (!tab.internalPage.isEmpty() || !ReaderExtractor::isEligibleUrl(tab.url))
        return setCode(QStringLiteral("not-web"));
    if (!tab.isLoaded)
        return setCode(QStringLiteral("unloaded"));
    if (tab.isInPip)
        return setCode(QStringLiteral("pip"));
    if (tab.htmlFullscreen)
        return setCode(QStringLiteral("fullscreen"));
    RavelConfig const* cfg = effectiveConfig();
    if (cfg && cfg->automationEnabled() && tab.agentActive)
        return setCode(QStringLiteral("agent"));
    if (!tab.webView && !m_readerExtractHook)
        return setCode(QStringLiteral("not-web"));
    if (unavailableCodeOut)
        unavailableCodeOut->clear();
    return true;
}

QString TabManager::activeReaderState() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->readerState : QStringLiteral("off");
}

bool TabManager::activeReaderOn() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab && tab->readerState == QStringLiteral("on");
}

int TabManager::activeReaderMinutes() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab || tab->readerState != QStringLiteral("on") || !tab->readerModel)
        return 0;
    return tab->readerModel->article().readingMinutes;
}

bool TabManager::activeReaderAvailable() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab && isReaderAvailableForTab(*tab);
}

bool TabManager::activeReaderUnavailableHere() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab || tab->readerUnavailableUrl.isEmpty())
        return false;
    return stripUrlFragment(tab->url) == tab->readerUnavailableUrl;
}

QString TabManager::activeReaderUnavailableReason() const
{
    auto const* tab = tabById(m_activeTabId);
    if (!tab)
        return QStringLiteral("not-web");
    QString code;
    isReaderAvailableForTab(*tab, &code);
    return code;
}

void TabManager::clearReaderModelSilent(TabEntry& entry)
{
    ++entry.readerRequestSeq;
    entry.readerState = QStringLiteral("off");
    if (entry.readerModel) {
        ReaderArticleModel* old = entry.readerModel.data();
        entry.readerModel = nullptr;
        old->deleteLater();
    }
    entry.readerUrlNoFragment.clear();
    entry.readerNavGen = 0;
    entry.readerView = nullptr;
}

QObject* TabManager::readerArticleModel(int tabId) const
{
    auto const* tab = tabById(tabId);
    if (!tab || tab->readerState != QStringLiteral("on"))
        return nullptr;
    return tab->readerModel.data();
}

bool TabManager::toggleReaderModeActive()
{
    return toggleReaderMode(m_activeTabId);
}

bool TabManager::toggleReaderMode(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    QString const state = m_tabs[row].readerState;
    if (state == QStringLiteral("on")) {
        exitReaderMode(tabId, QStringLiteral("user"));
        return true;
    }
    if (state == QStringLiteral("loading")) {
        ++m_tabs[row].readerRequestSeq;
        m_tabs[row].readerState = QStringLiteral("off");
        m_tabs[row].readerUrlNoFragment.clear();
        m_tabs[row].readerNavGen = 0;
        m_tabs[row].readerView = nullptr;
        emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
        return true;
    }
    return enterReaderMode(tabId);
}

bool TabManager::enterReaderMode(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState != QStringLiteral("off"))
        return false;
    if (!isReaderAvailableForTab(entry))
        return false;

    QString const urlSnapshot = entry.url;
    QString const urlNoFragSnapshot = stripUrlFragment(urlSnapshot);
    QString const originSnapshot = urlOrigin(urlSnapshot);
    if (originSnapshot.isEmpty())
        return false;

    RavelWebViewItem* viewSnapshot = entry.webView.data();
    quint64 const navGenSnapshot = viewSnapshot
        ? viewSnapshot->navigationGeneration()
        : m_testNavGenOverrides.value(tabId, 0);
    quint64 const requestSeq = ++entry.readerRequestSeq;

    entry.readerState = QStringLiteral("loading");
    entry.readerUrlNoFragment = urlNoFragSnapshot;
    entry.readerNavGen = navGenSnapshot;
    entry.readerView = viewSnapshot;

    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();

    QPointer<TabManager> safeSelf(this);
    if (m_readerExtractHook) {
        m_readerExtractHook(tabId,
            [safeSelf, tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot](QString rawJson) {
                if (!safeSelf)
                    return;
                safeSelf->handleReaderExtractionResult(
                    tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot, rawJson);
            });
        return true;
    }

    if (!viewSnapshot) {
        entry.readerState = QStringLiteral("off");
        emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
        return false;
    }

    viewSnapshot->extractReaderArticle(
        [safeSelf, tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot](
            QString rawJson, quint64 cbNavGen, QString cbUrl) {
            if (!safeSelf)
                return;
            if (cbNavGen != navGenSnapshot || stripUrlFragment(cbUrl) != urlNoFragSnapshot) {
                safeSelf->resetStaleReaderLoading(tabId, requestSeq);
                return;
            }
            safeSelf->handleReaderExtractionResult(
                tabId, requestSeq, navGenSnapshot, urlSnapshot, urlNoFragSnapshot, originSnapshot, viewSnapshot, rawJson);
        });
    return true;
}

void TabManager::resetStaleReaderLoading(int tabId, quint64 requestSeq)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState != QStringLiteral("loading") || entry.readerRequestSeq != requestSeq)
        return;
    entry.readerState = QStringLiteral("off");
    entry.readerUrlNoFragment.clear();
    entry.readerNavGen = 0;
    entry.readerView = nullptr;
    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

void TabManager::handleReaderExtractionResult(
    int tabId,
    quint64 requestSeq,
    quint64 navGenSnapshot,
    QString const& urlSnapshot,
    QString const& urlNoFragmentSnapshot,
    QString const& originSnapshot,
    RavelWebViewItem* viewSnapshot,
    QString const& rawJson)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState != QStringLiteral("loading") || entry.readerRequestSeq != requestSeq)
        return;
    if (entry.webView.data() != viewSnapshot) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }
    quint64 const currentNavGen = entry.webView
        ? entry.webView->navigationGeneration()
        : m_testNavGenOverrides.value(tabId, 0);
    if (currentNavGen != navGenSnapshot) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }
    if (urlOrigin(entry.url) != originSnapshot || stripUrlFragment(entry.url) != urlNoFragmentSnapshot) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }
    if (!isReaderAvailableForTab(entry)) {
        resetStaleReaderLoading(tabId, requestSeq);
        return;
    }

    QElapsedTimer parseTimer;
    parseTimer.start();
    ReaderResult res;
    if (rawJson.isEmpty()) {
        res.ok = false;
        res.reason = QStringLiteral("timeout");
    } else {
        res = ReaderExtractor::parse(rawJson, urlSnapshot);
    }
    m_lastReaderParseMs = parseTimer.elapsed();

    if (!res.ok) {
        entry.readerState = QStringLiteral("off");
        entry.readerUrlNoFragment.clear();
        entry.readerNavGen = 0;
        entry.readerView = nullptr;
        entry.readerUnavailableUrl = urlNoFragmentSnapshot;
        entry.readerUnavailableReason = res.reason.isEmpty() ? QStringLiteral("error") : res.reason;
        emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
        if (m_activeTabId == tabId)
            emit activeTabStateChanged();
        emit readerUnavailable(tabId, entry.readerUnavailableReason);
        return;
    }

    if (entry.readerModel) {
        ReaderArticleModel* old = entry.readerModel.data();
        entry.readerModel = nullptr;
        old->deleteLater();
    }

    auto* model = new ReaderArticleModel(std::move(res.article), this);
    QQmlEngine::setObjectOwnership(model, QQmlEngine::CppOwnership);
    entry.readerModel = model;
    entry.readerState = QStringLiteral("on");
    entry.readerUnavailableUrl.clear();
    entry.readerUnavailableReason.clear();

    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId) {
        emit activeTabStateChanged();
        emit readerFocusRequested(tabId);
    }
}

void TabManager::exitReaderMode(int tabId, QString const& cause)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& entry = m_tabs[row];
    if (entry.readerState == QStringLiteral("off"))
        return;

    bool const wasOn = (entry.readerState == QStringLiteral("on"));
    bool focusWasInReader = false;
    if (wasOn && m_activeTabId == tabId && entry.webView && entry.webView->window()) {
        QString const overlayName = QStringLiteral("readerOverlay_%1").arg(tabId);
        for (QQuickItem* cur = entry.webView->window()->activeFocusItem(); cur != nullptr; cur = cur->parentItem()) {
            if (cur->objectName() == overlayName) {
                focusWasInReader = true;
                break;
            }
        }
    }

    ++entry.readerRequestSeq;
    entry.readerState = QStringLiteral("off");
    if (entry.readerModel) {
        ReaderArticleModel* old = entry.readerModel.data();
        entry.readerModel = nullptr;
        old->deleteLater();
    }
    entry.readerUrlNoFragment.clear();
    entry.readerNavGen = 0;
    entry.readerView = nullptr;

    emitRowDataChanged(row, { ReaderStateRole, ReaderOnRole });
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
    emit readerExited(tabId, cause);

    if (wasOn && m_activeTabId == tabId && entry.isLoaded && (cause == QStringLiteral("user") || focusWasInReader))
        focusActiveWebView();
}

void TabManager::setReaderExtractHookForTesting(std::function<void(int tabId, std::function<void(QString)>)> hook)
{
    m_readerExtractHook = std::move(hook);
}

void TabManager::setTabUrlForTesting(int tabId, QString const& url)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    if (m_tabs[row].url == url)
        return;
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

CredentialManager::FillOutcome TabManager::fillAutofillCredential(
    int tabId,
    QString const& expectedOrigin,
    CredentialSecret const& secret,
    bool totpOnly,
    QString const& fieldKind,
    QString& detailOut)
{
    auto const* entry = tabById(tabId);
    if (!entry || !entry->isLoaded || !entry->internalPage.isEmpty()) {
        detailOut = QStringLiteral("Tab is no longer active for autofill.");
        return CredentialManager::FillOutcome::Failed;
    }
    if (!entry->isEssential && isWorkspaceSandboxed(entry->workspaceId)) {
        detailOut = QStringLiteral("Saved logins are off in Sandboxed Spaces.");
        return CredentialManager::FillOutcome::AbortedOriginMismatch;
    }
    if (m_activeTabId != tabId) {
        detailOut = QStringLiteral("Switched away from tab before autofill completed.");
        return CredentialManager::FillOutcome::AbortedOriginMismatch;
    }
    RavelWebViewItem* view = webViewForTab(tabId);
    if (!view || !view->hasLivePageView()) {
        detailOut = QStringLiteral("Page is not ready for autofill.");
        return CredentialManager::FillOutcome::Failed;
    }
    if (!CredentialMatcher::originsMatchExactly(view->url(), expectedOrigin)) {
        detailOut = QStringLiteral("Page navigated to a different origin before autofill completed.");
        return CredentialManager::FillOutcome::AbortedOriginMismatch;
    }
    bool const ok = view->fillCredentials(
        expectedOrigin,
        secret.username,
        secret.password,
        secret.totp,
        totpOnly,
        fieldKind);
    if (!ok) {
        detailOut = QStringLiteral("Page origin changed before autofill completed.");
        return CredentialManager::FillOutcome::AbortedOriginMismatch;
    }
    return CredentialManager::FillOutcome::Succeeded;
}

void TabManager::emitRowDataChanged(int row, QList<int> const& roles)
{
    if (row < 0 || row >= m_tabs.size())
        return;
    QModelIndex const idx = index(row, 0);
    emit dataChanged(idx, idx, roles);
}

QString TabManager::displayHostForUrl(QString const& rawUrl)
{
    return display_host_for_url(rawUrl);
}

QVariantMap TabManager::urlDisplayParts(QString const& rawUrl)
{
    return url_display_parts(rawUrl);
}

bool TabManager::isUrlInsecure(QString const& rawUrl)
{
    return rawUrl.trimmed().startsWith(QStringLiteral("http://"), Qt::CaseInsensitive);
}

QString TabManager::internalPageForUrl(QString const& url)
{
    return internal_page_for_url(url);
}

QString TabManager::internalSectionForUrl(QString const& url)
{
    if (internalPageForUrl(url) != QStringLiteral("settings"))
        return {};
    return settings_route_path(parse_settings_route(url));
}

QString TabManager::internalAnchorForUrl(QString const& url)
{
    if (internalPageForUrl(url) != QStringLiteral("settings"))
        return {};
    return parse_settings_route(url).anchor;
}

QString TabManager::settingsUrlForRoute(QString const& route)
{
    QString const trimmed = route.trimmed();
    if (!trimmed.isEmpty() && trimmed.contains(QLatin1Char(':')) && internalPageForUrl(trimmed) != QStringLiteral("settings"))
        return QStringLiteral("ravel://settings/general");
    return settings_url_for_route(parse_settings_route(trimmed));
}

QStringList TabManager::settingsPageSlugs()
{
    return settings_page_slugs();
}

bool TabManager::isInternalUrl(QString const& url)
{
    QString const trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return false;
    if (trimmed.startsWith(QStringLiteral("ravel:"), Qt::CaseInsensitive))
        return true;
    return !internalPageForUrl(trimmed).isEmpty();
}

bool TabManager::isWebNavigableUrl(QString const& url)
{
    QString normalized;
    return FallbackLauncher::isLaunchableHttpUrl(url, normalized);
}

QString TabManager::normalizeInternalUrl(QString const& url)
{
    if (internalPageForUrl(url) != QStringLiteral("settings"))
        return url.trimmed();
    return settings_url_for_route(parse_settings_route(url));
}

void TabManager::applyInternalPageDefaults(TabEntry& entry) const
{
    QString const page = internalPageForUrl(entry.url);
    if (page != QStringLiteral("settings"))
        return;
    entry.internalPage = page;
    entry.url = normalizeInternalUrl(entry.url);
    entry.initialUrl = entry.url;
    entry.title = QStringLiteral("Settings");
    entry.faviconSource = QStringLiteral("qrc:/qt/qml/Ravel/Shell/icons/settings-tab.svg");
    if (auto const* cfg = effectiveConfig())
        entry.themeColor = cfg->accent();
    else
        entry.themeColor = QColor(QStringLiteral("#7AA2F7"));
    entry.isLoaded = true;
    entry.explicitlyUnloaded = false;
    entry.skipStartPage = true;
    entry.settingsHistory = { SettingsHistoryEntry { entry.url, 0.0, QString() } };
    entry.settingsHistoryIndex = 0;
    entry.canGoBack = false;
    entry.canGoForward = false;
}

int TabManager::openSettings(QString const& section, QString const& workspaceId)
{
    QString targetWorkspace = m_currentWorkspaceId;
    if (!workspaceId.isEmpty() && findWorkspaceIndexById(workspaceId) >= 0)
        targetWorkspace = workspaceId;

    if (targetWorkspace != m_currentWorkspaceId)
        switchWorkspace(targetWorkspace);

    QString const cleanSection = section.trimmed();

    // 1. Reuse existing Settings tab in the target Space.
    int foundId = -1;
    for (auto const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId == targetWorkspace && tab.internalPage == QStringLiteral("settings")) {
            foundId = tab.id;
            break;
        }
    }
    // 2. Otherwise reuse an Essential Settings tab globally.
    if (foundId < 0) {
        for (auto const& tab : m_tabs) {
            if (tab.isEssential && tab.internalPage == QStringLiteral("settings")) {
                foundId = tab.id;
                break;
            }
        }
    }

    if (foundId >= 0) {
        if (!cleanSection.isEmpty())
            settingsNavigate(foundId, cleanSection, true);
        activateTab(foundId);
        emit internalPageFocusRequested(foundId);
        return foundId;
    }

    int insertIdx = -1;
    auto const* cfg = effectiveConfig();
    if (cfg && cfg->newTabPosition() == QStringLiteral("top")) {
        insertIdx = static_cast<int>(m_tabs.size());
        for (int i = 0; i < m_tabs.size(); ++i) {
            auto const& t = m_tabs.at(i);
            if (!t.isEssential && !t.isPinned && t.workspaceId == targetWorkspace) {
                insertIdx = i;
                break;
            }
        }
    }

    CreateTabOptions opts;
    opts.url = settingsUrlForRoute(cleanSection);
    opts.activate = true;
    opts.insertIndex = insertIdx;
    opts.skipStartPage = true;
    opts.workspaceId = targetWorkspace;
    int const createdId = createTabInternal(opts);
    if (createdId >= 0)
        emit internalPageFocusRequested(createdId);
    return createdId;
}

bool TabManager::toggleSettings(QString const& section)
{
    auto const* active = tabById(m_activeTabId);
    if (active && active->internalPage == QStringLiteral("settings")) {
        QString const clean = section.trimmed();
        if (!clean.isEmpty() && active->url != settingsUrlForRoute(clean)) {
            settingsNavigate(active->id, clean, true);
            emit internalPageFocusRequested(active->id);
            return true;
        }
        // Switch back to the MRU awake previous non-Settings tab in the current Space (or Essential).
        bool const activeSandboxed = isWorkspaceSandboxed(m_currentWorkspaceId);
        int bestId = -1;
        qint64 bestStamp = 0;
        for (auto const& tab : m_tabs) {
            if (tab.id == m_activeTabId || tab.isDraftTab || tab.internalPage == QStringLiteral("settings"))
                continue;
            if (!tab.isEssential && tab.workspaceId != m_currentWorkspaceId)
                continue;
            if (tab.isEssential && activeSandboxed)
                continue;
            if (!tab.userVisited || !isTabAwake(tab) || isTabInCollapsedFolder(tab))
                continue;
            if (tab.lastVisitedMs > bestStamp) {
                bestStamp = tab.lastVisitedMs;
                bestId = tab.id;
            }
        }
        if (bestId >= 0) {
            activateTab(bestId);
            return false;
        }
        return true;
    }
    openSettings(section);
    return true;
}

void TabManager::setInternalPageSection(int tabId, QString const& section)
{
    settingsNavigate(tabId, section, true);
}

void TabManager::applySettingsHistoryUrl(int row, QString const& url)
{
    TabEntry& tab = m_tabs[row];
    bool const back = tab.settingsHistoryIndex > 0;
    bool const fwd = tab.settingsHistoryIndex >= 0 && tab.settingsHistoryIndex < tab.settingsHistory.size() - 1;
    bool const urlChanged = tab.url != url;
    bool const navChanged = tab.canGoBack != back || tab.canGoForward != fwd;
    tab.url = url;
    tab.initialUrl = url;
    tab.canGoBack = back;
    tab.canGoForward = fwd;
    if (!urlChanged && !navChanged)
        return;
    emitRowDataChanged(row, { UrlRole, InitialUrlRole, CanGoBackRole, CanGoForwardRole });
    if (m_activeTabId == tab.id)
        emit activeTabStateChanged();
    if (urlChanged) {
        emit structureChanged();
        scheduleSessionSave();
    }
}

bool TabManager::settingsNavigate(int tabId, QString const& route, bool push)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].internalPage != QStringLiteral("settings"))
        return false;
    QString const nextUrl = settingsUrlForRoute(route);
    TabEntry& tab = m_tabs[row];
    if (tab.settingsHistory.isEmpty() || tab.settingsHistoryIndex < 0 || tab.settingsHistoryIndex >= tab.settingsHistory.size()) {
        tab.settingsHistory = { SettingsHistoryEntry { tab.url, 0.0, QString() } };
        tab.settingsHistoryIndex = 0;
    }
    // Re-picking the current page never pushes (RAV-51 §3.2).
    if (tab.url == nextUrl)
        return false;
    emit settingsHistoryAboutToMove(tabId);
    int const rowAfter = findIndexById(tabId);
    if (rowAfter < 0)
        return false;
    TabEntry& t = m_tabs[rowAfter];
    if (push) {
        t.settingsHistory.resize(t.settingsHistoryIndex + 1);
        t.settingsHistory.append(SettingsHistoryEntry { nextUrl, 0.0, QString() });
        while (t.settingsHistory.size() > kSettingsHistoryCap)
            t.settingsHistory.removeFirst();
        t.settingsHistoryIndex = static_cast<int>(t.settingsHistory.size()) - 1;
    } else {
        t.settingsHistory[t.settingsHistoryIndex] = SettingsHistoryEntry { nextUrl, 0.0, QString() };
    }
    applySettingsHistoryUrl(rowAfter, nextUrl);
    return true;
}

bool TabManager::settingsBack(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].internalPage != QStringLiteral("settings") || m_tabs[row].settingsHistoryIndex <= 0)
        return false;
    emit settingsHistoryAboutToMove(tabId);
    int const rowAfter = findIndexById(tabId);
    if (rowAfter < 0 || m_tabs[rowAfter].settingsHistoryIndex <= 0)
        return false;
    TabEntry& t = m_tabs[rowAfter];
    t.settingsHistoryIndex -= 1;
    applySettingsHistoryUrl(rowAfter, t.settingsHistory.at(t.settingsHistoryIndex).url);
    return true;
}

bool TabManager::settingsForward(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].internalPage != QStringLiteral("settings")
        || m_tabs[row].settingsHistoryIndex >= m_tabs[row].settingsHistory.size() - 1) {
        return false;
    }
    emit settingsHistoryAboutToMove(tabId);
    int const rowAfter = findIndexById(tabId);
    if (rowAfter < 0 || m_tabs[rowAfter].settingsHistoryIndex >= m_tabs[rowAfter].settingsHistory.size() - 1)
        return false;
    TabEntry& t = m_tabs[rowAfter];
    t.settingsHistoryIndex += 1;
    applySettingsHistoryUrl(rowAfter, t.settingsHistory.at(t.settingsHistoryIndex).url);
    return true;
}

void TabManager::setSettingsLocalBack(int tabId, bool pending)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return;
    TabEntry& tab = m_tabs[row];
    bool const next = pending && tab.internalPage == QStringLiteral("settings");
    if (tab.settingsLocalBack == next)
        return;
    tab.settingsLocalBack = next;
    if (m_activeTabId == tabId)
        emit activeTabStateChanged();
}

bool TabManager::settingsCanGoBack(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && tab->internalPage == QStringLiteral("settings") && tab->settingsHistoryIndex > 0;
}

bool TabManager::settingsCanGoForward(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab && tab->internalPage == QStringLiteral("settings")
        && tab->settingsHistoryIndex >= 0 && tab->settingsHistoryIndex < tab->settingsHistory.size() - 1;
}

int TabManager::settingsHistoryLength(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? static_cast<int>(tab->settingsHistory.size()) : 0;
}

int TabManager::settingsHistoryIndex(int tabId) const
{
    auto const* tab = tabById(tabId);
    return tab ? tab->settingsHistoryIndex : -1;
}

QVariantList TabManager::settingsHistoryEntries(int tabId) const
{
    QVariantList out;
    auto const* tab = tabById(tabId);
    if (!tab)
        return out;
    for (auto const& e : tab->settingsHistory) {
        QVariantMap m;
        m.insert(QStringLiteral("url"), e.url);
        m.insert(QStringLiteral("route"), internalSectionForUrl(e.url));
        m.insert(QStringLiteral("scrollY"), e.scrollY);
        m.insert(QStringLiteral("query"), e.query);
        out.append(m);
    }
    return out;
}

void TabManager::settingsSaveViewState(int tabId, qreal scrollY, QString const& query)
{
    auto* tab = mutableTabById(tabId);
    if (!tab || tab->settingsHistoryIndex < 0 || tab->settingsHistoryIndex >= tab->settingsHistory.size())
        return;
    auto& e = tab->settingsHistory[tab->settingsHistoryIndex];
    e.scrollY = std::max<qreal>(0.0, scrollY);
    e.query = query;
}

QVariantMap TabManager::settingsViewState(int tabId) const
{
    QVariantMap out;
    out.insert(QStringLiteral("scrollY"), 0.0);
    out.insert(QStringLiteral("query"), QString());
    auto const* tab = tabById(tabId);
    if (!tab || tab->settingsHistoryIndex < 0 || tab->settingsHistoryIndex >= tab->settingsHistory.size())
        return out;
    auto const& e = tab->settingsHistory.at(tab->settingsHistoryIndex);
    out.insert(QStringLiteral("scrollY"), e.scrollY);
    out.insert(QStringLiteral("query"), e.query);
    out.insert(QStringLiteral("url"), e.url);
    return out;
}

void TabManager::setSessionPathForTesting(QString const& path)
{
    m_sessionPathOverride = path.trimmed();
    if (m_sessionWriteProtected) {
        m_sessionWriteProtected = false;
        emit sessionWriteProtectedChanged();
    }
}

void TabManager::clearSessionNotice()
{
    if (m_sessionNotice.isEmpty())
        return;
    m_sessionNotice.clear();
    emit sessionNoticeChanged();
}

QString TabManager::sessionPath() const
{
    if (!m_sessionPathOverride.isEmpty())
        return m_sessionPathOverride;
    return SessionStore::defaultSessionPath();
}

void TabManager::setAutoSaveEnabled(bool enabled)
{
    if (m_autoSaveEnabled == enabled)
        return;
    m_autoSaveEnabled = enabled;
    if (!m_autoSaveEnabled)
        m_sessionSaveTimer.stop();
}

void TabManager::scheduleSessionSave()
{
    if (!m_autoSaveEnabled || m_restoringSession || m_sessionWriteProtected)
        return;
    m_sessionSaveTimer.start();
}

// RAV-55 finding 6: what a session save needs, copied on the GUI thread. The group, stack,
// split, Space and archive lists are Qt implicitly shared containers of plain values, so
// copying them is a reference-count bump; tabs are copied field by field (no web view, no
// upstream state). Building the JSON and encoding it happen later, on the save thread.
struct SessionSnapshot {
    struct Tab {
        int id { 0 };
        QString title;
        QString url;
        QString faviconSource;
        QColor themeColor;
        bool isPinned { false };
        bool isEssential { false };
        QString groupId;
        QString stackId;
        QString splitGroupId;
        QString workspaceId;
        qint64 lastActiveMs { 0 };
        bool unloaded { false };
        QJsonObject resume;
        QString sleepLevel;
        QString sleepUnloadAfter;
    };

    int sidebarWidth { 308 };
    bool sidebarCollapsed { false };
    bool pinnedCollapsed { false };
    QString activeWorkspaceId;
    QVector<WorkspaceEntry> workspaces;
    QVector<int> workspaceLastActive; // per workspace, agent-opened tabs already mapped to -1
    int nextWorkspaceId { 1 };
    QVector<TabGroupEntry> groups;
    QVector<TabStackEntry> stacks;
    QVector<SplitGroupEntry> splitGroups;
    QSet<int> agentOpenedTabIds;
    QStringList essentialSlots;
    QVector<Tab> tabs;
    int activeTabId { -1 };
    QVector<ArchivedTabEntry> archivedTabs;
};

std::shared_ptr<SessionSnapshot> TabManager::captureSessionSnapshot() const
{
    auto snap = std::make_shared<SessionSnapshot>();
    auto const* cfg = effectiveConfig();
    snap->sidebarWidth = cfg ? cfg->sidebarWidth() : 308;
    snap->sidebarCollapsed = cfg ? cfg->sidebarCollapsed() : false;
    snap->pinnedCollapsed = m_pinnedCollapsed;
    snap->activeWorkspaceId = m_currentWorkspaceId;

    snap->workspaces = m_workspaces;
    snap->workspaceLastActive.reserve(m_workspaces.size());
    for (auto const& ws : m_workspaces) {
        int savedLastActive = ws.lastActiveTabId;
        if (auto const* lastTab = tabById(savedLastActive); lastTab && (lastTab->agentOpened || lastTab->isDraftTab))
            savedLastActive = -1;
        snap->workspaceLastActive.append(savedLastActive);
    }
    snap->nextWorkspaceId = m_nextWorkspaceId;
    snap->groups = m_groups;
    snap->stacks = m_stacks;
    snap->splitGroups = m_splitGroups;
    snap->essentialSlots = m_essentialSlots;
    snap->archivedTabs = m_archivedTabs;

    snap->tabs.reserve(m_tabs.size());
    for (auto const& tab : m_tabs) {
        // RAV-42 §1.2 & RAV-67: Agent-opened and untouched draft tabs are ephemeral and excluded from session.json.
        if (tab.agentOpened || tab.isDraftTab) {
            snap->agentOpenedTabIds.insert(tab.id);
            continue;
        }
        SessionSnapshot::Tab t;
        t.id = tab.id;
        t.title = tab.title;
        t.url = tab.url;
        t.faviconSource = tab.faviconSource;
        t.themeColor = tab.themeColor;
        t.isPinned = tab.isPinned;
        t.isEssential = tab.isEssential;
        t.groupId = tab.groupId;
        t.stackId = tab.stackId;
        t.splitGroupId = tab.splitGroupId;
        t.workspaceId = tab.workspaceId;
        t.lastActiveMs = tab.lastActiveMs;
        t.unloaded = tab.explicitlyUnloaded;
        // Smart resume across a restart (Erik's Q4 answer b): only the scroll and media position
        // of a tab Ravel unloaded, never form text or media URLs, and never for a sandboxed Space.
        // Taken here (a few small numbers) so the in-memory snapshot never leaves the GUI thread.
        if (!tab.isLoaded && tab.discardSnapshot.has_value() && (tab.isEssential || !isWorkspaceSandboxed(tab.workspaceId)))
            t.resume = tab.discardSnapshot->toResumeJson();
        t.sleepLevel = tab.sleepLevel;
        t.sleepUnloadAfter = tab.sleepUnloadAfter;
        snap->tabs.append(std::move(t));
    }
    int savedActiveTabId = m_activeTabId;
    if (auto const* active = tabById(savedActiveTabId); active && (active->agentOpened || active->isDraftTab))
        savedActiveTabId = -1;
    snap->activeTabId = savedActiveTabId;
    return snap;
}

QJsonObject TabManager::sessionSnapshotToJson(SessionSnapshot const& snap)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), SessionStore::kSchemaVersion);

    QJsonObject sidebar;
    sidebar.insert(QStringLiteral("width"), snap.sidebarWidth);
    sidebar.insert(QStringLiteral("collapsed"), snap.sidebarCollapsed);
    sidebar.insert(QStringLiteral("pinnedCollapsed"), snap.pinnedCollapsed);
    root.insert(QStringLiteral("sidebar"), sidebar);

    root.insert(QStringLiteral("activeWorkspaceId"), snap.activeWorkspaceId);

    QJsonArray workspacesArr;
    for (int i = 0; i < snap.workspaces.size(); ++i) {
        auto const& ws = snap.workspaces.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), ws.id);
        obj.insert(QStringLiteral("name"), ws.name);
        obj.insert(QStringLiteral("icon"), ws.icon);
        obj.insert(
            QStringLiteral("accent"),
            (ws.accent.isValid() && ws.accent.alpha() > 0) ? ws.accent.name(QColor::HexRgb) : QString());
        obj.insert(QStringLiteral("lastActiveTabId"), snap.workspaceLastActive.value(i, -1));
        obj.insert(QStringLiteral("profileKey"), ws.profileKey);
        if (!ws.startPageShortcuts.isEmpty()) {
            QJsonArray shortcutsArr;
            for (auto const& sc : ws.startPageShortcuts) {
                QJsonObject scObj;
                scObj.insert(QStringLiteral("url"), sc.url);
                scObj.insert(QStringLiteral("title"), sc.title);
                if (!sc.faviconSource.isEmpty())
                    scObj.insert(QStringLiteral("faviconSource"), sc.faviconSource);
                shortcutsArr.append(scObj);
            }
            obj.insert(QStringLiteral("startPageShortcuts"), shortcutsArr);
        }
        workspacesArr.append(obj);
    }
    root.insert(QStringLiteral("workspaces"), workspacesArr);
    root.insert(QStringLiteral("nextWorkspaceId"), snap.nextWorkspaceId);

    QJsonArray groupsArr;
    for (auto const& grp : snap.groups) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), grp.id);
        obj.insert(QStringLiteral("name"), grp.name);
        obj.insert(
            QStringLiteral("color"),
            (grp.color.isValid() && grp.color.alpha() > 0) ? grp.color.name(QColor::HexRgb) : QString());
        obj.insert(QStringLiteral("isPinned"), grp.isPinned);
        obj.insert(QStringLiteral("isExpanded"), grp.isExpanded);
        if (!grp.isExpanded && !grp.collapsedKeptTabIds.isEmpty()) {
            QJsonArray keptArr;
            for (int keptId : grp.collapsedKeptTabIds) {
                if (!snap.agentOpenedTabIds.contains(keptId))
                    keptArr.append(keptId);
            }
            if (!keptArr.isEmpty())
                obj.insert(QStringLiteral("collapsedKeptTabIds"), keptArr);
        }
        obj.insert(QStringLiteral("parentGroupId"), grp.parentGroupId);
        obj.insert(QStringLiteral("workspaceId"), grp.workspaceId);
        obj.insert(QStringLiteral("viewMode"), grp.viewMode);
        if (!grp.sleepLevel.isEmpty()) {
            obj.insert(QStringLiteral("sleep"), grp.sleepLevel);
            if (!grp.sleepUnloadAfter.isEmpty())
                obj.insert(QStringLiteral("unloadAfter"), grp.sleepUnloadAfter);
        }
        groupsArr.append(obj);
    }
    root.insert(QStringLiteral("groups"), groupsArr);

    QJsonArray stacksArr;
    for (auto const& st : snap.stacks) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), st.id);
        obj.insert(QStringLiteral("name"), st.name);
        obj.insert(QStringLiteral("isEssential"), st.isEssential);
        obj.insert(QStringLiteral("workspaceId"), st.workspaceId);
        obj.insert(QStringLiteral("mruTabId"), st.mruTabId);
        QJsonArray members;
        for (int memberId : st.memberTabIds)
            members.append(memberId);
        obj.insert(QStringLiteral("memberTabIds"), members);
        stacksArr.append(obj);
    }
    root.insert(QStringLiteral("stacks"), stacksArr);

    QJsonArray splitGroupsArr;
    for (auto const& sg : snap.splitGroups) {
        QJsonArray paneIds;
        QJsonArray ratios;
        for (int i = 0; i < sg.paneTabIds.size(); ++i) {
            int const paneId = sg.paneTabIds.at(i);
            if (snap.agentOpenedTabIds.contains(paneId))
                continue;
            paneIds.append(paneId);
            ratios.append(i < sg.paneRatios.size() ? sg.paneRatios.at(i) : 0.0);
        }
        if (paneIds.size() < 2)
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), sg.id);
        obj.insert(QStringLiteral("paneTabIds"), paneIds);
        obj.insert(QStringLiteral("paneRatios"), ratios);
        obj.insert(QStringLiteral("workspaceId"), sg.workspaceId);
        obj.insert(QStringLiteral("isPinned"), sg.isPinned);
        obj.insert(QStringLiteral("groupId"), sg.groupId);
        splitGroupsArr.append(obj);
    }
    root.insert(QStringLiteral("splitGroups"), splitGroupsArr);

    QJsonArray essentialSlotsArr;
    for (auto const& slotKey : snap.essentialSlots)
        essentialSlotsArr.append(slotKey);
    root.insert(QStringLiteral("essentialSlots"), essentialSlotsArr);

    QJsonArray tabsArr;
    for (auto const& tab : snap.tabs) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), tab.id);
        obj.insert(QStringLiteral("title"), tab.title);
        obj.insert(QStringLiteral("url"), sanitize_session_url(tab.url));
        obj.insert(QStringLiteral("faviconSource"), tab.faviconSource);
        if (tab.themeColor.isValid() && tab.themeColor.alpha() > 0)
            obj.insert(QStringLiteral("themeColor"), tab.themeColor.name(QColor::HexRgb));
        obj.insert(QStringLiteral("isPinned"), tab.isPinned);
        obj.insert(QStringLiteral("isEssential"), tab.isEssential);
        obj.insert(QStringLiteral("groupId"), tab.groupId);
        obj.insert(QStringLiteral("stackId"), tab.stackId);
        obj.insert(QStringLiteral("splitGroupId"), tab.splitGroupId);
        obj.insert(QStringLiteral("workspaceId"), tab.workspaceId);
        obj.insert(QStringLiteral("lastActiveMs"), tab.lastActiveMs);
        obj.insert(QStringLiteral("unloaded"), tab.unloaded);
        if (!tab.resume.isEmpty())
            obj.insert(QStringLiteral("resume"), tab.resume);
        if (!tab.sleepLevel.isEmpty()) {
            obj.insert(QStringLiteral("sleep"), tab.sleepLevel);
            if (!tab.sleepUnloadAfter.isEmpty())
                obj.insert(QStringLiteral("unloadAfter"), tab.sleepUnloadAfter);
        }
        tabsArr.append(obj);
    }
    root.insert(QStringLiteral("tabs"), tabsArr);
    root.insert(QStringLiteral("activeTabId"), snap.activeTabId);

    QJsonArray archivedArr;
    for (auto const& arch : snap.archivedTabs) {
        QJsonObject obj;
        obj.insert(QStringLiteral("archiveId"), arch.archiveId);
        obj.insert(QStringLiteral("title"), arch.title);
        obj.insert(QStringLiteral("url"), arch.url);
        obj.insert(QStringLiteral("faviconSource"), arch.faviconSource);
        obj.insert(QStringLiteral("workspaceId"), arch.workspaceId);
        obj.insert(QStringLiteral("groupId"), arch.groupId);
        obj.insert(QStringLiteral("archivedAtMs"), arch.archivedAtMs);
        if (arch.sandboxed)
            obj.insert(QStringLiteral("sandboxed"), true);
        archivedArr.append(obj);
    }
    root.insert(QStringLiteral("archivedTabs"), archivedArr);

    return root;
}

QJsonObject TabManager::serializeSessionToJson() const
{
    return sessionSnapshotToJson(*captureSessionSnapshot());
}

bool TabManager::restoreSessionFromJson(QJsonObject const& root, bool deferAllTabs, bool allowNewerVersion)
{
    int const version = root.value(QStringLiteral("version")).toInt(-1);
    if (version < 1 || (!allowNewerVersion && version != SessionStore::kSchemaVersion))
        return false;
    if (!root.contains(QStringLiteral("tabs")) || !root.value(QStringLiteral("tabs")).isArray())
        return false;

    // An empty `tabs` array is still a real session (RAV-56 bug 3): agent tabs are never saved,
    // so a user whose last own tab closed while an agent tab was open saves zero tabs. Restore
    // Spaces, folders and the archive anyway, then open the welcome tab (end of this function).
    QJsonArray const tabsArr = root.value(QStringLiteral("tabs")).toArray();

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();

    // 1. Workspaces (always guarantee at least one valid workspace)
    QVector<WorkspaceEntry> nextWorkspaces;
    QSet<QString> seenWorkspaceIds;
    int maxSpaceNum = 0;
    bool healedAutomationIcon = false;
    QJsonArray const workspacesArr = root.value(QStringLiteral("workspaces")).toArray();
    for (auto const& v : workspacesArr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || seenWorkspaceIds.contains(id))
            continue;
        seenWorkspaceIds.insert(id);
        maxSpaceNum = std::max(maxSpaceNum, numeric_suffix_for_prefix(id, QStringLiteral("space-")));

        WorkspaceEntry ws;
        ws.id = id;
        ws.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (ws.name.isEmpty())
            ws.name = (id == QStringLiteral("default")) ? QStringLiteral("Personal") : QStringLiteral("Space");
        ws.icon = obj.value(QStringLiteral("icon")).toString().trimmed();
        // Auto-heal legacy Automation Space created with literal "sparkle" icon text (RAV-37).
        if (ws.id.compare(QStringLiteral("automation"), Qt::CaseInsensitive) == 0
            && ws.icon == QStringLiteral("sparkle")) {
            ws.icon.clear();
            healedAutomationIcon = true;
        }
        ws.accent = parse_optional_color(obj.value(QStringLiteral("accent")).toString());
        ws.lastActiveTabId = obj.value(QStringLiteral("lastActiveTabId")).toInt(-1);
        ws.profileKey = obj.value(QStringLiteral("profileKey")).toString().trimmed();
        if (ws.profileKey.isEmpty())
            ws.profileKey = QStringLiteral("space-%1").arg(id);
        QJsonArray const scArr = obj.value(QStringLiteral("startPageShortcuts")).toArray();
        for (auto const& scVal : scArr) {
            if (!scVal.isObject() || ws.startPageShortcuts.size() >= kMaxStartPageShortcuts)
                continue;
            QJsonObject const scObj = scVal.toObject();
            QString const scUrl = normalize_start_page_shortcut_url(scObj.value(QStringLiteral("url")).toString());
            if (scUrl.isEmpty())
                continue;
            bool dup = false;
            for (auto const& existing : ws.startPageShortcuts) {
                if (existing.url == scUrl) {
                    dup = true;
                    break;
                }
            }
            if (dup)
                continue;
            StartPageShortcut sc;
            sc.url = scUrl;
            sc.title = scObj.value(QStringLiteral("title")).toString().trimmed();
            if (sc.title.isEmpty())
                sc.title = displayHostForUrl(scUrl);
            sc.faviconSource = scObj.value(QStringLiteral("faviconSource")).toString().trimmed();
            ws.startPageShortcuts.append(std::move(sc));
        }
        nextWorkspaces.append(ws);
    }
    if (nextWorkspaces.isEmpty()) {
        WorkspaceEntry defaultSpace;
        defaultSpace.id = QStringLiteral("default");
        defaultSpace.name = QStringLiteral("Personal");
        defaultSpace.profileKey = QStringLiteral("space-default");
        nextWorkspaces.append(defaultSpace);
        seenWorkspaceIds.insert(defaultSpace.id);
    }
    QString const fallbackWorkspaceId = seenWorkspaceIds.contains(QStringLiteral("default"))
        ? QStringLiteral("default")
        : nextWorkspaces.first().id;

    // 2. Tab Groups
    QVector<TabGroupEntry> nextGroups;
    QSet<QString> seenGroupIds;
    int maxGroupNum = 0;
    QJsonArray const groupsArr = root.value(QStringLiteral("groups")).toArray();
    for (auto const& v : groupsArr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || seenGroupIds.contains(id))
            continue;
        seenGroupIds.insert(id);
        maxGroupNum = std::max(maxGroupNum, numeric_suffix_for_prefix(id, QStringLiteral("group-")));

        TabGroupEntry grp;
        grp.id = id;
        grp.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (grp.name.isEmpty())
            grp.name = QStringLiteral("Group");
        grp.color = parse_optional_color(obj.value(QStringLiteral("color")).toString());
        grp.isPinned = obj.value(QStringLiteral("isPinned")).toBool(false);
        grp.isExpanded = obj.value(QStringLiteral("isExpanded")).toBool(true);
        if (!grp.isExpanded) {
            QJsonArray const keptArr = obj.value(QStringLiteral("collapsedKeptTabIds")).toArray();
            for (auto const& kv : keptArr) {
                if (!kv.isDouble())
                    continue;
                double const raw = kv.toDouble(-1.0);
                int const keptId = kv.toInt(0);
                if (keptId > 0 && std::floor(raw) == raw && !grp.collapsedKeptTabIds.contains(keptId))
                    grp.collapsedKeptTabIds.append(keptId);
            }
        }
        grp.parentGroupId = obj.value(QStringLiteral("parentGroupId")).toString().trimmed();
        QString const wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        grp.workspaceId = seenWorkspaceIds.contains(wsId) ? wsId : fallbackWorkspaceId;
        grp.viewMode = normalizeGroupViewMode(obj.value(QStringLiteral("viewMode")).toString());
        if (!normalizeSleepPair(obj.value(QStringLiteral("sleep")).toString(),
                obj.value(QStringLiteral("unloadAfter")).toString(), grp.sleepLevel, grp.sleepUnloadAfter)) {
            grp.sleepLevel.clear();
            grp.sleepUnloadAfter.clear();
        }
        nextGroups.append(grp);
    }
    for (auto& grp : nextGroups) {
        if (!grp.parentGroupId.isEmpty()
            && (grp.parentGroupId == grp.id || !seenGroupIds.contains(grp.parentGroupId))) {
            grp.parentGroupId.clear();
        }
    }

    // 3. Tabs
    QVector<TabEntry> nextTabs;
    QSet<int> seenTabIds;
    int maxTabId = 0;
    for (auto const& v : tabsArr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        int id = obj.value(QStringLiteral("id")).toInt(0);
        if (id <= 0 || seenTabIds.contains(id))
            id = maxTabId + 1;
        seenTabIds.insert(id);
        maxTabId = std::max(maxTabId, id);

        QString const rawUrl = obj.value(QStringLiteral("url")).toString().trimmed();
        QString const sanitizedUrl = sanitize_session_url(rawUrl);
        QString const rawTitle = obj.value(QStringLiteral("title")).toString().trimmed();
        QString const parsedInternal = internalPageForUrl(sanitizedUrl);
        // RAV-67 session migration: drop legacy empty / "Ravel — Start" / blank / about:srcdoc tabs
        // so starting on a Space with no real tabs calmly opens the Start Page.
        bool const isLegacyStartTab = parsedInternal.isEmpty()
            && (sanitizedUrl.isEmpty()
                || rawTitle == QStringLiteral("Ravel — Start")
                || rawUrl.startsWith(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive)
                || rawUrl.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0);
        if (isLegacyStartTab)
            continue;

        TabEntry tab;
        tab.id = id;
        tab.url = sanitizedUrl;
        tab.initialUrl = tab.url;
        tab.title = rawTitle;
        if (tab.title.isEmpty()) {
            tab.title = displayHostForUrl(tab.url);
            if (tab.title.isEmpty())
                tab.title = QStringLiteral("New Tab");
        }
        tab.faviconSource = obj.value(QStringLiteral("faviconSource")).toString();
        tab.themeColor = parse_optional_color(obj.value(QStringLiteral("themeColor")).toString());
        tab.isEssential = obj.value(QStringLiteral("isEssential")).toBool(false);
        tab.isPinned = tab.isEssential ? false : obj.value(QStringLiteral("isPinned")).toBool(false);
        QString const grpId = obj.value(QStringLiteral("groupId")).toString().trimmed();
        tab.groupId = (!tab.isEssential && seenGroupIds.contains(grpId)) ? grpId : QString();
        QString const wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        tab.workspaceId = seenWorkspaceIds.contains(wsId) ? wsId : fallbackWorkspaceId;
        qint64 const savedLastActive = static_cast<qint64>(obj.value(QStringLiteral("lastActiveMs")).toDouble(0.0));
        tab.lastActiveMs = savedLastActive > 0 ? savedLastActive : nowMs;
        tab.lastActivatedMs = tab.lastActiveMs;
        tab.isActive = false;
        tab.isLoaded = false;
        tab.explicitlyUnloaded = obj.value(QStringLiteral("unloaded")).toBool(false);
        if (!normalizeSleepPair(obj.value(QStringLiteral("sleep")).toString(),
                obj.value(QStringLiteral("unloadAfter")).toString(), tab.sleepLevel, tab.sleepUnloadAfter)) {
            tab.sleepLevel.clear();
            tab.sleepUnloadAfter.clear();
        }
        applyInternalPageDefaults(tab);
        // Smart resume across a restart (Q4 b): where the user was in a tab Ravel had unloaded.
        // The tab reloads with the site's time parameter, then the restore script puts the scroll
        // and media positions back once it has loaded.
        if (obj.value(QStringLiteral("resume")).isObject() && !tab.url.isEmpty() && tab.internalPage.isEmpty()) {
            DiscardSnapshot resume = DiscardSnapshot::fromResumeJson(obj.value(QStringLiteral("resume")).toObject(), tab.url);
            if (resume.valid) {
                QString const resumeUrl = resume.resumeUrl();
                if (!resumeUrl.isEmpty())
                    tab.initialUrl = resumeUrl;
                tab.discardSnapshot = std::move(resume);
            }
        }
        nextTabs.append(tab);
    }

    auto findNextTabIdx = [&](int tabId) -> int {
        for (int i = 0; i < nextTabs.size(); ++i) {
            if (nextTabs.at(i).id == tabId)
                return i;
        }
        return -1;
    };

    // 4. Stacks (validate >= 2 distinct existing members, bind stackId consistently)
    QVector<TabStackEntry> nextStacks;
    QSet<QString> seenStackIds;
    QSet<int> assignedStackTabs;
    int maxStackNum = 0;
    QJsonArray const stacksArr = root.value(QStringLiteral("stacks")).toArray();
    for (auto const& v : stacksArr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || seenStackIds.contains(id))
            continue;
        bool const isEssential = obj.value(QStringLiteral("isEssential")).toBool(false);
        QString wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        if (!isEssential && !seenWorkspaceIds.contains(wsId))
            wsId = fallbackWorkspaceId;

        QVector<int> validMembers;
        QJsonArray const membersArr = obj.value(QStringLiteral("memberTabIds")).toArray();
        for (auto const& mv : membersArr) {
            int const tid = mv.toInt(-1);
            if (tid <= 0 || assignedStackTabs.contains(tid) || validMembers.contains(tid))
                continue;
            int const tabIdx = findNextTabIdx(tid);
            if (tabIdx < 0)
                continue;
            TabEntry const& tab = nextTabs.at(tabIdx);
            if (tab.isEssential != isEssential)
                continue;
            if (!isEssential && !tab.isPinned)
                continue;
            validMembers.append(tid);
            if (validMembers.size() >= kMaxStackMembers)
                break;
        }
        if (validMembers.size() < 2)
            continue;

        seenStackIds.insert(id);
        maxStackNum = std::max(maxStackNum, numeric_suffix_for_prefix(id, QStringLiteral("stack-")));

        TabStackEntry st;
        st.id = id;
        st.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (st.name.isEmpty())
            st.name = QStringLiteral("Stack");
        st.isEssential = isEssential;
        st.workspaceId = isEssential ? QString() : wsId;
        st.memberTabIds = validMembers;
        int const savedMru = obj.value(QStringLiteral("mruTabId")).toInt(-1);
        st.mruTabId = validMembers.contains(savedMru) ? savedMru : validMembers.first();

        for (int memberId : validMembers) {
            assignedStackTabs.insert(memberId);
            int const tabIdx = findNextTabIdx(memberId);
            if (tabIdx >= 0)
                nextTabs[tabIdx].stackId = st.id;
        }
        nextStacks.append(st);
    }

    // 4b. Split Groups (RAV-29: validate >= 2 distinct existing non-Essential/non-Stack tabs in same workspace)
    QVector<SplitGroupEntry> nextSplitGroups;
    QSet<QString> seenSplitGroupIds;
    QSet<int> assignedSplitTabs;
    int maxSplitNum = 0;
    QJsonArray const splitGroupsArr = root.value(QStringLiteral("splitGroups")).toArray();
    for (auto const& v : splitGroupsArr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString const id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty() || seenSplitGroupIds.contains(id))
            continue;
        QString wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        if (!seenWorkspaceIds.contains(wsId))
            wsId = fallbackWorkspaceId;
        bool const isPinned = obj.value(QStringLiteral("isPinned")).toBool(false);
        QString const grpId = obj.value(QStringLiteral("groupId")).toString().trimmed();
        QString const validGrpId = seenGroupIds.contains(grpId) ? grpId : QString();

        QVector<int> validPanes;
        QVector<qreal> rawRatios;
        QJsonArray const paneIdsArr = obj.value(QStringLiteral("paneTabIds")).toArray();
        QJsonArray const ratiosArr = obj.value(QStringLiteral("paneRatios")).toArray();
        for (int i = 0; i < paneIdsArr.size(); ++i) {
            int const tid = paneIdsArr.at(i).toInt(-1);
            if (tid <= 0 || assignedSplitTabs.contains(tid) || assignedStackTabs.contains(tid) || validPanes.contains(tid))
                continue;
            int const tabIdx = findNextTabIdx(tid);
            if (tabIdx < 0)
                continue;
            TabEntry const& tab = nextTabs.at(tabIdx);
            if (tab.isEssential || !tab.stackId.isEmpty() || tab.workspaceId != wsId)
                continue;
            validPanes.append(tid);
            rawRatios.append(i < ratiosArr.size() ? ratiosArr.at(i).toDouble(0.0) : 0.0);
            if (validPanes.size() >= kMaxSplitPanes)
                break;
        }
        if (validPanes.size() < 2)
            continue;

        seenSplitGroupIds.insert(id);
        maxSplitNum = std::max(maxSplitNum, numeric_suffix_for_prefix(id, QStringLiteral("split-")));

        SplitGroupEntry sg;
        sg.id = id;
        sg.paneTabIds = validPanes;
        sg.paneRatios = normalizeSplitRatios(rawRatios, static_cast<int>(validPanes.size()));
        sg.workspaceId = wsId;
        sg.isPinned = isPinned;
        sg.groupId = validGrpId;

        for (int paneId : validPanes) {
            assignedSplitTabs.insert(paneId);
            int const tabIdx = findNextTabIdx(paneId);
            if (tabIdx >= 0) {
                nextTabs[tabIdx].splitGroupId = sg.id;
                nextTabs[tabIdx].isPinned = sg.isPinned;
                nextTabs[tabIdx].groupId = sg.groupId;
            }
        }
        nextSplitGroups.append(sg);
    }

    // 5. Essential slots ordering (honor saved order, then append any unindexed Essentials)
    QStringList nextEssentialSlots;
    QSet<QString> validEssentialKeys;
    for (auto const& tab : nextTabs) {
        if (tab.isEssential && tab.stackId.isEmpty())
            validEssentialKeys.insert(essential_tab_slot_key(tab.id));
    }
    for (auto const& st : nextStacks) {
        if (st.isEssential)
            validEssentialKeys.insert(essential_stack_slot_key(st.id));
    }
    QJsonArray const savedSlotsArr = root.value(QStringLiteral("essentialSlots")).toArray();
    for (auto const& sv : savedSlotsArr) {
        QString const key = sv.toString().trimmed();
        if (validEssentialKeys.contains(key) && !nextEssentialSlots.contains(key))
            nextEssentialSlots.append(key);
    }
    for (auto const& tab : nextTabs) {
        if (tab.isEssential && tab.stackId.isEmpty()) {
            QString const key = essential_tab_slot_key(tab.id);
            if (!nextEssentialSlots.contains(key))
                nextEssentialSlots.append(key);
        }
    }
    for (auto const& st : nextStacks) {
        if (st.isEssential) {
            QString const key = essential_stack_slot_key(st.id);
            if (!nextEssentialSlots.contains(key))
                nextEssentialSlots.append(key);
        }
    }

    // 6. Active workspace & active tab
    QString const savedWsId = root.value(QStringLiteral("activeWorkspaceId")).toString().trimmed();
    QString const nextActiveWsId = seenWorkspaceIds.contains(savedWsId) ? savedWsId : fallbackWorkspaceId;

    for (auto& ws : nextWorkspaces) {
        if (ws.lastActiveTabId >= 0) {
            int const idx = findNextTabIdx(ws.lastActiveTabId);
            if (idx < 0 || nextTabs.at(idx).isEssential || nextTabs.at(idx).workspaceId != ws.id)
                ws.lastActiveTabId = -1;
        }
    }

    bool const hasExplicitActiveTabId = root.contains(QStringLiteral("activeTabId"));
    int nextActiveTabId = hasExplicitActiveTabId ? root.value(QStringLiteral("activeTabId")).toInt(-1) : -1;
    if (findNextTabIdx(nextActiveTabId) < 0) {
        nextActiveTabId = -1;
        if (!hasExplicitActiveTabId) {
            for (auto const& tab : nextTabs) {
                if (!tab.isEssential && !tab.explicitlyUnloaded && tab.workspaceId == nextActiveWsId) {
                    nextActiveTabId = tab.id;
                    break;
                }
            }
        }
    }

    QString activeSplitId;
    if (int const activeIdx = findNextTabIdx(nextActiveTabId); activeIdx >= 0)
        activeSplitId = nextTabs.at(activeIdx).splitGroupId;

    for (auto& tab : nextTabs) {
        bool const active = (tab.id == nextActiveTabId);
        bool const inActiveSplit = !activeSplitId.isEmpty() && tab.splitGroupId == activeSplitId;
        tab.isActive = active;
        tab.userVisited = active;
        tab.lastVisitedMs = active ? tab.lastActivatedMs : 0;
        // Active tab (and all non-unloaded panes of an active split group!) load immediately
        // (unless caller defers all because a CLI URL will be activated next, or the tab was
        // explicitly unloaded before saving); all other restored tabs start lazily deferred.
        tab.isLoaded = (active || inActiveSplit) && !deferAllTabs && !tab.explicitlyUnloaded;
        if (!tab.internalPage.isEmpty()) {
            tab.isLoaded = true;
            tab.explicitlyUnloaded = false;
        }
        tab.lifecycleState = tab.isActive
            ? LifecycleState::Active
            : (tab.isLoaded ? LifecycleState::Awake : LifecycleState::Discarded);
    }

    // 7. Archived tabs
    QVector<ArchivedTabEntry> nextArchived;
    QSet<QString> seenArchiveIds;
    int maxArchiveNum = 0;
    QJsonArray const archivedArr = root.value(QStringLiteral("archivedTabs")).toArray();
    for (auto const& v : archivedArr) {
        if (!v.isObject())
            continue;
        QJsonObject const obj = v.toObject();
        QString archId = obj.value(QStringLiteral("archiveId")).toString().trimmed();
        if (archId.isEmpty() || seenArchiveIds.contains(archId))
            archId = QStringLiteral("archive-%1").arg(++maxArchiveNum);
        seenArchiveIds.insert(archId);
        maxArchiveNum = std::max(maxArchiveNum, numeric_suffix_for_prefix(archId, QStringLiteral("archive-")));

        ArchivedTabEntry arch;
        arch.archiveId = archId;
        arch.url = obj.value(QStringLiteral("url")).toString().trimmed();
        arch.title = obj.value(QStringLiteral("title")).toString().trimmed();
        if (arch.title.isEmpty())
            arch.title = arch.url.isEmpty() ? QStringLiteral("Archived Tab") : displayHostForUrl(arch.url);
        arch.faviconSource = obj.value(QStringLiteral("faviconSource")).toString();
        QString const wsId = obj.value(QStringLiteral("workspaceId")).toString().trimmed();
        arch.workspaceId = seenWorkspaceIds.contains(wsId) ? wsId : fallbackWorkspaceId;
        QString const grpId = obj.value(QStringLiteral("groupId")).toString().trimmed();
        arch.groupId = seenGroupIds.contains(grpId) ? grpId : QString();
        qint64 const savedArchMs = static_cast<qint64>(obj.value(QStringLiteral("archivedAtMs")).toDouble(0.0));
        arch.archivedAtMs = savedArchMs > 0 ? savedArchMs : nowMs;
        arch.sandboxed = obj.value(QStringLiteral("sandboxed")).toBool(false);
        nextArchived.append(arch);
    }

    // 8. Sidebar state
    QJsonObject const sidebarObj = root.value(QStringLiteral("sidebar")).toObject();
    bool const nextPinnedCollapsed = sidebarObj.value(QStringLiteral("pinnedCollapsed")).toBool(false);

    // Commit atomically into model state while suppressing redundant auto-save triggers.
    m_restoringSession = true;
    m_sessionSaveTimer.stop();

    for (auto& tab : m_tabs)
        disconnectTabConnections(tab);

    beginResetModel();
    m_workspaces = std::move(nextWorkspaces);
    m_groups = std::move(nextGroups);
    m_stacks = std::move(nextStacks);
    m_splitGroups = std::move(nextSplitGroups);
    m_essentialSlots = std::move(nextEssentialSlots);
    m_tabs = std::move(nextTabs);
    m_archivedTabs = std::move(nextArchived);
    m_lastArchivedIds.clear();
    m_tidyUndoState = {};
    m_currentWorkspaceId = nextActiveWsId;
    m_activeTabId = nextActiveTabId;
    m_previousVisitedTabId = -1;
    m_hoveredPaneTabId = -1;
    m_pinnedCollapsed = nextPinnedCollapsed;
    m_nextTabId = std::max(1, maxTabId + 1);
    m_nextGroupId = std::max(1, maxGroupNum + 1);
    m_nextStackId = std::max(1, maxStackNum + 1);
    m_nextSplitGroupId = std::max(1, maxSplitNum + 1);
    int const savedNextWsId = root.value(QStringLiteral("nextWorkspaceId")).toInt(1);
    int maxConfigSpaceNum = 0;
    if (auto* cfg = effectiveConfig()) {
        for (QString const& key : cfg->configuredAutomationSpaceKeys())
            maxConfigSpaceNum = std::max(maxConfigSpaceNum, numeric_suffix_for_prefix(key, QStringLiteral("space-")));
    }
    m_nextWorkspaceId = std::max({ 1, savedNextWsId, maxSpaceNum + 1, maxConfigSpaceNum + 1 });
    m_nextArchiveId = std::max(1, maxArchiveNum + 1);
    endResetModel();

    syncCollapsedKeptTabs();
    migrateLegacySpaceAutomationKeys();
    syncAutomationSpaceState(/*createdOnEnableTransition=*/false);

    if (auto* cfg = effectiveConfig()) {
        if (sidebarObj.contains(QStringLiteral("width")) && sidebarObj.value(QStringLiteral("width")).isDouble()) {
            int const savedWidth = sidebarObj.value(QStringLiteral("width")).toInt(0);
            if (savedWidth >= 180)
                cfg->setSidebarWidth(savedWidth);
        }
        if (sidebarObj.contains(QStringLiteral("collapsed")) && sidebarObj.value(QStringLiteral("collapsed")).isBool())
            cfg->setSidebarCollapsed(sidebarObj.value(QStringLiteral("collapsed")).toBool(false));
    }

    emit countChanged();
    emit pinnedCollapsedChanged();
    emit workspacesChanged();
    emit activeWorkspaceChanged();
    emit activeTabChanged();
    emit activeTabStateChanged();
    emit archiveChanged();
    emit archiveNoticeChanged();
    emit tidyNoticeChanged();
    emit structureChanged();

    m_restoringSession = false;
    if (m_activeTabId < 0) {
        enterRestingStartPage(/*quiet=*/true);
    } else {
        m_startPageHandoffTimer.stop();
        m_startPageState = QStringLiteral("none");
        m_draftReturnTabId = -1;
        m_quietResting = false;
        emit startPageStateChanged();
    }
    if (healedAutomationIcon)
        scheduleSessionSave();
    return true;
}

bool TabManager::loadSession(bool deferAllTabs)
{
    if (m_sessionWriteProtected) {
        m_sessionWriteProtected = false;
        emit sessionWriteProtectedChanged();
    }
    if (!m_sessionNotice.isEmpty()) {
        m_sessionNotice.clear();
        emit sessionNoticeChanged();
    }

    QString const path = sessionPath();
    SessionStore::LoadResult const res = SessionStore::inspectJsonFile(path, SessionStore::kSchemaVersion);
    if (res.status == SessionStore::LoadStatus::Missing)
        return false;

    if (res.status == SessionStore::LoadStatus::NewerVersion) {
        m_sessionWriteProtected = true;
        emit sessionWriteProtectedChanged();
        m_sessionSaveTimer.stop();
        bool const loadedReadable = restoreSessionFromJson(res.root, deferAllTabs, /*allowNewerVersion=*/true);
        m_sessionNotice = QStringLiteral(
            "Your saved tabs are from a newer Ravel, so this version won't overwrite them and changes made now won't be kept.");
        emit sessionNoticeChanged();
        std::cerr << "ravel-shell: session file uses newer schema version " << res.schemaVersion
                  << "; keeping file untouched on disk\n";
        return loadedReadable;
    }

    if (res.status == SessionStore::LoadStatus::Ok) {
        if (restoreSessionFromJson(res.root, deferAllTabs)) {
            if ((!QFileInfo::exists(SessionStore::lastGoodBackupPath(path))
                    || !QFileInfo::exists(SessionStore::dailyBackupPath(path, SessionStore::currentBackupDate())))
                && SessionStore::isMeaningfulSession(res.root)) {
                QFile rawFile(path);
                if (rawFile.open(QIODevice::ReadOnly))
                    SessionStore::updateSessionBackups(path, rawFile.readAll());
            }
            return true;
        }
    }

    // Damaged or unparseable session: keep the bad file aside and restore from the newest good backup.
    QString damagedPath;
    bool const quarantined = SessionStore::quarantineDamagedFile(path, &damagedPath);
    QString const err = res.error.isEmpty() ? QStringLiteral("saved session could not be read") : res.error;
    std::cerr << "ravel-shell: ignoring damaged session file (" << err.toStdString() << ")";
    if (quarantined)
        std::cerr << " — moved aside to " << damagedPath.toStdString();

    QStringList const candidates = SessionStore::listGoodBackupCandidates(path);
    for (QString const& candPath : candidates) {
        SessionStore::LoadResult const cand = SessionStore::inspectJsonFile(candPath, SessionStore::kSchemaVersion);
        if (cand.status != SessionStore::LoadStatus::Ok)
            continue;
        QFile candFile(candPath);
        if (!candFile.open(QIODevice::ReadOnly))
            continue;
        QByteArray const candBytes = candFile.readAll();
        if (!restoreSessionFromJson(cand.root, deferAllTabs))
            continue;
        SessionStore::saveBytesToFile(path, candBytes, nullptr, SessionStore::DirSync::Yes);
        m_sessionNotice = QStringLiteral("Your tabs were restored from a backup.");
        emit sessionNoticeChanged();
        std::cerr << "; restored from backup " << candPath.toStdString() << "\n";
        return true;
    }

    std::cerr << "; starting fresh\n";
    return false;
}

bool TabManager::saveSessionNow()
{
    // Synchronous and durable (quit, update restart, imports, tests): the file is on disk,
    // fsynced and renamed into place before this returns. Any queued background save is
    // dropped (this one is newer) and an in-flight one is waited for, never overtaken.
    m_sessionSaveTimer.stop();
    if (m_restoringSession || m_sessionWriteProtected)
        return false;
    QString const path = sessionPath();
    if (path.isEmpty())
        return false;
    QJsonObject const root = serializeSessionToJson();
    bool const meaningful = SessionStore::isMeaningfulSession(root);
    QString err;
    bool const ok = m_sessionWriter->writeNow(path, SessionStore::encodeSession(root), &err, meaningful);
    if (!ok && !err.isEmpty())
        std::cerr << "ravel-shell: failed to save session (" << err.toStdString() << ")\n";
    return ok;
}

void TabManager::saveSessionInBackground()
{
    // RAV-55 finding 6: the debounced save on tab, Space and folder changes. Only the snapshot
    // runs on the GUI thread; JSON building, encoding, the write and the fsync run on the
    // session writer's thread.
    m_sessionSaveTimer.stop();
    if (m_restoringSession || m_sessionWriteProtected)
        return;
    QString const path = sessionPath();
    if (path.isEmpty())
        return;
    QElapsedTimer t;
    t.start();
    std::shared_ptr<SessionSnapshot const> snap = captureSessionSnapshot();
    qint64 const ns = t.nsecsElapsed();
    m_sessionSnapshotCount++;
    m_sessionSnapshotNsTotal += ns;
    m_sessionSnapshotNsLast = ns;
    m_sessionSnapshotNsMax = std::max(m_sessionSnapshotNsMax, ns);
    if (m_debugSessionSave) {
        std::cerr << "ravel-shell: session snapshot on GUI thread " << (static_cast<double>(ns) / 1e6)
                  << " ms (" << snap->tabs.size() << " tabs), write queued\n";
    }
    m_sessionWriter->submitPayload(path, [snap = std::move(snap)]() -> SessionWriter::Payload {
        QJsonObject const root = sessionSnapshotToJson(*snap);
        return { SessionStore::encodeSession(root), SessionStore::isMeaningfulSession(root) };
    });
}

bool TabManager::waitForSessionWrites(int timeoutMs)
{
    return m_sessionWriter->waitForIdle(timeoutMs);
}

QVariantMap TabManager::sessionSaveStats() const
{
    auto const st = m_sessionWriter->stats();
    QVariantMap out;
    out.insert(QStringLiteral("snapshots"), m_sessionSnapshotCount);
    out.insert(QStringLiteral("snapshotMsLast"), static_cast<double>(m_sessionSnapshotNsLast) / 1e6);
    out.insert(QStringLiteral("snapshotMsMax"), static_cast<double>(m_sessionSnapshotNsMax) / 1e6);
    out.insert(QStringLiteral("snapshotMsMean"),
        m_sessionSnapshotCount > 0 ? static_cast<double>(m_sessionSnapshotNsTotal) / 1e6 / static_cast<double>(m_sessionSnapshotCount) : 0.0);
    out.insert(QStringLiteral("submitted"), st.submitted);
    out.insert(QStringLiteral("written"), st.written);
    out.insert(QStringLiteral("coalesced"), st.coalesced);
    out.insert(QStringLiteral("skippedIdentical"), st.skippedIdentical);
    out.insert(QStringLiteral("failed"), st.failed);
    out.insert(QStringLiteral("syncWrites"), st.syncWrites);
    out.insert(QStringLiteral("busy"), m_sessionWriter->busy());
    return out;
}

QSet<QString> TabManager::importDedupKeysForWorkspace(QString const& workspaceId) const
{
    QSet<QString> keys;
    for (TabEntry const& tab : m_tabs) {
        if (!tab.isEssential && tab.workspaceId != workspaceId)
            continue;
        if (tab.url.isEmpty())
            continue;
        keys.insert(importDedupKey(tab.url));
    }
    return keys;
}

QString TabManager::findImportTargetGroup(
    QString const& workspaceId,
    QString const& parentGroupId,
    QString const& name,
    bool pinned) const
{
    QString const cleanName = sanitizeFolderName(name);
    for (TabGroupEntry const& grp : m_groups) {
        if (grp.workspaceId != workspaceId)
            continue;
        if (grp.isPinned != pinned)
            continue;
        if (grp.parentGroupId != parentGroupId)
            continue;
        if (grp.name.compare(cleanName, Qt::CaseInsensitive) == 0)
            return grp.id;
    }
    return {};
}

TabManager::ImportApplyResult TabManager::applyImportPlan(
    QString const& workspaceId,
    bool pinned,
    QVector<ImportPlanFolder> const& folders,
    QVector<ImportPlanItem> const& items)
{
    ImportApplyResult res;
    if (!workspaceById(workspaceId) || isWorkspaceSandboxed(workspaceId) || isAutomationWorkspace(workspaceId))
        return res;

    QSet<QString> dedupKeys = importDedupKeysForWorkspace(workspaceId);
    int essentialSlotsUsed = static_cast<int>(m_essentialSlots.size());

    struct ValidatedItem {
        QString url;
        QString title;
        QString folderKey;
        bool forcePinned { false };
        bool isEssential { false };
        bool forceToday { false };
    };
    QVector<ValidatedItem> keptItems;
    keptItems.reserve(std::min<int>(static_cast<int>(items.size()), ImportLimits::kMaxImportedItems));

    for (ImportPlanItem const& item : items) {
        auto const sanitized = sanitizeImportUrl(item.url);
        if (sanitized.status != UrlSanitizeStatus::Ok)
            continue;
        QString const key = importDedupKey(sanitized.url);
        if (dedupKeys.contains(key)) {
            ++res.skippedDuplicates;
            continue;
        }
        if (keptItems.size() >= ImportLimits::kMaxImportedItems) {
            ++res.skippedOverLimit;
            continue;
        }
        dedupKeys.insert(key);

        bool makeEssential = item.isEssential;
        bool makeForcePinned = item.forcePinned;
        bool makeForceToday = item.forceToday;
        QString folderKey = item.folderKey;

        if (makeEssential) {
            folderKey.clear();
            makeForceToday = false;
            if (essentialSlotsUsed < ImportLimits::kMaxImportedEssentials) {
                ++essentialSlotsUsed;
                makeForcePinned = false;
            } else {
                // Essentials grid cap reached: keep the link safely as a loose Pinned tab.
                makeEssential = false;
                makeForcePinned = true;
            }
        } else if (makeForceToday) {
            folderKey.clear();
            makeForcePinned = false;
        }

        keptItems.append(ValidatedItem {
            sanitized.url,
            sanitizeImportTitle(item.title, sanitized.url),
            folderKey,
            makeForcePinned,
            makeEssential,
            makeForceToday,
        });
    }

    if (keptItems.isEmpty())
        return res;

    // Determine which plan folders are actually referenced by kept items (plus their parents).
    QHash<QString, ImportPlanFolder> folderByKey;
    folderByKey.reserve(folders.size());
    for (ImportPlanFolder const& f : folders)
        folderByKey.insert(f.key, f);

    QSet<QString> usedFolderKeys;
    for (ValidatedItem const& it : keptItems) {
        if (!it.folderKey.isEmpty() && folderByKey.contains(it.folderKey)) {
            usedFolderKeys.insert(it.folderKey);
            QString const& pKey = folderByKey.value(it.folderKey).parentKey;
            if (!pKey.isEmpty() && folderByKey.contains(pKey))
                usedFolderKeys.insert(pKey);
        }
    }

    // Resolve top-level folders first, then 1-level child subfolders directly in target workspace.
    QHash<QString, QString> resolvedGroupIds;
    auto resolveFolder = [&](ImportPlanFolder const& f) {
        if (!usedFolderKeys.contains(f.key))
            return;
        QString resolvedParentId;
        if (!f.parentKey.isEmpty()) {
            resolvedParentId = resolvedGroupIds.value(f.parentKey);
            if (resolvedParentId.isEmpty())
                return;
        }
        QString const cleanName = sanitizeFolderName(f.name);
        bool const groupPinned = pinned || f.forcePinned;
        QString const existingId = findImportTargetGroup(workspaceId, resolvedParentId, cleanName, groupPinned);
        if (!existingId.isEmpty()) {
            resolvedGroupIds.insert(f.key, existingId);
            ++res.mergedFolders;
            return;
        }
        TabGroupEntry grp;
        grp.id = QStringLiteral("group-%1").arg(m_nextGroupId++);
        grp.name = cleanName;
        grp.color = QColor();
        grp.isPinned = groupPinned;
        grp.isExpanded = false;
        grp.parentGroupId = resolvedParentId;
        grp.workspaceId = workspaceId;
        m_groups.append(grp);
        resolvedGroupIds.insert(f.key, grp.id);
        res.createdGroupIds.append(grp.id);
        ++res.addedFolders;
    };

    for (ImportPlanFolder const& f : folders) {
        if (f.parentKey.isEmpty())
            resolveFolder(f);
    }
    for (ImportPlanFolder const& f : folders) {
        if (!f.parentKey.isEmpty())
            resolveFolder(f);
    }

    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVector<TabEntry> newEntries;
    newEntries.reserve(keptItems.size());
    res.createdTabIds.reserve(keptItems.size());

    for (ValidatedItem const& it : keptItems) {
        TabEntry entry;
        entry.id = m_nextTabId++;
        entry.url = it.url;
        entry.initialUrl = it.url;
        entry.title = it.title;
        entry.faviconSource = QString();
        entry.isLoaded = false;
        entry.explicitlyUnloaded = true;
        entry.lifecycleState = LifecycleState::Discarded;
        entry.isActive = false;
        entry.recentlySpawned = false;
        entry.skipStartPage = true;
        if (it.isEssential) {
            entry.isEssential = true;
            entry.isPinned = false;
            entry.groupId = QString();
            entry.workspaceId = (!m_currentWorkspaceId.isEmpty() && workspaceById(m_currentWorkspaceId))
                ? m_currentWorkspaceId
                : workspaceId;
            res.createdEssentialTabIds.append(entry.id);
            ++res.addedEssentials;
        } else if (it.forceToday) {
            entry.isEssential = false;
            entry.isPinned = false;
            entry.groupId = QString();
            entry.workspaceId = workspaceId;
            ++res.addedOpenTabs;
        } else {
            entry.isEssential = false;
            entry.isPinned = pinned || it.forcePinned;
            entry.groupId = resolvedGroupIds.value(it.folderKey);
            entry.workspaceId = workspaceId;
            if (entry.isPinned)
                ++res.addedPinnedTabs;
            else
                ++res.addedOpenTabs;
        }
        entry.lastActiveMs = nowMs;
        entry.lastActivatedMs = nowMs;
        entry.lastIdleSinceMs = nowMs;
        res.createdTabIds.append(entry.id);
        newEntries.append(std::move(entry));
    }

    int const firstRow = static_cast<int>(m_tabs.size());
    int const lastRow = firstRow + static_cast<int>(newEntries.size()) - 1;
    beginInsertRows(QModelIndex(), firstRow, lastRow);
    for (TabEntry& e : newEntries)
        m_tabs.append(std::move(e));
    endInsertRows();

    for (int essId : res.createdEssentialTabIds) {
        QString const slotKey = essential_tab_slot_key(essId);
        if (!m_essentialSlots.contains(slotKey))
            m_essentialSlots.append(slotKey);
    }

    res.batchId = QStringLiteral("import-%1").arg(m_nextImportBatchId++);
    res.addedTabs = static_cast<int>(res.createdTabIds.size());

    ImportBatchRecord rec;
    rec.batchId = res.batchId;
    rec.workspaceId = workspaceId;
    rec.createdTabIds = res.createdTabIds;
    rec.createdEssentialTabIds = res.createdEssentialTabIds;
    rec.createdGroupIds = res.createdGroupIds;
    m_importBatches.append(std::move(rec));
    while (m_importBatches.size() > 3)
        m_importBatches.removeFirst();

    emit countChanged();
    emit workspacesChanged();
    emit structureChanged();
    emit tabsImported(res.batchId, res.addedTabs);

    if (m_autoSaveEnabled)
        saveSessionNow();

    return res;
}

bool TabManager::undoImportBatch(QString const& batchId)
{
    if (batchId.isEmpty())
        return false;

    int batchIdx = -1;
    for (int i = 0; i < m_importBatches.size(); ++i) {
        if (m_importBatches.at(i).batchId == batchId) {
            batchIdx = i;
            break;
        }
    }
    if (batchIdx < 0)
        return false;

    ImportBatchRecord const rec = m_importBatches.takeAt(batchIdx);
    QSet<int> const batchTabIds(rec.createdTabIds.cbegin(), rec.createdTabIds.cend());
    QSet<int> const batchEssentialTabIds(rec.createdEssentialTabIds.cbegin(), rec.createdEssentialTabIds.cend());

    // Only remove tabs from this batch that still exist, remain unloaded/never woken,
    // and have not been stacked, split, modified across Spaces, or manually promoted/demoted.
    // Newly imported Essentials are undone safely only if still untouched Essentials (with
    // their essentialSlots cleaned up); regular imported tabs manually promoted to Essential
    // by the user survive undo.
    QVector<int> rowsToRemove;
    rowsToRemove.reserve(rec.createdTabIds.size());
    for (int row = 0; row < m_tabs.size(); ++row) {
        TabEntry const& tab = m_tabs.at(row);
        if (!batchTabIds.contains(tab.id))
            continue;
        if (tab.isLoaded || !tab.explicitlyUnloaded || tab.isActive || tab.webView
            || !tab.stackId.isEmpty() || !tab.splitGroupId.isEmpty()) {
            continue;
        }
        bool const wasImportedEssential = batchEssentialTabIds.contains(tab.id);
        if (wasImportedEssential) {
            if (!tab.isEssential)
                continue;
        } else {
            if (tab.isEssential || tab.workspaceId != rec.workspaceId)
                continue;
        }
        rowsToRemove.append(row);
    }

    // Group into contiguous ranges and remove highest first (never pushing onto closed-tabs stack).
    if (!rowsToRemove.isEmpty()) {
        int i = static_cast<int>(rowsToRemove.size()) - 1;
        while (i >= 0) {
            int const rangeEnd = rowsToRemove.at(i);
            int rangeStart = rangeEnd;
            while (i > 0 && rowsToRemove.at(i - 1) == rangeStart - 1) {
                --i;
                rangeStart = rowsToRemove.at(i);
            }
            beginRemoveRows(QModelIndex(), rangeStart, rangeEnd);
            for (int r = rangeStart; r <= rangeEnd; ++r) {
                int const removedId = m_tabs[r].id;
                if (m_tabs[r].isEssential)
                    removeEssentialSlotKey(essential_tab_slot_key(removedId));
                if (m_hoveredPaneTabId == removedId)
                    m_hoveredPaneTabId = -1;
                for (WorkspaceEntry& ws : m_workspaces) {
                    if (ws.lastActiveTabId == removedId)
                        ws.lastActiveTabId = -1;
                }
                disconnectTabConnections(m_tabs[r]);
            }
            m_tabs.erase(m_tabs.begin() + rangeStart, m_tabs.begin() + rangeEnd + 1);
            endRemoveRows();
            --i;
        }
    }

    // Remove groups created by this batch that are now empty (subfolders first, then parents).
    if (!rec.createdGroupIds.isEmpty()) {
        QSet<QString> const batchGroupIds(rec.createdGroupIds.cbegin(), rec.createdGroupIds.cend());
        for (int pass = 0; pass < 2; ++pass) {
            QSet<QString> nonEmptyGroups;
            for (TabEntry const& tab : m_tabs) {
                if (!tab.groupId.isEmpty())
                    nonEmptyGroups.insert(tab.groupId);
            }
            for (TabGroupEntry const& g : m_groups) {
                if (!g.parentGroupId.isEmpty())
                    nonEmptyGroups.insert(g.parentGroupId);
            }
            m_groups.erase(
                std::remove_if(m_groups.begin(), m_groups.end(), [&](TabGroupEntry const& g) {
                    return batchGroupIds.contains(g.id) && !nonEmptyGroups.contains(g.id);
                }),
                m_groups.end());
        }
    }

    emit countChanged();
    emit workspacesChanged();
    emit structureChanged();

    if (m_autoSaveEnabled)
        saveSessionNow();

    return true;
}

}
