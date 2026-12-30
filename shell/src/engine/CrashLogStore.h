#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

#include <functional>

namespace Ravel {

struct CrashLogEntry {
    QString id;
    QString timestampIso;
    qint64 timestampMs { 0 };
    QString ravelVersion;
    QString ravelBuild;
    QString engineVersion;
    QString reason;
    QString site; // Origin only; empty for Essential and Sandboxed sessions.
    QStringList engineOutput;
    QString workspaceId; // Internal only; never emitted to agents or Copy details.
    bool essentialTab { false };
    bool sandboxedSession { false };
};

// RAV-148: Local-only crash log stored under Ravel's data directory.
// Never sends anything off the computer. Caps at 50 entries and ~256 KiB,
// writes atomically (0600, refusing symlinks) off the GUI thread with coalescing,
// sets corrupt files aside on startup, and prunes old quarantined backups.
class CrashLogStore : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int count READ count NOTIFY entriesChanged)
    Q_PROPERTY(QVariantList entries READ entriesVariant NOTIFY entriesChanged)

public:
    static constexpr int kSchemaVersion = 1;
    static constexpr int kMaxRecords = 50;
    static constexpr qint64 kMaxFileBytes = 256 * 1024;
    static constexpr qint64 kMaxLoadFileBytes = 1024 * 1024;
    static constexpr int kMaxEngineLines = 24;
    static constexpr int kMaxLineChars = 1024;
    static constexpr int kMaxCorruptBackups = 3;

    explicit CrashLogStore(bool standaloneForTesting, QObject* parent = nullptr);
    ~CrashLogStore() override = default;

    static CrashLogStore* instance();
    static CrashLogStore* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultLogPath();
    static QString genericReasonFor(QString const& reason);
    static QString reasonSummaryFor(QString const& reason);
    QString reportSummary(QString const& id) const;
    static QString formatWhenText(qint64 timestampMs, qint64 nowMs = -1);
    static QString formatEntryAsPlainText(CrashLogEntry const& entry);
    static QJsonObject toAgentJsonObject(CrashLogEntry const& entry, bool visibleToAgent);

    void setPersistenceEnabled(bool enabled);
    bool persistenceEnabled() const { return m_persistenceEnabled; }

    void setLogPathForTesting(QString const& path);
    QString logPath() const;

    int count() const { return static_cast<int>(m_entries.size()); }
    QVector<CrashLogEntry> entries() const { return m_entries; }
    QVariantList entriesVariant() const;
    bool lastLoadRecoveredCorrupt() const { return m_lastLoadRecoveredCorrupt; }

    bool load();
    void flush();
    bool lastWriteSucceeded() const;

    QString recordCrash(
        QString const& reason,
        QString const& rawUrl,
        QStringList const& engineOutput,
        bool hideSite,
        qint64 timestampMs = -1,
        QString const& workspaceId = QString(),
        bool essentialTab = false,
        bool sandboxedSession = false);
    bool updateCrashDetails(
        QString const& id,
        QString const& reason,
        QStringList const& engineOutput,
        bool hideSite);

    QJsonArray toAgentJsonArray(
        int limit,
        std::function<bool(CrashLogEntry const&)> const& isVisible) const;
    QJsonArray toProbeJsonArray() const;

    Q_INVOKABLE QString formatAllAsPlainText() const;
    Q_INVOKABLE bool copyAllToClipboard() const;
    Q_INVOKABLE bool clear();

    void resetForTesting();

signals:
    void entriesChanged();

private:
    static QStringList sanitizeEngineOutput(QStringList const& lines, bool redactUrls);
    static QByteArray serializeEntriesCapped(QVector<CrashLogEntry>& entries);
    void enqueueSave();
    bool quarantineCorruptFile(QString const& path);

    QString m_pathOverride;
    bool m_writeProtectedForNewerVersion { false };
    bool m_persistenceEnabled { false };
    bool m_lastLoadRecoveredCorrupt { false };
    quint64 m_nextSequence { 1 };
    QVector<CrashLogEntry> m_entries;
};

} // namespace Ravel
