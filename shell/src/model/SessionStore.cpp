#include "model/SessionStore.h"
#include "config/PrivateFolders.h"
#include "model/OpenFileLimit.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <utility>

#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

std::mutex g_midWriteHookMutex;
std::function<void()> g_midWriteHook;
std::mutex g_dateMutex;
QDate g_dateOverride;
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

bool write_bytes_atomically(
    QString const& filePath,
    QByteArray const& payload,
    QString* errorOut,
    SessionStore::DirSync dirSync,
    bool runMidWriteHook)
{
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("empty session path");
        return false;
    }

    QFileInfo const info(filePath);
    QString const dirPath = info.absolutePath();
    if (!makePrivateFolder(dirPath)) {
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
    // QSaveFile writes a temporary file next to the target, flushes it to disk and only then
    // renames it over the target. A kill at any point before the rename leaves the previous
    // file untouched.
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
    // Tighten the temp file to 0600 before writing/committing so it is never created world/group-readable.
    // Call fchmod on the open temp fd directly: QSaveFile's QFileDevice::setPermissions() targets the
    // final filename rather than the open temporary file.
    if (int const fd = file.handle(); fd >= 0)
        (void)::fchmod(fd, S_IRUSR | S_IWUSR);
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    std::function<void()> hook;
    if (runMidWriteHook) {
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
    if (dirSync == SessionStore::DirSync::Yes)
        sync_directory(dirPath);

    // Restrict saved file to owner read/write (0600).
    QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

struct DailyBackupEntry {
    QDate date;
    QString path;
};

QVector<DailyBackupEntry> list_daily_backups_sorted(QString const& filePath)
{
    QVector<DailyBackupEntry> entries;
    if (filePath.trimmed().isEmpty())
        return entries;

    QFileInfo const info(filePath);
    QDir const dir = info.absoluteDir();
    if (!dir.exists())
        return entries;

    QString const prefix = info.fileName() + QStringLiteral(".daily-");
    QFileInfoList const files = dir.entryInfoList(
        QStringList { prefix + QLatin1Char('*') },
        QDir::Files | QDir::Hidden | QDir::NoSymLinks);
    for (QFileInfo const& fi : files) {
        QString const name = fi.fileName();
        if (!name.startsWith(prefix))
            continue;
        QString const datePart = name.mid(prefix.size());
        if (datePart.size() != 10)
            continue;
        QDate const d = QDate::fromString(datePart, QStringLiteral("yyyy-MM-dd"));
        if (!d.isValid())
            continue;
        entries.append(DailyBackupEntry { d, fi.absoluteFilePath() });
    }
    std::sort(entries.begin(), entries.end(), [](DailyBackupEntry const& a, DailyBackupEntry const& b) {
        return a.date > b.date;
    });
    return entries;
}

struct DamagedBackupEntry {
    QDate date;
    int suffix { 1 };
    QString path;
};

QVector<DamagedBackupEntry> list_damaged_files_sorted(QString const& filePath)
{
    QVector<DamagedBackupEntry> entries;
    if (filePath.trimmed().isEmpty())
        return entries;

    QFileInfo const info(filePath);
    QDir const dir = info.absoluteDir();
    if (!dir.exists())
        return entries;

    QString const prefix = info.fileName() + QStringLiteral(".damaged-");
    QFileInfoList const files = dir.entryInfoList(
        QStringList { prefix + QLatin1Char('*') },
        QDir::Files | QDir::Hidden | QDir::NoSymLinks);
    for (QFileInfo const& fi : files) {
        QString const name = fi.fileName();
        if (!name.startsWith(prefix))
            continue;
        QString const tail = name.mid(prefix.size());
        if (tail.size() < 10)
            continue;
        QDate const d = QDate::fromString(tail.left(10), QStringLiteral("yyyy-MM-dd"));
        if (!d.isValid())
            continue;
        int suffix = 1;
        if (tail.size() > 10) {
            if (tail.at(10) != QLatin1Char('-'))
                continue;
            bool ok = false;
            int const parsed = tail.mid(11).toInt(&ok);
            if (!ok || parsed < 2)
                continue;
            suffix = parsed;
        }
        entries.append(DamagedBackupEntry { d, suffix, fi.absoluteFilePath() });
    }
    std::sort(entries.begin(), entries.end(), [](DamagedBackupEntry const& a, DamagedBackupEntry const& b) {
        if (a.date != b.date)
            return a.date > b.date;
        return a.suffix > b.suffix;
    });
    return entries;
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
    return write_bytes_atomically(filePath, payload, errorOut, dirSync, /*runMidWriteHook=*/true);
}

bool SessionStore::saveBackupBytesToFile(QString const& backupPath, QByteArray const& payload, QString* errorOut)
{
    return write_bytes_atomically(backupPath, payload, errorOut, DirSync::No, /*runMidWriteHook=*/false);
}

SessionStore::LoadResult SessionStore::inspectJsonFile(QString const& filePath, int expectedVersion)
{
    LoadResult res;
    if (filePath.trimmed().isEmpty()) {
        res.status = LoadStatus::Damaged;
        res.error = QStringLiteral("empty session path");
        return res;
    }

    QFile file(filePath);
    if (!file.exists()) {
        res.status = LoadStatus::Missing;
        return res;
    }

    if (!file.open(QIODevice::ReadOnly)) {
        res.status = LoadStatus::Damaged;
        res.error = QStringLiteral("failed to open session file: %1").arg(file.errorString());
        return res;
    }

    QByteArray const bytes = file.readAll();
    if (bytes.trimmed().isEmpty()) {
        res.status = LoadStatus::Damaged;
        res.error = QStringLiteral("session file is empty");
        return res;
    }

    QJsonParseError parseError {};
    QJsonDocument const doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        res.status = LoadStatus::Damaged;
        res.error = QStringLiteral("invalid JSON in session file (%1)")
                        .arg(parseError.error != QJsonParseError::NoError
                                ? parseError.errorString()
                                : QStringLiteral("root is not an object"));
        return res;
    }

    QJsonObject const obj = doc.object();
    int const version = obj.value(QStringLiteral("version")).toInt(-1);
    res.schemaVersion = version;
    if (version < 1) {
        res.status = LoadStatus::Damaged;
        res.error = QStringLiteral("unsupported session schema version: %1").arg(version);
        return res;
    }
    if (version > expectedVersion) {
        res.status = LoadStatus::NewerVersion;
        res.root = obj;
        res.error = QStringLiteral("unsupported session schema version: %1").arg(version);
        return res;
    }
    if (version != expectedVersion) {
        res.status = LoadStatus::Damaged;
        res.error = QStringLiteral("unsupported session schema version: %1").arg(version);
        return res;
    }

    res.status = LoadStatus::Ok;
    res.root = obj;
    return res;
}

bool SessionStore::loadJsonFromFile(QString const& filePath, QJsonObject& outRoot, QString* errorOut)
{
    outRoot = {};
    LoadResult res = inspectJsonFile(filePath, kSchemaVersion);
    if (errorOut)
        *errorOut = res.error;
    if (res.status == LoadStatus::Ok) {
        outRoot = std::move(res.root);
        return true;
    }
    return false;
}

QDate SessionStore::currentBackupDate()
{
    std::lock_guard lock(g_dateMutex);
    if (g_dateOverride.isValid())
        return g_dateOverride;
    return QDate::currentDate();
}

void SessionStore::setDateForTesting(QDate date)
{
    std::lock_guard lock(g_dateMutex);
    g_dateOverride = date;
}

QString SessionStore::lastGoodBackupPath(QString const& filePath)
{
    if (filePath.trimmed().isEmpty())
        return {};
    return filePath + QStringLiteral(".last-good");
}

QString SessionStore::dailyBackupPath(QString const& filePath, QDate date)
{
    if (filePath.trimmed().isEmpty() || !date.isValid())
        return {};
    return filePath + QStringLiteral(".daily-") + date.toString(QStringLiteral("yyyy-MM-dd"));
}

QStringList SessionStore::listGoodBackupCandidates(QString const& filePath)
{
    QStringList out;
    QString const lastGood = lastGoodBackupPath(filePath);
    if (!lastGood.isEmpty() && QFileInfo::exists(lastGood))
        out.append(lastGood);
    QVector<DailyBackupEntry> const daily = list_daily_backups_sorted(filePath);
    for (DailyBackupEntry const& entry : daily)
        out.append(entry.path);
    QString const legacyBak = filePath.trimmed().isEmpty() ? QString() : (filePath + QStringLiteral(".bak"));
    if (!legacyBak.isEmpty() && QFileInfo::exists(legacyBak) && !out.contains(legacyBak))
        out.append(legacyBak);
    return out;
}

QStringList SessionStore::listDamagedFiles(QString const& filePath)
{
    QStringList out;
    QVector<DamagedBackupEntry> const entries = list_damaged_files_sorted(filePath);
    out.reserve(entries.size());
    for (DamagedBackupEntry const& entry : entries)
        out.append(entry.path);
    return out;
}

void SessionStore::removeDamagedFiles(QString const& filePath)
{
    QStringList const paths = listDamagedFiles(filePath);
    for (QString const& p : paths)
        QFile::remove(p);
}

bool SessionStore::isMeaningfulSession(QJsonObject const& root)
{
    if (root.value(QStringLiteral("version")).toInt(-1) != kSchemaVersion)
        return false;
    if (root.value(QStringLiteral("workspaces")).toArray().size() > 1)
        return true;
    if (!root.value(QStringLiteral("groups")).toArray().isEmpty())
        return true;
    if (!root.value(QStringLiteral("archivedTabs")).toArray().isEmpty())
        return true;
    QJsonArray const tabs = root.value(QStringLiteral("tabs")).toArray();
    if (tabs.size() >= 2)
        return true;
    if (tabs.size() == 1) {
        QJsonObject const tab = tabs.first().toObject();
        QString const url = tab.value(QStringLiteral("url")).toString().trimmed();
        if (!url.isEmpty()
            && url.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) != 0
            && url.compare(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive) != 0) {
            return true;
        }
        if (tab.value(QStringLiteral("isPinned")).toBool(false)
            || tab.value(QStringLiteral("isEssential")).toBool(false)) {
            return true;
        }
    }
    return false;
}

bool SessionStore::isMeaningfulSessionBytes(QByteArray const& bytes)
{
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    return isMeaningfulSession(doc.object());
}

QString SessionStore::sanitizeSessionUrl(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    for (QChar const ch : trimmed) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return {};
    }
    QUrl const parsed(trimmed, QUrl::TolerantMode);
    if (!parsed.isValid())
        return {};
    QString const scheme = parsed.scheme().toLower();
    if (scheme == QLatin1String("http") || scheme == QLatin1String("https")) {
        if (parsed.host().trimmed().isEmpty())
            return {};
        return trimmed;
    }
    if (scheme == QLatin1String("ravel"))
        return trimmed;
    if (scheme == QLatin1String("about")) {
        QString const path = parsed.path().trimmed();
        if (trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0
            || trimmed.startsWith(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive)
            || path.compare(QStringLiteral("blank"), Qt::CaseInsensitive) == 0
            || path.compare(QStringLiteral("srcdoc"), Qt::CaseInsensitive) == 0) {
            return {};
        }
        return trimmed;
    }
    if (scheme == QLatin1String("file")) {
        if (parsed.path().trimmed().isEmpty())
            return {};
        return trimmed;
    }
    if (scheme == QLatin1String("view-source")) {
        QString const inner = trimmed.mid(12).trimmed();
        if (inner.isEmpty())
            return {};
        QUrl const innerParsed(inner, QUrl::TolerantMode);
        if (!innerParsed.isValid())
            return {};
        QString const innerScheme = innerParsed.scheme().toLower();
        if ((innerScheme == QLatin1String("http") || innerScheme == QLatin1String("https"))
            && !innerParsed.host().trimmed().isEmpty()) {
            return trimmed;
        }
        if (innerScheme == QLatin1String("file") && !innerParsed.path().trimmed().isEmpty())
            return trimmed;
        return {};
    }
    return {};
}

bool SessionStore::isLegacyBlankSessionTab(QString const& rawUrl, QString const& rawTitle)
{
    QString const trimmedUrl = rawUrl.trimmed();
    QString const trimmedTitle = rawTitle.trimmed();
    return trimmedUrl.isEmpty()
        || trimmedTitle == QStringLiteral("Ravel — Start")
        || trimmedUrl.startsWith(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive)
        || trimmedUrl.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0;
}

void SessionStore::updateSessionBackups(
    QString const& sessionPath,
    QByteArray const& bytes,
    std::optional<bool> knownMeaningful,
    bool skipDailyVerifyIfExists,
    bool* outDailyVerifiedGood)
{
    if (outDailyVerifiedGood)
        *outDailyVerifiedGood = false;
    if (sessionPath.trimmed().isEmpty())
        return;
    bool const meaningful = knownMeaningful.has_value()
        ? *knownMeaningful
        : isMeaningfulSessionBytes(bytes);
    if (!meaningful)
        return;

    QString const lastGood = lastGoodBackupPath(sessionPath);
    if (!lastGood.isEmpty())
        saveBackupBytesToFile(lastGood, bytes);

    QDate const today = currentBackupDate();
    QString const todayDaily = dailyBackupPath(sessionPath, today);
    if (!todayDaily.isEmpty()) {
        bool const dailyExists = QFileInfo::exists(todayDaily);
        if (skipDailyVerifyIfExists && dailyExists) {
            if (outDailyVerifiedGood)
                *outDailyVerifiedGood = true;
            return;
        }
        if (!dailyExists || inspectJsonFile(todayDaily).status != LoadStatus::Ok) {
            bool const saved = saveBackupBytesToFile(todayDaily, bytes);
            if (outDailyVerifiedGood)
                *outDailyVerifiedGood = saved;
        } else if (outDailyVerifiedGood) {
            *outDailyVerifiedGood = true;
        }
    }

    QVector<DailyBackupEntry> const daily = list_daily_backups_sorted(sessionPath);
    for (int i = kMaxDailyBackups; i < daily.size(); ++i)
        QFile::remove(daily.at(i).path);
}

bool SessionStore::quarantineDamagedFile(QString const& filePath, QString* quarantinedPathOut)
{
    if (filePath.trimmed().isEmpty() || !QFile::exists(filePath))
        return false;

    QDate const date = currentBackupDate();
    QString const dateStr = date.toString(QStringLiteral("yyyy-MM-dd"));
    QString const base = filePath + QStringLiteral(".damaged-") + dateStr;
    int maxTodaySuffix = 0;
    QVector<DamagedBackupEntry> const existing = list_damaged_files_sorted(filePath);
    for (DamagedBackupEntry const& entry : existing) {
        if (entry.date == date)
            maxTodaySuffix = std::max(maxTodaySuffix, entry.suffix);
    }

    QString dest;
    for (int suffix = maxTodaySuffix + 1;; ++suffix) {
        QString const candidate = (suffix == 1)
            ? base
            : QStringLiteral("%1-%2").arg(base).arg(suffix);
        QFileInfo const fi(candidate);
        if (!fi.exists() && !fi.isSymLink()) {
            dest = candidate;
            break;
        }
    }

    bool ok = QFile::rename(filePath, dest);
    if (!ok) {
        ok = QFile::copy(filePath, dest);
        if (ok)
            QFile::remove(filePath);
    }
    if (ok) {
        QFile::setPermissions(dest, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (quarantinedPathOut)
            *quarantinedPathOut = dest;
        QVector<DamagedBackupEntry> const damaged = list_damaged_files_sorted(filePath);
        for (int i = kMaxDamagedBackups; i < damaged.size(); ++i)
            QFile::remove(damaged.at(i).path);
    }
    return ok;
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
    submitPayload(path, [p = std::move(producer)]() -> Payload {
        return { p ? p() : QByteArray(), std::nullopt };
    });
}

void SessionWriter::submitPayload(QString const& path, PayloadProducer producer)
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

bool SessionWriter::writeNow(
    QString const& path,
    QByteArray const& bytes,
    QString* errorOut,
    std::optional<bool> knownMeaningful)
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
    return writeLocked(path, bytes, knownMeaningful, seq, /*skipIfSame=*/false, errorOut);
}

bool SessionWriter::writeLocked(
    QString const& path,
    QByteArray const& bytes,
    std::optional<bool> knownMeaningful,
    quint64 seq,
    bool skipIfSame,
    QString* errorOut)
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
        QDate const today = SessionStore::currentBackupDate();
        bool const dailyCachedGood = (path == m_verifiedDailyPath && today == m_verifiedDailyDate);
        bool dailyVerifiedGood = false;
        SessionStore::updateSessionBackups(path, bytes, knownMeaningful, dailyCachedGood, &dailyVerifiedGood);
        if (dailyVerifiedGood) {
            m_verifiedDailyPath = path;
            m_verifiedDailyDate = today;
        }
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

        Payload const payload = job.producer ? job.producer() : Payload {};
        job.producer = nullptr; // release the snapshot before the (slow) disk write
        if (!payload.bytes.isEmpty()) {
            QString err;
            std::lock_guard writeLock(m_writeMutex);
            if (!writeLocked(job.path, payload.bytes, payload.meaningful, job.seq, /*skipIfSame=*/true, &err) && !err.isEmpty())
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
