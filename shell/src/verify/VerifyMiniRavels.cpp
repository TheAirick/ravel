// RAV-305: --verify-mini-ravels. Every link from another app gets its own Mini Ravel, and one list
// shows the open ones.
//
// With RAVEL_TEST_DESKTOP=sway|niri (scripts/mini-ravel-desktop-check.sh) it runs only the part that
// needs a real desktop with workspaces: a window put on another workspace comes to the person with its
// page still alive.
#include "verify/VerifyGates.h"

#include "automation/AgentBridgeService.h"
#include "config/RavelConfig.h"
#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/TabLifecycleManager.h"
#include "palette/PaletteProvider.h"
#include "verify/MiniRavelFixture.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QDir>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <QTimer>

#include <array>
#include <utility>
#include <vector>

namespace Ravel {

using namespace MiniRavelFixture;

namespace {

// The private, invisible desktop of scripts/mini-ravel-desktop-check.sh, through its own control program.
struct Desktop {
    QString kind { qEnvironmentVariable("RAVEL_TEST_DESKTOP") };
    QString msg { qEnvironmentVariable("RAVEL_TEST_DESKTOP_MSG") };

    struct Win {
        bool found { false };
        QString workspace;
        bool floating { false };
        bool focused { false };
        QString toString() const
        {
            return found ? QStringLiteral("workspace %1%2%3").arg(workspace, floating ? QStringLiteral(" floating") : QStringLiteral(" tiled"),
                               focused ? QStringLiteral(" focused") : QString())
                         : QStringLiteral("not on the desktop");
        }
    };

    QByteArray run(QStringList const& args) const
    {
        QProcess p;
        p.start(msg, args);
        Gate::waitUntil([&]() { return p.state() == QProcess::NotRunning; }, 4000);
        return p.readAllStandardOutput();
    }

    void goTo(QString const& workspace) const
    {
        if (kind == QStringLiteral("sway"))
            run({ QStringLiteral("workspace"), workspace });
        else
            run({ QStringLiteral("msg"), QStringLiteral("action"), QStringLiteral("focus-workspace"), workspace });
        Gate::pumpMs(400);
    }

    // By a part of its title, or without one: Ravel's main window.
    Win find(QString const& titlePart = {}) const
    {
        Win out;
        auto matches = [&](QString const& title) {
            return titlePart.isEmpty() ? title.endsWith(QStringLiteral("Ravel")) && !title.endsWith(QStringLiteral("Mini Ravel"))
                                       : title.contains(titlePart);
        };
        if (kind == QStringLiteral("sway")) {
            std::function<void(QJsonObject const&, QString)> walk = [&](QJsonObject const& node, QString workspace) {
                if (node.value(QStringLiteral("type")).toString() == QStringLiteral("workspace"))
                    workspace = node.value(QStringLiteral("name")).toString();
                if (node.contains(QStringLiteral("app_id")) && matches(node.value(QStringLiteral("name")).toString()))
                    out = { true, workspace, node.value(QStringLiteral("type")).toString() == QStringLiteral("floating_con"),
                        node.value(QStringLiteral("focused")).toBool() };
                for (auto const& kids : { QStringLiteral("nodes"), QStringLiteral("floating_nodes") })
                    for (auto const& kid : node.value(kids).toArray())
                        walk(kid.toObject(), workspace);
            };
            walk(QJsonDocument::fromJson(run({ QStringLiteral("-t"), QStringLiteral("get_tree"), QStringLiteral("-r") })).object(), {});
            return out;
        }
        QHash<int, QString> names;
        for (auto const& ws : QJsonDocument::fromJson(run({ QStringLiteral("msg"), QStringLiteral("--json"), QStringLiteral("workspaces") })).array())
            names.insert(ws.toObject().value(QStringLiteral("id")).toInt(), QString::number(ws.toObject().value(QStringLiteral("idx")).toInt()));
        for (auto const& w : QJsonDocument::fromJson(run({ QStringLiteral("msg"), QStringLiteral("--json"), QStringLiteral("windows") })).array()) {
            QJsonObject const o = w.toObject();
            if (matches(o.value(QStringLiteral("title")).toString()))
                out = { true, names.value(o.value(QStringLiteral("workspace_id")).toInt()), o.value(QStringLiteral("is_floating")).toBool(),
                    o.value(QStringLiteral("is_focused")).toBool() };
        }
        return out;
    }
};

// The riskiest part: a Mini Ravel left on workspace 1 comes to workspace 2, and its page never notices.
void comesHereAlive(Gate& g, Desktop const& desk, QString const& what, RavelWebViewItem* view, QString const& id)
{
    if (!g.ready(view, id)) {
        g.check(false, what + QStringLiteral(" page-loads"));
        return;
    }
    g.setUpPage(view, QStringLiteral("half a sentence"));
    Gate::waitUntil([&]() { return Gate::state(view).value(QStringLiteral("playing")).toBool(); }, 4000);
    auto const engineId = static_cast<quint64>(view->engineViewId());
    qint64 const pid = view->webContentPid();
    QJsonObject const before = Gate::state(view);
    int const loads = g.server.loads(id);
    QString const title = QStringLiteral("Mini Ravel");

    auto const start = desk.find(title);
    bool const seenHere = g.mini->isExposed();
    desk.goTo(QStringLiteral("2"));
    bool const knowsItIsAway = Gate::waitUntil([&]() { return !g.mini->isExposed(); }, 1500);
    auto const left = desk.find(title);
    std::cout << "ravel-shell: verify-mini-ravels desktop=" << desk.kind.toStdString() << " " << what.toStdString()
              << ": in view here=" << seenHere << ", told it is out of sight on the other workspace=" << knowsItIsAway << "\n";
    QMetaObject::invokeMethod(g.mini, "comeHere");
    bool const shown = Gate::waitUntil([&]() { return g.mini->isExposed(); }, 4000);
    Gate::pumpMs(600);
    auto const came = desk.find(title);
    auto const main = desk.find();
    QString why;
    bool const same = g.samePage(view, engineId, before, loads, id, &why);
    g.check(same && view->webContentPid() == pid && before.value(QStringLiteral("playing")).toBool(),
        what + QStringLiteral(" page-lives-through-it"), why);
    g.check(shown && came.found && start.workspace == QStringLiteral("1") && left.workspace == QStringLiteral("1") && came.workspace == QStringLiteral("2"),
        what + QStringLiteral(" comes-to-the-workspace-the-person-is-on"),
        start.toString() + QStringLiteral(" -> ") + came.toString());
    g.check(came.floating, what + QStringLiteral(" still-floats"), came.toString());
    g.check(main.found && main.workspace == QStringLiteral("1"), what + QStringLiteral(" main-window-stays-where-it-was"), main.toString());
    desk.goTo(QStringLiteral("1"));
}

// ---- Without a desktop: everything else ----------------------------------------------------------

using Rows = QVariantList;

// The list, the windows and the clicks of a person who has a few Mini Ravels open. What this step added is
// asked for by name, so that this file also builds against the Ravel from before it, where these checks fail.
struct Minis {
    Gate& g;
    AgentBridgeService* bridge;

    Rows rows() const { return g.tabs->property("miniRavels").toList(); }
    QStringList open() const
    {
        QStringList out;
        for (QVariant const& row : rows())
            out << row.toMap().value(QStringLiteral("url")).toString().section(QStringLiteral("id="), -1);
        return out;
    }
    QVariantMap row(QString const& page) const
    {
        for (QVariant const& row : rows())
            if (row.toMap().value(QStringLiteral("url")).toString().endsWith(QStringLiteral("id=") + page))
                return row.toMap();
        return {};
    }
    int id(QString const& page) const { return row(page).value(QStringLiteral("id"), -1).toInt(); }

    QList<QQuickWindow*> windows() const
    {
        QList<QQuickWindow*> out;
        for (auto* w : g.window->findChildren<QQuickWindow*>())
            if (w->isVisible() && (w->objectName() == QStringLiteral("peekWindow") || w->objectName() == QStringLiteral("miniRavelWindow")))
                out << w;
        return out;
    }
    QQuickWindow* window(QString const& page) const { return windowOf(id(page)); }
    QQuickWindow* windowOf(int wanted) const
    {
        for (auto* w : windows())
            if (wanted >= 0 && w->property("miniRavelId").toInt() == wanted)
                return w;
        return nullptr;
    }
    RavelWebViewItem* view(QString const& page) const { return viewIn(window(page)); }
    RavelWebViewItem* viewIn(QQuickWindow* w) const
    {
        if (!w)
            return nullptr;
        QQuickWindow* const first = std::exchange(g.mini, w);
        auto* v = g.miniView();
        g.mini = first;
        return v;
    }

    // What `ravel <address>` does in the Ravel that is already open.
    void link(QString const& page, QString const& kind = QStringLiteral("quiet"))
    {
        QString const url = g.server.url(page, kind);
        if (g.window->metaObject()->indexOfMethod("openLinkInMiniRavel(QVariant)") >= 0)
            QMetaObject::invokeMethod(g.window, "openLinkInMiniRavel", Q_ARG(QVariant, url));
        else
            QMetaObject::invokeMethod(g.window, "openPeekWindow", Q_ARG(QVariant, url), Q_ARG(QVariant, false));
        Gate::waitUntil([&]() { return view(page) != nullptr; }, 2500);
        if (view(page))
            g.ready(view(page), page);
        Gate::pumpMs(60);
    }
    // A link clicked in Ravel that opens in Mini Ravel.
    void linkInRavel(QString const& page, QString const& kind = QStringLiteral("quiet"))
    {
        QMetaObject::invokeMethod(g.window, "openPeekWindow", Q_ARG(QVariant, g.server.url(page, kind)), Q_ARG(QVariant, false));
        Gate::waitUntil([&]() { return view(page) != nullptr; }, 2500);
        if (view(page))
            g.ready(view(page), page);
    }

    static QQuickItem* find(QQuickItem* in, QString const& name)
    {
        if (!in || in->objectName() == name)
            return in;
        for (QQuickItem* child : in->childItems())
            if (auto* found = find(child, name); found && found->isVisible())
                return found;
        return nullptr;
    }
    static void key(QQuickWindow* window, Qt::Key code, Qt::KeyboardModifiers mods = Qt::NoModifier)
    {
        if (!window)
            return;
        for (auto type : { QEvent::KeyPress, QEvent::KeyRelease }) {
            QKeyEvent event(type, code, mods);
            QCoreApplication::sendEvent(window, &event);
        }
        Gate::pumpMs(100);
    }

    static void point(QQuickWindow* w, QPointF at)
    {
        QMouseEvent move(QEvent::MouseMove, at, at, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w, &move);
        Gate::pumpMs(60);
    }
    static bool click(QQuickWindow* w, QString const& name, QString const& inside = {})
    {
        QQuickItem* const from = w ? (inside.isEmpty() ? w->contentItem() : find(w->contentItem(), inside)) : nullptr;
        QQuickItem* const item = find(from, name);
        if (!item || !item->isVisible())
            return false;
        QPointF const at = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
        point(w, at);
        QMouseEvent press(QEvent::MouseButtonPress, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, at, at, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w, &press);
        QCoreApplication::sendEvent(w, &release);
        Gate::pumpMs(80);
        return true;
    }
    QObject* list(QQuickWindow* w) const
    {
        QQuickItem* const button = find(w->contentItem(), w == g.window ? QStringLiteral("miniRavelButton") : QStringLiteral("peekMiniRavelButton"));
        return button ? button->findChild<QObject*>(QStringLiteral("miniRavelList")) : nullptr;
    }
    bool openList(QQuickWindow* w) const
    {
        QObject* popup = list(w);
        if (popup && popup->property("opened").toBool())
            return true;
        return click(w, w == g.window ? QStringLiteral("miniRavelButton") : QStringLiteral("peekMiniRavelButton"))
            && Gate::waitUntil([&]() { return list(w) && list(w)->property("opened").toBool(); }, 2000);
    }
    QString rowName(QString const& page) const { return QStringLiteral("miniRavelRow_%1").arg(id(page)); }
    // A button of a row shows once the pointer is on the row.
    bool clickInRow(QQuickWindow* w, QString const& page, QString const& button) const
    {
        QQuickItem* const row = find(w->contentItem(), rowName(page));
        if (!row)
            return false;
        point(w, row->mapToScene(QPointF(60, row->height() / 2)));
        return click(w, button, rowName(page));
    }

    static QString toastIn(QQuickWindow* w, QString const& name)
    {
        QObject* toast = w ? w->findChild<QObject*>(name) : nullptr;
        return toast && toast->property("showing").toBool() ? toast->property("message").toString() : QString();
    }
    QString toast() const { return toastIn(g.window, QStringLiteral("actionToastBanner")); }

    // The person clicks into the page, so that it may ask before it closes.
    void touch(QString const& page)
    {
        auto* v = view(page);
        for (int i = 0; v && i < 6 && Gate::js(v, QStringLiteral("String(window.__clicks)")).remove(QLatin1Char('"')).toInt() < 1; ++i) {
            QPointF const at = v->mapToScene(QPointF(v->width() * 0.5, v->height() * 0.7));
            QMouseEvent press(QEvent::MouseButtonPress, at, at, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, at, at, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(v->window(), &press);
            QCoreApplication::sendEvent(v->window(), &release);
            Gate::pumpMs(150);
        }
    }

    QJsonObject ask(QString const& command, QJsonObject with)
    {
        with.insert(QStringLiteral("type"), command);
        auto reply = std::make_shared<std::pair<QJsonObject, bool>>();
        bridge->handleCommand(command, with, [reply](QJsonObject const& r) { *reply = { r, true }; });
        Gate::waitUntil([&]() { return reply->second; }, 6000);
        return reply->first;
    }

    // Everything closed, whatever it holds.
    void reset()
    {
        for (int round = 0; round < 3 && (!rows().isEmpty() || !windows().isEmpty()); ++round) {
            QList<int> ids;
            for (QVariant const& row : rows())
                ids << row.toMap().value(QStringLiteral("id")).toInt();
            if (QObject* manager = g.window->findChild<QObject*>(QStringLiteral("miniRavels")))
                QMetaObject::invokeMethod(manager, "closeThese", Q_ARG(QVariant, QVariant::fromValue(ids)), Q_ARG(QVariant, QVariant()));
            QMetaObject::invokeMethod(g.mini, "completeDismissPeek", Q_ARG(QVariant, false), Q_ARG(QVariant, false));
            Gate::waitUntil([&]() { return rows().isEmpty() && windows().isEmpty(); }, 2500);
        }
    }

    // Pages of Ravel that are running now, by their helper processes.
    static int pageProcesses()
    {
        int count = 0;
        QList<qint64> todo { ::getpid() };
        while (!todo.isEmpty()) {
            QDir const tasks(QStringLiteral("/proc/%1/task").arg(todo.takeFirst()));
            for (QString const& task : tasks.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                QFile children(tasks.filePath(task + QStringLiteral("/children")));
                if (!children.open(QIODevice::ReadOnly))
                    continue;
                for (QByteArray const& child : children.readAll().simplified().split(' ')) {
                    if (child.isEmpty())
                        continue;
                    todo << child.toLongLong();
                    QFile name(QStringLiteral("/proc/%1/comm").arg(QString::fromLatin1(child)));
                    if (name.open(QIODevice::ReadOnly) && name.readAll().trimmed() == "WebContent")
                        ++count;
                }
            }
        }
        return count;
    }
};

// For looking at, when a folder is given.
bool wantsPictures() { return !qEnvironmentVariableIsEmpty("RAVEL_MINI_RAVELS_SHOTS"); }

void picture(QQuickWindow* w, char const* name)
{
    QString const folder = qEnvironmentVariable("RAVEL_MINI_RAVELS_SHOTS");
    if (folder.isEmpty() || !w)
        return;
    Gate::pumpMs(400);
    w->grabWindow().save(folder + QLatin1Char('/') + QString::fromLatin1(name) + QStringLiteral(".png"));
}

QString joined(QStringList const& names) { return names.join(QLatin1Char(' ')); }

// 1 and 10: a window for every link, the same address again, and links clicked in Ravel.
void linksCase(Minis& m)
{
    Gate& g = m.g;
    qsizetype const sidebar = g.rows().size();
    int const active = g.tabs->activeTabId();
    m.link(QStringLiteral("a"));
    m.link(QStringLiteral("b"));
    g.check(m.open() == QStringList { QStringLiteral("b"), QStringLiteral("a") } && m.windows().size() == 2
            && m.window(QStringLiteral("a")) != m.window(QStringLiteral("b")),
        QStringLiteral("1.each-link-has-its-own-window"), joined(m.open()));
    g.check(!m.open().isEmpty() && g.rows().size() == sidebar && g.tabs->activeTabId() == active,
        QStringLiteral("1.the-sidebar-and-the-tab-you-are-on-stay"));
    auto* const w = m.window(QStringLiteral("b")); // opened while the first one had the keyboard
    g.check(w && !w->transientParent() && w->minimumHeight() < w->maximumHeight(),
        QStringLiteral("10.not-tied-to-the-main-window-and-free-to-resize"),
        w ? QStringLiteral("parent=%1 height %2 of %3 to %4").arg(w->transientParent() != nullptr).arg(w->height()).arg(w->minimumHeight()).arg(w->maximumHeight()) : QString());

    auto* const page = m.view(QStringLiteral("a"));
    auto const engineId = page ? static_cast<quint64>(page->engineViewId()) : 0;
    Gate::js(page, QStringLiteral("(function(){document.getElementById('t').value='half';return 'ok';})()"));
    m.link(QStringLiteral("a"));
    g.check(page && m.view(QStringLiteral("a")) == page && static_cast<quint64>(page->engineViewId()) == engineId
            && Gate::state(page).value(QStringLiteral("text")).toString() == QStringLiteral("half")
            && g.server.loads(QStringLiteral("a")) == 1 && m.windows().size() == 2
            && m.open().value(0) == QStringLiteral("a"),
        QStringLiteral("1.the-same-address-again-brings-the-open-one-without-a-reload"),
        QStringLiteral("loads %1, windows %2, list %3").arg(g.server.loads(QStringLiteral("a"))).arg(m.windows().size()).arg(joined(m.open())));

    m.linkInRavel(QStringLiteral("in1"));
    m.linkInRavel(QStringLiteral("in2"));
    g.check(m.open().size() == 4 && m.windows().size() == 4 && m.window(QStringLiteral("in1")) == g.mini
            && m.window(QStringLiteral("in2")) != g.mini && m.view(QStringLiteral("b")),
        QStringLiteral("1.clean-internal-links-have-separate-windows"), joined(m.open()));
    QPointer<RavelWebViewItem> draft = m.view(QStringLiteral("in1"));
    Gate::js(draft, QStringLiteral("document.getElementById('t').value='draft'"));
    m.linkInRavel(QStringLiteral("in3"));
    m.linkInRavel(QStringLiteral("in1"));
    m.link(QStringLiteral("in2"));
    g.check(draft && m.view(QStringLiteral("in1")) == draft && m.open().size() == 5
            && Gate::state(draft).value(QStringLiteral("text")).toString() == QStringLiteral("draft")
            && g.server.loads(QStringLiteral("in1")) == 1 && g.server.loads(QStringLiteral("in2")) == 1,
        QStringLiteral("1.new-links-keep-drafts-and-repeats-do-not-reload"), joined(m.open()));
    QString const home = g.tabs->currentWorkspaceId();
    QString const other = g.tabs->createWorkspace(QStringLiteral("Other"), QString(), QColor(QStringLiteral("#F7768E")));
    g.tabs->switchWorkspace(other);
    QString const same = g.server.url(QStringLiteral("in1"), QStringLiteral("quiet"));
    QMetaObject::invokeMethod(g.window, "openPeekWindow", Q_ARG(QVariant, same), Q_ARG(QVariant, false));
    bool const separate = Gate::waitUntil([&]() { return g.server.loads(QStringLiteral("in1")) == 2; }, 5000);
    g.check(separate && m.open().size() == 6 && m.windows().size() == 6
            && g.tabs->miniRavelWithAddress(same, other, false) > 0 && g.tabs->miniRavelWithAddress(same, home, false) == 0
            && draft && Gate::state(draft).value(QStringLiteral("text")).toString() == QStringLiteral("draft"),
        QStringLiteral("1.same-link-in-different-spaces-has-two-rows-in-the-shared-list"), joined(m.open()));
    g.tabs->switchWorkspace(home);
    m.reset();
}

// 2 and 3: the number in the sidebar and its list.
void sidebarCase(Minis& m)
{
    Gate& g = m.g;
    auto item = [&](char const* name) { return g.window->findChild<QQuickItem*>(QString::fromLatin1(name)); };
    auto places = [&]() {
        QStringList out;
        for (char const* name : { "spaceSwitcher", "downloadsButton", "newWorkspaceButton", "organizeSpacesButton" }) {
            auto* it = item(name);
            QPointF const at = it ? it->mapToScene({}) : QPointF();
            out << QStringLiteral("%1,%2,%3").arg(at.x()).arg(at.y()).arg(it ? it->width() : 0);
        }
        return joined(out);
    };
    auto* const button = item("miniRavelButton");
    QString const before = places();
    bool const hiddenAtFirst = button && !button->isVisible();
    if (wantsPictures()) {
        if (auto* toast = g.window->findChild<QObject*>(QStringLiteral("actionToastBanner")))
            QMetaObject::invokeMethod(toast, "dismiss");
        picture(g.window, "quiet-sidebar");
    }
    m.link(QStringLiteral("a"));
    m.link(QStringLiteral("b"));
    Gate::pumpMs(200);
    auto* const number = button ? button->findChild<QQuickItem*>(QStringLiteral("miniRavelCount")) : nullptr;
    g.check(hiddenAtFirst && button->isVisible() && number && number->property("text").toString() == QStringLiteral("2"),
        QStringLiteral("2.the-number-shows-only-while-one-is-open"));
    auto* const downloads = item("downloadsButton");
    QRectF const mine = button ? button->mapRectToScene(QRectF(0, 0, button->width(), button->height())) : QRectF();
    QRectF const theirs = downloads->mapRectToScene(QRectF(0, 0, downloads->width(), downloads->height()));
    g.check(button && places() == before && !mine.intersects(theirs) && mine.left() >= 0,
        QStringLiteral("2.nothing-moves-and-downloads-keeps-its-place"), before + QStringLiteral(" -> ") + places());

    bool const opened = m.openList(g.window);
    QVariantMap const row = m.row(QStringLiteral("a"));
    auto* const onScreen = Minis::find(g.window->contentItem(), m.rowName(QStringLiteral("a")));
    g.check(opened && onScreen && row.value(QStringLiteral("title")).toString() == QStringLiteral("Page a")
            && row.value(QStringLiteral("site")).toString().startsWith(QStringLiteral("127.0.0.1"))
            && row.value(QStringLiteral("spaceName")).toString() == g.tabs->workspaceById(g.tabs->currentWorkspaceId())->name,
        QStringLiteral("3.the-list-says-title-site-and-whose-logins"),
        QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(row)).toJson(QJsonDocument::Compact)));
    picture(g.window, "sidebar-list");
    if (onScreen)
        Minis::point(g.window, onScreen->mapToScene(QPointF(60, onScreen->height() / 2)));
    picture(g.window, "sidebar-list-row");

    int const loads = g.server.loads(QStringLiteral("a"));
    bool const clicked = Minis::click(g.window, m.rowName(QStringLiteral("a")));
    Gate::pumpMs(400);
    g.check(clicked && m.open().value(0) == QStringLiteral("a") && m.windows().size() == 2 && g.server.loads(QStringLiteral("a")) == loads
            && !m.list(g.window)->property("visible").toBool(),
        QStringLiteral("3.a-click-brings-that-window"), joined(m.open()));

    int const tab = m.id(QStringLiteral("a"));
    auto const engineId = m.view(QStringLiteral("a")) ? static_cast<quint64>(m.view(QStringLiteral("a"))->engineViewId()) : 0;
    bool const pressed = m.openList(g.window) && m.clickInRow(g.window, QStringLiteral("a"), QStringLiteral("miniRavelRowOpenAsTab"));
    Gate::waitUntil([&]() { return g.hasRow(tab) && m.windows().size() == 1; }, 3000);
    g.check(pressed && g.hasRow(tab) && g.tabs->activeTabId() == tab && m.open() == QStringList { QStringLiteral("b") }
            && g.tabs->webViewForTab(tab) && static_cast<quint64>(g.tabs->webViewForTab(tab)->engineViewId()) == engineId
            && g.server.loads(QStringLiteral("a")) == loads,
        QStringLiteral("3.open-as-tab-keeps-the-page"), joined(m.open()));

    bool const closed = m.openList(g.window) && m.clickInRow(g.window, QStringLiteral("b"), QStringLiteral("miniRavelRowClose"));
    Gate::waitUntil([&]() { return m.windows().isEmpty(); }, 3000);
    g.check(closed && m.rows().isEmpty() && m.windows().isEmpty() && !button->isVisible(),
        QStringLiteral("3.close-in-a-row-closes-that-one"), joined(m.open()));
    g.tabs->closeTab(tab);
    m.reset();
}

// 4 and 5: the same list in a Mini Ravel, and the palette.
void elsewhereCase(Minis& m)
{
    Gate& g = m.g;
    m.link(QStringLiteral("a"));
    auto* w = m.window(QStringLiteral("a"));
    bool const noNumberAlone = w && !Minis::find(w->contentItem(), QStringLiteral("peekMiniRavelButton"));
    m.link(QStringLiteral("b"));
    m.link(QStringLiteral("c"));
    w = m.window(QStringLiteral("a"));
    bool const opened = w && m.openList(w);
    picture(w, "mini-list");
    bool const others = opened && Minis::click(w, QStringLiteral("miniRavelsClose"));
    Gate::waitUntil([&]() { return m.windows().size() == 1; }, 3000);
    g.check(noNumberAlone && others && m.open() == QStringList { QStringLiteral("a") } && m.view(QStringLiteral("a"))
            && Minis::toastIn(w, QStringLiteral("miniRavelNotice")).startsWith(QStringLiteral("Closed 2 pages")),
        QStringLiteral("4.the-number-in-a-mini-ravel-closes-the-others"),
        QStringLiteral("alone=%1 opened=%2 %3 '%4'").arg(noNumberAlone).arg(opened).arg(joined(m.open()), Minis::toastIn(w, QStringLiteral("miniRavelNotice"))));

    // A later close in the sidebar retires the offer in the earlier window.
    m.link(QStringLiteral("newer"));
    bool const newer = m.openList(g.window) && m.clickInRow(g.window, QStringLiteral("newer"), QStringLiteral("miniRavelRowClose"));
    auto* oldOffer = w ? w->findChild<QObject*>(QStringLiteral("miniRavelNotice")) : nullptr;
    bool const retired = oldOffer && !oldOffer->property("showing").toBool();
    if (oldOffer)
        QMetaObject::invokeMethod(oldOffer, "primaryActionClicked");
    g.check(newer && retired && m.open() == QStringList { QStringLiteral("a") },
        QStringLiteral("4.old-window-undo-cannot-reopen-sidebar-close"), joined(m.open()));
    if (auto* list = m.list(g.window))
        QMetaObject::invokeMethod(list, "close");
    Gate::pumpMs(300);
    m.link(QStringLiteral("d"));
    int const tab = m.id(QStringLiteral("d"));
    bool const asTabs = w && m.openList(w) && Minis::click(w, QStringLiteral("miniRavelsOpenAsTabs"));
    Gate::waitUntil([&]() { return m.windows().size() == 1; }, 3000);
    g.check(asTabs && m.open() == QStringList { QStringLiteral("a") } && g.hasRow(tab),
        QStringLiteral("4.others-open-as-tabs"), joined(m.open()));
    if (tab >= 0)
        g.tabs->closeTab(tab);

    m.link(QStringLiteral("e"));
    auto* palette = PaletteProvider::instance();
    QStringList found;
    for (auto const& r : palette->searchItems(QStringLiteral("mini")))
        found << r.id;
    QString const mini = QStringLiteral("mini:%1").arg(m.id(QStringLiteral("a")));
    QString const first = QStringLiteral("mini:%1").arg(m.id(QStringLiteral("e")));
    g.check(found.value(0) == first && found.value(1) == mini
            && found.contains(QStringLiteral("action:mini-ravels-as-tabs")) && found.contains(QStringLiteral("action:close-mini-ravels")),
        QStringLiteral("5.mini-finds-the-open-ones-and-both-actions"), joined(found));
    g.window->requestActivate();
    Gate::pumpMs(100);
    if (auto* const box = g.window->findChild<QObject*>(QStringLiteral("commandPalette"))) {
        QMetaObject::invokeMethod(g.window, "openCommandPalette");
        QMetaObject::invokeMethod(box, "setQueryText", Q_ARG(QVariant, QStringLiteral("mini")));
        Gate::pumpMs(400);
        if (wantsPictures())
            picture(g.window, "palette");
        Minis::key(g.window, Qt::Key_Return);
        Gate::pumpMs(400);
    }
    QByteArray const outside = QJsonDocument(palette->searchJson(QStringLiteral("mini"))).toJson();
    g.check(!m.rows().isEmpty() && !outside.contains("mini:") && !outside.contains("mini-ravels") && !outside.contains("id=a"),
        QStringLiteral("5.other-programs-do-not-see-them"));
    Gate::pumpMs(400);
    g.check(m.open().value(0) == QStringLiteral("e") && m.windows().size() == 2
            && QApplication::focusWindow() == m.window(QStringLiteral("e")), QStringLiteral("5.enter-brings-it"), joined(m.open()));
    palette->execute(QStringLiteral("action:close-mini-ravels"));
    Gate::waitUntil([&]() { return m.windows().isEmpty(); }, 3000);
    found.clear();
    for (auto const& r : palette->searchItems(QStringLiteral("mini")))
        found << r.id;
    g.check(m.rows().isEmpty() && m.windows().isEmpty() && !found.contains(QStringLiteral("action:close-mini-ravels")) && !m.toast().isEmpty(),
        QStringLiteral("5.the-close-action-closes-all"), m.toast());
    m.reset();
}

// 6: Close all, Undo, and text that was not sent.
void closeCase(Minis& m)
{
    Gate& g = m.g;
    m.link(QStringLiteral("a"));
    m.link(QStringLiteral("b"));
    m.link(QStringLiteral("typed"), QStringLiteral("ask"));
    m.touch(QStringLiteral("typed"));
    qsizetype const tabs = g.tabs->tabs().size();
    bool const closed = m.openList(g.window) && Minis::click(g.window, QStringLiteral("miniRavelsClose"));
    Gate::waitUntil([&]() { return m.windows().size() == 1; }, 3000);
    auto* const row = Minis::find(g.window->contentItem(), m.rowName(QStringLiteral("typed")));
    auto* const note = Minis::find(row, QStringLiteral("miniRavelRowNote"));
    g.check(closed && m.open() == QStringList { QStringLiteral("typed") } && m.view(QStringLiteral("typed"))
            && note && note->property("text").toString().startsWith(QStringLiteral("Kept open")),
        QStringLiteral("6.close-all-keeps-unsent-text-and-says-so"), joined(m.open()) + QStringLiteral(" '") + m.toast() + QLatin1Char('\''));
    picture(g.window, "close-all-undo");
    g.check(m.toast() == QStringLiteral("Closed 2 pages. 1 stayed open because it is in use. Undo reloads closed pages."),
        QStringLiteral("6.the-message-says-how-many"), m.toast());
    Gate::pumpMs(7000);
    bool const stillThere = !m.toast().isEmpty();
    if (QObject* toast = g.window->findChild<QObject*>(QStringLiteral("actionToastBanner")))
        QMetaObject::invokeMethod(toast, "primaryActionClicked");
    Gate::waitUntil([&]() { return m.windows().size() == 3; }, 5000);
    // Undo reloads both pages. Their titles update the list delegates, so wait for the
    // actual pages before hovering a row and checking its close confirmation.
    bool const reloaded = g.ready(m.view(QStringLiteral("a")), QStringLiteral("a"))
        && g.ready(m.view(QStringLiteral("b")), QStringLiteral("b"));
    g.check(stillThere && reloaded && m.windows().size() == 3 && m.open().size() == 3 && g.tabs->tabs().size() == tabs,
        QStringLiteral("6.undo-brings-them-back"), joined(m.open()));

    // Closing just that one asks, in the row and in its own window.
    bool const pressed = m.openList(g.window) && m.clickInRow(g.window, QStringLiteral("typed"), QStringLiteral("miniRavelRowClose"));
    bool const asked = Minis::find(g.window->contentItem(), QStringLiteral("miniRavelRowCloseAnyway"));
    bool const kept = Minis::click(g.window, QStringLiteral("miniRavelRowKeep")) && m.open().contains(QStringLiteral("typed"));
    bool const anyway = m.clickInRow(g.window, QStringLiteral("typed"), QStringLiteral("miniRavelRowClose"))
        && Minis::click(g.window, QStringLiteral("miniRavelRowCloseAnyway"));
    Gate::waitUntil([&]() { return !m.open().contains(QStringLiteral("typed")); }, 4000);
    g.check(pressed && asked && kept && anyway && !m.open().contains(QStringLiteral("typed")),
        QStringLiteral("6.closing-the-one-with-text-asks-first"), QStringLiteral("pressed=%1 asked=%2 kept=%3 anyway=%4").arg(pressed).arg(asked).arg(kept).arg(anyway));

    m.link(QStringLiteral("typed2"), QStringLiteral("ask"));
    m.touch(QStringLiteral("typed2"));
    auto* const w = m.window(QStringLiteral("typed2"));
    if (w)
        QMetaObject::invokeMethod(w, "dismissPeek");
    auto* const bar = w ? w->findChild<QQuickItem*>(QStringLiteral("peekBeforeUnloadBar")) : nullptr;
    bool const barAsks = bar && Gate::waitUntil([&]() { return bar->isVisible(); }, 5000);
    if (barAsks)
        QMetaObject::invokeMethod(bar, "allowClicked");
    Gate::waitUntil([&]() { return !m.open().contains(QStringLiteral("typed2")); }, 5000);
    g.check(barAsks && !m.open().isEmpty() && !m.open().contains(QStringLiteral("typed2")), QStringLiteral("6.its-own-window-asks-as-today"), joined(m.open()));
    m.reset();
}

void fileCase(Minis& m)
{
    auto& g = m.g;
    m.link(QStringLiteral("upload"));
    QPointer<RavelWebViewItem> view = m.view(QStringLiteral("upload"));
    QTemporaryFile file;
    bool picked = false;
    if (view && file.open()) {
        file.write("upload");
        file.flush();
        Gate::js(view, QStringLiteral("document.body.innerHTML='<input id=up type=file style=position:fixed;left:0;top:0>'"));
        Gate::pumpMs(150);
        view->setFilePickerOverrideForTesting({ file.fileName() });
        view->sendSyntheticClickForTesting(35, 18, Qt::LeftButton, Qt::NoModifier);
        picked = Gate::waitUntil([&]() { return view && view->hasSelectedFiles(); }, 5000);
        if (view)
            view->clearFilePickerOverrideForTesting();
    }
    m.link(QStringLiteral("spare"));
    PaletteProvider::instance()->execute(QStringLiteral("action:close-mini-ravels"));
    Gate::pumpMs(250);
    g.check(picked && m.open() == QStringList { QStringLiteral("upload") } && view
            && m.view(QStringLiteral("upload")) == view && view->hasSelectedFiles(),
        QStringLiteral("6.close-all-keeps-selected-file-without-text-or-leave-handler"), joined(m.open()));
    m.reset();
}

void keyboardCase(Minis& m)
{
    auto& g = m.g;
    m.link(QStringLiteral("quiet-key"));
    m.link(QStringLiteral("busy-key"));
    int const busy = m.id(QStringLiteral("busy-key"));
    g.tabs->setTabAudibleForTesting(busy, true);
    g.window->requestActivate();
    Gate::pumpMs(150);
    auto* button = Minis::find(g.window->contentItem(), QStringLiteral("miniRavelButton"));
    if (button)
        button->forceActiveFocus(Qt::TabFocusReason);
    auto key = [&](Qt::Key code) { Minis::key(g.window, code); };
    key(Qt::Key_Space);
    QObject* popup = m.list(g.window);
    bool const opened = button && button->activeFocusOnTab() && popup
        && Gate::waitUntil([&]() { return popup->property("opened").toBool(); }, 1500);
    key(Qt::Key_Down);
    key(Qt::Key_Up);
    key(Qt::Key_Tab);
    key(Qt::Key_Right);
    key(Qt::Key_Return);
    bool const asking = popup && popup->property("askingId").toInt() == busy;
    key(Qt::Key_Space); // Keep is selected by default.
    g.check(opened && asking && popup->property("askingId").toInt() < 0 && m.open().size() == 2,
        QStringLiteral("6.keyboard-opens-list-reaches-close-and-keeps-busy-page"));
    key(Qt::Key_Up); // footer
    key(Qt::Key_Tab);
    key(Qt::Key_Space);
    Gate::pumpMs(300);
    g.check(m.open() == QStringList { QStringLiteral("busy-key") } && m.view(QStringLiteral("busy-key")),
        QStringLiteral("6.keyboard-close-all-protects-audio"), joined(m.open()));
    key(Qt::Key_Escape);
    g.tabs->setTabAudibleForTesting(busy, false);
    m.reset();
}

void settingsCase(Minis& m)
{
    auto& g = m.g;
    QString const page = QStringLiteral("settings-link");
    m.link(page);
    QPointer<QQuickWindow> w = m.window(page);
    QPointer<RavelWebViewItem> view = m.view(page);
    Gate::js(view, QStringLiteral("document.getElementById('t').value='unfinished'"));
    if (w) {
        w->setProperty("standaloneMode", true);
        w->requestActivate();
    }
    Gate::pumpMs(150);
    Minis::key(w, Qt::Key_Comma, Qt::ControlModifier);
    bool const separate = g.mini->isVisible() && g.mini->property("isSettingsMode").toBool()
        && w && !w->property("isSettingsMode").toBool();
    Minis::key(g.mini, Qt::Key_Comma, Qt::ControlModifier);
    Gate::pumpMs(350);
    m.link(page);
    g.check(separate && !g.mini->isVisible() && w && w == m.window(page) && view && view == m.view(page)
            && Gate::state(view).value(QStringLiteral("text")).toString() == QStringLiteral("unfinished") && g.server.loads(page) == 1,
        QStringLiteral("6.settings-leaves-the-link-and-draft-available"));
    m.reset();
}

// Text a person typed in a page, with real clicks and keys, and all that makes it still that page.
struct Draft {
    Minis& m;
    QString page;
    quint64 engineId { 0 };
    QJsonValue born;
    QString space;
    bool typed { false };

    Draft(Minis& minis, QString const& id)
        : m(minis)
        , page(id)
    {
        auto* const v = m.view(page);
        auto* const w = m.window(page);
        if (!v || !w)
            return;
        w->requestActivate();
        Gate::pumpMs(100);
        v->forceActiveFocus();
        QJsonArray const at = QJsonDocument::fromJson(Gate::js(v, QStringLiteral("(function(){var r=document.getElementById('t').getBoundingClientRect();"
            "return JSON.stringify([r.left+40,r.top+r.height/2]);})()")).toUtf8()).array();
        QPointF const field = v->mapToScene(at.isEmpty() ? QPointF(120, 157) : QPointF(at.at(0).toDouble(), at.at(1).toDouble()));
        QMouseEvent press(QEvent::MouseButtonPress, field, field, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, field, field, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w, &press);
        QCoreApplication::sendEvent(w, &release);
        Gate::waitUntil([&]() { return Gate::js(v, QStringLiteral("String(document.activeElement&&document.activeElement.id)")).contains(QLatin1Char('t')); }, 2000);
        Gate::pumpMs(200);
        for (QChar const c : QStringLiteral("draft")) {
            for (QEvent::Type type : { QEvent::KeyPress, QEvent::KeyRelease }) {
                QKeyEvent key(type, Qt::Key_A + (c.toUpper().unicode() - 'A'), Qt::NoModifier, QString(c));
                QCoreApplication::sendEvent(v, &key);
            }
            Gate::pumpMs(20);
        }
        engineId = static_cast<quint64>(v->engineViewId());
        space = m.row(page).value(QStringLiteral("workspaceId")).toString();
        typed = Gate::waitUntil([&]() { return Gate::state(v).value(QStringLiteral("text")).toString() == QStringLiteral("draft"); }, 2000)
            && Gate::waitUntil([&]() { return v->discardBlockers(DiscardReason::Inactivity) & DiscardBlocker::UserEdits; }, 3000)
            && m.g.tabs->miniRavelIsNeeded(m.id(page));
        born = Gate::state(v).value(QStringLiteral("born"));
    }

    // Still the same live page, with its text, its logins and a window on screen.
    bool kept() const
    {
        auto* const v = m.view(page);
        QJsonObject const now = Gate::state(v);
        return typed && v && v->hasLivePage() && static_cast<quint64>(v->engineViewId()) == engineId && now.value(QStringLiteral("born")) == born
            && now.value(QStringLiteral("text")).toString() == QStringLiteral("draft") && m.g.server.loads(page) == 1
            && m.g.tabs->miniRavelHasUnsentText(m.id(page)) && m.row(page).value(QStringLiteral("workspaceId")).toString() == space;
    }
    QString toString() const
    {
        auto* const v = m.view(page);
        return QStringLiteral("typed=%1 text='%2' engine %3 -> %4 loads %5 list=[%6] windows=%7").arg(typed)
            .arg(Gate::state(v).value(QStringLiteral("text")).toString()).arg(engineId).arg(v ? static_cast<quint64>(v->engineViewId()) : 0)
            .arg(m.g.server.loads(page)).arg(m.open().join(QLatin1Char(' '))).arg(m.windows().size());
    }
};

// 12: unsent text in the first Mini Ravel's own page stays when something else shows there.
void draftCase(Minis& m)
{
    Gate& g = m.g;
    QString const home = g.tabs->currentWorkspaceId();
    auto emptyMini = [&]() {
        QMetaObject::invokeMethod(g.window, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true)); // Ctrl+Shift+L
        Gate::pumpMs(900);
    };
    auto question = [&](QQuickWindow* w) {
        auto* const bar = w ? w->findChild<QQuickItem*>(QStringLiteral("peekBeforeUnloadBar")) : nullptr;
        return bar && bar->isVisible();
    };
    auto startPage = [&]() { return Minis::find(g.mini->contentItem(), QStringLiteral("peekStartPage")) != nullptr; };

    {
        m.linkInRavel(QStringLiteral("same-space"));
        Draft const draft(m, QStringLiteral("same-space"));
        emptyMini();
        g.check(draft.kept() && m.window(draft.page) == g.mini && m.windows().size() == 1,
            QStringLiteral("12.D0-empty-mini-in-the-same-space-keeps-the-draft"), draft.toString());
        m.reset();
    }

    QString const other = g.tabs->createWorkspace(QStringLiteral("Draft Other"), QString(), QColor(QStringLiteral("#F7768E")));
    for (QString const& kind : { QStringLiteral("quiet"), QStringLiteral("ask") }) {
        QString const page = QStringLiteral("other-space-") + kind;
        m.linkInRavel(page, kind);
        Draft const draft(m, page);
        bool const asks = m.view(page) && m.view(page)->needsBeforeUnloadCheck();
        g.tabs->switchWorkspace(other);
        emptyMini();
        auto* const w = m.window(page);
        g.check(draft.kept() && draft.space == home && asks == (kind == QStringLiteral("ask")) && w && w != g.mini && !question(w)
                && m.windows().size() == 2 && startPage() && g.mini->property("resolvedSpaceId").toString() == other,
            QStringLiteral("12.D1-empty-mini-from-another-space-keeps-the-draft-") + kind,
            draft.toString() + QStringLiteral(" asks=%1 start page=%2").arg(asks).arg(startPage()));
        g.tabs->switchWorkspace(home);
        m.reset();
    }

    { // Already asking whether to leave: the page and its question stay.
        m.linkInRavel(QStringLiteral("asking"), QStringLiteral("ask"));
        Draft const draft(m, QStringLiteral("asking"));
        QMetaObject::invokeMethod(g.mini, "dismissPeek");
        bool const asked = Gate::waitUntil([&]() { return question(g.mini); }, 5000);
        g.tabs->switchWorkspace(other);
        emptyMini();
        bool const stillAsks = question(g.mini) && m.window(draft.page) == g.mini;
        QMetaObject::invokeMethod(g.mini->findChild<QQuickItem*>(QStringLiteral("peekBeforeUnloadBar")), "denyClicked");
        Gate::pumpMs(200);
        g.check(asked && stillAsks && draft.kept(), QStringLiteral("12.D1-an-open-question-stays-with-its-page"),
            draft.toString() + QStringLiteral(" asked=%1 still=%2").arg(asked).arg(stillAsks));
        g.tabs->switchWorkspace(home);
        m.reset();
    }
    g.tabs->deleteWorkspace(other);

    int const mover = g.openTab(QStringLiteral("mover"), {}, QStringLiteral("quiet"));
    for (QString const& kind : { QStringLiteral("quiet"), QStringLiteral("ask") }) {
        QString const page = QStringLiteral("moved-over-") + kind;
        m.linkInRavel(page, kind);
        Draft const draft(m, page);
        g.menuOpenInMini(mover);
        Gate::pumpMs(900);
        auto* const w = m.window(page);
        g.check(draft.kept() && w == g.mini && !question(w) && m.window(QStringLiteral("mover")) && m.window(QStringLiteral("mover")) != g.mini
                && g.server.loads(QStringLiteral("mover")) == 1 && m.windows().size() == 2,
            QStringLiteral("12.D2-moving-a-tab-to-mini-keeps-the-draft-") + kind, draft.toString());
        g.tabs->settleMiniRavel(mover);
        m.reset();
    }
    {
        m.link(QStringLiteral("link-draft"));
        Draft const draft(m, QStringLiteral("link-draft"));
        auto* const w = m.window(draft.page);
        g.menuOpenInMini(mover);
        Gate::pumpMs(900);
        g.check(draft.kept() && w && m.window(draft.page) == w && m.window(QStringLiteral("mover")) == g.mini,
            QStringLiteral("12.D2b-moving-a-tab-keeps-a-draft-in-a-link-window"), draft.toString());
        g.tabs->settleMiniRavel(mover);
        m.reset();
    }
    { // No room for the tab: it stays in the sidebar, and the draft where it was.
        m.linkInRavel(QStringLiteral("full"));
        Draft const draft(m, QStringLiteral("full"));
        QList<int> busy;
        for (int i = 0; i < 11; ++i) {
            busy.append(g.tabs->openMiniRavelLink(g.server.url(QStringLiteral("busy-%1").arg(i), QStringLiteral("quiet")), home, false, false));
            g.tabs->setTabAudibleForTesting(busy.last(), true);
        }
        g.menuOpenInMini(mover);
        Gate::pumpMs(500);
        g.check(g.tabs->miniRavelCount() == 12 && !g.tabs->isTabInMiniRavel(mover) && draft.kept() && m.window(draft.page) == g.mini,
            QStringLiteral("12.D2-a-full-list-leaves-the-tab-and-the-draft-alone"), draft.toString());
        for (int id : busy)
            g.tabs->setTabAudibleForTesting(id, false);
        m.reset();
    }
    g.tabs->closeTab(mover);
    Gate::pumpMs(200);

    {
        m.linkInRavel(QStringLiteral("first"));
        Draft const draft(m, QStringLiteral("first"));
        m.link(QStringLiteral("beside"));
        auto* const beside = m.window(QStringLiteral("beside"));
        if (beside) {
            beside->setProperty("standaloneMode", true);
            beside->requestActivate();
            Gate::pumpMs(150);
        }
        Minis::key(beside, Qt::Key_Comma, Qt::ControlModifier);
        Gate::pumpMs(600);
        auto* const w = m.window(draft.page);
        g.check(draft.kept() && w && w != g.mini && w != beside && g.mini->property("isSettingsMode").toBool()
                && beside && m.window(QStringLiteral("beside")) == beside && m.windows().size() == 3,
            QStringLiteral("12.D3-settings-from-a-link-window-keeps-the-draft"),
            draft.toString() + QStringLiteral(" settings=%1").arg(g.mini->property("isSettingsMode").toBool()));
        m.reset();
    }
}

// A tab's live page, noted before it moves, so that it can be told from a copy or a reload afterwards.
struct MovedPage {
    Minis& m;
    int tab;
    QString page;
    quint64 engineId { 0 };
    int loads { 0 };
    QJsonObject before;

    MovedPage(Minis& minis, int id, QString const& name)
        : m(minis)
        , tab(id)
        , page(name)
    {
        note();
    }
    void note()
    {
        auto* const v = m.g.tabs->webViewForTab(tab);
        engineId = v ? static_cast<quint64>(v->engineViewId()) : 0;
        loads = m.g.server.loads(page);
        before = Gate::state(v);
    }
    QQuickWindow* window() const { return m.windowOf(tab); }
    // Still that page, and shown in that window.
    bool livesIn(QQuickWindow* w) const
    {
        auto* const v = m.g.tabs->webViewForTab(tab);
        QString why;
        bool const same = m.g.samePage(v, engineId, before, loads, page, &why);
        bool const there = v && w && w->isVisible() && v->window() == w && (w == m.g.window || m.viewIn(w) == v);
        if (!same || !there)
            std::cerr << "ravel-shell: verify-mini-ravels " << page.toStdString() << " in-that-window=" << there << " " << why.toStdString() << "\n";
        return same && there;
    }
    // Ctrl+O in its window.
    void openAsTab() const
    {
        if (auto* const w = window())
            QMetaObject::invokeMethod(w, "promoteToSpace", Q_ARG(QVariant, QString()));
    }
};

// 14: "Open in Mini Ravel" on one tab after another. Each has its own window, and none is sent back or reloaded.
struct Moves {
    Minis& m;
    Gate& g { m.g };
    TabManager* tabs { m.g.tabs };

    int open(QString const& page, QString const& kind = QStringLiteral("quiet"), QString const& space = {})
    {
        return g.openTab(page, space, kind);
    }
    // The person goes back to Ravel's window and picks the tab's menu there.
    void move(int tab)
    {
        g.window->requestActivate();
        Gate::pumpMs(100);
        g.menuOpenInMini(tab);
        Gate::waitUntil([&]() { return m.windowOf(tab) != nullptr; }, 2000);
        Gate::pumpMs(400);
    }
    bool windowCount(int count)
    {
        return Gate::waitUntil([&]() { return m.windows().size() == count; }, 3000);
    }
    // Closed windows are gone, not only out of sight.
    bool noWindowLeft()
    {
        return Gate::waitUntil([&]() {
            return m.windows().isEmpty() && g.window->findChildren<QQuickWindow*>(QStringLiteral("miniRavelWindow")).isEmpty();
        }, 3000);
    }
    QStringList addresses() const
    {
        QStringList out;
        for (TabEntry const& tab : tabs->tabs())
            out << tab.url.section(QStringLiteral("id="), -1);
        return out;
    }
    void closePages(QStringList const& pages)
    {
        QList<int> ids;
        for (TabEntry const& tab : tabs->tabs())
            if (pages.contains(tab.url.section(QStringLiteral("id="), -1)))
                ids << tab.id;
        for (int const id : std::as_const(ids))
            tabs->closeTab(id);
        Gate::pumpMs(100);
    }

    // What was reported: text typed in the first, then the same menu on another tab.
    void twoTabs()
    {
        int const one = open(QStringLiteral("mv1"));
        int const two = open(QStringLiteral("mv2"));
        int const rest = open(QStringLiteral("mv3"));
        QStringList const rows = g.rows();
        QStringList const pages = addresses();
        move(one);
        Draft const draft(m, QStringLiteral("mv1"));
        MovedPage first(m, one, QStringLiteral("mv1"));
        MovedPage second(m, two, QStringLiteral("mv2"));
        move(two);
        QPointer<QQuickWindow> const w1 = first.window();
        QPointer<QQuickWindow> const w2 = second.window();
        g.check(w1 && w2 && w1 != w2 && m.windows().size() == 2 && first.livesIn(w1) && second.livesIn(w2) && draft.kept(),
            QStringLiteral("14.a-second-tab-has-its-own-window-and-the-first-keeps-its-draft"), draft.toString());
        auto* const number = g.window->findChild<QQuickItem*>(QStringLiteral("miniRavelCount"));
        g.check(m.open() == QStringList { QStringLiteral("mv2"), QStringLiteral("mv1") } && number && number->isVisible()
                && number->property("text").toString() == QStringLiteral("2") && !g.hasRow(one) && !g.hasRow(two)
                && tabs->activeTabId() == rest && addresses() == pages,
            QStringLiteral("14.both-are-in-the-number-and-the-list-and-nothing-is-copied"), joined(m.open()) + QStringLiteral(" | ") + joined(g.rows()));
        if (wantsPictures() && m.openList(g.window)) {
            picture(g.window, "two-moved-tabs");
            QMetaObject::invokeMethod(m.list(g.window), "close");
            Gate::pumpMs(200);
        }

        QStringList brought;
        for (MovedPage* const p : { &first, &second, &first }) {
            g.window->requestActivate();
            Gate::pumpMs(100);
            bool const clicked = m.openList(g.window) && Minis::click(g.window, m.rowName(p->page));
            Gate::pumpMs(400);
            if (clicked && p->window() && QApplication::focusWindow() == p->window() && m.open().value(0) == p->page)
                brought << p->page;
        }
        move(two); // the menu again, on a tab that is out already
        g.check(brought.size() == 3 && first.window() == w1 && second.window() == w2 && m.windows().size() == 2
                && QApplication::focusWindow() == w2 && first.livesIn(w1) && second.livesIn(w2) && draft.kept(),
            QStringLiteral("14.the-list-brings-either-one-as-it-was"), joined(brought) + QStringLiteral(" | ") + draft.toString());

        // What a crash or a quit right now would leave.
        TabManager next;
        bool const restored = next.restoreSessionFromJson(tabs->serializeSessionToJson(), /*deferAllTabs=*/true);
        QStringList after;
        bool visible = true;
        for (TabEntry const& tab : next.tabs()) {
            after << tab.url.section(QStringLiteral("id="), -1);
            visible = visible && next.isTabVisibleInSidebar(tab.id);
        }
        g.check(m.windows().size() == 2 && restored && after == pages && visible && next.miniRavelCount() == 0,
            QStringLiteral("14.a-restart-has-both-in-their-own-spots"), joined(after));

        // Back into the sidebar, in either order.
        QStringList withoutTwo = rows;
        withoutTwo.removeIf([&](QString const& key) { return key.section(QLatin1Char(':'), -1) == QString::number(two); });
        first.openAsTab();
        bool const oneLeft = windowCount(1);
        g.check(oneLeft && first.livesIn(g.window) && second.livesIn(w2) && g.rows() == withoutTwo && tabs->activeTabId() == one,
            QStringLiteral("14.the-first-returns-to-its-spot-and-the-second-stays"), joined(g.rows()) + QStringLiteral(" want ") + joined(withoutTwo));
        move(one);
        g.check(first.window() && first.window() != w2 && first.livesIn(first.window()) && second.livesIn(w2) && m.windows().size() == 2,
            QStringLiteral("14.the-first-goes-out-again-beside-the-second"));
        second.openAsTab();
        g.menuOpenInMini(two); // while its window still eases out
        Gate::waitUntil([&]() { return m.windowOf(two) != nullptr; }, 2000);
        Gate::pumpMs(500);
        g.check(second.window() && second.window() != first.window() && m.windows().size() == 2
                && second.livesIn(second.window()) && first.livesIn(first.window()),
            QStringLiteral("14.a-tab-that-goes-out-again-at-once-has-one-window"), joined(m.open()));
        second.openAsTab();
        bool const otherLeft = windowCount(1);
        g.check(otherLeft && second.livesIn(g.window) && first.livesIn(first.window()) && g.hasRow(two) && !g.hasRow(one) && draft.kept(),
            QStringLiteral("14.the-second-returns-and-the-first-stays"), draft.toString());
        first.openAsTab();
        g.check(noWindowLeft() && first.livesIn(g.window) && g.rows() == rows && addresses() == pages && tabs->miniRavelCount() == 0,
            QStringLiteral("14.both-are-back-in-order-and-no-window-is-left"), joined(g.rows()) + QStringLiteral(" want ") + joined(rows));

        move(one);
        move(two);
        bool const out = m.windows().size() == 2;
        int const batch = tabs->closeMiniRavels({ one, two });
        bool const closed = batch && noWindowLeft() && tabs->tabs().size() == pages.size() - 2;
        tabs->undoCloseMiniRavels(batch);
        g.check(out && closed && addresses() == pages, QStringLiteral("14.undo-of-close-all-puts-both-back-in-place"), joined(addresses()));
        m.reset();
        closePages({ QStringLiteral("mv1"), QStringLiteral("mv2"), QStringLiteral("mv3") });
    }

    // Two tabs with the same address are two tabs, and a page may ask before its own window closes.
    void twins()
    {
        QString const page = QStringLiteral("twin");
        auto openAsking = [&]() {
            int const tab = open(page, QStringLiteral("ask"));
            Gate::waitUntil([&]() { return Gate::state(tabs->webViewForTab(tab)).value(QStringLiteral("playing")).toBool(); }, 4000);
            return tab;
        };
        int const one = openAsking();
        int const two = openAsking();
        int const rest = open(QStringLiteral("mv3"));
        auto write = [&](int tab, char const* text) {
            Gate::js(tabs->webViewForTab(tab), QStringLiteral("document.getElementById('t').value='%1'").arg(QLatin1String(text)));
        };
        write(one, "left");
        write(two, "right");
        MovedPage first(m, one, page);
        MovedPage second(m, two, page);
        QStringList const rows = g.rows();
        move(one);
        move(two);
        bool const apart = m.windows().size() == 2 && first.window() && second.window() && first.window() != second.window();
        move(one);
        g.check(apart && m.windows().size() == 2 && QApplication::focusWindow() == first.window() && first.livesIn(first.window())
                && second.livesIn(second.window()) && first.before.value(QStringLiteral("text")) == QStringLiteral("left")
                && second.before.value(QStringLiteral("text")) == QStringLiteral("right"),
            QStringLiteral("14.two-tabs-with-one-address-stay-apart"), QString::number(m.windows().size()));

        // Clicked, so that it may ask. The second's window closes, the first's stays.
        auto* const w = second.window();
        if (auto* const v = m.viewIn(w)) {
            for (int i = 0; i < 6 && Gate::js(v, QStringLiteral("String(window.__clicks)")).remove(QLatin1Char('"')).toInt() < 1; ++i) {
                v->sendSyntheticClickForTesting(300, 400, Qt::LeftButton, Qt::NoModifier);
                Gate::pumpMs(150);
            }
        }
        auto* const bar = w ? w->findChild<QQuickItem*>(QStringLiteral("peekBeforeUnloadBar")) : nullptr;
        auto close = [&](char const* answer) {
            if (!bar)
                return false;
            QMetaObject::invokeMethod(w, "dismissPeek");
            bool const asked = Gate::waitUntil([&]() { return bar->isVisible(); }, 5000);
            if (asked)
                QMetaObject::invokeMethod(bar, answer);
            Gate::pumpMs(300);
            return asked;
        };
        bool const stays = close("denyClicked") && second.window() == w && m.windows().size() == 2;
        bool const closes = stays && close("allowClicked") && Gate::waitUntil([&]() { return !tabs->tabById(two); }, 6000) && windowCount(1);
        g.check(stays && closes && first.livesIn(first.window()), QStringLiteral("14.each-window-asks-for-its-own-page"),
            QStringLiteral("stays=%1 closes=%2").arg(stays).arg(closes));
        int const again = tabs->reopenLastClosedTab();
        first.openAsTab();
        bool const gone = noWindowLeft();
        QStringList want = rows;
        want.replaceInStrings(QRegularExpression(QStringLiteral(":%1$").arg(two)), QStringLiteral(":%1").arg(again));
        g.check(again > 0 && gone && g.rows() == want, QStringLiteral("14.a-closed-one-reopens-in-its-spot"),
            joined(g.rows()) + QStringLiteral(" want ") + joined(want));
        Q_UNUSED(rest);
        m.reset();
        closePages({ page, QStringLiteral("mv3") });
    }

    // A pinned tab, an Essential and two tabs of a folder, all out at once.
    void savedSpots()
    {
        QString const folder = tabs->createGroup(QStringLiteral("Trip"), false, QColor(), QString());
        std::vector<MovedPage> kids;
        for (QString const& page : { QStringLiteral("fk1"), QStringLiteral("fk2") }) {
            int const tab = tabs->createTabInGroup(folder, g.server.url(page, QStringLiteral("quiet")), true);
            Gate::waitUntil([&]() { return tabs->webViewForTab(tab) != nullptr; }, 3000);
            g.ready(tabs->webViewForTab(tab), page);
            kids.emplace_back(m, tab, page);
        }
        tabs->setGroupExpanded(folder, true);
        int const pin = open(QStringLiteral("pinned"));
        int const essential = open(QStringLiteral("essential"));
        int const rest = open(QStringLiteral("mv3"));
        tabs->setTabPinned(pin, true);
        tabs->setTabEssential(essential, true);
        Gate::pumpMs(200);
        MovedPage pinned(m, pin, QStringLiteral("pinned"));
        MovedPage tile(m, essential, QStringLiteral("essential"));
        for (MovedPage& kid : kids)
            kid.note(); // now that they are behind another tab
        QStringList const rows = g.rows();
        for (int const tab : { pin, essential, kids[0].tab, kids[1].tab })
            move(tab);
        bool alive = m.windows().size() == 4;
        for (MovedPage* const p : { &pinned, &tile, &kids[0], &kids[1] })
            alive = p->livesIn(p->window()) && alive;
        g.check(alive && g.hasRow(pin) && tabs->tabById(essential)->isEssential && !g.hasRow(kids[0].tab) && !g.hasRow(kids[1].tab),
            QStringLiteral("14.pinned-essential-and-folder-tabs-out-together"),
            QStringLiteral("windows %1 | ").arg(m.windows().size()) + joined(g.rows()));

        kids[1].openAsTab();
        kids[0].openAsTab();
        windowCount(2);
        bool const kidsHome = kids[0].livesIn(g.window) && g.rows() == rows && tabs->tabById(kids[1].tab)->groupId == folder;
        tabs->activateTab(pin); // a click on its row
        windowCount(1);
        bool const pinHome = pinned.livesIn(g.window) && tabs->isTabPinned(pin) && tile.livesIn(tile.window());
        if (auto* const w = tile.window())
            QMetaObject::invokeMethod(w, "dismissPeek"); // closing keeps a saved spot's page
        bool const gone = noWindowLeft();
        auto* const kept = tabs->webViewForTab(essential);
        g.check(kidsHome && pinHome && gone && kept && kept->hasLivePage() && static_cast<quint64>(kept->engineViewId()) == tile.engineId
                && tabs->tabById(essential)->isEssential && g.rows() == rows,
            QStringLiteral("14.each-goes-back-to-its-own-place"),
            QStringLiteral("folder=%1 pinned=%2 closed=%3 | ").arg(kidsHome).arg(pinHome).arg(gone) + joined(g.rows()) + QStringLiteral(" want ") + joined(rows));

        // Pinning the folder shows its tabs' rows again, so their pages come back to them.
        tabs->activateTab(rest);
        move(kids[0].tab);
        move(kids[1].tab);
        bool const outAgain = m.windows().size() == 2;
        tabs->setGroupPinned(folder, true);
        g.check(outAgain && noWindowLeft() && g.hasRow(kids[0].tab) && g.hasRow(kids[1].tab) && tabs->miniRavelCount() == 0
                && tabs->webViewForTab(kids[0].tab) && tabs->webViewForTab(kids[0].tab)->hasLivePage(),
            QStringLiteral("14.pinning-a-folder-brings-all-its-tabs-back"), joined(g.rows()));
        tabs->setGroupPinned(folder, false);
        Gate::pumpMs(100);

        // Closing the folder leaves the pages that are out in Mini Ravel.
        for (MovedPage& kid : kids)
            kid.note();
        move(kids[0].tab);
        move(kids[1].tab);
        tabs->closeGroup(folder);
        Gate::pumpMs(300);
        g.check(m.windows().size() == 2 && tabs->tabById(kids[0].tab) && tabs->tabById(kids[1].tab)
                && kids[0].livesIn(kids[0].window()) && kids[1].livesIn(kids[1].window()),
            QStringLiteral("14.closing-a-folder-keeps-each-page-that-is-out"), joined(m.open()));
        m.reset();
        tabs->setTabEssential(essential, false);
        tabs->setTabPinned(pin, false);
        closePages({ QStringLiteral("fk1"), QStringLiteral("fk2"), QStringLiteral("pinned"), QStringLiteral("essential"), QStringLiteral("mv3") });
    }

    // Tabs of two Spaces with different logins.
    void spaces()
    {
        QString const home = tabs->currentWorkspaceId();
        QString const box = tabs->createWorkspace(QStringLiteral("Moves Box"), QString(), QColor(QStringLiteral("#F7768E")));
        RavelConfig::instance()->setSpaceLoginsMode(box, QStringLiteral("sandboxed"));
        Gate::pumpMs(200);
        tabs->switchWorkspace(home);
        MovedPage mine(m, open(QStringLiteral("mine")), QStringLiteral("mine"));
        move(mine.tab);
        tabs->switchWorkspace(box);
        MovedPage boxed(m, open(QStringLiteral("boxed")), QStringLiteral("boxed"));
        move(boxed.tab);
        tabs->switchWorkspace(home);
        Gate::pumpMs(200);
        auto isPrivate = [&](MovedPage const& p) { return tabs->webViewForTab(p.tab) && tabs->webViewForTab(p.tab)->isPageViewPrivate(); };
        auto belongs = [&](MovedPage const& p, QString const& space, bool own) {
            auto* const w = p.window();
            return w && p.livesIn(w) && isPrivate(p) == own && w->property("resolvedSpaceId").toString() == space
                && w->property("peekPrivateSession").toBool() == own && m.row(p.page).value(QStringLiteral("workspaceId")).toString() == space
                && m.row(p.page).value(QStringLiteral("ownLogins")).toBool() == own;
        };
        g.check(m.windows().size() == 2 && belongs(mine, home, false) && belongs(boxed, box, true),
            QStringLiteral("14.each-keeps-its-own-space-and-logins"), joined(m.open()));
        int const essential = open(QStringLiteral("essential-source"));
        tabs->setTabEssential(essential, true);
        tabs->activateTab(essential);
        QVariant created;
        bool const routed = QMetaObject::invokeMethod(g.window, "openUrlFromPeekInMainWindow", Q_RETURN_ARG(QVariant, created),
            Q_ARG(QVariant, g.server.url(QStringLiteral("boxed-child"), QStringLiteral("quiet"))), Q_ARG(QVariant, box));
        g.check(routed && created.toInt() > 0 && tabs->workspaceIdForTab(created.toInt()) == box
                && tabs->isTabInSandboxedSpace(created.toInt()),
            QStringLiteral("14.sandboxed-link-stays-in-its-space-with-an-essential-in-front"));
        if (created.toInt() > 0)
            tabs->closeTab(created.toInt());
        tabs->setTabEssential(essential, false);
        tabs->closeTab(essential);
        boxed.openAsTab();
        windowCount(1);
        g.check(tabs->currentWorkspaceId() == box && tabs->activeTabId() == boxed.tab && boxed.livesIn(g.window) && isPrivate(boxed)
                && belongs(mine, home, false),
            QStringLiteral("14.one-goes-back-to-its-own-space-and-the-other-stays"));
        tabs->switchWorkspace(home);
        m.reset();
        tabs->deleteWorkspace(box);
        closePages({ QStringLiteral("mine"), QStringLiteral("boxed") });
    }

    // Links from other apps, a link clicked in Ravel and moved tabs, together and up to the limit.
    void mixedAndLimit()
    {
        QString const home = tabs->currentWorkspaceId();
        m.link(QStringLiteral("app"));
        m.linkInRavel(QStringLiteral("inner")); // nothing typed in it, so nothing but its window protects it
        QPointer<RavelWebViewItem> const inner = m.view(QStringLiteral("inner"));
        auto const innerId = inner ? static_cast<quint64>(inner->engineViewId()) : 0;
        int const first = open(QStringLiteral("mv1"));
        int const second = open(QStringLiteral("mv2"));
        tabs->activateTab(first);
        MovedPage one(m, first, QStringLiteral("mv1"));
        MovedPage two(m, second, QStringLiteral("mv2"));
        move(one.tab);
        move(two.tab);
        m.link(QStringLiteral("app2"));
        auto* const now = m.view(QStringLiteral("inner"));
        g.check(m.windows().size() == 5 && m.open().size() == 5 && one.livesIn(one.window()) && two.livesIn(two.window())
                && now && now == inner && static_cast<quint64>(now->engineViewId()) == innerId && g.server.loads(QStringLiteral("inner")) == 1
                && m.view(QStringLiteral("app")) && m.view(QStringLiteral("app2")) && g.server.loads(QStringLiteral("app")) == 1,
            QStringLiteral("14.links-and-moved-tabs-stay-open-together"), joined(m.open()));
        m.reset();
        closePages({ QStringLiteral("mv1"), QStringLiteral("mv2") });

        // Two moved tabs and ten links are twelve.
        QList<int> ids;
        for (int i = 1; i <= 5; ++i)
            ids << open(QStringLiteral("mv%1").arg(i));
        int const rest = ids[4];
        MovedPage old(m, ids[0], QStringLiteral("mv1"));
        MovedPage kept(m, ids[1], QStringLiteral("mv2"));
        MovedPage more(m, ids[2], QStringLiteral("mv3"));
        MovedPage last(m, ids[3], QStringLiteral("mv4"));
        QStringList const rows = g.rows();
        move(old.tab); // in the first window, and the one used longest ago
        move(kept.tab);
        QList<int> links;
        for (int i = 0; i < 10; ++i)
            links << tabs->openMiniRavelLink(g.server.url(QStringLiteral("cap-%1").arg(i), QStringLiteral("quiet")), home, false, false);
        bool const full = tabs->miniRavelCount() == 12;
        move(more.tab);
        QString const said = Minis::toastIn(more.window(), QStringLiteral("miniRavelNotice"));
        g.check(full && tabs->miniRavelCount() == 12 && !tabs->isTabInMiniRavel(old.tab) && g.hasRow(old.tab)
                && tabs->webViewForTab(old.tab) && static_cast<quint64>(tabs->webViewForTab(old.tab)->engineViewId()) == old.engineId
                && more.window() && more.livesIn(more.window()) && kept.livesIn(kept.window()) && m.windows().size() == 2
                && tabs->activeTabId() == rest && said.startsWith(QStringLiteral("12 is the most at once")) && said.contains(QStringLiteral("Page mv1")),
            QStringLiteral("14.one-more-tab-sends-the-least-used-page-home"), said + QStringLiteral(" | ") + joined(m.open()));
        links << kept.tab << more.tab;
        for (int const id : std::as_const(links))
            tabs->setTabAudibleForTesting(id, true);
        g.window->requestActivate();
        Gate::pumpMs(100);
        g.menuOpenInMini(last.tab);
        Gate::pumpMs(500);
        g.check(tabs->miniRavelCount() == 12 && !tabs->isTabInMiniRavel(last.tab) && g.hasRow(last.tab) && m.windows().size() == 2
                && g.window->findChildren<QQuickWindow*>(QStringLiteral("miniRavelWindow")).size() <= 2
                && more.livesIn(more.window()) && kept.livesIn(kept.window()),
            QStringLiteral("14.with-all-twelve-in-use-the-tab-stays-in-the-sidebar"), joined(m.open()));
        for (int const id : std::as_const(links))
            tabs->setTabAudibleForTesting(id, false);
        kept.openAsTab();
        more.openAsTab();
        windowCount(0);
        g.check(g.rows() == rows, QStringLiteral("14.and-the-sidebar-is-as-it-was"), joined(g.rows()) + QStringLiteral(" want ") + joined(rows));
        m.reset();
        closePages({ QStringLiteral("mv1"), QStringLiteral("mv2"), QStringLiteral("mv3"), QStringLiteral("mv4"), QStringLiteral("mv5") });

        // The start page is no page to keep: a tab goes into its window.
        QMetaObject::invokeMethod(g.window, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
        Gate::pumpMs(400);
        bool const start = Minis::find(g.mini->contentItem(), QStringLiteral("peekStartPage")) != nullptr;
        MovedPage guest(m, open(QStringLiteral("mv1")), QStringLiteral("mv1"));
        move(guest.tab);
        g.check(start && guest.window() == g.mini && m.windows().size() == 1 && guest.livesIn(g.mini)
                && !Minis::find(g.mini->contentItem(), QStringLiteral("peekStartPage")),
            QStringLiteral("14.a-tab-takes-the-place-of-the-start-page"));
        m.reset();
        closePages({ QStringLiteral("mv1") });
    }
};

void movesCase(Minis& m)
{
    Moves moves { m };
    moves.twoTabs();
    moves.twins();
    moves.savedSpots();
    moves.spaces();
    moves.mixedAndLimit();
}

// 13: a link the site sends on to another address still means the page it opened.
void redirectCase(Minis& m)
{
    Gate& g = m.g;
    QString const moved = QStringLiteral("moved");
    {
        m.link(QStringLiteral("from-app"), moved);
        Draft const draft(m, QStringLiteral("from-app"));
        auto* const w = m.window(draft.page);
        m.link(draft.page, moved);
        Gate::pumpMs(600);
        g.check(draft.kept() && m.windows().size() == 1 && m.window(draft.page) == w,
            QStringLiteral("13.R1-the-same-link-from-another-app-brings-its-window"), draft.toString());
        m.reset();
    }

    QString const page = QStringLiteral("in-ravel");
    m.linkInRavel(page, moved);
    Draft const draft(m, page);
    QString const home = g.tabs->currentWorkspaceId();
    QString const link = g.server.url(page, moved);
    g.window->requestActivate();
    Gate::pumpMs(100);
    m.linkInRavel(page, moved);
    Gate::pumpMs(600);
    g.check(draft.kept() && m.windows().size() == 1 && m.window(page) == g.mini && QApplication::focusWindow() == g.mini,
        QStringLiteral("13.R2-the-same-link-in-ravel-brings-its-window"), draft.toString());
    // The same link from another app or Space, and another link to the same site.
    QString const other = g.tabs->createWorkspace(QStringLiteral("Redirect Other"), QString(), QColor(QStringLiteral("#F7768E")));
    g.check(g.tabs->miniRavelWithAddress(link, home, false) == 0 && g.tabs->miniRavelWithAddress(link, other, false) < 0
            && g.tabs->miniRavelWithAddress(link, home, true) < 0
            && g.tabs->miniRavelWithAddress(g.server.url(QStringLiteral("in-ravel2"), moved), home, false) < 0,
        QStringLiteral("13.only-that-link-in-that-space-with-those-logins"));
    g.tabs->deleteWorkspace(other);
    m.linkInRavel(QStringLiteral("in-ravel2"), moved);
    g.check(draft.kept() && m.windows().size() == 2 && m.window(QStringLiteral("in-ravel2")) != g.mini,
        QStringLiteral("13.another-link-has-its-own-window"), draft.toString());

    // Out of sight the page becomes a tab. The link still finds it.
    QMetaObject::invokeMethod(g.mini, "noteSight", Q_ARG(QVariant, false));
    int const asTab = m.id(page);
    m.linkInRavel(page, moved);
    Gate::pumpMs(400);
    g.check(asTab > 0 && draft.kept() && m.windows().size() == 2 && g.tabs->miniRavelWithAddress(link, home, false) == asTab,
        QStringLiteral("13.found-after-the-page-became-a-tab"), draft.toString());
    m.reset();
    g.check(g.tabs->miniRavelWithAddress(link, home, false) < 0, QStringLiteral("13.not-found-once-closed"));

    // The person types another address: the link no longer means this page, whether or not the new one is up yet.
    QString const left = QStringLiteral("left");
    QString const leftLink = g.server.url(left, moved);
    m.linkInRavel(left, moved);
    bool const before = g.tabs->miniRavelWithAddress(leftLink, home, false) == 0;
    QMetaObject::invokeMethod(g.mini, "navigateTo", Q_ARG(QVariant, g.server.url(QStringLiteral("elsewhere"), QStringLiteral("quiet"))));
    bool const atOnce = g.tabs->miniRavelWithAddress(leftLink, home, false) < 0;
    bool const there = Gate::waitUntil([&]() { return m.view(QStringLiteral("elsewhere")) != nullptr; }, 3000)
        && g.ready(m.view(QStringLiteral("elsewhere")), QStringLiteral("elsewhere"));
    m.linkInRavel(left, moved);
    g.check(before && atOnce && there && g.server.loads(left) == 2 && m.windows().size() == 2 && m.window(QStringLiteral("elsewhere")) == g.mini,
        QStringLiteral("13.not-found-after-going-somewhere-else"),
        QStringLiteral("before=%1 at once=%2 there=%3 loads %4 list=[%5]").arg(before).arg(atOnce).arg(there).arg(g.server.loads(left)).arg(joined(m.open())));
    m.reset();
}

void undoCase(Minis& m)
{
    auto& g = m.g;
    auto* tabs = g.tabs;
    auto const space = tabs->currentWorkspaceId();
    auto add = [&](QString const& name) {
        return tabs->openMiniRavelLink(g.server.url(name, QStringLiteral("quiet")), space, false, false);
    };
    int const first = tabs->closeMiniRavels({ add(QStringLiteral("old")) });
    int const newest = tabs->closeMiniRavels({ add(QStringLiteral("app#one")), add(QStringLiteral("app#two")) });
    tabs->undoCloseMiniRavels(first);
    g.check(first && newest && m.rows().isEmpty(), QStringLiteral("6.stale-undo-never-reopens-another-batch"));
    tabs->undoCloseMiniRavels(newest);
    g.check(m.id(QStringLiteral("app#one")) > 0 && m.id(QStringLiteral("app#two")) > 0,
        QStringLiteral("6.undo-keeps-both-hash-routes"), joined(m.open()));
    m.reset();

    int const pin = g.openTab(QStringLiteral("pin"), {}, QStringLiteral("quiet"));
    tabs->setTabPinned(pin, true);
    bool const hosted = tabs->hostTabInMiniRavel(pin);
    int const batch = tabs->closeMiniRavels({ pin });
    g.check(hosted && !batch && tabs->isTabPinned(pin) && !tabs->isTabInMiniRavel(pin), QStringLiteral("6.no-undo-for-returned-pin"));
    tabs->setTabPinned(pin, false);
    tabs->closeTab(pin);
    Gate::pumpMs(250);

    QList<int> group;
    for (int i = 0; i < 12; ++i)
        group.append(add(QStringLiteral("restore-%1").arg(i)));
    int const all = tabs->closeMiniRavels(group);
    int const later = add(QStringLiteral("later"));
    qsizetype const before = tabs->tabs().size();
    tabs->undoCloseMiniRavels(all);
    g.check(tabs->miniRavelCount() == 12 && tabs->isTabInMiniRavel(later) && tabs->tabs().size() == before + 12,
        QStringLiteral("7.undo-keeps-all-pages-and-at-most-twelve-minis"));
    m.reset();
    for (auto const& tab : tabs->tabs()) {
        if (tab.url.contains(QStringLiteral("id=restore-"))) {
            tabs->closeTab(tab.id);
            break;
        }
    }
}

// 7: at most 12.
void limitCase(Minis& m)
{
    Gate& g = m.g;
    m.link(QStringLiteral("n0"), QStringLiteral("ask"));
    m.touch(QStringLiteral("n0")); // the oldest has text, so the next one goes
    for (int i = 1; i < 12; ++i)
        m.link(QStringLiteral("n%1").arg(i));
    qsizetype const atLimit = m.open().size();
    int const second = m.id(QStringLiteral("n1"));
    auto const engineId = m.view(QStringLiteral("n1")) ? static_cast<quint64>(m.view(QStringLiteral("n1"))->engineViewId()) : 0;
    m.link(QStringLiteral("n12"));
    Gate::waitUntil([&]() { return m.windows().size() == 12; }, 3000);
    picture(m.window(QStringLiteral("n12")), "limit-message");
    if (wantsPictures() && m.openList(g.window)) {
        picture(g.window, "list-with-12");
        QMetaObject::invokeMethod(m.list(g.window), "close");
        Gate::pumpMs(200);
    }
    QString const said = Minis::toastIn(m.window(QStringLiteral("n12")), QStringLiteral("miniRavelNotice"));
    g.check(atLimit == 12 && m.open().size() == 12 && m.windows().size() == 12 && m.open().contains(QStringLiteral("n0"))
            && !m.open().contains(QStringLiteral("n1")) && g.hasRow(second) && g.tabs->webViewForTab(second)
            && static_cast<quint64>(g.tabs->webViewForTab(second)->engineViewId()) == engineId,
        QStringLiteral("7.one-more-turns-the-least-used-into-a-tab-and-never-one-with-text"), joined(m.open()));
    g.check(said.startsWith(QStringLiteral("12 is the most at once")) && said.contains(QStringLiteral("Page n1")),
        QStringLiteral("7.it-says-so"), said);
    QList<int> protectedIds;
    for (auto const& row : m.rows()) {
        int const id = row.toMap().value(QStringLiteral("id")).toInt();
        protectedIds.append(id);
        g.tabs->setTabAudibleForTesting(id, true);
    }
    QString const extra = g.server.url(QStringLiteral("extra"));
    QMetaObject::invokeMethod(g.window, "openLinkInMiniRavel", Q_ARG(QVariant, extra));
    QMetaObject::invokeMethod(g.window, "openPeekWindow", Q_ARG(QVariant, extra), Q_ARG(QVariant, false));
    g.check(!g.tabs->hostTabInMiniRavel(second) && m.open().size() == 12 && m.windows().size() == 12
            && !m.open().contains(QStringLiteral("extra")) && g.hasRow(second),
        QStringLiteral("7.full-busy-list-protects-pages-on-external-internal-and-move"));
    for (int id : protectedIds)
        g.tabs->setTabAudibleForTesting(id, false);
    g.check(g.tabs->hostTabInMiniRavel(second) && g.tabs->miniRavelCount() == 12,
        QStringLiteral("7.moving-a-tab-uses-the-same-limit"));
    g.tabs->returnMiniRavelTabQuietly();
    m.reset();
    if (second >= 0)
        g.tabs->closeTab(second);
}

// 8: out of sight, it sleeps by the rules tabs have.
void sleepCase(Minis& m)
{
    Gate& g = m.g;
    auto* const lifecycle = TabLifecycleManager::instance();
    m.link(QStringLiteral("nap"));
    int const tab = m.id(QStringLiteral("nap"));
    bool const awakeInSight = tab > 0 && lifecycle->isTabExempt(tab, false) && !lifecycle->sleepTabNow(tab);
    auto sight = [](QQuickWindow* w, bool in) {
        if (w)
            QMetaObject::invokeMethod(w, "noteSight", Q_ARG(QVariant, in));
    };
    auto* const w = m.window(QStringLiteral("nap"));
    sight(w, false);
    bool const maySleep = tab > 0 && !lifecycle->isTabExempt(tab, false);
    lifecycle->discardTabNow(tab);
    bool const asleep = Gate::waitUntil([&]() { return m.row(QStringLiteral("nap")).value(QStringLiteral("asleep")).toBool(); }, 5000);
    g.check(awakeInSight && maySleep && asleep, QStringLiteral("8.sleeps-only-out-of-sight"),
        QStringLiteral("awake=%1 may=%2 asleep=%3").arg(awakeInSight).arg(maySleep).arg(asleep));
    sight(w, true);
    bool const woke = Gate::waitUntil([&]() { return m.view(QStringLiteral("nap")) && g.server.loads(QStringLiteral("nap")) == 2; }, 6000)
        && g.ready(m.view(QStringLiteral("nap")), QStringLiteral("nap"));
    g.check(asleep && woke, QStringLiteral("8.wakes-in-its-window-when-seen"), QString::number(g.server.loads(QStringLiteral("nap"))));

    // The page a link in Ravel opened is not a tab; out of sight it becomes one, so it can sleep too.
    m.linkInRavel(QStringLiteral("own"));
    auto* const view = m.view(QStringLiteral("own"));
    auto const engineId = view ? static_cast<quint64>(view->engineViewId()) : 0;
    sight(g.mini, false);
    Gate::pumpMs(200);
    auto* const now = m.view(QStringLiteral("own"));
    int const own = m.id(QStringLiteral("own"));
    g.check(own > 0 && !lifecycle->isTabExempt(own, false) && now && static_cast<quint64>(now->engineViewId()) == engineId && g.server.loads(QStringLiteral("own")) == 1
            && m.window(QStringLiteral("own")) == g.mini,
        QStringLiteral("8.a-page-opened-from-ravel-can-sleep-too"));
    m.reset();
}

// 9: what a restart brings back.
void restartCase(Minis& m)
{
    Gate& g = m.g;
    QString const home = g.tabs->currentWorkspaceId();
    QString const box = g.tabs->createWorkspace(QStringLiteral("Test Box"), QString(), QColor(QStringLiteral("#F7768E")));
    RavelConfig::instance()->setSpaceLoginsMode(box, QStringLiteral("sandboxed"));
    g.tabs->switchWorkspace(box);
    m.link(QStringLiteral("a"));
    auto const handoff = m.row(QStringLiteral("a"));
    g.check(!handoff.value("ownLogins").toBool() && handoff.value("workspaceId").toString() == g.tabs->defaultSharedWorkspaceId(),
        QStringLiteral("9.links-from-other-apps-use-shared-logins"));
    g.tabs->openMiniRavelLink(g.server.url(QStringLiteral("secret"), QStringLiteral("quiet")), box, true, true);
    bool const boxed = m.row(QStringLiteral("secret")).value(QStringLiteral("ownLogins")).toBool();
    g.tabs->switchWorkspace(home);
    m.linkInRavel(QStringLiteral("own"));
    QMetaObject::invokeMethod(g.tabs, "keepMiniRavelPageForRestart");
    QByteArray const saved = QJsonDocument(g.tabs->serializeSessionToJson()).toJson();
    TabManager next;
    bool const restored = next.restoreSessionFromJson(QJsonDocument::fromJson(saved).object(), /*deferAllTabs=*/true);
    Gate::pumpMs(50);
    QStringList back;
    bool allAsleep = true;
    for (QVariant const& row : next.property("miniRavels").toList()) {
        back << row.toMap().value(QStringLiteral("url")).toString().section(QStringLiteral("id="), -1);
        allAsleep = allAsleep && row.toMap().value(QStringLiteral("asleep")).toBool();
    }
    back.sort();
    g.check(restored && back == QStringList { QStringLiteral("a"), QStringLiteral("own") } && allAsleep,
        QStringLiteral("9.come-back-as-sleeping-rows"), joined(back));
    g.check(boxed && !saved.contains("secret"), QStringLiteral("9.sandboxed-pages-do-not"));
    auto damaged = QJsonDocument::fromJson(saved).object();
    auto entries = damaged.value(QStringLiteral("tabs")).toArray();
    int const originalCount = entries.size();
    for (int i = 0; i < 15; ++i) {
        entries.append(QJsonObject { { QStringLiteral("id"), 8000 + i }, { QStringLiteral("workspaceId"), i == 0 ? box : home },
            { QStringLiteral("url"), g.server.url(QStringLiteral("damaged-%1").arg(i)) }, { QStringLiteral("miniRavel"), true } });
    }
    damaged.insert(QStringLiteral("tabs"), entries);
    TabManager repaired;
    g.check(repaired.restoreSessionFromJson(damaged, true) && repaired.miniRavelCount() == 12
            && repaired.tabs().size() == originalCount + 15 && !repaired.isTabInMiniRavel(8000),
        QStringLiteral("9.restore-keeps-excess-and-sandboxed-pages-out-of-the-list"));
    if (qEnvironmentVariableIsSet("RAVEL_MINI_RAVELS_SESSION")) { // for opening with an older Ravel
        QFile out(qEnvironmentVariable("RAVEL_MINI_RAVELS_SESSION"));
        if (out.open(QIODevice::WriteOnly))
            out.write(saved);
    }
    m.reset();
    g.tabs->deleteWorkspace(box);
}

// 11: assistants get none of them, whichever window it is and whatever they ask for.
void assistantsCase(Minis& m)
{
    Gate& g = m.g;
    m.link(QStringLiteral("own1"));
    m.link(QStringLiteral("own2"));
    int const normal = g.openTab(QStringLiteral("tab"), {}, QStringLiteral("quiet"));
    QByteArray const listed = QJsonDocument(m.ask(QStringLiteral("tabs"), {})).toJson();
    bool const works = m.ask(QStringLiteral("read"), { { QStringLiteral("tab_id"), normal } }).value(QStringLiteral("status")).toString() == QStringLiteral("ok");
    g.check(works && listed.contains("id=tab") && m.open().size() == 2 && !listed.contains("id=own1\"") && !listed.contains("id=own2\""),
        QStringLiteral("11.not-in-the-list-of-tabs"));
    QStringList allowed;
    for (QString const& page : { QStringLiteral("own1"), QStringLiteral("own2") }) {
        for (char const* command : { "read", "snapshot", "screenshot", "console", "click", "fill", "type", "key", "wait", "upload", "navigate", "split", "sleep_tab", "leave_for_user", "close_tab" }) {
            QJsonObject const reply = m.ask(QString::fromLatin1(command),
                { { QStringLiteral("tab_id"), m.id(page) }, { QStringLiteral("selector"), QStringLiteral("#t") }, { QStringLiteral("text"), QStringLiteral("x") },
                    { QStringLiteral("value"), QStringLiteral("x") }, { QStringLiteral("key"), QStringLiteral("Enter") }, { QStringLiteral("url"), g.server.url(QStringLiteral("z")) },
                    { QStringLiteral("path"), QStringLiteral("/dev/null") }, { QStringLiteral("reason"), QStringLiteral("x") } });
            if (reply.isEmpty() || reply.value(QStringLiteral("status")).toString() == QStringLiteral("ok"))
                allowed << page + QLatin1Char(':') + QString::fromLatin1(command);
        }
    }
    g.check(m.open().size() == 2 && allowed.isEmpty() && g.server.loads(QStringLiteral("own1")) == 1
            && Gate::state(m.view(QStringLiteral("own1"))).value(QStringLiteral("text")).toString().isEmpty(),
        QStringLiteral("11.no-command-reaches-any-of-them"), joined(allowed));
    // Opened as a tab, it is a tab like any other.
    int const a = m.id(QStringLiteral("own1"));
    QMetaObject::invokeMethod(g.tabs, "settleMiniRavel", Q_ARG(int, a));
    Gate::pumpMs(300);
    g.check(a > 0 && m.ask(QStringLiteral("read"), { { QStringLiteral("tab_id"), a } }).value(QStringLiteral("status")).toString() == QStringLiteral("ok"),
        QStringLiteral("11.as-a-tab-the-space-decides-again"));
    m.reset();
    g.tabs->closeTab(normal);
    if (a > 0)
        g.tabs->closeTab(a);
}

// Closing a window frees its page and the window.
void leakCase(Minis& m)
{
    Gate& g = m.g;
    auto count = [&]() { return std::array<qsizetype, 4> { Minis::pageProcesses(), RavelWebViewRegistry::instance()->views().size(),
        g.window->findChildren<QQuickWindow*>().size(), g.tabs->tabs().size() }; };
    m.link(QStringLiteral("warm"));
    m.reset();
    Gate::pumpMs(1500);
    auto const before = count();
    int opened = 0;
    qsizetype most = 0;
    for (int i = 0; i < 50; ++i) {
        QString const page = QStringLiteral("leak%1").arg(i);
        m.link(page);
        opened += m.id(page) > 0 ? 1 : 0;
        if (auto* w = m.window(page))
            QMetaObject::invokeMethod(w, "dismissPeek");
        Gate::waitUntil([&]() { return m.windows().isEmpty(); }, 3000);
        most = std::max<qsizetype>(most, Minis::pageProcesses());
    }
    auto after = count();
    Gate::waitUntil([&]() { after = count(); return after[0] <= before[0]; }, 8000);
    g.check(opened == 50 && after[0] <= before[0] && after[1] == before[1] && after[2] == before[2] && after[3] == before[3],
        QStringLiteral("12.fifty-opened-and-closed-leave-nothing"),
        QStringLiteral("opened %1; page processes %2 -> %3 (most %4), views %5 -> %6, windows %7 -> %8, tabs %9 -> %10")
            .arg(opened).arg(before[0]).arg(after[0]).arg(most).arg(before[1]).arg(after[1]).arg(before[2]).arg(after[2]).arg(before[3]).arg(after[3]));
}

void desktopCases(Gate& g)
{
    Desktop const desk;
    Gate::waitUntil([&]() { return g.window->isExposed(); }, 5000);
    int const tab = g.openTab(QStringLiteral("t1"));
    g.menuOpenInMini(tab);
    comesHereAlive(g, desk, QStringLiteral("a-tab-shown-there"), g.miniView(), QStringLiteral("t1"));
    g.closeMini();
    Gate::waitUntil([&]() { return !g.mini->isVisible(); }, 3000);
    QMetaObject::invokeMethod(g.window, "openPeekWindow", Q_ARG(QVariant, g.server.url(QStringLiteral("p1"))), Q_ARG(QVariant, false));
    Gate::waitUntil([&]() { return g.miniView() != nullptr; }, 3000);
    comesHereAlive(g, desk, QStringLiteral("a-page-of-its-own"), g.miniView(), QStringLiteral("p1"));

    // Links that come in while the person is on another workspace than Ravel's window.
    Minis m { g, nullptr };
    m.reset();
    desk.goTo(QStringLiteral("2"));
    m.link(QStringLiteral("l1"));
    // The next floating window can completely cover this one. Niri then
    // stops presenting its frames even before the workspace changes.
    int const first = m.id(QStringLiteral("l1"));
    auto inSight = [&]() { return g.tabs->isMiniRavelInSight(first); };
    bool const seen = first > 0 && Gate::waitUntil([&]() {
        auto* w = m.windowOf(first);
        return w && w->isExposed() && inSight();
    }, 4000);
    m.link(QStringLiteral("l2"));
    Gate::pumpMs(600);
    auto const one = desk.find(QStringLiteral("Page l1"));
    auto const two = desk.find(QStringLiteral("Page l2"));
    auto const main = desk.find();
    g.check(one.workspace == QStringLiteral("2") && two.workspace == QStringLiteral("2") && one.floating && two.floating
            && main.workspace == QStringLiteral("1"),
        QStringLiteral("new-links-open-where-the-person-is-and-float"),
        QStringLiteral("%1; %2; main window %3").arg(one.toString(), two.toString(), main.toString()));

    desk.goTo(QStringLiteral("1"));
    bool const away = Gate::waitUntil([&]() { return !inSight(); }, 22000);
    m.link(QStringLiteral("l1")); // the same address from here
    bool const returned = Gate::waitUntil([&]() {
        auto* w = m.windowOf(first);
        return w && w->isExposed() && w->isActive() && inSight();
    }, 4000);
    auto const came = desk.find(QStringLiteral("Page l1"));
    g.check(seen && away && returned && came.focused && m.id(QStringLiteral("l1")) == first
            && came.workspace == QStringLiteral("1") && came.floating && g.server.loads(QStringLiteral("l1")) == 1
            && desk.find(QStringLiteral("Page l2")).workspace == QStringLiteral("2"),
        QStringLiteral("the-same-link-brings-that-one-and-only-that-one"),
        QStringLiteral("seen=%1 away=%2 %3").arg(seen).arg(away).arg(came.toString()));
}

void allCases(Gate& g, AgentBridgeService* bridge)
{
    auto* config = RavelConfig::instance();
    QString const home = g.tabs->currentWorkspaceId();
    config->setSpaceAutomationTrust(home, QStringLiteral("full-control"));
    config->setSpaceAutomationAllowAuth(home, true);
    config->addSpaceAutomationDomain(home, QStringLiteral("127.0.0.1"));
    config->setAutomationEnabled(true);
    g.openTab(QStringLiteral("home"), {}, QStringLiteral("quiet"));
    Minis m { g, bridge };
    struct {
        char const* name;
        void (*run)(Minis&);
    } const cases[] = { { "links", linksCase }, { "sidebar", sidebarCase }, { "elsewhere", elsewhereCase }, { "close", closeCase },
        { "file", fileCase }, { "keyboard", keyboardCase }, { "settings", settingsCase }, { "drafts", draftCase }, { "moves", movesCase },
        { "redirects", redirectCase }, { "undo", undoCase },
        { "limit", limitCase }, { "sleep", sleepCase }, { "restart", restartCase }, { "assistants", assistantsCase }, { "leak", leakCase } };
    QStringList const only = qEnvironmentVariable("RAVEL_MINI_RAVELS_ONLY").split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (auto const& c : cases)
        if (only.isEmpty() || only.contains(QString::fromLatin1(c.name)))
            c.run(m);
}

} // namespace

bool runVerifyMiniRavels(VerifyContext& ctx)
{
    auto gate = std::make_shared<Gate>();
    gate->name = "verify-mini-ravels";
    auto* warnings = ctx.qmlWarnings;
    auto* bridge = ctx.agentBridgeService;
    QObject* root = ctx.engine->rootObjects().isEmpty() ? nullptr : ctx.engine->rootObjects().first();
    gate->window = qobject_cast<QQuickWindow*>(root);
    gate->mini = root ? root->findChild<QQuickWindow*>(QStringLiteral("peekWindow")) : nullptr;
    gate->tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    if (!gate->window || !gate->mini || !gate->tabs || !gate->server.start()) {
        std::cerr << "ravel-shell: verify-mini-ravels FAILED: missing window, Mini Ravel, tabs or fixture server\n";
        return false;
    }
    QTimer::singleShot(200, ctx.app, [gate, warnings, bridge]() {
        Gate& g = *gate;
        if (qEnvironmentVariableIsSet("RAVEL_TEST_DESKTOP"))
            desktopCases(g);
        else
            allCases(g, bridge);
        g.check(warnings->isEmpty(), QStringLiteral("no-qml-warnings"), warnings->isEmpty() ? QString() : warnings->first().toString());
        std::cout << "ravel-shell: verify-mini-ravels summary: passes=" << g.passes << " failures=" << g.failures << "\n" << std::flush;
        g.server.stop();
        QCoreApplication::exit(g.failures == 0 ? 0 : 1);
    });
    return true;
}

} // namespace Ravel
