#include "model/WorkspacesModel.h"

#include "config/RavelConfig.h"

#include <QHash>
#include <QSet>

namespace Ravel {

WorkspacesModel::WorkspacesModel(QObject* parent)
    : QAbstractListModel(parent)
{
    QObject::connect(
        RavelConfig::instance(),
        &RavelConfig::configChanged,
        this,
        &WorkspacesModel::rebuildRows);
}

int WorkspacesModel::rowCount(QModelIndex const& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(m_rows.size());
}

int WorkspacesModel::indexOfWorkspace(QString const& workspaceId) const
{
    for (int row = 0; row < m_rows.size(); ++row) {
        if (m_rows.at(row).workspaceId == workspaceId)
            return row;
    }
    return -1;
}

// A slide needs all of these roles at once for each Space it crosses.
QVariantMap WorkspacesModel::pagerInfoAt(int row) const
{
    if (row < 0 || row >= m_rows.size())
        return {};
    auto const& space = m_rows.at(row);
    return {
        { QStringLiteral("index"), row },
        { QStringLiteral("workspaceId"), space.workspaceId },
        { QStringLiteral("name"), space.name },
        { QStringLiteral("icon"), space.icon },
        { QStringLiteral("accent"), space.accent },
        { QStringLiteral("tabCount"), space.tabCount },
    };
}

QVariant WorkspacesModel::data(QModelIndex const& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};

    WorkspaceRow const& row = m_rows.at(index.row());
    switch (role) {
    case WorkspaceIdRole:
        return row.workspaceId;
    case NameRole:
        return row.name;
    case IconRole:
        return row.icon;
    case AccentRole:
        return row.accent;
    case IsActiveRole:
        return row.isActive;
    case TabCountRole:
        return row.tabCount;
    case ProfileKeyRole:
        return row.profileKey;
    case AgentBusyRole:
        return row.agentBusy;
    case AttentionRole:
        return row.needsAttention;
    case IsSandboxedRole:
        return row.isSandboxed;
    case IsAutomationRole:
        return row.isAutomation;
    default:
        return {};
    }
}

QHash<int, QByteArray> WorkspacesModel::roleNames() const
{
    return {
        { WorkspaceIdRole, QByteArrayLiteral("workspaceId") },
        { NameRole, QByteArrayLiteral("name") },
        { IconRole, QByteArrayLiteral("icon") },
        { AccentRole, QByteArrayLiteral("accent") },
        { IsActiveRole, QByteArrayLiteral("isActive") },
        { TabCountRole, QByteArrayLiteral("tabCount") },
        { ProfileKeyRole, QByteArrayLiteral("profileKey") },
        { AgentBusyRole, QByteArrayLiteral("agentBusy") },
        { AttentionRole, QByteArrayLiteral("needsAttention") },
        { IsSandboxedRole, QByteArrayLiteral("isSandboxed") },
        { IsAutomationRole, QByteArrayLiteral("isAutomation") },
    };
}

void WorkspacesModel::setTabManager(TabManager* manager)
{
    if (m_tabManager == manager)
        return;

    if (m_workspacesConn) {
        QObject::disconnect(m_workspacesConn);
        m_workspacesConn = {};
    }
    if (m_activeConn) {
        QObject::disconnect(m_activeConn);
        m_activeConn = {};
    }
    if (m_agentActiveConn) {
        QObject::disconnect(m_agentActiveConn);
        m_agentActiveConn = {};
    }
    if (m_agentPausedConn) {
        QObject::disconnect(m_agentPausedConn);
        m_agentPausedConn = {};
    }
    if (m_attentionConn) {
        QObject::disconnect(m_attentionConn);
        m_attentionConn = {};
    }
    if (m_sharingConn) {
        QObject::disconnect(m_sharingConn);
        m_sharingConn = {};
    }

    m_tabManager = manager;
    if (m_tabManager) {
        m_workspacesConn = QObject::connect(
            m_tabManager,
            &TabManager::workspacesChanged,
            this,
            &WorkspacesModel::rebuildRows);
        m_activeConn = QObject::connect(
            m_tabManager,
            &TabManager::activeWorkspaceChanged,
            this,
            &WorkspacesModel::rebuildRows);
        m_agentActiveConn = QObject::connect(
            m_tabManager,
            &TabManager::tabAgentActiveChanged,
            this,
            [this](int tabId, bool) {
                if (!m_tabManager)
                    return;
                if (auto const* tab = m_tabManager->tabById(tabId))
                    updateAgentStatusForWorkspace(tab->workspaceId);
                else
                    updateAllAgentStatuses();
            });
        m_agentPausedConn = QObject::connect(
            m_tabManager,
            &TabManager::tabAgentPausedChanged,
            this,
            [this](int tabId, bool) {
                if (!m_tabManager)
                    return;
                if (auto const* tab = m_tabManager->tabById(tabId))
                    updateAgentStatusForWorkspace(tab->workspaceId);
                else
                    updateAllAgentStatuses();
            });
        m_attentionConn = QObject::connect(
            m_tabManager,
            &TabManager::spaceAttentionChanged,
            this,
            &WorkspacesModel::updateAgentStatusForWorkspace);
        m_sharingConn = QObject::connect(
            m_tabManager,
            &TabManager::automationSharingChanged,
            this,
            &WorkspacesModel::updateAllAgentStatuses);
    }

    emit tabManagerChanged();
    rebuildRows();
}

void WorkspacesModel::rebuildRows()
{
    QVector<WorkspaceRow> next;
    if (m_tabManager) {
        QString const activeId = m_tabManager->activeWorkspaceId();
        auto* cfg = m_tabManager->effectiveConfig();
        bool const automationOn = cfg && cfg->automationEnabled();
        bool const automationSpaceVisible = m_tabManager->isAutomationSpaceEffectivelyEnabled();
        QColor const defaultAccent = cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));
        auto const& allTabs = m_tabManager->tabs();
        QHash<QString, int> tabCounts;
        QSet<QString> busyWorkspaces;
        for (TabEntry const& t : allTabs) {
            if (!t.isEssential)
                tabCounts[t.workspaceId] += 1;
            if (automationOn && t.agentActive && !t.agentPaused)
                busyWorkspaces.insert(t.workspaceId);
        }
        for (auto const& ws : m_tabManager->workspaces()) {
            bool const isAuto = m_tabManager->isAutomationWorkspace(ws.id);
            if (isAuto && !automationSpaceVisible)
                continue;
            WorkspaceRow row;
            row.workspaceId = ws.id;
            row.name = ws.name;
            row.icon = ws.icon;
            row.accent = (ws.accent.isValid() && ws.accent.alpha() > 0) ? ws.accent : defaultAccent;
            row.isActive = (ws.id == activeId);
            row.tabCount = tabCounts.value(ws.id, 0);
            row.profileKey = ws.profileKey;
            row.isSandboxed = m_tabManager->isWorkspaceSandboxed(ws.id);
            row.isAutomation = isAuto;
            if (automationOn) {
                row.agentBusy = busyWorkspaces.contains(ws.id) || m_tabManager->hasActiveSharedActivity(ws.id);
                row.needsAttention = m_tabManager->spaceNeedsAttention(ws.id);
            }
            next.append(row);
        }
    }

    int const oldCount = static_cast<int>(m_rows.size());
    int const newCount = static_cast<int>(next.size());

    if (oldCount == newCount) {
        bool sameIds = true;
        for (int i = 0; i < oldCount; ++i) {
            if (m_rows.at(i).workspaceId != next.at(i).workspaceId) {
                sameIds = false;
                break;
            }
        }
        if (sameIds) {
            for (int i = 0; i < oldCount; ++i) {
                if (m_rows.at(i) == next.at(i))
                    continue;
                // A Space switch normally only moves the active marker. Avoid
                // invalidating every role in both delegates for that case.
                m_rows[i].isActive = next.at(i).isActive;
                QModelIndex const idx = index(i, 0);
                if (m_rows.at(i) == next.at(i)) {
                    emit dataChanged(idx, idx, { IsActiveRole });
                } else {
                    m_rows[i] = next.at(i);
                    emit dataChanged(idx, idx);
                }
            }
            return;
        }
        if (oldCount >= 2) {
            int lo = 0;
            while (lo < oldCount && m_rows.at(lo).workspaceId == next.at(lo).workspaceId)
                ++lo;
            int hi = oldCount - 1;
            while (hi > lo && m_rows.at(hi).workspaceId == next.at(hi).workspaceId)
                --hi;

            bool moveRight = (m_rows.at(lo).workspaceId == next.at(hi).workspaceId);
            for (int k = lo; moveRight && k < hi; ++k) {
                if (m_rows.at(k + 1).workspaceId != next.at(k).workspaceId)
                    moveRight = false;
            }
            bool moveLeft = !moveRight && (m_rows.at(hi).workspaceId == next.at(lo).workspaceId);
            for (int k = lo + 1; moveLeft && k <= hi; ++k) {
                if (m_rows.at(k - 1).workspaceId != next.at(k).workspaceId)
                    moveLeft = false;
            }

            if (moveRight || moveLeft) {
                int const from = moveRight ? lo : hi;
                int const to = moveRight ? hi : lo;
                int const destRow = (from < to) ? (to + 1) : to;
                beginMoveRows(QModelIndex(), from, from, QModelIndex(), destRow);
                m_rows.move(from, to);
                endMoveRows();
                for (int i = 0; i < newCount; ++i) {
                    if (m_rows.at(i) == next.at(i))
                        continue;
                    m_rows[i] = next.at(i);
                    QModelIndex const idx = index(i, 0);
                    emit dataChanged(idx, idx);
                }
                return;
            }
        }
    }

    beginResetModel();
    m_rows = next;
    endResetModel();
    if (oldCount != newCount)
        emit countChanged();
}

void WorkspacesModel::updateAgentStatusForWorkspace(QString const& workspaceId)
{
    if (!m_tabManager || workspaceId.isEmpty())
        return;
    auto* cfg = m_tabManager->effectiveConfig();
    bool const automationOn = cfg && cfg->automationEnabled();
    bool busy = false;
    bool attention = false;
    if (automationOn) {
        for (TabEntry const& t : m_tabManager->tabs()) {
            if (t.workspaceId == workspaceId && t.agentActive && !t.agentPaused) {
                busy = true;
                break;
            }
        }
        if (!busy)
            busy = m_tabManager->hasActiveSharedActivity(workspaceId);
        attention = m_tabManager->spaceNeedsAttention(workspaceId);
    }
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).workspaceId != workspaceId)
            continue;
        if (m_rows.at(i).agentBusy == busy && m_rows.at(i).needsAttention == attention)
            return;
        m_rows[i].agentBusy = busy;
        m_rows[i].needsAttention = attention;
        QModelIndex const idx = index(i, 0);
        emit dataChanged(idx, idx, { AgentBusyRole, AttentionRole });
        return;
    }
}

void WorkspacesModel::updateAllAgentStatuses()
{
    if (!m_tabManager)
        return;
    for (int i = 0; i < m_rows.size(); ++i)
        updateAgentStatusForWorkspace(m_rows.at(i).workspaceId);
}

}
