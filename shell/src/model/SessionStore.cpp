#include "model/SessionStore.h"
#include "model/OpenFileLimit.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

namespace Ravel {

namespace {

std::mutex g_midWriteHookMutex;
std::function<void()> g_midWriteHook;
std::atomic<int> g_directorySyncCount { 0 };

// fsync the directory after the rename so the new name itself survives a power cut.
void sync_directory(QString const& dirPath)
{
    QByteArray const native = QFile::encodeName(dirPath);
    int const fd = ::open(native.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return;
    (void)::fsync(fd);
    ::close(fd);
    g_directorySyncCount.fetch_add(1, std::memory_order_relaxed);
}

}

int SessionStore::directorySyncCountForTesting()
{
    return g_directorySyncCount.load(std::memory_order_relaxed);
}

void SessionStore::setMidWriteHookForTesting(std::function<void()> hook)
{
    std::lock_guard lock(g_midWriteHookMutex);
    g_midWriteHook = std::move(hook);
}

QByteArray SessionStore::encodeSession(QJsonObject const& root)
{
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QString SessionStore::defaultSessionPath()
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (stateHome.isEmpty())
        stateHome = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation).trimmed();
    if (stateHome.isEmpty())
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(stateHome).filePath(QStringLiteral("ravel/session.json"));
}

bool SessionStore::isSessionDisabledByEnvironment()
{
    if (!qEnvironmentVariableIsSet("RAVEL_NO_SESSION"))
        return false;
    QString const raw = qEnvironmentVariable("RAVEL_NO_SESSION").trimmed().toLower();
    return !raw.isEmpty() && raw != QStringLiteral("0") && raw != QStringLiteral("false");
}

bool SessionStore::saveJsonToFile(QString const& filePath, QJsonObject const& root, QString* errorOut)
{
    return saveBytesToFile(filePath, encodeSession(root), errorOut);
}

bool SessionStore::saveBytesToFile(QString const& filePath, QByteArray const& payload, QString* errorOut, DirSync dirSync)
{
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("empty session path");
        return false;
    }

    QFileInfo const info(filePath);
    QString const dirPath = info.absolutePath();
    QDir dir;
    if (!dir.mkpath(dirPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to create state directory: %1").arg(dirPath);
        return false;
    }

    // Best-effort 0700 owner-only permissions on the Ravel state directory.
    QFile::setPermissions(
        dirPath,
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    // RAV-56: out of file descriptors (EMFILE), the save uses the few held back for it, then
    // holds them back again (if it can) when it is done, saved or not. The reserve is guarded by
    // a mutex, so the RAV-55 save thread uses it too.
    struct RearmReserve {
        ~RearmReserve() { OpenFileLimit::armReserve(); }
    } const rearm;
    // QSaveFile writes a temporary file next to the session, flushes it to disk and only then
    // renames it over session.json. A kill at any point before the rename leaves the previous
    // session.json untouched.
    QSaveFile file(filePath);
    file.setDirectWriteFallback(false);
    bool opened = file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (!opened && OpenFileLimit::releaseReserve())
        opened = file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (!opened) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to open temp session file: %1").arg(file.errorString());
        return false;
    }

    std::function<void()> hook;
    {
        std::lock_guard lock(g_midWriteHookMutex);
        hook = g_midWriteHook;
    }
    qsizetype const firstPart = hook ? payload.size() / 2 : payload.size();
    bool writeOk = file.write(payload.constData(), firstPart) == firstPart;
    if (writeOk && hook) {
        file.flush();
        hook();
        qsizetype const rest = payload.size() - firstPart;
        writeOk = file.write(payload.constData() + firstPart, rest) == rest;
    }
    if (!writeOk) {
        file.cancelWriting();
        if (errorOut)
            *errorOut = QStringLiteral("failed to write session payload: %1").arg(file.errorString());
        return false;
    }

    if (!file.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to atomically commit session file: %1").arg(file.errorString());
        return false;
    }
    if (dirSync == DirSync::Yes)
        sync_directory(dirPath);

    // Restrict saved session file (which contains browsing URLs) to owner read/write (0600).
    QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

bool SessionStore::loadJsonFromFile(QString const& filePath, QJsonObject& outRoot, QString* errorOut)
{
    outRoot = {};
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("empty session path");
        return false;
    }

    QFile file(filePath);
    if (!file.exists()) {
        if (errorOut)
            errorOut->clear();
        return false;
    }

    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to open session file: %1").arg(file.errorString());
        return false;
    }

    QByteArray const bytes = file.readAll();
    if (bytes.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("session file is empty");
        return false;
    }

    QJsonParseError parseError {};
    QJsonDocument const doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = QStringLiteral("invalid JSON in session file (%1)")
                            .arg(parseError.error != QJsonParseError::NoError
                                    ? parseError.errorString()
                                    : QStringLiteral("root is not an object"));
        }
        return false;
    }

    QJsonObject const obj = doc.object();
    int const version = obj.value(QStringLiteral("version")).toInt(-1);
    if (version != kSchemaVersion) {
        if (errorOut)
            *errorOut = QStringLiteral("unsupported session schema version: %1").arg(version);
        return false;
    }

    outRoot = obj;
    return true;
}

bool SessionStore::backupSessionFile(QString const& filePath, QString* backupPathOut)
{
    if (filePath.trimmed().isEmpty() || !QFile::exists(filePath))
        return false;

    QString const bakPath = filePath + QStringLiteral(".bak");
    if (QFile::exists(bakPath))
        QFile::remove(bakPath);

    bool ok = QFile::rename(filePath, bakPath);
    if (!ok) {
        ok = QFile::copy(filePath, bakPath);
        if (ok)
            QFile::remove(filePath);
    }
    if (ok) {
        QFile::setPermissions(bakPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (backupPathOut)
            *backupPathOut = bakPath;
    }
    return ok;
}

// ---- SessionWriter (RAV-55) ----

SessionWriter::SessionWriter() = default;

SessionWriter::~SessionWriter()
{
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void SessionWriter::submit(QString const& path, Producer producer)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop)
            return;
        ++m_stats.submitted;
        if (m_pending.has_value())
            ++m_stats.coalesced; // the older queued save never started; the newer one replaces it
        m_pending = Job { path, std::move(producer), m_nextSeq++ };
        if (!m_thread.joinable())
            m_thread = std::thread([this]() { run(); });
    }
    m_wake.notify_one();
}

bool SessionWriter::writeNow(QString const& path, QByteArray const& bytes, QString* errorOut)
{
    quint64 seq = 0;
    {
        std::lock_guard lock(m_mutex);
        if (m_pending.has_value()) {
            ++m_stats.coalesced;
            m_pending.reset();
            m_idle.notify_all();
        }
        seq = m_nextSeq++;
        ++m_stats.syncWrites;
    }
    // Waits here while a background write holds the write lock; that write is older than this one.
    std::lock_guard writeLock(m_writeMutex);
    return writeLocked(path, bytes, seq, /*skipIfSame=*/false, errorOut);
}

bool SessionWriter::writeLocked(QString const& path, QByteArray const& bytes, quint64 seq, bool skipIfSame, QString* errorOut)
{
    // A newer save (normally a synchronous one) already reached the disk: this one is stale.
    if (seq < m_lastCommittedSeq) {
        std::lock_guard lock(m_mutex);
        ++m_stats.coalesced;
        return true;
    }
    if (skipIfSame && path == m_lastPath && bytes == m_lastBytes && QFileInfo::exists(path)) {
        m_lastCommittedSeq = seq;
        std::lock_guard lock(m_mutex);
        ++m_stats.skippedIdentical;
        return true;
    }
    bool const ok = SessionStore::saveBytesToFile(path, bytes, errorOut, SessionStore::DirSync::Yes);
    if (ok) {
        m_lastCommittedSeq = seq;
        m_lastPath = path;
        m_lastBytes = bytes;
    }
    std::lock_guard lock(m_mutex);
    if (ok)
        ++m_stats.written;
    else
        ++m_stats.failed;
    return ok;
}

void SessionWriter::run()
{
    // Named so per-thread measurements (top -H, /proc/<pid>/task) show where saves run.
    pthread_setname_np(pthread_self(), "ravel-session");
    for (;;) {
        Job job;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [this]() { return m_stop || m_pending.has_value(); });
            if (!m_pending.has_value())
                return; // stopping, nothing left to write
            job = std::move(*m_pending);
            m_pending.reset();
            m_inFlight = true;
        }

        QByteArray const bytes = job.producer ? job.producer() : QByteArray();
        job.producer = nullptr; // release the snapshot before the (slow) disk write
        if (!bytes.isEmpty()) {
            QString err;
            std::lock_guard writeLock(m_writeMutex);
            if (!writeLocked(job.path, bytes, job.seq, /*skipIfSame=*/true, &err) && !err.isEmpty())
                std::cerr << "ravel-shell: failed to save session (" << err.toStdString() << ")\n";
        }

        {
            std::lock_guard lock(m_mutex);
            m_inFlight = false;
        }
        m_idle.notify_all();
    }
}

bool SessionWriter::waitForIdle(int timeoutMs)
{
    std::unique_lock lock(m_mutex);
    return m_idle.wait_for(lock, std::chrono::milliseconds(std::max(0, timeoutMs)), [this]() {
        return !m_inFlight && !m_pending.has_value();
    });
}

bool SessionWriter::busy() const
{
    std::lock_guard lock(m_mutex);
    return m_inFlight || m_pending.has_value();
}

SessionWriter::Stats SessionWriter::stats() const
{
    std::lock_guard lock(m_mutex);
    return m_stats;
}

}
