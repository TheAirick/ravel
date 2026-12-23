#include "config/RavelConfig.h"

#include "config/RavelConfigInternal.h"
#include "config/SafeFileRead.h"
#include "config/TomlReader.h"

#include <QDir>
#include <QFileInfo>

#include <iostream>

namespace Ravel {

// When the files are read: at start, when they change on disk, and what stays in force when one is broken.

using namespace RavelConfigInternal;

void RavelConfig::setConfigWarnings(QStringList warnings)
{
    warnings.sort();
    if (warnings == m_configWarnings)
        return;
    m_configWarnings = warnings;
    if (!m_configWarnings.isEmpty()) {
        std::cerr << "ravel-shell: warning: ignoring unknown config entries in "
                  << (m_configPath.isEmpty() ? std::string("config.toml") : m_configPath.toStdString()) << ": "
                  << m_configWarnings.join(QStringLiteral(", ")).toStdString()
                  << " (they may come from a newer Ravel)\n";
    }
    emit persistenceStateChanged();
}

RavelConfig::PrivacySettings RavelConfig::loadPrivacySettingsFromFile(QString const& configPath)
{
    PrivacySettings defaults;
    if (configPath.isEmpty())
        return defaults;
    ReadFileResult const cfgRead = readRegularFileUtf8(configPath, kMaxConfigFileBytes);
    if (cfgRead.status != ReadFileStatus::Ok || !Toml::isValidUtf8(cfgRead.rawBytes) || cfgRead.content.isEmpty())
        return defaults;
    ConfigState parsed;
    QString err;
    if (!applyConfigToml(parsed, cfgRead.content, err))
        return defaults;
    return PrivacySettings {
        parsed.privacyBlockAdsAndTrackers,
        parsed.privacyHideCookiePopups,
        parsed.privacyUpdateListsDaily,
        parsed.privacyAllowedSites,
    };
}

QMap<QString, QByteArray> RavelConfig::computeCurrentFileDigests(bool* allReadableOut) const
{
    QMap<QString, QByteArray> digests;
    bool allReadable = true;

    auto digestPath = [&](QString const& path, qint64 maxBytes) {
        if (path.isEmpty() || digests.contains(path))
            return;
        ReadFileResult const res = readRegularFileUtf8(path, maxBytes);
        if (res.status == ReadFileStatus::Ok) {
            digests.insert(path, sha256_bytes(res.rawBytes));
        } else if (res.status == ReadFileStatus::NotFound) {
            digests.insert(path, QByteArrayLiteral("<missing>"));
        } else {
            allReadable = false;
            digests.insert(path, QByteArrayLiteral("<error>"));
        }
    };

    digestPath(m_configPath, kMaxConfigFileBytes);
    digestPath(m_themePath, kMaxThemeFileBytes);
    for (QString const& inc : m_includedThemePaths)
        digestPath(inc, kMaxThemeFileBytes);

    if (allReadableOut)
        *allReadableOut = allReadable;
    return digests;
}

void RavelConfig::loadFromPaths(QString const& configPath, QString const& themePath, bool watchFiles)
{
    m_reloadDebounceTimer.stop();
    m_saveTimer.stop();
    m_saveMaxWaitTimer.stop();
    m_savedResetTimer.stop();
    m_pendingEdits.clear();
    m_sessionOverrides.clear();
    m_appliedDigests.clear();
    m_configPath = configPath;
    m_themePath = themePath;
    m_resolvedThemeFilePath.clear();
    m_watchFiles = watchFiles;
    m_hasLoadedSuccessfullyOnce = false;
    reloadInternal(/*preservePreviousOnError=*/false, /*allowDigestShortCircuit=*/false);
    emit persistenceStateChanged();
}

bool RavelConfig::loadFromTomlStrings(QString const& configToml, QString const& themeToml)
{
    m_reloadDebounceTimer.stop();
    m_saveTimer.stop();
    m_saveMaxWaitTimer.stop();
    m_savedResetTimer.stop();
    m_pendingEdits.clear();
    m_sessionOverrides.clear();
    m_appliedDigests.clear();
    m_configPath.clear();
    m_themePath.clear();
    m_resolvedThemeFilePath.clear();
    m_includedThemePaths.clear();
    m_watchFiles = false;
    m_hasLoadedSuccessfullyOnce = false;
    updateFileWatchers();

    int const prevWidth = m_state.sidebarWidth;
    bool const prevCollapsed = m_state.sidebarCollapsed;
    bool const prevDark = m_state.darkMode;

    ConfigState candidate;
    m_lastConfigValid = true;
    m_lastConfigFileValid = true;
    m_lastConfigError.clear();
    m_lastThemeError.clear();

    QStringList warnings;
    if (!configToml.isEmpty()) {
        QString err;
        if (!applyConfigToml(candidate, configToml, err, &warnings)) {
            candidate = ConfigState {};
            m_lastConfigValid = false;
            m_lastConfigFileValid = false;
            m_lastConfigError = err;
            warnings.clear();
        }
    }
    setConfigWarnings(warnings);
    if (m_lastConfigValid && !themeToml.isEmpty()) {
        QSet<QString> visited;
        QStringList includes;
        QString themeErr;
        if (!applyThemeToml(candidate, themeToml, QString(), 0, visited, includes, themeErr)) {
            candidate = ConfigState {};
            m_lastConfigValid = false;
            m_lastThemeError = themeErr;
            m_lastConfigError = themeErr;
        }
    }
    recomputeDerivedState(candidate);
    m_state = candidate;
    ++m_automationRevision;
    refreshPersistenceStateFromDisk();

    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
    if (m_state.sidebarWidth != prevWidth)
        emit sidebarWidthChanged();
    if (m_state.sidebarCollapsed != prevCollapsed)
        emit sidebarCollapsedChanged();
    return m_lastConfigValid;
}

void RavelConfig::reload()
{
    reloadInternal(/*preservePreviousOnError=*/m_hasLoadedSuccessfullyOnce, /*allowDigestShortCircuit=*/false);
}

void RavelConfig::reloadInternal(bool preservePreviousOnError, bool allowDigestShortCircuit)
{
    if (allowDigestShortCircuit && m_hasLoadedSuccessfullyOnce && m_lastConfigValid && m_lastConfigFileValid
        && !m_appliedDigests.isEmpty() && m_pendingEdits.isEmpty()) {
        bool allReadable = false;
        QMap<QString, QByteArray> const currentDigests = computeCurrentFileDigests(&allReadable);
        if (allReadable && currentDigests == m_appliedDigests) {
            updateFileWatchers();
            refreshPersistenceStateFromDisk();
            return;
        }
    }

    int const prevWidth = m_state.sidebarWidth;
    bool const prevCollapsed = m_state.sidebarCollapsed;
    bool const prevDark = m_state.darkMode;

    ConfigState candidate;
    QStringList fileWarnings;
    bool valid = true;
    bool configFileValid = true;
    QString failedFileLabel = QStringLiteral("config.toml");
    QString err;

    ConfigEditMap overlay = m_sessionOverrides;
    for (auto it = m_pendingEdits.constBegin(); it != m_pendingEdits.constEnd(); ++it)
        overlay.insert(it.key(), it.value());

    if (!m_configPath.isEmpty()) {
        ReadFileResult const cfgRead = readRegularFileUtf8(m_configPath, kMaxConfigFileBytes);
        if (cfgRead.status == ReadFileStatus::Ok) {
            // Validate raw disk config first so invalid files keep configEditable == false.
            ConfigState rawCheck;
            if (!Toml::isValidUtf8(cfgRead.rawBytes)) {
                // RAV-57 M2: Rust's loader refuses a file that isn't UTF-8; so does the shell.
                valid = false;
                configFileValid = false;
                err = QStringLiteral("config.toml is not valid UTF-8");
            } else if (!cfgRead.content.isEmpty() && !applyConfigToml(rawCheck, cfgRead.content, err)) {
                valid = false;
                configFileValid = false;
            } else {
                QString const candidateText = overlay.isEmpty()
                    ? cfgRead.content
                    : ConfigTomlEditor::apply(cfgRead.content, overlay);
                if (!candidateText.isEmpty() && !applyConfigToml(candidate, candidateText, err, &fileWarnings)) {
                    // Unsaved Settings edits that don't fit this file: the file itself is fine, so
                    // use it as it is (the save then reports the problem) rather than treating
                    // the user's config as broken.
                    std::cerr << "ravel-shell: unsaved settings don't apply to config.toml (" << err.toStdString()
                              << "); using the file as it is\n";
                    candidate = ConfigState {};
                    fileWarnings.clear();
                    err.clear();
                    if (!cfgRead.content.isEmpty())
                        applyConfigToml(candidate, cfgRead.content, err, &fileWarnings);
                }
            }
        } else if (cfgRead.status == ReadFileStatus::NotFound) {
            if (!overlay.isEmpty()) {
                QString const candidateText = ConfigTomlEditor::apply(QString(), overlay);
                if (!candidateText.isEmpty() && !applyConfigToml(candidate, candidateText, err)) {
                    std::cerr << "ravel-shell: unsaved settings don't form a valid config.toml (" << err.toStdString()
                              << "); using defaults\n";
                    candidate = ConfigState {};
                    err.clear();
                }
            }
        } else {
            valid = false;
            configFileValid = false;
            err = cfgRead.error;
        }
    }

    // Load external theme file BEFORE committing candidate so any syntax, validation,
    // FIFO/special-file, or oversized-file error rolls back cleanly with zero half-applied state.
    QSet<QString> visitedThemeFiles;
    QStringList collectedIncludes;
    QString resolvedThemePath;
    if (valid) {
        QString const configBaseDir = m_configPath.isEmpty() ? QString() : QFileInfo(m_configPath).absolutePath();
        if (!candidate.themeInclude.isEmpty()) {
            QString const includePath = expand_include_path(candidate.themeInclude, configBaseDir);
            QFileInfo const incInfo(includePath);
            QString const canonical = incInfo.exists() ? incInfo.canonicalFilePath() : incInfo.absoluteFilePath();
            collectedIncludes.append(includePath);
            resolvedThemePath = includePath;
            if (!canonical.isEmpty() && !visitedThemeFiles.contains(canonical)) {
                visitedThemeFiles.insert(canonical);
                ReadFileResult const incRead = readRegularFileUtf8(includePath, kMaxThemeFileBytes);
                if (incRead.status == ReadFileStatus::Ok) {
                    if (!incRead.content.isEmpty()
                        && !applyThemeToml(
                            candidate,
                            incRead.content,
                            incInfo.absolutePath(),
                            1,
                            visitedThemeFiles,
                            collectedIncludes,
                            err)) {
                        valid = false;
                        failedFileLabel = QStringLiteral("theme.toml");
                    }
                } else if (incRead.status != ReadFileStatus::NotFound) {
                    valid = false;
                    failedFileLabel = QStringLiteral("theme.toml");
                    err = incRead.error;
                }
            }
        } else if (!m_themePath.isEmpty()) {
            QFileInfo const themeInfo(m_themePath);
            QString const canonical = themeInfo.exists() ? themeInfo.canonicalFilePath() : themeInfo.absoluteFilePath();
            if (!canonical.isEmpty())
                visitedThemeFiles.insert(canonical);
            ReadFileResult const themeRead = readRegularFileUtf8(m_themePath, kMaxThemeFileBytes);
            if (themeRead.status == ReadFileStatus::Ok) {
                resolvedThemePath = m_themePath;
                if (!themeRead.content.isEmpty()
                    && !applyThemeToml(
                        candidate,
                        themeRead.content,
                        themeInfo.absolutePath(),
                        0,
                        visitedThemeFiles,
                        collectedIncludes,
                        err)) {
                    valid = false;
                    failedFileLabel = QStringLiteral("theme.toml");
                }
            } else if (themeRead.status != ReadFileStatus::NotFound) {
                valid = false;
                failedFileLabel = QStringLiteral("theme.toml");
                err = themeRead.error;
            }
        }
    }

    if (!valid) {
        m_lastConfigValid = false;
        if (!configFileValid) {
            m_lastConfigFileValid = false;
            m_lastConfigError = err;
            setSaveState(QStringLiteral("blocked"), err, false);
        } else {
            m_lastConfigFileValid = true;
            m_lastConfigError = err;
            m_lastThemeError = err;
            refreshPersistenceStateFromDisk();
        }
        if (preservePreviousOnError) {
            // RAV-57 M1: a config that breaks while Ravel runs keeps the last good *looks* (theme,
            // sidebar, tabs, ...) so the window doesn't jump, but automation fails closed: the
            // agent bridge turns off, exactly as `ravel status` / raveld see a broken file. When
            // only theme.toml broke, config.toml itself read fine, so its automation settings apply.
            bool const prevAutomation = m_state.automationEnabled;
            if (!configFileValid) {
                m_state.automationEnabled = false;
            } else {
                m_state.automationEnabled = candidate.automationEnabled;
                m_state.automationSpaceEnabled = candidate.automationSpaceEnabled;
                m_state.automationDefaultTrust = candidate.automationDefaultTrust;
                m_state.automationAllowAgentAuth = candidate.automationAllowAgentAuth;
                m_state.automationUploadFolders = candidate.automationUploadFolders;
                m_state.automationSpaces = candidate.automationSpaces;
            }
            ++m_automationRevision;
            std::cerr << "ravel-shell: invalid " << failedFileLabel.toStdString()
                      << " (" << err.toStdString() << "); keeping previous settings"
                      << (!configFileValid && prevAutomation ? ", automation is off until it is fixed" : "") << "\n";
            updateFileWatchers();
            emit configChanged();
            emit persistenceStateChanged();
            emit configReloadWarning(!configFileValid && prevAutomation
                    ? QStringLiteral("%1 error \u2014 keeping previous settings; automation is off until it is fixed (%2)")
                          .arg(failedFileLabel, err)
                    : QStringLiteral("%1 error \u2014 keeping previous settings (%2)").arg(failedFileLabel, err));
            return;
        }
        std::cerr << "ravel-shell: invalid " << failedFileLabel.toStdString()
                  << " (" << err.toStdString() << "); using safe defaults\n";
        candidate = ConfigState {};
        collectedIncludes.clear();
        resolvedThemePath.clear();
    } else {
        m_lastConfigValid = true;
        m_lastConfigFileValid = true;
        m_lastConfigError.clear();
        m_lastThemeError.clear();
        setConfigWarnings(fileWarnings);
        // Carry runtime-only fields across reloads when not explicitly set in config.toml.
        if (m_hasLoadedSuccessfullyOnce) {
            if (!candidate.sidebarWidthExplicit)
                candidate.sidebarWidth = m_state.sidebarWidth;
            if (!candidate.sidebarCollapsedExplicit)
                candidate.sidebarCollapsed = m_state.sidebarCollapsed;
        }
        m_hasLoadedSuccessfullyOnce = true;
    }

    m_includedThemePaths = collectedIncludes;
    m_resolvedThemeFilePath = resolvedThemePath;
    recomputeDerivedState(candidate);
    m_state = candidate;
    if (valid)
        m_appliedDigests = computeCurrentFileDigests();
    updateFileWatchers();
    refreshPersistenceStateFromDisk();

    if (valid && !m_pendingEdits.isEmpty() && m_persistenceEnabled && !m_readOnlyConfig) {
        setSaveState(QStringLiteral("pending"), {}, false);
        m_saveTimer.start();
        if (!m_saveMaxWaitTimer.isActive())
            m_saveMaxWaitTimer.start();
    }

    ++m_automationRevision;
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
    if (m_state.sidebarWidth != prevWidth)
        emit sidebarWidthChanged();
    if (m_state.sidebarCollapsed != prevCollapsed)
        emit sidebarCollapsedChanged();
}

void RavelConfig::updateFileWatchers()
{
    QStringList const watchedFiles = m_watcher.files();
    if (!watchedFiles.isEmpty())
        m_watcher.removePaths(watchedFiles);
    QStringList const watchedDirs = m_watcher.directories();
    if (!watchedDirs.isEmpty())
        m_watcher.removePaths(watchedDirs);

    if (!m_watchFiles)
        return;

    auto watchFileAndParentDir = [this](QString const& filePath) {
        if (filePath.isEmpty())
            return;
        QFileInfo const info(filePath);
        QString const parentDir = info.absolutePath();
        if (!parentDir.isEmpty() && QDir(parentDir).exists() && !m_watcher.directories().contains(parentDir))
            m_watcher.addPath(parentDir);
        if (info.exists() && info.isFile() && !m_watcher.files().contains(filePath))
            m_watcher.addPath(filePath);
    };

    watchFileAndParentDir(m_configPath);
    watchFileAndParentDir(m_themePath);
    for (QString const& incPath : m_includedThemePaths)
        watchFileAndParentDir(incPath);
}

}
