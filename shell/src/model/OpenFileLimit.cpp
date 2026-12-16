#include "model/OpenFileLimit.h"

#include <QDir>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace Ravel::OpenFileLimit {

namespace {

QMutex s_reserveMutex;
std::array<int, kReserve> s_reserve { -1, -1, -1 };

quint64 nrOpen()
{
    QFile f(QStringLiteral("/proc/sys/fs/nr_open"));
    if (!f.open(QIODevice::ReadOnly))
        return 1048576;
    bool ok = false;
    quint64 const v = f.readAll().trimmed().toULongLong(&ok);
    return ok && v > 0 ? v : 1048576;
}

}

RaiseResult raiseSoftToHard()
{
    RaiseResult r;
    struct rlimit lim {};
    if (::getrlimit(RLIMIT_NOFILE, &lim) != 0) {
        r.error = errno;
        return r;
    }
    r.softBefore = lim.rlim_cur == RLIM_INFINITY ? 0 : static_cast<quint64>(lim.rlim_cur);
    r.hard = lim.rlim_max == RLIM_INFINITY ? 0 : static_cast<quint64>(lim.rlim_max);
    rlim_t target = lim.rlim_max;
    if (target == RLIM_INFINITY)
        target = static_cast<rlim_t>(nrOpen());
    if (lim.rlim_cur != RLIM_INFINITY && lim.rlim_cur < target) {
        struct rlimit const raised { target, lim.rlim_max };
        if (::setrlimit(RLIMIT_NOFILE, &raised) == 0) {
            r.changed = true;
        } else {
            r.error = errno;
        }
    }
    r.softAfter = softLimit();
    return r;
}

quint64 softLimit()
{
    struct rlimit lim {};
    if (::getrlimit(RLIMIT_NOFILE, &lim) != 0 || lim.rlim_cur == RLIM_INFINITY)
        return 0;
    return static_cast<quint64>(lim.rlim_cur);
}

int openCount()
{
    QDir const dir(QStringLiteral("/proc/self/fd"));
    if (!dir.exists())
        return -1;
    // Minus the descriptor QDir itself holds while listing.
    return static_cast<int>(dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System).size()) - 1;
}

void armReserve()
{
    QMutexLocker lock(&s_reserveMutex);
    for (int& fd : s_reserve) {
        if (fd < 0)
            fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    }
}

bool releaseReserve()
{
    QMutexLocker lock(&s_reserveMutex);
    bool any = false;
    for (int& fd : s_reserve) {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
            any = true;
        }
    }
    return any;
}

int reserveHeld()
{
    QMutexLocker lock(&s_reserveMutex);
    int n = 0;
    for (int fd : s_reserve)
        n += fd >= 0 ? 1 : 0;
    return n;
}

}
