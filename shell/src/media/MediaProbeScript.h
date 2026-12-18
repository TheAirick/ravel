#pragma once

#include <QString>

namespace Ravel {

// Shared page-injected media discovery and visibility helpers used by MediaController.
// Light-DOM media is queried first so pages like YouTube watch (thousands of DOM nodes and
// Polymer shadow roots) skip the whole-document '*' walk on every 500 ms probe. Shadow-DOM
// media (up to 2 levels deep) is still discovered whenever light DOM has no matching elements.
inline QString media_filter_helpers_js()
{
    return QStringLiteral(R"RAVEL_JS(
const __ravelCollectMedia = (selector, maxCount) => {
    const elems = [];
    try {
        const list = document.querySelectorAll(selector);
        for (let i = 0; i < list.length && elems.length < maxCount; ++i) elems.push(list[i]);
    } catch (_) {}
    if (elems.length > 0) return elems;
    const collectShadow = (root, depth) => {
        if (!root || depth > 2 || elems.length >= maxCount) return;
        if (depth > 0) {
            try {
                const list = root.querySelectorAll(selector);
                for (let i = 0; i < list.length && elems.length < maxCount; ++i) elems.push(list[i]);
            } catch (_) {}
        }
        if (depth >= 2 || elems.length >= maxCount) return;
        try {
            const all = root.querySelectorAll('*');
            for (let i = 0; i < all.length && elems.length < maxCount; ++i) {
                if (all[i].shadowRoot) collectShadow(all[i].shadowRoot, depth + 1);
            }
        } catch (_) {}
    };
    collectShadow(document, 0);
    return elems;
};

const __ravelVisibleRect = (el) => {
    const r = el && el.getBoundingClientRect ? el.getBoundingClientRect() : { width: 0, height: 0 };
    const w = Number(r.width || 0);
    const h = Number(r.height || 0);
    if (!(w > 0 && h > 0)) return { ok: false, width: 0, height: 0, area: 0 };
    const st = window.getComputedStyle ? window.getComputedStyle(el) : null;
    if (st) {
        if (st.display === 'none' || st.visibility === 'hidden' || st.visibility === 'collapse')
            return { ok: false, width: 0, height: 0, area: 0 };
        const op = parseFloat(st.opacity);
        if (Number.isFinite(op) && op <= 0.05)
            return { ok: false, width: 0, height: 0, area: 0 };
    }
    return { ok: true, width: w, height: h, area: w * h };
};

const __ravelIsShortOrLooping = (el) => {
    const dur = Number(el.duration);
    if (!Number.isFinite(dur)) return false; // Live streams (Infinity / NaN) allowed
    if (Boolean(el.loop) && dur < 60) return true;
    if (dur > 0 && dur < 15) return true;
    return false;
};

const __ravelIsDisablePip = (v) => {
    return Boolean(v.disablePictureInPicture)
        || (typeof v.hasAttribute === 'function' && v.hasAttribute('disablepictureinpicture'));
};

const __ravelNaturalVideoSizeOk = (v) => {
    const vw = Number(v.videoWidth || 0);
    const vh = Number(v.videoHeight || 0);
    if (vw > 0 || vh > 0)
        return vw >= 240 && vh >= 140;
    return true;
};

const __ravelIsElementAudible = (el) => {
    const vol = Number.isFinite(el.volume) ? Number(el.volume) : 1;
    return !Boolean(el.muted) && vol > 0.01;
};

const __ravelIsAutoPipEligibleVideo = (v) => {
    if (!v || v.tagName !== 'VIDEO') return false;
    const playing = !v.paused && !v.ended;
    const ready = Number(v.readyState || 0);
    if (!playing || ready < 2) return false;
    if (!__ravelIsElementAudible(v)) return false;
    if (__ravelIsDisablePip(v)) return false;
    if (__ravelIsShortOrLooping(v)) return false;
    const vis = __ravelVisibleRect(v);
    if (!vis.ok || !(vis.width >= 320 && vis.height >= 180)) return false;
    if (!__ravelNaturalVideoSizeOk(v)) return false;
    return true;
};
)RAVEL_JS");
}

}
