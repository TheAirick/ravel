#include "ipc/ShellHandoff.h"

#include "config/RavelConfig.h"
#include "engine/StringUtils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace Ravel {

namespace {

// A running Ravel's answer when it didn't get to read the request in time: it did nothing with it.
constexpr char kReadTimeoutError[] = "handoff read timeout";

bool set_nonblocking_cloexec(int fd)
{
    int const flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return false;
    int const fdFlags = ::fcntl(fd, F_GETFD, 0);
    if (fdFlags < 0 || ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) < 0)
        return false;
    return true;
}

bool make_sockaddr_un(QString const& socketPath, sockaddr_un& outAddr, QString* outError)
{
    QByteArray const utf8 = QFile::encodeName(socketPath);
    if (utf8.isEmpty() || !socketPath.startsWith(QLatin1Char('/'))) {
        if (outError)
            *outError = QStringLiteral("socket path must be an absolute path");
        return false;
    }
    if (static_cast<size_t>(utf8.size()) >= sizeof(outAddr.sun_path)) {
        if (outError)
            *outError = QStringLiteral("socket path exceeds Unix sockaddr_un limit");
        return false;
    }
    std::memset(&outAddr, 0, sizeof(outAddr));
    outAddr.sun_family = AF_UNIX;
    std::memcpy(outAddr.sun_path, utf8.constData(), static_cast<size_t>(utf8.size()));
    outAddr.sun_path[utf8.size()] = '\0';
    return true;
}

bool ensure_private_socket_dir(QString const& socketPath, QString* outError)
{
    QFileInfo const info(socketPath);
    QString const parentDir = info.absolutePath();
    if (parentDir.isEmpty() || parentDir == QStringLiteral("/")) {
        if (outError)
            *outError = QStringLiteral("invalid socket parent directory");
        return false;
    }

    QByteArray const parentUtf8 = QFile::encodeName(parentDir);
    struct stat st {};
    bool createdDir = false;
    if (::lstat(parentUtf8.constData(), &st) != 0) {
        if (errno != ENOENT) {
            if (outError)
                *outError = QStringLiteral("failed to stat socket directory: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
            return false;
        }
        if (!QDir().mkpath(parentDir)) {
            if (outError)
                *outError = QStringLiteral("failed to create socket directory");
            return false;
        }
        createdDir = true;
        if (::lstat(parentUtf8.constData(), &st) != 0) {
            if (outError)
                *outError = QStringLiteral("failed to stat created socket directory");
            return false;
        }
    }

    if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        if (outError)
            *outError = QStringLiteral("socket parent path is not a real directory");
        return false;
    }
    if (st.st_uid != ::geteuid()) {
        if (outError)
            *outError = QStringLiteral("socket parent directory is not owned by current user");
        return false;
    }

    if ((st.st_mode & 0777) != 0700) {
        // Only chmod a directory we just created; NEVER mutate permissions on an existing
        // directory (such as $HOME if someone passes `--handoff-socket ~/x.sock`).
        if (!createdDir) {
            if (outError) {
                *outError = QStringLiteral("refusing to use existing socket directory with insecure permissions %1 (expected 0700)")
                                .arg(QString::number(st.st_mode & 0777, 8).rightJustified(4, QLatin1Char('0')));
            }
            return false;
        }
        if (::chmod(parentUtf8.constData(), 0700) != 0) {
            if (outError)
                *outError = QStringLiteral("failed to set 0700 permissions on created socket directory");
            return false;
        }
        struct stat recheck {};
        if (::lstat(parentUtf8.constData(), &recheck) != 0
            || S_ISLNK(recheck.st_mode)
            || !S_ISDIR(recheck.st_mode)
            || recheck.st_uid != ::geteuid()
            || (recheck.st_mode & 0777) != 0700) {
            if (outError)
                *outError = QStringLiteral("socket directory permissions could not be locked to 0700");
            return false;
        }
    }

    return true;
}

bool is_live_peer_at(sockaddr_un const& addr)
{
    int const probeFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (probeFd < 0)
        return false;

    int const rc = ::connect(probeFd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr));
    int const err = errno;
    ::close(probeFd);

    if (rc == 0)
        return true;
    return err == EINPROGRESS || err == EAGAIN;
}

bool is_valid_port_prefix(QString const& afterColon)
{
    if (afterColon.isEmpty())
        return false;
    qsizetype end = 0;
    while (end < afterColon.size()) {
        QChar const ch = afterColon.at(end);
        if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char('#'))
            break;
        if (!ch.isDigit())
            return false;
        ++end;
    }
    if (end == 0 || end > 5)
        return false;
    bool ok = false;
    int const port = afterColon.left(end).toInt(&ok);
    return ok && port >= 1 && port <= 65535;
}

// The time limit of one whole exchange, with one notice when it takes long.
class ExchangeClock {
public:
    ExchangeClock(int timeoutMs, std::function<void()> const& onSlow)
        : m_end(Clock::now() + std::chrono::milliseconds(timeoutMs))
        , m_slowAt(Clock::now() + std::chrono::milliseconds(ShellHandoff::kSlowAnswerMs))
        , m_onSlow(onSlow)
    {
    }

    // Waits until `fd` is ready for `events`; false when the time is up.
    bool waitFor(int fd, short events)
    {
        while (true) {
            auto const now = Clock::now();
            if (m_onSlow && now >= m_slowAt) {
                m_onSlow();
                m_onSlow = {};
            }
            auto const until = m_onSlow ? std::min(m_end, m_slowAt) : m_end;
            auto const left = std::chrono::ceil<std::chrono::milliseconds>(until - now).count();
            struct pollfd pfd {};
            pfd.fd = fd;
            pfd.events = events;
            int const rc = ::poll(&pfd, 1, static_cast<int>(std::max<long long>(left, 0)));
            if (rc > 0)
                return true;
            if (rc < 0 && errno != EINTR)
                return false;
            if (Clock::now() >= m_end)
                return false;
        }
    }

private:
    using Clock = std::chrono::steady_clock;
    Clock::time_point m_end;
    Clock::time_point m_slowAt;
    std::function<void()> m_onSlow;
};

bool write_all(int fd, QByteArray const& payload, ExchangeClock& clock)
{
    qsizetype offset = 0;
    while (offset < payload.size()) {
        if (!clock.waitFor(fd, POLLOUT))
            return false;
        ssize_t const written = ::send(
            fd,
            payload.constData() + offset,
            static_cast<size_t>(payload.size() - offset),
            MSG_NOSIGNAL);
        if (written < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return false;
        }
        offset += static_cast<qsizetype>(written);
    }
    return true;
}

enum class ReadLine {
    Got,
    NothingYet,
    Closed,
};

// Takes what has arrived, without waiting.
ReadLine read_line_now(int fd, QByteArray& line, size_t maxBytes)
{
    char chunk[512];
    while (static_cast<size_t>(line.size()) <= maxBytes) {
        ssize_t const n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return (errno == EAGAIN || errno == EWOULDBLOCK) ? ReadLine::NothingYet : ReadLine::Closed;
        }
        if (n == 0)
            return line.isEmpty() ? ReadLine::Closed : ReadLine::Got;
        line.append(chunk, static_cast<qsizetype>(n));
        qsizetype const nl = line.indexOf('\n');
        if (nl >= 0) {
            line.truncate(nl);
            return ReadLine::Got;
        }
    }
    return ReadLine::Closed;
}

}

ShellHandoff::ShellHandoff(QObject* parent)
    : QObject(parent)
{
}

ShellHandoff::~ShellHandoff()
{
    stop();
}

QString ShellHandoff::defaultSocketPath()
{
    QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (runtimeDir.isEmpty() || !runtimeDir.startsWith(QLatin1Char('/')))
        return {};
    return QDir(runtimeDir).filePath(QStringLiteral("ravel/shell-handoff.sock"));
}

bool ShellHandoff::isSafeAction(QString const& action)
{
    return action == QStringLiteral("peek") || action == QStringLiteral("open")
        || action == QStringLiteral("raise") || action == QStringLiteral("pip_status")
        || action == QStringLiteral("pip_enter") || action == QStringLiteral("pip_exit")
        || action == QStringLiteral("pip_toggle");
}

bool ShellHandoff::validateHandoffUrl(QString const& rawUrl, QString& outNormalizedUrl, QString* outError)
{
    outNormalizedUrl.clear();

    // Reject control characters anywhere in raw input before trimming.
    for (QChar const ch : rawUrl) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7F) {
            if (outError)
                *outError = QStringLiteral("URL contains disallowed control characters");
            return false;
        }
    }

    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return true;

    // Never allow local filesystem paths over external IPC handoff.
    if (trimmed.startsWith(QLatin1Char('/')) || trimmed.startsWith(QLatin1Char('\\'))) {
        if (outError)
            *outError = QStringLiteral("local filesystem paths are not allowed over handoff IPC");
        return false;
    }

    // Inspect any ':' before '/', '?', '#' to distinguish explicit schemes from host:port.
    qsizetype const firstSep = [&]() -> qsizetype {
        qsizetype pos = trimmed.size();
        for (char sep : { '/', '?', '#' }) {
            qsizetype const idx = trimmed.indexOf(QLatin1Char(sep));
            if (idx >= 0 && idx < pos)
                pos = idx;
        }
        return pos;
    }();
    qsizetype const colonIdx = trimmed.indexOf(QLatin1Char(':'));
    bool hasExplicitScheme = false;
    if (colonIdx >= 0 && colonIdx < firstSep) {
        QString const beforeColon = trimmed.left(colonIdx);
        QString const afterColon = trimmed.mid(colonIdx + 1);
        QString const lowerPrefix = beforeColon.toLower();

        if (lowerPrefix == QStringLiteral("http") || lowerPrefix == QStringLiteral("https")) {
            hasExplicitScheme = true;
            if (!afterColon.startsWith(QStringLiteral("//"))) {
                if (outError)
                    *outError = QStringLiteral("HTTP(S) URL must include '//'");
                return false;
            }
        } else if (is_valid_port_prefix(afterColon)) {
            // host:port such as localhost:8080 or example.com:8443 — safe to normalize via parse_user_url.
            hasExplicitScheme = false;
        } else {
            if (outError)
                *outError = QStringLiteral("disallowed URL scheme '%1:'").arg(lowerPrefix);
            return false;
        }
    }

    if (auto parsed = parse_user_url(trimmed); parsed.has_value()) {
        QString const scheme = qstring_from_ak_string(parsed->scheme()).toLower();
        bool const schemeIsHttp = (scheme == QStringLiteral("http") || scheme == QStringLiteral("https"));
        if (!schemeIsHttp) {
            if (outError)
                *outError = QStringLiteral("only http:// and https:// URLs are allowed");
            return false;
        }
        if (!parsed->host().has_value()) {
            if (outError)
                *outError = QStringLiteral("URL must include a valid host");
            return false;
        }
        outNormalizedUrl = qstring_from_ak_string(parsed->serialize());
        return true;
    }

    if (hasExplicitScheme) {
        if (outError)
            *outError = QStringLiteral("malformed HTTP(S) URL");
        return false;
    }

    // Safe normalized search fallback for plain search text without an explicit unsafe scheme.
    QByteArray const encodedQuery = QUrl::toPercentEncoding(trimmed);
    QString searchTemplate = RavelConfig::instance()->searchUrlTemplate();
    if (!searchTemplate.contains(QStringLiteral("%s")))
        searchTemplate = QStringLiteral("https://duckduckgo.com/?q=%s");
    outNormalizedUrl = searchTemplate.replace(QStringLiteral("%s"), QString::fromLatin1(encodedQuery));
    return true;
}

bool ShellHandoff::parseRequestLine(QByteArray const& line, ParsedRequest& outRequest, QString* outError)
{
    outRequest = {};
    if (static_cast<size_t>(line.size()) > kMaxPayloadBytes) {
        if (outError)
            *outError = QStringLiteral("handoff payload exceeds 160 KiB limit");
        return false;
    }

    QByteArray const trimmed = line.trimmed();
    if (trimmed.isEmpty()) {
        if (outError)
            *outError = QStringLiteral("empty handoff payload");
        return false;
    }

    QJsonParseError parseErr {};
    QJsonDocument const doc = QJsonDocument::fromJson(trimmed, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (outError)
            *outError = QStringLiteral("invalid handoff JSON payload");
        return false;
    }

    QJsonObject const obj = doc.object();
    QJsonValue const actionVal = obj.value(QStringLiteral("action"));
    if (!actionVal.isString()) {
        if (outError)
            *outError = QStringLiteral("missing string 'action' field");
        return false;
    }
    QString const action = actionVal.toString();
    if (!isSafeAction(action)) {
        if (outError)
            *outError = QStringLiteral("unsupported handoff action '%1'").arg(action);
        return false;
    }

    if (action.startsWith(QStringLiteral("pip_"))) {
        auto reject = [outError](QString const& reason) {
            if (outError)
                *outError = reason;
            return false;
        };
        bool const canEnter = action == QStringLiteral("pip_enter") || action == QStringLiteral("pip_toggle");
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (it.key() == QStringLiteral("action"))
                continue;
            if (canEnter && it.key() == QStringLiteral("rect"))
                continue;
            if (!canEnter || (it.key() != QStringLiteral("external_dock") && it.key() != QStringLiteral("no_focus")))
                return reject(QStringLiteral("Unexpected field for %1").arg(action));
            if (!it.value().isBool())
                return reject(QStringLiteral("%1 must be true or false").arg(it.key()));
        }
        PipOptions options;
        auto const rect = obj.value(QStringLiteral("rect"));
        options.externallyDocked = obj.value(QStringLiteral("external_dock")).toBool(!rect.isUndefined());
        options.noFocus = obj.value(QStringLiteral("no_focus")).toBool(options.externallyDocked);
        if (!rect.isUndefined()) {
            if (!options.externallyDocked)
                return reject(QStringLiteral("A rectangle requires external docking"));
            auto const fields = rect.toObject();
            // toInt returns the sentinel for non-numbers, fractions and overflow.
            int const x = fields.value(QStringLiteral("x")).toInt(32769);
            int const y = fields.value(QStringLiteral("y")).toInt(32769);
            int const w = fields.value(QStringLiteral("w")).toInt();
            int const h = fields.value(QStringLiteral("h")).toInt();
            if (fields.size() != 4 || x < -32768 || x > 32768 || y < -32768 || y > 32768
                || w < 280 || w > 7680 || h < 158 || h > 4320)
                return reject(QStringLiteral("rect needs integer x and y from -32768 to 32768, w from 280 to 7680 and h from 158 to 4320"));
            options.rect = QRect(x, y, w, h);
        }
        outRequest.action = action;
        outRequest.pip = options;
        return true;
    }

    QString rawUrl;
    if (obj.contains(QStringLiteral("url"))) {
        QJsonValue const urlVal = obj.value(QStringLiteral("url"));
        if (!urlVal.isString()) {
            if (outError)
                *outError = QStringLiteral("'url' field must be a string");
            return false;
        }
        rawUrl = urlVal.toString();
    }

    // `raise` (a second launch with no URL, RAV-56) only brings the running window forward.
    if (action == QStringLiteral("raise") && !rawUrl.isEmpty()) {
        if (outError)
            *outError = QStringLiteral("'raise' does not take a url");
        return false;
    }

    QString normalizedUrl;
    QString urlErr;
    if (!validateHandoffUrl(rawUrl, normalizedUrl, &urlErr)) {
        if (outError)
            *outError = urlErr;
        return false;
    }

    outRequest.action = action;
    outRequest.normalizedUrl = normalizedUrl;
    return true;
}

QByteArray ShellHandoff::serializeRequestLine(QString const& action, QString const& url)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("action"), action);
    if (!action.startsWith(QStringLiteral("pip_")) || !url.isEmpty())
        obj.insert(QStringLiteral("url"), url);
    QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    bytes.append('\n');
    return bytes;
}

ShellHandoff::SendStatus ShellHandoff::sendRequest(
    QString const& socketPath,
    QString const& action,
    QString const& url,
    QString* outError,
    int timeoutMs,
    std::function<void()> const& onSlow)
{
    if (!isSafeAction(action)) {
        if (outError)
            *outError = QStringLiteral("unsupported handoff action '%1'").arg(action);
        return SendStatus::Rejected;
    }

    // RAV-57 M3: the 160 KiB limit is the handoff channel's, so it only applies once a running
    // Ravel is found below. With none running, the caller opens the (long) URL itself.
    QByteArray const payload = serializeRequestLine(action, url);

    sockaddr_un addr {};
    if (!make_sockaddr_un(socketPath, addr, outError))
        return SendStatus::NoRunningInstance;

    // Verify existing socket path is a real socket owned by current user before connecting.
    QByteArray const pathUtf8 = QFile::encodeName(socketPath);
    struct stat st {};
    if (::lstat(pathUtf8.constData(), &st) != 0)
        return SendStatus::NoRunningInstance;
    if (S_ISLNK(st.st_mode) || !S_ISSOCK(st.st_mode) || st.st_uid != ::geteuid()) {
        if (outError)
            *outError = QStringLiteral("refusing to connect to insecure handoff socket");
        return SendStatus::NoRunningInstance;
    }

    int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return SendStatus::NoRunningInstance;

    ExchangeClock clock(timeoutMs, onSlow);
    int rc = ::connect(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr));
    if (rc < 0 && errno == EAGAIN) {
        // It is there, with more launches waiting in line than fit.
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("too many launches are waiting for the running instance");
        return SendStatus::PeerError;
    }
    if (rc < 0 && errno == EINPROGRESS) {
        if (clock.waitFor(fd, POLLOUT)) {
            int soErr = 0;
            socklen_t len = sizeof(soErr);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len) == 0 && soErr == 0)
                rc = 0;
        }
    }
    if (rc < 0) {
        ::close(fd);
        return SendStatus::NoRunningInstance;
    }

    if (static_cast<size_t>(payload.size()) > kMaxPayloadBytes) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("the link is too long to pass to the Ravel that is already running "
                                       "(over 160 KiB); open it from that window, or close Ravel and open it again");
        return SendStatus::Rejected;
    }

    if (!write_all(fd, payload, clock)) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("timed out or failed writing to running instance handoff socket");
        return SendStatus::PeerError;
    }

    QByteArray replyLine;
    auto got = ReadLine::NothingYet;
    while (got == ReadLine::NothingYet && clock.waitFor(fd, POLLIN))
        got = read_line_now(fd, replyLine, 4096);
    if (got == ReadLine::NothingYet) {
        // Time is up. Hang up first and only then look once more: an answer sent before this is
        // still read here, and one sent after it fails there, so both sides agree on what happened.
        ::shutdown(fd, SHUT_RDWR);
        got = read_line_now(fd, replyLine, 4096);
    }
    ::close(fd);
    if (got != ReadLine::Got) {
        if (outError)
            *outError = QStringLiteral("timed out or disconnected reading response from running instance");
        return SendStatus::PeerError;
    }

    QJsonParseError parseErr {};
    QJsonDocument const replyDoc = QJsonDocument::fromJson(replyLine.trimmed(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !replyDoc.isObject()) {
        if (outError)
            *outError = QStringLiteral("invalid response from running instance");
        return SendStatus::Rejected;
    }

    QJsonObject const replyObj = replyDoc.object();
    if (replyObj.value(QStringLiteral("ok")).toBool(false))
        return SendStatus::Accepted;

    QString const error = replyObj.value(QStringLiteral("error")).toString(QStringLiteral("handoff rejected"));
    if (outError)
        *outError = error;
    return error == QLatin1String(kReadTimeoutError) ? SendStatus::PeerError : SendStatus::Rejected;
}

int ShellHandoff::claimInstanceLock(QString const& socketPath, bool* outHeldByOther, QString* outError)
{
    if (outHeldByOther)
        *outHeldByOther = false;
    if (socketPath.isEmpty() || !ensure_private_socket_dir(socketPath, outError))
        return -1;
    QByteArray const lockPath = QFile::encodeName(QFileInfo(socketPath).dir().filePath(QStringLiteral("shell.lock")));
    int const fd = ::open(lockPath.constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (outError)
            *outError = QStringLiteral("cannot open instance lock: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return -1;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int const lockErr = errno;
        ::close(fd);
        if (lockErr == EWOULDBLOCK) {
            if (outHeldByOther)
                *outHeldByOther = true;
            if (outError)
                *outError = QStringLiteral("another ravel-shell instance is starting or running");
        } else if (outError) {
            *outError = QStringLiteral("cannot lock instance lock: %1").arg(QString::fromLocal8Bit(std::strerror(lockErr)));
        }
        return -1;
    }
    return fd;
}

ShellHandoff::LaunchOutcome ShellHandoff::handOverOrClaim(QString const& socketPath, LaunchRequest const& request,
    bool mayWait, int patienceMs, std::function<void()> const& onSlow)
{
    using Clock = std::chrono::steady_clock;
    using Kind = LaunchOutcome::Kind;
    auto const start = Clock::now();
    auto const passedMs = [&]() {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
    };
    bool saidSlow = false;
    LaunchOutcome out;
    while (true) {
        auto status = SendStatus::NoRunningInstance;
        out.error.clear();
        if (request)
            status = request(std::max(patienceMs - passedMs(), 1), &out.error);
        if (status == SendStatus::Accepted) {
            out.kind = Kind::HandedOver;
            return out;
        }
        if (status == SendStatus::Rejected) {
            out.kind = Kind::Rejected;
            return out;
        }
        if (status == SendStatus::NoRunningInstance) {
            // Its socket only appears once its window is up, so the lock says whether one is starting.
            bool heldByOther = false;
            out.lockFd = claimInstanceLock(socketPath, &heldByOther, &out.error);
            if (out.lockFd >= 0 || !heldByOther) {
                out.kind = Kind::StartHere;
                return out;
            }
            if (!mayWait) {
                out.kind = Kind::InUse;
                return out;
            }
        }
        if (passedMs() >= patienceMs) {
            out.kind = Kind::GaveUp;
            return out;
        }
        out.waited = true;
        if (!saidSlow && onSlow && passedMs() >= kSlowAnswerMs) {
            saidSlow = true;
            onSlow();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

bool ShellHandoff::startListening(QString const& socketPath, QString* outError, bool* outAlreadyRunning)
{
    if (outAlreadyRunning)
        *outAlreadyRunning = false;

    stop();

    sockaddr_un addr {};
    if (!make_sockaddr_un(socketPath, addr, outError))
        return false;

    if (!ensure_private_socket_dir(socketPath, outError))
        return false;

    QByteArray const pathUtf8 = QFile::encodeName(socketPath);
    struct stat existingSt {};
    if (::lstat(pathUtf8.constData(), &existingSt) == 0) {
        if (S_ISLNK(existingSt.st_mode) || !S_ISSOCK(existingSt.st_mode)) {
            if (outError)
                *outError = QStringLiteral("refusing to overwrite non-socket file at handoff path");
            return false;
        }
        if (existingSt.st_uid != ::geteuid()) {
            if (outError)
                *outError = QStringLiteral("refusing to touch handoff socket owned by another user");
            return false;
        }
        if (is_live_peer_at(addr)) {
            if (outAlreadyRunning)
                *outAlreadyRunning = true;
            if (outError)
                *outError = QStringLiteral("another ravel-shell instance is already listening");
            return false;
        }
        // Connect-test confirmed the socket is stale; safe to unlink.
        if (::unlink(pathUtf8.constData()) != 0 && errno != ENOENT) {
            if (outError)
                *outError = QStringLiteral("failed to remove stale handoff socket");
            return false;
        }
    }

    int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (outError)
            *outError = QStringLiteral("failed to create Unix domain socket");
        return false;
    }

    if (::bind(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0) {
        int const bindErr = errno;
        ::close(fd);
        if (bindErr == EADDRINUSE && is_live_peer_at(addr)) {
            if (outAlreadyRunning)
                *outAlreadyRunning = true;
            if (outError)
                *outError = QStringLiteral("another ravel-shell instance bound the socket concurrently");
        } else if (outError) {
            *outError = QStringLiteral("failed to bind handoff socket: %1").arg(QString::fromLocal8Bit(std::strerror(bindErr)));
        }
        return false;
    }

    if (::chmod(pathUtf8.constData(), 0600) != 0) {
        ::close(fd);
        ::unlink(pathUtf8.constData());
        if (outError)
            *outError = QStringLiteral("failed to lock handoff socket permissions to 0600");
        return false;
    }

    if (::listen(fd, 16) != 0) {
        ::close(fd);
        ::unlink(pathUtf8.constData());
        if (outError)
            *outError = QStringLiteral("failed to listen on handoff socket");
        return false;
    }

    struct stat boundSt {};
    if (::lstat(pathUtf8.constData(), &boundSt) == 0) {
        m_boundDev = boundSt.st_dev;
        m_boundIno = boundSt.st_ino;
        m_hasBoundStat = true;
    } else {
        m_hasBoundStat = false;
    }

    m_listenFd = fd;
    m_boundPath = socketPath;
    m_acceptNotifier = new QSocketNotifier(m_listenFd, QSocketNotifier::Read, this);
    connect(m_acceptNotifier, &QSocketNotifier::activated, this, &ShellHandoff::handleNewConnection);
    return true;
}

void ShellHandoff::stop()
{
    while (!m_clients.empty())
        destroyClient(m_clients.back());

    if (m_acceptNotifier) {
        m_acceptNotifier->setEnabled(false);
        delete m_acceptNotifier;
        m_acceptNotifier = nullptr;
    }

    if (m_listenFd >= 0) {
        ::close(m_listenFd);
        m_listenFd = -1;
    }

    if (!m_boundPath.isEmpty()) {
        QByteArray const pathUtf8 = QFile::encodeName(m_boundPath);
        struct stat st {};
        if (::lstat(pathUtf8.constData(), &st) == 0
            && S_ISSOCK(st.st_mode)
            && st.st_uid == ::geteuid()
            && (!m_hasBoundStat || (st.st_dev == m_boundDev && st.st_ino == m_boundIno))) {
            ::unlink(pathUtf8.constData());
        }
        m_boundPath.clear();
        m_hasBoundStat = false;
    }
}

void ShellHandoff::handleNewConnection()
{
    while (m_listenFd >= 0) {
        int const clientFd = ::accept(m_listenFd, nullptr, nullptr);
        if (clientFd < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (!set_nonblocking_cloexec(clientFd)) {
            ::close(clientFd);
            continue;
        }
        // Cap concurrent pending handoff clients to avoid resource exhaustion.
        if (m_clients.size() >= 16) {
            ::close(clientFd);
            continue;
        }

        auto* client = new PendingClient;
        client->fd = clientFd;
        client->notifier = new QSocketNotifier(clientFd, QSocketNotifier::Read, this);
        client->timeoutTimer = new QTimer(this);
        client->timeoutTimer->setSingleShot(true);
        client->timeoutTimer->setInterval(kDefaultServerClientReadTimeoutMs);

        m_clients.push_back(client);

        connect(client->notifier, &QSocketNotifier::activated, this, [this, client]() {
            handleClientReadable(client);
        });
        connect(client->timeoutTimer, &QTimer::timeout, this, [this, client]() {
            // After a busy spell the request can be here already, only not read yet (RAV-252).
            if (!handleClientReadable(client))
                finishClient(client, false, QLatin1String(kReadTimeoutError));
        });
        client->timeoutTimer->start();
    }
}

bool ShellHandoff::handleClientReadable(PendingClient* client)
{
    if (!client || client->fd < 0)
        return true;

    char chunk[16384];
    while (true) {
        ssize_t const n = ::recv(client->fd, chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            destroyClient(client);
            return true;
        }
        if (n == 0) {
            // Peer closed write side; process whatever we buffered.
            if (client->buffer.isEmpty()) {
                destroyClient(client);
                return true;
            }
            break;
        }
        client->buffer.append(chunk, static_cast<qsizetype>(n));
        bool const chunkHasNewline = std::memchr(chunk, '\n', static_cast<size_t>(n)) != nullptr;
        if (static_cast<size_t>(client->buffer.size()) > kMaxPayloadBytes + 1) {
            finishClient(client, false, QStringLiteral("handoff payload exceeds 160 KiB limit"));
            return true;
        }
        if (chunkHasNewline)
            break;
    }

    qsizetype const nl = client->buffer.indexOf('\n');
    if (nl < 0) {
        // Wait for newline unless EOF was reached (detected via non-empty buffer after 0-byte read).
        char peekByte = 0;
        ssize_t const peekRc = ::recv(client->fd, &peekByte, 1, MSG_PEEK);
        if (peekRc != 0)
            return false;
    }

    QByteArray line = (nl >= 0) ? client->buffer.left(nl) : client->buffer;
    ParsedRequest req;
    QString err;
    if (!parseRequestLine(line, req, &err)) {
        finishClient(client, false, err);
        return true;
    }

    if (req.action.startsWith(QStringLiteral("pip_"))) {
        if (!m_pipHandler) {
            finishClient(client, false, QStringLiteral("Picture-in-Picture is unavailable"));
            return true;
        }
        client->timeoutTimer->stop();
        client->notifier->setEnabled(false);
        finishClient(client, m_pipHandler(req.action, req.pip));
        return true;
    }

    // Answer first, act second, and don't act for a launch that has given up: it told its user that
    // nothing was opened, and they may already have tried again (RAV-252).
    if (finishClient(client, true, QString()))
        emit requestReceived(req.action, req.normalizedUrl);
    return true;
}

bool ShellHandoff::finishClient(PendingClient* client, bool ok, QString const& errorMessage)
{
    QJsonObject reply;
    reply.insert(QStringLiteral("ok"), ok);
    if (!ok && !errorMessage.isEmpty())
        reply.insert(QStringLiteral("error"), errorMessage);
    return finishClient(client, reply);
}

bool ShellHandoff::finishClient(PendingClient* client, QJsonObject const& reply)
{
    if (!client)
        return false;
    bool sent = false;
    if (client->fd >= 0) {
        QByteArray const bytes = QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n';
        sent = ::send(client->fd, bytes.constData(), static_cast<size_t>(bytes.size()), MSG_NOSIGNAL) == bytes.size();
    }
    destroyClient(client);
    return sent;
}

void ShellHandoff::destroyClient(PendingClient* client)
{
    if (!client)
        return;
    auto it = std::find(m_clients.begin(), m_clients.end(), client);
    if (it != m_clients.end())
        m_clients.erase(it);

    if (client->timeoutTimer) {
        client->timeoutTimer->stop();
        delete client->timeoutTimer;
        client->timeoutTimer = nullptr;
    }
    if (client->notifier) {
        client->notifier->setEnabled(false);
        delete client->notifier;
        client->notifier = nullptr;
    }
    if (client->fd >= 0) {
        ::close(client->fd);
        client->fd = -1;
    }
    delete client;
}

}
