#pragma once

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>
#include <QVector>

Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class RavelWebViewItem;
class TabManager;

// Atomic XDG state persistence for lightweight site-level view preferences that websites
// store only in ephemeral session cookies (e.g. YouTube Theater mode's session-only `wide=1`
// cookie). Stored at ~/.local/state/ravel/site-prefs.json (0700 dir / 0600 file).
// Completely disabled when persistenceEnabled is false (RAVEL_NO_SESSION=1, --temporary-profile,
// --smoke-test, --render-check) so automated runs never touch the user's live state files.
class SitePrefsStore : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool persistenceEnabled READ persistenceEnabled WRITE setPersistenceEnabled NOTIFY persistenceEnabledChanged)
    Q_PROPERTY(Ravel::TabManager* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(bool youtubeTheater READ youtubeTheater WRITE setYoutubeTheater NOTIFY prefsChanged)

public:
    static constexpr int kSchemaVersion = 1;

    explicit SitePrefsStore(QObject* parent = nullptr);
    ~SitePrefsStore() override;

    static QString defaultPrefsPath();
    static QString defaultLadybirdProfilePath();
    Q_INVOKABLE static bool isYouTubeHost(QString const& rawUrl);
    Q_INVOKABLE static QString canonicalSiteKey(QString const& rawUrl);

    bool persistenceEnabled() const { return m_persistenceEnabled; }
    void setPersistenceEnabled(bool enabled);

    TabManager* tabManager() const;
    void setTabManager(TabManager* manager);

    bool youtubeTheater() const;
    void setYoutubeTheater(bool enabled);

    Q_INVOKABLE QString prefsPath() const;
    void setPrefsPathForTesting(QString const& path);
    Q_INVOKABLE bool load();
    Q_INVOKABLE bool saveNow();
    void clearAll();
    void forgetOrigin(QString const&);
    Q_INVOKABLE QVariant sitePref(QString const& siteKey, QString const& key, QVariant const& defaultValue = QVariant()) const;
    Q_INVOKABLE void setSitePref(QString const& siteKey, QString const& key, QVariant const& value);
    Q_INVOKABLE void removeSitePref(QString const& siteKey, QString const& key);
    Q_INVOKABLE QStringList sitePrefKeys(QString const& siteKey) const;
    Q_INVOKABLE double zoomForUrl(QString const& rawUrl) const;
    Q_INVOKABLE void setZoomForUrl(QString const& rawUrl, double zoomLevel);
    Q_INVOKABLE double zoomForUrlInSession(QString const& rawUrl, bool isPrivate) const;
    Q_INVOKABLE void setZoomForUrlInSession(QString const& rawUrl, double zoomLevel, bool isPrivate);
    Q_INVOKABLE void syncActiveTabNow();

signals:
    void persistenceEnabledChanged();
    void tabManagerChanged();
    void prefsChanged();

private:
    void connectTabManagerSignals();
    void attachToWebView(int tabId, RavelWebViewItem* view);
    void handleTabClosed(int tabId);
    void handleActiveTabChanged();
    void applyHostZoomToView(int tabId, RavelWebViewItem* view, QString const& url, bool force);
    void propagateZoomToMatchingTabs(QString const& hostKey, bool isPrivate, double zoom, RavelWebViewItem* sourceView);
    void syncUnloadedTabZoom(int tabId);
    void syncAllUnloadedTabZooms();
    void handlePrivateSessionReset();
    void applyYouTubePrefsToView(int tabId, RavelWebViewItem* view, QString const& url);
    void pollYouTubeTab(int tabId);
    void applyYouTubePollResult(int tabId, QString const& jsonStr);
    void updatePollTimer();

    QString m_pathOverride;
    bool m_writeProtectedForNewerVersion { false };
    bool m_persistenceEnabled { false };
    quint64 m_clearGeneration { 0 };
    bool m_dirty { false };
    bool m_propagatingZoom { false };
    double storedZoom(QString const& hostKey, bool recordUse) const;
    void touchHost(QString const& host) const;
    mutable QHash<QString, qint64> m_lastUsedMs;
    mutable qint64 m_lastUse { 0 };
    QHash<QString, QVariantMap> m_sitePrefs;
    QHash<QString, double> m_privateZoom;

    QPointer<TabManager> m_tabManager;
    QVector<QMetaObject::Connection> m_tabManagerConns;
    QHash<int, QVector<QMetaObject::Connection>> m_webViewConns;
    QHash<int, QString> m_lastAppliedZoomHost;
    QHash<int, bool> m_pollInFlight;
    QTimer m_saveTimer;
    QTimer m_pollTimer;
};

}
