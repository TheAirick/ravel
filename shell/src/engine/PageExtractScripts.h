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
// The isolated world has pristine JavaScript prototypes, but named controls
// still override properties on Document and HTMLFormElement. Resolve WebIDL
// members on prototypes, including for another same-origin document.
#define RAVEL_SAFE_DOM_JS R"RAVEL_SAFE(
    const __S = (() => {
        const apply = Reflect.apply;
        const descriptor = Object.getOwnPropertyDescriptor;
        const cache = new Map();
        const member = (obj, key) => {
            const proto = Object.getPrototypeOf(obj);
            if (!cache.has(proto)) cache.set(proto, new Map());
            const members = cache.get(proto);
            if (!members.has(key)) {
                for (let p = proto; p; p = Object.getPrototypeOf(p)) {
                    const d = descriptor(p, key);
                    if (d) { members.set(key, d); break; }
                }
            }
            return members.get(key);
        };
        const get = (obj, key) => {
            const d = member(obj, key);
            return d && d.get ? apply(d.get, obj, []) : undefined;
        };
        const call = (obj, key, ...args) => apply(member(obj,key).value, obj, args);
        const set = (obj,key,value) => apply(member(obj,key).set, obj, [value]);
        const has = (obj,key) => !!member(obj,key);
        const type = descriptor(Node.prototype, 'nodeType').get;
        const isDoc = root => root && apply(type,root,[]) === 9;
        const byId = (root,id) => isDoc(root) ? apply(Document.prototype.getElementById,root,[id]) : call(root,'getElementById',id);
        const key = Symbol.for('ravel-agent-internal');
        if (!globalThis[key]) {
            const state = { refs: new Map(), sensitive: new WeakSet(), roots: new WeakSet() };
            const observe = root => {
                if (!root || state.roots.has(root)) return;
                state.roots.add(root);
                const mark = el => {
                    if (get(el,'type') === 'password') state.sensitive.add(el);
                };
                const scan = node => {
                    if (apply(type,node,[]) === 1) mark(node);
                    if (![1,9,11].includes(apply(type,node,[]))) return;
                    for (const input of call(node,'querySelectorAll','input[type=password i]')) mark(input);
                };
                const observer = new MutationObserver(records => {
                    for (const r of records) {
                        if (r.attributeName === 'type') {
                            if (String(r.oldValue).toLowerCase() === 'password') state.sensitive.add(r.target);
                            mark(r.target);
                        }
                        for (const node of r.addedNodes) scan(node);
                    }
                });
                observer.observe(root,{subtree:true,childList:true,attributes:true,attributeFilter:['type'],attributeOldValue:true});
                scan(root);
            };
            state.observe = observe;
            Object.defineProperty(globalThis,key,{value:state});
        }
        return {get, set, has, call, byId, state:globalThis[key]};
    })();
)RAVEL_SAFE"

#define RAVEL_TEXT_VISIBILITY_HELPER_JS RAVEL_SAFE_DOM_JS R"RAVEL_VIS_JS(
    __S.state.observe(document);
    const __deadline = Date.now() + 1500;
    let __remainingNodes = 20000;
    const __visibleCache = new WeakMap();
    const __labelMaps = new WeakMap();
    function ravelLabels(el) {
        const root = __S.call(el,'getRootNode');
        if (!__labelMaps.has(root)) {
            const labels = new Map();
            const nodes = __S.call(root,'querySelectorAll','label[for]');
            for (let i = 0; i < Math.min(20000,nodes.length) && Date.now() < __deadline; ++i) {
                const label = nodes[i];
                const id = __S.call(label,'getAttribute','for');
                if (!labels.has(id)) labels.set(id, []);
                labels.get(id).push(label);
            }
            __labelMaps.set(root, labels);
        }
        return __labelMaps.get(root).get(__S.get(el,'id')) || [];
    }
    function ravelDeepActiveElement() {
        let el = __S.get(document,'activeElement');
        for (let depth = 0; el && depth < 16; ++depth) {
            const root = __S.get(el,'shadowRoot');
            if (!root) return el;
            __S.state.observe(root);
            const inner = __S.get(root,'activeElement');
            if (!inner) return el;
            el = inner;
        }
        if (el) throw new Error('Shadow depth exceeded');
        return null;
    }
    function isSensitiveInput(el) {
        if (!el || __S.get(el,'nodeType') !== 1) return false;
        const seenSensitive = __S.state.sensitive;
        if (seenSensitive.has(el)) return true;
        const tag = (__S.get(el,'tagName') || '').toLowerCase();
        const editable = __S.get(el,'isContentEditable');
        if (tag !== 'input' && tag !== 'textarea' && tag !== 'select' && !editable && !__S.call(el,'hasAttribute','contenteditable'))
            return false;

        function isOwnSensitive(node) {
            const style = getComputedStyle(node);
            if (/disc|circle|square/i.test([style.getPropertyValue('-webkit-text-security'),
                style.getPropertyValue('text-security'), (__S.call(node,'getAttribute','style') || '').match(/(?:-webkit-)?text-security\s*:\s*(disc|circle|square)/i)].join(' ')))
                return true;

            const propType = ('' + (__S.get(node,'type') || '')).toLowerCase();
            const attrType = ('' + (__S.call(node,'getAttribute','type') || '')).toLowerCase();
            if (propType === 'password' || attrType === 'password') {
                return true;
            }
            if (__S.call(node,'getAttribute','data-ravel-was-password') === 'true')
                return true;

            const ac = ('' + (__S.call(node,'getAttribute','autocomplete') || '')).toLowerCase();
            if (ac) {
                const tokens = ac.split(/\s+/);
                const sensitiveAc = [
                    'current-password', 'new-password', 'one-time-code',
                    'cc-number', 'cc-csc', 'cc-exp', 'cc-exp-month', 'cc-exp-year',
                    'cc-name', 'cc-given-name', 'cc-additional-name', 'cc-family-name', 'cc-type'
                ];
                for (const t of tokens) {
                    if (sensitiveAc.indexOf(t) !== -1 || t.indexOf('cc-') === 0) {
                        return true;
                    }
                }
            }

            const labelTexts = [];
            const extractLabelText = (lbl) => {
                if (!lbl) return;
                if (labelTexts.length >= 64 || Date.now() > __deadline) throw new Error('Label budget exhausted');
                let txt = '';
                const walker = __S.call(document,'createTreeWalker',lbl, NodeFilter.SHOW_TEXT);
                let textNode;
                while (txt.length < 4096 && (textNode = __S.call(walker,'nextNode'))) {
                    if (--__remainingNodes < 0 || Date.now() > __deadline) throw new Error('Label budget exhausted');
                    const parentTag = __S.get(textNode,'parentElement') ? (__S.get(__S.get(textNode,'parentElement'),'tagName') || '').toLowerCase() : '';
                    if (parentTag === 'option' || parentTag === 'select' || parentTag === 'script' || parentTag === 'style')
                        continue;
                    txt += ' ' + (__S.get(textNode,'nodeValue') || '').slice(0,4096);
                }
                if (txt.trim()) labelTexts.push(txt.trim());
            };
            try {
                if (ravelLabels(node).length) {
                    for (let i = 0; i < ravelLabels(node).length; ++i)
                        extractLabelText(ravelLabels(node)[i]);
                }
                if (__S.has(node,'closest')) {
                    const wrapLbl = __S.call(node,'closest','label');
                    if (wrapLbl) extractLabelText(wrapLbl);
                }
                const labelledBy = ('' + (__S.call(node,'getAttribute','aria-labelledby') || '')).trim();
                if (labelledBy.length > 1024) return true;
                if (labelledBy) {
                    for (const lid of labelledBy.split(/\s+/)) {
                        const refEl = __S.byId(__S.call(node, 'getRootNode'), lid);
                        if (refEl) extractLabelText(refEl);
                    }
                }
            } catch (_) { return true; }

            const hints = [
                __S.call(node,'getAttribute','name') || '',
                __S.call(node,'getAttribute','id') || '',
                __S.call(node,'getAttribute','aria-label') || '',
                __S.call(node,'getAttribute','placeholder') || '',
                __S.call(node,'getAttribute','data-testid') || '',
                labelTexts.join(' ')
            ].join(' ').toLowerCase();
            if (/(?:pass(?:word|code|phrase)?|\bpwd\b|one[-_\s]?time(?:[-_\s]?code)?|\botp\b|totp|\b2fa\b|\bmfa\b|\bcvv\b|\bcvc\b|\bcsc\b|security[-_\s]?code|card[-_\s]?num(?:ber)?|cc[-_\s]?(?:num|exp|csc|cvc|cvv)|credit[-_\s]?card|expir(?:y|ation)|\bssn\b|social[-_\s]?security|\bpin\b|secret|api[-_\s]?key|access[-_\s]?token|auth[-_\s]?token)/i.test(hints)) {
                return true;
            }
            return false;
        }

        let p = el;
        for (let depth = 0; depth <= 16; ++depth) {
            if (seenSensitive.has(p) || isOwnSensitive(p)) {
                seenSensitive.add(p);
                seenSensitive.add(el);
                return true;
            }
            if (!editable) return false;
            p = __S.get(p,'parentElement');
            if (!p || !__S.get(p,'isContentEditable')) return false;
        }
        // A deeper editable chain may still contain a sensitive ancestor.
        return true;
    }

    let __hiddenFiltered = 0;
    const __hiddenCounted = (typeof WeakSet === 'function') ? new WeakSet() : null;
    const __INVISIBLE_CHARS_RE = /[\u00AD\u061C\uFE00-\uFE0F\u200B-\u200F\u202A-\u202E\u2060-\u2064\u2066-\u2069\uFEFF]|\uDB40[\uDC00-\uDC7F\uDD00-\uDDEF]/g;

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
            if (!/^https?:$/.test(u.protocol)) return '';
            u.search = '';
            u.hash = '';
            return ravelStripInvisible(u.toString(), false).slice(0,512);
        } catch (_) { return ''; }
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
        if (!el || __S.get(el,'nodeType') !== 1) return 'hidden';
        if (el === __S.get(document,'body') || el === __S.get(document,'documentElement')) return 'hidden';
        if (__hiddenCounted) {
            if (!__hiddenCounted.has(el)) {
                const hasContent = !!__S.get(el,'firstChild');
                const isCtrl = !!(__S.has(el,'matches') && __S.call(el,'matches','a,button,input,textarea,select,summary'));
                if (hasContent || isCtrl) {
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
        if (!el || !st || false) return false;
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
        if ((clipsX || clipsY) && __S.has(el,'getBoundingClientRect')) {
            const cr = __S.call(el,'getBoundingClientRect');
            if (cr && ((clipsX && cr.width <= 1) || (clipsY && cr.height <= 1))) {
                return true;
            }
        }
        return false;
    }

    function ravelHasZeroTransform(el, st) {
        if (!el || !st || false) return false;
        const tr = ('' + (st.transform || '')).trim().toLowerCase();
        if (!tr || tr === 'none') return false;
        if (__S.has(el,'getBoundingClientRect')) {
            const cr = __S.call(el,'getBoundingClientRect');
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
        if (!el || __S.get(el,'nodeType') !== 1) return false;
        if (__S.get(el,'tagName') === 'DETAILS' && !__S.get(el,'open')) return true;
        if (typeof getComputedStyle !== 'function') return true;
        try {
            const st = getComputedStyle(el);
            if (!st) return false;
            const fs = parseFloat(st.fontSize);
            if (!Number.isNaN(fs) && fs < 4) return true;
            const bgClip = ('' + (st.backgroundClip || (st.getPropertyValue ? st.getPropertyValue('background-clip') : '') || '')).toLowerCase();
            const wkBgClip = ('' + (st.webkitBackgroundClip || (st.getPropertyValue ? st.getPropertyValue('-webkit-background-clip') : '') || '')).toLowerCase();
            const bgImg = ('' + (st.backgroundImage || (st.getPropertyValue ? st.getPropertyValue('background-image') : '') || '')).toLowerCase().trim();
            const isGradientText = (bgClip.indexOf('text') !== -1 || wkBgClip.indexOf('text') !== -1)
                && bgImg.length > 0 && bgImg !== 'none';
            if (!isGradientText && ravelColorAlpha(st.color) < 0.05) return true;
            if (!isGradientText) {
                for (let p = el, n = 0; p && n < 64; p = __S.get(p,'parentElement'), n++) {
                    const bg = getComputedStyle(p);
                    if (bg.backgroundImage && bg.backgroundImage !== 'none') break;
                    if (ravelColorAlpha(bg.backgroundColor) > 0.95)
                        return st.color === bg.backgroundColor;
                    if (!__S.get(p,'parentElement') && st.color === 'rgb(255, 255, 255)') return true;
                }
            }
        } catch (_) { return true; }
        return false;
    }

    function ravelTextVisibility(el) {
        if (!el || Date.now() > __deadline) return 'hidden';
        if (!__visibleCache.has(el)) __visibleCache.set(el, ravelCheckVisibility(el));
        return __visibleCache.get(el);
    }
    function ravelCheckVisibility(el) {
        if (!el || __S.get(el,'nodeType') !== 1) return 'hidden';
        const tag = (__S.get(el,'tagName') || '').toUpperCase();
        if (tag === 'SCRIPT' || tag === 'STYLE' || tag === 'NOSCRIPT' || tag === 'TEMPLATE' || tag === 'HEAD') {
            return 'hidden';
        }
        let opacityProduct = 1.0;
        let cur = el;
        let depth = 0;
        while (cur && __S.get(cur,'nodeType') === 1) {
            if (++depth > 64) return 'hidden';
            if (__S.get(cur,'tagName') === 'OPTION' || (__S.get(cur,'tagName') === 'INPUT' && __S.get(cur,'type') === 'hidden')) return 'hidden';
            const parent = __S.get(cur,'parentElement');
            if (parent && __S.get(parent,'tagName') === 'DETAILS' && !__S.get(parent,'open') && __S.get(cur,'tagName') !== 'SUMMARY')
                return __ravelMarkHidden(cur);
            if (__S.get(cur,'hidden') || (__S.has(cur,'hasAttribute') && __S.call(cur,'hasAttribute','hidden'))) {
                return __ravelMarkHidden(cur);
            }
            if (__S.get(cur,'inert') || (__S.has(cur,'hasAttribute') && __S.call(cur,'hasAttribute','inert'))) {
                return __ravelMarkHidden(cur);
            }
            if (__S.has(cur,'getAttribute') && __S.call(cur,'getAttribute','aria-hidden') === 'true') {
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

            cur = __S.get(cur,'parentElement') || __S.get(__S.call(cur,'getRootNode'),'host');
        }

        if (el === __S.get(document,'body') || el === __S.get(document,'documentElement')) return 'visible';
        // Leaf invisible-ink check (containers with children may reset font-size:0 for inline-block layout;
        // direct text nodes under such containers are filtered by ravelElementInkHidden).
        if ((!__S.get(el,'children') || __S.get(el,'children').length === 0) && ravelElementInkHidden(el)) {
            return __ravelMarkHidden(el);
        }

        // Offscreen bounding rect check.
        if (__S.has(el,'getBoundingClientRect')) {
            try {
                const r = __S.call(el,'getBoundingClientRect');
                if (r) {
                    if ((r.width <= 0 || r.height <= 0) && getComputedStyle(el).display !== 'contents')
                        return __ravelMarkHidden(el);
                    if (tag === 'IMG' && (r.width < 16 || r.height < 16
                        || ['width','height'].some(k => __S.call(el,'hasAttribute',k) && parseFloat(__S.call(el,'getAttribute',k)) < 16))) return __ravelMarkHidden(el);
                    const sx = window.scrollX || window.pageXOffset || 0;
                    const sy = window.scrollY || window.pageYOffset || 0;
                    const dl = r.left + sx;
                    const dr = r.right + sx;
                    const dt = r.top + sy;
                    const db = r.bottom + sy;
                    if (dr < 0 || db < 0) {
                        return __ravelMarkHidden(el);
                    }
                    const de = __S.get(document,'documentElement');
                    const bd = __S.get(document,'body');
                    const maxW = Math.max(de ? __S.get(de,'scrollWidth') : 0, bd ? __S.get(bd,'scrollWidth') : 0, window.innerWidth || 0);
                    const maxH = Math.max(de ? __S.get(de,'scrollHeight') : 0, bd ? __S.get(bd,'scrollHeight') : 0, window.innerHeight || 0);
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

    function ravelExtractVisibleText(rootEl, maxLen = 512000, exclude = null) {
        let out = '';
        function walk(node, depth) {
            if (!node || node === exclude || depth > 64 || --__remainingNodes < 0 || Date.now() > __deadline) return;
            if (__S.get(node,'nodeType') === 3) {
                if (!ravelElementInkHidden(__S.get(node,'parentElement')))
                    out += ' ' + (__S.get(node,'nodeValue') || '').slice(0,maxLen-out.length);
                return;
            }
            if (__S.get(node,'nodeType') !== 1 || /^(SCRIPT|STYLE|TEMPLATE|HEAD|NOSCRIPT|SVG|INPUT|TEXTAREA|SELECT|OPTION)$/.test(__S.get(node,'tagName'))
                || isSensitiveInput(node) || ravelTextVisibility(node) !== 'visible') return;
            for (let ch = __S.get(node,'firstChild'); ch && out.length < maxLen && __remainingNodes > 0; ch = __S.get(ch,'nextSibling'))
                walk(ch, depth+1);
        }
        walk(rootEl,0);
        return ravelStripInvisible(out,false).replace(/\s+/g,' ').trim();
    }
    function ravelCleanText(str, maxLen) {
        return ravelStripInvisible(String(str || '').slice(0,maxLen || 512000), false);
    }
    function ravelLabelAccessibleText(lbl, excludeEl, maxLen) {
        return ravelExtractVisibleText(lbl, maxLen || 160, excludeEl);
    }
    function ravelAccessibleName(el) {
        const kind = __S.get(el,'tagName');
        if (!/^(INPUT|TEXTAREA|SELECT)$/.test(kind) && !isSensitiveInput(el)) {
            const visible = ravelExtractVisibleText(el,160);
            if (visible) return {name:visible,nameSource:''};
        }
        const aria = ravelCleanText(__S.call(el,'getAttribute','aria-label') || '', 160);
        if (aria) return { name: aria, nameSource: 'aria' };
        const root = (__S.has(el,'getRootNode') ? __S.call(el,'getRootNode') : document) || document;
        const labelledBy = ravelCleanText(__S.call(el,'getAttribute','aria-labelledby') || '', 120);
        if (labelledBy) {
            const parts = labelledBy.split(/\s+/).map(id => {
                const refEl = __S.byId(root,id);
                return refEl ? ravelLabelAccessibleText(refEl, el) : '';
            }).filter(Boolean);
            if (parts.length > 0) return { name: parts.join(' ').slice(0, 160), nameSource: 'aria' };
        }
        if (__S.get(el,'id')) {
            try {
                const lbl = ravelLabels(el)[0];
                if (lbl) {
                    const lt = ravelLabelAccessibleText(lbl, el);
                    if (lt) return { name: lt, nameSource: 'aria' };
                }
            } catch (_) {}
        }
        if (__S.has(el,'closest')) {
            const wrapLbl = __S.call(el,'closest','label');
            if (wrapLbl && wrapLbl !== el) {
                const lt = ravelLabelAccessibleText(wrapLbl, el);
                if (lt) return { name: lt, nameSource: 'aria' };
            }
        }
        if (kind === 'TEXTAREA' || kind === 'SELECT' || isSensitiveInput(el))
            return {name:'',nameSource:''};
        const ph = __S.get(el,'value') ? '' : ravelCleanText(__S.call(el,'getAttribute','placeholder') || '', 120);
        if (ph) return { name: ph, nameSource: '' };
        const titleAttr = ravelCleanText(__S.call(el,'getAttribute','title') || '', 120);
        if (titleAttr) return { name: titleAttr, nameSource: '' };
        const tag = (__S.get(el,'tagName') || '').toLowerCase();
        if (tag === 'input') {
            const t = ('' + (__S.get(el,'type') || '')).toLowerCase();
            if (t === 'submit' || t === 'button' || t === 'reset') {
                return { name: ravelCleanText(__S.get(el,'value') || '', 120), nameSource: '' };
            }
            if (t === 'image' && __S.get(el,'alt')) return { name: ravelCleanText(__S.get(el,'alt'), 120), nameSource: '' };
            return { name: ravelCleanText(__S.get(el,'name') || '', 120), nameSource: '' };
        }
        // A button with only a picture is called what the picture is.
        const alts = [];
        for (const img of __S.call(el,'querySelectorAll','img[alt]')) {
            if (--__remainingNodes < 0 || Date.now() > __deadline || alts.length >= 8) break;
            if (ravelTextVisibility(img) === 'visible') alts.push(ravelCleanText(__S.get(img,'alt'),160));
        }
        return { name: ravelCleanText(alts.join(' '), 160), nameSource: '' };
    }
)RAVEL_VIS_JS"

#if RAVEL_HAS_AK_STRINGVIEW
inline constexpr AK::StringView kRavelTextVisibilityHelperJs = RAVEL_TEXT_VISIBILITY_HELPER_JS ""sv;
#endif

// Shared, side-effect-free, hostile-JS-safe CAPTCHA visibility, text/image challenge,
// submit-guard, embedded-frame-key, and target classifier (RAV-11).
// Runs only in the isolated wrapper world.
#define RAVEL_CAPTCHA_DETECT_HELPER_JS R"RAVEL_CAP_JS(
    const __RAVEL_CAP_FAIL_CLOSED_JSON = '{"ok":false,"blocked":"captcha","captcha_state":"interstitial","failed_closed":true}';
    const __RAVEL_CAP_ORDINARY_FIELD_SEL = 'input:not([type="hidden"]):not([type="submit"]):not([type="button"]):not([type="reset"]):not([type="image"]):not([type="checkbox"]):not([type="radio"]),textarea,select,[contenteditable="true"]';
    const __RAVEL_CAP_WIDGET_CLASS_SEL = '.g-recaptcha,.h-captcha,.cf-turnstile';
    const __RAVEL_CAP_CANDIDATE_SEL = '.g-recaptcha,.h-captcha,.cf-turnstile,[id*="recaptcha" i],[id*="hcaptcha" i],[id*="turnstile" i],[data-sitekey]';

    function ravelCaptchaIntrinsics() {
        try {
            const cw = globalThis;
            const apply = Reflect.apply;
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
                submitInputTypeRe: new RegExpCtor('^(?:submit|image)$', 'i'),
                submitTypeRe: new RegExpCtor('^submit$', 'i'),
                trueAttrRe: new RegExpCtor('^true$', 'i'),
                passwordEmailTypeRe: new RegExpCtor('^(?:password|email)$', 'i'),
            };

            // Canary self-test: if any intrinsic, CAPTCHA regex, or WebIDL check fails, abort and fail closed.
            const canaryRe = new RegExpCtor('abc', 'i');
            if (apply(reTest, canaryRe, ['ABC']) !== true || apply(reTest, canaryRe, ['xyz']) !== false) {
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
                return null;
            }
            let brandThrew = false;
            try {
                apply(elGetAttr, {}, ['x']);
            } catch (_) {
                brandThrew = true;
            }
            if (!brandThrew) {
                return null;
            }
            if (apply(jsonStringify, cw.JSON, [{ a: 1 }]) !== '{"a":1}') {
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
                helperFrame: null,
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
                elGetRect,
                elQsa,
                elClosest,
                elMatches,
                elShadowRoot,
                elId,
                elScrollW,
                elScrollH,
                nodeContains,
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
            return null;
        }
    }

    function ravelWithCaptchaContext(fn, failClosedJson) {
        const fc = (typeof failClosedJson === 'string' && failClosedJson) ? failClosedJson : __RAVEL_CAP_FAIL_CLOSED_JSON;
        const R = ravelCaptchaIntrinsics();
        if (!R) return fc;
        try {
            const captcha = ravelDetectCaptchaState(R);
            if (!captcha || (captcha.state !== 'none' && captcha.state !== 'widget' && captcha.state !== 'interstitial'))
                return fc;
            return fn(R, captcha);
        } catch (_) {
            return fc;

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

    function ravelCapHasZeroTransform(R, el, st, noLayout) {
        const body = R.apply(R.docBody, document, []);
        const docEl = R.apply(R.docEl, document, []);
        if (!el || !st || el === body || el === docEl) return false;
        const tr = R.trim(R.css(st, 'transform'));
        if (!tr || R.test(R.re.noneRe, tr)) return false;
        const cr = R.apply(R.elGetRect, el, []);
        if (!noLayout && cr && (cr.width <= 0.5 || cr.height <= 0.5)) return true;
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

    function ravelCaptchaElVisible(R, el, minSize, knownWidget) {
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
        // A background renderer can report no geometry at all. Only a
        // recognized widget may use semantic evidence in that case. Keep
        // checking every explicit hiding style and ancestor below.
        const noLayout = knownWidget && rect && rect.width === 0 && rect.height === 0;
        if (!rect || (!noLayout && (rect.width < minPx || rect.height < minPx))) return false;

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
                    if (ravelCapIsClipped(R, cur, st) || ravelCapHasZeroTransform(R, cur, st, noLayout)) return false;
                    if (R.test(R.re.fixedRe, R.css(st, 'position'))) isFixed = true;
                    if (noLayout && R.test(R.re.clipOvRe, R.css(st, 'overflow'))
                        && R.css(st, 'width') === '0px' && R.css(st, 'height') === '0px') return false;
                    if (!noLayout && cur !== el && cur !== body && cur !== docEl) {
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

        if (noLayout) return true;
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
            if (!ravelCaptchaElVisible(R, f, 16, true)) continue;
            R.push(raw, f);
            const wrap = R.apply(R.elClosest, f, [__RAVEL_CAP_WIDGET_CLASS_SEL]);
            if (wrap && !ravelIsInvisibleChallengeEl(R, wrap) && !ravelContainsOrdinaryFormField(R, wrap) && ravelCaptchaElVisible(R, wrap, 16, true)) {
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
                        if (sf && sf !== R.helperFrame && ravelIsCaptchaIframe(R, sf) && !ravelIsInvisibleChallengeEl(R, sf) && ravelCaptchaElVisible(R, sf, 16, true)) {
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
            if (!ravelCaptchaElVisible(R, el, 16, true)) continue;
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
        const inputs = R.apply(R.docQsa, document, ['input,textarea']);
        const inpLen = R.listLength(inputs);
        for (let i = 0; i < inpLen; ++i) {
            const inp = R.listAt(inputs, i);
            if (inp && ravelIsCaptchaAnswerFieldDirect(R, inp)) {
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
        if (!rect || !rect.width || !rect.height || typeof R.docElsFromPoint !== 'function') return false;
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
                // A scripted button can call form.submit(), which bypasses
                // the submit event and cannot be intercepted across worlds.
                if (!bt || R.test(R.re.submitTypeRe, bt) || R.hasAttr(cur,'onclick')) return cur;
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
    try {
)RAVEL_JS"
    RAVEL_TEXT_VISIBILITY_HELPER_JS
    R"RAVEL_JS(
    const root = __S.get(document,'body');
    if (!root) return JSON.stringify({no_body:true,markdown:'',text:''});
    const MAX_CHARS = 512000;
    let markdown = '', text = '';
    function write(md, plain = md) {
        markdown += md.slice(0, MAX_CHARS - markdown.length);
        text += plain.slice(0, MAX_CHARS - text.length);
    }
    function walk(node, depth, inPre = false, listDepth = 0) {
        if (!node || depth > 64 || --__remainingNodes < 0 || Date.now() > __deadline || markdown.length >= MAX_CHARS) return;
        if (__S.get(node,'nodeType') === 3) {
            if (ravelElementInkHidden(__S.get(node,'parentElement'))) { __ravelMarkHidden(__S.get(node,'parentElement')); return; }
            const raw = __S.call(node,'substringData',0, MAX_CHARS - markdown.length);
            write(inPre ? raw : raw.replace(/\s+/g,' '));
            return;
        }
        if (__S.get(node,'nodeType') !== 1) return;
        const tag = __S.get(node,'tagName');
        if (/^(SCRIPT|STYLE|NOSCRIPT|TEMPLATE|SVG|CANVAS|IFRAME|OBJECT|EMBED|HEAD|TEXTAREA|SELECT|OPTION|INPUT)$/.test(tag)
            || isSensitiveInput(node) || ravelTextVisibility(node) !== 'visible') return;
        if (tag === 'BR') { write('\n'); return; }
        if (tag === 'HR') { write('\n\n---\n\n','\n'); return; }
        if (tag === 'IMG') {
            const alt = ravelCleanText(__S.call(node,'getAttribute','alt'),160);
            if (alt) write('![' + alt + ']',alt);
            return;
        }
        const block = /^(P|DIV|SECTION|ARTICLE|MAIN|HEADER|FOOTER|ASIDE|NAV|FIGURE|FIGCAPTION|ADDRESS|DETAILS|SUMMARY|BLOCKQUOTE|PRE|TABLE|UL|OL|H[1-6])$/.test(tag);
        if (block) write('\n\n');
        if (/^H[1-6]$/.test(tag)) write('#'.repeat(Number(tag[1])) + ' ', '');
        if (tag === 'BLOCKQUOTE') write('> ','');
        if (tag === 'LI') {
            const ordered = __S.get(__S.get(node,'parentElement'),'tagName') === 'OL';
            write('\n' + '  '.repeat(Math.max(0,listDepth-1)) + (ordered ? '1. ' : '- '),'\n');
        }
        if (tag === 'TR') write('\n|','\n');
        if (tag === 'TD' || tag === 'TH') write(' ');
        const marker = inPre ? '' : (tag === 'PRE' ? '\x60\x60\x60\n' : tag === 'CODE' ? '\x60' :
            /^(B|STRONG)$/.test(tag) ? '**' : /^(I|EM)$/.test(tag) ? '*' : '');
        const href = tag === 'A' && __S.call(node,'hasAttribute','href') ? ravelSanitizeHref(__S.get(node,'href')) : '';
        write(href ? '[' : marker,'');
        const start = markdown.length;
        for (let ch = __S.get(node,'firstChild'); ch && __remainingNodes > 0 && markdown.length < MAX_CHARS && Date.now() <= __deadline; ch = __S.get(ch,'nextSibling'))
            walk(ch, depth+1, inPre || tag === 'PRE', listDepth + Number(tag === 'UL' || tag === 'OL'));
        if (href && markdown.length === start) markdown = markdown.slice(0,-1);
        else write(href ? '](' + href + ')' : tag === 'PRE' ? '\n\x60\x60\x60' : marker,'');
        if (tag === 'TD' || tag === 'TH') write(' |',' ');
        if (tag === 'TR' && !__S.get(node,'previousElementSibling'))
            write('\n|' + ' --- |'.repeat(Math.min(256,__S.get(node,'children').length)), '');
        if (block) write('\n\n');
    }
    walk(root,0);
    const clean = value => ravelStripInvisible(value,true).replace(/ *\n */g,'\n').replace(/\n{3,}/g,'\n\n').trim();
    return JSON.stringify({ title:ravelCleanText(__S.get(document,'title'),300), markdown:clean(markdown),
        text:clean(text), hidden_text_filtered:__hiddenFiltered });
    } catch (_) { return JSON.stringify({error:'extraction_failed'}); }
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
        if (!el || __S.get(el,'nodeType') !== 1) return false;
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
        if (!el || __S.get(el,'nodeType') !== 1) return '';
        const cn = (typeof __S.get(el,'className') === 'string') ? __S.get(el,'className') : '';
        const id = (typeof __S.get(el,'id') === 'string') ? __S.get(el,'id') : '';
        return cn + ' ' + id;
    }

    function matchesWikiSkip(el) {
        try {
            return !!(el && __S.has(el,'matches') && __S.call(el,'matches',WIKI_SKIP_SEL));
        } catch (_) {
            return false;
        }
    }

    function fastTextLen(el) {
        if (!el) return 0;
        const raw = (__S.get(el,'innerText') || __S.get(el,'textContent') || '').replace(/\s+/g, ' ').trim();
        return raw.length;
    }

    function linkDensity(el) {
        if (!el || __S.get(el,'nodeType') !== 1) return 0;
        const total = fastTextLen(el);
        if (total <= 0) return 0;
        let linkLen = 0;
        const links = __S.has(el,'querySelectorAll') ? __S.call(el,'querySelectorAll','a') : [];
        const lim = Math.min(links.length, 300);
        for (let i = 0; i < lim; i++) {
            linkLen += fastTextLen(links[i]);
        }
        return Math.min(1, linkLen / total);
    }

    function isSkippedElement(el, rootWinner) {
        if (el && __S.get(el,'nodeType') === 1 && isSensitiveInput(el)) return true;
        if (!el || __S.get(el,'nodeType') !== 1) return true;
        const tag = (__S.get(el,'tagName') || '').toUpperCase();
        if (SKIP_SUBTREE.has(tag)) return true;
        if (el !== rootWinner && tag === 'HEADER') return true;
        if (__S.get(el,'hidden') || (__S.has(el,'hasAttribute') && __S.call(el,'hasAttribute','hidden'))) {
            __ravelMarkHidden(el);
            return true;
        }
        if (__S.has(el,'getAttribute') && __S.call(el,'getAttribute','aria-hidden') === 'true') {
            __ravelMarkHidden(el);
            return true;
        }
        const role = (__S.has(el,'getAttribute') && __S.call(el,'getAttribute','role') || '').trim().toLowerCase();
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
                    if (tlen < 500 || (__S.has(el,'querySelector') && __S.call(el,'querySelector','button, input, form'))) {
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
            try { nodes = Array.from(__S.call(document,'querySelectorAll',sel)); } catch (_) { nodes = []; }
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
        const body = __S.get(document,'body');
        if (!body) return null;
        const scores = new Map();
        const addScore = (el, delta) => {
            if (!el || __S.get(el,'nodeType') !== 1) return;
            const tag = (__S.get(el,'tagName') || '').toUpperCase();
            if (tag === 'HTML') return;
            scores.set(el, (scores.get(el) || 0) + delta);
        };
        let paras = [];
        try { paras = Array.from(__S.call(body,'querySelectorAll','p, pre, blockquote')); } catch (_) { paras = []; }
        for (const p of paras) {
            visited++;
            if (!budgetOk()) break;
            if (!isShown(p)) continue;
            const txt = (__S.get(p,'textContent') || '').replace(/\s+/g, ' ').trim();
            if (txt.length < 25) continue;
            const commas = (txt.match(/[,，]/g) || []).length;
            const s = 1 + commas + Math.min(3, Math.floor(txt.length / 100));
            const parent = __S.get(p,'parentElement');
            if (parent) {
                addScore(parent, s);
                if (__S.get(parent,'parentElement')) addScore(__S.get(parent,'parentElement'), s / 2);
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
            const m = __S.call(document,'querySelector',sel);
            return m ? ravelStripInvisible(__S.call(m,'getAttribute','content') || '', false) : '';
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
            const list = __S.call(root,'querySelectorAll',sel);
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
        title = ravelStripInvisible(__S.get(document,'title') || '', false);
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
            const tEl = __S.call(winner,'querySelector','time[datetime]') || __S.call(document,'querySelector','time[datetime]');
            if (tEl) published = ravelStripInvisible(__S.call(tEl,'getAttribute','datetime') || '', false);
        } catch (_) {}
    }

    const lang = (__S.get(document,'documentElement') && __S.get(document,'documentElement').lang) ? String(__S.get(document,'documentElement').lang) : '';
    let dir = (__S.get(document,'documentElement') && __S.get(document,'documentElement').dir) ? String(__S.get(document,'documentElement').dir) : '';
    if (!dir && typeof getComputedStyle === 'function') {
        try { dir = getComputedStyle(winner).direction || ''; } catch (_) {}
    }

    function sanitizeReaderLink(anchorEl) {
        const rawAttr = (__S.call(anchorEl,'getAttribute','href') || '').trim();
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
            // Reader links remain navigable, but must not carry credentials.
            const secret = /^(token|access_token|id_token|code|session|sessionid|sid|auth|key|api_key|sig|signature|password|pass|secret)$/i;
            for (const key of Array.from(u.searchParams.keys())) {
                if (secret.test(key)) u.searchParams.delete(key);
            }
            const clean = ravelStripInvisible(u.href, false);
            return /^https?:/i.test(clean) ? clean : '';
        } catch (_) {
            return '';
        }
    }

    function sanitizeReaderImgSrc(imgEl) {
        const raw = (imgEl.currentSrc || __S.call(imgEl,'getAttribute','src') || imgEl.src || '').trim();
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
            if (__S.has(imgEl,'getBoundingClientRect')) {
                try {
                    const r = __S.call(imgEl,'getBoundingClientRect');
                    if (r && r.width > 0 && r.height > 0 && (r.width < 64 || r.height < 64)) return true;
                } catch (_) {}
            }
        }
        const aw = parseInt(__S.call(imgEl,'getAttribute','width') || '', 10);
        const ah = parseInt(__S.call(imgEl,'getAttribute','height') || '', 10);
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
        if (__S.get(node,'nodeType') === 3) {
            const parent = __S.get(node,'parentElement');
            if (parent && ravelElementInkHidden(parent)) {
                __ravelMarkHidden(parent);
                return;
            }
            const collapsed = String(__S.get(node,'nodeValue') || '').replace(/\s+/g, ' ');
            if (collapsed) {
                outRuns.push({ x: collapsed, b: style.b, i: style.i, c: style.c, h: style.h });
            }
            return;
        }
        if (__S.get(node,'nodeType') !== 1) return;
        visited++;
        if (!budgetOk()) return;
        const tag = (__S.get(node,'tagName') || '').toUpperCase();
        if (SKIP_SUBTREE.has(tag) || tag === 'IMG') return;
        if (matchesWikiSkip(node)) return;
        if (__S.get(node,'hidden') || (__S.has(node,'hasAttribute') && __S.call(node,'hasAttribute','hidden')) || (__S.has(node,'getAttribute') && __S.call(node,'getAttribute','aria-hidden') === 'true')) {
            __ravelMarkHidden(node);
            return;
        }
        if (tag === 'A' || (__S.has(node,'hasAttribute') && (__S.call(node,'hasAttribute','style') || __S.call(node,'hasAttribute','class')))) {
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
        if (tag === 'A' && __S.has(node,'hasAttribute') && __S.call(node,'hasAttribute','href')) {
            const h = sanitizeReaderLink(node);
            if (h) nextStyle.h = h;
        }
        for (const ch of Array.from(__S.get(node,'childNodes') || [])) {
            collectRuns(ch, nextStyle, outRuns);
            if (outRuns.length >= 200 || !budgetOk()) break;
        }
    }

    function hasBlockChildren(el) {
        for (const ch of Array.from(__S.get(el,'children') || [])) {
            const t = (__S.get(ch,'tagName') || '').toUpperCase();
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
        const ordered = (__S.get(listEl,'tagName') || '').toUpperCase() === 'OL';
        let num = parseInt(__S.call(listEl,'getAttribute','start') || '1', 10);
        if (Number.isNaN(num) || num < 1) num = 1;
        const clampedDepth = Math.min(3, depth);
        for (const child of Array.from(__S.get(listEl,'children') || [])) {
            visited++;
            if (!budgetOk() || blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
                truncated = true;
                return;
            }
            const ctag = (__S.get(child,'tagName') || '').toUpperCase();
            if (ctag !== 'LI' || isSkippedElement(child, winner)) continue;
            const rawVal = __S.call(child,'getAttribute','value');
            if (ordered && rawVal) {
                const parsedVal = parseInt(rawVal, 10);
                if (!Number.isNaN(parsedVal) && parsedVal >= 1) num = parsedVal;
            }
            const nestedLists = [];
            const rawRuns = [];
            for (const sub of Array.from(__S.get(child,'childNodes') || [])) {
                if (__S.get(sub,'nodeType') === 1) {
                    const stag = (__S.get(sub,'tagName') || '').toUpperCase();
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
        const role = (__S.call(tableEl,'getAttribute','role') || '').trim().toLowerCase();
        if (role === 'presentation' || role === 'none') return;
        if (__S.has(tableEl,'querySelector') && __S.call(tableEl,'querySelector','table')) return;
        const allRows = Array.from(__S.call(tableEl,'querySelectorAll','tr'));
        let totalCells = 0;
        const visibleRows = [];
        for (const tr of allRows) {
            if (visibleRows.length >= 60) break;
            if (!isShown(tr)) continue;
            const cells = Array.from(__S.get(tr,'children') || []).filter(c => {
                const ct = (__S.get(c,'tagName') || '').toUpperCase();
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
            const parentTag = __S.get(row.tr,'parentElement') ? (__S.get(__S.get(row.tr,'parentElement'),'tagName') || '').toUpperCase() : '';
            const allTh = row.cells.every(c => (__S.get(c,'tagName') || '').toUpperCase() === 'TH');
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
        const alt = imgEl ? ravelStripInvisible(__S.call(imgEl,'getAttribute','alt') || '', false) : '';
        let cap = '';
        if (figEl) {
            const fc = __S.has(figEl,'querySelector') ? __S.call(figEl,'querySelector','figcaption') : null;
            if (fc && isShown(fc)) cap = ravelExtractVisibleText(fc);
        }
        if (!src && !alt && !cap) return;
        pushBlock({ t: 'fig', src, alt, cap }, alt.length + cap.length);
    }

    function walkBlock(el) {
        if (!el || __S.get(el,'nodeType') !== 1) return;
        visited++;
        if (!budgetOk() || blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
            truncated = true;
            return;
        }
        if (el !== winner && isSkippedElement(el, winner)) return;
        const tag = (__S.get(el,'tagName') || '').toUpperCase();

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
            let codeText = String(__S.get(el,'textContent') || '');
            if (codeText.length > 40000) codeText = codeText.slice(0, 40000);
            let codeLang = '';
            const codeChild = __S.has(el,'querySelector') ? __S.call(el,'querySelector','code') : null;
            const classes = ((typeof __S.get(el,'className') === 'string' ? __S.get(el,'className') : '') + ' ' + (codeChild && typeof codeChild.className === 'string' ? codeChild.className : '')).split(/\s+/);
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
            const img = __S.has(el,'querySelector') ? __S.call(el,'querySelector','img') : null;
            emitFigure(el, img);
            return;
        }

        if (tag === 'IMG') {
            emitFigure(null, el);
            return;
        }

        if (tag === 'BLOCKQUOTE') {
            const innerPs = Array.from(__S.get(el,'children') || []).filter(c => {
                const ct = (__S.get(c,'tagName') || '').toUpperCase();
                return (ct === 'P' || ct === 'DIV') && !isSkippedElement(c, winner);
            });
            const cites = Array.from(__S.get(el,'children') || []).filter(c => (__S.get(c,'tagName') || '').toUpperCase() === 'CITE' && !isSkippedElement(c, winner));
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
                const onlyImg = __S.has(el,'querySelector') ? __S.call(el,'querySelector','img') : null;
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
                const imgs = __S.has(el,'querySelectorAll') ? Array.from(__S.call(el,'querySelectorAll','img')) : [];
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
        for (const child of Array.from(__S.get(el,'childNodes') || [])) {
            if (!budgetOk() || blocks.length >= MAX_BLOCKS || totalChars >= MAX_CHARS) {
                truncated = true;
                break;
            }
            if (__S.get(child,'nodeType') === 3) {
                collectRuns(child, { b: false, i: false, c: false, h: '' }, inlineBuf);
                continue;
            }
            if (__S.get(child,'nodeType') !== 1) continue;
            const ctag = (__S.get(child,'tagName') || '').toUpperCase();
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
    } catch (_) { return JSON.stringify({ v:1, ok:false, reason:'extraction-failed' }); }
})()
)RAVEL_READER_JS"

inline constexpr std::string_view kReaderExtractScriptTemplate = RAVEL_READER_EXTRACT_SCRIPT_TEMPLATE;

}
