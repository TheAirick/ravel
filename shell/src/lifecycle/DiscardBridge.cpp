#include "lifecycle/DiscardBridge.h"

#include "engine/StringUtils.h"

#include <LibURL/Parser.h>
#include <LibWebCommon/HTML/POSTResource.h>
#include <LibWebCommon/HTML/SessionHistoryEntryDescriptor.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/DiscardBlockers.h>
#include <LibWebView/SessionHistory.h>
#include <LibWebView/ViewImplementation.h>

#include <QUrl>

#include <atomic>
#include <optional>

namespace Ravel {

namespace {

std::atomic<int> s_liveKeptStates { 0 };

WebView::ViewImplementation::DiscardReason toUpstream(DiscardReason reason)
{
    switch (reason) {
    case DiscardReason::Inactivity:
        return WebView::ViewImplementation::DiscardReason::Inactivity;
    case DiscardReason::MemoryPressure:
        return WebView::ViewImplementation::DiscardReason::MemoryPressure;
    case DiscardReason::UserRequest:
        return WebView::ViewImplementation::DiscardReason::UserRequest;
    }
    return WebView::ViewImplementation::DiscardReason::Inactivity;
}

// Upstream's history entry that is current at the snapshot's current step (the last entry whose
// step is at or before it), as upstream's own UI computes it.
std::optional<size_t> currentEntryIndex(WebView::SessionHistorySnapshot const& history)
{
    if (history.current_used_step_index >= history.used_steps.size())
        return {};
    i32 const currentStep = history.used_steps[history.current_used_step_index];
    std::optional<size_t> index;
    for (size_t i = 0; i < history.entries.size(); ++i) {
        if (history.entries[i].step > currentStep)
            break;
        index = i;
    }
    return index;
}

// Back/forward entries reached by a form POST keep the form's body, so going Back to one after a
// restore would send the form again. Each such entry (frames included) is loaded by its address
// instead. Returns how many bodies were dropped.
int dropPostBodies(Vector<Web::HTML::SessionHistoryEntryDescriptor>& entries)
{
    int dropped = 0;
    for (auto& entry : entries) {
        if (entry.document_state.resource.has<Web::HTML::POSTResource>()) {
            entry.document_state.resource = Empty {};
            ++dropped;
        }
        for (auto& nested : entry.document_state.nested_histories)
            dropped += dropPostBodies(nested.entries);
    }
    return dropped;
}

// The time-URL fallback may only change the query or the fragment of the page it resumes.
bool sameDocumentAddress(QUrl const& a, QUrl const& b)
{
    return a.isValid() && b.isValid()
        && a.scheme().compare(b.scheme(), Qt::CaseInsensitive) == 0
        && a.host().compare(b.host(), Qt::CaseInsensitive) == 0
        && a.port() == b.port()
        && a.path() == b.path();
}

}

struct KeptDiscardState {
    // sessionStorage and mute state, kept by upstream until restored or forgotten.
    std::optional<quint64> stateId;
    // Back/forward list, history.state, Navigation API state, viewport scroll per entry.
    std::optional<WebView::SessionHistorySnapshot> history;
    // Form bodies dropped from back/forward entries (dropPostBodies).
    int droppedPostBodies { 0 };
    bool stateConsumed { false };

    KeptDiscardState() { ++s_liveKeptStates; }
    ~KeptDiscardState()
    {
        // An unloaded tab that is closed (or whose resume point is dropped) never comes back.
        if (stateId && !stateConsumed)
            DiscardBridge::forgetKeptState(*stateId);
        --s_liveKeptStates;
    }
    KeptDiscardState(KeptDiscardState const&) = delete;
    KeptDiscardState& operator=(KeptDiscardState const&) = delete;
};

DiscardBridge::DiscardBridge(WebView::ViewImplementation& view)
    : m_view(view)
{
}

DiscardBridge::~DiscardBridge() = default;

void DiscardBridge::upstreamAskedToDiscard()
{
    // Only Ravel's own requests are answered; claimsDiscardSupport() keeps upstream's TabDiscarder
    // away, and anything else is declined so upstream doesn't wait on it.
    if (!m_requestPending) {
        m_view.did_decline_discard();
        return;
    }
    m_upstreamReady = true;
    if (m_onReady)
        m_onReady();
}

quint32 DiscardBridge::blockers(DiscardReason reason) const
{
    if (!m_view.has_traversable())
        return DiscardBlocker::NotATab;

    using Upstream = WebView::DiscardBlockers;
    m_answeringQuery = true;
    Upstream const upstream = m_view.discard_blockers(toUpstream(reason), MonotonicTime::now());
    m_answeringQuery = false;

    static constexpr struct {
        Upstream from;
        quint32 to;
    } kMap[] = {
        { Upstream::NotATab, DiscardBlocker::NotATab },
        { Upstream::NotRestorable, DiscardBlocker::NotRestorable },
        { Upstream::Visible, DiscardBlocker::Visible },
        { Upstream::Pinned, DiscardBlocker::Pinned },
        { Upstream::CurrentTabOfWindow, DiscardBlocker::CurrentTabOfWindow },
        { Upstream::Loading, DiscardBlocker::Loading },
        { Upstream::Crashed, DiscardBlocker::Crashed },
        { Upstream::PlayingAudio, DiscardBlocker::PlayingAudio },
        { Upstream::RecentlyPlayedAudio, DiscardBlocker::RecentlyPlayedAudio },
        { Upstream::CapturingAudio, DiscardBlocker::CapturingAudio },
        { Upstream::UsingLocation, DiscardBlocker::UsingLocation },
        { Upstream::OwnsAView, DiscardBlocker::OwnsAView },
        { Upstream::DevToolsConnected, DiscardBlocker::DevToolsConnected },
        { Upstream::UserEdits, DiscardBlocker::UserEdits },
        { Upstream::AwaitingPermissionPrompt, DiscardBlocker::AwaitingPermissionPrompt },
        { Upstream::ChangedTitleWhileHidden, DiscardBlocker::ChangedTitleWhileHidden },
        { Upstream::ChangedFaviconWhileHidden, DiscardBlocker::ChangedFaviconWhileHidden },
        { Upstream::MayShowNotifications, DiscardBlocker::MayShowNotifications },
        { Upstream::CapturingVideo, DiscardBlocker::CapturingVideo },
        { Upstream::SharingDisplay, DiscardBlocker::SharingDisplay },
    };
    quint32 out = DiscardBlocker::None;
    for (auto const& entry : kMap) {
        if (has_flag(upstream, entry.from))
            out |= entry.to;
    }
    return out;
}

bool DiscardBridge::discardingEndsAProcess() const
{
    if (!m_view.has_traversable())
        return false;
    return m_view.discarding_ends_a_process();
}

bool DiscardBridge::canStopLoading(WebView::ViewImplementation const* view, DiscardReason reason)
{
    // Showing a split through the other pane cancels Ladybird's request, even if the
    // pane is hidden again before capture finishes. The bridge can still be pending.
    // Use the same unfiltered blockers as keep_state_for_discarding() here.
    return view && view->has_traversable() && view->discard_requested()
        && view->discard_blockers(toUpstream(reason), MonotonicTime::now()) == WebView::DiscardBlockers::Loading;
}

bool DiscardBridge::requestDiscard(DiscardReason reason)
{
    if (!m_view.has_traversable())
        return false;
    m_reason = reason;
    m_requestPending = true;
    m_upstreamReady = false;
    // Upstream brings a discarded tab back from the history the UI keeps, which it only keeps for
    // views that report it (otherwise keep_state_for_discarding() sees NotRestorable).
    m_view.set_reports_session_history(true);
    // Upstream may call did_request_discard() synchronously (no page to wait for).
    m_view.request_discard(toUpstream(reason));
    return true;
}

void DiscardBridge::declineDiscard()
{
    if (!m_requestPending)
        return;
    m_requestPending = false;
    m_upstreamReady = false;
    m_view.did_decline_discard();
}

bool DiscardBridge::keepState(DiscardSnapshot& snapshot, bool keepHistory, bool refuseForTesting)
{
    if (!m_requestPending || !m_view.has_traversable())
        return false;
    if (refuseForTesting)
        m_view.set_pinned(true);
    // Upstream re-checks its own blockers here (with supports_discarding() still claimed); a tab
    // that became visible or started something the user would miss gets nothing.
    Optional<u64> const id = m_view.keep_state_for_discarding();
    if (refuseForTesting) {
        m_view.set_pinned(false);
        if (!id.has_value())
            m_view.did_decline_discard();
    }
    m_requestPending = false;
    m_upstreamReady = false;
    if (!id.has_value())
        return false;
    auto kept = std::make_shared<KeptDiscardState>();
    kept->stateId = static_cast<quint64>(*id);
    if (keepHistory) {
        kept->history = m_view.session_history_snapshot();
        kept->droppedPostBodies = dropPostBodies(kept->history->entries);
    }
    snapshot.kept = std::move(kept);
    return true;
}

bool DiscardBridge::restore(KeptDiscardState& kept, QString const& resumeUrl)
{
    if (!m_view.has_traversable())
        return false;
    // sessionStorage first: the restored pages must find it as they load (upstream's own UI does
    // the same, in the same order).
    if (kept.stateId && !kept.stateConsumed) {
        m_view.restore_state_of_discarded_tab(*kept.stateId);
        kept.stateConsumed = true;
    }
    if (!kept.history)
        return false;
    WebView::SessionHistorySnapshot history = std::move(*kept.history);
    kept.history.reset();

    if (!resumeUrl.isEmpty()) {
        if (auto const index = currentEntryIndex(history); index.has_value()) {
            auto& entry = history.entries[*index];
            QUrl const current(qstring_from_ak_string(entry.url.serialize()));
            QUrl const wanted(resumeUrl);
            if (current != wanted && sameDocumentAddress(current, wanted)) {
                auto const utf8 = resumeUrl.toUtf8();
                if (auto parsed = URL::Parser::basic_parse(StringView(utf8.constData(), static_cast<size_t>(utf8.size()))); parsed.has_value())
                    entry.url = parsed.release_value();
            }
        }
    }

    auto result = m_view.restore_session_history_from_snapshot(move(history));
    return !result.is_error();
}

void DiscardBridge::forgetKeptState(quint64 id)
{
    WebView::ViewImplementation::forget_state_of_discarded_tab(static_cast<u64>(id));
}

int DiscardBridge::keptStateCountForTesting()
{
    return s_liveKeptStates.load();
}

bool keptStateHasStorage(KeptDiscardState const* kept)
{
    return kept && kept->stateId.has_value() && !kept->stateConsumed;
}

bool keptStateHasHistory(KeptDiscardState const* kept)
{
    return kept && kept->history.has_value();
}

int keptStateDroppedPostBodies(KeptDiscardState const* kept)
{
    return kept ? kept->droppedPostBodies : 0;
}

}
