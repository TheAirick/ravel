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
// It works on views (one per tab, plus Peek's), each with a page. Rules:
//   - The first download a page starts is allowed.
//   - A download that follows a real user gesture (a click or key press the shell delivered to
//     that view, within kGestureWindowMs, one download per gesture) counts as the first again.
//   - More downloads on the same page without a fresh gesture follow the site's permission:
//     Ask holds them and shows one prompt per burst (with the count), Allow saves them (capped at
//     kCapCount per kCapWindowMs, over the cap it holds and asks again), Block drops them.
//   - Answering Allow releases every held download, Block drops them; either is remembered for
//     the site (DownloadGuard keeps private windows' answers in memory only).
//   - A new page (the page moves to another site, or the user navigates from Ravel's UI or right
//     after a gesture) and closing the view drop anything still held.
//   - Agent views never prompt: the first download follows the Space's rules, more are dropped
//     and counted so the agent's command results can report them.
//
// LibWebView does not say which view a page-started download comes from (the engine asks the
// application for a path with only a file name), so the gate infers it: a download right after a
// gesture belongs to the view that got the gesture; otherwise to the view whose page is on the
// same site as the download URL, or, failing that, the view with the most recent activity. A
// remembered Allow only applies when the download URL is on the view's site, so a misattributed
// download can at worst be held and asked about, never saved under another site's Allow.
class DownloadGate {
public:
    static constexpr qint64 kGestureWindowMs = 10000;
    static constexpr int kCapCount = 100;
    static constexpr qint64 kCapWindowMs = 10000;

    struct HeldDownload {
        quint64 seq { 0 };
        QString url;
        QString filename;
        bool isPrivate { false };
        qint64 heldAtMs { 0 };
    };

    // What the engine is told when it asks for a path, before the download's URL is known.
    enum class StartKind {
        Explicit, // the user picked "Download Link" (or similar) in Ravel's UI
        Gesture,  // right after a user gesture in a view
        QuickFirst, // no page has downloaded anything yet: let it through, attribute it once the URL is known
        Defer, // decide once the URL is known (it is held at a path that can't be written)
    };
    struct StartDecision {
        StartKind kind { StartKind::Defer };
        int viewKey { -1 };
    };

    enum class Verdict {
        Allow, // save it now (a deferred download is fetched again from its URL)
        Hold, // keep it until the user answers the prompt
        Block, // the site's remembered Block
        AgentBlock, // more than one download in an agent view
        NoView, // no view could have started it
    };
    struct Classification {
        Verdict verdict { Verdict::NoView };
        int viewKey { -1 };
        bool promptChanged { false };
    };

    struct PromptState {
        bool pending { false };
        QString site;
        int count { 0 };
        bool overCap { false };
    };

    struct Answer {
        bool ok { false };
        QString site;
        bool isPrivate { false };
        AutoDownloadPermission remembered { AutoDownloadPermission::Ask };
        QVector<HeldDownload> released; // Allow: fetch these now
        QVector<HeldDownload> dropped; // Block: never saved
    };

    using PermissionLookup = std::function<AutoDownloadPermission(QString const& site, bool isPrivate)>;
    using AgentLookup = std::function<bool(int tabId)>;

    DownloadGate() = default;

    // The path a held download is given. /dev/null is not a directory, so nothing can ever be
    // created under it: the engine's download fails at once, before a byte is written.
    static QString holdPathPrefix() { return QStringLiteral("/dev/null/ravel-held-download/"); }
    static bool isHoldPath(QString const& path) { return path.startsWith(holdPathPrefix()); }

    void setPermissionLookup(PermissionLookup lookup) { m_permissionLookup = std::move(lookup); }
    void setAgentLookup(AgentLookup lookup) { m_agentLookup = std::move(lookup); }

    // Site key for a page or download URL: lower-case host without a leading "www." ("" for pages
    // with no host, such as about:blank or file: pages).
    static QString siteKeyForUrl(QString const& url);
    // A rough registrable domain ("a.b.example.co.uk" -> "example.co.uk"), for matching a
    // download URL to the view whose page started it.
    static QString registrableDomain(QString const& host);

    // Views. Every call that ends a page returns the downloads it dropped.
    void addView(int viewKey, qint64 nowMs);
    QVector<HeldDownload> removeView(int viewKey);
    void setViewTabId(int viewKey, int tabId);
    void setViewPrivate(int viewKey, bool isPrivate);
    void setViewAgentForTesting(int viewKey, bool isAgent);
    // The page's URL now (on commit, redirects, history changes). A different site is a new page.
    QVector<HeldDownload> notePageUrl(int viewKey, QString const& url, qint64 nowMs);
    // The user navigated from Ravel's UI (address bar, back/forward, reload, start page).
    QVector<HeldDownload> noteUserNavigation(int viewKey, qint64 nowMs);
    // A top-level load began; right after a gesture it is the user leaving the page.
    QVector<HeldDownload> noteLoadStarted(int viewKey, qint64 nowMs);
    void noteUserGesture(int viewKey, qint64 nowMs);
    void noteActivity(int viewKey, qint64 nowMs);

    // Downloads. decideAtStart() runs when the engine asks for a path; noteStarted() when the
    // download it allowed appears with its URL; classifyDeferred() when a deferred one appears.
    StartDecision decideAtStart(qint64 nowMs, int explicitViewKey = -1);
    void noteStarted(StartDecision const& decision, QString const& url, bool isPrivate, qint64 nowMs);
    Classification classifyDeferred(QString const& url, QString const& filename, bool isPrivate, qint64 nowMs);

    // The prompt.
    PromptState prompt(int viewKey) const;
    Answer answerPrompt(int viewKey, bool allow, qint64 nowMs);

    // Agent views: downloads dropped on the current page.
    int agentBlockedCount(int viewKey) const;
    int agentBlockedCountForTab(int tabId) const;

    // Lookups for DownloadGuard and tests.
    bool hasView(int viewKey) const { return m_views.contains(viewKey); }
    int viewKeyForTab(int tabId) const;
    int tabIdForView(int viewKey) const { return m_views.value(viewKey).tabId; }
    QVector<int> viewKeysForTab(int tabId) const;
    int downloadCount(int viewKey) const;
    QString viewSite(int viewKey) const;
    bool viewIsPrivate(int viewKey) const;
    QVector<int> viewKeys() const { return m_views.keys().toVector(); }
    bool isViewAgent(int viewKey) const;

private:
    struct ViewState {
        int tabId { -1 };
        bool isPrivate { false };
        bool agentForTesting { false };
        QString pageUrl;
        QString site;
        int count { 0 }; // downloads started on this page since the last reset
        qint64 lastGestureMs { -1 };
        bool gestureConsumed { true };
        bool gestureNavUsed { true };
        qint64 lastActivityMs { 0 };
        QVector<qint64> allowedTimes; // for the cap
        QVector<HeldDownload> held;
        bool overCap { false };
        int agentBlocked { 0 };
    };

    bool isAgent(ViewState const& view) const;
    QVector<HeldDownload> resetPage(ViewState& view);
    void recordAllowed(ViewState& view, qint64 nowMs);
    bool capReached(ViewState& view, qint64 nowMs);
    int attribute(QString const& url, bool isPrivate, bool& siteMatched) const;
    AutoDownloadPermission permissionFor(ViewState const& view) const;

    QHash<int, ViewState> m_views;
    PermissionLookup m_permissionLookup;
    AgentLookup m_agentLookup;
    quint64 m_nextHeldSeq { 1 };
};

}
