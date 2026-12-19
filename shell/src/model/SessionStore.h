#pragma once

#include <QByteArray>
#include <QDate>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace Ravel {

// Atomic XDG session persistence helper (~/.local/state/ravel/session.json).
// Never touches disk unless explicitly invoked by the caller; all writes use
// QSaveFile (temp file + fsync + atomic rename) inside a 0700 state directory so a crash
// or SIGTERM can never leave a partially written or corrupted session file: the previous
// good file stays in place until the new one is complete.
class SessionStore {
public:
    static constexpr int kSchemaVersion = 1;
    static constexpr int kMaxDailyBackups = 5;
    static constexpr int kMaxDamagedBackups = 5;

    enum class LoadStatus {
        Ok,
        Missing,
        Damaged,
        NewerVersion,
    };

    struct LoadResult {
        LoadStatus status { LoadStatus::Missing };
        QJsonObject root;
        int schemaVersion { -1 };
        QString error;
    };

    static QString defaultSessionPath();
    static bool isSessionDisabledByEnvironment();

    // RAV-55: compact JSON (the reader accepts compact and indented files alike).
    static QByteArray encodeSession(QJsonObject const& root);

    // Whether to fsync the directory after the rename, so the new name itself survives a power
    // cut. Only the session (SessionWriter: background saves and saveSessionNow at quit) asks for
    // it; history, site preferences and the geometry stores save on the GUI thread and don't.
    enum class DirSync { No, Yes };

    static bool saveJsonToFile(QString const& filePath, QJsonObject const& root, QString* errorOut = nullptr);
    // Writes already-encoded bytes with the same atomic replace as saveJsonToFile. Safe on any
    // thread (it touches no Qt objects but its own QSaveFile).
    static bool saveBytesToFile(QString const& filePath, QByteArray const& payload, QString* errorOut = nullptr,
        DirSync dirSync = DirSync::No);
    // Atomic 0600 backup write without directory fsync or test mid-write hooks.
    static bool saveBackupBytesToFile(QString const& backupPath, QByteArray const& payload, QString* errorOut = nullptr);
    // How many directory fsyncs saveBytesToFile has done in this process (for tests).
    static int directorySyncCountForTesting();
    static LoadResult inspectJsonFile(QString const& filePath, int expectedVersion = kSchemaVersion);
    static bool loadJsonFromFile(QString const& filePath, QJsonObject& outRoot, QString* errorOut = nullptr);
    static bool backupSessionFile(QString const& filePath, QString* backupPathOut = nullptr);

    static QDate currentBackupDate();
    static void setDateForTesting(QDate date);
    static QString lastGoodBackupPath(QString const& filePath);
    static QString dailyBackupPath(QString const& filePath, QDate date);
    static QStringList listGoodBackupCandidates(QString const& filePath);
    static QStringList listDamagedFiles(QString const& filePath);
    static void removeDamagedFiles(QString const& filePath);
    static bool isMeaningfulSession(QJsonObject const& root);
    static bool isMeaningfulSessionBytes(QByteArray const& bytes);
    // Shared allow-list sanitizer for session tab and archive URLs
    // (http, https, ravel, non-blank about, file, and view-source wrapping http/https/file).
    static QString sanitizeSessionUrl(QString const& rawUrl);
    // Shared predicate (TabManager::restoreSessionFromJson & SessionCookiesStore) for legacy
    // empty / blank / "Ravel — Start" tab entries that are skipped on session restore.
    static bool isLegacyBlankSessionTab(QString const& rawUrl, QString const& rawTitle);
    static void updateSessionBackups(
        QString const& sessionPath,
        QByteArray const& bytes,
        std::optional<bool> knownMeaningful = std::nullopt,
        bool skipDailyVerifyIfExists = false,
        bool* outDailyVerifiedGood = nullptr);
    static bool quarantineDamagedFile(QString const& filePath, QString* quarantinedPathOut = nullptr);

    // Test hook: runs after the first half of the payload is written to the temporary file and
    // before the rest is written and the file is renamed into place. Tests use it to kill the
    // process in the middle of a save. Never set outside tests.
    static void setMidWriteHookForTesting(std::function<void()> hook);
};

// RAV-55 finding 6: session saves off the GUI thread.
//
// The GUI thread takes a cheap snapshot and hands it here as a function that produces the
// bytes. One worker thread (started on first use) encodes and writes it with the atomic
// replace above. Saves coalesce: while a write is in flight only the newest queued save is
// kept, and older queued ones are dropped. A queued save whose bytes match the last write is
// skipped. writeNow() is the synchronous path (quit, update restart, imports): it drops any
// queued save, waits for an in-flight one, and writes on the calling thread, so a slower
// background write can never land on top of a newer synchronous one.
class SessionWriter {
public:
    using Producer = std::function<QByteArray()>;
    struct Payload {
        QByteArray bytes;
        std::optional<bool> meaningful;
    };
    using PayloadProducer = std::function<Payload()>;

    struct Stats {
        quint64 submitted { 0 };
        quint64 written { 0 };
        quint64 coalesced { 0 };
        quint64 skippedIdentical { 0 };
        quint64 failed { 0 };
        quint64 syncWrites { 0 };
    };

    SessionWriter();
    ~SessionWriter(); // finishes a queued save, then joins the worker

    SessionWriter(SessionWriter const&) = delete;
    SessionWriter& operator=(SessionWriter const&) = delete;

    void submit(QString const& path, Producer producer);
    void submitPayload(QString const& path, PayloadProducer producer);
    bool writeNow(
        QString const& path,
        QByteArray const& bytes,
        QString* errorOut = nullptr,
        std::optional<bool> knownMeaningful = std::nullopt);
    // Blocks until nothing is queued or being written. Returns false on timeout.
    bool waitForIdle(int timeoutMs = 10000);
    bool busy() const;
    Stats stats() const;

private:
    struct Job {
        QString path;
        PayloadProducer producer;
        quint64 seq { 0 };
    };

    void run();
    bool writeLocked(
        QString const& path,
        QByteArray const& bytes,
        std::optional<bool> knownMeaningful,
        quint64 seq,
        bool skipIfSame,
        QString* errorOut);

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::optional<Job> m_pending;
    bool m_inFlight { false };
    bool m_stop { false };
    quint64 m_nextSeq { 1 };
    Stats m_stats;
    std::thread m_thread;

    // Held for the whole disk write; orders background and synchronous writes.
    std::mutex m_writeMutex;
    quint64 m_lastCommittedSeq { 0 };
    QString m_lastPath;
    QByteArray m_lastBytes;
    QString m_verifiedDailyPath;
    QDate m_verifiedDailyDate;
};

}
