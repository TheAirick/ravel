#pragma once

#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/DiscardSnapshot.h"

#include <QtGlobal>

#include <functional>
#include <memory>

namespace WebView {
class ViewImplementation;
}

namespace Ravel {

// The one place that talks to upstream Ladybird's discard API (LibWebView ViewImplementation:
// discard_blockers, discarding_ends_a_process, request_discard, did_decline_discard,
// keep_state_for_discarding, session_history_snapshot, restore_state_of_discarded_tab,
// restore_session_history_from_snapshot, forget_state_of_discarded_tab). That API is new at pin
// 518646bc and may change on a pin bump; keeping it here keeps such a bump to one file.
//
// The unload flow (design §5.1), driven by RavelWebViewItem and TabLifecycleManager:
//  1. requestDiscard(reason): each page hosting the tab saves where the user was into its session
//     history (upstream allows up to 1 s).
//  2. upstream calls the view's did_request_discard() → upstreamAskedToDiscard() → the owner's
//     callback, which runs Ravel's capture script.
//  3. keepState(): upstream keeps the tab's sessionStorage and mute state and returns an id, and
//     Ravel takes the session history snapshot. When upstream returns nothing (the tab became
//     visible, or a blocker appeared while saving), the unload is declined and the tab stays
//     loaded and frozen.
//  4. The owner drops the view. On wake, restore() puts the kept state and history into the new
//     view before it loads anything.
//
// Upstream's own TabDiscarder must never unload a Ravel tab behind the sleep levels' back, so the
// view claims supports_discarding() only while Ravel asks about blockers or runs its own request.
class DiscardBridge {
public:
    explicit DiscardBridge(WebView::ViewImplementation& view);
    ~DiscardBridge();

    DiscardBridge(DiscardBridge const&) = delete;
    DiscardBridge& operator=(DiscardBridge const&) = delete;

    // What the view's supports_discarding() override returns.
    bool claimsDiscardSupport() const { return m_answeringQuery || m_requestPending; }
    // Called from the view's did_request_discard() override.
    void upstreamAskedToDiscard();
    // Runs when upstream says the tab's pages are ready to be unloaded (step 2).
    void setOnReadyToDiscard(std::function<void()> callback) { m_onReady = std::move(callback); }

    // Upstream's discard blockers, translated name by name into Ravel::DiscardBlocker bits.
    quint32 blockers(DiscardReason reason) const;
    bool discardingEndsAProcess() const;

    // Whether a load is the only remaining obstacle to keeping this page's state.
    static bool canStopLoading(WebView::ViewImplementation const*, DiscardReason);
    bool requestPending() const { return m_requestPending; }
    bool upstreamReady() const { return m_upstreamReady; }
    // Step 1. Returns false when there is nothing to ask (no traversable).
    bool requestDiscard(DiscardReason reason);
    // Ravel keeps the tab after all (it became visible, a blocker appeared, or the caller gave up).
    void declineDiscard();
    // Step 3: on success, snapshot.kept holds the state. `keepHistory` is false for a page that is
    // the result of a form POST (restoring its history entry could send the form again; it is
    // reloaded by URL instead).
    // `refuseForTesting` makes upstream really refuse: the view is pinned upstream for the call
    // (upstream's Pinned blocker), which Ravel otherwise never sets.
    bool keepState(DiscardSnapshot& snapshot, bool keepHistory, bool refuseForTesting = false);

    // On wake, before the new view loads anything. `resumeUrl` (time-URL fallback) replaces the
    // current history entry's URL when it only differs in its query or fragment. Returns false
    // when there was nothing to restore or upstream refused the history; the caller then loads the
    // URL itself.
    bool restore(KeptDiscardState& kept, QString const& resumeUrl);

    static void forgetKeptState(quint64 id);
    // Tests: how many kept states Ravel holds for unloaded tabs.
    static int keptStateCountForTesting();

private:
    WebView::ViewImplementation& m_view;
    std::function<void()> m_onReady;
    mutable bool m_answeringQuery { false };
    bool m_requestPending { false };
    bool m_upstreamReady { false };
    DiscardReason m_reason { DiscardReason::Inactivity };
};

// What a kept state still holds (null-safe; for the verify modes and the hover meter).
bool keptStateHasStorage(KeptDiscardState const* kept);
bool keptStateHasHistory(KeptDiscardState const* kept);
// How many form bodies were dropped from its back/forward entries (they load by address instead).
int keptStateDroppedPostBodies(KeptDiscardState const* kept);

}
