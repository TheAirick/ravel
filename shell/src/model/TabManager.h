#pragma once

#include <QAbstractListModel>
#include <QColor>
#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QVector>

namespace WebView {
class ViewImplementation;
}

namespace Ravel {

class RavelWebViewItem;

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
    bool isPinned { false };
    QString groupId;
    QString workspaceId { QStringLiteral("default") };
    // Tracks smart middle-click spawn chains (Opus spec §4.2).
    int spawnedFromTabId { -1 };
    QPointer<RavelWebViewItem> webView;
    QVector<QMetaObject::Connection> connections;
};

// Multi-tab model and controller exposed to QML.
// Holds live tab state and coordinates one RavelWebViewItem per open tab.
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

signals:
    void countChanged();
    void activeTabChanged();
    void activeTabStateChanged();
    void tabCreated(int tabId, bool activated);
    void tabClosed(int tabId);

private:
    int findIndexById(int tabId) const;
    TabEntry* mutableTabById(int tabId);
    void disconnectTabConnections(TabEntry& entry);
    void syncTabFromWebView(int tabId, RavelWebViewItem* view);
    void emitRowDataChanged(int row, QList<int> const& roles);
    int computeSpawnInsertIndex(int sourceTabId, QString& outGroupId, QString& outWorkspaceId) const;

    QVector<TabEntry> m_tabs;
    int m_nextTabId { 1 };
    int m_activeTabId { -1 };
    bool m_boundToWebApp { false };
};

}
