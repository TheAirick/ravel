#include "model/WorkspacesModel.h"

#include "config/RavelConfig.h"

namespace Ravel {

WorkspacesModel::WorkspacesModel(QObject* parent)
    : QAbstractListModel(parent)
{
    m_configConn = QObject::connect(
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
    }

    emit tabManagerChanged();
    rebuildRows();
}

WorkspaceRow const* WorkspacesModel::workspaceAt(int index) const
{
    if (index < 0 || index >= m_rows.size())
        return nullptr;
    return &m_rows.at(index);
}

void WorkspacesModel::rebuildRows()
{
    QVector<WorkspaceRow> next;
    if (m_tabManager) {
        QString const activeId = m_tabManager->activeWorkspaceId();
        auto* cfg = m_tabManager->effectiveConfig();
        QColor const defaultAccent = cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));
        for (auto const& ws : m_tabManager->workspaces()) {
            WorkspaceRow row;
            row.workspaceId = ws.id;
            row.name = ws.name;
            row.icon = ws.icon;
            row.accent = (ws.accent.isValid() && ws.accent.alpha() > 0) ? ws.accent : defaultAccent;
            row.isActive = (ws.id == activeId);
            row.tabCount = m_tabManager->workspaceTabCount(ws.id);
            row.profileKey = ws.profileKey;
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
                m_rows[i] = next.at(i);
                QModelIndex const idx = index(i, 0);
                emit dataChanged(idx, idx);
            }
            return;
        }
    }

    beginResetModel();
    m_rows = next;
    endResetModel();
    if (oldCount != newCount)
        emit countChanged();
}

}
