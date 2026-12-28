#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>

namespace Ravel {

// RAV-471: Safe Linux external-app URL scheme classification, XDG .desktop handler
// discovery (zero shell execution), loopback refusal, per-(origin, scheme) "Always allow"
// persistence, and HostEnvironment::openUrl() launch handoff.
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
    static constexpr int kMaxDisplayNameLength = 80;
    static constexpr qint64 kMaxDesktopFileBytes = 64 * 1024;
    static constexpr qint64 kMaxMimeFileBytes = 256 * 1024;

    enum class UrlClassification {
        Invalid,
        Denied,
        Allowed,
    };

    struct DesktopHandlerInfo {
        bool found { false };
        bool refusedLoopback { false };
        bool isSelfRavel { false };
        QString scheme;
        QString desktopId;
        QString appName;
        QString desktopFilePath;
        QString execProgram;
    };

    struct LookupEnv {
        QStringList configDirs;
        QStringList dataDirs;
        QStringList currentDesktops;
        QString locale;
        QString selfDesktopId;
        QString selfDesktopFile;
    };

    enum class RequestOutcome {
        Blocked,
        NoHandler,
        RefusedLoopback,
        AutoLaunched,
        PromptPending,
    };

    struct PendingPrompt {
        bool pending { false };
        QString targetUrl;
        QString originKey;
        QString siteDisplay;
        QString appName;
        QString scheme;
        bool isPrivate { false };
        bool canAlwaysAllow { false };
        QString promptText;
        QString primaryButtonText;
        QString alwaysAllowText;
    };

    using HandlerLookupHook = std::function<DesktopHandlerInfo(QString const& scheme)>;
    using UrlLaunchHook = std::function<bool(QString const& url)>;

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

    // Scheme & URL classification.
    static bool hasAsciiControlChars(QString const& text);
    static bool isValidSchemeSyntax(QString const& scheme);
    static bool isDeniedScheme(QString const& scheme);
    static QString extractScheme(QString const& rawUrl);
    static UrlClassification classifyUrl(QString const& rawUrl);
    static bool isAllowedExternalUrl(QString const& rawUrl);

    // XDG .desktop lookup & loopback protection (zero process spawns / zero shell).
    static LookupEnv systemLookupEnv();
    static bool isLoopbackDesktopId(QString const& desktopId, QString const& selfDesktopId = {});
    static bool isLoopbackOrDispatcherProgram(QString const& programToken);
    static QString parseDesktopName(QString const& content, QString const& locale = {});
    static QString sanitizeDisplayName(QString const& rawName, QString const& fallbackScheme = {});
    static DesktopHandlerInfo parseDesktopContent(
        QString const& content,
        QString const& filePath,
        QString const& desktopId,
        QString const& scheme,
        LookupEnv const& env);
    static DesktopHandlerInfo resolveHandlerInEnv(QString const& scheme, LookupEnv const& env);

    DesktopHandlerInfo resolveForUrl(QString const& rawUrl) const;
    bool launchUrl(QString const& rawUrl) const;

    // Origin & privacy-safe UI text formatting (NEVER includes query string or OAuth tokens).
    static QString normalizeOriginKey(QString const& rawOriginOrUrl);
    static QString displayHostForOrigin(QString const& rawOriginOrUrl);
    static QString siteBucketForOrigin(QString const& normalizedOrigin);
    static QString permissionPrefKey(QString const& normalizedOrigin, QString const& scheme);
    static QString formatPromptText(QString const& originOrUrl, QString const& appName);
    static QString formatPrimaryButtonText(QString const& appName);
    static QString formatAlwaysAllowText(QString const& originOrUrl, QString const& appName);
    static QString redactUrlForLog(QString const& rawUrl);

    // Per-(origin, scheme) "Always allow" permissions (persisted via SitePrefsStore for normal
    // Spaces; kept in-memory only and cleared on privateSessionReset for Sandboxed Spaces).
    Q_INVOKABLE bool isAlwaysAllowed(QString const& originOrUrl, QString const& scheme, bool isPrivate = false) const;
    Q_INVOKABLE void setAlwaysAllowed(QString const& originOrUrl, QString const& scheme, bool isPrivate, bool allowed);
    Q_INVOKABLE void resetSitePermissions(QString const& siteKey, bool isPrivate = false);
    Q_INVOKABLE void clearPrivatePermissions();

    // Prompt state-machine helper (used directly by unit tests and mirrors RavelWebViewItem's flow).
    RequestOutcome evaluateRequest(
        QString const& targetUrl,
        QString const& initiatorOrigin,
        bool isPrivate,
        PendingPrompt& promptOut) const;
    bool completePrompt(PendingPrompt& prompt, bool allow, bool alwaysAllow);

    // Deterministic offline/offscreen test hooks (never launch live desktop apps in tests).
    void setHandlerLookupHookForTesting(HandlerLookupHook hook);
    void setUrlLaunchHookForTesting(UrlLaunchHook hook);
    void resetForTesting();

signals:
    void tabManagerChanged();
    void sitePrefsStoreChanged();
    void permissionsChanged();

private slots:
    void onPrivateSessionReset();

private:
    explicit ExternalProtocolHandler(QObject* parent = nullptr);

    QString memoryPermissionKey(QString const& normalizedOrigin, QString const& scheme) const;

    QPointer<QObject> m_tabManager;
    QPointer<QObject> m_sitePrefsStore;
    QSet<QString> m_privateAllowed;
    QSet<QString> m_memoryAllowed; // used when no SitePrefsStore is attached (e.g. standalone unit tests)
    int m_permissionsRevision { 0 };
    HandlerLookupHook m_lookupHookForTesting;
    UrlLaunchHook m_launchHookForTesting;
};

} // namespace Ravel
