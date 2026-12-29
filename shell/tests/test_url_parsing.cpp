#include "engine/StringUtils.h"
#include "model/UrlDisplayParts.h"

#include <QString>
#include <QVariantMap>

#include <iostream>
#include <string>

namespace {

int failures = 0;

void expect_url(QString const& input, std::string const& expected)
{
    auto parsed = Ravel::parse_user_url(input);
    if (!parsed.has_value()) {
        std::cerr << "FAIL: parse_user_url(\"" << input.toStdString()
                  << "\") returned empty, expected \"" << expected << "\"\n";
        ++failures;
        return;
    }

    auto const serialized = parsed->serialize();
    auto const view = serialized.bytes_as_string_view();
    std::string const actual(view.characters_without_null_termination(), view.length());
    if (actual != expected) {
        std::cerr << "FAIL: parse_user_url(\"" << input.toStdString()
                  << "\") == \"" << actual << "\", expected \"" << expected << "\"\n";
        ++failures;
        return;
    }

    std::cout << "PASS: \"" << input.toStdString() << "\" -> \"" << actual << "\"\n";
}

}

int main()
{
    expect_url(QStringLiteral("localhost:8080"), "http://localhost:8080/");
    expect_url(QStringLiteral("localhost:8080/api/health"), "http://localhost:8080/api/health");
    expect_url(QStringLiteral("127.0.0.1:3000"), "http://127.0.0.1:3000/");
    expect_url(QStringLiteral("example.com"), "https://example.com/");
    expect_url(QStringLiteral("example.com:8443"), "https://example.com:8443/");
    expect_url(QStringLiteral("https://example.com"), "https://example.com/");
    expect_url(QStringLiteral("about:blank"), "about:blank");
    expect_url(
        QStringLiteral("data:text/html,<h1>Hi</h1>"),
        "data:text/html,<h1>Hi</h1>");

    auto expect_parts = [](QString const& rawUrl,
                            QString const& expectedHost,
                            QString const& expectedPath,
                            QString const& expectedKind,
                            bool expectedSecure,
                            bool expectedShowMore) {
        QVariantMap const parts = Ravel::url_display_parts(rawUrl);
        QString const host = parts.value(QStringLiteral("host")).toString();
        QString const path = parts.value(QStringLiteral("path")).toString();
        QString const kind = parts.value(QStringLiteral("kind")).toString();
        bool const secure = parts.value(QStringLiteral("secure")).toBool();
        bool const showMore = parts.value(QStringLiteral("showMore")).toBool();
        if (host != expectedHost || path != expectedPath || kind != expectedKind
            || secure != expectedSecure || showMore != expectedShowMore) {
            std::cerr << "FAIL: url_display_parts(\"" << rawUrl.toStdString()
                      << "\") -> {host=\"" << host.toStdString()
                      << "\", path=\"" << path.toStdString()
                      << "\", kind=\"" << kind.toStdString()
                      << "\", secure=" << (secure ? "true" : "false")
                      << ", showMore=" << (showMore ? "true" : "false")
                      << "}, expected {host=\"" << expectedHost.toStdString()
                      << "\", path=\"" << expectedPath.toStdString()
                      << "\", kind=\"" << expectedKind.toStdString()
                      << "\", secure=" << (expectedSecure ? "true" : "false")
                      << ", showMore=" << (expectedShowMore ? "true" : "false") << "}\n";
            ++failures;
            return;
        }
        std::cout << "PASS: url_display_parts(\"" << rawUrl.toStdString() << "\")\n";
    };

    expect_parts(QStringLiteral("https://www.nullbee.com/p/ravel?x=1#y"),
        QStringLiteral("nullbee.com"), QStringLiteral("/p/ravel"), QStringLiteral("web"), true, true);
    expect_parts(QStringLiteral("http://a.b/"),
        QStringLiteral("a.b"), QString(), QStringLiteral("insecure"), false, true);
    expect_parts(QStringLiteral("https://u:p@h.io/a/"),
        QStringLiteral("h.io"), QStringLiteral("/a"), QStringLiteral("web"), true, true);
    expect_parts(QStringLiteral("https://[::1]:8080/x"),
        QStringLiteral("::1"), QStringLiteral("/x"), QStringLiteral("web"), true, true);
    expect_parts(QStringLiteral("ravel://settings#tabs"),
        QStringLiteral("Settings"), QStringLiteral(" / Tabs"), QStringLiteral("internal"), false, true);
    expect_parts(QStringLiteral("ravel://settings/appearance#theme-glass-opacity"),
        QStringLiteral("Settings"), QStringLiteral(" / Appearance"), QStringLiteral("internal"), false, true);
    expect_parts(QStringLiteral("ravel://settings"),
        QStringLiteral("Settings"), QStringLiteral(" / General"), QStringLiteral("internal"), false, true);
    expect_parts(QStringLiteral("about:blank"),
        QString(), QString(), QStringLiteral("blank"), false, false);
    expect_parts(QString(),
        QString(), QString(), QStringLiteral("blank"), false, false);
    expect_parts(QStringLiteral("data:text/html,<h1>Hi</h1>"),
        QStringLiteral("data"), QString(), QStringLiteral("data"), false, true);
    expect_parts(QStringLiteral("file:///home/u/a.html"),
        QStringLiteral("a.html"), QString(), QStringLiteral("file"), false, true);
    expect_parts(QStringLiteral("blob:https://evil.test/1234-5678"),
        QStringLiteral("blob:evil.test"), QString(), QStringLiteral("blob"), false, true);
    expect_parts(QStringLiteral("resource://ladybird/about-pages/settings.html"),
        QStringLiteral("resource://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ftp://files.example.com/archive.zip"),
        QStringLiteral("files.example.com"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("https://example.com/caf%C3%A9"),
        QStringLiteral("example.com"), QStringLiteral("/caf\u00E9"), QStringLiteral("web"), true, true);
    // L4-111: BiDi overrides / ALM / control chars stripped from decoded path and local fileName.
    expect_parts(QStringLiteral("https://example.com/a%E2%80%AEb%D8%9Cc"),
        QStringLiteral("example.com"), QStringLiteral("/abc"), QStringLiteral("web"), true, true);
    expect_parts(QStringLiteral("file:///tmp/invoice_%E2%80%AEfdp.exe"),
        QStringLiteral("invoice_fdp.exe"), QString(), QStringLiteral("file"), false, true);

    // Security Must-Fix: IDN homographs must render as ASCII punycode (never decoded Cyrillic/Unicode)
    expect_parts(QStringLiteral("https://xn--80ak6aa92e.com/"),
        QStringLiteral("xn--80ak6aa92e.com"), QString(), QStringLiteral("web"), true, true);
    expect_parts(QStringLiteral("https://www.xn--80ak6aa92e.com/login"),
        QStringLiteral("xn--80ak6aa92e.com"), QStringLiteral("/login"), QStringLiteral("web"), true, true);
    expect_parts(QStringLiteral("https://\u0430pple.com/"),
        QStringLiteral("xn--pple-43d.com"), QString(), QStringLiteral("web"), true, true);

    // Security Should-Fix (a): special-scheme backslash authority confusion (WHATWG parity)
    expect_parts(QStringLiteral("https://evil.com\\@bank.com/"),
        QStringLiteral("evil.com"), QStringLiteral("/@bank.com"), QStringLiteral("web"), true, true);
    expect_parts(QStringLiteral("HTTP://evil.com\\@bank.com/login?q=a\\b"),
        QStringLiteral("evil.com"), QStringLiteral("/@bank.com/login"), QStringLiteral("insecure"), false, true);

    // Security Should-Fix (b): ravel:// allow-list & userinfo spoofing rejection
    expect_parts(QStringLiteral("ravel://settings/../general"),
        QStringLiteral("Settings"), QStringLiteral(" / General"), QStringLiteral("internal"), false, true);
    expect_parts(QStringLiteral("ravel://bank.com"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ravel://settings@evil.com"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ravel://settings@evil.com#tabs"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ravel://settings@evil.com/general"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ravel://settings/general@evil.com"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ravel://settingsx/general"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);

    // RAV-51 §3.3: settings routes, legacy #section rewrite and safety.
    auto expect_route = [](QString const& input, QString const& expectedUrl) {
        QString const actual = Ravel::settings_url_for_route(Ravel::parse_settings_route(input));
        if (actual != expectedUrl) {
            std::cerr << "FAIL: settings route(\"" << input.toStdString() << "\") == \"" << actual.toStdString()
                      << "\", expected \"" << expectedUrl.toStdString() << "\"\n";
            ++failures;
            return;
        }
        std::cout << "PASS: settings route(\"" << input.toStdString() << "\") -> \"" << actual.toStdString() << "\"\n";
    };
    expect_route(QStringLiteral("ravel://settings"), QStringLiteral("ravel://settings/general"));
    expect_route(QStringLiteral("ravel://settings/"), QStringLiteral("ravel://settings/general"));
    expect_route(QStringLiteral("ravel://settings#appearance"), QStringLiteral("ravel://settings/appearance"));
    expect_route(QStringLiteral("ravel://settings#tabs"), QStringLiteral("ravel://settings/tabs"));
    expect_route(QStringLiteral("ravel://settings#import"), QStringLiteral("ravel://settings/general/import"));
    expect_route(QStringLiteral("ravel://settings#media"), QStringLiteral("ravel://settings/media"));
    expect_route(QStringLiteral("ravel://settings#passwords"), QStringLiteral("ravel://settings/passwords"));
    expect_route(QStringLiteral("ravel://settings#fallback"), QStringLiteral("ravel://settings/fallback"));
    expect_route(QStringLiteral("ravel://settings#automation"), QStringLiteral("ravel://settings/automation"));
    expect_route(QStringLiteral("ravel://settings#shortcuts"), QStringLiteral("ravel://settings/shortcuts"));
    expect_route(QStringLiteral("ravel://settings#search"), QStringLiteral("ravel://settings/general#search-engine"));
    expect_route(QStringLiteral("ravel://settings/appearance#theme-glass-opacity"),
        QStringLiteral("ravel://settings/appearance#theme-glass-opacity"));
    expect_route(QStringLiteral("RAVEL://Settings/About/Licenses"), QStringLiteral("ravel://settings/about/licenses"));
    expect_route(QStringLiteral("ravel://settings/general/import"), QStringLiteral("ravel://settings/general/import"));
    expect_route(QStringLiteral("ravel://settings/tabs/import"), QStringLiteral("ravel://settings/tabs"));
    expect_route(QStringLiteral("ravel://settings/evil"), QStringLiteral("ravel://settings/general"));
    expect_route(QStringLiteral("ravel://settings/../general"), QStringLiteral("ravel://settings/general"));
    expect_route(QStringLiteral("ravel://settings/appearance#Bad_Anchor!"), QStringLiteral("ravel://settings/appearance"));
    expect_route(QStringLiteral("about:preferences/tabs"), QStringLiteral("ravel://settings/tabs"));
    expect_route(QStringLiteral("chrome://settings/automation#automation-enabled"),
        QStringLiteral("ravel://settings/automation#automation-enabled"));
    expect_route(QStringLiteral("import"), QStringLiteral("ravel://settings/general/import"));
    expect_route(QStringLiteral("search"), QStringLiteral("ravel://settings/general#search-engine"));
    expect_route(QStringLiteral("appearance#theme-mode"), QStringLiteral("ravel://settings/appearance#theme-mode"));
    expect_route(QString(), QStringLiteral("ravel://settings/general"));
    if (Ravel::internal_page_for_url(QStringLiteral("ravel://settings/appearance")) != QStringLiteral("settings")
        || Ravel::internal_page_for_url(QStringLiteral("about:settings/tabs")) != QStringLiteral("settings")
        || !Ravel::internal_page_for_url(QStringLiteral("ravel://settings/x?y")).isEmpty()
        || !Ravel::internal_page_for_url(QStringLiteral("ravel://settings@evil.com/general")).isEmpty()) {
        std::cerr << "FAIL: internal_page_for_url settings path allow-list\n";
        ++failures;
    } else {
        std::cout << "PASS: internal_page_for_url settings path allow-list\n";
    }

    if (Ravel::display_host_for_url(QStringLiteral("https://xn--80ak6aa92e.com/")) != QStringLiteral("xn--80ak6aa92e.com")
        || Ravel::display_host_for_url(QStringLiteral("https://evil.com\\@bank.com/")) != QStringLiteral("evil.com")
        || Ravel::display_host_for_url(QStringLiteral("ravel://bank.com")) != QStringLiteral("ravel://")
        || Ravel::display_host_for_url(QStringLiteral("ravel://settings@evil.com")) != QStringLiteral("ravel://")) {
        std::cerr << "FAIL: display_host_for_url security checks failed\n";
        ++failures;
    } else {
        std::cout << "PASS: display_host_for_url IDN/backslash/ravel-spoof guards\n";
    }

    if (!Ravel::is_blocked_about_webui_url(QStringLiteral("about:settings"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("ABOUT:SETTINGS?x=1"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("AbOuT:SeTtInGs?x=1#y"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:%73ettings"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:%2573ettings"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:set\ttings"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("a\tbout:settings"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("a\nbout:crashes"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("resource://ladybird/about-pages/settings.html"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("res\tource://ladybird/"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:crashes"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:%63rashes"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:welcome"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:%57elcome"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("About:WeLcOmE"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:about"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:extensions"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:support"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:version"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:blank/settings"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:%62lank"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:"))
        || !Ravel::is_blocked_about_webui_url(QStringLiteral("about:certificate"), false)
        || Ravel::is_blocked_about_webui_url(QStringLiteral("about:certificate"), true)
        || Ravel::is_blocked_about_webui_url(QStringLiteral("about:blank"))
        || Ravel::is_blocked_about_webui_url(QStringLiteral("ABOUT:BLANK?q=1#h"))
        || Ravel::is_blocked_about_webui_url(QStringLiteral("about:srcdoc"))
        || Ravel::is_blocked_about_webui_url(QStringLiteral("https://example.com/about:settings"))) {
        std::cerr << "FAIL: is_blocked_about_webui_url checks failed\n";
        ++failures;
    } else {
        std::cout << "PASS: is_blocked_about_webui_url WebUI host allowlist & percent-decode guard\n";
    }

    // FIX-04 (DIFF-01 / DIFF-03 / UI-03): WHATWG tab/newline stripping, canonical_origin_key,
    // numeric IPv4 / IPv6 canonicalization, and page-initiated local-file / WebUI navigation gate.
    if (Ravel::normalize_special_scheme_url(QStringLiteral("ht\ttps://evil.com\\@bank.com/")) != QStringLiteral("https://evil.com/@bank.com/")
        || Ravel::canonical_origin_key(QStringLiteral("https://www.Example.com:443/p")) != QStringLiteral("https://www.example.com")
        || Ravel::canonical_origin_key(QStringLiteral("http://www.Example.com:80/p")) != QStringLiteral("http://www.example.com")
        || Ravel::canonical_origin_key(QStringLiteral("https://example.com:8443/p")) != QStringLiteral("https://example.com:8443")
        || Ravel::canonical_origin_key(QStringLiteral("http://0177.0.0.1:8080/p")) != QStringLiteral("http://127.0.0.1:8080")
        || Ravel::canonical_origin_key(QStringLiteral("http://0x7f000001:3000/p")) != QStringLiteral("http://127.0.0.1:3000")
        || Ravel::canonical_origin_key(QStringLiteral("http://127.1:8080/p")) != QStringLiteral("http://127.0.0.1:8080")
        || Ravel::canonical_origin_key(QStringLiteral("https://[::1]:8443/p")) != QStringLiteral("https://[::1]:8443")
        || Ravel::canonical_origin_key(QStringLiteral("https://example.com:0/p")) != QString()
        || Ravel::canonical_origin_key(QStringLiteral("blob:https://app.example.org/uuid")) != QStringLiteral("https://app.example.org")
        || !Ravel::canonical_origin_key(QStringLiteral("blob:ftp://trusted.com/uuid")).isEmpty()
        || Ravel::canonical_origin_key(QStringLiteral("https://evil.com\\@trusted.com/")) != QStringLiteral("https://evil.com")) {
        std::cerr << "FAIL: canonical_origin_key / normalize_special_scheme_url checks failed\n";
        ++failures;
    } else {
        std::cout << "PASS: canonical_origin_key & WHATWG backslash/tab/IPv4/IPv6/port-0 normalization\n";
    }

    if (!Ravel::is_blocked_page_initiated_url(QStringLiteral("file:///etc/passwd"), QStringLiteral("https://evil.example/"))
        || !Ravel::is_blocked_page_initiated_url(QStringLiteral("file:///etc/passwd"), QString())
        || !Ravel::is_blocked_page_initiated_url(QStringLiteral("ravel://settings"), QStringLiteral("https://evil.example/"))
        || !Ravel::is_blocked_page_initiated_url(QStringLiteral("resource://ladybird/inspector.css"), QStringLiteral("https://evil.example/"))
        || !Ravel::is_blocked_page_initiated_url(QStringLiteral("about:settings"), QStringLiteral("https://evil.example/"))
        || Ravel::is_blocked_page_initiated_url(QStringLiteral("file:///tmp/b.html"), QStringLiteral("file:///tmp/a.html"))
        || Ravel::is_blocked_page_initiated_url(QStringLiteral("https://example.com/ok"), QStringLiteral("https://evil.example/"))) {
        std::cerr << "FAIL: is_blocked_page_initiated_url navigation policy checks failed\n";
        ++failures;
    } else {
        std::cout << "PASS: is_blocked_page_initiated_url distinguishes page-initiated local/WebUI loads from local-file links\n";
    }

    if (failures > 0) {
        std::cerr << failures << " URL parsing test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all URL parsing checks passed\n";
    return 0;
}
