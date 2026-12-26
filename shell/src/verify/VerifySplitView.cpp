#include "config/RavelConfig.h"
#include "engine/DownloadFloodVerify.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadGuard.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <LibWebView/ViewImplementation.h>

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QWheelEvent>

#include <arpa/inet.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>

// What Qt's own test library uses to send a key through the shortcuts first.
Q_GUI_EXPORT bool qt_sendShortcutOverrideEvent(QObject* o, ulong timestamp, int k, Qt::KeyboardModifiers mods,
    QString const& text = QString(), bool autorep = false, ushort count = 1);

namespace Ravel {

namespace {

// RAV-264: the hover card of each half of a split, the handle in the frame above each page, the halves
// in the sidebar row, the keys and the right-click menu. Every press, move and release is a QMouseEvent
// sent to the shell's own offscreen window. The pages count what reaches them: clicks on their top bar,
// pointer moves and resizes, in their title.
struct SplitViewVerify {
    VerifyContext& ctx;
    QQuickWindow* win { nullptr };
    TabManager* tabs { nullptr };
    QQuickItem* canvas { nullptr };
    QString shotDir { qEnvironmentVariable("RAVEL_SPLIT_VIEW_SHOT_DIR") };
    int failures { 0 };
    int checks { 0 };
    QPointF pointer { 0, 0 };
    QTemporaryDir pageDir;

    explicit SplitViewVerify(VerifyContext& c)
        : ctx(c)
    {
    }

    void report(QString const& name, bool ok, QString const& detail = {})
    {
        ++checks;
        if (!ok)
            ++failures;
        std::cout << "ravel-shell: verify-split-view [" << name.toStdString() << "] " << (ok ? "PASS" : "FAIL")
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

    bool waitFor(std::function<bool()> const& pred, int timeoutMs = 4000)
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

    // Files, not data: addresses, which Ctrl+Shift+T doesn't bring back.
    QString pageFile(QString const& name, QString const& html) const
    {
        QFile file(QDir(pageDir.path()).filePath(name.simplified().replace(QLatin1Char(' '), QLatin1Char('-')) + QStringLiteral(".html")));
        if (file.open(QIODevice::WriteOnly))
            file.write("<!doctype html><meta charset=utf-8>" + html.toUtf8());
        return QUrl::fromLocalFile(file.fileName()).toString();
    }

    int makeTab(QString const& title, QColor const& color, QString const& workspace = {})
    {
        // A 44 px bar of the site's own at the very top, as many sites have.
        QString const html = QStringLiteral(
            "<title>%1</title><style>html,body{margin:0;height:100%;background:%2}"
            "#bar{height:44px;background:rgba(255,255,255,.25)}</style><div id=bar></div><script>"
            "let c=0,d=0,m=0,r=0,q=0;const t=()=>{document.title='%1'+'\\u00a0'.repeat(60)+' c'+c+' d'+d+' m'+m+' r'+r+' w'+innerWidth+' h'+innerHeight+' q'+q};"
            "bar.addEventListener('mousedown',()=>{++c;t()});"
            "addEventListener('mousedown',()=>{++d;t()},true);addEventListener('mousemove',()=>{++m;t()});addEventListener('resize',()=>{++r;t()});addEventListener('wheel',()=>{++q;t()});t()</script>")
                                 .arg(title, color.name());
        QString const url = pageFile(title, html);
        return workspace.isEmpty() ? tabs->createTab(url, false) : tabs->createTabInWorkspace(workspace, url, false);
    }

    // What the page counted: 'c' clicks on its bar, 'd' all clicks, 'm' pointer moves, 'r' resizes, 'q' turns of the wheel, 'w' and 'h' its size.
    int counted(int id, QChar what) const
    {
        auto const* t = tabs->tabById(id);
        if (!t)
            return -1;
        auto const hit = QRegularExpression(QStringLiteral(" %1(\\d+)").arg(what)).match(t->title);
        return hit.hasMatch() ? hit.captured(1).toInt() : -1;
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

    bool loaded(int id) const
    {
        auto const* t = tabs->tabById(id);
        return t && t->isLoaded;
    }

    // ---- Splits ----

    QString splitOf(int id) const
    {
        auto const* t = tabs->tabById(id);
        return t ? t->splitGroupId : QString();
    }

    QVector<int> order(int id) const
    {
        auto const* sg = tabs->splitGroupById(splitOf(id));
        return sg ? sg->paneTabIds : QVector<int>();
    }

    qreal share(int id) const
    {
        auto const* sg = tabs->splitGroupById(splitOf(id));
        int const i = sg ? static_cast<int>(sg->paneTabIds.indexOf(id)) : -1;
        return i >= 0 && i < sg->paneRatios.size() ? sg->paneRatios.at(i) : -1;
    }

    static QString text(QVector<int> const& ids)
    {
        QStringList out;
        for (int id : ids)
            out << QString::number(id);
        return out.join(QLatin1Char(','));
    }

    // Two pages, 60 and 40 percent, the first in front.
    void splitTwo(int a, int b, qreal first = 0.6)
    {
        away();
        for (int id : { a, b }) {
            if (!splitOf(id).isEmpty())
                tabs->unsplitTab(id, true);
        }
        tabs->activateTab(b); // wakes it
        tabs->activateTab(a);
        tabs->splitTabs(a, b, false, false);
        if (order(a).value(0) != a)
            tabs->moveSplitPane(a, QStringLiteral("left"));
        tabs->setSplitPaneRatios(splitOf(a), { first, 1.0 - first });
        tabs->activateTab(a);
        settle({ a, b });
    }

    void splitThree(int a, int b, int c)
    {
        splitTwo(a, b);
        tabs->splitTabs(a, c, false, false);
        tabs->setSplitPaneOrder(splitOf(a), { a, b, c });
        tabs->setSplitPaneRatios(splitOf(a), { 0.5, 0.3, 0.2 });
        tabs->activateTab(a);
        settle({ a, b, c });
    }

    void settle(QVector<int> const& ids)
    {
        waitFor([&]() {
            return std::all_of(ids.begin(), ids.end(), [&](int id) {
                return onScreen(id) && counted(id, QLatin1Char('w')) == qRound(view(id)->width())
                    && counted(id, QLatin1Char('h')) == qRound(view(id)->height());
            });
        }, 8000);
        pump(280);
    }

    // ---- Items ----

    // Looked up each time: Zero-Chrome and full screen make the sidebar again.
    QQuickItem* sidebar() const
    {
        auto const all = win->findChildren<QQuickItem*>(QStringLiteral("sidebar"));
        auto const shown = std::find_if(all.begin(), all.end(), [](QQuickItem* it) { return it->isVisible(); });
        return shown != all.end() ? *shown : (all.isEmpty() ? nullptr : all.first());
    }
    QQuickItem* list() const { return sidebar() ? sidebar()->findChild<QQuickItem*>(QStringLiteral("sidebarList")) : nullptr; }
    QObject* card() const { return sidebar() ? sidebar()->findChild<QObject*>(QStringLiteral("tabHoverPopover")) : nullptr; }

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

    static QQuickItem* itemFrom(QObject* on, char const* fn, QVariant const& arg)
    {
        QVariant v;
        if (on)
            QMetaObject::invokeMethod(on, fn, Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, arg));
        return qobject_cast<QQuickItem*>(v.value<QObject*>());
    }

    QQuickItem* row(int id) const { return itemFrom(list(), "rowItemForTab", id); }
    QQuickItem* half(int id) const { return findInTree(row(id), QStringLiteral("splitMiniTab_%1").arg(id)); }
    QQuickItem* pageBody(int id) const { return itemFrom(canvas, "pageBodyForTab", id); }
    QObject* handles() const { return canvas->property("pageHandlesItem").value<QObject*>(); }
    QQuickItem* handle(int id) const { return findInTree(canvas, QStringLiteral("splitPageHandle_%1").arg(id)); }
    QQuickItem* bar(int id) const { return findInTree(handle(id), QStringLiteral("splitPageHandleBar")); }
    QQuickItem* inCard(QString const& name) const
    {
        QQuickItem* const it = findInTree(card()->property("contentItem").value<QQuickItem*>(), name);
        return it && it->isVisible() ? it : nullptr;
    }
    QQuickItem* line(char const* name) const { return inCard(QStringLiteral("splitLine_") + QLatin1String(name)); }
    bool on(char const* name) const { return line(name) && line(name)->isEnabled(); }
    QQuickItem* tile(char const* name) const { return inCard(QStringLiteral("splitCardTile_") + QLatin1String(name)); }

    QObject* chromeHost() const
    {
        auto* loader = win->findChild<QObject*>(QStringLiteral("chromeHostLoader"));
        return loader ? loader->property("item").value<QObject*>() : nullptr;
    }

    static QPointF at(QQuickItem* it, qreal fx = 0.5, qreal fy = 0.5)
    {
        return it ? it->mapToScene(QPointF(it->width() * fx, it->height() * fy)) : QPointF(-1, -1);
    }

    // Where it is once it stopped moving: rows slide to their place after a change.
    QPointF atRest(std::function<QQuickItem*()> const& item)
    {
        QPointF last = at(item());
        QElapsedTimer quiet;
        quiet.start();
        waitFor([&]() {
            QPointF const now = at(item());
            if (now != last)
                quiet.restart();
            last = now;
            return now.x() >= 0 && quiet.elapsed() >= 120;
        }, 2500);
        return last;
    }
    QPointF atRow(int id) { return atRest([this, id]() { return row(id); }); }
    QPointF atHalf(int id) { return atRest([this, id]() { return half(id); }); }

    bool cardOpen() const { return card()->property("visible").toBool() && card()->property("stateName").toString() != QLatin1String("idle"); }
    int cardTab() const { return cardOpen() ? card()->property("tabId").toInt() : -1; }
    QRectF cardRect() const
    {
        return { card()->property("x").toReal(), card()->property("y").toReal(), card()->property("width").toReal(), card()->property("height").toReal() };
    }
    bool dragging() const { return handles()->property("dragging").toBool(); }

    // ---- Input ----

    void mouse(QEvent::Type type, QPointF pt, Qt::MouseButton b, Qt::MouseButtons held)
    {
        pointer = pt;
        QMouseEvent ev(type, pt, win->mapToGlobal(pt), b, held, Qt::NoModifier);
        QCoreApplication::sendEvent(win, &ev);
    }
    void press(QPointF pt, Qt::MouseButton b = Qt::LeftButton) { mouse(QEvent::MouseButtonPress, pt, b, b); }
    void release(QPointF pt, Qt::MouseButton b = Qt::LeftButton) { mouse(QEvent::MouseButtonRelease, pt, b, Qt::NoButton); }
    void moveTo(QPointF pt, bool held = false) { mouse(QEvent::MouseMove, pt, Qt::NoButton, held ? Qt::LeftButton : Qt::NoButton); }
    void click(QPointF pt)
    {
        moveTo(pt);
        pump(20);
        press(pt);
        pump(20);
        release(pt);
        pump(20);
    }
    void doubleClick(QPointF pt)
    {
        moveTo(pt);
        pump(20);
        press(pt);
        release(pt);
        pump(60);
        // As Qt sends it: the second press, and the double click right after it.
        press(pt);
        mouse(QEvent::MouseButtonDblClick, pt, Qt::LeftButton, Qt::LeftButton);
        release(pt);
        pump(20);
    }
    void glide(QPointF to, int steps, int msEach, bool held = false, std::function<void()> const& each = {})
    {
        QPointF const from = pointer;
        for (int i = 1; i <= steps; ++i) {
            moveTo(from + (to - from) * (qreal(i) / steps), held);
            pump(msEach);
            if (each)
                each();
        }
    }
    void escape()
    {
        for (auto type : { QEvent::KeyPress, QEvent::KeyRelease }) {
            QKeyEvent ev(type, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(win, &ev);
        }
    }
    void shortcut(int key, QString const& typed)
    {
        qt_sendShortcutOverrideEvent(win, 0, key, Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier, typed);
        pump(30);
    }

    // The pointer far from the sidebar, the card and every page's top; no card.
    void away()
    {
        moveTo(QPointF(canvas->mapToScene(QPointF(canvas->width() * 0.45, canvas->height() * 0.8))));
        waitFor([&]() { return !card()->property("visible").toBool(); }, 1500);
        pump(340); // past the time in which the next card opens at once
    }

    bool openCard(int id)
    {
        away();
        QQuickItem* const h = half(id);
        if (!h)
            return false;
        moveTo(at(h));
        bool const open = waitFor([&]() { return cardTab() == id; }, 2500);
        pump(220);
        return open;
    }

    // From the half to a button on the card, the way a hand goes.
    void toCard(QQuickItem* button)
    {
        glide(at(button), 10, 14);
        pump(30);
    }

    // Tab rows that aren't fully drawn, and which Item on the way up hides them.
    QString hiddenRows() const
    {
        QStringList out;
        for (TabEntry const& t : tabs->tabs()) {
            QQuickItem* const r = t.workspaceId == tabs->activeWorkspaceId() ? row(t.id) : nullptr;
            for (QQuickItem* it = r; it; it = it->parentItem()) {
                if (it->opacity() < 0.99 || !it->isVisible() || it->scale() < 0.9) {
                    out << QStringLiteral("%1: %2 \"%3\" opacity %4 visible %5 scale %6 fade %7 reveal %8")
                               .arg(t.id).arg(QString::fromLatin1(it->metaObject()->className()), it->objectName())
                               .arg(it->opacity()).arg(it->isVisible()).arg(it->scale())
                               .arg(it->property("listFade").toString(), it->property("travelReveal").toString());
                }
            }
        }
        return out.join(QStringLiteral("; "));
    }

    void shot(QString const& name)
    {
        if (!shotDir.isEmpty())
            win->grabWindow().save(QDir(shotDir).filePath(name + QStringLiteral(".png")));
    }

    // A page drag, watched in every frame.
    struct Watch {
        int frames { 0 };
        int resized { 0 };
    };

    // What a drag from the sidebar onto a page showed before letting go.
    struct Drop {
        bool middleQuiet { false }; // nothing showed in the middle of the page
        bool middleTrades { false }; // glass there, but no word: the two pages would trade places
        QRectF glass;
        QString says;
        QString label;
        int resized { 0 }; // frames in which a page had another size
        bool keptFront { false };
        bool stayedAsleep { false };
        bool outlined { false };
        bool cleared { false };
    };
    int shots { 0 };

    QString shape(int id) const;
    QRectF pageRect(int id) const;
    QPointF onPage(int id, qreal fx, qreal fy) const;
    QString badFit(QVector<int> const& ids) const;
    QQuickItem* glass() const;
    QRectF glassRect() const;
    QString glassSays() const;
    QString dragLabel() const;
    void alone(QVector<int> const& ids);
    void layOut(QVector<int> const& ids);
    Drop dropOn(QPointF from, int target, qreal fx, qreal fy, bool letGo = true, int sleeping = -1);
    void theShapes(int a, int b, int c, int d);
    void theDrops(int a, int b, int c, int d, int e);
    void movingPages(int a, int b, int c, int d);
    void theGaps(int a, int b, int c, int d);
    void arrowsAndKeys(int a, int b, int c, int d);
    void sidebarMap(int a, int b, int c, int d);
    void smallWindow(int a, int b, int c, int d, int e);
    QVector<QQuickItem*> shownItems(QString const& name) const;
    QString askedWrong(QString const& name, QVector<int> const& ids) const;
    void theQuestions(int a, int b, int c);
    void leavingPages(int a, int b, int c, int d, int outside);
    QString namesOutOfPlace(int id) const;
    void theNames();
    void heldTab(int a, int b, int c, int d, int e);
    void randomMoves(QVector<int> const& ours);
    void measure();

    void run();
    void theCard(int a, int b, int below);
    void theLine(int a, int b);
    void theTiles(int a, int b, int c);
    void edgeCases(int a, int b);
    void theHandle(int a, int b, int c);
    void sidebarHalves(int a, int b, int c);
    void keysAndMenu(int a, int b, int c);
    void unsavedText();
    void sandboxed();
};

void SplitViewVerify::theCard(int a, int b, int below)
{
    splitTwo(a, b);
    bool const open = openCard(b);
    QRectF const first = cardRect();
    report(QStringLiteral("a half's card opens and is 260 by 158"),
        open && card()->property("isSplitCard").toBool() && qRound(first.width()) == 260 && qRound(first.height()) == 158 && tabs->activeTabId() == a,
        QStringLiteral("open %1, %2x%3, page in front unchanged %4").arg(open).arg(first.width()).arg(first.height()).arg(tabs->activeTabId() == a));
    shot(QStringLiteral("card-two"));

    auto label = [&](char const* name) { return tile(name) ? tile(name)->property("label").toString() : QString(); };
    auto words = [&](char const* name) { return line(name) ? line(name)->property("text").toString() : QString(); };
    QStringList const said { label("pin"), label("add"), label("out"), words("swap"), words("even"), words("close") };
    report(QStringLiteral("two pages: the words on the card"),
        said == QStringList { QStringLiteral("Pin split"), QStringLiteral("Add a tab"), QStringLiteral("Take out"), QStringLiteral("Swap sides"),
            QStringLiteral("Even widths"), QStringLiteral("Close split") }
            && !inCard(QStringLiteral("tabHoverMiniRavel")) && !line("left") && !line("right") && !inCard(QStringLiteral("tabHoverTile_essential")),
        said.join(QStringLiteral(" | ")));

    // From half to half: the card stays put, the name comes in the way the pointer goes.
    openCard(a);
    QRectF const before = cardRect();
    int const opens = card()->property("openCount").toInt();
    QQuickItem* const header = inCard(QStringLiteral("tabHoverTitle"))->parentItem();
    qreal firstSlide = 0;
    bool moved = false;
    // Up and along the row, so it isn't on its way to the card.
    QPointF const mid = at(half(a), 0.9, 0.5);
    glide(mid, 4, 10);
    moveTo(at(half(b), 0.1, 0.5));
    waitFor([&]() {
        if (firstSlide == 0 && cardTab() == b)
            firstSlide = header->property("slideX").toReal();
        moved = moved || cardRect() != before;
        return cardTab() == b && header->property("slideX").toReal() == 0;
    }, 1500);
    report(QStringLiteral("from half to half the card stays put and its name slides along"),
        cardTab() == b && !moved && card()->property("openCount").toInt() == opens && firstSlide < 0,
        QStringLiteral("shows the other half %1, moved %2, opened again %3, slide %4")
            .arg(cardTab() == b).arg(moved).arg(card()->property("openCount").toInt() - opens).arg(firstSlide));

    // On its way to the line at the bottom the pointer crosses the other half and the row below.
    for (int msEach : { 12, 60 }) {
        openCard(a);
        moveTo(msEach == 12 ? at(half(a), 0.3, 0.5) : at(half(a), 0.92, 0.15));
        pump(30);
        bool held = true;
        bool crossedHalf = false;
        bool crossedRow = false;
        QPointF const target = at(line("close"));
        glide(target, msEach == 12 ? 14 : 12, msEach, false, [&]() {
            held = held && cardTab() == a;
            QQuickItem* const other = half(b);
            QQuickItem* const next = row(below);
            crossedHalf = crossedHalf || (other && other->contains(other->mapFromScene(pointer)));
            crossedRow = crossedRow || (next && next->contains(next->mapFromScene(pointer)));
        });
        pump(200);
        held = held && cardTab() == a;
        report(QStringLiteral("the card holds on the way to its line, %1 ms a step").arg(msEach), held && (msEach == 12 ? crossedRow : crossedHalf),
            QStringLiteral("crossed the other half %1, the row below %2").arg(crossedHalf).arg(crossedRow));
    }
    {
        // Heading for the card, then resting on the other half: that is what the pointer wanted.
        openCard(a);
        moveTo(at(half(a), 0.8, 0.5));
        pump(20);
        glide(at(half(b), 0.4, 0.6), 4, 12);
        bool const heldFirst = cardTab() == a;
        bool const then = waitFor([&]() { return cardTab() == b; }, 1500);
        report(QStringLiteral("resting on the other half changes the card"), heldFirst && then,
            QStringLiteral("held while moving %1, changed after %2").arg(heldFirst).arg(then));

        // Straight down the list, not toward the card.
        openCard(a);
        moveTo(at(half(a), 0.3, 0.5));
        pump(20);
        glide(QPointF(at(half(a), 0.3, 0.5).x() - 4, at(row(below)).y()), 5, 12);
        bool const next = cardTab() == below || waitFor([&]() { return cardTab() == below; }, 60);
        report(QStringLiteral("straight down to the next row shows that row's card"), next && !card()->property("isSplitCard").toBool());
        pump(200);
        report(QStringLiteral("a tab's own card is unchanged"),
            qRound(cardRect().height()) == 123 && inCard(QStringLiteral("tabHoverTile_essential")) && !tile("out") && !line("close"),
            QStringLiteral("height %1").arg(cardRect().height()));
    }
}

void SplitViewVerify::theLine(int a, int b)
{
    // Swap sides, Even widths: the card stays.
    splitTwo(a, b);
    openCard(a);
    toCard(line("swap"));
    click(at(line("swap")));
    bool const swapped = order(a) == QVector<int> { b, a } && std::abs(share(a) - 0.6) < 0.001 && std::abs(share(b) - 0.4) < 0.001;
    pump(400);
    report(QStringLiteral("Swap sides: each page keeps its width and the card stays"),
        swapped && cardTab() == a && tabs->activeTabId() == a && qRound(view(a)->width()) > qRound(view(b)->width()),
        QStringLiteral("order %1, share %2, card open %3").arg(text(order(a))).arg(share(a)).arg(cardTab() == a));
    click(at(line("even")));
    pump(250);
    report(QStringLiteral("Even widths: evens them and goes away, the card stays"),
        std::abs(share(a) - 0.5) < 0.001 && !line("even") && line("swap") && cardTab() == a, QStringLiteral("share %1").arg(share(a)));

    // Close split asks first, in place.
    QPointF const closeAt = at(line("close"));
    click(closeAt);
    QQuickItem* const keep = line("keep");
    QQuickItem* const all = line("closeAll");
    bool const asked = keep && all && !line("close") && !line("swap") && keep->contains(keep->mapFromScene(closeAt))
        && keep->property("text").toString() == QStringLiteral("Keep them") && all->property("text").toString() == QStringLiteral("Close both tabs");
    shot(QStringLiteral("card-asking"));
    click(closeAt);
    report(QStringLiteral("Close split asks in place, with Keep them under the pointer"),
        asked && line("close") && tabs->tabById(a) && tabs->tabById(b) && cardTab() == a);

    doubleClick(closeAt);
    pump(500);
    report(QStringLiteral("a double click on Close split keeps the tabs"), tabs->tabById(a) && tabs->tabById(b) && order(a).size() == 2 && line("close"));

    click(closeAt);
    bool const asking = line("keep") != nullptr;
    away();
    openCard(a);
    report(QStringLiteral("leaving the card takes the question back"), asking && !line("keep") && line("close"));

    // Really closed, and back again whole.
    tabs->setSplitPaneRatios(splitOf(a), { 0.35, 0.65 });
    QVector<int> const was = order(a);
    QString const firstUrl = tabs->tabById(was.at(0))->url;
    openCard(a);
    toCard(line("close"));
    click(at(line("close")));
    click(at(line("closeAll")));
    bool const closed = waitFor([&]() { return !tabs->tabById(a) && !tabs->tabById(b); }, 6000);
    int const back = tabs->reopenLastClosedTab();
    auto const now = order(back);
    bool const whole = now.size() == 2 && tabs->tabById(now.at(0))->url == firstUrl && std::abs(share(now.at(0)) - 0.35) < 0.001;
    report(QStringLiteral("Close both tabs closes them, and reopening brings the split back as it was"), closed && whole,
        QStringLiteral("closed %1, back with %2 pages, first share %3").arg(closed).arg(now.size()).arg(now.isEmpty() ? -1 : share(now.at(0))));
    for (int id : now)
        tabs->closeTab(id);
    pump(100);
}

void SplitViewVerify::theTiles(int a, int b, int c)
{
    // Take out the page in front: the other one takes over, both are ordinary tabs again.
    splitTwo(a, b);
    openCard(a);
    toCard(tile("out"));
    click(at(tile("out")));
    bool const gone = waitFor([&]() { return !cardOpen(); }, 1500);
    pump(300);
    auto rowOf = [&](int id) {
        for (int i = 0; i < tabs->tabs().size(); ++i) {
            if (tabs->tabs().at(i).id == id)
                return i;
        }
        return -1;
    };
    report(QStringLiteral("Take out of two: the other page stays on screen, both are ordinary tabs"),
        gone && splitOf(a).isEmpty() && splitOf(b).isEmpty() && tabs->activeTabId() == b && onScreen(b) && rowOf(a) == rowOf(b) + 1,
        QStringLiteral("card closed %1, in front %2").arg(gone).arg(tabs->activeTabId()));

    splitThree(a, b, c);
    openCard(b);
    shot(QStringLiteral("card-three"));
    bool const adds = tile("add") && !line("swap") && line("left") && line("right") && line("even");
    int const wide = tile("pin") ? qRound(tile("pin")->width()) : 0;
    toCard(line("left"));
    click(at(line("left")));
    pump(300);
    bool const left = order(b) == QVector<int> { b, a, c } && std::abs(share(b) - 0.3) < 0.001 && cardTab() == b;
    bool const ended = line("left") && !on("left") && on("right");
    auto presses = [&]() { return counted(a, QLatin1Char('d')) + counted(b, QLatin1Char('d')) + counted(c, QLatin1Char('d')); };
    int const before = presses();
    click(at(line("left"))); // dimmed
    click(QPointF(cardRect().x() + cardRect().width() * 0.8, cardRect().y() + 30)); // nothing there
    pump(300);
    bool const stopped = order(b) == QVector<int> { b, a, c };
    report(QStringLiteral("clicks on a dimmed arrow or an empty spot of the card don't reach the page under it"),
        presses() == before && tabs->activeTabId() == a && cardTab() == b,
        QStringLiteral("%1 arrived, in front %2").arg(presses() - before).arg(tabs->activeTabId()));
    click(at(line("right")));
    click(at(line("right")));
    pump(300);
    bool const right = order(b) == QVector<int> { a, c, b } && cardTab() == b;
    report(QStringLiteral("three pages: a tab can still be added, and Move left and right to the ends"), adds && wide > 50 && left && ended && stopped && right,
        QStringLiteral("tiles %1 wide, left %2, stops at the end %3, right %4").arg(wide).arg(left).arg(ended && stopped).arg(right));
    click(at(line("close")));
    report(QStringLiteral("three pages: Close all 3 tabs"), line("closeAll") && line("closeAll")->property("text").toString() == QStringLiteral("Close all 3 tabs"));
    click(at(line("keep")));
    toCard(tile("out"));
    click(at(tile("out")));
    pump(500);
    report(QStringLiteral("Take out of three: the other two stay split"), order(a) == QVector<int> { a, c } && splitOf(b).isEmpty() && tabs->activeTabId() == a
            && onScreen(a) && onScreen(c) && std::abs(share(a) + share(c) - 1.0) < 0.001,
        QStringLiteral("order %1, taken out %2, in front %3, on screen %4 %5, shares %6")
            .arg(text(order(a))).arg(splitOf(b).isEmpty()).arg(tabs->activeTabId()).arg(onScreen(a)).arg(onScreen(c)).arg(share(a) + share(c)));

    // Pin split, then a tab added to it is pinned too.
    openCard(a);
    toCard(tile("pin"));
    click(at(tile("pin")));
    pump(500);
    bool const pinned = tabs->tabById(a)->isPinned && tabs->tabById(c)->isPinned && order(a).size() == 2;
    openCard(a);
    bool const says = tile("pin") && tile("pin")->property("label").toString() == QStringLiteral("Unpin split");
    toCard(tile("add"));
    click(at(tile("add")));
    pump(400);
    QVector<int> const three = order(a);
    int const added = three.size() == 3 ? *std::find_if(three.begin(), three.end(), [&](int id) { return id != a && id != c; }) : -1;
    report(QStringLiteral("Pin split pins both, and a tab added to it is pinned with them"),
        pinned && says && added >= 0 && tabs->tabById(added)->isPinned && tabs->activeTabId() == added,
        QStringLiteral("pinned %1, says Unpin split %2, pages %3").arg(pinned).arg(says).arg(three.size()));
    if (added >= 0)
        tabs->closeTab(added);
    pump(200);
    openCard(a);
    toCard(tile("out"));
    click(at(tile("out")));
    pump(400);
    report(QStringLiteral("a tab taken out of a pinned split stays pinned"), splitOf(a).isEmpty() && tabs->tabById(a)->isPinned && tabs->tabById(c)->isPinned);
    tabs->setTabPinned(a, false);
    tabs->setTabPinned(c, false);
    pump(200);
}

void SplitViewVerify::edgeCases(int a, int b)
{
    // An unloaded half: pointing and every button leave it asleep.
    splitTwo(a, b);
    tabs->unloadTab(b);
    pump(300);
    openCard(b);
    pump(300);
    QString const meter = inCard(QStringLiteral("tabHoverMeterLeft")) ? inCard(QStringLiteral("tabHoverMeterLeft"))->property("text").toString() : QString();
    shot(QStringLiteral("card-unloaded"));
    toCard(line("swap"));
    click(at(line("swap")));
    pump(200);
    bool const swapped = order(a) == QVector<int> { b, a } && !loaded(b);
    click(at(line("even")));
    pump(200);
    bool const even = std::abs(share(b) - 0.5) < 0.001 && !loaded(b);
    QPointF const over = canvas->mapToScene(QPointF(canvas->width() * 0.5, 8));
    away();
    moveTo(over);
    pump(150);
    bool const noHandle = !handle(a) && !handle(b);
    openCard(b);
    toCard(tile("out"));
    click(at(tile("out")));
    pump(300);
    report(QStringLiteral("unloaded half: its card says so, its buttons work, nothing wakes it"),
        meter.contains(QStringLiteral("0 MB")) && swapped && even && splitOf(b).isEmpty() && !loaded(b) && tabs->activeTabId() == a,
        QStringLiteral("\"%1\", swap %2, even %3, still asleep %4").arg(meter).arg(swapped).arg(even).arg(!loaded(b)));
    report(QStringLiteral("one page awake: no handles"), noHandle);

    // The page in front is the only one awake and is taken out: nothing is woken for it.
    splitTwo(a, b);
    tabs->unloadTab(b);
    pump(200);
    openCard(a);
    toCard(tile("out"));
    click(at(tile("out")));
    pump(300);
    report(QStringLiteral("taking out the only page awake wakes nothing"), splitOf(a).isEmpty() && !loaded(b) && tabs->activeTabId() == a);

    // The sidebar on the right.
    splitTwo(a, b);
    ctx.config->setSidebarSide(QStringLiteral("right"));
    pump(500);
    bool const open = openCard(a);
    qreal const sideX = sidebar()->mapToScene(QPointF(0, 0)).x();
    bool const mirrored = open && cardRect().right() < sideX && at(line("close")).x() < at(line("even")).x() && at(line("even")).x() < at(line("swap")).x();
    moveTo(at(half(a), 0.5, 0.7));
    bool held = true;
    glide(at(line("close")), 12, 14, false, [&]() { held = held && cardTab() == a; });
    pump(200);
    held = held && cardTab() == a;
    shot(QStringLiteral("card-right"));
    report(QStringLiteral("sidebar on the right: the card and its line are mirrored, and it holds"), mirrored && held,
        QStringLiteral("mirrored %1, held %2").arg(mirrored).arg(held));
    ctx.config->setSidebarSide(QStringLiteral("left"));
    pump(500);

    // A hidden sidebar that slides out has the same card; the handle works without it.
    ctx.config->setSidebarCollapsed(true);
    pump(700);
    settle({ a, b });
    moveTo(at(handle(a)));
    pump(200);
    bool const handleThere = handle(a) && bar(a)->opacity() > 0.9;
    QMetaObject::invokeMethod(chromeHost(), "openSidebarPeek", Q_ARG(QVariant, false));
    pump(600);
    if (half(b))
        moveTo(at(half(b)));
    bool const peekCard = waitFor([&]() { return cardTab() == b; }, 2500) && line("close");
    shot(QStringLiteral("card-hidden-sidebar"));
    QMetaObject::invokeMethod(chromeHost(), "dismissSidebarPeek");
    ctx.config->setSidebarCollapsed(false);
    pump(700);
    report(QStringLiteral("hidden sidebar: the same card when it slides out, and the handle works"), handleThere && peekCard,
        QStringLiteral("handle %1, card %2").arg(handleThere).arg(peekCard));

    // No frame, no handle.
    int const inset = ctx.config->windowInset();
    away();
    ctx.config->setWindowInset(3);
    pump(200);
    bool const thin = !handle(a);
    ctx.config->setWindowInset(4);
    pump(200);
    bool const enough = handle(a) != nullptr;
    ctx.config->setWindowInset(inset);
    QString const mode = ctx.config->property("chromeMode").toString();
    ctx.config->setChromeMode(QStringLiteral("none"));
    pump(600);
    bool const zero = !handle(a);
    ctx.config->setChromeMode(mode);
    pump(600);
    QMetaObject::invokeMethod(win, "toggleBrowserFullscreen");
    pump(700);
    bool const full = !handle(a);
    QMetaObject::invokeMethod(win, "toggleBrowserFullscreen");
    pump(900);
    win->resize(1280, 900);
    settle({ a, b });
    report(QStringLiteral("a frame under 4 px, Zero-Chrome and full screen have no handle"), thin && enough && zero && full && handle(a),
        QStringLiteral("3 px %1, 4 px has one %2, Zero-Chrome %3, full screen %4, back after %5").arg(thin).arg(enough).arg(zero).arg(full).arg(handle(a) != nullptr));


    // Hover cards off: no card.
    ctx.config->setTabHoverCards(false);
    away();
    QQuickItem* const pointed = half(a);
    moveTo(at(pointed));
    pump(700);
    report(QStringLiteral("hover cards turned off: no card"), pointed && !cardOpen());
    ctx.config->setTabHoverCards(true);
    pump(60);
}

void SplitViewVerify::theHandle(int a, int b, int c)
{
    splitTwo(a, b);
    QRectF const page = QRectF(view(a)->mapToScene(QPointF(0, 0)), QSizeF(view(a)->width(), view(a)->height()));
    auto pick = [&](qreal x, qreal y) { return QPointF(page.x() + x, page.y() + y); };
    qreal const middle = page.width() / 2;

    moveTo(pick(middle, 60));
    pump(300);
    bool const none = bar(a) && !bar(a)->isVisible();
    moveTo(pick(middle, 20));
    pump(260);
    bool const near = bar(a)->opacity() > 0.99 && qRound(bar(a)->width()) == 44 && qRound(bar(a)->height()) == 3 && !bar(b)->isVisible();
    shot(QStringLiteral("handle-near"));
    moveTo(pick(middle, -3));
    pump(260);
    bool const on = qRound(bar(a)->width()) == 64 && qRound(bar(a)->height()) == 4 && win->cursor().shape() == Qt::OpenHandCursor;
    shot(QStringLiteral("handle-on"));
    report(QStringLiteral("the bar shows near a page's top and grows on the frame"), none && near && on,
        QStringLiteral("none at 60 px %1, near %2, on the frame %3").arg(none).arg(near).arg(on));
    QRectF const barRect = bar(a)->mapRectToScene(QRectF(0, 0, bar(a)->width(), bar(a)->height()));
    report(QStringLiteral("the bar is in the frame, never on the page"), barRect.bottom() <= page.top() && barRect.top() >= page.top() - 6,
        QStringLiteral("bar %1 to %2, page from %3").arg(barRect.top()).arg(barRect.bottom()).arg(page.top()));

    // The site's own top bar gets its clicks, from its very first line of pixels.
    tabs->activateTab(b);
    pump(100);
    int const clicks = counted(a, QLatin1Char('c'));
    for (qreal y : { 0.5, 2.0, 20.0 })
        click(pick(middle, y));
    bool const got = waitFor([&]() { return counted(a, QLatin1Char('c')) == clicks + 3; }, 3000);
    report(QStringLiteral("a site's own top bar still gets its clicks"), got,
        QStringLiteral("%1 of 3 clicks arrived").arg(counted(a, QLatin1Char('c')) - clicks));

    // A click on the frame goes to that page; the page never sees it.
    tabs->activateTab(b);
    pump(60);
    int const seen = counted(a, QLatin1Char('c'));
    click(pick(middle, -3));
    pump(200);
    bool const went = tabs->activeTabId() == a && order(a) == QVector<int> { a, b };
    // The corners are the window's.
    tabs->activateTab(b);
    pump(60);
    click(pick(6, -3));
    bool const corner = tabs->activeTabId() == b;
    report(QStringLiteral("a click on the handle goes to that page, the corners don't"), went && corner && counted(a, QLatin1Char('c')) == seen,
        QStringLiteral("went %1, corner left alone %2").arg(went).arg(corner));

    // One drag, watched in every frame.
    auto drag = [&](QVector<int> const& ids, int id, qreal to, std::function<void()> const& finish, Watch& w) {
        QVector<QSizeF> sizes;
        for (int i : ids)
            sizes << view(i)->size();
        auto look = [&]() {
            ++w.frames;
            for (int i = 0; i < ids.size(); ++i)
                w.resized += view(ids.at(i))->size() != sizes.at(i);
        };
        QPointF const from = at(handle(id));
        moveTo(from);
        pump(20);
        press(from);
        glide(QPointF(from.x() + to, from.y()), 20, 12, true, look);
        finish();
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 400) {
            pump(8);
            look();
        }
    };

    splitTwo(a, b);
    {
        QPointF const from = at(handle(a));
        moveTo(from);
        press(from);
        moveTo(from + QPointF(7, 0), true);
        bool const waits = !dragging();
        moveTo(from + QPointF(0, 9), true);
        bool const starts = dragging();
        escape();
        release(from + QPointF(0, 9));
        pump(300);
        report(QStringLiteral("a drag starts after 8 px, any way"), waits && starts && order(a) == QVector<int> { a, b });
    }

    int const movesA = counted(a, QLatin1Char('m'));
    int const movesB = counted(b, QLatin1Char('m'));
    int const sizesA = counted(a, QLatin1Char('r'));
    int const sizesB = counted(b, QLatin1Char('r'));
    int const active = tabs->activeTabId();
    qreal const widthA = view(a)->width();
    qreal const widthB = view(b)->width();
    Watch w;
    int movesDuring = -1;
    drag({ a, b }, a, 520, [&]() {
        shot(QStringLiteral("handle-drag"));
        // Down over the pages, still held: nothing on them hears it.
        glide(pointer + QPointF(-40, 200), 6, 12, true);
        glide(pointer + QPointF(40, -200), 6, 12, true);
        pump(200);
        movesDuring = counted(a, QLatin1Char('m')) - movesA + counted(b, QLatin1Char('m')) - movesB;
        release(pointer);
    }, w);
    bool const moved = order(a) == QVector<int> { b, a } && std::abs(share(a) - 0.6) < 0.001;
    pump(300);
    report(QStringLiteral("dragging a page past the other changes places"), moved && tabs->activeTabId() == active && pageBody(a)->property("pageShift").toReal() == 0
            && pageBody(b)->property("pageShift").toReal() == 0,
        QStringLiteral("order %1, share %2").arg(text(order(a))).arg(share(a)));
    report(QStringLiteral("no page changes size in any frame of a drag or after it"),
        w.resized == 0 && w.frames > 40 && view(a)->width() == widthA && view(b)->width() == widthB && counted(a, QLatin1Char('r')) == sizesA
            && counted(b, QLatin1Char('r')) == sizesB,
        QStringLiteral("%1 frames, %2 with another size, the sites saw %3 resizes")
            .arg(w.frames).arg(w.resized).arg(counted(a, QLatin1Char('r')) - sizesA + counted(b, QLatin1Char('r')) - sizesB));
    report(QStringLiteral("the pages don't feel the pointer during a drag"), movesDuring == 0, QStringLiteral("%1 moves arrived").arg(movesDuring));

    // Escape puts it back, and letting go afterwards does nothing.
    splitTwo(a, b);
    Watch esc;
    drag({ a, b }, a, 520, [&]() {
        escape();
        moveTo(pointer + QPointF(30, 0), true);
        release(pointer);
    }, esc);
    report(QStringLiteral("Escape puts the page back"), order(a) == QVector<int> { a, b } && !dragging() && esc.resized == 0
            && pageBody(a)->property("pageShift").toReal() == 0 && pageBody(b)->property("pageShift").toReal() == 0);
    // Not far enough: back where it was.
    Watch little;
    drag({ a, b }, a, 60, [&]() { release(pointer); }, little);
    report(QStringLiteral("a short drag settles back"), order(a) == QVector<int> { a, b } && pageBody(a)->property("pageShift").toReal() == 0);

    // The split changes under the drag.
    {
        QPointF const from = at(handle(a));
        moveTo(from);
        press(from);
        glide(from + QPointF(200, 0), 6, 10, true);
        bool const ran = dragging();
        tabs->closeTab(b);
        pump(60);
        release(pointer);
        pump(300);
        report(QStringLiteral("a page closing under a drag ends it cleanly"), ran && !dragging() && tabs->tabById(a) && splitOf(a).isEmpty() && onScreen(a));
        tabs->reopenLastClosedTab();
        pump(200);
    }

    // Three pages, each its own width: past both, to the end.
    int const d = makeTab(QStringLiteral("Third"), QColor(0x30, 0x70, 0xb0));
    splitThree(a, c, d);
    QVector<qreal> const widths { view(a)->width(), view(c)->width(), view(d)->width() };
    Watch three;
    drag({ a, c, d }, a, 900, [&]() { release(pointer); }, three);
    bool const last = order(a) == QVector<int> { c, d, a };
    drag({ a, c, d }, d, -300, [&]() { release(pointer); }, three);
    bool const firstNow = order(a) == QVector<int> { d, c, a };
    pump(200);
    report(QStringLiteral("three pages move past each other and keep their widths"),
        last && firstNow && three.resized == 0 && QVector<qreal> { view(a)->width(), view(c)->width(), view(d)->width() } == widths,
        QStringLiteral("to the end %1, back to the front %2, %3 frames with another size").arg(last).arg(firstNow).arg(three.resized));
    shot(QStringLiteral("three-pages"));

    // Reduced motion: the pages are in their new places at once.
    ctx.config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"reduced\"\n[lifecycle]\nfreeze_after = \"never\"\n"));
    pump(60);
    tabs->moveSplitPane(d, QStringLiteral("right"));
    pump(0);
    bool const atOnce = pageBody(d)->property("pageShift").toReal() == 0 && pageBody(c)->property("pageShift").toReal() == 0;
    bool const faded = waitFor([&]() { return pageBody(d)->opacity() == 1.0 && pageBody(c)->opacity() == 1.0; }, 600);
    report(QStringLiteral("Reduced motion: pages change place at once"), atOnce && faded && order(a) == QVector<int> { c, d, a });
    ctx.config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[lifecycle]\nfreeze_after = \"never\"\n"));
    pump(60);
    tabs->closeTab(d);
    pump(200);
}

void SplitViewVerify::sidebarHalves(int a, int b, int c)
{
    splitThree(a, b, c);
    int const active = tabs->activeTabId();
    auto drag = [&](int id, int target, bool keep) {
        QPointF const from = at(half(id));
        moveTo(from);
        pump(20);
        press(from);
        QStringList places;
        QPointF const to(at(half(target)).x() + (at(half(target)).x() > from.x() ? 14 : -14), from.y());
        glide(to, 14, 14, true, [&]() {
            QString const place = row(id)->property("intraDragTargetIndex").toString();
            if (places.isEmpty() || places.last() != place)
                places << place;
        });
        if (id == a && keep)
            shot(QStringLiteral("sidebar-halves"));
        if (!keep)
            escape();
        release(pointer);
        pump(350);
        return places;
    };
    QStringList const places = drag(a, c, true);
    report(QStringLiteral("sidebar halves move past each other one by one"),
        places.filter(QRegularExpression(QStringLiteral("^[012]$"))) == QStringList { QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("2") }
            && order(a) == QVector<int> { b, c, a } && std::abs(share(a) - 0.5) < 0.001 && std::abs(share(b) - 0.3) < 0.001 && tabs->activeTabId() == active,
        QStringLiteral("places %1, order %2").arg(places.join(QLatin1Char(' ')), text(order(a))));
    drag(a, b, false);
    report(QStringLiteral("sidebar halves: Escape puts them back"), order(a) == QVector<int> { b, c, a } && half(a)->property("shift").toReal() == 0);
    // Pointing at a half with the button up, then the card for its new place.
    report(QStringLiteral("after a drag the card finds its half again"), openCard(a) && line("right") && !on("right") && on("left"));
}

void SplitViewVerify::keysAndMenu(int a, int b, int c)
{
    splitThree(a, b, c);
    shortcut(Qt::Key_BracketRight, QStringLiteral("]"));
    bool const right = order(a) == QVector<int> { b, a, c };
    shortcut(Qt::Key_BraceRight, QStringLiteral("}"));
    bool const rightAgain = order(a) == QVector<int> { b, c, a };
    shortcut(Qt::Key_BraceRight, QStringLiteral("}"));
    bool const stops = order(a) == QVector<int> { b, c, a };
    shortcut(Qt::Key_BraceLeft, QStringLiteral("{"));
    bool const left = order(a) == QVector<int> { b, a, c };
    pump(300);
    report(QStringLiteral("Ctrl+Alt+Shift+[ and ] move the page you are in"), right && rightAgain && stops && left && std::abs(share(a) - 0.5) < 0.001 && tabs->activeTabId() == a,
        QStringLiteral("] %1, } %2, stops at the end %3, { %4").arg(right).arg(rightAgain).arg(stops).arg(left));

    QObject* const menu = list()->findChild<QObject*>(QStringLiteral("splitContextMenu"));
    auto openMenu = [&](int id) {
        away();
        moveTo(at(half(id)));
        pump(20);
        press(pointer, Qt::RightButton);
        release(pointer, Qt::RightButton);
        waitFor([&]() { return menu->property("visible").toBool(); }, 1500);
        pump(250);
        QStringList out;
        for (QVariant const& v : menu->property("menuItems").toList()) {
            QVariantMap const m = v.toMap();
            if (!m.value(QStringLiteral("separator")).toBool() && !m.contains(QStringLiteral("submenu")))
                out << m.value(QStringLiteral("label")).toString() + (m.value(QStringLiteral("enabled"), true).toBool() ? QString() : QStringLiteral(" (off)"));
        }
        return out;
    };
    auto choose = [&](QString const& id) {
        QQuickItem* const item = findInTree(win->contentItem(), QStringLiteral("menuRow_") + id);
        if (item)
            click(at(item));
        waitFor([&]() { return !menu->property("visible").toBool(); }, 1500);
        pump(300);
        return item != nullptr;
    };
    QStringList const three = openMenu(b);
    shot(QStringLiteral("menu-three"));
    bool const chose = choose(QStringLiteral("move-right"));
    bool const moved = order(a) == QVector<int> { a, b, c };
    report(QStringLiteral("right-click, three pages: the card's words, and Move right moves"),
        three == QStringList { QStringLiteral("Pin split"), QStringLiteral("Add a tab"), QStringLiteral("Take out"), QStringLiteral("Move left (off)"), QStringLiteral("Move right"),
            QStringLiteral("Even widths"), QStringLiteral("Unload this tab"), QStringLiteral("Close this tab"), QStringLiteral("Close split") }
            && chose && moved,
        three.join(QStringLiteral(" | ")));
    openMenu(b);
    choose(QStringLiteral("unsplit-pane"));
    bool const out = splitOf(b).isEmpty() && order(a) == QVector<int> { a, c };
    QStringList const two = openMenu(c);
    choose(QStringLiteral("swap-sides"));
    bool const swapped = order(a) == QVector<int> { c, a };
    report(QStringLiteral("right-click, two pages: the card's words, Take out and Swap sides"),
        out && swapped
            && two == QStringList { QStringLiteral("Pin split"), QStringLiteral("Add a tab"), QStringLiteral("Take out"), QStringLiteral("Swap sides"),
                   QStringLiteral("Even widths"), QStringLiteral("Unload this tab"), QStringLiteral("Close this tab"), QStringLiteral("Close split") },
        two.join(QStringLiteral(" | ")));

    // A split shown as a tile in a folder grid: no card, the menu works.
    QString const grid = tabs->createGroup(QStringLiteral("Tiles"));
    tabs->setSplitGroupFolder(splitOf(a), grid);
    tabs->setGroupViewMode(grid, QStringLiteral("grid"));
    tabs->setGroupExpanded(grid, true);
    pump(500);
    QQuickItem* const gridTile = row(a);
    away();
    moveTo(at(gridTile));
    pump(700);
    bool const noCard = !cardOpen() || !card()->property("isSplitCard").toBool();
    press(pointer, Qt::RightButton);
    release(pointer, Qt::RightButton);
    bool const opened = waitFor([&]() { return menu->property("visible").toBool(); }, 1500);
    pump(200);
    bool const even = choose(QStringLiteral("even-widths")) && std::abs(share(a) - 0.5) < 0.001;
    report(QStringLiteral("a split as one tile in a folder grid: no card, right-click works"), gridTile && noCard && opened && even,
        QStringLiteral("no card %1, menu %2, even widths %3").arg(noCard).arg(opened).arg(even));
    tabs->setSplitGroupFolder(splitOf(a), QString());
    pump(300);
}

void SplitViewVerify::unsavedText()
{
    QString const html = QStringLiteral("<title>Draft</title><textarea style='width:90%;height:300px'></textarea>"
                                        "<script>addEventListener('beforeunload',e=>{e.preventDefault();e.returnValue=''})</script>");
    int const draft = tabs->createTab(pageFile(QStringLiteral("Draft"), html), true);
    int const plain = makeTab(QStringLiteral("Plain"), QColor(0x40, 0x40, 0x90));
    waitFor([&]() { return onScreen(draft) && tabs->tabById(draft)->title == QStringLiteral("Draft"); }, 8000);
    tabs->splitTabs(draft, plain, false, false);
    tabs->activateTab(draft);
    settle({ plain });
    click(view(draft)->mapToScene(QPointF(80, 80)));
    waitFor([&]() { return view(draft)->needsBeforeUnloadCheck(); }, 3000);
    int asked = 0;
    auto const conn = QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, win, [&](int id) { asked += id == draft; });
    openCard(draft);
    toCard(line("close"));
    click(at(line("close")));
    click(at(line("closeAll")));
    bool const prompt = waitFor([&]() { return asked > 0; }, 6000);
    bool const kept = tabs->tabById(draft) != nullptr;
    pump(200);
    tabs->answerBeforeUnload(draft, false);
    pump(300);
    bool const stays = tabs->tabById(draft) != nullptr;
    QObject::disconnect(conn);
    report(QStringLiteral("closing the split lets a site with unsaved text ask first"), prompt && kept && stays,
        QStringLiteral("asked %1, still open %2, stays when told to %3").arg(prompt).arg(kept).arg(stays));
    tabs->closeTab(draft);
    if (tabs->tabById(plain))
        tabs->closeTab(plain);
    pump(200);
}

void SplitViewVerify::sandboxed()
{
    QString const homeSpace = tabs->activeWorkspaceId();
    QString const space = tabs->createWorkspace(QStringLiteral("Sandbox"));
    ctx.config->setSpaceLoginsMode(space, QStringLiteral("sandboxed"));
    tabs->switchWorkspace(space);
    pump(200);
    int const a = makeTab(QStringLiteral("Boxed one"), QColor(0x80, 0x30, 0x30), space);
    int const b = makeTab(QStringLiteral("Boxed two"), QColor(0x30, 0x80, 0x30), space);
    splitTwo(a, b);
    bool const open = openCard(a);
    shot(QStringLiteral("card-sandboxed"));
    toCard(tile("add"));
    click(at(tile("add")));
    pump(400);
    QVector<int> const three = order(a);
    bool inside = three.size() == 3 && tabs->isWorkspaceSandboxed(space);
    for (int id : three)
        inside = inside && tabs->tabById(id)->workspaceId == space;
    for (int id : three) {
        if (id != a && id != b)
            tabs->closeTab(id);
    }
    pump(200);
    openCard(b);
    toCard(tile("out"));
    click(at(tile("out")));
    pump(300);
    bool const still = tabs->tabById(a)->workspaceId == space && tabs->tabById(b)->workspaceId == space;
    report(QStringLiteral("Sandboxed Space: the same card, and its tabs stay inside"), open && inside && still,
        QStringLiteral("card %1, added tab inside %2, taken out tab inside %3").arg(open).arg(inside).arg(still));
    tabs->switchWorkspace(homeSpace);
    pump(200);
}

// ---- RAV-309: up to four pages, also above each other ----

// The split as text, "1,2 | 3" for a row of two over a wide page, "1 / 2,3" for one large beside two stacked.
QString SplitViewVerify::shape(int id) const
{
    auto const* sg = tabs->splitGroupById(splitOf(id));
    if (!sg)
        return QStringLiteral("alone");
    QStringList lines;
    int at = 0;
    for (int n : sg->lineCounts) {
        lines << text(sg->paneTabIds.mid(at, n));
        at += n;
    }
    if (sg->columns && lines.size() == 1)
        return lines.first() + QStringLiteral(" stacked");
    return lines.join(sg->columns ? QStringLiteral(" / ") : QStringLiteral(" | "));
}

QRectF SplitViewVerify::pageRect(int id) const
{
    auto* v = view(id);
    return v ? QRectF(v->mapToScene(QPointF(0, 0)), v->size()) : QRectF();
}

QPointF SplitViewVerify::onPage(int id, qreal fx, qreal fy) const
{
    QRectF const r = pageRect(id);
    return { r.x() + r.width() * fx, r.y() + r.height() * fy };
}

// The pages reach every edge of the canvas and stand exactly one gap apart.
QString SplitViewVerify::badFit(QVector<int> const& ids) const
{
    QRectF const all(canvas->mapToScene(QPointF(0, 0)), canvas->size());
    QRectF joined;
    qreal covered = 0;
    for (int id : ids) {
        QRectF const r = pageRect(id);
        if (!onScreen(id))
            return QStringLiteral("%1 is not on screen").arg(id);
        joined = joined.united(r);
        covered += (r.width() + 6) * (r.height() + 6);
        for (int other : ids) {
            QRectF const o = pageRect(other);
            if (other != id && r.adjusted(-5.5, -5.5, 5.5, 5.5).intersects(o))
                return QStringLiteral("%1 and %2 are closer than the gap").arg(id).arg(other);
        }
    }
    qreal const room = (all.width() + 6) * (all.height() + 6);
    bool const edges = std::abs(joined.left() - all.left()) < 1 && std::abs(joined.top() - all.top()) < 1 && std::abs(joined.right() - all.right()) < 1
        && std::abs(joined.bottom() - all.bottom()) < 1;
    return edges && std::abs(covered - room) < 4 ? QString()
                                                 : QStringLiteral("pages %1x%2 at %3,%4 cover %5 of %6").arg(joined.width()).arg(joined.height()).arg(joined.x()).arg(joined.y()).arg(covered).arg(room);
}

QQuickItem* SplitViewVerify::glass() const
{
    QQuickItem* const it = findInTree(canvas, QStringLiteral("pageDropGlass"));
    return it && it->isVisible() && it->opacity() > 0.5 ? it : nullptr;
}

QRectF SplitViewVerify::glassRect() const
{
    QQuickItem* const it = glass();
    return it ? QRectF(it->mapToScene(QPointF(0, 0)), it->size()) : QRectF();
}

QString SplitViewVerify::glassSays() const
{
    QQuickItem* const it = findInTree(glass(), QStringLiteral("pageDropText"));
    return it ? it->property("text").toString() : QString();
}

// "Split" or "Stack" by the dragged tab.
QString SplitViewVerify::dragLabel() const
{
    QQuickItem* const it = findInTree(sidebar(), QStringLiteral("dragGhostLabel"));
    return it && it->isVisible() && it->opacity() > 0.5 ? it->property("shownText").toString() : QString();
}

void SplitViewVerify::alone(QVector<int> const& ids)
{
    away();
    for (int id : ids) {
        if (tabs->tabById(id) && !splitOf(id).isEmpty())
            tabs->unsplitTab(id, true);
    }
    pump(60);
}

// a and b over c and d, or a large with b over c.
void SplitViewVerify::layOut(QVector<int> const& ids)
{
    alone(ids);
    QVariantList list;
    for (int id : ids)
        list << id;
    tabs->layOutTabs(list);
    settle(ids);
}

void SplitViewVerify::theShapes(int a, int b, int c, int d)
{
    QStringList bad;
    auto look = [&](QString const& want, QVector<int> const& ids) {
        settle(ids);
        QString const fit = badFit(ids);
        if (shape(a) != want || !fit.isEmpty())
            bad << QStringLiteral("%1 instead of %2: %3").arg(shape(a), want, fit);
        shot(QStringLiteral("shape-%1").arg(want.simplified().remove(QLatin1Char(' ')).replace(QLatin1Char('|'), QLatin1String("over")).replace(QLatin1Char('/'), QLatin1String("beside")).replace(QLatin1Char(','), QLatin1Char('-'))));
    };
    auto put = [&](int target, int id, char const* side) { tabs->placeBesidePage(target, id, QLatin1String(side)); };
    alone({ a, b, c, d });
    tabs->activateTab(a);
    put(a, b, "bottom");
    look(QStringLiteral("%1,%2 stacked").arg(a).arg(b), { a, b });
    put(b, c, "right");
    look(QStringLiteral("%1 | %2,%3").arg(a).arg(b).arg(c), { a, b, c });
    put(a, d, "right");
    look(QStringLiteral("%1,%2 / %3,%4").arg(a).arg(b).arg(d).arg(c), { a, b, c, d });
    alone({ a, b, c, d });
    tabs->activateTab(a);
    put(a, b, "bottom");
    put(a, c, "left");
    look(QStringLiteral("%1,%2 | %3").arg(c).arg(a).arg(b), { a, b, c });
    layOut({ a, b, c });
    look(QStringLiteral("%1 / %2,%3").arg(a).arg(b).arg(c), { a, b, c });
    bool const usual = std::abs(pageRect(a).width() - 0.6 * (canvas->width() - 6)) < 1.5;
    alone({ a, b, c, d });
    tabs->activateTab(a);
    put(a, b, "right");
    put(a, c, "bottom");
    look(QStringLiteral("%1,%2 / %3").arg(a).arg(c).arg(b), { a, b, c });
    splitThree(a, b, c);
    look(QStringLiteral("%1,%2,%3").arg(a).arg(b).arg(c), { a, b, c });
    report(QStringLiteral("every shape fills the window with one gap between pages"), bad.isEmpty() && usual, bad.join(QStringLiteral("; ")));
}

// Drags from `from` to a spot on a page and lets go there. `middle`: what the middle of the page said on the way.
SplitViewVerify::Drop SplitViewVerify::dropOn(QPointF from, int target, qreal fx, qreal fy, bool letGo, int sleeping)
{
    Drop out;
    QVector<QPair<int, QSizeF>> sizes;
    for (TabEntry const& t : tabs->tabs()) {
        if (onScreen(t.id))
            sizes << qMakePair(t.id, view(t.id)->size());
    }
    auto look = [&]() {
        for (auto const& [id, size] : sizes)
            out.resized += view(id) && view(id)->size() != size;
    };
    QPointF const middle = onPage(target, 0.5, 0.5);
    QPointF const spot = onPage(target, fx, fy);
    int const front = tabs->activeTabId();
    // Watch every change from press to release, including a switch or wake that reverses itself.
    QObject watch;
    out.keptFront = true;
    out.stayedAsleep = sleeping >= 0 && !loaded(sleeping);
    QObject::connect(tabs, &TabManager::activeTabChanged, &watch, [&]() {
        if (tabs->activeTabId() != front)
            out.keptFront = false;
    });
    QObject::connect(tabs, &TabManager::tabLifecycleStateChanged, &watch, [&](int id, QString const&) {
        if (id == sleeping)
            out.stayedAsleep = false;
    });
    moveTo(from);
    pump(20);
    press(from);
    glide(from + QPointF(4, 14), 3, 10, true, look);
    glide(middle, 10, 10, true, look);
    pump(180);
    out.middleQuiet = !glass() && dragLabel().isEmpty();
    out.middleTrades = glass() && dragLabel().isEmpty();
    glide(spot, 6, 10, true, look);
    pump(260);
    look();
    out.glass = glassRect();
    out.says = glassSays();
    out.label = dragLabel();
    // RAV-263: check the rendered outline. A correctly sized but covered preview is no help.
    if (out.label.startsWith(QLatin1String("Split")) && !out.glass.isEmpty()) {
        QImage const image = win->grabWindow();
        auto contrast = [&](QPointF edge, QPointF inward) {
            auto point = [&](qreal distance) {
                return ((edge + inward * distance) * image.devicePixelRatio()).toPoint();
            };
            if (!image.valid(point(1)) || !image.valid(point(7)))
                return false;
            QColor const line = image.pixelColor(point(1));
            QColor const fill = image.pixelColor(point(7));
            return std::max({ std::abs(line.red() - fill.red()), std::abs(line.green() - fill.green()), std::abs(line.blue() - fill.blue()) }) >= 20;
        };
        QRectF const r = out.glass;
        qreal const x = r.left() + r.width() * 0.25;
        qreal const y = r.top() + r.height() * 0.25;
        out.outlined = contrast({ x, r.top() }, { 0, 1 }) && contrast({ x, r.bottom() }, { 0, -1 })
            && contrast({ r.left(), y }, { 1, 0 }) && contrast({ r.right(), y }, { -1, 0 });
    }
    shot(QStringLiteral("drop-%1").arg(++shots));
    if (!letGo)
        escape();
    QObject::disconnect(tabs, nullptr, &watch, nullptr);
    out.keptFront &= tabs->activeTabId() == front;
    out.stayedAsleep &= !loaded(sleeping);
    release(spot);
    pump(150);
    out.cleared = !glass() && dragLabel().isEmpty();
    return out;
}

void SplitViewVerify::theDrops(int a, int b, int c, int d, int e)
{
    auto quiet = [](Drop const& drop) { return drop.middleQuiet && drop.resized == 0 && drop.keptFront && drop.cleared && drop.outlined; };
    auto told = [&](Drop const& drop, QString const& more = {}) {
        return QStringLiteral("split %1, middle quiet %2, resized %3, front kept %4, cleared %5, label \"%6\", glass \"%7\" %8x%9 %10")
            .arg(shape(a)).arg(drop.middleQuiet).arg(drop.resized).arg(drop.keptFront).arg(drop.cleared).arg(drop.label, drop.says)
            .arg(drop.glass.width()).arg(drop.glass.height()).arg(more) + QStringLiteral(" outline %1").arg(drop.outlined);
    };
    // The glass covers just the place the page then has.
    auto exact = [&](Drop const& drop, int id, QVector<int> const& all) {
        settle(all);
        QRectF const got = pageRect(id);
        shot(QStringLiteral("landed-%1").arg(shots));
        return std::abs(got.x() - drop.glass.x()) < 1.5 && std::abs(got.y() - drop.glass.y()) < 1.5 && std::abs(got.width() - drop.glass.width()) < 1.5
            && std::abs(got.height() - drop.glass.height()) < 1.5;
    };

    struct Side {
        char const* name;
        qreal fx, fy;
        char const* shape;
    };
    Side const edges[] {
        { "bottom", 0.5, 0.9, "%1,%2 stacked" }, { "top", 0.5, 0.1, "%2,%1 stacked" },
        { "left", 0.05, 0.5, "%2,%1" }, { "right", 0.95, 0.5, "%1,%2" }
    };
    for (Side const& side : edges) {
        alone({ a, b, c, d, e });
        tabs->activateTab(a);
        waitFor([&]() { return onScreen(a); });
        Drop const drop = dropOn(atRow(b), a, side.fx, side.fy);
        bool const there = exact(drop, b, { a, b });
        report(QStringLiteral("a tab dropped on a page's %1 edge lands where the glass was").arg(QLatin1String(side.name)),
            quiet(drop) && there && drop.label == QStringLiteral("Split") && shape(a) == QString::fromLatin1(side.shape).arg(a).arg(b) && tabs->activeTabId() == b, told(drop));
    }

    // Every kind of tab.
    auto fresh = [&]() {
        alone({ a, b, c, d, e });
        for (int id : { a, b, c, d, e }) {
            tabs->setTabGroup(id, QString());
            tabs->setTabPinned(id, false);
        }
        tabs->activateTab(a);
        waitFor([&]() { return onScreen(a); });
        pump(400);
    };
    fresh();
    tabs->setTabPinned(b, true);
    pump(400);
    Drop drop = dropOn(atRow(b), a, 0.5, 0.9);
    bool ok = quiet(drop) && exact(drop, b, { a, b }) && shape(a) == QStringLiteral("%1,%2 stacked").arg(a).arg(b) && !tabs->tabById(b)->isPinned;
    report(QStringLiteral("a pinned tab dropped on a loose page joins it, loose"), ok, told(drop));
    fresh();
    for (int id : { a, b })
        tabs->setTabPinned(id, true);
    pump(400);
    drop = dropOn(atRow(b), a, 0.5, 0.9);
    ok = quiet(drop) && exact(drop, b, { a, b }) && tabs->tabById(a)->isPinned && tabs->tabById(b)->isPinned;
    report(QStringLiteral("a pinned tab dropped on a pinned page: both stay pinned"), ok, told(drop));

    QString const folder = tabs->createGroup(QStringLiteral("Drops"));
    tabs->setGroupExpanded(folder, true);
    for (char const* mode : { "list", "grid" }) {
        fresh();
        tabs->setGroupViewMode(folder, QLatin1String(mode));
        for (int id : { b, c })
            tabs->setTabGroup(id, folder);
        pump(600);
        drop = dropOn(atRow(b), a, 0.5, 0.9);
        ok = quiet(drop) && exact(drop, b, { a, b }) && shape(a) == QStringLiteral("%1,%2 stacked").arg(a).arg(b) && tabs->tabById(b)->groupId.isEmpty();
        // And onto a page that is in the folder: it goes in too.
        tabs->activateTab(c);
        waitFor([&]() { return onScreen(c); });
        pump(300);
        Drop const into = dropOn(atRow(d), c, 0.5, 0.1);
        bool const in = quiet(into) && exact(into, d, { c, d }) && shape(c) == QStringLiteral("%1,%2 stacked").arg(d).arg(c) && tabs->tabById(d)->groupId == folder;
        report(QStringLiteral("a tab in a folder (%1) joins a loose page, and a loose tab joins a page in the folder").arg(QLatin1String(mode)), ok && in,
            told(drop, QStringLiteral("| into the folder %1, %2").arg(in).arg(shape(c))));
    }
    // RAV-263: the page edges also work for rows that stack in the sidebar. A sleeping
    // tab stays asleep until the drop, including when Escape cancels the preview.
    for (QString const& source : { QStringLiteral("pinned"), QStringLiteral("folder"), QStringLiteral("tile"), QStringLiteral("pinned folder") }) {
        bool const filed = source != QStringLiteral("pinned");
        bool const pinned = source.startsWith(QStringLiteral("pinned"));
        QString const warning = !filed ? QStringLiteral("Split, unpins this tab")
            : pinned ? QStringLiteral("Split, unpins this tab and takes it out of its folder")
                     : QStringLiteral("Split, takes this tab out of its folder");
        for (Side const& side : edges) {
            fresh();
            if (filed) {
                tabs->setGroupPinned(folder, pinned);
                tabs->setGroupViewMode(folder, source == QStringLiteral("tile") ? QStringLiteral("grid") : QStringLiteral("list"));
                tabs->setTabGroup(b, folder);
                tabs->setTabGroup(c, folder);
                tabs->setGroupExpanded(folder, true);
            } else {
                tabs->setTabPinned(b, true);
            }
            tabs->unloadTab(b);
            pump(500);
            if (&side == &edges[0]) {
                Drop const cancelled = dropOn(atRow(b), a, side.fx, side.fy, false, b);
                report(QStringLiteral("Escape keeps the sleeping %1 tab in place").arg(source),
                    quiet(cancelled) && cancelled.stayedAsleep && cancelled.label == warning && !loaded(b) && tabs->activeTabId() == a
                        && splitOf(b).isEmpty() && tabs->tabById(b)->isPinned == pinned && tabs->tabById(b)->groupId == (filed ? folder : QString()),
                    told(cancelled));
                pump(300);
            }
            Drop const edge = dropOn(atRow(b), a, side.fx, side.fy, true, b);
            bool const landed = exact(edge, b, { a, b });
            report(QStringLiteral("sleeping %1 tab on the %2 edge wakes only on release").arg(source, QLatin1String(side.name)),
                quiet(edge) && edge.stayedAsleep && edge.label == warning && landed && shape(a) == QString::fromLatin1(side.shape).arg(a).arg(b)
                    && tabs->activeTabId() == b && loaded(b) && !tabs->tabById(b)->isPinned && tabs->tabById(b)->groupId.isEmpty(),
                told(edge, QStringLiteral("asleep until release %1, landed %2").arg(edge.stayedAsleep).arg(landed)));
        }
    }
    fresh();
    pump(300);

    // A half of the split on screen moves in it; a half of another split leaves that one.
    tabs->splitTabs(b, c, false, false);
    tabs->activateTab(a);
    pump(500);
    drop = dropOn(atHalf(c), a, 0.95, 0.5);
    ok = quiet(drop) && exact(drop, c, { a, c }) && shape(a) == QStringLiteral("%1,%2").arg(a).arg(c) && splitOf(b).isEmpty();
    tabs->activateTab(a);
    pump(400);
    Drop const within = dropOn(atHalf(c), a, 0.5, 0.1);
    bool const moved = within.middleTrades && within.resized == 0 && within.keptFront && within.cleared && within.label == QLatin1String("Split")
        && exact(within, c, { a, c }) && shape(a) == QStringLiteral("%1,%2 stacked").arg(c).arg(a);
    Drop const middle = dropOn(atHalf(c), a, 0.5, 0.5);
    bool const traded = middle.label.isEmpty() && exact(middle, c, { a, c }) && shape(a) == QStringLiteral("%1,%2 stacked").arg(a).arg(c);
    report(QStringLiteral("a half of a split dragged from its row: out of another split, and to another edge of its own, or trades places in the middle"), ok && moved && traded,
        told(drop, QStringLiteral("| in its own split: ") + told(within) + QStringLiteral(", trades %1").arg(traded)));

    // One tab out of a stack, from the stack's list of tabs, which opens while the stack is in front.
    fresh();
    for (int id : { b, c, d })
        tabs->setTabPinned(id, true);
    QString const stack = tabs->stackTabs(b, c);
    tabs->stackTabs(b, d);
    tabs->activateTab(b);
    waitFor([&]() { return onScreen(b); });
    pump(500);
    // The earlier hidden-sidebar check creates a second StackPopover. Only the one
    // belonging to the sidebar we are dragging from can have opened here.
    QObject* const popover = sidebar()->findChild<QObject*>(QStringLiteral("stackPopover"));
    click(atRow(b));
    bool const opened = popover && waitFor([&]() {
        return popover->property("visible").toBool() && popover->property("stackId").toString() == stack;
    }, 4000);
    int member = -1;
    auto const* st = tabs->stackById(stack);
    for (int i = 0; st && i < st->memberTabIds.size(); ++i) {
        if (st->memberTabIds.at(i) == d)
            member = i;
    }
    auto const line = [&]() -> QQuickItem* {
        return opened ? findInTree(popover->property("contentItem").value<QQuickItem*>(), QStringLiteral("stackMemberMouse_%1").arg(member)) : nullptr;
    };
    bool const found = line();
    drop = dropOn(atRest(line), b, 0.5, 0.9);
    ok = opened && found && drop.label == QStringLiteral("Split") && drop.resized == 0 && exact(drop, d, { b, d }) && shape(b) == QStringLiteral("%1,%2 stacked").arg(b).arg(d)
        && tabs->tabById(d)->stackId.isEmpty() && tabs->tabById(b)->stackId.isEmpty() && tabs->tabById(d)->isPinned;
    report(QStringLiteral("one tab out of a stack joins the page"), ok, told(drop, QStringLiteral("| list opened %1, row found %2, split %3").arg(opened).arg(found).arg(shape(b))));

    // What can't: a whole stack, an Essential, a page in another stack, a fifth page, and Escape.
    fresh();
    auto refused = [&](Drop const& drop, QString const& words, QString const& before) {
        return drop.says == words && drop.label.isEmpty() && shape(a) == before && drop.middleQuiet && drop.resized == 0;
    };
    for (int id : { b, c })
        tabs->setTabPinned(id, true);
    QString const whole = tabs->stackTabs(b, c);
    pump(500);
    drop = dropOn(atRow(b), a, 0.5, 0.9);
    ok = refused(drop, QStringLiteral("Can't split with a tab stack"), QStringLiteral("alone")) && tabs->stackById(whole);
    report(QStringLiteral("a whole stack can't land, and the glass says so"), ok, told(drop));
    tabs->unstackAll(whole);
    fresh();
    tabs->setTabEssential(b, true);
    pump(500);
    QQuickItem* const essentials = sidebar()->findChild<QQuickItem*>(QStringLiteral("essentialsGrid"));
    QQuickItem* const essential = itemFrom(essentials, "tileForTab", b);
    drop = dropOn(at(essential), a, 0.5, 0.9);
    ok = essential && refused(drop, QStringLiteral("Can't split with an Essential tab"), QStringLiteral("alone")) && tabs->tabById(b)->isEssential;
    report(QStringLiteral("an Essential can't land, and the glass says so"), ok, told(drop));
    tabs->setTabEssential(b, false);
    pump(300);
    layOut({ a, b, c, d });
    QString const four = shape(a);
    drop = dropOn(atRow(e), a, 0.5, 0.9);
    report(QStringLiteral("four pages: a fifth can't land, and the glass says so"), refused(drop, QStringLiteral("Four pages is the most"), four), told(drop));
    layOut({ a, b, c });
    QString const three = shape(a);
    drop = dropOn(atRow(e), b, 0.5, 0.9);
    report(QStringLiteral("no room: a page below two stacked ones can't land"), refused(drop, QStringLiteral("There is no room here"), three), told(drop));
    alone({ a, b, c, d, e });
    tabs->activateTab(a);
    pump(300);
    drop = dropOn(atRow(b), a, 0.5, 0.9, false);
    report(QStringLiteral("Escape over a page: nothing is dropped"), drop.label == QStringLiteral("Split") && drop.cleared && shape(a) == QStringLiteral("alone") && tabs->activeTabId() == a, told(drop));

    // On a tab in the sidebar: "Split" or "Stack" once letting go does that, nothing before.
    auto over = [&](int from, int target) {
        QPointF const start = at(row(from));
        moveTo(start);
        pump(20);
        press(start);
        glide(start + QPointF(2, 12), 3, 10, true);
        glide(at(row(target)), 8, 10, true);
        QString const early = dragLabel();
        waitFor([&]() { moveTo(at(row(target)), true); return !dragLabel().isEmpty(); }, 2500);
        pump(150);
        QString const late = dragLabel();
        shot(QStringLiteral("label-%1").arg(late.toLower()));
        escape();
        release(pointer);
        pump(400);
        return early + QLatin1Char('>') + late;
    };
    fresh();
    QString const loose = over(b, c);
    for (int id : { b, c })
        tabs->setTabPinned(id, true);
    pump(500);
    QString const pinned = over(b, c);
    report(QStringLiteral("on a tab in the sidebar the label says Split or Stack before letting go"), loose == QStringLiteral(">Split") && pinned == QStringLiteral(">Stack"),
        QStringLiteral("loose tabs \"%1\", pinned tabs \"%2\"").arg(loose, pinned));
    fresh();
    tabs->closeGroup(folder);
    pump(200);
}

void SplitViewVerify::movingPages(int a, int b, int c, int d)
{
    auto rest = [&](QVector<int> const& ids) {
        return std::all_of(ids.begin(), ids.end(), [&](int id) {
            QQuickItem* const page = pageBody(id);
            return page && page->property("pageShift").toReal() == 0 && page->property("pageShiftY").toReal() == 0 && page->property("pageShrink").toReal() == 0
                && page->property("pageLift").toReal() == 0;
        });
    };
    struct Move {
        QRectF glass;
        int resized { 0 };
        QStringList events;
        bool ran { false };
    };
    QVector<int> const ids { a, b, c, d };
    auto move = [&](int id, QPointF to, std::function<void()> const& there = {}) {
        Move out;
        // Let the pointer arrive on the handle before measuring the drag. The approach
        // can move over a page, and pages report those events asynchronously in their titles.
        QPointF const from = at(handle(id));
        moveTo(from);
        pump(250);
        QVector<QSizeF> sizes;
        QString const counters = QStringLiteral("mrdq");
        QVector<int> before;
        for (int i : ids) {
            sizes << view(i)->size();
            for (QChar counter : counters)
                before << counted(i, counter);
        }
        press(from);
        auto look = [&]() {
            for (int i = 0; i < ids.size(); ++i)
                out.resized += view(ids.at(i))->size() != sizes.at(i);
        };
        glide(to, 16, 12, true, look);
        pump(250);
        out.ran = dragging();
        out.glass = glassRect();
        if (there)
            there();
        pump(80);
        int index = 0;
        for (int i : ids) {
            for (QChar counter : counters) {
                int const old = before.at(index++);
                int const now = counted(i, counter);
                if (old < 0 || now != old)
                    out.events << QStringLiteral("page %1 %2: %3 to %4").arg(i).arg(counter).arg(old).arg(now);
            }
        }
        release(pointer);
        pump(500);
        return out;
    };
    auto lands = [&](Move const& m, int id) {
        QRectF const got = pageRect(id);
        return std::abs(got.x() - m.glass.x()) < 1.5 && std::abs(got.y() - m.glass.y()) < 1.5 && std::abs(got.width() - m.glass.width()) < 1.5
            && std::abs(got.height() - m.glass.height()) < 1.5;
    };

    layOut(ids); // a b over c d
    tabs->setSplitPaneRatios(splitOf(a), { 0.6, 0.4, 0.5, 0.5 });
    settle(ids);
    QRectF const was = pageRect(d);
    Move m = move(a, onPage(d, 0.5, 0.5), [&]() { shot(QStringLiteral("move-trade")); });
    report(QStringLiteral("a page dropped on another trades places with it"),
        m.ran && shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(d).arg(c).arg(b).arg(a) && lands(m, a) && pageRect(a) == was && m.resized == 0 && rest(ids),
        QStringLiteral("%1, frames with another size %2, at rest %3").arg(shape(a)).arg(m.resized).arg(rest(ids)));
    report(QStringLiteral("while a page is carried the pages under it feel nothing"), m.events.isEmpty(), m.events.join(QStringLiteral(", ")));

    // Low handles: the middle of the gap above a lower page.
    layOut({ a, b, c });
    QRectF const lower = pageRect(c);
    QQuickItem* const low = handle(c);
    QRectF const grip = low ? low->mapRectToScene(QRectF(0, 0, low->width(), low->height())) : QRectF();
    bool const inGap = low && std::abs(grip.center().x() - lower.center().x()) < 1.5 && grip.top() >= lower.top() - 6 - 2.5 && grip.bottom() <= lower.top() + 2.5 && grip.width() <= 120;
    moveTo(at(low));
    pump(250);
    bool const shows = bar(c) && bar(c)->opacity() > 0.9;
    shot(QStringLiteral("handle-in-gap"));
    int const clicks = counted(c, QLatin1Char('d')) + counted(b, QLatin1Char('d'));
    click(at(low));
    pump(200);
    bool const goes = tabs->activeTabId() == c && counted(c, QLatin1Char('d')) + counted(b, QLatin1Char('d')) == clicks;
    report(QStringLiteral("a page under another has its handle in the middle of the gap, and a click on it goes there"), inGap && shows && goes,
        QStringLiteral("in the gap %1, shows %2, goes %3").arg(inGap).arg(shows).arg(goes));

    // On an edge: stands next to it.
    QVector<int> const three { a, b, c };
    auto edge = [&](int id, int target, qreal fx, qreal fy, QString const& want) {
        QVector<QSizeF> sizes;
        for (int i : three)
            sizes << view(i)->size();
        int resized = 0;
        QPointF const from = at(handle(id));
        moveTo(from);
        pump(60);
        press(from);
        glide(onPage(target, fx, fy), 14, 12, true, [&]() {
            for (int i = 0; i < three.size(); ++i)
                resized += view(three.at(i))->size() != sizes.at(i);
        });
        pump(250);
        QRectF const shown = glassRect();
        release(pointer);
        settle(three);
        pump(300);
        QRectF const got = pageRect(id);
        bool const same = std::abs(got.x() - shown.x()) < 1.5 && std::abs(got.y() - shown.y()) < 1.5 && std::abs(got.width() - shown.width()) < 1.5 && std::abs(got.height() - shown.height()) < 1.5;
        return shape(id) == want && same && resized == 0 && rest(three) && badFit(three).isEmpty() ? QString() : QStringLiteral("%1 instead of %2, where shown %3, resized %4; ").arg(shape(id), want).arg(same).arg(resized);
    };
    QString wrong = edge(c, a, 0.5, 0.95, QStringLiteral("%1,%2 / %3").arg(a).arg(c).arg(b)); // from the right column to below the left page
    wrong += edge(c, b, 0.5, 0.05, QStringLiteral("%1 / %2,%3").arg(a).arg(c).arg(b)); // and back, above the other one
    report(QStringLiteral("a page dropped on another's edge stands next to it"), wrong.isEmpty(), wrong);
    alone(three);
    splitTwo(a, b);
    {
        QPointF const from = at(handle(a));
        moveTo(from);
        press(from);
        glide(onPage(b, 0.5, 0.95), 14, 12, true);
        pump(250);
        QRectF const shown = glassRect();
        shot(QStringLiteral("move-below"));
        release(pointer);
        settle({ a, b });
        pump(300);
        QRectF const got = pageRect(a);
        report(QStringLiteral("two side by side become one above the other by hand"),
            shape(a) == QStringLiteral("%1,%2 stacked").arg(b).arg(a) && std::abs(got.y() - shown.y()) < 1.5 && std::abs(got.height() - shown.height()) < 1.5 && rest({ a, b }), shape(a));
    }

    // Over the sidebar: it leaves the split.
    layOut(ids);
    {
        QPointF const from = at(handle(a));
        moveTo(from);
        press(from);
        glide(at(row(a)), 14, 12, true);
        pump(200);
        QQuickItem* const hint = findInTree(sidebar(), QStringLiteral("takeOutHint"));
        bool const shown = hint && hint->opacity() > 0.9 && !glass() && !cardOpen();
        shot(QStringLiteral("move-out"));
        release(pointer);
        pump(500);
        report(QStringLiteral("a page dragged over the sidebar leaves the split"), shown && splitOf(a).isEmpty() && shape(b) == QStringLiteral("%1 / %2,%3").arg(c).arg(b).arg(d) && !hint->isVisible(),
            QStringLiteral("hint %1, the rest %2").arg(shown).arg(shape(b)));
    }

    // From the RAV-264 review: the wheel and the other buttons during a drag, in a row and carried over a stack.
    for (bool stacked : { false, true }) {
        if (stacked)
            layOut(ids);
        else
            splitTwo(a, b);
        QVector<int> const here = stacked ? ids : QVector<int> { a, b };
        QString const before = shape(a);
        int turns = 0;
        for (int id : here)
            turns -= counted(id, QLatin1Char('q'));
        QPointF const from = at(handle(a));
        moveTo(from);
        press(from);
        glide(stacked ? onPage(d, 0.5, 0.5) : from + QPointF(60, 0), 8, 10, true);
        bool const ran = dragging();
        QPointF const over = onPage(here.last(), 0.5, 0.5);
        moveTo(over, true);
        for (int i = 0; i < 3; ++i) {
            QWheelEvent ev(over, win->mapToGlobal(over), QPoint(), QPoint(0, -120), Qt::LeftButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(win, &ev);
            pump(60);
        }
        bool const goesOn = dragging();
        escape();
        release(pointer);
        pump(500);
        for (int id : here)
            turns += counted(id, QLatin1Char('q'));
        report(QStringLiteral("%1: the wheel in a page drag reaches no page, and the drag goes on").arg(stacked ? QStringLiteral("two by two") : QStringLiteral("side by side")),
            ran && goesOn && turns == 0 && shape(a) == before && rest(here), QStringLiteral("%1 turns arrived, went on %2, at rest %3").arg(turns).arg(goesOn).arg(rest(here)));

        for (auto button : { Qt::RightButton, Qt::MiddleButton, Qt::BackButton }) {
            auto presses = [&]() {
                int sum = 0;
                for (int id : here)
                    sum += counted(id, QLatin1Char('d'));
                return sum;
            };
            int const was = presses();
            moveTo(from);
            pump(20);
            press(from);
            glide(stacked ? onPage(d, 0.5, 0.5) : from + QPointF(420, 0), 8, 10, true);
            glide(pointer + QPointF(-30, stacked ? 30 : 300), 6, 10, true);
            bool const started = dragging();
            mouse(QEvent::MouseButtonPress, pointer, button, Qt::LeftButton | button);
            pump(80);
            mouse(QEvent::MouseButtonRelease, pointer, button, Qt::LeftButton);
            pump(80);
            glide(pointer + QPointF(30, 10), 3, 10, true);
            release(pointer);
            pump(600);
            bool const kept = shape(a) == before && tabs->activeTabId() == a;
            report(QStringLiteral("%1: button %2 in a page drag never reaches a page and changes nothing").arg(stacked ? QStringLiteral("two by two") : QStringLiteral("side by side")).arg(int(button)),
                started && presses() == was && kept && rest(here), QStringLiteral("%1 presses arrived, %2").arg(presses() - was).arg(shape(a)));
        }
    }
}

void SplitViewVerify::theGaps(int a, int b, int c, int d)
{
    layOut({ a, b, c, d });
    // Between two stacked pages: off the middle it resizes, and only those two.
    QRectF const upper = pageRect(a);
    QRectF const beside = pageRect(b);
    qreal const gapY = upper.bottom() + 3;
    QPointF const grab(upper.left() + upper.width() * 0.15, gapY);
    moveTo(grab);
    pump(120);
    bool const cursor = win->cursor().shape() == Qt::SplitVCursor;
    shot(QStringLiteral("gap-flat"));
    press(grab);
    glide(grab + QPointF(0, 90), 10, 12, true);
    release(pointer);
    settle({ a, b, c, d });
    bool const flat = std::abs(pageRect(a).height() - upper.height() - 90) < 2 && pageRect(b) == beside && badFit({ a, b, c, d }).isEmpty();
    // Between the columns.
    QPointF const across(upper.right() + 3, upper.top() + 40);
    moveTo(across);
    pump(120);
    bool const cursor2 = win->cursor().shape() == Qt::SplitHCursor;
    press(across);
    glide(across + QPointF(-120, 0), 10, 12, true);
    release(pointer);
    settle({ a, b, c, d });
    bool const upright = std::abs(pageRect(a).width() - upper.width() + 120) < 2 && std::abs(pageRect(c).width() - pageRect(a).width()) < 0.5 && badFit({ a, b, c, d }).isEmpty();
    report(QStringLiteral("a gap resizes the pages on its two sides, down as well as across"), flat && upright && cursor && cursor2,
        QStringLiteral("down %1, across %2, pointers %3 %4; %5").arg(flat).arg(upright).arg(cursor).arg(cursor2).arg(badFit({ a, b, c, d })));
    doubleClick(QPointF(pageRect(a).right() + 3, pageRect(a).top() + 40));
    settle({ a, b, c, d });
    report(QStringLiteral("a double click on a gap evens every size"),
        !tabs->splitInfo(a).value(QStringLiteral("uneven")).toBool() && std::abs(pageRect(a).width() - pageRect(d).width()) <= 1 && std::abs(pageRect(a).height() - pageRect(d).height()) <= 1);

    // Where two gaps cross only one of them moves.
    QRectF const A = pageRect(a), B = pageRect(b);
    QPointF const cross(A.right() + 3, A.bottom() + 3);
    moveTo(cross);
    pump(100);
    press(cross);
    glide(cross + QPointF(70, 50), 10, 12, true);
    release(pointer);
    settle({ a, b, c, d });
    int const moved = (std::abs(pageRect(a).width() - A.width()) > 5) + (std::abs(pageRect(a).height() - A.height()) > 5) + (std::abs(pageRect(b).height() - B.height()) > 5);
    report(QStringLiteral("where two gaps cross, one of them moves"), moved == 1 && badFit({ a, b, c, d }).isEmpty(), QStringLiteral("%1 moved; %2").arg(moved).arg(badFit({ a, b, c, d })));

    // To the ends: no page gets smaller than a drop may leave one, 240 by 150.
    tabs->resetSplitPaneRatios(splitOf(a));
    settle({ a, b, c, d });
    QStringList ends;
    auto drag = [&](QPointF from, QPointF to) {
        moveTo(from);
        pump(80);
        press(from);
        glide(to, 14, 12, true);
        release(pointer);
        settle({ a, b, c, d });
    };
    auto smallest = [&](QString const& what, qreal size, qreal least) {
        // On a large canvas the smallest share is more than that.
        least = std::max(least, std::floor(SplitLayout::kMinRatio * ((least > 200 ? canvas->width() : canvas->height()) - 6)));
        if (size < least || size > least + 2 || !badFit({ a, b, c, d }).isEmpty())
            ends << QStringLiteral("%1 %2 instead of %3 %4").arg(what).arg(size).arg(least).arg(badFit({ a, b, c, d }));
    };
    qreal const flatX = pageRect(a).left() + 40;
    drag({ flatX, pageRect(a).bottom() + 3 }, { flatX, 5 });
    smallest(QStringLiteral("up"), pageRect(a).height(), 150);
    drag({ flatX, pageRect(a).bottom() + 3 }, { flatX, 895 });
    smallest(QStringLiteral("down"), pageRect(c).height(), 150);
    qreal const uprightY = pageRect(a).top() + 60;
    drag({ pageRect(a).right() + 3, uprightY }, { 5, uprightY });
    smallest(QStringLiteral("to the left"), pageRect(a).width(), 240);
    drag({ pageRect(a).right() + 3, uprightY }, { 1275, uprightY });
    smallest(QStringLiteral("to the right"), pageRect(b).width(), 240);
    shot(QStringLiteral("gap-end"));
    report(QStringLiteral("a gap stops where the page beside it would get smaller than a drop may leave it"), ends.isEmpty(), ends.join(QStringLiteral("; ")));

    // A press that never moves keeps the sizes, and a double click on a flat gap evens them.
    QRectF const kept = pageRect(a);
    QPointF const grip(kept.left() + 12, kept.bottom() + 3);
    moveTo(grip);
    press(grip);
    pump(200);
    release(grip);
    pump(600);
    bool const quiet = pageRect(a) == kept;
    doubleClick(grip);
    settle({ a, b, c, d });
    report(QStringLiteral("a press on a gap changes nothing, a double click on a flat one evens the sizes"), quiet && !tabs->splitInfo(a).value(QStringLiteral("uneven")).toBool(),
        QStringLiteral("kept %1, even %2").arg(quiet).arg(!tabs->splitInfo(a).value(QStringLiteral("uneven")).toBool()));
}

void SplitViewVerify::arrowsAndKeys(int a, int b, int c, int d)
{
    auto words = [&](char const* name) { return line(name) ? line(name)->property("text").toString() : QString(); };
    layOut({ a, b, c, d });
    openCard(a);
    shot(QStringLiteral("card-four"));
    bool const dims = line("up") && line("down") && line("left") && line("right") && !on("up") && !on("left") && on("down") && on("right") && !tile("add") && !line("swap");
    toCard(line("down"));
    click(at(line("down")));
    pump(300);
    bool const down = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(c).arg(a).arg(b).arg(d) && cardTab() == a && on("up") && !on("down");
    click(at(line("up")));
    pump(300);
    bool const up = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(a).arg(c).arg(b).arg(d);
    report(QStringLiteral("four pages: the card's arrows move up and down, dimmed where no page is"), dims && down && up,
        QStringLiteral("dimmed right %1, down %2, up %3").arg(dims).arg(down).arg(up));
    click(at(line("close")));
    report(QStringLiteral("four pages: Close all 4 tabs"), words("closeAll") == QStringLiteral("Close all 4 tabs"), words("closeAll"));
    click(at(line("keep")));

    tabs->activateTab(a);
    shortcut(Qt::Key_PageDown, QString());
    bool const keyDown = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(c).arg(a).arg(b).arg(d);
    shortcut(Qt::Key_PageDown, QString());
    bool const stops = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(c).arg(a).arg(b).arg(d);
    shortcut(Qt::Key_BracketRight, QStringLiteral("]"));
    bool const keyRight = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(c).arg(d).arg(b).arg(a);
    shortcut(Qt::Key_PageUp, QString());
    bool const keyUp = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(c).arg(d).arg(a).arg(b);
    report(QStringLiteral("Ctrl+Alt+Shift+Page Up and Page Down move the page you are in"), keyDown && stops && keyRight && keyUp && tabs->activeTabId() == a, shape(a));

    alone({ a, b, c, d });
    tabs->activateTab(a);
    tabs->placeBesidePage(a, b, QStringLiteral("bottom"));
    tabs->setSplitPaneRatios(splitOf(a), { 0.6, 0.4 });
    settle({ a, b });
    openCard(a);
    shot(QStringLiteral("card-stacked"));
    bool const said = words("swap") == QStringLiteral("Swap places") && words("even") == QStringLiteral("Even heights") && !line("up");
    toCard(line("swap"));
    click(at(line("swap")));
    pump(300);
    report(QStringLiteral("two stacked pages: Swap places and Even heights"), said && shape(a) == QStringLiteral("%1,%2 stacked").arg(b).arg(a) && std::abs(share(a) - 0.6) < 0.001,
        QStringLiteral("%1 | %2 | %3").arg(words("swap"), words("even"), shape(a)));
}

void SplitViewVerify::sidebarMap(int a, int b, int c, int d)
{
    splitTwo(a, b);
    qreal const oneLine = row(a)->height();
    layOut({ a, b, c, d });
    away();
    auto cell = [&](int id) { return half(id) ? half(id)->mapRectToScene(QRectF(0, 0, half(id)->width(), half(id)->height())) : QRectF(); };
    bool const two = row(a)->height() > oneLine * 1.6 && cell(a).center().y() < cell(c).center().y() && cell(b).center().y() < cell(d).center().y()
        && cell(a).center().x() < cell(b).center().x() && std::abs(cell(a).left() - cell(c).left()) < 1 && row(a) == row(d);
    shot(QStringLiteral("row-four"));
    report(QStringLiteral("two by two: one row with a map of two lines"), two, QStringLiteral("%1 high, one line is %2").arg(row(a)->height()).arg(oneLine));

    // Dragging inside the map trades places; Escape doesn't.
    auto drag = [&](int id, int target, bool keep) {
        QPointF const from = at(half(id));
        moveTo(from);
        pump(20);
        press(from);
        glide(at(half(target)), 12, 14, true);
        if (keep)
            shot(QStringLiteral("row-trading"));
        if (!keep)
            escape();
        release(pointer);
        pump(400);
    };
    drag(a, d, false);
    bool const kept = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(a).arg(c).arg(b).arg(d);
    drag(a, d, true);
    bool const traded = shape(a) == QStringLiteral("%1,%2 / %3,%4").arg(d).arg(c).arg(b).arg(a);
    report(QStringLiteral("two by two: a page dragged onto another in the row trades places"), kept && traded, shape(a));

    layOut({ a, b, c });
    away();
    bool const large = cell(a).height() > cell(b).height() * 1.7 && cell(b).center().y() < cell(c).center().y() && std::abs(cell(b).left() - cell(c).left()) < 1;
    shot(QStringLiteral("row-large"));
    report(QStringLiteral("one large with two stacked: the row shows it so"), large);

    // The second sidebar, and a folder's tiles.
    QString const home = tabs->activeWorkspaceId();
    QString const elsewhere = tabs->createWorkspace(QStringLiteral("Elsewhere"));
    if (tabs->activeWorkspaceId() != home)
        tabs->switchWorkspace(home);
    qreal const twoLines = row(a)->height();
    tabs->moveSplitGroupToWorkspace(splitOf(a), elsewhere);
    QMetaObject::invokeMethod(chromeHost(), "openOrganizer");
    chromeHost()->setProperty("organizerWorkspaceId", elsewhere);
    pump(900);
    auto* const organizer = win->findChild<QQuickItem*>(QStringLiteral("organizerSidebarList"));
    QQuickItem* const there = organizer ? itemFrom(organizer, "rowItemForTab", a) : nullptr;
    bool const same = there && there->isVisible() && std::abs(there->height() - twoLines) < 1
        && findInTree(there, QStringLiteral("splitMiniTab_%1").arg(c));
    shot(QStringLiteral("row-second-sidebar"));
    QMetaObject::invokeMethod(chromeHost(), "closeOrganizer", Q_ARG(QVariant, true));
    pump(500);
    tabs->moveSplitGroupToWorkspace(splitOf(a), home);
    pump(300);
    QString const grid = tabs->createGroup(QStringLiteral("Map"));
    layOut({ a, b, c, d });
    tabs->setSplitGroupFolder(splitOf(a), grid);
    tabs->setGroupViewMode(grid, QStringLiteral("grid"));
    tabs->setGroupExpanded(grid, true);
    pump(700);
    auto spot = [&](int id) { return at(findInTree(row(a), QStringLiteral("splitTileMapCell_%1").arg(id))); };
    bool const map = spot(a).x() > 0 && spot(a).x() < spot(b).x() && spot(a).y() < spot(c).y() && std::abs(spot(a).x() - spot(c).x()) < 1 && std::abs(spot(b).y() - spot(a).y()) < 1;
    shot(QStringLiteral("tile-four"));
    // A press on a corner of the tile opens that page.
    click(at(row(a), 0.8, 0.8));
    pump(200);
    bool const opens = tabs->activeTabId() == d;
    report(QStringLiteral("the second sidebar and a folder's tile show the same map"), same && map && opens,
        QStringLiteral("second sidebar %1, tile %2, its corner opens that page %3").arg(same).arg(map).arg(opens));
    tabs->setSplitGroupFolder(splitOf(a), QString());
    tabs->closeGroup(grid);
    pump(300);
}

// What is wrong with the names in the sidebar row of this tab's split: each half shows its own page's name, inside
// that half, and nothing else in the sidebar writes there. Empty when all is well.
QString SplitViewVerify::namesOutOfPlace(int id) const
{
    QQuickItem* const split = row(id);
    if (!split || !half(id))
        return QStringLiteral("no split row");
    QRectF const place = split->mapRectToScene(QRectF(0, 0, split->width(), split->height())).adjusted(1, 1, -1, -1);
    QStringList wrong;
    QHash<int, int> names;
    // `seen` is what clips and layers on the way down leave of the picture.
    std::function<void(QQuickItem*, qreal, QRectF)> const look = [&](QQuickItem* it, qreal opacity, QRectF seen) {
        opacity *= it->opacity();
        if (!it->isVisible() || opacity < 0.02)
            return;
        QRectF const box = it->mapRectToScene(QRectF(0, 0, it->width(), it->height()));
        QObject* const layer = it->property("layer").value<QObject*>();
        if (it->clip() || (layer && layer->property("enabled").toBool()))
            seen &= box;
        QString const says = it->inherits("QQuickText") ? it->property("text").toString() : QString();
        QRectF const drawn = QRectF(box.topLeft(), QSizeF(it->property("contentWidth").toReal(), box.height())) & seen;
        if (says.size() > 1 && drawn.intersects(place)) {
            int of = -1;
            QQuickItem* owner = it;
            while (owner && owner != split && !owner->objectName().startsWith(QLatin1String("splitMiniTab_")))
                owner = owner->parentItem();
            if (owner && owner != split)
                of = owner->property("paneTabId").toInt();
            auto const* const t = tabs->tabById(of);
            QRectF const own = owner ? owner->mapRectToScene(QRectF(0, 0, owner->width(), owner->height())) : QRectF();
            if (!t || row(of) != split || says != t->title || !own.adjusted(-0.5, -0.5, 0.5, 0.5).contains(drawn)) {
                QQuickItem* from = it;
                while (from->parentItem() && !from->property("rowKey").isValid())
                    from = from->parentItem();
                wrong << QStringLiteral("\"%1\" at %2..%3 (row %4, opacity %5, pooled %6, fade %7)").arg(says.left(24)).arg(drawn.left()).arg(drawn.right())
                             .arg(from->property("rowKey").toString()).arg(opacity).arg(from->property("pooled").toString(), from->property("listFade").toString());
            } else {
                ++names[of];
            }
        }
        for (QQuickItem* child : it->childItems())
            look(child, opacity, seen);
    };
    look(sidebar(), 1.0, QRectF(0, 0, win->width(), win->height()));
    for (int pane : order(id)) {
        if (names.value(pane) != 1)
            wrong << QStringLiteral("%1 names on the half of %2").arg(names.value(pane)).arg(pane);
    }
    return wrong.join(QStringLiteral("; "));
}

// RAV-399: the pair's row shows one name in each half, and no name of a row that made way for it. The order of the
// tabs matters: the row left behind was the upper one, when the lower tab was dropped on its page.
void SplitViewVerify::theNames()
{
    auto page = [&](QString const& file, QString const& title) {
        int const id = tabs->createTab(pageFile(file, QStringLiteral("<title>%1</title><body style='background:#456'>").arg(title.toHtmlEscaped())), true);
        waitFor([&]() { return onScreen(id) && tabs->tabById(id)->title == title; }, 8000);
        pump(250);
        return id;
    };
    int const paper = page(QStringLiteral("paper"), QStringLiteral("Paper: a small shop for folded things"));
    int const forge = page(QStringLiteral("forge"), QStringLiteral("Someone/paper: The plans for folded things"));
    int const shop = page(QStringLiteral("shop"), QStringLiteral("Names.example • Login"));
    int const cloud = page(QStringLiteral("cloud"), QStringLiteral("paper.example | paper.example settings"));
    QVector<int> const four { paper, forge, shop, cloud };
    QString const folder = tabs->createGroup(QStringLiteral("Paper"), true);
    tabs->setGroupExpanded(folder, true);
    QStringList wrong;
    // One change at a time, each once the rows of the last one are drawn: a row moved while it still fades in stays
    // invisible, and an invisible name left behind would count as none.
    auto apart = [&](QString const& home) {
        auto drawn = [&]() {
            pump(40); // the row is there
            return waitFor([&]() { return hiddenRows().isEmpty(); }, 1500);
        };
        bool seen = drawn();
        for (int id : four) {
            if (!splitOf(id).isEmpty()) {
                alone({ id });
                seen &= drawn();
            }
        }
        for (int id : four) {
            if (tabs->tabById(id)->groupId != home) {
                tabs->setTabGroup(id, home);
                seen &= drawn();
            }
        }
        for (int i = 1; i < four.size(); ++i) {
            tabs->reorderTabRelative(four.at(i), four.at(i - 1), true);
            seen &= drawn();
        }
        pump(250);
        if (!seen || !hiddenRows().isEmpty())
            wrong << QStringLiteral("not every row was drawn before: %1").arg(hiddenRows());
    };
    int looked = 0;
    auto look = [&](QString const& what, int id) {
        ++looked;
        QString const bad = namesOutOfPlace(id);
        if (!bad.isEmpty()) {
            wrong << QStringLiteral("%1: %2").arg(what, bad);
            shot(QStringLiteral("names-wrong-%1").arg(looked));
        }
    };
    auto told = [&](char const* what) {
        report(QLatin1String(what), wrong.isEmpty() && looked > 0, QStringLiteral("%1 of %2 wrong %3").arg(wrong.size()).arg(looked).arg(wrong.mid(0, 4).join(QStringLiteral(" || "))));
        wrong.clear();
        looked = 0;
    };

    // Every tab dropped on every other's page, on each edge in turn. Loose: only a lower tab on an upper one's page.
    struct Edge {
        char const* name;
        qreal fx, fy;
    };
    Edge const edges[] { { "right", 0.95, 0.5 }, { "left", 0.05, 0.5 }, { "bottom", 0.5, 0.9 }, { "top", 0.5, 0.1 } };
    int turn = 0;
    for (QString const& home : { folder, QString() }) {
        for (int front : four) {
            for (int held : four) {
                if (held == front || (home.isEmpty() && held < front))
                    continue;
                apart(home);
                tabs->activateTab(front);
                waitFor([&]() { return onScreen(front); });
                Edge const& edge = edges[turn++ % 4];
                dropOn(atRow(held), front, edge.fx, edge.fy);
                pump(300);
                QString const what = QStringLiteral("%1 on the %2 of %3").arg(four.indexOf(held)).arg(QLatin1String(edge.name)).arg(four.indexOf(front));
                look(what, front);
                shot(QStringLiteral("names-%1").arg(turn));
            }
        }
        told(home.isEmpty() ? "names: a loose tab dropped on another's page: each half has its own name and nothing else"
                            : "names: a tab dropped on a page of its pinned folder: each half has its own name and nothing else");
    }

    // The same pairs from the hover card or the menu, and what can change afterwards.
    for (int front : four) {
        for (int other : four) {
            if (other <= front)
                continue;
            apart(folder);
            tabs->activateTab(front);
            tabs->splitTabs(front, other);
            pump(300);
            look(QStringLiteral("%1 with %2").arg(four.indexOf(front)).arg(four.indexOf(other)), front);
        }
    }
    told("names: a pair made without a drag: each half has its own name and nothing else");

    apart(folder);
    tabs->activateTab(shop);
    for (int again = 0; again < 6; ++again) { // while the rows of the last change still move
        int const other = again % 2 ? cloud : forge;
        tabs->splitTabs(shop, other, again % 3 == 0);
        pump(25);
        tabs->unsplitTab(other, true);
        pump(again * 20);
    }
    tabs->splitTabs(shop, forge, true);
    pump(320);
    look(QStringLiteral("made again at once"), shop);
    for (int id : { shop, forge }) {
        tabs->activateTab(id);
        pump(200);
        look(QStringLiteral("in front"), shop);
        moveTo(at(half(id)));
        pump(250);
        look(QStringLiteral("pointed at"), shop);
        away();
    }
    int const wide = ctx.config->sidebarWidth();
    for (int width : { 220, 400, wide }) {
        ctx.config->setSidebarWidth(width);
        pump(350);
        look(QStringLiteral("sidebar %1, half %2").arg(width).arg(half(shop)->width()), shop);
        shot(QStringLiteral("names-wide-%1").arg(width));
    }
    tabs->activateTab(shop);
    view(shop)->runJavaScript(QStringLiteral("document.title='A much longer name than before, for the same page'"));
    bool const renamed = waitFor([&]() { return tabs->tabById(shop)->title.startsWith(QLatin1String("A much")); });
    pump(60);
    look(renamed ? QStringLiteral("a new name") : QStringLiteral("the page kept its old name"), shop);
    tabs->splitTabs(shop, cloud);
    pump(350);
    look(QStringLiteral("three"), shop);
    layOut({ shop, forge, cloud });
    look(QStringLiteral("one large with two stacked"), shop);
    shot(QStringLiteral("names-stacked"));
    told("names: made again at once, in front, pointed at, narrow and wide, a new name, three pages and stacked");

    alone(four);
    for (int id : four)
        tabs->closeTab(id);
    tabs->closeGroup(folder);
    pump(300);
}

void SplitViewVerify::smallWindow(int a, int b, int c, int d, int e)
{
    layOut({ a, b, c, d });
    tabs->activateTab(c);
    tabs->activateTab(a);
    pump(200);
    QString const before = shape(a);
    QSize const least = win->minimumSize();
    win->setMinimumSize(QSize(1, 1));
    qreal const beside = win->width() - canvas->width();
    // Too narrow for two columns: the page in front and the one used last before it, one above the other.
    win->resize(qRound(beside + 560), 900);
    pump(500);
    waitFor([&]() { return onScreen(a) && onScreen(c) && !onScreen(b) && !onScreen(d); });
    settle({ a, c });
    bool const narrow = onScreen(a) && onScreen(c) && !onScreen(b) && !onScreen(d) && pageRect(a).bottom() < pageRect(c).top() && badFit({ a, c }).isEmpty();
    bool const awake = loaded(b) && loaded(d) && shape(a) == before && half(b) && half(d);
    shot(QStringLiteral("narrow"));
    // Another page comes to the front from its row.
    tabs->activateTab(d);
    settle({ a, d });
    bool const front = onScreen(d) && onScreen(a) && !onScreen(c) && !onScreen(b);
    bool const calm = !handle(a) && !findInTree(canvas, QStringLiteral("splitDivider_0"));
    // Nothing lands while it is so.
    Drop const drop = dropOn(atRow(e), d, 0.5, 0.95);
    bool const none = shape(a) == before && drop.label.isEmpty() && !drop.says.isEmpty();
    report(QStringLiteral("too narrow: two pages one above the other, the others stay in the row and awake"), narrow && awake && front && calm && none,
        QStringLiteral("two shown %1, all kept %2, another to the front %3, no handles %4, a drop: \"%5\"").arg(narrow).arg(awake).arg(front).arg(calm).arg(drop.says));
    // Too low as well: only the page in front.
    win->resize(qRound(beside + 560), 340);
    pump(500);
    waitFor([&]() { return onScreen(d) && !onScreen(a); });
    bool const one = onScreen(d) && !onScreen(a) && !onScreen(b) && !onScreen(c) && badFit({ d }).isEmpty();
    // Wide but low: beside each other.
    win->resize(1280, 340);
    pump(500);
    waitFor([&]() { return onScreen(d) && onScreen(a); });
    bool const low = onScreen(d) && onScreen(a) && !onScreen(b) && !onScreen(c) && std::abs(pageRect(a).y() - pageRect(d).y()) < 1;
    win->resize(1280, 900);
    settle({ a, b, c, d });
    win->setMinimumSize(least);
    report(QStringLiteral("too low: beside each other, or the page in front alone; with room again all four are back"),
        one && low && shape(a) == before && badFit({ a, b, c, d }).isEmpty(), QStringLiteral("alone %1, beside %2, back %3").arg(one).arg(low).arg(shape(a) == before));

    // A page that would become too small.
    alone({ a, b, c, d });
    splitThree(a, b, c); // the last one has a fifth of the width
    Drop const tight = dropOn(atRow(d), c, 0.95, 0.5);
    report(QStringLiteral("a page too small for another can't take one"), !tight.says.isEmpty() && tight.label.isEmpty() && splitOf(d).isEmpty(), tight.says);
}

// Every Item of that name in the canvas that shows.
QVector<QQuickItem*> SplitViewVerify::shownItems(QString const& name) const
{
    QVector<QQuickItem*> out;
    std::function<void(QQuickItem*)> look = [&](QQuickItem* it) {
        if (it->objectName() == name && it->isVisible())
            out << it;
        for (QQuickItem* child : it->childItems())
            look(child);
    };
    look(canvas);
    return out;
}

// "" when each of these pages has the question `name` over it, every word of it and its buttons, and no other page has.
QString SplitViewVerify::askedWrong(QString const& name, QVector<int> const& ids) const
{
    QStringList bad;
    QVector<QQuickItem*> const all = shownItems(name);
    if (all.size() != ids.size())
        bad << QStringLiteral("%1 shown for %2 pages").arg(all.size()).arg(ids.size());
    for (int id : ids) {
        QRectF const page = pageRect(id);
        QQuickItem* const it = findInTree(pageBody(id), name);
        QRectF const r = it ? QRectF(it->mapToScene(QPointF(0, 0)), it->size()) : QRectF();
        if (!it || !it->isVisible() || !page.contains(r))
            bad << QStringLiteral("page %1 (%2x%3 at %4,%5): the question is %6x%7 at %8,%9").arg(id).arg(page.width()).arg(page.height()).arg(page.x()).arg(page.y()).arg(r.width()).arg(r.height()).arg(r.x()).arg(r.y());
        std::function<void(QQuickItem*)> inside = [&](QQuickItem* child) {
            QRectF const c(child->mapToScene(QPointF(0, 0)), child->size());
            if (child->isVisible() && c.width() > 0 && !r.adjusted(-0.5, -0.5, 0.5, 0.5).contains(c))
                bad << QStringLiteral("page %1: %2 \"%3\" sticks out of its question").arg(id).arg(QString::fromLatin1(child->metaObject()->className()), child->objectName());
            if (child->isVisible() && child->property("truncated").toBool())
                bad << QStringLiteral("page %1: \"%2\" is cut short").arg(id).arg(child->property("text").toString());
            for (QQuickItem* next : child->childItems())
                inside(next);
        };
        if (it)
            inside(it);
    }
    return bad.join(QStringLiteral("; "));
}

// A page's question shows over the page that asks, whichever is in front: leaving with changes, reading the
// clipboard, several downloads, and the word that some couldn't be saved.
void SplitViewVerify::theQuestions(int a, int b, int c)
{
    auto* const downloads = DownloadGuard::instance();
    downloads->setFetchHandlerForTesting([](QString const&, QString const&, bool) {});
    QString const leave = QStringLiteral("beforeUnloadBar"), paste = QStringLiteral("pasteConfirmBar"), files = QStringLiteral("downloadPromptBar"),
                  lost = QStringLiteral("downloadNoticeBar");
    // Use a local site so the download guard can identify it.
    DownloadFloodFixtureServer server;
    if (!server.start(INADDR_LOOPBACK)) {
        report(QStringLiteral("local server for page questions"), false);
        downloads->setFetchHandlerForTesting({});
        return;
    }
    QString const site = DownloadGuard::siteKeyForUrl(server.baseUrl());
    auto asker = [&](QString const& title) {
        int const id = tabs->createTab(server.baseUrl() + QStringLiteral("/plain"), true);
        if (!waitFor([&]() { return onScreen(id) && !view(id)->isLoading() && tabs->tabById(id)->title == QStringLiteral("Plain"); }, 8000))
            return id;
        view(id)->evaluateJavaScript(QStringLiteral("(()=>{document.body.innerHTML=\"<textarea style='width:90%;height:200px'></textarea>\";"
                                                    "addEventListener('beforeunload',e=>{e.preventDefault();e.returnValue=''});document.title='%1';return 1})()")
                                         .arg(title),
            [](QString const&) {});
        waitFor([&]() { return tabs->tabById(id)->title == title; }, 4000);
        return id;
    };
    int const one = asker(QStringLiteral("Asks"));
    int const two = asker(QStringLiteral("Asks too"));
    if (!view(one) || !view(two) || tabs->tabById(one)->title != QStringLiteral("Asks") || tabs->tabById(two)->title != QStringLiteral("Asks too")) {
        report(QStringLiteral("both pages ready to ask questions"), false);
        downloads->setFetchHandlerForTesting({});
        tabs->closeTab(one);
        tabs->closeTab(two);
        return;
    }
    auto standing = [&](QVector<int> const& ids) {
        alone({ a, b, c, one, two });
        QVariantList list;
        for (int id : ids)
            list << id;
        tabs->activateTab(ids.first());
        if (ids.size() > 1)
            tabs->layOutTabs(list);
        waitFor([&]() { return badFit(ids).isEmpty(); });
        pump(500);
    };
    // Each needs a click in the page first, as a person's.
    auto askLeave = [&](int id) {
        if (!view(id))
            return;
        click(view(id)->mapToScene(QPointF(60, 100)));
        if (!waitFor([&]() { return view(id) && view(id)->needsBeforeUnloadCheck(); }, 3000))
            return;
        tabs->requestCloseTab(id);
        waitFor([&]() { return view(id) && view(id)->beforeUnloadPending(); }, 6000);
        pump(150);
    };
    // Deliver the same request Ladybird sends, without touching the desktop clipboard.
    // The view owns the pending answer and the real buttons deliver it.
    auto askPaste = [&](int id) {
        if (auto const* page = view(id) ? view(id)->pageViewPtr() : nullptr; page && page->on_request_paste_confirmation)
            page->on_request_paste_confirmation([](bool) {});
        pump(150);
    };
    auto askDownload = [&](int id, bool canFetch) {
        if (!view(id))
            return;
        for (int i = 0; i < 9; ++i) // the first few are for the clicks before
            downloads->decideDownload(QStringLiteral("https://files.example/%1.zip").arg(i), QStringLiteral("%1.zip").arg(i), false, view(id)->engineViewId(), canFetch);
        pump(100);
    };
    auto answer = [&](int id, char const* button) {
        QQuickItem* const it = findInTree(pageBody(id), QLatin1String(button));
        if (it && it->isVisible())
            click(at(it));
        pump(200);
    };

    QStringList bad;
    auto look = [&](QString const& when, QString const& name, QVector<int> const& ids) {
        if (QString const wrong = askedWrong(name, ids); !wrong.isEmpty())
            bad << when + QStringLiteral(": ") + wrong;
    };
    for (QVector<int> const& ids : { QVector<int> { a, b, c, one }, QVector<int> { a, one }, QVector<int> { one } }) {
        standing(ids);
        askLeave(one);
        look(QStringLiteral("%1 pages").arg(ids.size()), leave, { one });
        shot(QStringLiteral("question-%1").arg(ids.size()));
        if (ids.size() > 1) {
            tabs->activateTab(a);
            pump(200);
            look(QStringLiteral("%1 pages, another in front").arg(ids.size()), leave, { one });
        }
        answer(one, "beforeUnloadStayButton");
        look(QStringLiteral("%1 pages, answered").arg(ids.size()), leave, {});
        if (!tabs->tabById(one))
            bad << QStringLiteral("Stay closed the page");
    }
    report(QStringLiteral("leaving with changes is asked over the page that asks, in front or not"), bad.isEmpty(), bad.join(QStringLiteral("; ")));

    bad.clear();
    standing({ a, b, one, c });
    tabs->activateTab(one);
    askPaste(one);
    look(QStringLiteral("the clipboard, in front"), paste, { one });
    tabs->activateTab(b);
    pump(200);
    look(QStringLiteral("the clipboard, another in front"), paste, { one });
    answer(one, "pasteConfirmDenyButton");
    look(QStringLiteral("the clipboard, answered"), paste, {});
    tabs->activateTab(b);
    askDownload(one, true);
    look(QStringLiteral("downloads"), files, { one });
    shot(QStringLiteral("question-downloads"));
    answer(one, "downloadPromptBlockButton");
    look(QStringLiteral("downloads, answered"), files, {});
    downloads->resetSitePermissions(site);
    askDownload(one, false);
    answer(one, "downloadPromptAllowButton");
    look(QStringLiteral("files that couldn't be saved"), lost, { one });
    shot(QStringLiteral("question-lost-files"));
    answer(one, "downloadNoticeOkButton");
    look(QStringLiteral("files that couldn't be saved, answered"), lost, {});
    report(QStringLiteral("the clipboard, several downloads and lost files are asked over the page that asks, with another in front"), bad.isEmpty(), bad.join(QStringLiteral("; ")));

    // Two at once, each answered on its own.
    bad.clear();
    standing({ one, a, b, two });
    askLeave(one);
    // A navigation in a second view can ask while the first close still awaits its answer.
    // Send its request at the view boundary so it does not depend on a second modal event loop.
    tabs->activateTab(two);
    if (auto const* page = view(two) ? view(two)->pageViewPtr() : nullptr; page && page->on_request_before_unload)
        page->on_request_before_unload(String {}, [](bool) {});
    pump(200);
    look(QStringLiteral("both"), leave, { one, two });
    shot(QStringLiteral("question-two-pages"));
    escape();
    pump(300);
    look(QStringLiteral("Escape answers the page in front"), leave, { one });
    askPaste(two);
    look(QStringLiteral("another kind on the other"), paste, { two });
    look(QStringLiteral("while the first still asks"), leave, { one });
    answer(two, "pasteConfirmDenyButton");
    answer(one, "beforeUnloadStayButton");
    look(QStringLiteral("all answered"), leave, {});
    report(QStringLiteral("two pages may ask at once, each over itself"), bad.isEmpty(), bad.join(QStringLiteral("; ")));

    // The smallest page a split has: the question is whole, and the next one waits for it.
    bad.clear();
    standing({ a, b, c, one });
    askLeave(one);
    askPaste(one);
    tabs->setSplitPaneRatios(splitOf(one), { 0.82, 0.18, 0.82, 0.18 });
    tabs->resizeSplit(splitOf(one), a, b, 1.0 - 244.0 / (canvas->width() - 6));
    settle({ a, b, c });
    look(QStringLiteral("a small page, the first question"), paste, { one });
    look(QStringLiteral("a small page, the second waits"), leave, {});
    shot(QStringLiteral("question-small-page"));
    answer(one, "pasteConfirmDenyButton");
    look(QStringLiteral("a small page, the second"), leave, { one });
    shot(QStringLiteral("question-small-page-second"));
    // With the find bar in its corner the question goes below it.
    QMetaObject::invokeMethod(canvas, "openFindBar");
    pump(500);
    look(QStringLiteral("below the find bar"), leave, { one });
    QQuickItem* const find = findInTree(canvas, QStringLiteral("findBar"));
    QQuickItem* const asked = findInTree(pageBody(one), leave);
    if (!find || !asked || QRectF(find->mapToScene(QPointF(0, 0)), find->size()).intersects(QRectF(asked->mapToScene(QPointF(0, 0)), asked->size())))
        bad << QStringLiteral("the find bar and the question cover each other");
    shot(QStringLiteral("question-find"));
    QMetaObject::invokeMethod(canvas, "closeFindBar", Q_ARG(QVariant, true));
    pump(200);
    answer(one, "beforeUnloadStayButton");
    report(QStringLiteral("a question is whole on the smallest page, one after the other, and clear of the find bar"), bad.isEmpty(), bad.join(QStringLiteral("; ")));

    // A narrow window and full screen show fewer pages: a question goes with its page.
    bad.clear();
    standing({ a, one, b, c });
    tabs->activateTab(one);
    askPaste(one);
    QSize const least = win->minimumSize();
    qreal const beside = win->width() - canvas->width();
    win->setMinimumSize(QSize(1, 1));
    win->resize(qRound(beside + 420), 900);
    pump(600);
    look(QStringLiteral("a narrow window"), paste, { one });
    shot(QStringLiteral("question-narrow"));
    tabs->activateTab(c);
    tabs->activateTab(b);
    pump(400);
    if (onScreen(one))
        bad << QStringLiteral("the narrow window shows a third page");
    look(QStringLiteral("a narrow window, its page not shown"), paste, {});
    tabs->activateTab(one);
    pump(400);
    look(QStringLiteral("a narrow window, its page back"), paste, { one });
    win->resize(1280, 900);
    win->setMinimumSize(least);
    settle({ a, b, c });
    look(QStringLiteral("wide again"), paste, { one });
    tabs->setTabHtmlFullscreenForTesting(one, true);
    pump(900);
    look(QStringLiteral("full screen"), paste, { one });
    tabs->setTabHtmlFullscreenForTesting(one, false);
    pump(900);
    tabs->activateTab(b);
    tabs->setTabHtmlFullscreenForTesting(b, true);
    pump(900);
    look(QStringLiteral("another page in full screen"), paste, {});
    tabs->setTabHtmlFullscreenForTesting(b, false);
    pump(900);
    look(QStringLiteral("back from full screen"), paste, { one });
    answer(one, "pasteConfirmDenyButton");
    report(QStringLiteral("in a narrow window and in full screen a question stays with its page"), bad.isEmpty(), bad.join(QStringLiteral("; ")));

    alone({ a, b, c, one, two });
    downloads->resetSitePermissions(site);
    downloads->setFetchHandlerForTesting({});
    pump(500);
    tabs->closeTab(one);
    tabs->closeTab(two);
    pump(200);
}

// The page in front goes to sleep or closes: the nearest awake page of its split takes over.
void SplitViewVerify::leavingPages(int a, int b, int c, int d, int outside)
{
    for (bool pinned : { false, true }) {
        QString const kind = pinned ? QStringLiteral(" (pinned)") : QString();
        for (int id : { a, b, c, d })
            tabs->wakeTabInBackground(id);
        layOut({ a, b, c, d }); // a over c, beside b over d
        if (pinned)
            tabs->setSplitGroupPinned(splitOf(a), true);
        tabs->activateTab(outside);
        tabs->activateTab(a);
        tabs->unloadTab(c);
        pump(200);
        tabs->unloadTab(a);
        pump(300);
        report(QStringLiteral("unloading the page in front, its neighbour asleep: an awake page of the split takes over") + kind,
            tabs->activeTabId() == b && onScreen(b) && onScreen(d) && !loaded(c), QStringLiteral("front %1, split %2").arg(tabs->activeTabId()).arg(shape(a)));
        if (pinned)
            tabs->setSplitGroupPinned(splitOf(a), false);

        for (bool allAsleep : { false, true }) {
            for (int id : { a, b, c })
                tabs->wakeTabInBackground(id);
            layOut({ a, b, c });
            int const gone = makeTab(QStringLiteral("Gone"), QColor(0x33, 0x55, 0x88));
            tabs->placeBesidePage(a, gone, QStringLiteral("bottom")); // a over gone, beside b over c
            if (pinned)
                tabs->setSplitGroupPinned(splitOf(a), true);
            settle({ a, b, c, gone });
            QString const was = shape(a);
            QVector<int> const nearest = tabs->splitGroupById(splitOf(gone))->nearest(gone);
            tabs->activateTab(outside);
            tabs->activateTab(gone);
            for (int i = 0; i < (allAsleep ? 3 : 1); ++i)
                tabs->unloadTab(nearest.at(i));
            pump(200);
            tabs->closeTab(gone);
            pump(400);
            int const want = nearest.at(allAsleep ? 0 : 1);
            report((allAsleep ? QStringLiteral("closing the page in front, every other page asleep: the nearest wakes")
                              : QStringLiteral("closing the page in front, its neighbour asleep: an awake page of the split takes over")) + kind,
                tabs->activeTabId() == want && loaded(want) && onScreen(want) && order(a).size() == 3,
                QStringLiteral("was %1, front %2, now %3, front %4 instead of %5").arg(was).arg(gone).arg(shape(a)).arg(tabs->activeTabId()).arg(want));
            if (pinned)
                tabs->setSplitGroupPinned(splitOf(a), false);
        }
    }
    for (int id : { a, b, c, d })
        tabs->wakeTabInBackground(id);
    alone({ a, b, c, d });
}

// What is under a held tab changes, and what letting go does to a pinned tab.
void SplitViewVerify::heldTab(int a, int b, int c, int d, int e)
{
    auto same = [](QRectF const& p, QRectF const& q) {
        return std::abs(p.x() - q.x()) < 1.5 && std::abs(p.y() - q.y()) < 1.5 && std::abs(p.width() - q.width()) < 1.5 && std::abs(p.height() - q.height()) < 1.5;
    };
    auto text = [](QRectF const& r) { return QStringLiteral("%1x%2 at %3,%4").arg(r.width()).arg(r.height()).arg(r.x()).arg(r.y()); };
    auto hold = [&](int id, QPointF to) {
        QPointF const from = atRow(id);
        moveTo(from);
        press(from);
        glide(from + QPointF(4, 14), 3, 10, true);
        glide(to, 10, 10, true);
        pump(250);
    };
    alone({ a, b, c, d, e });
    splitTwo(a, b, 0.5);
    int const gone = makeTab(QStringLiteral("Gone"), QColor(0x33, 0x55, 0x88));
    tabs->splitTabs(a, gone, true, false);
    tabs->resetSplitPaneRatios(splitOf(a));
    tabs->activateTab(b);
    settle({ a, b, gone });
    hold(e, onPage(b, 0.5, 0.93)); // The preview widens from a third to half the canvas.
    QRectF const first = glassRect();
    tabs->closeTab(gone);
    settle({ a, b });
    QRectF const still = glassRect(); // without a move
    QString const word = dragLabel();
    moveTo(onPage(b, 0.5, 0.95), true);
    pump(250);
    QRectF const shown = glassRect();
    release(pointer);
    settle({ a, b, e });
    report(QStringLiteral("a page of the split closes while a tab is held over it: the glass follows at once"), first.width() > 0 && first.width() < still.width() && word == QLatin1String("Split") && same(still, pageRect(e)) && same(shown, pageRect(e)) && !splitOf(e).isEmpty(),
        QStringLiteral("said \"%1\", after closing \"%2\" %3, after a move %4, landed %5").arg(text(first), word, text(still), text(shown), text(pageRect(e))));

    layOut({ a, b, c, d });
    hold(e, onPage(a, 0.5, 0.93));
    QString const full = glassSays();
    QString const none = dragLabel();
    tabs->unsplitTab(c, true);
    settle({ a, b, d });
    bool const gone2 = !glass() && dragLabel().isEmpty(); // the page is twice as high now, so this is its middle
    moveTo(onPage(a, 0.5, 0.93), true);
    pump(250);
    QString const label = dragLabel();
    release(pointer);
    pump(400);
    report(QStringLiteral("a full split gets room while a tab is held: it can land"), !full.isEmpty() && none.isEmpty() && gone2 && label == QLatin1String("Split") && !splitOf(e).isEmpty() && splitOf(e) == splitOf(a),
        QStringLiteral("said \"%1\" \"%2\", gone at once %3, then \"%4\", landed as %5").arg(full, none).arg(gone2).arg(label, shape(e)));

    alone({ a, b, c, d, e });
    tabs->activateTab(a);
    QString const home = tabs->tabById(a)->workspaceId;
    QString const other = tabs->createWorkspace(QStringLiteral("Other"));
    tabs->switchWorkspace(home);
    pump(900);
    QQuickItem* dot = nullptr;
    for (QObject* o : win->findChildren<QObject*>()) {
        if (!dot && o->metaObject()->indexOfMethod("spaceDotItemFor(QVariant)") >= 0)
            dot = itemFrom(o, "spaceDotItemFor", other);
    }
    hold(e, onPage(a, 0.05, 0.5));
    QString const over = dragLabel();
    moveTo(at(dot), true); // a fast hand: no move in between
    pump(300);
    QString const onDot = dragLabel();
    bool const glassStill = glass() != nullptr;
    release(pointer);
    pump(600);
    report(QStringLiteral("from a page straight to a Space dot: the glass and the word are gone, and the tab goes to that Space"),
        dot && over == QLatin1String("Split") && onDot.isEmpty() && !glassStill && tabs->tabById(e)->workspaceId == other && splitOf(e).isEmpty(),
        QStringLiteral("dot %1, \"%2\" then \"%3\", glass still there %4, in the other Space %5").arg(dot != nullptr).arg(over, onDot).arg(glassStill).arg(tabs->tabById(e)->workspaceId == other));
    tabs->moveTabToWorkspace(e, home, {});
    tabs->switchWorkspace(home);
    pump(600);

    // Pinned: c, e, d. e goes beside a loose page, and comes back between the two.
    for (int id : { c, e, d })
        tabs->setTabPinned(id, true);
    tabs->reorderTabRelative(e, c, true);
    tabs->reorderTabRelative(d, e, true);
    tabs->activateTab(a);
    pump(500);
    auto pinnedNow = [&]() {
        QVector<int> ids;
        for (TabEntry const& t : tabs->tabs()) {
            if (t.isPinned && t.workspaceId == home)
                ids << t.id;
        }
        return SplitViewVerify::text(ids);
    };
    QString const before = pinnedNow();
    hold(e, onPage(a, 0.95, 0.5));
    QString const says = dragLabel();
    shot(QStringLiteral("drop-unpins"));
    QQuickItem* const wordItem = findInTree(sidebar(), QStringLiteral("dragGhostLabel"));
    auto whole = [&]() { return QRectF(0, 0, win->width(), win->height()).contains(QRectF(at(wordItem, 0, 0), at(wordItem, 1, 1))); };
    bool inside = whole();
    moveTo(QPointF(win->width() - 12, pageRect(a).center().y()), true);
    pump(60);
    inside = inside && whole() && dragLabel() == says;
    moveTo(QPointF(pageRect(a).center().x(), win->height() - 12), true);
    pump(60);
    inside = inside && whole() && dragLabel() == says;
    moveTo(onPage(a, 0.95, 0.5), true);
    pump(60);
    release(pointer);
    settle({ a, e });
    bool const joined = splitOf(e) == splitOf(a) && !splitOf(e).isEmpty() && !tabs->tabById(e)->isPinned;
    tabs->unsplitTab(e);
    pump(300);
    bool const back = pinnedNow() == before && !tabs->tabById(a)->isPinned;
    report(QStringLiteral("a pinned tab held over a loose page: the word says it is unpinned, and out of the split it is back in its place"),
        says == QLatin1String("Split, unpins this tab") && inside && joined && back, QStringLiteral("\"%1\", inside the window %2, joined %3, pinned %4 then %5").arg(says).arg(inside).arg(joined).arg(before, pinnedNow()));

    QString const folder = tabs->createGroup(QStringLiteral("Folder"));
    tabs->setTabGroup(c, folder);
    tabs->setTabGroup(e, folder);
    tabs->setGroupPinned(folder, true);
    tabs->activateTab(a);
    pump(600);
    bool const filed = row(e) != nullptr;
    hold(e, onPage(a, 0.95, 0.5));
    QString const fromFolder = dragLabel();
    bool const fits = whole();
    release(pointer);
    settle({ a, e });
    tabs->closeTab(tabs->createTab(QString(), false)); // a change elsewhere takes nothing back
    bool const beside = splitOf(e) == splitOf(a) && !splitOf(e).isEmpty() && tabs->tabById(e)->groupId.isEmpty();
    tabs->unsplitTab(a);
    pump(300);
    report(QStringLiteral("a tab out of a folder: the word says so, and when the other page leaves the split it is back in the folder"),
        filed && fits && fromFolder == QLatin1String("Split, unpins this tab and takes it out of its folder") && beside && tabs->tabById(e)->groupId == folder,
        QStringLiteral("\"%1\", joined %2, folder \"%3\"").arg(fromFolder).arg(beside).arg(tabs->tabById(e)->groupId));
    for (int id : { c, e, d }) {
        tabs->setTabGroup(id, QString());
        tabs->setTabPinned(id, false);
    }
    pump(300);
}

// Not a check of every run: 45 seconds of random moves, drops and sleep in the window. Every page keeps its own
// token, so a reload shows. RAVEL_SPLIT_VIEW_ONLY=live, RAVEL_SPLIT_VIEW_SEED=<n>.
void SplitViewVerify::randomMoves(QVector<int> const& ours)
{
    auto same = [](QRectF const& p, QRectF const& q) {
        return std::abs(p.x() - q.x()) < 1.5 && std::abs(p.y() - q.y()) < 1.5 && std::abs(p.width() - q.width()) < 1.5 && std::abs(p.height() - q.height()) < 1.5;
    };
    auto rect = [](QRectF const& r) { return QStringLiteral("%1x%2 at %3,%4").arg(r.width()).arg(r.height()).arg(r.x()).arg(r.y()); };
    // Random moves in the real window. Every page keeps its own token, so a reload shows.
    QVector<int> mine;
    QStringList tokens;
    auto tokenOf = [&](int id) {
        auto const* t = tabs->tabById(id);
        return t ? t->title.section(QLatin1Char('#'), 1, 1) : QStringLiteral("gone");
    };
    for (int i = 0; i < 7; ++i) {
        QString const html = QStringLiteral("<title>R%1</title><style>html{background:hsl(%2 50% 40%)}</style><script>document.title='R%1 #'+Math.floor(Math.random()*1e9)</script>").arg(i).arg(i * 50);
        mine << tabs->createTab(pageFile(QStringLiteral("R%1").arg(i), html), true);
        waitFor([&]() { return tokenOf(mine.last()).size() > 2; }, 8000);
    }
    for (int id : mine)
        tokens << tokenOf(id);
    for (int id : ours)
        tabs->closeTab(id);
    pump(300);
    int const others = int(tabs->tabs().size() - mine.size());
    QString const home = tabs->activeWorkspaceId();
    QString const away2 = tabs->createWorkspace(QStringLiteral("Second"));
    tabs->switchWorkspace(home);
    QString const folder = tabs->createGroup(QStringLiteral("F"));
    quint32 seed = qEnvironmentVariableIntValue("RAVEL_SPLIT_VIEW_SEED") + 7;
    auto rnd = [&](int n) { seed = seed * 1664525u + 1013904223u; return int((seed >> 8) % quint32(n)); };
    QStringList bad;
    QStringList log;
    int drops = 0;
    QElapsedTimer all;
    all.start();
    int step = 0;
    for (; all.elapsed() < 45000 && bad.isEmpty(); ++step) {
        int const p = mine.at(rnd(mine.size())), q = mine.at(rnd(mine.size()));
        static char const* const sides[] = { "left", "right", "top", "bottom" };
        char const* const side = sides[rnd(4)];
        QString did;
        switch (rnd(13)) {
        case 0: tabs->activateTab(p); did = QStringLiteral("activate %1").arg(p); break;
        case 1: tabs->unsplitTab(p); did = QStringLiteral("out %1").arg(p); break;
        case 2: tabs->setTabPinned(p, !tabs->tabById(p)->isPinned); did = QStringLiteral("pin %1").arg(p); break;
        case 3: tabs->setTabGroup(p, rnd(2) ? folder : QString()); did = QStringLiteral("folder %1").arg(p); break;
        case 4: tabs->stackTabs(p, q); did = QStringLiteral("stack %1 %2").arg(p).arg(q); break;
        case 5: tabs->tradeSplitPanes(p, q); did = QStringLiteral("trade %1 %2").arg(p).arg(q); break;
        case 6: tabs->moveSplitPane(p, QStringLiteral("down")); did = QStringLiteral("down %1").arg(p); break;
        case 7:
            if (!splitOf(p).isEmpty()) {
                QString const sp = splitOf(p);
                QString const s0 = shape(p);
                tabs->moveSplitGroupToWorkspace(sp, away2);
                pump(60);
                tabs->moveSplitGroupToWorkspace(sp, home);
                if (shape(p) != s0)
                    bad << QStringLiteral("the shape changed in another Space: %1 -> %2").arg(s0, shape(p));
            }
            did = QStringLiteral("space and back %1").arg(p);
            break;
        default: {
            // The real drop, on a page that is on screen.
            tabs->activateTab(q);
            pump(120);
            if (p == q || !row(p) || !onScreen(q))
                break;
            QVariantMap const preview = tabs->dropPreview(q, p, QLatin1String(side));
            QPointF const spot = side == sides[0] ? onPage(q, 0.06, 0.5) : side == sides[1] ? onPage(q, 0.94, 0.5) : side == sides[2] ? onPage(q, 0.5, 0.06) : onPage(q, 0.5, 0.94);
            QPointF const from = !splitOf(p).isEmpty() ? atHalf(p) : atRow(p);
            if (from.x() < 0 || !tabs->tabById(p)->stackId.isEmpty())
                break;
            int const front = tabs->activeTabId();
            moveTo(from);
            press(from);
            glide(from + QPointF(30, 45), 4, 8, true);
            glide(spot, 8, 8, true);
            pump(160);
            QRectF const shown = glassRect();
            QString const label = dragLabel();
            bool const trades = label.isEmpty() && canvas->property("tabDropState").toString() == QLatin1String("trade");
            if (tabs->activeTabId() != front)
                bad << QStringLiteral("the front changed in the drag");
            QString const s0 = shape(p);
            release(spot);
            pump(200);
            did = QStringLiteral("drop %1 on %2 %3 \"%4\" [%5]").arg(p).arg(q).arg(QLatin1String(side), label, preview.value(QStringLiteral("reason")).toString());
            if (trades || label.startsWith(QLatin1String("Split"))) {
                ++drops;
                waitFor([&]() { return onScreen(p) && same(pageRect(p), shown); }, 1500);
                if (!same(pageRect(p), shown))
                    bad << QStringLiteral("landed %1, glass %2").arg(rect(pageRect(p)), rect(shown));
            } else if (shape(p) != s0) {
                bad << QStringLiteral("nothing was shown, but the split changed %1 -> %2").arg(s0, shape(p));
            }
        }
        }
        log << did;
        pump(40);
        for (int i = 0; i < mine.size(); ++i) {
            auto const* t = tabs->tabById(mine.at(i));
            if (!t) {
                bad << QStringLiteral("tab %1 is gone").arg(mine.at(i));
                continue;
            }
            if (tokenOf(mine.at(i)) != tokens.at(i))
                bad << QStringLiteral("tab %1 was loaded again").arg(mine.at(i));
        }
        if (tabs->tabs().size() != mine.size() + others)
            bad << QStringLiteral("%1 tabs").arg(tabs->tabs().size());
        if (int const f = tabs->activeTabId(); f >= 0 && !splitOf(f).isEmpty()) {
            waitFor([&]() { return badFit(order(f)).isEmpty(); }, 1500);
            if (QString const fit = badFit(order(f)); !fit.isEmpty())
                bad << fit + QLatin1Char(' ') + shape(f);
        }
    }
    report(QStringLiteral("random moves in the window: nothing lost, reloaded or misplaced"), bad.isEmpty() && drops > 5,
        QStringLiteral("%1 steps, %2 drops; %3; last: %4").arg(step).arg(drops).arg(bad.join(QStringLiteral("; ")), QStringList(log.mid(std::max(0, int(log.size()) - 6))).join(QStringLiteral(" > "))));
}

// Not a check: what four awake pages cost, and how a resize runs, with two and with four pages.
// RAVEL_SPLIT_VIEW_ONLY=measure.
void SplitViewVerify::measure()
{
    QString text;
    for (int i = 0; i < 300; ++i)
        text += QStringLiteral("<div class=card><b>Item %1</b><p>Some words that wrap differently at every width, so a new size means a new layout.</p></div>").arg(i);
    QString const html = QStringLiteral("<title>%1</title><style>body{margin:16px;font:15px sans-serif;background:%2;color:#fff}"
                                        "main{display:grid;grid-template-columns:repeat(auto-fill,minmax(180px,1fr));gap:12px}"
                                        ".card{padding:12px;border-radius:10px;background:linear-gradient(#fff3,#0002)}</style><main>%3</main>"
                                        "<script>let r=0;const t=()=>{document.title='%1 r'+r+' w'+innerWidth+' h'+innerHeight};addEventListener('resize',()=>{++r;t()});t()</script>");
    QVector<int> ids;
    for (char const* color : { "#27408b", "#8b2740", "#2f6b3a", "#6b5a2f" })
        ids << tabs->createTab(pageFile(QStringLiteral("Measured %1").arg(ids.size()), html.arg(QStringLiteral("Measured %1").arg(ids.size()), QLatin1String(color), text)), false);
    auto kb = [](qint64 pid) {
        QFile f(QStringLiteral("/proc/%1/smaps_rollup").arg(pid));
        if (!f.open(QIODevice::ReadOnly))
            return 0;
        auto const hit = QRegularExpression(QStringLiteral("\nPss:\\s+(\\d+)")).match(QString::fromLatin1(f.readAll()));
        return hit.captured(1).toInt();
    };
    for (int count : { 2, 4 }) {
        QVector<int> const now = ids.mid(0, count);
        layOut(now);
        pump(3000);
        int pages = 0;
        for (int id : now)
            pages += kb(view(id)->webContentPid());
        std::cout << "split-measure: " << count << " pages awake: " << pages / 1024 << " MB in the page processes, " << kb(QCoreApplication::applicationPid()) / 1024
                  << " MB in the window\n";

        // The gap between the columns, back and forth, one move every 8 ms.
        QVector<double> frames;
        QElapsedTimer last;
        auto const conn = QObject::connect(win, &QQuickWindow::frameSwapped, win, [&]() {
            if (last.isValid())
                frames << last.nsecsElapsed() / 1e6;
            last.start();
        });
        int resizes = 0;
        for (int id : now)
            resizes -= counted(id, QLatin1Char('r'));
        QVector<double> work;
        QPointF const from(pageRect(now.at(0)).right() + 3, pageRect(now.at(0)).top() + 60);
        moveTo(from);
        pump(100);
        press(from);
        QElapsedTimer all;
        all.start();
        last.invalidate();
        int moves = 0;
        while (all.elapsed() < 4000) {
            QElapsedTimer one;
            one.start();
            moveTo(from + QPointF(std::sin(all.elapsed() / 500.0) * 180, 0), true);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 8);
            work << one.nsecsElapsed() / 1e6;
            ++moves;
            if (one.elapsed() < 8)
                QThread::msleep(8 - one.elapsed());
        }
        QElapsedTimer settled;
        settled.start();
        release(pointer);
        waitFor([&]() { return std::all_of(now.begin(), now.end(), [&](int id) { return counted(id, QLatin1Char('w')) == qRound(view(id)->width()); }); }, 5000);
        qint64 const wait = settled.elapsed();
        QObject::disconnect(conn);
        for (int id : now)
            resizes += counted(id, QLatin1Char('r'));
        auto part = [](QVector<double> v, double p) {
            std::sort(v.begin(), v.end());
            return v.isEmpty() ? -1.0 : v.at(std::min(int(v.size()) - 1, int(v.size() * p)));
        };
        std::cout << "split-measure: " << count << " pages, 4 s of resizing: " << moves << " moves, " << frames.size() << " frames drawn, ms between frames median " << part(frames, 0.5)
                  << " p95 " << part(frames, 0.95) << " longest " << part(frames, 1.0) << "; work per move median " << part(work, 0.5) << " p95 " << part(work, 0.95)
                  << "; each page was laid out again " << resizes / count << " times; all pages at their last size " << wait << " ms after letting go\n"
                  << std::flush;
    }
    for (int id : ids)
        tabs->closeTab(id);
    pump(300);
}

void SplitViewVerify::run()
{
    auto* root = ctx.engine->rootObjects().isEmpty() ? nullptr : ctx.engine->rootObjects().constFirst();
    win = qobject_cast<QQuickWindow*>(root);
    tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    canvas = win && chromeHost() ? chromeHost()->property("webCanvas").value<QQuickItem*>() : nullptr;
    if (!win || !tabs || !sidebar() || !list() || !card() || !canvas || !handles()) {
        report(QStringLiteral("shell parts"), false, QStringLiteral("missing"));
        return;
    }
    ctx.config->loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n[lifecycle]\nfreeze_after = \"never\"\n"));
    tabs->setSessionPathForTesting(ctx.verifySandboxSessionPath);
    tabs->setAutoSaveEnabled(false);
    win->resize(1280, 900);
    waitForEnginePlatformFeatures();
    win->requestActivate();

    // Closing a split for good takes its two pages, so some checks bring their own.
    int const a = makeTab(QStringLiteral("Red"), QColor(0xb0, 0x40, 0x40));
    int const b = makeTab(QStringLiteral("Green"), QColor(0x40, 0x90, 0x50));
    int const c = makeTab(QStringLiteral("Amber"), QColor(0xb0, 0x80, 0x30));
    int const x = makeTab(QStringLiteral("Violet"), QColor(0x70, 0x50, 0xa0));
    int const y = makeTab(QStringLiteral("Teal"), QColor(0x30, 0x80, 0x80));
    int const u = makeTab(QStringLiteral("Slate"), QColor(0x50, 0x60, 0x70));
    int const v = makeTab(QStringLiteral("Olive"), QColor(0x70, 0x70, 0x30));
    int const below = makeTab(QStringLiteral("Below"), QColor(0x60, 0x60, 0x60));
    int const stay = makeTab(QStringLiteral("Stone"), QColor(0x80, 0x78, 0x70));
    QVector<int> const ours { a, b, c, x, y, u, v, below, stay };
    for (TabEntry const& t : QVector<TabEntry>(tabs->tabs())) {
        if (!ours.contains(t.id))
            tabs->closeTab(t.id);
    }
    pump(500); // the new rows finish fading in before they are moved
    // The row right under the split of a and b.
    tabs->reorderTabRelative(below, b, true);
    splitTwo(a, b);
    bool const drawn = onScreen(a) && onScreen(b) && half(a) && half(b) && row(below) && handle(a) && handle(b);
    QString const early = hiddenRows();
    report(QStringLiteral("fixture"), drawn && early.isEmpty(), early);
    if (!drawn)
        return;

    // RAVEL_SPLIT_VIEW_ONLY=handle,keys runs only those parts, so they can run side by side.
    QStringList const only = qEnvironmentVariable("RAVEL_SPLIT_VIEW_ONLY").split(QLatin1Char(','), Qt::SkipEmptyParts);
    auto wanted = [&](char const* part) { return only.isEmpty() || only.contains(QLatin1String(part)); };
    if (wanted("card"))
        theCard(a, b, below);
    if (wanted("line"))
        theLine(x, y);
    if (wanted("tiles"))
        theTiles(a, b, c);
    if (wanted("edges"))
        edgeCases(a, b);
    if (wanted("halves"))
        sidebarHalves(a, b, c);
    if (wanted("keys"))
        keysAndMenu(a, b, c);
    if (wanted("handle"))
        theHandle(u, v, c);
    if (wanted("shapes"))
        theShapes(a, b, c, below);
    if (wanted("drops"))
        theDrops(a, b, c, below, stay);
    if (wanted("moving"))
        movingPages(a, b, c, below);
    if (wanted("gaps"))
        theGaps(a, b, c, below);
    if (wanted("arrows"))
        arrowsAndKeys(a, b, c, below);
    if (wanted("map"))
        sidebarMap(a, b, c, below);
    if (wanted("names"))
        theNames();
    if (wanted("small"))
        smallWindow(a, b, c, below, stay);
    if (wanted("questions"))
        theQuestions(a, b, c);
    if (wanted("leaving"))
        leavingPages(a, b, c, below, stay);
    if (wanted("held"))
        heldTab(a, b, c, below, stay);
    if (only.contains(QLatin1String("measure")))
        measure();
    if (only.contains(QLatin1String("live"))) {
        randomMoves(ours);
        return;
    }
    if (wanted("unsaved"))
        unsavedText();
    if (wanted("sandboxed"))
        sandboxed();

    away();
    QString const hidden = hiddenRows();
    report(QStringLiteral("every tab's row is drawn at the end"), hidden.isEmpty(), hidden);
}

} // namespace

// RAV-264, RAV-309 (`--verify-split-view`): Split View with a real pointer: hover cards, the drag handle, every
// shape, dropping tabs on a page, the gaps, the sidebar's map, small windows and what a page asks.
// Screenshots to $RAVEL_SPLIT_VIEW_SHOT_DIR.
bool runVerifySplitView(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        SplitViewVerify v(*ctxPtr);
        v.run();
        int const warnings = static_cast<int>(ctxPtr->qmlWarnings->size());
        if (v.failures > 0 || warnings > 0) {
            for (QQmlError const& w : *ctxPtr->qmlWarnings)
                std::cerr << "  " << w.toString().toStdString() << '\n';
            std::cerr << "ravel-shell: verify-split-view FAILED (" << v.failures << " of " << v.checks << " checks failed, warnings=" << warnings << ")\n";
            QCoreApplication::exit(1);
        } else {
            std::cout << "ravel-shell: verify-split-view OK (" << v.checks << " checks passed, warnings=0)\n" << std::flush;
            QCoreApplication::exit(0);
        }
    });
    return true;
}

} // namespace Ravel
