// RAV-192: --verify-mini-ravel-move. A tab's live page moves into Mini Ravel and back with no copy
// and no reload. Uses only the UI's own entry points.
#include "verify/VerifyGates.h"

#include "automation/AgentBridgeService.h"
#include "boosts/BoostsManager.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadGuard.h"
#include "model/HistoryStore.h"
#include "model/TabManager.h"
#include "motion/FixedStepAnimationDriver.h"
#include "verify/MiniRavelFixture.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QCoreApplication>
#include <QHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <csignal>
#include <functional>
#include <iostream>
#include <memory>
#include <sys/types.h>
#include <utility>

namespace Ravel {

using namespace MiniRavelFixture;

namespace {

double threadCpuMs()
{
    timespec ts {};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) / 1.0e6;
}

double percentile(QVector<double> v, double p)
{
    if (v.isEmpty())
        return 0.0;
    std::sort(v.begin(), v.end());
    auto const at = static_cast<qsizetype>(std::ceil(p * static_cast<double>(v.size()))) - 1;
    return v[std::clamp<qsizetype>(at, 0, v.size() - 1)];
}

// Every time a visit was recorded while this exists, also those History folds into the last one.
class VisitLog final {
public:
    VisitLog()
        : m_listening(QObject::connect(HistoryStore::instance(), &HistoryStore::historyChanged, HistoryStore::instance(), [this]() {
            for (HistoryEntry const& entry : HistoryStore::instance()->entries())
                m_times[entry.url].insert(entry.visitedAtMs);
        }))
    {
    }
    ~VisitLog() { QObject::disconnect(m_listening); }
    VisitLog(VisitLog const&) = delete;
    VisitLog& operator=(VisitLog const&) = delete;
    int visits(QString const& url) const { return static_cast<int>(m_times.value(HistoryStore::sanitizeUrlForHistory(url)).size()); }

private:
    QHash<QString, QSet<qint64>> m_times;
    QMetaObject::Connection m_listening;
};

// ---- Cases ----

// RAV-356: use the real sidebar delegate and deliver input only to the offscreen window.
void hoverCardCase(Gate& g)
{
    auto* list = g.window->findChild<QObject*>(QStringLiteral("sidebarList"));
    auto* card = g.window->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
    int const tab = g.openTab(QStringLiteral("hover"));
    auto* view = g.tabs->webViewForTab(tab);
    g.tabs->setTabMuted(tab, true);
    view->setZoomLevel(1.25);
    Gate::pumpMs(250);
    g.setUpPage(view, QStringLiteral("unsent"));
    int const other = g.openTab(QStringLiteral("other"));
    g.window->requestActivate();
    Gate::pumpMs(350);
    auto const before = Gate::state(view);
    int const loads = g.server.loads(QStringLiteral("hover"));
    auto const count = g.tabs->tabs().size();
    auto show = [&](int id, bool settle = true) {
        QVariant row;
        if (!list || !card || !QMetaObject::invokeMethod(list, "rowItemForTab", Q_RETURN_ARG(QVariant, row), Q_ARG(QVariant, id))
            || !row.value<QObject*>() || !QMetaObject::invokeMethod(card, "openForRow", Q_ARG(QVariant, row)))
            return false;
        if (settle)
            Gate::pumpMs(240);
        return card->property("visible").toBool() && card->property("tabId").toInt() == id;
    };
    if (!show(tab)) {
        g.check(false, QStringLiteral("hover.open-inactive-card"));
        return;
    }
    auto const dir = qEnvironmentVariable("RAVEL_MINI_RAVEL_FRAMES_DIR");
    auto* body = card->property("contentItem").value<QQuickItem*>();
    auto shot = [&](QString const& name) {
        if (dir.isEmpty() || !body)
            return;
        QImage const image = g.window->grabWindow();
        qreal const dpr = qreal(image.width()) / g.window->width();
        QRectF const rect = body->mapRectToScene(body->boundingRect()).adjusted(-12, -12, 12, 12);
        image.copy(QRectF(rect.topLeft() * dpr, rect.size() * dpr).toAlignedRect()).save(dir + "/" + name + ".png");
    };
    shot(QStringLiteral("normal"));
    card->setProperty("tabTitle", QStringLiteral("A long project title with notes about the next release and more"));
    card->setProperty("tabUrl", QStringLiteral("https://very-long-host-name.example.org"));
    card->setProperty("tabArchiveMinutesRemaining", 12);
    Gate::pumpMs(200);
    shot(QStringLiteral("busy"));
    auto* button = card->findChild<QQuickItem*>(QStringLiteral("tabHoverMiniRavel"));
    if (!button || !button->isVisible()) {
        g.check(false, QStringLiteral("hover.button-on-live-tab"));
        return;
    }
    auto const bounds = body->boundingRect();
    auto* config = RavelConfig::instance();
    config->setPeekEnabled(false);
    Gate::pumpMs(80);
    bool const hidden = !button->isVisible() && body->boundingRect() == bounds;
    config->setPeekEnabled(true);
    Gate::pumpMs(80);
    g.check(hidden && button->isVisible() && body->boundingRect() == bounds
            && button->property("text").toString() == QStringLiteral("Open in Mini Ravel"),
        QStringLiteral("hover.setting-hides-action-without-resizing"));
    auto mouse = [&](QEvent::Type type) {
        QPointF const at = button->mapToScene(button->boundingRect().center());
        QMouseEvent event(type, at, g.window->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(g.window, &event);
    };
    auto key = [&](Qt::Key code) {
        for (auto type : { QEvent::KeyPress, QEvent::KeyRelease }) {
            QKeyEvent event(type, code, Qt::NoModifier);
            QCoreApplication::sendEvent(g.window, &event);
        }
    };
    mouse(QEvent::MouseMove);
    Gate::pumpMs(180);
    shot(QStringLiteral("hover"));
    g.check(button->property("hovered").toBool() && !g.miniView(), QStringLiteral("hover.pointing-does-not-move"));
    mouse(QEvent::MouseButtonPress);
    // Release immediately on the new target, before the pointer-leave timer can close the card.
    bool const pressed = button->property("pressed").toBool();
    bool const retargeted = show(other, false);
    mouse(QEvent::MouseButtonRelease);
    Gate::pumpMs(100);
    g.check(pressed && retargeted && !g.miniView() && g.hasRow(tab) && g.hasRow(other),
        QStringLiteral("hover.retarget-cancels-press"));
    if (!show(tab)) {
        g.check(false, QStringLiteral("hover.reopen"));
        return;
    }
    mouse(QEvent::MouseMove);
    mouse(QEvent::MouseButtonPress);
    mouse(QEvent::MouseButtonRelease);
    Gate::pumpMs(400);
    auto intact = [&]() {
        auto const now = Gate::state(view);
        return now.value("born") == before.value("born") && now.value("text").toString() == "unsent"
            && now.value("y").toInt() == 900 && g.server.loads(QStringLiteral("hover")) == loads
            && g.tabs->tabs().size() == count;
    };
    g.check(g.miniView() == view && !g.hasRow(tab) && g.tabs->activeTabId() == other && intact(),
        QStringLiteral("hover.click-moves-only-inactive-live-page"));
    if (g.miniView() != view)
        return;
    int const back = g.openInSpace(g.tabs->currentWorkspaceId());
    Gate::pumpMs(400);
    g.check(back == tab && g.tabs->webViewForTab(back) == view && intact(), QStringLiteral("hover.return-keeps-form-and-scroll"));
    g.window->requestActivate();
    Gate::pumpMs(120);
    if (!show(tab)) {
        g.check(false, QStringLiteral("hover.open-for-keyboard"));
        return;
    }
    mouse(QEvent::MouseMove);
    key(Qt::Key_Tab);
    Gate::pumpMs(150);
    shot(QStringLiteral("focus"));
    g.check(button->hasActiveFocus() && !g.miniView(), QStringLiteral("hover.tab-focus-only"));
    key(Qt::Key_Return);
    Gate::pumpMs(400);
    g.check(g.miniView() == view && intact(), QStringLiteral("hover.return-key-moves-live-page"));
    // The same button on a second tab: that one gets a window of its own and the first stays as it is.
    int const third = g.openTab(QStringLiteral("third"));
    g.window->requestActivate();
    Gate::pumpMs(350);
    bool const shown = g.miniView() == view && show(other);
    mouse(QEvent::MouseMove);
    mouse(QEvent::MouseButtonPress);
    mouse(QEvent::MouseButtonRelease);
    Gate::pumpMs(400);
    auto const now = Gate::state(view);
    g.check(shown && g.miniView() == view && now.value("born") == before.value("born") && now.value("text").toString() == "unsent"
            && g.server.loads(QStringLiteral("hover")) == loads && g.tabs->isTabInMiniRavel(tab) && g.tabs->isTabInMiniRavel(other)
            && g.tabs->miniRavelCount() == 2 && !g.hasRow(tab) && !g.hasRow(other) && g.tabs->webViewForTab(other)
            && g.tabs->webViewForTab(other)->window() != g.window && g.tabs->webViewForTab(other)->window() != g.mini
            && g.server.loads(QStringLiteral("other")) == 1,
        QStringLiteral("hover.second-tab-has-its-own-window"), QString::number(g.tabs->miniRavelCount()));
    QMetaObject::invokeMethod(g.tabs, "settleMiniRavel", Q_ARG(int, other));
    if (g.miniView())
        g.openInSpace(g.tabs->currentWorkspaceId());
    g.tabs->closeTab(third);
    g.tabs->closeTab(other);
    g.tabs->closeTab(tab);
}

void looseTabCase(Gate& g)
{
    int const first = g.openTab(QStringLiteral("a1"));
    int const tab = g.openTab(QStringLiteral("a2"));
    int const last = g.openTab(QStringLiteral("a3"));
    g.tabs->activateTab(tab);
    auto* view = g.tabs->webViewForTab(tab);
    // A second page in the same tab, so there is history to go back through.
    view->loadUrl(g.server.url(QStringLiteral("a2b")));
    g.ready(view, QStringLiteral("a2b"));
    g.setUpPage(view, QStringLiteral("draft words"));
    view->setZoomLevel(1.25);
    g.tabs->setTabMuted(tab, true);
    Gate::pumpMs(300);
    g.setUpPage(view, QStringLiteral("draft words"));
    Gate::waitUntil([&]() { return Gate::state(view).value(QStringLiteral("playing")).toBool(); }, 4000);

    auto const engineId = static_cast<quint64>(view->engineViewId());
    QJsonObject const before = Gate::state(view);
    int const loads = g.server.loads(QStringLiteral("a2b"));
    qsizetype const tabCount = g.tabs->tabs().size();
    QStringList const rowsBefore = g.rows();

    g.menuOpenInMini(tab);
    Gate::pumpMs(400);
    auto* inMini = g.miniView();
    QString why;
    bool const sameOut = g.samePage(inMini, engineId, before, loads, QStringLiteral("a2b"), &why);
    g.check(before.value(QStringLiteral("playing")).toBool(), QStringLiteral("1.fixture-media-plays"),
        before.value(QStringLiteral("playError")).toString());
    g.check(sameOut, QStringLiteral("2.tab-to-mini-ravel-is-the-same-live-page"), why);
    g.check(inMini && inMini->isMuted() && std::abs(inMini->zoomLevel() - 1.25) < 0.001 && inMini->canGoBack(),
        QStringLiteral("3.mute-zoom-and-history-come-along"));
    g.check(!g.hasRow(tab) && g.hasRow(first) && g.hasRow(last) && g.tabs->tabs().size() == tabCount
            && g.urlCount(QStringLiteral("a2b")) == 1 && g.tabs->activeTabId() != tab,
        QStringLiteral("4.row-leaves-the-sidebar-and-nothing-is-copied"), g.rows().join(QLatin1Char(' ')));
    g.check(inMini && inMini->width() > 100 && std::abs(inMini->width() - (g.mini->width() - 12)) <= 1,
        QStringLiteral("5.page-fills-mini-ravel"), inMini ? QString::number(inMini->width()) : QString());

    int const back = g.openInSpace(g.tabs->currentWorkspaceId());
    Gate::pumpMs(400);
    auto* inTab = g.tabs->webViewForTab(back);
    bool const sameBack = g.samePage(inTab, engineId, before, loads, QStringLiteral("a2b"), &why);
    g.check(sameBack, QStringLiteral("6.mini-ravel-to-tab-is-the-same-live-page"), why);
    g.check(back == tab && g.rows() == rowsBefore && g.tabs->tabs().size() == tabCount && g.tabs->activeTabId() == tab,
        QStringLiteral("7.back-in-its-own-spot-without-a-copy"),
        g.rows().join(QLatin1Char(' ')) + QStringLiteral(" was ") + rowsBefore.join(QLatin1Char(' ')));
    g.check(inTab && inTab->isMuted() && std::abs(inTab->zoomLevel() - 1.25) < 0.001 && inTab->canGoBack()
            && !g.mini->isVisible() && g.miniView() == nullptr,
        QStringLiteral("8.mute-zoom-and-history-come-back"));
}

void folderCase(Gate& g)
{
    QString const folder = g.tabs->createGroup(QStringLiteral("Reading"), false, QColor(), QString());
    QList<int> kids;
    for (QString const& id : { QStringLiteral("f1"), QStringLiteral("f2"), QStringLiteral("f3") }) {
        kids << g.tabs->createTabInGroup(folder, g.server.url(id), true);
        Gate::waitUntil([&]() { return g.tabs->webViewForTab(kids.last()) != nullptr; }, 3000);
        g.ready(g.tabs->webViewForTab(kids.last()), id);
    }
    g.tabs->setGroupExpanded(folder, true);
    Gate::pumpMs(100);
    auto* view = g.tabs->webViewForTab(kids[1]);
    auto const engineId = static_cast<quint64>(view->engineViewId());
    QStringList const rowsBefore = g.rows();
    // From behind another tab: its page is not on screen when it is picked.
    g.menuOpenInMini(kids[1]);
    Gate::pumpMs(300);
    bool const out = g.miniView() && static_cast<quint64>(g.miniView()->engineViewId()) == engineId && !g.hasRow(kids[1]);
    // Its neighbour above goes away meanwhile.
    g.tabs->closeTab(kids[0]);
    Gate::pumpMs(50);
    int const back = g.openInSpace(g.tabs->currentWorkspaceId());
    Gate::pumpMs(200);
    QStringList want = rowsBefore;
    want.removeIf([&](QString const& key) { return key.section(QLatin1Char(':'), -1) == QString::number(kids[0]); });
    auto const* entry = g.tabs->tabById(kids[1]);
    g.check(out && back == kids[1] && entry && entry->groupId == folder && g.rows() == want
            && g.server.loads(QStringLiteral("f2")) == 1,
        QStringLiteral("9.folder-tab-returns-to-its-folder-and-place"),
        g.rows().join(QLatin1Char(' ')) + QStringLiteral(" want ") + want.join(QLatin1Char(' ')));
}

void savedSpotCase(Gate& g, bool essential, AgentBridgeService* bridge)
{
    QString const id = essential ? QStringLiteral("ess") : QStringLiteral("pin");
    QString const tag = essential ? QStringLiteral("essential") : QStringLiteral("pinned");
    int const no = essential ? 14 : 10;
    int const tab = g.openTab(id);
    int const other = g.openTab(id + QStringLiteral("x"));
    essential ? g.tabs->setTabEssential(tab, true) : g.tabs->setTabPinned(tab, true);
    Gate::pumpMs(150);
    g.tabs->activateTab(tab);
    Gate::pumpMs(150);
    auto* view = g.tabs->webViewForTab(tab);
    if (!g.ready(view, id)) {
        g.check(false, QStringLiteral("%1.%2-ready").arg(no).arg(tag));
        return;
    }
    g.setUpPage(view, QStringLiteral("kept"));
    auto const engineId = static_cast<quint64>(view->engineViewId());
    int const loads = g.server.loads(id);
    QJsonObject const before = Gate::state(view);
    QStringList const rowsBefore = g.rows();
    auto spotKept = [&]() {
        auto const* entry = g.tabs->tabById(tab);
        return entry && entry->isEssential == essential && entry->isPinned == !essential && g.urlCount(id) == 1 && g.rows() == rowsBefore;
    };

    g.menuOpenInMini(tab);
    Gate::pumpMs(250);
    QString why;
    g.check(g.samePage(g.miniView(), engineId, before, loads, id, &why) && spotKept(),
        QStringLiteral("%1.%2-spot-stays-while-its-page-is-out").arg(no).arg(tag), why);

    if (essential && bridge) {
        QJsonObject reply;
        bool done = false;
        auto shared = std::make_shared<std::pair<QJsonObject, bool>>();
        bridge->handleCommand(QStringLiteral("tabs"), QJsonObject { { QStringLiteral("type"), QStringLiteral("tabs") } },
            [shared](QJsonObject const& r) { *shared = { r, true }; });
        Gate::waitUntil([&]() { return shared->second; }, 4000);
        reply = shared->first;
        done = shared->second;
        bool listed = false;
        for (QJsonValue const& v : reply.value(QStringLiteral("tabs")).toArray())
            listed = listed || v.toObject().value(QStringLiteral("tab_id")).toInt() == tab
                || v.toObject().value(QStringLiteral("id")).toInt() == tab;
        auto snap = std::make_shared<std::pair<QJsonObject, bool>>();
        bridge->handleCommand(QStringLiteral("snapshot"),
            QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), tab } },
            [snap](QJsonObject const& r) { *snap = { r, true }; });
        Gate::waitUntil([&]() { return snap->second; }, 6000);
        g.check(done && reply.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                && !reply.value(QStringLiteral("tabs")).toArray().isEmpty() && !listed && snap->second
                && snap->first.value(QStringLiteral("status")).toString() != QStringLiteral("ok"),
            QStringLiteral("17.essential-in-mini-ravel-stays-hidden-from-agents"),
            QString::fromUtf8(QJsonDocument(snap->first).toJson(QJsonDocument::Compact)).left(200));
    }

    g.tabs->activateTab(tab); // clicking the row or tile
    Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 2500);
    Gate::pumpMs(200);
    g.check(g.samePage(g.tabs->webViewForTab(tab), engineId, before, loads, id, &why) && spotKept()
            && !g.mini->isVisible() && g.tabs->activeTabId() == tab,
        QStringLiteral("%1.clicking-the-%2-spot-brings-the-page-back").arg(no + 1).arg(tag), why);

    // Closing Mini Ravel keeps the saved spot and its page.
    g.menuOpenInMini(tab);
    Gate::pumpMs(200);
    g.closeMini();
    Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 2500);
    auto* kept = g.tabs->webViewForTab(tab);
    g.check(kept && kept->hasLivePage() && static_cast<quint64>(kept->engineViewId()) == engineId && spotKept()
            && g.server.loads(id) == loads,
        QStringLiteral("%1.closing-mini-ravel-keeps-the-%2-page").arg(no + 2).arg(tag));
    g.tabs->activateTab(other);
}

void bornInMiniCase(Gate& g, QString const& id, QString const& ws, bool expectLive, QString const& name)
{
    qsizetype const count = g.tabs->tabs().size();
    QMetaObject::invokeMethod(g.mini, "openPeek", Q_ARG(QVariant, g.server.url(id)), Q_ARG(QVariant, false));
    Gate::waitUntil([&]() { return g.miniView() != nullptr; }, 3000);
    auto* view = g.miniView();
    if (!g.ready(view, id)) {
        g.check(false, name + QStringLiteral("-ready"));
        return;
    }
    g.setUpPage(view, QStringLiteral("typed here"));
    view->setZoomLevel(1.1);
    view->setMuted(true);
    Gate::pumpMs(250);
    g.setUpPage(view, QStringLiteral("typed here"));
    auto const engineId = static_cast<quint64>(view->engineViewId());
    int const loads = g.server.loads(id);
    Gate::waitUntil([&]() { return Gate::state(view).value(QStringLiteral("playing")).toBool(); }, 4000);
    QJsonObject const before = Gate::state(view);
    int const tab = g.openInSpace(ws);
    Gate::waitUntil([&]() { return g.tabs->webViewForTab(tab) != nullptr; }, 3000);
    auto* inTab = g.tabs->webViewForTab(tab);
    QString why;
    auto const* entry = g.tabs->tabById(tab);
    bool const placed = entry && entry->workspaceId == ws && g.tabs->activeTabId() == tab
        && g.tabs->currentWorkspaceId() == ws && g.tabs->tabs().size() == count + 1;
    if (expectLive) {
        Gate::pumpMs(300);
        g.check(g.samePage(inTab, engineId, before, loads, id, &why) && placed && inTab->isMuted()
                && std::abs(inTab->zoomLevel() - 1.1) < 0.001 && inTab->title() == QStringLiteral("Page ") + id
                && entry->title == QStringLiteral("Page ") + id,
            name, QStringLiteral("placed=%1 muted=%2 zoom=%3 title=%4 | ").arg(placed).arg(inTab ? inTab->isMuted() : false)
                      .arg(inTab ? inTab->zoomLevel() : 0).arg(entry ? entry->title : QString()) + why);
        return;
    }
    bool const loaded = g.ready(inTab, id);
    QJsonObject const now = Gate::state(inTab);
    g.check(loaded && placed && now.value(QStringLiteral("born")) != before.value(QStringLiteral("born"))
            && g.server.loads(id) == loads + 1 && inTab->isPageViewPrivate() == g.tabs->isWorkspaceSandboxed(ws)
            && !now.value(QStringLiteral("cookie")).toString().contains(QStringLiteral("login")),
        name, QString::fromUtf8(QJsonDocument(now).toJson(QJsonDocument::Compact)));
}

void loginsCase(Gate& g)
{
    QString const home = g.tabs->currentWorkspaceId();
    QString const twin = g.tabs->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#7AA2F7")));
    QString const sandbox = g.tabs->createWorkspace(QStringLiteral("Test Box"), QString(), QColor(QStringLiteral("#F7768E")));
    RavelConfig::instance()->setSpaceLoginsMode(sandbox, QStringLiteral("sandboxed"));
    Gate::pumpMs(200);
    g.tabs->switchWorkspace(home);
    bornInMiniCase(g, QStringLiteral("m2"), twin, true, QStringLiteral("19.started-in-mini-ravel-moves-live-to-another-space"));
    g.tabs->switchWorkspace(home);

    // Signed in here (a cookie), then opened in a Sandboxed Space.
    int const tab = g.openTab(QStringLiteral("s1"), home);
    auto* view = g.tabs->webViewForTab(tab);
    Gate::js(view, QStringLiteral("(document.cookie='login=secret; path=/','ok')"));
    auto const engineId = static_cast<quint64>(view->engineViewId());
    g.menuOpenInMini(tab);
    int const moved = g.openInSpace(sandbox);
    Gate::waitUntil([&]() { return g.tabs->webViewForTab(moved) && g.tabs->webViewForTab(moved)->hasLivePage(); }, 5000);
    auto* fresh = g.tabs->webViewForTab(moved);
    bool ok = g.ready(fresh, QStringLiteral("s1"));
    QJsonObject now = Gate::state(fresh);
    g.check(ok && fresh->isPageViewPrivate() && static_cast<quint64>(fresh->engineViewId()) != engineId
            && now.value(QStringLiteral("cookie")).toString().isEmpty() && g.server.loads(QStringLiteral("s1")) == 2
            && g.urlCount(QStringLiteral("s1")) == 1 && g.tabs->tabById(moved)->workspaceId == sandbox,
        QStringLiteral("20.different-logins-load-fresh-signed-out"), QString::fromUtf8(QJsonDocument(now).toJson(QJsonDocument::Compact)));

    // And the other way round.
    auto const sandboxId = static_cast<quint64>(fresh ? fresh->engineViewId() : 0);
    Gate::js(fresh, QStringLiteral("(document.cookie='boxed=1; path=/','ok')"));
    g.menuOpenInMini(moved);
    bool const stillPrivate = g.miniView() && g.miniView()->isPageViewPrivate();
    int const out = g.openInSpace(home);
    Gate::waitUntil([&]() { return g.tabs->webViewForTab(out) && g.tabs->webViewForTab(out)->hasLivePage(); }, 5000);
    auto* normal = g.tabs->webViewForTab(out);
    ok = g.ready(normal, QStringLiteral("s1"));
    now = Gate::state(normal);
    g.check(ok && stillPrivate && !normal->isPageViewPrivate() && static_cast<quint64>(normal->engineViewId()) != sandboxId
            && !now.value(QStringLiteral("cookie")).toString().contains(QStringLiteral("boxed"))
            && g.urlCount(QStringLiteral("s1")) == 1,
        QStringLiteral("21.sandboxed-page-never-enters-a-signed-in-space"), QString::fromUtf8(QJsonDocument(now).toJson(QJsonDocument::Compact)));
    Gate::js(normal, QStringLiteral("(document.cookie='login=; path=/; max-age=0','ok')"));

    g.tabs->switchWorkspace(home);
    bornInMiniCase(g, QStringLiteral("m3"), sandbox, false, QStringLiteral("22.started-in-mini-ravel-loads-fresh-in-a-sandboxed-space"));
    g.tabs->switchWorkspace(home);
}

void closeCase(Gate& g)
{
    QString const folder = g.tabs->createGroup(QStringLiteral("Later"), false, QColor(), QString());
    int const a = g.tabs->createTabInGroup(folder, g.server.url(QStringLiteral("c1")), true);
    g.ready(g.tabs->webViewForTab(a), QStringLiteral("c1"));
    int const b = g.tabs->createTabInGroup(folder, g.server.url(QStringLiteral("c2")), true);
    g.ready(g.tabs->webViewForTab(b), QStringLiteral("c2"));
    int const c = g.tabs->createTabInGroup(folder, g.server.url(QStringLiteral("c3")), true);
    g.ready(g.tabs->webViewForTab(c), QStringLiteral("c3"));
    g.tabs->setGroupExpanded(folder, true);
    Gate::pumpMs(100);
    qsizetype const place = g.rows().indexOf(QRegularExpression(QStringLiteral(".*:%1$").arg(b)));
    qsizetype const count = g.tabs->tabs().size();
    g.menuOpenInMini(b);
    Gate::pumpMs(100);
    g.closeMini();
    Gate::waitUntil([&]() { return !g.mini->isVisible() && !g.tabs->tabById(b); }, 4000);
    bool const closed = !g.mini->isVisible() && !g.tabs->tabById(b) && g.tabs->tabs().size() == count - 1
        && g.urlCount(QStringLiteral("c2")) == 0;
    int const again = g.tabs->reopenLastClosedTab();
    Gate::pumpMs(150);
    auto const* entry = g.tabs->tabById(again);
    g.check(closed && entry && entry->url.endsWith(QStringLiteral("id=c2")) && entry->groupId == folder
            && g.rows().indexOf(QRegularExpression(QStringLiteral(".*:%1$").arg(again))) == place,
        QStringLiteral("23.closing-mini-ravel-closes-the-tab-and-reopen-restores-its-spot"),
        QStringLiteral("closed=%1 place %2 rows %3").arg(closed).arg(place).arg(g.rows().join(QLatin1Char(' '))));

    // A page with unsaved changes still asks.
    int const ask = g.openTab(QStringLiteral("q1"), {}, QStringLiteral("ask"));
    auto* view = g.tabs->webViewForTab(ask);
    QPointF const at = view->mapToScene(QPointF(view->width() * 0.5, view->height() * 0.7));
    for (int i = 0; i < 5 && Gate::js(view, QStringLiteral("String(window.__clicks)")).remove(QLatin1Char('"')).toInt() < 1; ++i) {
        QMouseEvent press(QEvent::MouseButtonPress, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, at, at, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(g.window, &press);
        QCoreApplication::sendEvent(g.window, &release);
        Gate::pumpMs(150);
    }
    g.menuOpenInMini(ask);
    Gate::pumpMs(150);
    auto bar = [&]() { return g.mini->findChild<QQuickItem*>(QStringLiteral("peekBeforeUnloadBar")); };
    auto asked = [&]() { return bar() && bar()->isVisible(); };
    g.closeMini();
    bool const askedOnce = Gate::waitUntil(asked, 5000);
    if (askedOnce)
        QMetaObject::invokeMethod(bar(), "denyClicked");
    Gate::pumpMs(200);
    bool const stayed = g.mini->isVisible() && g.tabs->tabById(ask) && g.miniView();
    g.closeMini();
    bool const askedTwice = Gate::waitUntil(asked, 5000);
    if (askedTwice)
        QMetaObject::invokeMethod(bar(), "allowClicked");
    bool const left = Gate::waitUntil([&]() { return !g.mini->isVisible() && !g.tabs->tabById(ask); }, 6000);
    g.check(askedOnce && stayed && askedTwice && left, QStringLiteral("24.leave-site-question-still-applies"),
        QStringLiteral("asked=%1 stayed=%2 again=%3 left=%4").arg(askedOnce).arg(stayed).arg(askedTwice).arg(left));
}

void replaceAndRestartCase(Gate& g)
{
    int const tab = g.openTab(QStringLiteral("r1"));
    int const after = g.openTab(QStringLiteral("r2"));
    Q_UNUSED(after);
    QStringList const rowsBefore = g.rows();
    auto const engineId = static_cast<quint64>(g.tabs->webViewForTab(tab)->engineViewId());
    g.menuOpenInMini(tab);
    Gate::pumpMs(150);
    bool const out = !g.hasRow(tab) && g.miniView();

    // What a crash or a quit right now would leave behind: session.json as written from this state.
    QJsonObject const saved = g.tabs->serializeSessionToJson();
    TabManager next;
    bool const restored = next.restoreSessionFromJson(saved, /*deferAllTabs=*/true);
    QStringList was;
    QStringList now;
    for (TabEntry const& t : g.tabs->tabs())
        was << t.url + QLatin1Char('|') + t.workspaceId + QLatin1Char('|') + t.groupId;
    int const inMini = tab;
    bool visibleAgain = false;
    for (TabEntry const& t : next.tabs()) {
        now << t.url + QLatin1Char('|') + t.workspaceId + QLatin1Char('|') + t.groupId;
        if (t.url.endsWith(QStringLiteral("id=r1")))
            visibleAgain = next.isTabVisibleInSidebar(t.id);
    }
    g.check(out && restored && was == now && visibleAgain && g.tabs->tabById(inMini),
        QStringLiteral("25.after-a-crash-or-quit-the-tab-is-back-in-its-spot"),
        QStringLiteral("out=%1 restored=%2 same=%3 visible=%4").arg(out).arg(restored).arg(was == now).arg(visibleAgain));

    // A different link takes a separate window. The first page can still return live.
    QString const url = g.server.url(QStringLiteral("r3"));
    QMetaObject::invokeMethod(g.mini, "openPeek", Q_ARG(QVariant, url), Q_ARG(QVariant, false));
    int const link = g.tabs->miniRavelWithAddress(url, g.tabs->currentWorkspaceId(), false);
    bool const separate = link > 0 && g.ready(g.tabs->webViewForTab(link), QStringLiteral("r3"))
        && g.tabs->miniRavelTabId() == tab && g.miniView() == g.tabs->webViewForTab(tab);
    g.tabs->closeTab(link);
    g.tabs->activateTab(tab);
    auto* home = g.tabs->webViewForTab(tab);
    g.check(out && separate && g.rows() == rowsBefore && home && home->hasLivePage()
            && static_cast<quint64>(home->engineViewId()) == engineId && g.server.loads(QStringLiteral("r1")) == 1,
        QStringLiteral("26.another-link-keeps-the-first-window-and-the-tab-returns-live"), g.rows().join(QLatin1Char(' ')));
    Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 3000);
}

// The tab closes, unloads or loses its page's process in the middle of a move, with the page loaded or
// still loading. Ravel must survive, Mini Ravel must not stay open empty, and the tab must be in exactly
// one place and usable.
void upsetCase(Gate& g)
{
    QString const home = g.tabs->currentWorkspaceId();
    g.openTab(QStringLiteral("stay"));
    auto kill = [](RavelWebViewItem* view) {
        if (!view)
            return;
        for (qint64 pid : view->collectHostingPids())
            if (pid > 1 && pid != QCoreApplication::applicationPid())
                ::kill(static_cast<pid_t>(pid), SIGKILL);
    };
    auto promote = [&]() {
        QVariant ret;
        QMetaObject::invokeMethod(g.mini, "promoteToSpace", Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, home));
        return ret.toInt();
    };
    // Whatever happened, the window and the model agree: Mini Ravel is closed or shows a page.
    auto agree = [&]() {
        int const hosted = g.tabs->miniRavelTabId();
        bool const open = g.mini->isVisible();
        return g.mini->property("cardOpacity").toDouble() == 1.0 && (open ? g.miniView() != nullptr : hosted < 0)
            && (hosted < 0 || g.tabs->tabById(hosted) != nullptr) && g.tabs->tabById(g.tabs->activeTabId()) != nullptr;
    };
    int n = 0;
    QStringList bad;
    int runs = 0;
    for (QString const& move : { QStringLiteral("out"), QStringLiteral("back"), QStringLiteral("born"), QStringLiteral("source") }) {
        for (QString const& upset : { QStringLiteral("close"), QStringLiteral("unload"), QStringLiteral("kill") }) {
            for (bool const loading : { false, true }) {
                for (int const wait : { 0, 60 }) {
                    if (move == QStringLiteral("source") && !loading)
                        continue; // its page is always one that is still loading
                    QString const id = QStringLiteral("u%1").arg(++n);
                    QString const kind = loading ? QStringLiteral("slow") : QStringLiteral("page");
                    QString pageId = id;
                    int tab = -1;
                    bool set = false;
                    if (move == QStringLiteral("born")) {
                        QMetaObject::invokeMethod(g.mini, "openPeek", Q_ARG(QVariant, g.server.urlAlone(id, kind)), Q_ARG(QVariant, false));
                        set = Gate::waitUntil([&]() { return g.miniView() != nullptr; }, 3000) && (loading || g.ready(g.miniView(), id));
                        tab = promote();
                    } else if (move == QStringLiteral("source")) {
                        tab = g.tabs->createTabInWorkspace(home, g.server.urlAlone(id, QStringLiteral("link")), true);
                        Gate::waitUntil([&]() { return g.tabs->webViewForTab(tab) != nullptr; }, 3000);
                        auto* v = g.tabs->webViewForTab(tab);
                        set = g.ready(v, id);
                        Gate::pumpMs(80);
                        v->forceActiveFocus();
                        v->sendSyntheticClickForTesting(140, 140, Qt::LeftButton, Qt::NoModifier);
                        set = set && Gate::waitUntil([&]() { return g.miniView() != nullptr; }, 4000);
                        pageId = id + QStringLiteral("-to");
                    } else {
                        tab = g.tabs->createTabInWorkspace(home, g.server.urlAlone(id, kind), true);
                        set = Gate::waitUntil([&]() { return g.tabs->webViewForTab(tab) != nullptr; }, 3000)
                            && (loading || g.ready(g.tabs->webViewForTab(tab), id));
                        g.menuOpenInMini(tab);
                        set = set && g.miniView() != nullptr;
                        if (move == QStringLiteral("back")) {
                            Gate::pumpMs(loading ? 20 : 250);
                            tab = promote();
                        }
                    }
                    set = set && tab >= 0;
                    if (wait > 0)
                        Gate::pumpMs(wait);
                    if (upset == QStringLiteral("close"))
                        g.tabs->closeTab(tab);
                    else if (upset == QStringLiteral("unload"))
                        g.tabs->unloadTab(tab);
                    else
                        kill(g.tabs->webViewForTab(tab));

                    bool ok = set;
                    if (move == QStringLiteral("source")) {
                        // Its own page keeps loading, and still moves live into a tab.
                        Gate::pumpMs(40);
                        int const moved = promote();
                        ok = ok && moved >= 0 && g.ready(g.tabs->webViewForTab(moved), pageId, 6000) && g.server.loads(pageId) == 1
                            && g.urlCount(pageId) == 1;
                        Gate::pumpMs(300);
                        g.tabs->closeTab(moved);
                        if (upset == QStringLiteral("close"))
                            ok = ok && g.tabs->tabById(tab) == nullptr;
                    } else {
                        Gate::pumpMs(500);
                        ok = ok && agree();
                        if (upset == QStringLiteral("close")) {
                            ok = ok && g.tabs->tabById(tab) == nullptr && g.urlCount(id) == 0 && !g.mini->isVisible();
                        } else {
                            // One tab, one place; showing it gives a working page again. Any tab whose process
                            // dies before its first page arrives forgets its address, moved or not (a separate bug).
                            bool const lostAddress = loading && upset == QStringLiteral("kill");
                            ok = ok && g.tabs->tabById(tab) != nullptr && (lostAddress ? g.urlCount(id) <= 1 : g.urlCount(id) == 1);
                            g.tabs->activateTab(tab);
                            Gate::waitUntil([&]() { return g.tabs->webViewForTab(tab) != nullptr; }, 3000);
                            if (auto* v = g.tabs->webViewForTab(tab); v && lostAddress)
                                v->loadUrl(g.server.urlAlone(id));
                            else if (v && v->crashed())
                                v->reload();
                            ok = ok && g.ready(g.tabs->webViewForTab(tab), id, 6000) && g.tabs->miniRavelTabId() < 0 && g.hasRow(tab);
                        }
                    }
                    Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 1500);
                    ok = ok && !g.mini->isVisible() && agree();
                    if (g.tabs->tabById(tab))
                        g.tabs->closeTab(tab);
                    ++runs;
                    if (!ok)
                        bad << QStringLiteral("%1/%2/%3/%4ms(set=%5)").arg(move, upset, loading ? QStringLiteral("loading") : QStringLiteral("loaded")).arg(wait).arg(set);
                    if (g.mini->isVisible())
                        g.closeMini();
                    Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 1500);
                }
            }
        }
    }
    g.check(bad.isEmpty(), QStringLiteral("29.tab-closed-unloaded-or-crashed-mid-move"),
        QStringLiteral("%1 of %2 ok %3").arg(runs - bad.size()).arg(runs).arg(bad.join(QLatin1Char(' '))));
}

// Both moves at a fixed 120 Hz clock: no blank frame, and each frame's GUI-thread cost (animation
// step + polish + sync, as --verify-motion measures it). Frames go to $RAVEL_MINI_RAVEL_FRAMES_DIR.
void animationCase(Gate& g)
{
    QString const framesDir = qEnvironmentVariable("RAVEL_MINI_RAVEL_FRAMES_DIR").trimmed();
    int const other = g.openTab(QStringLiteral("z1"), {}, QStringLiteral("quiet"));
    int const tab = g.openTab(QStringLiteral("z2"), {}, QStringLiteral("quiet"));
    // The neighbour that fills the main window next has to have drawn once: any switch to a tab that never
    // has (this move or a plain click) shows the empty pane until its first frame.
    for (int const id : { other, tab }) {
        g.tabs->activateTab(id);
        Gate::waitUntil([&]() {
            auto* v = g.tabs->webViewForTab(id);
            return v && v->hasFrame() && v->frameFitsView(v->width(), v->height());
        }, 5000);
        Gate::pumpMs(100);
    }
    Gate::pumpMs(400);

    FixedStepAnimationDriver driver;
    driver.install();
    struct Run {
        QVector<double> cpu;
        int frames { 0 };
        int blank { 0 };
        QStringList csv;
    };
    // The fixture page is never dark or white in its middle: a blank pane would be.
    auto pageShows = [](QImage const& img, QQuickItem* area) {
        if (img.isNull() || !area)
            return false;
        qreal const dpr = img.devicePixelRatio();
        QRectF const r = area->mapRectToScene(area->boundingRect());
        int coloured = 0;
        int seen = 0;
        for (int y = 1; y < 10; ++y) {
            for (int x = 1; x < 10; ++x) {
                QPoint const p(static_cast<int>((r.x() + r.width() * x / 10.0) * dpr), static_cast<int>((r.y() + r.height() * y / 10.0) * dpr));
                if (!img.rect().contains(p))
                    continue;
                ++seen;
                QColor const c = img.pixelColor(p);
                if (c.alpha() > 0 && std::max({ c.red(), c.green(), c.blue() }) - std::min({ c.red(), c.green(), c.blue() }) > 12)
                    ++coloured;
            }
        }
        return seen > 0 && coloured * 3 > seen;
    };
    auto* canvas = g.window->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
    auto* miniCanvas = g.mini->findChild<QQuickItem*>(QStringLiteral("peekCanvasContainer"));
    auto run = [&](QString const& name, std::function<void()> const& act, int ms, bool save) {
        Run r;
        if (auto* e = qmlEngine(g.window))
            e->collectGarbage();
        for (int i = 0; i < 20; ++i) {
            driver.step();
            Gate::pumpMs(2);
        }
        double syncAt = -1;
        QMetaObject::Connection const c1 = QObject::connect(g.window, &QQuickWindow::afterSynchronizing, g.window, [&]() { syncAt = threadCpuMs(); }, Qt::DirectConnection);
        QMetaObject::Connection const c2 = QObject::connect(g.mini, &QQuickWindow::afterSynchronizing, g.mini, [&]() { syncAt = threadCpuMs(); }, Qt::DirectConnection);
        act();
        QCoreApplication::processEvents();
        int const steps = static_cast<int>(ms * 120 / 1000);
        for (int i = 0; i < steps; ++i) {
            // Give the page's process real time to draw, as it would have at 120 Hz.
            QElapsedTimer real;
            real.start();
            while (real.elapsed() < 8)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
            double const t0 = threadCpuMs();
            driver.step();
            double cost = threadCpuMs() - t0;
            syncAt = -1;
            double const m0 = threadCpuMs();
            QImage const mainImg = g.window->grabWindow();
            cost += (syncAt >= m0 ? syncAt : threadCpuMs()) - m0;
            QImage miniImg;
            bool const miniOn = g.mini->isVisible();
            if (miniOn) {
                syncAt = -1;
                double const p0 = threadCpuMs();
                miniImg = g.mini->grabWindow();
                cost += (syncAt >= p0 ? syncAt : threadCpuMs()) - p0;
            }
            r.cpu << cost;
            ++r.frames;
            double const card = miniOn ? g.mini->property("cardOpacity").toDouble() : 0.0;
            bool const mainOk = pageShows(mainImg, canvas);
            bool const miniOk = !miniOn || card < 0.35 || pageShows(miniImg, miniCanvas);
            if (!mainOk || !miniOk)
                ++r.blank;
            r.csv << QStringLiteral("%1,%2,%3,%4,%5,%6,%7,%8")
                         .arg(i).arg(i * 1000.0 / 120.0, 0, 'f', 1).arg(cost, 0, 'f', 3).arg(card, 0, 'f', 3)
                         .arg(g.mini->property("cardScale").toDouble(), 0, 'f', 4)
                         .arg(canvas ? canvas->property("settleOpacity").toDouble() : 1.0, 0, 'f', 3)
                         .arg(canvas ? canvas->property("settleScale").toDouble() : 1.0, 0, 'f', 4)
                         .arg(QStringLiteral("%1/%2").arg(mainOk).arg(miniOk));
            if (save && !framesDir.isEmpty()) {
                QImage both(mainImg.width() + 24 + g.mini->width(), std::max(mainImg.height(), g.mini->height()), QImage::Format_RGB32);
                both.fill(QColor(QStringLiteral("#26293a")));
                QPainter p(&both);
                p.drawImage(0, 0, mainImg);
                if (miniOn)
                    p.drawImage(mainImg.width() + 24, 0, miniImg);
                p.end();
                QDir().mkpath(QDir(framesDir).filePath(name));
                both.save(QDir(framesDir).filePath(QStringLiteral("%1/%2.png").arg(name).arg(i, 3, 10, QLatin1Char('0'))));
            }
        }
        QObject::disconnect(c1);
        QObject::disconnect(c2);
        if (save && !framesDir.isEmpty()) {
            QFile f(QDir(framesDir).filePath(name + QStringLiteral(".csv")));
            if (f.open(QIODevice::WriteOnly))
                f.write("frame,ms,gui_cpu_ms,mini_opacity,mini_scale,page_opacity,page_scale,main_ok/mini_ok\n" + r.csv.join(QLatin1Char('\n')).toUtf8() + "\n");
        }
        return r;
    };

    auto outMove = [&]() { g.menuOpenInMini(tab); };
    auto backMove = [&]() {
        QVariant ret;
        QMetaObject::invokeMethod(g.mini, "promoteToSpace", Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, g.tabs->currentWorkspaceId()));
    };
    Run out;
    Run back;
    QVector<double> outMax;
    QVector<double> backMax;
    for (int i = 0; i < 4; ++i) { // the first pair warms up
        Run const o = run(QStringLiteral("out"), outMove, 420, i == 1);
        Run const b = run(QStringLiteral("back"), backMove, 420, i == 1);
        out.blank += o.blank;
        back.blank += b.blank;
        for (Run const* r : { &o, &b })
            for (QString const& line : r->csv)
                if (!line.endsWith(QStringLiteral("1/1")))
                    std::cerr << "ravel-shell: verify-mini-ravel-move blank in run " << i << (r == &o ? " out: " : " back: ") << line.toStdString() << "\n";
        if (i == 0)
            continue;
        out.cpu += o.cpu;
        back.cpu += b.cpu;
        out.frames += o.frames;
        back.frames += b.frames;
        outMax << *std::max_element(o.cpu.begin(), o.cpu.end());
        backMax << *std::max_element(b.cpu.begin(), b.cpu.end());
    }
    driver.uninstall();
    bool const settled = !g.mini->isVisible() && g.mini->property("cardOpacity").toDouble() == 1.0
        && canvas && canvas->property("settleOpacity").toDouble() == 1.0 && g.tabs->activeTabId() == tab
        && g.server.loads(QStringLiteral("z2")) == 1;
    g.check(settled && out.blank == 0, QStringLiteral("27.no-blank-frame-on-the-way-out"), QStringLiteral("%1 blank, settled=%2").arg(out.blank).arg(settled));
    g.check(settled && back.blank == 0, QStringLiteral("28.no-blank-frame-on-the-way-back"), QStringLiteral("%1 blank").arg(back.blank));
    auto budget = [&](QString const& name, Run const& r, QVector<double> const& maxes) {
        double const p95 = percentile(r.cpu, 0.95);
        double const top = percentile(maxes, 0.5);
        g.check(p95 <= 4.0 && top <= 8.3, name,
            QStringLiteral("%1 frames, both windows: p50 %2 ms, p95 %3 ms (limit 4.0), median of the runs' slowest %4 ms (limit 8.3, one 120 Hz frame)")
                .arg(r.frames).arg(percentile(r.cpu, 0.5), 0, 'f', 2).arg(p95, 0, 'f', 2).arg(top, 0, 'f', 2));
    };
    budget(QStringLiteral("budget mini-ravel-out"), out, outMax);
    budget(QStringLiteral("budget mini-ravel-back"), back, backMax);
}

// What a tab's page gets when it loads, a page that started in Mini Ravel gets when it becomes a tab:
// one visit in History and its approved Boost. Sandboxed pages get neither.
void recordsCase(Gate& g)
{
    QTemporaryDir boosts;
    QFile script(boosts.filePath(QStringLiteral("127.0.0.1.js")));
    // The Boost runs in an isolated world. Count its DOM changes and reject a leaked global.
    QByteArray const source = "window.__boosts = 1; document.body.dataset.boosts = "
                              "String(Number(document.body.dataset.boosts || 0) + 1);";
    if (!script.open(QIODevice::WriteOnly) || script.write(source) != source.size()) {
        g.check(false, QStringLiteral("33.boost-written"));
        return;
    }
    script.close();
    RavelConfig::instance()->setBoostsAllowJs(true);
    auto* boostsManager = BoostsManager::instance();
    boostsManager->setBoostsDirForTesting(boosts.path(), /*watchDir=*/false);
    g.check(boostsManager->confirmScripts({ QStringLiteral("127.0.0.1") }, boostsManager->scriptRevision()),
        QStringLiteral("33.fixture-script-approved"));
    auto* history = HistoryStore::instance();
    VisitLog const log;
    struct Seen {
        int visits;
        int boosts;
        QString title;
        QString space;
    };
    auto seen = [&](RavelWebViewItem* view, QString const& id, QString const& kind = QStringLiteral("page")) {
        QString const url = HistoryStore::sanitizeUrlForHistory(g.server.url(id, kind));
        Seen out { log.visits(url),
            Gate::js(view, QStringLiteral("String(window.__boosts ? -1 : (document.body.dataset.boosts || 0))")).remove(QLatin1Char('"')).toInt(), {}, {} };
        for (HistoryEntry const& entry : history->entries()) {
            if (entry.url == url) {
                out.title = entry.title;
                out.space = entry.workspaceId;
            }
        }
        return out;
    };
    auto say = [](Seen const& s) { return QStringLiteral("visits %1, boosts %2, title '%3'").arg(s.visits).arg(s.boosts).arg(s.title); };
    QString const home = g.tabs->currentWorkspaceId();

    // An ordinary tab, there and back.
    int const tab = g.openTab(QStringLiteral("h1"), home);
    Gate::pumpMs(200);
    Seen const plain = seen(g.tabs->webViewForTab(tab), QStringLiteral("h1"));
    g.check(plain.visits == 1 && plain.boosts == 1, QStringLiteral("33.fixture-tab-is-in-history-and-boosted"), say(plain));
    g.menuOpenInMini(tab);
    Gate::pumpMs(300);
    Seen const out = seen(g.miniView(), QStringLiteral("h1"));
    g.openInSpace(home);
    Gate::pumpMs(300);
    Seen const back = seen(g.tabs->webViewForTab(tab), QStringLiteral("h1"));
    g.check(out.visits == 1 && out.boosts == 1 && back.visits == 1 && back.boosts == 1,
        QStringLiteral("34.out-and-back-adds-no-visit-and-no-second-boost"), say(out) + QStringLiteral(" | ") + say(back));

    auto born = [&](QString const& id, QString const& kind, QString const& ws, bool loaded) {
        QMetaObject::invokeMethod(g.mini, "openPeek", Q_ARG(QVariant, g.server.url(id, kind)), Q_ARG(QVariant, false));
        Gate::waitUntil([&]() { return g.miniView() != nullptr; }, 3000);
        if (loaded) {
            g.ready(g.miniView(), id);
            Gate::pumpMs(200);
        }
        int const moved = g.openInSpace(ws);
        Gate::waitUntil([&]() { return g.tabs->webViewForTab(moved) != nullptr; }, 3000);
        g.ready(g.tabs->webViewForTab(moved), id);
        Gate::pumpMs(400);
        return moved;
    };
    for (bool const loaded : { true, false }) {
        QString const id = loaded ? QStringLiteral("h2") : QStringLiteral("h3");
        QString const kind = loaded ? QStringLiteral("page") : QStringLiteral("slow");
        int const moved = born(id, kind, home, loaded);
        Seen const once = seen(g.tabs->webViewForTab(moved), id, kind);
        g.check(once.visits == 1 && once.title == QStringLiteral("Page ") + id && once.space == home && g.server.loads(id) == 1,
            loaded ? QStringLiteral("35.started-in-mini-ravel-then-a-tab-is-in-history-once")
                   : QStringLiteral("37.moved-while-loading-is-in-history-once"), say(once));
        g.check(once.boosts == 1 && g.server.loads(id) == 1,
            loaded ? QStringLiteral("36.started-in-mini-ravel-then-a-tab-runs-its-boost-once")
                   : QStringLiteral("38.moved-while-loading-runs-its-boost-once"), say(once));
        g.menuOpenInMini(moved);
        Gate::pumpMs(200);
        g.openInSpace(home);
        Gate::pumpMs(200);
        Seen const again = seen(g.tabs->webViewForTab(moved), id, kind);
        g.check(again.visits == once.visits && again.boosts == once.boosts,
            loaded ? QStringLiteral("39.out-and-back-again-adds-nothing") : QStringLiteral("40.out-and-back-again-adds-nothing-after-loading"), say(again));
    }

    // Sandboxed: the page moves live there too, and History never hears of it.
    QString const sandbox = g.tabs->createWorkspace(QStringLiteral("Quiet Box"), QString(), QColor(QStringLiteral("#F7768E")));
    RavelConfig::instance()->setSpaceLoginsMode(sandbox, QStringLiteral("sandboxed"));
    Gate::pumpMs(200);
    g.tabs->switchWorkspace(sandbox);
    for (bool const loaded : { true, false }) {
        QString const id = loaded ? QStringLiteral("h4") : QStringLiteral("h5");
        QString const kind = loaded ? QStringLiteral("page") : QStringLiteral("slow");
        int const moved = born(id, kind, sandbox, loaded);
        auto* view = g.tabs->webViewForTab(moved);
        Seen const none = seen(view, id, kind);
        g.check(view && view->isPageViewPrivate() && none.visits == 0 && none.title.isEmpty() && none.boosts == 0 && g.server.loads(id) == 1,
            loaded ? QStringLiteral("41.sandboxed-page-moves-without-history") : QStringLiteral("42.sandboxed-page-moved-while-loading-stays-out-of-history"),
            say(none));
    }
    g.tabs->switchWorkspace(home);
    boostsManager->setBoostsDirForTesting(QString(), /*watchDir=*/false);
    RavelConfig::instance()->setBoostsAllowJs(false);
}

// Undo of a move to a Space with other logins, while that tab's page is in Mini Ravel.
void undoCase(Gate& g)
{
    QString const home = g.tabs->currentWorkspaceId();
    QString const sandbox = g.tabs->createWorkspace(QStringLiteral("Undo Box"), QString(), QColor(QStringLiteral("#F7768E")));
    RavelConfig::instance()->setSpaceLoginsMode(sandbox, QStringLiteral("sandboxed"));
    Gate::pumpMs(200);
    g.tabs->switchWorkspace(home);
    g.openTab(QStringLiteral("un0"), home);
    int const tab = g.openTab(QStringLiteral("un1"), home);
    // Undo lasts until the Space on screen changes, so the tab goes there without being shown.
    bool const moved = g.tabs->moveTabToWorkspace(tab, sandbox, { { QStringLiteral("confirmBoundary"), true } })
                           .value(QStringLiteral("ok")).toBool();
    g.menuOpenInMini(tab);
    bool const loaded = g.ready(g.miniView(), QStringLiteral("un1"));
    Gate::pumpMs(200);
    bool const hosted = g.miniView() && g.miniView()->isPageViewPrivate() && g.tabs->miniRavelTabId() == tab;
    bool const keptPrivate = !g.tabs->undoLastWorkspaceMove()
        && g.tabs->miniRavelTabId() == tab && g.miniView() && g.miniView()->isPageViewPrivate();
    bool const undone = keptPrivate && g.tabs->undoLastWorkspaceMove(/*confirmBoundary=*/true);
    Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 2500);
    bool const closed = !g.mini->isVisible() && g.tabs->miniRavelTabId() < 0;
    Gate::pumpMs(150);
    bool const row = g.hasRow(tab) && g.tabs->tabById(tab)->workspaceId == home && g.urlCount(QStringLiteral("un1")) == 1;
    g.tabs->activateTab(tab);
    Gate::waitUntil([&]() { return g.tabs->webViewForTab(tab) && g.tabs->webViewForTab(tab)->hasLivePage(); }, 5000);
    auto* view = g.tabs->webViewForTab(tab);
    bool const works = g.ready(view, QStringLiteral("un1"), 6000) && !view->isPageViewPrivate();
    g.check(moved && loaded && hosted && undone && closed && row && works,
        QStringLiteral("43.undo-to-other-logins-closes-mini-ravel-and-brings-the-tab-home"),
        QStringLiteral("moved=%1 loaded=%2 hosted=%3 undone=%4 closed=%5 row=%6 works=%7")
            .arg(moved).arg(loaded).arg(hosted).arg(undone).arg(closed).arg(row).arg(works));
    if (g.mini->isVisible())
        g.closeMini();
}

// "This site wants to download multiple files" waits for its answer across the move.
void downloadPromptCase(Gate& g)
{
    QString const id = QStringLiteral("d1");
    QMetaObject::invokeMethod(g.mini, "openPeek", Q_ARG(QVariant, g.server.url(id)), Q_ARG(QVariant, false));
    Gate::waitUntil([&]() { return g.miniView() != nullptr; }, 3000);
    bool const loaded = g.ready(g.miniView(), id);
    auto* guard = DownloadGuard::instance();
    // As the engine asks, before anything is saved.
    auto ask = [&](RavelWebViewItem* view, int n) {
        return view && guard->decideDownload(g.server.url(QStringLiteral("file%1").arg(n), QStringLiteral("none")),
            QStringLiteral("file%1.bin").arg(n), false, view->engineViewId(), true);
    };
    int saved = 0;
    for (int i = 0; i < 4; ++i)
        saved += ask(g.miniView(), i);
    int const before = guard->promptCount(g.miniView());
    int const tab = g.openInSpace(g.tabs->currentWorkspaceId());
    Gate::pumpMs(300);
    auto* view = g.tabs->webViewForTab(tab);
    int const after = guard->promptCount(view);
    saved += ask(view, 4);
    int const joined = guard->promptCount(view);
    guard->answerPrompt(view, false);
    bool const answered = !guard->promptPending(view);
    guard->resetSitePermissions(DownloadGuard::siteKeyForUrl(g.server.url(id)));
    g.check(loaded && saved == 1 && before == 3 && after == 3 && joined == 4 && answered,
        QStringLiteral("44.waiting-download-question-moves-with-the-page"),
        QStringLiteral("saved %1, waiting %2 -> %3, then %4, answered=%5").arg(saved).arg(before).arg(after).arg(joined).arg(answered));
}

// RAV-189: a clicked link loads in Mini Ravel with the page's own navigation, once and with its referrer.
// Here that meets a tab's page already in Mini Ravel, and a page that moves on into a tab.
void linkCase(Gate& g)
{
    QString const home = g.tabs->currentWorkspaceId();
    auto* config = RavelConfig::instance();
    VisitLog const log;
    auto held = []() { return RavelWebViewItem::liveLinkNavigationsForTesting(); };
    auto nothingHeld = [&]() { return Gate::waitUntil([&]() { return held() == 0; }, 6000); };
    auto to = [](QString const& id) { return id + QStringLiteral("-to"); };
    auto openSource = [&](QString const& id, QString const& kind) {
        int const tab = g.tabs->createTabInWorkspace(home, g.server.urlAlone(id, kind), true);
        Gate::waitUntil([&]() { return g.tabs->webViewForTab(tab) != nullptr; }, 3000);
        g.ready(g.tabs->webViewForTab(tab), id);
        Gate::pumpMs(80);
        return tab;
    };
    auto click = [](RavelWebViewItem* view) {
        if (!view)
            return;
        view->forceActiveFocus();
        view->sendSyntheticClickForTesting(140, 140, Qt::LeftButton, Qt::NoModifier);
    };
    auto once = [&](QString const& id) { return g.server.loads(id) == 1 && g.server.referrer(id) == g.server.originAlone(); };
    // Mini Ravel shows its own page for this link, not a tab's.
    auto linkInMini = [&](QString const& id) {
        return Gate::waitUntil([&]() { return g.miniView() && g.tabs->miniRavelTabId() < 0 && g.miniView()->url().endsWith(QStringLiteral("id=") + id); }, 5000);
    };

    // A link clicked while another tab is in Mini Ravel leaves that window alone.
    auto additionalLink = [&](QString const& id) {
        int tab = -1;
        Gate::waitUntil([&]() {
            tab = g.tabs->miniRavelWithAddress(g.server.url(id, QStringLiteral("slow")), home, false);
            return tab > 0 && g.tabs->webViewForTab(tab);
        }, 5000);
        return tab;
    };
    {
        int const guest = g.openTab(QStringLiteral("lg"), home);
        auto const engineId = static_cast<quint64>(g.tabs->webViewForTab(guest)->engineViewId());
        int const source = openSource(QStringLiteral("l1"), QStringLiteral("link"));
        g.menuOpenInMini(guest);
        bool const hosted = g.tabs->miniRavelTabId() == guest;
        click(g.tabs->webViewForTab(source));
        int const link = additionalLink(to(QStringLiteral("l1")));
        bool const shown = link > 0 && g.ready(g.tabs->webViewForTab(link), to(QStringLiteral("l1")));
        auto* back = g.tabs->webViewForTab(guest);
        bool const guestStays = g.tabs->miniRavelTabId() == guest && back && static_cast<quint64>(back->engineViewId()) == engineId && back->hasLivePage()
            && g.server.loads(QStringLiteral("lg")) == 1;
        bool const released = nothingHeld();
        g.check(hosted && shown && guestStays && released && once(to(QStringLiteral("l1"))),
            QStringLiteral("45.link-clicked-while-a-tab-is-in-mini-ravel"),
            QStringLiteral("hosted=%1 shown=%2 guestStays=%3 released=%4 loads=%5 from=%6").arg(hosted).arg(shown).arg(guestStays).arg(released)
                .arg(g.server.loads(to(QStringLiteral("l1")))).arg(g.server.referrer(to(QStringLiteral("l1")))));
        g.tabs->closeTab(link);
        g.tabs->activateTab(guest);
        g.tabs->closeTab(source);
        g.tabs->closeTab(guest);
    }

    // Links clicked in a tab's page that is in Mini Ravel: a new-tab link opens a tab, another site's
    // address opens in place, and nothing stays held although the tab is pinned (its links open in Mini Ravel).
    {
        QString const pinnedLinks = config->peekPinnedLinks();
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        int const blank = openSource(QStringLiteral("l2"), QStringLiteral("link"));
        g.tabs->setTabPinned(blank, true);
        g.menuOpenInMini(blank);
        Gate::pumpMs(100);
        qsizetype const count = g.tabs->tabs().size();
        click(g.miniView());
        bool const opened = Gate::waitUntil([&]() { return g.tabs->tabs().size() == count + 1 && g.urlCount(to(QStringLiteral("l2"))) == 1; }, 5000);
        int const made = g.tabs->activeTabId();
        bool const loaded = opened && g.ready(g.tabs->webViewForTab(made), to(QStringLiteral("l2")));
        bool const stillOut = g.tabs->miniRavelTabId() == blank;
        g.tabs->activateTab(blank);
        g.tabs->closeTab(made);

        int const same = openSource(QStringLiteral("l3"), QStringLiteral("samelink"));
        g.tabs->setTabPinned(same, true);
        g.menuOpenInMini(same);
        Gate::pumpMs(100);
        click(g.miniView());
        bool const inPlace = g.ready(g.miniView(), to(QStringLiteral("l3"))) && g.tabs->miniRavelTabId() == same;
        bool const released = nothingHeld();
        g.check(opened && loaded && stillOut && inPlace && released && g.server.loads(to(QStringLiteral("l2"))) == 1 && once(to(QStringLiteral("l3"))),
            QStringLiteral("46.links-in-a-tabs-page-in-mini-ravel-open-as-usual-and-let-go"),
            QStringLiteral("opened=%1 loaded=%2 stillOut=%3 inPlace=%4 released=%5 held=%6").arg(opened).arg(loaded).arg(stillOut).arg(inPlace).arg(released).arg(held()));
        g.tabs->activateTab(same);
        for (int const tab : { blank, same }) {
            g.tabs->setTabPinned(tab, false);
            g.tabs->closeTab(tab);
        }
        config->setPeekPinnedLinks(pinnedLinks);
    }

    // RAV-210: an Essential in Mini Ravel keeps its own page when a link opens beside it.
    {
        QString const pinnedLinks = config->peekPinnedLinks();
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        int const other = g.openTab(QStringLiteral("l4x"), home);
        int const essential = openSource(QStringLiteral("l4"), QStringLiteral("samelink"));
        g.tabs->setTabEssential(essential, true);
        auto const engineId = static_cast<quint64>(g.tabs->webViewForTab(essential)->engineViewId());
        QString const born = Gate::js(g.tabs->webViewForTab(essential), QStringLiteral("window.__born=String(Math.random())"));
        auto essentialKept = [&]() {
            auto* view = g.tabs->webViewForTab(essential);
            auto const* entry = g.tabs->tabById(essential);
            return entry && entry->isEssential && entry->url == g.server.urlAlone(QStringLiteral("l4"), QStringLiteral("samelink"))
                && view && view->hasLivePage() && static_cast<quint64>(view->engineViewId()) == engineId
                && !born.isEmpty() && Gate::js(view, QStringLiteral("window.__born")) == born;
        };
        // From behind another tab, so going back to the tile must not bring the Essential forward.
        g.tabs->activateTab(other);
        g.menuOpenInMini(essential);
        Gate::pumpMs(100);
        bool const hosted = g.tabs->miniRavelTabId() == essential;
        click(g.miniView());
        int const link = additionalLink(to(QStringLiteral("l4")));
        bool const shown = link > 0 && g.ready(g.tabs->webViewForTab(link), to(QStringLiteral("l4")));
        bool const kept = essentialKept();
        bool const behind = g.tabs->activeTabId() == other && g.mini->property("peekFromEssential").toBool();
        bool const released = nothingHeld();
        g.check(hosted && shown && kept && behind && released && once(to(QStringLiteral("l4"))),
            QStringLiteral("48.link-in-an-essential-in-mini-ravel-leaves-the-essential-on-its-page"),
            QStringLiteral("hosted=%1 shown=%2 kept=%3 behind=%4 released=%5 loads=%6 from=%7").arg(hosted).arg(shown).arg(kept).arg(behind)
                .arg(released).arg(g.server.loads(to(QStringLiteral("l4")))).arg(g.server.referrer(to(QStringLiteral("l4")))));
        g.tabs->closeTab(link);

        // Ctrl+click opens a tab as before, and the Essential stays in Mini Ravel.
        Gate::pumpMs(100);
        if (auto* view = g.miniView()) {
            view->forceActiveFocus();
            view->sendSyntheticClickForTesting(140, 140, Qt::LeftButton, Qt::ControlModifier);
        }
        bool const ctrlTab = Gate::waitUntil([&]() { return g.urlCount(to(QStringLiteral("l4"))) == 1; }, 5000);
        bool const ctrlStays = g.tabs->miniRavelTabId() == essential && essentialKept();
        for (TabEntry const& each : g.tabs->tabs())
            if (each.url.endsWith(QStringLiteral("id=") + to(QStringLiteral("l4"))))
                g.tabs->closeTab(each.id);

        // Turned off in Settings: the link opens in the Essential itself, in Mini Ravel.
        config->setPeekPinnedLinks(QStringLiteral("normal"));
        click(g.miniView());
        bool const inPlace = Gate::waitUntil([&]() {
            return g.tabs->miniRavelTabId() == essential && g.miniView() && g.miniView()->url().endsWith(QStringLiteral("id=") + to(QStringLiteral("l4")));
        }, 5000) && g.ready(g.miniView(), to(QStringLiteral("l4")));
        g.check(ctrlTab && ctrlStays && inPlace && nothingHeld(),
            QStringLiteral("49.essential-in-mini-ravel-ctrl-click-and-the-switch-work-as-before"),
            QStringLiteral("ctrlTab=%1 ctrlStays=%2 inPlace=%3 held=%4").arg(ctrlTab).arg(ctrlStays).arg(inPlace).arg(held()));
        g.closeMini();
        g.tabs->activateTab(other);
        g.tabs->setTabEssential(essential, false);
        g.tabs->closeTab(essential);
        g.tabs->closeTab(other);
        config->setPeekPinnedLinks(pinnedLinks);
    }

    // The link's page moves on into a tab at each stage, also after the tab it came from is gone.
    QStringList bad;
    int runs = 0;
    for (QString const& when : { QStringLiteral("early"), QStringLiteral("requested"), QStringLiteral("finishing"), QStringLiteral("loaded") }) {
        for (QString const& source : { QStringLiteral("stays"), QStringLiteral("close"), QStringLiteral("unload"), QStringLiteral("kill") }) {
            QString const id = QStringLiteral("lk%1").arg(++runs);
            int const tab = openSource(id, QStringLiteral("link"));
            auto* view = g.tabs->webViewForTab(tab);
            QList<qint64> const pids = view ? view->collectHostingPids() : QList<qint64>();
            click(view);
            bool const shown = linkInMini(to(id));
            bool const heldAtFirst = held() > 0;
            if (source == QStringLiteral("close"))
                g.tabs->closeTab(tab);
            else if (source == QStringLiteral("unload"))
                g.tabs->unloadTab(tab);
            else if (source == QStringLiteral("kill"))
                for (qint64 const pid : pids)
                    if (pid > 1 && pid != QCoreApplication::applicationPid())
                        ::kill(static_cast<pid_t>(pid), SIGKILL);
            int moved = -1;
            auto promote = [&]() {
                QVariant ret;
                QMetaObject::invokeMethod(g.mini, "promoteToSpace", Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, home));
                moved = ret.toInt();
            };
            bool reached = true;
            if (when == QStringLiteral("requested")) {
                reached = Gate::waitUntil([&]() { return g.server.loads(to(id)) == 1; }, 5000);
            } else if (when == QStringLiteral("loaded")) {
                reached = g.ready(g.miniView(), to(id)) && nothingHeld();
            } else if (when == QStringLiteral("finishing") && g.miniView()) {
                // The very next thing after the load finishes, before Ravel's own clean-up of the link.
                auto done = std::make_shared<bool>(false);
                QObject::connect(g.miniView(), &RavelWebViewItem::loadFinished, g.mini, [&promote, done]() {
                    if (!std::exchange(*done, true))
                        promote();
                }, Qt::QueuedConnection);
                reached = Gate::waitUntil([&]() { return moved >= 0; }, 8000);
            }
            if (when != QStringLiteral("finishing"))
                promote();
            Gate::waitUntil([&]() { return g.tabs->webViewForTab(moved) != nullptr; }, 3000);
            bool const works = moved >= 0 && g.ready(g.tabs->webViewForTab(moved), to(id));
            bool const released = nothingHeld();
            Gate::pumpMs(150);
            int const visits = log.visits(g.server.url(to(id), QStringLiteral("slow")));
            bool const ok = shown && heldAtFirst && reached && works && released && visits == 1 && once(to(id)) && g.urlCount(to(id)) == 1;
            if (!ok)
                bad << QStringLiteral("%1/%2(shown=%3 heldAtFirst=%4 reached=%5 works=%6 released=%7 visits=%8 loads=%9 from=%10)")
                           .arg(when, source).arg(shown).arg(heldAtFirst).arg(reached).arg(works).arg(released).arg(visits)
                           .arg(g.server.loads(to(id))).arg(g.server.referrer(to(id)));
            Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 2500);
            for (int const each : { moved, tab })
                if (g.tabs->tabById(each))
                    g.tabs->closeTab(each);
        }
    }
    g.check(bad.isEmpty(), QStringLiteral("47.link-page-moves-into-a-tab-once-with-its-referrer-and-lets-go"),
        QStringLiteral("%1 of %2 ok %3").arg(runs - bad.size()).arg(runs).arg(bad.join(QLatin1Char(' '))));
}

} // namespace

bool runVerifyMiniRavelMove(VerifyContext& ctx)
{
    auto gate = std::make_shared<Gate>();
    auto* engine = ctx.engine;
    auto* warnings = ctx.qmlWarnings;
    auto* bridge = ctx.agentBridgeService;
    QObject* root = engine->rootObjects().isEmpty() ? nullptr : engine->rootObjects().first();
    gate->window = qobject_cast<QQuickWindow*>(root);
    gate->mini = root ? root->findChild<QQuickWindow*>(QStringLiteral("peekWindow")) : nullptr;
    gate->tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    if (!gate->window || !gate->mini || !gate->tabs || !gate->server.start()) {
        std::cerr << "ravel-shell: verify-mini-ravel-move FAILED: missing window, Mini Ravel, tabs or fixture server\n";
        return false;
    }
    QTimer::singleShot(200, ctx.app, [gate, warnings, bridge]() {
        Gate& g = *gate;
        auto* config = RavelConfig::instance();
        QString const home = g.tabs->currentWorkspaceId();
        config->setSpaceAutomationTrust(home, QStringLiteral("full-control"));
        config->setSpaceAutomationAllowAuth(home, true);
        config->addSpaceAutomationDomain(home, QStringLiteral("127.0.0.1"));
        config->setAutomationEnabled(true);

        QString const only = qEnvironmentVariable("RAVEL_MINI_RAVEL_ONLY");
        auto wants = [&](char const* name) { return only.isEmpty() || only.split(QLatin1Char(',')).contains(QLatin1String(name)); };
        if (wants("hover"))
            hoverCardCase(g);
        if (wants("loose"))
            looseTabCase(g);
        if (wants("folder"))
            folderCase(g);
        if (wants("pinned"))
            savedSpotCase(g, false, nullptr);
        if (wants("essential"))
            savedSpotCase(g, true, bridge);
        if (wants("born"))
            bornInMiniCase(g, QStringLiteral("m1"), home, true, QStringLiteral("18.started-in-mini-ravel-moves-live-into-a-tab"));
        if (wants("logins"))
            loginsCase(g);
        if (wants("records"))
            recordsCase(g);
        if (wants("undo"))
            undoCase(g);
        if (wants("downloads"))
            downloadPromptCase(g);
        if (wants("links"))
            linkCase(g);
        if (wants("close"))
            closeCase(g);
        if (wants("restart"))
            replaceAndRestartCase(g);
        if (wants("upset"))
            upsetCase(g);
        if (wants("motion"))
            animationCase(g);
        g.check(warnings->isEmpty(), QStringLiteral("31.no-qml-warnings"), warnings->isEmpty() ? QString() : warnings->first().toString());

        if (wants("quit")) {
            // Quitting with two tabs in Mini Ravel: Ravel closes and both are still there to be saved.
            int const tab = g.openTab(QStringLiteral("e1"));
            int const second = g.openTab(QStringLiteral("e2"));
            g.menuOpenInMini(tab);
            g.menuOpenInMini(second);
            bool const out = !g.hasRow(tab) && !g.hasRow(second) && g.miniView();
            g.window->close();
            Gate::waitUntil([&]() { return !g.window->isVisible(); }, 4000);
            // A page out in Mini Ravel is never saved as such, so the next start has its tab in the sidebar.
            auto kept = [&](int id) { return g.tabs->tabById(id) && !g.tabs->tabById(id)->miniRavelLink; };
            auto const windows = g.window->findChildren<QQuickWindow*>();
            g.check(out && !g.window->isVisible() && std::none_of(windows.begin(), windows.end(), [](QQuickWindow* w) { return w->isVisible(); })
                    && kept(tab) && g.tabs->isTabVisibleInSidebar(tab) && kept(second),
                QStringLiteral("32.quitting-keeps-the-tab"));
        }
        std::cout << "ravel-shell: verify-mini-ravel-move summary: passes=" << g.passes << " failures=" << g.failures << "\n" << std::flush;
        g.server.stop();
        QCoreApplication::exit(g.failures == 0 ? 0 : 1);
    });
    return true;
}

} // namespace Ravel
