#pragma once

#include "config/PrivateFolders.h"
#include "config/SafeFileRead.h"
#include "config/StrictPath.h"

#include <QJsonValue>
#include <QScopeGuard>
#include <QUuid>
#include <cmath>
#include <functional>

namespace Ravel {

inline qint64 safeJsonTimestampMs(QJsonValue const& value)
{
    double const ms = value.toDouble();
    return std::isfinite(ms) && ms >= 0 && ms <= 4102444800000.0 ? static_cast<qint64>(ms) : 0;
}

namespace SafeStateFile {

constexpr qint64 smallLimit = 2 * 1024 * 1024;
constexpr qint64 largeLimit = 16 * 1024 * 1024;

inline ReadFileResult read(QString const& path, qint64 limit, bool singleOwnedLink = false)
{
    return readRegularFileUtf8(path, limit, { .noFollow = true, .singleOwnedLink = singleOwnedLink, .rawOnly = true });
}

inline bool writeAllFd(int fd, QByteArrayView bytes)
{
    while (!bytes.isEmpty()) {
        ssize_t const n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        bytes = bytes.sliced(n);
    }
    return true;
}

// Pin the parent for every operation. Starter files use linkat to avoid
// replacing a file created by another program during the write.
inline bool commit(QString const& path, QByteArray const& bytes, bool exclusive, bool remove,
    std::function<void()> const& midWrite)
{
    QFileInfo const info(path);
    if (path.contains(QChar::Null) || info.fileName().isEmpty() || !makePrivateFolder(info.absolutePath()))
        return false;
    int const parent = openDirectoryChain(info.absolutePath(), true);
    if (parent < 0)
        return false;
    int const dir = ::openat(parent, ".", O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
    ::close(parent);
    if (dir < 0)
        return false;
    auto closeDir = qScopeGuard([&] { ::close(dir); });
    struct stat st {};
    if (::fstat(dir, &st) || st.st_uid != ::geteuid())
        return false;
    if (!exclusive && info.dir().dirName() == "ravel" && ::fchmod(dir, 0700))
        return false;
    auto name = QFile::encodeName(info.fileName());
    auto targetSafe = [&] {
        if (::fstatat(dir, name.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0)
            return errno == ENOENT;
        return !exclusive && S_ISREG(st.st_mode) && st.st_uid == ::geteuid();
    };
    if (!targetSafe())
        return false;
    if (remove)
        return (::unlinkat(dir, name.constData(), 0) == 0 || errno == ENOENT) && ::fsync(dir) == 0;
    auto temp = QByteArray(".pending-") + QUuid::createUuid().toByteArray(QUuid::Id128);
    int fd = ::openat(dir, temp.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    auto cleanup = qScopeGuard([&] { ::unlinkat(dir, temp.constData(), 0); });
    auto closeFile = qScopeGuard([&] { ::close(fd); });
    if (::fchmod(fd, 0600) != 0)
        return false;
    QByteArrayView rest(bytes);
    if (midWrite) {
        if (!writeAllFd(fd, rest.first(bytes.size() / 2)))
            return false;
        midWrite();
        rest = rest.sliced(bytes.size() / 2);
    }
    if (!writeAllFd(fd, rest) || ::fsync(fd) != 0)
        return false;
    closeFile.dismiss();
    if (::close(fd) != 0 || !targetSafe())
        return false;
    int const rc = exclusive ? ::linkat(dir, temp.constData(), dir, name.constData(), 0)
                             : ::renameat(dir, temp.constData(), dir, name.constData());
    if (rc != 0)
        return false;
    if (exclusive && ::unlinkat(dir, temp.constData(), 0) != 0)
        return false;
    cleanup.dismiss();
    return ::fsync(dir) == 0;
}

inline bool write(QString const& path, QByteArray const& bytes, bool exclusive = false,
    std::function<void()> const& midWrite = {})
{
    return commit(path, bytes, exclusive, false, midWrite);
}

inline bool remove(QString const& path)
{
    return commit(path, {}, false, true, {});
}

}
}
