#pragma once

#include <AK/StringView.h>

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

inline constexpr AK::StringView kRavelTextVisibilityHelperJs = RAVEL_TEXT_VISIBILITY_HELPER_JS ""sv;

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

}
