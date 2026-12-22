#pragma once

#include <QList>
#include <QMultiHash>
#include <QString>
#include <QStringList>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>

class QQmlApplicationEngine;
class QQmlError;

namespace Ravel {

// Loopback HTTP server for --verify-before-unload. Routes:
//   /dirty?id=T   textarea + beforeunload prompt + pagehide beacon
//   /clean?id=T   no beforeunload handler + pagehide beacon
//   /hang         beforeunload infinite loop to exercise the close timeout
//   /beacon       records pagehide deliveries (query params id & ev)
//   /delivered    answers only once /beacon?id=T has arrived (the pages above wait for it in pagehide)
class BeforeUnloadFixtureServer {
public:
    BeforeUnloadFixtureServer() = default;
    ~BeforeUnloadFixtureServer();
    BeforeUnloadFixtureServer(BeforeUnloadFixtureServer const&) = delete;
    BeforeUnloadFixtureServer& operator=(BeforeUnloadFixtureServer const&) = delete;

    bool start(uint32_t ipv4HostOrder = 0x7f000001u);
    void stop();
    QString baseUrl() const;
    bool hasBeacon(QString const& id) const;
    QStringList beaconsSnapshot() const;

private:
    void runLoop();
    void handleClient(int fd);

    int m_listenFd { -1 };
    uint32_t m_address { 0 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    mutable std::mutex m_mutex;
    QStringList m_beacons;
    // Connections waiting on /delivered, by beacon id. Server thread only (and stop(), once it joined).
    QMultiHash<QString, int> m_waitingForBeacon;
    std::thread m_thread;
};

// --verify-before-unload: end-to-end check of the "This page has changes that may not be saved."
// [Leave] [Stay] prompt, pagehide beacon delivery, sleep/unload bypass, Automation Space prompt
// visibility, hung-page close timeout, and multi-tab window close Stay-cancel / Leave-drain.
void runBeforeUnloadVerify(
    QQmlApplicationEngine& engine,
    BeforeUnloadFixtureServer const& server,
    QList<QQmlError> const& qmlWarnings);

}
