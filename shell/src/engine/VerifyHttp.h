#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QString>

#include <arpa/inet.h>
#include <atomic>
#include <cstdint>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Ravel::VerifyHttp {

inline bool listenOn(uint32_t ipv4HostOrder, int backlog, int& listenFd, uint16_t& port)
{
    int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(ipv4HostOrder);
    addr.sin_port = 0;
    socklen_t len = sizeof(addr);
    if (::bind(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0
        || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0
        || ::listen(fd, backlog) != 0) {
        ::close(fd);
        return false;
    }
    listenFd = fd;
    port = ntohs(addr.sin_port);
    return true;
}

inline void closeListener(int& listenFd, uint16_t& port)
{
    if (listenFd >= 0) {
        ::close(listenFd);
        listenFd = -1;
    }
    port = 0;
}

inline QString baseUrl(uint32_t address, uint16_t port)
{
    return QStringLiteral("http://%1.%2.%3.%4:%5")
        .arg((address >> 24) & 0xff)
        .arg((address >> 16) & 0xff)
        .arg((address >> 8) & 0xff)
        .arg(address & 0xff)
        .arg(port);
}

template<typename Handler>
inline void serve(int listenFd, std::atomic<bool> const& stop, Handler handleClient)
{
    while (!stop.load()) {
        pollfd pfd {};
        pfd.fd = listenFd;
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, 50) <= 0)
            continue;
        int const client = ::accept(listenFd, nullptr, nullptr);
        if (client < 0)
            continue;
        handleClient(client);
    }
}

inline QByteArray readTarget(int fd)
{
    QByteArray req;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 3000 && !req.contains("\r\n\r\n")) {
        pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, 100) <= 0)
            continue;
        char buf[4096];
        ssize_t const n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        req.append(buf, n);
    }
    return req.left(req.indexOf('\n')).trimmed().split(' ').value(1);
}

inline QByteArray htmlResponse(QByteArray const& body)
{
    return QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                             "Connection: close\r\nContent-Length: ")
        + QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body;
}

// Tags go into HTML, JavaScript and file names.
inline QByteArray cleanTag(QString const& raw, qsizetype maxLength)
{
    QByteArray out;
    for (QChar const c : raw) {
        if (c.isLetterOrNumber() && c.unicode() < 128)
            out.append(static_cast<char>(c.unicode()));
    }
    return out.isEmpty() ? QByteArrayLiteral("x") : out.left(maxLength);
}

inline void sendAndClose(int fd, QByteArray const& resp)
{
    qsizetype sent = 0;
    while (sent < resp.size()) {
        ssize_t const n = ::send(fd, resp.constData() + sent, static_cast<size_t>(resp.size() - sent), MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += n;
    }
    ::close(fd);
}

} // namespace Ravel::VerifyHttp
