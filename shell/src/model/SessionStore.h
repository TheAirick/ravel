#pragma once

#include <QJsonObject>
#include <QString>

namespace Ravel {

// Atomic XDG session persistence helper (~/.local/state/ravel/session.json).
// Never touches disk unless explicitly invoked by the caller; all writes use
// QSaveFile (temp file + atomic rename) inside a 0700 state directory so a crash
// or SIGTERM can never leave a partially written or corrupted session file.
class SessionStore {
public:
    static constexpr int kSchemaVersion = 1;

    static QString defaultSessionPath();
    static bool isSessionDisabledByEnvironment();

    static bool saveJsonToFile(QString const& filePath, QJsonObject const& root, QString* errorOut = nullptr);
    static bool loadJsonFromFile(QString const& filePath, QJsonObject& outRoot, QString* errorOut = nullptr);
    static bool backupSessionFile(QString const& filePath, QString* backupPathOut = nullptr);
};

}
