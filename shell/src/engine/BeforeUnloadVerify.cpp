#include "engine/BeforeUnloadVerify.h"

#include "automation/AgentBridgeService.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThread>
#include <QUrlQuery>

#include <arpa/inet.h>
#include <functional>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Ravel {

namespace {

QByteArray htmlResponse(QByteArray const& body)
{
    return QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                             "Connection: close\r\nContent-Length: ")
        + QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body;
}

QByteArray cleanTag(QString const& raw)
{
    QByteArray out;
    for (QChar const c : raw) {
        if (c.isLetterOrNumber() && c.unicode() < 128)
            out.append(static_cast<char>(c.unicode()));
    }
    return out.isEmpty() ? QByteArrayLiteral("x") : out.left(24);
}

QByteArray dirtyPageHtml(QByteArray const& tag)
{
    return QByteArrayLiteral(
               "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Draft Notes</title>"
               "<style>"
               "html,body{margin:0;height:100%;background:#1e293b;color:#f8fafc;font:16px/1.5 sans-serif;}"
               ".card{max-width:640px;margin:76px auto 0;padding:24px;border-radius:12px;background:#0f172a;border:1px solid #334155;}"
               "h1{margin:0 0 8px;font-size:20px;}"
               "p{margin:0 0 14px;color:#94a3b8;font-size:14px;}"
               "textarea{width:100%;height:160px;box-sizing:border-box;padding:12px;border-radius:8px;"
               "border:1px solid #475569;background:#1e293b;color:#f8fafc;font:15px monospace;}"
               "</style></head><body><div class=\"card\">"
               "<h1>Unsaved Draft</h1>"
               "<p>Edits in this box should ask before leaving.</p>"
               "<textarea id=\"draft\">Meeting notes: keep this safe</textarea>"
               "</div><script>"
               "window.__probe='dirty-")
        + tag
        + QByteArrayLiteral("';window.__clicks=0;window.__sent=false;"
                            "document.addEventListener('click',function(){window.__clicks++;});"
                            "window.addEventListener('beforeunload',function(e){e.preventDefault();e.returnValue='';});"
                            "window.addEventListener('pagehide',function(){if(window.__sent)return;window.__sent=true;"
                            "navigator.sendBeacon('/beacon?id=")
        + tag
        + QByteArrayLiteral("&ev=pagehide','ok');});"
                            "</script></body></html>");
}

QByteArray cleanPageHtml(QByteArray const& tag)
{
    return QByteArrayLiteral(
               "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Saved Page</title>"
               "<style>html,body{margin:0;height:100%;background:#0f172a;color:#e2e8f0;font:16px sans-serif;padding:40px;}</style>"
               "</head><body><h1>Clean Page</h1><script>window.__probe='clean-")
        + tag
        + QByteArrayLiteral("';window.__sent=false;"
                            "window.addEventListener('pagehide',function(){if(window.__sent)return;window.__sent=true;"
                            "navigator.sendBeacon('/beacon?id=")
        + tag
        + QByteArrayLiteral("&ev=pagehide','ok');});"
                            "</script></body></html>");
}

QByteArray hangPageHtml()
{
    return QByteArrayLiteral(
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Hung Unload</title></head>"
        "<body><h1>Hung Page</h1><script>"
        "window.__probe='hang';window.__clicks=0;"
        "document.addEventListener('click',function(){window.__clicks++;});"
        "window.addEventListener('beforeunload',function(){for(;;){}});"
        "</script></body></html>");
}

QByteArray hungCleanPageHtml()
{
    return QByteArrayLiteral(
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Hung Clean</title></head>"
        "<body><h1>Hung Clean Page</h1><script>"
        "window.__probe='hung-clean';"
        "setTimeout(function(){for(;;){}},250);"
        "</script></body></html>");
}

struct VerifyHarness {
    int failures { 0 };

    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("ravel-shell: verify-before-unload [%1] %2%3")
                                 .arg(name, ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"),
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
        pumpUntil([]() { return false; }, ms);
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

QQuickItem* findVisibleItem(QQuickItem* root, QString const& objectName)
{
    if (!root || !root->isVisible())
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* hit = findVisibleItem(child, objectName))
            return hit;
    }
    return nullptr;
}

bool deliverClickActivation(QQuickWindow* window, RavelWebViewItem* view)
{
    if (!window || !view)
        return false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        VerifyHarness::pumpMs(120);
        QPointF const center = view->mapToScene(QPointF(view->width() * 0.5, view->height() * 0.5));
        QMouseEvent press(QEvent::MouseButtonPress, center, center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, center, center, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
        bool const clicked = VerifyHarness::pumpUntil([&]() {
            return VerifyHarness::evalJs(view, QStringLiteral("String(window.__clicks || 0)"), 600).toInt() >= 1;
        }, 2500);
        if (clicked) {
            QKeyEvent keyPress(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
            QKeyEvent keyRelease(QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
            QCoreApplication::sendEvent(window, &keyPress);
            QCoreApplication::sendEvent(window, &keyRelease);
            VerifyHarness::pumpMs(80);
            return true;
        }
    }
    return false;
}

} // namespace

BeforeUnloadFixtureServer::~BeforeUnloadFixtureServer()
{
    stop();
}

bool BeforeUnloadFixtureServer::start(uint32_t ipv4HostOrder)
{
    stop();
    int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(ipv4HostOrder);
    addr.sin_port = 0;
    socklen_t len = sizeof(addr);
    if (::bind(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0
        || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0
        || ::listen(fd, 64) != 0) {
        ::close(fd);
        return false;
    }
    m_listenFd = fd;
    m_address = ipv4HostOrder;
    m_port = ntohs(addr.sin_port);
    m_stop.store(false);
    m_thread = std::thread([this]() { runLoop(); });
    return true;
}

void BeforeUnloadFixtureServer::stop()
{
    m_stop.store(true);
    if (m_thread.joinable())
        m_thread.join();
    if (m_listenFd >= 0) {
        ::close(m_listenFd);
        m_listenFd = -1;
    }
    m_port = 0;
}

QString BeforeUnloadFixtureServer::baseUrl() const
{
    return QStringLiteral("http://%1.%2.%3.%4:%5")
        .arg((m_address >> 24) & 0xff)
        .arg((m_address >> 16) & 0xff)
        .arg((m_address >> 8) & 0xff)
        .arg(m_address & 0xff)
        .arg(m_port);
}

bool BeforeUnloadFixtureServer::hasBeacon(QString const& id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_beacons.contains(id + QStringLiteral(":pagehide"));
}

QStringList BeforeUnloadFixtureServer::beaconsSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_beacons;
}

void BeforeUnloadFixtureServer::runLoop()
{
    while (!m_stop.load()) {
        pollfd pfd {};
        pfd.fd = m_listenFd;
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, 50) <= 0)
            continue;
        int const client = ::accept(m_listenFd, nullptr, nullptr);
        if (client < 0)
            continue;
        handleClient(client);
    }
}

void BeforeUnloadFixtureServer::handleClient(int fd)
{
    QByteArray req;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 3000 && !req.contains("\r\n\r\n")) {
        pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, 100) <= 0)
            continue;
        char buf[4096];
        ssize_t const n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        req.append(buf, n);
    }
    QByteArray const target = req.left(req.indexOf('\n')).trimmed().split(' ').value(1);
    QByteArray path = target;
    QUrlQuery query;
    if (qsizetype const q = target.indexOf('?'); q >= 0) {
        path = target.left(q);
        query = QUrlQuery(QString::fromLatin1(target.mid(q + 1)));
    }
    QByteArray const tag = cleanTag(query.queryItemValue(QStringLiteral("id")));

    QByteArray resp;
    if (path == "/dirty") {
        resp = htmlResponse(dirtyPageHtml(tag));
    } else if (path == "/clean") {
        resp = htmlResponse(cleanPageHtml(tag));
    } else if (path == "/hang") {
        resp = htmlResponse(hangPageHtml());
    } else if (path == "/hung-clean") {
        resp = htmlResponse(hungCleanPageHtml());
    } else if (path == "/beacon") {
        QString const id = QString::fromLatin1(tag);
        QString const ev = query.queryItemValue(QStringLiteral("ev"));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_beacons.append(id + QLatin1Char(':') + ev);
        }
        resp = QByteArrayLiteral("HTTP/1.1 204 No Content\r\nCache-Control: no-store\r\n"
                                 "Connection: close\r\nContent-Length: 0\r\n\r\n");
    } else {
        resp = QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    }

    qsizetype sent = 0;
    while (sent < resp.size()) {
        ssize_t const n = ::send(fd, resp.constData() + sent, static_cast<size_t>(resp.size() - sent), MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += n;
    }
    ::close(fd);
}

void runBeforeUnloadVerify(
    QQmlApplicationEngine& engine,
    BeforeUnloadFixtureServer const& server,
    QList<QQmlError> const& qmlWarnings)
{
    VerifyHarness h;
    QObject* rootObj = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(rootObj);
    auto* tabs = rootObj ? rootObj->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!window || !tabs || !config) {
        std::cerr << "ravel-shell: verify-before-unload missing window or tabManager\n";
        QCoreApplication::exit(1);
        return;
    }

    QString const base = server.baseUrl();
    QString const shotDir = qEnvironmentVariable("RAVEL_BEFORE_UNLOAD_SHOT_DIR").trimmed();

    auto bar = [&]() { return findVisibleItem(window->contentItem(), QStringLiteral("beforeUnloadBar")); };

    auto waitForTabProbe = [&](int tabId, QString const& probe, int timeoutMs = 15000) -> bool {
        return VerifyHarness::pumpUntil([&]() {
            auto* v = tabs->webViewForTab(tabId);
            return v && !v->isLoading() && VerifyHarness::evalJs(v, QStringLiteral("window.__probe || ''"), 800) == probe;
        }, timeoutMs);
    };

    auto openAndActivate = [&](QString const& url, QString const& probe, bool clickActivate) -> int {
        int const tid = tabs->createTab(url, /*activate=*/true, -1, /*skipStartPage=*/true);
        bool const loaded = tid >= 0 && waitForTabProbe(tid, probe);
        if (!loaded)
            return -1;
        if (clickActivate) {
            if (!deliverClickActivation(window, tabs->webViewForTab(tid)))
                return -1;
        }
        return tid;
    };

    auto shootPrompt = [&](QString const& name) {
        if (shotDir.isEmpty())
            return;
        QDir().mkpath(shotDir);
        for (QString const& mode : { QStringLiteral("dark"), QStringLiteral("light") }) {
            config->setThemeMode(mode);
            VerifyHarness::pumpMs(350);
            window->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("%1-%2.png").arg(name, mode)));
        }
        config->setThemeMode(QStringLiteral("dark"));
        VerifyHarness::pumpMs(150);
    };

    // 1. Stay keeps tab, shows plain-English prompt, screenshots captured.
    int const stayTab = openAndActivate(base + QStringLiteral("/dirty?id=stay"), QStringLiteral("dirty-stay"), true);
    h.step(QStringLiteral("1.dirty-page-loaded-and-clicked"), stayTab >= 0);
    if (stayTab < 0) {
        QCoreApplication::exit(1);
        return;
    }

    h.step(QStringLiteral("2.requestCloseTab-accepted"), tabs->requestCloseTab(stayTab));
    bool const stayPromptShown = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 8000);
    auto* msgItem = findVisibleItem(window->contentItem(), QStringLiteral("beforeUnloadMessage"));
    auto* leaveBtn = findVisibleItem(window->contentItem(), QStringLiteral("beforeUnloadLeaveButton"));
    auto* stayBtn = findVisibleItem(window->contentItem(), QStringLiteral("beforeUnloadStayButton"));
    QString const msgText = msgItem ? msgItem->property("text").toString() : QString();
    bool const copyOk = stayPromptShown && msgText == QStringLiteral("This page has changes that may not be saved.")
        && leaveBtn && stayBtn
        && bar()->property("allowText").toString() == QStringLiteral("Leave")
        && bar()->property("denyText").toString() == QStringLiteral("Stay");
    h.step(QStringLiteral("3.prompt-bar-shown-and-copy"), copyOk, QStringLiteral("\"%1\"").arg(msgText));

    if (copyOk)
        shootPrompt(QStringLiteral("before-unload"));

    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "denyClicked");
    bool const barHiddenAfterStay = VerifyHarness::pumpUntil([&]() { return bar() == nullptr; }, 4000);
    VerifyHarness::pumpMs(400);
    h.step(QStringLiteral("4.stay-keeps-tab"), barHiddenAfterStay && tabs->tabById(stayTab) != nullptr && !server.hasBeacon(QStringLiteral("stay")));

    // 2. Leave closes tab and fires pagehide beacon.
    h.step(QStringLiteral("5.reclose-shows-prompt"),
        tabs->requestCloseTab(stayTab) && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 6000));
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "allowClicked");
    bool const stayClosed = VerifyHarness::pumpUntil([&]() { return tabs->tabById(stayTab) == nullptr; }, 8000);
    bool const stayBeacon = VerifyHarness::pumpUntil([&]() { return server.hasBeacon(QStringLiteral("stay")); }, 5000);
    h.step(QStringLiteral("6.leave-closes-and-fires-pagehide"), stayClosed && stayBeacon && !bar(),
        QStringLiteral("closed=%1 beacon=%2").arg(stayClosed).arg(stayBeacon));

    // 3. Clean page closes synchronously without prompting and still fires pagehide beacon.
    int const cleanTab = openAndActivate(base + QStringLiteral("/clean?id=clean"), QStringLiteral("clean-clean"), false);
    bool sawCleanPrompt = false;
    QMetaObject::Connection cleanConn = QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, tabs, [&](int tid) {
        if (tid == cleanTab)
            sawCleanPrompt = true;
    });
    bool const cleanReq = cleanTab >= 0 && tabs->requestCloseTab(cleanTab);
    bool const cleanRemovedSync = cleanReq && (tabs->tabById(cleanTab) == nullptr);
    bool const cleanBeacon = VerifyHarness::pumpUntil([&]() { return server.hasBeacon(QStringLiteral("clean")); }, 5000);
    QObject::disconnect(cleanConn);
    h.step(QStringLiteral("7.clean-page-no-prompt-fires-pagehide"), cleanRemovedSync && cleanBeacon && !sawCleanPrompt,
        QStringLiteral("sync=%1 beacon=%2").arg(cleanRemovedSync).arg(cleanBeacon));

    // 3b. Hung clean page (no beforeunload handler) must STILL close instantaneously!
    // Serve on an isolated loopback origin (127.0.0.2) so its spinning renderer cannot wedge
    // subsequent 127.0.0.1 steps.
    BeforeUnloadFixtureServer hungCleanServer;
    bool const hungCleanServerStarted = hungCleanServer.start(0x7f000002u);
    int const hungCleanTab = hungCleanServerStarted
        ? openAndActivate(hungCleanServer.baseUrl() + QStringLiteral("/hung-clean"), QStringLiteral("hung-clean"), false)
        : -1;
    auto* hungCleanView = hungCleanTab >= 0 ? tabs->webViewForTab(hungCleanTab) : nullptr;
    bool const hungCleanNeedsCheck = !hungCleanView || hungCleanView->needsBeforeUnloadCheck();
    VerifyHarness::pumpMs(450); // let setTimeout(..., 250) start spinning in WebContent
    QElapsedTimer hungCleanElapsed;
    hungCleanElapsed.start();
    bool const hungCleanReq = hungCleanTab >= 0 && tabs->requestCloseTab(hungCleanTab);
    qint64 const hungCleanMs = hungCleanElapsed.elapsed();
    bool const hungCleanRemovedSync = hungCleanReq && (tabs->tabById(hungCleanTab) == nullptr);
    h.step(QStringLiteral("7b.hung-clean-page-closes-instantly"),
        hungCleanServerStarted && hungCleanRemovedSync && !hungCleanNeedsCheck && hungCleanMs < 250,
        QStringLiteral("started=%1 sync=%2 needsCheck=%3 ms=%4")
            .arg(hungCleanServerStarted).arg(hungCleanRemovedSync).arg(hungCleanNeedsCheck).arg(hungCleanMs));

    // 4. Sleeping / unloading a dirty tab must NOT prompt.
    int const sleepTab = openAndActivate(base + QStringLiteral("/dirty?id=sleep"), QStringLiteral("dirty-sleep"), true);
    int const awakeAnchor = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
    VerifyHarness::pumpMs(100);
    bool sawSleepPrompt = false;
    QMetaObject::Connection sleepConn = QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, tabs, [&](int tid) {
        if (tid == sleepTab)
            sawSleepPrompt = true;
    });
    bool const unloaded = sleepTab >= 0 && tabs->unloadTab(sleepTab);
    VerifyHarness::pumpMs(350);
    QObject::disconnect(sleepConn);
    auto const* sleepEntry = tabs->tabById(sleepTab);
    h.step(QStringLiteral("8.unload-shows-no-prompt"), unloaded && !sawSleepPrompt && sleepEntry && !sleepEntry->isLoaded);
    tabs->closeTab(sleepTab);
    if (awakeAnchor >= 0)
        tabs->closeTab(awakeAnchor);

    // 5. Automation Space / agent tab shows prompt to user when closed.
    config->setAutomationEnabled(true);
    QString const personalWs = tabs->activeWorkspaceId();
    QString const autoWs = tabs->ensureAutomationSpace();
    int const agentTab = tabs->createAgentTab(autoWs, base + QStringLiteral("/dirty?id=agent"));
    tabs->switchWorkspace(autoWs);
    tabs->activateTab(agentTab);
    bool const agentLoaded = waitForTabProbe(agentTab, QStringLiteral("dirty-agent"))
        && deliverClickActivation(window, tabs->webViewForTab(agentTab));
    tabs->switchWorkspace(personalWs);
    VerifyHarness::pumpMs(120);
    bool const agentCloseReq = agentLoaded && tabs->requestCloseTab(agentTab);
    bool const agentPromptVisible = agentCloseReq && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 8000);
    bool const agentFocused = tabs->activeWorkspaceId() == autoWs && tabs->activeTabId() == agentTab;
    h.step(QStringLiteral("9.automation-space-tab-prompts"), agentPromptVisible && agentFocused,
        QStringLiteral("loaded=%1 req=%2 bar=%3 ws=%4 autoWs=%5 activeTab=%6 agentTab=%7 auto=%8 space=%9 eff=%10")
            .arg(agentLoaded)
            .arg(agentCloseReq)
            .arg(agentPromptVisible)
            .arg(tabs->activeWorkspaceId(), autoWs)
            .arg(tabs->activeTabId())
            .arg(agentTab)
            .arg(config->automationEnabled())
            .arg(config->automationSpaceEnabled())
            .arg(tabs->isAutomationSpaceEffectivelyEnabled()));
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "allowClicked");
    bool const agentClosed = VerifyHarness::pumpUntil([&]() { return tabs->tabById(agentTab) == nullptr; }, 8000);
    h.step(QStringLiteral("10.automation-space-leave-closes"), agentClosed);
    tabs->switchWorkspace(personalWs);

    // 5b. Navigation beforeunload: active user navigation prompts Stay/Leave; agent & hidden nav never stall.
    {
        int const navTab = openAndActivate(base + QStringLiteral("/dirty?id=navuser"), QStringLiteral("dirty-navuser"), true);
        auto* navView = navTab >= 0 ? tabs->webViewForTab(navTab) : nullptr;
        if (navView)
            navView->loadUrl(base + QStringLiteral("/clean?id=navuserdest"));
        bool const navPromptShown = navView && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 8000);
        if (auto* b = bar())
            QMetaObject::invokeMethod(b, "denyClicked");
        bool const navBarHidden = VerifyHarness::pumpUntil([&]() { return bar() == nullptr; }, 4000);
        VerifyHarness::pumpMs(300);
        QString const stayedProbe = VerifyHarness::evalJs(navView, QStringLiteral("window.__probe || ''"), 800);
        if (navView)
            navView->loadUrl(base + QStringLiteral("/clean?id=navuserdest"));
        bool const navPrompt2 = navView && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 8000);
        if (auto* b = bar())
            QMetaObject::invokeMethod(b, "allowClicked");
        bool const navCompleted = navPrompt2 && waitForTabProbe(navTab, QStringLiteral("clean-navuserdest"));
        if (navTab >= 0)
            tabs->closeTab(navTab);
        h.step(QStringLiteral("10b.visible-user-navigation-prompts"),
            navPromptShown && navBarHidden && stayedProbe == QStringLiteral("dirty-navuser") && navCompleted,
            QStringLiteral("shown=%1 stayProbe=%2 done=%3").arg(navPromptShown).arg(stayedProbe).arg(navCompleted));

        int const navAgentTab = tabs->createAgentTab(autoWs, base + QStringLiteral("/dirty?id=navagent1"));
        tabs->switchWorkspace(autoWs);
        tabs->activateTab(navAgentTab);
        bool const agentDirty1 = waitForTabProbe(navAgentTab, QStringLiteral("dirty-navagent1"))
            && deliverClickActivation(window, tabs->webViewForTab(navAgentTab));
        tabs->switchWorkspace(personalWs);
        VerifyHarness::pumpMs(100);

        auto* agentView = tabs->webViewForTab(navAgentTab);
        bool sawAgentNavPrompt = false;
        QMetaObject::Connection agentNavConn = agentView
            ? QObject::connect(agentView, &RavelWebViewItem::beforeUnloadRequested, tabs, [&]() {
                sawAgentNavPrompt = true;
            })
            : QMetaObject::Connection();
        QMetaObject::Connection agentPromptConn = QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, tabs, [&](int tid) {
            if (tid == navAgentTab)
                sawAgentNavPrompt = true;
        });
        if (agentDirty1 && agentView)
            agentView->loadUrlFromAgent(base + QStringLiteral("/clean?id=navagent1dest"));
        bool const hiddenAgentNavOk = agentDirty1 && waitForTabProbe(navAgentTab, QStringLiteral("clean-navagent1dest"))
            && !sawAgentNavPrompt && !bar();

        tabs->switchWorkspace(autoWs);
        tabs->activateTab(navAgentTab);
        if (agentView)
            agentView->loadUrlFromAgent(base + QStringLiteral("/dirty?id=navagent2"));
        bool const agentDirty2 = waitForTabProbe(navAgentTab, QStringLiteral("dirty-navagent2"))
            && deliverClickActivation(window, agentView);
        if (agentDirty2 && agentView)
            agentView->loadUrlFromAgent(base + QStringLiteral("/clean?id=navagent2dest"));
        bool const visibleAgentNavOk = agentDirty2 && waitForTabProbe(navAgentTab, QStringLiteral("clean-navagent2dest"))
            && !sawAgentNavPrompt && !bar();

        QObject::disconnect(agentNavConn);
        QObject::disconnect(agentPromptConn);
        tabs->switchWorkspace(personalWs);
        if (navAgentTab >= 0)
            tabs->closeTab(navAgentTab);
        h.step(QStringLiteral("10c.agent-navigation-auto-accepts"),
            hiddenAgentNavOk && visibleAgentNavOk,
            QStringLiteral("hiddenOk=%1 visibleOk=%2 prompt=%3").arg(hiddenAgentNavOk).arg(visibleAgentNavOk).arg(sawAgentNavPrompt));

        // 5c. Hidden USER tab navigation must NOT silently accept beforeunload (denies instead).
        int const hiddenUserTab = openAndActivate(base + QStringLiteral("/dirty?id=hiddenuser"), QStringLiteral("dirty-hiddenuser"), true);
        int const hiddenUserAnchor = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
        VerifyHarness::pumpMs(150);
        auto* hiddenUserView = hiddenUserTab >= 0 ? tabs->webViewForTab(hiddenUserTab) : nullptr;
        bool sawHiddenUserPrompt = false;
        QMetaObject::Connection huViewConn = hiddenUserView
            ? QObject::connect(hiddenUserView, &RavelWebViewItem::beforeUnloadRequested, tabs, [&]() {
                sawHiddenUserPrompt = true;
            })
            : QMetaObject::Connection();
        QMetaObject::Connection huTabConn = QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, tabs, [&](int tid) {
            if (tid == hiddenUserTab)
                sawHiddenUserPrompt = true;
        });
        bool const huWasHiddenAndDirty = hiddenUserView && !hiddenUserView->isVisible() && hiddenUserView->needsBeforeUnloadCheck();
        if (huWasHiddenAndDirty)
            hiddenUserView->loadUrl(base + QStringLiteral("/clean?id=hiddenuserdest"));
        VerifyHarness::pumpMs(600);
        QString const huProbe = VerifyHarness::evalJs(hiddenUserView, QStringLiteral("window.__probe || ''"), 800);
        bool const huKept = huWasHiddenAndDirty && huProbe == QStringLiteral("dirty-hiddenuser")
            && !sawHiddenUserPrompt && !bar() && !server.hasBeacon(QStringLiteral("hiddenuser"));
        h.step(QStringLiteral("10d.hidden-user-tab-navigation-denies"), huKept,
            QStringLiteral("hiddenDirty=%1 probe=%2 prompt=%3 beacon=%4")
                .arg(huWasHiddenAndDirty).arg(huProbe).arg(sawHiddenUserPrompt)
                .arg(server.hasBeacon(QStringLiteral("hiddenuser"))));

        // 5d. Real AgentBridgeService `navigate` on a hidden dirty user tab denies with unsaved_changes.
        config->setSpaceAutomationTrust(personalWs, QStringLiteral("full-control"));
        config->addSpaceAutomationDomain(personalWs, QStringLiteral("127.0.0.1"));
        tabs->switchWorkspace(autoWs);
        VerifyHarness::pumpMs(100);
        AgentBridgeService bridge;
        bridge.setConfig(config);
        bridge.setTabManager(tabs);
        bool bridgeAnswered = false;
        QJsonObject bridgeResp;
        if (hiddenUserTab >= 0) {
            QJsonObject navCmd;
            navCmd.insert(QStringLiteral("tab_id"), hiddenUserTab);
            navCmd.insert(QStringLiteral("url"), base + QStringLiteral("/clean?id=agenthiddenuserdest"));
            bridge.handleCommand(QStringLiteral("navigate"), navCmd, [&](QJsonObject const& res) {
                bridgeResp = res;
                bridgeAnswered = true;
            });
            VerifyHarness::pumpUntil([&]() { return bridgeAnswered; }, 4000);
        }
        VerifyHarness::pumpMs(300);
        QString const bridgeStatus = bridgeResp.value(QStringLiteral("status")).toString();
        QString const bridgeReason = bridgeResp.value(QStringLiteral("reason")).toString();
        QString const bridgeProbe = VerifyHarness::evalJs(hiddenUserView, QStringLiteral("window.__probe || ''"), 800);
        bool const bridgeDeniedOk = bridgeAnswered
            && bridgeStatus == QStringLiteral("denied")
            && bridgeReason == QStringLiteral("unsaved_changes")
            && bridgeProbe == QStringLiteral("dirty-hiddenuser")
            && !sawHiddenUserPrompt && !bar()
            && !server.hasBeacon(QStringLiteral("hiddenuser"));
        h.step(QStringLiteral("10e.agent-bridge-navigate-hidden-user-tab-denies"), bridgeDeniedOk,
            QStringLiteral("answered=%1 status=%2 reason=%3 probe=%4 beacon=%5")
                .arg(bridgeAnswered).arg(bridgeStatus, bridgeReason, bridgeProbe)
                .arg(server.hasBeacon(QStringLiteral("hiddenuser"))));
        config->setSpaceAutomationTrust(personalWs, QStringLiteral("off"));
        config->setSpaceAutomationAllowedDomains(personalWs, {});
        tabs->switchWorkspace(personalWs);
        VerifyHarness::pumpMs(80);

        QObject::disconnect(huViewConn);
        QObject::disconnect(huTabConn);
        if (hiddenUserTab >= 0)
            tabs->closeTab(hiddenUserTab);
        if (hiddenUserAnchor >= 0)
            tabs->closeTab(hiddenUserAnchor);
    }

    // 6. Hung beforeunload page times out and closes cleanly.
    // Serve on an isolated loopback origin (127.0.0.3) so its hung beforeunload handler cannot
    // affect subsequent 127.0.0.1 quit-path checks.
    BeforeUnloadFixtureServer hangDirtyServer;
    bool const hangDirtyServerStarted = hangDirtyServer.start(0x7f000003u);
    tabs->setCloseTimeoutMsForTesting(800);
    int const hangTab = hangDirtyServerStarted
        ? openAndActivate(hangDirtyServer.baseUrl() + QStringLiteral("/hang"), QStringLiteral("hang"), true)
        : -1;
    bool const hangReq = hangTab >= 0 && tabs->requestCloseTab(hangTab);
    QElapsedTimer hangElapsed;
    hangElapsed.start();
    bool const hangClosed = hangReq && VerifyHarness::pumpUntil([&]() { return tabs->tabById(hangTab) == nullptr; }, 6000);
    qint64 const hangMs = hangElapsed.elapsed();
    tabs->setCloseTimeoutMsForTesting(3000);
    h.step(QStringLiteral("11.hung-page-times-out"),
        hangDirtyServerStarted && hangClosed && hangMs >= 600,
        QStringLiteral("started=%1 ms=%2").arg(hangDirtyServerStarted).arg(hangMs));

    // 7. Multi-tab window close: Leave+Stay cancels, then Leave+Leave drains all & approves.
    int const q1 = openAndActivate(base + QStringLiteral("/dirty?id=q1"), QStringLiteral("dirty-q1"), true);
    int const q2 = openAndActivate(base + QStringLiteral("/dirty?id=q2"), QStringLiteral("dirty-q2"), true);
    int const q3 = tabs->createTab(base + QStringLiteral("/clean?id=q3"), false, -1, true);
    bool const q3Loaded = q3 >= 0 && waitForTabProbe(q3, QStringLiteral("clean-q3"));
    tabs->activateTab(q1);
    VerifyHarness::pumpMs(150);

    int cancelledCount = 0;
    int approvedCount = 0;
    QStringList promptedQuitIds;
    QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, tabs, [&](int tid) {
        promptedQuitIds.append(QString::number(tid));
    });
    QObject::connect(tabs, &TabManager::windowCloseCancelled, tabs, [&]() { ++cancelledCount; });
    QObject::connect(tabs, &TabManager::windowCloseApproved, tabs, [&]() { ++approvedCount; });
    QGuiApplication::setQuitOnLastWindowClosed(false);

    bool const q1NeedsCheck = tabs->webViewForTab(q1) && tabs->webViewForTab(q1)->needsBeforeUnloadCheck();
    bool const q2NeedsCheck = tabs->webViewForTab(q2) && tabs->webViewForTab(q2)->needsBeforeUnloadCheck();

    window->close();
    bool const q1Prompt = VerifyHarness::pumpUntil([&]() { return tabs->activeTabId() == q1 && bar() != nullptr; }, 8000);
    bool const notClosingYet = !window->property("mainWindowClosing").toBool();
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "allowClicked");
    bool const q2Prompt = VerifyHarness::pumpUntil([&]() { return tabs->activeTabId() == q2 && bar() != nullptr; }, 8000);
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "denyClicked");
    bool const quitCancelled = VerifyHarness::pumpUntil([&]() { return cancelledCount == 1; }, 6000);
    VerifyHarness::pumpMs(300);
    h.step(QStringLiteral("12.quit-stay-cancels"),
        q1Prompt && notClosingYet && q2Prompt && quitCancelled
            && q3Loaded && !bar() && !window->property("mainWindowClosing").toBool()
            && tabs->tabById(q1) && tabs->tabById(q2) && tabs->tabById(q3)
            && !server.hasBeacon(QStringLiteral("q1")) && !server.hasBeacon(QStringLiteral("q2")) && !server.hasBeacon(QStringLiteral("q3")),
        QStringLiteral("q1=%1 q2=%2 q3=%3 q3Loaded=%4 q1Chk=%5 q2Chk=%6 q1P=%7 notCl=%8 q2P=%9 qCan=%10 cancelCnt=%11 appCnt=%12 prompts=[%13] beacons=%14")
            .arg(q1).arg(q2).arg(q3).arg(q3Loaded)
            .arg(q1NeedsCheck).arg(q2NeedsCheck)
            .arg(q1Prompt).arg(notClosingYet).arg(q2Prompt).arg(quitCancelled)
            .arg(cancelledCount).arg(approvedCount)
            .arg(promptedQuitIds.join(QStringLiteral(",")))
            .arg(server.beaconsSnapshot().join(QStringLiteral(","))));

    promptedQuitIds.clear();
    tabs->activateTab(q1);
    VerifyHarness::pumpMs(100);
    window->close();
    bool const q1Prompt2 = VerifyHarness::pumpUntil([&]() { return tabs->activeTabId() == q1 && bar() != nullptr; }, 8000);
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "allowClicked");
    bool const q2Prompt2 = VerifyHarness::pumpUntil([&]() { return tabs->activeTabId() == q2 && bar() != nullptr; }, 8000);
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "allowClicked");
    bool const quitApproved = VerifyHarness::pumpUntil([&]() {
        return approvedCount == 1 && window->property("mainWindowClosing").toBool();
    }, 10000);
    bool const allQuitBeacons = VerifyHarness::pumpUntil([&]() {
        return server.hasBeacon(QStringLiteral("q1"))
            && server.hasBeacon(QStringLiteral("q2"))
            && server.hasBeacon(QStringLiteral("q3"));
    }, 6000);
    bool const tabsPreservedForSave = tabs->tabById(q1) && tabs->tabById(q2) && tabs->tabById(q3);
    h.step(QStringLiteral("13.quit-leave-drains-pagehide-and-preserves-tabs"),
        q1Prompt2 && q2Prompt2 && quitApproved && allQuitBeacons && tabsPreservedForSave,
        QStringLiteral("q1P2=%1 q2P2=%2 approved=%3 closing=%4 prompts=[%5] beacons=%6 preserved=%7")
            .arg(q1Prompt2).arg(q2Prompt2)
            .arg(approvedCount)
            .arg(window->property("mainWindowClosing").toBool())
            .arg(promptedQuitIds.join(QStringLiteral(",")))
            .arg(server.beaconsSnapshot().join(QStringLiteral(",")))
            .arg(tabsPreservedForSave));

    h.step(QStringLiteral("14.zero-qml-warnings"), qmlWarnings.isEmpty(),
        qmlWarnings.isEmpty() ? QString() : qmlWarnings.first().toString());

    hungCleanServer.stop();
    hangDirtyServer.stop();
    std::cout << "ravel-shell: verify-before-unload summary: failures=" << h.failures << "\n" << std::flush;
    QCoreApplication::exit(h.failures == 0 ? 0 : 1);
}

} // namespace Ravel
