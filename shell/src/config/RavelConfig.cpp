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

void RavelConfig::setTopDetectedPaletteLauncher(QString const& launcherId)
{
    QString const normalized = isExternalPaletteProvider(launcherId) ? launcherId : QString();
    if (m_topDetectedPaletteLauncher == normalized)
        return;
    m_topDetectedPaletteLauncher = normalized;
    recomputeDerivedState(m_state);
    emit configChanged();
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
