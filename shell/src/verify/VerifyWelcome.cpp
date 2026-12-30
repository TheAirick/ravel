#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "importer/BrowserImportService.h"
#include "model/TabManager.h"
#include "motion/FixedStepAnimationDriver.h"
#include "palette/PaletteProvider.h"
#include "palette/LauncherHookup.h"
#include "ribbon/RibbonItem.h"
#include "model/AgentSessionStore.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <QAccessible>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <functional>
#include <iostream>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace Ravel {

namespace {

bool until(std::function<bool()> const& done, int timeoutMs = 4000)
{
    return verifyWaitUntil(done, timeoutMs, 0, 5);
}
void wait(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

QByteArray read(QString const& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
void write(QString const& path, QByteArray const& text, bool program = false)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(text);
    f.close();
    if (program)
        f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

// Stops the check's own compositor for as long as this lives. A thread of its own lets it go on after
// 5 s whatever happens: this thread or Qt's render thread may be waiting for it.
class StoppedCompositor {
public:
    explicit StoppedCompositor(pid_t pid)
    {
        ::kill(pid, SIGSTOP);
        m_thread = std::thread([this, pid] {
            std::unique_lock lock(m_mutex);
            m_wake.wait_for(lock, std::chrono::seconds(5), [this] { return m_goOn; });
            ::kill(pid, SIGCONT);
        });
    }
    ~StoppedCompositor()
    {
        {
            std::lock_guard const lock(m_mutex);
            m_goOn = true;
        }
        m_wake.notify_one();
        m_thread.join();
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_goOn { false };
    std::thread m_thread;
};

struct Welcome {
    VerifyContext& ctx;
    QQuickWindow* window { nullptr };
    TabManager* tabs { nullptr };
    RavelConfig* config { nullptr };
    OnboardingManager* onboarding { OnboardingManager::instance() };
    BrowserImportService* import { BrowserImportService::instance() };
    QString root {};
    QString hookupLog {};
    int failed { 0 }, passed { 0 };

    void check(bool ok, QString const& name, QString detail = {})
    {
        if (!ok)
            detail += QStringLiteral(" [step %1, %2, busy '%3', problem '%4', focus %5]").arg(step()).arg(phase(), get("busy").toString(), get("problem").toString(),
                window->activeFocusItem() ? QString::fromUtf8(window->activeFocusItem()->metaObject()->className()) + u' ' + window->activeFocusItem()->objectName() : QStringLiteral("nowhere"));
        (ok ? std::cout : std::cerr) << "ravel-shell: verify-welcome [" << name.toStdString() << "] " << (ok ? "PASS" : "FAIL")
                                     << (detail.isEmpty() ? "" : " — " + detail.toStdString()) << std::endl;
        ++(ok ? passed : failed);
    }

    // ---- finding and touching things ----
    QObject* popup() const
    {
        QObject* loader = window->findChild<QObject*>(QStringLiteral("welcomeLoader"));
        return loader ? loader->property("item").value<QObject*>() : nullptr;
    }
    QVariant get(char const* name) const { return popup() ? popup()->property(name) : QVariant(); }
    int step() const { return popup() ? get("step").toInt() : -1; }
    QQuickItem* content() const { return popup() ? popup()->property("contentItem").value<QQuickItem*>() : nullptr; }
    QQuickItem* ending() const { return popup() ? popup()->property("ending").value<QQuickItem*>() : nullptr; }
    QString phase() const { return ending() ? ending()->property("phase").toString() : QStringLiteral("gone"); }
    static QQuickItem* find(QQuickItem* in, QString const& name)
    {
        return findVisualItem(in, name);
    }
    QQuickItem* item(char const* name) const
    {
        QQuickItem* found = find(content(), QString::fromUtf8(name));
        return found && found->isVisible() ? found : nullptr;
    }
    bool chosen(char const* name) const { return item(name) && item(name)->property("chosen").toBool(); }
    QString text(char const* name, char const* property = "text") const { return item(name) ? item(name)->property(property).toString() : QString(); }

    // Until what just changed is laid out and drawn, as it is before a person can react to it.
    void drawn()
    {
        bool swapped = false;
        auto const on = QObject::connect(window, &QQuickWindow::frameSwapped, window, [&] { swapped = true; }, Qt::QueuedConnection);
        window->update();
        until([&] { return swapped; }, 500);
        QObject::disconnect(on);
    }
    void press(int key, Qt::KeyboardModifiers mods = {}, QString const& typed = {})
    {
        drawn();
        QKeyEvent down(QEvent::KeyPress, key, mods, typed), up(QEvent::KeyRelease, key, mods, typed);
        QCoreApplication::sendEvent(window, &down);
        QCoreApplication::sendEvent(window, &up);
        QCoreApplication::processEvents();
    }
    void hold(int key, int times)
    {
        for (int i = 0; i < times; ++i) {
            QKeyEvent again(QEvent::KeyPress, key, {}, QString(), true);
            QCoreApplication::sendEvent(window, &again);
            wait(20);
        }
    }
    void type(QString const& words)
    {
        for (QChar const c : words)
            press(0, {}, c);
    }
    void clickAt(QPointF at)
    {
        QPointF const global = window->mapToGlobal(at);
        for (auto const type : { QEvent::MouseMove, QEvent::MouseButtonPress, QEvent::MouseButtonRelease }) {
            QMouseEvent e(type, at, at, global, type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &e);
        }
        QCoreApplication::processEvents();
    }
    // A real click in the middle of it; false when it isn't there or can't be reached.
    bool click(char const* name)
    {
        drawn();
        until([&] { return item(name) != nullptr; }, 600); // the list fades in
        QQuickItem* i = item(name);
        if (!i)
            return false;
        QPointF const at = i->mapToScene(QPointF(i->width() / 2, i->height() / 2));
        if (!QRectF(0, 0, window->width(), window->height()).contains(at))
            return false;
        clickAt(at);
        return true;
    }
    bool clickTo(char const* name, int to) { return click(name) && until([&] { return step() == to; }); }

    // ---- profiles ----
    QString configPath() const { return ctx.verifySandboxConfigPath; }
    QString statePath() const { return root + QStringLiteral("/welcome-state/onboarding.json"); }
    // The checks run inside one event, in which Qt doesn't delete what is meant to go later by itself.
    static void sweep() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }
    void closeWelcome()
    {
        onboarding->close();
        until([&] { return !popup(); });
        sweep();
    }
    // As after installing Ravel: no settings, no record, nothing brought.
    void fresh(QByteArray const& settings = {})
    {
        closeWelcome();
        while (import->undoLastImport()) { }
        for (auto const groups = tabs->groups(); auto const& g : groups) // brought before a restart
            if (g.name.startsWith(QStringLiteral("From ")))
                tabs->closeGroup(g.id);
        config->flushPendingWrites();
        QFile::remove(configPath());
        QFile::remove(statePath());
        if (!settings.isEmpty())
            write(configPath(), settings);
        config->loadFromPaths(configPath(), ctx.verifySandboxThemePath, false);
        config->setPersistenceEnabled(true);
        // These fixtures represent settings the person has already reviewed.
        // A policy written straight to disk starts disabled until that review.
        if (settings.contains("[automation]")) {
            for (auto const& request : config->localReviews()) {
                auto const review = request.toMap();
                if (review.value("group").toString() == "automation")
                    config->approveLocalChange(review.value("token").toString());
            }
        }
        onboarding->setJustFinished(false);
        onboarding->setPathsForTesting(statePath(), configPath(), root + QStringLiteral("/no-session.json"));
        QFile::remove(hookupLog);
        tabs->enterRestingStartPage(true);
        window->resize(1280, 800);
        QCoreApplication::processEvents();
    }
    bool open()
    {
        onboarding->show();
        return until([&] { return popup() && content() && content()->width() == window->width(); });
    }
    bool openAt(int to)
    {
        if (!open())
            return false;
        while (step() < to) {
            int const now = step();
            if (!clickTo("welcomeNext", now + 1))
                return false;
        }
        return true;
    }
    // Closes Ravel and starts it again, as far as the welcome and the settings can tell.
    void restart()
    {
        closeWelcome();
        config->flushPendingWrites();
        config->loadFromPaths(configPath(), ctx.verifySandboxThemePath, false);
        onboarding->setPathsForTesting(statePath(), configPath(), root + QStringLiteral("/no-session.json"));
    }
    // The settings as another start would read them.
    std::unique_ptr<RavelConfig> onDisk()
    {
        config->flushPendingWrites();
        auto c = std::make_unique<RavelConfig>(false);
        c->loadFromPaths(configPath(), ctx.verifySandboxThemePath, false);
        return c;
    }
    bool ended(int ms = 6000)
    {
        bool const gone = until([&] { return !onboarding->isOpen() && !popup(); }, ms);
        sweep();
        return gone && browserShown();
    }
    bool browserShown() const
    {
        QQuickItem* layer = find(window->contentItem(), QStringLiteral("windowContentLayer"));
        return layer && layer->opacity() == 1;
    }
    QStringList broughtFolders() const
    {
        QStringList names;
        for (auto const& g : tabs->groups())
            if (g.name.startsWith(QStringLiteral("From ")))
                names << g.name;
        return names;
    }
    int tabsAt(QString const& part) const
    {
        return int(std::ranges::count_if(tabs->tabs(), [&](TabEntry const& t) { return t.url.contains(part); }));
    }
    QString answers() const
    {
        until([&] { return item("welcomePlace1"); }); // the list fades in
        QStringList all;
        for (int k = 1; k <= 4; ++k)
            all << text(qPrintable(QStringLiteral("welcomePlace%1").arg(k)), "said");
        return all.join(QStringLiteral(" | "));
    }

    void paths();
    void rights();
    void killed();
    [[noreturn]] void die(QString const& how);
    void mending();
    void settings();
    void looks();
    void endings();
    void drawing();
    void pictures(QString const& folder);
};

// ---- every way through, with the mouse -------------------------------------------------------------

void Welcome::paths()
{
    QByteArray const bookmarks = read(root + QStringLiteral("/config/google-chrome/Default/Bookmarks"));

    fresh();
    check(onboarding->shouldAutoShow(), QStringLiteral("first.shows-by-itself-on-a-new-profile"));
    check(open() && step() == 0 && text("welcomeNext") == QStringLiteral("Start") && !item("welcomePlace1") && !item("welcomeBack"),
        QStringLiteral("first.a-few-words-and-two-buttons"));
    check(!browserShown(), QStringLiteral("first.browser-not-drawn-underneath"));
    press(Qt::Key_T, Qt::ControlModifier);
    press(Qt::Key_K, Qt::ControlModifier);
    check(tabs->startPageState() != QStringLiteral("draft") && step() == 0, QStringLiteral("first.browser-shortcuts-wait"));

    // All four steps, each with a choice, each choice looked up in the settings file.
    bool ok = clickTo("welcomeNext", 1) && chosen("welcomeLook_system") && chosen("welcomeEngine_duckduckgo");
    ok = ok && click("welcomeLook_light") && !config->darkMode() && click("welcomeLook_dark") && config->darkMode();
    ok = ok && click("welcomeEngine_startpage");
    auto disk = onDisk();
    check(ok && disk->themeMode() == QStringLiteral("dark") && disk->searchEngine() == QStringLiteral("startpage"), QStringLiteral("all.look-and-search-saved-when-picked"),
        disk->themeMode() + QStringLiteral(", ") + disk->searchEngine());

    ok = clickTo("welcomeNext", 2) && until([&] { return !get("looking").toBool(); }, 10000);
    check(ok && item("welcomeFrom_Google Chrome") && !item("welcomeFrom_Chromium") && !item("welcomeFrom_Firefox") && chosen("welcomeFrom_"),
        QStringLiteral("all.only-browsers-with-bookmarks"), QStringLiteral("%1 found, says: %2").arg(get("browsers").toList().size()).arg(text("welcomeFrom_Google Chrome", "detail")));
    check(text("welcomeFrom_Google Chrome", "detail") == QStringLiteral("3 bookmarks"), QStringLiteral("all.says-how-many"));
    ok = click("welcomeFrom_Google Chrome") && text("welcomeNext") == QStringLiteral("Bring from Google Chrome") && broughtFolders().isEmpty();
    ok = ok && clickTo("welcomeNext", 3);
    check(ok && broughtFolders() == QStringList { QStringLiteral("From Google Chrome") } && tabsAt(QStringLiteral("wiki.example")) == 1 && tabsAt(QStringLiteral("recipes.example")) == 1,
        QStringLiteral("all.bookmarks-are-in-ravel"), broughtFolders().join(u','));
    check(read(root + QStringLiteral("/config/google-chrome/Default/Bookmarks")) == bookmarks && !bookmarks.isEmpty(), QStringLiteral("all.old-browser-unchanged"));

    ok = chosen("welcomeBox_builtin") && item("welcomeBox_fuzzel") && item("welcomeBox_walker") && !item("welcomeBox_rofi") && text("welcomeBox_walker") == QStringLiteral("Walker");
    check(ok, QStringLiteral("all.only-launchers-on-this-computer"));
    check(!config->paletteEnabled(), QStringLiteral("all.builtin-keeps-launcher-access-off"));
    ok = click("welcomeBox_fuzzel") && !QFile::exists(hookupLog);
    check(ok && text("welcomeBoxDisclosure", "about").contains(QStringLiteral("Other programs running as you")),
        QStringLiteral("all.launcher-discloses-local-access"));
    ok = ok && clickTo("welcomeNext", 4);
    disk = onDisk();
    check(ok && disk->paletteProvider() == QStringLiteral("fuzzel") && read(hookupLog) == "--json launchers connect -- fuzzel\n", QStringLiteral("all.launcher-set-and-connected"),
        QString::fromUtf8(read(hookupLog)).trimmed());

    check(chosen("welcomeAi_off") && !config->automationEnabled() && !item("welcomeAiNote"), QStringLiteral("all.ai-off-unless-picked"));
    ok = click("welcomeAi_look") && chosen("welcomeAi_look") && item("welcomeAiNote");
    disk = onDisk();
    QString const space = QStringLiteral("automation");
    check(ok && disk->automationEnabled() && disk->automationSpaceEnabled() && disk->spaceAutomationTrust(space) == QStringLiteral("read-only")
            && disk->spaceWebMode(space) == QStringLiteral("public") && disk->spaceEffectiveLoginsMode(space) != QStringLiteral("shared")
            && !disk->spaceAutomationAllowAuth(space) && !disk->automationAllowAgentAuth() && disk->automationDefaultTrust() == QStringLiteral("off"),
        QStringLiteral("all.look-only-is-read-only-signed-out-and-its-own-space"),
        QStringLiteral("%1, %2, logins %3").arg(disk->spaceAutomationTrust(space), disk->spaceWebMode(space), disk->spaceEffectiveLoginsMode(space)));
    ok = click("welcomeAi_act") && chosen("welcomeAi_act");
    disk = onDisk();
    check(ok && disk->automationEnabled() && disk->spaceAutomationTrust(space) == QStringLiteral("full-control") && !disk->spaceAutomationAllowAuth(space)
            && disk->automationDefaultTrust() == QStringLiteral("off"), QStringLiteral("all.look-and-act-is-full-control-there-only"));
    check(answers() == QStringLiteral("Dark, Startpage | From Google Chrome | Fuzzel | Look and act"), QStringLiteral("all.list-shows-the-answers"), answers());

    ok = text("welcomeNext") == QStringLiteral("Start browsing") && click("welcomeNext");
    check(ok && ended(), QStringLiteral("all.ends-in-the-browser"), phase());
    QQuickItem* line = find(window->contentItem(), QStringLiteral("startPageSetupLine"));
    QQuickItem* icon = find(window->contentItem(), QStringLiteral("startPageSetupIcon"));
    check(line && line->isVisible() && line->width() < 560 && icon && icon->isVisible() && icon->opacity() == 1, QStringLiteral("all.start-page-wears-the-icon-and-the-line"));
    restart();
    check(onboarding->isCompleted() && !onboarding->shouldAutoShow(), QStringLiteral("all.never-again-by-itself"));
    check(config->automationEnabled() && config->themeMode() == QStringLiteral("dark") && config->paletteProvider() == QStringLiteral("fuzzel"), QStringLiteral("all.choices-survive-a-restart"));
    tabs->createTab(QStringLiteral("about:blank"), true);
    check(until([&] { return !onboarding->justFinished(); }), QStringLiteral("all.the-line-goes-when-the-page-is-left"));

    // "Not now" on every step, after picking something on each.
    fresh();
    auto const defaults = onDisk();
    ok = openAt(1) && click("welcomeLook_light") && click("welcomeEngine_google") && clickTo("welcomeNotNow", 2);
    ok = ok && until([&] { return item("welcomeFrom_Google Chrome"); }, 10000) && click("welcomeFrom_Google Chrome") && clickTo("welcomeNotNow", 3);
    ok = ok && click("welcomeBox_walker") && clickTo("welcomeNotNow", 4) && click("welcomeAi_act") && click("welcomeNotNow") && ended();
    disk = onDisk();
    check(ok && disk->themeMode() == defaults->themeMode() && disk->searchEngine() == defaults->searchEngine() && disk->paletteProvider() == defaults->paletteProvider()
            && !disk->automationEnabled() && broughtFolders().isEmpty() && !QFile::exists(hookupLog),
        QStringLiteral("not-now.leaves-ravels-own-choices"));
    check(disk->spaceAutomationTrust(space) == defaults->spaceAutomationTrust(space) && disk->spaceWebMode(space) == defaults->spaceWebMode(space),
        QStringLiteral("not-now.takes-the-ai-rights-back-too"), disk->spaceAutomationTrust(space));

    // Going back changes a choice; bookmarks and launcher follow.
    fresh();
    ok = openAt(2) && until([&] { return item("welcomeFrom_Google Chrome"); }, 10000) && click("welcomeFrom_Google Chrome") && clickTo("welcomeNext", 3)
        && broughtFolders().size() == 1 && click("welcomeBox_fuzzel") && clickTo("welcomeNext", 4) && clickTo("welcomeBack", 3) && chosen("welcomeBox_fuzzel")
        && clickTo("welcomeBack", 2) && chosen("welcomeFrom_Google Chrome") && text("welcomeNext") == QStringLiteral("Next");
    check(ok, QStringLiteral("back.shows-what-was-picked"));
    ok = clickTo("welcomeNext", 3) && broughtFolders().size() == 1 && tabsAt(QStringLiteral("wiki.example")) == 1;
    check(ok, QStringLiteral("back.does-not-copy-twice"));
    ok = clickTo("welcomeBack", 2) && click("welcomeFrom_") && clickTo("welcomeNext", 3) && broughtFolders().isEmpty() && tabsAt(QStringLiteral("wiki.example")) == 0;
    check(ok, QStringLiteral("back.start-fresh-takes-the-copy-out-again"));
    ok = click("welcomeBox_walker") && clickTo("welcomeNext", 4);
    check(ok && until([&] { return read(hookupLog) == "--json launchers connect -- fuzzel\n--json launchers disconnect -- fuzzel\n--json launchers connect -- walker\n"; }),
        QStringLiteral("back.another-launcher-replaces-the-first"), QString::fromUtf8(read(hookupLog)).simplified());
    ok = clickTo("welcomeBack", 3) && clickTo("welcomeBack", 2) && clickTo("welcomeBack", 1) && clickTo("welcomeBack", 0) && until([&] { return !item("welcomePlace1"); });
    check(ok, QStringLiteral("back.all-the-way-to-the-first-screen"));

    // A launcher that can't be connected: say so, stay, and keep Ravel's own box.
    fresh();
    qputenv("RAVEL_TEST_HOOKUP_FAILS", "0");
    ok = openAt(3) && click("welcomeBox_walker") && click("welcomeNext") && until([&] { return !text("welcomeProblem").isEmpty(); });
    qunsetenv("RAVEL_TEST_HOOKUP_FAILS");
    check(ok && step() == 3 && chosen("welcomeBox_builtin") && onDisk()->paletteProvider() == QStringLiteral("builtin") && config->builtinPaletteActive(),
        QStringLiteral("launcher.a-failure-is-said-and-undone"), text("welcomeProblem"));
    check(clickTo("welcomeNext", 4), QStringLiteral("launcher.a-failure-does-not-hold-anyone-up"));

    // A search of one's own.
    fresh();
    ok = openAt(1) && click("welcomeMoreEngines") && click("welcomeEngine_custom") && item("welcomeOwnAddress") && item("welcomeOwnAddress")->hasActiveFocus();
    ok = ok && click("welcomeNext") && step() == 1 && !text("welcomeProblem").isEmpty();
    check(ok && onDisk()->searchEngine() == QStringLiteral("duckduckgo"), QStringLiteral("custom.needs-an-address"), text("welcomeProblem"));
    type(QStringLiteral("https://find.example/none"));
    ok = click("welcomeNext") && step() == 1 && !text("welcomeProblem").isEmpty();
    check(ok && onDisk()->searchEngine() == QStringLiteral("duckduckgo"), QStringLiteral("custom.needs-a-place-for-the-words"), text("welcomeProblem"));
    item("welcomeOwnAddress")->setProperty("text", QString());
    item("welcomeOwnAddress")->forceActiveFocus();
    type(QStringLiteral("https://find.example/?q=%s"));
    press(Qt::Key_Return);
    disk = onDisk();
    check(until([&] { return step() == 2; }) && disk->searchEngine() == QStringLiteral("custom") && disk->searchCustomUrl() == QStringLiteral("https://find.example/?q=%s"),
        QStringLiteral("custom.used-once-it-works"), disk->searchCustomUrl());

    // Closed halfway, at every step: it goes on there, with every choice kept.
    for (int at = 1; at <= 4; ++at) {
        fresh();
        ok = openAt(1) && click("welcomeLook_light") && click("welcomeEngine_kagi");
        if (at >= 2)
            ok = ok && clickTo("welcomeNext", 2) && until([&] { return item("welcomeFrom_Google Chrome"); }, 10000) && click("welcomeFrom_Google Chrome");
        if (at >= 3)
            ok = ok && clickTo("welcomeNext", 3) && click("welcomeBox_fuzzel");
        if (at >= 4)
            ok = ok && clickTo("welcomeNext", 4) && click("welcomeAi_look");
        wait(400); // the place is written a moment after the step has come on screen
        QString const before = at == 2 ? QStringLiteral("Light, Kagi | Start fresh |  | ") : answers(); // not copied yet
        restart();
        bool const comesBack = onboarding->shouldAutoShow();
        ok = ok && open() && step() == at && until([&] { return !get("looking").toBool() && item("welcomePlace1"); }, 10000);
        check(ok && comesBack && answers() == before, QStringLiteral("halfway.step-%1-goes-on-there").arg(at), answers());
        if (at == 3)
            check(clickTo("welcomeNext", 4) && read(hookupLog) == "--json launchers connect -- fuzzel\n", QStringLiteral("halfway.the-launcher-is-still-connected"));
        if (at == 4) {
            check(broughtFolders().size() == 1, QStringLiteral("halfway.bookmarks-stay"));
            check(click("welcomeNotNow") && ended() && !onDisk()->automationEnabled(), QStringLiteral("halfway.not-now-means-ravels-choice"));
        }
    }

    // "Skip setup" from everywhere, and Escape.
    for (int at = 0; at <= 4; ++at) {
        fresh();
        ok = openAt(at);
        if (at >= 1)
            ok = ok && clickTo("welcomePlace1", 1) && click("welcomeEngine_brave") && (at == 1 || clickTo(qPrintable(QStringLiteral("welcomePlace%1").arg(at)), at));
        ok = ok && click(at == 0 ? "welcomeFirstSkip" : "welcomeGuideSkip") && ended();
        disk = onDisk();
        check(ok && onboarding->isCompleted() && disk->searchEngine() == (at ? QStringLiteral("brave") : QStringLiteral("duckduckgo")) && !disk->automationEnabled()
                && disk->paletteProvider() == QStringLiteral("builtin") && broughtFolders().isEmpty(),
            QStringLiteral("skip.from-step-%1").arg(at));
    }
    fresh();
    ok = openAt(3);
    press(Qt::Key_Escape);
    check(ok && ended() && onboarding->isCompleted(), QStringLiteral("skip.escape"));

    // Nothing but the keyboard.
    fresh();
    ok = open();
    press(Qt::Key_Return);
    ok = ok && until([&] { return step() == 1; });
    check(ok, QStringLiteral("keyboard.enter-starts"));
    auto focused = [&] { return window->activeFocusItem() ? window->activeFocusItem()->objectName() : QString(); };
    press(Qt::Key_Tab, {}, QStringLiteral("\t"));
    bool ring = window->activeFocusItem() && window->activeFocusItem()->property("visualFocus").toBool();
    QString walked = focused();
    press(Qt::Key_Right);
    press(Qt::Key_Right);
    ok = focused() == QStringLiteral("welcomeLook_light") && config->themeMode() == QStringLiteral("light");
    check(ok && ring && walked == QStringLiteral("welcomeLook_system"), QStringLiteral("keyboard.arrows-pick-a-look"), walked + QStringLiteral(" to ") + focused());
    press(Qt::Key_Tab, {}, QStringLiteral("\t"));
    press(Qt::Key_Right);
    check(focused() == QStringLiteral("welcomeEngine_kagi") && config->searchEngine() == QStringLiteral("kagi"), QStringLiteral("keyboard.one-tab-stop-per-group"), focused());
    press(Qt::Key_Return);
    ok = until([&] { return step() == 2; }) && until([&] { return item("welcomeFrom_Google Chrome"); }, 10000);
    press(Qt::Key_Tab, {}, QStringLiteral("\t"));
    press(Qt::Key_Up);
    ok = ok && chosen("welcomeFrom_Google Chrome");
    walked = focused();
    press(Qt::Key_Return);
    ok = until([&] { return step() == 3; }) && ok;
    check(ok && broughtFolders().size() == 1, QStringLiteral("keyboard.brings-bookmarks"), QStringLiteral("%1, then step %2").arg(walked).arg(step()));
    QStringList stops;
    for (int i = 0; i < 12; ++i) {
        press(Qt::Key_Tab, {}, QStringLiteral("\t"));
        if (!stops.isEmpty() && focused() == stops.first())
            break;
        stops << focused();
    }
    bool every = true;
    for (char const* name : { "welcomeBox_builtin", "welcomeNotNow", "welcomeNext", "welcomeBack", "welcomePlace1", "welcomePlace4", "welcomeGuideSkip" })
        every = every && stops.contains(QString::fromUtf8(name));
    check(every, QStringLiteral("keyboard.tab-reaches-everything"), stops.join(u' '));
    item("welcomeNotNow")->forceActiveFocus(Qt::TabFocusReason);
    press(Qt::Key_Space, {}, QStringLiteral(" "));
    ok = until([&] { return step() == 4; });
    press(Qt::Key_Tab, {}, QStringLiteral("\t"));
    press(Qt::Key_Down);
    ok = ok && config->automationEnabled() && config->spaceAutomationTrust(space) == QStringLiteral("read-only");
    press(Qt::Key_Return);
    check(ok && ended(), QStringLiteral("keyboard.to-the-end"));
}

// ---- AI: no pick may leave more rights behind than there were ---------------------------------------

void Welcome::rights()
{
    QString const space = QStringLiteral("automation");
    auto told = [&](RavelConfig const& c) {
        auto const p = c.rawSpaceAutomationPolicy(space);
        return QStringLiteral("AI %1, Space %2, trust %3, web %4%5").arg(c.automationEnabled() ? u"on" : u"off", c.automationSpaceEnabled() ? u"on" : u"off",
            p && p->trust ? *p->trust : QStringLiteral("unset"), p && p->web ? *p->web : QStringLiteral("unset"), p ? QString() : QStringLiteral(", no entry"));
    };
    auto switchOnInSettings = [&] {
        config->setAutomationEnabled(true);
        tabs->ensureAutomationSpace();
    };
    // Picks in this order; "close" closes Ravel at once and goes on where it was.
    auto walk = [&](QString const& order) {
        bool ok = openAt(4);
        for (QString const& word : order.split(u' ')) {
            if (word == QStringLiteral("close")) {
                restart();
                ok = ok && openAt(4);
            } else if (word == QStringLiteral("not-now") || word == QStringLiteral("start")) {
                ok = ok && click(word == QStringLiteral("start") ? "welcomeNext" : "welcomeNotNow") && ended();
            } else {
                ok = ok && click(qPrintable(QStringLiteral("welcomeAi_") + word)) && chosen(qPrintable(QStringLiteral("welcomeAi_") + word));
            }
        }
        return ok;
    };

    fresh();
    QString const untouched = told(*onDisk());
    switchOnInSettings();
    QString const usual = told(*onDisk());
    check(config->spaceAutomationTrust(space) == QStringLiteral("read-only") && config->spaceWebMode(space) == QStringLiteral("allowed-only"),
        QStringLiteral("rights.settings-alone-gives-the-least"), usual);

    for (char const* order : { "off start", "look off start", "act off start", "look act off start", "act look off start", "act off act off start",
             "look not-now", "act not-now", "act off not-now", "act off act not-now",
             "act close off start", "act close not-now", "look close act close off start", "look close act close not-now", "act off close not-now", "act close close not-now" }) {
        fresh();
        bool const ok = walk(QString::fromUtf8(order));
        QString const left = told(*onDisk());
        restart();
        switchOnInSettings();
        QString const later = told(*onDisk());
        check(ok && left == untouched && later == usual && !read(statePath()).contains("before"),
            QStringLiteral("rights.") + QString::fromUtf8(order).replace(u' ', u'-'), left + QStringLiteral("; switched on later: ") + later);
    }

    fresh();
    bool ok = openAt(4) && click("welcomeAi_act");
    QByteArray const kept = read(statePath()), written = read(configPath());
    check(ok && kept.contains("\"before\"") && !written.contains("full-control"), QStringLiteral("rights.kept-on-disk-before-anything-changes"));
    restart();
    ok = open() && step() == 4 && chosen("welcomeAi_act") && click("welcomeNext") && ended();
    auto disk = onDisk();
    check(ok && disk->automationEnabled() && disk->spaceAutomationTrust(space) == QStringLiteral("full-control"), QStringLiteral("rights.a-pick-survives-closing"), told(*disk));

    // Someone's own rights, seen again: exactly theirs, to the letter.
    QByteArray const own = "[automation]\nenabled = true\n\n[automation.spaces.automation]\ntrust = \"read-only\"\nallowed_domains = [\"wiki.example\"]\n";
    for (char const* order : { "act not-now", "act close not-now", "look close act not-now" }) {
        fresh(own);
        ok = walk(QString::fromUtf8(order));
        config->flushPendingWrites();
        check(ok && read(configPath()) == own, QStringLiteral("rights.own-") + QString::fromUtf8(order).replace(u' ', u'-'), QString::fromUtf8(read(configPath())).simplified());
    }
    for (char const* order : { "act off start", "act close off start", "act off not-now" }) {
        fresh(own);
        ok = walk(QString::fromUtf8(order));
        config->flushPendingWrites();
        check(ok && read(configPath()) == QByteArray(own).replace("enabled = true", "enabled = false"), QStringLiteral("rights.own-") + QString::fromUtf8(order).replace(u' ', u'-'),
            QString::fromUtf8(read(configPath())).simplified());
    }

    // RAV-245: "Not now" goes back to what was there, but never to more than the screen shows.
    QByteArray const full = QByteArray(own).replace("read-only", "full-control"), fullWeb = full + "web = \"public\"\n";
    struct Less {
        QByteArray was;
        char const* order;
        QByteArray left;
    };
    for (Less const& less : {
             Less { full, "look not-now", own },
             Less { full, "look close not-now", own },
             Less { fullWeb, "look close not-now", own + "web = \"public\"\n" },
             Less { full, "act not-now", full },
             Less { full, "off not-now", QByteArray(full).replace("enabled = true", "enabled = false") },
             Less { full, "look off close not-now", QByteArray(full).replace("enabled = true", "enabled = false") },
             Less { full, "look off start", QByteArray(full).replace("enabled = true", "enabled = false") },
         }) {
        fresh(less.was);
        ok = walk(QString::fromUtf8(less.order));
        config->flushPendingWrites();
        check(ok && read(configPath()) == less.left,
            QStringLiteral("rights.no-more-than-shown-%1%2").arg(QString::fromUtf8(less.order).replace(u' ', u'-'), less.was == fullWeb ? QStringLiteral("-web") : QString()),
            QString::fromUtf8(read(configPath())).simplified());
    }

    // What it says is so: other folders to upload from, other Spaces a helper may see.
    fresh();
    config->setAutomationUploadFolders({ QStringLiteral("~/Documents") });
    QString const quiet = tabs->createWorkspace(QStringLiteral("Quiet"));
    config->setSpaceLoginsMode(quiet, QStringLiteral("sandboxed"));
    ok = openAt(4) && click("welcomeAi_look");
    check(ok && !text("welcomeAi_act", "detail").contains(QStringLiteral("Pictures")) && text("welcomeAiNote").contains(QStringLiteral("never sees your tabs")),
        QStringLiteral("rights.names-other-upload-folders"), text("welcomeAi_act", "detail"));
    config->setSpaceAutomationTrust(quiet, QStringLiteral("read-only"));
    check(text("welcomeAiNote").contains(QStringLiteral("wherever you let it")) && !text("welcomeAiNote").contains(QStringLiteral("never sees")), QStringLiteral("rights.says-when-a-helper-sees-another-space"), text("welcomeAiNote"));
    // Whose logins it uses, in the words of Settings; --verify-agent-logins has the rest, with a keyring.
    auto* const logins = AgentSessionStore::instance();
    QString const shared = logins->sharedLoginsText();
    check(!shared.isEmpty() && text("welcomeAiNote").contains(shared) && text("welcomeAiNote").endsWith(logins->switchOffText()) && !text("welcomeAiNote").contains(QStringLiteral("never yours")),
        QStringLiteral("rights.says-who-shares-the-logins"), text("welcomeAiNote"));
    config->setSpaceLoginsMode(quiet, QStringLiteral("shared"));
    check(until([&] { return text("welcomeAiNote").endsWith(AgentSessionStore::ownLoginsText(QStringLiteral("own"), logins->state())); }) && text("welcomeAiNote").contains(QStringLiteral("never yours")),
        QStringLiteral("rights.says-agents-have-their-own-logins"), text("welcomeAiNote"));
    closeWelcome();
    tabs->deleteWorkspace(quiet);
}

// ---- a crash as the welcome ends: AI must not stay on ------------------------------------------------

// In a browser of its own: AI was on with full access and saved, goes back to off, and the browser is
// killed before anything else can happen.
void Welcome::die(QString const& how)
{
    fresh();
    bool ok = openAt(4) && click("welcomeAi_act") && until([&] { return read(configPath()).contains("full-control"); });
    if (how.startsWith(QStringLiteral("off")))
        ok = ok && click("welcomeAi_off") && click("welcomeNext");
    else
        ok = ok && click("welcomeNotNow");
    if (how.endsWith(QStringLiteral("later")))
        wait(60); // the ending has begun
    std::cout << "killed " << (ok && onboarding->isCompleted() && phase() != QStringLiteral("waiting") ? "in-the-ending" : "too-early") << '\n'
              << configPath().toStdString() << '\n'
              << statePath().toStdString() << '\n'
              << std::flush;
    ::kill(::getpid(), SIGKILL);
    std::abort();
}

void Welcome::killed()
{
    for (QString const& how : { QStringLiteral("not-now"), QStringLiteral("off"), QStringLiteral("not-now-later") }) {
        QProcess child;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        QString const folder = root + QStringLiteral("/killed-") + how;
        QDir().mkpath(folder);
        env.insert(QStringLiteral("TMPDIR"), folder); // its throwaway profile, which it can't clean up any more
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("RAVEL_TEST_WELCOME_KILL"), how);
        child.setProcessEnvironment(env);
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--verify-welcome") });
        QByteArray said;
        bool const gone = until([&] { said += child.readAll(); return child.state() == QProcess::NotRunning; }, 40000);
        if (!gone) {
            child.kill();
            child.waitForFinished(5000);
        }
        said += child.readAll();
        QStringList const lines = QString::fromUtf8(said.mid(std::max<qsizetype>(0, said.lastIndexOf("\nkilled ") + 1))).split(u'\n');
        bool const inTime = gone && lines.size() == 4 && lines[0] == QStringLiteral("killed in-the-ending"); // and not a word after it
        RavelConfig left(false);
        if (inTime)
            left.loadFromPaths(lines[1], ctx.verifySandboxThemePath, false);
        QByteArray const settings = inTime ? read(lines[1]) : said.right(600), record = inTime ? read(lines[2]) : QByteArray();
        check(inTime && settings.contains("[automation]") && !left.automationEnabled() && !left.rawSpaceAutomationPolicy(QStringLiteral("automation")) && record.contains("\"completed\":true")
                && !record.contains("before"),
            QStringLiteral("killed.") + how + QStringLiteral("-leaves-ai-off"), QString::fromUtf8(settings).simplified().right(300) + QStringLiteral(" / ") + QString::fromUtf8(record).trimmed());
    }

    // Settings that can't be saved right now: what was there before is kept until they are.
    fresh();
    bool ok = openAt(4) && click("welcomeAi_act");
    config->flushPendingWrites();
    QByteArray const good = read(configPath());
    write(configPath(), "not = = toml\n");
    ok = ok && good.contains("full-control") && click("welcomeNotNow") && ended();
    QByteArray const kept = read(statePath());
    check(ok && kept.contains("\"before\"") && kept.contains("\"completed\":true"), QStringLiteral("killed.what-was-there-is-kept-until-the-settings-are-saved"), QString::fromUtf8(kept).trimmed());
    write(configPath(), good);
    auto const disk = onDisk();
    check(!disk->automationEnabled() && !disk->rawSpaceAutomationPolicy(QStringLiteral("automation")) && !read(statePath()).contains("before"),
        QStringLiteral("killed.and-forgotten-once-they-are"), QString::fromUtf8(read(statePath())).trimmed());
}

// ---- things that go wrong, or happen at an awkward moment --------------------------------------------

void Welcome::mending()
{
    QStringList const more { root + QStringLiteral("/config/BraveSoftware/Brave-Browser"), root + QStringLiteral("/config/vivaldi") };
    for (QString const& folder : more) {
        QByteArray marks = read(root + QStringLiteral("/config/google-chrome/Default/Bookmarks"));
        write(folder + QStringLiteral("/Default/Bookmarks"), marks.replace(".example", folder.endsWith(u'i') ? ".vivaldi.example" : ".brave.example"));
    }
    auto allRead = [&] { return until([&] { return !get("looking").toBool(); }, 10000); };

    // Picked while the other browsers are still being read.
    fresh();
    import->setWorkerHookForTesting([] { std::this_thread::sleep_for(std::chrono::milliseconds(250)); });
    bool ok = openAt(2) && until([&] { return item("welcomeFrom_Google Chrome"); }, 10000) && click("welcomeFrom_Google Chrome");
    bool const early = get("looking").toBool() && !item("welcomeFrom_Vivaldi");
    ok = ok && clickTo("welcomeNext", 3) && broughtFolders() == QStringList { QStringLiteral("From Google Chrome") } && clickTo("welcomeBack", 2) && allRead();
    import->setWorkerHookForTesting({});
    check(ok && early && chosen("welcomeFrom_Google Chrome") && item("welcomeFrom_Brave") && item("welcomeFrom_Vivaldi") && get("browsers").toList().size() == 3,
        QStringLiteral("bookmarks.picking-early-loses-none"), QStringLiteral("%1 in the list, picked %2").arg(get("browsers").toList().size()).arg(early ? u"early" : u"too late"));

    // Brought before Ravel was closed: that can't be taken out again, and it says so.
    fresh();
    ok = openAt(2) && allRead() && click("welcomeFrom_Google Chrome") && clickTo("welcomeNext", 3);
    wait(400);
    restart();
    ok = ok && open() && step() == 3 && clickTo("welcomeBack", 2) && allRead();
    check(ok && !item("welcomeFrom_Google Chrome") && item("welcomeFrom_Brave") && chosen("welcomeFrom_") && text("welcomeFrom_") == QStringLiteral("Nothing more"),
        QStringLiteral("bookmarks.says-what-is-already-here"), text("welcomeFrom_", "detail"));
    ok = click("welcomeFrom_Brave") && clickTo("welcomeNext", 3) && broughtFolders().size() == 2 && answers().contains(QStringLiteral("From Google Chrome, Brave"));
    check(ok, QStringLiteral("bookmarks.a-second-browser-after-a-restart"), answers());
    ok = clickTo("welcomeBack", 2) && click("welcomeFrom_") && clickTo("welcomeNext", 3) && broughtFolders() == QStringList { QStringLiteral("From Google Chrome") };
    check(ok && answers().contains(QStringLiteral("From Google Chrome |")), QStringLiteral("bookmarks.never-says-start-fresh-when-some-stay"), answers());
    for (QString const& folder : more)
        QDir(folder).removeRecursively();

    // On a Sandboxed Space, and with Settings > Import open underneath.
    fresh();
    QString const home = tabs->activeWorkspaceId(), quiet = tabs->createWorkspace(QStringLiteral("Quiet"));
    config->setSpaceLoginsMode(quiet, QStringLiteral("sandboxed"));
    tabs->switchWorkspace(quiet);
    import->setTarget(QStringLiteral("new"), QStringLiteral("today"));
    ok = tabs->activeWorkspaceId() == quiet && openAt(2) && allRead() && get("intoSpace").toString() == tabs->workspaceNameForId(home) && click("welcomeFrom_Google Chrome")
        && clickTo("welcomeNext", 3);
    check(ok && broughtFolders().size() == 1 && std::ranges::none_of(tabs->groups(), [&](auto const& g) { return g.workspaceId == quiet; }),
        QStringLiteral("bookmarks.from-a-sandboxed-space-go-to-a-regular-one"), get("intoSpace").toString());
    closeWelcome();
    check(import->target() == QStringList { QStringLiteral("new"), QStringLiteral("today") }, QStringLiteral("bookmarks.settings-import-keeps-its-own-target"), import->target().join(u','));
    import->setTarget(QStringLiteral("new"), QStringLiteral("pinned"));
    tabs->switchWorkspace(home);
    tabs->deleteWorkspace(quiet);

    // The launcher someone had stays when another can't be connected.
    fresh("[palette]\nenabled = true\nprovider = \"fuzzel\"\n");
    qputenv("RAVEL_TEST_HOOKUP_FAILS", "0");
    ok = config->paletteProvider() == QStringLiteral("fuzzel") && openAt(3) && click("welcomeBox_walker") && click("welcomeNext") && until([&] { return !text("welcomeProblem").isEmpty(); });
    check(ok && chosen("welcomeBox_fuzzel") && onDisk()->paletteProvider() == QStringLiteral("fuzzel"), QStringLiteral("launcher.a-failure-keeps-your-earlier-one"), text("welcomeProblem"));

    // Escape while one takes its time: out, as soon as that is over.
    fresh();
    qputenv("RAVEL_TEST_HOOKUP_FAILS", "1");
    ok = openAt(3) && click("welcomeBox_walker") && click("welcomeNext") && !get("busy").toString().isEmpty();
    press(Qt::Key_Escape);
    qunsetenv("RAVEL_TEST_HOOKUP_FAILS");
    check(ok && ended() && onDisk()->paletteProvider() == QStringLiteral("builtin"), QStringLiteral("launcher.one-escape-is-enough"));

    // One connected before Ravel was closed halfway is let go when another is picked.
    fresh();
    ok = openAt(3) && click("welcomeBox_fuzzel") && clickTo("welcomeNext", 4);
    wait(400);
    restart();
    ok = ok && open() && step() == 4 && clickTo("welcomeBack", 3) && click("welcomeBox_walker") && clickTo("welcomeNext", 4);
    check(ok && read(hookupLog) == "--json launchers connect -- fuzzel\n--json launchers disconnect -- fuzzel\n--json launchers connect -- walker\n",
        QStringLiteral("launcher.replaced-after-a-restart-too"), QString::fromUtf8(read(hookupLog)).simplified());

    // Enter held down is one press.
    fresh();
    ok = open();
    press(Qt::Key_Return);
    hold(Qt::Key_Return, 15);
    check(ok && step() == 1, QStringLiteral("keyboard.holding-enter-is-one-step"));

    fresh();
    ok = open() && until([&] { return window->activeFocusItem() && window->activeFocusItem()->parentItem(); });
    auto* a = QAccessible::queryAccessibleInterface(window->activeFocusItem());
    check(ok && a && a->role() == QAccessible::Heading && a->text(QAccessible::Name) == QStringLiteral("Welcome to Ravel"), QStringLiteral("first.is-read-out"),
        a ? a->text(QAccessible::Name) : QString());
}

// ---- someone who has used Ravel before, and what left the welcome ------------------------------------

void Welcome::settings()
{
    QByteArray const mine = "[theme]\nmode = \"light\"\n\n[search]\nengine = \"kagi\"\n";
    fresh(mine);
    check(!onboarding->shouldAutoShow(), QStringLiteral("again.not-by-itself-for-an-existing-user"));
    QByteArray const before = read(configPath());

    auto settingsItem = [&](QString const& page, QString const& name) {
        QMetaObject::invokeMethod(window, "openSettings", Q_ARG(QVariant, page));
        QQuickItem* found = nullptr;
        until([&] { return (found = find(window->contentItem(), name)) && found->isVisible(); });
        return found && found->isVisible() ? found : nullptr;
    };
    QQuickItem* again = settingsItem(QStringLiteral("appearance"), QStringLiteral("settingsButton_showWelcome"));
    check(again && again->property("text").toString() == QStringLiteral("Show the welcome again"), QStringLiteral("again.a-button-in-settings"));
    QPointF at;
    for (int tries = 0; again && tries < 10 && !popup(); ++tries) { // the page may still be sliding in
        for (QQuickItem* i = again; i; i = i->parentItem()) // it is at the foot of a long page
            if (i->inherits("QQuickFlickable"))
                i->setProperty("contentY", i->property("contentHeight").toDouble() - i->height());
        wait(100);
        drawn();
        at = again->mapToScene(QPointF(again->width() / 2, again->height() / 2));
        clickAt(at);
    }
    bool ok = until([&] { return popup() && step() == 0; });
    for (int to = 1; to <= 4 && ok; ++to)
        ok = clickTo("welcomeNext", to) && (to != 1 || (chosen("welcomeLook_light") && chosen("welcomeEngine_kagi")));
    check(ok, QStringLiteral("again.shows-what-is-set"), QStringLiteral("button at %1, %2").arg(at.x()).arg(at.y()));
    ok = clickTo("welcomeBack", 3) && clickTo("welcomeNotNow", 4) && click("welcomeNotNow") && ended();
    check(ok, QStringLiteral("again.back-to-the-browser"), browserShown() ? QString() : QStringLiteral("browser not drawn"));
    config->flushPendingWrites();
    check(read(configPath()) == before, QStringLiteral("again.changes-nothing-by-itself"));
    ok = open() && clickTo("welcomeNext", 1) && click("welcomeLook_dark") && click("welcomeEngine_google") && clickTo("welcomeNotNow", 2);
    auto disk = onDisk();
    check(ok && disk->themeMode() == QStringLiteral("light") && disk->searchEngine() == QStringLiteral("kagi"), QStringLiteral("again.not-now-keeps-your-own"));
    restart();
    check(!onboarding->shouldAutoShow(), QStringLiteral("again.closed-halfway-does-not-come-back"));

    // Rights given by hand in Settings are shown as such, and survive.
    fresh();
    config->setAutomationSpaceEnabled(true);
    config->setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("read-only"));
    config->setSpaceWebMode(QStringLiteral("automation"), QStringLiteral("allowed-only"));
    config->setAutomationEnabled(true);
    ok = openAt(4) && !chosen("welcomeAi_off") && !chosen("welcomeAi_look") && !chosen("welcomeAi_act") && item("welcomeAiNote") && clickTo("welcomeBack", 3) && clickTo("welcomeNext", 4)
        && click("welcomeAi_act") && click("welcomeNotNow") && ended();
    disk = onDisk();
    check(ok && disk->automationEnabled() && disk->spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("read-only") && disk->spaceWebMode(QStringLiteral("automation")) == QStringLiteral("allowed-only"),
        QStringLiteral("again.ai-rights-of-your-own-stay"));

    // What the welcome no longer asks: its defaults, and its place in Settings.
    fresh();
    ok = open() && click("welcomeFirstSkip") && ended();
    check(ok && config->credentialsEnabled() && config->chromeMode() == QStringLiteral("sidebar") && config->density() == QStringLiteral("default"),
        QStringLiteral("left-out.sensible-defaults"), config->chromeMode() + QStringLiteral(", ") + config->density());
    for (auto const& [page, row] : std::initializer_list<std::pair<char const*, char const*>> {
             { "passwords", "settingsRow_credentials_enabled" }, { "passwords", "settingsRow_credentials_provider" }, { "fallback", "settingsRow_fallback_browser" },
             { "appearance", "settingsRow_chrome_mode" }, { "appearance", "settingsRow_sidebar_density" }, { "automation", "settingsRow_automation_enabled" } })
        check(settingsItem(QString::fromUtf8(page), QString::fromUtf8(row)), QStringLiteral("left-out.in-settings-%1").arg(QString::fromUtf8(row)));
}

// ---- small windows, light and dark ------------------------------------------------------------------

void Welcome::looks()
{
    for (QSize const size : { QSize(1440, 900), QSize(1000, 700), QSize(820, 760), QSize(720, 480) }) {
        QString const name = QStringLiteral("size.%1x%2").arg(size.width()).arg(size.height());
        fresh();
        window->resize(size);
        until([&] { return window->size() == size; });
        QString wrong;
        bool ok = open();
        for (int at = 0; at <= 4 && ok; ++at) {
            if (at > 0)
                ok = clickTo("welcomeNext", at);
            if (at == 1 && item("welcomeMoreEngines"))
                click("welcomeMoreEngines");
            if (at == 2)
                until([&] { return !get("looking").toBool(); }, 10000);
            wait(350);
            QRectF const inside(0, 0, size.width(), size.height());
            for (char const* b : { "welcomeNext", "welcomeNotNow", "welcomeBack", "welcomeFirstSkip", "welcomeGuideSkip", "welcomeHeaderSkip" })
                if (QQuickItem* i = item(b); i && !inside.contains(i->mapRectToScene(i->boundingRect())))
                    wrong += QStringLiteral(" %1@%2").arg(QString::fromUtf8(b)).arg(at);
            if (at > 0 && !item("welcomeGuideSkip") && !item("welcomeHeaderSkip"))
                wrong += QStringLiteral(" no-skip@%1").arg(at);
            // Every choice can be brought fully into view by going to it.
            QQuickItem* scroller = item("welcomeScroller");
            std::function<void(QQuickItem*)> each = [&](QQuickItem* i) {
                if (i->property("welcomeOption").toBool() && i->isVisible()) {
                    i->forceActiveFocus(Qt::TabFocusReason);
                    QCoreApplication::processEvents();
                    if (!scroller->mapRectToScene(scroller->boundingRect()).adjusted(-1, -1, 1, 1).contains(i->mapRectToScene(i->boundingRect())))
                        wrong += QStringLiteral(" %1@%2").arg(i->objectName()).arg(at);
                }
                for (QQuickItem* c : i->childItems())
                    each(c);
            };
            if (scroller)
                each(scroller);
        }
        check(ok && wrong.isEmpty(), name + QStringLiteral(".everything-in-reach"), wrong);
        check(click("welcomeNext") && ended(), name + QStringLiteral(".ends"));
    }

    fresh();
    bool ok = openAt(1);
    auto brightness = [&] {
        wait(350);
        QImage const shot = window->grabWindow();
        return std::pair(shot.pixelColor(shot.width() - 40, shot.height() - 30).lightness(), shot.pixelColor(100, shot.height() / 2 + 100).lightness());
    };
    click("welcomeLook_light");
    auto const light = brightness();
    click("welcomeLook_dark");
    auto const dark = brightness();
    check(ok && light.first > 235 && light.second > 200 && dark.first < 45 && dark.second < 60, QStringLiteral("look.the-window-follows-as-you-pick"),
        QStringLiteral("light %1/%2, dark %3/%4").arg(light.first).arg(light.second).arg(dark.first).arg(dark.second));

    // Everything has a name for screen readers.
    QString nameless;
    std::function<void(QQuickItem*)> named = [&](QQuickItem* i) {
        if (i->isVisible() && (i->property("welcomeOption").toBool() || i->objectName().startsWith(QStringLiteral("welcomePlace")))) {
            auto* a = QAccessible::queryAccessibleInterface(i);
            if (!a || a->text(QAccessible::Name).isEmpty())
                nameless += QLatin1Char(' ') + i->objectName();
        }
        for (QQuickItem* c : i->childItems())
            named(c);
    };
    named(content());
    check(nameless.isEmpty(), QStringLiteral("look.screen-readers-get-names"), nameless);
}

// ---- the ending without a graphics card, with reduced motion, and cut short --------------------------

void Welcome::endings()
{
    bool const drawing = qEnvironmentVariableIsSet("RAVEL_TEST_WELCOME_DRAWING");
    auto lastStep = [&] { return openAt(4) && until([&] { return ending() != nullptr; }); };
    QElapsedTimer timer;
    if (!drawing) {
        fresh();
        bool ok = lastStep();
        timer.start();
        ok = ok && click("welcomeNext") && until([&] { return phase() == QStringLiteral("still"); }, 500);
        bool const icon = until([&] { return ending() && ending()->property("iconIn").toDouble() >= 1; });
        QImage const shot = window->grabWindow();
        QRectF const mark = ending() ? ending()->property("mark").toRectF() : QRectF();
        bool const seen = shot.pixelColor((mark.center() - QPointF(0, mark.height() * .2)).toPoint()).lightness() != shot.pixelColor(8, shot.height() / 2).lightness();
        ok = ok && icon && ended();
        check(ok && seen && timer.elapsed() < 3000, QStringLiteral("ending.no-graphics-card-the-icon-fades-in"), QStringLiteral("%1 ms").arg(timer.elapsed()));
    }
    fresh();
    config->setMotionMode(QStringLiteral("reduced"));
    bool ok = lastStep();
    timer.start();
    ok = ok && click("welcomeNext") && phase() == QStringLiteral("still") && !ending()->property("ribbon").value<QObject*>();
    check(ok && ended() && timer.elapsed() < 3000, QStringLiteral("ending.reduced-motion-the-icon-fades-in"), QStringLiteral("%1 ms").arg(timer.elapsed()));

    fresh();
    config->setMotionMode(QStringLiteral("off"));
    ok = lastStep();
    timer.start();
    check(ok && click("welcomeNext") && ended() && timer.elapsed() < 500, QStringLiteral("ending.no-motion-at-all"), QStringLiteral("%1 ms").arg(timer.elapsed()));

    for (QString const& how : { QStringLiteral("key"), QStringLiteral("click"), QStringLiteral("resize") }) {
        fresh();
        ok = lastStep() && click("welcomeNext") && phase() != QStringLiteral("waiting");
        wait(60);
        ok = ok && popup();
        timer.start();
        if (how == QStringLiteral("key"))
            press(Qt::Key_A, {}, QStringLiteral("a"));
        else if (how == QStringLiteral("click"))
            clickAt({ 600, 300 });
        else
            window->resize(1200, 760);
        check(ok && ended() && timer.elapsed() < 400, QStringLiteral("ending.%1-ends-it-at-once").arg(how), QStringLiteral("%1 ms").arg(timer.elapsed()));
    }
}

// ---- the ribbon itself, with its real shaders (scripts/ribbon-drawing-check.sh) -----------------------

void Welcome::drawing()
{
    auto ribbon = [&] { return ending() ? qobject_cast<RibbonItem*>(ending()->property("ribbon").value<QObject*>()) : nullptr; };
    // Software OpenGL counts as no graphics card; here it stands in for one.
    auto begin = [&](bool byHand) {
        fresh();
        if (!openAt(4) || !until([&] { return ribbon() && ribbon()->track() && ribbon()->graphics() != RibbonItem::Graphics::Unknown; }, 10000))
            return false;
        ribbon()->assumeGraphics(RibbonItem::Graphics::Card);
        ribbon()->setClockByHand(byHand);
        window->grabWindow();
        return ribbon()->isReady() && click("welcomeNext") && phase() == QStringLiteral("ribbon") && until([&] { return !ribbon() || ribbon()->isRunning(); });
    };

    bool ok = begin(true);
    check(ok, QStringLiteral("drawing.the-ribbon-sets-off"), phase());
    if (!ok)
        return;
    wait(300); // the setup has faded
    int moments = 0, drawn = 0;
    QImage last;
    while (ribbon() && ribbon()->isRunning()) {
        for (int i = 0; i < 12 && ribbon()->isRunning(); ++i)
            ribbon()->step(16);
        last = window->grabWindow();
        double const scale = last.devicePixelRatio();
        RibbonMesh const& mesh = ribbon()->mesh();
        int inside = 0, bright = 0;
        for (size_t i = 0; i + 1 < mesh.vertices.size(); i += 40) {
            QPointF const p((mesh.vertices[i].x + mesh.vertices[i + 1].x) / 2, (mesh.vertices[i].y + mesh.vertices[i + 1].y) / 2);
            if (!QRectF(4, 4, window->width() - 8, window->height() - 8).contains(p))
                continue;
            ++inside;
            bright += last.pixelColor((p * scale).toPoint()).lightness() > 45;
        }
        if (inside > 4) {
            ++moments;
            drawn += bright > inside * .7;
        }
    }
    check(moments > 6 && drawn == moments, QStringLiteral("drawing.the-shaders-draw-it-all-the-way"), QStringLiteral("%1 of %2 moments").arg(drawn).arg(moments));

    // Landed, it is the icon's own drawing.
    if (ending() && ribbon()) {
        QImage const mark = ribbon()->markImage();
        QRectF const at = ending()->property("mark").toRectF();
        double const scale = last.devicePixelRatio();
        double sum = 0;
        int all = 0;
        for (int y = 0; y < mark.height(); y += 2) {
            for (int x = 0; x < mark.width(); x += 2) {
                QColor const want = mark.pixelColor(x, y);
                if (want.alpha() < 255)
                    continue;
                QColor const got = last.pixelColor((at.topLeft() * scale + QPointF(x, y) * (at.width() * scale / mark.width())).toPoint());
                sum += std::abs(got.lightness() - want.lightness());
                ++all;
            }
        }
        check(all > 5000 && sum / std::max(1, all) < 8, QStringLiteral("drawing.lands-as-the-icon"), QStringLiteral("%1/255 apart").arg(sum / std::max(1, all)));
    } else {
        check(false, QStringLiteral("drawing.lands-as-the-icon"), phase());
    }
    check(ended(), QStringLiteral("drawing.opens-the-browser"));

    // A computer that can't keep up gets the icon instead.
    ok = begin(true);
    for (int i = 0; i < 40 && ok; ++i)
        ribbon()->step(16);
    for (int i = 0; i < 12 && ok && ribbon() && ribbon()->isRunning(); ++i)
        ribbon()->noteFrameTime(60);
    check(ok && phase() == QStringLiteral("still") && ended(), QStringLiteral("drawing.too-slow-turns-into-the-icon"), phase());

    // Covered in the middle of it: over at once, nothing left running.
    if (pid_t const compositor = qEnvironmentVariableIntValue("RAVEL_TEST_COMPOSITOR_PID"); compositor > 0) {
        ok = begin(true);
        for (int i = 0; i < 40 && ok; ++i)
            ribbon()->step(16);
        {
            StoppedCompositor const stopped(compositor);
            QElapsedTimer timer;
            timer.start();
            while (onboarding->isOpen() && timer.elapsed() < 4500) {
                window->requestUpdate();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            }
        }
        check(ok && ended(), QStringLiteral("drawing.a-covered-window-ends-it"));
    }
}

// ---- pictures, to lay beside the mockup ---------------------------------------------------------------

void Welcome::pictures(QString const& folder)
{
    QDir().mkpath(folder);
    QStringList const size = qEnvironmentVariable("RAVEL_WELCOME_SIZE", QStringLiteral("1280x800")).split(u'x');
    QString const look = qEnvironmentVariable("RAVEL_WELCOME_LOOK", QStringLiteral("dark"));
    QString const name = folder + QStringLiteral("/%1-").arg(look);
    fresh("[theme]\nmode = \"" + look.toUtf8() + "\"\n[window]\ncontrols = \"none\"\n");
    QFile::remove(configPath());
    window->resize(size.value(0).toInt(), size.value(1).toInt());
    open();
    auto save = [&](QString const& what) { window->grabWindow().save(name + what + QStringLiteral(".png")); };
    for (int at = 0; at <= 4; ++at) {
        if (at > 0)
            clickTo("welcomeNext", at);
        if (at == 2)
            until([&] { return !get("looking").toBool(); }, 10000);
        wait(500);
        save(QStringLiteral("step-%1").arg(at));
    }
    auto* ribbon = ending() ? qobject_cast<RibbonItem*>(ending()->property("ribbon").value<QObject*>()) : nullptr;
    if (!ribbon) {
        std::cerr << "ravel-shell: verify-welcome: no ribbon here, no pictures of the ending\n";
        return;
    }
    ribbon->assumeGraphics(RibbonItem::Graphics::Card);
    ribbon->setClockByHand(true);
    FixedStepAnimationDriver driver;
    driver.setStepMs(10);
    driver.install();
    click("welcomeNext");
    for (int i = 0; i < 40; ++i) { // the setup fades
        driver.step();
        QCoreApplication::processEvents();
        window->grabWindow();
    }
    int t = 0;
    while (ribbon->isRunning()) {
        if (t % 160 == 0)
            save(QStringLiteral("run-%1").arg(t, 4, 10, QLatin1Char('0')));
        ribbon->step(16);
        t += 16;
    }
    save(QStringLiteral("run-landed"));
    std::cout << "ravel-shell: verify-welcome: the ribbon landed after " << t << " ms, phase " << phase().toStdString() << '\n';
    for (int i = 0; i < 20 && ending() && ending()->property("iconIn").toDouble() == 0; ++i) { // the clock needs a step or two to start
        driver.step();
        QCoreApplication::processEvents();
    }
    for (int ms = 10; ms <= 900 && popup(); ms += 10) {
        if (QList<int> { 60, 120, 200, 320, 400, 480, 560, 640, 760, 890 }.contains(ms))
            save(QStringLiteral("open-%1").arg(ms, 3, 10, QLatin1Char('0')));
        driver.step();
        QCoreApplication::processEvents();
    }
    driver.uninstall();
    ended();
    wait(200);
    save(QStringLiteral("browser"));
}

}

// End-to-end check of the welcome (`--verify-welcome`): every step, every way out, every choice looked up
// where it is kept, small windows, the keyboard alone, and the ending. On a throwaway profile with made-up
// browsers and launchers. scripts/ribbon-drawing-check.sh runs it once more with the ribbon's shaders.
bool runVerifyWelcome(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [&ctx] {
        Welcome w { ctx };
        w.window = ctx.engine->rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(ctx.engine->rootObjects().constFirst());
        w.tabs = w.window ? w.window->findChild<TabManager*>() : nullptr;
        w.config = ctx.config;
        if (!w.tabs || !ctx.verifyConfigSandboxDir) {
            std::cerr << "ravel-shell: verify-welcome FAILED (no window or no throwaway profile)\n";
            QCoreApplication::exit(1);
            return;
        }
        w.root = ctx.verifyConfigSandboxDir->path();
        w.hookupLog = w.root + QStringLiteral("/hookups");

        // Made-up browsers: one with bookmarks, one without any.
        auto link = [](char const* name, char const* url) { return QByteArray("{\"type\":\"url\",\"name\":\"") + name + "\",\"url\":\"" + url + "\"}"; };
        auto file = [](QByteArray const& bar, QByteArray const& other) {
            return "{\"version\":1,\"roots\":{\"bookmark_bar\":{\"type\":\"folder\",\"name\":\"Bookmarks bar\",\"children\":[" + bar
                + "]},\"other\":{\"type\":\"folder\",\"name\":\"Other bookmarks\",\"children\":[" + other + "]},\"synced\":{\"type\":\"folder\",\"name\":\"Mobile\",\"children\":[]}}}";
        };
        write(w.root + QStringLiteral("/config/google-chrome/Default/Bookmarks"),
            file(link("Wiki", "https://wiki.example/") + "," + link("News", "https://news.example/") + ",{\"type\":\"folder\",\"name\":\"Food\",\"children\":["
                    + link("Recipes", "https://recipes.example/") + "]}", ""));
        write(w.root + QStringLiteral("/config/chromium/Default/Bookmarks"), file("", ""));
        // Made-up launchers, and a ravel command that writes down what it is asked.
        QString const bin = w.root + QStringLiteral("/bin");
        for (char const* name : { "walker", "fuzzel" })
            write(bin + QLatin1Char('/') + QString::fromUtf8(name), "#!/bin/sh\nexit 0\n", true);
        write(bin + QStringLiteral("/ravel"), "#!/bin/sh\n[ -z \"$RAVEL_TEST_HOOKUP_FAILS\" ] || { sleep \"$RAVEL_TEST_HOOKUP_FAILS\"; exit 1; }\necho \"$*\" >> '" + w.hookupLog.toUtf8() + "'\necho '{\"changed\":true}'\n", true);
        // Use the same adjacent-companion lookup as production, isolated to the fixture.
        LauncherHookup::setLaunchWrapper(bin + QStringLiteral("/ravel-shell"));
        PaletteProvider::instance()->setLauncherSearchDirsForTesting({ bin }, {});
        w.window->requestActivate();
        until([&] { return w.window->isExposed(); });

        if (QString const folder = qEnvironmentVariable("RAVEL_WELCOME_SHOTS"); !folder.isEmpty()) {
            w.pictures(folder);
        } else if (QString const how = qEnvironmentVariable("RAVEL_TEST_WELCOME_KILL"); !how.isEmpty()) {
            w.die(how);
        } else if (qEnvironmentVariableIsSet("RAVEL_TEST_WELCOME_DRAWING")) {
            w.drawing();
            w.endings();
        } else {
            w.paths();
            w.rights();
            w.killed();
            w.mending();
            w.settings();
            w.looks();
            w.endings();
        }

        auto const& real = ctx.snapshots;
        w.check(real.ravelConfigDir.isUntouched() && real.ravelStateDir.isUntouched(),
            QStringLiteral("your-own-ravel-untouched"));
        QStringList warnings;
        for (auto const& e : *ctx.qmlWarnings)
            warnings << e.toString();
        w.check(warnings.isEmpty(), QStringLiteral("no-qml-warnings"), warnings.mid(0, 5).join(QStringLiteral("; ")));
        w.closeWelcome();
        w.onboarding->clearTestingOverrides();
        PaletteProvider::instance()->clearTestingOverrides();
        if (w.failed)
            std::cerr << "ravel-shell: verify-welcome FAILED (" << w.failed << " of " << w.passed + w.failed << " checks)\n";
        else
            std::cout << "ravel-shell: verify-welcome OK (" << w.passed << " checks)\n" << std::flush;
        QCoreApplication::exit(w.failed ? 1 : 0);
    });
    return true;
}

} // namespace Ravel
