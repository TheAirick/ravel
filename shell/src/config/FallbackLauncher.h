#pragma once

#include "WorkerGroup.h"

#include "config/BrowserDiscovery.h"

#include <QElapsedTimer>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <optional>

namespace Ravel {

// Safe, distro-agnostic fallback browser launcher, desktop-entry-first browser discovery,
// and per-domain escape hatch (RAV-6, RAV-33).
// Enforces strict http:// / https:// URL validation, excludes Ravel/dispatchers/shells,
// and launches strictly via QProcess::startDetached with zero shell interpolation.
class FallbackLauncher : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList availableBrowsers READ availableBrowsers NOTIFY availableBrowsersChanged)
    Q_PROPERTY(QString autoBrowserName READ autoBrowserName NOTIFY availableBrowsersChanged)
    Q_PROPERTY(bool discovering READ discovering NOTIFY discoveringChanged)

public:
    explicit FallbackLauncher(QObject* parent);
    ~FallbackLauncher() override { m_workers.stop(); }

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
    // or a desktop URL dispatcher (`xdg-open`, `gio`, etc.) that could loop back into Ravel.
    static bool isSelfExecutable(QString const& programPath);

    // Resolves a configured browser ("auto", bare name, or explicit path) to an executable path.
    // Returns empty string if none found or if candidate resolves to Ravel itself.
    static QString resolveBrowserProgram(
        QString const& configuredBrowser,
        QStringList const& searchPathsOverride = {});

    // Normalizes a URL bar input (e.g. "netflix.com" -> "https://netflix.com") for auto-redirect matching.
    static QString candidateHttpUrlFromInput(QString const& rawInput);

    QVariantList availableBrowsers() const;
    QString autoBrowserName() const;
    bool discovering() const { return m_discovering; }

    // Triggers an asynchronous background browser scan on a worker thread (never blocks GUI thread).
    Q_INVOKABLE void refreshBrowsers();
    // Triggers refreshBrowsers() only if cache is empty or older than 60 seconds.
    Q_INVOKABLE void ensureDiscovered();
    // Describes how a fallback.browser value resolves: {found, name, commandPreview}.
    Q_INVOKABLE QVariantMap describeBrowserValue(QString const& value);

    // Schedules a low-priority startup warm-up scan 1.5 s after startup idle.
    void scheduleIdleDiscovery();

    Q_INVOKABLE bool openInFallback(QString const& rawUrl, bool isPrivate = false);
    Q_INVOKABLE bool matchesConfiguredDomain(QString const& rawUrl) const;
    Q_INVOKABLE QString fallbackMatchingDomain(QString const& rawUrl) const;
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
        bool activateNewTab = true,
        bool isPrivate = false, bool userActivated = false);

    // Test hooks (override discovery environment so tests use isolated temp XDG dirs and stub
    // scripts and NEVER launch a real visible browser window).
    void setDiscoveryEnvForTesting(DiscoveryEnv const& env);
    void setSearchPathsForTesting(QStringList const& dirs);
    void setDiscoveryThreadHookForTesting(std::function<void()> hook);
    void clearTestingOverrides();

signals:
    void availableBrowsersChanged();
    void discoveringChanged();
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
    WorkerGroup m_workers { this };
    DiscoveryEnv effectiveDiscoveryEnv() const;
    bool launchInternal(
        QString const& rawUrl,
        bool wasAutoRedirect,
        bool fromNewTab,
        int sourceTabId,
        bool activateNewTab);

    std::optional<DiscoveryEnv> m_discoveryEnvOverride;
    std::function<void()> m_discoveryThreadHook;
    QVector<BrowserCandidate> m_cachedBrowsers;
    bool m_hasCompletedDiscovery { false };
    bool m_discovering { false };
    quint64 m_discoveryGeneration { 0 };
    QElapsedTimer m_lastDiscoveryElapsed;
    QTimer m_idleDiscoveryTimer;
    QHash<int, QElapsedTimer> m_redirects;
    QString m_privateConfirmation;
    QElapsedTimer m_confirmationTime;
    QString m_bypassUrlOnce;
};

}
