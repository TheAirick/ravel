#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariant>

#include <optional>

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusVariant>
#endif

namespace Ravel {

class RavelConfig;

// Bridges Linux desktop appearance settings into RavelConfig via the standard
// XDG Desktop Portal (`org.freedesktop.portal.Settings` for `color-scheme` and
// `accent-color`), falling back gracefully to `QGuiApplication::styleHints()->colorScheme()`.
class SystemThemeBridge : public QObject {
    Q_OBJECT

public:
    explicit SystemThemeBridge(QObject* parent = nullptr);
    ~SystemThemeBridge() override = default;

    static SystemThemeBridge* instance();

    // Pure parsers (exposed for deterministic unit tests without requiring a D-Bus daemon).
    // Portal `color-scheme`: 0 = No preference -> std::nullopt, 1 = Prefer dark -> true, 2 = Prefer light -> false.
    static std::optional<bool> parsePortalColorScheme(quint32 raw);
    static std::optional<bool> parseColorSchemeVariant(QVariant const& value);
    // Portal `accent-color`: (ddd) RGB tuple with each channel in [0.0, 1.0].
    static QColor parsePortalAccentColor(double r, double g, double b);
    static QColor parsePortalAccentVariant(QVariant const& value);
    static std::optional<bool> colorSchemeFromQtStyleHints();

    // RAV-53 Q1: the desktop's reduce-animations switch.
    // Portal `org.gnome.desktop.interface enable-animations` (b): true/false.
    static std::optional<bool> parseEnableAnimationsVariant(QVariant const& value);
    // KDE `AnimationDurationFactor` (portal `org.kde.kdeglobals.KDE` or kdeglobals [KDE]):
    // 0 means animations off; any other number means on.
    static std::optional<bool> parseKdeAnimationFactor(QVariant const& value);
    // Reads `[KDE] AnimationDurationFactor` from a kdeglobals file (std::nullopt when absent).
    static std::optional<bool> readKdeGlobalsAnimations(QString const& path);
    static QString kdeGlobalsPath();
    // Combines the sources: any source saying "off" wins; unknown everywhere -> std::nullopt.
    // kdeglobals only counts on a KDE desktop or when neither portal answers, so a stale file left
    // on a GNOME/Hyprland machine can't override what the running desktop says.
    static std::optional<bool> combineAnimationSources(std::optional<bool> gnome, std::optional<bool> kdePortal,
        std::optional<bool> kdeFile, bool kdeDesktop = false);
    static bool isKdeDesktop();

    // Binds to target RavelConfig, performs an initial non-blocking portal/styleHints read,
    // and subscribes to live SettingChanged / colorSchemeChanged updates.
    void bindAndStart(RavelConfig* config);
    void refreshFromSystem();

    std::optional<bool> effectiveOsDarkMode() const { return m_effectiveDarkMode; }
    QColor effectiveOsAccent() const { return m_effectiveAccent; }
    std::optional<bool> effectiveAnimationsEnabled() const { return m_effectiveAnimations; }
    bool portalConnected() const { return m_portalConnected; }

    // Deterministic test overrides (never touches live D-Bus).
    void setPortalValuesForTesting(std::optional<bool> portalDarkMode, QColor const& portalAccent);
    void clearTestingOverrides();

signals:
    void osThemeChanged(bool darkMode, QColor const& accent);

private slots:
#if defined(RAVEL_HAS_QT_DBUS)
    void onPortalSettingChanged(QString const& ns, QString const& key, QDBusVariant const& value);
#endif
    void onQtColorSchemeChanged();
    void onKdeGlobalsChanged();
    void onConfigChanged();

private:
    void queryPortalOnce();
    void subscribePortalSignals();
    void recomputeAndPush();
    void watchKdeGlobals();
    bool followsDesktopMotion() const;
    void queryAnimationSettings();

    QPointer<RavelConfig> m_config;
    bool m_started { false };
    bool m_portalConnected { false };
    bool m_hasTestOverride { false };

    std::optional<bool> m_portalDarkMode;
    QColor m_portalAccent;
    std::optional<bool> m_qtDarkMode;

    std::optional<bool> m_effectiveDarkMode;
    QColor m_effectiveAccent;

    std::optional<bool> m_portalGnomeAnimations;
    std::optional<bool> m_portalKdeAnimations;
    std::optional<bool> m_kdeFileAnimations;
    std::optional<bool> m_effectiveAnimations;
    bool m_animationsQueried { false };
    QFileSystemWatcher m_kdeWatcher;
};

}
