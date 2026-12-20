#include "engine/CrashDiagnostics.h"

#include "config/HostEnvironment.h"

#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

namespace Ravel::CrashDiagnostics {

namespace {

constexpr size_t kMaxStoredLines = 64;
constexpr size_t kMaxLineBytes = 1024;
constexpr int kMaxOutputLines = 24;

struct StoredLine {
    qint64 timestampMs { 0 };
    qint64 pid { 0 };
    QString text;
};

struct State {
    std::mutex mutex;
    std::deque<StoredLine> lines;
    int continuationRemaining { 0 };
    qint64 continuationPid { 0 };
    qint64 continuationLastMs { 0 };
    QString ravelVersionLine;
    QString engineDate;
    QString engineRev;
};

// Intentionally immortal so a detached stderr-reader thread can never race with
// static destruction at process exit.
State& state()
{
    static State* s = new State();
    return *s;
}

std::atomic<bool> g_installed { false };

void writeAll(int fd, char const* data, size_t len)
{
    size_t offset = 0;
    while (offset < len) {
        ssize_t const n = ::write(fd, data + offset, len - offset);
        if (n > 0) {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
}

QString stripAnsi(QString const& s)
{
    static QRegularExpression const re(QStringLiteral("\x1b\\[[0-9;?]*[A-Za-z]"));
    QString out = s;
    out.remove(re);
    out.remove(QLatin1Char('\r'));
    return out;
}

QString sanitizeUrlsInLine(QString const& line)
{
    static QRegularExpression const urlRe(QStringLiteral("https?://[^\\s\\)\\]\\\"'<>]+"));
    QString out;
    out.reserve(line.size());
    qsizetype lastEnd = 0;
    auto it = urlRe.globalMatch(line);
    while (it.hasNext()) {
        auto const m = it.next();
        out.append(line.mid(lastEnd, m.capturedStart() - lastEnd));
        out.append(sanitizeUrlForReport(m.captured(0)));
        lastEnd = m.capturedEnd();
    }
    out.append(line.mid(lastEnd));
    return out;
}

bool isJsConsoleLine(QString const& line)
{
    return line.contains(QStringLiteral("(js log)"))
        || line.contains(QStringLiteral("(js warn)"))
        || line.contains(QStringLiteral("(js error)"))
        || line.contains(QStringLiteral("(js info)"))
        || line.contains(QStringLiteral("(js debug)"));
}

bool isNonCrashSubsystemLine(QString const& line)
{
    if (line.startsWith(QStringLiteral("ravel-shell:"))
        || line.startsWith(QStringLiteral("FIXME:"))
        || line.startsWith(QStringLiteral("Detected locale "))
        || line.startsWith(QStringLiteral("Qt depends on "))) {
        return true;
    }
    static QRegularExpression const helperLogRe(
        QStringLiteral("^\\d+\\.\\d+\\s+ladybird-(gpu|net|audio|media|video|image|camera|webrtc|probe|hub)\\(\\d+\\):"));
    if (helperLogRe.match(line).hasMatch()) {
        // Keep ladybird-hub's explicit WebContent crash banner.
        return !line.contains(QStringLiteral("WebContent process crashed"));
    }
    return false;
}

qint64 extractRendererPid(QString const& line)
{
    // Rust panic line: `thread '<unnamed>' (2276209) panicked at ...`
    static QRegularExpression const rustPanicPidRe(
        QStringLiteral("^thread\\s+'[^']*'\\s+\\((\\d+)\\)\\s+panicked at\\b"));
    if (auto const m = rustPanicPidRe.match(line); m.hasMatch())
        return m.captured(1).toLongLong();

    // Ladybird log prefix: `163228.262 ladybird-render(2266219): ...` or `WebContent(1234): ...`
    static QRegularExpression const renderPidRe(
        QStringLiteral("\\b(?:ladybird-render|WebContent)\\((\\d+)\\)"));
    if (auto const m = renderPidRe.match(line); m.hasMatch())
        return m.captured(1).toLongLong();

    return 0;
}

// Returns the continuation window length (> 0) if this line begins a crash/abort/panic block,
// or 0 if it is not a crash trigger line.
int crashTriggerContinuation(QString const& line)
{
    if (line.contains(QStringLiteral("VERIFICATION FAILED:"))
        || line.contains(QStringLiteral("ASSERTION FAILED:"))
        || line.contains(QStringLiteral("panicked at "))) {
        return 20;
    }
    if (line.contains(QStringLiteral("stack backtrace:")))
        return 24;
    if (line.contains(QStringLiteral("WebContent process crashed")))
        return 2;
    if (line.contains(QStringLiteral("Runtime error:"))
        || line.contains(QStringLiteral("FATAL:"))
        || line.contains(QStringLiteral("Fatal error:"))
        || line.contains(QStringLiteral("CRASH:"))
        || line.contains(QStringLiteral("Segmentation fault"))
        || line.contains(QStringLiteral("Illegal instruction"))
        || line.contains(QStringLiteral("Bus error"))
        || line.contains(QStringLiteral("Floating point exception"))
        || line.contains(QStringLiteral("SIGABRT"))
        || line.contains(QStringLiteral("SIGSEGV"))
        || line.contains(QStringLiteral("SIGBUS"))
        || line.contains(QStringLiteral("SIGILL"))
        || line.contains(QStringLiteral("SIGFPE"))
        || line.contains(QStringLiteral("SIGSYS"))) {
        return 8;
    }
    return 0;
}

} // namespace

qint64 nowMonotonicMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void setBuildInfo(QString const& ravelVersionLine, QString const& engineDate, QString const& engineRev)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.ravelVersionLine = ravelVersionLine.trimmed();
    st.engineDate = engineDate.trimmed();
    st.engineRev = engineRev.trimmed();
}

QString sanitizeUrlForReport(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl const parsed(trimmed);
    if (!parsed.isValid() || parsed.scheme().isEmpty()) {
        // Strip query/fragment best-effort for non-standard strings.
        qsizetype const cut = trimmed.indexOf(QRegularExpression(QStringLiteral("[?#]")));
        return cut >= 0 ? trimmed.left(cut) : trimmed;
    }
    QString const scheme = parsed.scheme().toLower();
    if (scheme == QStringLiteral("data"))
        return QStringLiteral("data:...");
    if (scheme == QStringLiteral("blob"))
        return QStringLiteral("blob:...");
    if (scheme == QStringLiteral("about"))
        return QStringLiteral("about:") + parsed.path();
    QUrl clean = parsed;
    clean.setUserInfo(QString());
    clean.setQuery(QString());
    clean.setFragment(QString());
    return clean.toString(QUrl::FullyEncoded);
}

void recordStderrLine(QString const& rawLine, qint64 monotonicMs)
{
    QString const cleaned = stripAnsi(rawLine);
    QString const trimmed = cleaned.trimmed();
    if (trimmed.isEmpty())
        return;

    qint64 const now = monotonicMs >= 0 ? monotonicMs : nowMonotonicMs();
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);

    if (isJsConsoleLine(cleaned)) {
        st.continuationRemaining = 0;
        return;
    }

    int const triggerCont = crashTriggerContinuation(cleaned);
    qint64 const linePid = extractRendererPid(cleaned);

    bool keep = false;
    qint64 taggedPid = linePid;

    if (triggerCont > 0) {
        keep = true;
        st.continuationRemaining = triggerCont;
        st.continuationPid = linePid;
        st.continuationLastMs = now;
    } else if (st.continuationRemaining > 0 && (now - st.continuationLastMs) <= 2500) {
        if (isNonCrashSubsystemLine(cleaned)) {
            st.continuationRemaining = 0;
        } else {
            keep = true;
            if (taggedPid == 0)
                taggedPid = st.continuationPid;
            --st.continuationRemaining;
            st.continuationLastMs = now;
        }
    } else {
        st.continuationRemaining = 0;
    }

    if (!keep)
        return;

    QString const sanitized = sanitizeUrlsInLine(cleaned.left(static_cast<qsizetype>(kMaxLineBytes)));
    if (st.lines.size() >= kMaxStoredLines)
        st.lines.pop_front();
    st.lines.push_back(StoredLine { now, taggedPid, sanitized });
}

QStringList recentCrashLinesForPid(qint64 rendererPid, qint64 crashTimestampMs, int windowMs)
{
    qint64 const refMs = crashTimestampMs >= 0 ? crashTimestampMs : nowMonotonicMs();
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);

    QStringList matched;
    for (auto const& entry : st.lines) {
        qint64 const delta = refMs - entry.timestampMs;
        // Include lines from up to `windowMs` before the crash through a short grace window after
        // (stderr lines from the dying renderer/hub can finish arriving right after IPC disconnect).
        if (delta > windowMs || delta < -5000)
            continue;
        if (rendererPid > 0 && entry.pid > 0 && entry.pid != rendererPid)
            continue;
        matched.append(entry.text);
    }

    if (matched.size() > kMaxOutputLines)
        matched = matched.mid(matched.size() - kMaxOutputLines);
    return matched;
}

QString formatCrashDetails(
    QString const& reason,
    QString const& failedUrl,
    qint64 rendererPid,
    qint64 crashTimestampMs,
    bool sandboxedSession)
{
    QString ravelLine;
    QString engineDate;
    QString engineRev;
    {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        ravelLine = st.ravelVersionLine;
        engineDate = st.engineDate;
        engineRev = st.engineRev;
    }

    QStringList out;
    out.append(QStringLiteral("Ravel: %1").arg(ravelLine.isEmpty() ? QStringLiteral("unknown") : ravelLine));

    QString engineText = QStringLiteral("Ladybird");
    if (!engineDate.isEmpty())
        engineText += QStringLiteral(" %1").arg(engineDate);
    if (!engineRev.isEmpty())
        engineText += QStringLiteral(" (%1)").arg(engineRev);
    out.append(QStringLiteral("Engine: %1").arg(engineText));

    out.append(QStringLiteral("Reason: %1").arg(reason.isEmpty() ? QStringLiteral("ProcessCrash") : reason));

    QString const cleanUrl = sanitizeUrlForReport(failedUrl);
    if (!cleanUrl.isEmpty())
        out.append(QStringLiteral("URL: %1").arg(cleanUrl));
    if (sandboxedSession)
        out.append(QStringLiteral("Session: sandboxed"));
    if (rendererPid > 0)
        out.append(QStringLiteral("Renderer PID: %1").arg(rendererPid));

    QStringList const engineLines = recentCrashLinesForPid(rendererPid, crashTimestampMs);
    if (engineLines.isEmpty()) {
        out.append(QStringLiteral("Engine output: (none captured)"));
    } else {
        out.append(QStringLiteral("Engine output:"));
        for (QString const& line : engineLines)
            out.append(line);
    }

    return out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void installStderrCapture()
{
    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true))
        return;

    int pipeFds[2] = { -1, -1 };
    if (::pipe2(pipeFds, O_CLOEXEC) != 0) {
        g_installed.store(false);
        return;
    }

    int const origStderr = ::fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
    if (origStderr < 0) {
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        g_installed.store(false);
        return;
    }

    // Clear O_CLOEXEC on fd 2 via dup2 so Ladybird helper processes inherit the pipe write end.
    if (::dup2(pipeFds[1], STDERR_FILENO) < 0) {
        ::close(origStderr);
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        g_installed.store(false);
        return;
    }
    ::close(pipeFds[1]);
    HostEnvironment::rememberOriginalStderrFd(origStderr);

    int const readFd = pipeFds[0];
    std::thread([readFd, origStderr]() {
        char buf[4096];
        std::string pending;
        pending.reserve(512);
        for (;;) {
            ssize_t const n = ::read(readFd, buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (n == 0)
                break;

            writeAll(origStderr, buf, static_cast<size_t>(n));

            for (ssize_t i = 0; i < n; ++i) {
                char const ch = buf[i];
                if (ch == '\n') {
                    if (!pending.empty()) {
                        recordStderrLine(QString::fromUtf8(pending.data(), static_cast<qsizetype>(pending.size())));
                        pending.clear();
                    }
                } else {
                    if (pending.size() < kMaxLineBytes)
                        pending.push_back(ch);
                }
            }
        }
        if (!pending.empty())
            recordStderrLine(QString::fromUtf8(pending.data(), static_cast<qsizetype>(pending.size())));
        ::close(readFd);
        ::close(origStderr);
    }).detach();
}

void resetForTesting()
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.lines.clear();
    st.continuationRemaining = 0;
    st.continuationPid = 0;
    st.continuationLastMs = 0;
}

} // namespace Ravel::CrashDiagnostics
