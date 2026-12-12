#include "model/SidebarListModel.h"

#include "config/RavelConfig.h"
#include "model/TabManager.h"

#include <QSet>

namespace Ravel {

SidebarListModel::SidebarListModel(QObject* parent)
    : QAbstractListModel(parent)
{
    setConfig(RavelConfig::instance());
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
    case IsPinnedRole:
        return row.isPinned;
    case IsPeekRole:
        return row.isPeek;
    case IsExpandedRole:
        return row.isExpanded;
    case RecentlySpawnedRole:
        return row.recentlySpawned;
    case GroupColorRole:
        return row.groupColor;
    case ChildCountRole:
        return row.childCount;
    case ActiveInGroupRole:
        return row.activeInGroup;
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
        { IsPinnedRole, QByteArrayLiteral("isPinned") },
        { IsPeekRole, QByteArrayLiteral("isPeek") },
        { IsExpandedRole, QByteArrayLiteral("isExpanded") },
        { RecentlySpawnedRole, QByteArrayLiteral("recentlySpawned") },
        { GroupColorRole, QByteArrayLiteral("groupColor") },
        { ChildCountRole, QByteArrayLiteral("childCount") },
        { ActiveInGroupRole, QByteArrayLiteral("activeInGroup") },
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

    m_tabManager = manager;
    if (m_tabManager) {
        m_tabStructureConn = QObject::connect(
            m_tabManager,
            &TabManager::structureChanged,
            this,
            &SidebarListModel::rebuildRows);
    }

    emit tabManagerChanged();
    rebuildRows();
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
            &SidebarListModel::rebuildRows);
    }

    emit configChanged();
    rebuildRows();
}

int SidebarListModel::rowIndexForTab(int tabId) const
{
    if (tabId < 0)
        return -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).kind == QStringLiteral("tab") && m_rows.at(i).tabId == tabId)
            return i;
    }
    return -1;
}

int SidebarListModel::rowIndexForGroup(QString const& groupId) const
{
    if (groupId.isEmpty())
        return -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).kind == QStringLiteral("group") && m_rows.at(i).groupId == groupId)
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

    QString const workspaceId = m_tabManager->currentWorkspaceId();
    QString const collapsedMode = m_config
        ? m_config->collapsedGroupShows()
        : QStringLiteral("active-and-loaded");
    QString const newTabPos = m_config
        ? m_config->newTabPosition()
        : QStringLiteral("bottom");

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

    // Index tabs by their valid groupId.
    QHash<QString, QVector<TabEntry const*>> tabsByGroup;
    for (auto const& tab : allTabs) {
        if (tab.workspaceId != workspaceId)
            continue;
        if (!tab.groupId.isEmpty() && groupMap.contains(tab.groupId))
            tabsByGroup[tab.groupId].append(&tab);
    }

    auto makeTabRow = [](TabEntry const& tab, int depth, bool isPeek) -> SidebarRow {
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
        row.isLoading = tab.isLoading;
        row.isAudible = tab.isAudible;
        row.isMuted = tab.isMuted;
        row.isPinned = tab.isPinned;
        row.isPeek = isPeek;
        row.recentlySpawned = tab.recentlySpawned;
        return row;
    };

    auto passesCollapsedVisibility = [&](TabEntry const& tab) -> bool {
        if (collapsedMode == QStringLiteral("none"))
            return false;
        if (collapsedMode == QStringLiteral("active"))
            return tab.isActive;
        // Default: "active-and-loaded" (Mac Ardia parity, §4.1)
        return tab.isActive || tab.isLoaded;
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
        rows.append(gRow);

        if (grp.isExpanded) {
            // Direct child tabs at depth + 1.
            for (auto const* tab : tabsByGroup.value(grp.id))
                rows.append(makeTabRow(*tab, depth + 1, /*isPeek=*/false));

            // Nested depth-2 subgroups (max depth 2 per §2.6).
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
                    rows.append(subRow);

                    if (sub->isExpanded) {
                        for (auto const* tab : tabsByGroup.value(sub->id))
                            rows.append(makeTabRow(*tab, depth + 2, /*isPeek=*/false));
                    } else {
                        for (auto const* tab : tabsByGroup.value(sub->id)) {
                            if (passesCollapsedVisibility(*tab))
                                rows.append(makeTabRow(*tab, depth + 2, /*isPeek=*/true));
                        }
                    }
                }
            }
        } else {
            // Collapsed group: emit qualifying peek children (including from nested depth-2 subgroups)
            // in tree order at depth + 1 with isPeek = true (§4.1).
            for (auto const* tab : tabsByGroup.value(grp.id)) {
                if (passesCollapsedVisibility(*tab))
                    rows.append(makeTabRow(*tab, depth + 1, /*isPeek=*/true));
            }
            if (depth == 0) {
                for (auto const* sub : childGroupsByParent.value(grp.id)) {
                    for (auto const* tab : tabsByGroup.value(sub->id)) {
                        if (passesCollapsedVisibility(*tab))
                            rows.append(makeTabRow(*tab, depth + 1, /*isPeek=*/true));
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
            if (tab.workspaceId != workspaceId || tab.isPinned != pinnedSection)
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

            // Ungrouped tab (or orphan groupId not registered in TabManager)
            rows.append(makeTabRow(tab, 0, /*isPeek=*/false));
        }

        // Emit any empty top-level groups in this section so newly created groups appear cleanly.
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

    // 1. Pinned section (hidden when pinnedCollapsed is true)
    if (!m_tabManager->pinnedCollapsed())
        emitSection(/*pinnedSection=*/true);

    // 2. Divider row (ALWAYS present as drop zone & hover control bar)
    {
        SidebarRow divider;
        divider.kind = QStringLiteral("divider");
        divider.rowKey = QStringLiteral("divider");
        rows.append(divider);
    }

    // 3. Optional top "+ New Tab" row directly below divider when sidebar.new_tab_position == "top"
    if (newTabPos == QStringLiteral("top")) {
        SidebarRow newTab;
        newTab.kind = QStringLiteral("newTab");
        newTab.rowKey = QStringLiteral("newTab");
        rows.append(newTab);
    }

    // 4. Today section
    emitSection(/*pinnedSection=*/false);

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
    if (a.isLoading != b.isLoading)
        roles.append(IsLoadingRole);
    if (a.isAudible != b.isAudible)
        roles.append(IsAudibleRole);
    if (a.isMuted != b.isMuted)
        roles.append(IsMutedRole);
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
    return roles;
}

void SidebarListModel::rebuildRows()
{
    applyDiff(buildRows());
}

void SidebarListModel::applyDiff(QVector<SidebarRow> const& nextRows)
{
    int const oldCount = static_cast<int>(m_rows.size());
    int const newCount = static_cast<int>(nextRows.size());

    // Fast path 1: identical key sequence -> emit only per-row dataChanged.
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
            return;
        }
    }

    // Check if surviving keys preserve relative order (covers expand/collapse, add/remove tab,
    // pinnedCollapsed toggle, collapsedGroupShows switch, newTabPosition switch).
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
        // Reordering (e.g. sortTodayTabs or pinning/unpinning across sections): clean model reset.
        beginResetModel();
        m_rows = nextRows;
        endResetModel();
        if (oldCount != newCount)
            emit countChanged();
        return;
    }

    // Step 1: Remove absent rows in contiguous backward runs.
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

    // Step 2: Insert new rows in contiguous forward runs and update surviving rows' changed fields.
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
}

}
