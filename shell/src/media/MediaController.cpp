#include "media/MediaController.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

namespace Ravel {

namespace {

QString build_media_probe_script(quint64 seq)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    try {
        const elems = [];
        const collect = (root, depth) => {
            if (!root || depth > 2) return;
            try {
                const list = root.querySelectorAll('video, audio');
                for (let i = 0; i < list.length; ++i) elems.push(list[i]);
            } catch (_) {}
            try {
                const all = root.querySelectorAll('*');
                for (let i = 0; i < all.length && elems.length < 32; ++i) {
                    if (all[i].shadowRoot) collect(all[i].shadowRoot, depth + 1);
                }
            } catch (_) {}
        };
        collect(document, 0);

        let best = null;
        let bestScore = -1;
        for (const el of elems) {
            const playing = !el.paused && !el.ended;
            const ready = Number(el.readyState || 0);
            const isVideo = el.tagName === 'VIDEO';
            let area = 0;
            if (isVideo) {
                const vw = Number(el.videoWidth || 0);
                const vh = Number(el.videoHeight || 0);
                if (vw > 0 && vh > 0) {
                    area = vw * vh;
                } else {
                    const r = el.getBoundingClientRect ? el.getBoundingClientRect() : { width: 0, height: 0 };
                    area = Math.max(0, r.width * r.height);
                }
            }
            const hasSrc = Boolean(el.currentSrc || el.src || el.querySelector('source'));
            if (!playing && !hasSrc && ready === 0) continue;
            let score = 0;
            if (playing) score += 1000000;
            if (isVideo && area > 256) score += 10000 + Math.min(50000, area / 100);
            score += ready * 100;
            if (Number.isFinite(el.duration) && el.duration > 0) score += 50;
            if (score > bestScore) {
                bestScore = score;
                best = el;
            }
        }

        const ms = (navigator && navigator.mediaSession) ? navigator.mediaSession : null;
        const meta = (ms && ms.metadata) ? ms.metadata : null;
        let title = (meta && typeof meta.title === 'string') ? meta.title.trim() : '';
        let artist = (meta && typeof meta.artist === 'string') ? meta.artist.trim() : '';
        if (!artist && meta && typeof meta.album === 'string') artist = meta.album.trim();
        let artworkUrl = '';
        const resolveArtUrl = (raw) => {
            if (typeof raw !== 'string' || !raw.trim()) return '';
            try {
                const u = new URL(raw.trim(), document.baseURI);
                if (u.protocol === 'http:' || u.protocol === 'https:' || u.protocol === 'data:')
                    return u.href;
            } catch (_) {}
            return '';
        };
        const isWebpArt = (url, typeStr) => {
            const lowerU = (url || '').toLowerCase();
            const lowerT = (typeStr || '').toLowerCase();
            return lowerT.includes('webp') || lowerU.includes('.webp') || lowerU.includes('/vi_webp/');
        };
        if (meta && Array.isArray(meta.artwork) && meta.artwork.length > 0) {
            let bestArt = '';
            let bestArtScore = -1;
            for (const a of meta.artwork) {
                if (!a || typeof a.src !== 'string' || !a.src.trim()) continue;
                const resolved = resolveArtUrl(a.src);
                if (!resolved) continue;
                let area = 0;
                if (typeof a.sizes === 'string') {
                    const m = a.sizes.match(/(\d+)\s*x\s*(\d+)/i);
                    if (m) area = Number(m[1]) * Number(m[2]);
                }
                // Strongly prefer Qt-native JPEG/PNG (~128..480px sweet spot) over WebP
                const webp = isWebpArt(resolved, a.type);
                let score = webp ? 0 : 1000000;
                if (area >= 120 * 90 && area <= 640 * 480)
                    score += 500000 + area;
                else
                    score += Math.min(400000, area);
                if (score > bestArtScore) {
                    bestArtScore = score;
                    bestArt = resolved;
                }
            }
            artworkUrl = bestArt;
        }
        if (!artworkUrl && best && best.tagName === 'VIDEO' && typeof best.poster === 'string' && best.poster.trim()) {
            artworkUrl = resolveArtUrl(best.poster);
        }
        if (!artworkUrl) {
            const metaImg = document.querySelector('meta[property="og:image"], meta[name="twitter:image"], link[rel="image_src"]');
            if (metaImg) {
                const attr = metaImg.getAttribute('content') || metaImg.getAttribute('href') || '';
                artworkUrl = resolveArtUrl(attr);
            }
        }

        const hasNextBtn = Boolean(document.querySelector('.ytp-next-button, [data-testid="control-button-skip-forward"], button[aria-label*="Next" i]'));
        const hasPrevBtn = Boolean(document.querySelector('.ytp-prev-button, [data-testid="control-button-skip-back"], button[aria-label*="Previous" i]'));

        if (!best) {
            return JSON.stringify({
                __ravelMediaProbe: %1,
                found: false
            });
        }

        const isVideo = best.tagName === 'VIDEO';
        const r = isVideo && best.getBoundingClientRect ? best.getBoundingClientRect() : { width: 0, height: 0 };
        const vw = isVideo ? Math.round(Number(best.videoWidth || r.width || 0)) : 0;
        const vh = isVideo ? Math.round(Number(best.videoHeight || r.height || 0)) : 0;
        const rawDur = Number(best.duration);
        const isLive = rawDur === Infinity || (!Number.isFinite(rawDur) && best.seekable && best.seekable.length > 0);
        const durationSec = (Number.isFinite(rawDur) && rawDur > 0) ? rawDur : 0;
        const pos = (Number.isFinite(best.currentTime) && best.currentTime > 0) ? Number(best.currentTime) : 0;
        const vol = Number.isFinite(best.volume) ? Math.max(0, Math.min(1, Number(best.volume))) : 1;
        const canSeek = !isLive && durationSec > 0 && (!best.seekable || best.seekable.length > 0);

        return JSON.stringify({
            __ravelMediaProbe: %1,
            found: true,
            isPlaying: !best.paused && !best.ended,
            isMuted: Boolean(best.muted),
            volume: vol,
            positionSec: pos,
            durationSec: durationSec,
            isLiveStream: Boolean(isLive),
            hasVideo: Boolean(isVideo && (vw > 16 && vh > 16)),
            canSeek: Boolean(canSeek),
            videoWidth: vw,
            videoHeight: vh,
            canGoNext: Boolean(hasNextBtn),
            canGoPrevious: Boolean(hasPrevBtn),
            title: title,
            artist: artist,
            artworkUrl: artworkUrl
        });
    } catch (_) {
        return JSON.stringify({ __ravelMediaProbe: %1, found: false });
    }
})()
)RAVEL_JS")
        .arg(seq);
}

QString build_media_select_helper_js()
{
    return QStringLiteral(R"RAVEL_JS(
const __ravelPickMedia = () => {
    const elems = Array.from(document.querySelectorAll('video, audio'));
    let best = null;
    let bestScore = -1;
    for (const el of elems) {
        const playing = !el.paused && !el.ended;
        const ready = Number(el.readyState || 0);
        const isVideo = el.tagName === 'VIDEO';
        const hasSrc = Boolean(el.currentSrc || el.src || el.querySelector('source'));
        if (!playing && !hasSrc && ready === 0) continue;
        let score = (playing ? 1000000 : 0) + (isVideo ? 10000 : 0) + ready * 100;
        if (score > bestScore) { bestScore = score; best = el; }
    }
    return best;
};
)RAVEL_JS");
}

QString build_pip_css_script(bool enable)
{
    if (!enable) {
        return QStringLiteral(R"RAVEL_JS(
(() => {
    try {
        if (typeof window.__ravelPipCleanup === 'function') {
            try { window.__ravelPipCleanup(); } catch (_) {}
            window.__ravelPipCleanup = null;
        }
        document.documentElement.classList.remove('__ravel_pip_active');
        const style = document.getElementById('__ravel_pip_style');
        if (style) style.remove();
        document.querySelectorAll('[data-ravel-pip-video]').forEach(el => el.removeAttribute('data-ravel-pip-video'));
        document.querySelectorAll('[data-ravel-pip-ancestor]').forEach(el => el.removeAttribute('data-ravel-pip-ancestor'));
    } catch (_) {}
})();
)RAVEL_JS");
    }

    return QStringLiteral(R"RAVEL_JS(
(() => {
    try {
        if (typeof window.__ravelPipCleanup === 'function') {
            try { window.__ravelPipCleanup(); } catch (_) {}
            window.__ravelPipCleanup = null;
        }
        const videos = Array.from(document.querySelectorAll('video'));
        let best = null;
        let bestScore = -1;
        for (const v of videos) {
            const playing = !v.paused && !v.ended;
            const r = v.getBoundingClientRect ? v.getBoundingClientRect() : { width: 0, height: 0 };
            const area = ((v.videoWidth || 0) * (v.videoHeight || 0)) || Math.max(0, r.width * r.height);
            const score = (playing ? 1000000 : 0) + area + Number(v.readyState || 0) * 100;
            if (score > bestScore) { bestScore = score; best = v; }
        }
        if (!best) return;

        document.querySelectorAll('[data-ravel-pip-video]').forEach(el => el.removeAttribute('data-ravel-pip-video'));
        document.querySelectorAll('[data-ravel-pip-ancestor]').forEach(el => el.removeAttribute('data-ravel-pip-ancestor'));
        best.setAttribute('data-ravel-pip-video', '1');
        const ancestors = [];
        let cur = best.parentElement || (best.getRootNode && best.getRootNode().host ? best.getRootNode().host : null);
        while (cur && cur !== document.body && cur !== document.documentElement) {
            cur.setAttribute('data-ravel-pip-ancestor', '1');
            ancestors.push(cur);
            cur = cur.parentElement || (cur.getRootNode && cur.getRootNode().host ? cur.getRootNode().host : null);
        }
        document.documentElement.classList.add('__ravel_pip_active');

        let style = document.getElementById('__ravel_pip_style');
        if (!style) {
            style = document.createElement('style');
            style.id = '__ravel_pip_style';
            (document.head || document.documentElement).appendChild(style);
        }
        style.textContent = `
            html.__ravel_pip_active,
            html.__ravel_pip_active body {
                overflow: hidden !important;
                background: #000 !important;
                margin: 0 !important;
                padding: 0 !important;
                width: 100vw !important;
                height: 100vh !important;
                max-width: 100vw !important;
                max-height: 100vh !important;
                min-width: 0 !important;
                min-height: 0 !important;
                transform: none !important;
                translate: none !important;
            }
            html.__ravel_pip_active body * {
                visibility: hidden !important;
            }
            html.__ravel_pip_active [data-ravel-pip-ancestor="1"] {
                visibility: visible !important;
                opacity: 1 !important;
                position: fixed !important;
                inset: 0 !important;
                top: 0 !important;
                left: 0 !important;
                right: 0 !important;
                bottom: 0 !important;
                margin: 0 !important;
                padding: 0 !important;
                width: 100vw !important;
                height: 100vh !important;
                max-width: 100vw !important;
                max-height: 100vh !important;
                min-width: 0 !important;
                min-height: 0 !important;
                transform: none !important;
                translate: none !important;
                scale: none !important;
                rotate: none !important;
                filter: none !important;
                clip-path: none !important;
                contain: none !important;
                container-type: normal !important;
                content-visibility: visible !important;
                will-change: auto !important;
                perspective: none !important;
                backdrop-filter: none !important;
                overflow: hidden !important;
                background: #000 !important;
                z-index: 2147483646 !important;
            }
            html.__ravel_pip_active [data-ravel-pip-ancestor="1"]::before,
            html.__ravel_pip_active [data-ravel-pip-ancestor="1"]::after {
                visibility: hidden !important;
            }
            html.__ravel_pip_active video[data-ravel-pip-video="1"] {
                visibility: visible !important;
                opacity: 1 !important;
                position: fixed !important;
                inset: 0 !important;
                top: 0 !important;
                left: 0 !important;
                right: 0 !important;
                bottom: 0 !important;
                width: 100vw !important;
                height: 100vh !important;
                max-width: 100vw !important;
                max-height: 100vh !important;
                min-width: 0 !important;
                min-height: 0 !important;
                margin: 0 !important;
                padding: 0 !important;
                transform: none !important;
                translate: none !important;
                scale: none !important;
                rotate: none !important;
                object-fit: contain !important;
                background: #000 !important;
                z-index: 2147483647 !important;
            }
        `;

        const trackedNodes = [best, ...ancestors];
        const savedInlineStyles = trackedNodes.map((el) => ({
            el,
            had: el.hasAttribute('style'),
            val: el.hasAttribute('style') ? el.getAttribute('style') : null,
        }));
        let observer = null;

        const applyViewportLock = (el, isVideo) => {
            el.style.setProperty('visibility', 'visible', 'important');
            el.style.setProperty('opacity', '1', 'important');
            el.style.setProperty('position', 'fixed', 'important');
            el.style.setProperty('inset', '0', 'important');
            el.style.setProperty('top', '0', 'important');
            el.style.setProperty('left', '0', 'important');
            el.style.setProperty('right', '0', 'important');
            el.style.setProperty('bottom', '0', 'important');
            el.style.setProperty('margin', '0', 'important');
            el.style.setProperty('padding', '0', 'important');
            el.style.setProperty('width', '100vw', 'important');
            el.style.setProperty('height', '100vh', 'important');
            el.style.setProperty('max-width', '100vw', 'important');
            el.style.setProperty('max-height', '100vh', 'important');
            el.style.setProperty('min-width', '0', 'important');
            el.style.setProperty('min-height', '0', 'important');
            el.style.setProperty('transform', 'none', 'important');
            el.style.setProperty('translate', 'none', 'important');
            el.style.setProperty('scale', 'none', 'important');
            el.style.setProperty('rotate', 'none', 'important');
            el.style.setProperty('background', '#000', 'important');
            if (isVideo) {
                el.style.setProperty('object-fit', 'contain', 'important');
                el.style.setProperty('z-index', '2147483647', 'important');
            } else {
                el.style.setProperty('filter', 'none', 'important');
                el.style.setProperty('clip-path', 'none', 'important');
                el.style.setProperty('contain', 'none', 'important');
                el.style.setProperty('container-type', 'normal', 'important');
                el.style.setProperty('content-visibility', 'visible', 'important');
                el.style.setProperty('will-change', 'auto', 'important');
                el.style.setProperty('perspective', 'none', 'important');
                el.style.setProperty('backdrop-filter', 'none', 'important');
                el.style.setProperty('overflow', 'hidden', 'important');
                el.style.setProperty('z-index', '2147483646', 'important');
            }
        };

        const enforceInline = () => {
            if (observer) observer.disconnect();
            try {
                for (let i = 0; i < ancestors.length; ++i)
                    applyViewportLock(ancestors[i], false);
                applyViewportLock(best, true);
            } finally {
                if (observer) {
                    for (let i = 0; i < trackedNodes.length; ++i)
                        observer.observe(trackedNodes[i], { attributes: true, attributeFilter: ['style', 'class'] });
                }
            }
        };

        if (typeof MutationObserver === 'function') {
            observer = new MutationObserver(() => {
                enforceInline();
            });
        }
        enforceInline();

        const onResize = () => enforceInline();
        window.addEventListener('resize', onResize, true);

        window.__ravelPipCleanup = () => {
            try {
                if (observer) {
                    observer.disconnect();
                    observer = null;
                }
            } catch (_) {}
            try { window.removeEventListener('resize', onResize, true); } catch (_) {}
            for (let i = 0; i < savedInlineStyles.length; ++i) {
                const entry = savedInlineStyles[i];
                try {
                    if (entry.had && entry.val !== null)
                        entry.el.setAttribute('style', entry.val);
                    else
                        entry.el.removeAttribute('style');
                } catch (_) {}
            }
        };
    } catch (_) {}
})();
)RAVEL_JS");
}

}

MediaController::MediaController(QObject* parent)
    : QObject(parent)
{
    m_pollTimer.setSingleShot(false);
    m_pollTimer.setInterval(500);
    connect(&m_pollTimer, &QTimer::timeout, this, &MediaController::onPollTimerTick);
    m_pipCssRestoreFallbackTimer.setSingleShot(true);
    m_pipCssRestoreFallbackTimer.setInterval(300);
    connect(&m_pipCssRestoreFallbackTimer, &QTimer::timeout, this, &MediaController::finishPipExitCssRestore);
    connectConfigSignals();
}

MediaController::~MediaController()
{
    m_pollTimer.stop();
    m_pipCssRestoreFallbackTimer.stop();
    if (m_pipActive && m_pipTabId >= 0) {
        applyPipVideoCss(m_pipTabId, false);
        if (m_tabManager)
            m_tabManager->setTabInPip(m_pipTabId, false);
    }
    if (m_pendingCssRestoreTabId >= 0) {
        int const pendingId = m_pendingCssRestoreTabId;
        m_pendingCssRestoreTabId = -1;
        applyPipVideoCss(pendingId, false);
    }
    for (auto const& c : m_tabManagerConns)
        disconnect(c);
    for (auto const& list : m_webViewConns) {
        for (auto const& c : list)
            disconnect(c);
    }
    if (m_configConn)
        disconnect(m_configConn);
}

RavelConfig* MediaController::effectiveConfig() const
{
    return m_configOverride ? m_configOverride.data() : RavelConfig::instance();
}

void MediaController::setConfigForTesting(RavelConfig* cfg)
{
    m_configOverride = cfg;
    connectConfigSignals();
    recomputePrimaryMedia();
    emit autoPipEnabledChanged();
}

void MediaController::connectConfigSignals()
{
    if (m_configConn) {
        disconnect(m_configConn);
        m_configConn = {};
    }
    if (auto* cfg = effectiveConfig()) {
        m_configConn = connect(cfg, &RavelConfig::configChanged, this, [this]() {
            if (!autoPipEnabled())
                cancelPendingAutoPip();
            emit autoPipEnabledChanged();
            bool const nowVisible = visibleInTray();
            if (nowVisible != m_lastVisibleInTray) {
                m_lastVisibleInTray = nowVisible;
                emit visibleInTrayChanged();
            }
        });
    }
}

TabManager* MediaController::tabManager() const
{
    return m_tabManager.data();
}

void MediaController::setTabManager(TabManager* manager)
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
    if (m_tabManager && m_pipActive && m_pipTabId >= 0)
        m_tabManager->setTabInPip(m_pipTabId, false);

    m_tabStates.clear();
    m_previousActiveTabId = -1;
    m_pipActive = false;
    m_pipTabId = -1;
    m_autoPipSuppressedTabId = -1;
    m_pendingAutoPipTabId = -1;

    m_tabManager = manager;
    connectTabManagerSignals();
    if (m_tabManager) {
        m_previousActiveTabId = m_tabManager->activeTabId();
        for (auto const& tab : m_tabManager->tabs()) {
            if (tab.webView)
                attachToWebView(tab.id, tab.webView);
        }
    }
    emit tabManagerChanged();
    recomputePrimaryMedia();
    emit pipStateChanged();
}

void MediaController::connectTabManagerSignals()
{
    if (!m_tabManager)
        return;
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::activeTabChanged, this, &MediaController::handleActiveTabChanged));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabClosed, this, &MediaController::handleTabClosed));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabUnloaded, this, &MediaController::handleTabUnloaded));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabWebViewAttached, this, &MediaController::attachToWebView));
    m_tabManagerConns.append(connect(m_tabManager, &QAbstractItemModel::dataChanged, this, &MediaController::handleTabDataChanged));
}

void MediaController::attachToWebView(int tabId, RavelWebViewItem* view)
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

    conns.append(connect(view, &RavelWebViewItem::isAudibleChanged, this, [this, tabId, safeView]() {
        if (!safeView)
            return;
        handleTabAudioPlayingChanged(tabId, safeView->isAudible(), safeView->isMuted());
    }));

    conns.append(connect(view, &RavelWebViewItem::isMutedChanged, this, [this, tabId, safeView]() {
        if (!safeView || !m_tabStates.contains(tabId))
            return;
        m_tabStates[tabId].isMuted = safeView->isMuted();
        recomputePrimaryMedia();
        if (m_pipActive && m_pipTabId == tabId)
            emit pipStateChanged();
    }));

    conns.append(connect(view, &RavelWebViewItem::navigationStarted, this, [this, tabId]() {
        cancelPendingAutoPip(tabId);
        if (m_pipActive && m_pipTabId == tabId)
            exitPip(false);
        removeTabState(tabId);
    }));

    conns.append(connect(view, &RavelWebViewItem::destroyed, this, [this, tabId]() {
        m_webViewConns.remove(tabId);
    }));

    m_webViewConns.insert(tabId, conns);

    if (view->isAudible())
        handleTabAudioPlayingChanged(tabId, true, view->isMuted());
}

void MediaController::handleTabAudioPlayingChanged(int tabId, bool audible, bool muted)
{
    if (tabId < 0)
        return;

    if (audible) {
        auto& st = m_tabStates[tabId];
        st.tabId = tabId;
        st.isAudible = true;
        st.isPlaying = true;
        st.isMuted = muted;
        st.lastActiveStamp = ++m_monotonicStamp;
        m_dismissed = false;
        recomputePrimaryMedia();
        if (!st.injectedForTesting) {
            // Cancel any pending poll delay and probe immediately so hasVideo/title/artist/duration
            // populate within ~50-100ms on Essential, Pinned, and Today tabs alike.
            m_pollTimer.stop();
            probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/true);
        }
        updatePollTimer();
    } else if (m_tabStates.contains(tabId)) {
        m_tabStates[tabId].isAudible = false;
        if (!m_tabStates[tabId].injectedForTesting)
            probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/false);
        recomputePrimaryMedia();
        updatePollTimer();
    }
}

void MediaController::handleTabDataChanged(QModelIndex const& topLeft, QModelIndex const& bottomRight, QList<int> const& roles)
{
    if (!m_tabManager || !topLeft.isValid() || !bottomRight.isValid())
        return;

    bool const relevant = roles.isEmpty()
        || roles.contains(TabManager::IsAudibleRole)
        || roles.contains(TabManager::IsMutedRole)
        || roles.contains(TabManager::IsLoadedRole)
        || roles.contains(TabManager::TitleRole)
        || roles.contains(TabManager::UrlRole)
        || roles.contains(TabManager::FaviconSourceRole);
    if (!relevant)
        return;

    bool changed = false;
    for (int row = topLeft.row(); row <= bottomRight.row(); ++row) {
        auto const* tab = m_tabManager->tabAt(row);
        if (!tab)
            continue;
        if (!tab->isLoaded) {
            if (m_pipActive && m_pipTabId == tab->id)
                exitPip(false);
            if (m_tabStates.remove(tab->id) > 0)
                changed = true;
            continue;
        }
        if (tab->isAudible) {
            auto& st = m_tabStates[tab->id];
            st.tabId = tab->id;
            if (!st.isAudible) {
                st.isAudible = true;
                st.isPlaying = true;
                st.lastActiveStamp = ++m_monotonicStamp;
                m_dismissed = false;
                if (!st.injectedForTesting) {
                    m_pollTimer.stop();
                    probeTab(tab->id, /*openPipIfVideoFound=*/false, /*urgent=*/true);
                }
            }
            st.isMuted = tab->isMuted;
            changed = true;
        } else if (m_tabStates.contains(tab->id)) {
            auto& st = m_tabStates[tab->id];
            st.isAudible = false;
            st.isMuted = tab->isMuted;
            changed = true;
        }
    }

    if (changed) {
        recomputePrimaryMedia();
        updatePollTimer();
    }
}

bool MediaController::tabsShareSplitGroup(int tabA, int tabB) const
{
    if (!m_tabManager || tabA < 0 || tabB < 0)
        return false;
    auto const* a = m_tabManager->tabById(tabA);
    auto const* b = m_tabManager->tabById(tabB);
    return a && b && !a->splitGroupId.isEmpty() && a->splitGroupId == b->splitGroupId;
}

void MediaController::cancelPendingAutoPip(int onlyForTabId)
{
    if (onlyForTabId < 0 || m_pendingAutoPipTabId == onlyForTabId)
        m_pendingAutoPipTabId = -1;
}

void MediaController::requestDeferredAutoPipProbe(int tabId)
{
    if (!m_tabManager || tabId < 0)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded)
        return;
    bool const canProbe = static_cast<bool>(m_probeTransportForTesting)
        || (tab->webView && tab->webView->hasLivePageView());
    if (!canProbe)
        return;

    m_pendingAutoPipTabId = tabId;
    probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/true);
}

void MediaController::handleActiveTabChanged()
{
    if (!m_tabManager)
        return;
    int const oldId = m_previousActiveTabId;
    int const newId = m_tabManager->activeTabId();
    m_previousActiveTabId = newId;

    if (oldId == newId)
        return;

    // Cancel any earlier deferred Auto-PiP probe (especially if the user switched BACK to it!).
    cancelPendingAutoPip();

    // Switching back to the suppressed tab re-arms Auto-PiP for future switches.
    if (newId >= 0 && newId == m_autoPipSuppressedTabId)
        m_autoPipSuppressedTabId = -1;

    // Switching back to the PiP tab automatically closes PiP and restores the video into the canvas.
    if (m_pipActive && newId >= 0 && newId == m_pipTabId) {
        exitPip(false);
        return;
    }

    // Auto-PiP: if enabled and the tab we just left has an actively playing video (and isn't
    // still visible beside the newly active tab in Split View), automatically open PiP!
    if (autoPipEnabled()
        && oldId >= 0
        && oldId != m_autoPipSuppressedTabId
        && !tabsShareSplitGroup(oldId, newId)) {
        auto const* oldTab = m_tabManager->tabById(oldId);
        // RAV-42 §1.4 G6: Never trigger Auto-PiP for agent-opened or agent-active tabs.
        if (oldTab && oldTab->isLoaded && !oldTab->agentOpened && !oldTab->agentActive) {
            auto it = m_tabStates.constFind(oldId);
            if (it != m_tabStates.constEnd() && it->hasVideo && it->isPlaying) {
                enterPip(oldId);
                return;
            }

            // Deferred-confirm one-shot probe (RAV-30):
            // If the tab we just left (Essential, Pinned, or Today) is playing audio or has an
            // in-flight/unprobed media state (or is a YouTube video page whose PlayingAudio
            // indicator hasn't arrived yet) and hasVideo isn't confirmed yet, run/attach an
            // immediate one-shot probe and open Auto-PiP as soon as it confirms hasVideo && isPlaying.
            bool const audioPlaying = oldTab->isAudible
                || (oldTab->webView && oldTab->webView->isAudible())
                || (it != m_tabStates.constEnd() && (it->isAudible || it->isPlaying || it->probeInFlight));
            bool const youtubeVideoCandidate = !youtubeVideoIdForUrl(oldTab->url).isEmpty();
            bool const alreadyInjectedAudioOnly = (it != m_tabStates.constEnd()
                && it->injectedForTesting && !it->hasVideo);
            if ((audioPlaying || youtubeVideoCandidate) && !alreadyInjectedAudioOnly) {
                requestDeferredAutoPipProbe(oldId);
            }
        }
    }
}

void MediaController::handleTabClosed(int tabId)
{
    cancelPendingAutoPip(tabId);
    if (m_autoPipSuppressedTabId == tabId)
        m_autoPipSuppressedTabId = -1;
    if (m_pendingCssRestoreTabId == tabId) {
        m_pendingCssRestoreTabId = -1;
        m_pipCssRestoreFallbackTimer.stop();
    }
    if (m_pipActive && m_pipTabId == tabId)
        exitPip(false);
    if (auto it = m_webViewConns.find(tabId); it != m_webViewConns.end()) {
        for (auto const& c : it.value())
            disconnect(c);
        m_webViewConns.erase(it);
    }
    removeTabState(tabId);
}

void MediaController::handleTabUnloaded(int tabId)
{
    cancelPendingAutoPip(tabId);
    if (m_pendingCssRestoreTabId == tabId) {
        m_pendingCssRestoreTabId = -1;
        m_pipCssRestoreFallbackTimer.stop();
    }
    if (m_pipActive && m_pipTabId == tabId)
        exitPip(false);
    removeTabState(tabId);
}

void MediaController::removeTabState(int tabId)
{
    if (m_tabStates.remove(tabId) > 0) {
        recomputePrimaryMedia();
        updatePollTimer();
    }
}

void MediaController::updatePollTimer()
{
    bool anyLiveProbeable = false;
    bool anyPlaying = false;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        if (it.value().injectedForTesting)
            continue;
        auto const* tab = m_tabManager ? m_tabManager->tabById(it.key()) : nullptr;
        if (!tab || !tab->isLoaded || !tab->webView || !tab->webView->hasLivePageView())
            continue;
        anyLiveProbeable = true;
        if (it.value().isPlaying || it.value().isAudible)
            anyPlaying = true;
    }

    if (!anyLiveProbeable) {
        m_pollTimer.stop();
        return;
    }

    int const desiredInterval = anyPlaying ? 500 : 1500;
    if (m_pollTimer.interval() != desiredInterval)
        m_pollTimer.setInterval(desiredInterval);
    if (!m_pollTimer.isActive())
        m_pollTimer.start();
}

void MediaController::onPollTimerTick()
{
    if (!m_tabManager) {
        m_pollTimer.stop();
        return;
    }

    QVector<int> toProbe;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        if (it.value().injectedForTesting || it.value().probeInFlight)
            continue;
        auto const* tab = m_tabManager->tabById(it.key());
        if (!tab || !tab->isLoaded || !tab->webView || !tab->webView->hasLivePageView())
            continue;
        toProbe.append(it.key());
    }

    for (int tid : toProbe)
        probeTab(tid, false);
}

void MediaController::probeTabNow(int tabId)
{
    probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/true);
}

void MediaController::probeTab(int tabId, bool openPipIfVideoFound, bool urgent)
{
    if (!m_tabManager || tabId < 0)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded)
        return;
    bool const useTestTransport = static_cast<bool>(m_probeTransportForTesting);
    if (!useTestTransport && (!tab->webView || !tab->webView->hasLivePageView()))
        return;

    auto& st = m_tabStates[tabId];
    st.tabId = tabId;
    if (st.probeInFlight) {
        if (urgent)
            st.reprobeRequested = true;
        return;
    }
    st.probeInFlight = true;
    st.reprobeRequested = false;

    quint64 const seq = m_nextProbeSeq++;
    QPointer<MediaController> safeThis(this);
    auto onResult = [safeThis, tabId, seq, openPipIfVideoFound](QString const& jsonStr) {
        if (!safeThis)
            return;
        safeThis->applyProbeResult(tabId, jsonStr, seq, openPipIfVideoFound);
    };

    if (useTestTransport) {
        m_probeTransportForTesting(tabId, seq, std::move(onResult));
        return;
    }

    tab->webView->evaluateJavaScript(build_media_probe_script(seq), std::move(onResult));
}

void MediaController::applyProbeResult(int tabId, QString const& jsonStr, quint64 probeSeq, bool openPipIfVideoFound)
{
    auto it = m_tabStates.find(tabId);
    if (it == m_tabStates.end()) {
        cancelPendingAutoPip(tabId);
        return;
    }
    it->probeInFlight = false;
    bool const needReprobe = it->reprobeRequested;
    it->reprobeRequested = false;
    if (it->injectedForTesting)
        return;

    if (jsonStr.isEmpty()) {
        if (needReprobe) {
            probeTab(tabId, openPipIfVideoFound, false);
        } else {
            cancelPendingAutoPip(tabId);
        }
        return;
    }

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(jsonStr.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (needReprobe) {
            probeTab(tabId, openPipIfVideoFound, false);
        } else {
            cancelPendingAutoPip(tabId);
        }
        return;
    }

    QJsonObject const obj = doc.object();
    if (static_cast<quint64>(obj.value(QStringLiteral("__ravelMediaProbe")).toDouble(0)) != probeSeq) {
        if (needReprobe)
            probeTab(tabId, openPipIfVideoFound, false);
        else
            cancelPendingAutoPip(tabId);
        return;
    }

    bool const found = obj.value(QStringLiteral("found")).toBool(false);
    if (!found) {
        if (needReprobe) {
            probeTab(tabId, openPipIfVideoFound, false);
            return;
        }
        cancelPendingAutoPip(tabId);
        if (!it->isAudible) {
            if (m_pipActive && m_pipTabId == tabId)
                exitPip(false);
            m_tabStates.erase(it);
        } else {
            it->hasMediaElement = false;
        }
        recomputePrimaryMedia();
        updatePollTimer();
        return;
    }

    bool const wasPlaying = it->isPlaying;
    it->hasMediaElement = true;
    it->isPlaying = obj.value(QStringLiteral("isPlaying")).toBool(false);
    bool const jsMuted = obj.value(QStringLiteral("isMuted")).toBool(false);
    auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    it->isMuted = jsMuted || (tab && tab->isMuted);
    it->volume = std::clamp(obj.value(QStringLiteral("volume")).toDouble(1.0), 0.0, 1.0);
    it->positionSec = std::max(0.0, obj.value(QStringLiteral("positionSec")).toDouble(0.0));
    it->durationSec = std::max(0.0, obj.value(QStringLiteral("durationSec")).toDouble(0.0));
    it->isLiveStream = obj.value(QStringLiteral("isLiveStream")).toBool(false);
    it->hasVideo = obj.value(QStringLiteral("hasVideo")).toBool(false);
    it->canSeek = obj.value(QStringLiteral("canSeek")).toBool(false);
    it->videoWidth = std::max(0, obj.value(QStringLiteral("videoWidth")).toInt(0));
    it->videoHeight = std::max(0, obj.value(QStringLiteral("videoHeight")).toInt(0));
    it->canGoNext = obj.value(QStringLiteral("canGoNext")).toBool(false);
    it->canGoPrevious = obj.value(QStringLiteral("canGoPrevious")).toBool(false);
    it->mediaTitle = obj.value(QStringLiteral("title")).toString().trimmed();
    it->mediaArtist = obj.value(QStringLiteral("artist")).toString().trimmed();
    it->mediaArtworkUrl = normalizeArtworkUrl(
        obj.value(QStringLiteral("artworkUrl")).toString(),
        tab ? tab->url : QString());

    if (it->isPlaying && !wasPlaying) {
        it->lastActiveStamp = ++m_monotonicStamp;
        m_dismissed = false;
    } else if (it->lastActiveStamp == 0) {
        it->lastActiveStamp = ++m_monotonicStamp;
    }

    bool const confirmedHasVideo = it->hasVideo;
    bool const confirmedPlaying = it->isPlaying;

    recomputePrimaryMedia();
    updatePollTimer();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();

    // Deferred Auto-PiP confirm on first switch away (RAV-30):
    // Verify tab is STILL away, loaded, not suppressed, not split-visible, and Auto-PiP is enabled.
    if (m_pendingAutoPipTabId == tabId) {
        int const curActiveId = m_tabManager ? m_tabManager->activeTabId() : -1;
        bool const stillEligible = autoPipEnabled()
            && !m_pipActive
            && m_tabManager != nullptr
            && curActiveId != tabId
            && tabId != m_autoPipSuppressedTabId
            && !tabsShareSplitGroup(tabId, curActiveId)
            && tab != nullptr
            && tab->isLoaded
            && !tab->agentOpened
            && !tab->agentActive;

        if (stillEligible && confirmedHasVideo && confirmedPlaying) {
            m_pendingAutoPipTabId = -1;
            enterPip(tabId);
            return;
        }
        if (needReprobe && stillEligible) {
            // Keep m_pendingAutoPipTabId armed for the single urgent follow-up probe.
            probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/false);
            return;
        }
        m_pendingAutoPipTabId = -1;
    }

    if (needReprobe) {
        probeTab(tabId, openPipIfVideoFound, false);
        return;
    }

    if (openPipIfVideoFound && confirmedHasVideo && !m_pipActive)
        enterPip(tabId);
}

QString MediaController::resolvedTitleForState(TabMediaState const& st) const
{
    if (!st.mediaTitle.isEmpty())
        return st.mediaTitle;
    if (auto const* tab = m_tabManager ? m_tabManager->tabById(st.tabId) : nullptr) {
        if (!tab->title.trimmed().isEmpty())
            return tab->title.trimmed();
        QString const host = TabManager::displayHostForUrl(tab->url);
        if (!host.isEmpty())
            return host;
    }
    return QStringLiteral("Media");
}

QString MediaController::resolvedArtistForState(TabMediaState const& st) const
{
    if (!st.mediaArtist.isEmpty())
        return st.mediaArtist;
    if (auto const* tab = m_tabManager ? m_tabManager->tabById(st.tabId) : nullptr) {
        QString const host = TabManager::displayHostForUrl(tab->url);
        if (!host.isEmpty())
            return host;
    }
    return {};
}

QString MediaController::youtubeVideoIdForUrl(QString const& rawUrl)
{
    QUrl const url(rawUrl.trimmed());
    if (!url.isValid())
        return {};
    QString const host = url.host().toLower();
    static QRegularExpression const kValidIdRe(QStringLiteral("^[A-Za-z0-9_-]{11}$"));

    auto validate = [](QString const& candidate) -> QString {
        QString const trimmed = candidate.trimmed();
        return kValidIdRe.match(trimmed).hasMatch() ? trimmed : QString();
    };

    if (host == QStringLiteral("youtu.be") || host == QStringLiteral("www.youtu.be")) {
        QStringList const segs = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (!segs.isEmpty())
            return validate(segs.first());
        return {};
    }

    bool const isYoutubeHost = host == QStringLiteral("youtube.com")
        || host == QStringLiteral("www.youtube.com")
        || host == QStringLiteral("m.youtube.com")
        || host == QStringLiteral("music.youtube.com")
        || host == QStringLiteral("youtube-nocookie.com")
        || host == QStringLiteral("www.youtube-nocookie.com");
    if (!isYoutubeHost)
        return {};

    QUrlQuery const query(url);
    if (query.hasQueryItem(QStringLiteral("v"))) {
        if (QString const id = validate(query.queryItemValue(QStringLiteral("v"))); !id.isEmpty())
            return id;
    }

    QStringList const segs = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (segs.size() >= 2
        && (segs.at(0) == QStringLiteral("shorts")
            || segs.at(0) == QStringLiteral("embed")
            || segs.at(0) == QStringLiteral("live")
            || segs.at(0) == QStringLiteral("v"))) {
        return validate(segs.at(1));
    }
    return {};
}

QString MediaController::youtubeThumbnailUrlForUrl(QString const& rawUrl)
{
    QString const videoId = youtubeVideoIdForUrl(rawUrl);
    if (videoId.isEmpty())
        return {};
    return QStringLiteral("https://i.ytimg.com/vi/%1/mqdefault.jpg").arg(videoId);
}

QString MediaController::normalizeArtworkUrl(QString const& artworkUrl, QString const& pageUrl)
{
    QString const trimmed = artworkUrl.trimmed();
    QString const ytFallback = youtubeThumbnailUrlForUrl(pageUrl);

    if (!trimmed.isEmpty()) {
        // Strictly validate scheme in native C++ so hostile pages cannot smuggle file://,
        // qrc:/, javascript:, or relative paths into QML Image or MPRIS mpris:artUrl.
        QUrl const parsed(trimmed);
        QString const scheme = parsed.scheme().toLower();
        bool const isSafeHttp = (scheme == QStringLiteral("https") || scheme == QStringLiteral("http"))
            && parsed.isValid() && !parsed.isRelative() && !parsed.host().isEmpty();
        bool const isSafeDataImage = (scheme == QStringLiteral("data"))
            && parsed.isValid()
            && trimmed.startsWith(QStringLiteral("data:image/"), Qt::CaseInsensitive);

        if (!isSafeHttp && !isSafeDataImage)
            return ytFallback;

        // Rewrite YouTube WebP thumbnails (which qtbase without qtimageformats cannot decode)
        // directly to their guaranteed JPEG equivalent on i.ytimg.com.
        static QRegularExpression const kYtWebpRe(
            QStringLiteral("^https?://i\\d*\\.ytimg\\.com/vi_webp/([A-Za-z0-9_-]{11})/"),
            QRegularExpression::CaseInsensitiveOption);
        if (auto const m = kYtWebpRe.match(trimmed); m.hasMatch())
            return QStringLiteral("https://i.ytimg.com/vi/%1/mqdefault.jpg").arg(m.captured(1));

        // If the page is YouTube and MediaSession gave an unsupported .webp URL, use the JPEG thumbnail.
        QString const lower = trimmed.toLower();
        if ((lower.contains(QStringLiteral(".webp")) || lower.contains(QStringLiteral("image/webp")))
            && !ytFallback.isEmpty()) {
            return ytFallback;
        }
        return trimmed;
    }

    return ytFallback;
}

QString MediaController::resolvedArtworkForState(TabMediaState const& st) const
{
    QString pageUrl;
    if (auto const* tab = m_tabManager ? m_tabManager->tabById(st.tabId) : nullptr)
        pageUrl = tab->url;
    QString const normalized = normalizeArtworkUrl(st.mediaArtworkUrl, pageUrl);
    if (!normalized.isEmpty())
        return normalized;
    return resolvedFaviconForTab(st.tabId);
}

QString MediaController::resolvedFaviconForTab(int tabId) const
{
    if (auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr)
        return tab->faviconSource;
    return {};
}

void MediaController::recomputePrimaryMedia()
{
    int bestTabId = -1;
    bool bestPlaying = false;
    qint64 bestStamp = -1;
    int const activeId = m_tabManager ? m_tabManager->activeTabId() : -1;

    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        TabMediaState const& st = it.value();
        auto const* tab = m_tabManager ? m_tabManager->tabById(st.tabId) : nullptr;
        if (m_tabManager && (!tab || !tab->isLoaded || tab->agentOpened || tab->agentActive))
            continue;
        if (!st.hasMediaElement && !st.isAudible && !st.injectedForTesting)
            continue;

        bool const playing = st.isPlaying || st.isAudible;
        bool take = false;
        if (bestTabId < 0) {
            take = true;
        } else if (playing && !bestPlaying) {
            take = true;
        } else if (playing == bestPlaying) {
            if (st.lastActiveStamp > bestStamp) {
                take = true;
            } else if (st.lastActiveStamp == bestStamp && st.tabId == activeId) {
                take = true;
            }
        }
        if (take) {
            bestTabId = st.tabId;
            bestPlaying = playing;
            bestStamp = st.lastActiveStamp;
        }
    }

    bool nextHasMedia = (bestTabId >= 0);
    int nextTabId = bestTabId;
    QString nextTitle;
    QString nextArtist;
    QString nextArtwork;
    QString nextFavicon;
    bool nextPlaying = false;
    bool nextMuted = false;
    qreal nextVolume = 1.0;
    qreal nextPos = 0.0;
    qreal nextDur = 0.0;
    bool nextLive = false;
    bool nextHasVideo = false;
    bool nextCanSeek = false;
    int nextVW = 0;
    int nextVH = 0;
    bool nextCanNext = false;
    bool nextCanPrev = false;

    if (nextHasMedia) {
        TabMediaState const& st = m_tabStates[bestTabId];
        nextTitle = resolvedTitleForState(st);
        nextArtist = resolvedArtistForState(st);
        nextArtwork = resolvedArtworkForState(st);
        nextFavicon = resolvedFaviconForTab(bestTabId);
        nextPlaying = st.isPlaying || st.isAudible;
        nextMuted = st.isMuted;
        nextVolume = st.volume;
        nextPos = st.positionSec;
        nextDur = st.durationSec;
        nextLive = st.isLiveStream;
        nextHasVideo = st.hasVideo;
        nextCanSeek = st.canSeek;
        nextVW = st.videoWidth;
        nextVH = st.videoHeight;
        nextCanNext = st.canGoNext;
        nextCanPrev = st.canGoPrevious;
    } else {
        m_dismissed = false;
    }

    bool const playbackChanged = (m_hasMedia != nextHasMedia || m_mediaTabId != nextTabId || m_isPlaying != nextPlaying);
    bool const metaChanged = (m_title != nextTitle || m_artist != nextArtist || m_artworkUrl != nextArtwork
        || m_faviconSource != nextFavicon || std::abs(m_durationSec - nextDur) > 0.01
        || m_isLiveStream != nextLive);
    bool const volChanged = (m_isMuted != nextMuted || std::abs(m_volume - nextVolume) > 0.001);
    bool const posChanged = (std::abs(m_positionSec - nextPos) > 0.05);
    bool const generalChanged = playbackChanged || metaChanged || volChanged
        || m_hasVideo != nextHasVideo || m_canSeek != nextCanSeek
        || m_videoWidth != nextVW || m_videoHeight != nextVH
        || m_canGoNext != nextCanNext || m_canGoPrevious != nextCanPrev;

    m_hasMedia = nextHasMedia;
    m_mediaTabId = nextTabId;
    m_title = nextTitle;
    m_artist = nextArtist;
    m_artworkUrl = nextArtwork;
    m_faviconSource = nextFavicon;
    m_isPlaying = nextPlaying;
    m_isMuted = nextMuted;
    m_volume = nextVolume;
    m_positionSec = nextPos;
    m_durationSec = nextDur;
    m_isLiveStream = nextLive;
    m_hasVideo = nextHasVideo;
    m_canSeek = nextCanSeek;
    m_videoWidth = nextVW;
    m_videoHeight = nextVH;
    m_canGoNext = nextCanNext;
    m_canGoPrevious = nextCanPrev;

    if (metaChanged)
        emit metadataChanged();
    if (volChanged)
        emit volumeChanged();
    if (posChanged)
        emit positionChanged();
    if (playbackChanged)
        emit playbackStateChanged();
    if (generalChanged)
        emit mediaChanged();

    bool const nextVisibleInTray = visibleInTray();
    if (nextVisibleInTray != m_lastVisibleInTray) {
        m_lastVisibleInTray = nextVisibleInTray;
        emit visibleInTrayChanged();
    }
}

bool MediaController::visibleInTray() const
{
    auto* cfg = effectiveConfig();
    bool const enabled = cfg ? cfg->mediaMiniPlayer() : true;
    return enabled && m_hasMedia && !m_dismissed;
}

bool MediaController::autoPipEnabled() const
{
    auto* cfg = effectiveConfig();
    return cfg ? cfg->mediaAutoPip() : true;
}

void MediaController::setAutoPipEnabled(bool enabled)
{
    if (auto* cfg = effectiveConfig()) {
        if (cfg->mediaAutoPip() != enabled)
            cfg->setMediaAutoPip(enabled);
    }
}

void MediaController::executeMediaCommandOnTab(int tabId, QString const& jsBody)
{
    if (!m_tabManager || tabId < 0)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded || !tab->webView || !tab->webView->hasLivePageView())
        return;
    QString const script = QStringLiteral("(() => { try { %1 %2 } catch (_) {} })();")
                               .arg(build_media_select_helper_js(), jsBody);
    tab->webView->runJavaScript(script);
}

void MediaController::togglePlayPauseOnTab(int tabId)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    auto& st = m_tabStates[tabId];
    bool const currentlyPlaying = st.isPlaying || st.isAudible;
    bool const nextPlaying = !currentlyPlaying;
    st.isPlaying = nextPlaying;
    if (!nextPlaying) {
        st.isAudible = false;
    } else {
        st.lastActiveStamp = ++m_monotonicStamp;
        m_dismissed = false;
    }
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (!el) return; if (el.paused || el.ended) { el.play().catch(()=>{}); } else { el.pause(); }"));
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::playOnTab(int tabId)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    auto& st = m_tabStates[tabId];
    st.isPlaying = true;
    st.lastActiveStamp = ++m_monotonicStamp;
    m_dismissed = false;
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el) el.play().catch(()=>{});"));
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::pauseOnTab(int tabId)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    auto& st = m_tabStates[tabId];
    st.isPlaying = false;
    st.isAudible = false;
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el) el.pause();"));
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::seekByOnTab(int tabId, double deltaSec)
{
    if (tabId < 0 || !m_tabStates.contains(tabId) || !std::isfinite(deltaSec))
        return;
    auto& st = m_tabStates[tabId];
    if (st.isLiveStream)
        return;
    double target = st.positionSec + deltaSec;
    if (st.durationSec > 0.0)
        target = std::clamp(target, 0.0, st.durationSec);
    else
        target = std::max(0.0, target);
    seekToOnTab(tabId, target);
}

void MediaController::seekToOnTab(int tabId, double positionSec)
{
    if (tabId < 0 || !m_tabStates.contains(tabId) || !std::isfinite(positionSec))
        return;
    auto& st = m_tabStates[tabId];
    if (st.isLiveStream)
        return;
    double target = std::max(0.0, positionSec);
    if (st.durationSec > 0.0)
        target = std::min(target, st.durationSec);
    st.positionSec = target;
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el && Number.isFinite(%1)) { el.currentTime = %1; }")
            .arg(target, 0, 'f', 3));
    recomputePrimaryMedia();
    if (tabId == m_mediaTabId)
        emit seeked(target);
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
}

void MediaController::setMutedOnTab(int tabId, bool muted)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    auto& st = m_tabStates[tabId];
    st.isMuted = muted;
    if (m_tabManager)
        m_tabManager->setTabMuted(tabId, muted);
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el) { el.muted = %1; }")
            .arg(muted ? QStringLiteral("true") : QStringLiteral("false")));
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
}

void MediaController::togglePlayPause()
{
    togglePlayPauseOnTab(m_mediaTabId);
}

void MediaController::play()
{
    playOnTab(m_mediaTabId);
}

void MediaController::pause()
{
    pauseOnTab(m_mediaTabId);
}

void MediaController::stop()
{
    if (m_mediaTabId < 0 || !m_tabStates.contains(m_mediaTabId))
        return;
    int const tid = m_mediaTabId;
    auto& st = m_tabStates[tid];
    st.isPlaying = false;
    st.isAudible = false;
    st.positionSec = 0.0;
    executeMediaCommandOnTab(
        tid,
        QStringLiteral("const el = __ravelPickMedia(); if (el) { el.pause(); try { el.currentTime = 0; } catch (_) {} }"));
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tid)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::seekBy(double deltaSec)
{
    seekByOnTab(m_mediaTabId, deltaSec);
}

void MediaController::seekTo(double positionSec)
{
    seekToOnTab(m_mediaTabId, positionSec);
}

void MediaController::toggleMute()
{
    if (m_mediaTabId < 0)
        return;
    setMutedOnTab(m_mediaTabId, !m_isMuted);
}

void MediaController::setMuted(bool muted)
{
    setMutedOnTab(m_mediaTabId, muted);
}

void MediaController::setVolume(double vol)
{
    if (m_mediaTabId < 0 || !m_tabStates.contains(m_mediaTabId) || !std::isfinite(vol))
        return;
    double const clamped = std::clamp(vol, 0.0, 1.0);
    auto& st = m_tabStates[m_mediaTabId];
    st.volume = clamped;
    if (clamped > 0.0 && st.isMuted) {
        st.isMuted = false;
        if (m_tabManager)
            m_tabManager->setTabMuted(m_mediaTabId, false);
    }
    executeMediaCommandOnTab(
        m_mediaTabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el) { el.volume = %1; if (%1 > 0 && el.muted) el.muted = false; }")
            .arg(clamped, 0, 'f', 3));
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == m_mediaTabId)
        emit pipStateChanged();
}

void MediaController::previousTrack()
{
    if (m_mediaTabId < 0)
        return;
    executeMediaCommandOnTab(
        m_mediaTabId,
        QStringLiteral(R"RAVEL_JS(
            const prevBtn = document.querySelector('.ytp-prev-button, [data-testid="control-button-skip-back"], button[aria-label*="Previous" i]');
            if (prevBtn && !prevBtn.disabled) {
                prevBtn.click();
            } else {
                const el = __ravelPickMedia();
                if (el && Number.isFinite(el.currentTime)) el.currentTime = 0;
            }
        )RAVEL_JS"));
}

void MediaController::nextTrack()
{
    if (m_mediaTabId < 0)
        return;
    executeMediaCommandOnTab(
        m_mediaTabId,
        QStringLiteral(R"RAVEL_JS(
            const nextBtn = document.querySelector('.ytp-next-button, [data-testid="control-button-skip-forward"], button[aria-label*="Next" i]');
            if (nextBtn && !nextBtn.disabled) nextBtn.click();
        )RAVEL_JS"));
}

void MediaController::focusMediaTab()
{
    if (!m_tabManager || m_mediaTabId < 0)
        return;
    if (auto const* tab = m_tabManager->tabById(m_mediaTabId);
        tab && (tab->agentOpened || tab->agentActive)) {
        return;
    }
    m_tabManager->activateTab(m_mediaTabId);
    emit raiseWindowRequested();
}

void MediaController::dismissMiniPlayer()
{
    if (m_dismissed)
        return;
    m_dismissed = true;
    bool const nowVisible = visibleInTray();
    if (nowVisible != m_lastVisibleInTray) {
        m_lastVisibleInTray = nowVisible;
        emit visibleInTrayChanged();
    }
}

void MediaController::applyPipVideoCss(int tabId, bool enable)
{
    if (!m_tabManager || tabId < 0)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded || !tab->webView || !tab->webView->hasLivePageView())
        return;
    tab->webView->runJavaScript(build_pip_css_script(enable));
}

bool MediaController::enterPip(int tabId)
{
    if (!m_tabManager)
        return false;

    int targetTabId = tabId;
    if (targetTabId < 0) {
        if (m_hasMedia && m_hasVideo && m_mediaTabId >= 0) {
            targetTabId = m_mediaTabId;
        } else {
            // Find any tracked video tab (excluding agent-opened/agent-active tabs, RAV-42 G6)
            for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
                auto const* candidate = m_tabManager->tabById(it.key());
                if (it.value().hasVideo && (!candidate || (!candidate->agentOpened && !candidate->agentActive))) {
                    targetTabId = it.key();
                    break;
                }
            }
        }
    }

    if (targetTabId < 0) {
        // Probe active tab asynchronously in case a muted/paused video is present.
        int const activeId = m_tabManager->activeTabId();
        if (activeId >= 0)
            probeTab(activeId, /*openPipIfVideoFound=*/true);
        return false;
    }

    auto const* tab = m_tabManager->tabById(targetTabId);
    if (!tab || !tab->isLoaded)
        return false;

    if (m_pipActive && m_pipTabId == targetTabId)
        return true;

    if (m_pipActive && m_pipTabId >= 0 && m_pipTabId != targetTabId) {
        applyPipVideoCss(m_pipTabId, false);
        m_tabManager->setTabInPip(m_pipTabId, false);
    }

    if (m_pendingCssRestoreTabId >= 0) {
        m_pipCssRestoreFallbackTimer.stop();
        int const prevPending = m_pendingCssRestoreTabId;
        m_pendingCssRestoreTabId = -1;
        if (prevPending != targetTabId)
            applyPipVideoCss(prevPending, false);
    }

    m_pipTabId = targetTabId;
    m_pipActive = true;
    m_tabManager->setTabInPip(targetTabId, true);
    cancelPendingAutoPip();
    if (m_autoPipSuppressedTabId == targetTabId)
        m_autoPipSuppressedTabId = -1;

    applyPipVideoCss(targetTabId, true);
    emit pipStateChanged();
    return true;
}

void MediaController::setDeferPipCssRestore(bool defer)
{
    if (m_deferPipCssRestore == defer)
        return;
    m_deferPipCssRestore = defer;
    emit deferPipCssRestoreChanged();
}

void MediaController::finishPipExitCssRestore()
{
    m_pipCssRestoreFallbackTimer.stop();
    if (m_pendingCssRestoreTabId < 0)
        return;
    int const tabId = m_pendingCssRestoreTabId;
    m_pendingCssRestoreTabId = -1;
    if (!m_pipActive || m_pipTabId != tabId)
        applyPipVideoCss(tabId, false);
}

void MediaController::exitPip(bool focusSourceTab)
{
    if (!m_pipActive)
        return;
    int const prevTabId = m_pipTabId;
    m_pipActive = false;
    m_pipTabId = -1;
    if (m_tabManager && prevTabId >= 0)
        m_tabManager->setTabInPip(prevTabId, false);
    if (prevTabId >= 0) {
        if (m_deferPipCssRestore) {
            if (m_pendingCssRestoreTabId >= 0 && m_pendingCssRestoreTabId != prevTabId)
                applyPipVideoCss(m_pendingCssRestoreTabId, false);
            m_pendingCssRestoreTabId = prevTabId;
            m_pipCssRestoreFallbackTimer.start();
        } else {
            applyPipVideoCss(prevTabId, false);
        }
    }
    emit pipStateChanged();

    if (focusSourceTab && prevTabId >= 0 && m_tabManager) {
        m_tabManager->activateTab(prevTabId);
        emit raiseWindowRequested();
    }
}

bool MediaController::togglePip()
{
    if (m_pipActive) {
        exitPip(false);
        return false;
    }
    return enterPip(-1);
}

void MediaController::dismissPipManually()
{
    cancelPendingAutoPip();
    if (!m_pipActive)
        return;
    int const prevTabId = m_pipTabId;
    m_autoPipSuppressedTabId = prevTabId;
    exitPip(false);
}

void MediaController::returnToPipTab()
{
    if (!m_pipActive)
        return;
    m_autoPipSuppressedTabId = -1;
    exitPip(true);
}

void MediaController::pipTogglePlayPause()
{
    if (m_pipActive && m_pipTabId >= 0)
        togglePlayPauseOnTab(m_pipTabId);
}

void MediaController::pipSeekBy(double deltaSec)
{
    if (m_pipActive && m_pipTabId >= 0)
        seekByOnTab(m_pipTabId, deltaSec);
}

void MediaController::pipSeekTo(double positionSec)
{
    if (m_pipActive && m_pipTabId >= 0)
        seekToOnTab(m_pipTabId, positionSec);
}

void MediaController::pipToggleMute()
{
    if (m_pipActive && m_pipTabId >= 0) {
        bool const currentlyMuted = pipIsMuted();
        setMutedOnTab(m_pipTabId, !currentlyMuted);
    }
}

QString MediaController::pipTitle() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return {};
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return resolvedTitleForState(it.value());
    if (auto const* tab = m_tabManager ? m_tabManager->tabById(m_pipTabId) : nullptr)
        return tab->title;
    return {};
}

QString MediaController::pipArtist() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return {};
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return resolvedArtistForState(it.value());
    return {};
}

bool MediaController::pipIsPlaying() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return false;
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return it->isPlaying || it->isAudible;
    return false;
}

bool MediaController::pipIsMuted() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return false;
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return it->isMuted;
    return false;
}

qreal MediaController::pipPositionSec() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return 0.0;
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return it->positionSec;
    return 0.0;
}

qreal MediaController::pipDurationSec() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return 0.0;
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return it->durationSec;
    return 0.0;
}

bool MediaController::pipIsLiveStream() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return false;
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return it->isLiveStream;
    return false;
}

bool MediaController::pipCanSeek() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return false;
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return it->canSeek;
    return false;
}

qreal MediaController::pipVideoAspectRatio() const
{
    if (m_pipActive && m_pipTabId >= 0) {
        if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd()) {
            if (it->videoWidth > 0 && it->videoHeight > 0)
                return std::clamp(static_cast<qreal>(it->videoWidth) / static_cast<qreal>(it->videoHeight), 0.5, 3.0);
        }
    }
    return 16.0 / 9.0;
}

void MediaController::setMediaStateForTesting(int tabId, QVariantMap const& state)
{
    if (tabId < 0)
        return;
    auto& st = m_tabStates[tabId];
    st.tabId = tabId;
    st.injectedForTesting = true;
    st.hasMediaElement = state.value(QStringLiteral("hasMediaElement"), true).toBool();
    st.isPlaying = state.value(QStringLiteral("isPlaying"), true).toBool();
    st.isAudible = state.value(QStringLiteral("isAudible"), st.isPlaying).toBool();
    st.isMuted = state.value(QStringLiteral("isMuted"), false).toBool();
    st.volume = std::clamp(state.value(QStringLiteral("volume"), 1.0).toDouble(), 0.0, 1.0);
    st.positionSec = std::max(0.0, state.value(QStringLiteral("positionSec"), 0.0).toDouble());
    st.durationSec = std::max(0.0, state.value(QStringLiteral("durationSec"), 0.0).toDouble());
    st.isLiveStream = state.value(QStringLiteral("isLiveStream"), false).toBool();
    st.hasVideo = state.value(QStringLiteral("hasVideo"), false).toBool();
    st.canSeek = state.value(QStringLiteral("canSeek"), !st.isLiveStream && st.durationSec > 0.0).toBool();
    st.videoWidth = state.value(QStringLiteral("videoWidth"), st.hasVideo ? 1920 : 0).toInt();
    st.videoHeight = state.value(QStringLiteral("videoHeight"), st.hasVideo ? 1080 : 0).toInt();
    st.canGoNext = state.value(QStringLiteral("canGoNext"), false).toBool();
    st.canGoPrevious = state.value(QStringLiteral("canGoPrevious"), false).toBool();
    st.mediaTitle = state.value(QStringLiteral("title")).toString();
    st.mediaArtist = state.value(QStringLiteral("artist")).toString();
    st.mediaArtworkUrl = state.value(QStringLiteral("artworkUrl")).toString();
    st.lastActiveStamp = ++m_monotonicStamp;
    if (st.isPlaying)
        m_dismissed = false;
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
}

void MediaController::setProbeTransportForTesting(ProbeTransportForTesting transport)
{
    m_probeTransportForTesting = std::move(transport);
}

void MediaController::simulateAudioPlayStateForTesting(int tabId, bool audible)
{
    bool muted = false;
    if (auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr)
        muted = tab->isMuted;
    handleTabAudioPlayingChanged(tabId, audible, muted);
}

void MediaController::clearMediaStateForTesting()
{
    cancelPendingAutoPip();
    if (m_pipActive)
        exitPip(false);
    if (m_tabManager && m_pipActive && m_pipTabId >= 0)
        m_tabManager->setTabInPip(m_pipTabId, false);

    m_tabStates.clear();
    m_dismissed = false;
    m_autoPipSuppressedTabId = -1;
    recomputePrimaryMedia();
}

QString MediaController::formatDuration(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0.0)
        seconds = 0.0;
    qint64 const total = static_cast<qint64>(std::floor(seconds + 0.0001));
    qint64 const hrs = total / 3600;
    qint64 const mins = (total % 3600) / 60;
    qint64 const secs = total % 60;
    if (hrs > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hrs)
            .arg(mins, 2, 10, QLatin1Char('0'))
            .arg(secs, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(mins)
        .arg(secs, 2, 10, QLatin1Char('0'));
}

}
