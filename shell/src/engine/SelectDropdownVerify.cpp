#include "engine/SelectDropdownVerify.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRectF>
#include <QStringList>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <utility>

namespace Ravel {

namespace {

// Every case on one page, at fixed places, so each select's rect is known. Each select logs its
// input and change events to window.__log.
constexpr char kSelectPage[] = R"HTML(<!DOCTYPE html><html><head><meta charset="utf-8"><title>Select Probe</title>
<style>
html,body{margin:0;font:14px sans-serif;background:#f1f5f9;color:#0f172a}
body{height:2600px;position:relative}
h1{position:absolute;left:40px;top:0;margin:8px 0;font-size:16px}
select,input{font:14px sans-serif}
.s{position:absolute}
#plain{left:40px;top:44px;width:180px}
#req{left:260px;top:44px;width:200px}
#styled{left:500px;top:40px;width:240px;appearance:none;-webkit-appearance:none;border:1px solid #94a3b8;
  border-radius:8px;padding:8px 36px 8px 12px;color:#0f172a;
  background:#fff url("data:image/svg+xml;utf8,<svg xmlns='http://www.w3.org/2000/svg' width='12' height='8'><path d='M1 1l5 5 5-5' fill='none' stroke='%23334155' stroke-width='2'/></svg>") no-repeat right 12px center}
#groups{left:40px;top:120px;width:200px}
#long{left:260px;top:120px;width:200px}
#dl{left:500px;top:120px;width:200px}
#frame{position:absolute;left:40px;top:200px;width:320px;height:120px;border:1px solid #cbd5e1;background:#fff}
#blank{position:absolute;left:420px;top:240px;width:160px;height:60px;background:#e2e8f0}
#deep{left:200px;top:1500px;width:200px}
#edge{position:fixed;right:6px;bottom:6px;width:200px}
#offleft{left:-350px;top:420px;width:480px}
</style></head><body>
<h1>Dropdown menus</h1>
<select id="plain" class="s"><option value="apple">Apple</option><option value="banana">Banana</option>
<option value="cherry">Cherry</option><option value="date">Date</option><option value="elderberry">Elderberry</option></select>
<form id="form" onsubmit="return false"><select id="req" class="s" required><option value="">&mdash; Choose One &mdash;</option>
<option value="yes">Yes</option><option value="no">No</option></select></form>
<select id="styled" class="s"><option value="">&mdash; Choose One &mdash;</option><option value="self">Employee only</option>
<option value="spouse">Employee + Spouse</option><option value="family">Employee + Family</option></select>
<select id="groups" class="s"><optgroup label="Fruit"><option value="apple">Apple</option>
<option value="pear" disabled>Pear (sold out)</option><option value="plum">Plum</option></optgroup>
<optgroup label="Vegetables"><option value="kale">Kale</option><option value="leek">Leek</option></optgroup></select>
<select id="long" class="s"></select>
<input id="dl" class="s" list="fruits" placeholder="Type a fruit"><datalist id="fruits"><option value="Apricot">
<option value="Avocado"><option value="Banana"></datalist>
<iframe id="frame" srcdoc="<!DOCTYPE html><style>body{margin:0;font:14px sans-serif}</style><select id='inner' style='position:absolute;left:30px;top:40px;width:160px'><option value='red'>Red</option><option value='green'>Green</option><option value='blue'>Blue</option></select><script>window.__log=[];var s=document.getElementById('inner');['input','change'].forEach(function(t){s.addEventListener(t,function(){window.__log.push(t+':inner='+s.value)})});window.__ready=1;</script>"></iframe>
<div id="blank"></div>
<select id="deep" class="s"><option value="one">One</option><option value="two">Two</option><option value="three">Three</option></select>
<select id="edge"><option value="north">North</option><option value="south">South</option><option value="east">East</option>
<option value="west">West</option></select>
<select id="offleft" class="s"><option value="wide">A wide select that hangs off the left edge</option>
<option value="second">Second</option></select>
<script>
window.__log=[];
var L=document.getElementById('long');
for(var i=1;i<=60;i++){var o=document.createElement('option');o.value='o'+i;o.textContent='Option '+i;L.appendChild(o);}
document.querySelectorAll('select').forEach(function(s){['input','change'].forEach(function(t){s.addEventListener(t,function(){window.__log.push(t+':'+s.id+'='+s.value)})})});
var R=document.getElementById('req');var msg='Please choose Yes or No';R.setCustomValidity(msg);
R.addEventListener('change',function(){R.setCustomValidity(R.value?'':msg)});
window.__probe='select-page';
</script></body></html>)HTML";

struct Harness {
    QString prefix;
    int failures { 0 };

    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("ravel-shell: verify-select [%1%2] %3%4")
                                 .arg(prefix, name, ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"),
                                     detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail));
        if (ok) {
            std::cout << line.toStdString() << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << line.toStdString() << "\n" << std::flush;
        }
    }

    static bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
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

    static void pumpMs(int ms)
    {
        pumpUntil([] { return false; }, ms);
    }

    static QString evalJs(RavelWebViewItem* view, QString const& script, int timeoutMs = 3000)
    {
        if (!view)
            return {};
        auto done = std::make_shared<bool>(false);
        auto out = std::make_shared<QString>();
        view->evaluateJavaScript(script, [done, out](QString const& res) {
            *out = res;
            *done = true;
        });
        pumpUntil([&]() { return *done; }, timeoutMs);
        return *out;
    }
};

QQuickItem* findItem(QQuickItem* root, QString const& objectName)
{
    if (!root)
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* hit = findItem(child, objectName))
            return hit;
    }
    return nullptr;
}

QString fmtRect(QRectF const& r)
{
    return QStringLiteral("%1,%2 %3x%4").arg(r.x(), 0, 'f', 1).arg(r.y(), 0, 'f', 1).arg(r.width(), 0, 'f', 1).arg(r.height(), 0, 'f', 1);
}

bool near(double a, double b, double tolerance)
{
    return std::abs(a - b) <= tolerance;
}

class SelectVerify {
public:
    SelectVerify(QQuickWindow* window, QObject* root, TabManager* tabs, QObject* popup, QString prefix)
        : m_window(window)
        , m_root(root)
        , m_tabs(tabs)
        , m_popup(popup)
    {
        h.prefix = std::move(prefix);
    }

    Harness h;

    void run(QList<QQmlError> const& qmlWarnings);

private:
    QQuickWindow* m_window { nullptr };
    QObject* m_root { nullptr };
    TabManager* m_tabs { nullptr };
    QObject* m_popup { nullptr };
    RavelWebViewItem* m_view { nullptr };
    quint64 m_timestamp { 10000 };

    // ---- the page ----
    RavelWebViewItem* loadFixture(int tabId)
    {
        RavelWebViewItem* view = nullptr;
        Harness::pumpUntil([&]() {
            view = m_tabs->webViewForTab(tabId);
            return view && view->hasLivePageView();
        }, 15000);
        return loadFixtureInto(view) ? view : nullptr;
    }

    bool loadFixtureInto(RavelWebViewItem* view)
    {
        if (!view)
            return false;
        view->loadHtml(QString::fromUtf8(kSelectPage));
        return Harness::pumpUntil([&]() {
            return !view->isLoading() && view->hasFrame()
                && Harness::evalJs(view, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("select-page");
        }, 20000);
    }

    // Waits for a view's place in the window to stop moving (panes and windows animate in).
    void waitViewSettled(RavelWebViewItem* view)
    {
        QRectF last;
        int stableFor = 0;
        Harness::pumpUntil([&] {
            QRectF const now = view->mapRectToScene(QRectF(0, 0, view->width(), view->height()));
            stableFor = (now == last) ? stableFor + 1 : 0;
            last = now;
            return stableFor >= 10;
        }, 5000);
    }

    // Ravel evaluates one expression and hands back string results only, so statements go in a
    // function.
    QString js(QString const& script, RavelWebViewItem* view = nullptr) { return Harness::evalJs(view ? view : m_view, script); }
    QString run(QString const& statements, RavelWebViewItem* view = nullptr)
    {
        return js(QStringLiteral("(function(){ %1; return 'ok'; })()").arg(statements), view);
    }
    QString value(QString const& id, RavelWebViewItem* view = nullptr)
    {
        return js(QStringLiteral("document.getElementById('%1').value").arg(id), view);
    }
    QString log(RavelWebViewItem* view = nullptr) { return js(QStringLiteral("window.__log.join('|')"), view); }
    void clearLog(RavelWebViewItem* view = nullptr) { run(QStringLiteral("window.__log = []"), view); }

    // The element's border box in the page's CSS pixels (an iframe's element adds the iframe's
    // content box offset).
    QRectF cssRect(QString const& id, bool inFrame = false, RavelWebViewItem* view = nullptr)
    {
        QString const script = inFrame
            ? QStringLiteral("(function(){var f=document.getElementById('frame');var fr=f.getBoundingClientRect();"
                             "var r=f.contentDocument.getElementById('%1').getBoundingClientRect();"
                             "return JSON.stringify({x:fr.left+f.clientLeft+r.left,y:fr.top+f.clientTop+r.top,w:r.width,h:r.height});})()")
                  .arg(id)
            : QStringLiteral("(function(){var r=document.getElementById('%1').getBoundingClientRect();"
                             "return JSON.stringify({x:r.left,y:r.top,w:r.width,h:r.height});})()")
                  .arg(id);
        QJsonObject const o = QJsonDocument::fromJson(js(script, view).toUtf8()).object();
        return QRectF(o.value(QStringLiteral("x")).toDouble(), o.value(QStringLiteral("y")).toDouble(),
            o.value(QStringLiteral("w")).toDouble(), o.value(QStringLiteral("h")).toDouble());
    }

    // The element's rect in the window, where the user sees it.
    QRectF sceneRect(QString const& id, bool inFrame = false, RavelWebViewItem* view = nullptr)
    {
        RavelWebViewItem* v = view ? view : m_view;
        QRectF const css = cssRect(id, inFrame, v);
        double const zoom = v->zoomLevel();
        QRectF const local(css.x() * zoom, css.y() * zoom, css.width() * zoom, css.height() * zoom);
        return v->mapRectToScene(local);
    }

    // ---- input, the way Qt delivers it to the window ----
    void click(QPointF scenePoint)
    {
        QPointF const global = m_window->mapToGlobal(scenePoint);
        m_timestamp += 1000; // never a double click
        QMouseEvent press(QEvent::MouseButtonPress, scenePoint, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        press.setTimestamp(m_timestamp);
        QCoreApplication::sendEvent(m_window, &press);
        Harness::pumpMs(25);
        QMouseEvent release(QEvent::MouseButtonRelease, scenePoint, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        release.setTimestamp(m_timestamp + 40);
        QCoreApplication::sendEvent(m_window, &release);
        Harness::pumpMs(25);
    }

    void key(Qt::Key k, Qt::KeyboardModifiers mods = Qt::NoModifier, QString const& text = QString())
    {
        QKeyEvent press(QEvent::KeyPress, k, mods, text);
        QKeyEvent release(QEvent::KeyRelease, k, mods, text);
        QCoreApplication::sendEvent(m_window, &press);
        QCoreApplication::sendEvent(m_window, &release);
        Harness::pumpMs(40);
    }

    // ---- the popup ----
    bool popupVisible() const { return m_popup->property("visible").toBool(); }
    QRectF popupRect() const
    {
        return QRectF(m_popup->property("x").toDouble(), m_popup->property("y").toDouble(),
            m_popup->property("width").toDouble(), m_popup->property("height").toDouble());
    }
    QVariantList rows() const { return m_popup->property("rows").toList(); }
    int highlighted() const { return m_popup->property("highlightedIndex").toInt(); }
    int rowIndex(QString const& label) const
    {
        QVariantList const r = rows();
        for (int i = 0; i < r.size(); ++i) {
            if (r.at(i).toMap().value(QStringLiteral("label")).toString() == label)
                return i;
        }
        return -1;
    }

    bool waitOpen(RavelWebViewItem* view = nullptr)
    {
        RavelWebViewItem* v = view ? view : m_view;
        return Harness::pumpUntil([&]() { return v->selectDropdownOpen() && popupVisible() && m_popup->property("opened").toBool(); }, 5000);
    }

    bool waitClosed(RavelWebViewItem* view = nullptr)
    {
        RavelWebViewItem* v = view ? view : m_view;
        return Harness::pumpUntil([&]() { return !v->selectDropdownOpen() && !popupVisible(); }, 3000);
    }

    bool openByClick(QString const& id, bool inFrame = false, RavelWebViewItem* view = nullptr)
    {
        if (!inFrame) {
            run(QStringLiteral("var e=document.getElementById('%1'); var r=e.getBoundingClientRect();"
                               "if (r.top < 0 || r.bottom > window.innerHeight) e.scrollIntoView({block:'nearest'})").arg(id), view);
            Harness::pumpMs(80);
        }
        QRectF const r = sceneRect(id, inFrame, view);
        if (r.width() < 2 || r.height() < 2)
            return false;
        click(r.center());
        return waitOpen(view);
    }

    // #offleft hangs 350 CSS px off the view's left edge: click the part of it that shows. *where is
    // its rect in the window once scrolled into view, for placementProblem().
    bool openOffLeft(QRectF* where, RavelWebViewItem* view = nullptr)
    {
        RavelWebViewItem* v = view ? view : m_view;
        run(QStringLiteral("var e=document.getElementById('offleft'); var r=e.getBoundingClientRect();"
                           "if (r.top < 0 || r.bottom > window.innerHeight) e.scrollIntoView({block:'nearest'})"), v);
        Harness::pumpMs(80);
        QRectF const r = sceneRect(QStringLiteral("offleft"), false, v);
        QRectF const vr = viewRect(v);
        *where = r;
        if (r.height() < 2 || r.right() < vr.left() + 30)
            return false;
        click(QPointF(std::max(r.left(), vr.left()) + 20.0, r.center().y()));
        return waitOpen(v);
    }

    bool clickRow(int index)
    {
        QMetaObject::invokeMethod(m_popup, "setHighlight", Q_ARG(QVariant, index));
        Harness::pumpMs(60);
        auto* content = qvariant_cast<QQuickItem*>(m_popup->property("contentItem"));
        QQuickItem* row = findItem(content, QStringLiteral("selectRow_%1").arg(index));
        if (!row || !row->isVisible())
            return false;
        click(row->mapToScene(QPointF(row->width() / 2.0, row->height() / 2.0)));
        return true;
    }

    // The web view's rect in the window: the list must stay inside it.
    QRectF viewRect(RavelWebViewItem* view = nullptr) const
    {
        RavelWebViewItem* v = view ? view : m_view;
        QRectF const r = v->mapRectToScene(QRectF(0, 0, v->width(), v->height()));
        return r.intersected(QRectF(0, 0, m_window->width(), m_window->height()));
    }

    // The popup hangs from the select (below it, or above it when there's no room below), as wide
    // as it at least, inside the select's web view (so never over the sidebar, Peek's bar or the
    // other Split View pane), and its anchor is where the page draws the select.
    QString placementProblem(QRectF const& expected, RavelWebViewItem* view = nullptr)
    {
        QRectF const a = m_popup->property("anchorRect").toRectF();
        QRectF const p = popupRect();
        bool const above = m_popup->property("placedAbove").toBool();
        QRectF const vr = viewRect(view);
        QStringList problems;
        if (!near(a.x(), expected.x(), 1.5) || !near(a.y(), expected.y(), 1.5) || !near(a.width(), expected.width(), 1.5)
            || !near(a.height(), expected.height(), 1.5))
            problems << QStringLiteral("anchor %1 != select %2").arg(fmtRect(a), fmtRect(expected));
        if (p.left() < vr.left() - 0.5 || p.top() < vr.top() - 0.5 || p.right() > vr.right() + 0.5 || p.bottom() > vr.bottom() + 0.5)
            problems << QStringLiteral("popup %1 outside its view %2").arg(fmtRect(p), fmtRect(vr));
        if (above) {
            if (p.bottom() > expected.top() + 1.5 || expected.top() - p.bottom() > 6)
                problems << QStringLiteral("above: popup bottom %1, select top %2").arg(p.bottom()).arg(expected.top());
        } else if (p.top() < expected.bottom() - 1.5 || p.top() - expected.bottom() > 6) {
            problems << QStringLiteral("below: popup top %1, select bottom %2").arg(p.top()).arg(expected.bottom());
        }
        double const wantX = std::max(vr.left() + 6.0, std::min(expected.x(), vr.right() - p.width() - 6.0));
        if (!near(p.x(), wantX, 1.5))
            problems << QStringLiteral("x %1, want %2").arg(p.x()).arg(wantX);
        if (p.width() + 1.0 < std::min({ expected.width(), vr.width() - 12.0, 480.0 }))
            problems << QStringLiteral("narrower (%1) than the select (%2)").arg(p.width()).arg(expected.width());
        return problems.join(QStringLiteral("; "));
    }

    void runReviewSteps(int tab);

    void shoot(QString const& name)
    {
        QString const dir = qEnvironmentVariable("RAVEL_SELECT_SHOT_DIR");
        if (dir.isEmpty())
            return;
        QDir().mkpath(dir);
        auto* config = RavelConfig::instance();
        QString const before = config->themeMode();
        QString const scale = h.prefix.isEmpty() ? QStringLiteral("1x") : QStringLiteral("1.33x");
        for (QString const& mode : { QStringLiteral("dark"), QStringLiteral("light") }) {
            config->setThemeMode(mode);
            Harness::pumpMs(500);
            m_window->grabWindow().save(QDir(dir).filePath(QStringLiteral("%1-%2-%3.png").arg(scale, name, mode)));
        }
        config->setThemeMode(before);
        Harness::pumpMs(300);
    }
};

void SelectVerify::run(QList<QQmlError> const& qmlWarnings)
{
    m_window->requestActivate();
    Harness::pumpMs(100);

    if (!h.prefix.isEmpty()) {
        double const dpr = m_window->effectiveDevicePixelRatio();
        h.step(QStringLiteral("0.scale-is-1.33"), near(dpr, 1.33, 0.01), QStringLiteral("dpr=%1").arg(dpr));
    }

    int const tab = m_tabs->createTab(QString(), true, -1, true);
    m_view = loadFixture(tab);
    h.step(QStringLiteral("1.page-loaded"), m_view != nullptr);
    if (!m_view)
        return;
    Harness::pumpMs(300);

    // ---- 2. Clicking a select opens the list where the select is ----
    {
        QRectF const expected = sceneRect(QStringLiteral("plain"));
        bool const opened = openByClick(QStringLiteral("plain"));
        QString const problem = opened ? placementProblem(expected) : QStringLiteral("did not open");
        bool const rowsOk = rows().size() == 5 && rowIndex(QStringLiteral("Cherry")) == 2
            && m_popup->property("kind").toString() == QStringLiteral("select") && highlighted() == 0;
        h.step(QStringLiteral("2.click-opens-list-at-the-select"), opened && problem.isEmpty() && rowsOk,
            QStringLiteral("%1 rows=%2 kind=%3 highlighted=%4 popup=%5").arg(problem).arg(rows().size())
                .arg(m_popup->property("kind").toString()).arg(highlighted()).arg(fmtRect(popupRect())));
        if (opened)
            shoot(QStringLiteral("plain"));

        // ---- 3. Choosing an option with the mouse sets the value and fires input and change ----
        clearLog();
        bool const clicked = opened && clickRow(2);
        bool const closed = clicked && waitClosed();
        QString const v = value(QStringLiteral("plain"));
        QString const l = log();
        h.step(QStringLiteral("3.mouse-choice-sets-value-fires-input-and-change"),
            clicked && closed && v == QStringLiteral("cherry") && l == QStringLiteral("input:plain=cherry|change:plain=cherry"),
            QStringLiteral("clicked=%1 closed=%2 value=%3 log=%4").arg(clicked).arg(closed).arg(v, l));
    }

    // ---- 4. Escape closes it without changing anything ----
    {
        clearLog();
        bool const opened = openByClick(QStringLiteral("plain"));
        bool const highlightOnChosen = opened && highlighted() == 2;
        if (opened)
            key(Qt::Key_Down); // move the highlight, then throw it away
        if (opened)
            key(Qt::Key_Escape);
        bool const closed = opened && waitClosed();
        QString const v = value(QStringLiteral("plain"));
        QString const l = log();
        bool const focusBack = m_view->hasActiveFocus();
        h.step(QStringLiteral("4.escape-closes-without-change"),
            opened && highlightOnChosen && closed && v == QStringLiteral("cherry") && l.isEmpty() && focusBack,
            QStringLiteral("opened=%1 highlightOnChosen=%2 closed=%3 value=%4 log=%5 pageHasFocus=%6")
                .arg(opened).arg(highlightOnChosen).arg(closed).arg(v, l).arg(focusBack));

        // The window's Escape shortcut (taken first when another overlay is up) does the same.
        bool reopened = openByClick(QStringLiteral("plain"));
        bool hasAction = false;
        if (reopened) {
            QVariant ret;
            QMetaObject::invokeMethod(m_root, "hasEscapeAction", Q_RETURN_ARG(QVariant, ret));
            hasAction = ret.toBool();
            QMetaObject::invokeMethod(m_root, "handleEscapeAction");
        }
        bool const closed2 = reopened && waitClosed();
        h.step(QStringLiteral("4b.window-escape-shortcut-closes-without-change"),
            reopened && hasAction && closed2 && value(QStringLiteral("plain")) == QStringLiteral("cherry") && log().isEmpty(),
            QStringLiteral("opened=%1 hasEscapeAction=%2 closed=%3 log=%4").arg(reopened).arg(hasAction).arg(closed2).arg(log()));
    }

    // ---- 5. Keyboard in the open list: arrows, Home, type-ahead, Enter ----
    {
        clearLog();
        QStringList got;
        bool ok = true;
        auto chooseWithKeys = [&](std::function<void()> const& keys, QString const& want) {
            if (!openByClick(QStringLiteral("plain"))) {
                ok = false;
                got << QStringLiteral("no-open");
                return;
            }
            keys();
            key(Qt::Key_Return);
            bool const closed = waitClosed();
            QString const v = value(QStringLiteral("plain"));
            got << v;
            ok = ok && closed && v == want;
        };
        chooseWithKeys([&] { key(Qt::Key_Down); }, QStringLiteral("date"));
        chooseWithKeys([&] { key(Qt::Key_Home); }, QStringLiteral("apple"));
        chooseWithKeys([&] { key(Qt::Key_B, Qt::NoModifier, QStringLiteral("b")); }, QStringLiteral("banana"));
        chooseWithKeys([&] { key(Qt::Key_End); key(Qt::Key_Up); }, QStringLiteral("date"));
        h.step(QStringLiteral("5.keyboard-in-open-list"), ok, QStringLiteral("values=%1 log=%2").arg(got.join(QLatin1Char(',')), log()));
    }

    // ---- 6. A focused, closed select answers its keys; Alt+Down and Space open the list ----
    {
        clearLog();
        run(QStringLiteral("document.getElementById('plain').value='apple'; document.getElementById('plain').focus()"));
        m_view->forceActiveFocus();
        Harness::pumpMs(80);
        key(Qt::Key_Down);
        bool const down = Harness::pumpUntil([&] { return value(QStringLiteral("plain")) == QStringLiteral("banana"); }, 2000);
        key(Qt::Key_E, Qt::NoModifier, QStringLiteral("e"));
        bool const typed = Harness::pumpUntil([&] { return value(QStringLiteral("plain")) == QStringLiteral("elderberry"); }, 2000);
        key(Qt::Key_Down, Qt::AltModifier);
        bool const altOpens = waitOpen();
        if (altOpens)
            key(Qt::Key_Escape);
        bool const altClosed = altOpens && waitClosed();
        key(Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
        bool const spaceOpens = waitOpen();
        if (spaceOpens) {
            key(Qt::Key_Up);
            key(Qt::Key_Return);
        }
        bool const spaceChose = spaceOpens && waitClosed() && value(QStringLiteral("plain")) == QStringLiteral("date");
        h.step(QStringLiteral("6.keyboard-on-closed-select"), down && typed && altOpens && altClosed && spaceOpens && spaceChose,
            QStringLiteral("down=%1 typeAhead=%2 altDownOpens=%3 escClosed=%4 spaceOpens=%5 upEnter=%6 value=%7 log=%8")
                .arg(down).arg(typed).arg(altOpens).arg(altClosed).arg(spaceOpens).arg(spaceChose)
                .arg(value(QStringLiteral("plain")), log()));
    }

    // ---- 7. An outside click closes it without a change, and the page's other selects still open ----
    {
        clearLog();
        bool const opened = openByClick(QStringLiteral("req"));
        if (opened)
            click(sceneRect(QStringLiteral("blank")).center());
        bool const closed = opened && waitClosed();
        Harness::pumpMs(300);
        bool const stayedClosed = closed && !m_view->selectDropdownOpen();
        bool const otherOpens = openByClick(QStringLiteral("styled"));
        if (otherOpens)
            key(Qt::Key_Escape);
        waitClosed();
        h.step(QStringLiteral("7.outside-click-closes-and-other-selects-still-open"),
            opened && closed && stayedClosed && otherOpens && value(QStringLiteral("req")).isEmpty() && log().isEmpty(),
            QStringLiteral("opened=%1 closed=%2 stayedClosed=%3 nextSelectOpens=%4 req=%5 log=%6")
                .arg(opened).arg(closed).arg(stayedClosed).arg(otherOpens).arg(value(QStringLiteral("req")), log()));
    }

    // ---- 7b. Erik's order: click the select, close its list, then use the arrow keys on it. ----
    // Before the fix the engine kept the clicked select "open" forever (nothing answered its list
    // request), and an open select ignores Down, Alt+Down and type-ahead.
    {
        clearLog();
        bool const opened = openByClick(QStringLiteral("req"));
        if (opened)
            click(sceneRect(QStringLiteral("blank")).center());
        bool const closed = opened && waitClosed();
        run(QStringLiteral("document.getElementById('req').focus()"));
        m_view->forceActiveFocus();
        Harness::pumpMs(80);
        key(Qt::Key_Down);
        bool const downWorks = Harness::pumpUntil([&] { return value(QStringLiteral("req")) == QStringLiteral("yes"); }, 2000);
        key(Qt::Key_N, Qt::NoModifier, QStringLiteral("n"));
        bool const typeWorks = Harness::pumpUntil([&] { return value(QStringLiteral("req")) == QStringLiteral("no"); }, 2000);
        key(Qt::Key_Up, Qt::AltModifier);
        bool const altOpens = waitOpen();
        if (altOpens)
            key(Qt::Key_Escape);
        waitClosed();
        h.step(QStringLiteral("7b.arrow-keys-after-click-and-close"), opened && closed && downWorks && typeWorks && altOpens,
            QStringLiteral("opened=%1 closed=%2 down=%3 typeAhead=%4 altUpOpens=%5 value=%6 log=%7")
                .arg(opened).arg(closed).arg(downWorks).arg(typeWorks).arg(altOpens).arg(value(QStringLiteral("req")), log()));
        // Back to the untouched form for check 9.
        run(QStringLiteral("var r=document.getElementById('req'); r.value=''; r.setCustomValidity('Please choose Yes or No'); r.blur()"));
        clearLog();
    }

    // ---- 8. Clicking the open select again closes it, and it stays closed ----
    {
        bool const opened = openByClick(QStringLiteral("plain"));
        if (opened)
            click(sceneRect(QStringLiteral("plain")).center());
        bool const closed = opened && waitClosed();
        Harness::pumpMs(500);
        bool const stayed = closed && !m_view->selectDropdownOpen() && !popupVisible();
        h.step(QStringLiteral("8.second-click-on-select-closes-it"), opened && closed && stayed,
            QStringLiteral("opened=%1 closed=%2 stayedClosed=%3").arg(opened).arg(closed).arg(stayed));
    }

    // ---- 9. A required select in a form with a custom validity message ----
    {
        clearLog();
        QString const before = js(QStringLiteral("document.getElementById('form').checkValidity()+'|'+document.getElementById('req').validationMessage"));
        bool const opened = openByClick(QStringLiteral("req"));
        bool const placeholderFirst = opened && rows().value(0).toMap().value(QStringLiteral("label")).toString().contains(QStringLiteral("Choose One"))
            && highlighted() == 0;
        if (opened) {
            key(Qt::Key_Down);
            key(Qt::Key_Return);
        }
        bool const closed = opened && waitClosed();
        QString const after = js(QStringLiteral("document.getElementById('form').checkValidity()+'|'+document.getElementById('req').value"));
        h.step(QStringLiteral("9.required-select-in-form"),
            before == QStringLiteral("false|Please choose Yes or No") && placeholderFirst && closed
                && after == QStringLiteral("true|yes") && log() == QStringLiteral("input:req=yes|change:req=yes"),
            QStringLiteral("before=%1 placeholderFirst=%2 closed=%3 after=%4 log=%5").arg(before).arg(placeholderFirst).arg(closed).arg(after, log()));
    }

    // ---- 10. A styled select (appearance: none, background arrow), like a benefits form's ----
    {
        clearLog();
        QRectF const expected = sceneRect(QStringLiteral("styled"));
        bool const opened = openByClick(QStringLiteral("styled"));
        QString const problem = opened ? placementProblem(expected) : QStringLiteral("did not open");
        if (opened) {
            shoot(QStringLiteral("styled"));
            // "e" twice: the first option starting with e, then the next one.
            key(Qt::Key_E, Qt::NoModifier, QStringLiteral("e"));
            key(Qt::Key_E, Qt::NoModifier, QStringLiteral("e"));
            key(Qt::Key_Return);
        }
        bool const closed = opened && waitClosed();
        h.step(QStringLiteral("10.styled-select-opens-and-chooses"),
            opened && problem.isEmpty() && closed && value(QStringLiteral("styled")) == QStringLiteral("spouse")
                && log() == QStringLiteral("input:styled=spouse|change:styled=spouse"),
            QStringLiteral("%1 closed=%2 value=%3 log=%4").arg(problem).arg(closed).arg(value(QStringLiteral("styled")), log()));
    }

    // ---- 11. Option groups: headings, indented options, a disabled option is skipped ----
    {
        clearLog();
        bool const opened = openByClick(QStringLiteral("groups"));
        int groupsSeen = 0;
        int groupedOptions = 0;
        bool disabledSeen = false;
        for (QVariant const& r : rows()) {
            QVariantMap const m = r.toMap();
            if (m.value(QStringLiteral("type")).toString() == QStringLiteral("group"))
                ++groupsSeen;
            if (m.value(QStringLiteral("type")).toString() == QStringLiteral("option") && m.value(QStringLiteral("grouped")).toBool())
                ++groupedOptions;
            if (m.value(QStringLiteral("disabled")).toBool())
                disabledSeen = true;
        }
        if (opened) {
            shoot(QStringLiteral("groups"));
            key(Qt::Key_Down); // Apple -> (Pear is disabled) -> Plum
            key(Qt::Key_Return);
        }
        bool const closed = opened && waitClosed();
        h.step(QStringLiteral("11.option-groups"),
            opened && groupsSeen == 2 && groupedOptions == 5 && disabledSeen && closed && value(QStringLiteral("groups")) == QStringLiteral("plum"),
            QStringLiteral("groups=%1 groupedOptions=%2 disabledSeen=%3 closed=%4 value=%5")
                .arg(groupsSeen).arg(groupedOptions).arg(disabledSeen).arg(closed).arg(value(QStringLiteral("groups"))));
    }

    // ---- 12. A long list scrolls, and the keyboard reaches its end ----
    {
        bool const opened = openByClick(QStringLiteral("long"));
        auto* list = findItem(qvariant_cast<QQuickItem*>(m_popup->property("contentItem")), QStringLiteral("selectPopupList"));
        bool const scrollable = opened && list && list->property("contentHeight").toDouble() > list->height() + 1.0;
        if (opened)
            shoot(QStringLiteral("long-list"));
        if (opened)
            key(Qt::Key_End);
        Harness::pumpMs(100);
        bool const scrolled = list && list->property("contentY").toDouble() > 10.0 && highlighted() == 59;
        if (opened)
            key(Qt::Key_Return);
        bool const closed = opened && waitClosed();
        h.step(QStringLiteral("12.long-list-scrolls"),
            opened && scrollable && scrolled && closed && value(QStringLiteral("long")) == QStringLiteral("o60"),
            QStringLiteral("opened=%1 scrollable=%2 scrolledToEnd=%3 closed=%4 value=%5 popup=%6")
                .arg(opened).arg(scrollable).arg(scrolled).arg(closed).arg(value(QStringLiteral("long")), fmtRect(popupRect())));
    }

    // ---- 13. A select at the bottom-right edge opens above it, inside the window ----
    {
        QRectF const expected = sceneRect(QStringLiteral("edge"));
        bool const opened = openByClick(QStringLiteral("edge"));
        QString const problem = opened ? placementProblem(expected) : QStringLiteral("did not open");
        bool const above = m_popup->property("placedAbove").toBool();
        if (opened)
            shoot(QStringLiteral("edge"));
        if (opened)
            key(Qt::Key_Escape);
        bool const closed = opened && waitClosed();
        h.step(QStringLiteral("13.edge-select-opens-above-inside-window"), opened && problem.isEmpty() && above && closed,
            QStringLiteral("%1 above=%2 closed=%3 popup=%4 select=%5").arg(problem).arg(above).arg(closed).arg(fmtRect(popupRect()), fmtRect(expected)));
    }

    // ---- 14. A select in an iframe ----
    {
        run(QStringLiteral("document.getElementById('frame').contentWindow.__log = []"));
        QRectF const expected = sceneRect(QStringLiteral("inner"), true);
        bool const opened = openByClick(QStringLiteral("inner"), true);
        QString const problem = opened ? placementProblem(expected) : QStringLiteral("did not open");
        int const blue = rowIndex(QStringLiteral("Blue"));
        bool const clicked = opened && blue >= 0 && clickRow(blue);
        bool const closed = clicked && waitClosed();
        QString const v = js(QStringLiteral("document.getElementById('frame').contentDocument.getElementById('inner').value"));
        QString const l = js(QStringLiteral("document.getElementById('frame').contentWindow.__log.join('|')"));
        h.step(QStringLiteral("14.select-in-iframe"),
            opened && problem.isEmpty() && closed && v == QStringLiteral("blue") && l == QStringLiteral("input:inner=blue|change:inner=blue"),
            QStringLiteral("%1 closed=%2 value=%3 log=%4").arg(problem).arg(closed).arg(v, l));
    }

    // ---- 15. A select on a scrolled, zoomed page ----
    {
        clearLog();
        m_view->setZoomLevel(1.25);
        Harness::pumpUntil([&] { return near(m_view->zoomLevel(), 1.25, 0.001); }, 2000);
        Harness::pumpMs(600);
        QString const scrollY = js(QStringLiteral("(function(){ document.getElementById('deep').scrollIntoView({block:'center'}); return String(Math.round(window.scrollY)); })()"));
        Harness::pumpMs(400);
        QRectF const expected = sceneRect(QStringLiteral("deep"));
        bool const opened = openByClick(QStringLiteral("deep"));
        QString const problem = opened ? placementProblem(expected) : QStringLiteral("did not open");
        if (opened)
            shoot(QStringLiteral("zoomed"));
        if (opened) {
            key(Qt::Key_End);
            key(Qt::Key_Return);
        }
        bool const closed = opened && waitClosed();
        h.step(QStringLiteral("15.scrolled-and-zoomed-page"),
            scrollY.toInt() > 500 && opened && problem.isEmpty() && closed && value(QStringLiteral("deep")) == QStringLiteral("three"),
            QStringLiteral("scrollY=%1 %2 closed=%3 value=%4 select=%5").arg(scrollY, problem).arg(closed).arg(value(QStringLiteral("deep")), fmtRect(expected)));
        m_view->setZoomLevel(1.0);
        run(QStringLiteral("window.scrollTo(0,0)"));
        Harness::pumpMs(500);
    }

    // ---- 16. An <input list>'s suggestions: the page keeps the keyboard, a click fills it ----
    {
        run(QStringLiteral("var d=document.getElementById('dl'); d.value=''; d.focus()"));
        m_view->forceActiveFocus();
        Harness::pumpMs(80);
        key(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        bool const opened = Harness::pumpUntil([&] {
            return m_view->selectDropdownOpen() && popupVisible() && m_popup->property("kind").toString() == QStringLiteral("datalist");
        }, 4000);
        bool const pageKeepsFocus = opened && m_view->hasActiveFocus();
        QString firstValue;
        if (opened && !rows().isEmpty())
            firstValue = rows().first().toMap().value(QStringLiteral("value")).toString();
        if (opened)
            shoot(QStringLiteral("datalist"));
        bool const clicked = opened && clickRow(0);
        bool const closed = clicked && waitClosed();
        QString const v = value(QStringLiteral("dl"));
        h.step(QStringLiteral("16.input-list-suggestions"),
            opened && pageKeepsFocus && !firstValue.isEmpty() && closed && v == firstValue,
            QStringLiteral("opened=%1 pageKeepsFocus=%2 rows=%3 closed=%4 value=%5 want=%6")
                .arg(opened).arg(pageKeepsFocus).arg(rows().size()).arg(closed).arg(v, firstValue));
        run(QStringLiteral("document.getElementById('dl').blur()"));
    }

    // ---- 17. Switching tabs answers the open list, and the page's selects work when back ----
    {
        bool const opened = openByClick(QStringLiteral("plain"));
        QString const before = value(QStringLiteral("plain"));
        int const other = m_tabs->createTab(QString(), true, -1, true);
        bool const answered = opened && Harness::pumpUntil([&] { return !m_view->selectDropdownOpen() && !popupVisible(); }, 3000);
        m_tabs->activateTab(tab);
        Harness::pumpUntil([&] { return m_view->isVisible(); }, 3000);
        Harness::pumpMs(400);
        bool const reopens = openByClick(QStringLiteral("plain"));
        if (reopens)
            key(Qt::Key_Escape);
        waitClosed();
        m_tabs->closeTab(other);
        h.step(QStringLiteral("17.tab-switch-answers-and-selects-still-open"),
            opened && answered && reopens && value(QStringLiteral("plain")) == before,
            QStringLiteral("opened=%1 answeredOnHide=%2 reopensAfterReturn=%3").arg(opened).arg(answered).arg(reopens));
    }

    // ---- 18. Split View: the other pane's select opens at its own place ----
    {
        int const splitTab = m_tabs->createSplitWithNewTab(tab, QStringLiteral("about:blank"), true);
        RavelWebViewItem* paneView = splitTab >= 0 ? loadFixture(splitTab) : nullptr;
        bool opened = false;
        QString problem = QStringLiteral("no split pane");
        if (paneView) {
            // The panes animate to their split widths; the list closes if its view resizes.
            waitViewSettled(paneView);
            QRectF const expected = sceneRect(QStringLiteral("plain"), false, paneView);
            opened = openByClick(QStringLiteral("plain"), false, paneView);
            problem = opened ? placementProblem(expected, paneView) : QStringLiteral("did not open");
            if (opened)
                shoot(QStringLiteral("split-view"));
            if (opened) {
                key(Qt::Key_Down);
                key(Qt::Key_Return);
            }
        }
        bool const closed = opened && waitClosed(paneView);
        QString const v = paneView ? value(QStringLiteral("plain"), paneView) : QString();
        // A select hanging off the pane's left edge: its list stays inside the pane.
        bool offOpened = false;
        QString offProblem = QStringLiteral("no split pane");
        if (paneView) {
            QRectF expected;
            offOpened = openOffLeft(&expected, paneView);
            offProblem = offOpened ? placementProblem(expected, paneView) : QStringLiteral("did not open");
            if (offOpened)
                key(Qt::Key_Escape);
            waitClosed(paneView);
        }
        h.step(QStringLiteral("18.split-view-pane"),
            opened && problem.isEmpty() && closed && v == QStringLiteral("banana") && offOpened && offProblem.isEmpty(),
            QStringLiteral("splitTab=%1 %2 closed=%3 value=%4 offLeft: %5 pane=%6").arg(splitTab).arg(problem).arg(closed).arg(v, offProblem,
                paneView ? fmtRect(viewRect(paneView)) : QString()));
        if (splitTab >= 0) {
            m_tabs->unsplitTab(splitTab);
            m_tabs->closeTab(splitTab);
        }
        m_tabs->activateTab(tab);
        Harness::pumpMs(300);
    }

    runReviewSteps(tab);

    h.step(QStringLiteral("19.no-qml-warnings"), qmlWarnings.isEmpty(), QStringLiteral("%1 warning(s)").arg(qmlWarnings.size()));
    for (auto const& w : qmlWarnings)
        std::cerr << "  QML warning: " << w.toString().toStdString() << "\n";
}

// The review's cases (RAV-64): select to select, the list kept inside its view, huge lists, a
// select changed or removed while open, Peek, closing the tab and leaving the page while open.
void SelectVerify::runReviewSteps(int tab)
{
    m_tabs->activateTab(tab);
    Harness::pumpUntil([&] { return m_view->isVisible(); }, 3000);
    run(QStringLiteral("window.scrollTo(0,0)"));
    Harness::pumpMs(300);
    auto popupInt = [&](char const* name) { return m_popup->property(name).toInt(); };

    // ---- 21. A click straight from one open select onto another opens the second ----
    // Ladybird opens a select on mousedown, so the second request arrives while the first list is
    // still fading out.
    {
        clearLog();
        int const exitsBefore = popupInt("openedDuringExit");
        bool const opened = openByClick(QStringLiteral("plain"));
        QString const before = value(QStringLiteral("plain"));
        if (opened)
            click(sceneRect(QStringLiteral("styled")).center());
        bool const second = opened && Harness::pumpUntil([&] {
            return m_view->selectDropdownOpen() && popupVisible() && m_popup->property("opened").toBool()
                && rowIndex(QStringLiteral("Employee only")) >= 0;
        }, 5000);
        Harness::pumpMs(400);
        bool const stays = second && m_view->selectDropdownOpen() && popupVisible();
        QString const v = value(QStringLiteral("plain"));
        QString const l = log();
        if (stays)
            key(Qt::Key_Escape);
        bool const closed = waitClosed();
        h.step(QStringLiteral("21.click-from-one-select-onto-another"),
            opened && second && stays && closed && v == before && l.isEmpty(),
            QStringLiteral("opened=%1 secondOpens=%2 staysOpen=%3 closed=%4 plain=%5 log=%6 duringFade=%7")
                .arg(opened).arg(second).arg(stays).arg(closed).arg(v, l).arg(popupInt("openedDuringExit") - exitsBefore));
    }

    // ---- 21b. The same with a click on a select while the last list is still fading out ----
    {
        clearLog();
        auto* config = RavelConfig::instance();
        QString const motionBefore = config->motionMode();
        if (config->effectiveMotionMode() != QStringLiteral("full")) {
            config->setMotionMode(QStringLiteral("full"));
            Harness::pumpMs(100);
        }
        m_popup->setProperty("exitDurationOverride", 1500);
        int const exitsBefore = popupInt("openedDuringExit");
        QString const before = value(QStringLiteral("plain"));
        bool const opened = openByClick(QStringLiteral("plain"));
        if (opened)
            click(sceneRect(QStringLiteral("blank")).center());
        Harness::pumpMs(60);
        bool const fading = opened && popupVisible() && !m_popup->property("opened").toBool() && !m_view->selectDropdownOpen();
        if (fading)
            click(sceneRect(QStringLiteral("styled")).center());
        bool const second = fading && Harness::pumpUntil([&] {
            return m_view->selectDropdownOpen() && popupVisible() && m_popup->property("opened").toBool()
                && rowIndex(QStringLiteral("Employee only")) >= 0;
        }, 5000);
        int const duringFade = popupInt("openedDuringExit") - exitsBefore;
        m_popup->setProperty("exitDurationOverride", -1);
        Harness::pumpMs(1600); // past where the old fade would have ended
        bool const stays = second && m_view->selectDropdownOpen() && popupVisible();
        QString const l = log();
        if (stays)
            key(Qt::Key_Escape);
        bool const closed = waitClosed();
        if (config->motionMode() != motionBefore)
            config->setMotionMode(motionBefore);
        h.step(QStringLiteral("21b.click-on-a-select-while-the-last-list-fades"),
            fading && second && duringFade == 1 && stays && closed && l.isEmpty() && value(QStringLiteral("plain")) == before,
            QStringLiteral("fading=%1 secondOpens=%2 duringFade=%3 staysOpen=%4 closed=%5 log=%6 plain=%7")
                .arg(fading).arg(second).arg(duringFade).arg(stays).arg(closed).arg(l, value(QStringLiteral("plain"))));
    }

    // ---- 22. A select hanging off the view's left edge: its list stays over the page ----
    {
        QRectF expected;
        bool const opened = openOffLeft(&expected);
        QString const problem = opened ? placementProblem(expected) : QStringLiteral("did not open");
        if (opened)
            shoot(QStringLiteral("off-left"));
        if (opened)
            key(Qt::Key_Escape);
        bool const closed = opened && waitClosed();
        h.step(QStringLiteral("22.list-stays-inside-its-view"), opened && problem.isEmpty() && closed,
            QStringLiteral("%1 closed=%2 popup=%3 view=%4 select=%5").arg(problem).arg(closed).arg(fmtRect(popupRect()), fmtRect(viewRect()), fmtRect(expected)));
    }

    // ---- 23. 10,000 options and a 1 MB label: capped text, quick to open and to refresh ----
    {
        clearLog();
        run(QStringLiteral(
            "var s=document.createElement('select'); s.id='huge'; s.className='s';"
            "s.style.cssText='left:640px;top:420px;width:200px';"
            "for (var i=0;i<10000;i++){ var o=document.createElement('option'); o.value='h'+i;"
            " o.textContent = i==3 ? 'W'.repeat(1048576) : (i==2 ? 'Two\\u2028lines' : 'Huge '+i); s.appendChild(o); }"
            "['input','change'].forEach(function(t){ s.addEventListener(t,function(){ window.__log.push(t+':huge='+s.value) }) });"
            "document.body.appendChild(s)"));
        Harness::pumpMs(300);
        QElapsedTimer clickToOpen;
        clickToOpen.start();
        bool const opened = openByClick(QStringLiteral("huge"));
        qint64 const openedAfter = clickToOpen.elapsed();
        int const openMs = popupInt("lastOpenMs");
        int const count = popupInt("rowCount");
        QVariantList const r = opened ? rows() : QVariantList();
        QString const twoLines = r.value(2).toMap().value(QStringLiteral("label")).toString();
        QString const wide = r.value(3).toMap().value(QStringLiteral("label")).toString();
        bool const capped = wide.size() == 512 && wide.endsWith(QChar(0x2026)) && wide.startsWith(QStringLiteral("WWWW"));
        double const width = popupRect().width();

        // ---- 24. The page adds an option while the list is open: rows refresh, highlight stays ----
        QString const requestBefore = m_view->selectDropdownRequestId();
        if (opened) {
            key(Qt::Key_Down);
            key(Qt::Key_Down);
        }
        int const highlightBefore = highlighted();
        // The group straddles the cap: its heading and first option fit.
        run(QStringLiteral("var s=document.getElementById('huge'); var g=document.createElement('optgroup');"
                           "g.label='More'; g.append(new Option('Extra','extra'),new Option('Beyond','beyond'));"
                           "s.insertBefore(g,s.options[1998])"));
        bool const refreshed = opened && Harness::pumpUntil([&] {
            auto const updated = rows();
            return popupInt("rowCount") == 2000
                && updated.value(1998).toMap().value(QStringLiteral("type")).toString() == QStringLiteral("group")
                && updated.value(1999).toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Extra");
        }, 5000);
        int const refreshMs = popupInt("lastOpenMs");
        bool const sameRequest = m_view->selectDropdownRequestId() == requestBefore && popupVisible();
        int const highlightAfter = highlighted();
        if (opened) {
            key(Qt::Key_End);
            key(Qt::Key_Return);
        }
        bool const closed = opened && waitClosed();
        QString const v = value(QStringLiteral("huge"));
        h.step(QStringLiteral("23.huge-list-and-long-labels-capped"),
            opened && count == 2000 && r.value(1999).toMap().value(QStringLiteral("value")).toString() == QStringLiteral("h1999")
                && twoLines == QStringLiteral("Two lines") && capped && width <= 480.5 && closed && v == QStringLiteral("extra"),
            QStringLiteral("opened=%1 rows=%2 row2=%3 row3Length=%4 capped=%5 width=%6 closed=%7 value=%8 clickToOpenMs=%9")
                .arg(opened).arg(count).arg(twoLines).arg(wide.size()).arg(capped).arg(width).arg(closed).arg(v).arg(openedAfter));
        h.step(QStringLiteral("23b.huge-list-opens-within-150ms"), opened && openMs <= 150,
            QStringLiteral("shellOpenMs=%1 clickToOpenMs=%2").arg(openMs).arg(openedAfter));
        h.step(QStringLiteral("24.options-change-while-open-keep-the-highlight"),
            refreshed && sameRequest && highlightBefore == 2 && highlightAfter == 2,
            QStringLiteral("refreshed=%1 sameRequest=%2 highlight %3 -> %4").arg(refreshed).arg(sameRequest).arg(highlightBefore).arg(highlightAfter));
        h.step(QStringLiteral("24b.huge-list-refresh-within-150ms"), refreshed && refreshMs <= 150,
            QStringLiteral("shellRefreshMs=%1").arg(refreshMs));
        run(QStringLiteral("document.getElementById('huge').remove()"));
        Harness::pumpMs(200);
    }

    // ---- 25. The page removes the select while its list is open ----
    {
        run(QStringLiteral("var s=document.createElement('select'); s.id='temp'; s.className='s'; s.style.cssText='left:640px;top:470px;width:160px';"
                           "s.innerHTML='<option>One</option><option>Two</option>'; document.body.appendChild(s)"));
        Harness::pumpMs(200);
        bool const opened = openByClick(QStringLiteral("temp"));
        if (opened)
            run(QStringLiteral("document.getElementById('temp').remove()"));
        bool const closed = opened && waitClosed();
        bool const next = openByClick(QStringLiteral("plain"));
        if (next)
            key(Qt::Key_Escape);
        waitClosed();
        h.step(QStringLiteral("25.select-removed-while-open"), opened && closed && next,
            QStringLiteral("opened=%1 closed=%2 nextSelectOpens=%3").arg(opened).arg(closed).arg(next));
    }

    // ---- 26. Peek: the list opens at the select, stays inside Peek's page, keyboard works ----
    {
        auto* peekWin = m_root->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
        auto* peekPopup = m_root->findChild<QObject*>(QStringLiteral("peekSelectPopup"));
        RavelWebViewItem* peekView = nullptr;
        if (peekWin && peekPopup) {
            QMetaObject::invokeMethod(peekWin, "openPeek", Q_ARG(QVariant, QVariant(QStringLiteral("about:blank"))), Q_ARG(QVariant, QVariant(false)));
            Harness::pumpUntil([&] {
                peekView = peekWin->findChild<RavelWebViewItem*>(QStringLiteral("peekWebView"));
                return peekWin->isVisible() && peekView && peekView->hasLivePageView();
            }, 15000);
        }
        bool const loaded = peekView && loadFixtureInto(peekView);
        bool opened = false, chose = false, offOpened = false, vimBlocked = false;
        QString problem = QStringLiteral("no Peek window"), offProblem;
        QString v;
        if (loaded) {
            auto* const window = m_window;
            auto* const popup = m_popup;
            auto* const view = m_view;
            m_window = peekWin;
            m_popup = peekPopup;
            m_view = peekView;
            m_window->requestActivate();
            waitViewSettled(peekView);
            Harness::pumpMs(200);
            QRectF const expected = sceneRect(QStringLiteral("plain"));
            opened = openByClick(QStringLiteral("plain"));
            problem = opened ? placementProblem(expected) : QStringLiteral("did not open");
            vimBlocked = opened && peekView->vimInputBlocked();
            if (opened) {
                shoot(QStringLiteral("peek"));
                key(Qt::Key_Down);
                key(Qt::Key_Return);
            }
            chose = opened && waitClosed();
            v = value(QStringLiteral("plain"));
            QRectF offExpected;
            offOpened = openOffLeft(&offExpected);
            offProblem = offOpened ? placementProblem(offExpected) : QStringLiteral("did not open");
            if (offOpened)
                key(Qt::Key_Escape);
            waitClosed();
            m_window = window;
            m_popup = popup;
            m_view = view;
        }
        if (peekWin) {
            QMetaObject::invokeMethod(m_root, "dismissPeekWindow");
            Harness::pumpUntil([&] { return !peekWin->isVisible(); }, 3000);
        }
        m_window->requestActivate();
        Harness::pumpMs(300);
        h.step(QStringLiteral("26.peek-window"),
            loaded && opened && problem.isEmpty() && vimBlocked && chose && v == QStringLiteral("banana") && offOpened && offProblem.isEmpty(),
            QStringLiteral("loaded=%1 %2 vimBlocked=%3 chose=%4 value=%5 offLeft: %6").arg(loaded).arg(problem).arg(vimBlocked).arg(chose).arg(v, offProblem));
    }

    // ---- 27. Closing a tab whose list is open ----
    {
        int const other = m_tabs->createTab(QString(), true, -1, true);
        RavelWebViewItem* otherView = loadFixture(other);
        bool const opened = otherView && openByClick(QStringLiteral("plain"), false, otherView);
        if (otherView)
            m_tabs->closeTab(other);
        bool const closed = opened && Harness::pumpUntil([&] { return !popupVisible(); }, 3000);
        m_tabs->activateTab(tab);
        Harness::pumpUntil([&] { return m_view->isVisible(); }, 3000);
        Harness::pumpMs(400);
        bool const next = openByClick(QStringLiteral("plain"));
        if (next)
            key(Qt::Key_Escape);
        waitClosed();
        h.step(QStringLiteral("27.tab-closed-while-open"), opened && closed && next,
            QStringLiteral("opened=%1 listClosed=%2 selectsStillOpen=%3").arg(opened).arg(closed).arg(next));
    }

    // ---- 28. Leaving the page while its list is open closes it ----
    {
        bool const opened = openByClick(QStringLiteral("plain"));
        if (opened)
            m_view->loadHtml(QStringLiteral("<!DOCTYPE html><title>Next page</title><p>next</p>"));
        bool const closed = opened && waitClosed();
        bool const arrived = Harness::pumpUntil([&] {
            return !m_view->isLoading() && Harness::evalJs(m_view, QStringLiteral("document.title"), 800) == QStringLiteral("Next page");
        }, 10000);
        h.step(QStringLiteral("28.leaving-the-page-closes-the-list"), opened && closed && arrived && !popupVisible(),
            QStringLiteral("opened=%1 closed=%2 newPage=%3").arg(opened).arg(closed).arg(arrived));
    }
}

// Runs this gate again in a child shell at QT_SCALE_FACTOR=1.33, passing its lines on. Answers the
// number of its failed checks.
int runScaledChild(Harness& h)
{
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("QT_SCALE_FACTOR"), QStringLiteral("1.33"));
    env.insert(QStringLiteral("QT_SCALE_FACTOR_ROUNDING_POLICY"), QStringLiteral("PassThrough"));
    env.insert(QStringLiteral("RAVEL_VERIFY_SELECT_CHILD"), QStringLiteral("1"));
    child.setProcessEnvironment(env);
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--verify-select") });
    if (!child.waitForStarted(10000)) {
        h.step(QStringLiteral("20.scale-1.33-run"), false, QStringLiteral("could not start the child shell"));
        return 0;
    }
    // The verdict is the child's summary line, not its exit status: the shell's engine reaps its
    // own child processes, so QProcess can't always see how one ended (as --verify-resume found).
    QByteArray output;
    QElapsedTimer waited;
    waited.start();
    auto summarized = [&] {
        return output.contains("ravel-shell: verify-select OK") || output.contains("ravel-shell: verify-select FAILED (");
    };
    while (!summarized() && child.state() != QProcess::NotRunning && waited.elapsed() < 360000) {
        child.waitForReadyRead(500);
        output += child.readAll();
    }
    output += child.readAll();
    bool const finished = summarized();
    if (!child.waitForFinished(15000))
        child.kill();
    output += child.readAll();
    QString const out = QString::fromUtf8(output);
    int failed = 0;
    bool sawCheck = false;
    for (QString const& line : out.split(QLatin1Char('\n'))) {
        if (line.isEmpty())
            continue;
        if (!line.startsWith(QStringLiteral("ravel-shell: verify-select [")))
            continue; // the child's own summary and engine chatter stay out of the table
        sawCheck = true;
        if (line.contains(QStringLiteral("] FAIL"))) {
            ++failed;
            std::cerr << line.toStdString() << "\n";
        } else {
            std::cout << line.toStdString() << "\n";
        }
    }
    std::cout << std::flush;
    bool const childOk = finished && out.contains(QStringLiteral("ravel-shell: verify-select OK"));
    h.step(QStringLiteral("20.scale-1.33-run"), sawCheck && (childOk || failed > 0),
        QStringLiteral("summary=%1 ok=%2 failedChecks=%3").arg(finished).arg(childOk).arg(failed));
    if (!childOk && failed == 0 && sawCheck)
        std::cerr << out.right(4000).toStdString() << "\n";
    return failed;
}

}

void runSelectDropdownVerify(QQmlApplicationEngine& engine, QList<QQmlError> const& qmlWarnings)
{
    bool const isChild = qEnvironmentVariableIsSet("RAVEL_VERIFY_SELECT_CHILD");
    auto* root = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(root);
    auto* tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* popup = root ? root->findChild<QObject*>(QStringLiteral("selectPopup")) : nullptr;
    SelectVerify verify(window, root, tabs, popup, isChild ? QStringLiteral("1.33x ") : QString());
    if (!window || !tabs || !popup) {
        verify.h.step(QStringLiteral("bootstrap"), false, QStringLiteral("no window, tab manager or selectPopup"));
        QCoreApplication::exit(1);
        return;
    }

    verify.run(qmlWarnings);
    // The child's failed checks are its FAIL lines passed on here; a child that failed without
    // naming a check fails this gate's own "20.scale-1.33-run" step.
    int const childFailures = isChild ? 0 : runScaledChild(verify.h);
    int const total = verify.h.failures + childFailures;
    if (total > 0) {
        std::cerr << "ravel-shell: verify-select FAILED (" << total << " check(s) failed)\n" << std::flush;
        QCoreApplication::exit(1);
        return;
    }
    std::cout << "ravel-shell: verify-select OK (opens at the select at scale "
              << (isChild ? "1.33" : "1.0 and 1.33")
              << ", mouse and keyboard choice fire input and change, Escape and outside click change nothing, "
                 "groups, long list, edges, iframe, zoom, input list, tab switch, Split View, select to select, "
                 "inside its view, 10,000 options, Peek)\n"
              << std::flush;
    QCoreApplication::exit(0);
}

}
