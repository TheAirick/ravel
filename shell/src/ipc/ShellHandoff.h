#pragma once

#include "media/PipOptions.h"

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

#include <cstddef>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace Ravel {

namespace UnixSocket {
class Listener;
struct Client;
}

// Local single-instance Unix domain socket handoff ($XDG_RUNTIME_DIR/ravel/shell-handoff.sock)
// for instant Little Arc Peek and external URL delivery (xdg-open / `ravel-shell --peek`).
// Actions: `open` (URL into the main window), `peek` (URL into Peek) and `raise` (no URL: a
// second plain launch such as the dock icon brings the running window forward and exits).
// report_problem accepts only an encoded new-issue draft and always targets a shared Space.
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

    // How long a launch waits in all for the Ravel already on this profile (RAV-252): it may still
    // be starting, or be too busy to answer at once.
    static constexpr int kLaunchPatienceMs = 30000;
    // A wait longer than this is mentioned on the terminal.
    static constexpr int kSlowAnswerMs = 1000;

    enum class SendStatus {
        Accepted,
        Rejected,
        // Connected, but no answer in time or the connection was closed without one. Nothing was
        // done with the request and nothing will be: a running Ravel answers before it acts, and
        // doesn't act when the answer can't be delivered (RAV-252). Asking again is safe.
        PeerError,
        NoRunningInstance,
    };

    struct LaunchOutcome {
        enum class Kind {
            HandedOver, // the running Ravel took the request
            StartHere,  // no other Ravel on this profile: this process is the browser
            Rejected,   // the running Ravel refused the request (see `error`)
            GaveUp,     // it didn't answer in time; nothing was opened
            InUse,      // another Ravel has this profile and this launch can't be handed over
        };
        Kind kind { Kind::StartHere };
        int lockFd { -1 };     // StartHere: see claimInstanceLock (-1 with `error`: no lock to be had)
        bool waited { false }; // another Ravel was still starting, or slow to answer
        QString error;
    };
    // Sends the launch's request with the given time limit.
    using LaunchRequest = std::function<SendStatus(int timeoutMs, QString* outError)>;

    struct ParsedRequest {
        QString action;
        QString normalizedUrl;
        PipOptions pip;
    };

    // Unlike a launch, these act before answering and must never be retried automatically.
    using ReportRequestHandler = std::function<bool(QString const&)>;
    void setReportRequestHandler(ReportRequestHandler handler) { m_reportHandler = std::move(handler); }
    using PipRequestHandler = std::function<QJsonObject(QString const&, PipOptions const&)>;
    void setPipRequestHandler(PipRequestHandler handler) { m_pipHandler = std::move(handler); }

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

    // Connects to an existing ravel-shell handoff socket and forwards a request. `timeoutMs` is the
    // limit for the whole exchange; `onSlow` is called once if it takes over kSlowAnswerMs.
    static SendStatus sendRequest(
        QString const& socketPath,
        QString const& action,
        QString const& url,
        QString* outError = nullptr,
        int timeoutMs = kDefaultClientTimeoutMs,
        std::function<void()> const& onSlow = {});

    // Single-instance claim (RAV-56): an exclusive flock on `shell.lock` next to the handoff
    // socket, taken before the engine starts, so two launches a few ms apart can't both start a
    // browser on the same profile. Held: returns the open fd (keep it for the process's life; the
    // kernel releases it when the process ends). Another instance holds it: returns -1 with
    // `outHeldByOther` true. Any other failure: -1 with `outHeldByOther` false (callers start
    // anyway, as before single-instance existed).
    static int claimInstanceLock(QString const& socketPath, bool* outHeldByOther, QString* outError = nullptr);

    // One browser per profile, for every launch (RAV-56, RAV-252): hands this launch to the Ravel
    // on this profile, waiting up to `patienceMs` for one that is still starting or busy, or claims
    // the profile when there is none (also when the other one ends while this waits). Without a
    // `request` (a launch that needs a start of its own) it only claims, and never waits.
    static LaunchOutcome handOverOrClaim(QString const& socketPath, LaunchRequest const& request, bool mayWait,
        int patienceMs = kLaunchPatienceMs, std::function<void()> const& onSlow = {});

    // Starts listening on `socketPath` (creating a 0700 parent dir and 0600 socket).
    // Safely recovers stale sockets after a connect-test; never unlinks a live peer's socket.
    bool startListening(QString const& socketPath, QString* outError = nullptr, bool* outAlreadyRunning = nullptr);
    void stop();

    bool isListening() const;
    QString socketPath() const;

signals:
    void requestReceived(QString const& action, QString const& normalizedUrl);

private:
    using PendingClient = UnixSocket::Client;

    void handleNewConnection();
    // True when the client is finished (and gone).
    bool handleClientReadable(PendingClient* client);
    // Answers and closes. False: the answer couldn't be delivered, the client no longer waits for it.
    bool finishClient(PendingClient* client, bool ok, QString const& errorMessage);
    bool finishClient(PendingClient* client, QJsonObject const& reply);
    ReportRequestHandler m_reportHandler;
    PipRequestHandler m_pipHandler;
    void destroyClient(PendingClient* client);

    std::unique_ptr<UnixSocket::Listener> m_listener;
    std::vector<PendingClient*> m_clients;
};

}
