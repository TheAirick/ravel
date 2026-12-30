#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

// In a single-UID user namespace Linux reports the overflow UID for
// system directories, including /home and /tmp. Only allow that UID for
// ancestors, with the same write restrictions as the system root.
inline bool trustedDirectoryOwner(uid_t uid)
{
    struct stat root {};
    // procfs, unlike a sandbox's own root mount, belongs to the host.
    return uid == ::geteuid() || uid == 0 || (uid == 65534 && ::stat("/proc", &root) == 0 && uid == root.st_uid);
}

// Pin each directory before descending. Never resolve a symlink or ".." while
// opening trusted configuration, state or a discovered profile.
inline int openDirectoryChain(QString const& path, bool checkOwner = false)
{
    if (!path.startsWith('/') || path.contains(QChar::Null))
        return -1;
    int fd = ::open("/", O_DIRECTORY | O_CLOEXEC | O_PATH);
    for (auto const& part : path.split('/', Qt::SkipEmptyParts)) {
        if (fd < 0)
            return -1;
        int next = ::openat(fd, QFile::encodeName(part).constData(), O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_PATH);
        int const error = errno;
        ::close(fd);
        if (next < 0) {
            errno = error;
            return -1;
        }
        struct stat st {};
        if (part == ".." || (checkOwner && (::fstat(next, &st) != 0
                || !trustedDirectoryOwner(st.st_uid)
                || ((st.st_mode & 0022) && !(st.st_mode & S_ISVTX))))) {
            ::close(next);
            errno = EACCES;
            return -1;
        }
        fd = next;
    }
    return fd;
}

inline int openStrictRead(QString const& path, bool checkOwner = false)
{
    if (path.contains(QChar::Null) || path.split('/').contains("..")) {
        errno = EINVAL;
        return -1;
    }
    QFileInfo const file(path);
    int const dir = openDirectoryChain(file.absolutePath(), checkOwner);
    if (dir < 0)
        return -1;
    int const fd = ::openat(dir, QFile::encodeName(file.fileName()).constData(),
        O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW | O_NOCTTY);
    int const error = errno;
    ::close(dir);
    errno = error;
    return fd;
}

}
