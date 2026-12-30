#include "model/SafeStateFile.h"
#include "model/SitePrefsStore.h"
#include "model/StatePath.h"

#include "engine/RavelWebViewItem.h"
#include "model/SessionStore.h"
#include "model/TabManager.h"

#include <AK/ScopeGuard.h>
#include <LibWebView/Application.h>
#include <LibWebView/Settings.h>

#include <QAbstractItemModel>
#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

constexpr qsizetype kMaxSitePrefsEntries = 2000;

double roundedZoom(double zoom)
{
    return std::round(std::clamp(zoom, RavelWebViewItem::kMinZoomLevel, RavelWebViewItem::kMaxZoomLevel) * 100.0) / 100.0;
}

bool usesPrivateZoom(TabManager const& manager, TabEntry const& tab)
{
    return tab.webView ? tab.webView->privateSession() : manager.isTabSandboxedSession(tab);
}

QString build_youtube_theater_sync_script(bool savedTheater)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    try {
        const wantTheater = %1;
        const setWideCookie = (on) => {
            try {
                document.cookie = (on ? 'wide=1' : 'wide=0') + '; path=/; domain=.youtube.com; SameSite=Lax';
            } catch (_) {}
        };

        if (!window.__ravelTheater) {
            window.__ravelTheater = {
                synced: !wantTheater,
                wantTheater: wantTheater,
                appliedClick: false,
                observerInstalled: false,
                retryTimer: null,
                userToggled: false
            };
        }
        const st = window.__ravelTheater;
        st.wantTheater = wantTheater;

        const isWatchPage = () => {
            const p = (location && location.pathname) ? location.pathname : '';
            return p === '/watch' || p.startsWith('/watch/');
        };

        const applyDesiredIfNeeded = () => {
            if (!st.wantTheater || st.userToggled) {
                st.synced = true;
                return true;
            }
            setWideCookie(true);
            if (!isWatchPage()) {
                st.synced = true;
                return true;
            }
            // In narrow single-column layouts (narrow Split View pane or PiP) or fullscreen,
            // leave the cookie set without toggling .ytp-size-button.
            if ((window.innerWidth > 0 && window.innerWidth < 1000) || document.fullscreenElement) {
                st.synced = true;
                return true;
            }
            const flexy = document.querySelector('ytd-watch-flexy');
            if (!flexy)
                return false;
            if (flexy.hasAttribute('theater')) {
                st.synced = true;
                return true;
            }
            const btn = document.querySelector('.ytp-size-button');
            if (btn && !st.appliedClick && !document.fullscreenElement) {
                st.appliedClick = true;
                try { btn.click(); } catch (_) {}
                if (flexy.hasAttribute('theater')) {
                    st.synced = true;
                    return true;
                }
            }
            return flexy.hasAttribute('theater');
        };

        if (wantTheater) {
            setWideCookie(true);
            if (!st.synced && !applyDesiredIfNeeded()) {
                let attempts = 0;
                if (st.retryTimer) clearInterval(st.retryTimer);
                st.retryTimer = setInterval(() => {
                    attempts += 1;
                    if (applyDesiredIfNeeded() || attempts >= 32) {
                        clearInterval(st.retryTimer);
                        st.retryTimer = null;
                        st.synced = true;
                    }
                }, 250);
            }
        } else {
            st.synced = true;
        }

        if (!st.observerInstalled) {
            st.observerInstalled = true;
            document.addEventListener('click', (ev) => {
                try {
                    if (ev && ev.isTrusted && ev.target && ev.target.closest && ev.target.closest('.ytp-size-button')) {
                        st.userToggled = true;
                        st.synced = true;
                    }
                } catch (_) {}
            }, true);
            document.addEventListener('keydown', (ev) => {
                try {
                    if (!ev || !ev.isTrusted || ev.ctrlKey || ev.altKey || ev.metaKey) return;
                    const tag = ev.target && ev.target.tagName ? ev.target.tagName.toUpperCase() : '';
                    if (tag === 'INPUT' || tag === 'TEXTAREA' || (ev.target && ev.target.isContentEditable)) return;
                    if (ev.key === 't' || ev.key === 'T') {
                        st.userToggled = true;
                        st.synced = true;
                    }
                } catch (_) {}
            }, true);
        }
    } catch (_) {}
})();
)RAVEL_JS")
        .arg(savedTheater ? QStringLiteral("true") : QStringLiteral("false"));
}

QString build_youtube_theater_poll_script()
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    try {
        const st = window.__ravelTheater || { synced: true, userToggled: false };
        const flexy = document.querySelector('ytd-watch-flexy');
        const cookieStr = document.cookie || '';
        const hasWide1 = /(?:^|;\s*)wide=1(?:;|$)/.test(cookieStr);
        const hasWide0 = /(?:^|;\s*)wide=0(?:;|$)/.test(cookieStr);
        const narrowLayout = Boolean((window.innerWidth > 0 && window.innerWidth < 1000) || document.fullscreenElement);
        if (flexy) {
            return JSON.stringify({
                known: true,
                synced: Boolean(st.synced),
                userToggled: Boolean(st.userToggled),
                narrowLayout: narrowLayout,
                theater: Boolean(flexy.hasAttribute('theater'))
            });
        }
        if (hasWide1) {
            return JSON.stringify({ known: true, synced: Boolean(st.synced), userToggled: Boolean(st.userToggled), narrowLayout: narrowLayout, theater: true });
        }
        if (hasWide0) {
            return JSON.stringify({ known: true, synced: Boolean(st.synced), userToggled: Boolean(st.userToggled), narrowLayout: narrowLayout, theater: false });
        }
        return JSON.stringify({ known: false });
    } catch (_) {
        return JSON.stringify({ known: false });
    }
})()
)RAVEL_JS");
}

}

SitePrefsStore::SitePrefsStore(QObject* parent)
    : QObject(parent)
{
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(250);
    connect(&m_saveTimer, &QTimer::timeout, this, [this]() {
        if (m_persistenceEnabled && m_dirty)
            saveNow();
    });

    m_pollTimer.setSingleShot(false);
    m_pollTimer.setInterval(1500);
    connect(&m_pollTimer, &QTimer::timeout, this, &SitePrefsStore::syncActiveTabNow);
}

SitePrefsStore::~SitePrefsStore()
{
    m_pollTimer.stop();
    if (m_persistenceEnabled && m_dirty)
        saveNow();
    for (auto const& c : m_tabManagerConns)
        disconnect(c);
    for (auto const& list : m_webViewConns) {
        for (auto const& c : list)
            disconnect(c);
    }
}

QString SitePrefsStore::defaultPrefsPath()
{
    return stateFilePath(QStringLiteral("ravel/site-prefs.json"));
}

QString SitePrefsStore::defaultLadybirdProfilePath()
{
    QString dataHome = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
    if (dataHome.isEmpty())
        dataHome = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation).trimmed();
    if (dataHome.isEmpty())
        dataHome = QDir::homePath() + QStringLiteral("/.local/share");
    return QDir(dataHome).filePath(QStringLiteral("ravel/profile"));
}

bool SitePrefsStore::isYouTubeHost(QString const& rawUrl)
{
    QUrl const url(rawUrl.trimmed());
    if (!url.isValid())
        return false;
    QString const host = url.host().toLower();
    return host == QStringLiteral("youtube.com")
        || host == QStringLiteral("www.youtube.com")
        || host == QStringLiteral("m.youtube.com");
}

QString SitePrefsStore::canonicalSiteKey(QString const& rawUrl)
{
    if (isYouTubeHost(rawUrl))
        return QStringLiteral("youtube.com");
    QUrl const url(rawUrl.trimmed());
    if (!url.isValid())
        return {};
    QString host = url.host().toLower();
    if (host.startsWith(QStringLiteral("www.")))
        host = host.mid(4);
    return host;
}

void SitePrefsStore::setPersistenceEnabled(bool enabled)
{
    if (m_persistenceEnabled == enabled)
        return;
    m_persistenceEnabled = enabled;
    if (!m_persistenceEnabled) {
        m_saveTimer.stop();
        m_dirty = false;
    }
    emit persistenceEnabledChanged();
}

TabManager* SitePrefsStore::tabManager() const
{
    return m_tabManager.data();
}

void SitePrefsStore::setTabManager(TabManager* manager)
{
    if (m_tabManager == manager)
        return;

    for (auto const& c : m_tabManagerConns)
        disconnect(c);
    m_tabManagerConns.clear();
    for (auto const& list : m_webViewConns) {
        for (auto const& c : list)
            disconnect(c);
    }
    m_webViewConns.clear();
    m_lastAppliedZoomHost.clear();
    m_pollInFlight.clear();

    m_tabManager = manager;
    connectTabManagerSignals();
    if (m_tabManager) {
        for (auto const& tab : m_tabManager->tabs()) {
            if (tab.webView)
                attachToWebView(tab.id, tab.webView);
            else
                syncUnloadedTabZoom(tab.id);
        }
    }
    updatePollTimer();
    emit tabManagerChanged();
}

void SitePrefsStore::connectTabManagerSignals()
{
    if (!m_tabManager)
        return;
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabWebViewAttached, this, &SitePrefsStore::attachToWebView));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabCreated, this, [this](int tabId, bool) {
        syncUnloadedTabZoom(tabId);
    }));
    m_tabManagerConns.append(connect(m_tabManager, &QAbstractItemModel::modelReset, this, &SitePrefsStore::syncAllUnloadedTabZooms));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabsImported, this, [this](QString const&, int) {
        syncAllUnloadedTabZooms();
    }));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabUnloaded, this, &SitePrefsStore::syncUnloadedTabZoom));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabClosed, this, &SitePrefsStore::handleTabClosed));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::activeTabChanged, this, &SitePrefsStore::handleActiveTabChanged));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::activeTabStateChanged, this, &SitePrefsStore::updatePollTimer));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::privateSessionReset, this, &SitePrefsStore::handlePrivateSessionReset));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabZoomResetRequested, this, [this](int tabId, QString const& url, bool isPrivate) {
        Q_UNUSED(tabId);
        QString const hostKey = canonicalSiteKey(url);
        if (hostKey.isEmpty())
            return;
        setZoomForUrlInSession(url, RavelWebViewItem::kDefaultZoomLevel, isPrivate);
        propagateZoomToMatchingTabs(hostKey, isPrivate, RavelWebViewItem::kDefaultZoomLevel, nullptr);
    }));
}

void SitePrefsStore::attachToWebView(int tabId, RavelWebViewItem* view)
{
    if (!view || tabId < 0)
        return;
    if (auto it = m_webViewConns.find(tabId); it != m_webViewConns.end()) {
        for (auto const& c : it.value())
            disconnect(c);
        m_webViewConns.erase(it);
    }

    QVector<QMetaObject::Connection> conns;
    QPointer<RavelWebViewItem> safeView(view);

    conns.append(connect(view, &RavelWebViewItem::loadFinished, this, [this, tabId, safeView](QString const& loadedUrl) {
        if (!safeView)
            return;
        applyHostZoomToView(tabId, safeView, loadedUrl, /*force=*/true);
        if (isYouTubeHost(loadedUrl)) {
            applyYouTubePrefsToView(tabId, safeView, loadedUrl);
            updatePollTimer();
        }
    }));

    conns.append(connect(view, &RavelWebViewItem::urlChanged, this, [this, tabId, safeView]() {
        if (!safeView)
            return;
        QString const u = safeView->url();
        applyHostZoomToView(tabId, safeView, u, /*force=*/false);
        if (isYouTubeHost(u)) {
            applyYouTubePrefsToView(tabId, safeView, u);
            updatePollTimer();
        }
    }));

    conns.append(connect(view, &RavelWebViewItem::privateSessionChanged, this, [this, tabId, safeView]() {
        if (!safeView)
            return;
        QString const u = safeView->url();
        if (!u.isEmpty())
            applyHostZoomToView(tabId, safeView, u, /*force=*/true);
    }));

    conns.append(connect(view, &RavelWebViewItem::navigationCommitted, this, [this, tabId, safeView](QString const& committedUrl) {
        if (!safeView)
            return;
        applyHostZoomToView(tabId, safeView, committedUrl, /*force=*/true);
    }));

    conns.append(connect(view, &RavelWebViewItem::zoomChangedByUser, this, [this, tabId, safeView](double zoom) {
        if (!safeView || m_propagatingZoom)
            return;
        QString u = safeView->committedUrl();
        if (u.isEmpty())
            u = safeView->initialUrl();
        if (u.isEmpty() && m_tabManager) {
            if (auto const* tab = m_tabManager->tabById(tabId))
                u = tab->url;
        }
        QString const hostKey = canonicalSiteKey(u);
        if (hostKey.isEmpty())
            return;
        bool const isPrivate = safeView->privateSession();
        m_lastAppliedZoomHost.insert(tabId, hostKey);
        setZoomForUrlInSession(u, zoom, isPrivate);
        propagateZoomToMatchingTabs(hostKey, isPrivate, zoom, safeView);
    }));

    conns.append(connect(view, &RavelWebViewItem::destroyed, this, [this, tabId]() {
        m_webViewConns.remove(tabId);
        m_lastAppliedZoomHost.remove(tabId);
        m_pollInFlight.remove(tabId);
    }));

    m_webViewConns.insert(tabId, conns);
    QString effectiveUrl = view->url();
    if (effectiveUrl.isEmpty())
        effectiveUrl = view->initialUrl();
    if (effectiveUrl.isEmpty() && m_tabManager) {
        if (auto const* tab = m_tabManager->tabById(tabId))
            effectiveUrl = tab->url;
    }
    if (!effectiveUrl.isEmpty())
        applyHostZoomToView(tabId, view, effectiveUrl, /*force=*/false);
}

void SitePrefsStore::handleTabClosed(int tabId)
{
    if (auto it = m_webViewConns.find(tabId); it != m_webViewConns.end()) {
        for (auto const& c : it.value())
            disconnect(c);
        m_webViewConns.erase(it);
    }
    m_lastAppliedZoomHost.remove(tabId);
    m_pollInFlight.remove(tabId);
    updatePollTimer();
}

void SitePrefsStore::handleActiveTabChanged()
{
    updatePollTimer();
    syncActiveTabNow();
}

void SitePrefsStore::updatePollTimer()
{
    if (!m_tabManager) {
        m_pollTimer.stop();
        return;
    }
    auto const* tab = m_tabManager->tabById(m_tabManager->activeTabId());
    bool const shouldPoll = tab && tab->isLoaded && tab->webView
        && tab->webView->hasLivePageView() && isYouTubeHost(tab->url);
    if (shouldPoll) {
        if (!m_pollTimer.isActive())
            m_pollTimer.start();
    } else {
        m_pollTimer.stop();
    }
}

void SitePrefsStore::applyHostZoomToView(int tabId, RavelWebViewItem* view, QString const& url, bool force)
{
    if (!view)
        return;
    bool const liveCommittedMismatch = view->hasLivePageView() && !view->isCommittedHostMatching(url);
    if (liveCommittedMismatch && !canonicalSiteKey(view->committedUrl()).isEmpty()) {
        // Pending cross-host navigation while another document is still committed: wait for
        // navigationCommitted/loadFinished so we never apply the new site's zoom to the old host.
        return;
    }
    QString const hostKey = canonicalSiteKey(url);
    QString const previousHost = m_lastAppliedZoomHost.value(tabId);
    if (hostKey.isEmpty()) {
        // Navigating from a zoomed host to a hostless URL (file://, ravel://, about:) resets zoom cleanly to 1.0.
        if (!force && previousHost.isEmpty() && std::abs(view->zoomLevel() - RavelWebViewItem::kDefaultZoomLevel) < 0.005)
            return;
        m_lastAppliedZoomHost.remove(tabId);
        if (std::abs(view->zoomLevel() - RavelWebViewItem::kDefaultZoomLevel) >= 0.005)
            view->applySavedZoomLevel(RavelWebViewItem::kDefaultZoomLevel, url);
        return;
    }
    if (!force && !liveCommittedMismatch && previousHost == hostKey)
        return;
    if (!liveCommittedMismatch)
        m_lastAppliedZoomHost.insert(tabId, hostKey);
    if (view->zoomCameWithPage())
        return;
    double const desired = zoomForUrlInSession(url, view->privateSession());
    if (std::abs(view->zoomLevel() - desired) >= 0.005)
        view->applySavedZoomLevel(desired, url);
}

void SitePrefsStore::propagateZoomToMatchingTabs(
    QString const& hostKey,
    bool isPrivate,
    double zoom,
    RavelWebViewItem* sourceView)
{
    if (!m_tabManager || hostKey.isEmpty() || m_propagatingZoom)
        return;
    double const rounded = roundedZoom(zoom);

    m_propagatingZoom = true;
    ScopeGuard clearGuard = [this] { m_propagatingZoom = false; };
    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.internalPage.isEmpty())
            continue;
        QString tabUrl;
        if (tab.webView && tab.webView->hasLivePageView()) {
            tabUrl = tab.webView->committedUrl();
        } else if (tab.webView) {
            tabUrl = !tab.webView->url().isEmpty()
                ? tab.webView->url()
                : (!tab.webView->initialUrl().isEmpty() ? tab.webView->initialUrl() : tab.url);
        } else {
            tabUrl = tab.url;
        }
        if (canonicalSiteKey(tabUrl) != hostKey)
            continue;
        bool const tabPrivate = usesPrivateZoom(*m_tabManager, tab);
        if (tabPrivate != isPrivate)
            continue;
        if (tab.webView && tab.webView != sourceView) {
            m_lastAppliedZoomHost.insert(tab.id, hostKey);
            if (std::abs(tab.webView->zoomLevel() - rounded) >= 0.005)
                tab.webView->applySavedZoomLevel(rounded, tabUrl);
        }
        m_tabManager->syncTabZoomLevel(tab.id, rounded);
    }
}

void SitePrefsStore::syncUnloadedTabZoom(int tabId)
{
    if (!m_tabManager || tabId < 0)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return;
    if (tab->webView && tab->webView->hasLivePageView())
        return;
    double desired = RavelWebViewItem::kDefaultZoomLevel;
    QString const tabUrl = (tab->webView && !tab->webView->url().isEmpty())
        ? tab->webView->url()
        : ((tab->webView && !tab->webView->initialUrl().isEmpty()) ? tab->webView->initialUrl() : tab->url);
    if (tab->internalPage.isEmpty() && !tabUrl.isEmpty()) {
        bool const isPrivate = usesPrivateZoom(*m_tabManager, *tab);
        desired = zoomForUrlInSession(tabUrl, isPrivate);
    }
    if (tab->webView) {
        if (std::abs(tab->webView->zoomLevel() - desired) >= 0.005)
            tab->webView->applySavedZoomLevel(desired, tabUrl);
    }
    m_tabManager->syncTabZoomLevel(tab->id, desired);
}

void SitePrefsStore::syncAllUnloadedTabZooms()
{
    if (!m_tabManager)
        return;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.webView || !tab.webView->hasLivePageView())
            syncUnloadedTabZoom(tab.id);
    }
}

void SitePrefsStore::handlePrivateSessionReset()
{
    m_privateZoom.clear();
    if (WebView::Application::is_initialized())
        WebView::Application::the().settings().forget_private_host_settings();
    if (m_tabManager) {
        for (auto const& tab : m_tabManager->tabs()) {
            bool const isPrivate = usesPrivateZoom(*m_tabManager, tab);
            if (!isPrivate)
                continue;
            if (tab.webView && tab.webView->hasLivePageView()) {
                QString const committed = tab.webView->committedUrl();
                if (!committed.isEmpty())
                    applyHostZoomToView(tab.id, tab.webView, committed, /*force=*/true);
            } else {
                syncUnloadedTabZoom(tab.id);
            }
        }
    }
}

void SitePrefsStore::applyYouTubePrefsToView(int tabId, RavelWebViewItem* view, QString const& url)
{
    if (!view || view->privateSession() || !view->hasLivePageView() || !isYouTubeHost(url)
        || (m_tabManager && m_tabManager->isTabInSandboxedSpace(tabId)))
        return;
    view->runJavaScript(build_youtube_theater_sync_script(youtubeTheater()));
}

void SitePrefsStore::syncActiveTabNow()
{
    if (!m_tabManager)
        return;
    int const activeId = m_tabManager->activeTabId();
    if (activeId >= 0)
        pollYouTubeTab(activeId);
}

void SitePrefsStore::pollYouTubeTab(int tabId)
{
    if (!m_tabManager || tabId < 0 || m_pollInFlight.value(tabId, false))
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded || !tab->webView || !tab->webView->hasLivePageView())
        return;
    if (tab->webView->privateSession() || m_tabManager->isTabInSandboxedSpace(tabId) || !isYouTubeHost(tab->url))
        return;

    m_pollInFlight.insert(tabId, true);
    QPointer<SitePrefsStore> safeThis(this);
    tab->webView->evaluateJavaScript(
        build_youtube_theater_poll_script(),
        [safeThis, tabId, generation = m_clearGeneration](QString const& jsonStr) {
            if (!safeThis || generation != safeThis->m_clearGeneration)
                return;
            safeThis->m_pollInFlight.remove(tabId);
            if (!safeThis->m_tabManager || safeThis->m_tabManager->isTabInSandboxedSpace(tabId))
                return;
            safeThis->applyYouTubePollResult(tabId, jsonStr);
        });
}

void SitePrefsStore::applyYouTubePollResult(int tabId, QString const& jsonStr)
{
    m_pollInFlight.insert(tabId, false);
    if (jsonStr.isEmpty())
        return;

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(jsonStr.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return;

    QJsonObject const obj = doc.object();
    if (!obj.value(QStringLiteral("known")).toBool(false))
        return;

    bool const synced = obj.value(QStringLiteral("synced")).toBool(false);
    bool const userToggled = obj.value(QStringLiteral("userToggled")).toBool(false);
    bool const narrowLayout = obj.value(QStringLiteral("narrowLayout")).toBool(false);
    bool const theater = obj.value(QStringLiteral("theater")).toBool(false);

    // Never overwrite a saved `theater: true` before our restore script finishes syncing on load,
    // or while YouTube is forced into a narrow single-column layout (narrow Split View / PiP) or fullscreen.
    if (!theater && youtubeTheater() && (narrowLayout || (!synced && !userToggled)))
        return;

    if (theater != youtubeTheater())
        setYoutubeTheater(theater);
}

QString SitePrefsStore::prefsPath() const
{
    if (!m_pathOverride.isEmpty())
        return m_pathOverride;
    return defaultPrefsPath();
}

void SitePrefsStore::setPrefsPathForTesting(QString const& path)
{
    m_pathOverride = path;
}

bool SitePrefsStore::youtubeTheater() const
{
    return sitePref(QStringLiteral("youtube.com"), QStringLiteral("theater"), false).toBool();
}

void SitePrefsStore::setYoutubeTheater(bool enabled)
{
    setSitePref(QStringLiteral("youtube.com"), QStringLiteral("theater"), enabled);
}

void SitePrefsStore::touchHost(QString const& host) const
{
    // Break ties even when a batch of changes lands in the same millisecond.
    m_lastUse = std::max(m_lastUse + 1, QDateTime::currentMSecsSinceEpoch());
    m_lastUsedMs.insert(host, m_lastUse);
}

QVariant SitePrefsStore::sitePref(QString const& siteKey, QString const& key, QVariant const& defaultValue) const
{
    QString const normSite = siteKey.trimmed().toLower();
    auto it = m_sitePrefs.constFind(normSite);
    if (it == m_sitePrefs.constEnd())
        return defaultValue;
    touchHost(normSite);
    return it.value().value(key, defaultValue);
}

void SitePrefsStore::setSitePref(QString const& siteKey, QString const& key, QVariant const& value)
{
    QString const normSite = siteKey.trimmed().toLower();
    if (normSite.isEmpty() || key.trimmed().isEmpty())
        return;

    if (!m_sitePrefs.contains(normSite) && m_sitePrefs.size() >= kMaxSitePrefsEntries) {
        auto oldest = std::min_element(m_lastUsedMs.cbegin(), m_lastUsedMs.cend());
        m_sitePrefs.remove(oldest.key());
        m_lastUsedMs.erase(oldest);
    }
    touchHost(normSite);
    QVariantMap& map = m_sitePrefs[normSite];
    if (map.contains(key) && map.value(key) == value)
        return;

    map.insert(key, value);
    emit prefsChanged();
    if (m_persistenceEnabled) {
        m_dirty = true;
        m_saveTimer.start();
    }
}

void SitePrefsStore::removeSitePref(QString const& siteKey, QString const& key)
{
    QString const normSite = siteKey.trimmed().toLower();
    auto it = m_sitePrefs.find(normSite);
    if (it == m_sitePrefs.end() || !it.value().contains(key))
        return;
    it.value().remove(key);
    if (it.value().isEmpty()) {
        m_sitePrefs.erase(it);
        m_lastUsedMs.remove(normSite);
    } else {
        touchHost(normSite);
    }
    emit prefsChanged();
    if (m_persistenceEnabled) {
        m_dirty = true;
        m_saveTimer.start();
    }
}

QStringList SitePrefsStore::sitePrefKeys(QString const& siteKey) const
{
    auto it = m_sitePrefs.constFind(siteKey.trimmed().toLower());
    if (it == m_sitePrefs.constEnd())
        return {};
    touchHost(it.key());
    return it.value().keys();
}

double SitePrefsStore::zoomForUrl(QString const& rawUrl) const
{
    QString const hostKey = canonicalSiteKey(rawUrl);
    if (hostKey.isEmpty())
        return RavelWebViewItem::kDefaultZoomLevel;
    return storedZoom(hostKey, true);
}

double SitePrefsStore::storedZoom(QString const& hostKey, bool recordUse) const
{
    auto const it = m_sitePrefs.constFind(hostKey);
    if (it == m_sitePrefs.cend())
        return RavelWebViewItem::kDefaultZoomLevel;
    if (recordUse)
        touchHost(hostKey);
    QVariant const val = it.value().value(QStringLiteral("zoom"));
    if (!val.isValid())
        return RavelWebViewItem::kDefaultZoomLevel;
    bool ok = false;
    double const parsed = val.toDouble(&ok);
    if (!ok || !std::isfinite(parsed))
        return RavelWebViewItem::kDefaultZoomLevel;
    return roundedZoom(parsed);
}

void SitePrefsStore::setZoomForUrl(QString const& rawUrl, double zoomLevel)
{
    QString const hostKey = canonicalSiteKey(rawUrl);
    if (hostKey.isEmpty() || !std::isfinite(zoomLevel))
        return;
    double const rounded = roundedZoom(zoomLevel);

    if (std::abs(rounded - RavelWebViewItem::kDefaultZoomLevel) < 0.005) {
        removeSitePref(hostKey, QStringLiteral("zoom"));
        return;
    }

    setSitePref(hostKey, QStringLiteral("zoom"), rounded);
}

double SitePrefsStore::zoomForUrlInSession(QString const& rawUrl, bool isPrivate) const
{
    if (isPrivate) {
        QString const hostKey = canonicalSiteKey(rawUrl);
        if (hostKey.isEmpty())
            return RavelWebViewItem::kDefaultZoomLevel;
        auto it = m_privateZoom.constFind(hostKey);
        if (it != m_privateZoom.constEnd())
            return roundedZoom(it.value());
        return RavelWebViewItem::kDefaultZoomLevel;
    }
    return zoomForUrl(rawUrl);
}

void SitePrefsStore::setZoomForUrlInSession(QString const& rawUrl, double zoomLevel, bool isPrivate)
{
    if (!isPrivate) {
        setZoomForUrl(rawUrl, zoomLevel);
        return;
    }
    QString const hostKey = canonicalSiteKey(rawUrl);
    if (hostKey.isEmpty() || !std::isfinite(zoomLevel))
        return;
    double const rounded = roundedZoom(zoomLevel);
    if (std::abs(rounded - RavelWebViewItem::kDefaultZoomLevel) < 0.005) {
        if (m_privateZoom.remove(hostKey) > 0)
            emit prefsChanged();
        return;
    }
    auto it = m_privateZoom.constFind(hostKey);
    if (it != m_privateZoom.constEnd() && std::abs(it.value() - rounded) < 0.001)
        return;
    m_privateZoom.insert(hostKey, rounded);
    // Private zoom stays strictly in memory: never mark dirty or persist to site-prefs.json.
    emit prefsChanged();
}

bool SitePrefsStore::load()
{
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    auto const result = SessionStore::inspectJsonFile(prefsPath(), kSchemaVersion, SafeStateFile::smallLimit);
    m_writeProtectedForNewerVersion = result.status == SessionStore::LoadStatus::NewerVersion;
    if (result.status != SessionStore::LoadStatus::Ok)
        return false;
    auto const& root = result.root;

    m_sitePrefs.clear();
    m_lastUsedMs.clear();
    m_lastUse = 0;
    auto const usage = root.value(QStringLiteral("lastUsedMs")).toObject();
    QJsonObject const sitesObj = root.value(QStringLiteral("sites")).toObject();
    auto keys = sitesObj.keys();
    std::stable_sort(keys.begin(), keys.end(), [&](QString const& a, QString const& b) {
        return safeJsonTimestampMs(usage.value(a)) > safeJsonTimestampMs(usage.value(b));
    });
    qint64 const now = QDateTime::currentMSecsSinceEpoch();
    for (auto const& key : std::as_const(keys)) {
        if (m_sitePrefs.size() >= kMaxSitePrefsEntries)
            break;
        if (!sitesObj.value(key).isObject())
            continue;
        QString const siteKey = key.trimmed().toLower();
        if (siteKey.isEmpty())
            continue;
        m_sitePrefs.insert(siteKey, sitesObj.value(key).toObject().toVariantMap());
        auto const used = std::clamp<qint64>(safeJsonTimestampMs(usage.value(key)), 0, now + kMaxSitePrefsEntries);
        m_lastUsedMs.insert(siteKey, used);
        m_lastUse = std::max(m_lastUse, used);
    }

    m_dirty = false;
    if (m_tabManager) {
        for (auto const& tab : m_tabManager->tabs()) {
            if (tab.webView && tab.webView->hasLivePageView()) {
                QString const u = !tab.webView->committedUrl().isEmpty()
                    ? tab.webView->committedUrl()
                    : (!tab.webView->initialUrl().isEmpty() ? tab.webView->initialUrl() : tab.url);
                if (!u.isEmpty())
                    applyHostZoomToView(tab.id, tab.webView, u, /*force=*/true);
            } else {
                syncUnloadedTabZoom(tab.id);
            }
        }
    }
    emit prefsChanged();
    return true;
}

bool SitePrefsStore::clearAll()
{
    m_sitePrefs.clear();
    m_lastUsedMs.clear();
    m_privateZoom.clear();
    return forgetOrigin({});
}

bool SitePrefsStore::forgetOrigin(QString const& origin)
{
    auto const key = canonicalSiteKey(origin);
    m_sitePrefs.remove(key);
    m_lastUsedMs.remove(key);
    m_privateZoom.remove(key);
    ++m_clearGeneration;
    m_pollInFlight.clear();
    m_lastAppliedZoomHost.clear();
    m_dirty = true;
    emit prefsChanged();
    return (!m_persistenceEnabled && m_pathOverride.isEmpty()) || saveNow();
}

bool SitePrefsStore::saveNow()
{
    if (m_writeProtectedForNewerVersion)
        return false;
    m_saveTimer.stop();
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    QJsonObject sitesObj;
    QJsonObject usage;
    for (auto it = m_sitePrefs.constBegin(); it != m_sitePrefs.constEnd(); ++it) {
        sitesObj.insert(it.key(), QJsonObject::fromVariantMap(it.value()));
        usage.insert(it.key(), m_lastUsedMs.value(it.key()));
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kSchemaVersion);
    root.insert(QStringLiteral("sites"), sitesObj);
    root.insert(QStringLiteral("lastUsedMs"), usage);

    bool const ok = SessionStore::saveJsonToFile(prefsPath(), root);
    if (ok)
        m_dirty = false;
    return ok;
}

}
