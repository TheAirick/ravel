#pragma once

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class RavelWebViewItem;
class TabManager;

struct HistoryEntry {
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
// Records HTTP(S) visits, deduplicates rapid reloads, caps at 2,000 entries,
// and atomically persists via QSaveFile (0700/0600) to ~/.local/state/ravel/history.json
// ONLY when persistenceEnabled is true (strictly off in RAVEL_NO_SESSION / tests).
class HistoryStore : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int count READ count NOTIFY historyChanged)
    Q_PROPERTY(bool persistenceEnabled READ persistenceEnabled WRITE setPersistenceEnabled NOTIFY persistenceEnabledChanged)

public:
    static constexpr int kSchemaVersion = 1;
    static constexpr int kMaxEntries = 2000;
    static constexpr qint64 kReloadDedupWindowMs = 5000;

    explicit HistoryStore(bool standaloneForTesting, QObject* parent = nullptr);
    ~HistoryStore() override;

    static HistoryStore* instance();
    static HistoryStore* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultHistoryPath();
    static bool isRecordableUrl(QString const& rawUrl);
    static QString displayHostForUrl(QString const& rawUrl);
    static QString formatRelativeTime(qint64 visitedAtMs, qint64 nowMs = 0);

    int count() const { return static_cast<int>(m_entries.size()); }
    bool persistenceEnabled() const { return m_persistenceEnabled; }
    void setPersistenceEnabled(bool enabled);

    Q_INVOKABLE QString historyPath() const;
    Q_INVOKABLE void setHistoryPathForTesting(QString const& path);
    Q_INVOKABLE bool load();
    Q_INVOKABLE bool saveNow();

    Q_INVOKABLE void bindTabManager(Ravel::TabManager* manager);

    Q_INVOKABLE void recordVisit(
        QString const& url,
        QString const& title = QString(),
        QString const& faviconSource = QString(),
        QString const& workspaceId = QString(),
        qint64 nowMs = 0);
    Q_INVOKABLE QVariantList search(QString const& query = QString(), int limit = 50) const;
    QVector<HistorySearchMatch> searchEntries(QString const& query = QString(), int limit = 50) const;
    Q_INVOKABLE bool removeEntry(QString const& url);
    Q_INVOKABLE void clearHistory();

    QString urlAt(int index) const;
    QVector<HistoryEntry> const& entries() const { return m_entries; }

    void clearForTesting();

signals:
    void historyChanged();
    void persistenceEnabledChanged();

private:
    int findIndexByUrl(QString const& normalizedUrl) const;
    void attachToWebView(int tabId, RavelWebViewItem* view);
    void handleTabClosed(int tabId);
    void updateMetadataForUrl(QString const& url, QString const& title, QString const& faviconSource);
    void markDirty();

    QString m_pathOverride;
    bool m_persistenceEnabled { false };
    bool m_dirty { false };
    QVector<HistoryEntry> m_entries;

    QPointer<TabManager> m_tabManager;
    QVector<QMetaObject::Connection> m_tabManagerConns;
    QHash<int, QVector<QMetaObject::Connection>> m_webViewConns;
    QTimer m_saveTimer;
};

}
