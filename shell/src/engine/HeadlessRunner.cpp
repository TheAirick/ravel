#include "HeadlessRunner.h"

#include "RavelWebApplication.h"
#include "StringUtils.h"

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
#include <AK/Utf8View.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibMain/Main.h>
#include <LibWebView/HeadlessWebView.h>

#include <csignal>
#include <iostream>
#include <vector>

namespace Ravel {

namespace {

enum class HeadlessMode {
    Check,
    Read,
    Snapshot,
};

void print_json(JsonObject const& obj)
{
    auto const serialized = obj.serialized();
    auto const view = serialized.bytes_as_string_view();
    std::cout.write(view.characters_without_null_termination(), static_cast<std::streamsize>(view.length()));
    std::cout << '\n'
              << std::flush;
}

void print_error_json(AK::StringView message)
{
    JsonObject obj;
    obj.set("ok"sv, false);
    obj.set("error"sv, message);
    print_json(obj);
}

AK::String strip_control_chars(AK::StringView input, bool keep_newlines_and_tabs)
{
    StringBuilder builder;
    for (u32 cp : Utf8View(input)) {
        if (cp == '\n' || cp == '\t') {
            if (keep_newlines_and_tabs)
                builder.append_code_point(cp);
            else
                builder.append(' ');
            continue;
        }
        if (cp == '\r') {
            if (!keep_newlines_and_tabs)
                builder.append(' ');
            continue;
        }
        if (cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F))
            continue;
        builder.append_code_point(cp);
    }
    return MUST(builder.to_string());
}

constexpr AK::StringView kMarkdownExtractScript = R"RAVEL_JS(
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

constexpr AK::StringView kSnapshotExtractScript = R"RAVEL_JS(
(() => {
    const SKIP_TAGS = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'HEAD']);
    const INTERACTIVE_ROLES = new Set([
        'button', 'link', 'textbox', 'searchbox', 'checkbox', 'radio', 'switch',
        'combobox', 'listbox', 'menuitem', 'tab', 'slider', 'spinbutton', 'option'
    ]);
    const LANDMARK_ROLES = new Set([
        'main', 'navigation', 'banner', 'contentinfo', 'complementary',
        'search', 'region', 'dialog', 'alert', 'form'
    ]);

    function isHidden(el) {
        if (!el || el.nodeType !== 1) return false;
        if (el.hidden) return true;
        if (el.getAttribute('aria-hidden') === 'true') return true;
        if (typeof getComputedStyle === 'function') {
            try {
                const style = getComputedStyle(el);
                if (style && (style.display === 'none' || style.visibility === 'hidden')) return true;
            } catch (_) {}
        }
        return false;
    }

    function normalizeText(str) {
        return String(str || '')
            .replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F]/g, '')
            .replace(/\s+/g, ' ')
            .trim();
    }

    function labelTextForControl(el) {
        const id = el.getAttribute('id');
        if (id) {
            const labels = document.querySelectorAll('label[for]');
            for (const lbl of Array.from(labels)) {
                if (lbl.getAttribute('for') === id) {
                    const txt = normalizeText(lbl.textContent);
                    if (txt) return txt;
                }
            }
        }
        const parentLabel = el.closest ? el.closest('label') : null;
        if (parentLabel) {
            const txt = normalizeText(parentLabel.textContent);
            if (txt) return txt;
        }
        return '';
    }

    function accessibleName(el, tag, role) {
        const ariaLabel = normalizeText(el.getAttribute('aria-label'));
        if (ariaLabel) return ariaLabel;

        const labelledBy = normalizeText(el.getAttribute('aria-labelledby'));
        if (labelledBy) {
            const parts = labelledBy.split(/\s+/).map(id => {
                const target = document.getElementById(id);
                return target ? normalizeText(target.textContent) : '';
            }).filter(Boolean);
            if (parts.length > 0) return parts.join(' ');
        }

        if (tag === 'input' || tag === 'textarea' || tag === 'select') {
            const lbl = labelTextForControl(el);
            if (lbl) return lbl;
            const placeholder = normalizeText(el.getAttribute('placeholder'));
            if (placeholder) return placeholder;
            if (tag === 'input') {
                const inputType = (el.getAttribute('type') || 'text').toLowerCase();
                if (inputType === 'button' || inputType === 'submit' || inputType === 'reset') {
                    const val = normalizeText(el.value || el.getAttribute('value'));
                    if (val) return val;
                }
                const alt = normalizeText(el.getAttribute('alt'));
                if (alt) return alt;
            }
            const nameAttr = normalizeText(el.getAttribute('name'));
            if (nameAttr) return nameAttr;
        }

        const titleAttr = normalizeText(el.getAttribute('title'));
        if (tag === 'input' || tag === 'textarea' || tag === 'select') {
            if (titleAttr) return titleAttr;
        }

        if (!LANDMARK_ROLES.has(role) || role === 'dialog' || role === 'alert') {
            const text = normalizeText(el.innerText || el.textContent);
            if (text) return text.length > 200 ? text.slice(0, 200) : text;
        }

        return titleAttr || '';
    }

    function classify(el) {
        const tag = (el.tagName || '').toLowerCase();
        const explicitRole = normalizeText(el.getAttribute('role')).toLowerCase();

        if (tag === 'input') {
            const inputType = (el.getAttribute('type') || 'text').toLowerCase();
            if (inputType === 'hidden') return null;
            let role = 'textbox';
            if (inputType === 'button' || inputType === 'submit' || inputType === 'reset' || inputType === 'image') role = 'button';
            else if (inputType === 'checkbox') role = 'checkbox';
            else if (inputType === 'radio') role = 'radio';
            else if (inputType === 'search') role = 'searchbox';
            else if (inputType === 'range') role = 'slider';
            else if (inputType === 'number') role = 'spinbutton';
            return { role: explicitRole || role, interactive: true };
        }
        if (tag === 'button' || tag === 'summary') {
            return { role: explicitRole || 'button', interactive: true };
        }
        if (tag === 'a' && el.hasAttribute('href')) {
            return { role: explicitRole || 'link', interactive: true };
        }
        if (tag === 'textarea') {
            return { role: explicitRole || 'textbox', interactive: true };
        }
        if (tag === 'select') {
            return { role: explicitRole || 'combobox', interactive: true };
        }
        if (explicitRole && INTERACTIVE_ROLES.has(explicitRole)) {
            return { role: explicitRole, interactive: true };
        }
        if (el.getAttribute('contenteditable') === 'true') {
            return { role: explicitRole || 'textbox', interactive: true };
        }
        if (/^h[1-6]$/.test(tag)) {
            return { role: explicitRole || 'heading', interactive: false };
        }
        if (tag === 'main') return { role: explicitRole || 'main', interactive: false };
        if (tag === 'nav') return { role: explicitRole || 'navigation', interactive: false };
        if (tag === 'header') return { role: explicitRole || 'banner', interactive: false };
        if (tag === 'footer') return { role: explicitRole || 'contentinfo', interactive: false };
        if (tag === 'aside') return { role: explicitRole || 'complementary', interactive: false };
        if (tag === 'form') return { role: explicitRole || 'form', interactive: false };
        if (explicitRole && LANDMARK_ROLES.has(explicitRole)) {
            return { role: explicitRole, interactive: false };
        }
        if ((tag === 'section' || tag === 'article') && (el.hasAttribute('aria-label') || el.hasAttribute('aria-labelledby'))) {
            return { role: explicitRole || 'region', interactive: false };
        }
        return null;
    }

    const elements = [];
    let refCounter = 1;

    function walk(node) {
        if (!node || node.nodeType !== 1) return;
        const upperTag = (node.tagName || '').toUpperCase();
        if (SKIP_TAGS.has(upperTag) || isHidden(node)) return;

        const info = classify(node);
        if (info) {
            const tag = upperTag.toLowerCase();
            const name = accessibleName(node, tag, info.role);
            const item = {
                ref: `@e${refCounter++}`,
                role: info.role,
                tag,
                name,
                interactive: info.interactive,
            };
            if (tag === 'a' && node.hasAttribute('href')) {
                const resolved = normalizeText(node.href || node.getAttribute('href') || '');
                if (resolved) item.href = resolved;
            }
            if (tag === 'input') {
                const inputType = (node.getAttribute('type') || 'text').toLowerCase();
                if (inputType === 'checkbox' || inputType === 'radio') {
                    item.value = node.checked ? 'checked' : 'unchecked';
                } else if (inputType !== 'password' && inputType !== 'button' && inputType !== 'submit' && inputType !== 'reset') {
                    const val = normalizeText(node.value || '');
                    if (val) item.value = val;
                }
            } else if (tag === 'textarea') {
                const val = normalizeText(node.value || '');
                if (val) item.value = val;
            } else if (tag === 'select') {
                const opt = node.options && node.selectedIndex >= 0 ? node.options[node.selectedIndex] : null;
                const val = opt ? normalizeText(opt.text || opt.value) : normalizeText(node.value || '');
                if (val) item.value = val;
            }
            elements.push(item);
        }

        for (const child of Array.from(node.children || [])) {
            walk(child);
        }
    }

    const root = document.body || document.documentElement;
    if (root) walk(root);

    return JSON.stringify({
        title: normalizeText(document.title || ''),
        elements,
    });
})()
)RAVEL_JS"sv;

int run_headless(char const* argv0, QString const& rawUrl, HeadlessMode mode, int timeoutSeconds)
{
    auto parsed_url = parse_user_url(rawUrl);
    if (!parsed_url.has_value()) {
        print_error_json("Invalid URL"sv);
        return 1;
    }

    auto libexec_or_error = RavelWebApplication::resolve_ladybird_libexec_dir();
    if (libexec_or_error.is_error()) {
        print_error_json(libexec_or_error.error().string_literal());
        return 1;
    }

    char arg0_fallback[] = "ravel-shell";
    char temp_profile[] = "--temporary-profile";
    char* synthetic_argv[] = {
        const_cast<char*>(argv0 ? argv0 : arg0_fallback),
        temp_profile,
    };

    Vector<AK::StringView> arg_views;
    for (int i = 0; i < 2; ++i)
        arg_views.append(AK::StringView(synthetic_argv[i], __builtin_strlen(synthetic_argv[i])));

    Main::Arguments arguments {
        .argc = 2,
        .argv = synthetic_argv,
        .strings = arg_views.span(),
    };

    auto app_or_error = RavelWebApplication::create(
        arguments,
        libexec_or_error.release_value(),
        RavelWebApplication::EventLoopMode::NativeHeadless,
        RavelWebApplication::ProcessCoordination::Isolated);
    if (app_or_error.is_error()) {
        print_error_json(app_or_error.error().string_literal());
        return 1;
    }
    auto app = app_or_error.release_value();

    auto theme_or_error = RavelWebApplication::load_default_system_theme();
    if (theme_or_error.is_error()) {
        print_error_json(theme_or_error.error().string_literal());
        return 1;
    }

    int exit_code = 1;
    int sigterm_handler_id = 0;
    int sigint_handler_id = 0;
    {
        auto view = WebView::HeadlessWebView::create(theme_or_error.release_value(), { 1280, 720 });
        auto const target_url = *parsed_url;
        bool const target_is_blank = target_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes);
        bool finished = false;
        bool load_requested = false;
        bool eval_requested = false;
        AK::String final_url_str;
        AK::String page_title_str;

        auto timeout_timer = Core::Timer::create_single_shot(
            AK::Duration::from_seconds(timeoutSeconds),
            [&]() {
                if (finished)
                    return;
                finished = true;
                print_error_json("Timed out waiting for headless page load"sv);
                Core::EventLoop::current().quit(1);
            });

        sigterm_handler_id = Core::EventLoop::register_signal(SIGTERM, [&](int) {
            if (finished)
                return;
            finished = true;
            timeout_timer->stop();
            Core::EventLoop::current().quit(128 + SIGTERM);
        });
        sigint_handler_id = Core::EventLoop::register_signal(SIGINT, [&](int) {
            if (finished)
                return;
            finished = true;
            timeout_timer->stop();
            Core::EventLoop::current().quit(128 + SIGINT);
        });

        view->on_web_content_crashed = [&](auto) {
            if (finished)
                return;
            finished = true;
            timeout_timer->stop();
            print_error_json("WebContent process crashed during headless load"sv);
            Core::EventLoop::current().quit(1);
        };

        if (mode == HeadlessMode::Read || mode == HeadlessMode::Snapshot) {
            view->on_received_js_console_result = [&](WebView::DebuggerValue value) {
                if (finished || !eval_requested)
                    return;
                finished = true;
                timeout_timer->stop();

                if (value.type != WebView::DebuggerValueType::String) {
                    print_error_json("JavaScript extraction did not return a JSON string"sv);
                    Core::EventLoop::current().quit(1);
                    return;
                }

                auto const json_text = value.text.to_utf8();
                auto parsed = JsonValue::from_string(json_text);
                if (parsed.is_error() || !parsed.value().is_object()) {
                    print_error_json("JavaScript extraction returned malformed JSON"sv);
                    Core::EventLoop::current().quit(1);
                    return;
                }

                auto const& extracted = parsed.value().as_object();
                auto title = strip_control_chars(page_title_str, false);
                if (title.is_empty()) {
                    if (auto js_title = extracted.get_string("title"sv); js_title.has_value())
                        title = strip_control_chars(*js_title, false);
                }

                JsonObject obj;
                obj.set("ok"sv, true);
                obj.set("url"sv, final_url_str);
                obj.set("title"sv, title);

                if (mode == HeadlessMode::Read) {
                    auto markdown = strip_control_chars(
                        extracted.get_string("markdown"sv).value_or(AK::String {}),
                        true);
                    obj.set("markdown"sv, markdown);
                } else {
                    if (auto elements = extracted.get_array("elements"sv); elements.has_value())
                        obj.set("elements"sv, *elements);
                    else
                        obj.set("elements"sv, JsonArray {});
                }

                print_json(obj);
                exit_code = 0;
                Core::EventLoop::current().quit(0);
            };
        }

        view->on_load_finish = [&](URL::URL const& loaded_url) {
            if (finished || !load_requested)
                return;

            if (!target_is_blank && loaded_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
                return;

            final_url_str = loaded_url.serialize();
            page_title_str = view->title().to_utf8();

            if (mode == HeadlessMode::Check) {
                view->request_internal_page_info(WebView::PageInfoType::Text)
                    ->when_resolved([&](AK::String const& page_text) {
                        if (finished)
                            return;
                        finished = true;
                        timeout_timer->stop();

                        JsonObject obj;
                        obj.set("ok"sv, true);
                        obj.set("url"sv, final_url_str);
                        obj.set("title"sv, strip_control_chars(page_title_str, false));
                        obj.set("text"sv, strip_control_chars(page_text, true));
                        print_json(obj);
                        exit_code = 0;
                        Core::EventLoop::current().quit(0);
                    })
                    .when_rejected([&](AK::Error const& error) {
                        if (finished)
                            return;
                        finished = true;
                        timeout_timer->stop();
                        print_error_json(error.string_literal());
                        Core::EventLoop::current().quit(1);
                    });
                return;
            }

            if (eval_requested)
                return;
            eval_requested = true;

            auto script_or_error = AK::String::from_utf8(
                mode == HeadlessMode::Read ? kMarkdownExtractScript : kSnapshotExtractScript);
            if (script_or_error.is_error()) {
                finished = true;
                timeout_timer->stop();
                print_error_json("Failed to prepare headless extraction script"sv);
                Core::EventLoop::current().quit(1);
                return;
            }

            view->js_console_input(script_or_error.release_value());
        };

        timeout_timer->start();
        load_requested = true;
        view->load_from_browser_ui(target_url);

        auto exec_result = app->execute();
        if (!exec_result.is_error() && exit_code != 0)
            exit_code = exec_result.value();

        timeout_timer->stop();
        if (sigterm_handler_id != 0)
            Core::EventLoop::unregister_signal(sigterm_handler_id);
        if (sigint_handler_id != 0)
            Core::EventLoop::unregister_signal(sigint_handler_id);
        view->close_child_web_views();
        view->force_close();
    }

    // `view` is destroyed before `app`, and `~RavelWebApplication` cleanly terminates
    // and reaps all child processes via ProcessManager::remove_all_processes().
    return exit_code;
}

}

int run_headless_check(char const* argv0, QString const& rawUrl, int timeoutSeconds)
{
    return run_headless(argv0, rawUrl, HeadlessMode::Check, timeoutSeconds);
}

int run_headless_read(char const* argv0, QString const& rawUrl, int timeoutSeconds)
{
    return run_headless(argv0, rawUrl, HeadlessMode::Read, timeoutSeconds);
}

int run_headless_snapshot(char const* argv0, QString const& rawUrl, int timeoutSeconds)
{
    return run_headless(argv0, rawUrl, HeadlessMode::Snapshot, timeoutSeconds);
}

}
