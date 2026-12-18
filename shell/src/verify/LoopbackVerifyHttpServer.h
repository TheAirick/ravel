#pragma once

#include <QByteArray>

#include <atomic>
#include <cstdint>
#include <thread>

namespace Ravel {

// Tiny deterministic loopback HTTP server (127.0.0.1, ephemeral port) used exclusively by
// built-in `--verify-*` gates so real HTTP IPC handoff & rendering run 100% offline.
class LoopbackVerifyHttpServer final {
public:
    LoopbackVerifyHttpServer() = default;
    ~LoopbackVerifyHttpServer();

    bool start(uint32_t bindHostOrder = 0x7f000001u);
    void stop();

    uint16_t port() const { return m_port; }
    int requestCount() const { return m_requestCount.load(std::memory_order_acquire); }
    void setContextActionsHtml(QByteArray html);
    void setContextActionsHostileHtml(QByteArray html);
    void setAutofillLoginHtml(QByteArray html);
    void setAutofillSpaHtml(QByteArray html);
    void setAutofillOtherHtml(QByteArray html);

private:
    void runLoop();

    int m_listenFd { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::atomic<int> m_requestCount { 0 };
    std::thread m_thread;
    QByteArray m_contextActionsHtml;
    QByteArray m_contextActionsHostileHtml;
    QByteArray m_autofillLoginHtml;
    QByteArray m_autofillSpaHtml;
    QByteArray m_autofillOtherHtml;
};

} // namespace Ravel
