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
    // Rows whose title must be drawn where the row is, in every frame.
    QList<QPair<int, int>> watchedRows; // tab, frames without its title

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
        for (auto& w : watchedRows) {
            if (!titleDrawn(img, row(w.first)))
                ++w.second;
        }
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

    bool stayedHome() const { return tabs->activeTabId() == home && activeChanges == 0; }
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
        watchedRows.clear();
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
        std::function<QQuickItem*()> item;
        qreal fy { 0.5 };
        QPointF point() const { return at(item(), 0.5, fy); }
    };

    // Press, hold and drag, then Escape or a drop on the page: the page stays, nothing is left behind.
    void checkCancelled(Source const& s, Hold hold, bool byEscape, QString const& tag)
    {
        goHome();
        QString const before = everything();
        QPointF const from = s.point();
        // In the middle part of the page, where letting go does nothing (RAV-309), but clear of the point
        // its colour is read at: the drag's own label follows the pointer.
        QPointF const page(pagePoint.x(), pagePoint.y() - win->height() * 0.14);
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

    // The middle half of `target`: Split View with both pages, once the target says split. The slot the drag
    // opens pushes rows down, the dragged tab's own faded row and often the target: both must be drawn
    // in their place in every frame, also while the press springs back and the target pops.
    void checkSplit(QString const& name, int id, int target, qreal fy = 0.5)
    {
        goHome();
        QPointF const from = at(row(id));
        bool const asleep = !tabs->tabById(id)->isLoaded;
        beginWatch(id);
        watchedRows = { { id, 0 }, { target, 0 } };
        lift(from, Hold::Normal);
        QPointF const to = chase(from, [&]() { return at(row(target), 0.75, fy); });
        waitFor([&]() { frame(); return drag->property("dwellReady").toBool(); }, 1500);
        framesFor(250); // the target's pop
        QString const over = dwell();
        bool const stillAsleep = tabs->tabById(id)->isLoaded == !asleep;
        bool const quiet = stayed() && activeChanges == 0;
        QString const during = seenText();
        int const draggedMissing = watchedRows.at(0).second;
        int const targetMissing = watchedRows.at(1).second;
        watchedRows.clear();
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
        report(name, paired && both && quiet && stillAsleep && draggedMissing == 0 && targetMissing == 0 && gone == 0,
            QStringLiteral("target %1, during the drag: %2, asleep until the drop %3, title missing from its place in %4 frames (dragged row) and %5 (target); after: paired %6, both pages on screen %7, page left the screen in %8 frames")
                .arg(over, during).arg(stillAsleep).arg(draggedMissing).arg(targetMissing).arg(paired).arg(both).arg(gone));
        shot(QStringLiteral("after-%1").arg(name.simplified().replace(QLatin1Char(' '), QLatin1Char('-'))));
        tabs->unsplitTab(id);
        pump(60);
    }

    // Lets go on the middle of `target` after resting there for restMs, five times: every drop makes a
    // split, or every drop moves the tab next to the target.
    void checkRest(QString const& name, int id, int target, int after, int restMs, bool splits)
    {
        int made = 0, moved = 0, tooSlow = 0;
        for (int good = 0; good < 5 && tooSlow < 20;) {
            tabs->reorderTabRelative(id, after, true);
            goHome();
            int const start = rowIndex(id);
            QPointF const from = at(row(id));
            press(from);
            glide(from, from + QPointF(2, 14), 2, false);
            glide(from, at(row(target), 0.75), 6, false);
            // The slot may push the target along; the hand goes with it. The rest counts from the
            // moment the middle is the target.
            QElapsedTimer rest;
            waitFor([&]() { moveTo(at(row(target), 0.75)); return drag->property("dwellKind").toString() == QLatin1String("splitTab"); }, 1500);
            rest.start();
            while (rest.elapsed() < restMs - 8) {
                moveTo(at(row(target), 0.75));
                QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
                QThread::msleep(1);
            }
            qint64 const rested = rest.elapsed();
            if (splits)
                pump(20); // a frame on a busy PC can be long: let a wait that is already over end
            release(at(row(target), 0.75));
            pump(120);
            bool const paired = !tabs->tabById(id)->splitGroupId.isEmpty();
            bool const next = !paired && rowIndex(id) != start && std::abs(rowIndex(id) - rowIndex(target)) == 1;
            if (paired)
                tabs->unsplitTab(id);
            pump(60);
            if (rested > restMs + 15) {
                ++tooSlow; // the PC was busy: that was a longer rest than asked for
                continue;
            }
            ++good;
            made += paired;
            moved += next;
        }
        report(name, splits ? (made == 5 && moved == 0) : (made == 0 && moved == 5),
            QStringLiteral("5 drops after a %1 ms rest: %2 made a split, %3 moved the tab (%4 more left out, the PC was too slow)")
                .arg(restMs).arg(made).arg(moved).arg(tooSlow));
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
            // Low on the page: the hover card of the tab under the pointer may cover its middle.
            if (p.first == id)
                return near(colorAt(img, at(view(id), 0.5, 0.85)), p.second);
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
        bool const held = chromeHost()->property("sidebarPointerHeld").toBool();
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

    // A click while the sidebar itself is changing: a tab arrives above the pressed one, or one above
    // it closes, at several moments around the press. The hand moves by a pixel in the first case and not
    // at all in the second, so the pressed tab opens wherever its row went.
    void checkSlidingClick(Source s, int opens, bool arrives, bool essential)
    {
        auto addAbove = [&]() {
            int const id = tabs->createTab(pageUrl(QStringLiteral("Newcomer"), QColor(0x77, 0x77, 0x77)), false);
            if (essential) {
                tabs->setTabEssential(id, true);
                tabs->reorderEssentialSlot(3, 0);
            } else {
                tabs->moveTabToPinned(id, 0);
            }
            return id;
        };
        // Near the edge that the slide carries past the pointer.
        s.fy = arrives ? 0.2 : 0.8;
        QStringList lost, slides;
        int const heldMs = 80;
        for (int when : { -60, 0, 40, heldMs }) { // ms after the press; the last one: just before the release
            int extra = arrives ? -1 : addAbove();
            goHome();
            auto change = [&]() {
                if (arrives)
                    extra = addAbove();
                else
                    tabs->closeTab(extra);
            };
            if (when < 0) {
                change();
                pump(-when);
            }
            beginWatch(-1);
            QPointF const from = s.point();
            press(from);
            if (when >= 0) {
                pump(when);
                change();
            }
            if (when < heldMs)
                pump(heldMs - std::max(0, when));
            QPointF const let = from + (arrives ? QPointF(1, 1) : QPointF());
            if (arrives)
                moveTo(let);
            bool const dragged = drag->property("active").toBool();
            QPointF const now = s.point();
            bool const early = tabs->activeTabId() != home;
            release(let);
            pump();
            slides << QString::number(QLineF(from, now).length(), 'f', 0);
            if (dragged || early || tabs->activeTabId() != opens)
                lost << QStringLiteral("%1 ms (%2)").arg(when).arg(dragged ? QStringLiteral("became a drag") : early ? QStringLiteral("opened early") : QStringLiteral("nothing opened"));
            if (arrives)
                tabs->closeTab(extra);
            pump(300);
        }
        report(QStringLiteral("sliding click: %1, %2").arg(s.name, arrives ? QStringLiteral("a tab arrives above") : QStringLiteral("a tab above closes")),
            lost.isEmpty(),
            QStringLiteral("changes 60 ms before, at, 40 ms and 80 ms after the press; it had slid %1 px at the release; lost: [%2]")
                .arg(slides.join(QStringLiteral(", ")), lost.join(QStringLiteral(", "))));
    }

    // The pressed tab closes before the button is let go: nothing opens. `make` returns it.
    void checkClosedUnderPress(QString const& name, std::function<int()> const& make, std::function<QQuickItem*(int)> const& item)
    {
        QStringList wrong;
        for (int when : { 0, 70 }) { // ms before the release
            int const id = make();
            pump(60);
            goHome();
            QPointF const from = at(item(id));
            beginWatch(-1);
            press(from);
            pump(20);
            tabs->closeTab(id);
            pump(when);
            release(from);
            pump(120);
            if (activeChanges > 0 || tabs->activeTabId() != home || tabs->tabById(id))
                wrong << QString::number(when);
            pump(200);
        }
        report(QStringLiteral("pressed tab closes before the release: %1").arg(name), wrong.isEmpty(),
            QStringLiteral("something opened when it closed [%1] ms before the release").arg(wrong.join(QStringLiteral(", "))));
    }

    // The Space changes while the button is down: letting go clicks nothing, however soon.
    void checkSpaceSwitchUnderPress(Source const& s, QString const& there, QString const& back)
    {
        QStringList wrong;
        for (int when : { 0, 15, 40, 120 }) {
            goHome();
            QPointF const from = s.point();
            press(from);
            pump(60);
            tabs->switchWorkspace(there);
            int const active = tabs->activeTabId();
            pump(when);
            release(from);
            pump(60);
            if (tabs->activeTabId() != active || tabs->activeWorkspaceId() != there)
                wrong << QString::number(when);
            pump(250);
            tabs->switchWorkspace(back);
            pump(250);
        }
        report(QStringLiteral("Space switched under a press: %1").arg(s.name), wrong.isEmpty(),
            QStringLiteral("let go 0, 15, 40 and 120 ms after the switch; the old Space's tab opened at [%1]").arg(wrong.join(QStringLiteral(", "))));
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
    // Tabs don't doze off by themselves here: a check compares what every tab went through, and the
    // whole run is longer than the wait before that.
    auto setMotion = [&](QString const& mode) {
        ctx.config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"%1\"\n[lifecycle]\nfreeze_after = \"never\"\n").arg(mode));
    };
    setMotion(QStringLiteral("full"));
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
        { QStringLiteral("Today row"), today1, [&]() { return row(today1); } },
        { QStringLiteral("sleeping Today row"), asleep, [&]() { return row(asleep); } },
        { QStringLiteral("Pinned row"), pin1, [&]() { return row(pin1); } },
        { QStringLiteral("Pinned stack"), ps1, [&]() { return itemFrom(list, "rowItemForStack", pinStack); } },
        { QStringLiteral("tab in a folder"), child1, [&]() { return row(child1); } },
        { QStringLiteral("tile in a tile folder"), tile1, [&]() { return row(tile1); } },
        { QStringLiteral("Essential"), ess1, [&]() { return tile(ess1); } },
        { QStringLiteral("Essential stack"), es1, [&]() { return itemFrom(essentials, "tileForStack", essStack); } },
        { QStringLiteral("pane of a split row"), sp2, [&]() { return findInTree(row(sp1), QStringLiteral("splitMiniTab_%1").arg(sp2)); } },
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
    checkClick({ QStringLiteral("Today row"), today1, [&]() { return row(today1); }, 0.92 }, today1, QPointF(0, slop - 3),
        QStringLiteral(", slips off its edge"));
    checkClick(sources[0], today1, QPointF(slop + 8, 2), QStringLiteral(", fast with a long slip"), true);
    checkClick(sources[6], ess1, QPointF(slop + 2, 1), QStringLiteral(", fast with a long slip"), true);
    checkClick(sources[5], tile1, QPointF(slop + 2, 1), QStringLiteral(", fast with a long slip"), true);
    {
        // A split pane: a slip along the row starts a swap, one across it a drag of the row.
        Source pane = sources[8];
        auto paneX = [&](int id) { return at(findInTree(row(sp1), QStringLiteral("splitMiniTab_%1").arg(id))).x(); };
        checkClick(pane, sp2, QPointF(slop + 8, 1), QStringLiteral(", fast with a long slip along the row"));
        checkClick(pane, sp2, QPointF(-slop - 8, 1), QStringLiteral(", fast with a long slip back along the row"));
        pane.fy = 0.1;
        checkClick(pane, sp2, QPointF(1, slop + 2), QStringLiteral(", fast with a long slip across the row"), true);
        bool const kept = paneX(sp1) < paneX(sp2);
        goHome();
        beginWatch(-1);
        QPointF const from = pane.item() ? at(pane.item()) : QPointF();
        press(from);
        glide(from, QPointF(paneX(sp1), from.y()), 3, false);
        release(QPointF(paneX(sp1), from.y()));
        pump(200);
        bool const swapped = paneX(sp2) < paneX(sp1) && stayedHome();
        report(QStringLiteral("a fast flick onto the other pane still swaps them"), kept && swapped,
            QStringLiteral("slips left the panes in order %1, the flick swapped them and opened nothing %2").arg(kept).arg(swapped));
        tabs->moveSplitPane(sp1, QStringLiteral("left"));
        pump(200);
    }

    // 4b. Clicks while the list itself moves.
    for (Source const& s : sources) {
        if (s.id == asleep)
            continue;
        int opens = s.id;
        if (s.name.contains(QStringLiteral("stack"))) {
            auto const* st = tabs->stackById(s.id == ps1 ? pinStack : essStack);
            opens = st ? st->mruTabId : s.id;
        }
        bool const essential = tabs->tabById(s.id)->isEssential;
        checkSlidingClick(s, opens, true, essential);
        checkSlidingClick(s, opens, false, essential);
    }
    {
        // An Essential arrives: the whole list moves down a line of tiles, and the tiles are made again.
        goHome();
        QPointF const from = at(row(today1));
        press(from);
        pump(30);
        int const extra = tabs->createTab(pageUrl(QStringLiteral("Newcomer"), QColor(0x77, 0x77, 0x77)), false);
        tabs->setTabEssential(extra, true);
        pump(40);
        bool const slid = QLineF(at(row(today1)), from).length() > 20;
        release(from);
        report(QStringLiteral("sliding click: a new line of Essentials pushes the whole list down"), slid && tabs->activeTabId() == today1,
            QStringLiteral("slid %1").arg(slid));
        tabs->closeTab(extra);
        pump(300);

        // Pushed right out of the list's view, where its row is taken away for another tab.
        // A short window and no rows kept ready outside the view, so that takes a dozen tabs.
        QQuickItem* const listView = list->findChild<QQuickItem*>(QStringLiteral("tabList"));
        QVariant const ready = listView ? listView->property("cacheBuffer") : QVariant();
        if (listView)
            listView->setProperty("cacheBuffer", 0);
        win->resize(1280, 620);
        pump(200);
        goHome();
        QQuickItem* const pressed = row(today1);
        QPointF const low = at(pressed);
        QList<int> many;
        press(low);
        pump(30);
        for (int i = 0; i < 16; ++i) {
            many << tabs->createTab(QStringLiteral("about:blank"), false);
            tabs->moveTabToPinned(many.last(), 0);
        }
        pump(60);
        bool const gone = row(today1) != pressed;
        bool const heldOn = chromeHost()->property("sidebarPointerHeld").toBool();
        release(low);
        report(QStringLiteral("sliding click: pushed out of the list's view"), gone && heldOn && tabs->activeTabId() == today1,
            QStringLiteral("its row went away %1, still held for the hover sidebar %2, opened %3").arg(gone).arg(heldOn).arg(tabs->activeTabId() == today1));
        bool const letGo = !chromeHost()->property("sidebarPointerHeld").toBool();

        // The list still coasts from a scroll when the button goes down. While it is fast the press
        // only stops it (Qt's own rule, no row is held); a row that did take the press opens.
        pump(300);
        goHome();
        int took = 0, coasted = 0, moving = 0;
        for (int wait : { 60, 120, 180, 240, 320 }) {
            if (listView)
                listView->setProperty("contentY", listView->property("originY"));
            pump(60);
            QMetaObject::invokeMethod(listView, "flick", Q_ARG(double, 0.0), Q_ARG(double, -900.0));
            pump(wait);
            QPointF const spot = list->mapToScene(QPointF(list->width() * 0.5, list->height() * 0.4));
            int under = -1;
            for (int id : many) {
                QQuickItem* const r = row(id);
                if (r && r->contains(r->mapFromScene(spot)))
                    under = id;
            }
            moving += listView->property("moving").toBool();
            press(spot);
            if (chromeHost()->property("sidebarPointerHeld").toBool() && under >= 0) {
                ++took;
                pump(80);
                release(spot);
                coasted += tabs->activeTabId() == under;
            } else {
                pump(80);
                release(spot);
            }
            goHome();
        }
        report(QStringLiteral("sliding click: while the list coasts from a scroll"), took > 0 && moving > 0 && coasted == took,
            QStringLiteral("pressed 5 times, %1 while it moved; a row took the press %2 times and opened %3 times").arg(moving).arg(took).arg(coasted));
        for (int id : many)
            tabs->closeTab(id);
        if (listView)
            listView->setProperty("cacheBuffer", ready);
        win->resize(1280, 900);
        pump(300);

        // Let go far from the press: the row slid under the pointer, but the hand cancelled the click.
        goHome();
        QPointF const start = at(row(today1));
        press(start);
        pump(20);
        release(pagePoint);
        pump(60);
        report(QStringLiteral("letting go far away still cancels the click"), letGo && tabs->activeTabId() == home);
    }
    {
        // An open stack's click brings up its list of tabs, also when the tile was made again meanwhile.
        tabs->activateStack(essStack);
        pump(200);
        QObject* popover = win->findChild<QObject*>(QStringLiteral("stackPopover"));
        QPointF const from = at(itemFrom(essentials, "tileForStack", essStack));
        press(from);
        pump(20);
        int const extra = tabs->createTab(pageUrl(QStringLiteral("Newcomer"), QColor(0x77, 0x77, 0x77)), false);
        tabs->setTabEssential(extra, true);
        tabs->reorderEssentialSlot(3, 0);
        pump(20);
        release(from);
        pump(60);
        bool const opened = popover && popover->property("visible").toBool() && popover->property("stackId").toString() == essStack;
        report(QStringLiteral("sliding click: an open Essential stack still shows its tabs"), opened);
        if (popover)
            QMetaObject::invokeMethod(popover, "close");
        tabs->closeTab(extra);
        pump(300);

        // Something about the pane under the pointer changes, which makes the pane again.
        goHome();
        QPointF const pane = sources[8].point();
        press(pane);
        pump(20);
        tabs->toggleTabMuted(sp1);
        tabs->unloadTab(sp1);
        pump(20);
        release(pane);
        report(QStringLiteral("click: the split row is redrawn under the press"), tabs->activeTabId() == sp2);
        if (tabs->tabById(sp1)->isMuted)
            tabs->toggleTabMuted(sp1);
        waitFor([&]() { return shows(win->grabWindow(), sp1); }, 6000);
    }
    {
        QColor const grey(0x66, 0x66, 0x66);
        auto fresh = [&]() { return tabs->createTab(pageUrl(QStringLiteral("Short lived"), grey), false); };
        auto inList = [&](int id) { return row(id); };
        checkClosedUnderPress(QStringLiteral("Today row"), fresh, inList);
        checkClosedUnderPress(QStringLiteral("Pinned row"), [&]() { int const id = fresh(); tabs->moveTabToPinned(id, 0); return id; }, inList);
        checkClosedUnderPress(QStringLiteral("tile in a tile folder"), [&]() { int const id = fresh(); tabs->moveTabIntoGroup(id, grid); return id; }, inList);
        checkClosedUnderPress(QStringLiteral("Essential"), [&]() { int const id = fresh(); tabs->setTabEssential(id, true); return id; },
            [&](int id) { return tile(id); });
        checkClosedUnderPress(QStringLiteral("pane of a split row"),
            [&]() { int const id = fresh(); tabs->splitTabs(today3, id, false, false); return id; },
            [&](int id) { return findInTree(row(today3), QStringLiteral("splitMiniTab_%1").arg(id)); });
    }
    for (int i : { 0, 3, 5, 8 }) // Today row, Pinned stack, tile, split pane
        checkSpaceSwitchUnderPress(sources[i], otherSpace, homeSpace);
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
    checkSplit(QStringLiteral("split: dropped on the tab in front"), today1, home);
    checkSplit(QStringLiteral("split: dropped on another tab"), today1, today3);
    checkSplit(QStringLiteral("split: sleeping tab on the tab in front"), asleep, home);
    checkSplit(QStringLiteral("split: dropped on a sleeping tab"), today1, asleep2);
    checkRest(QStringLiteral("a 150 ms rest on a row's middle still moves the tab"), today1, today3, home, 150, false);
    checkRest(QStringLiteral("a 250 ms rest on a row's middle makes the split"), today1, today3, home, 250, true);
    checkSplit(QStringLiteral("split: near the top of the middle half"), today1, today3, 0.28);
    checkSplit(QStringLiteral("split: near the bottom of the middle half"), today1, today3, 0.72);
    {
        // A third tab dropped on a split with a sleeping half: all three pages show.
        tabs->unloadTab(sp1);
        goHome();
        QPointF const from = at(row(today1));
        lift(from, Hold::Normal);
        auto middle = [&]() { return at(row(sp1), 0.75); };
        QPointF const to = chase(from, middle);
        waitFor([&]() { return drag->property("dwellReady").toBool(); }, 1500);
        bool const wasAsleep = !tabs->tabById(sp1)->isLoaded;
        release(to);
        bool const all = waitFor([&]() {
            QImage const img = win->grabWindow();
            return shows(img, today1) && shows(img, sp1) && shows(img, sp2);
        }, 6000);
        report(QStringLiteral("split: a third tab wakes the split's sleeping half"),
            wasAsleep && all && tabs->tabById(today1)->splitGroupId == tabs->tabById(sp1)->splitGroupId,
            QStringLiteral("asleep before %1, all three on screen %2").arg(wasAsleep).arg(all));
        tabs->unsplitTab(today1);
        pump(60);
    }
    for (qreal edge : { 0.15, 0.85 }) {
        goHome();
        checkMove(QStringLiteral("resting on a row's %1 edge moves the tab").arg(edge < 0.5 ? QStringLiteral("top") : QStringLiteral("bottom")),
            today1, at(row(today1)), [&]() { return at(row(today3), 0.5, edge); },
            [&]() { return tabs->tabById(today1)->splitGroupId.isEmpty() && rowIndex(today1) == rowIndex(today3) + (edge < 0.5 ? -1 : 1); },
            Hold::Normal, 400);
    }

    // Reduced motion.
    setMotion(QStringLiteral("reduced"));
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
    checkSplit(QStringLiteral("split: Reduced motion"), today1, home);
    setMotion(QStringLiteral("full"));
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
