#pragma once

#include <QByteArray>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QSocketNotifier>
#include <QString>
#include <QTimer>

#include <cstddef>
#include <sys/types.h>
#include <vector>

namespace Ravel {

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

    bool isListening() const { return m_listenFd >= 0; }
    QString socketPath() const { return m_boundPath; }

    // Synchronous test/verification client helper for sending one NDJSON request line
    // and reading the single-line JSON response.
    static bool sendRawRequest(
        QString const& socketPath,
        QByteArray const& requestJsonLine,
        QByteArray& outResponseLine,
        QString* outError = nullptr,
        int timeoutMs = kClientReadTimeoutMs);

private:
    struct PendingClient {
        int fd { -1 };
        QSocketNotifier* notifier { nullptr };
        QTimer* timeoutTimer { nullptr };
        QByteArray buffer;
    };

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

    int m_listenFd { -1 };
    QSocketNotifier* m_acceptNotifier { nullptr };
    QString m_boundPath;
    dev_t m_boundDev { 0 };
    ino_t m_boundIno { 0 };
    bool m_hasBoundStat { false };
    std::vector<PendingClient*> m_clients;
};

}
