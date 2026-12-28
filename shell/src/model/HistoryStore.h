#pragma once

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class RavelWebViewItem;
class TabManager;

struct HistoryEntry {
    QString stableId;
    QString url;
    QString title;
    QString faviconSource;
    QString workspaceId;
    qint64 visitedAtMs { 0 };
    int visitCount { 1 };
};

struct HistorySearchMatch {
    int entryIndex { -1 };
    HistoryEntry entry;
    int score { 0 };
};

// Persistent Browsing History store (RAV-35).
// Records HTTP(S) visits with credentials and fragments stripped, deduplicates rapid reloads,
// caps at 2,000 entries, deduplicates per-host favicons (<= 512 hosts, <= 8 KiB each),
// and atomically persists via QSaveFile (0700/0600) to ~/.local/state/ravel/history.json
// ONLY when persistenceEnabled is true (strictly off in RAVEL_NO_SESSION / tests).
class HistoryStore : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int count READ count NOTIFY historyChanged)
    Q_PROPERTY(bool persistenceEnabled READ persistenceEnabled WRITE setPersistenceEnabled NOTIFY persistenceEnabledChanged)
    Q_PROPERTY(bool restoredFromBackup READ restoredFromBackup NOTIFY historyChanged)
    Q_PROPERTY(bool writeProtectedForNewerVersion READ writeProtectedForNewerVersion NOTIFY historyChanged)

public:
    static constexpr int kSchemaVersion = 1;
    static constexpr int kMaxEntries = 2000;
    static constexpr int kMaxHostFavicons = 512;
    static constexpr qsizetype kMaxFaviconBytes = 8192;
    static constexpr qint64 kReloadDedupWindowMs = 5000;

    explicit HistoryStore(bool standaloneForTesting, QObject* parent = nullptr);
    ~HistoryStore() override;

    static HistoryStore* instance();
    static HistoryStore* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultHistoryPath();
    static QString sanitizeUrlForHistory(QString const& rawUrl);
    static bool isRecordableUrl(QString const& rawUrl);
    static QString stableIdForUrl(QString const& rawUrl);
    static bool isValidStableId(QString const& stableId);
    static QString displayHostForUrl(QString const& rawUrl);
    static QString formatRelativeTime(qint64 visitedAtMs, qint64 nowMs = 0);

    int count() const { return static_cast<int>(m_entries.size()); }
    int hostFaviconCount() const { return static_cast<int>(m_hostFavicons.size()); }
    bool persistenceEnabled() const { return m_persistenceEnabled; }
    void setPersistenceEnabled(bool enabled);
    bool restoredFromBackup() const { return m_restoredFromBackup; }
    bool writeProtectedForNewerVersion() const { return m_writeProtectedForNewerVersion; }

    Q_INVOKABLE QString historyPath() const;
    Q_INVOKABLE void setHistoryPathForTesting(QString const& path);
    Q_INVOKABLE bool load();
    Q_INVOKABLE bool saveNow();
    void saveInBackground();
    bool waitForIdle(int timeoutMs = 5000);
    void shutdown();

    Q_INVOKABLE void bindTabManager(Ravel::TabManager* manager);

    Q_INVOKABLE void recordVisit(
        QString const& url,
        QString const& title = QString(),
        QString const& faviconSource = QString(),
        QString const& workspaceId = QString(),
        qint64 nowMs = 0);
    Q_INVOKABLE QVariantList search(QString const& query = QString(), int limit = 50) const;
    // RAV-223: History rows under the address box and the start page's search field, matched like the
    // command palette. search() stays the History panel's plain text search. `exactAddress` marks
    // the row for the typed address itself.
    Q_INVOKABLE QVariantList suggestions(QString const& typed, int limit) const;
    QVector<HistorySearchMatch> searchEntries(QString const& query = QString(), int limit = 50) const;
    Q_INVOKABLE bool removeEntry(QString const& url);
    Q_INVOKABLE void clearHistory();

    QString urlAt(int index) const;
    QString urlForStableId(QString const& stableId) const;
    QString faviconForUrl(QString const& url) const;
    QVector<HistoryEntry> const& entries() const { return m_entries; }

    void clearForTesting();
    void updateMetadataForTesting(QString const& url, QString const& title, QString const& faviconSource)
    {
        updateMetadataForUrl(url, title, faviconSource);
    }
    void setWriteDelayMsForTesting(int delayMs) { m_writeDelayMsForTesting.store(delayMs, std::memory_order_relaxed); }
    bool isDirtyForTesting() const { return m_dirty; }

signals:
    void historyChanged();
    void persistenceEnabledChanged();

private:
    struct SaveSnapshot {
        QString path;
        QVector<HistoryEntry> entries;
        QHash<QString, QString> hostFavicons;
        QStringList hostFaviconOrder;
        bool explicitlyCleared { false };
        quint64 seq { 0 };
    };

    int findIndexByUrl(QString const& normalizedUrl) const;
    QVariantList rowsFor(QVector<HistorySearchMatch> const& matches) const;
    bool storeHostFavicon(QString const& host, QString const& faviconSource);
    void attachToWebView(int tabId, RavelWebViewItem* view);
    void handleTabClosed(int tabId);
    void updateMetadataForUrl(QString const& url, QString const& title, QString const& faviconSource);
    void loadFromJsonObject(QJsonObject const& root);
    void markDirty();
    SaveSnapshot captureSnapshot(quint64 seq) const;
    bool writeSnapshotLocked(SaveSnapshot const& snap);
    void workerRun();

    QString m_pathOverride;
    bool m_persistenceEnabled { false };
    bool m_dirty { false };
    bool m_restoredFromBackup { false };
    bool m_writeProtectedForNewerVersion { false };
    bool m_loadFailedNoBackup { false };
    bool m_explicitlyCleared { false };
    bool m_shutdown { false };
    QVector<HistoryEntry> m_entries;
    QHash<QString, QString> m_hostFavicons;
    QStringList m_hostFaviconOrder;

    QPointer<TabManager> m_tabManager;
    QVector<QMetaObject::Connection> m_tabManagerConns;
    QHash<int, QVector<QMetaObject::Connection>> m_webViewConns;
    QTimer m_saveTimer;

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::mutex m_writeMutex;
    std::thread m_thread;
    std::optional<SaveSnapshot> m_pending;
    quint64 m_nextSeq { 1 };
    quint64 m_lastCommittedSeq { 0 };
    bool m_inFlight { false };
    bool m_stop { false };
    std::atomic<int> m_writeDelayMsForTesting { 0 };
};

}
