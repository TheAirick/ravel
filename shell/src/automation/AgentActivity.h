#pragma once

#include "config/PrivateFolders.h"
#include "AuthReadPolicy.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUrl>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

// Only identifiers and sizes. Never persist page text, paths, queries or arguments.
inline void recordAgentActivity(QString const& action, int tab, QString const& space,
    QString const& host, qsizetype length, bool succeeded)
{
    auto const directory = QStandardPaths::writableLocation(QStandardPaths::StateLocation);
    if (!makePrivateFolder(directory))
        return;
    auto const path = directory + QStringLiteral("/agent-activity.jsonl");
    QByteArray previous;
    int const fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd >= 0) {
        QFile input;
        struct stat st {};
        if (::fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1
            || !input.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return;
        }
        if (input.size() <= 512 * 1024)
            previous = input.read(512 * 1024);
    } else if (errno != ENOENT) {
        return;
    }
    auto id = [](QString value) {
        value = AuthReadPolicy::stripControlChars(value.left(128), false);
        for (auto c : std::as_const(value)) {
            if (!c.isLetterOrNumber() && !QStringLiteral("._-").contains(c))
                return QString();
        }
        return value;
    };
    auto const line = QJsonDocument(QJsonObject {
        { "timestamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODate) },
        { "action", id(action) }, { "tab_id", tab }, { "space_id", id(space) },
        { "host", id(QString::fromLatin1(QUrl::toAce(host))) }, { "value_length", qint64(length) },
        { "outcome", succeeded ? "ok" : "refused" }
    }).toJson(QJsonDocument::Compact) + '\n';
    qsizetype skip = previous.count('\n') - 499;
    qsizetype start = 0;
    while (skip-- > 0)
        start = previous.indexOf('\n', start) + 1;
    auto const data = previous.mid(start) + line;
    QSaveFile output(path);
    if (output.open(QIODevice::WriteOnly) && output.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
        && output.write(data) == data.size())
        output.commit();
}

}
