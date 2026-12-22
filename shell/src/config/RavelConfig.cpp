#include "config/RavelConfig.h"
#include "config/HostEnvironment.h"
#include "model/UrlDisplayParts.h"

#include "config/PrivateFolders.h"
#include "config/PublicWebUrl.h"
#include "config/RavelConfigInternal.h"
#include "config/SafeFileRead.h"
#include "config/TomlLite.h"
#include "config/TomlReader.h"
#include "engine/GlassBridge.h"

#include <AK/String.h>
#include <AK/StringView.h>
#include <LibURL/Parser.h>
#include <LibURL/PublicSuffixData.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <netinet/in.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

using namespace RavelConfigInternal;

RavelConfig::RavelConfig(bool autoLoadFromDisk, QObject* parent)
    : QObject(parent)
{
    m_reloadDebounceTimer.setSingleShot(true);
    m_reloadDebounceTimer.setInterval(120);
    connect(&m_reloadDebounceTimer, &QTimer::timeout, this, [this]() {
        reloadInternal(/*preservePreviousOnError=*/m_hasLoadedSuccessfullyOnce, /*allowDigestShortCircuit=*/true);
    });

    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(150);
    connect(&m_saveTimer, &QTimer::timeout, this, &RavelConfig::flushPendingWrites);

    m_saveMaxWaitTimer.setSingleShot(true);
    m_saveMaxWaitTimer.setInterval(1000);
    connect(&m_saveMaxWaitTimer, &QTimer::timeout, this, &RavelConfig::flushPendingWrites);

    m_savedResetTimer.setSingleShot(true);
    m_savedResetTimer.setInterval(1500);
    connect(&m_savedResetTimer, &QTimer::timeout, this, [this]() {
        if (m_saveState == QStringLiteral("saved") && m_pendingEdits.isEmpty())
            setSaveState(QStringLiteral("idle"), {}, false);
    });

    auto scheduleReload = [this](QString const&) {
        if (m_watchFiles)
            m_reloadDebounceTimer.start();
    };
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, scheduleReload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, scheduleReload);

    m_state = ConfigState {};
    if (autoLoadFromDisk) {
        loadFromPaths(defaultConfigPath(), defaultThemePath(), true);
    } else {
        recomputeDerivedState(m_state);
    }
}

RavelConfig* RavelConfig::instance()
{
    static RavelConfig* s_instance = new RavelConfig(true);
    return s_instance;
}

RavelConfig* RavelConfig::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString RavelConfig::defaultConfigPath()
{
    QString configBase = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    if (configBase.isEmpty())
        configBase = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (configBase.isEmpty())
        configBase = QDir::homePath() + QStringLiteral("/.config");
    return QDir(configBase).filePath(QStringLiteral("ravel/config.toml"));
}

QString RavelConfig::defaultThemePath()
{
    QString configBase = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    if (configBase.isEmpty())
        configBase = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (configBase.isEmpty())
        configBase = QDir::homePath() + QStringLiteral("/.config");
    return QDir(configBase).filePath(QStringLiteral("ravel/theme.toml"));
}

RavelConfig::PrivacySettings RavelConfig::privacySettings() const
{
    return PrivacySettings {
        m_state.privacyBlockAdsAndTrackers,
        m_state.privacyHideCookiePopups,
        m_state.privacyUpdateListsDaily,
        m_state.privacyAllowedSites,
    };
}

void RavelConfig::setStartupAlphaBuffer(bool enabled)
{
    if (m_startupAlphaBuffer == enabled)
        return;
    m_startupAlphaBuffer = enabled;
    emit configChanged();
}

QString RavelConfig::configFileDisplayPath() const
{
    if (m_configPath.isEmpty())
        return QStringLiteral("~/.config/ravel/config.toml");
    QString const home = QDir::homePath();
    if (!home.isEmpty() && m_configPath.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + m_configPath.mid(home.size());
    return m_configPath;
}

QString RavelConfig::configDirDisplayPath() const
{
    QString const file = configFileDisplayPath();
    qsizetype const slash = file.lastIndexOf(QLatin1Char('/'));
    return slash > 0 ? file.left(slash) : file;
}

QString RavelConfig::themeFilePath() const
{
    return m_resolvedThemeFilePath;
}

QVariantMap RavelConfig::themeFileValues() const
{
    QVariantMap map;
    if (m_state.hasThemeFileMode)
        map.insert(QStringLiteral("mode"), m_state.themeFileMode);
    if (m_state.themeFileAccent.has_value())
        map.insert(QStringLiteral("accent"), m_state.themeFileAccent->name().toUpper());
    if (m_state.themeFileGlassColor.has_value())
        map.insert(QStringLiteral("glassColor"), m_state.themeFileGlassColor->name().toUpper());
    if (m_state.themeFileGlassOpacity.has_value())
        map.insert(QStringLiteral("glassOpacity"), *m_state.themeFileGlassOpacity);
    return map;
}

void RavelConfig::refreshPlatformCapabilities()
{
    m_hasCapabilityOverride = false;
    bool const prevDark = m_state.darkMode;
    recomputeDerivedState(m_state);
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
}

void RavelConfig::setPlatformCapabilitiesForTesting(bool compositorBlurSupported, bool offscreen, bool tilingDesktop)
{
    m_hasCapabilityOverride = true;
    m_compositorBlurSupported = compositorBlurSupported;
    m_isOffscreen = offscreen;
    m_isTilingDesktop = tilingDesktop;
    bool const prevDark = m_state.darkMode;
    recomputeDerivedState(m_state);
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
}

void RavelConfig::setOsThemeState(std::optional<bool> osDarkMode, QColor const& osAccent)
{
    bool const darkUnchanged = (m_osDarkMode == osDarkMode);
    bool const accentUnchanged = (m_osAccent == osAccent);
    if (darkUnchanged && accentUnchanged)
        return;

    m_osDarkMode = osDarkMode;
    m_osAccent = osAccent.isValid() ? osAccent : QColor();

    bool const prevDark = m_state.darkMode;
    recomputeDerivedState(m_state);
    emit configChanged();
    if (m_state.darkMode != prevDark)
        emit darkModeChanged();
}

void RavelConfig::setOsAnimationsEnabled(std::optional<bool> enabled)
{
    if (m_osAnimationsEnabled == enabled)
        return;
    m_osAnimationsEnabled = enabled;
    recomputeDerivedState(m_state);
    emit configChanged();
}

bool RavelConfig::isValidCredentialsProvider(QString const& provider)
{
    return provider == QStringLiteral("auto")
        || provider == QStringLiteral("1password")
        || provider == QStringLiteral("secret-service")
        || provider == QStringLiteral("bitwarden")
        || provider == QStringLiteral("keepassxc")
        || provider == QStringLiteral("pass")
        || provider == QStringLiteral("none");
}

void RavelConfig::setTopDetectedPaletteLauncher(QString const& launcherId)
{
    QString const normalized = isExternalPaletteProvider(launcherId) ? launcherId : QString();
    if (m_topDetectedPaletteLauncher == normalized)
        return;
    m_topDetectedPaletteLauncher = normalized;
    recomputeDerivedState(m_state);
    emit configChanged();
}

void RavelConfig::setBoostsEnabled(bool enabled)
{
    if (m_state.boostsEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("boosts"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.boostsEnabled = enabled; });
}

void RavelConfig::setBoostsAllowJs(bool allowJs)
{
    if (m_state.boostsAllowJs == allowJs)
        return;
    commitSetting(
        QStringLiteral("boosts"),
        QStringLiteral("allow_js"),
        ConfigTomlValue::fromLiteral(allowJs ? QStringLiteral("true") : QStringLiteral("false")),
        [allowJs](ConfigState& s) { s.boostsAllowJs = allowJs; });
}

bool RavelConfig::setBoostDomainDisabled(QString const& domain, bool disabled)
{
    bool ok = false;
    QString const clean = normalizeBoostDomain(domain, &ok);
    if (!ok)
        return false;

    bool const currentlyDisabled = m_state.boostsDisabledDomains.contains(clean);
    if (currentlyDisabled == disabled)
        return false;

    QStringList updated = m_state.boostsDisabledDomains;
    if (disabled)
        updated.append(clean);
    else
        updated.removeAll(clean);

    commitSetting(
        QStringLiteral("boosts"),
        QStringLiteral("disabled_domains"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.boostsDisabledDomains = updated; });
    return true;
}

bool RavelConfig::isBoostDomainDisabled(QString const& domain) const
{
    bool ok = false;
    QString const clean = normalizeBoostDomain(domain, &ok);
    return ok && m_state.boostsDisabledDomains.contains(clean);
}

void RavelConfig::setPrivacyBlockAdsAndTrackers(bool enabled)
{
    if (m_state.privacyBlockAdsAndTrackers == enabled)
        return;
    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("block_ads_and_trackers"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.privacyBlockAdsAndTrackers = enabled; });
}

void RavelConfig::setPrivacyHideCookiePopups(bool enabled)
{
    if (m_state.privacyHideCookiePopups == enabled)
        return;
    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("hide_cookie_popups"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.privacyHideCookiePopups = enabled; });
}

void RavelConfig::setPrivacyUpdateListsDaily(bool enabled)
{
    if (m_state.privacyUpdateListsDaily == enabled)
        return;
    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("update_lists_daily"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.privacyUpdateListsDaily = enabled; });
}

bool RavelConfig::setPrivacySiteAllowed(QString const& site, bool allowed)
{
    bool ok = false;
    QString const clean = normalizePrivacySitePattern(site, &ok);
    if (!ok)
        return false;

    bool const currentlyAllowed = m_state.privacyAllowedSites.contains(clean);
    if (currentlyAllowed == allowed)
        return false;

    QStringList updated = m_state.privacyAllowedSites;
    if (allowed)
        updated.append(clean);
    else
        updated.removeAll(clean);

    commitSetting(
        QStringLiteral("privacy"),
        QStringLiteral("allowed_sites"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.privacyAllowedSites = updated; });
    return true;
}

bool RavelConfig::isPrivacySiteAllowed(QString const& site) const
{
    bool ok = false;
    QString const clean = normalizePrivacySitePattern(site, &ok);
    return ok && m_state.privacyAllowedSites.contains(clean);
}

void RavelConfig::setReaderTheme(QString const& theme)
{
    if (theme != QStringLiteral("match")
        && theme != QStringLiteral("light")
        && theme != QStringLiteral("dark")
        && theme != QStringLiteral("sepia")) {
        return;
    }
    if (m_state.readerTheme == theme)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("theme"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(theme)),
        [theme](ConfigState& s) { s.readerTheme = theme; });
}

void RavelConfig::setReaderFont(QString const& font)
{
    if (font != QStringLiteral("sans")
        && font != QStringLiteral("serif")
        && font != QStringLiteral("mono")) {
        return;
    }
    if (m_state.readerFont == font)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("font"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(font)),
        [font](ConfigState& s) { s.readerFont = font; });
}

void RavelConfig::setReaderFontSize(int size)
{
    if (size < 14 || size > 26)
        return;
    if (m_state.readerFontSize == size)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("font_size"),
        ConfigTomlValue::fromLiteral(QString::number(size)),
        [size](ConfigState& s) { s.readerFontSize = size; });
}

void RavelConfig::stepReaderFontSize(int delta)
{
    int const clamped = std::clamp(m_state.readerFontSize + delta, 14, 26);
    setReaderFontSize(clamped);
}

void RavelConfig::setReaderMaxWidth(int width)
{
    if (width < 560 || width > 840)
        return;
    if (m_state.readerMaxWidth == width)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("max_width"),
        ConfigTomlValue::fromLiteral(QString::number(width)),
        [width](ConfigState& s) { s.readerMaxWidth = width; });
}

void RavelConfig::setReaderLineHeight(qreal lineHeight)
{
    double const raw = static_cast<double>(lineHeight);
    if (!std::isfinite(raw) || raw < 1.4 || raw > 2.0)
        return;
    double const rounded = std::clamp(std::floor(raw * 100.0 + 0.5 + 1e-9) / 100.0, 1.4, 2.0);
    if (std::abs(m_state.readerLineHeight - rounded) < 1e-6)
        return;
    commitSetting(
        QStringLiteral("reader"),
        QStringLiteral("line_height"),
        ConfigTomlValue::fromLiteral(QString::number(rounded, 'f', 2)),
        [rounded](ConfigState& s) { s.readerLineHeight = rounded; });
}

void RavelConfig::setCredentialsEnabled(bool enabled)
{
    if (m_state.credentialsEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.credentialsEnabled = enabled; });
}

void RavelConfig::setCredentialsProvider(QString const& provider)
{
    if (!isValidCredentialsProvider(provider))
        return;
    if (m_state.credentialsProvider == provider)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("provider"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(provider)),
        [provider](ConfigState& s) { s.credentialsProvider = provider; });
}

void RavelConfig::setCredentialsInlinePopup(bool enabled)
{
    if (m_state.credentialsInlinePopup == enabled)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("inline_popup"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.credentialsInlinePopup = enabled; });
}

void RavelConfig::setCredentialsFillTotp(bool enabled)
{
    if (m_state.credentialsFillTotp == enabled)
        return;
    commitSetting(
        QStringLiteral("credentials"),
        QStringLiteral("fill_totp"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.credentialsFillTotp = enabled; });
}

void RavelConfig::setMediaAutoPip(bool enabled)
{
    if (m_state.mediaAutoPip == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("auto_pip"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaAutoPip = enabled; });
}

void RavelConfig::setMediaMiniPlayer(bool enabled)
{
    if (m_state.mediaMiniPlayer == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("mini_player"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaMiniPlayer = enabled; });
}

bool RavelConfig::isValidMediaPlayingElsewhere(QString const& v)
{
    return v == QStringLiteral("follow") || v == QStringLiteral("stay") || v == QStringLiteral("pause");
}

bool RavelConfig::isValidMediaPausedElsewhere(QString const& v)
{
    return v == QStringLiteral("stay") || v == QStringLiteral("follow");
}

bool RavelConfig::isValidMediaLeftPaused(QString const& v)
{
    return v == QStringLiteral("show") || v == QStringLiteral("hide");
}

bool RavelConfig::isValidMediaKeepPaused(QString const& v)
{
    return v == QStringLiteral("dismissed") || v == QStringLiteral("1h") || v == QStringLiteral("1d")
        || v == QStringLiteral("off");
}

void RavelConfig::setMediaHideWhenWatching(bool enabled)
{
    if (m_state.mediaHideWhenWatching == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("hide_when_watching"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaHideWhenWatching = enabled; });
}

void RavelConfig::setMediaPlayingElsewhere(QString const& value)
{
    if (!isValidMediaPlayingElsewhere(value) || m_state.mediaPlayingElsewhere == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("playing_elsewhere"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaPlayingElsewhere = value; });
}

void RavelConfig::setMediaPausedElsewhere(QString const& value)
{
    if (!isValidMediaPausedElsewhere(value) || m_state.mediaPausedElsewhere == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("paused_elsewhere"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaPausedElsewhere = value; });
}

void RavelConfig::setMediaLeftPaused(QString const& value)
{
    if (!isValidMediaLeftPaused(value) || m_state.mediaLeftPaused == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("left_paused"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaLeftPaused = value; });
}

void RavelConfig::setMediaKeepPaused(QString const& value)
{
    if (!isValidMediaKeepPaused(value) || m_state.mediaKeepPaused == value)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("keep_paused"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.mediaKeepPaused = value; });
}

void RavelConfig::setMediaMpris(bool enabled)
{
    if (m_state.mediaMpris == enabled)
        return;
    commitSetting(
        QStringLiteral("media"),
        QStringLiteral("mpris"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.mediaMpris = enabled; });
}

void RavelConfig::setFallbackBrowser(QString const& browser)
{
    QString const trimmed = browser.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return;
    if (m_state.fallbackBrowser == trimmed)
        return;
    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("browser"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) { s.fallbackBrowser = trimmed; });
}

void RavelConfig::setFallbackAutoRedirect(bool enabled)
{
    if (m_state.fallbackAutoRedirect == enabled)
        return;
    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("auto_redirect"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.fallbackAutoRedirect = enabled; });
}

bool RavelConfig::setFallbackDomainEnabled(QString const& domain, bool enabled)
{
    bool ok = false;
    QString const normalized = normalizeFallbackDomainPattern(domain, &ok);
    if (!ok)
        return false;

    if (enabled) {
        if (m_state.fallbackDomains.contains(normalized))
            return false;
        QStringList updated = m_state.fallbackDomains;
        updated.append(normalized);
        commitSetting(
            QStringLiteral("fallback"),
            QStringLiteral("domains"),
            ConfigTomlValue::fromStringArray(updated),
            [updated](ConfigState& s) { s.fallbackDomains = updated; });
        return true;
    }

    // Remove exact pattern or wildcard pattern matching this host.
    bool removedAny = false;
    QStringList kept;
    kept.reserve(m_state.fallbackDomains.size());
    for (QString const& pat : m_state.fallbackDomains) {
        bool matches = (pat == normalized);
        if (!matches && pat.startsWith(QStringLiteral("*."))) {
            QString const suffix = pat.mid(2);
            matches = (normalized == suffix || normalized.endsWith(QLatin1Char('.') + suffix));
        } else if (!matches && normalized.endsWith(QLatin1Char('.') + pat)) {
            matches = true;
        }
        if (matches)
            removedAny = true;
        else
            kept.append(pat);
    }
    if (!removedAny)
        return false;

    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("domains"),
        ConfigTomlValue::fromStringArray(kept),
        [kept](ConfigState& s) { s.fallbackDomains = kept; });
    return true;
}

bool RavelConfig::removeFallbackDomain(QString const& exactPattern)
{
    bool ok = false;
    QString const normalized = normalizeFallbackDomainPattern(exactPattern, &ok);
    QString const target = ok ? normalized : exactPattern.trimmed().toLower();
    if (target.isEmpty())
        return false;

    qsizetype const idx = m_state.fallbackDomains.indexOf(target);
    if (idx < 0)
        return false;

    QStringList updated = m_state.fallbackDomains;
    updated.removeAt(idx);
    commitSetting(
        QStringLiteral("fallback"),
        QStringLiteral("domains"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.fallbackDomains = updated; });
    return true;
}

void RavelConfig::recomputeDerivedState(ConfigState& target) const
{
    // RAV-53 Q1: "system" follows the desktop; unknown desktop state means Full.
    if (target.motionMode == QStringLiteral("system"))
        target.effectiveMotionMode = m_osAnimationsEnabled.value_or(true) ? QStringLiteral("full") : QStringLiteral("reduced");
    else
        target.effectiveMotionMode = target.motionMode;

    target.effectiveSmoothScrolling = effective_smooth_scrolling(target.scrollingSmooth, target.effectiveMotionMode);

    QString effectiveMode = target.themeMode;
    if (!target.themeModeExplicitInConfig && target.hasThemeFileMode)
        effectiveMode = target.themeFileMode;

    if (effectiveMode == QStringLiteral("dark"))
        target.darkMode = true;
    else if (effectiveMode == QStringLiteral("light"))
        target.darkMode = false;
    else
        target.darkMode = m_osDarkMode.value_or(true);

    QColor const defaultAccent = target.darkMode
        ? QColor(QStringLiteral("#7AA2F7"))
        : QColor(QStringLiteral("#3D6FE0"));
    const_cast<RavelConfig*>(this)->m_resolvedOsAccent = m_osAccent.isValid() ? m_osAccent : defaultAccent;

    // Glass color precedence: [theme] glass_tint > theme.toml [colors] glass > dark/light default.
    if (!target.themeGlassTint.isEmpty()) {
        QColor const c(target.themeGlassTint);
        if (c.isValid())
            target.glassColor = c;
    } else if (target.themeFileGlassColor.has_value()) {
        target.glassColor = *target.themeFileGlassColor;
    } else {
        target.glassColor = target.darkMode ? QColor(QStringLiteral("#1E1D22")) : QColor(QStringLiteral("#F3F2F5"));
    }

    // Glass opacity precedence: [theme] glass_opacity > theme.toml [colors] glass_opacity > default.
    if (target.themeGlassOpacity.has_value())
        target.glassOpacity = std::clamp(*target.themeGlassOpacity, 0.0, 1.0);
    else if (target.themeFileGlassOpacity.has_value())
        target.glassOpacity = std::clamp(*target.themeFileGlassOpacity, 0.0, 1.0);
    else
        target.glassOpacity = target.darkMode ? 0.78 : 0.80;

    if (!target.hasCustomElevatedColor)
        target.elevatedColor = target.darkMode ? QColor(QStringLiteral("#2B2A30")) : QColor(QStringLiteral("#FFFFFF"));
    if (!target.hasCustomPopoverColor)
        target.popoverColor = target.darkMode ? QColor(QStringLiteral("#262627")) : QColor(QStringLiteral("#FBFBFC"));

    // Accent precedence: explicit [theme] accent="#rrggbb" > theme.toml [colors] accent > OS portal accent > default.
    if (target.themeAccentExplicitInConfig && target.themeAccent != QStringLiteral("system")) {
        QColor const c(target.themeAccent);
        if (c.isValid())
            target.accent = c;
    } else if (target.themeFileAccent.has_value()) {
        target.accent = *target.themeFileAccent;
    } else {
        target.accent = m_resolvedOsAccent;
    }

    if (!target.hasCustomAccentText)
        target.accentText = target.darkMode ? QColor(QStringLiteral("#0B0D12")) : QColor(QStringLiteral("#FFFFFF"));
    if (!target.hasCustomDanger)
        target.danger = target.darkMode ? QColor(QStringLiteral("#F26D6D")) : QColor(QStringLiteral("#D93C3C"));
    if (!target.hasCustomWorkspaceTintAlpha)
        target.workspaceTintAlpha = target.darkMode ? 0.08 : 0.06;

    if (!target.themeFontFamily.isEmpty())
        target.fontFamily = target.themeFontFamily;
    else if (!target.hasCustomFontFamily)
        target.fontFamily = QStringLiteral("Inter");

    bool const blurSupported = m_hasCapabilityOverride
        ? m_compositorBlurSupported
        : GlassBridge::compositorSupportsBlur();
    bool const offscreen = m_hasCapabilityOverride
        ? m_isOffscreen
        : GlassBridge::isOffscreenPlatform();
    bool const tiling = m_hasCapabilityOverride
        ? m_isTilingDesktop
        : GlassBridge::isTilingDesktop();

    target.tilingDesktop = tiling;
    target.glassAvailable = GlassBridge::resolveGlassAvailable(target.glassMode, blurSupported, offscreen);
    target.effectiveWindowControls = GlassBridge::resolveWindowControls(target.windowControls, tiling);

    if (target.paletteProvider == QStringLiteral("auto")) {
        target.effectivePaletteProvider = !m_topDetectedPaletteLauncher.isEmpty()
            ? m_topDetectedPaletteLauncher
            : QStringLiteral("builtin");
    } else {
        target.effectivePaletteProvider = target.paletteProvider;
    }
    target.builtinPaletteActive = (target.effectivePaletteProvider == QStringLiteral("builtin"))
        || (target.effectivePaletteProvider != QStringLiteral("none") && !target.paletteDisableBuiltinWhenExternal);
}

}
