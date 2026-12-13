#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <optional>

namespace Ravel {

// Tier-1 declarative configuration and theme singleton (~/.config/ravel/config.toml
// and ~/.config/ravel/theme.toml) with safe defaults and live QFileSystemWatcher reload.
class RavelConfig : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QString chromeMode READ chromeMode NOTIFY configChanged)
    Q_PROPERTY(bool zeroChromeCommandBar READ zeroChromeCommandBar NOTIFY configChanged)
    Q_PROPERTY(QString density READ density NOTIFY configChanged)
    Q_PROPERTY(QString themeMode READ themeMode WRITE setThemeMode NOTIFY configChanged)
    Q_PROPERTY(QString themeAccent READ themeAccent NOTIFY configChanged)
    Q_PROPERTY(QString themeGlassTint READ themeGlassTint NOTIFY configChanged)
    Q_PROPERTY(QString themeInclude READ themeInclude NOTIFY configChanged)
    Q_PROPERTY(bool darkMode READ darkMode NOTIFY darkModeChanged)
    Q_PROPERTY(QColor osAccent READ osAccent NOTIFY configChanged)
    Q_PROPERTY(QString glassMode READ glassMode NOTIFY configChanged)
    Q_PROPERTY(bool glassAvailable READ glassAvailable NOTIFY configChanged)
    Q_PROPERTY(QColor glassColor READ glassColor NOTIFY configChanged)
    Q_PROPERTY(qreal glassOpacity READ glassOpacity NOTIFY configChanged)
    Q_PROPERTY(QColor elevatedColor READ elevatedColor NOTIFY configChanged)
    Q_PROPERTY(QColor popoverColor READ popoverColor NOTIFY configChanged)
    Q_PROPERTY(QColor accent READ accent NOTIFY configChanged)
    Q_PROPERTY(QColor accentText READ accentText NOTIFY configChanged)
    Q_PROPERTY(QColor danger READ danger NOTIFY configChanged)
    Q_PROPERTY(qreal workspaceTintAlpha READ workspaceTintAlpha NOTIFY configChanged)
    Q_PROPERTY(QString fontFamily READ fontFamily NOTIFY configChanged)

    Q_PROPERTY(int sidebarWidth READ sidebarWidth WRITE setSidebarWidth NOTIFY sidebarWidthChanged)
    Q_PROPERTY(bool sidebarCollapsed READ sidebarCollapsed WRITE setSidebarCollapsed NOTIFY sidebarCollapsedChanged)
    Q_PROPERTY(QString sidebarSide READ sidebarSide NOTIFY configChanged)
    Q_PROPERTY(QString newTabPosition READ newTabPosition NOTIFY configChanged)
    Q_PROPERTY(QString stackPopoverTrigger READ stackPopoverTrigger NOTIFY configChanged)
    Q_PROPERTY(QString collapsedGroupShows READ collapsedGroupShows NOTIFY configChanged)
    Q_PROPERTY(QString archiveAfter READ archiveAfter WRITE setArchiveAfter NOTIFY configChanged)
    Q_PROPERTY(QString closeButtonBehavior READ closeButtonBehavior WRITE setCloseButtonBehavior NOTIFY configChanged)
    Q_PROPERTY(bool showCloseOnActive READ showCloseOnActive WRITE setShowCloseOnActive NOTIFY configChanged)
    Q_PROPERTY(QString essentialGlow READ essentialGlow WRITE setEssentialGlow NOTIFY configChanged)
    Q_PROPERTY(QString linkOpenPosition READ linkOpenPosition WRITE setLinkOpenPosition NOTIFY configChanged)
    Q_PROPERTY(bool inheritFolder READ inheritFolder WRITE setInheritFolder NOTIFY configChanged)

    Q_PROPERTY(QString windowControls READ windowControls NOTIFY configChanged)
    Q_PROPERTY(QString effectiveWindowControls READ effectiveWindowControls NOTIFY configChanged)
    Q_PROPERTY(int windowInset READ windowInset NOTIFY configChanged)
    Q_PROPERTY(int windowRadius READ windowRadius NOTIFY configChanged)
    Q_PROPERTY(QString motionMode READ motionMode NOTIFY configChanged)
    Q_PROPERTY(bool mediaAutoPip READ mediaAutoPip WRITE setMediaAutoPip NOTIFY configChanged)
    Q_PROPERTY(bool mediaMiniPlayer READ mediaMiniPlayer WRITE setMediaMiniPlayer NOTIFY configChanged)
    Q_PROPERTY(bool mediaMpris READ mediaMpris WRITE setMediaMpris NOTIFY configChanged)
    Q_PROPERTY(bool peekEnabled READ peekEnabled WRITE setPeekEnabled NOTIFY configChanged)
    Q_PROPERTY(bool peekOpenExternalLinks READ peekOpenExternalLinks WRITE setPeekOpenExternalLinks NOTIFY configChanged)

    Q_PROPERTY(QString fallbackBrowser READ fallbackBrowser WRITE setFallbackBrowser NOTIFY configChanged)
    Q_PROPERTY(QStringList fallbackDomains READ fallbackDomains NOTIFY configChanged)
    Q_PROPERTY(bool fallbackAutoRedirect READ fallbackAutoRedirect WRITE setFallbackAutoRedirect NOTIFY configChanged)

    Q_PROPERTY(QString toggleSidebarKey READ toggleSidebarKey NOTIFY configChanged)
    Q_PROPERTY(QString workspacePrevKey READ workspacePrevKey NOTIFY configChanged)
    Q_PROPERTY(QString workspaceNextKey READ workspaceNextKey NOTIFY configChanged)

public:
    explicit RavelConfig(bool autoLoadFromDisk = true, QObject* parent = nullptr);
    ~RavelConfig() override = default;

    static RavelConfig* instance();
    static RavelConfig* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultConfigPath();
    static QString defaultThemePath();
    static QString normalizeFallbackDomainPattern(QString const& raw, bool* ok = nullptr);

    // Loads configuration from explicit files (or safe defaults if files do not exist).
    void loadFromPaths(QString const& configPath, QString const& themePath, bool watchFiles = false);
    // Parses configuration directly from TOML strings (primarily for unit tests).
    // Returns false and falls back to safe defaults if configToml fails validation.
    bool loadFromTomlStrings(QString const& configToml, QString const& themeToml = QString());

    bool lastConfigValid() const { return m_lastConfigValid; }
    QString lastConfigError() const { return m_lastConfigError; }
    QStringList watchedDirectoriesForTesting() const { return m_watcher.directories(); }
    QStringList watchedFilesForTesting() const { return m_watcher.files(); }

    // Recomputes platform capabilities (Wayland blur availability & tiling WM detection)
    // once QGuiApplication is initialized.
    void refreshPlatformCapabilities();
    void setPlatformCapabilitiesForTesting(bool compositorBlurSupported, bool offscreen, bool tilingDesktop);

    // Applies OS theme state supplied by SystemThemeBridge (XDG Desktop Portal / QStyleHints).
    void setOsThemeState(std::optional<bool> osDarkMode, QColor const& osAccent);

    QString chromeMode() const { return m_state.chromeMode; }
    bool zeroChromeCommandBar() const { return m_state.zeroChromeCommandBar; }
    QString density() const { return m_state.density; }
    QString themeMode() const { return m_state.themeMode; }
    Q_INVOKABLE void setThemeMode(QString const& mode);
    Q_INVOKABLE void cycleThemeMode();
    QString themeAccent() const { return m_state.themeAccent; }
    QString themeGlassTint() const { return m_state.themeGlassTint; }
    QString themeInclude() const { return m_state.themeInclude; }
    bool darkMode() const { return m_state.darkMode; }
    QColor osAccent() const { return m_resolvedOsAccent; }
    QString glassMode() const { return m_state.glassMode; }
    bool glassAvailable() const { return m_state.glassAvailable; }
    QColor glassColor() const { return m_state.glassColor; }
    qreal glassOpacity() const { return m_state.glassOpacity; }
    QColor elevatedColor() const { return m_state.elevatedColor; }
    QColor popoverColor() const { return m_state.popoverColor; }
    QColor accent() const { return m_state.accent; }
    QColor accentText() const { return m_state.accentText; }
    QColor danger() const { return m_state.danger; }
    qreal workspaceTintAlpha() const { return m_state.workspaceTintAlpha; }
    QString fontFamily() const { return m_state.fontFamily; }

    int sidebarWidth() const { return m_state.sidebarWidth; }
    void setSidebarWidth(int width);

    bool sidebarCollapsed() const { return m_state.sidebarCollapsed; }
    void setSidebarCollapsed(bool collapsed);

    QString sidebarSide() const { return m_state.sidebarSide; }
    QString newTabPosition() const { return m_state.newTabPosition; }
    QString stackPopoverTrigger() const { return m_state.stackPopoverTrigger; }
    QString collapsedGroupShows() const { return m_state.collapsedGroupShows; }
    QString archiveAfter() const { return m_state.archiveAfter; }
    void setArchiveAfter(QString const& value);
    QString closeButtonBehavior() const { return m_state.closeButtonBehavior; }
    void setCloseButtonBehavior(QString const& value);
    bool showCloseOnActive() const { return m_state.showCloseOnActive; }
    void setShowCloseOnActive(bool show);
    QString essentialGlow() const { return m_state.essentialGlow; }
    void setEssentialGlow(QString const& mode);
    QString linkOpenPosition() const { return m_state.linkOpenPosition; }
    void setLinkOpenPosition(QString const& position);
    bool inheritFolder() const { return m_state.inheritFolder; }
    void setInheritFolder(bool inherit);

    QString windowControls() const { return m_state.windowControls; }
    QString effectiveWindowControls() const { return m_state.effectiveWindowControls; }
    int windowInset() const { return m_state.windowInset; }
    int windowRadius() const { return m_state.windowRadius; }
    QString motionMode() const { return m_state.motionMode; }
    bool mediaAutoPip() const { return m_state.mediaAutoPip; }
    void setMediaAutoPip(bool enabled);
    bool mediaMiniPlayer() const { return m_state.mediaMiniPlayer; }
    void setMediaMiniPlayer(bool enabled);
    bool mediaMpris() const { return m_state.mediaMpris; }
    void setMediaMpris(bool enabled);
    bool peekEnabled() const { return m_state.peekEnabled; }
    void setPeekEnabled(bool enabled);
    bool peekOpenExternalLinks() const { return m_state.peekOpenExternalLinks; }
    void setPeekOpenExternalLinks(bool enabled);

    QString fallbackBrowser() const { return m_state.fallbackBrowser; }
    void setFallbackBrowser(QString const& browser);
    QStringList fallbackDomains() const { return m_state.fallbackDomains; }
    bool fallbackAutoRedirect() const { return m_state.fallbackAutoRedirect; }
    void setFallbackAutoRedirect(bool enabled);
    Q_INVOKABLE bool setFallbackDomainEnabled(QString const& domain, bool enabled);

    QString toggleSidebarKey() const { return m_state.toggleSidebarKey; }
    QString workspacePrevKey() const { return m_state.workspacePrevKey; }
    QString workspaceNextKey() const { return m_state.workspaceNextKey; }

    Q_INVOKABLE void reload();
    Q_INVOKABLE int defaultSidebarWidthForDensity() const;

signals:
    void configChanged();
    void darkModeChanged();
    void sidebarWidthChanged();
    void sidebarCollapsedChanged();
    void configReloadWarning(QString const& message);

private:
    struct ConfigState {
        QString chromeMode { QStringLiteral("sidebar") };
        bool zeroChromeCommandBar { true };
        QString density { QStringLiteral("default") };
        QString themeMode { QStringLiteral("system") };
        bool themeModeExplicitInConfig { false };
        QString themeAccent { QStringLiteral("system") };
        bool themeAccentExplicitInConfig { false };
        std::optional<double> themeGlassOpacity;
        QString themeGlassTint;
        QString themeFontFamily;
        QString themeInclude;

        bool darkMode { true };
        QString glassMode { QStringLiteral("auto") };
        bool glassAvailable { false };

        // Theme colors (defaults populated per darkMode, overridden by theme.toml / [theme])
        QColor glassColor { QStringLiteral("#1E1D22") };
        qreal glassOpacity { 0.78 };
        QColor elevatedColor { QStringLiteral("#2B2A30") };
        QColor popoverColor { QStringLiteral("#262627") };
        QColor accent { QStringLiteral("#7AA2F7") };
        QColor accentText { QStringLiteral("#0B0D12") };
        QColor danger { QStringLiteral("#F26D6D") };
        qreal workspaceTintAlpha { 0.08 };
        QString fontFamily { QStringLiteral("Inter") };

        // Track explicit theme.toml / [theme] overrides so mode switching applies proper light/dark defaults first.
        bool hasThemeFileMode { false };
        QString themeFileMode;
        bool hasCustomGlassColor { false };
        bool hasCustomGlassOpacity { false };
        bool hasCustomElevatedColor { false };
        bool hasCustomPopoverColor { false };
        bool hasCustomAccent { false };
        bool hasCustomAccentText { false };
        bool hasCustomDanger { false };
        bool hasCustomWorkspaceTintAlpha { false };
        bool hasCustomFontFamily { false };

        int sidebarWidth { 308 };
        bool sidebarWidthExplicit { false };
        bool sidebarCollapsed { false };
        QString sidebarSide { QStringLiteral("left") };
        QString newTabPosition { QStringLiteral("bottom") };
        QString stackPopoverTrigger { QStringLiteral("click") };
        QString collapsedGroupShows { QStringLiteral("active") };
        QString archiveAfter { QStringLiteral("12h") };
        QString closeButtonBehavior { QStringLiteral("unload-then-close") };
        bool showCloseOnActive { false };
        QString essentialGlow { QStringLiteral("favicon") };
        QString linkOpenPosition { QStringLiteral("below-active") };
        bool inheritFolder { true };

        QString windowControls { QStringLiteral("auto") };
        QString effectiveWindowControls { QStringLiteral("none") };
        int windowInset { 6 };
        int windowRadius { 10 };
        QString motionMode { QStringLiteral("full") };
        bool mediaAutoPip { true };
        bool mediaMiniPlayer { true };
        bool mediaMpris { true };
        bool peekEnabled { true };
        bool peekOpenExternalLinks { true };

        QString fallbackBrowser { QStringLiteral("auto") };
        QStringList fallbackDomains;
        bool fallbackAutoRedirect { true };

        QString toggleSidebarKey { QStringLiteral("Ctrl+Shift+S") };
        QString workspacePrevKey { QStringLiteral("Ctrl+Alt+Left") };
        QString workspaceNextKey { QStringLiteral("Ctrl+Alt+Right") };
    };

    static int defaultSidebarWidthForDensityValue(QString const& density);
    static bool applyConfigToml(ConfigState& target, QString const& content, QString& errorOut);
    static bool applyThemeToml(
        ConfigState& target,
        QString const& content,
        QString const& baseDir,
        int includeDepth,
        QSet<QString>& visitedCanonicalPaths,
        QStringList& collectedIncludePaths,
        QString& errorOut);
    void recomputeDerivedState(ConfigState& target) const;
    void reloadInternal(bool preservePreviousOnError);
    void updateFileWatchers();

    QString m_configPath;
    QString m_themePath;
    QStringList m_includedThemePaths;
    bool m_watchFiles { false };
    bool m_hasLoadedSuccessfullyOnce { false };
    QFileSystemWatcher m_watcher;
    QTimer m_reloadDebounceTimer;
    bool m_lastConfigValid { true };
    QString m_lastConfigError;

    bool m_hasCapabilityOverride { false };
    bool m_compositorBlurSupported { false };
    bool m_isOffscreen { false };
    bool m_isTilingDesktop { false };

    std::optional<bool> m_osDarkMode;
    QColor m_osAccent;
    QColor m_resolvedOsAccent { QStringLiteral("#7AA2F7") };

    ConfigState m_state;
};

}
