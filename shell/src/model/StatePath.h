#pragma once

#include <QDir>
#include <QStandardPaths>

namespace Ravel {

inline QString stateFilePath(QString const& relativePath)
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (stateHome.isEmpty())
        stateHome = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation).trimmed();
    if (stateHome.isEmpty())
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(stateHome).filePath(relativePath);
}

} // namespace Ravel
