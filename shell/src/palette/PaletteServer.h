#pragma once

#include <QByteArray>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>

#include <cstddef>
#include <memory>
#include <vector>

namespace Ravel {

namespace UnixSocket {
class Listener;
struct Client;
}

class PaletteProvider;
class RavelConfig;

// Local Unix domain socket server (`$XDG_RUNTIME_DIR/ravel/palette.sock`) for sub-10ms
// external OS launcher queries (`palette_list`, `palette_exec`, `palette_launchers`).
// Mirrors ShellHandoff's hardened security model: 0700 parent dir (refuse pre-existing
// insecure dir), 0600 socket perms, owner UID check, stale-socket connect probe, and
// bounded <= 64 KiB single-line NDJSON v1 frames with 2 s read timeout.
class PaletteServer final : public QObject {
    Q_OBJECT

public:
    static constexpr size_t kMaxPayloadBytes = 64 * 1024;
    static constexpr int kClientReadTimeoutMs = 2000;
    static constexpr int kProtocolVersion = 1;

    explicit PaletteServer(QObject* parent = nullptr);
    ~PaletteServer() override;

    static QString defaultSocketPath();

    void setProvider(PaletteProvider* provider);
    void setConfig(RavelConfig* config);

    // Dynamically starts/stops listening on `socketPath` as RavelConfig::paletteEnabled changes.
    void bindDynamicConfig(QString const& socketPath, RavelConfig* config);

    bool startListening(QString const& socketPath, QString* outError = nullptr, bool* outAlreadyRunning = nullptr);
    void stop();

    bool isListening() const;
    QString socketPath() const;

    // Synchronous test/verification client helper for sending one NDJSON request line
    // and reading the single-line JSON response.
    static bool sendRawRequest(
        QString const& socketPath,
        QByteArray const& requestJsonLine,
        QByteArray& outResponseLine,
        QString* outError = nullptr,
        int timeoutMs = kClientReadTimeoutMs);

private:
    struct PendingClient;
    void flushClientWrite(PendingClient* client);

    void syncListeningToConfig();
    void handleNewConnection();
    void handleClientReadable(PendingClient* client);
    QByteArray handleRequestLine(QByteArray const& line);
    void writeResponseAndDestroy(PendingClient* client, QByteArray const& responseJsonLine);
    void destroyClient(PendingClient* client);

    QPointer<PaletteProvider> m_provider;
    QPointer<RavelConfig> m_config;
    QMetaObject::Connection m_configConn;
    QString m_dynamicSocketPath;
    bool m_dynamicBound { false };

    std::unique_ptr<UnixSocket::Listener> m_listener;
    std::vector<PendingClient*> m_clients;
};

}
