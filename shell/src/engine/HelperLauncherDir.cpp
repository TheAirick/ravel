#include "engine/HelperLauncherDir.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <cerrno>
#include <cstdlib>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

// The helpers that live in a tab's scope; everything else keeps running the real binary directly.
constexpr char const* kLaunchedHelpers[] = { "ladybird-render", "ladybird-media", "ladybird-video" };

QString s_dir; // the directory this shell made, "" if none

QString runtimeBase()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (base.isEmpty())
        return {};
    return base + QStringLiteral("/ravel");
}

// Removes a directory made by prepareHelperLauncherDir: its symlinks and its libexec, never anything
// they point to.
void removeLinkTree(QString const& dir)
{
    QDir const top(dir);
    if (!top.exists())
        return;
    QDir const libexec(dir + QStringLiteral("/libexec"));
    for (QFileInfo const& fi : libexec.entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        if (fi.isSymLink())
            ::unlink(QFile::encodeName(fi.absoluteFilePath()).constData());
    }
    ::rmdir(QFile::encodeName(libexec.absolutePath()).constData());
    ::unlink(QFile::encodeName(dir + QStringLiteral("/wait-for-placement")).constData());
    for (QFileInfo const& fi : top.entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        if (fi.isSymLink())
            ::unlink(QFile::encodeName(fi.absoluteFilePath()).constData());
    }
    ::rmdir(QFile::encodeName(dir).constData());
}

void removeDirsOfGoneShells(QString const& base)
{
    QDir const b(base);
    for (QString const& name : b.entryList({ QStringLiteral("helpers-*") }, QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool ok = false;
        qint64 const pid = name.mid(8).toLongLong(&ok);
        if (!ok || pid <= 1 || pid == ::getpid())
            continue;
        if (::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM)
            continue; // that shell (or a process with its number) is still running
        removeLinkTree(b.absoluteFilePath(name));
    }
}

bool link(QString const& target, QString const& at)
{
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(at).constData()) == 0;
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

QString prepareHelperLauncherDir(QString const& realLibexec, QString const& runtimeBaseOverride)
{
    if (qEnvironmentVariableIsSet("RAVEL_NO_HELPER_LAUNCHER"))
        return realLibexec;
    QString const launcher = helperLauncherPath();
    QDir const real(realLibexec);
    QString const base = runtimeBaseOverride.isEmpty() ? runtimeBase() : runtimeBaseOverride;
    // Ladybird finds its resources from the prefix above libexec, so only that layout can be mirrored.
    if (launcher.isEmpty() || base.isEmpty() || real.dirName() != QStringLiteral("libexec") || !real.exists())
        return realLibexec;
    QDir prefix(real);
    prefix.cdUp();

    if (!QDir().mkpath(base))
        return realLibexec;
    ::chmod(QFile::encodeName(base).constData(), 0700);
    removeDirsOfGoneShells(base);

    QString const dir = base + QStringLiteral("/helpers-%1").arg(::getpid());
    removeLinkTree(dir);
    QString const libexec = dir + QStringLiteral("/libexec");
    if (::mkdir(QFile::encodeName(dir).constData(), 0700) != 0 || ::mkdir(QFile::encodeName(libexec).constData(), 0700) != 0) {
        removeLinkTree(dir);
        return realLibexec;
    }
    bool ok = true;
    for (QFileInfo const& fi : prefix.entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        QString const n = fi.fileName();
        if (n != QStringLiteral("libexec") && n != QStringLiteral("real-libexec") && n != QStringLiteral("wait-for-placement"))
            ok = ok && link(fi.absoluteFilePath(), dir + QLatin1Char('/') + fi.fileName());
    }
    int launched = 0;
    for (QFileInfo const& fi : real.entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        bool viaLauncher = false;
        for (char const* name : kLaunchedHelpers)
            viaLauncher = viaLauncher || fi.fileName() == QLatin1String(name);
        launched += viaLauncher ? 1 : 0;
        ok = ok && link(viaLauncher ? launcher : fi.absoluteFilePath(), libexec + QLatin1Char('/') + fi.fileName());
    }
    ok = ok && link(real.absolutePath(), dir + QStringLiteral("/real-libexec"));
    if (!ok || launched == 0) {
        removeLinkTree(dir);
        return realLibexec;
    }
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

void setHelperLauncherWaits(bool wait)
{
    if (s_dir.isEmpty())
        return;
    QByteArray const marker = QFile::encodeName(s_dir + QStringLiteral("/wait-for-placement"));
    if (wait) {
        int const fd = ::open(marker.constData(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0)
            ::close(fd);
    } else {
        ::unlink(marker.constData());
    }
}

void removeHelperLauncherDir()
{
    if (s_dir.isEmpty())
        return;
    removeLinkTree(s_dir);
    s_dir.clear();
}

}
