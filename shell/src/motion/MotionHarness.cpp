#include "motion/MotionHarness.h"

#include "config/RavelConfig.h"
#include "importer/ImportTypes.h"
#include "model/TabManager.h"
#include "motion/FixedStepAnimationDriver.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QEasingCurve>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPointer>
#include <QProcess>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>
#include <QVariantAnimation>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <iostream>
#include <numbers>
#include <optional>
#include <thread>

namespace Ravel::MotionHarness {

namespace {

constexpr double kFrameMs = 1000.0 / 120.0;
constexpr double kBudgetP95Ms = 2.0;
constexpr double kBudgetMaxMs = 4.0;
constexpr int kBudgetRuns = 5;
constexpr int kFixtureTabs = 200;
constexpr int kWindowW = 1280;
constexpr int kWindowH = 800;

// ---------------------------------------------------------------------------------------------
// Curves (the same math as docs/design/rav-53/lib/motion.js)

using Shape = std::function<double(double /*tMs*/)>;

double cubicBezier(double x1, double y1, double x2, double y2, double u)
{
    if (u <= 0.0)
        return 0.0;
    if (u >= 1.0)
        return 1.0;
    double const cx = 3 * x1, bx = 3 * (x2 - x1) - cx, ax = 1 - cx - bx;
    double const cy = 3 * y1, by = 3 * (y2 - y1) - cy, ay = 1 - cy - by;
    auto X = [&](double s) { return ((ax * s + bx) * s + cx) * s; };
    auto Y = [&](double s) { return ((ay * s + by) * s + cy) * s; };
    double lo = 0.0, hi = 1.0, s = u;
    for (int i = 0; i < 60; ++i) {
        s = 0.5 * (lo + hi);
        if (X(s) < u)
            lo = s;
        else
            hi = s;
    }
    return Y(0.5 * (lo + hi));
}

Shape bezierShape(QVariantList const& curve, double durationMs)
{
    double const x1 = curve.value(0).toDouble(), y1 = curve.value(1).toDouble();
    double const x2 = curve.value(2).toDouble(), y2 = curve.value(3).toDouble();
    return [=](double tMs) {
        if (durationMs <= 0.0)
            return tMs >= 0.0 ? 1.0 : 0.0;
        return cubicBezier(x1, y1, x2, y2, std::clamp(tMs / durationMs, 0.0, 1.0));
    };
}

// Analytic spring step response (0 -> 1); response in seconds, like SwiftUI's.
double springAt(double response, double zeta, double sec)
{
    if (sec <= 0.0)
        return 0.0;
    double const w0 = 2.0 * std::numbers::pi / response;
    if (zeta >= 1.0)
        return 1.0 - std::exp(-w0 * sec) * (1.0 + w0 * sec);
    double const k = zeta * w0;
    double const wd = w0 * std::sqrt(1.0 - zeta * zeta);
    return 1.0 - std::exp(-k * sec) * (std::cos(wd * sec) + (k / wd) * std::sin(wd * sec));
}

Shape springShape(double response, double zeta, double durationMs)
{
    return [=](double tMs) {
        if (tMs >= durationMs)
            return 1.0;
        return springAt(response, zeta, tMs / 1000.0);
    };
}

// A QEasingCurve exactly like QML's Easing.BezierSpline with the given control points.
QEasingCurve splineEasing(QVariantList const& pts)
{
    QEasingCurve c(QEasingCurve::BezierSpline);
    for (qsizetype i = 0; i + 5 < pts.size(); i += 6) {
        c.addCubicBezierSegment(QPointF(pts[i].toDouble(), pts[i + 1].toDouble()),
            QPointF(pts[i + 2].toDouble(), pts[i + 3].toDouble()),
            QPointF(pts[i + 4].toDouble(), pts[i + 5].toDouble()));
    }
    return c;
}

QVariant plain(QVariant v)
{
    if (v.metaType() == QMetaType::fromType<QJSValue>())
        return v.value<QJSValue>().toVariant();
    return v;
}

// ---------------------------------------------------------------------------------------------
// Context

struct Ctx {
    QQuickWindow* window { nullptr };
    QObject* root { nullptr };
    QQmlEngine* engine { nullptr };
    QObject* motion { nullptr };
    RavelConfig* config { nullptr };
    TabManager* tabs { nullptr };
    FixedStepAnimationDriver* driver { nullptr };
    int failures { 0 };
    // Rows and an Essential for the RAV-53 item 1 and 2 scenarios (made on first use).
    QList<int> rowTabs; // mockup 01's six Today tabs, t1..t6
    int essentialTab { -1 };
    int movedInTab { -1 }; // pill-glide-move: the tab that opens above the rows mid-glide
    int homeTab { -1 };    // the session's own active tab, from before the row fixture
    QPointF pressPt;       // row-press: where the held press went down (the release goes there too)
    // RAV-53 batch 2 (lists that move): mockup 05's folder, mockup 06's closing and new tabs,
    // mockup 08's travelling tab, item 14's far rows, and a second Space for the reuse checks.
    QString folderId;
    QList<int> folderTabs;  // c1..c5
    int travelTab { -1 };   // "GitHub · ravel pull requests": pinned, sent to Essentials, dragged
    int closingTab { -1 };  // tab-close: made in setup, closed by the step
    int newTab { -1 };      // tab-new: the tab the New Tab row opened
    QList<int> revealTabs;  // reveal-row: rows below the fold
    QString otherSpace;     // reuse checks: a second Space with its own rows
    QPointer<QQuickItem> capturedA; // a row captured at a step (it leaves the model, the watch keeps it)
    QPointer<QQuickItem> capturedB;
    QPointF dragPt;

    QQuickItem* sidebarList() const { return item(QStringLiteral("sidebarList")); }
    QQuickItem* rowFor(int tabId) const
    {
        QQuickItem* list = sidebarList();
        if (!list || tabId < 0)
            return nullptr;
        QVariant v;
        QMetaObject::invokeMethod(list, "rowItemForTab", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, tabId));
        return qobject_cast<QQuickItem*>(v.value<QObject*>());
    }
    QQuickItem* pill() const
    {
        QQuickItem* list = sidebarList();
        return list ? list->findChild<QQuickItem*>(QStringLiteral("sidebarActivePill")) : nullptr;
    }
    // Repeater delegates aren't QObject children of the grid, so walk the visual tree.
    QQuickItem* essentialTileFor(int tabId) const
    {
        QQuickItem* grid = item(QStringLiteral("essentialsGrid"));
        if (!grid || tabId < 0)
            return nullptr;
        QList<QQuickItem*> stack { grid };
        while (!stack.isEmpty()) {
            QQuickItem* it = stack.takeLast();
            if (it->objectName().startsWith(QStringLiteral("essentialTile_")) && it->property("tabId").toInt() == tabId)
                return it;
            stack.append(it->childItems());
        }
        return nullptr;
    }

    QObject* chromeHost() const
    {
        if (auto* loader = root->findChild<QObject*>(QStringLiteral("chromeHostLoader")))
            return loader->property("item").value<QObject*>();
        return nullptr;
    }
    QQuickItem* item(QString const& name) const { return root->findChild<QQuickItem*>(name); }
    QQuickItem* actionToast() const { return item(QStringLiteral("actionToastBanner")); }
    QQuickItem* toastCard() const
    {
        auto* toast = actionToast();
        return toast ? toast->findChild<QQuickItem*>(QStringLiteral("toastCard")) : nullptr;
    }
    QVariant motionValue(char const* name) const { return plain(motion->property(name)); }
    double motionNumber(char const* name) const { return motionValue(name).toDouble(); }
    QVariantList motionList(char const* name) const { return motionValue(name).toList(); }
    QVariantMap bounceSet() const { return motionValue("_bounce").toMap(); }
    // Calls a Motion.qml function through the JS engine, so it works whether the function is typed
    // (`function ms(baseDuration: real): int`) or untyped; invokeMethod needs the exact signature.
    QVariant callMotion(char const* fn, QVariant const& arg) const
    {
        QJSValue const self = engine->toScriptValue(motion);
        QJSValue const f = self.property(QString::fromLatin1(fn));
        if (!f.isCallable())
            return {};
        return f.callWithInstance(self, { engine->toScriptValue(arg) }).toVariant();
    }

    void report(QString const& name, bool ok, QString const& detail = QString())
    {
        if (ok) {
            std::cout << "PASS " << name.toStdString();
            if (!detail.isEmpty())
                std::cout << " (" << detail.toStdString() << ")";
            std::cout << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << "FAIL " << name.toStdString();
            if (!detail.isEmpty())
                std::cerr << " (" << detail.toStdString() << ")";
            std::cerr << "\n" << std::flush;
        }
    }
};

void pump()
{
    QCoreApplication::processEvents(QEventLoop::AllEvents);
}

// Rests the (offscreen, in-process) pointer on blank page area near the right edge. Offscreen it
// otherwise sits at (0, 0), inside the left-edge hover zone, and the hover sidebar would open by
// itself after a collapse; the middle of the page would hover the start page's links.
void parkPointer(QQuickWindow* window)
{
    QPointF const c(window->width() - 40.0, window->height() / 2.0);
    QMouseEvent move(QEvent::MouseMove, c, window->mapToGlobal(c), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &move);
}

// One frame: tick the animation clock, run queued work, and render (Animators only advance
// when the scene graph syncs, so checks that wait for them must render).
void renderFrame(QQuickWindow* window, FixedStepAnimationDriver* driver)
{
    driver->step();
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    (void)window->grabWindow();
}

void invoke(QObject* obj, char const* fn)
{
    if (obj)
        QMetaObject::invokeMethod(obj, fn);
}

void invoke(QObject* obj, char const* fn, QVariant const& a)
{
    if (obj)
        QMetaObject::invokeMethod(obj, fn, Q_ARG(QVariant, a));
}

void invoke(QObject* obj, char const* fn, QVariant const& a, QVariant const& b)
{
    if (obj)
        QMetaObject::invokeMethod(obj, fn, Q_ARG(QVariant, a), Q_ARG(QVariant, b));
}

// Pointer input for the row and tile scenarios: in-process QMouseEvents sent to the shell's own
// window (no OS-level synthetic input), exactly what a real click delivers to the MouseAreas.
void sendMouse(QQuickWindow* window, QEvent::Type type, QPointF scenePt, Qt::MouseButton button,
    Qt::MouseButtons buttons, Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    QMouseEvent ev(type, scenePt, window->mapToGlobal(scenePt), button, buttons, mods);
    QCoreApplication::sendEvent(window, &ev);
}

QQuickItem* findInTree(QQuickItem* root, QString const& name);

QPointF centerOf(QQuickItem* it)
{
    return it ? it->mapToScene(QPointF(it->width() / 2.0, it->height() / 2.0)) : QPointF(-1, -1);
}

QString dataUrl(QString const& title)
{
    return QStringLiteral("data:text/html;charset=utf-8,") + QString::fromUtf8(QUrl::toPercentEncoding(
        QStringLiteral("<title>%1</title><body style='background:#1a1b26;color:#c0caf5;font-family:sans-serif'><h1>%1</h1></body>").arg(title)));
}

// Animations only move when the driver steps; lets list moves and fades finish.
void settleFrames(Ctx& ctx, int frames)
{
    for (int i = 0; i < frames; ++i) {
        pump();
        ctx.driver->step();
    }
    pump();
}

// Mockup 01's six Today tabs (t1 active) and one Essential, made once, then scrolled into view.
void ensureRowFixture(Ctx& ctx)
{
    if (ctx.rowTabs.isEmpty()) {
        ctx.homeTab = ctx.tabs->activeTabId();
        for (QString const& title : { QStringLiteral("Composed for Linux"), QStringLiteral("Ravel Documentation"),
                 QStringLiteral("Ladybird Release Notes"), QStringLiteral("Wayland Protocols"),
                 QStringLiteral("Linux cgroup v2"), QStringLiteral("NixOS Manual \u00B7 Flakes") })
            ctx.rowTabs << ctx.tabs->createTab(dataUrl(title), false, -1, true);
        ctx.essentialTab = ctx.tabs->createTab(dataUrl(QStringLiteral("Mail")), false, -1, true);
        ctx.tabs->setTabEssential(ctx.essentialTab, true);
        ctx.tabs->activateTab(ctx.rowTabs.first());
        settleFrames(ctx, 40);
        // Let the pages load (real time; the animation clock stays put) so the rows show their
        // titles, not "data", in every scenario and clip. At most 15 s.
        QStringList const want { QStringLiteral("Composed for Linux"), QStringLiteral("Ravel Documentation"),
            QStringLiteral("Ladybird Release Notes"), QStringLiteral("Wayland Protocols"), QStringLiteral("Linux cgroup v2"),
            QStringLiteral("NixOS Manual \u00B7 Flakes") };
        auto titleOf = [&ctx](int id) {
            for (TabEntry const& e : ctx.tabs->tabs())
                if (e.id == id)
                    return e.title;
            return QString();
        };
        QElapsedTimer loading;
        loading.start();
        while (loading.elapsed() < 15000) {
            bool done = titleOf(ctx.essentialTab) == QStringLiteral("Mail");
            for (int i = 0; i < ctx.rowTabs.size(); ++i)
                done = done && titleOf(ctx.rowTabs[i]) == want.value(i);
            QString const home = ctx.homeTab >= 0 ? titleOf(ctx.homeTab) : QStringLiteral("-");
            done = done && !home.isEmpty() && home != QStringLiteral("New Tab");
            if (done)
                break;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        settleFrames(ctx, 40);
    }
    // Keep the rows on screen (the 200-tab fixture comes after them, and nothing scrolls, but be sure).
    QQuickItem* list = ctx.sidebarList();
    QQuickItem* view = list ? list->findChild<QQuickItem*>(QStringLiteral("tabList")) : nullptr;
    QObject* model = list ? list->findChild<QObject*>(QStringLiteral("sidebarListModel")) : nullptr;
    if (view && model) {
        int first = -1;
        for (int id : ctx.rowTabs) {
            int idx = -1;
            QMetaObject::invokeMethod(model, "rowIndexForTab", Q_RETURN_ARG(int, idx), Q_ARG(int, id));
            if (idx >= 0 && (first < 0 || idx < first))
                first = idx;
        }
        if (first >= 0 && (!ctx.rowFor(ctx.rowTabs.first()) || !ctx.rowFor(ctx.rowTabs.last())))
            QMetaObject::invokeMethod(view, "positionViewAtIndex", Q_ARG(int, std::max(0, first - 1)), Q_ARG(int, 0));
        QMetaObject::invokeMethod(view, "forceLayout");
    }
    pump();
}

// Steps the clock until the pill and the active row have stood still for 24 frames (200 ms), at
// most 3 s: whatever an earlier scenario left moving (a row displaced, the pill still gliding)
// must not leak into the next timeline.
void settleRowsStill(Ctx& ctx)
{
    auto snapshot = [&ctx]() {
        QQuickItem* p = ctx.pill();
        QQuickItem* r = ctx.rowFor(ctx.tabs->activeTabId());
        return QList<double> { p ? p->y() : -1.0, p ? p->opacity() : -1.0, p ? p->scale() : -1.0,
            r ? r->y() + r->property("shiftY").toDouble() : -1.0 };
    };
    QList<double> last = snapshot();
    int still = 0;
    for (int i = 0; i < 360 && still < 24; ++i) {
        pump();
        ctx.driver->step();
        pump();
        QList<double> const now = snapshot();
        bool same = true;
        for (int k = 0; k < now.size(); ++k)
            same = same && std::abs(now[k] - last[k]) < 1e-6;
        still = same ? still + 1 : 0;
        last = now;
    }
}

// ---------------------------------------------------------------------------------------------
// Scenarios

struct Watch {
    QString key;
    std::function<double()> read;
};

struct Step {
    double atMs { 0 };
    QString label;
    std::function<void()> act;
};

// One animated segment of a scenario to check against its token curve.
struct CurveSpec {
    QString key;           // watched value
    QString trigger;       // step label that starts it
    double durationMs { 0 };
    Shape shape;
    std::function<std::optional<double>()> from; // value at t = 0 when it isn't the previous sample
    double pxPerUnit { 1.0 };                    // converts the value's travel to pixels (scale)
    std::function<std::optional<double>()> to;   // value the curve heads for when it isn't the last sample
    QString fromAfterKey;                        // start from this watch's value right after the trigger
    QString unitName;                            // what pxPerUnit converts to, when it isn't px
    double delayMs { 0 };                        // the curve starts this long after the trigger (stagger, fold delay)
};

struct Scenario {
    QString name;
    double lengthMs { 0 };
    std::function<void()> setup;
    std::function<void()> teardown;
    QList<Step> steps;
    QList<Watch> watches;
    std::function<QList<CurveSpec>()> curves; // read when the run starts (tokens are live)
    // Read the watches after the frame is rendered, not before: list transitions start in the
    // frame's layout (polish), so only then do the rows hold what that frame shows.
    bool readAfterRender { false };
    // How much later than the usual +-12 ms a curve may start. ListView transitions start in the
    // layout of the frame after the model changes and tick from the frame after that, and the
    // reveal scroll waits one more event-loop pass, so list curves may start up to 3 frames late.
    double startSlackMs { 0 };
};

struct Sample {
    int frame { 0 };
    double clockMs { 0 };
    double guiMs { 0 };
    bool syncSeen { false };
    QStringList triggers;
    QString lastTrigger;      // the step that fired most recently (for reporting slow frames)
    double sinceTriggerMs { 0 };
    bool animating { false }; // a step fired or a watched value moved this frame
    QVector<double> values;
};

struct RunResult {
    QVector<Sample> samples;
    QHash<QString, double> triggerClock; // label -> clock when it fired (between ticks)
    QHash<QString, int> triggerIndex;    // label -> index of the first sample after it fired
    QHash<QString, QVector<double>> valuesBefore; // label -> watched values just before it fired
    QHash<QString, QVector<double>> valuesAfter;  // label -> watched values once it fired (before the next tick)
};

// ---------------------------------------------------------------------------------------------
// RAV-53 batch 2: lists that move (items 5, 6, 8, 12, 14)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

QQuickItem* listViewOf(Ctx& ctx)
{
    QQuickItem* list = ctx.sidebarList();
    return list ? list->findChild<QQuickItem*>(QStringLiteral("tabList")) : nullptr;
}

QObject* travelGhostOf(Ctx& ctx)
{
    return ctx.root->findChild<QObject*>(QStringLiteral("travelGhost"));
}

QQuickItem* travelBodyOf(Ctx& ctx)
{
    QObject* g = travelGhostOf(ctx);
    return g ? g->findChild<QQuickItem*>(QStringLiteral("travelGhostBody")) : nullptr;
}

// The "+ New Tab" row the user sees: inline under the list, or the sticky one when the list overflows.
QQuickItem* newTabRowOf(Ctx& ctx)
{
    QQuickItem* list = ctx.sidebarList();
    QQuickItem* inlineRow = findInTree(list, QStringLiteral("newTabRowInline"));
    if (inlineRow && inlineRow->isVisible() && inlineRow->parentItem() && inlineRow->parentItem()->height() > 0)
        return inlineRow;
    QQuickItem* sticky = findInTree(list, QStringLiteral("newTabRowSticky"));
    return (sticky && sticky->isVisible()) ? sticky : nullptr;
}

// A row the list put back in its pool (reuseItems) is no longer on screen: its values read NaN.
double listProp(QQuickItem* it, char const* prop)
{
    return (it && !it->property("pooled").toBool()) ? it->property(prop).toDouble() : kNaN;
}

// y of an item in the sidebar list's coordinates (transforms included: displacement, list shifts).
double yInList(Ctx& ctx, QQuickItem* it)
{
    QQuickItem* list = ctx.sidebarList();
    return (it && list) ? it->mapToItem(list, QPointF(0, 0)).y() : kNaN;
}

QString titleOf(Ctx& ctx, int id)
{
    QVector<TabEntry> const all = ctx.tabs->tabs();
    for (TabEntry const& e : all)
        if (e.id == id)
            return e.title;
    return QString();
}

// Real time (the animation clock stays put) until the tabs show their page titles, at most maxMs.
void waitForTitles(Ctx& ctx, QList<std::pair<int, QString>> const& want, int maxMs)
{
    QElapsedTimer loading;
    loading.start();
    while (loading.elapsed() < maxMs) {
        bool done = true;
        for (auto const& w : want)
            done = done && titleOf(ctx, w.first) == w.second;
        if (done)
            break;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

int tabIndexOf(Ctx& ctx, int id)
{
    QVector<TabEntry> const all = ctx.tabs->tabs();
    for (int i = 0; i < all.size(); ++i)
        if (all.at(i).id == id)
            return i;
    return -1;
}

bool tabExists(Ctx& ctx, int id)
{
    return id >= 0 && tabIndexOf(ctx, id) >= 0;
}

// Mockup 05's pinned folder "Linux Stack" (five children, collapsed) and mockup 08's travelling
// tab at the end of Today, made once on top of the row fixture.
void ensureListFixture(Ctx& ctx)
{
    ensureRowFixture(ctx);
    if (ctx.folderId.isEmpty()) {
        ctx.folderId = ctx.tabs->createGroup(QStringLiteral("Linux Stack"), true, QColor(), QString());
        QStringList const kids { QStringLiteral("Hyprland Wiki"), QStringLiteral("freedesktop.org Specifications"),
            QStringLiteral("Qt Quick ListView"), QStringLiteral("Rust Book · Ownership"), QStringLiteral("Kernel Newbies") };
        QList<std::pair<int, QString>> want;
        for (QString const& k : kids) {
            int const id = ctx.tabs->createTabInGroup(ctx.folderId, dataUrl(k), false);
            ctx.folderTabs << id;
            want << std::make_pair(id, k);
        }
        ctx.travelTab = ctx.tabs->createTab(dataUrl(QStringLiteral("GitHub · ravel pull requests")), false, -1, true);
        want << std::make_pair(ctx.travelTab, QStringLiteral("GitHub · ravel pull requests"));
        ctx.tabs->setGroupExpanded(ctx.folderId, false);
        settleFrames(ctx, 40);
        waitForTitles(ctx, want, 15000);
        settleFrames(ctx, 40);
    }
    ensureRowFixture(ctx);
}

// Puts the list fixture back where every batch 2 scenario starts: folder closed, the travelling
// tab last in Today (not pinned, not an Essential), no closing/new tab left, t1 active, list at the top.
void resetListFixture(Ctx& ctx)
{
    TabManager* tabs = ctx.tabs;
    if (ctx.newTab >= 0 && tabExists(ctx, ctx.newTab))
        tabs->closeTab(ctx.newTab);
    ctx.newTab = -1;
    if (ctx.closingTab >= 0 && tabExists(ctx, ctx.closingTab))
        tabs->closeTab(ctx.closingTab);
    ctx.closingTab = -1;
    tabs->setGroupExpanded(ctx.folderId, false);
    QVector<TabEntry> const all = tabs->tabs(); // a copy: the calls below change the list
    for (TabEntry const& e : all) {
        if (e.id != ctx.travelTab)
            continue;
        if (e.isEssential)
            tabs->setTabEssential(ctx.travelTab, false);
        if (e.isPinned)
            tabs->setTabPinned(ctx.travelTab, false);
    }
    if (!ctx.rowTabs.isEmpty() && tabIndexOf(ctx, ctx.travelTab) != tabIndexOf(ctx, ctx.rowTabs.last()) + 1)
        tabs->reorderTabRelative(ctx.travelTab, ctx.rowTabs.last(), true);
    tabs->activateTab(ctx.rowTabs.first());
    if (QQuickItem* view = listViewOf(ctx))
        QMetaObject::invokeMethod(view, "positionViewAtBeginning");
    parkPointer(ctx.window);
    // The fixture's own garbage (tabs and rows it just closed, a Space switched away from) is
    // collected now, outside the measured run, not by a collection that lands in one of its frames.
    if (QQmlEngine* engine = qmlEngine(ctx.root))
        engine->collectGarbage();
    settleFrames(ctx, 60);
    ensureRowFixture(ctx);
    settleRowsStill(ctx);
}

bool isListScenario(QString const& name)
{
    static QStringList const names { QStringLiteral("folder-open"), QStringLiteral("folder-close"), QStringLiteral("tab-new"),
        QStringLiteral("tab-close"), QStringLiteral("pin"), QStringLiteral("to-essentials"), QStringLiteral("drag-drop"),
        QStringLiteral("reveal-row") };
    return names.contains(name);
}

CurveSpec curveOf(QString const& key, QString const& trigger, double durationMs, Shape shape)
{
    CurveSpec c;
    c.key = key;
    c.trigger = trigger;
    c.durationMs = durationMs;
    c.shape = std::move(shape);
    return c;
}

CurveSpec unitCurve(QString const& key, QString const& trigger, double durationMs, Shape shape, double from, double to,
    double unitsPerValue = 100.0)
{
    CurveSpec c = curveOf(key, trigger, durationMs, std::move(shape));
    c.from = [from]() -> std::optional<double> { return from; };
    c.to = [to]() -> std::optional<double> { return to; };
    c.pxPerUnit = unitsPerValue; // opacity, progress: in % of the travel (2 % limit)
    c.unitName = QStringLiteral("% of travel");
    return c;
}

Shape linearShape(double durationMs)
{
    return [durationMs](double tMs) { return durationMs <= 0.0 ? 1.0 : std::clamp(tMs / durationMs, 0.0, 1.0); };
}

// Mockups 05, 06 and 08 and items 12 and 14, on the real list (docs/design/rav-53-motion-audit.md
// "Batch 2"). Every scenario starts from resetListFixture: folder closed, t1 active, list at the top.
void buildListScenario(Ctx& ctx, Scenario& s)
{
    ensureListFixture(ctx);
    TabManager* tabs = ctx.tabs;
    QQuickWindow* window = ctx.window;
    QList<int> const t = ctx.rowTabs;
    QString const gid = ctx.folderId;
    QList<int> const kids = ctx.folderTabs;
    QString const name = s.name;

    auto rowWatch = [&ctx](int tabId, char const* prop) {
        return [&ctx, tabId, prop]() { return listProp(ctx.rowFor(tabId), prop); };
    };
    auto rowY = [&ctx](int tabId) {
        return [&ctx, tabId]() { return yInList(ctx, ctx.rowFor(tabId)); };
    };
    auto emil = [&ctx](double d) { return bezierShape(ctx.motionList("emilEaseOut"), d); };
    auto snappy = [&ctx](double d) { return bezierShape(ctx.motionList("snappyCurve"), d); };

    s.setup = [&ctx]() { resetListFixture(ctx); };
    s.teardown = [&ctx]() { resetListFixture(ctx); };
    s.readAfterRender = true;
    s.startSlackMs = 3 * kFrameMs;

    if (name == QStringLiteral("folder-open") || name == QStringLiteral("folder-close")) {
        bool const open = name == QStringLiteral("folder-open");
        // Mockup 05: OPEN_T 600, SHUT_T 2200 (each scenario plays one of them).
        s.lengthMs = 1300;
        if (!open) {
            s.setup = [&ctx, tabs, gid]() {
                resetListFixture(ctx);
                tabs->setGroupExpanded(gid, true);
                settleFrames(ctx, 60);
                settleRowsStill(ctx);
            };
        }
        s.steps = { { 600, open ? QStringLiteral("open") : QStringLiteral("close"), [&ctx, tabs, gid, kids, open]() {
                         // Closing: keep the children's rows, they leave the model now.
                         ctx.capturedA = open ? nullptr : ctx.rowFor(kids.first());
                         ctx.capturedB = open ? nullptr : ctx.rowFor(kids.last());
                         tabs->setGroupExpanded(gid, open);
                     } } };
        auto kidWatch = [&ctx, kids, open](int i, char const* prop) {
            return [&ctx, kids, open, i, prop]() {
                QQuickItem* it = open ? ctx.rowFor(kids.value(i)) : (i == 0 ? ctx.capturedA.data() : ctx.capturedB.data());
                return listProp(it, prop);
            };
        };
        s.watches = {
            { QStringLiteral("c1Fade"), kidWatch(0, "listFade") },
            { QStringLiteral("c1ShiftY"), kidWatch(0, "listShiftY") },
            { QStringLiteral("t1Y"), rowY(t.first()) },
        };
        if (open) {
            s.watches.append({ QStringLiteral("c3Fade"), rowWatch(kids.value(2), "listFade") });
            s.watches.append({ QStringLiteral("c5Fade"), rowWatch(kids.value(4), "listFade") });
        } else {
            s.watches.append({ QStringLiteral("c5Fade"), kidWatch(4, "listFade") });
        }
        s.curves = [&ctx, open, emil, snappy]() {
            QList<CurveSpec> out;
            if (open) {
                double const in = ctx.motionNumber("folderChildIn");
                double const step = ctx.motionNumber("staggerStep");
                double const maxD = ctx.motionNumber("staggerMax");
                out << unitCurve(QStringLiteral("c1Fade"), QStringLiteral("open"), in, emil(in), 0.0, 1.0);
                CurveSpec c3 = unitCurve(QStringLiteral("c3Fade"), QStringLiteral("open"), in, emil(in), 0.0, 1.0);
                c3.delayMs = std::min(2 * step, maxD);
                CurveSpec c5 = unitCurve(QStringLiteral("c5Fade"), QStringLiteral("open"), in, emil(in), 0.0, 1.0);
                c5.delayMs = std::min(4 * step, maxD);
                CurveSpec y = curveOf(QStringLiteral("c1ShiftY"), QStringLiteral("open"), in, emil(in));
                y.from = [&ctx]() -> std::optional<double> { return -ctx.motionNumber("folderChildDropPx"); };
                y.to = []() -> std::optional<double> { return 0.0; };
                out << c3 << c5 << y;
                out << curveOf(QStringLiteral("t1Y"), QStringLiteral("open"), ctx.motionNumber("listMove"), snappy(ctx.motionNumber("listMove")));
            } else {
                double const outMs = ctx.motionNumber("folderChildOut");
                Shape const easeIn = bezierShape(ctx.motionList("easeInCurve"), outMs);
                out << unitCurve(QStringLiteral("c1Fade"), QStringLiteral("close"), outMs, easeIn, 1.0, 0.0);
                out << unitCurve(QStringLiteral("c5Fade"), QStringLiteral("close"), outMs, easeIn, 1.0, 0.0);
                CurveSpec y = curveOf(QStringLiteral("c1ShiftY"), QStringLiteral("close"), outMs, easeIn);
                y.from = []() -> std::optional<double> { return 0.0; };
                y.to = [&ctx]() -> std::optional<double> { return -ctx.motionNumber("folderChildRisePx"); };
                out << y;
                out << curveOf(QStringLiteral("t1Y"), QStringLiteral("close"), ctx.motionNumber("listMove"), snappy(ctx.motionNumber("listMove")));
            }
            return out;
        };
    } else if (name == QStringLiteral("tab-new")) {
        // Mockup 06's add (T.add 500): the New Tab row is pressed and released (its press spring
        // follows Bounce), and the new tab's row grows in at the end of Today.
        s.lengthMs = 1500;
        auto press = [window, &ctx]() {
            QQuickItem* row = newTabRowOf(ctx);
            ctx.pressPt = centerOf(row);
            sendMouse(window, QEvent::MouseButtonPress, ctx.pressPt, Qt::LeftButton, Qt::LeftButton);
        };
        auto release = [window, &ctx, tabs]() {
            int const before = tabs->activeTabId();
            sendMouse(window, QEvent::MouseButtonRelease, ctx.pressPt, Qt::LeftButton, Qt::NoButton);
            parkPointer(window);
            int const now = tabs->activeTabId();
            ctx.newTab = now != before ? now : -1;
        };
        s.steps = { { 300, QStringLiteral("press new tab"), press }, { 500, QStringLiteral("release new tab"), release } };
        s.watches = {
            { QStringLiteral("newFade"), [&ctx]() { return listProp(ctx.rowFor(ctx.newTab), "listFade"); } },
            { QStringLiteral("newTabRowY"), [&ctx]() { return yInList(ctx, newTabRowOf(ctx)); } },
            { QStringLiteral("newTabRowScale"), [&ctx]() {
                 QQuickItem* r = newTabRowOf(ctx);
                 return r ? r->scale() : kNaN;
             } },
            { QStringLiteral("pillY"), [&ctx]() {
                 QQuickItem* p = ctx.pill();
                 return p ? p->y() : kNaN;
             } },
        };
        s.curves = [&ctx, emil]() {
            QList<CurveSpec> out;
            double const pressMs = ctx.motionNumber("springPress");
            double const relMs = ctx.motionNumber("springRelease");
            QVariantList const rs = ctx.bounceSet().value(QStringLiteral("releaseSpring")).toList();
            double const rowScale = ctx.motionNumber("pressScaleRow");
            double const units = 100.0 / (1.0 - rowScale);
            CurveSpec down = unitCurve(QStringLiteral("newTabRowScale"), QStringLiteral("press new tab"), pressMs,
                springShape(0.12, 1.0, pressMs), 1.0, rowScale, units);
            down.from = {};
            CurveSpec up = unitCurve(QStringLiteral("newTabRowScale"), QStringLiteral("release new tab"), relMs,
                springShape(rs.value(0).toDouble(), rs.value(1).toDouble(), relMs), rowScale, 1.0, units);
            up.from = {};
            double const fadeIn = ctx.motionNumber("rowFadeIn");
            CurveSpec fade = unitCurve(QStringLiteral("newFade"), QStringLiteral("release new tab"), fadeIn, emil(fadeIn), 0.0, 1.0);
            fade.delayMs = ctx.motionNumber("rowFadeDelay");
            double const grow = ctx.motionNumber("rowGrow");
            out << down << up << fade << curveOf(QStringLiteral("newTabRowY"), QStringLiteral("release new tab"), grow, emil(grow));
            return out;
        };
    } else if (name == QStringLiteral("tab-close")) {
        // Mockup 06's close (T.close1): a tab between t3 and t4 closes; it fades and slides left,
        // and the rows below close the gap from +60 ms.
        s.lengthMs = 1000;
        s.setup = [&ctx, tabs, t]() {
            resetListFixture(ctx);
            ctx.closingTab = tabs->createTab(dataUrl(QStringLiteral("Hacker News")), false, tabIndexOf(ctx, t.value(2)) + 1, true);
            settleFrames(ctx, 40);
            waitForTitles(ctx, { std::make_pair(ctx.closingTab, QStringLiteral("Hacker News")) }, 5000);
            settleFrames(ctx, 40);
            settleRowsStill(ctx);
        };
        s.steps = { { 400, QStringLiteral("close"), [&ctx, tabs]() {
                         ctx.capturedA = ctx.rowFor(ctx.closingTab);
                         tabs->closeTab(ctx.closingTab);
                         ctx.closingTab = -1;
                     } } };
        s.watches = {
            { QStringLiteral("closeFade"), [&ctx]() { return listProp(ctx.capturedA.data(), "listFade"); } },
            { QStringLiteral("closeShiftX"), [&ctx]() { return listProp(ctx.capturedA.data(), "listShiftX"); } },
            { QStringLiteral("t4Y"), rowY(t.value(3)) },
        };
        s.curves = [&ctx, emil]() {
            double const outMs = ctx.motionNumber("rowFadeOut");
            CurveSpec fade = unitCurve(QStringLiteral("closeFade"), QStringLiteral("close"), outMs,
                bezierShape(ctx.motionList("leaveCurve"), outMs), 1.0, 0.0);
            CurveSpec slide = curveOf(QStringLiteral("closeShiftX"), QStringLiteral("close"), outMs, emil(outMs));
            slide.from = []() -> std::optional<double> { return 0.0; };
            slide.to = [&ctx]() -> std::optional<double> { return -ctx.motionNumber("rowSlideOutPx"); };
            double const fold = ctx.motionNumber("rowFold");
            CurveSpec below = curveOf(QStringLiteral("t4Y"), QStringLiteral("close"), fold, emil(fold));
            below.delayMs = ctx.motionNumber("rowFoldDelay");
            return QList<CurveSpec> { fade, slide, below };
        };
    } else if (name == QStringLiteral("pin") || name == QStringLiteral("to-essentials")) {
        // Mockup 08: pin (T.pin 700) flies the row from Today into Pinned; to-essentials (T.ess
        // 2000) flies it into the Essentials grid and back (tile -> row is the reverse).
        bool const pin = name == QStringLiteral("pin");
        s.lengthMs = pin ? 900 : 1500;
        int const travelTab = ctx.travelTab;
        if (pin) {
            s.steps = { { 400, QStringLiteral("pin"), [tabs, travelTab]() { tabs->setTabPinned(travelTab, true); } } };
        } else {
            s.steps = {
                { 400, QStringLiteral("to essentials"), [tabs, travelTab]() { tabs->setTabEssential(travelTab, true); } },
                { 1000, QStringLiteral("back to the list"), [tabs, travelTab]() { tabs->setTabEssential(travelTab, false); } },
            };
        }
        auto ghost = [&ctx](auto read) {
            return [&ctx, read]() {
                QQuickItem* b = travelBodyOf(ctx);
                return (b && b->isVisible()) ? read(b) : kNaN;
            };
        };
        s.watches = {
            { QStringLiteral("progress"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return (g && g->property("flying").toBool()) ? g->property("progress").toDouble() : kNaN;
             } },
            { QStringLiteral("ghostX"), ghost([](QQuickItem* b) { return b->x(); }) },
            { QStringLiteral("ghostY"), ghost([](QQuickItem* b) { return b->y(); }) },
            { QStringLiteral("ghostW"), ghost([](QQuickItem* b) { return b->width(); }) },
            { QStringLiteral("ghostScale"), ghost([](QQuickItem* b) { return b->scale(); }) },
            { QStringLiteral("ghostTitle"), [&ctx]() {
                 QQuickItem* b = travelBodyOf(ctx);
                 QQuickItem* ttl = b ? findInTree(b, QStringLiteral("travelGhostTitle")) : nullptr;
                 return (b && b->isVisible() && ttl) ? ttl->opacity() : kNaN;
             } },
            { QStringLiteral("hidden"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return g ? g->property("hiddenTabId").toDouble() : kNaN;
             } },
            { QStringLiteral("dividerY"), [&ctx]() {
                 QVariant v;
                 QQuickItem* list = ctx.sidebarList();
                 if (list)
                     QMetaObject::invokeMethod(list, "dividerRowItem", Q_RETURN_ARG(QVariant, v));
                 return yInList(ctx, qobject_cast<QQuickItem*>(v.value<QObject*>()));
             } },
            { QStringLiteral("t6Y"), rowY(t.last()) },
        };
        s.curves = [&ctx, pin, snappy]() {
            double const travel = ctx.motionNumber("travel");
            QList<CurveSpec> out;
            QStringList const triggers = pin ? QStringList { QStringLiteral("pin") }
                                             : QStringList { QStringLiteral("to essentials"), QStringLiteral("back to the list") };
            for (QString const& trig : triggers)
                out << unitCurve(QStringLiteral("progress"), trig, travel, snappy(travel), 0.0, 1.0);
            if (pin) {
                // Rows between the old and new place make room on listMove (snappy).
                out << curveOf(QStringLiteral("dividerY"), QStringLiteral("pin"), ctx.motionNumber("listMove"), snappy(ctx.motionNumber("listMove")));
            } else {
                double const fade = ctx.motionNumber("travelTitleFade");
                // Row -> tile: the title fades out over the first 80 ms; tile -> row: in over the last 80.
                out << unitCurve(QStringLiteral("ghostTitle"), QStringLiteral("to essentials"), fade, linearShape(fade), 1.0, 0.0);
                CurveSpec in = unitCurve(QStringLiteral("ghostTitle"), QStringLiteral("back to the list"), fade, linearShape(fade), 0.0, 1.0);
                in.delayMs = travel - fade;
                out << in;
            }
            return out;
        };
    } else if (name == QStringLiteral("drag-drop")) {
        // Item 12: the travelling tab is pressed, lifted (ghost 1.0 -> 1.02 with its shadow over
        // 120 ms), dragged to the gap under t2 (line shows, t2 and t3 nudge 3 px apart), then to
        // the gap under t1 (the line glides 90 ms), and dropped: it lands from where it was let go.
        s.lengthMs = 1800;
        int const travelTab = ctx.travelTab;
        auto at = [&ctx](int tabId, double relY) {
            QQuickItem* r = ctx.rowFor(tabId);
            return r ? r->mapToScene(QPointF(r->width() * 0.4, r->height() * relY)) : QPointF(-1, -1);
        };
        auto move = [window, &ctx](QPointF pt) {
            ctx.dragPt = pt;
            sendMouse(window, QEvent::MouseMove, pt, Qt::NoButton, Qt::LeftButton);
        };
        s.steps = {
            { 200, QStringLiteral("press"), [window, &ctx, at, travelTab]() {
                 ctx.dragPt = at(travelTab, 0.5);
                 sendMouse(window, QEvent::MouseButtonPress, ctx.dragPt, Qt::LeftButton, Qt::LeftButton);
             } },
            { 240, QStringLiteral("nudge"), [&ctx, move]() { move(ctx.dragPt + QPointF(0, -4)); } },
            { 280, QStringLiteral("lift"), [&ctx, move]() { move(ctx.dragPt + QPointF(0, -14)); } },
            { 500, QStringLiteral("over t2"), [move, at, t]() { move(at(t.value(1), 0.9)); } },
            { 900, QStringLiteral("over t1"), [move, at, t]() { move(at(t.value(0), 0.9)); } },
            { 1300, QStringLiteral("drop"), [window, &ctx]() {
                 sendMouse(window, QEvent::MouseButtonRelease, ctx.dragPt, Qt::LeftButton, Qt::NoButton);
                 parkPointer(window);
             } },
        };
        QQuickItem* dragGhost = ctx.item(QStringLiteral("dragGhost"));
        s.watches = {
            { QStringLiteral("liftScale"), [dragGhost]() { return (dragGhost && dragGhost->isVisible()) ? dragGhost->scale() : kNaN; } },
            { QStringLiteral("lineOffset"), [&ctx]() {
                 QQuickItem* line = ctx.sidebarList() ? ctx.sidebarList()->findChild<QQuickItem*>(QStringLiteral("reorderDropLine")) : nullptr;
                 return (line && line->isVisible()) ? line->property("glideOffset").toDouble() : kNaN;
             } },
            { QStringLiteral("lineY"), [&ctx]() {
                 QQuickItem* line = ctx.sidebarList() ? ctx.sidebarList()->findChild<QQuickItem*>(QStringLiteral("reorderDropLine")) : nullptr;
                 return (line && line->isVisible()) ? line->y() : kNaN;
             } },
            { QStringLiteral("t2Nudge"), rowWatch(t.value(1), "shiftY") },
            { QStringLiteral("t3Nudge"), rowWatch(t.value(2), "shiftY") },
            { QStringLiteral("progress"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return (g && g->property("flying").toBool()) ? g->property("progress").toDouble() : kNaN;
             } },
            { QStringLiteral("hidden"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return g ? g->property("hiddenTabId").toDouble() : kNaN;
             } },
            { QStringLiteral("droppedIndex"), [&ctx, travelTab]() { return static_cast<double>(tabIndexOf(ctx, travelTab)); } },
        };
        s.curves = [&ctx, emil, snappy, t]() {
            QList<CurveSpec> out;
            double const lift = ctx.motionNumber("dragLift");
            double const liftTo = ctx.motionNumber("dragLiftScale");
            out << unitCurve(QStringLiteral("liftScale"), QStringLiteral("lift"), lift, emil(lift), 1.0, liftTo, 100.0 / (liftTo - 1.0));
            double const gap = ctx.motionNumber("gapSlide");
            double const nudge = ctx.motionNumber("gapNudgePx");
            Shape const outCubic = bezierShape(ctx.motionList("outCubicCurve"), gap);
            CurveSpec t3 = curveOf(QStringLiteral("t3Nudge"), QStringLiteral("over t2"), gap, outCubic);
            t3.from = []() -> std::optional<double> { return 0.0; };
            t3.to = [nudge]() -> std::optional<double> { return nudge; };
            CurveSpec t2 = curveOf(QStringLiteral("t2Nudge"), QStringLiteral("over t2"), gap, outCubic);
            t2.from = []() -> std::optional<double> { return 0.0; };
            t2.to = [nudge]() -> std::optional<double> { return -nudge; };
            double const glide = ctx.motionNumber("insertLineGlide");
            CurveSpec line = curveOf(QStringLiteral("lineOffset"), QStringLiteral("over t1"), glide, emil(glide));
            // From the line under t2 to the line under t1: one row up.
            line.from = [&ctx, t]() -> std::optional<double> {
                QQuickItem* a = ctx.rowFor(t.value(0));
                QQuickItem* b = ctx.rowFor(t.value(1));
                return (a && b) ? std::optional<double>(b->y() - a->y()) : std::nullopt;
            };
            line.to = []() -> std::optional<double> { return 0.0; };
            double const travel = ctx.motionNumber("travel");
            out << t3 << t2 << line << unitCurve(QStringLiteral("progress"), QStringLiteral("drop"), travel, snappy(travel), 0.0, 1.0);
            return out;
        };
    } else if (name == QStringLiteral("reveal-row")) {
        // Item 14: from the top of the list, a row far below becomes active (scroll down just
        // enough), then t1 again (scroll up), then a row already in view (no scroll).
        s.lengthMs = 2300;
        // The 24 rows below the fold exist only during the run: left in place, they would push the
        // rows later checks press out of view.
        s.setup = [&ctx, tabs]() {
            resetListFixture(ctx);
            if (ctx.revealTabs.isEmpty()) {
                // 23 unloaded rows, then a loaded page at the bottom: the run switches to a tab
                // whose page is already there, so its frames measure the scroll, not a web view
                // being made for a tab that wakes up.
                QVector<ImportPlanItem> items;
                for (int i = 0; i < 23; ++i) {
                    ImportPlanItem it;
                    it.url = QStringLiteral("https://motion-fixture.example.test/reveal/%1").arg(i);
                    it.title = QStringLiteral("Reveal tab %1").arg(i + 1);
                    it.forceToday = true;
                    items.append(it);
                }
                QSet<int> had;
                for (TabEntry const& e : tabs->tabs())
                    had.insert(e.id);
                tabs->applyImportPlan(tabs->currentWorkspaceId(), false, {}, items);
                for (TabEntry const& e : tabs->tabs()) {
                    if (!had.contains(e.id))
                        ctx.revealTabs << e.id;
                }
                QString const farTitle = QStringLiteral("Reveal tab 24");
                int const far = tabs->createTab(dataUrl(farTitle), false, -1, true);
                ctx.revealTabs << far;
                waitForTitles(ctx, { { far, farTitle } }, 8000);
            }
            settleFrames(ctx, 40);
            settleRowsStill(ctx);
        };
        s.teardown = [&ctx, tabs]() {
            QList<int> const ids = ctx.revealTabs;
            ctx.revealTabs.clear();
            for (int id : ids) {
                if (tabExists(ctx, id))
                    tabs->closeTab(id);
            }
            resetListFixture(ctx);
        };
        s.steps = {
            { 300, QStringLiteral("reveal down"), [&ctx, tabs]() {
                 if (!ctx.revealTabs.isEmpty())
                     tabs->activateTab(ctx.revealTabs.last());
             } },
            { 1100, QStringLiteral("reveal up"), [tabs, t]() { tabs->activateTab(t.first()); } },
            { 1900, QStringLiteral("in view"), [tabs, t]() { tabs->activateTab(t.value(1)); } },
        };
        s.watches = {
            { QStringLiteral("contentY"), [&ctx]() {
                 QQuickItem* v = listViewOf(ctx);
                 return v ? v->property("contentY").toDouble() : kNaN;
             } },
        };
        s.curves = [&ctx, snappy]() {
            double const move = ctx.motionNumber("listMove");
            return QList<CurveSpec> { curveOf(QStringLiteral("contentY"), QStringLiteral("reveal down"), move, snappy(move)),
                curveOf(QStringLiteral("contentY"), QStringLiteral("reveal up"), move, snappy(move)) };
        };
    }
}

Scenario makeScenario(Ctx& ctx, QString const& name)
{
    Scenario s;
    s.name = name;
    QObject* host = ctx.chromeHost();
    QQuickItem* canvas = ctx.item(QStringLiteral("webCanvasFrame"));
    QQuickItem* sidebar = ctx.item(QStringLiteral("sidebarContainer"));
    QQuickItem* toast = ctx.actionToast();
    QQuickItem* card = ctx.toastCard();
    QObject* root = ctx.root;

    // Set both the live state and the saved one, so a config reload never flips it back mid-run.
    RavelConfig* config = ctx.config;
    auto docked = [host, config]() {
        invoke(host, "setSidebarCollapsedTransient", false);
        config->setSidebarCollapsed(false);
    };
    auto collapsed = [host, config]() {
        invoke(host, "setSidebarCollapsedTransient", true);
        config->setSidebarCollapsed(true);
        invoke(host, "dismissSidebarPeek");
    };
    auto hostNumber = [host](char const* prop) {
        return [host, prop]() { return host ? plain(host->property(prop)).toDouble() : -1.0; };
    };
    auto canvasX = [canvas]() { return canvas ? canvas->x() : 0.0; };
    auto sidebarX = [sidebar]() { return sidebar ? sidebar->x() : 0.0; };
    auto dockCurve = [&ctx](QString const& trigger) {
        CurveSpec c;
        c.key = QStringLiteral("canvasX");
        c.trigger = trigger;
        c.durationMs = ctx.motionNumber("sidebarDock");
        c.shape = bezierShape(ctx.motionList("slideCurve"), c.durationMs);
        return c;
    };
    auto revealCurve = [&ctx, sidebar]() {
        CurveSpec c;
        c.key = QStringLiteral("sidebarX");
        c.trigger = QStringLiteral("reveal");
        c.durationMs = ctx.motionNumber("springReveal");
        QVariantList const p = ctx.bounceSet().value(QStringLiteral("revealSpring")).toList();
        c.shape = springShape(p.value(0).toDouble(), p.value(1).toDouble(), c.durationMs);
        // It slides in from just past the window edge, not from the docked position.
        c.from = [sidebar]() -> std::optional<double> { return sidebar ? -sidebar->width() - 12.0 : 0.0; };
        return c;
    };
    auto hideCurve = [&ctx, sidebar]() {
        CurveSpec c;
        c.key = QStringLiteral("sidebarX");
        c.trigger = QStringLiteral("hide");
        c.durationMs = ctx.motionNumber("sidebarHide");
        c.shape = bezierShape(ctx.motionList("hideCurve"), c.durationMs);
        // It slips to just past the window edge; once it's gone the (hidden) card re-docks off-screen.
        c.to = [sidebar]() -> std::optional<double> { return sidebar ? -sidebar->width() - 12.0 : 0.0; };
        return c;
    };

    if (name == QStringLiteral("sidebar-dock")) {
        s.lengthMs = 900;
        s.setup = docked;
        s.teardown = docked;
        s.steps = {
            { 50, QStringLiteral("collapse"), [root]() { invoke(root, "setSidebarCollapsedAnimated", true); } },
            { 480, QStringLiteral("expand"), [root]() { invoke(root, "setSidebarCollapsedAnimated", false); } },
        };
        s.watches = { { QStringLiteral("canvasX"), canvasX }, { QStringLiteral("sidebarX"), sidebarX },
            { QStringLiteral("transition"), hostNumber("lastSidebarTransition") },
            { QStringLiteral("canvasAnimating"), hostNumber("canvasAnimating") },
            { QStringLiteral("externalCanvasAnimating"), hostNumber("externalCanvasAnimating") },
            { QStringLiteral("canvasWidth"), [canvas]() { return canvas ? canvas->width() : 0.0; } } };
        s.curves = [=]() { return QList<CurveSpec> { dockCurve(QStringLiteral("collapse")), dockCurve(QStringLiteral("expand")) }; };
    } else if (name == QStringLiteral("sidebar-reveal")) {
        s.lengthMs = 1100;
        s.setup = collapsed;
        s.teardown = docked;
        s.steps = {
            { 50, QStringLiteral("reveal"), [root]() { invoke(root, "openSidebarPeek", false); } },
            { 800, QStringLiteral("hide"), [root]() { invoke(root, "dismissSidebarPeek"); } },
        };
        s.watches = { { QStringLiteral("sidebarX"), sidebarX } };
        s.curves = [=]() { return QList<CurveSpec> { revealCurve(), hideCurve() }; };
    } else if (name == QStringLiteral("sidebar")) {
        // Mockup 03's timeline (docs/design/rav-53/03-sidebar-hide-show.html), for side-by-side clips.
        s.lengthMs = 4300;
        s.setup = docked;
        s.teardown = docked;
        s.steps = {
            { 450, QStringLiteral("collapse"), [root]() { invoke(root, "setSidebarCollapsedAnimated", true); } },
            { 1450, QStringLiteral("reveal"), [root]() { invoke(root, "openSidebarPeek", false); } },
            { 2550, QStringLiteral("hide"), [root]() { invoke(root, "dismissSidebarPeek"); } },
            { 3250, QStringLiteral("expand"), [root]() { invoke(root, "setSidebarCollapsedAnimated", false); } },
        };
        s.watches = { { QStringLiteral("canvasX"), canvasX }, { QStringLiteral("sidebarX"), sidebarX } };
        s.curves = [=]() {
            return QList<CurveSpec> { dockCurve(QStringLiteral("collapse")), revealCurve(), hideCurve(), dockCurve(QStringLiteral("expand")) };
        };
    } else if (name == QStringLiteral("toast")) {
        s.lengthMs = 2600;
        s.setup = [toast]() { invoke(toast, "dismiss"); };
        s.teardown = [toast]() { invoke(toast, "dismiss"); };
        s.steps = {
            { 300, QStringLiteral("arrive"), [root]() { invoke(root, "showActionToast", QStringLiteral("Saved to Essentials"), true); } },
            { 1300, QStringLiteral("repeat"), [root]() { invoke(root, "showActionToast", QStringLiteral("Saved to Essentials"), true); } },
            { 2200, QStringLiteral("leave"), [toast]() { invoke(toast, "dismiss"); } },
        };
        s.watches = {
            { QStringLiteral("cardY"), [card]() { return card ? card->y() : 0.0; } },
            { QStringLiteral("cardScale"), [card]() { return card ? card->scale() : 1.0; } },
            { QStringLiteral("glassVisible"), [card]() {
                 auto* glass = card ? card->findChild<QQuickItem*>(QStringLiteral("toastBannerBackdrop")) : nullptr;
                 auto* shadow = card ? card->findChild<QQuickItem*>(QStringLiteral("toastBannerSoftShadow")) : nullptr;
                 return (glass && glass->isVisible() && shadow && shadow->isVisible()) ? 1.0 : 0.0;
             } },
        };
        s.curves = [&ctx, card]() {
            double const pop = ctx.motionNumber("springPop");
            QVariantList const p = ctx.bounceSet().value(QStringLiteral("popSpring")).toList();
            Shape const popShape = springShape(p.value(0).toDouble(), p.value(1).toDouble(), pop);
            double const halfW = card ? card->width() / 2.0 : 290.0;
            CurveSpec y { QStringLiteral("cardY"), QStringLiteral("arrive"), pop, popShape,
                [&ctx]() -> std::optional<double> { return ctx.motionNumber("toastRiseY"); }, 1.0, {} };
            CurveSpec sc { QStringLiteral("cardScale"), QStringLiteral("arrive"), pop, popShape,
                [&ctx]() -> std::optional<double> { return ctx.motionNumber("toastFromScale"); }, halfW, {} };
            double const leave = ctx.motionNumber("toastLeave");
            CurveSpec out { QStringLiteral("cardScale"), QStringLiteral("leave"), leave,
                bezierShape(ctx.motionList("leaveCurve"), leave), {}, halfW, {} };
            return QList<CurveSpec> { y, sc, out };
        };
    } else if (name == QStringLiteral("pill-glide") || name == QStringLiteral("pill-glide-move") || name == QStringLiteral("row-press")) {
        ensureRowFixture(ctx);
        QList<int> const t = ctx.rowTabs; // t1..t6 = t[0]..t[5]
        int const e1 = ctx.essentialTab;
        TabManager* tabs = ctx.tabs;
        QQuickWindow* window = ctx.window;
        auto pillNumber = [&ctx](auto read) {
            return [&ctx, read]() {
                QQuickItem* p = ctx.pill();
                return p ? read(p) : -1.0;
            };
        };
        auto rowNumber = [&ctx](int tabId, auto read) {
            return [&ctx, tabId, read]() {
                QQuickItem* r = ctx.rowFor(tabId);
                return r ? read(r) : -1.0;
            };
        };
        auto activeRowY = [&ctx, tabs]() {
            QQuickItem* r = ctx.rowFor(tabs->activeTabId());
            return r ? r->y() + r->property("shiftY").toDouble() : -1.0;
        };
        auto start = [&ctx, tabs, t]() {
            tabs->activateTab(t.first());
            parkPointer(ctx.window);
            settleFrames(ctx, 40);
            ensureRowFixture(ctx);
            settleRowsStill(ctx);
        };
        auto glide = [&ctx](QString const& trigger) {
            CurveSpec c;
            c.key = QStringLiteral("pillY");
            c.trigger = trigger;
            c.durationMs = ctx.motionNumber("pillGlide");
            c.shape = bezierShape(ctx.motionList("emilEaseOut"), c.durationMs);
            return c;
        };
        s.setup = start;
        s.teardown = [&ctx, tabs, t]() {
            tabs->activateTab(t.first());
            parkPointer(ctx.window);
        };
        s.watches = {
            { QStringLiteral("pillY"), pillNumber([](QQuickItem* p) { return p->y(); }) },
            { QStringLiteral("pillH"), pillNumber([](QQuickItem* p) { return p->height(); }) },
            { QStringLiteral("pillOffset"), pillNumber([](QQuickItem* p) { return p->property("offsetY").toDouble(); }) },
            { QStringLiteral("pillOpacity"), pillNumber([](QQuickItem* p) { return p->opacity(); }) },
            { QStringLiteral("pillScale"), pillNumber([](QQuickItem* p) { return p->scale(); }) },
            { QStringLiteral("activeRowY"), activeRowY },
            { QStringLiteral("activeTab"), [tabs]() { return static_cast<double>(tabs->activeTabId()); } },
            { QStringLiteral("pillGliding"), pillNumber([](QQuickItem* p) { return p->property("glideRunning").toBool() ? 1.0 : 0.0; }) },
            { QStringLiteral("pillFading"), pillNumber([](QQuickItem* p) { return p->property("fadeRunning").toBool() ? 1.0 : 0.0; }) },
        };

        if (name == QStringLiteral("pill-glide")) {
            // Mockup 01's timeline (docs/design/rav-53/01-active-pill-glide.html): t1 active, then
            // picks t4, t2, t6, t1. Picks go through TabManager (as keyboard switching does); the
            // pointer path is row-press's job.
            s.lengthMs = 3700;
            s.steps = {
                { 520, QStringLiteral("pick t4"), [tabs, t]() { tabs->activateTab(t[3]); } },
                { 1350, QStringLiteral("pick t2"), [tabs, t]() { tabs->activateTab(t[1]); } },
                { 2150, QStringLiteral("pick t6"), [tabs, t]() { tabs->activateTab(t[5]); } },
                { 2950, QStringLiteral("pick t1"), [tabs, t]() { tabs->activateTab(t[0]); } },
            };
            s.curves = [=]() {
                return QList<CurveSpec> { glide(QStringLiteral("pick t4")), glide(QStringLiteral("pick t2")),
                    glide(QStringLiteral("pick t6")), glide(QStringLiteral("pick t1")) };
            };
        } else if (name == QStringLiteral("pill-glide-move")) {
            // §5.1 rule 1: pick t5 while a new tab opens above the rows, so every row (the pill's
            // destination too) slides down during the glide. The pill's offset from its row must
            // still run the plain glide curve to 0, and the pill must land on the moved row.
            s.lengthMs = 800;
            s.steps = {
                { 300, QStringLiteral("pick t5 + tab opens above"), [&ctx, tabs, t]() {
                     tabs->activateTab(t[4]);
                     int at = 0;
                     for (int i = 0; i < tabs->tabs().size(); ++i) {
                         if (tabs->tabs().at(i).id == t.first()) {
                             at = i;
                             break;
                         }
                     }
                     ctx.movedInTab = tabs->createTab(dataUrl(QStringLiteral("Arriving tab")), false, at, true);
                 } },
            };
            s.teardown = [&ctx, tabs, t]() {
                if (ctx.movedInTab >= 0)
                    tabs->closeTab(ctx.movedInTab);
                ctx.movedInTab = -1;
                tabs->activateTab(t.first());
                parkPointer(ctx.window);
                settleFrames(ctx, 40);
            };
            // No curve check here: pillOffset is glideK x glideDY by construction, so it would
            // follow the curve whatever the list did. The proof is "rows move during the glide"
            // (checkPillFollowsListMove) plus "pill lands on the active row" (checkPillLands).
        } else {
            // Mockup 02's timeline (docs/design/rav-53/02-press-spring.html): press t3 (held
            // 220 ms), the Essential (140 ms), then t2 (210 ms). Each press opens its tab on the
            // press; the pill glides to t3, fades out for the Essential and fades in at t2.
            s.lengthMs = 3400;
            auto press = [window, &ctx](std::function<QQuickItem*()> at) {
                return [window, &ctx, at]() {
                    QQuickItem* it = at();
                    QPointF const pt = centerOf(it);
                    ctx.pressPt = pt;
                    sendMouse(window, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
                };
            };
            auto release = [window, &ctx]() {
                QPointF const pt = ctx.pressPt;
                sendMouse(window, QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
                parkPointer(window);
            };
            auto rowAt = [&ctx](int id) { return [&ctx, id]() { return ctx.rowFor(id); }; };
            s.steps = {
                { 600, QStringLiteral("press t3"), press(rowAt(t[2])) },
                { 820, QStringLiteral("release t3"), release },
                { 1500, QStringLiteral("press e1"), press([&ctx, e1]() { return ctx.essentialTileFor(e1); }) },
                { 1640, QStringLiteral("release e1"), release },
                { 2350, QStringLiteral("press t2"), press(rowAt(t[1])) },
                { 2560, QStringLiteral("release t2"), release },
            };
            auto fillAlpha = [](QQuickItem* r) {
                QQuickItem* f = r->findChild<QQuickItem*>(QStringLiteral("tabRowPillSurface"));
                return f ? f->property("color").value<QColor>().alphaF() : -1.0;
            };
            s.watches.append(QList<Watch> {
                { QStringLiteral("t3Scale"), rowNumber(t[2], [](QQuickItem* r) { return r->scale(); }) },
                { QStringLiteral("t2Scale"), rowNumber(t[1], [](QQuickItem* r) { return r->scale(); }) },
                { QStringLiteral("e1Scale"), [&ctx, e1]() {
                     QQuickItem* tile = ctx.essentialTileFor(e1);
                     return tile ? tile->scale() : -1.0;
                 } },
                { QStringLiteral("t3Fill"), rowNumber(t[2], fillAlpha) },
                { QStringLiteral("e1Pressed"), [&ctx, e1]() {
                     QQuickItem* tile = ctx.essentialTileFor(e1);
                     QQuickItem* surf = tile ? tile->findChild<QQuickItem*>(QStringLiteral("tileSurface")) : nullptr;
                     return surf && surf->property("pressed").toBool() ? 1.0 : 0.0;
                 } },
                { QStringLiteral("t2RowY"), rowNumber(t[1], [](QQuickItem* r) { return r->y(); }) },
            });
            s.curves = [&ctx]() {
                double const pressMs = ctx.motionNumber("springPress");
                double const relMs = ctx.motionNumber("springRelease");
                QVariantList const rs = ctx.bounceSet().value(QStringLiteral("releaseSpring")).toList();
                Shape const down = springShape(0.12, 1.0, pressMs);
                Shape const up = springShape(rs.value(0).toDouble(), rs.value(1).toDouble(), relMs);
                double const rowScale = ctx.motionNumber("pressScaleRow");
                double const tileScale = ctx.motionNumber("pressScaleControl");
                // Scale is checked in % of the press travel (1 -> pressed scale = 100), not in px: a
                // row only moves ~2 px, too little to tell the Bounce levels' release springs apart,
                // while their shapes differ by 7 % (Subtle/Playful) to 17 % (None/Subtle).
                double const rowUnits = 100.0 / (1.0 - ctx.motionNumber("pressScaleRow"));
                double const tileUnits = 100.0 / (1.0 - ctx.motionNumber("pressScaleControl"));
                auto spring = [](QString key, QString trigger, double dur, Shape shape, double to, double px) {
                    CurveSpec c;
                    c.key = key;
                    c.trigger = trigger;
                    c.durationMs = dur;
                    c.shape = shape;
                    c.pxPerUnit = px;
                    c.unitName = QStringLiteral("% of travel");
                    c.to = [to]() -> std::optional<double> { return to; };
                    return c;
                };
                double const fade = ctx.motionNumber("pillFade");
                auto fadeTo = [&ctx, fade](QString trigger, double from, double to) {
                    CurveSpec c;
                    c.key = QStringLiteral("pillOpacity");
                    c.trigger = trigger;
                    c.durationMs = fade;
                    c.shape = bezierShape(ctx.motionList("emilEaseOut"), fade);
                    c.from = [from]() -> std::optional<double> { return from; };
                    c.to = [to]() -> std::optional<double> { return to; };
                    c.pxPerUnit = 100.0; // opacity: 2 % of the travel, or 0.005
                    c.unitName = QStringLiteral("% of travel");
                    return c;
                };
                CurveSpec pillGlide;
                pillGlide.key = QStringLiteral("pillY");
                pillGlide.trigger = QStringLiteral("press t3");
                pillGlide.durationMs = ctx.motionNumber("pillGlide");
                pillGlide.shape = bezierShape(ctx.motionList("emilEaseOut"), pillGlide.durationMs);
                return QList<CurveSpec> {
                    spring(QStringLiteral("t3Scale"), QStringLiteral("press t3"), pressMs, down, rowScale, rowUnits),
                    spring(QStringLiteral("pillScale"), QStringLiteral("press t3"), pressMs, down, rowScale, rowUnits),
                    pillGlide,
                    spring(QStringLiteral("t3Scale"), QStringLiteral("release t3"), relMs, up, 1.0, rowUnits),
                    spring(QStringLiteral("pillScale"), QStringLiteral("release t3"), relMs, up, 1.0, rowUnits),
                    spring(QStringLiteral("e1Scale"), QStringLiteral("press e1"), pressMs, down, tileScale, tileUnits),
                    fadeTo(QStringLiteral("press e1"), 1.0, 0.0),
                    spring(QStringLiteral("e1Scale"), QStringLiteral("release e1"), relMs, up, 1.0, tileUnits),
                    spring(QStringLiteral("t2Scale"), QStringLiteral("press t2"), pressMs, down, rowScale, rowUnits),
                    spring(QStringLiteral("pillScale"), QStringLiteral("press t2"), pressMs, down, rowScale, rowUnits),
                    fadeTo(QStringLiteral("press t2"), 0.0, 1.0),
                    spring(QStringLiteral("t2Scale"), QStringLiteral("release t2"), relMs, up, 1.0, rowUnits),
                    spring(QStringLiteral("pillScale"), QStringLiteral("release t2"), relMs, up, 1.0, rowUnits),
                };
            };
        }
    }
    if (isListScenario(name))
        buildListScenario(ctx, s);
    // The sidebar and toast scenarios run on the session's own tab, as in batch 1a: a row fixture
    // page left active would be resized with the canvas on every dock frame (web view cost, not
    // motion), and would make these budgets depend on which scenarios ran before.
    bool const rowScenario = name == QStringLiteral("pill-glide") || name == QStringLiteral("pill-glide-move")
        || name == QStringLiteral("row-press") || isListScenario(name);
    if (!rowScenario && ctx.homeTab >= 0) {
        auto const inner = s.setup;
        s.setup = [&ctx, inner]() {
            if (ctx.tabs->activeTabId() != ctx.homeTab) {
                ctx.tabs->activateTab(ctx.homeTab);
                settleFrames(ctx, 40);
            }
            if (inner)
                inner();
        };
    }
    return s;
}

// Runs one scenario frame by frame. Animations only move when the driver steps; every frame is
// rendered with grabWindow(), and its GUI-thread cost is measured as
//   animation tick (driver step) + polish + sync (grab start -> afterSynchronizing),
// i.e. everything but rasterising, which happens on the render thread on real hardware.
RunResult runScenario(Ctx& ctx, Scenario const& s, bool realClock, QString const& framesDir = QString())
{
    RunResult r;
    parkPointer(ctx.window);
    if (s.setup)
        s.setup();
    for (int i = 0; i < 4; ++i) {
        pump();
        ctx.driver->step();
    }

    QElapsedTimer clock;
    clock.start();
    qint64 syncEnd = -1;
    auto conn = QObject::connect(ctx.window, &QQuickWindow::afterSynchronizing, ctx.window,
        [&]() { syncEnd = clock.nsecsElapsed(); }, Qt::DirectConnection);

    ctx.driver->setRealTime(realClock);
    double const startClock = static_cast<double>(ctx.driver->clockMs());
    double const lengthMs = s.lengthMs;
    int nextStep = 0;
    int frame = 0;
    QVector<double> lastValues(s.watches.size(), 0.0);
    for (int w = 0; w < s.watches.size(); ++w)
        lastValues[w] = s.watches[w].read();
    QString lastLabel = QStringLiteral("start");
    double lastLabelAt = 0.0;
    // Real clock: frames are paced to 120 Hz wall time, like a 120 Hz output (unpaced frames
    // would be ~0.2 ms apart and say nothing about per-frame cost).
    QElapsedTimer pace;
    pace.start();

    while (true) {
        double const now = static_cast<double>(ctx.driver->clockMs()) - startClock;
        if (now > lengthMs)
            break;
        pump();
        QStringList fired;
        while (nextStep < s.steps.size() && s.steps[nextStep].atMs <= now) {
            Step const& st = s.steps[nextStep];
            for (int w = 0; w < s.watches.size(); ++w)
                lastValues[w] = s.watches[w].read();
            r.valuesBefore.insert(st.label, lastValues);
            r.triggerClock.insert(st.label, static_cast<double>(ctx.driver->clockMs()) - startClock);
            st.act();
            fired << st.label;
            lastLabel = st.label;
            lastLabelAt = now;
            ++nextStep;
        }
        if (!fired.isEmpty()) {
            pump(); // queued animation starts (QAnimationTimer) and Qt.callLater
            QVector<double> after(s.watches.size(), 0.0);
            for (int w = 0; w < s.watches.size(); ++w)
                after[w] = s.watches[w].read();
            for (QString const& label : fired)
                r.valuesAfter.insert(label, after);
        }

        Sample smp;
        smp.frame = frame;
        smp.triggers = fired;
        qint64 const t0 = clock.nsecsElapsed();
        ctx.driver->step();
        qint64 const t1 = clock.nsecsElapsed();
        smp.clockMs = static_cast<double>(ctx.driver->clockMs()) - startClock;
        smp.lastTrigger = lastLabel;
        smp.sinceTriggerMs = smp.clockMs - lastLabelAt;
        smp.values.resize(s.watches.size());
        smp.animating = !fired.isEmpty();
        auto readWatches = [&]() {
            for (int w = 0; w < s.watches.size(); ++w) {
                smp.values[w] = s.watches[w].read();
                if (std::abs(smp.values[w] - lastValues[w]) > 1e-6
                    || std::isnan(smp.values[w]) != std::isnan(lastValues[w]))
                    smp.animating = true;
                lastValues[w] = smp.values[w];
            }
        };
        if (!s.readAfterRender)
            readWatches();

        syncEnd = -1;
        qint64 const g0 = clock.nsecsElapsed();
        QImage const img = ctx.window->grabWindow();
        qint64 const g1 = clock.nsecsElapsed();
        if (s.readAfterRender)
            readWatches();
        smp.syncSeen = syncEnd >= g0;
        qint64 const polishSync = smp.syncSeen ? (syncEnd - g0) : (g1 - g0);
        smp.guiMs = static_cast<double>((t1 - t0) + polishSync) / 1.0e6;
        if (!framesDir.isEmpty())
            img.save(QDir(framesDir).filePath(QStringLiteral("%1.png").arg(frame, 5, 10, QLatin1Char('0'))), "PNG");
        for (QString const& label : fired)
            r.triggerIndex.insert(label, static_cast<int>(r.samples.size()));
        r.samples.append(smp);
        ++frame;
        if (realClock) {
            double const due = frame * kFrameMs;
            while (true) {
                double const left = due - static_cast<double>(pace.nsecsElapsed()) / 1.0e6;
                if (left <= 0.0)
                    break;
                if (left > 1.0)
                    std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int>((left - 0.5) * 1000.0)));
                else
                    std::this_thread::yield();
            }
        }
    }

    QObject::disconnect(conn);
    ctx.driver->setRealTime(false);
    if (s.teardown)
        s.teardown();
    for (int i = 0; i < 4; ++i) {
        pump();
        ctx.driver->step();
    }
    return r;
}

int watchIndex(Scenario const& s, QString const& key)
{
    for (int i = 0; i < s.watches.size(); ++i) {
        if (s.watches[i].key == key)
            return i;
    }
    return -1;
}

// Compares a traced segment with its token curve. The animation's exact start can land up to a
// frame either side of the trigger (queued starts), so the best start offset within +-12 ms is used
// (later still by Scenario::startSlackMs for list transitions);
// the shape and duration still have to match: every frame within 0.5 px or 2 % of the travel.
// How well one traced segment follows its curve (best start offset within +-12 ms).
struct CurveFit {
    QString problem; // non-empty: nothing to fit (trigger/watch missing, no movement)
    int first { 0 }, last { 0 };
    double t0 { 0 }, fromV { 0 }, toV { 0 }, err { 0 }, tolPx { 0 };
    int shift { 0 };
    bool ok() const { return problem.isEmpty() && err <= tolPx; }
};

// onlyShift: test that one start offset only (a wrong curve held to the right curve's start).
CurveFit fitCurve(Scenario const& s, RunResult const& r, CurveSpec const& c, std::optional<int> onlyShift = std::nullopt)
{
    CurveFit f;
    int const wi = watchIndex(s, c.key);
    if (wi < 0 || !r.triggerIndex.contains(c.trigger)) {
        f.problem = QStringLiteral("trigger or watch missing");
        return f;
    }
    f.first = r.triggerIndex.value(c.trigger);
    f.t0 = r.triggerClock.value(c.trigger);
    std::optional<double> from = c.from ? c.from() : std::nullopt;
    if (!c.fromAfterKey.isEmpty())
        from = r.valuesAfter.value(c.trigger).value(watchIndex(s, c.fromAfterKey));
    f.fromV = from.has_value() ? *from : r.valuesBefore.value(c.trigger).value(wi);
    if (std::isnan(f.fromV)) {
        f.problem = QStringLiteral("no start value (the watched item didn't exist before the trigger)");
        return f;
    }
    // Segment: until the curve ends (+ 3 frames), or the next trigger.
    // With an explicit end value, only frames inside the curve count (what follows is a new state).
    double const segmentMs = (c.to ? c.durationMs : c.durationMs + 3 * kFrameMs) + s.startSlackMs;
    f.last = f.first;
    while (f.last + 1 < r.samples.size()
        && r.samples[f.last + 1].clockMs - f.t0 <= segmentMs
        && (f.last + 1 == f.first || r.samples[f.last + 1].triggers.isEmpty()))
        ++f.last;
    // The segment covers the delay too (the value waits at its start meanwhile).
    std::optional<double> to = c.to ? c.to() : std::nullopt;
    if (c.delayMs > 0.0) {
        while (f.last + 1 < r.samples.size()
            && r.samples[f.last + 1].clockMs - f.t0 <= segmentMs + c.delayMs
            && r.samples[f.last + 1].triggers.isEmpty())
            ++f.last;
    }
    // Watches read NaN while their item doesn't exist (a row not laid out yet): those frames don't count.
    int lastValid = f.last;
    while (lastValid > f.first && std::isnan(r.samples[lastValid].values[wi]))
        --lastValid;
    f.toV = to.has_value() ? *to : r.samples[lastValid].values[wi];
    if (std::isnan(f.toV)) {
        f.problem = QStringLiteral("no end value (the watched item never showed up)");
        return f;
    }
    double const travelPx = std::abs(f.toV - f.fromV) * c.pxPerUnit;
    f.tolPx = std::max(0.5, 0.02 * travelPx);
    if (travelPx < 0.5) {
        f.problem = QStringLiteral("no movement traced (%1 -> %2)").arg(f.fromV).arg(f.toV);
        return f;
    }
    f.err = 1e9;
    int const earliest = onlyShift ? *onlyShift : -12 - static_cast<int>(std::ceil(s.startSlackMs));
    int const latest = onlyShift ? *onlyShift : 12;
    for (int shift = earliest; shift <= latest; ++shift) {
        double maxErr = 0.0;
        for (int i = f.first; i <= f.last; ++i) {
            if (std::isnan(r.samples[i].values[wi]))
                continue;
            double const t = r.samples[i].clockMs - f.t0 + shift - c.delayMs;
            double const expect = f.fromV + (f.toV - f.fromV) * (t < 0.0 ? 0.0 : c.shape(t));
            maxErr = std::max(maxErr, std::abs(r.samples[i].values[wi] - expect) * c.pxPerUnit);
        }
        if (maxErr < f.err) {
            f.err = maxErr;
            f.shift = shift;
        }
    }
    return f;
}

bool checkCurve(Ctx& ctx, Scenario const& s, RunResult const& r, CurveSpec const& c, QString const& tag)
{
    QString const name = QStringLiteral("curve %1 %2.%3%4").arg(s.name, c.trigger, c.key, tag);
    CurveFit const f = fitCurve(s, r, c);
    if (!f.problem.isEmpty()) {
        ctx.report(name, false, f.problem);
        return false;
    }
    bool const ok = f.ok();
    // Scale curves are measured in "units" (100 = the whole press travel), so 2 % of the travel is
    // the limit however few pixels the press moves.
    QString const unit = c.unitName.isEmpty() ? QStringLiteral("px") : c.unitName;
    ctx.report(name, ok,
        QStringLiteral("%1 frames, %2 -> %3, %4 ms, max error %5 %6 (limit %7), start offset %8 ms")
            .arg(f.last - f.first + 1)
            .arg(f.fromV, 0, 'f', 3)
            .arg(f.toV, 0, 'f', 3)
            .arg(c.durationMs)
            .arg(f.err, 0, 'f', 3)
            .arg(unit)
            .arg(f.tolPx, 0, 'f', 2)
            .arg(f.shift));
    if (!ok) {
        // What the segment actually did, every watch, so a failure explains itself.
        for (int i = std::max(0, f.first - 3); i <= f.last; ++i) {
            QStringList vals;
            for (int w = 0; w < s.watches.size(); ++w)
                vals << QStringLiteral("%1=%2").arg(s.watches[w].key).arg(r.samples[i].values[w], 0, 'f', 3);
            std::cout << "  " << QString::number(r.samples[i].clockMs - f.t0, 'f', 1).toStdString() << " ms: "
                      << vals.join(QLatin1Char(' ')).toStdString() << "\n";
        }
        std::cout << std::flush;
    }
    return ok;
}

bool checkCurves(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    bool ok = true;
    if (!s.curves)
        return ok;
    for (CurveSpec const& c : s.curves())
        ok = checkCurve(ctx, s, r, c, tag) && ok;
    return ok;
}

struct Budget {
    double p50 { 0 }, p95 { 0 }, max { 0 };
    int frames { 0 };
    bool syncAlwaysSeen { true };
};

Budget budgetOf(QVector<double> v, bool syncSeen)
{
    Budget b;
    b.syncAlwaysSeen = syncSeen;
    b.frames = static_cast<int>(v.size());
    if (v.isEmpty())
        return b;
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) {
        qsizetype idx = static_cast<qsizetype>(std::ceil(p * static_cast<double>(v.size()))) - 1;
        return v[std::clamp<qsizetype>(idx, 0, v.size() - 1)];
    };
    b.p50 = pct(0.50);
    b.p95 = pct(0.95);
    b.max = v.last();
    return b;
}

bool runBudget(Ctx& ctx, Scenario const& s, QString const& tag)
{
    runScenario(ctx, s, /*realClock=*/true); // warm-up (first-use allocations, glyph caches)
    // p95 is taken over the frames where something animated (idle frames would dilute it);
    // the max covers every frame.
    QVector<double> all;
    QVector<double> moving;
    bool syncSeen = true;
    Sample worst;
    int worstRun = -1;
    for (int run = 0; run < kBudgetRuns; ++run) {
        RunResult const r = runScenario(ctx, s, /*realClock=*/true);
        for (Sample const& smp : r.samples) {
            all.append(smp.guiMs);
            if (smp.animating)
                moving.append(smp.guiMs);
            syncSeen = syncSeen && smp.syncSeen;
            if (worstRun < 0 || smp.guiMs > worst.guiMs) {
                worst = smp;
                worstRun = run;
            }
        }
    }
    Budget const b = budgetOf(all, syncSeen);
    Budget const m = budgetOf(moving, syncSeen);
    bool const ok = m.frames > 0 && m.p95 <= kBudgetP95Ms && b.max <= kBudgetMaxMs;
    ctx.report(QStringLiteral("budget %1%2").arg(s.name, tag), ok,
        QStringLiteral("%1 frames x %2 runs, %3 animating: p50 %4 ms, p95 %5 ms over animating frames; max %6 ms over all (limits p95 %7, max %8)%9")
            .arg(b.frames / kBudgetRuns)
            .arg(kBudgetRuns)
            .arg(m.frames / kBudgetRuns)
            .arg(m.p50, 0, 'f', 3)
            .arg(m.p95, 0, 'f', 3)
            .arg(b.max, 0, 'f', 3)
            .arg(kBudgetP95Ms, 0, 'f', 1)
            .arg(kBudgetMaxMs, 0, 'f', 1)
            .arg(b.syncAlwaysSeen ? QString() : QStringLiteral("; some frames had no afterSynchronizing, counted to grab end")));
    if (worstRun >= 0) {
        std::cout << "  slowest frame: run " << (worstRun + 1) << ", frame " << worst.frame << ", "
                  << QString::number(worst.sinceTriggerMs, 'f', 1).toStdString() << " ms after '"
                  << worst.lastTrigger.toStdString() << "': " << QString::number(worst.guiMs, 'f', 3).toStdString() << " ms\n"
                  << std::flush;
    }
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Token checks (§4, §4.1)

struct LevelExpect {
    QString level;
    int release;
    double releaseResp, releaseZeta;
    int pop;
    double popResp, popZeta;
    int reveal;
    double revealResp, revealZeta;
    QVariantList iconPop;
    double jumpScale;
    int revealMarginPx;
};

QList<LevelExpect> levelTable()
{
    return {
        { QStringLiteral("none"), 297, 0.22, 1.0, 378, 0.28, 1.0, 243, 0.18, 1.0, { 0.22, 1.0, 0.36, 1.0, 1.0, 1.0 }, 1.03, 0 },
        { QStringLiteral("subtle"), 518, 0.28, 0.55, 477, 0.32, 0.70, 268, 0.20, 0.80, { 0.34, 1.56, 0.64, 1.0, 1.0, 1.0 }, 1.04, 8 },
        { QStringLiteral("playful"), 716, 0.32, 0.45, 666, 0.36, 0.55, 320, 0.22, 0.72, { 0.34, 1.75, 0.64, 1.0, 1.0, 1.0 }, 1.07, 14 },
    };
}

bool sameList(QVariantList const& a, QVariantList const& b)
{
    if (a.size() != b.size())
        return false;
    for (qsizetype i = 0; i < a.size(); ++i) {
        if (std::abs(a[i].toDouble() - b[i].toDouble()) > 1e-9)
            return false;
    }
    return true;
}

// The BezierSpline must follow the spring it stands for within 0.5 % of the travel.
bool splineMatchesSpring(QVariantList const& pts, double response, double zeta, double durationMs, double* maxErrOut)
{
    if (pts.size() < 6 || pts.size() % 6 != 0)
        return false;
    QEasingCurve const curve = splineEasing(pts);
    double maxErr = 0.0;
    for (int i = 0; i <= 400; ++i) {
        double const u = i / 400.0;
        maxErr = std::max(maxErr, std::abs(curve.valueForProgress(u) - springAt(response, zeta, u * durationMs / 1000.0)));
    }
    if (maxErrOut)
        *maxErrOut = maxErr;
    return maxErr <= 0.005;
}

void checkTokens(Ctx& ctx)
{
    RavelConfig* cfg = ctx.config;
    cfg->setMotionMode(QStringLiteral("full"));
    pump();

    ctx.report(QStringLiteral("tokens docked sidebar"),
        ctx.motionNumber("sidebarDock") == 160 && ctx.motionNumber("sidebarCollapse") == 160
            && ctx.motionNumber("sidebarExpand") == 160 && ctx.motionNumber("sidebarHide") == 110
            && sameList(ctx.motionList("slideCurve"), { 0.25, 1.0, 0.5, 1.0, 1.0, 1.0 })
            && sameList(ctx.motionList("hideCurve"), { 0.14, 0.0, 0.53, 1.0, 1.0, 1.0 }),
        QStringLiteral("dock 160 ms on [0.25, 1, 0.5, 1], hover hide 110 ms on [0.14, 0, 0.53, 1]"));

    double errPress = 0, errPager = 0;
    bool const nonBouncy = ctx.motionNumber("springPress") == 162 && ctx.motionNumber("springPager") == 277
        && splineMatchesSpring(ctx.motionList("criticalCurve"), 0.12, 1.0, 162, &errPress)
        && splineMatchesSpring(ctx.motionList("criticalCurve"), 0.205, 1.0, 277, &errPager);
    ctx.report(QStringLiteral("tokens springPress / springPager"), nonBouncy,
        QStringLiteral("criticalCurve error %1 / %2").arg(errPress, 0, 'f', 4).arg(errPager, 0, 'f', 4));

    for (LevelExpect const& e : levelTable()) {
        cfg->setMotionBounce(e.level); // live: no restart, no reload
        pump();
        QVariantMap const set = ctx.bounceSet();
        double eRel = 0, ePop = 0, eRev = 0;
        bool const durations = ctx.motionNumber("springRelease") == e.release
            && ctx.motionNumber("springPop") == e.pop
            && ctx.motionNumber("springReveal") == e.reveal;
        bool const shapes = splineMatchesSpring(ctx.motionList("springReleaseCurve"), e.releaseResp, e.releaseZeta, e.release, &eRel)
            && splineMatchesSpring(ctx.motionList("springPopCurve"), e.popResp, e.popZeta, e.pop, &ePop)
            && splineMatchesSpring(ctx.motionList("springRevealCurve"), e.revealResp, e.revealZeta, e.reveal, &eRev);
        QVariantList const relSpring = set.value(QStringLiteral("releaseSpring")).toList();
        QVariantList const popSpring = set.value(QStringLiteral("popSpring")).toList();
        QVariantList const revSpring = set.value(QStringLiteral("revealSpring")).toList();
        bool const physics = sameList(relSpring, { e.releaseResp, e.releaseZeta })
            && sameList(popSpring, { e.popResp, e.popZeta })
            && sameList(revSpring, { e.revealResp, e.revealZeta });
        bool const extras = sameList(ctx.motionList("popCurve"), e.iconPop)
            && std::abs(ctx.motionNumber("jumpScale") - e.jumpScale) < 1e-9
            && ctx.motionNumber("revealMarginPx") == e.revealMarginPx
            && ctx.motionValue("bounce").toString() == e.level
            && ctx.motionValue("bounceOvershoots").toBool() == (e.level != QStringLiteral("none"));
        ctx.report(QStringLiteral("tokens bounce=%1 (switched live)").arg(e.level), durations && shapes && physics && extras,
            QStringLiteral("release %1 / pop %2 / reveal %3 ms; spline errors %4 / %5 / %6; popCurve, jumpScale %7, margin %8 px")
                .arg(e.release)
                .arg(e.pop)
                .arg(e.reveal)
                .arg(eRel, 0, 'f', 4)
                .arg(ePop, 0, 'f', 4)
                .arg(eRev, 0, 'f', 4)
                .arg(e.jumpScale)
                .arg(e.revealMarginPx));
    }
    cfg->setMotionBounce(QStringLiteral("subtle"));

    // Never-bouncing tokens don't depend on Bounce.
    cfg->setMotionBounce(QStringLiteral("playful"));
    pump();
    bool const stable = ctx.motionNumber("sidebarDock") == 160 && ctx.motionNumber("pillGlide") == 165
        && ctx.motionNumber("listMove") == 220 && ctx.motionNumber("springPager") == 277;
    cfg->setMotionBounce(QStringLiteral("subtle"));
    pump();
    ctx.report(QStringLiteral("tokens glides and fades ignore Bounce"), stable);

    // RAV-53 items 1 and 2.
    bool const rowTokens = ctx.motionNumber("pillGlide") == 165 && ctx.motionNumber("pillFade") == 120
        && std::abs(ctx.motionNumber("pressScaleRow") - 0.985) < 1e-9 && std::abs(ctx.motionNumber("pressScaleControl") - 0.97) < 1e-9
        && sameList(ctx.motionList("emilEaseOut"), { 0.22, 1.0, 0.36, 1.0, 1.0, 1.0 });
    ctx.report(QStringLiteral("tokens active pill and press"), rowTokens,
        QStringLiteral("pill glide 165 ms emil, pill fade 120 ms, press rows 0.985 / tiles 0.97 on springPress, release on springRelease"));

    // Modes: ms() and fade().
    struct ModeExpect {
        QString mode;
        int ms200, fade100, fade200, springPop;
        bool reduced, fades;
    };
    for (ModeExpect const& m : QList<ModeExpect> {
             { QStringLiteral("full"), 200, 100, 200, 477, false, true },
             { QStringLiteral("reduced"), 0, 100, 150, 0, true, true },
             { QStringLiteral("off"), 0, 0, 0, 0, true, false },
         }) {
        cfg->setMotionMode(m.mode);
        pump();
        bool const ok = ctx.motionValue("mode").toString() == m.mode
            && ctx.callMotion("ms", 200).toInt() == m.ms200
            && ctx.callMotion("fade", 100).toInt() == m.fade100
            && ctx.callMotion("fade", 200).toInt() == m.fade200
            && ctx.motionNumber("springPop") == m.springPop
            && ctx.motionValue("reducedMotion").toBool() == m.reduced
            && ctx.motionValue("fadesAllowed").toBool() == m.fades;
        ctx.report(QStringLiteral("tokens mode=%1").arg(m.mode), ok,
            QStringLiteral("ms(200) %1, fade(100) %2, fade(200) %3, springPop %4")
                .arg(ctx.callMotion("ms", 200).toInt())
                .arg(ctx.callMotion("fade", 100).toInt())
                .arg(ctx.callMotion("fade", 200).toInt())
                .arg(ctx.motionNumber("springPop")));
    }

    // System follows the desktop, live.
    std::optional<bool> const desktopBefore = cfg->osAnimationsEnabled();
    cfg->setMotionMode(QStringLiteral("system"));
    cfg->setOsAnimationsEnabled(false);
    pump();
    bool const sysReduced = ctx.motionValue("mode").toString() == QStringLiteral("reduced") && ctx.motionValue("reducedMotion").toBool();
    cfg->setOsAnimationsEnabled(true);
    pump();
    bool const sysFull = ctx.motionValue("mode").toString() == QStringLiteral("full") && !ctx.motionValue("reducedMotion").toBool();
    cfg->setOsAnimationsEnabled(std::nullopt);
    pump();
    bool const sysUnknown = ctx.motionValue("mode").toString() == QStringLiteral("full");
    cfg->setOsAnimationsEnabled(desktopBefore);
    ctx.report(QStringLiteral("mode=system follows the desktop live"), sysReduced && sysFull && sysUnknown,
        QStringLiteral("desktop off -> reduced, on -> full, unknown -> full"));
    cfg->setMotionMode(QStringLiteral("full"));
    pump();
}

void checkRowsReducedAndOff(Ctx& ctx, QString const& mode);
void checkListReducedAndOff(Ctx& ctx, QString const& mode);

// Reduced: fades only, nothing moves or scales. Off: everything instant.
void checkReducedAndOff(Ctx& ctx)
{
    for (QString const& mode : { QStringLiteral("reduced"), QStringLiteral("off") }) {
        ctx.config->setMotionMode(mode);
        pump();
        bool const reduced = mode == QStringLiteral("reduced");

        // Docked sidebar and page edge jump.
        {
            Scenario const s = makeScenario(ctx, QStringLiteral("sidebar-dock"));
            RunResult const r = runScenario(ctx, s, false);
            int const wi = watchIndex(s, QStringLiteral("canvasX"));
            bool jumps = !r.samples.isEmpty();
            for (QString const& trig : { QStringLiteral("collapse"), QStringLiteral("expand") }) {
                int const idx = r.triggerIndex.value(trig, -1);
                if (idx < 0) {
                    jumps = false;
                    continue;
                }
                double const end = r.samples.last().values[wi];
                int const expandIdx = r.triggerIndex.value(QStringLiteral("expand"), -1);
                if (trig == QStringLiteral("collapse") && expandIdx < 1) {
                    jumps = false;
                    continue;
                }
                double const settled = trig == QStringLiteral("collapse") ? r.samples[expandIdx - 1].values[wi] : end;
                jumps = jumps && std::abs(r.samples[idx].values[wi] - settled) < 0.5;
            }
            ctx.report(QStringLiteral("%1: docked sidebar and page edge jump").arg(mode), jumps);
        }

        // Hover sidebar: lands at once; Reduced fades the card (120 ms), Off shows it at once.
        {
            Scenario const s = makeScenario(ctx, QStringLiteral("sidebar-reveal"));
            QObject* host = ctx.chromeHost();
            QQuickItem* sidebar = ctx.item(QStringLiteral("sidebarContainer"));
            QObject* fadeAnim = ctx.root->findChild<QObject*>(QStringLiteral("sidebarOpacityAnim"));
            parkPointer(ctx.window);
            if (s.setup)
                s.setup();
            pump();
            invoke(ctx.root, "openSidebarPeek", false);
            pump();
            double const x = sidebar ? sidebar->x() : -1;
            bool const fading = fadeAnim && fadeAnim->property("running").toBool();
            bool const landed = std::abs(x - (sidebar ? sidebar->property("peekInset").toDouble() : 6.0)) < 0.5;
            bool const okOpen = landed && (reduced ? fading : (!fading && sidebar && sidebar->opacity() > 0.99));
            for (int i = 0; i < 30; ++i)
                renderFrame(ctx.window, ctx.driver);
            invoke(ctx.root, "dismissSidebarPeek");
            pump();
            double const xOut = sidebar ? sidebar->x() : -1;
            bool const fadingOut = fadeAnim && fadeAnim->property("running").toBool();
            // Reduced: the card stays put while it fades; Off: gone at once.
            bool const okClose = reduced ? (fadingOut && std::abs(xOut - x) < 0.5)
                                         : (host && !host->property("peekSurfaceVisible").toBool());
            for (int i = 0; i < 30; ++i)
                renderFrame(ctx.window, ctx.driver);
            bool const gone = host && !host->property("peekSurfaceVisible").toBool() && !host->property("sidebarPeeking").toBool();
            double const opacityAfter = sidebar ? sidebar->opacity() : -1;
            QString const stateAfter = host
                ? QStringLiteral("stillFading=%1 peekAnimating=%2 peekSurfaceVisible=%3 sidebarPeeking=%4 transition=%5")
                      .arg(fadeAnim && fadeAnim->property("running").toBool())
                      .arg(host->property("peekAnimating").toBool())
                      .arg(host->property("peekSurfaceVisible").toBool())
                      .arg(host->property("sidebarPeeking").toBool())
                      .arg(host->property("lastSidebarTransition").toInt())
                : QString();
            if (s.teardown)
                s.teardown();
            pump();
            ctx.report(QStringLiteral("%1: hover sidebar %2").arg(mode, reduced ? QStringLiteral("fades 120 ms in place") : QStringLiteral("is instant")),
                okOpen && okClose && gone,
                QStringLiteral("x at open %1, fading in %2, x while closing %3, fading out %4, gone after %5 ms %6 (opacity %7; %8)")
                    .arg(x)
                    .arg(fading)
                    .arg(xOut)
                    .arg(fadingOut)
                    .arg(qRound(30 * kFrameMs))
                    .arg(gone)
                    .arg(opacityAfter)
                    .arg(stateAfter));
        }

        // Toast: never moves or scales; Reduced fades, Off is instant.
        {
            Scenario const s = makeScenario(ctx, QStringLiteral("toast"));
            RunResult const r = runScenario(ctx, s, false);
            bool still = !r.samples.isEmpty();
            for (Sample const& smp : r.samples)
                still = still && std::abs(smp.values[0]) < 1e-6 && std::abs(smp.values[1] - 1.0) < 1e-6;
            ctx.report(QStringLiteral("%1: toast fades without moving or scaling").arg(mode), still);
        }

        // RAV-53 items 1 and 2.
        checkRowsReducedAndOff(ctx, mode);
        checkListReducedAndOff(ctx, mode);
    }
    ctx.config->setMotionMode(QStringLiteral("full"));
    pump();
}

// The repeated toast's jump peaks at Motion.jumpScale (and None never dips below 1).
void checkToastJump(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const first = r.triggerIndex.value(QStringLiteral("repeat"), -1);
    int const end = r.triggerIndex.value(QStringLiteral("leave"), static_cast<int>(r.samples.size()));
    int const wi = watchIndex(s, QStringLiteral("cardScale"));
    if (first < 0 || wi < 0) {
        ctx.report(QStringLiteral("toast jump%1").arg(tag), false, QStringLiteral("no repeat traced"));
        return;
    }
    double peak = 0.0, low = 9.0;
    for (int i = first; i < end; ++i) {
        peak = std::max(peak, r.samples[i].values[wi]);
        low = std::min(low, r.samples[i].values[wi]);
    }
    double const want = ctx.motionNumber("jumpScale");
    bool const overshoots = ctx.motionValue("bounceOvershoots").toBool();
    bool const ok = std::abs(peak - want) <= 0.004 && std::abs(r.samples[end - 1].values[wi] - 1.0) < 0.002
        && (overshoots || low >= 1.0 - 1e-6);
    ctx.report(QStringLiteral("toast jump%1").arg(tag), ok,
        QStringLiteral("peak %1 (jumpScale %2), lowest %3").arg(peak, 0, 'f', 4).arg(want).arg(low, 0, 'f', 4));
}

// The toast's glass and shadow are up for the whole fade-in (from its first frame), not popped in
// when the opacity animation ends.
void checkToastGlass(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const first = r.triggerIndex.value(QStringLiteral("arrive"), -1);
    int const wi = watchIndex(s, QStringLiteral("glassVisible"));
    if (first < 0 || wi < 0) {
        ctx.report(QStringLiteral("toast glass during fade-in%1").arg(tag), false, QStringLiteral("no arrival traced"));
        return;
    }
    int frames = 0;
    bool ok = true;
    for (int i = first; i < r.samples.size() && r.samples[i].clockMs - r.triggerClock.value(QStringLiteral("arrive")) <= 120.0; ++i) {
        ok = ok && r.samples[i].values[wi] > 0.5;
        ++frames;
    }
    ctx.report(QStringLiteral("toast glass during fade-in%1").arg(tag), ok && frames > 0,
        QStringLiteral("frosted card and shadow visible on all %1 frames of the first 120 ms").arg(frames));
}

// ---------------------------------------------------------------------------------------------
// RAV-53 items 1 and 2: the active pill and the press springs

void setTrace(Ctx& ctx, bool on)
{
    ctx.motion->setProperty("traceAnimators", on);
    pump();
}

// The sample just before `label`'s next trigger (or the last sample): where things settled.
int settledIndex(RunResult const& r, QString const& label)
{
    int const first = r.triggerIndex.value(label, -1);
    if (first < 0)
        return -1;
    int i = first;
    while (i + 1 < r.samples.size() && r.samples[i + 1].triggers.isEmpty())
        ++i;
    return i;
}

// Every glide ends with the pill exactly on the active row (offset 0).
void checkPillLands(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const wy = watchIndex(s, QStringLiteral("pillY"));
    int const wr = watchIndex(s, QStringLiteral("activeRowY"));
    int const wo = watchIndex(s, QStringLiteral("pillOffset"));
    int const wa = watchIndex(s, QStringLiteral("pillOpacity"));
    bool ok = !s.steps.isEmpty();
    QStringList detail;
    for (Step const& st : s.steps) {
        int const i = settledIndex(r, st.label);
        if (i < 0) {
            ok = false;
            detail << QStringLiteral("%1: not traced").arg(st.label);
            continue;
        }
        Sample const& smp = r.samples[i];
        bool const lands = std::abs(smp.values[wy] - smp.values[wr]) < 0.5 && std::abs(smp.values[wo]) < 0.01
            && smp.values[wa] > 0.999;
        ok = ok && lands;
        detail << QStringLiteral("%1: pill %2 / row %3").arg(st.label).arg(smp.values[wy], 0, 'f', 2).arg(smp.values[wr], 0, 'f', 2);
    }
    ctx.report(QStringLiteral("%1 pill lands on the active row%2").arg(s.name, tag), ok, detail.join(QStringLiteral("; ")));
}

// pill-glide-move: the rows really moved while the pill glided (so the curve check above proves
// the relative glide), and the pill still landed on the moved row.
void checkPillFollowsListMove(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    QString const label = QStringLiteral("pick t5 + tab opens above");
    int const wr = watchIndex(s, QStringLiteral("activeRowY"));
    int const first = r.triggerIndex.value(label, -1);
    int const last = settledIndex(r, label);
    if (first < 0 || last < 0) {
        ctx.report(QStringLiteral("pill-glide-move rows move during the glide%1").arg(tag), false, QStringLiteral("not traced"));
        return;
    }
    // The ListView shows the moved row at its new y for one sample, then its displaced transition
    // takes it back and animates it; so look at the samples after the first.
    double const glideMs = ctx.motionNumber("pillGlide");
    double const t0 = r.triggerClock.value(label);
    double lo = 1e9, hi = -1e9;
    int inGlide = 0;
    for (int i = first + 1; i <= last; ++i) {
        if (r.samples[i].clockMs - t0 > glideMs)
            break;
        lo = std::min(lo, r.samples[i].values[wr]);
        hi = std::max(hi, r.samples[i].values[wr]);
        ++inGlide;
    }
    QQuickItem* row = ctx.rowFor(ctx.rowTabs.value(4));
    double const pitch = row ? row->height() : 34.0;
    bool const moved = inGlide > 2 && (hi - lo) >= pitch * 0.5;
    ctx.report(QStringLiteral("pill-glide-move rows move during the glide%1").arg(tag), moved,
        QStringLiteral("t5 row moved from %1 to %2 during the %3 ms glide (%4 frames)").arg(lo, 0, 'f', 1).arg(hi, 0, 'f', 1).arg(glideMs).arg(inGlide));
}

// row-press: each press opens its tab on the press (before the release), the pill comes back at t2
// without a flight, and the pressed fill shows while held.
void checkRowPressBehaviour(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const wt = watchIndex(s, QStringLiteral("activeTab"));
    struct Expect {
        QString label;
        int tab;
    };
    bool onPress = true;
    QStringList detail;
    for (Expect const& e : QList<Expect> { { QStringLiteral("press t3"), ctx.rowTabs.value(2) },
             { QStringLiteral("press e1"), ctx.essentialTab }, { QStringLiteral("press t2"), ctx.rowTabs.value(1) } }) {
        int const got = static_cast<int>(r.valuesAfter.value(e.label).value(wt, -1));
        onPress = onPress && got == e.tab;
        detail << QStringLiteral("%1 -> %2").arg(e.label).arg(got == e.tab ? QStringLiteral("open") : QStringLiteral("not open"));
    }
    ctx.report(QStringLiteral("row-press opens the tab on the press%1").arg(tag), onPress, detail.join(QStringLiteral(", ")));

    // t2: the pill was hidden (the Essential was active), so it appears at t2, it doesn't fly there.
    int const wy = watchIndex(s, QStringLiteral("pillY"));
    int const w2 = watchIndex(s, QStringLiteral("t2RowY"));
    QVector<double> const after = r.valuesAfter.value(QStringLiteral("press t2"));
    bool const snapped = !after.isEmpty() && std::abs(after.value(wy) - after.value(w2)) < 0.5;
    ctx.report(QStringLiteral("row-press pill fades in at t2 without a flight%1").arg(tag), snapped,
        QStringLiteral("pill y %1, t2 row y %2").arg(after.value(wy), 0, 'f', 2).arg(after.value(w2), 0, 'f', 2));

    // Pressed fill while held (every mode).
    int const wf = watchIndex(s, QStringLiteral("t3Fill"));
    int const we = watchIndex(s, QStringLiteral("e1Pressed"));
    auto heldAll = [&](QString const& down, QString const& up, int w, double over) {
        int const a = r.triggerIndex.value(down, -1);
        int const b = r.triggerIndex.value(up, -1);
        if (a < 0 || b <= a)
            return false;
        for (int i = a; i < b; ++i) {
            if (r.samples[i].values[w] <= over)
                return false;
        }
        return true;
    };
    bool const fills = heldAll(QStringLiteral("press t3"), QStringLiteral("release t3"), wf, 0.0)
        && heldAll(QStringLiteral("press e1"), QStringLiteral("release e1"), we, 0.5);
    ctx.report(QStringLiteral("row-press pressed fill shows while held%1").arg(tag), fills);
}

// The press springs on their real ScaleAnimators (no trace twin): a held press settles at exactly
// Motion.pressScaleRow once the Animator finishes and writes back, and the release lands on 1.
// Also the pointer rules: releasing outside the row cancels only the visual press; a press that
// becomes a drag keeps the tab it opened and springs back at once; a Ctrl press waits for release.
void checkPressRules(Ctx& ctx)
{
    ensureRowFixture(ctx);
    setTrace(ctx, false);
    QQuickWindow* w = ctx.window;
    TabManager* tabs = ctx.tabs;
    QList<int> const t = ctx.rowTabs;
    auto frames = [&](int n) {
        for (int i = 0; i < n; ++i)
            renderFrame(w, ctx.driver);
    };
    tabs->activateTab(t[0]);
    parkPointer(w);
    settleFrames(ctx, 40);

    // Real Animator: settles at 0.985 while held, back to 1 after the release.
    {
        QQuickItem* row = ctx.rowFor(t[3]);
        QPointF const pt = centerOf(row);
        sendMouse(w, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
        pump();
        bool const openNow = tabs->activeTabId() == t[3];
        frames(40); // 333 ms > springPress
        double const held = row ? row->scale() : -1;
        QQuickItem* p = ctx.pill();
        double const pillHeld = p ? p->scale() : -1;
        sendMouse(w, QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
        parkPointer(w);
        frames(110); // > springRelease at every level
        double const back = row ? row->scale() : -1;
        double const want = ctx.motionNumber("pressScaleRow");
        ctx.report(QStringLiteral("press spring on its ScaleAnimator lands"),
            openNow && std::abs(held - want) < 1e-6 && std::abs(pillHeld - want) < 1e-6 && std::abs(back - 1.0) < 1e-6,
            QStringLiteral("open on press %1; held row %2, pill %3 (pressScaleRow %4); after release %5")
                .arg(openNow).arg(held, 0, 'f', 4).arg(pillHeld, 0, 'f', 4).arg(want).arg(back, 0, 'f', 4));
    }

    // Release outside: the tab stays open (it opened on the press), the row springs back.
    {
        tabs->activateTab(t[0]);
        settleFrames(ctx, 30);
        QQuickItem* row = ctx.rowFor(t[4]);
        QPointF const pt = centerOf(row);
        QPointF const outside(w->width() - 40.0, w->height() / 2.0);
        sendMouse(w, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
        pump();
        frames(10);
        bool const pressedNow = row && row->property("pressVisual").toBool();
        sendMouse(w, QEvent::MouseButtonRelease, outside, Qt::LeftButton, Qt::NoButton);
        pump();
        bool const released = row && !row->property("pressVisual").toBool();
        frames(110);
        QQuickItem* sidebar = ctx.item(QStringLiteral("sidebar"));
        bool const noDrag = !sidebar || !sidebar->property("dragActive").toBool();
        bool const ok = pressedNow && released && tabs->activeTabId() == t[4] && row && std::abs(row->scale() - 1.0) < 1e-6 && noDrag;
        ctx.report(QStringLiteral("release outside the row cancels only the visual press"), ok,
            QStringLiteral("pressed %1, released %2, active is t5 %3, scale %4, no drag %5")
                .arg(pressedNow).arg(released).arg(tabs->activeTabId() == t[4]).arg(row ? row->scale() : -1).arg(noDrag));
        parkPointer(w);
    }

    // A press that becomes a drag: the tab it opened stays open; the row springs back at once.
    {
        tabs->activateTab(t[0]);
        settleFrames(ctx, 30);
        QQuickItem* sidebar = ctx.item(QStringLiteral("sidebar"));
        QQuickItem* row = ctx.rowFor(t[5]);
        QPointF const p0 = centerOf(row);
        QPointF const p1(p0.x(), p0.y() + 42.0);
        sendMouse(w, QEvent::MouseButtonPress, p0, Qt::LeftButton, Qt::LeftButton);
        pump();
        frames(6);
        sendMouse(w, QEvent::MouseMove, p1, Qt::NoButton, Qt::LeftButton);
        pump();
        bool const dragging = sidebar && sidebar->property("dragActive").toBool();
        bool const springsBack = row && !row->property("pressVisual").toBool();
        bool const stillOpen = tabs->activeTabId() == t[5];
        // Drop it back where it started (cancels nothing else).
        sendMouse(w, QEvent::MouseMove, p0, Qt::NoButton, Qt::LeftButton);
        pump();
        sendMouse(w, QEvent::MouseButtonRelease, p0, Qt::LeftButton, Qt::NoButton);
        pump();
        frames(110);
        bool const ended = !sidebar || !sidebar->property("dragActive").toBool();
        QQuickItem* rowAfter = ctx.rowFor(t[5]);
        bool const ok = dragging && springsBack && stillOpen && ended && tabs->activeTabId() == t[5]
            && rowAfter && std::abs(rowAfter->scale() - 1.0) < 1e-6;
        ctx.report(QStringLiteral("press that becomes a drag keeps its tab open and springs back"), ok,
            QStringLiteral("drag started %1, press released at drag start %2, t6 open during drag %3, drag ended %4, t6 open after %5")
                .arg(dragging).arg(springsBack).arg(stillOpen).arg(ended).arg(tabs->activeTabId() == t[5]));
        parkPointer(w);
    }

    // Ctrl press: nothing opens until the release.
    {
        tabs->activateTab(t[0]);
        settleFrames(ctx, 30);
        QQuickItem* row = ctx.rowFor(t[1]);
        QPointF const pt = centerOf(row);
        sendMouse(w, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier);
        pump();
        bool const notYet = tabs->activeTabId() == t[0];
        sendMouse(w, QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton, Qt::ControlModifier);
        pump();
        bool const onRelease = tabs->activeTabId() == t[1];
        frames(110);
        ctx.report(QStringLiteral("Ctrl press acts on release"), notYet && onRelease,
            QStringLiteral("t1 still open while held %1, t2 open after release %2").arg(notYet).arg(onRelease));
        parkPointer(w);
    }

    tabs->activateTab(t[0]);
    settleFrames(ctx, 40);
}

// Finds an item by objectName in the visual tree (Repeater delegates aren't QObject children).
QQuickItem* findInTree(QQuickItem* root, QString const& name)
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

// Must-fix from the 1b review: in the hover sidebar, the press opens the tab but the card stays
// (the page's focus, and with it the dismissal, waits for the release), so a press can become a
// drag that completes; a plain click still dismisses the card, on its release.
void checkPeekPress(Ctx& ctx)
{
    ensureRowFixture(ctx);
    QQuickWindow* w = ctx.window;
    TabManager* tabs = ctx.tabs;
    QList<int> const t = ctx.rowTabs;
    QObject* host = ctx.chromeHost();
    QQuickItem* sidebar = ctx.item(QStringLiteral("sidebar"));
    QQuickItem* list = ctx.sidebarList();
    QObject* model = list ? list->findChild<QObject*>(QStringLiteral("sidebarListModel")) : nullptr;
    auto frames = [&](int n) {
        for (int i = 0; i < n; ++i)
            renderFrame(w, ctx.driver);
    };
    auto peeking = [host]() { return host && host->property("sidebarPeeking").toBool(); };
    auto rowIndex = [model](int id) {
        int idx = -1;
        if (model)
            QMetaObject::invokeMethod(model, "rowIndexForTab", Q_RETURN_ARG(int, idx), Q_ARG(int, id));
        return idx;
    };
    if (!host || !sidebar || !list || !model) {
        ctx.report(QStringLiteral("hover sidebar: press and drag keep the card"), false, QStringLiteral("shell objects missing"));
        return;
    }
    tabs->activateTab(t[0]);
    settleFrames(ctx, 30);
    invoke(host, "setSidebarCollapsedTransient", true);
    ctx.config->setSidebarCollapsed(true);
    invoke(host, "dismissSidebarPeek");
    frames(40);
    invoke(ctx.root, "openSidebarPeek", false);
    frames(60);
    bool const open0 = peeking();

    // Press on t6: it opens on the press; the card stays, and a dismissal asked for while the
    // press is held is refused.
    QQuickItem* row = ctx.rowFor(t[5]);
    QPointF const p0 = centerOf(row);
    sendMouse(w, QEvent::MouseMove, p0, Qt::NoButton, Qt::NoButton);
    pump();
    sendMouse(w, QEvent::MouseButtonPress, p0, Qt::LeftButton, Qt::LeftButton);
    pump();
    frames(24); // > the 110 ms hide
    bool const opened = tabs->activeTabId() == t[5];
    bool const stays = peeking();
    bool const held = host->property("sidebarPointerHeld").toBool();
    invoke(host, "dismissSidebarPeek");
    frames(24);
    bool const refused = peeking();
    ctx.report(QStringLiteral("hover sidebar: a press opens the tab and the card stays"), open0 && opened && stays && held && refused,
        QStringLiteral("card open before %1, t6 open on press %2, card after press %3, press seen held %4, dismissal refused while held %5")
            .arg(open0).arg(opened).arg(stays).arg(held).arg(refused));

    // Drag it above t2 and drop: the drag runs with the card up and the reorder lands.
    QQuickItem* target = ctx.rowFor(t[1]);
    QPointF const p1 = target ? target->mapToScene(QPointF(target->width() / 2.0, target->height() * 0.2)) : p0;
    QPointF const pStart(p0.x(), p0.y() - 12.0);
    sendMouse(w, QEvent::MouseMove, pStart, Qt::NoButton, Qt::LeftButton);
    pump();
    for (int i = 1; i <= 8; ++i) {
        QPointF const pi = pStart + (p1 - pStart) * (i / 8.0);
        sendMouse(w, QEvent::MouseMove, pi, Qt::NoButton, Qt::LeftButton);
        pump();
        frames(2);
    }
    bool const dragging = sidebar->property("dragActive").toBool();
    bool const upDuringDrag = peeking();
    sendMouse(w, QEvent::MouseButtonRelease, p1, Qt::LeftButton, Qt::NoButton);
    pump();
    sendMouse(w, QEvent::MouseMove, p1, Qt::NoButton, Qt::NoButton); // the pointer is still on the card
    pump();
    frames(40);
    int const i6 = rowIndex(t[5]);
    int const i2 = rowIndex(t[1]);
    bool const reordered = i6 >= 0 && i2 >= 0 && i6 < i2;
    bool const dragEnded = !sidebar->property("dragActive").toBool();
    bool const upAfterDrop = peeking();
    ctx.report(QStringLiteral("hover sidebar: a press that becomes a drag keeps the card and completes the reorder"),
        dragging && upDuringDrag && dragEnded && reordered && upAfterDrop && tabs->activeTabId() == t[5],
        QStringLiteral("drag active %1, card during drag %2, drag ended %3, t6 now above t2 %4 (rows %5 / %6), card after drop %7, t6 open %8")
            .arg(dragging).arg(upDuringDrag).arg(dragEnded).arg(reordered).arg(i6).arg(i2).arg(upAfterDrop).arg(tabs->activeTabId() == t[5]));
    tabs->reorderTabRelative(t[5], t[4], true); // put t6 back after t5
    settleFrames(ctx, 30);
    frames(40); // lay the rows out again (and let them finish moving) before aiming at one

    // A plain click: opens on the press, and the card goes on the release.
    QQuickItem* row4 = ctx.rowFor(t[3]);
    QPointF const p4 = centerOf(row4);
    sendMouse(w, QEvent::MouseMove, p4, Qt::NoButton, Qt::NoButton);
    pump();
    sendMouse(w, QEvent::MouseButtonPress, p4, Qt::LeftButton, Qt::LeftButton);
    pump();
    frames(6);
    bool const upWhileHeld = peeking();
    sendMouse(w, QEvent::MouseButtonRelease, p4, Qt::LeftButton, Qt::NoButton);
    pump();
    frames(40);
    bool const gone = !peeking();
    ctx.report(QStringLiteral("hover sidebar: a plain click dismisses the card on its release"),
        upWhileHeld && gone && tabs->activeTabId() == t[3],
        QStringLiteral("card while held %1, gone after release %2, t4 open %3").arg(upWhileHeld).arg(gone).arg(tabs->activeTabId() == t[3]));

    parkPointer(w);
    invoke(host, "dismissSidebarPeek");
    invoke(host, "setSidebarCollapsedTransient", false);
    ctx.config->setSidebarCollapsed(false);
    frames(60);
    tabs->activateTab(t[0]);
    settleFrames(ctx, 40);
}

// The open-on-press cases the review asked to protect: what opens on the press, what waits for
// the release, and the pill on a Space switch.
void checkPressCases(Ctx& ctx)
{
    ensureRowFixture(ctx);
    QQuickWindow* w = ctx.window;
    TabManager* tabs = ctx.tabs;
    QList<int> const t = ctx.rowTabs;
    QObject* host = ctx.chromeHost();
    QQuickItem* list = ctx.sidebarList();
    QObject* stackPopover = ctx.root->findChild<QObject*>(QStringLiteral("stackPopover"));
    auto frames = [&](int n) {
        for (int i = 0; i < n; ++i)
            renderFrame(w, ctx.driver);
    };
    auto popoverOpen = [stackPopover]() { return stackPopover && stackPopover->property("visible").toBool(); };
    auto press = [w](QPointF pt, Qt::MouseButton b = Qt::LeftButton) {
        sendMouse(w, QEvent::MouseButtonPress, pt, b, b);
        pump();
    };
    auto release = [w](QPointF pt, Qt::MouseButton b = Qt::LeftButton) {
        sendMouse(w, QEvent::MouseButtonRelease, pt, b, Qt::NoButton);
        pump();
    };
    // Rendering lets the ListView make delegates for tabs just created (it lays out on polish).
    auto home = [&]() {
        parkPointer(w);
        tabs->activateTab(t[0]);
        settleFrames(ctx, 30);
        frames(6);
    };
    auto rowOf = [&ctx](QList<int> ids) -> QQuickItem* {
        for (int id : ids) {
            if (QQuickItem* r = ctx.rowFor(id))
                return r;
        }
        return nullptr;
    };
    auto exists = [tabs](int id) {
        for (TabEntry const& e : tabs->tabs())
            if (e.id == id)
                return true;
        return false;
    };

    // Middle press: no switch; it closes the tab on the release, as before.
    {
        int const x = tabs->createTab(dataUrl(QStringLiteral("Middle press")), false);
        home();
        QPointF const pt = centerOf(ctx.rowFor(x));
        press(pt, Qt::MiddleButton);
        bool const noSwitch = tabs->activeTabId() == t[0];
        release(pt, Qt::MiddleButton);
        frames(20);
        bool const closed = !exists(x);
        if (!closed)
            tabs->closeTab(x);
        ctx.report(QStringLiteral("middle press doesn't switch (closes on release)"), noSwitch && closed && tabs->activeTabId() == t[0],
            QStringLiteral("no switch on press %1, closed on release %2").arg(noSwitch).arg(closed));
    }

    // Right press: no switch; the menu opens on the release.
    {
        home();
        QPointF const pt = centerOf(ctx.rowFor(t[1]));
        press(pt, Qt::RightButton);
        bool const noSwitch = tabs->activeTabId() == t[0];
        release(pt, Qt::RightButton);
        frames(10);
        QObject* menu = list ? list->findChild<QObject*>(QStringLiteral("tabContextMenu")) : nullptr;
        bool const menuOpen = menu && menu->property("visible").toBool();
        if (menu)
            QMetaObject::invokeMethod(menu, "close");
        frames(20);
        ctx.report(QStringLiteral("right press doesn't switch (menu on release)"), noSwitch && menuOpen && tabs->activeTabId() == t[0],
            QStringLiteral("no switch on press %1, menu open on release %2").arg(noSwitch).arg(menuOpen));
    }

    // A press on a row's close button doesn't open that tab.
    {
        int const x = tabs->createTab(dataUrl(QStringLiteral("Close button")), false);
        home();
        QQuickItem* row = ctx.rowFor(x);
        if (row)
            row->setProperty("forceHoverForTesting", true);
        frames(30);
        QQuickItem* closeArea = row ? row->findChild<QQuickItem*>(QStringLiteral("tabCloseMouse_%1").arg(x)) : nullptr;
        QPointF const pt = centerOf(closeArea);
        press(pt);
        bool const noSwitch = tabs->activeTabId() == t[0];
        release(pt);
        frames(20);
        bool const acted = !exists(x) || tabs->activeTabId() == t[0];
        if (exists(x))
            tabs->closeTab(x);
        ctx.report(QStringLiteral("press on a row's close button doesn't open the tab"), closeArea && noSwitch && acted,
            QStringLiteral("close button found %1, no switch on press %2").arg(closeArea != nullptr).arg(noSwitch));
    }

    // Pinned stack row: inactive opens on the press (no picker on the release); active waits for
    // the release and opens the picker; a second click closes it.
    {
        int const p1 = tabs->createTab(dataUrl(QStringLiteral("Stack one")), false);
        int const p2 = tabs->createTab(dataUrl(QStringLiteral("Stack two")), false);
        tabs->setTabPinned(p1, true);
        tabs->setTabPinned(p2, true);
        QString const sid = tabs->stackTabs(p1, p2);
        home();
        QQuickItem* row = rowOf({ p1, p2 });
        QPointF const pt = centerOf(row);
        press(pt);
        int const afterPress = tabs->activeTabId();
        bool const openedOnPress = afterPress == p1 || afterPress == p2;
        release(pt);
        frames(30);
        bool const noPicker = !popoverOpen();
        press(pt);
        bool const activeNoSwitch = tabs->activeTabId() == afterPress;
        release(pt);
        frames(30);
        bool const pickerOnRelease = popoverOpen();
        press(pt);
        release(pt);
        frames(30);
        bool const secondCloses = !popoverOpen();
        if (popoverOpen())
            QMetaObject::invokeMethod(stackPopover, "close");
        tabs->closeStack(sid);
        for (int id : { p1, p2 }) {
            if (exists(id))
                tabs->closeTab(id);
        }
        ctx.report(QStringLiteral("pinned stack row: inactive opens on press, active opens its picker on release"),
            !sid.isEmpty() && row && openedOnPress && noPicker && activeNoSwitch && pickerOnRelease && secondCloses,
            QStringLiteral("stack made %1, row %2, inactive opened on press %3, no picker on that release %4, active: no switch on press %5, picker on release %6, second click closes it %7")
                .arg(!sid.isEmpty()).arg(row != nullptr).arg(openedOnPress).arg(noPicker).arg(activeNoSwitch).arg(pickerOnRelease).arg(secondCloses));
    }

    // Essential stack: the same rules on a tile.
    {
        int const e2 = tabs->createTab(dataUrl(QStringLiteral("Essential two")), false);
        int const e3 = tabs->createTab(dataUrl(QStringLiteral("Essential three")), false);
        tabs->setTabEssential(e2, true);
        tabs->setTabEssential(e3, true);
        QString const sid = tabs->stackTabs(e2, e3);
        home();
        QQuickItem* tile = ctx.essentialTileFor(e2);
        if (!tile)
            tile = ctx.essentialTileFor(e3);
        QPointF const pt = centerOf(tile);
        press(pt);
        int const afterPress = tabs->activeTabId();
        bool const openedOnPress = afterPress == e2 || afterPress == e3;
        release(pt);
        frames(30);
        bool const noPicker = !popoverOpen();
        press(pt);
        bool const activeNoSwitch = tabs->activeTabId() == afterPress;
        release(pt);
        frames(30);
        bool const pickerOnRelease = popoverOpen();
        press(pt);
        release(pt);
        frames(30);
        bool const secondCloses = !popoverOpen();
        if (popoverOpen())
            QMetaObject::invokeMethod(stackPopover, "close");
        tabs->closeStack(sid);
        for (int id : { e2, e3 }) {
            if (exists(id))
                tabs->closeTab(id);
        }
        ctx.report(QStringLiteral("Essential stack: inactive opens on press, active opens its picker on release"),
            !sid.isEmpty() && tile && openedOnPress && noPicker && activeNoSwitch && pickerOnRelease && secondCloses,
            QStringLiteral("stack made %1, tile %2, inactive opened on press %3, no picker on that release %4, active: no switch on press %5, picker on release %6, second click closes it %7")
                .arg(!sid.isEmpty()).arg(tile != nullptr).arg(openedOnPress).arg(noPicker).arg(activeNoSwitch).arg(pickerOnRelease).arg(secondCloses));
    }

    // Split row: a pane waits for the release (Q3), and a release outside the pane cancels.
    {
        int const s1 = tabs->createTab(dataUrl(QStringLiteral("Split left")), false);
        int const s2 = tabs->createTab(dataUrl(QStringLiteral("Split right")), false);
        QString const gid = tabs->splitTabs(s1, s2, false, false);
        home();
        QQuickItem* row = rowOf({ s1, s2 });
        QQuickItem* pane = findInTree(row, QStringLiteral("splitMiniTab_%1").arg(s2));
        QPointF const pt = centerOf(pane);
        QPointF const outside(w->width() - 40.0, w->height() / 2.0);
        press(pt);
        bool const waitsOutside = tabs->activeTabId() == t[0];
        release(outside);
        frames(20);
        bool const cancelled = tabs->activeTabId() == t[0];
        parkPointer(w);
        press(pt);
        bool const waits = tabs->activeTabId() == t[0];
        release(pt);
        frames(20);
        bool const onRelease = tabs->activeTabId() == s2;
        tabs->closeSplitGroup(gid);
        for (int id : { s1, s2 }) {
            if (exists(id))
                tabs->closeTab(id);
        }
        ctx.report(QStringLiteral("split pane waits for the release; releasing outside cancels"),
            !gid.isEmpty() && pane && waitsOutside && cancelled && waits && onRelease,
            QStringLiteral("split made %1, pane %2, no switch on press %3, release outside cancels %4, opens on release %5")
                .arg(!gid.isEmpty()).arg(pane != nullptr).arg(waits && waitsOutside).arg(cancelled).arg(onRelease));
    }

    // Space switch: the pill snaps onto the other Space's active row (no glide) and stays shown;
    // and the Space organizer's rows wait for the release.
    {
        home();
        QString const homeWs = tabs->activeWorkspaceId();
        QString const ws = tabs->createWorkspace(QStringLiteral("Motion check"));
        int const y = tabs->createTabInWorkspace(ws, dataUrl(QStringLiteral("Other Space")), false);
        auto pillOnActive = [&ctx, tabs]() {
            QQuickItem* p = ctx.pill();
            QQuickItem* r = ctx.rowFor(tabs->activeTabId());
            return p && r && !p->property("glideRunning").toBool() && p->opacity() > 0.99
                && std::abs(p->y() - (r->y() + r->property("shiftY").toDouble())) < 0.5;
        };
        tabs->switchWorkspace(ws);
        tabs->activateTab(y);
        pump();
        frames(4);
        pump();
        bool const there = tabs->activeWorkspaceId() == ws && pillOnActive();
        tabs->switchWorkspace(homeWs);
        tabs->activateTab(t[0]);
        pump();
        frames(4);
        pump();
        bool const back = tabs->activeWorkspaceId() == homeWs && pillOnActive();
        ctx.report(QStringLiteral("Space switch: the pill snaps onto the active row and stays shown"), !ws.isEmpty() && there && back,
            QStringLiteral("in the new Space %1, back home %2").arg(there).arg(back));

        frames(60);
        if (host) {
            invoke(host, "openOrganizer");
            host->setProperty("organizerWorkspaceId", ws);
        }
        frames(60);
        QQuickItem* orgList = ctx.root->findChild<QQuickItem*>(QStringLiteral("organizerSidebarList"));
        QQuickItem* orgRow = nullptr;
        if (orgList) {
            QVariant v;
            QMetaObject::invokeMethod(orgList, "rowItemForTab", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, y));
            orgRow = qobject_cast<QQuickItem*>(v.value<QObject*>());
        }
        QPointF const pt = centerOf(orgRow);
        press(pt);
        bool const waits = tabs->activeWorkspaceId() == homeWs && tabs->activeTabId() == t[0];
        release(pt);
        frames(30);
        bool const onRelease = tabs->activeTabId() == y;
        if (host)
            invoke(host, "closeOrganizer", true);
        tabs->switchWorkspace(homeWs);
        frames(60);
        ctx.report(QStringLiteral("Space organizer rows wait for the release"), orgRow && waits && onRelease,
            QStringLiteral("organizer row %1, no switch on press %2, opens on release %3").arg(orgRow != nullptr).arg(waits).arg(onRelease));
        tabs->deleteWorkspace(ws);
        frames(30);
    }

    // Space switch where both Spaces' active rows sit at the same list index, one in a folder (a
    // different indent). Until the ListView lays out, itemAtIndex() still answers with the old
    // Space's row at that index; the pill must not take that row and then glide off it.
    {
        home();
        QString const homeWs = tabs->activeWorkspaceId();
        QObject* model = list ? list->findChild<QObject*>(QStringLiteral("sidebarListModel"), Qt::FindDirectChildrenOnly) : nullptr;
        if (!model && list)
            model = list->findChild<QObject*>(QStringLiteral("sidebarListModel"));
        auto rowIndex = [model](int tabId) {
            int i = -1;
            if (model)
                QMetaObject::invokeMethod(model, "rowIndexForTab", Q_RETURN_ARG(int, i), Q_ARG(int, tabId));
            return i;
        };
        auto depthOf = [](QQuickItem* r) { return r ? r->property("depth").toInt() : -1; };

        QString const ws = tabs->createWorkspace(QStringLiteral("Motion same index"));
        tabs->switchWorkspace(ws);
        pump();
        frames(6);
        QString const gid = tabs->createGroup(QStringLiteral("Motion folder"));
        int const target = gid.isEmpty() ? -1 : tabs->createTabInGroup(gid, dataUrl(QStringLiteral("Same index")), true);
        pump();
        frames(10);
        if (target >= 0 && rowIndex(target) < 0) {
            tabs->toggleGroupExpanded(gid);
            pump();
            frames(10);
        }
        int const index = rowIndex(target);
        int const targetDepth = depthOf(ctx.rowFor(target));

        tabs->switchWorkspace(homeWs);
        home();
        int other = -1;
        for (TabEntry const& e : tabs->tabs()) {
            if (index >= 0 && rowIndex(e.id) == index) {
                QQuickItem* r = ctx.rowFor(e.id);
                if (r && r->property("tabId").toInt() == e.id && depthOf(r) != targetDepth)
                    other = e.id;
                break;
            }
        }
        bool sameIndexCase = false;
        bool snapped = false;
        bool neverGlided = true;
        int pillTab = -1;
        int const otherDepth = other >= 0 ? depthOf(ctx.rowFor(other)) : -1;
        if (other >= 0) {
            tabs->activateTab(other);
            settleFrames(ctx, 30);
            frames(6);
            tabs->switchWorkspace(ws);
            tabs->activateTab(target);
            // Before anything lays out: the case is real if the list still answers with the old row.
            QQuickItem* raw = ctx.rowFor(target);
            sameIndexCase = raw && raw->property("tabId").toInt() == other;
            for (int i = 0; i < 12; ++i) {
                pump();
                renderFrame(w, ctx.driver);
                QQuickItem* p = ctx.pill();
                if (p && p->property("glideRunning").toBool())
                    neverGlided = false;
            }
            QQuickItem* p = ctx.pill();
            QQuickItem* r = ctx.rowFor(target);
            QQuickItem* pt = p ? qvariant_cast<QQuickItem*>(p->property("target")) : nullptr;
            pillTab = pt ? pt->property("tabId").toInt() : -1;
            snapped = p && r && pt == r && p->opacity() > 0.99
                && std::abs(p->y() - (r->y() + r->property("shiftY").toDouble())) < 0.5;
        }
        ctx.report(QStringLiteral("Space switch to a row at the same index: the pill snaps to the new row, not the old one"),
            sameIndexCase && snapped && neverGlided && pillTab == target,
            QStringLiteral("index %1 (depth %2 vs %3), old row still answered before layout %4, pill on tab %5 (want %6), snapped %7, no glide %8")
                .arg(index).arg(targetDepth).arg(otherDepth)
                .arg(sameIndexCase).arg(pillTab).arg(target).arg(snapped).arg(neverGlided));
        tabs->switchWorkspace(homeWs);
        pump();
        frames(10);
        tabs->deleteWorkspace(ws);
        frames(30);
    }
    home();
}

// Reduced and Off for items 1 and 2: the pill jumps and appears/goes at once; nothing scales; the
// pressed fill still shows; tabs still open on the press.
void checkRowsReducedAndOff(Ctx& ctx, QString const& mode)
{
    {
        Scenario const s = makeScenario(ctx, QStringLiteral("pill-glide"));
        RunResult const r = runScenario(ctx, s, false);
        int const wy = watchIndex(s, QStringLiteral("pillY"));
        int const wr = watchIndex(s, QStringLiteral("activeRowY"));
        int const wa = watchIndex(s, QStringLiteral("pillOpacity"));
        bool jumps = !r.samples.isEmpty();
        for (Step const& st : s.steps) {
            int const i = r.triggerIndex.value(st.label, -1);
            jumps = jumps && i >= 0 && std::abs(r.samples[i].values[wy] - r.samples[i].values[wr]) < 0.5
                && r.samples[i].values[wa] > 0.999;
        }
        ctx.report(QStringLiteral("%1: active pill jumps (no glide, no fade)").arg(mode), jumps);
    }
    {
        Scenario const s = makeScenario(ctx, QStringLiteral("row-press"));
        RunResult const r = runScenario(ctx, s, false);
        bool still = !r.samples.isEmpty();
        for (QString const& key : { QStringLiteral("t3Scale"), QStringLiteral("t2Scale"), QStringLiteral("e1Scale"), QStringLiteral("pillScale") }) {
            int const wi = watchIndex(s, key);
            for (Sample const& smp : r.samples)
                still = still && std::abs(smp.values[wi] - 1.0) < 1e-6;
        }
        ctx.report(QStringLiteral("%1: rows and tiles don't scale").arg(mode), still);
        int const wa = watchIndex(s, QStringLiteral("pillOpacity"));
        int const ie = r.triggerIndex.value(QStringLiteral("press e1"), -1);
        int const it = r.triggerIndex.value(QStringLiteral("press t2"), -1);
        bool const instant = ie >= 0 && it >= 0 && r.samples[ie].values[wa] < 0.001 && r.samples[it].values[wa] > 0.999;
        ctx.report(QStringLiteral("%1: pill goes and comes back at once").arg(mode), instant);
        checkRowPressBehaviour(ctx, s, r, QStringLiteral(" [%1]").arg(mode));
    }
}

// ---- batch 2 checks ----

// pin, to-essentials, drag-drop: every flight ends with nothing hidden and no ghost left, and the
// ghost's last frame sits on its destination (the flight's end is the new place, not a jump).
void checkTravelLands(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const wp = watchIndex(s, QStringLiteral("progress"));
    int const wh = watchIndex(s, QStringLiteral("hidden"));
    QStringList detail;
    bool ok = wp >= 0 && wh >= 0;
    int flights = 0;
    for (Step const& st : s.steps) {
        if (st.label != QStringLiteral("pin") && st.label != QStringLiteral("to essentials")
            && st.label != QStringLiteral("back to the list") && st.label != QStringLiteral("drop"))
            continue;
        int const first = r.triggerIndex.value(st.label, -1);
        int const last = settledIndex(r, st.label);
        if (first < 0 || last < 0) {
            ok = false;
            continue;
        }
        bool flew = false;
        double lastProgress = 0.0;
        for (int i = first; i <= last; ++i) {
            double const p = r.samples[i].values[wp];
            if (!std::isnan(p)) {
                flew = true;
                lastProgress = p;
            }
        }
        bool const shown = r.samples[last].values[wh] < 0;
        bool const hiddenDuring = r.samples[std::min(first + 2, last)].values[wh] >= 0;
        ok = ok && flew && shown && hiddenDuring && lastProgress > 0.95;
        flights += flew ? 1 : 0;
        detail << QStringLiteral("%1: flew %2, last progress %3, destination hidden while flying %4, shown after %5")
                      .arg(st.label)
                      .arg(flew ? QStringLiteral("yes") : QStringLiteral("no"))
                      .arg(lastProgress, 0, 'f', 3)
                      .arg(hiddenDuring ? QStringLiteral("yes") : QStringLiteral("no"))
                      .arg(shown ? QStringLiteral("yes") : QStringLiteral("no"));
    }
    ctx.report(QStringLiteral("%1 travel flies and lands%2").arg(s.name, tag), ok && flights > 0, detail.join(QStringLiteral("; ")));

    // The lift peaks halfway: scale +1.5 % (travelLift) at the middle of the flight.
    int const ws = watchIndex(s, QStringLiteral("ghostScale"));
    if (ws >= 0) {
        double peak = 1.0;
        for (Sample const& smp : r.samples)
            if (!std::isnan(smp.values[ws]))
                peak = std::max(peak, smp.values[ws]);
        double const want = 1.0 + ctx.motionNumber("travelLift");
        ctx.report(QStringLiteral("%1 travel lifts +1.5 %% mid-flight%2").arg(s.name, tag), std::abs(peak - want) < 0.0015,
            QStringLiteral("peak scale %1, expected %2").arg(peak, 0, 'f', 4).arg(want, 0, 'f', 4));
    }
}

// drag-drop: the drop reordered the tab (it now follows t1), and the line and nudges went away.
void checkDragDrop(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const wi = watchIndex(s, QStringLiteral("droppedIndex"));
    int const wn = watchIndex(s, QStringLiteral("t3Nudge"));
    int const last = static_cast<int>(r.samples.size()) - 1;
    int const t1Index = tabIndexOf(ctx, ctx.rowTabs.first());
    double const dropped = last >= 0 ? r.samples[last].values[wi] : -1;
    // (teardown already put it back; t1's index is the same before and after)
    ctx.report(QStringLiteral("drag-drop drop puts the tab under t1%1").arg(tag), last >= 0 && static_cast<int>(dropped) == t1Index + 1,
        QStringLiteral("dropped at %1, t1 at %2").arg(dropped).arg(t1Index));
    bool settled = last >= 0 && std::abs(r.samples[last].values[wn]) < 1e-6;
    ctx.report(QStringLiteral("drag-drop nudges close after the drop%1").arg(tag), settled);
}

// reveal-row: a row already in view never scrolls the list.
void checkRevealInView(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const wy = watchIndex(s, QStringLiteral("contentY"));
    int const first = r.triggerIndex.value(QStringLiteral("in view"), -1);
    bool ok = first > 0;
    double const before = first > 0 ? r.samples[first - 1].values[wy] : 0.0;
    for (int i = std::max(0, first); ok && i < r.samples.size(); ++i)
        ok = std::abs(r.samples[i].values[wy] - before) < 1e-6;
    ctx.report(QStringLiteral("reveal-row never scrolls for a row in view%1").arg(tag), ok);
    int const down = r.triggerIndex.value(QStringLiteral("reveal down"), -1);
    int const up = settledIndex(r, QStringLiteral("reveal down"));
    bool const moved = down >= 0 && up >= 0 && r.samples[up].values[wy] > r.samples[std::max(0, down - 1)].values[wy] + 1.0;
    ctx.report(QStringLiteral("reveal-row scrolls to a row below the view%1").arg(tag), moved);
}

// The list curves are discriminating: each traced segment is also held to a curve it must not
// match (the curve this batch replaced, or a neighbouring token) and must be rejected.
void checkListCurvesDiscriminate(Ctx& ctx, Scenario const& s, RunResult const& r)
{
    // The wrong curve gets the start the right one was found at: list curves may start late
    // (startSlackMs), and a free start would let a near neighbour (emil for snappy) slide into place.
    std::optional<int> rightShift;
    auto reject = [&](CurveSpec c, QString const& what) {
        CurveFit const f = fitCurve(s, r, c, rightShift);
        bool const rejected = f.problem.isEmpty() && !f.ok();
        ctx.report(QStringLiteral("curve %1 %2.%3 rejects %4").arg(s.name, c.trigger, c.key, what), rejected,
            QStringLiteral("error %1 (limit %2)").arg(f.err, 0, 'f', 2).arg(f.tolPx, 0, 'f', 2));
    };
    if (!s.curves)
        return;
    for (CurveSpec c : s.curves()) {
        CurveFit const right = fitCurve(s, r, c);
        rightShift = right.ok() ? std::optional<int>(right.shift) : std::nullopt;
        bool const rowsMove = c.key == QStringLiteral("t1Y") || c.key == QStringLiteral("t4Y") || c.key == QStringLiteral("dividerY")
            || c.key == QStringLiteral("newTabRowY") || c.key == QStringLiteral("contentY");
        if (rowsMove) {
            // Before batch 2: rows displaced on 140 ms easeInOut.
            CurveSpec old = c;
            old.durationMs = 140;
            old.shape = bezierShape(ctx.motionList("easeInOutCurve"), 140);
            old.delayMs = 0;
            reject(old, QStringLiteral("the old 140 ms easeInOut"));
        }
        if (c.key == QStringLiteral("t4Y")) {
            CurveSpec noDelay = c; // the fold waits 60 ms before the room closes
            noDelay.delayMs = 0;
            reject(noDelay, QStringLiteral("a fold without its 60 ms delay"));
        }
        if (c.key == QStringLiteral("c5Fade") && c.delayMs > 0.0) {
            CurveSpec together = c; // the cascade staggers the children
            together.delayMs = 0;
            reject(together, QStringLiteral("children all at once (no stagger)"));
        }
        if (c.key == QStringLiteral("progress")) {
            CurveSpec em = c; // travel is snappy, not emil
            em.shape = bezierShape(ctx.motionList("emilEaseOut"), c.durationMs);
            reject(em, QStringLiteral("emilEaseOut (travel runs on snappyCurve)"));
        }
    }
}

// Reduced and Off for batch 2: Reduced fades only (120 ms, together, rows jump; no flight, the
// destination fades in; the line and the scroll jump); Off: everything at once.
void checkListReducedAndOff(Ctx& ctx, QString const& mode)
{
    bool const reduced = mode == QStringLiteral("reduced");
    auto run = [&ctx](QString const& n) {
        Scenario const s = makeScenario(ctx, n);
        return std::make_pair(s, runScenario(ctx, s, false));
    };
    auto atAfter = [](RunResult const& r, QString const& label, double ms) {
        int const first = r.triggerIndex.value(label, -1);
        if (first < 0)
            return -1;
        double const t0 = r.triggerClock.value(label);
        int i = first;
        while (i + 1 < r.samples.size() && r.samples[i].clockMs - t0 < ms)
            ++i;
        return i;
    };
    {
        auto [s, r] = run(QStringLiteral("folder-open"));
        int const w1 = watchIndex(s, QStringLiteral("c1Fade")), w5 = watchIndex(s, QStringLiteral("c5Fade"));
        int const wy = watchIndex(s, QStringLiteral("c1ShiftY")), wt = watchIndex(s, QStringLiteral("t1Y"));
        int const first = r.triggerIndex.value(QStringLiteral("open"), -1);
        int const last = settledIndex(r, QStringLiteral("open"));
        bool together = first >= 0 && last >= 0, noMove = together, fades = false;
        for (int i = std::max(0, first); i <= last && first >= 0; ++i) {
            double const a = r.samples[i].values[w1], b = r.samples[i].values[w5];
            if (!std::isnan(a) && !std::isnan(b))
                together = together && std::abs(a - b) < 1e-3;
            if (!std::isnan(r.samples[i].values[wy]))
                noMove = noMove && std::abs(r.samples[i].values[wy]) < 1e-6;
            if (!std::isnan(a) && a > 0.05 && a < 0.95)
                fades = true;
        }
        int const j = atAfter(r, QStringLiteral("open"), 2 * kFrameMs);
        bool const rowsJump = j >= 0 && last >= 0 && std::abs(r.samples[j].values[wt] - r.samples[last].values[wt]) < 0.5;
        ctx.report(QStringLiteral("%1: folder children %2, rows jump").arg(mode, reduced ? QStringLiteral("fade in together") : QStringLiteral("show at once")),
            together && noMove && rowsJump && (reduced ? fades : !fades));
    }
    {
        auto [s, r] = run(QStringLiteral("tab-close"));
        int const wf = watchIndex(s, QStringLiteral("closeFade")), wb = watchIndex(s, QStringLiteral("t4Y"));
        int const wx = watchIndex(s, QStringLiteral("closeShiftX"));
        int const last = settledIndex(r, QStringLiteral("close"));
        int const early = atAfter(r, QStringLiteral("close"), 3 * kFrameMs);
        int const late = atAfter(r, QStringLiteral("close"), 150);
        bool ok = early >= 0 && late >= 0 && last >= 0;
        if (ok) {
            double const before = r.valuesBefore.value(QStringLiteral("close")).value(wb);
            double const end = r.samples[last].values[wb];
            if (reduced) {
                // The row fades in place; the rows below wait for it, then jump.
                ok = std::abs(r.samples[early].values[wb] - before) < 0.5 && std::abs(r.samples[late].values[wb] - end) < 0.5
                    && r.samples[early].values[wf] < 0.999 && r.samples[early].values[wf] > 0.001
                    && std::abs(r.samples[early].values[wx]) < 1e-6;
            } else {
                ok = std::abs(r.samples[early].values[wb] - end) < 0.5;
            }
        }
        ctx.report(QStringLiteral("%1: a closed row %2").arg(mode, reduced ? QStringLiteral("fades in place, then the rows jump") : QStringLiteral("goes at once")), ok);
    }
    {
        auto [s, r] = run(QStringLiteral("pin"));
        int const wp = watchIndex(s, QStringLiteral("progress")), wh = watchIndex(s, QStringLiteral("hidden"));
        bool noFlight = true;
        for (Sample const& smp : r.samples)
            noFlight = noFlight && std::isnan(smp.values[wp]);
        int const early = atAfter(r, QStringLiteral("pin"), 2 * kFrameMs);
        bool const hiddenAtFirst = early >= 0 && r.samples[early].values[wh] >= 0;
        int const last = settledIndex(r, QStringLiteral("pin"));
        bool const shownAfter = last >= 0 && r.samples[last].values[wh] < 0;
        ctx.report(QStringLiteral("%1: pin %2").arg(mode, reduced ? QStringLiteral("doesn't fly, the new place fades in") : QStringLiteral("doesn't fly or hide")),
            noFlight && shownAfter && (reduced ? hiddenAtFirst : !hiddenAtFirst));
    }
    {
        auto [s, r] = run(QStringLiteral("reveal-row"));
        int const wy = watchIndex(s, QStringLiteral("contentY"));
        int const j = atAfter(r, QStringLiteral("reveal down"), kFrameMs);
        int const last = settledIndex(r, QStringLiteral("reveal down"));
        bool const jumps = j >= 0 && last >= 0 && std::abs(r.samples[j].values[wy] - r.samples[last].values[wy]) < 0.5
            && r.samples[last].values[wy] > 1.0;
        ctx.report(QStringLiteral("%1: reveal scroll jumps").arg(mode), jumps);
    }
}

// Step 0 (RAV-55 finding 3): the list reuses its rows. Hover a row and hold a press on another,
// start renaming the folder, then switch Space: the rows that come back for the other Space must
// carry nothing over (press, hover, rename, list motion, the pill), and the same on the way back.
void checkReuseSpaceSwitch(Ctx& ctx)
{
    ensureListFixture(ctx);
    resetListFixture(ctx);
    TabManager* tabs = ctx.tabs;
    QString const home = tabs->currentWorkspaceId();
    if (ctx.otherSpace.isEmpty()) {
        ctx.otherSpace = tabs->createWorkspace(QStringLiteral("Motion B"));
        QVector<ImportPlanItem> items;
        for (int i = 0; i < 30; ++i) {
            ImportPlanItem it;
            it.url = QStringLiteral("https://motion-fixture.example.test/b/%1").arg(i);
            it.title = QStringLiteral("Space B tab %1").arg(i + 1);
            it.forceToday = true;
            items.append(it);
        }
        tabs->applyImportPlan(ctx.otherSpace, false, {}, items);
        tabs->switchWorkspace(home);
        settleFrames(ctx, 40);
    }
    QQuickItem* list = ctx.sidebarList();
    QQuickItem* view = listViewOf(ctx);
    if (!list || !view || ctx.otherSpace.isEmpty()) {
        ctx.report(QStringLiteral("reuse: fixture"), false, QStringLiteral("list or second Space missing"));
        return;
    }
    // The view's live rows and folder rows (itemAtIndex; rows waiting in the pool are culled, not
    // hidden, so the content item's children would include them): their per-row state.
    auto rowsClean = [&ctx, view](QStringList* bad) {
        int seen = 0;
        int const count = view->property("count").toInt();
        for (int i = 0; i < count; ++i) {
            QQuickItem* it = nullptr;
            QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, it), Q_ARG(int, i));
            if (!it || !it->isVisible() || it->property("pooled").isNull())
                continue;
            ++seen;
            QString const n = it->objectName().isEmpty() ? QStringLiteral("row:%1").arg(it->property("tabId").toInt()) : it->objectName();
            auto flag = [&](bool b, char const* what) {
                if (b)
                    *bad << QStringLiteral("%1 %2").arg(n, QString::fromLatin1(what));
            };
            flag(it->property("pooled").toBool(), "still marked pooled");
            flag(std::abs(it->property("listFade").toDouble() - 1.0) > 1e-6, "list fade not 1");
            flag(std::abs(it->property("listShiftX").toDouble()) > 1e-6 || std::abs(it->property("listShiftY").toDouble()) > 1e-6, "list shift not 0");
            flag(std::abs(it->scale() - 1.0) > 1e-6, "scaled (press spring left over)");
            flag(it->property("pressVisual").toBool(), "pressed");
            flag(it->property("renaming").toBool(), "renaming");
            flag(std::abs(it->opacity() - 1.0) > 1e-6 && !it->property("isBeingDragged").toBool(), "not fully shown");
        }
        return seen > 0;
    };

    // Hover t3, hold a press on t2, start renaming the folder.
    QQuickItem* hoverRow = ctx.rowFor(ctx.rowTabs.value(2));
    QQuickItem* pressRow = ctx.rowFor(ctx.rowTabs.value(1));
    QPointF const pressAt = centerOf(pressRow);
    sendMouse(ctx.window, QEvent::MouseMove, centerOf(hoverRow), Qt::NoButton, Qt::NoButton);
    settleFrames(ctx, 10);
    sendMouse(ctx.window, QEvent::MouseButtonPress, pressAt, Qt::LeftButton, Qt::LeftButton);
    settleFrames(ctx, 10);
    list->setProperty("renamingGroupId", ctx.folderId);
    settleFrames(ctx, 4);
    bool const heldBefore = list->property("pressHeld").toBool();

    // Switch while all of that is going on (the press is let go in the other Space).
    QElapsedTimer frameClock;
    tabs->switchWorkspace(ctx.otherSpace);
    frameClock.start();
    renderFrame(ctx.window, ctx.driver);
    double const switchFrameMs = static_cast<double>(frameClock.nsecsElapsed()) / 1.0e6;
    int const activeInB = tabs->activeTabId();
    sendMouse(ctx.window, QEvent::MouseButtonRelease, pressAt, Qt::LeftButton, Qt::NoButton);
    parkPointer(ctx.window);
    settleFrames(ctx, 60);
    // The press began on a home row that went to the pool: its release must click nothing (before
    // the pool let go of it, it re-opened the home tab under Space B's list).
    ctx.report(QStringLiteral("reuse: a press held across the switch clicks nothing when let go"),
        tabs->activeTabId() == activeInB && tabs->currentWorkspaceId() == ctx.otherSpace,
        QStringLiteral("active tab %1 before the release, %2 after").arg(activeInB).arg(tabs->activeTabId()));
    QStringList bad;
    bool const seenB = rowsClean(&bad);
    bool const pressFree = !list->property("pressHeld").toBool();
    QString const renamingB = list->property("renamingGroupId").toString();
    QObject* card = ctx.root->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
    bool const cardClosed = !card || !card->property("visible").toBool();
    QVariant hovered = list->property("hoveredRowItem");
    ctx.report(QStringLiteral("reuse: rows that come back for another Space carry nothing over"),
        heldBefore && seenB && bad.isEmpty() && pressFree && renamingB.isEmpty() && cardClosed && hovered.value<QObject*>() == nullptr,
        QStringLiteral("press held before %1, after %2; renaming '%3'; hover card %4; %5")
            .arg(heldBefore ? QStringLiteral("yes") : QStringLiteral("no"), pressFree ? QStringLiteral("no") : QStringLiteral("yes"), renamingB,
                cardClosed ? QStringLiteral("closed") : QStringLiteral("open"), bad.isEmpty() ? QStringLiteral("rows clean") : bad.join(QStringLiteral(", "))));

    // The pill sits on Space B's active row.
    auto pillOnActive = [&ctx]() {
        QQuickItem* p = ctx.pill();
        QQuickItem* r = ctx.rowFor(ctx.tabs->activeTabId());
        return p && r && p->opacity() > 0.999 && std::abs(p->y() - (r->y() + r->property("shiftY").toDouble())) < 0.5;
    };
    auto pillWhere = [&ctx]() {
        QQuickItem* p = ctx.pill();
        int const active = ctx.tabs->activeTabId();
        QQuickItem* r = ctx.rowFor(active);
        return QStringLiteral("active tab %1, row %2 y %3 shift %4; pill %5 y %6 opacity %7")
            .arg(active)
            .arg(r ? QStringLiteral("found") : QStringLiteral("missing"))
            .arg(r ? r->y() : -1.0)
            .arg(r ? r->property("shiftY").toDouble() : 0.0)
            .arg(p ? QStringLiteral("found") : QStringLiteral("missing"))
            .arg(p ? p->y() : -1.0)
            .arg(p ? p->opacity() : -1.0);
    };
    ctx.report(QStringLiteral("reuse: the pill is on the other Space's active row"), pillOnActive(), pillWhere());

    // Back home: clean again, the pill on t1's row, the rows show home's tabs.
    tabs->switchWorkspace(home);
    settleFrames(ctx, 60);
    bad.clear();
    bool const seenA = rowsClean(&bad);
    QQuickItem* t1Row = ctx.rowFor(ctx.rowTabs.first());
    bool const rightRow = t1Row && t1Row->property("tabId").toInt() == ctx.rowTabs.first()
        && t1Row->property("title").toString() == titleOf(ctx, ctx.rowTabs.first());
    ctx.report(QStringLiteral("reuse: back home, rows show home's tabs and carry nothing over"),
        seenA && bad.isEmpty() && rightRow && pillOnActive(), bad.join(QStringLiteral(", ")));
    std::cout << "NOTE reuse: Space switch frame (switch + first frame, " << view->property("count").toInt()
              << " rows in the list): " << QString::number(switchFrameMs, 'f', 2).toStdString() << " ms\n" << std::flush;
    resetListFixture(ctx);
}

bool prepare(Ctx& ctx, QQuickWindow* window)
{
    ctx.window = window;
    ctx.root = window;
    ctx.engine = qmlEngine(window);
    ctx.config = RavelConfig::instance();
    ctx.tabs = window->findChild<TabManager*>(QStringLiteral("tabManager"));
    if (!ctx.engine || !ctx.tabs) {
        std::cerr << "ravel-shell: motion harness: shell objects missing\n";
        return false;
    }
    ctx.motion = ctx.engine->singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("Motion"));
    if (!ctx.motion) {
        std::cerr << "ravel-shell: motion harness: Motion singleton missing\n";
        return false;
    }
    window->resize(kWindowW, kWindowH);
    window->show();
    for (int i = 0; i < 20; ++i)
        pump();
    parkPointer(window);
    if (!ctx.chromeHost() || !ctx.item(QStringLiteral("sidebarContainer")) || !ctx.item(QStringLiteral("webCanvasFrame")) || !ctx.toastCard()) {
        std::cerr << "ravel-shell: motion harness: sidebar, canvas or toast not found\n";
        return false;
    }
    ctx.config->setMotionMode(QStringLiteral("full"));
    ctx.config->setMotionBounce(QStringLiteral("subtle"));
    pump();
    return true;
}

// Keeps the harness driver running for the whole session so QUnifiedTimer never falls back to
// the wall clock between animations (deterministic deltas).
struct DriverSession {
    FixedStepAnimationDriver driver;
    QVariantAnimation keepAlive;
    explicit DriverSession(Ctx& ctx)
    {
        driver.install();
        keepAlive.setStartValue(0.0);
        keepAlive.setEndValue(1.0);
        keepAlive.setDuration(1000);
        keepAlive.setLoopCount(-1);
        keepAlive.start();
        ctx.driver = &driver;
        pump();
        driver.step();
    }
    ~DriverSession()
    {
        keepAlive.stop();
        driver.uninstall();
    }
};

void encodeClips(QString const& outDir, QString const& scenario)
{
    QString const ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
        std::cout << "NOTE ffmpeg not on PATH: frames kept in " << QDir(outDir).filePath(QStringLiteral("frames")).toStdString()
                  << " (encode with: ffmpeg -framerate 120 -i frames/%05d.png ...)\n";
        return;
    }
    QString const in = QDir(outDir).filePath(QStringLiteral("frames/%05d.png"));
    auto run = [&](QStringList args) {
        QProcess p;
        p.setProgram(ffmpeg);
        p.setArguments(QStringList { QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y") } + args);
        p.start();
        p.waitForFinished(10 * 60 * 1000);
        return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    };
    QString const base = QDir(outDir).filePath(scenario);
    bool ok = run({ QStringLiteral("-framerate"), QStringLiteral("120"), QStringLiteral("-i"), in, QStringLiteral("-c:v"), QStringLiteral("libx264"),
                  QStringLiteral("-preset"), QStringLiteral("slow"), QStringLiteral("-crf"), QStringLiteral("20"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
                  QStringLiteral("-movflags"), QStringLiteral("+faststart"), base + QStringLiteral(".mp4") });
    ok = run({ QStringLiteral("-framerate"), QStringLiteral("30"), QStringLiteral("-i"), in, QStringLiteral("-c:v"), QStringLiteral("libx264"),
             QStringLiteral("-preset"), QStringLiteral("slow"), QStringLiteral("-crf"), QStringLiteral("22"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
             QStringLiteral("-movflags"), QStringLiteral("+faststart"), base + QStringLiteral("-slow.mp4") })
        && ok;
    ok = run({ QStringLiteral("-framerate"), QStringLiteral("120"), QStringLiteral("-i"), in, QStringLiteral("-vf"),
             QStringLiteral("fps=50,scale=880:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=128:stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle"),
             QStringLiteral("-loop"), QStringLiteral("0"), base + QStringLiteral(".gif") })
        && ok;
    std::cout << (ok ? "PASS" : "NOTE") << " clips " << base.toStdString() << ".{mp4,-slow.mp4,gif}"
              << (ok ? "" : " (ffmpeg reported an error)") << "\n";
}

} // namespace

QStringList scenarioNames()
{
    return { QStringLiteral("sidebar"), QStringLiteral("sidebar-dock"), QStringLiteral("sidebar-reveal"), QStringLiteral("toast"),
        QStringLiteral("pill-glide"), QStringLiteral("pill-glide-move"), QStringLiteral("row-press"),
        QStringLiteral("folder-open"), QStringLiteral("folder-close"), QStringLiteral("tab-new"), QStringLiteral("tab-close"),
        QStringLiteral("pin"), QStringLiteral("to-essentials"), QStringLiteral("drag-drop"), QStringLiteral("reveal-row") };
}

namespace {
QStringList const kListScenarios { QStringLiteral("folder-open"), QStringLiteral("folder-close"), QStringLiteral("tab-new"),
    QStringLiteral("tab-close"), QStringLiteral("pin"), QStringLiteral("to-essentials"), QStringLiteral("drag-drop"),
    QStringLiteral("reveal-row") };
}

int recordMotion(QQuickWindow* window, QString const& scenario, QString const& outDir)
{
    if (!scenarioNames().contains(scenario)) {
        std::cerr << "ravel-shell: unknown motion scenario '" << scenario.toStdString() << "' (known: "
                  << scenarioNames().join(QStringLiteral(", ")).toStdString() << ")\n";
        return 2;
    }
    if (outDir.isEmpty()) {
        std::cerr << "ravel-shell: --record-motion needs --out <dir>\n";
        return 2;
    }
    Ctx ctx;
    if (!prepare(ctx, window))
        return 1;
    DriverSession session(ctx);

    QString const framesDir = QDir(outDir).filePath(QStringLiteral("frames"));
    QDir(framesDir).removeRecursively();
    if (!QDir().mkpath(framesDir)) {
        std::cerr << "ravel-shell: cannot create " << framesDir.toStdString() << "\n";
        return 1;
    }

    // Trace the press springs on their NumberAnimation twins, so trace.json and the curve checks see
    // them move (the frames look the same either way).
    setTrace(ctx, true);
    Scenario const s = makeScenario(ctx, scenario);
    RunResult const r = runScenario(ctx, s, /*realClock=*/false, framesDir);

    QJsonArray frames;
    for (Sample const& smp : r.samples) {
        QJsonObject vals;
        for (int w = 0; w < s.watches.size(); ++w)
            vals.insert(s.watches[w].key, smp.values[w]);
        QJsonObject f {
            { QStringLiteral("frame"), smp.frame },
            { QStringLiteral("ms"), smp.clockMs },
            { QStringLiteral("values"), vals },
        };
        if (!smp.triggers.isEmpty())
            f.insert(QStringLiteral("triggers"), QJsonArray::fromStringList(smp.triggers));
        frames.append(f);
    }
    QJsonObject triggers;
    for (auto it = r.triggerClock.cbegin(); it != r.triggerClock.cend(); ++it)
        triggers.insert(it.key(), it.value());
    QJsonObject afterTriggers;
    for (auto it = r.valuesAfter.cbegin(); it != r.valuesAfter.cend(); ++it) {
        QJsonObject vals;
        for (int w = 0; w < s.watches.size(); ++w)
            vals.insert(s.watches[w].key, it.value().value(w));
        afterTriggers.insert(it.key(), vals);
    }
    QJsonObject const trace {
        { QStringLiteral("scenario"), scenario },
        { QStringLiteral("frameMs"), kFrameMs },
        { QStringLiteral("size"), QJsonArray { kWindowW, kWindowH } },
        { QStringLiteral("bounce"), ctx.config->motionBounce() },
        { QStringLiteral("triggers"), triggers },
        { QStringLiteral("afterTriggers"), afterTriggers },
        { QStringLiteral("frames"), frames },
    };
    QFile f(QDir(outDir).filePath(QStringLiteral("trace.json")));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(trace).toJson(QJsonDocument::Indented));
    std::cout << "PASS recorded " << r.samples.size() << " frames at 120 fps to " << framesDir.toStdString() << "\n";

    checkCurves(ctx, s, r, QString());
    encodeClips(outDir, scenario);
    return ctx.failures == 0 ? 0 : 1;
}

int verifyMotion(QQuickWindow* window)
{
    Ctx ctx;
    if (!prepare(ctx, window))
        return 1;
    DriverSession session(ctx);

    // 1. Tokens, Bounce sets, live switching, modes.
    checkTokens(ctx);

    // 2. Reduced and Off. (Animator twins on, so a scale that shouldn't happen would show.)
    setTrace(ctx, true);
    checkReducedAndOff(ctx);

    // 3. Curve checks on the fixed clock: every scenario, every Bounce level where it matters.
    QHash<QString, std::pair<Scenario, RunResult>> pressRuns;
    for (QString const& level : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
        ctx.config->setMotionBounce(level);
        pump();
        QString const tag = QStringLiteral(" [bounce=%1]").arg(level);
        for (QString const& name : { QStringLiteral("sidebar-dock"), QStringLiteral("sidebar-reveal"), QStringLiteral("toast"),
                 QStringLiteral("pill-glide"), QStringLiteral("pill-glide-move"), QStringLiteral("row-press") }) {
            if (level != QStringLiteral("subtle")
                && (name == QStringLiteral("sidebar-dock") || name.startsWith(QStringLiteral("pill-glide"))))
                continue; // the dock and the pill glide never bounce; one level is enough
            Scenario const s = makeScenario(ctx, name);
            RunResult const r = runScenario(ctx, s, false);
            checkCurves(ctx, s, r, tag);
            if (name == QStringLiteral("row-press"))
                pressRuns.insert(level, { s, r });
            if (name == QStringLiteral("toast")) {
                checkToastJump(ctx, s, r, tag);
                checkToastGlass(ctx, s, r, tag);
            } else if (name.startsWith(QStringLiteral("pill-glide"))) {
                checkPillLands(ctx, s, r, tag);
                if (name == QStringLiteral("pill-glide-move"))
                    checkPillFollowsListMove(ctx, s, r, tag);
            } else if (name == QStringLiteral("row-press")) {
                checkRowPressBehaviour(ctx, s, r, tag);
            }
        }
    }
    // 3a. The release checks tell the Bounce levels apart: each level's traced release (row and
    // Essential tile) is held to every other level's curve and must be rejected, e.g. Bounce =
    // Subtle expected while None's spring played.
    for (QString const& played : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
        for (QString const& expected : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
            if (played == expected || !pressRuns.contains(played))
                continue;
            ctx.config->setMotionBounce(expected);
            pump();
            auto const& run = pressRuns[played];
            QStringList seen;
            bool allRejected = true;
            int checked = 0;
            for (CurveSpec const& c : run.first.curves()) {
                if (!c.trigger.startsWith(QStringLiteral("release"))
                    || (c.key != QStringLiteral("t3Scale") && c.key != QStringLiteral("e1Scale")))
                    continue;
                CurveFit const f = fitCurve(run.first, run.second, c);
                bool const rejected = f.problem.isEmpty() && !f.ok();
                allRejected = allRejected && rejected;
                ++checked;
                seen << QStringLiteral("%1 error %2 % (limit %3)").arg(c.key).arg(f.err, 0, 'f', 2).arg(f.tolPx, 0, 'f', 2);
            }
            ctx.report(QStringLiteral("release check rejects the wrong Bounce level (expects %1, %2's spring played)").arg(expected, played),
                checked == 2 && allRejected, seen.join(QStringLiteral("; ")));
        }
    }
    ctx.config->setMotionBounce(QStringLiteral("subtle"));
    pump();

    // 3b. The press springs on their real Animators, and the pointer rules (Q3).
    checkPressRules(ctx);
    checkPressCases(ctx);
    checkPeekPress(ctx);

    // 3c. Batch 2 (items 5, 6, 8, 12, 14): every list scenario at every Bounce level. List moves,
    // travel, the drag lift and the reveal scroll never bounce, so the same curves must pass at
    // each level; the New Tab row's press spring does follow Bounce (checked below).
    setTrace(ctx, true); // 3b left the real Animators on; the New Tab row's press is traced here
    QHash<QString, std::pair<Scenario, RunResult>> newTabRuns;
    for (QString const& level : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
        ctx.config->setMotionBounce(level);
        pump();
        QString const tag = QStringLiteral(" [bounce=%1]").arg(level);
        for (QString const& name : kListScenarios) {
            Scenario const s = makeScenario(ctx, name);
            RunResult const r = runScenario(ctx, s, false);
            checkCurves(ctx, s, r, tag);
            if (level == QStringLiteral("subtle"))
                checkListCurvesDiscriminate(ctx, s, r);
            if (name == QStringLiteral("pin") || name == QStringLiteral("to-essentials") || name == QStringLiteral("drag-drop"))
                checkTravelLands(ctx, s, r, tag);
            if (name == QStringLiteral("drag-drop"))
                checkDragDrop(ctx, s, r, tag);
            if (name == QStringLiteral("reveal-row"))
                checkRevealInView(ctx, s, r, tag);
            if (name == QStringLiteral("tab-new"))
                newTabRuns.insert(level, { s, r });
        }
    }
    // The New Tab row's release check tells the Bounce levels apart, like row-press's (3a).
    for (QString const& played : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
        for (QString const& expected : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
            if (played == expected || !newTabRuns.contains(played))
                continue;
            ctx.config->setMotionBounce(expected);
            pump();
            auto const& run = newTabRuns[played];
            bool rejected = false;
            QString seen;
            for (CurveSpec const& c : run.first.curves()) {
                if (c.trigger != QStringLiteral("release new tab") || c.key != QStringLiteral("newTabRowScale"))
                    continue;
                CurveFit const f = fitCurve(run.first, run.second, c);
                rejected = f.problem.isEmpty() && !f.ok();
                seen = QStringLiteral("error %1 % (limit %2)").arg(f.err, 0, 'f', 2).arg(f.tolPx, 0, 'f', 2);
            }
            ctx.report(QStringLiteral("tab-new release check rejects the wrong Bounce level (expects %1, %2's spring played)").arg(expected, played),
                rejected, seen);
        }
    }
    ctx.config->setMotionBounce(QStringLiteral("subtle"));
    pump();

    // 3d. Step 0: reused rows carry nothing over a Space switch.
    checkReuseSpaceSwitch(ctx);

    // 4. The 2 ms budget on the real clock: default session, then a 200-tab Space. The press
    // springs run on their real ScaleAnimators here.
    setTrace(ctx, false);
    auto budgets = [&](QString const& fixture) {
        for (QString const& level : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
            ctx.config->setMotionBounce(level);
            pump();
            for (QString const& name : { QStringLiteral("sidebar-dock"), QStringLiteral("sidebar-reveal"), QStringLiteral("toast"),
                     QStringLiteral("pill-glide"), QStringLiteral("pill-glide-move"), QStringLiteral("row-press") }) {
                if (level != QStringLiteral("subtle")
                    && (name == QStringLiteral("sidebar-dock") || name.startsWith(QStringLiteral("pill-glide"))))
                    continue;
                runBudget(ctx, makeScenario(ctx, name), QStringLiteral(" [%1, bounce=%2]").arg(fixture, level));
            }
            // Batch 2: list motion is the same at every level; tab-new's press spring isn't.
            for (QString const& name : kListScenarios) {
                if (level != QStringLiteral("subtle") && name != QStringLiteral("tab-new"))
                    continue;
                runBudget(ctx, makeScenario(ctx, name), QStringLiteral(" [%1, bounce=%2]").arg(fixture, level));
            }
        }
        ctx.config->setMotionBounce(QStringLiteral("subtle"));
        pump();
    };
    budgets(QStringLiteral("default session"));

    QVector<ImportPlanItem> items;
    items.reserve(kFixtureTabs);
    for (int i = 0; i < kFixtureTabs; ++i) {
        ImportPlanItem it;
        it.url = QStringLiteral("https://motion-fixture.example.test/tab/%1").arg(i);
        it.title = QStringLiteral("Fixture tab %1").arg(i);
        it.forceToday = true;
        items.append(it);
    }
    auto const applied = ctx.tabs->applyImportPlan(ctx.tabs->currentWorkspaceId(), false, {}, items);
    for (int i = 0; i < 20; ++i)
        pump();
    ctx.report(QStringLiteral("fixture %1-tab Space").arg(kFixtureTabs), applied.addedTabs == kFixtureTabs,
        QStringLiteral("%1 unloaded tabs added, %2 tabs in the window").arg(applied.addedTabs).arg(ctx.tabs->rowCount()));
    budgets(QStringLiteral("%1 tabs").arg(kFixtureTabs));

    if (ctx.failures == 0)
        std::cout << "verify-motion: all checks passed\n";
    else
        std::cerr << "verify-motion: " << ctx.failures << " check(s) failed\n";
    return ctx.failures == 0 ? 0 : 1;
}

}
