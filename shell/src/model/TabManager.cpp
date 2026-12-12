#include "model/TabManager.h"

#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"

#include <LibWebView/Application.h>

#include <QDateTime>
#include <QHash>
#include <QMetaObject>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>

namespace Ravel {

TabManager::TabManager(QObject* parent)
    : QAbstractListModel(parent)
{
}

TabManager::~TabManager()
{
    if (m_boundToWebApp) {
        RavelWebViewItem::setNewWebViewCallback({});
        if (WebView::Application::is_initialized())
            RavelWebApplication::the().set_open_url_in_new_tab_handler({});
    }
    for (auto& tab : m_tabs)
        disconnectTabConnections(tab);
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
    case RecentlySpawnedRole:
        return tab.recentlySpawned;
    case IsPinnedRole:
        return tab.isPinned;
    case GroupIdRole:
        return tab.groupId;
    case WorkspaceIdRole:
        return tab.workspaceId;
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
        { RecentlySpawnedRole, QByteArrayLiteral("recentlySpawned") },
        { IsPinnedRole, QByteArrayLiteral("isPinned") },
        { GroupIdRole, QByteArrayLiteral("groupId") },
        { WorkspaceIdRole, QByteArrayLiteral("workspaceId") },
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
    return tab ? tab->canGoBack : false;
}

bool TabManager::activeCanGoForward() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->canGoForward : false;
}

QString TabManager::activeHoveredUrl() const
{
    auto const* tab = tabById(m_activeTabId);
    return tab ? tab->hoveredUrl : QString();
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
        if (tab.workspaceId == m_currentWorkspaceId && tab.isPinned)
            ++count;
    }
    return count;
}

int TabManager::todayCount() const
{
    int count = 0;
    for (auto const& tab : m_tabs) {
        if (tab.workspaceId == m_currentWorkspaceId && !tab.isPinned)
            ++count;
    }
    return count;
}

int TabManager::createTabInternal(CreateTabOptions const& opts)
{
    int const row = (opts.insertIndex < 0 || opts.insertIndex > m_tabs.size())
        ? static_cast<int>(m_tabs.size())
        : opts.insertIndex;

    bool const shouldActivate = opts.activate || m_tabs.isEmpty();
    int const prevActiveRow = shouldActivate ? findIndexById(m_activeTabId) : -1;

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
    entry.skipStartPage = opts.skipStartPage;
    entry.isActive = shouldActivate;
    entry.isLoaded = true;
    entry.isPinned = opts.isPinned;
    entry.groupId = opts.groupId;
    entry.workspaceId = opts.workspaceId.isEmpty() ? m_currentWorkspaceId : opts.workspaceId;
    entry.spawnedFromTabId = opts.spawnedFromTabId;
    entry.recentlySpawned = opts.recentlySpawned && !shouldActivate;
    entry.lastActivatedMs = nextActivationTimestamp();

    if (shouldActivate && prevActiveRow >= 0) {
        m_tabs[prevActiveRow].isActive = false;
        emitRowDataChanged(prevActiveRow, { IsActiveRole });
    }

    beginInsertRows(QModelIndex(), row, row);
    m_tabs.insert(row, entry);
    endInsertRows();

    emit countChanged();

    if (shouldActivate) {
        m_activeTabId = entry.id;
        emit activeTabChanged();
        emit activeTabStateChanged();
    }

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

int TabManager::computeSpawnInsertIndex(int sourceTabId, QString& outGroupId, QString& outWorkspaceId) const
{
    outGroupId.clear();
    outWorkspaceId = m_currentWorkspaceId;

    int const sourceIdx = findIndexById(sourceTabId);
    if (sourceIdx < 0)
        return static_cast<int>(m_tabs.size());

    TabEntry const& source = m_tabs.at(sourceIdx);
    outWorkspaceId = source.workspaceId;

    // Spec §4.2: if the source is Pinned, new tabs go to the top of Today (after pinned tabs)
    // and do NOT inherit the pinned folder. Preserve Firefox reading order (A, B, C) when
    // middle-clicking multiple links in a row from the same Pinned tab.
    if (source.isPinned) {
        int insertAt = 0;
        while (insertAt < m_tabs.size() && m_tabs.at(insertAt).isPinned)
            ++insertAt;
        while (insertAt < m_tabs.size()
               && !m_tabs.at(insertAt).isPinned
               && m_tabs.at(insertAt).groupId.isEmpty()
               && m_tabs.at(insertAt).spawnedFromTabId == sourceTabId) {
            ++insertAt;
        }
        return insertAt;
    }

    // Inherit the source's Today Tab Group and append after any existing tabs already
    // spawned directly from this source (Firefox-style reading order).
    outGroupId = source.groupId;
    int insertAt = sourceIdx + 1;
    while (insertAt < m_tabs.size()
           && m_tabs.at(insertAt).spawnedFromTabId == sourceTabId
           && !m_tabs.at(insertAt).isPinned
           && m_tabs.at(insertAt).groupId == source.groupId) {
        ++insertAt;
    }
    return insertAt;
}

int TabManager::openUrlFromSource(QString const& url, bool activate, int sourceTabId, bool skipStartPage)
{
    QString groupId;
    QString workspaceId;
    int const insertIdx = computeSpawnInsertIndex(sourceTabId, groupId, workspaceId);

    int spawnedFrom = -1;
    if (sourceTabId > 0 && tabById(sourceTabId) != nullptr)
        spawnedFrom = sourceTabId;

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = activate;
    opts.insertIndex = insertIdx;
    opts.skipStartPage = skipStartPage;
    opts.isPinned = false;
    opts.groupId = groupId;
    opts.workspaceId = workspaceId;
    opts.spawnedFromTabId = spawnedFrom;
    opts.recentlySpawned = !activate;
    return createTabInternal(opts);
}

int TabManager::createTabInGroup(QString const& groupId, QString const& url, bool activate)
{
    auto const* group = groupById(groupId);
    if (!group)
        return createTab(url, activate);

    // Insert after the last existing member of this group (if any), else at end.
    int insertIdx = -1;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs.at(i).groupId == groupId)
            insertIdx = i + 1;
    }

    CreateTabOptions opts;
    opts.url = url;
    opts.activate = activate;
    opts.insertIndex = insertIdx;
    opts.isPinned = group->isPinned;
    opts.groupId = group->id;
    opts.workspaceId = group->workspaceId;
    return createTabInternal(opts);
}

int TabManager::duplicateTab(int tabId)
{
    int const sourceIdx = findIndexById(tabId);
    if (sourceIdx < 0)
        return -1;

    TabEntry const source = m_tabs.at(sourceIdx);
    CreateTabOptions opts;
    opts.url = source.url;
    opts.activate = true;
    opts.insertIndex = sourceIdx + 1;
    opts.isPinned = source.isPinned;
    opts.groupId = source.groupId;
    opts.workspaceId = source.workspaceId;
    opts.titleOverride = source.title;
    return createTabInternal(opts);
}

bool TabManager::activateTab(int tabId)
{
    int const targetRow = findIndexById(tabId);
    if (targetRow < 0)
        return false;
    if (m_activeTabId == tabId) {
        m_tabs[targetRow].lastActivatedMs = nextActivationTimestamp();
        return true;
    }

    int const prevRow = findIndexById(m_activeTabId);
    if (prevRow >= 0) {
        m_tabs[prevRow].isActive = false;
        emitRowDataChanged(prevRow, { IsActiveRole });
    }

    m_tabs[targetRow].isActive = true;
    m_tabs[targetRow].isLoaded = true;
    m_tabs[targetRow].lastActivatedMs = nextActivationTimestamp();
    m_activeTabId = tabId;
    emitRowDataChanged(targetRow, { IsActiveRole, IsLoadedRole });

    emit activeTabChanged();
    emit activeTabStateChanged();
    emit structureChanged();
    return true;
}

bool TabManager::activateTabAt(int index)
{
    if (index < 0 || index >= m_tabs.size())
        return false;
    return activateTab(m_tabs.at(index).id);
}

bool TabManager::closeTab(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;

    bool const wasActive = (m_activeTabId == tabId);
    disconnectTabConnections(m_tabs[row]);
    if (m_tabs[row].webView)
        m_tabs[row].webView->shutdown();

    beginRemoveRows(QModelIndex(), row, row);
    m_tabs.remove(row);
    endRemoveRows();

    emit countChanged();
    emit tabClosed(tabId);

    if (m_tabs.isEmpty()) {
        m_activeTabId = -1;
        // Keep the browser alive with a fresh welcome tab when the last tab closes.
        createTab(QString(), true);
        return true;
    }

    if (wasActive) {
        int const nextRow = std::min(row, static_cast<int>(m_tabs.size()) - 1);
        m_activeTabId = -1;
        activateTab(m_tabs.at(nextRow).id);
    } else {
        emit structureChanged();
    }

    return true;
}

void TabManager::cycleNextTab()
{
    if (m_tabs.size() <= 1)
        return;
    int const current = activeIndex();
    int const next = (current < 0) ? 0 : (current + 1) % static_cast<int>(m_tabs.size());
    activateTabAt(next);
}

void TabManager::cyclePreviousTab()
{
    if (m_tabs.size() <= 1)
        return;
    int const current = activeIndex();
    int const n = static_cast<int>(m_tabs.size());
    int const prev = (current <= 0) ? (n - 1) : (current - 1);
    activateTabAt(prev);
}

void TabManager::navigateActive(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return;
    if (m_tabs.isEmpty()) {
        createTab(trimmed, true);
        return;
    }
    if (auto* view = activeWebView()) {
        view->loadUrl(trimmed);
        return;
    }
    // Headless/model-only fallback when no QML RavelWebViewItem is attached yet.
    int const row = activeIndex();
    if (row >= 0) {
        m_tabs[row].url = trimmed;
        m_tabs[row].initialUrl = trimmed;
        QString const host = displayHostForUrl(trimmed);
        if (!host.isEmpty())
            m_tabs[row].title = host;
        emitRowDataChanged(row, { UrlRole, InitialUrlRole, TitleRole });
        emit activeTabStateChanged();
        emit structureChanged();
    }
}

void TabManager::loadStartPageActive()
{
    if (auto* view = activeWebView())
        view->loadStartPage();
}

void TabManager::goBack()
{
    if (auto* view = activeWebView())
        view->goBack();
}

void TabManager::goForward()
{
    if (auto* view = activeWebView())
        view->goForward();
}

void TabManager::reload()
{
    if (auto* view = activeWebView())
        view->reload();
}

void TabManager::stop()
{
    if (auto* view = activeWebView())
        view->stopLoading();
}

void TabManager::setTabPinned(int tabId, bool pinned)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isPinned == pinned)
        return;
    m_tabs[row].isPinned = pinned;

    QList<int> changedRoles { IsPinnedRole };
    // Clear group assignment if the tab's current registered group belongs to the opposite section.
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
    int const row = findIndexById(tabId);
    if (row < 0)
        return;

    bool nextPinned = m_tabs[row].isPinned;
    if (auto const* grp = groupById(groupId))
        nextPinned = grp->isPinned;

    if (m_tabs[row].groupId == groupId && m_tabs[row].isPinned == nextPinned)
        return;

    m_tabs[row].groupId = groupId;
    m_tabs[row].isPinned = nextPinned;
    emitRowDataChanged(row, { GroupIdRole, IsPinnedRole });
    emit structureChanged();
}

void TabManager::setTabLoaded(int tabId, bool loaded)
{
    int const row = findIndexById(tabId);
    if (row < 0 || m_tabs[row].isLoaded == loaded)
        return;
    m_tabs[row].isLoaded = loaded;
    emitRowDataChanged(row, { IsLoadedRole });
    emit structureChanged();
}

bool TabManager::toggleTabMuted(int tabId)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return false;
    bool const nextMuted = !m_tabs[row].isMuted;
    m_tabs[row].isMuted = nextMuted;
    if (m_tabs[row].webView)
        m_tabs[row].webView->setMuted(nextMuted);
    emitRowDataChanged(row, { IsMutedRole });
    emit structureChanged();
    return nextMuted;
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

QString TabManager::createGroup(
    QString const& name,
    bool isPinned,
    QColor const& color,
    QString const& parentGroupId)
{
    bool resolvedPinned = isPinned;
    QString resolvedWorkspace = m_currentWorkspaceId;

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
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    grp->isExpanded = !grp->isExpanded;
    emit structureChanged();
    return true;
}

bool TabManager::setGroupExpanded(QString const& groupId, bool expanded)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;
    if (grp->isExpanded == expanded)
        return true;
    grp->isExpanded = expanded;
    emit structureChanged();
    return true;
}

bool TabManager::setGroupPinned(QString const& groupId, bool pinned)
{
    auto* grp = mutableGroupById(groupId);
    if (!grp)
        return false;

    // Collect this group and any direct child subgroups.
    QSet<QString> affectedGroupIds;
    affectedGroupIds.insert(groupId);
    for (auto const& candidate : m_groups) {
        if (candidate.parentGroupId == groupId)
            affectedGroupIds.insert(candidate.id);
    }

    // If this was a child subgroup whose parent stays in the opposite section, detach it to top-level.
    if (!grp->parentGroupId.isEmpty()) {
        if (auto const* parent = groupById(grp->parentGroupId); parent && parent->isPinned != pinned)
            grp->parentGroupId.clear();
    }

    for (auto& g : m_groups) {
        if (affectedGroupIds.contains(g.id))
            g.isPinned = pinned;
    }

    for (int i = 0; i < m_tabs.size(); ++i) {
        if (affectedGroupIds.contains(m_tabs[i].groupId) && m_tabs[i].isPinned != pinned) {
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

    // Remove the groups first so no surviving or freshly created tab references them.
    m_groups.erase(
        std::remove_if(m_groups.begin(), m_groups.end(), [&](TabGroupEntry const& g) {
            return closingGroups.contains(g.id);
        }),
        m_groups.end());

    // Collect indices of member tabs to close.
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

    if (m_tabs.isEmpty()) {
        m_activeTabId = -1;
        createTab(QString(), true);
        return true;
    }

    if (closedActive) {
        int const nextRow = std::clamp(firstClosedRow, 0, static_cast<int>(m_tabs.size()) - 1);
        m_activeTabId = -1;
        activateTab(m_tabs.at(nextRow).id);
    } else {
        emit structureChanged();
    }

    return true;
}

QString TabManager::addTabToNewGroup(int tabId, QString const& name)
{
    int const row = findIndexById(tabId);
    if (row < 0)
        return {};

    bool const pinned = m_tabs.at(row).isPinned;
    QString const groupId = createGroup(name, pinned);
    if (groupId.isEmpty())
        return {};

    m_tabs[row].groupId = groupId;
    emitRowDataChanged(row, { GroupIdRole });
    emit structureChanged();
    return groupId;
}

QVariantList TabManager::groupsForPicker() const
{
    QVariantList result;
    for (auto const& g : m_groups) {
        if (g.workspaceId != m_currentWorkspaceId)
            continue;
        QVariantMap item;
        item.insert(QStringLiteral("groupId"), g.id);
        item.insert(QStringLiteral("name"), g.name);
        item.insert(QStringLiteral("color"), g.color);
        item.insert(QStringLiteral("isPinned"), g.isPinned);
        item.insert(QStringLiteral("parentGroupId"), g.parentGroupId);
        result.append(item);
    }
    return result;
}

int TabManager::clearTodayTabs()
{
    QVector<int> rowsToRemove;
    bool clearedActive = false;
    for (int i = 0; i < m_tabs.size(); ++i) {
        TabEntry const& tab = m_tabs.at(i);
        if (tab.workspaceId == m_currentWorkspaceId && !tab.isPinned) {
            rowsToRemove.append(i);
            if (tab.id == m_activeTabId)
                clearedActive = true;
        }
    }

    int const clearedCount = static_cast<int>(rowsToRemove.size());
    for (int idx = clearedCount - 1; idx >= 0; --idx) {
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

    // Remove empty Today groups in the current workspace.
    qsizetype const groupsBefore = m_groups.size();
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
    bool const groupsChanged = (m_groups.size() != groupsBefore);

    if (clearedCount > 0)
        emit countChanged();

    if (clearedActive) {
        // Activate an existing Pinned tab in this workspace if one exists; otherwise open one fresh start-page tab.
        int fallbackTabId = -1;
        for (auto const& tab : m_tabs) {
            if (tab.workspaceId == m_currentWorkspaceId && tab.isPinned) {
                fallbackTabId = tab.id;
                break;
            }
        }
        m_activeTabId = -1;
        if (fallbackTabId >= 0) {
            activateTab(fallbackTabId);
        } else {
            createTab(QString(), true);
        }
    } else if (clearedCount > 0 || groupsChanged) {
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

    // Collect Today tabs in current workspace.
    QVector<int> todayTabIds;
    for (auto const& tab : m_tabs) {
        if (tab.workspaceId == m_currentWorkspaceId && !tab.isPinned)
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

    // Permute in-place using beginMoveRows/endMoveRows so WebCanvasFrame's Repeater
    // preserves all live RavelWebViewItem instances without reloading pages.
    for (int targetPos = 0; targetPos < todayTabIds.size(); ++targetPos) {
        int const desiredId = todayTabIds.at(targetPos);

        // Find the targetPos-th Today slot in m_tabs.
        int slotIndex = -1;
        int seenToday = 0;
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (m_tabs.at(i).workspaceId == m_currentWorkspaceId && !m_tabs.at(i).isPinned) {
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
    if (normalizedHost == QStringLiteral("wikipedia.org") || normalizedHost.endsWith(QStringLiteral(".wikipedia.org")))
        return QStringLiteral("Wikipedia");
    return normalizedHost;
}

int TabManager::tidyTodayTabs()
{
    // Identify ungrouped Today tabs in the current workspace.
    QVector<int> ungroupedIds;
    QHash<QString, QVector<int>> hostBuckets;
    QStringList hostOrder;

    for (auto const& tab : m_tabs) {
        if (tab.workspaceId != m_currentWorkspaceId || tab.isPinned)
            continue;
        bool const hasValidGroup = !tab.groupId.isEmpty() && groupById(tab.groupId) != nullptr;
        if (hasValidGroup)
            continue;
        ungroupedIds.append(tab.id);
        QUrl const parsed(tab.url.trimmed());
        QString host = parsed.host().toLower();
        if (host.startsWith(QStringLiteral("www.")) && host.size() > 4)
            host = host.mid(4);
        if (!host.isEmpty()) {
            if (!hostBuckets.contains(host))
                hostOrder.append(host);
            hostBuckets[host].append(tab.id);
        }
    }

    if (ungroupedIds.isEmpty())
        return 0;

    // Group any domain with 2+ ungrouped Today tabs into a Today Tab Group.
    QSet<int> groupedTabIds;
    for (QString const& host : hostOrder) {
        auto const& ids = hostBuckets[host];
        if (ids.size() < 2)
            continue;

        QString const groupName = tidyGroupNameForHost(host);
        QString targetGroupId;
        for (auto const& g : m_groups) {
            if (g.workspaceId == m_currentWorkspaceId && !g.isPinned && g.parentGroupId.isEmpty()
                && g.name.compare(groupName, Qt::CaseInsensitive) == 0) {
                targetGroupId = g.id;
                break;
            }
        }
        if (targetGroupId.isEmpty())
            targetGroupId = createGroup(groupName, /*isPinned=*/false);

        for (int tabId : ids) {
            int const row = findIndexById(tabId);
            if (row >= 0) {
                m_tabs[row].groupId = targetGroupId;
                emitRowDataChanged(row, { GroupIdRole });
                groupedTabIds.insert(tabId);
            }
        }
    }

    // Snapshot remaining ungrouped Today tab order before domain-sorting.
    QVector<int> remainingBefore;
    for (auto const& tab : m_tabs) {
        if (tab.workspaceId == m_currentWorkspaceId && !tab.isPinned
            && (tab.groupId.isEmpty() || groupById(tab.groupId) == nullptr)) {
            remainingBefore.append(tab.id);
        }
    }

    // Sort all Today tabs by domain (moves live rows in-place via beginMoveRows).
    sortTodayTabs(QStringLiteral("domain"));

    QVector<int> remainingAfter;
    for (auto const& tab : m_tabs) {
        if (tab.workspaceId == m_currentWorkspaceId && !tab.isPinned
            && (tab.groupId.isEmpty() || groupById(tab.groupId) == nullptr)) {
            remainingAfter.append(tab.id);
        }
    }

    int sortedMovedCount = 0;
    if (remainingBefore != remainingAfter)
        sortedMovedCount = static_cast<int>(remainingAfter.size());

    emit structureChanged();
    return static_cast<int>(groupedTabIds.size()) + sortedMovedCount;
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
    entry->isLoaded = true;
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
            m_tabs[row].url = view->url();
            emitRowDataChanged(row, { UrlRole });
            if (m_activeTabId == tabId)
                emit activeTabStateChanged();
            emit structureChanged();
        }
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

    connectProp(&RavelWebViewItem::hoveredUrlChanged, [this, tabId, view]() {
        int const row = findIndexById(tabId);
        if (row < 0)
            return;
        if (m_tabs[row].hoveredUrl != view->hoveredUrl()) {
            m_tabs[row].hoveredUrl = view->hoveredUrl();
            emitRowDataChanged(row, { HoveredUrlRole });
            if (m_activeTabId == tabId)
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

    connectProp(&RavelWebViewItem::activateRequested, [this, tabId]() {
        activateTab(tabId);
    });

    connectProp(&RavelWebViewItem::closeRequested, [this, tabId]() {
        QMetaObject::invokeMethod(
            this,
            [this, tabId]() { closeTab(tabId); },
            Qt::QueuedConnection);
    });

    syncTabFromWebView(tabId, view);
    if (m_activeTabId == tabId)
        emit activeTabChanged();
}

void TabManager::detachWebView(int tabId, RavelWebViewItem* view)
{
    auto* entry = mutableTabById(tabId);
    if (!entry || entry->webView != view)
        return;
    disconnectTabConnections(*entry);
    entry->webView = nullptr;
    if (m_activeTabId == tabId)
        emit activeTabChanged();
}

void TabManager::syncTabFromWebView(int tabId, RavelWebViewItem* view)
{
    int const row = findIndexById(tabId);
    if (row < 0 || !view)
        return;

    auto& tab = m_tabs[row];
    if (!view->title().isEmpty())
        tab.title = view->title();
    if (!view->url().isEmpty())
        tab.url = view->url();
    tab.isLoading = view->isLoading();
    tab.loadProgress = view->loadProgress();
    tab.canGoBack = view->canGoBack();
    tab.canGoForward = view->canGoForward();
    tab.faviconSource = view->faviconSource();
    tab.themeColor = view->themeColor();
    tab.isAudible = view->isAudible();
    tab.isMuted = view->isMuted();
    tab.hoveredUrl = view->hoveredUrl();
    tab.presentationMode = view->presentationMode();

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

    RavelWebViewItem::setNewWebViewCallback(
        [this](int sourceTabId, bool activate, WebView::CanonicalTraversable& traversable) -> String {
            RavelWebViewItem::setPendingParentTraversable(&traversable);
            int const newTabId = openUrlFromSource(QString(), activate, sourceTabId, /*skipStartPage=*/true);
            RavelWebViewItem::setPendingParentTraversable(nullptr);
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
                    openUrlFromSource(serialized, activate, sourceId, /*skipStartPage=*/false);
                },
                Qt::QueuedConnection);
        });
}

void TabManager::focusActiveWebView()
{
    if (auto* view = activeWebView())
        view->forceActiveFocus();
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
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty() || trimmed == QStringLiteral("about:blank"))
        return {};
    if (trimmed.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive))
        return QStringLiteral("data");

    QUrl const parsed = QUrl::fromUserInput(trimmed);
    QString host = parsed.host();
    if (!host.isEmpty()) {
        if (host.startsWith(QStringLiteral("www."), Qt::CaseInsensitive) && host.size() > 4)
            host = host.mid(4);
        return host;
    }

    if (parsed.isLocalFile())
        return parsed.fileName().isEmpty() ? QStringLiteral("file") : parsed.fileName();

    return trimmed;
}

bool TabManager::isUrlInsecure(QString const& rawUrl)
{
    return rawUrl.trimmed().startsWith(QStringLiteral("http://"), Qt::CaseInsensitive);
}

}
