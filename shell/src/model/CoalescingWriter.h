#pragma once

#include <QtGlobal>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <pthread.h>
#include <thread>
#include <utility>

namespace Ravel {

// One pending snapshot per store. The worker never holds the queue lock during
// encoding or I/O. Each store serializes commits with its own synchronous writes
// and checks the sequence under that write lock, after any slow encoding.
template<typename Job>
class CoalescingWriter {
public:
    enum class Shutdown { Drain, Discard };

    CoalescingWriter(char const* name, std::function<void(Job)> write)
        : m_name(name)
        , m_write(std::move(write))
    {
    }

    ~CoalescingWriter() { shutdown(Shutdown::Drain); }

    template<typename Capture>
    bool submit(Capture capture, bool* replaced = nullptr)
    {
        {
            std::lock_guard lock(m_mutex);
            if (m_stop)
                return false;
            if (replaced)
                *replaced = m_pending.has_value();
            m_pending = capture(m_nextSeq++);
            if (!m_thread.joinable())
                m_thread = std::thread([this] { run(); });
        }
        m_wake.notify_one();
        return true;
    }

    quint64 reserveSyncWrite(bool* replaced = nullptr)
    {
        std::lock_guard lock(m_mutex);
        if (replaced)
            *replaced = m_pending.has_value();
        m_pending.reset();
        m_idle.notify_all();
        return m_nextSeq++;
    }

    bool hasNewer(quint64 seq) const
    {
        std::lock_guard lock(m_mutex);
        return m_nextSeq > seq + 1;
    }

    bool busy() const
    {
        std::lock_guard lock(m_mutex);
        return m_inFlight || m_pending.has_value();
    }

    bool waitForIdle(int timeoutMs)
    {
        std::unique_lock lock(m_mutex);
        return m_idle.wait_for(lock, std::chrono::milliseconds(std::max(0, timeoutMs)), [this] {
            return !m_inFlight && !m_pending;
        });
    }

    void shutdown(Shutdown mode)
    {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
            if (mode == Shutdown::Discard)
                m_pending.reset();
        }
        m_wake.notify_all();
        m_idle.notify_all();
        if (m_thread.joinable())
            m_thread.join();
    }

private:
    void run()
    {
        pthread_setname_np(pthread_self(), m_name);
        for (;;) {
            Job job;
            {
                std::unique_lock lock(m_mutex);
                m_wake.wait(lock, [this] { return m_stop || m_pending; });
                if (!m_pending)
                    return;
                job = std::move(*m_pending);
                m_pending.reset();
                m_inFlight = true;
            }
            m_write(std::move(job));
            {
                std::lock_guard lock(m_mutex);
                m_inFlight = false;
            }
            m_idle.notify_all();
        }
    }

    char const* m_name;
    std::function<void(Job)> m_write;
    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::optional<Job> m_pending;
    bool m_inFlight { false };
    bool m_stop { false };
    quint64 m_nextSeq { 1 };
    std::thread m_thread;
};

} // namespace Ravel
