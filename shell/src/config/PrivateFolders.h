#pragma once

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>
#include <QStringList>

#include <cerrno>
#include <sys/stat.h>

namespace Ravel {

// RAV-194: a brand-new account may have no ~/.config, ~/.local or ~/.cache yet, and an XDG_*_HOME
// variable may name a folder nobody has made. Every place that saves something uses these two.
//
// Header-only: the config and session code is compiled into many small test programs.

// Makes `path` and every missing folder above it, each open to this user only (0700, as the XDG
// Base Directory rules ask). Folders that already exist keep their permissions. False if one
// can't be made, or if something that isn't a folder is in the way.
inline bool makePrivateFolder(QString const& path)
{
    if (path.trimmed().isEmpty())
        return false;
    QStringList missing;
    QString at = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    for (;;) {
        struct stat st {};
        if (::stat(QFile::encodeName(at).constData(), &st) == 0) {
            if (!S_ISDIR(st.st_mode))
                return false;
            break;
        }
        QString const above = QFileInfo(at).absolutePath();
        if (errno != ENOENT || above == at)
            return false;
        missing.prepend(at);
        at = above;
    }
    for (QString const& folder : missing) {
        QByteArray const native = QFile::encodeName(folder);
        if (::mkdir(native.constData(), 0700) == 0)
            continue;
        // Another program may have made it in the meantime.
        struct stat st {};
        if (errno != EEXIST || ::stat(native.constData(), &st) != 0 || !S_ISDIR(st.st_mode))
            return false;
    }
    return true;
}

// The folders every program shares (~/.config, ~/.local/share, ~/.local/state, ~/.cache, or where the
// XDG variables point). Made once at start, so that Qt or the engine doesn't make them first with
// wider permissions, and a rules file the person adds later is noticed. One that can't be made is
// left to whatever needs it, which says so.
inline void makeMissingBaseFolders()
{
    for (auto const location : { QStandardPaths::GenericConfigLocation, QStandardPaths::GenericDataLocation,
             QStandardPaths::GenericStateLocation, QStandardPaths::GenericCacheLocation })
        makePrivateFolder(QStandardPaths::writableLocation(location));
}

// `folder` itself if it exists, else the nearest folder above it that does: the one the next
// missing folder would be made in. Empty if none can be made there: a file or a broken link (such
// as one into a Nix store path that is gone) is in the way, or a folder above can't be looked into.
//
// QDir::cdUp() can't be used for this walk: it refuses to go up to a folder that doesn't exist, so
// it stops when two levels are missing.
inline QString nearestExistingFolder(QString const& folder)
{
    QString at = QDir::cleanPath(QFileInfo(folder).absoluteFilePath());
    for (;;) {
        QByteArray const native = QFile::encodeName(at);
        struct stat st {};
        if (::lstat(native.constData(), &st) == 0)
            return ::stat(native.constData(), &st) == 0 && S_ISDIR(st.st_mode) ? at : QString();
        QString const above = QFileInfo(at).absolutePath();
        if (errno != ENOENT || above == at)
            return {};
        at = above;
    }
}

}
