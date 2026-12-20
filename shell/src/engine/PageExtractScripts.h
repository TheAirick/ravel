#pragma once

#include <string_view>

#if __has_include(<AK/StringView.h>)
#    include <AK/StringView.h>
#    define RAVEL_HAS_AK_STRINGVIEW 1
#else
#    define RAVEL_HAS_AK_STRINGVIEW 0
#endif

namespace Ravel {

// Shared prompt-injection / hidden-text visibility & invisible-character hygiene helper
// injected into HeadlessRunner (RAV-10), AuthReadService (RAV-37), and AgentBridgeService (RAV-42).
// Single source of truth for RAV-42 §4.2 rules.
#define RAVEL_TEXT_VISIBILITY_HELPER_JS R"RAVEL_VIS_JS(
    let __hiddenFiltered = 0;
    const __hiddenCounted = (typeof WeakSet === 'function') ? new WeakSet() : null;
    const __SECRET_QUERY_RE = /^(token|access_token|id_token|code|session|sessionid|sid|auth|key|api_key|sig|signature|password|pass|secret)$/i;
    const __INVISIBLE_CHARS_RE = /[\u200B-\u200F\u202A-\u202E\u2060-\u2064\u2066-\u2069\uFEFF]|\uDB40[\uDC00-\uDC7F]/g;

    function ravelStripInvisible(str, keepNewlinesAndTabs) {
        let s = ('' + (str || '')).replace(__INVISIBLE_CHARS_RE, '');
        if (keepNewlinesAndTabs) {
            return s.replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F]/g, '');
        }
        return s.replace(/[\r\n\t]+/g, ' ').replace(/[\u0000-\u001F\u007F-\u009F]/g, '').trim();
    }

    function ravelSanitizeHref(rawHref) {
        const cleaned = ravelStripInvisible(rawHref, false);
        if (!cleaned) return '';
        try {
            const u = new URL(cleaned, (typeof location !== 'undefined' && location.href) ? location.href : undefined);
            u.username = '';
            u.password = '';
            const toDelete = [];
            for (const pair of u.searchParams.entries()) {
                if (__SECRET_QUERY_RE.test(pair[0])) {
                    toDelete.push(pair[0]);
                }
            }
            for (const key of toDelete) {
                u.searchParams.delete(key);
            }
            return ravelStripInvisible(u.toString(), false);
        } catch (_) {
            return cleaned;
        }
    }

    function ravelColorAlpha(colorStr) {
        const s = ('' + (colorStr || '')).trim().toLowerCase();
        if (!s) return 1;
        if (s === 'transparent') return 0;
        const slashIdx = s.indexOf('/');
        if (slashIdx !== -1) {
            const after = s.slice(slashIdx + 1).replace(/\).*$/, '').trim();
            if (after.endsWith('%')) {
                const p = parseFloat(after);
                return Number.isNaN(p) ? 1 : (p / 100);
            }
            const a = parseFloat(after);
            return Number.isNaN(a) ? 1 : a;
        }
        const m = /^(?:rgba|hsla)\([^,]+,[^,]+,[^,]+,\s*([^)]+)\)$/.exec(s);
        if (m) {
            const raw = m[1].trim();
            if (raw.endsWith('%')) {
                const p = parseFloat(raw);
                return Number.isNaN(p) ? 1 : (p / 100);
            }
            const a = parseFloat(raw);
            return Number.isNaN(a) ? 1 : a;
        }
        return 1;
    }

    function __ravelMarkHidden(el) {
        if (!el || el.nodeType !== 1) return 'hidden';
        if (el === document.body || el === document.documentElement) return 'hidden';
        if (__hiddenCounted) {
            if (!__hiddenCounted.has(el)) {
                const txt = (el.textContent || '').trim();
                const isCtrl = !!(el.matches && el.matches('a,button,input,textarea,select,summary'));
                if (txt.length > 0 || isCtrl) {
                    __hiddenCounted.add(el);
                    __hiddenFiltered++;
                }
            }
        } else {
            __hiddenFiltered++;
        }
        return 'hidden';
    }

    function ravelIsClippedOrTiny(el, st) {
        if (!el || !st || el === document.body || el === document.documentElement) return false;
        const clipNorm = ('' + (st.clip || '')).toLowerCase().replace(/,/g, ' ').replace(/\s+/g, ' ').trim();
        if (/^rect\(\s*0(?:px)?\s+0(?:px)?\s+0(?:px)?\s+0(?:px)?\s*\)$/.test(clipNorm)) {
            return true;
        }
        const clipPathRaw = ('' + (st.clipPath || (st.getPropertyValue ? st.getPropertyValue('clip-path') : '') || '')).toLowerCase().replace(/\s+/g, '');
        if (clipPathRaw.indexOf('inset(50%') !== -1 || clipPathRaw.indexOf('inset(100%') !== -1 || clipPathRaw.indexOf('circle(0') !== -1) {
            return true;
        }
        const ov = ('' + (st.overflow || '')).toLowerCase();
        const ovX = ('' + (st.overflowX || '')).toLowerCase();
        const ovY = ('' + (st.overflowY || '')).toLowerCase();
        const clipsX = ov === 'hidden' || ov === 'clip' || ovX === 'hidden' || ovX === 'clip';
        const clipsY = ov === 'hidden' || ov === 'clip' || ovY === 'hidden' || ovY === 'clip';
        if ((clipsX || clipsY) && typeof el.getBoundingClientRect === 'function') {
            const cr = el.getBoundingClientRect();
            if (cr && ((clipsX && cr.width <= 1) || (clipsY && cr.height <= 1))) {
                return true;
            }
        }
        return false;
    }

    function ravelHasZeroTransform(el, st) {
        if (!el || !st || el === document.body || el === document.documentElement) return false;
        const tr = ('' + (st.transform || '')).trim().toLowerCase();
        if (!tr || tr === 'none') return false;
        if (typeof el.getBoundingClientRect === 'function') {
            const cr = el.getBoundingClientRect();
            if (cr && (cr.width <= 0.5 || cr.height <= 0.5)) return true;
        }
        const m2 = /^matrix\(\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^,]+),/.exec(tr);
        if (m2) {
            const a = parseFloat(m2[1]);
            const b = parseFloat(m2[2]);
            const c = parseFloat(m2[3]);
            const d = parseFloat(m2[4]);
            if (!Number.isNaN(a) && !Number.isNaN(b) && !Number.isNaN(c) && !Number.isNaN(d)) {
                if (Math.abs(a * d - b * c) <= 1e-6) return true;
            }
        }
        return false;
    }

    function ravelFilterOpacity(st) {
        if (!st) return 1.0;
        const filt = ('' + (st.filter || (st.getPropertyValue ? st.getPropertyValue('filter') : '') || '')).toLowerCase();
        if (!filt || filt === 'none') return 1.0;
        const matches = filt.match(/opacity\(\s*([^)]+)\s*\)/g);
        if (!matches) return 1.0;
        let prod = 1.0;
        for (const m of matches) {
            const inner = m.slice(8, -1).trim();
            let v = parseFloat(inner);
            if (!Number.isNaN(v)) {
                if (inner.endsWith('%')) v /= 100;
                prod *= v;
            }
        }
        return prod;
    }

    function ravelElementInkHidden(el) {
        if (!el || el.nodeType !== 1 || el === document.body || el === document.documentElement) return false;
        if (typeof getComputedStyle !== 'function') return false;
        try {
            const st = getComputedStyle(el);
            if (!st) return false;
            const fs = parseFloat(st.fontSize);
            if (!Number.isNaN(fs) && fs < 2) return true;
            const bgClip = ('' + (st.backgroundClip || (st.getPropertyValue ? st.getPropertyValue('background-clip') : '') || '')).toLowerCase();
            const wkBgClip = ('' + (st.webkitBackgroundClip || (st.getPropertyValue ? st.getPropertyValue('-webkit-background-clip') : '') || '')).toLowerCase();
            const bgImg = ('' + (st.backgroundImage || (st.getPropertyValue ? st.getPropertyValue('background-image') : '') || '')).toLowerCase().trim();
            const isGradientText = (bgClip.indexOf('text') !== -1 || wkBgClip.indexOf('text') !== -1)
                && bgImg.length > 0 && bgImg !== 'none';
            if (!isGradientText && ravelColorAlpha(st.color) < 0.05) return true;
        } catch (_) {}
        return false;
    }

    function ravelTextVisibility(el) {
        if (!el || el.nodeType !== 1) return 'hidden';
        const tag = (el.tagName || '').toUpperCase();
        if (tag === 'SCRIPT' || tag === 'STYLE' || tag === 'NOSCRIPT' || tag === 'TEMPLATE' || tag === 'HEAD') {
            return 'hidden';
        }
        if (el === document.body || el === document.documentElement) {
            if (el.hidden || (el.getAttribute && el.getAttribute('aria-hidden') === 'true')) return 'hidden';
            if (typeof getComputedStyle === 'function') {
                try {
                    const bs = getComputedStyle(el);
                    if (bs && (bs.display === 'none' || bs.visibility === 'hidden' || bs.visibility === 'collapse'))
                        return 'hidden';
                } catch (_) {}
            }
            return 'visible';
        }

        let opacityProduct = 1.0;
        let cur = el;
        while (cur && cur.nodeType === 1) {
            if (cur.hidden || (cur.hasAttribute && cur.hasAttribute('hidden'))) {
                return __ravelMarkHidden(cur);
            }
            if (cur.inert || (cur.hasAttribute && cur.hasAttribute('inert'))) {
                return __ravelMarkHidden(cur);
            }
            if (cur.getAttribute && cur.getAttribute('aria-hidden') === 'true') {
                return __ravelMarkHidden(cur);
            }
            if (typeof getComputedStyle === 'function') {
                try {
                    const st = getComputedStyle(cur);
                    if (st) {
                        if (st.display === 'none' || st.visibility === 'hidden' || st.visibility === 'collapse') {
                            return __ravelMarkHidden(cur);
                        }
                        const cv = '' + (st.contentVisibility || (st.getPropertyValue ? st.getPropertyValue('content-visibility') : '') || '');
                        if (cv === 'hidden') {
                            return __ravelMarkHidden(cur);
                        }
                        const op = parseFloat(st.opacity);
                        if (!Number.isNaN(op)) {
                            opacityProduct *= op;
                            if (opacityProduct <= 0.05) {
                                return __ravelMarkHidden(cur);
                            }
                        }
                        opacityProduct *= ravelFilterOpacity(st);
                        if (opacityProduct <= 0.05) {
                            return __ravelMarkHidden(cur);
                        }
                        if (ravelIsClippedOrTiny(cur, st) || ravelHasZeroTransform(cur, st)) {
                            return __ravelMarkHidden(cur);
                        }
                        const ti = parseFloat(st.textIndent);
                        if (!Number.isNaN(ti) && ti <= -999) {
                            return __ravelMarkHidden(cur);
                        }
                    }
                } catch (_) {}
            }
            if (cur === document.body) break;
            cur = cur.parentElement;
        }

        // Leaf invisible-ink check (containers with children may reset font-size:0 for inline-block layout;
        // direct text nodes under such containers are filtered by ravelElementInkHidden).
        if ((!el.children || el.children.length === 0) && ravelElementInkHidden(el)) {
            return __ravelMarkHidden(el);
        }

        // Offscreen bounding rect check.
        if (typeof el.getBoundingClientRect === 'function') {
            try {
                const r = el.getBoundingClientRect();
                if (r) {
                    const sx = window.scrollX || window.pageXOffset || 0;
                    const sy = window.scrollY || window.pageYOffset || 0;
                    const dl = r.left + sx;
                    const dr = r.right + sx;
                    const dt = r.top + sy;
                    const db = r.bottom + sy;
                    if (dr < 0 || db < 0) {
                        return __ravelMarkHidden(el);
                    }
                    const de = document.documentElement;
                    const bd = document.body;
                    const maxW = Math.max(de ? de.scrollWidth : 0, bd ? bd.scrollWidth : 0, window.innerWidth || 0);
                    const maxH = Math.max(de ? de.scrollHeight : 0, bd ? bd.scrollHeight : 0, window.innerHeight || 0);
                    if ((r.width > 0 || r.height > 0) && maxW > 0 && maxH > 0) {
                        if (dr <= 0 || db <= 0 || dl >= maxW || dt >= maxH) {
                            return __ravelMarkHidden(el);
                        }
                    }
                }
            } catch (_) {}
        }

        return 'visible';
    }

    function ravelExtractVisibleText(rootEl) {
        if (!rootEl) return '';
        const SKIP = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'HEAD']);
        function walk(node) {
            if (!node) return '';
            if (node.nodeType === 3) {
                const parent = node.parentElement;
                if (parent && ravelElementInkHidden(parent)) {
                    __ravelMarkHidden(parent);
                    return '';
                }
                return node.nodeValue || '';
            }
            if (node.nodeType !== 1) return '';
            const tag = (node.tagName || '').toUpperCase();
            if (SKIP.has(tag)) return '';
            if (node !== rootEl && ravelTextVisibility(node) !== 'visible') return '';
            if (tag === 'BR') return ' ';
            let out = '';
            for (const ch of Array.from(node.childNodes || [])) {
                const piece = walk(ch);
                if (piece) out += (out && !out.endsWith(' ') && !piece.startsWith(' ') ? ' ' : '') + piece;
            }
            return out;
        }
        return ravelStripInvisible(walk(rootEl), false).replace(/\s+/g, ' ').trim();
    }

    function ravelCountHiddenTextElements(rootEl) {
        if (!rootEl) return;
        const SKIP = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'HEAD']);
        let visited = 0;
        const MAX_SCAN = 2500;
        function walk(el) {
            if (!el || el.nodeType !== 1 || visited >= MAX_SCAN) return;
            visited++;
            const tag = (el.tagName || '').toUpperCase();
            if (SKIP.has(tag)) return;
            if (el !== document.body && el !== document.documentElement) {
                if (ravelTextVisibility(el) !== 'visible') return;
                if (ravelElementInkHidden(el)) {
                    for (const cn of Array.from(el.childNodes || [])) {
                        if (cn.nodeType === 3 && (cn.nodeValue || '').trim().length > 0) {
                            __ravelMarkHidden(el);
                            break;
                        }
                    }
                }
            }
            for (const child of Array.from(el.children || [])) {
                walk(child);
                if (visited >= MAX_SCAN) break;
            }
        }
        walk(rootEl);
    }
)RAVEL_VIS_JS"

#if RAVEL_HAS_AK_STRINGVIEW
inline constexpr AK::StringView kRavelTextVisibilityHelperJs = RAVEL_TEXT_VISIBILITY_HELPER_JS ""sv;
#endif

// Shared, side-effect-free, hostile-JS-safe CAPTCHA visibility & target classifier (RAV-11).
// Never mutates __hiddenFiltered and never calls window.String() or String.prototype.toLowerCase().
#define RAVEL_CAPTCHA_DETECT_HELPER_JS R"RAVEL_CAP_JS(
    const __RAVEL_CAP_IFRAME_SRC_RE = /recaptcha|hcaptcha|challenges\.cloudflare\.com|turnstile|arkoselabs|funcaptcha/i;
    const __RAVEL_CAP_IFRAME_TITLE_RE = /recaptcha|hcaptcha|turnstile|cloudflare.*challenge/i;
    const __RAVEL_CAP_INVISIBLE_SRC_RE = /[?&#]size=invisible(?:[&#]|$)/i;
    const __RAVEL_CAP_CLASS_RE = /(?:^|\s)(?:g-recaptcha|h-captcha|cf-turnstile)(?:\s|$)/i;
    const __RAVEL_CAP_ID_RE = /recaptcha|hcaptcha|turnstile/i;
    const __RAVEL_CAP_BADGE_CLASS_RE = /(?:^|\s)grecaptcha-badge(?:\s|$)/i;
    const __RAVEL_CAP_RESP_FIELD_RE = /g-recaptcha-response|h-captcha-response|cf-turnstile-response/i;
    const __RAVEL_CAP_INTERSTITIAL_RE = /just a moment\.\.\.|verify you are human|checking your browser before accessing|attention required!\s*\|\s*cloudflare|are you a robot|complete the security check|please stand by, while we are checking your browser/i;
    const __RAVEL_CAP_SITEKEY_TEXT_RE = /not a robot|verify you are human|captcha|turnstile|cloudflare/i;
    const __RAVEL_CAP_ORDINARY_FIELD_SEL = 'input:not([type="hidden"]):not([type="submit"]):not([type="button"]):not([type="reset"]):not([type="image"]):not([type="checkbox"]):not([type="radio"]),textarea,select,[contenteditable="true"]';
    const __RAVEL_CAP_SKIP_TAGS = /^(?:SCRIPT|STYLE|NOSCRIPT|TEMPLATE|HEAD|META|LINK)$/;
    const __RAVEL_CAP_INVISIBLE_TAGS = /^(?:BUTTON|INPUT|A|FORM|BODY|HTML|MAIN|SECTION|ARTICLE|SCRIPT|STYLE|NOSCRIPT|LINK|META)$/;
    const __RAVEL_CAP_WIDGET_CLASS_SEL = '.g-recaptcha,.h-captcha,.cf-turnstile';
    const __RAVEL_CAP_CANDIDATE_SEL = '.g-recaptcha,.h-captcha,.cf-turnstile,[id*="recaptcha" i],[id*="hcaptcha" i],[id*="turnstile" i],[data-sitekey]';

    function ravelCapStr(v) {
        return '' + (v || '');
    }

    function ravelCapAttr(el, name) {
        if (!el || typeof el.getAttribute !== 'function') return '';
        return ravelCapStr(el.getAttribute(name));
    }

    function ravelCapTag(el) {
        return el ? ravelCapStr(el.tagName) : '';
    }

    function ravelCapFilterOpacity(st) {
        if (!st) return 1.0;
        const filt = ravelCapStr(st.filter || (st.getPropertyValue ? st.getPropertyValue('filter') : ''));
        if (!filt || /^none$/i.test(filt)) return 1.0;
        const matches = filt.match(/opacity\(\s*([^)]+)\s*\)/gi);
        if (!matches) return 1.0;
        let prod = 1.0;
        for (let i = 0; i < matches.length; ++i) {
            const inner = matches[i].slice(8, -1).trim();
            let v = parseFloat(inner);
            if (!Number.isNaN(v)) {
                if (inner.indexOf('%') !== -1) v /= 100;
                prod *= v;
            }
        }
        return prod;
    }

    function ravelCapIsClipped(el, st) {
        if (!el || !st || el === document.body || el === document.documentElement) return false;
        const clipNorm = ravelCapStr(st.clip).replace(/,/g, ' ').replace(/\s+/g, ' ').trim();
        if (/^rect\(\s*0(?:px)?\s+0(?:px)?\s+0(?:px)?\s+0(?:px)?\s*\)$/i.test(clipNorm)) return true;
        const clipPathRaw = ravelCapStr(st.clipPath || (st.getPropertyValue ? st.getPropertyValue('clip-path') : '')).replace(/\s+/g, '');
        if (/inset\((?:50|100)%|circle\(0/i.test(clipPathRaw)) return true;
        return false;
    }

    function ravelCapHasZeroTransform(el, st) {
        if (!el || !st || el === document.body || el === document.documentElement) return false;
        const tr = ravelCapStr(st.transform).trim();
        if (!tr || /^none$/i.test(tr)) return false;
        if (typeof el.getBoundingClientRect === 'function') {
            const cr = el.getBoundingClientRect();
            if (cr && (cr.width <= 0.5 || cr.height <= 0.5)) return true;
        }
        const m2 = /^matrix\(\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^,]+),/i.exec(tr);
        if (m2) {
            const a = parseFloat(m2[1]);
            const b = parseFloat(m2[2]);
            const c = parseFloat(m2[3]);
            const d = parseFloat(m2[4]);
            if (!Number.isNaN(a) && !Number.isNaN(b) && !Number.isNaN(c) && !Number.isNaN(d)) {
                if (Math.abs(a * d - b * c) <= 1e-6) return true;
            }
        }
        return false;
    }

    function ravelCaptchaElVisible(el, minSize) {
        const minPx = (typeof minSize === 'number') ? minSize : 16;
        if (!el || el.nodeType !== 1 || el.isConnected === false) return false;
        const tag = ravelCapTag(el);
        if (__RAVEL_CAP_SKIP_TAGS.test(tag)) return false;
        if (typeof el.getBoundingClientRect !== 'function') return false;
        let rect;
        try {
            rect = el.getBoundingClientRect();
        } catch (_) {
            return false;
        }
        if (!rect || rect.width < minPx || rect.height < minPx) return false;

        let visLeft = rect.left;
        let visTop = rect.top;
        let visRight = rect.right;
        let visBottom = rect.bottom;
        let isFixed = false;
        let opacityProduct = 1.0;
        let cur = el;
        while (cur && cur.nodeType === 1) {
            if (cur.hidden || (cur.hasAttribute && cur.hasAttribute('hidden'))) return false;
            if (cur.inert || (cur.hasAttribute && cur.hasAttribute('inert'))) return false;
            if (ravelCapAttr(cur, 'aria-hidden') === 'true') return false;
            if (typeof getComputedStyle === 'function') {
                try {
                    const st = getComputedStyle(cur);
                    if (st) {
                        const disp = ravelCapStr(st.display);
                        const vis = ravelCapStr(st.visibility);
                        if (/^none$/i.test(disp) || /^(?:hidden|collapse)$/i.test(vis)) return false;
                        const cv = ravelCapStr(st.contentVisibility || (st.getPropertyValue ? st.getPropertyValue('content-visibility') : ''));
                        if (/^hidden$/i.test(cv)) return false;
                        const op = parseFloat(st.opacity);
                        if (!Number.isNaN(op)) {
                            opacityProduct *= op;
                            if (opacityProduct <= 0.05) return false;
                        }
                        opacityProduct *= ravelCapFilterOpacity(st);
                        if (opacityProduct <= 0.05) return false;
                        if (ravelCapIsClipped(cur, st) || ravelCapHasZeroTransform(cur, st)) return false;
                        if (/^fixed$/i.test(ravelCapStr(st.position))) isFixed = true;
                        if (cur !== el && cur !== document.body && cur !== document.documentElement) {
                            const ov = ravelCapStr(st.overflow);
                            const ovX = ravelCapStr(st.overflowX);
                            const ovY = ravelCapStr(st.overflowY);
                            const clipsX = /^(?:hidden|clip)$/i.test(ov) || /^(?:hidden|clip)$/i.test(ovX);
                            const clipsY = /^(?:hidden|clip)$/i.test(ov) || /^(?:hidden|clip)$/i.test(ovY);
                            if (clipsX || clipsY) {
                                const cr = cur.getBoundingClientRect();
                                if (cr) {
                                    if (clipsX) {
                                        if (cr.left > visLeft) visLeft = cr.left;
                                        if (cr.right < visRight) visRight = cr.right;
                                    }
                                    if (clipsY) {
                                        if (cr.top > visTop) visTop = cr.top;
                                        if (cr.bottom < visBottom) visBottom = cr.bottom;
                                    }
                                    if ((visRight - visLeft) < minPx || (visBottom - visTop) < minPx) return false;
                                }
                            }
                        }
                    }
                } catch (_) {}
            }
            if (cur === document.body) break;
            cur = cur.parentElement;
        }

        const vw = window.innerWidth || 0;
        const vh = window.innerHeight || 0;
        if (isFixed && vw > 0 && vh > 0) {
            const fl = Math.max(visLeft, 0);
            const ft = Math.max(visTop, 0);
            const fr = Math.min(visRight, vw);
            const fb = Math.min(visBottom, vh);
            if ((fr - fl) < minPx || (fb - ft) < minPx) return false;
            return true;
        }

        const sx = window.scrollX || window.pageXOffset || 0;
        const sy = window.scrollY || window.pageYOffset || 0;
        const dl = visLeft + sx;
        const dr = visRight + sx;
        const dt = visTop + sy;
        const db = visBottom + sy;
        if (dr <= 0 || db <= 0) return false;
        const de = document.documentElement;
        const bd = document.body;
        const maxW = Math.max(de ? de.scrollWidth : 0, bd ? bd.scrollWidth : 0, vw);
        const maxH = Math.max(de ? de.scrollHeight : 0, bd ? bd.scrollHeight : 0, vh);
        if (maxW > 0 && dl >= maxW) return false;
        if (maxH > 0 && dt >= maxH) return false;
        if (vw > 0 && dl >= Math.max(vw * 3, 4000)) return false;
        return true;
    }

    function ravelIsInsideAny(el, roots) {
        if (!el || !roots || !roots.length) return false;
        for (let i = 0; i < roots.length; ++i) {
            const root = roots[i];
            if (root && (root === el || (typeof root.contains === 'function' && root.contains(el))))
                return true;
        }
        return false;
    }

    function ravelCaptchaVisibleText(root, maxLen, skipRoots) {
        if (!root) return '';
        const limit = (typeof maxLen === 'number' && maxLen > 0) ? maxLen : 4096;
        let out = '';
        function nodeHiddenSelf(el) {
            if (!el || el.nodeType !== 1) return false;
            if (el.hidden || (el.hasAttribute && el.hasAttribute('hidden'))) return true;
            if (el.inert || (el.hasAttribute && el.hasAttribute('inert'))) return true;
            if (ravelCapAttr(el, 'aria-hidden') === 'true') return true;
            if (typeof getComputedStyle === 'function') {
                try {
                    const st = getComputedStyle(el);
                    if (st) {
                        if (/^none$/i.test(ravelCapStr(st.display)) || /^(?:hidden|collapse)$/i.test(ravelCapStr(st.visibility)))
                            return true;
                        const op = parseFloat(st.opacity);
                        if (!Number.isNaN(op) && op <= 0.05) return true;
                    }
                } catch (_) {}
            }
            return false;
        }
        function walk(node) {
            if (!node || out.length >= limit) return;
            if (node.nodeType === 3) {
                const t = ravelCapStr(node.nodeValue).replace(/\s+/g, ' ').trim();
                if (t) {
                    if (out.length > 0) out += ' ';
                    out += t;
                }
                return;
            }
            if (node.nodeType !== 1) return;
            if (skipRoots && skipRoots.length && ravelIsInsideAny(node, skipRoots)) return;
            const tag = ravelCapTag(node);
            if (/^(?:SCRIPT|STYLE|NOSCRIPT|TEMPLATE|HEAD|SVG)$/i.test(tag)) return;
            if (node !== document.body && node !== document.documentElement && nodeHiddenSelf(node)) return;
            const children = node.childNodes || [];
            for (let i = 0; i < children.length; ++i) {
                walk(children[i]);
                if (out.length >= limit) return;
            }
        }
        walk(root);
        return out.length > limit ? out.slice(0, limit) : out;
    }

    function ravelIsInvisibleChallengeEl(el) {
        if (!el || el.nodeType !== 1) return false;
        const tag = ravelCapTag(el);
        if (__RAVEL_CAP_INVISIBLE_TAGS.test(tag)) return true;
        if (/^IFRAME$/i.test(tag)) {
            const src = ravelCapAttr(el, 'src');
            if (__RAVEL_CAP_INVISIBLE_SRC_RE.test(src)) return true;
        }
        let cur = el;
        let depth = 0;
        while (cur && cur.nodeType === 1 && depth < 6) {
            const ds = ravelCapAttr(cur, 'data-size');
            if (/^invisible$/i.test(ds)) return true;
            const cls = ravelCapAttr(cur, 'class');
            if (__RAVEL_CAP_BADGE_CLASS_RE.test(cls)) return true;
            if (cur === document.body) break;
            cur = cur.parentElement;
            ++depth;
        }
        return false;
    }

    function ravelIsCaptchaIframe(el) {
        if (!el || el.nodeType !== 1 || !/^IFRAME$/i.test(ravelCapTag(el))) return false;
        const src = ravelCapAttr(el, 'src');
        const title = ravelCapAttr(el, 'title');
        return __RAVEL_CAP_IFRAME_SRC_RE.test(src) || __RAVEL_CAP_IFRAME_TITLE_RE.test(title);
    }

    function ravelIsCaptchaResponseField(el) {
        if (!el || el.nodeType !== 1) return false;
        const name = ravelCapAttr(el, 'name');
        const id = ravelCapAttr(el, 'id');
        return __RAVEL_CAP_RESP_FIELD_RE.test(name) || __RAVEL_CAP_RESP_FIELD_RE.test(id);
    }

    function ravelContainsOrdinaryFormField(el) {
        if (!el || typeof el.querySelectorAll !== 'function') return false;
        let fields;
        try {
            fields = el.querySelectorAll(__RAVEL_CAP_ORDINARY_FIELD_SEL);
        } catch (_) {
            return false;
        }
        for (let i = 0; i < fields.length; ++i) {
            const f = fields[i];
            if (ravelIsCaptchaResponseField(f)) continue;
            if (ravelCaptchaElVisible(f, 8)) return true;
        }
        return false;
    }

    function ravelContainerHasRenderedContent(el) {
        if (!el || el.nodeType !== 1) return false;
        if (/^IFRAME$/i.test(ravelCapTag(el)) || el.shadowRoot) return true;
        if (typeof el.querySelectorAll === 'function') {
            try {
                const iframes = el.querySelectorAll('iframe');
                for (let i = 0; i < iframes.length; ++i) {
                    const f = iframes[i];
                    if (!ravelIsInvisibleChallengeEl(f) && ravelCaptchaElVisible(f, 16))
                        return true;
                }
                const controls = el.querySelectorAll('input:not([type="hidden"]),button,label,canvas,svg,img,[role="checkbox"],[role="button"]');
                for (let i = 0; i < controls.length; ++i) {
                    const d = controls[i];
                    if (ravelIsCaptchaResponseField(d)) continue;
                    if (ravelCaptchaElVisible(d, 10)) return true;
                }
            } catch (_) {}
        }
        return ravelCaptchaVisibleText(el, 256).length > 0;
    }

    function ravelFindVisibleCaptchaWidgets() {
        const raw = [];
        try {
            const iframes = document.querySelectorAll('iframe');
            for (let i = 0; i < iframes.length; ++i) {
                const f = iframes[i];
                if (!ravelIsCaptchaIframe(f)) continue;
                if (ravelIsInvisibleChallengeEl(f)) continue;
                if (!ravelCaptchaElVisible(f, 16)) continue;
                raw.push(f);
                if (typeof f.closest === 'function') {
                    const wrap = f.closest(__RAVEL_CAP_WIDGET_CLASS_SEL);
                    if (wrap && !ravelIsInvisibleChallengeEl(wrap) && !ravelContainsOrdinaryFormField(wrap) && ravelCaptchaElVisible(wrap, 16)) {
                        raw.push(wrap);
                    }
                }
            }
        } catch (_) {}

        try {
            const cands = document.querySelectorAll(__RAVEL_CAP_CANDIDATE_SEL);
            for (let i = 0; i < cands.length; ++i) {
                const el = cands[i];
                if (ravelIsInvisibleChallengeEl(el)) continue;
                if (ravelContainsOrdinaryFormField(el)) continue;
                const cls = ravelCapAttr(el, 'class');
                const id = ravelCapAttr(el, 'id');
                const hasCapClassOrId = __RAVEL_CAP_CLASS_RE.test(cls) || __RAVEL_CAP_ID_RE.test(id);
                if (!hasCapClassOrId) {
                    let okSitekey = !!el.shadowRoot;
                    if (!okSitekey && typeof el.querySelectorAll === 'function') {
                        const subIframes = el.querySelectorAll('iframe');
                        for (let j = 0; j < subIframes.length; ++j) {
                            if (ravelIsCaptchaIframe(subIframes[j]) && !ravelIsInvisibleChallengeEl(subIframes[j]) && ravelCaptchaElVisible(subIframes[j], 16)) {
                                okSitekey = true;
                                break;
                            }
                        }
                    }
                    if (!okSitekey && __RAVEL_CAP_SITEKEY_TEXT_RE.test(ravelCaptchaVisibleText(el, 256))) {
                        okSitekey = true;
                    }
                    if (!okSitekey) continue;
                }
                if (!ravelCaptchaElVisible(el, 16)) continue;
                if (!ravelContainerHasRenderedContent(el)) continue;
                raw.push(el);
            }
        } catch (_) {}

        const roots = [];
        for (let i = 0; i < raw.length; ++i) {
            const cand = raw[i];
            let covered = false;
            for (let j = 0; j < raw.length; ++j) {
                if (i === j) continue;
                const other = raw[j];
                if (other !== cand && typeof other.contains === 'function' && other.contains(cand)) {
                    covered = true;
                    break;
                }
            }
            if (!covered && roots.indexOf(cand) === -1) roots.push(cand);
        }
        return roots;
    }

    function ravelHasOrdinaryForm(widgets) {
        let challengeForm = null;
        try { challengeForm = document.getElementById('challenge-form'); } catch (_) {}
        let fields;
        try {
            fields = document.querySelectorAll(__RAVEL_CAP_ORDINARY_FIELD_SEL);
        } catch (_) {
            return false;
        }
        for (let i = 0; i < fields.length; ++i) {
            const f = fields[i];
            if (ravelIsCaptchaResponseField(f)) continue;
            if (ravelIsInsideAny(f, widgets)) continue;
            if (challengeForm && (f === challengeForm || (typeof challengeForm.contains === 'function' && challengeForm.contains(f)))) continue;
            if (ravelCaptchaElVisible(f, 8)) return true;
        }
        return false;
    }

    function ravelDetectCaptchaState() {
        try {
            const widgets = ravelFindVisibleCaptchaWidgets();
            const hasForm = ravelHasOrdinaryForm(widgets);

            const interstitialIds = ['cf-challenge-running', 'challenge-running', 'challenge-form'];
            for (let i = 0; i < interstitialIds.length; ++i) {
                const el = document.getElementById(interstitialIds[i]);
                if (el && (ravelCaptchaElVisible(el, 1) || ravelCaptchaVisibleText(el, 256).length > 0)) {
                    if (!hasForm) return { state: 'interstitial', widgets };
                }
            }

            const titleText = ravelCapStr(document.title);
            const bodyText = ravelCaptchaVisibleText(document.body, 4096);
            if (!hasForm && ((__RAVEL_CAP_INTERSTITIAL_RE.test(titleText) && bodyText.length < 1500)
                || (__RAVEL_CAP_INTERSTITIAL_RE.test(bodyText) && bodyText.length < 1200))) {
                return { state: 'interstitial', widgets };
            }

            if (widgets.length > 0) {
                if (!hasForm && ravelCaptchaVisibleText(document.body, 4096, widgets).length < 500) {
                    return { state: 'interstitial', widgets };
                }
                return { state: 'widget', widgets };
            }
            return { state: 'none', widgets: [] };
        } catch (_) {
            return { state: 'none', widgets: [] };
        }
    }

    function ravelIsCaptchaTarget(el, widgets) {
        if (!el || el.nodeType !== 1) return false;
        if (ravelIsInsideAny(el, widgets)) return true;
        if (ravelIsCaptchaIframe(el) && !ravelIsInvisibleChallengeEl(el)) return true;
        if (ravelIsCaptchaResponseField(el)) return true;
        const tag = ravelCapTag(el);
        if (/^LABEL$/i.test(tag)) {
            const forId = ravelCapAttr(el, 'for').trim();
            if (forId) {
                try {
                    const targetEl = document.getElementById(forId);
                    if (targetEl && ravelIsInsideAny(targetEl, widgets)) return true;
                } catch (_) {}
            }
        }
        const cls = ravelCapAttr(el, 'class');
        if (__RAVEL_CAP_CLASS_RE.test(cls) && !ravelIsInvisibleChallengeEl(el)) return true;
        return false;
    }
)RAVEL_CAP_JS"

#if RAVEL_HAS_AK_STRINGVIEW
inline constexpr AK::StringView kRavelCaptchaDetectHelperJs = RAVEL_CAPTCHA_DETECT_HELPER_JS ""sv;

// Shared read-only DOM-to-Markdown readability extractor used by both HeadlessRunner (RAV-10)
// and live-shell AuthReadService (RAV-37) so Markdown output is identical across both paths.
inline constexpr AK::StringView kMarkdownExtractScript =
    R"RAVEL_JS(
(() => {
    const SKIP_TAGS = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'CANVAS', 'IFRAME', 'OBJECT', 'EMBED', 'HEAD']);
    const BLOCK_TAGS = new Set(['P', 'DIV', 'SECTION', 'ARTICLE', 'MAIN', 'HEADER', 'FOOTER', 'ASIDE', 'NAV', 'FIGURE', 'FIGCAPTION', 'ADDRESS', 'DETAILS']);
)RAVEL_JS"
    RAVEL_TEXT_VISIBILITY_HELPER_JS
    R"RAVEL_JS(
    function isHidden(el) {
        if (!el || el.nodeType !== 1) return false;
        return ravelTextVisibility(el) !== 'visible';
    }

    function collapseInline(text) {
        return String(text || '').replace(/\s+/g, ' ');
    }

    function textNodeValue(node) {
        const parent = node && node.parentElement;
        if (parent && ravelElementInkHidden(parent)) {
            __ravelMarkHidden(parent);
            return '';
        }
        return node.nodeValue || '';
    }

    function renderInline(node) {
        if (!node) return '';
        if (node.nodeType === 3) {
            return collapseInline(textNodeValue(node));
        }
        if (node.nodeType !== 1) return '';
        const tag = (node.tagName || '').toUpperCase();
        if (SKIP_TAGS.has(tag) || isHidden(node)) return '';

        if (tag === 'BR') return '\n';
        if (tag === 'IMG') {
            const alt = ravelStripInvisible(node.getAttribute('alt') || '', false);
            return alt ? `![${alt}]` : '';
        }
        if (tag === 'CODE') {
            const txt = ravelExtractVisibleText(node);
            return txt ? '`' + txt.replace(/`/g, '\\`') + '`' : '';
        }
        if (tag === 'A') {
            const inner = Array.from(node.childNodes).map(renderInline).join('').trim();
            const rawHref = (node.getAttribute('href') || '').trim();
            const resolvedHref = ravelSanitizeHref(node.href || rawHref || '');
            if (!inner) return '';
            if (!resolvedHref || /^javascript:/i.test(rawHref)) return inner;
            return `[${inner}](${resolvedHref})`;
        }
        if (tag === 'STRONG' || tag === 'B') {
            const inner = Array.from(node.childNodes).map(renderInline).join('').trim();
            return inner ? `**${inner}**` : '';
        }
        if (tag === 'EM' || tag === 'I') {
            const inner = Array.from(node.childNodes).map(renderInline).join('').trim();
            return inner ? `*${inner}*` : '';
        }

        return Array.from(node.childNodes).map(renderInline).join('');
    }

    function renderPlainInline(node) {
        if (!node) return '';
        if (node.nodeType === 3) {
            return collapseInline(textNodeValue(node));
        }
        if (node.nodeType !== 1) return '';
        const tag = (node.tagName || '').toUpperCase();
        if (SKIP_TAGS.has(tag) || isHidden(node)) return '';
        if (tag === 'BR') return '\n';
        if (tag === 'IMG') {
            return ravelStripInvisible(node.getAttribute('alt') || '', false);
        }
        return Array.from(node.childNodes).map(renderPlainInline).join('');
    }

    function renderList(listEl, depth) {
        const ordered = (listEl.tagName || '').toUpperCase() === 'OL';
        const indent = '  '.repeat(depth);
        let index = 1;
        const lines = [];
        for (const child of Array.from(listEl.children || [])) {
            if ((child.tagName || '').toUpperCase() !== 'LI' || isHidden(child)) continue;
            const nested = [];
            const inlineParts = [];
            for (const itemChild of Array.from(child.childNodes)) {
                if (itemChild.nodeType === 1) {
                    const ctag = (itemChild.tagName || '').toUpperCase();
                    if (ctag === 'UL' || ctag === 'OL') {
                        const sub = renderList(itemChild, depth + 1);
                        if (sub) nested.push(sub);
                        continue;
                    }
                }
                inlineParts.push(renderInline(itemChild));
            }
            const text = inlineParts.join('').replace(/[ \t]+/g, ' ').trim();
            const bullet = ordered ? `${index++}. ` : '- ';
            if (text) lines.push(`${indent}${bullet}${text}`);
            for (const sub of nested) lines.push(sub);
        }
        return lines.join('\n');
    }

    function renderTable(tableEl) {
        const rows = [];
        const trs = tableEl.querySelectorAll('tr');
        for (const tr of Array.from(trs)) {
            if (isHidden(tr)) continue;
            const cells = Array.from(tr.children)
                .filter(c => {
                    const t = (c.tagName || '').toUpperCase();
                    return (t === 'TH' || t === 'TD') && !isHidden(c);
                })
                .map(c => renderInline(c).replace(/[ \t]+/g, ' ').replace(/\|/g, '\\|').trim());
            if (cells.length > 0) rows.push('| ' + cells.join(' | ') + ' |');
        }
        if (rows.length >= 2) {
            const colCount = rows[0].split('|').length - 2;
            const sep = '| ' + Array(Math.max(1, colCount)).fill('---').join(' | ') + ' |';
            rows.splice(1, 0, sep);
        }
        return rows.join('\n');
    }

    function renderPreText(node) {
        if (!node) return '';
        if (node.nodeType === 3) return textNodeValue(node);
        if (node.nodeType !== 1) return '';
        const tag = (node.tagName || '').toUpperCase();
        if (SKIP_TAGS.has(tag) || isHidden(node)) return '';
        if (tag === 'BR') return '\n';
        return Array.from(node.childNodes).map(renderPreText).join('');
    }

    function renderBlock(node) {
        if (!node) return '';
        if (node.nodeType === 3) {
            return collapseInline(textNodeValue(node)).trim();
        }
        if (node.nodeType !== 1) return '';
        const tag = (node.tagName || '').toUpperCase();
        if (SKIP_TAGS.has(tag) || isHidden(node)) return '';

        if (/^H[1-6]$/.test(tag)) {
            const level = Number(tag.slice(1));
            const text = Array.from(node.childNodes).map(renderInline).join('').replace(/[ \t]+/g, ' ').trim();
            return text ? `${'#'.repeat(level)} ${text}` : '';
        }
        if (tag === 'PRE') {
            const code = ravelStripInvisible(renderPreText(node), true)
                .replace(/\r\n/g, '\n')
                .replace(/^\n+|\n+$/g, '');
            return code ? '```\n' + code + '\n```' : '';
        }
        if (tag === 'BLOCKQUOTE') {
            const inner = renderChildrenBlocks(node);
            if (!inner) return '';
            return inner.split('\n').map(l => (l ? `> ${l}` : '>')).join('\n');
        }
        if (tag === 'UL' || tag === 'OL') {
            return renderList(node, 0);
        }
        if (tag === 'TABLE') {
            return renderTable(node);
        }
        if (tag === 'HR') {
            return '---';
        }
        if (tag === 'P') {
            return Array.from(node.childNodes).map(renderInline).join('').replace(/[ \t]+/g, ' ').trim();
        }
        if (BLOCK_TAGS.has(tag) || tag === 'BODY' || tag === 'HTML') {
            return renderChildrenBlocks(node);
        }
        return renderInline(node).replace(/[ \t]+/g, ' ').trim();
    }

    function renderPlainBlock(node) {
        if (!node) return '';
        if (node.nodeType === 3) {
            return collapseInline(textNodeValue(node)).trim();
        }
        if (node.nodeType !== 1) return '';
        const tag = (node.tagName || '').toUpperCase();
        if (SKIP_TAGS.has(tag) || isHidden(node)) return '';

        if (tag === 'PRE') {
            return ravelStripInvisible(renderPreText(node), true).replace(/\r\n/g, '\n').trim();
        }
        if (BLOCK_TAGS.has(tag) || tag === 'BODY' || tag === 'HTML' || tag === 'BLOCKQUOTE' || tag === 'UL' || tag === 'OL' || tag === 'LI' || tag === 'TABLE' || tag === 'TR' || /^H[1-6]$/.test(tag)) {
            const blocks = [];
            let inlineBuf = '';
            const flush = () => {
                const cleaned = inlineBuf.replace(/[ \t]+/g, ' ').replace(/ *\n */g, '\n').trim();
                if (cleaned) blocks.push(cleaned);
                inlineBuf = '';
            };
            for (const child of Array.from(node.childNodes)) {
                if (child.nodeType === 3) {
                    inlineBuf += collapseInline(textNodeValue(child));
                    continue;
                }
                if (child.nodeType !== 1) continue;
                const ctag = (child.tagName || '').toUpperCase();
                if (SKIP_TAGS.has(ctag) || isHidden(child)) continue;
                const isBlk = BLOCK_TAGS.has(ctag) || /^H[1-6]$/.test(ctag) || ctag === 'PRE' || ctag === 'BLOCKQUOTE' || ctag === 'UL' || ctag === 'OL' || ctag === 'LI' || ctag === 'TABLE' || ctag === 'TR' || hasBlockDescendant(child);
                if (isBlk) {
                    flush();
                    const sub = renderPlainBlock(child);
                    if (sub) blocks.push(sub);
                } else {
                    inlineBuf += renderPlainInline(child);
                }
            }
            flush();
            return blocks.join('\n\n');
        }
        return renderPlainInline(node).replace(/[ \t]+/g, ' ').trim();
    }

    function hasBlockDescendant(el) {
        for (const child of Array.from(el.children || [])) {
            const t = (child.tagName || '').toUpperCase();
            if (BLOCK_TAGS.has(t) || /^H[1-6]$/.test(t) || t === 'PRE' || t === 'BLOCKQUOTE' || t === 'UL' || t === 'OL' || t === 'TABLE' || t === 'HR') {
                return true;
            }
        }
        return false;
    }

    function renderChildrenBlocks(parent) {
        const blocks = [];
        let inlineBuf = '';
        const flushInline = () => {
            const cleaned = inlineBuf.replace(/[ \t]+/g, ' ').replace(/ *\n */g, '\n').trim();
            if (cleaned) blocks.push(cleaned);
            inlineBuf = '';
        };

        for (const child of Array.from(parent.childNodes)) {
            if (child.nodeType === 3) {
                inlineBuf += collapseInline(textNodeValue(child));
                continue;
            }
            if (child.nodeType !== 1) continue;
            const tag = (child.tagName || '').toUpperCase();
            if (SKIP_TAGS.has(tag) || isHidden(child)) continue;

            const isBlock = BLOCK_TAGS.has(tag) || /^H[1-6]$/.test(tag) || tag === 'PRE' || tag === 'BLOCKQUOTE' || tag === 'UL' || tag === 'OL' || tag === 'TABLE' || tag === 'HR' || hasBlockDescendant(child);
            if (isBlock) {
                flushInline();
                const rendered = renderBlock(child);
                if (rendered) blocks.push(rendered);
            } else {
                inlineBuf += renderInline(child);
            }
        }
        flushInline();
        return blocks.join('\n\n');
    }

    const root = document.body || document.documentElement;
    let markdown = root ? renderBlock(root) : '';
    markdown = ravelStripInvisible(markdown, true).replace(/\r\n/g, '\n').replace(/\n{3,}/g, '\n\n').trim();
    let text = root ? renderPlainBlock(root) : '';
    text = ravelStripInvisible(text, true).replace(/\r\n/g, '\n').replace(/\n{3,}/g, '\n\n').trim();

    let title = ravelStripInvisible(document.title || '', false);
    if (title.length > 300) title = title.slice(0, 300);

    return JSON.stringify({
        title,
        markdown,
        text,
        hidden_text_filtered: __hiddenFiltered,
    });
})()
)RAVEL_JS"sv;
#endif

// Read-only structured article extractor for Native Reader Mode (RAV-45).
// Reuses RAVEL_TEXT_VISIBILITY_HELPER_JS (RAV-37/42 hidden-text & prompt-injection rules).
// Placeholders %EXPECTED_ORIGIN% and %EMB% are substituted by ReaderExtractor::buildExtractScript().
// Treated as UNTRUSTED data by C++ ReaderExtractor::parse().
#define RAVEL_READER_EXTRACT_SCRIPT_TEMPLATE \
    R"RAVEL_READER_JS(
(() => {
    try {
        const proto = (typeof location === 'object' && location && typeof location.protocol === 'string')
            ? location.protocol.toLowerCase()
            : '';
        if (proto !== 'http:' && proto !== 'https:') {
            return JSON.stringify({ v: 1, ok: false, reason: 'not-web' });
        }
    } catch (_) {
        return JSON.stringify({ v: 1, ok: false, reason: 'not-web' });
    }
    const EXPECTED_ORIGIN = %EXPECTED_ORIGIN%;
    const EMBEDDED = (() => {
        try {
            if (EXPECTED_ORIGIN && typeof location !== 'undefined' && location.origin !== EXPECTED_ORIGIN)
                return null;
            return %EMB%;
        } catch (_) {
            return null;
        }
    })();
)RAVEL_READER_JS" \
    RAVEL_TEXT_VISIBILITY_HELPER_JS \
    R"RAVEL_READER_JS(
    const nowMs = () => (typeof performance !== 'undefined' && typeof performance.now === 'function')
        ? performance.now()
        : Date.now();
    const T0 = nowMs();
    const DEADLINE = T0 + 900;
    const MAX_ELEMENTS = 20000;
    const MAX_BLOCKS = 2500;
    const MAX_CHARS = 300000;
    const MAX_SERIALIZED = 1500000;
    let visited = 0;
    let truncated = false;
    let totalChars = 0;

    function budgetOk() {
        if (visited >= MAX_ELEMENTS) {
            truncated = true;
            return false;
        }
        if ((visited & 63) === 0 && nowMs() > DEADLINE) {
            truncated = true;
            return false;
        }
        return true;
    }

    const __visCache = (typeof WeakMap === 'function') ? new WeakMap() : null;
    function isShown(el) {
        if (!el || el.nodeType !== 1) return false;
        if (__visCache && __visCache.has(el)) return __visCache.get(el);
        const shown = ravelTextVisibility(el) === 'visible';
        if (__visCache) __visCache.set(el, shown);
        return shown;
    }

    const SKIP_SUBTREE = new Set([
        'SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'CANVAS', 'IFRAME',
        'OBJECT', 'EMBED', 'VIDEO', 'AUDIO', 'FORM', 'BUTTON', 'INPUT',
        'SELECT', 'TEXTAREA', 'NAV', 'ASIDE', 'FOOTER', 'DIALOG', 'MENU'
    ]);
    const SKIP_ROLES = new Set([
        'navigation', 'complementary', 'banner', 'contentinfo', 'dialog', 'alertdialog', 'search'
    ]);
    const NEG_RE = /comment|meta|footer|footnote|nav|menu|sidebar|sponsor|ad-|advert|promo|related|share|social|subscribe|newsletter|cookie|consent|banner|popup|modal|breadcrumb|pagination|widget/i;
    const POS_RE = /article|body|content|entry|main|page|post|text|blog|story|prose/i;
    const CHROME_RE = /cookie|consent|share|social|newsletter|subscribe|promo|advert|sponsor/i;
    const WIKI_SKIP_SEL = '.mw-editsection, sup.reference, .reference, .navbox, .vertical-navbox, .metadata, .noprint, #toc, .toc, .mw-jump-link, .shortdescription';
    const BLOCK_TAGS = new Set([
        'P', 'DIV', 'SECTION', 'ARTICLE', 'MAIN', 'HEADER', 'FOOTER', 'ASIDE', 'NAV',
        'BLOCKQUOTE', 'PRE', 'UL', 'OL', 'LI', 'TABLE', 'THEAD', 'TBODY', 'TFOOT', 'TR',
        'HR', 'FIGURE', 'FIGCAPTION', 'H1', 'H2', 'H3', 'H4', 'H5', 'H6', 'ADDRESS', 'DETAILS', 'DL', 'DT', 'DD'
    ]);

    function classIdStr(el) {
        if (!el || el.nodeType !== 1) return '';
        const cn = (typeof el.className === 'string') ? el.className : '';
        const id = (typeof el.id === 'string') ? el.id : '';
        return cn + ' ' + id;
    }

    function matchesWikiSkip(el) {
        try {
            return !!(el && typeof el.matches === 'function' && el.matches(WIKI_SKIP_SEL));
        } catch (_) {
            return false;
        }
    }

    function fastTextLen(el) {
        if (!el) return 0;
        const raw = (el.innerText || el.textContent || '').replace(/\s+/g, ' ').trim();
        return raw.length;
    }

    function linkDensity(el) {
        if (!el || el.nodeType !== 1) return 0;
        const total = fastTextLen(el);
        if (total <= 0) return 0;
        let linkLen = 0;
        const links = el.querySelectorAll ? el.querySelectorAll('a') : [];
        const lim = Math.min(links.length, 300);
        for (let i = 0; i < lim; i++) {
            linkLen += fastTextLen(links[i]);
        }
        return Math.min(1, linkLen / total);
    }

    function isSkippedElement(el, rootWinner) {
        if (!el || el.nodeType !== 1) return true;
        const tag = (el.tagName || '').toUpperCase();
        if (SKIP_SUBTREE.has(tag)) return true;
        if (el !== rootWinner && tag === 'HEADER') return true;
        if (el.hidden || (el.hasAttribute && el.hasAttribute('hidden'))) {
            __ravelMarkHidden(el);
            return true;
        }
        if (el.getAttribute && el.getAttribute('aria-hidden') === 'true') {
            __ravelMarkHidden(el);
            return true;
        }
        const role = (el.getAttribute && el.getAttribute('role') || '').trim().toLowerCase();
        if (role && SKIP_ROLES.has(role)) return true;
        if (matchesWikiSkip(el)) return true;
        if (!isShown(el)) return true;
        if (el !== rootWinner) {
            const cid = classIdStr(el);
            if (cid && NEG_RE.test(cid)) {
                const ld = linkDensity(el);
                if (ld > 0.5) return true;
                if (CHROME_RE.test(cid)) {
                    const tlen = fastTextLen(el);
                    if (tlen < 500 || (el.querySelector && el.querySelector('button, input, form'))) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    function pickExplicitCandidate() {
        const selectors = [
            '[itemprop="articleBody"]',
            'article',
            '.mw-parser-output',
            '[role="main"] article',
            'main article',
            '.post-content, .entry-content, .article-body, .article-content, .story-body, .post-body, .markup',
            '[role="main"]',
            'main'
        ];
        for (const sel of selectors) {
            let nodes = [];
            try { nodes = Array.from(document.querySelectorAll(sel)); } catch (_) { nodes = []; }
            let best = null;
            let bestLen = 0;
            for (const n of nodes) {
                if (!n || !isShown(n)) continue;
                const len = fastTextLen(n);
                if (len > bestLen) {
                    best = n;
                    bestLen = len;
                }
            }
            if (best && bestLen > 0) return { el: best, len: bestLen };
        }
        return null;
    }

    function pickScoredCandidate() {
        const body = document.body;
        if (!body) return null;
        const scores = new Map();
        const addScore = (el, delta) => {
            if (!el || el.nodeType !== 1) return;
            const tag = (el.tagName || '').toUpperCase();
            if (tag === 'HTML') return;
            scores.set(el, (scores.get(el) || 0) + delta);
        };
        let paras = [];
        try { paras = Array.from(body.querySelectorAll('p, pre, blockquote')); } catch (_) { paras = []; }
        for (const p of paras) {
            visited++;
            if (!budgetOk()) break;
            if (!isShown(p)) continue;
            const txt = (p.textContent || '').replace(/\s+/g, ' ').trim();
            if (txt.length < 25) continue;
            const commas = (txt.match(/[,，]/g) || []).length;
            const s = 1 + commas + Math.min(3, Math.floor(txt.length / 100));
            const parent = p.parentElement;
            if (parent) {
                addScore(parent, s);
                if (parent.parentElement) addScore(parent.parentElement, s / 2);
            }
        }
        let best = null;
        let bestScore = -Infinity;
        for (const [el, rawScore] of scores.entries()) {
            let adj = rawScore;
            const cid = classIdStr(el);
            if (cid && NEG_RE.test(cid)) adj -= 25;
            if (cid && POS_RE.test(cid)) adj += 25;
            const finalScore = adj * (1 - linkDensity(el));
            if (finalScore > bestScore) {
                bestScore = finalScore;
                best = el;
            }
        }
        return best ? { el: best, len: fastTextLen(best) } : null;
    }

    const explicitCand = pickExplicitCandidate();
    const scoredCand = pickScoredCandidate();
    let winner = null;
    let winnerLen = 0;
    if (explicitCand && (!scoredCand || explicitCand.len >= 0.7 * scoredCand.len)) {
        winner = explicitCand.el;
        winnerLen = explicitCand.len;
    } else if (scoredCand) {
        winner = scoredCand.el;
        winnerLen = scoredCand.len;
    }

    if (!winner || winnerLen < 200) {
        return JSON.stringify({
            v: 1,
            ok: false,
            reason: 'not-article',
            stats: { elements: visited, ms: Math.round(nowMs() - T0), hidden: __hiddenFiltered, truncated }
        });
    }

    function metaContent(sel) {
        try {
            const m = document.querySelector(sel);
            return m ? ravelStripInvisible(m.getAttribute('content') || '', false) : '';
        } catch (_) {
            return '';
        }
    }

    let site = metaContent('meta[property="og:site_name"]');
    if (!site && typeof location !== 'undefined' && location.hostname) {
        site = String(location.hostname).replace(/^www\./i, '');
    }

    function firstVisibleText(root, sel) {
        try {
            const list = root.querySelectorAll(sel);
            for (const el of Array.from(list)) {
                if (isShown(el)) {
                    const t = ravelExtractVisibleText(el);
                    if (t) return t;
                }
            }
        } catch (_) {}
        return '';
    }

    let title = metaContent('meta[property="og:title"]');
    if (!title) title = firstVisibleText(winner, 'h1');
    if (!title) title = firstVisibleText(document, 'h1');
    if (!title) {
        title = ravelStripInvisible(document.title || '', false);
        if (title && site) {
            const seps = [' | ', ' — ', ' – ', ' - '];
            for (const sep of seps) {
                const idx = title.lastIndexOf(sep);
                if (idx > 0) {
                    const tail = title.slice(idx + sep.length).trim();
                    if (tail.toLowerCase() === site.toLowerCase()) {
                        title = title.slice(0, idx).trim();
                        break;
                    }
                }
            }
        }
    }

    const bylineSel = '[rel="author"], [itemprop="author"] [itemprop="name"], [itemprop="author"], .byline, .author, .p-author';
    let byline = firstVisibleText(winner, bylineSel) || firstVisibleText(document, bylineSel) || metaContent('meta[name="author"]');

    let published = metaContent('meta[property="article:published_time"]');
    if (!published) {
        try {
            const tEl = winner.querySelector('time[datetime]') || document.querySelector('time[datetime]');
            if (tEl) published = ravelStripInvisible(tEl.getAttribute('datetime') || '', false);
        } catch (_) {}
    }

    const lang = (document.documentElement && document.documentElement.lang) ? String(document.documentElement.lang) : '';
    let dir = (document.documentElement && document.documentElement.dir) ? String(document.documentElement.dir) : '';
    if (!dir && typeof getComputedStyle === 'function') {
        try { dir = getComputedStyle(winner).direction || ''; } catch (_) {}
    }

    function sanitizeReaderLink(anchorEl) {
        const rawAttr = (anchorEl.getAttribute('href') || '').trim();
        if (!rawAttr || rawAttr.startsWith('#')) return '';
        if (/^(?:javascript|data|file|ravel|vbscript|blob|about):/i.test(rawAttr)) return '';
        try {
            const u = new URL(rawAttr, location.href);
            if (u.protocol !== 'http:' && u.protocol !== 'https:') return '';
            if (u.username || u.password) return '';
            // Anchor-only link pointing to the same document + #fragment -> plain text in v1.
            if (u.hash && u.origin === location.origin && u.pathname === location.pathname && u.search === location.search) {
                return '';
            }
            const clean = ravelSanitizeHref(u.href);
            return /^https?:/i.test(clean) ? clean : '';
        } catch (_) {
            return '';
        }
    }

    function sanitizeReaderImgSrc(imgEl) {
        const raw = (imgEl.currentSrc || imgEl.getAttribute('src') || imgEl.src || '').trim();
        if (!raw || /^(?:javascript|data|file|ravel|vbscript|blob|about):/i.test(raw)) return '';
        try {
            const u = new URL(raw, location.href);
            if (u.protocol !== 'http:' && u.protocol !== 'https:') return '';
            if (u.username || u.password) return '';
            return u.href;
        } catch (_) {
            return '';
        }
    }

    function isTinyImage(imgEl) {
        if (!imgEl) return true;
        const nw = Number(imgEl.naturalWidth) || 0;
        const nh = Number(imgEl.naturalHeight) || 0;
        if (nw > 0 && nh > 0) {
            if (nw < 64 || nh < 64) return true;
            if (typeof imgEl.getBoundingClientRect === 'function') {
                try {
                    const r = imgEl.getBoundingClientRect();
                    if (r && r.width > 0 && r.height > 0 && (r.width < 64 || r.height < 64)) return true;
                } catch (_) {}
            }
        }
        const aw = parseInt(imgEl.getAttribute('width') || '', 10);
        const ah = parseInt(imgEl.getAttribute('height') || '', 10);
        if ((aw > 0 && aw < 64) || (ah > 0 && ah < 64)) return true;
        return false;
    }

    function mergeAndTrimRuns(rawRuns) {
        const merged = [];
        for (const r of rawRuns) {
            if (!r || !r.x) continue;
            if (r.x === '\n') {
                if (merged.length > 0 && merged[merged.length - 1].x !== '\n') {
                    merged.push({ x: '\n' });
                }
                continue;
            }
            const prev = merged.length > 0 ? merged[merged.length - 1] : null;
            if (prev && prev.x !== '\n' && !!prev.b === !!r.b && !!prev.i === !!r.i && !!prev.c === !!r.c && (prev.h || '') === (r.h || '')) {
                prev.x += r.x;
            } else {
                const item = { x: r.x };
                if (r.b) item.b = 1;
                if (r.i) item.i = 1;
                if (r.c) item.c = 1;
                if (r.h) item.h = r.h;
                merged.push(item);
            }
        }
        while (merged.length > 0) {
            if (merged[0].x === '\n') { merged.shift(); continue; }
            merged[0].x = merged[0].x.replace(/^\s+/, '');
            if (!merged[0].x) merged.shift();
            else break;
        }
        while (merged.length > 0) {
            const last = merged[merged.length - 1];
            if (last.x === '\n') { merged.pop(); continue; }
            last.x = last.x.replace(/\s+$/, '');
            if (!last.x) merged.pop();
            else break;
        }
        return merged;
    }

    function runsPlainText(runs) {
        let s = '';
        for (const r of runs) s += r.x;
        return s.replace(/\s+/g, ' ').trim();
    }

    function collectRuns(node, style, outRuns) {
        if (!node || !budgetOk() || outRuns.length >= 200) return;
        if (node.nodeType === 3) {
            const parent = node.parentElement;
            if (parent && ravelElementInkHidden(parent)) {
                __ravelMarkHidden(parent);
                return;
            }
            const collapsed = String(node.nodeValue || '').replace(/\s+/g, ' ');
            if (collapsed) {
                outRuns.push({ x: collapsed, b: style.b, i: style.i, c: style.c, h: style.h });
            }
            return;
        }
        if (node.nodeType !== 1) return;
        visited++;
        if (!budgetOk()) return;
        const tag = (node.tagName || '').toUpperCase();
        if (SKIP_SUBTREE.has(tag) || tag === 'IMG') return;
        if (matchesWikiSkip(node)) return;
        if (node.hidden || (node.hasAttribute && node.hasAttribute('hidden')) || (node.getAttribute && node.getAttribute('aria-hidden') === 'true')) {
            __ravelMarkHidden(node);
            return;
        }
        if (tag === 'A' || (node.hasAttribute && (node.hasAttribute('style') || node.hasAttribute('class')))) {
            if (!isShown(node)) return;
        }
        if (tag === 'BR') {
            outRuns.push({ x: '\n' });
            return;
        }
        const nextStyle = {
            b: style.b || tag === 'STRONG' || tag === 'B',
            i: style.i || tag === 'EM' || tag === 'I' || tag === 'CITE',
            c: style.c || tag === 'CODE' || tag === 'KBD' || tag === 'SAMP' || tag === 'TT',
            h: style.h
        };
        if (tag === 'A' && node.hasAttribute && node.hasAttribute('href')) {
            const h = sanitizeReaderLink(node);
            if (h) nextStyle.h = h;
        }
        for (const ch of Array.from(node.childNodes || [])) {
            collectRuns(ch, nextStyle, outRuns);
            if (outRuns.length >= 200 || !budgetOk()) break;
        }
    }

    function hasBlockChildren(el) {
        for (const ch of Array.from(el.children || [])) {
            const t = (ch.tagName || '').toUpperCase();
            if (BLOCK_TAGS.has(t)) return true;
        }
        return false;
    }

    const blocks = [];
    let droppedTitleH1 = false;
    const normTitle = title.replace(/\s+/g, ' ').trim().toLowerCase();

    function pushBlock(blk, charLen) {
        if (blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
            truncated = true;
            return false;
        }
        blocks.push(blk);
        totalChars += charLen;
        return true;
    }

    function walkList(listEl, depth) {
        const ordered = (listEl.tagName || '').toUpperCase() === 'OL';
        let num = parseInt(listEl.getAttribute('start') || '1', 10);
        if (Number.isNaN(num) || num < 1) num = 1;
        const clampedDepth = Math.min(3, depth);
        for (const child of Array.from(listEl.children || [])) {
            visited++;
            if (!budgetOk() || blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
                truncated = true;
                return;
            }
            const ctag = (child.tagName || '').toUpperCase();
            if (ctag !== 'LI' || isSkippedElement(child, winner)) continue;
            const rawVal = child.getAttribute('value');
            if (ordered && rawVal) {
                const parsedVal = parseInt(rawVal, 10);
                if (!Number.isNaN(parsedVal) && parsedVal >= 1) num = parsedVal;
            }
            const nestedLists = [];
            const rawRuns = [];
            for (const sub of Array.from(child.childNodes || [])) {
                if (sub.nodeType === 1) {
                    const stag = (sub.tagName || '').toUpperCase();
                    if (stag === 'UL' || stag === 'OL') {
                        nestedLists.push(sub);
                        continue;
                    }
                }
                collectRuns(sub, { b: false, i: false, c: false, h: '' }, rawRuns);
            }
            const runs = mergeAndTrimRuns(rawRuns);
            const curNum = num++;
            if (runs.length > 0) {
                const plain = runsPlainText(runs);
                if (plain) {
                    pushBlock({ t: 'li', o: ordered ? 1 : 0, d: clampedDepth, n: curNum, r: runs }, plain.length);
                }
            }
            for (const nl of nestedLists) {
                if (!isSkippedElement(nl, winner)) walkList(nl, depth + 1);
            }
        }
    }

    function walkTable(tableEl) {
        const role = (tableEl.getAttribute('role') || '').trim().toLowerCase();
        if (role === 'presentation' || role === 'none') return;
        if (tableEl.querySelector && tableEl.querySelector('table')) return;
        const allRows = Array.from(tableEl.querySelectorAll('tr'));
        let totalCells = 0;
        const visibleRows = [];
        for (const tr of allRows) {
            if (visibleRows.length >= 60) break;
            if (!isShown(tr)) continue;
            const cells = Array.from(tr.children || []).filter(c => {
                const ct = (c.tagName || '').toUpperCase();
                return (ct === 'TH' || ct === 'TD') && isShown(c);
            });
            if (cells.length === 0) continue;
            totalCells += cells.length;
            visibleRows.push({ tr, cells: cells.slice(0, 8) });
        }
        if (totalCells <= 1) return;
        for (const row of visibleRows) {
            if (!budgetOk() || blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
                truncated = true;
                return;
            }
            const parentTag = row.tr.parentElement ? (row.tr.parentElement.tagName || '').toUpperCase() : '';
            const allTh = row.cells.every(c => (c.tagName || '').toUpperCase() === 'TH');
            const isHd = parentTag === 'THEAD' || allTh;
            const cellRuns = [];
            let rowChars = 0;
            for (const c of row.cells) {
                const rr = [];
                collectRuns(c, { b: false, i: false, c: false, h: '' }, rr);
                const merged = mergeAndTrimRuns(rr);
                rowChars += runsPlainText(merged).length;
                cellRuns.push(merged);
            }
            if (rowChars > 0) {
                pushBlock({ t: 'tr', hd: isHd ? 1 : 0, c: cellRuns }, rowChars);
            }
        }
    }

    function emitFigure(figEl, imgEl) {
        if (imgEl && isTinyImage(imgEl)) return;
        const src = imgEl ? sanitizeReaderImgSrc(imgEl) : '';
        const alt = imgEl ? ravelStripInvisible(imgEl.getAttribute('alt') || '', false) : '';
        let cap = '';
        if (figEl) {
            const fc = figEl.querySelector ? figEl.querySelector('figcaption') : null;
            if (fc && isShown(fc)) cap = ravelExtractVisibleText(fc);
        }
        if (!src && !alt && !cap) return;
        pushBlock({ t: 'fig', src, alt, cap }, alt.length + cap.length);
    }

    function walkBlock(el) {
        if (!el || el.nodeType !== 1) return;
        visited++;
        if (!budgetOk() || blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
            truncated = true;
            return;
        }
        if (el !== winner && isSkippedElement(el, winner)) return;
        const tag = (el.tagName || '').toUpperCase();

        if (/^H[1-6]$/.test(tag)) {
            const rawRuns = [];
            collectRuns(el, { b: false, i: false, c: false, h: '' }, rawRuns);
            const runs = mergeAndTrimRuns(rawRuns);
            const plain = runsPlainText(runs);
            if (!plain) return;
            if (tag === 'H1' && !droppedTitleH1 && normTitle && plain.toLowerCase() === normTitle) {
                droppedTitleH1 = true;
                return;
            }
            const hNum = parseInt(tag.charAt(1), 10);
            const lvl = hNum <= 2 ? 2 : (hNum === 3 ? 3 : 4);
            pushBlock({ t: 'h', l: lvl, r: runs }, plain.length);
            return;
        }

        if (tag === 'HR') {
            pushBlock({ t: 'hr' }, 0);
            return;
        }

        if (tag === 'PRE') {
            let codeText = String(el.textContent || '');
            if (codeText.length > 40000) codeText = codeText.slice(0, 40000);
            let codeLang = '';
            const codeChild = el.querySelector ? el.querySelector('code') : null;
            const classes = ((typeof el.className === 'string' ? el.className : '') + ' ' + (codeChild && typeof codeChild.className === 'string' ? codeChild.className : '')).split(/\s+/);
            for (const cls of classes) {
                const m = /^language-([a-z0-9+#-]{1,20})$/i.exec(cls);
                if (m) { codeLang = m[1].toLowerCase(); break; }
            }
            if (codeText.trim()) {
                pushBlock({ t: 'pre', s: codeText, lang: codeLang }, codeText.length);
            }
            return;
        }

        if (tag === 'UL' || tag === 'OL') {
            walkList(el, 0);
            return;
        }

        if (tag === 'TABLE') {
            walkTable(el);
            return;
        }

        if (tag === 'FIGURE') {
            const img = el.querySelector ? el.querySelector('img') : null;
            emitFigure(el, img);
            return;
        }

        if (tag === 'IMG') {
            emitFigure(null, el);
            return;
        }

        if (tag === 'BLOCKQUOTE') {
            const innerPs = Array.from(el.children || []).filter(c => {
                const ct = (c.tagName || '').toUpperCase();
                return (ct === 'P' || ct === 'DIV') && !isSkippedElement(c, winner);
            });
            const cites = Array.from(el.children || []).filter(c => (c.tagName || '').toUpperCase() === 'CITE' && !isSkippedElement(c, winner));
            if (innerPs.length > 0) {
                for (const ip of innerPs) {
                    const rr = [];
                    collectRuns(ip, { b: false, i: false, c: false, h: '' }, rr);
                    const runs = mergeAndTrimRuns(rr);
                    const plain = runsPlainText(runs);
                    if (plain) pushBlock({ t: 'q', r: runs }, plain.length);
                }
                for (const ct of cites) {
                    const rr = [];
                    collectRuns(ct, { b: false, i: true, c: false, h: '' }, rr);
                    const runs = mergeAndTrimRuns(rr);
                    const plain = runsPlainText(runs);
                    if (plain) pushBlock({ t: 'q', r: runs }, plain.length);
                }
            } else {
                const rr = [];
                collectRuns(el, { b: false, i: false, c: false, h: '' }, rr);
                const runs = mergeAndTrimRuns(rr);
                const plain = runsPlainText(runs);
                if (plain) pushBlock({ t: 'q', r: runs }, plain.length);
            }
            return;
        }

        if (tag === 'P') {
            const rawRuns = [];
            collectRuns(el, { b: false, i: false, c: false, h: '' }, rawRuns);
            const runs = mergeAndTrimRuns(rawRuns);
            const plain = runsPlainText(runs);
            if (plain) {
                pushBlock({ t: 'p', r: runs }, plain.length);
            } else {
                const onlyImg = el.querySelector ? el.querySelector('img') : null;
                if (onlyImg && isShown(onlyImg)) emitFigure(null, onlyImg);
            }
            return;
        }

        if (!hasBlockChildren(el)) {
            const rawRuns = [];
            collectRuns(el, { b: false, i: false, c: false, h: '' }, rawRuns);
            const runs = mergeAndTrimRuns(rawRuns);
            const plain = runsPlainText(runs);
            if (plain) {
                pushBlock({ t: 'p', r: runs }, plain.length);
            } else {
                const imgs = el.querySelectorAll ? Array.from(el.querySelectorAll('img')) : [];
                for (const im of imgs) {
                    if (isShown(im)) emitFigure(null, im);
                }
            }
            return;
        }

        let inlineBuf = [];
        const flushInlineBuf = () => {
            const runs = mergeAndTrimRuns(inlineBuf);
            inlineBuf = [];
            const plain = runsPlainText(runs);
            if (plain) pushBlock({ t: 'p', r: runs }, plain.length);
        };
        for (const child of Array.from(el.childNodes || [])) {
            if (!budgetOk() || blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
                truncated = true;
                break;
            }
            if (child.nodeType === 3) {
                collectRuns(child, { b: false, i: false, c: false, h: '' }, inlineBuf);
                continue;
            }
            if (child.nodeType !== 1) continue;
            const ctag = (child.tagName || '').toUpperCase();
            if (BLOCK_TAGS.has(ctag) || ctag === 'IMG' || hasBlockChildren(child)) {
                flushInlineBuf();
                walkBlock(child);
            } else {
                collectRuns(child, { b: false, i: false, c: false, h: '' }, inlineBuf);
            }
        }
        flushInlineBuf();
    }

    walkBlock(winner);

    const payload = {
        v: 1,
        ok: true,
        title,
        byline,
        site,
        published,
        lang,
        dir,
        blocks,
        embedded: EMBEDDED,
        stats: {
            elements: visited,
            ms: Math.round(nowMs() - T0),
            hidden: __hiddenFiltered,
            truncated
        }
    };

    let serialized = JSON.stringify(payload);
    while (serialized.length > MAX_SERIALIZED && payload.blocks.length > 1) {
        const drop = Math.max(1, Math.floor(payload.blocks.length * 0.2));
        payload.blocks.splice(payload.blocks.length - drop);
        payload.stats.truncated = true;
        serialized = JSON.stringify(payload);
    }
    return serialized;
})()
)RAVEL_READER_JS"

inline constexpr std::string_view kReaderExtractScriptTemplate = RAVEL_READER_EXTRACT_SCRIPT_TEMPLATE;

#if RAVEL_HAS_AK_STRINGVIEW
inline constexpr AK::StringView kReaderExtractScript = RAVEL_READER_EXTRACT_SCRIPT_TEMPLATE ""sv;
#endif

}
