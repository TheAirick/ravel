#include "engine/CrashDiagnostics.h"

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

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

// Item 5: verify that writing directly to fd 2 and immediately calling abort()
// after installStderrCapture() delivers the message to the original stderr 50/50 times.
bool testAbortDrainsStderr(int rounds, int& passedOut, int& sigabrtOut)
{
    passedOut = 0;
    sigabrtOut = 0;
    for (int i = 0; i < rounds; ++i) {
        int outPipe[2] = { -1, -1 };
        if (::pipe(outPipe) != 0)
            return false;

        pid_t const pid = ::fork();
        if (pid < 0) {
            ::close(outPipe[0]);
            ::close(outPipe[1]);
            return false;
        }
        if (pid == 0) {
            ::close(outPipe[0]);
            ::dup2(outPipe[1], STDERR_FILENO);
            ::close(outPipe[1]);

            installStderrCapture();
            // Exercise both immediate abort (bytes in pipe) and tiny-delay abort (reader active).
            if ((i % 3) == 1)
                ::usleep(100);
            char const msg[] = "FATAL-SHELL-ABORT-MARKER-144\n";
            (void)::write(STDERR_FILENO, msg, sizeof(msg) - 1);
            std::abort();
        }

        ::close(outPipe[1]);
        std::string captured;
        char buf[256];
        for (;;) {
            ssize_t const n = ::read(outPipe[0], buf, sizeof(buf));
            if (n > 0)
                captured.append(buf, static_cast<size_t>(n));
            else if (n < 0 && errno == EINTR)
                continue;
            else
                break;
        }
        ::close(outPipe[0]);

        int status = 0;
        (void)::waitpid(pid, &status, 0);
        bool const diedByAbrt = WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
        if (diedByAbrt)
            ++sigabrtOut;
        if (diedByAbrt && captured.find("FATAL-SHELL-ABORT-MARKER-144") != std::string::npos)
            ++passedOut;
    }
    return passedOut == rounds && sigabrtOut == rounds;
}

} // namespace

int main(int argc, char* argv[])
{
    // Run Item 5 fork+abort drain check while strictly single-threaded (before QCoreApplication).
    int abortPassed = 0;
    int abortSig = 0;
    bool const abortOk = testAbortDrainsStderr(50, abortPassed, abortSig);

    QCoreApplication app(argc, argv);

    check("fatal-abort-drains-stderr-50-of-50", abortOk,
        QStringLiteral("delivered=%1/50 sigabrt=%2/50").arg(abortPassed).arg(abortSig));

    setBuildInfo(
        QStringLiteral("0.1.0-nightly.8 (Dec 20, 2026)"),
        QStringLiteral("bf57e6b"),
        QStringLiteral("2026-12-20"),
        QStringLiteral("ab7e603"));

    // 1. Item 2: URL sanitization cuts EVERY address down to origin only (never path/query/file path).
    check("origin-https-cuts-path-query-fragment",
        sanitizeUrlForReport(QStringLiteral("https://user:pass@gemini.google.com/app/c0ffee1234?token=secret&foo=1#sec"))
            == QStringLiteral("https://gemini.google.com"),
        sanitizeUrlForReport(QStringLiteral("https://user:pass@gemini.google.com/app/c0ffee1234?token=secret&foo=1#sec")));
    check("origin-http-keeps-port-drops-path",
        sanitizeUrlForReport(QStringLiteral("http://127.0.0.1:44391/crash-page?secret=1#frag"))
            == QStringLiteral("http://127.0.0.1:44391"),
        sanitizeUrlForReport(QStringLiteral("http://127.0.0.1:44391/crash-page?secret=1#frag")));
    check("origin-file-drops-local-path",
        sanitizeUrlForReport(QStringLiteral("file:///home/chi/private/tax-return.pdf"))
            == QStringLiteral("file:"),
        sanitizeUrlForReport(QStringLiteral("file:///home/chi/private/tax-return.pdf")));
    check("origin-data-url",
        sanitizeUrlForReport(QStringLiteral("data:text/html,<h1>secret</h1>")) == QStringLiteral("data:"));
    check("origin-blob-url",
        sanitizeUrlForReport(QStringLiteral("blob:https://example.com/1234-5678")) == QStringLiteral("blob:"));
    check("origin-about-url",
        sanitizeUrlForReport(QStringLiteral("about:blank?x=1#y")) == QStringLiteral("about:blank"));
    check("origin-malformed-fallback-never-keeps-path",
        sanitizeUrlForReport(QStringLiteral("https://example.com:notaport/secret/path?x=1"))
            == QStringLiteral("https://example.com"),
        sanitizeUrlForReport(QStringLiteral("https://example.com:notaport/secret/path?x=1")));

    // 2. Item 3 + Nit (d): Rust panic captured with buildRev; LibWebView cross-tab banners & JS logs dropped.
    resetForTesting();
    qint64 const t0 = 100000;
    recordStderrLine(QStringLiteral("163228.262 ladybird-render(4242): (js warn) \"secret token in console\""), t0);
    recordStderrLine(QStringLiteral("163228.263 ladybird-render(9999): (js log) \"other tab sandboxed log\""), t0 + 1);
    recordStderrLine(QStringLiteral("WebContent process crashed! Last page loaded: https://sandboxed-bank.example/account/12345"), t0 + 5);
    recordStderrLine(QStringLiteral("WebContent process ended for its memory use! Last page loaded: https://other-tab.example/doc/99"), t0 + 6);
    recordStderrLine(QStringLiteral("thread '<unnamed>' (4242) panicked at Libraries/LibWeb/Rust/src/css/computed_values.rs:5903:10:"), t0 + 10);
    recordStderrLine(QStringLiteral("computed values decode for every non-constraint descriptor"), t0 + 11);
    recordStderrLine(QStringLiteral("Loaded https://gemini.google.com/app/c0ffee1234?token=SECRET#top"), t0 + 12);
    recordStderrLine(QStringLiteral("ravel-shell: tab 1: page crashed; showing the crash card"), t0 + 25);

    noteCrashedView(4242, t0 + 30, /*sandboxedSession=*/false);
    QString const details = formatCrashDetails(
        QStringLiteral("ProcessCrash"),
        QStringLiteral("https://gemini.google.com/app/c0ffee1234?authuser=0#top"),
        4242,
        t0 + 30,
        /*sandboxedSession=*/false);

    check("details-has-build-info-and-rev",
        details.contains(QStringLiteral("Ravel: 0.1.0-nightly.8 (Dec 20, 2026) (rev bf57e6b)"))
            && details.contains(QStringLiteral("Engine: Ladybird 2026-12-20 (ab7e603)")),
        details);
    check("details-has-rust-panic-and-message",
        details.contains(QStringLiteral("computed_values.rs:5903:10"))
            && details.contains(QStringLiteral("computed values decode for every non-constraint descriptor")));
    check("details-origin-only-in-url-and-lines",
        details.contains(QStringLiteral("URL: https://gemini.google.com\n"))
            && details.contains(QStringLiteral("Loaded https://gemini.google.com"))
            && !details.contains(QStringLiteral("c0ffee1234"))
            && !details.contains(QStringLiteral("SECRET"))
            && !details.contains(QStringLiteral("authuser=0"))
            && !details.contains(QStringLiteral("#top")));
    check("details-drops-cross-tab-banners-and-js-console",
        !details.contains(QStringLiteral("sandboxed-bank.example"))
            && !details.contains(QStringLiteral("other-tab.example"))
            && !details.contains(QStringLiteral("Last page loaded:"))
            && !details.contains(QStringLiteral("secret token"))
            && !details.contains(QStringLiteral("sandboxed log"))
            && !details.contains(QStringLiteral("ravel-shell: tab 1")));

    // 3. Item 3: Two-crash Sandboxed + Shared isolation (even for untagged lines).
    resetForTesting();
    recordStderrLine(QStringLiteral("VERIFICATION FAILED: sandbox_only at LibWeb/Foo.cpp:10"), t0);
    recordStderrLine(QStringLiteral("Loaded https://sandbox-private.example/secret/path"), t0 + 1);
    noteCrashedView(5001, t0 + 10, /*sandboxedSession=*/true);
    QString const sbDetails = formatCrashDetails(
        QStringLiteral("ProcessCrash"),
        QStringLiteral("https://sandbox-private.example/secret/path"),
        5001,
        t0 + 10,
        /*sandboxedSession=*/true);
    // Another tab (Shared, PID 5002) crashes 500 ms later.
    noteCrashedView(5002, t0 + 500, /*sandboxedSession=*/false);
    QString const shDetails = formatCrashDetails(
        QStringLiteral("ProcessCrash"),
        QStringLiteral("https://shared-site.example/home"),
        5002,
        t0 + 500,
        /*sandboxedSession=*/false);

    check("sandboxed-tab-sees-own-untagged-verify",
        sbDetails.contains(QStringLiteral("sandbox_only"))
            && sbDetails.contains(QStringLiteral("Session: sandboxed"))
            && !sbDetails.contains(QStringLiteral("/secret/path")));
    check("shared-tab-never-sees-sandboxed-crash-lines",
        !shDetails.contains(QStringLiteral("sandbox_only"))
            && !shDetails.contains(QStringLiteral("sandbox-private.example")));

    // 4. Item 4: Purge on Sandboxed close/clear AND automatic expiry after 30 s.
    releaseCrashedView(5001, t0 + 10, /*sandboxedSession=*/true);
    check("sandboxed-release-purges-lines",
        recentCrashLinesForPid(5001, t0 + 20).isEmpty()
            && recentCrashLinesForPid(0, t0 + 20).isEmpty());

    resetForTesting();
    recordStderrLine(QStringLiteral("VERIFICATION FAILED: expires_soon at Foo.cpp:1"), t0);
    check("before-expiry-present", recentCrashLinesForPid(0, t0 + 5000).size() == 1);
    expireOldEntries(t0 + 35000);
    check("after-30s-expired", recentCrashLinesForPid(0, t0 + 35000).isEmpty());

    // 5. Item 6: Widened abort/crash trigger coverage.
    struct TriggerCase {
        char const* label;
        char const* line;
    };
    static constexpr TriggerCase kTriggers[] = {
        { "unexpected-error", "UNEXPECTED ERROR: Failed to allocate at Libraries/LibWeb/DOM/Node.cpp:88" },
        { "glibc-assert", "ladybird-render: foo.c:42: bar: Assertion `ptr != NULL' failed." },
        { "terminate-called", "terminate called after throwing an instance of 'std::bad_alloc'" },
        { "skia-fatal-lower", "../../third_party/skia/src/core/SkCanvas.cpp:123: fatal error: \"assert(ok)\"" },
        { "free-invalid-ptr", "free(): invalid pointer" },
        { "malloc-tcache", "malloc(): unaligned tcache chunk detected" },
        { "double-free", "double free or corruption (fasttop)" },
        { "stack-smashing", "*** stack smashing detected ***: terminated" },
        { "rust-fatal-runtime", "fatal runtime error: failed to initiate panic, error 5" },
        { "rust-stack-overflow", "thread 'main' has overflowed its stack" },
    };
    for (auto const& tc : kTriggers) {
        resetForTesting();
        recordStderrLine(QString::fromUtf8(tc.line), t0);
        QStringList const got = recentCrashLinesForPid(0, t0 + 50);
        check(tc.label, got.size() == 1 && got.first().contains(QString::fromUtf8(tc.line).left(16)), got.join(QStringLiteral(" | ")));
    }

    if (g_failures > 0) {
        std::cerr << g_failures << " crash diagnostics test(s) failed\n";
        return 1;
    }
    std::cout << "All crash diagnostics tests passed\n";
    return 0;
}
