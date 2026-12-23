#pragma once

#include <QHash>
#include <QString>
#include <QVector>

#include <functional>

namespace Ravel {

// RAV-57 M6: what a site may do when one of its pages starts more than one download on its own.
// Stored per site as "ask" (the default), "allow" or "block".
enum class AutoDownloadPermission {
    Ask,
    Allow,
    Block,
};

QString autoDownloadPermissionToString(AutoDownloadPermission permission);
AutoDownloadPermission autoDownloadPermissionFromString(QString const& value);

// RAV-57 M6: the "a site wants to download multiple files" gate, without any engine or UI code so
// it can be unit-tested with a fake clock. DownloadGuard feeds it what the shell sees.
//
// The engine asks before it chooses where to save a download, and says which view's page started
// it (pins/ladybird-patches/0001-download-request-hook.patch). The gate answers at once: save it,
// hold it, or drop it. A held or dropped download is never started, so nothing reaches the disk,
// whatever its address (blob: and data: included). Rules, per view (one per tab, plus Peek's):
//   - A download the user picked in Ravel's UI ("Download Link") is always saved.
//   - A download right after a click, or Enter or Space outside a text field, in that view is
//     saved: up to kMaxPendingClicks clicks wait kGestureWindowMs for their download each.
//   - The first download a page starts is saved.
//   - A download that fails with nothing saved doesn't count (RAV-285): the next one is the page's
//     first again. The count is what is running or saved, so a page still saves one file by itself
//     at most, however many it makes fail. It gets kFreeStartLimit such tries per kFreeStartWindowMs;
//     past that, what it starts on its own is dropped without a question or an entry in the list, so
//     an endless stream of failing downloads can't tire the browser. Clicks aren't limited.
//   - More downloads the page starts on its own follow the site's permission: Ask holds them
//     behind one prompt per burst (with the count), Allow saves them (at most kCapCount per
//     kCapWindowMs, then it holds and asks again), Block drops them. While a prompt is up, every
//     later download of that page joins it.
//   - Answering Allow fetches every held http(s) GET download again; blob:, data: and POST files
//     can't be fetched again, so the page has to start those again. Block drops them. Either answer
//     is remembered for the page's site (DownloadGuard keeps private windows' answers in memory).
//   - A new page (the user navigates from Ravel's UI, or the page is left right after a click)
//     starts the count again. A page that moves itself elsewhere keeps its count, and drops what
//     it had held. Closing the view drops what is held.
//   - Agent views never prompt: the first download follows the Space's rules, more are dropped
//     and counted so the agent's command results can report them.
//   - A download the engine can't tie to an open view (its tab just closed) is saved at most
//     kUnattributedLimit times per kUnattributedWindowMs, counted apart for private and normal
//     windows, and dropped past that.
class DownloadGate {
public:
    static constexpr qint64 kGestureWindowMs = 10000;
    static constexpr int kMaxPendingClicks = 5;
    static constexpr int kCapCount = 100;
    static constexpr qint64 kCapWindowMs = 10000;
    static constexpr int kFreeStartLimit = 20;
    static constexpr qint64 kFreeStartWindowMs = 120000;
    static constexpr int kUnattributedLimit = 3;
    static constexpr qint64 kUnattributedWindowMs = 60000;
    static constexpr int kHeldLimit = 1000;

    struct Request {
        QString url;
        QString filename;
        bool isPrivate { false };
        int viewKey { -1 }; // the view whose page started it; -1: unknown or gone
        bool isGet { true }; // false: the response came from a POST
        bool explicitDownload { false }; // the user picked it in Ravel's UI
    };

    struct HeldDownload {
        quint64 seq { 0 };
        QString url;
        QString filename;
        bool isPrivate { false };
        bool isGet { true };
        qint64 heldAtMs { 0 };
        // Allow can fetch it again: an http(s) GET. A blob:, data: or POST file can't be.
        bool canFetchAgain() const;
    };

    enum class Verdict {
        Allow, // save it
        Hold, // keep it until the user answers the prompt (nothing is written)
        Block, // the site's remembered Block, or a page whose downloads keep failing
        AgentBlock, // more than one download in an agent view
        Drop, // no open view to ask, and over the budget for those
    };
    enum class Why {
        Explicit,
        Click,
        FirstOnPage,
        KeepsFailing, // too many first downloads that saved nothing, too fast
        SiteAllowed,
        SiteBlocked,
        Asked,
        PromptUp,
        OverCap,
        Agent,
        Unattributed,
    };
    struct Decision {
        Verdict verdict { Verdict::Drop };
        Why why { Why::Unattributed };
        int viewKey { -1 };
        quint64 pageId { 0 }; // the page it counts for (Allow only), for noteNothingSaved(); 0: none
    };

    struct PromptState {
        bool pending { false };
        QString site; // the page's site ("" for a page without one: the bar says "This page")
        int count { 0 };
        bool more { false }; // more than kHeldLimit were started; only kHeldLimit are kept
        bool overCap { false };
    };

    struct Answer {
        bool ok { false };
        QString site; // the page's site
        bool isPrivate { false };
        AutoDownloadPermission remembered { AutoDownloadPermission::Ask };
        QVector<HeldDownload> released; // Allow: fetch these again now
        QVector<HeldDownload> notFetchable; // Allow: blob:, data: and POST files the page must start again
        QVector<HeldDownload> dropped; // Block: never saved
    };

    using PermissionLookup = std::function<AutoDownloadPermission(QString const& site, bool isPrivate)>;
    using AgentLookup = std::function<bool(int tabId)>;

    DownloadGate() = default;

    void setPermissionLookup(PermissionLookup lookup) { m_permissionLookup = std::move(lookup); }
    void setAgentLookup(AgentLookup lookup) { m_agentLookup = std::move(lookup); }

    // Lower-case host without "www." ("" for about:, data: and the like). blob: URLs use their origin.
    static QString siteKeyForUrl(QString const& url);

    // Views.
    void addView(int viewKey, qint64 nowMs);
    QVector<HeldDownload> removeView(int viewKey);
    // The page itself moved, live, to another view: its count, what it holds and its clicks go along.
    // Refused between normal and private views.
    bool movePage(int fromKey, int toKey);
    void setViewTabId(int viewKey, int tabId);
    void setViewPrivate(int viewKey, bool isPrivate);
    void setViewAgentForTesting(int viewKey, bool isAgent);
    // The agent bridge's own check: as if the view's page had tried `n` more downloads.
    void addAgentBlockedForTesting(int viewKey, int n);

    // Page events. Each returns the held downloads it dropped.
    QVector<HeldDownload> notePageUrl(int viewKey, QString const& url, qint64 nowMs);
    // The user navigates from Ravel's UI (address bar, bookmark, back button): a new page.
    QVector<HeldDownload> noteUserNavigation(int viewKey, qint64 nowMs);
    // A top-level load started; right after a click it is the user leaving the page (a link).
    QVector<HeldDownload> noteLoadStarted(int viewKey, qint64 nowMs);
    void noteUserGesture(int viewKey, qint64 nowMs);

    // The engine is about to choose where to save a download.
    Decision decide(Request const& request, qint64 nowMs);

    // A download decide() allowed failed with nothing saved: it no longer counts. Call it once per download.
    // Does nothing when that page is gone (its view closed, or the user went to another page).
    bool noteNothingSaved(quint64 pageId);

    PromptState prompt(int viewKey) const;
    Answer answerPrompt(int viewKey, bool allow, qint64 nowMs);

    // Agent bridge: downloads dropped in the view's (or tab's) current page.
    int agentBlockedCount(int viewKey) const;
    int agentBlockedCountForTab(int tabId) const;

    // Lookups.
    bool hasView(int viewKey) const { return m_views.contains(viewKey); }
    int viewKeyForTab(int tabId) const;
    QVector<int> viewKeysForTab(int tabId) const;
    int tabIdForView(int viewKey) const { return m_views.value(viewKey).tabId; }
    int downloadCount(int viewKey) const;
    int pendingClicks(int viewKey, qint64 nowMs) const;
    QString viewSite(int viewKey) const;
    QString viewPageUrl(int viewKey) const { return m_views.value(viewKey).pageUrl; }
    bool viewIsPrivate(int viewKey) const;
    QVector<int> viewKeys() const { return m_views.keys().toVector(); }
    bool isViewAgent(int viewKey) const;

private:
    struct ViewState {
        int tabId { -1 };
        bool isPrivate { false };
        bool agentForTesting { false };
        QString site;
        QString pageUrl;
        quint64 pageId { 0 }; // new whenever the count starts again; moves with the page
        int count { 0 }; // downloads saved (or dropped as Block) on this page
        QVector<qint64> freeStarts; // when it started a first download; more than one only if they failed
        QVector<qint64> allowedTimes; // for the burst cap
        QVector<qint64> clicks; // gestures still waiting for their download
        qint64 lastGestureMs { -1 };
        bool gestureNavUsed { false };
        qint64 resetArmedMs { -1 }; // a navigation the user started that hasn't committed yet
        QVector<HeldDownload> held;
        int heldOverflow { 0 };
        bool overCap { false };
        int agentBlocked { 0 };
    };

    bool isAgent(ViewState const& view) const;
    QVector<HeldDownload> resetPage(ViewState& view);
    bool capReached(ViewState& view, qint64 nowMs);
    AutoDownloadPermission permissionFor(ViewState const& view) const;
    void hold(ViewState& view, Request const& request, qint64 nowMs, bool overCap);

    QHash<int, ViewState> m_views;
    QVector<qint64> m_unattributed[2]; // normal, private
    quint64 m_nextHeldSeq { 1 };
    quint64 m_nextPageId { 1 };
    PermissionLookup m_permissionLookup;
    AgentLookup m_agentLookup;
};

}
