#include "engine/CrashDiagnostics.h"
#include "engine/CrashLogStore.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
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
            if (::write(STDERR_FILENO, msg, sizeof(msg) - 1) != static_cast<ssize_t>(sizeof(msg) - 1))
                ::_exit(98);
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

// RAV-205: runs `body` in a child process (with stderr in `captured`) and returns its wait status,
// or -1 if it was still running after 5 s.
template<typename Body>
int runInChild(std::string& captured, Body body)
{
    captured.clear();
    int outPipe[2] = { -1, -1 };
    if (::pipe2(outPipe, O_CLOEXEC | O_NONBLOCK) != 0)
        return -1;
    std::cout.flush(); // or the child's exit() prints the parent's buffered lines again
    pid_t const pid = ::fork();
    if (pid == 0) {
        struct rlimit const noCore { 0, 0 };
        (void)::setrlimit(RLIMIT_CORE, &noCore);
        ::dup2(outPipe[1], STDERR_FILENO);
        body();
        ::_exit(99);
    }
    ::close(outPipe[1]);
    int status = -1;
    auto const drain = [&] {
        char buf[4096];
        ssize_t n = 0;
        while ((n = ::read(outPipe[0], buf, sizeof(buf))) > 0)
            captured.append(buf, static_cast<size_t>(n));
    };
    for (int waitedMs = 0; pid > 0; ++waitedMs) {
        drain();
        pid_t const done = ::waitpid(pid, &status, WNOHANG);
        if (done == pid)
            break;
        if (waitedMs >= 5000) {
            ::kill(pid, SIGKILL);
            (void)::waitpid(pid, nullptr, 0);
            status = -1;
            break;
        }
        ::usleep(1000);
    }
    drain();
    ::close(outPipe[0]);
    return status;
}

enum class QuitCase {
    BusyReader,
    HelperWrites,  // another process keeps the pipe open and keeps writing, as Ladybird's helpers can
    StderrStalled, // nobody reads the original stderr, so the reader is stuck writing to it
};

// Exits while the stderr reader is busy with lines that use everything it has.
[[noreturn]] void exitWhileReaderIsBusy(int round, QuitCase quitCase)
{
    if (quitCase == QuitCase::StderrStalled) {
        int stalled[2] = { -1, -1 };
        if (::pipe2(stalled, O_NONBLOCK) != 0)
            ::_exit(98);
        char const fill[4096] = {};
        while (::write(stalled[1], fill, sizeof(fill)) > 0) { }
        (void)::fcntl(stalled[1], F_SETFL, 0);
        ::dup2(stalled[1], STDERR_FILENO);
    }
    installStderrCapture();
    static char const lines[] = "thread 'main' (12) panicked at https://user@example.com/a?b=c [::1]:80 \"k\":\"v\"\n"
                                "prog: file.c:1: f: Assertion `x' failed.\n"
                                "ladybird-render(34): VERIFICATION FAILED: x at file:///home/a/b.cpp:1\n";
    if (quitCase == QuitCase::HelperWrites && ::fork() == 0) {
        // Ends by SIGPIPE once the parent, then the pipe's only reader, is gone.
        ::signal(SIGPIPE, SIG_DFL);
        (void)::close_range(3, ~0U, 0);
        while (::write(STDERR_FILENO, lines, sizeof(lines) - 1) > 0) { }
        ::_exit(0);
    }
    for (int i = 0; i < 40; ++i)
        (void)!::write(STDERR_FILENO, lines, sizeof(lines) - 1);
    ::usleep(static_cast<useconds_t>(round % 10) * 100);
    std::exit(0);
}

void testExitWithBusyReader(char const* name, QuitCase quitCase)
{
    constexpr int kRounds = 100;
    int crashed = 0;
    int hung = 0;
    int other = 0;
    std::string captured;
    for (int i = 0; i < kRounds; ++i) {
        int const status = runInChild(captured, [&] { exitWhileReaderIsBusy(i, quitCase); });
        if (status == -1)
            ++hung;
        else if (WIFSIGNALED(status))
            ++crashed;
        else if (WEXITSTATUS(status) != 0)
            ++other;
    }
    check(name, crashed + hung + other == 0,
        QStringLiteral("crashed=%1 hung=%2 other=%3").arg(crashed).arg(hung).arg(other));
}

// A crash late in exit(), after recording has stopped, must still get its last line out.
void testCrashDuringExitKeepsLastLine()
{
    int delivered = 0;
    std::string captured;
    for (int i = 0; i < 20; ++i) {
        int const status = runInChild(captured, [] {
            // Registered before the capture, so it runs after the capture's own exit handler.
            (void)std::atexit([] {
                static char const msg[] = "LATE-EXIT-ABORT-MARKER-205\n";
                (void)!::write(STDERR_FILENO, msg, sizeof(msg) - 1);
                std::abort();
            });
            installStderrCapture();
            std::exit(0);
        });
        if (status != -1 && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT
            && captured.find("LATE-EXIT-ABORT-MARKER-205") != std::string::npos)
            ++delivered;
    }
    check("crash-during-exit-keeps-last-line-20-of-20", delivered == 20, QStringLiteral("delivered=%1/20").arg(delivered));
}

} // namespace

int main(int argc, char* argv[])
{
    // Run Item 5 fork+abort drain check while strictly single-threaded (before QCoreApplication).
    int abortPassed = 0;
    int abortSig = 0;
    bool const abortOk = testAbortDrainsStderr(50, abortPassed, abortSig);
    testExitWithBusyReader("exit-with-busy-reader-100-of-100", QuitCase::BusyReader);
    testExitWithBusyReader("exit-while-helper-writes-100-of-100", QuitCase::HelperWrites);
    testExitWithBusyReader("exit-with-stalled-stderr-100-of-100", QuitCase::StderrStalled);
    testCrashDuringExitKeepsLastLine();

    QCoreApplication app(argc, argv);

    {
        Ravel::CrashLogStore store(true);
        QString const site = QStringLiteral("https://private.example/secret?code=abc#access_token=xyz");
        QStringList const lines { QStringLiteral("ASSERTION FAILED: /home/alice/doc alice ") + site,
            QStringLiteral("Cookie: password"), QString(1024, QChar(0x2603)) };
        QString const id = store.recordCrash(QStringLiteral("ProcessCrash"), site, lines, false);
        QString const summary = store.reportSummary(id);
        check("report-only-known-descriptions-and-shortening-notice",
            summary.startsWith(QStringLiteral("Page crashed\nAn internal check failed.\nSummary shortened."))
                && summary.contains(QStringLiteral("use Copy")) && !summary.contains(QStringLiteral("alice"))
                && !summary.contains(QStringLiteral("private.example")) && !summary.contains(QStringLiteral("code="))
                && !summary.contains(QStringLiteral("access_token")) && !summary.contains(QStringLiteral("password")));
        QString const hidden = store.recordCrash(QStringLiteral("ExceededMemoryLimit"), site, lines, true);
        check("report-private-crash-generic", store.reportSummary(hidden) == QStringLiteral("Page crashed"));
        store.clear();
        check("report-cleared-crash-generic", store.reportSummary(id) == QStringLiteral("Page crashed"));
    }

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
        sanitizeUrlForReport(QStringLiteral("file:///home/user/private/tax-return.pdf"))
            == QStringLiteral("file:"),
        sanitizeUrlForReport(QStringLiteral("file:///home/user/private/tax-return.pdf")));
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

    QString const diagnostic = QStringLiteral("/home/example/report at https://user:password@private.example/path?token=secret#part");
    check("private-diagnostics-mask-home-and-address", !redactUrlsInLine(diagnostic).contains("example")
        && redactUrlsInLine(diagnostic).contains("~/report") && !sanitizeUrlsInLine(diagnostic).contains("/home/")
        && !sanitizeUrlsInLine(diagnostic).contains("password") && !sanitizeUrlsInLine(diagnostic).contains("secret"));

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

    // 6. RAV-148: Table-driven redaction tests (both direct and two-stage recordStderrLine -> CrashLogStore hideSite).
    {
        struct RedactCase {
            char const* name;
            char const* input;
            char const* privateForbidden; // Must NOT appear after redactUrlsInLine OR two-stage hideSite=true.
            char const* normalMustContain; // Must appear after sanitizeUrlsInLine (origin only).
            char const* normalForbidden; // Must NOT appear after sanitizeUrlsInLine.
            char const* privateForbidden2; // Optional second string forbidden in private mode.
            char const* normalForbidden2; // Optional second string forbidden in normal mode.
        };
        static constexpr RedactCase kCases[] = {
            { "bare-ipv4-port", "err 192.168.1.50:8443 boom", "192.168.1.50", "192.168.1.50:8443", nullptr, nullptr, nullptr },
            { "bare-ipv4-path-query", "err 192.168.1.50:8443/admin?k=secret-v4 boom", "192.168.1.50", "192.168.1.50:8443", "secret-v4", nullptr, nullptr },
            { "bare-host-path-query", "err secret-d.example/path-d?x=1 boom", "secret-d.example", "secret-d.example", "path-d", nullptr, nullptr },
            { "bare-host-only", "err secret-d.example boom", "secret-d.example", "secret-d.example", nullptr, nullptr, nullptr },
            { "bare-sub-host-port", "err sub.bank.co.uk:443 boom", "bank.co.uk", "sub.bank.co.uk:443", nullptr, nullptr, nullptr },
            { "paren-in-url", "err https://en.wikipedia.org/wiki/Foo_(bar)?q=secret-e boom", "secret-e", "https://en.wikipedia.org", "Foo_(bar)", nullptr, nullptr },
            { "paren-wrapped-url", "err (https://en.wikipedia.org/wiki/Foo_(bar)?q=secret-e) boom", "secret-e", "(https://en.wikipedia.org)", "Foo_(bar)", nullptr, nullptr },
            { "unmatched-paren-in-url", "err https://en.wikipedia.org/wiki/Foo)?q=secret-e boom", "secret-e", "https://en.wikipedia.org", ")?q=", nullptr, nullptr },
            { "proto-relative-path-query", "err //cdn-k.example.com/x.js?y=k boom", "cdn-k.example.com", "//cdn-k.example.com", "x.js", nullptr, nullptr },
            { "proto-relative-ipv4", "err //192.168.1.50:8443/x?y=secret-pr boom", "192.168.1.50", "//192.168.1.50:8443", "secret-pr", nullptr, nullptr },
            { "bracketed-ipv6-port", "err [fe80::1234]:443 boom", "fe80::1234", "[fe80::1234]:443", nullptr, nullptr, nullptr },
            { "bracketed-ipv6-path", "err [fe80::1234]:443/p?q=secret-v6 boom", "fe80::1234", "[fe80::1234]:443", "secret-v6", nullptr, nullptr },
            { "bare-ipv6", "err 2001:db8::99 boom", "2001:db8::99", "2001:db8::99", nullptr, nullptr, nullptr },
            { "bare-ipv6-loopback", "err ::1 boom", "::1", "::1", nullptr, nullptr, nullptr },
            { "bare-ipv6-zone", "err fe80::1%eth0 boom", "fe80::1", "fe80::1%eth0", nullptr, nullptr, nullptr },
            { "about-query", "err about:srcdoc?secret-m boom", "secret-m", "about:srcdoc", "secret-m", nullptr, nullptr },
            { "javascript-alert", "err javascript:alert(secret-n) boom", "secret-n", "javascript:", "alert(", nullptr, nullptr },
            { "email-user-at-host", "err user@mail-o.example boom", "mail-o.example", "user@mail-o.example", nullptr, nullptr, nullptr },
            { "file-url", "err file:///home/user/private/tax-return.pdf boom", "tax-return.pdf", "file:", "tax-return.pdf", nullptr, nullptr },
            { "data-url", "err data:text/html,<h1>secret-data</h1> boom", "secret-data", "data:", "secret-data", nullptr, nullptr },
            { "blob-url", "err blob:https://example.com/uuid-1234 boom", "uuid-1234", "blob:", "uuid-1234", nullptr, nullptr },
            { "compound-key-values", "url=https://a.example/x?k=1,host=192.168.1.50:8443", "192.168.1.50", "url=https://a.example,host=192.168.1.50:8443", "k=1", nullptr, nullptr },
            // Round 3: embedded URLs inside tokens, percent-encoded, IDN, mixed-case, scheme-less credentials, glued labels.
            { "json-embedded-url", R"({"url":"https://json-a.example/p?q=1"})", "json-a.example", R"({"url":"https://json-a.example"})", "q=1", "/p", nullptr },
            { "css-quoted-url", "url('https://css-a.example/bg.png?u=1')", "css-a.example", "url('https://css-a.example')", "bg.png", "u=1", "u=1" },
            { "css-unquoted-url", "url(https://css-b.example/bg.png?u=2)", "css-b.example", "url(https://css-b.example)", "bg.png", "u=2", "u=2" },
            { "paren-from-url", "(from:https://paren-a.example/p?q=1)", "paren-a.example", "(from:https://paren-a.example)", "q=1", "/p?", "/p?" },
            { "colon-prefixed-url", "url:https://colon-a.example/p?q=1", "colon-a.example", "url:https://colon-a.example", "q=1", "/p", "/p" },
            { "json-two-urls", R"({"a":"https://one.example/p?q=1","b":"https://two.example/r?s=2"})", "one.example", R"({"a":"https://one.example","b":"https://two.example"})", "q=1", "two.example", "s=2" },
            { "json-proto-relative", R"({"src":"//cdn-j.example/a.js?k=1"})", "cdn-j.example", R"({"src":"//cdn-j.example"})", "a.js", "k=1", "k=1" },
            { "json-javascript-url", R"raw({"href":"javascript:alert(secret-js)"})raw", "secret-js", R"({"href":"javascript:"})", "alert(", nullptr, "secret-js" },
            { "pct-encoded-https", "https%3A%2F%2Fpct-a.example%2Fp%3Fq%3Dsecret", "pct-a.example", "https://pct-a.example", "secret", "secret", "%2Fp" },
            { "pct-encoded-next-key", "next=https%3A%2F%2Fpct-a.example%2Fp%3Fq%3Dsecret", "pct-a.example", "next=https://pct-a.example", "secret", "secret", "%2Fp" },
            { "pct-encoded-proto-rel", "redirect=%2F%2Fcdn-p.example%2Fa%3Fb%3Dsecret", "cdn-p.example", "redirect=//cdn-p.example", "secret", "secret", "%2Fa" },
            { "idn-latin-path-query", "bücher-a.example/path?q=idn1", "bücher-a.example", "bücher-a.example", "idn1", "idn1", "/path" },
            { "idn-cyrillic-path-query", "секрет.рф/путь?q=idn3", "секрет.рф", "секрет.рф", "idn3", "idn3", "путь" },
            { "mixed-case-bank-com", "Bank.COM/login?u=me", "Bank.COM", "Bank.COM", "u=me", "u=me", "/login" },
            { "mixed-case-host", "Mixed.Case-Host.Example/p?q=mc", "Mixed.Case-Host.Example", "Mixed.Case-Host.Example", "q=mc", "q=mc", "/p" },
            { "schemeless-user-pw-host", "user:pw@cred-a.example:8080/p", "cred-a.example", "cred-a.example:8080", "pw", "pw", "/p" },
            { "glued-host-label", "host:colon-b.example", "colon-b.example", "host:colon-b.example", nullptr, nullptr, nullptr },
            { "glued-addr-ipv4", "addr:10.9.8.7", "10.9.8.7", "addr:10.9.8.7", nullptr, nullptr, nullptr },
            { "json-glued-host-and-ip", R"({"host":"colon-b.example","ip":"10.9.8.7"})", "colon-b.example", R"({"host":"colon-b.example","ip":"10.9.8.7"})", nullptr, "10.9.8.7", nullptr },
            // Round 4: single-slash/backslash special schemes, JSON-escaped slashes/colons, depth-cap fail-safe,
            // double percent-encoding, host + percent-encoded path, and numeric IPv4 forms.
            { "single-slash-https", "https:/one-slash.example/p?q=1", "one-slash.example", "https://one-slash.example", "q=1", "/p?", "/p?" },
            { "single-slash-http-port", "http:/one-slash-http.example:8080/p?q=1", "one-slash-http.example", "http://one-slash-http.example:8080", "q=1", "/p?", "/p?" },
            { "single-slash-ws", "ws:/one-slash-ws.example/ch?k=1", "one-slash-ws.example", "ws://one-slash-ws.example", "k=1", "/ch", "/ch" },
            { "single-slash-wss", "wss:/one-slash-wss.example/ch?k=1", "one-slash-wss.example", "wss://one-slash-wss.example", "k=1", "/ch", "/ch" },
            { "single-slash-ftp", "ftp:/one-slash-ftp.example/pub?k=1", "one-slash-ftp.example", "ftp://one-slash-ftp.example", "k=1", "/pub", "/pub" },
            { "backslash-double-https", R"(https:\\back-a.example\p?q=1)", "back-a.example", "https://back-a.example", "q=1", R"(\p)", R"(\p)" },
            { "backslash-single-https", R"(https:\back-b.example\p?q=1)", "back-b.example", "https://back-b.example", "q=1", R"(\p)", R"(\p)" },
            { "single-slash-json", R"({"url":"https:/one-slash-json.example/p?q=1"})", "one-slash-json.example", R"({"url":"https://one-slash-json.example"})", "q=1", "/p?", "/p?" },
            { "file-backslash-url", R"(file:\home\chi\private\tax-return.pdf)", "tax-return.pdf", "file:", "tax-return.pdf", "home", "home" },
            { "json-escaped-slashes", R"({"url":"https:\/\/slash-esc.example\/p?q=1"})", "slash-esc.example", R"({"url":"https://slash-esc.example"})", "q=1", "/p?", "/p?" },
            { "json-u002f-url", R"("https:\u002f\u002fu-esc.example\u002fp?q=1")", "u-esc.example", R"("https://u-esc.example")", "q=1", "/p?", "/p?" },
            { "json-u003a-u002f-url", R"(https\u003a\u002f\u002fu-esc2.example\u002fp?q=1)", "u-esc2.example", "https://u-esc2.example", "q=1", "/p?", "/p?" },
            { "json-escaped-proto-rel", R"({"src":"\/\/cdn-esc.example\/a.js?k=1"})", "cdn-esc.example", R"({"src":"//cdn-esc.example"})", "k=1", "a.js", "a.js" },
            { "deep-colon-host", "a:b:c:d:e:f:deep-b.example/p?q=1", "deep-b.example", "a:b:c:d:e:f:deep-b.example", "q=1", "/p?", "/p?" },
            { "deep-json-host", R"({"a":{"b":{"c":{"d":{"e":"deep-c.example/p?q=1"}}}}})", "deep-c.example", R"({"a":{"b":{"c":{"d":{"e":"deep-c.example"}}}}})", "q=1", "/p?", "/p?" },
            { "deep-equals-host", "x=y=z=w=v=deep-d.example/p?q=1", "deep-d.example", "x=y=z=w=v=deep-d.example", "q=1", "/p?", "/p?" },
            { "double-pct-https", "https%253A%252F%252Fdbl-a.example%252Fp%253Fq%253Dsecret", "dbl-a.example", "https://dbl-a.example", "secret", "secret", "%252Fp" },
            { "double-pct-proto-rel", "redirect=%252F%252Fcdn-dbl.example%252Fa%253Fb%253Dsecret", "cdn-dbl.example", "redirect=//cdn-dbl.example", "secret", "secret", "%252Fa" },
            { "host-pct-encoded-path", "pct-c.example%2Fp%3Fq%3D1", "pct-c.example", "pct-c.example", "%2Fp", "%3Fq", "%3Fq" },
            { "ipv4-hex-url", "http://0x7f000001/p?q=secret-hex", "0x7f000001", "http://127.0.0.1", "secret-hex", "127.0.0.1", "/p?" },
            { "ipv4-hex-port-tail", "0x7f000001:8080/p?q=secret-hex2", "0x7f000001", "0x7f000001:8080", "secret-hex2", nullptr, "/p?" },
            { "ipv4-octal-tail", "0177.0.0.1/p?q=secret-oct", "0177.0.0.1", "0177.0.0.1", "secret-oct", nullptr, "/p?" },
            { "ipv4-octal-bare", "0177.0.0.1", "0177.0.0.1", "0177.0.0.1", nullptr, nullptr, nullptr },
            { "ipv4-hex-quad-bare", "0x7f.0.0.1", "0x7f.0.0.1", "0x7f.0.0.1", nullptr, nullptr, nullptr },
            { "ipv4-proto-rel-hex", "//0x7f000001/p?q=secret-prhex", "0x7f000001", "//0x7f000001", "secret-prhex", nullptr, "/p?" },
            { "ipv4-hex-labeled", "host:0x7f000001", "0x7f000001", "host:0x7f000001", nullptr, nullptr, nullptr },
        };

        for (auto const& tc : kCases) {
            QString const input = QString::fromUtf8(tc.input);
            QString const stage1 = sanitizeUrlsInLine(input);
            QString const privDirect = redactUrlsInLine(input);
            QString const privTwoStage = redactUrlsInLine(stage1);
            QString const forbid = QString::fromUtf8(tc.privateForbidden);
            QString const forbid2 = tc.privateForbidden2 ? QString::fromUtf8(tc.privateForbidden2) : QString();

            bool const privOk = !privDirect.contains(forbid)
                && !privTwoStage.contains(forbid)
                && (forbid2.isEmpty() || (!privDirect.contains(forbid2) && !privTwoStage.contains(forbid2)))
                && privDirect.contains(QStringLiteral("[private]"))
                && privTwoStage.contains(QStringLiteral("[private]"));
            bool const normOk = stage1.contains(QString::fromUtf8(tc.normalMustContain))
                && (!tc.normalForbidden || !stage1.contains(QString::fromUtf8(tc.normalForbidden)))
                && (!tc.normalForbidden2 || !stage1.contains(QString::fromUtf8(tc.normalForbidden2)));

            // Also run through real two-stage recordStderrLine -> CrashLogStore(hideSite=true).
            resetForTesting();
            QString const trig = QStringLiteral("UNEXPECTED ERROR: ") + input;
            recordStderrLine(trig, t0);
            QStringList const captured = recentCrashLinesForPid(0, t0 + 10);
            auto* s = Ravel::CrashLogStore::instance();
            s->resetForTesting();
            s->recordCrash(QStringLiteral("ProcessCrash"), QStringLiteral("https://secret-origin.example/a"), captured, /*hideSite=*/true, 1766270000000LL);
            QString const stored = s->entries().isEmpty() ? QString() : s->entries().first().engineOutput.join(QLatin1Char('\n'));
            bool const storeOk = !captured.isEmpty()
                && !stored.contains(forbid)
                && (forbid2.isEmpty() || !stored.contains(forbid2))
                && stored.contains(QStringLiteral("[private]"));

            check((QByteArray("redact-") + tc.name).constData(),
                privOk && normOk && storeOk,
                QStringLiteral("stage1='%1' privDirect='%2' priv2='%3' stored='%4'")
                    .arg(stage1, privDirect, privTwoStage, stored));
        }

        // Preserve legitimate C++/Rust backtrace paths, symbols, versions, and timestamps.
        static char const* const kPreserve[] = {
            "Libraries/LibWeb/Rust/src/css/computed_values.rs:5903:10:",
            "./Libraries/LibWeb/Review/Fixture.cpp:144",
            "Fixture.cpp:144",
            "../../third_party/skia/src/core/SkCanvas.cpp:123:",
            "file.txt",
            "v1.2.3",
            "Node.js",
            "e.g.",
            "option.rs:1010:5",
            "Web::HTML::Document",
            "std::bad_alloc",
            "Web::Review::Fixture::explode()",
            "163228.262",
            "memcpy@GLIBC_2.14",
            "libc.so.6",
            "3.14",
            "1.2.3.4.5",
            "Qt.AlignHCenter",
            "Theme.textPrimary",
            "Qt6Core.so.6",
            "ld-linux-x86-64.so.2",
            "mode:dark",
            "ratio:16:9",
            "time:12:30:45",
            "glDrawArrays(mode=4,0,6)",
            "AK/Vector.h:123",
            "0xdeadbeef",
            "1766270000",
            "http:",
            R"(a\/b)",
            "0.5/1.0",
            "1.25/2.0",
            "59.9/60",
            "0.75/1",
            "1.5:30",
            "1.2.3/4",
            "255.255/16",
            "0x7f000000/0x1000",
        };
        for (char const* token : kPreserve) {
            QString const s = QString::fromUtf8(token);
            QString const norm = sanitizeUrlsInLine(s);
            QString const priv = redactUrlsInLine(s);
            check((QByteArray("preserve-") + token).constData(),
                norm == s && priv == s,
                QStringLiteral("norm='%1' priv='%2'").arg(norm, priv));
        }

        // Pathological 1024-colon line stays preserved and completes quickly.
        QStringList colonParts;
        colonParts.reserve(1025);
        for (int i = 0; i < 1025; ++i)
            colonParts.append(QStringLiteral("a"));
        QString const manyColons = colonParts.join(QLatin1Char(':'));
        check("preserve-1024-colons",
            sanitizeUrlsInLine(manyColons) == manyColons && redactUrlsInLine(manyColons) == manyColons);

        // Long chained label:rhs line (1000+ chars) is peeled linearly and still redacted.
        QString const labelChain = QStringLiteral("a:").repeated(500);
        QString const chainLine = labelChain + QStringLiteral("x.example/p?q=1");
        check("redact-long-label-chain",
            sanitizeUrlsInLine(chainLine) == (labelChain + QStringLiteral("x.example"))
                && redactUrlsInLine(chainLine) == (labelChain + QStringLiteral("[private]")));

        // Also check protocol-relative sanitizeUrlForReport helper.
        check("origin-proto-relative-drops-path-query",
            sanitizeUrlForReport(QStringLiteral("//cdn-k.example.com/x.js?y=k#z"))
                == QStringLiteral("//cdn-k.example.com"));
    }

    // 7. RAV-148: Local CrashLogStore persistence, privacy redaction, caps, corrupt recovery,
    // symlink refusal, backup pruning, async flush, and per-Space agent filtering.
    {
        QTemporaryDir tempDir;
        check("crash-log-tempdir", tempDir.isValid());
        QString const logFile = tempDir.filePath(QStringLiteral("ravel/crash-log.json"));

        auto* store = Ravel::CrashLogStore::instance();
        store->resetForTesting();
        store->setLogPathForTesting(logFile);
        store->setPersistenceEnabled(true);

        // Normal crash: origin-only site, sanitized URLs in engine output, survives reload.
        QString const normalId = store->recordCrash(
            QStringLiteral("ProcessCrash"),
            QStringLiteral("https://user:pass@example.com/private/path?secret=1#frag"),
            { QStringLiteral("VERIFICATION FAILED: boom at Foo.cpp:10"),
              QStringLiteral("Loaded https://cdn.example.com/asset/123?tok=abc") },
            /*hideSite=*/false,
            1766270000000LL,
            QStringLiteral("ws-shared"));
        // Sandboxed crash: blank site, URLs redacted inside engine output.
        store->recordCrash(
            QStringLiteral("ProcessCrash"),
            QStringLiteral("https://sandbox-bank.example/account/42?key=9"),
            { QStringLiteral("UNEXPECTED ERROR: sb at Bar.cpp:20"),
              QStringLiteral("Loaded https://sandbox-bank.example/account/42?key=9") },
            /*hideSite=*/true,
            1766270001000LL,
            QStringLiteral("ws-sandbox"),
            /*essentialTab=*/false,
            /*sandboxedSession=*/true);
        // Essential crash: blank site, URLs redacted inside engine output, workspaceId dropped.
        store->recordCrash(
            QStringLiteral("ExceededMemoryLimit"),
            QStringLiteral("https://mail.example.com/inbox/thread/99?auth=1"),
            { QStringLiteral("fatal error: oom on https://mail.example.com/inbox") },
            /*hideSite=*/true,
            1766270002000LL,
            QStringLiteral("ws-shared"),
            /*essentialTab=*/true,
            /*sandboxedSession=*/false);
        store->flush();

        QFileInfo const logInfo(logFile);
        bool const perms0600 = logInfo.exists()
            && ((logInfo.permissions() & (QFileDevice::ReadGroup | QFileDevice::WriteGroup
                | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0);
        check("crash-log-file-written-0600", perms0600);

        // Reload from disk to verify persistence.
        store->resetForTesting();
        store->setLogPathForTesting(logFile);
        store->setPersistenceEnabled(true);
        bool const loadedOk = store->load();
        check("crash-log-reloads-from-disk",
            loadedOk && store->count() == 3 && !store->lastLoadRecoveredCorrupt()
                && store->entries()[0].essentialTab
                && store->entries()[0].workspaceId.isEmpty()
                && !store->entries()[1].sandboxedSession && store->entries()[1].site.isEmpty()
                && store->entries()[1].workspaceId.isEmpty()
                && store->entries()[2].workspaceId == QStringLiteral("ws-shared"));

        QJsonArray const agentArr = store->toAgentJsonArray(50, [](Ravel::CrashLogEntry const&) { return true; });
        QByteArray const agentRaw = QJsonDocument(agentArr).toJson(QJsonDocument::Compact);
        bool const newestFirstAndRedacted = agentArr.size() == 3
            && agentArr[0].toObject().value(QStringLiteral("reason")).toString() == QStringLiteral("ExceededMemoryLimit")
            && !agentArr[0].toObject().contains(QStringLiteral("site"))
            && !QJsonDocument(agentArr[0].toObject()).toJson(QJsonDocument::Compact).contains("mail.example.com")
            && !agentArr[1].toObject().contains(QStringLiteral("site"))
            && !QJsonDocument(agentArr[1].toObject()).toJson(QJsonDocument::Compact).contains("sandbox-bank.example")
            && agentArr[2].toObject().value(QStringLiteral("site")).toString() == QStringLiteral("https://example.com")
            && !QJsonDocument(agentArr[2].toObject()).toJson(QJsonDocument::Compact).contains("private/path")
            && !QJsonDocument(agentArr[2].toObject()).toJson(QJsonDocument::Compact).contains("tok=abc")
            && !agentRaw.contains("workspace_id")
            && !agentRaw.contains("ws-shared")
            && !agentRaw.contains("ws-sandbox");
        check("crash-log-redacts-private-essential-and-origin-only", newestFirstAndRedacted,
            QString::fromUtf8(agentRaw));

        // Hidden-Space agent output contains ONLY time, versions, and generic reason (no site, no engine_output).
        QJsonArray const hiddenArr = store->toAgentJsonArray(50, [](Ravel::CrashLogEntry const&) { return false; });
        bool const hiddenClean = hiddenArr.size() == 3
            && !hiddenArr[2].toObject().contains(QStringLiteral("site"))
            && !hiddenArr[2].toObject().contains(QStringLiteral("engine_output"))
            && hiddenArr[2].toObject().value(QStringLiteral("reason")).toString() == QStringLiteral("ProcessCrash")
            && hiddenArr[0].toObject().value(QStringLiteral("reason")).toString() == QStringLiteral("ExceededMemoryLimit")
            && !QJsonDocument(hiddenArr).toJson(QJsonDocument::Compact).contains("example.com")
            && !QJsonDocument(hiddenArr).toJson(QJsonDocument::Compact).contains("boom");
        check("crash-log-hidden-space-omits-site-and-output", hiddenClean);

        // Plain-text formatting matches Copy details conventions and omits URL for Essential/Sandboxed.
        QString const plain = store->formatAllAsPlainText();
        check("crash-log-plain-text-format",
            plain.contains(QStringLiteral("Ravel: 0.1.0-nightly.8 (Dec 20, 2026) (rev bf57e6b)"))
                && plain.contains(QStringLiteral("Engine: Ladybird 2026-12-20 (ab7e603)"))
                && plain.contains(QStringLiteral("URL: https://example.com\n"))
                && !plain.contains(QStringLiteral("sandbox-bank.example"))
                && !plain.contains(QStringLiteral("mail.example.com"))
                && plain.contains(QStringLiteral("[private]")));

        // In-place update does not duplicate entries.
        bool const updated = store->updateCrashDetails(
            normalId,
            QStringLiteral("RejectedIPC"),
            { QStringLiteral("VERIFICATION FAILED: late-line at Baz.cpp:33") },
            /*hideSite=*/false);
        check("crash-log-update-in-place",
            updated && store->count() == 3
                && store->entries()[2].reason == QStringLiteral("RejectedIPC")
                && store->entries()[2].engineOutput.first().contains(QStringLiteral("late-line")));

        // 50-record cap keeps newest 50 and drops oldest 15 (coalesced off GUI thread).
        store->clear();
        for (int i = 0; i < 65; ++i) {
            store->recordCrash(
                QStringLiteral("ProcessCrash"),
                QStringLiteral("https://site-%1.example/page").arg(i),
                { QStringLiteral("VERIFICATION FAILED: crash-%1").arg(i) },
                /*hideSite=*/false,
                1766271000000LL + i * 1000LL);
        }
        store->flush();
        check("crash-log-50-record-cap",
            store->count() == Ravel::CrashLogStore::kMaxRecords
                && store->entries().first().site == QStringLiteral("https://site-64.example")
                && store->entries().last().site == QStringLiteral("https://site-15.example"));

        // ~256 KiB cap trims oldest records so serialized file never exceeds 256 KiB.
        store->clear();
        QStringList bigLines;
        for (int l = 0; l < 24; ++l)
            bigLines.append(QStringLiteral("VERIFICATION FAILED: ") + QString(950, QLatin1Char('X')));
        for (int i = 0; i < 30; ++i) {
            store->recordCrash(
                QStringLiteral("ProcessCrash"),
                QStringLiteral("https://big-%1.example/").arg(i),
                bigLines,
                /*hideSite=*/false,
                1766272000000LL + i * 1000LL);
        }
        store->flush();
        QFileInfo const bigInfo(logFile);
        check("crash-log-256kb-cap",
            bigInfo.exists()
                && bigInfo.size() <= Ravel::CrashLogStore::kMaxFileBytes
                && store->count() > 0 && store->count() < 30,
            QStringLiteral("size=%1 count=%2").arg(bigInfo.size()).arg(store->count()));

        // Clear empties memory and disk.
        bool const cleared = store->clear();
        store->resetForTesting();
        store->setLogPathForTesting(logFile);
        store->setPersistenceEnabled(true);
        bool const reloadedEmpty = store->load() && store->count() == 0;
        check("crash-log-clear-empties-disk", cleared && reloadedEmpty);

        // Post-startup symlink planted at logFile is refused; victim content & mode stay untouched.
        QString const victimPath = tempDir.filePath(QStringLiteral("victim.txt"));
        QFile victimFile(victimPath);
        if (victimFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            victimFile.write("KEEP-ME");
            victimFile.close();
        }
        ::chmod(QFile::encodeName(victimPath).constData(), S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
        QFile::remove(logFile);
        bool const linked = (::symlink(QFile::encodeName(victimPath).constData(), QFile::encodeName(logFile).constData()) == 0);
        store->recordCrash(QStringLiteral("ProcessCrash"), QStringLiteral("https://example.com/"), {}, /*hideSite=*/false, 1766273000000LL);
        store->flush();
        struct stat vst {};
        bool const victimStatOk = (::lstat(QFile::encodeName(victimPath).constData(), &vst) == 0);
        QByteArray victimAfter;
        if (victimFile.open(QIODevice::ReadOnly)) {
            victimAfter = victimFile.readAll();
            victimFile.close();
        }
        check("crash-log-refuses-post-startup-symlink",
            linked && !store->lastWriteSucceeded() && victimStatOk
                && victimAfter == QByteArrayLiteral("KEEP-ME")
                && ((vst.st_mode & 0777) == 0644));
        ::unlink(QFile::encodeName(logFile).constData());

        // Corrupt JSON is moved aside and store starts fresh.
        QFile corruptFile(logFile);
        if (corruptFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            corruptFile.write("{not valid json!!!");
            corruptFile.close();
        }
        bool const loadRet = store->load();
        QStringList const corruptBackups = QFileInfo(logFile).absoluteDir().entryList(
            QStringList { QStringLiteral("crash-log.json.corrupt-*") },
            QDir::Files);
        check("crash-log-corrupt-json-set-aside",
            !loadRet && store->lastLoadRecoveredCorrupt() && store->count() == 0
                && !corruptBackups.isEmpty() && !QFileInfo::exists(logFile));

        // A newer schema belongs to a newer Ravel. Even Clear must leave it intact.
        if (corruptFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            corruptFile.write("{\"version\":99,\"crashes\":[]}");
            corruptFile.close();
        }
        bool const wrongVerRet = store->load();
        check("crash-log-newer-version-preserved",
            !wrongVerRet && !store->lastLoadRecoveredCorrupt() && store->count() == 0
                && !store->clear() && corruptFile.open(QIODevice::ReadOnly)
                && corruptFile.readAll() == QByteArrayLiteral("{\"version\":99,\"crashes\":[]}"));
        corruptFile.close();

        // Quarantined .corrupt-* backups are pruned to at most kMaxCorruptBackups (3).
        for (int i = 0; i < 5; ++i) {
            if (corruptFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                corruptFile.write("{bad");
                corruptFile.close();
            }
            (void)store->load();
        }
        QStringList const prunedBackups = QFileInfo(logFile).absoluteDir().entryList(
            QStringList { QStringLiteral("crash-log.json.corrupt-*") },
            QDir::Files);
        check("crash-log-corrupt-backups-pruned",
            prunedBackups.size() <= Ravel::CrashLogStore::kMaxCorruptBackups,
            QStringLiteral("count=%1").arg(prunedBackups.size()));

        store->resetForTesting();
    }

    if (g_failures > 0) {
        std::cerr << g_failures << " crash diagnostics test(s) failed\n";
        return 1;
    }
    std::cout << "All crash diagnostics tests passed\n";
    return 0;
}
