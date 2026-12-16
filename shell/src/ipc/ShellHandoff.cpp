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
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace Ravel {

namespace {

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

bool write_all_with_timeout(int fd, QByteArray const& payload, int timeoutMs)
{
    qsizetype offset = 0;
    while (offset < payload.size()) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        int const prc = ::poll(&pfd, 1, timeoutMs);
        if (prc <= 0)
            return false;
        ssize_t const written = ::send(
            fd,
            payload.constData() + offset,
            static_cast<size_t>(payload.size() - offset),
            MSG_NOSIGNAL);
        if (written < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return false;
        }
        offset += static_cast<qsizetype>(written);
    }
    return true;
}

bool read_line_with_timeout(int fd, QByteArray& outLine, size_t maxBytes, int timeoutMs)
{
    outLine.clear();
    char chunk[512];
    while (static_cast<size_t>(outLine.size()) <= maxBytes) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int const prc = ::poll(&pfd, 1, timeoutMs);
        if (prc <= 0)
            return false;
        ssize_t const n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return false;
        }
        if (n == 0)
            return !outLine.isEmpty();
        outLine.append(chunk, static_cast<qsizetype>(n));
        qsizetype const nl = outLine.indexOf('\n');
        if (nl >= 0) {
            outLine.truncate(nl);
            return true;
        }
    }
    return false;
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
        || action == QStringLiteral("raise");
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
    int timeoutMs)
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

    int rc = ::connect(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr));
    if (rc < 0 && errno == EINPROGRESS) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        if (::poll(&pfd, 1, timeoutMs) > 0) {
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

    if (!write_all_with_timeout(fd, payload, timeoutMs)) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("timed out or failed writing to running instance handoff socket");
        return SendStatus::PeerError;
    }

    QByteArray replyLine;
    if (!read_line_with_timeout(fd, replyLine, 4096, timeoutMs)) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("timed out or disconnected reading response from running instance");
        return SendStatus::PeerError;
    }
    ::close(fd);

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

    if (outError)
        *outError = replyObj.value(QStringLiteral("error")).toString(QStringLiteral("handoff rejected"));
    return SendStatus::Rejected;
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
            finishClient(client, false, QStringLiteral("handoff read timeout"));
        });
        client->timeoutTimer->start();
    }
}

void ShellHandoff::handleClientReadable(PendingClient* client)
{
    if (!client || client->fd < 0)
        return;

    char chunk[16384];
    while (true) {
        ssize_t const n = ::recv(client->fd, chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            destroyClient(client);
            return;
        }
        if (n == 0) {
            // Peer closed write side; process whatever we buffered.
            if (client->buffer.isEmpty()) {
                destroyClient(client);
                return;
            }
            break;
        }
        client->buffer.append(chunk, static_cast<qsizetype>(n));
        bool const chunkHasNewline = std::memchr(chunk, '\n', static_cast<size_t>(n)) != nullptr;
        if (static_cast<size_t>(client->buffer.size()) > kMaxPayloadBytes + 1) {
            finishClient(client, false, QStringLiteral("handoff payload exceeds 160 KiB limit"));
            return;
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
            return;
    }

    QByteArray line = (nl >= 0) ? client->buffer.left(nl) : client->buffer;
    ParsedRequest req;
    QString err;
    if (!parseRequestLine(line, req, &err)) {
        finishClient(client, false, err);
        return;
    }

    finishClient(client, true, QString());
    emit requestReceived(req.action, req.normalizedUrl);
}

void ShellHandoff::finishClient(PendingClient* client, bool ok, QString const& errorMessage)
{
    if (!client)
        return;
    if (client->fd >= 0) {
        QJsonObject reply;
        reply.insert(QStringLiteral("ok"), ok);
        if (!ok && !errorMessage.isEmpty())
            reply.insert(QStringLiteral("error"), errorMessage);
        QByteArray const bytes = QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n';
        (void)::send(client->fd, bytes.constData(), static_cast<size_t>(bytes.size()), MSG_NOSIGNAL);
    }
    destroyClient(client);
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
