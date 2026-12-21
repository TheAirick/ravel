#include "automation/AutomationServer.h"

#include "automation/AuthReadPolicy.h"
#include "config/RavelConfig.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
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
    env.insert(QStringLiteral("version"), AutomationServer::kProtocolVersion);
    env.insert(QStringLiteral("id"), id);
    env.insert(QStringLiteral("result"), result);

    QByteArray out = QJsonDocument(env).toJson(QJsonDocument::Compact);
    if (static_cast<size_t>(out.size()) > AutomationServer::kMaxResponseBytes) {
        QJsonObject errPayload = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("load_failed"),
            QStringLiteral("Extracted response exceeded 4 MiB safety limit."));
        errPayload.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        result.insert(QStringLiteral("payload"), errPayload);
        env.insert(QStringLiteral("result"), result);
        out = QJsonDocument(env).toJson(QJsonDocument::Compact);
    }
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
    env.insert(QStringLiteral("version"), AutomationServer::kProtocolVersion);
    env.insert(QStringLiteral("id"), id);
    env.insert(QStringLiteral("result"), result);

    QByteArray out = QJsonDocument(env).toJson(QJsonDocument::Compact);
    out.append('\n');
    return out;
}

}

AutomationServer::AutomationServer(QObject* parent)
    : QObject(parent)
{
}

AutomationServer::~AutomationServer()
{
    stop();
}

int AutomationServer::clientTimeoutMsFor(QString const& cmdType, QJsonObject const& cmdObj)
{
    // Live-tab reads only take timeout_ms; other agent commands also accept wait's `ms`.
    int const fallback = cmdType.trimmed().compare(QStringLiteral("read"), Qt::CaseInsensitive) == 0
        ? 15000
        : cmdObj.value(QStringLiteral("ms")).toInt(15000);
    int const requestedTimeout = cmdObj.value(QStringLiteral("timeout_ms")).toInt(fallback);
    return std::clamp(requestedTimeout + 3000, 5000, kMaxOperationTimeoutMs);
}

QString AutomationServer::defaultSocketPath()
{
    QString const envOverride = qEnvironmentVariable("RAVEL_AUTOMATION_SOCKET").trimmed();
    if (!envOverride.isEmpty())
        return envOverride;
    QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (runtimeDir.isEmpty() || !runtimeDir.startsWith(QLatin1Char('/')))
        return {};
    return QDir(runtimeDir).filePath(QStringLiteral("ravel/automation.sock"));
}

void AutomationServer::setConfig(RavelConfig* config)
{
    m_config = config;
}

void AutomationServer::setAuthReadService(AuthReadBackend* service)
{
    m_authReadService = service;
}

void AutomationServer::setAgentBridgeService(AgentBridgeBackend* service)
{
    m_agentBridgeService = service;
}

void AutomationServer::bindDynamicConfig(QString const& socketPath, RavelConfig* config)
{
    if (m_configConn)
        disconnect(m_configConn);
    m_config = config;
    m_dynamicSocketPath = socketPath;
    m_dynamicBound = !socketPath.isEmpty() && config != nullptr;
    if (m_dynamicBound) {
        m_configConn = connect(config, &RavelConfig::configChanged, this, &AutomationServer::syncListeningToConfig);
        syncListeningToConfig();
    }
}

void AutomationServer::syncListeningToConfig()
{
    if (!m_dynamicBound || !m_config)
        return;

    if (m_config->automationEnabled()) {
        if (!isListening()) {
            QString err;
            if (!startListening(m_dynamicSocketPath, &err)) {
                std::cerr << "ravel-shell: warning: automation socket unavailable ("
                          << err.toStdString() << ")\n";
            }
        }
    } else {
        if (isListening())
            stop();
    }
}

bool AutomationServer::startListening(QString const& socketPath, QString* outError, bool* outAlreadyRunning)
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
                *outError = QStringLiteral("refusing to overwrite non-socket file at automation socket path");
            return false;
        }
        if (existingSt.st_uid != ::geteuid()) {
            if (outError)
                *outError = QStringLiteral("refusing to touch automation socket owned by another user");
            return false;
        }
        if (is_live_peer_at(addr)) {
            if (outAlreadyRunning)
                *outAlreadyRunning = true;
            if (outError)
                *outError = QStringLiteral("another ravel-shell automation server is already listening");
            return false;
        }
        if (::unlink(pathUtf8.constData()) != 0 && errno != ENOENT) {
            if (outError)
                *outError = QStringLiteral("failed to remove stale automation socket");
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
                *outError = QStringLiteral("another ravel-shell automation server bound the socket concurrently");
        } else if (outError) {
            *outError = QStringLiteral("failed to bind automation socket: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(bindErr)));
        }
        return false;
    }

    if (::chmod(pathUtf8.constData(), 0600) != 0) {
        ::close(fd);
        ::unlink(pathUtf8.constData());
        if (outError)
            *outError = QStringLiteral("failed to lock automation socket permissions to 0600");
        return false;
    }

    if (::listen(fd, 16) != 0) {
        ::close(fd);
        ::unlink(pathUtf8.constData());
        if (outError)
            *outError = QStringLiteral("failed to listen on automation socket");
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
    connect(m_acceptNotifier, &QSocketNotifier::activated, this, &AutomationServer::handleNewConnection);
    return true;
}

void AutomationServer::stop()
{
    m_stopping = true;

    // S5: Cancel in-flight reads & agent commands first so backends notify
    // waiting clients with a clean structured shell_not_running response.
    if (m_authReadService)
        m_authReadService->cancelAll();
    if (m_agentBridgeService)
        m_agentBridgeService->cancelAll();

    // Send a best-effort non-blocking shell_not_running response to any remaining
    // in-flight waiting clients before closing sockets.
    while (!m_clients.empty()) {
        PendingClient* c = m_clients.back();
        if (c && c->inFlight && !c->writing && c->fd >= 0) {
            QJsonObject errObj = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("shell_not_running"),
                QStringLiteral("Ravel automation server stopped before the request completed."));
            errObj.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
            QByteArray const line = encodeOkEnvelope(c->reqId, errObj);
            (void)::send(c->fd, line.constData(), static_cast<size_t>(line.size()), MSG_DONTWAIT | MSG_NOSIGNAL);
        }
        destroyClient(c);
    }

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

    m_stopping = false;
}

void AutomationServer::handleNewConnection()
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
        if (m_clients.size() >= 16) {
            QByteArray const errBytes = encodeErrorEnvelope(
                0, QStringLiteral("internal"), QStringLiteral("too many concurrent automation clients"));
            (void)::send(clientFd, errBytes.constData(), static_cast<size_t>(errBytes.size()), MSG_NOSIGNAL);
            ::close(clientFd);
            continue;
        }

        auto* client = new PendingClient;
        client->clientId = m_nextClientId++;
        client->fd = clientFd;
        client->notifier = new QSocketNotifier(clientFd, QSocketNotifier::Read, this);
        client->timeoutTimer = new QTimer(this);
        client->timeoutTimer->setSingleShot(true);
        client->timeoutTimer->setInterval(kHandshakeTimeoutMs);

        m_clients.push_back(client);

        connect(client->notifier, &QSocketNotifier::activated, this, [this, client]() {
            handleClientReadable(client);
        });
        connect(client->timeoutTimer, &QTimer::timeout, this, [this, client]() {
            if (client->writing) {
                destroyClient(client);
                return;
            }
            writeResponseAndDestroy(
                client,
                encodeErrorEnvelope(client->reqId, QStringLiteral("timeout"), QStringLiteral("automation request timed out")));
        });
        client->timeoutTimer->start();
    }
}

void AutomationServer::handleClientReadable(PendingClient* client)
{
    if (!client || client->fd < 0 || client->inFlight)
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
                encodeErrorEnvelope(0, QStringLiteral("frame_too_large"), QStringLiteral("automation payload exceeds 64 KiB limit")));
            return;
        }
        if (client->buffer.contains('\n'))
            break;
    }

    qsizetype const nl = client->buffer.indexOf('\n');
    if (nl < 0 && !sawEof)
        return;

    QByteArray const line = (nl >= 0) ? client->buffer.left(nl) : client->buffer;
    dispatchRequestLine(client, line);
}

void AutomationServer::dispatchRequestLine(PendingClient* client, QByteArray const& line)
{
    if (static_cast<size_t>(line.size()) > kMaxPayloadBytes) {
        writeResponseAndDestroy(
            client,
            encodeErrorEnvelope(0, QStringLiteral("frame_too_large"), QStringLiteral("automation payload exceeds 64 KiB limit")));
        return;
    }

    QByteArray const trimmed = line.trimmed();
    if (trimmed.isEmpty()) {
        writeResponseAndDestroy(
            client,
            encodeErrorEnvelope(0, QStringLiteral("invalid_request"), QStringLiteral("empty automation request")));
        return;
    }

    QJsonParseError parseErr {};
    QJsonDocument const doc = QJsonDocument::fromJson(trimmed, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        writeResponseAndDestroy(
            client,
            encodeErrorEnvelope(0, QStringLiteral("invalid_request"), QStringLiteral("invalid JSON payload")));
        return;
    }

    QJsonObject const obj = doc.object();
    qint64 const reqId = static_cast<qint64>(obj.value(QStringLiteral("id")).toDouble(0));
    int const version = obj.value(QStringLiteral("version")).toInt(-1);
    if (version != kProtocolVersion) {
        writeResponseAndDestroy(
            client,
            encodeErrorEnvelope(
                reqId,
                QStringLiteral("protocol_mismatch"),
                QStringLiteral("unsupported IPC protocol version %1 (expected %2)").arg(version).arg(kProtocolVersion)));
        return;
    }

    QJsonValue const cmdVal = obj.value(QStringLiteral("command"));
    if (!cmdVal.isObject()) {
        writeResponseAndDestroy(
            client,
            encodeErrorEnvelope(reqId, QStringLiteral("invalid_request"), QStringLiteral("missing command object")));
        return;
    }

    QJsonObject const cmdObj = cmdVal.toObject();
    QString const cmdType = cmdObj.value(QStringLiteral("type")).toString().trimmed();
    RavelConfig* cfg = m_config ? m_config.data() : RavelConfig::instance();

    if (cmdType == QStringLiteral("ping") || cmdType == QStringLiteral("status")) {
        QJsonObject payload;
        payload.insert(QStringLiteral("type"), QStringLiteral("pong"));
        payload.insert(QStringLiteral("ok"), true);
        payload.insert(QStringLiteral("automation_enabled"), cfg ? cfg->automationEnabled() : false);
        payload.insert(QStringLiteral("automation_space_enabled"), cfg ? cfg->automationSpaceEnabled() : false);
        payload.insert(QStringLiteral("shell_connected"), true);
        if (cfg) {
            QJsonObject spaces;
            for (QString const& key : cfg->configuredAutomationSpaceKeys()) {
                QJsonObject entry;
                entry.insert(QStringLiteral("trust"), cfg->spaceAutomationTrust(key));
                entry.insert(QStringLiteral("logins"), cfg->spaceEffectiveLoginsMode(key));
                entry.insert(QStringLiteral("web"), cfg->spaceWebMode(key));
                spaces.insert(key, entry);
            }
            payload.insert(QStringLiteral("spaces"), spaces);
        }
        writeResponseAndDestroy(client, encodeOkEnvelope(reqId, payload));
        return;
    }

    if (!cfg || !cfg->automationEnabled()) {
        QJsonObject denied = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_disabled"),
            QStringLiteral("Local automation is disabled (automation.enabled = false)."),
            cmdObj.value(QStringLiteral("space")).toString(),
            cmdObj.value(QStringLiteral("url")).toString());
        denied.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        writeResponseAndDestroy(client, encodeOkEnvelope(reqId, denied));
        return;
    }

    if (cmdType == QStringLiteral("open_visible")) {
        QString const space = cmdObj.value(QStringLiteral("space")).toString();
        QString const url = cmdObj.value(QStringLiteral("url")).toString();
        if (!m_authReadService) {
            QJsonObject res = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("shell_not_running"),
                QStringLiteral("AuthReadService is unavailable."),
                space,
                url);
            res.insert(QStringLiteral("type"), QStringLiteral("opened_visible"));
            writeResponseAndDestroy(client, encodeOkEnvelope(reqId, res));
            return;
        }
        client->inFlight = true;
        client->reqId = reqId;
        if (client->notifier)
            client->notifier->setEnabled(false);
        if (client->timeoutTimer)
            client->timeoutTimer->start(clientTimeoutMsFor(cmdType, cmdObj));

        quint64 const targetClientId = client->clientId;
        QPointer<AutomationServer> safeThis(this);
        m_authReadService->handleOpenVisibleAsync(space, url, [safeThis, targetClientId, reqId](QJsonObject const& result) {
            if (!safeThis)
                return;
            QJsonObject payload = result;
            payload.insert(QStringLiteral("type"), QStringLiteral("opened_visible"));
            safeThis->respondToClientId(targetClientId, encodeOkEnvelope(reqId, payload));
        });
        return;
    }

    auto isAgentBridgeCmd = [](QString const& t) {
        QString const l = t.trimmed().toLower();
        return l == QStringLiteral("tabs")
            || l == QStringLiteral("open_tab")
            || l == QStringLiteral("navigate")
            || l == QStringLiteral("close_tab")
            || l == QStringLiteral("snapshot")
            || l == QStringLiteral("screenshot")
            || l == QStringLiteral("console")
            || l == QStringLiteral("crashes")
            || l == QStringLiteral("click")
            || l == QStringLiteral("fill")
            || l == QStringLiteral("upload")
            || l == QStringLiteral("type")
            || l == QStringLiteral("key")
            || l == QStringLiteral("wait")
            || l == QStringLiteral("split")
            || l == QStringLiteral("switch_space")
            || l == QStringLiteral("sleep_tab")
            || l == QStringLiteral("leave_for_user");
    };

    if (cmdType.compare(QStringLiteral("eval"), Qt::CaseInsensitive) == 0) {
        QJsonObject res = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("eval_disabled"),
            QStringLiteral("Arbitrary JavaScript evaluation is disabled."));
        res.insert(QStringLiteral("type"), QStringLiteral("agent"));
        writeResponseAndDestroy(client, encodeOkEnvelope(reqId, res));
        return;
    }

    if (m_agentBridgeService && isAgentBridgeCmd(cmdType)) {
        client->inFlight = true;
        client->reqId = reqId;
        if (client->notifier)
            client->notifier->setEnabled(false);
        if (client->timeoutTimer) {
            client->timeoutTimer->start(clientTimeoutMsFor(cmdType, cmdObj));
        }

        quint64 const targetClientId = client->clientId;
        QPointer<AutomationServer> safeThis(this);
        m_agentBridgeService->handleCommand(cmdType, cmdObj, [safeThis, targetClientId, reqId](QJsonObject const& result) {
            if (!safeThis)
                return;
            QJsonObject payload = result;
            if (!payload.contains(QStringLiteral("type")))
                payload.insert(QStringLiteral("type"), QStringLiteral("agent"));
            safeThis->respondToClientId(targetClientId, encodeOkEnvelope(reqId, payload));
        });
        return;
    }

    if (cmdType == QStringLiteral("space_action") || AuthReadPolicy::isMutatingCommand(cmdType)) {
        QString const space = cmdObj.value(QStringLiteral("space")).toString();
        QString const action = (cmdType == QStringLiteral("space_action"))
            ? cmdObj.value(QStringLiteral("action")).toString()
            : cmdType;
        QJsonObject res;
        if (m_authReadService) {
            res = m_authReadService->handleSpaceAction(space, action);
        } else {
            PolicyDecision const dec = AuthReadPolicy::evaluateSpaceMutationPolicy(
                cfg, true, space, space, action);
            res = AuthReadPolicy::buildDeniedOrErrorJson(
                dec.allowed ? QStringLiteral("error") : dec.status,
                dec.allowed ? QStringLiteral("unsupported_action") : dec.reason,
                dec.allowed ? QStringLiteral("Mutating actions are not supported in read-only mode.") : dec.message,
                space);
        }
        res.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        writeResponseAndDestroy(client, encodeOkEnvelope(reqId, res));
        return;
    }

    if (cmdType == QStringLiteral("read")) {
        bool const hasExplicitAuth = cmdObj.contains(QStringLiteral("auth"))
            && cmdObj.value(QStringLiteral("auth")).isBool();
        bool const authVal = hasExplicitAuth ? cmdObj.value(QStringLiteral("auth")).toBool() : false;
        QString const space = cmdObj.value(QStringLiteral("space")).toString();
        QString const url = cmdObj.value(QStringLiteral("url")).toString().trimmed();

        // F2: Never silently upgrade explicit auth=false to a signed-in read or read a signed-in tab.
        if (hasExplicitAuth && !authVal) {
            QJsonObject denied = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("auth_required"),
                QStringLiteral("Explicit auth=false is refused on live automation.sock (never silently injects Space cookies or reads signed-in tabs)."),
                space,
                url);
            denied.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
            writeResponseAndDestroy(client, encodeOkEnvelope(reqId, denied));
            return;
        }

        QJsonValue const tabVal = cmdObj.value(QStringLiteral("tab_id"));
        bool const hasTabId = !tabVal.isUndefined()
            && !tabVal.isNull()
            && !(tabVal.isString() && tabVal.toString().trimmed().isEmpty());

        // F1: Live-tab read (explicit tab_id, or Space read with no URL and auth=true) reads the
        // actual live tab's rendered DOM directly via AgentBridgeService (zero re-fetch!).
        if (hasTabId || (url.isEmpty() && authVal)) {
            if (!m_agentBridgeService) {
                QJsonObject errObj = AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("shell_not_running"),
                    QStringLiteral("AgentBridgeService is unavailable."),
                    space);
                errObj.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
                writeResponseAndDestroy(client, encodeOkEnvelope(reqId, errObj));
                return;
            }
            client->inFlight = true;
            client->reqId = reqId;
            if (client->notifier)
                client->notifier->setEnabled(false);
            if (client->timeoutTimer) {
                client->timeoutTimer->start(clientTimeoutMsFor(QStringLiteral("read"), cmdObj));
            }

            quint64 const targetClientId = client->clientId;
            QPointer<AutomationServer> safeThis(this);
            m_agentBridgeService->handleCommand(
                QStringLiteral("read"),
                cmdObj,
                [safeThis, targetClientId, reqId](QJsonObject const& result) {
                    if (!safeThis)
                        return;
                    QJsonObject payload = result;
                    payload.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
                    safeThis->respondToClientId(targetClientId, encodeOkEnvelope(reqId, payload));
                });
            return;
        }

        // URL-based read on live automation.sock requires explicit auth=true (F2).
        if (!authVal) {
            QJsonObject denied = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("auth_required"),
                QStringLiteral("Signed-in URL reads on live automation.sock require auth=true."),
                space,
                url);
            denied.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
            writeResponseAndDestroy(client, encodeOkEnvelope(reqId, denied));
            return;
        }

        AuthReadRequestParams params;
        params.space = space;
        params.url = url;
        params.includeEmbedded = cmdObj.value(QStringLiteral("include_embedded")).toBool(false);
        params.surfaceOnAuth = cmdObj.value(QStringLiteral("surface_on_auth")).toBool(false);
        params.maxChars = cmdObj.value(QStringLiteral("max_chars")).toInt(0);
        params.timeoutMs = cmdObj.value(QStringLiteral("timeout_ms")).toInt(15000);

        if (!m_authReadService) {
            QJsonObject errObj = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("shell_not_running"),
                QStringLiteral("AuthReadService is unavailable."),
                params.space,
                params.url);
            errObj.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
            writeResponseAndDestroy(client, encodeOkEnvelope(reqId, errObj));
            return;
        }

        // Transition client into async in-flight mode with bounded total timeout.
        client->inFlight = true;
        client->reqId = reqId;
        if (client->notifier)
            client->notifier->setEnabled(false);
        if (client->timeoutTimer) {
            int const opTimeout = std::clamp(
                params.timeoutMs + 2000,
                4000,
                kMaxOperationTimeoutMs);
            client->timeoutTimer->start(opTimeout);
        }

        quint64 const targetClientId = client->clientId;
        QPointer<AutomationServer> safeThis(this);
        m_authReadService->startAuthRead(params, [safeThis, targetClientId, reqId](QJsonObject const& result) {
            if (!safeThis)
                return;
            QJsonObject payload = result;
            payload.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
            safeThis->respondToClientId(targetClientId, encodeOkEnvelope(reqId, payload));
        });
        return;
    }

    writeResponseAndDestroy(
        client,
        encodeErrorEnvelope(
            reqId,
            QStringLiteral("invalid_request"),
            QStringLiteral("unsupported automation command '%1'").arg(cmdType)));
}

AutomationServer::PendingClient* AutomationServer::findClientById(quint64 clientId) const
{
    for (PendingClient* c : m_clients) {
        if (c && c->clientId == clientId)
            return c;
    }
    return nullptr;
}

void AutomationServer::respondToClientId(quint64 clientId, QByteArray const& responseJsonLine)
{
    PendingClient* client = findClientById(clientId);
    if (!client)
        return;
    writeResponseAndDestroy(client, responseJsonLine);
}

void AutomationServer::writeResponseAndDestroy(PendingClient* client, QByteArray const& responseJsonLine)
{
    if (!client)
        return;
    if (client->writing || client->fd < 0 || responseJsonLine.isEmpty()) {
        destroyClient(client);
        return;
    }

    // During synchronous server stop(), do a single best-effort non-blocking send and close immediately.
    if (m_stopping) {
        client->writing = true;
        (void)::send(client->fd, responseJsonLine.constData(), static_cast<size_t>(responseJsonLine.size()), MSG_DONTWAIT | MSG_NOSIGNAL);
        destroyClient(client);
        return;
    }

    // S4: Queue response bytes and flush non-blockingly via QSocketNotifier(Write)
    // with a bounded write deadline so slow local clients can never freeze the GUI thread.
    client->writing = true;
    client->writeBuffer = responseJsonLine;
    client->writeOffset = 0;
    if (client->notifier)
        client->notifier->setEnabled(false);
    if (client->timeoutTimer)
        client->timeoutTimer->start(m_writeTimeoutMs);

    flushClientWrite(client);
}

void AutomationServer::flushClientWrite(PendingClient* client)
{
    if (!client || client->fd < 0) {
        destroyClient(client);
        return;
    }

    while (client->writeOffset < client->writeBuffer.size()) {
        ssize_t const n = ::send(
            client->fd,
            client->writeBuffer.constData() + client->writeOffset,
            static_cast<size_t>(client->writeBuffer.size() - client->writeOffset),
            MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            client->writeOffset += static_cast<qsizetype>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!client->writeNotifier) {
                client->writeNotifier = new QSocketNotifier(client->fd, QSocketNotifier::Write, this);
                connect(client->writeNotifier, &QSocketNotifier::activated, this, [this, client]() {
                    flushClientWrite(client);
                });
            }
            client->writeNotifier->setEnabled(true);
            return;
        }
        // Peer disconnected or socket error.
        destroyClient(client);
        return;
    }

    destroyClient(client);
}

void AutomationServer::destroyClient(PendingClient* client)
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
    if (client->writeNotifier) {
        client->writeNotifier->setEnabled(false);
        delete client->writeNotifier;
        client->writeNotifier = nullptr;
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

bool AutomationServer::sendRawRequest(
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
            *outError = QStringLiteral("automation socket does not exist");
        return false;
    }
    if (S_ISLNK(st.st_mode) || !S_ISSOCK(st.st_mode) || st.st_uid != ::geteuid()) {
        if (outError)
            *outError = QStringLiteral("refusing to connect to insecure automation socket");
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
            *outError = QStringLiteral("failed to connect to automation socket");
        return false;
    }

    QByteArray framed = requestJsonLine;
    if (!framed.endsWith('\n'))
        framed.append('\n');

    if (!write_all_with_timeout(fd, framed, timeoutMs)) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("failed writing automation request");
        return false;
    }

    if (!read_line_with_timeout(fd, outResponseLine, kMaxResponseBytes, timeoutMs)) {
        ::close(fd);
        if (outError)
            *outError = QStringLiteral("failed reading automation response");
        return false;
    }
    ::close(fd);
    return true;
}

}
