#pragma once

#include "model/TabManager.h"

#include <QAbstractListModel>
#include <QColor>
#include <QMetaObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QVector>

namespace Ravel {

struct WorkspaceRow {
    QString workspaceId;
    QString name;
    QString icon;
    QColor accent;
    bool isActive { false };
    int tabCount { 0 };
    QString profileKey;
    bool agentBusy { false };
    bool needsAttention { false };
    bool isSandboxed { false };
    bool isAutomation { false };

    bool operator==(WorkspaceRow const& other) const = default;
};

// Space switcher model backed by TabManager's Workspace registry (§4.3).
class WorkspacesModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(Ravel::TabManager* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Roles {
        WorkspaceIdRole = Qt::UserRole + 1,
        NameRole,
        IconRole,
        AccentRole,
        IsActiveRole,
        TabCountRole,
        ProfileKeyRole,
        AgentBusyRole,
        AttentionRole,
        IsSandboxedRole,
        IsAutomationRole,
    };
    Q_ENUM(Roles)

    explicit WorkspacesModel(QObject* parent = nullptr);
    ~WorkspacesModel() override = default;

    int rowCount(QModelIndex const& parent = QModelIndex()) const override;
    QVariant data(QModelIndex const& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE int indexOfWorkspace(QString const& workspaceId) const;
    Q_INVOKABLE QVariantMap pagerInfoAt(int row) const;

    TabManager* tabManager() const { return m_tabManager.data(); }
    void setTabManager(TabManager* manager);

signals:
    void tabManagerChanged();
    void countChanged();

private:
    void rebuildRows();
    void updateAgentStatusForWorkspace(QString const& workspaceId);
    void updateAllAgentStatuses();

    QPointer<TabManager> m_tabManager;
    QMetaObject::Connection m_workspacesConn;
    QMetaObject::Connection m_activeConn;
    QMetaObject::Connection m_agentActiveConn;
    QMetaObject::Connection m_agentPausedConn;
    QMetaObject::Connection m_attentionConn;
    QMetaObject::Connection m_sharingConn;
    QVector<WorkspaceRow> m_rows;
};

}
