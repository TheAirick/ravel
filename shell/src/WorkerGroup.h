#pragma once

#include <QCoreApplication>
#include <QScopeGuard>
#include <QThreadPool>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace Ravel {

// Tasks own their inputs. Only queued GUI completions may touch the owner.
// Closing the posting gate is synchronized with invokeMethod, so even a slow
// task that outlives the bounded wait cannot call into a destroyed application.
class WorkerGroup {
    struct State {
        std::mutex mutex;
        std::condition_variable idle;
        int active { 0 };
        std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
    };

public:
    WorkerGroup() = default;
    explicit WorkerGroup(QObject* owner)
    {
        if (auto* app = QCoreApplication::instance())
            QObject::connect(app, &QCoreApplication::aboutToQuit, owner, [this] { stop(); });
    }
    ~WorkerGroup() { stop(); }

    bool idle() const
    {
        std::lock_guard lock(m_state->mutex);
        return !m_state->active;
    }

    void stop()
    {
        std::unique_lock lock(m_state->mutex);
        if (m_state->alive->exchange(false))
            m_state->idle.wait_for(lock, std::chrono::seconds(3), [&] { return !m_state->active; });
    }

    template<typename Task>
    bool start(Task task, int priority = 0)
    {
        auto state = m_state;
        std::lock_guard lock(state->mutex);
        if (!state->alive->load())
            return false;
        ++state->active;
        QThreadPool::globalInstance()->start([state, task = std::move(task)] {
            auto finished = qScopeGuard([&] {
                std::lock_guard guard(state->mutex);
                if (!--state->active)
                    state->idle.notify_all();
            });
            task([&](auto completion) {
                std::lock_guard guard(state->mutex);
                auto alive = state->alive;
                if (!alive->load())
                    return;
                QMetaObject::invokeMethod(QCoreApplication::instance(), [alive, completion = std::move(completion)]() mutable {
                    if (alive->load())
                        completion();
                }, Qt::QueuedConnection);
            });
        }, priority);
        return true;
    }

private:
    std::shared_ptr<State> m_state = std::make_shared<State>();
};

}
