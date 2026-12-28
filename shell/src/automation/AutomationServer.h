#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QSocketNotifier>
#include <QString>
#include <QTimer>

#include <cstddef>
#include <functional>
#include <sys/types.h>
#include <vector>

namespace Ravel {

class RavelConfig;

struct AuthReadRequestParams {
    QString space;
    QString url;
    bool includeEmbedded { false };
    bool surfaceOnAuth { false };
    int maxChars { 0 };       // 0 = unbounded (up to response cap)
    int timeoutMs { 15000 };  // clamped to 2000..30000
};

class AuthReadBackend {
public:
    using CompletionCallback = std::function<void(QJsonObject const& result)>;
    virtual ~AuthReadBackend() = default;

    virtual void startAuthRead(AuthReadRequestParams const& params, CompletionCallback callback) = 0;
    // Synchronous backends can override this fallback. The live service
    // implements only the asynchronous path so it can wait for DNS.
    virtual QJsonObject handleOpenVisible(QString const&, QString const&)
    {
        return { { QStringLiteral("ok"), false }, { QStringLiteral("status"), QStringLiteral("error") },
            { QStringLiteral("reason"), QStringLiteral("unsupported_action") } };
    }
    virtual void handleOpenVisibleAsync(QString const& spaceQuery, QString const& rawUrl, CompletionCallback callback)
    {
        if (callback)
            callback(handleOpenVisible(spaceQuery, rawUrl));
    }
    virtual QJsonObject handleSpaceAction(QString const& spaceQuery, QString const& action) = 0;
    virtual void cancelAll() = 0;
};

class AgentBridgeBackend {
public:
    using CompletionCallback = std::function<void(QJsonObject const& result)>;
    virtual ~AgentBridgeBackend() = default;

    virtual void handleCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback) = 0;
    virtual void cancelAll() = 0;
};

// Local Unix domain socket server (`$XDG_RUNTIME_DIR/ravel/automation.sock`) for live-shell
// opt-in signed-in background reads and visible reconnect tabs (RAV-37).
// Strictly mirrors PaletteServer/ShellHandoff security hardening:
//   - 0700 parent directory (refuses pre-existing insecure dir or symlink)
//   - 0600 socket file owned by effective UID
//   - stale-socket connect probe (never clobbers a live peer)
//   - bounded <= 64 KiB single-line NDJSON v1 request frames, 4 MiB response cap
//   - 2s initial request handshake timeout + bounded total operation timeout
//   - ONLY bound when RavelConfig::automationEnabled() == true; immediately unbound when false.
class AutomationServer final : public QObject {
    Q_OBJECT

public:
    static constexpr size_t kMaxPayloadBytes = 64 * 1024;
    static constexpr size_t kMaxResponseBytes = 4 * 1024 * 1024;
    static constexpr int kHandshakeTimeoutMs = 2000;
    static constexpr int kWriteTimeoutMs = 2000;
    static constexpr int kMaxOperationTimeoutMs = 35000;
    static constexpr int kProtocolVersion = 1;

    explicit AutomationServer(QObject* parent = nullptr);
    ~AutomationServer() override;

    static QString defaultSocketPath();
    // How long a client waits for an agent-bridge command before it is answered `timeout`
    // (requested timeout_ms, or wait's ms, + 3 s, clamped to 5..35 s).
    static int clientTimeoutMsFor(QString const& cmdType, QJsonObject const& cmdObj);

    void setConfig(RavelConfig* config);
    void setAuthReadService(AuthReadBackend* service);
    void setAgentBridgeService(AgentBridgeBackend* service);

    // Dynamically binds/unbinds `socketPath` as RavelConfig::automationEnabled changes.
    // Never binds when automationEnabled() == false.
    void bindDynamicConfig(QString const& socketPath, RavelConfig* config);

    bool startListening(QString const& socketPath, QString* outError = nullptr, bool* outAlreadyRunning = nullptr);
    void stop();

    bool isListening() const { return m_listenFd >= 0; }
    QString socketPath() const { return m_boundPath; }
    int activeClientCount() const { return static_cast<int>(m_clients.size()); }
    void setWriteTimeoutForTesting(int timeoutMs) { m_writeTimeoutMs = timeoutMs > 0 ? timeoutMs : kWriteTimeoutMs; }

    // Synchronous test/verification client helper for sending one NDJSON request line
    // and reading the single-line JSON response.
    static bool sendRawRequest(
        QString const& socketPath,
        QByteArray const& requestJsonLine,
        QByteArray& outResponseLine,
        QString* outError = nullptr,
        int timeoutMs = 20000);

private:
    struct PendingClient {
        quint64 clientId { 0 };
        qint64 reqId { 0 };
        int fd { -1 };
        QSocketNotifier* notifier { nullptr };
        QSocketNotifier* writeNotifier { nullptr };
        QTimer* timeoutTimer { nullptr };
        QByteArray buffer;
        QByteArray writeBuffer;
        qsizetype writeOffset { 0 };
        bool inFlight { false };
        bool writing { false };
    };

    void syncListeningToConfig();
    void handleNewConnection();
    void handleClientReadable(PendingClient* client);
    void flushClientWrite(PendingClient* client);
    void dispatchRequestLine(PendingClient* client, QByteArray const& line);
    void respondToClientId(quint64 clientId, QByteArray const& responseJsonLine);
    void writeResponseAndDestroy(PendingClient* client, QByteArray const& responseJsonLine);
    void destroyClient(PendingClient* client);
    PendingClient* findClientById(quint64 clientId) const;

    QPointer<RavelConfig> m_config;
    AuthReadBackend* m_authReadService { nullptr };
    AgentBridgeBackend* m_agentBridgeService { nullptr };
    QMetaObject::Connection m_configConn;
    QString m_dynamicSocketPath;
    bool m_dynamicBound { false };
    bool m_stopping { false };
    int m_writeTimeoutMs { kWriteTimeoutMs };

    int m_listenFd { -1 };
    QSocketNotifier* m_acceptNotifier { nullptr };
    QString m_boundPath;
    dev_t m_boundDev { 0 };
    ino_t m_boundIno { 0 };
    bool m_hasBoundStat { false };
    quint64 m_nextClientId { 1 };
    std::vector<PendingClient*> m_clients;
};

}
