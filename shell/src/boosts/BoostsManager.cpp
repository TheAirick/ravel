#include "config/LocalTrustStore.h"
#include "boosts/BoostsManager.h"
#include "config/HostEnvironment.h"
#include "config/PrivateFolders.h"

#include "config/RavelConfig.h"
#include "config/SafeFileRead.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <sys/stat.h>

namespace Ravel {

namespace {

bool isOffscreenOrSandboxMode()
{
    if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
        return true;
    return !qEnvironmentVariable("RAVEL_TEST_SANDBOX").trimmed().isEmpty();
}

}

BoostsManager::BoostsManager(QObject* parent)
    : QObject(parent)
{
    m_reloadDebounceTimer.setSingleShot(true);
    m_reloadDebounceTimer.setInterval(120);
    connect(&m_reloadDebounceTimer, &QTimer::timeout, this, [this]() {
        reload();
    });

    auto scheduleReload = [this](QString const& path) {
        if (!m_watchEnabled)
            return;
        // Other programs change ~/.config too: only the folder we wait for matters there. If we still
        // watch boosts/ but it's gone, it was renamed away or was a link that was removed: this is the
        // only sign of that.
        if (path == m_folderAboveBoosts && nearestExistingFolder(boostsDirPath()) == path
            && !m_watcher.directories().contains(boostsDirPath()))
            return;
        m_reloadDebounceTimer.start();
    };
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, scheduleReload);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, scheduleReload);

    connectConfigSignals();
    loadFromDisk();
    updateFileWatchers();
}

BoostsManager* BoostsManager::instance()
{
    static BoostsManager* s_instance = new BoostsManager(nullptr);
    return s_instance;
}

BoostsManager* BoostsManager::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString BoostsManager::defaultBoostsDir()
{
    QString configBase = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    if (configBase.isEmpty())
        configBase = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (configBase.isEmpty())
        configBase = QDir::homePath() + QStringLiteral("/.config");
    return QDir(configBase).filePath(QStringLiteral("ravel/boosts"));
}

bool BoostsManager::isWebBoostEligibleUrl(QString const& rawUrl, QString* outNormalizedHost)
{
    if (outNormalizedHost)
        outNormalizedHost->clear();

    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return false;

    QUrl const url(trimmed);
    if (!url.isValid() || url.isRelative())
        return false;

    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return false;

    QString host = url.host(QUrl::FullyEncoded).trimmed().toLower();
    if (host.endsWith(QLatin1Char('.')))
        host.chop(1);

    bool ok = false;
    QString const normalized = RavelConfig::normalizeBoostDomain(host, &ok);
    if (!ok || normalized.isEmpty())
        return false;

    if (outNormalizedHost)
        *outNormalizedHost = normalized;
    return true;
}

QStringList BoostsManager::matchingDomainsForHost(QString const& normalizedHost)
{
    bool ok = false;
    QString const clean = RavelConfig::normalizeBoostDomain(normalizedHost, &ok);
    if (!ok || clean.isEmpty())
        return {};

    if (clean == QStringLiteral("localhost") || clean == QStringLiteral("127.0.0.1"))
        return { clean };

    QStringList const labels = clean.split(QLatin1Char('.'));
    if (labels.size() < 2)
        return {};

    // Parent-first then specific (e.g. sub.example.com -> ["example.com", "sub.example.com"]).
    QStringList matches;
    for (qsizetype start = labels.size() - 2; start >= 0; --start) {
        QString candidate;
        for (qsizetype i = start; i < labels.size(); ++i) {
            if (i > start)
                candidate.append(QLatin1Char('.'));
            candidate.append(labels.at(i));
        }
        bool candOk = false;
        QString const validated = RavelConfig::normalizeBoostDomain(candidate, &candOk);
        if (candOk && !validated.isEmpty() && !matches.contains(validated))
            matches.append(validated);
    }
    return matches;
}

QString BoostsManager::parseBoostFilenameDomain(QString const& fileName, QString* outKind)
{
    if (outKind)
        outKind->clear();

    if (fileName.isEmpty()
        || fileName.contains(QLatin1Char('/'))
        || fileName.contains(QLatin1Char('\\'))
        || fileName.contains(QStringLiteral(".."))) {
        return {};
    }

    QString stem;
    QString kind;
    if (fileName.endsWith(QStringLiteral(".css"))) {
        stem = fileName.left(fileName.size() - 4);
        kind = QStringLiteral("css");
    } else if (fileName.endsWith(QStringLiteral(".js"))) {
        stem = fileName.left(fileName.size() - 3);
        kind = QStringLiteral("js");
    } else {
        return {};
    }

    bool ok = false;
    QString const normalized = RavelConfig::normalizeBoostDomain(stem, &ok);
    // Strict lowercase stem equality (fail closed against uppercase/whitespace/weird filenames).
    if (!ok || normalized.isEmpty() || normalized != stem)
        return {};

    if (outKind)
        *outKind = kind;
    return normalized;
}

QString BoostsManager::buildCssInjectionScript(QString const& cssText)
{
    if (cssText.isEmpty()) {
        return QStringLiteral(
            "(() => { try { const el = document.getElementById(\"ravel-boost-css\"); "
            "if (el) el.remove(); } catch (_) {} })()");
    }

    QJsonObject payload;
    payload.insert(QStringLiteral("css"), cssText);
    QString jsonText = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    // Escape JS line/paragraph separators that are valid in JSON but break JS literals in older engines.
    jsonText.replace(QChar(0x2028), QStringLiteral("\\u2028"));
    jsonText.replace(QChar(0x2029), QStringLiteral("\\u2029"));

    // Direct concatenation ONLY (never chained QString::arg on untrusted CSS!).
    return QStringLiteral(
               "(() => { try { const __b = ")
        + jsonText
        + QStringLiteral(
            "; let __el = document.getElementById(\"ravel-boost-css\"); "
            "if (!__el) { __el = document.createElement(\"style\"); __el.id = \"ravel-boost-css\"; "
            "const __parent = document.head || document.documentElement; if (__parent) __parent.appendChild(__el); } "
            "if (__el) __el.textContent = __b.css; } catch (_) {} })()");
}

QString BoostsManager::buildJsInjectionScript(QString const& jsText)
{
    if (jsText.isEmpty())
        return {};
    // Direct concatenation ONLY (never chained QString::arg on user JS!).
    return QStringLiteral("(() => {\n") + jsText + QStringLiteral("\n})();");
}

QString BoostsManager::starterBoostTemplate(QString const& domain)
{
    return QStringLiteral("/* Ravel Site Boost for ")
        + domain
        + QStringLiteral(
            " */\n"
            "/* Changes save and hot-reload immediately on open tabs. */\n\n"
            "/* Example:\n"
            "body {\n"
            "  font-family: system-ui, sans-serif !important;\n"
            "}\n"
            "*/\n");
}

RavelConfig* BoostsManager::effectiveConfig() const
{
    return m_configOverride ? m_configOverride.data() : RavelConfig::instance();
}

void BoostsManager::connectConfigSignals()
{
    if (m_configConn)
        disconnect(m_configConn);

    auto* cfg = effectiveConfig();
    if (!cfg)
        return;

    m_lastBoostsEnabled = cfg->boostsEnabled();
    m_lastBoostsAllowJs = cfg->boostsAllowJs();
    m_lastDisabledDomains = cfg->boostsDisabledDomains();

    m_configConn = connect(cfg, &RavelConfig::configChanged, this, [this]() {
        auto* c = effectiveConfig();
        if (!c)
            return;
        bool const changed = (m_lastBoostsEnabled != c->boostsEnabled())
            || (m_lastBoostsAllowJs != c->boostsAllowJs())
            || (m_lastDisabledDomains != c->boostsDisabledDomains());
        if (!changed)
            return;
        m_lastBoostsEnabled = c->boostsEnabled();
        m_lastBoostsAllowJs = c->boostsAllowJs();
        m_lastDisabledDomains = c->boostsDisabledDomains();
        emit boostsChanged();
        applyCssToAllOpenViews();
    });
}

QString BoostsManager::boostsDirPath() const
{
    return m_boostsDirOverride.has_value() ? *m_boostsDirOverride : defaultBoostsDir();
}

QString BoostsManager::boostsDirDisplayPath() const
{
    QString const path = boostsDirPath();
    QString const home = QDir::homePath();
    if (!home.isEmpty() && path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

int BoostsManager::activeBoostCount() const
{
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->boostsEnabled())
        return 0;
    int count = 0;
    for (auto it = m_boosts.constBegin(); it != m_boosts.constEnd(); ++it) {
        if (!cfg->isBoostDomainDisabled(it.key()))
            ++count;
    }
    return count;
}

void BoostsManager::bindTabManager(TabManager* tabManager)
{
    if (m_tabManager == tabManager)
        return;

    if (m_tabManager)
        disconnect(m_tabManager, nullptr, this, nullptr);

    for (auto const& connections : std::as_const(m_viewLoadConnections)) {
        for (auto const& connection : connections)
            disconnect(connection);
    }
    m_viewLoadConnections.clear();
    m_jsAppliedGeneration.clear();
    m_viewsWithBoostCss.clear();

    m_tabManager = tabManager;
    if (!m_tabManager)
        return;

    connect(m_tabManager, &TabManager::tabWebViewAttached, this, [this](int, RavelWebViewItem* view) {
        attachViewSignals(view);
    });
    connect(m_tabManager, &TabManager::tabWebViewDetaching, this, [this](int tabId) {
        if (!m_tabManager)
            return;
        auto* view = m_tabManager->webViewForTab(tabId);
        if (!view)
            return;
        auto connIt = m_viewLoadConnections.find(view);
        if (connIt != m_viewLoadConnections.end()) {
            for (auto const& connection : std::as_const(connIt.value()))
                disconnect(connection);
            m_viewLoadConnections.erase(connIt);
        }
        m_jsAppliedGeneration.remove(view);
        m_viewsWithBoostCss.remove(view);
    });

    for (TabEntry const& tab : m_tabManager->tabs()) {
        if (tab.webView)
            attachViewSignals(tab.webView);
    }
}

void BoostsManager::attachViewSignals(RavelWebViewItem* view)
{
    if (!view || m_viewLoadConnections.contains(view))
        return;

    QPointer<RavelWebViewItem> viewPtr(view);
    auto applyToLoadedPage = [this, viewPtr](QString const& loadedUrl) {
        if (viewPtr)
            applyBoostsOnLoadFinished(viewPtr.data(), loadedUrl);
    };
    // Boosts don't run in Mini Ravel, so a page that started there gets them when it becomes a tab.
    m_viewLoadConnections.insert(view,
        { connect(view, &RavelWebViewItem::loadFinished, this, applyToLoadedPage),
            connect(view, &RavelWebViewItem::pageAdopted, this, applyToLoadedPage) });

    connect(view, &QObject::destroyed, this, [this, view]() {
        m_viewLoadConnections.remove(view);
        m_jsAppliedGeneration.remove(view);
        m_viewsWithBoostCss.remove(view);
    });

    if (view->hasLivePageView() && isWebBoostEligibleUrl(view->url()))
        applyCssToView(view);
}

QVariantList BoostsManager::discoveredDomains() const
{
    auto* cfg = effectiveConfig();
    QVariantList out;
    out.reserve(m_boosts.size());
    for (auto it = m_boosts.constBegin(); it != m_boosts.constEnd(); ++it) {
        QString const& domain = it.key();
        DomainBoostFiles const& files = it.value();
        QVariantMap item;
        item.insert(QStringLiteral("domain"), domain);
        item.insert(QStringLiteral("hasCss"), files.hasCss);
        item.insert(QStringLiteral("hasJs"), files.hasJs);
        item.insert(QStringLiteral("enabled"), cfg ? !cfg->isBoostDomainDisabled(domain) : true);
        out.append(item);
    }
    return out;
}

QVariantMap BoostsManager::boostStateForUrl(QString const& rawUrl) const
{
    QVariantMap result;
    QString host;
    bool const eligible = isWebBoostEligibleUrl(rawUrl, &host);
    result.insert(QStringLiteral("eligible"), eligible);
    result.insert(QStringLiteral("host"), host);
    result.insert(QStringLiteral("exists"), false);
    result.insert(QStringLiteral("domain"), QString());
    result.insert(QStringLiteral("hasCss"), false);
    result.insert(QStringLiteral("hasJs"), false);
    result.insert(QStringLiteral("enabled"), false);
    result.insert(QStringLiteral("fileLabel"), QString());

    if (!eligible || host.isEmpty())
        return result;

    auto* cfg = effectiveConfig();
    QStringList const candidates = matchingDomainsForHost(host);
    for (QString const& candidate : candidates) {
        auto it = m_boosts.constFind(candidate);
        if (it == m_boosts.constEnd())
            continue;
        DomainBoostFiles const& files = it.value();
        QString fileLabel;
        if (files.hasCss && files.hasJs)
            fileLabel = candidate + QStringLiteral(".css + .js");
        else if (files.hasCss)
            fileLabel = candidate + QStringLiteral(".css");
        else if (files.hasJs)
            fileLabel = candidate + QStringLiteral(".js");

        result.insert(QStringLiteral("exists"), true);
        result.insert(QStringLiteral("domain"), candidate);
        result.insert(QStringLiteral("hasCss"), files.hasCss);
        result.insert(QStringLiteral("hasJs"), files.hasJs);
        result.insert(QStringLiteral("enabled"), cfg ? !cfg->isBoostDomainDisabled(candidate) : true);
        result.insert(QStringLiteral("fileLabel"), fileLabel);
        return result;
    }

    return result;
}

void BoostsManager::setDomainEnabled(QString const& domain, bool enabled)
{
    auto* cfg = effectiveConfig();
    if (!cfg)
        return;
    bool const changed = cfg->setBoostDomainDisabled(domain, !enabled);
    if (changed) {
        // configChanged handler also fires, but ensure deterministic immediate update.
        m_lastDisabledDomains = cfg->boostsDisabledDomains();
        emit boostsChanged();
        applyCssToAllOpenViews();
    }
}

QVariantMap BoostsManager::createStarterBoost(QString const& rawDomain)
{
    QVariantMap result;
    result.insert(QStringLiteral("ok"), false);
    result.insert(QStringLiteral("created"), false);

    bool ok = false;
    QString const domain = RavelConfig::extractBoostDomainFromUserInput(rawDomain, &ok);
    if (!ok || domain.isEmpty()) {
        result.insert(QStringLiteral("error"), QStringLiteral("Enter a valid domain like example.com or news.ycombinator.com."));
        return result;
    }

    QString const dirPath = boostsDirPath();
    QDir dir(dirPath);
    if (!dir.exists()) {
        if (!makePrivateFolder(dirPath)) {
            result.insert(QStringLiteral("error"), QStringLiteral("Could not create boosts folder."));
            return result;
        }

    }

    QString const filePath = dir.filePath(domain + QStringLiteral(".css"));
    bool created = false;
    if (QFileInfo(filePath).isSymLink()) {
        result.insert("error", tr("Choose a regular boost file."));
        return result;
    }
    if (!QFileInfo::exists(filePath)) {
        created = SafeStateFile::write(filePath, starterBoostTemplate(domain).toUtf8(), true);
        if (!created) {
            result.insert("error", tr("Could not create boost file."));
            return result;
        }
    }

    reload();

    result.insert(QStringLiteral("ok"), true);
    result.insert(QStringLiteral("domain"), domain);
    result.insert(QStringLiteral("path"), filePath);
    result.insert(QStringLiteral("created"), created);
    result.insert(QStringLiteral("error"), QString());
    return result;
}

bool BoostsManager::openBoostFile(QString const& domain)
{
    bool ok = false;
    QString const normalized = RavelConfig::normalizeBoostDomain(domain, &ok);
    if (!ok || normalized.isEmpty())
        return false;

    QString filePath;
    auto it = m_boosts.constFind(normalized);
    if (it != m_boosts.constEnd()) {
        if (it->hasCss && !it->cssPath.isEmpty())
            filePath = it->cssPath;
        else if (it->hasJs && !it->jsPath.isEmpty())
            filePath = it->jsPath;
    }
    if (filePath.isEmpty())
        filePath = QDir(boostsDirPath()).filePath(normalized + QStringLiteral(".css"));

    if (!QFileInfo::exists(filePath))
        return false;

    if (m_openFolderHook)
        return m_openFolderHook(filePath);

    if (isOffscreenOrSandboxMode())
        return true;

    return HostEnvironment::openUrl(QUrl::fromLocalFile(filePath));
}

bool BoostsManager::openBoostsFolder()
{
    QString const dirPath = boostsDirPath();
    if (!makePrivateFolder(dirPath))
        return false;


    if (m_openFolderHook)
        return m_openFolderHook(dirPath);

    if (isOffscreenOrSandboxMode())
        return true;

    return HostEnvironment::openUrl(QUrl::fromLocalFile(dirPath));
}

void BoostsManager::reload()
{
    loadFromDisk();
    updateFileWatchers();
    emit boostsChanged();
    applyCssToAllOpenViews();
}

void BoostsManager::loadFromDisk()
{
    ++m_scriptRevision;
    m_boosts.clear();
    m_watchedFilePaths.clear();

    QString const dirPath = boostsDirPath();
    QDir const dir(dirPath);
    if (!dir.exists())
        return;

    QFileInfoList const entries = dir.entryInfoList(
        QDir::Files | QDir::Readable | QDir::NoDotAndDotDot,
        QDir::Name);

    for (QFileInfo const& info : entries) {
        QString kind;
        QString const domain = parseBoostFilenameDomain(info.fileName(), &kind);
        if (domain.isEmpty() || kind.isEmpty())
            continue;

        QString const absPath = info.absoluteFilePath();
        auto const read = LocalTrustStore::read(absPath, kMaxBoostFileBytes, dirPath);
        if (read.status != ReadFileStatus::Ok)
            continue;

        DomainBoostFiles& slot = m_boosts[domain];
        if (kind == QStringLiteral("css")) {
            slot.hasCss = true;
            slot.cssContent = read.content;
            slot.cssPath = absPath;
        } else if (kind == QStringLiteral("js")) {
            slot.hasJs = true;
            slot.jsContent = read.content;
            slot.jsPath = absPath;
            slot.jsHash = LocalTrustStore::digest(read.rawBytes);
            LocalTrustStore::check("boosts_js", domain, absPath, slot.jsHash,
                tr("Allow %1 to run on %2 and its subdomains. Review the script first.").arg(absPath, domain));
        }
        m_watchedFilePaths.append(absPath);
    }
}

void BoostsManager::updateFileWatchers()
{
    QStringList const existingDirs = m_watcher.directories();
    if (!existingDirs.isEmpty())
        m_watcher.removePaths(existingDirs);
    QStringList const existingFiles = m_watcher.files();
    if (!existingFiles.isEmpty())
        m_watcher.removePaths(existingFiles);

    if (!m_watchEnabled)
        return;

    QString const dirPath = boostsDirPath();
    QFileInfo const dirInfo(dirPath);
    if (dirInfo.exists() && dirInfo.isDir()) {
        m_watcher.addPath(dirPath);
    }

    // Always also watch the parent (~/.config/ravel), so creating/recreating boosts/ is detected. On a
    // new account it isn't there yet: then the nearest folder above it, until ravel/ appears.
    m_folderAboveBoosts = nearestExistingFolder(QFileInfo(dirPath).absolutePath());
    if (!m_folderAboveBoosts.isEmpty())
        m_watcher.addPath(m_folderAboveBoosts);

    for (QString const& filePath : m_watchedFilePaths) {
        if (QFileInfo::exists(filePath))
            m_watcher.addPath(filePath);
    }
}

QString BoostsManager::combinedCssForUrl(QString const& rawUrl, bool isPrivate) const
{
    return isPrivate ? QString {} : combinedForUrl(rawUrl, BoostKind::Css);
}

QString BoostsManager::combinedJsForUrl(QString const& rawUrl, bool isPrivate) const
{
    return isPrivate ? QString {} : combinedForUrl(rawUrl, BoostKind::Js);
}

QStringList BoostsManager::scriptDomains() const
{
    QStringList domains;
    for (auto it = m_boosts.cbegin(); it != m_boosts.cend(); ++it) {
        if (it->hasJs)
            domains.append(it.key());
    }
    return domains;
}

bool BoostsManager::confirmScripts(QStringList const& domains, int revision)
{
    if (revision != m_scriptRevision || domains != scriptDomains())
        return false;
    for (auto const& domain : domains) {
        auto const& boost = m_boosts.value(domain);
        if (!LocalTrustStore::approve("boosts_js", domain, boost.jsPath, boost.jsHash))
            return false;
    }
    return true;
}

QString BoostsManager::combinedForUrl(QString const& rawUrl, BoostKind kind) const
{
    bool const js = kind == BoostKind::Js;
    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->boostsEnabled() || (js && !cfg->boostsAllowJs()))
        return {};

    QString host;
    if (!isWebBoostEligibleUrl(rawUrl, &host))
        return {};

    if (QUrl(rawUrl).scheme() != "https" && !(m_boostsDirOverride && host == "127.0.0.1"))
        return {};
    QStringList const domains = matchingDomainsForHost(host);
    QStringList parts;
    for (QString const& dom : domains) {
        if (cfg->isBoostDomainDisabled(dom))
            continue;
        auto const it = m_boosts.constFind(dom);
        if (it == m_boosts.constEnd() || !(js ? it->hasJs : it->hasCss))
            continue;
        if (js) {
            auto const current = LocalTrustStore::read(it->jsPath, kMaxBoostFileBytes, boostsDirPath());
            if (current.status != ReadFileStatus::Ok || LocalTrustStore::digest(current.rawBytes) != it->jsHash
                || !LocalTrustStore::approved("boosts_js", dom, it->jsPath, it->jsHash))
                continue;
            parts.append(current.content);
            continue;
        }
        QString const& content = it->cssContent;
        if (!content.isEmpty())
            parts.append(content);
    }
    return parts.join(js ? QStringLiteral("\n;\n") : QStringLiteral("\n\n"));
}

void BoostsManager::applyCssToView(RavelWebViewItem* view)
{
    if (!view || view->privateSession() || !view->hasLivePageView() || view->isLoading())
        return;

    QString const url = view->url();
    if (!isWebBoostEligibleUrl(url))
        return;

    QString const css = combinedCssForUrl(url, view->privateSession());
    if (css.isEmpty()) {
        if (!m_viewsWithBoostCss.remove(view))
            return;
    } else {
        m_viewsWithBoostCss.insert(view);
    }
    view->runBoostScript(buildCssInjectionScript(css));
}

void BoostsManager::applyBoostsOnLoadFinished(RavelWebViewItem* view, QString const& loadedUrl)
{
    if (!view || view->privateSession() || !view->hasLivePageView())
        return;

    QString const effectiveUrl = loadedUrl.isEmpty() ? view->url() : loadedUrl;
    if (!isWebBoostEligibleUrl(effectiveUrl))
        return;

    // RAV-160: skip sending a no-op #ravel-boost-css removal script on every loadFinished when
    // no boost CSS was ever applied to this view. Still send removal when navigating away from
    // a boosted domain or after disabling a previously applied boost.
    QString const css = combinedCssForUrl(effectiveUrl, view->privateSession());
    if (!css.isEmpty()) {
        m_viewsWithBoostCss.insert(view);
        view->runBoostScript(buildCssInjectionScript(css));
    } else if (m_viewsWithBoostCss.remove(view)) {
        view->runBoostScript(buildCssInjectionScript(css));
    }

    QString const js = combinedJsForUrl(effectiveUrl, view->privateSession());
    if (!js.isEmpty()) {
        quint64 const navGen = view->navigationGeneration();
        auto const prevIt = m_jsAppliedGeneration.constFind(view);
        if (prevIt == m_jsAppliedGeneration.constEnd() || prevIt.value() != navGen) {
            m_jsAppliedGeneration.insert(view, navGen);
            view->runBoostScript(buildJsInjectionScript(js));
        }
    }
}

void BoostsManager::applyCssToAllOpenViews()
{
    if (!m_tabManager)
        return;

    for (TabEntry const& tab : m_tabManager->tabs()) {
        if (!tab.internalPage.isEmpty() || !tab.webView || !tab.webView->hasLivePageView() || tab.webView->isLoading())
            continue;
        if (!isWebBoostEligibleUrl(tab.webView->url()))
            continue;
        applyCssToView(tab.webView);
    }
}

void BoostsManager::setBoostsDirForTesting(QString const& dirPath, bool watchDir)
{
    m_boostsDirOverride = dirPath;
    m_watchEnabled = watchDir;
    reload();
}

void BoostsManager::setConfigForTesting(RavelConfig* config)
{
    m_configOverride = config;
    connectConfigSignals();
    emit boostsChanged();
}

void BoostsManager::setOpenFolderHookForTesting(std::function<bool(QString const&)> hook)
{
    m_openFolderHook = std::move(hook);
}

void BoostsManager::clearTestingOverrides()
{
    m_boostsDirOverride.reset();
    m_configOverride.clear();
    m_openFolderHook = nullptr;
    m_watchEnabled = true;
    m_viewsWithBoostCss.clear();
    connectConfigSignals();
    reload();
}

QStringList BoostsManager::watchedPathsForTesting() const
{
    QStringList all = m_watcher.directories();
    all.append(m_watcher.files());
    return all;
}

}
