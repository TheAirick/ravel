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
    std::atomic<int> redirectStarts { 0 };
    std::atomic<int> leavingHits { 0 };
    std::atomic<int> forbiddenHits { 0 };
    std::atomic<int> forbiddenCookies { 0 };
    std::atomic<uint16_t> sharedAssetPort { 0 };
    std::atomic<int> sharedStyles { 0 };
    std::atomic<int> sharedScripts { 0 };
    std::atomic<int> captionRedirects { 0 };
    std::atomic<int> foreignSecretHits { 0 };
    std::atomic<int> lightweightJsCanaryHits { 0 };
    std::atomic<int> smartPictures { 0 };
    std::atomic<int> smartPosts { 0 };
    std::atomic<int> smartSignedOut { 0 };
    std::atomic<int> smartSignedIn { 0 };
    int requestCount() const { return m_requestCount.load(std::memory_order_acquire); }
    int rav151StoreHits() const { return m_rav151StoreHits.load(std::memory_order_acquire); }
    int rav151BusyStoreHits() const { return m_rav151BusyStoreHits.load(std::memory_order_acquire); }
    int rav151PostHits() const { return m_rav151PostHits.load(std::memory_order_acquire); }
    int rav151GetResultHits() const { return m_rav151GetResultHits.load(std::memory_order_acquire); }
    // /slow-download sends the first half of a file and keeps the rest until this is called.
    static constexpr int kSlowDownloadBytes = 128 * 1024;
    void finishSlowDownloads() { m_finishSlowDownloads.store(true, std::memory_order_release); }
    void setRav151StoreShouldHang(bool hang) { m_rav151StoreShouldHang.store(hang, std::memory_order_release); }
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
    std::atomic<int> m_rav151StoreHits { 0 };
    std::atomic<int> m_rav151BusyStoreHits { 0 };
    std::atomic<int> m_rav151PostHits { 0 };
    std::atomic<int> m_rav151GetResultHits { 0 };
    std::atomic<bool> m_rav151StoreShouldHang { false };
    std::atomic<bool> m_finishSlowDownloads { false };
    std::thread m_thread;
    QByteArray m_contextActionsHtml;
    QByteArray m_contextActionsHostileHtml;
    QByteArray m_autofillLoginHtml;
    QByteArray m_autofillSpaHtml;
    QByteArray m_autofillOtherHtml;
};

} // namespace Ravel
