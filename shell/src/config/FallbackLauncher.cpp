#include "config/FallbackLauncher.h"
#include "config/HostEnvironment.h"

#include "config/RavelConfig.h"
#include "config/TomlLite.h"
#include "config/WebAuthority.h"
#include "model/UrlDisplayParts.h"

#include <QCoreApplication>
#include <QJSEngine>
#include <QMetaObject>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>

namespace Ravel {

namespace {

constexpr qint64 kDiscoveryCacheTtlMs = 60'000;

}

FallbackLauncher::FallbackLauncher(QObject* parent)
    : QObject(parent)
{
    m_idleDiscoveryTimer.setSingleShot(true);
    m_idleDiscoveryTimer.setInterval(1500);
    connect(&m_idleDiscoveryTimer, &QTimer::timeout, this, &FallbackLauncher::ensureDiscovered);
}

FallbackLauncher* FallbackLauncher::instance()
{
    static FallbackLauncher* s_instance = new FallbackLauncher(nullptr);
    return s_instance;
}

FallbackLauncher* FallbackLauncher::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

bool FallbackLauncher::isLaunchableHttpUrl(QString const& rawUrl, QString& outNormalized)
{
    outNormalized.clear();
    QString const trimmed = rawUrl.trimmed();
    if (rawUrl.toUtf8().size() > 8192 || trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('-')) || TomlLite::hasAsciiControlChars(trimmed))
        return false;

    // FIX-04 (DIFF-04 / FALLBACK-02): Reject backslashes in authority before parsing so
    // QUrl::StrictMode cannot diverge from WHATWG on `https://evil.com\@bank.com/`.
    qsizetype const schemeLen = WebAuthority::schemeLength(trimmed);
    if (schemeLen == 0)
        return false;
    QString const rawAuthority = WebAuthority::extract(trimmed, schemeLen);
    if (rawAuthority.isEmpty() || rawAuthority.contains(QLatin1Char('\\')) || rawAuthority.contains(QLatin1Char('@')))
        return false;

    QUrl const url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;

    // Never forward embedded credentials (user:pass@) to an external browser.
    if (!url.userInfo().isEmpty() || !url.userName().isEmpty() || !url.password().isEmpty())
        return false;

    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    int const port = url.port(-1);
    if (port != -1 && (port < 1 || port > 65535))
        return false;

    // Always use ASCII ACE / punycode host so IDN matching and emitted URLs stay canonical.
    QString const host = url.host(QUrl::EncodeUnicode).trimmed();
    if (host.isEmpty() || host.startsWith(QLatin1Char('-')) || TomlLite::hasAsciiControlChars(host))
        return false;

    QString const encoded = url.toString(QUrl::FullyEncoded);
    if (encoded.size() > 8192 || encoded.isEmpty() || encoded.startsWith(QLatin1Char('-')) || TomlLite::hasAsciiControlChars(encoded))
        return false;

    outNormalized = encoded;
    return true;
}

QString FallbackLauncher::extractHttpHost(QString const& rawUrl)
{
    QString normalized;
    if (!isLaunchableHttpUrl(rawUrl, normalized))
        return {};
    QUrl const url(normalized, QUrl::StrictMode);
    QString host = url.host(QUrl::EncodeUnicode).trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    return host;
}

bool FallbackLauncher::domainMatchesPattern(QString const& host, QString const& pattern)
{
    QString cleanHost = host.trimmed().toLower();
    while (cleanHost.endsWith(QLatin1Char('.')))
        cleanHost.chop(1);
    if (cleanHost.isEmpty())
        return false;

    bool ok = false;
    QString const cleanPattern = RavelConfig::normalizeFallbackDomainPattern(pattern, &ok);
    if (!ok)
        return false;

    QString const suffix = cleanPattern.startsWith(QStringLiteral("*."))
        ? cleanPattern.mid(2)
        : cleanPattern;
    if (suffix.isEmpty())
        return false;

    return cleanHost == suffix || cleanHost.endsWith(QLatin1Char('.') + suffix);
}

bool FallbackLauncher::isSelfExecutable(QString const& programPath)
{
    QString const selfExe = QCoreApplication::instance() ? QCoreApplication::applicationFilePath() : QString();
    return BrowserDiscovery::isSelfOrDispatcherProgram(programPath, selfExe);
}

QString FallbackLauncher::resolveBrowserProgram(
    QString const& configuredBrowser,
    QStringList const& searchPathsOverride)
{
    DiscoveryEnv env;
    if (!searchPathsOverride.isEmpty()) {
        env.pathDirs = searchPathsOverride;
        if (QCoreApplication::instance())
            env.selfExecutable = QCoreApplication::applicationFilePath();
    } else {
        env = BrowserDiscovery::systemDiscoveryEnv();
    }

    auto const spec = BrowserDiscovery::resolveLaunch(
        configuredBrowser,
        QStringLiteral("https://example.com"),
        {},
        env);
    return spec.has_value() ? spec->program : QString();
}

QString FallbackLauncher::candidateHttpUrlFromInput(QString const& rawInput)
{
    QString const trimmed = rawInput.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('-')) || TomlLite::hasAsciiControlChars(trimmed))
        return {};

    QString normalized;
    if (isLaunchableHttpUrl(trimmed, normalized))
        return normalized;

    // If user typed a bare domain like "netflix.com" or "open.spotify.com/track/1" (no spaces, no scheme),
    // treat as https:// for fallback domain checks.
    if (trimmed.contains(QStringLiteral("://"))
        || trimmed.startsWith(QStringLiteral("about:"), Qt::CaseInsensitive)
        || trimmed.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive)
        || trimmed.startsWith(QStringLiteral("javascript:"), Qt::CaseInsensitive)
        || trimmed.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
        return {};
    }
    for (QChar const ch : trimmed) {
        if (ch.isSpace())
            return {};
    }
    if (!trimmed.contains(QLatin1Char('.')))
        return {};

    if (isLaunchableHttpUrl(QStringLiteral("https://") + trimmed, normalized))
        return normalized;
    return {};
}

DiscoveryEnv FallbackLauncher::effectiveDiscoveryEnv() const
{
    if (m_discoveryEnvOverride.has_value())
        return *m_discoveryEnvOverride;
    return BrowserDiscovery::systemDiscoveryEnv();
}

QVariantList FallbackLauncher::availableBrowsers() const
{
    QVariantList out;
    out.reserve(m_cachedBrowsers.size());
    for (auto const& c : m_cachedBrowsers) {
        QVariantMap row;
        row.insert(QStringLiteral("id"), c.id);
        row.insert(QStringLiteral("name"), c.name);
        row.insert(QStringLiteral("configValue"), c.configValue);
        row.insert(QStringLiteral("detail"), c.detail);
        row.insert(QStringLiteral("isSystemDefault"), c.isSystemDefault);
        row.insert(QStringLiteral("autoEligible"), c.autoEligible);
        out.append(row);
    }
    return out;
}

QString FallbackLauncher::autoBrowserName() const
{
    auto const chosen = BrowserDiscovery::resolveAuto(m_cachedBrowsers);
    return chosen.has_value() ? chosen->name : QString();
}

void FallbackLauncher::scheduleIdleDiscovery()
{
    if (!m_hasCompletedDiscovery && !m_discovering)
        m_idleDiscoveryTimer.start();
}

void FallbackLauncher::ensureDiscovered()
{
    if (m_discovering)
        return;
    if (!m_hasCompletedDiscovery || !m_lastDiscoveryElapsed.isValid()
        || m_lastDiscoveryElapsed.elapsed() >= kDiscoveryCacheTtlMs) {
        refreshBrowsers();
    }
}

void FallbackLauncher::refreshBrowsers()
{
    m_idleDiscoveryTimer.stop();
    quint64 const gen = ++m_discoveryGeneration;
    if (!m_discovering) {
        m_discovering = true;
        emit discoveringChanged();
    }

    DiscoveryEnv const env = effectiveDiscoveryEnv();
    auto const threadHook = m_discoveryThreadHook;
    QPointer<FallbackLauncher> self(this);

    QThreadPool::globalInstance()->start([self, gen, env, threadHook]() {
        if (threadHook)
            threadHook();
        QVector<BrowserCandidate> found = BrowserDiscovery::discoverBrowsers(env);
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self,
            [self, gen, found = std::move(found)]() mutable {
                if (!self || gen != self->m_discoveryGeneration)
                    return;
                self->m_cachedBrowsers = std::move(found);
                self->m_hasCompletedDiscovery = true;
                self->m_lastDiscoveryElapsed.restart();
                bool const wasDiscovering = self->m_discovering;
                self->m_discovering = false;
                if (wasDiscovering)
                    emit self->discoveringChanged();
                emit self->availableBrowsersChanged();
            },
            Qt::QueuedConnection);
    }, /*priority=*/-1);
}

QVariantMap FallbackLauncher::describeBrowserValue(QString const& value)
{
    QVariantMap out;
    auto const spec = BrowserDiscovery::resolveLaunch(
        value,
        QStringLiteral("https://example.com"),
        m_cachedBrowsers,
        effectiveDiscoveryEnv());
    if (!spec.has_value()) {
        out.insert(QStringLiteral("found"), false);
        out.insert(QStringLiteral("name"), QString());
        out.insert(QStringLiteral("commandPreview"), QString());
        return out;
    }
    out.insert(QStringLiteral("found"), true);
    out.insert(QStringLiteral("name"), spec->displayName);
    out.insert(QStringLiteral("commandPreview"), spec->commandPreview);
    return out;
}

bool FallbackLauncher::matchesConfiguredDomain(QString const& rawUrl) const
{
    return !fallbackMatchingDomain(rawUrl).isEmpty();
}

QString FallbackLauncher::fallbackMatchingDomain(QString const& rawUrl) const
{
    QString const host = extractHttpHost(rawUrl);
    if (host.isEmpty())
        return {};
    auto const* cfg = RavelConfig::instance();
    if (!cfg)
        return {};
    QString parentMatch;
    for (QString const& pattern : cfg->fallbackDomains()) {
        if (!domainMatchesPattern(host, pattern))
            continue;
        bool ok = false;
        QString const cleanPattern = RavelConfig::normalizeFallbackDomainPattern(pattern, &ok);
        if (ok && cleanPattern == host)
            return pattern;
        if (parentMatch.isEmpty())
            parentMatch = pattern;
    }
    return parentMatch;
}

QString FallbackLauncher::hostForUrl(QString const& rawUrl) const
{
    return extractHttpHost(rawUrl);
}

QString FallbackLauncher::resolvedBrowserName() const
{
    auto const* cfg = RavelConfig::instance();
    QString const configured = cfg ? cfg->fallbackBrowser() : QStringLiteral("auto");
    auto const spec = BrowserDiscovery::resolveLaunch(
        configured,
        QStringLiteral("https://example.com"),
        m_cachedBrowsers,
        effectiveDiscoveryEnv());
    return spec.has_value() ? spec->displayName : QString();
}

bool FallbackLauncher::openInFallback(QString const& rawUrl, bool isPrivate)
{
    if (isPrivate) {
        QString url;
        if (!isLaunchableHttpUrl(rawUrl, url))
            return false;
        if (!m_confirmationTime.isValid() || m_confirmationTime.hasExpired(5000) || m_privateConfirmation != url) {
            m_privateConfirmation = url;
            m_confirmationTime.start();
            QTimer::singleShot(5001, this, [this] {
                if (m_confirmationTime.hasExpired(5000))
                    m_privateConfirmation.clear();
            });
            emit fallbackFailed(tr("This link will leave private browsing. Choose Open in Fallback Browser again to continue."));
            return false;
        }
        m_privateConfirmation.clear();
        m_confirmationTime.invalidate();
    }
    return launchInternal(rawUrl, /*wasAutoRedirect=*/false, /*fromNewTab=*/false, /*sourceTabId=*/-1, /*activateNewTab=*/true);
}

bool FallbackLauncher::toggleDomainFallback(QString const& rawUrl)
{
    QString const host = extractHttpHost(rawUrl);
    if (host.isEmpty())
        return false;
    auto* cfg = RavelConfig::instance();
    if (!cfg)
        return false;
    bool const currentlyMatched = matchesConfiguredDomain(rawUrl);
    return cfg->setFallbackDomainEnabled(host, !currentlyMatched);
}

bool FallbackLauncher::disableDomainForSite(QString const& host)
{
    auto* cfg = RavelConfig::instance();
    if (!cfg || host.trimmed().isEmpty())
        return false;
    return cfg->setFallbackDomainEnabled(host, false);
}

void FallbackLauncher::allowUrlOnce(QString const& rawUrl)
{
    QString normalized;
    if (isLaunchableHttpUrl(rawUrl, normalized))
        m_bypassUrlOnce = normalized;
}

bool FallbackLauncher::tryAutoRedirect(
    QString const& rawUrl,
    bool fromNewTab,
    int sourceTabId,
    bool activateNewTab,
    bool isPrivate, bool userActivated)
{
    // FIX-04 (L3-04 / L4-64): Never auto-redirect a Private/Sandboxed Space URL out into an
    // external non-sandboxed fallback browser.
    if (isPrivate || !userActivated)
        return false;

    auto const* cfg = RavelConfig::instance();
    if (!cfg || !cfg->fallbackAutoRedirect() || cfg->fallbackDomains().isEmpty())
        return false;

    QString normalized;
    if (!isLaunchableHttpUrl(rawUrl, normalized))
        return false;

    if (!m_bypassUrlOnce.isEmpty() && m_bypassUrlOnce == normalized) {
        m_bypassUrlOnce.clear();
        return false;
    }

    if (!matchesConfiguredDomain(normalized))
        return false;

    m_redirects.removeIf([](auto const& it) { return it.value().hasExpired(2000); });
    if (m_redirects.contains(sourceTabId))
        return false;
    m_redirects[sourceTabId].start();
    return launchInternal(normalized, /*wasAutoRedirect=*/true, fromNewTab, sourceTabId, activateNewTab);
}

bool FallbackLauncher::launchInternal(
    QString const& rawUrl,
    bool wasAutoRedirect,
    bool fromNewTab,
    int sourceTabId,
    bool activateNewTab)
{
    QString normalized;
    if (!isLaunchableHttpUrl(rawUrl, normalized)) {
        emit fallbackFailed(QStringLiteral("Only http:// and https:// pages can open in a fallback browser."));
        return false;
    }

    auto const* cfg = RavelConfig::instance();
    QString const configured = cfg ? cfg->fallbackBrowser() : QStringLiteral("auto");
    auto const spec = BrowserDiscovery::resolveLaunch(
        configured,
        normalized,
        m_cachedBrowsers,
        effectiveDiscoveryEnv());
    if (!spec.has_value()) {
        emit fallbackFailed(QStringLiteral("No fallback browser found. Choose one in Settings."));
        return false;
    }

    bool const started = HostEnvironment::startDetachedExternalApp(spec->program, spec->args);
    if (!started) {
        emit fallbackFailed(
            QStringLiteral("Failed to launch %1.").arg(spec->displayName));
        return false;
    }

    QString const host = extractHttpHost(normalized);
    emit fallbackLaunched(host, spec->displayName, normalized, wasAutoRedirect, fromNewTab, sourceTabId, activateNewTab);
    return true;
}

void FallbackLauncher::setDiscoveryEnvForTesting(DiscoveryEnv const& env)
{
    ++m_discoveryGeneration;
    m_idleDiscoveryTimer.stop();
    m_discoveryEnvOverride = env;
    m_cachedBrowsers.clear();
    m_hasCompletedDiscovery = false;
    if (m_discovering) {
        m_discovering = false;
        emit discoveringChanged();
    }
    emit availableBrowsersChanged();
}

void FallbackLauncher::setSearchPathsForTesting(QStringList const& dirs)
{
    DiscoveryEnv env;
    env.pathDirs = dirs;
    if (QCoreApplication::instance())
        env.selfExecutable = QCoreApplication::applicationFilePath();
    setDiscoveryEnvForTesting(env);
}

void FallbackLauncher::setDiscoveryThreadHookForTesting(std::function<void()> hook)
{
    m_discoveryThreadHook = std::move(hook);
}

void FallbackLauncher::clearTestingOverrides()
{
    ++m_discoveryGeneration;
    m_idleDiscoveryTimer.stop();
    m_discoveryEnvOverride.reset();
    m_discoveryThreadHook = nullptr;
    m_cachedBrowsers.clear();
    m_hasCompletedDiscovery = false;
    if (m_discovering) {
        m_discovering = false;
        emit discoveringChanged();
    }
    m_bypassUrlOnce.clear();
    emit availableBrowsersChanged();
}

}
