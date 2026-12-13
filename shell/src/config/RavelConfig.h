#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QQmlEngine>
#include <QString>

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
    Q_PROPERTY(bool darkMode READ darkMode NOTIFY configChanged)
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

    // Loads configuration from explicit files (or safe defaults if files do not exist).
    void loadFromPaths(QString const& configPath, QString const& themePath, bool watchFiles = false);
    // Parses configuration directly from TOML strings (primarily for unit tests).
    // Returns false and falls back to safe defaults if configToml fails validation.
    bool loadFromTomlStrings(QString const& configToml, QString const& themeToml = QString());

    bool lastConfigValid() const { return m_lastConfigValid; }
    QString lastConfigError() const { return m_lastConfigError; }

    // Recomputes platform capabilities (Wayland blur availability & tiling WM detection)
    // once QGuiApplication is initialized.
    void refreshPlatformCapabilities();
    void setPlatformCapabilitiesForTesting(bool compositorBlurSupported, bool offscreen, bool tilingDesktop);

    QString chromeMode() const { return m_chromeMode; }
    bool zeroChromeCommandBar() const { return m_zeroChromeCommandBar; }
    QString density() const { return m_density; }
    bool darkMode() const { return m_darkMode; }
    QString glassMode() const { return m_glassMode; }
    bool glassAvailable() const { return m_glassAvailable; }
    QColor glassColor() const { return m_glassColor; }
    qreal glassOpacity() const { return m_glassOpacity; }
    QColor elevatedColor() const { return m_elevatedColor; }
    QColor popoverColor() const { return m_popoverColor; }
    QColor accent() const { return m_accent; }
    QColor accentText() const { return m_accentText; }
    QColor danger() const { return m_danger; }
    qreal workspaceTintAlpha() const { return m_workspaceTintAlpha; }
    QString fontFamily() const { return m_fontFamily; }

    int sidebarWidth() const { return m_sidebarWidth; }
    void setSidebarWidth(int width);

    bool sidebarCollapsed() const { return m_sidebarCollapsed; }
    void setSidebarCollapsed(bool collapsed);

    QString sidebarSide() const { return m_sidebarSide; }
    QString newTabPosition() const { return m_newTabPosition; }
    QString stackPopoverTrigger() const { return m_stackPopoverTrigger; }
    QString collapsedGroupShows() const { return m_collapsedGroupShows; }
    QString archiveAfter() const { return m_archiveAfter; }
    void setArchiveAfter(QString const& value);
    QString closeButtonBehavior() const { return m_closeButtonBehavior; }
    void setCloseButtonBehavior(QString const& value);
    bool showCloseOnActive() const { return m_showCloseOnActive; }
    void setShowCloseOnActive(bool show);

    QString windowControls() const { return m_windowControls; }
    QString effectiveWindowControls() const { return m_effectiveWindowControls; }
    int windowInset() const { return m_windowInset; }
    int windowRadius() const { return m_windowRadius; }
    QString motionMode() const { return m_motionMode; }
    bool mediaAutoPip() const { return m_mediaAutoPip; }
    void setMediaAutoPip(bool enabled);
    bool mediaMiniPlayer() const { return m_mediaMiniPlayer; }
    void setMediaMiniPlayer(bool enabled);
    bool mediaMpris() const { return m_mediaMpris; }
    void setMediaMpris(bool enabled);
    bool peekEnabled() const { return m_peekEnabled; }
    void setPeekEnabled(bool enabled);
    bool peekOpenExternalLinks() const { return m_peekOpenExternalLinks; }
    void setPeekOpenExternalLinks(bool enabled);
    QString toggleSidebarKey() const { return m_toggleSidebarKey; }
    QString workspacePrevKey() const { return m_workspacePrevKey; }
    QString workspaceNextKey() const { return m_workspaceNextKey; }

    Q_INVOKABLE void reload();
    Q_INVOKABLE int defaultSidebarWidthForDensity() const;

signals:
    void configChanged();
    void sidebarWidthChanged();
    void sidebarCollapsedChanged();

private:
    void resetToDefaults();
    bool applyConfigToml(QString const& content, QString& errorOut);
    void applyThemeToml(QString const& content, QString const& baseDir, int includeDepth);
    void recomputeDerivedState();
    void updateFileWatchers();

    QString m_configPath;
    QString m_themePath;
    bool m_watchFiles { false };
    QFileSystemWatcher m_watcher;
    bool m_lastConfigValid { true };
    QString m_lastConfigError;

    bool m_hasCapabilityOverride { false };
    bool m_compositorBlurSupported { false };
    bool m_isOffscreen { false };
    bool m_isTilingDesktop { false };

    QString m_chromeMode { QStringLiteral("sidebar") };
    bool m_zeroChromeCommandBar { true };
    QString m_density { QStringLiteral("default") };
    bool m_darkMode { true };
    QString m_glassMode { QStringLiteral("auto") };
    bool m_glassAvailable { false };

    // Theme colors (defaults populated per darkMode, overridden by theme.toml)
    QColor m_glassColor { QStringLiteral("#1E1D22") };
    qreal m_glassOpacity { 0.78 };
    QColor m_elevatedColor { QStringLiteral("#2B2A30") };
    QColor m_popoverColor { QStringLiteral("#262627") };
    QColor m_accent { QStringLiteral("#7AA2F7") };
    QColor m_accentText { QStringLiteral("#0B0D12") };
    QColor m_danger { QStringLiteral("#F26D6D") };
    qreal m_workspaceTintAlpha { 0.08 };
    QString m_fontFamily { QStringLiteral("Inter") };

    // Track explicit theme overrides so mode switching applies proper light/dark defaults first.
    bool m_hasCustomGlassColor { false };
    bool m_hasCustomGlassOpacity { false };
    bool m_hasCustomElevatedColor { false };
    bool m_hasCustomPopoverColor { false };
    bool m_hasCustomAccent { false };
    bool m_hasCustomAccentText { false };
    bool m_hasCustomDanger { false };
    bool m_hasCustomWorkspaceTintAlpha { false };

    int m_sidebarWidth { 308 };
    bool m_sidebarWidthExplicit { false };
    bool m_sidebarCollapsed { false };
    QString m_sidebarSide { QStringLiteral("left") };
    QString m_newTabPosition { QStringLiteral("bottom") };
    QString m_stackPopoverTrigger { QStringLiteral("click") };
    QString m_collapsedGroupShows { QStringLiteral("active") };
    QString m_archiveAfter { QStringLiteral("12h") };
    QString m_closeButtonBehavior { QStringLiteral("unload-then-close") };
    bool m_showCloseOnActive { false };

    QString m_windowControls { QStringLiteral("auto") };
    QString m_effectiveWindowControls { QStringLiteral("none") };
    int m_windowInset { 6 };
    int m_windowRadius { 10 };
    QString m_motionMode { QStringLiteral("full") };
    bool m_mediaAutoPip { true };
    bool m_mediaMiniPlayer { true };
    bool m_mediaMpris { true };
    bool m_peekEnabled { true };
    bool m_peekOpenExternalLinks { true };
    QString m_toggleSidebarKey { QStringLiteral("Ctrl+Shift+S") };
    QString m_workspacePrevKey { QStringLiteral("Ctrl+Alt+Left") };
    QString m_workspaceNextKey { QStringLiteral("Ctrl+Alt+Right") };
};

}
