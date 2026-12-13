#include "config/FallbackLauncher.h"

#include "config/RavelConfig.h"

#include <QDir>
#include <QFileInfo>
#include <QJSEngine>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>

namespace Ravel {

namespace {

bool has_control_chars(QString const& value)
{
    for (QChar const ch : value) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            return true;
    }
    return false;
}

bool is_ravel_basename(QString const& fileName)
{
    QString const lower = fileName.trimmed().toLower();
    return lower == QStringLiteral("ravel")
        || lower == QStringLiteral("ravel-shell")
        || lower == QStringLiteral("raveld")
        || lower.startsWith(QStringLiteral("ravel-shell."))
        || lower == QStringLiteral("xdg-open");
}

QString find_executable_in_paths(QString const& name, QStringList const& searchPathsOverride, bool hasOverride)
{
    if (name.isEmpty() || has_control_chars(name))
        return {};

    if (name.contains(QLatin1Char('/'))) {
        QFileInfo const info(name);
        if (!info.exists() || !info.isFile() || !info.isExecutable())
            return {};
        if (FallbackLauncher::isSelfExecutable(info.absoluteFilePath()))
            return {};
        return info.absoluteFilePath();
    }

    if (is_ravel_basename(name))
        return {};

    QString const found = hasOverride
        ? QStandardPaths::findExecutable(name, searchPathsOverride)
        : QStandardPaths::findExecutable(name);
    if (found.isEmpty() || FallbackLauncher::isSelfExecutable(found))
        return {};
    return found;
}

}

FallbackLauncher::FallbackLauncher(QObject* parent)
    : QObject(parent)
{
}

FallbackLauncher* FallbackLauncher::instance()
{
    static FallbackLauncher* s_instance = new FallbackLauncher();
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
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('-')) || has_control_chars(trimmed))
        return false;

    QUrl const url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;

    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString const host = url.host().trimmed();
    if (host.isEmpty() || host.startsWith(QLatin1Char('-')) || has_control_chars(host))
        return false;

    QString const encoded = url.toString(QUrl::FullyEncoded);
    if (encoded.isEmpty() || encoded.startsWith(QLatin1Char('-')) || has_control_chars(encoded))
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
    QString host = url.host().trimmed().toLower();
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
    QFileInfo const info(programPath);
    if (is_ravel_basename(info.fileName()))
        return true;
    QString const canonical = info.canonicalFilePath();
    if (!canonical.isEmpty() && is_ravel_basename(QFileInfo(canonical).fileName()))
        return true;
    return false;
}

QString FallbackLauncher::resolveBrowserProgram(
    QString const& configuredBrowser,
    QStringList const& searchPathsOverride)
{
    bool const hasOverride = !searchPathsOverride.isEmpty();
    QString const configured = configuredBrowser.trimmed();
    if (configured.isEmpty() || configured == QStringLiteral("auto")) {
        static const QStringList kAutoOrder = {
            QStringLiteral("firefox"),
            QStringLiteral("zen-browser"),
            QStringLiteral("brave"),
            QStringLiteral("chromium"),
            QStringLiteral("google-chrome-stable"),
            QStringLiteral("google-chrome"),
            QStringLiteral("vivaldi"),
            QStringLiteral("librewolf"),
            QStringLiteral("epiphany"),
        };
        for (QString const& candidate : kAutoOrder) {
            QString const resolved = find_executable_in_paths(candidate, searchPathsOverride, hasOverride);
            if (!resolved.isEmpty())
                return resolved;
        }
        return {};
    }

    return find_executable_in_paths(configured, searchPathsOverride, hasOverride);
}

QString FallbackLauncher::displayNameForProgram(QString const& programPath)
{
    QString const base = QFileInfo(programPath).fileName().toLower();
    if (base == QStringLiteral("firefox") || base.startsWith(QStringLiteral("firefox-")))
        return QStringLiteral("Firefox");
    if (base == QStringLiteral("zen-browser") || base == QStringLiteral("zen"))
        return QStringLiteral("Zen Browser");
    if (base == QStringLiteral("brave") || base == QStringLiteral("brave-browser"))
        return QStringLiteral("Brave");
    if (base == QStringLiteral("chromium") || base == QStringLiteral("chromium-browser"))
        return QStringLiteral("Chromium");
    if (base == QStringLiteral("google-chrome-stable") || base == QStringLiteral("google-chrome"))
        return QStringLiteral("Google Chrome");
    if (base == QStringLiteral("vivaldi") || base == QStringLiteral("vivaldi-stable"))
        return QStringLiteral("Vivaldi");
    if (base == QStringLiteral("librewolf"))
        return QStringLiteral("LibreWolf");
    if (base == QStringLiteral("epiphany"))
        return QStringLiteral("GNOME Web");
    return QFileInfo(programPath).fileName();
}

QString FallbackLauncher::candidateHttpUrlFromInput(QString const& rawInput)
{
    QString const trimmed = rawInput.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('-')) || has_control_chars(trimmed))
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

bool FallbackLauncher::matchesConfiguredDomain(QString const& rawUrl) const
{
    QString const host = extractHttpHost(rawUrl);
    if (host.isEmpty())
        return false;
    auto const* cfg = RavelConfig::instance();
    if (!cfg)
        return false;
    for (QString const& pattern : cfg->fallbackDomains()) {
        if (domainMatchesPattern(host, pattern))
            return true;
    }
    return false;
}

QString FallbackLauncher::hostForUrl(QString const& rawUrl) const
{
    return extractHttpHost(rawUrl);
}

QString FallbackLauncher::resolvedBrowserName() const
{
    auto const* cfg = RavelConfig::instance();
    QString const configured = cfg ? cfg->fallbackBrowser() : QStringLiteral("auto");
    QString const program = m_hasSearchPathOverride
        ? resolveBrowserProgram(configured, m_searchPathOverride)
        : resolveBrowserProgram(configured);
    if (program.isEmpty())
        return {};
    return displayNameForProgram(program);
}

bool FallbackLauncher::openInFallback(QString const& rawUrl)
{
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
    bool activateNewTab)
{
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
    QString const program = m_hasSearchPathOverride
        ? resolveBrowserProgram(configured, m_searchPathOverride)
        : resolveBrowserProgram(configured);
    if (program.isEmpty()) {
        emit fallbackFailed(QStringLiteral("No fallback browser found. Set [fallback] browser in config.toml."));
        return false;
    }

    bool const started = QProcess::startDetached(program, QStringList { normalized });
    if (!started) {
        emit fallbackFailed(
            QStringLiteral("Failed to launch %1.").arg(displayNameForProgram(program)));
        return false;
    }

    QString const host = extractHttpHost(normalized);
    QString const display = displayNameForProgram(program);
    emit fallbackLaunched(host, display, normalized, wasAutoRedirect, fromNewTab, sourceTabId, activateNewTab);
    return true;
}

void FallbackLauncher::setSearchPathsForTesting(QStringList const& dirs)
{
    m_hasSearchPathOverride = true;
    m_searchPathOverride = dirs;
}

void FallbackLauncher::clearTestingOverrides()
{
    m_hasSearchPathOverride = false;
    m_searchPathOverride.clear();
    m_bypassUrlOnce.clear();
}

}
