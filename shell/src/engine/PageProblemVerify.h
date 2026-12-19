#pragma once

#include <QList>
#include <QString>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

class QQmlApplicationEngine;
class QQmlError;

namespace Ravel {

// RAV-56: a tiny loopback HTTP server for --verify-crash, on its own thread so pages keep loading
// while the GUI thread waits. Routes: /crash-page, /pip-page (plain pages), /hang-page (the first
// request gets a page the gate makes run `while (true) {}`; later requests, such as the reload
// after the hang, get a plain page), /sandboxed-page (served with a CSP `sandbox` header, so
// scripting is off) and /slow-page (answers only after kSlowPageDelayMs, on its own thread).
class PageProblemFixtureServer {
public:
    PageProblemFixtureServer() = default;
    ~PageProblemFixtureServer();
    PageProblemFixtureServer(PageProblemFixtureServer const&) = delete;
    PageProblemFixtureServer& operator=(PageProblemFixtureServer const&) = delete;

    static constexpr int kSlowPageDelayMs = 22000;

    bool start();
    void stop();
    QString baseUrl() const;

private:
    void runLoop();
    void handleClient(int fd);
    void answerSlowly(int fd);

    int m_listenFd { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::atomic<int> m_hangPagesServed { 0 };
    std::atomic<int> m_spontaneousHangPagesServed { 0 };
    std::thread m_thread;
    std::vector<std::thread> m_slowThreads; // only touched on m_thread, joined in stop()
};

// --verify-crash: the crash card and the "not responding" notice end to end. Kills the sandboxed
// tab's WebContent process and expects the card, Reload brings the page back; a `while (true) {}`
// page shows the notice within the hang threshold, Wait hides it, Reload ends the stuck renderer
// and brings the page back; a page with scripting off and a slow first load never show the notice;
// a page crashing in Picture-in-Picture leaves PiP for its card. Saves
// light and dark screenshots to $RAVEL_CRASH_SHOT_DIR when set. Exits the app with the result.
void runPageProblemVerify(QQmlApplicationEngine& engine, PageProblemFixtureServer const& server, QList<QQmlError> const& qmlWarnings);

}
