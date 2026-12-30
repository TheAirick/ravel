// RAV-57 M6: a page that starts many downloads at once must ask first.
// DownloadGate (the rules, with an explicit clock) and DownloadGuard (the shell glue: the engine's
// download hook with the view that started each download, remembered answers in SitePrefsStore,
// private windows, views closing, agent tabs, the notice for files that can't be fetched again).
//
// The engine asks before anything is written (pins/ladybird-patches/0001-download-request-hook.patch),
// so the fake engine here writes each allowed file at once, inside the call, the way Ladybird does
// for blob:, data: and fully read bodies: a file the gate refuses must never reach the disk.

#include "model/DownloadGate.h"
#include "model/DownloadGuard.h"
#include "model/DownloadsManager.h"
#include "model/SitePrefsStore.h"
#include "model/UrlDisplayParts.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>

#include <iostream>
#include <algorithm>
#include <memory>

namespace {

int g_failures = 0;

void check(bool condition, char const* message)
{
    if (condition) {
        std::cout << "PASS: " << message << '\n';
    } else {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

using Ravel::AutoDownloadPermission;
using Ravel::DownloadGate;
using Ravel::DownloadGuard;
using Verdict = DownloadGate::Verdict;
using Why = DownloadGate::Why;

QString const kPage = QStringLiteral("https://files.example.com/reports");
QString dl(int i) { return QStringLiteral("https://files.example.com/dl?i=%1").arg(i); }
QString blob(int i) { return QStringLiteral("blob:https://files.example.com/3f1c2a7e-0000-4000-8000-%1").arg(i, 12, 10, QLatin1Char('0')); }

DownloadGate::Request req(int viewKey, QString const& url, bool isGet = true, bool isPrivate = false)
{
    DownloadGate::Request r;
    r.url = url;
    r.filename = url.section(QLatin1Char('/'), -1);
    r.viewKey = viewKey;
    r.isGet = isGet;
    r.isPrivate = isPrivate;
    return r;
}

// A gate whose remembered answers live in a plain hash (the guard uses SitePrefsStore).
struct Gate {
    DownloadGate gate;
    QHash<QString, AutoDownloadPermission> permissions;
    QSet<int> agentTabs;

    Gate()
    {
        gate.setPermissionLookup([this](QString const& site, bool, int) {
            return permissions.value(site, AutoDownloadPermission::Ask);
        });
        gate.setAgentLookup([this](int tabId) { return agentTabs.contains(tabId); });
    }
    // A view the user opened `page` in (tab id = view key unless given).
    int view(int key, QString const& page, qint64 now = 0, int tabId = -1)
    {
        gate.addView(key, now);
        gate.setViewTabId(key, tabId < 0 ? key : tabId);
        gate.noteUserNavigation(key, now);
        gate.notePageUrl(key, page, now);
        return key;
    }
};

void test_site_keys()
{
    check(DownloadGate::siteKeyForUrl(QStringLiteral("https://www.Example.com/x")) == QStringLiteral("https://www.example.com"),
        "siteKeyForUrl: canonical origin preserves scheme and www.");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("http://www.Example.com/x")) == QStringLiteral("http://www.example.com"),
        "siteKeyForUrl: http and https are distinct origins (DIFF-03)");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("https://Example.com:8443/x")) == QStringLiteral("https://example.com:8443"),
        "siteKeyForUrl: non-default port is preserved in origin key (DIFF-03)");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("blob:https://app.example.org/1234")) == QStringLiteral("https://app.example.org"),
        "siteKeyForUrl: a blob:http(s) URL belongs to its inner origin");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("blob:ftp://trusted.com/1234")).isEmpty(),
        "siteKeyForUrl: blob:ftp:// is rejected (DIFF-03)");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("https://evil.com\\@trusted.com/")) == QStringLiteral("https://evil.com"),
        "siteKeyForUrl: backslash authority resolves to evil.com (DIFF-03)");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("about:blank")).isEmpty(),
        "siteKeyForUrl: about:blank has no site");
    // RAV-497 (UI-03): Cross-caller origin parity with UrlDisplayParts::canonical_origin_key()
    for (QString const& u : {
             QStringLiteral("https://example.com:443/p"),
             QStringLiteral("http://example.com:80/p"),
             QStringLiteral("https://EXAMPLE.COM./p"),
             QStringLiteral("https://example.com:8443/p"),
             QStringLiteral("http://0177.0.0.1:8080/p"),
             QStringLiteral("http://0x7f000001:3000/p"),
             QStringLiteral("http://127.1:8080/p"),
             QStringLiteral("https://[::1]:8443/p"),
             QStringLiteral("https://[2001:db8::1]/p"),
             QStringLiteral("https://b\u00FCcher.example/p"),
             QStringLiteral("https://example.com:0/p"),
         }) {
        check(DownloadGate::siteKeyForUrl(u) == Ravel::canonical_origin_key(u),
            "siteKeyForUrl: matches canonical_origin_key across ports, IPv4, IPv6, IDN, and port-0");
    }
    check(Ravel::autoDownloadPermissionFromString(QStringLiteral(" Allow ")) == AutoDownloadPermission::Allow
            && Ravel::autoDownloadPermissionFromString(QStringLiteral("block")) == AutoDownloadPermission::Block
            && Ravel::autoDownloadPermissionFromString(QStringLiteral("nonsense")) == AutoDownloadPermission::Ask,
        "permission strings: allow / block / anything else is ask");
}

void test_first_download_and_burst()
{
    Gate g;
    g.view(1, kPage);
    auto const first = g.gate.decide(req(1, dl(0)), 1000);
    check(first.verdict == Verdict::Allow && first.why == Why::FirstOnPage && first.viewKey == 1,
        "first download: a page's first download is saved");
    bool allHeld = true;
    for (int i = 1; i <= 12; ++i) {
        auto const d = g.gate.decide(req(1, dl(i)), 1000 + i);
        allHeld = allHeld && d.verdict == Verdict::Hold && d.viewKey == 1;
    }
    check(allHeld, "burst: every later download is held on the view whose page started it");
    auto const prompt = g.gate.prompt(1);
    check(prompt.pending && prompt.count == 12 && prompt.site == QStringLiteral("https://files.example.com") && !prompt.more,
        "burst: one prompt for the whole burst, naming the page's site, with a count of 12 files");
    // However much later: a download while the prompt is up joins it (one answer for all).
    auto const late = g.gate.decide(req(1, dl(99)), 1000 + 10 * 60 * 1000);
    check(late.verdict == Verdict::Hold && late.why == Why::PromptUp && g.gate.prompt(1).count == 13,
        "burst: a download while the prompt is up joins it");
}

void test_allow_block_and_split()
{
    Gate g;
    g.view(1, kPage);
    g.gate.decide(req(1, dl(0)), 0);
    g.gate.decide(req(1, dl(1)), 10);
    g.gate.decide(req(1, dl(2), /*isGet*/ false), 20); // a form's POST answer
    g.gate.decide(req(1, blob(3)), 30);
    g.gate.decide(req(1, QStringLiteral("data:text/plain,hello")), 40);
    auto const answer = g.gate.answerPrompt(1, true, 100);
    check(answer.ok && answer.site == QStringLiteral("https://files.example.com") && answer.remembered == AutoDownloadPermission::Allow,
        "allow: the answer names the page's site and is remembered as Allow");
    check(answer.released.size() == 1 && answer.released.first().url == dl(1),
        "allow: only the plain http(s) GET is fetched again");
    check(answer.notFetchable.size() == 3,
        "allow: the POST, blob: and data: files are reported as not saved (the page must start them again)");
    check(!g.gate.prompt(1).pending && g.gate.downloadCount(1) == 5, "allow: the prompt is gone and the page counted 5 files");

    Gate b;
    b.view(1, kPage);
    b.gate.decide(req(1, dl(0)), 0);
    for (int i = 1; i <= 4; ++i)
        b.gate.decide(req(1, dl(i)), i);
    auto const blocked = b.gate.answerPrompt(1, false, 10);
    check(blocked.ok && blocked.remembered == AutoDownloadPermission::Block && blocked.dropped.size() == 4
            && blocked.released.isEmpty() && blocked.notFetchable.isEmpty(),
        "block: every held file is dropped, none is saved");
    check(!b.gate.answerPrompt(1, true, 20).ok, "answer: nothing to answer once the prompt is gone");
}

void test_remembered_answers()
{
    Gate g;
    g.permissions.insert(QStringLiteral("https://files.example.com"), AutoDownloadPermission::Allow);
    g.view(1, kPage);
    int allowed = 0;
    for (int i = 0; i < 20; ++i)
        allowed += g.gate.decide(req(1, dl(i)), i * 10).verdict == Verdict::Allow;
    check(allowed == 20 && !g.gate.prompt(1).pending, "remembered Allow: a burst of 20 is saved without asking");

    // The exact site only: a sibling subdomain still asks.
    g.view(2, QStringLiteral("https://cdn.example.com/"));
    g.gate.decide(req(2, QStringLiteral("https://cdn.example.com/a")), 0);
    check(g.gate.decide(req(2, QStringLiteral("https://cdn.example.com/b")), 10).verdict == Verdict::Hold,
        "remembered Allow: covers the exact site only, cdn.example.com still asks");
}

// Must-fix 1: a Block site making a blob: file every 3 s. The engine asks before it writes, so
// every one is refused before anything reaches the disk.
void test_block_site_blob_drip()
{
    Gate g;
    g.permissions.insert(QStringLiteral("https://files.example.com"), AutoDownloadPermission::Block);
    g.view(1, kPage);
    int written = 0;
    // The page's own first download (Erik's rule: a page's first download is allowed).
    written += g.gate.decide(req(1, blob(0)), 0).verdict == Verdict::Allow;
    int blocked = 0;
    for (int i = 1; i <= 100; ++i) {
        qint64 const now = i * 3000;
        // The page also reloads itself now and then: a move it made itself never resets its count.
        if (i % 10 == 0)
            g.gate.notePageUrl(1, kPage + QStringLiteral("?again=%1").arg(i), now);
        auto const d = g.gate.decide(req(1, blob(i)), now);
        written += d.verdict == Verdict::Allow;
        blocked += d.verdict == Verdict::Block;
    }
    check(written == 1 && blocked == 100,
        "block site: a blob: file every 3 s for 5 minutes saves 0 files after the page's first");
    check(!g.gate.prompt(1).pending, "block site: nothing is held, so no prompt");

    // Hopping to another subdomain of its own doesn't start over either.
    g.gate.notePageUrl(1, QStringLiteral("https://x1.files.example.com/"), 400000);
    check(g.gate.decide(req(1, QStringLiteral("blob:https://x1.files.example.com/1")), 400100).verdict == Verdict::Hold,
        "block site: a page that moves itself to a new subdomain keeps its count (it asks, it doesn't save)");
}

// Must-fix 2: hosts no tab is on. The page that started the download is known, so the host of
// the file doesn't matter: an IPv6 /64 is one page's burst like any other.
void test_ipv6_hosts()
{
    Gate g;
    g.view(1, QStringLiteral("http://[2001:db8::1]/"));
    int allowed = 0;
    for (int i = 1; i <= 50; ++i)
        allowed += g.gate.decide(req(1, QStringLiteral("http://[2001:db8::%1]/f").arg(i, 0, 16)), i).verdict == Verdict::Allow;
    check(allowed == 1 && g.gate.prompt(1).count == 49,
        "IPv6 /64: 50 files from 50 addresses -> the first is saved, 49 wait behind one prompt");

    // From a page on another site, files from many hosts count against that page too.
    g.view(2, QStringLiteral("https://news.example/"));
    int allowed2 = 0;
    for (int i = 1; i <= 20; ++i)
        allowed2 += g.gate.decide(req(2, QStringLiteral("https://h%1.cheap-domain-%1.test/f").arg(i)), 100 + i).verdict == Verdict::Allow;
    check(allowed2 == 1 && g.gate.prompt(2).count == 19, "many domains: one page's 20 files from 20 domains -> 1 saved, 19 asked");

    // An agent tab gets one file, whatever the hosts.
    g.agentTabs.insert(30);
    g.view(3, QStringLiteral("https://agent.example/"), 0, 30);
    int agentAllowed = 0;
    for (int i = 1; i <= 10; ++i)
        agentAllowed += g.gate.decide(req(3, QStringLiteral("http://[2001:db8::%1]/f").arg(i, 0, 16)), 200 + i).verdict == Verdict::Allow;
    check(agentAllowed == 0 && g.gate.agentBlockedCountForTab(30) == 10 && !g.gate.prompt(3).pending,
        "IPv6 /64 from an agent tab: 0 saved, 10 blocked and counted for downloads_blocked, no prompt");
}

// Downloads the engine couldn't tie to an open view (the view closed before the response came).
void test_unattributed_budget()
{
    Gate g;
    int normal = 0;
    for (int i = 1; i <= 10; ++i)
        normal += g.gate.decide(req(-1, QStringLiteral("http://[2001:db8::%1]/f").arg(i)), i).verdict == Verdict::Allow;
    check(normal == DownloadGate::kUnattributedLimit, "no view: at most 3 files a minute, then dropped");
    auto const dropped = g.gate.decide(req(-1, dl(0)), 20);
    check(dropped.verdict == Verdict::Drop && dropped.why == Why::Unattributed, "no view: the 4th within a minute is dropped");
    check(g.gate.decide(req(-1, dl(1), true, /*isPrivate*/ true), 30).verdict == Verdict::Allow,
        "no view: private windows have their own budget (NH5)");
    auto r = req(-1, dl(3));
    r.explicitDownload = true;
    check(g.gate.decide(r, 40).verdict == Verdict::Allow, "no view: a download the user picked is always saved");
    check(g.gate.decide(req(-1, dl(2)), DownloadGate::kUnattributedWindowMs + 10).verdict == Verdict::Allow,
        "no view: the budget refills after a minute");
}

// NH1: three quick clicks, three files.
void test_pending_clicks()
{
    Gate g;
    g.view(1, kPage);
    g.gate.decide(req(1, dl(0)), 0);
    for (int i = 0; i < 3; ++i)
        g.gate.noteUserGesture(1, 1000 + i * 100);
    check(g.gate.pendingClicks(1, 1300) == 3, "clicks: three clicks are three pending clicks");
    int allowed = 0;
    for (int i = 1; i <= 3; ++i) {
        auto const d = g.gate.decide(req(1, dl(i)), 2500 + i);
        allowed += d.verdict == Verdict::Allow && d.why == Why::Click;
    }
    check(allowed == 3, "clicks: a slow server's three responses after three clicks are all saved");
    check(g.gate.decide(req(1, dl(4)), 2600).verdict == Verdict::Hold, "clicks: a fourth file with no click is held");
    g.gate.answerPrompt(1, false, 2700);

    for (int i = 0; i < 9; ++i)
        g.gate.noteUserGesture(1, 3000 + i);
    check(g.gate.pendingClicks(1, 3100) == DownloadGate::kMaxPendingClicks, "clicks: at most 5 are kept");
    check(g.gate.pendingClicks(1, 3010 + DownloadGate::kGestureWindowMs) == 0, "clicks: a click is good for 10 seconds");
    // A click still lets the user's own file through on a Block site.
    g.permissions.insert(QStringLiteral("https://files.example.com"), AutoDownloadPermission::Block);
    g.gate.noteUserGesture(1, 50000);
    check(g.gate.decide(req(1, dl(5)), 50100).verdict == Verdict::Allow, "clicks: a clicked file is saved on a Block site");
    check(g.gate.decide(req(1, dl(6)), 50200).verdict == Verdict::Block, "clicks: the page's next own file is blocked again");
}

// Old must-fix 1: a click in tab A never lets tab B's page through.
void test_click_in_other_tab()
{
    Gate g;
    g.view(1, QStringLiteral("https://docs.example/"));
    g.view(2, QStringLiteral("http://[2001:db8::1]/"));
    g.gate.decide(req(2, QStringLiteral("http://[2001:db8::2]/f0")), 0);
    g.gate.noteUserGesture(1, 1000);
    auto const b = g.gate.decide(req(2, QStringLiteral("http://[2001:db8::3]/f1")), 1100);
    check(b.verdict == Verdict::Hold && b.viewKey == 2, "click in A: tab B's download right after it is held on B");
    auto const a = g.gate.decide(req(1, QStringLiteral("https://docs.example/report.pdf")), 1200);
    check(a.verdict == Verdict::Allow && a.why == Why::Click && a.viewKey == 1,
        "click in A: A's own file is saved (its click wasn't used by B)");
    check(!g.gate.prompt(1).pending && g.gate.prompt(2).count == 1, "click in A: the prompt is on B, not A");
}

// Must-fix 3: a CDN click while another tab is open on the CDN.
void test_cdn_click_other_tab_on_cdn()
{
    Gate g;
    g.view(1, QStringLiteral("https://github.com/owner/repo"));
    g.view(2, QStringLiteral("https://objects.githubusercontent.com/preview"));
    g.gate.decide(req(2, QStringLiteral("https://objects.githubusercontent.com/preview.txt")), 0);
    int saved = 0;
    for (int i = 1; i <= 3; ++i) {
        g.gate.noteUserGesture(1, i * 5000);
        saved += g.gate.decide(req(1, QStringLiteral("https://objects.githubusercontent.com/f%1").arg(i)), i * 5000 + 400).verdict
            == Verdict::Allow;
    }
    check(saved == 3 && g.gate.downloadCount(2) == 1 && !g.gate.prompt(2).pending,
        "CDN click: three clicked files from the CDN are saved on the clicked tab; the CDN tab is untouched");
    auto const unclicked = g.gate.decide(req(1, QStringLiteral("https://objects.githubusercontent.com/f9")), 30000);
    check(unclicked.verdict == Verdict::Hold && unclicked.viewKey == 1 && g.gate.prompt(1).site == QStringLiteral("https://github.com")
            && !g.gate.prompt(2).pending,
        "CDN click: a CDN file the page starts without a click is held on the clicked tab, named for its page");
}

// Must-fix 4: an old prompt nobody answered never costs another page its first download.
void test_old_prompt_and_blob_first()
{
    Gate g;
    g.view(1, kPage);
    g.gate.decide(req(1, dl(0)), 0);
    g.gate.decide(req(1, dl(1)), 10);
    check(g.gate.prompt(1).pending, "old prompt: tab 1 asks and nobody answers");
    g.view(2, QStringLiteral("https://app.other.test/editor"), 5 * 60 * 1000);
    auto const first = g.gate.decide(req(2, QStringLiteral("blob:https://app.other.test/3f1c2a7e")), 5 * 60 * 1000 + 1);
    check(first.verdict == Verdict::Allow && first.why == Why::FirstOnPage && first.viewKey == 2,
        "old prompt: another page's blob: first download is saved at once");
    auto const soon = g.gate.decide(req(2, QStringLiteral("blob:https://app.other.test/second")), 5 * 60 * 1000 + 2);
    check(soon.verdict == Verdict::Hold && soon.viewKey == 2, "old prompt: that page's second one asks on its own tab");
    check(g.gate.prompt(1).count == 1, "old prompt: tab 1's prompt is unchanged");
}

void test_navigation()
{
    Gate g;
    g.view(1, kPage);
    g.gate.decide(req(1, dl(0)), 0);
    g.gate.decide(req(1, dl(1)), 10);
    // The page moves itself to another site: what it held is dropped, its count is kept.
    auto const dropped = g.gate.notePageUrl(1, QStringLiteral("https://elsewhere.example/"), 20000);
    check(dropped.size() == 1 && !g.gate.prompt(1).pending && g.gate.downloadCount(1) == 1,
        "navigation: a page moving itself drops the held file and keeps its count");
    check(g.gate.decide(req(1, QStringLiteral("https://elsewhere.example/f")), 20100).verdict == Verdict::Hold,
        "navigation: so its next file still asks");
    // A navigation from Ravel's UI is a new page.
    g.gate.noteUserNavigation(1, 30000);
    g.gate.notePageUrl(1, QStringLiteral("https://third.example/"), 30100);
    check(g.gate.downloadCount(1) == 0 && !g.gate.prompt(1).pending, "navigation: one the user started resets the page");
    check(g.gate.decide(req(1, QStringLiteral("https://third.example/f")), 30200).verdict == Verdict::Allow,
        "navigation: the new page's first file is saved");
    // A link the user clicked: the load right after the click resets once.
    g.gate.noteUserGesture(1, 40000);
    g.gate.decide(req(1, QStringLiteral("https://third.example/clicked")), 40050); // the click's own file
    g.gate.noteLoadStarted(1, 40100);
    g.gate.notePageUrl(1, QStringLiteral("https://fourth.example/"), 40200);
    check(g.gate.downloadCount(1) == 0, "navigation: a load right after a click resets the page");
    g.gate.decide(req(1, QStringLiteral("https://fourth.example/a")), 40300);
    g.gate.noteLoadStarted(1, 40400);
    check(g.gate.downloadCount(1) == 1, "navigation: only once per click (scripted reloads don't reset)");

    // NH4: a UI navigation that never commits (the address was itself a download) doesn't make
    // the page's own later move a reset.
    Gate n;
    n.view(1, kPage);
    n.gate.noteUserNavigation(1, 1000);
    n.gate.decide(req(1, dl(0)), 1100);
    n.gate.notePageUrl(1, QStringLiteral("https://moved.example/"), 1000 + DownloadGate::kGestureWindowMs + 1000);
    check(n.gate.downloadCount(1) == 1, "navigation: the user's navigation stops counting as one after 10 seconds");
}

void test_agent_and_closing()
{
    Gate g;
    g.agentTabs.insert(5);
    g.view(1, kPage, 0, 5);
    g.gate.noteUserGesture(1, 10); // an agent's synthetic clicks don't count
    int allowed = 0;
    for (int i = 0; i < 10; ++i)
        allowed += g.gate.decide(req(1, dl(i)), 20 + i).verdict == Verdict::Allow;
    check(allowed == 0 && g.gate.agentBlockedCountForTab(5) == 10 && !g.gate.prompt(1).pending,
        "agent: every file blocked and counted, no prompt");

    g.view(2, kPage);
    g.gate.decide(req(2, dl(0)), 0);
    g.gate.decide(req(2, dl(1)), 1);
    check(g.gate.removeView(2).size() == 1 && !g.gate.hasView(2), "closing: a closed view's held files are dropped");
    auto const late = g.gate.decide(req(2, dl(2)), 2);
    check(late.verdict == Verdict::Allow && late.why == Why::Unattributed && late.viewKey == -1,
        "closing: a late file from the closed view counts against the no-view budget");
}

void test_cap_and_limit()
{
    Gate g;
    g.permissions.insert(QStringLiteral("https://files.example.com"), AutoDownloadPermission::Allow);
    g.view(1, kPage);
    int allowed = 0;
    for (int i = 0; i < 150; ++i)
        allowed += g.gate.decide(req(1, dl(i)), i).verdict == Verdict::Allow;
    check(allowed == DownloadGate::kCapCount && g.gate.prompt(1).count == 50 && g.gate.prompt(1).overCap,
        "cap: a remembered Allow saves 100 in 10 s, then asks for the rest");

    Gate h;
    h.view(1, kPage);
    for (int i = 0; i < DownloadGate::kHeldLimit + 50; ++i)
        h.gate.decide(req(1, dl(i)), i);
    auto const prompt = h.gate.prompt(1);
    check(prompt.count == DownloadGate::kHeldLimit && prompt.more, "limit: at most 1000 are kept; the bar says 1000+");
}

// RAV-285: a download that fails before anything is saved gives its page the free download back, every time.
void test_failed_download_does_not_count()
{
    Gate g;
    g.view(1, kPage);
    auto fail = [&](Gate& gate, int i) {
        auto const decision = gate.gate.decide(req(1, dl(i)), i);
        return decision.why == Why::FirstOnPage && gate.gate.noteNothingSaved(decision.pageId) && gate.gate.downloadCount(1) == 0;
    };
    bool allFree = true;
    for (int i = 0; i < 5; ++i)
        allFree = fail(g, i) && allFree;
    check(allFree && !g.gate.prompt(1).pending, "failed: five dead links raise no question");
    auto const real = g.gate.decide(req(1, dl(5)), 5);
    check(real.verdict == Verdict::Allow && real.why == Why::FirstOnPage, "failed: the page's next download is saved");
    check(g.gate.decide(req(1, dl(6)), 6).verdict == Verdict::Hold, "failed: the one after that waits for the user");

    // The same in an agent tab.
    Gate a;
    a.agentTabs.insert(5);
    a.view(1, kPage, 0, 5);
    fail(a, 0);
    fail(a, 1);
    check(a.gate.decide(req(1, dl(2)), 2).verdict == Verdict::AgentBlock && a.gate.agentBlockedCountForTab(5) == 3,
        "failed: in an agent tab all downloads are blocked");
    check(a.gate.decide(req(1, dl(3)), 3).verdict == Verdict::AgentBlock && a.gate.agentBlockedCountForTab(5) == 4,
        "failed: and the one after that is refused");

    // A late failure is for the page that started it.
    Gate n;
    n.view(1, kPage);
    auto const slow = n.gate.decide(req(1, dl(0)), 0);
    n.gate.noteUserNavigation(1, 1);
    n.gate.notePageUrl(1, QStringLiteral("https://other.example.org/"), 2);
    n.gate.decide(req(1, dl(1)), 3);
    check(!n.gate.noteNothingSaved(slow.pageId) && n.gate.decide(req(1, dl(2)), 4).verdict == Verdict::Hold,
        "failed: a download the last page started gives the next page nothing");
    n.view(2, kPage);
    auto const moving = n.gate.decide(req(2, dl(3)), 5);
    n.gate.addView(3, 5);
    n.gate.movePage(2, 3);
    check(n.gate.noteNothingSaved(moving.pageId) && n.gate.downloadCount(3) == 0, "failed: it finds its page in the view that moved to");

    // One that was held or refused has no page to give anything back to.
    check(n.gate.decide(req(1, dl(4)), 6).pageId == 0 && !n.gate.noteNothingSaved(0), "failed: a held download gives nothing back");
}

// RAV-285: a page can't start failing downloads without end; the limit never asks.
void test_failing_downloads_are_limited()
{
    int const limit = DownloadGate::kFreeStartLimit;
    qint64 const window = DownloadGate::kFreeStartWindowMs;
    // Starts `n` downloads that all fail, 10 ms apart, moving itself around meanwhile. Returns how many were started.
    auto stream = [](Gate& g, int n, qint64 from) {
        int started = 0;
        for (int i = 0; i < n; ++i) {
            qint64 const t = from + i * 10;
            auto const decision = g.gate.decide(req(1, dl(i)), t);
            if (decision.verdict == Verdict::Allow) {
                ++started;
                g.gate.noteNothingSaved(decision.pageId);
            }
            g.gate.noteLoadStarted(1, t);
            g.gate.notePageUrl(1, QStringLiteral("https://p%1.example.com/").arg(i), t);
        }
        return started;
    };

    Gate g;
    g.view(1, kPage);
    check(stream(g, 500, 0) == limit && !g.gate.prompt(1).pending, "limit: a stream of failing downloads stops, without a question");
    auto const refused = g.gate.decide(req(1, dl(0)), 6000);
    check(refused.verdict == Verdict::Block && refused.why == Why::KeepsFailing && g.gate.downloadCount(1) == 0,
        "limit: what it starts then isn't saved and doesn't count");
    g.gate.noteUserGesture(1, 6001);
    auto const clicked = g.gate.decide(req(1, dl(1)), 6002);
    check(clicked.why == Why::Click && g.gate.noteNothingSaved(clicked.pageId), "limit: a click still downloads");
    g.gate.addView(2, 6003);
    g.gate.movePage(1, 2);
    check(g.gate.decide(req(2, dl(2)), 6004).why == Why::KeepsFailing, "limit: moving to another view doesn't lift it");
    g.gate.movePage(2, 1);
    check(g.gate.decide(req(1, dl(3)), window + 5000).why == Why::FirstOnPage, "limit: after a while the page may try again");

    Gate n;
    n.view(1, kPage);
    stream(n, 100, 0);
    n.gate.noteUserNavigation(1, 2000);
    n.gate.notePageUrl(1, kPage, 2001);
    check(n.gate.decide(req(1, dl(0)), 2002).why == Why::FirstOnPage, "limit: a page the user opens starts fresh");

    Gate a;
    a.agentTabs.insert(1);
    a.view(1, kPage);
    check(stream(a, 100, 0) == 0 && a.gate.agentBlockedCountForTab(1) == 100,
        "limit: in an agent tab the rest is refused and counted");

    // A site the user allowed keeps its own cap.
    Gate w;
    w.permissions.insert(QStringLiteral("https://files.example.com"), AutoDownloadPermission::Allow);
    w.view(1, kPage);
    int started = 0;
    for (int i = 0; i < limit + 5; ++i) {
        auto const decision = w.gate.decide(req(1, dl(i)), i);
        started += decision.verdict == Verdict::Allow;
        w.gate.noteNothingSaved(decision.pageId);
    }
    check(started == limit + 5, "limit: an allowed site isn't held to it");
}

// RAV-285: the page's first download still runs when the user answers Block, and fails later.
void test_block_while_the_first_is_running()
{
    for (bool const failsBeforeAnswer : { false, true }) {
        Gate g;
        g.view(1, kPage);
        auto const slow = g.gate.decide(req(1, dl(0)), 0);
        bool const asked = g.gate.decide(req(1, dl(1)), 1).verdict == Verdict::Hold;
        if (failsBeforeAnswer)
            g.gate.noteNothingSaved(slow.pageId);
        auto const answer = g.gate.answerPrompt(1, false, 2);
        g.permissions[answer.site] = answer.remembered;
        if (!failsBeforeAnswer)
            g.gate.noteNothingSaved(slow.pageId);
        check(asked && answer.ok && g.gate.decide(req(1, dl(2)), 3).verdict == Verdict::Block,
            failsBeforeAnswer ? "block: nothing more is saved when the first had failed before the answer"
                              : "block: nothing more is saved when the first fails after the answer");
    }
}

// RAV-285: whatever a page mixes (downloads that fail, break off, are canceled or work, pages that move
// themselves or are moved to another view), it saves at most one file by itself, plus one per click.
void test_one_file_by_itself()
{
    quint32 seed = 7;
    auto rnd = [&seed](int n) {
        seed = seed * 1103515245u + 12345u;
        return static_cast<int>((seed >> 16) % static_cast<quint32>(n));
    };
    int worst = 0;
    int worstBesidesClicks = 0;
    int failures = 0;
    int runsThatSaved = 0;
    int agentSaves = 0;
    for (int run = 0; run < 20000; ++run) {
        bool const agent = rnd(4) == 0;
        bool const clicks = rnd(2) == 1;
        Gate g;
        if (agent)
            g.agentTabs.insert(1);
        g.view(1, kPage);
        g.gate.addView(2, 0);
        g.gate.setViewTabId(2, 1);
        int key = 1;
        QVector<quint64> running;
        int saved = 0;
        int clicked = 0;
        qint64 t = 0;
        for (int i = 0; i < 40; ++i) {
            t += rnd(400);
            switch (rnd(clicks ? 9 : 8)) {
            case 0:
            case 1:
            case 2: {
                auto const decision = g.gate.decide(req(key, dl(i)), t);
                if (decision.verdict == Verdict::Allow)
                    running.append(decision.pageId);
                break;
            }
            case 3:
            case 4: // fails with nothing saved
                if (!running.isEmpty())
                    failures += g.gate.noteNothingSaved(running.takeAt(rnd(static_cast<int>(running.size()))));
                break;
            case 5: // works, breaks off or is canceled: all of them count
                if (!running.isEmpty()) {
                    running.removeAt(rnd(static_cast<int>(running.size())));
                    ++saved;
                }
                break;
            case 6:
                if (!clicks) // after a click, a load is the user leaving the page
                    g.gate.noteLoadStarted(key, t);
                g.gate.notePageUrl(key, QStringLiteral("https://p%1.example.com/").arg(i), t);
                break;
            case 7:
                if (g.gate.movePage(key, 3 - key))
                    key = 3 - key;
                break;
            case 8:
                g.gate.noteUserGesture(key, t);
                ++clicked;
                break;
            }
        }
        saved += static_cast<int>(running.size());
        runsThatSaved += saved > 0;
        if (agent)
            agentSaves += saved;
        if (clicks)
            worstBesidesClicks = std::max(worstBesidesClicks, saved - (agent ? 0 : clicked));
        else
            worst = std::max(worst, saved);
    }
    check(agentSaves == 0, "mixed: agents never save files");
    check(failures > 10000 && runsThatSaved > 10000 && worst == 1, "mixed: a page saves at most one file by itself");
    check(worstBesidesClicks == 1, "mixed: and one more per click");
}

// ---------------------------------------------------------------------------------------------
// DownloadGuard: the shell glue, driven the way RavelWebApplication's hook drives it.

class FakeView : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString url READ url NOTIFY urlChanged)
    Q_PROPERTY(int tabId READ tabId NOTIFY tabIdChanged)
    Q_PROPERTY(bool privateSession READ privateSession NOTIFY privateSessionChanged)
    Q_PROPERTY(qlonglong engineViewId READ engineViewId)

public:
    explicit FakeView(qlonglong engineViewId)
        : m_engineViewId(engineViewId)
    {
    }
    QString url() const { return m_url; }
    int tabId() const { return m_tabId; }
    bool privateSession() const { return m_private; }
    qlonglong engineViewId() const { return m_engineViewId; }
    void setEngineViewId(qlonglong id) { m_engineViewId = id; }
    void setUrl(QString const& url)
    {
        m_url = url;
        emit urlChanged();
    }
    void setTabId(int id)
    {
        m_tabId = id;
        emit tabIdChanged();
    }
    void setPrivate(bool p)
    {
        m_private = p;
        emit privateSessionChanged();
    }
    // The user navigates the view from Ravel's UI (address bar, bookmark): a new page.
    void userNavigates(QString const& url)
    {
        emit aboutToNavigate();
        setUrl(url);
    }
    void click() { emit userGesture(); }

signals:
    void urlChanged();
    void tabIdChanged();
    void privateSessionChanged();
    void aboutToNavigate();
    void navigationStarted();
    void userGesture();

private:
    QString m_url;
    int m_tabId { -1 };
    bool m_private { false };
    qlonglong m_engineViewId { -1 };
};

class FakeTabManager : public QObject {
    Q_OBJECT

public:
    QSet<int> agentTabs;
    Q_INVOKABLE bool isTabAgentActive(int tabId) const { return agentTabs.contains(tabId); }
    Q_INVOKABLE bool isTabAgentOpened(int) const { return false; }
    Q_INVOKABLE bool isTabAgentTakenOver(int) const { return false; }

signals:
    void tabClosed(int tabId);
    void privateSessionReset();
};

struct Fetched {
    QString url;
    QString filename;
    bool isPrivate { false };
};

qint64 g_clock = 1000;

// The engine: asks the hook where to save, and for a body it already holds (blob:, data:, a fully
// read response) writes and finishes the file before the call returns. Refused: nothing written.
struct FakeEngine {
    QTemporaryDir downloads;
    int counter { 0 };

    bool download(DownloadGuard* guard, qlonglong engineViewId, QString const& url, bool isPrivate = false, bool isGet = true)
    {
        QString const name = QStringLiteral("file-%1.bin").arg(++counter);
        if (!guard->decideDownload(url, name, isPrivate, engineViewId, isGet))
            return false;
        QFile f(QDir(downloads.path()).filePath(name));
        if (f.open(QIODevice::WriteOnly))
            f.write("x");
        return true;
    }
    int files() const { return static_cast<int>(QDir(downloads.path()).entryList(QDir::Files).size()); }
};

struct GuardFixture {
    DownloadGuard* guard { DownloadGuard::instance() };
    QVector<Fetched> fetched;
    FakeEngine engine;

    GuardFixture()
    {
        guard->resetForTesting();
        guard->setClockForTesting([]() { return g_clock; });
        guard->setFetchHandlerForTesting([this](QString const& url, QString const& name, bool isPrivate) {
            fetched.append({ url, name, isPrivate });
        });
    }
    ~GuardFixture()
    {
        guard->setSitePrefsStore(nullptr);
        guard->setTabManager(nullptr);
        guard->resetForTesting();
    }
    std::unique_ptr<FakeView> view(qlonglong engineViewId, int tabId, QString const& url)
    {
        auto v = std::make_unique<FakeView>(engineViewId);
        v->setTabId(tabId);
        guard->registerView(v.get());
        v->userNavigates(url);
        return v;
    }
};

void test_guard_flood_allow_and_remember()
{
    QTemporaryDir dir;
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    Ravel::SitePrefsStore prefs;
    prefs.setPrefsPathForTesting(dir.filePath(QStringLiteral("site-prefs.json")));
    guard->setSitePrefsStore(&prefs);

    // The engine's first view has id 0.
    auto view = fx.view(0, 7, kPage);
    for (int i = 0; i <= 12; ++i)
        fx.engine.download(guard, 0, dl(i));
    QCoreApplication::processEvents();
    check(fx.engine.files() == 1, "guard: a flood of 13 writes only the first file");
    check(guard->promptPending(view.get()) && guard->promptCount(view.get()) == 12
            && guard->promptSite(view.get()) == QStringLiteral("files.example.com"),
        "guard: one prompt with 12 files, naming the page's host");

    guard->answerPrompt(view.get(), true);
    check(fx.fetched.size() == 12 && !guard->promptPending(view.get()), "guard: Allow fetches the 12 held files again");
    check(guard->sitePermission(QStringLiteral("https://files.example.com")) == QStringLiteral("allow")
            && prefs.sitePref(QStringLiteral("https://files.example.com"), QString::fromLatin1(DownloadGuard::kPermissionKey)).toString()
                == QStringLiteral("allow"),
        "guard: Allow is remembered in Site Preferences");

    view->userNavigates(kPage + QStringLiteral("/next"));
    int const before = fx.engine.files();
    for (int i = 0; i < 6; ++i)
        fx.engine.download(guard, 0, dl(100 + i));
    check(fx.engine.files() - before == 6 && !guard->promptPending(view.get()),
        "guard: the next burst on the allowed site is saved without asking");
    guard->forgetOrigin(kPage);
    check(guard->sitePermission(DownloadGuard::siteKeyForUrl(kPage)) == "ask",
        "guard: forgetting removes the origin permission from Site Preferences");
}

void test_guard_block_drip_and_site_controls()
{
    QTemporaryDir dir;
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    Ravel::SitePrefsStore prefs;
    prefs.setPrefsPathForTesting(dir.filePath(QStringLiteral("site-prefs.json")));
    guard->setSitePrefsStore(&prefs);

    auto view = fx.view(3, 1, kPage);
    fx.engine.download(guard, 3, blob(0));
    fx.engine.download(guard, 3, blob(1));
    check(guard->promptPending(view.get()), "guard: a second blob: file asks");
    // Site Controls set to Block while the prompt is up answers it.
    guard->setSitePermission(QStringLiteral("https://files.example.com"), QStringLiteral("block"));
    check(!guard->promptPending(view.get()) && fx.fetched.isEmpty() && guard->noticeCount(view.get()) == 0,
        "guard: Block in Site Controls answers the prompt; nothing is saved");

    // A blob: file every 3 s for 10 minutes, with the page reloading itself between them.
    int const before = fx.engine.files();
    for (int i = 2; i < 202; ++i) {
        g_clock += 3000;
        if (i % 20 == 0)
            view->setUrl(kPage + QStringLiteral("?r=%1").arg(i));
        fx.engine.download(guard, 3, blob(i));
    }
    QCoreApplication::processEvents();
    check(before == 1 && fx.engine.files() == before,
        "guard: a Block site's blob: file every 3 s writes 0 files after the page's first (fake engine completes in the call)");
    check(!guard->promptPending(view.get()), "guard: and asks nothing");
}

// Allow on a prompt holding blob:, POST and plain files: the plain one is fetched again, the
// others are named in the notice. Returns the notice's file names.
QStringList allowMixedPrompt(GuardFixture& fx, FakeView* view, qlonglong engineViewId, QString const& origin)
{
    DownloadGuard* guard = fx.guard;
    int const first = fx.engine.counter + 1;
    fx.engine.download(guard, engineViewId, QStringLiteral("blob:%1/0").arg(origin));
    fx.engine.download(guard, engineViewId, QStringLiteral("blob:%1/1").arg(origin));
    fx.engine.download(guard, engineViewId, QStringLiteral("%1/form").arg(origin), false, /*isGet*/ false);
    fx.engine.download(guard, engineViewId, QStringLiteral("%1/plain.zip").arg(origin));
    check(guard->promptCount(view) == 3, "guard: the page's first file is saved, the next 3 are held");
    guard->answerPrompt(view, true);
    QStringList const expected { QStringLiteral("file-%1.bin").arg(first + 1), QStringLiteral("file-%1.bin").arg(first + 2) };
    QStringList const notice = guard->noticeFiles(view);
    check(guard->noticeCount(view) == 2 && notice == expected, "guard: the blob: and POST files are named in the notice");
    return notice;
}

void test_guard_blob_notice_and_idn()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    auto view = fx.view(4, 2, QStringLiteral("https://www.bücher.example/shop"));
    fx.engine.download(guard, 4, QStringLiteral("blob:https://www.bücher.example/a"));
    fx.engine.download(guard, 4, QStringLiteral("blob:https://www.bücher.example/b"));
    check(guard->promptSite(view.get()) == QStringLiteral("xn--bcher-kva.example"),
        "guard: the prompt shows an IDN host the way the address bar does (punycode) (NH3)");
    guard->answerPrompt(view.get(), false);
    guard->resetSitePermissions(DownloadGuard::siteKeyForUrl(QStringLiteral("https://www.bücher.example/")));

    auto a = fx.view(5, 3, QStringLiteral("https://one.example/page"));
    allowMixedPrompt(fx, a.get(), 5, QStringLiteral("https://one.example"));
    check(fx.fetched.size() == 1 && fx.fetched.first().url == QStringLiteral("https://one.example/plain.zip"),
        "guard: Allow fetches only the plain GET again");
    check(fx.engine.files() == 2, "guard: none of the held files was ever written (only each page's first)");
    guard->dismissNotice(a.get());
    check(guard->noticeCount(a.get()) == 0, "guard: OK dismisses the notice");

    auto b = fx.view(6, 4, QStringLiteral("https://two.example/page"));
    allowMixedPrompt(fx, b.get(), 6, QStringLiteral("https://two.example"));
    b->userNavigates(QStringLiteral("https://elsewhere.example/"));
    check(guard->noticeCount(b.get()) == 0, "guard: leaving the page clears its notice");

    // RAV-497 (L4-80): BiDi RLO and leading dots are sanitized in noticeFiles before QML sees them.
    auto c = fx.view(7, 5, QStringLiteral("https://bidi.example/page"));
    guard->decideDownload(QStringLiteral("blob:https://bidi.example/0"), QStringLiteral("first.bin"), false, 7, true);
    guard->decideDownload(QStringLiteral("blob:https://bidi.example/1"), QStringLiteral("invoice_\u202Efdp.sh"), false, 7, true);
    guard->decideDownload(QStringLiteral("blob:https://bidi.example/2"), QStringLiteral(". .bashrc"), false, 7, true);
    guard->answerPrompt(c.get(), true);
    QStringList const bidiNotice = guard->noticeFiles(c.get());
    check(bidiNotice == QStringList({ QStringLiteral("invoice_fdp.sh"), QStringLiteral("bashrc") }),
        "guard (L4-80): noticeFiles strips BiDi RLO and leading dot+space before display");
}

void test_guard_two_tabs_and_unknown_view()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    auto a = fx.view(10, 1, QStringLiteral("https://docs.example/"));
    auto b = fx.view(11, 2, QStringLiteral("http://[2001:db8::1]/"));
    fx.engine.download(guard, 11, QStringLiteral("http://[2001:db8::1]/0"));
    a->click();
    check(!fx.engine.download(guard, 11, QStringLiteral("http://[2001:db8::2]/1")),
        "guard: a click in tab A doesn't let tab B's next file through");
    check(fx.engine.download(guard, 10, QStringLiteral("https://cdn.other.example/report.pdf")),
        "guard: tab A's clicked file is saved, from any host");
    check(guard->promptPending(b.get()) && !guard->promptPending(a.get()), "guard: the prompt is on B only");

    // The engine couldn't say which view (or the view is gone): three a minute, then dropped.
    int saved = 0;
    for (int i = 0; i < 6; ++i)
        saved += fx.engine.download(guard, -1, QStringLiteral("http://[2001:db8::%1]/x").arg(i + 10));
    check(saved == DownloadGate::kUnattributedLimit, "guard: downloads from no known view get 3 a minute");
    check(!fx.engine.download(guard, 99, dl(1)), "guard: an engine view id Ravel doesn't know shares that budget");
}

// The engine view id -> view lookup is cached; the cache must follow a view whose page view is created
// again (a new engine id) and must not keep a closed view.
void test_guard_engine_view_cache()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    auto a = fx.view(30, 1, QStringLiteral("https://a.example/"));
    int const keyA = guard->viewKeyFor(a.get());
    check(guard->viewKeyForEngineView(30) == keyA && guard->viewKeyForEngineView(30) == keyA,
        "guard: an engine view id finds its view (twice, the second time from the cache)");
    a->setEngineViewId(31);
    check(guard->viewKeyForEngineView(30) == -1 && guard->viewKeyForEngineView(31) == keyA,
        "guard: a view with a new engine view id is found by the new id only");
    a.reset();
    check(guard->viewKeyForEngineView(31) == -1, "guard: a closed view is not found by its old engine view id");
    auto b = fx.view(31, 2, QStringLiteral("https://b.example/"));
    check(guard->viewKeyForEngineView(31) == guard->viewKeyFor(b.get()) && guard->viewKeyFor(b.get()) != keyA,
        "guard: a new view that gets the same engine view id is found, not the closed one");
}

void test_guard_forget_origin()
{
    GuardFixture fx;
    auto* guard = fx.guard;
    FakeTabManager tabs;
    guard->setTabManager(&tabs);
    QString const site = DownloadGuard::siteKeyForUrl(kPage);
    QString const other = site + ":8443";
    guard->setSitePermission(site, "allow");
    for (auto const& space : { "one", "two" }) {
        tabs.setProperty("activeWorkspaceId", QString::fromLatin1(space));
        guard->setSitePermission(site, "allow", true);
        guard->setSitePermission(other, "block", true);
    }

    auto pending = fx.view(30, 3, kPage);
    pending->setProperty("workspaceId", QStringLiteral("three"));
    pending->setPrivate(true);
    fx.engine.download(guard, 30, dl(1), true);
    fx.engine.download(guard, 30, dl(2), true);
    auto unrelated = fx.view(31, 4, other);
    fx.engine.download(guard, 31, dl(3));
    fx.engine.download(guard, 31, dl(4));
    check(guard->promptPending(pending.get()) && guard->promptPending(unrelated.get()),
        "guard: both origins have outstanding requests");
    int const revision = guard->permissionsRevision();
    guard->forgetOrigin("https://FILES.example.com:443/reports");
    guard->answerPrompt(pending.get(), true);
    check(!guard->promptPending(pending.get()) && guard->promptPending(unrelated.get())
            && fx.fetched.isEmpty() && guard->permissionsRevision() == revision + 1
            && guard->sitePermission(site) == "ask",
        "guard: forgetting one origin dismisses only its prompts and ignores late replies");
    for (auto const& space : { "one", "two" }) {
        tabs.setProperty("activeWorkspaceId", QString::fromLatin1(space));
        check(guard->sitePermission(site, true) == "ask" && guard->sitePermission(other, true) == "block",
            "guard: forgetting clears the origin in every private Space and preserves other ports");
    }
}

void test_guard_explicit_private_agent()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    FakeTabManager tabs;
    guard->setTabManager(&tabs);

    // "Download Link" on a Block site is the user's own choice.
    auto view = fx.view(20, 1, kPage);
    guard->setSitePermission(QStringLiteral("https://files.example.com"), QStringLiteral("block"));
    fx.engine.download(guard, 20, dl(0));
    check(!fx.engine.download(guard, 20, dl(1)), "guard: a Block site's second file is refused");
    {
        DownloadGuard::ExplicitDownloadScope scope(view.get());
        check(fx.engine.download(guard, 20, dl(2)), "guard: a file the user picked with Download Link is saved");
    }
    {
        DownloadGuard::ExplicitDownloadScope scope(view.get());
        check(fx.engine.download(guard, -1, dl(3)), "guard: Download Link with no engine view id is still the user's");
    }
    check(!fx.engine.download(guard, 20, dl(4)), "guard: after Download Link the page's own files are refused again");
    guard->setSitePermission(QStringLiteral("https://files.example.com"), QStringLiteral("ask"));

    // Private: remembered in memory only, apart from the normal answer.
    auto priv = fx.view(21, 2, kPage);
    priv->setPrivate(true);
    priv->setProperty("workspaceId", QStringLiteral("one"));
    tabs.setProperty("activeWorkspaceId", QStringLiteral("one"));
    fx.engine.download(guard, 21, dl(10), true);
    fx.engine.download(guard, 21, dl(11), true);
    guard->answerPrompt(priv.get(), true);
    check(guard->sitePermission(QStringLiteral("https://files.example.com"), true) == QStringLiteral("allow")
            && guard->sitePermission(QStringLiteral("https://files.example.com"), false) == QStringLiteral("ask"),
        "guard: a private window's Allow stays in that private session");
    check(fx.fetched.size() == 1 && fx.fetched.first().isPrivate, "guard: and its file is fetched again in the private session");

    tabs.setProperty("activeWorkspaceId", QStringLiteral("two"));
    auto other = fx.view(23, 3, kPage);
    other->setPrivate(true);
    other->setProperty("workspaceId", QStringLiteral("two"));
    fx.engine.download(guard, 23, dl(12), true);
    check(!fx.engine.download(guard, 23, dl(13), true) && guard->promptPending(other.get())
            && guard->sitePermission(QStringLiteral("https://files.example.com"), true) == QStringLiteral("ask"),
        "guard: the same site in another private Space must ask again");
    tabs.setProperty("activeWorkspaceId", QStringLiteral("one"));
    emit tabs.privateSessionReset();
    check(guard->sitePermission(QStringLiteral("https://files.example.com"), true) == QStringLiteral("ask")
            && !guard->promptPending(other.get()),
        "guard: clearing private data revokes the grant and closes outstanding prompts");

    // Agent tab.
    tabs.agentTabs.insert(9);
    auto agent = fx.view(22, 9, kPage);
    int saved = 0;
    for (int i = 0; i < 31; ++i)
        saved += fx.engine.download(guard, 22, dl(200 + i));
    check(saved == 0 && guard->downloadsBlockedForTab(9) == 31 && !guard->promptPending(agent.get()),
        "guard: an agent tab blocks and counts all 31 files, never shows the prompt");
}

// RAV-285, with the engine's reports: which download failed, and whether anything of it arrived.
void test_guard_failed_download()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    quint64 id = 1000;
    // The engine reports a download it couldn't get as added first, then as failed.
    auto start = [&](qlonglong engineViewId, int i) {
        if (!guard->decideDownload(dl(i), QStringLiteral("f"), false, engineViewId, true))
            return quint64 { 0 };
        guard->handleDownloadAdded(++id, dl(i), true);
        return id;
    };

    auto view = fx.view(60, 7, kPage);
    quint64 const failed = start(60, 0);
    check(failed != 0 && guard->hasActiveDownloadForTab(7), "guard: the first download runs");
    guard->handleDownloadFinished(failed, true, true);
    quint64 const real = start(60, 1);
    check(real != 0 && !guard->promptPending(view.get()), "guard: after one that saved nothing the next is saved without asking");
    guard->handleDownloadFinished(real, false);
    check(start(60, 2) == 0 && guard->promptCount(view.get()) == 1, "guard: and then Ravel asks");

    // Some of the file had arrived, or the user canceled it: it counts.
    auto partial = fx.view(61, 8, kPage);
    guard->handleDownloadFinished(start(61, 3), true, false);
    check(start(61, 4) == 0, "guard: a download that broke off halfway counts");
    auto canceled = fx.view(62, 9, kPage);
    guard->handleDownloadFinished(start(62, 5), false);
    check(start(62, 6) == 0, "guard: a canceled download counts");

    // Mini Ravel's page belongs to no tab.
    auto mini = fx.view(63, -1, kPage);
    guard->handleDownloadFinished(start(63, 7), true, true);
    check(start(63, 8) != 0, "guard: the same in a view without a tab");

    // Two pages start the same address and one of them fails: only that one gets its first back.
    auto one = fx.view(64, 10, kPage);
    auto other = fx.view(65, 11, kPage);
    quint64 const dead = start(64, 20);
    guard->handleDownloadFinished(start(65, 20), false);
    guard->handleDownloadFinished(dead, true, true);
    check(start(65, 21) == 0 && start(64, 22) != 0, "guard: a failure counts for the page that started it");
    // Retry in the downloads list runs the same download again.
    guard->handleDownloadAdded(dead, dl(20), true);
    guard->handleDownloadFinished(dead, true, true);
    check(start(64, 23) == 0, "guard: a retried download that fails again gives nothing more");
}

void test_guard_view_closed()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    auto view = fx.view(30, 1, kPage);
    fx.engine.download(guard, 30, dl(0));
    fx.engine.download(guard, 30, dl(1));
    int const key = guard->viewKeyFor(view.get());
    view.reset();
    QCoreApplication::processEvents();
    check(key >= 0 && !guard->gateForTesting().hasView(key) && fx.fetched.isEmpty(), "guard: closing the tab drops its held files");
}

// RAV-192: a live page moves to another view (Mini Ravel to a tab) with its waiting question.
void test_guard_page_moves_to_another_view()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    auto mini = fx.view(40, -1, kPage);
    auto tab = fx.view(-1, 7, kPage);
    for (int i = 0; i < 3; ++i)
        fx.engine.download(guard, 40, dl(i));
    fx.engine.download(guard, 40, QStringLiteral("blob:https://shots.example/9"));
    check(guard->promptCount(mini.get()) == 3, "guard: three files wait behind the page's question");
    guard->movePage(mini.get(), tab.get());
    check(guard->promptCount(tab.get()) == 3 && !guard->promptPending(mini.get()), "guard: the question moves with the page");
    guard->movePage(mini.get(), mini.get());
    guard->movePage(mini.get(), nullptr);
    mini.reset();
    QCoreApplication::processEvents();
    check(guard->promptCount(tab.get()) == 3, "guard: closing the view it left drops nothing");
    guard->answerPrompt(tab.get(), true);
    check(fx.fetched.size() == 2 && guard->noticeCount(tab.get()) == 1, "guard: Allow on the new view fetches what was held");
    auto next = fx.view(-1, 8, kPage);
    guard->movePage(tab.get(), next.get());
    check(guard->noticeCount(next.get()) == 1 && guard->noticeCount(tab.get()) == 0, "guard: the notice moves with the page");
    check(guard->gateForTesting().tabIdForView(guard->viewKeyFor(next.get())) == 8, "guard: the new view keeps its own tab");

    auto secret = fx.view(41, 9, kPage);
    secret->setPrivate(true);
    guard->movePage(next.get(), secret.get());
    check(guard->noticeCount(next.get()) == 1 && guard->noticeCount(secret.get()) == 0,
        "guard: nothing moves between a normal and a private view");
}

}

int main(int argc, char** argv)
{
    qputenv("RAVEL_NO_SESSION", "1");
    qputenv("RAVEL_TEST_SANDBOX", "1");
    QGuiApplication app(argc, argv);

    test_site_keys();
    test_first_download_and_burst();
    test_allow_block_and_split();
    test_remembered_answers();
    test_block_site_blob_drip();
    test_ipv6_hosts();
    test_unattributed_budget();
    test_pending_clicks();
    test_click_in_other_tab();
    test_cdn_click_other_tab_on_cdn();
    test_old_prompt_and_blob_first();
    test_navigation();
    test_agent_and_closing();
    test_cap_and_limit();
    test_failed_download_does_not_count();
    test_failing_downloads_are_limited();
    test_block_while_the_first_is_running();
    test_one_file_by_itself();
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral(". .dotcheck")) == QStringLiteral("dotcheck"),
        "a dot after spaces cannot hide a download");
    {
        QTemporaryDir directory;
        QString const name = QStringLiteral("%3").repeated(125) + QStringLiteral(".txt");
        QFile first(Ravel::DownloadsManager::resolveUniqueDestinationPath(directory.path(), name));
        check(directory.isValid() && first.open(QIODevice::WriteOnly | QIODevice::NewOnly), "seed a percent-name collision");
        QString const second = QFileInfo(Ravel::DownloadsManager::resolveUniqueDestinationPath(directory.path(), name)).fileName();
        check(second.startsWith(QStringLiteral("%3%3")) && second.endsWith(QStringLiteral(" (1).txt"))
                && QFile::encodeName(second).size() <= 255,
            "collision names preserve literal placeholders within the byte limit");
    }
    test_guard_flood_allow_and_remember();
    test_guard_block_drip_and_site_controls();
    test_guard_blob_notice_and_idn();
    test_guard_two_tabs_and_unknown_view();
    test_guard_engine_view_cache();
    test_guard_forget_origin();
    test_guard_explicit_private_agent();
    test_guard_failed_download();
    test_guard_view_closed();
    test_guard_page_moves_to_another_view();

    if (g_failures > 0) {
        std::cerr << g_failures << " download gate test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all RAV-57 download gate tests passed\n";
    return 0;
}

#include "test_download_gate.moc"
