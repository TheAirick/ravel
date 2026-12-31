#include "HeadlessRunner.h"

#include "automation/AuthReadPolicy.h"

#include "PageExtractScripts.h"
#include "ContentBlockerBridge.h"
#include "RavelWebApplication.h"
#include "config/RavelConfig.h"
#include "model/UrlDisplayParts.h"
#include "StringUtils.h"

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibHTTP/Header.h>
#include <LibMain/Main.h>
#include <LibRequests/NetworkError.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/HTML/SelectItem.h>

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

AK::String safe_headless_url(AK::String const& url)
{
    auto const sanitized = AuthReadPolicy::sanitizePublicUrl(qstring_from_ak_string(url));
    return ak_string_from_qstring(sanitized.section(QLatin1Char('#'), 0, 0));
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
        obj.set("url"sv, safe_headless_url(url));
    if (network_error.has_value())
        obj.set("network_error"sv, *network_error);
    if (http_status.has_value())
        obj.set("http_status"sv, static_cast<i64>(*http_status));
    print_json(obj);
}

AK::String strip_control_chars(AK::StringView input, bool keep_newlines_and_tabs)
{
    return ak_string_from_qstring(AuthReadPolicy::stripControlChars(qstring_from_ak_string(input), keep_newlines_and_tabs));
}

constexpr AK::StringView kSnapshotExtractScript = R"RAVEL_JS(
(() => {
    try {
)RAVEL_JS"
    RAVEL_TEXT_VISIBILITY_HELPER_JS
    R"RAVEL_JS(
    const SKIP_TAGS = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'HEAD']);
    const INTERACTIVE_ROLES = new Set([
        'button', 'link', 'textbox', 'searchbox', 'checkbox', 'radio', 'switch',
        'combobox', 'listbox', 'menuitem', 'tab', 'slider', 'spinbutton', 'option'
    ]);
    const LANDMARK_ROLES = new Set([
        'main', 'navigation', 'banner', 'contentinfo', 'complementary',
        'search', 'region', 'dialog', 'alert', 'form'
    ]);

    function normalizeText(str) {
        return ravelCleanText(str,256);
    }

    function classify(el) {
        const tag = (__S.get(el,'tagName') || '').toLowerCase();
        const explicitRole = normalizeText(__S.call(el,'getAttribute','role')).toLowerCase();

        if (tag === 'input') {
            const inputType = (__S.call(el,'getAttribute','type') || 'text').toLowerCase();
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
        if (tag === 'a' && __S.call(el,'hasAttribute','href')) {
            return { role: explicitRole || 'link', interactive: true };
        }
        if (tag === 'textarea') {
            return { role: explicitRole || 'textbox', interactive: true };
        }
        if (tag === 'select') {
            return { role: explicitRole || 'combobox', interactive: true };
        }
        if (__S.get(el,'isContentEditable')) return {role:'textbox',interactive:true};
        if (explicitRole && INTERACTIVE_ROLES.has(explicitRole)) {
            return { role: explicitRole, interactive: true };
        }
        if (__S.call(el,'getAttribute','contenteditable') === 'true') {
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
        if ((tag === 'section' || tag === 'article') && (__S.call(el,'hasAttribute','aria-label') || __S.call(el,'hasAttribute','aria-labelledby'))) {
            return { role: explicitRole || 'region', interactive: false };
        }
        return null;
    }

    const elements = [];
    let refCounter = 1;

    let remaining = 512000;
    function walk(node,depth = 0) {
        if (depth > 64 || --__remainingNodes < 0 || elements.length >= 2000 || remaining <= 0 || Date.now() > __deadline) return;
        if (!node || __S.get(node,'nodeType') !== 1) return;
        const upperTag = (__S.get(node,'tagName') || '').toUpperCase();
        if (SKIP_TAGS.has(upperTag) || ravelTextVisibility(node) !== 'visible') return;

        const info = classify(node);
        if (info) {
            const tag = upperTag.toLowerCase();
            const {name,nameSource} = ravelAccessibleName(node);
            const item = {
                ref: `@e${refCounter++}`,
                role: info.role,
                tag,
                name,
                interactive: info.interactive,
            };
            if (nameSource) item.name_source = nameSource;
            if (tag === 'a' && __S.call(node,'hasAttribute','href')) {
                const resolved = ravelSanitizeHref(__S.get(node,'href'));
                if (resolved) item.href = resolved;
            }
            const sensitive = isSensitiveInput(node);
            if (sensitive) {
                item.value = '[redacted]';
            } else if (tag === 'input') {
                const inputType = (__S.call(node,'getAttribute','type') || 'text').toLowerCase();
                if (inputType === 'checkbox' || inputType === 'radio') {
                    item.value = __S.get(node,'checked') ? 'checked' : 'unchecked';
                } else if (inputType !== 'password' && inputType !== 'button' && inputType !== 'submit' && inputType !== 'reset') {
                    const val = normalizeText(__S.get(node,'value') || '');
                    if (val) item.value = val;
                }
            } else if (tag === 'textarea') {
                const val = normalizeText(__S.get(node,'value') || '');
                if (val) item.value = val;
            }
            remaining -= JSON.stringify(item).length;
            if (remaining >= 0) elements.push(item);
            if (sensitive) return;
        }
        for (let child = __S.get(node,'firstElementChild'); child && __remainingNodes > 0 && elements.length < 2000
            && remaining > 0 && Date.now() <= __deadline; child = __S.get(child,'nextElementSibling'))
            walk(child,depth+1);
    }

    const root = __S.get(document,'body');
    if (root) walk(root);

    return JSON.stringify({
        title: normalizeText(__S.get(document,'title') || ''),
        elements,
    });
    } catch (_) { return JSON.stringify({error:'extraction_failed'}); }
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
    if (is_blocked_about_webui_url(rawUrl, /*hasCertificateWarning=*/false)
        || is_blocked_about_webui_url(qstring_from_ak_string(parsed_url->serialize()), /*hasCertificateWarning=*/false)) {
        print_error_json("Blocked internal URL"sv);
        return 1;
    }

    auto libexec_or_error = RavelWebApplication::resolve_ladybird_libexec_dir();
    if (libexec_or_error.is_error()) {
        print_error_json(libexec_or_error.error().string_literal());
        return 1;
    }

    char arg0_fallback[] = "ravel-shell";
    // raveld owns an unpredictable private directory for this one run.
    QByteArray profile = qgetenv("RAVEL_HEADLESS_PROFILE");
    char temp_profile[] = "--temporary-profile";
    char profile_flag[] = "--profile-path";
    bool const isolated = !profile.isEmpty() && profile.startsWith('/')
        && profile == qgetenv("TMPDIR") + "/ladybird-profile";
    int const count = isolated ? 3 : 2;
    char* synthetic_argv[] = {
        const_cast<char*>(argv0 ? argv0 : arg0_fallback),
        isolated ? profile_flag : temp_profile,
        isolated ? profile.data() : nullptr,
        nullptr,
    };

    Vector<AK::StringView> arg_views;
    for (int i = 0; i < count; ++i)
        arg_views.append(AK::StringView(synthetic_argv[i], __builtin_strlen(synthetic_argv[i])));

    Main::Arguments arguments {
        .argc = count,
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
        // Anonymous headless runs are filtered by the daemon's per-run proxy.
        auto* page = view.ptr();
        view->on_request_alert = [page](auto const&, auto const&) { page->alert_closed(); };
        view->on_request_confirm = [page](auto const&, auto const&) { page->confirm_closed(false); };
        view->on_request_prompt = [page](auto const&, auto const&, auto const&) { page->prompt_closed({}); };
        view->on_request_date_picker = [page](auto const&, auto const&, auto const&, auto const&) { page->date_picker_closed({}); };
        view->on_request_file_picker = [page](auto const&, auto) { page->file_picker_closed({}); };
        view->on_request_select_dropdown = [page](auto, auto, auto const&) { page->select_dropdown_closed({}); };
        view->on_request_passkey_choice = [](auto, auto const&, auto const&, auto onChoice) { onChoice({}); };
        auto const target_url = *parsed_url;
        bool fixture = false;
#if RAVEL_BUILD_TESTS
        // Exercise the same extraction and dependency filter on a single
        // loopback URL. Never relax the public-read admission path.
        int const port = qEnvironmentVariableIntValue("RAVEL_BENCH_PORT");
        fixture = mode == HeadlessMode::Read && port > 0 && port <= 65535
            && qgetenv("QT_QPA_PLATFORM") == "offscreen" && qgetenv("DBUS_SESSION_BUS_ADDRESS") == "disabled:"
            && rawUrl == QString("http://127.0.0.1:%1/hydrate").arg(port);
#endif
        bool const interactive = fixture || (public_web && qgetenv("RAVEL_PUBLIC_INTERACTIVE") == "1");
        if (interactive && (!isolated || (!fixture && target_url.scheme() != "https"sv) || target_url.includes_credentials()))
            return 1;
        view->on_allow_network_request = [interactive, target_url](URL::URL const& url, ByteString const& type, Function<void(bool)> decide) {
            if (!interactive)
                return decide(true);
            if (url.includes_credentials() || !target_url.origin().is_same_origin(url.origin()))
                return decide(false);
            if (type == "main_frame"sv)
                return decide(url.equals(target_url, URL::ExcludeFragment::Yes));
            decide(type == "stylesheet"sv || type == "script"sv || type == "xmlhttprequest"sv || type == "sub_frame"sv);
        };
        bool const target_is_blank = target_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes);
        bool finished = false;
        bool load_requested = false;
        bool eval_requested = false;
        AK::String final_url_str;
        AK::String page_title_str;
        HeadlessDocumentRequest document;
        Optional<Requests::NetworkError> doc_network_error;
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

        // The devtools events report each transport request of the navigation.
        view->did_connect_devtools_client();
        view->on_network_request_started = [&](
                                               u64 request_id,
                                               URL::URL const& url,
                                               ByteString const&,
                                               Vector<HTTP::Header> const&,
                                               ByteBuffer,
                                               Optional<String>,
                                               String,
                                               bool is_navigation,
                                               Web::Fetch::Infrastructure::RequestPriority) {
            if (!finished && load_requested && document.started(request_id, url, is_navigation))
                doc_network_error.clear();
        };
        view->on_network_response_headers_received = [&](
                                                         u64 request_id,
                                                         u32 status_code,
                                                         Optional<String> const&,
                                                         Vector<HTTP::Header> const& headers,
                                                         Requests::CacheState) {
            if (!finished && document.request_id.has_value() && request_id == *document.request_id
                && status_code >= 200 && status_code < 300) {
                for (auto const& header : headers) {
                    auto const name = header.name.view().trim_whitespace();
                    auto const value = header.value.view().trim_whitespace();
                    if ((name.equals_ignoring_ascii_case("content-type"sv) && value.starts_with("application/octet-stream"sv, CaseSensitivity::CaseInsensitive))
                        || (name.equals_ignoring_ascii_case("content-disposition"sv) && value.starts_with("attachment"sv, CaseSensitivity::CaseInsensitive))) {
                        finished = true;
                        timeout_timer->stop();
                        view->stop_loading();
                        print_error_json("Cannot read a download as a page"sv);
                        Core::EventLoop::current().quit(1);
                        return;
                    }
                }
            }
            if (!finished)
                document.received_headers(request_id, status_code, headers, public_web, allow_public_hop);
        };
        view->on_network_request_finished = [&](
                                                u64 request_id,
                                                u64,
                                                Requests::RequestTimingInfo const&,
                                                Optional<Requests::NetworkError> const& network_error) {
            if (finished || !document.request_id.has_value() || request_id != *document.request_id)
                return;
            if (network_error.has_value())
                doc_network_error = *network_error;
        };

        // Returns true (and prints the error) when the top-level document failed to load.
        auto report_failed_load = [&](AK::String const& loaded_url) -> bool {
            if (doc_network_error.has_value()) {
                auto const message = MUST(AK::String::formatted(
                    "The page could not be loaded: {}", Requests::network_error_to_string(*doc_network_error)));
                print_load_error_json("network_error"sv, message, loaded_url, network_error_code(*doc_network_error), document.http_status);
                return true;
            }
            if (document.is_redirect()) {
                // The load ended on a redirect: a redirect loop (Fetch stops after 20 hops), or a
                // redirect the browser refused to follow (bad port, disallowed scheme...).
                bool const loop = document.redirect_hops >= 19;
                auto const message = loop
                    ? MUST(AK::String::formatted("The page could not be loaded: too many redirects ({} hops)", document.redirect_hops + 1))
                    : MUST(AK::String::formatted("The page could not be loaded: the browser refused to follow a redirect (HTTP {})", *document.http_status));
                print_load_error_json("network_error"sv, message, loaded_url,
                    loop ? "too_many_redirects"sv : "redirect_blocked"sv, document.http_status);
                return true;
            }
            if (target_is_http && !document.request_id.has_value()) {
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
            if (!document.http_status.has_value())
                return 0;
            obj.set("http_status"sv, static_cast<i64>(*document.http_status));
            if (*document.http_status < 400)
                return 0;
            obj.set("ok"sv, false);
            obj.set("status"sv, "error"sv);
            obj.set("reason"sv, "http_error"sv);
            obj.set("error"sv, MUST(AK::String::formatted("The server answered HTTP {}", *document.http_status)));
            return 1;
        };

        view->on_url_change = [&](URL::URL const& next_url) {
            if (finished || !load_requested || next_url.equals(URL::about_blank(), URL::ExcludeFragment::Yes))
                return;
            if (allow_public_hop(qstring_from_ak_string(next_url.serialize())))
                final_url_str = next_url.serialize();
        };

        // RAV-291: a page that draws itself by script may show nothing yet when its load finishes. Look
        // again for up to 5 seconds before saying it is empty.
        Function<void()> run_extraction;
        int empty_looks_left = target_is_blank ? 0 : 10;
        auto look_again_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(500), [&]() {
            if (!finished)
                run_extraction();
        });
        Optional<AK::String> previous;
        int probes = 0;
        // A script or meta refresh after a 200 starts a new top-level load.
        // Discard late answers and track its status independently of subframes.
        u64 generation = 0;
        view->on_load_start = [&]() {
            if (finished || !load_requested)
                return;
            ++generation;
            previous.clear();
            eval_requested = false;
            look_again_timer->stop();
            if (document.http_status.has_value() && !document.is_redirect()) {
                document = {};
                doc_network_error.clear();
            }
        };
        auto shows_nothing_yet = [&](Optional<AK::String> const& value) {
            if (mode != HeadlessMode::Read && mode != HeadlessMode::PublicRead)
                return false;
            if (!value.has_value())
                return false;
            auto parsed = JsonValue::from_string(*value);
            if (parsed.is_error() || !parsed.value().is_object())
                return false;
            if (parsed.value().as_object().has("no_body"sv) || parsed.value().as_object().has("error"sv))
                return false;
            auto const markdown = parsed.value().as_object().get_string("markdown"sv);
            return !markdown.has_value() || markdown->bytes_as_string_view().is_whitespace();
        };

        auto on_script_result = [&](Optional<AK::String> value) {
            if (finished || !eval_requested)
                return;
            if (interactive && value.has_value() && probes++ < 6 && (!previous.has_value() || *previous != *value || shows_nothing_yet(value))) {
                previous = value;
                look_again_timer->start();
                return;
            }
            if (interactive && (!value.has_value() || !previous.has_value() || *previous != *value || shows_nothing_yet(value))) {
                finished = true;
                timeout_timer->stop();
                print_error_json("Page not ready"sv);
                Core::EventLoop::current().quit(1);
                return;
            }
            if (empty_looks_left > 0 && shows_nothing_yet(value)) {
                --empty_looks_left;
                look_again_timer->start();
                return;
            }
            finished = true;
            timeout_timer->stop();

            if (!value.has_value()) {
                print_error_json("JavaScript extraction did not return a JSON string"sv);
                Core::EventLoop::current().quit(1);
                return;
            }

            auto const json_text = *value;
            auto parsed = JsonValue::from_string(json_text);
            if (parsed.is_error() || !parsed.value().is_object()) {
                print_error_json("JavaScript extraction returned malformed JSON"sv);
                Core::EventLoop::current().quit(1);
                return;
            }

            auto const& extracted = parsed.value().as_object();
            if (extracted.has("error"sv)) {
                print_error_json("Page extraction failed"sv);
                Core::EventLoop::current().quit(1);
                return;
            }
            auto title = strip_control_chars(page_title_str, false);
            if (title.is_empty()) {
                if (auto js_title = extracted.get_string("title"sv); js_title.has_value())
                    title = strip_control_chars(*js_title, false);
            }

            JsonObject obj;
            obj.set("ok"sv, true);
            if (interactive) {
                obj.set("interactive"sv, true);
                obj.set("visible_text"sv, strip_control_chars(extracted.get_string("text"sv).value_or(AK::String {}), true));
            }
            obj.set("url"sv, safe_headless_url(final_url_str));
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
                        obj.set("url"sv, safe_headless_url(final_url_str));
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

            auto script = script_or_error.release_value();
            if (interactive) {
                script = MUST(AK::String::formatted("(() => {{ {} return ravelWithCaptchaContext((R,c) => c.state === 'none' && !document.querySelector('input[type=password]') ? ({}) : null, ''); }})()",
                    kRavelCaptchaDetectHelperJs, script));
            }
            view->run_javascript_isolated(move(script), "ravel-agent-internal"sv,
                [&, expected = generation](Optional<AK::String> result) {
                    if (generation == expected)
                        on_script_result(std::move(result));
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
