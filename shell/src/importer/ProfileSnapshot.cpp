#include "importer/ProfileSnapshot.h"
#include "config/PrivateFolders.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStorageInfo>

#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

constexpr qsizetype kCopyChunkBytes = 1024 * 1024; // 1 MiB
std::atomic<quint64> g_snapshotProbeConnSeq { 1 };

struct RegularFileStat {
    bool exists { false };
    bool isRegular { false };
    qint64 size { 0 };
    qint64 mtimeSec { 0 };
    qint64 mtimeNsec { 0 };
    bool ioError { false };
};

RegularFileStat statRegularReadOnly(QString const& path, ImportProbeHook const& probeHook)
{
    RegularFileStat out;
    if (probeHook)
        probeHook(path);

    QByteArray const encoded = QFile::encodeName(path);
    if (encoded.isEmpty())
        return out;

    int const fd = ::open(encoded.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) {
        int const err = errno;
        if (err == ENOENT)
            return out;
        if (err == EISDIR || err == ENXIO || err == EOPNOTSUPP) {
            out.exists = true;
            out.isRegular = false;
            return out;
        }
        out.exists = true;
        out.ioError = true;
        return out;
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        out.exists = true;
        out.ioError = true;
        return out;
    }
    ::close(fd);

    out.exists = true;
    out.isRegular = S_ISREG(st.st_mode);
    out.size = static_cast<qint64>(st.st_size);
    out.mtimeSec = static_cast<qint64>(st.st_mtim.tv_sec);
    out.mtimeNsec = static_cast<qint64>(st.st_mtim.tv_nsec);
    return out;
}

bool metaEqual(RegularFileStat const& a, RegularFileStat const& b)
{
    return a.exists == b.exists
        && a.isRegular == b.isRegular
        && a.size == b.size
        && a.mtimeSec == b.mtimeSec
        && a.mtimeNsec == b.mtimeNsec;
}

bool probeSqliteReadable(QString const& dbCopyPath)
{
    if (!QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE")))
        return true; // Caller will surface driver-missing error cleanly.

    quint64 const seq = g_snapshotProbeConnSeq.fetch_add(1, std::memory_order_relaxed);
    QString const connName = QStringLiteral("ravel-import-probe-%1").arg(seq);
    bool ok = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
        db.setDatabaseName(dbCopyPath);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=0"));
        if (db.open()) {
            QSqlQuery q(db);
            bool const pragmasOk = q.exec(QStringLiteral("PRAGMA query_only=ON"))
                && q.exec(QStringLiteral("PRAGMA trusted_schema=OFF"))
                && q.exec(QStringLiteral("PRAGMA cell_size_check=ON"));
            if (pragmasOk && q.exec(QStringLiteral("PRAGMA schema_version")) && q.next()) {
                ok = true;
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connName);
    return ok;
}

void removeIfPresent(QString const& path)
{
    QByteArray const encoded = QFile::encodeName(path);
    if (!encoded.isEmpty())
        ::unlink(encoded.constData());
}

} // namespace

CopyFileStatus copyRegularFileBounded(
    QString const& srcPath,
    QString const& dstPath,
    qint64 maxBytes,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    QString* errorOut,
    ImportProbeHook const& probeHook)
{
    if (probeHook)
        probeHook(srcPath);

    if (isCancelled(cancel))
        return CopyFileStatus::Cancelled;
    if (deadline.hasExpired())
        return CopyFileStatus::DeadlineExceeded;

    QByteArray const srcEncoded = QFile::encodeName(srcPath);
    QByteArray const dstEncoded = QFile::encodeName(dstPath);
    if (srcEncoded.isEmpty() || dstEncoded.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return CopyFileStatus::NotFound;
    }

    int const srcFd = ::open(srcEncoded.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (srcFd < 0) {
        int const err = errno;
        if (err == ENOENT)
            return CopyFileStatus::NotFound;
        if (err == EISDIR || err == ENXIO || err == EOPNOTSUPP) {
            if (errorOut)
                *errorOut = QStringLiteral("Couldn't read this profile. Nothing was imported.");
            return CopyFileStatus::NotRegularFile;
        }
        if (errorOut)
            *errorOut = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return CopyFileStatus::IoError;
    }

    struct stat st {};
    if (::fstat(srcFd, &st) != 0) {
        ::close(srcFd);
        if (errorOut)
            *errorOut = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return CopyFileStatus::IoError;
    }

    if (!S_ISREG(st.st_mode)) {
        ::close(srcFd);
        if (errorOut)
            *errorOut = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return CopyFileStatus::NotRegularFile;
    }

    if (maxBytes > 0 && st.st_size > maxBytes) {
        ::close(srcFd);
        if (errorOut)
            *errorOut = QStringLiteral("This bookmarks file is too large.");
        return CopyFileStatus::TooLarge;
    }

    int const dstFd = ::open(dstEncoded.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (dstFd < 0) {
        ::close(srcFd);
        if (errorOut)
            *errorOut = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return CopyFileStatus::IoError;
    }

    std::vector<char> buf(static_cast<size_t>(kCopyChunkBytes));
    qint64 totalWritten = 0;

    auto abortCopy = [&](CopyFileStatus status, QString const& msg) -> CopyFileStatus {
        ::close(dstFd);
        ::close(srcFd);
        ::unlink(dstEncoded.constData());
        if (errorOut && !msg.isEmpty())
            *errorOut = msg;
        return status;
    };

    for (;;) {
        if (isCancelled(cancel))
            return abortCopy(CopyFileStatus::Cancelled, {});
        if (deadline.hasExpired())
            return abortCopy(CopyFileStatus::DeadlineExceeded,
                QStringLiteral("Reading this profile took too long. Nothing was imported."));

        ssize_t const n = ::read(srcFd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return abortCopy(CopyFileStatus::IoError,
                QStringLiteral("Couldn't read this profile. Nothing was imported."));
        }
        if (n == 0)
            break;

        if (maxBytes > 0 && totalWritten + static_cast<qint64>(n) > maxBytes) {
            return abortCopy(CopyFileStatus::TooLarge,
                QStringLiteral("This bookmarks file is too large."));
        }

        ssize_t written = 0;
        while (written < n) {
            ssize_t const w = ::write(dstFd, buf.data() + written, static_cast<size_t>(n - written));
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                return abortCopy(CopyFileStatus::IoError,
                    QStringLiteral("Couldn't read this profile. Nothing was imported."));
            }
            written += w;
        }
        totalWritten += static_cast<qint64>(n);
    }

    ::close(dstFd);
    ::close(srcFd);
    return CopyFileStatus::Ok;
}

FirefoxSnapshot snapshotFirefoxPlaces(
    QString const& profileDir,
    ImportEnv const& env,
    CancelToken const& cancel,
    QDeadlineTimer deadline,
    qint64 availableSpaceOverride,
    ImportProbeHook const& probeHook)
{
    FirefoxSnapshot snap;
    if (isCancelled(cancel)) {
        snap.cancelled = true;
        return snap;
    }
    if (deadline.hasExpired()) {
        snap.timedOut = true;
        snap.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
        return snap;
    }

    QString const srcMain = QDir(profileDir).filePath(QStringLiteral("places.sqlite"));
    QString const srcWal = QDir(profileDir).filePath(QStringLiteral("places.sqlite-wal"));

    RegularFileStat const initialMain = statRegularReadOnly(srcMain, probeHook);
    if (!initialMain.exists || !initialMain.isRegular || initialMain.ioError) {
        snap.error = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return snap;
    }
    if (initialMain.size > ImportLimits::kMaxPlacesBytes) {
        snap.error = QStringLiteral("This profile database is too large (over 256 MB).");
        return snap;
    }

    RegularFileStat const initialWal = statRegularReadOnly(srcWal, probeHook);
    if (initialWal.exists && (!initialWal.isRegular || initialWal.ioError)) {
        snap.error = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return snap;
    }
    if (initialWal.exists && initialWal.size > ImportLimits::kMaxPlacesWalBytes) {
        snap.error = QStringLiteral("This profile WAL file is too large (over 64 MB).");
        return snap;
    }

    // Create private 0700 snapshot directory on disk (env.cacheHome/ravel, fallback QDir::tempPath).
    QString baseTemplate;
    if (!env.cacheHome.isEmpty()) {
        QString const cacheRavel = QDir(env.cacheHome).filePath(QStringLiteral("ravel"));
        if (makePrivateFolder(cacheRavel))
            baseTemplate = QDir(cacheRavel).filePath(QStringLiteral("import-snapshot-XXXXXX"));
    }
    if (baseTemplate.isEmpty())
        baseTemplate = QDir(QDir::tempPath()).filePath(QStringLiteral("ravel-import-XXXXXX"));

    auto tempDir = std::make_unique<QTemporaryDir>(baseTemplate);
    if (!tempDir->isValid()) {
        tempDir = std::make_unique<QTemporaryDir>(
            QDir(QDir::tempPath()).filePath(QStringLiteral("ravel-import-XXXXXX")));
    }
    if (!tempDir->isValid()) {
        snap.error = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return snap;
    }
    tempDir->setAutoRemove(true);
    ::chmod(QFile::encodeName(tempDir->path()).constData(), 0700);

    // Free-space check: >= 2 * (main + wal)
    qint64 const neededBytes = 2LL * (initialMain.size + (initialWal.exists ? initialWal.size : 0));
    qint64 const availBytes = (availableSpaceOverride >= 0)
        ? availableSpaceOverride
        : QStorageInfo(tempDir->path()).bytesAvailable();
    if (availBytes >= 0 && availBytes < neededBytes) {
        snap.error = QStringLiteral("Not enough free disk space to read this profile safely.");
        return snap;
    }

    QString const dstMain = tempDir->filePath(QStringLiteral("places.sqlite"));
    QString const dstWal = tempDir->filePath(QStringLiteral("places.sqlite-wal"));
    QString const dstShm = tempDir->filePath(QStringLiteral("places.sqlite-shm"));

    constexpr int kMaxAttempts = 3;
    bool readable = false;
    bool walCopied = false;

    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        if (isCancelled(cancel)) {
            snap.cancelled = true;
            return snap;
        }
        if (deadline.hasExpired()) {
            snap.timedOut = true;
            snap.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
            return snap;
        }

        removeIfPresent(dstMain);
        removeIfPresent(dstWal);
        removeIfPresent(dstShm);

        RegularFileStat const beforeMain = statRegularReadOnly(srcMain, probeHook);
        RegularFileStat const beforeWal = statRegularReadOnly(srcWal, probeHook);
        if (!beforeMain.exists || !beforeMain.isRegular || beforeMain.ioError) {
            snap.error = QStringLiteral("Couldn't read this profile. Nothing was imported.");
            return snap;
        }
        if (beforeMain.size > ImportLimits::kMaxPlacesBytes) {
            snap.error = QStringLiteral("This profile database is too large (over 256 MB).");
            return snap;
        }

        QString copyErr;
        CopyFileStatus const mainStatus = copyRegularFileBounded(
            srcMain, dstMain, ImportLimits::kMaxPlacesBytes, cancel, deadline, &copyErr, probeHook);
        if (mainStatus == CopyFileStatus::Cancelled) {
            snap.cancelled = true;
            return snap;
        }
        if (mainStatus == CopyFileStatus::DeadlineExceeded) {
            snap.timedOut = true;
            snap.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
            return snap;
        }
        if (mainStatus == CopyFileStatus::TooLarge) {
            snap.error = QStringLiteral("This profile database is too large (over 256 MB).");
            return snap;
        }
        if (mainStatus != CopyFileStatus::Ok) {
            snap.error = copyErr.isEmpty()
                ? QStringLiteral("Couldn't read this profile. Nothing was imported.")
                : copyErr;
            return snap;
        }

        walCopied = false;
        if (beforeWal.exists && beforeWal.isRegular && !beforeWal.ioError) {
            if (beforeWal.size > ImportLimits::kMaxPlacesWalBytes) {
                snap.error = QStringLiteral("This profile WAL file is too large (over 64 MB).");
                return snap;
            }
            CopyFileStatus const walStatus = copyRegularFileBounded(
                srcWal, dstWal, ImportLimits::kMaxPlacesWalBytes, cancel, deadline, &copyErr, probeHook);
            if (walStatus == CopyFileStatus::Cancelled) {
                snap.cancelled = true;
                return snap;
            }
            if (walStatus == CopyFileStatus::DeadlineExceeded) {
                snap.timedOut = true;
                snap.error = QStringLiteral("Reading this profile took too long. Nothing was imported.");
                return snap;
            }
            if (walStatus == CopyFileStatus::TooLarge) {
                snap.error = QStringLiteral("This profile WAL file is too large (over 64 MB).");
                return snap;
            }
            if (walStatus == CopyFileStatus::Ok) {
                walCopied = true;
            } else if (walStatus != CopyFileStatus::NotFound) {
                // Transient error on WAL (e.g. rotated/disappeared): retry next attempt.
                continue;
            }
        }

        RegularFileStat const afterMain = statRegularReadOnly(srcMain, probeHook);
        RegularFileStat const afterWal = statRegularReadOnly(srcWal, probeHook);
        bool const consistent = metaEqual(beforeMain, afterMain) && metaEqual(beforeWal, afterWal);
        if (!consistent && attempt + 1 < kMaxAttempts)
            continue;

        if (probeSqliteReadable(dstMain)) {
            readable = true;
            break;
        }
    }

    if (!readable && walCopied) {
        // Fallback once with main file only (drop WAL copy).
        removeIfPresent(dstWal);
        removeIfPresent(dstShm);
        if (probeSqliteReadable(dstMain)) {
            readable = true;
            walCopied = false;
            snap.walFallbackUsed = true;
        }
    }

    if (!readable) {
        snap.error = QStringLiteral("Couldn't read this profile. Nothing was imported.");
        return snap;
    }

    snap.tempDir = std::move(tempDir);
    snap.placesCopyPath = dstMain;
    snap.walCopied = walCopied;
    return snap;
}

} // namespace Ravel
