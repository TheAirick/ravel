#pragma once

#include <atomic>

namespace Ravel::AgentSessionGate {

// RAV-130: true while the agents' saved logins are being unlocked. Pages in the private session wait
// for that (like every page waits for the start-up content blocker), so none loads signed out first.
// Only AgentSessionStore and start-up set it, and every path out of loading clears it.
inline std::atomic<bool> g_pending { false };

inline bool isPending() { return g_pending.load(std::memory_order_acquire); }
inline void setPending(bool pending) { g_pending.store(pending, std::memory_order_release); }

}
