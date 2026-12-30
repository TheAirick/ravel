#include "ipc/ShellHandoff.h"

#include "config/ProblemReport.h"
#include "config/RavelConfig.h"
#include "engine/StringUtils.h"
#include "ipc/UnixSocketHelpers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QGuiApplication>
#include <QScreen>
#include <QRegion>
#include <QScopeGuard>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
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
    , m_listener(std::make_unique<UnixSocket::Listener>())
{
}

ShellHandoff::~ShellHandoff()
{
    stop();
}

QString ShellHandoff::defaultSocketPath()
{
    QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!UnixSocket::privateRuntime(runtimeDir))
        return {};
    return QDir(runtimeDir).filePath(QStringLiteral("ravel/shell-handoff.sock"));
}

bool ShellHandoff::isSafeAction(QString const& action)
{
    return action == QStringLiteral("peek") || action == QStringLiteral("open")
        || action == QStringLiteral("report_problem")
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

    // Never allow local filesystem paths or home/relative paths over external IPC handoff (ROUTE-01).
    if (trimmed.startsWith(QLatin1Char('/'))
        || trimmed.startsWith(QLatin1Char('\\'))
        || trimmed == QStringLiteral("~")
        || trimmed.startsWith(QStringLiteral("~/"))
        || trimmed.startsWith(QStringLiteral("./"))
        || trimmed.startsWith(QStringLiteral("../"))) {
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
    QString const rawAuthority = trimmed.left(firstSep);
    if (!rawAuthority.contains(QStringLiteral("://")) && rawAuthority.contains(QLatin1Char('@'))) {
        if (outError)
            *outError = QStringLiteral("schemeless userinfo URLs are not allowed over handoff IPC");
        return false;
    }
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

    // Safe normalized search fallback for plain search text without an explicit unsafe scheme (ROUTE-02).
    outNormalizedUrl = RavelConfig::searchUrlForQuery(trimmed, RavelConfig::instance()->searchUrlTemplate());
    if (outNormalizedUrl.isEmpty()) {
        if (outError)
            *outError = QStringLiteral("invalid search query");
        return false;
    }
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
            // Preserve valid spanning and secondary-monitor placements, including negative origins.
            QRegion desktop;
            for (auto const* screen : QGuiApplication::screens())
                desktop += screen->geometry();
            if (!desktop.isEmpty() && !QRegion(options.rect).subtracted(desktop).isEmpty()) {
                qint64 nearest = std::numeric_limits<qint64>::max();
                for (auto const* screen : QGuiApplication::screens()) {
                    auto const area = screen->geometry();
                    int const width = std::min(w, area.width());
                    int const height = std::min(h, area.height());
                    int const left = std::clamp(x, area.x(), area.right() - width + 1);
                    int const top = std::clamp(y, area.y(), area.bottom() - height + 1);
                    auto const distance = std::abs(qint64(left) - x) + std::abs(qint64(top) - y);
                    if (distance < nearest) {
                        nearest = distance;
                        options.rect = QRect(left, top, width, height);
                    }
                }
            }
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

    if (action == QStringLiteral("report_problem")) {
        if (obj.size() != 2 || !ProblemReport::isDraft(rawUrl)) {
            if (outError)
                *outError = QStringLiteral("Invalid GitHub report address");
            return false;
        }
        outRequest.action = action;
        outRequest.normalizedUrl = rawUrl;
        return true;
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
    if (!UnixSocket::makeAddress(socketPath, addr, outError))
        return SendStatus::NoRunningInstance;

    // Verify existing socket path is a real socket owned by current user before connecting.
    QByteArray const pathUtf8 = QFile::encodeName(socketPath);
    struct stat st {};
    if (!UnixSocket::checkSocketDir(pathUtf8, false, nullptr) || ::lstat(pathUtf8.constData(), &st) != 0)
        return SendStatus::NoRunningInstance;
    if (!UnixSocket::isOwnedSocket(st) || (st.st_mode & 07777) != 0600) {
        if (outError)
            *outError = QStringLiteral("refusing to connect to insecure handoff socket");
        return SendStatus::NoRunningInstance;
    }

    int const fd = UnixSocket::openSocket();
    if (fd < 0)
        return SendStatus::NoRunningInstance;

    auto closeFd = qScopeGuard([fd] { ::close(fd); });
    ExchangeClock clock(timeoutMs, onSlow);
    int rc = ::connect(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr));
    if (rc < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        // It is there, with more launches waiting in line than fit.
        if (outError)
            *outError = QStringLiteral("too many launches are waiting for the running instance");
        return SendStatus::PeerError;
    }
    if (rc < 0 && errno == EINPROGRESS && clock.waitFor(fd, POLLOUT) && UnixSocket::connected(fd))
        rc = 0;
    if (rc < 0)
        return SendStatus::NoRunningInstance;

    if (!UnixSocket::sameUser(fd))
        return SendStatus::PeerError;
    if (static_cast<size_t>(payload.size()) > kMaxPayloadBytes) {
        if (outError)
            *outError = QStringLiteral("the link is too long to pass to the Ravel that is already running "
                                       "(over 160 KiB); open it from that window, or close Ravel and open it again");
        return SendStatus::Rejected;
    }

    if (!UnixSocket::writeAll(fd, payload, clock)) {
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
    closeFd.dismiss();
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
    if (socketPath.isEmpty() || !UnixSocket::checkSocketDir(QFile::encodeName(socketPath), true, outError))
        return -1;
    QByteArray const lockPath = QFile::encodeName(QFileInfo(socketPath).dir().filePath(QStringLiteral("shell.lock")));
    int const fd = ::open(lockPath.constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (outError)
            *outError = QStringLiteral("cannot open instance lock: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return -1;
    }
    struct stat lock {};
    if (::fstat(fd, &lock) != 0 || !S_ISREG(lock.st_mode) || lock.st_uid != ::geteuid() || lock.st_nlink != 1) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("Unsafe instance lock");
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
            if (out.lockFd < 0 && !heldByOther) {
                out.kind = Kind::Rejected;
                return out;
            }
            if (out.lockFd >= 0) {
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

bool ShellHandoff::isListening() const
{
    return m_listener->isListening();
}

QString ShellHandoff::socketPath() const
{
    return m_listener->path();
}

bool ShellHandoff::startListening(QString const& socketPath, QString* outError, bool* outAlreadyRunning)
{
    stop();
    return m_listener->start(socketPath, QStringLiteral("handoff"), 16, {}, this,
        [this] { handleNewConnection(); }, outError, outAlreadyRunning);
}

void ShellHandoff::stop()
{
    while (!m_clients.empty())
        destroyClient(m_clients.back());

    m_listener->stop();
}

void ShellHandoff::handleNewConnection()
{
    while (auto* client = m_listener->acceptClient(this, m_clients, kDefaultServerClientReadTimeoutMs, &ShellHandoff::handleClientReadable)) {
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

    switch (UnixSocket::readRequest<16384>(*client, kMaxPayloadBytes)) {
    case UnixSocket::ReadResult::Pending: {
        // A half-close may have arrived between EAGAIN and the timeout's last check.
        char byte;
        ssize_t n;
        do {
            n = ::recv(client->fd, &byte, 1, MSG_PEEK);
        } while (n < 0 && errno == EINTR);
        if (n != 0)
            return false;
        break;
    }
    case UnixSocket::ReadResult::Closed:
        destroyClient(client);
        return true;
    case UnixSocket::ReadResult::TooLarge:
        finishClient(client, false, QStringLiteral("handoff payload exceeds 160 KiB limit"));
        return true;
    case UnixSocket::ReadResult::Ready:
        break;
    }

    QByteArray const line = client->buffer;
    ParsedRequest req;
    QString err;
    if (!parseRequestLine(line, req, &err)) {
        finishClient(client, false, err);
        return true;
    }

    if (req.action == QStringLiteral("report_problem")) {
        client->timeoutTimer->stop();
        client->notifier->setEnabled(false);
        bool const opened = m_reportHandler && m_reportHandler(req.normalizedUrl);
        finishClient(client, opened, QStringLiteral("Ravel could not open the report"));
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
        sent = UnixSocket::sendNow(client->fd, bytes);
    }
    destroyClient(client);
    return sent;
}

void ShellHandoff::destroyClient(PendingClient* client)
{
    UnixSocket::destroyClient(m_clients, client);
}

}
