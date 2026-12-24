#include "model/SidebarListModel.h"

#include "config/RavelConfig.h"
#include "model/TabManager.h"

#include <QDateTime>
#include <QSet>
#include <QVariantMap>

namespace Ravel {

SidebarListModel::SidebarListModel(QObject* parent)
    : QAbstractListModel(parent)
{
    setConfig(RavelConfig::instance());
}

SidebarListModel::~SidebarListModel()
{
    if (m_tabStructureConn)
        QObject::disconnect(m_tabStructureConn);
    if (m_workspaceConn)
        QObject::disconnect(m_workspaceConn);
    if (m_workspacesConn)
        QObject::disconnect(m_workspacesConn);
    if (m_archiveNoticeConn)
        QObject::disconnect(m_archiveNoticeConn);
    if (m_startPageConn)
        QObject::disconnect(m_startPageConn);
    if (m_configConn)
        QObject::disconnect(m_configConn);
}

int SidebarListModel::rowCount(QModelIndex const& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(m_rows.size());
}

QVariant SidebarListModel::data(QModelIndex const& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};

    SidebarRow const& row = m_rows.at(index.row());
    switch (role) {
    case KindRole:
        return row.kind;
    case RowKeyRole:
        return row.rowKey;
    case TabIdRole:
        return row.tabId;
    case GroupIdRole:
        return row.groupId;
    case TitleRole:
        return row.title;
    case UrlRole:
        return row.url;
    case FaviconSourceRole:
        return row.faviconSource;
    case DepthRole:
        return row.depth;
    case IsActiveRole:
        return row.isActive;
    case IsLoadedRole:
        return row.isLoaded;
    case IsLoadingRole:
        return row.isLoading;
    case IsAudibleRole:
        return row.isAudible;
    case IsMutedRole:
        return row.isMuted;
    case IsInPipRole:
        return row.isInPip;
    case IsPinnedRole:
        return row.isPinned;
    case IsPeekRole:
        return row.isPeek;
    case IsExpandedRole:
        return row.isExpanded;
    case RecentlySpawnedRole:
        return row.recentlySpawned;
    case GroupColorRole:
        return (row.groupColor.isValid() && row.groupColor.alpha() > 0)
            ? row.groupColor
            : QColor(0, 0, 0, 0);
    case ChildCountRole:
        return row.childCount;
    case ActiveInGroupRole:
        return row.activeInGroup;
    case IsStackRole:
        return row.isStack;
    case StackIdRole:
        return row.stackId;
    case StackNameRole:
        return row.stackName;
    case StackCountRole:
        return row.stackCount;
    case StackFaviconsRole:
        return row.stackFavicons;
    case SplitGroupIdRole:
        return row.splitGroupId;
    case SplitPanesRole:
        return row.splitPanes;
    case ArchiveSoonFractionRole:
        return row.archiveSoonFraction;
    case ArchiveMinutesRemainingRole:
        return row.archiveMinutesRemaining;
    case LifecycleStateRole:
        return row.lifecycleState;
    case AgentActiveRole:
        return row.agentActive;
    case AgentPausedRole:
        return row.agentPaused;
    case AgentTakenOverRole:
        return row.agentTakenOver;
    case LeftForUserRole:
        return row.leftForUser;
    case LeftByAgentRole:
        return row.leftByAgent;
    case ViewModeRole:
        return row.viewMode;
    case TileCountRole:
        return row.tileCount;
    case CanUnloadRole:
        return row.canUnload;
    case IsDraftRole:
        return row.isDraft;
    default:
        return {};
    }
}

QHash<int, QByteArray> SidebarListModel::roleNames() const
{
    return {
        { KindRole, QByteArrayLiteral("kind") },
        { RowKeyRole, QByteArrayLiteral("rowKey") },
        { TabIdRole, QByteArrayLiteral("tabId") },
        { GroupIdRole, QByteArrayLiteral("groupId") },
        { TitleRole, QByteArrayLiteral("title") },
        { UrlRole, QByteArrayLiteral("url") },
        { FaviconSourceRole, QByteArrayLiteral("faviconSource") },
        { DepthRole, QByteArrayLiteral("depth") },
        { IsActiveRole, QByteArrayLiteral("isActive") },
        { IsLoadedRole, QByteArrayLiteral("isLoaded") },
        { IsLoadingRole, QByteArrayLiteral("isLoading") },
        { IsAudibleRole, QByteArrayLiteral("isAudible") },
        { IsMutedRole, QByteArrayLiteral("isMuted") },
        { IsInPipRole, QByteArrayLiteral("isInPip") },
        { IsPinnedRole, QByteArrayLiteral("isPinned") },
        { IsPeekRole, QByteArrayLiteral("isPeek") },
        { IsExpandedRole, QByteArrayLiteral("isExpanded") },
        { RecentlySpawnedRole, QByteArrayLiteral("recentlySpawned") },
        { GroupColorRole, QByteArrayLiteral("groupColor") },
        { ChildCountRole, QByteArrayLiteral("childCount") },
        { ActiveInGroupRole, QByteArrayLiteral("activeInGroup") },
        { IsStackRole, QByteArrayLiteral("isStack") },
        { StackIdRole, QByteArrayLiteral("stackId") },
        { StackNameRole, QByteArrayLiteral("stackName") },
        { StackCountRole, QByteArrayLiteral("stackCount") },
        { StackFaviconsRole, QByteArrayLiteral("stackFavicons") },
        { SplitGroupIdRole, QByteArrayLiteral("splitGroupId") },
        { SplitPanesRole, QByteArrayLiteral("splitPanes") },
        { ArchiveSoonFractionRole, QByteArrayLiteral("archiveSoonFraction") },
        { ArchiveMinutesRemainingRole, QByteArrayLiteral("archiveMinutesRemaining") },
        { LifecycleStateRole, QByteArrayLiteral("lifecycleState") },
        { AgentActiveRole, QByteArrayLiteral("agentActive") },
        { AgentPausedRole, QByteArrayLiteral("agentPaused") },
        { AgentTakenOverRole, QByteArrayLiteral("agentTakenOver") },
        { LeftForUserRole, QByteArrayLiteral("leftForUser") },
        { LeftByAgentRole, QByteArrayLiteral("leftByAgent") },
        { ViewModeRole, QByteArrayLiteral("viewMode") },
        { TileCountRole, QByteArrayLiteral("tileCount") },
        { CanUnloadRole, QByteArrayLiteral("canUnload") },
        { IsDraftRole, QByteArrayLiteral("isDraft") },
    };
}

void SidebarListModel::setTabManager(TabManager* manager)
{
    if (m_tabManager == manager)
        return;

    if (m_tabStructureConn) {
        QObject::disconnect(m_tabStructureConn);
        m_tabStructureConn = {};
    }
    if (m_workspaceConn) {
        QObject::disconnect(m_workspaceConn);
        m_workspaceConn = {};
    }
    if (m_workspacesConn) {
        QObject::disconnect(m_workspacesConn);
        m_workspacesConn = {};
    }
    if (m_archiveNoticeConn) {
        QObject::disconnect(m_archiveNoticeConn);
        m_archiveNoticeConn = {};
    }
    if (m_startPageConn) {
        QObject::disconnect(m_startPageConn);
        m_startPageConn = {};
    }

    m_tabManager = manager;
    if (m_tabManager) {
        m_tabStructureConn = QObject::connect(
            m_tabManager,
            &TabManager::structureChanged,
            this,
            &SidebarListModel::markDirtyOrRebuild);
        m_archiveNoticeConn = QObject::connect(
            m_tabManager,
            &TabManager::archiveNoticeChanged,
            this,
            &SidebarListModel::markDirtyOrRebuild);
        m_startPageConn = QObject::connect(
            m_tabManager,
            &TabManager::startPageStateChanged,
            this,
            &SidebarListModel::markDirtyOrRebuild);
        updateWorkspaceConnections();
    }

    emit tabManagerChanged();
    emit workspaceIdChanged();
    markDirtyOrRebuild();
}

void SidebarListModel::updateWorkspaceConnections()
{
    if (m_workspaceConn) {
        QObject::disconnect(m_workspaceConn);
        m_workspaceConn = {};
    }
    if (m_workspacesConn) {
        QObject::disconnect(m_workspacesConn);
        m_workspacesConn = {};
    }
    if (!m_tabManager)
        return;

    if (m_workspaceId.isEmpty()) {
        m_workspaceConn = QObject::connect(
            m_tabManager,
            &TabManager::activeWorkspaceChanged,
            this,
            [this]() {
                if (m_deferWorkspaceChanges) {
                    m_dirty = true;
                    return;
                }
                emit workspaceIdChanged();
                markDirtyOrRebuild();
            });
    } else {
        m_workspacesConn = QObject::connect(
            m_tabManager,
            &TabManager::workspacesChanged,
            this,
            [this]() {
                bool const nextMissing = !m_tabManager || m_tabManager->workspaceById(m_workspaceId) == nullptr;
                if (nextMissing != m_workspaceMissing)
                    markDirtyOrRebuild();
            });
    }
}

void SidebarListModel::setWorkspaceId(QString const& workspaceId)
{
    if (m_workspaceId == workspaceId)
        return;
    m_workspaceId = workspaceId;
    updateWorkspaceConnections();
    emit workspaceIdChanged();
    markDirtyOrRebuild();
}

void SidebarListModel::setActive(bool active)
{
    if (m_active == active)
        return;
    m_active = active;
    emit activeChanged();
    if (m_active && m_dirty)
        rebuildRows();
}

void SidebarListModel::setDeferWorkspaceChanges(bool defer)
{
    if (m_deferWorkspaceChanges == defer)
        return;
    m_deferWorkspaceChanges = defer;
    emit deferWorkspaceChangesChanged();
    if (!m_deferWorkspaceChanges && m_active && m_dirty)
        rebuildRows();
}

void SidebarListModel::syncIfDirty()
{
    if (m_dirty)
        rebuildRows();
}

void SidebarListModel::markDirtyOrRebuild()
{
    if (!m_active) {
        if (!m_workspaceId.isEmpty() && m_tabManager && m_tabManager->isStructureChangeActiveTabOnly())
            return;
        m_dirty = true;
        return;
    }
    rebuildRows();
}

QString SidebarListModel::effectiveWorkspaceId() const
{
    if (!m_workspaceId.isEmpty())
        return m_workspaceId;
    return m_tabManager ? m_tabManager->currentWorkspaceId() : QString();
}

void SidebarListModel::setConfig(RavelConfig* cfg)
{
    if (m_config == cfg)
        return;

    if (m_configConn) {
        QObject::disconnect(m_configConn);
        m_configConn = {};
    }

    m_config = cfg;
    if (m_config) {
        m_configConn = QObject::connect(
            m_config,
            &RavelConfig::configChanged,
            this,
            &SidebarListModel::markDirtyOrRebuild);
    }

    emit configChanged();
    markDirtyOrRebuild();
}

void SidebarListModel::setScopeGroupId(QString const& groupId)
{
    if (m_scopeGroupId == groupId)
        return;
    m_scopeGroupId = groupId;
    emit scopeChanged();
    markDirtyOrRebuild();
}

void SidebarListModel::setScopePeekOnly(bool peekOnly)
{
    if (m_scopePeekOnly == peekOnly)
        return;
    m_scopePeekOnly = peekOnly;
    emit scopeChanged();
    markDirtyOrRebuild();
}

void SidebarListModel::setArchiveClockOverrideForTesting(qint64 nowMs)
{
    m_archiveClockOverrideMs = nowMs;
    rebuildRows();
}

int SidebarListModel::rowIndexForTab(int tabId) const
{
    if (tabId < 0)
        return -1;
    if (m_dirty)
        const_cast<SidebarListModel*>(this)->syncIfDirty();
    for (int i = 0; i < m_rows.size(); ++i) {
        SidebarRow const& row = m_rows.at(i);
        if (row.kind == QStringLiteral("tileGrid")) {
            if (row.tileTabIds.contains(tabId))
                return i;
            continue;
        }
        if (row.kind == QStringLiteral("split")) {
            if (m_tabManager) {
                if (auto const* sg = m_tabManager->splitGroupById(row.splitGroupId)) {
                    if (sg->paneTabIds.contains(tabId))
                        return i;
                }
            }
            continue;
        }
        if (row.kind != QStringLiteral("tab"))
            continue;
        if (row.tabId == tabId)
            return i;
        if (row.isStack && m_tabManager) {
            if (auto const* st = m_tabManager->stackById(row.stackId)) {
                if (st->memberTabIds.contains(tabId))
                    return i;
            }
        }
    }
    return -1;
}

int SidebarListModel::rowIndexForGroup(QString const& groupId) const
{
    if (groupId.isEmpty())
        return -1;
    if (m_dirty)
        const_cast<SidebarListModel*>(this)->syncIfDirty();
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).kind == QStringLiteral("group") && m_rows.at(i).groupId == groupId)
            return i;
    }
    return -1;
}

int SidebarListModel::rowIndexForStack(QString const& stackId) const
{
    if (stackId.isEmpty())
        return -1;
    if (m_dirty)
        const_cast<SidebarListModel*>(this)->syncIfDirty();
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).kind == QStringLiteral("tab") && m_rows.at(i).isStack && m_rows.at(i).stackId == stackId)
            return i;
    }
    return -1;
}

int SidebarListModel::rowIndexForSplitGroup(QString const& splitGroupId) const
{
    if (splitGroupId.isEmpty())
        return -1;
    if (m_dirty)
        const_cast<SidebarListModel*>(this)->syncIfDirty();
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).kind == QStringLiteral("split") && m_rows.at(i).splitGroupId == splitGroupId)
            return i;
    }
    return -1;
}

SidebarRow const* SidebarListModel::rowAt(int index) const
{
    if (index < 0 || index >= m_rows.size())
        return nullptr;
    return &m_rows.at(index);
}

QVector<SidebarRow> SidebarListModel::buildRows() const
{
    QVector<SidebarRow> rows;
    if (!m_tabManager)
        return rows;

    bool const explicitMode = !m_workspaceId.isEmpty();
    QString const workspaceId = effectiveWorkspaceId();
    if (explicitMode && m_tabManager->workspaceById(workspaceId) == nullptr)
        return rows;
    QString const collapsedMode = m_config
        ? m_config->collapsedGroupShows()
        : QStringLiteral("active");
    QString const newTabPos = m_config
        ? m_config->newTabPosition()
        : QStringLiteral("bottom");
    qint64 const nowMs = (m_archiveClockOverrideMs >= 0)
        ? m_archiveClockOverrideMs
        : QDateTime::currentMSecsSinceEpoch();

    auto const& allTabs = m_tabManager->tabs();
    auto const& allGroups = m_tabManager->groups();

    // Index valid groups in this workspace by ID.
    QHash<QString, TabGroupEntry const*> groupMap;
    QHash<QString, QVector<TabGroupEntry const*>> childGroupsByParent;
    for (auto const& grp : allGroups) {
        if (grp.workspaceId != workspaceId)
            continue;
        groupMap.insert(grp.id, &grp);
        if (!grp.parentGroupId.isEmpty())
            childGroupsByParent[grp.parentGroupId].append(&grp);
    }

    // Index non-Essential tabs in this workspace by their valid groupId.
    QHash<QString, QVector<TabEntry const*>> tabsByGroup;
    for (auto const& tab : allTabs) {
        // RAV-192: an ordinary tab's row is away while its page is in Mini Ravel.
        if (tab.isEssential || tab.workspaceId != workspaceId || tab.awayInMiniRavel())
            continue;
        if (!tab.groupId.isEmpty() && groupMap.contains(tab.groupId))
            tabsByGroup[tab.groupId].append(&tab);
    }

    auto makeTabRow = [&](TabEntry const& tab, int depth, bool isPeek) -> SidebarRow {
        SidebarRow row;
        row.kind = QStringLiteral("tab");
        row.rowKey = QStringLiteral("tab:%1").arg(tab.id);
        row.tabId = tab.id;
        row.groupId = tab.groupId;
        row.title = tab.title;
        row.url = tab.url;
        row.faviconSource = tab.faviconSource;
        row.depth = depth;
        row.isActive = tab.isActive;
        row.isLoaded = tab.isLoaded;
        row.canUnload = TabManager::canUnloadEntry(tab);
        row.isLoading = tab.isLoading;
        row.lifecycleState = lifecycleStateToString(tab.lifecycleState);
        row.agentActive = tab.agentActive;
        row.agentPaused = tab.agentPaused;
        row.agentTakenOver = tab.agentTakenOver;
        row.leftForUser = tab.leftForUser;
        row.leftByAgent = tab.leftByAgent;
        row.isAudible = tab.isAudible;
        row.isMuted = tab.isMuted;
        row.isInPip = tab.isInPip;
        row.isPinned = tab.isPinned;
        row.isPeek = isPeek;
        row.recentlySpawned = tab.recentlySpawned;
        row.isDraft = tab.isDraftTab;
        if (!tab.isPinned) {
            m_tabManager->computeArchiveWarning(tab, nowMs, row.archiveSoonFraction, row.archiveMinutesRemaining);
        }
        return row;
    };

    // Collapse a Pinned stack into a single row showing up to 3 overlapping favicons,
    // MRU member title, and stackCount chip (§3.5).
    auto makePinnedStackRow = [&](TabStackEntry const& stack, int depth, bool isPeek, QString const& groupId) -> SidebarRow {
        TabEntry const* rep = nullptr;
        TabEntry const* activeMember = nullptr;
        bool anyLoaded = false;
        bool anyCanUnload = false;
        bool anyLoading = false;
        bool anyAudible = false;
        bool anyInPip = false;
        bool anyAgentActive = false;
        bool anyAgentPaused = false;
        bool anyLeftForUser = false;
        QString leftByAgent;
        bool allMuted = true;
        QStringList favicons;
        int validCount = 0;

        for (int memberId : stack.memberTabIds) {
            auto const* m = m_tabManager->tabById(memberId);
            if (!m)
                continue;
            ++validCount;
            if (favicons.size() < 3)
                favicons.append(m->faviconSource);
            if (!rep)
                rep = m;
            if (m->id == stack.mruTabId)
                rep = m;
            if (m->isActive)
                activeMember = m;
            if (m->isLoaded)
                anyLoaded = true;
            if (TabManager::canUnloadEntry(*m))
                anyCanUnload = true;
            if (m->isLoading)
                anyLoading = true;
            if (m->isAudible)
                anyAudible = true;
            if (m->isInPip)
                anyInPip = true;
            if (m->agentActive)
                anyAgentActive = true;
            if (m->agentPaused)
                anyAgentPaused = true;
            if (m->leftForUser) {
                anyLeftForUser = true;
                if (leftByAgent.isEmpty() && !m->leftByAgent.isEmpty())
                    leftByAgent = m->leftByAgent;
            }
            if (!m->isMuted)
                allMuted = false;
        }
        if (activeMember)
            rep = activeMember;

        SidebarRow row;
        row.kind = QStringLiteral("tab");
        row.rowKey = QStringLiteral("stack:%1").arg(stack.id);
        row.tabId = rep ? rep->id : -1;
        row.groupId = groupId;
        row.title = rep ? rep->title : stack.name;
        row.url = rep ? rep->url : QString();
        row.faviconSource = rep ? rep->faviconSource : QString();
        row.depth = depth;
        row.isActive = (activeMember != nullptr);
        row.isLoaded = anyLoaded;
        row.canUnload = anyCanUnload;
        row.isLoading = anyLoading;
        row.lifecycleState = activeMember
            ? QStringLiteral("active")
            : (rep ? lifecycleStateToString(rep->lifecycleState) : QStringLiteral("awake"));
        row.isAudible = anyAudible;
        row.isMuted = anyAudible && allMuted;
        row.isInPip = anyInPip;
        row.agentActive = anyAgentActive;
        row.agentPaused = anyAgentPaused;
        row.leftForUser = anyLeftForUser;
        row.leftByAgent = leftByAgent;
        row.isPinned = true;
        row.isPeek = isPeek;
        row.isStack = true;
        row.stackId = stack.id;
        row.stackName = stack.name;
        row.stackCount = validCount;
        row.stackFavicons = favicons;
        return row;
    };

    auto makeSplitRow = [&](SplitGroupEntry const& sg, int depth, bool isPeek, QString const& groupId) -> SidebarRow {
        TabEntry const* firstPane = nullptr;
        TabEntry const* activePane = nullptr;
        bool anyLoaded = false;
        bool anyCanUnload = false;
        bool anyLoading = false;
        bool anyAudible = false;
        bool anyInPip = false;
        bool anyAgentActive = false;
        bool anyAgentPaused = false;
        bool anyLeftForUser = false;
        QString leftByAgent;
        bool allMuted = true;
        QVariantList panes;

        for (int paneId : sg.paneTabIds) {
            auto const* p = m_tabManager->tabById(paneId);
            if (!p)
                continue;
            if (!firstPane)
                firstPane = p;
            if (p->isActive)
                activePane = p;
            if (p->isLoaded)
                anyLoaded = true;
            if (TabManager::canUnloadEntry(*p))
                anyCanUnload = true;
            if (p->isLoading)
                anyLoading = true;
            if (p->isAudible)
                anyAudible = true;
            if (p->isInPip)
                anyInPip = true;
            if (p->agentActive)
                anyAgentActive = true;
            if (p->agentPaused)
                anyAgentPaused = true;
            if (p->leftForUser) {
                anyLeftForUser = true;
                if (leftByAgent.isEmpty() && !p->leftByAgent.isEmpty())
                    leftByAgent = p->leftByAgent;
            }
            if (!p->isMuted)
                allMuted = false;

            QVariantMap m;
            m.insert(QStringLiteral("tabId"), p->id);
            m.insert(QStringLiteral("title"), p->title);
            m.insert(QStringLiteral("url"), p->url);
            m.insert(QStringLiteral("faviconSource"), p->faviconSource);
            m.insert(QStringLiteral("isActive"), p->isActive);
            m.insert(QStringLiteral("isLoading"), p->isLoading);
            m.insert(QStringLiteral("isLoaded"), p->isLoaded);
            m.insert(QStringLiteral("canUnload"), TabManager::canUnloadEntry(*p));
            m.insert(QStringLiteral("lifecycleState"), lifecycleStateToString(p->lifecycleState));
            m.insert(QStringLiteral("agentActive"), p->agentActive);
            m.insert(QStringLiteral("agentPaused"), p->agentPaused);
            m.insert(QStringLiteral("isAudible"), p->isAudible);
            m.insert(QStringLiteral("isMuted"), p->isMuted);
            m.insert(QStringLiteral("isInPip"), p->isInPip);
            m.insert(QStringLiteral("line"), sg.lineOf(paneId));
            m.insert(QStringLiteral("columns"), sg.columns);
            panes.append(m);
        }

        TabEntry const* rep = activePane ? activePane : firstPane;

        SidebarRow row;
        row.kind = QStringLiteral("split");
        row.rowKey = QStringLiteral("split:%1").arg(sg.id);
        row.tabId = rep ? rep->id : -1;
        row.groupId = groupId;
        row.title = rep ? rep->title : QStringLiteral("Split View");
        row.url = rep ? rep->url : QString();
        row.faviconSource = rep ? rep->faviconSource : QString();
        row.depth = depth;
        row.isActive = (activePane != nullptr);
        row.isLoaded = anyLoaded;
        row.canUnload = anyCanUnload;
        row.isLoading = anyLoading;
        row.lifecycleState = activePane
            ? QStringLiteral("active")
            : (rep ? lifecycleStateToString(rep->lifecycleState) : QStringLiteral("awake"));
        row.isAudible = anyAudible;
        row.isMuted = anyAudible && allMuted;
        row.isInPip = anyInPip;
        row.agentActive = anyAgentActive;
        row.agentPaused = anyAgentPaused;
        row.leftForUser = anyLeftForUser;
        row.leftByAgent = leftByAgent;
        row.isPinned = sg.isPinned;
        row.isPeek = isPeek;
        row.splitGroupId = sg.id;
        row.splitPanes = panes;
        row.isDraft = (rep && rep->isDraftTab);
        return row;
    };

    auto passesCollapsedVisibility = [&](TabEntry const& tab) -> bool {
        return m_tabManager->isTabVisibleInCollapsedFolder(tab, collapsedMode);
    };

    QSet<QString> emittedStacks;
    QSet<QString> emittedSplits;

    auto appendTabOrStack = [&](TabEntry const& tab, int depth, bool isPeek, QSet<QString>& stacksSet) {
        if (!tab.splitGroupId.isEmpty()) {
            if (auto const* sg = m_tabManager->splitGroupById(tab.splitGroupId); sg && sg->paneTabIds.size() >= 2) {
                if (emittedSplits.contains(sg->id))
                    return;
                emittedSplits.insert(sg->id);
                rows.append(makeSplitRow(*sg, depth, isPeek, tab.groupId));
                return;
            }
        }
        if (tab.isPinned && !tab.stackId.isEmpty()) {
            if (auto const* st = m_tabManager->stackById(tab.stackId); st && !st->isEssential) {
                if (stacksSet.contains(st->id))
                    return;
                stacksSet.insert(st->id);
                rows.append(makePinnedStackRow(*st, depth, isPeek, tab.groupId));
                return;
            }
        }
        rows.append(makeTabRow(tab, depth, isPeek));
    };

    // RAV-43: Folder-scoped projection used by FolderTileGrid delegates.
    // Emits ONLY that folder's member tab/stack/split rows at depth=0 (never divider/newTab/group/tileGrid).
    if (!m_scopeGroupId.isEmpty()) {
        auto const* grp = groupMap.value(m_scopeGroupId, nullptr);
        if (!grp)
            return rows;
        if (!m_scopePeekOnly) {
            for (auto const* tab : tabsByGroup.value(grp->id))
                appendTabOrStack(*tab, 0, /*isPeek=*/false, emittedStacks);
        } else {
            for (auto const* tab : tabsByGroup.value(grp->id)) {
                if (passesCollapsedVisibility(*tab))
                    appendTabOrStack(*tab, 0, /*isPeek=*/true, emittedStacks);
            }
            if (grp->parentGroupId.isEmpty()) {
                for (auto const* sub : childGroupsByParent.value(grp->id)) {
                    for (auto const* tab : tabsByGroup.value(sub->id)) {
                        if (passesCollapsedVisibility(*tab))
                            appendTabOrStack(*tab, 0, /*isPeek=*/true, emittedStacks);
                    }
                }
            }
        }
        return rows;
    }

    auto emitTileGridRow = [&](TabGroupEntry const& grp, int tileDepth, bool isPeek, QVector<TabEntry const*> const& candidates) {
        int tileCount = 0;
        QVector<int> tileTabIds;
        bool anyActive = false;

        for (auto const* tab : candidates) {
            if (isPeek && !passesCollapsedVisibility(*tab))
                continue;
            if (!tab->splitGroupId.isEmpty()) {
                if (auto const* sg = m_tabManager->splitGroupById(tab->splitGroupId); sg && sg->paneTabIds.size() >= 2) {
                    if (emittedSplits.contains(sg->id))
                        continue;
                    emittedSplits.insert(sg->id);
                    ++tileCount;
                    for (int paneId : sg->paneTabIds) {
                        tileTabIds.append(paneId);
                        if (auto const* p = m_tabManager->tabById(paneId); p && p->isActive)
                            anyActive = true;
                    }
                    continue;
                }
            }
            if (tab->isPinned && !tab->stackId.isEmpty()) {
                if (auto const* st = m_tabManager->stackById(tab->stackId); st && !st->isEssential) {
                    if (emittedStacks.contains(st->id))
                        continue;
                    emittedStacks.insert(st->id);
                    ++tileCount;
                    for (int memberId : st->memberTabIds) {
                        tileTabIds.append(memberId);
                        if (auto const* m = m_tabManager->tabById(memberId); m && m->isActive)
                            anyActive = true;
                    }
                    continue;
                }
            }
            ++tileCount;
            tileTabIds.append(tab->id);
            if (tab->isActive)
                anyActive = true;
        }

        if (tileCount <= 0)
            return;

        SidebarRow gridRow;
        gridRow.kind = QStringLiteral("tileGrid");
        gridRow.rowKey = QStringLiteral("tiles:%1").arg(grp.id);
        gridRow.groupId = grp.id;
        gridRow.title = grp.name;
        gridRow.depth = tileDepth;
        gridRow.isPinned = grp.isPinned;
        gridRow.isPeek = isPeek;
        gridRow.isActive = anyActive;
        gridRow.groupColor = grp.color;
        gridRow.viewMode = grp.viewMode;
        gridRow.tileCount = tileCount;
        gridRow.tileTabIds = tileTabIds;
        rows.append(gridRow);
    };

    auto computeGroupStats = [&](TabGroupEntry const& grp, int& outCount, bool& outActive) {
        outCount = 0;
        outActive = false;
        auto const directTabs = tabsByGroup.value(grp.id);
        for (auto const* t : directTabs) {
            ++outCount;
            if (t->isActive)
                outActive = true;
        }
        auto const subGroups = childGroupsByParent.value(grp.id);
        for (auto const* sub : subGroups) {
            auto const subTabs = tabsByGroup.value(sub->id);
            for (auto const* t : subTabs) {
                ++outCount;
                if (t->isActive)
                    outActive = true;
            }
        }
    };

    auto emitGroupTree = [&](TabGroupEntry const& grp, int depth) {
        int childCount = 0;
        bool activeInGroup = false;
        computeGroupStats(grp, childCount, activeInGroup);

        SidebarRow gRow;
        gRow.kind = QStringLiteral("group");
        gRow.rowKey = QStringLiteral("group:%1").arg(grp.id);
        gRow.groupId = grp.id;
        gRow.title = grp.name;
        gRow.depth = depth;
        gRow.isPinned = grp.isPinned;
        gRow.isExpanded = grp.isExpanded;
        gRow.groupColor = grp.color;
        gRow.childCount = childCount;
        gRow.activeInGroup = activeInGroup;
        gRow.viewMode = grp.viewMode;
        rows.append(gRow);

        bool const isGrid = (grp.viewMode == QLatin1String("grid"));

        if (grp.isExpanded) {
            if (isGrid) {
                emitTileGridRow(grp, depth + 1, /*isPeek=*/false, tabsByGroup.value(grp.id));
            } else {
                for (auto const* tab : tabsByGroup.value(grp.id))
                    appendTabOrStack(*tab, depth + 1, /*isPeek=*/false, emittedStacks);
            }

            if (depth == 0) {
                for (auto const* sub : childGroupsByParent.value(grp.id)) {
                    int subCount = 0;
                    bool subActive = false;
                    computeGroupStats(*sub, subCount, subActive);

                    SidebarRow subRow;
                    subRow.kind = QStringLiteral("group");
                    subRow.rowKey = QStringLiteral("group:%1").arg(sub->id);
                    subRow.groupId = sub->id;
                    subRow.title = sub->name;
                    subRow.depth = depth + 1;
                    subRow.isPinned = sub->isPinned;
                    subRow.isExpanded = sub->isExpanded;
                    subRow.groupColor = sub->color;
                    subRow.childCount = subCount;
                    subRow.activeInGroup = subActive;
                    subRow.viewMode = sub->viewMode;
                    rows.append(subRow);

                    bool const subIsGrid = (sub->viewMode == QLatin1String("grid"));
                    if (sub->isExpanded) {
                        if (subIsGrid) {
                            emitTileGridRow(*sub, depth + 2, /*isPeek=*/false, tabsByGroup.value(sub->id));
                        } else {
                            for (auto const* tab : tabsByGroup.value(sub->id))
                                appendTabOrStack(*tab, depth + 2, /*isPeek=*/false, emittedStacks);
                        }
                    } else {
                        if (subIsGrid) {
                            emitTileGridRow(*sub, depth + 2, /*isPeek=*/true, tabsByGroup.value(sub->id));
                        } else {
                            for (auto const* tab : tabsByGroup.value(sub->id)) {
                                if (passesCollapsedVisibility(*tab))
                                    appendTabOrStack(*tab, depth + 2, /*isPeek=*/true, emittedStacks);
                            }
                        }
                    }
                }
            }
        } else {
            if (isGrid) {
                QVector<TabEntry const*> peekCandidates = tabsByGroup.value(grp.id);
                if (depth == 0) {
                    for (auto const* sub : childGroupsByParent.value(grp.id))
                        peekCandidates.append(tabsByGroup.value(sub->id));
                }
                emitTileGridRow(grp, depth + 1, /*isPeek=*/true, peekCandidates);
            } else {
                for (auto const* tab : tabsByGroup.value(grp.id)) {
                    if (passesCollapsedVisibility(*tab))
                        appendTabOrStack(*tab, depth + 1, /*isPeek=*/true, emittedStacks);
                }
                if (depth == 0) {
                    for (auto const* sub : childGroupsByParent.value(grp.id)) {
                        for (auto const* tab : tabsByGroup.value(sub->id)) {
                            if (passesCollapsedVisibility(*tab))
                                appendTabOrStack(*tab, depth + 1, /*isPeek=*/true, emittedStacks);
                        }
                    }
                }
            }
        }
    };

    auto resolveTopGroupId = [&](QString const& groupId) -> QString {
        auto const* grp = groupMap.value(groupId, nullptr);
        if (!grp)
            return {};
        if (!grp->parentGroupId.isEmpty() && groupMap.contains(grp->parentGroupId))
            return grp->parentGroupId;
        return grp->id;
    };

    auto emitSection = [&](bool pinnedSection) {
        QSet<QString> emittedTopGroups;
        for (auto const& tab : allTabs) {
            if (tab.isEssential || tab.workspaceId != workspaceId || tab.isPinned != pinnedSection)
                continue;

            QString const topGroupId = resolveTopGroupId(tab.groupId);
            if (!topGroupId.isEmpty()) {
                auto const* topGrp = groupMap.value(topGroupId, nullptr);
                if (topGrp && topGrp->isPinned == pinnedSection) {
                    if (!emittedTopGroups.contains(topGroupId)) {
                        emittedTopGroups.insert(topGroupId);
                        emitGroupTree(*topGrp, 0);
                    }
                    continue;
                }
            }

            if (!tab.awayInMiniRavel())
                appendTabOrStack(tab, 0, /*isPeek=*/false, emittedStacks);
        }

        for (auto const& grp : allGroups) {
            if (grp.workspaceId != workspaceId
                || grp.isPinned != pinnedSection
                || !grp.parentGroupId.isEmpty()
                || emittedTopGroups.contains(grp.id)) {
                continue;
            }
            emittedTopGroups.insert(grp.id);
            emitGroupTree(grp, 0);
        }
    };

    // 1. Pinned section (hidden when pinnedCollapsed is true; explicit mode always shows Pinned)
    if (explicitMode || !m_tabManager->pinnedCollapsed())
        emitSection(/*pinnedSection=*/true);

    // 2. Divider row (ALWAYS present as drop zone & hover control bar)
    {
        SidebarRow divider;
        divider.kind = QStringLiteral("divider");
        divider.rowKey = QStringLiteral("divider");
        rows.append(divider);
    }

    // 3. Optional top "+ New Tab" row directly below divider when sidebar.new_tab_position == "top" (omitted in explicit mode)
    if (!explicitMode && newTabPos == QStringLiteral("top")) {
        SidebarRow newTab;
        newTab.kind = QStringLiteral("newTab");
        newTab.rowKey = QStringLiteral("newTab");
        rows.append(newTab);
    }

    bool const showDraftRow = !explicitMode
        && !m_scopePeekOnly
        && m_scopeGroupId.isEmpty()
        && m_tabManager->activeWorkspaceId() == workspaceId
        && m_tabManager->startPageState() == QLatin1String("draft")
        && m_tabManager->activeTabId() < 0;

    auto appendDraftRow = [&]() {
        SidebarRow draft;
        draft.kind = QStringLiteral("draft");
        draft.rowKey = QStringLiteral("draft");
        draft.title = QStringLiteral("New Tab");
        draft.isActive = true;
        draft.isDraft = true;
        rows.append(draft);
    };

    if (showDraftRow && newTabPos == QStringLiteral("top"))
        appendDraftRow();

    // 4. Today section (archive/clear/tidy undo notices now live in bottom SidebarTray)
    emitSection(/*pinnedSection=*/false);

    if (showDraftRow && newTabPos != QStringLiteral("top"))
        appendDraftRow();

    return rows;
}

QList<int> SidebarListModel::changedRolesBetween(SidebarRow const& a, SidebarRow const& b)
{
    QList<int> roles;
    if (a.kind != b.kind)
        roles.append(KindRole);
    if (a.tabId != b.tabId)
        roles.append(TabIdRole);
    if (a.groupId != b.groupId)
        roles.append(GroupIdRole);
    if (a.title != b.title)
        roles.append(TitleRole);
    if (a.url != b.url)
        roles.append(UrlRole);
    if (a.faviconSource != b.faviconSource)
        roles.append(FaviconSourceRole);
    if (a.depth != b.depth)
        roles.append(DepthRole);
    if (a.isActive != b.isActive)
        roles.append(IsActiveRole);
    if (a.isLoaded != b.isLoaded)
        roles.append(IsLoadedRole);
    if (a.canUnload != b.canUnload)
        roles.append(CanUnloadRole);
    if (a.isLoading != b.isLoading)
        roles.append(IsLoadingRole);
    if (a.isAudible != b.isAudible)
        roles.append(IsAudibleRole);
    if (a.isMuted != b.isMuted)
        roles.append(IsMutedRole);
    if (a.isInPip != b.isInPip)
        roles.append(IsInPipRole);
    if (a.isPinned != b.isPinned)
        roles.append(IsPinnedRole);
    if (a.isPeek != b.isPeek)
        roles.append(IsPeekRole);
    if (a.isExpanded != b.isExpanded)
        roles.append(IsExpandedRole);
    if (a.recentlySpawned != b.recentlySpawned)
        roles.append(RecentlySpawnedRole);
    if (a.groupColor != b.groupColor)
        roles.append(GroupColorRole);
    if (a.childCount != b.childCount)
        roles.append(ChildCountRole);
    if (a.activeInGroup != b.activeInGroup)
        roles.append(ActiveInGroupRole);
    if (a.isStack != b.isStack)
        roles.append(IsStackRole);
    if (a.stackId != b.stackId)
        roles.append(StackIdRole);
    if (a.stackName != b.stackName)
        roles.append(StackNameRole);
    if (a.stackCount != b.stackCount)
        roles.append(StackCountRole);
    if (a.stackFavicons != b.stackFavicons)
        roles.append(StackFaviconsRole);
    if (a.splitGroupId != b.splitGroupId)
        roles.append(SplitGroupIdRole);
    if (a.splitPanes != b.splitPanes)
        roles.append(SplitPanesRole);
    if (a.archiveSoonFraction != b.archiveSoonFraction)
        roles.append(ArchiveSoonFractionRole);
    if (a.archiveMinutesRemaining != b.archiveMinutesRemaining)
        roles.append(ArchiveMinutesRemainingRole);
    if (a.lifecycleState != b.lifecycleState)
        roles.append(LifecycleStateRole);
    if (a.agentActive != b.agentActive)
        roles.append(AgentActiveRole);
    if (a.agentPaused != b.agentPaused)
        roles.append(AgentPausedRole);
    if (a.agentTakenOver != b.agentTakenOver)
        roles.append(AgentTakenOverRole);
    if (a.leftForUser != b.leftForUser)
        roles.append(LeftForUserRole);
    if (a.leftByAgent != b.leftByAgent)
        roles.append(LeftByAgentRole);
    if (a.viewMode != b.viewMode)
        roles.append(ViewModeRole);
    if (a.tileCount != b.tileCount || a.tileTabIds != b.tileTabIds)
        roles.append(TileCountRole);
    if (a.isDraft != b.isDraft)
        roles.append(IsDraftRole);
    return roles;
}

void SidebarListModel::updateTileLayoutMetrics()
{
    int lines = 0;
    int grids = 0;
    int stackedSplits = 0;
    for (auto const& row : m_rows) {
        if (row.kind == QLatin1String("split")) {
            auto const* sg = m_tabManager ? m_tabManager->splitGroupById(row.splitGroupId) : nullptr;
            stackedSplits += sg && sg->isStacked();
        }
        if (row.kind == QLatin1String("tileGrid") && row.tileCount > 0) {
            ++grids;
            lines += (row.tileCount + 2) / 3;
        }
    }
    if (lines != m_tileLineCount || grids != m_tileGridCount || stackedSplits != m_stackedSplitCount) {
        m_stackedSplitCount = stackedSplits;
        m_tileLineCount = lines;
        m_tileGridCount = grids;
        emit tileLayoutChanged();
    }
}

void SidebarListModel::rebuildRows()
{
    m_dirty = false;
    bool const nextMissing = !m_workspaceId.isEmpty()
        && (!m_tabManager || m_tabManager->workspaceById(m_workspaceId) == nullptr);
    if (m_workspaceMissing != nextMissing) {
        m_workspaceMissing = nextMissing;
        emit workspaceIdChanged();
    }
    QString const nextWsId = effectiveWorkspaceId();
    bool const workspaceSwitched = !m_lastBuiltWorkspaceId.isEmpty()
        && nextWsId != m_lastBuiltWorkspaceId;
    m_lastBuiltWorkspaceId = nextWsId;
    if (workspaceSwitched && m_deferWorkspaceChanges)
        emit workspaceIdChanged();
    applyDiff(buildRows(), workspaceSwitched);
}

void SidebarListModel::applyDiff(QVector<SidebarRow> const& nextRows, bool forceFullReplace)
{
    int const oldCount = static_cast<int>(m_rows.size());
    int const newCount = static_cast<int>(nextRows.size());

    // RAV-88: Across a Space switch, never anchor the diff on shared synthetic rows like
    // "divider" or "newTab". Removing rows both above and below a surviving divider while
    // inserting a different Space's rows around it can corrupt QQuickListView's visibleItems
    // when the outgoing Space was scrolled (leaving a blank list with "+ New Tab" at y=0).
    // Replacing all rows in one remove-all + one insert-all keeps ListView reuseItems pooling
    // intact (zero modelReset) and resets originY/contentY cleanly to 0.
    if (forceFullReplace) {
        if (oldCount > 0) {
            beginRemoveRows(QModelIndex(), 0, oldCount - 1);
            m_rows.clear();
            endRemoveRows();
        }
        if (newCount > 0) {
            beginInsertRows(QModelIndex(), 0, newCount - 1);
            m_rows = nextRows;
            endInsertRows();
        }
        if (oldCount != newCount)
            emit countChanged();
        updateTileLayoutMetrics();
        return;
    }

    if (oldCount == newCount) {
        bool sameKeys = true;
        for (int i = 0; i < oldCount; ++i) {
            if (m_rows.at(i).rowKey != nextRows.at(i).rowKey) {
                sameKeys = false;
                break;
            }
        }
        if (sameKeys) {
            for (int i = 0; i < oldCount; ++i) {
                if (m_rows.at(i) == nextRows.at(i))
                    continue;
                QList<int> const roles = changedRolesBetween(m_rows.at(i), nextRows.at(i));
                m_rows[i] = nextRows.at(i);
                if (!roles.isEmpty()) {
                    QModelIndex const idx = index(i, 0);
                    emit dataChanged(idx, idx, roles);
                }
            }
            updateTileLayoutMetrics();
            return;
        }
    }

    QHash<QString, int> nextIndexByKey;
    nextIndexByKey.reserve(newCount);
    for (int i = 0; i < newCount; ++i)
        nextIndexByKey.insert(nextRows.at(i).rowKey, i);

    bool orderPreserved = true;
    int lastSeenNextIdx = -1;
    for (int i = 0; i < oldCount; ++i) {
        auto it = nextIndexByKey.constFind(m_rows.at(i).rowKey);
        if (it == nextIndexByKey.constEnd())
            continue;
        if (*it < lastSeenNextIdx) {
            orderPreserved = false;
            break;
        }
        lastSeenNextIdx = *it;
    }

    if (!orderPreserved) {
        // RAV-43 §2.5: Detect single-item reorder (equal key sets) and emit beginMoveRows
        // so Repeater/ListView delegates stay alive and glide smoothly without resetting.
        if (oldCount == newCount && oldCount >= 2) {
            bool equalKeySets = true;
            for (int i = 0; i < oldCount; ++i) {
                if (!nextIndexByKey.contains(m_rows.at(i).rowKey)) {
                    equalKeySets = false;
                    break;
                }
            }
            if (equalKeySets) {
                int l = 0;
                while (l < oldCount && m_rows.at(l).rowKey == nextRows.at(l).rowKey)
                    ++l;
                int r = oldCount - 1;
                while (r > l && m_rows.at(r).rowKey == nextRows.at(r).rowKey)
                    --r;

                int moveFrom = -1;
                int moveTo = -1;
                if (l < r) {
                    bool movedRight = (m_rows.at(l).rowKey == nextRows.at(r).rowKey);
                    for (int k = l; movedRight && k < r; ++k) {
                        if (m_rows.at(k + 1).rowKey != nextRows.at(k).rowKey)
                            movedRight = false;
                    }
                    if (movedRight) {
                        moveFrom = l;
                        moveTo = r;
                    } else {
                        bool movedLeft = (m_rows.at(r).rowKey == nextRows.at(l).rowKey);
                        for (int k = l; movedLeft && k < r; ++k) {
                            if (m_rows.at(k).rowKey != nextRows.at(k + 1).rowKey)
                                movedLeft = false;
                        }
                        if (movedLeft) {
                            moveFrom = r;
                            moveTo = l;
                        }
                    }
                }

                if (moveFrom >= 0 && moveTo >= 0 && moveFrom != moveTo) {
                    int const destRow = (moveTo > moveFrom) ? (moveTo + 1) : moveTo;
                    beginMoveRows(QModelIndex(), moveFrom, moveFrom, QModelIndex(), destRow);
                    m_rows.move(moveFrom, moveTo);
                    endMoveRows();

                    for (int i = 0; i < newCount; ++i) {
                        if (m_rows.at(i) == nextRows.at(i))
                            continue;
                        QList<int> const roles = changedRolesBetween(m_rows.at(i), nextRows.at(i));
                        m_rows[i] = nextRows.at(i);
                        if (!roles.isEmpty()) {
                            QModelIndex const idx = index(i, 0);
                            emit dataChanged(idx, idx, roles);
                        }
                    }
                    updateTileLayoutMetrics();
                    return;
                }
            }
        }

        beginResetModel();
        m_rows = nextRows;
        endResetModel();
        if (oldCount != newCount)
            emit countChanged();
        updateTileLayoutMetrics();
        return;
    }

    int i = oldCount - 1;
    while (i >= 0) {
        if (nextIndexByKey.contains(m_rows.at(i).rowKey)) {
            --i;
            continue;
        }
        int end = i;
        while (i > 0 && !nextIndexByKey.contains(m_rows.at(i - 1).rowKey))
            --i;
        int start = i;
        beginRemoveRows(QModelIndex(), start, end);
        m_rows.remove(start, end - start + 1);
        endRemoveRows();
        --i;
    }

    int cur = 0;
    while (cur < newCount) {
        if (cur < m_rows.size() && m_rows.at(cur).rowKey == nextRows.at(cur).rowKey) {
            if (!(m_rows.at(cur) == nextRows.at(cur))) {
                QList<int> const roles = changedRolesBetween(m_rows.at(cur), nextRows.at(cur));
                m_rows[cur] = nextRows.at(cur);
                if (!roles.isEmpty()) {
                    QModelIndex const idx = index(cur, 0);
                    emit dataChanged(idx, idx, roles);
                }
            }
            ++cur;
            continue;
        }

        int insertStart = cur;
        int insertEnd = cur;
        while (insertEnd + 1 < newCount
               && !(insertStart < m_rows.size()
                    && m_rows.at(insertStart).rowKey == nextRows.at(insertEnd + 1).rowKey)) {
            ++insertEnd;
        }

        beginInsertRows(QModelIndex(), insertStart, insertEnd);
        for (int k = insertStart; k <= insertEnd; ++k)
            m_rows.insert(k, nextRows.at(k));
        endInsertRows();

        cur = insertEnd + 1;
    }

    if (oldCount != newCount)
        emit countChanged();
    updateTileLayoutMetrics();
}

}
