#pragma once

#include <AK/StringView.h>

namespace Ravel {

// Shared read-only DOM-to-Markdown readability extractor used by both HeadlessRunner (RAV-10)
// and live-shell AuthReadService (RAV-37) so Markdown output is identical across both paths.
inline constexpr AK::StringView kMarkdownExtractScript = R"RAVEL_JS(
(() => {
    const SKIP_TAGS = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'CANVAS', 'IFRAME', 'OBJECT', 'EMBED', 'HEAD']);
    const BLOCK_TAGS = new Set(['P', 'DIV', 'SECTION', 'ARTICLE', 'MAIN', 'HEADER', 'FOOTER', 'ASIDE', 'NAV', 'FIGURE', 'FIGCAPTION', 'ADDRESS', 'DETAILS']);

    function isHidden(el) {
        if (!el || el.nodeType !== 1) return false;
        if (el.hidden) return true;
        if (el.getAttribute && el.getAttribute('aria-hidden') === 'true') return true;
        if (typeof getComputedStyle === 'function') {
            try {
                const style = getComputedStyle(el);
                if (style && (style.display === 'none' || style.visibility === 'hidden')) return true;
            } catch (_) {}
        }
        return false;
    }

    function collapseInline(text) {
        return String(text || '').replace(/\s+/g, ' ');
    }

    function renderInline(node) {
        if (!node) return '';
        if (node.nodeType === 3) {
            return collapseInline(node.nodeValue || '');
        }
        if (node.nodeType !== 1) return '';
        const tag = (node.tagName || '').toUpperCase();
        if (SKIP_TAGS.has(tag) || isHidden(node)) return '';

        if (tag === 'BR') return '\n';
        if (tag === 'IMG') {
            const alt = (node.getAttribute('alt') || '').trim();
            return alt ? `![${alt}]` : '';
        }
        if (tag === 'CODE') {
            const txt = (node.textContent || '').trim();
            return txt ? '`' + txt.replace(/`/g, '\\`') + '`' : '';
        }
        if (tag === 'A') {
            const inner = Array.from(node.childNodes).map(renderInline).join('').trim();
            const rawHref = (node.getAttribute('href') || '').trim();
            const resolvedHref = (node.href || rawHref || '').trim();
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

    function renderBlock(node) {
        if (!node) return '';
        if (node.nodeType === 3) {
            return collapseInline(node.nodeValue || '').trim();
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
            const code = (node.textContent || '').replace(/\r\n/g, '\n').replace(/^\n+|\n+$/g, '');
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
                inlineBuf += collapseInline(child.nodeValue || '');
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

    function stripControlChars(str, keepNewlinesAndTabs) {
        const s = String(str || '');
        if (keepNewlinesAndTabs) {
            return s.replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F]/g, '');
        }
        return s.replace(/[\r\n\t]+/g, ' ').replace(/[\u0000-\u001F\u007F-\u009F]/g, '').trim();
    }

    const root = document.body || document.documentElement;
    let markdown = root ? renderBlock(root) : '';
    markdown = stripControlChars(markdown, true).replace(/\r\n/g, '\n').replace(/\n{3,}/g, '\n\n').trim();
    if (!markdown && root) {
        markdown = stripControlChars(String(root.innerText || root.textContent || ''), true).replace(/\r\n/g, '\n').replace(/\n{3,}/g, '\n\n').trim();
    }

    return JSON.stringify({
        title: stripControlChars(document.title || '', false),
        markdown,
    });
})()
)RAVEL_JS"sv;

}
