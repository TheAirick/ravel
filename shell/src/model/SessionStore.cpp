#include "model/SessionStore.h"
#include "model/StatePath.h"
#include "model/SafeStateFile.h"
#include "model/OpenFileLimit.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QUrl>
#include <QUrlQuery>
#include <QRegularExpression>

#include <algorithm>
#include <atomic>
#include <iostream>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

std::mutex g_midWriteHookMutex;
std::function<void()> g_midWriteHook;
std::mutex g_dateMutex;
QDate g_dateOverride;
std::atomic<int> g_directorySyncCount { 0 };

bool write_bytes_atomically(
    QString const& filePath,
    QByteArray const& payload,
    QString* errorOut,
    SessionStore::DirSync,
    bool runMidWriteHook)
{
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("empty session path");
        return false;
    }

    // RAV-56: out of file descriptors (EMFILE), the save uses the few held back for it, then
    // holds them back again (if it can) when it is done, saved or not. The reserve is guarded by
    // a mutex, so the RAV-55 save thread uses it too.
    struct RearmReserve {
        ~RearmReserve() { OpenFileLimit::armReserve(); }
    } const rearm;
    std::function<void()> hook;
    if (runMidWriteHook) {
        std::lock_guard lock(g_midWriteHookMutex);
        hook = g_midWriteHook;
    }
    bool outOfDescriptors = false;
    auto write = [&] {
        errno = 0;
        bool const saved = SafeStateFile::write(filePath, payload, false, hook);
        outOfDescriptors = !saved && errno == EMFILE;
        return saved;
    };
    bool saved = write();
    if (outOfDescriptors && OpenFileLimit::releaseReserve())
        saved = write();
    if (!saved) {
        if (errorOut) {
            *errorOut = outOfDescriptors
                ? QStringLiteral("failed to atomically save state file: Too many open files")
                : QStringLiteral("failed to atomically save state file");
        }
        return false;
    }
    g_directorySyncCount.fetch_add(1, std::memory_order_relaxed);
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
    return stateFilePath(QStringLiteral("ravel/session.json"));
}

static bool removeSessionFiles(QString const& path, QStringList const& filters)
{
    if (path.isEmpty())
        return false;
    QDir const dir = QFileInfo(path).dir();
    bool ok = true;
    for (auto const& name : dir.entryList(filters, QDir::Files | QDir::System | QDir::Hidden))
        ok = QFile::remove(dir.filePath(name)) && ok;
    return ok;
}

bool SessionStore::purgeBackups(QString const& sessionPath)
{
    auto const name = QFileInfo(sessionPath).fileName();
    return removeSessionFiles(sessionPath, { name + ".bak", name + ".last-good", name + ".daily-*", name + ".damaged-*" });
}

bool SessionStore::resetSession(QString const& sessionPath, QString const& cookiesPath)
{
    bool ok = purgeBackups(sessionPath);
    ok = removeSessionFiles(sessionPath, { QFileInfo(sessionPath).fileName(), QFileInfo(sessionPath).fileName() + ".shares" }) && ok;
    return removeSessionFiles(cookiesPath, { "session-cookies*", "agent-session*" }) && ok;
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

SessionStore::LoadResult SessionStore::inspectJsonFile(QString const& filePath, int expectedVersion, qint64 maxBytes)
{
    LoadResult res;
    if (filePath.trimmed().isEmpty()) {
        res.status = LoadStatus::Damaged;
        res.error = QStringLiteral("empty session path");
        return res;
    }

    auto file = SafeStateFile::read(filePath, maxBytes);
    if (file.status == ReadFileStatus::NotFound)
        return res;
    if (file.status != ReadFileStatus::Ok) {
        res.status = LoadStatus::Damaged;
        res.error = file.error;
        return res;
    }
    res.rawBytes = std::move(file.rawBytes);
    auto const& bytes = res.rawBytes;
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
    if (obj.value(QStringLiteral("version")).toDouble() > expectedVersion) {
        res.status = LoadStatus::NewerVersion;
        res.root = obj;
        res.error = QStringLiteral("newer session schema version");
        return res;
    }
    if (version < 1) {
        res.status = LoadStatus::Damaged;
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
    if (!lastGood.isEmpty() && !QFileInfo(lastGood).isSymLink() && QFileInfo(lastGood).isFile())
        out.append(lastGood);
    QVector<DailyBackupEntry> const daily = list_daily_backups_sorted(filePath);
    for (DailyBackupEntry const& entry : daily)
        out.append(entry.path);
    QString const legacyBak = filePath.trimmed().isEmpty() ? QString() : (filePath + QStringLiteral(".bak"));
    if (!legacyBak.isEmpty() && !QFileInfo(legacyBak).isSymLink() && QFileInfo(legacyBak).isFile() && !out.contains(legacyBak))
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
    auto cleanUrl = [&] {
        auto clean = parsed.adjusted(QUrl::RemoveUserInfo | QUrl::RemoveFragment);
        if (clean.hasQuery()) {
            static QRegularExpression const sensitive(
                "^(?:token|access_token|id_token|refresh_token|oauth_token|auth|code|api_key|apikey|key|sig|signature|secret|session|session_id|password|passwd|jwt|x-amz-signature|x-amz-security-token)$",
                QRegularExpression::CaseInsensitiveOption);
            QUrlQuery filtered;
            for (auto const& pair : QUrlQuery(clean).queryItems(QUrl::FullyEncoded)) {
                if (!sensitive.match(QUrl::fromPercentEncoding(pair.first.toUtf8())).hasMatch())
                    filtered.addQueryItem(pair.first, pair.second);
            }
            clean.setQuery(filtered);
        }
        return clean.toString();
    };
    QString const scheme = parsed.scheme().toLower();
    if (scheme == QLatin1String("http") || scheme == QLatin1String("https")) {
        if (parsed.host().trimmed().isEmpty())
            return {};
        return cleanUrl();
    }
    if (scheme == QLatin1String("ravel"))
        return cleanUrl();
    if (scheme == QLatin1String("about")) {
        QString const path = parsed.path().trimmed();
        if (trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0
            || trimmed.startsWith(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive)
            || path.compare(QStringLiteral("blank"), Qt::CaseInsensitive) == 0
            || path.compare(QStringLiteral("srcdoc"), Qt::CaseInsensitive) == 0) {
            return {};
        }
        return cleanUrl();
    }
    if (scheme == QLatin1String("file")) {
        if (parsed.path().trimmed().isEmpty())
            return {};
        return cleanUrl();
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
            return QStringLiteral("view-source:") + sanitizeSessionUrl(inner);
        }
        if (innerScheme == QLatin1String("file") && !innerParsed.path().trimmed().isEmpty())
            return QStringLiteral("view-source:") + sanitizeSessionUrl(inner);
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
    if (!lastGood.isEmpty() && !QFileInfo(lastGood).isSymLink())
        saveBackupBytesToFile(lastGood, bytes);

    QDate const today = currentBackupDate();
    QString const todayDaily = dailyBackupPath(sessionPath, today);
    if (!todayDaily.isEmpty() && !QFileInfo(todayDaily).isSymLink()) {
        bool const dailyExists = QFileInfo(todayDaily).isFile();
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
    QFileInfo const info(filePath);
    if (info.fileName().isEmpty() || filePath.contains(QChar::Null))
        return false;
    int const dir = openDirectoryChain(info.absolutePath(), true);
    if (dir < 0)
        return false;
    auto closeDir = qScopeGuard([&] { ::close(dir); });
    auto const name = QFile::encodeName(info.fileName());
    struct stat st {};
    if (::fstatat(dir, name.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    if (!S_ISREG(st.st_mode))
        return ::unlinkat(dir, name.constData(), 0) == 0;

    QDate const date = currentBackupDate();
    QString const dateStr = date.toString(QStringLiteral("yyyy-MM-dd"));
    QString const base = filePath + QStringLiteral(".damaged-") + dateStr;
    int maxTodaySuffix = 0;
    QVector<DamagedBackupEntry> const existing = list_damaged_files_sorted(filePath);
    for (DamagedBackupEntry const& entry : existing) {
        if (entry.date == date)
            maxTodaySuffix = std::max(maxTodaySuffix, entry.suffix);
    }

    if (maxTodaySuffix >= 1000)
        return false;
    for (int suffix = maxTodaySuffix + 1; suffix <= 1000; ++suffix) {
        QString const dest = suffix == 1 ? base : QStringLiteral("%1-%2").arg(base).arg(suffix);
        auto const target = QFile::encodeName(QFileInfo(dest).fileName());
        if (::renameat2(dir, name.constData(), dir, target.constData(), RENAME_NOREPLACE) != 0) {
            if (errno == EEXIST)
                continue;
            return false;
        }
        int const fd = ::openat(dir, target.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd >= 0) {
            struct stat moved {};
            if (!::fstat(fd, &moved) && moved.st_dev == st.st_dev && moved.st_ino == st.st_ino && moved.st_nlink == 1)
                (void)::fchmod(fd, 0600);
            ::close(fd);
        }
        if (quarantinedPathOut)
            *quarantinedPathOut = dest;
        QVector<DamagedBackupEntry> const damaged = list_damaged_files_sorted(filePath);
        for (int i = kMaxDamagedBackups; i < damaged.size(); ++i)
            QFile::remove(damaged.at(i).path);
        return true;
    }
    return false;
}

// ---- SessionWriter (RAV-55) ----

SessionWriter::SessionWriter() = default;

SessionWriter::~SessionWriter()
{
    m_writer.shutdown(CoalescingWriter<Job>::Shutdown::Drain);
}

void SessionWriter::submitPayload(QString const& path, PayloadProducer producer)
{
    std::lock_guard lock(m_statsMutex);
    bool replaced = false;
    if (m_writer.submit([&](quint64 seq) { return Job { path, std::move(producer), seq }; }, &replaced)) {
        ++m_stats.submitted;
        if (replaced)
            ++m_stats.coalesced;
    }
}

bool SessionWriter::writeNow(
    QString const& path,
    QByteArray const& bytes,
    QString* errorOut,
    std::optional<bool> knownMeaningful)
{
    quint64 seq;
    {
        std::lock_guard lock(m_statsMutex);
        bool replaced = false;
        seq = m_writer.reserveSyncWrite(&replaced);
        if (replaced)
            ++m_stats.coalesced;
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
        std::lock_guard lock(m_statsMutex);
        ++m_stats.coalesced;
        return true;
    }
    if (skipIfSame && path == m_lastPath && bytes == m_lastBytes && QFileInfo::exists(path)) {
        m_lastCommittedSeq = seq;
        std::lock_guard lock(m_statsMutex);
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
    std::lock_guard lock(m_statsMutex);
    if (ok)
        ++m_stats.written;
    else
        ++m_stats.failed;
    return ok;
}

void SessionWriter::writeInBackground(Job job)
{
    Payload const payload = job.producer ? job.producer() : Payload {};
    job.producer = nullptr; // release the snapshot before the (slow) disk write
    if (!payload.bytes.isEmpty()) {
        QString err;
        std::lock_guard writeLock(m_writeMutex);
        if (!writeLocked(job.path, payload.bytes, payload.meaningful, job.seq, /*skipIfSame=*/true, &err) && !err.isEmpty())
            std::cerr << "ravel-shell: failed to save session (" << err.toStdString() << ")\n";
    }
}

bool SessionWriter::waitForIdle(int timeoutMs)
{
    return m_writer.waitForIdle(timeoutMs);
}

bool SessionWriter::busy() const
{
    return m_writer.busy();
}

SessionWriter::Stats SessionWriter::stats() const
{
    std::lock_guard lock(m_statsMutex);
    return m_stats;
}

}
