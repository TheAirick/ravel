// RAV-57 M6: a page that starts many downloads at once must ask first.
// DownloadGate (the rules, with an explicit clock) and DownloadGuard (the shell glue: hold paths,
// remembered answers in SitePrefsStore, private windows, views closing, agent tabs).

#include "model/DownloadGate.h"
#include "model/DownloadGuard.h"
#include "model/SitePrefsStore.h"

#include <QCoreApplication>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>

#include <iostream>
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

QString const kPage = QStringLiteral("https://files.example.com/reports");
QString dl(int i) { return QStringLiteral("https://files.example.com/dl?i=%1").arg(i); }

using Kind = DownloadGate::StartKind;
using Verdict = DownloadGate::Verdict;

// One download started at `now` and checked once its URL is known, as the guard does it: a
// QuickFirst/Gesture one is running already, a deferred one is classified from its hold path.
DownloadGate::Classification startDownload(DownloadGate& gate, QString const& url, qint64 now,
    bool isPrivate = false, Kind* kindOut = nullptr)
{
    auto const d = gate.decideAtStart(now);
    if (kindOut)
        *kindOut = d.kind;
    if (d.kind == Kind::Defer)
        return gate.classifyDeferred(url, QStringLiteral("f"), isPrivate, now);
    return gate.noteStarted(d, url, QStringLiteral("f"), isPrivate, now);
}

// A view whose page has started its first download (allowed), so the next one asks. `now`
// must be at least kQuietMs after any other download, with no prompt up.
int viewWithFirstDownload(DownloadGate& gate, int key, qint64 now, QString const& page = kPage)
{
    gate.addView(key, now);
    gate.notePageUrl(key, page, now);
    startDownload(gate, page + QStringLiteral("#first-download"), now);
    return key;
}

void test_site_keys()
{
    check(DownloadGate::siteKeyForUrl(QStringLiteral("https://www.Example.com/x")) == QStringLiteral("example.com"),
        "siteKeyForUrl: lower-case host without www.");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("blob:https://app.example.org/1234")) == QStringLiteral("app.example.org"),
        "siteKeyForUrl: a blob: URL belongs to its origin's host");
    check(DownloadGate::siteKeyForUrl(QStringLiteral("about:blank")).isEmpty(),
        "siteKeyForUrl: about:blank has no site");
    check(DownloadGate::registrableDomain(QStringLiteral("a.b.example.co.uk")) == QStringLiteral("example.co.uk"),
        "registrableDomain: a.b.example.co.uk -> example.co.uk");
    check(DownloadGate::registrableDomain(QStringLiteral("cdn.files.example.com")) == QStringLiteral("example.com"),
        "registrableDomain: cdn.files.example.com -> example.com");
    check(DownloadGate::registrableDomain(QStringLiteral("127.0.0.1")) == QStringLiteral("127.0.0.1"),
        "registrableDomain: an IP address is its own site");
    check(DownloadGate::isHoldPath(DownloadGate::holdPathPrefix() + QStringLiteral("7/held"))
            && !DownloadGate::isHoldPath(QStringLiteral("/home/u/Downloads/x")),
        "isHoldPath: only the /dev/null hold prefix");
    check(Ravel::autoDownloadPermissionFromString(QStringLiteral(" Allow ")) == AutoDownloadPermission::Allow
            && Ravel::autoDownloadPermissionFromString(QStringLiteral("block")) == AutoDownloadPermission::Block
            && Ravel::autoDownloadPermissionFromString(QStringLiteral("nonsense")) == AutoDownloadPermission::Ask,
        "permission strings: allow / block / anything else is ask");
}

void test_first_download_and_burst()
{
    DownloadGate gate;
    gate.addView(1, 0);
    gate.notePageUrl(1, kPage, 0);

    auto const first = gate.decideAtStart(1000);
    check(first.kind == Kind::QuickFirst, "first download: nothing has downloaded lately, it goes straight through");
    auto const firstResult = gate.noteStarted(first, dl(0), QStringLiteral("f0"), false, 1000);
    check(firstResult.verdict == Verdict::Allow && gate.downloadCount(1) == 1,
        "first download: allowed and counted against the page that started it");
    check(!gate.prompt(1).pending, "first download: no prompt");

    auto const second = gate.decideAtStart(1100);
    check(second.kind == Kind::Defer, "burst: the second download is decided once its URL is known");
    for (int i = 1; i <= 12; ++i) {
        auto const c = gate.classifyDeferred(dl(i), QStringLiteral("f%1.bin").arg(i), false, 1100 + i);
        if (c.verdict != Verdict::Hold || c.viewKey != 1) {
            check(false, "burst: every later download is held for the page's view");
            return;
        }
    }
    auto const prompt = gate.prompt(1);
    check(prompt.pending && prompt.count == 12 && prompt.site == QStringLiteral("files.example.com") && prompt.remember,
        "burst: one prompt for the whole burst, naming the page's site, with a count of 12 files");
    check(gate.decideAtStart(1100 + DownloadGate::kQuietMs * 5).kind == Kind::Defer,
        "burst: while a prompt is up nothing starts unchecked, however long ago the last download was");
}

// Must-fix 5: another tab having downloaded never costs a page its first download.
void test_first_download_after_other_tab()
{
    DownloadGate gate;
    viewWithFirstDownload(gate, 1, 0);
    gate.addView(2, 0);
    gate.notePageUrl(2, QStringLiteral("https://app.other.test/editor"), 0);

    Kind kind = Kind::Defer;
    QString const blob = QStringLiteral("blob:https://app.other.test/3f1c2a7e-0000-4000-8000-000000000001");
    auto const quietLater = startDownload(gate, blob, DownloadGate::kQuietMs + 10, false, &kind);
    check(kind == Kind::QuickFirst && quietLater.verdict == Verdict::Allow && quietLater.viewKey == 2,
        "first download: a blob: first download a few seconds after another tab's download starts at once and is kept");
    check(gate.downloadCount(2) == 1 && !gate.prompt(2).pending, "first download: it is counted for its own page, no prompt");

    // Two pages starting within the same few seconds: the second one's first download waits for
    // its URL, and is still allowed (fetched again) once it is known.
    DownloadGate gate2;
    viewWithFirstDownload(gate2, 1, 0);
    gate2.addView(2, 0);
    gate2.notePageUrl(2, QStringLiteral("https://app.other.test/"), 0);
    auto const close = startDownload(gate2, QStringLiteral("https://app.other.test/report.pdf"), 500, false, &kind);
    check(kind == Kind::Defer && close.verdict == Verdict::Allow && close.viewKey == 2,
        "first download: one started right after another tab's is checked first, then allowed");

    // A prompt up in one tab does not take another page's first download either.
    DownloadGate gate3;
    viewWithFirstDownload(gate3, 1, 0);
    gate3.classifyDeferred(dl(1), QStringLiteral("f1"), false, 10);
    gate3.addView(2, 0);
    gate3.notePageUrl(2, QStringLiteral("https://app.other.test/"), 0);
    auto const whilePrompt = startDownload(gate3, QStringLiteral("https://app.other.test/a.zip"), 60000, false, &kind);
    check(kind == Kind::Defer && whilePrompt.verdict == Verdict::Allow && gate3.prompt(1).count == 1 && !gate3.prompt(2).pending,
        "first download: allowed while another tab's prompt is up, and that prompt is unchanged");
}

// Must-fix 5: a page can't drip files one at a time, each a few seconds apart, without asking.
void test_drip_feed()
{
    DownloadGate gate;
    viewWithFirstDownload(gate, 1, 0);
    qint64 t = 0;
    int allowed = 1;
    for (int i = 1; i < DownloadGate::kUnpromptedLimit; ++i) {
        t += DownloadGate::kQuietMs + 100;
        Kind kind = Kind::Defer;
        if (startDownload(gate, dl(i), t, false, &kind).verdict == Verdict::Allow && kind == Kind::QuickFirst)
            ++allowed;
    }
    check(allowed == DownloadGate::kUnpromptedLimit && !gate.prompt(1).pending,
        "drip: a page saves its first few unprompted files (3 a minute) one by one");
    t += DownloadGate::kQuietMs + 100;
    auto const over = startDownload(gate, dl(9), t);
    check(over.verdict == Verdict::Hold && gate.prompt(1).count == 1 && gate.prompt(1).remember,
        "drip: the next one a few seconds later is held and the page asks");
    gate.answerPrompt(1, false, t + 1);

    // Unattributed downloads (no open page on their domain) are counted by their own domain.
    DownloadGate unmatched;
    unmatched.addView(1, 0);
    unmatched.notePageUrl(1, kPage, 0);
    QString const cdn = QStringLiteral("https://cdn.drip.test/file%1");
    int saved = 0;
    qint64 u = 0;
    for (int i = 0; i < DownloadGate::kUnpromptedLimit; ++i) {
        u += DownloadGate::kQuietMs + 100;
        if (startDownload(unmatched, cdn.arg(i), u).verdict == Verdict::Allow)
            ++saved;
    }
    check(saved == DownloadGate::kUnpromptedLimit && unmatched.downloadCount(1) == 0,
        "drip: a site no open page is on saves 3 files a minute, counted for that site, not for a tab");
    u += DownloadGate::kQuietMs + 100;
    auto const fourth = startDownload(unmatched, cdn.arg(9), u);
    auto const prompt = unmatched.prompt(1);
    check(fourth.verdict == Verdict::Hold && fourth.viewKey == 1 && prompt.site == QStringLiteral("cdn.drip.test") && !prompt.remember,
        "drip: the 4th is held on the person's tab; the prompt names the download's host and isn't remembered");
    unmatched.answerPrompt(1, false, u + 1);
    u += DownloadGate::kUnpromptedWindowMs + 1;
    check(startDownload(unmatched, cdn.arg(10), u).verdict == Verdict::Allow,
        "drip: a minute later that site may save another file");
    auto const burst = startDownload(unmatched, cdn.arg(11), u + 10);
    check(burst.verdict == Verdict::Hold, "drip: but an unattributed burst (the next one right away) is held");
}

void test_allow_block_and_remembered()
{
    QHash<QString, AutoDownloadPermission> remembered;
    DownloadGate gate;
    gate.setPermissionLookup([&](QString const& site, bool) { return remembered.value(site, AutoDownloadPermission::Ask); });

    viewWithFirstDownload(gate, 1, 0);
    for (int i = 1; i <= 3; ++i)
        gate.classifyDeferred(dl(i), QStringLiteral("f%1").arg(i), false, 10);
    auto const allow = gate.answerPrompt(1, true, 20);
    check(allow.ok && allow.released.size() == 3 && allow.dropped.isEmpty() && allow.remembered == AutoDownloadPermission::Allow
            && allow.remember && allow.site == QStringLiteral("files.example.com"),
        "Allow: releases every held download and asks to remember Allow for the page's site");
    check(allow.released.at(0).filename == QStringLiteral("f1") && allow.released.at(2).url == dl(3),
        "Allow: released downloads keep their URL and file name, in order");
    check(!gate.prompt(1).pending, "Allow: the prompt goes away");
    remembered.insert(allow.site, allow.remembered);
    auto const later = gate.classifyDeferred(dl(9), QStringLiteral("f9"), false, 30);
    check(later.verdict == Verdict::Allow && !gate.prompt(1).pending,
        "remembered Allow: later downloads from the site save without a prompt");

    viewWithFirstDownload(gate, 2, 10000, QStringLiteral("https://spam.example.net/"));
    for (int i = 1; i <= 4; ++i)
        gate.classifyDeferred(QStringLiteral("https://spam.example.net/x%1").arg(i), QStringLiteral("x"), false, 10010);
    auto const block = gate.answerPrompt(2, false, 10020);
    check(block.ok && block.dropped.size() == 4 && block.released.isEmpty() && block.remembered == AutoDownloadPermission::Block,
        "Block: drops every held download and asks to remember Block");
    remembered.insert(block.site, block.remembered);
    auto const blocked = gate.classifyDeferred(QStringLiteral("https://spam.example.net/x9"), QStringLiteral("x"), false, 10030);
    check(blocked.verdict == Verdict::Block && !gate.prompt(2).pending,
        "remembered Block: later downloads are dropped without a prompt");
    check(!gate.answerPrompt(2, true, 10040).ok, "answer: nothing to answer once the prompt is gone");

    // Must-fix 3: a remembered Allow covers the page's own site only.
    remembered.clear();
    remembered.insert(QStringLiteral("files.example.com"), AutoDownloadPermission::Allow);
    DownloadGate gate2;
    gate2.setPermissionLookup([&](QString const& site, bool) { return remembered.value(site, AutoDownloadPermission::Ask); });
    viewWithFirstDownload(gate2, 1, 0);
    auto const relatedSite = gate2.classifyDeferred(QStringLiteral("https://cdn.example.com/a"), QStringLiteral("a"), false, 10);
    check(relatedSite.verdict == Verdict::Hold && relatedSite.viewKey == 1,
        "remembered Allow: a download from another host of the same domain still asks");
    auto const relatedPrompt = gate2.prompt(1);
    check(relatedPrompt.site == QStringLiteral("cdn.example.com") && !relatedPrompt.remember,
        "remembered Allow: that prompt names the download's host and its answer isn't saved for the page");
    auto const relatedAnswer = gate2.answerPrompt(1, true, 20);
    check(relatedAnswer.ok && !relatedAnswer.remember && relatedAnswer.released.size() == 1,
        "answer: Allow on a prompt not all from the page's site releases the files but remembers nothing");

    // Two github.io sites: Allow for one says nothing about the other.
    remembered.clear();
    remembered.insert(QStringLiteral("alice.github.io"), AutoDownloadPermission::Allow);
    DownloadGate gh;
    gh.setPermissionLookup([&](QString const& site, bool) { return remembered.value(site, AutoDownloadPermission::Ask); });
    viewWithFirstDownload(gh, 1, 0, QStringLiteral("https://alice.github.io/tools/"));
    check(gh.classifyDeferred(QStringLiteral("https://alice.github.io/tools/b.zip"), QStringLiteral("b"), false, 10).verdict == Verdict::Allow,
        "github.io: alice.github.io's own downloads follow its remembered Allow");
    auto const bob = gh.classifyDeferred(QStringLiteral("https://bob.github.io/payload.exe"), QStringLiteral("p"), false, 20);
    check(bob.verdict == Verdict::Hold && gh.prompt(1).site == QStringLiteral("bob.github.io") && !gh.prompt(1).remember,
        "github.io: a download from bob.github.io on alice's page is held, named as bob.github.io, not remembered");
}

void test_gesture()
{
    DownloadGate gate;
    viewWithFirstDownload(gate, 1, 0);
    gate.noteUserGesture(1, 5000);
    auto const afterClick = gate.decideAtStart(5200);
    check(afterClick.kind == Kind::Gesture && afterClick.viewKey == 1,
        "gesture: a download right after a click in the view counts as the first again");
    check(gate.noteStarted(afterClick, dl(4), QStringLiteral("f4"), false, 5200).verdict == Verdict::Allow,
        "gesture: the page's own download after the click is saved");
    auto const next = gate.decideAtStart(5300);
    check(next.kind == Kind::Defer, "gesture: one click lets one download through");
    gate.classifyDeferred(dl(5), QStringLiteral("f5"), false, 5300);
    check(gate.prompt(1).pending && gate.prompt(1).count == 1, "gesture: the rest of the burst is held");
    gate.answerPrompt(1, false, 5400);

    gate.noteUserGesture(1, 10000);
    auto const late = gate.decideAtStart(10000 + DownloadGate::kGestureWindowMs + 1);
    check(late.kind != Kind::Gesture, "gesture: a click older than the window does not count");

    gate.setViewAgentForTesting(1, true);
    gate.noteUserGesture(1, 30000);
    check(gate.decideAtStart(30001).kind != Kind::Gesture, "gesture: clicks don't count in an agent view");
}

// Must-fix 1: a click in one tab never lets another page's download through.
void test_gesture_in_other_tab()
{
    DownloadGate gate;
    viewWithFirstDownload(gate, 1, 0, QStringLiteral("https://docs.example.com/"));
    viewWithFirstDownload(gate, 2, 5000, QStringLiteral("https://spam.flood.test/"));

    gate.noteUserGesture(1, 20000);
    auto const d = gate.decideAtStart(20100);
    check(d.kind == Kind::Gesture && d.viewKey == 1, "gesture elsewhere: the download is first taken as the clicked tab's");
    auto const r = gate.noteStarted(d, QStringLiteral("https://spam.flood.test/x1"), QStringLiteral("x1"), false, 20100);
    check(r.reassigned && r.viewKey == 2 && r.verdict == Verdict::Hold,
        "gesture elsewhere: a download from another open page's site is moved to that page and held there");
    check(gate.prompt(2).pending && gate.prompt(2).count == 1 && !gate.prompt(1).pending,
        "gesture elsewhere: the prompt shows on the page that started it, not on the clicked tab");
    auto const again = gate.decideAtStart(20200);
    check(again.kind == Kind::Gesture && again.viewKey == 1, "gesture elsewhere: the click is given back to the clicked tab");
    check(gate.noteStarted(again, QStringLiteral("https://docs.example.com/export.pdf"), QStringLiteral("e"), false, 20200).verdict == Verdict::Allow,
        "gesture elsewhere: the clicked tab's own download still goes through");

    // With Block remembered for the other page's site, it is dropped there.
    DownloadGate blocking;
    blocking.setPermissionLookup([](QString const& site, bool) {
        return site == QStringLiteral("spam.flood.test") ? AutoDownloadPermission::Block : AutoDownloadPermission::Ask;
    });
    viewWithFirstDownload(blocking, 1, 0, QStringLiteral("https://docs.example.com/"));
    viewWithFirstDownload(blocking, 2, 5000, QStringLiteral("https://spam.flood.test/"));
    blocking.noteUserGesture(1, 20000);
    auto const bd = blocking.decideAtStart(20100);
    auto const br = blocking.noteStarted(bd, QStringLiteral("https://spam.flood.test/x2"), QStringLiteral("x2"), false, 20100);
    check(br.reassigned && br.viewKey == 2 && br.verdict == Verdict::Block,
        "gesture elsewhere: with Block remembered for that page's site, it is dropped");

    // A link to a site no tab is on, clicked in tab 1: the click's download.
    gate.noteUserGesture(1, 40000);
    auto const link = gate.decideAtStart(40100);
    check(gate.noteStarted(link, QStringLiteral("https://mirror.unrelated.test/iso"), QStringLiteral("iso"), false, 40100).verdict == Verdict::Allow,
        "gesture: a download from a site no other tab is on is the click's");
}

void test_navigation_and_close_cancel()
{
    DownloadGate gate;
    viewWithFirstDownload(gate, 1, 0);
    gate.classifyDeferred(dl(1), QStringLiteral("f1"), false, 10);
    gate.classifyDeferred(dl(2), QStringLiteral("f2"), false, 11);

    auto const sameSite = gate.notePageUrl(1, QStringLiteral("https://files.example.com/reports#page2"), 20);
    check(sameSite.isEmpty() && gate.prompt(1).count == 2, "navigation: a change within the same site keeps the prompt");
    auto const loadNoGesture = gate.noteLoadStarted(1, 21);
    check(loadNoGesture.isEmpty() && gate.prompt(1).pending, "navigation: a load the page starts on its own does not reset it");

    // Must-fix 2: the page moving itself to a new subdomain keeps its count.
    auto const away = gate.notePageUrl(1, QStringLiteral("https://x1.example.com/"), 30);
    check(away.size() == 2 && !gate.prompt(1).pending && gate.downloadCount(1) >= 1,
        "navigation: a page that moves itself drops what it held but keeps its count");
    int heldAfterHops = 0;
    for (int hop = 2; hop <= 6; ++hop) {
        gate.notePageUrl(1, QStringLiteral("https://x%1.example.com/").arg(hop), 40 + hop);
        if (gate.classifyDeferred(QStringLiteral("https://x%1.example.com/f").arg(hop), QStringLiteral("f"), false, 50 + hop).verdict == Verdict::Hold)
            ++heldAfterHops;
        gate.notePageUrl(1, QStringLiteral("https://x%1.example.com/next").arg(hop), 60 + hop);
    }
    check(heldAfterHops == 5, "navigation: hopping from subdomain to subdomain never gets a fresh first download");
    gate.notePageUrl(1, QStringLiteral("https://other.example.org/"), 70);
    check(gate.classifyDeferred(QStringLiteral("https://other.example.org/f"), QStringLiteral("f"), false, 71).verdict == Verdict::Hold,
        "navigation: nor does moving itself to another site");

    // A navigation from Ravel's UI is a new page.
    gate.answerPrompt(1, false, 80);
    auto const userNav = gate.noteUserNavigation(1, 90);
    gate.notePageUrl(1, QStringLiteral("https://new.example.org/"), 91);
    check(gate.downloadCount(1) == 0 && gate.classifyDeferred(QStringLiteral("https://new.example.org/a"), QStringLiteral("a"), false, 92).verdict == Verdict::Allow,
        "navigation: after the user navigates from Ravel's UI the new page's first download is allowed");
    (void)userNav;
    gate.notePageUrl(1, QStringLiteral("https://hop.example.net/"), 93);
    check(gate.classifyDeferred(QStringLiteral("https://hop.example.net/a"), QStringLiteral("a"), false, 94).verdict == Verdict::Hold,
        "navigation: the user's navigation resets one page, not the page's next own move");

    viewWithFirstDownload(gate, 2, 10000);
    gate.classifyDeferred(dl(3), QStringLiteral("f3"), false, 10010);
    auto const userNav2 = gate.noteUserNavigation(2, 10020);
    check(userNav2.size() == 1 && !gate.prompt(2).pending, "navigation: the user navigating from Ravel's UI drops what was held");

    viewWithFirstDownload(gate, 3, 20000);
    gate.classifyDeferred(dl(4), QStringLiteral("f4"), false, 20010);
    gate.noteUserGesture(3, 20020);
    auto const linkClick = gate.noteLoadStarted(3, 20030);
    check(linkClick.size() == 1 && gate.downloadCount(3) == 0, "navigation: a load right after a click (a link) drops what was held");
    gate.notePageUrl(3, QStringLiteral("https://linked.example.org/"), 20031);
    check(gate.downloadCount(3) == 0, "navigation: and the page the link leads to starts with no downloads");
    startDownload(gate, QStringLiteral("https://linked.example.org/a"), 20032);
    gate.classifyDeferred(QStringLiteral("https://linked.example.org/b"), QStringLiteral("b"), false, 20033);
    auto const scripted = gate.noteLoadStarted(3, 20040);
    check(scripted.isEmpty() && gate.prompt(3).pending, "navigation: one click resets the page once, not on every scripted load");

    viewWithFirstDownload(gate, 4, 40000);
    gate.classifyDeferred(dl(6), QStringLiteral("f6"), false, 40010);
    gate.classifyDeferred(dl(7), QStringLiteral("f7"), false, 40011);
    auto const closed = gate.removeView(4);
    check(closed.size() == 2 && !gate.hasView(4) && !gate.prompt(4).pending, "close: closing the tab drops what it held");
}

void test_agent_views()
{
    DownloadGate gate;
    QSet<int> agentTabs { 42 };
    gate.setAgentLookup([&](int tabId) { return agentTabs.contains(tabId); });
    gate.addView(1, 0);
    gate.setViewTabId(1, 42);
    gate.notePageUrl(1, kPage, 0);
    gate.addView(2, 0);
    gate.notePageUrl(2, QStringLiteral("https://unrelated.test/"), 0);
    startDownload(gate, QStringLiteral("https://unrelated.test/x"), 0); // the other view is busy

    auto const first = gate.classifyDeferred(dl(0), QStringLiteral("a"), false, 10);
    check(first.verdict == Verdict::Allow && first.viewKey == 1,
        "agent: the first download on the page follows the Space's rules (allowed)");
    int blocked = 0;
    for (int i = 1; i <= 20; ++i) {
        if (gate.classifyDeferred(dl(i), QStringLiteral("a"), false, 20 + i).verdict == Verdict::AgentBlock)
            ++blocked;
    }
    check(blocked == 20 && !gate.prompt(1).pending, "agent: every later download is blocked and nothing prompts");
    check(gate.agentBlockedCount(1) == 20 && gate.agentBlockedCountForTab(42) == 20,
        "agent: the blocked count is kept for the agent's command results (downloads_blocked)");

    // Must-fix 4: downloads no page matches are never counted as the agent's, and never shown
    // on the agent's tab.
    int heldOnPerson = 0;
    for (int i = 0; i < 6; ++i) {
        auto const c = gate.classifyDeferred(QStringLiteral("https://cdn.nobody.test/%1").arg(i), QStringLiteral("n"), false, 100 + i);
        if (c.verdict == Verdict::Hold && c.viewKey == 2)
            ++heldOnPerson;
    }
    check(gate.agentBlockedCountForTab(42) == 20 && !gate.prompt(1).pending,
        "agent: unattributed downloads are never counted as the agent's blocked downloads");
    check(heldOnPerson == 5 && gate.prompt(2).site == QStringLiteral("cdn.nobody.test") && !gate.prompt(2).remember,
        "agent: they wait on the person's tab with a prompt naming their own host");

    DownloadGate onlyAgent;
    onlyAgent.setAgentLookup([&](int tabId) { return agentTabs.contains(tabId); });
    onlyAgent.addView(1, 0);
    onlyAgent.setViewTabId(1, 42);
    onlyAgent.notePageUrl(1, kPage, 0);
    onlyAgent.classifyDeferred(QStringLiteral("https://cdn.nobody.test/0"), QStringLiteral("n"), false, 10);
    auto const nobody = onlyAgent.classifyDeferred(QStringLiteral("https://cdn.nobody.test/1"), QStringLiteral("n"), false, 11);
    check(nobody.verdict == Verdict::NoView && onlyAgent.agentBlockedCount(1) == 0 && !onlyAgent.prompt(1).pending,
        "agent: with only agent tabs open, an unattributed burst is dropped, not put on the agent's tab");

    gate.noteUserNavigation(1, 1000);
    check(gate.agentBlockedCountForTab(42) == 0, "agent: a new page starts a new count");
}

void test_cap()
{
    DownloadGate gate;
    gate.setPermissionLookup([](QString const&, bool) { return AutoDownloadPermission::Allow; });
    viewWithFirstDownload(gate, 1, 0);
    int allowed = 1;
    for (int i = 1; i < DownloadGate::kCapCount; ++i) {
        if (gate.classifyDeferred(dl(i), QStringLiteral("f"), false, i * 10).verdict == Verdict::Allow)
            ++allowed;
    }
    check(allowed == DownloadGate::kCapCount, "cap: an allowed site saves up to the cap in one burst");
    auto const over = gate.classifyDeferred(dl(1000), QStringLiteral("f"), false, 1500);
    check(over.verdict == Verdict::Hold && gate.prompt(1).overCap,
        "cap: past 100 files in 10 s the downloads are held and the user is asked again");
    gate.classifyDeferred(dl(1001), QStringLiteral("f"), false, 1600);
    auto const answer = gate.answerPrompt(1, true, 1700);
    check(answer.released.size() == 2, "cap: Allow releases the held ones");
    check(gate.classifyDeferred(dl(1002), QStringLiteral("f"), false, 1800).verdict == Verdict::Allow,
        "cap: after Allow a fresh window starts");

    DownloadGate gate2;
    gate2.setPermissionLookup([](QString const&, bool) { return AutoDownloadPermission::Allow; });
    viewWithFirstDownload(gate2, 1, 0);
    for (int i = 1; i < DownloadGate::kCapCount; ++i)
        gate2.classifyDeferred(dl(i), QStringLiteral("f"), false, 100);
    auto const afterWindow = gate2.classifyDeferred(dl(500), QStringLiteral("f"), false, 100 + DownloadGate::kCapWindowMs + 1);
    check(afterWindow.verdict == Verdict::Allow, "cap: once the window has passed, downloads save again");

    // NH1: at most kHeldLimit held downloads are kept; the prompt says there were more.
    DownloadGate many;
    viewWithFirstDownload(many, 1, 0);
    for (int i = 1; i <= DownloadGate::kHeldLimit + 25; ++i)
        many.classifyDeferred(dl(i), QStringLiteral("f"), false, 10);
    auto const manyPrompt = many.prompt(1);
    check(manyPrompt.count == DownloadGate::kHeldLimit && manyPrompt.more,
        "held list: kept to 1000 files, and the prompt knows more were started (\"1000+ files\")");
    check(many.answerPrompt(1, true, 20).released.size() == DownloadGate::kHeldLimit && !many.prompt(1).more,
        "held list: Allow releases the 1000 kept, and the overflow is forgotten with the prompt");
}

void test_attribution()
{
    DownloadGate gate;
    gate.addView(1, 0);
    gate.notePageUrl(1, QStringLiteral("https://a.example.com/"), 0);
    gate.addView(2, 0);
    gate.notePageUrl(2, QStringLiteral("https://b.example.org/"), 50);
    gate.addView(3, 0);
    gate.setViewPrivate(3, true);
    gate.notePageUrl(3, QStringLiteral("https://a.example.com/"), 60);
    startDownload(gate, QStringLiteral("https://cdn.a.example.com/x"), 70);
    check(gate.downloadCount(1) == 1 && gate.downloadCount(2) == 0 && gate.downloadCount(3) == 0,
        "attribution: a download goes to the view on the same domain (cdn.a.example.com -> a.example.com), same private-ness");
    int key = -1;
    check(gate.matchFor(QStringLiteral("https://cdn.a.example.com/x"), false, &key) == DownloadGate::Match::Related && key == 1,
        "attribution: another host of the page's domain is a related match");
    check(gate.matchFor(QStringLiteral("https://a.example.com/x"), false, &key) == DownloadGate::Match::Exact && key == 1,
        "attribution: the page's own host is an exact match");
    auto const nowhere = startDownload(gate, QStringLiteral("https://nowhere.test/x"), 80 + DownloadGate::kQuietMs);
    check(nowhere.verdict == Verdict::Allow && gate.downloadCount(2) == 0,
        "attribution (NH6): a first download no page matches is allowed and counted for its own site, not for a tab");
    check(gate.matchFor(QStringLiteral("https://nowhere.test/x"), false, &key) == DownloadGate::Match::None && key == 2,
        "attribution: with no match, the most recently active tab is where a prompt would show");
    startDownload(gate, QStringLiteral("https://a.example.com/p"), 90 + 2 * DownloadGate::kQuietMs, true);
    check(gate.downloadCount(3) == 1, "attribution: a private download only goes to a private view");
}

// ---- DownloadGuard ----

class FakeView : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString url READ url NOTIFY urlChanged)
    Q_PROPERTY(int tabId READ tabId NOTIFY tabIdChanged)
    Q_PROPERTY(bool privateSession READ privateSession NOTIFY privateSessionChanged)

public:
    QString url() const { return m_url; }
    int tabId() const { return m_tabId; }
    bool privateSession() const { return m_private; }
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
quint64 g_nextDownloadId = 100;

// What the engine does for one page-started download: ask for a path (the gate's start
// decision), then report the download with its URL. Returns the hold path, or "" if it ran.
QString engineDownload(DownloadGuard* guard, QString const& url, QString const& filename, bool isPrivate = false,
    quint64* idOut = nullptr)
{
    QString holdPath;
    quint64 const id = g_nextDownloadId++;
    if (idOut)
        *idOut = id;
    if (guard->decideAtStart(filename, &holdPath) == DownloadGuard::StartAnswer::Proceed) {
        guard->handleDownloadAdded(id, url, QStringLiteral("/tmp/Downloads/") + filename, isPrivate);
        return {};
    }
    guard->handleDownloadAdded(id, url, holdPath, isPrivate);
    return holdPath;
}

// One flood through the guard, a few quiet seconds after the last download: the first download
// (a real path) and n more, which are held.
QStringList floodThroughGuard(DownloadGuard* guard, int n, bool isPrivate = false, QString const& site = kPage)
{
    g_clock += DownloadGate::kQuietMs + 1000;
    QStringList holdPaths;
    engineDownload(guard, site + QStringLiteral("/first"), QStringLiteral("first.bin"), isPrivate);
    for (int i = 1; i <= n; ++i) {
        QString const holdPath = engineDownload(guard, site + QStringLiteral("/dl?i=%1").arg(i), QStringLiteral("f%1.bin").arg(i), isPrivate);
        if (!holdPath.isEmpty())
            holdPaths << holdPath;
    }
    QCoreApplication::processEvents();
    return holdPaths;
}

// The user navigates the view from Ravel's UI (address bar, bookmark): a new page.
void userNavigates(FakeView* view, QString const& url)
{
    emit view->aboutToNavigate();
    view->setUrl(url);
}

struct GuardFixture {
    DownloadGuard* guard { DownloadGuard::instance() };
    QVector<Fetched> fetched;
    QVector<quint64> cancelled;

    GuardFixture()
    {
        guard->resetForTesting();
        guard->setClockForTesting([]() { return g_clock; });
        guard->setFetchHandlerForTesting([this](QString const& url, QString const& name, bool isPrivate) {
            fetched.append({ url, name, isPrivate });
        });
        guard->setCancelHandlerForTesting([this](quint64 id) { cancelled.append(id); });
    }
    ~GuardFixture()
    {
        guard->setSitePrefsStore(nullptr);
        guard->setTabManager(nullptr);
        guard->resetForTesting();
    }
};

void test_guard()
{
    QTemporaryDir dir;
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    auto& fetched = fx.fetched;
    Ravel::SitePrefsStore prefs;
    prefs.setPrefsPathForTesting(dir.filePath(QStringLiteral("site-prefs.json")));
    guard->setSitePrefsStore(&prefs);
    FakeTabManager tabs;
    guard->setTabManager(&tabs);

    auto view = std::make_unique<FakeView>();
    view->setTabId(7);
    guard->registerView(view.get());
    view->setUrl(kPage);

    QStringList const holdPaths = floodThroughGuard(guard, 12);
    check(holdPaths.size() == 12, "guard: after the first download, each later one gets a hold path");
    bool allUnwritable = true;
    for (QString const& p : holdPaths) {
        QFile f(p);
        if (f.open(QIODevice::WriteOnly) || QFile::exists(p))
            allUnwritable = false;
    }
    check(allUnwritable && holdPaths.first().startsWith(QStringLiteral("/dev/null/")),
        "guard: a held download's path is under /dev/null, so no byte can reach the disk");
    check(guard->promptPending(view.get()) && guard->promptCount(view.get()) == 12
            && guard->promptSite(view.get()) == QStringLiteral("files.example.com") && !guard->promptMore(view.get()),
        "guard: the view shows one prompt for 12 files from files.example.com");
    check(fetched.isEmpty() && fx.cancelled.isEmpty(), "guard: nothing is fetched or cancelled before the user answers");

    guard->answerPrompt(view.get(), true);
    check(fetched.size() == 12 && fetched.first().filename == QStringLiteral("f1.bin") && fetched.last().url == kPage + QStringLiteral("/dl?i=12"),
        "guard: Allow fetches all 12 held downloads into the Downloads folder");
    check(!guard->promptPending(view.get()), "guard: Allow hides the prompt");
    check(guard->sitePermission(QStringLiteral("files.example.com")) == QStringLiteral("allow"),
        "guard: Allow is remembered as the site's Automatic Downloads permission");
    prefs.saveNow();
    QFile saved(dir.filePath(QStringLiteral("site-prefs.json")));
    saved.open(QIODevice::ReadOnly);
    QJsonObject const root = QJsonDocument::fromJson(saved.readAll()).object();
    check(root.value(QStringLiteral("sites")).toObject().value(QStringLiteral("files.example.com")).toObject()
                  .value(QStringLiteral("permission.automaticDownloads")).toString()
            == QStringLiteral("allow"),
        "guard: the answer is saved with the site's other preferences (site-prefs.json)");

    // Remembered Allow: the next burst saves without asking.
    fetched.clear();
    view->setUrl(QStringLiteral("https://files.example.com/next"));
    engineDownload(guard, dl(50), QStringLiteral("g1"));
    QCoreApplication::processEvents();
    check(fetched.size() == 1 && !guard->promptPending(view.get()), "guard: with Allow remembered, the next download saves without a prompt");

    // Site Controls: Block while a new prompt is up answers it.
    guard->resetSitePermissions(QStringLiteral("files.example.com"));
    check(guard->sitePermission(QStringLiteral("files.example.com")) == QStringLiteral("ask"),
        "guard: Reset Site Permissions puts Automatic Downloads back to Ask");
    fetched.clear();
    userNavigates(view.get(), QStringLiteral("https://elsewhere.example.org/"));
    userNavigates(view.get(), kPage);
    floodThroughGuard(guard, 5);
    check(guard->promptCount(view.get()) == 5, "guard: a new page asks again");
    guard->setSitePermission(QStringLiteral("files.example.com"), QStringLiteral("block"));
    check(!guard->promptPending(view.get()) && fetched.isEmpty() && guard->sitePermission(QStringLiteral("files.example.com")) == QStringLiteral("block"),
        "guard: choosing Block in Site Controls answers the open prompt (nothing saved)");

    // Must-fix 2 through the guard: the page moving itself doesn't start a new page.
    guard->setSitePermission(QStringLiteral("files.example.com"), QStringLiteral("ask"));
    userNavigates(view.get(), kPage + QStringLiteral("?fresh"));
    floodThroughGuard(guard, 2);
    guard->answerPrompt(view.get(), false);
    guard->setSitePermission(QStringLiteral("files.example.com"), QStringLiteral("ask"));
    view->setUrl(QStringLiteral("https://hop1.example.com/"));
    g_clock += DownloadGate::kQuietMs + 1000;
    engineDownload(guard, QStringLiteral("https://hop1.example.com/a"), QStringLiteral("a"));
    engineDownload(guard, QStringLiteral("https://hop1.example.com/b"), QStringLiteral("b"));
    QCoreApplication::processEvents();
    check(guard->promptCount(view.get()) == 1,
        "guard: after the page moves itself to a new subdomain, its next downloads still count (only the drip allowance is left)");

    // Navigation away and closing the tab drop what is held.
    fetched.clear();
    userNavigates(view.get(), kPage);
    floodThroughGuard(guard, 3);
    emit view->aboutToNavigate();
    check(!guard->promptPending(view.get()) && fetched.isEmpty(), "guard: navigating away drops the held downloads");
    view->setUrl(QStringLiteral("https://files.example.com/after"));
    floodThroughGuard(guard, 3);
    check(guard->promptCount(view.get()) == 3, "guard: the next burst on the new page is held again");
    emit tabs.tabClosed(7);
    check(!guard->promptPending(view.get()), "guard: closing the tab drops the held downloads");
    floodThroughGuard(guard, 2);
    QPointer<FakeView> watch(view.get());
    view.reset();
    check(!watch && fetched.isEmpty(), "guard: a destroyed view's held downloads are dropped, never fetched");

    // Explicit downloads ("Download Link") always go through.
    auto view2 = std::make_unique<FakeView>();
    view2->setTabId(8);
    guard->registerView(view2.get());
    view2->setUrl(kPage);
    floodThroughGuard(guard, 1);
    {
        QString holdPath;
        DownloadGuard::ExplicitDownloadScope scope(view2.get());
        check(guard->decideAtStart(QStringLiteral("link.pdf"), &holdPath) == DownloadGuard::StartAnswer::Proceed,
            "guard: a download the user picked from the menu is never held");
    }
    view2.reset();

    // Private views: the answer applies, but nothing is saved, and it's gone with the session.
    auto priv = std::make_unique<FakeView>();
    priv->setTabId(9);
    priv->setPrivate(true);
    guard->registerView(priv.get());
    priv->setUrl(QStringLiteral("https://private.example.net/"));
    floodThroughGuard(guard, 3, true, QStringLiteral("https://private.example.net"));
    fetched.clear();
    check(guard->promptCount(priv.get()) == 3, "guard: a private view's burst is held too");
    guard->answerPrompt(priv.get(), true);
    check(fetched.size() == 3 && fetched.first().isPrivate, "guard: Allow in a private view fetches in the private session");
    check(guard->sitePermission(QStringLiteral("private.example.net"), true) == QStringLiteral("allow")
            && guard->sitePermission(QStringLiteral("private.example.net"), false) == QStringLiteral("ask")
            && !prefs.sitePrefKeys(QStringLiteral("private.example.net")).contains(QStringLiteral("permission.automaticDownloads")),
        "guard: a private window's answer is kept in memory only, never in site-prefs.json");
    emit tabs.privateSessionReset();
    check(guard->sitePermission(QStringLiteral("private.example.net"), true) == QStringLiteral("ask"),
        "guard: clearing the private session forgets its answers");
}

void test_guard_agent()
{
    GuardFixture fx;
    FakeTabManager tabs;
    fx.guard->setTabManager(&tabs);
    tabs.agentTabs.insert(11);
    auto agent = std::make_unique<FakeView>();
    agent->setTabId(11);
    fx.guard->registerView(agent.get());
    agent->setUrl(kPage);
    floodThroughGuard(fx.guard, 30);
    check(!fx.guard->promptPending(agent.get()), "guard: an agent tab never shows the prompt");
    check(fx.guard->downloadsBlockedForTab(11) == 30, "guard: the agent tab's 30 extra downloads are blocked and counted");
    check(fx.fetched.isEmpty(), "guard: nothing after the agent tab's first download is saved");
}

// Must-fix 1 and 5 through the guard: downloads that started at once and turn out not to be
// allowed are cancelled (the cancel hook), then held for the right page.
void test_guard_running_downloads()
{
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    auto docs = std::make_unique<FakeView>();
    docs->setTabId(1);
    guard->registerView(docs.get());
    docs->setUrl(QStringLiteral("https://docs.example.com/"));
    auto spam = std::make_unique<FakeView>();
    spam->setTabId(2);
    guard->registerView(spam.get());
    spam->setUrl(QStringLiteral("https://spam.flood.test/"));

    g_clock += 10000;
    engineDownload(guard, QStringLiteral("https://spam.flood.test/first"), QStringLiteral("first"));
    QCoreApplication::processEvents();
    check(fx.cancelled.isEmpty() && !guard->promptPending(spam.get()), "guard: the spam page's first download runs");

    // A click in the docs tab, and the spam page's next download starts in that moment.
    g_clock += 20000;
    emit docs->userGesture();
    quint64 stolenId = 0;
    QString const path = engineDownload(guard, QStringLiteral("https://spam.flood.test/x1"), QStringLiteral("x1"), false, &stolenId);
    QCoreApplication::processEvents();
    check(path.isEmpty() && fx.cancelled == QVector<quint64> { stolenId },
        "guard: a download riding another tab's click starts, then is cancelled once its URL shows whose it is");
    check(guard->promptCount(spam.get()) == 1 && !guard->promptPending(docs.get()),
        "guard: it is held on the page that started it, and the clicked tab shows nothing");
    guard->answerPrompt(spam.get(), true);
    check(fx.fetched.size() == 1 && fx.fetched.first().url == QStringLiteral("https://spam.flood.test/x1"),
        "guard: Allow on that page fetches it again");
    QString const docsPath = engineDownload(guard, QStringLiteral("https://docs.example.com/export.pdf"), QStringLiteral("export.pdf"));
    check(docsPath.isEmpty() && fx.cancelled.size() == 1, "guard: the click still lets the docs tab's own download through");

    // A page dripping files a few seconds apart: the 4th unprompted one is stopped and held.
    auto drip = std::make_unique<FakeView>();
    drip->setTabId(3);
    guard->registerView(drip.get());
    drip->setUrl(QStringLiteral("https://drip.example.org/"));
    fx.cancelled.clear();
    quint64 lastId = 0;
    for (int i = 0; i <= DownloadGate::kUnpromptedLimit; ++i) {
        g_clock += DownloadGate::kQuietMs + 500;
        engineDownload(guard, QStringLiteral("https://drip.example.org/f%1").arg(i), QStringLiteral("f%1").arg(i), false, &lastId);
    }
    QCoreApplication::processEvents();
    check(fx.cancelled == QVector<quint64> { lastId } && guard->promptCount(drip.get()) == 1,
        "guard: a page that drips files gets 3 a minute; the 4th is stopped and the page asks");
}

// NH4 and must-fix 4 through the guard.
void test_guard_notices_and_neutral_prompt()
{
    QTemporaryDir dir;
    GuardFixture fx;
    DownloadGuard* guard = fx.guard;
    Ravel::SitePrefsStore prefs;
    prefs.setPrefsPathForTesting(dir.filePath(QStringLiteral("site-prefs.json")));
    guard->setSitePrefsStore(&prefs);
    auto view = std::make_unique<FakeView>();
    view->setTabId(4);
    guard->registerView(view.get());
    view->setUrl(QStringLiteral("https://app.example.com/"));

    g_clock += 10000;
    engineDownload(guard, QStringLiteral("blob:https://app.example.com/0000-1"), QStringLiteral("one.txt"));
    engineDownload(guard, QStringLiteral("blob:https://app.example.com/0000-2"), QStringLiteral("two.txt"));
    engineDownload(guard, QStringLiteral("data:text/plain,three"), QStringLiteral("three.txt"));
    engineDownload(guard, QStringLiteral("https://app.example.com/four.txt"), QStringLiteral("four.txt"));
    QCoreApplication::processEvents();
    check(guard->promptCount(view.get()) == 3, "notice: the page's later blob:, data: and https downloads are held");
    guard->answerPrompt(view.get(), true);
    QCoreApplication::processEvents();
    check(fx.fetched.size() == 1 && guard->noticeCount(view.get()) == 2,
        "notice: Allow fetches what can be fetched again; the blob: and data: files that can't are counted in a notice");
    guard->dismissNotice(view.get());
    check(guard->noticeCount(view.get()) == 0, "notice: OK dismisses it");

    // Downloads no open page matches: neutral prompt, answer not saved for the tab's site.
    guard->resetSitePermissions(QStringLiteral("app.example.com"));
    userNavigates(view.get(), QStringLiteral("https://app.example.com/fresh"));
    fx.fetched.clear();
    g_clock += 10000;
    engineDownload(guard, QStringLiteral("https://cdn.elsewhere.test/a"), QStringLiteral("a"));
    engineDownload(guard, QStringLiteral("https://cdn.elsewhere.test/b"), QStringLiteral("b"));
    engineDownload(guard, QStringLiteral("https://other.unrelated.test/c"), QStringLiteral("c"));
    QCoreApplication::processEvents();
    check(guard->promptCount(view.get()) == 2 && guard->promptSite(view.get()).isEmpty(),
        "neutral prompt: downloads from two unrelated hosts wait on the person's tab as \"This page\"");
    guard->answerPrompt(view.get(), true);
    check(fx.fetched.size() == 2 && guard->sitePermission(QStringLiteral("app.example.com")) == QStringLiteral("ask")
            && guard->sitePermission(QStringLiteral("cdn.elsewhere.test")) == QStringLiteral("ask"),
        "neutral prompt: Allow saves the files but remembers nothing for any site");
}

}

int main(int argc, char** argv)
{
    qputenv("RAVEL_NO_SESSION", "1");
    qputenv("RAVEL_TEST_SANDBOX", "1");
    QGuiApplication app(argc, argv);

    test_site_keys();
    test_first_download_and_burst();
    test_first_download_after_other_tab();
    test_drip_feed();
    test_allow_block_and_remembered();
    test_gesture();
    test_gesture_in_other_tab();
    test_navigation_and_close_cancel();
    test_agent_views();
    test_cap();
    test_attribution();
    test_guard();
    test_guard_agent();
    test_guard_running_downloads();
    test_guard_notices_and_neutral_prompt();

    if (g_failures > 0) {
        std::cerr << g_failures << " download gate test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all RAV-57 download gate tests passed\n";
    return 0;
}

#include "test_download_gate.moc"
