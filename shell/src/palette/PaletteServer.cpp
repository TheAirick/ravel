#include "palette/PaletteServer.h"

#include "config/RavelConfig.h"
#include "palette/PaletteProvider.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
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
                *outError = QStringLiteral("failed to stat socket directory: %1")
                                .arg(QString::fromLocal8Bit(std::strerror(errno)));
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
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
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
    char chunk[4096];
    while (static_cast<size_t>(outLine.size()) <= maxBytes) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int const prc = ::poll(&pfd, 1, timeoutMs);
        if (prc <= 0)
            return false;
        ssize_t const n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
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

QByteArray encodeOkEnvelope(qint64 id, QJsonObject const& payload)
{
    QJsonObject result;
    result.insert(QStringLiteral("status"), QStringLiteral("ok"));
    result.insert(QStringLiteral("payload"), payload);

    QJsonObject env;
    env.insert(QStringLiteral("version"), PaletteServer::kProtocolVersion);
    env.insert(QStringLiteral("id"), id);
    env.insert(QStringLiteral("result"), result);

    QByteArray out = QJsonDocument(env).toJson(QJsonDocument::Compact);
    out.append('\n');
    return out;
}

QByteArray encodeErrorEnvelope(qint64 id, QString const& code, QString const& message)
{
    QJsonObject result;
    result.insert(QStringLiteral("status"), QStringLiteral("error"));
    result.insert(QStringLiteral("code"), code);
    result.insert(QStringLiteral("message"), message);

    QJsonObject env;
    env.insert(QStringLiteral("version"), PaletteServer::kProtocolVersion);
    env.insert(QStringLiteral("id"), id);
    env.insert(QStringLiteral("result"), result);

    QByteArray out = QJsonDocument(env).toJson(QJsonDocument::Compact);
    out.append('\n');
    return out;
}

}

PaletteServer::PaletteServer(QObject* parent)
    : QObject(parent)
{
}

PaletteServer::~PaletteServer()
{
    stop();
}

QString PaletteServer::defaultSocketPath()
{
    QString const envOverride = qEnvironmentVariable("RAVEL_PALETTE_SOCKET").trimmed();
    if (!envOverride.isEmpty())
        return envOverride;
    QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (runtimeDir.isEmpty() || !runtimeDir.startsWith(QLatin1Char('/')))
        return {};
    return QDir(runtimeDir).filePath(QStringLiteral("ravel/palette.sock"));
}

void PaletteServer::setProvider(PaletteProvider* provider)
{
    m_provider = provider;
}

void PaletteServer::setConfig(RavelConfig* config)
{
    m_config = config;
}

void PaletteServer::bindDynamicConfig(QString const& socketPath, RavelConfig* config)
{
    if (m_configConn)
        disconnect(m_configConn);
    m_config = config;
    m_dynamicSocketPath = socketPath;
    m_dynamicBound = !socketPath.isEmpty() && config != nullptr;
    if (m_dynamicBound) {
        m_configConn = connect(config, &RavelConfig::configChanged, this, &PaletteServer::syncListeningToConfig);
        syncListeningToConfig();
    }
}

void PaletteServer::syncListeningToConfig()
{
    if (!m_dynamicBound || !m_config)
        return;

    // RAV-57 M5: palette.sock follows only the launcher switch ([palette] enabled, "Allow Desktop
    // Launcher Search"), not automation.enabled: a launcher lists and switches, it never reads pages.
    if (m_config->paletteEnabled()) {
        if (!isListening()) {
            QString err;
            if (!startListening(m_dynamicSocketPath, &err)) {
                std::cerr << "ravel-shell: warning: palette socket unavailable ("
                          << err.toStdString() << ")\n";
            }
        }
    } else {
        if (isListening())
            stop();
    }
}

bool PaletteServer::startListening(QString const& socketPath, QString* outError, bool* outAlreadyRunning)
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
                *outError = QStringLiteral("refusing to overwrite non-socket file at palette socket path");
            return false;
        }
        if (existingSt.st_uid != ::geteuid()) {
            if (outError)
                *outError = QStringLiteral("refusing to touch palette socket owned by another user");
            return false;
        }
        if (is_live_peer_at(addr)) {
            if (outAlreadyRunning)
                *outAlreadyRunning = true;
            if (outError)
                *outError = QStringLiteral("another ravel-shell palette server is already listening");
            return false;
        }
        if (::unlink(pathUtf8.constData()) != 0 && errno != ENOENT) {
            if (outError)
                *outError = QStringLiteral("failed to remove stale palette socket");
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
                *outError = QStringLiteral("another ravel-shell palette server bound the socket concurrently");
        } else if (outError) {
            *outError = QStringLiteral("failed to bind palette socket: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(bindErr)));
        }
        return false;
    }

    if (::chmod(pathUtf8.constData(), 0600) != 0) {
        ::close(fd);
        ::unlink(pathUtf8.constData());
        if (outError)
            *outError = QStringLiteral("failed to lock palette socket permissions to 0600");
        return false;
    }

    if (::listen(fd, 32) != 0) {
        ::close(fd);
        ::unlink(pathUtf8.constData());
        if (outError)
            *outError = QStringLiteral("failed to listen on palette socket");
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
    connect(m_acceptNotifier, &QSocketNotifier::activated, this, &PaletteServer::handleNewConnection);
    return true;
}

void PaletteServer::stop()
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

void PaletteServer::handleNewConnection()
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
        if (m_clients.size() >= 32) {
            QByteArray const errBytes = encodeErrorEnvelope(
                0, QStringLiteral("internal"), QStringLiteral("too many concurrent palette clients"));
            (void)::send(clientFd, errBytes.constData(), static_cast<size_t>(errBytes.size()), MSG_NOSIGNAL);
            ::close(clientFd);
            continue;
        }

        auto* client = new PendingClient;
        client->fd = clientFd;
        client->notifier = new QSocketNotifier(clientFd, QSocketNotifier::Read, this);
        client->timeoutTimer = new QTimer(this);
        client->timeoutTimer->setSingleShot(true);
        client->timeoutTimer->setInterval(kClientReadTimeoutMs);

        m_clients.push_back(client);

        connect(client->notifier, &QSocketNotifier::activated, this, [this, client]() {
            handleClientReadable(client);
        });
        connect(client->timeoutTimer, &QTimer::timeout, this, [this, client]() {
            writeResponseAndDestroy(
                client,
                encodeErrorEnvelope(0, QStringLiteral("timeout"), QStringLiteral("palette request read timeout")));
        });
        client->timeoutTimer->start();
    }
}

void PaletteServer::handleClientReadable(PendingClient* client)
{
    if (!client || client->fd < 0)
        return;

    char chunk[4096];
    bool sawEof = false;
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
            sawEof = true;
            if (client->buffer.isEmpty()) {
                destroyClient(client);
                return;
            }
            break;
        }
        client->buffer.append(chunk, static_cast<qsizetype>(n));
        if (static_cast<size_t>(client->buffer.size()) > kMaxPayloadBytes + 1) {
            writeResponseAndDestroy(
                client,
                encodeErrorEnvelope(0, QStringLiteral("frame_too_large"), QStringLiteral("palette payload exceeds 64 KiB limit")));
            return;
        }
        if (client->buffer.contains('\n'))
            break;
    }

    qsizetype const nl = client->buffer.indexOf('\n');
    if (nl < 0 && !sawEof)
        return;

    QByteArray const line = (nl >= 0) ? client->buffer.left(nl) : client->buffer;
    QByteArray const response = handleRequestLine(line);
    writeResponseAndDestroy(client, response);
}

QByteArray PaletteServer::handleRequestLine(QByteArray const& line)
{
    if (static_cast<size_t>(line.size()) > kMaxPayloadBytes)
        return encodeErrorEnvelope(0, QStringLiteral("frame_too_large"), QStringLiteral("palette payload exceeds 64 KiB limit"));

    QByteArray const trimmed = line.trimmed();
    if (trimmed.isEmpty())
        return encodeErrorEnvelope(0, QStringLiteral("invalid_request"), QStringLiteral("empty palette request"));

    QJsonParseError parseErr {};
    QJsonDocument const doc = QJsonDocument::fromJson(trimmed, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return encodeErrorEnvelope(0, QStringLiteral("invalid_request"), QStringLiteral("invalid JSON payload"));

    QJsonObject const obj = doc.object();
    qint64 const reqId = static_cast<qint64>(obj.value(QStringLiteral("id")).toDouble(0));
    int const version = obj.value(QStringLiteral("version")).toInt(-1);
    if (version != kProtocolVersion) {
        return encodeErrorEnvelope(
            reqId,
            QStringLiteral("protocol_mismatch"),
            QStringLiteral("unsupported IPC protocol version %1 (expected %2)").arg(version).arg(kProtocolVersion));
    }

    QJsonValue const cmdVal = obj.value(QStringLiteral("command"));
    if (!cmdVal.isObject())
        return encodeErrorEnvelope(reqId, QStringLiteral("invalid_request"), QStringLiteral("missing command object"));

    QJsonObject const cmdObj = cmdVal.toObject();
    QString const cmdType = cmdObj.value(QStringLiteral("type")).toString();
    PaletteProvider* provider = m_provider ? m_provider.data() : PaletteProvider::instance();
    RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();

    // Checked per request too, so a request racing a config change can't slip through.
    if (!cfg || !cfg->paletteEnabled()) {
        return encodeErrorEnvelope(
            reqId, QStringLiteral("palette_disabled"), QStringLiteral("desktop launcher search is off ([palette] enabled = false)"));
    }

    if (cmdType == QStringLiteral("palette_list")) {
#ifdef RAVEL_TIMING_FAULT_INJECTION
        static double const testDelayMs = []() {
            double const v = qEnvironmentVariable("RAVEL_TEST_PALETTE_DELAY_MS").toDouble();
            return (v > 0.0 && v <= 500.0) ? v : 0.0;
        }();
        if (testDelayMs > 0.0)
            std::this_thread::sleep_for(std::chrono::microseconds(static_cast<long long>(testDelayMs * 1000.0)));
#endif
        QString const query = cmdObj.value(QStringLiteral("query")).toString();
        QString const kind = cmdObj.value(QStringLiteral("kind")).toString(QStringLiteral("all"));
        if (!PaletteProvider::isValidKindFilter(kind)) {
            return encodeErrorEnvelope(
                reqId,
                QStringLiteral("invalid_request"),
                QStringLiteral("invalid palette kind '%1'").arg(kind));
        }
        int const limit = cmdObj.value(QStringLiteral("limit")).toInt(PaletteProvider::kDefaultSearchLimit);

        QJsonObject payload;
        payload.insert(QStringLiteral("type"), QStringLiteral("palette_items"));
        payload.insert(QStringLiteral("items"), provider ? provider->searchJson(query, kind, limit) : QJsonArray());
        return encodeOkEnvelope(reqId, payload);
    }

    if (cmdType == QStringLiteral("palette_exec")) {
        QJsonValue const itemIdVal = cmdObj.value(QStringLiteral("item_id"));
        if (!itemIdVal.isString() || itemIdVal.toString().trimmed().isEmpty()) {
            return encodeErrorEnvelope(
                reqId, QStringLiteral("invalid_request"), QStringLiteral("missing string 'item_id'"));
        }
        QString const itemId = itemIdVal.toString();
        if (!provider) {
            return encodeErrorEnvelope(
                reqId, QStringLiteral("internal"), QStringLiteral("palette provider unavailable"));
        }

        QVariantMap const res = provider->executeFromSocket(itemId);
        bool const ok = res.value(QStringLiteral("ok")).toBool();
        QString const message = res.value(QStringLiteral("message")).toString();
        if (!ok)
            return encodeErrorEnvelope(reqId, QStringLiteral("invalid_request"), message);

        QJsonObject payload;
        payload.insert(QStringLiteral("type"), QStringLiteral("palette_executed"));
        payload.insert(QStringLiteral("item_id"), res.value(QStringLiteral("itemId")).toString());
        payload.insert(QStringLiteral("ok"), true);
        payload.insert(QStringLiteral("action"), res.value(QStringLiteral("action")).toString());
        payload.insert(QStringLiteral("message"), message);
        return encodeOkEnvelope(reqId, payload);
    }

    if (cmdType == QStringLiteral("palette_launchers")) {
        QJsonArray launchersArr;
        if (provider) {
            for (DetectedLauncher const& l : provider->detectedLauncherList())
                launchersArr.append(l.toJsonObject());
        }
        QJsonObject payload;
        payload.insert(QStringLiteral("type"), QStringLiteral("palette_launchers"));
        payload.insert(
            QStringLiteral("configured_provider"),
            cfg ? cfg->paletteProvider() : QStringLiteral("builtin"));
        payload.insert(
            QStringLiteral("effective_provider"),
            provider ? provider->effectivePaletteProvider() : QStringLiteral("builtin"));
        payload.insert(
            QStringLiteral("builtin_active"),
            provider ? provider->builtinPaletteActive() : true);
        payload.insert(QStringLiteral("launchers"), launchersArr);
        return encodeOkEnvelope(reqId, payload);
    }

    return encodeErrorEnvelope(
        reqId,
        QStringLiteral("invalid_request"),
        QStringLiteral("unsupported palette command '%1'").arg(cmdType));
}

void PaletteServer::writeResponseAndDestroy(PendingClient* client, QByteArray const& responseJsonLine)
{
    if (!client)
        return;
    if (client->fd >= 0 && !responseJsonLine.isEmpty())
        (void)write_all_with_timeout(client->fd, responseJsonLine, 500);
    destroyClient(client);
}

void PaletteServer::destroyClient(PendingClient* client)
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

bool PaletteServer::sendRawRequest(
    QString const& socketPath,
    QByteArray const& requestJsonLine,
    QByteArray& outResponseLine,
    QString* outError,
    int timeoutMs)
{
    outResponseLine.clear();
    sockaddr_un addr {};
    if (!make_sockaddr_un(socketPath, addr, outError))
        return false;

    QByteArray const pathUtf8 = QFile::encodeName(socketPath);
    struct stat st {};
    if (::lstat(pathUtf8.constData(), &st) != 0) {
        if (outError)
            *outError = QStringLiteral("palette socket does not exist");
        return false;
    }
    if (S_ISLNK(st.st_mode) || !S_ISSOCK(st.st_mode) || st.st_uid != ::geteuid()) {
        if (outError)
            *outError = QStringLiteral("refusing to connect to insecure palette socket");
        return false;
    }

    int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (outError)
            *outError = QStringLiteral("failed to create client socket");
        return false;
    }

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
        if (outError)
            *outError = QStringLiteral("failed to connect to palette socket");
        return false;
    }

    QByteArray framed = requestJsonLine;
    if (!framed.endsWith('\n'))
        framed.append('\n');

    if (!write_all_with_timeout(fd, framed, timeoutMs)) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("failed writing palette request");
        return false;
    }

    if (!read_line_with_timeout(fd, outResponseLine, 4 * 1024 * 1024, timeoutMs)) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("failed reading palette response");
        return false;
    }
    ::close(fd);
    return true;
}

}
