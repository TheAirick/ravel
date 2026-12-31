#include "automation/AutomationServer.h"

#include "automation/AuthReadPolicy.h"
#include "config/RavelConfig.h"
#include "ipc/UnixSocketHelpers.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSocketNotifier>
#include <QTimer>
#include <QScopedValueRollback>

#include <algorithm>
#include <cerrno>
#include <iostream>
#include <memory>
#include <sys/socket.h>

namespace Ravel {

using UnixSocket::encodeErrorEnvelope;
static_assert(AutomationServer::kProtocolVersion == UnixSocket::kProtocolVersion);

struct AutomationServer::PendingClient : UnixSocket::Client {
    using UnixSocket::Client::Client;

    ~PendingClient()
    {
        if (writeNotifier) {
            writeNotifier->setEnabled(false);
            delete writeNotifier;
        }
    }

    quint64 clientId { 0 };
    qint64 reqId { 0 };
    QSocketNotifier* writeNotifier { nullptr };
    QByteArray writeBuffer;
    std::function<bool()> canDeliver;
    qsizetype writeOffset { 0 };
    bool inFlight { false };
    bool writing { false };
};

namespace {

QByteArray encodeOkEnvelope(qint64 id, QJsonObject const& payload)
{
    QByteArray const line = UnixSocket::encodeOkEnvelope(id, payload);
    // The 4 MiB limit excludes the terminating newline.
    if (static_cast<size_t>(line.size()) <= AutomationServer::kMaxResponseBytes + 1)
        return line;
    QJsonObject errPayload = AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("error"),
        QStringLiteral("load_failed"),
        QStringLiteral("Extracted response exceeded 4 MiB safety limit."));
    errPayload.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
    return UnixSocket::encodeOkEnvelope(id, errPayload);
}

}

AutomationServer::AutomationServer(QObject* parent)
    : QObject(parent)
    , m_listener(std::make_unique<UnixSocket::Listener>())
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
    return std::clamp(requestedTimeout, 2000, kMaxOperationTimeoutMs - 3000) + 3000;
}

QString AutomationServer::defaultSocketPath()
{
#if RAVEL_BUILD_TESTS
    QString const envOverride = qEnvironmentVariable("RAVEL_AUTOMATION_SOCKET").trimmed();
    if (!envOverride.isEmpty())
        return envOverride;
#endif
    QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!UnixSocket::privateRuntime(runtimeDir))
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

bool AutomationServer::isListening() const
{
    return m_listener->isListening();
}

QString AutomationServer::socketPath() const
{
    return m_listener->path();
}

bool AutomationServer::startListening(QString const& socketPath, QString* outError, bool* outAlreadyRunning)
{
    stop();
    return m_listener->start(socketPath, QStringLiteral("automation"), 16,
        encodeErrorEnvelope(0, QStringLiteral("internal"), QStringLiteral("too many concurrent automation clients")), this,
        [this] { handleNewConnection(); }, outError, outAlreadyRunning);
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
            UnixSocket::sendNow(c->fd, line);
        }
        destroyClient(c);
    }

    m_listener->stop();
    m_stopping = false;
}

void AutomationServer::handleNewConnection()
{
    while (auto* client = m_listener->acceptClient(this, m_clients, kHandshakeTimeoutMs, &AutomationServer::handleClientReadable)) {
        client->clientId = m_nextClientId++;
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
    if (!client || client->fd < 0 || client->writing)
        return;
    if (client->inFlight) {
        // This endpoint accepts one request. EOF or another frame cancels its work.
        char byte;
        auto const n = ::recv(client->fd, &byte, 1, MSG_DONTWAIT | MSG_PEEK);
        if (n >= 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK))
            destroyClient(client);
        return;
    }

    QScopedValueRollback clientScope(automationClient, QPointer<QObject>(client->timeoutTimer));
    switch (UnixSocket::readRequest(*client, kMaxPayloadBytes)) {
    case UnixSocket::ReadResult::Pending:
        return;
    case UnixSocket::ReadResult::Closed:
        destroyClient(client);
        return;
    case UnixSocket::ReadResult::TooLarge:
        writeResponseAndDestroy(
            client,
            encodeErrorEnvelope(0, QStringLiteral("frame_too_large"), QStringLiteral("automation payload exceeds 64 KiB limit")));
        return;
    case UnixSocket::ReadResult::Ready:
        break;
    }

    QByteArray const line = client->buffer;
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
    qint64 const reqId = obj.value(QStringLiteral("id")).toInteger(-1);
    if (reqId < 0) {
        writeResponseAndDestroy(client, encodeErrorEnvelope(0, QStringLiteral("invalid_request"), QStringLiteral("Invalid request number")));
        return;
    }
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
        if (client->timeoutTimer) {
            client->timeoutTimer->start(clientTimeoutMsFor(cmdType, cmdObj));
        }

        quint64 const targetClientId = client->clientId;
        QPointer<AutomationServer> safeThis(this);
        m_agentBridgeService->handleCommand(cmdType, cmdObj, [safeThis, targetClientId, reqId](QJsonObject const& result) {
            if (!safeThis)
                return;
            QJsonObject payload = result;
            if (auto* pending = safeThis->findClientById(targetClientId); pending && safeThis->m_agentBridgeService)
                pending->canDeliver = safeThis->m_agentBridgeService->deliveryGuard(result);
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
                    if (auto* pending = safeThis->findClientById(targetClientId); pending && safeThis->m_agentBridgeService)
                        pending->canDeliver = safeThis->m_agentBridgeService->deliveryGuard(result);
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
        if (!client->canDeliver || client->canDeliver())
            UnixSocket::sendNow(client->fd, responseJsonLine);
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
        if (client->canDeliver && !client->canDeliver()) {
            destroyClient(client);
            return;
        }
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
    UnixSocket::destroyClient(m_clients, client);
}

bool AutomationServer::sendRawRequest(
    QString const& socketPath,
    QByteArray const& requestJsonLine,
    QByteArray& outResponseLine,
    QString* outError,
    int timeoutMs)
{
    return UnixSocket::sendRawRequest(QStringLiteral("automation"), socketPath, requestJsonLine,
        outResponseLine, outError, timeoutMs, kMaxResponseBytes);
}

}
