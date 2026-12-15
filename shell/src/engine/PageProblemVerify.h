#pragma once

#include <QList>
#include <QString>

#include <atomic>
#include <cstdint>
#include <thread>

class QQmlApplicationEngine;
class QQmlError;

namespace Ravel {

// RAV-56: a tiny loopback HTTP server for --verify-crash, on its own thread so pages keep loading
// while the GUI thread waits. Routes: /crash-page, /pip-page (plain pages), /hang-page (the first
// request gets a page that runs `while (true) {}` shortly after it loads; later requests, such as
// the reload after the hang, get a plain page).
class PageProblemFixtureServer {
public:
    PageProblemFixtureServer() = default;
    ~PageProblemFixtureServer();
    PageProblemFixtureServer(PageProblemFixtureServer const&) = delete;
    PageProblemFixtureServer& operator=(PageProblemFixtureServer const&) = delete;

    bool start();
    void stop();
    QString baseUrl() const;

private:
    void runLoop();
    void handleClient(int fd);

    int m_listenFd { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::atomic<int> m_hangPagesServed { 0 };
    std::thread m_thread;
};

// --verify-crash: the crash card and the "not responding" notice end to end. Kills the sandboxed
// tab's WebContent process and expects the card, Reload brings the page back; a `while (true) {}`
// page shows the notice within the hang threshold, Wait hides it, Reload ends the stuck renderer
// and brings the page back; a page crashing in Picture-in-Picture leaves PiP for its card. Saves
// light and dark screenshots to $RAVEL_CRASH_SHOT_DIR when set. Exits the app with the result.
void runPageProblemVerify(QQmlApplicationEngine& engine, PageProblemFixtureServer const& server, QList<QQmlError> const& qmlWarnings);

}
