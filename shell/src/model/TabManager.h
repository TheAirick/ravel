#pragma once

#include <QAbstractListModel>
#include <QColor>
#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVector>

namespace WebView {
class ViewImplementation;
}

namespace Ravel {

class RavelWebViewItem;

struct TabGroupEntry {
    QString id;
    QString name;
    QColor color;
    bool isPinned { false };
    bool isExpanded { true };
    QString parentGroupId;
    QString workspaceId { QStringLiteral("default") };
};

struct TabEntry {
    int id { 0 };
    QString title;
    QString url;
    QString initialUrl;
    bool skipStartPage { false };
    bool isLoading { false };
    qreal loadProgress { 0.0 };
    bool canGoBack { false };
    bool canGoForward { false };
    QString faviconSource;
    QColor themeColor;
    QString hoveredUrl;
    QString presentationMode { QStringLiteral("none") };
    bool isActive { false };
    bool isLoaded { true };
    bool isAudible { false };
    bool isMuted { false };
    bool recentlySpawned { false };
    qint64 lastActivatedMs { 0 };
    bool isPinned { false };
    QString groupId;
    QString workspaceId { QStringLiteral("default") };
    // Tracks smart middle-click spawn chains (Opus spec §4.2).
    int spawnedFromTabId { -1 };
    QPointer<RavelWebViewItem> webView;
    QVector<QMetaObject::Connection> connections;
};

// Multi-tab model and controller exposed to QML.
// Holds live tab state, Tab Groups, and coordinates one RavelWebViewItem per open tab.
class TabManager : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int activeTabId READ activeTabId NOTIFY activeTabChanged)
    Q_PROPERTY(int activeIndex READ activeIndex NOTIFY activeTabChanged)
    Q_PROPERTY(QString activeTitle READ activeTitle NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeUrl READ activeUrl NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeIsLoading READ activeIsLoading NOTIFY activeTabStateChanged)
    Q_PROPERTY(qreal activeLoadProgress READ activeLoadProgress NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeCanGoBack READ activeCanGoBack NOTIFY activeTabStateChanged)
    Q_PROPERTY(bool activeCanGoForward READ activeCanGoForward NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeHoveredUrl READ activeHoveredUrl NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activePresentationMode READ activePresentationMode NOTIFY activeTabStateChanged)
    Q_PROPERTY(QString activeFaviconSource READ activeFaviconSource NOTIFY activeTabStateChanged)
    Q_PROPERTY(Ravel::RavelWebViewItem* activeWebView READ activeWebView NOTIFY activeTabChanged)
    Q_PROPERTY(bool pinnedCollapsed READ pinnedCollapsed WRITE setPinnedCollapsed NOTIFY pinnedCollapsedChanged)
    Q_PROPERTY(int pinnedCount READ pinnedCount NOTIFY structureChanged)
    Q_PROPERTY(int todayCount READ todayCount NOTIFY structureChanged)
    Q_PROPERTY(QString todaySortMode READ todaySortMode NOTIFY structureChanged)

public:
    enum Roles {
        TabIdRole = Qt::UserRole + 1,
        TitleRole,
        UrlRole,
        InitialUrlRole,
        SkipStartPageRole,
        IsLoadingRole,
        LoadProgressRole,
        CanGoBackRole,
        CanGoForwardRole,
        FaviconSourceRole,
        ThemeColorRole,
        HoveredUrlRole,
        IsActiveRole,
        IsLoadedRole,
        IsAudibleRole,
        IsMutedRole,
        RecentlySpawnedRole,
        IsPinnedRole,
        GroupIdRole,
        WorkspaceIdRole,
    };
    Q_ENUM(Roles)

    explicit TabManager(QObject* parent = nullptr);
    ~TabManager() override;

    int rowCount(QModelIndex const& parent = QModelIndex()) const override;
    QVariant data(QModelIndex const& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    int activeTabId() const { return m_activeTabId; }
    int activeIndex() const;
    QString activeTitle() const;
    QString activeUrl() const;
    bool activeIsLoading() const;
    qreal activeLoadProgress() const;
    bool activeCanGoBack() const;
    bool activeCanGoForward() const;
    QString activeHoveredUrl() const;
    QString activePresentationMode() const;
    QString activeFaviconSource() const;
    RavelWebViewItem* activeWebView() const;

    bool pinnedCollapsed() const { return m_pinnedCollapsed; }
    void setPinnedCollapsed(bool collapsed);
    Q_INVOKABLE void togglePinnedCollapsed();

    int pinnedCount() const;
    int todayCount() const;
    QString todaySortMode() const { return m_todaySortMode; }
    QString currentWorkspaceId() const { return m_currentWorkspaceId; }

    Q_INVOKABLE int createTab(
        QString const& url = QString(),
        bool activate = true,
        int insertIndex = -1,
        bool skipStartPage = false);
    Q_INVOKABLE int openUrlFromSource(
        QString const& url,
        bool activate,
        int sourceTabId,
        bool skipStartPage = false);
    Q_INVOKABLE int createTabInGroup(
        QString const& groupId,
        QString const& url = QString(),
        bool activate = true);
    Q_INVOKABLE int duplicateTab(int tabId);
    Q_INVOKABLE bool activateTab(int tabId);
    Q_INVOKABLE bool activateTabAt(int index);
    Q_INVOKABLE bool closeTab(int tabId);
    Q_INVOKABLE void cycleNextTab();
    Q_INVOKABLE void cyclePreviousTab();

    Q_INVOKABLE void navigateActive(QString const& rawUrl);
    Q_INVOKABLE void loadStartPageActive();
    Q_INVOKABLE void goBack();
    Q_INVOKABLE void goForward();
    Q_INVOKABLE void reload();
    Q_INVOKABLE void stop();

    Q_INVOKABLE void setTabPinned(int tabId, bool pinned);
    Q_INVOKABLE void setTabGroup(int tabId, QString const& groupId);
    Q_INVOKABLE void setTabLoaded(int tabId, bool loaded);
    Q_INVOKABLE bool toggleTabMuted(int tabId);
    Q_INVOKABLE void setTabAudibleForTesting(int tabId, bool audible);

    // Tab Group registry (§2.6 & §4.1)
    Q_INVOKABLE QString createGroup(
        QString const& name,
        bool isPinned = false,
        QColor const& color = QColor(),
        QString const& parentGroupId = QString());
    Q_INVOKABLE bool renameGroup(QString const& groupId, QString const& newName);
    Q_INVOKABLE bool setGroupColor(QString const& groupId, QColor const& color);
    Q_INVOKABLE bool toggleGroupExpanded(QString const& groupId);
    Q_INVOKABLE bool setGroupExpanded(QString const& groupId, bool expanded);
    Q_INVOKABLE bool setGroupPinned(QString const& groupId, bool pinned);
    Q_INVOKABLE bool closeGroup(QString const& groupId);
    Q_INVOKABLE QString addTabToNewGroup(int tabId, QString const& name = QString());
    Q_INVOKABLE QVariantList groupsForPicker() const;

    // Today section utilities (§2.8–§2.9)
    Q_INVOKABLE int clearTodayTabs();
    Q_INVOKABLE void sortTodayTabs(QString const& mode);
    Q_INVOKABLE int tidyTodayTabs();

    Q_INVOKABLE int indexOfTab(int tabId) const;
    Q_INVOKABLE void attachWebView(int tabId, Ravel::RavelWebViewItem* view);
    Q_INVOKABLE void detachWebView(int tabId, Ravel::RavelWebViewItem* view);
    Q_INVOKABLE void bindToWebApplication();
    Q_INVOKABLE void focusActiveWebView();

    Q_INVOKABLE static QString displayHostForUrl(QString const& rawUrl);
    Q_INVOKABLE static bool isUrlInsecure(QString const& rawUrl);

    int tabIdForPageView(WebView::ViewImplementation const* pageView) const;
    TabEntry const* tabAt(int index) const;
    TabEntry const* tabById(int tabId) const;
    QVector<TabEntry> const& tabs() const { return m_tabs; }
    QVector<TabGroupEntry> const& groups() const { return m_groups; }
    TabGroupEntry const* groupById(QString const& groupId) const;

signals:
    void countChanged();
    void activeTabChanged();
    void activeTabStateChanged();
    void pinnedCollapsedChanged();
    void structureChanged();
    void tabCreated(int tabId, bool activated);
    void tabClosed(int tabId);
    void tabSpawnedInBackground(int tabId);

private:
    struct CreateTabOptions {
        QString url;
        bool activate { true };
        int insertIndex { -1 };
        bool skipStartPage { false };
        bool isPinned { false };
        QString groupId;
        QString workspaceId { QStringLiteral("default") };
        int spawnedFromTabId { -1 };
        bool recentlySpawned { false };
        QString titleOverride;
    };

    int createTabInternal(CreateTabOptions const& opts);
    int findIndexById(int tabId) const;
    TabEntry* mutableTabById(int tabId);
    int findGroupIndexById(QString const& groupId) const;
    TabGroupEntry* mutableGroupById(QString const& groupId);
    qint64 nextActivationTimestamp();
    void disconnectTabConnections(TabEntry& entry);
    void syncTabFromWebView(int tabId, RavelWebViewItem* view);
    void emitRowDataChanged(int row, QList<int> const& roles);
    int computeSpawnInsertIndex(int sourceTabId, QString& outGroupId, QString& outWorkspaceId) const;
    static QString tidyGroupNameForHost(QString const& normalizedHost);

    QVector<TabEntry> m_tabs;
    QVector<TabGroupEntry> m_groups;
    int m_nextTabId { 1 };
    int m_nextGroupId { 1 };
    int m_activeTabId { -1 };
    qint64 m_lastActivationStamp { 0 };
    bool m_pinnedCollapsed { false };
    QString m_currentWorkspaceId { QStringLiteral("default") };
    QString m_todaySortMode { QStringLiteral("manual") };
    bool m_boundToWebApp { false };
};

}
