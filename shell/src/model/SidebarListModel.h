#pragma once

#include "config/RavelConfig.h"
#include "model/TabManager.h"

#include <QAbstractListModel>
#include <QColor>
#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

namespace Ravel {

struct SidebarRow {
    QString kind;
    QString rowKey;
    int tabId { -1 };
    QString groupId;
    QString title;
    QString url;
    QString faviconSource;
    int depth { 0 };
    bool isActive { false };
    bool isLoaded { true };
    // RAV-56: TabManager::canUnloadEntry() for this row's tab (false for Ravel pages like Settings,
    // and for unloaded tabs). The row's trailing button shows − (unload) only when this is true.
    bool canUnload { true };
    bool isLoading { false };
    QString lifecycleState { QStringLiteral("awake") };
    bool agentActive { false };
    bool agentPaused { false };
    bool agentTakenOver { false };
    bool leftForUser { false };
    QString leftByAgent;
    bool isAudible { false };
    bool isMuted { false };
    bool isInPip { false };
    bool isPinned { false };
    bool isPeek { false };
    bool isExpanded { true };
    bool recentlySpawned { false };
    QColor groupColor;
    int childCount { 0 };
    bool activeInGroup { false };
    // Stacked Pinned Tab roles (§3.5)
    bool isStack { false };
    QString stackId;
    QString stackName;
    int stackCount { 0 };
    QStringList stackFavicons;
    // Multi-Pane Split View roles (RAV-29)
    QString splitGroupId;
    QVariantList splitPanes;
    // Today Tab Auto-Archive warning roles (§4.4)
    qreal archiveSoonFraction { 0.0 };
    int archiveMinutesRemaining { -1 };
    // RAV-43 Tile Grid Folder roles
    QString viewMode { QStringLiteral("list") };
    int tileCount { 0 };
    QVector<int> tileTabIds;
    bool isDraft { false };

    bool operator==(SidebarRow const& other) const = default;
};

// Flat, filtered sidebar row projection built from TabManager + RavelConfig (§4.1, §3.5, §4.4).
// Uses minimal row diffing (beginInsertRows/beginRemoveRows/dataChanged) whenever
// relative row order is preserved so Qt Quick ListView animations run smoothly at 120fps.
class SidebarListModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(Ravel::TabManager* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(Ravel::RavelConfig* config READ config WRITE setConfig NOTIFY configChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(QString scopeGroupId READ scopeGroupId WRITE setScopeGroupId NOTIFY scopeChanged)
    Q_PROPERTY(bool scopePeekOnly READ scopePeekOnly WRITE setScopePeekOnly NOTIFY scopeChanged)
    Q_PROPERTY(QString tabFilter READ tabFilter WRITE setTabFilter NOTIFY tabFilterChanged)
    Q_PROPERTY(QString workspaceId READ workspaceId WRITE setWorkspaceId NOTIFY workspaceIdChanged)
    Q_PROPERTY(QString effectiveWorkspaceId READ effectiveWorkspaceId NOTIFY workspaceIdChanged)
    Q_PROPERTY(bool workspaceMissing READ workspaceMissing NOTIFY workspaceIdChanged)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(bool deferWorkspaceChanges READ deferWorkspaceChanges WRITE setDeferWorkspaceChanges NOTIFY deferWorkspaceChangesChanged)
    Q_PROPERTY(int tileLineCount READ tileLineCount NOTIFY tileLayoutChanged)
    Q_PROPERTY(int tileGridCount READ tileGridCount NOTIFY tileLayoutChanged)
    // RAV-309: split rows with a page above another, which take two lines.
    Q_PROPERTY(int stackedSplitCount READ stackedSplitCount NOTIFY tileLayoutChanged)

public:
    enum Roles {
        KindRole = Qt::UserRole + 1,
        RowKeyRole,
        TabIdRole,
        GroupIdRole,
        TitleRole,
        UrlRole,
        FaviconSourceRole,
        DepthRole,
        IsActiveRole,
        IsLoadedRole,
        IsLoadingRole,
        IsAudibleRole,
        IsMutedRole,
        IsInPipRole,
        IsPinnedRole,
        IsPeekRole,
        IsExpandedRole,
        RecentlySpawnedRole,
        GroupColorRole,
        ChildCountRole,
        ActiveInGroupRole,
        IsStackRole,
        StackIdRole,
        StackNameRole,
        StackCountRole,
        StackFaviconsRole,
        SplitGroupIdRole,
        SplitPanesRole,
        ArchiveSoonFractionRole,
        ArchiveMinutesRemainingRole,
        LifecycleStateRole,
        AgentActiveRole,
        AgentPausedRole,
        AgentTakenOverRole,
        LeftForUserRole,
        LeftByAgentRole,
        ViewModeRole,
        TileCountRole,
        CanUnloadRole,
        IsDraftRole,
    };
    Q_ENUM(Roles)

    explicit SidebarListModel(QObject* parent = nullptr);
    ~SidebarListModel() override = default;

    int rowCount(QModelIndex const& parent = QModelIndex()) const override;
    QVariant data(QModelIndex const& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    TabManager* tabManager() const { return m_tabManager.data(); }
    void setTabManager(TabManager* manager);

    RavelConfig* config() const { return m_config.data(); }
    void setConfig(RavelConfig* cfg);

    QString scopeGroupId() const { return m_scopeGroupId; }
    void setScopeGroupId(QString const& groupId);

    bool scopePeekOnly() const { return m_scopePeekOnly; }
    void setScopePeekOnly(bool peekOnly);

    QString tabFilter() const { return m_tabFilter; }
    void setTabFilter(QString const&);
    QString workspaceId() const { return m_workspaceId; }
    void setWorkspaceId(QString const& workspaceId);
    QString effectiveWorkspaceId() const;
    bool workspaceMissing() const { return m_workspaceMissing; }

    bool active() const { return m_active; }
    void setActive(bool active);
    bool deferWorkspaceChanges() const { return m_deferWorkspaceChanges; }
    void setDeferWorkspaceChanges(bool defer);
    Q_INVOKABLE void syncIfDirty();

    int tileLineCount() const { return m_tileLineCount; }
    int tileGridCount() const { return m_tileGridCount; }
    int stackedSplitCount() const { return m_stackedSplitCount; }

    void setArchiveClockOverrideForTesting(qint64 nowMs);

    Q_INVOKABLE int rowIndexForTab(int tabId) const;
    Q_INVOKABLE int rowIndexForGroup(QString const& groupId) const;
    Q_INVOKABLE int rowIndexForStack(QString const& stackId) const;
    Q_INVOKABLE int rowIndexForSplitGroup(QString const& splitGroupId) const;

    SidebarRow const* rowAt(int index) const;

signals:
    void tabManagerChanged();
    void configChanged();
    void countChanged();
    void scopeChanged();
    void tabFilterChanged();
    void workspaceIdChanged();
    void activeChanged();
    void deferWorkspaceChangesChanged();
    void tileLayoutChanged();

private:
    QVector<SidebarRow> buildRows() const;
    void markDirtyOrRebuild();
    void rebuildRows();
    void applyDiff(QVector<SidebarRow> const& nextRows, bool forceFullReplace = false);
    void updateTileLayoutMetrics();
    void updateWorkspaceConnections();
    static QList<int> changedRolesBetween(SidebarRow const& a, SidebarRow const& b);

    QPointer<TabManager> m_tabManager;
    QPointer<RavelConfig> m_config;
    QMetaObject::Connection m_tabStructureConn;
    QMetaObject::Connection m_workspaceConn;
    QMetaObject::Connection m_workspacesConn;
    QMetaObject::Connection m_archiveNoticeConn;
    QMetaObject::Connection m_startPageConn;
    QMetaObject::Connection m_configConn;
    qint64 m_archiveClockOverrideMs { -1 };
    QString m_scopeGroupId;
    bool m_scopePeekOnly { false };
    QString m_tabFilter;
    QString m_workspaceId;
    QString m_lastBuiltWorkspaceId;
    bool m_workspaceMissing { false };
    bool m_active { true };
    bool m_deferWorkspaceChanges { false };
    bool m_dirty { false };
    int m_tileLineCount { 0 };
    int m_tileGridCount { 0 };
    int m_stackedSplitCount { 0 };
    QVector<SidebarRow> m_rows;
};

}
