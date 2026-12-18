#pragma once

#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QList>
#include <QString>

#include <atomic>
#include <cstdint>
#include <thread>

namespace Ravel {

// Local HTTP fixture server for --verify-content-blocker serving a benign script
// (/app.js), EasyList/EasyPrivacy test scripts (/pagead/conversion.js,
// /analytics-tracking.js), and a cookie banner element (#onetrust-banner-sdk).
class ContentBlockerFixtureServer {
public:
    ContentBlockerFixtureServer() = default;
    ~ContentBlockerFixtureServer();

    bool start(uint32_t ipv4HostOrder = 0x7f000001u);
    void stop();

    QString baseUrl() const { return m_baseUrl; }
    void resetCounters();
    int appHits() const { return m_appHits.load(std::memory_order_acquire); }
    int adHits() const { return m_adHits.load(std::memory_order_acquire); }
    int trackerHits() const { return m_trackerHits.load(std::memory_order_acquire); }

private:
    void acceptLoop();
    void serveClient(int clientFd);

    int m_listenFd { -1 };
    uint16_t m_port { 0 };
    QString m_baseUrl;
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
    std::atomic<int> m_appHits { 0 };
    std::atomic<int> m_adHits { 0 };
    std::atomic<int> m_trackerHits { 0 };
};

void runContentBlockerVerify(
    QQmlApplicationEngine& engine,
    ContentBlockerFixtureServer& server,
    QList<QQmlError> const& qmlWarnings);

}
