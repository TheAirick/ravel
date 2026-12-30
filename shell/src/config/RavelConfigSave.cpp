#include "config/RavelConfig.h"

#include "config/HostEnvironment.h"
#include "config/PrivateFolders.h"
#include "config/RavelConfigInternal.h"
#include "config/SafeFileRead.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUrl>

#include <cerrno>
#include <functional>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

// Writing changed settings back to config.toml: what waits to be saved, whether the file can be written, and
// opening the files from Settings.

using namespace RavelConfigInternal;

namespace {

bool is_test_binary_name(QString const& appName)
{
    QString const lower = appName.trimmed().toLower();
    return lower.contains(QStringLiteral("test"));
}

bool path_is_under_dir(QString const& path, QString const& baseDir)
{
    if (path.isEmpty() || baseDir.isEmpty())
        return false;
    QString const cleanPath = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    QString cleanBase = QDir::cleanPath(QFileInfo(baseDir).absoluteFilePath());
    if (!cleanBase.endsWith(QLatin1Char('/')))
        cleanBase.append(QLatin1Char('/'));
    return cleanPath.startsWith(cleanBase);
}

}

void RavelConfig::setPersistenceEnabled(bool enabled)
{
    if (enabled) {
        QString const appName = QCoreApplication::instance() ? QCoreApplication::applicationName() : QString();
        if (m_configPath == defaultConfigPath() && is_test_binary_name(appName)) {
            std::cerr << "ravel-shell: refusing to enable config persistence against default user config in test binary '"
                      << appName.toStdString() << "'\n";
            m_persistenceEnabled = false;
            refreshPersistenceStateFromDisk();
            return;
        }
        if (qEnvironmentVariable("RAVEL_TEST_SANDBOX") == QStringLiteral("1")) {
            QString tmpBase = QString::fromLocal8Bit(qgetenv("TMPDIR")).trimmed();
            if (tmpBase.isEmpty())
                tmpBase = QDir::tempPath();
            if (!path_is_under_dir(m_configPath, tmpBase) && !path_is_under_dir(m_configPath, QDir::tempPath())) {
                std::cerr << "ravel-shell: refusing to enable config persistence outside temp sandbox ('"
                          << m_configPath.toStdString() << "')\n";
                m_persistenceEnabled = false;
                refreshPersistenceStateFromDisk();
                return;
            }
        }
    }

    if (m_persistenceEnabled == enabled)
        return;
    m_persistenceEnabled = enabled;
    refreshPersistenceStateFromDisk();
}

void RavelConfig::setSaveState(QString const& state, QString const& message, bool readOnly)
{
    if (m_saveState == state && m_saveStateMessage == message && m_readOnlyConfig == readOnly)
        return;
    m_saveState = state;
    m_saveStateMessage = message;
    m_readOnlyConfig = readOnly;
    emit persistenceStateChanged();
}

RavelConfig::TargetProbeResult RavelConfig::probeWriteTarget() const
{
    TargetProbeResult result;
    if (m_configPath.isEmpty()) {
        result.status = TargetProbeStatus::BlockedNoPath;
        result.message = QStringLiteral("No config file path is configured.");
        return result;
    }

    QByteArray const encodedPath = QFile::encodeName(m_configPath);
    struct stat lst {};
    if (::lstat(encodedPath.constData(), &lst) != 0) {
        if (errno == ENOENT) {
            // No file yet: it can be made if the nearest folder that exists lets us make things in it.
            QString const folder = nearestExistingFolder(QFileInfo(m_configPath).absolutePath());
            if (folder.isEmpty() || ::access(QFile::encodeName(folder).constData(), W_OK | X_OK) != 0) {
                result.status = TargetProbeStatus::ReadOnlyFile;
                result.message = QStringLiteral("Your config directory is read-only. Changes last until you quit.");
                return result;
            }
            result.status = TargetProbeStatus::WritableCreate;
            result.targetPath = m_configPath;
            return result;
        }
        result.status = TargetProbeStatus::BlockedNotRegular;
        result.message = QStringLiteral("Unable to inspect config.toml.");
        return result;
    }

    if (S_ISLNK(lst.st_mode)) {
        QFileInfo const linkInfo(m_configPath);
        QString const canonical = linkInfo.canonicalFilePath();
        if (canonical.isEmpty()) {
            result.status = TargetProbeStatus::ReadOnlySymlink;
            result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
            return result;
        }
        QByteArray const encodedTarget = QFile::encodeName(canonical);
        struct stat tst {};
        if (::stat(encodedTarget.constData(), &tst) != 0) {
            result.status = TargetProbeStatus::ReadOnlySymlink;
            result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
            return result;
        }
        if (!S_ISREG(tst.st_mode)) {
            result.status = TargetProbeStatus::BlockedNotRegular;
            result.message = QStringLiteral("config.toml target is not a regular file.");
            return result;
        }
        if (tst.st_size > kMaxConfigFileBytes) {
            result.status = TargetProbeStatus::BlockedTooLarge;
            result.message = QStringLiteral("config.toml exceeds 1 MiB.");
            return result;
        }
        QString const targetDir = QFileInfo(canonical).absolutePath();
        if (::access(encodedTarget.constData(), W_OK) == 0
            && ::access(QFile::encodeName(targetDir).constData(), W_OK) == 0) {
            result.status = TargetProbeStatus::WritableExisting;
            result.targetPath = canonical;
            return result;
        }
        result.status = TargetProbeStatus::ReadOnlySymlink;
        result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
        return result;
    }

    if (!S_ISREG(lst.st_mode)) {
        result.status = TargetProbeStatus::BlockedNotRegular;
        result.message = QStringLiteral("config.toml is not a regular file.");
        return result;
    }

    if (lst.st_size > kMaxConfigFileBytes) {
        result.status = TargetProbeStatus::BlockedTooLarge;
        result.message = QStringLiteral("config.toml exceeds 1 MiB.");
        return result;
    }

    QString const parentDir = QFileInfo(m_configPath).absolutePath();
    if (::access(encodedPath.constData(), W_OK) != 0
        || ::access(QFile::encodeName(parentDir).constData(), W_OK) != 0) {
        result.status = TargetProbeStatus::ReadOnlyFile;
        result.message = QStringLiteral("Your config.toml is read-only (managed by another tool).");
        return result;
    }

    result.status = TargetProbeStatus::WritableExisting;
    result.targetPath = m_configPath;
    return result;
}

void RavelConfig::refreshPersistenceStateFromDisk()
{
    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }
    if (!m_persistenceEnabled) {
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }

    TargetProbeResult const probe = probeWriteTarget();
    switch (probe.status) {
    case TargetProbeStatus::WritableExisting:
    case TargetProbeStatus::WritableCreate:
        if (!m_pendingEdits.isEmpty())
            setSaveState(QStringLiteral("pending"), {}, false);
        else if (m_saveState != QStringLiteral("saved"))
            setSaveState(QStringLiteral("idle"), {}, false);
        else
            m_readOnlyConfig = false;
        break;
    case TargetProbeStatus::ReadOnlySymlink:
    case TargetProbeStatus::ReadOnlyFile:
        setSaveState(QStringLiteral("session-only"), probe.message, true);
        break;
    case TargetProbeStatus::BlockedNotRegular:
    case TargetProbeStatus::BlockedTooLarge:
    case TargetProbeStatus::BlockedNoPath:
        setSaveState(QStringLiteral("blocked"), probe.message, false);
        break;
    }
}

void RavelConfig::commitSetting(
    QString const& section,
    QString const& key,
    ConfigTomlValue const& value,
    std::function<void(ConfigState&)> const& mutate)
{
    bool const prevDark = m_state.darkMode;
    mutate(m_state);
    if (m_persistenceEnabled && !m_configPath.isEmpty())
        approveSetting(m_state, section, key);
    recomputeDerivedState(m_state);
    ++m_automationRevision;

    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();

    if (m_persistenceEnabled) {
        m_pendingEdits.insert({ section, key }, value);
    } else {
        m_sessionOverrides.insert({ section, key }, value);
        m_pendingEdits.remove({ section, key });
    }
    scheduleSettingsSave();
}

void RavelConfig::commitRemovals(QList<ConfigEditKey> const& keys)
{
    if (m_persistenceEnabled && !m_configPath.isEmpty()
        && std::any_of(keys.cbegin(), keys.cend(), [](auto const& key) {
            return key.first == "automation" || key.first.startsWith("automation.spaces.");
        }))
        approveSetting(m_state, "automation", {});
    auto& target = m_persistenceEnabled ? m_pendingEdits : m_sessionOverrides;
    for (auto const& key : keys)
        target.insert(key, ConfigTomlValue::remove());
    scheduleSettingsSave();
}

void RavelConfig::scheduleSettingsSave()
{
    m_savedResetTimer.stop();
    if (!m_persistenceEnabled) {
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }

    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }

    setSaveState(QStringLiteral("pending"), {}, m_readOnlyConfig);
    m_saveTimer.start();
    if (!m_saveMaxWaitTimer.isActive())
        m_saveMaxWaitTimer.start();
}

void RavelConfig::flushPendingWrites()
{
    m_saveTimer.stop();
    m_saveMaxWaitTimer.stop();

    if (m_pendingEdits.isEmpty())
        return;

    if (!m_persistenceEnabled) {
        for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
            m_sessionOverrides.insert(it.key(), it.value());
        m_pendingEdits.clear();
        setSaveState(QStringLiteral("session-only"), QStringLiteral("Saving is off for this session."), false);
        return;
    }

    if (!m_lastConfigFileValid) {
        setSaveState(QStringLiteral("blocked"), m_lastConfigError, false);
        return;
    }

    TargetProbeResult const probe = probeWriteTarget();
    if (probe.status == TargetProbeStatus::ReadOnlySymlink || probe.status == TargetProbeStatus::ReadOnlyFile) {
        for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
            m_sessionOverrides.insert(it.key(), it.value());
        m_pendingEdits.clear();
        setSaveState(QStringLiteral("session-only"), probe.message, true);
        return;
    }
    if (probe.status == TargetProbeStatus::BlockedNotRegular
        || probe.status == TargetProbeStatus::BlockedTooLarge
        || probe.status == TargetProbeStatus::BlockedNoPath) {
        setSaveState(QStringLiteral("blocked"), probe.message, false);
        return;
    }

    QString diskText;
    QFileDevice::Permissions existingPerms = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    bool const creatingNewFile = (probe.status == TargetProbeStatus::WritableCreate);

    if (creatingNewFile) {
        QFileInfo const fi(probe.targetPath);
        QString const dirPath = fi.absolutePath();
        bool const dirExistedBefore = QDir(dirPath).exists();
        if (!dirExistedBefore) {
            if (!makePrivateFolder(dirPath)) {
                setSaveState(QStringLiteral("error"), QStringLiteral("Unable to create config directory."), false);
                return;
            }
            ::chmod(QFile::encodeName(dirPath).constData(), 0700);
        }
        diskText = ConfigTomlEditor::defaultFileHeader();
    } else {
        existingPerms = QFile::permissions(probe.targetPath);
        ReadFileResult const fresh = readRegularFileUtf8(probe.targetPath, kMaxConfigFileBytes);
        if (fresh.status == ReadFileStatus::NotRegularFile || fresh.status == ReadFileStatus::TooLarge) {
            setSaveState(QStringLiteral("blocked"), fresh.error, false);
            return;
        }
        if (fresh.status != ReadFileStatus::Ok) {
            setSaveState(QStringLiteral("error"), fresh.error, false);
            return;
        }
        diskText = fresh.content;
    }

    bool editable = true;
    QString const newText = ConfigTomlEditor::apply(diskText, m_pendingEdits, &editable);
    if (!editable) {
        // The file changed on disk into something that isn't valid TOML since the last reload.
        setSaveState(QStringLiteral("blocked"), QStringLiteral("config.toml has a syntax error; fix it before saving."), false);
        return;
    }
    if (!creatingNewFile && newText == diskText) {
        m_pendingEdits.clear();
        setSaveState(QStringLiteral("saved"), {}, false);
        m_savedResetTimer.start();
        emit configSaved();
        return;
    }

    ConfigState validationScratch;
    QString validationErr;
    if (!applyConfigToml(validationScratch, newText, validationErr)) {
        std::cerr << "ravel-shell: refusing to write invalid config (" << validationErr.toStdString() << ")\n";
        setSaveState(QStringLiteral("error"), validationErr, false);
        return;
    }

    QByteArray const newBytes = newText.toUtf8();
    QSaveFile saveFile(probe.targetPath);
    saveFile.setDirectWriteFallback(false);
    if (!saveFile.open(QIODevice::WriteOnly)) {
        setSaveState(QStringLiteral("error"), saveFile.errorString(), false);
        return;
    }
    if (saveFile.write(newBytes) != newBytes.size()) {
        saveFile.cancelWriting();
        setSaveState(QStringLiteral("error"), saveFile.errorString(), false);
        return;
    }
    saveFile.setPermissions(
        creatingNewFile ? (QFileDevice::ReadOwner | QFileDevice::WriteOwner) : existingPerms);
    if (!saveFile.commit()) {
        setSaveState(QStringLiteral("error"), saveFile.errorString(), false);
        return;
    }

    if (creatingNewFile) {
        ::chmod(QFile::encodeName(probe.targetPath).constData(), 0600);
    } else {
        QFile::setPermissions(probe.targetPath, existingPerms);
    }

    m_appliedDigests[m_configPath] = sha256_bytes(newBytes);
    m_pendingEdits.clear();
    updateFileWatchers();
    setSaveState(QStringLiteral("saved"), {}, false);
    m_savedResetTimer.start();
    emit configSaved();
}

bool RavelConfig::openConfigFile()
{
    if (m_configPath.isEmpty())
        return false;
    if (!QFileInfo::exists(m_configPath)) {
        if (!m_persistenceEnabled)
            return false;
        QString const dirPath = QFileInfo(m_configPath).absolutePath();
        bool const dirExisted = QDir(dirPath).exists();
        if (!dirExisted) {
            if (!makePrivateFolder(dirPath))
                return false;
            ::chmod(QFile::encodeName(dirPath).constData(), 0700);
        }
        QByteArray const headerBytes = ConfigTomlEditor::defaultFileHeader().toUtf8();
        QSaveFile sf(m_configPath);
        sf.setDirectWriteFallback(false);
        if (!sf.open(QIODevice::WriteOnly) || sf.write(headerBytes) != headerBytes.size()) {
            sf.cancelWriting();
            return false;
        }
        sf.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (!sf.commit())
            return false;
        ::chmod(QFile::encodeName(m_configPath).constData(), 0600);
        m_appliedDigests[m_configPath] = sha256_bytes(headerBytes);
        updateFileWatchers();
    }
    if (m_desktopOpenSuppressed) {
        ++m_desktopOpenRequests;
        m_lastDesktopOpenTarget = m_configPath;
        return true;
    }
    return HostEnvironment::openUrl(QUrl::fromLocalFile(m_configPath));
}

bool RavelConfig::openConfigFolder()
{
    if (m_configPath.isEmpty())
        return false;
    QString const dirPath = QFileInfo(m_configPath).absolutePath();
    if (!QDir(dirPath).exists())
        return false;
    if (m_desktopOpenSuppressed) {
        ++m_desktopOpenRequests;
        m_lastDesktopOpenTarget = dirPath;
        return true;
    }
    return HostEnvironment::openUrl(QUrl::fromLocalFile(dirPath));
}

bool RavelConfig::openThemeFile()
{
    if (m_resolvedThemeFilePath.isEmpty() || !QFileInfo::exists(m_resolvedThemeFilePath))
        return false;
    if (m_desktopOpenSuppressed) {
        ++m_desktopOpenRequests;
        m_lastDesktopOpenTarget = m_resolvedThemeFilePath;
        return true;
    }
    return HostEnvironment::openUrl(QUrl::fromLocalFile(m_resolvedThemeFilePath));
}

QString RavelConfig::pendingTomlSnippet() const
{
    ConfigEditMap combined = m_sessionOverrides;
    for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
        combined.insert(it.key(), it.value());
    return ConfigTomlEditor::apply(QString(), combined);
}

}
