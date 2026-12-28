#pragma once

#include <QList>
#include <QString>

#include <atomic>
#include <cstdint>
#include <thread>

class QQmlApplicationEngine;
class QQmlError;

namespace Ravel {

// RAV-471: Loopback HTTP fixture server for --verify-external-scheme.
// Routes:
//   /signin     page with direct link, HTTP 302 link, JS redirect button, target="_blank" 302 link,
//               and denied/shell/missing/loopback/unregistered scheme links
//   /oauth-302  302 Found -> unityhub://login?code=SECRET_302_471&state=x%26y#frag=SECRET_302_FRAG
//   /plain      plain destination page to verify navigation cancels pending prompts
class ExternalSchemeFixtureServer {
public:
    ExternalSchemeFixtureServer() = default;
    ~ExternalSchemeFixtureServer();
    ExternalSchemeFixtureServer(ExternalSchemeFixtureServer const&) = delete;
    ExternalSchemeFixtureServer& operator=(ExternalSchemeFixtureServer const&) = delete;

    bool start(uint32_t ipv4HostOrder = 0x7f000001u);
    void stop();
    QString baseUrl() const;

private:
    void runLoop();
    void handleClient(int fd);

    int m_listenFd { -1 };
    uint32_t m_address { 0 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
};

// --verify-external-scheme: real-engine end-to-end verification of external desktop app protocol
// handoff across normal tabs, HTTP 302 redirects, JS redirects, target="_blank" staging views,
// Split View, Mini Ravel (PeekWindow), Private Space isolation, TOCTOU & handler-identity binding,
// denied/shell/missing/loopback refusal, and OAuth token privacy across UI, disk, and stderr.
void runExternalSchemeVerify(
    QQmlApplicationEngine& engine,
    ExternalSchemeFixtureServer const& server,
    QList<QQmlError> const& qmlWarnings);

} // namespace Ravel
