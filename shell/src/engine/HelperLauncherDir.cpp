#include "engine/HelperLauncherDir.h"
#include "config/PrivateFolders.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

// The helpers that live in a tab's scope; everything else keeps running the real binary directly.
constexpr char const* kLaunchedHelpers[] = { "ladybird-render", "ladybird-media", "ladybird-video" };

// What this shell puts in helpers-<pid>/ besides the prefix's symlinks.
constexpr char const* kOwnEntries[] = { "libexec", "real-libexec", "real-path", "go", "lock", "wait-for-placement" };

QString s_dir; // the directory this shell made, "" if none
int s_lockFd = -1; // flock held on helpers-<pid>/lock while this shell runs
std::vector<int> s_pinnedFds; // O_PATH fds of the real launched helpers, kept for the shell's lifetime

QByteArray enc(QString const& path)
{
    return QFile::encodeName(path);
}

QString runtimeBase()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/ravel");
}

// A directory of ours: a real directory (not a symlink to one), owned by this user.
bool isOwnDir(QString const& path)
{
    struct stat st {};
    return ::lstat(enc(path).constData(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::getuid();
}

// Unlinks the symlinks and regular files directly in `dir` (never anything they point to), then the
// directory. A `dir` that is itself a symlink (or a file) is only unlinked.
void removeFlatDir(QString const& dir)
{
    struct stat st {};
    if (::lstat(enc(dir).constData(), &st) != 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        if (S_ISLNK(st.st_mode) || S_ISREG(st.st_mode))
            ::unlink(enc(dir).constData());
        return;
    }
    QDir const d(dir);
    for (QString const& name : d.entryList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        QByteArray const p = enc(d.filePath(name));
        struct stat est {};
        if (::lstat(p.constData(), &est) == 0 && (S_ISLNK(est.st_mode) || S_ISREG(est.st_mode)))
            ::unlink(p.constData());
    }
    ::rmdir(enc(dir).constData());
}

// Removes a directory made by prepareHelperLauncherDir: its symlinks, its own small files and
// subdirectories, never anything they point to.
void removeLinkTree(QString const& dir)
{
    if (!isOwnDir(dir))
        return;
    for (char const* sub : { "libexec", "real-libexec", "go" })
        removeFlatDir(dir + QLatin1Char('/') + QLatin1String(sub));
    removeFlatDir(dir);
}

// Whether the shell that made helpers-<pid> is gone. Shells hold an flock on its lock file for as
// long as they run (that works across PID namespaces); a directory without one is judged by its pid.
bool shellIsGone(QString const& dir, qint64 pid)
{
    int const fd = ::open(enc(dir + QStringLiteral("/lock")).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        bool const gone = ::flock(fd, LOCK_EX | LOCK_NB) == 0;
        ::close(fd); // also drops the lock we may just have taken
        return gone;
    }
    return !(::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM);
}

void removeDirsOfGoneShells(QString const& base)
{
    QDir const b(base);
    for (QString const& name : b.entryList({ QStringLiteral("helpers-*") }, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        bool ok = false;
        qint64 const pid = name.mid(8).toLongLong(&ok);
        if (!ok || pid <= 1 || pid == ::getpid())
            continue;
        QString const dir = b.absoluteFilePath(name);
        if (isOwnDir(dir) && shellIsGone(dir, pid))
            removeLinkTree(dir);
    }
}

bool link(QString const& target, QString const& at)
{
    return ::symlink(enc(target).constData(), enc(at).constData()) == 0;
}

bool isLaunchedHelper(QString const& name)
{
    for (char const* n : kLaunchedHelpers) {
        if (name == QLatin1String(n))
            return true;
    }
    return false;
}

void closeOwnFds()
{
    if (s_lockFd >= 0) {
        ::close(s_lockFd);
        s_lockFd = -1;
    }
    for (int fd : s_pinnedFds)
        ::close(fd);
    s_pinnedFds.clear();
}

} // namespace

QString helperLauncherPath()
{
    QString const appDir = QCoreApplication::applicationDirPath();
    for (QString const& candidate : { appDir + QStringLiteral("/ravel-helper-launcher"),
             QDir::cleanPath(appDir + QStringLiteral("/../lib/ravel/ravel-helper-launcher")),
             QDir::cleanPath(appDir + QStringLiteral("/../lib64/ravel/ravel-helper-launcher")) }) {
        QFileInfo const fi(candidate);
        if (fi.isFile() && fi.isExecutable())
            return fi.absoluteFilePath();
    }
    return {};
}

QString prepareHelperLauncherDir(QString const& realLibexec, QString const& runtimeBaseOverride, QString const& launcherOverride)
{
    if (qEnvironmentVariableIsSet("RAVEL_NO_HELPER_LAUNCHER") || !s_dir.isEmpty())
        return realLibexec;
    QString const launcher = launcherOverride.isEmpty() ? helperLauncherPath() : launcherOverride;
    QDir const real(realLibexec);
    QString const base = runtimeBaseOverride.isEmpty() ? runtimeBase() : runtimeBaseOverride;
    // Ladybird finds its resources from the prefix above libexec, so only that layout can be mirrored.
    if (launcher.isEmpty() || base.isEmpty() || real.dirName() != QStringLiteral("libexec") || !real.exists())
        return realLibexec;
    QDir prefix(real);
    prefix.cdUp();

    if (!makePrivateFolder(base) || !isOwnDir(base) || ::fchmodat(AT_FDCWD, enc(base).constData(), 0700, AT_SYMLINK_NOFOLLOW) != 0)
        return realLibexec;
    removeDirsOfGoneShells(base);

    QString const dir = base + QStringLiteral("/helpers-%1").arg(::getpid());
    removeLinkTree(dir);
    QString const libexec = dir + QStringLiteral("/libexec");
    QString const realLinks = dir + QStringLiteral("/real-libexec");
    QString const goDir = dir + QStringLiteral("/go");
    auto fail = [&]() {
        removeLinkTree(dir);
        closeOwnFds();
        return realLibexec;
    };
    if (::mkdir(enc(dir).constData(), 0700) != 0)
        return realLibexec;
    for (QString const& sub : { libexec, realLinks, goDir }) {
        if (::mkdir(enc(sub).constData(), 0700) != 0)
            return fail();
    }
    s_lockFd = ::open(enc(dir + QStringLiteral("/lock")).constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (s_lockFd < 0 || ::flock(s_lockFd, LOCK_EX | LOCK_NB) != 0)
        return fail();

    bool ok = true;
    for (QFileInfo const& fi : prefix.entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        QString const n = fi.fileName();
        bool own = false;
        for (char const* e : kOwnEntries)
            own = own || n == QLatin1String(e);
        if (!own)
            ok = ok && link(fi.absoluteFilePath(), dir + QLatin1Char('/') + n);
    }
    int launched = 0;
    for (QFileInfo const& fi : real.entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        QString const n = fi.fileName();
        if (!isLaunchedHelper(n)) {
            ok = ok && link(fi.absoluteFilePath(), libexec + QLatin1Char('/') + n);
            continue;
        }
        ++launched;
        ok = ok && link(launcher, libexec + QLatin1Char('/') + n);
        // Pin the real helper as Ladybird pins the ones it runs itself: an in-place upgrade (a distro
        // package, a tarball) replaces the file, and new tabs must still get the helper this shell
        // was started with, not a newer one that speaks another IPC version. The launcher runs it
        // through /proc/<shell pid>/fd/<n>, which is the opened file whatever happens to its path.
        int const fd = ::open(enc(fi.absoluteFilePath()).constData(), O_PATH | O_CLOEXEC);
        if (fd >= 0) {
            s_pinnedFds.push_back(fd);
            ok = ok && link(QStringLiteral("/proc/%1/fd/%2").arg(::getpid()).arg(fd), realLinks + QLatin1Char('/') + n);
        } else {
            ok = ok && link(fi.absoluteFilePath(), realLinks + QLatin1Char('/') + n);
        }
    }
    // Only for a launcher that cannot use the pinned file (it says so): the real directory by path.
    ok = ok && link(real.absolutePath(), dir + QStringLiteral("/real-path"));
    if (!ok || launched == 0)
        return fail();
    s_dir = dir;
    static bool registered = false;
    if (!registered) {
        registered = true;
        std::atexit(removeHelperLauncherDir);
    }
    return libexec;
}

bool helperLauncherActive()
{
    return !s_dir.isEmpty();
}

QString helperLauncherDir()
{
    return s_dir;
}

void setHelperLauncherWaits(bool wait)
{
    if (s_dir.isEmpty())
        return;
    QByteArray const marker = enc(s_dir + QStringLiteral("/wait-for-placement"));
    if (wait) {
        int const fd = ::open(marker.constData(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0)
            ::close(fd);
    } else {
        ::unlink(marker.constData());
    }
}

void releaseHelperLauncher(pid_t pid)
{
    if (s_dir.isEmpty() || pid <= 1)
        return;
    QString const path = s_dir + QStringLiteral("/go/%1").arg(pid);
    int const fd = ::open(enc(path).constData(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return;
    ::close(fd);
    // The launcher looks for it within a few hundred microseconds; a pid can come back much later.
    if (QCoreApplication::instance()) {
        QString const dir = s_dir;
        QTimer::singleShot(10000, QCoreApplication::instance(), [dir, path]() {
            if (s_dir == dir)
                ::unlink(enc(path).constData());
        });
    }
}

void removeHelperLauncherDir()
{
    if (s_dir.isEmpty())
        return;
    removeLinkTree(s_dir);
    s_dir.clear();
    closeOwnFds();
}

}
