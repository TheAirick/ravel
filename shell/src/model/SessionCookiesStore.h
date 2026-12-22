#pragma once

#include "model/SessionStore.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <functional>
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
    // Only the agents' own logins (RAV-130) hold lasting cookies; Ladybird keeps the person's itself.
    bool persistent { false };

    bool operator==(SessionCookieRecord const&) const = default;
};

// RAV-81: crash-safe persistence for session-only cookies of the shared browsing session
// (WebView::Application::default_session(), IsPrivate::No).
//
// Upstream Ladybird's CookieJar persists session cookies to Ladybird.db on a 30-second timer
// and on clean quit, and restores them on startup when Settings::restore_previous_session() is
// true. This store backs up the shared jar's session-only cookies atomically (0600 inside the
// 0700 profile data directory, right beside Ladybird.db) whenever session.json saves, on a
// 30-second refresh while non-private tabs are open, or after non-private page loads/input —
// skipping disk writes whenever only lastAccessTimeMs changed — and merges them back into
// default_session() at startup before restored tabs load.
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
    static constexpr int kRefreshIntervalMs = 30000;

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

    enum class Capture {
        SessionOnly,
        All, // RAV-130: lasting cookies too
    };
    static QVector<SessionCookieRecord> captureFromJar(
        WebView::CookieJar& jar,
        qint64 nowMs = -1,
        Capture capture = Capture::SessionOnly);
    // Compares sorted snapshots on every field except lastAccessTimeMs so read-only cookie
    // accesses do not trigger needless disk rewrites (RAV-81 N1).
    static bool sameSnapshotContent(
        QVector<SessionCookieRecord> const& a,
        QVector<SessionCookieRecord> const& b);
    static QByteArray encodeSnapshot(QVector<SessionCookieRecord> const& cookies);
    static bool decodeSnapshot(
        QByteArray const& bytes,
        QVector<SessionCookieRecord>& outCookies,
        QString* errorOut = nullptr);
    static bool saveSnapshotBytes(
        QString const& path,
        QByteArray const& bytes,
        QString* errorOut = nullptr,
        SessionStore::DirSync dirSync = SessionStore::DirSync::Yes);
    static bool removeSnapshot(QString const& path);

    // Merges snapshot records into `jar` without clobbering newer cookies already loaded
    // from Ladybird.db, session-only or not as each record says. restoreFileIntoJar() (the person's
    // snapshot) only ever puts back session-only cookies.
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

    // Test hooks (never set in production).
    void setJarProviderForTesting(std::function<WebView::CookieJar*()> provider);
    void setRefreshIntervalForTesting(int intervalMs);
    bool refreshTimerActiveForTesting() const { return m_refreshTimer.isActive(); }
    quint64 writeCountForTesting() const { return m_writeCount.load(std::memory_order_relaxed); }
    quint64 skippedWriteCountForTesting() const { return m_skippedWriteCount.load(std::memory_order_relaxed); }

private:
    struct Job {
        QString path;
        QVector<SessionCookieRecord> records;
        quint64 seq { 0 };
    };

    WebView::CookieJar* resolveJar() const;
    bool hasOpenNonPrivateTab() const;
    void updateRefreshTimer();
    void attachToWebView(int tabId, RavelWebViewItem* view);
    void handleTabClosed(int tabId);
    void disconnectAll();
    void workerRun();
    bool writeLocked(
        QString const& path,
        QVector<SessionCookieRecord> const& records,
        quint64 seq,
        bool skipIfSame,
        SessionStore::DirSync dirSync);

    bool m_persistenceEnabled { false };
    bool m_shutdown { false };
    QString m_snapshotPath;
    QTimer m_debounceTimer;
    QTimer m_refreshTimer;
    std::function<WebView::CookieJar*()> m_jarProviderForTesting;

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
    QVector<SessionCookieRecord> m_lastCommittedRecords;
    bool m_hasCommittedRecords { false };
    bool m_lastDirSynced { false };
    std::atomic<quint64> m_writeCount { 0 };
    std::atomic<quint64> m_skippedWriteCount { 0 };
};

} // namespace Ravel
