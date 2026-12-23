#include "config/RavelConfig.h"

#include "config/RavelConfigInternal.h"
#include "config/TomlLite.h"
#include "engine/GlassBridge.h"

#include <algorithm>
#include <cmath>

namespace Ravel {

// The Appearance page: theme, glass, layout, window, motion and app icon, and the sidebar's size.

using namespace RavelConfigInternal;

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

}
