#pragma once

#include <QByteArray>
#include <QObject>
#include <QSocketNotifier>
#include <QString>
#include <QTimer>

#include <cstddef>
#include <sys/types.h>
#include <vector>

namespace Ravel {

// Local single-instance Unix domain socket handoff ($XDG_RUNTIME_DIR/ravel/shell-handoff.sock)
// for instant Little Arc Peek and external URL delivery (xdg-open / `ravel-shell --peek`).
// Actions: `open` (URL into the main window), `peek` (URL into Peek) and `raise` (no URL: a
// second plain launch such as the dock icon brings the running window forward and exits).
// Enforces 0700 parent dir, 0600 socket perms, stale-socket connect-test safety, bounded
// <= 160 KiB single-line JSON (room for any URL that fits in one command-line argument), and
// strict HTTP(S)/normalized-search URL validation.
class ShellHandoff final : public QObject {
    Q_OBJECT

public:
    // RAV-57 M3: bigger than Linux's 128 KiB limit on one argument, so any link another app can
    // pass on a command line also fits through the handoff to a running Ravel.
    static constexpr size_t kMaxPayloadBytes = 160 * 1024;
    static constexpr int kDefaultClientTimeoutMs = 1000;
    static constexpr int kDefaultServerClientReadTimeoutMs = 500;

    enum class SendStatus {
        Accepted,
        Rejected,
        PeerError,
        NoRunningInstance,
    };

    struct ParsedRequest {
        QString action;
        QString normalizedUrl;
    };

    explicit ShellHandoff(QObject* parent = nullptr);
    ~ShellHandoff() override;

    static QString defaultSocketPath();
    static bool isSafeAction(QString const& action);

    // Strictly validates and normalizes an external handoff URL.
    // - Allows empty string (caller decides per action, e.g., empty `--peek` opens focused URL bar).
    // - Rejects control chars, local filesystem paths (`/foo`, `\foo`), and unsafe schemes
    //   (`javascript:`, `file:`, `data:`, `blob:`, `vbscript:`, `about:`, `ftp:`, etc.).
    // - Allows `http://`, `https://`, `host:port` (e.g. `localhost:8080`), bare domains
    //   (`example.com` -> `https://example.com/`), and safe normalized search queries.
    static bool validateHandoffUrl(QString const& rawUrl, QString& outNormalizedUrl, QString* outError = nullptr);

    // Parses and validates a single-line JSON handoff request payload (<= kMaxPayloadBytes).
    static bool parseRequestLine(QByteArray const& line, ParsedRequest& outRequest, QString* outError = nullptr);

    // Serializes a bounded single-line JSON request (terminated by '\n').
    static QByteArray serializeRequestLine(QString const& action, QString const& url);

    // Connects to an existing ravel-shell handoff socket and forwards a request.
    static SendStatus sendRequest(
        QString const& socketPath,
        QString const& action,
        QString const& url,
        QString* outError = nullptr,
        int timeoutMs = kDefaultClientTimeoutMs);

    // Single-instance claim (RAV-56): an exclusive flock on `shell.lock` next to the handoff
    // socket, taken before the engine starts, so two launches a few ms apart can't both start a
    // browser on the same profile. Held: returns the open fd (keep it for the process's life; the
    // kernel releases it when the process ends). Another instance holds it: returns -1 with
    // `outHeldByOther` true. Any other failure: -1 with `outHeldByOther` false (callers start
    // anyway, as before single-instance existed).
    static int claimInstanceLock(QString const& socketPath, bool* outHeldByOther, QString* outError = nullptr);

    // Starts listening on `socketPath` (creating a 0700 parent dir and 0600 socket).
    // Safely recovers stale sockets after a connect-test; never unlinks a live peer's socket.
    bool startListening(QString const& socketPath, QString* outError = nullptr, bool* outAlreadyRunning = nullptr);
    void stop();

    bool isListening() const { return m_listenFd >= 0; }
    QString socketPath() const { return m_boundPath; }

signals:
    void requestReceived(QString const& action, QString const& normalizedUrl);

private:
    struct PendingClient {
        int fd { -1 };
        QSocketNotifier* notifier { nullptr };
        QTimer* timeoutTimer { nullptr };
        QByteArray buffer;
    };

    void handleNewConnection();
    void handleClientReadable(PendingClient* client);
    void finishClient(PendingClient* client, bool ok, QString const& errorMessage);
    void destroyClient(PendingClient* client);

    int m_listenFd { -1 };
    QSocketNotifier* m_acceptNotifier { nullptr };
    QString m_boundPath;
    dev_t m_boundDev { 0 };
    ino_t m_boundIno { 0 };
    bool m_hasBoundStat { false };
    std::vector<PendingClient*> m_clients;
};

}
