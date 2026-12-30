#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QScopeGuard>
#include <QSocketNotifier>
#include <QString>
#include <QTimer>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace Ravel::UnixSocket {

inline bool fail(QString* outError, QString const& error)
{
    if (outError)
        *outError = error;
    return false;
}

inline bool sameUser(int fd)
{
    struct ucred cred {};
    socklen_t len = sizeof(cred);
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0
        && len == sizeof(cred) && cred.uid == ::geteuid();
}

inline bool privateRuntime(QString const& dir)
{
    struct stat st {};
    return dir.startsWith(QLatin1Char('/')) && ::lstat(QFile::encodeName(dir).constData(), &st) == 0
        && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 07777) == 0700;
}

inline bool makeAddress(QString const& socketPath, sockaddr_un& addr, QString* outError)
{
    QByteArray const path = QFile::encodeName(socketPath);
    if (!path.startsWith('/') || path.contains('\0'))
        return fail(outError, QStringLiteral("socket path must be an absolute path"));
    if (static_cast<size_t>(path.size()) >= sizeof(addr.sun_path))
        return fail(outError, QStringLiteral("socket path exceeds Unix sockaddr_un limit"));
    addr = {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.constData(), static_cast<size_t>(path.size()));
    return true;
}

// Walk the actual path components, including the ones above the private directory.
// A client or a cleanup must never create a missing directory.
inline bool checkSocketDir(QByteArray const& path, bool create, QString* outError)
{
    qsizetype last = path.lastIndexOf('/');
    while (last > 0 && path.at(last - 1) == '/')
        --last;
    if (last <= 0 || path.contains('\0') || !path.startsWith('/'))
        return fail(outError, QStringLiteral("invalid socket parent directory"));

    for (qsizetype end = 1; end <= last; ++end) {
        if (path.at(end) != '/' || path.at(end - 1) == '/')
            continue;
        QByteArray const dir = path.left(end);
        struct stat st {};
        bool created = false;
        if (::lstat(dir.constData(), &st) != 0) {
            if (!create || errno != ENOENT)
                return fail(outError, QStringLiteral("failed to stat socket directory: %1").arg(QString::fromLocal8Bit(std::strerror(errno))));
            created = ::mkdir(dir.constData(), 0700) == 0;
            if (!created && errno != EEXIST)
                return fail(outError, QStringLiteral("failed to create socket directory"));
            if (::lstat(dir.constData(), &st) != 0)
                return fail(outError, QStringLiteral("failed to stat created socket directory"));
        }
        if (!S_ISDIR(st.st_mode))
            return fail(outError, QStringLiteral("socket parent path is not a real directory"));
        if (end != last)
            continue;
        if (st.st_uid != ::geteuid())
            return fail(outError, QStringLiteral("socket parent directory is not owned by current user"));
        if ((st.st_mode & 0777) == 0700)
            return true;

        // A restrictive umask can take away owner bits. Never chmod an existing directory.
        if (!created) {
            QString const mode = QString::number(st.st_mode & 0777, 8).rightJustified(4, QLatin1Char('0'));
            return fail(outError, QStringLiteral("refusing to use existing socket directory with insecure permissions %1 (expected 0700)").arg(mode));
        }
        if (::fchmodat(AT_FDCWD, dir.constData(), 0700, AT_SYMLINK_NOFOLLOW) != 0)
            return fail(outError, QStringLiteral("failed to set 0700 permissions on created socket directory"));
        struct stat recheck {};
        if (::lstat(dir.constData(), &recheck) != 0 || !S_ISDIR(recheck.st_mode)
            || recheck.st_uid != ::geteuid() || (recheck.st_mode & 0777) != 0700
            || recheck.st_dev != st.st_dev || recheck.st_ino != st.st_ino)
            return fail(outError, QStringLiteral("socket directory permissions could not be locked to 0700"));
        return true;
    }
    return fail(outError, QStringLiteral("invalid socket parent directory"));
}

inline bool isOwnedSocket(struct stat const& st)
{
    return S_ISSOCK(st.st_mode) && st.st_uid == ::geteuid();
}

inline bool sameSocket(struct stat const& st, struct stat const& expected)
{
    return isOwnedSocket(st) && st.st_dev == expected.st_dev && st.st_ino == expected.st_ino;
}

inline bool unlinkIfSame(QByteArray const& path, struct stat const& expected)
{
    struct stat st {};
    if (::lstat(path.constData(), &st) != 0)
        return errno == ENOENT;
    if (!sameSocket(st, expected))
        return false;
    return ::unlink(path.constData()) == 0 || errno == ENOENT;
}

inline int openSocket()
{
    return ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
}

enum class Peer { Live, Stale, Unknown };

inline Peer probePeer(sockaddr_un const& addr)
{
    int const fd = openSocket();
    if (fd < 0)
        return Peer::Unknown;
    auto const closeFd = qScopeGuard([fd] { ::close(fd); });
    if (::connect(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) == 0
        || errno == EINPROGRESS || errno == EAGAIN || errno == EWOULDBLOCK)
        return Peer::Live;
    // An interrupted probe or resource failure is no evidence that a socket is stale.
    return errno == ECONNREFUSED ? Peer::Stale : Peer::Unknown;
}

// Best effort only. Handoff acts solely on a complete answer.
inline bool sendNow(int fd, QByteArray const& bytes)
{
    ssize_t n;
    do {
        n = ::send(fd, bytes.constData(), static_cast<size_t>(bytes.size()), MSG_DONTWAIT | MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n == bytes.size();
}

struct Client {
    Client(int socket, QObject* owner)
        : fd(socket)
        , notifier(new QSocketNotifier(fd, QSocketNotifier::Read, owner))
        , timeoutTimer(new QTimer(owner))
    {
        timeoutTimer->setSingleShot(true);
    }

    Client(Client const&) = delete;
    Client& operator=(Client const&) = delete;

    ~Client()
    {
        timeoutTimer->stop();
        delete timeoutTimer;
        notifier->setEnabled(false);
        delete notifier;
        ::close(fd);
    }

    int const fd;
    QSocketNotifier* const notifier;
    QTimer* const timeoutTimer;
    QByteArray buffer;
};

template<typename T>
inline void destroyClient(std::vector<T*>& clients, T* client)
{
    std::erase(clients, client);
    delete client;
}

class Listener {
public:
    Listener() = default;
    Listener(Listener const&) = delete;
    Listener& operator=(Listener const&) = delete;
    ~Listener() { stop(); }

    bool isListening() const { return m_fd >= 0; }
    QString path() const { return m_path; }

    bool start(QString const& socketPath, QString const& service, int limit, QByteArray const& busyReply,
        QObject* owner, std::function<void()> const& onConnection, QString* outError, bool* outAlreadyRunning)
    {
        if (outAlreadyRunning)
            *outAlreadyRunning = false;

        sockaddr_un addr {};
        if (!makeAddress(socketPath, addr, outError))
            return false;
        QByteArray const path(addr.sun_path);
        if (!checkSocketDir(path, true, outError))
            return false;

        bool const handoff = service == QStringLiteral("handoff");
        auto const busy = [&](bool concurrent) {
            if (outAlreadyRunning)
                *outAlreadyRunning = true;
            QString const peer = handoff ? QStringLiteral("instance") : service + QStringLiteral(" server");
            return fail(outError, concurrent
                    ? QStringLiteral("another ravel-shell %1 bound the socket concurrently").arg(peer)
                    : QStringLiteral("another ravel-shell %1 is already listening").arg(peer));
        };
        struct stat existing {};
        if (::lstat(addr.sun_path, &existing) == 0) {
            if (!S_ISSOCK(existing.st_mode))
                return fail(outError, handoff ? QStringLiteral("refusing to overwrite non-socket file at handoff path")
                                              : QStringLiteral("refusing to overwrite non-socket file at %1 socket path").arg(service));
            if (!isOwnedSocket(existing))
                return fail(outError, QStringLiteral("refusing to touch %1 socket owned by another user").arg(service));
            Peer const peer = probePeer(addr);
            if (peer == Peer::Live)
                return busy(false);
            if (peer != Peer::Stale || !unlinkIfSame(path, existing))
                return fail(outError, QStringLiteral("failed to remove stale %1 socket").arg(service));
        } else if (errno != ENOENT) {
            return fail(outError, QStringLiteral("failed to bind %1 socket: %2").arg(service, QString::fromLocal8Bit(std::strerror(errno))));
        }

        int const fd = openSocket();
        if (fd < 0)
            return fail(outError, QStringLiteral("failed to create Unix domain socket"));
        auto closeFd = qScopeGuard([fd] { ::close(fd); });
        if (::fchmod(fd, 0600) != 0)
            return fail(outError, QStringLiteral("Cannot set private socket permissions"));
        if (::bind(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0) {
            int const bindErr = errno;
            if (bindErr == EADDRINUSE && ::lstat(addr.sun_path, &existing) == 0
                && isOwnedSocket(existing) && probePeer(addr) == Peer::Live)
                return busy(true);
            return fail(outError, QStringLiteral("failed to bind %1 socket: %2").arg(service, QString::fromLocal8Bit(std::strerror(bindErr))));
        }

        // Record the filesystem inode before chmod so even startup failures use guarded removal.
        struct stat bound {};
        if (::lstat(addr.sun_path, &bound) != 0 || !isOwnedSocket(bound))
            return fail(outError, QStringLiteral("failed to lock %1 socket permissions to 0600").arg(service));
        auto removeSocket = qScopeGuard([&] { unlinkIfSame(path, bound); });
        struct stat locked {};
        if (::fchmodat(AT_FDCWD, addr.sun_path, 0600, AT_SYMLINK_NOFOLLOW) != 0
            || ::lstat(addr.sun_path, &locked) != 0 || !sameSocket(locked, bound) || (locked.st_mode & 0777) != 0600)
            return fail(outError, QStringLiteral("failed to lock %1 socket permissions to 0600").arg(service));
        if (::listen(fd, limit) != 0)
            return fail(outError, QStringLiteral("failed to listen on %1 socket").arg(service));

        m_notifier = new QSocketNotifier(fd, QSocketNotifier::Read, owner);
        QObject::connect(m_notifier, &QSocketNotifier::activated, owner, onConnection);
        m_fd = fd;
        m_path = socketPath;
        m_bound = bound;
        m_limit = static_cast<size_t>(limit);
        m_busyReply = busyReply;
        removeSocket.dismiss();
        closeFd.dismiss();
        return true;
    }

    void stop()
    {
        if (!isListening())
            return;
        m_notifier->setEnabled(false);
        delete m_notifier;
        m_notifier = nullptr;
        ::close(m_fd);
        m_fd = -1;
        QByteArray const path = QFile::encodeName(m_path);
        if (checkSocketDir(path, false, nullptr))
            unlinkIfSame(path, m_bound);
        m_path.clear();
    }

    template<typename Server, typename T, typename Result>
    T* acceptClient(Server* owner, std::vector<T*>& clients, int timeoutMs, Result (Server::*readable)(T*))
    {
        while (isListening()) {
            int const fd = ::accept4(m_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd < 0) {
                if (errno == EINTR)
                    continue;
                return nullptr; // Includes EAGAIN when the queue has drained.
            }
            auto closeFd = qScopeGuard([fd] { ::close(fd); });
            if (!sameUser(fd))
                continue;
            if (clients.size() >= m_limit) {
                if (!m_busyReply.isEmpty())
                    sendNow(fd, m_busyReply);
                continue;
            }

            auto pending = std::make_unique<T>(fd, owner);
            closeFd.dismiss(); // The client now owns the descriptor.
            clients.push_back(pending.get());
            auto* client = pending.release();
            QObject::connect(client->notifier, &QSocketNotifier::activated, owner, [owner, readable, client] {
                (owner->*readable)(client);
            });
            client->timeoutTimer->setInterval(timeoutMs);
            return client;
        }
        return nullptr;
    }

private:
    int m_fd { -1 };
    QSocketNotifier* m_notifier { nullptr };
    QString m_path;
    struct stat m_bound {};
    size_t m_limit { 0 };
    QByteArray m_busyReply;
};

enum class ReadResult { Pending, Closed, TooLarge, Ready };

// One request per connection. A nonempty last line can also end at EOF.
template<size_t ChunkSize = 4096>
inline ReadResult readRequest(Client& client, size_t maxBytes)
{
    char chunk[ChunkSize];
    for (;;) {
        ssize_t const n = ::recv(client.fd, chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return errno == EAGAIN || errno == EWOULDBLOCK ? ReadResult::Pending : ReadResult::Closed;
        }
        if (n == 0)
            return client.buffer.isEmpty() ? ReadResult::Closed : ReadResult::Ready;

        qsizetype const start = client.buffer.size();
        client.buffer.append(chunk, static_cast<qsizetype>(n));
        if (static_cast<size_t>(client.buffer.size()) > maxBytes + 1)
            return ReadResult::TooLarge;
        qsizetype const nl = client.buffer.indexOf('\n', start);
        if (nl >= 0) {
            client.buffer.truncate(nl);
            return ReadResult::Ready;
        }
    }
}

// Palette and automation time each wait. Handoff supplies its own whole-exchange clock.
struct PerWaitTimeout {
    int timeoutMs;

    bool waitFor(int fd, short events) const
    {
        QDeadlineTimer const deadline(timeoutMs, Qt::PreciseTimer);
        pollfd pfd { fd, events, 0 };
        int remaining = timeoutMs;
        for (;;) {
            int const rc = ::poll(&pfd, 1, remaining);
            if (rc >= 0 || errno != EINTR || deadline.hasExpired())
                return rc > 0;
            remaining = static_cast<int>(deadline.remainingTime());
        }
    }
};

template<typename Clock>
inline bool writeAll(int fd, QByteArray const& payload, Clock& clock)
{
    qsizetype offset = 0;
    while (offset < payload.size()) {
        if (!clock.waitFor(fd, POLLOUT))
            return false;
        ssize_t const n = ::send(fd, payload.constData() + offset,
            static_cast<size_t>(payload.size() - offset), MSG_NOSIGNAL);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        if (n <= 0)
            return false;
        offset += static_cast<qsizetype>(n);
    }
    return true;
}

inline bool readResponse(int fd, QByteArray& line, size_t maxBytes, PerWaitTimeout timeout)
{
    char chunk[4096];
    while (static_cast<size_t>(line.size()) <= maxBytes && timeout.waitFor(fd, POLLIN)) {
        ssize_t const n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        if (n <= 0)
            return n == 0 && !line.isEmpty();
        qsizetype const start = line.size();
        line.append(chunk, static_cast<qsizetype>(n));
        qsizetype const nl = line.indexOf('\n', start);
        if (nl >= 0) {
            line.truncate(nl);
            return static_cast<size_t>(nl) <= maxBytes;
        }
    }
    return false;
}

inline bool connected(int fd)
{
    int error = 0;
    socklen_t len = sizeof(error);
    return ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) == 0 && error == 0;
}

inline bool sendRawRequest(QString const& service, QString const& socketPath, QByteArray const& request,
    QByteArray& response, QString* outError, int timeoutMs, size_t maxResponseBytes)
{
    response.clear();
    sockaddr_un addr {};
    if (!makeAddress(socketPath, addr, outError))
        return false;
    struct stat st {};
    if (!checkSocketDir(addr.sun_path, false, nullptr) || ::lstat(addr.sun_path, &st) != 0)
        return fail(outError, QStringLiteral("%1 socket does not exist").arg(service));
    if (!isOwnedSocket(st) || (st.st_mode & 07777) != 0600)
        return fail(outError, QStringLiteral("refusing to connect to insecure %1 socket").arg(service));

    int const fd = openSocket();
    if (fd < 0)
        return fail(outError, QStringLiteral("failed to create client socket"));
    auto const closeFd = qScopeGuard([fd] { ::close(fd); });

    PerWaitTimeout timeout { timeoutMs };
    if (::connect(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) < 0) {
        if (errno != EINPROGRESS || !timeout.waitFor(fd, POLLOUT) || !connected(fd))
            return fail(outError, QStringLiteral("failed to connect to %1 socket").arg(service));
    }

    if (!sameUser(fd))
        return fail(outError, QStringLiteral("Unexpected socket owner"));
    QByteArray framed = request;
    if (!framed.endsWith('\n'))
        framed.append('\n');
    if (!writeAll(fd, framed, timeout))
        return fail(outError, QStringLiteral("failed writing %1 request").arg(service));
    if (!readResponse(fd, response, maxResponseBytes, timeout))
        return fail(outError, QStringLiteral("failed reading %1 response").arg(service));
    return true;
}

inline constexpr int kProtocolVersion = 1;

inline QByteArray encodeEnvelope(qint64 id, QJsonObject const& result)
{
    QJsonObject env;
    env.insert(QStringLiteral("version"), kProtocolVersion);
    env.insert(QStringLiteral("id"), id);
    env.insert(QStringLiteral("result"), result);
    return QJsonDocument(env).toJson(QJsonDocument::Compact) + '\n';
}

inline QByteArray encodeOkEnvelope(qint64 id, QJsonObject const& payload)
{
    QJsonObject result;
    result.insert(QStringLiteral("status"), QStringLiteral("ok"));
    result.insert(QStringLiteral("payload"), payload);
    return encodeEnvelope(id, result);
}

inline QByteArray encodeErrorEnvelope(qint64 id, QString const& code, QString const& message)
{
    QJsonObject result;
    result.insert(QStringLiteral("status"), QStringLiteral("error"));
    result.insert(QStringLiteral("code"), code);
    result.insert(QStringLiteral("message"), message);
    return encodeEnvelope(id, result);
}

}
