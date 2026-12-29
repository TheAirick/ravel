#include "engine/CrashLogStore.h"

#include "config/PrivateFolders.h"
#include "engine/CrashDiagnostics.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QStandardPaths>
#include <QTimeZone>
#include <QVariantMap>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

bool writeAllFd(int fd, QByteArray const& payload)
{
    char const* ptr = payload.constData();
    qsizetype remaining = payload.size();
    while (remaining > 0) {
        ssize_t const written = ::write(fd, ptr, static_cast<size_t>(remaining));
        if (written > 0) {
            ptr += written;
            remaining -= written;
        } else if (written < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

// Atomic, symlink-refusing write inside dirFd: never follows, overwrites, or chmods a symlink
// at either the parent directory or the target file path.
bool writeBytesAtomically(QString const& filePath, QByteArray const& payload)
{
    if (filePath.trimmed().isEmpty())
        return false;

    QFileInfo const info(filePath);
    QString const dirPath = info.absolutePath();
    QString const baseName = info.fileName();
    if (dirPath.isEmpty() || baseName.isEmpty() || baseName == QStringLiteral(".") || baseName == QStringLiteral(".."))
        return false;

    if (!makePrivateFolder(dirPath))
        return false;

    QByteArray const dirNative = QFile::encodeName(dirPath);
    int const dirFd = ::open(dirNative.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dirFd < 0)
        return false;

    auto closeDir = [dirFd]() {
        ::close(dirFd);
    };

    struct stat dirSt {};
    if (::fstat(dirFd, &dirSt) != 0 || !S_ISDIR(dirSt.st_mode) || dirSt.st_uid != ::geteuid()) {
        closeDir();
        return false;
    }
    (void)::fchmod(dirFd, S_IRWXU);

    QByteArray const baseNative = QFile::encodeName(baseName);
    auto targetIsSafeOrAbsent = [dirFd, &baseNative]() {
        struct stat existingSt {};
        if (::fstatat(dirFd, baseNative.constData(), &existingSt, AT_SYMLINK_NOFOLLOW) != 0)
            return errno == ENOENT;
        return !S_ISLNK(existingSt.st_mode) && S_ISREG(existingSt.st_mode);
    };

    auto warnUnsafeTargetOnce = []() {
        static std::atomic<bool> s_warnedUnsafeTarget { false };
        if (!s_warnedUnsafeTarget.exchange(true, std::memory_order_relaxed))
            std::cerr << "ravel-shell: crash log path is not a regular file; refusing to write\n";
    };

    if (!targetIsSafeOrAbsent()) {
        warnUnsafeTargetOnce();
        closeDir();
        return false;
    }

    QByteArray tmpNative;
    int tmpFd = -1;
    pid_t const selfPid = ::getpid();
    for (int attempt = 0; attempt < 64; ++attempt) {
        tmpNative = baseNative + ".tmp." + QByteArray::number(static_cast<qint64>(selfPid))
            + "." + QByteArray::number(attempt);
        tmpFd = ::openat(
            dirFd,
            tmpNative.constData(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
            S_IRUSR | S_IWUSR);
        if (tmpFd >= 0)
            break;
        if (errno != EEXIST) {
            closeDir();
            return false;
        }
    }
    if (tmpFd < 0) {
        closeDir();
        return false;
    }

    (void)::fchmod(tmpFd, S_IRUSR | S_IWUSR);
    bool const okWrite = writeAllFd(tmpFd, payload) && (::fsync(tmpFd) == 0);
    bool const okClose = (::close(tmpFd) == 0);
    if (!okWrite || !okClose) {
        (void)::unlinkat(dirFd, tmpNative.constData(), 0);
        closeDir();
        return false;
    }

    // Re-verify immediately before renameat so a symlink planted during write is never replaced.
    if (!targetIsSafeOrAbsent()) {
        warnUnsafeTargetOnce();
        (void)::unlinkat(dirFd, tmpNative.constData(), 0);
        closeDir();
        return false;
    }

    if (::renameat(dirFd, tmpNative.constData(), dirFd, baseNative.constData()) != 0) {
        (void)::unlinkat(dirFd, tmpNative.constData(), 0);
        closeDir();
        return false;
    }

    (void)::fsync(dirFd);
    closeDir();
    return true;
}

struct BackgroundWriter {
    std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    QString pendingPath;
    QByteArray pendingPayload;
    quint64 queuedGen { 0 };
    quint64 completedGen { 0 };
    bool hasPending { false };
    bool lastWriteOk { true };
    bool stop { false };
    bool started { false };

    ~BackgroundWriter()
    {
        shutdown();
    }

    void ensureStartedLocked()
    {
        if (started)
            return;
        started = true;
        worker = std::thread([this]() { run(); });
    }

    void enqueue(QString const& path, QByteArray const& payload)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            ensureStartedLocked();
            pendingPath = path;
            pendingPayload = payload;
            hasPending = true;
            ++queuedGen;
        }
        cv.notify_all();
    }

    void flush()
    {
        std::unique_lock<std::mutex> lock(mutex);
        if (!started)
            return;
        quint64 const targetGen = queuedGen;
        cv.wait(lock, [this, targetGen]() {
            return completedGen >= targetGen && !hasPending;
        });
    }

    bool lastWriteSucceeded()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return lastWriteOk;
    }

    void resetLastWriteStatus()
    {
        std::lock_guard<std::mutex> lock(mutex);
        lastWriteOk = true;
    }

    void shutdown()
    {
        std::thread toJoin;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!started)
                return;
            stop = true;
            toJoin = std::move(worker);
        }
        cv.notify_all();
        if (toJoin.joinable())
            toJoin.join();
        std::lock_guard<std::mutex> lock(mutex);
        started = false;
        stop = false;
    }

    void run()
    {
        for (;;) {
            QString path;
            QByteArray payload;
            quint64 gen = 0;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [this]() { return hasPending || stop; });
                if (!hasPending && stop)
                    return;
                path = std::move(pendingPath);
                payload = std::move(pendingPayload);
                gen = queuedGen;
                hasPending = false;
            }
            bool const ok = writeBytesAtomically(path, payload);
            {
                std::lock_guard<std::mutex> lock(mutex);
                lastWriteOk = ok;
                if (gen > completedGen)
                    completedGen = gen;
            }
            cv.notify_all();
        }
    }
};

BackgroundWriter& writer()
{
    static BackgroundWriter s_writer;
    return s_writer;
}

void pruneCorruptBackups(QString const& logPath)
{
    QFileInfo const info(logPath);
    QString const dirPath = info.absolutePath();
    QString const prefix = info.fileName() + QStringLiteral(".corrupt-");
    QByteArray const dirNative = QFile::encodeName(dirPath);
    int const dirFd = ::open(dirNative.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dirFd < 0)
        return;

    DIR* dirp = ::fdopendir(dirFd);
    if (!dirp) {
        ::close(dirFd);
        return;
    }

    struct BackupItem {
        QByteArray name;
        qint64 sec { 0 };
        qint64 nsec { 0 };
        bool isDir { false };
    };

    QByteArray const prefixNative = QFile::encodeName(prefix);
    std::vector<BackupItem> items;
    while (struct dirent* ent = ::readdir(dirp)) {
        QByteArray const name(ent->d_name);
        if (!name.startsWith(prefixNative))
            continue;
        struct stat st {};
        if (::fstatat(::dirfd(dirp), name.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        items.push_back(BackupItem {
            name,
            static_cast<qint64>(st.st_mtim.tv_sec),
            static_cast<qint64>(st.st_mtim.tv_nsec),
            S_ISDIR(st.st_mode),
        });
    }

    std::sort(items.begin(), items.end(), [](BackupItem const& a, BackupItem const& b) {
        if (a.sec != b.sec)
            return a.sec > b.sec;
        if (a.nsec != b.nsec)
            return a.nsec > b.nsec;
        return a.name > b.name;
    });

    for (size_t i = static_cast<size_t>(CrashLogStore::kMaxCorruptBackups); i < items.size(); ++i) {
        int const flags = items[i].isDir ? AT_REMOVEDIR : 0;
        (void)::unlinkat(::dirfd(dirp), items[i].name.constData(), flags);
    }

    ::closedir(dirp);
}

QString normalizeReason(QString const& reason)
{
    QString const trimmed = reason.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("ProcessCrash") : trimmed;
}

QString formatEngineVersion(CrashDiagnostics::BuildSnapshot const& snap)
{
    QString text = QStringLiteral("Ladybird");
    if (!snap.engineDate.isEmpty())
        text += QStringLiteral(" ") + snap.engineDate;
    if (!snap.engineRev.isEmpty())
        text += QStringLiteral(" (%1)").arg(snap.engineRev);
    return text;
}

QJsonObject entryToDiskJson(CrashLogEntry const& entry)
{
    QJsonObject obj;
    if (!entry.id.isEmpty())
        obj.insert(QStringLiteral("id"), entry.id);
    obj.insert(QStringLiteral("time"), entry.timestampIso);
    if (entry.timestampMs > 0)
        obj.insert(QStringLiteral("timestamp_ms"), entry.timestampMs);
    obj.insert(QStringLiteral("ravel_version"), entry.ravelVersion);
    if (!entry.ravelBuild.isEmpty())
        obj.insert(QStringLiteral("ravel_build"), entry.ravelBuild);
    obj.insert(QStringLiteral("engine_version"), entry.engineVersion);
    obj.insert(QStringLiteral("reason"), entry.reason);
    if (!entry.site.isEmpty())
        obj.insert(QStringLiteral("site"), entry.site);
    if (!entry.workspaceId.isEmpty())
        obj.insert(QStringLiteral("workspace_id"), entry.workspaceId);
    if (entry.essentialTab)
        obj.insert(QStringLiteral("essential"), true);
    if (entry.sandboxedSession)
        obj.insert(QStringLiteral("sandboxed"), true);
    QJsonArray lines;
    for (QString const& line : entry.engineOutput)
        lines.append(line);
    obj.insert(QStringLiteral("engine_output"), lines);
    return obj;
}

QByteArray serializeDocument(QVector<CrashLogEntry> const& entries)
{
    QJsonArray arr;
    for (CrashLogEntry const& entry : entries)
        arr.append(entryToDiskJson(entry));
    QJsonObject root;
    root.insert(QStringLiteral("version"), CrashLogStore::kSchemaVersion);
    root.insert(QStringLiteral("crashes"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool parseEntryObject(QJsonObject const& obj, CrashLogEntry& out)
{
    QString const timeStr = obj.value(QStringLiteral("time")).toString().trimmed();
    QString const reasonStr = obj.value(QStringLiteral("reason")).toString().trimmed();
    if (timeStr.isEmpty() && reasonStr.isEmpty())
        return false;

    if (obj.contains(QStringLiteral("site")) && !obj.value(QStringLiteral("site")).isString())
        return false;
    if (obj.contains(QStringLiteral("engine_output")) && !obj.value(QStringLiteral("engine_output")).isArray())
        return false;
    if (obj.contains(QStringLiteral("workspace_id")) && !obj.value(QStringLiteral("workspace_id")).isString())
        return false;
    if (obj.contains(QStringLiteral("essential")) && !obj.value(QStringLiteral("essential")).isBool())
        return false;
    if (obj.contains(QStringLiteral("sandboxed")) && !obj.value(QStringLiteral("sandboxed")).isBool())
        return false;

    bool const isEssential = obj.value(QStringLiteral("essential")).toBool(false);
    bool const isSandboxed = obj.value(QStringLiteral("sandboxed")).toBool(false);
    QString const rawSite = obj.value(QStringLiteral("site")).toString();
    QString const cleanSite = (isEssential || isSandboxed || rawSite.isEmpty())
        ? QString()
        : CrashDiagnostics::sanitizeUrlForReport(rawSite);

    QStringList lines;
    if (obj.contains(QStringLiteral("engine_output"))) {
        QJsonArray const arr = obj.value(QStringLiteral("engine_output")).toArray();
        for (QJsonValue const& v : arr) {
            if (!v.isString())
                return false;
            QString const line = v.toString();
            if (!line.isEmpty())
                lines.append(line);
        }
    }

    qint64 tsMs = 0;
    if (obj.contains(QStringLiteral("timestamp_ms")) && obj.value(QStringLiteral("timestamp_ms")).isDouble())
        tsMs = static_cast<qint64>(obj.value(QStringLiteral("timestamp_ms")).toDouble(0));
    if (tsMs <= 0 && !timeStr.isEmpty()) {
        QDateTime const parsed = QDateTime::fromString(timeStr, Qt::ISODate);
        if (parsed.isValid())
            tsMs = parsed.toMSecsSinceEpoch();
    }

    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    out.timestampIso = timeStr.isEmpty()
        ? QDateTime::fromMSecsSinceEpoch(tsMs > 0 ? tsMs : QDateTime::currentMSecsSinceEpoch(), QTimeZone::utc()).toString(Qt::ISODate)
        : timeStr;
    out.timestampMs = tsMs;
    out.ravelVersion = obj.value(QStringLiteral("ravel_version")).toString().trimmed();
    if (out.ravelVersion.isEmpty())
        out.ravelVersion = QStringLiteral("unknown");
    out.ravelBuild = obj.value(QStringLiteral("ravel_build")).toString().trimmed();
    out.engineVersion = obj.value(QStringLiteral("engine_version")).toString().trimmed();
    if (out.engineVersion.isEmpty())
        out.engineVersion = QStringLiteral("Ladybird");
    out.reason = normalizeReason(reasonStr);
    out.site = cleanSite;
    out.essentialTab = isEssential;
    out.sandboxedSession = isSandboxed;
    out.workspaceId = isEssential ? QString() : obj.value(QStringLiteral("workspace_id")).toString().trimmed();

    bool const redactUrls = out.site.isEmpty() || out.essentialTab || out.sandboxedSession;
    QStringList sanitizedLines;
    for (QString const& raw : lines) {
        QString cleaned = redactUrls
            ? CrashDiagnostics::redactUrlsInLine(raw)
            : CrashDiagnostics::sanitizeUrlsInLine(raw);
        if (cleaned.size() > CrashLogStore::kMaxLineChars)
            cleaned.truncate(CrashLogStore::kMaxLineChars);
        if (!cleaned.isEmpty())
            sanitizedLines.append(cleaned);
    }
    if (sanitizedLines.size() > CrashLogStore::kMaxEngineLines)
        sanitizedLines = sanitizedLines.mid(sanitizedLines.size() - CrashLogStore::kMaxEngineLines);
    out.engineOutput = sanitizedLines;
    return true;
}

} // namespace

CrashLogStore::CrashLogStore(bool standaloneForTesting, QObject* parent)
    : QObject(parent)
{
    Q_UNUSED(standaloneForTesting);
}

CrashLogStore* CrashLogStore::instance()
{
    static CrashLogStore* s_instance = new CrashLogStore(/*standaloneForTesting=*/false);
    return s_instance;
}

CrashLogStore* CrashLogStore::create(QQmlEngine*, QJSEngine*)
{
    CrashLogStore* inst = instance();
    QJSEngine::setObjectOwnership(inst, QQmlEngine::CppOwnership);
    return inst;
}

QString CrashLogStore::defaultLogPath()
{
    QString dataHome = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
    if (dataHome.isEmpty())
        dataHome = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation).trimmed();
    if (dataHome.isEmpty())
        dataHome = QDir::homePath() + QStringLiteral("/.local/share");
    return QDir(dataHome).filePath(QStringLiteral("ravel/crash-log.json"));
}

QString CrashLogStore::genericReasonFor(QString const& reason)
{
    QString const r = reason.trimmed();
    if (r == QStringLiteral("ExceededMemoryLimit"))
        return QStringLiteral("ExceededMemoryLimit");
    if (r == QStringLiteral("RejectedIPC"))
        return QStringLiteral("RejectedIPC");
    return QStringLiteral("ProcessCrash");
}

QString CrashLogStore::reasonSummaryFor(QString const& reason)
{
    QString const r = reason.trimmed();
    if (r == QStringLiteral("ExceededMemoryLimit"))
        return tr("Page ran out of memory");
    if (r == QStringLiteral("RejectedIPC"))
        return tr("Page connection ended");
    return tr("Page crashed");
}

// The local Copy action can include origins and arbitrary engine text. A GitHub
// draft must never contain either. Project onto fixed descriptions only, even
// for a hand-edited crash log. Missing/cleared entries get no extra details.
QString CrashLogStore::reportSummary(QString const& id) const
{
    for (auto const& entry : m_entries) {
        if (id.isEmpty() || entry.id != id)
            continue;
        if (entry.sandboxedSession || entry.essentialTab || entry.site.isEmpty())
            break;

        QStringList summary { reasonSummaryFor(entry.reason) };
        qsizetype size = 0;
        for (auto const& line : entry.engineOutput) {
            size += line.size();
            if (size > kMaxLineChars) {
                summary << tr("Summary shortened. For more, use Copy in Settings > About > Crash log and remove private details before sharing.");
                break;
            }
            if (line.contains(QStringLiteral("VERIFICATION FAILED:")) || line.contains(QStringLiteral("ASSERTION FAILED:")))
                summary << tr("An internal check failed.");
            else if (line.contains(QStringLiteral("SIGSEGV")) || line.contains(QStringLiteral("Segmentation fault")))
                summary << tr("The page tried to use unavailable memory.");
            else if (line.contains(QStringLiteral("panicked at ")) || line.contains(QStringLiteral("UNEXPECTED ERROR:")))
                summary << tr("The web engine stopped after an unexpected error.");
            summary.removeDuplicates();
        }
        return summary.join(QLatin1Char('\n'));
    }
    return reasonSummaryFor(QString());
}

QString CrashLogStore::formatWhenText(qint64 timestampMs, qint64 nowMs)
{
    if (timestampMs <= 0)
        return {};
    QDateTime const then = QDateTime::fromMSecsSinceEpoch(timestampMs).toLocalTime();
    QDateTime const now = QDateTime::fromMSecsSinceEpoch(
        nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch()).toLocalTime();
    if (!then.isValid())
        return {};
    QString const timePart = then.toString(QStringLiteral("HH:mm"));
    if (then.date() == now.date())
        return tr("Today, %1").arg(timePart);
    if (then.date() == now.date().addDays(-1))
        return tr("Yesterday, %1").arg(timePart);
    if (then.date().year() == now.date().year())
        return then.toString(QStringLiteral("MMM d, HH:mm"));
    return then.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString CrashLogStore::formatEntryAsPlainText(CrashLogEntry const& entry)
{
    QString ravelText = entry.ravelVersion.isEmpty() ? QStringLiteral("unknown") : entry.ravelVersion;
    if (!entry.ravelBuild.isEmpty() && !ravelText.contains(entry.ravelBuild))
        ravelText += QStringLiteral(" (rev %1)").arg(entry.ravelBuild);

    QStringList out;
    if (!entry.timestampIso.isEmpty())
        out.append(QStringLiteral("Time: %1").arg(entry.timestampIso));
    out.append(QStringLiteral("Ravel: %1").arg(ravelText));
    out.append(QStringLiteral("Engine: %1").arg(entry.engineVersion.isEmpty() ? QStringLiteral("Ladybird") : entry.engineVersion));
    out.append(QStringLiteral("Reason: %1").arg(normalizeReason(entry.reason)));
    if (!entry.site.isEmpty())
        out.append(QStringLiteral("URL: %1").arg(entry.site));

    if (entry.engineOutput.isEmpty()) {
        out.append(QStringLiteral("Engine output: (none captured)"));
    } else {
        out.append(QStringLiteral("Engine output:"));
        for (QString const& line : entry.engineOutput)
            out.append(line);
    }
    return out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QJsonObject CrashLogStore::toAgentJsonObject(CrashLogEntry const& entry, bool visibleToAgent)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("time"), entry.timestampIso);
    obj.insert(QStringLiteral("ravel_version"), entry.ravelVersion);
    if (!entry.ravelBuild.isEmpty())
        obj.insert(QStringLiteral("ravel_build"), entry.ravelBuild);
    obj.insert(QStringLiteral("engine_version"), entry.engineVersion);
    if (!visibleToAgent) {
        obj.insert(QStringLiteral("reason"), genericReasonFor(entry.reason));
        return obj;
    }

    obj.insert(QStringLiteral("reason"), entry.reason);
    if (!entry.site.isEmpty() && !entry.essentialTab && !entry.sandboxedSession)
        obj.insert(QStringLiteral("site"), entry.site);
    QJsonArray lines;
    for (QString const& line : entry.engineOutput)
        lines.append(line);
    obj.insert(QStringLiteral("engine_output"), lines);
    return obj;
}

void CrashLogStore::setPersistenceEnabled(bool enabled)
{
    m_persistenceEnabled = enabled;
}

void CrashLogStore::setLogPathForTesting(QString const& path)
{
    writer().flush();
    m_pathOverride = path;
}

QString CrashLogStore::logPath() const
{
    if (!m_pathOverride.isEmpty())
        return m_pathOverride;
    return defaultLogPath();
}

QStringList CrashLogStore::sanitizeEngineOutput(QStringList const& lines, bool redactUrls)
{
    QStringList cleaned;
    cleaned.reserve(std::min<qsizetype>(lines.size(), kMaxEngineLines));
    for (QString const& raw : lines) {
        QString line = redactUrls
            ? CrashDiagnostics::redactUrlsInLine(raw)
            : CrashDiagnostics::sanitizeUrlsInLine(raw);
        if (line.size() > kMaxLineChars)
            line.truncate(kMaxLineChars);
        if (!line.trimmed().isEmpty())
            cleaned.append(line);
    }
    if (cleaned.size() > kMaxEngineLines)
        cleaned = cleaned.mid(cleaned.size() - kMaxEngineLines);
    return cleaned;
}

QByteArray CrashLogStore::serializeEntriesCapped(QVector<CrashLogEntry>& entries)
{
    while (entries.size() > kMaxRecords)
        entries.removeLast();

    QByteArray payload = serializeDocument(entries);
    while (payload.size() > kMaxFileBytes && entries.size() > 1) {
        entries.removeLast();
        payload = serializeDocument(entries);
    }
    if (payload.size() > kMaxFileBytes && entries.size() == 1) {
        auto& only = entries[0];
        while (payload.size() > kMaxFileBytes && !only.engineOutput.isEmpty()) {
            only.engineOutput.removeLast();
            payload = serializeDocument(entries);
        }
        if (payload.size() > kMaxFileBytes && only.site.size() > 256) {
            only.site.truncate(256);
            payload = serializeDocument(entries);
        }
    }
    return payload;
}

void CrashLogStore::enqueueSave()
{
    QByteArray const payload = serializeEntriesCapped(m_entries);
    if (m_persistenceEnabled)
        writer().enqueue(logPath(), payload);
}

void CrashLogStore::flush()
{
    writer().flush();
}

bool CrashLogStore::lastWriteSucceeded() const
{
    return writer().lastWriteSucceeded();
}

bool CrashLogStore::quarantineCorruptFile(QString const& path)
{
    QString const stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString const base = path + QStringLiteral(".corrupt-") + stamp;
    QString target = base;
    for (int suffix = 2; suffix < 1000; ++suffix) {
        struct stat st {};
        if (::lstat(QFile::encodeName(target).constData(), &st) != 0 && errno == ENOENT)
            break;
        target = base + QLatin1Char('-') + QString::number(suffix);
    }

    QByteArray const srcNative = QFile::encodeName(path);
    QByteArray const dstNative = QFile::encodeName(target);
    bool moved = false;
    if (::rename(srcNative.constData(), dstNative.constData()) == 0) {
        std::cerr << "ravel-shell: warning: corrupt crash log moved to "
                  << target.toStdString() << "; starting fresh\n";
        moved = true;
    } else {
        std::cerr << "ravel-shell: warning: could not rename corrupt crash log "
                  << path.toStdString() << "; starting fresh\n";
        moved = (::unlink(srcNative.constData()) == 0);
    }
    pruneCorruptBackups(path);
    return moved;
}

bool CrashLogStore::load()
{
    writer().flush();
    m_lastLoadRecoveredCorrupt = false;
    QString const path = logPath();
    QByteArray const nativePath = QFile::encodeName(path);

    auto recoverCorrupt = [this, &path]() {
        quarantineCorruptFile(path);
        m_lastLoadRecoveredCorrupt = true;
        m_entries.clear();
        emit entriesChanged();
        return false;
    };

    int const fd = ::open(nativePath.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            m_entries.clear();
            emit entriesChanged();
            return true;
        }
        return recoverCorrupt();
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > kMaxLoadFileBytes) {
        ::close(fd);
        return recoverCorrupt();
    }

    QByteArray raw;
    if (st.st_size > 0)
        raw.reserve(static_cast<qsizetype>(std::min<off_t>(st.st_size, kMaxLoadFileBytes)));
    char buf[8192];
    for (;;) {
        ssize_t const n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            raw.append(buf, static_cast<qsizetype>(n));
            if (raw.size() > kMaxLoadFileBytes) {
                ::close(fd);
                return recoverCorrupt();
            }
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0) {
            ::close(fd);
            return recoverCorrupt();
        } else {
            break;
        }
    }
    ::close(fd);

    QJsonParseError parseErr {};
    QJsonDocument const doc = QJsonDocument::fromJson(raw, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return recoverCorrupt();

    QJsonObject const root = doc.object();
    QJsonValue const verVal = root.value(QStringLiteral("version"));
    if (!verVal.isDouble() || std::floor(verVal.toDouble(-1.0)) != verVal.toDouble(-1.0)
        || verVal.toInt(-1) != kSchemaVersion) {
        return recoverCorrupt();
    }
    QJsonValue const crashesVal = root.value(QStringLiteral("crashes"));
    if (!crashesVal.isArray())
        return recoverCorrupt();

    QVector<CrashLogEntry> loaded;
    QJsonArray const arr = crashesVal.toArray();
    loaded.reserve(arr.size());
    for (QJsonValue const& item : arr) {
        if (!item.isObject())
            return recoverCorrupt();
        CrashLogEntry entry;
        if (!parseEntryObject(item.toObject(), entry))
            return recoverCorrupt();
        if (entry.id.isEmpty())
            entry.id = QStringLiteral("%1-%2").arg(entry.timestampMs).arg(m_nextSequence++);
        loaded.append(std::move(entry));
    }

    m_entries = std::move(loaded);
    serializeEntriesCapped(m_entries);
    emit entriesChanged();
    return true;
}

QString CrashLogStore::recordCrash(
    QString const& reason,
    QString const& rawUrl,
    QStringList const& engineOutput,
    bool hideSite,
    qint64 timestampMs,
    QString const& workspaceId,
    bool essentialTab,
    bool sandboxedSession)
{
    qint64 const ms = timestampMs > 0 ? timestampMs : QDateTime::currentMSecsSinceEpoch();
    CrashDiagnostics::BuildSnapshot const build = CrashDiagnostics::currentBuildSnapshot();
    bool const effectiveHideSite = hideSite || essentialTab || sandboxedSession;

    CrashLogEntry entry;
    entry.id = QStringLiteral("%1-%2").arg(ms).arg(m_nextSequence++);
    entry.timestampMs = ms;
    entry.timestampIso = QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc()).toString(Qt::ISODate);
    entry.ravelVersion = build.ravelVersion.isEmpty() ? QStringLiteral("unknown") : build.ravelVersion;
    entry.ravelBuild = build.ravelBuildRev;
    entry.engineVersion = formatEngineVersion(build);
    entry.reason = normalizeReason(reason);
    entry.essentialTab = essentialTab;
    entry.sandboxedSession = sandboxedSession;
    entry.workspaceId = essentialTab ? QString() : workspaceId.trimmed();
    entry.site = effectiveHideSite ? QString() : CrashDiagnostics::sanitizeUrlForReport(rawUrl);
    entry.engineOutput = sanitizeEngineOutput(engineOutput, effectiveHideSite || entry.site.isEmpty());

    m_entries.prepend(std::move(entry));
    QString const id = m_entries.first().id;
    enqueueSave();
    emit entriesChanged();
    return id;
}

bool CrashLogStore::updateCrashDetails(
    QString const& id,
    QString const& reason,
    QStringList const& engineOutput,
    bool hideSite)
{
    if (id.isEmpty())
        return false;

    for (auto& entry : m_entries) {
        if (entry.id != id)
            continue;
        bool const mustHideSite = hideSite || entry.essentialTab || entry.sandboxedSession || entry.site.isEmpty();
        QString const nextReason = normalizeReason(reason);
        QStringList const nextLines = sanitizeEngineOutput(engineOutput, mustHideSite);
        QString const nextSite = mustHideSite ? QString() : entry.site;

        // Avoid erasing already-captured output if the retention window expired.
        QStringList const effectiveLines = (!entry.engineOutput.isEmpty() && nextLines.isEmpty())
            ? entry.engineOutput
            : nextLines;

        if (entry.reason == nextReason && entry.site == nextSite && entry.engineOutput == effectiveLines)
            return false;

        entry.reason = nextReason;
        entry.site = nextSite;
        entry.engineOutput = effectiveLines;
        enqueueSave();
        emit entriesChanged();
        return true;
    }
    return false;
}

QVariantList CrashLogStore::entriesVariant() const
{
    qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
    QVariantList out;
    out.reserve(m_entries.size());
    for (CrashLogEntry const& entry : m_entries) {
        QVariantMap map;
        map.insert(QStringLiteral("id"), entry.id);
        map.insert(QStringLiteral("time"), entry.timestampIso);
        map.insert(QStringLiteral("whenText"), formatWhenText(entry.timestampMs, nowMs));
        map.insert(QStringLiteral("site"), entry.site);
        map.insert(QStringLiteral("siteLabel"), entry.site.isEmpty() ? tr("Private") : entry.site);
        map.insert(QStringLiteral("reason"), entry.reason);
        map.insert(QStringLiteral("reasonSummary"), reasonSummaryFor(entry.reason));
        map.insert(QStringLiteral("detailsText"), formatEntryAsPlainText(entry));
        map.insert(QStringLiteral("ravelVersion"), entry.ravelVersion);
        map.insert(QStringLiteral("ravelBuild"), entry.ravelBuild);
        map.insert(QStringLiteral("engineVersion"), entry.engineVersion);
        map.insert(QStringLiteral("engineOutput"), entry.engineOutput);
        out.append(map);
    }
    return out;
}

QJsonArray CrashLogStore::toAgentJsonArray(
    int limit,
    std::function<bool(CrashLogEntry const&)> const& isVisible) const
{
    int const capped = std::clamp(limit, 1, kMaxRecords);
    QJsonArray arr;
    int const count = std::min<int>(static_cast<int>(m_entries.size()), capped);
    for (int i = 0; i < count; ++i) {
        CrashLogEntry const& entry = m_entries.at(i);
        bool const visible = isVisible && isVisible(entry);
        arr.append(toAgentJsonObject(entry, visible));
    }
    return arr;
}

QJsonArray CrashLogStore::toProbeJsonArray() const
{
    QJsonArray arr;
    for (CrashLogEntry const& entry : m_entries)
        arr.append(toAgentJsonObject(entry, /*visibleToAgent=*/true));
    return arr;
}

QString CrashLogStore::formatAllAsPlainText() const
{
    if (m_entries.isEmpty())
        return {};
    QStringList blocks;
    blocks.reserve(m_entries.size());
    for (CrashLogEntry const& entry : m_entries)
        blocks.append(formatEntryAsPlainText(entry));
    return blocks.join(QStringLiteral("\n---\n\n"));
}

bool CrashLogStore::copyAllToClipboard() const
{
    QString const text = formatAllAsPlainText();
    if (text.isEmpty())
        return false;
    if (auto* clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(text, QClipboard::Clipboard);
        return true;
    }
    return false;
}

bool CrashLogStore::clear()
{
    m_entries.clear();
    bool ok = true;
    if (m_persistenceEnabled) {
        enqueueSave();
        writer().flush();
        ok = writer().lastWriteSucceeded();
    }
    emit entriesChanged();
    return ok;
}

void CrashLogStore::resetForTesting()
{
    writer().flush();
    writer().resetLastWriteStatus();
    m_entries.clear();
    m_lastLoadRecoveredCorrupt = false;
    m_nextSequence = 1;
    m_pathOverride.clear();
    m_persistenceEnabled = false;
    emit entriesChanged();
}

} // namespace Ravel
