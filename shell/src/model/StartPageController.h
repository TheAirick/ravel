#pragma once

#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>

Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class TabManager;

/**
 * Per-window coordinator for the Start Page and Draft lifecycle.
 * The primary window mirrors TabManager's active tab and Start Page state, while secondary
 * windows maintain isolated Start Page / Draft state and register their active tab in
 * TabManager so MRU fallback in one window never steals a tab already shown in another.
 */
class StartPageController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(Ravel::TabManager* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(QString windowKey READ windowKey WRITE setWindowKey NOTIFY windowKeyChanged)
    Q_PROPERTY(bool isPrimaryWindow READ isPrimaryWindow WRITE setIsPrimaryWindow NOTIFY isPrimaryWindowChanged)
    Q_PROPERTY(QString startPageState READ startPageState NOTIFY startPageStateChanged)
    Q_PROPERTY(int draftReturnTabId READ draftReturnTabId NOTIFY startPageStateChanged)
    Q_PROPERTY(bool quietResting READ quietResting NOTIFY startPageStateChanged)
    Q_PROPERTY(int windowActiveTabId READ windowActiveTabId WRITE setWindowActiveTabId NOTIFY windowActiveTabIdChanged)

public:
    explicit StartPageController(QObject* parent = nullptr);
    ~StartPageController() override;

    TabManager* tabManager() const { return m_tabManager; }
    void setTabManager(TabManager* manager);

    QString windowKey() const { return m_windowKey; }
    void setWindowKey(QString const& key);

    bool isPrimaryWindow() const { return m_isPrimaryWindow; }
    void setIsPrimaryWindow(bool primary);

    QString startPageState() const;
    int draftReturnTabId() const;
    bool quietResting() const;
    int windowActiveTabId() const;
    void setWindowActiveTabId(int tabId);

    Q_INVOKABLE void beginDraft();
    Q_INVOKABLE void promoteRestingToDraft();
    Q_INVOKABLE int commitDraft(QString const& rawUrl);
    Q_INVOKABLE bool cancelDraft();
    Q_INVOKABLE void enterRestingStartPage(bool quiet = false);
    Q_INVOKABLE bool closeWindowActiveTab(QString const& workspaceId = QString());

signals:
    void tabManagerChanged();
    void windowKeyChanged();
    void isPrimaryWindowChanged();
    void startPageStateChanged();
    void windowActiveTabIdChanged();
    void draftStarted();
    void draftFocusRequested();
    void draftCancelled();

private:
    void syncRegistration();
    void reconnectManagerSignals();

    QPointer<TabManager> m_tabManager;
    QString m_windowKey { QStringLiteral("main") };
    QString m_registeredKey;
    bool m_isPrimaryWindow { true };
    QString m_localState { QStringLiteral("resting") };
    int m_localDraftReturnTabId { -1 };
    bool m_localQuietResting { false };
    int m_localActiveTabId { -1 };
    QVector<QMetaObject::Connection> m_managerConns;
};

}
