#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace WebView {
class ExternalURLHandler;
}

namespace Ravel {

class RavelWebViewItem;

// RAV-471: Safe Linux external-app URL scheme classification, strict RFC 3986 bounded URI
// validation, XDG .desktop handler discovery (zero shell execution, host PATH & TryExec
// checks, shell-wrapper/dispatcher/self refusal), bound handler launch via HostEnvironment,
// Space-isolated private grants, and durable per-(origin, scheme, handler) persistence.
class ExternalProtocolHandler : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QObject* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(QObject* sitePrefsStore READ sitePrefsStore WRITE setSitePrefsStore NOTIFY sitePrefsStoreChanged)
    Q_PROPERTY(int permissionsRevision READ permissionsRevision NOTIFY permissionsChanged)

public:
    static constexpr char kPermissionPrefix[] = "permission.externalApp.";
    static constexpr int kMaxSchemeLength = 64;
    static constexpr int kMaxUrlLength = 32768;
    static constexpr int kMaxDisplayNameLength = 80;
    static constexpr qint64 kMaxDesktopFileBytes = 64 * 1024;
    static constexpr qint64 kMaxMimeFileBytes = 256 * 1024;

    enum class UrlClassification {
        Invalid,
        Denied,
        Allowed,
    };

    enum class ResolutionOutcome {
        Invalid,
        Denied,
        NoHandler,
        RefusedLoopback,
        RefusedShell,
        RefusedMissingBinary,
        RefusedDuplicatePlaceholder,
        Resolved,
    };

    struct EnvPlan {
        bool active { false };
        bool clearEnvironment { false };
        QStringList unsetVars;
        QList<QPair<QString, QString>> setVars;
    };

    struct DesktopHandlerInfo {
        bool found { false };
        bool refusedLoopback { false };
        bool refusedShell { false };
        bool refusedMissingBinary { false };
        bool refusedDuplicateUrlPlaceholder { false };
        bool isSelfRavel { false };
        QString scheme;
        QString desktopId;
        QString appName;
        QString desktopFilePath;
        // Always the validated final executable (canonical absolute path for env-wrapped entries).
        QString execProgram;
        QString canonicalExecutable;
        QStringList argTemplate;
        EnvPlan envPlan;
        // Bound identity tying user consent to both the desktop entry and canonical executable.
        QString handlerId;
    };

    struct LookupEnv {
        QStringList configDirs;
        QStringList dataDirs;
        QStringList pathDirs;
        QStringList currentDesktops;
        QString locale;
        QString selfDesktopId;
        QString selfDesktopFile;
        QString selfExecutable;
    };

    using HandlerLookupHook = std::function<DesktopHandlerInfo(QString const& scheme)>;
    using ProcessLaunchHook = std::function<bool(QString const& program, QStringList const& args)>;
    using ResolutionObserverHook = std::function<void(QString const& scheme, ResolutionOutcome outcome)>;

    ~ExternalProtocolHandler() override;

    static ExternalProtocolHandler* instance();
    static ExternalProtocolHandler* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    QObject* tabManager() const { return m_tabManager; }
    void setTabManager(QObject* manager);
    QObject* sitePrefsStore() const { return m_sitePrefsStore; }
    void setSitePrefsStore(QObject* store);
    int permissionsRevision() const { return m_permissionsRevision; }

    Q_INVOKABLE void attachToWebApplication();
    Q_INVOKABLE void detachFromWebApplication();

    // Scheme & full bounded URI validation (normalizes valid ASCII scheme case; blocks C0/DEL/C1).
    static bool hasControlChars(QString const& text);
    static bool isValidSchemeSyntax(QString const& scheme);
    static QString normalizeScheme(QString const& rawScheme);
    // Intentional policy restriction: single-letter schemes (e.g. Windows drive letters `c:`)
    // are blocked alongside the explicit browser/internal deny-list.
    static bool isSingleLetterScheme(QString const& normalizedScheme);
    static bool isDeniedScheme(QString const& rawScheme);
    static QString extractScheme(QString const& rawUrl);
    static UrlClassification classifyUrl(QString const& rawUrl);
    static bool isAllowedExternalUrl(QString const& rawUrl);

    // XDG .desktop lookup, Exec validation, shell/dispatcher/self refusal (zero process spawns).
    static LookupEnv systemLookupEnv();
    static bool isShellProgram(QString const& programToken);
    static bool isLoopbackDesktopId(QString const& desktopId, QString const& selfDesktopId = {});
    static bool isLoopbackOrDispatcherProgram(QString const& programToken, QString const& selfExecutable = {});
    static QString parseDesktopName(QString const& content, QString const& locale = {});
    static QString sanitizeDisplayName(QString const& rawName, QString const& fallbackScheme = {});
    static QString makeHandlerId(QString const& desktopId, QString const& canonicalExecutable);
    static int countUrlPlaceholders(QStringList const& argTemplate);
    static QStringList expandDesktopArgTemplate(
        QStringList const& argTemplate,
        QString const& exactUrl,
        QString const& appName,
        QString const& desktopFilePath,
        bool* okOut = nullptr);
    static DesktopHandlerInfo parseDesktopContent(
        QString const& content,
        QString const& filePath,
        QString const& desktopId,
        QString const& scheme,
        LookupEnv const& env);
    static DesktopHandlerInfo resolveHandlerInEnv(QString const& scheme, LookupEnv const& env);

    DesktopHandlerInfo resolveForUrl(QString const& rawUrl) const;
    // Launches the exact validated handler bound at approval time (re-verifying executable &
    // canonical path to prevent TOCTOU drift). Never falls back to a different app.
    bool launchBoundHandler(DesktopHandlerInfo const& boundHandler, QString const& rawUrl) const;
    // FIX-04 (L4-01 / L4-51): Prompts on the explicit initiating requester view before launching
    // a mailto: handler. Fails closed when requester ownership, verified origin, or foreground
    // window eligibility is absent.
    bool requestMailtoLaunch(
        DesktopHandlerInfo const& boundHandler,
        QString const& rawUrl,
        RavelWebViewItem* requesterView,
        QString const& initiatorOrigin,
        std::function<void(bool)> callback = {}) const;
    // Grants a single-use launch confirmation token when Ladybird's Prompt path already confirmed
    // this exact (handler, URL) via on_request_external_url_confirmation, preventing double prompts.
    static void grantSingleUseMailtoConfirmation(
        WebView::ExternalURLHandler const* handler,
        QString const& serializedUrl);
#ifdef RAVEL_UNIT_TESTS
    // Exercises the real production external URL resolver (resolveForUrl -> RavelExternalURLHandler)
    // across both Ladybird engine paths:
    //   usePromptPath=true  mirrors ExternalURLAction::Prompt (on_request_external_url_confirmation
    //                       with request-bound initiator_origin -> single-use token -> launch);
    //   usePromptPath=false mirrors direct ExternalURLAction::Launch without confirmation (must
    //                       decline fail-closed for mailto: without inferring a top-level origin).
    void exerciseResolvedMailtoPathForTesting(
        QString const& rawUrl,
        bool usePromptPath,
        RavelWebViewItem* requesterView,
        QString const& initiatorOrigin,
        std::function<void(bool)> callback = {}) const;
#endif
    static DesktopHandlerInfo handlerInfoFromEngineHandler(
        WebView::ExternalURLHandler const& handler,
        QString const& fallbackScheme = {});

    // Exact origin normalization (preserves scheme, exact host including trailing dots & www.,
    // and non-default port) and privacy-safe UI/diagnostic formatting.
    static QString normalizeOriginKey(QString const& rawOriginOrUrl);
    static QString displayOriginForPrompt(QString const& rawOriginOrUrl);
    static QString normalizeSiteBucket(QString const& rawHostOrUrl);
    static QString siteBucketForOrigin(QString const& normalizedOrigin);
    static QString permissionPrefKey(QString const& normalizedOrigin, QString const& scheme);
    static QString formatPromptText(QString const& originOrUrl, QString const& appName, QString const& scheme);
    static QString formatPrimaryButtonText(QString const& appName);
    static QString formatAlwaysAllowText(QString const& originOrUrl, QString const& appName, QString const& scheme);
    static QString redactUrlForLog(QString const& rawUrl);

    // Per-(origin, scheme, handlerId) "Always allow" permissions.
    // Normal Spaces: persisted via SitePrefsStore (bound to exact handlerId).
    // Private Spaces: strictly scoped in memory by (spaceId, origin, scheme, handlerId),
    // never written to disk, and fail-closed when spaceId is empty.
    Q_INVOKABLE bool isAlwaysAllowed(
        QString const& originOrUrl,
        QString const& scheme,
        QString const& handlerId,
        bool isPrivate = false,
        QString const& spaceId = QString()) const;
    Q_INVOKABLE void setAlwaysAllowed(
        QString const& originOrUrl,
        QString const& scheme,
        QString const& handlerId,
        bool isPrivate,
        QString const& spaceId,
        bool allowed);
    // Returns false when persistent revocation could not be flushed to disk.
    Q_INVOKABLE bool resetSitePermissions(
        QString const& siteKey,
        bool isPrivate = false,
        QString const& spaceId = QString());
    Q_INVOKABLE void clearPrivatePermissionsForSpace(QString const& spaceId);
    Q_INVOKABLE void clearPrivatePermissions();

    // Deterministic test hooks.
    void setLookupEnvOverrideForTesting(std::optional<LookupEnv> env);
    void setHandlerLookupHookForTesting(HandlerLookupHook hook);
    void setProcessLaunchHookForTesting(ProcessLaunchHook hook);
    void setResolutionObserverForTesting(ResolutionObserverHook hook);
    int launchAttemptCountForTesting() const { return m_launchAttemptCountForTesting; }
    void resetLaunchAttemptCountForTesting() { m_launchAttemptCountForTesting = 0; }
    int permissionLookupCountForTesting() const { return m_permissionLookupCountForTesting; }
    void resetPermissionLookupCountForTesting() { m_permissionLookupCountForTesting = 0; }
    void resetForTesting();

signals:
    void tabManagerChanged();
    void sitePrefsStoreChanged();
    void permissionsChanged();
    void revocationSaveFailed(QString const& message);

private slots:
    void onPrivateSessionReset();
    void onWorkspaceDeleted(QString const& workspaceId);

private:
    explicit ExternalProtocolHandler(QObject* parent = nullptr);

    QString privatePermissionKey(
        QString const& spaceId,
        QString const& normalizedOrigin,
        QString const& scheme) const;
    QString normalMemoryPermissionKey(
        QString const& normalizedOrigin,
        QString const& scheme) const;

    QPointer<QObject> m_tabManager;
    QPointer<QObject> m_sitePrefsStore;
    // Key: spaceId|origin|scheme -> bound handlerId (private Spaces only, never persisted)
    QHash<QString, QString> m_privateAllowed;
    // Key: origin|scheme -> bound handlerId (fallback only when no SitePrefsStore is attached)
    QHash<QString, QString> m_memoryAllowed;
    int m_permissionsRevision { 0 };
    std::optional<LookupEnv> m_lookupEnvOverrideForTesting;
    HandlerLookupHook m_lookupHookForTesting;
    ProcessLaunchHook m_launchHookForTesting;
    ResolutionObserverHook m_resolutionObserverForTesting;
    mutable int m_launchAttemptCountForTesting { 0 };
    mutable int m_permissionLookupCountForTesting { 0 };
};

} // namespace Ravel
