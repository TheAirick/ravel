#include "config/SafeFileRead.h"
#include "config/StrictPath.h"

#include <QFile>

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

ReadFileResult readRegularFileUtf8(QString const& path, qint64 maxBytes, SafeReadOptions const& options)
{
    ReadFileResult result;
    QByteArray const encoded = QFile::encodeName(path);
    if (encoded.isEmpty() || encoded.contains(char(0)) || (!options.canonicalRoot.isEmpty()
            && !QFileInfo(path).absoluteFilePath().startsWith(QDir::cleanPath(options.canonicalRoot) + QLatin1Char('/')))) {
        result.status = ReadFileStatus::NotFound;
        return result;
    }

    int const fd = options.noFollow || options.requirePrivateOwner || !options.canonicalRoot.isEmpty()
        ? openStrictRead(path, options.requirePrivateOwner) : ::open(encoded.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int const errNo = errno;
        if (errNo == ENOENT) {
            result.status = ReadFileStatus::NotFound;
            return result;
        }
        if (errNo == EISDIR || errNo == ENXIO || errNo == EOPNOTSUPP) {
            result.status = ReadFileStatus::NotRegularFile;
            result.error = QStringLiteral("'%1' is not a regular file").arg(path);
            return result;
        }
        result.status = ReadFileStatus::IoError;
        result.error = QStringLiteral("unable to open '%1'").arg(path);
        return result;
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        result.status = ReadFileStatus::IoError;
        result.error = QStringLiteral("unable to stat '%1'").arg(path);
        return result;
    }

    if (!S_ISREG(st.st_mode) || (options.singleOwnedLink && (st.st_uid != ::geteuid() || st.st_nlink != 1))
        || (options.requirePrivateOwner && (st.st_uid != ::geteuid() || (st.st_mode & 0022)))) {
        ::close(fd);
        result.status = ReadFileStatus::NotRegularFile;
        result.error = QStringLiteral("'%1' is not a regular file").arg(path);
        return result;
    }

    if (maxBytes > 0 && st.st_size > maxBytes) {
        ::close(fd);
        result.status = ReadFileStatus::TooLarge;
        result.error = QStringLiteral("'%1' exceeds maximum size of %2 bytes").arg(path).arg(maxBytes);
        return result;
    }

    QByteArray data;
    if (st.st_size > 0 && (maxBytes <= 0 || st.st_size <= maxBytes))
        data.reserve(static_cast<qsizetype>(st.st_size));

    char buf[8192];
    for (;;) {
        ssize_t const n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ::close(fd);
            result.status = ReadFileStatus::IoError;
            result.error = QStringLiteral("failed reading '%1'").arg(path);
            return result;
        }
        if (n == 0)
            break;
        if (maxBytes > 0 && static_cast<qint64>(data.size()) + static_cast<qint64>(n) > maxBytes) {
            ::close(fd);
            result.status = ReadFileStatus::TooLarge;
            result.error = QStringLiteral("'%1' exceeds maximum size of %2 bytes").arg(path).arg(maxBytes);
            return result;
        }
        data.append(buf, static_cast<qsizetype>(n));
    }

    ::close(fd);
    result.status = ReadFileStatus::Ok;
    result.rawBytes = data;
    if (!options.rawOnly)
        result.content = QString::fromUtf8(data);
    return result;
}

}
