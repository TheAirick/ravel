#include "config/LocalTrustStore.h"
#include <QJsonDocument>
#include "config/RavelConfig.h"

#include "config/RavelConfigInternal.h"
#include "config/SafeFileRead.h"
#include "config/TomlReader.h"

#include <QDir>
#include <QFileInfo>

#include <iostream>
#include <utility>

namespace Ravel {

// When the files are read: at start, when they change on disk, and what stays in force when one is broken.

using namespace RavelConfigInternal;

// A managed config may be a link to a read-only file. Resolve the leaf
// once and pin the resulting path. The content policy still applies.
static ReadFileResult readConfig(QString const& path)
{
    QFileInfo const info(QDir::cleanPath(path));
    auto const target = info.isSymLink() ? info.canonicalFilePath() : info.absoluteFilePath();
    if (target.isEmpty())
        return LocalTrustStore::read(path, kMaxConfigFileBytes, info.absolutePath());
    if (target.startsWith("/nix/store/"))
        return readRegularFileUtf8(target, kMaxConfigFileBytes, { .noFollow = true });
    return LocalTrustStore::read(target, kMaxConfigFileBytes, QFileInfo(target).absolutePath());
}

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
        QFileInfo const info(path);
        bool const theme = path != m_configPath && path != LocalTrustStore::path();
        if (theme && (path != m_themePath || info.isSymLink()) && !allowedThemePath(path)) {
            allReadable = false;
            digests.insert(path, QByteArrayLiteral("<error>"));
            return;
        }
        ReadFileResult const res = path == m_configPath ? readConfig(path) : path == LocalTrustStore::path()
            ? LocalTrustStore::read(path, maxBytes, QFileInfo(path).absolutePath())
            : readRegularFileUtf8(info.exists() ? info.canonicalFilePath() : path, maxBytes, { .noFollow = true });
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
    digestPath(LocalTrustStore::path(), 1024 * 1024);
    digestPath(m_themePath, kMaxThemeFileBytes);
    for (QString const& inc : m_includedThemePaths)
        digestPath(inc, kMaxThemeFileBytes);

    if (allReadableOut)
        *allReadableOut = allReadable;
    return digests;
}

QVariantList RavelConfig::localReviews() const
{
    return LocalTrustStore::pending();
}

bool RavelConfig::approveLocalChange(QString const& token)
{
    if (!LocalTrustStore::accept(token))
        return false;
    reload();
    return true;
}

QByteArray RavelConfig::automationPolicy(ConfigState const& state)
{
    auto ordered = [](QStringList list) {
        list.sort();
        return QJsonArray::fromStringList(list);
    };
    QJsonObject spaces;
    for (auto it = state.automationSpaces.cbegin(); it != state.automationSpaces.cend(); ++it) {
        // A mode on its own carries no authority. Adding or clearing it
        // must preserve the existing receipt for access settings.
        if (!it->trust && !it->logins && !it->web && !it->sharedOnly && !it->allowAgentAuth
            && !it->allowSilentUpload && it->allowedDomains.isEmpty())
            continue;
        spaces.insert(it.key(), QJsonObject {
            { "trust", it->trust.value_or("") }, { "logins", it->logins.value_or("") },
            { "web", it->web.value_or("") }, { "allow_agent_auth", it->allowAgentAuth }, { "allow_silent_upload", it->allowSilentUpload },
            { "allowed_domains", ordered(it->allowedDomains) } });
        // Preserve existing trust receipts when the optional restriction is absent.
        if (it->sharedOnly) {
            auto item = spaces.value(it.key()).toObject();
            item.insert("shared_only", true);
            spaces.insert(it.key(), item);
        }
    }
    QJsonObject policy {
        { "enabled", state.automationEnabled }, { "automation_space_enabled", state.automationSpaceEnabled },
        { "default_trust", state.automationDefaultTrust }, { "allow_agent_auth", state.automationAllowAgentAuth },
        { "upload_folders", ordered(state.automationUploadFolders) }, { "spaces", spaces }
    };
    return QJsonDocument(policy).toJson(QJsonDocument::Compact);
}

void RavelConfig::checkLocalChanges(ConfigState& state)
{
    auto const policy = automationPolicy(state);
    auto const changed = policy != automationPolicy(ConfigState {});
    QStringList keys;
    if (changed)
        keys.append("automation");
    if (state.fallbackBrowser != "auto")
        keys.append("fallback.browser");
    if (!state.rulesEditor.isEmpty())
        keys.append("rules.editor");
    if (!state.searchCustomUrl.isEmpty())
        keys.append("search.custom_url");
    if (!state.newTabUrl.isEmpty())
        keys.append("tabs.new_tab_url");
    if (!state.privacyBlockAdsAndTrackers)
        keys.append("privacy.block_ads_and_trackers");
    LocalTrustStore::retainConfigReviews(keys);
    if (changed && !LocalTrustStore::check("automation", {}, {}, LocalTrustStore::digest(policy),
            tr("Your settings file asks to change Local Automation. Review the requested permissions before allowing access. %1").arg(QString::fromUtf8(policy)))) {
        state.automationEnabled = false;
        state.automationDefaultTrust = "off";
        state.automationAllowAgentAuth = false;
        state.automationUploadFolders.clear();
        for (auto& space : state.automationSpaces) {
            space.trust.reset();
            space.allowAgentAuth = false;
            space.allowSilentUpload = false;
            space.allowedDomains.clear();
            space.web.reset();
            if (space.logins != "sandboxed")
                space.logins.reset();
        }
    }
    if (state.fallbackBrowser != "auto" && !LocalTrustStore::check("commands", "fallback.browser", {},
            LocalTrustStore::digest(state.fallbackBrowser.toUtf8()), tr("Open links in %1").arg(state.fallbackBrowser))) {
        state.fallbackBrowser = "auto";
        state.fallbackAutoRedirect = false;
    }
    auto editor = QJsonDocument(QJsonArray::fromStringList(state.rulesEditor)).toJson(QJsonDocument::Compact);
    if (!state.rulesEditor.isEmpty() && !LocalTrustStore::check("commands", "rules.editor", {},
            LocalTrustStore::digest(editor), tr("Open rules using %1").arg(QString::fromUtf8(editor))))
        state.rulesEditor.clear();
    auto notice = [](QString const& key, QString const& value, QString const& label) {
        LocalTrustStore::check("notices", key, {}, LocalTrustStore::digest(value.toUtf8()), label);
    };
    if (!state.searchCustomUrl.isEmpty())
        notice("search.custom_url", state.searchCustomUrl, tr("Your search address changed to %1").arg(state.searchCustomUrl));
    if (!state.newTabUrl.isEmpty())
        notice("tabs.new_tab_url", state.newTabUrl, tr("New tabs open %1").arg(state.newTabUrl));
    if (!state.privacyBlockAdsAndTrackers)
        notice("privacy.block_ads_and_trackers", "false", tr("Ad and tracker blocking was turned off."));
}

void RavelConfig::approveSetting(ConfigState const& state, QString const& section, QString const& key)
{
    if (key == "agent_mode" && section.startsWith("automation.spaces."))
        return;
    auto const name = section + "." + key;
    if (section == "automation" || section.startsWith("automation.spaces."))
        LocalTrustStore::approve("automation", {}, {}, LocalTrustStore::digest(automationPolicy(state)));
    else if (name == "fallback.browser")
        LocalTrustStore::approve("commands", name, {}, LocalTrustStore::digest(state.fallbackBrowser.toUtf8()));
    else if (name == "search.custom_url" || name == "tabs.new_tab_url" || name == "privacy.block_ads_and_trackers") {
        auto const value = name == "search.custom_url" ? state.searchCustomUrl : name == "tabs.new_tab_url" ? state.newTabUrl : QStringLiteral("false");
        LocalTrustStore::approve("notices", name, {}, LocalTrustStore::digest(value.toUtf8()));
    }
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
        auto const configOnly = candidate;
        if (!applyThemeToml(candidate, themeToml, QString(), 0, visited, includes, themeErr)) {
            candidate = configOnly;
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
        ReadFileResult const cfgRead = readConfig(m_configPath);
        if (!m_sessionOverrides.isEmpty() && m_appliedDigests.contains(m_configPath)
            && (cfgRead.status == ReadFileStatus::NotFound
                || (cfgRead.status == ReadFileStatus::Ok && sha256_bytes(cfgRead.rawBytes) != m_appliedDigests.value(m_configPath)))) {
            m_sessionOverrides.clear();
            overlay = m_pendingEdits;
        }
        if (cfgRead.status == ReadFileStatus::Ok) {
            // Validate raw disk config first so invalid files keep configEditable == false.
            if (!Toml::isValidUtf8(cfgRead.rawBytes)) {
                // RAV-57 M2: Rust's loader refuses a file that isn't UTF-8; so does the shell.
                valid = false;
                configFileValid = false;
                err = QStringLiteral("config.toml is not valid UTF-8");
            } else if (!cfgRead.content.isEmpty() && !applyConfigToml(candidate, cfgRead.content, err, &fileWarnings)) {
                valid = false;
                configFileValid = false;
            } else if (!overlay.isEmpty()) {
                QString const candidateText = ConfigTomlEditor::apply(cfgRead.content, overlay);
                ConfigState edited;
                QStringList editedWarnings;
                if (candidateText.isEmpty() || applyConfigToml(edited, candidateText, err, &editedWarnings)) {
                    candidate = std::move(edited);
                    fileWarnings = std::move(editedWarnings);
                } else {
                    // Unsaved Settings edits that don't fit this file: the file itself is fine, so
                    // use it as it is (the save then reports the problem) rather than treating
                    // the user's config as broken.
                    std::cerr << "ravel-shell: unsaved settings don't apply to config.toml (" << err.toStdString()
                              << "); using the file as it is\n";
                    err.clear();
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

    if (!m_configPath.isEmpty()) {
        if (valid)
            checkLocalChanges(candidate);
        else
            LocalTrustStore::retainConfigReviews({});
    }

    // Theme errors must never roll back validated security settings.
    ConfigState const beforeTheme = candidate;
    QSet<QString> visitedThemeFiles;
    QStringList collectedIncludes;
    QString resolvedThemePath;
    if (valid && (!candidate.themeInclude.isEmpty() || !m_themePath.isEmpty())) {
        bool const useInclude = !candidate.themeInclude.isEmpty();
        QString const configBaseDir = m_configPath.isEmpty() ? QString() : QFileInfo(m_configPath).absolutePath();
        QString const path = useInclude ? expand_include_path(candidate.themeInclude, configBaseDir) : m_themePath;
        valid = loadThemeFile(candidate, path, useInclude ? 1 : 0, visitedThemeFiles, collectedIncludes, err, &resolvedThemePath);
        if (!valid) {
            candidate = beforeTheme;
            failedFileLabel = QStringLiteral("theme.toml");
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
        if (preservePreviousOnError && !configFileValid) {
            // Preserve Space isolation and other settings, but revoke automation
            // and external code until the file can be validated again.
            m_state.automationEnabled = false;
            m_state.allowCustomQml = false;
            m_state.fallbackBrowser = "auto";
            m_state.fallbackAutoRedirect = false;
            m_state.rulesEditor.clear();
            ++m_automationRevision;
            updateFileWatchers();
            emit configChanged();
            emit persistenceStateChanged();
            emit configReloadWarning(tr("Keeping previous settings. Automation is off until the settings file is fixed (%1)").arg(err));
            return;
        }
        if (!configFileValid) {
            candidate = ConfigState {};
        } else {
            if (preservePreviousOnError)
                static_cast<ThemePalette&>(candidate) = m_state;
            emit configReloadWarning(tr("Could not load theme.toml (%1)").arg(err));
        }
        std::cerr << "ravel-shell: invalid " << failedFileLabel.toStdString() << "\n";
    } else {
        m_lastConfigValid = true;
        m_lastConfigFileValid = true;
        m_lastConfigError.clear();
        m_lastThemeError.clear();
    }
    if (configFileValid) {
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
    if (configFileValid)
        m_appliedDigests = computeCurrentFileDigests();
    updateFileWatchers();
    refreshPersistenceStateFromDisk();

    if (configFileValid && !m_pendingEdits.isEmpty() && m_persistenceEnabled && !m_readOnlyConfig) {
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
    watchFileAndParentDir(LocalTrustStore::path());
    watchFileAndParentDir(m_themePath);
    for (QString const& incPath : m_includedThemePaths)
        watchFileAndParentDir(incPath);
}

}
