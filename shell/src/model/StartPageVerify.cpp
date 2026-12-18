#include "model/StartPageVerify.h"

#include "config/RavelConfig.h"
#include "model/StartPageController.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QJSValue>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThread>
#include <QUrl>

#include <functional>
#include <iostream>

namespace Ravel {

namespace {

struct Checks {
    int failures { 0 };
    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("%1 %2%3").arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), name,
            detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail));
        if (ok) {
            std::cout << line.toStdString() << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << line.toStdString() << "\n" << std::flush;
        }
    }
};

bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        if (pred())
            return true;
        QThread::msleep(5);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
    return pred();
}

void pumpMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

QQuickItem* findItem(QQuickItem* root, QString const& name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findItem(child, name))
            return found;
    }
    return nullptr;
}

QQuickItem* findVisibleItem(QQuickItem* root, QString const& name)
{
    if (!root || !root->isVisible())
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findVisibleItem(child, name))
            return found;
    }
    return nullptr;
}

QString svgFavicon(QString const& bgHex, QString const& letter)
{
    QString const svg = QStringLiteral(
        "<svg xmlns='http://www.w3.org/2000/svg' width='32' height='32' viewBox='0 0 32 32'>"
        "<rect width='32' height='32' rx='8' fill='%1'/>"
        "<text x='16' y='21' font-family='sans-serif' font-size='16' font-weight='700' fill='#ffffff' text-anchor='middle'>%2</text>"
        "</svg>")
        .arg(bgHex, letter);
    return QStringLiteral("data:image/svg+xml;utf8,") + QString::fromUtf8(QUrl::toPercentEncoding(svg));
}

QString dataUrl(QString const& title)
{
    return QStringLiteral("data:text/html;charset=utf-8,") + QString::fromUtf8(QUrl::toPercentEncoding(
        QStringLiteral("<title>%1</title><body style='background:#14171f;color:#dce0ea'><h1>%1</h1></body>").arg(title)));
}

int countLiveWebViews(TabManager const* tabs)
{
    if (!tabs)
        return 0;
    int live = 0;
    for (auto const& t : tabs->tabs()) {
        if (t.webView != nullptr)
            ++live;
    }
    return live;
}

} // namespace

void runStartPageVerify(QQmlApplicationEngine& engine)
{
    Checks c;
    auto* config = RavelConfig::instance();
    if (engine.rootObjects().isEmpty()) {
        c.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("no root object"));
        QCoreApplication::exit(1);
        return;
    }

    auto* rootObj = engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(rootObj);
    auto* tabs = rootObj->findChild<TabManager*>(QStringLiteral("tabManager"));
    if (!window || !tabs || !config) {
        c.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("missing window/tabManager/config"));
        QCoreApplication::exit(1);
        return;
    }

    QQuickItem* content = window->contentItem();
    config->setMotionMode(QStringLiteral("off"));
    config->flushPendingWrites();
    pumpMs(40);

    // ---- 1. Zero-tab startup renders calm QML StartPage with zero WebContent ----
    {
        auto* startPage = findItem(content, QStringLiteral("startPageRoot"));
        auto* reloadBtn = findItem(content, QStringLiteral("reloadButton"));
        auto* urlPill = findItem(content, QStringLiteral("urlPill"));
        bool const ready = pumpUntil([&]() {
            return startPage && startPage->isVisible() && startPage->opacity() > 0.99;
        }, 1000);
        bool const stepOk = ready
            && tabs->rowCount() == 0
            && tabs->activeTabId() == -1
            && tabs->startPageState() == QStringLiteral("resting")
            && countLiveWebViews(tabs) == 0
            && (reloadBtn && !reloadBtn->isEnabled())
            && (urlPill && urlPill->property("startPageActive").toBool());
        c.step(QStringLiteral("1.zero-tab-startup"), stepOk,
            QStringLiteral("count=%1 active=%2 state=%3 liveViews=%4 reloadEnabled=%5 urlStartActive=%6")
                .arg(tabs->rowCount())
                .arg(tabs->activeTabId())
                .arg(tabs->startPageState())
                .arg(countLiveWebViews(tabs))
                .arg(reloadBtn ? reloadBtn->isEnabled() : true)
                .arg(urlPill ? urlPill->property("startPageActive").toBool() : false));
    }

    // ---- 2. Next-tab MRU rule (sleeping pinned/Essential never woken; collapsed folder skipped; MRU awake used; split sibling kept) ----
    {
        int const sleptPin = tabs->createTab(dataUrl(QStringLiteral("Slept Pin")), true);
        tabs->setTabPinned(sleptPin, true);
        int const sleptEss = tabs->createTab(dataUrl(QStringLiteral("Slept Ess")), false);
        tabs->setTabEssential(sleptEss, true);
        QString const folderId = tabs->createGroup(QStringLiteral("FoldedFolder"), false);
        int const awakeInsideFolder = tabs->createTabInGroup(folderId, dataUrl(QStringLiteral("Inside Folder")), false);
        tabs->toggleGroupExpanded(folderId);
        int const todayTab = tabs->createTab(dataUrl(QStringLiteral("Today")), true);
        tabs->unloadTab(sleptPin);
        tabs->unloadTab(sleptEss);
        pumpMs(40);

        tabs->closeTab(todayTab);
        bool const settledResting = pumpUntil([&]() {
            return tabs->activeTabId() == -1 && tabs->startPageState() == QStringLiteral("resting");
        }, 600);
        bool const noWakeOk = settledResting
            && !tabs->tabById(sleptPin)->isLoaded
            && !tabs->tabById(sleptEss)->isLoaded
            && tabs->activeTabId() != awakeInsideFolder;

        // MRU across awake ordinary, pinned, Essential tabs, and Split View sibling
        int const awakeOrdA = tabs->createTab(dataUrl(QStringLiteral("Awake A")), true);
        int const awakePinB = tabs->createTab(dataUrl(QStringLiteral("Awake Pin")), true);
        tabs->setTabPinned(awakePinB, true);
        int const awakeOrdC = tabs->createTab(dataUrl(QStringLiteral("Awake C")), true);
        tabs->activateTab(awakeOrdA);
        tabs->activateTab(awakePinB);
        tabs->activateTab(awakeOrdC);
        tabs->closeTab(awakeOrdC);
        bool const mruPickedPinned = (tabs->activeTabId() == awakePinB);

        int const splitRight = tabs->createSplitWithNewTab(awakeOrdA, dataUrl(QStringLiteral("Split Right")), true);
        tabs->closeTab(splitRight);
        bool const splitKeptSibling = (tabs->activeTabId() == awakeOrdA);

        tabs->activateTab(sleptEss); // explicitly wake Essential, make it MRU before awakeOrdA
        tabs->activateTab(awakeOrdA);
        tabs->closeTab(awakeOrdA);
        bool const mruPickedEssential = (tabs->activeTabId() == sleptEss);

        tabs->closeTab(awakePinB);
        tabs->closeTab(sleptPin);
        tabs->closeTab(sleptEss);
        tabs->closeGroup(folderId);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);

        c.step(QStringLiteral("2.next-tab-mru-rule"), noWakeOk && mruPickedPinned && splitKeptSibling && mruPickedEssential,
            QStringLiteral("noWake=%1 mruPin=%2 split=%3 mruEss=%4")
                .arg(noWakeOk).arg(mruPickedPinned).arg(splitKeptSibling).arg(mruPickedEssential));
    }

    // ---- 3. Draft lifecycle (Ctrl+T twice -> 1 draft row -> Esc cancels -> promote/commit) ----
    {
        int const baseTab = tabs->createTab(dataUrl(QStringLiteral("Base Tab")), true);
        pumpMs(40);
        int const countBeforeDraft = tabs->rowCount();

        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(50);
        auto* draftRow = findItem(content, QStringLiteral("draftTabRow"));
        auto* searchInput = findItem(content, QStringLiteral("startPageSearchInput"));
        bool const draftShown = (tabs->startPageState() == QStringLiteral("draft"))
            && (tabs->rowCount() == countBeforeDraft)
            && draftRow && draftRow->isVisible()
            && searchInput && searchInput->hasActiveFocus()
            && searchInput->property("text").toString().isEmpty();

        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(30);
        bool const idempotentDraft = (tabs->rowCount() == countBeforeDraft)
            && (tabs->startPageState() == QStringLiteral("draft"))
            && searchInput && searchInput->hasActiveFocus();

        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
        bool const cancelledBack = pumpUntil([&]() {
            auto* dr = findItem(content, QStringLiteral("draftTabRow"));
            return tabs->startPageState() == QStringLiteral("none")
                && tabs->activeTabId() == baseTab
                && (!dr || !dr->isVisible() || dr->property("pooled").toBool());
        }, 600);

        tabs->closeTab(baseTab);
        pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("resting"); }, 400);
        tabs->promoteRestingToDraft();
        int const committed = tabs->commitDraft(QStringLiteral("https://example.org"));
        bool const committedOk = (committed > 0)
            && (tabs->activeTabId() == committed)
            && tabs->tabById(committed)->skipStartPage;
        tabs->finishStartPageHandoff();
        bool const handoffSettled = (tabs->startPageState() == QStringLiteral("none"));

        tabs->closeTab(committed);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);

        c.step(QStringLiteral("3.draft-lifecycle"), draftShown && idempotentDraft && cancelledBack && committedOk && handoffSettled,
            QStringLiteral("draftShown=%1 idemp=%2 cancel=%3 commit=%4 settled=%5")
                .arg(draftShown).arg(idempotentDraft).arg(cancelledBack).arg(committedOk).arg(handoffSettled));
    }

    // ---- 4. Settings modes & live Start Page layouts / labels / custom shortcuts / Website / Search Box ----
    {
        int const ess = tabs->createTab(QStringLiteral("https://example.org"), false);
        tabs->setTabEssential(ess, true);
        int const tmpClosed = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(tmpClosed, QStringLiteral("https://recent-layout.example/"));
        tabs->setTabPresentationForTesting(tmpClosed, QStringLiteral("Recently Closed Item"), QString());
        tabs->closeTab(tmpClosed);
        pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("resting"); }, 400);

        auto* shortcutsRow = findItem(content, QStringLiteral("startPageShortcutsRow"));
        auto* recentBox = findItem(content, QStringLiteral("startPageRecentClosed"));

        config->setStartPageLayout(QStringLiteral("search-only"));
        pumpMs(30);
        bool const layoutSearchOnly = shortcutsRow && !shortcutsRow->isVisible() && recentBox && !recentBox->isVisible();

        config->setStartPageLayout(QStringLiteral("search-and-shortcuts"));
        pumpMs(30);
        bool const layoutSearchShortcuts = shortcutsRow && shortcutsRow->isVisible() && recentBox && !recentBox->isVisible();

        config->setStartPageLayout(QStringLiteral("full"));
        pumpMs(30);
        bool const layoutFull = shortcutsRow && shortcutsRow->isVisible() && recentBox && recentBox->isVisible();

        config->setStartPageShortcutLabels(true);
        pumpMs(30);
        bool const labelsOn = (shortcutsRow && shortcutsRow->height() >= 70.0);
        config->setStartPageShortcutLabels(false);
        pumpMs(30);
        bool const labelsOff = (shortcutsRow && shortcutsRow->height() <= 52.0);

        QString const ws2 = tabs->createWorkspace(QStringLiteral("Secondary"));
        tabs->addStartPageShortcut(QStringLiteral("kagi.com"), QStringLiteral("Kagi"));
        config->setStartPageShortcuts(QStringLiteral("custom"));
        pumpMs(30);
        auto* addBtn = findItem(content, QStringLiteral("startPageAddShortcutBtn"));
        bool const customOk = addBtn && addBtn->isVisible()
            && tabs->startPageShortcutsForWorkspace().size() == 1
            && tabs->startPageShortcutsForWorkspace(ws2).isEmpty();
        config->setStartPageShortcuts(QStringLiteral("both"));
        pumpMs(30);
        bool const bothOk = (shortcutsRow && shortcutsRow->property("tileSlotCount").toInt() == 3); // 1 ess + 1 custom + '+'
        tabs->removeStartPageShortcut(QStringLiteral("https://kagi.com"));
        tabs->deleteWorkspace(ws2);

        // Website mode
        config->setNewTabPage(QStringLiteral("website"));
        config->setNewTabUrl(QStringLiteral("kagi.com"));
        tabs->clearClosedTabsForTesting();
        int const tReal = tabs->createTab(dataUrl(QStringLiteral("Before Website")), true);
        tabs->beginDraft();
        int const draftWeb = tabs->activeTabId();
        bool const websiteDraftOk = draftWeb > 0 && tabs->tabById(draftWeb)->isDraftTab
            && tabs->tabById(draftWeb)->url.startsWith(QStringLiteral("https://kagi.com"));
        tabs->cancelDraft();
        bool const websiteCancelOk = (tabs->activeTabId() == tReal) && (tabs->closedTabCount() == 0);
        tabs->closeTab(tReal);
        int const closeOpensWebsite = tabs->activeTabId();
        bool const closeOpenedWebOk = closeOpensWebsite > 0 && tabs->tabById(closeOpensWebsite)->isDraftTab;
        tabs->closeTab(closeOpensWebsite);
        bool const closeWebsiteDraftResting = (tabs->activeTabId() == -1 && tabs->startPageState() == QStringLiteral("resting"));

        // Search Box mode
        config->setNewTabPage(QStringLiteral("search-box"));
        config->setNewTabUrl(QString());
        pumpMs(30);
        QObject* palette = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        bool const searchBoxOpened = pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool()
                && palette->property("mode").toString() == QStringLiteral("address");
        }, 400);
        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
        bool const searchBoxEscaped = pumpUntil([&]() {
            auto* hint = findItem(content, QStringLiteral("startPageSearchBoxHint"));
            return palette && !palette->property("isOpen").toBool() && hint && hint->isVisible();
        }, 400);
        int const tSearchClose = tabs->createTab(dataUrl(QStringLiteral("CloseForSearchBox")), true);
        tabs->closeTab(tSearchClose);
        bool const closeOpenedSearchBox = pumpUntil([&]() {
            return palette && palette->property("isOpen").toBool()
                && palette->property("mode").toString() == QStringLiteral("address");
        }, 400);
        QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
        pumpUntil([&]() { return palette && !palette->property("isOpen").toBool(); }, 400);

        config->setNewTabPage(QStringLiteral("start-page"));
        config->setStartPageLayout(QStringLiteral("full"));
        config->setStartPageShortcutLabels(false);
        config->setStartPageShortcuts(QStringLiteral("essentials"));
        tabs->closeTab(ess);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);

        bool const ok4 = layoutSearchOnly && layoutSearchShortcuts && layoutFull
            && labelsOn && labelsOff && customOk && bothOk
            && websiteDraftOk && websiteCancelOk && closeOpenedWebOk && closeWebsiteDraftResting
            && searchBoxOpened && searchBoxEscaped && closeOpenedSearchBox;
        c.step(QStringLiteral("4.settings-modes-and-layouts"), ok4,
            QStringLiteral("layouts=%1/%2/%3 labels=%4/%5 custom=%6/%7 web=%8/%9/%10/%11 searchBox=%12/%13/%14")
                .arg(layoutSearchOnly).arg(layoutSearchShortcuts).arg(layoutFull)
                .arg(labelsOn).arg(labelsOff).arg(customOk).arg(bothOk)
                .arg(websiteDraftOk).arg(websiteCancelOk).arg(closeOpenedWebOk).arg(closeWebsiteDraftResting)
                .arg(searchBoxOpened).arg(searchBoxEscaped).arg(closeOpenedSearchBox));
    }

    // ---- 5. Edge cases (Peek, Automation, Private, Ctrl+Shift+T, Multi-Window, Zero-Chrome, Split Draft) ----
    {
        // Peek window empty uses compact StartPage without spawning WebContent, and reopening
        // Peek with no URL while a page is already loaded preserves that page.
        int const mainLiveBefore = countLiveWebViews(tabs);
        QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
        QObject* peekWin = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
        auto* peekWinQuick = qobject_cast<QQuickWindow*>(peekWin);
        bool const peekEmptyOk = pumpUntil([&]() {
            if (!peekWinQuick || !peekWinQuick->isVisible())
                return false;
            auto* pStart = findItem(peekWinQuick->contentItem(), QStringLiteral("peekStartPage"));
            return pStart && pStart->isVisible() && pStart->property("compact").toBool();
        }, 600) && (countLiveWebViews(tabs) == mainLiveBefore);
        QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, dataUrl(QStringLiteral("Peek Loaded"))), Q_ARG(QVariant, false));
        bool const peekLoadedPage = pumpUntil([&]() {
            if (!peekWinQuick)
                return false;
            auto* pView = findItem(peekWinQuick->contentItem(), QStringLiteral("peekWebView"));
            auto* pStart = findItem(peekWinQuick->contentItem(), QStringLiteral("peekStartPage"));
            return pView && (!pStart || !pStart->isVisible());
        }, 1200);
        QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
        pumpMs(40);
        auto* peekViewAfterReopen = peekWinQuick ? findItem(peekWinQuick->contentItem(), QStringLiteral("peekWebView")) : nullptr;
        auto* peekStartAfterReopen = peekWinQuick ? findItem(peekWinQuick->contentItem(), QStringLiteral("peekStartPage")) : nullptr;
        bool const peekPreserveOk = peekLoadedPage
            && peekViewAfterReopen != nullptr
            && (!peekStartAfterReopen || !peekStartAfterReopen->isVisible());
        bool const peekOk = peekEmptyOk && peekPreserveOk;
        QMetaObject::invokeMethod(rootObj, "dismissPeekWindow");
        pumpMs(40);

        // Palette "action:new-tab" triggers Draft Start Page without creating a blank real tab.
        int const countBeforePal = tabs->rowCount();
        QVariantMap const palNewRes = PaletteProvider::instance()->execute(QStringLiteral("action:new-tab"));
        bool const paletteNewTabOk = palNewRes.value(QStringLiteral("ok")).toBool()
            && pumpUntil([&]() { return tabs->startPageState() == QStringLiteral("draft"); }, 400)
            && tabs->rowCount() == countBeforePal;
        tabs->cancelDraft();
        pumpMs(30);

        // Ctrl+K -> "New Tab" in "Just the search box" mode reopens the palette in address mode
        // without executeIndex's closePalette() immediately cancelling the draft.
        QObject* palette = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
        auto runPaletteSearchBoxNewTab = [&](QString const& motionMode) -> bool {
            if (!palette)
                return false;
            config->setNewTabPage(QStringLiteral("search-box"));
            config->setMotionMode(motionMode);
            pumpMs(30);
            int const rowsBefore = tabs->rowCount();
            QMetaObject::invokeMethod(rootObj, "openCommandPalette");
            if (!pumpUntil([&]() {
                    return palette->property("isOpen").toBool()
                        && palette->property("mode").toString() == QStringLiteral("command");
                },
                    400)) {
                return false;
            }
            QMetaObject::invokeMethod(palette, "setQueryText", Q_ARG(QVariant, QStringLiteral("New Tab")));
            pumpMs(20);
            QVariantList const results = palette->property("results").toList();
            int newTabIdx = -1;
            for (int i = 0; i < results.size(); ++i) {
                if (results.at(i).toMap().value(QStringLiteral("id")).toString() == QStringLiteral("action:new-tab")) {
                    newTabIdx = i;
                    break;
                }
            }
            if (newTabIdx < 0)
                return false;
            QVariant execRet;
            QMetaObject::invokeMethod(palette, "executeIndex", Q_RETURN_ARG(QVariant, execRet), Q_ARG(QVariant, newTabIdx));
            if (!execRet.toBool())
                return false;
            if (!pumpUntil([&]() {
                    return palette->property("isOpen").toBool()
                        && palette->property("visible").toBool()
                        && palette->property("mode").toString() == QStringLiteral("address")
                        && tabs->startPageState() == QStringLiteral("draft");
                },
                    500)) {
                return false;
            }
            pumpMs(220);
            bool const stayedOpen = palette->property("isOpen").toBool()
                && palette->property("visible").toBool()
                && palette->property("mode").toString() == QStringLiteral("address")
                && tabs->startPageState() == QStringLiteral("draft")
                && tabs->rowCount() == rowsBefore;
            QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
            bool const closedClean = pumpUntil([&]() {
                return !palette->property("isOpen").toBool()
                    && !palette->property("visible").toBool()
                    && tabs->startPageState() != QStringLiteral("draft");
            },
                600);
            return stayedOpen && closedClean;
        };
        bool const paletteSearchBoxOk = runPaletteSearchBoxNewTab(QStringLiteral("off"))
            && runPaletteSearchBoxNewTab(QStringLiteral("full"));
        config->setMotionMode(QStringLiteral("off"));
        config->setNewTabPage(QStringLiteral("start-page"));
        pumpMs(30);

        // Automation Space: agent close stays quietResting without opening Search Box modal
        QString const autoWs = tabs->ensureAutomationSpace();
        int const pinAuto = tabs->createTabInWorkspace(autoWs, dataUrl(QStringLiteral("Auto Pin")), true);
        tabs->setTabPinned(pinAuto, true);
        tabs->unloadTab(pinAuto);
        config->setNewTabPage(QStringLiteral("search-box"));
        tabs->switchWorkspace(autoWs);
        int const agTab = tabs->createAgentTab(autoWs, dataUrl(QStringLiteral("Agent Live")));
        tabs->activateTab(agTab);
        bool const autoOk = tabs->closeTabFromAgent(agTab)
            && tabs->activeTabId() == -1
            && tabs->quietResting()
            && !tabs->tabById(pinAuto)->isLoaded
            && !(palette && palette->property("isOpen").toBool());
        tabs->closeTab(pinAuto);
        config->setNewTabPage(QStringLiteral("start-page"));
        tabs->switchWorkspace(QStringLiteral("default"));

        // Private Space hides Essentials / Recently Closed and labels "Private"
        QString const privWs = tabs->createWorkspace(QStringLiteral("Anon"));
        config->setSpaceLoginsMode(privWs, QStringLiteral("sandboxed"));
        int const privClose = tabs->createTabInWorkspace(privWs, dataUrl(QStringLiteral("Secret")), true);
        tabs->closeTab(privClose);
        tabs->switchWorkspace(privWs);
        pumpMs(40);
        auto* spRoot = findItem(content, QStringLiteral("startPageRoot"));
        auto* recBox = findItem(content, QStringLiteral("startPageRecentClosed"));
        bool const privateOk = spRoot && spRoot->property("isPrivate").toBool()
            && (!recBox || !recBox->isVisible());
        tabs->switchWorkspace(QStringLiteral("default"));
        tabs->deleteWorkspace(privWs);

        // Ctrl+Shift+T & clicking specific Recently Closed row
        tabs->clearClosedTabsForTesting();
        int const rc1 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(rc1, QStringLiteral("https://first-closed.example/"));
        int const rc2 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(rc2, QStringLiteral("https://second-closed.example/"));
        tabs->closeTab(rc1);
        tabs->closeTab(rc2);
        QVariantList const recent = tabs->closedTabsForWorkspace(QStringLiteral("default"), 4);
        int const olderIdx = recent.size() >= 2 ? recent.at(1).toMap().value(QStringLiteral("index")).toInt() : -1;
        int const reopenedOlder = tabs->reopenClosedTabAt(olderIdx);
        bool const reopenClickOk = (reopenedOlder > 0 && tabs->activeTabId() == reopenedOlder);
        tabs->closeTab(reopenedOlder);
        tabs->beginDraft();
        int const reopenedNewest = tabs->reopenLastClosedTab();
        bool const handoffStarted = (reopenedNewest > 0 && tabs->activeTabId() == reopenedNewest
            && (tabs->startPageState() == QStringLiteral("handoff") || tabs->startPageState() == QStringLiteral("none")));
        bool const ctrlShiftTOk = handoffStarted && pumpUntil([&]() {
            return tabs->startPageState() == QStringLiteral("none");
        }, 2200);
        tabs->closeTab(reopenedNewest);
        tabs->clearClosedTabsForTesting();

        // Multi-window controller isolation
        int const tW1 = tabs->createTab(dataUrl(QStringLiteral("Win1")), true);
        int const tW2 = tabs->createTab(dataUrl(QStringLiteral("Win2")), false);
        StartPageController win2;
        win2.setWindowKey(QStringLiteral("verify-win2"));
        win2.setIsPrimaryWindow(false);
        win2.setTabManager(tabs);
        win2.setWindowActiveTabId(tW2);
        bool const multiWinOk = win2.closeWindowActiveTab(QStringLiteral("default"))
            && win2.windowActiveTabId() == -1
            && win2.startPageState() == QStringLiteral("resting")
            && tabs->activeTabId() == tW1;
        tabs->closeTab(tW1);
        tabs->clearClosedTabsForTesting();

        // Zero-Chrome Ctrl+T shows StartPage draft without opening zeroChromeCommandBar
        config->setChromeMode(QStringLiteral("none"));
        pumpMs(40);
        auto* zeroBar = findItem(content, QStringLiteral("zeroChromeCommandBar"));
        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(40);
        bool const zeroChromeOk = (tabs->startPageState() == QStringLiteral("draft"))
            && spRoot && spRoot->isVisible()
            && !(zeroBar && zeroBar->property("open").toBool());
        tabs->cancelDraft();
        config->setChromeMode(QStringLiteral("sidebar"));
        pumpMs(40);

        // Split-pane draft opens compact StartPage in right pane only, 0 WebContent until committed
        int const hostTab = tabs->createTab(dataUrl(QStringLiteral("Host Left")), true);
        int const splitDraft = tabs->createSplitWithNewTab(hostTab);
        bool const splitDraftOk = pumpUntil([&]() {
            auto* paneStart = findItem(content, QStringLiteral("splitDraftStartPage_%1").arg(splitDraft));
            return paneStart && paneStart->isVisible() && paneStart->property("compact").toBool();
        }, 600) && (tabs->webViewForTab(splitDraft) == nullptr);
        tabs->closeTab(splitDraft);
        tabs->closeTab(hostTab);
        tabs->clearClosedTabsForTesting();

        bool const ok5 = peekOk && paletteNewTabOk && paletteSearchBoxOk && autoOk && privateOk && reopenClickOk && ctrlShiftTOk
            && multiWinOk && zeroChromeOk && splitDraftOk;
        c.step(QStringLiteral("5.edge-cases"), ok5,
            QStringLiteral("peek=%1 palNew=%2 palSearchBox=%3 auto=%4 priv=%5 reopenAt=%6 ctrlShiftT=%7 multi=%8 zeroChrome=%9 splitDraft=%10")
                .arg(peekOk).arg(paletteNewTabOk).arg(paletteSearchBoxOk).arg(autoOk).arg(privateOk).arg(reopenClickOk).arg(ctrlShiftTOk)
                .arg(multiWinOk).arg(zeroChromeOk).arg(splitDraftOk));
    }

    // ---- Optional offscreen screenshots for visual inspection ($RAVEL_START_PAGE_SHOT_DIR) ----
    QString const shotDir = qEnvironmentVariable("RAVEL_START_PAGE_SHOT_DIR").trimmed();
    if (!shotDir.isEmpty()) {
        QDir().mkpath(shotDir);
        QString const prevWindowControls = config->windowControls();
        window->resize(1280, 800);
        config->setWindowControls(QStringLiteral("none"));
        config->setChromeMode(QStringLiteral("sidebar"));
        config->setThemeMode(QStringLiteral("dark"));
        config->setMotionMode(QStringLiteral("off"));
        config->setNewTabPage(QStringLiteral("start-page"));
        config->setStartPageShortcuts(QStringLiteral("essentials"));
        pumpMs(80);

        struct ShotEntry {
            QString url;
            QString title;
            QString color;
            QString letter;
        };
        QVector<int> essIds;
        for (ShotEntry const& e : {
                 ShotEntry { QStringLiteral("https://mail.proton.me/"), QStringLiteral("Proton Mail"), QStringLiteral("#6D4AFF"), QStringLiteral("M") },
                 ShotEntry { QStringLiteral("https://calendar.google.com/"), QStringLiteral("Calendar"), QStringLiteral("#4285F4"), QStringLiteral("C") },
                 ShotEntry { QStringLiteral("https://kagi.com/"), QStringLiteral("Kagi Search"), QStringLiteral("#FFB319"), QStringLiteral("K") },
                 ShotEntry { QStringLiteral("https://github.com/"), QStringLiteral("GitHub"), QStringLiteral("#2B3137"), QStringLiteral("G") },
                 ShotEntry { QStringLiteral("https://news.ycombinator.com/"), QStringLiteral("Hacker News"), QStringLiteral("#FF6600"), QStringLiteral("Y") },
                 ShotEntry { QStringLiteral("https://search.nixos.org/"), QStringLiteral("NixOS Search"), QStringLiteral("#5277C3"), QStringLiteral("N") },
             }) {
            int const id = tabs->createTab(QStringLiteral("about:blank"), false, -1, true);
            tabs->setTabUrlForTesting(id, e.url);
            tabs->setTabPresentationForTesting(id, e.title, svgFavicon(e.color, e.letter));
            tabs->setTabEssential(id, true);
            tabs->unloadTab(id);
            essIds.append(id);
        }

        // Seed 2 sidebar tabs (one Pinned sleeping, one Today awake) + 3 realistic Recently Closed items
        int const pinRowId = tabs->createTab(QStringLiteral("about:blank"), false, -1, true);
        tabs->setTabUrlForTesting(pinRowId, QStringLiteral("https://wiki.archlinux.org/"));
        tabs->setTabPresentationForTesting(pinRowId, QStringLiteral("ArchWiki"), svgFavicon(QStringLiteral("#1793D1"), QStringLiteral("A")));
        tabs->setTabPinned(pinRowId, true);
        tabs->unloadTab(pinRowId);

        int const r1 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(r1, QStringLiteral("https://nixos.org/manual/"));
        tabs->setTabPresentationForTesting(r1, QStringLiteral("NixOS Manual \u00B7 Flakes"), svgFavicon(QStringLiteral("#5277C3"), QStringLiteral("N")));
        tabs->closeTab(r1);
        int const r2 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(r2, QStringLiteral("https://ladybird.org/"));
        tabs->setTabPresentationForTesting(r2, QStringLiteral("Ladybird Browser"), svgFavicon(QStringLiteral("#4E9A06"), QStringLiteral("L")));
        tabs->closeTab(r2);
        int const r3 = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        tabs->setTabUrlForTesting(r3, QStringLiteral("https://docs.rs/"));
        tabs->setTabPresentationForTesting(r3, QStringLiteral("Docs.rs \u00B7 Rust Crates"), svgFavicon(QStringLiteral("#D86327"), QStringLiteral("R")));
        tabs->closeTab(r3);

        auto grabShot = [&](QString const& filename) {
            window->requestUpdate();
            pumpMs(90);
            QImage const img = window->grabWindow();
            bool const saved = !img.isNull() && img.save(QDir(shotDir).filePath(filename));
            std::cout << "screenshot: " << filename.toStdString() << " -> " << (saved ? "saved" : "failed") << "\n";
        };

        // 1. close-last-tab.png (resting Start Page, full layout, labels off)
        config->setStartPageLayout(QStringLiteral("full"));
        config->setStartPageShortcutLabels(false);
        pumpMs(40);
        grabShot(QStringLiteral("close-last-tab.png"));

        // 2. layout-full.png (same clean full layout)
        grabShot(QStringLiteral("layout-full.png"));

        // 3. layout-search-and-shortcuts.png
        config->setStartPageLayout(QStringLiteral("search-and-shortcuts"));
        pumpMs(40);
        grabShot(QStringLiteral("layout-search-and-shortcuts.png"));

        // 4. labels-off.png
        config->setStartPageShortcutLabels(false);
        pumpMs(40);
        grabShot(QStringLiteral("labels-off.png"));

        // 5. labels-on.png
        config->setStartPageShortcutLabels(true);
        pumpMs(40);
        grabShot(QStringLiteral("labels-on.png"));

        // 6. layout-search-only.png
        config->setStartPageLayout(QStringLiteral("search-only"));
        config->setStartPageShortcutLabels(false);
        pumpMs(40);
        grabShot(QStringLiteral("layout-search-only.png"));

        // 7. new-tab-draft.png (faint DraftTabRow in sidebar + focused Start Page search)
        config->setStartPageLayout(QStringLiteral("full"));
        int const todayActive = tabs->createTab(dataUrl(QStringLiteral("The Linux Kernel Archives")), true, -1, true);
        pumpMs(100);
        tabs->setTabUrlForTesting(todayActive, QStringLiteral("https://kernel.org/"));
        tabs->setTabPresentationForTesting(todayActive, QStringLiteral("The Linux Kernel Archives"), svgFavicon(QStringLiteral("#2E7D32"), QStringLiteral("L")));
        pumpMs(40);
        QMetaObject::invokeMethod(rootObj, "openNewTabAndFocusUrl");
        pumpMs(60);
        grabShot(QStringLiteral("new-tab-draft.png"));
        tabs->cancelDraft();

        // 8. settings-start-page.png (Settings -> Tabs -> Start page group with "A website" and (i) popover open)
        config->setNewTabPage(QStringLiteral("website"));
        config->setNewTabUrl(QStringLiteral("https://kagi.com"));
        config->flushPendingWrites();
        tabs->openSettings(QStringLiteral("tabs#tabs_new_tab_page"));
        pumpUntil([&]() {
            return tabs->activeInternalPage() == QStringLiteral("settings")
                && findItem(content, QStringLiteral("settingsRow_tabs_new_tab_page")) != nullptr;
        }, 1200);
        pumpMs(140);
        if (auto* infoBtn = findVisibleItem(content, QStringLiteral("settingsInfoButton_tabs_new_tab_page"))) {
            QMetaObject::invokeMethod(infoBtn, "openPinned");
            pumpUntil([&]() { return infoBtn->property("tipOpen").toBool(); }, 400);
            pumpMs(80);
        }
        grabShot(QStringLiteral("settings-start-page.png"));
        if (auto* infoBtn = findVisibleItem(content, QStringLiteral("settingsInfoButton_tabs_new_tab_page")))
            QMetaObject::invokeMethod(infoBtn, "closeTip");

        config->setWindowControls(prevWindowControls);
        config->setNewTabPage(QStringLiteral("start-page"));
        config->setNewTabUrl(QString());
        tabs->closeTab(todayActive);
        tabs->closeTab(pinRowId);
        for (int eid : essIds)
            tabs->closeTab(eid);
        tabs->clearClosedTabsForTesting();
        pumpMs(40);
    }

    if (c.failures == 0)
        std::cout << "ravel-shell: verify-start-page OK (all checks passed)\n" << std::flush;
    else
        std::cerr << "ravel-shell: verify-start-page FAILED (" << c.failures << " check(s))\n" << std::flush;
    QCoreApplication::exit(c.failures == 0 ? 0 : 1);
}

} // namespace Ravel
