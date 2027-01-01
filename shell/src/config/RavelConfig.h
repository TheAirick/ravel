#pragma once

#include "model/AgentMode.h"

#include "config/ConfigTomlEditor.h"
#include "config/ScrollingPolicy.h"

#include <QByteArray>
#include <QColor>
#include <QFileSystemWatcher>
#include <QList>
#include <QMap>
#include <QObject>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QWindow>

#include <functional>
#include <optional>

namespace Ravel {

// Tier-1 declarative configuration and theme singleton (~/.config/ravel/config.toml
// and ~/.config/ravel/theme.toml) with safe defaults, live QFileSystemWatcher reload,
// and atomic comment-preserving persistence.
class RavelConfig : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QString chromeMode READ chromeMode WRITE setChromeMode NOTIFY configChanged)
    Q_PROPERTY(bool zeroChromeCommandBar READ zeroChromeCommandBar NOTIFY configChanged)
    Q_PROPERTY(QString density READ density WRITE setDensity NOTIFY configChanged)
    Q_PROPERTY(QString themeMode READ themeMode WRITE setThemeMode NOTIFY configChanged)
    Q_PROPERTY(QString themeAccent READ themeAccent WRITE setThemeAccent NOTIFY configChanged)
    Q_PROPERTY(QString themeGlassTint READ themeGlassTint WRITE setThemeGlassTint NOTIFY configChanged)
    Q_PROPERTY(QString themeInclude READ themeInclude NOTIFY configChanged)
    Q_PROPERTY(bool darkMode READ darkMode NOTIFY darkModeChanged)
    Q_PROPERTY(QColor osAccent READ osAccent NOTIFY configChanged)
    Q_PROPERTY(QString glassMode READ glassMode WRITE setGlassMode NOTIFY configChanged)
    Q_PROPERTY(bool glassAvailable READ glassAvailable NOTIFY configChanged)
    Q_PROPERTY(QColor glassColor READ glassColor NOTIFY configChanged)
    Q_PROPERTY(qreal glassOpacity READ glassOpacity NOTIFY configChanged)
    Q_PROPERTY(QColor elevatedColor READ elevatedColor NOTIFY configChanged)
    Q_PROPERTY(QColor popoverColor READ popoverColor NOTIFY configChanged)
    Q_PROPERTY(bool hasCustomPopoverColor READ hasCustomPopoverColor NOTIFY configChanged)
    Q_PROPERTY(QColor accent READ accent NOTIFY configChanged)
    Q_PROPERTY(QColor accentText READ accentText NOTIFY configChanged)
    Q_PROPERTY(QColor danger READ danger NOTIFY configChanged)
    Q_PROPERTY(qreal workspaceTintAlpha READ workspaceTintAlpha NOTIFY configChanged)
    Q_PROPERTY(QString fontFamily READ fontFamily NOTIFY configChanged)
    Q_PROPERTY(QString uiFontFamily READ uiFontFamily NOTIFY configChanged)

    Q_PROPERTY(QString appIcon READ appIcon WRITE setAppIcon NOTIFY configChanged)
    Q_PROPERTY(bool appIconDesktop READ appIconDesktop WRITE setAppIconDesktop NOTIFY configChanged)
    Q_PROPERTY(QStringList appIconVariants READ appIconVariants CONSTANT)

    Q_PROPERTY(QString searchEngine READ searchEngine WRITE setSearchEngine NOTIFY configChanged)
    Q_PROPERTY(QString searchCustomUrl READ searchCustomUrl WRITE setSearchCustomUrl NOTIFY configChanged)
    Q_PROPERTY(QString searchEngineDisplayName READ searchEngineDisplayName NOTIFY configChanged)
    Q_PROPERTY(QString searchUrlTemplate READ searchUrlTemplate NOTIFY configChanged)
    Q_PROPERTY(bool searchCustomUrlValid READ searchCustomUrlValid NOTIFY configChanged)
    Q_PROPERTY(QString searchCustomUrlError READ searchCustomUrlError NOTIFY configChanged)
    Q_PROPERTY(QVariantList searchEnginePresets READ searchEnginePresets CONSTANT)

    Q_PROPERTY(int sidebarWidth READ sidebarWidth WRITE setSidebarWidth NOTIFY sidebarWidthChanged)
    Q_PROPERTY(bool sidebarCollapsed READ sidebarCollapsed WRITE setSidebarCollapsed NOTIFY sidebarCollapsedChanged)
    Q_PROPERTY(QString sidebarSide READ sidebarSide WRITE setSidebarSide NOTIFY configChanged)
    Q_PROPERTY(QString newTabPosition READ newTabPosition WRITE setNewTabPosition NOTIFY configChanged)
    Q_PROPERTY(QString stackPopoverTrigger READ stackPopoverTrigger WRITE setStackPopoverTrigger NOTIFY configChanged)
    Q_PROPERTY(QString collapsedGroupShows READ collapsedGroupShows WRITE setCollapsedGroupShows NOTIFY configChanged)
    Q_PROPERTY(QString archiveAfter READ archiveAfter WRITE setArchiveAfter NOTIFY configChanged)
    Q_PROPERTY(QString closeButtonBehavior READ closeButtonBehavior WRITE setCloseButtonBehavior NOTIFY configChanged)
    Q_PROPERTY(bool showCloseOnActive READ showCloseOnActive WRITE setShowCloseOnActive NOTIFY configChanged)
    Q_PROPERTY(QString essentialGlow READ essentialGlow WRITE setEssentialGlow NOTIFY configChanged)
    Q_PROPERTY(QString linkOpenPosition READ linkOpenPosition WRITE setLinkOpenPosition NOTIFY configChanged)
    Q_PROPERTY(bool switchOnMiddleClick READ switchOnMiddleClick WRITE setSwitchOnMiddleClick NOTIFY configChanged)
    Q_PROPERTY(bool inheritFolder READ inheritFolder WRITE setInheritFolder NOTIFY configChanged)
    Q_PROPERTY(bool tabHoverCards READ tabHoverCards WRITE setTabHoverCards NOTIFY configChanged)
    Q_PROPERTY(QString newTabPage READ newTabPage WRITE setNewTabPage NOTIFY configChanged)
    Q_PROPERTY(QString newTabUrl READ newTabUrl WRITE setNewTabUrl NOTIFY configChanged)
    Q_PROPERTY(bool newTabUrlValid READ newTabUrlValid NOTIFY configChanged)
    Q_PROPERTY(QString newTabUrlError READ newTabUrlError NOTIFY configChanged)
    Q_PROPERTY(QString startPageLayout READ startPageLayout WRITE setStartPageLayout NOTIFY configChanged)
    Q_PROPERTY(bool startPageShortcutLabels READ startPageShortcutLabels WRITE setStartPageShortcutLabels NOTIFY configChanged)
    Q_PROPERTY(QString startPageShortcuts READ startPageShortcuts WRITE setStartPageShortcuts NOTIFY configChanged)

    Q_PROPERTY(bool lifecycleEnabled READ lifecycleEnabled WRITE setLifecycleEnabled NOTIFY configChanged)
    Q_PROPERTY(QString lifecycleFreezeAfter READ lifecycleFreezeAfter WRITE setLifecycleFreezeAfter NOTIFY configChanged)
    Q_PROPERTY(QString lifecycleDiscardAfter READ lifecycleDiscardAfter WRITE setLifecycleDiscardAfter NOTIFY configChanged)
    Q_PROPERTY(bool lifecyclePsiDiscard READ lifecyclePsiDiscard WRITE setLifecyclePsiDiscard NOTIFY configChanged)
    Q_PROPERTY(QString lifecyclePsiLevel READ lifecyclePsiLevel WRITE setLifecyclePsiLevel NOTIFY configChanged)
    Q_PROPERTY(int lifecyclePsiStallMs READ lifecyclePsiStallMs WRITE setLifecyclePsiStallMs NOTIFY configChanged)
    Q_PROPERTY(bool lifecycleExemptPinned READ lifecycleExemptPinned WRITE setLifecycleExemptPinned NOTIFY configChanged)
    Q_PROPERTY(bool lifecycleExemptAudio READ lifecycleExemptAudio WRITE setLifecycleExemptAudio NOTIFY configChanged)
    // RAV-48: true when an explicit `exempt_pinned = true` is being treated as "pinned tabs and
    // Essentials freeze" (design §3.2); Settings shows a one-time note about it (step 4).
    Q_PROPERTY(bool lifecycleExemptPinnedMigrated READ lifecycleExemptPinnedMigrated NOTIFY configChanged)
    Q_PROPERTY(bool lifecycleNotificationsDoze READ lifecycleNotificationsDoze WRITE setLifecycleNotificationsDoze NOTIFY configChanged)
    Q_PROPERTY(QString lifecycleMemoryBudget READ lifecycleMemoryBudget WRITE setLifecycleMemoryBudget NOTIFY configChanged)
    Q_PROPERTY(QString lifecycleAutoMemoryBudgetLabel READ lifecycleAutoMemoryBudgetLabel CONSTANT)
    // RAV-48 step 4: true while config.toml still has an explicit exempt_pinned or discard_after.
    Q_PROPERTY(bool lifecycleHasLegacyKeys READ lifecycleHasLegacyKeys NOTIFY configChanged)

    Q_PROPERTY(bool paletteEnabled READ paletteEnabled WRITE setPaletteEnabled NOTIFY configChanged)
    Q_PROPERTY(QString paletteProvider READ paletteProvider WRITE setPaletteProvider NOTIFY configChanged)
    Q_PROPERTY(bool paletteDisableBuiltinWhenExternal READ paletteDisableBuiltinWhenExternal WRITE setPaletteDisableBuiltinWhenExternal NOTIFY configChanged)
    Q_PROPERTY(QString paletteShortcut READ paletteShortcut WRITE setPaletteShortcut NOTIFY configChanged)
    Q_PROPERTY(QString effectivePaletteProvider READ effectivePaletteProvider NOTIFY configChanged)
    Q_PROPERTY(bool builtinPaletteActive READ builtinPaletteActive NOTIFY configChanged)

    Q_PROPERTY(bool actionsEnabled READ actionsEnabled WRITE setActionsEnabled NOTIFY configChanged)
    Q_PROPERTY(QStringList actionsDisabled READ actionsDisabled NOTIFY configChanged)

    Q_PROPERTY(bool credentialsEnabled READ credentialsEnabled WRITE setCredentialsEnabled NOTIFY configChanged)
    Q_PROPERTY(QString credentialsProvider READ credentialsProvider WRITE setCredentialsProvider NOTIFY configChanged)
    Q_PROPERTY(bool credentialsInlinePopup READ credentialsInlinePopup WRITE setCredentialsInlinePopup NOTIFY configChanged)
    Q_PROPERTY(bool credentialsFillTotp READ credentialsFillTotp WRITE setCredentialsFillTotp NOTIFY configChanged)

    Q_PROPERTY(QString windowControls READ windowControls WRITE setWindowControls NOTIFY configChanged)
    Q_PROPERTY(QString effectiveWindowControls READ effectiveWindowControls NOTIFY configChanged)
    Q_PROPERTY(bool tilingDesktop READ isTilingDesktop NOTIFY configChanged)
    Q_PROPERTY(int windowInset READ windowInset WRITE setWindowInset NOTIFY configChanged)
    Q_PROPERTY(int windowRadius READ windowRadius WRITE setWindowRadius NOTIFY configChanged)
    Q_PROPERTY(QString motionMode READ motionMode WRITE setMotionMode NOTIFY configChanged)
    // RAV-53: what Motion.qml actually runs: "full" | "reduced" | "off" ("system" resolved
    // from the desktop's reduce-animations setting, live).
    Q_PROPERTY(QString effectiveMotionMode READ effectiveMotionMode NOTIFY configChanged)
    // RAV-53: true when the desktop asks for fewer animations (GNOME enable-animations = false,
    // KDE AnimationDurationFactor = 0). Settings shows it under System.
    Q_PROPERTY(bool desktopReducesMotion READ desktopReducesMotion NOTIFY configChanged)
    Q_PROPERTY(QString motionBounce READ motionBounce WRITE setMotionBounce NOTIFY configChanged)
    Q_PROPERTY(bool scrollingSmooth READ scrollingSmooth WRITE setScrollingSmooth NOTIFY configChanged)
    Q_PROPERTY(bool effectiveSmoothScrolling READ effectiveSmoothScrolling NOTIFY configChanged)
    Q_PROPERTY(bool mediaAutoPip READ mediaAutoPip WRITE setMediaAutoPip NOTIFY configChanged)
    Q_PROPERTY(bool mediaMiniPlayer READ mediaMiniPlayer WRITE setMediaMiniPlayer NOTIFY configChanged)
    Q_PROPERTY(bool mediaMpris READ mediaMpris WRITE setMediaMpris NOTIFY configChanged)
    // RAV-62: the sidebar player across Spaces.
    Q_PROPERTY(bool mediaHideWhenWatching READ mediaHideWhenWatching WRITE setMediaHideWhenWatching NOTIFY configChanged)
    Q_PROPERTY(QString mediaPlayingElsewhere READ mediaPlayingElsewhere WRITE setMediaPlayingElsewhere NOTIFY configChanged)
    Q_PROPERTY(QString mediaPausedElsewhere READ mediaPausedElsewhere WRITE setMediaPausedElsewhere NOTIFY configChanged)
    Q_PROPERTY(QString mediaLeftPaused READ mediaLeftPaused WRITE setMediaLeftPaused NOTIFY configChanged)
    Q_PROPERTY(QString mediaKeepPaused READ mediaKeepPaused WRITE setMediaKeepPaused NOTIFY configChanged)
    Q_PROPERTY(bool peekEnabled READ peekEnabled WRITE setPeekEnabled NOTIFY configChanged)
    Q_PROPERTY(bool peekOpenExternalLinks READ peekOpenExternalLinks WRITE setPeekOpenExternalLinks NOTIFY configChanged)
    Q_PROPERTY(bool peekNewTabLinks READ peekNewTabLinks WRITE setPeekNewTabLinks NOTIFY configChanged)
    Q_PROPERTY(QString peekPinnedLinks READ peekPinnedLinks WRITE setPeekPinnedLinks NOTIFY configChanged)
    Q_PROPERTY(QString peekTabLinks READ peekTabLinks WRITE setPeekTabLinks NOTIFY configChanged)
    Q_PROPERTY(QVariantMap peekSiteOverrides READ peekSiteOverridesVariant NOTIFY configChanged)

    Q_PROPERTY(QString fallbackBrowser READ fallbackBrowser WRITE setFallbackBrowser NOTIFY configChanged)
    Q_PROPERTY(QStringList fallbackDomains READ fallbackDomains NOTIFY configChanged)
    Q_PROPERTY(bool fallbackAutoRedirect READ fallbackAutoRedirect WRITE setFallbackAutoRedirect NOTIFY configChanged)

    Q_PROPERTY(QString toggleSidebarKey READ toggleSidebarKey NOTIFY configChanged)
    Q_PROPERTY(QString workspacePrevKey READ workspacePrevKey NOTIFY configChanged)
    Q_PROPERTY(QString workspaceNextKey READ workspaceNextKey NOTIFY configChanged)

    // Declarative Per-Site Boosts & Built-in Vim Link Hints (RAV-12)
    Q_PROPERTY(bool boostsEnabled READ boostsEnabled WRITE setBoostsEnabled NOTIFY configChanged)
    Q_PROPERTY(bool boostsAllowJs READ boostsAllowJs WRITE setBoostsAllowJs NOTIFY configChanged)
    Q_PROPERTY(QStringList boostsDisabledDomains READ boostsDisabledDomains NOTIFY configChanged)
    Q_PROPERTY(bool vimEnabled READ vimEnabled WRITE setVimEnabled NOTIFY configChanged)
    Q_PROPERTY(QString vimHintChars READ vimHintChars NOTIFY configChanged)

    // Native Reader Mode appearance (RAV-45)
    Q_PROPERTY(QString readerTheme READ readerTheme WRITE setReaderTheme NOTIFY configChanged)
    Q_PROPERTY(QString readerFont READ readerFont WRITE setReaderFont NOTIFY configChanged)
    Q_PROPERTY(int readerFontSize READ readerFontSize WRITE setReaderFontSize NOTIFY configChanged)
    Q_PROPERTY(int readerMaxWidth READ readerMaxWidth WRITE setReaderMaxWidth NOTIFY configChanged)
    Q_PROPERTY(qreal readerLineHeight READ readerLineHeight WRITE setReaderLineHeight NOTIFY configChanged)

    // Offline ad, tracker, and cookie-banner blocking (RAV-71)
    Q_PROPERTY(bool privacyBlockAdsAndTrackers READ privacyBlockAdsAndTrackers WRITE setPrivacyBlockAdsAndTrackers NOTIFY configChanged)
    Q_PROPERTY(bool privacyHideCookiePopups READ privacyHideCookiePopups WRITE setPrivacyHideCookiePopups NOTIFY configChanged)
    Q_PROPERTY(bool privacyUpdateListsDaily READ privacyUpdateListsDaily WRITE setPrivacyUpdateListsDaily NOTIFY configChanged)
    Q_PROPERTY(QStringList privacyAllowedSites READ privacyAllowedSites NOTIFY configChanged)

    // Opt-in local automation & per-Space access policy (RAV-37)
    Q_PROPERTY(bool automationEnabled READ automationEnabled WRITE setAutomationEnabled NOTIFY configChanged)
    // RAV-48 step 5: [rules] (read-only here; edited by hand in config.toml).
    Q_PROPERTY(bool rulesEnabled READ rulesEnabled NOTIFY configChanged)
    Q_PROPERTY(bool rulesAllowRun READ rulesAllowRun NOTIFY configChanged)
    Q_PROPERTY(QStringList rulesEditor READ rulesEditor NOTIFY configChanged)
    Q_PROPERTY(bool automationSpaceEnabled READ automationSpaceEnabled WRITE setAutomationSpaceEnabled NOTIFY configChanged)
    Q_PROPERTY(bool automationSpaceEffectiveEnabled READ automationSpaceEffectiveEnabled NOTIFY configChanged)
    Q_PROPERTY(QString automationDefaultTrust READ automationDefaultTrust WRITE setAutomationDefaultTrust NOTIFY configChanged)
    Q_PROPERTY(bool automationAllowAgentAuth READ automationAllowAgentAuth NOTIFY configChanged)
    Q_PROPERTY(QStringList automationUploadFolders READ automationUploadFolders NOTIFY configChanged)
    Q_PROPERTY(int automationRevision READ automationRevision NOTIFY configChanged)

    // Persistence & theme-file transparency properties (RAV-33)
    Q_PROPERTY(QString configFilePath READ configFilePath NOTIFY persistenceStateChanged)
    Q_PROPERTY(QString configFileDisplayPath READ configFileDisplayPath NOTIFY persistenceStateChanged)
    Q_PROPERTY(QString configDirDisplayPath READ configDirDisplayPath NOTIFY persistenceStateChanged)
    Q_PROPERTY(QString saveState READ saveState NOTIFY persistenceStateChanged)
    Q_PROPERTY(QString saveStateMessage READ saveStateMessage NOTIFY persistenceStateChanged)
    Q_PROPERTY(bool readOnlyConfig READ readOnlyConfig NOTIFY persistenceStateChanged)
    Q_PROPERTY(bool configEditable READ configEditable NOTIFY persistenceStateChanged)
    Q_PROPERTY(QString lastConfigError READ lastConfigError NOTIFY persistenceStateChanged)
    // Unknown config.toml entries ignored on the last successful load ("reader.future_key", "[future]").
    Q_PROPERTY(QStringList configWarnings READ configWarnings NOTIFY persistenceStateChanged)
    Q_PROPERTY(QString lastThemeError READ lastThemeError NOTIFY configChanged)
    Q_PROPERTY(QString themeFilePath READ themeFilePath NOTIFY configChanged)
    Q_PROPERTY(QVariantMap themeFileValues READ themeFileValues NOTIFY configChanged)
    Q_PROPERTY(bool themeGlassOpacityExplicit READ themeGlassOpacityExplicit NOTIFY configChanged)
    Q_PROPERTY(bool themeGlassTintExplicit READ themeGlassTintExplicit NOTIFY configChanged)
    Q_PROPERTY(bool themeAccentExplicit READ themeAccentExplicit NOTIFY configChanged)
    Q_PROPERTY(bool themeModeExplicit READ themeModeExplicit NOTIFY configChanged)
    Q_PROPERTY(bool glassRestartRequired READ glassRestartRequired NOTIFY configChanged)

public:
    explicit RavelConfig(bool autoLoadFromDisk, QObject* parent = nullptr);
    ~RavelConfig() override = default;

    static RavelConfig* instance();
    // config.toml's top-level sections, in Rust's order (checked by ravel-config-parity-tests).
    static QStringList knownConfigSections();
    static RavelConfig* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultConfigPath();
    static QString defaultThemePath();
    static QString normalizeFallbackDomainPattern(QString const& raw, bool* ok = nullptr);
    static QString extractFallbackDomainFromUserInput(QString const& raw, bool* ok = nullptr);
    static QString normalizeSpaceAutomationKey(QString const& raw, bool* ok = nullptr);
    static QString slugifySpaceName(QString const& raw);
    static QString normalizeAutomationDomainPattern(QString const& raw, bool* ok = nullptr);
    static QString extractAutomationDomainFromUserInput(QString const& raw, bool* ok = nullptr);
    static QStringList defaultAutomationUploadFolders();
    static QString normalizeAutomationUploadFolderPattern(QString const& raw, bool* ok = nullptr);
    static QString normalizeBoostDomain(QString const& raw, bool* ok = nullptr);
    static QString extractBoostDomainFromUserInput(QString const& raw, bool* ok = nullptr);
    static QString normalizePrivacySitePattern(QString const& raw, bool* ok = nullptr);
    static QString extractPrivacySiteFromUserInput(QString const& raw, bool* ok = nullptr);
    static QString siteHostForPrivacyUrl(QString const& urlStr);
    static bool isValidPeekLinkTarget(QString const& value);
    static QString normalizePeekSiteKey(QString const& raw, bool* ok = nullptr);
    static QString registrableDomainForUrl(QString const& urlStr);
    static bool isCrossSiteWebNavigation(QString const& sourceUrl, QString const& targetUrl);
    static bool isLikelyAuthOrOAuthUrl(QString const& urlStr);
    static QString unwrapCrossSiteRedirectWrapper(QString const& sourceUrl, QString const& targetUrl);
    static QString normalizeVimHintChars(QString const& raw, bool* ok = nullptr);
    static bool isValidAutomationTrust(QString const& trust);
    static bool isValidLoginsMode(QString const& mode);
    static bool isAutomationSpaceKey(QString const& spaceKey);
    static bool isValidWebMode(QString const& mode);
    static bool isValidSearchEngine(QString const& engine);
    static bool isValidAppIcon(QString const& variant);
    static bool isValidSearchCustomUrl(QString const& url, QString* outError = nullptr);
    static QString searchEngineDisplayNameFor(QString const& engine);
    static QString searchTemplateForEngine(QString const& engine, QString const& customUrl = QString());
    static QString searchUrlForQuery(QString const& rawQuery, QString const& searchTemplate);
    static QString searchActionLabelFor(
        QString const& engine,
        QString const& customUrl,
        QString const& rawQuery,
        int maxQueryChars = 24);
    Q_INVOKABLE static QString normalizeSearchQuery(QString const& rawText, int maxChars = 2048);
    Q_INVOKABLE static QString shortenForLabel(QString const& rawText, int maxChars);
    Q_INVOKABLE static QString extractNavigableWebUrl(QString const& rawText);
    Q_INVOKABLE static QString formatOpenAddressLabel(QString const& rawUrl, int maxChars = 28);
    // FIX-04 (L4-79): Fixed-point paste sanitizer for address bars (strips C0/DEL/C1/BiDi/ALM/
    // Unicode line separators, nested javascript:/vbscript: prefixes, and blocks pasted file://
    // or executable data: URIs).
    Q_INVOKABLE static QString sanitizePastedAddress(QString const& raw);
    // Strips C0/DEL/C1/BiDi/ALM/Unicode line separators unconditionally on every address edit.
    Q_INVOKABLE static QString stripAddressControlChars(QString const& raw);
    // FIX-04 (ROUTE-01): Returns true for local paths (/..., ~/..., ./...), schemeless
    // user:pass@host credentials, or non-web scheme:// URIs that must NEVER leak to a search engine.
    Q_INVOKABLE static bool isSensitiveNonSearchInput(QString const& raw);
    // Single source of truth for QML/JS (StartSuggestions.js) mirroring classifyTypedText().
    Q_INVOKABLE static QVariantMap classifyTypedInput(QString const& raw);

    // RAV-223: the one rule for what typed text means, used by the address bar, the command palette,
    // the address box, the start page and Mini Ravel. Enter goes to an Address and searches for the
    // rest; Unclear text ("file.txt") could be an address, so "Go to" is offered after the search.
    // InternalAddress is written-out file:, data:, ravel: or about: text: it opens from the address
    // bar, but is never offered as a place to go to.
    enum class TypedTextKind {
        Search,
        Unclear,
        Address,
        InternalAddress,
    };
    struct TypedText {
        TypedTextKind kind { TypedTextKind::Search };
        QString url; // where the text leads as an address; empty for Search
    };
    static TypedText judgeTypedText(QString const& rawInput);
    // "Go to theverge.com" for a judgeTypedText() address. A long site name loses its start, never its
    // ending, which says whose site it is. `plainName`, when given, gets the site's plain (xn--)
    // spelling if the label shows it in another alphabet, else nothing; `shownSite` gets the site as it
    // stands in the label, so a row that is too narrow can keep its ending too.
    static QString goToAddressLabel(QString const& url, int maxChars = 60, QString* plainName = nullptr, QString* shownSite = nullptr);
    static QString resolveAddressInput(QString const& rawInput, QString const& searchTemplate);

    struct PrivacySettings {
        bool blockAdsAndTrackers { true };
        bool hideCookiePopups { true };
        bool updateListsDaily { false };
        QStringList allowedSites;

        bool operator==(PrivacySettings const& other) const = default;
    };

    static PrivacySettings loadPrivacySettingsFromFile(QString const& configPath);

    struct SpaceAutomationPolicy {
        std::optional<QString> trust; // "off" | "read-only" | "full-control"
        bool allowAgentAuth { false };
        bool sharedOnly { false };
        bool allowSilentUpload { false };
        QStringList allowedDomains;
        std::optional<QString> logins; // "shared" | "sandboxed"
        std::optional<AgentMode> agentMode;
        std::optional<QString> web; // "allowed-only" | "public" (RAV-49)

        bool operator==(SpaceAutomationPolicy const& other) const = default;
    };

    // Loads configuration from explicit files (or safe defaults if files do not exist).
    void loadFromPaths(QString const& configPath, QString const& themePath, bool watchFiles = false);
    // Parses configuration directly from TOML strings (primarily for unit tests).
    // Returns false and falls back to safe defaults if configToml fails validation.
    bool loadFromTomlStrings(QString const& configToml, QString const& themeToml = QString());

    // Persistence controls (defaults to false so unit/verify/smoke runs never touch live user config).
    void setPersistenceEnabled(bool enabled);
    bool persistenceEnabled() const { return m_persistenceEnabled; }
    void setStartupAlphaBuffer(bool enabled);

    bool lastConfigValid() const { return m_lastConfigValid; }
    QString lastConfigError() const { return m_lastConfigError; }
    QStringList configWarnings() const { return m_configWarnings; }
    QString lastThemeError() const { return m_lastThemeError; }
    QStringList watchedDirectoriesForTesting() const { return m_watcher.directories(); }
    QStringList watchedFilesForTesting() const { return m_watcher.files(); }

    // Recomputes platform capabilities (Wayland blur availability & tiling WM detection)
    // once QGuiApplication is initialized.
    void refreshPlatformCapabilities();
    void setPlatformCapabilitiesForTesting(bool compositorBlurSupported, bool offscreen, bool tilingDesktop);

    // Applies OS theme state supplied by SystemThemeBridge (XDG Desktop Portal / QStyleHints).
    void setOsThemeState(std::optional<bool> osDarkMode, QColor const& osAccent);
    // RAV-53: the desktop's "enable animations" switch (std::nullopt = unknown, treated as on).
    // Supplied by SystemThemeBridge (portal org.gnome.desktop.interface enable-animations,
    // KDE kdeglobals AnimationDurationFactor).
    void setOsAnimationsEnabled(std::optional<bool> enabled);
    std::optional<bool> osAnimationsEnabled() const { return m_osAnimationsEnabled; }
    static bool isValidMotionMode(QString const& mode);
    static bool isValidMotionBounce(QString const& bounce);
    // RAV-62: media.playing_elsewhere "follow" | "stay" | "pause"; media.paused_elsewhere "stay" |
    // "follow"; media.left_paused "show" | "hide"; media.keep_paused "dismissed" | "1h" | "1d" | "off".
    static bool isValidMediaPlayingElsewhere(QString const& v);
    static bool isValidMediaPausedElsewhere(QString const& v);
    static bool isValidMediaLeftPaused(QString const& value);
    static bool isValidMediaKeepPaused(QString const& v);
    // Updates the top auto-detected external OS launcher ID used when `[palette] provider = "auto"`.
    void setTopDetectedPaletteLauncher(QString const& launcherId);
    static bool isValidPaletteProvider(QString const& provider);
    static bool isExternalPaletteProvider(QString const& provider);
    static bool isValidCredentialsProvider(QString const& provider);

    bool allowCustomQml() const { return m_state.allowCustomQml; }
    QString chromeMode() const { return m_state.chromeMode; }
    Q_INVOKABLE void setChromeMode(QString const& mode);
    bool zeroChromeCommandBar() const { return m_state.zeroChromeCommandBar; }
    QString density() const { return m_state.density; }
    Q_INVOKABLE void setDensity(QString const& density);
    QString themeMode() const { return m_state.themeMode; }
    Q_INVOKABLE void setThemeMode(QString const& mode);
    Q_INVOKABLE void cycleThemeMode();
    QString themeAccent() const { return m_state.themeAccent; }
    Q_INVOKABLE void setThemeAccent(QString const& accent);
    QString themeGlassTint() const { return m_state.themeGlassTint; }
    Q_INVOKABLE void setThemeGlassTint(QString const& tint);
    Q_INVOKABLE void setThemeGlassOpacity(qreal opacity);
    QString themeInclude() const { return m_state.themeInclude; }
    bool darkMode() const { return m_state.darkMode; }
    QColor osAccent() const { return m_state.resolvedOsAccent; }
    QString glassMode() const { return m_state.glassMode; }
    Q_INVOKABLE void setGlassMode(QString const& mode);
    bool glassAvailable() const { return m_state.glassAvailable; }
    QColor glassColor() const { return m_state.glassColor; }
    qreal glassOpacity() const { return m_state.glassOpacity; }
    QColor elevatedColor() const { return m_state.elevatedColor; }
    QColor popoverColor() const { return m_state.popoverColor; }
    bool hasCustomPopoverColor() const { return m_state.hasCustomPopoverColor; }
    QColor accent() const { return m_state.accent; }
    QColor accentText() const { return m_state.accentText; }
    QColor danger() const { return m_state.danger; }
    qreal workspaceTintAlpha() const { return m_state.workspaceTintAlpha; }
    QString fontFamily() const { return m_state.fontFamily; }
    // RAV-195: the font Ravel's text is really drawn in: the person's own setting if this system has
    // that font, else the bundled Inter. The shell sets the resolver (UiFont.h), which gets an empty
    // name when no font is set; without a resolver this is fontFamily.
    QString uiFontFamily() const
    {
        if (!m_uiFontResolver)
            return m_state.fontFamily;
        bool const chosen = m_state.hasCustomFontFamily || !m_state.themeFontFamily.isEmpty();
        return m_uiFontResolver(chosen ? m_state.fontFamily : QString());
    }
    // Call before the QML is loaded: it doesn't announce a change.
    void setUiFontResolver(std::function<QString(QString const&)> resolver) { m_uiFontResolver = std::move(resolver); }

    QString appIcon() const { return m_state.appIcon; }
    Q_INVOKABLE void setAppIcon(QString const& variant);
    bool appIconDesktop() const { return m_state.appIconDesktop; }
    Q_INVOKABLE void setAppIconDesktop(bool enabled);
    static QStringList appIconVariants();

    QString searchEngine() const { return m_state.searchEngine; }
    Q_INVOKABLE void setSearchEngine(QString const& engine);
    QString searchCustomUrl() const { return m_state.searchCustomUrl; }
    Q_INVOKABLE bool setSearchCustomUrl(QString const& url);
    QString searchEngineDisplayName() const;
    QString searchUrlTemplate() const;
    bool searchCustomUrlValid() const;
    QString searchCustomUrlError() const;
    Q_INVOKABLE QString validateSearchCustomUrl(QString const& url) const;
    Q_INVOKABLE QVariantList searchEnginePresets() const;
    Q_INVOKABLE QString searchUrlForQuery(QString const& rawQuery) const;
    Q_INVOKABLE QString searchActionLabel(QString const& rawQuery, int maxQueryChars = 24) const;
    Q_INVOKABLE QString resolveAddressInput(QString const& rawInput) const;
    Q_INVOKABLE static QString displayHostForUrl(QString const& rawUrl);
    Q_INVOKABLE static QVariantMap urlDisplayParts(QString const& rawUrl);

    int sidebarWidth() const { return m_state.sidebarWidth; }
    void setSidebarWidth(int width);

    bool sidebarCollapsed() const { return m_state.sidebarCollapsed; }
    void setSidebarCollapsed(bool collapsed);

    QString sidebarSide() const { return m_state.sidebarSide; }
    Q_INVOKABLE void setSidebarSide(QString const& side);
    QString newTabPosition() const { return m_state.newTabPosition; }
    Q_INVOKABLE void setNewTabPosition(QString const& position);
    QString stackPopoverTrigger() const { return m_state.stackPopoverTrigger; }
    Q_INVOKABLE void setStackPopoverTrigger(QString const& trigger);
    QString collapsedGroupShows() const { return m_state.collapsedGroupShows; }
    Q_INVOKABLE void setCollapsedGroupShows(QString const& mode);
    QString archiveAfter() const { return m_state.archiveAfter; }
    Q_INVOKABLE void setArchiveAfter(QString const& value);
    QString closeButtonBehavior() const { return m_state.closeButtonBehavior; }
    Q_INVOKABLE void setCloseButtonBehavior(QString const& value);
    bool showCloseOnActive() const { return m_state.showCloseOnActive; }
    Q_INVOKABLE void setShowCloseOnActive(bool show);
    QString essentialGlow() const { return m_state.essentialGlow; }
    Q_INVOKABLE void setEssentialGlow(QString const& mode);
    QString linkOpenPosition() const { return m_state.linkOpenPosition; }
    Q_INVOKABLE void setLinkOpenPosition(QString const& position);
    bool switchOnMiddleClick() const { return m_state.switchOnMiddleClick; }
    Q_INVOKABLE void setSwitchOnMiddleClick(bool enabled);
    bool inheritFolder() const { return m_state.inheritFolder; }
    Q_INVOKABLE void setInheritFolder(bool inherit);
    bool tabHoverCards() const { return m_state.tabHoverCards; }
    Q_INVOKABLE void setTabHoverCards(bool enabled);
    QString newTabPage() const { return m_state.newTabPage; }
    Q_INVOKABLE void setNewTabPage(QString const& page);
    QString newTabUrl() const { return m_state.newTabUrl; }
    Q_INVOKABLE bool setNewTabUrl(QString const& url);
    bool newTabUrlValid() const;
    QString newTabUrlError() const;
    Q_INVOKABLE QString validateNewTabUrl(QString const& url) const;
    static QString normalizeNewTabUrl(QString const& raw, QString* errorOut = nullptr);
    QString startPageLayout() const { return m_state.startPageLayout; }
    Q_INVOKABLE void setStartPageLayout(QString const& layout);
    bool startPageShortcutLabels() const { return m_state.startPageShortcutLabels; }
    Q_INVOKABLE void setStartPageShortcutLabels(bool show);
    QString startPageShortcuts() const { return m_state.startPageShortcuts; }
    Q_INVOKABLE void setStartPageShortcuts(QString const& shortcuts);

    bool lifecycleEnabled() const { return m_state.lifecycleEnabled; }
    Q_INVOKABLE void setLifecycleEnabled(bool enabled);
    QString lifecycleFreezeAfter() const { return m_state.lifecycleFreezeAfter; }
    Q_INVOKABLE void setLifecycleFreezeAfter(QString const& value);
    QString lifecycleDiscardAfter() const { return m_state.lifecycleDiscardAfter; }
    Q_INVOKABLE void setLifecycleDiscardAfter(QString const& value);
    bool lifecyclePsiDiscard() const { return m_state.lifecyclePsiDiscard; }
    Q_INVOKABLE void setLifecyclePsiDiscard(bool enabled);
    QString lifecyclePsiLevel() const { return m_state.lifecyclePsiLevel; }
    Q_INVOKABLE void setLifecyclePsiLevel(QString const& level);
    int lifecyclePsiStallMs() const { return m_state.lifecyclePsiStallMs; }
    Q_INVOKABLE void setLifecyclePsiStallMs(int stallMs);
    bool lifecycleExemptPinned() const { return m_state.lifecycleExemptPinned; }
    Q_INVOKABLE void setLifecycleExemptPinned(bool exempt);
    bool lifecycleExemptAudio() const { return m_state.lifecycleExemptAudio; }
    Q_INVOKABLE void setLifecycleExemptAudio(bool exempt);
    // RAV-48 sleep levels: `[lifecycle] notifications_doze` and the per-kind tables
    // `[lifecycle.essentials|pinned|today]` with `sleep` and `unload_after`. Empty = not set
    // (the built-in default applies). `kind` is "essentials", "pinned" or "today".
    bool lifecycleNotificationsDoze() const { return m_state.lifecycleNotificationsDoze; }
    Q_INVOKABLE QString lifecycleKindSleep(QString const& kind) const;
    Q_INVOKABLE QString lifecycleKindUnloadAfter(QString const& kind) const;
    Q_INVOKABLE void setLifecycleNotificationsDoze(bool doze);
    QString lifecycleMemoryBudget() const { return m_state.lifecycleMemoryBudget; }
    Q_INVOKABLE void setLifecycleMemoryBudget(QString const& value);
    QString lifecycleAutoMemoryBudgetLabel() const;
    static std::optional<quint64> parseMemoryBudgetMib(QString const& value);
    static bool isValidMemoryBudget(QString const& value);
    static quint64 autoMemoryBudgetBytes(quint64 memTotalBytes);
    static quint64 readSystemMemTotalBytes();
    static QString formatMemoryBudgetLabel(quint64 bytes);
    // RAV-48 step 4 (Settings → Performance, the group Sleep menus): writes [lifecycle.<kind>]
    // `sleep` and `unload_after`. level "" removes both keys (Ravel's default applies again);
    // unload_after is only kept with "unload" ("" = the kind's built-in time). The first write also
    // migrates the legacy keys (migrateLegacyLifecycleKeys). Returns whether anything changed.
    Q_INVOKABLE bool setLifecycleKindSleep(QString const& kind, QString const& level, QString const& unloadAfter = QString());
    // Turns an explicit `exempt_pinned` / `discard_after` into the [lifecycle.*] tables that mean the
    // same thing, then removes the old keys (design §3.2). Returns whether anything changed.
    Q_INVOKABLE bool migrateLegacyLifecycleKeys();
    bool lifecycleHasLegacyKeys() const
    {
        return m_state.lifecycleExemptPinnedExplicit || m_state.lifecycleDiscardAfterExplicit;
    }
    // Whether config.toml itself sets the legacy keys (only explicit values are migrated).
    bool lifecycleExemptPinnedExplicit() const { return m_state.lifecycleExemptPinnedExplicit; }
    bool lifecycleDiscardAfterExplicit() const { return m_state.lifecycleDiscardAfterExplicit; }
    bool lifecycleExemptPinnedMigrated() const;
    static bool isValidSleepLevel(QString const& level);
    // "<n>m" | "<n>h" | "<n>d" between 1 minute and 7 days.
    static bool isValidSleepDuration(QString const& value);

    bool paletteEnabled() const { return m_state.paletteEnabled; }
    Q_INVOKABLE void setPaletteEnabled(bool enabled);
    QString paletteProvider() const { return m_state.paletteProvider; }
    Q_INVOKABLE void setPaletteProvider(QString const& provider);
    bool paletteDisableBuiltinWhenExternal() const { return m_state.paletteDisableBuiltinWhenExternal; }
    Q_INVOKABLE void setPaletteDisableBuiltinWhenExternal(bool disable);
    QString paletteShortcut() const { return m_state.paletteShortcut; }
    Q_INVOKABLE void setPaletteShortcut(QString const& shortcut);
    QString effectivePaletteProvider() const { return m_state.effectivePaletteProvider; }
    bool builtinPaletteActive() const { return m_state.builtinPaletteActive; }

    bool actionsEnabled() const { return m_state.actionsEnabled; }
    Q_INVOKABLE void setActionsEnabled(bool enabled);
    QStringList actionsDisabled() const { return m_state.actionsDisabled; }
    Q_INVOKABLE bool setActionDisabled(QString const& actionId, bool disabled);
    Q_INVOKABLE bool isActionDisabled(QString const& actionId) const;

    bool credentialsEnabled() const { return m_state.credentialsEnabled; }
    Q_INVOKABLE void setCredentialsEnabled(bool enabled);
    QString credentialsProvider() const { return m_state.credentialsProvider; }
    Q_INVOKABLE void setCredentialsProvider(QString const& provider);
    bool credentialsInlinePopup() const { return m_state.credentialsInlinePopup; }
    Q_INVOKABLE void setCredentialsInlinePopup(bool enabled);
    bool credentialsFillTotp() const { return m_state.credentialsFillTotp; }
    Q_INVOKABLE void setCredentialsFillTotp(bool enabled);

    QString windowControls() const { return m_state.windowControls; }
    Q_INVOKABLE void setWindowControls(QString const& controls);
    QString effectiveWindowControls() const { return m_state.effectiveWindowControls; }
    bool isTilingDesktop() const { return m_state.tilingDesktop; }
    Q_INVOKABLE void ensureNormalTiledWindow(QWindow* window) const;
    int windowInset() const { return m_state.windowInset; }
    Q_INVOKABLE void setWindowInset(int inset);
    int windowRadius() const { return m_state.windowRadius; }
    Q_INVOKABLE void setWindowRadius(int radius);
    QString motionMode() const { return m_state.motionMode; }
    Q_INVOKABLE void setMotionMode(QString const& mode);
    QString effectiveMotionMode() const { return m_state.effectiveMotionMode; }
    bool reducesMotion() const { return motion_mode_reduces_motion(m_state.effectiveMotionMode); }
    bool desktopReducesMotion() const { return m_osAnimationsEnabled.has_value() && !*m_osAnimationsEnabled; }
    QString motionBounce() const { return m_state.motionBounce; }
    Q_INVOKABLE void setMotionBounce(QString const& bounce);
    bool scrollingSmooth() const { return m_state.scrollingSmooth; }
    bool effectiveSmoothScrolling() const { return m_state.effectiveSmoothScrolling; }
    Q_INVOKABLE void setScrollingSmooth(bool enabled);
    bool mediaAutoPip() const { return m_state.mediaAutoPip; }
    Q_INVOKABLE void setMediaAutoPip(bool enabled);
    bool mediaMiniPlayer() const { return m_state.mediaMiniPlayer; }
    Q_INVOKABLE void setMediaMiniPlayer(bool enabled);
    bool mediaMpris() const { return m_state.mediaMpris; }
    bool mediaHideWhenWatching() const { return m_state.mediaHideWhenWatching; }
    Q_INVOKABLE void setMediaHideWhenWatching(bool enabled);
    QString mediaPlayingElsewhere() const { return m_state.mediaPlayingElsewhere; }
    Q_INVOKABLE void setMediaPlayingElsewhere(QString const& value);
    QString mediaPausedElsewhere() const { return m_state.mediaPausedElsewhere; }
    Q_INVOKABLE void setMediaPausedElsewhere(QString const& value);
    QString mediaLeftPaused() const { return m_state.mediaLeftPaused; }
    Q_INVOKABLE void setMediaLeftPaused(QString const& value);
    QString mediaKeepPaused() const { return m_state.mediaKeepPaused; }
    Q_INVOKABLE void setMediaKeepPaused(QString const& value);
    Q_INVOKABLE void setMediaMpris(bool enabled);
    bool peekEnabled() const { return m_state.peekEnabled; }
    Q_INVOKABLE void setPeekEnabled(bool enabled);
    bool peekOpenExternalLinks() const { return m_state.peekOpenExternalLinks; }
    Q_INVOKABLE void setPeekOpenExternalLinks(bool enabled);
    bool peekNewTabLinks() const { return m_state.peekNewTabLinks; }
    Q_INVOKABLE void setPeekNewTabLinks(bool enabled);
    QString peekPinnedLinks() const { return m_state.peekPinnedLinks; }
    Q_INVOKABLE void setPeekPinnedLinks(QString const& target);
    QString peekTabLinks() const { return m_state.peekTabLinks; }
    Q_INVOKABLE void setPeekTabLinks(QString const& target);
    QMap<QString, QString> peekSiteOverrides() const { return m_state.peekSiteOverrides; }
    QVariantMap peekSiteOverridesVariant() const;
    Q_INVOKABLE QString peekSiteKeyForUrl(QString const& urlStr) const;
    Q_INVOKABLE QString peekSiteOverrideForUrl(QString const& urlStr) const;
    Q_INVOKABLE bool setPeekSiteOverrideForUrl(QString const& urlStr, QString const& target);
    Q_INVOKABLE QString effectiveCrossSiteLinkBehavior(QString const& sourceUrl, bool isPinnedOrEssential) const;
    Q_INVOKABLE QString effectiveNewTabLinkBehavior(QString const& sourceUrl) const;

    QString fallbackBrowser() const { return m_state.fallbackBrowser; }
    Q_INVOKABLE void setFallbackBrowser(QString const& browser);
    QStringList fallbackDomains() const { return m_state.fallbackDomains; }
    bool fallbackAutoRedirect() const { return m_state.fallbackAutoRedirect; }
    Q_INVOKABLE void setFallbackAutoRedirect(bool enabled);
    Q_INVOKABLE bool setFallbackDomainEnabled(QString const& domain, bool enabled);
    Q_INVOKABLE bool removeFallbackDomain(QString const& exactPattern);
    Q_INVOKABLE QString normalizeFallbackDomain(QString const& raw) const;

    QString toggleSidebarKey() const { return m_state.toggleSidebarKey; }
    QString workspacePrevKey() const { return m_state.workspacePrevKey; }
    QString workspaceNextKey() const { return m_state.workspaceNextKey; }

    bool boostsEnabled() const { return m_state.boostsEnabled; }
    Q_INVOKABLE void setBoostsEnabled(bool enabled);
    bool boostsAllowJs() const { return m_state.boostsAllowJs; }
    Q_INVOKABLE void setBoostsAllowJs(bool allowJs);
    QStringList boostsDisabledDomains() const { return m_state.boostsDisabledDomains; }
    Q_INVOKABLE bool setBoostDomainDisabled(QString const& domain, bool disabled);
    Q_INVOKABLE bool isBoostDomainDisabled(QString const& domain) const;

    bool vimEnabled() const { return m_state.vimEnabled; }
    Q_INVOKABLE void setVimEnabled(bool enabled);
    QString vimHintChars() const { return m_state.vimHintChars; }
    Q_INVOKABLE bool setVimHintChars(QString const& chars);

    QString readerTheme() const { return m_state.readerTheme; }
    Q_INVOKABLE void setReaderTheme(QString const& theme);
    QString readerFont() const { return m_state.readerFont; }
    Q_INVOKABLE void setReaderFont(QString const& font);
    int readerFontSize() const { return m_state.readerFontSize; }
    Q_INVOKABLE void setReaderFontSize(int size);
    Q_INVOKABLE void stepReaderFontSize(int delta);
    int readerMaxWidth() const { return m_state.readerMaxWidth; }
    Q_INVOKABLE void setReaderMaxWidth(int width);
    qreal readerLineHeight() const { return m_state.readerLineHeight; }
    Q_INVOKABLE void setReaderLineHeight(qreal lineHeight);

    PrivacySettings privacySettings() const;
    bool privacyBlockAdsAndTrackers() const { return m_state.privacyBlockAdsAndTrackers; }
    Q_INVOKABLE void setPrivacyBlockAdsAndTrackers(bool enabled);
    bool privacyHideCookiePopups() const { return m_state.privacyHideCookiePopups; }
    Q_INVOKABLE void setPrivacyHideCookiePopups(bool enabled);
    bool privacyUpdateListsDaily() const { return m_state.privacyUpdateListsDaily; }
    Q_INVOKABLE void setPrivacyUpdateListsDaily(bool enabled);
    QStringList privacyAllowedSites() const { return m_state.privacyAllowedSites; }
    void setSiteChangeGuard(std::function<bool()> guard) { m_siteChangeGuard = std::move(guard); }
    Q_INVOKABLE bool setPrivacySiteAllowed(QString const& site, bool allowed);
    Q_INVOKABLE bool isPrivacySiteAllowed(QString const& site) const;
    Q_INVOKABLE QString normalizePrivacySite(QString const& raw) const;
    Q_INVOKABLE QString privacySiteHostForUrl(QString const& urlStr) const;

    bool automationEnabled() const { return m_state.automationEnabled; }
    bool rulesEnabled() const { return m_state.rulesEnabled; }
    bool rulesAllowRun() const { return m_state.rulesAllowRun; }
    QStringList rulesEditor() const { return m_state.rulesEditor; }
    Q_INVOKABLE void setAutomationEnabled(bool enabled);
    bool automationSpaceEnabled() const { return m_state.automationSpaceEnabled; }
    Q_INVOKABLE void setAutomationSpaceEnabled(bool enabled);
    bool automationSpaceEffectiveEnabled() const { return m_state.automationEnabled && m_state.automationSpaceEnabled; }
    QString automationDefaultTrust() const { return m_state.automationDefaultTrust; }
    Q_INVOKABLE void setAutomationDefaultTrust(QString const& trust);
    bool automationAllowAgentAuth() const { return m_state.automationAllowAgentAuth; }
    QStringList automationUploadFolders() const { return m_state.automationUploadFolders; }
    Q_INVOKABLE QString normalizeAutomationUploadFolder(QString const& raw) const;
    Q_INVOKABLE bool addAutomationUploadFolder(QString const& folder);
    Q_INVOKABLE bool removeAutomationUploadFolder(QString const& folder);
    Q_INVOKABLE void setAutomationUploadFolders(QStringList const& folders);
    int automationRevision() const { return m_automationRevision; }
    Q_INVOKABLE QString normalizeAutomationDomain(QString const& raw) const;
    // The optional display name remains for existing QML and C++ callers.
    // Only the stable Space ID participates in policy lookup.
    Q_INVOKABLE QString spaceAutomationTrust(QString const& spaceKey, QString const& spaceName = QString()) const;
    void setSpaceSilentUpload(QString const& spaceKey, bool allow);
    Q_INVOKABLE bool spaceAutomationAllowAuth(QString const& spaceKey, QString const& spaceName = QString()) const;
    Q_INVOKABLE QString spaceLoginsMode(QString const& spaceKey, QString const& spaceName = QString()) const;
    // RAV-130: true when the Space has logins of its own that Ravel keeps (the Automation Space's default).
    Q_INVOKABLE bool spaceKeepsLogins(QString const& spaceKey, QString const& spaceName = QString()) const;
    // RAV-49: Effective logins mode: "own" (RAV-130, apart and kept), "sandboxed" (apart and wiped at exit),
    // "shared" (when allow_agent_auth is true), or "off" (never for the Automation Space).
    Q_INVOKABLE QString spaceEffectiveLoginsMode(QString const& spaceKey, QString const& spaceName = QString()) const;
    static QString defaultMigrationStatePath();
    bool migrateAutomationSpaceLoginsOffOnce(QString const& migrationStatePath);
    // RAV-49: "allowed-only" (default) or "public" (agents may open/read any public site, logged out).
    Q_INVOKABLE QString spaceWebMode(QString const& spaceKey, QString const& spaceName = QString()) const;
    // True only when automation is on, Space trust is not off, and web = "public".
    Q_INVOKABLE bool spacePublicWebEffective(QString const& spaceKey, QString const& spaceName = QString()) const;
    Q_INVOKABLE QStringList spaceAutomationAllowedDomains(QString const& spaceKey, QString const& spaceName = QString()) const;
    Q_INVOKABLE QString spaceAutomationMatchingDomain(QString const& spaceKey, QString const& rawUrl, QString const& spaceName = QString()) const;
    static bool hostMatchesAutomationPattern(QString const& host, QString const& rawPattern);
    Q_INVOKABLE bool spaceAutomationEffectiveAuthAllowed(QString const& spaceKey, QString const& spaceName = QString()) const;
    Q_INVOKABLE bool spaceSharedOnly(QString const& spaceKey) const;
    Q_INVOKABLE void setSpaceSharedOnly(QString const& spaceKey, bool enabled);
    Q_INVOKABLE void setSpaceAutomationTrust(QString const& spaceKey, QString const& trust);
    Q_INVOKABLE void setSpaceAutomationAllowAuth(QString const& spaceKey, bool allow);
    Q_INVOKABLE void setSpaceLoginsMode(QString const& spaceKey, QString const& mode);
    Q_INVOKABLE QString spaceAgentMode(QString const& spaceKey) const;
    Q_INVOKABLE QString rawSpaceAgentMode(QString const& spaceKey) const;
    Q_INVOKABLE bool setSpaceAgentModeName(QString const& spaceKey, QString const& mode);
    void setSpaceAgentMode(QString const&, std::optional<AgentMode>);
    Q_INVOKABLE void setSpaceWebMode(QString const& spaceKey, QString const& mode);
    Q_INVOKABLE bool addSpaceAutomationDomain(QString const& spaceKey, QString const& domain);
    Q_INVOKABLE bool removeSpaceAutomationDomain(QString const& spaceKey, QString const& domain);
    Q_INVOKABLE void setSpaceAutomationAllowedDomains(QString const& spaceKey, QStringList const& domains);
    Q_INVOKABLE void configureAutomationSpaceDefaults(QString const& spaceKey);
    Q_INVOKABLE bool removeSpaceAutomationPolicy(QString const& spaceKey);
    // RAV-182: the switches and what helpers may do in one Space, as they are set now, to be put back
    // later. What was not set at all is not set afterwards either.
    Q_INVOKABLE QVariantMap automationRights(QString const& spaceKey) const;
    Q_INVOKABLE void setAutomationRights(QString const& spaceKey, QVariantMap const& rights);
    Q_INVOKABLE bool migrateSpaceAutomationPolicy(QString const& fromSpaceKey, QString const& toSpaceKey);
    Q_INVOKABLE QStringList configuredAutomationSpaceKeys() const;
    std::optional<SpaceAutomationPolicy> rawSpaceAutomationPolicy(QString const& spaceKey, QString const& spaceName = QString()) const;

    QString configFilePath() const { return m_configPath; }
    QString configFileDisplayPath() const;
    QString configDirDisplayPath() const;
    QString saveState() const { return m_saveState; }
    QString saveStateMessage() const { return m_saveStateMessage; }
    bool readOnlyConfig() const { return m_readOnlyConfig; }
    bool configEditable() const { return m_lastConfigFileValid; }
    QString themeFilePath() const;
    QVariantMap themeFileValues() const;
    bool themeGlassOpacityExplicit() const { return m_state.themeGlassOpacity.has_value(); }
    bool themeGlassTintExplicit() const { return !m_state.themeGlassTint.isEmpty(); }
    bool themeAccentExplicit() const { return m_state.themeAccentExplicitInConfig; }
    bool themeModeExplicit() const { return m_state.themeModeExplicitInConfig; }
    bool glassRestartRequired() const { return !m_startupAlphaBuffer && m_state.glassMode != QStringLiteral("off"); }

    Q_INVOKABLE void resetKey(QString const& section, QString const& key);
    Q_INVOKABLE void resetCategory(QString const& category);
    Q_INVOKABLE void flushPendingWrites();
    // After flushPendingWrites(): config.toml could not be written, so what is set is not on disk.
    Q_INVOKABLE bool hasUnsavedChanges() const { return !m_pendingEdits.isEmpty(); }
    Q_INVOKABLE bool openConfigFile();
    Q_INVOKABLE bool openConfigFolder();
    Q_INVOKABLE bool openThemeFile();
    // Verify modes: record "open this file/folder" requests instead of launching an app.
    void setDesktopOpenSuppressedForTesting(bool suppressed) { m_desktopOpenSuppressed = suppressed; }
    int desktopOpenRequestCountForTesting() const { return m_desktopOpenRequests; }
    QString lastDesktopOpenTargetForTesting() const { return m_lastDesktopOpenTarget; }
    Q_INVOKABLE QString pendingTomlSnippet() const;

    Q_INVOKABLE QVariantList localReviews() const;
    Q_INVOKABLE bool approveLocalChange(QString const& token);
    Q_INVOKABLE void reload();
    Q_INVOKABLE int defaultSidebarWidthForDensity() const;

signals:
    void configChanged();
    void darkModeChanged();
    void sidebarWidthChanged();
    void sidebarCollapsedChanged();
    void configReloadWarning(QString const& message);
    void persistenceStateChanged();
    void configSaved();

private:
    struct ThemePalette {
        // Theme colors (defaults populated per darkMode, overridden by theme.toml / [theme])
        QColor glassColor { QStringLiteral("#1E1D22") };
        qreal glassOpacity { 0.78 };
        QColor elevatedColor { QStringLiteral("#2B2A30") };
        QColor popoverColor { QStringLiteral("#262627") };
        QColor resolvedOsAccent { QStringLiteral("#7AA2F7") };
        QColor accent { QStringLiteral("#7AA2F7") };
        QColor accentText { QStringLiteral("#0B0D12") };
        QColor danger { QStringLiteral("#F26D6D") };
        qreal workspaceTintAlpha { 0.08 };
        QString fontFamily { QStringLiteral("Inter") };

        // Track explicit theme.toml / [theme] overrides so mode switching applies proper light/dark defaults first.
        bool hasThemeFileMode { false };
        QString themeFileMode;
        std::optional<QColor> themeFileGlassColor;
        std::optional<double> themeFileGlassOpacity;
        std::optional<QColor> themeFileAccent;
        bool hasCustomElevatedColor { false };
        bool hasCustomPopoverColor { false };
        bool hasCustomAccentText { false };
        bool hasCustomDanger { false };
        bool hasCustomWorkspaceTintAlpha { false };
        bool hasCustomFontFamily { false };
    };

    struct ConfigState : ThemePalette {
        bool allowCustomQml { false };
        QString chromeMode { QStringLiteral("sidebar") };
        bool zeroChromeCommandBar { true };
        QString density { QStringLiteral("default") };
        QString themeMode { QStringLiteral("system") };
        bool themeModeExplicitInConfig { false };
        QString themeAccent { QStringLiteral("system") };
        bool themeAccentExplicitInConfig { false };
        std::optional<double> themeGlassOpacity;
        QString themeGlassTint;
        bool themeGlassTintExplicitInConfig { false };
        QString themeFontFamily;
        QString themeInclude;

        QString appIcon { QStringLiteral("carbon") };
        bool appIconDesktop { true };

        bool darkMode { true };
        QString glassMode { QStringLiteral("auto") };
        bool glassAvailable { false };

        int sidebarWidth { 308 };
        bool sidebarWidthExplicit { false };
        bool sidebarCollapsed { false };
        bool sidebarCollapsedExplicit { false };
        QString sidebarSide { QStringLiteral("left") };
        QString newTabPosition { QStringLiteral("bottom") };
        QString stackPopoverTrigger { QStringLiteral("click") };
        QString collapsedGroupShows { QStringLiteral("active") };
        QString archiveAfter { QStringLiteral("12h") };
        QString closeButtonBehavior { QStringLiteral("unload-then-close") };
        bool showCloseOnActive { false };
        QString essentialGlow { QStringLiteral("favicon") };
        QString linkOpenPosition { QStringLiteral("below-active") };
        bool switchOnMiddleClick { false };
        bool inheritFolder { true };
        bool tabHoverCards { true };
        QString newTabPage { QStringLiteral("start-page") };
        QString newTabUrl;
        QString startPageLayout { QStringLiteral("full") };
        bool startPageShortcutLabels { false };
        QString startPageShortcuts { QStringLiteral("essentials") };

        bool lifecycleEnabled { true };
        QString lifecycleFreezeAfter { QStringLiteral("2m") };
        QString lifecycleDiscardAfter { QStringLiteral("15m") };
        bool lifecyclePsiDiscard { true };
        QString lifecyclePsiLevel { QStringLiteral("some") };
        int lifecyclePsiStallMs { 100 };
        bool lifecycleExemptPinned { true };
        bool lifecycleExemptAudio { true };
        bool lifecycleExemptPinnedExplicit { false };
        bool lifecycleDiscardAfterExplicit { false };
        bool lifecycleNotificationsDoze { true };
        QString lifecycleMemoryBudget { QStringLiteral("auto") };
        QString lifecycleEssentialsSleep;
        QString lifecycleEssentialsUnloadAfter;
        QString lifecyclePinnedSleep;
        QString lifecyclePinnedUnloadAfter;
        QString lifecycleTodaySleep;
        QString lifecycleTodayUnloadAfter;

        bool paletteEnabled { false };
        QString paletteProvider { QStringLiteral("builtin") };
        bool paletteDisableBuiltinWhenExternal { true };
        QString paletteShortcut { QStringLiteral("Ctrl+K") };
        QString effectivePaletteProvider { QStringLiteral("builtin") };
        bool builtinPaletteActive { true };

        bool actionsEnabled { true };
        QStringList actionsDisabled;

        bool credentialsEnabled { true };
        QString credentialsProvider { QStringLiteral("auto") };
        bool credentialsInlinePopup { true };
        bool credentialsFillTotp { true };

        QString windowControls { QStringLiteral("auto") };
        QString effectiveWindowControls { QStringLiteral("none") };
        bool tilingDesktop { false };
        int windowInset { 6 };
        int windowRadius { 10 };
        QString motionMode { QStringLiteral("system") };     // RAV-53: a missing key follows the desktop
        QString effectiveMotionMode { QStringLiteral("full") }; // derived: "full" | "reduced" | "off"
        QString motionBounce { QStringLiteral("subtle") };
        bool scrollingSmooth { true };
        bool effectiveSmoothScrolling { true };
        bool mediaAutoPip { true };
        bool mediaMiniPlayer { true };
        bool mediaMpris { true };
        bool mediaHideWhenWatching { true };
        QString mediaPlayingElsewhere { QStringLiteral("follow") };
        QString mediaPausedElsewhere { QStringLiteral("stay") };
        QString mediaLeftPaused { QStringLiteral("show") };
        QString mediaKeepPaused { QStringLiteral("dismissed") };
        bool peekEnabled { true };
        bool peekOpenExternalLinks { true };
        bool peekNewTabLinks { true };
        QString peekPinnedLinks { QStringLiteral("peek") };
        QString peekTabLinks { QStringLiteral("normal") };
        QMap<QString, QString> peekSiteOverrides;

        QString fallbackBrowser { QStringLiteral("auto") };
        QStringList fallbackDomains;
        bool fallbackAutoRedirect { true };

        QString searchEngine { QStringLiteral("duckduckgo") };
        QString searchCustomUrl;

        QString toggleSidebarKey { QStringLiteral("Ctrl+Shift+S") };
        QString workspacePrevKey { QStringLiteral("Ctrl+Alt+Left") };
        QString workspaceNextKey { QStringLiteral("Ctrl+Alt+Right") };

        bool boostsEnabled { true };
        bool boostsAllowJs { false };
        QStringList boostsDisabledDomains;

        bool vimEnabled { true };
        QString vimHintChars { QStringLiteral("asdfghjkl") };

        QString readerTheme { QStringLiteral("match") };
        QString readerFont { QStringLiteral("serif") };
        int readerFontSize { 18 };
        int readerMaxWidth { 680 };
        double readerLineHeight { 1.65 };

        bool privacyBlockAdsAndTrackers { true };
        bool privacyHideCookiePopups { true };
        bool privacyUpdateListsDaily { false };
        QStringList privacyAllowedSites;

        bool automationEnabled { false };
        bool rulesEnabled { true };
        bool rulesAllowRun { false };
        QStringList rulesEditor;
        bool automationSpaceEnabled { true };
        QString automationDefaultTrust { QStringLiteral("off") };
        bool automationAllowAgentAuth { false };
        QStringList automationUploadFolders { defaultAutomationUploadFolders() };
        QMap<QString, SpaceAutomationPolicy> automationSpaces;
    };

    static QByteArray automationPolicy(ConfigState const&);
    static void checkLocalChanges(ConfigState&);
    static void approveSetting(ConfigState const&, QString const& section, QString const& key);
    enum class TargetProbeStatus {
        WritableExisting,
        WritableCreate,
        ReadOnlySymlink,
        ReadOnlyFile,
        BlockedNotRegular,
        BlockedTooLarge,
        BlockedNoPath,
    };

    struct TargetProbeResult {
        TargetProbeStatus status { TargetProbeStatus::BlockedNoPath };
        QString targetPath;
        QString message;
    };

    static int defaultSidebarWidthForDensityValue(QString const& density);
    // Unknown sections/keys are skipped and listed in `warningsOut` (forward compatibility).
    static bool applyConfigToml(ConfigState& target, QString const& content, QString& errorOut, QStringList* warningsOut = nullptr);
    void setConfigWarnings(QStringList warnings);
    static bool loadThemeFile(ConfigState& target, QString const& path, int includeDepth,
        QSet<QString>& visited, QStringList& includes, QString& errorOut, QString* resolvedPath = nullptr);
    static bool applyThemeToml(
        ConfigState& target,
        QString const& content,
        QString const& baseDir,
        int includeDepth,
        QSet<QString>& visitedCanonicalPaths,
        QStringList& collectedIncludePaths,
        QString& errorOut);
    static bool resetKeyInState(ConfigState& state, QString const& section, QString const& key);

    void recomputeDerivedState(ConfigState& target) const;
    void reloadInternal(bool preservePreviousOnError, bool allowDigestShortCircuit);
    void updateFileWatchers();

    void writeLifecycleKind(QString const& kind, QString const& level, QString const& unloadAfter);
    void commitRemovals(QList<ConfigEditKey> const& keys);
    void scheduleSettingsSave();
    void commitSetting(
        QString const& section,
        QString const& key,
        ConfigTomlValue const& value,
        std::function<void(ConfigState&)> const& mutate);
    void setSaveState(QString const& state, QString const& message, bool readOnly);
    void refreshPersistenceStateFromDisk();
    TargetProbeResult probeWriteTarget() const;
    QMap<QString, QByteArray> computeCurrentFileDigests(bool* allReadableOut = nullptr) const;

    QString m_configPath;
    bool m_desktopOpenSuppressed { false };
    int m_desktopOpenRequests { 0 };
    QString m_lastDesktopOpenTarget;
    QString m_themePath;
    QString m_resolvedThemeFilePath;
    QStringList m_includedThemePaths;
    std::function<bool()> m_siteChangeGuard;
    bool m_watchFiles { false };
    bool m_hasLoadedSuccessfullyOnce { false };
    QFileSystemWatcher m_watcher;
    QTimer m_reloadDebounceTimer;
    bool m_lastConfigValid { true };
    bool m_lastConfigFileValid { true };
    QString m_lastConfigError;
    QStringList m_configWarnings;
    QString m_lastThemeError;

    // Persistence state
    bool m_persistenceEnabled { false };
    bool m_startupAlphaBuffer { true };
    bool m_readOnlyConfig { false };
    std::function<QString(QString const&)> m_uiFontResolver;
    QString m_saveState { QStringLiteral("session-only") };
    QString m_saveStateMessage { QStringLiteral("Saving is off for this session.") };
    ConfigEditMap m_pendingEdits;
    ConfigEditMap m_sessionOverrides;
    QMap<QString, QByteArray> m_appliedDigests;
    QTimer m_saveTimer;
    QTimer m_saveMaxWaitTimer;
    QTimer m_savedResetTimer;

    bool m_hasCapabilityOverride { false };
    bool m_compositorBlurSupported { false };
    bool m_isOffscreen { false };
    bool m_isTilingDesktop { false };

    std::optional<bool> m_osDarkMode;
    std::optional<bool> m_osAnimationsEnabled;
    QColor m_osAccent;
    QString m_topDetectedPaletteLauncher;
    int m_automationRevision { 0 };

    ConfigState m_state;
};

}
