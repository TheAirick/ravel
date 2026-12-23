#pragma once

#include <QList>
#include <QString>

#include <atomic>
#include <cstdint>
#include <thread>

class QQmlApplicationEngine;
class QQmlError;

namespace Ravel {

// RAV-57 M6: a tiny loopback HTTP server for --verify-download-flood, on its own thread so pages
// and downloads keep loading while the GUI thread waits. Bind one per site (127.0.0.1 and
// 127.0.0.2 are two different sites to Ravel). Routes:
//   /flood?n=N&t=T        a page that clicks N <a download> links to /dl?t=T&i=0..N-1 on load
//   /click-flood?t=T      a page that downloads T-0 on load, T-1 when the page is clicked and
//                         T-2 on its own 1.5 s after the click
//   /plain                a plain page
//   /dl?t=T&i=K           an attachment named "T-K.txt"
//   /fail-first?t=T       a page with links to two downloads that fail (/dead) and two that work; the
//                         check starts them with window.__start(id)
//   /dead                 hangs up without an answer
class DownloadFloodFixtureServer {
public:
    DownloadFloodFixtureServer() = default;
    ~DownloadFloodFixtureServer();
    DownloadFloodFixtureServer(DownloadFloodFixtureServer const&) = delete;
    DownloadFloodFixtureServer& operator=(DownloadFloodFixtureServer const&) = delete;

    bool start(uint32_t ipv4HostOrder);
    void stop();
    QString baseUrl() const;
    int downloadRequests() const { return m_downloadRequests.load(); }

private:
    void runLoop();
    void handleClient(int fd);

    int m_listenFd { -1 };
    uint32_t m_address { 0 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::atomic<int> m_downloadRequests { 0 };
    std::thread m_thread;
};

// --verify-download-flood: "<site> wants to download multiple files" end to end in the real
// shell. A page that starts 12 downloads gets its first file saved and the other 11 held (nothing
// on disk) behind the prompt bar; Allow saves all 11 and is remembered (the next burst is saved
// without asking); Block on another site saves nothing more and is remembered; leaving the page
// drops what is held; a click on the page lets one more download through; one that fails with nothing
// saved doesn't use up the page's first, but only once; no QML warnings.
// Saves light and dark screenshots of the prompt to $RAVEL_DOWNLOAD_SHOT_DIR when set. Exits the
// app with the result.
void runDownloadFloodVerify(QQmlApplicationEngine& engine, DownloadFloodFixtureServer const& siteA,
    DownloadFloodFixtureServer const& siteB, QList<QQmlError> const& qmlWarnings);

}
