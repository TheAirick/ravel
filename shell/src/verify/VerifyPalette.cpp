#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/ErrorPage.h"
#include "engine/RavelWebViewItem.h"
#include "model/HistoryStore.h"
#include "model/TabManager.h"
#include "palette/PaletteProvider.h"
#include "palette/PaletteServer.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"

#include <QAccessible>
#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QHoverEvent>
#include <QImage>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QList>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QPainter>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVariant>
#include <QVariantList>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <ratio>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <vector>

namespace Ravel {

namespace {

QQuickItem* findShown(QQuickItem* from, QString const& name)
{
    if (!from || !from->isVisible())
        return nullptr;
    if (from->objectName() == name)
        return from;
    for (QQuickItem* child : from->childItems()) {
        if (auto* found = findShown(child, name))
            return found;
    }
    return nullptr;
}

// RAV-223: a typed address goes to that site from the palette, the address box, the start page, the
// address bar and Mini Ravel. Sites are *.ravel.test names, which exist nowhere. With `shotDir`, saves
// a picture of the new rows in each place, in light and dark.
QStringList checkTypedAddresses(QObject* root, TabManager* tabs, QObject* palette, PaletteProvider* provider,
    RavelConfig* config, QString const& shotDir)
{
    QStringList fails;
    auto expect = [&](bool ok, QString const& what) {
        if (!ok)
            fails << what;
    };
    auto pump = [](int ms) {
        QElapsedTimer t;
        t.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(4);
        } while (t.elapsed() < ms);
    };
    auto until = [&](auto&& pred) {
        QElapsedTimer t;
        t.start();
        while (!pred() && t.elapsed() < 3000)
            pump(10);
        return pred();
    };
    auto press = [](QObject* to, Qt::Key key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QKeyEvent down(QEvent::KeyPress, key, mods);
        QKeyEvent up(QEvent::KeyRelease, key, mods);
        QCoreApplication::sendEvent(to, &down);
        QCoreApplication::sendEvent(to, &up);
    };
    auto* window = qobject_cast<QQuickWindow*>(root);
    auto* input = palette->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
    auto* list = palette->findChild<QQuickItem*>(QStringLiteral("commandPaletteList"));
    if (!window || !input || !list)
        return { QStringLiteral("missing window, palette input or list") };

    auto rows = [](QObject* from, char const* property) { return from->property(property).toList(); };
    auto field = [](QVariantList const& all, int i, char const* name) {
        return i < all.size() ? all.at(i).toMap().value(QLatin1StringView(name)).toString() : QString();
    };
    auto activeUrl = [&]() {
        auto const* tab = tabs->tabById(tabs->activeTabId());
        QString url = tab ? tab->url : QString();
        if (url.count(QLatin1Char('/')) == 3 && url.endsWith(QLatin1Char('/')))
            url.chop(1); // a page that tried to load has its address written out
        return url;
    };
    auto type = [&](QString const& text) {
        QMetaObject::invokeMethod(palette, "setQueryText", Q_ARG(QVariant, text));
        pump(260);
    };
    // So the next place doesn't find the shop open and offer to switch to it.
    int const base = tabs->createTab(QStringLiteral("https://base.ravel.test/"), true, -1, true);
    auto closeShop = [&]() {
        if (activeUrl() == QStringLiteral("https://shop.ravel.test"))
            tabs->closeTab(tabs->activeTabId());
        tabs->activateTab(base);
        pump(60);
    };
    // The highlight sits on the row Enter opens.
    auto highlightOnSelected = [&]() {
        QQuickItem* row = nullptr;
        QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row),
            Q_ARG(int, palette->property("selectedIndex").toInt()));
        auto* highlight = list->property("highlightItem").value<QQuickItem*>();
        return row && highlight && highlight->isVisible()
            && std::abs(row->mapToScene(QPointF()).y() - highlight->mapToScene(QPointF()).y()) < 0.5;
    };
    auto closePalette = [&]() {
        QMetaObject::invokeMethod(palette, "closePalette");
        until([&]() { return !palette->property("visible").toBool(); });
    };
    auto openPalette = [&]() {
        closePalette();
        QMetaObject::invokeMethod(root, "openCommandPalette");
        until([&]() { return input->hasActiveFocus(); });
        pump(60);
    };
    auto saveShots = [&](QString const& name, QQuickItem* top, QQuickItem* bottom) {
        if (shotDir.isEmpty() || !top || !bottom)
            return;
        QString const before = config->themeMode();
        for (QString const& mode : { QStringLiteral("dark"), QStringLiteral("light") }) {
            config->setThemeMode(mode);
            pump(400);
            QImage const full = window->grabWindow();
            qreal const scale = qreal(full.width()) / window->width();
            QRectF area = top->mapRectToScene(top->boundingRect()).united(bottom->mapRectToScene(bottom->boundingRect()));
            area.adjust(-28, -28, 28, 28);
            QRect const crop = QRectF(area.topLeft() * scale, area.size() * scale).toRect().intersected(full.rect());
            full.copy(crop).save(QDir(shotDir).filePath(QStringLiteral("typed-%1-%2.png").arg(name, mode)));
        }
        config->setThemeMode(before);
        pump(200);
    };

    QString const engineBefore = config->searchEngine();
    QString const customBefore = config->searchCustomUrl();
    config->setSearchEngine(QStringLiteral("custom"));
    config->setSearchCustomUrl(QStringLiteral("https://find.ravel.test/?q=%s"));
    config->flushPendingWrites();

    QString const signIn = QStringLiteral(
        "https://login.ravel.test/account/challenge/password?.lang=en-US&src=the&next=verge&done=shop.ravel.test&z=shop.ravel.test");
    auto* history = HistoryStore::instance();
    history->recordVisit(QStringLiteral("https://shop.ravel.test/deals"), QStringLiteral("Deals of the week"));
    history->recordVisit(QStringLiteral("https://www.shop.ravel.test/"), QStringLiteral("The Shop"));
    history->recordVisit(signIn, signIn);
    int const openTab = tabs->createTab(QStringLiteral("https://open.ravel.test/page"), false, -1, true);
    auto card = [&]() { return palette->findChild<QQuickItem*>(QStringLiteral("commandPaletteCard")); };

    // A History row for the shop's front page, in any spelling of its address.
    auto isShopHistory = [&](QVariantList const& all, int i) {
        for (QString const& url : { QStringLiteral("https://www.shop.ravel.test/"), QStringLiteral("https://shop.ravel.test/"),
                 QStringLiteral("https://shop.ravel.test") }) {
            QString const id = field(all, i, "id");
            if (id == QStringLiteral("history:") + url || id == QStringLiteral("history:") + HistoryStore::stableIdForUrl(url))
                return true;
        }
        return false;
    };

    // Palette: Go to is highlighted and Enter goes there in a tab of its own.
    openPalette();
    type(QStringLiteral("shop.ravel.test"));
    QVariantList got = rows(palette, "results");
    expect(field(got, 0, "title") == QStringLiteral("Go to shop.ravel.test") && field(got, 1, "id") == QStringLiteral("search:web"),
        QStringLiteral("palette-rows[%1 | %2]").arg(field(got, 0, "title"), field(got, 1, "title")));
    expect(isShopHistory(got, 2), QStringLiteral("palette-exact-history[%1]").arg(field(got, 2, "id")));
    bool scattered = false;
    for (int i = 0; i < got.size(); ++i)
        scattered = scattered || field(got, i, "title") == signIn;
    expect(!scattered, QStringLiteral("palette-scattered-match"));
    expect(palette->property("selectedIndex").toInt() == 0 && highlightOnSelected(), QStringLiteral("palette-highlight"));
    saveShots(QStringLiteral("palette"), card(), card());
    int count = tabs->rowCount();
    press(input, Qt::Key_Return);
    pump(60);
    expect(activeUrl() == QStringLiteral("https://shop.ravel.test") && tabs->rowCount() == count + 1,
        QStringLiteral("palette-enter[%1]").arg(activeUrl()));
    auto const* made = tabs->tabById(tabs->activeTabId());
    expect(made && made->id != base && made->workspaceId == tabs->activeWorkspaceId() && !palette->property("isOpen").toBool(),
        QStringLiteral("palette-enter-tab"));
    closeShop();

    // Ctrl+Enter on Go to goes there too, and on the search row below still searches in a new tab.
    openPalette();
    type(QStringLiteral("ctrl.ravel.test/a"));
    press(input, Qt::Key_Return, Qt::ControlModifier);
    pump(60);
    expect(activeUrl() == QStringLiteral("https://ctrl.ravel.test/a"), QStringLiteral("palette-ctrl-enter[%1]").arg(activeUrl()));
    openPalette();
    type(QStringLiteral("down.ravel.test"));
    press(input, Qt::Key_Down);
    pump(200);
    expect(highlightOnSelected(), QStringLiteral("palette-down-highlight"));
    press(input, Qt::Key_Return, Qt::ControlModifier);
    pump(60);
    expect(activeUrl() == QStringLiteral("https://find.ravel.test/?q=down.ravel.test"), QStringLiteral("palette-ctrl-search[%1]").arg(activeUrl()));

    // A tab on that exact address is second, and choosing it opens no other tab.
    openPalette();
    type(QStringLiteral("open.ravel.test/page"));
    got = rows(palette, "results");
    expect(field(got, 0, "title") == QStringLiteral("Go to open.ravel.test/page")
            && field(got, 1, "id") == QStringLiteral("tab:%1").arg(openTab)
            && field(got, 1, "title").startsWith(QStringLiteral("Switch to tab"))
            && field(got, 2, "id") == QStringLiteral("search:web"),
        QStringLiteral("palette-switch-row[%1 | %2]").arg(field(got, 0, "title"), field(got, 1, "title")));
    saveShots(QStringLiteral("palette-open-tab"), card(), card());
    count = tabs->rowCount();
    press(input, Qt::Key_Down);
    press(input, Qt::Key_Return);
    pump(60);
    expect(tabs->activeTabId() == openTab && tabs->rowCount() == count, QStringLiteral("palette-switch-enter"));

    // Unclear text searches first and offers Go to second.
    openPalette();
    type(QStringLiteral("ravel223.txt"));
    got = rows(palette, "results");
    expect(field(got, 0, "id") == QStringLiteral("search:web") && field(got, 1, "title") == QStringLiteral("Go to ravel223.txt"),
        QStringLiteral("palette-unclear[%1 | %2]").arg(field(got, 0, "title"), field(got, 1, "title")));
    saveShots(QStringLiteral("palette-unclear"), card(), card());

    // RAV-244: in a narrow window, wide letters don't push the end of the site's name out of the row.
    QSize const sizeBefore = window->size();
    window->resize(420, sizeBefore.height());
    for (QString const& typed : { QStringLiteral("mmmmmmmmmm.mmmmmmmmmmmm.mmmmmmm.evil.com/account"),
             QStringLiteral("https://paypal.com.\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5\u5DE5.evil.com/") }) {
        openPalette();
        type(typed);
        QQuickItem* row = nullptr;
        QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, 0));
        for (char const* name : { "paletteRowTitle", "paletteRowSubtitleBase" }) {
            auto* text = findShown(row, QString::fromLatin1(name));
            QString const shown = text ? text->property("text").toString() : QString();
            bool const plain = QLatin1StringView(name) == QLatin1StringView("paletteRowSubtitleBase");
            if (plain && !shown.contains(QStringLiteral("evil")) && typed.startsWith(QStringLiteral("mmm")))
                continue; // only a name in another alphabet has its plain spelling there
            // What follows the site may be cut off at the row's end; the site may not.
            qsizetype const siteEnd = shown.indexOf(QStringLiteral(".evil.com")) + QStringLiteral(".evil.com").size();
            expect(shown.contains(QStringLiteral(".evil.com")) && text
                    && QFontMetricsF(text->property("font").value<QFont>()).horizontalAdvance(shown.left(siteEnd)) <= text->width() + 0.5,
                QStringLiteral("narrow-row-%1[%2]").arg(QString::fromLatin1(name), shown));
        }
        saveShots(QStringLiteral("palette-narrow-%1").arg(typed.at(0)), card(), card());
    }
    closePalette();
    window->resize(sizeBefore);
    pump(200);

    // Rows that arrive late move the highlight along with the row it was on; Enter opens that row.
    tabs->activateTab(base);
    QList<int> lateTabs;
    for (int i = 0; i < 3; ++i)
        lateTabs << tabs->createTab(QStringLiteral("https://late%1.ravel.test/").arg(i), false, -1, true);
    openPalette();
    type(QStringLiteral("late"));
    press(input, Qt::Key_Down);
    press(input, Qt::Key_Down);
    pump(200);
    QString const chosen = field(rows(palette, "results"), 2, "id");
    lateTabs << tabs->createTab(QStringLiteral("https://late.ravel.test/"), false, -1, true);
    emit provider->stateChanged();
    pump(260);
    got = rows(palette, "results");
    expect(field(got, 0, "id") == QStringLiteral("tab:%1").arg(lateTabs.last()), QStringLiteral("late-row-missing[%1]").arg(field(got, 0, "title")));
    expect(field(got, palette->property("selectedIndex").toInt(), "id") == chosen && highlightOnSelected(),
        QStringLiteral("late-row-selection[%1 != %2]").arg(field(got, palette->property("selectedIndex").toInt(), "id"), chosen));
    press(input, Qt::Key_Return);
    pump(60);
    expect(chosen == QStringLiteral("tab:%1").arg(tabs->activeTabId()), QStringLiteral("late-row-enter"));
    // With nothing chosen, a late refresh leaves Go to first and highlighted.
    openPalette();
    type(QStringLiteral("late1.ravel.test"));
    lateTabs << tabs->createTab(QStringLiteral("https://late1.ravel.test/x"), false, -1, true);
    emit provider->stateChanged();
    pump(260);
    expect(palette->property("selectedIndex").toInt() == 0 && highlightOnSelected()
            && field(rows(palette, "results"), 0, "kind") == QStringLiteral("navigate"),
        QStringLiteral("late-row-goto"));
    closePalette();

    // Address box and start page: the same first rows, one shared list builder.
    auto checkSuggestions = [&](QString const& place, QVariantList const& address, QVariantList const& unclear) {
        expect(field(address, 0, "title") == QStringLiteral("Go to shop.ravel.test")
                && field(address, 1, "kind") == QStringLiteral("search")
                && isShopHistory(address, 2),
            QStringLiteral("%1-rows[%2 | %3 | %4]").arg(place, field(address, 0, "title"), field(address, 1, "kind"), field(address, 2, "id")));
        for (int i = 0; i < address.size(); ++i)
            expect(field(address, i, "title") != signIn, place + QStringLiteral("-scattered-match"));
        expect(field(unclear, 0, "kind") == QStringLiteral("search") && field(unclear, 1, "title") == QStringLiteral("Go to ravel223.txt"),
            QStringLiteral("%1-unclear[%2 | %3]").arg(place, field(unclear, 0, "title"), field(unclear, 1, "title")));
    };
    auto openBox = [&]() {
        closePalette();
        tabs->beginDraft();
        QMetaObject::invokeMethod(root, "openAddressSearchBox");
        until([&]() { return input->hasActiveFocus(); });
        pump(60);
    };
    openBox();
    // Browser, file and script text keeps its one plain row, handed on as it was typed.
    for (auto const& [text, kind] : QList<std::pair<QString, QString>> {
             { QStringLiteral("file:///ravel223"), QStringLiteral("navigate") },
             { QStringLiteral("ravel://settings"), QStringLiteral("navigate") },
             { QStringLiteral("data:text/html,ravel223"), QStringLiteral("search") },
             { QStringLiteral("about:blank"), QStringLiteral("search") },
             { QStringLiteral("javascript:alert(223)"), QStringLiteral("search") } }) {
        type(text);
        QVariantList const written = rows(palette, "results");
        bool goTo = false;
        for (int i = 0; i < written.size(); ++i)
            goTo = goTo || field(written, i, "title").startsWith(QStringLiteral("Go to"));
        expect(!goTo && field(written, 0, "title") == text && field(written, 0, "commitTarget") == text && field(written, 0, "kind") == kind,
            QStringLiteral("box-written[%1 -> %2 %3]").arg(text, field(written, 0, "kind"), field(written, 0, "title")));
    }
    type(QStringLiteral("ravel223.txt"));
    QVariantList const boxUnclear = rows(palette, "results");
    type(QStringLiteral("shop.ravel.test"));
    checkSuggestions(QStringLiteral("box"), rows(palette, "results"), boxUnclear);
    expect(highlightOnSelected(), QStringLiteral("box-highlight"));
    saveShots(QStringLiteral("address-box"), card(), card());
    press(input, Qt::Key_Return);
    pump(200);
    expect(activeUrl() == QStringLiteral("https://shop.ravel.test"), QStringLiteral("box-enter[%1]").arg(activeUrl()));
    closeShop();
    openBox();
    type(QStringLiteral("shop.ravel.test"));
    press(input, Qt::Key_Down);
    press(input, Qt::Key_Return);
    pump(200);
    expect(activeUrl() == QStringLiteral("https://find.ravel.test/?q=shop.ravel.test"), QStringLiteral("box-search[%1]").arg(activeUrl()));

    auto* content = window->contentItem();
    auto movePointer = [&](QPointF at) {
        QMouseEvent move(QEvent::MouseMove, at, window->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &move);
    };
    tabs->beginDraft();
    pump(200);
    auto* page = findShown(content, QStringLiteral("startPageRoot"));
    auto* pageInput = findShown(page, QStringLiteral("startPageSearchInput"));
    if (page && pageInput) {
        pageInput->forceActiveFocus();
        pageInput->setProperty("text", QStringLiteral("ravel223.txt"));
        pump(100);
        QVariantList const pageUnclear = rows(page, "suggestions");
        pageInput->setProperty("text", QStringLiteral("shop.ravel.test"));
        pump(200);
        checkSuggestions(QStringLiteral("start-page"), rows(page, "suggestions"), pageUnclear);
        auto* box = findShown(page, QStringLiteral("startPageSuggestions"));
        saveShots(QStringLiteral("start-page"), findShown(page, QStringLiteral("startPageSearchField")), box);

        // A pointer that only rests where the rows appear doesn't take the highlight from Go to.
        QPointF const second = box ? box->mapToScene(QPointF(box->width() / 2, 6 + 44 * 1.5)) : QPointF();
        pageInput->setProperty("text", QString());
        pump(60);
        movePointer(second);
        pump(60);
        pageInput->setProperty("text", QStringLiteral("shop.ravel.test"));
        pump(200);
        expect(page->property("selectedSuggestion").toInt() == 0,
            QStringLiteral("start-page-resting-pointer[%1]").arg(page->property("selectedSuggestion").toInt()));
        movePointer(second + QPointF(6, 0));
        movePointer(second + QPointF(12, 0));
        pump(100);
        expect(page->property("selectedSuggestion").toInt() == 1,
            QStringLiteral("start-page-moved-pointer[%1]").arg(page->property("selectedSuggestion").toInt()));
        movePointer(QPointF(3, window->height() - 3));
        page->setProperty("selectedSuggestion", 0);
        press(pageInput, Qt::Key_Return);
        pump(200);
        expect(activeUrl() == QStringLiteral("https://shop.ravel.test"), QStringLiteral("start-page-enter[%1]").arg(activeUrl()));
        closeShop();
    } else {
        fails << QStringLiteral("start-page-missing");
    }

    // Address bar: Enter there uses the same rule.
    tabs->activateTab(base);
    for (auto const& [typed, want] : QList<std::pair<QString, QString>> {
             { QStringLiteral("bar.ravel.test/x"), QStringLiteral("https://bar.ravel.test/x") },
             { QStringLiteral("ravel223.txt"), QStringLiteral("https://find.ravel.test/?q=ravel223.txt") } }) {
        tabs->navigateActive(typed);
        until([&]() { return activeUrl().startsWith(want); });
        expect(activeUrl().startsWith(want), QStringLiteral("address-bar[%1 -> %2]").arg(typed, activeUrl()));
    }

    // Mini Ravel: its start page and its own address field.
    auto* mini = root->findChild<QObject*>(QStringLiteral("peekWindow"));
    QMetaObject::invokeMethod(root, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
    auto* miniWindow = qobject_cast<QQuickWindow*>(mini);
    auto* miniContent = miniWindow ? miniWindow->contentItem() : nullptr;
    until([&]() { return findShown(miniContent, QStringLiteral("startPageSearchInput")) != nullptr; });
    auto* miniPage = findShown(miniContent, QStringLiteral("peekStartPage"));
    auto* miniInput = findShown(miniPage, QStringLiteral("startPageSearchInput"));
    if (miniInput) {
        miniInput->setProperty("text", QStringLiteral("ravel223.txt"));
        pump(60);
        QVariantList const miniUnclear = rows(miniPage, "suggestions");
        miniInput->setProperty("text", QStringLiteral("shop.ravel.test"));
        pump(60);
        checkSuggestions(QStringLiteral("mini"), rows(miniPage, "suggestions"), miniUnclear);
        press(miniInput, Qt::Key_Return);
        pump(200);
        expect(mini->property("targetUrl").toString() == QStringLiteral("https://shop.ravel.test"),
            QStringLiteral("mini-start-page-enter[%1]").arg(mini->property("targetUrl").toString()));
        for (auto const& [typed, want] : QList<std::pair<QString, QString>> {
                 { QStringLiteral("mini.ravel.test"), QStringLiteral("https://mini.ravel.test") },
                 { QStringLiteral("ravel223.txt"), QStringLiteral("https://find.ravel.test/?q=ravel223.txt") } }) {
            QMetaObject::invokeMethod(mini, "navigateTo", Q_ARG(QVariant, typed));
            pump(60);
            expect(mini->property("targetUrl").toString() == want,
                QStringLiteral("mini-bar[%1 -> %2]").arg(typed, mini->property("targetUrl").toString()));
        }
    } else {
        fails << QStringLiteral("mini-start-page-missing[window=%1 shown=%2 page=%3]")
                     .arg(mini != nullptr).arg(mini && mini->property("visible").toBool()).arg(miniPage != nullptr);
    }
    if (mini)
        QMetaObject::invokeMethod(mini, "dismissPeek");
    pump(120);

    config->setSearchEngine(engineBefore);
    config->setSearchCustomUrl(customBefore);
    config->flushPendingWrites();
    return fails;
}

}

bool runVerifyPalette(VerifyContext& ctx)
{
    QTimer::singleShot(0, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& paletteServer = *ctx.paletteServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& verifySandboxConfigPath = ctx.verifySandboxConfigPath;
        auto const& activePaletteSocketPath = ctx.activePaletteSocketPath;
        auto const& realUserRavelConfigDir = ctx.snapshots.realUserRavelConfigDir;
        auto const& realUserRavelExistedBefore = ctx.snapshots.realUserRavelExistedBefore;
        auto const& realUserRavelMtimeBefore = ctx.snapshots.realUserRavelMtimeBefore;
        auto const& realUserRavelRuntimeDir = ctx.snapshots.realUserRavelRuntimeDir;
        auto const& realRuntimeExistedBefore = ctx.snapshots.realRuntimeExistedBefore;
        auto const& realRuntimeMtimeBefore = ctx.snapshots.realRuntimeMtimeBefore;
                auto* rootObj = engine.rootObjects().first();
                auto* tabMgr = rootObj->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* paletteObj = rootObj->findChild<QObject*>(QStringLiteral("commandPalette"));
                auto* provider = Ravel::PaletteProvider::instance();

                int palPassed = 0;
                int palFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
                    if (ok) {
                        ++palPassed;
                        std::cout << "PASS " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cout << " (" << detail.toStdString() << ")";
                        std::cout << "\n" << std::flush;
                    } else {
                        ++palFailures;
                        std::cerr << "FAIL " << name.toStdString();
                        if (!detail.isEmpty())
                            std::cerr << " (" << detail.toStdString() << ")";
                        std::cerr << "\n" << std::flush;
                    }
                };

                auto writeTempFile = [](QString const& path, QByteArray const& data, bool executable = false) {
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile f(path);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(data);
                        f.flush();
                        f.close();
                        if (executable)
                            ::chmod(QFile::encodeName(path).constData(), 0755);
                    }
                };

                if (!tabMgr || !paletteObj || !provider || !paletteServer.isListening()) {
                    reportStep(QStringLiteral("bootstrap"), false, QStringLiteral("missing tabManager/commandPalette/paletteServer"));
                    QCoreApplication::exit(1);
                    return;
                }

                // Seed tabs across two Spaces for deterministic search & exec tests.
                QString const workWsId = tabMgr->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ECE6A")));
                int const tabAlpha = tabMgr->createTab(QStringLiteral("https://alpha.ravel.test"), true, -1, true);
                int const tabBeta = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://beta.ravel.test"), false);
                int const tabGamma = tabMgr->createTab(QStringLiteral("https://gamma.ravel.test"), false, -1, true);
                for (int i = 0; i < 12; ++i)
                    tabMgr->createTab(QStringLiteral("https://extra-%1.ravel.test").arg(i), false, -1, true);
                tabMgr->activateTab(tabGamma);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                // ---- Step 1: Built-in Ctrl+K CommandPalette opens, filters, executes tab switch, and closes on Esc ----
                {
                    QMetaObject::invokeMethod(rootObj, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const opened1 = paletteObj->property("isOpen").toBool();

                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("alpha")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QVariantList const filtered = paletteObj->property("results").toList();
                    bool const topIsAlpha = !filtered.isEmpty()
                        && filtered.first().toMap().value(QStringLiteral("id")).toString() == QStringLiteral("tab:%1").arg(tabAlpha);

                    QVariant execOk;
                    QMetaObject::invokeMethod(paletteObj, "executeSelected", Q_RETURN_ARG(QVariant, execOk));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const switched = execOk.toBool()
                        && tabMgr->activeTabId() == tabAlpha
                        && !paletteObj->property("isOpen").toBool();

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const reopened = paletteObj->property("isOpen").toBool();
                    QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const closedEsc = !paletteObj->property("isOpen").toBool();

                    reportStep(
                        QStringLiteral("1.builtin-palette-ui"),
                        opened1 && topIsAlpha && switched && reopened && closedEsc,
                        QStringLiteral("opened=%1 topIsAlpha=%2 switched=%3 escClosed=%4")
                            .arg(opened1 ? "true" : "false")
                            .arg(topIsAlpha ? "true" : "false")
                            .arg(switched ? "true" : "false")
                            .arg(closedEsc ? "true" : "false"));
                }

                // ---- Step 2: Launcher auto-detection & external launcher auto-disable ----
                {
                    QString const binFixture = verifyConfigSandboxDir->filePath(QStringLiteral("launcher-bin"));
                    writeTempFile(binFixture + QStringLiteral("/runic"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(binFixture + QStringLiteral("/walker"), "#!/bin/sh\nexit 0\n", true);
                    writeTempFile(binFixture + QStringLiteral("/fuzzel"), "#!/bin/sh\nexit 0\n", true);

                    provider->setLauncherSearchDirsForTesting({ binFixture });
                    bool const detectedOk = (provider->detectedLauncherList().size() == 3)
                        && (provider->topDetectedLauncherId() == QStringLiteral("runic"));

                    config->setPaletteProvider(QStringLiteral("runic"));
                    config->setPaletteDisableBuiltinWhenExternal(true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const disabledProp = !provider->builtinPaletteActive();
                    QMetaObject::invokeMethod(rootObj, "toggleCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const stayedClosed = !paletteObj->property("isOpen").toBool();

                    config->setPaletteProvider(QStringLiteral("builtin"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    reportStep(
                        QStringLiteral("2.auto-disable-external"),
                        detectedOk && disabledProp && stayedClosed && provider->builtinPaletteActive(),
                        QStringLiteral("detected=%1 top=%2 disabled=%3 stayedClosed=%4")
                            .arg(provider->detectedLauncherList().size())
                            .arg(provider->topDetectedLauncherId())
                            .arg(disabledProp ? "true" : "false")
                            .arg(stayedClosed ? "true" : "false"));
                }

                // ---- Step 3: Live temp palette.sock (<10ms latency across 20 queries, exec, & security) ----
                double medianMs = 999.0;
                double maxMs = 999.0;
                {
                    struct stat dirSt {};
                    struct stat sockSt {};
                    QString const sockDir = QFileInfo(activePaletteSocketPath).absolutePath();
                    bool const permsOk = (::lstat(QFile::encodeName(sockDir).constData(), &dirSt) == 0)
                        && ((dirSt.st_mode & 0777) == 0700)
                        && (::lstat(QFile::encodeName(activePaletteSocketPath).constData(), &sockSt) == 0)
                        && S_ISSOCK(sockSt.st_mode)
                        && ((sockSt.st_mode & 0777) == 0600);

                    QString const themeBefore = config->themeMode();
                    std::atomic<bool> done { false };
                    bool sockOk = true;
                    QString sockErr;
                    std::vector<double> latencies;
                    latencies.reserve(20);

                    QEventLoop waitLoop;
                    QTimer waitTimeout;
                    waitTimeout.setSingleShot(true);
                    QObject::connect(&waitTimeout, &QTimer::timeout, &waitLoop, &QEventLoop::quit);
                    waitTimeout.start(5000);

                    std::thread worker([&]() {
                        QByteArray const listReq = R"({"version":1,"id":1,"command":{"type":"palette_list","query":"beta","kind":"all","limit":20}})";
                        for (int i = 0; i < 20; ++i) {
                            auto const t0 = std::chrono::steady_clock::now();
                            QByteArray resp;
                            QString err;
                            bool const ok = Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, listReq, resp, &err, 2000);
                            auto const t1 = std::chrono::steady_clock::now();
                            latencies.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
                            if (!ok) {
                                sockOk = false;
                                sockErr = QStringLiteral("query %1 failed: %2").arg(i).arg(err);
                                break;
                            }
                            QJsonObject const res = QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject();
                            if (res.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("query %1 non-ok").arg(i);
                                break;
                            }
                        }

                        // Switch tab across Spaces via palette_exec
                        if (sockOk) {
                            QByteArray resp;
                            QByteArray const req = QStringLiteral(R"({"version":1,"id":2,"command":{"type":"palette_exec","item_id":"tab:%1"}})")
                                                       .arg(tabBeta)
                                                       .toUtf8();
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, req, resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec tab failed");
                            }
                        }

                        // Switch Space via palette_exec
                        if (sockOk) {
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath,
                                    R"({"version":1,"id":3,"command":{"type":"palette_exec","item_id":"space:default"}})", resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec space failed");
                            }
                        }

                        // Execute allow-listed action
                        if (sockOk) {
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath,
                                    R"({"version":1,"id":4,"command":{"type":"palette_exec","item_id":"action:toggle-theme"}})", resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
                                sockOk = false;
                                sockErr = QStringLiteral("palette_exec action failed");
                            }
                        }

                        // Reject unknown & malicious IDs
                        for (char const* badReq : {
                                 R"json({"version":1,"id":5,"command":{"type":"palette_exec","item_id":"action:rm-rf"}})json",
                                 R"json({"version":1,"id":6,"command":{"type":"palette_exec","item_id":"javascript:alert(1)"}})json" }) {
                            if (!sockOk)
                                break;
                            QByteArray resp;
                            if (!Ravel::PaletteServer::sendRawRequest(activePaletteSocketPath, QByteArray(badReq), resp, nullptr, 2000)
                                || QJsonDocument::fromJson(resp).object().value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString() != QStringLiteral("error")) {
                                sockOk = false;
                                sockErr = QStringLiteral("malicious ID was not rejected");
                            }
                        }
                        done.store(true);
                        QMetaObject::invokeMethod(&waitLoop, &QEventLoop::quit, Qt::QueuedConnection);
                    });

                    if (!done.load())
                        waitLoop.exec();
                    waitTimeout.stop();
                    worker.join();

                    if (!latencies.empty()) {
                        std::sort(latencies.begin(), latencies.end());
                        medianMs = latencies[latencies.size() / 2];
                        maxMs = latencies.back();
                    }
                    bool const themeChanged = (config->themeMode() != themeBefore);
                    bool const spaceSwitched = (tabMgr->activeWorkspaceId() == QStringLiteral("default"));
                    // Two checks, so a slow machine (3b) is never confused with a broken socket,
                    // wrong permissions or a failed exec (3): scripts/cloud-test.sh retries a gate
                    // once when only timing checks failed.
                    bool const step3Ok = permsOk && sockOk && themeChanged && spaceSwitched;
                    reportStep(
                        QStringLiteral("3.socket-exec"),
                        step3Ok,
                        QStringLiteral("perms=%1 themeChanged=%2 spaceSwitched=%3 err=%4")
                            .arg(permsOk ? "0700/0600" : "bad")
                            .arg(themeChanged ? "true" : "false")
                            .arg(spaceSwitched ? "true" : "false")
                            .arg(sockErr.isEmpty() ? QStringLiteral("none") : sockErr));
                    // RAV-101: median is the hard limit (< 10 ms); max (over 20 samples) is
                    // reported as information so a single OS scheduling stall on a busy machine
                    // does not cause a false fail.
                    bool const step3bOk = !latencies.empty() && medianMs < 10.0;
                    reportStep(
                        QStringLiteral("3b.socket-latency"),
                        step3bOk,
                        QStringLiteral("median=%1ms (limit 10ms) max=%2ms (info) samples=%3")
                            .arg(QString::number(medianMs, 'f', 3))
                            .arg(QString::number(maxMs, 'f', 3))
                            .arg(static_cast<int>(latencies.size())));
                }

                // ---- Step 4: Live Rust `ravel` CLI E2E against running ravel-shell palette.sock ----
                {
                    QString cliBin = qEnvironmentVariable("RAVEL_CLI_BIN").trimmed();
                    if (cliBin.isEmpty()) {
                        QStringList const candidates = {
                            QDir::current().filePath(QStringLiteral("target/debug/ravel")),
                            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../../target/debug/ravel")),
                            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../target/debug/ravel")),
                        };
                        for (QString const& cand : candidates) {
                            QFileInfo const fi(cand);
                            if (fi.exists() && fi.isExecutable()) {
                                cliBin = fi.absoluteFilePath();
                                break;
                            }
                        }
                    }

                    bool cliOk = false;
                    QString cliDetail;
                    if (cliBin.isEmpty()) {
                        cliDetail = QStringLiteral("target/debug/ravel not found (build with cargo build -p ravel-cli)");
                    } else {
                        std::atomic<bool> cliDone { false };
                        std::thread cliThread([&]() {
                            auto runCli = [&](QStringList const& args, QByteArray& outStdout, QByteArray& outStderr) -> bool {
                                QProcess proc;
                                QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
                                proc.setProcessEnvironment(penv);
                                proc.start(cliBin, args);
                                if (!proc.waitForFinished(4000)) {
                                    proc.kill();
                                    return false;
                                }
                                outStdout = proc.readAllStandardOutput();
                                outStderr = proc.readAllStandardError();
                                return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
                            };

                            QByteArray jsonOut, jsonErr;
                            bool const okJson = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath, QStringLiteral("--json"),
                                    QStringLiteral("palette"), QStringLiteral("list"),
                                    QStringLiteral("--query"), QStringLiteral("beta"),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                jsonOut, jsonErr);
                            QJsonObject const jsonDoc = QJsonDocument::fromJson(jsonOut).object();
                            bool const hasBetaJson = okJson
                                && jsonDoc.value(QStringLiteral("type")).toString() == QStringLiteral("palette_items")
                                && !jsonDoc.value(QStringLiteral("items")).toArray().isEmpty();

                            QByteArray dmenuOut, dmenuErr;
                            bool const okDmenu = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath,
                                    QStringLiteral("palette"), QStringLiteral("list"),
                                    QStringLiteral("--dmenu"),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                dmenuOut, dmenuErr);
                            bool const hasBetaDmenu = okDmenu
                                && dmenuOut.contains(QStringLiteral("tab:%1\ttab").arg(tabBeta).toUtf8());

                            QByteArray execOut, execErr;
                            bool const okExec = runCli(
                                { QStringLiteral("--config"), verifySandboxConfigPath,
                                    QStringLiteral("palette"), QStringLiteral("exec"),
                                    QStringLiteral("tab:%1").arg(tabBeta),
                                    QStringLiteral("--palette-socket"), activePaletteSocketPath },
                                execOut, execErr);

                            cliOk = hasBetaJson && hasBetaDmenu && okExec;
                            cliDetail = QStringLiteral("json=%1 dmenu=%2 exec=%3")
                                            .arg(hasBetaJson ? "ok" : QString::fromUtf8(jsonErr).trimmed())
                                            .arg(hasBetaDmenu ? "ok" : QString::fromUtf8(dmenuErr).trimmed())
                                            .arg(okExec ? "ok" : QString::fromUtf8(execErr).trimmed());
                            cliDone.store(true);
                        });

                        QElapsedTimer deadline;
                        deadline.start();
                        while (!cliDone.load() && deadline.elapsed() < 8000) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
                            QThread::msleep(1);
                        }
                        cliThread.join();
                    }
                    bool const switchedByCli = (tabMgr->activeTabId() == tabBeta && tabMgr->activeWorkspaceId() == workWsId);
                    reportStep(
                        QStringLiteral("4.rust-cli-e2e"),
                        cliOk && switchedByCli,
                        cliDetail + QStringLiteral(" liveTabSwitched=%1").arg(switchedByCli ? "true" : "false"));
                }

                // ---- Step 5 (RAV-123): Palette web search row, Enter -> Mini Ravel, Ctrl+Enter -> new tab, live DOM selection pre-fill, Sandboxed privacy ----
                {
                    auto waitUntil = [](auto&& pred, int timeoutMs) -> bool {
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
                    };

                    QString const prevEngine = config->searchEngine();
                    QString const prevCustomUrl = config->searchCustomUrl();
                    bool const prevPeekEnabled = config->peekEnabled();
                    config->setSearchEngine(QStringLiteral("kagi"));
                    config->setPeekEnabled(true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    auto& httpServer = *ctx.verifyPeekHttpServer;
                    httpServer.setContextActionsHtml(QByteArrayLiteral(
                        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Selection Prefill Fixture</title></head>"
                        "<body><p id=\"target\">Three Fingers Lookout</p>"
                        "<script>"
                        "window.__selectTarget = function() {"
                        "  var el = document.getElementById('target');"
                        "  var range = document.createRange();"
                        "  range.selectNodeContents(el);"
                        "  var sel = window.getSelection();"
                        "  sel.removeAllRanges();"
                        "  sel.addRange(range);"
                        "  return sel.toString();"
                        "};"
                        "</script></body></html>"));
                    bool const serverStarted = httpServer.start();
                    QString const fixtureUrl = QStringLiteral("http://127.0.0.1:%1/context-actions").arg(httpServer.port());

                    // 5a. Unmatched query shows Search Kagi row at index 0, no find-on-page row, zero HTTP requests before Enter.
                    int const reqsBefore = httpServer.requestCount();
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("Three Fingers Lookout")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QVariantList const kagiRows = paletteObj->property("results").toList();
                    bool const row0IsKagi = kagiRows.size() == 1
                        && kagiRows.first().toMap().value(QStringLiteral("id")).toString() == QStringLiteral("search:web")
                        && kagiRows.first().toMap().value(QStringLiteral("title")).toString() == QStringLiteral("Search Kagi for \u201CThree Fingers Lookout\u201D");
                    bool hasFindOnPage = false;
                    for (QVariant const& v : provider->searchCommandPalette(QStringLiteral("find on this page"), QStringLiteral("all"), 40)) {
                        QVariantMap const m = v.toMap();
                        if (m.value(QStringLiteral("id")).toString() == QStringLiteral("search:web"))
                            continue;
                        if (m.value(QStringLiteral("title")).toString().toLower().contains(QStringLiteral("find on this page")))
                            hasFindOnPage = true;
                    }
                    bool const nothingSentYet = (httpServer.requestCount() == reqsBefore);
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

                    // 5b. Switch to Sandboxed Space and load real DOM page with highlighted selection.
                    QString const sbWs = tabMgr->createWorkspace(QStringLiteral("RAV123 Private"));
                    config->setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));
                    config->setSearchEngine(QStringLiteral("custom"));
                    config->setSearchCustomUrl(QStringLiteral("http://127.0.0.1:%1/context-actions?q=%s").arg(httpServer.port()));
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(sbWs);
                    int const sbSrcTab = tabMgr->createTabInWorkspace(sbWs, fixtureUrl, true);
                    auto* sbView = tabMgr->webViewForTab(sbSrcTab);
                    bool loadedFixture = false;
                    QObject connGuard;
                    if (serverStarted && sbView) {
                        QObject::connect(sbView, &Ravel::RavelWebViewItem::loadFinished, &connGuard, [&](QString const& u) {
                            if (u.contains(QStringLiteral("/context-actions")))
                                loadedFixture = true;
                        });
                        waitUntil([&]() { return loadedFixture && sbView->title() == QStringLiteral("Selection Prefill Fixture"); }, 8000);
                    }
                    if (loadedFixture && sbView) {
                        sbView->runJavaScript(QStringLiteral("window.__selectTarget();"));
                        // Wait until the page says the text is selected: only then is there something to pre-fill.
                        auto selected = std::make_shared<QString>();
                        auto asking = std::make_shared<bool>(false);
                        waitUntil([&]() {
                            if (!*asking) {
                                *asking = true;
                                sbView->requestSelectedText([selected, asking](QString text) { *selected = std::move(text); *asking = false; }, 1000);
                            }
                            return *selected == QStringLiteral("Three Fingers Lookout");
                        }, 8000);
                    }

                    // 5c. Open Command Palette with real highlighted DOM text -> pre-filled and selected; typing replaces it.
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const prefilledOk = waitUntil([&]() {
                        auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                        return palInput != nullptr
                            && paletteObj->property("query").toString() == QStringLiteral("Three Fingers Lookout")
                            && palInput->property("selectedText").toString() == QStringLiteral("Three Fingers Lookout");
                    }, 2000);

                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    if (palInput) {
                        QKeyEvent typeKey(QEvent::KeyPress, Qt::Key_Q, Qt::NoModifier, QStringLiteral("q"));
                        QCoreApplication::sendEvent(palInput, &typeKey);
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    }
                    bool const replacedOnType = (paletteObj->property("query").toString() == QStringLiteral("q"));

                    // 5d. Real QKeyEvent Enter opens search in Mini Ravel (stays in Sandboxed private session, no new tab).
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("qqqq-peek")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    int const tabsBeforeEnter = tabMgr->rowCount();
                    if (palInput) {
                        QKeyEvent enterEvt(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
                        QCoreApplication::sendEvent(palInput, &enterEvt);
                    }
                    auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
                    bool const peekOpened = peekWinObj != nullptr
                        && waitUntil([&]() {
                            return peekWinObj->property("visible").toBool()
                                && peekWinObj->property("peekPrivateSession").toBool()
                                && peekWinObj->property("sourceWorkspaceId").toString() == sbWs;
                        }, 3000);
                    auto* peekView = peekWinObj ? peekWinObj->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("peekWebView")) : nullptr;
                    bool const enterOk = peekOpened
                        && tabMgr->rowCount() == tabsBeforeEnter
                        && waitUntil([&]() { return peekView != nullptr && peekView->privateSession() && peekView->url().contains(QStringLiteral("q=qqqq-peek")); }, 5000)
                        && peekView != nullptr
                        && peekView->isPageViewPrivate();
                    if (peekWinObj)
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // 5e. Real QKeyEvent Ctrl+Enter opens search in a new Sandboxed tab (Mini Ravel stays closed).
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("zzzz-newtab")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    int const tabsBeforeCtrlEnter = tabMgr->rowCount();
                    if (palInput) {
                        QKeyEvent ctrlEnterEvt(QEvent::KeyPress, Qt::Key_Return, Qt::ControlModifier, QStringLiteral("\r"));
                        QCoreApplication::sendEvent(palInput, &ctrlEnterEvt);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                    auto const* createdTab = tabMgr->tabById(tabMgr->activeTabId());
                    bool const ctrlEnterOk = tabMgr->rowCount() == tabsBeforeCtrlEnter + 1
                        && createdTab != nullptr
                        && createdTab->id != sbSrcTab
                        && createdTab->workspaceId == sbWs
                        && tabMgr->isTabSandboxedSession(*createdTab)
                        && createdTab->url.contains(QStringLiteral("q=zzzz-newtab"))
                        && (peekWinObj == nullptr || !peekWinObj->property("visible").toBool());

                    // Restore config/workspace cleanly before step 6.
                    config->setSpaceLoginsMode(sbWs, QStringLiteral("shared"));
                    tabMgr->switchWorkspace(QStringLiteral("default"));
                    config->setSearchEngine(prevEngine);
                    config->setSearchCustomUrl(prevCustomUrl);
                    config->setPeekEnabled(prevPeekEnabled);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    reportStep(
                        QStringLiteral("5.selection-search-and-sandbox"),
                        serverStarted && loadedFixture && row0IsKagi && !hasFindOnPage && nothingSentYet
                            && prefilledOk && replacedOnType && enterOk && ctrlEnterOk,
                        QStringLiteral("loaded=%1 row0Kagi=%2 noFind=%3 noSend=%4 prefill=%5 replace=%6 enterPeekPriv=%7 ctrlEnterTabPriv=%8")
                            .arg(loadedFixture ? "true" : "false",
                                 row0IsKagi ? "true" : "false",
                                 !hasFindOnPage ? "true" : "false",
                                 nothingSentYet ? "true" : "false",
                                 prefilledOk ? "true" : "false",
                                 replacedOnType ? "true" : "false",
                                 enterOk ? "true" : "false",
                                 ctrlEnterOk ? "true" : "false"));
                }

                // ---- Step 5b (RAV-123 follow-up): Palette close restores page focus while Mini Ravel is already open,
                //      but skips restoring main-page focus when this palette run itself opened Mini Ravel ----
                {
                    auto waitUntil = [](auto&& pred, int timeoutMs) {
                        QElapsedTimer t;
                        t.start();
                        while (t.elapsed() < timeoutMs) {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                            if (pred())
                                return true;
                            QThread::msleep(10);
                        }
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        return pred();
                    };

                    QString const prevEngine = config->searchEngine();
                    QString const prevCustomUrl = config->searchCustomUrl();
                    bool const prevPeekEnabled = config->peekEnabled();
                    auto& httpServer = *ctx.verifyPeekHttpServer;
                    bool const serverReady = httpServer.port() > 0 || httpServer.start();
                    QString const fixtureUrl = QStringLiteral("http://127.0.0.1:%1/context-actions").arg(httpServer.port());

                    config->setSearchEngine(QStringLiteral("custom"));
                    config->setSearchCustomUrl(QStringLiteral("http://127.0.0.1:%1/context-actions?q=%s").arg(httpServer.port()));
                    config->setPeekEnabled(true);
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(QStringLiteral("default"));

                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    auto* peekWinObj = rootObj->findChild<QObject*>(QStringLiteral("peekWindow"));
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));

                    // Case A1: Mini Ravel already visible -> palette tab switch restores focus to active web view.
                    QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                        Q_ARG(QVariant, fixtureUrl), Q_ARG(QVariant, false));
                    bool const peekReady = serverReady && peekWinObj != nullptr
                        && waitUntil([&]() { return peekWinObj->property("visible").toBool(); }, 3000);
                    if (quickWin)
                        quickWin->requestActivate();
                    tabMgr->activateTab(tabGamma);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const palFocusedA1 = palInput != nullptr
                        && waitUntil([&]() {
                            auto* gv = tabMgr->activeWebView();
                            return palInput->hasActiveFocus() && (!gv || !gv->hasActiveFocus());
                        }, 1500);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("alpha")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "executeSelected");
                    bool const palClosedA1 = waitUntil([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    auto* alphaView = tabMgr->webViewForTab(tabAlpha);
                    bool const caseA1Ok = peekReady && palFocusedA1 && palClosedA1
                        && peekWinObj->property("visible").toBool()
                        && tabMgr->activeTabId() == tabAlpha
                        && alphaView != nullptr
                        && alphaView->hasActiveFocus()
                        && quickWin != nullptr
                        && quickWin->activeFocusItem() == alphaView;

                    // Case A2: Mini Ravel already visible -> Escape closing palette restores focus to active web view.
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const palFocusedA2 = palInput != nullptr
                        && waitUntil([&]() { return palInput->hasActiveFocus(); }, 1500);
                    QMetaObject::invokeMethod(rootObj, "handleEscapeAction");
                    bool const palClosedA2 = waitUntil([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    bool const caseA2Ok = peekWinObj != nullptr && peekWinObj->property("visible").toBool()
                        && palFocusedA2 && palClosedA2
                        && alphaView != nullptr
                        && alphaView->hasActiveFocus()
                        && quickWin != nullptr
                        && quickWin->activeFocusItem() == alphaView;

                    // Case B: This palette run opens Mini Ravel -> onClosed must not steal focus back to alphaView.
                    if (peekWinObj)
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                    bool const peekDismissed = peekWinObj == nullptr
                        || waitUntil([&]() { return !peekWinObj->property("visible").toBool(); }, 1500);
                    if (quickWin)
                        quickWin->requestActivate();
                    tabMgr->focusActiveWebView();
                    bool const pageFocusedB = waitUntil([&]() { return alphaView != nullptr && alphaView->hasActiveFocus(); }, 1500);
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const palFocusedB = palInput != nullptr
                        && waitUntil([&]() { return palInput->hasActiveFocus(); }, 1500);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("qqqq-focus-peek")));
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                    QMetaObject::invokeMethod(paletteObj, "executeSelected");
                    bool const peekOpenedB = peekWinObj != nullptr
                        && waitUntil([&]() {
                            return peekWinObj->property("visible").toBool()
                                && !paletteObj->property("visible").toBool();
                        }, 3000);
                    QThread::msleep(120);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    bool const afIsAlphaB = quickWin != nullptr && quickWin->activeFocusItem() == alphaView;
                    bool const caseBOk = peekDismissed && pageFocusedB && palFocusedB && peekOpenedB
                        && peekWinObj->property("visible").toBool()
                        && alphaView != nullptr
                        && !alphaView->hasActiveFocus()
                        && quickWin != nullptr
                        && !afIsAlphaB;

                    if (peekWinObj)
                        QMetaObject::invokeMethod(peekWinObj, "dismissPeek");
                    config->setSearchEngine(prevEngine);
                    config->setSearchCustomUrl(prevCustomUrl);
                    config->setPeekEnabled(prevPeekEnabled);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                    reportStep(
                        QStringLiteral("5b.palette-close-focus-with-peek"),
                        caseA1Ok && caseA2Ok && caseBOk,
                        QStringLiteral("tabSwitchFocus=%1 escFocus=%2 openPeekNoSteal=%3 (peekReady=%4 palA1=%5 closedA1=%6 alphaFocusA1=%7 palA2=%8 closedA2=%9 alphaFocusA2=%10 peekDisp=%11 pageB=%12 palB=%13 peekB=%14 afIsAlpha=%15)")
                            .arg(caseA1Ok ? "true" : "false",
                                 caseA2Ok ? "true" : "false",
                                 caseBOk ? "true" : "false",
                                 peekReady ? "true" : "false",
                                 palFocusedA1 ? "true" : "false",
                                 palClosedA1 ? "true" : "false",
                                 (alphaView && alphaView->hasActiveFocus()) ? "true" : "false",
                                 palFocusedA2 ? "true" : "false",
                                 palClosedA2 ? "true" : "false",
                                 caseA2Ok ? "true" : "false",
                                 peekDismissed ? "true" : "false",
                                 pageFocusedB ? "true" : "false",
                                 palFocusedB ? "true" : "false",
                                 peekOpenedB ? "true" : "false",
                                 afIsAlphaB ? "true" : "false"));
                }

                // ---- RAV-135 shared helpers for Steps 7-10 ----
                auto pumpFor = [](int ms) {
                    QElapsedTimer t;
                    t.start();
                    while (t.elapsed() < ms) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                        QThread::msleep(5);
                    }
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                };
                auto waitFor = [](auto&& pred, int timeoutMs) -> bool {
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
                };
                auto sendKeyTo = [](QObject* receiver, Qt::Key key, Qt::KeyboardModifiers mods = Qt::NoModifier, QString const& text = QString()) {
                    if (!receiver)
                        return;
                    QKeyEvent press(QEvent::KeyPress, key, mods, text);
                    QKeyEvent release(QEvent::KeyRelease, key, mods, text);
                    QCoreApplication::sendEvent(receiver, &press);
                    QCoreApplication::sendEvent(receiver, &release);
                };
                auto findHighlightItem = [&](QQuickItem* list) -> QQuickItem* {
                    if (list) {
                        if (auto* hi = list->property("highlightItem").value<QQuickItem*>()) {
                            if (hi->property("isGlassHighlight").toBool())
                                return hi;
                        }
                    }
                    return paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteHighlight"));
                };
                auto highlightMatchesSelected = [&](QQuickItem* list, QString* diag) -> bool {
                    int const sel = paletteObj->property("selectedIndex").toInt();
                    QVariantList const res = paletteObj->property("results").toList();
                    if (!list || sel < 0 || sel >= res.size()) {
                        if (diag)
                            *diag = QStringLiteral("invalid list=%1 sel=%2 count=%3").arg(list != nullptr).arg(sel).arg(res.size());
                        return false;
                    }
                    auto* hl = findHighlightItem(list);
                    QQuickItem* row = nullptr;
                    QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, sel));
                    if (!hl || !row) {
                        if (diag)
                            *diag = QStringLiteral("sel=%1 hl=%2 row=%3 originY=%4 contentY=%5")
                                .arg(sel)
                                .arg(hl != nullptr)
                                .arg(row != nullptr)
                                .arg(list->property("originY").toDouble())
                                .arg(list->property("contentY").toDouble());
                        return false;
                    }
                    QPointF const hlPt = hl->mapToScene(QPointF(0, 0));
                    QPointF const rowPt = row->mapToScene(QPointF(0, 0));
                    bool const visOk = hl->isVisible() && hl->opacity() > 0.9;
                    bool const geomOk = std::abs(hlPt.x() - rowPt.x()) < 0.5
                        && std::abs(hlPt.y() - rowPt.y()) < 0.5
                        && std::abs(hl->width() - row->width()) < 0.5
                        && std::abs(hl->height() - row->height()) < 0.5;
                    if (!visOk || !geomOk) {
                        if (diag)
                            *diag = QStringLiteral("sel=%1 vis=%2 op=%3 hl=(%4,%5 %6x%7) row=(%8,%9 %10x%11) originY=%12 contentY=%13")
                                .arg(sel)
                                .arg(hl->isVisible())
                                .arg(hl->opacity(), 0, 'f', 2)
                                .arg(hlPt.x(), 0, 'f', 1)
                                .arg(hlPt.y(), 0, 'f', 1)
                                .arg(hl->width(), 0, 'f', 1)
                                .arg(hl->height(), 0, 'f', 1)
                                .arg(rowPt.x(), 0, 'f', 1)
                                .arg(rowPt.y(), 0, 'f', 1)
                                .arg(row->width(), 0, 'f', 1)
                                .arg(row->height(), 0, 'f', 1)
                                .arg(list->property("originY").toDouble(), 0, 'f', 1)
                                .arg(list->property("contentY").toDouble(), 0, 'f', 1);
                        return false;
                    }
                    return true;
                };

                // ---- Step 7 (RAV-135): Highlight geometry stays locked to selected row & wrap has no hidden stop ----
                {
                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    if (quickWin)
                        quickWin->requestActivate();
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    auto* palList = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteList"));
                    QStringList fails;
                    QString diag;

                    // Scroll down 11 rows on a first open, close, then reopen (reproduces stale contentY / originY).
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const openedPre = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    pumpFor(260);
                    for (int i = 0; i < 11; ++i)
                        sendKeyTo(palInput, Qt::Key_Down);
                    pumpFor(260);
                    // Also trigger a model refresh while scrolled (simulating active tab / order change between opens).
                    tabMgr->activateTab(tabBeta);
                    pumpFor(120);
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    pumpFor(140);

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const reopened = openedPre && waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    pumpFor(260);
                    if (!reopened)
                        fails << QStringLiteral("reopen-failed");
                    if (paletteObj->property("selectedIndex").toInt() != 0 || !palInput || !palInput->hasActiveFocus())
                        fails << QStringLiteral("open-sel-or-focus");
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("open[%1]").arg(diag);

                    // 1, 2, 3 Down presses
                    for (int step = 1; step <= 3; ++step) {
                        sendKeyTo(palInput, Qt::Key_Down);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != step || !palInput || !palInput->hasActiveFocus())
                            fails << QStringLiteral("down%1-sel=%2").arg(step).arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("down%1[%2]").arg(step).arg(diag);
                    }

                    // 3 Up presses back to 0
                    for (int step = 2; step >= 0; --step) {
                        sendKeyTo(palInput, Qt::Key_Up);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != step)
                            fails << QStringLiteral("up-to-%1-sel=%2").arg(step).arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("up-to-%1[%2]").arg(step).arg(diag);
                    }

                    // Up-wrap: one press from 0 goes straight to count - 1 (no hidden search-field stop)
                    int const totalCount = paletteObj->property("results").toList().size();
                    sendKeyTo(palInput, Qt::Key_Up);
                    pumpFor(260);
                    if (totalCount <= 0 || paletteObj->property("selectedIndex").toInt() != totalCount - 1
                        || !palInput || !palInput->hasActiveFocus())
                        fails << QStringLiteral("up-wrap-sel=%1/%2").arg(paletteObj->property("selectedIndex").toInt()).arg(totalCount - 1);
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("up-wrap[%1]").arg(diag);

                    // Down-wrap: one press from count - 1 goes straight to 0 (no hidden search-field stop)
                    sendKeyTo(palInput, Qt::Key_Down);
                    pumpFor(260);
                    if (paletteObj->property("selectedIndex").toInt() != 0 || !palInput || !palInput->hasActiveFocus())
                        fails << QStringLiteral("down-wrap-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("down-wrap[%1]").arg(diag);

                    // Typing while scrolled down
                    for (int i = 0; i < 10; ++i)
                        sendKeyTo(palInput, Qt::Key_Down);
                    pumpFor(260);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("beta")));
                    pumpFor(260);
                    int const typedCount = paletteObj->property("results").toList().size();
                    if (paletteObj->property("selectedIndex").toInt() != 0 || typedCount <= 0 || typedCount >= totalCount)
                        fails << QStringLiteral("typed-sel=%1 count=%2/%3").arg(paletteObj->property("selectedIndex").toInt()).arg(typedCount).arg(totalCount);
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("typed[%1]").arg(diag);

                    // Tab view switches ("tab", then shorter "space")
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QString()));
                    pumpFor(260);
                    sendKeyTo(palInput, Qt::Key_Tab);
                    pumpFor(260);
                    if (paletteObj->property("activeScope").toString() != QStringLiteral("tab")
                        || paletteObj->property("selectedIndex").toInt() != 0)
                        fails << QStringLiteral("scope-tab=%1").arg(paletteObj->property("activeScope").toString());
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("scope-tab[%1]").arg(diag);

                    sendKeyTo(palInput, Qt::Key_Tab);
                    pumpFor(260);
                    if (paletteObj->property("activeScope").toString() != QStringLiteral("space")
                        || paletteObj->property("selectedIndex").toInt() != 0)
                        fails << QStringLiteral("scope-space=%1").arg(paletteObj->property("activeScope").toString());
                    if (!highlightMatchesSelected(palList, &diag))
                        fails << QStringLiteral("scope-space[%1]").arg(diag);

                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    pumpFor(120);

                    // Resting pointer: a cursor parked where the palette opens or scrolls must not steal selection.
                    // Only genuine pointer movement (>= 2 px) transfers selection to the hovered row.
                    auto moveMouse = [&](QPointF p) {
                        if (!quickWin)
                            return;
                        QMouseEvent mv(QEvent::MouseMove, p, p, quickWin->mapToGlobal(p), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(quickWin, &mv);
                    };
                    auto rowSceneCenter = [&](int idx) -> QPointF {
                        if (!palList)
                            return QPointF(0, 0);
                        QQuickItem* r = nullptr;
                        QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, r), Q_ARG(int, idx));
                        if (r)
                            return r->mapToScene(QPointF(r->width() / 2.0, r->height() / 2.0));
                        return palList->mapToScene(QPointF(palList->width() / 2.0, 44.0 * idx + 22.0));
                    };

                    if (quickWin && palList) {
                        moveMouse(QPointF(3.0, quickWin->height() - 3.0));
                        pumpFor(60);
                        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                        waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                        pumpFor(260);
                        QPointF const row3Pt = rowSceneCenter(3);
                        QPointF const row2Pt = rowSceneCenter(2);
                        int const restTotal = paletteObj->property("results").toList().size();
                        int const downTarget = std::min(12, std::max(0, restTotal - 1));
                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                        pumpFor(120);

                        // Open over resting pointer at row 3 -> must stay on row 0.
                        moveMouse(row3Pt);
                        pumpFor(60);
                        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                        waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                        pumpFor(300);
                        if (paletteObj->property("selectedIndex").toInt() != 0)
                            fails << QStringLiteral("rest-open-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-open[%1]").arg(diag);

                        // Press Down 12 times with pointer resting -> scrolling rows under cursor must not hijack selection.
                        for (int i = 0; i < downTarget; ++i) {
                            sendKeyTo(palInput, Qt::Key_Down);
                            pumpFor(40);
                        }
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != downTarget)
                            fails << QStringLiteral("rest-down%1-sel=%2").arg(downTarget).arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-down%1[%2]").arg(downTarget).arg(diag);

                        // Close and reopen over the same resting pointer, then Up-wrap and Down-wrap.
                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                        pumpFor(120);
                        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                        waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                        pumpFor(300);
                        if (paletteObj->property("selectedIndex").toInt() != 0)
                            fails << QStringLiteral("rest-reopen-sel=%1").arg(paletteObj->property("selectedIndex").toInt());

                        sendKeyTo(palInput, Qt::Key_Up);
                        pumpFor(260);
                        if (restTotal <= 0 || paletteObj->property("selectedIndex").toInt() != restTotal - 1)
                            fails << QStringLiteral("rest-up-wrap-sel=%1/%2").arg(paletteObj->property("selectedIndex").toInt()).arg(restTotal - 1);
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-up-wrap[%1]").arg(diag);

                        sendKeyTo(palInput, Qt::Key_Down);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 0)
                            fails << QStringLiteral("rest-down-wrap-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-down-wrap[%1]").arg(diag);

                        // Real pointer move to row 2 must select row 2.
                        moveMouse(row2Pt);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 2)
                            fails << QStringLiteral("rest-move-row2-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-move-row2[%1]").arg(diag);

                        // Keyboard regains control over parked pointer.
                        sendKeyTo(palInput, Qt::Key_Down);
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 3)
                            fails << QStringLiteral("rest-key-after-hover-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-key-after-hover[%1]").arg(diag);

                        // Real pointer nudge >= 2 px inside row 2 re-selects row 2.
                        moveMouse(QPointF(row2Pt.x() + 6.0, row2Pt.y()));
                        pumpFor(260);
                        if (paletteObj->property("selectedIndex").toInt() != 2)
                            fails << QStringLiteral("rest-nudge-row2-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                        if (!highlightMatchesSelected(palList, &diag))
                            fails << QStringLiteral("rest-nudge-row2[%1]").arg(diag);

                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                        moveMouse(QPointF(3.0, quickWin->height() - 3.0));
                        pumpFor(120);
                    } else {
                        fails << QStringLiteral("rest-missing-win-or-list");
                    }

                    reportStep(
                        QStringLiteral("7.highlight-geometry-and-wrap"),
                        fails.isEmpty(),
                        fails.isEmpty() ? QStringLiteral("open/down1-3/up-wrap/down-wrap/type/tab-switch/resting-pointer aligned") : fails.join(QStringLiteral("; ")));
                }

                // ---- Step 8 (RAV-135): Empty-query order is newest-used first across Spaces & persists across restart ----
                {
                    QVector<Ravel::ImportPlanItem> importItems;
                    Ravel::ImportPlanItem impA;
                    impA.url = QStringLiteral("https://aaa-imported-1.ravel.test");
                    impA.title = QStringLiteral("AAA Imported First");
                    impA.forceToday = true;
                    importItems.append(impA);
                    Ravel::ImportPlanItem impB;
                    impB.url = QStringLiteral("https://aab-imported-2.ravel.test");
                    impB.title = QStringLiteral("AAB Imported Second");
                    impB.forceToday = true;
                    importItems.append(impB);
                    auto const impRes = tabMgr->applyImportPlan(QStringLiteral("default"), false, {}, importItems);
                    int const imp1 = impRes.createdTabIds.value(0, -1);
                    int const imp2 = impRes.createdTabIds.value(1, -1);
                    int const bgNeverUsed = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://aac-bg.ravel.test"), false);

                    int const used1 = tabMgr->createTab(QStringLiteral("https://zzz-oldest.ravel.test"), false, -1, true);
                    int const used2 = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://mmm-middle.ravel.test"), false);
                    int const used3 = tabMgr->createTab(QStringLiteral("https://ttt-second.ravel.test"), false, -1, true);
                    int const used4 = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://nnn-newest.ravel.test"), false);

                    tabMgr->activateTab(used1);
                    tabMgr->activateTab(used2);
                    tabMgr->activateTab(used3);
                    tabMgr->activateTab(used4);
                    pumpFor(60);

                    auto extractTabIds = [](QVariantList const& list) {
                        QStringList out;
                        for (QVariant const& v : list) {
                            QVariantMap const m = v.toMap();
                            if (m.value(QStringLiteral("kind")).toString() == QStringLiteral("tab"))
                                out.append(m.value(QStringLiteral("id")).toString());
                        }
                        return out;
                    };
                    auto extractTabIdsFromItems = [](QVector<Ravel::PaletteItemResult> const& items) {
                        QStringList out;
                        for (Ravel::PaletteItemResult const& it : items) {
                            if (it.kind == QStringLiteral("tab"))
                                out.append(it.id);
                        }
                        return out;
                    };

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    pumpFor(120);
                    QStringList const order1 = extractTabIds(paletteObj->property("results").toList());
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    pumpFor(120);
                    QStringList const order2 = extractTabIds(paletteObj->property("results").toList());
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);

                    QString const sessPath = verifyConfigSandboxDir->filePath(QStringLiteral("palette-restart-session.json"));
                    tabMgr->setSessionPathForTesting(sessPath);
                    bool const savedOk = tabMgr->saveSessionNow();
                    tabMgr->setSessionPathForTesting(QString());

                    Ravel::TabManager reloadedMgr;
                    reloadedMgr.setConfigForTesting(config);
                    reloadedMgr.setSessionPathForTesting(sessPath);
                    bool const loadedOk = reloadedMgr.loadSession(/*deferAllTabs=*/true);
                    Ravel::PaletteProvider reloadedProv(/*standaloneForTesting=*/true);
                    reloadedProv.bind(&reloadedMgr, config);
                    QStringList const orderReload = extractTabIdsFromItems(reloadedProv.searchItems(QString(), QStringLiteral("tabs"), 40));

                    QStringList const wantTop4 = {
                        QStringLiteral("tab:%1").arg(used4),
                        QStringLiteral("tab:%1").arg(used3),
                        QStringLiteral("tab:%1").arg(used2),
                        QStringLiteral("tab:%1").arg(used1),
                    };
                    auto checkOrder = [&](QStringList const& ids) -> bool {
                        if (ids.size() < 7)
                            return false;
                        if (ids.mid(0, 4) != wantTop4)
                            return false;
                        int const iImp1 = ids.indexOf(QStringLiteral("tab:%1").arg(imp1));
                        int const iImp2 = ids.indexOf(QStringLiteral("tab:%1").arg(imp2));
                        int const iBg = ids.indexOf(QStringLiteral("tab:%1").arg(bgNeverUsed));
                        int const iUsedAlpha = ids.indexOf(QStringLiteral("tab:%1").arg(tabAlpha));
                        int const iUsedBeta = ids.indexOf(QStringLiteral("tab:%1").arg(tabBeta));
                        int const iUsedGamma = ids.indexOf(QStringLiteral("tab:%1").arg(tabGamma));
                        int const maxUsedIdx = std::max({ iUsedAlpha, iUsedBeta, iUsedGamma, 3 });
                        return iImp1 > maxUsedIdx && iImp2 > iImp1 && iBg > iImp2;
                    };

                    bool const topOk1 = checkOrder(order1);
                    bool const sameOpen2 = (order2 == order1);
                    bool const sameReload = (orderReload == order1) && checkOrder(orderReload);
                    reportStep(
                        QStringLiteral("8.empty-query-order-and-restart"),
                        savedOk && loadedOk && topOk1 && sameOpen2 && sameReload,
                        QStringLiteral("saved=%1 loaded=%2 topOk=%3 sameOpen2=%4 sameReload=%5 open1=[%6] reload=[%7]")
                            .arg(savedOk).arg(loadedOk).arg(topOk1).arg(sameOpen2).arg(sameReload)
                            .arg(order1.mid(0, 8).join(QLatin1Char(',')))
                            .arg(orderReload.mid(0, 8).join(QLatin1Char(','))));
                }

                // ---- Step 9 (RAV-135): Ctrl+K (and rebound shortcut) and Ctrl+H toggle closed as well as open; Esc still closes ----
                {
                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    auto* histPop = rootObj->findChild<QObject*>(QStringLiteral("historyPopover"));
                    auto* histInput = histPop ? histPop->findChild<QQuickItem*>(QStringLiteral("historySearchInput")) : nullptr;
                    QString const prevPalShortcut = config->paletteShortcut();

                    if (quickWin)
                        quickWin->requestActivate();
                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    if (histPop)
                        QMetaObject::invokeMethod(histPop, "closeHistory");
                    config->setPaletteProvider(QStringLiteral("builtin"));
                    config->setPaletteShortcut(QStringLiteral("Ctrl+K"));
                    config->flushPendingWrites();
                    pumpFor(80);

                    sendKeyTo(quickWin, Qt::Key_K, Qt::ControlModifier, QStringLiteral("k"));
                    bool const kOpened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_K, Qt::ControlModifier, QStringLiteral("k"));
                    bool const kClosed = waitFor([&]() {
                        return !paletteObj->property("isOpen").toBool() && !paletteObj->property("visible").toBool();
                    }, 1500);

                    config->setPaletteShortcut(QStringLiteral("Ctrl+Space"));
                    config->flushPendingWrites();
                    pumpFor(80);
                    sendKeyTo(quickWin, Qt::Key_Space, Qt::ControlModifier, QStringLiteral(" "));
                    bool const spOpened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Space, Qt::ControlModifier, QStringLiteral(" "));
                    bool const spClosed = waitFor([&]() {
                        return !paletteObj->property("isOpen").toBool() && !paletteObj->property("visible").toBool();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Space, Qt::ControlModifier, QStringLiteral(" "));
                    bool const spReopened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Escape);
                    bool const palEscClosed = waitFor([&]() {
                        return !paletteObj->property("isOpen").toBool() && !paletteObj->property("visible").toBool();
                    }, 1500);

                    config->setPaletteShortcut(prevPalShortcut);
                    config->flushPendingWrites();
                    pumpFor(80);

                    sendKeyTo(quickWin, Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hOpened = histPop && waitFor([&]() {
                        return histPop->property("isOpen").toBool() && histInput && histInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hClosed = histPop && waitFor([&]() {
                        return !histPop->property("isOpen").toBool() && !histPop->property("visible").toBool();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_H, Qt::ControlModifier, QStringLiteral("h"));
                    bool const hReopened = histPop && waitFor([&]() {
                        return histPop->property("isOpen").toBool() && histInput && histInput->hasActiveFocus();
                    }, 1500);
                    sendKeyTo(quickWin, Qt::Key_Escape);
                    bool const hEscClosed = histPop && waitFor([&]() {
                        return !histPop->property("isOpen").toBool() && !histPop->property("visible").toBool();
                    }, 1500);

                    bool const step9Ok = kOpened && kClosed && spOpened && spClosed && spReopened
                        && palEscClosed && hOpened && hClosed && hReopened && hEscClosed;
                    reportStep(
                        QStringLiteral("9.shortcut-toggle-palette-and-history"),
                        step9Ok,
                        QStringLiteral("ctrlK=%1/%2 ctrlSpace=%3/%4 palEsc=%5/%6 ctrlH=%7/%8 histEsc=%9/%10")
                            .arg(kOpened).arg(kClosed).arg(spOpened).arg(spClosed)
                            .arg(spReopened).arg(palEscClosed)
                            .arg(hOpened).arg(hClosed).arg(hReopened).arg(hEscClosed));
                }

                // ---- Step 10 (RAV-135): Search box y stays fixed across all 6 views and 0 / 1 / full results ----
                {
                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    if (quickWin)
                        quickWin->requestActivate();
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    QStringList fails;

                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    bool const opened = waitFor([&]() {
                        return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus();
                    }, 1500);
                    pumpFor(260);

                    double const baseY = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                    int const fullCount = paletteObj->property("results").toList().size();
                    if (!opened || !palInput || fullCount < 8)
                        fails << QStringLiteral("init(opened=%1,fullCount=%2)").arg(opened).arg(fullCount);

                    // Cycle through all 6 views via Tab: all -> tab -> space -> action -> history -> archive -> all
                    QStringList const wantScopes = {
                        QStringLiteral("tab"),
                        QStringLiteral("space"),
                        QStringLiteral("action"),
                        QStringLiteral("history"),
                        QStringLiteral("archive"),
                        QStringLiteral("all"),
                    };
                    int archiveCount = -1;
                    for (QString const& wantScope : wantScopes) {
                        sendKeyTo(palInput, Qt::Key_Tab);
                        pumpFor(220);
                        QString const gotScope = paletteObj->property("activeScope").toString();
                        double const y = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                        int const cnt = paletteObj->property("results").toList().size();
                        if (wantScope == QStringLiteral("archive"))
                            archiveCount = cnt;
                        if (gotScope != wantScope || std::abs(y - baseY) >= 0.5)
                            fails << QStringLiteral("scope=%1(got=%2,count=%3,y=%4,base=%5)")
                                .arg(wantScope, gotScope).arg(cnt).arg(y, 0, 'f', 1).arg(baseY, 0, 'f', 1);
                    }
                    if (archiveCount != 0)
                        fails << QStringLiteral("expected-0-archive-results(got=%1)").arg(archiveCount);

                    // Explicit 1-result check (web search fallback row)
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("zzzz-no-match-rav135")));
                    pumpFor(220);
                    int const oneCount = paletteObj->property("results").toList().size();
                    double const oneY = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                    if (oneCount != 1 || std::abs(oneY - baseY) >= 0.5)
                        fails << QStringLiteral("one-result(count=%1,y=%2,base=%3)").arg(oneCount).arg(oneY, 0, 'f', 1).arg(baseY, 0, 'f', 1);

                    // Explicit back-to-full-results check
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QString()));
                    pumpFor(220);
                    int const backFullCount = paletteObj->property("results").toList().size();
                    double const backFullY = palInput ? palInput->mapToScene(QPointF(0, 0)).y() : -1.0;
                    if (backFullCount < 8 || std::abs(backFullY - baseY) >= 0.5)
                        fails << QStringLiteral("full-result(count=%1,y=%2,base=%3)").arg(backFullCount).arg(backFullY, 0, 'f', 1).arg(baseY, 0, 'f', 1);

                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    pumpFor(120);

                    reportStep(
                        QStringLiteral("10.search-box-fixed-y"),
                        fails.isEmpty(),
                        fails.isEmpty()
                            ? QStringLiteral("baseY=%1 fixed across 6 views + 0/1/%2 results").arg(baseY, 0, 'f', 1).arg(fullCount)
                            : fails.join(QStringLiteral("; ")));
                }

                // ---- Step 11 (RAV-136): Fixed 38 px icon column, no pills, state icons, asleep dimming, Space dots, tooltips, selected second line ----
                {
                    auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                    auto* palList = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteList"));
                    auto* palInput = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteInput"));
                    auto* themeObj = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("Theme"));
                    auto* tipHost = paletteObj->findChild<QObject*>(QStringLiteral("ravelToolTipHost"));
                    auto* sharedTip = tipHost ? tipHost->property("sharedToolTip").value<QObject*>() : nullptr;
                    auto* historyStore = Ravel::HistoryStore::instance();
                    QStringList fails;

                    auto findVisualIn = [](QQuickItem* root, QString const& objectName) -> QQuickItem* {
                        if (!root)
                            return nullptr;
                        if (root->objectName() == objectName)
                            return root;
                        std::vector<QQuickItem*> stack;
                        stack.push_back(root);
                        while (!stack.empty()) {
                            QQuickItem* cur = stack.back();
                            stack.pop_back();
                            for (QQuickItem* child : cur->childItems()) {
                                if (!child)
                                    continue;
                                if (child->objectName() == objectName)
                                    return child;
                                stack.push_back(child);
                            }
                        }
                        return nullptr;
                    };

                    auto findRowById = [&](QString const& targetId) -> QQuickItem* {
                        if (!palList)
                            return nullptr;
                        QVariantList const res = paletteObj->property("results").toList();
                        for (int i = 0; i < res.size(); ++i) {
                            if (res.at(i).toMap().value(QStringLiteral("id")).toString() != targetId)
                                continue;
                            QMetaObject::invokeMethod(palList, "positionViewAtIndex", Q_ARG(int, i), Q_ARG(int, 1 /*Contain*/));
                            QMetaObject::invokeMethod(palList, "forceLayout");
                            pumpFor(40);
                            QQuickItem* row = nullptr;
                            QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, i));
                            return row;
                        }
                        return nullptr;
                    };

                    auto rowIndexById = [&](QString const& targetId) -> int {
                        QVariantList const res = paletteObj->property("results").toList();
                        for (int i = 0; i < res.size(); ++i) {
                            if (res.at(i).toMap().value(QStringLiteral("id")).toString() == targetId)
                                return i;
                        }
                        return -1;
                    };

                    auto hasVisiblePill = [](QQuickItem* row) -> QString {
                        if (!row)
                            return QStringLiteral("missing-row");
                        static QSet<QString> const kPillWords = {
                            QStringLiteral("Pinned"),
                            QStringLiteral("Essential"),
                            QStringLiteral("Unloaded"),
                            QStringLiteral("Frozen"),
                            QStringLiteral("History"),
                            QStringLiteral("Archived"),
                        };
                        std::vector<QQuickItem*> stack;
                        stack.push_back(row);
                        while (!stack.empty()) {
                            QQuickItem* cur = stack.back();
                            stack.pop_back();
                            if (cur != row && (!cur->isVisible() || cur->opacity() <= 0.01))
                                continue;
                            QString const cls = QString::fromLatin1(cur->metaObject()->className());
                            if (cls.contains(QLatin1String("Rectangle"))
                                && cur->objectName() != QLatin1String("paletteRowFavicon")
                                && cur->objectName() != QLatin1String("paletteSpaceDot")) {
                                double const r = cur->property("radius").toDouble();
                                double const h = cur->height();
                                if (r >= 8.0 && h >= 16.0 && h <= 24.0)
                                    return QStringLiteral("pill-rect(r=%1,h=%2,w=%3)").arg(r).arg(h).arg(cur->width());
                            }
                            if (cls.contains(QLatin1String("Text"))
                                && cur->objectName() != QLatin1String("paletteRowTitle")
                                && cur->objectName() != QLatin1String("paletteRowSubtitleBase")
                                && cur->objectName() != QLatin1String("paletteRowSubtitleMeanings")) {
                                QString const txt = cur->property("text").toString().trimmed();
                                if (kPillWords.contains(txt))
                                    return QStringLiteral("pill-text(%1)").arg(txt);
                            }
                            for (QQuickItem* ch : cur->childItems()) {
                                if (ch)
                                    stack.push_back(ch);
                            }
                        }
                        return {};
                    };

                    auto colorClose = [](QColor const& a, QColor const& b) -> bool {
                        return a.isValid() && b.isValid()
                            && std::abs(a.red() - b.red()) <= 3
                            && std::abs(a.green() - b.green()) <= 3
                            && std::abs(a.blue() - b.blue()) <= 3
                            && std::abs(a.alpha() - b.alpha()) <= 8;
                    };

                    auto checkSlotA11y = [&](QQuickItem* slot, QString const& wantName, QString const& tag) {
                        if (!slot) {
                            fails << QStringLiteral("a11yMissingSlot-%1").arg(tag);
                            return;
                        }
                        QObject* attached = nullptr;
                        for (QObject* ch : slot->children()) {
                            if (ch && QString::fromLatin1(ch->metaObject()->className()).contains(QLatin1String("AccessibleAttached"))) {
                                attached = ch;
                                break;
                            }
                        }
                        if (!attached) {
                            fails << QStringLiteral("a11yNoAttached-%1").arg(tag);
                            return;
                        }
                        QString const gotName = attached->property("name").toString();
                        int const gotRole = attached->property("role").toInt();
                        bool const gotIgnored = attached->property("ignored").toBool();
                        if (wantName.isEmpty()) {
                            if (!gotIgnored || !gotName.isEmpty())
                                fails << QStringLiteral("a11yShouldIgnore-%1(ign=%2,name='%3')").arg(tag).arg(gotIgnored).arg(gotName);
                            return;
                        }
                        if (gotIgnored || gotName != wantName || gotRole != static_cast<int>(QAccessible::Graphic)) {
                            fails << QStringLiteral("a11ySlot-%1(ign=%2,role=%3,got='%4',want='%5')")
                                .arg(tag).arg(gotIgnored).arg(gotRole).arg(gotName, wantName);
                        }
                        if (auto* iface = QAccessible::queryAccessibleInterface(slot)) {
                            QString const ifName = iface->text(QAccessible::Name);
                            if (ifName != wantName || iface->role() != QAccessible::Graphic) {
                                fails << QStringLiteral("a11yIface-%1(role=%2,got='%3',want='%4')")
                                    .arg(tag).arg(static_cast<int>(iface->role())).arg(ifName, wantName);
                            }
                        }
                    };

                    // Seed deterministic fixtures across default Space and Work (#9ECE6A).
                    auto const* defWs = tabMgr->workspaceById(QStringLiteral("default"));
                    QString const defWsName = defWs ? defWs->name : QStringLiteral("Personal");
                    QColor const defWsAccent = (defWs && defWs->accent.isValid()) ? defWs->accent : QColor(QStringLiteral("#7AA2F7"));
                    QColor const workAccent(QStringLiteral("#9ECE6A"));

                    int const tabCur = tabMgr->createTab(QStringLiteral("https://rav136-current.ravel.test"), true, -1, true);
                    int const tabPin = tabMgr->createTab(QStringLiteral("https://rav136-pinned.ravel.test"), false, -1, true);
                    tabMgr->setTabPinned(tabPin, true);
                    int const tabEss = tabMgr->createTab(QStringLiteral("https://rav136-essential.ravel.test"), false, -1, true);
                    tabMgr->setTabEssential(tabEss, true);
                    int const tabUnl = tabMgr->createTab(QStringLiteral("https://rav136-unloaded.ravel.test"), false, -1, true);
                    int const tabFrzPin = tabMgr->createTab(QStringLiteral("https://rav136-frozenpin.ravel.test"), false, -1, true);
                    tabMgr->setTabPinned(tabFrzPin, true);
                    int const tabWork = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://rav136-work.ravel.test"), false);
                    int const tabArchSrc = tabMgr->createTabInWorkspace(workWsId, QStringLiteral("https://rav136-archived.ravel.test"), false);
                    tabMgr->setTabLastActiveMsForTesting(tabArchSrc, 1);
                    int const archivedMade = tabMgr->runAutoArchivePass(1000LL * 60 * 60 * 48);
                    QString const archListId = [&]() {
                        for (QVariant const& v : tabMgr->archivedTabs()) {
                            QVariantMap const m = v.toMap();
                            if (m.value(QStringLiteral("url")).toString().contains(QLatin1String("rav136-archived")))
                                return QStringLiteral("archive:%1").arg(m.value(QStringLiteral("archiveId")).toString());
                        }
                        return QString();
                    }();
                    if (archivedMade < 1 || archListId.isEmpty())
                        fails << QStringLiteral("seed-archive-failed");

                    QString const histUrl = QStringLiteral("https://rav136-history.ravel.test/guide");
                    if (historyStore)
                        historyStore->recordVisit(histUrl, QStringLiteral("RAV136 History Guide"), {}, QStringLiteral("default"), QDateTime::currentMSecsSinceEpoch());
                    QString const histId = QStringLiteral("history:%1").arg(Ravel::HistoryStore::stableIdForUrl(histUrl));
                    provider->setHistoryStoreForTesting(historyStore);

                    // How long the list and its tips may take is part of what is checked here, so those limits stay short.
                    // They only leave out the time this program got no CPU (RAV-240).
                    auto waitOwn = [](auto&& pred, qint64 limitMs) -> bool {
                        UnstarvedTimer t;
                        do {
                            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
                            if (pred())
                                return true;
                            QThread::msleep(5);
                        } while (t.elapsed() < limitMs);
                        return false;
                    };

                    // Make sure tabs are ordered with our seeded tabs at the top (oldest first -> newest last).
                    tabMgr->activateTab(tabWork);
                    tabMgr->activateTab(tabFrzPin);
                    tabMgr->activateTab(tabUnl);
                    tabMgr->activateTab(tabEss);
                    tabMgr->activateTab(tabPin);
                    tabMgr->activateTab(tabCur);
                    // These sites exist nowhere, so each page ends on the "can't reach" page. Wait until all of
                    // them have: while they load, what the rows say and where they are can still change, and a row
                    // that moves between finding it and pointing at it isn't what this step checks (RAV-240).
                    bool const pagesSettled = waitFor([&]() {
                        for (int const id : { tabCur, tabPin, tabEss, tabUnl, tabFrzPin, tabWork }) {
                            auto* view = tabMgr->webViewForTab(id);
                            if (!view || view->isLoading() || !showsErrorPage(view))
                                return false;
                        }
                        return true;
                    }, 30000);
                    if (!pagesSettled)
                        fails << QStringLiteral("pages-still-loading-after-30s");
                    // Put unloaded and frozen-pinned tabs to sleep AFTER activating for MRU ordering,
                    // because activateTab wakes the tab.
                    tabMgr->unloadTab(tabUnl);
                    tabMgr->setTabLifecycleState(tabFrzPin, Ravel::LifecycleState::Frozen);
                    pumpFor(80);

                    // Open All view with an empty query? Limit is 40, so we filter with "rav136" for All view so tab+history+archive all appear together cleanly!
                    if (quickWin)
                        quickWin->requestActivate();
                    QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                    waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                    pumpFor(220);
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("rav136")));
                    UnstarvedTimer const sinceFirstQuery;
                    waitOwn([&]() { return sinceFirstQuery.elapsed() >= 220; }, 1000);

                    QString const idCur = QStringLiteral("tab:%1").arg(tabCur);
                    QString const idPin = QStringLiteral("tab:%1").arg(tabPin);
                    QString const idEss = QStringLiteral("tab:%1").arg(tabEss);
                    QString const idUnl = QStringLiteral("tab:%1").arg(tabUnl);
                    QString const idFrzPin = QStringLiteral("tab:%1").arg(tabFrzPin);
                    QString const idWork = QStringLiteral("tab:%1").arg(tabWork);

                    struct RowExpect {
                        QString id;
                        QString label;
                        bool expectIcon;
                        QString expectGlyph;
                        QString expectTip;
                        QColor expectDotColor;
                        bool expectAsleep;
                        QString expectSelMeaning;
                    };
                    QVector<RowExpect> const allExpects = {
                        { idCur,    QStringLiteral("current"),     false, QString(),                  QString(),                                                    defWsAccent, false, QStringLiteral("In %1").arg(defWsName) },
                        { idPin,    QStringLiteral("pinned"),      true,  QStringLiteral("pin"),      QStringLiteral("Pinned"),                                     defWsAccent, false, QStringLiteral("Pinned \u00B7 In %1").arg(defWsName) },
                        { idEss,    QStringLiteral("essential"),   true,  QStringLiteral("star"),     QStringLiteral("Essential \u00B7 kept at the top in every Space"), defWsAccent, false, QStringLiteral("Essential \u00B7 In %1").arg(defWsName) },
                        { idUnl,    QStringLiteral("unloaded"),    false, QString(),                  QString(),                                                    defWsAccent, true,  QStringLiteral("Asleep \u00B7 In %1").arg(defWsName) },
                        { idFrzPin, QStringLiteral("frozen-pin"),  true,  QStringLiteral("pin"),      QStringLiteral("Pinned \u00B7 asleep, wakes when you open it"), defWsAccent, true, QStringLiteral("Pinned \u00B7 Asleep \u00B7 In %1").arg(defWsName) },
                        { idWork,   QStringLiteral("work"),        false, QString(),                  QString(),                                                    workAccent,  false, QStringLiteral("In Work") },
                        { histId,   QStringLiteral("history-all"), true,  QStringLiteral("history"),  QStringLiteral("From your history"),                          defWsAccent, false, QStringLiteral("From your history \u00B7 In %1").arg(defWsName) },
                        { archListId, QStringLiteral("archive-all"), true, QStringLiteral("archive"), QStringLiteral("Archived"),                                   workAccent,  false, QStringLiteral("Archived \u00B7 In Work") },
                    };

                    // Keep selection at row 0 (current) first so all other rows are unselected for asleep dimming checks.
                    double refColX = -1.0;
                    QColor const textPri = themeObj ? themeObj->property("textPrimary").value<QColor>() : QColor();
                    QColor const textSec = themeObj ? themeObj->property("textSecondary").value<QColor>() : QColor();
                    QColor const textAct = themeObj ? themeObj->property("textActive").value<QColor>() : QColor();

                    for (RowExpect const& exp : allExpects) {
                        QQuickItem* row = findRowById(exp.id);
                        if (!row) {
                            fails << QStringLiteral("missing-row-%1(%2)").arg(exp.label, exp.id);
                            continue;
                        }
                        if (std::abs(row->height() - 44.0) >= 0.5)
                            fails << QStringLiteral("rowH-%1=%2").arg(exp.label).arg(row->height());
                        auto* col = findVisualIn(row, QStringLiteral("paletteIconColumn"));
                        auto* stSlot = findVisualIn(row, QStringLiteral("paletteStateSlot"));
                        auto* spSlot = findVisualIn(row, QStringLiteral("paletteSpaceSlot"));
                        auto* stIcon = findVisualIn(row, QStringLiteral("paletteStateIcon"));
                        auto* spDot = findVisualIn(row, QStringLiteral("paletteSpaceDot"));
                        auto* favBox = findVisualIn(row, QStringLiteral("paletteRowFavicon"));
                        auto* titleItem = findVisualIn(row, QStringLiteral("paletteRowTitle"));
                        if (!col || !stSlot || !spSlot || !stIcon || !spDot || !favBox || !titleItem) {
                            fails << QStringLiteral("missing-parts-%1").arg(exp.label);
                            continue;
                        }
                        double const colX = col->mapToScene(QPointF(0, 0)).x();
                        if (refColX < 0.0)
                            refColX = colX;
                        if (std::abs(colX - refColX) > 0.5)
                            fails << QStringLiteral("colX-%1=%2!=%3").arg(exp.label).arg(colX, 0, 'f', 2).arg(refColX, 0, 'f', 2);
                        if (std::abs(col->width() - 38.0) > 0.5 || std::abs(stSlot->width() - 16.0) > 0.5
                            || std::abs(spSlot->width() - 16.0) > 0.5
                            || std::abs((spSlot->x() - (stSlot->x() + stSlot->width())) - 6.0) > 0.5) {
                            fails << QStringLiteral("colGeom-%1(w=%2,s1=%3,s2=%4,gap=%5)")
                                .arg(exp.label).arg(col->width()).arg(stSlot->width()).arg(spSlot->width())
                                .arg(spSlot->x() - (stSlot->x() + stSlot->width()));
                        }

                        QString const pillHit = hasVisiblePill(row);
                        if (!pillHit.isEmpty())
                            fails << QStringLiteral("pill-%1:%2").arg(exp.label, pillHit);

                        if (stIcon->isVisible() != exp.expectIcon) {
                            fails << QStringLiteral("iconVis-%1=%2!=%3").arg(exp.label).arg(stIcon->isVisible()).arg(exp.expectIcon);
                        } else if (exp.expectIcon) {
                            QString const resolved = stIcon->property("resolvedName").toString();
                            if (resolved != exp.expectGlyph)
                                fails << QStringLiteral("iconName-%1=%2!=%3").arg(exp.label, resolved, exp.expectGlyph);
                            if (stIcon->property("opticalSize").toInt() != 14
                                || std::abs(stIcon->property("strokeWeight").toDouble() - 1.9) > 0.05) {
                                fails << QStringLiteral("iconSizeStroke-%1").arg(exp.label);
                            }
                        }

                        if (!spDot->isVisible() || !colorClose(spDot->property("color").value<QColor>(), exp.expectDotColor)) {
                            fails << QStringLiteral("dot-%1(vis=%2,got=%3,want=%4)")
                                .arg(exp.label).arg(spDot->isVisible())
                                .arg(spDot->property("color").value<QColor>().name(), exp.expectDotColor.name());
                        }

                        QString const gotStTip = stSlot->property("tooltipText").toString();
                        if (gotStTip != exp.expectTip)
                            fails << QStringLiteral("stTip-%1='%2'!='%3'").arg(exp.label, gotStTip, exp.expectTip);

                        QString const wantSpTip = QStringLiteral("In %1").arg(exp.expectDotColor == workAccent ? QStringLiteral("Work") : defWsName);
                        if (spSlot->property("tooltipText").toString() != wantSpTip)
                            fails << QStringLiteral("spTip-%1='%2'!='%3'").arg(exp.label, spSlot->property("tooltipText").toString(), wantSpTip);

                        checkSlotA11y(stSlot, exp.expectTip, QStringLiteral("state-%1").arg(exp.label));
                        checkSlotA11y(spSlot, wantSpTip, QStringLiteral("space-%1").arg(exp.label));

                        bool const isRowSel = row->property("isSelected").toBool();
                        if (!isRowSel) {
                            if (exp.expectAsleep) {
                                if (favBox->opacity() >= 0.6)
                                    fails << QStringLiteral("asleepFavDim-%1=%2").arg(exp.label).arg(favBox->opacity());
                                if (textSec.isValid() && !colorClose(titleItem->property("color").value<QColor>(), textSec))
                                    fails << QStringLiteral("asleepTitleDim-%1").arg(exp.label);
                            } else {
                                if (favBox->opacity() < 0.99)
                                    fails << QStringLiteral("awakeFavOp-%1=%2").arg(exp.label).arg(favBox->opacity());
                                if (textPri.isValid() && !colorClose(titleItem->property("color").value<QColor>(), textPri))
                                    fails << QStringLiteral("awakeTitleColor-%1").arg(exp.label);
                            }
                            auto* meaningItem = findVisualIn(row, QStringLiteral("paletteRowSubtitleMeanings"));
                            if (meaningItem && meaningItem->isVisible())
                                fails << QStringLiteral("unselectedMeaningsVisible-%1").arg(exp.label);
                        }
                    }

                    // Selected row second line + asleep undim when selected.
                    for (RowExpect const& exp : allExpects) {
                        int const idx = rowIndexById(exp.id);
                        if (idx < 0)
                            continue;
                        paletteObj->setProperty("selectedIndex", idx);
                        pumpFor(40);
                        QQuickItem* row = findRowById(exp.id);
                        if (!row)
                            continue;
                        QString const gotMeaning = row->property("selectedMeaningsText").toString();
                        if (gotMeaning != exp.expectSelMeaning)
                            fails << QStringLiteral("selMeaning-%1='%2'!='%3'").arg(exp.label, gotMeaning, exp.expectSelMeaning);
                        QString const gotFull = row->property("fullSubtitleText").toString();
                        if (!gotFull.contains(exp.expectSelMeaning))
                            fails << QStringLiteral("selFullSub-%1='%2'").arg(exp.label, gotFull);
                        if (exp.expectAsleep) {
                            auto* favBox = findVisualIn(row, QStringLiteral("paletteRowFavicon"));
                            auto* titleItem = findVisualIn(row, QStringLiteral("paletteRowTitle"));
                            if (favBox && favBox->opacity() < 0.99)
                                fails << QStringLiteral("selAsleepUndimFav-%1=%2").arg(exp.label).arg(favBox->opacity());
                            if (titleItem && textAct.isValid() && !colorClose(titleItem->property("color").value<QColor>(), textAct))
                                fails << QStringLiteral("selAsleepUndimTitle-%1").arg(exp.label);
                        }
                    }

                    // Live shared ToolTip popup checks on pinned, asleep-pinned, essential state slots, and Work dot.
                    if (quickWin && sharedTip) {
                        auto movePtr = [&](QPointF p) {
                            QMouseEvent mv(QEvent::MouseMove, p, p, quickWin->mapToGlobal(p), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(quickWin, &mv);
                            QHoverEvent hv(QEvent::HoverMove, p, p, p, Qt::NoModifier);
                            QCoreApplication::sendEvent(quickWin, &hv);
                        };
                        auto tipVisible = [&]() { return sharedTip->property("visible").toBool(); };
                        auto tipText = [&]() -> QString {
                            auto* tipContent = qobject_cast<QQuickItem*>(sharedTip->property("contentItem").value<QObject*>());
                            auto* tipLabel = findVisualIn(tipContent, QStringLiteral("ravelToolTipLabel"));
                            return tipLabel ? tipLabel->property("text").toString() : QString();
                        };
                        constexpr qint64 kTipGoneMs = 120;
                        qint64 slowestTipMs = 0;
                        qint64 slowestGoneMs = 0;
                        auto hoverSlotAndCheckTip = [&](QString const& targetId, QString const& slotName, QString const& wantText, QString const& tag) {
                            movePtr(QPointF(4.0, 4.0));
                            pumpFor(40);
                            // The tip of the slot before must be gone first, and soon; then the next one to show
                            // is this slot's own.
                            UnstarvedTimer sinceLeft;
                            bool const gone = waitOwn([&]() { return !tipVisible(); }, kTipGoneMs);
                            slowestGoneMs = qMax(slowestGoneMs, sinceLeft.elapsed());
                            if (!gone)
                                fails << QStringLiteral("tipStays-%1('%2')").arg(tag, tipText());
                            QQuickItem* row = findRowById(targetId);
                            QQuickItem* slot = findVisualIn(row, slotName);
                            if (!row || !slot) {
                                fails << QStringLiteral("tipMissingSlot-%1").arg(tag);
                                return;
                            }
                            QPointF const pt = slot->mapToScene(QPointF(slot->width() / 2.0, slot->height() / 2.0));
                            // Move twice by >= 2 px so RAV-135's real-movement hover gate arms cleanly.
                            movePtr(pt + QPointF(-4.0, 0.0));
                            pumpFor(20);
                            movePtr(pt);
                            UnstarvedTimer sinceHover;
                            bool const shown = waitOwn(tipVisible, 900);
                            slowestTipMs = qMax(slowestTipMs, sinceHover.elapsed());
                            waitOwn([&]() { return tipText() == wantText; }, 30);
                            QString const gotText = tipText();
                            if (!shown || gotText != wantText)
                                fails << QStringLiteral("liveTip-%1(shown=%2,got='%3',want='%4')").arg(tag).arg(shown).arg(gotText, wantText);
                        };
                        hoverSlotAndCheckTip(idPin, QStringLiteral("paletteStateSlot"), QStringLiteral("Pinned"), QStringLiteral("pinned"));
                        hoverSlotAndCheckTip(idFrzPin, QStringLiteral("paletteStateSlot"), QStringLiteral("Pinned \u00B7 asleep, wakes when you open it"), QStringLiteral("frozen-pin"));
                        hoverSlotAndCheckTip(idEss, QStringLiteral("paletteStateSlot"), QStringLiteral("Essential \u00B7 kept at the top in every Space"), QStringLiteral("essential"));
                        hoverSlotAndCheckTip(idWork, QStringLiteral("paletteSpaceSlot"), QStringLiteral("In Work"), QStringLiteral("work-dot"));
                        movePtr(QPointF(4.0, 4.0));
                        pumpFor(40);

                        std::cout << "  11 tips: shown within " << slowestTipMs << " ms, gone within " << slowestGoneMs << " ms\n";

                        // Nit (a): Pointer resting inside row 3's Space slot on open keeps sel=0; a 3 px wiggle inside the slot selects row 3 and shows its tooltip.
                        int const wiggleTargetIdx = 3;
                        QMetaObject::invokeMethod(palList, "positionViewAtBeginning");
                        QMetaObject::invokeMethod(palList, "forceLayout");
                        pumpFor(40);
                        QQuickItem* wRow = nullptr;
                        QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, wRow), Q_ARG(int, wiggleTargetIdx));
                        QQuickItem* wSlot = findVisualIn(wRow, QStringLiteral("paletteSpaceSlot"));
                        if (wRow && wSlot) {
                            QPointF const wPt = wSlot->mapToScene(QPointF(wSlot->width() / 2.0, wSlot->height() / 2.0));
                            QMetaObject::invokeMethod(paletteObj, "closePalette");
                            waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                            pumpFor(80);
                            movePtr(wPt);
                            pumpFor(40);
                            QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                            waitFor([&]() { return paletteObj->property("isOpen").toBool() && palInput && palInput->hasActiveFocus(); }, 1500);
                            pumpFor(180);
                            QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("rav136")));
                            UnstarvedTimer const sinceQuery;
                            waitOwn([&]() { return sinceQuery.elapsed() >= 240; }, 1000);
                            if (paletteObj->property("selectedIndex").toInt() != 0)
                                fails << QStringLiteral("slotWiggle-rest-sel=%1").arg(paletteObj->property("selectedIndex").toInt());
                            QQuickItem* liveRow = nullptr;
                            QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, liveRow), Q_ARG(int, wiggleTargetIdx));
                            QQuickItem* liveSlot = findVisualIn(liveRow, QStringLiteral("paletteSpaceSlot"));
                            if (!liveSlot) {
                                fails << QStringLiteral("slotWiggle-rest-missing-liveSlot");
                            } else if (liveSlot->property("slotHovered").toBool()) {
                                fails << QStringLiteral("slotWiggle-rest-slotHovered=1");
                            }
                            movePtr(wPt + QPointF(3.0, 0.0));
                            bool const wShown = waitOwn(tipVisible, 900);
                            pumpFor(40);
                            // The tip must be the one of the row that is under the pointer now, not of the row that
                            // was there before the palette closed: the list may have a new order since (RAV-240).
                            liveRow = nullptr;
                            QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, liveRow), Q_ARG(int, wiggleTargetIdx));
                            liveSlot = findVisualIn(liveRow, QStringLiteral("paletteSpaceSlot"));
                            QString const wWantTip = liveSlot ? liveSlot->property("tooltipText").toString() : QStringLiteral("<no row>");
                            QString const wGotTip = tipText();
                            bool const liveHovered = liveSlot ? liveSlot->property("slotHovered").toBool() : false;
                            if (paletteObj->property("selectedIndex").toInt() != wiggleTargetIdx || !liveHovered || !wShown || wGotTip != wWantTip) {
                                QPointF const livePt = liveSlot ? liveSlot->mapToScene(QPointF(liveSlot->width() / 2.0, liveSlot->height() / 2.0)) : QPointF(-1, -1);
                                fails << QStringLiteral("slotWiggle-after(sel=%1!=%2,armed=%3,hasOrigin=%4,origin=%5,%6,wPt=%7,%8,livePt=%9,%10,slotHovered=%11,tipShown=%12,gotTip='%13',wantTip='%14')")
                                    .arg(paletteObj->property("selectedIndex").toInt())
                                    .arg(wiggleTargetIdx)
                                    .arg(paletteObj->property("_hoverArmed").toBool())
                                    .arg(paletteObj->property("_hasHoverOrigin").toBool())
                                    .arg(paletteObj->property("_hoverOriginX").toDouble(), 0, 'f', 1)
                                    .arg(paletteObj->property("_hoverOriginY").toDouble(), 0, 'f', 1)
                                    .arg(wPt.x(), 0, 'f', 1)
                                    .arg(wPt.y(), 0, 'f', 1)
                                    .arg(livePt.x(), 0, 'f', 1)
                                    .arg(livePt.y(), 0, 'f', 1)
                                    .arg(liveHovered)
                                    .arg(wShown)
                                    .arg(wGotTip, wWantTip);
                            }
                            movePtr(QPointF(4.0, 4.0));
                            pumpFor(40);
                        } else {
                            fails << QStringLiteral("slotWiggle-missing-row3");
                        }
                    } else {
                        fails << QStringLiteral("missing-shared-tooltip");
                    }

                    // History view: NO clock icons, column x matches, Space dot stays.
                    QMetaObject::invokeMethod(paletteObj, "enterScope", Q_ARG(QVariant, QStringLiteral("history")));
                    pumpFor(200);
                    if (QQuickItem* hRow = findRowById(histId)) {
                        auto* col = findVisualIn(hRow, QStringLiteral("paletteIconColumn"));
                        auto* stIcon = findVisualIn(hRow, QStringLiteral("paletteStateIcon"));
                        auto* spDot = findVisualIn(hRow, QStringLiteral("paletteSpaceDot"));
                        double const colX = col ? col->mapToScene(QPointF(0, 0)).x() : -1.0;
                        if (std::abs(colX - refColX) > 0.5)
                            fails << QStringLiteral("histScope-colX=%1!=%2").arg(colX).arg(refColX);
                        if (!stIcon || stIcon->isVisible())
                            fails << QStringLiteral("histScope-clock-visible");
                        if (!spDot || !spDot->isVisible())
                            fails << QStringLiteral("histScope-dot-hidden");
                        if (hRow->property("selectedMeaningsText").toString() != QStringLiteral("In %1").arg(defWsName))
                            fails << QStringLiteral("histScope-meaning='%1'").arg(hRow->property("selectedMeaningsText").toString());
                        checkSlotA11y(findVisualIn(hRow, QStringLiteral("paletteStateSlot")), QString(), QStringLiteral("state-histScope"));
                        checkSlotA11y(findVisualIn(hRow, QStringLiteral("paletteSpaceSlot")), QStringLiteral("In %1").arg(defWsName), QStringLiteral("space-histScope"));
                    } else {
                        fails << QStringLiteral("histScope-missing-row");
                    }

                    // Archive view: NO archive icon, column x matches, Space dot stays.
                    QMetaObject::invokeMethod(paletteObj, "enterScope", Q_ARG(QVariant, QStringLiteral("archive")));
                    pumpFor(200);
                    if (QQuickItem* aRow = findRowById(archListId)) {
                        auto* col = findVisualIn(aRow, QStringLiteral("paletteIconColumn"));
                        auto* stIcon = findVisualIn(aRow, QStringLiteral("paletteStateIcon"));
                        auto* spDot = findVisualIn(aRow, QStringLiteral("paletteSpaceDot"));
                        double const colX = col ? col->mapToScene(QPointF(0, 0)).x() : -1.0;
                        if (std::abs(colX - refColX) > 0.5)
                            fails << QStringLiteral("archScope-colX=%1!=%2").arg(colX).arg(refColX);
                        if (!stIcon || stIcon->isVisible())
                            fails << QStringLiteral("archScope-icon-visible");
                        if (!spDot || !spDot->isVisible())
                            fails << QStringLiteral("archScope-dot-hidden");
                        checkSlotA11y(findVisualIn(aRow, QStringLiteral("paletteStateSlot")), QString(), QStringLiteral("state-archScope"));
                        checkSlotA11y(findVisualIn(aRow, QStringLiteral("paletteSpaceSlot")), QStringLiteral("In Work"), QStringLiteral("space-archScope"));
                    } else {
                        fails << QStringLiteral("archScope-missing-row");
                    }

                    // Action row: no icon column, shortcut keycaps visible.
                    QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QString()));
                    QMetaObject::invokeMethod(paletteObj, "enterScope", Q_ARG(QVariant, QStringLiteral("action")));
                    pumpFor(200);
                    if (QQuickItem* actRow = findRowById(QStringLiteral("action:new-tab"))) {
                        auto* col = findVisualIn(actRow, QStringLiteral("paletteIconColumn"));
                        auto* caps = findVisualIn(actRow, QStringLiteral("paletteShortcutKeyCaps"));
                        if (col && col->isVisible())
                            fails << QStringLiteral("action-shows-iconColumn");
                        if (!caps || !caps->isVisible())
                            fails << QStringLiteral("action-hides-keyCaps");
                    } else {
                        fails << QStringLiteral("action-missing-new-tab");
                    }

                    QMetaObject::invokeMethod(paletteObj, "closePalette");
                    waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                    pumpFor(120);

                    reportStep(
                        QStringLiteral("11.rav136-icon-column"),
                        fails.isEmpty(),
                        fails.isEmpty()
                            ? QStringLiteral("colX=%1 aligned across 8 All + History + Archive rows, no pills, icons/dim/dots/tips/secondLine OK").arg(refColX, 0, 'f', 1)
                            : fails.join(QStringLiteral("; ")));
                }

                // ---- Step 12 (RAV-136): Palette and TabHoverPopover resolve Pinned/Essential through the same IconSet entries ----
                {
                    auto* iconSet = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("IconSet"));
                    auto* hoverCard = rootObj->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
                    auto* pinTile = hoverCard ? hoverCard->findChild<QObject*>(QStringLiteral("tabHoverTile_pin")) : nullptr;
                    auto* essTile = hoverCard ? hoverCard->findChild<QObject*>(QStringLiteral("tabHoverTile_essential")) : nullptr;
                    auto* palList = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteList"));
                    QStringList fails;

                    auto findVisualIn = [](QQuickItem* root, QString const& objectName) -> QQuickItem* {
                        if (!root)
                            return nullptr;
                        if (root->objectName() == objectName)
                            return root;
                        std::vector<QQuickItem*> stack;
                        stack.push_back(root);
                        while (!stack.empty()) {
                            QQuickItem* cur = stack.back();
                            stack.pop_back();
                            for (QQuickItem* child : cur->childItems()) {
                                if (!child)
                                    continue;
                                if (child->objectName() == objectName)
                                    return child;
                                stack.push_back(child);
                            }
                        }
                        return nullptr;
                    };

                    auto findRowIconResolved = [&](QString const& targetId) -> QString {
                        if (!palList)
                            return {};
                        QVariantList const res = paletteObj->property("results").toList();
                        for (int i = 0; i < res.size(); ++i) {
                            if (res.at(i).toMap().value(QStringLiteral("id")).toString() != targetId)
                                continue;
                            QMetaObject::invokeMethod(palList, "positionViewAtIndex", Q_ARG(int, i), Q_ARG(int, 1));
                            QMetaObject::invokeMethod(palList, "forceLayout");
                            pumpFor(30);
                            QQuickItem* row = nullptr;
                            QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, i));
                            auto* stIcon = findVisualIn(row, QStringLiteral("paletteStateIcon"));
                            return stIcon ? stIcon->property("resolvedName").toString() : QString();
                        }
                        return {};
                    };

                    int const parityUnpin = tabMgr->createTab(QStringLiteral("https://rav136-parity-unpin.ravel.test"), false, -1, true);
                    int const parityPin = tabMgr->createTab(QStringLiteral("https://rav136-parity-pin.ravel.test"), false, -1, true);
                    tabMgr->setTabPinned(parityPin, true);
                    int const parityEss = tabMgr->createTab(QStringLiteral("https://rav136-parity-ess.ravel.test"), false, -1, true);
                    tabMgr->setTabEssential(parityEss, true);
                    QString const idParityPin = QStringLiteral("tab:%1").arg(parityPin);
                    QString const idParityEss = QStringLiteral("tab:%1").arg(parityEss);

                    if (!iconSet || !hoverCard || !pinTile || !essTile || !palList) {
                        fails << QStringLiteral("missing-singletons-or-tiles");
                    } else {
                        // Ensure hoverCard points to the unpinned tab so pinTile uses IconSet.pinned.
                        hoverCard->setProperty("tabIsPinned", false);
                        Q_UNUSED(parityUnpin);
                        QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                        waitFor([&]() { return paletteObj->property("isOpen").toBool(); }, 1500);
                        QMetaObject::invokeMethod(paletteObj, "setQueryText", Q_ARG(QVariant, QStringLiteral("rav136-parity")));
                        pumpFor(160);

                        if (pinTile->property("iconName").toString() != QStringLiteral("pin")
                            || findRowIconResolved(idParityPin) != QStringLiteral("pin")
                            || essTile->property("iconName").toString() != QStringLiteral("star")
                            || findRowIconResolved(idParityEss) != QStringLiteral("star")) {
                            fails << QStringLiteral("default-mismatch(tilePin=%1,palPin=%2,tileEss=%3,palEss=%4)")
                                .arg(pinTile->property("iconName").toString(), findRowIconResolved(idParityPin),
                                     essTile->property("iconName").toString(), findRowIconResolved(idParityEss));
                        }

                        QMetaObject::invokeMethod(iconSet, "setOverrideForTesting",
                            Q_ARG(QVariant, QStringLiteral("pinned")), Q_ARG(QVariant, QStringLiteral("lock")));
                        QMetaObject::invokeMethod(iconSet, "setOverrideForTesting",
                            Q_ARG(QVariant, QStringLiteral("essential")), Q_ARG(QVariant, QStringLiteral("sparkle")));
                        pumpFor(80);
                        if (pinTile->property("iconName").toString() != QStringLiteral("lock")
                            || findRowIconResolved(idParityPin) != QStringLiteral("lock")
                            || essTile->property("iconName").toString() != QStringLiteral("sparkle")
                            || findRowIconResolved(idParityEss) != QStringLiteral("sparkle")) {
                            fails << QStringLiteral("override-mismatch(tilePin=%1,palPin=%2,tileEss=%3,palEss=%4)")
                                .arg(pinTile->property("iconName").toString(), findRowIconResolved(idParityPin),
                                     essTile->property("iconName").toString(), findRowIconResolved(idParityEss));
                        }

                        QMetaObject::invokeMethod(iconSet, "clearOverridesForTesting");
                        pumpFor(80);
                        if (pinTile->property("iconName").toString() != QStringLiteral("pin")
                            || findRowIconResolved(idParityPin) != QStringLiteral("pin")
                            || essTile->property("iconName").toString() != QStringLiteral("star")
                            || findRowIconResolved(idParityEss) != QStringLiteral("star")) {
                            fails << QStringLiteral("restore-mismatch");
                        }
                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        waitFor([&]() { return !paletteObj->property("visible").toBool(); }, 1500);
                        pumpFor(80);
                    }

                    reportStep(
                        QStringLiteral("12.rav136-icon-map-parity"),
                        fails.isEmpty(),
                        fails.isEmpty()
                            ? QStringLiteral("IconSet swap updates palette and TabHoverPopover pinned/essential icons in lockstep")
                            : fails.join(QStringLiteral("; ")));
                }

                // ---- Step 13 (RAV-223): A typed address goes to that site, in every place one can be typed ----
                {
                    QStringList const fails = checkTypedAddresses(rootObj, tabMgr, paletteObj, provider, config,
                        qEnvironmentVariable("RAVEL_PALETTE_SHOT_DIR").trimmed());
                    reportStep(QStringLiteral("13.typed-address"), fails.isEmpty(),
                        fails.isEmpty() ? QStringLiteral("palette, address box, start page, address bar and Mini Ravel agree")
                                        : fails.join(QStringLiteral("; ")));
                }

                // ---- Optional offscreen screenshot capture for RAV-136 (no-op unless RAVEL_PALETTE_SHOT_DIR is set) ----
                {
                    QString const shotDir = qEnvironmentVariable("RAVEL_PALETTE_SHOT_DIR").trimmed();
                    if (!shotDir.isEmpty()) {
                        QDir().mkpath(shotDir);
                        auto* quickWin = qobject_cast<QQuickWindow*>(rootObj);
                        auto* palCard = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteCard"));
                        auto* palList = paletteObj->findChild<QQuickItem*>(QStringLiteral("commandPaletteList"));
                        auto* tipHost = paletteObj->findChild<QObject*>(QStringLiteral("ravelToolTipHost"));
                        auto* sharedTip = tipHost ? tipHost->property("sharedToolTip").value<QObject*>() : nullptr;

                        auto findVisualIn = [](QQuickItem* root, QString const& objectName) -> QQuickItem* {
                            if (!root)
                                return nullptr;
                            if (root->objectName() == objectName)
                                return root;
                            std::vector<QQuickItem*> stack;
                            stack.push_back(root);
                            while (!stack.empty()) {
                                QQuickItem* cur = stack.back();
                                stack.pop_back();
                                for (QQuickItem* child : cur->childItems()) {
                                    if (!child)
                                        continue;
                                    if (child->objectName() == objectName)
                                        return child;
                                    stack.push_back(child);
                                }
                            }
                            return nullptr;
                        };

                        auto svgDataUrl = [](QString const& svgBody) -> QString {
                            QByteArray const b = svgBody.toUtf8().toBase64();
                            return QStringLiteral("data:image/svg+xml;base64,") + QString::fromLatin1(b);
                        };
                        QString const favYt = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect x='0.5' y='3' width='15' height='10.5' rx='3' fill='#ff0033'/><path d='M6.4 5.7v5l4.3-2.5z' fill='#fff'/></svg>"));
                        QString const favGear = QStringLiteral("qrc:/qt/qml/Ravel/Shell/icons/settings-tab.svg");
                        QString const favX = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='3' fill='#000'/><path d='M4 4l8 8M12 4l-8 8' stroke='#fff' stroke-width='1.6' stroke-linecap='round'/><circle cx='12.4' cy='3.6' r='2.4' fill='#f4212e'/></svg>"));
                        QString const favWiki = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='2.5' fill='#fff'/><text x='8' y='12' font-family='Georgia,serif' font-size='11' text-anchor='middle' fill='#111'>W</text></svg>"));
                        QString const favBee = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='3' fill='#1d1a10'/><path d='M8 2.5l4.6 2.7v5.6L8 13.5l-4.6-2.7V5.2z' fill='none' stroke='#f0b429' stroke-width='1.4'/><circle cx='8' cy='8' r='1.8' fill='#f0b429'/></svg>"));
                        QString const favLinear = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='3.5' fill='#5e6ad2'/><circle cx='8' cy='8' r='4.3' fill='none' stroke='#fff' stroke-width='1.5'/></svg>"));
                        QString const favGuard = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='3' fill='#052962'/><text x='8' y='12.3' font-family='Georgia,serif' font-weight='700' font-size='11.5' text-anchor='middle' fill='#fff'>G</text></svg>"));
                        QString const favHn = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='2' fill='#ff6600'/><text x='8' y='12' font-family='sans-serif' font-weight='700' font-size='10' text-anchor='middle' fill='#fff'>Y</text></svg>"));
                        QString const favNix = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='3' fill='#e9eef7'/><path d='M5 3.5l6 9' stroke='#5277c3' stroke-width='1.7' stroke-linecap='round'/><path d='M11 3.5l-6 9' stroke='#7ebae4' stroke-width='1.7' stroke-linecap='round'/><path d='M3 8h10' stroke='#5277c3' stroke-width='1.7' stroke-linecap='round'/></svg>"));
                        QString const favGh = svgDataUrl(QStringLiteral("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' rx='8' fill='#24292f'/><circle cx='8' cy='7.2' r='3.4' fill='#fff'/><rect x='6.6' y='9.5' width='2.8' height='3.8' rx='1' fill='#fff'/></svg>"));

                        auto makeItem = [](QString const& id, QString const& kind, QString const& title, QString const& sub,
                                           QString const& ws, QString const& accent, QString const& fav,
                                           bool active, bool pinned, bool essential, bool asleep, QString const& shortcut = QString()) -> QVariantMap {
                            return {
                                { QStringLiteral("id"), id },
                                { QStringLiteral("kind"), kind },
                                { QStringLiteral("title"), title },
                                { QStringLiteral("subtitle"), sub },
                                { QStringLiteral("workspace"), ws },
                                { QStringLiteral("workspaceAccent"), accent },
                                { QStringLiteral("favicon"), fav },
                                { QStringLiteral("shortcut"), shortcut },
                                { QStringLiteral("badges"), QStringList {} },
                                { QStringLiteral("isActive"), active },
                                { QStringLiteral("isPinned"), pinned },
                                { QStringLiteral("isEssential"), essential },
                                { QStringLiteral("isAsleep"), asleep },
                            };
                        };

                        QString const cPers = QStringLiteral("#7AA2F7");
                        QString const cWork = QStringLiteral("#E5A54B");
                        QVariantList const allItems = {
                            makeItem(QStringLiteral("s:t1"), QStringLiteral("tab"), QStringLiteral("(2) Ghillie Suit Hide & Seek Is AMAZING - YouTube"), QStringLiteral("youtube.com"), QStringLiteral("Personal"), cPers, favYt, true, false, false, false),
                            makeItem(QStringLiteral("s:t2"), QStringLiteral("tab"), QStringLiteral("Settings"), QStringLiteral("ravel://settings/automation"), QStringLiteral("Personal"), cPers, favGear, false, false, false, false),
                            makeItem(QStringLiteral("s:t3"), QStringLiteral("tab"), QStringLiteral("(1) Home / X"), QStringLiteral("x.com"), QStringLiteral("Personal"), cPers, favX, false, true, false, false),
                            makeItem(QStringLiteral("s:t4"), QStringLiteral("tab"), QStringLiteral("Wikipedia, the free encyclopedia"), QStringLiteral("en.wikipedia.org"), QStringLiteral("Personal"), cPers, favWiki, false, false, false, true),
                            makeItem(QStringLiteral("s:t5"), QStringLiteral("tab"), QStringLiteral("NullBee \u00B7 The locked brain for your AI projects"), QStringLiteral("nullbee.com"), QStringLiteral("Personal"), cPers, favBee, false, false, true, false),
                            makeItem(QStringLiteral("s:t6"), QStringLiteral("tab"), QStringLiteral("(2) Newest updates and Mine Construction! Dirt Town - YouTube"), QStringLiteral("youtube.com"), QStringLiteral("Personal"), cPers, favYt, false, true, false, true),
                            makeItem(QStringLiteral("s:h1"), QStringLiteral("history"), QStringLiteral("Hacker News"), QStringLiteral("news.ycombinator.com"), QStringLiteral("Personal"), cPers, favHn, false, false, false, false),
                            makeItem(QStringLiteral("s:a1"), QStringLiteral("archive"), QStringLiteral("Nix Reference Manual"), QStringLiteral("nix.dev"), QStringLiteral("Work"), cWork, favNix, false, false, false, false),
                        };
                        QVariantList const allLightItems = {
                            makeItem(QStringLiteral("s:t1"), QStringLiteral("tab"), QStringLiteral("(2) Ghillie Suit Hide & Seek Is AMAZING - YouTube"), QStringLiteral("youtube.com"), QStringLiteral("Personal"), cPers, favYt, true, false, false, false),
                            makeItem(QStringLiteral("s:t3"), QStringLiteral("tab"), QStringLiteral("(1) Home / X"), QStringLiteral("x.com"), QStringLiteral("Personal"), cPers, favX, false, true, false, false),
                            makeItem(QStringLiteral("s:t5"), QStringLiteral("tab"), QStringLiteral("NullBee \u00B7 The locked brain for your AI projects"), QStringLiteral("nullbee.com"), QStringLiteral("Personal"), cPers, favBee, false, false, true, false),
                            makeItem(QStringLiteral("s:t6"), QStringLiteral("tab"), QStringLiteral("(2) Newest updates and Mine Construction! Dirt Town - YouTube"), QStringLiteral("youtube.com"), QStringLiteral("Personal"), cPers, favYt, false, true, false, true),
                            makeItem(QStringLiteral("s:t7"), QStringLiteral("tab"), QStringLiteral("Ravel \u00B7 Issues"), QStringLiteral("nullbee.com"), QStringLiteral("Work"), cWork, favLinear, false, false, false, false),
                            makeItem(QStringLiteral("s:h1"), QStringLiteral("history"), QStringLiteral("Hacker News"), QStringLiteral("news.ycombinator.com"), QStringLiteral("Personal"), cPers, favHn, false, false, false, false),
                            makeItem(QStringLiteral("s:a1"), QStringLiteral("archive"), QStringLiteral("Nix Reference Manual"), QStringLiteral("nix.dev"), QStringLiteral("Work"), cWork, favNix, false, false, false, false),
                            makeItem(QStringLiteral("s:act1"), QStringLiteral("action"), QStringLiteral("New Tab"), QStringLiteral("Action"), QString(), QString(), QString(), false, false, false, false, QStringLiteral("Ctrl+T")),
                        };
                        QVariantList const tabItems = {
                            makeItem(QStringLiteral("s:t1"), QStringLiteral("tab"), QStringLiteral("(2) Ghillie Suit Hide & Seek Is AMAZING - YouTube"), QStringLiteral("youtube.com"), QStringLiteral("Personal"), cPers, favYt, true, false, false, false),
                            makeItem(QStringLiteral("s:t2"), QStringLiteral("tab"), QStringLiteral("Settings"), QStringLiteral("ravel://settings/automation"), QStringLiteral("Personal"), cPers, favGear, false, false, false, false),
                            makeItem(QStringLiteral("s:t3"), QStringLiteral("tab"), QStringLiteral("(1) Home / X"), QStringLiteral("x.com"), QStringLiteral("Personal"), cPers, favX, false, true, false, false),
                            makeItem(QStringLiteral("s:t4"), QStringLiteral("tab"), QStringLiteral("Wikipedia, the free encyclopedia"), QStringLiteral("en.wikipedia.org"), QStringLiteral("Personal"), cPers, favWiki, false, false, false, true),
                            makeItem(QStringLiteral("s:t5"), QStringLiteral("tab"), QStringLiteral("NullBee \u00B7 The locked brain for your AI projects"), QStringLiteral("nullbee.com"), QStringLiteral("Personal"), cPers, favBee, false, false, true, false),
                            makeItem(QStringLiteral("s:t6"), QStringLiteral("tab"), QStringLiteral("(2) Newest updates and Mine Construction! Dirt Town - YouTube"), QStringLiteral("youtube.com"), QStringLiteral("Personal"), cPers, favYt, false, true, false, true),
                            makeItem(QStringLiteral("s:t7"), QStringLiteral("tab"), QStringLiteral("Ravel \u00B7 Issues"), QStringLiteral("nullbee.com"), QStringLiteral("Work"), cWork, favLinear, false, false, false, false),
                            makeItem(QStringLiteral("s:t8"), QStringLiteral("tab"), QStringLiteral("Why everyone is talking about the Justin Timberlake documentary"), QStringLiteral("theguardian.com"), QStringLiteral("Personal"), cPers, favGuard, false, false, false, true),
                        };
                        QVariantList const histItems = {
                            makeItem(QStringLiteral("s:h1"), QStringLiteral("history"), QStringLiteral("Hacker News"), QStringLiteral("news.ycombinator.com"), QStringLiteral("Personal"), cPers, favHn, false, false, false, false),
                            makeItem(QStringLiteral("s:h2"), QStringLiteral("history"), QStringLiteral("Ladybird (web browser) - Wikipedia"), QStringLiteral("en.wikipedia.org"), QStringLiteral("Personal"), cPers, favWiki, false, false, false, false),
                            makeItem(QStringLiteral("s:h3"), QStringLiteral("history"), QStringLiteral("LadybirdBrowser/ladybird: Truly independent web browser"), QStringLiteral("github.com"), QStringLiteral("Work"), cWork, favGh, false, false, false, false),
                            makeItem(QStringLiteral("s:h4"), QStringLiteral("history"), QStringLiteral("Hyprland 0.52 is here - every new feature in 9 minutes"), QStringLiteral("youtube.com"), QStringLiteral("Personal"), cPers, favYt, false, false, false, false),
                            makeItem(QStringLiteral("s:h5"), QStringLiteral("history"), QStringLiteral("Nix Reference Manual \u00B7 Flakes"), QStringLiteral("nix.dev"), QStringLiteral("Work"), cWork, favNix, false, false, false, false),
                            makeItem(QStringLiteral("s:h6"), QStringLiteral("history"), QStringLiteral("The best albums of 2026 so far"), QStringLiteral("theguardian.com"), QStringLiteral("Personal"), cPers, favGuard, false, false, false, false),
                            makeItem(QStringLiteral("s:h7"), QStringLiteral("history"), QStringLiteral("Ravel \u00B7 Roadmap"), QStringLiteral("nullbee.com"), QStringLiteral("Work"), cWork, favLinear, false, false, false, false),
                        };

                        auto movePtr = [&](QPointF p) {
                            QMouseEvent mv(QEvent::MouseMove, p, p, quickWin->mapToGlobal(p), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(quickWin, &mv);
                            QHoverEvent hv(QEvent::HoverMove, p, p, p, Qt::NoModifier);
                            QCoreApplication::sendEvent(quickWin, &hv);
                        };

                        QString const prevTheme = config->themeMode();
                        QMap<QString, QImage> captured;
                        auto shootView = [&](QString const& key, QString const& theme, QString const& scope,
                                             QVariantList const& items, int selIdx, int hoverRowIdx, QString const& hoverSlot) -> QImage {
                            config->setThemeMode(theme);
                            config->flushPendingWrites();
                            if (!paletteObj->property("isOpen").toBool())
                                QMetaObject::invokeMethod(rootObj, "openCommandPalette");
                            pumpFor(160);
                            paletteObj->setProperty("activeScope", scope);
                            paletteObj->setProperty("results", items);
                            QMetaObject::invokeMethod(paletteObj, "_syncResultsModel", Q_ARG(QVariant, QVariant(items)), Q_ARG(QVariant, true));
                            paletteObj->setProperty("selectedIndex", selIdx);
                            QMetaObject::invokeMethod(palList, "forceLayout");
                            pumpFor(240);
                            if (hoverRowIdx >= 0 && !hoverSlot.isEmpty() && quickWin && palList && sharedTip) {
                                movePtr(QPointF(4.0, 4.0));
                                pumpFor(40);
                                QQuickItem* hRow = nullptr;
                                QMetaObject::invokeMethod(palList, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, hRow), Q_ARG(int, hoverRowIdx));
                                if (QQuickItem* slot = findVisualIn(hRow, hoverSlot)) {
                                    QPointF const pt = slot->mapToScene(QPointF(slot->width() / 2.0, slot->height() / 2.0));
                                    movePtr(pt + QPointF(-4.0, 0.0));
                                    pumpFor(20);
                                    movePtr(pt);
                                    waitFor([&]() { return sharedTip->property("visible").toBool(); }, 800);
                                    pumpFor(80);
                                }
                            } else if (quickWin) {
                                movePtr(QPointF(4.0, 4.0));
                                if (sharedTip)
                                    waitFor([&]() { return !sharedTip->property("visible").toBool(); }, 800);
                                pumpFor(140);
                            }
                            QImage const full = quickWin->grabWindow();
                            qreal const dpr = full.devicePixelRatio() > 0 ? full.devicePixelRatio() : 1.0;
                            QRect crop(0, 0, full.width(), full.height());
                            if (palCard) {
                                QPointF const tl = palCard->mapToScene(QPointF(0, 0));
                                int const pad = 26;
                                crop = QRect(
                                    std::max(0, int((tl.x() - pad) * dpr)),
                                    std::max(0, int((tl.y() - pad) * dpr)),
                                    std::min(full.width(), int((palCard->width() + pad * 2) * dpr)),
                                    std::min(full.height(), int((palCard->height() + pad * 2) * dpr))).intersected(full.rect());
                            }
                            QImage out = full.copy(crop);
                            out.setDevicePixelRatio(1.0);
                            out.save(QDir(shotDir).filePath(key + QStringLiteral(".png")));
                            captured.insert(key, out);
                            return out;
                        };

                        shootView(QStringLiteral("all-dark"),      QStringLiteral("dark"),  QStringLiteral("all"),     allItems,      2, -1, QString());
                        shootView(QStringLiteral("all-light"),     QStringLiteral("light"), QStringLiteral("all"),     allLightItems, 4,  4, QStringLiteral("paletteSpaceSlot"));
                        shootView(QStringLiteral("tabs-dark"),     QStringLiteral("dark"),  QStringLiteral("tab"),     tabItems,      4,  4, QStringLiteral("paletteStateSlot"));
                        shootView(QStringLiteral("tabs-light"),    QStringLiteral("light"), QStringLiteral("tab"),     tabItems,      4, -1, QString());
                        shootView(QStringLiteral("history-dark"),  QStringLiteral("dark"),  QStringLiteral("history"), histItems,     0, -1, QString());
                        shootView(QStringLiteral("history-light"), QStringLiteral("light"), QStringLiteral("history"), histItems,     0, -1, QString());

                        QMetaObject::invokeMethod(paletteObj, "closePalette");
                        config->setThemeMode(prevTheme);
                        config->flushPendingWrites();
                        pumpFor(100);

                        // Compose side-by-side comparison PNG (our 6 rendered views left, approved mockup right).
                        int const cellW = 600;
                        int const gap = 20;
                        int const margin = 24;
                        int const headerH = 44;
                        QStringList const keys = {
                            QStringLiteral("all-dark"), QStringLiteral("all-light"),
                            QStringLiteral("tabs-dark"), QStringLiteral("tabs-light"),
                            QStringLiteral("history-dark"), QStringLiteral("history-light"),
                        };
                        QStringList const labels = {
                            QStringLiteral("All view (dark) \u2014 built"),
                            QStringLiteral("All view (light, Work dot hover) \u2014 built"),
                            QStringLiteral("Tabs view (dark, Essential star hover) \u2014 built"),
                            QStringLiteral("Tabs view (light) \u2014 built"),
                            QStringLiteral("History view (dark, no clock icons) \u2014 built"),
                            QStringLiteral("History view (light, no clock icons) \u2014 built"),
                        };
                        int maxCellH = 0;
                        for (QString const& k : keys) {
                            QImage const& im = captured[k];
                            if (!im.isNull())
                                maxCellH = std::max(maxCellH, int(im.height() * (double(cellW) / std::max(1, im.width()))));
                        }
                        int const leftW = margin * 2 + cellW * 2 + gap;
                        int const labelH = 22;
                        int const leftH = margin + headerH + 3 * (labelH + maxCellH + gap) + margin;
                        QString const mockupPath = qEnvironmentVariable("RAVEL_PALETTE_MOCKUP_PATH").trimmed();
                        QImage mockupImg;
                        if (!mockupPath.isEmpty())
                            mockupImg.load(mockupPath);
                        int rightW = 0;
                        int rightH = 0;
                        if (!mockupImg.isNull()) {
                            rightW = 760;
                            rightH = margin + headerH + int(mockupImg.height() * (double(rightW) / std::max(1, mockupImg.width()))) + margin;
                        }
                        int const totalW = leftW + (rightW > 0 ? (rightW + margin + gap) : 0);
                        int const totalH = std::max(leftH, rightH);
                        QImage board(totalW, totalH, QImage::Format_ARGB32);
                        board.fill(QColor(QStringLiteral("#0D0E12")));
                        QPainter p(&board);
                        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                        p.setRenderHint(QPainter::Antialiasing, true);
                        QFont hf(QStringLiteral("Inter"));
                        hf.setPixelSize(18);
                        hf.setWeight(QFont::DemiBold);
                        p.setFont(hf);
                        p.setPen(QColor(QStringLiteral("#E8E8EC")));
                        p.drawText(QRect(margin, margin, leftW - margin * 2, 28), Qt::AlignLeft | Qt::AlignVCenter,
                            QStringLiteral("RAV-136 built offscreen renders (All / Tabs / History \u00B7 dark & light)"));
                        QFont lf(QStringLiteral("Inter"));
                        lf.setPixelSize(12);
                        lf.setWeight(QFont::Medium);
                        p.setFont(lf);
                        for (int i = 0; i < keys.size(); ++i) {
                            int const col = i % 2;
                            int const row = i / 2;
                            int const x = margin + col * (cellW + gap);
                            int const y = margin + headerH + row * (labelH + maxCellH + gap);
                            p.setPen(QColor(QStringLiteral("#A0A5B5")));
                            p.drawText(QRect(x, y, cellW, labelH - 4), Qt::AlignLeft | Qt::AlignVCenter, labels[i]);
                            QImage const& im = captured[keys[i]];
                            if (!im.isNull()) {
                                QImage const scaled = im.scaledToWidth(cellW, Qt::SmoothTransformation);
                                p.drawImage(x, y + labelH, scaled);
                            }
                        }
                        if (!mockupImg.isNull()) {
                            int const mx = leftW + gap;
                            p.setFont(hf);
                            p.setPen(QColor(QStringLiteral("#E8E8EC")));
                            p.drawText(QRect(mx, margin, rightW, 28), Qt::AlignLeft | Qt::AlignVCenter,
                                QStringLiteral("Approved mockup (palette-icon-column.png)"));
                            QImage const mScaled = mockupImg.scaledToWidth(rightW, Qt::SmoothTransformation);
                            p.drawImage(mx, margin + headerH, mScaled);
                        }
                        p.end();
                        board.save(QDir(shotDir).filePath(QStringLiteral("comparison-vs-mockup.png")));
                        std::cout << "SHOTS saved to " << shotDir.toStdString() << "\n" << std::flush;
                    }
                }

                // ---- Step 6: Zero QML warnings & zero touches to live ~/.config/ravel or $XDG_RUNTIME_DIR/ravel ----
                {
                    provider->clearTestingOverrides();
                    QFileInfo const cfgAfter(realUserRavelConfigDir);
                    bool const cfgUntouched = (cfgAfter.exists() == realUserRavelExistedBefore)
                        && ((!cfgAfter.exists()) || cfgAfter.lastModified().toMSecsSinceEpoch() == realUserRavelMtimeBefore);

                    bool runtimeUntouched = true;
                    if (!realUserRavelRuntimeDir.isEmpty()) {
                        QFileInfo const rtAfter(realUserRavelRuntimeDir);
                        runtimeUntouched = (rtAfter.exists() == realRuntimeExistedBefore)
                            && ((!rtAfter.exists()) || rtAfter.lastModified().toMSecsSinceEpoch() == realRuntimeMtimeBefore);
                    }
                    bool const step6Ok = qmlWarnings.isEmpty() && cfgUntouched && runtimeUntouched;
                    reportStep(
                        QStringLiteral("6.warnings-and-isolation"),
                        step6Ok,
                        QStringLiteral("qmlWarnings=%1 configUntouched=%2 runtimeUntouched=%3")
                            .arg(qmlWarnings.size())
                            .arg(cfgUntouched ? "true" : "false")
                            .arg(runtimeUntouched ? "true" : "false"));
                }

                if (palFailures > 0) {
                    std::cerr << "ravel-shell: verify-palette FAILED (" << palFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-palette OK ("
                              << palPassed << "/" << (palPassed + palFailures)
                              << " checks passed, median="
                              << QString::number(medianMs, 'f', 3).toStdString()
                              << "ms, max="
                              << QString::number(maxMs, 'f', 3).toStdString()
                              << "ms, warnings=0)\n"
                              << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel
