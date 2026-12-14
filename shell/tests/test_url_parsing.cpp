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
        QStringLiteral("Settings"), QString(), QStringLiteral("internal"), true, true);
    expect_parts(QStringLiteral("about:blank"),
        QString(), QString(), QStringLiteral("blank"), true, false);
    expect_parts(QString(),
        QString(), QString(), QStringLiteral("blank"), true, false);
    expect_parts(QStringLiteral("data:text/html,<h1>Hi</h1>"),
        QStringLiteral("data"), QString(), QStringLiteral("data"), true, true);
    expect_parts(QStringLiteral("file:///home/u/a.html"),
        QStringLiteral("a.html"), QString(), QStringLiteral("file"), true, true);
    expect_parts(QStringLiteral("https://example.com/caf%C3%A9"),
        QStringLiteral("example.com"), QStringLiteral("/caf\u00E9"), QStringLiteral("web"), true, true);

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
    expect_parts(QStringLiteral("ravel://settings"),
        QStringLiteral("Settings"), QString(), QStringLiteral("internal"), true, true);
    expect_parts(QStringLiteral("ravel://bank.com"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ravel://settings@evil.com"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);
    expect_parts(QStringLiteral("ravel://settings@evil.com#tabs"),
        QStringLiteral("ravel://"), QString(), QStringLiteral("unknown"), false, false);

    if (Ravel::display_host_for_url(QStringLiteral("https://xn--80ak6aa92e.com/")) != QStringLiteral("xn--80ak6aa92e.com")
        || Ravel::display_host_for_url(QStringLiteral("https://evil.com\\@bank.com/")) != QStringLiteral("evil.com")
        || Ravel::display_host_for_url(QStringLiteral("ravel://bank.com")) != QStringLiteral("ravel://")
        || Ravel::display_host_for_url(QStringLiteral("ravel://settings@evil.com")) != QStringLiteral("ravel://")) {
        std::cerr << "FAIL: display_host_for_url security checks failed\n";
        ++failures;
    } else {
        std::cout << "PASS: display_host_for_url IDN/backslash/ravel-spoof guards\n";
    }

    if (failures > 0) {
        std::cerr << failures << " URL parsing test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all URL parsing checks passed\n";
    return 0;
}
