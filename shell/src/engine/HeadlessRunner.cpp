#include "HeadlessRunner.h"

#include "automation/AuthReadPolicy.h"

#include "PageExtractScripts.h"
#include "ContentBlockerBridge.h"
#include "RavelWebApplication.h"
#include "config/RavelConfig.h"
#include "StringUtils.h"

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
#include <AK/Utf8View.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibHTTP/Header.h>
#include <LibMain/Main.h>
#include <LibRequests/NetworkError.h>
#include <LibWebView/HeadlessWebView.h>

#include <QUrl>

#include <csignal>
#include <iostream>
#include <vector>

namespace Ravel {

namespace {

enum class HeadlessMode {
    Check,
    Read,
    Snapshot,
    // RAV-49: logged-out read of a PUBLIC site. Same as Read, plus the public-web guard on the
    // first URL, on every top-level redirect hop, on every URL change and on the final URL.
    PublicRead,
};

AK::StringView public_web_reason(PublicWebCheck check)
{
    switch (check) {
    case PublicWebCheck::Ok:
        return "ok"sv;
    case PublicWebCheck::InvalidUrl:
        return "invalid_url"sv;
    case PublicWebCheck::NotPublic:
        return "not_public"sv;
    case PublicWebCheck::Unresolvable:
        return "dns_failed"sv;
    }
    return "not_public"sv;
}

// Full public-web verdict for one URL (syntax + DNS). Fills `outMessage` on refusal.
PublicWebCheck check_public_hop(QString const& url, QString& outMessage)
{
    QString norm;
    QString host;
    PublicWebCheck verdict = AuthReadPolicy::checkPublicWebUrl(url, norm, host, outMessage);
    if (verdict == PublicWebCheck::Ok)
        verdict = AuthReadPolicy::resolvePublicWebHost(host, outMessage);
    return verdict;
}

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

void print_blocked_json(PublicWebCheck verdict, QString const& message, QString const& url)
{
    JsonObject obj;
    obj.set("ok"sv, false);
    obj.set("blocked"sv, true);
    obj.set("reason"sv, public_web_reason(verdict));
    obj.set("error"sv, ak_string_from_qstring(message));
    obj.set("blocked_url"sv, ak_string_from_qstring(AuthReadPolicy::sanitizePublicUrl(url)));
    print_json(obj);
}

// RAV-57 M4: a stable, machine-readable name for each network error.
AK::StringView network_error_code(Requests::NetworkError error)
{
    using Requests::NetworkError;
    switch (error) {
    case NetworkError::UnableToResolveProxy:
        return "proxy_unresolved"sv;
    case NetworkError::UnableToResolveHost:
        return "dns_failed"sv;
    case NetworkError::UnableToConnect:
        return "connection_failed"sv;
    case NetworkError::TimeoutReached:
        return "timed_out"sv;
    case NetworkError::TooManyRedirects:
        return "too_many_redirects"sv;
    case NetworkError::SSLHandshakeFailed:
    case NetworkError::SSLVerificationFailed:
    case NetworkError::SSLSelfSignedCertificate:
    case NetworkError::SSLCertificateUnknownIssuer:
    case NetworkError::SSLCertificateExpired:
    case NetworkError::SSLCertificateNotYetValid:
    case NetworkError::SSLCertificateNameMismatch:
    case NetworkError::SSLCertificateInvalid:
    case NetworkError::SSLRootCertificatesUnavailable:
        return "tls_failed"sv;
    case NetworkError::MalformedUrl:
        return "invalid_url"sv;
    case NetworkError::IncompleteContent:
    case NetworkError::InvalidContentEncoding:
        return "bad_response"sv;
    case NetworkError::CanceledByEmbedder:
        return "canceled"sv;
    case NetworkError::RequestServerDied:
    case NetworkError::CacheReadFailed:
    case NetworkError::Unknown:
        return "unknown"sv;
    }
    return "unknown"sv;
}

// RAV-57 M4: the page itself didn't load. `network_error` is set for a failed connection (the
// browser would show its own "Can't reach" page, which must never be read as the site);
// `http_status` is the last top-level HTTP status when one arrived.
void print_load_error_json(
    AK::StringView reason,
    AK::String const& message,
    AK::String const& url,
    Optional<AK::StringView> network_error,
    Optional<u32> http_status)
{
    JsonObject obj;
    obj.set("ok"sv, false);
    obj.set("status"sv, "error"sv);
    obj.set("reason"sv, reason);
    obj.set("error"sv, message);
    if (!url.is_empty())
        obj.set("url"sv, url);
    if (network_error.has_value())
        obj.set("network_error"sv, *network_error);
    if (http_status.has_value())
        obj.set("http_status"sv, static_cast<i64>(*http_status));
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
    bool const public_web = (mode == HeadlessMode::PublicRead);
    if (public_web) {
        QString message;
        PublicWebCheck const verdict = check_public_hop(rawUrl, message);
        if (verdict != PublicWebCheck::Ok) {
            print_blocked_json(verdict, message, rawUrl);
            return 1;
        }
    }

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

    auto privacy = RavelConfig::loadPrivacySettingsFromFile(RavelConfig::defaultConfigPath());
    privacy.updateListsDaily = false;
    ContentBlockerBridge::applyPolicy(*app, privacy);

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
        // Public-web hop tracking (PublicRead only).
        QString current_hop_url = rawUrl.trimmed();
        bool has_top_level_request = false;
        u64 top_level_request_id = 0;
        // RAV-57 M4: outcome of the top-level document request, followed across redirect hops
        // (every mode), so a page that failed to load is reported as a failure.
        Optional<u64> doc_request_id;
        Optional<u32> doc_http_status;
        Optional<Requests::NetworkError> doc_network_error;
        int doc_redirect_hops = 0;
        bool const target_is_http = target_url.scheme() == "http"sv || target_url.scheme() == "https"sv;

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

        // Refuses a non-public hop: stops the load, prints a blocked JSON result, and exits.
        // Returns true when the hop is public and the load may continue.
        auto allow_public_hop = [&](QString const& hop_url) -> bool {
            if (!public_web)
                return true;
            if (finished)
                return false;
            QString message;
            PublicWebCheck const verdict = check_public_hop(hop_url, message);
            if (verdict == PublicWebCheck::Ok)
                return true;
            finished = true;
            timeout_timer->stop();
            view->stop_loading();
            print_blocked_json(verdict, message, hop_url);
            Core::EventLoop::current().quit(1);
            return false;
        };

        // Observe network events (public LibWebView devtools hooks) to learn how the top-level
        // document request ended. The first request after the load starts is the document; while
        // its last answer is a redirect, the next request is the next hop (a redirect response has
        // no document, so nothing else can start in between).
        view->did_connect_devtools_client();
        view->on_network_request_started = [&](
                                               u64 request_id,
                                               URL::URL const& url,
                                               ByteString const&,
                                               Vector<HTTP::Header> const&,
                                               ByteBuffer,
                                               Optional<String>,
                                               String,
                                               bool,
                                               Web::Fetch::Infrastructure::RequestPriority) {
            if (finished || !load_requested)
                return;
            bool const after_redirect = doc_http_status.has_value() && *doc_http_status >= 300 && *doc_http_status < 400;
            if (!doc_request_id.has_value() || after_redirect) {
                if (after_redirect)
                    ++doc_redirect_hops;
                doc_request_id = request_id;
                doc_http_status.clear();
                doc_network_error.clear();
            }
            if (public_web) {
                QString const req_url = qstring_from_ak_string(url.serialize());
                if (!has_top_level_request || req_url == current_hop_url) {
                    has_top_level_request = true;
                    top_level_request_id = request_id;
                }
            }
        };
        view->on_network_response_headers_received = [&](
                                                         u64 request_id,
                                                         u32 status_code,
                                                         Optional<String> const&,
                                                         Vector<HTTP::Header> const& headers,
                                                         Requests::CacheState) {
            if (finished)
                return;
            if (doc_request_id.has_value() && request_id == *doc_request_id)
                doc_http_status = status_code;
            if (!public_web || !has_top_level_request || request_id != top_level_request_id)
                return;
            if (status_code < 300 || status_code >= 400)
                return;
            for (HTTP::Header const& h : headers) {
                QString const name = QString::fromUtf8(h.name.characters(), static_cast<qsizetype>(h.name.length())).trimmed().toLower();
                if (name != QStringLiteral("location"))
                    continue;
                QString const raw_location = QString::fromUtf8(h.value.characters(), static_cast<qsizetype>(h.value.length())).trimmed();
                if (raw_location.isEmpty())
                    break;
                QString const resolved = QUrl(current_hop_url).resolved(QUrl(raw_location)).toString(QUrl::FullyEncoded);
                if (allow_public_hop(resolved.isEmpty() ? raw_location : resolved))
                    current_hop_url = resolved;
                break;
            }
        };
        view->on_network_request_finished = [&](
                                                u64 request_id,
                                                u64,
                                                Requests::RequestTimingInfo const&,
                                                Optional<Requests::NetworkError> const& network_error) {
            if (finished || !doc_request_id.has_value() || request_id != *doc_request_id)
                return;
            if (network_error.has_value())
                doc_network_error = *network_error;
        };

        // Returns true (and prints the error) when the top-level document failed to load.
        auto report_failed_load = [&](AK::String const& loaded_url) -> bool {
            if (doc_network_error.has_value()) {
                auto const message = MUST(AK::String::formatted(
                    "The page could not be loaded: {}", Requests::network_error_to_string(*doc_network_error)));
                print_load_error_json("network_error"sv, message, loaded_url, network_error_code(*doc_network_error), doc_http_status);
                return true;
            }
            if (doc_http_status.has_value() && *doc_http_status >= 300 && *doc_http_status < 400) {
                // The load ended on a redirect: a redirect loop (Fetch stops after 20 hops), or a
                // redirect the browser refused to follow (bad port, disallowed scheme...).
                bool const loop = doc_redirect_hops >= 19;
                auto const message = loop
                    ? MUST(AK::String::formatted("The page could not be loaded: too many redirects ({} hops)", doc_redirect_hops + 1))
                    : MUST(AK::String::formatted("The page could not be loaded: the browser refused to follow a redirect (HTTP {})", *doc_http_status));
                print_load_error_json("network_error"sv, message, loaded_url,
                    loop ? "too_many_redirects"sv : "redirect_blocked"sv, doc_http_status);
                return true;
            }
            if (target_is_http && !doc_request_id.has_value()) {
                // An http(s) page that loaded without any request reaching the network was refused
                // by the browser itself (a blocked port, for example) and shows its error page.
                // Engine-bump caveat: this relies on every network fetch of the document raising a
                // devtools request event. A headless read is always a fresh process with no HTTP
                // cache, so that holds today; if a future Ladybird served the document from an
                // in-process cache without that event, this would report a false "blocked", so
                // re-check it when the Ladybird pin moves (the chaos harness's page reads show it).
                print_load_error_json("network_error"sv,
                    "The page could not be loaded: the browser blocked the request"_string, loaded_url,
                    "blocked"sv, {});
                return true;
            }
            return false;
        };

        // Adds the top-level HTTP status to a result. An HTTP error (4xx/5xx) is not a successful
        // read: ok:false with reason "http_error"; the server's page is still included. Returns
        // the process exit code.
        auto annotate_http_status = [&](JsonObject& obj) -> int {
            if (!doc_http_status.has_value())
                return 0;
            obj.set("http_status"sv, static_cast<i64>(*doc_http_status));
            if (*doc_http_status < 400)
                return 0;
            obj.set("ok"sv, false);
            obj.set("status"sv, "error"sv);
            obj.set("reason"sv, "http_error"sv);
            obj.set("error"sv, MUST(AK::String::formatted("The server answered HTTP {}", *doc_http_status)));
            return 1;
        };

        if (public_web) {
            view->on_url_change = [&](URL::URL const& next_url) {
                if (finished || !load_requested)
                    return;
                if (next_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
                    return;
                QString const next = qstring_from_ak_string(next_url.serialize());
                if (allow_public_hop(next))
                    current_hop_url = next;
            };
        }

        // RAV-291: a page that draws itself by script may show nothing yet when its load finishes. Look
        // again for up to 5 seconds before saying it is empty.
        Function<void()> run_extraction;
        int empty_looks_left = target_is_blank ? 0 : 10;
        auto look_again_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(500), [&]() {
            if (!finished)
                run_extraction();
        });
        auto shows_nothing_yet = [&](WebView::DebuggerValue const& value) {
            if (mode != HeadlessMode::Read && mode != HeadlessMode::PublicRead)
                return false;
            if (value.type != WebView::DebuggerValueType::String)
                return false;
            auto parsed = JsonValue::from_string(value.text.to_utf8());
            if (parsed.is_error() || !parsed.value().is_object())
                return false;
            auto const markdown = parsed.value().as_object().get_string("markdown"sv);
            return !markdown.has_value() || markdown->bytes_as_string_view().is_whitespace();
        };

        auto on_script_result = [&](WebView::DebuggerValue value) {
            if (finished || !eval_requested)
                return;
            if (empty_looks_left > 0 && shows_nothing_yet(value)) {
                --empty_looks_left;
                look_again_timer->start();
                return;
            }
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

            if (mode == HeadlessMode::Read || mode == HeadlessMode::PublicRead) {
                auto markdown = strip_control_chars(
                    extracted.get_string("markdown"sv).value_or(AK::String {}),
                    true);
                obj.set("markdown"sv, markdown);
                if (mode == HeadlessMode::PublicRead) {
                    obj.set("public_web"sv, true);
                    double const hidden = extracted.get_double_with_precision_loss("hidden_text_filtered"sv).value_or(0);
                    obj.set("hidden_text_filtered"sv, static_cast<i64>(hidden > 0 ? hidden : 0));
                }
            } else {
                if (auto elements = extracted.get_array("elements"sv); elements.has_value())
                    obj.set("elements"sv, *elements);
                else
                    obj.set("elements"sv, JsonArray {});
            }

            exit_code = annotate_http_status(obj);
            print_json(obj);
            Core::EventLoop::current().quit(exit_code);
        };

        view->on_load_finish = [&](URL::URL const& loaded_url) {
            if (finished || !load_requested)
                return;

            if (!target_is_blank && loaded_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
                return;

            if (!allow_public_hop(qstring_from_ak_string(loaded_url.serialize())))
                return;

            final_url_str = loaded_url.serialize();
            page_title_str = view->title().to_utf8();

            if (report_failed_load(final_url_str)) {
                finished = true;
                timeout_timer->stop();
                Core::EventLoop::current().quit(1);
                return;
            }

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
                        exit_code = annotate_http_status(obj);
                        print_json(obj);
                        Core::EventLoop::current().quit(exit_code);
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

            run_extraction();
        };

        run_extraction = [&]() {
            auto script_or_error = AK::String::from_utf8(
                (mode == HeadlessMode::Read || mode == HeadlessMode::PublicRead) ? kMarkdownExtractScript : kSnapshotExtractScript);
            if (script_or_error.is_error()) {
                finished = true;
                timeout_timer->stop();
                print_error_json("Failed to prepare headless extraction script"sv);
                Core::EventLoop::current().quit(1);
                return;
            }

            view->js_console_input(script_or_error.release_value(), [&](ErrorOr<WebView::DebuggerValue> result) {
                // A page that went away without answering: the time limit reports it.
                if (!result.is_error())
                    on_script_result(result.release_value());
            });
        };

        timeout_timer->start();
        load_requested = true;
        view->load_from_browser_ui(target_url);

        auto exec_result = app->execute();
        if (!exec_result.is_error() && exit_code != 0)
            exit_code = exec_result.value();

        timeout_timer->stop();
        look_again_timer->stop();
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

int run_headless_public_read(char const* argv0, QString const& rawUrl, int timeoutSeconds)
{
    return run_headless(argv0, rawUrl, HeadlessMode::PublicRead, timeoutSeconds);
}

}
