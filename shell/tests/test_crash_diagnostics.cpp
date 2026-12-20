#include "engine/CrashDiagnostics.h"

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <iostream>

using namespace Ravel::CrashDiagnostics;

namespace {

int g_failures = 0;

void check(char const* name, bool ok, QString const& detail = QString())
{
    if (ok) {
        std::cout << "PASS: " << name << "\n";
    } else {
        ++g_failures;
        std::cerr << "FAIL: " << name;
        if (!detail.isEmpty())
            std::cerr << " (" << detail.toStdString() << ")";
        std::cerr << "\n";
    }
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);

    setBuildInfo(QStringLiteral("0.1.0-nightly.8 (rev a750de0)"), QStringLiteral("2026-12-20"), QStringLiteral("ab7e603064be"));

    // 1. URL sanitization strips userinfo, query, and fragment; redacts data:/blob:.
    check("sanitize-https-query-fragment",
        sanitizeUrlForReport(QStringLiteral("https://user:pass@gemini.google.com/agent?token=secret&foo=1#sec"))
            == QStringLiteral("https://gemini.google.com/agent"),
        sanitizeUrlForReport(QStringLiteral("https://user:pass@gemini.google.com/agent?token=secret&foo=1#sec")));
    check("sanitize-data-url",
        sanitizeUrlForReport(QStringLiteral("data:text/html,<h1>secret</h1>")) == QStringLiteral("data:..."));
    check("sanitize-blob-url",
        sanitizeUrlForReport(QStringLiteral("blob:https://example.com/1234-5678")) == QStringLiteral("blob:..."));
    check("sanitize-about-url",
        sanitizeUrlForReport(QStringLiteral("about:blank")) == QStringLiteral("about:blank"));

    // 2. Rust panic + continuation lines + hub banner captured; JS console logs never captured.
    resetForTesting();
    qint64 const t0 = 100000;
    recordStderrLine(QStringLiteral("163228.262 ladybird-render(4242): (js warn) \"secret token in console\""), t0);
    recordStderrLine(QStringLiteral("163228.263 ladybird-render(9999): (js log) \"other tab sandboxed log\""), t0 + 1);
    recordStderrLine(QStringLiteral("thread '<unnamed>' (4242) panicked at Libraries/LibWeb/Rust/src/css/computed_values.rs:5903:10:"), t0 + 10);
    recordStderrLine(QStringLiteral("computed values decode for every non-constraint descriptor"), t0 + 11);
    recordStderrLine(QStringLiteral("note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace"), t0 + 12);
    recordStderrLine(QStringLiteral("WebContent process crashed! Last page loaded: https://gemini.google.com/agent?authuser=0#top"), t0 + 20);
    recordStderrLine(QStringLiteral("ravel-shell: tab 1: page crashed; showing the crash card"), t0 + 25);

    QString const details = formatCrashDetails(
        QStringLiteral("ProcessCrash"),
        QStringLiteral("https://gemini.google.com/agent?authuser=0#top"),
        4242,
        t0 + 30,
        /*sandboxedSession=*/false);

    check("details-has-build-info",
        details.contains(QStringLiteral("Ravel: 0.1.0-nightly.8 (rev a750de0)"))
            && details.contains(QStringLiteral("Engine: Ladybird 2026-12-20 (ab7e603064be)")));
    check("details-has-rust-panic-and-message",
        details.contains(QStringLiteral("computed_values.rs:5903:10"))
            && details.contains(QStringLiteral("computed values decode for every non-constraint descriptor")));
    check("details-sanitizes-hub-url",
        details.contains(QStringLiteral("WebContent process crashed! Last page loaded: https://gemini.google.com/agent"))
            && !details.contains(QStringLiteral("authuser=0"))
            && !details.contains(QStringLiteral("#top")));
    check("details-excludes-js-console",
        !details.contains(QStringLiteral("secret token"))
            && !details.contains(QStringLiteral("sandboxed log"))
            && !details.contains(QStringLiteral("ravel-shell: tab 1")));

    // 3. PID isolation: another renderer's panic does not bleed into this renderer's crash details.
    QString const otherDetails = formatCrashDetails(
        QStringLiteral("ProcessCrash"),
        QStringLiteral("https://example.com/"),
        9999,
        t0 + 30,
        /*sandboxedSession=*/true);
    check("pid-isolation-excludes-other-renderer-panic",
        !otherDetails.contains(QStringLiteral("computed_values.rs"))
            && otherDetails.contains(QStringLiteral("Session: sandboxed")));

    // 4. C++ VERIFICATION FAILED + backtrace frames + ANSI stripping.
    resetForTesting();
    recordStderrLine(QStringLiteral("\x1b[31;1mVERIFICATION FAILED:\x1b[0m !m_node.is_null() at Libraries/LibWeb/DOM/Node.cpp:123"), t0 + 50000);
    recordStderrLine(QStringLiteral("/nix/store/xxx-ladybird/lib/liblagom-web.so(+0x1234) [0x7f001234]"), t0 + 50001);
    recordStderrLine(QStringLiteral("163228.999 ladybird-gpu(111): unrelated gpu message"), t0 + 50002);
    recordStderrLine(QStringLiteral("should not be captured after unrelated subsystem log"), t0 + 50003);

    QStringList const verifyLines = recentCrashLinesForPid(7777, t0 + 50100);
    check("verify-captured-and-ansi-stripped",
        verifyLines.size() == 2
            && verifyLines.at(0) == QStringLiteral("VERIFICATION FAILED: !m_node.is_null() at Libraries/LibWeb/DOM/Node.cpp:123")
            && verifyLines.at(1).contains(QStringLiteral("liblagom-web.so")),
        verifyLines.join(QStringLiteral(" | ")));

    // 5. Old crashes outside time window are excluded.
    QStringList const stale = recentCrashLinesForPid(7777, t0 + 100000, 15000);
    check("stale-lines-excluded", stale.isEmpty(), stale.join(QStringLiteral(" | ")));

    if (g_failures > 0) {
        std::cerr << g_failures << " crash diagnostics test(s) failed\n";
        return 1;
    }
    std::cout << "All crash diagnostics tests passed\n";
    return 0;
}
