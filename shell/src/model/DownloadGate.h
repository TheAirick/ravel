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
//   - The first download a page starts is allowed. Ravel can't tell which page asked for a file
//     until the file's address is known, so when no download has started or been held anywhere
//     for kQuietMs and no prompt is up, a download starts at once and is checked when its address
//     arrives; otherwise it is held (nothing written) until it has been checked.
//   - A download that follows a real user gesture (a click, or Enter or Space, that the shell
//     delivered to that view, within kGestureWindowMs, one download per gesture) counts as the
//     first again. If its address belongs to another open page and not to the page that got the
//     gesture, it is that other page's download instead.
//   - More downloads on the same page without a fresh gesture follow the site's permission:
//     Ask holds them and shows one prompt per burst (with the count), Allow saves them (capped at
//     kCapCount per kCapWindowMs, over the cap it holds and asks again), Block drops them. A page
//     that keeps starting downloads one by one, slowly enough that none of them is part of a
//     burst, may save kUnpromptedLimit files per kUnpromptedWindowMs without asking.
//   - Answering Allow releases every held download, Block drops them; either is remembered for
//     the site (DownloadGuard keeps private windows' answers in memory only).
//   - A new page (the user navigates from Ravel's UI, or the page is left right after a gesture)
//     starts the count again. A page that moves itself elsewhere keeps its count, and drops what
//     it had held. Closing the view drops what is held.
//   - Agent views never prompt: the first download follows the Space's rules, more are dropped
//     and counted so the agent's command results can report them.
//
// LibWebView does not say which view a page-started download comes from (the engine asks the
// application for a path with only a file name), so the gate infers it from the download's
// address: a view whose page is on the same site (Match::Exact), else one on the same registrable
// domain (Match::Related, "files.example.com" for a page on "example.com"). With no such view the
// download is unmatched: it is counted by its own domain, and if it has to be held it is held on
// the person's most recently active tab with a prompt that names the download's host and is not
// remembered. A remembered Allow only covers downloads from exactly the page's site, and a prompt
// whose downloads are not all from the page's site names their host and is never remembered for
// the page's site, so a wrong guess can at worst lead to a question, never to a saved answer for
// a site the user didn't mean.
class DownloadGate {
public:
    static constexpr qint64 kGestureWindowMs = 10000;
    static constexpr int kCapCount = 100;
    static constexpr qint64 kCapWindowMs = 10000;
    static constexpr qint64 kQuietMs = 3000;
    static constexpr int kUnpromptedLimit = 3;
    static constexpr qint64 kUnpromptedWindowMs = 60000;
    static constexpr int kHeldLimit = 1000;

    enum class Match {
        Exact, // the download's site is the page's site
        Related, // same registrable domain
        None, // no open page on that domain
    };

    struct HeldDownload {
        quint64 seq { 0 };
        QString url;
        QString filename;
        bool isPrivate { false };
        qint64 heldAtMs { 0 };
        QString siteKey; // the download's own site
        bool exact { false }; // from exactly the page's site
    };

    // What the engine is told when it asks for a path, before the download's URL is known.
    enum class StartKind {
        Explicit, // the user picked "Download Link" (or similar) in Ravel's UI
        Gesture, // right after a user gesture in a view
        QuickFirst, // nothing has downloaded for a while: let it through, check it once the URL is known
        Defer, // decide once the URL is known (it is held at a path that can't be written)
    };
    struct StartDecision {
        StartKind kind { StartKind::Defer };
        int viewKey { -1 };
        int previousCount { 0 }; // Gesture: the view's count before the gesture download
    };

    enum class Verdict {
        Allow, // save it (a running download keeps going, a deferred one is fetched again)
        Hold, // keep it until the user answers the prompt
        Block, // the site's remembered Block
        AgentBlock, // more than one download in an agent view
        NoView, // nobody to ask: dropped
    };
    struct Classification {
        Verdict verdict { Verdict::NoView };
        int viewKey { -1 };
        bool promptChanged { false };
        bool reassigned { false }; // a gesture download that turned out to be another page's
    };

    struct PromptState {
        bool pending { false };
        // What the prompt names: the page's site when every held download is from it, else the
        // downloads' own site when they share one, else "" (the bar says "This page").
        QString site;
        int count { 0 };
        bool more { false }; // more than kHeldLimit were started; only kHeldLimit are kept
        bool overCap { false };
        bool remember { false }; // the answer is saved as the page's site permission
    };

    struct Answer {
        bool ok { false };
        QString site; // the page's site
        bool isPrivate { false };
        bool remember { false };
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
    // download URL to the view whose page started it. Never used to apply a permission.
    static QString registrableDomain(QString const& host);

    // Views. Every call that ends a page returns the downloads it dropped.
    void addView(int viewKey, qint64 nowMs);
    QVector<HeldDownload> removeView(int viewKey);
    void setViewTabId(int viewKey, int tabId);
    void setViewPrivate(int viewKey, bool isPrivate);
    void setViewAgentForTesting(int viewKey, bool isAgent);
    // The agent bridge's own check: as if the view's page had tried `n` more downloads.
    void addAgentBlockedForTesting(int viewKey, int n);
    // The page's URL now (on commit, redirects, history changes). Moving to another site drops what
    // is held; the count starts again only if the user started that navigation.
    QVector<HeldDownload> notePageUrl(int viewKey, QString const& url, qint64 nowMs);
    // The user navigated from Ravel's UI (address bar, back/forward, reload, start page).
    QVector<HeldDownload> noteUserNavigation(int viewKey, qint64 nowMs);
    // A top-level load began; right after a gesture it is the user leaving the page.
    QVector<HeldDownload> noteLoadStarted(int viewKey, qint64 nowMs);
    void noteUserGesture(int viewKey, qint64 nowMs);
    void noteActivity(int viewKey, qint64 nowMs);

    // Downloads. decideAtStart() runs when the engine asks for a path. noteStarted() runs when a
    // download that was let through appears with its URL: anything but Allow means it must be
    // cancelled (Hold keeps it for the prompt). classifyDeferred() runs when a held one appears.
    StartDecision decideAtStart(qint64 nowMs, int explicitViewKey = -1);
    Classification noteStarted(StartDecision const& decision, QString const& url, QString const& filename, bool isPrivate, qint64 nowMs);
    Classification classifyDeferred(QString const& url, QString const& filename, bool isPrivate, qint64 nowMs);

    // The prompt.
    PromptState prompt(int viewKey) const;
    Answer answerPrompt(int viewKey, bool allow, qint64 nowMs);
    bool anyPromptPending() const;

    // Agent views: downloads dropped on the current page.
    int agentBlockedCount(int viewKey) const;
    int agentBlockedCountForTab(int tabId) const;

    // Lookups for DownloadGuard and tests.
    bool hasView(int viewKey) const { return m_views.contains(viewKey); }
    int viewKeyForTab(int tabId) const;
    QVector<int> viewKeysForTab(int tabId) const;
    int tabIdForView(int viewKey) const { return m_views.value(viewKey).tabId; }
    int downloadCount(int viewKey) const;
    QString viewSite(int viewKey) const;
    bool viewIsPrivate(int viewKey) const;
    QVector<int> viewKeys() const { return m_views.keys().toVector(); }
    bool isViewAgent(int viewKey) const;
    // Which view a download URL would be put on, and how well it matched.
    Match matchFor(QString const& url, bool isPrivate, int* viewKeyOut = nullptr) const;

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
        bool resetOnSiteChange { false }; // the user started a navigation that hasn't committed yet
        qint64 lastActivityMs { 0 };
        QVector<qint64> allowedTimes; // for the cap
        QVector<qint64> unpromptedTimes; // files saved without a gesture or an answer
        QVector<HeldDownload> held;
        int heldOverflow { 0 };
        bool overCap { false };
        int agentBlocked { 0 };
    };

    // Downloads from a domain no open page is on.
    struct UnmatchedState {
        QVector<qint64> unpromptedTimes;
    };

    struct Attribution {
        int viewKey { -1 };
        Match match { Match::None };
    };

    bool isAgent(ViewState const& view) const;
    QVector<HeldDownload> resetPage(ViewState& view);
    void recordAllowed(ViewState& view, qint64 nowMs);
    bool capReached(ViewState& view, qint64 nowMs);
    Attribution attribute(QString const& url, bool isPrivate) const;
    AutoDownloadPermission permissionFor(ViewState const& view) const;
    Classification classify(Attribution const& attribution, QString const& url, QString const& filename,
        bool isPrivate, qint64 nowMs, bool running);
    void hold(ViewState& view, Classification& result, QString const& url, QString const& filename,
        bool isPrivate, qint64 nowMs, bool exact, bool overCap);

    QHash<int, ViewState> m_views;
    QHash<QString, UnmatchedState> m_unmatched;
    PermissionLookup m_permissionLookup;
    AgentLookup m_agentLookup;
    quint64 m_nextHeldSeq { 1 };
    qint64 m_lastStartMs { -1 };
};

}
