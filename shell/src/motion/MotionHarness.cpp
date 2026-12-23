#include "motion/MotionHarness.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "importer/ImportTypes.h"
#include "model/DownloadsManager.h"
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
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QProcess>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QUrl>
#include <QVariantAnimation>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <functional>
#include <limits>
#include <memory>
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

// RAV-101: GUI-thread CPU time (nanoseconds), excluding time this thread spent preempted by other
// work on the machine. Returns -1 if unavailable so callers can fall back to wall time.
qint64 threadCpuNsecs()
{
#if defined(CLOCK_THREAD_CPUTIME_ID)
    struct timespec ts {};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        return static_cast<qint64>(ts.tv_sec) * 1000000000LL + static_cast<qint64>(ts.tv_nsec);
#endif
    return -1;
}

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

Shape splineShape(QVariantList const& pts, double durationMs)
{
    QEasingCurve const c = splineEasing(pts);
    return [c, durationMs](double tMs) {
        if (durationMs <= 0.0)
            return tMs >= 0.0 ? 1.0 : 0.0;
        return c.valueForProgress(std::clamp(tMs / durationMs, 0.0, 1.0));
    };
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
    QList<int> essTabs;     // essentials-reflow, tab-into-essentials: four more Essentials (E1..E4)
    QString otherSpace;     // reuse checks: a second Space with its own rows
    // RAV-76 / batch 3: three Spaces (default + Work + Media) for pager scenarios.
    QStringList pagerSpaces;
    QList<int> pagerSpaceActiveTabs;
    bool pagerFixtureReady { false };
    QPointer<QQuickItem> capturedA; // a row captured at a step (it leaves the model, the watch keeps it)
    QPointer<QQuickItem> capturedB;
    QPointF dragPt;

    QQuickItem* sidebarList() const { return item(QStringLiteral("sidebarList")); }
    QQuickItem* spaceStrip() const { return item(QStringLiteral("spaceStrip")); }
    QObject* commandPalette() const { return root->findChild<QObject*>(QStringLiteral("commandPalette")); }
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
        if (ctx.homeTab < 0)
            ctx.homeTab = ctx.tabs->createTab(dataUrl(QStringLiteral("Home")), true, -1, true);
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
    // RAV-76 / batch 3: capture SpaceStrip.traceSnapshot() + active pill / viewport rect per frame.
    bool recordPagerTrace { false };
};

struct Sample {
    int frame { 0 };
    double clockMs { 0 };
    double cpuMs { 0 };        // GUI-thread CPU time (CLOCK_THREAD_CPUTIME_ID): step + polish + sync
    double wallMs { 0 };       // wall-clock time for the same window (reported for information)
    double triggerCpuMs { 0 }; // GUI-thread CPU time of step act() + post-trigger pump() on trigger frames
    double triggerWallMs { 0 };
    bool syncSeen { false };
    QStringList triggers;
    QString lastTrigger;      // the step that fired most recently (for reporting slow frames)
    double sinceTriggerMs { 0 };
    bool animating { false }; // a step fired or a watched value moved this frame
    QVector<double> values;
    QVariantMap pagerSnap;
    QRectF pillSceneRect;
    QRectF viewportSceneRect;
    bool pillVisible { false };
};

struct RunResult {
    QVector<Sample> samples;
    QHash<QString, double> triggerClock; // label -> clock when it fired (between ticks)
    QHash<QString, int> triggerIndex;    // label -> index of the first sample after it fired
    QHash<QString, QVector<double>> valuesBefore; // label -> watched values just before it fired
    QHash<QString, QVector<double>> valuesAfter;  // label -> watched values once it fired (before the next tick)
    QHash<QString, QImage> imageBeforeTrigger;    // label -> rendered frame right before trigger (pager pixel check)
    QHash<QString, QImage> imageAtTrigger;        // label -> rendered frame at trigger (pager pixel check)
    QHash<QString, QImage> imageFirstRestAfter;   // label -> first resting frame after slide settles (web-area trail check)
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
    // Activate t1 before collapsing the folder so RAV-4 does not keep a previously active child visible.
    tabs->setGroupExpanded(ctx.folderId, false);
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
        QStringLiteral("reveal-row"), QStringLiteral("folder-header"), QStringLiteral("drag-into-folder"),
        QStringLiteral("essentials-reflow"), QStringLiteral("tab-into-essentials") };
    return names.contains(name);
}

// Erik's Essentials reflow: four more Essentials after Mail (E1..E4, unloaded), so the grid has two
// rows (3 + 2). Made for the run and closed after it, like reveal-row's rows.
void addEssentialsFixture(Ctx& ctx)
{
    if (!ctx.essTabs.isEmpty())
        return;
    QVector<ImportPlanItem> items;
    for (QString const& title : { QStringLiteral("Calendar"), QStringLiteral("Music"), QStringLiteral("Notes"), QStringLiteral("Maps") }) {
        ImportPlanItem it;
        it.url = QStringLiteral("https://motion-fixture.example.test/essential/%1").arg(title.toLower());
        it.title = title;
        it.isEssential = true;
        items.append(it);
    }
    QSet<int> had;
    for (TabEntry const& e : ctx.tabs->tabs())
        had.insert(e.id);
    ctx.tabs->applyImportPlan(ctx.tabs->currentWorkspaceId(), false, {}, items);
    // In the order the grid shows them (Mail first).
    QList<int> made;
    for (TabEntry const& e : ctx.tabs->tabs())
        if (!had.contains(e.id))
            made << e.id;
    for (int id : made) {
        if (!ctx.tabs->isTabEssential(id))
            ctx.tabs->setTabEssential(id, true);
    }
    ctx.essTabs = made;
    settleFrames(ctx, 40);
}

void removeEssentialsFixture(Ctx& ctx)
{
    for (int id : ctx.essTabs)
        if (tabExists(ctx, id))
            ctx.tabs->closeTab(id);
    ctx.essTabs.clear();
}

// A row tab back where the fixture keeps it: loose, in Today, right after the row before it.
void restoreRowTab(Ctx& ctx, int i)
{
    int const id = ctx.rowTabs.value(i, -1);
    if (id < 0)
        return;
    for (TabEntry const& e : ctx.tabs->tabs()) {
        if (e.id != id)
            continue;
        if (e.isEssential)
            ctx.tabs->setTabEssential(id, false);
        if (!e.groupId.isEmpty())
            ctx.tabs->setTabGroup(id, QString());
        if (e.isPinned)
            ctx.tabs->setTabPinned(id, false);
    }
    if (i > 0)
        ctx.tabs->reorderTabRelative(id, ctx.rowTabs.value(i - 1), true);
    else if (ctx.rowTabs.size() > 1)
        ctx.tabs->reorderTabRelative(id, ctx.rowTabs.value(1), false);
}

QPointF tilePoint(Ctx& ctx, int tabId, double relX, double relY)
{
    QQuickItem* t = ctx.essentialTileFor(tabId);
    return t ? t->mapToScene(QPointF(t->width() * relX, t->height() * relY)) : QPointF(-1, -1);
}

QObject* dragModelOf(Ctx& ctx)
{
    QQuickItem* sidebar = ctx.item(QStringLiteral("sidebar"));
    return sidebar ? sidebar->property("dragModel").value<QObject*>() : nullptr;
}

// The Essentials grid's cell geometry (grid coordinates).
QPointF essentialCell(Ctx& ctx, int cell)
{
    QQuickItem* g = ctx.item(QStringLiteral("essentialsGrid"));
    if (!g)
        return QPointF(kNaN, kNaN);
    double const w = g->property("tileW").toDouble(), h = g->property("tileH").toDouble();
    double const gap = g->property("tileGap").toDouble();
    int const cols = g->property("columns").toInt();
    return QPointF(std::round((cell % cols) * (w + gap)), std::round(std::floor(cell / cols) * (h + gap)));
}

// Qt's Easing.OutCubic (the folder header's hover fill).
Shape outCubicPoly(double durationMs)
{
    return [durationMs](double tMs) {
        double const u = durationMs <= 0.0 ? 1.0 : std::clamp(tMs / durationMs, 0.0, 1.0);
        return 1.0 - std::pow(1.0 - u, 3.0);
    };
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
        // Item 12 and Erik's loose-tab drag (RAV-53): the travelling tab is pressed, lifted (ghost
        // 1.0 -> 1.02 with its shadow over 120 ms), dragged over the lower half of t2 (a slot opens
        // under t2: t3 and every row below slide one row down on gapSlide, the slot fades in), then
        // over the lower half of t1 (the slot moves up under t1: t2 slides down, the slot glides with
        // it), and dropped: it lands in the slot from where it was let go, and the rows the slot had
        // already pushed aside stay still while it closes. The same slot a folder opens.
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
        auto slotItem = [&ctx]() {
            return ctx.sidebarList() ? ctx.sidebarList()->findChild<QQuickItem*>(QStringLiteral("folderDropGapIndicator")) : nullptr;
        };
        s.watches = {
            { QStringLiteral("liftScale"), [dragGhost]() { return (dragGhost && dragGhost->isVisible()) ? dragGhost->scale() : kNaN; } },
            { QStringLiteral("slotY"), [slotItem]() {
                 QQuickItem* g = slotItem();
                 return (g && g->property("activeGap").toBool()) ? g->y() : kNaN;
             } },
            { QStringLiteral("slotOpacity"), [slotItem]() {
                 QQuickItem* g = slotItem();
                 return g ? g->opacity() : kNaN;
             } },
            { QStringLiteral("slotX"), [slotItem]() {
                 QQuickItem* g = slotItem();
                 return g ? g->x() : kNaN;
             } },
            { QStringLiteral("t1Shift"), rowWatch(t.value(0), "shiftY") },
            { QStringLiteral("t2Shift"), rowWatch(t.value(1), "shiftY") },
            { QStringLiteral("t3Shift"), rowWatch(t.value(2), "shiftY") },
            { QStringLiteral("t2Y"), rowY(t.value(1)) },
            { QStringLiteral("t5Y"), rowY(t.value(4)) },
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
            // One row of room: the distance between two rows in the list (rowH + rowGap).
            auto room = [&ctx, t]() -> std::optional<double> {
                QQuickItem* a = ctx.rowFor(t.value(0));
                QQuickItem* b = ctx.rowFor(t.value(1));
                return (a && b) ? std::optional<double>(b->y() - a->y()) : std::nullopt;
            };
            Shape const outCubic = bezierShape(ctx.motionList("outCubicCurve"), gap);
            // The slot opens under t2: t3 slides one row down.
            CurveSpec t3 = curveOf(QStringLiteral("t3Shift"), QStringLiteral("over t2"), gap, outCubic);
            t3.from = []() -> std::optional<double> { return 0.0; };
            t3.to = room;
            // It moves up under t1: t2 slides one row down, and the slot glides up with it.
            CurveSpec t2 = curveOf(QStringLiteral("t2Shift"), QStringLiteral("over t1"), gap, outCubic);
            t2.from = []() -> std::optional<double> { return 0.0; };
            t2.to = room;
            CurveSpec slot = curveOf(QStringLiteral("slotY"), QStringLiteral("over t1"), gap, outCubic);
            slot.from = [&ctx, t]() -> std::optional<double> {
                QQuickItem* r = ctx.rowFor(t.value(2));
                return r ? std::optional<double>(r->y()) : std::nullopt;
            };
            slot.to = [&ctx, t]() -> std::optional<double> {
                QQuickItem* r = ctx.rowFor(t.value(1));
                return r ? std::optional<double>(r->y()) : std::nullopt;
            };
            double const travel = ctx.motionNumber("travel");
            out << t3 << t2 << slot << unitCurve(QStringLiteral("progress"), QStringLiteral("drop"), travel, snappy(travel), 0.0, 1.0);
            return out;
        };
    } else if (name == QStringLiteral("folder-header")) {
        // Erik (RAV-53): only a collapsed folder's header takes the hover fill. The pointer rests
        // on the closed folder's header (the fill fades in on hoverIn), opens it with a click (the
        // fill fades out on hoverOut while the pointer stays), closes it again (back in on hoverIn)
        // and leaves (out on hoverOut).
        s.lengthMs = 1800;
        auto header = [&ctx]() -> QQuickItem* {
            QQuickItem* list = ctx.sidebarList();
            if (!list)
                return nullptr;
            QVariant v;
            QMetaObject::invokeMethod(list, "rowItemForKey", Q_RETURN_ARG(QVariant, v),
                Q_ARG(QVariant, QStringLiteral("group:%1").arg(ctx.folderId)));
            return qobject_cast<QQuickItem*>(v.value<QObject*>());
        };
        auto headerPt = [header]() {
            QQuickItem* h = header();
            return h ? h->mapToScene(QPointF(h->width() * 0.45, h->height() * 0.5)) : QPointF(-1, -1);
        };
        auto click = [window, headerPt]() {
            QPointF const pt = headerPt();
            sendMouse(window, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
            sendMouse(window, QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
        };
        s.steps = {
            { 200, QStringLiteral("hover header"), [window, headerPt]() {
                 sendMouse(window, QEvent::MouseMove, headerPt(), Qt::NoButton, Qt::NoButton);
             } },
            { 500, QStringLiteral("open"), click },
            { 1000, QStringLiteral("close"), click },
            { 1400, QStringLiteral("leave"), [window]() { parkPointer(window); } },
        };
        auto fill = [header]() {
            QQuickItem* h = header();
            QQuickItem* f = h ? findInTree(h, QStringLiteral("groupRowHoverPill")) : nullptr;
            return f ? f->opacity() : kNaN;
        };
        auto ring = [header]() {
            QQuickItem* h = header();
            QQuickItem* f = h ? findInTree(h, QStringLiteral("groupRowFocusRing")) : nullptr;
            return f ? (f->isVisible() ? 1.0 : 0.0) : kNaN;
        };
        s.watches = {
            { QStringLiteral("hoverFill"), fill },
            { QStringLiteral("focusRing"), ring },
            { QStringLiteral("expanded"), [&ctx, gid]() {
                 QQuickItem* list = ctx.sidebarList();
                 QVariant v;
                 if (list)
                     QMetaObject::invokeMethod(list, "isGroupExpanded", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, gid));
                 return v.toBool() ? 1.0 : 0.0;
             } },
        };
        s.curves = [&ctx]() {
            double const in = ctx.motionNumber("hoverInMs");
            double const out = ctx.motionNumber("hoverOutMs");
            QList<CurveSpec> outList;
            outList << unitCurve(QStringLiteral("hoverFill"), QStringLiteral("hover header"), in, outCubicPoly(in), 0.0, 1.0)
                    << unitCurve(QStringLiteral("hoverFill"), QStringLiteral("open"), out, outCubicPoly(out), 1.0, 0.0)
                    << unitCurve(QStringLiteral("hoverFill"), QStringLiteral("close"), in, outCubicPoly(in), 0.0, 1.0)
                    << unitCurve(QStringLiteral("hoverFill"), QStringLiteral("leave"), out, outCubicPoly(out), 1.0, 0.0);
            return outList;
        };
    } else if (name == QStringLiteral("drag-into-folder")) {
        // Erik (RAV-53): a loose tab dragged into a folder gets the same slot, slide-aside and settle
        // as one dragged in the loose list. The folder is open; t3 is dragged over the lower half
        // of c1 (the slot opens under c1, indented like the folder's tabs: c2..c5 slide down), then
        // of c3 (the slot moves down: c2 and c3 slide back up), and dropped: it joins the folder
        // after c3, and c4 and c5, already where the drop puts them, stay still.
        s.lengthMs = 1800;
        s.setup = [&ctx, tabs, gid]() {
            resetListFixture(ctx);
            tabs->setGroupExpanded(gid, true);
            settleFrames(ctx, 60);
            settleRowsStill(ctx);
        };
        s.teardown = [&ctx]() {
            restoreRowTab(ctx, 2);
            resetListFixture(ctx);
        };
        auto at = [&ctx](int tabId, double relY) {
            QQuickItem* r = ctx.rowFor(tabId);
            return r ? r->mapToScene(QPointF(r->width() * 0.4, r->height() * relY)) : QPointF(-1, -1);
        };
        auto move = [window, &ctx](QPointF pt) {
            ctx.dragPt = pt;
            sendMouse(window, QEvent::MouseMove, pt, Qt::NoButton, Qt::LeftButton);
        };
        int const dragged = t.value(2);
        s.steps = {
            { 200, QStringLiteral("press"), [window, &ctx, at, dragged]() {
                 ctx.dragPt = at(dragged, 0.5);
                 sendMouse(window, QEvent::MouseButtonPress, ctx.dragPt, Qt::LeftButton, Qt::LeftButton);
             } },
            { 240, QStringLiteral("nudge"), [&ctx, move]() { move(ctx.dragPt + QPointF(0, -4)); } },
            { 280, QStringLiteral("lift"), [&ctx, move]() { move(ctx.dragPt + QPointF(0, -14)); } },
            { 500, QStringLiteral("over c1"), [move, at, kids]() { move(at(kids.value(0), 0.9)); } },
            { 900, QStringLiteral("over c3"), [move, at, kids]() { move(at(kids.value(2), 0.9)); } },
            { 1300, QStringLiteral("drop"), [window, &ctx]() {
                 sendMouse(window, QEvent::MouseButtonRelease, ctx.dragPt, Qt::LeftButton, Qt::NoButton);
                 parkPointer(window);
             } },
        };
        auto slotItem = [&ctx]() {
            return ctx.sidebarList() ? ctx.sidebarList()->findChild<QQuickItem*>(QStringLiteral("folderDropGapIndicator")) : nullptr;
        };
        s.watches = {
            { QStringLiteral("slotY"), [slotItem]() {
                 QQuickItem* g = slotItem();
                 return (g && g->property("activeGap").toBool()) ? g->y() : kNaN;
             } },
            { QStringLiteral("slotX"), [slotItem]() {
                 QQuickItem* g = slotItem();
                 return (g && g->property("activeGap").toBool()) ? g->x() : kNaN;
             } },
            { QStringLiteral("slotOpacity"), [slotItem]() {
                 QQuickItem* g = slotItem();
                 return g ? g->opacity() : kNaN;
             } },
            { QStringLiteral("c1Shift"), rowWatch(kids.value(0), "shiftY") },
            { QStringLiteral("c2Shift"), rowWatch(kids.value(1), "shiftY") },
            { QStringLiteral("c4Shift"), rowWatch(kids.value(3), "shiftY") },
            { QStringLiteral("c4Y"), rowY(kids.value(3)) },
            { QStringLiteral("c5Y"), rowY(kids.value(4)) },
            { QStringLiteral("inFolder"), [tabs, dragged, gid]() {
                 for (TabEntry const& e : tabs->tabs())
                     if (e.id == dragged)
                         return e.groupId == gid ? 1.0 : 0.0;
                 return kNaN;
             } },
            { QStringLiteral("afterC3"), [&ctx, dragged, kids]() {
                 return tabIndexOf(ctx, dragged) == tabIndexOf(ctx, kids.value(2)) + 1 ? 1.0 : 0.0;
             } },
            { QStringLiteral("progress"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return (g && g->property("flying").toBool()) ? g->property("progress").toDouble() : kNaN;
             } },
            { QStringLiteral("hidden"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return g ? g->property("hiddenTabId").toDouble() : kNaN;
             } },
        };
        s.curves = [&ctx, snappy, kids]() {
            QList<CurveSpec> out;
            double const gap = ctx.motionNumber("gapSlide");
            Shape const outCubic = bezierShape(ctx.motionList("outCubicCurve"), gap);
            auto room = [&ctx, kids]() -> std::optional<double> {
                QQuickItem* a = ctx.rowFor(kids.value(0));
                QQuickItem* b = ctx.rowFor(kids.value(1));
                return (a && b) ? std::optional<double>(b->y() - a->y()) : std::nullopt;
            };
            CurveSpec open = curveOf(QStringLiteral("c2Shift"), QStringLiteral("over c1"), gap, outCubic);
            open.from = []() -> std::optional<double> { return 0.0; };
            open.to = room;
            CurveSpec back = curveOf(QStringLiteral("c2Shift"), QStringLiteral("over c3"), gap, outCubic);
            back.from = room;
            back.to = []() -> std::optional<double> { return 0.0; };
            CurveSpec slot = curveOf(QStringLiteral("slotY"), QStringLiteral("over c3"), gap, outCubic);
            slot.from = [&ctx, kids]() -> std::optional<double> {
                QQuickItem* r = ctx.rowFor(kids.value(1));
                return r ? std::optional<double>(r->y()) : std::nullopt;
            };
            slot.to = [&ctx, kids]() -> std::optional<double> {
                QQuickItem* r = ctx.rowFor(kids.value(3));
                return r ? std::optional<double>(r->y()) : std::nullopt;
            };
            double const travel = ctx.motionNumber("travel");
            out << open << back << slot << unitCurve(QStringLiteral("progress"), QStringLiteral("drop"), travel, snappy(travel), 0.0, 1.0);
            return out;
        };
    } else if (name == QStringLiteral("essentials-reflow")) {
        // Erik (RAV-53): an Essential dragged in its grid. Lifting Mail leaves its ghost slot behind;
        // over Music's right quarter the slot moves after it (Calendar and Music slide one cell
        // left); over the middle of Notes it stacks instead (Notes is the stack target, the slot
        // stays put); over Maps's right quarter the slot goes to the end (Notes moves up a row);
        // dropped, Mail settles into the slot and the others don't move. (Long enough for Playful's
        // release spring after the landing.)
        s.lengthMs = 2500;
        s.setup = [&ctx]() {
            resetListFixture(ctx);
            addEssentialsFixture(ctx);
            settleFrames(ctx, 30);
        };
        s.teardown = [&ctx]() {
            removeEssentialsFixture(ctx);
            resetListFixture(ctx);
        };
        int const mail = ctx.essentialTab;
        auto move = [window, &ctx](QPointF pt) {
            ctx.dragPt = pt;
            sendMouse(window, QEvent::MouseMove, pt, Qt::NoButton, Qt::LeftButton);
        };
        s.steps = {
            { 200, QStringLiteral("press"), [window, &ctx, mail]() {
                 ctx.dragPt = tilePoint(ctx, mail, 0.5, 0.5);
                 sendMouse(window, QEvent::MouseButtonPress, ctx.dragPt, Qt::LeftButton, Qt::LeftButton);
             } },
            { 240, QStringLiteral("nudge"), [&ctx, move]() { move(ctx.dragPt + QPointF(4, 0)); } },
            { 280, QStringLiteral("lift"), [&ctx, move]() { move(ctx.dragPt + QPointF(10, 0)); } },
            { 500, QStringLiteral("over music right"), [&ctx, move]() { move(tilePoint(ctx, ctx.essTabs.value(1), 0.9, 0.5)); } },
            { 800, QStringLiteral("over notes middle"), [&ctx, move]() { move(tilePoint(ctx, ctx.essTabs.value(2), 0.5, 0.5)); } },
            { 1100, QStringLiteral("over maps right"), [&ctx, move]() { move(tilePoint(ctx, ctx.essTabs.value(3), 0.9, 0.5)); } },
            { 1400, QStringLiteral("drop"), [window, &ctx]() {
                 sendMouse(window, QEvent::MouseButtonRelease, ctx.dragPt, Qt::LeftButton, Qt::NoButton);
                 parkPointer(window);
             } },
        };
        auto tileProp = [&ctx](int which, char const* prop) {
            return [&ctx, which, prop]() {
                QQuickItem* t = ctx.essentialTileFor(which < 0 ? ctx.essentialTab : ctx.essTabs.value(which));
                return t ? t->property(prop).toDouble() : kNaN;
            };
        };
        auto ghost = [&ctx](char const* prop) {
            return [&ctx, prop]() {
                QQuickItem* g = ctx.item(QStringLiteral("essentialDropSlot"));
                return g ? g->property(prop).toDouble() : kNaN;
            };
        };
        QQuickItem* dragGhost = ctx.item(QStringLiteral("dragGhost"));
        s.watches = {
            { QStringLiteral("liftScale"), [dragGhost]() { return (dragGhost && dragGhost->isVisible()) ? dragGhost->scale() : kNaN; } },
            { QStringLiteral("calendarX"), tileProp(0, "x") },
            { QStringLiteral("musicX"), tileProp(1, "x") },
            { QStringLiteral("notesX"), tileProp(2, "x") },
            { QStringLiteral("notesY"), tileProp(2, "y") },
            { QStringLiteral("mapsX"), tileProp(3, "x") },
            { QStringLiteral("mailOpacity"), tileProp(-1, "opacity") },
            { QStringLiteral("mailIndex"), tileProp(-1, "slotIndex") },
            // Mail's scale once it shows: while the TravelGhost carries it the tile is hidden
            // (and at rest); it appears already lifted and lets go from there.
            { QStringLiteral("mailScale"), [&ctx]() {
                 QQuickItem* t = ctx.essentialTileFor(ctx.essentialTab);
                 return (t && t->opacity() > 0.01 && t->isVisible()) ? t->scale() : kNaN;
             } },
            { QStringLiteral("slotX"), ghost("x") },
            { QStringLiteral("slotY"), ghost("y") },
            { QStringLiteral("slotOpacity"), ghost("opacity") },
            { QStringLiteral("stackTarget"), [&ctx]() {
                 QObject* d = dragModelOf(ctx);
                 return (d && d->property("dwellKind").toString() == QStringLiteral("essentialStack"))
                     ? d->property("dwellTargetSlotIndex").toDouble() : -1.0;
             } },
            { QStringLiteral("progress"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return (g && g->property("flying").toBool()) ? g->property("progress").toDouble() : kNaN;
             } },
            { QStringLiteral("hidden"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return g ? g->property("hiddenTabId").toDouble() : kNaN;
             } },
        };
        s.curves = [&ctx, emil, snappy]() {
            QList<CurveSpec> out;
            double const lift = ctx.motionNumber("dragLift");
            double const liftTo = ctx.motionNumber("dragLiftScale");
            out << unitCurve(QStringLiteral("liftScale"), QStringLiteral("lift"), lift, emil(lift), 1.0, liftTo, 100.0 / (liftTo - 1.0));
            double const gap = ctx.motionNumber("gapSlide");
            Shape const outCubic = bezierShape(ctx.motionList("outCubicCurve"), gap);
            auto cellX = [&ctx](int c) { return [&ctx, c]() -> std::optional<double> { return essentialCell(ctx, c).x(); }; };
            auto cellY = [&ctx](int c) { return [&ctx, c]() -> std::optional<double> { return essentialCell(ctx, c).y(); }; };
            // Over Music's right quarter: Calendar (cell 1) slides to cell 0, the slot from 0 to 2.
            CurveSpec cal = curveOf(QStringLiteral("calendarX"), QStringLiteral("over music right"), gap, outCubic);
            cal.from = cellX(1);
            cal.to = cellX(0);
            CurveSpec slot = curveOf(QStringLiteral("slotX"), QStringLiteral("over music right"), gap, outCubic);
            slot.from = cellX(0);
            slot.to = cellX(2);
            // Over Maps's right quarter: Notes moves up a row (cell 3 -> 2), the slot to cell 4.
            CurveSpec notes = curveOf(QStringLiteral("notesY"), QStringLiteral("over maps right"), gap, outCubic);
            notes.from = cellY(3);
            notes.to = cellY(2);
            CurveSpec slotY = curveOf(QStringLiteral("slotY"), QStringLiteral("over maps right"), gap, outCubic);
            slotY.from = cellY(2);
            slotY.to = cellY(4);
            double const travel = ctx.motionNumber("travel");
            // Landed, Mail lets go from the drag's lift on the release spring: this one follows Bounce.
            // The release curve is a many-segment spline, so it is held to the spring it was made
            // from, as row-press's release is.
            double const rel = ctx.motionNumber("springRelease");
            QVariantList const rs = ctx.bounceSet().value(QStringLiteral("releaseSpring")).toList();
            CurveSpec land = unitCurve(QStringLiteral("mailScale"), QStringLiteral("drop"), rel,
                springShape(rs.value(0).toDouble(), rs.value(1).toDouble(), rel), liftTo, 1.0, 100.0 / (liftTo - 1.0));
            land.delayMs = travel;
            out << cal << slot << notes << slotY << unitCurve(QStringLiteral("progress"), QStringLiteral("drop"), travel, snappy(travel), 0.0, 1.0)
                << land;
            return out;
        };
    } else if (name == QStringLiteral("tab-into-essentials")) {
        // Erik (RAV-53): a tab dragged from the list into the Essentials grid gets a slot too.
        // Over Calendar's left quarter the slot opens before it: Calendar, Music, Notes and Maps
        // move one cell on (Music down to the second row), and the dropped tab becomes the second
        // Essential, landing in the slot while the others stay still.
        s.lengthMs = 1500;
        s.setup = [&ctx]() {
            resetListFixture(ctx);
            addEssentialsFixture(ctx);
            settleFrames(ctx, 30);
        };
        s.teardown = [&ctx]() {
            restoreRowTab(ctx, 1);
            removeEssentialsFixture(ctx);
            resetListFixture(ctx);
        };
        int const dragged = t.value(1);
        auto at = [&ctx](int tabId, double relY) {
            QQuickItem* r = ctx.rowFor(tabId);
            return r ? r->mapToScene(QPointF(r->width() * 0.4, r->height() * relY)) : QPointF(-1, -1);
        };
        auto move = [window, &ctx](QPointF pt) {
            ctx.dragPt = pt;
            sendMouse(window, QEvent::MouseMove, pt, Qt::NoButton, Qt::LeftButton);
        };
        s.steps = {
            { 200, QStringLiteral("press"), [window, &ctx, at, dragged]() {
                 ctx.dragPt = at(dragged, 0.5);
                 sendMouse(window, QEvent::MouseButtonPress, ctx.dragPt, Qt::LeftButton, Qt::LeftButton);
             } },
            { 240, QStringLiteral("nudge"), [&ctx, move]() { move(ctx.dragPt + QPointF(0, -4)); } },
            { 280, QStringLiteral("lift"), [&ctx, move]() { move(ctx.dragPt + QPointF(0, -14)); } },
            { 500, QStringLiteral("over calendar left"), [&ctx, move]() { move(tilePoint(ctx, ctx.essTabs.value(0), 0.1, 0.5)); } },
            { 900, QStringLiteral("drop"), [window, &ctx]() {
                 sendMouse(window, QEvent::MouseButtonRelease, ctx.dragPt, Qt::LeftButton, Qt::NoButton);
                 parkPointer(window);
             } },
        };
        auto tileProp = [&ctx](int which, char const* prop) {
            return [&ctx, which, prop]() {
                QQuickItem* t = ctx.essentialTileFor(ctx.essTabs.value(which));
                return t ? t->property(prop).toDouble() : kNaN;
            };
        };
        auto ghost = [&ctx](char const* prop) {
            return [&ctx, prop]() {
                QQuickItem* g = ctx.item(QStringLiteral("essentialDropSlot"));
                return g ? g->property(prop).toDouble() : kNaN;
            };
        };
        s.watches = {
            { QStringLiteral("calendarX"), tileProp(0, "x") },
            { QStringLiteral("musicX"), tileProp(1, "x") },
            { QStringLiteral("musicY"), tileProp(1, "y") },
            { QStringLiteral("mapsY"), tileProp(3, "y") },
            { QStringLiteral("slotX"), ghost("x") },
            { QStringLiteral("slotOpacity"), ghost("opacity") },
            { QStringLiteral("gridHeight"), [&ctx]() {
                 QQuickItem* g = ctx.item(QStringLiteral("essentialsGrid"));
                 return g ? g->height() : kNaN;
             } },
            { QStringLiteral("draggedIndex"), [&ctx, dragged]() {
                 QQuickItem* t = ctx.essentialTileFor(dragged);
                 return t ? t->property("slotIndex").toDouble() : -1.0;
             } },
            { QStringLiteral("progress"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return (g && g->property("flying").toBool()) ? g->property("progress").toDouble() : kNaN;
             } },
            { QStringLiteral("hidden"), [&ctx]() {
                 QObject* g = travelGhostOf(ctx);
                 return g ? g->property("hiddenTabId").toDouble() : kNaN;
             } },
        };
        s.curves = [&ctx, snappy]() {
            QList<CurveSpec> out;
            double const gap = ctx.motionNumber("gapSlide");
            Shape const outCubic = bezierShape(ctx.motionList("outCubicCurve"), gap);
            auto cellX = [&ctx](int c) { return [&ctx, c]() -> std::optional<double> { return essentialCell(ctx, c).x(); }; };
            auto cellY = [&ctx](int c) { return [&ctx, c]() -> std::optional<double> { return essentialCell(ctx, c).y(); }; };
            CurveSpec cal = curveOf(QStringLiteral("calendarX"), QStringLiteral("over calendar left"), gap, outCubic);
            cal.from = cellX(1);
            cal.to = cellX(2);
            CurveSpec music = curveOf(QStringLiteral("musicY"), QStringLiteral("over calendar left"), gap, outCubic);
            music.from = cellY(2);
            music.to = cellY(3);
            double const travel = ctx.motionNumber("travel");
            out << cal << music << unitCurve(QStringLiteral("progress"), QStringLiteral("drop"), travel, snappy(travel), 0.0, 1.0);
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

// ---------------------------------------------------------------------------------------------
// RAV-76 / RAV-53 batch 3: Spaces pager, Command Palette, and anchor-origin menus (items 4, 7, 16)

bool isBatch3Scenario(QString const& name)
{
    static QStringList const names { QStringLiteral("space-pick"), QStringLiteral("space-jump"),
        QStringLiteral("space-swipe"), QStringLiteral("space-interrupt"), QStringLiteral("palette-open"),
        QStringLiteral("palette-arrow"), QStringLiteral("palette-scope"), QStringLiteral("menu-open"),
        QStringLiteral("menu-highlight-sweep") };
    return names.contains(name);
}

void ensureBatch3SpaceFixture(Ctx& ctx)
{
    ensureRowFixture(ctx);
    TabManager* tabs = ctx.tabs;
    if (ctx.pagerFixtureReady && ctx.pagerSpaces.size() == 3)
        return;

    QString const ws0 = QStringLiteral("default");
    QString ws1;
    QString ws2;
    for (WorkspaceEntry const& ws : tabs->workspaces()) {
        if (ws.name == QStringLiteral("Work"))
            ws1 = ws.id;
        else if (ws.name == QStringLiteral("Media"))
            ws2 = ws.id;
    }
    if (ws1.isEmpty())
        ws1 = tabs->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#9ece6a")));
    if (ws2.isEmpty())
        ws2 = tabs->createWorkspace(QStringLiteral("Media"), QString(), QColor(QStringLiteral("#bb9af7")));

    QList<std::pair<int, QString>> want;
    auto ensureSpaceTabs = [&](QString const& wsId, QStringList const& titles) -> int {
        int firstId = -1;
        for (TabEntry const& e : tabs->tabs()) {
            if (!e.isEssential && !e.isDraftTab && e.workspaceId == wsId) {
                firstId = e.id;
                break;
            }
        }
        if (firstId < 0) {
            for (QString const& title : titles) {
                int const id = tabs->createTabInWorkspace(wsId, dataUrl(title), false);
                if (firstId < 0)
                    firstId = id;
                want << std::make_pair(id, title);
            }
        }
        return firstId;
    };

    int const a0 = ctx.rowTabs.isEmpty() ? tabs->activeTabId() : ctx.rowTabs.first();
    int const a1 = ensureSpaceTabs(ws1,
        { QStringLiteral("NixOS Manual \u00B7 Flakes"), QStringLiteral("GitHub \u00B7 ravel pull requests"),
            QStringLiteral("Linux cgroup v2"), QStringLiteral("Hacker News") });
    int const a2 = ensureSpaceTabs(ws2,
        { QStringLiteral("Wayland Protocols"), QStringLiteral("Lo-fi beats to compile to"),
            QStringLiteral("MDN \u00B7 View Transitions") });

    if (!want.isEmpty()) {
        settleFrames(ctx, 20);
        waitForTitles(ctx, want, 15000);
    }

    // Seed each Space's lastActiveTabId cleanly so every page shows its active pill during slides.
    tabs->switchWorkspace(ws2);
    if (a2 >= 0)
        tabs->activateTab(a2);
    settleFrames(ctx, 40);
    tabs->switchWorkspace(ws1);
    if (a1 >= 0)
        tabs->activateTab(a1);
    settleFrames(ctx, 40);
    tabs->switchWorkspace(ws0);
    if (a0 >= 0)
        tabs->activateTab(a0);
    settleFrames(ctx, 40);

    ctx.pagerSpaces = { ws0, ws1, ws2 };
    ctx.pagerSpaceActiveTabs = { a0, a1, a2 };
    ctx.pagerFixtureReady = true;
}

int pagerSpaceIndex(Ctx& ctx, QString const& wsId)
{
    QQuickItem* strip = ctx.spaceStrip();
    if (!strip || wsId.isEmpty())
        return -1;
    QVariant v;
    QMetaObject::invokeMethod(strip, "spaceIndexForId", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, wsId));
    return v.toInt();
}

void resetBatch3SpaceFixture(Ctx& ctx, int startSpaceSlot = 0)
{
    ensureBatch3SpaceFixture(ctx);
    QString const targetWs = ctx.pagerSpaces.value(startSpaceSlot, QStringLiteral("default"));
    int const targetTab = ctx.pagerSpaceActiveTabs.value(startSpaceSlot, -1);
    if (ctx.tabs->activeWorkspaceId() != targetWs)
        ctx.tabs->switchWorkspace(targetWs);
    if (targetTab >= 0 && tabExists(ctx, targetTab))
        ctx.tabs->activateTab(targetTab);
    if (QObject* pal = ctx.commandPalette())
        invoke(pal, "closePalette");
    if (QQuickItem* list = ctx.sidebarList())
        invoke(list, "closeContextMenus");
    parkPointer(ctx.window);
    if (QQmlEngine* engine = qmlEngine(ctx.root))
        engine->collectGarbage();
    settleFrames(ctx, 60);
}

QQuickItem* paletteCardOf(Ctx& ctx)
{
    return ctx.item(QStringLiteral("commandPaletteCard"));
}

QQuickItem* paletteHighlightOf(Ctx& ctx)
{
    return ctx.item(QStringLiteral("commandPaletteHighlight"));
}

QQuickItem* paletteScopeChipOf(Ctx& ctx)
{
    return ctx.item(QStringLiteral("commandPaletteScopeChip"));
}

QQuickItem* paletteRowOf(Ctx& ctx, int idx)
{
    return ctx.item(QStringLiteral("commandPaletteRow_%1").arg(idx));
}

QObject* tabContextMenuOf(Ctx& ctx)
{
    QQuickItem* list = ctx.sidebarList();
    return list ? list->findChild<QObject*>(QStringLiteral("tabContextMenu")) : nullptr;
}

QList<QQuickItem*> collectMenuActionRows(QObject* menu)
{
    QList<QQuickItem*> rows;
    if (!menu)
        return rows;
    for (int i = 0; i < 64; ++i) {
        QVariant v;
        if (!QMetaObject::invokeMethod(menu, "rowItemAt", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, i)))
            break;
        QQuickItem* row = qobject_cast<QQuickItem*>(v.value<QObject*>());
        if (!row)
            break;
        if (row->property("isAction").toBool() && row->property("isEnabled").toBool() && row->height() > 0.0)
            rows.append(row);
    }
    return rows;
}

void sendKey(QQuickWindow* window, int key)
{
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &press);
    QCoreApplication::sendEvent(window, &release);
}

QQuickItem* popupItemOf(QObject* popup)
{
    if (!popup)
        return nullptr;
    QQuickItem* content = popup->property("contentItem").value<QQuickItem*>();
    return content ? content->parentItem() : nullptr;
}

// Critically damped spring with initial displacement d0 and initial velocity v0 (pages/s),
// normalized to 0 -> 1 over (fromPos -> toPos).
Shape velocitySpringShape(double d0, double v0, double responseSec)
{
    double const w = (2.0 * std::numbers::pi) / responseSec;
    return [d0, v0, w](double tMs) {
        if (std::abs(d0) < 1e-9)
            return 1.0;
        double const t = std::max(0.0, tMs / 1000.0);
        double const rem = (d0 + (v0 + w * d0) * t) * std::exp(-w * t);
        return 1.0 - (rem / d0);
    };
}

// 40 % down to scopeDipScale, 60 % back to 1.0 (emilEaseOut on both legs), normalized to peak dip.
Shape scopeDipShape(QVariantList const& emilCurve, double totalMs)
{
    double const downMs = std::max(1.0, std::round(totalMs * 0.4));
    double const upMs = std::max(1.0, totalMs - downMs);
    Shape const down = bezierShape(emilCurve, downMs);
    Shape const up = bezierShape(emilCurve, upMs);
    return [downMs, totalMs, down, up](double tMs) {
        if (tMs <= 0.0 || tMs >= totalMs)
            return 0.0;
        if (tMs <= downMs)
            return down(tMs);
        return 1.0 - up(tMs - downMs);
    };
}

void buildBatch3Scenario(Ctx& ctx, Scenario& s)
{
    QString const name = s.name;
    TabManager* tabs = ctx.tabs;
    auto emil = [&ctx](double d) { return bezierShape(ctx.motionList("emilEaseOut"), d); };
    auto easeIn = [&ctx](double d) { return bezierShape(ctx.motionList("easeInCurve"), d); };
    auto snappy = [&ctx](double d) { return bezierShape(ctx.motionList("snappyCurve"), d); };

    s.readAfterRender = true;
    s.startSlackMs = 3 * kFrameMs;

    auto stillItemPos = [&ctx](QString const& objName, bool yAxis) {
        return [&ctx, objName, yAxis]() {
            QQuickItem* it = ctx.item(objName);
            if (!it)
                return kNaN;
            QPointF const p = it->mapToScene(QPointF(0, 0));
            return yAxis ? p.y() : p.x();
        };
    };

    if (name == QStringLiteral("space-pick") || name == QStringLiteral("space-jump")
        || name == QStringLiteral("space-swipe") || name == QStringLiteral("space-interrupt")) {
        ensureBatch3SpaceFixture(ctx);
        s.recordPagerTrace = true;
        QString const ws0 = ctx.pagerSpaces.value(0);
        QString const ws1 = ctx.pagerSpaces.value(1);
        QString const ws2 = ctx.pagerSpaces.value(2);

        s.watches = {
            { QStringLiteral("stripPos"), [&ctx]() {
                 QQuickItem* st = ctx.spaceStrip();
                 return st ? st->property("position").toDouble() : kNaN;
             } },
            { QStringLiteral("activePageX"), [&ctx]() {
                 QQuickItem* st = ctx.spaceStrip();
                 QQuickItem* pg = st ? st->findChild<QQuickItem*>(QStringLiteral("spacePagerActivePage")) : nullptr;
                 return pg ? pg->x() : kNaN;
             } },
            { QStringLiteral("featherPx"), [&ctx]() {
                 QQuickItem* st = ctx.spaceStrip();
                 return st ? st->property("featherPx").toDouble() : kNaN;
             } },
            { QStringLiteral("essentialsX"), stillItemPos(QStringLiteral("essentialsGrid"), false) },
            { QStringLiteral("essentialsY"), stillItemPos(QStringLiteral("essentialsGrid"), true) },
            { QStringLiteral("urlPillX"), stillItemPos(QStringLiteral("urlPill"), false) },
            { QStringLiteral("urlPillY"), stillItemPos(QStringLiteral("urlPill"), true) },
            { QStringLiteral("bottomStripX"), stillItemPos(QStringLiteral("bottomStrip"), false) },
            { QStringLiteral("bottomStripY"), stillItemPos(QStringLiteral("bottomStrip"), true) },
        };

        if (name == QStringLiteral("space-pick")) {
            s.lengthMs = 1900;
            s.setup = [&ctx]() { resetBatch3SpaceFixture(ctx, 0); };
            s.teardown = [&ctx]() { resetBatch3SpaceFixture(ctx, 0); };
            s.steps = {
                { 400, QStringLiteral("pick 1"), [tabs, ws1]() { tabs->switchWorkspace(ws1); } },
                { 1100, QStringLiteral("pick 2"), [tabs, ws2]() { tabs->switchWorkspace(ws2); } },
            };
            s.curves = [&ctx, ws0, ws1, ws2]() {
                double const dur = ctx.motionNumber("springPager");
                double const pitch = ctx.spaceStrip() ? ctx.spaceStrip()->property("pagePitch").toDouble() : 308.0;
                int const i0 = pagerSpaceIndex(ctx, ws0);
                int const i1 = pagerSpaceIndex(ctx, ws1);
                int const i2 = pagerSpaceIndex(ctx, ws2);
                CurveSpec c1 = curveOf(QStringLiteral("stripPos"), QStringLiteral("pick 1"), dur, springShape(0.205, 1.0, dur));
                c1.from = [i0]() -> std::optional<double> { return static_cast<double>(i0); };
                c1.to = [i1]() -> std::optional<double> { return static_cast<double>(i1); };
                c1.pxPerUnit = pitch;
                CurveSpec c2 = curveOf(QStringLiteral("stripPos"), QStringLiteral("pick 2"), dur, springShape(0.205, 1.0, dur));
                c2.from = [i1]() -> std::optional<double> { return static_cast<double>(i1); };
                c2.to = [i2]() -> std::optional<double> { return static_cast<double>(i2); };
                c2.pxPerUnit = pitch;
                return QList<CurveSpec> { c1, c2 };
            };
        } else if (name == QStringLiteral("space-jump")) {
            s.lengthMs = 1100;
            s.setup = [&ctx]() { resetBatch3SpaceFixture(ctx, 2); };
            s.teardown = [&ctx]() { resetBatch3SpaceFixture(ctx, 0); };
            s.steps = {
                { 350, QStringLiteral("jump 0"), [tabs, ws0]() { tabs->switchWorkspace(ws0); } },
            };
            s.curves = [&ctx, ws0, ws2]() {
                double const dur = ctx.motionNumber("springPager");
                double const pitch = ctx.spaceStrip() ? ctx.spaceStrip()->property("pagePitch").toDouble() : 308.0;
                int const i0 = pagerSpaceIndex(ctx, ws0);
                int const i2 = pagerSpaceIndex(ctx, ws2);
                CurveSpec c = curveOf(QStringLiteral("stripPos"), QStringLiteral("jump 0"), dur, springShape(0.205, 1.0, dur));
                c.from = [i2]() -> std::optional<double> { return static_cast<double>(i2); };
                c.to = [i0]() -> std::optional<double> { return static_cast<double>(i0); };
                c.pxPerUnit = pitch;
                return QList<CurveSpec> { c };
            };
        } else if (name == QStringLiteral("space-swipe")) { // space-swipe
            s.lengthMs = 1250;
            s.setup = [&ctx]() { resetBatch3SpaceFixture(ctx, 0); };
            s.teardown = [&ctx]() { resetBatch3SpaceFixture(ctx, 0); };
            s.steps = {
                // Rubber-band past start of Space 0 (0.15 resistance), then release back to Space 0.
                { 180, QStringLiteral("rubber-drag"), [&ctx]() {
                     if (QQuickItem* st = ctx.spaceStrip())
                         invoke(st, "updateSwipe", 100.0, 16.0);
                 } },
                { 250, QStringLiteral("rubber-release"), [&ctx]() {
                     if (QQuickItem* st = ctx.spaceStrip())
                         invoke(st, "endSwipe", 0.0);
                 } },
                // Live 1:1 swipe from Space 0 toward Space 1, then release with finger speed 1.5 pages/s.
                { 560, QStringLiteral("swipe-1"), [&ctx]() {
                     if (QQuickItem* st = ctx.spaceStrip())
                         invoke(st, "updateSwipe", -55.0, 16.0);
                 } },
                { 590, QStringLiteral("swipe-2"), [&ctx]() {
                     if (QQuickItem* st = ctx.spaceStrip())
                         invoke(st, "updateSwipe", -60.0, 16.0);
                 } },
                { 620, QStringLiteral("swipe-3"), [&ctx]() {
                     if (QQuickItem* st = ctx.spaceStrip())
                         invoke(st, "updateSwipe", -60.0, 16.0);
                 } },
                { 650, QStringLiteral("swipe-release"), [&ctx]() {
                     if (QQuickItem* st = ctx.spaceStrip())
                         invoke(st, "endSwipe", 1.5);
                 } },
            };
            s.curves = [&ctx, ws0, ws1]() {
                double const dur = ctx.motionNumber("springPager");
                double const pitch = ctx.spaceStrip() ? ctx.spaceStrip()->property("pagePitch").toDouble() : 308.0;
                int const i0 = pagerSpaceIndex(ctx, ws0);
                int const i1 = pagerSpaceIndex(ctx, ws1);
                double const startPos = static_cast<double>(i0) + 175.0 / pitch;
                double const d0 = startPos - static_cast<double>(i1);
                CurveSpec c = curveOf(QStringLiteral("stripPos"), QStringLiteral("swipe-release"), dur,
                    velocitySpringShape(d0, 1.5, 0.205));
                c.from = [startPos]() -> std::optional<double> { return startPos; };
                c.to = [i1]() -> std::optional<double> { return static_cast<double>(i1); };
                c.pxPerUnit = pitch;
                return QList<CurveSpec> { c };
            };
        } else if (name == QStringLiteral("space-interrupt")) {
            s.lengthMs = 1100;
            s.setup = [&ctx]() { resetBatch3SpaceFixture(ctx, 0); };
            s.teardown = [&ctx]() { resetBatch3SpaceFixture(ctx, 0); };
            s.steps = {
                { 250, QStringLiteral("pick 1"), [tabs, ws1]() { tabs->switchWorkspace(ws1); } },
                { 310, QStringLiteral("pick 2"), [tabs, ws2]() { tabs->switchWorkspace(ws2); } },
                { 370, QStringLiteral("pick 0"), [tabs, ws0]() { tabs->switchWorkspace(ws0); } },
            };
        }
    } else if (name == QStringLiteral("palette-open")) {
        ensureRowFixture(ctx);
        s.lengthMs = 1350;
        s.setup = [&ctx]() {
            if (QObject* pal = ctx.commandPalette())
                invoke(pal, "closePalette");
            parkPointer(ctx.window);
            settleFrames(ctx, 20);
        };
        s.teardown = [&ctx]() {
            if (QObject* pal = ctx.commandPalette())
                invoke(pal, "closePalette");
            settleFrames(ctx, 20);
        };
        s.steps = {
            { 300, QStringLiteral("open"), [&ctx]() { invoke(ctx.root, "openCommandPalette"); } },
            { 1000, QStringLiteral("close"), [&ctx]() {
                 if (QObject* pal = ctx.commandPalette())
                     invoke(pal, "closePalette");
             } },
        };
        s.watches = {
            { QStringLiteral("cardOpacity"), [&ctx]() {
                 QQuickItem* c = paletteCardOf(ctx);
                 return c ? c->property("openOpacity").toDouble() : kNaN;
             } },
            { QStringLiteral("cardScale"), [&ctx]() {
                 QQuickItem* c = paletteCardOf(ctx);
                 return c ? c->property("openScale").toDouble() : kNaN;
             } },
            { QStringLiteral("cardY"), [&ctx]() {
                 QQuickItem* c = paletteCardOf(ctx);
                 return c ? c->property("openY").toDouble() : kNaN;
             } },
            { QStringLiteral("row0Fade"), [&ctx]() {
                 QQuickItem* r = paletteRowOf(ctx, 0);
                 return r ? r->property("rowFade").toDouble() : kNaN;
             } },
            { QStringLiteral("row0Y"), [&ctx]() {
                 QQuickItem* r = paletteRowOf(ctx, 0);
                 return r ? r->property("rowShiftY").toDouble() : kNaN;
             } },
            { QStringLiteral("row3Fade"), [&ctx]() {
                 QQuickItem* r = paletteRowOf(ctx, 3);
                 return r ? r->property("rowFade").toDouble() : kNaN;
             } },
        };
        s.curves = [&ctx, emil, easeIn]() {
            double const inMs = ctx.motionNumber("quick");
            double const outMs = ctx.motionNumber("fast");
            CurveSpec opIn = unitCurve(QStringLiteral("cardOpacity"), QStringLiteral("open"), inMs, emil(inMs), 0.0, 1.0);
            CurveSpec scIn = unitCurve(QStringLiteral("cardScale"), QStringLiteral("open"), inMs, emil(inMs), 0.98, 1.0, 100.0 / 0.02);
            CurveSpec yIn = curveOf(QStringLiteral("cardY"), QStringLiteral("open"), inMs, emil(inMs));
            yIn.from = []() -> std::optional<double> { return -4.0; };
            yIn.to = []() -> std::optional<double> { return 0.0; };
            CurveSpec r0 = unitCurve(QStringLiteral("row0Fade"), QStringLiteral("open"), inMs, emil(inMs), 0.0, 1.0);
            r0.delayMs = 0.0;
            CurveSpec r3 = unitCurve(QStringLiteral("row3Fade"), QStringLiteral("open"), inMs, emil(inMs), 0.0, 1.0);
            r3.delayMs = 3 * 12.0;
            CurveSpec opOut = unitCurve(QStringLiteral("cardOpacity"), QStringLiteral("close"), outMs, easeIn(outMs), 1.0, 0.0);
            CurveSpec scOut = unitCurve(QStringLiteral("cardScale"), QStringLiteral("close"), outMs, easeIn(outMs), 1.0, 0.98, 100.0 / 0.02);
            return QList<CurveSpec> { opIn, scIn, yIn, r0, r3, opOut, scOut };
        };
    } else if (name == QStringLiteral("palette-arrow")) {
        ensureRowFixture(ctx);
        s.lengthMs = 1250;
        s.setup = [&ctx]() {
            invoke(ctx.root, "openCommandPalette");
            settleFrames(ctx, 45);
        };
        s.teardown = [&ctx]() {
            if (QObject* pal = ctx.commandPalette())
                invoke(pal, "closePalette");
            settleFrames(ctx, 20);
        };
        s.steps = {
            { 250, QStringLiteral("down1"), [&ctx]() { invoke(ctx.commandPalette(), "moveSelection", 1); } },
            { 550, QStringLiteral("down2"), [&ctx]() { invoke(ctx.commandPalette(), "moveSelection", 1); } },
            { 850, QStringLiteral("up1"), [&ctx]() { invoke(ctx.commandPalette(), "moveSelection", -1); } },
        };
        s.watches = {
            { QStringLiteral("highlightY"), [&ctx]() {
                 QQuickItem* h = paletteHighlightOf(ctx);
                 return h ? h->y() : kNaN;
             } },
        };
        s.curves = [&ctx]() {
            double const glideMs = ctx.motionNumber("glassHighlightGlide");
            double const resp = ctx.motionNumber("glassHighlightSpringResponse");
            return QList<CurveSpec> {
                curveOf(QStringLiteral("highlightY"), QStringLiteral("down1"), glideMs, springShape(resp, 1.0, glideMs)),
                curveOf(QStringLiteral("highlightY"), QStringLiteral("down2"), glideMs, springShape(resp, 1.0, glideMs)),
                curveOf(QStringLiteral("highlightY"), QStringLiteral("up1"), glideMs, springShape(resp, 1.0, glideMs)),
            };
        };
    } else if (name == QStringLiteral("palette-scope")) {
        ensureRowFixture(ctx);
        s.lengthMs = 850;
        s.setup = [&ctx]() {
            invoke(ctx.root, "openCommandPalette");
            settleFrames(ctx, 45);
        };
        s.teardown = [&ctx]() {
            if (QObject* pal = ctx.commandPalette())
                invoke(pal, "closePalette");
            settleFrames(ctx, 20);
        };
        s.steps = {
            { 250, QStringLiteral("tab-scope"), [&ctx]() { invoke(ctx.commandPalette(), "cycleScope", false); } },
        };
        s.watches = {
            { QStringLiteral("dipScale"), [&ctx]() {
                 QQuickItem* c = paletteCardOf(ctx);
                 return c ? c->property("scopeDipScaleVal").toDouble() : kNaN;
             } },
            { QStringLiteral("chipOpacity"), [&ctx]() {
                 QQuickItem* ch = paletteScopeChipOf(ctx);
                 return ch ? ch->property("chipOpacity").toDouble() : kNaN;
             } },
            { QStringLiteral("chipShiftX"), [&ctx]() {
                 QQuickItem* ch = paletteScopeChipOf(ctx);
                 return ch ? ch->property("chipShiftX").toDouble() : kNaN;
             } },
        };
        s.curves = [&ctx, emil]() {
            double const inMs = ctx.motionNumber("quick");
            CurveSpec op = unitCurve(QStringLiteral("chipOpacity"), QStringLiteral("tab-scope"), inMs, emil(inMs), 0.0, 1.0);
            CurveSpec x = curveOf(QStringLiteral("chipShiftX"), QStringLiteral("tab-scope"), inMs, emil(inMs));
            x.from = []() -> std::optional<double> { return -6.0; };
            x.to = []() -> std::optional<double> { return 0.0; };
            // Dip: 1.0 -> 0.97 -> 1.0 over Motion.scopeDip (120 ms, 40% down / 60% up emil).
            double const dipMs = ctx.motionNumber("scopeDip");
            double const dipTarget = ctx.motionNumber("scopeDipScale");
            CurveSpec dip = unitCurve(QStringLiteral("dipScale"), QStringLiteral("tab-scope"), dipMs,
                scopeDipShape(ctx.motionList("emilEaseOut"), dipMs), 1.0, dipTarget, 100.0 / (1.0 - dipTarget));
            return QList<CurveSpec> { op, x, dip };
        };
    } else if (name == QStringLiteral("menu-open")) {
        ensureRowFixture(ctx);
        s.lengthMs = 1350;
        s.setup = [&ctx]() {
            if (QQuickItem* list = ctx.sidebarList())
                invoke(list, "closeContextMenus");
            parkPointer(ctx.window);
            settleFrames(ctx, 20);
        };
        s.teardown = [&ctx]() {
            if (QQuickItem* list = ctx.sidebarList())
                invoke(list, "closeContextMenus");
            parkPointer(ctx.window);
            settleFrames(ctx, 20);
        };
        s.steps = {
            { 200, QStringLiteral("open-menu"), [&ctx]() {
                 QQuickItem* list = ctx.sidebarList();
                 QQuickItem* row = ctx.rowFor(ctx.rowTabs.value(0));
                 if (list && row) {
                     QMetaObject::invokeMethod(list, "openTabContextMenu",
                         Q_ARG(QVariant, ctx.rowTabs.value(0)),
                         Q_ARG(QVariant, false),
                         Q_ARG(QVariant, QString()),
                         Q_ARG(QVariant, 24.0),
                         Q_ARG(QVariant, 16.0),
                         Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))));
                 }
             } },
            { 520, QStringLiteral("hover-row-1"), [&ctx]() {
                 QObject* menu = tabContextMenuOf(ctx);
                 QList<QQuickItem*> const rows = collectMenuActionRows(menu);
                 if (!rows.isEmpty())
                     QMetaObject::invokeMethod(menu, "setHoveredRow", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(rows.first()))), Q_ARG(QVariant, false));
             } },
            { 700, QStringLiteral("hover-row-2"), [&ctx]() {
                 QObject* menu = tabContextMenuOf(ctx);
                 QList<QQuickItem*> const rows = collectMenuActionRows(menu);
                 if (rows.size() >= 2) {
                     QQuickItem* target = rows.at(std::min<qsizetype>(3, rows.size() - 1));
                     QMetaObject::invokeMethod(menu, "setHoveredRow", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(target))), Q_ARG(QVariant, false));
                 }
             } },
            { 1020, QStringLiteral("close-menu"), [&ctx]() {
                 if (QObject* menu = tabContextMenuOf(ctx))
                     invoke(menu, "close");
             } },
        };
        s.watches = {
            { QStringLiteral("menuOpacity"), [&ctx]() {
                 QObject* menu = tabContextMenuOf(ctx);
                 QQuickItem* pi = popupItemOf(menu);
                 if (!menu || !pi)
                     return kNaN;
                 return menu->property("visible").toBool() ? pi->opacity() : 0.0;
             } },
            { QStringLiteral("menuScale"), [&ctx]() {
                 QObject* menu = tabContextMenuOf(ctx);
                 QQuickItem* pi = popupItemOf(menu);
                 if (!menu || !pi)
                     return kNaN;
                 return menu->property("visible").toBool() ? pi->scale() : ctx.motionNumber("menuLeaveScale");
             } },
            { QStringLiteral("highlightY"), [&ctx]() {
                 QObject* menu = tabContextMenuOf(ctx);
                 QQuickItem* h = menu ? menu->findChild<QQuickItem*>(QStringLiteral("popoverMenuHighlight")) : nullptr;
                 return h ? h->y() : kNaN;
             } },
        };
        s.curves = [&ctx, emil]() {
            double const inMs = ctx.motionNumber("menuIn");
            double const outMs = ctx.motionNumber("menuOut");
            double const fromScale = ctx.motionNumber("menuFromScale");
            double const leaveScale = ctx.motionNumber("menuLeaveScale");
            double const glideMs = ctx.motionNumber("glassHighlightGlide");
            double const resp = ctx.motionNumber("glassHighlightSpringResponse");
            CurveSpec opIn = unitCurve(QStringLiteral("menuOpacity"), QStringLiteral("open-menu"), inMs, emil(inMs), 0.0, 1.0);
            CurveSpec scIn = unitCurve(QStringLiteral("menuScale"), QStringLiteral("open-menu"), inMs,
                splineShape(ctx.motionList("menuInCurve"), inMs), fromScale, 1.0, 100.0 / (1.0 - fromScale));
            CurveSpec gl = curveOf(QStringLiteral("highlightY"), QStringLiteral("hover-row-2"), glideMs,
                springShape(resp, 1.0, glideMs));
            CurveSpec opOut = unitCurve(QStringLiteral("menuOpacity"), QStringLiteral("close-menu"), outMs,
                bezierShape(ctx.motionList("menuOutCurve"), outMs), 1.0, 0.0);
            CurveSpec scOut = unitCurve(QStringLiteral("menuScale"), QStringLiteral("close-menu"), outMs,
                bezierShape(ctx.motionList("menuOutCurve"), outMs), 1.0, leaveScale, 100.0 / (1.0 - leaveScale));
            return QList<CurveSpec> { opIn, scIn, gl, opOut, scOut };
        };
    } else if (name == QStringLiteral("menu-highlight-sweep")) {
        ensureRowFixture(ctx);
        struct SweepState {
            QList<double> rowYs;
            QList<QPointF> rowCenters;
            QList<QPointF> gapCenters;
            double expectedY { kNaN };
            double leavingY { kNaN };
            double moveStartY { kNaN };
            int phase { 0 };
            int moveId { 0 };
        };
        auto st = std::make_shared<SweepState>();
        s.lengthMs = 960;
        s.setup = [&ctx, st]() {
            st->rowYs.clear();
            st->rowCenters.clear();
            st->gapCenters.clear();
            st->expectedY = kNaN;
            st->leavingY = kNaN;
            st->moveStartY = kNaN;
            st->phase = 0;
            st->moveId = 0;
            QQuickItem* list = ctx.sidebarList();
            QQuickItem* row = ctx.rowFor(ctx.rowTabs.value(0));
            if (list)
                invoke(list, "closeContextMenus");
            parkPointer(ctx.window);
            settleFrames(ctx, 20);
            if (list && row) {
                QMetaObject::invokeMethod(list, "openTabContextMenu",
                    Q_ARG(QVariant, ctx.rowTabs.value(0)),
                    Q_ARG(QVariant, false),
                    Q_ARG(QVariant, QString()),
                    Q_ARG(QVariant, 24.0),
                    Q_ARG(QVariant, 16.0),
                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))));
            }
            settleFrames(ctx, 35);
            QObject* menu = tabContextMenuOf(ctx);
            QList<QQuickItem*> const rows = collectMenuActionRows(menu);
            int const count = std::min<int>(6, rows.size());
            for (int i = 0; i < count; ++i) {
                st->rowYs.append(rows[i]->y());
                st->rowCenters.append(centerOf(rows[i]));
                if (i + 1 < count) {
                    double const gap = rows[i + 1]->y() - (rows[i]->y() + rows[i]->height());
                    QPointF const local(rows[i]->width() * 0.5, rows[i]->height() + gap * 0.5);
                    st->gapCenters.append(rows[i]->mapToScene(local));
                }
            }
            if (!st->rowYs.isEmpty()) {
                st->expectedY = st->rowYs.first();
                st->leavingY = st->rowYs.first();
                st->moveStartY = st->rowYs.first();
            }
        };
        s.teardown = [&ctx]() {
            if (QQuickItem* list = ctx.sidebarList())
                invoke(list, "closeContextMenus");
            parkPointer(ctx.window);
            settleFrames(ctx, 20);
        };
        auto readHighlight = [&ctx]() -> QQuickItem* {
            QObject* menu = tabContextMenuOf(ctx);
            return menu ? menu->findChild<QQuickItem*>(QStringLiteral("popoverMenuHighlight")) : nullptr;
        };
        auto enterRow = [&ctx, st, readHighlight](int idx, int nextPhase) {
            if (idx < 0 || idx >= st->rowCenters.size())
                return;
            QQuickItem* h = readHighlight();
            st->phase = nextPhase;
            st->leavingY = st->expectedY;
            st->expectedY = st->rowYs[idx];
            st->moveStartY = h ? h->y() : st->leavingY;
            ++st->moveId;
            sendMouse(ctx.window, QEvent::MouseMove, st->rowCenters[idx], Qt::NoButton, Qt::NoButton);
        };
        auto enterGap = [&ctx, st](int gapIdx) {
            if (gapIdx < 0 || gapIdx >= st->gapCenters.size())
                return;
            sendMouse(ctx.window, QEvent::MouseMove, st->gapCenters[gapIdx], Qt::NoButton, Qt::NoButton);
        };
        s.steps = {
            { 40, QStringLiteral("hover-row-0"), [&ctx, st]() {
                 if (!st->rowCenters.isEmpty())
                     sendMouse(ctx.window, QEvent::MouseMove, st->rowCenters[0], Qt::NoButton, Qt::NoButton);
             } },
            { 160, QStringLiteral("down-gap-0"), [enterGap]() { enterGap(0); } },
            { 170, QStringLiteral("down-row-1"), [enterRow]() { enterRow(1, 1); } },
            { 210, QStringLiteral("down-gap-1"), [enterGap]() { enterGap(1); } },
            { 220, QStringLiteral("down-row-2"), [enterRow]() { enterRow(2, 1); } },
            { 260, QStringLiteral("down-gap-2"), [enterGap]() { enterGap(2); } },
            { 270, QStringLiteral("down-row-3"), [enterRow]() { enterRow(3, 1); } },
            { 310, QStringLiteral("down-gap-3"), [enterGap]() { enterGap(3); } },
            { 320, QStringLiteral("down-row-4"), [enterRow]() { enterRow(4, 1); } },
            { 360, QStringLiteral("down-gap-4"), [enterGap]() { enterGap(4); } },
            { 370, QStringLiteral("down-row-5"), [enterRow]() { enterRow(5, 1); } },
            { 540, QStringLiteral("pause-bottom"), [st]() { st->phase = 2; } },
            { 550, QStringLiteral("up-gap-4"), [enterGap]() { enterGap(4); } },
            { 560, QStringLiteral("up-row-4"), [enterRow]() { enterRow(4, 3); } },
            { 600, QStringLiteral("up-gap-3"), [enterGap]() { enterGap(3); } },
            { 610, QStringLiteral("up-row-3"), [enterRow]() { enterRow(3, 3); } },
            { 650, QStringLiteral("up-gap-2"), [enterGap]() { enterGap(2); } },
            { 660, QStringLiteral("up-row-2"), [enterRow]() { enterRow(2, 3); } },
            { 700, QStringLiteral("up-gap-1"), [enterGap]() { enterGap(1); } },
            { 710, QStringLiteral("up-row-1"), [enterRow]() { enterRow(1, 3); } },
            { 750, QStringLiteral("up-gap-0"), [enterGap]() { enterGap(0); } },
            { 760, QStringLiteral("up-row-0"), [enterRow]() { enterRow(0, 3); } },
            { 930, QStringLiteral("pause-top"), [st]() { st->phase = 4; } },
        };
        s.watches = {
            { QStringLiteral("highlightY"), [readHighlight]() {
                 QQuickItem* h = readHighlight();
                 return h ? h->y() : kNaN;
             } },
            { QStringLiteral("highlightTargetY"), [readHighlight]() {
                 QQuickItem* h = readHighlight();
                 return h ? h->property("targetY").toDouble() : kNaN;
             } },
            { QStringLiteral("highlightOpacity"), [readHighlight]() {
                 QQuickItem* h = readHighlight();
                 return h ? h->opacity() : kNaN;
             } },
            { QStringLiteral("highlightGliding"), [readHighlight]() {
                 QQuickItem* h = readHighlight();
                 return (h && h->property("gliding").toBool()) ? 1.0 : 0.0;
             } },
            { QStringLiteral("expectedRowY"), [st]() { return st->expectedY; } },
            { QStringLiteral("leavingRowY"), [st]() { return st->leavingY; } },
            { QStringLiteral("moveStartY"), [st]() { return st->moveStartY; } },
            { QStringLiteral("sweepPhase"), [st]() { return static_cast<double>(st->phase); } },
            { QStringLiteral("moveId"), [st]() { return static_cast<double>(st->moveId); } },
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
            { QStringLiteral("glassVisible"), [toast]() {
                 auto* bg = toast ? toast->property("glassBackground").value<QQuickItem*>() : nullptr;
                 auto* glass = bg ? bg->findChild<QQuickItem*>(QStringLiteral("glassBackgroundFrosted")) : nullptr;
                 auto* shadow = bg ? bg->findChild<QQuickItem*>(QStringLiteral("glassBackgroundShadow")) : nullptr;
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
            // 220 ms), the Essential (140 ms), then t2 (210 ms). Each tab opens on its release
            // (RAV-263); the pill then glides to t3, fades out for the Essential and fades in at
            // t2. A last press on t2, now the active row, shows the pill sinking with its row.
            s.lengthMs = 4600;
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
                { 3500, QStringLiteral("press active t2"), press(rowAt(t[1])) },
                { 3720, QStringLiteral("release active t2"), release },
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
                pillGlide.trigger = QStringLiteral("release t3");
                pillGlide.durationMs = ctx.motionNumber("pillGlide");
                pillGlide.shape = bezierShape(ctx.motionList("emilEaseOut"), pillGlide.durationMs);
                return QList<CurveSpec> {
                    spring(QStringLiteral("t3Scale"), QStringLiteral("press t3"), pressMs, down, rowScale, rowUnits),
                    pillGlide,
                    spring(QStringLiteral("t3Scale"), QStringLiteral("release t3"), relMs, up, 1.0, rowUnits),
                    spring(QStringLiteral("e1Scale"), QStringLiteral("press e1"), pressMs, down, tileScale, tileUnits),
                    spring(QStringLiteral("e1Scale"), QStringLiteral("release e1"), relMs, up, 1.0, tileUnits),
                    fadeTo(QStringLiteral("release e1"), 1.0, 0.0),
                    spring(QStringLiteral("t2Scale"), QStringLiteral("press t2"), pressMs, down, rowScale, rowUnits),
                    spring(QStringLiteral("t2Scale"), QStringLiteral("release t2"), relMs, up, 1.0, rowUnits),
                    fadeTo(QStringLiteral("release t2"), 0.0, 1.0),
                    spring(QStringLiteral("t2Scale"), QStringLiteral("press active t2"), pressMs, down, rowScale, rowUnits),
                    spring(QStringLiteral("pillScale"), QStringLiteral("press active t2"), pressMs, down, rowScale, rowUnits),
                    spring(QStringLiteral("t2Scale"), QStringLiteral("release active t2"), relMs, up, 1.0, rowUnits),
                    spring(QStringLiteral("pillScale"), QStringLiteral("release active t2"), relMs, up, 1.0, rowUnits),
                };
            };
        }
    }
    if (isListScenario(name))
        buildListScenario(ctx, s);
    if (isBatch3Scenario(name))
        buildBatch3Scenario(ctx, s);
    // The sidebar and toast scenarios run on the session's own tab, as in batch 1a: a row fixture
    // page left active would be resized with the canvas on every dock frame (web view cost, not
    // motion), and would make these budgets depend on which scenarios ran before.
    bool const rowScenario = name == QStringLiteral("pill-glide") || name == QStringLiteral("pill-glide-move")
        || name == QStringLiteral("row-press") || isListScenario(name) || isBatch3Scenario(name);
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
RunResult runScenario(Ctx& ctx, Scenario const& s, QString const& framesDir = QString())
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
    QThread* const guiThread = QThread::currentThread();
    qint64 syncWallEnd = -1;
    qint64 syncCpuEnd = -1;
    auto conn = QObject::connect(ctx.window, &QQuickWindow::afterSynchronizing, ctx.window,
        [&]() {
            syncWallEnd = clock.nsecsElapsed();
            if (QThread::currentThread() == guiThread)
                syncCpuEnd = threadCpuNsecs();
        }, Qt::DirectConnection);

    double const startClock = static_cast<double>(ctx.driver->clockMs());
    double const lengthMs = s.lengthMs;
    int nextStep = 0;
    int frame = 0;
    QVector<double> lastValues(s.watches.size(), 0.0);
    for (int w = 0; w < s.watches.size(); ++w)
        lastValues[w] = s.watches[w].read();
    QString lastLabel = QStringLiteral("start");
    double lastLabelAt = 0.0;
    QImage lastImg;
    QString activePagerTrig;
    bool sawMovingSinceTrig = false;

    while (true) {
        double const now = static_cast<double>(ctx.driver->clockMs()) - startClock;
        if (now > lengthMs)
            break;
        pump();
        QStringList fired;
        qint64 triggerWallNs = 0;
        qint64 triggerCpuNs = 0;
        bool triggerCpuOk = true;
        while (nextStep < s.steps.size() && s.steps[nextStep].atMs <= now) {
            Step const& st = s.steps[nextStep];
            for (int w = 0; w < s.watches.size(); ++w)
                lastValues[w] = s.watches[w].read();
            r.valuesBefore.insert(st.label, lastValues);
            r.triggerClock.insert(st.label, static_cast<double>(ctx.driver->clockMs()) - startClock);
            qint64 const ac0 = threadCpuNsecs();
            qint64 const aw0 = clock.nsecsElapsed();
            st.act();
            qint64 const aw1 = clock.nsecsElapsed();
            qint64 const ac1 = threadCpuNsecs();
            triggerWallNs += (aw1 - aw0);
            if (ac0 >= 0 && ac1 >= ac0)
                triggerCpuNs += (ac1 - ac0);
            else
                triggerCpuOk = false;
            fired << st.label;
            lastLabel = st.label;
            lastLabelAt = now;
            ++nextStep;
        }
        if (!fired.isEmpty()) {
            qint64 const pc0 = threadCpuNsecs();
            qint64 const pw0 = clock.nsecsElapsed();
            pump(); // queued animation starts (QAnimationTimer) and Qt.callLater
            qint64 const pw1 = clock.nsecsElapsed();
            qint64 const pc1 = threadCpuNsecs();
            triggerWallNs += (pw1 - pw0);
            if (pc0 >= 0 && pc1 >= pc0)
                triggerCpuNs += (pc1 - pc0);
            else
                triggerCpuOk = false;
            QVector<double> after(s.watches.size(), 0.0);
            for (int w = 0; w < s.watches.size(); ++w)
                after[w] = s.watches[w].read();
            for (QString const& label : fired)
                r.valuesAfter.insert(label, after);
        }

        Sample smp;
        smp.frame = frame;
        smp.triggers = fired;
        smp.triggerWallMs = static_cast<double>(triggerWallNs) / 1.0e6;
        smp.triggerCpuMs = triggerCpuOk ? (static_cast<double>(triggerCpuNs) / 1.0e6) : smp.triggerWallMs;
        qint64 const c0 = threadCpuNsecs();
        qint64 const t0 = clock.nsecsElapsed();
        ctx.driver->step();
        qint64 const t1 = clock.nsecsElapsed();
        qint64 const c1 = threadCpuNsecs();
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

        syncWallEnd = -1;
        syncCpuEnd = -1;
        qint64 const gc0 = threadCpuNsecs();
        qint64 const g0 = clock.nsecsElapsed();
        QImage const img = ctx.window->grabWindow();
        qint64 const g1 = clock.nsecsElapsed();
        qint64 const gc1 = threadCpuNsecs();
        if (s.readAfterRender)
            readWatches();
        if (s.recordPagerTrace) {
            if (QQuickItem* strip = ctx.spaceStrip()) {
                QVariant snap;
                QMetaObject::invokeMethod(strip, "traceSnapshot", Q_RETURN_ARG(QVariant, snap));
                smp.pagerSnap = plain(snap).toMap();
                if (QQuickItem* vp = strip->findChild<QQuickItem*>(QStringLiteral("spaceStripViewport")))
                    smp.viewportSceneRect = vp->mapRectToScene(vp->boundingRect());
            }
            if (QQuickItem* pill = ctx.pill()) {
                QQuickItem* body = findInTree(pill, QStringLiteral("sidebarActivePillBody"));
                if (body && pill->isVisible() && pill->opacity() > 0.05 && body->width() > 1.0) {
                    smp.pillVisible = true;
                    smp.pillSceneRect = body->mapRectToScene(body->boundingRect());
                }
            }
        }
        smp.syncSeen = syncWallEnd >= g0;
        qint64 const polishSyncWall = smp.syncSeen ? (syncWallEnd - g0) : (g1 - g0);
        smp.wallMs = static_cast<double>((t1 - t0) + polishSyncWall) / 1.0e6;
        bool const cpuValid = c0 >= 0 && c1 >= c0 && gc0 >= 0 && gc1 >= gc0;
        bool const syncCpuValid = smp.syncSeen && syncCpuEnd >= gc0;
        if (cpuValid) {
            qint64 const polishSyncCpu = syncCpuValid ? (syncCpuEnd - gc0) : (gc1 - gc0);
            smp.cpuMs = static_cast<double>((c1 - c0) + polishSyncCpu) / 1.0e6;
        } else {
            smp.cpuMs = smp.wallMs;
        }
        if (!framesDir.isEmpty())
            img.save(QDir(framesDir).filePath(QStringLiteral("%1.png").arg(frame, 5, 10, QLatin1Char('0'))), "PNG");
        for (QString const& label : fired) {
            r.triggerIndex.insert(label, static_cast<int>(r.samples.size()));
            if (s.recordPagerTrace) {
                if (!lastImg.isNull())
                    r.imageBeforeTrigger.insert(label, lastImg);
                r.imageAtTrigger.insert(label, img);
                activePagerTrig = label;
                sawMovingSinceTrig = smp.pagerSnap.value(QStringLiteral("moving")).toBool();
            }
        }
        if (s.recordPagerTrace && !activePagerTrig.isEmpty()) {
            bool const curMoving = smp.pagerSnap.value(QStringLiteral("moving")).toBool();
            bool const curLayerHold = smp.pagerSnap.value(QStringLiteral("layerHold")).toBool();
            if (curMoving) {
                sawMovingSinceTrig = true;
            } else if (sawMovingSinceTrig && !curLayerHold && !r.imageFirstRestAfter.contains(activePagerTrig)) {
                r.imageFirstRestAfter.insert(activePagerTrig, img);
            }
        }
        if (s.recordPagerTrace)
            lastImg = img;
        r.samples.append(smp);
        ++frame;
    }

    QObject::disconnect(conn);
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
    double p50 { 0 }, p95 { 0 }, p99 { 0 }, max { 0 };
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
    b.p99 = pct(0.99);
    b.max = v.last();
    return b;
}

double medianOf(QVector<double> v)
{
    return budgetOf(std::move(v), true).p50;
}

// A JavaScript garbage collection takes a few milliseconds with a big session, and when one runs
// depends on everything the shell allocated before, not on the scenario: the same animation
// passed or failed its max-frame budget as other features added QML. Starting each run with a
// collected heap measures the animation, not where the last collection happened to fall.
void collectGarbage(Ctx& ctx)
{
    if (ctx.engine)
        ctx.engine->collectGarbage();
}

bool runBudget(Ctx& ctx, Scenario const& s, QString const& tag)
{
    collectGarbage(ctx);
    runScenario(ctx, s); // warm-up (first-use allocations, glyph caches)
    // RAV-101: Budgets step at fixed 120 Hz (kFrameMs) and measure GUI-thread CPU time
    // (CLOCK_THREAD_CPUTIME_ID) so OS preemption neither inflates frame times nor skips
    // animating frames (which would shrink the p95 sample count) nor lets competing processes
    // evict caches during inter-frame sleeps. p95 covers animating frames; the spike budget uses
    // the median of the 5 per-run maxima (a real per-run slow frame still fails while a lone
    // one-off jitter outlier does not). Wall-clock numbers are kept in the report as info.
    QVector<double> allCpu;
    QVector<double> movingCpu;
    QVector<double> runMaxCpu;
    QVector<double> allWall;
    QVector<double> movingWall;
    bool syncSeen = true;
    Sample worst;
    int worstRun = -1;
    for (int run = 0; run < kBudgetRuns; ++run) {
        collectGarbage(ctx);
        RunResult const r = runScenario(ctx, s);
        double thisRunMaxCpu = -1.0;
        for (Sample const& smp : r.samples) {
            allCpu.append(smp.cpuMs);
            allWall.append(smp.wallMs);
            if (smp.animating) {
                movingCpu.append(smp.cpuMs);
                movingWall.append(smp.wallMs);
            }
            syncSeen = syncSeen && smp.syncSeen;
            if (smp.cpuMs > thisRunMaxCpu)
                thisRunMaxCpu = smp.cpuMs;
            if (worstRun < 0 || smp.cpuMs > worst.cpuMs) {
                worst = smp;
                worstRun = run;
            }
        }
        if (thisRunMaxCpu >= 0.0)
            runMaxCpu.append(thisRunMaxCpu);
    }
    Budget const bCpu = budgetOf(allCpu, syncSeen);
    Budget const mCpu = budgetOf(movingCpu, syncSeen);
    double const medRunMaxCpu = medianOf(runMaxCpu);
    Budget const bWall = budgetOf(allWall, syncSeen);
    Budget const mWall = budgetOf(movingWall, syncSeen);
    bool const ok = mCpu.frames > 0 && !runMaxCpu.isEmpty()
        && mCpu.p95 <= kBudgetP95Ms && medRunMaxCpu <= kBudgetMaxMs;
    ctx.report(QStringLiteral("budget %1%2").arg(s.name, tag), ok,
        QStringLiteral("%1 frames x %2 runs, %3 animating: cpu p50 %4 ms, p95 %5 ms, p99 %6 ms (animating); run-max median %7 ms, max %8 ms (all frames; limits p95 %9, run-max %10); wall p95 %11 ms, max %12 ms%13")
            .arg(bCpu.frames / kBudgetRuns)
            .arg(kBudgetRuns)
            .arg(mCpu.frames / kBudgetRuns)
            .arg(mCpu.p50, 0, 'f', 3)
            .arg(mCpu.p95, 0, 'f', 3)
            .arg(mCpu.p99, 0, 'f', 3)
            .arg(medRunMaxCpu, 0, 'f', 3)
            .arg(bCpu.max, 0, 'f', 3)
            .arg(kBudgetP95Ms, 0, 'f', 1)
            .arg(kBudgetMaxMs, 0, 'f', 1)
            .arg(mWall.p95, 0, 'f', 3)
            .arg(bWall.max, 0, 'f', 3)
            .arg(bCpu.syncAlwaysSeen ? QString() : QStringLiteral("; some frames had no afterSynchronizing, counted to grab end")));
    if (worstRun >= 0) {
        std::cout << "  slowest cpu frame: run " << (worstRun + 1) << ", frame " << worst.frame << ", "
                  << QString::number(worst.sinceTriggerMs, 'f', 1).toStdString() << " ms after '"
                  << worst.lastTrigger.toStdString() << "': "
                  << QString::number(worst.cpuMs, 'f', 3).toStdString() << " ms cpu ("
                  << QString::number(worst.wallMs, 'f', 3).toStdString() << " ms wall)\n"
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

    // RAV-76 / batch 3 (items 4, 7, 16).
    double ePager = 0.0;
    bool const batch3Tokens = ctx.motionNumber("springPager") == 277
        && splineMatchesSpring(ctx.motionList("criticalCurve"), 0.205, 1.0, 277.0, &ePager)
        && ctx.motionNumber("pagerFeatherPx") == 16
        && ctx.motionNumber("pagerSliverHidePx") == 24
        && ctx.motionNumber("pagerSliverFullPx") == 80
        && ctx.motionNumber("selectionGlide") == 120
        && ctx.motionNumber("menuGlide") == 90
        && ctx.motionNumber("scopeDip") == 120
        && std::abs(ctx.motionNumber("scopeDipScale") - 0.97) < 1e-9;
    ctx.report(QStringLiteral("tokens pager, palette and menus"), batch3Tokens,
        QStringLiteral("springPager 277 ms (err %1), feather 16 px, sliver 24..80 px, selectionGlide 120, menuGlide 90, scopeDip 120/0.97")
            .arg(ePager, 0, 'f', 4));

    // RAV-76 follow-up: menu grow/close and critically damped GlassHighlight spring tokens.
    double eMenuIn = 0.0;
    bool const menuTokens = ctx.motionNumber("menuIn") == 200
        && ctx.motionNumber("menuOut") == 120
        && ctx.motionNumber("menuFadeIn") == 200
        && ctx.motionNumber("menuFadeOut") == 120
        && std::abs(ctx.motionNumber("menuFromScale") - 0.88) < 1e-9
        && std::abs(ctx.motionNumber("menuLeaveScale") - 0.88) < 1e-9
        && std::abs(ctx.motionNumber("menuSubmenuSlidePx") - 4.0) < 1e-9
        && sameList(ctx.motionList("menuInCurve"), ctx.motionList("criticalCurve"))
        && splineMatchesSpring(ctx.motionList("menuInCurve"), 200.0 / 1350.0, 1.0, 200.0, &eMenuIn)
        && sameList(ctx.motionList("menuOutCurve"), ctx.motionList("easeInCurve"))
        && std::abs(ctx.motionNumber("glassHighlightSpringResponse") - 0.09) < 1e-9
        && ctx.motionNumber("glassHighlightGlide") == 122;
    ctx.config->setMotionMode(QStringLiteral("reduced"));
    pump();
    bool const menuReducedOk = ctx.motionNumber("menuIn") == 0
        && ctx.motionNumber("menuOut") == 0
        && ctx.motionNumber("menuFadeIn") == 120
        && ctx.motionNumber("menuFadeOut") == 120
        && ctx.motionNumber("glassHighlightGlide") == 0;
    ctx.config->setMotionMode(QStringLiteral("off"));
    pump();
    bool const menuOffOk = ctx.motionNumber("menuIn") == 0
        && ctx.motionNumber("menuOut") == 0
        && ctx.motionNumber("menuFadeIn") == 0
        && ctx.motionNumber("menuFadeOut") == 0
        && ctx.motionNumber("glassHighlightGlide") == 0;
    ctx.config->setMotionMode(QStringLiteral("full"));
    pump();
    ctx.report(QStringLiteral("tokens menu grow and highlight spring"), menuTokens && menuReducedOk && menuOffOk,
        QStringLiteral("menuIn=200 menuOut=120 scale=0.88 menuInCurveErr=%1 glassHighlightGlide=122 reduced=%2 off=%3")
            .arg(eMenuIn, 0, 'f', 4).arg(menuReducedOk).arg(menuOffOk));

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
void checkBatch3ReducedAndOff(Ctx& ctx, QString const& mode);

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
            RunResult const r = runScenario(ctx, s);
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
            RunResult const r = runScenario(ctx, s);
            bool still = !r.samples.isEmpty();
            for (Sample const& smp : r.samples)
                still = still && std::abs(smp.values[0]) < 1e-6 && std::abs(smp.values[1] - 1.0) < 1e-6;
            ctx.report(QStringLiteral("%1: toast fades without moving or scaling").arg(mode), still);
        }

        // RAV-53 items 1 and 2.
        checkRowsReducedAndOff(ctx, mode);
        checkListReducedAndOff(ctx, mode);
        checkBatch3ReducedAndOff(ctx, mode);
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

// row-press: the page in front stays while the button is held and each tab opens on its release
// (RAV-263), the pill comes back at t2 without a flight, and the pressed fill shows while held.
void checkRowPressBehaviour(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const wt = watchIndex(s, QStringLiteral("activeTab"));
    struct Expect {
        QString press;
        QString release;
        int before;
        int tab;
    };
    int const t1 = ctx.rowTabs.value(0), t2 = ctx.rowTabs.value(1), t3 = ctx.rowTabs.value(2);
    bool onRelease = true;
    QStringList detail;
    for (Expect const& e : QList<Expect> { { QStringLiteral("press t3"), QStringLiteral("release t3"), t1, t3 },
             { QStringLiteral("press e1"), QStringLiteral("release e1"), t3, ctx.essentialTab },
             { QStringLiteral("press t2"), QStringLiteral("release t2"), ctx.essentialTab, t2 } }) {
        int const from = r.triggerIndex.value(e.press, -1);
        int const to = r.triggerIndex.value(e.release, -1);
        bool stays = from >= 0 && to > from;
        for (int i = std::max(from, 0); i < to; ++i)
            stays = stays && static_cast<int>(r.samples[i].values[wt]) == e.before;
        bool const opens = static_cast<int>(r.valuesAfter.value(e.release).value(wt, -1)) == e.tab;
        onRelease = onRelease && stays && opens;
        detail << QStringLiteral("%1: page %2 while held; %3: %4").arg(e.press, stays ? QStringLiteral("stays") : QStringLiteral("changes"),
            e.release, opens ? QStringLiteral("open") : QStringLiteral("not open"));
    }
    ctx.report(QStringLiteral("row-press opens the tab on the release, not before%1").arg(tag), onRelease, detail.join(QStringLiteral(", ")));

    // t2: the pill was hidden (the Essential was active), so it appears at t2, it doesn't fly there.
    int const wy = watchIndex(s, QStringLiteral("pillY"));
    int const w2 = watchIndex(s, QStringLiteral("t2RowY"));
    QVector<double> const after = r.valuesAfter.value(QStringLiteral("release t2"));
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
// Also the pointer rules: nothing opens while the button is held; releasing far outside the row
// cancels the click; a press that becomes a drag springs back at once and opens nothing (RAV-263).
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

    // Real Animator: settles at 0.985 while held, back to 1 after the release. The pill sinks with
    // its own row only, so the second press is on the row the first one opened.
    {
        double const want = ctx.motionNumber("pressScaleRow");
        QQuickItem* row = ctx.rowFor(t[3]);
        QPointF const pt = centerOf(row);
        auto scaleOf = [](QQuickItem* i) { return i ? i->scale() : -1.0; };
        sendMouse(w, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
        pump();
        frames(40); // 333 ms > springPress
        bool const waits = tabs->activeTabId() == t[0];
        double const held = scaleOf(row);
        double const pillAway = scaleOf(ctx.pill());
        sendMouse(w, QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
        pump();
        bool const opens = tabs->activeTabId() == t[3];
        frames(110); // > springRelease at every level
        double const back = scaleOf(row);
        sendMouse(w, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
        pump();
        frames(40);
        double const pillHeld = scaleOf(ctx.pill());
        sendMouse(w, QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
        parkPointer(w);
        frames(110);
        double const pillBack = scaleOf(ctx.pill());
        auto near = [](double a, double b) { return std::abs(a - b) < 1e-6; };
        ctx.report(QStringLiteral("press spring on its ScaleAnimator lands"),
            waits && opens && near(held, want) && near(pillAway, 1.0) && near(back, 1.0) && near(pillHeld, want) && near(pillBack, 1.0),
            QStringLiteral("page stays while held %1, opens on release %2; held row %3 (pressScaleRow %4), after release %5; pill on another row %6, on the pressed row %7, after release %8")
                .arg(waits).arg(opens).arg(held, 0, 'f', 4).arg(want).arg(back, 0, 'f', 4)
                .arg(pillAway, 0, 'f', 4).arg(pillHeld, 0, 'f', 4).arg(pillBack, 0, 'f', 4));
    }

    // Release far outside: the click is cancelled and nothing opens; the row springs back.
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
        bool const ok = pressedNow && released && tabs->activeTabId() == t[0] && row && std::abs(row->scale() - 1.0) < 1e-6 && noDrag;
        ctx.report(QStringLiteral("release far outside the row cancels the click"), ok,
            QStringLiteral("pressed %1, released %2, t1 still open %3, scale %4, no drag %5")
                .arg(pressedNow).arg(released).arg(tabs->activeTabId() == t[0]).arg(row ? row->scale() : -1).arg(noDrag));
        parkPointer(w);
    }

    // A press that becomes a drag: the page in front stays; the row springs back at once. (Held past
    // the time a click may take, so letting go on its own row is a drag put back, not a click.)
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
        bool const stays = tabs->activeTabId() == t[0];
        QThread::msleep(300);
        // Drop it back where it started (cancels nothing else).
        sendMouse(w, QEvent::MouseMove, p0, Qt::NoButton, Qt::LeftButton);
        pump();
        sendMouse(w, QEvent::MouseButtonRelease, p0, Qt::LeftButton, Qt::NoButton);
        pump();
        frames(110);
        bool const ended = !sidebar || !sidebar->property("dragActive").toBool();
        QQuickItem* rowAfter = ctx.rowFor(t[5]);
        bool const ok = dragging && springsBack && stays && ended && tabs->activeTabId() == t[0]
            && rowAfter && std::abs(rowAfter->scale() - 1.0) < 1e-6;
        ctx.report(QStringLiteral("press that becomes a drag opens nothing and springs back"), ok,
            QStringLiteral("drag started %1, press released at drag start %2, t1 in front during drag %3, drag ended %4, t1 in front after %5")
                .arg(dragging).arg(springsBack).arg(stays).arg(ended).arg(tabs->activeTabId() == t[0]));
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

// Must-fix from the 1b review: in the hover sidebar the card stays under a press, so a press can
// become a drag that completes; a plain click opens the tab and dismisses the card, on its release.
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

    // Press on t6: nothing opens yet; the card stays, and a dismissal asked for while the press is
    // held is refused.
    QQuickItem* row = ctx.rowFor(t[5]);
    QPointF const p0 = centerOf(row);
    sendMouse(w, QEvent::MouseMove, p0, Qt::NoButton, Qt::NoButton);
    pump();
    sendMouse(w, QEvent::MouseButtonPress, p0, Qt::LeftButton, Qt::LeftButton);
    pump();
    frames(24); // > the 110 ms hide
    bool const waits = tabs->activeTabId() == t[0];
    bool const stays = peeking();
    bool const held = host->property("sidebarPointerHeld").toBool();
    invoke(host, "dismissSidebarPeek");
    frames(24);
    bool const refused = peeking();
    ctx.report(QStringLiteral("hover sidebar: a press opens nothing yet and the card stays"), open0 && waits && stays && held && refused,
        QStringLiteral("card open before %1, t1 still open %2, card after press %3, press seen held %4, dismissal refused while held %5")
            .arg(open0).arg(waits).arg(stays).arg(held).arg(refused));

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
        dragging && upDuringDrag && dragEnded && reordered && upAfterDrop && tabs->activeTabId() == t[0],
        QStringLiteral("drag active %1, card during drag %2, drag ended %3, t6 now above t2 %4 (rows %5 / %6), card after drop %7, t1 still open %8")
            .arg(dragging).arg(upDuringDrag).arg(dragEnded).arg(reordered).arg(i6).arg(i2).arg(upAfterDrop).arg(tabs->activeTabId() == t[0]));
    tabs->reorderTabRelative(t[5], t[4], true); // put t6 back after t5
    settleFrames(ctx, 30);
    frames(40); // lay the rows out again (and let them finish moving) before aiming at one

    // A plain click: the tab opens and the card goes, both on the release.
    QQuickItem* row4 = ctx.rowFor(t[3]);
    QPointF const p4 = centerOf(row4);
    sendMouse(w, QEvent::MouseMove, p4, Qt::NoButton, Qt::NoButton);
    pump();
    sendMouse(w, QEvent::MouseButtonPress, p4, Qt::LeftButton, Qt::LeftButton);
    pump();
    frames(6);
    bool const upWhileHeld = peeking() && tabs->activeTabId() == t[0];
    sendMouse(w, QEvent::MouseButtonRelease, p4, Qt::LeftButton, Qt::NoButton);
    pump();
    frames(40);
    bool const gone = !peeking();
    ctx.report(QStringLiteral("hover sidebar: a plain click dismisses the card on its release"),
        upWhileHeld && gone && tabs->activeTabId() == t[3],
        QStringLiteral("card up and t1 open while held %1, card gone after release %2, t4 open %3").arg(upWhileHeld).arg(gone).arg(tabs->activeTabId() == t[3]));

    parkPointer(w);
    invoke(host, "dismissSidebarPeek");
    invoke(host, "setSidebarCollapsedTransient", false);
    ctx.config->setSidebarCollapsed(false);
    frames(60);
    tabs->activateTab(t[0]);
    settleFrames(ctx, 40);
}

// The press cases the review asked to protect: nothing opens while a button is held, what the
// release does for each kind of row, and the pill on a Space switch.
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

    // Pinned stack row: a click opens an inactive one (no picker), and opens the picker of an active
    // one; both on the release. A second click closes the picker.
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
        bool const waits = tabs->activeTabId() == t[0];
        release(pt);
        int const opened = tabs->activeTabId();
        bool const opensOnRelease = opened == p1 || opened == p2;
        frames(30);
        bool const noPicker = !popoverOpen();
        press(pt);
        bool const noPickerYet = tabs->activeTabId() == opened && !popoverOpen();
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
        ctx.report(QStringLiteral("pinned stack row: a click opens it, a click on the active one opens its picker"),
            !sid.isEmpty() && row && waits && opensOnRelease && noPicker && noPickerYet && pickerOnRelease && secondCloses,
            QStringLiteral("stack made %1, row %2, inactive: nothing on press %3, opens on release %4 without a picker %5; active: nothing on press %6, picker on release %7, second click closes it %8")
                .arg(!sid.isEmpty()).arg(row != nullptr).arg(waits).arg(opensOnRelease).arg(noPicker).arg(noPickerYet).arg(pickerOnRelease).arg(secondCloses));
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
        bool const waits = tabs->activeTabId() == t[0];
        release(pt);
        int const opened = tabs->activeTabId();
        bool const opensOnRelease = opened == e2 || opened == e3;
        frames(30);
        bool const noPicker = !popoverOpen();
        press(pt);
        bool const noPickerYet = tabs->activeTabId() == opened && !popoverOpen();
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
        ctx.report(QStringLiteral("Essential stack: a click opens it, a click on the active one opens its picker"),
            !sid.isEmpty() && tile && waits && opensOnRelease && noPicker && noPickerYet && pickerOnRelease && secondCloses,
            QStringLiteral("stack made %1, tile %2, inactive: nothing on press %3, opens on release %4 without a picker %5; active: nothing on press %6, picker on release %7, second click closes it %8")
                .arg(!sid.isEmpty()).arg(tile != nullptr).arg(waits).arg(opensOnRelease).arg(noPicker).arg(noPickerYet).arg(pickerOnRelease).arg(secondCloses));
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
// pressed fill still shows; tabs open on the release, as with full motion.
void checkRowsReducedAndOff(Ctx& ctx, QString const& mode)
{
    {
        Scenario const s = makeScenario(ctx, QStringLiteral("pill-glide"));
        RunResult const r = runScenario(ctx, s);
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
        RunResult const r = runScenario(ctx, s);
        bool still = !r.samples.isEmpty();
        for (QString const& key : { QStringLiteral("t3Scale"), QStringLiteral("t2Scale"), QStringLiteral("e1Scale"), QStringLiteral("pillScale") }) {
            int const wi = watchIndex(s, key);
            for (Sample const& smp : r.samples)
                still = still && std::abs(smp.values[wi] - 1.0) < 1e-6;
        }
        ctx.report(QStringLiteral("%1: rows and tiles don't scale").arg(mode), still);
        int const wa = watchIndex(s, QStringLiteral("pillOpacity"));
        int const ie = r.triggerIndex.value(QStringLiteral("release e1"), -1);
        int const it = r.triggerIndex.value(QStringLiteral("release t2"), -1);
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

// drag-drop (item 12, Erik's loose-tab drag): a loose tab's drag opens the folder's slot in the loose
// list, flush with the rows; rows above it stay, rows below slide aside; the drop lands in it (the tab
// now follows t1); the rows the slot had pushed aside stay still while it closes; nothing is left open.
void checkDragDrop(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    int const wi = watchIndex(s, QStringLiteral("droppedIndex"));
    int const w1 = watchIndex(s, QStringLiteral("t1Shift"));
    int const w2 = watchIndex(s, QStringLiteral("t2Shift"));
    int const w3 = watchIndex(s, QStringLiteral("t3Shift"));
    int const wo = watchIndex(s, QStringLiteral("slotOpacity"));
    int const wx = watchIndex(s, QStringLiteral("slotX"));
    int const wsy = watchIndex(s, QStringLiteral("slotY"));
    int const w2y = watchIndex(s, QStringLiteral("t2Y"));
    int const w5y = watchIndex(s, QStringLiteral("t5Y"));
    int const last = static_cast<int>(r.samples.size()) - 1;
    int const t1Index = tabIndexOf(ctx, ctx.rowTabs.first());
    double const dropped = last >= 0 ? r.samples[last].values[wi] : -1;
    // (teardown already put it back; t1's index is the same before and after)
    ctx.report(QStringLiteral("drag-drop drop puts the tab under t1%1").arg(tag), last >= 0 && static_cast<int>(dropped) == t1Index + 1,
        QStringLiteral("dropped at %1, t1 at %2").arg(dropped).arg(t1Index));

    // Just before the drop, the slot is open under t1: fully shown, flush with the loose rows (x 0),
    // at t2's place; t2 and t3 have moved one row down; t1, above the slot, hasn't moved at all.
    int const drop = r.triggerIndex.value(QStringLiteral("drop"), -1);
    int const overT2 = r.triggerIndex.value(QStringLiteral("over t2"), -1);
    QQuickItem* t1Row = ctx.rowFor(ctx.rowTabs.value(0));
    QQuickItem* t2Row = ctx.rowFor(ctx.rowTabs.value(1));
    double const room = (t1Row && t2Row) ? t2Row->y() - t1Row->y() : kNaN;
    if (drop > 0) {
        Sample const& b = r.samples[drop - 1];
        bool const open = b.values[wo] > 0.99 && std::abs(b.values[wx]) < 0.5;
        ctx.report(QStringLiteral("drag-drop a loose tab's drag opens a slot flush with the rows%1").arg(tag), open,
            QStringLiteral("slot opacity %1, x %2").arg(b.values[wo], 0, 'f', 3).arg(b.values[wx], 0, 'f', 1));
        bool const pushed = std::abs(b.values[w2] - room) < 0.5 && std::abs(b.values[w3] - room) < 0.5;
        ctx.report(QStringLiteral("drag-drop neighbours below the slot move aside one row%1").arg(tag), pushed,
            QStringLiteral("t2 %1, t3 %2, one row %3").arg(b.values[w2], 0, 'f', 1).arg(b.values[w3], 0, 'f', 1).arg(room, 0, 'f', 1));
        bool const atT2 = t2Row && std::abs(b.values[wsy] - t2Row->y()) < 0.5;
        ctx.report(QStringLiteral("drag-drop the slot sits where the tab will land%1").arg(tag), atT2,
            QStringLiteral("slot y %1, t2's place %2").arg(b.values[wsy], 0, 'f', 1).arg(t2Row ? t2Row->y() : kNaN, 0, 'f', 1));
    }
    double maxAbove = 0.0;
    for (int i = std::max(0, overT2); i <= last && overT2 >= 0; ++i)
        if (!std::isnan(r.samples[i].values[w1]))
            maxAbove = std::max(maxAbove, std::abs(r.samples[i].values[w1]));
    ctx.report(QStringLiteral("drag-drop rows above the slot stay put%1").arg(tag), overT2 >= 0 && maxAbove < 1e-6,
        QStringLiteral("t1 moved up to %1 px").arg(maxAbove, 0, 'f', 2));

    // The settle: t2 and t5 were already where the drop puts them, so they don't move at all.
    double drift = 0.0;
    if (drop > 0) {
        double const y2 = r.samples[drop - 1].values[w2y], y5 = r.samples[drop - 1].values[w5y];
        for (int i = drop; i <= last; ++i) {
            if (!std::isnan(r.samples[i].values[w2y]))
                drift = std::max(drift, std::abs(r.samples[i].values[w2y] - y2));
            if (!std::isnan(r.samples[i].values[w5y]))
                drift = std::max(drift, std::abs(r.samples[i].values[w5y] - y5));
        }
    }
    ctx.report(QStringLiteral("drag-drop rows the slot pushed aside stay still as it closes%1").arg(tag), drop > 0 && drift < 0.5,
        QStringLiteral("moved up to %1 px after the drop").arg(drift, 0, 'f', 2));

    bool const settled = last >= 0 && std::abs(r.samples[last].values[w3]) < 1e-6 && std::abs(r.samples[last].values[w2]) < 1e-6
        && r.samples[last].values[wo] < 0.01;
    ctx.report(QStringLiteral("drag-drop the slot closes after the drop%1").arg(tag), settled);
}

// The value of watch `key` on the last frame before step `label` fires (or NaN).
double valueBefore(Scenario const& s, RunResult const& r, QString const& label, QString const& key)
{
    int const w = watchIndex(s, key);
    int const i = r.triggerIndex.value(label, -1);
    return (w >= 0 && i > 0) ? r.samples[i - 1].values[w] : kNaN;
}

// The largest change of watch `key` from the frame before step `label` to the end of the run.
double driftAfter(Scenario const& s, RunResult const& r, QString const& label, QString const& key)
{
    int const w = watchIndex(s, key);
    int const i = r.triggerIndex.value(label, -1);
    if (w < 0 || i <= 0)
        return kNaN;
    double const ref = r.samples[i - 1].values[w];
    double drift = 0.0;
    for (int k = i; k < r.samples.size(); ++k)
        if (!std::isnan(r.samples[k].values[w]))
            drift = std::max(drift, std::abs(r.samples[k].values[w] - ref));
    return drift;
}

// folder-header (Erik): a collapsed header shows the hover fill, an open one never does (with the
// pointer still on it), and hovering never shows the keyboard focus ring.
void checkFolderHeader(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    double const collapsedFill = valueBefore(s, r, QStringLiteral("open"), QStringLiteral("hoverFill"));
    double const openFill = valueBefore(s, r, QStringLiteral("close"), QStringLiteral("hoverFill"));
    double const openNow = valueBefore(s, r, QStringLiteral("close"), QStringLiteral("expanded"));
    double const backFill = valueBefore(s, r, QStringLiteral("leave"), QStringLiteral("hoverFill"));
    ctx.report(QStringLiteral("folder-header a collapsed header shows the hover fill%1").arg(tag),
        collapsedFill > 0.99 && backFill > 0.99,
        QStringLiteral("fill %1 before opening, %2 after closing again").arg(collapsedFill, 0, 'f', 3).arg(backFill, 0, 'f', 3));
    ctx.report(QStringLiteral("folder-header an open folder's header has no hover fill under the pointer%1").arg(tag),
        openNow > 0.5 && openFill < 0.01,
        QStringLiteral("open %1, fill %2").arg(openNow).arg(openFill, 0, 'f', 3));
    int const wr = watchIndex(s, QStringLiteral("focusRing"));
    bool ringSeen = false;
    for (Sample const& smp : r.samples)
        ringSeen = ringSeen || smp.values[wr] > 0.5;
    ctx.report(QStringLiteral("folder-header hover never shows the focus ring%1").arg(tag), !ringSeen);
}

// The folder header's focus ring is for the keyboard only: Tab focus shows it, a click's doesn't.
void checkFolderHeaderFocusRing(Ctx& ctx)
{
    resetListFixture(ctx);
    QQuickItem* list = ctx.sidebarList();
    QVariant v;
    if (list)
        QMetaObject::invokeMethod(list, "rowItemForKey", Q_RETURN_ARG(QVariant, v),
            Q_ARG(QVariant, QStringLiteral("group:%1").arg(ctx.folderId)));
    QQuickItem* header = qobject_cast<QQuickItem*>(v.value<QObject*>());
    QQuickItem* ring = header ? findInTree(header, QStringLiteral("groupRowFocusRing")) : nullptr;
    bool tabShows = false, mouseHides = false;
    bool focused = false;
    if (header && ring) {
        // Focus only lands in an active window (offscreen windows start inactive).
        if (!ctx.window->isActive()) {
            ctx.window->requestActivate();
            settleFrames(ctx, 4);
        }
        // Start from focus elsewhere: an earlier click may have left the header focused in its
        // scope, and focusing a focused item again keeps its old reason.
        header->setFocus(false);
        ctx.window->contentItem()->forceActiveFocus(Qt::OtherFocusReason);
        settleFrames(ctx, 2);
        header->forceActiveFocus(Qt::TabFocusReason);
        settleFrames(ctx, 4);
        tabShows = ring->isVisible();
        focused = header->hasActiveFocus();
        // A click on the header (opens the folder; a second click closes it again) never shows the
        // ring, and returns keyboard focus to the active page when Tab had focused it.
        QPointF const at = header->mapToScene(QPointF(header->width() * 0.5, header->height() * 0.5));
        bool hiddenAfterClick = true;
        for (int i = 0; i < 2; ++i) {
            sendMouse(ctx.window, QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
            settleFrames(ctx, 2);
            sendMouse(ctx.window, QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
            settleFrames(ctx, 30);
            auto* activeView = ctx.tabs ? ctx.tabs->activeWebView() : nullptr;
            bool const pageFocused = activeView != nullptr && activeView->hasActiveFocus();
            hiddenAfterClick = hiddenAfterClick && !ring->isVisible() && !header->hasActiveFocus() && pageFocused;
        }
        parkPointer(ctx.window);
        settleFrames(ctx, 30);
        // And a fresh click from outside never shows the ring or leaves focus on the header.
        header->setFocus(false);
        ctx.window->contentItem()->forceActiveFocus(Qt::OtherFocusReason);
        settleFrames(ctx, 2);
        sendMouse(ctx.window, QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
        settleFrames(ctx, 2);
        sendMouse(ctx.window, QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
        settleFrames(ctx, 30);
        {
            auto* activeView = ctx.tabs ? ctx.tabs->activeWebView() : nullptr;
            bool const pageFocused = activeView != nullptr && activeView->hasActiveFocus();
            hiddenAfterClick = hiddenAfterClick && !ring->isVisible() && !header->hasActiveFocus() && pageFocused;
        }
        sendMouse(ctx.window, QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
        settleFrames(ctx, 2);
        sendMouse(ctx.window, QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
        parkPointer(ctx.window);
        settleFrames(ctx, 30);
        mouseHides = hiddenAfterClick;
    }
    ctx.report(QStringLiteral("folder-header focus ring shows for Tab focus only"), tabShows && mouseHides,
        QStringLiteral("Tab focus %1, mouse click %2; header %3, focused %4, window active %5")
            .arg(tabShows ? QStringLiteral("shows it") : QStringLiteral("doesn't show it"),
                mouseHides ? QStringLiteral("hides it and returns focus to page") : QStringLiteral("failed"),
                header ? QString::fromLatin1(header->metaObject()->className()) : QStringLiteral("missing"))
            .arg(focused).arg(ctx.window->isActive()));
    ctx.tabs->focusActiveWebView();
    resetListFixture(ctx);
}

// Erik (RAV-53): the active row's pill, with its 1 px rim and its glow, is never cut at a side.
// `what`'s drawn rect (its bounds, widened by `padX` for a glow drawn outside them) must lie inside
// every clipping ancestor's rect, side to side, and inside the sidebar. Above and below the list
// may clip it (that's scrolling), so only the sides are held.
QString sideClipProblem(Ctx& ctx, QQuickItem* what, double padX)
{
    if (!what)
        return QStringLiteral("item missing");
    QRectF const r = what->mapRectToScene(QRectF(-padX, 0.0, what->width() + 2.0 * padX, what->height()));
    if (r.width() <= 2.0 * padX)
        return QStringLiteral("item has no width");
    QQuickItem* sidebar = ctx.item(QStringLiteral("sidebarContainer"));
    auto outside = [&r](QRectF const& c) { return r.left() < c.left() - 0.5 || r.right() > c.right() + 0.5; };
    for (QQuickItem* a = what->parentItem(); a; a = a->parentItem()) {
        if (!a->clip())
            continue;
        QRectF const c = a->mapRectToScene(a->boundingRect());
        if (outside(c))
            return QStringLiteral("%1 (%2) clips it: drawn x %3..%4, clip x %5..%6")
                .arg(a->objectName().isEmpty() ? QStringLiteral("unnamed") : a->objectName(), QString::fromLatin1(a->metaObject()->className()))
                .arg(r.left(), 0, 'f', 1).arg(r.right(), 0, 'f', 1).arg(c.left(), 0, 'f', 1).arg(c.right(), 0, 'f', 1);
    }
    if (sidebar) {
        QRectF const sb = sidebar->mapRectToScene(sidebar->boundingRect());
        if (outside(sb))
            return QStringLiteral("drawn past the sidebar: x %1..%2, sidebar x %3..%4")
                .arg(r.left(), 0, 'f', 1).arg(r.right(), 0, 'f', 1).arg(sb.left(), 0, 'f', 1).arg(sb.right(), 0, 'f', 1);
    }
    return QString();
}

void checkPillUnclipped(Ctx& ctx)
{
    TabManager* tabs = ctx.tabs;
    RavelConfig* config = ctx.config;
    QString const density0 = config->density();
    int const width0 = config->sidebarWidth();
    QString const side0 = config->sidebarSide();
    auto pillProblem = [&ctx]() {
        QQuickItem* pill = ctx.pill();
        QQuickItem* body = pill ? findInTree(pill, QStringLiteral("sidebarActivePillBody")) : nullptr;
        QQuickItem* halo = body ? findInTree(body, QStringLiteral("tabRowActiveAccentHalo")) : nullptr;
        if (!body || !halo)
            return QStringLiteral("pill missing");
        if (body->opacity() < 0.99 || body->width() < 1.0)
            return QStringLiteral("pill not shown");
        return sideClipProblem(ctx, body, halo->property("padX").toDouble());
    };
    auto report = [&ctx](QString const& what, QString const& problem) {
        ctx.report(QStringLiteral("pill unclipped: %1").arg(what), problem.isEmpty(), problem.isEmpty() ? QStringLiteral("inside") : problem);
    };

    resetListFixture(ctx);
    tabs->activateTab(ctx.rowTabs.value(0));
    for (QString const& density : { QStringLiteral("compact"), QStringLiteral("default"), QStringLiteral("comfortable") }) {
        config->setDensity(density);
        for (int w : { 220, 308, 420 }) {
            config->setSidebarWidth(w);
            settleFrames(ctx, 40);
            report(QStringLiteral("the active row's pill, rim and glow, %1 density, sidebar %2 px").arg(density).arg(w), pillProblem());
        }
    }
    config->setDensity(density0);
    config->setSidebarWidth(width0);
    config->setSidebarSide(QStringLiteral("right"));
    settleFrames(ctx, 40);
    report(QStringLiteral("the active row's pill with the sidebar on the right"), pillProblem());
    config->setSidebarSide(side0);
    settleFrames(ctx, 40);

    // A tab in an open folder (the pill is indented).
    tabs->setGroupExpanded(ctx.folderId, true);
    tabs->activateTab(ctx.folderTabs.value(0));
    settleFrames(ctx, 60);
    report(QStringLiteral("the pill on a tab in an open folder"), pillProblem());

    // The hover sidebar (Peek of a collapsed sidebar): the same list, floating.
    QObject* host = ctx.chromeHost();
    tabs->activateTab(ctx.rowTabs.value(0));
    if (host) {
        invoke(host, "setSidebarCollapsedTransient", true);
        config->setSidebarCollapsed(true);
        settleFrames(ctx, 60);
        invoke(ctx.root, "openSidebarPeek", false);
        settleFrames(ctx, 90);
        report(QStringLiteral("the pill in the hover sidebar"), pillProblem());
        invoke(ctx.root, "dismissSidebarPeek");
        invoke(host, "setSidebarCollapsedTransient", false);
        config->setSidebarCollapsed(false);
        settleFrames(ctx, 90);
    }

    // An active Essential and an active tile in a Pinned tile-grid folder: the tile and its ring.
    tabs->activateTab(ctx.essentialTab);
    settleFrames(ctx, 40);
    QQuickItem* eTile = ctx.essentialTileFor(ctx.essentialTab);
    report(QStringLiteral("an active Essential tile and its ring"),
        sideClipProblem(ctx, eTile ? findInTree(eTile, QStringLiteral("tileSurface")) : nullptr, 0.0));
    tabs->setGroupViewMode(ctx.folderId, QStringLiteral("grid"));
    tabs->setGroupExpanded(ctx.folderId, true);
    tabs->activateTab(ctx.folderTabs.value(0));
    settleFrames(ctx, 80);
    QQuickItem* list = ctx.sidebarList();
    QVariant gv;
    if (list)
        QMetaObject::invokeMethod(list, "rowItemForTileGrid", Q_RETURN_ARG(QVariant, gv), Q_ARG(QVariant, ctx.folderId));
    QQuickItem* grid = qobject_cast<QQuickItem*>(gv.value<QObject*>());
    QQuickItem* fTile = nullptr;
    if (grid) {
        QVariant tv;
        QMetaObject::invokeMethod(grid, "tileItemForTab", Q_RETURN_ARG(QVariant, tv), Q_ARG(QVariant, ctx.folderTabs.value(0)));
        fTile = qobject_cast<QQuickItem*>(tv.value<QObject*>());
    }
    report(QStringLiteral("an active tile in a tile-grid folder and its ring"),
        sideClipProblem(ctx, fTile ? findInTree(fTile, QStringLiteral("tileSurface")) : nullptr, 0.0));
    tabs->setGroupViewMode(ctx.folderId, QStringLiteral("list"));
    resetListFixture(ctx);
}

// drag-into-folder (Erik): the slot sits inside the folder (indented like its tabs), the tab joins
// the folder after c3, and c4 and c5 stay still while the slot closes.
void checkDragIntoFolder(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    double const x = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("slotX"));
    double const o = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("slotOpacity"));
    ctx.report(QStringLiteral("drag-into-folder the slot opens inside the folder, indented%1").arg(tag), o > 0.99 && std::abs(x - 14.0) < 0.5,
        QStringLiteral("slot x %1, opacity %2").arg(x, 0, 'f', 1).arg(o, 0, 'f', 3));
    double const shifted = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("c4Shift"));
    double const above = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("c1Shift"));
    ctx.report(QStringLiteral("drag-into-folder tabs below the slot move aside, above it stay%1").arg(tag),
        shifted > 20.0 && std::abs(above) < 1e-6, QStringLiteral("c4 %1, c1 %2").arg(shifted, 0, 'f', 1).arg(above, 0, 'f', 1));
    int const last = static_cast<int>(r.samples.size()) - 1;
    bool const joined = last >= 0 && r.samples[last].values[watchIndex(s, QStringLiteral("inFolder"))] > 0.5
        && r.samples[last].values[watchIndex(s, QStringLiteral("afterC3"))] > 0.5;
    ctx.report(QStringLiteral("drag-into-folder the tab joins the folder after c3%1").arg(tag), joined);
    double const drift = std::max(driftAfter(s, r, QStringLiteral("drop"), QStringLiteral("c4Y")),
        driftAfter(s, r, QStringLiteral("drop"), QStringLiteral("c5Y")));
    ctx.report(QStringLiteral("drag-into-folder tabs the slot pushed aside stay still as it closes%1").arg(tag), drift < 0.5,
        QStringLiteral("moved up to %1 px after the drop").arg(drift, 0, 'f', 2));
}

// essentials-reflow (Erik): lifting leaves the ghost slot behind, tiles move while dragging, the
// ghost sits at the right cell, the middle of a tile stacks (the slot stays) while its edges move
// the slot, and the drop settles Mail into the slot while the other tiles stay still.
void checkEssentialsReflow(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    auto near = [](double a, double b) { return !std::isnan(a) && std::abs(a - b) < 0.5; };
    QPointF const c0 = essentialCell(ctx, 0), c2 = essentialCell(ctx, 2), c4 = essentialCell(ctx, 4);
    double const liftedOpacity = valueBefore(s, r, QStringLiteral("over music right"), QStringLiteral("mailOpacity"));
    double const ghostAtHome = valueBefore(s, r, QStringLiteral("over music right"), QStringLiteral("slotX"));
    double const ghostShown = valueBefore(s, r, QStringLiteral("over music right"), QStringLiteral("slotOpacity"));
    ctx.report(QStringLiteral("essentials-reflow lifting a tile leaves its ghost slot in its place%1").arg(tag),
        liftedOpacity < 0.01 && ghostShown > 0.99 && near(ghostAtHome, c0.x()),
        QStringLiteral("tile opacity %1, ghost opacity %2 at x %3").arg(liftedOpacity, 0, 'f', 2).arg(ghostShown, 0, 'f', 2).arg(ghostAtHome, 0, 'f', 1));

    double const calX = valueBefore(s, r, QStringLiteral("over notes middle"), QStringLiteral("calendarX"));
    double const musX = valueBefore(s, r, QStringLiteral("over notes middle"), QStringLiteral("musicX"));
    double const gX = valueBefore(s, r, QStringLiteral("over notes middle"), QStringLiteral("slotX"));
    ctx.report(QStringLiteral("essentials-reflow tiles move aside during the drag and the ghost sits after Music%1").arg(tag),
        near(calX, c0.x()) && near(musX, essentialCell(ctx, 1).x()) && near(gX, c2.x()),
        QStringLiteral("Calendar x %1, Music x %2, ghost x %3 (cells 0, 1, 2)").arg(calX, 0, 'f', 1).arg(musX, 0, 'f', 1).arg(gX, 0, 'f', 1));

    double const stackTarget = valueBefore(s, r, QStringLiteral("over maps right"), QStringLiteral("stackTarget"));
    double const gXmid = valueBefore(s, r, QStringLiteral("over maps right"), QStringLiteral("slotX"));
    double const gYmid = valueBefore(s, r, QStringLiteral("over maps right"), QStringLiteral("slotY"));
    ctx.report(QStringLiteral("essentials-reflow the middle of a tile stacks onto it and leaves the slot%1").arg(tag),
        static_cast<int>(stackTarget) == 3 && near(gXmid, c2.x()) && near(gYmid, c2.y()),
        QStringLiteral("stack target %1 (Notes is 3), ghost at %2,%3").arg(stackTarget).arg(gXmid, 0, 'f', 1).arg(gYmid, 0, 'f', 1));

    double const gXend = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("slotX"));
    double const gYend = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("slotY"));
    double const notesY = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("notesY"));
    double const noStack = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("stackTarget"));
    ctx.report(QStringLiteral("essentials-reflow an edge moves the slot (to the end, across rows)%1").arg(tag),
        near(gXend, c4.x()) && near(gYend, c4.y()) && near(notesY, c2.y()) && noStack < 0,
        QStringLiteral("ghost at %1,%2 (cell 4 %3,%4), Notes y %5, stack target %6").arg(gXend, 0, 'f', 1).arg(gYend, 0, 'f', 1)
            .arg(c4.x()).arg(c4.y()).arg(notesY, 0, 'f', 1).arg(noStack));

    int const last = static_cast<int>(r.samples.size()) - 1;
    double const mailIndex = last >= 0 ? r.samples[last].values[watchIndex(s, QStringLiteral("mailIndex"))] : kNaN;
    ctx.report(QStringLiteral("essentials-reflow the drop puts Mail in the slot%1").arg(tag), static_cast<int>(mailIndex) == 4,
        QStringLiteral("Mail at %1").arg(mailIndex));
    double drift = 0.0;
    for (QString const& k : { QStringLiteral("calendarX"), QStringLiteral("musicX"), QStringLiteral("notesX"), QStringLiteral("notesY"),
             QStringLiteral("mapsX") })
        drift = std::max(drift, driftAfter(s, r, QStringLiteral("drop"), k));
    ctx.report(QStringLiteral("essentials-reflow the other tiles stay still as Mail settles%1").arg(tag), drift < 0.5,
        QStringLiteral("moved up to %1 px after the drop").arg(drift, 0, 'f', 2));
    double const endGhost = last >= 0 ? r.samples[last].values[watchIndex(s, QStringLiteral("slotOpacity"))] : kNaN;
    ctx.report(QStringLiteral("essentials-reflow the ghost slot is gone after the drop%1").arg(tag), endGhost < 0.01);
}

// tab-into-essentials (Erik): a tab from the list opens the slot before Calendar; the others move a
// cell on (across rows); the tab becomes the second Essential; the others stay still as it lands.
void checkTabIntoEssentials(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    auto near = [](double a, double b) { return !std::isnan(a) && std::abs(a - b) < 0.5; };
    double const gX = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("slotX"));
    double const gO = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("slotOpacity"));
    double const musY = valueBefore(s, r, QStringLiteral("drop"), QStringLiteral("musicY"));
    ctx.report(QStringLiteral("tab-into-essentials the ghost opens before Calendar and the tiles move on%1").arg(tag),
        gO > 0.99 && near(gX, essentialCell(ctx, 1).x()) && near(musY, essentialCell(ctx, 3).y()),
        QStringLiteral("ghost x %1 (cell 1 %2), Music y %3 (row 2 %4)").arg(gX, 0, 'f', 1).arg(essentialCell(ctx, 1).x())
            .arg(musY, 0, 'f', 1).arg(essentialCell(ctx, 3).y()));
    int const last = static_cast<int>(r.samples.size()) - 1;
    double const idx = last >= 0 ? r.samples[last].values[watchIndex(s, QStringLiteral("draggedIndex"))] : kNaN;
    ctx.report(QStringLiteral("tab-into-essentials the tab becomes the second Essential%1").arg(tag), static_cast<int>(idx) == 1,
        QStringLiteral("at %1").arg(idx));
    double drift = 0.0;
    for (QString const& k : { QStringLiteral("calendarX"), QStringLiteral("musicX"), QStringLiteral("musicY"), QStringLiteral("mapsY") })
        drift = std::max(drift, driftAfter(s, r, QStringLiteral("drop"), k));
    ctx.report(QStringLiteral("tab-into-essentials the other tiles stay still as it lands%1").arg(tag), drift < 0.5,
        QStringLiteral("moved up to %1 px after the drop").arg(drift, 0, 'f', 2));
}

// Erik's other drag paths, with real pointer events on the fixed clock: out of a folder into the
// loose list, across the divider into Pinned, a cancelled drag (Escape) gliding back, and a Pinned
// tile-grid folder reflowing around its ghost slot.
void checkDragPaths(Ctx& ctx)
{
    TabManager* tabs = ctx.tabs;
    QQuickWindow* window = ctx.window;
    QList<int> const t = ctx.rowTabs;
    QList<int> const kids = ctx.folderTabs;
    QString const gid = ctx.folderId;
    // The list applies model changes at its next layout; lay it out first so a row looked up by
    // index really is that tab's row (as SidebarList.activeRowItem does).
    auto layOut = [&ctx]() {
        if (QQuickItem* view = listViewOf(ctx))
            QMetaObject::invokeMethod(view, "forceLayout");
    };
    auto rowPt = [&ctx, layOut](int tabId, double relY) {
        layOut();
        QQuickItem* r = ctx.rowFor(tabId);
        if (r && r->property("tabId").isValid() && r->property("tabId").toInt() != tabId)
            r = nullptr;
        return r ? r->mapToScene(QPointF(r->width() * 0.4, r->height() * relY)) : QPointF(-1, -1);
    };
    auto press = [&ctx, window](QPointF pt) {
        sendMouse(window, QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton);
        settleFrames(ctx, 2);
        sendMouse(window, QEvent::MouseMove, pt + QPointF(0, -4), Qt::NoButton, Qt::LeftButton);
        settleFrames(ctx, 2);
        sendMouse(window, QEvent::MouseMove, pt + QPointF(0, -14), Qt::NoButton, Qt::LeftButton);
        // Let the slot the lift opened finish making room: later points are taken where rows are drawn.
        settleFrames(ctx, 30);
    };
    auto moveTo = [&ctx, window](QPointF pt) {
        sendMouse(window, QEvent::MouseMove, pt, Qt::NoButton, Qt::LeftButton);
        settleFrames(ctx, 30);
    };
    auto release = [&ctx, window](QPointF pt) {
        sendMouse(window, QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton);
        parkPointer(window);
        settleFrames(ctx, 80);
    };
    QQuickItem* list = ctx.sidebarList();
    QQuickItem* slot = list ? list->findChild<QQuickItem*>(QStringLiteral("folderDropGapIndicator")) : nullptr;
    auto entry = [tabs](int id) {
        for (TabEntry const& e : tabs->tabs())
            if (e.id == id)
                return e;
        return TabEntry {};
    };

    // 1. A folder's tab out into the loose list: the slot opens flush with the loose rows under t1.
    resetListFixture(ctx);
    tabs->setGroupExpanded(gid, true);
    settleFrames(ctx, 60);
    int const kid = kids.value(1);
    QPointF const from = rowPt(kid, 0.5);
    press(from);
    QPointF const over = rowPt(t.value(0), 0.85);
    moveTo(over);
    bool const looseSlot = slot && slot->property("activeGap").toBool() && std::abs(slot->x()) < 0.5;
    QQuickItem* t2Row = ctx.rowFor(t.value(1));
    double const t2Shift = t2Row ? t2Row->property("shiftY").toDouble() : kNaN;
    QObject* dm = dragModelOf(ctx);
    QString const dwell = dm ? dm->property("dwellKind").toString() : QStringLiteral("?");
    QString const ready = dm ? QStringLiteral("ready %1 anchor %2 after %3 fallback '%4'").arg(dm->property("dwellReady").toBool())
        .arg(dm->property("dragFolderAnchorTabId").toInt()).arg(dm->property("dragFolderInsertAfter").toBool()).arg(dm->property("listSlotFallback").toString()) : QString();
    release(over);
    QString const afterRelease = dm ? QStringLiteral("active after %1").arg(dm->property("active").toBool()) : QString();
    TabEntry const out = entry(kid);
    bool const leftFolder = out.groupId.isEmpty() && tabIndexOf(ctx, kid) == tabIndexOf(ctx, t.value(0)) + 1;
    ctx.report(QStringLiteral("drag path: a folder's tab dragged out opens the loose slot and lands in it"),
        looseSlot && t2Shift > 20.0 && leftFolder,
        QStringLiteral("loose slot %1, t2 moved %2 px, left the folder after t1 %3 (dwell '%4', folder '%5', at %6, t1 at %7)")
            .arg(looseSlot).arg(t2Shift, 0, 'f', 1).arg(leftFolder).arg(dwell, out.groupId)
            .arg(tabIndexOf(ctx, kid)).arg(tabIndexOf(ctx, t.value(0))) + QStringLiteral("; %1; %2; kid %3 t1 %4").arg(ready, afterRelease).arg(kid).arg(t.value(0)));
    tabs->reorderTabRelative(kid, kids.value(0), true); // back into the folder after c1
    resetListFixture(ctx);

    // 2. Across the divider into Pinned: over the divider the slot opens above it; the tab is pinned.
    int const crossing = t.value(3);
    press(rowPt(crossing, 0.5));
    QVariant dv;
    QMetaObject::invokeMethod(list, "dividerRowItem", Q_RETURN_ARG(QVariant, dv));
    QQuickItem* divider = qobject_cast<QQuickItem*>(dv.value<QObject*>());
    QPointF const onDivider = divider ? divider->mapToScene(QPointF(divider->width() * 0.4, divider->height() * 0.5)) : QPointF(-1, -1);
    moveTo(onDivider);
    bool const slotAbove = slot && slot->property("activeGap").toBool() && divider
        && std::abs(slot->y() - divider->y()) < 0.5;
    release(onDivider);
    bool const pinned = entry(crossing).isPinned;
    ctx.report(QStringLiteral("drag path: across the divider the slot opens above it and the tab is pinned"), slotAbove && pinned,
        QStringLiteral("slot above the divider %1, pinned %2").arg(slotAbove).arg(pinned));
    restoreRowTab(ctx, 3);
    resetListFixture(ctx);

    // 3. Escape: the rows that made room glide back (on gapSlide, not at once) and nothing moves.
    int const order = tabIndexOf(ctx, t.value(1));
    press(rowPt(t.value(1), 0.5));
    moveTo(rowPt(t.value(3), 0.85));
    QQuickItem* t5Row = ctx.rowFor(t.value(4));
    double const before = t5Row ? t5Row->property("shiftY").toDouble() : kNaN;
    QObject* dm3 = dragModelOf(ctx);
    QString const state3 = QStringLiteral("active %1, dwell '%2', slot index %3")
        .arg(dm3 ? dm3->property("active").toBool() : false)
        .arg(dm3 ? dm3->property("dwellKind").toString() : QStringLiteral("?"))
        .arg(list ? list->property("dragFolderInsertIndex").toInt() : -9);
    QObject* host = ctx.chromeHost();
    if (host)
        QMetaObject::invokeMethod(host, "cancelActiveSidebarDrag");
    settleFrames(ctx, 3);
    double const mid = t5Row ? t5Row->property("shiftY").toDouble() : kNaN;
    settleFrames(ctx, 40);
    double const after = t5Row ? t5Row->property("shiftY").toDouble() : kNaN;
    sendMouse(window, QEvent::MouseButtonRelease, rowPt(t.value(3), 0.85), Qt::LeftButton, Qt::NoButton);
    parkPointer(window);
    settleFrames(ctx, 60);
    bool const glided = before > 20.0 && mid > 0.5 && mid < before - 0.5 && std::abs(after) < 1e-6;
    ctx.report(QStringLiteral("drag path: Escape closes the slot and the rows glide back"),
        glided && tabIndexOf(ctx, t.value(1)) == order,
        QStringLiteral("t5 offset %1 -> %2 three frames later -> %3; t2 kept its place %4; %5")
            .arg(before, 0, 'f', 1).arg(mid, 0, 'f', 1).arg(after, 0, 'f', 1).arg(tabIndexOf(ctx, t.value(1)) == order).arg(state3));
    resetListFixture(ctx);

    // 4. A Pinned tile-grid folder: dragging c1's tile over c3's right quarter opens the ghost after
    // c3 (c2 and c3 move a cell back); dropped, c1 follows c3.
    tabs->setGroupViewMode(gid, QStringLiteral("grid"));
    tabs->setGroupExpanded(gid, true);
    settleFrames(ctx, 80);
    layOut();
    QVariant gv;
    QMetaObject::invokeMethod(list, "rowItemForTileGrid", Q_RETURN_ARG(QVariant, gv), Q_ARG(QVariant, gid));
    QQuickItem* grid = qobject_cast<QQuickItem*>(gv.value<QObject*>());
    auto tileOf = [grid](int id) -> QQuickItem* {
        if (!grid)
            return nullptr;
        QVariant v;
        QMetaObject::invokeMethod(grid, "tileItemForTab", Q_RETURN_ARG(QVariant, v), Q_ARG(QVariant, id));
        return qobject_cast<QQuickItem*>(v.value<QObject*>());
    };
    QQuickItem* c1 = tileOf(kids.value(0));
    QQuickItem* c2 = tileOf(kids.value(1));
    QQuickItem* c3 = tileOf(kids.value(2));
    bool tileOk = false;
    QString tileDetail = QStringLiteral("grid %1 (%5 tiles, %6), tiles %2 %3 %4").arg(grid != nullptr).arg(c1 != nullptr).arg(c2 != nullptr).arg(c3 != nullptr)
        .arg(grid ? grid->property("count").toInt() : -1).arg(grid ? QString::fromLatin1(grid->metaObject()->className()) : QString());
    if (grid && c1 && c2 && c3) {
        double const c2x0 = c2->x();
        double const c1x0 = c1->x();
        QPointF const start = c1->mapToScene(QPointF(c1->width() * 0.5, c1->height() * 0.5));
        sendMouse(window, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        settleFrames(ctx, 2);
        sendMouse(window, QEvent::MouseMove, start + QPointF(6, 0), Qt::NoButton, Qt::LeftButton);
        settleFrames(ctx, 2);
        sendMouse(window, QEvent::MouseMove, start + QPointF(12, 0), Qt::NoButton, Qt::LeftButton);
        settleFrames(ctx, 4);
        QPointF const target = c3->mapToScene(QPointF(c3->width() * 0.9, c3->height() * 0.5));
        sendMouse(window, QEvent::MouseMove, target, Qt::NoButton, Qt::LeftButton);
        settleFrames(ctx, 3);
        double const c2mid = c2->x();
        settleFrames(ctx, 30);
        QQuickItem* ghost = findInTree(grid, QStringLiteral("folderGridDropSlot"));
        double const ghostOpacity = ghost ? ghost->opacity() : -1.0;
        QString const ghostState = ghost ? QStringLiteral("shown %1 dimmed %2 visible %3").arg(ghost->property("shown").toBool())
            .arg(ghost->property("dimmed").toBool()).arg(ghost->isVisible()) : QStringLiteral("no ghost");
        int const ghostSlot = grid->property("dropSlotIndex").toInt();
        bool const ghostAtC3 = ghostOpacity > 0.99 && ghostSlot == 2;
        bool const c2Moved = std::abs(c2->x() - c1x0) < 0.5;
        bool const animated = c2mid < c2x0 - 0.5 && c2mid > c1x0 + 0.5;
        sendMouse(window, QEvent::MouseButtonRelease, target, Qt::LeftButton, Qt::NoButton);
        parkPointer(window);
        settleFrames(ctx, 80);
        bool const landed = tabIndexOf(ctx, kids.value(0)) == tabIndexOf(ctx, kids.value(2)) + 1;
        tileOk = ghostAtC3 && c2Moved && animated && landed;
        tileDetail = QStringLiteral("ghost after c3 %1 (opacity %5, slot %6), c2 slid into c1's cell %2 (gliding %3), c1 follows c3 %4")
                         .arg(ghostAtC3).arg(c2Moved).arg(animated).arg(landed).arg(ghostOpacity, 0, 'f', 2).arg(ghostSlot) + QStringLiteral("; ") + ghostState;
    }
    ctx.report(QStringLiteral("drag path: a Pinned tile-grid folder reflows around its ghost slot"), tileOk, tileDetail);
    tabs->reorderTabRelative(kids.value(0), kids.value(1), false);
    tabs->setGroupViewMode(gid, QStringLiteral("list"));
    resetListFixture(ctx);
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
        return std::make_pair(s, runScenario(ctx, s));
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
        int firstOtherTab = -1;
        for (auto const& t : tabs->tabs()) {
            if (!t.isEssential && t.workspaceId == ctx.otherSpace) {
                firstOtherTab = t.id;
                break;
            }
        }
        tabs->switchWorkspace(ctx.otherSpace);
        if (firstOtherTab >= 0)
            tabs->activateTab(firstOtherTab);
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

// ---------------------------------------------------------------------------------------------
// RAV-76 / RAV-53 batch 3 checks: pager trace invariants, Reduced/Off, menus & downloads, 200-tab budget

void checkPagerTrace(Ctx& ctx, Scenario const& s, RunResult const& r, QString const& tag)
{
    if (!s.recordPagerTrace || r.samples.isEmpty())
        return;

    bool allWholePx = true;
    QString wholePxErr;
    bool noSlivers = true;
    QString sliverErr;
    bool featherOk = true;
    QString featherErr;
    bool coverageOk = true;
    QString coverageErr;
    bool restExact = true;
    QString restErr;
    int consecutiveLayerHold = 0;
    int maxConsecutiveLayerHold = 0;

    bool sawMidPage = false;
    bool sawLiveNeighbour = false;
    double maxRubberPages = 0.0;
    int near30Frame = -1;
    double near30Dist = 1e9;
    bool near30NoStub = false;
    bool near30Feathered = false;
    double near30Lead = 0.0;

    int const wEssX = watchIndex(s, QStringLiteral("essentialsX"));
    int const wEssY = watchIndex(s, QStringLiteral("essentialsY"));
    int const wUrlX = watchIndex(s, QStringLiteral("urlPillX"));
    int const wUrlY = watchIndex(s, QStringLiteral("urlPillY"));
    int const wBotX = watchIndex(s, QStringLiteral("bottomStripX"));
    int const wBotY = watchIndex(s, QStringLiteral("bottomStripY"));
    bool siblingsStill = true;
    QString siblingsErr;
    double essX0 = kNaN, essY0 = kNaN, urlX0 = kNaN, urlY0 = kNaN, botX0 = kNaN, botY0 = kNaN;

    int const ws1Idx = pagerSpaceIndex(ctx, ctx.pagerSpaces.value(1));
    int const swipeReleaseFrame = r.triggerIndex.value(QStringLiteral("swipe-release"), -1);
    int const rubberDragFrame = r.triggerIndex.value(QStringLiteral("rubber-drag"), -1);
    int const rubberRelFrame = r.triggerIndex.value(QStringLiteral("rubber-release"), -1);

    for (Sample const& smp : r.samples) {
        auto checkStill = [&](int wi, double& base, char const* label) {
            if (wi < 0)
                return;
            double const v = smp.values.value(wi, kNaN);
            if (std::isnan(v))
                return;
            if (std::isnan(base)) {
                base = v;
            } else if (std::abs(v - base) > 0.01 && siblingsStill) {
                siblingsStill = false;
                siblingsErr = QStringLiteral("frame %1: %2 moved %3 -> %4").arg(smp.frame).arg(QLatin1StringView(label)).arg(base).arg(v);
            }
        };
        checkStill(wEssX, essX0, "essentials.x");
        checkStill(wEssY, essY0, "essentials.y");
        checkStill(wUrlX, urlX0, "urlPill.x");
        checkStill(wUrlY, urlY0, "urlPill.y");
        checkStill(wBotX, botX0, "bottomStrip.x");
        checkStill(wBotY, botY0, "bottomStrip.y");

        QVariantMap const& snap = smp.pagerSnap;
        if (snap.isEmpty())
            continue;
        bool const moving = snap.value(QStringLiteral("moving")).toBool();
        bool const swiping = snap.value(QStringLiteral("swiping")).toBool();
        double const vpW = snap.value(QStringLiteral("viewportWidth")).toDouble();
        double const pitch = snap.value(QStringLiteral("pagePitch")).toDouble();
        double const dpr = std::max(1.0, snap.value(QStringLiteral("dpr"), 1.0).toDouble());
        double const leadPx = snap.value(QStringLiteral("leadPx")).toDouble();
        double const featherPx = snap.value(QStringLiteral("featherPx")).toDouble();
        double const pos = snap.value(QStringLiteral("position")).toDouble();
        double const padX = 0.5 * (pitch - vpW);
        QVariantList const pages = snap.value(QStringLiteral("pages")).toList();

        if (rubberDragFrame >= 0 && rubberRelFrame > rubberDragFrame && smp.frame >= rubberDragFrame && smp.frame < rubberRelFrame)
            maxRubberPages = std::max(maxRubberPages, std::abs(pos));

        bool hasFullPage = false;
        double sumVisibleSpan = 0.0;
        double activeX = 0.0;
        double maxOtherOpacity = 0.0;

        for (QVariant const& pv : pages) {
            QVariantMap const pm = pv.toMap();
            double const px = pm.value(QStringLiteral("x")).toDouble();
            double const op = pm.value(QStringLiteral("opacity")).toDouble();
            int const pIdx = pm.value(QStringLiteral("index")).toInt();
            bool const isAct = pm.value(QStringLiteral("isActive")).toBool();

            // 1. Whole device pixels.
            double const scaled = px * dpr;
            if (std::abs(scaled - std::round(scaled)) > 1e-3 && allWholePx) {
                allWholePx = false;
                wholePxErr = QStringLiteral("frame %1 page %2 x=%3 dpr=%4").arg(smp.frame).arg(pIdx).arg(px, 0, 'f', 4).arg(dpr);
            }

            // 2. No slivers (< 24 px visible inside viewport => opacity == 0).
            double const visContent = vpW - std::abs(px);
            if (visContent < 24.0 - 0.01 && op > 0.001 && noSlivers) {
                noSlivers = false;
                sliverErr = QStringLiteral("frame %1 page %2 vis=%3 px op=%4").arg(smp.frame).arg(pIdx).arg(visContent, 0, 'f', 1).arg(op, 0, 'f', 3);
            }

            if (isAct)
                activeX = px;
            else
                maxOtherOpacity = std::max(maxOtherOpacity, op);

            if (s.name == QStringLiteral("space-jump") && pIdx == ws1Idx && op > 0.5)
                sawMidPage = true;
            if (s.name == QStringLiteral("space-swipe") && swiping && !isAct && swipeReleaseFrame > 0 && smp.frame < swipeReleaseFrame && op > 0.1)
                sawLiveNeighbour = true;

            // Full page span [px - padX, px + vpW + padX] clipped to [0, vpW].
            double const left = std::max(0.0, px - padX);
            double const right = std::min(vpW, px + vpW + padX);
            if (right > left)
                sumVisibleSpan += (right - left);
            if (std::abs(px) <= 1.0 && op >= 0.99)
                hasFullPage = true;
        }

        // 3. Never both-or-neither (either a full page at rest or two pages tiling the viewport,
        // including live swiping frames). Outside [0, maxSpaceIdx] is rubber-band overscroll past
        // the first/last Space, where no neighbour exists.
        bool const overscrolled = pos < -0.0001 || pos > static_cast<double>(std::max(0, ctx.tabs->visibleWorkspaceCount() - 1)) + 0.0001;
        if (!hasFullPage && !overscrolled && std::abs(sumVisibleSpan - vpW) > 1.5 && coverageOk) {
            coverageOk = false;
            coverageErr = QStringLiteral("frame %1: sumVisibleSpan=%2 vpW=%3 (pages=%4)").arg(smp.frame).arg(sumVisibleSpan, 0, 'f', 1).arg(vpW, 0, 'f', 1).arg(pages.size());
        }

        // 4. Active pill crossing a viewport edge => feather >= min(16, lead).
        if (moving && smp.pillVisible && smp.viewportSceneRect.width() > 1.0) {
            bool const crossing = smp.pillSceneRect.left() < smp.viewportSceneRect.left() - 0.5
                || smp.pillSceneRect.right() > smp.viewportSceneRect.right() + 0.5;
            double const wantFeather = std::min(16.0, leadPx);
            if (crossing && featherPx < wantFeather - 0.5 && featherOk) {
                featherOk = false;
                featherErr = QStringLiteral("frame %1: pill %2..%3 crosses vp %4..%5 with feather=%6 (want >= %7)")
                                 .arg(smp.frame)
                                 .arg(smp.pillSceneRect.left(), 0, 'f', 1).arg(smp.pillSceneRect.right(), 0, 'f', 1)
                                 .arg(smp.viewportSceneRect.left(), 0, 'f', 1).arg(smp.viewportSceneRect.right(), 0, 'f', 1)
                                 .arg(featherPx, 0, 'f', 2).arg(wantFeather, 0, 'f', 2);
            }
        }

        // 5. At rest: active page x === 0, feather === 0, layer off (allowing at most 1 deferred-release
        // frame right after moving stops while layerHold clears on Qt.callLater), active pill inside viewport.
        bool const layerHold = snap.value(QStringLiteral("layerHold")).toBool();
        if (!moving) {
            if (layerHold) {
                ++consecutiveLayerHold;
                maxConsecutiveLayerHold = std::max(maxConsecutiveLayerHold, consecutiveLayerHold);
            } else {
                consecutiveLayerHold = 0;
            }
            bool const layerNow = snap.value(QStringLiteral("layerEnabled")).toBool();
            bool const layerOk = layerHold ? (consecutiveLayerHold <= 1) : !layerNow;
            bool const pillInside = !smp.pillVisible || smp.viewportSceneRect.width() <= 1.0
                || (smp.pillSceneRect.left() >= smp.viewportSceneRect.left() - 0.5
                    && smp.pillSceneRect.right() <= smp.viewportSceneRect.right() + 0.5);
            if ((std::abs(activeX) > 0.01 || featherPx > 0.01 || !layerOk || !pillInside) && restExact) {
                restExact = false;
                restErr = QStringLiteral("frame %1: activeX=%2 feather=%3 layer=%4 layerHold=%5 consec=%6 pillInside=%7")
                              .arg(smp.frame).arg(activeX, 0, 'f', 2).arg(featherPx, 0, 'f', 2)
                              .arg(layerNow).arg(layerHold).arg(consecutiveLayerHold).arg(pillInside);
            }
        } else {
            consecutiveLayerHold = 0;
        }

        // 6. space-pick frame where arriving page is ~30 px from rest (Erik's flagged frame).
        if (s.name == QStringLiteral("space-pick") && moving && activeX > 10.0 && activeX < 60.0) {
            double const d = std::abs(activeX - 30.0);
            if (d < near30Dist) {
                near30Dist = d;
                near30Frame = smp.frame;
                near30Lead = activeX;
                near30NoStub = (maxOtherOpacity <= 0.001);
                near30Feathered = (featherPx >= std::min(16.0, activeX) - 0.5);
            }
        }
    }

    if (restExact && !r.samples.isEmpty()) {
        QVariantMap const& endSnap = r.samples.last().pagerSnap;
        if (!endSnap.value(QStringLiteral("moving")).toBool()
            && (endSnap.value(QStringLiteral("layerEnabled")).toBool() || endSnap.value(QStringLiteral("layerHold")).toBool())) {
            restExact = false;
            restErr = QStringLiteral("end frame: layerEnabled=%1 layerHold=%2")
                          .arg(endSnap.value(QStringLiteral("layerEnabled")).toBool())
                          .arg(endSnap.value(QStringLiteral("layerHold")).toBool());
        }
    }

    ctx.report(QStringLiteral("pager %1 whole device-pixel x%2").arg(s.name, tag), allWholePx, wholePxErr);
    ctx.report(QStringLiteral("pager %1 hides slivers (<24 px)%2").arg(s.name, tag), noSlivers, sliverErr);
    ctx.report(QStringLiteral("pager %1 feathers active pill crossing viewport edge%2").arg(s.name, tag), featherOk, featherErr);
    ctx.report(QStringLiteral("pager %1 never both-or-neither%2").arg(s.name, tag), coverageOk, coverageErr);
    ctx.report(QStringLiteral("pager %1 exact geometry at rest%2").arg(s.name, tag), restExact, restErr);
    ctx.report(QStringLiteral("pager %1 Essentials, URL pill and bottom strip stay still%2").arg(s.name, tag), siblingsStill, siblingsErr);

    // Round-2 review Must-Fix 1: verify QtQuick.Shapes icons inside the sliding pager never
    // bleed across the sidebar boundary onto the web area (on QSGSoftwareRenderer, clip: true
    // does not clip Shapes; the offscreen viewport layer must stay active until rest).
    if (s.name == QStringLiteral("space-pick") || s.name == QStringLiteral("space-jump")) {
        QString const trigLabel = (s.name == QStringLiteral("space-pick"))
            ? QStringLiteral("pick 1") : QStringLiteral("jump 0");
        QImage const beforeImg = r.imageBeforeTrigger.value(trigLabel).convertToFormat(QImage::Format_RGBA8888);
        QImage const restImg = r.imageFirstRestAfter.value(trigLabel).convertToFormat(QImage::Format_RGBA8888);
        int const trigIdx = r.triggerIndex.value(trigLabel, -1);
        QRectF const vpRect = (trigIdx >= 0 && trigIdx < r.samples.size()) ? r.samples[trigIdx].viewportSceneRect : QRectF();
        bool const webReady = !beforeImg.isNull() && !restImg.isNull() && beforeImg.size() == restImg.size() && vpRect.width() > 40.0;
        int webTotalPx = 0;
        int webDiffPx = 0;
        if (webReady) {
            double const dpr = beforeImg.devicePixelRatio() > 0.0 ? beforeImg.devicePixelRatio() : 1.0;
            int const x0 = std::max(static_cast<int>(std::ceil(320.0 * dpr)),
                static_cast<int>(std::ceil((vpRect.right() + 24.0) * dpr)));
            int const x1 = std::min(beforeImg.width(), static_cast<int>(std::floor((beforeImg.width() / dpr - 10.0) * dpr)));
            int const y0 = std::max(0, static_cast<int>(std::ceil(100.0 * dpr)));
            int const y1 = std::min(beforeImg.height(), static_cast<int>(std::floor((beforeImg.height() / dpr - 20.0) * dpr)));
            for (int y = y0; y < y1; ++y) {
                uchar const* rowA = beforeImg.constScanLine(y);
                uchar const* rowB = restImg.constScanLine(y);
                for (int x = x0; x < x1; ++x) {
                    int const o = x * 4;
                    int const dR = std::abs(static_cast<int>(rowA[o]) - static_cast<int>(rowB[o]));
                    int const dG = std::abs(static_cast<int>(rowA[o + 1]) - static_cast<int>(rowB[o + 1]));
                    int const dB = std::abs(static_cast<int>(rowA[o + 2]) - static_cast<int>(rowB[o + 2]));
                    ++webTotalPx;
                    if (std::max({ dR, dG, dB }) > 12)
                        ++webDiffPx;
                }
            }
        }
        ctx.report(QStringLiteral("pager %1 leaves web area unchanged after slide%2").arg(s.name, tag),
            webReady && webTotalPx > 0 && webDiffPx == 0,
            QStringLiteral("diff=%1/%2 px in web area (limit 0 px)").arg(webDiffPx).arg(webTotalPx));
    }

    if (s.name == QStringLiteral("space-pick")) {
        ctx.report(QStringLiteral("pager space-pick frame near 30 px from rest has no left stub and feathered pill%1").arg(tag),
            near30Frame >= 0 && near30NoStub && near30Feathered,
            QStringLiteral("frame %1 (lead %2 px), noStub=%3, feathered=%4").arg(near30Frame).arg(near30Lead, 0, 'f', 1).arg(near30NoStub).arg(near30Feathered));

        // Must-Fix 1 (RAV-76 review): compare the rendered frame right before 'pick 1' (live list)
        // with the first moving frame (leaving page at x = 0) across the viewport outside the two
        // 16 px moving-only feather bands. Require <= 0.1 % differing pixels so New Tab, letter
        // icons, dashed divider, active pill and tile folders never pop.
        QImage const beforeImg = r.imageBeforeTrigger.value(QStringLiteral("pick 1")).convertToFormat(QImage::Format_RGBA8888);
        QImage const afterImg = r.imageAtTrigger.value(QStringLiteral("pick 1")).convertToFormat(QImage::Format_RGBA8888);
        int const trigIdx = r.triggerIndex.value(QStringLiteral("pick 1"), -1);
        QRectF const vpRect = (trigIdx >= 0 && trigIdx < r.samples.size()) ? r.samples[trigIdx].viewportSceneRect : QRectF();
        bool imgReady = !beforeImg.isNull() && !afterImg.isNull() && beforeImg.size() == afterImg.size() && vpRect.width() > 40.0;
        double diffPct = 100.0;
        int totalPx = 0;
        int diffPx = 0;
        if (imgReady) {
            double const dpr = beforeImg.devicePixelRatio() > 0.0 ? beforeImg.devicePixelRatio() : 1.0;
            int const x0 = std::max(0, static_cast<int>(std::ceil((vpRect.left() + 16.0) * dpr)));
            int const x1 = std::min(beforeImg.width(), static_cast<int>(std::floor((vpRect.right() - 16.0) * dpr)));
            int const y0 = std::max(0, static_cast<int>(std::ceil(vpRect.top() * dpr)));
            int const y1 = std::min(beforeImg.height(), static_cast<int>(std::floor(vpRect.bottom() * dpr)));
            for (int y = y0; y < y1; ++y) {
                uchar const* rowA = beforeImg.constScanLine(y);
                uchar const* rowB = afterImg.constScanLine(y);
                for (int x = x0; x < x1; ++x) {
                    int const o = x * 4;
                    int const dR = std::abs(static_cast<int>(rowA[o]) - static_cast<int>(rowB[o]));
                    int const dG = std::abs(static_cast<int>(rowA[o + 1]) - static_cast<int>(rowB[o + 1]));
                    int const dB = std::abs(static_cast<int>(rowA[o + 2]) - static_cast<int>(rowB[o + 2]));
                    ++totalPx;
                    if (std::max({ dR, dG, dB }) > 12)
                        ++diffPx;
                }
            }
            diffPct = totalPx > 0 ? (100.0 * static_cast<double>(diffPx) / static_cast<double>(totalPx)) : 100.0;
        }
        ctx.report(QStringLiteral("pager space-pick leaving page matches live list on first moving frame%1").arg(tag),
            imgReady && totalPx > 0 && diffPct <= 0.1,
            QStringLiteral("diff=%1% (%2/%3 px outside 16 px feather bands, limit <= 0.1%)")
                .arg(diffPct, 0, 'f', 3).arg(diffPx).arg(totalPx));
    }
    if (s.name == QStringLiteral("space-jump")) {
        ctx.report(QStringLiteral("pager space-jump slides through intermediate Space%1").arg(tag), sawMidPage);
    }
    if (s.name == QStringLiteral("space-interrupt")) {
        QVariantMap const& endSnap = r.samples.last().pagerSnap;
        int const endActiveIdx = endSnap.value(QStringLiteral("activeIndex"), -1).toInt();
        int const endPages = endSnap.value(QStringLiteral("pages")).toList().size();
        bool const endMoving = endSnap.value(QStringLiteral("moving"), true).toBool();
        int const ws0Idx = pagerSpaceIndex(ctx, ctx.pagerSpaces.value(0));
        bool const landedOnWs0 = (endActiveIdx == ws0Idx && !endMoving && endPages == 1);
        ctx.report(QStringLiteral("pager space-interrupt lands on final Space with aux pages cleared%1").arg(tag),
            landedOnWs0,
            QStringLiteral("endIdx=%1 (want %2), moving=%3, pages=%4").arg(endActiveIdx).arg(ws0Idx).arg(endMoving).arg(endPages));
    }
    if (s.name == QStringLiteral("space-swipe")) {
        bool const rubberOk = maxRubberPages > 0.01 && maxRubberPages <= 0.10;
        int const endActiveIdx = r.samples.last().pagerSnap.value(QStringLiteral("activeIndex"), -1).toInt();
        bool const committed = (endActiveIdx == ws1Idx);
        ctx.report(QStringLiteral("pager space-swipe rubber band 0.15, live neighbour, commits Space%1").arg(tag),
            rubberOk && sawLiveNeighbour && committed,
            QStringLiteral("maxRubber=%1 pages, liveNeighbour=%2, committed=%3 (endIdx=%4 want=%5)")
                .arg(maxRubberPages, 0, 'f', 3).arg(sawLiveNeighbour).arg(committed).arg(endActiveIdx).arg(ws1Idx));
    }
}

void checkBatch3ReducedAndOff(Ctx& ctx, QString const& mode)
{
    bool const reduced = (mode == QStringLiteral("reduced"));
    ensureBatch3SpaceFixture(ctx);

    // 1. Space switch: Reduced = 120 ms cross-fade (no slide, x === 0); Off = instant.
    {
        resetBatch3SpaceFixture(ctx, 0);
        QQuickItem* strip = ctx.spaceStrip();
        ctx.tabs->switchWorkspace(ctx.pagerSpaces.value(1));
        pump();
        bool const crossFading = strip && strip->property("reducedCrossFading").toBool();
        bool noSlide = true;
        bool sawFade = crossFading;
        for (int i = 0; i < 30; ++i) {
            renderFrame(ctx.window, ctx.driver);
            if (strip) {
                QQuickItem* ap = strip->findChild<QQuickItem*>(QStringLiteral("spacePagerActivePage"));
                if (ap && std::abs(ap->x()) > 0.01)
                    noSlide = false;
                if (strip->property("reducedCrossFading").toBool())
                    sawFade = true;
            }
        }
        bool const settled = strip && !strip->property("moving").toBool() && !strip->property("reducedCrossFading").toBool();
        bool const ok = noSlide && settled && (reduced ? sawFade : !sawFade);
        ctx.report(QStringLiteral("%1: Space switch %2").arg(mode, reduced ? QStringLiteral("cross-fades 120 ms without sliding") : QStringLiteral("is instant")),
            ok, QStringLiteral("noSlide=%1 sawFade=%2 settled=%3").arg(noSlide).arg(sawFade).arg(settled));
        resetBatch3SpaceFixture(ctx, 0);
    }

    // 2. Command Palette: Reduced = fade only (no scale/y/dip, highlight jumps); Off = instant.
    {
        QObject* pal = ctx.commandPalette();
        invoke(pal, "closePalette");
        settleFrames(ctx, 15);
        invoke(ctx.root, "openCommandPalette");
        pump();
        QQuickItem* card = paletteCardOf(ctx);
        bool scaleClean = true;
        bool yClean = true;
        bool sawFade = false;
        for (int i = 0; i < 25; ++i) {
            renderFrame(ctx.window, ctx.driver);
            if (card) {
                if (std::abs(card->scale() - 1.0) > 0.001)
                    scaleClean = false;
                if (std::abs(card->y()) > 0.01)
                    yClean = false;
                double const op = card->property("openOpacity").toDouble();
                if (op > 0.01 && op < 0.99)
                    sawFade = true;
            }
        }
        // Highlight jumps immediately on moveSelection and Tab scope never dips.
        QQuickItem* hl = paletteHighlightOf(ctx);
        double const y0 = hl ? hl->y() : 0.0;
        invoke(pal, "moveSelection", 2);
        pump();
        double const y1 = hl ? hl->y() : 0.0;
        bool const hlJumped = std::abs((y1 - y0) - 88.0) < 0.5;
        invoke(pal, "cycleScope", false);
        bool noDip = true;
        for (int i = 0; i < 20; ++i) {
            renderFrame(ctx.window, ctx.driver);
            if (card && std::abs(card->property("scopeDipScaleVal").toDouble() - 1.0) > 0.001)
                noDip = false;
        }
        invoke(pal, "closePalette");
        settleFrames(ctx, 20);
        bool const ok = scaleClean && yClean && hlJumped && noDip && (reduced ? sawFade : !sawFade);
        ctx.report(QStringLiteral("%1: Command Palette %2").arg(mode, reduced ? QStringLiteral("fades without scale, dip or glide") : QStringLiteral("is instant")),
            ok, QStringLiteral("scaleClean=%1 yClean=%2 hlJumped=%3 noDip=%4 sawFade=%5").arg(scaleClean).arg(yClean).arg(hlJumped).arg(noDip).arg(sawFade));
    }

    // 3. PopoverCard menu: Reduced = fades only on open and close (scale stays 1); Off = instant.
    {
        QQuickItem* list = ctx.sidebarList();
        QQuickItem* row = ctx.rowFor(ctx.rowTabs.value(0));
        if (list && row) {
            QMetaObject::invokeMethod(list, "openTabContextMenu",
                Q_ARG(QVariant, ctx.rowTabs.value(0)), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                Q_ARG(QVariant, 20.0), Q_ARG(QVariant, 16.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))));
        }
        QObject* menu = tabContextMenuOf(ctx);
        QQuickItem* pi = popupItemOf(menu);
        bool scaleClean = true;
        bool sawOpenFade = false;
        for (int i = 0; i < 30; ++i) {
            renderFrame(ctx.window, ctx.driver);
            if (pi) {
                if (std::abs(pi->scale() - 1.0) > 0.001)
                    scaleClean = false;
                if (pi->opacity() > 0.01 && pi->opacity() < 0.99)
                    sawOpenFade = true;
            }
        }
        if (menu)
            invoke(menu, "close");
        bool sawCloseFade = false;
        for (int i = 0; i < 25; ++i) {
            renderFrame(ctx.window, ctx.driver);
            if (pi) {
                if (std::abs(pi->scale() - 1.0) > 0.001)
                    scaleClean = false;
                if (pi->opacity() > 0.01 && pi->opacity() < 0.99)
                    sawCloseFade = true;
            }
        }
        if (list)
            invoke(list, "closeContextMenus");
        settleFrames(ctx, 20);
        bool const ok = scaleClean && (reduced ? (sawOpenFade && sawCloseFade) : (!sawOpenFade && !sawCloseFade));
        ctx.report(QStringLiteral("%1: PopoverCard menu %2").arg(mode, reduced ? QStringLiteral("fades without scaling on open and close") : QStringLiteral("is instant on open and close")),
            ok, QStringLiteral("scaleClean=%1 sawOpenFade=%2 sawCloseFade=%3").arg(scaleClean).arg(sawOpenFade).arg(sawCloseFade));
    }
}

void checkMenuHighlightSweepAndKeyboard(Ctx& ctx, Scenario const& s, RunResult const& r)
{
    int const wY = watchIndex(s, QStringLiteral("highlightY"));
    int const wTarget = watchIndex(s, QStringLiteral("highlightTargetY"));
    int const wOp = watchIndex(s, QStringLiteral("highlightOpacity"));
    int const wExp = watchIndex(s, QStringLiteral("expectedRowY"));
    int const wLeave = watchIndex(s, QStringLiteral("leavingRowY"));
    int const wStart = watchIndex(s, QStringLiteral("moveStartY"));
    int const wPhase = watchIndex(s, QStringLiteral("sweepPhase"));
    int const wMove = watchIndex(s, QStringLiteral("moveId"));

    bool targetOk = true;
    bool neverZeroLower = true;
    bool noFlicker = true;
    bool monotonicOk = true;
    bool boundedOk = true;
    bool sawGlideMid = false;
    QString badTarget;
    QString badMono;
    int lastMoveId = -1;
    double prevY = kNaN;
    double lastBottomY = kNaN;
    double lastBottomExp = kNaN;
    double lastTopY = kNaN;
    double lastTopExp = kNaN;

    for (Sample const& smp : r.samples) {
        int const phase = static_cast<int>(std::llround(smp.values.value(wPhase)));
        if (phase < 1)
            continue;
        double const y = smp.values.value(wY);
        double const target = smp.values.value(wTarget);
        double const op = smp.values.value(wOp);
        double const expY = smp.values.value(wExp);
        double const leaveY = smp.values.value(wLeave);
        double const startY = smp.values.value(wStart);
        int const moveId = static_cast<int>(std::llround(smp.values.value(wMove)));

        bool const matchExp = std::abs(target - expY) <= 0.5;
        bool const matchLeave = std::abs(target - leaveY) <= 0.5;
        if (!(matchExp || matchLeave)) {
            targetOk = false;
            if (badTarget.isEmpty())
                badTarget = QStringLiteral("ms=%1 target=%2 exp=%3 leave=%4").arg(smp.clockMs, 0, 'f', 1).arg(target, 0, 'f', 1).arg(expY, 0, 'f', 1).arg(leaveY, 0, 'f', 1);
        }
        if (expY > 10.0 && leaveY > 10.0 && target < 1.0)
            neverZeroLower = false;
        if (op < 0.99)
            noFlicker = false;

        if (moveId >= 1) {
            double const lo = std::min(startY, expY) - 0.5;
            double const hi = std::max(startY, expY) + 0.5;
            if (y < lo || y > hi)
                boundedOk = false;
            if (moveId == lastMoveId && !std::isnan(prevY)) {
                double const delta = y - prevY;
                if (expY > startY + 0.5 && delta < -0.05) {
                    monotonicOk = false;
                    if (badMono.isEmpty())
                        badMono = QStringLiteral("down move=%1 ms=%2 %3->%4").arg(moveId).arg(smp.clockMs, 0, 'f', 1).arg(prevY, 0, 'f', 2).arg(y, 0, 'f', 2);
                } else if (expY < startY - 0.5 && delta > 0.05) {
                    monotonicOk = false;
                    if (badMono.isEmpty())
                        badMono = QStringLiteral("up move=%1 ms=%2 %3->%4").arg(moveId).arg(smp.clockMs, 0, 'f', 1).arg(prevY, 0, 'f', 2).arg(y, 0, 'f', 2);
                }
            }
            if ((expY > startY + 2.0 && y > startY + 1.0 && y < expY - 1.0)
                || (expY < startY - 2.0 && y < startY - 1.0 && y > expY + 1.0)) {
                sawGlideMid = true;
            }
            prevY = y;
            lastMoveId = moveId;
        }
        if (phase == 2) {
            lastBottomY = y;
            lastBottomExp = expY;
        } else if (phase == 4) {
            lastTopY = y;
            lastTopExp = expY;
        }
    }

    bool const landedBottom = !std::isnan(lastBottomY) && std::abs(lastBottomY - lastBottomExp) <= 0.5;
    bool const landedTop = !std::isnan(lastTopY) && std::abs(lastTopY - lastTopExp) <= 0.5;
    bool const sweepOk = targetOk && neverZeroLower && noFlicker && monotonicOk && boundedOk && sawGlideMid && landedBottom && landedTop;
    ctx.report(QStringLiteral("menu highlight sweep across 6 rows and dividers is monotonic and steady"), sweepOk,
        QStringLiteral("targetOk=%1 neverZeroLower=%2 noFlicker=%3 mono=%4 bounded=%5 glided=%6 landed=%7/%8 %9 %10")
            .arg(targetOk).arg(neverZeroLower).arg(noFlicker).arg(monotonicOk).arg(boundedOk).arg(sawGlideMid)
            .arg(landedBottom).arg(landedTop).arg(badTarget, badMono).trimmed());

    // Keyboard arrow navigation, mouse handoff, and mouse-exit fade-in-place.
    QQuickItem* list = ctx.sidebarList();
    QQuickItem* row = ctx.rowFor(ctx.rowTabs.value(0));
    QObject* menu = tabContextMenuOf(ctx);
    if (!list || !row || !menu) {
        ctx.report(QStringLiteral("menu keyboard navigation and mouse handoff"), false, QStringLiteral("missing menu/row"));
        return;
    }
    invoke(list, "closeContextMenus");
    parkPointer(ctx.window);
    settleFrames(ctx, 20);
    QMetaObject::invokeMethod(list, "openTabContextMenu",
        Q_ARG(QVariant, ctx.rowTabs.value(0)), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
        Q_ARG(QVariant, 24.0), Q_ARG(QVariant, 16.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))));
    settleFrames(ctx, 35);
    QList<QQuickItem*> const rows = collectMenuActionRows(menu);
    QQuickItem* hl = menu->findChild<QQuickItem*>(QStringLiteral("popoverMenuHighlight"));
    bool kbOk = false;
    QString kbDetail;
    if (rows.size() >= 6 && hl) {
        for (int i = 0; i < 4; ++i)
            sendKey(ctx.window, Qt::Key_Down);
        settleFrames(ctx, 25);
        double const afterDown4 = hl->y();
        sendKey(ctx.window, Qt::Key_Up);
        settleFrames(ctx, 25);
        double const afterUp1 = hl->y();
        bool const arrowsOk = std::abs(afterDown4 - rows[3]->y()) <= 0.5
            && std::abs(afterUp1 - rows[2]->y()) <= 0.5
            && menu->property("_keyboardActive").toBool();

        QPointF const r4Pt = centerOf(rows[4]);
        sendMouse(ctx.window, QEvent::MouseMove, r4Pt, Qt::NoButton, Qt::NoButton);
        sendMouse(ctx.window, QEvent::MouseMove, r4Pt + QPointF(4.0, 0.0), Qt::NoButton, Qt::NoButton);
        settleFrames(ctx, 25);
        bool const mouseHandoffOk = std::abs(hl->y() - rows[4]->y()) <= 0.5
            && !menu->property("_keyboardActive").toBool();

        sendKey(ctx.window, Qt::Key_Down);
        settleFrames(ctx, 25);
        bool const kbResumeOk = std::abs(hl->y() - rows[5]->y()) <= 0.5
            && menu->property("_keyboardActive").toBool();

        QPointF const r5Pt = centerOf(rows[5]);
        sendMouse(ctx.window, QEvent::MouseMove, r5Pt, Qt::NoButton, Qt::NoButton);
        sendMouse(ctx.window, QEvent::MouseMove, r5Pt + QPointF(4.0, 0.0), Qt::NoButton, Qt::NoButton);
        settleFrames(ctx, 20);
        parkPointer(ctx.window);
        settleFrames(ctx, 40);
        bool const exitParkedOk = hl->opacity() < 0.01 && std::abs(hl->y() - rows[5]->y()) <= 0.5;
        kbOk = arrowsOk && mouseHandoffOk && kbResumeOk && exitParkedOk;
        kbDetail = QStringLiteral("arrows=%1 mouseHandoff=%2 kbResume=%3 exitParked=%4 (down4=%5/%6 up1=%7/%8 exitY=%9/%10 op=%11)")
            .arg(arrowsOk).arg(mouseHandoffOk).arg(kbResumeOk).arg(exitParkedOk)
            .arg(afterDown4, 0, 'f', 1).arg(rows[3]->y(), 0, 'f', 1)
            .arg(afterUp1, 0, 'f', 1).arg(rows[2]->y(), 0, 'f', 1)
            .arg(hl->y(), 0, 'f', 1).arg(rows[5]->y(), 0, 'f', 1)
            .arg(hl->opacity(), 0, 'f', 2);
    }
    invoke(list, "closeContextMenus");
    settleFrames(ctx, 20);
    ctx.report(QStringLiteral("menu keyboard navigation, mouse handoff, and exit fade-in-place"), kbOk, kbDetail);

    // M1 & Nit 4: opening a submenu from the keyboard while the mouse rests on row 0 keeps the
    // parent highlight on the submenu row, and Right enters a hover-opened submenu.
    QMetaObject::invokeMethod(list, "openTabContextMenu",
        Q_ARG(QVariant, ctx.rowTabs.value(0)), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
        Q_ARG(QVariant, 24.0), Q_ARG(QVariant, 16.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))));
    settleFrames(ctx, 35);
    QList<QQuickItem*> const subTestRows = collectMenuActionRows(menu);
    QQuickItem* subTestHl = menu->findChild<QQuickItem*>(QStringLiteral("popoverMenuHighlight"));
    int subRowIdx = -1;
    for (int i = 1; i < subTestRows.size(); ++i) {
        if (!subTestRows[i]->property("hasSubmenu").toBool())
            continue;
        QString const rowId = subTestRows[i]->property("modelData").toMap().value(QStringLiteral("id")).toString();
        if (rowId == QStringLiteral("sleep")) {
            subRowIdx = i;
            break;
        }
        if (subRowIdx < 0)
            subRowIdx = i;
    }
    bool kbSubOk = false;
    QString kbSubDetail;
    if (subRowIdx > 0 && subTestHl) {
        QQuickItem* targetSubRow = subTestRows[subRowIdx];
        double const wantSubY = targetSubRow->y();
        QPointF const r0Pt = centerOf(subTestRows[0]);
        sendMouse(ctx.window, QEvent::MouseMove, r0Pt, Qt::NoButton, Qt::NoButton);
        sendMouse(ctx.window, QEvent::MouseMove, r0Pt + QPointF(2.0, 0.0), Qt::NoButton, Qt::NoButton);
        settleFrames(ctx, 20);
        bool const hoverRow0Ok = std::abs(subTestHl->property("targetY").toDouble() - subTestRows[0]->y()) <= 0.5;

        for (int i = 0; i < subRowIdx; ++i)
            sendKey(ctx.window, Qt::Key_Down);
        settleFrames(ctx, 25);
        double const beforeRightTargetY = subTestHl->property("targetY").toDouble();
        double const beforeRightY = subTestHl->y();
        bool const beforeRightOk = std::abs(beforeRightTargetY - wantSubY) <= 0.5
            && std::abs(beforeRightY - wantSubY) <= 0.5;

        sendKey(ctx.window, Qt::Key_Right);
        settleFrames(ctx, 25);
        double const afterRightTargetY = subTestHl->property("targetY").toDouble();
        double const afterRightY = subTestHl->y();
        bool const rightOk = menu->property("hasOpenSubmenu").toBool()
            && std::abs(afterRightTargetY - wantSubY) <= 0.5
            && std::abs(afterRightY - wantSubY) <= 0.5
            && menu->property("_effectiveHighlightRow").value<QObject*>() == targetSubRow
            && menu->property("_effectiveSubmenuHighlightRow").value<QObject*>() != nullptr;

        sendKey(ctx.window, Qt::Key_Left);
        settleFrames(ctx, 25);
        bool const leftAfterRightOk = !menu->property("hasOpenSubmenu").toBool()
            && std::abs(subTestHl->property("targetY").toDouble() - wantSubY) <= 0.5;

        sendKey(ctx.window, Qt::Key_Return);
        settleFrames(ctx, 25);
        double const afterReturnTargetY = subTestHl->property("targetY").toDouble();
        double const afterReturnY = subTestHl->y();
        bool const returnOk = menu->property("hasOpenSubmenu").toBool()
            && std::abs(afterReturnTargetY - wantSubY) <= 0.5
            && std::abs(afterReturnY - wantSubY) <= 0.5
            && menu->property("_effectiveHighlightRow").value<QObject*>() == targetSubRow
            && menu->property("_effectiveSubmenuHighlightRow").value<QObject*>() != nullptr;

        sendKey(ctx.window, Qt::Key_Left);
        settleFrames(ctx, 25);

        // Nit 4: Right enters an already hover-opened submenu.
        QPointF const subPt = centerOf(targetSubRow);
        sendMouse(ctx.window, QEvent::MouseMove, subPt, Qt::NoButton, Qt::NoButton);
        sendMouse(ctx.window, QEvent::MouseMove, subPt + QPointF(4.0, 0.0), Qt::NoButton, Qt::NoButton);
        settleFrames(ctx, 20);
        QVariant rowData = targetSubRow->property("modelData");
        QQuickItem* anchorRow = targetSubRow->property("anchorRow").value<QQuickItem*>();
        if (anchorRow)
            QMetaObject::invokeMethod(menu, "openSubmenuForRow", Q_ARG(QVariant, rowData), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(anchorRow))));
        settleFrames(ctx, 15);
        bool const hoverSubOpened = menu->property("hasOpenSubmenu").toBool()
            && !menu->property("_keyboardActive").toBool();
        sendKey(ctx.window, Qt::Key_Right);
        settleFrames(ctx, 15);
        bool const rightEntersHoverSub = menu->property("_keyboardActive").toBool()
            && menu->property("_effectiveSubmenuHighlightRow").value<QObject*>() != nullptr
            && menu->property("_effectiveHighlightRow").value<QObject*>() == targetSubRow;

        kbSubOk = hoverRow0Ok && beforeRightOk && rightOk && leftAfterRightOk && returnOk && hoverSubOpened && rightEntersHoverSub;
        kbSubDetail = QStringLiteral("subIdx=%1 wantY=%2 hover0=%3 beforeR=%4/%5 afterR=%6/%7 rightOk=%8 leftOk=%9 afterRet=%10/%11 retOk=%12 hoverSub=%13 enterSub=%14")
            .arg(subRowIdx).arg(wantSubY, 0, 'f', 1)
            .arg(hoverRow0Ok).arg(beforeRightTargetY, 0, 'f', 1).arg(beforeRightY, 0, 'f', 1)
            .arg(afterRightTargetY, 0, 'f', 1).arg(afterRightY, 0, 'f', 1)
            .arg(rightOk).arg(leftAfterRightOk)
            .arg(afterReturnTargetY, 0, 'f', 1).arg(afterReturnY, 0, 'f', 1)
            .arg(returnOk).arg(hoverSubOpened).arg(rightEntersHoverSub);
    } else {
        kbSubDetail = QStringLiteral("missing submenu row (rows=%1 subRowIdx=%2)").arg(subTestRows.size()).arg(subRowIdx);
    }
    invoke(list, "closeContextMenus");
    parkPointer(ctx.window);
    settleFrames(ctx, 20);
    ctx.report(QStringLiteral("menu keyboard submenu open with resting mouse keeps parent highlight"), kbSubOk, kbSubDetail);
}

void checkMenuAndDownloadsDetails(Ctx& ctx)
{
    ensureRowFixture(ctx);
    QQuickItem* list = ctx.sidebarList();
    QQuickItem* row = ctx.rowFor(ctx.rowTabs.value(0));
    QObject* menu = tabContextMenuOf(ctx);
    if (!list || !row || !menu) {
        ctx.report(QStringLiteral("menu anchor origin & submenu slide"), false, QStringLiteral("missing menu/row"));
        return;
    }

    // All 4 corner origins follow the click/anchor point, including when flipped to fit on screen.
    QQuickItem* rootItem = ctx.window->contentItem();
    auto checkCorner = [&](double ax, double ay, int wantOrigin, bool expectFlipX, bool expectFlipY) {
        QMetaObject::invokeMethod(menu, "openAt",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(rootItem))),
            Q_ARG(QVariant, ax), Q_ARG(QVariant, ay));
        settleFrames(ctx, 30);
        int const orig = menu->property("transformOrigin").toInt();
        double const mx = menu->property("x").toDouble();
        double const my = menu->property("y").toDouble();
        double const mw = menu->property("width").toDouble();
        double const mh = menu->property("height").toDouble();
        bool const inBounds = mx >= 5.5 && my >= 5.5 && (mx + mw) <= (kWindowW - 5.5) && (my + mh) <= (kWindowH - 5.5);
        bool const posXOk = expectFlipX ? ((mx + mw) <= ax + 1.0 && mx < ax - 20.0) : (std::abs(mx - ax) <= 1.0);
        bool const posYOk = expectFlipY ? ((my + mh) <= ay + 1.0 && my < ay - 20.0) : (std::abs(my - ay) <= 1.0);
        return std::pair<bool, int> { orig == wantOrigin && inBounds && posXOk && posYOk, orig };
    };
    auto const tl = checkCorner(40.0, 40.0, QQuickItem::TopLeft, false, false);
    auto const tr = checkCorner(kWindowW - 40.0, 40.0, QQuickItem::TopRight, true, false);
    auto const bl = checkCorner(40.0, kWindowH - 40.0, QQuickItem::BottomLeft, false, true);
    auto const br = checkCorner(kWindowW - 40.0, kWindowH - 40.0, QQuickItem::BottomRight, true, true);
    bool const originsOk = tl.first && tr.first && bl.first && br.first;
    ctx.report(QStringLiteral("menu PopoverCard.transformOrigin follows click corner including flips"), originsOk,
        QStringLiteral("TL=%1 TR=%2 BL=%3 BR=%4 (want %5/%6/%7/%8)")
            .arg(tl.second).arg(tr.second).arg(bl.second).arg(br.second)
            .arg(QQuickItem::TopLeft).arg(QQuickItem::TopRight).arg(QQuickItem::BottomLeft).arg(QQuickItem::BottomRight));

    // Submenu opens right (slideFromX == -4) when space permits, left (+4) near right edge,
    // and grows from menuFromScale (0.88).
    QVariant subRowVar;
    QMetaObject::invokeMethod(menu, "findRowById", Q_RETURN_ARG(QVariant, subRowVar), Q_ARG(QVariant, QStringLiteral("move-space")));
    QObject* subRow = subRowVar.value<QObject*>();
    QObject* subPopup = menu->property("submenuPopupItem").value<QObject*>();
    bool subOk = false;
    double slideRight = 0.0, slideLeft = 0.0;
    double subMinScale = 1.0;
    double const wantFromScale = ctx.motionNumber("menuFromScale");
    if (subRow && subPopup) {
        QVariant rowData = subRow->property("modelData");
        QQuickItem* anchorRow = subRow->property("anchorRow").value<QQuickItem*>();
        // Near right edge -> submenu opens left (+4).
        QMetaObject::invokeMethod(menu, "openSubmenuForRow", Q_ARG(QVariant, rowData), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(anchorRow))));
        pump();
        slideLeft = subPopup->property("slideFromX").toDouble();
        // Re-open near left edge -> submenu opens right (-4).
        QMetaObject::invokeMethod(menu, "openAt",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))), Q_ARG(QVariant, 12.0), Q_ARG(QVariant, 12.0));
        settleFrames(ctx, 30);
        QMetaObject::invokeMethod(menu, "findRowById", Q_RETURN_ARG(QVariant, subRowVar), Q_ARG(QVariant, QStringLiteral("move-space")));
        subRow = subRowVar.value<QObject*>();
        anchorRow = subRow ? subRow->property("anchorRow").value<QQuickItem*>() : nullptr;
        if (subRow && anchorRow) {
            QMetaObject::invokeMethod(menu, "openSubmenuForRow", Q_ARG(QVariant, subRow->property("modelData")), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(anchorRow))));
            pump();
            slideRight = subPopup->property("slideFromX").toDouble();
            QQuickItem* subPi = popupItemOf(subPopup);
            for (int i = 0; i < 30; ++i) {
                renderFrame(ctx.window, ctx.driver);
                if (subPi)
                    subMinScale = std::min(subMinScale, subPi->scale());
            }
        }
        subOk = (std::abs(slideRight + 4.0) < 0.01) && (std::abs(slideLeft - 4.0) < 0.01)
            && subMinScale <= wantFromScale + 0.04;
    }
    invoke(list, "closeContextMenus");
    settleFrames(ctx, 30);
    ctx.report(QStringLiteral("menu submenu slides from x +/-4 and grows from menuFromScale"), subOk,
        QStringLiteral("opensRight slideFromX=%1, opensLeft slideFromX=%2, minScale=%3 (want ~%4)")
            .arg(slideRight).arg(slideLeft).arg(subMinScale, 0, 'f', 3).arg(wantFromScale, 0, 'f', 2));

    // Nit 1: button-anchored menus stay under (or above) their button near window edges.
    {
        QQuickItem fakeBtn(rootItem);
        fakeBtn.setWidth(28.0);
        fakeBtn.setHeight(28.0);

        double const trX = kWindowW - 40.0;
        double const trY = 10.0;
        fakeBtn.setPosition(QPointF(trX, trY));
        double const trRight = trX + fakeBtn.width();
        QMetaObject::invokeMethod(menu, "openBelow",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(&fakeBtn))),
            Q_ARG(QVariant, 4.0));
        settleFrames(ctx, 20);
        double const belowX = menu->property("x").toDouble();
        double const belowY = menu->property("y").toDouble();
        double const belowW = menu->property("width").toDouble();
        int const belowOrig = menu->property("transformOrigin").toInt();
        bool const belowOk = std::abs((belowX + belowW) - trRight) <= 1.5
            && belowX < trX
            && std::abs(belowY - (trY + fakeBtn.height() + 4.0)) <= 1.5
            && belowOrig == QQuickItem::TopRight;

        QMetaObject::invokeMethod(menu, "openAt",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(&fakeBtn))),
            Q_ARG(QVariant, 0.0), Q_ARG(QVariant, fakeBtn.height() + 4.0));
        settleFrames(ctx, 20);
        double const autoX = menu->property("x").toDouble();
        double const autoY = menu->property("y").toDouble();
        double const autoW = menu->property("width").toDouble();
        int const autoOrig = menu->property("transformOrigin").toInt();
        bool const autoOk = std::abs((autoX + autoW) - trRight) <= 1.5
            && autoX < trX
            && std::abs(autoY - (trY + fakeBtn.height() + 4.0)) <= 1.5
            && autoOrig == QQuickItem::TopRight;

        double const brY = kWindowH - 40.0;
        fakeBtn.setPosition(QPointF(trX, brY));
        QMetaObject::invokeMethod(menu, "openBelow",
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(&fakeBtn))),
            Q_ARG(QVariant, 4.0));
        settleFrames(ctx, 20);
        double const aboveX = menu->property("x").toDouble();
        double const aboveY = menu->property("y").toDouble();
        double const aboveW = menu->property("width").toDouble();
        double const aboveH = menu->property("height").toDouble();
        int const aboveOrig = menu->property("transformOrigin").toInt();
        bool const aboveOk = std::abs((aboveX + aboveW) - trRight) <= 1.5
            && std::abs((aboveY + aboveH) - (brY - 4.0)) <= 1.5
            && aboveOrig == QQuickItem::BottomRight;

        invoke(menu, "closeInternally");
        settleFrames(ctx, 10);

        ctx.report(QStringLiteral("menu button-anchored popup stays under or above button near edges"),
            belowOk && autoOk && aboveOk,
            QStringLiteral("below=%1 (r=%2/%3 y=%4 orig=%5) auto=%6 (r=%7/%3 orig=%8) above=%9 (r=%10/%3 b=%11/%12 orig=%13)")
                .arg(belowOk).arg(belowX + belowW, 0, 'f', 1).arg(trRight, 0, 'f', 1).arg(belowY, 0, 'f', 1).arg(belowOrig)
                .arg(autoOk).arg(autoX + autoW, 0, 'f', 1).arg(autoOrig)
                .arg(aboveOk).arg(aboveX + aboveW, 0, 'f', 1).arg(aboveY + aboveH, 0, 'f', 1).arg(brY - 4.0, 0, 'f', 1).arg(aboveOrig));
    }

    // Downloads list bottom-first 25 ms stagger and 5 px rise (item 16).
    QQuickItem* strip = ctx.item(QStringLiteral("bottomStrip"));
    auto* dlMgr = DownloadsManager::instance();
    bool dlOk = false;
    QString dlDetail;
    if (strip && dlMgr) {
        dlMgr->upsertDownloadForTesting(QStringLiteral("dl-a"), QStringLiteral("a.tar.gz"),
            QStringLiteral("https://example.test/a.tar.gz"), QStringLiteral("/tmp/a.tar.gz"),
            1024, 1024, QStringLiteral("completed"));
        dlMgr->upsertDownloadForTesting(QStringLiteral("dl-b"), QStringLiteral("b.tar.gz"),
            QStringLiteral("https://example.test/b.tar.gz"), QStringLiteral("/tmp/b.tar.gz"),
            2048, 2048, QStringLiteral("completed"));
        dlMgr->upsertDownloadForTesting(QStringLiteral("dl-c"), QStringLiteral("c.tar.gz"),
            QStringLiteral("https://example.test/c.tar.gz"), QStringLiteral("/tmp/c.tar.gz"),
            4096, 4096, QStringLiteral("completed"));
        pump();
        invoke(strip, "openDownloadsPopover");
        pump();
        // Step 6 frames (~50 ms): bottom row (index 2) should already be rising/fading ahead of top row (index 0).
        double y0Mid = 5.0, y2Mid = 5.0, op0Mid = 0.0, op2Mid = 0.0;
        for (int i = 0; i < 6; ++i)
            renderFrame(ctx.window, ctx.driver);
        QObject* dlPop = strip->findChild<QObject*>(QStringLiteral("downloadsPopover"));
        QQuickItem* r0 = dlPop ? findInTree(dlPop->property("contentItem").value<QQuickItem*>(), QStringLiteral("downloadRow_0")) : nullptr;
        QQuickItem* r2 = dlPop ? findInTree(dlPop->property("contentItem").value<QQuickItem*>(), QStringLiteral("downloadRow_2")) : nullptr;
        if (r0 && r2) {
            y0Mid = r0->property("staggerY").toDouble();
            y2Mid = r2->property("staggerY").toDouble();
            op0Mid = r0->property("staggerOpacity").toDouble();
            op2Mid = r2->property("staggerOpacity").toDouble();
        }
        settleFrames(ctx, 45);
        double const y0End = r0 ? r0->property("staggerY").toDouble() : -1.0;
        double const op0End = r0 ? r0->property("staggerOpacity").toDouble() : -1.0;
        if (dlPop)
            invoke(dlPop, "close");
        dlMgr->clearForTesting();
        settleFrames(ctx, 20);
        // Bottom row (r2) starts at 0 ms, top row (r0) starts at +50 ms, so at ~50 ms r2 has progressed much further than r0.
        dlOk = r0 && r2 && (op2Mid > op0Mid + 0.15) && (y2Mid < y0Mid - 0.5) && std::abs(y0End) < 0.05 && op0End > 0.99;
        dlDetail = QStringLiteral("at ~50 ms: top(row0) op=%1 y=%2, bottom(row2) op=%3 y=%4; end op=%5 y=%6")
                       .arg(op0Mid, 0, 'f', 2).arg(y0Mid, 0, 'f', 2)
                       .arg(op2Mid, 0, 'f', 2).arg(y2Mid, 0, 'f', 2)
                       .arg(op0End, 0, 'f', 2).arg(y0End, 0, 'f', 2);
    }
    ctx.report(QStringLiteral("downloads list rises 5 px bottom-first with 25 ms stagger"), dlOk, dlDetail);
}

// Must-Fix 2 (RAV-76 review): Essentials are global in Ravel (even across Sandboxed Spaces),
// so switching from a shared Space to a Sandboxed Space and back must keep Essentials still.
void checkSandboxedSpaceEssentialsStill(Ctx& ctx)
{
    ensureBatch3SpaceFixture(ctx);
    QString const ws0 = ctx.pagerSpaces.value(0);
    QString const ws1 = ctx.pagerSpaces.value(1);
    QQuickItem* ess = ctx.item(QStringLiteral("essentialsGrid"));
    if (!ess) {
        ctx.report(QStringLiteral("pager sandboxed Space switch keeps Essentials still"), false,
            QStringLiteral("essentialsGrid missing"));
        return;
    }

    QString const prevMode = ctx.config->spaceLoginsMode(ws1, ctx.tabs->workspaceNameForId(ws1));
    ctx.config->setSpaceLoginsMode(ws1, QStringLiteral("sandboxed"));
    pump();
    bool const isSandboxed = ctx.tabs->isWorkspaceSandboxed(ws1);

    resetBatch3SpaceFixture(ctx, 0);
    QPointF const p0 = ess->mapToScene(QPointF(0, 0));
    double maxDriftX = 0.0;
    double maxDriftY = 0.0;
    auto watchFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            pump();
            ctx.driver->step();
            ctx.window->grabWindow();
            QPointF const p = ess->mapToScene(QPointF(0, 0));
            maxDriftX = std::max(maxDriftX, std::abs(p.x() - p0.x()));
            maxDriftY = std::max(maxDriftY, std::abs(p.y() - p0.y()));
        }
    };

    ctx.tabs->switchWorkspace(ws1);
    watchFrames(45);
    ctx.tabs->switchWorkspace(ws0);
    watchFrames(45);

    ctx.config->setSpaceLoginsMode(ws1, prevMode.isEmpty() ? QStringLiteral("shared") : prevMode);
    resetBatch3SpaceFixture(ctx, 0);

    ctx.report(QStringLiteral("pager sandboxed Space switch keeps Essentials still"),
        isSandboxed && maxDriftX <= 0.5 && maxDriftY <= 0.5,
        QStringLiteral("sandboxed=%1 maxDrift=(%2, %3) px").arg(isSandboxed).arg(maxDriftX, 0, 'f', 2).arg(maxDriftY, 0, 'f', 2));
}

// RAV-87: after reordering Spaces, SpaceStrip syncs its index and slides in the new direction.
void checkReorderedSpaceSlideDirection(Ctx& ctx)
{
    ensureBatch3SpaceFixture(ctx);
    QString const ws0 = ctx.pagerSpaces.value(0);
    QString const ws1 = ctx.pagerSpaces.value(1);
    QString const ws2 = ctx.pagerSpaces.value(2);
    QQuickItem* strip = ctx.spaceStrip();
    if (!strip || ws0.isEmpty() || ws1.isEmpty() || ws2.isEmpty()) {
        ctx.report(QStringLiteral("pager reordered Space slide direction follows new order"), false,
            QStringLiteral("spaceStrip or pagerSpaces missing"));
        return;
    }

    resetBatch3SpaceFixture(ctx, 0);
    bool const moved = ctx.tabs->moveWorkspace(ws2, 0); // [ws2 (0), ws0 (1), ws1 (2)], ws0 still active
    settleFrames(ctx, 10);
    int const syncedIdx = strip->property("activeIndex").toInt();
    double const syncedPos = strip->property("position").toDouble();
    bool const syncedStill = !strip->property("moving").toBool();

    auto sampleSlide = [&](QString const& targetWs, double& outMinPos, double& outMaxPos, double& outFirstDelta) {
        double const startPos = strip->property("position").toDouble();
        outMinPos = startPos;
        outMaxPos = startPos;
        outFirstDelta = 0.0;
        ctx.tabs->switchWorkspace(targetWs);
        for (int i = 0; i < 45; ++i) {
            pump();
            ctx.driver->step();
            double const pos = strip->property("position").toDouble();
            if (std::abs(outFirstDelta) < 1e-6 && std::abs(pos - startPos) > 1e-4)
                outFirstDelta = pos - startPos;
            outMinPos = std::min(outMinPos, pos);
            outMaxPos = std::max(outMaxPos, pos);
        }
    };

    // ws0 (1) -> ws2 (0): position must decrease (slide left-to-right).
    double minA = 0.0, maxA = 0.0, dFirstA = 0.0;
    sampleSlide(ws2, minA, maxA, dFirstA);
    int const endIdxA = strip->property("activeIndex").toInt();

    // ws2 (0) -> ws1 (2): position must increase (slide right-to-left).
    double minB = 0.0, maxB = 0.0, dFirstB = 0.0;
    sampleSlide(ws1, minB, maxB, dFirstB);
    int const endIdxB = strip->property("activeIndex").toInt();

    // Restore original order [ws0, ws1, ws2] and active ws0.
    ctx.tabs->moveWorkspace(ws2, 2);
    resetBatch3SpaceFixture(ctx, 0);

    bool const ok = moved
        && syncedIdx == 1 && std::abs(syncedPos - 1.0) < 0.001 && syncedStill
        && dFirstA < 0.0 && minA < 0.5 && endIdxA == 0
        && dFirstB > 0.0 && maxB > 1.5 && endIdxB == 2;
    ctx.report(QStringLiteral("pager reordered Space slide direction follows new order"), ok,
        QStringLiteral("moved=%1 sync=(idx=%2,pos=%3,still=%4) ws0->ws2=(d=%5,min=%6,end=%7) ws2->ws1=(d=%8,max=%9,end=%10)")
            .arg(moved).arg(syncedIdx).arg(syncedPos, 0, 'f', 2).arg(syncedStill)
            .arg(dFirstA, 0, 'f', 3).arg(minA, 0, 'f', 2).arg(endIdxA)
            .arg(dFirstB, 0, 'f', 3).arg(maxB, 0, 'f', 2).arg(endIdxB));
}

// RAV-108 R1: a cached SpacePagerPage must keep its collapsed "Pinned (N)" label live when tabs
// are pinned/unpinned while the page is already cached, so leaving the Space matches the live list.
void checkCachedPinnedCountLabel(Ctx& ctx)
{
    ensureBatch3SpaceFixture(ctx);
    QString const ws0 = ctx.pagerSpaces.value(0);
    QString const ws1 = ctx.pagerSpaces.value(1);
    QQuickItem* strip = ctx.spaceStrip();
    if (!strip || ws0.isEmpty() || ws1.isEmpty()) {
        ctx.report(QStringLiteral("pager cached page keeps collapsed Pinned (N) label live"), false,
            QStringLiteral("spaceStrip or pagerSpaces missing"));
        return;
    }

    bool const prevCollapsed = ctx.tabs->pinnedCollapsed();
    ctx.tabs->setPinnedCollapsed(true);
    resetBatch3SpaceFixture(ctx, 1); // ws1 active & warmed in cache with 0 pinned tabs

    int const pinA = ctx.tabs->createTabInWorkspace(ws1, QStringLiteral("data:text/html,<title>PinA</title>"), false);
    int const pinB = ctx.tabs->createTabInWorkspace(ws1, QStringLiteral("data:text/html,<title>PinB</title>"), false);
    ctx.tabs->setTabPinned(pinA, true);
    ctx.tabs->setTabPinned(pinB, true);
    settleFrames(ctx, 8);

    QQuickItem* liveLbl = ctx.sidebarList() ? findInTree(ctx.sidebarList(), QStringLiteral("sectionDividerPinnedLabel")) : nullptr;
    QString const liveText = liveLbl ? liveLbl->property("text").toString() : QString();
    int const ws1Idx = pagerSpaceIndex(ctx, ws1);

    ctx.tabs->switchWorkspace(ws0);
    pump();
    renderFrame(ctx.window, ctx.driver);

    QQuickItem* leavingPage = findInTree(strip, QStringLiteral("spacePagerAuxPage_%1").arg(ws1Idx));
    QQuickItem* leavingLbl = leavingPage ? findInTree(leavingPage, QStringLiteral("pagerCollapsedPinnedLabel")) : nullptr;
    QString const leavingText = leavingLbl ? leavingLbl->property("text").toString() : QString();
    int const leavingCount = leavingPage ? leavingPage->property("pinnedCountSnapshot").toInt() : -1;

    settleFrames(ctx, 50);
    ctx.tabs->closeTab(pinA);
    ctx.tabs->closeTab(pinB);
    ctx.tabs->setPinnedCollapsed(prevCollapsed);
    resetBatch3SpaceFixture(ctx, 0);

    bool const ok = liveText == QStringLiteral("Pinned (2)")
        && leavingText == liveText
        && leavingCount == 2;
    ctx.report(QStringLiteral("pager cached page keeps collapsed Pinned (N) label live"), ok,
        QStringLiteral("live='%1' leaving='%2' snapshotCount=%3").arg(liveText, leavingText).arg(leavingCount));
}

// RAV-108 / bug 01a28fb4: holding Ctrl+Alt+Right with OS-style 30 Hz key auto-repeat across
// 6 Spaces throttles repeats to ~120 ms per step, retargets the single critically damped spring
// monotonically without snap or restart, swaps in the live SidebarList only once when the final
// slide lands, stops at the Space reached on release, and never drops separate rapid taps.
void checkRapidSpaceSwitch(Ctx& ctx)
{
    ensureBatch3SpaceFixture(ctx);
    TabManager* tabs = ctx.tabs;
    QQuickItem* strip = ctx.spaceStrip();
    QQuickItem* list = ctx.sidebarList();
    QString const ws0 = ctx.pagerSpaces.value(0);
    if (!strip || !list || ws0.isEmpty()) {
        ctx.report(QStringLiteral("pager space-rapid auto-repeat glide is monotonic, throttled, and swaps live list once"), false,
            QStringLiteral("spaceStrip, sidebarList, or ws0 missing"));
        return;
    }

    QStringList extras;
    QStringList const colors { QStringLiteral("#E0AF68"), QStringLiteral("#F7768E"), QStringLiteral("#9ECE6A"), QStringLiteral("#BB9AF7") };
    for (int i = 0; i < 4; ++i) {
        QString const id = tabs->createWorkspace(QStringLiteral("Rapid%1").arg(i + 4), QStringLiteral("R"), QColor(colors[i]));
        tabs->createTabInWorkspace(id, QStringLiteral("data:text/html,<title>Rapid%1</title>").arg(i + 4), true);
        extras.append(id);
    }
    QString const targetWs = extras.last(); // index 6

    auto sendSpaceKey = [&ctx](QEvent::Type type, bool autoRepeat) {
        QKeyEvent ev(type, Qt::Key_Right, Qt::ControlModifier | Qt::AltModifier, QString(), autoRepeat);
        QCoreApplication::sendEvent(ctx.window, &ev);
    };

    Scenario s;
    s.name = QStringLiteral("space-rapid");
    s.recordPagerTrace = true;
    s.lengthMs = 1600;
    s.setup = [&ctx, tabs, ws0]() {
        tabs->switchWorkspace(ws0);
        settleFrames(ctx, 50);
    };
    s.teardown = [&ctx, tabs, ws0]() {
        tabs->switchWorkspace(ws0);
        settleFrames(ctx, 50);
    };
    auto stillItemPos = [&ctx](QString const& objName, bool yAxis) {
        return [&ctx, objName, yAxis]() -> double {
            QQuickItem* it = ctx.item(objName);
            if (!it)
                return kNaN;
            QPointF const p = it->mapToScene(QPointF(0, 0));
            return yAxis ? p.y() : p.x();
        };
    };
    s.watches = {
        { QStringLiteral("stripPos"), [&ctx]() {
             QQuickItem* st = ctx.spaceStrip();
             return st ? st->property("position").toDouble() : kNaN;
         } },
        { QStringLiteral("essentialsX"), stillItemPos(QStringLiteral("essentialsGrid"), false) },
        { QStringLiteral("essentialsY"), stillItemPos(QStringLiteral("essentialsGrid"), true) },
        { QStringLiteral("urlPillX"), stillItemPos(QStringLiteral("urlPill"), false) },
        { QStringLiteral("urlPillY"), stillItemPos(QStringLiteral("urlPill"), true) },
        { QStringLiteral("bottomStripX"), stillItemPos(QStringLiteral("bottomStrip"), false) },
        { QStringLiteral("bottomStripY"), stillItemPos(QStringLiteral("bottomStrip"), true) },
    };
    s.steps.append({ 200.0, QStringLiteral("rapid-press"), [sendSpaceKey]() { sendSpaceKey(QEvent::KeyPress, false); } });
    for (int k = 1; k <= 20; ++k) {
        double const tMs = 200.0 + k * 33.0;
        s.steps.append({ tMs, QStringLiteral("rapid-rep-%1").arg(k), [sendSpaceKey]() { sendSpaceKey(QEvent::KeyPress, true); } });
    }
    s.steps.append({ 890.0, QStringLiteral("rapid-release"), [sendSpaceKey]() { sendSpaceKey(QEvent::KeyRelease, false); } });

    int swapsBefore = 0;
    int swapsAfter = 0;
    s.setup = [&ctx, tabs, ws0, list, &swapsBefore]() {
        tabs->switchWorkspace(ws0);
        settleFrames(ctx, 50);
        swapsBefore = list->property("_deferredArrivalSwapCount").toInt();
    };
    s.teardown = [&ctx, tabs, ws0, list, &swapsAfter]() {
        swapsAfter = list->property("_deferredArrivalSwapCount").toInt();
        tabs->switchWorkspace(ws0);
        settleFrames(ctx, 50);
    };

    RunResult const r = runScenario(ctx, s);
    checkPagerTrace(ctx, s, r, QStringLiteral(" [bounce=subtle]"));

    int const wPos = watchIndex(s, QStringLiteral("stripPos"));
    int const trigIdx = r.triggerIndex.value(QStringLiteral("rapid-press"), -1);
    bool monotonic = (trigIdx >= 0 && wPos >= 0);
    bool noSnap = true;
    double maxStep = 0.0;
    double maxBackward = 0.0;
    double prevPos = 0.0;
    int flatStallFrames = 0;
    int maxFlatMidGlide = 0;
    for (int i = std::max(0, trigIdx); i < r.samples.size(); ++i) {
        double const pos = r.samples[i].values.value(wPos, kNaN);
        if (std::isnan(pos)) {
            monotonic = false;
            break;
        }
        if (i > trigIdx) {
            double const delta = pos - prevPos;
            if (delta < -1e-4) {
                monotonic = false;
                maxBackward = std::max(maxBackward, -delta);
            }
            if (delta > maxStep)
                maxStep = delta;
            if (delta > 0.45)
                noSnap = false;
            if (pos > 0.05 && pos < 5.95) {
                if (delta < 1e-4) {
                    ++flatStallFrames;
                    maxFlatMidGlide = std::max(maxFlatMidGlide, flatStallFrames);
                } else {
                    flatStallFrames = 0;
                }
            }
        }
        prevPos = pos;
    }

    QVariantMap const endSnap = r.samples.isEmpty() ? QVariantMap() : r.samples.last().pagerSnap;
    int const endActiveIdx = endSnap.value(QStringLiteral("activeIndex"), -1).toInt();
    double const endPos = endSnap.value(QStringLiteral("position"), -1.0).toDouble();
    bool const endMoving = endSnap.value(QStringLiteral("moving"), true).toBool();
    int const endPages = endSnap.value(QStringLiteral("pages")).toList().size();
    int const swapDelta = swapsAfter - swapsBefore;
    bool const noMidStall = (maxFlatMidGlide <= 2);
    bool const landedOnTarget = (endActiveIdx == 6 && std::abs(endPos - 6.0) < 0.01 && !endMoving && endPages == 1);
    ctx.report(QStringLiteral("pager space-rapid auto-repeat glide is monotonic, throttled, and swaps live list once"),
        monotonic && noSnap && noMidStall && landedOnTarget && swapDelta == 1,
        QStringLiteral("monotonic=%1 (maxBack=%2) noSnap=%3 (maxStep=%4) noMidStall=%5 (maxFlat=%6) end=(idx=%7 pos=%8 moving=%9 pages=%10) liveSwaps=%11")
            .arg(monotonic).arg(maxBackward, 0, 'f', 4).arg(noSnap).arg(maxStep, 0, 'f', 3)
            .arg(noMidStall).arg(maxFlatMidGlide).arg(endActiveIdx).arg(endPos, 0, 'f', 3)
            .arg(endMoving).arg(endPages).arg(swapDelta));

    // Separate rapid presses (non-auto-repeat, 40 ms apart — well below 120 ms repeat throttle)
    // must never be dropped.
    tabs->switchWorkspace(ws0);
    settleFrames(ctx, 50);
    for (int tap = 0; tap < 3; ++tap) {
        sendSpaceKey(QEvent::KeyPress, false);
        sendSpaceKey(QEvent::KeyRelease, false);
        settleFrames(ctx, 5); // ~42 ms
    }
    settleFrames(ctx, 60);
    int const tapEndIdx = strip->property("activeIndex").toInt();
    bool const tapMoving = strip->property("moving").toBool();
    ctx.report(QStringLiteral("pager space-rapid never drops separate rapid key presses"),
        tapEndIdx == 3 && !tapMoving,
        QStringLiteral("3 rapid taps (42 ms apart) -> endIdx=%1 (want 3), moving=%2").arg(tapEndIdx).arg(tapMoving));

    // Clean up extra Spaces and return to ws0.
    tabs->switchWorkspace(ws0);
    for (int i = extras.size() - 1; i >= 0; --i)
        tabs->deleteWorkspace(extras[i]);
    settleFrames(ctx, 20);
    (void)targetWs;
}

// RAV-76 / item 4 budget: 200-tab Space switch keeps p95 <= 2 ms after the first frame;
// the first (delegate-creation) frame is reported separately and must stay under 8 ms.
// Measures switching INTO the 200-tab Space (warm and uncached/cold), OUT OF the 200-tab Space,
// and a 5-Space jump.
void runSpaceSwitchBudget(Ctx& ctx, QString const& tag)
{
    ensureBatch3SpaceFixture(ctx);
    QString const ws0 = ctx.pagerSpaces.value(0);
    QString const ws1 = ctx.pagerSpaces.value(1);
    TabManager* tabs = ctx.tabs;
    constexpr double kDelegateFrameMaxMs = 8.0;

    auto measureDirection = [&](QString const& label, QString const& startWs, QString const& endWs, bool releaseCacheBefore = false) {
        Scenario s;
        s.name = label;
        s.lengthMs = 850;
        s.readAfterRender = true;
        s.setup = [&ctx, tabs, startWs, releaseCacheBefore]() {
            tabs->switchWorkspace(startWs);
            settleFrames(ctx, 50);
            if (releaseCacheBefore) {
                if (QQuickItem* st = ctx.spaceStrip()) {
                    QMetaObject::invokeMethod(st, "releaseCachedPages");
                    pump();
                }
            }
        };
        s.teardown = [&ctx, tabs, ws0]() {
            tabs->switchWorkspace(ws0);
            settleFrames(ctx, 50);
        };
        s.steps = {
            { 200, label, [tabs, endWs]() { tabs->switchWorkspace(endWs); } },
        };
        s.watches = {
            { QStringLiteral("stripPos"), [&ctx]() {
                 QQuickItem* st = ctx.spaceStrip();
                 return st ? st->property("position").toDouble() : kNaN;
             } },
        };

        collectGarbage(ctx);
        runScenario(ctx, s); // warm-up

        QVector<double> firstFramesCpu;
        QVector<double> firstFramesWall;
        QVector<double> slideFramesCpu;
        QVector<double> slideFramesWall;
        QVector<double> slideRunMaxCpu;
        bool syncSeen = true;
        double slowestCpuMs = -1.0;
        double slowestWallMs = 0.0;
        int slowestRun = 0;
        int slowestFrame = 0;
        double slowestSinceMs = 0.0;
        double slowestPos = kNaN;
        for (int run = 0; run < kBudgetRuns; ++run) {
            collectGarbage(ctx);
            RunResult const r = runScenario(ctx, s);
            int const trigIdx = r.triggerIndex.value(label, -1);
            double thisRunSlideMaxCpu = -1.0;
            for (int i = 0; i < r.samples.size(); ++i) {
                Sample const& smp = r.samples[i];
                syncSeen = syncSeen && smp.syncSeen;
                if (trigIdx >= 0 && i == trigIdx) {
                    // Include switchWorkspace() + post-trigger pump() so delegate creation and
                    // model/aux-page setup are timed along with the first frame's polish and sync.
                    firstFramesCpu.append(smp.triggerCpuMs + smp.cpuMs);
                    firstFramesWall.append(smp.triggerWallMs + smp.wallMs);
                } else if (smp.animating && (trigIdx < 0 || i > trigIdx)) {
                    slideFramesCpu.append(smp.cpuMs);
                    slideFramesWall.append(smp.wallMs);
                    if (smp.cpuMs > thisRunSlideMaxCpu)
                        thisRunSlideMaxCpu = smp.cpuMs;
                    if (smp.cpuMs > slowestCpuMs) {
                        slowestCpuMs = smp.cpuMs;
                        slowestWallMs = smp.wallMs;
                        slowestRun = run + 1;
                        slowestFrame = smp.frame;
                        slowestSinceMs = smp.sinceTriggerMs;
                        slowestPos = smp.values.value(0, kNaN);
                    }
                }
            }
            if (thisRunSlideMaxCpu >= 0.0)
                slideRunMaxCpu.append(thisRunSlideMaxCpu);
        }
        Budget const bFirstCpu = budgetOf(firstFramesCpu, syncSeen);
        Budget const bFirstWall = budgetOf(firstFramesWall, syncSeen);
        Budget const bSlideCpu = budgetOf(slideFramesCpu, syncSeen);
        double const slideMedRunMaxCpu = medianOf(slideRunMaxCpu);
        Budget const bSlideWall = budgetOf(slideFramesWall, syncSeen);
        QString const delegateName = QStringLiteral("budget %1 delegate-creation frame%2").arg(label, tag);
        QString const delegateDetail = QStringLiteral("%1 runs: cpu median %2 ms, max %3 ms (limit median %4 ms); wall median %5 ms, max %6 ms")
            .arg(bFirstCpu.frames).arg(bFirstCpu.p50, 0, 'f', 3).arg(bFirstCpu.max, 0, 'f', 3)
            .arg(kDelegateFrameMaxMs, 0, 'f', 1)
            .arg(bFirstWall.p50, 0, 'f', 3).arg(bFirstWall.max, 0, 'f', 3);
        ctx.report(delegateName, bFirstCpu.frames > 0 && bFirstCpu.p50 <= kDelegateFrameMaxMs, delegateDetail);
        ctx.report(QStringLiteral("budget %1 after first frame%2").arg(label, tag),
            bSlideCpu.frames > 0 && !slideRunMaxCpu.isEmpty()
                && bSlideCpu.p95 <= kBudgetP95Ms && slideMedRunMaxCpu <= kBudgetMaxMs,
            QStringLiteral("%1 animating frames x %2 runs: cpu p50 %3 ms, p95 %4 ms, p99 %5 ms, run-max median %6 ms, max %7 ms (limits p95 %8, run-max %9); wall p95 %10 ms, max %11 ms")
                .arg(bSlideCpu.frames / kBudgetRuns).arg(kBudgetRuns)
                .arg(bSlideCpu.p50, 0, 'f', 3).arg(bSlideCpu.p95, 0, 'f', 3).arg(bSlideCpu.p99, 0, 'f', 3)
                .arg(slideMedRunMaxCpu, 0, 'f', 3).arg(bSlideCpu.max, 0, 'f', 3)
                .arg(kBudgetP95Ms, 0, 'f', 1).arg(kBudgetMaxMs, 0, 'f', 1)
                .arg(bSlideWall.p95, 0, 'f', 3).arg(bSlideWall.max, 0, 'f', 3));
        if (slowestCpuMs >= 0.0) {
            std::cout << "  slowest cpu frame: run " << slowestRun << ", frame " << slowestFrame << ", "
                      << QString::number(slowestSinceMs, 'f', 1).toStdString() << " ms after '"
                      << label.toStdString() << "' (pos=" << QString::number(slowestPos, 'f', 3).toStdString()
                      << "): " << QString::number(slowestCpuMs, 'f', 3).toStdString() << " ms cpu ("
                      << QString::number(slowestWallMs, 'f', 3).toStdString() << " ms wall)\n";
        }
    };

    measureDirection(QStringLiteral("space-pick"), ws1, ws0);
    measureDirection(QStringLiteral("space-pick-cold"), ws1, ws0, /*releaseCacheBefore=*/true);
    measureDirection(QStringLiteral("space-pick-leave-200"), ws0, ws1);

    // 5-Space jump (ws0 -> ws4 across 3 intermediate Spaces) and 6-Space rapid auto-repeat hold.
    QString const ws3 = tabs->createWorkspace(QStringLiteral("Jump4"), QStringLiteral("J"), QColor(QStringLiteral("#E0AF68")));
    QString const ws4 = tabs->createWorkspace(QStringLiteral("Jump5"), QStringLiteral("K"), QColor(QStringLiteral("#F7768E")));
    tabs->createTabInWorkspace(ws3, QStringLiteral("data:text/html,<title>Jump4</title>"), true);
    tabs->createTabInWorkspace(ws4, QStringLiteral("data:text/html,<title>Jump5</title>"), true);
    tabs->switchWorkspace(ws0);
    settleFrames(ctx, 20);
    measureDirection(QStringLiteral("space-jump-5"), ws0, ws4);

    // 6-Space rapid hold with OS-style 30 Hz auto-repeat from 200-tab Space ws0 -> ws6.
    QString const ws5 = tabs->createWorkspace(QStringLiteral("Jump6"), QStringLiteral("L"), QColor(QStringLiteral("#9ECE6A")));
    QString const ws6 = tabs->createWorkspace(QStringLiteral("Jump7"), QStringLiteral("M"), QColor(QStringLiteral("#BB9AF7")));
    tabs->createTabInWorkspace(ws5, QStringLiteral("data:text/html,<title>Jump6</title>"), true);
    tabs->createTabInWorkspace(ws6, QStringLiteral("data:text/html,<title>Jump7</title>"), true);
    {
        auto sendSpaceKey = [&ctx](QEvent::Type type, bool autoRepeat) {
            QKeyEvent ev(type, Qt::Key_Right, Qt::ControlModifier | Qt::AltModifier, QString(), autoRepeat);
            QCoreApplication::sendEvent(ctx.window, &ev);
        };
        Scenario s;
        s.name = QStringLiteral("space-rapid");
        s.lengthMs = 1550;
        s.readAfterRender = true;
        s.setup = [&ctx, tabs, ws0]() {
            tabs->switchWorkspace(ws0);
            settleFrames(ctx, 50);
        };
        s.teardown = [&ctx, tabs, ws0]() {
            tabs->switchWorkspace(ws0);
            settleFrames(ctx, 50);
        };
        s.steps.append({ 200.0, QStringLiteral("space-rapid"), [sendSpaceKey]() { sendSpaceKey(QEvent::KeyPress, false); } });
        for (int k = 1; k <= 20; ++k)
            s.steps.append({ 200.0 + k * 33.0, QStringLiteral("rapid-rep-%1").arg(k), [sendSpaceKey]() { sendSpaceKey(QEvent::KeyPress, true); } });
        s.steps.append({ 890.0, QStringLiteral("rapid-release"), [sendSpaceKey]() { sendSpaceKey(QEvent::KeyRelease, false); } });
        s.watches = {
            { QStringLiteral("stripPos"), [&ctx]() {
                 QQuickItem* st = ctx.spaceStrip();
                 return st ? st->property("position").toDouble() : kNaN;
             } },
            { QStringLiteral("activeIdx"), [&ctx]() {
                 QQuickItem* st = ctx.spaceStrip();
                 return st ? st->property("activeIndex").toDouble() : kNaN;
             } },
        };

        collectGarbage(ctx);
        runScenario(ctx, s); // warm-up

        QVector<double> firstFramesCpu, firstFramesWall, slideFramesCpu, slideFramesWall, slideRunMaxCpu;
        bool syncSeen = true;
        for (int run = 0; run < kBudgetRuns; ++run) {
            collectGarbage(ctx);
            RunResult const r = runScenario(ctx, s);
            int const trigIdx = r.triggerIndex.value(QStringLiteral("space-rapid"), -1);
            double thisRunSlideMaxCpu = -1.0;
            double prevActiveIdx = 0.0;
            for (int i = 0; i < r.samples.size(); ++i) {
                Sample const& smp = r.samples[i];
                syncSeen = syncSeen && smp.syncSeen;
                double const curActiveIdx = smp.values.value(1, prevActiveIdx);
                bool const switchedThisFrame = (trigIdx >= 0 && i == trigIdx)
                    || (i > trigIdx && trigIdx >= 0 && std::abs(curActiveIdx - prevActiveIdx) > 0.5);
                prevActiveIdx = curActiveIdx;
                if (switchedThisFrame) {
                    firstFramesCpu.append(smp.triggerCpuMs + smp.cpuMs);
                    firstFramesWall.append(smp.triggerWallMs + smp.wallMs);
                } else if (smp.animating && (trigIdx < 0 || i > trigIdx)) {
                    double const frameCpu = smp.cpuMs + smp.triggerCpuMs;
                    double const frameWall = smp.wallMs + smp.triggerWallMs;
                    slideFramesCpu.append(frameCpu);
                    slideFramesWall.append(frameWall);
                    if (frameCpu > thisRunSlideMaxCpu)
                        thisRunSlideMaxCpu = frameCpu;
                }
            }
            if (thisRunSlideMaxCpu >= 0.0)
                slideRunMaxCpu.append(thisRunSlideMaxCpu);
        }
        Budget const bFirstCpu = budgetOf(firstFramesCpu, syncSeen);
        Budget const bFirstWall = budgetOf(firstFramesWall, syncSeen);
        Budget const bSlideCpu = budgetOf(slideFramesCpu, syncSeen);
        double const slideMedRunMaxCpu = medianOf(slideRunMaxCpu);
        Budget const bSlideWall = budgetOf(slideFramesWall, syncSeen);
        ctx.report(QStringLiteral("budget space-rapid delegate-creation frame%1").arg(tag),
            bFirstCpu.frames > 0 && bFirstCpu.p50 <= kDelegateFrameMaxMs,
            QStringLiteral("%1 runs: cpu median %2 ms, max %3 ms (limit median %4 ms); wall median %5 ms, max %6 ms")
                .arg(bFirstCpu.frames).arg(bFirstCpu.p50, 0, 'f', 3).arg(bFirstCpu.max, 0, 'f', 3)
                .arg(kDelegateFrameMaxMs, 0, 'f', 1)
                .arg(bFirstWall.p50, 0, 'f', 3).arg(bFirstWall.max, 0, 'f', 3));
        ctx.report(QStringLiteral("budget space-rapid after first frame%1").arg(tag),
            bSlideCpu.frames > 0 && !slideRunMaxCpu.isEmpty()
                && bSlideCpu.p95 <= kBudgetP95Ms && slideMedRunMaxCpu <= kBudgetMaxMs,
            QStringLiteral("%1 animating frames x %2 runs: cpu p50 %3 ms, p95 %4 ms, p99 %5 ms, run-max median %6 ms, max %7 ms (limits p95 %8, run-max %9); wall p95 %10 ms, max %11 ms")
                .arg(bSlideCpu.frames / kBudgetRuns).arg(kBudgetRuns)
                .arg(bSlideCpu.p50, 0, 'f', 3).arg(bSlideCpu.p95, 0, 'f', 3).arg(bSlideCpu.p99, 0, 'f', 3)
                .arg(slideMedRunMaxCpu, 0, 'f', 3).arg(bSlideCpu.max, 0, 'f', 3)
                .arg(kBudgetP95Ms, 0, 'f', 1).arg(kBudgetMaxMs, 0, 'f', 1)
                .arg(bSlideWall.p95, 0, 'f', 3).arg(bSlideWall.max, 0, 'f', 3));
    }

    tabs->switchWorkspace(ws0);
    tabs->deleteWorkspace(ws6);
    tabs->deleteWorkspace(ws5);
    tabs->deleteWorkspace(ws4);
    tabs->deleteWorkspace(ws3);
    settleFrames(ctx, 20);
}

} // namespace

QStringList scenarioNames()
{
    return { QStringLiteral("sidebar"), QStringLiteral("sidebar-dock"), QStringLiteral("sidebar-reveal"), QStringLiteral("toast"),
        QStringLiteral("pill-glide"), QStringLiteral("pill-glide-move"), QStringLiteral("row-press"),
        QStringLiteral("folder-open"), QStringLiteral("folder-close"), QStringLiteral("tab-new"), QStringLiteral("tab-close"),
        QStringLiteral("pin"), QStringLiteral("to-essentials"), QStringLiteral("drag-drop"), QStringLiteral("reveal-row"),
        QStringLiteral("folder-header"), QStringLiteral("drag-into-folder"), QStringLiteral("essentials-reflow"),
        QStringLiteral("tab-into-essentials"),
        QStringLiteral("space-pick"), QStringLiteral("space-jump"), QStringLiteral("space-swipe"),
        QStringLiteral("space-interrupt"), QStringLiteral("palette-open"), QStringLiteral("palette-arrow"),
        QStringLiteral("palette-scope"), QStringLiteral("menu-open"), QStringLiteral("menu-highlight-sweep") };
}

namespace {
QStringList const kListScenarios { QStringLiteral("folder-open"), QStringLiteral("folder-close"), QStringLiteral("tab-new"),
    QStringLiteral("tab-close"), QStringLiteral("pin"), QStringLiteral("to-essentials"), QStringLiteral("drag-drop"),
    QStringLiteral("reveal-row"), QStringLiteral("folder-header"), QStringLiteral("drag-into-folder"),
    QStringLiteral("essentials-reflow"), QStringLiteral("tab-into-essentials") };
QStringList const kBatch3Scenarios { QStringLiteral("space-pick"), QStringLiteral("space-jump"),
    QStringLiteral("space-swipe"), QStringLiteral("space-interrupt"), QStringLiteral("palette-open"),
    QStringLiteral("palette-arrow"), QStringLiteral("palette-scope"), QStringLiteral("menu-open"),
    QStringLiteral("menu-highlight-sweep") };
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

    // RAVEL_RECORD_THEME=light|dark records in that theme (before/after captures in both).
    QString const theme = qEnvironmentVariable("RAVEL_RECORD_THEME");
    if (theme == QStringLiteral("light") || theme == QStringLiteral("dark")) {
        ctx.config->setThemeMode(theme);
        settleFrames(ctx, 30);
    }

    // Trace the press springs on their NumberAnimation twins, so trace.json and the curve checks see
    // them move (the frames look the same either way).
    setTrace(ctx, true);
    Scenario const s = makeScenario(ctx, scenario);
    RunResult const r = runScenario(ctx, s, framesDir);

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
    // Where the active row's pill is drawn once the run is over (scene px, with its glow's reach),
    // for close-up crops of its edges.
    QJsonObject pillRect;
    if (QQuickItem* pill = ctx.pill()) {
        QQuickItem* body = findInTree(pill, QStringLiteral("sidebarActivePillBody"));
        QQuickItem* halo = body ? findInTree(body, QStringLiteral("tabRowActiveAccentHalo")) : nullptr;
        if (body) {
            QRectF const b = body->mapRectToScene(body->boundingRect());
            pillRect = QJsonObject { { QStringLiteral("x"), b.x() }, { QStringLiteral("y"), b.y() },
                { QStringLiteral("width"), b.width() }, { QStringLiteral("height"), b.height() },
                { QStringLiteral("glowPad"), halo ? halo->property("padX").toDouble() : 0.0 } };
        }
    }
    QJsonObject const trace {
        { QStringLiteral("scenario"), scenario },
        { QStringLiteral("theme"), ctx.config->themeMode() },
        { QStringLiteral("pill"), pillRect },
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
    if (s.recordPagerTrace)
        checkPagerTrace(ctx, s, r, QString());
    encodeClips(outDir, scenario);
    return ctx.failures == 0 ? 0 : 1;
}

int verifyMotion(QQuickWindow* window)
{
    Ctx ctx;
    if (!prepare(ctx, window))
        return 1;
    DriverSession session(ctx);

    // For working on one part: RAVEL_VERIFY_MOTION_ONLY=<list scenario>,...,paths,focus,clip runs
    // only those (list scenarios at every Bounce level) and skips everything else. Never a gate.
    QStringList const only = qEnvironmentVariable("RAVEL_VERIFY_MOTION_ONLY").split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (!only.isEmpty()) {
        std::cout << "verify-motion: partial run (" << only.join(QLatin1Char(',')).toStdString() << ")\n";
        setTrace(ctx, true);
        for (QString const& level : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
            ctx.config->setMotionBounce(level);
            pump();
            QString const tag = QStringLiteral(" [bounce=%1]").arg(level);
            for (QString const& name : kListScenarios) {
                if (!only.contains(name))
                    continue;
                Scenario const s = makeScenario(ctx, name);
                RunResult const r = runScenario(ctx, s);
                checkCurves(ctx, s, r, tag);
                if (name == QStringLiteral("drag-drop"))
                    checkDragDrop(ctx, s, r, tag);
                if (name == QStringLiteral("folder-header"))
                    checkFolderHeader(ctx, s, r, tag);
                if (name == QStringLiteral("drag-into-folder"))
                    checkDragIntoFolder(ctx, s, r, tag);
                if (name == QStringLiteral("essentials-reflow"))
                    checkEssentialsReflow(ctx, s, r, tag);
                if (name == QStringLiteral("tab-into-essentials"))
                    checkTabIntoEssentials(ctx, s, r, tag);
            }
        }
        ctx.config->setMotionBounce(QStringLiteral("subtle"));
        pump();
        ensureRowFixture(ctx);
        ensureListFixture(ctx);
        if (only.contains(QStringLiteral("paths")))
            checkDragPaths(ctx);
        if (only.contains(QStringLiteral("focus")))
            checkFolderHeaderFocusRing(ctx);
        if (only.contains(QStringLiteral("clip")))
            checkPillUnclipped(ctx);
        for (QString const& name : kBatch3Scenarios) {
            if (!only.contains(name) && !only.contains(QStringLiteral("batch3")))
                continue;
            Scenario const s = makeScenario(ctx, name);
            RunResult const r = runScenario(ctx, s);
            checkCurves(ctx, s, r, QStringLiteral(" [bounce=subtle]"));
            if (s.recordPagerTrace)
                checkPagerTrace(ctx, s, r, QStringLiteral(" [bounce=subtle]"));
            if (name == QStringLiteral("menu-highlight-sweep"))
                checkMenuHighlightSweepAndKeyboard(ctx, s, r);
        }
        if (only.contains(QStringLiteral("menu-open")) || only.contains(QStringLiteral("batch3")))
            checkMenuAndDownloadsDetails(ctx);
        if (only.contains(QStringLiteral("space-pick")) || only.contains(QStringLiteral("space-rapid")) || only.contains(QStringLiteral("batch3"))) {
            checkSandboxedSpaceEssentialsStill(ctx);
            checkReorderedSpaceSlideDirection(ctx);
            checkCachedPinnedCountLabel(ctx);
            checkRapidSpaceSwitch(ctx);
        }
        if (only.contains(QStringLiteral("batch3-reduced")) || only.contains(QStringLiteral("batch3"))) {
            for (QString const& m : { QStringLiteral("reduced"), QStringLiteral("off") }) {
                ctx.config->setMotionMode(m);
                pump();
                checkBatch3ReducedAndOff(ctx, m);
            }
            ctx.config->setMotionMode(QStringLiteral("full"));
            pump();
        }
        if (only.contains(QStringLiteral("batch3-budget"))) {
            setTrace(ctx, false);
            ctx.config->setMotionBounce(QStringLiteral("subtle"));
            pump();
            QVector<ImportPlanItem> items;
            items.reserve(kFixtureTabs);
            for (int i = 0; i < kFixtureTabs; ++i) {
                ImportPlanItem it;
                it.url = QStringLiteral("https://motion-fixture.example.test/tab/%1").arg(i);
                it.title = QStringLiteral("Fixture tab %1").arg(i);
                it.forceToday = true;
                items.append(it);
            }
            ctx.tabs->applyImportPlan(ctx.tabs->currentWorkspaceId(), false, {}, items);
            for (int i = 0; i < 20; ++i)
                pump();
            runSpaceSwitchBudget(ctx, QStringLiteral(" [%1 tabs]").arg(kFixtureTabs));
            for (QString const& name : { QStringLiteral("palette-open"), QStringLiteral("palette-arrow"),
                     QStringLiteral("palette-scope"), QStringLiteral("menu-open"), QStringLiteral("menu-highlight-sweep") }) {
                runBudget(ctx, makeScenario(ctx, name), QStringLiteral(" [%1 tabs]").arg(kFixtureTabs));
            }
        }
        std::cerr << "verify-motion: partial run, " << ctx.failures << " check(s) failed\n";
        return ctx.failures == 0 ? 0 : 1;
    }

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
            RunResult const r = runScenario(ctx, s);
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
    QHash<QString, std::pair<Scenario, RunResult>> landRuns;
    for (QString const& level : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
        ctx.config->setMotionBounce(level);
        pump();
        QString const tag = QStringLiteral(" [bounce=%1]").arg(level);
        for (QString const& name : kListScenarios) {
            Scenario const s = makeScenario(ctx, name);
            RunResult const r = runScenario(ctx, s);
            checkCurves(ctx, s, r, tag);
            if (level == QStringLiteral("subtle"))
                checkListCurvesDiscriminate(ctx, s, r);
            if (name == QStringLiteral("pin") || name == QStringLiteral("to-essentials") || name == QStringLiteral("drag-drop")
                || name == QStringLiteral("drag-into-folder") || name == QStringLiteral("essentials-reflow")
                || name == QStringLiteral("tab-into-essentials"))
                checkTravelLands(ctx, s, r, tag);
            if (name == QStringLiteral("drag-drop"))
                checkDragDrop(ctx, s, r, tag);
            if (name == QStringLiteral("folder-header"))
                checkFolderHeader(ctx, s, r, tag);
            if (name == QStringLiteral("drag-into-folder"))
                checkDragIntoFolder(ctx, s, r, tag);
            if (name == QStringLiteral("essentials-reflow"))
                checkEssentialsReflow(ctx, s, r, tag);
            if (name == QStringLiteral("tab-into-essentials"))
                checkTabIntoEssentials(ctx, s, r, tag);
            if (name == QStringLiteral("essentials-reflow"))
                landRuns.insert(level, { s, r });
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
    // A tile dropped into the Essentials lets go on the release spring, which follows Bounce.
    for (QString const& played : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
        for (QString const& expected : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
            if (played == expected || !landRuns.contains(played))
                continue;
            ctx.config->setMotionBounce(expected);
            pump();
            auto const& run = landRuns[played];
            bool rejected = false;
            QString seen;
            for (CurveSpec const& c : run.first.curves()) {
                if (c.trigger != QStringLiteral("drop") || c.key != QStringLiteral("mailScale"))
                    continue;
                CurveFit const f = fitCurve(run.first, run.second, c);
                rejected = f.problem.isEmpty() && !f.ok();
                seen = QStringLiteral("error %1 % (limit %2)").arg(f.err, 0, 'f', 2).arg(f.tolPx, 0, 'f', 2);
            }
            ctx.report(QStringLiteral("essentials-reflow landing check rejects the wrong Bounce level (expects %1, %2's spring played)").arg(expected, played),
                rejected, seen);
        }
    }
    ctx.config->setMotionBounce(QStringLiteral("subtle"));
    pump();
    checkDragPaths(ctx);
    checkFolderHeaderFocusRing(ctx);
    checkPillUnclipped(ctx);

    // 3d. Step 0: reused rows carry nothing over a Space switch.
    checkReuseSpaceSwitch(ctx);

    // 3e. Batch 3 (RAV-76: items 4, 7, 16): Space pager, Command Palette, anchor-origin menus & Downloads stagger.
    setTrace(ctx, true);
    ctx.config->setMotionBounce(QStringLiteral("subtle"));
    pump();
    for (QString const& name : kBatch3Scenarios) {
        Scenario const s = makeScenario(ctx, name);
        RunResult const r = runScenario(ctx, s);
        checkCurves(ctx, s, r, QStringLiteral(" [bounce=subtle]"));
        if (s.recordPagerTrace)
            checkPagerTrace(ctx, s, r, QStringLiteral(" [bounce=subtle]"));
        if (name == QStringLiteral("menu-highlight-sweep"))
            checkMenuHighlightSweepAndKeyboard(ctx, s, r);
    }
    checkMenuAndDownloadsDetails(ctx);
    checkSandboxedSpaceEssentialsStill(ctx);
    checkReorderedSpaceSlideDirection(ctx);
    checkCachedPinnedCountLabel(ctx);
    checkRapidSpaceSwitch(ctx);

    // 4. The 2 ms GUI-thread CPU budget at fixed 120 Hz steps: default session, then a 200-tab
    // Space. The press springs run on their real ScaleAnimators here. The list scenarios (batch 2
    // and Erik's additions) run only in the 200-tab Space: their rows are the same fixture in both,
    // with 200 more rows in the list there, so it is the heavier case.
    setTrace(ctx, false);
    auto budgets = [&](QString const& fixture, bool listScenarios) {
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
                if (!listScenarios)
                    break;
                if (level != QStringLiteral("subtle") && name != QStringLiteral("tab-new"))
                    continue;
                runBudget(ctx, makeScenario(ctx, name), QStringLiteral(" [%1, bounce=%2]").arg(fixture, level));
            }
        }
        ctx.config->setMotionBounce(QStringLiteral("subtle"));
        pump();
    };
    budgets(QStringLiteral("default session"), false);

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
    budgets(QStringLiteral("%1 tabs").arg(kFixtureTabs), true);
    runSpaceSwitchBudget(ctx, QStringLiteral(" [%1 tabs]").arg(kFixtureTabs));
    for (QString const& name : { QStringLiteral("palette-open"), QStringLiteral("palette-arrow"),
             QStringLiteral("palette-scope"), QStringLiteral("menu-open"), QStringLiteral("menu-highlight-sweep") }) {
        runBudget(ctx, makeScenario(ctx, name), QStringLiteral(" [%1 tabs]").arg(kFixtureTabs));
    }

    if (ctx.failures == 0)
        std::cout << "verify-motion: all checks passed\n";
    else
        std::cerr << "verify-motion: " << ctx.failures << " check(s) failed\n";
    return ctx.failures == 0 ? 0 : 1;
}

}
