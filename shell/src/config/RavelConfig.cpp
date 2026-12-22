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

bool RavelConfig::isValidSleepLevel(QString const& level)
{
    // Exact, like the Rust parser (serde kebab-case).
    QString const& v = level;
    return v == QStringLiteral("always-awake") || v == QStringLiteral("doze") || v == QStringLiteral("freeze")
        || v == QStringLiteral("unload");
}

bool RavelConfig::isValidSleepDuration(QString const& value)
{
    // Exact, like ravel_ipc::parse_sleep_duration_minutes and SleepPolicy::parseDuration:
    // 1 to 6 digits, then m, h or d, from 1 minute to 7 days. No spaces.
    static QRegularExpression const re(QStringLiteral("^([0-9]{1,6})([mhd])$"));
    QRegularExpressionMatch const m = re.match(value);
    if (!m.hasMatch())
        return false;
    qlonglong minutes = m.captured(1).toLongLong();
    QChar const unit = m.captured(2).at(0);
    if (unit == QLatin1Char('h'))
        minutes *= 60;
    else if (unit == QLatin1Char('d'))
        minutes *= 24 * 60;
    return minutes >= 1 && minutes <= 7 * 24 * 60;
}

std::optional<quint64> RavelConfig::parseMemoryBudgetMib(QString const& value)
{
    // Exact, like ravel_ipc::parse_memory_budget_mib: 1 to 6 ASCII digits, then "mb" or "gb",
    // from 512 MiB to 128 GiB. No spaces.
    static QRegularExpression const re(QStringLiteral("^([0-9]{1,6})(mb|gb)$"));
    QRegularExpressionMatch const m = re.match(value);
    if (!m.hasMatch())
        return std::nullopt;
    bool ok = false;
    quint64 const n = m.captured(1).toULongLong(&ok);
    if (!ok)
        return std::nullopt;
    quint64 const mult = (m.captured(2) == QStringLiteral("gb")) ? 1024ULL : 1ULL;
    if (n > (128ULL * 1024ULL) / mult)
        return std::nullopt;
    quint64 const mib = n * mult;
    if (mib < 512ULL || mib > 128ULL * 1024ULL)
        return std::nullopt;
    return mib;
}

bool RavelConfig::isValidMemoryBudget(QString const& value)
{
    return value == QStringLiteral("auto") || value == QStringLiteral("off")
        || parseMemoryBudgetMib(value).has_value();
}

quint64 RavelConfig::autoMemoryBudgetBytes(quint64 memTotalBytes)
{
    constexpr quint64 kMin = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    constexpr quint64 kMax = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    constexpr quint64 kFallback = 3ULL * 1024ULL * 1024ULL * 1024ULL;
    if (memTotalBytes == 0)
        return kFallback;
    quint64 const target = static_cast<quint64>(static_cast<double>(memTotalBytes) * 0.15);
    return std::clamp(target, kMin, kMax);
}

quint64 RavelConfig::readSystemMemTotalBytes()
{
    QFile f(QStringLiteral("/proc/meminfo"));
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    for (QByteArray const& rawLine : f.read(8192).split('\n')) {
        QList<QByteArray> const parts = rawLine.simplified().split(' ');
        if (parts.size() >= 2 && parts.at(0) == "MemTotal:") {
            bool ok = false;
            quint64 const kb = parts.at(1).toULongLong(&ok);
            if (ok)
                return kb * 1024ULL;
        }
    }
    return 0;
}

QString RavelConfig::formatMemoryBudgetLabel(quint64 bytes)
{
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    constexpr double kMiB = 1024.0 * 1024.0;
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        double const gb = static_cast<double>(bytes) / kGiB;
        double const rounded = std::round(gb * 10.0) / 10.0;
        if (std::abs(rounded - std::round(rounded)) < 0.05)
            return QStringLiteral("%1 GB").arg(static_cast<qint64>(std::round(rounded)));
        return QStringLiteral("%1 GB").arg(QString::number(rounded, 'f', 1));
    }
    quint64 const mb = std::max<quint64>(1, static_cast<quint64>(std::round(static_cast<double>(bytes) / kMiB)));
    return QStringLiteral("%1 MB").arg(mb);
}

QString RavelConfig::lifecycleAutoMemoryBudgetLabel() const
{
    return formatMemoryBudgetLabel(autoMemoryBudgetBytes(readSystemMemTotalBytes()));
}

QString RavelConfig::lifecycleKindSleep(QString const& kind) const
{
    if (kind == QStringLiteral("essentials"))
        return m_state.lifecycleEssentialsSleep;
    if (kind == QStringLiteral("pinned"))
        return m_state.lifecyclePinnedSleep;
    if (kind == QStringLiteral("today"))
        return m_state.lifecycleTodaySleep;
    return {};
}

QString RavelConfig::lifecycleKindUnloadAfter(QString const& kind) const
{
    if (kind == QStringLiteral("essentials"))
        return m_state.lifecycleEssentialsUnloadAfter;
    if (kind == QStringLiteral("pinned"))
        return m_state.lifecyclePinnedUnloadAfter;
    if (kind == QStringLiteral("today"))
        return m_state.lifecycleTodayUnloadAfter;
    return {};
}

bool RavelConfig::lifecycleExemptPinnedMigrated() const
{
    // The new tables win over the legacy key; with both pinned and Essentials set explicitly,
    // exempt_pinned no longer changes anything.
    return m_state.lifecycleExemptPinnedExplicit && m_state.lifecycleExemptPinned
        && (m_state.lifecyclePinnedSleep.isEmpty() || m_state.lifecycleEssentialsSleep.isEmpty());
}

bool RavelConfig::isValidPeekLinkTarget(QString const& value)
{
    return value == QStringLiteral("peek") || value == QStringLiteral("normal");
}

QString RavelConfig::normalizeVimHintChars(QString const& raw, bool* ok)
{
    static const QString kDefaultHintChars = QStringLiteral("asdfghjkl");
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return kDefaultHintChars;
    };

    QString const trimmed = raw.trimmed();
    if (trimmed.size() < 4 || trimmed.size() > 26)
        return fail();

    QString const lowered = trimmed.toLower();
    bool seen[26] {};
    for (QChar const ch : lowered) {
        ushort const u = ch.unicode();
        if (u < 'a' || u > 'z')
            return fail();
        int const idx = static_cast<int>(u - 'a');
        if (seen[idx])
            return fail();
        seen[idx] = true;
    }

    if (ok)
        *ok = true;
    return lowered;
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

int RavelConfig::defaultSidebarWidthForDensityValue(QString const& density)
{
    if (density == QStringLiteral("compact"))
        return 280;
    if (density == QStringLiteral("comfortable"))
        return 336;
    return 308;
}

int RavelConfig::defaultSidebarWidthForDensity() const
{
    return defaultSidebarWidthForDensityValue(m_state.density);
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

bool RavelConfig::isExternalPaletteProvider(QString const& provider)
{
    return provider == QStringLiteral("runic")
        || provider == QStringLiteral("walker")
        || provider == QStringLiteral("vicinae")
        || provider == QStringLiteral("fuzzel")
        || provider == QStringLiteral("rofi")
        || provider == QStringLiteral("wofi")
        || provider == QStringLiteral("krunner")
        || provider == QStringLiteral("tofi")
        || provider == QStringLiteral("anyrun");
}

bool RavelConfig::isValidPaletteProvider(QString const& provider)
{
    return provider == QStringLiteral("builtin")
        || provider == QStringLiteral("auto")
        || provider == QStringLiteral("none")
        || isExternalPaletteProvider(provider);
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

void RavelConfig::setChromeMode(QString const& mode)
{
    if (mode != QStringLiteral("sidebar") && mode != QStringLiteral("none"))
        return;
    if (m_state.chromeMode == mode)
        return;
    commitSetting(
        QStringLiteral("chrome"),
        QStringLiteral("mode"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.chromeMode = mode; });
}

void RavelConfig::setDensity(QString const& density)
{
    if (density != QStringLiteral("compact")
        && density != QStringLiteral("default")
        && density != QStringLiteral("comfortable")) {
        return;
    }
    if (m_state.density == density)
        return;
    // Deliberately does NOT alter runtime sidebarWidth.
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("density"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(density)),
        [density](ConfigState& s) { s.density = density; });
}

void RavelConfig::setThemeMode(QString const& mode)
{
    if (mode != QStringLiteral("system") && mode != QStringLiteral("dark") && mode != QStringLiteral("light"))
        return;
    if (m_state.themeMode == mode && m_state.themeModeExplicitInConfig)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("mode"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) {
            s.themeMode = mode;
            s.themeModeExplicitInConfig = true;
        });
}

void RavelConfig::cycleThemeMode()
{
    if (m_state.themeMode == QStringLiteral("system"))
        setThemeMode(QStringLiteral("dark"));
    else if (m_state.themeMode == QStringLiteral("dark"))
        setThemeMode(QStringLiteral("light"));
    else
        setThemeMode(QStringLiteral("system"));
}

void RavelConfig::setThemeAccent(QString const& accent)
{
    QString const trimmed = accent.trimmed();
    if (trimmed != QStringLiteral("system") && !is_valid_hex_rgb(trimmed))
        return;
    if (m_state.themeAccent == trimmed && m_state.themeAccentExplicitInConfig)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("accent"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) {
            s.themeAccent = trimmed;
            s.themeAccentExplicitInConfig = true;
        });
}

void RavelConfig::setThemeGlassTint(QString const& tint)
{
    QString const trimmed = tint.trimmed();
    if (!trimmed.isEmpty() && !is_valid_hex_rgb(trimmed))
        return;
    if (m_state.themeGlassTint == trimmed && m_state.themeGlassTintExplicitInConfig)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("glass_tint"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) {
            s.themeGlassTint = trimmed;
            s.themeGlassTintExplicitInConfig = true;
        });
}

void RavelConfig::setThemeGlassOpacity(qreal opacity)
{
    if (!std::isfinite(opacity) || opacity < 0.0 || opacity > 1.0)
        return;
    double const rounded = std::round(opacity * 100.0) / 100.0;
    if (m_state.themeGlassOpacity.has_value() && std::abs(*m_state.themeGlassOpacity - rounded) < 1e-6)
        return;
    commitSetting(
        QStringLiteral("theme"),
        QStringLiteral("glass_opacity"),
        ConfigTomlValue::fromLiteral(QString::number(rounded, 'f', 2)),
        [rounded](ConfigState& s) { s.themeGlassOpacity = rounded; });
}

void RavelConfig::setGlassMode(QString const& mode)
{
    if (mode != QStringLiteral("auto") && mode != QStringLiteral("on") && mode != QStringLiteral("off"))
        return;
    if (m_state.glassMode == mode)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("glass"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.glassMode = mode; });
}

void RavelConfig::setSidebarWidth(int width)
{
    int const clamped = std::clamp(width, 220, 420);
    if (m_state.sidebarWidth == clamped)
        return;
    m_state.sidebarWidth = clamped;
    m_state.sidebarWidthExplicit = true;
    emit sidebarWidthChanged();
}

void RavelConfig::setSidebarCollapsed(bool collapsed)
{
    if (m_state.sidebarCollapsed == collapsed)
        return;
    m_state.sidebarCollapsed = collapsed;
    emit sidebarCollapsedChanged();
}

void RavelConfig::setSidebarSide(QString const& side)
{
    if (side != QStringLiteral("left") && side != QStringLiteral("right"))
        return;
    if (m_state.sidebarSide == side)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("side"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(side)),
        [side](ConfigState& s) { s.sidebarSide = side; });
}

void RavelConfig::setNewTabPosition(QString const& position)
{
    if (position != QStringLiteral("bottom") && position != QStringLiteral("top"))
        return;
    if (m_state.newTabPosition == position)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("new_tab_position"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(position)),
        [position](ConfigState& s) { s.newTabPosition = position; });
}

void RavelConfig::setStackPopoverTrigger(QString const& trigger)
{
    if (trigger != QStringLiteral("click") && trigger != QStringLiteral("hover"))
        return;
    if (m_state.stackPopoverTrigger == trigger)
        return;
    commitSetting(
        QStringLiteral("sidebar"),
        QStringLiteral("stack_popover_trigger"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trigger)),
        [trigger](ConfigState& s) { s.stackPopoverTrigger = trigger; });
}

void RavelConfig::setCollapsedGroupShows(QString const& mode)
{
    if (mode != QStringLiteral("active-and-loaded")
        && mode != QStringLiteral("active")
        && mode != QStringLiteral("none")) {
        return;
    }
    if (m_state.collapsedGroupShows == mode)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("collapsed_group_shows"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.collapsedGroupShows = mode; });
}

void RavelConfig::setArchiveAfter(QString const& value)
{
    if (value != QStringLiteral("12h")
        && value != QStringLiteral("24h")
        && value != QStringLiteral("7d")
        && value != QStringLiteral("30d")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.archiveAfter == value)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("archive_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.archiveAfter = value; });
}

void RavelConfig::setCloseButtonBehavior(QString const& value)
{
    if (value != QStringLiteral("unload-then-close") && value != QStringLiteral("close"))
        return;
    if (m_state.closeButtonBehavior == value)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("close_button_behavior"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.closeButtonBehavior = value; });
}

void RavelConfig::setShowCloseOnActive(bool show)
{
    if (m_state.showCloseOnActive == show)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("show_close_on_active"),
        ConfigTomlValue::fromLiteral(show ? QStringLiteral("true") : QStringLiteral("false")),
        [show](ConfigState& s) { s.showCloseOnActive = show; });
}

void RavelConfig::setEssentialGlow(QString const& mode)
{
    if (mode != QStringLiteral("favicon")
        && mode != QStringLiteral("workspace")
        && mode != QStringLiteral("os-theme")
        && mode != QStringLiteral("none")) {
        return;
    }
    if (m_state.essentialGlow == mode)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("essential_glow"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.essentialGlow = mode; });
}

void RavelConfig::setLinkOpenPosition(QString const& position)
{
    if (position != QStringLiteral("below-active")
        && position != QStringLiteral("bottom")
        && position != QStringLiteral("top")) {
        return;
    }
    if (m_state.linkOpenPosition == position)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("link_open_position"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(position)),
        [position](ConfigState& s) { s.linkOpenPosition = position; });
}

void RavelConfig::setInheritFolder(bool inherit)
{
    if (m_state.inheritFolder == inherit)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("inherit_folder"),
        ConfigTomlValue::fromLiteral(inherit ? QStringLiteral("true") : QStringLiteral("false")),
        [inherit](ConfigState& s) { s.inheritFolder = inherit; });
}

void RavelConfig::setTabHoverCards(bool enabled)
{
    if (m_state.tabHoverCards == enabled)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("hover_cards"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.tabHoverCards = enabled; });
}

QString RavelConfig::normalizeNewTabUrl(QString const& raw, QString* errorOut)
{
    auto failUrl = [&](QString const& msg) -> QString {
        if (errorOut)
            *errorOut = msg;
        return {};
    };
    if (errorOut)
        errorOut->clear();
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    for (QChar ch : trimmed) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f || ch.isSpace())
            return failUrl(QStringLiteral("Address cannot contain spaces or control characters."));
    }
    QString normalized;
    qsizetype const schemeSep = trimmed.indexOf(QStringLiteral("://"));
    if (schemeSep >= 0) {
        QString const scheme = trimmed.left(schemeSep).toLower();
        if (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
            return failUrl(QStringLiteral("Use an https:// or http:// website address."));
        normalized = trimmed;
    } else {
        qsizetype firstEnd = trimmed.size();
        for (char sep : { '/', '?', '#' }) {
            qsizetype const idx = trimmed.indexOf(QLatin1Char(sep));
            if (idx >= 0 && idx < firstEnd)
                firstEnd = idx;
        }
        QString const firstSeg = trimmed.left(firstEnd);
        qsizetype const segColon = firstSeg.indexOf(QLatin1Char(':'));
        if (segColon >= 0) {
            QString const hostPart = firstSeg.left(segColon);
            QString const portPart = firstSeg.mid(segColon + 1);
            bool const validHost = hostPart.contains(QLatin1Char('.'))
                || hostPart.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
            bool validPort = !portPart.isEmpty();
            for (QChar ch : portPart) {
                if (ch.unicode() < '0' || ch.unicode() > '9') {
                    validPort = false;
                    break;
                }
            }
            if (!validHost || !validPort)
                return failUrl(QStringLiteral("Use an https:// or http:// website address."));
        } else if (firstSeg.isEmpty()
            || (!firstSeg.contains(QLatin1Char('.'))
                && firstSeg.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) != 0)) {
            return failUrl(QStringLiteral("Enter a website address such as kagi.com or https://example.com."));
        }
        normalized = QStringLiteral("https://") + trimmed;
    }
    QString const lower = normalized.toLower();
    qsizetype const schemeLen = lower.startsWith(QStringLiteral("https://")) ? 8 : 7;
    QString const rest = normalized.mid(schemeLen);
    qsizetype authEnd = rest.size();
    for (char sep : { '/', '?', '#' }) {
        qsizetype const idx = rest.indexOf(QLatin1Char(sep));
        if (idx >= 0 && idx < authEnd)
            authEnd = idx;
    }
    QString const authority = rest.left(authEnd);
    if (authority.isEmpty() || authority.contains(QLatin1Char('@')))
        return failUrl(QStringLiteral("Enter a valid website host without credentials."));
    if (authority.startsWith(QLatin1Char('[')))
        return failUrl(QStringLiteral("Use a hostname or IPv4 address."));
    QString hostRaw = authority;
    qsizetype const colonIdx = authority.indexOf(QLatin1Char(':'));
    if (colonIdx >= 0) {
        hostRaw = authority.left(colonIdx);
        QString const portStr = authority.mid(colonIdx + 1);
        bool portOk = false;
        int const portNum = portStr.toInt(&portOk);
        if (!portOk || portNum <= 0 || portNum > 65535)
            return failUrl(QStringLiteral("Website port number is invalid."));
    }
    QString const host = hostRaw.toLower();
    if (host.isEmpty() || host.startsWith(QLatin1Char('.')) || host.endsWith(QLatin1Char('.'))
        || host.contains(QStringLiteral(".."))) {
        return failUrl(QStringLiteral("Website hostname is invalid."));
    }
    for (QChar ch : host) {
        ushort const u = ch.unicode();
        bool const ok = (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-' || u == '.';
        if (!ok)
            return failUrl(QStringLiteral("Website hostname is invalid."));
    }
    return normalized;
}

void RavelConfig::setNewTabPage(QString const& page)
{
    if (page != QLatin1String("start-page")
        && page != QLatin1String("website")
        && page != QLatin1String("search-box")) {
        return;
    }
    if (m_state.newTabPage == page)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("new_tab_page"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(page)),
        [page](ConfigState& s) { s.newTabPage = page; });
}

bool RavelConfig::setNewTabUrl(QString const& url)
{
    QString err;
    QString const normalized = normalizeNewTabUrl(url, &err);
    if (!err.isEmpty())
        return false;
    if (m_state.newTabUrl == normalized)
        return true;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("new_tab_url"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(normalized)),
        [normalized](ConfigState& s) { s.newTabUrl = normalized; });
    return true;
}

bool RavelConfig::newTabUrlValid() const
{
    QString err;
    normalizeNewTabUrl(m_state.newTabUrl, &err);
    return err.isEmpty();
}

QString RavelConfig::newTabUrlError() const
{
    QString err;
    normalizeNewTabUrl(m_state.newTabUrl, &err);
    return err;
}

QString RavelConfig::validateNewTabUrl(QString const& url) const
{
    QString err;
    normalizeNewTabUrl(url, &err);
    return err;
}

void RavelConfig::setStartPageLayout(QString const& layout)
{
    if (layout != QLatin1String("search-only")
        && layout != QLatin1String("search-and-shortcuts")
        && layout != QLatin1String("full")) {
        return;
    }
    if (m_state.startPageLayout == layout)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_layout"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(layout)),
        [layout](ConfigState& s) { s.startPageLayout = layout; });
}

void RavelConfig::setStartPageShortcutLabels(bool show)
{
    if (m_state.startPageShortcutLabels == show)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_shortcut_labels"),
        ConfigTomlValue::fromLiteral(show ? QStringLiteral("true") : QStringLiteral("false")),
        [show](ConfigState& s) { s.startPageShortcutLabels = show; });
}

void RavelConfig::setStartPageShortcuts(QString const& shortcuts)
{
    if (shortcuts != QLatin1String("essentials")
        && shortcuts != QLatin1String("custom")
        && shortcuts != QLatin1String("both")) {
        return;
    }
    if (m_state.startPageShortcuts == shortcuts)
        return;
    commitSetting(
        QStringLiteral("tabs"),
        QStringLiteral("start_page_shortcuts"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(shortcuts)),
        [shortcuts](ConfigState& s) { s.startPageShortcuts = shortcuts; });
}

void RavelConfig::setLifecycleEnabled(bool enabled)
{
    if (m_state.lifecycleEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.lifecycleEnabled = enabled; });
}

void RavelConfig::setLifecycleFreezeAfter(QString const& value)
{
    if (value != QStringLiteral("30s")
        && value != QStringLiteral("1m")
        && value != QStringLiteral("2m")
        && value != QStringLiteral("5m")
        && value != QStringLiteral("10m")
        && value != QStringLiteral("30m")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.lifecycleFreezeAfter == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("freeze_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.lifecycleFreezeAfter = value; });
}

void RavelConfig::setLifecycleDiscardAfter(QString const& value)
{
    if (value != QStringLiteral("5m")
        && value != QStringLiteral("15m")
        && value != QStringLiteral("30m")
        && value != QStringLiteral("1h")
        && value != QStringLiteral("2h")
        && value != QStringLiteral("never")) {
        return;
    }
    if (m_state.lifecycleDiscardAfter == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("discard_after"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) {
            s.lifecycleDiscardAfter = value;
            s.lifecycleDiscardAfterExplicit = true;
        });
}

void RavelConfig::setLifecyclePsiDiscard(bool enabled)
{
    if (m_state.lifecyclePsiDiscard == enabled)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_discard"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.lifecyclePsiDiscard = enabled; });
}

void RavelConfig::setLifecyclePsiLevel(QString const& level)
{
    if (level != QStringLiteral("some") && level != QStringLiteral("full"))
        return;
    if (m_state.lifecyclePsiLevel == level)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_level"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(level)),
        [level](ConfigState& s) { s.lifecyclePsiLevel = level; });
}

void RavelConfig::setLifecyclePsiStallMs(int stallMs)
{
    if (stallMs < 20 || stallMs > 500)
        return;
    if (m_state.lifecyclePsiStallMs == stallMs)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("psi_stall_ms"),
        ConfigTomlValue::fromLiteral(QString::number(stallMs)),
        [stallMs](ConfigState& s) { s.lifecyclePsiStallMs = stallMs; });
}

void RavelConfig::setLifecycleExemptPinned(bool exempt)
{
    if (m_state.lifecycleExemptPinned == exempt)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("exempt_pinned"),
        ConfigTomlValue::fromLiteral(exempt ? QStringLiteral("true") : QStringLiteral("false")),
        [exempt](ConfigState& s) {
            s.lifecycleExemptPinned = exempt;
            s.lifecycleExemptPinnedExplicit = true;
        });
}

void RavelConfig::setLifecycleNotificationsDoze(bool doze)
{
    if (m_state.lifecycleNotificationsDoze == doze)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("notifications_doze"),
        ConfigTomlValue::fromLiteral(doze ? QStringLiteral("true") : QStringLiteral("false")),
        [doze](ConfigState& s) { s.lifecycleNotificationsDoze = doze; });
}

void RavelConfig::setLifecycleMemoryBudget(QString const& value)
{
    if (!isValidMemoryBudget(value))
        return;
    if (m_state.lifecycleMemoryBudget == value)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("memory_budget"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(value)),
        [value](ConfigState& s) { s.lifecycleMemoryBudget = value; });
}

void RavelConfig::writeLifecycleKind(QString const& kind, QString const& level, QString const& unloadAfter)
{
    QString const section = QStringLiteral("lifecycle.") + kind;
    auto fields = [kind](ConfigState& s) -> std::pair<QString*, QString*> {
        if (kind == QStringLiteral("essentials"))
            return { &s.lifecycleEssentialsSleep, &s.lifecycleEssentialsUnloadAfter };
        if (kind == QStringLiteral("pinned"))
            return { &s.lifecyclePinnedSleep, &s.lifecyclePinnedUnloadAfter };
        return { &s.lifecycleTodaySleep, &s.lifecycleTodayUnloadAfter };
    };
    QString const keepUnload = level == QStringLiteral("unload") ? unloadAfter : QString();
    commitSetting(section, QStringLiteral("sleep"),
        level.isEmpty() ? ConfigTomlValue::remove() : ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(level)),
        [fields, level](ConfigState& s) { *fields(s).first = level; });
    commitSetting(section, QStringLiteral("unload_after"),
        keepUnload.isEmpty() ? ConfigTomlValue::remove() : ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(keepUnload)),
        [fields, keepUnload](ConfigState& s) { *fields(s).second = keepUnload; });
}

bool RavelConfig::migrateLegacyLifecycleKeys()
{
    bool changed = false;
    if (m_state.lifecycleExemptPinnedExplicit) {
        // exempt_pinned = true meant "keep pinned tabs and Essentials loaded": Freeze, never unload.
        if (m_state.lifecycleExemptPinned) {
            if (m_state.lifecycleEssentialsSleep.isEmpty())
                writeLifecycleKind(QStringLiteral("essentials"), QStringLiteral("freeze"), {});
            if (m_state.lifecyclePinnedSleep.isEmpty())
                writeLifecycleKind(QStringLiteral("pinned"), QStringLiteral("freeze"), {});
        }
        commitSetting(QStringLiteral("lifecycle"), QStringLiteral("exempt_pinned"), ConfigTomlValue::remove(),
            [](ConfigState& s) {
                s.lifecycleExemptPinned = true;
                s.lifecycleExemptPinnedExplicit = false;
            });
        changed = true;
    }
    if (m_state.lifecycleDiscardAfterExplicit) {
        // discard_after was the Today tabs' unload time; "never" kept them frozen.
        if (m_state.lifecycleTodaySleep.isEmpty()) {
            QString const v = m_state.lifecycleDiscardAfter;
            if (v == QStringLiteral("never"))
                writeLifecycleKind(QStringLiteral("today"), QStringLiteral("freeze"), {});
            else if (isValidSleepDuration(v))
                writeLifecycleKind(QStringLiteral("today"), QStringLiteral("unload"), v);
        }
        commitSetting(QStringLiteral("lifecycle"), QStringLiteral("discard_after"), ConfigTomlValue::remove(),
            [](ConfigState& s) {
                s.lifecycleDiscardAfter = QStringLiteral("15m");
                s.lifecycleDiscardAfterExplicit = false;
            });
        changed = true;
    }
    return changed;
}

bool RavelConfig::setLifecycleKindSleep(QString const& kind, QString const& level, QString const& unloadAfter)
{
    if (kind != QStringLiteral("essentials") && kind != QStringLiteral("pinned") && kind != QStringLiteral("today"))
        return false;
    if (!level.isEmpty() && !isValidSleepLevel(level))
        return false;
    if (!unloadAfter.isEmpty() && !isValidSleepDuration(unloadAfter))
        return false;
    QString const keepUnload = level == QStringLiteral("unload") ? unloadAfter : QString();
    // What this kind had of its own before the old keys were rewritten: "Use default" on a kind
    // that had nothing of its own is a no-op click on the checked row. It must only migrate, and
    // keep what the old keys meant (exempt_pinned = true stays Freeze, discard_after = "1h" stays
    // one hour) instead of clearing the table the migration just wrote.
    QString const before = lifecycleKindSleep(kind);
    bool const migrated = migrateLegacyLifecycleKeys();
    if (level.isEmpty() && before.isEmpty())
        return migrated;
    if (!migrated && lifecycleKindSleep(kind) == level && lifecycleKindUnloadAfter(kind) == keepUnload)
        return false;
    writeLifecycleKind(kind, level, keepUnload);
    return true;
}

void RavelConfig::setLifecycleExemptAudio(bool exempt)
{
    if (m_state.lifecycleExemptAudio == exempt)
        return;
    commitSetting(
        QStringLiteral("lifecycle"),
        QStringLiteral("exempt_audio"),
        ConfigTomlValue::fromLiteral(exempt ? QStringLiteral("true") : QStringLiteral("false")),
        [exempt](ConfigState& s) { s.lifecycleExemptAudio = exempt; });
}

void RavelConfig::setPaletteEnabled(bool enabled)
{
    if (m_state.paletteEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.paletteEnabled = enabled; });
}

void RavelConfig::setPaletteProvider(QString const& provider)
{
    if (!isValidPaletteProvider(provider))
        return;
    if (m_state.paletteProvider == provider)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("provider"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(provider)),
        [provider](ConfigState& s) { s.paletteProvider = provider; });
}

void RavelConfig::setPaletteDisableBuiltinWhenExternal(bool disable)
{
    if (m_state.paletteDisableBuiltinWhenExternal == disable)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("disable_builtin_when_external"),
        ConfigTomlValue::fromLiteral(disable ? QStringLiteral("true") : QStringLiteral("false")),
        [disable](ConfigState& s) { s.paletteDisableBuiltinWhenExternal = disable; });
}

void RavelConfig::setPaletteShortcut(QString const& shortcut)
{
    QString const trimmed = shortcut.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return;
    if (m_state.paletteShortcut == trimmed)
        return;
    commitSetting(
        QStringLiteral("palette"),
        QStringLiteral("shortcut"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trimmed)),
        [trimmed](ConfigState& s) { s.paletteShortcut = trimmed; });
}

void RavelConfig::setActionsEnabled(bool enabled)
{
    if (m_state.actionsEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("actions"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.actionsEnabled = enabled; });
}

bool RavelConfig::setActionDisabled(QString const& actionId, bool disabled)
{
    QString const trimmed = actionId.trimmed();
    if (trimmed.isEmpty() || TomlLite::hasAsciiControlChars(trimmed))
        return false;

    bool const currentlyDisabled = m_state.actionsDisabled.contains(trimmed);
    if (currentlyDisabled == disabled)
        return false;

    QStringList updated = m_state.actionsDisabled;
    if (disabled)
        updated.append(trimmed);
    else
        updated.removeAll(trimmed);

    commitSetting(
        QStringLiteral("actions"),
        QStringLiteral("disabled"),
        ConfigTomlValue::fromStringArray(updated),
        [updated](ConfigState& s) { s.actionsDisabled = updated; });
    return true;
}

bool RavelConfig::isActionDisabled(QString const& actionId) const
{
    QString const trimmed = actionId.trimmed();
    return !trimmed.isEmpty() && m_state.actionsDisabled.contains(trimmed);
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

void RavelConfig::setVimEnabled(bool enabled)
{
    if (m_state.vimEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("vim"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.vimEnabled = enabled; });
}

bool RavelConfig::setVimHintChars(QString const& chars)
{
    bool ok = false;
    QString const clean = normalizeVimHintChars(chars, &ok);
    if (!ok)
        return false;
    if (m_state.vimHintChars == clean)
        return true;
    commitSetting(
        QStringLiteral("vim"),
        QStringLiteral("hint_chars"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.vimHintChars = clean; });
    return true;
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

void RavelConfig::setWindowControls(QString const& controls)
{
    if (controls != QStringLiteral("auto")
        && controls != QStringLiteral("none")
        && controls != QStringLiteral("left")
        && controls != QStringLiteral("right")) {
        return;
    }
    if (m_state.windowControls == controls)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("controls"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(controls)),
        [controls](ConfigState& s) { s.windowControls = controls; });
}

void RavelConfig::ensureNormalTiledWindow(QWindow* window) const
{
    GlassBridge::ensureNormalTiledWindow(window);
}

void RavelConfig::setWindowInset(int inset)
{
    if (inset < 0 || inset > 32)
        return;
    if (m_state.windowInset == inset)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("inset"),
        ConfigTomlValue::fromLiteral(QString::number(inset)),
        [inset](ConfigState& s) { s.windowInset = inset; });
}

void RavelConfig::setWindowRadius(int radius)
{
    if (radius < 0 || radius > 32)
        return;
    if (m_state.windowRadius == radius)
        return;
    commitSetting(
        QStringLiteral("window"),
        QStringLiteral("radius"),
        ConfigTomlValue::fromLiteral(QString::number(radius)),
        [radius](ConfigState& s) { s.windowRadius = radius; });
}

bool RavelConfig::isValidMotionMode(QString const& mode)
{
    return mode == QStringLiteral("system")
        || mode == QStringLiteral("full")
        || mode == QStringLiteral("reduced")
        || mode == QStringLiteral("off");
}

bool RavelConfig::isValidMotionBounce(QString const& bounce)
{
    return bounce == QStringLiteral("none")
        || bounce == QStringLiteral("subtle")
        || bounce == QStringLiteral("playful");
}

void RavelConfig::setMotionMode(QString const& mode)
{
    if (!isValidMotionMode(mode))
        return;
    if (m_state.motionMode == mode)
        return;
    commitSetting(
        QStringLiteral("motion"),
        QStringLiteral("mode"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [mode](ConfigState& s) { s.motionMode = mode; });
}

void RavelConfig::setMotionBounce(QString const& bounce)
{
    if (!isValidMotionBounce(bounce))
        return;
    if (m_state.motionBounce == bounce)
        return;
    commitSetting(
        QStringLiteral("motion"),
        QStringLiteral("bounce"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(bounce)),
        [bounce](ConfigState& s) { s.motionBounce = bounce; });
}

void RavelConfig::setScrollingSmooth(bool enabled)
{
    if (m_state.scrollingSmooth == enabled)
        return;
    commitSetting(
        QStringLiteral("scrolling"),
        QStringLiteral("smooth"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.scrollingSmooth = enabled; });
}

bool RavelConfig::isValidAppIcon(QString const& variant)
{
    return variant == QStringLiteral("carbon")
        || variant == QStringLiteral("vapor")
        || variant == QStringLiteral("slate")
        || variant == QStringLiteral("indigo");
}

QStringList RavelConfig::appIconVariants()
{
    return {
        QStringLiteral("carbon"),
        QStringLiteral("vapor"),
        QStringLiteral("slate"),
        QStringLiteral("indigo"),
    };
}

void RavelConfig::setAppIcon(QString const& variant)
{
    if (!isValidAppIcon(variant))
        return;
    if (m_state.appIcon == variant)
        return;
    commitSetting(
        QStringLiteral("appearance"),
        QStringLiteral("app_icon"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(variant)),
        [variant](ConfigState& s) { s.appIcon = variant; });
}

void RavelConfig::setAppIconDesktop(bool enabled)
{
    if (m_state.appIconDesktop == enabled)
        return;
    commitSetting(
        QStringLiteral("appearance"),
        QStringLiteral("app_icon_desktop"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.appIconDesktop = enabled; });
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

void RavelConfig::setPeekEnabled(bool enabled)
{
    if (m_state.peekEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekEnabled = enabled; });
}

void RavelConfig::setPeekOpenExternalLinks(bool enabled)
{
    if (m_state.peekOpenExternalLinks == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("open_external_links_in_peek"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekOpenExternalLinks = enabled; });
}

void RavelConfig::setPeekNewTabLinks(bool enabled)
{
    if (m_state.peekNewTabLinks == enabled)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("new_tab_links"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.peekNewTabLinks = enabled; });
}

void RavelConfig::setPeekPinnedLinks(QString const& target)
{
    QString const clean = target.trimmed().toLower();
    if (!isValidPeekLinkTarget(clean) || m_state.peekPinnedLinks == clean)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("pinned_links"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.peekPinnedLinks = clean; });
}

void RavelConfig::setPeekTabLinks(QString const& target)
{
    QString const clean = target.trimmed().toLower();
    if (!isValidPeekLinkTarget(clean) || m_state.peekTabLinks == clean)
        return;
    commitSetting(
        QStringLiteral("peek"),
        QStringLiteral("tab_links"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [clean](ConfigState& s) { s.peekTabLinks = clean; });
}

QVariantMap RavelConfig::peekSiteOverridesVariant() const
{
    QVariantMap map;
    for (auto it = m_state.peekSiteOverrides.constBegin(); it != m_state.peekSiteOverrides.constEnd(); ++it)
        map.insert(it.key(), it.value());
    return map;
}

QString RavelConfig::peekSiteKeyForUrl(QString const& urlStr) const
{
    QString const site = registrableDomainForUrl(urlStr);
    if (site.isEmpty())
        return {};
    bool ok = false;
    QString const normalized = normalizePeekSiteKey(site, &ok);
    return ok ? normalized : QString();
}

QString RavelConfig::peekSiteOverrideForUrl(QString const& urlStr) const
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return {};
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (!host.isEmpty() && m_state.peekSiteOverrides.contains(host))
        return m_state.peekSiteOverrides.value(host);
    QString const key = peekSiteKeyForUrl(urlStr);
    if (!key.isEmpty() && m_state.peekSiteOverrides.contains(key))
        return m_state.peekSiteOverrides.value(key);
    return {};
}

bool RavelConfig::setPeekSiteOverrideForUrl(QString const& urlStr, QString const& target)
{
    QUrl const url(urlStr.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;
    QString exactHost = url.host(QUrl::FullyEncoded).trimmed().toLower();
    while (exactHost.endsWith(QLatin1Char('.')))
        exactHost.chop(1);
    QString const key = peekSiteKeyForUrl(urlStr);
    if (key.isEmpty())
        return false;
    QString const clean = target.trimmed().toLower();
    if (clean.isEmpty() || clean == QStringLiteral("default")) {
        bool const hasExact = !exactHost.isEmpty() && exactHost != key && m_state.peekSiteOverrides.contains(exactHost);
        bool const hasKey = m_state.peekSiteOverrides.contains(key);
        if (!hasExact && !hasKey)
            return true;
        if (hasExact) {
            commitSetting(
                QStringLiteral("peek.sites"),
                exactHost,
                ConfigTomlValue::remove(),
                [exactHost](ConfigState& s) { s.peekSiteOverrides.remove(exactHost); });
        }
        if (hasKey) {
            commitSetting(
                QStringLiteral("peek.sites"),
                key,
                ConfigTomlValue::remove(),
                [key](ConfigState& s) { s.peekSiteOverrides.remove(key); });
        }
        return true;
    }
    if (!isValidPeekLinkTarget(clean))
        return false;
    QString const writeKey = (!exactHost.isEmpty() && m_state.peekSiteOverrides.contains(exactHost)) ? exactHost : key;
    if (m_state.peekSiteOverrides.value(writeKey) == clean)
        return true;
    commitSetting(
        QStringLiteral("peek.sites"),
        writeKey,
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(clean)),
        [writeKey, clean](ConfigState& s) { s.peekSiteOverrides.insert(writeKey, clean); });
    return true;
}

QString RavelConfig::effectiveCrossSiteLinkBehavior(QString const& sourceUrl, bool isPinnedOrEssential) const
{
    if (!m_state.peekEnabled)
        return QStringLiteral("normal");
    QString const siteOverride = peekSiteOverrideForUrl(sourceUrl);
    if (isValidPeekLinkTarget(siteOverride))
        return siteOverride;
    return isPinnedOrEssential ? m_state.peekPinnedLinks : m_state.peekTabLinks;
}

QString RavelConfig::effectiveNewTabLinkBehavior(QString const& sourceUrl) const
{
    if (!m_state.peekEnabled)
        return QStringLiteral("normal");
    QString const siteOverride = peekSiteOverrideForUrl(sourceUrl);
    if (isValidPeekLinkTarget(siteOverride))
        return siteOverride;
    return m_state.peekNewTabLinks ? QStringLiteral("peek") : QStringLiteral("normal");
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
