#include "model/SessionStore.h"
#include "model/OpenFileLimit.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>

namespace Ravel {

QString SessionStore::defaultSessionPath()
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (stateHome.isEmpty())
        stateHome = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation).trimmed();
    if (stateHome.isEmpty())
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(stateHome).filePath(QStringLiteral("ravel/session.json"));
}

bool SessionStore::isSessionDisabledByEnvironment()
{
    if (!qEnvironmentVariableIsSet("RAVEL_NO_SESSION"))
        return false;
    QString const raw = qEnvironmentVariable("RAVEL_NO_SESSION").trimmed().toLower();
    return !raw.isEmpty() && raw != QStringLiteral("0") && raw != QStringLiteral("false");
}

bool SessionStore::saveJsonToFile(QString const& filePath, QJsonObject const& root, QString* errorOut)
{
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("empty session path");
        return false;
    }

    QFileInfo const info(filePath);
    QString const dirPath = info.absolutePath();
    QDir dir;
    if (!dir.mkpath(dirPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to create state directory: %1").arg(dirPath);
        return false;
    }

    // Best-effort 0700 owner-only permissions on the Ravel state directory.
    QFile::setPermissions(
        dirPath,
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    // RAV-56: out of file descriptors (EMFILE), the save uses the few held back for it, then
    // holds them back again (if it can) when it is done, saved or not.
    struct RearmReserve {
        ~RearmReserve() { OpenFileLimit::armReserve(); }
    } const rearm;
    QSaveFile file(filePath);
    file.setDirectWriteFallback(false);
    bool opened = file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (!opened && OpenFileLimit::releaseReserve())
        opened = file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (!opened) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to open temp session file: %1").arg(file.errorString());
        return false;
    }

    QByteArray const payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        if (errorOut)
            *errorOut = QStringLiteral("failed to write session payload: %1").arg(file.errorString());
        return false;
    }

    if (!file.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to atomically commit session file: %1").arg(file.errorString());
        return false;
    }

    // Restrict saved session file (which contains browsing URLs) to owner read/write (0600).
    QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

bool SessionStore::loadJsonFromFile(QString const& filePath, QJsonObject& outRoot, QString* errorOut)
{
    outRoot = {};
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("empty session path");
        return false;
    }

    QFile file(filePath);
    if (!file.exists()) {
        if (errorOut)
            errorOut->clear();
        return false;
    }

    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("failed to open session file: %1").arg(file.errorString());
        return false;
    }

    QByteArray const bytes = file.readAll();
    if (bytes.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("session file is empty");
        return false;
    }

    QJsonParseError parseError {};
    QJsonDocument const doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = QStringLiteral("invalid JSON in session file (%1)")
                            .arg(parseError.error != QJsonParseError::NoError
                                    ? parseError.errorString()
                                    : QStringLiteral("root is not an object"));
        }
        return false;
    }

    QJsonObject const obj = doc.object();
    int const version = obj.value(QStringLiteral("version")).toInt(-1);
    if (version != kSchemaVersion) {
        if (errorOut)
            *errorOut = QStringLiteral("unsupported session schema version: %1").arg(version);
        return false;
    }

    outRoot = obj;
    return true;
}

bool SessionStore::backupSessionFile(QString const& filePath, QString* backupPathOut)
{
    if (filePath.trimmed().isEmpty() || !QFile::exists(filePath))
        return false;

    QString const bakPath = filePath + QStringLiteral(".bak");
    if (QFile::exists(bakPath))
        QFile::remove(bakPath);

    bool ok = QFile::rename(filePath, bakPath);
    if (!ok) {
        ok = QFile::copy(filePath, bakPath);
        if (ok)
            QFile::remove(filePath);
    }
    if (ok) {
        QFile::setPermissions(bakPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (backupPathOut)
            *backupPathOut = bakPath;
    }
    return ok;
}

}
