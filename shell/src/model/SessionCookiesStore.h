#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVector>

#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace HTTP::Cookie {
struct Cookie;
}

namespace WebView {
class CookieJar;
}

namespace Ravel {

class RavelWebViewItem;
class TabManager;

struct SessionCookieRecord {
    QString name;
    QString value;
    QString sameSite { QStringLiteral("default") };
    qint64 creationTimeMs { 0 };
    qint64 lastAccessTimeMs { 0 };
    qint64 expiryTimeMs { 0 };
    QString domain;
    QString path { QStringLiteral("/") };
    bool secure { false };
    bool httpOnly { false };
    bool hostOnly { false };
    QString partitionKey;

    bool operator==(SessionCookieRecord const&) const = default;
};

// RAV-81: crash-safe persistence for session-only cookies of the shared browsing session
// (WebView::Application::default_session(), IsPrivate::No).
//
// Upstream Ladybird's CookieJar persists session cookies to Ladybird.db on a 30-second timer
// and on clean quit, and restores them on startup when Settings::restore_previous_session() is
// true. This store backs up the shared jar's session-only cookies atomically (0600 inside the
// 0700 profile data directory, right beside Ladybird.db) whenever session.json saves or a
// non-private page finishes loading/interacts, and merges them back into default_session() at
// startup before restored tabs load — so even a sudden crash (SIGKILL before Ladybird's 30s
// flush) never loses session-only preferences like YouTube theater mode (`wide=1`).
//
// Privacy guardrails:
//   - Only reads/restores Application::default_session().cookie_jar (IsPrivate::No).
//   - Never touches or creates the private/sandboxed BrowsingSession (IsPrivate::Yes).
//   - Only restores when tabs are actually being restored (matches Chrome's rule).
//   - Never logs cookie names or values anywhere.
class SessionCookiesStore final : public QObject {
    Q_OBJECT

public:
    static constexpr int kSchemaVersion = 1;
    static constexpr int kDebounceMs = 1500;

    explicit SessionCookiesStore(QObject* parent = nullptr);
    ~SessionCookiesStore() override;

    SessionCookiesStore(SessionCookiesStore const&) = delete;
    SessionCookiesStore& operator=(SessionCookiesStore const&) = delete;

    static QString defaultSnapshotPathForProfileData(QString const& profileDataDir);
    static QString defaultSnapshotPath();

    // Pure Chrome-style restore policy: true iff session persistence is enabled,
    // --reset-session was not passed, and session.json (or a good backup) has at
    // least one restorable tab.
    static bool sessionJsonHasRestorableTabs(QJsonObject const& root);
    static bool shouldRestoreForSession(
        bool sessionPersistenceEnabled,
        bool resetSession,
        QString const& sessionPath);

    static SessionCookieRecord fromLadybirdCookie(HTTP::Cookie::Cookie const& cookie);
    static HTTP::Cookie::Cookie toLadybirdCookie(SessionCookieRecord const& record);

    static QVector<SessionCookieRecord> captureFromJar(WebView::CookieJar& jar, qint64 nowMs = -1);
    static QByteArray encodeSnapshot(QVector<SessionCookieRecord> const& cookies);
    static bool decodeSnapshot(
        QByteArray const& bytes,
        QVector<SessionCookieRecord>& outCookies,
        QString* errorOut = nullptr);
    static bool saveSnapshotBytes(
        QString const& path,
        QByteArray const& bytes,
        QString* errorOut = nullptr);
    static bool removeSnapshot(QString const& path);

    // Merges snapshot records into `jar` without clobbering newer cookies already loaded
    // from Ladybird.db. Always inserts with persistent = false.
    static int restoreIntoJar(
        WebView::CookieJar& jar,
        QVector<SessionCookieRecord> const& cookies,
        qint64 nowMs = -1);
    static int restoreFileIntoJar(
        WebView::CookieJar& jar,
        QString const& path,
        qint64 nowMs = -1);

    void setPersistenceEnabled(bool enabled);
    bool persistenceEnabled() const { return m_persistenceEnabled; }

    void setSnapshotPath(QString const& path);
    QString snapshotPath() const { return m_snapshotPath; }

    void bindTabManager(TabManager* tabManager);

    bool saveNow();
    void saveInBackground();
    void scheduleSave();
    bool waitForIdle(int timeoutMs = 10000);
    void shutdown();

private:
    struct Job {
        QString path;
        QVector<SessionCookieRecord> records;
        quint64 seq { 0 };
    };

    void attachToWebView(int tabId, RavelWebViewItem* view);
    void handleTabClosed(int tabId);
    void disconnectAll();
    void workerRun();
    bool writeLocked(QString const& path, QByteArray const& bytes, quint64 seq, bool skipIfSame);

    bool m_persistenceEnabled { false };
    bool m_shutdown { false };
    QString m_snapshotPath;
    QTimer m_debounceTimer;

    QPointer<TabManager> m_tabManager;
    QVector<QMetaObject::Connection> m_tabManagerConns;
    QHash<int, QVector<QMetaObject::Connection>> m_webViewConns;

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::optional<Job> m_pending;
    bool m_inFlight { false };
    bool m_stop { false };
    quint64 m_nextSeq { 1 };
    std::thread m_thread;

    std::mutex m_writeMutex;
    quint64 m_lastCommittedSeq { 0 };
    QString m_lastPath;
    QByteArray m_lastBytes;
};

} // namespace Ravel
