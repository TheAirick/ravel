#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QStringList>

namespace Ravel {

// Safe, distro-agnostic fallback browser launcher and per-domain escape hatch (RAV-6).
// Probes standard Linux browsers on $PATH (never launching ravel / ravel-shell),
// enforces strict http:// / https:// URL validation, and launches via QProcess::startDetached
// with zero shell interpolation.
class FallbackLauncher : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    explicit FallbackLauncher(QObject* parent = nullptr);
    ~FallbackLauncher() override = default;

    static FallbackLauncher* instance();
    static FallbackLauncher* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    // Strictly validates an http:// or https:// URL safe for argv-only launch.
    // Rejects file://, javascript:, data:, about:, control characters, and leading '-' flags.
    static bool isLaunchableHttpUrl(QString const& rawUrl, QString& outNormalized);

    // Extracts lowercase host from a valid http:// or https:// URL (empty if invalid).
    static QString extractHttpHost(QString const& rawUrl);

    // Matches a normalized host against a domain pattern ("netflix.com" or "*.spotify.com").
    // Matches exact host or dot-separated subdomains while rejecting partial suffixes
    // (e.g. "evil-netflix.com" does NOT match "netflix.com").
    static bool domainMatchesPattern(QString const& host, QString const& pattern);

    // Returns true if executable basename (or canonical symlink target) refers to Ravel itself
    // or a desktop URL dispatcher (`xdg-open`) that could loop back into Ravel when Ravel is default.
    static bool isSelfExecutable(QString const& programPath);

    // Resolves a configured browser ("auto", bare name, or explicit path) to an executable path.
    // Returns empty string if none found or if candidate resolves to Ravel itself.
    static QString resolveBrowserProgram(
        QString const& configuredBrowser,
        QStringList const& searchPathsOverride = {});

    static QString displayNameForProgram(QString const& programPath);

    // Normalizes a URL bar input (e.g. "netflix.com" -> "https://netflix.com") for auto-redirect matching.
    static QString candidateHttpUrlFromInput(QString const& rawInput);

    Q_INVOKABLE bool openInFallback(QString const& rawUrl);
    Q_INVOKABLE bool matchesConfiguredDomain(QString const& rawUrl) const;
    Q_INVOKABLE QString hostForUrl(QString const& rawUrl) const;
    Q_INVOKABLE QString resolvedBrowserName() const;
    Q_INVOKABLE bool toggleDomainFallback(QString const& rawUrl);
    Q_INVOKABLE bool disableDomainForSite(QString const& host);
    Q_INVOKABLE void allowUrlOnce(QString const& rawUrl);

    // Checks [fallback] auto_redirect + domain rules; if matched and not bypassed,
    // launches in fallback browser and returns true. Preserves whether the intercepted
    // navigation originated from a new-tab link open (middle-click / Ctrl+Click) vs active tab.
    bool tryAutoRedirect(
        QString const& rawUrl,
        bool fromNewTab = false,
        int sourceTabId = -1,
        bool activateNewTab = true);

    // Test hooks (override $PATH search directories so tests use a temp stub script and
    // NEVER launch a real visible browser window).
    void setSearchPathsForTesting(QStringList const& dirs);
    void clearTestingOverrides();

signals:
    void fallbackLaunched(
        QString const& host,
        QString const& browserName,
        QString const& url,
        bool wasAutoRedirect,
        bool fromNewTab,
        int sourceTabId,
        bool activateNewTab);
    void fallbackFailed(QString const& message);

private:
    bool launchInternal(
        QString const& rawUrl,
        bool wasAutoRedirect,
        bool fromNewTab,
        int sourceTabId,
        bool activateNewTab);

    bool m_hasSearchPathOverride { false };
    QStringList m_searchPathOverride;
    QString m_bypassUrlOnce;
};

}
