#pragma once

#include <AK/Function.h>
#include <AK/RefCounted.h>
#include <AK/StdLibExtras.h>
#include <AK/kmalloc.h>

namespace Ravel {

// Two-party release lease for a backing store retired from a WaylandPageSurface
// (on runtime fallback or teardown). Guarantees the backing store ID is returned
// to ladybird-gpu exactly once, and only after BOTH the view and the Wayland
// compositor have finished reading it.
class BackingStoreRelease final : public RefCounted<BackingStoreRelease> {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit BackingStoreRelease(Function<void()> on_released)
        : m_on_released(move(on_released))
    {
    }

    // Claims the view's half of the lease. Returns true on the first call,
    // false if the view had already released its side.
    bool view_finished_reading()
    {
        if (m_view_finished)
            return false;
        m_view_finished = true;
        release_if_ready();
        return true;
    }

    void compositor_finished_reading()
    {
        if (m_compositor_finished)
            return;
        m_compositor_finished = true;
        release_if_ready();
    }

    bool is_released() const
    {
        return m_view_finished && m_compositor_finished;
    }

private:
    void release_if_ready()
    {
        if (!is_released())
            return;
        if (auto callback = exchange(m_on_released, nullptr))
            callback();
    }

    bool m_view_finished { false };
    bool m_compositor_finished { false };
    Function<void()> m_on_released;
};

}
