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
    // What an element is called: for the snapshot, and for the check that keeps assistants off a challenge.
    function ravelCleanText(str, maxLen) {
        const s = ravelStripInvisible(str, false);
        return maxLen && s.length > maxLen ? s.slice(0, maxLen) : s;
    }
    function ravelLabelAccessibleText(lbl, excludeEl, maxLen) {
        if (!lbl || lbl.nodeType !== 1) return '';
        const SKIP = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'HEAD', 'INPUT', 'TEXTAREA', 'SELECT', 'OPTION']);
        function walk(node) {
            if (!node) return '';
            if (node.nodeType === 3) return node.nodeValue || '';
            if (node.nodeType !== 1) return '';
            if (excludeEl && node === excludeEl) return '';
            const tag = (node.tagName || '').toUpperCase();
            if (SKIP.has(tag)) return '';
            if (node.hidden || (node.hasAttribute && node.hasAttribute('hidden'))) return '';
            if (node.inert || (node.hasAttribute && node.hasAttribute('inert'))) return '';
            if (node.getAttribute && node.getAttribute('aria-hidden') === 'true') return '';
            if (typeof getComputedStyle === 'function') {
                try {
                    const st = getComputedStyle(node);
                    if (st) {
                        if (st.display === 'none' || st.visibility === 'hidden' || st.visibility === 'collapse') return '';
                        const op = parseFloat(st.opacity);
                        if (!Number.isNaN(op) && op <= 0.05) return '';
                        const fs = parseFloat(st.fontSize);
                        if (!Number.isNaN(fs) && fs < 2) return '';
                        if (ravelColorAlpha(st.color) < 0.05) return '';
                    }
                } catch (_) {}
            }
            let out = '';
            for (const ch of Array.from(node.childNodes || [])) {
                const piece = walk(ch);
                if (piece) out += (out && !out.endsWith(' ') && !piece.startsWith(' ') ? ' ' : '') + piece;
            }
            return out;
        }
        return ravelCleanText(walk(lbl), maxLen || 160);
    }
    function ravelAccessibleName(el) {
        const aria = ravelCleanText(el.getAttribute('aria-label') || '', 160);
        if (aria) return { name: aria, nameSource: 'aria' };
        const root = (typeof el.getRootNode === 'function' ? el.getRootNode() : document) || document;
        const labelledBy = ravelCleanText(el.getAttribute('aria-labelledby') || '', 120);
        if (labelledBy) {
            const parts = labelledBy.split(/\s+/).map(id => {
                const refEl = (typeof root.getElementById === 'function' ? root.getElementById(id) : null) || document.getElementById(id);
                return refEl ? ravelLabelAccessibleText(refEl, el) : '';
            }).filter(Boolean);
            if (parts.length > 0) return { name: parts.join(' ').slice(0, 160), nameSource: 'aria' };
        }
        if (el.id) {
            try {
                const lbl = (typeof root.querySelector === 'function' ? root.querySelector('label[for="' + CSS.escape(el.id) + '"]') : null)
                    || document.querySelector('label[for="' + CSS.escape(el.id) + '"]');
                if (lbl) {
                    const lt = ravelLabelAccessibleText(lbl, el);
                    if (lt) return { name: lt, nameSource: 'aria' };
                }
            } catch (_) {}
        }
        if (typeof el.closest === 'function') {
            const wrapLbl = el.closest('label');
            if (wrapLbl && wrapLbl !== el) {
                const lt = ravelLabelAccessibleText(wrapLbl, el);
                if (lt) return { name: lt, nameSource: 'aria' };
            }
        }
        const ph = ravelCleanText(el.getAttribute('placeholder') || '', 120);
        if (ph) return { name: ph, nameSource: '' };
        const titleAttr = ravelCleanText(el.getAttribute('title') || '', 120);
        if (titleAttr) return { name: titleAttr, nameSource: '' };
        const tag = (el.tagName || '').toLowerCase();
        if (tag === 'input') {
            const t = ('' + (el.type || '')).toLowerCase();
            if (t === 'submit' || t === 'button' || t === 'reset') {
                return { name: ravelCleanText(el.value || '', 120), nameSource: '' };
            }
            if (t === 'image' && el.alt) return { name: ravelCleanText(el.alt, 120), nameSource: '' };
            return { name: ravelCleanText(el.name || '', 120), nameSource: '' };
        }
        const text = ravelCleanText(ravelExtractVisibleText(el), 160);
        if (text) return { name: text, nameSource: '' };
        // A button with only a picture is called what the picture is.
        const alts = Array.from(el.querySelectorAll('img[alt]')).filter(img => ravelTextVisibility(img) === 'visible').map(img => img.alt);
        return { name: ravelCleanText(alts.join(' '), 160), nameSource: '' };
    }
)RAVEL_VIS_JS"

#if RAVEL_HAS_AK_STRINGVIEW
inline constexpr AK::StringView kRavelTextVisibilityHelperJs = RAVEL_TEXT_VISIBILITY_HELPER_JS ""sv;
#endif

// Shared, side-effect-free, hostile-JS-safe CAPTCHA visibility, text/image challenge,
// submit-guard, embedded-frame-key, and target classifier (RAV-11).
// Executes inside a fresh temporary about:blank iframe realm with a canary self-test,
// never relies on page-mutable prototypes, and fails CLOSED to interstitial on any error.
#define RAVEL_CAPTCHA_DETECT_HELPER_JS R"RAVEL_CAP_JS(
    const __RAVEL_CAP_FAIL_CLOSED_JSON = '{"ok":false,"blocked":"captcha","captcha_state":"interstitial","failed_closed":true}';
    const __RAVEL_CAP_ORDINARY_FIELD_SEL = 'input:not([type="hidden"]):not([type="submit"]):not([type="button"]):not([type="reset"]):not([type="image"]):not([type="checkbox"]):not([type="radio"]),textarea,select,[contenteditable="true"]';
    const __RAVEL_CAP_WIDGET_CLASS_SEL = '.g-recaptcha,.h-captcha,.cf-turnstile';
    const __RAVEL_CAP_CANDIDATE_SEL = '.g-recaptcha,.h-captcha,.cf-turnstile,[id*="recaptcha" i],[id*="hcaptcha" i],[id*="turnstile" i],[data-sitekey]';

    function ravelAcquireCleanRealm() {
        let frame = null;
        let cleanup = function() {};
        try {
            const root = document.documentElement || document.body;
            if (!root || typeof document.createElement !== 'function' || typeof root.appendChild !== 'function')
                return null;
            frame = document.createElement('iframe');
            if (!frame || typeof frame.setAttribute !== 'function')
                return null;
            frame.setAttribute('data-ravel-cap-probe', '1');
            frame.setAttribute('aria-hidden', 'true');
            frame.setAttribute('tabindex', '-1');
            // One property at a time: a style attribute is refused by pages whose security policy doesn't
            // allow inline styles (Mastodon, OpenStreetMap), and then the check couldn't run (RAV-259).
            const hide = [['display', 'none'], ['width', '0'], ['height', '0'], ['border', '0'], ['position', 'fixed'], ['visibility', 'hidden']];
            for (let i = 0; i < hide.length; ++i)
                frame.style.setProperty(hide[i][0], hide[i][1], 'important');
            root.appendChild(frame);

            let nodeParentElFallback = null;
            let nodeRemoveChildFallback = null;
            cleanup = function() {
                try {
                    const p = nodeParentElFallback ? applyFallback(nodeParentElFallback, frame, []) : frame.parentNode;
                    if (p) {
                        if (nodeRemoveChildFallback) applyFallback(nodeRemoveChildFallback, p, [frame]);
                        else if (typeof p.removeChild === 'function') p.removeChild(frame);
                    }
                } catch (_) {
                    try {
                        if (frame && frame.parentNode && typeof frame.parentNode.removeChild === 'function')
                            frame.parentNode.removeChild(frame);
                    } catch (__) {}
                }
            };

            const cw = frame.contentWindow;
            if (!cw || cw === window || !cw.Reflect || typeof cw.Reflect.apply !== 'function') {
                cleanup();
                return null;
            }
            const apply = cw.Reflect.apply;
            function applyFallback(fn, self, args) {
                return apply(fn, self, args);
            }
            const RegExpCtor = cw.RegExp;
            const StringCtor = cw.String;
            const reTest = cw.RegExp.prototype.test;
            const reExec = cw.RegExp.prototype.exec;
            const strLower = cw.String.prototype.toLowerCase;
            const strTrim = cw.String.prototype.trim;
            const strReplace = cw.String.prototype.replace;
            const strMatch = cw.String.prototype.match;
            const strSlice = cw.String.prototype.slice;
            const strIndexOf = cw.String.prototype.indexOf;
            const arrPush = cw.Array.prototype.push;
            const arrIndexOf = cw.Array.prototype.indexOf;
            const isNaNFn = cw.Number.isNaN;
            const parseFloatFn = cw.parseFloat;
            const mathMax = cw.Math.max;
            const mathMin = cw.Math.min;
            const mathAbs = cw.Math.abs;
            const jsonStringify = cw.JSON.stringify;
            const getOwnDesc = cw.Object.getOwnPropertyDescriptor;
            const getStyle = cw.getComputedStyle;

            function getGetter(protos, prop) {
                for (let i = 0; i < protos.length; ++i) {
                    const p = protos[i];
                    if (!p) continue;
                    try {
                        const d = apply(getOwnDesc, cw.Object, [p, prop]);
                        if (d && typeof d.get === 'function')
                            return d.get;
                    } catch (_) {}
                }
                return null;
            }

            const docProto = cw.Document && cw.Document.prototype;
            const htmlDocProto = cw.HTMLDocument && cw.HTMLDocument.prototype;
            const elProto = cw.Element && cw.Element.prototype;
            const htmlElProto = cw.HTMLElement && cw.HTMLElement.prototype;
            const nodeProto = cw.Node && cw.Node.prototype;
            const nodeListProto = cw.NodeList && cw.NodeList.prototype;
            const cssProto = cw.CSSStyleDeclaration && cw.CSSStyleDeclaration.prototype;
            const winProto = cw.Window && cw.Window.prototype;

            const docQsa = docProto && docProto.querySelectorAll;
            const docQs = docProto && docProto.querySelector;
            const docGetById = docProto && docProto.getElementById;
            const docElFromPoint = docProto && docProto.elementFromPoint;
            const docElsFromPoint = docProto && docProto.elementsFromPoint;
            const docBody = getGetter([docProto, htmlDocProto], 'body');
            const docEl = getGetter([docProto, htmlDocProto], 'documentElement');
            const docTitle = getGetter([docProto, htmlDocProto], 'title');
            const docActiveEl = getGetter([docProto, htmlDocProto], 'activeElement');

            const elGetAttr = elProto && elProto.getAttribute;
            const elHasAttr = elProto && elProto.hasAttribute;
            const elGetRect = elProto && elProto.getBoundingClientRect;
            const elQsa = elProto && elProto.querySelectorAll;
            const elClosest = elProto && elProto.closest;
            const elMatches = elProto && elProto.matches;
            const elTagName = getGetter([elProto], 'tagName');
            const elShadowRoot = getGetter([elProto], 'shadowRoot');
            const elId = getGetter([elProto], 'id');
            const elScrollW = getGetter([elProto], 'scrollWidth');
            const elScrollH = getGetter([elProto], 'scrollHeight');

            const nodeContains = nodeProto && nodeProto.contains;
            const nodeRemoveChild = nodeProto && nodeProto.removeChild;
            const nodeType = getGetter([nodeProto], 'nodeType');
            const nodeParentEl = getGetter([nodeProto], 'parentElement');
            const nodeChildNodes = getGetter([nodeProto], 'childNodes');
            const nodeValue = getGetter([nodeProto], 'nodeValue');
            const nodeIsConnected = getGetter([nodeProto], 'isConnected');
            nodeParentElFallback = nodeParentEl;
            nodeRemoveChildFallback = nodeRemoveChild;

            const listLen = getGetter([nodeListProto], 'length');
            const listItem = nodeListProto && nodeListProto.item;

            const htmlHidden = getGetter([htmlElProto], 'hidden');
            const htmlInert = getGetter([htmlElProto], 'inert');
            const htmlContentEditable = getGetter([htmlElProto], 'isContentEditable');

            const cssGetProp = cssProto && cssProto.getPropertyValue;

            const inpForm = getGetter([cw.HTMLInputElement && cw.HTMLInputElement.prototype], 'form');
            const inpType = getGetter([cw.HTMLInputElement && cw.HTMLInputElement.prototype], 'type');
            const btnForm = getGetter([cw.HTMLButtonElement && cw.HTMLButtonElement.prototype], 'form');
            const btnType = getGetter([cw.HTMLButtonElement && cw.HTMLButtonElement.prototype], 'type');
            const selForm = getGetter([cw.HTMLSelectElement && cw.HTMLSelectElement.prototype], 'form');
            const taForm = getGetter([cw.HTMLTextAreaElement && cw.HTMLTextAreaElement.prototype], 'form');

            const winInnerW = getGetter([cw, winProto], 'innerWidth');
            const winInnerH = getGetter([cw, winProto], 'innerHeight');
            const winScrollX = getGetter([cw, winProto], 'scrollX');
            const winScrollY = getGetter([cw, winProto], 'scrollY');

            if (typeof RegExpCtor !== 'function' || typeof StringCtor !== 'function'
                || typeof reTest !== 'function' || typeof reExec !== 'function'
                || typeof strLower !== 'function' || typeof strTrim !== 'function'
                || typeof strReplace !== 'function' || typeof strMatch !== 'function'
                || typeof strSlice !== 'function' || typeof strIndexOf !== 'function'
                || typeof arrPush !== 'function' || typeof arrIndexOf !== 'function'
                || typeof jsonStringify !== 'function' || typeof getStyle !== 'function'
                || typeof docQsa !== 'function' || typeof docGetById !== 'function'
                || typeof docBody !== 'function' || typeof docEl !== 'function'
                || typeof docTitle !== 'function' || typeof docActiveEl !== 'function'
                || typeof elGetAttr !== 'function' || typeof elHasAttr !== 'function'
                || typeof elGetRect !== 'function' || typeof elQsa !== 'function'
                || typeof elClosest !== 'function' || typeof elTagName !== 'function'
                || typeof nodeContains !== 'function' || typeof nodeRemoveChild !== 'function'
                || typeof nodeType !== 'function' || typeof nodeParentEl !== 'function'
                || typeof nodeChildNodes !== 'function' || typeof nodeValue !== 'function'
                || typeof cssGetProp !== 'function') {
                cleanup();
                return null;
            }

            const re = {
                iframeSrc: new RegExpCtor('recaptcha|hcaptcha|challenges\\.cloudflare\\.com|turnstile|arkoselabs|funcaptcha', 'i'),
                iframeTitle: new RegExpCtor('recaptcha|hcaptcha|turnstile|cloudflare.*challenge', 'i'),
                invisibleSrc: new RegExpCtor('[?&#]size=invisible(?:[&#]|$)', 'i'),
                capClass: new RegExpCtor('(?:^|\\s)(?:g-recaptcha|h-captcha|cf-turnstile)(?:\\s|$)', 'i'),
                capId: new RegExpCtor('recaptcha|hcaptcha|turnstile', 'i'),
                badgeClass: new RegExpCtor('(?:^|\\s)grecaptcha-badge(?:\\s|$)', 'i'),
                respField: new RegExpCtor('g-recaptcha-response|h-captcha-response|cf-turnstile-response', 'i'),
                imgCaptcha: new RegExpCtor('\\bcaptcha\\b|securimage|botdetect|kcaptcha|text[-_]?challenge|verification[-_]?code[-_]?img', 'i'),
                answerField: new RegExpCtor('(?:^|[\\s_\\-.])(?:captcha|recaptcha|hcaptcha|turnstile|botcheck|human[-_\\s]?check|antispam|anti[-_\\s]?spam|securimage)(?:$|[\\s_\\-.0-9])|captcha[-_\\s]?(?:code|answer|input|text|field|value|word|response)|type\\s+(?:the\\s+)?(?:characters|letters|code|word|text)|enter\\s+(?:the\\s+)?(?:characters|letters|code|word|text)(?:\\s*(?:you\\s+see|shown|below|above|from\\s+the\\s+image))?|characters\\s+(?:you\\s+see|shown|below|above)|security\\s+code\\s+shown|verification\\s+code\\s+shown|solve\\s+(?:the\\s+)?(?:captcha|puzzle|challenge)', 'i'),
                textEntryPrompt: new RegExpCtor('enter\\s+(?:the\\s+)?characters|type\\s+(?:the\\s+)?characters|characters\\s+(?:you\\s+see|shown|below|above)|robot\\s+check|enter\\s+(?:the\\s+)?(?:captcha|security\\s+code|verification\\s+code)', 'i'),
                interstitial: new RegExpCtor('just a moment\\.\\.\\.|verify you are human|checking your browser before accessing|attention required!\\s*\\|\\s*cloudflare|are you a robot|robot\\s+check|human\\s+verification|complete the security check|please stand by, while we are checking your browser|enter\\s+the\\s+characters\\s+you\\s+see|type\\s+the\\s+characters\\s+you\\s+see', 'i'),
                sitekeyText: new RegExpCtor('not a robot|verify you are human|captcha|turnstile|cloudflare', 'i'),
                skipTags: new RegExpCtor('^(?:SCRIPT|STYLE|NOSCRIPT|TEMPLATE|HEAD|META|LINK)$', 'i'),
                invisibleTags: new RegExpCtor('^(?:BUTTON|INPUT|A|FORM|BODY|HTML|MAIN|SECTION|ARTICLE|SCRIPT|STYLE|NOSCRIPT|LINK|META)$', 'i'),
                noneRe: new RegExpCtor('^none$', 'i'),
                hiddenVisRe: new RegExpCtor('^(?:hidden|collapse)$', 'i'),
                alphaRe: new RegExpCtor('^(?:rgba|hsla)|/', 'i'),
                challengeName: new RegExpCtor('(?:you(?:.re| are)|i(?:.m| am)) (?:a |not a )?(?:human|robot|bot)|not a (?:robot|bot)|are human|captcha|turnstile|cloudflare', 'i'),
                numberRe: new RegExpCtor('[0-9.]+', 'g'),
                invisibleSizeRe: new RegExpCtor('^invisible$', 'i'),
                fixedRe: new RegExpCtor('^fixed$', 'i'),
                clipOvRe: new RegExpCtor('^(?:hidden|clip)$', 'i'),
                clipRectRe: new RegExpCtor('^rect\\(\\s*0(?:px)?\\s+0(?:px)?\\s+0(?:px)?\\s+0(?:px)?\\s*\\)$', 'i'),
                clipPathRe: new RegExpCtor('inset\\((?:50|100)%|circle\\(0', 'i'),
                matrixRe: new RegExpCtor('^matrix\\(\\s*([^,]+),\\s*([^,]+),\\s*([^,]+),\\s*([^,]+),', 'i'),
                filterOpRe: new RegExpCtor('opacity\\(\\s*([^)]+)\\s*\\)', 'gi'),
                wsRe: new RegExpCtor('\\s+', 'g'),
                wsSplitRe: new RegExpCtor('\\s+'),
                commaRe: new RegExpCtor(',', 'g'),
                scriptSkipRe: new RegExpCtor('^(?:SCRIPT|STYLE|NOSCRIPT|TEMPLATE|HEAD|SVG)$', 'i'),
                iframeTagRe: new RegExpCtor('^IFRAME$', 'i'),
                imgCanvasTagRe: new RegExpCtor('^(?:IMG|CANVAS)$', 'i'),
                inputTagRe: new RegExpCtor('^INPUT$', 'i'),
                textareaTagRe: new RegExpCtor('^TEXTAREA$', 'i'),
                buttonTagRe: new RegExpCtor('^BUTTON$', 'i'),
                selectTagRe: new RegExpCtor('^SELECT$', 'i'),
                labelTagRe: new RegExpCtor('^LABEL$', 'i'),
                formTagRe: new RegExpCtor('^FORM$', 'i'),
                frameTagsRe: new RegExpCtor('^(?:IFRAME|FRAME|OBJECT|EMBED)$', 'i'),
                textInputTypeRe: new RegExpCtor('^(?:|text|search|number|tel)$', 'i'),
                nonEditableTypeRe: new RegExpCtor('^(?:hidden|submit|button|reset|image|checkbox|radio)$', 'i'),
                submitInputTypeRe: new RegExpCtor('^(?:submit|image)$', 'i'),
                submitTypeRe: new RegExpCtor('^submit$', 'i'),
                trueAttrRe: new RegExpCtor('^true$', 'i'),
                passwordEmailTypeRe: new RegExpCtor('^(?:password|email)$', 'i'),
            };

            // Canary self-test: if any intrinsic, CAPTCHA regex, or WebIDL check fails, abort and fail closed.
            const canaryRe = new RegExpCtor('abc', 'i');
            if (apply(reTest, canaryRe, ['ABC']) !== true || apply(reTest, canaryRe, ['xyz']) !== false) {
                cleanup();
                return null;
            }
            if (apply(reTest, re.iframeSrc, ['https://www.google.com/recaptcha/api2/anchor']) !== true
                || apply(reTest, re.iframeSrc, ['https://example.com/page']) !== false
                || apply(reTest, re.capClass, ['g-recaptcha']) !== true
                || apply(reTest, re.capClass, ['plain-box']) !== false
                || apply(reTest, re.frameTagsRe, ['IFRAME']) !== true
                || apply(reTest, re.frameTagsRe, ['DIV']) !== false
                || apply(reTest, re.interstitial, ['Are you a robot?']) !== true
                || apply(reTest, re.interstitial, ['Welcome home']) !== false
                || apply(reTest, re.answerField, ['captcha_code']) !== true
                || apply(reTest, re.answerField, ['username']) !== false
                || apply(reTest, re.submitTypeRe, ['submit']) !== true
                || apply(reTest, re.submitTypeRe, ['button']) !== false
                || apply(reTest, re.imgCaptcha, ['captcha image']) !== true
                || apply(reTest, re.imgCaptcha, ['site logo']) !== false) {
                cleanup();
                return null;
            }
            if (apply(elGetAttr, frame, ['data-ravel-cap-probe']) !== '1') {
                cleanup();
                return null;
            }
            const canaryStyle = apply(getStyle, window, [frame]);
            if (!canaryStyle || apply(reTest, re.noneRe, [apply(cssGetProp, canaryStyle, ['display'])]) !== true) {
                cleanup();
                return null;
            }
            let brandThrew = false;
            try {
                apply(elGetAttr, {}, ['x']);
            } catch (_) {
                brandThrew = true;
            }
            if (!brandThrew) {
                cleanup();
                return null;
            }
            if (apply(jsonStringify, cw.JSON, [{ a: 1 }]) !== '{"a":1}') {
                cleanup();
                return null;
            }
            apply(docActiveEl, document, []);

            function str(v) {
                if (typeof v === 'string') return v;
                if (v === null || v === undefined) return '';
                return apply(StringCtor, undefined, [v]);
            }
            function test(rx, s) {
                return apply(reTest, rx, [str(s)]) === true;
            }
            function exec(rx, s) {
                return apply(reExec, rx, [str(s)]);
            }
            function lower(s) {
                return apply(strLower, str(s), []);
            }
            function trim(s) {
                return apply(strTrim, str(s), []);
            }
            function replace(s, rx, rep) {
                return apply(strReplace, str(s), [rx, rep]);
            }
            function match(s, rx) {
                return apply(strMatch, str(s), [rx]);
            }
            function slice(s, a, b) {
                return b === undefined ? apply(strSlice, str(s), [a]) : apply(strSlice, str(s), [a, b]);
            }
            function indexOfStr(s, sub) {
                return apply(strIndexOf, str(s), [sub]);
            }
            function push(arr, val) {
                return apply(arrPush, arr, [val]);
            }
            function indexOfArr(arr, val) {
                return apply(arrIndexOf, arr, [val]);
            }
            function nodeTypeOf(n) {
                if (!n) return 0;
                try { return apply(nodeType, n, []); } catch (_) { return 0; }
            }
            function tag(el) {
                if (!el || nodeTypeOf(el) !== 1) return '';
                try { return str(apply(elTagName, el, [])); } catch (_) { return ''; }
            }
            function attr(el, name) {
                if (!el || nodeTypeOf(el) !== 1) return '';
                try { return str(apply(elGetAttr, el, [name])); } catch (_) { return ''; }
            }
            function hasAttr(el, name) {
                if (!el || nodeTypeOf(el) !== 1) return false;
                try { return apply(elHasAttr, el, [name]) === true; } catch (_) { return false; }
            }
            function parentEl(n) {
                if (!n) return null;
                try { return apply(nodeParentEl, n, []); } catch (_) { return null; }
            }
            function childNodesOf(n) {
                if (!n) return [];
                try { return apply(nodeChildNodes, n, []) || []; } catch (_) { return []; }
            }
            function listLength(list) {
                if (!list) return 0;
                if (listLen) {
                    try { return apply(listLen, list, []) || 0; } catch (_) {}
                }
                return list.length || 0;
            }
            function listAt(list, idx) {
                if (!list) return null;
                if (listItem) {
                    try { return apply(listItem, list, [idx]); } catch (_) {}
                }
                return list[idx] || null;
            }
            function css(st, prop) {
                if (!st) return '';
                try { return str(apply(cssGetProp, st, [prop])); } catch (_) { return ''; }
            }
            function isConnected(n) {
                if (!n) return false;
                if (!nodeIsConnected) return true;
                try { return apply(nodeIsConnected, n, []) !== false; } catch (_) { return false; }
            }
            function isHiddenProp(el) {
                if (!htmlHidden) return false;
                try { return apply(htmlHidden, el, []) === true; } catch (_) { return false; }
            }
            function isInertProp(el) {
                if (!htmlInert) return false;
                try { return apply(htmlInert, el, []) === true; } catch (_) { return false; }
            }
            function isContentEditable(el) {
                if (!htmlContentEditable) return false;
                try { return apply(htmlContentEditable, el, []) === true; } catch (_) { return false; }
            }
            function winNum(getter, fallback) {
                if (getter) {
                    try {
                        const v = apply(getter, window, []);
                        if (typeof v === 'number' && !isNaNFn(v)) return v;
                    } catch (_) {}
                }
                const fv = window[fallback];
                return (typeof fv === 'number' && !isNaNFn(fv)) ? fv : 0;
            }
            function elNum(getter, el) {
                if (!getter || !el) return 0;
                try {
                    const v = apply(getter, el, []);
                    return (typeof v === 'number' && !isNaNFn(v)) ? v : 0;
                } catch (_) {
                    return 0;
                }
            }
            function stringify(v) {
                return apply(jsonStringify, cw.JSON, [v]);
            }

            return {
                helperFrame: frame,
                cleanup,
                apply,
                cw,
                re,
                str,
                test,
                exec,
                lower,
                trim,
                replace,
                match,
                slice,
                indexOfStr,
                push,
                indexOfArr,
                isNaN: isNaNFn,
                parseFloat: parseFloatFn,
                max: mathMax,
                min: mathMin,
                abs: mathAbs,
                jsonStringify: stringify,
                getStyle,
                docQsa,
                docQs,
                docGetById,
                docElFromPoint,
                docElsFromPoint,
                docBody,
                docEl,
                docTitle,
                docActiveEl,
                elGetAttr,
                elHasAttr,
                elGetRect,
                elQsa,
                elClosest,
                elMatches,
                elTagName,
                elShadowRoot,
                elId,
                elScrollW,
                elScrollH,
                nodeContains,
                nodeRemoveChild,
                nodeTypeOf,
                nodeValue,
                inpForm,
                inpType,
                btnForm,
                btnType,
                selForm,
                taForm,
                winInnerW,
                winInnerH,
                winScrollX,
                winScrollY,
                tag,
                attr,
                hasAttr,
                parentEl,
                childNodesOf,
                listLength,
                listAt,
                css,
                isConnected,
                isHiddenProp,
                isInertProp,
                isContentEditable,
                winNum,
                elNum,
            };
        } catch (_) {
            cleanup();
            return null;
        }
    }

    function ravelWithCaptchaContext(fn, failClosedJson) {
        const fc = (typeof failClosedJson === 'string' && failClosedJson) ? failClosedJson : __RAVEL_CAP_FAIL_CLOSED_JSON;
        const R = ravelAcquireCleanRealm();
        if (!R) return fc;
        try {
            const captcha = ravelDetectCaptchaState(R);
            if (!captcha || (captcha.state !== 'none' && captcha.state !== 'widget' && captcha.state !== 'interstitial'))
                return fc;
            return fn(R, captcha);
        } catch (_) {
            return fc;
        } finally {
            R.cleanup();
        }
    }

    function ravelCapFilterOpacity(R, st) {
        if (!st) return 1.0;
        const filt = R.css(st, 'filter');
        if (!filt || R.test(R.re.noneRe, filt)) return 1.0;
        const matches = R.match(filt, R.re.filterOpRe);
        if (!matches) return 1.0;
        let prod = 1.0;
        for (let i = 0; i < matches.length; ++i) {
            const inner = R.trim(R.slice(matches[i], 8, -1));
            let v = R.parseFloat(inner);
            if (!R.isNaN(v)) {
                if (R.indexOfStr(inner, '%') !== -1) v /= 100;
                prod *= v;
            }
        }
        return prod;
    }

    function ravelCapIsClipped(R, el, st) {
        const body = R.apply(R.docBody, document, []);
        const docEl = R.apply(R.docEl, document, []);
        if (!el || !st || el === body || el === docEl) return false;
        const clipNorm = R.trim(R.replace(R.replace(R.css(st, 'clip'), R.re.commaRe, ' '), R.re.wsRe, ' '));
        if (R.test(R.re.clipRectRe, clipNorm)) return true;
        const clipPathRaw = R.replace(R.css(st, 'clip-path'), R.re.wsRe, '');
        if (R.test(R.re.clipPathRe, clipPathRaw)) return true;
        return false;
    }

    function ravelCapHasZeroTransform(R, el, st) {
        const body = R.apply(R.docBody, document, []);
        const docEl = R.apply(R.docEl, document, []);
        if (!el || !st || el === body || el === docEl) return false;
        const tr = R.trim(R.css(st, 'transform'));
        if (!tr || R.test(R.re.noneRe, tr)) return false;
        const cr = R.apply(R.elGetRect, el, []);
        if (cr && (cr.width <= 0.5 || cr.height <= 0.5)) return true;
        const m2 = R.exec(R.re.matrixRe, tr);
        if (m2) {
            const a = R.parseFloat(m2[1]);
            const b = R.parseFloat(m2[2]);
            const c = R.parseFloat(m2[3]);
            const d = R.parseFloat(m2[4]);
            if (!R.isNaN(a) && !R.isNaN(b) && !R.isNaN(c) && !R.isNaN(d)) {
                if (R.abs(a * d - b * c) <= 1e-6) return true;
            }
        }
        return false;
    }

    function ravelCaptchaElVisible(R, el, minSize) {
        const minPx = (typeof minSize === 'number') ? minSize : 16;
        if (!el || el === R.helperFrame || R.nodeTypeOf(el) !== 1 || !R.isConnected(el)) return false;
        const tag = R.tag(el);
        if (R.test(R.re.skipTags, tag)) return false;
        let rect;
        try {
            rect = R.apply(R.elGetRect, el, []);
        } catch (_) {
            return false;
        }
        if (!rect || rect.width < minPx || rect.height < minPx) return false;

        const body = R.apply(R.docBody, document, []);
        const docEl = R.apply(R.docEl, document, []);
        let visLeft = rect.left;
        let visTop = rect.top;
        let visRight = rect.right;
        let visBottom = rect.bottom;
        let isFixed = false;
        let opacityProduct = 1.0;
        let cur = el;
        while (cur && R.nodeTypeOf(cur) === 1) {
            if (R.isHiddenProp(cur) || R.hasAttr(cur, 'hidden')) return false;
            if (R.isInertProp(cur) || R.hasAttr(cur, 'inert')) return false;
            if (R.test(R.re.trueAttrRe, R.attr(cur, 'aria-hidden'))) return false;
            try {
                const st = R.apply(R.getStyle, window, [cur]);
                if (st) {
                    const disp = R.css(st, 'display');
                    const vis = R.css(st, 'visibility');
                    if (R.test(R.re.noneRe, disp) || R.test(R.re.hiddenVisRe, vis)) return false;
                    const cv = R.css(st, 'content-visibility');
                    if (R.test(R.re.hiddenVisRe, cv)) return false;
                    const op = R.parseFloat(R.css(st, 'opacity'));
                    if (!R.isNaN(op)) {
                        opacityProduct *= op;
                        if (opacityProduct <= 0.05) return false;
                    }
                    opacityProduct *= ravelCapFilterOpacity(R, st);
                    if (opacityProduct <= 0.05) return false;
                    if (ravelCapIsClipped(R, cur, st) || ravelCapHasZeroTransform(R, cur, st)) return false;
                    if (R.test(R.re.fixedRe, R.css(st, 'position'))) isFixed = true;
                    if (cur !== el && cur !== body && cur !== docEl) {
                        const ov = R.css(st, 'overflow');
                        const ovX = R.css(st, 'overflow-x');
                        const ovY = R.css(st, 'overflow-y');
                        const clipsX = R.test(R.re.clipOvRe, ov) || R.test(R.re.clipOvRe, ovX);
                        const clipsY = R.test(R.re.clipOvRe, ov) || R.test(R.re.clipOvRe, ovY);
                        if (clipsX || clipsY) {
                            const cr = R.apply(R.elGetRect, cur, []);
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
            if (cur === body) break;
            cur = R.parentEl(cur);
        }

        const vw = R.winNum(R.winInnerW, 'innerWidth');
        const vh = R.winNum(R.winInnerH, 'innerHeight');
        if (isFixed && vw > 0 && vh > 0) {
            const fl = R.max(visLeft, 0);
            const ft = R.max(visTop, 0);
            const fr = R.min(visRight, vw);
            const fb = R.min(visBottom, vh);
            if ((fr - fl) < minPx || (fb - ft) < minPx) return false;
            return true;
        }

        const sx = R.winNum(R.winScrollX, 'scrollX') || R.winNum(null, 'pageXOffset');
        const sy = R.winNum(R.winScrollY, 'scrollY') || R.winNum(null, 'pageYOffset');
        const dl = visLeft + sx;
        const dr = visRight + sx;
        const dt = visTop + sy;
        const db = visBottom + sy;
        if (dr <= 0 || db <= 0) return false;
        const maxW = R.max(R.elNum(R.elScrollW, docEl), R.elNum(R.elScrollW, body), vw);
        const maxH = R.max(R.elNum(R.elScrollH, docEl), R.elNum(R.elScrollH, body), vh);
        if (maxW > 0 && dl >= maxW) return false;
        if (maxH > 0 && dt >= maxH) return false;
        if (vw > 0 && dl >= R.max(vw * 3, 4000)) return false;
        return true;
    }

    function ravelIsInsideAny(R, el, roots) {
        if (!el || !roots || !roots.length) return false;
        for (let i = 0; i < roots.length; ++i) {
            const root = roots[i];
            if (root && (root === el || R.apply(R.nodeContains, root, [el]) === true))
                return true;
        }
        return false;
    }

    function ravelCaptchaVisibleText(R, root, maxLen, skipRoots) {
        if (!root || root === R.helperFrame) return '';
        const limit = (typeof maxLen === 'number' && maxLen > 0) ? maxLen : 4096;
        const body = R.apply(R.docBody, document, []);
        const docEl = R.apply(R.docEl, document, []);
        let out = '';
        function nodeHiddenSelf(el) {
            if (!el || R.nodeTypeOf(el) !== 1) return false;
            if (el === R.helperFrame) return true;
            if (R.isHiddenProp(el) || R.hasAttr(el, 'hidden')) return true;
            if (R.isInertProp(el) || R.hasAttr(el, 'inert')) return true;
            if (R.test(R.re.trueAttrRe, R.attr(el, 'aria-hidden'))) return true;
            try {
                const st = R.apply(R.getStyle, window, [el]);
                if (st) {
                    if (R.test(R.re.noneRe, R.css(st, 'display')) || R.test(R.re.hiddenVisRe, R.css(st, 'visibility')))
                        return true;
                    const op = R.parseFloat(R.css(st, 'opacity'));
                    if (!R.isNaN(op) && op <= 0.05) return true;
                }
            } catch (_) {}
            return false;
        }
        function walk(node) {
            if (!node || out.length >= limit || node === R.helperFrame) return;
            const nt = R.nodeTypeOf(node);
            if (nt === 3) {
                const t = R.trim(R.replace(R.apply(R.nodeValue, node, []), R.re.wsRe, ' '));
                if (t) {
                    if (out.length > 0) out += ' ';
                    out += t;
                }
                return;
            }
            if (nt !== 1) return;
            if (skipRoots && skipRoots.length && ravelIsInsideAny(R, node, skipRoots)) return;
            if (R.test(R.re.scriptSkipRe, R.tag(node))) return;
            if (node !== body && node !== docEl && nodeHiddenSelf(node)) return;
            const children = R.childNodesOf(node);
            const len = R.listLength(children);
            for (let i = 0; i < len; ++i) {
                walk(R.listAt(children, i));
                if (out.length >= limit) return;
            }
        }
        walk(root);
        return out.length > limit ? R.slice(out, 0, limit) : out;
    }

    function ravelIsInvisibleChallengeEl(R, el) {
        if (!el || R.nodeTypeOf(el) !== 1) return false;
        const tag = R.tag(el);
        if (R.test(R.re.invisibleTags, tag)) return true;
        if (R.test(R.re.iframeTagRe, tag)) {
            if (R.test(R.re.invisibleSrc, R.attr(el, 'src'))) return true;
        }
        const body = R.apply(R.docBody, document, []);
        let cur = el;
        let depth = 0;
        while (cur && R.nodeTypeOf(cur) === 1 && depth < 6) {
            if (R.test(R.re.invisibleSizeRe, R.attr(cur, 'data-size'))) return true;
            if (R.test(R.re.badgeClass, R.attr(cur, 'class'))) return true;
            if (cur === body) break;
            cur = R.parentEl(cur);
            ++depth;
        }
        return false;
    }

    function ravelIsCaptchaIframe(R, el) {
        if (!el || el === R.helperFrame || R.nodeTypeOf(el) !== 1 || !R.test(R.re.iframeTagRe, R.tag(el))) return false;
        return R.test(R.re.iframeSrc, R.attr(el, 'src')) || R.test(R.re.iframeTitle, R.attr(el, 'title'));
    }

    function ravelIsCaptchaResponseField(R, el) {
        if (!el || R.nodeTypeOf(el) !== 1) return false;
        return R.test(R.re.respField, R.attr(el, 'name')) || R.test(R.re.respField, R.attr(el, 'id'));
    }

    function ravelIsCaptchaImage(R, el) {
        if (!el || el === R.helperFrame || R.nodeTypeOf(el) !== 1) return false;
        if (!R.test(R.re.imgCanvasTagRe, R.tag(el))) return false;
        if (!ravelCaptchaElVisible(R, el, 16)) return false;
        const meta = R.attr(el, 'alt') + ' ' + R.attr(el, 'src') + ' ' + R.attr(el, 'id')
            + ' ' + R.attr(el, 'class') + ' ' + R.attr(el, 'aria-label');
        return R.test(R.re.imgCaptcha, meta);
    }

    function ravelElementId(R, el) {
        if (!el || R.nodeTypeOf(el) !== 1) return '';
        if (R.elId) {
            try { return R.str(R.apply(R.elId, el, [])); } catch (_) {}
        }
        return R.attr(el, 'id');
    }

    function ravelFieldLabelText(R, el) {
        if (!el || R.nodeTypeOf(el) !== 1) return '';
        let out = '';
        const elId = ravelElementId(R, el);
        if (elId) {
            const lbls = R.apply(R.docQsa, document, ['label[for]']);
            const n = R.listLength(lbls);
            for (let i = 0; i < n; ++i) {
                const lbl = R.listAt(lbls, i);
                if (lbl && R.attr(lbl, 'for') === elId) {
                    const t = ravelCaptchaVisibleText(R, lbl, 256);
                    if (t) out += ' ' + t;
                }
            }
        }
        try {
            const wrap = R.apply(R.elClosest, el, ['label']);
            if (wrap) {
                const t = ravelCaptchaVisibleText(R, wrap, 256);
                if (t) out += ' ' + t;
            }
        } catch (_) {}
        const labelledBy = R.trim(R.attr(el, 'aria-labelledby'));
        if (labelledBy) {
            const ids = R.apply(R.cw.String.prototype.split, labelledBy, [R.re.wsSplitRe]);
            for (let i = 0; i < ids.length; ++i) {
                if (!ids[i]) continue;
                const refEl = R.apply(R.docGetById, document, [ids[i]]);
                if (refEl) {
                    const t = ravelCaptchaVisibleText(R, refEl, 256);
                    if (t) out += ' ' + t;
                }
            }
        }
        return out;
    }

    function ravelInputType(R, el) {
        if (!el || R.nodeTypeOf(el) !== 1) return '';
        if (R.test(R.re.inputTagRe, R.tag(el)) && R.inpType) {
            try { return R.lower(R.apply(R.inpType, el, [])); } catch (_) {}
        }
        if (R.test(R.re.buttonTagRe, R.tag(el)) && R.btnType) {
            try { return R.lower(R.apply(R.btnType, el, [])); } catch (_) {}
        }
        return R.lower(R.attr(el, 'type'));
    }

    function ravelIsCaptchaAnswerFieldDirect(R, el) {
        if (!el || el === R.helperFrame || R.nodeTypeOf(el) !== 1) return false;
        const tag = R.tag(el);
        const isInp = R.test(R.re.inputTagRe, tag);
        const isTa = R.test(R.re.textareaTagRe, tag);
        if (!isInp && !isTa) return false;
        if (isInp && !R.test(R.re.textInputTypeRe, ravelInputType(R, el))) return false;
        if (!ravelCaptchaElVisible(R, el, 8)) return false;
        const meta = R.attr(el, 'name') + ' ' + ravelElementId(R, el) + ' ' + R.attr(el, 'class')
            + ' ' + R.attr(el, 'placeholder') + ' ' + R.attr(el, 'aria-label')
            + ' ' + ravelFieldLabelText(R, el);
        return R.test(R.re.answerField, meta);
    }

    function ravelContainsOrdinaryFormField(R, el) {
        if (!el) return false;
        const fields = R.apply(R.elQsa, el, [__RAVEL_CAP_ORDINARY_FIELD_SEL]);
        const n = R.listLength(fields);
        for (let i = 0; i < n; ++i) {
            const f = R.listAt(fields, i);
            if (!f || ravelIsCaptchaResponseField(R, f) || ravelIsCaptchaAnswerFieldDirect(R, f)) continue;
            if (ravelCaptchaElVisible(R, f, 8)) return true;
        }
        return false;
    }

    function ravelContainerHasRenderedContent(R, el) {
        if (!el || el === R.helperFrame || R.nodeTypeOf(el) !== 1) return false;
        if (R.test(R.re.iframeTagRe, R.tag(el))) return true;
        if (R.elShadowRoot) {
            try { if (R.apply(R.elShadowRoot, el, [])) return true; } catch (_) {}
        }
        const iframes = R.apply(R.elQsa, el, ['iframe']);
        const inLen = R.listLength(iframes);
        for (let i = 0; i < inLen; ++i) {
            const f = R.listAt(iframes, i);
            if (f && f !== R.helperFrame && !ravelIsInvisibleChallengeEl(R, f) && ravelCaptchaElVisible(R, f, 16))
                return true;
        }
        const controls = R.apply(R.elQsa, el, ['input:not([type="hidden"]),button,label,canvas,svg,img,[role="checkbox"],[role="button"]']);
        const cLen = R.listLength(controls);
        for (let i = 0; i < cLen; ++i) {
            const d = R.listAt(controls, i);
            if (!d || ravelIsCaptchaResponseField(R, d)) continue;
            if (ravelCaptchaElVisible(R, d, 10)) return true;
        }
        return ravelCaptchaVisibleText(R, el, 256).length > 0;
    }

    function ravelFindVisibleCaptchaWidgets(R) {
        const raw = [];
        const iframes = R.apply(R.docQsa, document, ['iframe']);
        const ifLen = R.listLength(iframes);
        for (let i = 0; i < ifLen; ++i) {
            const f = R.listAt(iframes, i);
            if (!f || f === R.helperFrame) continue;
            if (!ravelIsCaptchaIframe(R, f)) continue;
            if (ravelIsInvisibleChallengeEl(R, f)) continue;
            if (!ravelCaptchaElVisible(R, f, 16)) continue;
            R.push(raw, f);
            const wrap = R.apply(R.elClosest, f, [__RAVEL_CAP_WIDGET_CLASS_SEL]);
            if (wrap && !ravelIsInvisibleChallengeEl(R, wrap) && !ravelContainsOrdinaryFormField(R, wrap) && ravelCaptchaElVisible(R, wrap, 16)) {
                R.push(raw, wrap);
            }
        }

        const cands = R.apply(R.docQsa, document, [__RAVEL_CAP_CANDIDATE_SEL]);
        const cLen = R.listLength(cands);
        for (let i = 0; i < cLen; ++i) {
            const el = R.listAt(cands, i);
            if (!el || el === R.helperFrame) continue;
            if (ravelIsInvisibleChallengeEl(R, el)) continue;
            if (ravelContainsOrdinaryFormField(R, el)) continue;
            const hasCapClassOrId = R.test(R.re.capClass, R.attr(el, 'class')) || R.test(R.re.capId, ravelElementId(R, el));
            if (!hasCapClassOrId) {
                let okSitekey = false;
                if (R.elShadowRoot) {
                    try { okSitekey = !!R.apply(R.elShadowRoot, el, []); } catch (_) {}
                }
                if (!okSitekey) {
                    const subIframes = R.apply(R.elQsa, el, ['iframe']);
                    const sLen = R.listLength(subIframes);
                    for (let j = 0; j < sLen; ++j) {
                        const sf = R.listAt(subIframes, j);
                        if (sf && sf !== R.helperFrame && ravelIsCaptchaIframe(R, sf) && !ravelIsInvisibleChallengeEl(R, sf) && ravelCaptchaElVisible(R, sf, 16)) {
                            okSitekey = true;
                            break;
                        }
                    }
                }
                if (!okSitekey && R.test(R.re.sitekeyText, ravelCaptchaVisibleText(R, el, 256))) {
                    okSitekey = true;
                }
                if (!okSitekey) continue;
            }
            if (!ravelCaptchaElVisible(R, el, 16)) continue;
            if (!ravelContainerHasRenderedContent(R, el)) continue;
            R.push(raw, el);
        }

        const hasIframeOrContainer = raw.length > 0;

        // Text / image CAPTCHA images and canvases.
        const capImages = [];
        const imgs = R.apply(R.docQsa, document, ['img,canvas']);
        const imgLen = R.listLength(imgs);
        for (let i = 0; i < imgLen; ++i) {
            const im = R.listAt(imgs, i);
            if (im && ravelIsCaptchaImage(R, im)) {
                R.push(capImages, im);
                R.push(raw, im);
            }
        }

        // Direct text/image CAPTCHA answer inputs (+ their dedicated label[for]).
        const directAnswers = [];
        const inputs = R.apply(R.docQsa, document, ['input,textarea']);
        const inpLen = R.listLength(inputs);
        for (let i = 0; i < inpLen; ++i) {
            const inp = R.listAt(inputs, i);
            if (inp && ravelIsCaptchaAnswerFieldDirect(R, inp)) {
                R.push(directAnswers, inp);
                R.push(raw, inp);
                const id = ravelElementId(R, inp);
                if (id) {
                    const lbls = R.apply(R.docQsa, document, ['label[for]']);
                    const ln = R.listLength(lbls);
                    for (let j = 0; j < ln; ++j) {
                        const lbl = R.listAt(lbls, j);
                        if (lbl && R.attr(lbl, 'for') === id && !ravelContainsOrdinaryFormField(R, lbl) && ravelCaptchaElVisible(R, lbl, 1)) {
                            R.push(raw, lbl);
                        }
                    }
                }
            }
        }

        // Context-assisted sole-input rule for text/image CAPTCHA walls whose input lacks a clear attribute.
        // Only runs when no iframe/container CAPTCHA widget exists on the page so ordinary single-input forms
        // alongside reCAPTCHA/Turnstile are never misclassified.
        if (!hasIframeOrContainer) {
            const body = R.apply(R.docBody, document, []);
            const titleText = R.str(R.apply(R.docTitle, document, []));
            const bodyText = ravelCaptchaVisibleText(R, body, 4096, raw);
            const hasPrompt = capImages.length > 0
                || R.test(R.re.textEntryPrompt, titleText)
                || R.test(R.re.textEntryPrompt, bodyText);
            if (hasPrompt) {
                const forms = R.apply(R.docQsa, document, ['form']);
                const fn = R.listLength(forms);
                for (let i = 0; i < fn; ++i) {
                    const fm = R.listAt(forms, i);
                    if (!fm) continue;
                    const fFields = R.apply(R.elQsa, fm, [__RAVEL_CAP_ORDINARY_FIELD_SEL]);
                    const fLen = R.listLength(fFields);
                    const visFields = [];
                    let onlyTextLike = true;
                    for (let j = 0; j < fLen; ++j) {
                        const f = R.listAt(fFields, j);
                        if (!f || ravelIsCaptchaResponseField(R, f)) continue;
                        if (!ravelCaptchaElVisible(R, f, 8)) continue;
                        R.push(visFields, f);
                        const ft = R.tag(f);
                        if (!R.test(R.re.inputTagRe, ft) || !R.test(R.re.textInputTypeRe, ravelInputType(R, f))
                            || R.test(R.re.passwordEmailTypeRe, ravelInputType(R, f))) {
                            onlyTextLike = false;
                        }
                    }
                    if (onlyTextLike && visFields.length === 1 && R.indexOfArr(raw, visFields[0]) === -1) {
                        R.push(raw, visFields[0]);
                    }
                }
            }
        }

        const roots = [];
        for (let i = 0; i < raw.length; ++i) {
            const cand = raw[i];
            let covered = false;
            for (let j = 0; j < raw.length; ++j) {
                if (i === j) continue;
                const other = raw[j];
                if (other !== cand && R.apply(R.nodeContains, other, [cand]) === true) {
                    covered = true;
                    break;
                }
            }
            if (!covered && R.indexOfArr(roots, cand) === -1) R.push(roots, cand);
        }
        return roots;
    }

    function ravelFindOrdinaryFields(R, widgets) {
        const challengeForm = R.apply(R.docGetById, document, ['challenge-form']);
        const fields = R.apply(R.docQsa, document, [__RAVEL_CAP_ORDINARY_FIELD_SEL]);
        const n = R.listLength(fields);
        const out = [];
        for (let i = 0; i < n; ++i) {
            const f = R.listAt(fields, i);
            if (!f || f === R.helperFrame) continue;
            if (ravelIsCaptchaResponseField(R, f)) continue;
            if (ravelIsCaptchaAnswerFieldDirect(R, f)) continue;
            if (ravelIsInsideAny(R, f, widgets)) continue;
            if (challengeForm && (f === challengeForm || R.apply(R.nodeContains, challengeForm, [f]) === true)) continue;
            if (ravelCaptchaElVisible(R, f, 8)) R.push(out, f);
        }
        return out;
    }

    // How much of what a person sees belongs to a challenge: `hits(el, x, y)` says whether the topmost
    // element at a point does. Points outside the window can't be asked, so `asked` may be 0.
    function ravelAskPoints(R, left, top, right, bottom, steps, hits) {
        const l = R.max(left, 0);
        const t = R.max(top, 0);
        const r = R.min(right, R.winNum(R.winInnerW, 'innerWidth'));
        const b = R.min(bottom, R.winNum(R.winInnerH, 'innerHeight'));
        let asked = 0;
        let hit = 0;
        if (r - l < 8 || b - t < 8) return { asked, hit };
        for (let y = 0; y < steps; ++y) {
            for (let x = 0; x < steps; ++x) {
                const px = l + (r - l) * (x + 0.5) / steps;
                const py = t + (b - t) * (y + 0.5) / steps;
                const el = R.apply(R.docElFromPoint, document, [px, py]);
                if (!el) continue;
                ++asked;
                if (hits(el, px, py)) ++hit;
            }
        }
        return { asked, hit };
    }

    // Whether an element hides what is behind it, for sure: its own colour, as faint as everything around it
    // makes it. A picture or a gradient may be see-through, so it doesn't count.
    function ravelIsOpaque(R, el) {
        const color = R.css(R.apply(R.getStyle, window, [el]), 'background-color');
        const parts = R.match(color, R.re.numberRe);
        if (!parts || parts.length < 3) return false;
        let opacity = R.test(R.re.alphaRe, color) ? R.parseFloat(parts[parts.length - 1]) : 1;
        for (let cur = el; cur && R.nodeTypeOf(cur) === 1; cur = R.parentEl(cur)) {
            const st = R.apply(R.getStyle, window, [cur]);
            const own = R.parseFloat(R.css(st, 'opacity'));
            opacity *= (R.isNaN(own) ? 1 : own) * ravelCapFilterOpacity(R, st);
        }
        return opacity >= 0.5;
    }

    // Whether a person can see a point of `el`: nothing solid is over it there. What is over it may still
    // take the clicks, and an element that lets clicks through isn't in the list at all.
    function ravelIsSeenAt(R, el, x, y) {
        const stack = R.apply(R.docElsFromPoint, document, [x, y]);
        for (let i = 0; i < R.listLength(stack); ++i) {
            const at = R.listAt(stack, i);
            if (at === R.helperFrame) continue;
            if (at === el || R.apply(R.nodeContains, at, [el]) === true) return true;
            if (ravelIsOpaque(R, at)) return false;
        }
        return true;
    }

    // RAV-291: sites keep a challenge frame on ordinary pages for later, behind the page or a few pixels
    // small. A person can't see it, so it isn't a challenge now. One in a form or in a known CAPTCHA box
    // always counts, and so does any that shows, however small it is and whatever see-through thing lies
    // over it. (Acting on the frame itself is refused either way: ravelIsCaptchaTarget.)
    function ravelIsBackgroundFrame(R, el) {
        if (!ravelIsCaptchaIframe(R, el) || ravelElementForm(R, el)) return false;
        if (R.apply(R.elClosest, el, [__RAVEL_CAP_CANDIDATE_SEL + ',dialog,[role="dialog"]'])) return false;
        const rect = R.apply(R.elGetRect, el, []);
        if (!rect || typeof R.docElsFromPoint !== 'function') return false;
        // One that lets clicks through is never found at a point: it counts, unless it is put behind the page.
        const st = R.apply(R.getStyle, window, [el]);
        if (R.test(R.re.noneRe, R.css(st, 'pointer-events')) && !(R.parseFloat(R.css(st, 'z-index')) < 0)) return false;
        const seen = ravelAskPoints(R, rect.left, rect.top, rect.right, rect.bottom, 5,
            function(hit, x, y) { return ravelIsSeenAt(R, el, x, y); });
        return seen.asked > 0 && seen.hit === 0;
    }

    // Whether a click in the middle of an element would reach it, so nothing lies over it.
    function ravelIsOnTop(R, el) {
        const rect = R.apply(R.elGetRect, el, []);
        if (!rect) return false;
        const hit = R.apply(R.docElFromPoint, document, [rect.left + rect.width / 2, rect.top + rect.height / 2]);
        return !!hit && (hit === el || R.apply(R.nodeContains, el, [hit]) === true);
    }

    // `over`: count only what lies in this rectangle.
    function ravelVisibleControlCount(R, root, widgets, enough, onTop, over) {
        const all = R.apply(R.elQsa, root, ['a[href],button,[role="button"],[role="link"],[role="tab"]']);
        const n = R.listLength(all);
        let count = 0;
        for (let i = 0; i < n && count < enough; ++i) {
            const c = R.listAt(all, i);
            if (!c || ravelIsInsideAny(R, c, widgets) || !ravelCaptchaElVisible(R, c, 8) || (onTop && !ravelIsOnTop(R, c))) continue;
            if (over) {
                const rect = R.apply(R.elGetRect, c, []);
                const x = rect.left + rect.width / 2;
                const y = rect.top + rect.height / 2;
                if (x < over.left || x > over.right || y < over.top || y > over.bottom) continue;
            }
            ++count;
        }
        return count;
    }

    // A page a person can use: a field, or a main part or post with several links or buttons of its own
    // (a challenge page has at most a few, around the challenge). `onTop`: only what nothing lies over.
    function ravelHasUsablePage(R, ordinaryFields, widgets, onTop) {
        for (let i = 0; i < ordinaryFields.length; ++i) {
            if (!onTop || ravelIsOnTop(R, ordinaryFields[i])) return true;
        }
        const parts = R.apply(R.docQsa, document, ['main,[role="main"],article,[role="article"],[role="feed"]']);
        const n = R.min(R.listLength(parts), 40);
        for (let i = 0; i < n; ++i) {
            const part = R.listAt(parts, i);
            if (!part || ravelIsInsideAny(R, part, widgets)) continue;
            let holdsChallenge = false;
            for (let j = 0; j < widgets.length && !holdsChallenge; ++j)
                holdsChallenge = R.apply(R.nodeContains, part, [widgets[j]]) === true;
            if (!holdsChallenge && ravelCaptchaElVisible(R, part, 16) && ravelVisibleControlCount(R, part, widgets, 5, onTop) >= 5)
                return true;
        }
        return false;
    }

    // A challenge drawn over most of the window, whatever is behind it: the frame itself, or the
    // backdrop it sits on (a floating box with nothing else to use in it). Not one that only shows
    // through the gaps of a page whose own links, buttons or fields are on top.
    function ravelChallengeCoversPage(R, widgets, ordinaryFields) {
        if (!widgets.length) return false;
        const known = [];
        const isBackdrop = [];
        const hits = function(el) {
            if (ravelIsInsideAny(R, el, widgets)) return true;
            const at = R.indexOfArr(known, el);
            if (at !== -1) return isBackdrop[at];
            let holds = false;
            for (let i = 0; i < widgets.length && !holds; ++i)
                holds = R.apply(R.nodeContains, el, [widgets[i]]) === true;
            let backdrop = holds && el !== R.apply(R.docBody, document, []) && el !== R.apply(R.docEl, document, []);
            for (let i = 0; i < ordinaryFields.length && backdrop; ++i)
                backdrop = R.apply(R.nodeContains, el, [ordinaryFields[i]]) !== true;
            if (backdrop) {
                const position = R.css(R.apply(R.getStyle, window, [el]), 'position');
                backdrop = (position === 'fixed' || position === 'absolute')
                    && ravelCaptchaVisibleText(R, el, 500, widgets).length < 500
                    && ravelVisibleControlCount(R, el, widgets, 5, false) < 5;
            }
            R.push(known, el);
            R.push(isBackdrop, backdrop);
            return backdrop;
        };
        const seen = ravelAskPoints(R, 0, 0, R.winNum(R.winInnerW, 'innerWidth'), R.winNum(R.winInnerH, 'innerHeight'), 6, hits);
        return seen.asked > 0 && seen.hit >= seen.asked * 0.6 && !ravelHasUsablePage(R, ordinaryFields, widgets, true);
    }

    // Whether every challenge lies behind a page in use: links and buttons of the page are on top of it.
    function ravelIsBehindThePage(R, widgets) {
        const body = R.apply(R.docBody, document, []);
        for (let i = 0; i < widgets.length; ++i) {
            if (!ravelIsCaptchaIframe(R, widgets[i])) return false;
            const rect = R.apply(R.elGetRect, widgets[i], []);
            if (!rect || ravelVisibleControlCount(R, body, widgets, 5, true, rect) < 5) return false;
        }
        return widgets.length > 0;
    }

    // interstitial: the challenge is the page, so nothing else can be read or used.
    // widget: a challenge on a page that can be used, or an unclear case: give the page, with a warning,
    // and refuse the challenge and what sends a form. `widgets.unsure`: something says there is a challenge,
    // but not where it is, so any form may be its form (ravelIsNearUnsureChallenge).
    // What says that a challenge is showing (an id, a title, a phrase) never ends in 'none'.
    function ravelDetectCaptchaState(R) {
        const found = ravelFindVisibleCaptchaWidgets(R);
        const widgets = [];
        for (let i = 0; i < found.length; ++i) {
            if (!ravelIsBackgroundFrame(R, found[i])) R.push(widgets, found[i]);
        }
        const ordinaryFields = ravelFindOrdinaryFields(R, found);
        if (ravelChallengeCoversPage(R, widgets, ordinaryFields)) return { state: 'interstitial', widgets };
        const hasField = ordinaryFields.length > 0;
        let unsure = false;

        const interstitialIds = ['cf-challenge-running', 'challenge-running', 'challenge-form'];
        for (let i = 0; i < interstitialIds.length; ++i) {
            const el = R.apply(R.docGetById, document, [interstitialIds[i]]);
            if (el && (ravelCaptchaElVisible(R, el, 1) || ravelCaptchaVisibleText(R, el, 256).length > 0)) {
                if (!hasField) return { state: 'interstitial', widgets };
                unsure = true;
                let holdsField = false;
                for (let j = 0; j < ordinaryFields.length && !holdsField; ++j)
                    holdsField = R.apply(R.nodeContains, el, [ordinaryFields[j]]) === true;
                if (!holdsField && R.indexOfArr(widgets, el) === -1) R.push(widgets, el);
            }
        }

        const titleText = R.str(R.apply(R.docTitle, document, []));
        const body = R.apply(R.docBody, document, []);
        const nonWidgetBodyText = ravelCaptchaVisibleText(R, body, 4096, found);
        if ((R.test(R.re.interstitial, titleText) && nonWidgetBodyText.length < 1500)
            || (R.test(R.re.interstitial, nonWidgetBodyText) && nonWidgetBodyText.length < 1200)) {
            if (!hasField) return { state: 'interstitial', widgets };
            unsure = unsure || widgets.length === 0;
        }
        if (unsure) {
            widgets.unsure = true;
            return { state: 'widget', widgets };
        }

        if (widgets.length > 0) {
            if (!hasField && nonWidgetBodyText.length < 500 && !ravelIsBehindThePage(R, widgets)) {
                return { state: 'interstitial', widgets };
            }
            return { state: 'widget', widgets };
        }
        // Only a frame in the background, and hardly a page yet: say so, but don't refuse.
        if (found.length > 0 && nonWidgetBodyText.length < 500 && !ravelHasUsablePage(R, ordinaryFields, found, false))
            return { state: 'widget', widgets: found };
        return { state: 'none', widgets: [] };
    }

    // Everything a control is called: its snapshot name, and each other way to name it, as one of them may say
    // "Verify you are human" and another only "Check". What a person wrote in a field is not its name.
    function ravelControlNames(R, control) {
        const field = R.apply(R.elMatches, control, ['textarea,select,[contenteditable]:not([contenteditable="false"]),'
            + 'input:not([type="submit"]):not([type="button"]):not([type="reset"]):not([type="image"]):not([type="checkbox"]):not([type="radio"])']);
        let names = R.attr(control, 'aria-label') + ' ' + R.attr(control, 'title') + ' ' + R.attr(control, 'placeholder')
            + ' ' + R.attr(control, 'alt') + ' ' + ravelFieldLabelText(R, control);
        if (field) return { field, names };
        names += ' ' + R.attr(control, 'value') + ' ' + ravelCaptchaVisibleText(R, control, 256);
        const shown = ravelAccessibleName(control).name;
        if (shown !== R.attr(control, 'name')) names += ' ' + shown; // nobody sees the name attribute
        const inside = R.apply(R.elQsa, control, ['[alt],[aria-label],[title],title']);
        for (let i = 0; i < R.min(R.listLength(inside), 50); ++i) {
            const el = R.listAt(inside, i);
            names += ' ' + R.attr(el, 'alt') + ' ' + R.attr(el, 'aria-label') + ' ' + R.attr(el, 'title')
                + (R.lower(R.tag(el)) === 'title' ? ' ' + R.str(el.textContent) : '');
        }
        return { field, names };
    }

    // On a page with a challenge somewhere: an assistant may use links and fields, but no control that names
    // the challenge, no button or box without a name, and nothing that is not a control at all (it may hold a
    // closed shadow root).
    function ravelIsNearUnsureChallenge(R, el) {
        if (el === R.apply(R.docBody, document, []) || el === R.apply(R.docEl, document, [])) return false;
        const control = R.apply(R.elClosest, el, ['a[href],button,input,select,textarea,label,summary,[role="button"],[role="link"],[role="tab"],'
            + '[role="textbox"],[role="checkbox"],[role="radio"],[role="combobox"],[role="menuitem"],[contenteditable]:not([contenteditable="false"])']);
        if (!control) return true;
        let said;
        try { said = ravelControlNames(R, control); } catch (_) { return true; }
        if (R.test(R.re.interstitial, said.names) || R.test(R.re.challengeName, said.names)) return true;
        return !said.field && !R.apply(R.elMatches, control, ['a[href]']) && R.trim(said.names) === '';
    }

    function ravelIsCaptchaTarget(R, el, widgets) {
        if (ravelIsCaptchaPart(R, el, widgets)) return true;
        return !!(widgets.unsure && el && el !== R.helperFrame && R.nodeTypeOf(el) === 1 && ravelIsNearUnsureChallenge(R, el));
    }

    // Part of a challenge that was found. For reading: a snapshot leaves only this out.
    function ravelIsCaptchaPart(R, el, widgets) {
        if (!el || el === R.helperFrame || R.nodeTypeOf(el) !== 1) return false;
        if (ravelIsInsideAny(R, el, widgets)) return true;
        if (ravelIsCaptchaIframe(R, el) && !ravelIsInvisibleChallengeEl(R, el)) return true;
        if (ravelIsCaptchaResponseField(R, el)) return true;
        if (ravelIsCaptchaAnswerFieldDirect(R, el)) return true;
        if (ravelIsCaptchaImage(R, el)) return true;
        if (R.test(R.re.labelTagRe, R.tag(el))) {
            const forId = R.trim(R.attr(el, 'for'));
            if (forId) {
                const targetEl = R.apply(R.docGetById, document, [forId]);
                if (targetEl && (ravelIsInsideAny(R, targetEl, widgets) || ravelIsCaptchaAnswerFieldDirect(R, targetEl)))
                    return true;
            }
        }
        if (R.test(R.re.capClass, R.attr(el, 'class')) && !ravelIsInvisibleChallengeEl(R, el)) return true;
        return false;
    }

    function ravelElementForm(R, el) {
        if (!el || R.nodeTypeOf(el) !== 1) return null;
        const t = R.tag(el);
        try {
            if (R.test(R.re.inputTagRe, t) && R.inpForm) {
                const f = R.apply(R.inpForm, el, []);
                if (f) return f;
            } else if (R.test(R.re.buttonTagRe, t) && R.btnForm) {
                const f = R.apply(R.btnForm, el, []);
                if (f) return f;
            } else if (R.test(R.re.selectTagRe, t) && R.selForm) {
                const f = R.apply(R.selForm, el, []);
                if (f) return f;
            } else if (R.test(R.re.textareaTagRe, t) && R.taForm) {
                const f = R.apply(R.taForm, el, []);
                if (f) return f;
            }
        } catch (_) {}
        const formId = R.trim(R.attr(el, 'form'));
        if (formId) {
            const byId = R.apply(R.docGetById, document, [formId]);
            if (byId && R.test(R.re.formTagRe, R.tag(byId))) return byId;
        }
        try {
            return R.apply(R.elClosest, el, ['form']);
        } catch (_) {
            return null;
        }
    }

    function ravelGuardedFormsInfo(R, widgets) {
        const forms = [];
        let hasUnscoped = widgets.unsure === true;
        for (let i = 0; i < widgets.length; ++i) {
            const f = ravelElementForm(R, widgets[i]);
            if (!f) {
                hasUnscoped = true;
            } else if (R.indexOfArr(forms, f) === -1) {
                R.push(forms, f);
            }
        }
        return { forms, hasUnscoped };
    }

    function ravelIsSubmitControl(R, el) {
        const body = R.apply(R.docBody, document, []);
        const docEl = R.apply(R.docEl, document, []);
        let cur = el;
        let depth = 0;
        while (cur && R.nodeTypeOf(cur) === 1 && depth < 8) {
            if (cur === body || cur === docEl) break;
            const t = R.tag(cur);
            if (R.test(R.re.formTagRe, t)) break;
            if (R.test(R.re.buttonTagRe, t)) {
                const bt = ravelInputType(R, cur);
                if (!bt || R.test(R.re.submitTypeRe, bt)) return cur;
                return null;
            }
            if (R.test(R.re.inputTagRe, t)) {
                if (R.test(R.re.submitInputTypeRe, ravelInputType(R, cur))) return cur;
                return null;
            }
            cur = R.parentEl(cur);
            ++depth;
        }
        return null;
    }

    function ravelIsBlockedSubmitClick(R, el, captcha) {
        if (!captcha || captcha.state !== 'widget' || !el) return false;
        const ctrl = ravelIsSubmitControl(R, el);
        if (!ctrl) return false;
        const info = ravelGuardedFormsInfo(R, captcha.widgets);
        if (info.hasUnscoped) return true;
        const f = ravelElementForm(R, ctrl);
        return !!(f && R.indexOfArr(info.forms, f) !== -1);
    }

    function ravelIsBlockedSubmitKey(R, activeEl, keyName, captcha) {
        if (!captcha || captcha.state !== 'widget' || !activeEl) return false;
        const k = R.lower(R.trim(keyName));
        const rawSpace = R.str(keyName) === ' ';
        if ((k === 'enter' || k === 'space' || rawSpace) && ravelIsBlockedSubmitClick(R, activeEl, captcha))
            return true;
        if (k === 'enter') {
            if (R.test(R.re.textareaTagRe, R.tag(activeEl)) || R.isContentEditable(activeEl))
                return false;
            const f = ravelElementForm(R, activeEl);
            if (!f) return false;
            const info = ravelGuardedFormsInfo(R, captcha.widgets);
            return info.hasUnscoped || R.indexOfArr(info.forms, f) !== -1;
        }
        return false;
    }

    function ravelIsEmbeddedFrameEl(R, el) {
        return !!(el && R.nodeTypeOf(el) === 1 && R.test(R.re.frameTagsRe, R.tag(el)));
    }

    function ravelIsFrameBlockedKey(R, keyName) {
        if (R.str(keyName) === ' ') return true;
        const k = R.lower(R.trim(keyName));
        return k === 'space' || k === 'enter' || k === 'arrowup' || k === 'arrowdown'
            || k === 'arrowleft' || k === 'arrowright' || k === 'backspace';
    }

    function ravelWithSubmitGuard(R, captcha, fn) {
        if (!captcha || captcha.state !== 'widget') {
            fn();
            return false;
        }
        const info = ravelGuardedFormsInfo(R, captcha.widgets);
        const isGuardedForm = function(fm) {
            return !!(fm && (info.hasUnscoped || R.indexOfArr(info.forms, fm) !== -1));
        };
        let blocked = false;
        const formProto = (typeof HTMLFormElement !== 'undefined' && HTMLFormElement) ? HTMLFormElement.prototype : null;
        const getOwnDesc = Object.getOwnPropertyDescriptor;
        const defProp = Object.defineProperty;
        const origSubmitDesc = formProto ? getOwnDesc(formProto, 'submit') : null;
        const origReqSubmitDesc = formProto ? getOwnDesc(formProto, 'requestSubmit') : null;
        const origSubmitFn = origSubmitDesc && typeof origSubmitDesc.value === 'function' ? origSubmitDesc.value : null;
        const origReqSubmitFn = origReqSubmitDesc && typeof origReqSubmitDesc.value === 'function' ? origReqSubmitDesc.value : null;
        const onSubmitEvt = function(ev) {
            if (ev && isGuardedForm(ev.target)) {
                blocked = true;
                try { ev.preventDefault(); } catch (_) {}
                try { ev.stopImmediatePropagation(); } catch (_) {}
            }
        };
        const etAdd = (R.cw.EventTarget && R.cw.EventTarget.prototype && R.cw.EventTarget.prototype.addEventListener) || null;
        const etRemove = (R.cw.EventTarget && R.cw.EventTarget.prototype && R.cw.EventTarget.prototype.removeEventListener) || null;
        let listenerAttached = false;
        let patchedSubmit = false;
        let patchedReqSubmit = false;
        try {
            if (etAdd) {
                R.apply(etAdd, window, ['submit', onSubmitEvt, true]);
                listenerAttached = true;
            } else if (typeof window.addEventListener === 'function') {
                window.addEventListener('submit', onSubmitEvt, true);
                listenerAttached = true;
            }
            if (formProto && origSubmitFn) {
                defProp(formProto, 'submit', {
                    value: function() {
                        if (isGuardedForm(this)) {
                            blocked = true;
                            return;
                        }
                        return R.apply(origSubmitFn, this, arguments);
                    },
                    configurable: true,
                    writable: true,
                    enumerable: !!(origSubmitDesc && origSubmitDesc.enumerable)
                });
                patchedSubmit = true;
            }
            if (formProto && origReqSubmitFn) {
                defProp(formProto, 'requestSubmit', {
                    value: function() {
                        if (isGuardedForm(this)) {
                            blocked = true;
                            return;
                        }
                        return R.apply(origReqSubmitFn, this, arguments);
                    },
                    configurable: true,
                    writable: true,
                    enumerable: !!(origReqSubmitDesc && origReqSubmitDesc.enumerable)
                });
                patchedReqSubmit = true;
            }
            fn();
        } finally {
            if (patchedSubmit && formProto && origSubmitDesc) {
                try { defProp(formProto, 'submit', origSubmitDesc); } catch (_) { try { formProto.submit = origSubmitFn; } catch (__) {} }
            }
            if (patchedReqSubmit && formProto && origReqSubmitDesc) {
                try { defProp(formProto, 'requestSubmit', origReqSubmitDesc); } catch (_) { try { formProto.requestSubmit = origReqSubmitFn; } catch (__) {} }
            }
            if (listenerAttached) {
                try {
                    if (etRemove) R.apply(etRemove, window, ['submit', onSubmitEvt, true]);
                    else if (typeof window.removeEventListener === 'function') window.removeEventListener('submit', onSubmitEvt, true);
                } catch (_) {}
            }
        }
        return blocked;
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
