#pragma once

#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace Ravel {

// Why Ravel is asking whether a tab may be unloaded (mirrors upstream
// WebView::ViewImplementation::DiscardReason; translated in RavelWebViewItem).
enum class DiscardReason : int {
    Inactivity = 0,
    MemoryPressure = 1,
    UserRequest = 2,
};

// How the save before an unload went (RavelWebViewItem::beginDiscard).
enum class DiscardPreparation : int {
    // No page, Ravel's start page or an empty address: nothing to keep, unload it as it is.
    NothingToSave = 0,
    // Upstream said go (its pages saved their history) and the page answered Ravel's capture.
    Ready = 1,
    // Upstream never said go: the tab was shown meanwhile, or its pages took too long.
    NotReady = 2,
    // Upstream said go, but the page didn't answer Ravel's capture in time, so typed text and
    // files waiting to upload are unknown.
    CaptureTimedOut = 3,
};

// Ravel-side copy of upstream WebView::DiscardBlockers (LibWebView/DiscardBlockers.h). The bits are
// translated name by name in RavelWebViewItem::discardBlockers(), so an upstream reorder can't
// silently change their meaning and a removed blocker is a compile error there.
namespace DiscardBlocker {
enum : quint32 {
    None = 0,
    NotATab = 1u << 0,
    NotRestorable = 1u << 1,
    Visible = 1u << 2,
    Pinned = 1u << 3,
    CurrentTabOfWindow = 1u << 4,
    Loading = 1u << 5,
    Crashed = 1u << 6,
    PlayingAudio = 1u << 7,
    RecentlyPlayedAudio = 1u << 8,
    CapturingAudio = 1u << 9,
    UsingLocation = 1u << 10,
    OwnsAView = 1u << 11,
    DevToolsConnected = 1u << 12,
    UserEdits = 1u << 13,
    AwaitingPermissionPrompt = 1u << 14,
    ChangedTitleWhileHidden = 1u << 15,
    ChangedFaviconWhileHidden = 1u << 16,
    MayShowNotifications = 1u << 17,
    CapturingVideo = 1u << 18,
    SharingDisplay = 1u << 19,

    // Ravel-side (RAV-48), not reported by upstream. An automatic unload would lose them, so the
    // tab stays loaded; a user's own "Unload tab" still works.
    FileSelected = 1u << 24, // files chosen or dropped into a file input on the current page
    PostResult = 1u << 25, // the page is the result of a form POST (reloading would GET it)
    // RAV-48 step 3: upstream's keep_state_for_discarding() returned nothing (the tab became
    // visible, or a blocker appeared while its pages saved their state), so it stayed loaded.
    StateNotKept = 1u << 26,
};

// The Ravel-side blockers for a page (none when the user asks to unload).
constexpr quint32 ravelSide(bool filesSelected, bool postResult, DiscardReason reason)
{
    if (reason == DiscardReason::UserRequest)
        return None;
    return (filesSelected ? FileSelected : None) | (postResult ? PostResult : None);
}

// Blockers that describe Ravel's own policy rather than something the page would lose: whether the
// view is a tab Ravel manages, whether it reports session history (Ravel restores from its own
// snapshot until step 3), visibility, pinning and which tab is current. Ravel's sleep levels decide
// those, so they are ignored when Ravel asks whether a hidden tab may be unloaded.
constexpr quint32 kRavelPolicy = NotATab | NotRestorable | Visible | Pinned | CurrentTabOfWindow;

// What actually keeps a hidden tab loaded.
constexpr quint32 relevant(quint32 blockers)
{
    return blockers & ~kRavelPolicy;
}

inline QStringList names(quint32 blockers)
{
    static constexpr struct {
        quint32 bit;
        char const* name;
    } kNames[] = {
        { NotATab, "not-a-tab" },
        { NotRestorable, "not-restorable" },
        { Visible, "visible" },
        { Pinned, "pinned" },
        { CurrentTabOfWindow, "current-tab" },
        { Loading, "loading" },
        { Crashed, "crashed" },
        { PlayingAudio, "playing-audio" },
        { RecentlyPlayedAudio, "recently-played-audio" },
        { CapturingAudio, "capturing-audio" },
        { UsingLocation, "using-location" },
        { OwnsAView, "owns-a-view" },
        { DevToolsConnected, "devtools-connected" },
        { UserEdits, "user-edits" },
        { AwaitingPermissionPrompt, "awaiting-permission-prompt" },
        { ChangedTitleWhileHidden, "changed-title-while-hidden" },
        { ChangedFaviconWhileHidden, "changed-favicon-while-hidden" },
        { MayShowNotifications, "may-show-notifications" },
        { CapturingVideo, "capturing-video" },
        { SharingDisplay, "sharing-display" },
        { FileSelected, "file-selected" },
        { PostResult, "post-result" },
        { StateNotKept, "state-not-kept" },
    };
    QStringList out;
    for (auto const& entry : kNames) {
        if (blockers & entry.bit)
            out.append(QString::fromLatin1(entry.name));
    }
    return out;
}
}

}
