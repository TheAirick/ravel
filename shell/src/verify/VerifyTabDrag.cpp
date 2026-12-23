#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/SidebarListModel.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QStringList>
#include <QStyleHints>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>

namespace Ravel {

namespace {

// RAV-263: a drag never opens the tab it carries, and a plain click opens it when the button is let
// go. Every press, move and release here is a QMouseEvent sent to the shell's own offscreen window.
// Each page is one flat colour, so "the page in front" is read from the picture as well as the model.
struct TabDragVerify {
    enum class Hold { Normal, Fast, Slow, Stalled };

    VerifyContext& ctx;
    QQuickWindow* win { nullptr };
    TabManager* tabs { nullptr };
    QQuickItem* sidebar { nullptr };
    QQuickItem* list { nullptr };
    QQuickItem* essentials { nullptr };
    QObject* drag { nullptr };
    QString shotDir { qEnvironmentVariable("RAVEL_TAB_DRAG_SHOT_DIR") };
    int failures { 0 };
    int checks { 0 };

    int home { -1 };           // the tab being looked at
    QColor homeColor;
    QPointF pagePoint;         // where the page's colour is read
    QList<QPair<int, QColor>> pages;
    int activeChanges { 0 };
    QStringList lifecycleEvents;

    explicit TabDragVerify(VerifyContext& c)
        : ctx(c)
    {
    }

    void report(QString const& name, bool ok, QString const& detail = {})
    {
        ++checks;
        if (!ok)
            ++failures;
        std::cout << "ravel-shell: verify-tab-drag [" << name.toStdString() << "] " << (ok ? "PASS" : "FAIL")
                  << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                  << std::flush;
    }

    void pump(int ms = 0)
    {
        QElapsedTimer t;
        t.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
            if (ms > 0)
                QThread::msleep(2);
        } while (t.elapsed() < ms);
    }

    bool waitFor(std::function<bool()> const& pred, int timeoutMs)
    {
        QElapsedTimer t;
        t.start();
        while (!pred()) {
            if (t.elapsed() > timeoutMs)
                return false;
            pump(8);
        }
        return true;
    }

    // ---- Pages ----

    static QString pageUrl(QString const& title, QColor const& color)
    {
        return QStringLiteral("data:text/html;charset=utf-8,") + QString::fromUtf8(QUrl::toPercentEncoding(
            QStringLiteral("<title>%1</title><style>html,body{margin:0;height:100%;background:%2}</style>").arg(title, color.name())));
    }

    int makeTab(QString const& title, QColor const& color, bool activate = false)
    {
        int const id = tabs->createTab(pageUrl(title, color), activate);
        pages.append({ id, color });
        return id;
    }

    static bool near(QColor const& a, QColor const& b)
    {
        return std::abs(a.red() - b.red()) < 12 && std::abs(a.green() - b.green()) < 12 && std::abs(a.blue() - b.blue()) < 12;
    }

    QColor colorAt(QImage const& img, QPointF scenePt) const
    {
        qreal const dpr = img.devicePixelRatio();
        QPoint const p(qRound(scenePt.x() * dpr), qRound(scenePt.y() * dpr));
        return img.rect().contains(p) ? img.pixelColor(p) : QColor();
    }

    RavelWebViewItem* view(int id) const
    {
        auto const* t = tabs->tabById(id);
        return t ? t->webView.data() : nullptr;
    }

    bool onScreen(int id) const
    {
        auto* v = view(id);
        return v && v->isVisible() && v->width() > 1;
    }

    // ---- Items ----

    static QQuickItem* itemFrom(QObject* on, char const* fn, QVariant const& arg)
    {
        QVariant v;
        if (on)
            QMetaObject::invokeMethod(on, fn, Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, arg));
        return qobject_cast<QQuickItem*>(v.value<QObject*>());
    }

    static QQuickItem* findInTree(QQuickItem* root, QString const& name)
    {
        if (!root)
            return nullptr;
        if (root->objectName() == name)
            return root;
        for (QQuickItem* c : root->childItems()) {
            if (QQuickItem* hit = findInTree(c, name))
                return hit;
        }
        return nullptr;
    }

    QQuickItem* row(int id) const { return itemFrom(list, "rowItemForTab", id); }
    QQuickItem* tile(int id) const { return itemFrom(essentials, "tileForTab", id); }

    static QPointF at(QQuickItem* it, qreal fx = 0.5, qreal fy = 0.5)
    {
        return it ? it->mapToScene(QPointF(it->width() * fx, it->height() * fy)) : QPointF(-1, -1);
    }

    int rowIndex(int id) const
    {
        auto* m = qobject_cast<SidebarListModel*>(list->findChild<QObject*>(QStringLiteral("sidebarListModel")));
        return m ? m->rowIndexForTab(id) : -1;
    }

    int tabIndex(int id) const
    {
        for (int i = 0; i < tabs->tabs().size(); ++i) {
            if (tabs->tabs().at(i).id == id)
                return i;
        }
        return -1;
    }

    QObject* chromeHost() const
    {
        auto* loader = win->findChild<QObject*>(QStringLiteral("chromeHostLoader"));
        return loader ? loader->property("item").value<QObject*>() : nullptr;
    }

    // ---- Input ----

    void mouse(QEvent::Type type, QPointF pt, Qt::MouseButton b, Qt::MouseButtons held, Qt::KeyboardModifiers mods = Qt::NoModifier)
    {
        QMouseEvent ev(type, pt, win->mapToGlobal(pt), b, held, mods);
        QCoreApplication::sendEvent(win, &ev);
    }
    void press(QPointF pt, Qt::KeyboardModifiers mods = Qt::NoModifier) { mouse(QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton, mods); }
    void moveTo(QPointF pt, bool held = true) { mouse(QEvent::MouseMove, pt, Qt::NoButton, held ? Qt::LeftButton : Qt::NoButton); }
    void release(QPointF pt, Qt::KeyboardModifiers mods = Qt::NoModifier) { mouse(QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton, mods); }
    void escape()
    {
        for (auto type : { QEvent::KeyPress, QEvent::KeyRelease }) {
            QKeyEvent ev(type, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(win, &ev);
        }
    }

    // ---- What a drag must leave alone ----

    // Everything that opening, waking or using a tab writes.
    QString trace(int id) const
    {
        auto const* t = tabs->tabById(id);
        if (!t)
            return QStringLiteral("gone");
        return QStringLiteral("loaded=%1 unloaded=%2 life=%3 activated=%4 used=%5 visited=%6/%7 idle=%8 active=%9")
            .arg(t->isLoaded).arg(t->explicitlyUnloaded).arg(static_cast<int>(t->lifecycleState))
            .arg(t->lastActivatedMs).arg(t->lastUsedMs).arg(t->userVisited).arg(t->lastVisitedMs)
            .arg(t->lastIdleSinceMs).arg(t->lastActiveMs);
    }

    // Where every tab is, plus the trace of each one but the tab in front (its clock runs).
    QString everything() const
    {
        QStringList out;
        for (TabEntry const& t : tabs->tabs()) {
            out << QStringLiteral("%1 e%2 p%3 g[%4] k[%5] s[%6] w[%7] a%8 ")
                       .arg(t.id).arg(t.isEssential).arg(t.isPinned).arg(t.groupId, t.stackId, t.splitGroupId, t.workspaceId).arg(t.isActive)
                    + (t.id == home ? QString() : trace(t.id));
        }
        return out.join(QLatin1Char('\n')) + tabs->activeWorkspaceId();
    }

    struct Seen {
        int frames { 0 };
        int notHome { 0 };       // the page point showed another colour than the page being looked at
        int otherActive { 0 };
        int carriedOnScreen { 0 };
        bool dragSeen { false };
    } seen;
    int carried { -1 };
    int splitPane { -1 };

    // One rendered frame, compared.
    void frame()
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 4);
        QImage const img = win->grabWindow();
        ++seen.frames;
        if (!near(colorAt(img, pagePoint), homeColor))
            ++seen.notHome;
        if (tabs->activeTabId() != home)
            ++seen.otherActive;
        if (carried >= 0 && carried != home && onScreen(carried))
            ++seen.carriedOnScreen;
        seen.dragSeen = seen.dragSeen || drag->property("active").toBool();
    }
    void frames(int n)
    {
        for (int i = 0; i < n; ++i) {
            frame();
            QThread::msleep(4);
        }
    }
    void framesFor(int ms)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms)
            frames(1);
    }

    bool stayed() const { return seen.frames > 0 && seen.notHome == 0 && seen.otherActive == 0 && seen.carriedOnScreen == 0; }
    QString seenText() const
    {
        return QStringLiteral("%1 frames, page in front changed in %2, other tab active in %3, dragged page on screen in %4, active tab changed %5x")
            .arg(seen.frames).arg(seen.notHome).arg(seen.otherActive).arg(seen.carriedOnScreen).arg(activeChanges);
    }

    void beginWatch(int carriedId)
    {
        seen = {};
        carried = carriedId;
        activeChanges = 0;
        lifecycleEvents.clear();
    }

    void shot(QString const& name)
    {
        if (!shotDir.isEmpty())
            win->grabWindow().save(QDir(shotDir).filePath(name + QStringLiteral(".png")));
    }

    void goHome()
    {
        mouse(QEvent::MouseMove, QPointF(win->width() - 60, win->height() - 60), Qt::NoButton, Qt::NoButton);
        tabs->activateTab(home);
        QObject* popover = win->findChild<QObject*>(QStringLiteral("stackPopover"));
        if (popover && popover->property("visible").toBool())
            QMetaObject::invokeMethod(popover, "close");
        waitFor([&]() { return onScreen(home) && near(colorAt(win->grabWindow(), pagePoint), homeColor); }, 8000);
        pump(260);
    }

    // Presses on `from` and moves off it until the drag runs.
    void lift(QPointF from, Hold hold)
    {
        qreal const d = QGuiApplication::styleHints()->startDragDistance();
        QPointF const off(from.x() + 2, from.y() + d + 2);
        if (hold == Hold::Stalled) {
            // A busy PC: the press waits in the queue, then everything arrives at once.
            press(from);
            QThread::msleep(420);
            moveTo(off);
            frames(1);
            return;
        }
        press(from);
        if (hold == Hold::Fast) {
            moveTo(off);
            return;
        }
        if (hold == Hold::Slow)
            framesFor(900);
        else
            frames(3);
        // The first pixels of a drag, before it counts as one.
        moveTo(from + QPointF(1, d * 0.5));
        frames(1);
        moveTo(off);
        frames(2);
    }

    void glide(QPointF from, QPointF to, int steps, bool watch = true)
    {
        for (int i = 1; i <= steps; ++i) {
            moveTo(from + (to - from) * (qreal(i) / steps));
            if (watch)
                frame();
        }
    }

    // Moves to a target that the drag itself may move aside, until it is under the pointer.
    QPointF chase(QPointF from, std::function<QPointF()> const& target, int steps = 6)
    {
        QPointF p = from;
        for (int i = 0; i < 5; ++i) {
            QPointF const to = target();
            glide(p, to, i == 0 ? steps : 2);
            p = to;
            framesFor(150); // gapSlide
            if (QLineF(target(), to).length() < 1.0)
                break;
        }
        return p;
    }

    QString dwell() const { return drag->property("dwellKind").toString() + (drag->property("dwellReady").toBool() ? QStringLiteral("!") : QString()); }

    // ---- Checks ----

    struct Source {
        QString name;
        int id;
        std::function<QPointF()> point;
    };

    // Press, hold and drag, then Escape or a drop on the page: the page stays, nothing is left behind.
    void checkCancelled(Source const& s, Hold hold, bool byEscape, QString const& tag)
    {
        goHome();
        QString const before = everything();
        QPointF const from = s.point();
        // On the page, but clear of the point its colour is read at: the drag's own label follows
        // the pointer.
        QPointF const page(pagePoint.x(), pagePoint.y() - 220);
        beginWatch(s.id);
        lift(from, hold);
        QPointF const mid = from + QPointF(6, 46);
        glide(from, mid, hold == Hold::Fast ? 2 : 6, hold != Hold::Fast);
        frame();
        if (byEscape) {
            escape();
            frames(2);
            release(mid);
        } else {
            glide(mid, page, hold == Hold::Fast ? 2 : 6, hold != Hold::Fast);
            release(page);
        }
        framesFor(300);
        QString const after = everything();
        bool const ok = seen.dragSeen && stayed() && activeChanges == 0 && lifecycleEvents.isEmpty() && before == after;
        report(QStringLiteral("cancel: %1, %2").arg(s.name, tag), ok,
            QStringLiteral("drag ran %1, %2, sleep events [%3], nothing else changed %4")
                .arg(seen.dragSeen).arg(seenText(), lifecycleEvents.join(QLatin1Char(' '))).arg(before == after));
        if (before != after && qEnvironmentVariableIsSet("RAVEL_TAB_DRAG_DEBUG"))
            std::cout << "before:\n" << before.toStdString() << "\nafter:\n" << after.toStdString() << '\n';
    }

    // A drop that moves the tab somewhere: `landed` says it did; the page and the tab's clocks stay.
    void checkMove(QString const& name, int id, QPointF from, std::function<QPointF()> const& target,
        std::function<bool()> const& landed, Hold hold = Hold::Normal, int restMs = 0)
    {
        QString const before = trace(id);
        beginWatch(id);
        lift(from, hold);
        QPointF to;
        if (hold == Hold::Fast) {
            to = target();
            glide(from, to, 3, false);
            framesFor(restMs);
        } else {
            to = chase(from, target);
            framesFor(restMs);
        }
        QString const over = dwell();
        release(to);
        framesFor(350);
        QString const after = trace(id);
        bool const did = landed();
        report(name, did && stayed() && activeChanges == 0 && before == after && !drag->property("active").toBool(),
            QStringLiteral("landed %1 (%2), %3, dragged tab not opened, woken or marked used %4")
                .arg(did).arg(over, seenText()).arg(before == after));
        if (before != after)
            std::cout << "  before " << before.toStdString() << "\n  after  " << after.toStdString() << '\n';
    }

    // The middle half of `target`: Split View with both pages. `rest`: wait until the target says
    // split; otherwise let go 150 ms after getting there, as a quick hand does.
    void checkSplit(QString const& name, int id, int target, bool rest, qreal fy = 0.5)
    {
        goHome();
        QPointF const from = at(row(id));
        bool const asleep = !tabs->tabById(id)->isLoaded;
        beginWatch(id);
        lift(from, Hold::Normal);
        QPointF const to = chase(from, [&]() { return at(row(target), 0.75, fy); });
        if (rest)
            waitFor([&]() { frame(); return drag->property("dwellReady").toBool(); }, 1500);
        pump(20); // a frame on a busy PC can be long: let a wait that is already over end
        QString const over = dwell();
        bool const stillAsleep = tabs->tabById(id)->isLoaded == !asleep;
        bool const quiet = stayed() && activeChanges == 0;
        QString const during = seenText();
        bool rowInPlace = true;
        if (rest) {
            // The slot the drag opened pushed the rows below it down; the dragged tab's own, faded
            // row goes with them, in the picture too (its press spring must not hold it back).
            pump(300);
            rowInPlace = titleDrawn(win->grabWindow(), row(id));
        }
        shot(QStringLiteral("split-%1").arg(name.simplified().replace(QLatin1Char(' '), QLatin1Char('-'))));
        release(to);

        // From here the split opens. When the page being looked at is in it, it never leaves the screen.
        int gone = 0;
        QElapsedTimer t;
        t.start();
        bool both = false;
        while (t.elapsed() < 6000 && !(both && t.elapsed() > 500)) {
            pump(8);
            QImage const img = win->grabWindow();
            if (target == home && !onScreen(home))
                ++gone;
            both = shows(img, id) && shows(img, target);
        }
        auto const* a = tabs->tabById(id);
        auto const* b = tabs->tabById(target);
        bool const paired = a && b && !a->splitGroupId.isEmpty() && a->splitGroupId == b->splitGroupId;
        report(name, paired && both && quiet && stillAsleep && rowInPlace && gone == 0,
            QStringLiteral("target %1, during the drag: %2, asleep until the drop %3, faded row drawn in its place %4; after: paired %5, both pages on screen %6, page left the screen in %7 frames")
                .arg(over, during).arg(stillAsleep).arg(rowInPlace).arg(paired).arg(both).arg(gone));
        shot(QStringLiteral("after-%1").arg(name.simplified().replace(QLatin1Char(' '), QLatin1Char('-'))));
        tabs->unsplitTab(id);
        pump(60);
    }

    // Something is drawn where this row's title belongs.
    bool titleDrawn(QImage const& img, QQuickItem* r) const
    {
        if (!r)
            return false;
        int lo = 255, hi = 0;
        for (qreal x = 34; x < 90; x += 0.5) {
            for (qreal y = r->height() * 0.3; y < r->height() * 0.7; y += 0.5) {
                int const g = qGray(colorAt(img, r->mapToScene(QPointF(x, y))).rgb());
                lo = std::min(lo, g);
                hi = std::max(hi, g);
            }
        }
        return hi - lo > 12;
    }

    // The page of tab `id` is drawn in its own pane.
    bool shows(QImage const& img, int id) const
    {
        if (!onScreen(id))
            return false;
        for (auto const& p : pages) {
            if (p.first == id)
                return near(colorAt(img, at(view(id))), p.second);
        }
        return false;
    }

    // A click: the row answers on the press, the tab opens on the release.
    void checkClick(Source const& s, int opens, QPointF slip = {}, QString const& tag = {}, bool jumpToDrag = false)
    {
        goHome();
        QPointF const from = s.point();
        beginWatch(-1);
        press(from);
        pump();
        // A split row's panes don't report a held press.
        bool const held = chromeHost()->property("sidebarPointerHeld").toBool() || s.id == splitPane;
        frames(3);
        bool const waits = stayed() && activeChanges == 0;
        if (!slip.isNull())
            moveTo(from + slip);
        bool const dragged = drag->property("active").toBool();
        release(from + slip);
        bool const opened = tabs->activeTabId() == opens;
        bool const shown = waitFor([&]() { return shows(win->grabWindow(), opens); }, 6000);
        report(QStringLiteral("click: %1%2").arg(s.name, tag), held && waits && opened && shown && dragged == jumpToDrag,
            QStringLiteral("answers the press %1, page waits for the release %2, opens on the release %3, page shown %4, counted as a drag first %5")
                .arg(held).arg(waits).arg(opened).arg(shown).arg(dragged));
    }

    // Press to page for an ordinary click, held as long as a hand holds it.
    void measureClicks(QString const& name, int a, int b, int holdMs)
    {
        QList<double> fromPress, fromRelease, toLook;
        for (int i = 0; i < 15; ++i) {
            int const id = (i % 2) ? b : a;
            int const other = (i % 2) ? a : b;
            tabs->activateTab(other);
            waitFor([&]() { return shows(win->grabWindow(), other); }, 6000);
            pump(320);
            QPointF const pt = at(row(id));
            QElapsedTimer t;
            t.start();
            double look = -1, page = -1, let = -1;
            press(pt);
            while (page < 0 && t.elapsed() < 6000) {
                if (let < 0 && t.elapsed() >= holdMs) {
                    let = t.nsecsElapsed() / 1e6;
                    release(pt);
                }
                QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                QImage const img = win->grabWindow();
                double const now = t.nsecsElapsed() / 1e6;
                if (look < 0 && row(id) && row(id)->property("pressVisual").toBool())
                    look = now;
                if (shows(img, id))
                    page = now;
            }
            if (let < 0)
                release(pt);
            fromPress << page;
            fromRelease << (let >= 0 ? page - let : page - holdMs);
            toLook << look;
        }
        auto mid = [](QList<double> v) {
            std::sort(v.begin(), v.end());
            return v.isEmpty() ? -1.0 : v[v.size() / 2];
        };
        std::cout << "ravel-shell: verify-tab-drag [info: " << name.toStdString() << ", button held " << holdMs << " ms] row answers "
                  << QString::number(mid(toLook), 'f', 0).toStdString() << " ms after the press, page shown "
                  << QString::number(mid(fromPress), 'f', 0).toStdString() << " ms after the press, "
                  << QString::number(mid(fromRelease), 'f', 0).toStdString() << " ms after the release (medians of 15)\n"
                  << std::flush;
    }

    void run();
};

void TabDragVerify::run()
{
    auto* root = ctx.engine->rootObjects().first();
    win = qobject_cast<QQuickWindow*>(root);
    tabs = root->findChild<TabManager*>(QStringLiteral("tabManager"));
    sidebar = root->findChild<QQuickItem*>(QStringLiteral("sidebar"));
    list = root->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
    essentials = root->findChild<QQuickItem*>(QStringLiteral("essentialsGrid"));
    drag = sidebar ? sidebar->property("dragModel").value<QObject*>() : nullptr;
    if (!win || !tabs || !sidebar || !list || !essentials || !drag) {
        report(QStringLiteral("shell parts"), false, QStringLiteral("missing"));
        return;
    }
    auto* config = ctx.config;
    config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
    tabs->setSessionPathForTesting(ctx.verifySandboxSessionPath);
    tabs->setAutoSaveEnabled(false);
    if (!chromeHost()) {
        report(QStringLiteral("shell parts"), false, QStringLiteral("no sidebar host"));
        return;
    }
    win->resize(1280, 900);
    waitForEnginePlatformFeatures();

    // One of everything the sidebar can hold.
    home = makeTab(QStringLiteral("Looking at"), QColor(0xd0, 0x30, 0x30), true);
    homeColor = pages.first().second;
    int const today1 = makeTab(QStringLiteral("Today one"), QColor(0x30, 0xa0, 0x40));
    int const today2 = makeTab(QStringLiteral("Today two"), QColor(0x30, 0x50, 0xd0));
    int const today3 = makeTab(QStringLiteral("Today three"), QColor(0xc0, 0x90, 0x20));
    int const asleep = makeTab(QStringLiteral("Sleeping"), QColor(0x80, 0x30, 0xb0));
    int const asleep2 = makeTab(QStringLiteral("Sleeping too"), QColor(0x20, 0x90, 0xa0));
    int const pin1 = makeTab(QStringLiteral("Pinned one"), QColor(0x60, 0x70, 0x20));
    int const pin2 = makeTab(QStringLiteral("Pinned two"), QColor(0xa0, 0x20, 0x70));
    int const ps1 = makeTab(QStringLiteral("Stack one"), QColor(0x10, 0x60, 0x60));
    int const ps2 = makeTab(QStringLiteral("Stack two"), QColor(0x70, 0x50, 0x10));
    int const ess1 = makeTab(QStringLiteral("Essential one"), QColor(0x50, 0x20, 0x90));
    int const ess2 = makeTab(QStringLiteral("Essential two"), QColor(0x20, 0x70, 0x30));
    int const es1 = makeTab(QStringLiteral("Essential stack one"), QColor(0x90, 0x60, 0x50));
    int const es2 = makeTab(QStringLiteral("Essential stack two"), QColor(0x40, 0x40, 0x90));
    int const sp1 = makeTab(QStringLiteral("Split left"), QColor(0x90, 0x90, 0x30));
    int const sp2 = makeTab(QStringLiteral("Split right"), QColor(0x30, 0x90, 0x90));
    for (int id : { pin1, pin2, ps1, ps2 })
        tabs->setTabPinned(id, true);
    QString const pinStack = tabs->stackTabs(ps1, ps2);
    for (int id : { ess1, ess2, es1, es2 })
        tabs->setTabEssential(id, true);
    QString const essStack = tabs->stackTabs(es1, es2);
    tabs->splitTabs(sp1, sp2, false, false);
    splitPane = sp2;
    QString const folder = tabs->createGroup(QStringLiteral("Folder"));
    int const child1 = tabs->createTabInGroup(folder, pageUrl(QStringLiteral("In folder one"), QColor(0x25, 0x25, 0xb0)), false);
    int const child2 = tabs->createTabInGroup(folder, pageUrl(QStringLiteral("In folder two"), QColor(0xb0, 0x25, 0x25)), false);
    pages.append({ child1, QColor(0x25, 0x25, 0xb0) });
    pages.append({ child2, QColor(0xb0, 0x25, 0x25) });
    QString const grid = tabs->createGroup(QStringLiteral("Tiles"));
    int const tile1 = tabs->createTabInGroup(grid, pageUrl(QStringLiteral("Tile one"), QColor(0x25, 0xb0, 0xb0)), false);
    int const tile2 = tabs->createTabInGroup(grid, pageUrl(QStringLiteral("Tile two"), QColor(0xb0, 0xb0, 0x25)), false);
    pages.append({ tile1, QColor(0x25, 0xb0, 0xb0) });
    pages.append({ tile2, QColor(0xb0, 0xb0, 0x25) });
    tabs->setGroupViewMode(grid, QStringLiteral("grid"));
    tabs->setGroupExpanded(folder, true);
    tabs->setGroupExpanded(grid, true);
    QString const homeSpace = tabs->activeWorkspaceId();
    QString const otherSpace = tabs->createWorkspace(QStringLiteral("Other"));
    int const other = tabs->createTabInWorkspace(otherSpace, pageUrl(QStringLiteral("Other Space"), QColor(0x55, 0x33, 0x11)), false);
    pages.append({ other, QColor(0x55, 0x33, 0x11) });
    tabs->switchWorkspace(homeSpace);
    // The tabs the shell started with only take room here.
    for (TabEntry const& t : QVector<TabEntry>(tabs->tabs())) {
        bool ours = false;
        for (auto const& p : pages)
            ours = ours || p.first == t.id;
        if (!ours)
            tabs->closeTab(t.id);
    }
    tabs->activateTab(home);

    // Let every page draw once, then put two to sleep.
    pagePoint = QPointF(win->width() * 0.62, win->height() * 0.5);
    for (auto const& p : pages) {
        if (p.first == home || p.first == other)
            continue;
        tabs->activateTab(p.first);
        waitFor([&]() { return shows(win->grabWindow(), p.first); }, 8000);
    }
    tabs->activateTab(home);
    bool const drawn = waitFor([&]() { return near(colorAt(win->grabWindow(), pagePoint), homeColor); }, 10000);
    tabs->unloadTab(asleep);
    tabs->unloadTab(asleep2);
    pump(400);
    QObject::connect(tabs, &TabManager::activeTabChanged, win, [this]() { ++activeChanges; });
    QObject::connect(tabs, &TabManager::tabLifecycleStateChanged, win, [this](int id, QString const& state) {
        if (id == carried)
            lifecycleEvents << state;
    });
    report(QStringLiteral("fixture"), drawn && !pinStack.isEmpty() && !essStack.isEmpty() && row(today1) && row(asleep) && row(child1)
            && row(tile1) && tile(ess1) && row(pin1) && !tabs->tabById(asleep)->isLoaded,
        QStringLiteral("page drawn %1, rows made %2").arg(drawn).arg(row(today1) && row(asleep) && row(child1) && row(tile1) && row(pin1)));
    if (failures > 0)
        return;
    shot(QStringLiteral("fixture"));

    QList<Source> const sources {
        { QStringLiteral("Today row"), today1, [&]() { return at(row(today1)); } },
        { QStringLiteral("sleeping Today row"), asleep, [&]() { return at(row(asleep)); } },
        { QStringLiteral("Pinned row"), pin1, [&]() { return at(row(pin1)); } },
        { QStringLiteral("Pinned stack"), ps1, [&]() { return at(itemFrom(list, "rowItemForStack", pinStack)); } },
        { QStringLiteral("tab in a folder"), child1, [&]() { return at(row(child1)); } },
        { QStringLiteral("tile in a tile folder"), tile1, [&]() { return at(row(tile1)); } },
        { QStringLiteral("Essential"), ess1, [&]() { return at(tile(ess1)); } },
        { QStringLiteral("Essential stack"), es1, [&]() { return at(itemFrom(essentials, "tileForStack", essStack)); } },
        { QStringLiteral("pane of a split row"), sp2, [&]() { return at(findInTree(row(sp1), QStringLiteral("splitMiniTab_%1").arg(sp2))); } },
    };

    // 1 and 3. Every kind of row and tile, dragged and cancelled.
    for (Source const& s : sources) {
        checkCancelled(s, Hold::Normal, true, QStringLiteral("Escape"));
        checkCancelled(s, Hold::Slow, true, QStringLiteral("held 0.9 s first"));
        checkCancelled(s, Hold::Fast, false, QStringLiteral("fast flick onto the page"));
        checkCancelled(s, Hold::Stalled, false, QStringLiteral("busy PC, dropped on the page"));
    }

    // 4. Clicks.
    for (Source const& s : sources) {
        if (s.id == asleep)
            continue;
        int opens = s.id;
        if (s.name.contains(QStringLiteral("stack"))) {
            auto const* st = tabs->stackById(s.id == ps1 ? pinStack : essStack);
            opens = st ? st->mruTabId : s.id;
        }
        checkClick(s, opens);
    }
    qreal const slop = QGuiApplication::styleHints()->startDragDistance();
    checkClick(sources[0], today1, QPointF(slop - 3, 1), QStringLiteral(", hand slips a little"));
    checkClick({ QStringLiteral("Today row"), today1, [&]() { return at(row(today1), 0.5, 0.92); } }, today1, QPointF(0, slop - 3),
        QStringLiteral(", slips off its edge"));
    checkClick(sources[0], today1, QPointF(slop + 8, 2), QStringLiteral(", fast with a long slip"), true);
    checkClick(sources[6], ess1, QPointF(slop + 2, 1), QStringLiteral(", fast with a long slip"), true);
    checkClick(sources[5], tile1, QPointF(slop + 2, 1), QStringLiteral(", fast with a long slip"), true);
    {
        // The same slip after a long hold is a drag that was put back: nothing opens.
        goHome();
        QPointF const from = at(row(today1));
        beginWatch(today1);
        press(from);
        framesFor(400);
        moveTo(from + QPointF(slop + 8, 2));
        frames(2);
        release(from + QPointF(slop + 8, 2));
        framesFor(250);
        report(QStringLiteral("a slow drag put back on its own row opens nothing"), seen.dragSeen && stayed() && activeChanges == 0, seenText());

        // Escape within a click's time, then the release.
        beginWatch(today1);
        press(from);
        moveTo(from + QPointF(slop + 8, 2));
        bool const ran = drag->property("active").toBool();
        escape();
        release(from + QPointF(slop + 8, 2));
        framesFor(200);
        report(QStringLiteral("Escape right after a drag starts: the release opens nothing"), ran && stayed() && activeChanges == 0, seenText());

        // Ctrl and Shift clicks open on the release, as before.
        bool both = true;
        for (auto mod : { Qt::ControlModifier, Qt::ShiftModifier }) {
            goHome();
            press(from, mod);
            pump(30);
            both = both && tabs->activeTabId() == home;
            release(from, mod);
            both = both && tabs->activeTabId() == today1;
        }
        report(QStringLiteral("Ctrl and Shift clicks act on the release"), both);
    }

    // 2. Drops that move a tab leave the page alone.
    auto inFolder = [&](int id, QString const& gid) { return tabs->tabById(id)->groupId == gid; };
    goHome();
    checkMove(QStringLiteral("reorder a Today tab"), today3, at(row(today3)), [&]() { return at(row(today1), 0.5, 0.1); },
        [&]() { return rowIndex(today3) == rowIndex(today1) - 1; });
    goHome();
    checkMove(QStringLiteral("fast flick reorders"), today3, at(row(today3)), [&]() { return at(row(today2), 0.5, 0.95); },
        [&]() { return rowIndex(today3) > rowIndex(today1); }, Hold::Fast);
    goHome();
    checkMove(QStringLiteral("sleeping tab reordered stays asleep"), asleep, at(row(asleep)), [&]() { return at(row(today1), 0.5, 0.1); },
        [&]() { return rowIndex(asleep) == rowIndex(today1) - 1 && !tabs->tabById(asleep)->isLoaded; }, Hold::Slow);
    goHome();
    checkMove(QStringLiteral("into a folder"), today3, at(row(today3)), [&]() { return at(row(child2), 0.5, 0.1); },
        [&]() { return inFolder(today3, folder); });
    goHome();
    checkMove(QStringLiteral("out of a folder"), today3, at(row(today3)), [&]() { return at(row(today1), 0.5, 0.1); },
        [&]() { return inFolder(today3, QString()); });
    goHome();
    checkMove(QStringLiteral("into a tile folder"), today3, at(row(today3)), [&]() { return at(row(tile1), 0.05, 0.5); },
        [&]() { return inFolder(today3, grid); });
    goHome();
    checkMove(QStringLiteral("a tile out of its folder"), today3, at(row(today3)), [&]() { return at(row(today1), 0.5, 0.1); },
        [&]() { return inFolder(today3, QString()); });
    goHome();
    checkMove(QStringLiteral("pinned by dragging"), today3, at(row(today3)), [&]() { return at(row(pin1), 0.5, 0.05); },
        [&]() { return tabs->tabById(today3)->isPinned; });
    goHome();
    checkMove(QStringLiteral("stacked onto a Pinned tab"), today3, at(row(today3)), [&]() { return at(row(pin2)); },
        [&]() { return !tabs->tabById(today3)->stackId.isEmpty() && tabs->tabById(today3)->stackId == tabs->tabById(pin2)->stackId; }, Hold::Normal, 400);
    tabs->unstackTab(today3);
    goHome();
    checkMove(QStringLiteral("made an Essential"), today3, at(row(today3)), [&]() { return at(tile(ess1), 0.05, 0.5); },
        [&]() { return tabs->tabById(today3)->isEssential; });
    goHome();
    checkMove(QStringLiteral("stacked onto an Essential"), today3, at(tile(today3)), [&]() { return at(tile(ess2)); },
        [&]() { return !tabs->tabById(today3)->stackId.isEmpty() && tabs->tabById(today3)->stackId == tabs->tabById(ess2)->stackId; }, Hold::Normal, 400);
    tabs->unstackTab(today3);
    tabs->setTabEssential(today3, false);
    pump(300);
    goHome();
    {
        QQuickItem* dots = win->findChild<QQuickItem*>(QStringLiteral("spaceSwitcher"));
        checkMove(QStringLiteral("dropped on a Space dot"), today2, at(row(today2)), [&]() { return at(itemFrom(dots, "dotItemFor", otherSpace)); },
            [&]() { return tabs->tabById(today2)->workspaceId == otherSpace && tabs->activeWorkspaceId() == homeSpace; });
    }
    goHome();
    {
        // The second sidebar, showing the other Space: into it and back out.
        QObject* host = chromeHost();
        QMetaObject::invokeMethod(host, "openOrganizer");
        host->setProperty("organizerWorkspaceId", otherSpace);
        pump(700);
        pagePoint = QPointF(win->width() * 0.85, win->height() * 0.5);
        goHome();
        QQuickItem* org = win->findChild<QQuickItem*>(QStringLiteral("organizerSidebarList"));
        auto orgRow = [&](int id) { return itemFrom(org, "rowItemForTab", id); };
        checkMove(QStringLiteral("into the second sidebar"), pin1, at(row(pin1)), [&]() { return at(orgRow(other), 0.5, 0.9); },
            [&]() { return tabs->tabById(pin1)->workspaceId == otherSpace; });
        checkMove(QStringLiteral("back out of the second sidebar"), pin1, at(orgRow(pin1)), [&]() { return at(row(today1), 0.5, 0.1); },
            [&]() { return tabs->tabById(pin1)->workspaceId == homeSpace; });
        QMetaObject::invokeMethod(host, "closeOrganizer", Q_ARG(QVariant, true));
        pump(500);
        pagePoint = QPointF(win->width() * 0.62, win->height() * 0.5);
    }

    // 2. Split View.
    checkSplit(QStringLiteral("split: dropped on the tab in front"), today1, home, true);
    checkSplit(QStringLiteral("split: dropped on another tab"), today1, today3, true);
    checkSplit(QStringLiteral("split: sleeping tab on the tab in front"), asleep, home, true);
    checkSplit(QStringLiteral("split: dropped on a sleeping tab"), today1, asleep2, true);
    checkSplit(QStringLiteral("split: let go 150 ms after reaching the middle"), today1, home, false);
    checkSplit(QStringLiteral("split: near the top of the middle half"), today1, today3, true, 0.28);
    checkSplit(QStringLiteral("split: near the bottom of the middle half"), today1, today3, true, 0.72);
    for (qreal edge : { 0.15, 0.85 }) {
        goHome();
        checkMove(QStringLiteral("resting on a row's %1 edge moves the tab").arg(edge < 0.5 ? QStringLiteral("top") : QStringLiteral("bottom")),
            today1, at(row(today1)), [&]() { return at(row(today3), 0.5, edge); },
            [&]() { return tabs->tabById(today1)->splitGroupId.isEmpty() && rowIndex(today1) == rowIndex(today3) + (edge < 0.5 ? -1 : 1); },
            Hold::Normal, 400);
    }

    // Reduced motion.
    config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"reduced\"\n"));
    pump(60);
    checkCancelled(sources[0], Hold::Normal, true, QStringLiteral("Reduced motion"));
    checkCancelled(sources[6], Hold::Normal, false, QStringLiteral("Reduced motion"));
    checkClick(sources[0], today1, {}, QStringLiteral(", Reduced motion"));
    // Flicked inside a click's time, over a grid that reflows at once: the tile is already under the
    // pointer when it is let go, and that is still a drop, not a click.
    goHome();
    checkMove(QStringLiteral("fast flick reorders tiles in a folder"), tile1, at(row(tile1)), [&]() { return at(row(tile2), 0.9, 0.5); },
        [&]() { return tabIndex(tile1) == tabIndex(tile2) + 1; }, Hold::Fast, 60);
    goHome();
    checkMove(QStringLiteral("fast flick reorders Essentials"), ess1, at(tile(ess1)), [&]() { return at(tile(ess2), 0.9, 0.5); },
        [&]() { return tabs->tabById(ess1)->isEssential && at(tile(ess1)).x() > at(tile(ess2)).x(); }, Hold::Fast, 60);
    checkSplit(QStringLiteral("split: Reduced motion"), today1, home, true);
    config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"));
    pump(60);

    for (int hold : { 0, 80, 120 })
        measureClicks(QStringLiteral("awake tab"), today1, today3, hold);
}

} // namespace

// RAV-263 (`--verify-tab-drag`): dragging a tab or tile never opens it, and clicks open on the release.
// Screenshots to $RAVEL_TAB_DRAG_SHOT_DIR.
bool runVerifyTabDrag(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        TabDragVerify v(*ctxPtr);
        v.run();
        int const warnings = static_cast<int>(ctxPtr->qmlWarnings->size());
        if (v.failures > 0 || warnings > 0) {
            std::cerr << "ravel-shell: verify-tab-drag FAILED (" << v.failures << " of " << v.checks << " checks failed, warnings=" << warnings << ")\n";
            QCoreApplication::exit(1);
        } else {
            std::cout << "ravel-shell: verify-tab-drag OK (" << v.checks << " checks passed, warnings=0)\n" << std::flush;
            QCoreApplication::exit(0);
        }
    });
    return true;
}

} // namespace Ravel
