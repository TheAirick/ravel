#include "engine/StringUtils.h"

#include <QString>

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

    if (failures > 0) {
        std::cerr << failures << " URL parsing test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all URL parsing checks passed\n";
    return 0;
}
