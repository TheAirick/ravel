#include "media/MediaController.h"
#include "media/MediaProbeScript.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/DiscardSnapshot.h"
#include "model/TabManager.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QRandomGenerator>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>
#include <iostream>

namespace Ravel {

namespace {

// RAV-55 finding 8: poll intervals and how long a tab stays polled after its media last
// played, changed audio state, or was controlled from the mini player, MPRIS or PiP. After
// that a paused tab gets no probes (no renderer wakeups, no shell timer) until the engine
// reports audio again, the user controls it, or the tab is activated.
constexpr int kPlayingPollIntervalMs = 500;
constexpr int kSettlingPollIntervalMs = 1500;
constexpr qint64 kRecentMediaPollWindowMs = 10000;

QString build_media_filter_helpers_js()
{
    return media_filter_helpers_js();
}

QString build_media_probe_script(
    quint64 seq,
    bool allowMutedVideo,
    bool allowMutedAudio,
    bool manualPipProbe,
    bool activePipTab)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    try {
        %2
        if (!window.__ravelMediaTracker) {
            try {
                const tracker = { lastInputMs: -1e9, userPausedEls: new WeakSet() };
                const markInput = (e) => {
                    if (e && e.isTrusted) tracker.lastInputMs = performance.now();
                };
                for (const ev of ['pointerdown', 'click', 'keydown', 'touchstart']) {
                    document.addEventListener(ev, markInput, true);
                }
                document.addEventListener('pause', (e) => {
                    const target = (e && typeof e.composedPath === 'function' && e.composedPath()[0]) || (e && e.target);
                    if (!target || (target.tagName !== 'VIDEO' && target.tagName !== 'AUDIO')) return;
                    if (target.ended || window.__ravelProgrammaticPause) return;
                    if (!__ravelIsElementAudible(target)) return;
                    if (performance.now() - tracker.lastInputMs <= 1500)
                        tracker.userPausedEls.add(target);
                }, true);
                document.addEventListener('play', (e) => {
                    const target = (e && typeof e.composedPath === 'function' && e.composedPath()[0]) || (e && e.target);
                    if (target && tracker.userPausedEls)
                        tracker.userPausedEls.delete(target);
                }, true);
                Object.defineProperty(window, '__ravelMediaTracker', {
                    value: tracker,
                    writable: false,
                    configurable: true,
                    enumerable: false,
                });
            } catch (_) {}
        }
        const allowMutedVideo = %3;
        const allowMutedAudio = %4;
        const manualPipProbe = %5;
        const activePipTab = %6;

        const elems = __ravelCollectMedia('video, audio', 64);

        // Phase A: Select the largest visible Auto-PiP-eligible <video> (strictly excludes
        // muted, zero-volume, tiny banner/ad, hidden, short/looping, and disablePictureInPicture videos).
        let bestAutoPipVideo = null;
        let bestAutoPipArea = -1;
        for (const el of elems) {
            if (el.tagName !== 'VIDEO') continue;
            if (!__ravelIsAutoPipEligibleVideo(el)) continue;
            const vis = __ravelVisibleRect(el);
            if (vis.area > bestAutoPipArea) {
                bestAutoPipArea = vis.area;
                bestAutoPipVideo = el;
            }
        }

        // Active PiP preservation (RAV-30): When this tab is actively hosted in PiP, preserve
        // the PiP-tagged <video> element across 500ms polls even if it is a manually-PiP'd
        // short/looping clip, muted, paused, or resized down to PipWindow's 280x158 minimum.
        let activePipEl = null;
        if (activePipTab) {
            for (const el of elems) {
                if (el.tagName === 'VIDEO' && el.getAttribute && el.getAttribute('data-ravel-pip-video') === '1') {
                    activePipEl = el;
                    break;
                }
            }
        }

        // Phase B: If no active-PiP or Auto-PiP-eligible video is selected, pick primary
        // substantive media for the Mini Media Player / MPRIS (or manual PiP when requested).
        let best = activePipEl || bestAutoPipVideo;
        let sawRejectedPlayingVideo = false;
        if (!best) {
            let bestScore = -1;
            for (const el of elems) {
                const playing = !el.paused && !el.ended;
                const ready = Number(el.readyState || 0);
                const isVideo = el.tagName === 'VIDEO';
                const hasSrc = Boolean(el.currentSrc || el.src || el.querySelector('source'));
                if (!playing && !hasSrc && ready === 0) continue;

                const audible = __ravelIsElementAudible(el);
                if (isVideo) {
                    const vis = __ravelVisibleRect(el);
                    const shortOrLoop = __ravelIsShortOrLooping(el);
                    const natOk = __ravelNaturalVideoSizeOk(el);
                    if (manualPipProbe || activePipTab) {
                        if (!vis.ok || !(vis.width >= 160 && vis.height >= 90)) {
                            if (playing) sawRejectedPlayingVideo = true;
                            continue;
                        }
                        let score = (playing ? 1000000 : 0)
                            + (audible ? 200000 : 0)
                            + (!shortOrLoop ? 100000 : 0)
                            + (!__ravelIsDisablePip(el) ? 50000 : 0)
                            + Math.min(40000, vis.area / 100)
                            + ready * 100;
                        if (score > bestScore) {
                            bestScore = score;
                            best = el;
                        }
                    } else {
                        const meaningfulSize = vis.ok && vis.width >= 320 && vis.height >= 180 && natOk;
                        if (!meaningfulSize || shortOrLoop || (!audible && !allowMutedVideo)) {
                            if (playing) sawRejectedPlayingVideo = true;
                            continue;
                        }
                        let score = (playing ? 1000000 : 0)
                            + (audible ? 200000 : 0)
                            + 10000 + Math.min(50000, vis.area / 100)
                            + ready * 100;
                        if (Number.isFinite(el.duration) && el.duration > 0) score += 50;
                        if (score > bestScore) {
                            bestScore = score;
                            best = el;
                        }
                    }
                } else {
                    if (!audible && !allowMutedAudio) continue;
                    let score = (playing ? 1000000 : 0)
                        + (audible ? 200000 : 0)
                        + ready * 100;
                    if (Number.isFinite(el.duration) && el.duration > 0) score += 50;
                    if (score > bestScore) {
                        bestScore = score;
                        best = el;
                    }
                }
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
                found: false,
                rejectedVideoOnly: Boolean(sawRejectedPlayingVideo),
                playResult: (window.__ravelPlayResult && typeof window.__ravelPlayResult === 'object') ? window.__ravelPlayResult : null
            });
        }

        // RAV-30: commands from the mini player, PiP and MPRIS act on the element the player shows.
        // Not enumerable, so a page listing window's properties doesn't see it.
        try { Object.defineProperty(window, '__ravelProbedMedia', { value: new WeakRef(best), writable: true, configurable: true, enumerable: false }); } catch (_) {}
        const isVideo = best.tagName === 'VIDEO';
        const vis = isVideo ? __ravelVisibleRect(best) : { ok: false, width: 0, height: 0, area: 0 };
        const vw = isVideo ? Math.round(Number(best.videoWidth || vis.width || 0)) : 0;
        const vh = isVideo ? Math.round(Number(best.videoHeight || vis.height || 0)) : 0;
        const rawDur = Number(best.duration);
        const isLive = rawDur === Infinity || (!Number.isFinite(rawDur) && best.seekable && best.seekable.length > 0);
        const durationSec = (Number.isFinite(rawDur) && rawDur > 0) ? rawDur : 0;
        const pos = (Number.isFinite(best.currentTime) && best.currentTime > 0) ? Number(best.currentTime) : 0;
        const vol = Number.isFinite(best.volume) ? Math.max(0, Math.min(1, Number(best.volume))) : 1;
        const canSeek = !isLive && durationSec > 0 && (!best.seekable || best.seekable.length > 0);
        const hasVideo = Boolean(isVideo && (
            (activePipTab && (best === activePipEl || (vis.ok && vis.width >= 160 && vis.height >= 90)))
            || (manualPipProbe && vis.ok && vis.width >= 160 && vis.height >= 90)
            || (vis.ok && vis.width >= 320 && vis.height >= 180 && __ravelNaturalVideoSizeOk(best))
        ));
        const autoPipEligible = Boolean(bestAutoPipVideo && best === bestAutoPipVideo);

        return JSON.stringify({
            __ravelMediaProbe: %1,
            found: true,
            isPlaying: !best.paused && !best.ended,
            ended: Boolean(best.ended),
            userPaused: Boolean(best.paused && !best.ended
                && window.__ravelMediaTracker
                && window.__ravelMediaTracker.userPausedEls
                && window.__ravelMediaTracker.userPausedEls.has(best)),
            isMuted: Boolean(best.muted),
            volume: vol,
            positionSec: pos,
            durationSec: durationSec,
            isLiveStream: Boolean(isLive),
            hasVideo: hasVideo,
            autoPipEligible: autoPipEligible,
            canSeek: Boolean(canSeek),
            videoWidth: vw,
            videoHeight: vh,
            canGoNext: Boolean(hasNextBtn),
            canGoPrevious: Boolean(hasPrevBtn),
            title: title,
            artist: artist,
            artworkUrl: artworkUrl,
            playResult: (window.__ravelPlayResult && typeof window.__ravelPlayResult === 'object') ? window.__ravelPlayResult : null
        });
    } catch (_) {
        return JSON.stringify({ __ravelMediaProbe: %1, found: false });
    }
})()
)RAVEL_JS")
        .arg(seq)
        .arg(build_media_filter_helpers_js())
        .arg(allowMutedVideo ? QStringLiteral("true") : QStringLiteral("false"))
        .arg(allowMutedAudio ? QStringLiteral("true") : QStringLiteral("false"))
        .arg(manualPipProbe ? QStringLiteral("true") : QStringLiteral("false"))
        .arg(activePipTab ? QStringLiteral("true") : QStringLiteral("false"));
}

QString build_media_select_helper_js()
{
    return QStringLiteral(R"RAVEL_JS(
%1
const __ravelPickMedia = () => {
    const elems = __ravelCollectMedia('video, audio', 64);
    for (const el of elems) {
        if (el.tagName === 'VIDEO' && el.getAttribute && el.getAttribute('data-ravel-pip-video') === '1')
            return el;
    }
    // RAV-30: the element the mini player shows (the last probe's pick), while it is in the page.
    try {
        const probed = window.__ravelProbedMedia ? window.__ravelProbedMedia.deref() : null;
        if (probed && probed.isConnected && elems.includes(probed))
            return probed;
    } catch (_) {}
    let bestAuto = null;
    let bestAutoArea = -1;
    for (const el of elems) {
        if (el.tagName !== 'VIDEO' || !__ravelIsAutoPipEligibleVideo(el)) continue;
        const vis = __ravelVisibleRect(el);
        if (vis.area > bestAutoArea) { bestAutoArea = vis.area; bestAuto = el; }
    }
    if (bestAuto) return bestAuto;

    // A paused video that isn't laid out at a useful size (a hidden tab, a narrow window) scores
    // below zero but is still the right target when it is all the page has (RAV-30: Play on a
    // sleeping tab in another Space did nothing because nothing was picked).
    let best = null;
    let bestScore = -Infinity;
    for (const el of elems) {
        const playing = !el.paused && !el.ended;
        const ready = Number(el.readyState || 0);
        const isVideo = el.tagName === 'VIDEO';
        const hasSrc = Boolean(el.currentSrc || el.src || el.querySelector('source'));
        if (!playing && !hasSrc && ready === 0) continue;
        const audible = __ravelIsElementAudible(el);
        let score = (playing ? 1000000 : 0) + (audible ? 200000 : 0) + ready * 100;
        if (isVideo) {
            const vis = __ravelVisibleRect(el);
            const substantive = vis.ok && vis.width >= 320 && vis.height >= 180
                && __ravelNaturalVideoSizeOk(el) && !__ravelIsShortOrLooping(el);
            if (!substantive) {
                score -= 1500000;
            } else {
                score += 10000 + Math.min(50000, vis.area / 100);
            }
        }
        if (score > bestScore) { bestScore = score; best = el; }
    }
    return best;
};
)RAVEL_JS")
        .arg(build_media_filter_helpers_js());
}

// RAV-204: keeps the page where the person left it while its video is in Picture-in-Picture.
// The page itself keeps its full height, so its position survives and the page can still scroll
// itself; the boxes around the video can't, so theirs are put back afterwards. A place the page
// scrolled to by itself meanwhile wins over the saved one, and nothing is put back on another page.
// window.__ravelPipPlace: note() while the PiP styles are on, then putBack() once they are gone.
QString build_pip_place_js()
{
    return QStringLiteral(R"RAVEL_JS(
        const __ravelPipPlaceFor = (ancestors) => {
            const page = () => location.pathname + location.search;
            const root = document.scrollingElement || document.documentElement;
            const read = (el) => el === root ? [window.scrollX, window.scrollY] : [el.scrollLeft, el.scrollTop];
            const move = (el, x, y) => (el === root ? window : el).scrollTo({ left: x, top: y, behavior: 'instant' });
            // Which way (0 across, 1 down) something scrolled `el` from `was`. Ending up at the very end of
            // a box that got too short for its old place isn't scrolling.
            const scrolled = (el, now, was) => {
                const end = el === root
                    ? [el.scrollWidth - window.innerWidth, el.scrollHeight - window.innerHeight]
                    : [el.scrollWidth - el.clientWidth, el.scrollHeight - el.clientHeight];
                return [0, 1].filter((i) => Math.abs(now[i] - was[i]) > 1 && !(now[i] < was[i] && now[i] >= end[i] - 1));
            };
            const listen = (onResize, onScroll) => {
                window.addEventListener('resize', onResize, true);
                window.addEventListener('scroll', onScroll, true);
                return () => {
                    window.removeEventListener('resize', onResize, true);
                    window.removeEventListener('scroll', onScroll, true);
                };
            };

            // Entered again before the last exit was finished, or re-applied after a wake: the places
            // still to be put back count, not where the squeezed page is now.
            const before = window.__ravelPipPlace || null;
            if (before) before.note();
            const kept = before && before.page === page() ? before : null;

            const boxes = [root];
            if (document.body && document.body !== root) boxes.push(document.body);
            boxes.push(...ancestors);
            const spots = boxes.map((el) => {
                const old = kept && kept.spots.find((s) => s.el === el);
                return { el, want: old ? old.want : read(el), at: null };
            });
            if (kept) spots.push(...kept.spots.filter((s) => !boxes.includes(s.el)));

            const place = {
                page: page(),
                spots,
                pageHeight: Math.max(root.scrollHeight, kept ? kept.pageHeight : 0),
                width: kept ? kept.width : window.innerWidth,
                stop: () => {},
                putAll() {
                    for (const s of spots) {
                        move(s.el, s.want[0], s.want[1]);
                        s.at = read(s.el);
                    }
                },
                // Called with the PiP styles just applied. From here on, where the page scrolls
                // something by itself is where it belongs.
                hold() {
                    this.putAll();
                    this.follow = () => {
                        for (const s of spots) {
                            const now = read(s.el);
                            for (const i of scrolled(s.el, now, s.at)) s.want[i] = now[i];
                            s.at = now;
                        }
                    };
                    this.stop = listen(this.follow, this.follow);
                },
                // Called with the PiP styles still on.
                note() {
                    if (this.follow) this.follow();
                    this.follow = null;
                    this.stop();
                },
                // Called with the PiP styles gone. The view can still have the small window's size
                // then, so this repeats on resize until the page is as wide as it was, or until
                // something else scrolls it.
                putBack() {
                    let over = false;
                    const done = () => {
                        this.stop();
                        if (window.__ravelPipPlace === this) window.__ravelPipPlace = null;
                    };
                    const apply = () => {
                        if (page() !== this.page) return done();
                        this.putAll();
                        // The page's own rules for this width only count once the resize event is over,
                        // and can make it longer again, so the last word is in the frame after it.
                        if (window.innerWidth === this.width)
                            requestAnimationFrame(() => {
                                if (over || window.innerWidth !== this.width) return;
                                if (page() === this.page) this.putAll();
                                done();
                            });
                    };
                    const unlisten = listen(apply, () => {
                        if (spots.some((s) => scrolled(s.el, read(s.el), s.at).length)) done();
                    });
                    this.stop = () => {
                        over = true;
                        unlisten();
                    };
                    apply();
                },
            };
            window.__ravelPipPlace = place;
            return place;
        };
)RAVEL_JS");
}

QString build_pip_css_script(bool enable)
{
    if (!enable) {
        return QStringLiteral(R"RAVEL_JS(
(() => {
    try {
        const place = window.__ravelPipPlace;
        if (place) place.note();
        if (typeof window.__ravelPipCleanup === 'function') {
            try { window.__ravelPipCleanup(); } catch (_) {}
            window.__ravelPipCleanup = null;
        }
        document.documentElement.classList.remove('__ravel_pip_active');
        const style = document.getElementById('__ravel_pip_style');
        if (style) style.remove();
        document.querySelectorAll('[data-ravel-pip-video]').forEach(el => el.removeAttribute('data-ravel-pip-video'));
        document.querySelectorAll('[data-ravel-pip-ancestor]').forEach(el => el.removeAttribute('data-ravel-pip-ancestor'));
        if (place) place.putBack();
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
        %1
        %2
        const videos = __ravelCollectMedia('video', 64);

        // Tier 1: Strictly prefer the largest visible Auto-PiP-eligible video so a small
        // muted/looping ad never hijacks PiP when a real player is present on the same page.
        let best = null;
        let bestArea = -1;
        for (const v of videos) {
            if (!__ravelIsAutoPipEligibleVideo(v)) continue;
            const vis = __ravelVisibleRect(v);
            if (vis.area > bestArea) {
                bestArea = vis.area;
                best = v;
            }
        }

        // Tier 2: Manual PiP fallback for a paused/user-muted substantive video.
        if (!best) {
            let bestScore = -1;
            for (const v of videos) {
                const vis = __ravelVisibleRect(v);
                if (!vis.ok || !(vis.width >= 320 && vis.height >= 180)) continue;
                if (!__ravelNaturalVideoSizeOk(v) || __ravelIsShortOrLooping(v) || __ravelIsDisablePip(v)) continue;
                const playing = !v.paused && !v.ended;
                const audible = __ravelIsElementAudible(v);
                const score = (playing ? 1000000 : 0) + (audible ? 200000 : 0) + vis.area + Number(v.readyState || 0) * 100;
                if (score > bestScore) { bestScore = score; best = v; }
            }
        }

        // Tier 3: Last-resort manual PiP fallback for any visible video.
        if (!best) {
            let bestScore = -1;
            for (const v of videos) {
                const vis = __ravelVisibleRect(v);
                const playing = !v.paused && !v.ended;
                const area = vis.ok ? vis.area : ((v.videoWidth || 0) * (v.videoHeight || 0));
                const score = (vis.ok ? 2000000 : 0) + (playing ? 1000000 : 0) + area + Number(v.readyState || 0) * 100;
                if (score > bestScore) { bestScore = score; best = v; }
            }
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

        // RAV-204: where the page and every scrolling box around the video are, to be put back when
        // PiP ends. The styles below squeeze those boxes into one screen, which moves them to their top.
        const place = __ravelPipPlaceFor(ancestors);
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
                scrollbar-width: none !important;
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
                scroll-behavior: auto !important;
                scroll-snap-type: none !important;
            }
            html.__ravel_pip_active {
                height: ${place.pageHeight}px !important;
                max-height: none !important;
            }
            html.__ravel_pip_active body * {
                visibility: hidden !important;
            }
            html.__ravel_pip_active body *:not([data-ravel-pip-ancestor="1"]):not([data-ravel-pip-video="1"]) {
                visibility: hidden !important;
                opacity: 0 !important;
                pointer-events: none !important;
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
                object-position: center center !important;
                border-radius: 0 !important;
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
                el.style.setProperty('object-position', 'center center', 'important');
                el.style.setProperty('border-radius', '0', 'important');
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
        place.hold();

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
)RAVEL_JS")
        .arg(build_media_filter_helpers_js(), build_pip_place_js());
}

}

// ---- RAV-62: MediaItemsModel ----

MediaItemsModel::MediaItemsModel(QObject* parent)
    : QAbstractListModel(parent)
{
}

int MediaItemsModel::rowCount(QModelIndex const& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

QVariant MediaItemsModel::data(QModelIndex const& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size())
        return {};
    MediaItemRow const& r = m_rows.at(index.row());
    switch (role) {
    case TabIdRole:
        return r.tabId;
    case TitleRole:
    case Qt::DisplayRole:
        return r.title;
    case ArtistRole:
        return r.artist;
    case ArtworkUrlRole:
        return r.artworkUrl;
    case FaviconSourceRole:
        return r.faviconSource;
    case IsPlayingRole:
        return r.isPlaying;
    case PlayingHeldRole:
        return r.playingHeld;
    case StateRole:
        return r.state;
    case PositionSecRole:
        return r.positionSec;
    case DurationSecRole:
        return r.durationSec;
    case IsLiveStreamRole:
        return r.isLiveStream;
    case HasVideoRole:
        return r.hasVideo;
    case IsInPipRole:
        return r.isInPip;
    case WorkspaceIdRole:
        return r.workspaceId;
    case IsEssentialRole:
        return r.isEssential;
    case FromOtherSpaceRole:
        return r.fromOtherSpace;
    case SpaceNameRole:
        return r.spaceName;
    case SpaceAccentRole:
        return r.spaceAccent;
    case SpaceIconRole:
        return r.spaceIcon;
    case ResumeHintRole:
        return r.resumeHint;
    default:
        return {};
    }
}

QHash<int, QByteArray> MediaItemsModel::roleNames() const
{
    return {
        { TabIdRole, "tabId" },
        { TitleRole, "title" },
        { ArtistRole, "artist" },
        { ArtworkUrlRole, "artworkUrl" },
        { FaviconSourceRole, "faviconSource" },
        { IsPlayingRole, "isPlaying" },
        { PlayingHeldRole, "playingHeld" },
        { StateRole, "itemState" },
        { PositionSecRole, "positionSec" },
        { DurationSecRole, "durationSec" },
        { IsLiveStreamRole, "isLiveStream" },
        { HasVideoRole, "hasVideo" },
        { IsInPipRole, "isInPip" },
        { WorkspaceIdRole, "workspaceId" },
        { IsEssentialRole, "isEssential" },
        { FromOtherSpaceRole, "fromOtherSpace" },
        { SpaceNameRole, "spaceName" },
        { SpaceAccentRole, "spaceAccent" },
        { SpaceIconRole, "spaceIcon" },
        { ResumeHintRole, "resumeHint" },
    };
}

QVariantMap MediaItemsModel::get(int row) const
{
    QVariantMap out;
    if (row < 0 || row >= m_rows.size())
        return out;
    QModelIndex const idx = index(row, 0);
    auto const names = roleNames();
    for (auto it = names.constBegin(); it != names.constEnd(); ++it)
        out.insert(QString::fromUtf8(it.value()), data(idx, it.key()));
    return out;
}

void MediaItemsModel::setRows(QVector<MediaItemRow> const& next)
{
    int const before = static_cast<int>(m_rows.size());
    // 1. Rows whose tab left the list, from the back.
    for (int i = static_cast<int>(m_rows.size()) - 1; i >= 0; --i) {
        int const id = m_rows.at(i).tabId;
        bool const kept = std::any_of(next.cbegin(), next.cend(), [id](MediaItemRow const& r) { return r.tabId == id; });
        if (!kept) {
            beginRemoveRows(QModelIndex(), i, i);
            m_rows.removeAt(i);
            endRemoveRows();
        }
    }
    // 2. Walk the new order: move rows up into place, or insert new ones.
    for (int i = 0; i < next.size(); ++i) {
        MediaItemRow const& want = next.at(i);
        if (i < m_rows.size() && m_rows.at(i).tabId == want.tabId) {
            if (!(m_rows.at(i) == want)) {
                m_rows[i] = want;
                emit dataChanged(index(i, 0), index(i, 0));
            }
            continue;
        }
        int found = -1;
        for (int j = i + 1; j < m_rows.size(); ++j) {
            if (m_rows.at(j).tabId == want.tabId) {
                found = j;
                break;
            }
        }
        if (found >= 0) {
            beginMoveRows(QModelIndex(), found, found, QModelIndex(), i);
            m_rows.move(found, i);
            endMoveRows();
            if (!(m_rows.at(i) == want)) {
                m_rows[i] = want;
                emit dataChanged(index(i, 0), index(i, 0));
            }
        } else {
            beginInsertRows(QModelIndex(), i, i);
            m_rows.insert(i, want);
            endInsertRows();
        }
    }
    if (m_rows.size() != before)
        emit countChanged();
}

MediaController::MediaController(QObject* parent)
    : QObject(parent)
    , m_items(new MediaItemsModel(this))
{
    m_clock.start();
    m_holdTimer.setSingleShot(true);
    connect(&m_holdTimer, &QTimer::timeout, this, &MediaController::recomputePrimaryMedia);
    m_debugPoll = qEnvironmentVariableIntValue("RAVEL_DEBUG_MEDIA_POLL") > 0;
    m_pollTimer.setSingleShot(false);
    m_pollTimer.setInterval(kPlayingPollIntervalMs);
    connect(&m_pollTimer, &QTimer::timeout, this, &MediaController::onPollTimerTick);
    m_pipCssRestoreFallbackTimer.setSingleShot(true);
    m_pipCssRestoreFallbackTimer.setInterval(300);
    connect(&m_pipCssRestoreFallbackTimer, &QTimer::timeout, this, &MediaController::finishPipExitCssRestore);
    m_wakeTimer.setSingleShot(false);
    m_wakeTimer.setInterval(500);
    connect(&m_wakeTimer, &QTimer::timeout, this, &MediaController::onWakeTimerTick);
    connectConfigSignals();
}

MediaController::~MediaController()
{
    m_pollTimer.stop();
    m_wakeTimer.stop();
    m_holdTimer.stop();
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
            // RAV-62: the Sidebar player settings change what the stack shows.
            recomputePrimaryMedia();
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
    m_lastEssentialActiveSpace.clear();
    m_previousActiveTabId = -1;
    m_pipOptions = {};
    m_pipActive = false;
    m_pipTabId = -1;
    m_autoPipSuppressedTabId = -1;
    m_pendingAutoPipTabId = -1;
    m_broughtForwardTabId = -1;
    m_onScreenPlayedTabId = -1;
    m_lastVisibleOrder.clear();

    m_tabManager = manager;
    m_lastWorkspaceId = currentWorkspaceId();
    connectTabManagerSignals();
    if (m_tabManager) {
        m_previousActiveTabId = m_tabManager->activeTabId();
        if (m_previousActiveTabId >= 0 && !m_lastWorkspaceId.isEmpty()) {
            if (auto const* activeTab = m_tabManager->tabById(m_previousActiveTabId); activeTab && activeTab->isEssential)
                m_lastEssentialActiveSpace.insert(m_previousActiveTabId, m_lastWorkspaceId);
        }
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
    // RAV-192: Mini Ravel borrows the tab's own view, so Picture-in-Picture gives it back first.
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::miniRavelHostingStarting, this, [this](int tabId) {
        if (m_pipActive && m_pipTabId == tabId)
            exitPip(false);
    }));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabWebViewAttached, this, &MediaController::attachToWebView));
    m_tabManagerConns.append(connect(m_tabManager, &QAbstractItemModel::dataChanged, this, &MediaController::handleTabDataChanged));
    // A tab that freezes leaves the poll at once; one that thaws while playing rejoins it.
    // Flushing recomputePrimaryMedia keeps cumulative audible play time accurate across sleep/wake.
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::tabLifecycleStateChanged, this, [this](int tabId, QString const&) {
        if (m_tabStates.contains(tabId)) {
            recomputePrimaryMedia();
            updatePollTimer();
        }
    }));
    // RAV-62: a Space switch changes what the stack shows (and may pause media under "Pauses");
    // a renamed, recoloured, Sandboxed or deleted Space changes chips, dots and MPRIS.
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::activeWorkspaceChanged, this, &MediaController::handleWorkspaceSwitched));
    m_tabManagerConns.append(connect(m_tabManager, &TabManager::workspacesChanged, this, [this]() {
        if (!m_tabStates.isEmpty())
            recomputePrimaryMedia();
    }));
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
        auto& st = m_tabStates[tabId];
        st.isMuted = safeView->isMuted();
        if (st.isMuted) {
            st.autoPipEligible = false;
            cancelPendingAutoPip(tabId);
        }
        recomputePrimaryMedia();
        if (m_pipActive && m_pipTabId == tabId)
            emit pipStateChanged();
    }));

    conns.append(connect(view, &RavelWebViewItem::navigationStarted, this, [this, tabId]() {
        cancelPendingAutoPip(tabId);
        // RAV-30 / RAV-62: a tab woken by reloading it (either via Play or by clicking the
        // unloaded tab) navigates to its own page; keep its media session until loadFinished
        // confirms whether it stayed on the same page.
        if (auto it = m_tabStates.constFind(tabId);
            it != m_tabStates.constEnd() && ((it->wakePending && it->wakeReloads) || it->unloadedForResume)) {
            return;
        }
        if (m_pipActive && m_pipTabId == tabId)
            exitPip(false);
        removeTabState(tabId);
    }));

    conns.append(connect(view, &RavelWebViewItem::loadFinished, this, [this, tabId](QString const& loadedUrl) {
        handleTabLoadFinished(tabId, loadedUrl);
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
    if (m_debugPoll)
        std::cerr << "ravel-shell: media audible tab=" << tabId << " audible=" << (audible ? 1 : 0) << '\n';

    if (audible) {
        auto& st = m_tabStates[tabId];
        st.tabId = tabId;
        if (st.sessionUrl.isEmpty()) {
            if (auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr; tab && !tab->url.isEmpty())
                st.sessionUrl = tab->url;
        }
        st.unloadedForResume = false;
        bool const edge = !st.isAudible;
        bool const wasPlaying = st.isPlaying || st.isAudible || st.wakePending;
        st.isAudible = true;
        st.isPlaying = true;
        st.isMuted = muted;
        notePlayStart(st, wasPlaying);
        recordEssentialPlaySpace(st, wasPlaying);
        keepPolling(st);
        if (edge)
            markPlayStarted(st);
        st.pendingLeftPausedCheck = false;
        st.leftCheckMinProbeSeq = 0;
        st.ignorePlayingProbeBeforeSeq = 0;
        st.ended = false;
        st.endedAtMs = -1;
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
        // Poll a little longer so the mini player sees the pause (or the next track) settle.
        keepPolling(m_tabStates[tabId]);
        if (!m_tabStates[tabId].injectedForTesting)
            probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/true);
        recomputePrimaryMedia();
        updatePollTimer();
    }
}

void MediaController::handleTabDataChanged(QModelIndex const& topLeft, QModelIndex const& bottomRight, QList<int> const& roles)
{
    if (!m_tabManager || !topLeft.isValid() || !bottomRight.isValid())
        return;

    if (roles.isEmpty() || roles.contains(TabManager::IsEssentialRole)) {
        QString const cur = currentWorkspaceId();
        int const activeId = m_tabManager->activeTabId();
        for (int row = topLeft.row(); row <= bottomRight.row(); ++row) {
            auto const* tab = m_tabManager->tabAt(row);
            if (!tab)
                continue;
            if (tab->isEssential) {
                if (activeId == tab->id && !cur.isEmpty())
                    m_lastEssentialActiveSpace.insert(tab->id, cur);
                if (auto it = m_tabStates.find(tab->id); it != m_tabStates.end() && it->startedWorkspaceId.isEmpty()) {
                    if (!tab->workspaceId.isEmpty())
                        it->startedWorkspaceId = tab->workspaceId;
                    else if (activeId == tab->id && !cur.isEmpty())
                        it->startedWorkspaceId = cur;
                }
            } else {
                m_lastEssentialActiveSpace.remove(tab->id);
                if (auto it = m_tabStates.find(tab->id); it != m_tabStates.end())
                    it->startedWorkspaceId.clear();
            }
        }
    }

    bool const relevant = roles.isEmpty()
        || roles.contains(TabManager::IsAudibleRole)
        || roles.contains(TabManager::IsMutedRole)
        || roles.contains(TabManager::IsLoadedRole)
        || roles.contains(TabManager::TitleRole)
        || roles.contains(TabManager::UrlRole)
        || roles.contains(TabManager::FaviconSourceRole);
    if (!relevant) {
        // RAV-30: a tab froze or thawed: the player's "asleep" line follows. Nothing else changes.
        // RAV-62: a tab moved to another Space, became an Essential, was taken over by an assistant
        // or its Space was made Sandboxed: its card, chip, dot colour and MPRIS follow at once.
        if (roles.contains(TabManager::LifecycleStateRole) || roles.contains(TabManager::WorkspaceIdRole)
            || roles.contains(TabManager::IsEssentialRole) || roles.contains(TabManager::AgentActiveRole)
            || roles.contains(TabManager::AgentOpenedRole) || roles.contains(TabManager::WorkspaceSandboxedRole)) {
            for (int row = topLeft.row(); row <= bottomRight.row(); ++row) {
                if (auto const* tab = m_tabManager->tabAt(row); tab && m_tabStates.contains(tab->id)) {
                    recomputePrimaryMedia();
                    break;
                }
            }
        }
        return;
    }

    bool changed = false;
    for (int row = topLeft.row(); row <= bottomRight.row(); ++row) {
        auto const* tab = m_tabManager->tabAt(row);
        if (!tab)
            continue;
        if (!tab->isLoaded) {
            if (m_pipActive && m_pipTabId == tab->id)
                exitPip(false);
            if (keepWhileUnloaded(tab->id)) {
                // RAV-30: unloaded with a media resume point: Play reloads it where it is.
                keepUnloadedState(tab->id);
                changed = true;
            } else if (m_tabStates.contains(tab->id)) {
                bool const kept = keepsTabAwake(tab->id);
                m_tabStates.remove(tab->id);
                if (kept)
                    emit keepAwakeChanged();
                changed = true;
            }
            continue;
        }
        if ((roles.isEmpty() || roles.contains(TabManager::UrlRole)) && m_tabStates.contains(tab->id)) {
            auto it = m_tabStates.find(tab->id);
            if (it->sessionUrl.isEmpty() && !tab->url.isEmpty()) {
                it->sessionUrl = tab->url;
            } else if (!(it->wakePending && it->wakeReloads)
                && !it->unloadedForResume
                && !it->sessionUrl.isEmpty()
                && !isSameMediaPage(it->sessionUrl, tab->url)) {
                if (it->isPlaying || it->isAudible || tab->isAudible || endGraceActive(*it, nowMs())) {
                    // Media kept playing across an in-page address change (playlist, next track,
                    // SPA browsing): same listening session; follow the new address, keep PiP and card.
                    it->sessionUrl = tab->url;
                } else {
                    if (m_pipActive && m_pipTabId == tab->id)
                        exitPip(false);
                    removeTabState(tab->id);
                    changed = true;
                }
            }
        }
        bool const audibleRole = roles.isEmpty() || roles.contains(TabManager::IsAudibleRole);
        bool const mutedRole = roles.isEmpty() || roles.contains(TabManager::IsMutedRole);
        if (audibleRole) {
            if (tab->isAudible) {
                auto& st = m_tabStates[tab->id];
                st.tabId = tab->id;
                if (st.sessionUrl.isEmpty() && !tab->url.isEmpty())
                    st.sessionUrl = tab->url;
                st.unloadedForResume = false;
                if (!st.isAudible) {
                    bool const wasPlaying = st.isPlaying || st.wakePending;
                    st.isAudible = true;
                    st.isPlaying = true;
                    notePlayStart(st, wasPlaying);
                    recordEssentialPlaySpace(st, wasPlaying);
                    keepPolling(st);
                    markPlayStarted(st);
                    st.pendingLeftPausedCheck = false;
                    st.leftCheckMinProbeSeq = 0;
                    st.ignorePlayingProbeBeforeSeq = 0;
                    st.ended = false;
                    st.endedAtMs = -1;
                    if (!st.injectedForTesting) {
                        m_pollTimer.stop();
                        probeTab(tab->id, /*openPipIfVideoFound=*/false, /*urgent=*/true);
                    }
                }
                st.isMuted = tab->isMuted;
                if (st.isMuted) {
                    st.autoPipEligible = false;
                    cancelPendingAutoPip(tab->id);
                }
                changed = true;
            } else if (m_tabStates.contains(tab->id)) {
                auto& st = m_tabStates[tab->id];
                bool const wasAudible = st.isAudible;
                if (wasAudible)
                    keepPolling(st);
                st.isAudible = false;
                st.isMuted = tab->isMuted;
                if (st.isMuted) {
                    st.autoPipEligible = false;
                    cancelPendingAutoPip(tab->id);
                }
                if (wasAudible && !st.injectedForTesting)
                    probeTab(tab->id, /*openPipIfVideoFound=*/false, /*urgent=*/true);
                changed = true;
            }
        } else if (mutedRole && m_tabStates.contains(tab->id)) {
            auto& st = m_tabStates[tab->id];
            st.isMuted = tab->isMuted;
            if (st.isMuted) {
                st.autoPipEligible = false;
                cancelPendingAutoPip(tab->id);
            }
            changed = true;
        } else if (m_tabStates.contains(tab->id)) {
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
    if (onlyForTabId < 0 || m_pendingAutoPipTabId == onlyForTabId) {
        m_pendingAutoPipTabId = -1;
        m_pendingAutoPipMinSeq = 0;
        m_pendingAutoPipRequireFreshProbe = false;
    }
}

void MediaController::requestDeferredAutoPipProbe(int tabId, bool requireFreshProbe)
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
    m_pendingAutoPipMinSeq = m_nextProbeSeq;
    m_pendingAutoPipRequireFreshProbe = requireFreshProbe;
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

    if (newId >= 0) {
        if (auto const* newTab = m_tabManager->tabById(newId); newTab && newTab->isEssential) {
            QString const cur = currentWorkspaceId();
            if (!cur.isEmpty()) {
                m_lastEssentialActiveSpace.insert(newId, cur);
                if (auto it = m_tabStates.find(newId); it != m_tabStates.end()) {
                    if (it->isPlaying || it->isAudible || it->wakePending)
                        it->startedWorkspaceId = cur;
                }
            }
        }
    }

    // RAV-62 Q1: track whether a tab was left paused (for media.left_paused = "hide").
    bool needLeftConfirmProbe = false;
    if (oldId >= 0) {
        if (auto it = m_tabStates.find(oldId); it != m_tabStates.end()) {
            bool const oldPlaying = it->isPlaying || it->isAudible || it->wakePending;
            bool const oldInPip = m_pipActive && m_pipTabId == oldId;
            if (!oldPlaying && !oldInPip && !it->pausedBySpaceSwitch) {
                it->leftPaused = true;
                it->leftWhilePlaying = false;
                it->pendingLeftPausedCheck = false;
                it->leftCheckMinProbeSeq = 0;
                it->ignorePlayingProbeBeforeSeq = std::max(it->ignorePlayingProbeBeforeSeq, m_nextProbeSeq);
            } else if (oldPlaying) {
                it->leftPaused = false;
                it->leftWhilePlaying = false;
                if (!oldInPip && !it->pausedBySpaceSwitch) {
                    bool const trackLeaveCandidate = it->qualified
                        || (!it->isMuted && it->volume > 0.01 && (it->isAudible || it->hadAudiblePlayback));
                    if (trackLeaveCandidate) {
                        it->pendingLeftPausedCheck = true;
                        it->leftWhilePlaying = true;
                        it->leftCheckMinProbeSeq = m_nextProbeSeq;
                        needLeftConfirmProbe = !it->injectedForTesting;
                    }
                }
            }
        }
    }
    if (newId >= 0) {
        if (auto it = m_tabStates.find(newId); it != m_tabStates.end()) {
            it->leftPaused = false;
            it->leftWhilePlaying = false;
            it->pipClosedUnderOnScreenTabId = -1;
            it->pausedBySpaceSwitch = false;
            it->pendingLeftPausedCheck = false;
            it->leftCheckMinProbeSeq = 0;
            it->ignorePlayingProbeBeforeSeq = 0;
        }
    }

    // RAV-62: Hide while you're watching it follows the tab on screen.
    if (!m_tabStates.isEmpty())
        recomputePrimaryMedia();

    // Coming back to a tab with media: poll it for a while, so play/pause done in the page
    // itself (muted, or before the engine reports audio) shows in the mini player.
    if (newId >= 0 && m_tabStates.contains(newId)) {
        keepPolling(newId);
        updatePollTimer();
    }
    // RAV-30: "Tap to resume" says something else on the tab itself (click in the page).
    {
        auto const tapOn = [this](int id) {
            auto it = m_tabStates.constFind(id);
            return it != m_tabStates.constEnd() && it->needsTap;
        };
        if (tapOn(oldId) || tapOn(newId))
            recomputePrimaryMedia();
    }

    // Cancel any earlier deferred Auto-PiP probe (especially if the user switched BACK to it!).
    cancelPendingAutoPip();

    // Switching back to the suppressed tab re-arms Auto-PiP for future switches.
    if (newId >= 0 && newId == m_autoPipSuppressedTabId)
        m_autoPipSuppressedTabId = -1;

    auto fireLeftConfirmProbeIfNeeded = [&]() {
        if (!needLeftConfirmProbe || oldId < 0)
            return;
        if (m_pendingAutoPipTabId == oldId || (m_pipActive && m_pipTabId == oldId))
            return;
        probeTab(oldId, /*openPipIfVideoFound=*/false, /*urgent=*/true);
    };

    // Switching back to an Auto-PiP tab closes PiP and restores the video into the canvas.
    // PiP opened manually by the user (shortcut, button, menu) stays open when returning.
    if (m_pipActive && newId >= 0 && newId == m_pipTabId) {
        if (m_pipOpenedByAuto)
            exitPip(false);
        fireLeftConfirmProbeIfNeeded();
        return;
    }

    // Auto-PiP: if enabled, no PiP is already open, and the tab we just left has an actively
    // playing, audible, Auto-PiP-eligible video (not muted or in Split View with the new tab),
    // verify the live state before popping out so a just-paused video never triggers Auto-PiP.
    if (autoPipEnabled()
        && !m_pipActive
        && oldId >= 0
        && oldId != m_autoPipSuppressedTabId
        && !tabsShareSplitGroup(oldId, newId)) {
        auto const* oldTab = m_tabManager->tabById(oldId);
        bool const tabMuted = oldTab
            && (oldTab->isMuted || (oldTab->webView && oldTab->webView->isMuted()));
        // RAV-42 §1.4 G6: Never trigger Auto-PiP for agent-opened or agent-active tabs.
        // Nor for a tab that moved into Mini Ravel: its video is already in a window of its own.
        if (oldTab && oldTab->isLoaded && !oldTab->inMiniRavel && !oldTab->agentOpened && !oldTab->agentActive && !tabMuted) {
            auto it = m_tabStates.constFind(oldId);
            if (it != m_tabStates.constEnd()
                && it->autoPipEligible
                && it->hasVideo
                && it->isPlaying
                && !it->isMuted
                && it->volume > 0.01) {
                bool const canLiveProbe = static_cast<bool>(m_probeTransportForTesting)
                    || (oldTab->webView && oldTab->webView->hasLivePageView());
                bool const useInjectedFastPath = it->injectedForTesting
                    && !static_cast<bool>(m_probeTransportForTesting);
                if (canLiveProbe && !useInjectedFastPath) {
                    requestDeferredAutoPipProbe(oldId, /*requireFreshProbe=*/true);
                    return;
                }
                enterPipInternal(oldId, /*openedByAuto=*/true);
                return;
            }

            // Deferred-confirm one-shot probe (RAV-30):
            // If the tab we just left (Essential, Pinned, or Today) is playing audio or has an
            // in-flight/unprobed media state (or is a YouTube video page whose PlayingAudio
            // indicator hasn't arrived yet) and autoPipEligible isn't confirmed yet, run/attach an
            // immediate one-shot probe and open Auto-PiP as soon as it confirms eligibility.
            bool const tabAudibleNow = oldTab->isAudible
                || (oldTab->webView && oldTab->webView->isAudible());
            bool const audioPlaying = tabAudibleNow
                || (it != m_tabStates.constEnd() && (it->isAudible || it->isPlaying || it->probeInFlight));
            bool const youtubeVideoCandidate = !youtubeVideoIdForUrl(oldTab->url).isEmpty();
            bool const alreadyInjectedIneligible = (it != m_tabStates.constEnd()
                && it->injectedForTesting && !it->autoPipEligible);
            bool const alreadyMutedState = !tabAudibleNow
                && (it != m_tabStates.constEnd() && it->hasMediaElement && (it->isMuted || it->volume <= 0.01));
            if ((audioPlaying || youtubeVideoCandidate) && !alreadyInjectedIneligible && !alreadyMutedState) {
                requestDeferredAutoPipProbe(oldId, /*requireFreshProbe=*/false);
            }
        }
    }
    fireLeftConfirmProbeIfNeeded();
}

void MediaController::handleTabClosed(int tabId)
{
    cancelPendingAutoPip(tabId);
    m_lastEssentialActiveSpace.remove(tabId);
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
    if (keepWhileUnloaded(tabId)) {
        keepUnloadedState(tabId);
        recomputePrimaryMedia();
        updatePollTimer();
        updateWakeTimer();
        return;
    }
    removeTabState(tabId);
}

void MediaController::removeTabState(int tabId)
{
    if (m_broughtForwardTabId == tabId)
        m_broughtForwardTabId = -1;
    if (m_onScreenPlayedTabId == tabId)
        m_onScreenPlayedTabId = -1;
    bool const kept = keepsTabAwake(tabId);
    if (m_tabStates.remove(tabId) > 0) {
        if (kept)
            emit keepAwakeChanged();
        recomputePrimaryMedia();
        updatePollTimer();
        updateWakeTimer();
    }
}

qint64 MediaController::nowMs() const
{
    return m_clock.elapsed() + m_clockOffsetForTesting;
}

void MediaController::keepPolling(TabMediaState& st)
{
    st.pollUntilMs = std::max(st.pollUntilMs, nowMs() + kRecentMediaPollWindowMs);
}

void MediaController::keepPolling(int tabId)
{
    auto it = m_tabStates.find(tabId);
    if (it != m_tabStates.end())
        keepPolling(it.value());
}

bool MediaController::isPollable(int tabId, TabMediaState const& st, qint64 now, bool* playingOut) const
{
    if (playingOut)
        *playingOut = false;
    if (st.injectedForTesting || !m_tabManager)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->isLoaded)
        return false;
    // Never wake a frozen renderer (RAV-7/RAV-48): it thaws on activation, which re-arms the poll.
    if (tab->lifecycleState == LifecycleState::Frozen || tab->lifecycleState == LifecycleState::Discarded)
        return false;
    if (!m_pollTreatsTabsAsLiveForTesting && (!tab->webView || !tab->webView->hasLivePageView()))
        return false;
    if (st.isPlaying || st.isAudible) {
        if (playingOut)
            *playingOut = true;
        return true;
    }
    // PiP shows the position and play state; keep it current even while paused.
    if (m_pipActive && m_pipTabId == tabId)
        return true;
    // Paused: only for a short while after it last played, changed state or was controlled.
    return st.pollUntilMs > now;
}

QVector<int> MediaController::pollTargetsForTesting() const
{
    QVector<int> out;
    qint64 const now = nowMs();
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        if (isPollable(it.key(), it.value(), now))
            out.append(it.key());
    }
    std::sort(out.begin(), out.end());
    return out;
}

void MediaController::updatePollTimer()
{
    bool anyPollable = false;
    bool anyPlaying = false;
    qint64 const now = nowMs();
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        bool playing = false;
        if (!isPollable(it.key(), it.value(), now, &playing))
            continue;
        anyPollable = true;
        if (playing)
            anyPlaying = true;
    }

    if (!anyPollable) {
        m_pollTimer.stop();
        return;
    }

    int const desiredInterval = anyPlaying ? kPlayingPollIntervalMs : kSettlingPollIntervalMs;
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
    qint64 const now = nowMs();
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        if (it.value().probeInFlight)
            continue;
        if (!isPollable(it.key(), it.value(), now))
            continue;
        toProbe.append(it.key());
    }

    for (int tid : toProbe) {
        ++m_pollProbeCount;
        if (m_debugPoll)
            std::cerr << "ravel-shell: media poll probe tab=" << tid << '\n';
        probeTab(tid, false);
    }

    // Stops the timer once every paused tab's window has run out.
    updatePollTimer();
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
    if (st.sessionUrl.isEmpty() && !tab->url.isEmpty())
        st.sessionUrl = tab->url;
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

    bool const activePipTab = (m_pipActive && m_pipTabId == tabId);
    bool const allowMutedVideo = activePipTab || st.hadAudibleVideo;
    bool const allowMutedAudio = st.hadAudibleAudio || (tab->isMuted && st.hasMediaElement);
    tab->webView->evaluateJavaScript(
        build_media_probe_script(
            seq,
            allowMutedVideo,
            allowMutedAudio,
            /*manualPipProbe=*/openPipIfVideoFound,
            activePipTab),
        std::move(onResult));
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

    // RAV-30: how the page answered our last play request ({seq, state}, set by the play command
    // or by smart resume's restore). A refusal means it wants a click: "Tap to resume".
    QString playResultState;
    if (QJsonObject const pr = obj.value(QStringLiteral("playResult")).toObject(); !pr.isEmpty()) {
        quint64 const prSeq = static_cast<quint64>(pr.value(QStringLiteral("seq")).toDouble(0));
        if (it->playSeq != 0 && prSeq == it->playSeq)
            playResultState = pr.value(QStringLiteral("state")).toString();
    }

    bool const found = obj.value(QStringLiteral("found")).toBool(false);
    if (!found && it->wakePending) {
        // The woken page is still loading or its player hasn't added the element yet.
        if (playResultState == QStringLiteral("refused") && !it->needsTap)
            failWake(*it, /*refused=*/true);
        else if (playResultState == QStringLiteral("no-media") && !(it->wakeReloads && !it->wakeFallbackSent))
            failWake(*it, /*refused=*/false); // nothing to play: say so now, not after the timeout
        if (needReprobe)
            probeTab(tabId, openPipIfVideoFound, false);
        recomputePrimaryMedia();
        updatePollTimer();
        return;
    }
    if (!found) {
        if (needReprobe) {
            probeTab(tabId, openPipIfVideoFound, false);
            return;
        }
        cancelPendingAutoPip(tabId);
        bool const rejectedVideoOnly = obj.value(QStringLiteral("rejectedVideoOnly")).toBool(false);
        it->hasVideo = false;
        it->autoPipEligible = false;
        it->hadAudibleVideo = false;
        if (!it->isAudible) {
            if (m_pipActive && m_pipTabId == tabId)
                exitPip(false);
            if (rejectedVideoOnly)
                it->suppressedAdOnly = true;
            m_tabStates.erase(it);
        } else {
            // Engine-audible tabs (including web audio/podcast players backed by hidden/0x0,
            // tiny, or short <video> elements) stay visible in Mini Media Player & MPRIS while
            // still refusing Auto-PiP (hasVideo=false, autoPipEligible=false).
            it->hasMediaElement = false;
            it->suppressedAdOnly = false;
        }
        recomputePrimaryMedia();
        updatePollTimer();
        return;
    }

    bool const wasPlaying = it->isPlaying;
    bool const wasPlayingAny = it->isPlaying || it->isAudible || it->wakePending;
    bool const ended = obj.value(QStringLiteral("ended")).toBool(false);
    bool const userPausedProbe = obj.value(QStringLiteral("userPaused")).toBool(false);
    bool const probeIsPlaying = obj.value(QStringLiteral("isPlaying")).toBool(false);
    if (probeIsPlaying && it->ignorePlayingProbeBeforeSeq > 0 && probeSeq < it->ignorePlayingProbeBeforeSeq) {
        if (needReprobe)
            probeTab(tabId, openPipIfVideoFound, false);
        else if (m_pendingAutoPipTabId == tabId)
            cancelPendingAutoPip(tabId);
        return;
    }
    if (probeIsPlaying && probeSeq >= it->ignorePlayingProbeBeforeSeq)
        it->ignorePlayingProbeBeforeSeq = 0;
    it->hasMediaElement = true;
    it->suppressedAdOnly = false;
    it->isPlaying = probeIsPlaying;
    if (it->isPlaying) {
        it->unloadedForResume = false;
        if (it->wakePending || it->needsTap)
            finishWake(*it, /*playing=*/true);
    } else if (playResultState == QStringLiteral("refused")) {
        // Shown once: later probes see the same refusal until the next Play.
        if (!it->needsTap)
            failWake(*it, /*refused=*/true);
    } else if (it->wakePending && playResultState == QStringLiteral("no-media") && !(it->wakeReloads && !it->wakeFallbackSent)) {
        failWake(*it, /*refused=*/false);
    } else if (it->wakePending) {
        // Still starting: keep showing it as playing until it plays, is refused or times out.
        it->isPlaying = true;
    } else if (it->wokenForPlayback) {
        // Paused again (in the page, PiP or the mini player): normal sleep rules apply.
        it->wokenForPlayback = false;
        emit keepAwakeChanged();
    }
    if (userPausedProbe && !ended && !it->isPlaying && (it->hadAudiblePlayback || wasPlayingAny)) {
        it->userPaused = true;
        it->qualified = true;
    }
    bool const isActiveTab = m_tabManager && m_tabManager->activeTabId() == tabId;
    bool const inPip = m_pipActive && m_pipTabId == tabId;
    if (it->pendingLeftPausedCheck && probeSeq >= it->leftCheckMinProbeSeq) {
        it->pendingLeftPausedCheck = false;
        it->leftCheckMinProbeSeq = 0;
        if (!it->isPlaying && !it->wakePending && !isActiveTab && !inPip && !it->pausedBySpaceSwitch) {
            it->leftPaused = true;
            it->leftWhilePlaying = false;
            it->ignorePlayingProbeBeforeSeq = std::max(it->ignorePlayingProbeBeforeSeq, m_nextProbeSeq);
        }
    // Only a late user pause on a tab left while playing hides the card (so closing PiP
    // or pausing from a sidebar card keeps its card across later poll probes). A late pause
    // without userPaused (e.g. a page pausing itself when hidden or >1.5 s after input)
    // intentionally stays shown because the user did not pause it.
    } else if (it->leftWhilePlaying && !it->isPlaying && !it->wakePending && !isActiveTab
        && !inPip && !it->pausedBySpaceSwitch && userPausedProbe && !ended
        && (it->hadAudiblePlayback || wasPlayingAny)) {
        it->leftPaused = true;
        it->leftWhilePlaying = false;
        it->ignorePlayingProbeBeforeSeq = std::max(it->ignorePlayingProbeBeforeSeq, m_nextProbeSeq);
    }
    bool const jsMuted = obj.value(QStringLiteral("isMuted")).toBool(false);
    auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    bool const tabMuted = tab && (tab->isMuted || (tab->webView && tab->webView->isMuted()));
    it->isMuted = jsMuted || tabMuted;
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

    bool const elementAudible = !jsMuted && it->volume > 0.01;
    if (it->hasVideo) {
        if (elementAudible && it->isPlaying)
            it->hadAudibleVideo = true;
        else if (!it->isPlaying && !tabMuted)
            it->hadAudibleVideo = false;
    } else {
        it->hadAudibleVideo = false;
        if (elementAudible && it->isPlaying)
            it->hadAudibleAudio = true;
        else if (!it->isPlaying && !tabMuted)
            it->hadAudibleAudio = false;
    }

    bool const hasExplicitAutoPipFlag = obj.contains(QStringLiteral("autoPipEligible"));
    bool const inferredAutoPipEligible = it->hasVideo
        && it->isPlaying
        && (it->isLiveStream || it->durationSec <= 0.0 || it->durationSec >= 15.0)
        && ((it->videoWidth == 0 && it->videoHeight == 0) || (it->videoWidth >= 240 && it->videoHeight >= 140));
    bool const jsAutoPipEligible = hasExplicitAutoPipFlag
        ? obj.value(QStringLiteral("autoPipEligible")).toBool(false)
        : inferredAutoPipEligible;
    it->autoPipEligible = jsAutoPipEligible
        && it->hasVideo
        && it->isPlaying
        && !it->isMuted
        && !tabMuted
        && it->volume > 0.01;

    if (it->isPlaying) {
        keepPolling(*it);
        if (!wasPlaying) {
            notePlayStart(*it, wasPlayingAny);
            markPlayStarted(*it);
        } else if (it->lastActiveStamp == 0) {
            it->lastActiveStamp = ++m_monotonicStamp;
        }
        recordEssentialPlaySpace(*it, wasPlayingAny);
        it->ended = false;
        it->endedAtMs = -1;
    } else {
        if (it->lastActiveStamp == 0)
            it->lastActiveStamp = ++m_monotonicStamp;
        if (ended) {
            if (!it->ended) {
                it->ended = true;
                it->endedAtMs = nowMs();
            }
        } else {
            it->ended = false;
            it->endedAtMs = -1;
        }
    }

    bool const confirmedHasVideo = it->hasVideo;
    bool const confirmedPlaying = it->isPlaying;
    bool const confirmedAutoPipEligible = it->autoPipEligible;

    recomputePrimaryMedia();
    updatePollTimer();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();

    // Deferred Auto-PiP confirm on first switch away (RAV-30):
    // Verify tab is STILL away, loaded, not muted, not suppressed, not split-visible, and Auto-PiP is enabled.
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
            && !tab->agentActive
            && !tabMuted;

        bool const freshEnough = !m_pendingAutoPipRequireFreshProbe || (probeSeq >= m_pendingAutoPipMinSeq);
        if (stillEligible && freshEnough && confirmedAutoPipEligible && confirmedHasVideo && confirmedPlaying) {
            cancelPendingAutoPip();
            enterPipInternal(tabId, /*openedByAuto=*/true);
            return;
        }
        if (needReprobe && stillEligible) {
            // Keep m_pendingAutoPipTabId armed for the single urgent follow-up probe.
            probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/false);
            return;
        }
        cancelPendingAutoPip();
    }

    if (needReprobe) {
        probeTab(tabId, openPipIfVideoFound, false);
        return;
    }

    if (openPipIfVideoFound && confirmedHasVideo && !m_pipActive)
        enterPipInternal(tabId, /*openedByAuto=*/false);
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

bool MediaController::isSameMediaPage(QString const& urlA, QString const& urlB)
{
    QString const a = urlA.trimmed();
    QString const b = urlB.trimmed();
    if (a == b)
        return true;
    if (a.isEmpty() || b.isEmpty())
        return false;

    QString const ytA = youtubeVideoIdForUrl(a);
    QString const ytB = youtubeVideoIdForUrl(b);
    if (!ytA.isEmpty() || !ytB.isEmpty())
        return !ytA.isEmpty() && ytA == ytB;

    auto normalize = [](QString const& raw) -> QString {
        QUrl u(raw);
        if (!u.isValid())
            return raw;
        u.setFragment(QString());
        if (u.hasQuery()) {
            QUrlQuery q(u);
            q.removeAllQueryItems(QStringLiteral("t"));
            q.removeAllQueryItems(QStringLiteral("start"));
            u.setQuery(q);
        }
        QString path = u.path();
        if (path.size() > 1 && path.endsWith(QLatin1Char('/')))
            path.chop(1);
        u.setPath(path);
        return u.toString(QUrl::FullyEncoded);
    };
    return normalize(a) == normalize(b);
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

quint64 MediaController::newPlaySeq()
{
    // RAV-30: a fresh random number per play request (53 bits, exact in JavaScript), so a page
    // can't tell how many requests went to other tabs or guess the next one.
    quint64 seq = 0;
    while (seq == 0)
        seq = QRandomGenerator::global()->generate64() & ((quint64 { 1 } << 53) - 1);
    return seq;
}

bool MediaController::isPrivateMediaTab(int tabId) const
{
    if (!m_tabManager || tabId < 0)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return false;
    return tab->agentOpened || tab->agentActive
        || m_tabManager->isAutomationWorkspace(tab->workspaceId)
        || m_tabManager->isTabInSandboxedSpace(tabId)
        || (tab->webView && tab->webView->privateSession());
}

// ---- RAV-62: media items across Spaces ----

QString MediaController::currentWorkspaceId() const
{
    return m_tabManager ? m_tabManager->currentWorkspaceId() : QString();
}

bool MediaController::isValidEssentialFunnelSpace(QString const& workspaceId) const
{
    if (!m_tabManager || workspaceId.isEmpty())
        return false;
    if (!m_tabManager->workspaceById(workspaceId))
        return false;
    return !m_tabManager->isWorkspaceSandboxed(workspaceId)
        && !m_tabManager->isAutomationWorkspace(workspaceId);
}

QString MediaController::resolvedMediaWorkspaceId(TabMediaState const& st) const
{
    if (!m_tabManager)
        return {};
    auto const* tab = m_tabManager->tabById(st.tabId);
    if (!tab)
        return {};
    if (!tab->isEssential)
        return tab->workspaceId;
    return isValidEssentialFunnelSpace(st.startedWorkspaceId) ? st.startedWorkspaceId : QString();
}

void MediaController::recordEssentialPlaySpace(TabMediaState& st, bool wasPlaying)
{
    if (!m_tabManager)
        return;
    auto const* tab = m_tabManager->tabById(st.tabId);
    if (!tab || !tab->isEssential)
        return;
    QString const cur = currentWorkspaceId();
    if (m_tabManager->activeTabId() == st.tabId) {
        if ((!wasPlaying || st.startedWorkspaceId.isEmpty()) && !cur.isEmpty())
            st.startedWorkspaceId = cur;
        return;
    }
    if (!st.startedWorkspaceId.isEmpty())
        return;
    if (auto it = m_lastEssentialActiveSpace.constFind(st.tabId);
        it != m_lastEssentialActiveSpace.constEnd() && !it.value().isEmpty()) {
        st.startedWorkspaceId = it.value();
    } else if (!cur.isEmpty()) {
        st.startedWorkspaceId = cur;
    }
}

void MediaController::markPlayStarted(TabMediaState& st)
{
    // A dismissed item comes back when it starts playing again, but not from its own late
    // "still playing" reports right after × paused it.
    if (st.dismissed && (!st.dismissedWhilePlaying || nowMs() - st.dismissedAtMs >= kDismissSettleMs)) {
        st.dismissed = false;
        st.dismissedWhilePlaying = false;
    }
    st.leftPaused = false;
}

bool MediaController::isValidMediaState(TabMediaState const& st) const
{
    if (m_tabManager) {
        auto const* tab = m_tabManager->tabById(st.tabId);
        // Assistant tabs and the Automation Space are never listed (§5.1).
        if (!tab || tab->agentOpened || tab->agentActive)
            return false;
        if (!tab->isEssential && m_tabManager->isAutomationWorkspace(tab->workspaceId))
            return false;
        // RAV-30: an unloaded tab stays in the player only with a media resume point (Play reloads
        // it there); without one there is nothing Play could bring back.
        if (!tab->isLoaded && !st.wakePending && m_tabManager->tabResumeMediaSeconds(st.tabId) < 0.0)
            return false;
    }
    if (!st.hasMediaElement && !st.isAudible && !st.injectedForTesting)
        return false;
    if (st.suppressedAdOnly && !st.isAudible && !st.hasMediaElement && !st.injectedForTesting)
        return false;
    return true;
}

bool MediaController::isAudiblePlaying(TabMediaState const& st) const
{
    if (st.wakePending || tabSleep(st.tabId) != TabSleep::Awake)
        return false;
    return (st.isPlaying || st.isAudible) && !st.isMuted && st.volume > 0.01;
}

bool MediaController::isQualifiedForPlayer(TabMediaState const& st) const
{
    if (m_pipActive && m_pipTabId == st.tabId)
        return true;
    return st.qualified;
}

bool MediaController::isActiveTabPlayingOnScreen(qint64 /*now*/) const
{
    if (!m_tabManager || m_onScreenPlayedTabId < 0)
        return false;
    auto* cfg = effectiveConfig();
    if (cfg && !cfg->mediaHideWhenWatching())
        return false;
    int const activeId = m_tabManager->activeTabId();
    if (activeId != m_onScreenPlayedTabId || (m_pipActive && m_pipTabId == activeId))
        return false;
    auto it = m_tabStates.constFind(activeId);
    if (it == m_tabStates.constEnd() || !isValidMediaState(it.value()))
        return false;
    TabMediaState const& activeSt = it.value();
    if (!activeSt.isLiveStream && activeSt.durationSec > 0.0
        && activeSt.durationSec < kMinOnScreenDurationSec && !activeSt.qualified) {
        return false;
    }
    return true;
}

bool MediaController::isListedItem(TabMediaState const& st) const
{
    return isValidMediaState(st) && isQualifiedForPlayer(st);
}

bool MediaController::holdActive(TabMediaState const& st, qint64 now) const
{
    return st.pausedAtMs >= 0 && now - st.pausedAtMs < kPauseHoldMs;
}

bool MediaController::playingHeld(TabMediaState const& st, qint64 now) const
{
    bool const playing = st.isPlaying || st.isAudible || st.wakePending;
    return playing || holdActive(st, now);
}

bool MediaController::endGraceActive(TabMediaState const& st, qint64 now) const
{
    return st.ended && st.endedAtMs >= 0 && now - st.endedAtMs < kEndedGraceMs;
}

bool MediaController::endedExpired(TabMediaState const& st, qint64 now) const
{
    return st.ended && st.endedAtMs >= 0 && now - st.endedAtMs >= kEndedGraceMs;
}

void MediaController::notePlayStart(TabMediaState& st, bool wasPlaying)
{
    // The newest start goes in front (§5.4). Playing again within the pause hold or end grace
    // (a seek or a track change) is the same play, so the item keeps its place and nothing reorders.
    qint64 const now = nowMs();
    if (!wasPlaying && !holdActive(st, now) && !endGraceActive(st, now))
        st.lastActiveStamp = ++m_monotonicStamp;
    else if (st.lastActiveStamp == 0)
        st.lastActiveStamp = ++m_monotonicStamp;
}

void MediaController::trackPlayEdges(qint64 now)
{
    bool playingSetChanged = false;
    QSet<int> playingIds;
    for (auto it = m_tabStates.begin(); it != m_tabStates.end(); ++it) {
        TabMediaState& st = it.value();
        // Accumulate real audible playback time only while the tab is awake and unmuted.
        bool const audibleNow = isAudiblePlaying(st);
        if (st.playingSinceMs >= 0) {
            if (now > st.playingSinceMs)
                st.playedMs += (now - st.playingSinceMs);
            st.playingSinceMs = audibleNow ? now : -1;
        } else if (audibleNow) {
            st.playingSinceMs = now;
        }
        if (audibleNow)
            st.hadAudiblePlayback = true;
        if (!st.qualified && (st.playedMs >= kMinPlayedMs || st.userPaused))
            st.qualified = true;

        bool const playing = st.isPlaying || st.isAudible || st.wakePending;
        if (playing) {
            st.lastPlayedMs = now;
            st.pausedAtMs = -1;
            st.ended = false;
            st.endedAtMs = -1;
            st.pausedBySpaceSwitch = false;
            if (!st.lastSeenPlaying) {
                st.leftPaused = false;
                st.leftWhilePlaying = false;
                st.pipClosedUnderOnScreenTabId = -1;
            }
            playingIds.insert(it.key());
        } else if (st.lastSeenPlaying) {
            st.lastPlayedMs = now;
            st.pausedAtMs = now;
            st.pausedOrderStamp = ++m_monotonicStamp;
        }
        if (st.lastPlayedMs < 0)
            st.lastPlayedMs = now; // first seen paused: Keep paused media counts from here
        if (!playing && st.pausedOrderStamp == 0)
            st.pausedOrderStamp = ++m_monotonicStamp;
        st.lastSeenPlaying = playing;
    }

    int const activeId = m_tabManager ? m_tabManager->activeTabId() : -1;
    if (m_onScreenPlayedTabId != activeId)
        m_onScreenPlayedTabId = -1;
    if (activeId >= 0 && !(m_pipActive && m_pipTabId == activeId)) {
        if (auto it = m_tabStates.constFind(activeId); it != m_tabStates.constEnd()) {
            TabMediaState const& activeSt = it.value();
            bool const shortSound = !activeSt.isLiveStream
                && activeSt.durationSec > 0.0 && activeSt.durationSec < kMinOnScreenDurationSec
                && !activeSt.qualified;
            bool const readyMeta = activeSt.hasMediaElement || activeSt.injectedForTesting
                || activeSt.playedMs >= kMinOnScreenMs;
            if (isValidMediaState(activeSt) && !shortSound && readyMeta && isAudiblePlaying(activeSt))
                m_onScreenPlayedTabId = activeId;
        }
    }

    if (playingIds != m_playingTabIds) {
        m_playingTabIds = playingIds;
        playingSetChanged = true;
    }
    if (playingSetChanged)
        emit playingTabsChanged();
}

bool MediaController::shownInCurrentSpace(TabMediaState const& st, qint64 now, bool ignoreHideAndDismiss) const
{
    auto* cfg = effectiveConfig();
    if (!ignoreHideAndDismiss && st.dismissed)
        return false;
    auto const* tab = m_tabManager ? m_tabManager->tabById(st.tabId) : nullptr;
    QString const current = currentWorkspaceId();
    bool const held = playingHeld(st, now);
    bool const inPip = m_pipActive && m_pipTabId == st.tabId;
    bool const reallyPlaying = st.isPlaying || st.isAudible || st.wakePending;
    bool const inEndGrace = endGraceActive(st, now);

    // §5.3: skipped while its tab is the tab on screen (PiP shows in the sidebar even if active).
    if (!ignoreHideAndDismiss && !inPip && tab && (!cfg || cfg->mediaHideWhenWatching())
        && m_tabManager->activeTabId() == st.tabId) {
        return false;
    }

    // RAV-62: while watching a playing video on screen (Hide while you're watching it on),
    // hide older paused cards too; anything else really playing, in PiP, or just parked from PiP
    // beside this already-playing video (S9) still shows.
    if (!ignoreHideAndDismiss && !inPip && !held && isActiveTabPlayingOnScreen(now)
        && st.pipClosedUnderOnScreenTabId != m_onScreenPlayedTabId) {
        return false;
    }

    // Rule 7: ended media goes away after kEndedGraceMs (2.5 s) unless something next starts.
    if (!ignoreHideAndDismiss && !inPip && !reallyPlaying && endedExpired(st, now))
        return false;

    // Q1: "Paused videos you switch away from: Hide them" (Arc/Ardia/Cra style).
    if (!ignoreHideAndDismiss && !inPip && !reallyPlaying && st.leftPaused
        && cfg && cfg->mediaLeftPaused() == QStringLiteral("hide")) {
        return false;
    }

    bool const here = !tab || tab->isEssential || tab->workspaceId == current;
    bool const pausedHere = !st.pausedHereSpaceId.isEmpty() && st.pausedHereSpaceId == current;
    if (!here) {
        // §5.2: never in another Space, whatever the settings: Sandboxed Spaces and private sessions.
        if (isPrivateMediaTab(st.tabId))
            return false;
        if (!inPip) {
            if (held || inEndGrace) {
                if (cfg && cfg->mediaPlayingElsewhere() == QStringLiteral("stay"))
                    return false;
            } else if (!pausedHere && !(cfg && cfg->mediaPausedElsewhere() == QStringLiteral("follow"))) {
                return false; // "left paused" (Ardia): it waits in its own Space
            }
        }
    }

    if (!held && !inEndGrace && !inPip) {
        QString const keep = cfg ? cfg->mediaKeepPaused() : QStringLiteral("dismissed");
        if (keep == QStringLiteral("off"))
            return pausedHere; // only what you just paused from the player, until you leave
        if (keep == QStringLiteral("1h") && now - st.lastPlayedMs > kKeepPausedHourMs)
            return false;
        if (keep == QStringLiteral("1d") && now - st.lastPlayedMs > kKeepPausedDayMs)
            return false;
    }
    return true;
}

QVector<int> MediaController::computeVisibleOrder(qint64 now) const
{
    QString const current = currentWorkspaceId();
    struct Candidate {
        int tabId;
        int rank;
        qint64 key; // playing: the start order; paused: when it last played
        qint64 stamp;
    };
    QVector<Candidate> list;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        TabMediaState const& st = it.value();
        if (!isListedItem(st) || !shownInCurrentSpace(st, now, false))
            continue;
        auto const* tab = m_tabManager ? m_tabManager->tabById(st.tabId) : nullptr;
        bool const here = !tab || tab->isEssential || tab->workspaceId == current;
        // The held play state: a pause shorter than the hold (a seek or a track change) never moves
        // a card; a real pause hands the front to what still plays once the hold ends.
        bool const playing = playingHeld(st, now);
        bool const pausedHere = !st.pausedHereSpaceId.isEmpty() && st.pausedHereSpaceId == current;
        bool const inPip = m_pipActive && m_pipTabId == st.tabId;
        // §5.4: brought forward, PiP playing, playing here, playing elsewhere (newest first),
        // PiP paused, paused here, paused or asleep (most recently played first).
        int rank = 6;
        if (st.tabId == m_broughtForwardTabId)
            rank = 0;
        else if (inPip && playing)
            rank = 1;
        else if (playing && here)
            rank = 2;
        else if (playing)
            rank = 3;
        else if (inPip)
            rank = 4;
        else if (here || pausedHere)
            rank = 5;
        list.append({ st.tabId, rank, playing ? st.lastActiveStamp : st.pausedOrderStamp, st.lastActiveStamp });
    }
    std::sort(list.begin(), list.end(), [](Candidate const& a, Candidate const& b) {
        if (a.rank != b.rank)
            return a.rank < b.rank;
        if (a.key != b.key)
            return a.key > b.key;
        if (a.stamp != b.stamp)
            return a.stamp > b.stamp;
        return a.tabId < b.tabId;
    });
    QVector<int> order;
    order.reserve(list.size());
    for (auto const& c : list)
        order.append(c.tabId);
    if (!m_orderFrozen)
        return order;
    // Frozen while the stack is open: cards keep their places; new ones join at the back.
    QVector<int> frozen;
    for (int id : m_lastVisibleOrder) {
        if (order.contains(id))
            frozen.append(id);
    }
    for (int id : order) {
        if (!frozen.contains(id))
            frozen.append(id);
    }
    return frozen;
}

int MediaController::computeFallbackPrimary() const
{
    // The window's most relevant item when the player doesn't show (hidden while watching,
    // dismissed, or from another Space): playing beats paused, then the most recent.
    int bestTabId = -1;
    bool bestPlaying = false;
    qint64 bestStamp = -1;
    int const activeId = m_tabManager ? m_tabManager->activeTabId() : -1;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        TabMediaState const& st = it.value();
        if (!isListedItem(st))
            continue;
        bool const playing = st.isPlaying || st.isAudible;
        bool take = false;
        if (bestTabId < 0)
            take = true;
        else if (playing && !bestPlaying)
            take = true;
        else if (playing == bestPlaying)
            take = st.lastActiveStamp > bestStamp || (st.lastActiveStamp == bestStamp && st.tabId == activeId);
        if (take) {
            bestTabId = st.tabId;
            bestPlaying = playing;
            bestStamp = st.lastActiveStamp;
        }
    }
    return bestTabId;
}

int MediaController::computeMprisTabId(qint64 now, int frontTabId) const
{
    // §8.2: the most relevant audible item across all Spaces of this window, then the most recent
    // paused one. Never private media (Sandboxed or Automation Space, private session, assistant
    // tab): its title, artist, artwork and address never reach D-Bus.
    int best = -1;
    int bestRank = 99;
    qint64 bestKey = -2;
    qint64 bestStamp = -1;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        TabMediaState const& st = it.value();
        if (!isValidMediaState(st) || isPrivateMediaTab(st.tabId))
            continue;
        bool const inPip = m_pipActive && m_pipTabId == st.tabId;
        bool const audibleNow = isAudiblePlaying(st);
        // Desktop controls expose audible media before 10 s so media keys can pause it (which qualifies it).
        if (!st.qualified && !audibleNow && !inPip)
            continue;
        bool const reallyPlaying = st.isPlaying || st.isAudible || st.wakePending;
        if ((st.dismissed || endedExpired(st, now)) && !reallyPlaying)
            continue;
        // Held like the front card once qualified, so a seek or a track change never flips the pick.
        bool const playing = st.qualified ? playingHeld(st, now) : audibleNow;
        // Playing: the front card first, then the newest start. Paused: the most recently played,
        // so a second press of the play key resumes what the first one paused.
        bool const front = st.tabId == frontTabId;
        int const rank = playing ? (front ? 0 : 1) : 2;
        qint64 const key = playing ? st.lastActiveStamp : st.lastPlayedMs;
        if (rank < bestRank || (rank == bestRank && (key > bestKey || (key == bestKey && st.lastActiveStamp > bestStamp)))) {
            best = st.tabId;
            bestRank = rank;
            bestKey = key;
            bestStamp = st.lastActiveStamp;
        }
    }
    return best;
}

MediaController::ItemState MediaController::itemStateFor(TabMediaState const& st) const
{
    if (st.needsTap)
        return ItemState::TapToResume;
    if (st.wakePending)
        return ItemState::Waking;
    TabSleep const sleep = tabSleep(st.tabId);
    if (sleep == TabSleep::Frozen || sleep == TabSleep::Unloaded)
        return ItemState::Asleep;
    return (st.isPlaying || st.isAudible) ? ItemState::Playing : ItemState::Paused;
}

MediaItemRow MediaController::rowFor(TabMediaState const& st, qint64 now) const
{
    MediaItemRow r;
    r.tabId = st.tabId;
    r.title = resolvedTitleForState(st);
    r.artist = resolvedArtistForState(st);
    r.artworkUrl = resolvedArtworkForState(st);
    r.faviconSource = resolvedFaviconForTab(st.tabId);
    r.isPlaying = st.isPlaying || st.isAudible;
    r.playingHeld = playingHeld(st, now);
    r.state = static_cast<int>(itemStateFor(st));
    r.positionSec = st.positionSec;
    r.durationSec = st.durationSec;
    r.isLiveStream = st.isLiveStream;
    r.hasVideo = st.hasVideo;
    r.isInPip = m_pipActive && m_pipTabId == st.tabId;
    r.resumeHint = resumeHintFor(st);
    if (auto const* tab = m_tabManager ? m_tabManager->tabById(st.tabId) : nullptr) {
        r.isEssential = tab->isEssential;
        QString const wsId = resolvedMediaWorkspaceId(st);
        if (!wsId.isEmpty()) {
            r.workspaceId = wsId;
            r.fromOtherSpace = wsId != currentWorkspaceId();
            if (auto const* ws = m_tabManager->workspaceById(wsId)) {
                r.spaceName = ws->name;
                r.spaceIcon = ws->icon;
            }
            r.spaceAccent = m_tabManager->workspaceAccentForId(wsId);
        }
    }
    return r;
}

void MediaController::scheduleHoldTimer(qint64 now)
{
    // The next moment a hold ends or a paused item's Keep paused media time runs out.
    auto* cfg = effectiveConfig();
    QString const keep = cfg ? cfg->mediaKeepPaused() : QStringLiteral("dismissed");
    qint64 const keepMs = keep == QStringLiteral("1h") ? kKeepPausedHourMs
        : (keep == QStringLiteral("1d") ? kKeepPausedDayMs : -1);
    qint64 next = -1;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        TabMediaState const& st = it.value();
        if (!st.qualified && st.playingSinceMs >= 0) {
            qint64 const at = now + std::max<qint64>(1, kMinPlayedMs - st.playedMs);
            next = next < 0 ? at : std::min(next, at);
        }
        if (!st.hasMediaElement && !st.injectedForTesting && m_onScreenPlayedTabId != st.tabId
            && st.playingSinceMs >= 0 && m_tabManager && m_tabManager->activeTabId() == st.tabId
            && st.playedMs < kMinOnScreenMs) {
            qint64 const at = now + std::max<qint64>(1, kMinOnScreenMs - st.playedMs);
            next = next < 0 ? at : std::min(next, at);
        }
        if (st.isPlaying || st.isAudible || st.wakePending)
            continue;
        if (holdActive(st, now)) {
            qint64 const at = st.pausedAtMs + kPauseHoldMs;
            next = next < 0 ? at : std::min(next, at);
        }
        if (endGraceActive(st, now)) {
            qint64 const at = st.endedAtMs + kEndedGraceMs;
            next = next < 0 ? at : std::min(next, at);
        }
        if (st.qualified && keepMs > 0 && !st.dismissed && now - st.lastPlayedMs <= keepMs) {
            qint64 const at = st.lastPlayedMs + keepMs + 1;
            next = next < 0 ? at : std::min(next, at);
        }
    }
    if (next < 0) {
        m_holdTimer.stop();
        return;
    }
    m_holdTimer.start(static_cast<int>(std::clamp<qint64>(next - now, 1, 24LL * 60 * 60 * 1000)));
}

void MediaController::handleWorkspaceSwitched()
{
    QString const prev = m_lastWorkspaceId;
    QString const current = currentWorkspaceId();
    m_lastWorkspaceId = current;
    if (prev == current) {
        recomputePrimaryMedia();
        return;
    }
    if (m_tabManager && !prev.isEmpty()) {
        int const activeId = m_tabManager->activeTabId();
        if (auto const* activeTab = activeId >= 0 ? m_tabManager->tabById(activeId) : nullptr;
            activeTab && activeTab->isEssential) {
            m_lastEssentialActiveSpace.insert(activeId, prev);
            if (auto it = m_tabStates.find(activeId); it != m_tabStates.end() && it->startedWorkspaceId.isEmpty()) {
                if (it->isPlaying || it->isAudible || it->wakePending || (m_pipActive && m_pipTabId == activeId))
                    it->startedWorkspaceId = prev;
            }
        }
    }
    // "Paused here" lasts until you leave the Space you paused it in.
    for (auto it = m_tabStates.begin(); it != m_tabStates.end(); ++it) {
        if (!it->pausedHereSpaceId.isEmpty() && it->pausedHereSpaceId != current)
            it->pausedHereSpaceId.clear();
        it->pipClosedUnderOnScreenTabId = -1;
    }
    // Playing media: Pauses. Audible media in the Space you leave pauses, except PiP, Essentials
    // (no Space), the Automation Space and assistant tabs. Sandboxed media pauses too.
    auto* cfg = effectiveConfig();
    if (m_tabManager && cfg && cfg->mediaPlayingElsewhere() == QStringLiteral("pause") && !prev.isEmpty()) {
        QVector<int> toPause;
        for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
            auto const* tab = m_tabManager->tabById(it.key());
            if (!tab || tab->isEssential || tab->workspaceId != prev)
                continue;
            if (tab->agentOpened || tab->agentActive || m_tabManager->isAutomationWorkspace(tab->workspaceId))
                continue;
            if (m_pipActive && m_pipTabId == it.key())
                continue;
            if (it->isPlaying || it->isAudible || it->wakePending)
                toPause.append(it.key());
        }
        // This pause is the switch's own, not a seek: no hold, so it never shows here for 300 ms.
        for (int id : toPause) {
            if (auto it = m_tabStates.find(id); it != m_tabStates.end())
                it->pausedBySpaceSwitch = true;
            pauseOnTab(id, false, /*noHold=*/true, /*userInitiated=*/false);
        }
    }
    if (m_tabManager && m_tabManager->activeTabId() >= 0 && !prev.isEmpty()) {
        int const activeId = m_tabManager->activeTabId();
        if (auto const* tab = m_tabManager->tabById(activeId); tab && !tab->isEssential && tab->workspaceId == prev) {
            if (auto it = m_tabStates.find(activeId); it != m_tabStates.end()) {
                bool const activePlaying = it->isPlaying || it->isAudible || it->wakePending;
                bool const activeInPip = m_pipActive && m_pipTabId == activeId;
                if (!activePlaying && !activeInPip && !it->pausedBySpaceSwitch) {
                    it->leftPaused = true;
                    it->leftWhilePlaying = false;
                    it->pendingLeftPausedCheck = false;
                    it->leftCheckMinProbeSeq = 0;
                    it->ignorePlayingProbeBeforeSeq = std::max(it->ignorePlayingProbeBeforeSeq, m_nextProbeSeq);
                }
            }
        }
    }
    recomputePrimaryMedia();
}

void MediaController::recomputePrimaryMedia()
{
    qint64 const now = nowMs();
    trackPlayEdges(now);

    QVector<int> const order = computeVisibleOrder(now);
    m_lastVisibleOrder = order;
    int const frontTabId = order.isEmpty() ? -1 : order.first();
    int const bestTabId = frontTabId >= 0 ? frontTabId : computeFallbackPrimary();

    // The stack (§4.4).
    {
        QVector<MediaItemRow> rows;
        rows.reserve(order.size());
        for (int id : order)
            rows.append(rowFor(m_tabStates[id], now));
        int const countBefore = m_items->count();
        m_items->setRows(rows);
        MediaItemRow const nextFront = rows.isEmpty() ? MediaItemRow {} : rows.first();
        bool const frontDiffers = !(nextFront == m_front);
        m_front = nextFront;
        m_frontTabId = frontTabId;
        if (frontDiffers)
            emit frontChanged();
        if (countBefore != m_items->count())
            emit itemsChanged();
    }

    // The strip's dot colours (§4.3, §8.1).
    {
        QStringList ids;
        for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
            TabMediaState const& st = it.value();
            if (!isListedItem(st) || isPrivateMediaTab(st.tabId) || !playingHeld(st, now))
                continue;
            QString const wsId = resolvedMediaWorkspaceId(st);
            if (wsId.isEmpty())
                continue;
            if (!ids.contains(wsId))
                ids.append(wsId);
        }
        ids.sort();
        if (ids != m_playingWorkspaceIds) {
            m_playingWorkspaceIds = ids;
            emit playingWorkspaceIdsChanged();
        }
    }

    // MPRIS's own pick (§8.2).
    {
        int const mprisId = computeMprisTabId(now, frontTabId);
        ItemView view;
        if (mprisId >= 0)
            itemView(mprisId, view);
        if (mprisId != m_mprisTabId || !(view == m_mprisView)) {
            m_mprisTabId = mprisId;
            m_mprisView = view;
            emit mprisChanged();
        }
    }

    bool nextHasMedia = (bestTabId >= 0);
    int nextTabId = bestTabId;
    bool const nextIsPrivate = nextHasMedia && isPrivateMediaTab(bestTabId);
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
    QString nextResumeState;
    QString nextResumeHint;
    bool nextDismissed = false;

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
        nextResumeState = resumeStateFor(st);
        nextResumeHint = resumeHintFor(st);
        nextDismissed = st.dismissed;
        if (tabSleep(bestTabId) == TabSleep::Unloaded) {
            // No page to seek or skip in until Play reloads it.
            nextCanSeek = false;
            nextCanNext = false;
            nextCanPrev = false;
        }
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
        || m_canGoNext != nextCanNext || m_canGoPrevious != nextCanPrev
        || m_resumeState != nextResumeState || m_resumeHint != nextResumeHint
        || m_primaryIsPrivate != nextIsPrivate;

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
    m_resumeState = nextResumeState;
    m_resumeHint = nextResumeHint;
    m_primaryIsPrivate = nextIsPrivate;
    m_dismissed = nextDismissed;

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

    scheduleHoldTimer(now);
}

bool MediaController::visibleInTray() const
{
    auto* cfg = effectiveConfig();
    bool const enabled = cfg ? cfg->mediaMiniPlayer() : true;
    return enabled && m_frontTabId >= 0;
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
    if (!tab || !tab->isLoaded)
        return;
    // A frozen page runs the command when it thaws (the message waits for it); Play wakes it.
    if (m_commandTransportForTesting) {
        m_commandTransportForTesting(tabId, jsBody);
        return;
    }
    if (!tab->webView || !tab->webView->hasLivePageView())
        return;
    QString const script = QStringLiteral("(() => { try { %1 %2 } catch (_) {} })();")
                               .arg(build_media_select_helper_js(), jsBody);
    tab->webView->runJavaScript(script);
}

void MediaController::togglePlayPauseOnTab(int tabId, bool fromPlayer)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    auto const& st = m_tabStates[tabId];
    // A waking tab counts as playing: the second press cancels the wake.
    if (st.isPlaying || st.isAudible || st.wakePending)
        pauseOnTab(tabId, fromPlayer);
    else
        playOnTab(tabId);
}

void MediaController::playOnTab(int tabId)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    TabSleep const sleep = tabSleep(tabId);
    if (sleep == TabSleep::Gone) {
        removeTabState(tabId);
        return;
    }
    auto it = m_tabStates.find(tabId);
    if (it->wakePending)
        return;
    bool const isActiveTab = m_tabManager && m_tabManager->activeTabId() == tabId;
    if (it->needsTap && !isActiveTab) {
        // "Tap to resume": the page wants a click before it plays. Take the user to it.
        openTabForTap(tabId);
        return;
    }
    if (sleep == TabSleep::Frozen || sleep == TabSleep::Unloaded) {
        // RAV-30: wake it where it is (no tab or Space switch) and play from where it was.
        if (auto const* tab = m_tabManager->tabById(tabId); tab && (tab->agentOpened || tab->agentActive))
            return;
        it->leftPaused = false;
        it->leftWhilePlaying = false;
        it->pipClosedUnderOnScreenTabId = -1;
        it->pausedBySpaceSwitch = false;
        it->pendingLeftPausedCheck = false;
        it->leftCheckMinProbeSeq = 0;
        it->ignorePlayingProbeBeforeSeq = 0;
        it->ended = false;
        it->endedAtMs = -1;
        recordEssentialPlaySpace(*it, /*wasPlaying=*/false);
        startWake(tabId, sleep);
        if (sleep == TabSleep::Frozen)
            sendPlayCommand(tabId);
        recomputePrimaryMedia();
        if (m_pipActive && m_pipTabId == tabId)
            emit pipStateChanged();
        updatePollTimer();
        return;
    }
    auto& st = it.value();
    bool const wasPlaying = st.isPlaying || st.isAudible || st.wakePending;
    recordEssentialPlaySpace(st, wasPlaying);
    st.isPlaying = true;
    st.leftPaused = false;
    st.leftWhilePlaying = false;
    st.pipClosedUnderOnScreenTabId = -1;
    st.pausedBySpaceSwitch = false;
    st.pendingLeftPausedCheck = false;
    st.leftWhilePlaying = false;
    st.leftCheckMinProbeSeq = 0;
    st.ignorePlayingProbeBeforeSeq = 0;
    st.ended = false;
    st.endedAtMs = -1;
    st.needsTap = false;
    st.needsTapRefused = false;
    st.lastActiveStamp = ++m_monotonicStamp;
    st.playSeq = newPlaySeq();
    if (st.injectedForTesting) {
        auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
        bool const tabMuted = tab && (tab->isMuted || (tab->webView && tab->webView->isMuted()));
        st.autoPipEligible = st.hasVideo && !st.isMuted && !tabMuted && st.volume > 0.01
            && (st.isLiveStream || st.durationSec <= 0.0 || st.durationSec >= 15.0)
            && ((st.videoWidth == 0 && st.videoHeight == 0) || (st.videoWidth >= 240 && st.videoHeight >= 140));
    }
    keepPolling(st);
    st.dismissed = false;
    st.dismissedWhilePlaying = false;
    sendPlayCommand(tabId);
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::pauseOnTab(int tabId, bool fromPlayer, bool noHold, bool userInitiated)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    bool const keptBefore = keepsTabAwake(tabId);
    auto& st = m_tabStates[tabId];
    if (userInitiated && (st.isPlaying || st.isAudible || st.wakePending)) {
        st.userPaused = true;
        st.qualified = true;
    }
    // RAV-62 §5.2 "paused here": paused from the sidebar player, it stays in the Space you are in
    // (with its chip) until you leave that Space, so you can resume it.
    if (fromPlayer) {
        st.pausedHereSpaceId = currentWorkspaceId();
        st.leftPaused = false;
    }
    st.pendingLeftPausedCheck = false;
    st.leftWhilePlaying = false;
    st.leftCheckMinProbeSeq = 0;
    st.ignorePlayingProbeBeforeSeq = std::max(st.ignorePlayingProbeBeforeSeq, m_nextProbeSeq);
    if (st.wakePending)
        cancelWake(st);
    st.isPlaying = false;
    st.isAudible = false;
    st.autoPipEligible = false;
    st.hadAudibleVideo = false;
    st.wokenForPlayback = false;
    cancelPendingAutoPip(tabId);
    st.needsTap = false;
    st.needsTapRefused = false;
    if (noHold) {
        // trackPlayEdges sees no pause edge, so the item is paused at once (no 300 ms hold).
        st.lastSeenPlaying = false;
        st.pausedAtMs = -1;
        st.lastPlayedMs = nowMs();
        st.pausedOrderStamp = ++m_monotonicStamp;
    }
    keepPolling(st);
    // A frozen or unloaded tab isn't playing; only a live page needs the command. The flag stops
    // a smart-resume restore that is still waiting for its video from playing after this pause.
    if (tabSleep(tabId) == TabSleep::Awake) {
        QString const jsBody = userInitiated
            ? QStringLiteral("try { Object.defineProperty(window, '__ravelPlayCancelled', { value: true, writable: true, configurable: true, enumerable: false }); } catch (_) {}"
                             " const el = __ravelPickMedia(); if (el) el.pause();")
            : QStringLiteral("try { Object.defineProperty(window, '__ravelPlayCancelled', { value: true, writable: true, configurable: true, enumerable: false }); } catch (_) {}"
                             " const el = __ravelPickMedia(); if (el) { window.__ravelProgrammaticPause = true; try { el.pause(); } finally { window.__ravelProgrammaticPause = false; } }");
        executeMediaCommandOnTab(tabId, jsBody);
    }
    if (keptBefore)
        emit keepAwakeChanged();
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
    updateWakeTimer();
}

// ---- RAV-30: waking a sleeping media tab from the mini player, PiP, MPRIS or media keys ----

MediaController::TabSleep MediaController::tabSleep(int tabId) const
{
    if (!m_tabManager)
        return TabSleep::Awake;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return TabSleep::Gone;
    if (!tab->isLoaded)
        return TabSleep::Unloaded;
    if (tab->lifecycleState == LifecycleState::Frozen)
        return TabSleep::Frozen;
    return TabSleep::Awake;
}

bool MediaController::keepWhileUnloaded(int tabId) const
{
    if (!m_tabManager)
        return false;
    auto it = m_tabStates.constFind(tabId);
    if (it == m_tabStates.constEnd() || !(it->hasMediaElement || it->injectedForTesting))
        return false;
    qint64 const now = nowMs();
    qint64 const effectivePlayedMs = it->playedMs
        + ((it->playingSinceMs >= 0 && now > it->playingSinceMs) ? (now - it->playingSinceMs) : 0);
    if (!it->qualified && !it->userPaused && effectivePlayedMs < kMinPlayedMs)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || tab->isLoaded || tab->agentOpened || tab->agentActive)
        return false;
    return m_tabManager->tabResumeMediaSeconds(tabId) >= 0.0;
}

void MediaController::keepUnloadedState(int tabId)
{
    auto it = m_tabStates.find(tabId);
    if (it == m_tabStates.end())
        return;
    bool const keptBefore = keepsTabAwake(tabId);
    qint64 const now = nowMs();
    if (it->playingSinceMs >= 0) {
        if (now > it->playingSinceMs)
            it->playedMs += (now - it->playingSinceMs);
        it->playingSinceMs = -1;
        if (it->playedMs >= kMinPlayedMs)
            it->qualified = true;
    }
    it->unloadedForResume = true;
    it->pendingLeftPausedCheck = false;
    it->leftCheckMinProbeSeq = 0;
    it->wakePending = false;
    it->wakeReloads = false;
    it->wokenForPlayback = false;
    it->needsTap = false;
    it->needsTapRefused = false;
    it->isPlaying = false;
    it->isAudible = false;
    it->autoPipEligible = false;
    it->probeInFlight = false;
    it->reprobeRequested = false;
    it->pollUntilMs = 0;
    double const sec = m_tabManager ? m_tabManager->tabResumeMediaSeconds(tabId) : -1.0;
    if (sec >= 0.0)
        it->positionSec = sec;
    if (keptBefore)
        emit keepAwakeChanged();
}

bool MediaController::keepsTabAwake(int tabId) const
{
    auto it = m_tabStates.constFind(tabId);
    if (it == m_tabStates.constEnd())
        return false;
    return it->wakePending || (it->wokenForPlayback && (it->isPlaying || it->isAudible));
}

void MediaController::startWake(int tabId, TabSleep sleep)
{
    if (!m_tabManager || !m_tabStates.contains(tabId))
        return;
    bool const keptBefore = keepsTabAwake(tabId);
    bool const reload = sleep == TabSleep::Unloaded;
    quint64 const seq = newPlaySeq();
    {
        auto& st = m_tabStates[tabId];
        st.wakePending = true;
        st.wakeReloads = reload;
        st.wokenForPlayback = false;
        st.needsTap = false;
        st.needsTapRefused = false;
        st.wakeFallbackSent = false;
        st.wakeStartedMs = nowMs();
        st.wakeLoadedMs = 0;
        st.playSeq = seq;
        st.isPlaying = true;
        st.leftPaused = false;
        st.leftWhilePlaying = false;
        st.pipClosedUnderOnScreenTabId = -1;
        st.pendingLeftPausedCheck = false;
        st.leftCheckMinProbeSeq = 0;
        st.ignorePlayingProbeBeforeSeq = 0;
        st.ended = false;
        st.endedAtMs = -1;
        st.lastActiveStamp = ++m_monotonicStamp;
        st.wakeResumeSec = reload ? m_tabManager->tabResumeMediaSeconds(tabId) : -1.0;
        auto const* tab = m_tabManager->tabById(tabId);
        st.wakeUrl = (reload && tab) ? tab->url : QString();
        st.wakeUrlMoved = false;
        keepPolling(st);
        st.dismissed = false;
        st.dismissedWhilePlaying = false;
    }
    if (reload)
        m_tabManager->setResumePlaybackOnRestore(tabId, true, seq);
    if (m_debugPoll)
        std::cerr << "ravel-shell: media wake tab=" << tabId << (reload ? " reload" : " thaw") << " seq=" << seq << '\n';
    // Signals from the wake may touch m_tabStates; nothing above is held across this call.
    m_tabManager->wakeTabInBackground(tabId);
    if (!keptBefore)
        emit keepAwakeChanged();
    updateWakeTimer();
}

void MediaController::finishWake(TabMediaState& st, bool playing)
{
    bool const wasWaking = st.wakePending;
    bool const wasReload = st.wakeReloads;
    int const tabId = st.tabId;
    st.wakePending = false;
    st.wakeReloads = false;
    st.needsTap = false;
    st.needsTapRefused = false;
    st.wakeFallbackSent = false;
    if (wasWaking && playing)
        st.wokenForPlayback = true;
    bool const applyVolume = st.volumeSetWhileUnloaded;
    double const volume = st.volume;
    st.volumeSetWhileUnloaded = false;
    if (m_debugPoll && wasWaking)
        std::cerr << "ravel-shell: media wake tab=" << tabId << " playing\n";
    // The reloaded page's video gets PiP's styling now that it exists.
    if (wasWaking && wasReload && m_pipActive && m_pipTabId == tabId)
        applyPipVideoCss(tabId, true);
    if (applyVolume) {
        executeMediaCommandOnTab(
            tabId,
            QStringLiteral("const el = __ravelPickMedia(); if (el) { el.volume = %1; if (%1 > 0 && el.muted) el.muted = false; }")
                .arg(volume, 0, 'f', 3));
    }
    emit keepAwakeChanged();
    updateWakeTimer();
}

void MediaController::failWake(TabMediaState& st, bool refused)
{
    bool const keptBefore = keepsTabAwake(st.tabId);
    bool const wasReload = st.wakePending && st.wakeReloads;
    if (m_debugPoll)
        std::cerr << "ravel-shell: media wake tab=" << st.tabId << (refused ? " refused" : " failed") << '\n';
    st.wakePending = false;
    st.wakeReloads = false;
    st.wokenForPlayback = false;
    st.needsTap = true;
    st.needsTapRefused = refused;
    st.isPlaying = false;
    st.isAudible = false;
    if (wasReload && m_tabManager)
        m_tabManager->setResumePlaybackOnRestore(st.tabId, false);
    if (keptBefore)
        emit keepAwakeChanged();
    updateWakeTimer();
}

void MediaController::cancelWake(TabMediaState& st)
{
    if (st.wakeReloads && m_tabManager)
        m_tabManager->setResumePlaybackOnRestore(st.tabId, false);
    st.wakePending = false;
    st.wakeReloads = false;
    st.wakeFallbackSent = false;
    // A play the page may still start (the restore, a queued command) is reported under this
    // sequence; a newer one makes the controller ignore it.
    st.playSeq = newPlaySeq();
}

void MediaController::sendPlayCommand(int tabId, double resumeAtSec)
{
    auto it = m_tabStates.constFind(tabId);
    if (it == m_tabStates.constEnd())
        return;
    QString const at = (std::isfinite(resumeAtSec) && resumeAtSec >= 1.0)
        ? QString::number(resumeAtSec, 'f', 3)
        : QStringLiteral("-1");
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral(
            "const seq = %1;"
            " try { if (window.__ravelPlayCancelled) window.__ravelPlayCancelled = false;"
            "  window.__ravelPlayAllowed = true;"
            "  if (typeof window.__ravelReleaseMediaGuard === 'function') window.__ravelReleaseMediaGuard(); } catch (_) {}"
            " const report = (s, t) => { try { Object.defineProperty(window, '__ravelPlayResult', { value: { seq: seq, state: s, at: typeof t === 'number' ? t : null }, writable: true, configurable: true, enumerable: false }); } catch (_) {} };"
            " const el = __ravelPickMedia(); if (!el) { report('no-media'); return; }"
            " const at = %2;"
            " if (at >= 1 && Math.abs((Number(el.currentTime) || 0) - at) > 2) { try { el.currentTime = at; } catch (_) {} }"
            " report('pending');"
            " let p = null; try { p = el.play(); } catch (e) { report('error'); return; }"
            " if (p && typeof p.then === 'function')"
            "  p.then(() => report('playing', Number(el.currentTime)), (e) => report(e && e.name === 'NotAllowedError' ? 'refused' : 'error'));"
            " else report('playing', Number(el.currentTime));")
            .arg(it->playSeq)
            .arg(at));
}

void MediaController::handleTabLoadFinished(int tabId, QString const& loadedUrl)
{
    auto it = m_tabStates.find(tabId);
    if (it != m_tabStates.end() && it->unloadedForResume && !it->wakePending) {
        it->unloadedForResume = false;
        if (!loadedUrl.isEmpty() && loadedUrl != QStringLiteral("about:blank")
            && !it->sessionUrl.isEmpty() && !isSameMediaPage(it->sessionUrl, loadedUrl)) {
            removeTabState(tabId);
            return;
        }
        recomputePrimaryMedia();
    }
    handleWakeLoadFinished(tabId, loadedUrl);
}

void MediaController::handleWakeLoadFinished(int tabId, QString const& loadedUrl)
{
    auto it = m_tabStates.find(tabId);
    if (it == m_tabStates.end() || !it->wakePending || !it->wakeReloads)
        return;
    it->unloadedForResume = false;
    // Landed on another address (a sign-in or consent page, a redirect): smart resume doesn't
    // apply there, and the fallback mustn't play that page's media at the old time.
    if (!loadedUrl.isEmpty() && loadedUrl != QStringLiteral("about:blank") && !it->wakeUrl.isEmpty()) {
        DiscardSnapshot expected;
        expected.valid = true;
        expected.url = it->wakeUrl;
        it->wakeUrlMoved = !expected.matchesUrl(loadedUrl);
    }
    if (it->wakeLoadedMs == 0)
        it->wakeLoadedMs = nowMs();
    keepPolling(it.value());
    if (m_pipActive && m_pipTabId == tabId)
        applyPipVideoCss(tabId, true);
    if (!it->injectedForTesting)
        probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/true);
    updatePollTimer();
}

void MediaController::openTabForTap(int tabId)
{
    if (!m_tabManager || tabId < 0)
        return;
    if (auto const* tab = m_tabManager->tabById(tabId); !tab || tab->agentOpened || tab->agentActive)
        return;
    if (m_pipActive && m_pipTabId == tabId) {
        returnToPipTab();
        return;
    }
    // The user is taken to the page, where a click plays it; the next Play from here tries again.
    // A new sequence makes the controller ignore the refusal the page still holds, so "Tap to
    // resume" doesn't come back by itself once the tab is open.
    if (auto it = m_tabStates.find(tabId); it != m_tabStates.end()) {
        it->needsTap = false;
        it->needsTapRefused = false;
        it->playSeq = newPlaySeq();
    }
    // In its own Space: the tab may live in another one.
    m_tabManager->openTabInSpace(tabId);
    recomputePrimaryMedia();
    emit raiseWindowRequested();
}

void MediaController::updateWakeTimer()
{
    bool any = false;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        if (it->wakePending) {
            any = true;
            break;
        }
    }
    if (!any)
        m_wakeTimer.stop();
    else if (!m_wakeTimer.isActive())
        m_wakeTimer.start();
}

void MediaController::onWakeTimerTick()
{
    qint64 const now = nowMs();
    QVector<int> waking;
    for (auto it = m_tabStates.constBegin(); it != m_tabStates.constEnd(); ++it) {
        if (it->wakePending)
            waking.append(it.key());
    }
    bool changed = false;
    for (int tabId : waking) {
        TabSleep const sleep = tabSleep(tabId);
        if (sleep == TabSleep::Gone) {
            removeTabState(tabId);
            continue;
        }
        auto it = m_tabStates.find(tabId);
        if (it == m_tabStates.end() || !it->wakePending)
            continue;
        if (sleep == TabSleep::Unloaded) {
            // Unloaded again before it could play (it isn't, while waking; but never hang).
            cancelWake(it.value());
            it->isPlaying = false;
            emit keepAwakeChanged();
            changed = true;
            continue;
        }
        keepPolling(it.value());
        qint64 const limit = it->wakeReloads ? kReloadWakeTimeoutMs : kThawWakeTimeoutMs;
        if (now - it->wakeStartedMs > limit) {
            failWake(it.value(), /*refused=*/false);
            changed = true;
            continue;
        }
        if (it->wakeReloads && it->wakeLoadedMs > 0 && !it->wakeFallbackSent
            && now - it->wakeLoadedMs > kReloadWakeFallbackMs) {
            if (it->wakeUrlMoved) {
                // Another page now: don't play whatever it has. The user goes to the tab instead.
                failWake(it.value(), /*refused=*/false);
                changed = true;
                continue;
            }
            // Smart resume didn't start it (its player came late, or the restore missed it).
            it->wakeFallbackSent = true;
            double const at = it->wakeResumeSec;
            sendPlayCommand(tabId, at);
        }
    }
    if (changed) {
        recomputePrimaryMedia();
        if (m_pipActive)
            emit pipStateChanged();
    }
    updatePollTimer();
    updateWakeTimer();
}

QString MediaController::resumeStateFor(TabMediaState const& st) const
{
    if (st.needsTap)
        return QStringLiteral("tap-to-resume");
    if (st.wakePending)
        return QStringLiteral("waking");
    TabSleep const sleep = tabSleep(st.tabId);
    if (sleep == TabSleep::Frozen || sleep == TabSleep::Unloaded)
        return QStringLiteral("asleep");
    return {};
}

QString MediaController::resumeHintFor(TabMediaState const& st) const
{
    if (st.needsTap && m_tabManager && m_tabManager->activeTabId() == st.tabId) {
        // Already on the tab: only a click in the page itself counts for the site.
        return st.needsTapRefused
            ? tr("The site wants a click in the page before it plays sound. Click the video to start it.")
            : tr("It didn't start. Click the video in the page to start it.");
    }
    if (st.needsTap) {
        return st.needsTapRefused
            ? tr("The site wants a click before it plays sound. Tap to go to the tab.")
            : tr("It didn't start from here. Tap to go to the tab.");
    }
    if (st.wakePending)
        return st.wakeReloads ? tr("Loading the tab again…") : tr("Waking the tab…");
    switch (tabSleep(st.tabId)) {
    case TabSleep::Frozen:
        return tr("The tab is asleep. Play wakes it without leaving this Space.");
    case TabSleep::Unloaded:
        return tr("The tab was unloaded to save memory. Play loads it again and goes on where you left off.");
    default:
        return {};
    }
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
    if (st.isLiveStream || tabSleep(tabId) == TabSleep::Unloaded)
        return;
    double target = std::max(0.0, positionSec);
    if (st.durationSec > 0.0)
        target = std::min(target, st.durationSec);
    st.positionSec = target;
    keepPolling(st);
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el && Number.isFinite(%1)) { el.currentTime = %1; }")
            .arg(target, 0, 'f', 3));
    recomputePrimaryMedia();
    if (tabId == m_mediaTabId)
        emit seeked(target);
    if (tabId == m_mprisTabId)
        emit mprisSeeked(target);
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::setMutedOnTab(int tabId, bool muted)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    auto& st = m_tabStates[tabId];
    st.isMuted = muted;
    keepPolling(st);
    if (muted) {
        st.autoPipEligible = false;
        cancelPendingAutoPip(tabId);
    } else if (st.injectedForTesting) {
        st.autoPipEligible = st.hasVideo && st.isPlaying && st.volume > 0.01
            && (st.isLiveStream || st.durationSec <= 0.0 || st.durationSec >= 15.0)
            && ((st.videoWidth == 0 && st.videoHeight == 0) || (st.videoWidth >= 240 && st.videoHeight >= 140));
    }
    if (m_tabManager)
        m_tabManager->setTabMuted(tabId, muted);
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el) { el.muted = %1; }")
            .arg(muted ? QStringLiteral("true") : QStringLiteral("false")));
    if (!muted && !st.injectedForTesting)
        probeTab(tabId, /*openPipIfVideoFound=*/false, /*urgent=*/true);
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::togglePlayPause()
{
    togglePlayPauseOnTab(m_mediaTabId, true);
}

void MediaController::play()
{
    playOnTab(m_mediaTabId);
}

void MediaController::pause()
{
    pauseOnTab(m_mediaTabId, true);
}

void MediaController::stop()
{
    stopTab(m_mediaTabId);
}

void MediaController::stopTab(int tabId)
{
    if (tabId < 0 || !m_tabStates.contains(tabId))
        return;
    int const tid = tabId;
    auto& st = m_tabStates[tid];
    st.isPlaying = false;
    st.isAudible = false;
    st.autoPipEligible = false;
    st.hadAudibleVideo = false;
    st.positionSec = 0.0;
    cancelPendingAutoPip(tid);
    keepPolling(st);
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
    setVolumeTab(m_mediaTabId, vol);
}

void MediaController::setVolumeTab(int tabId, double vol)
{
    if (tabId < 0 || !m_tabStates.contains(tabId) || !std::isfinite(vol))
        return;
    double const clamped = std::clamp(vol, 0.0, 1.0);
    auto& st = m_tabStates[tabId];
    st.volume = clamped;
    // An unloaded page gets the volume when Play loads it again.
    if (tabSleep(tabId) == TabSleep::Unloaded)
        st.volumeSetWhileUnloaded = true;
    if (clamped > 0.0 && st.isMuted) {
        st.isMuted = false;
        if (m_tabManager)
            m_tabManager->setTabMuted(tabId, false);
    }
    if (clamped <= 0.01) {
        st.autoPipEligible = false;
        cancelPendingAutoPip(tabId);
    } else if (st.injectedForTesting && !st.isMuted) {
        st.autoPipEligible = st.hasVideo && st.isPlaying
            && (st.isLiveStream || st.durationSec <= 0.0 || st.durationSec >= 15.0)
            && ((st.videoWidth == 0 && st.videoHeight == 0) || (st.videoWidth >= 240 && st.videoHeight >= 140));
    }
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral("const el = __ravelPickMedia(); if (el) { el.volume = %1; if (%1 > 0 && el.muted) el.muted = false; }")
            .arg(clamped, 0, 'f', 3));
    keepPolling(st);
    recomputePrimaryMedia();
    if (m_pipActive && m_pipTabId == tabId)
        emit pipStateChanged();
    updatePollTimer();
}

void MediaController::previousTrackTab(int tabId)
{
    if (tabId < 0)
        return;
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral(R"RAVEL_JS(
            const prevBtn = document.querySelector('.ytp-prev-button, [data-testid="control-button-skip-back"], button[aria-label*="Previous" i]');
            if (prevBtn && !prevBtn.disabled) {
                prevBtn.click();
            } else {
                const el = __ravelPickMedia();
                if (el && Number.isFinite(el.currentTime)) el.currentTime = 0;
            }
        )RAVEL_JS"));
    keepPolling(tabId);
    updatePollTimer();
}

void MediaController::nextTrackTab(int tabId)
{
    if (tabId < 0)
        return;
    executeMediaCommandOnTab(
        tabId,
        QStringLiteral(R"RAVEL_JS(
            const nextBtn = document.querySelector('.ytp-next-button, [data-testid="control-button-skip-forward"], button[aria-label*="Next" i]');
            if (nextBtn && !nextBtn.disabled) nextBtn.click();
        )RAVEL_JS"));
    keepPolling(tabId);
    updatePollTimer();
}

void MediaController::focusMediaTab()
{
    focusTab(m_mediaTabId);
}

void MediaController::focusTab(int tabId)
{
    if (!m_tabManager || tabId < 0)
        return;
    if (auto const* tab = m_tabManager->tabById(tabId);
        !tab || tab->agentOpened || tab->agentActive) {
        return;
    }
    if (m_pipActive && m_pipTabId == tabId) {
        returnToPipTab();
        return;
    }
    // RAV-30: the media may play in another Space; go there, like any other "open this tab".
    m_tabManager->openTabInSpace(tabId);
    emit raiseWindowRequested();
}

void MediaController::dismissMiniPlayer()
{
    dismissItem(m_mediaTabId);
}

void MediaController::dismissItem(int tabId)
{
    auto it = m_tabStates.find(tabId);
    if (it == m_tabStates.end() || it->dismissed)
        return;
    bool const wasPlaying = it->isPlaying || it->isAudible || it->wakePending;
    // Playing: pause, then hide. Paused or asleep: hide (§5.5).
    if (wasPlaying)
        pauseOnTab(tabId, false, /*noHold=*/false, /*userInitiated=*/false);
    it = m_tabStates.find(tabId);
    if (it == m_tabStates.end())
        return;
    it->dismissed = true;
    it->dismissedWhilePlaying = wasPlaying;
    it->dismissedAtMs = nowMs();
    it->pausedHereSpaceId.clear();
    it->pipClosedUnderOnScreenTabId = -1;
    if (m_broughtForwardTabId == tabId)
        m_broughtForwardTabId = -1;
    recomputePrimaryMedia();
}

void MediaController::bringForward(int tabId)
{
    if (!m_tabStates.contains(tabId))
        return;
    m_broughtForwardTabId = tabId;
    if (m_orderFrozen) {
        // The two cards trade places; nothing else in the open stack moves.
        int const at = static_cast<int>(m_lastVisibleOrder.indexOf(tabId));
        if (at > 0)
            m_lastVisibleOrder.swapItemsAt(0, at);
    }
    recomputePrimaryMedia();
}

void MediaController::togglePlayPauseItem(int tabId)
{
    togglePlayPauseOnTab(tabId, true);
}

void MediaController::setOrderFrozen(bool frozen)
{
    if (m_orderFrozen == frozen)
        return;
    m_orderFrozen = frozen;
    emit orderFrozenChanged();
    if (!frozen)
        recomputePrimaryMedia();
}

QVector<int> MediaController::visibleTabIds() const
{
    QVector<int> out;
    for (auto const& r : m_items->rows())
        out.append(r.tabId);
    return out;
}

bool MediaController::isTabPlaying(int tabId) const
{
    auto it = m_tabStates.constFind(tabId);
    return it != m_tabStates.constEnd() && (it->isPlaying || it->isAudible || it->wakePending);
}

bool MediaController::itemView(int tabId, ItemView& out) const
{
    auto it = m_tabStates.constFind(tabId);
    if (it == m_tabStates.constEnd())
        return false;
    TabMediaState const& st = it.value();
    out = ItemView {};
    out.tabId = tabId;
    out.title = resolvedTitleForState(st);
    out.artist = resolvedArtistForState(st);
    out.artworkUrl = resolvedArtworkForState(st);
    out.isPlaying = st.isPlaying || st.isAudible;
    out.isMuted = st.isMuted;
    out.volume = st.volume;
    out.positionSec = st.positionSec;
    out.durationSec = st.durationSec;
    out.isLiveStream = st.isLiveStream;
    bool const unloaded = tabSleep(tabId) == TabSleep::Unloaded;
    out.canSeek = st.canSeek && !unloaded;
    out.canGoNext = st.canGoNext && !unloaded;
    out.canGoPrevious = st.canGoPrevious && !unloaded;
    return true;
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

// A handoff can only act on a known video. The shortcut also probes untracked
// pages asynchronously, which could open PiP after a negative socket reply.
int MediaController::pipCandidate() const
{
    if (!m_tabManager)
        return -1;
    auto eligible = [this](int id) {
        auto const* tab = m_tabManager->tabById(id);
        auto const it = m_tabStates.constFind(id);
        return tab && !tab->inMiniRavel && !isPrivateMediaTab(id)
            && it != m_tabStates.constEnd() && it->hasVideo;
    };
    if (m_pipActive)
        return eligible(m_pipTabId) ? m_pipTabId : -1;
    int const active = m_tabManager->activeTabId();
    if (eligible(active))
        return active;
    return eligible(m_mediaTabId) ? m_mediaTabId : -1;
}

QJsonObject MediaController::pipStateJson() const
{
    bool const publicPip = m_pipActive && !isPrivateMediaTab(m_pipTabId);
    return {
        { QStringLiteral("active"), m_pipActive },
        { QStringLiteral("tab_id"), publicPip ? m_pipTabId : -1 },
        { QStringLiteral("title"), publicPip ? pipTitle() : QString() },
        { QStringLiteral("is_playing"), publicPip && pipIsPlaying() },
        { QStringLiteral("has_video_candidate"), hasPipCandidate() },
        { QStringLiteral("externally_docked"), pipExternallyDocked() },
        { QStringLiteral("no_focus"), pipNoFocus() },
        { QStringLiteral("window_class"), QStringLiteral("com.ravelbrowser.ravel") },
        { QStringLiteral("window_title"), QStringLiteral("Picture-in-Picture \u2014 Ravel") },
    };
}

QJsonObject MediaController::handlePipRequest(QString const& action, PipOptions const& options)
{
    bool ok = true;
    if (action == QStringLiteral("pip_exit") || (action == QStringLiteral("pip_toggle") && m_pipActive)) {
        exitPip(false);
    } else if (action == QStringLiteral("pip_enter") || action == QStringLiteral("pip_toggle")) {
        int const id = m_pipActive ? m_pipTabId : pipCandidate();
        ok = id >= 0 && enterPipInternal(id, false, options);
    }
    auto reply = pipStateJson();
    reply.insert(QStringLiteral("action"), action);
    reply.insert(QStringLiteral("ok"), ok);
    if (!ok)
        reply.insert(QStringLiteral("error"), QStringLiteral("no_video_candidate"));
    return reply;
}

bool MediaController::enterPip(int tabId)
{
    return enterPipInternal(tabId, /*openedByAuto=*/false);
}

bool MediaController::enterPipInternal(int tabId, bool openedByAuto, PipOptions const& options)
{
    if (!m_tabManager)
        return false;

    int targetTabId = tabId;
    if (targetTabId < 0) {
        int const activeId = m_tabManager->activeTabId();
        if (activeId >= 0) {
            auto activeIt = m_tabStates.constFind(activeId);
            auto const* activeTab = m_tabManager->tabById(activeId);
            if (activeIt != m_tabStates.constEnd() && activeIt->hasVideo
                && (!activeTab || (!activeTab->agentOpened && !activeTab->agentActive))) {
                targetTabId = activeId;
            }
        }
    }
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

    if (m_pipActive && m_pipTabId == targetTabId) {
        if (!openedByAuto) {
            m_pipOpenedByAuto = false;
            if (m_pipOptions != options) {
                m_pipOptions = options;
                emit pipStateChanged();
            }
        }
        return true;
    }

    auto const* tab = m_tabManager->tabById(targetTabId);
    // A page in Mini Ravel already floats in a window of its own (RAV-192).
    if (!tab || tab->inMiniRavel)
        return false;
    // RAV-30: PiP on a sleeping media tab wakes it the same way as Play and plays it inside PiP,
    // from where it was.
    if (TabSleep const sleep = tabSleep(targetTabId);
        (sleep == TabSleep::Frozen || sleep == TabSleep::Unloaded) && m_tabStates.contains(targetTabId)
        && !tab->agentOpened && !tab->agentActive) {
        if (!m_tabStates[targetTabId].wakePending) {
            startWake(targetTabId, sleep);
            if (sleep == TabSleep::Frozen)
                sendPlayCommand(targetTabId);
            recomputePrimaryMedia();
        }
        tab = m_tabManager->tabById(targetTabId);
    }
    if (!tab || !tab->isLoaded)
        return false;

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
    m_pipOptions = options;
    m_pipActive = true;
    m_pipOpenedByAuto = openedByAuto;
    auto& pipSt = m_tabStates[targetTabId];
    pipSt.tabId = targetTabId;
    if (tab->isEssential && pipSt.startedWorkspaceId.isEmpty()) {
        if (m_tabManager->activeTabId() == targetTabId) {
            if (QString const cur = currentWorkspaceId(); !cur.isEmpty())
                pipSt.startedWorkspaceId = cur;
        } else if (auto it = m_lastEssentialActiveSpace.constFind(targetTabId);
            it != m_lastEssentialActiveSpace.constEnd() && !it.value().isEmpty()) {
            pipSt.startedWorkspaceId = it.value();
        }
    }
    pipSt.hasMediaElement = true;
    pipSt.hasVideo = true;
    pipSt.dismissed = false;
    pipSt.dismissedWhilePlaying = false;
    pipSt.leftPaused = false;
    pipSt.leftWhilePlaying = false;
    pipSt.pipClosedUnderOnScreenTabId = -1;
    pipSt.pendingLeftPausedCheck = false;
    pipSt.leftCheckMinProbeSeq = 0;
    pipSt.ignorePlayingProbeBeforeSeq = 0;
    if (m_onScreenPlayedTabId == targetTabId)
        m_onScreenPlayedTabId = -1;
    if (pipSt.sessionUrl.isEmpty() && !tab->url.isEmpty())
        pipSt.sessionUrl = tab->url;
    if (pipSt.lastActiveStamp == 0)
        pipSt.lastActiveStamp = ++m_monotonicStamp;
    if (m_broughtForwardTabId >= 0 && m_broughtForwardTabId != targetTabId)
        m_broughtForwardTabId = -1;
    m_tabManager->setTabInPip(targetTabId, true);
    cancelPendingAutoPip();
    if (m_autoPipSuppressedTabId == targetTabId)
        m_autoPipSuppressedTabId = -1;

    applyPipVideoCss(targetTabId, true);
    emit pipStateChanged();
    recomputePrimaryMedia();
    updatePollTimer();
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
    m_pipOptions = {};
    m_pipActive = false;
    m_pipTabId = -1;
    m_pipOpenedByAuto = false;
    if (m_tabManager && prevTabId >= 0)
        m_tabManager->setTabInPip(prevTabId, false);
    if (prevTabId >= 0) {
        if (auto it = m_tabStates.find(prevTabId); it != m_tabStates.end()) {
            it->leftWhilePlaying = false;
            it->pipClosedUnderOnScreenTabId = -1;
            if (!focusSourceTab) {
                bool const isPlayingNow = it->isPlaying || it->isAudible || it->wakePending;
                bool const onActiveTab = m_tabManager && m_tabManager->activeTabId() == prevTabId;
                if (it->qualified && !isPlayingNow && !onActiveTab) {
                    it->leftPaused = false;
                    it->pipClosedUnderOnScreenTabId = m_onScreenPlayedTabId;
                    if (!isPrivateMediaTab(prevTabId))
                        it->pausedHereSpaceId = currentWorkspaceId();
                }
            }
        }
    }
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
    recomputePrimaryMedia();
    // The PiP tab was polled because PiP was open; let it settle, then park it if paused.
    if (prevTabId >= 0)
        keepPolling(prevTabId);
    updatePollTimer();

    if (focusSourceTab && prevTabId >= 0 && m_tabManager) {
        m_tabManager->openTabInSpace(prevTabId); // RAV-30: its own Space
        emit raiseWindowRequested();
    }
}

bool MediaController::togglePip()
{
    if (m_pipActive) {
        exitPip(false);
        return false;
    }
    return enterPipInternal(-1, /*openedByAuto=*/false);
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
    exitPip(!pipNoFocus() && !pipExternallyDocked());
}

void MediaController::pipTogglePlayPause()
{
    if (m_pipActive && m_pipTabId >= 0)
        togglePlayPauseOnTab(m_pipTabId, false);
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

QString MediaController::pipResumeState() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return {};
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return resumeStateFor(it.value());
    return {};
}

QString MediaController::pipResumeHint() const
{
    if (!m_pipActive || m_pipTabId < 0)
        return {};
    if (auto it = m_tabStates.constFind(m_pipTabId); it != m_tabStates.constEnd())
        return resumeHintFor(it.value());
    return {};
}

void MediaController::setMediaStateForTesting(int tabId, QVariantMap const& state)
{
    if (tabId < 0)
        return;
    auto& st = m_tabStates[tabId];
    st.tabId = tabId;
    st.injectedForTesting = true;
    if (st.sessionUrl.isEmpty()) {
        if (auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr; tab && !tab->url.isEmpty())
            st.sessionUrl = tab->url;
    }
    bool const wasPlaying = st.isPlaying || st.isAudible || st.wakePending;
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
    bool const loopClip = state.value(QStringLiteral("loop"), false).toBool();
    bool const disablePip = state.value(QStringLiteral("disablePictureInPicture"), false).toBool();
    bool const shortOrLoop = !st.isLiveStream
        && ((loopClip && st.durationSec > 0.0 && st.durationSec < 60.0)
            || (st.durationSec > 0.0 && st.durationSec < 15.0));
    bool const sizeOk = (st.videoWidth == 0 && st.videoHeight == 0)
        || (st.videoWidth >= 240 && st.videoHeight >= 140);
    bool const inferredAutoPip = st.hasVideo
        && st.isPlaying
        && !st.isMuted
        && st.volume > 0.01
        && !disablePip
        && !shortOrLoop
        && sizeOk;
    st.autoPipEligible = state.contains(QStringLiteral("autoPipEligible"))
        ? (state.value(QStringLiteral("autoPipEligible")).toBool() && !st.isMuted && st.volume > 0.01)
        : inferredAutoPip;
    st.hadAudibleVideo = st.hasVideo && !st.isMuted && st.volume > 0.01;
    st.hadAudibleAudio = !st.hasVideo && !st.isMuted && st.volume > 0.01;
    st.suppressedAdOnly = false;
    st.canGoNext = state.value(QStringLiteral("canGoNext"), false).toBool();
    st.canGoPrevious = state.value(QStringLiteral("canGoPrevious"), false).toBool();
    st.mediaTitle = state.value(QStringLiteral("title")).toString();
    st.mediaArtist = state.value(QStringLiteral("artist")).toString();
    st.mediaArtworkUrl = state.value(QStringLiteral("artworkUrl")).toString();
    if (state.contains(QStringLiteral("playedMs")))
        st.playedMs = std::max<qint64>(0, state.value(QStringLiteral("playedMs")).toLongLong());
    if (state.contains(QStringLiteral("userPaused")))
        st.userPaused = state.value(QStringLiteral("userPaused")).toBool();
    if (state.contains(QStringLiteral("qualified")))
        st.qualified = state.value(QStringLiteral("qualified")).toBool();
    else if (state.contains(QStringLiteral("playedMs")) || state.contains(QStringLiteral("userPaused")))
        st.qualified = (st.playedMs >= kMinPlayedMs) || st.userPaused;
    if ((st.isPlaying || st.isAudible) && !st.isMuted && st.volume > 0.01)
        st.hadAudiblePlayback = true;
    // Like a real page, a pause keeps the item's place in the start order and playing again goes
    // through notePlayStart (within the pause hold or end grace it keeps its place too). Any other update
    // counts as the newest, as before.
    bool const ended = state.value(QStringLiteral("ended"), false).toBool();
    bool const playingNow = st.isPlaying || st.isAudible || st.wakePending;
    if (playingNow && !wasPlaying)
        notePlayStart(st, false);
    else if (playingNow || !wasPlaying)
        st.lastActiveStamp = ++m_monotonicStamp;
    if (state.contains(QStringLiteral("startedWorkspaceId")))
        st.startedWorkspaceId = state.value(QStringLiteral("startedWorkspaceId")).toString();
    else if (playingNow)
        recordEssentialPlaySpace(st, wasPlaying);
    if (playingNow) {
        st.dismissed = false;
        st.dismissedWhilePlaying = false;
        st.leftPaused = false;
        st.leftWhilePlaying = false;
        st.pipClosedUnderOnScreenTabId = -1;
        st.pendingLeftPausedCheck = false;
        st.leftCheckMinProbeSeq = 0;
        st.ignorePlayingProbeBeforeSeq = 0;
        st.ended = false;
        st.endedAtMs = -1;
    } else {
        if (ended) {
            if (!st.ended) {
                st.ended = true;
                st.endedAtMs = nowMs();
            }
        } else if (state.contains(QStringLiteral("ended"))) {
            st.ended = false;
            st.endedAtMs = -1;
        }
        if (!wasPlaying)
            st.pausedOrderStamp = ++m_monotonicStamp;
    }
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
    m_lastEssentialActiveSpace.clear();
    m_dismissed = false;
    m_autoPipSuppressedTabId = -1;
    m_broughtForwardTabId = -1;
    m_onScreenPlayedTabId = -1;
    m_lastVisibleOrder.clear();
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
