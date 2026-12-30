#include "palette/PaletteServer.h"

#include "config/RavelConfig.h"
#include "ipc/UnixSocketHelpers.h"
#include "palette/PaletteProvider.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QTimer>
#include <QVariantMap>

#include <chrono>
#include <iostream>
#include <memory>
#include <thread>

namespace Ravel {

using UnixSocket::encodeErrorEnvelope;
using UnixSocket::encodeOkEnvelope;
static_assert(PaletteServer::kProtocolVersion == UnixSocket::kProtocolVersion);

struct PaletteServer::PendingClient : UnixSocket::Client {
    using UnixSocket::Client::Client;
    ~PendingClient() { delete writer; }
    QSocketNotifier* writer { nullptr };
    qsizetype offset { 0 };
};

PaletteServer::PaletteServer(QObject* parent)
    : QObject(parent)
    , m_listener(std::make_unique<UnixSocket::Listener>())
{
}

PaletteServer::~PaletteServer()
{
    stop();
}

QString PaletteServer::defaultSocketPath()
{
#if RAVEL_BUILD_TESTS
    QString const envOverride = qEnvironmentVariable("RAVEL_PALETTE_SOCKET").trimmed();
    if (!envOverride.isEmpty())
        return envOverride;
#endif
    QString const runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    if (!UnixSocket::privateRuntime(runtimeDir))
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

bool PaletteServer::isListening() const
{
    return m_listener->isListening();
}

QString PaletteServer::socketPath() const
{
    return m_listener->path();
}

bool PaletteServer::startListening(QString const& socketPath, QString* outError, bool* outAlreadyRunning)
{
    stop();
    return m_listener->start(socketPath, QStringLiteral("palette"), 32,
        encodeErrorEnvelope(0, QStringLiteral("internal"), QStringLiteral("too many concurrent palette clients")), this,
        [this] { handleNewConnection(); }, outError, outAlreadyRunning);
}

void PaletteServer::stop()
{
    while (!m_clients.empty())
        destroyClient(m_clients.back());

    m_listener->stop();
}

void PaletteServer::handleNewConnection()
{
    while (auto* client = m_listener->acceptClient(this, m_clients, kClientReadTimeoutMs, &PaletteServer::handleClientReadable)) {
        connect(client->timeoutTimer, &QTimer::timeout, this, [this, client]() {
            if (client->writer) {
                destroyClient(client);
                return;
            }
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

    switch (UnixSocket::readRequest(*client, kMaxPayloadBytes)) {
    case UnixSocket::ReadResult::Pending:
        return;
    case UnixSocket::ReadResult::Closed:
        destroyClient(client);
        return;
    case UnixSocket::ReadResult::TooLarge:
        writeResponseAndDestroy(
            client,
            encodeErrorEnvelope(0, QStringLiteral("frame_too_large"), QStringLiteral("palette payload exceeds 64 KiB limit")));
        return;
    case UnixSocket::ReadResult::Ready:
        break;
    }

    QByteArray const line = client->buffer;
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
    qint64 const reqId = obj.value(QStringLiteral("id")).toInteger(-1);
    if (reqId < 0)
        return encodeErrorEnvelope(0, QStringLiteral("invalid_request"), QStringLiteral("Invalid request number"));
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
    client->notifier->setEnabled(false);
    client->buffer = responseJsonLine;
    client->writer = new QSocketNotifier(client->fd, QSocketNotifier::Write, this);
    connect(client->writer, &QSocketNotifier::activated, this, [this, client] { flushClientWrite(client); });
    client->timeoutTimer->start(500);
    flushClientWrite(client);
}

void PaletteServer::flushClientWrite(PendingClient* client)
{
    while (client->offset < client->buffer.size()) {
        auto const n = ::send(client->fd, client->buffer.constData() + client->offset,
            static_cast<size_t>(client->buffer.size() - client->offset), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0)
            client->offset += n;
        else if (n < 0 && errno == EINTR)
            continue;
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        else
            break;
    }
    destroyClient(client);
}

void PaletteServer::destroyClient(PendingClient* client)
{
    UnixSocket::destroyClient(m_clients, client);
}

bool PaletteServer::sendRawRequest(
    QString const& socketPath,
    QByteArray const& requestJsonLine,
    QByteArray& outResponseLine,
    QString* outError,
    int timeoutMs)
{
    return UnixSocket::sendRawRequest(QStringLiteral("palette"), socketPath, requestJsonLine,
        outResponseLine, outError, timeoutMs, 4 * 1024 * 1024);
}

}
