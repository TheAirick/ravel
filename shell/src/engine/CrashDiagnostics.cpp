#include "engine/CrashDiagnostics.h"

#include "config/HostEnvironment.h"

#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/syscall.h>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <unordered_map>

namespace Ravel::CrashDiagnostics {

namespace {

constexpr size_t kMaxTrackedPids = 16;
constexpr size_t kMaxLinesPerBucket = 32;
constexpr size_t kMaxLineBytes = 1024;
constexpr int kMaxOutputLines = 24;
// Retention covers the 15 s lookback window + 5 s grace window with margin,
// then expires automatically (on record, read, and idle poll).
constexpr qint64 kRetentionMs = 30000;
constexpr qint64 kClaimLookbackMs = 5000;
constexpr qint64 kClaimLookaheadMs = 1500;
constexpr qint64 kPurgeWindowMs = 5000;

struct StoredLine {
    qint64 timestampMs { 0 };
    QString text;
};

struct PidBucket {
    std::deque<StoredLine> lines;
    qint64 lastActivityMs { 0 };
    int activeCrashedViews { 0 };
};

struct State {
    std::mutex mutex;
    std::unordered_map<qint64, PidBucket> perPid;
    std::deque<StoredLine> untagged;
    int continuationRemaining { 0 };
    qint64 continuationPid { 0 };
    qint64 continuationLastMs { 0 };
    QString ravelVersionLine;
    QString ravelBuildRev;
    QString engineDate;
    QString engineRev;
};

// Intentionally immortal, like every `static auto const& x = *new ...` in this file: the detached
// stderr-reader thread is still running when exit() destroys static objects. (They can't simply be
// protected by stopRecordingAtExit(): statics first used after it was registered are destroyed
// before it runs.)
State& state()
{
    static State* s = new State();
    return *s;
}

std::atomic<bool> g_installed { false };
std::atomic<int> g_pipeReadFd { -1 };
std::atomic<int> g_origStderrFd { -1 };
std::atomic<int> g_readerInFlight { 0 };
std::atomic<long> g_readerTid { 0 };
std::atomic<bool> g_recordingStopped { false };
std::timed_mutex g_recording; // held by the reader thread while it looks at a line
static_assert(std::is_trivially_destructible_v<std::timed_mutex>); // the reader outlives exit()

long currentTid() noexcept
{
#ifdef SYS_gettid
    return static_cast<long>(::syscall(SYS_gettid));
#else
    return static_cast<long>(::getpid());
#endif
}

void writeAll(int fd, char const* data, size_t len) noexcept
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

// Async-signal-safe drain for fatal signals on ravel-shell itself (SIGABRT, SIGSEGV,
// SIGILL, SIGBUS, SIGFPE). Ensures qFatal / std::terminate / glibc assert / VERIFY
// written to fd 2 right before abort() reach the original stderr before the kernel
// terminates the process.
void fatalSignalDrainHandler(int sig) noexcept
{
    int const rfd = g_pipeReadFd.load(std::memory_order_relaxed);
    int const outFd = g_origStderrFd.load(std::memory_order_relaxed);
    if (rfd >= 0 && outFd >= 0) {
        // If the reader thread just pulled bytes out of the pipe and is in the middle
        // of writing them to outFd, give it a brief chance to finish (unless this
        // signal fired on the reader thread itself).
        if (currentTid() != g_readerTid.load(std::memory_order_relaxed)) {
            for (int waitIter = 0; waitIter < 20 && g_readerInFlight.load(std::memory_order_acquire) != 0; ++waitIter)
                (void)::poll(nullptr, 0, 1);
        }
        char buf[1024];
        for (int iter = 0; iter < 64; ++iter) {
            ssize_t const n = ::read(rfd, buf, sizeof(buf));
            if (n > 0) {
                writeAll(outFd, buf, static_cast<size_t>(n));
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            break; // EAGAIN / EWOULDBLOCK / EOF
        }
    }
    ::raise(sig);
}

// The reader thread's only way into the code that uses Qt.
void recordFromReader(std::string const& line)
{
    std::lock_guard<std::timed_mutex> lock(g_recording);
    if (!g_recordingStopped.load())
        recordStderrLine(QString::fromUtf8(line.data(), static_cast<qsizetype>(line.size())));
}

// RAV-205: runs in exit(), before Qt's own static objects go away. The reader can't be joined
// (helper processes may keep the pipe open), so it stays, but from here on it only copies bytes to
// the original stderr. Waits for the line it is looking at, normally well under a millisecond.
void stopRecordingAtExit()
{
    g_recordingStopped.store(true);
    if (g_recording.try_lock_for(std::chrono::seconds(1)))
        g_recording.unlock();
}

void installFatalSignalDrainHandlers()
{
    static constexpr int kFatalSignals[] = { SIGABRT, SIGSEGV, SIGILL, SIGBUS, SIGFPE };
    for (int sig : kFatalSignals) {
        struct sigaction prev {};
        if (::sigaction(sig, nullptr, &prev) != 0)
            continue;
        // Respect ignored or already-installed custom handlers.
        if (prev.sa_handler != SIG_DFL)
            continue;
        struct sigaction sa {};
        sa.sa_handler = fatalSignalDrainHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESETHAND | SA_NODEFER;
        (void)::sigaction(sig, &sa, nullptr);
    }
}

QString stripAnsi(QString const& s)
{
    static auto const& re = *new QRegularExpression(QStringLiteral("\x1b\\[[0-9;?]*[A-Za-z]"));
    QString out = s;
    out.remove(re);
    out.remove(QLatin1Char('\r'));
    return out;
}

bool isKnownUriScheme(QString const& lowerScheme)
{
    static auto const& kSchemes = *new QStringList {
        QStringLiteral("http"),
        QStringLiteral("https"),
        QStringLiteral("ws"),
        QStringLiteral("wss"),
        QStringLiteral("ftp"),
        QStringLiteral("file"),
        QStringLiteral("data"),
        QStringLiteral("blob"),
        QStringLiteral("about"),
        QStringLiteral("javascript"),
        QStringLiteral("vbscript"),
        QStringLiteral("mailto"),
        QStringLiteral("tel"),
        QStringLiteral("urn"),
        QStringLiteral("view-source"),
        QStringLiteral("chrome"),
        QStringLiteral("ravel"),
        QStringLiteral("magnet"),
        QStringLiteral("geo"),
        QStringLiteral("sms"),
        QStringLiteral("irc"),
        QStringLiteral("ssh"),
        QStringLiteral("sftp"),
    };
    return kSchemes.contains(lowerScheme);
}

bool isExcludedFileExtension(QString const& lowerExt)
{
    static auto const& kExts = *new QStringList {
        QStringLiteral("cpp"), QStringLiteral("hpp"), QStringLiteral("hxx"),
        QStringLiteral("cxx"), QStringLiteral("hh"), QStringLiteral("cc"),
        QStringLiteral("rs"), QStringLiteral("py"), QStringLiteral("go"),
        QStringLiteral("rb"), QStringLiteral("sh"), QStringLiteral("so"),
        QStringLiteral("qml"), QStringLiteral("idl"), QStringLiteral("ipc"),
        QStringLiteral("wasm"), QStringLiteral("json"), QStringLiteral("toml"),
        QStringLiteral("yaml"), QStringLiteral("yml"), QStringLiteral("txt"),
        QStringLiteral("log"), QStringLiteral("md"), QStringLiteral("html"),
        QStringLiteral("htm"), QStringLiteral("xml"), QStringLiteral("css"),
        QStringLiteral("scss"), QStringLiteral("js"), QStringLiteral("mjs"),
        QStringLiteral("cjs"), QStringLiteral("ts"), QStringLiteral("tsx"),
        QStringLiteral("jsx"), QStringLiteral("svg"), QStringLiteral("png"),
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("webp"),
        QStringLiteral("gif"), QStringLiteral("pdf"), QStringLiteral("cmake"),
        QStringLiteral("nix"), QStringLiteral("inc"), QStringLiteral("inl"),
        QStringLiteral("def"), QStringLiteral("ttf"), QStringLiteral("otf"),
        QStringLiteral("woff"), QStringLiteral("woff2"), QStringLiteral("dll"),
        QStringLiteral("exe"), QStringLiteral("dylib"),
    };
    return kExts.contains(lowerExt);
}

bool isValidPortDigits(QString const& portStr)
{
    if (portStr.isEmpty() || portStr.size() > 5)
        return false;
    bool ok = false;
    int const port = portStr.toInt(&ok);
    return ok && port >= 1 && port <= 65535;
}

bool parseIpv4Component(QString const& part, quint64& outVal, bool& outIsHex)
{
    outVal = 0;
    outIsHex = false;
    if (part.isEmpty())
        return false;

    if (part.size() >= 3 && part.at(0) == QLatin1Char('0')
        && (part.at(1) == QLatin1Char('x') || part.at(1) == QLatin1Char('X'))) {
        QString const hex = part.mid(2);
        if (hex.isEmpty() || hex.size() > 8)
            return false;
        for (QChar ch : hex) {
            bool const ok = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
                || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
                || (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
            if (!ok)
                return false;
        }
        bool ok = false;
        outVal = hex.toULongLong(&ok, 16);
        outIsHex = true;
        return ok;
    }

    if (part.size() >= 2 && part.at(0) == QLatin1Char('0')) {
        if (part.size() > 12)
            return false;
        for (QChar ch : part) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('7'))
                return false;
        }
        bool ok = false;
        outVal = part.toULongLong(&ok, 8);
        return ok;
    }

    if (part.size() > 10)
        return false;
    for (QChar ch : part) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return false;
    }
    bool ok = false;
    outVal = part.toULongLong(&ok, 10);
    return ok;
}

bool isValidNumericIpv4(QString const& host, bool allowHex32)
{
    if (host.isEmpty() || host.size() > 32)
        return false;

    if (!host.contains(QLatin1Char('.'))) {
        if (!allowHex32)
            return false;
        quint64 val = 0;
        bool isHex = false;
        return parseIpv4Component(host, val, isHex)
            && isHex
            && val >= 0x01000000ULL
            && val <= 0xFFFFFFFFULL;
    }

    if (host.count(QLatin1Char('.')) != 3)
        return false;

    QStringList const parts = host.split(QLatin1Char('.'));
    if (parts.size() != 4)
        return false;
    for (int i = 0; i < 4; ++i) {
        quint64 val = 0;
        bool isHex = false;
        if (!parseIpv4Component(parts.at(i), val, isHex) || val > 255)
            return false;
    }
    return true;
}

bool isNetworkKeyName(QString const& lowerKey)
{
    static auto const& kKeys = *new QStringList {
        QStringLiteral("host"), QStringLiteral("addr"), QStringLiteral("address"),
        QStringLiteral("ip"), QStringLiteral("url"), QStringLiteral("uri"),
        QStringLiteral("src"), QStringLiteral("href"), QStringLiteral("origin"),
        QStringLiteral("peer"), QStringLiteral("server"), QStringLiteral("endpoint"),
        QStringLiteral("target"), QStringLiteral("remote"), QStringLiteral("connect"),
    };
    return kKeys.contains(lowerKey);
}

bool isLabelIdentChar(QChar c, bool first)
{
    bool const isAlpha = (c >= QLatin1Char('a') && c <= QLatin1Char('z'))
        || (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
        || c == QLatin1Char('_');
    if (first)
        return isAlpha;
    return isAlpha || (c >= QLatin1Char('0') && c <= QLatin1Char('9')) || c == QLatin1Char('-');
}

bool isValidIpv6AddressCore(QString const& addrWithOptionalZone, bool allowBareShort)
{
    if (addrWithOptionalZone.isEmpty() || addrWithOptionalZone.size() > 64)
        return false;
    QString addr = addrWithOptionalZone;
    qsizetype const pct = addr.indexOf(QLatin1Char('%'));
    if (pct >= 0) {
        if (pct + 1 >= addr.size())
            return false;
        addr = addr.left(pct);
    }
    if (addr.isEmpty() || addr.size() > 45)
        return false;
    int const colons = addr.count(QLatin1Char(':'));
    if (colons < 2)
        return false;
    if (!allowBareShort) {
        bool hasDigit = false;
        for (QChar ch : addr) {
            if (ch.isDigit()) {
                hasDigit = true;
                break;
            }
        }
        if (!hasDigit && colons < 3)
            return false;
    }
    QByteArray const utf8 = addr.toLatin1();
    if (utf8.isEmpty())
        return false;
    struct in6_addr addr6 {};
    return ::inet_pton(AF_INET6, utf8.constData(), &addr6) == 1;
}

bool isValidHostname(
    QString const& hostPart,
    bool hasTail = false,
    int* outLabelCount = nullptr,
    QString* outLowerTld = nullptr)
{
    if (outLabelCount)
        *outLabelCount = 0;
    if (outLowerTld)
        outLowerTld->clear();

    if (hostPart.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0) {
        if (outLabelCount)
            *outLabelCount = 1;
        return true;
    }
    if (hostPart.isEmpty() || hostPart.size() > 253)
        return false;

    QStringList const labels = hostPart.split(QLatin1Char('.'));
    if (labels.size() < 2)
        return false;
    bool hasNonAscii = false;
    for (QString const& label : labels) {
        if (label.isEmpty() || label.size() > 63)
            return false;
        if (label.front() == QLatin1Char('-') || label.back() == QLatin1Char('-'))
            return false;
        bool hasLetterOrNumber = false;
        for (QChar ch : label) {
            bool const isAlnum = ch.isLetterOrNumber();
            bool const ok = isAlnum || ch.isMark() || ch == QLatin1Char('-');
            if (!ok)
                return false;
            if (isAlnum)
                hasLetterOrNumber = true;
            if (ch.unicode() >= 128)
                hasNonAscii = true;
        }
        if (!hasLetterOrNumber)
            return false;
    }

    QString const& tld = labels.last();
    QString const lowerTld = tld.toLower();
    bool isPunycode = lowerTld.startsWith(QStringLiteral("xn--")) && lowerTld.size() >= 6;
    if (isPunycode) {
        for (QChar ch : lowerTld) {
            bool const ok = (ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
                || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
                || ch == QLatin1Char('-');
            if (!ok) {
                isPunycode = false;
                break;
            }
        }
    }
    if (!isPunycode) {
        if (tld.size() < 2 || tld.size() > 24)
            return false;
        int letterCount = 0;
        for (QChar ch : tld) {
            if (ch.isLetter()) {
                ++letterCount;
            } else if (!ch.isMark()) {
                return false;
            }
        }
        if (letterCount < 2)
            return false;
        if (!hasTail && labels.size() == 2 && tld != lowerTld && tld != tld.toUpper() && !hasNonAscii)
            return false;
    }

    if (outLabelCount)
        *outLabelCount = static_cast<int>(labels.size());
    if (outLowerTld)
        *outLowerTld = lowerTld;
    return true;
}

bool splitAuthorityAndTail(QString const& core, QString& outAuthority, QString& outTail)
{
    qsizetype cut = core.size();
    for (QChar sep : { QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#') }) {
        qsizetype const idx = core.indexOf(sep);
        if (idx >= 0 && idx < cut)
            cut = idx;
    }
    for (QChar sep : { QLatin1Char('\\') }) {
        qsizetype const idx = core.indexOf(sep);
        if (idx >= 0 && idx < cut)
            cut = idx;
    }
    static auto const& kPctSeps = *new QStringList {
        QStringLiteral("%2F"), QStringLiteral("%3F"), QStringLiteral("%23"),
        QStringLiteral("%252F"), QStringLiteral("%253F"),
    };
    for (QString const& sep : kPctSeps) {
        qsizetype const idx = core.indexOf(sep, 0, Qt::CaseInsensitive);
        if (idx >= 0 && idx < cut)
            cut = idx;
    }
    outAuthority = core.left(cut);
    outTail = core.mid(cut);
    return !outAuthority.isEmpty();
}

bool splitHostAndOptionalPort(QString const& authority, QString& outHost, QString& outPort, bool& outHasPort)
{
    outHost.clear();
    outPort.clear();
    outHasPort = false;
    int const colons = authority.count(QLatin1Char(':'));
    if (colons > 1)
        return false;
    if (colons == 1) {
        qsizetype const idx = authority.indexOf(QLatin1Char(':'));
        QString const h = authority.left(idx);
        QString const p = authority.mid(idx + 1);
        if (h.isEmpty() || !isValidPortDigits(p))
            return false;
        outHost = h;
        outPort = p;
        outHasPort = true;
        return true;
    }
    outHost = authority;
    return !outHost.isEmpty();
}

bool startsWithBracketedIpv6(QString const& s)
{
    static auto const& re = *new QRegularExpression(QStringLiteral("^\\[[0-9A-Fa-f:.]+(?:%[^\\]]+)?\\]"));
    return re.match(s).hasMatch();
}

bool isValidProtoRelativeCandidate(QString const& candidate)
{
    static auto const& protoRelHostRe = *new QRegularExpression(
        QStringLiteral("^//(?:[^/@\\s]+@)?(\\[[0-9A-Fa-f:.]+(?:%[^\\]]+)?\\]|[^/?#\\s:]+)(?::(\\d{1,5}))?([/?#].*)?$"));
    if (!candidate.startsWith(QStringLiteral("//")) || candidate.startsWith(QStringLiteral("///")))
        return false;
    auto const m = protoRelHostRe.match(candidate);
    if (!m.hasMatch())
        return false;
    QString const host = m.captured(1);
    QString const port = m.captured(2);
    QString const tail = m.captured(3);
    if (!port.isEmpty() && !isValidPortDigits(port))
        return false;
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')))
        return isValidIpv6AddressCore(host.mid(1, host.size() - 2), /*allowBareShort=*/true);
    if (isValidNumericIpv4(host, /*allowHex32=*/true))
        return true;
    int labelCount = 0;
    QString lowerTld;
    if (!isValidHostname(host, /*hasTail=*/!tail.isEmpty(), &labelCount, &lowerTld))
        return false;
    if (port.isEmpty() && tail.isEmpty() && labelCount == 2 && isExcludedFileExtension(lowerTld))
        return false;
    return true;
}

bool isKnownBareSchemeAt(QString const& tok, qsizetype colonPos, QString const& lowerScheme)
{
    qsizetype const nextPos = colonPos + 1;
    if (nextPos < tok.size() && tok.at(nextPos) == QLatin1Char(':'))
        return false;
    auto isEndOrDelim = [&]() {
        if (nextPos >= tok.size())
            return true;
        QChar const c = tok.at(nextPos);
        return c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`')
            || c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}')
            || c == QLatin1Char('>') || c == QLatin1Char(',') || c == QLatin1Char(';')
            || c == QLatin1Char('.');
    };
    if (lowerScheme == QStringLiteral("file"))
        return isEndOrDelim() || tok.at(nextPos) == QLatin1Char('/') || tok.at(nextPos) == QLatin1Char('\\');
    if (lowerScheme == QStringLiteral("data")) {
        if (isEndOrDelim() || tok.at(nextPos) == QLatin1Char(',') || tok.at(nextPos) == QLatin1Char(';'))
            return true;
        static auto const& mimeRe = *new QRegularExpression(QStringLiteral("^[A-Za-z0-9.+_-]+/[A-Za-z0-9.+_-]+"));
        return mimeRe.match(tok.mid(nextPos)).hasMatch();
    }
    return true;
}

qsizetype findEmbeddedUrlEnd(QString const& tok, qsizetype matchStart, bool isDataUrl, bool isPercentEncoded)
{
    static auto const& nextFieldRe = *new QRegularExpression(
        QStringLiteral("^(?:[\"']|[A-Za-z_][A-Za-z0-9_-]*=|[A-Za-z][A-Za-z0-9+.-]*://|//)"));
    qsizetype const n = tok.size();
    int parenDepth = 0;
    int bracketDepth = 0;
    int braceDepth = 0;
    int angleDepth = 0;
    qsizetype end = matchStart;

    for (qsizetype i = matchStart; i < n; ++i) {
        QChar const c = tok.at(i);
        if (c.isSpace() || c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`'))
            break;
        if (isDataUrl) {
            if (c == QLatin1Char('{')) {
                ++braceDepth;
            } else if (c == QLatin1Char('}')) {
                if (braceDepth == 0)
                    break;
                --braceDepth;
            } else if (c == QLatin1Char('<')) {
                ++angleDepth;
            } else if (c == QLatin1Char('>')) {
                if (angleDepth == 0)
                    break;
                --angleDepth;
            }
        } else if (c == QLatin1Char('{') || c == QLatin1Char('}')
            || c == QLatin1Char('<') || c == QLatin1Char('>')) {
            break;
        }
        if (isPercentEncoded
            && (c == QLatin1Char(',') || c == QLatin1Char(';') || c == QLatin1Char('|') || c == QLatin1Char('&'))) {
            break;
        }
        if (!isDataUrl && !isPercentEncoded && c == QLatin1Char(',')) {
            if (nextFieldRe.match(tok.mid(i + 1)).hasMatch())
                break;
        }
        if (c == QLatin1Char('(')) {
            ++parenDepth;
        } else if (c == QLatin1Char(')')) {
            if (parenDepth > 0) {
                --parenDepth;
            } else {
                bool const urlContinues = (i + 1 < n)
                    && (tok.at(i + 1) == QLatin1Char('?') || tok.at(i + 1) == QLatin1Char('#')
                        || tok.at(i + 1) == QLatin1Char('&') || tok.at(i + 1) == QLatin1Char('/')
                        || tok.at(i + 1) == QLatin1Char('%') || tok.at(i + 1) == QLatin1Char('='));
                if (!urlContinues)
                    break;
            }
        } else if (c == QLatin1Char('[')) {
            ++bracketDepth;
        } else if (c == QLatin1Char(']')) {
            if (bracketDepth > 0) {
                --bracketDepth;
            } else {
                bool const urlContinues = (i + 1 < n)
                    && (tok.at(i + 1) == QLatin1Char('?') || tok.at(i + 1) == QLatin1Char('#')
                        || tok.at(i + 1) == QLatin1Char('&') || tok.at(i + 1) == QLatin1Char('/')
                        || tok.at(i + 1) == QLatin1Char('%') || tok.at(i + 1) == QLatin1Char('='));
                if (!urlContinues)
                    break;
            }
        }
        end = i + 1;
    }

    while (end > matchStart) {
        QChar const c = tok.at(end - 1);
        if (c == QLatin1Char(',') || c == QLatin1Char(';') || c == QLatin1Char('.')) {
            --end;
            continue;
        }
        if (c == QLatin1Char(':')) {
            QString const withoutColon = tok.mid(matchStart, end - 1 - matchStart).toLower();
            if (!isKnownUriScheme(withoutColon)) {
                --end;
                continue;
            }
        }
        break;
    }
    return end;
}

bool unescapeJsonUrlDelims(QString const& tok, QString& out)
{
    if (!tok.contains(QLatin1Char('\\')))
        return false;

    qsizetype const n = tok.size();
    bool changed = false;
    out.clear();
    out.reserve(n);

    for (qsizetype i = 0; i < n; ++i) {
        QChar const c = tok.at(i);
        if (c == QLatin1Char('\\') && i + 1 < n) {
            QChar const next = tok.at(i + 1);
            if (next == QLatin1Char('/')) {
                out.append(QLatin1Char('/'));
                ++i;
                changed = true;
                continue;
            }
            if ((next == QLatin1Char('u') || next == QLatin1Char('U')) && i + 5 < n) {
                QString const code = tok.mid(i + 2, 4).toLower();
                QChar repl;
                if (code == QStringLiteral("002f"))
                    repl = QLatin1Char('/');
                else if (code == QStringLiteral("003a"))
                    repl = QLatin1Char(':');
                else if (code == QStringLiteral("003f"))
                    repl = QLatin1Char('?');
                else if (code == QStringLiteral("0023"))
                    repl = QLatin1Char('#');
                else if (code == QStringLiteral("0040"))
                    repl = QLatin1Char('@');
                else if (code == QStringLiteral("0025"))
                    repl = QLatin1Char('%');
                if (!repl.isNull()) {
                    out.append(repl);
                    i += 5;
                    changed = true;
                    continue;
                }
            }
        }
        out.append(c);
    }
    return changed;
}

QString sanitizeAtomicLeaf(QString const& leaf, bool redactCompletely, bool networkKeyHint)
{
    if (leaf.isEmpty())
        return leaf;

    static auto const& bracketIpv6Re = *new QRegularExpression(
        QStringLiteral("^(\\[([0-9A-Fa-f:.]+)(?:%[^\\]]+)?\\])(?::(\\d{1,5}))?([/?#\\\\].*)?$"));
    static auto const& userAtHostRe = *new QRegularExpression(
        QStringLiteral("^([^/?#\\s@\"'`(){}<>]+)@(\\[[0-9A-Fa-f:.]+(?:%[^\\]]+)?\\]|[^/?#\\s:@\"'`(){}<>]+)(?::(\\d{1,5}))?([/?#\\\\].*)?$"));

    // Peel chained unquoted label: prefixes flatly in O(N).
    QString labelPrefix;
    QString core = leaf;
    bool netHint = networkKeyHint;
    QString initialAuth;
    QString initialTail;
    qsizetype const authorityEnd = splitAuthorityAndTail(core, initialAuth, initialTail) ? initialAuth.size() : core.size();
    qsizetype const doubleColonIdx = core.indexOf(QStringLiteral("::"));
    qsizetype const atIdx = core.indexOf(QLatin1Char('@'));
    qsizetype const lastColonBeforeAt = (atIdx > 0) ? core.lastIndexOf(QLatin1Char(':'), atIdx - 1) : -1;
    qsizetype const prevColonBeforeAt = (lastColonBeforeAt > 0) ? core.lastIndexOf(QLatin1Char(':'), lastColonBeforeAt - 1) : -1;
    qsizetype scan = 0;
    while (scan < core.size() && isLabelIdentChar(core.at(scan), /*first=*/true)) {
        // Stop before a valid bare IPv6 address (skip synthetic repeated-alpha chains like a:a:a:...).
        qsizetype const authLen = authorityEnd - scan;
        if (authLen > 0 && authLen <= 64
            && (scan == 0 || netHint || (doubleColonIdx >= scan && doubleColonIdx < authorityEnd))) {
            QString const cand = core.mid(scan, authLen);
            if (cand.count(QLatin1Char(':')) >= 2 && isValidIpv6AddressCore(cand, /*allowBareShort=*/false))
                break;
        }
        qsizetype j = scan + 1;
        while (j < core.size() && isLabelIdentChar(core.at(j), /*first=*/false))
            ++j;
        if (j >= core.size() || core.at(j) != QLatin1Char(':'))
            break;
        if (j + 1 < core.size() && core.at(j + 1) == QLatin1Char(':'))
            break;
        if (j + 1 >= core.size())
            break;
        // Do not peel user:pw@host credentials before userAtHostRe runs.
        if (atIdx > scan && (scan == 0 || scan == prevColonBeforeAt + 1)
            && userAtHostRe.match(core.mid(scan)).hasMatch()) {
            break;
        }
        qsizetype const lblLen = j - scan;
        if (lblLen >= 2 && lblLen <= 8 && isNetworkKeyName(core.mid(scan, lblLen).toLower()))
            netHint = true;
        scan = j + 1;
    }
    if (scan > 0) {
        labelPrefix = core.left(scan);
        core = core.mid(scan);
    }

    QString trailingPunct;
    while (!core.isEmpty() && (core.back() == QLatin1Char('.') || core.back() == QLatin1Char(':'))) {
        trailingPunct.prepend(core.back());
        core.chop(1);
    }
    if (core.isEmpty())
        return labelPrefix + trailingPunct;

    auto finish = [&](QString const& r) {
        return labelPrefix + r + trailingPunct;
    };

    if (auto const m = userAtHostRe.match(core); m.hasMatch()) {
        QString const userPart = m.captured(1);
        QString const host = m.captured(2);
        QString const port = m.captured(3);
        QString const tail = m.captured(4);
        bool const isIpv6 = host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']'));
        bool const hostOk = isIpv6
            ? isValidIpv6AddressCore(host.mid(1, host.size() - 2), /*allowBareShort=*/true)
            : (isValidNumericIpv4(host, /*allowHex32=*/true) || isValidHostname(host, /*hasTail=*/true));
        if (hostOk && (port.isEmpty() || isValidPortDigits(port))) {
            if (redactCompletely)
                return finish(QStringLiteral("[private]"));
            if (userPart.contains(QLatin1Char(':')))
                return finish(port.isEmpty() ? host : (host + QLatin1Char(':') + port));
            if (!tail.isEmpty())
                return finish(core.left(core.size() - tail.size()));
            return finish(core);
        }
    }

    if (auto const m = bracketIpv6Re.match(core); m.hasMatch()) {
        QString const bracketed = m.captured(1);
        QString const addrCore = m.captured(2);
        QString const port = m.captured(3);
        QString const tail = m.captured(4);
        if (isValidIpv6AddressCore(addrCore, /*allowBareShort=*/true)
            && (port.isEmpty() || isValidPortDigits(port))) {
            if (redactCompletely)
                return finish(QStringLiteral("[private]"));
            if (!tail.isEmpty())
                return finish(port.isEmpty() ? bracketed : (bracketed + QLatin1Char(':') + port));
            return finish(core);
        }
    }

    QString authority;
    QString tail;
    if (splitAuthorityAndTail(core, authority, tail)) {
        if (authority.count(QLatin1Char(':')) >= 2
            && isValidIpv6AddressCore(authority, /*allowBareShort=*/false)) {
            if (redactCompletely)
                return finish(QStringLiteral("[private]"));
            return finish(authority);
        }

        QString hostPart;
        QString portPart;
        bool hasPort = false;
        if (splitHostAndOptionalPort(authority, hostPart, portPart, hasPort)) {
            if (isValidNumericIpv4(hostPart, /*allowHex32=*/(hasPort || netHint))) {
                if (redactCompletely)
                    return finish(QStringLiteral("[private]"));
                return finish(authority);
            }

            int labelCount = 0;
            QString lowerTld;
            if (isValidHostname(hostPart, /*hasTail=*/!tail.isEmpty(), &labelCount, &lowerTld)) {
                if (!tail.isEmpty()) {
                    if (redactCompletely)
                        return finish(QStringLiteral("[private]"));
                    return finish(authority);
                }
                if (redactCompletely) {
                    bool const isLocalhost = hostPart.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
                    bool const skipFileExt = !isLocalhost && labelCount == 2 && isExcludedFileExtension(lowerTld);
                    if (!skipFileExt)
                        return finish(QStringLiteral("[private]"));
                }
            }
        }
    }

    return finish(core);
}

QString sanitizeDeepFallback(QString const& tok, bool redactCompletely, bool initialNetHint = false)
{
    auto isDelim = [](QChar c) {
        return c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`')
            || c == QLatin1Char('{') || c == QLatin1Char('}')
            || c == QLatin1Char('(') || c == QLatin1Char(')')
            || c == QLatin1Char('<') || c == QLatin1Char('>')
            || c == QLatin1Char(',') || c == QLatin1Char(';')
            || c == QLatin1Char('|');
    };

    QString out;
    out.reserve(tok.size());
    bool netHint = initialNetHint;
    qsizetype i = 0;
    qsizetype const n = tok.size();
    while (i < n) {
        if (isDelim(tok.at(i))) {
            QChar const d = tok.at(i);
            if (d == QLatin1Char(',') || d == QLatin1Char(';') || d == QLatin1Char('|') || d == QLatin1Char('}'))
                netHint = false;
            out.append(d);
            ++i;
            continue;
        }
        qsizetype const start = i;
        while (i < n && !isDelim(tok.at(i)))
            ++i;
        QString piece = tok.mid(start, i - start);
        if (piece == QStringLiteral(":")) {
            out.append(piece);
            continue;
        }
        // Peel chained identifier `key=` prefixes off the front only (never split inside `/p?q=1`).
        bool leafNetHint = netHint;
        qsizetype eqScan = 0;
        while (eqScan < piece.size() && isLabelIdentChar(piece.at(eqScan), /*first=*/true)) {
            qsizetype j = eqScan + 1;
            while (j < piece.size() && isLabelIdentChar(piece.at(j), /*first=*/false))
                ++j;
            if (j >= piece.size() || piece.at(j) != QLatin1Char('=') || j + 1 >= piece.size())
                break;
            qsizetype const lblLen = j - eqScan;
            if (lblLen >= 2 && lblLen <= 8 && isNetworkKeyName(piece.mid(eqScan, lblLen).toLower()))
                leafNetHint = true;
            eqScan = j + 1;
        }
        if (eqScan > 0) {
            out.append(piece.left(eqScan));
            piece = piece.mid(eqScan);
        }
        QString const lowerNoColon = piece.endsWith(QLatin1Char(':'))
            ? piece.left(piece.size() - 1).toLower()
            : piece.toLower();
        bool const pieceIsKey = isNetworkKeyName(lowerNoColon);
        out.append(sanitizeAtomicLeaf(piece, redactCompletely, leafNetHint));
        if (pieceIsKey)
            netHint = true;
    }
    return out;
}

QString sanitizeSingleToken(QString const& tok, bool redactCompletely, int depth = 0, bool networkKeyHint = false);

bool scanEmbeddedUrls(QString const& tok, bool redactCompletely, int depth, QString& outResult)
{
    static auto const& schemeAuthRe = *new QRegularExpression(
        QStringLiteral("(?:([A-Za-z][A-Za-z0-9+.-]*)://|(https?|wss?|ftp):[/\\\\]+)"),
        QRegularExpression::CaseInsensitiveOption);
    static auto const& pctSchemeAuthRe = *new QRegularExpression(
        QStringLiteral("([A-Za-z][A-Za-z0-9+.-]*)(?:(%3[Aa]%2[Ff]%2[Ff])|(%253[Aa]%252[Ff]%252[Ff]))"));
    static auto const& pctProtoRelRe = *new QRegularExpression(
        QStringLiteral("(?:%2[Ff]%2[Ff]|%252[Ff]%252[Ff])"));
    static auto const& bareSchemeRe = *new QRegularExpression(
        QStringLiteral("(about|blob|javascript|vbscript|mailto|view-source|data|file):"),
        QRegularExpression::CaseInsensitiveOption);

    auto isSchemeLeftBoundary = [&](qsizetype idx) {
        if (idx <= 0)
            return true;
        QChar const prev = tok.at(idx - 1);
        return !(prev.isLetterOrNumber() || prev == QLatin1Char('+') || prev == QLatin1Char('.') || prev == QLatin1Char('-'));
    };
    auto isSpecialLeftBoundary = [&](qsizetype idx) {
        if (idx <= 0)
            return true;
        QChar const prev = tok.at(idx - 1);
        return !(prev.isLetterOrNumber() || prev == QLatin1Char('_') || prev == QLatin1Char('+')
            || prev == QLatin1Char('.') || prev == QLatin1Char('-'));
    };
    auto isBareLeftBoundary = [&](qsizetype idx) {
        if (idx <= 0)
            return true;
        QChar const prev = tok.at(idx - 1);
        return !(prev.isLetterOrNumber() || prev == QLatin1Char('_') || prev == QLatin1Char('-')
            || prev == QLatin1Char('.') || prev == QLatin1Char('+'));
    };
    auto isProtoRelLeftBoundary = [&](qsizetype idx) {
        if (idx <= 0)
            return true;
        QChar const prev = tok.at(idx - 1);
        return !(prev.isLetterOrNumber() || prev == QLatin1Char(':') || prev == QLatin1Char('/')
            || prev == QLatin1Char('.') || prev == QLatin1Char('_') || prev == QLatin1Char('-'));
    };
    auto isPctProtoRelLeftBoundary = [&](qsizetype idx) {
        if (idx <= 0)
            return true;
        if (idx >= 3) {
            QString const p3 = tok.mid(idx - 3, 3);
            if (p3.compare(QStringLiteral("%3A"), Qt::CaseInsensitive) == 0
                || p3.compare(QStringLiteral("%2F"), Qt::CaseInsensitive) == 0) {
                return false;
            }
        }
        if (idx >= 5) {
            QString const p5 = tok.mid(idx - 5, 5);
            if (p5.compare(QStringLiteral("%253A"), Qt::CaseInsensitive) == 0
                || p5.compare(QStringLiteral("%252F"), Qt::CaseInsensitive) == 0) {
                return false;
            }
        }
        QChar const prev = tok.at(idx - 1);
        return !(prev.isLetterOrNumber() || prev == QLatin1Char('/') || prev == QLatin1Char('_')
            || prev == QLatin1Char('.') || prev == QLatin1Char('-'));
    };

    struct Match {
        qsizetype start { -1 };
        qsizetype end { -1 };
        int priority { 99 }; // Lower wins on equal start (A before E).
        QString replacement;
    };

    bool foundAny = false;
    QString out;
    qsizetype pos = 0;
    qsizetype const n = tok.size();

    while (pos < n) {
        Match best;
        auto consider = [&](Match const& cand) {
            if (cand.start < 0 || cand.end <= cand.start)
                return;
            if (best.start < 0 || cand.start < best.start
                || (cand.start == best.start && cand.priority < best.priority)) {
                best = cand;
            }
        };

        // Pattern A: scheme:// or special-scheme:/ / special-scheme:\ anywhere in token.
        {
            qsizetype search = pos;
            while (search < n) {
                auto const m = schemeAuthRe.match(tok, search);
                if (!m.hasMatch())
                    break;
                qsizetype const st = m.capturedStart();
                bool const isSpecialShort = m.capturedLength(2) > 0;
                bool const boundaryOk = isSpecialShort ? isSpecialLeftBoundary(st) : isSchemeLeftBoundary(st);
                if (boundaryOk) {
                    qsizetype const end = findEmbeddedUrlEnd(tok, st, /*isDataUrl=*/false, /*isPercentEncoded=*/false);
                    if (end > st) {
                        QString const raw = tok.mid(st, end - st);
                        QString const lowerScheme = (isSpecialShort ? m.captured(2) : m.captured(1)).toLower();
                        QString repl = QStringLiteral("[private]");
                        if (!redactCompletely) {
                            QString const cleaned = sanitizeUrlForReport(raw);
                            repl = cleaned.isEmpty() ? (lowerScheme + QLatin1Char(':')) : cleaned;
                        }
                        consider(Match { st, end, 0, repl });
                        break;
                    }
                }
                search = st + 1;
            }
        }

        // Pattern B: single- or double-percent-encoded scheme%3A%2F%2F anywhere in token.
        {
            qsizetype search = pos;
            while (search < n) {
                auto const m = pctSchemeAuthRe.match(tok, search);
                if (!m.hasMatch())
                    break;
                qsizetype const st = m.capturedStart();
                if (isSchemeLeftBoundary(st)) {
                    qsizetype const end = findEmbeddedUrlEnd(tok, st, /*isDataUrl=*/false, /*isPercentEncoded=*/true);
                    if (end > st) {
                        QString const raw = tok.mid(st, end - st);
                        QString const lowerScheme = m.captured(1).toLower();
                        bool const isDoublePct = m.capturedLength(3) > 0;
                        QString repl = QStringLiteral("[private]");
                        if (!redactCompletely) {
                            QString decoded = QUrl::fromPercentEncoding(raw.toUtf8());
                            if (isDoublePct)
                                decoded = QUrl::fromPercentEncoding(decoded.toUtf8());
                            QString const cleaned = sanitizeUrlForReport(decoded);
                            repl = cleaned.isEmpty() ? (lowerScheme + QLatin1Char(':')) : cleaned;
                        }
                        consider(Match { st, end, 1, repl });
                        break;
                    }
                }
                search = st + 1;
            }
        }

        // Pattern C: single- or double-percent-encoded protocol-relative %2F%2Fhost anywhere in token.
        {
            qsizetype search = pos;
            while (search < n) {
                auto const m = pctProtoRelRe.match(tok, search);
                if (!m.hasMatch())
                    break;
                qsizetype const st = m.capturedStart();
                bool const isDoublePct = tok.mid(st, 3).compare(QStringLiteral("%25"), Qt::CaseInsensitive) == 0;
                bool const tripleSlash = tok.mid(m.capturedEnd(), 3).compare(QStringLiteral("%2F"), Qt::CaseInsensitive) == 0
                    || tok.mid(m.capturedEnd(), 5).compare(QStringLiteral("%252F"), Qt::CaseInsensitive) == 0;
                if (!tripleSlash && isPctProtoRelLeftBoundary(st)) {
                    qsizetype const end = findEmbeddedUrlEnd(tok, st, /*isDataUrl=*/false, /*isPercentEncoded=*/true);
                    if (end > m.capturedEnd()) {
                        QString const raw = tok.mid(st, end - st);
                        QString decoded = QUrl::fromPercentEncoding(raw.toUtf8());
                        if (isDoublePct)
                            decoded = QUrl::fromPercentEncoding(decoded.toUtf8());
                        if (isValidProtoRelativeCandidate(decoded)) {
                            QString repl = QStringLiteral("[private]");
                            if (!redactCompletely) {
                                QString const cleaned = sanitizeUrlForReport(decoded);
                                repl = cleaned.isEmpty() ? QStringLiteral("//") : cleaned;
                            }
                            consider(Match { st, end, 2, repl });
                            break;
                        }
                    }
                }
                search = m.capturedEnd();
            }
        }

        // Pattern D: protocol-relative //host anywhere in token.
        {
            qsizetype search = pos;
            while (search < n) {
                qsizetype const st = tok.indexOf(QStringLiteral("//"), search);
                if (st < 0)
                    break;
                bool const tripleSlash = (st + 2 < n && tok.at(st + 2) == QLatin1Char('/'));
                if (!tripleSlash && isProtoRelLeftBoundary(st)) {
                    qsizetype const end = findEmbeddedUrlEnd(tok, st, /*isDataUrl=*/false, /*isPercentEncoded=*/false);
                    if (end > st + 2) {
                        QString const raw = tok.mid(st, end - st);
                        if (isValidProtoRelativeCandidate(raw)) {
                            QString repl = QStringLiteral("[private]");
                            if (!redactCompletely) {
                                QString const cleaned = sanitizeUrlForReport(raw);
                                repl = cleaned.isEmpty() ? QStringLiteral("//") : cleaned;
                            }
                            consider(Match { st, end, 3, repl });
                            break;
                        }
                    }
                }
                search = st + 2;
            }
        }

        // Pattern E: known bare scheme without :// (e.g. javascript:, data:, blob:, about:, file:).
        {
            qsizetype search = pos;
            while (search < n) {
                auto const m = bareSchemeRe.match(tok, search);
                if (!m.hasMatch())
                    break;
                qsizetype const st = m.capturedStart();
                qsizetype const colonPos = m.capturedEnd() - 1;
                QString const lowerScheme = m.captured(1).toLower();
                if (isBareLeftBoundary(st) && isKnownBareSchemeAt(tok, colonPos, lowerScheme)) {
                    qsizetype const end = findEmbeddedUrlEnd(
                        tok, st, /*isDataUrl=*/(lowerScheme == QStringLiteral("data")), /*isPercentEncoded=*/false);
                    if (end > st) {
                        QString const raw = tok.mid(st, end - st);
                        QString repl = QStringLiteral("[private]");
                        if (!redactCompletely) {
                            QString const cleaned = sanitizeUrlForReport(raw);
                            repl = cleaned.isEmpty() ? (lowerScheme + QLatin1Char(':')) : cleaned;
                        }
                        consider(Match { st, end, 4, repl });
                        break;
                    }
                }
                search = st + 1;
            }
        }

        if (best.start < 0)
            break;

        if (!foundAny) {
            out.reserve(tok.size());
            foundAny = true;
        }
        if (best.start > pos) {
            QString const gap = tok.mid(pos, best.start - pos);
            out.append(depth < 4
                    ? sanitizeSingleToken(gap, redactCompletely, depth + 1)
                    : sanitizeDeepFallback(gap, redactCompletely));
        }
        out.append(best.replacement);
        pos = std::max(best.end, pos + 1);
    }

    if (!foundAny)
        return false;
    if (pos < n) {
        QString const gap = tok.mid(pos);
        out.append(depth < 4
                ? sanitizeSingleToken(gap, redactCompletely, depth + 1)
                : sanitizeDeepFallback(gap, redactCompletely));
    }
    outResult = std::move(out);
    return true;
}

QString sanitizeSingleToken(QString const& tok, bool redactCompletely, int depth, bool networkKeyHint)
{
    if (tok.isEmpty())
        return tok;

    // 0. Scan unanchored for any embedded scheme://, special:/ or :\, percent-encoded URL, //host, or bare scheme.
    //    Keep scanning even at max depth so scheme URLs nested deeply are never emitted raw.
    {
        QString embeddedOut;
        if (scanEmbeddedUrls(tok, redactCompletely, depth, embeddedOut))
            return embeddedOut;
    }

    if (depth >= 4)
        return sanitizeDeepFallback(tok, redactCompletely, networkKeyHint);

    static auto const& bracketIpv6Re = *new QRegularExpression(
        QStringLiteral("^(\\[([0-9A-Fa-f:.]+)(?:%[^\\]]+)?\\])(?::(\\d{1,5}))?([/?#\\\\].*)?$"));
    static auto const& userAtHostRe = *new QRegularExpression(
        QStringLiteral("^([^/?#\\s@\"'`(){}<>]+)@(\\[[0-9A-Fa-f:.]+(?:%[^\\]]+)?\\]|[^/?#\\s:@\"'`(){}<>]+)(?::(\\d{1,5}))?([/?#\\\\].*)?$"));
    static auto const& quotedLabelRe = *new QRegularExpression(
        QStringLiteral("^(\"[A-Za-z_][A-Za-z0-9_-]*\"|'[A-Za-z_][A-Za-z0-9_-]*'):(?!:)(.+)$"));

    // Preserve leading separators (e.g. from recursive compound splits like ",host=...").
    QString leadingSep;
    QString rest = tok;
    while (!rest.isEmpty()
        && (rest.front() == QLatin1Char(',') || rest.front() == QLatin1Char('|') || rest.front() == QLatin1Char(';'))) {
        leadingSep.append(rest.front());
        rest.remove(0, 1);
    }
    if (rest.isEmpty())
        return leadingSep;

    // Peel chained key= prefixes flatly in O(N) (handles x=y=z=w=v=deep-d.example/p?q=1 without recursion).
    QString prefix;
    bool hasNetKey = networkKeyHint;
    {
        qsizetype scan = 0;
        while (scan < rest.size() && isLabelIdentChar(rest.at(scan), /*first=*/true)) {
            qsizetype j = scan + 1;
            while (j < rest.size() && isLabelIdentChar(rest.at(j), /*first=*/false))
                ++j;
            if (j >= rest.size() || rest.at(j) != QLatin1Char('=') || j + 1 >= rest.size())
                break;
            qsizetype const keyLen = j - scan;
            if (keyLen >= 2 && keyLen <= 8 && isNetworkKeyName(rest.mid(scan, keyLen).toLower()))
                hasNetKey = true;
            scan = j + 1;
        }
        if (scan > 0) {
            prefix = rest.left(scan);
            rest = rest.mid(scan);
        }
    }

    // Handle compound `url=...,host=...` tokens (except data: URLs which legitimately contain commas/semicolons).
    if (!rest.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive) && rest.contains(QLatin1Char(','))) {
        static auto const& compoundCommaRe = *new QRegularExpression(QStringLiteral(",(?:[A-Za-z_][A-Za-z0-9_-]*=|[^,\\s]*://)"));
        if (compoundCommaRe.match(tok).hasMatch()) {
            QString out;
            qsizetype pos = 0;
            while (pos < tok.size()) {
                qsizetype const comma = tok.indexOf(QLatin1Char(','), pos);
                if (comma < 0) {
                    out.append(sanitizeSingleToken(tok.mid(pos), redactCompletely, depth + 1));
                    break;
                }
                out.append(sanitizeSingleToken(tok.mid(pos, comma - pos), redactCompletely, depth + 1));
                out.append(QLatin1Char(','));
                pos = comma + 1;
            }
            return out;
        }
    }

    // Strip outer wrappers carefully from ends only (never cut inside a URL at ')' or ']',
    // and keep matching outer quotes when another closing quote appears earlier, as in JSON fields).
    QString leading;
    QString core = rest;
    while (!core.isEmpty()) {
        QChar const c = core.front();
        if (c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`')) {
            qsizetype const nextQuote = core.indexOf(c, 1);
            if (nextQuote >= 0) {
                bool onlyTrailingAfter = true;
                for (qsizetype k = nextQuote + 1; k < core.size(); ++k) {
                    QChar const tc = core.at(k);
                    if (!(tc == QLatin1Char(',') || tc == QLatin1Char(';') || tc == QLatin1Char('.')
                            || tc == QLatin1Char(')') || tc == QLatin1Char(']') || tc == QLatin1Char('}')
                            || tc == QLatin1Char('>'))) {
                        onlyTrailingAfter = false;
                        break;
                    }
                }
                if (!onlyTrailingAfter)
                    break;
            }
            leading.append(c);
            core.remove(0, 1);
            continue;
        }
        if (c == QLatin1Char('(') || c == QLatin1Char('<') || c == QLatin1Char('{')) {
            leading.append(c);
            core.remove(0, 1);
            continue;
        }
        if (c == QLatin1Char('[') && !startsWithBracketedIpv6(core)) {
            leading.append(c);
            core.remove(0, 1);
            continue;
        }
        break;
    }

    QString trailing;
    while (!core.isEmpty()) {
        QChar const c = core.back();
        if (c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`')) {
            if (!leading.contains(c) && core.count(c) >= 2)
                break;
            trailing.prepend(c);
            core.chop(1);
            continue;
        }
        if (c == QLatin1Char('>')) {
            if (leading.contains(QLatin1Char('<')) || !core.contains(QLatin1Char('<'))) {
                trailing.prepend(c);
                core.chop(1);
                continue;
            }
            break;
        }
        if (c == QLatin1Char(',') || c == QLatin1Char(';') || c == QLatin1Char('.')) {
            trailing.prepend(c);
            core.chop(1);
            continue;
        }
        if (c == QLatin1Char(':')) {
            QString const withoutColon = core.left(core.size() - 1).toLower();
            if (!isKnownUriScheme(withoutColon)) {
                trailing.prepend(c);
                core.chop(1);
                continue;
            }
            break;
        }
        if (c == QLatin1Char(')') && core.count(QLatin1Char(')')) > core.count(QLatin1Char('('))) {
            trailing.prepend(c);
            core.chop(1);
            continue;
        }
        if (c == QLatin1Char(']') && core.count(QLatin1Char(']')) > core.count(QLatin1Char('['))) {
            trailing.prepend(c);
            core.chop(1);
            continue;
        }
        if (c == QLatin1Char('}') && core.count(QLatin1Char('}')) > core.count(QLatin1Char('{'))) {
            trailing.prepend(c);
            core.chop(1);
            continue;
        }
        break;
    }

    if (core.isEmpty())
        return leadingSep + prefix + leading + trailing;

    auto wrap = [&](QString const& replacement) {
        return leadingSep + prefix + leading + replacement + trailing;
    };

    // 1. JSON-style quoted compound fields (e.g. "host":"colon-b.example","ip":"10.9.8.7").
    if ((core.front() == QLatin1Char('"') || core.front() == QLatin1Char('\''))
        && (core.contains(QLatin1Char(',')) || core.contains(QLatin1Char('|')) || core.contains(QLatin1Char(';')))) {
        QString out;
        qsizetype start = 0;
        for (qsizetype i = 0; i <= core.size(); ++i) {
            bool const isDelim = (i == core.size())
                || core.at(i) == QLatin1Char(',')
                || core.at(i) == QLatin1Char('|')
                || core.at(i) == QLatin1Char(';');
            if (!isDelim)
                continue;
            QString const piece = core.mid(start, i - start);
            if (!piece.isEmpty())
                out.append(sanitizeSingleToken(piece, redactCompletely, depth + 1));
            if (i < core.size())
                out.append(core.at(i));
            start = i + 1;
        }
        return wrap(out);
    }

    // 2. Email / scheme-less user[:pw]@host[:port][tail] (before glued label:rhs; rejects memcpy@GLIBC_2.14).
    if (auto const m = userAtHostRe.match(core); m.hasMatch()) {
        QString const userPart = m.captured(1);
        QString const host = m.captured(2);
        QString const port = m.captured(3);
        QString const tail = m.captured(4);
        bool const isIpv6 = host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']'));
        bool const hostOk = isIpv6
            ? isValidIpv6AddressCore(host.mid(1, host.size() - 2), /*allowBareShort=*/true)
            : (isValidNumericIpv4(host, /*allowHex32=*/true) || isValidHostname(host, /*hasTail=*/true));
        if (hostOk && (port.isEmpty() || isValidPortDigits(port))) {
            if (redactCompletely)
                return wrap(QStringLiteral("[private]"));
            if (userPart.contains(QLatin1Char(':')))
                return wrap(port.isEmpty() ? host : (host + QLatin1Char(':') + port));
            if (!tail.isEmpty())
                return wrap(core.left(core.size() - tail.size()));
            return wrap(core);
        }
    }

    // 3. Bracketed IPv6 literal ([addr][:port][tail]).
    if (auto const m = bracketIpv6Re.match(core); m.hasMatch()) {
        QString const bracketed = m.captured(1);
        QString const addrCore = m.captured(2);
        QString const port = m.captured(3);
        QString const tail = m.captured(4);
        if (isValidIpv6AddressCore(addrCore, /*allowBareShort=*/true)
            && (port.isEmpty() || isValidPortDigits(port))) {
            if (redactCompletely)
                return wrap(QStringLiteral("[private]"));
            if (!tail.isEmpty())
                return wrap(port.isEmpty() ? bracketed : (bracketed + QLatin1Char(':') + port));
            return wrap(core);
        }
    }

    // 4. Bare authority[:port][tail] -> IPv4 (4-part dotted or 0x-hex32 with port/net key), bare IPv6, or hostname.
    QString authority;
    QString tail;
    bool const hasAuthority = splitAuthorityAndTail(core, authority, tail);
    if (hasAuthority) {
        // 4a. Bare IPv6 address (must have >=2 colons and digit or >=3 colons; never matches std::bad_alloc / Web::Foo).
        if (authority.count(QLatin1Char(':')) >= 2
            && isValidIpv6AddressCore(authority, /*allowBareShort=*/false)) {
            if (redactCompletely)
                return wrap(QStringLiteral("[private]"));
            return wrap(authority);
        }

        QString hostPart;
        QString portPart;
        bool hasPort = false;
        if (splitHostAndOptionalPort(authority, hostPart, portPart, hasPort)) {
            // 4b. Numeric IPv4 literal (4-part dotted, or 0x-hex32 with port or network key; never rewrites).
            if (isValidNumericIpv4(hostPart, /*allowHex32=*/(hasPort || hasNetKey))) {
                if (redactCompletely)
                    return wrap(QStringLiteral("[private]"));
                return wrap(authority);
            }

            // 4c. Hostname or localhost.
            int labelCount = 0;
            QString lowerTld;
            if (isValidHostname(hostPart, /*hasTail=*/!tail.isEmpty(), &labelCount, &lowerTld)) {
                if (!tail.isEmpty()) {
                    if (redactCompletely)
                        return wrap(QStringLiteral("[private]"));
                    return wrap(authority);
                }
                if (redactCompletely) {
                    bool const isLocalhost = hostPart.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
                    bool const skipFileExt = !isLocalhost && labelCount == 2 && isExcludedFileExtension(lowerTld);
                    if (!skipFileExt)
                        return wrap(QStringLiteral("[private]"));
                }
            }
        }
    }

    // 5. Glued label:rhs forms: peel chained unquoted labels flatly in O(N) or one quoted label.
    {
        if (auto const qm = quotedLabelRe.match(core); qm.hasMatch()) {
            QString const label = qm.captured(1);
            QString const rhs = qm.captured(2);
            QString const unquotedLower = label.mid(1, label.size() - 2).toLower();
            bool const rhsNetHint = isNetworkKeyName(unquotedLower);
            bool allAsciiDigits = true;
            for (QChar ch : rhs) {
                if (!(ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))) {
                    allAsciiDigits = false;
                    break;
                }
            }
            if (!allAsciiDigits) {
                QString const sanitizedRhs = sanitizeSingleToken(rhs, redactCompletely, depth + 1, rhsNetHint);
                if (sanitizedRhs != rhs)
                    return wrap(label + QLatin1Char(':') + sanitizedRhs);
            }
        } else {
            qsizetype const authorityEnd = hasAuthority ? authority.size() : core.size();
            qsizetype const doubleColonIdx = core.indexOf(QStringLiteral("::"));
            qsizetype scan = 0;
            bool rhsNetHint = false;
            while (scan < core.size() && isLabelIdentChar(core.at(scan), /*first=*/true)) {
                qsizetype const authLen = authorityEnd - scan;
                if (authLen > 0 && authLen <= 64
                    && (scan == 0 || rhsNetHint || (doubleColonIdx >= scan && doubleColonIdx < authorityEnd))) {
                    QString const cand = core.mid(scan, authLen);
                    if (cand.count(QLatin1Char(':')) >= 2 && isValidIpv6AddressCore(cand, /*allowBareShort=*/false))
                        break;
                }
                qsizetype j = scan + 1;
                while (j < core.size() && isLabelIdentChar(core.at(j), /*first=*/false))
                    ++j;
                if (j >= core.size() || core.at(j) != QLatin1Char(':'))
                    break;
                if (j + 1 < core.size() && core.at(j + 1) == QLatin1Char(':'))
                    break;
                if (j + 1 >= core.size())
                    break;
                qsizetype const lblLen = j - scan;
                if (lblLen >= 2 && lblLen <= 8 && isNetworkKeyName(core.mid(scan, lblLen).toLower()))
                    rhsNetHint = true;
                scan = j + 1;
            }
            if (scan > 0 && scan < core.size()) {
                QString const labelPrefix = core.left(scan);
                QString const rhs = core.mid(scan);
                bool allAsciiDigits = true;
                for (QChar ch : rhs) {
                    if (!(ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))) {
                        allAsciiDigits = false;
                        break;
                    }
                }
                if (!allAsciiDigits) {
                    QString const sanitizedRhs = sanitizeSingleToken(rhs, redactCompletely, depth + 1, rhsNetHint);
                    if (sanitizedRhs != rhs)
                        return wrap(labelPrefix + sanitizedRhs);
                }
            }
        }
    }

    // 6. Fallback for unspaced compound tokens (e.g. a.example|b.example, host1,host2).
    if (!core.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)
        && (core.contains(QLatin1Char(',')) || core.contains(QLatin1Char('|')) || core.contains(QLatin1Char(';')))) {
        QString out;
        qsizetype start = 0;
        for (qsizetype i = 0; i <= core.size(); ++i) {
            bool const isDelim = (i == core.size())
                || core.at(i) == QLatin1Char(',')
                || core.at(i) == QLatin1Char('|')
                || core.at(i) == QLatin1Char(';');
            if (!isDelim)
                continue;
            QString const piece = core.mid(start, i - start);
            if (!piece.isEmpty())
                out.append(sanitizeSingleToken(piece, redactCompletely, depth + 1));
            if (i < core.size())
                out.append(core.at(i));
            start = i + 1;
        }
        return wrap(out);
    }

    return wrap(core);
}

QString replaceUrlsInLine(QString const& line, bool redactCompletely)
{
    QString out;
    out.reserve(line.size());
    qsizetype i = 0;
    qsizetype const n = line.size();
    while (i < n) {
        if (line.at(i).isSpace()) {
            out.append(line.at(i));
            ++i;
            continue;
        }
        qsizetype const start = i;
        while (i < n && !line.at(i).isSpace())
            ++i;
        QString const rawTok = line.mid(start, i - start);
        QString unescaped;
        if (unescapeJsonUrlDelims(rawTok, unescaped)) {
            QString const cleaned = sanitizeSingleToken(unescaped, redactCompletely);
            out.append(cleaned != unescaped ? cleaned : rawTok);
        } else {
            out.append(sanitizeSingleToken(rawTok, redactCompletely));
        }
    }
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

// LibWebView UI-side banners ("WebContent process crashed! Last page loaded: <url>" /
// "WebContent process ended for its memory use! Last page loaded: <url>") are untagged
// and carry other tabs' URLs (including Sandboxed tabs). Never store them.
bool isCrossTabPageBanner(QString const& line)
{
    return line.contains(QStringLiteral("WebContent process crashed"))
        || line.contains(QStringLiteral("WebContent process ended for its memory use"))
        || line.contains(QStringLiteral("Last page loaded:"));
}

bool isNonCrashSubsystemLine(QString const& line)
{
    if (line.startsWith(QStringLiteral("ravel-shell:"))
        || line.startsWith(QStringLiteral("FIXME:"))
        || line.startsWith(QStringLiteral("Detected locale "))
        || line.startsWith(QStringLiteral("Qt depends on "))) {
        return true;
    }
    static auto const& helperLogRe = *new QRegularExpression(
        QStringLiteral("^\\d+\\.\\d+\\s+ladybird-(gpu|net|audio|media|video|image|camera|webrtc|probe|hub)\\(\\d+\\):"));
    return helperLogRe.match(line).hasMatch();
}

qint64 extractRendererPid(QString const& line)
{
    // Rust panic line: `thread '<unnamed>' (2276209) panicked at ...`
    static auto const& rustPanicPidRe = *new QRegularExpression(
        QStringLiteral("^thread\\s+'[^']*'\\s+\\((\\d+)\\)\\s+panicked at\\b"));
    if (auto const m = rustPanicPidRe.match(line); m.hasMatch())
        return m.captured(1).toLongLong();

    // Ladybird log prefix: `163228.262 ladybird-render(2266219): ...` or `WebContent(1234): ...`
    static auto const& renderPidRe = *new QRegularExpression(
        QStringLiteral("\\b(?:ladybird-render|WebContent)\\((\\d+)\\)"));
    if (auto const m = renderPidRe.match(line); m.hasMatch())
        return m.captured(1).toLongLong();

    return 0;
}

// Returns the continuation window length (> 0) if this line begins a crash/abort/panic block,
// or 0 if it is not a crash trigger line.
int crashTriggerContinuation(QString const& line)
{
    // AK / Ladybird C++ assertions & MUST() failures + Rust panics
    if (line.contains(QStringLiteral("VERIFICATION FAILED:"))
        || line.contains(QStringLiteral("ASSERTION FAILED:"))
        || line.contains(QStringLiteral("UNEXPECTED ERROR:"))
        || line.contains(QStringLiteral("panicked at "))) {
        return 20;
    }
    // Rust runtime / stack overflow / backtrace
    if (line.contains(QStringLiteral("stack backtrace:"), Qt::CaseInsensitive))
        return 24;
    if (line.contains(QStringLiteral("fatal runtime error:"), Qt::CaseInsensitive)
        || line.contains(QStringLiteral("has overflowed its stack"), Qt::CaseInsensitive)) {
        return 16;
    }
    // glibc assertion failure: `prog: file.c:123: func: Assertion `x' failed.`
    static auto const& glibcAssertRe = *new QRegularExpression(
        QStringLiteral("\\bAssertion\\s+[`'\"].*['\"]\\s+failed\\."));
    if (glibcAssertRe.match(line).hasMatch())
        return 16;
    // C++ uncaught exception / terminate / pure virtual
    if (line.contains(QStringLiteral("terminate called"), Qt::CaseInsensitive)
        || line.contains(QStringLiteral("pure virtual method called"), Qt::CaseInsensitive)) {
        return 16;
    }
    // Skia / general fatal errors (case-insensitive to catch Skia's lowercase "fatal error:")
    if (line.contains(QStringLiteral("fatal error:"), Qt::CaseInsensitive)
        || line.contains(QStringLiteral("FATAL:"))
        || line.contains(QStringLiteral("CRASH:"))
        || line.contains(QStringLiteral("Runtime error:"))) {
        return 16;
    }
    // Allocator / heap / stack protector aborts (glibc & mimalloc)
    if (line.contains(QStringLiteral("free(): "))
        || line.contains(QStringLiteral("malloc(): "))
        || line.contains(QStringLiteral("realloc(): "))
        || line.contains(QStringLiteral("munmap_chunk(): "))
        || line.contains(QStringLiteral("double free or corruption"), Qt::CaseInsensitive)
        || line.contains(QStringLiteral("corrupted size vs. prev_size"), Qt::CaseInsensitive)
        || line.contains(QStringLiteral("stack smashing detected"), Qt::CaseInsensitive)
        || line.contains(QStringLiteral("mimalloc: error:"), Qt::CaseInsensitive)) {
        return 12;
    }
    // Explicit signal / crash banners
    if (line.contains(QStringLiteral("Segmentation fault"))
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

void expireLocked(State& st, qint64 nowMs)
{
    auto isExpired = [nowMs](StoredLine const& entry) {
        return (nowMs - entry.timestampMs) > kRetentionMs;
    };

    while (!st.untagged.empty() && isExpired(st.untagged.front()))
        st.untagged.pop_front();

    for (auto it = st.perPid.begin(); it != st.perPid.end();) {
        auto& bucket = it->second;
        while (!bucket.lines.empty() && isExpired(bucket.lines.front()))
            bucket.lines.pop_front();
        if (bucket.lines.empty() && bucket.activeCrashedViews <= 0)
            it = st.perPid.erase(it);
        else
            ++it;
    }
}

void evictOldestPidLocked(State& st)
{
    while (st.perPid.size() > kMaxTrackedPids) {
        auto victim = st.perPid.end();
        for (auto it = st.perPid.begin(); it != st.perPid.end(); ++it) {
            if (victim == st.perPid.end() || it->second.lastActivityMs < victim->second.lastActivityMs)
                victim = it;
        }
        if (victim == st.perPid.end())
            break;
        st.perPid.erase(victim);
    }
}

void appendToBucket(PidBucket& bucket, StoredLine&& entry)
{
    if (bucket.lines.size() >= kMaxLinesPerBucket)
        bucket.lines.pop_front();
    bucket.lastActivityMs = std::max(bucket.lastActivityMs, entry.timestampMs);
    bucket.lines.push_back(std::move(entry));
}

// Moves any untagged lines near `crashTimestampMs` into `perPid[rendererPid]` so
// they belong exclusively to this crashing renderer and cannot bleed into other tabs.
void claimUntaggedLocked(State& st, qint64 rendererPid, qint64 crashTimestampMs)
{
    if (rendererPid <= 0 || st.untagged.empty())
        return;

    auto& bucket = st.perPid[rendererPid];
    bucket.lastActivityMs = std::max(bucket.lastActivityMs, crashTimestampMs);

    std::deque<StoredLine> remaining;
    for (auto& entry : st.untagged) {
        qint64 const delta = crashTimestampMs - entry.timestampMs;
        if (delta <= kClaimLookbackMs && delta >= -kClaimLookaheadMs)
            appendToBucket(bucket, std::move(entry));
        else
            remaining.push_back(std::move(entry));
    }
    st.untagged.swap(remaining);
    evictOldestPidLocked(st);
}

bool hasAnyStoredLinesLocked(State const& st)
{
    if (!st.untagged.empty())
        return true;
    for (auto const& kv : st.perPid) {
        if (!kv.second.lines.empty())
            return true;
    }
    return false;
}

} // namespace

qint64 nowMonotonicMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void setBuildInfo(
    QString const& ravelVersionLine,
    QString const& ravelBuildRev,
    QString const& engineDate,
    QString const& engineRev)
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.ravelVersionLine = ravelVersionLine.trimmed();
    st.ravelBuildRev = ravelBuildRev.trimmed();
    st.engineDate = engineDate.trimmed();
    st.engineRev = engineRev.trimmed();
}

BuildSnapshot currentBuildSnapshot()
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return BuildSnapshot {
        st.ravelVersionLine,
        st.ravelBuildRev,
        st.engineDate,
        st.engineRev,
    };
}

QString sanitizeUrlsInLine(QString const& line)
{
    return replaceUrlsInLine(stripAnsi(line), /*redactCompletely=*/false);
}

QString redactUrlsInLine(QString const& line)
{
    return replaceUrlsInLine(stripAnsi(line), /*redactCompletely=*/true);
}

QString sanitizeUrlForReport(QString const& rawUrl)
{
    QString trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};

    // Normalize WHATWG special schemes written with single slash or backslashes (e.g. https:/host, https:\\host\p).
    static auto const& specialSlashRe = *new QRegularExpression(
        QStringLiteral("^(https?|wss?|ftp):[/\\\\]+(.*)$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    if (auto const sm = specialSlashRe.match(trimmed); sm.hasMatch()) {
        QString rest = sm.captured(2);
        rest.replace(QLatin1Char('\\'), QLatin1Char('/'));
        trimmed = sm.captured(1).toLower() + QStringLiteral("://") + rest;
    } else if (trimmed.startsWith(QStringLiteral("file:\\"), Qt::CaseInsensitive)) {
        trimmed.replace(QLatin1Char('\\'), QLatin1Char('/'));
    }

    if (trimmed.startsWith(QStringLiteral("//")) && !trimmed.startsWith(QStringLiteral("///"))) {
        static auto const& protoRelRe = *new QRegularExpression(
            QStringLiteral("^//(?:[^/@\\s]+@)?(\\[[0-9A-Fa-f:.]+(?:%[^\\]]+)?\\]|[^/?#\\s:]+)(:\\d+)?"));
        if (auto const m = protoRelRe.match(trimmed); m.hasMatch())
            return QStringLiteral("//") + m.captured(1) + m.captured(2);
        return QStringLiteral("//");
    }

    QUrl const parsed(trimmed);
    if (parsed.isValid() && !parsed.scheme().isEmpty()) {
        QString const scheme = parsed.scheme().toLower();
        if (scheme == QStringLiteral("file"))
            return QStringLiteral("file:");
        if (scheme == QStringLiteral("data"))
            return QStringLiteral("data:");
        if (scheme == QStringLiteral("blob"))
            return QStringLiteral("blob:");
        if (scheme == QStringLiteral("about")) {
            // Strip any query/fragment from about: pages (e.g. about:blank).
            QString const name = parsed.path().section(QLatin1Char('/'), 0, 0);
            return name.isEmpty() ? QStringLiteral("about:") : (QStringLiteral("about:") + name);
        }
        if (!parsed.host().isEmpty()) {
            QUrl origin;
            origin.setScheme(scheme);
            origin.setHost(parsed.host());
            if (parsed.port() >= 0)
                origin.setPort(parsed.port());
            return origin.toString(QUrl::FullyEncoded);
        }
        return scheme + QLatin1Char(':');
    }

    // Fallback for malformed URL strings: extract scheme://host[:port] only, never paths or queries.
    static auto const& originFallbackRe = *new QRegularExpression(
        QStringLiteral("^([A-Za-z][A-Za-z0-9+.-]*)://(?:[^/@\\s]+@)?(\\[[0-9A-Fa-f:]+\\]|[^/?#\\s:]+)(:\\d+)?"));
    if (auto const m = originFallbackRe.match(trimmed); m.hasMatch()) {
        QString const scheme = m.captured(1).toLower();
        if (scheme == QStringLiteral("file"))
            return QStringLiteral("file:");
        return scheme + QStringLiteral("://") + m.captured(2) + m.captured(3);
    }
    static auto const& schemeOnlyRe = *new QRegularExpression(QStringLiteral("^([A-Za-z][A-Za-z0-9+.-]*):"));
    if (auto const m = schemeOnlyRe.match(trimmed); m.hasMatch())
        return m.captured(1).toLower() + QLatin1Char(':');
    return {};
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
    expireLocked(st, now);

    if (isJsConsoleLine(cleaned) || isCrossTabPageBanner(cleaned)) {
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
    if (taggedPid > 0) {
        auto& bucket = st.perPid[taggedPid];
        appendToBucket(bucket, StoredLine { now, sanitized });
        evictOldestPidLocked(st);
    } else {
        if (st.untagged.size() >= kMaxLinesPerBucket)
            st.untagged.pop_front();
        st.untagged.push_back(StoredLine { now, sanitized });
    }
}

void noteCrashedView(qint64 rendererPid, qint64 crashTimestampMs, bool /*sandboxedSession*/)
{
    if (rendererPid <= 0)
        return;
    qint64 const now = crashTimestampMs >= 0 ? crashTimestampMs : nowMonotonicMs();
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    expireLocked(st, now);
    auto& bucket = st.perPid[rendererPid];
    ++bucket.activeCrashedViews;
    bucket.lastActivityMs = std::max(bucket.lastActivityMs, now);
    claimUntaggedLocked(st, rendererPid, now);
}

void releaseCrashedView(qint64 rendererPid, qint64 crashTimestampMs, bool sandboxedSession)
{
    qint64 const now = crashTimestampMs >= 0 ? crashTimestampMs : nowMonotonicMs();
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    expireLocked(st, now);

    bool eraseBucket = false;
    if (rendererPid > 0) {
        if (auto it = st.perPid.find(rendererPid); it != st.perPid.end()) {
            if (it->second.activeCrashedViews > 0)
                --it->second.activeCrashedViews;
            if (it->second.activeCrashedViews <= 0) {
                st.perPid.erase(it);
                eraseBucket = true;
            }
        }
    }

    // Purge any still-untagged lines in the crash window when a Sandboxed view
    // releases, or when the last crashed view for this renderer closes/recovers.
    if ((sandboxedSession || eraseBucket) && crashTimestampMs >= 0) {
        std::deque<StoredLine> remaining;
        for (auto& entry : st.untagged) {
            qint64 const delta = now - entry.timestampMs;
            if (delta <= kPurgeWindowMs && delta >= -kPurgeWindowMs)
                continue;
            remaining.push_back(std::move(entry));
        }
        st.untagged.swap(remaining);
    }
}

void purgeProcess(qint64 rendererPid)
{
    if (rendererPid <= 0)
        return;
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.perPid.erase(rendererPid);
}

void expireOldEntries(qint64 nowMs)
{
    qint64 const ref = nowMs >= 0 ? nowMs : nowMonotonicMs();
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    expireLocked(st, ref);
}

QStringList recentCrashLinesForPid(qint64 rendererPid, qint64 crashTimestampMs, int windowMs)
{
    qint64 const refMs = crashTimestampMs >= 0 ? crashTimestampMs : nowMonotonicMs();
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    expireLocked(st, refMs);

    QStringList matched;
    if (rendererPid > 0) {
        // Claim any newly flushed untagged lines for this crashing renderer so
        // they cannot bleed to another tab crashing later.
        claimUntaggedLocked(st, rendererPid, refMs);
        if (auto it = st.perPid.find(rendererPid); it != st.perPid.end()) {
            for (auto const& entry : it->second.lines) {
                qint64 const delta = refMs - entry.timestampMs;
                if (delta > windowMs || delta < -5000)
                    continue;
                matched.append(entry.text);
            }
        }
    } else {
        for (auto const& entry : st.untagged) {
            qint64 const delta = refMs - entry.timestampMs;
            if (delta > windowMs || delta < -5000)
                continue;
            matched.append(entry.text);
        }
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
    QString ravelRev;
    QString engineDate;
    QString engineRev;
    {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mutex);
        ravelLine = st.ravelVersionLine;
        ravelRev = st.ravelBuildRev;
        engineDate = st.engineDate;
        engineRev = st.engineRev;
    }

    QString ravelText = ravelLine.isEmpty() ? QStringLiteral("unknown") : ravelLine;
    if (!ravelRev.isEmpty() && !ravelText.contains(ravelRev))
        ravelText += QStringLiteral(" (rev %1)").arg(ravelRev);

    QStringList out;
    out.append(QStringLiteral("Ravel: %1").arg(ravelText));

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
    if (::pipe2(pipeFds, O_CLOEXEC | O_NONBLOCK) != 0) {
        g_installed.store(false);
        return;
    }

    // Write end (fd 2) must stay blocking so normal stderr writers never fail with EAGAIN,
    // while read end stays O_NONBLOCK so the fatal signal drain handler can never block.
    int const wFlags = ::fcntl(pipeFds[1], F_GETFL, 0);
    if (wFlags >= 0)
        (void)::fcntl(pipeFds[1], F_SETFL, wFlags & ~O_NONBLOCK);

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

    g_pipeReadFd.store(pipeFds[0], std::memory_order_release);
    g_origStderrFd.store(origStderr, std::memory_order_release);
    HostEnvironment::rememberOriginalStderrFd(origStderr);
    installFatalSignalDrainHandlers();
    (void)std::atexit(stopRecordingAtExit);

    int const readFd = pipeFds[0];
    std::thread([readFd, origStderr]() {
        g_readerTid.store(currentTid(), std::memory_order_release);
        char buf[4096];
        std::string pending;
        pending.reserve(512);
        for (;;) {
            // Zero wakeups when idle & buffer is empty; periodic 5 s expiry sweep while
            // any diagnostic lines are retained so entries expire even with silent stderr.
            int pollTimeoutMs = -1;
            {
                auto& st = state();
                std::lock_guard<std::mutex> lock(st.mutex);
                if (hasAnyStoredLinesLocked(st))
                    pollTimeoutMs = 5000;
            }
            struct pollfd pfd {};
            pfd.fd = readFd;
            pfd.events = POLLIN;
            int const prc = ::poll(&pfd, 1, pollTimeoutMs);
            if (prc < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (prc == 0) {
                expireOldEntries();
                continue;
            }

            bool eof = false;
            for (;;) {
                g_readerInFlight.store(1, std::memory_order_release);
                ssize_t const n = ::read(readFd, buf, sizeof(buf));
                if (n > 0) {
                    writeAll(origStderr, buf, static_cast<size_t>(n));
                    g_readerInFlight.store(0, std::memory_order_release);
                    for (ssize_t i = 0; i < n; ++i) {
                        char const ch = buf[i];
                        if (ch == '\n') {
                            if (!pending.empty()) {
                                recordFromReader(pending);
                                pending.clear();
                            }
                        } else if (pending.size() < kMaxLineBytes) {
                            pending.push_back(ch);
                        }
                    }
                    continue;
                }
                g_readerInFlight.store(0, std::memory_order_release);
                if (n == 0) {
                    eof = true;
                    break;
                }
                if (errno == EINTR)
                    continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    break;
                eof = true;
                break;
            }
            if (eof)
                break;
        }
        if (!pending.empty())
            recordFromReader(pending);
        g_pipeReadFd.store(-1, std::memory_order_release);
        g_origStderrFd.store(-1, std::memory_order_release);
        ::close(readFd);
        ::close(origStderr);
    }).detach();
}

void resetForTesting()
{
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.perPid.clear();
    st.untagged.clear();
    st.continuationRemaining = 0;
    st.continuationPid = 0;
    st.continuationLastMs = 0;
}

} // namespace Ravel::CrashDiagnostics
