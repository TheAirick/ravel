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

// A view whose page has started its first download (allowed), so the next one asks.
int viewWithFirstDownload(DownloadGate& gate, int key, qint64 now, QString const& page = kPage)
{
    gate.addView(key, now);
    gate.notePageUrl(key, page, now);
    QString const firstUrl = page + QStringLiteral("#first-download");
    auto const d = gate.decideAtStart(now);
    if (d.kind == DownloadGate::StartKind::Defer)
        gate.classifyDeferred(firstUrl, QStringLiteral("first"), false, now);
    else
        gate.noteStarted(d, firstUrl, false, now);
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
    check(first.kind == DownloadGate::StartKind::QuickFirst, "first download: no page has downloaded yet, it goes straight through");
    gate.noteStarted(first, dl(0), false, 1000);
    check(gate.downloadCount(1) == 1, "first download: counted against the page that started it");
    check(!gate.prompt(1).pending, "first download: no prompt");

    auto const second = gate.decideAtStart(1100);
    check(second.kind == DownloadGate::StartKind::Defer, "burst: the second download is decided once its URL is known");
    for (int i = 1; i <= 12; ++i) {
        auto const c = gate.classifyDeferred(dl(i), QStringLiteral("f%1.bin").arg(i), false, 1100 + i);
        if (c.verdict != DownloadGate::Verdict::Hold || c.viewKey != 1) {
            check(false, "burst: every later download is held for the page's view");
            return;
        }
    }
    auto const prompt = gate.prompt(1);
    check(prompt.pending && prompt.count == 12 && prompt.site == QStringLiteral("files.example.com"),
        "burst: one prompt for the whole burst, with the site and a count of 12 files");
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
    check(allow.ok && allow.released.size() == 3 && allow.dropped.isEmpty() && allow.remembered == AutoDownloadPermission::Allow,
        "Allow: releases every held download and asks to remember Allow");
    check(allow.released.at(0).filename == QStringLiteral("f1") && allow.released.at(2).url == dl(3),
        "Allow: released downloads keep their URL and file name, in order");
    check(!gate.prompt(1).pending, "Allow: the prompt goes away");
    remembered.insert(allow.site, allow.remembered);
    auto const later = gate.classifyDeferred(dl(9), QStringLiteral("f9"), false, 30);
    check(later.verdict == DownloadGate::Verdict::Allow && !gate.prompt(1).pending,
        "remembered Allow: later downloads from the site save without a prompt");

    viewWithFirstDownload(gate, 2, 100, QStringLiteral("https://spam.example.net/"));
    for (int i = 1; i <= 4; ++i)
        gate.classifyDeferred(QStringLiteral("https://spam.example.net/x%1").arg(i), QStringLiteral("x"), false, 110);
    auto const block = gate.answerPrompt(2, false, 120);
    check(block.ok && block.dropped.size() == 4 && block.released.isEmpty() && block.remembered == AutoDownloadPermission::Block,
        "Block: drops every held download and asks to remember Block");
    remembered.insert(block.site, block.remembered);
    auto const blocked = gate.classifyDeferred(QStringLiteral("https://spam.example.net/x9"), QStringLiteral("x"), false, 130);
    check(blocked.verdict == DownloadGate::Verdict::Block && !gate.prompt(2).pending,
        "remembered Block: later downloads are dropped without a prompt");
    check(!gate.answerPrompt(2, true, 140).ok, "answer: nothing to answer once the prompt is gone");

    // A remembered Allow covers the page's own site only.
    remembered.insert(QStringLiteral("files.example.com"), AutoDownloadPermission::Allow);
    DownloadGate gate2;
    gate2.setPermissionLookup([&](QString const& site, bool) { return remembered.value(site, AutoDownloadPermission::Ask); });
    viewWithFirstDownload(gate2, 1, 0);
    auto const crossSite = gate2.classifyDeferred(QStringLiteral("https://elsewhere.test/a"), QStringLiteral("a"), false, 10);
    check(crossSite.verdict == DownloadGate::Verdict::Hold,
        "remembered Allow: a download from another site (attribution not certain) still asks");
}

void test_gesture()
{
    DownloadGate gate;
    viewWithFirstDownload(gate, 1, 0);
    gate.noteUserGesture(1, 5000);
    auto const afterClick = gate.decideAtStart(5200);
    check(afterClick.kind == DownloadGate::StartKind::Gesture && afterClick.viewKey == 1,
        "gesture: a download right after a click in the view counts as the first again");
    auto const next = gate.decideAtStart(5300);
    check(next.kind == DownloadGate::StartKind::Defer, "gesture: one click lets one download through");
    gate.classifyDeferred(dl(5), QStringLiteral("f5"), false, 5300);
    check(gate.prompt(1).pending && gate.prompt(1).count == 1, "gesture: the rest of the burst is held");

    gate.noteUserGesture(1, 10000);
    auto const late = gate.decideAtStart(10000 + DownloadGate::kGestureWindowMs + 1);
    check(late.kind != DownloadGate::StartKind::Gesture, "gesture: a click older than the window does not count");

    gate.setViewAgentForTesting(1, true);
    gate.noteUserGesture(1, 30000);
    check(gate.decideAtStart(30001).kind != DownloadGate::StartKind::Gesture, "gesture: clicks don't count in an agent view");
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

    auto const away = gate.notePageUrl(1, QStringLiteral("https://other.example.org/"), 30);
    check(away.size() == 2 && !gate.prompt(1).pending && gate.downloadCount(1) == 0,
        "navigation: moving to another site drops what was held and starts a new page");

    viewWithFirstDownload(gate, 2, 100);
    gate.classifyDeferred(dl(3), QStringLiteral("f3"), false, 110);
    auto const userNav = gate.noteUserNavigation(2, 120);
    check(userNav.size() == 1 && !gate.prompt(2).pending, "navigation: the user navigating from Ravel's UI drops what was held");

    viewWithFirstDownload(gate, 3, 200);
    gate.classifyDeferred(dl(4), QStringLiteral("f4"), false, 210);
    gate.noteUserGesture(3, 220);
    auto const linkClick = gate.noteLoadStarted(3, 230);
    check(linkClick.size() == 1 && gate.downloadCount(3) == 0, "navigation: a load right after a click (a link) drops what was held");
    gate.decideAtStart(231); // the click's own download
    gate.classifyDeferred(dl(5), QStringLiteral("f5"), false, 232);
    auto const scripted = gate.noteLoadStarted(3, 240);
    check(scripted.isEmpty() && gate.prompt(3).pending, "navigation: one click resets the page once, not on every scripted load");

    viewWithFirstDownload(gate, 4, 300);
    gate.classifyDeferred(dl(6), QStringLiteral("f6"), false, 310);
    gate.classifyDeferred(dl(7), QStringLiteral("f7"), false, 311);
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
    gate.noteStarted(gate.decideAtStart(0), QStringLiteral("https://unrelated.test/x"), false, 0); // the other view is busy

    auto const first = gate.classifyDeferred(dl(0), QStringLiteral("a"), false, 10);
    check(first.verdict == DownloadGate::Verdict::Allow && first.viewKey == 1,
        "agent: the first download on the page follows the Space's rules (allowed)");
    int blocked = 0;
    for (int i = 1; i <= 20; ++i) {
        if (gate.classifyDeferred(dl(i), QStringLiteral("a"), false, 20 + i).verdict == DownloadGate::Verdict::AgentBlock)
            ++blocked;
    }
    check(blocked == 20 && !gate.prompt(1).pending, "agent: every later download is blocked and nothing prompts");
    check(gate.agentBlockedCount(1) == 20 && gate.agentBlockedCountForTab(42) == 20,
        "agent: the blocked count is kept for the agent's command results (downloads_blocked)");
    gate.noteUserNavigation(1, 100);
    check(gate.agentBlockedCountForTab(42) == 0, "agent: a new page starts a new count");
}

void test_cap()
{
    DownloadGate gate;
    gate.setPermissionLookup([](QString const&, bool) { return AutoDownloadPermission::Allow; });
    viewWithFirstDownload(gate, 1, 0);
    int allowed = 1;
    for (int i = 1; i < DownloadGate::kCapCount; ++i) {
        if (gate.classifyDeferred(dl(i), QStringLiteral("f"), false, i * 10).verdict == DownloadGate::Verdict::Allow)
            ++allowed;
    }
    check(allowed == DownloadGate::kCapCount, "cap: an allowed site saves up to the cap in one burst");
    auto const over = gate.classifyDeferred(dl(1000), QStringLiteral("f"), false, 1500);
    check(over.verdict == DownloadGate::Verdict::Hold && gate.prompt(1).overCap,
        "cap: past 100 files in 10 s the downloads are held and the user is asked again");
    gate.classifyDeferred(dl(1001), QStringLiteral("f"), false, 1600);
    auto const answer = gate.answerPrompt(1, true, 1700);
    check(answer.released.size() == 2, "cap: Allow releases the held ones");
    check(gate.classifyDeferred(dl(1002), QStringLiteral("f"), false, 1800).verdict == DownloadGate::Verdict::Allow,
        "cap: after Allow a fresh window starts");

    DownloadGate gate2;
    gate2.setPermissionLookup([](QString const&, bool) { return AutoDownloadPermission::Allow; });
    viewWithFirstDownload(gate2, 1, 0);
    for (int i = 1; i < DownloadGate::kCapCount; ++i)
        gate2.classifyDeferred(dl(i), QStringLiteral("f"), false, 100);
    auto const afterWindow = gate2.classifyDeferred(dl(500), QStringLiteral("f"), false, 100 + DownloadGate::kCapWindowMs + 1);
    check(afterWindow.verdict == DownloadGate::Verdict::Allow, "cap: once the window has passed, downloads save again");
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
    gate.noteStarted(gate.decideAtStart(70), QStringLiteral("https://cdn.a.example.com/x"), false, 70);
    check(gate.downloadCount(1) == 1 && gate.downloadCount(2) == 0 && gate.downloadCount(3) == 0,
        "attribution: a download goes to the view on the same site (cdn.a.example.com -> a.example.com), same private-ness");
    gate.noteStarted({ DownloadGate::StartKind::QuickFirst, -1 }, QStringLiteral("https://nowhere.test/x"), false, 80);
    check(gate.downloadCount(2) == 1, "attribution: no site match -> the most recently active view");
    gate.noteStarted({ DownloadGate::StartKind::QuickFirst, -1 }, QStringLiteral("https://a.example.com/p"), true, 90);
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

// One flood through the guard: the first download (a real path) and n more, which are held.
QStringList floodThroughGuard(DownloadGuard* guard, int n, bool isPrivate = false)
{
    QStringList holdPaths;
    QString holdPath;
    if (guard->decideAtStart(QStringLiteral("first.bin"), &holdPath) == DownloadGuard::StartAnswer::Proceed)
        guard->handleDownloadAdded(dl(0), QStringLiteral("/tmp/Downloads/first.bin"), isPrivate);
    for (int i = 1; i <= n; ++i) {
        holdPath.clear();
        if (guard->decideAtStart(QStringLiteral("f%1.bin").arg(i), &holdPath) != DownloadGuard::StartAnswer::Hold)
            continue;
        holdPaths << holdPath;
        guard->handleDownloadAdded(dl(i), holdPath, isPrivate);
    }
    QCoreApplication::processEvents();
    return holdPaths;
}

void test_guard()
{
    QTemporaryDir dir;
    auto* guard = DownloadGuard::instance();
    guard->resetForTesting();
    qint64 clock = 1000;
    guard->setClockForTesting([&clock]() { return clock; });
    QVector<Fetched> fetched;
    guard->setFetchHandlerForTesting([&fetched](QString const& url, QString const& name, bool isPrivate) {
        fetched.append({ url, name, isPrivate });
    });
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
            && guard->promptSite(view.get()) == QStringLiteral("files.example.com"),
        "guard: the view shows one prompt for 12 files from files.example.com");
    check(fetched.isEmpty(), "guard: nothing is fetched before the user answers");

    guard->answerPrompt(view.get(), true);
    check(fetched.size() == 12 && fetched.first().filename == QStringLiteral("f1.bin") && fetched.last().url == dl(12),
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
    QString holdPath;
    guard->decideAtStart(QStringLiteral("g1"), &holdPath);
    guard->handleDownloadAdded(dl(50), holdPath, false);
    QCoreApplication::processEvents();
    check(fetched.size() == 1 && !guard->promptPending(view.get()), "guard: with Allow remembered, the next download saves without a prompt");

    // Site Controls: Block while a new prompt is up answers it.
    guard->resetSitePermissions(QStringLiteral("files.example.com"));
    check(guard->sitePermission(QStringLiteral("files.example.com")) == QStringLiteral("ask"),
        "guard: Reset Site Permissions puts Automatic Downloads back to Ask");
    fetched.clear();
    view->setUrl(QStringLiteral("https://elsewhere.example.org/"));
    view->setUrl(kPage);
    floodThroughGuard(guard, 5);
    check(guard->promptCount(view.get()) == 5, "guard: a new page asks again");
    guard->setSitePermission(QStringLiteral("files.example.com"), QStringLiteral("block"));
    check(!guard->promptPending(view.get()) && fetched.isEmpty() && guard->sitePermission(QStringLiteral("files.example.com")) == QStringLiteral("block"),
        "guard: choosing Block in Site Controls answers the open prompt (nothing saved)");

    // Navigation away and closing the tab drop what is held.
    guard->setSitePermission(QStringLiteral("files.example.com"), QStringLiteral("ask"));
    view->setUrl(QStringLiteral("https://elsewhere.example.org/"));
    view->setUrl(kPage);
    floodThroughGuard(guard, 3);
    emit view->aboutToNavigate();
    check(!guard->promptPending(view.get()) && fetched.isEmpty(), "guard: navigating away drops the held downloads");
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
        DownloadGuard::ExplicitDownloadScope scope(view2.get());
        check(guard->decideAtStart(QStringLiteral("link.pdf"), &holdPath) == DownloadGuard::StartAnswer::Proceed,
            "guard: a download the user picked from the menu is never held");
    }

    // Private views: the answer applies, but nothing is saved, and it's gone with the session.
    auto priv = std::make_unique<FakeView>();
    priv->setTabId(9);
    priv->setPrivate(true);
    guard->registerView(priv.get());
    priv->setUrl(QStringLiteral("https://private.example.net/"));
    fetched.clear();
    QString p;
    guard->decideAtStart(QStringLiteral("p0"), &p);
    guard->handleDownloadAdded(QStringLiteral("https://private.example.net/0"), p.isEmpty() ? QStringLiteral("/tmp/Downloads/p0") : p, true);
    for (int i = 1; i <= 3; ++i) {
        p.clear();
        guard->decideAtStart(QStringLiteral("p%1").arg(i), &p);
        guard->handleDownloadAdded(QStringLiteral("https://private.example.net/%1").arg(i), p, true);
    }
    QCoreApplication::processEvents();
    fetched.clear(); // the private page's own first download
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

    // Agent tabs: blocked, never prompted, counted for downloads_blocked.
    guard->resetForTesting();
    guard->setClockForTesting([&clock]() { return clock; });
    guard->setFetchHandlerForTesting([&fetched](QString const& url, QString const& name, bool isPrivate) {
        fetched.append({ url, name, isPrivate });
    });
    tabs.agentTabs.insert(11);
    auto agent = std::make_unique<FakeView>();
    agent->setTabId(11);
    guard->registerView(agent.get());
    agent->setUrl(kPage);
    fetched.clear();
    floodThroughGuard(guard, 30);
    check(!guard->promptPending(agent.get()), "guard: an agent tab never shows the prompt");
    check(guard->downloadsBlockedForTab(11) == 30, "guard: the agent tab's 30 extra downloads are blocked and counted");
    check(fetched.isEmpty(), "guard: nothing after the agent tab's first download is saved");

    guard->setSitePrefsStore(nullptr);
    guard->setTabManager(nullptr);
    guard->resetForTesting();
}

}

int main(int argc, char** argv)
{
    qputenv("RAVEL_NO_SESSION", "1");
    qputenv("RAVEL_TEST_SANDBOX", "1");
    QGuiApplication app(argc, argv);

    test_site_keys();
    test_first_download_and_burst();
    test_allow_block_and_remembered();
    test_gesture();
    test_navigation_and_close_cancel();
    test_agent_views();
    test_cap();
    test_attribution();
    test_guard();

    if (g_failures > 0) {
        std::cerr << g_failures << " download gate test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all RAV-57 download gate tests passed\n";
    return 0;
}

#include "test_download_gate.moc"
