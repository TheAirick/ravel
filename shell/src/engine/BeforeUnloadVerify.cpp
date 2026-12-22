#include "engine/BeforeUnloadVerify.h"

#include "automation/AgentBridgeService.h"
#include "config/RavelConfig.h"
#include "config/UpdateWatcher.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/TabLifecycleManager.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"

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
#include <QUrl>
#include <QUrlQuery>

#include <arpa/inet.h>
#include <functional>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace Ravel {

namespace {

QByteArray htmlResponse(QByteArray const& body)
{
    return QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                             "Connection: close\r\nContent-Length: ")
        + QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body;
}

void sendAndClose(int fd, QByteArray const& resp)
{
    qsizetype sent = 0;
    while (sent < resp.size()) {
        ssize_t const n = ::send(fd, resp.constData() + sent, static_cast<size_t>(resp.size() - sent), MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += n;
    }
    ::close(fd);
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

// Sends the closing notification on pagehide, then holds the page in pagehide until the server has it.
// Ladybird ends a closed tab's process without waiting for its sendBeacon() requests, so on a busy PC
// one that is still connecting is lost (RAV-106, docs/upstream/ladybird-closing-beacon-lost.md). The
// server answers /delivered only once the beacon is in, so nothing here depends on winning that race,
// and a page that sends no beacon still fails its step.
QByteArray pagehideBeaconScript(QByteArray const& tag)
{
    return QByteArrayLiteral("window.addEventListener('pagehide',function(){if(window.__sent)return;window.__sent=true;"
                             "navigator.sendBeacon('/beacon?id=")
        + tag
        + QByteArrayLiteral("&ev=pagehide','ok');"
                            "var held=new XMLHttpRequest();held.open('GET','/delivered?id=")
        + tag
        + QByteArrayLiteral("',false);try{held.send();}catch(e){}});");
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
                            "window.addEventListener('beforeunload',function(e){e.preventDefault();e.returnValue='';});")
        + pagehideBeaconScript(tag)
        + QByteArrayLiteral("</script></body></html>");
}

QByteArray cleanPageHtml(QByteArray const& tag)
{
    return QByteArrayLiteral(
               "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Saved Page</title>"
               "<style>html,body{margin:0;height:100%;background:#0f172a;color:#e2e8f0;font:16px sans-serif;padding:40px;}</style>"
               "</head><body><h1>Clean Page</h1><script>window.__probe='clean-")
        + tag
        + QByteArrayLiteral("';window.__sent=false;")
        + pagehideBeaconScript(tag)
        + QByteArrayLiteral("</script></body></html>");
}

QByteArray hangPageHtml()
{
    return QByteArrayLiteral(
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Hung Unload</title>"
        "<style>html,body{margin:0;height:100%;}</style></head>"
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

QByteArray shadowComposerPageHtml(QByteArray const& tag, QByteArray const& mode)
{
    return QByteArrayLiteral(
               "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Shadow Composer</title>"
               "<style>"
               "html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#f8fafc;}"
               "shreddit-like-composer{display:block;width:100%;height:100%;}"
               "</style></head><body>"
               "<shreddit-like-composer id=\"comp\"></shreddit-like-composer>"
               "<script>"
               "window.__probe='shadow-")
        + tag
        + QByteArrayLiteral("';window.__mode='")
        + mode
        + QByteArrayLiteral("';window.__hasHandler=false;window.__beforeUnloadFired=0;window.__escCount=0;window.__blurOnEsc=false;window.__sent=false;")
        + pagehideBeaconScript(tag)
        + QByteArrayLiteral("class ShredditLikeComposer extends HTMLElement{"
                            "constructor(){super();const r=this.attachShadow({mode:'open'});"
                            "const ed=document.createElement('div');ed.id='ed';ed.contentEditable='true';"
                            "ed.style.cssText='width:100vw;height:100vh;box-sizing:border-box;padding:24px;outline:none;font:16px sans-serif;';"
                            "r.appendChild(ed);this._ed=ed;"
                            "ed.addEventListener('keydown',function(ev){if(ev.key==='Escape'){window.__escCount++;if(window.__blurOnEsc)ed.blur();}});"
                            "ed.addEventListener('input',()=>{"
                            "if(window.__hasHandler)return;"
                            "if((ed.textContent||'').trim().length===0)return;"
                            "window.__hasHandler=true;"
                            "const m=window.__mode;"
                            "if(m==='spa-pushstate'){history.pushState({draft:true},'','/r/test/comments/draft-'+")
        + QByteArrayLiteral("'") + tag + QByteArrayLiteral("');}"
                            "if(m==='prevent-only'||m==='autofocus'){"
                            "window.addEventListener('beforeunload',function(e){window.__beforeUnloadFired++;e.preventDefault();});"
                            "}else if(m==='return-value-nonempty'){"
                            "window.addEventListener('beforeunload',function(e){window.__beforeUnloadFired++;e.returnValue='unsaved';});"
                            "}else if(m==='return-value-empty-only'){"
                            "window.addEventListener('beforeunload',function(e){window.__beforeUnloadFired++;e.returnValue='';});"
                            "}else if(m==='onbeforeunload-empty'){"
                            "window.onbeforeunload=function(){window.__beforeUnloadFired++;return '';};"
                            "}else if(m==='onbeforeunload-text'){"
                            "window.onbeforeunload=function(){window.__beforeUnloadFired++;return 'unsaved';};"
                            "}else if(m==='body-onbeforeunload'){"
                            "document.body.onbeforeunload=function(){window.__beforeUnloadFired++;return 'unsaved';};"
                            "}else{"
                            "window.addEventListener('beforeunload',function(e){window.__beforeUnloadFired++;e.preventDefault();e.returnValue='';});"
                            "}});}}"
                            "customElements.define('shreddit-like-composer',ShredditLikeComposer);"
                            "window.__edText=function(){const c=document.getElementById('comp');return c&&c._ed?(c._ed.textContent||''):'';};"
                            "window.__userActive=function(){return Boolean(navigator.userActivation&&navigator.userActivation.hasBeenActive);};"
                            "if(window.__mode==='autofocus'){const c=document.getElementById('comp');if(c&&c._ed)c._ed.focus();}"
                            "</script></body></html>");
}

QByteArray iframeHostPageHtml(QByteArray const& tag, QByteArray const& iframeSrc)
{
    return QByteArrayLiteral(
               "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Iframe Host</title>"
               "<style>html,body,iframe{margin:0;padding:0;width:100%;height:100%;border:0;display:block;}</style>"
               "</head><body><iframe id=\"child\" src=\"")
        + iframeSrc
        + QByteArrayLiteral("\"></iframe><script>window.__probe='iframe-")
        + tag
        + QByteArrayLiteral("';window.__iframeLoaded=false;"
                            "document.getElementById('child').addEventListener('load',function(){window.__iframeLoaded=true;});"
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

QByteArray cleanMode(QString const& raw)
{
    QByteArray out;
    for (QChar const c : raw) {
        if ((c.isLetterOrNumber() || c == QLatin1Char('-')) && c.unicode() < 128)
            out.append(static_cast<char>(c.unicode()));
    }
    return out.isEmpty() ? QByteArrayLiteral("prevent-and-empty") : out.left(32);
}

void sendRealText(QQuickWindow* window, QString const& text)
{
    if (!window)
        return;
    for (QChar const ch : text) {
        int qtKey = Qt::Key_unknown;
        Qt::KeyboardModifiers mods = Qt::NoModifier;
        if (ch == QLatin1Char(' ')) {
            qtKey = Qt::Key_Space;
        } else if (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) {
            qtKey = Qt::Key_A + (ch.unicode() - 'a');
        } else if (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) {
            qtKey = Qt::Key_A + (ch.unicode() - 'A');
            mods = Qt::ShiftModifier;
        } else if (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) {
            qtKey = Qt::Key_0 + (ch.unicode() - '0');
        }
        QString const s(ch);
        QKeyEvent press(QEvent::KeyPress, qtKey, mods, s);
        QKeyEvent release(QEvent::KeyRelease, qtKey, mods, s);
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
        VerifyHarness::pumpMs(35);
    }
}

void sendCtrlW(QQuickWindow* window)
{
    if (!window)
        return;
    QKeyEvent press(QEvent::KeyPress, Qt::Key_W, Qt::ControlModifier, QStringLiteral("w"));
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_W, Qt::ControlModifier, QStringLiteral("w"));
    QCoreApplication::sendEvent(window, &press);
    QCoreApplication::sendEvent(window, &release);
}

bool activateWindowAndWait(QQuickWindow* targetWin)
{
    if (!targetWin)
        return false;
    targetWin->requestActivate();
    return VerifyHarness::pumpUntil([&]() {
        return QGuiApplication::focusWindow() == targetWin;
    }, 1500);
}

void clickWebViewCenter(QQuickWindow* window, RavelWebViewItem* view)
{
    if (!window || !view)
        return;
    QPointF const center = view->mapToScene(QPointF(view->width() * 0.5, view->height() * 0.5));
    QMouseEvent press(QEvent::MouseButtonPress, center, center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, center, center, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &press);
    QCoreApplication::sendEvent(window, &release);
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
    for (int const waiting : std::as_const(m_waitingForBeacon))
        ::close(waiting);
    m_waitingForBeacon.clear();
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

    QByteArray const noContent = QByteArrayLiteral("HTTP/1.1 204 No Content\r\nCache-Control: no-store\r\n"
                                                   "Connection: close\r\nContent-Length: 0\r\n\r\n");
    QByteArray resp;
    if (path == "/dirty") {
        resp = htmlResponse(dirtyPageHtml(tag));
    } else if (path == "/clean") {
        resp = htmlResponse(cleanPageHtml(tag));
    } else if (path == "/hang") {
        resp = htmlResponse(hangPageHtml());
    } else if (path == "/hung-clean") {
        resp = htmlResponse(hungCleanPageHtml());
    } else if (path == "/shadow-composer") {
        QByteArray const mode = cleanMode(query.queryItemValue(QStringLiteral("mode")));
        resp = htmlResponse(shadowComposerPageHtml(tag, mode));
    } else if (path == "/iframe-host") {
        QByteArray const iframeSrc = query.queryItemValue(QStringLiteral("src"), QUrl::FullyDecoded).toUtf8();
        resp = htmlResponse(iframeHostPageHtml(tag, iframeSrc));
    } else if (path == "/beacon") {
        QString const id = QString::fromLatin1(tag);
        QString const ev = query.queryItemValue(QStringLiteral("ev"));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_beacons.append(id + QLatin1Char(':') + ev);
        }
        resp = noContent;
        for (int const waiting : m_waitingForBeacon.values(id))
            sendAndClose(waiting, noContent);
        m_waitingForBeacon.remove(id);
    } else if (path == "/delivered") {
        QString const id = QString::fromLatin1(tag);
        if (!hasBeacon(id)) {
            m_waitingForBeacon.insert(id, fd);
            return;
        }
        resp = noContent;
    } else {
        resp = QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    }

    sendAndClose(fd, resp);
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

    waitForEnginePlatformFeatures();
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
        // RAV-49: enable signed-in pages on personalWs for this check so resolveTargetTab authorizes
        // the shared-logins user tab and handleNavigate actually exercises its unsaved_changes guard.
        config->setSpaceAutomationTrust(personalWs, QStringLiteral("full-control"));
        config->addSpaceAutomationDomain(personalWs, QStringLiteral("127.0.0.1"));
        config->setSpaceAutomationAllowAuth(personalWs, true);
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
        config->setSpaceAutomationAllowAuth(personalWs, false);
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

    // 6b. RAV-73 real-sites follow-up: realistic input into Shadow DOM contenteditable composer,
    // dynamic beforeunload registration on input, real Ctrl+W shortcut, handler variants, iframes,
    // and UI close triggers (TabRow X and middle-click).
    {
        window->requestActivate();
        VerifyHarness::pumpMs(80);

        // 11b. Shadow DOM contenteditable + click + real typing (including 'f') + dynamic listener + Ctrl+W.
        int const shTab = openAndActivate(
            base + QStringLiteral("/shadow-composer?id=sh1&mode=prevent-and-empty"),
            QStringLiteral("shadow-sh1"),
            false);
        auto* shView = shTab >= 0 ? tabs->webViewForTab(shTab) : nullptr;
        bool const cleanBeforeTyping = shView && !shView->needsBeforeUnloadCheck();
        if (shView) {
            shView->forceActiveFocus();
            VerifyHarness::pumpMs(60);
            clickWebViewCenter(window, shView);
            VerifyHarness::pumpMs(100);
            sendRealText(window, QStringLiteral("hello from draft"));
        }
        bool const shTypedAndArmed = shView && VerifyHarness::pumpUntil([&]() {
            return VerifyHarness::evalJs(shView, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("draft"))
                && VerifyHarness::evalJs(shView, QStringLiteral("String(window.__hasHandler)"), 600) == QStringLiteral("true")
                && shView->needsBeforeUnloadCheck();
        }, 5000);
        QString const shText = VerifyHarness::evalJs(shView, QStringLiteral("window.__edText()"), 600);
        QString const shActive = VerifyHarness::evalJs(shView, QStringLiteral("String(window.__userActive())"), 600);
        bool const shFocusedBeforeCtrlW = shView && shView->hasActiveFocus();
        if (shTypedAndArmed)
            sendCtrlW(window);
        bool const shPromptShown = shTypedAndArmed && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 6000);
        if (auto* b = bar())
            QMetaObject::invokeMethod(b, "denyClicked");
        bool const shStayed = shPromptShown && VerifyHarness::pumpUntil([&]() { return bar() == nullptr; }, 4000)
            && tabs->tabById(shTab) != nullptr;
        if (shStayed) {
            shView->forceActiveFocus();
            VerifyHarness::pumpMs(50);
            sendCtrlW(window);
        }
        bool const shPrompt2 = shStayed && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 6000);
        if (auto* b = bar())
            QMetaObject::invokeMethod(b, "allowClicked");
        bool const shClosed = shPrompt2 && VerifyHarness::pumpUntil([&]() { return tabs->tabById(shTab) == nullptr; }, 6000);
        h.step(QStringLiteral("11b.shadow-dom-contenteditable-typing-ctrl-w"),
            cleanBeforeTyping && shTypedAndArmed && shActive == QStringLiteral("true")
                && shFocusedBeforeCtrlW && shPromptShown && shStayed && shClosed,
            QStringLiteral("cleanPre=%1 armed=%2 text=\"%3\" active=%4 focus=%5 p1=%6 stay=%7 closed=%8")
                .arg(cleanBeforeTyping).arg(shTypedAndArmed).arg(shText, shActive)
                .arg(shFocusedBeforeCtrlW).arg(shPromptShown).arg(shStayed).arg(shClosed));
        if (tabs->tabById(shTab))
            tabs->closeTab(shTab);

        // 11c. Keyboard-only user activation (NO mouse click) into auto-focused Shadow DOM contenteditable + Ctrl+W.
        int const kbTab = openAndActivate(
            base + QStringLiteral("/shadow-composer?id=kb1&mode=autofocus"),
            QStringLiteral("shadow-kb1"),
            false);
        auto* kbView = kbTab >= 0 ? tabs->webViewForTab(kbTab) : nullptr;
        if (kbView) {
            kbView->forceActiveFocus();
            VerifyHarness::pumpMs(100);
            sendRealText(window, QStringLiteral("keys only"));
        }
        bool const kbArmed = kbView && VerifyHarness::pumpUntil([&]() {
            return VerifyHarness::evalJs(kbView, QStringLiteral("String(window.__hasHandler)"), 600) == QStringLiteral("true")
                && kbView->needsBeforeUnloadCheck();
        }, 5000);
        QString const kbText = VerifyHarness::evalJs(kbView, QStringLiteral("window.__edText()"), 600);
        QString const kbActive = VerifyHarness::evalJs(kbView, QStringLiteral("String(window.__userActive())"), 600);
        if (kbArmed)
            sendCtrlW(window);
        bool const kbPrompt = kbArmed && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 6000);
        if (auto* b = bar())
            QMetaObject::invokeMethod(b, "allowClicked");
        bool const kbClosed = kbPrompt && VerifyHarness::pumpUntil([&]() { return tabs->tabById(kbTab) == nullptr; }, 6000);
        h.step(QStringLiteral("11c.keyboard-only-activation-ctrl-w"),
            kbArmed && kbActive == QStringLiteral("true") && kbPrompt && kbClosed,
            QStringLiteral("armed=%1 text=\"%2\" active=%3 prompt=%4 closed=%5")
                .arg(kbArmed).arg(kbText, kbActive).arg(kbPrompt).arg(kbClosed));
        if (tabs->tabById(kbTab))
            tabs->closeTab(kbTab);

        // 11d. Handler registration variants via real typing + Ctrl+W.
        struct VariantCase {
            char const* id;
            char const* mode;
            bool expectPrompt;
        };
        VariantCase const variants[] = {
            { "v1", "prevent-only", true },
            { "v2", "return-value-nonempty", true },
            { "v3", "onbeforeunload-empty", true },
            { "v4", "onbeforeunload-text", true },
            { "v5", "body-onbeforeunload", true },
            { "v6", "spa-pushstate", true },
            { "v7", "return-value-empty-only", false },
        };
        bool allVariantsOk = true;
        QStringList variantReport;
        for (auto const& vc : variants) {
            int const vt = openAndActivate(
                base + QStringLiteral("/shadow-composer?id=%1&mode=%2").arg(QLatin1String(vc.id), QLatin1String(vc.mode)),
                QStringLiteral("shadow-%1").arg(QLatin1String(vc.id)),
                false);
            auto* vv = vt >= 0 ? tabs->webViewForTab(vt) : nullptr;
            if (vv) {
                vv->forceActiveFocus();
                VerifyHarness::pumpMs(50);
                clickWebViewCenter(window, vv);
                VerifyHarness::pumpMs(80);
                sendRealText(window, QStringLiteral("abc"));
            }
            bool const armed = vv && VerifyHarness::pumpUntil([&]() {
                return VerifyHarness::evalJs(vv, QStringLiteral("String(window.__hasHandler)"), 600) == QStringLiteral("true")
                    && vv->needsBeforeUnloadCheck();
            }, 4000);
            bool needsChk = vv && vv->needsBeforeUnloadCheck();
            if (armed)
                sendCtrlW(window);
            bool prompt = false;
            bool closed = false;
            if (vc.expectPrompt) {
                prompt = armed && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
                if (auto* b = bar())
                    QMetaObject::invokeMethod(b, "allowClicked");
                closed = prompt && VerifyHarness::pumpUntil([&]() { return tabs->tabById(vt) == nullptr; }, 5000);
            } else {
                closed = armed && VerifyHarness::pumpUntil([&]() { return tabs->tabById(vt) == nullptr; }, 5000);
                prompt = (bar() != nullptr);
            }
            bool const ok = armed && needsChk && (prompt == vc.expectPrompt) && closed;
            if (!ok)
                allVariantsOk = false;
            variantReport.append(QStringLiteral("%1:armed=%2,chk=%3,p=%4,cl=%5")
                .arg(QLatin1String(vc.mode)).arg(armed).arg(needsChk).arg(prompt).arg(closed));
            if (tabs->tabById(vt))
                tabs->closeTab(vt);
        }
        h.step(QStringLiteral("11d.beforeunload-handler-variants"), allVariantsOk, variantReport.join(QStringLiteral(" | ")));

        // 11e. Same-origin and cross-origin iframe handlers via click + typing + Ctrl+W.
        BeforeUnloadFixtureServer crossOriginServer;
        bool const crossOriginStarted = crossOriginServer.start(0x7f000004u);
        auto runIframeCase = [&](QString const& tag, QString const& childUrl, QString& outDetail) -> bool {
            QString const encoded = QString::fromLatin1(QUrl::toPercentEncoding(childUrl));
            int const ft = openAndActivate(
                base + QStringLiteral("/iframe-host?id=%1&src=%2").arg(tag, encoded),
                QStringLiteral("iframe-%1").arg(tag),
                false);
            auto* fv = ft >= 0 ? tabs->webViewForTab(ft) : nullptr;
            bool const childLoaded = fv && VerifyHarness::pumpUntil([&]() {
                return VerifyHarness::evalJs(fv, QStringLiteral("String(window.__iframeLoaded)"), 600) == QStringLiteral("true");
            }, 6000);
            if (childLoaded) {
                fv->forceActiveFocus();
                VerifyHarness::pumpMs(60);
                clickWebViewCenter(window, fv);
                VerifyHarness::pumpMs(100);
                sendRealText(window, QStringLiteral("frame text"));
            }
            bool const needsChk = childLoaded && VerifyHarness::pumpUntil([&]() {
                return fv->needsBeforeUnloadCheck();
            }, 4000);
            if (needsChk)
                sendCtrlW(window);
            bool const prompt = needsChk && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 6000);
            if (auto* b = bar())
                QMetaObject::invokeMethod(b, "allowClicked");
            bool const closed = prompt && VerifyHarness::pumpUntil([&]() { return tabs->tabById(ft) == nullptr; }, 6000);
            outDetail = QStringLiteral("loaded=%1 chk=%2 prompt=%3 closed=%4").arg(childLoaded).arg(needsChk).arg(prompt).arg(closed);
            if (tabs->tabById(ft))
                tabs->closeTab(ft);
            return childLoaded && needsChk && prompt && closed;
        };
        QString sameDetail;
        bool const sameOk = runIframeCase(QStringLiteral("same"), base + QStringLiteral("/shadow-composer?id=if1&mode=prevent-and-empty"), sameDetail);
        h.step(QStringLiteral("11e.same-origin-iframe-beforeunload-ctrl-w"), sameOk, sameDetail);

        QString crossDetail;
        bool const crossOk = crossOriginStarted
            && runIframeCase(QStringLiteral("cross"), crossOriginServer.baseUrl() + QStringLiteral("/shadow-composer?id=if2&mode=prevent-and-empty"), crossDetail);
        h.step(QStringLiteral("11f.cross-origin-iframe-beforeunload-ctrl-w"), crossOk, crossDetail);
        crossOriginServer.stop();

        // 11g. UI close paths: TabRow X close button and TabRow middle-click.
        QString const prevCloseBehavior = config->closeButtonBehavior();
        config->setCloseButtonBehavior(QStringLiteral("close"));
        int const uiTab = openAndActivate(
            base + QStringLiteral("/shadow-composer?id=ui1&mode=prevent-and-empty"),
            QStringLiteral("shadow-ui1"),
            false);
        auto* uiView = uiTab >= 0 ? tabs->webViewForTab(uiTab) : nullptr;
        if (uiView) {
            uiView->forceActiveFocus();
            VerifyHarness::pumpMs(50);
            clickWebViewCenter(window, uiView);
            VerifyHarness::pumpMs(80);
            sendRealText(window, QStringLiteral("ui close"));
        }
        bool const uiArmed = uiView && VerifyHarness::pumpUntil([&]() {
            return uiView->needsBeforeUnloadCheck();
        }, 4000);
        auto* tabRowMouse = findVisibleItem(window->contentItem(), QStringLiteral("tabRowMouse_%1").arg(uiTab));
        auto* tabRowItem = tabRowMouse ? tabRowMouse->parentItem() : nullptr;
        QQuickItem* tabCloseMouse = nullptr;
        bool xPrompt = false;
        bool midPrompt = false;
        bool uiClosed = false;
        if (uiArmed && tabRowMouse) {
            // Test middle-click on TabRow
            QPointF const rowCenter = tabRowMouse->mapToScene(QPointF(tabRowMouse->width() * 0.4, tabRowMouse->height() * 0.5));
            QMouseEvent mPress(QEvent::MouseButtonPress, rowCenter, rowCenter, Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
            QMouseEvent mRel(QEvent::MouseButtonRelease, rowCenter, rowCenter, Qt::MiddleButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &mPress);
            QCoreApplication::sendEvent(window, &mRel);
            midPrompt = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
            if (auto* b = bar())
                QMetaObject::invokeMethod(b, "denyClicked");
            VerifyHarness::pumpUntil([&]() { return bar() == nullptr; }, 4000);
        }
        if (uiArmed && tabRowItem) {
            // Hover TabRow so close button becomes visible, then click X.
            tabRowItem->setProperty("forceHoverForTesting", true);
            VerifyHarness::pumpUntil([&]() {
                tabCloseMouse = findVisibleItem(window->contentItem(), QStringLiteral("tabCloseMouse_%1").arg(uiTab));
                return tabCloseMouse != nullptr;
            }, 1500);
            if (tabCloseMouse) {
                QPointF const xCenter = tabCloseMouse->mapToScene(QPointF(tabCloseMouse->width() * 0.5, tabCloseMouse->height() * 0.5));
                QMouseEvent xPress(QEvent::MouseButtonPress, xCenter, xCenter, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QMouseEvent xRel(QEvent::MouseButtonRelease, xCenter, xCenter, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &xPress);
                QCoreApplication::sendEvent(window, &xRel);
                xPrompt = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
                if (auto* b = bar())
                    QMetaObject::invokeMethod(b, "allowClicked");
                uiClosed = xPrompt && VerifyHarness::pumpUntil([&]() { return tabs->tabById(uiTab) == nullptr; }, 5000);
            }
        }
        config->setCloseButtonBehavior(prevCloseBehavior);
        h.step(QStringLiteral("11g.ui-tabrow-middle-click-and-x-prompt"),
            uiArmed && tabRowMouse && midPrompt && xPrompt && uiClosed,
            QStringLiteral("armed=%1 row=%2 midP=%3 xBtn=%4 xP=%5 closed=%6")
                .arg(uiArmed).arg(tabRowMouse != nullptr).arg(midPrompt).arg(tabCloseMouse != nullptr).arg(xPrompt).arg(uiClosed));
        if (tabs->tabById(uiTab))
            tabs->closeTab(uiTab);

        // 11h. RAV-73 reviewer gap: ShortcutOverride key path (verifies RavelWebViewItem does not
        // accept ShortcutOverride for Ctrl+W, so Qt's QShortcutMap delivers Ctrl+W to CoreShortcuts).
        {
            int const soTab = openAndActivate(
                base + QStringLiteral("/shadow-composer?id=so1&mode=prevent-and-empty"),
                QStringLiteral("shadow-so1"),
                false);
            auto* soView = soTab >= 0 ? tabs->webViewForTab(soTab) : nullptr;
            if (soView) {
                soView->forceActiveFocus();
                VerifyHarness::pumpMs(50);
                clickWebViewCenter(window, soView);
                VerifyHarness::pumpMs(80);
                sendRealText(window, QStringLiteral("override path"));
            }
            bool const soArmed = soView && VerifyHarness::pumpUntil([&]() {
                return soView->needsBeforeUnloadCheck();
            }, 4000);
            bool overrideIgnored = false;
            bool soPrompt = false;
            bool soClosed = false;
            if (soArmed) {
                soView->forceActiveFocus();
                VerifyHarness::pumpMs(30);
                QKeyEvent overrideEvt(QEvent::ShortcutOverride, Qt::Key_W, Qt::ControlModifier, QStringLiteral("w"));
                overrideEvt.setAccepted(false);
                QCoreApplication::sendEvent(soView, &overrideEvt);
                overrideIgnored = !overrideEvt.isAccepted();
                sendCtrlW(window);
                soPrompt = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
                if (auto* b = bar())
                    QMetaObject::invokeMethod(b, "allowClicked");
                soClosed = soPrompt && VerifyHarness::pumpUntil([&]() { return tabs->tabById(soTab) == nullptr; }, 5000);
            }
            h.step(QStringLiteral("11h.shortcut-override-ctrl-w-path"),
                soArmed && overrideIgnored && soPrompt && soClosed,
                QStringLiteral("armed=%1 overrideIgnored=%2 prompt=%3 closed=%4")
                    .arg(soArmed).arg(overrideIgnored).arg(soPrompt).arg(soClosed));
            if (tabs->tabById(soTab))
                tabs->closeTab(soTab);
        }

        // 11i. Default unload-then-close mode for X: clicking X on a dirty tab asks Leave site
        // (Stay keeps it loaded with typed text; Leave unloads it and fires pagehide); a clean tab
        // still unloads immediately without prompting; Shift+X closes and prompts.
        {
            QString const prevBehavior = config->closeButtonBehavior();
            config->setCloseButtonBehavior(QStringLiteral("unload-then-close"));
            int const ulTab = openAndActivate(
                base + QStringLiteral("/shadow-composer?id=ul1&mode=prevent-and-empty"),
                QStringLiteral("shadow-ul1"),
                false);
            auto* ulView = ulTab >= 0 ? tabs->webViewForTab(ulTab) : nullptr;
            if (ulView) {
                ulView->forceActiveFocus();
                VerifyHarness::pumpMs(50);
                clickWebViewCenter(window, ulView);
                VerifyHarness::pumpMs(80);
                sendRealText(window, QStringLiteral("unload me"));
            }
            bool const ulArmed = ulView && VerifyHarness::pumpUntil([&]() {
                return ulView->needsBeforeUnloadCheck();
            }, 4000);
            auto* ulRowMouse = findVisibleItem(window->contentItem(), QStringLiteral("tabRowMouse_%1").arg(ulTab));
            auto* ulRow = ulRowMouse ? ulRowMouse->parentItem() : nullptr;
            QQuickItem* ulCloseMouse = nullptr;
            bool xPromptedStayKept = false;
            bool xLeaveUnloaded = false;
            if (ulArmed && ulRow) {
                ulRow->setProperty("forceHoverForTesting", true);
                VerifyHarness::pumpUntil([&]() {
                    ulCloseMouse = findVisibleItem(window->contentItem(), QStringLiteral("tabCloseMouse_%1").arg(ulTab));
                    return ulCloseMouse != nullptr;
                }, 1500);
                if (ulCloseMouse) {
                    QPointF const xc = ulCloseMouse->mapToScene(QPointF(ulCloseMouse->width() * 0.5, ulCloseMouse->height() * 0.5));
                    QMouseEvent p(QEvent::MouseButtonPress, xc, xc, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent r(QEvent::MouseButtonRelease, xc, xc, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(window, &p);
                    QCoreApplication::sendEvent(window, &r);
                    bool const ulPrompt = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
                    if (auto* b = bar())
                        QMetaObject::invokeMethod(b, "denyClicked");
                    bool const ulBarGone = ulPrompt && VerifyHarness::pumpUntil([&]() { return bar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                    auto const* stayEntry = tabs->tabById(ulTab);
                    xPromptedStayKept = ulBarGone && stayEntry != nullptr && stayEntry->isLoaded
                        && VerifyHarness::evalJs(ulView, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("unload me"));

                    if (xPromptedStayKept) {
                        QMouseEvent p2(QEvent::MouseButtonPress, xc, xc, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QMouseEvent r2(QEvent::MouseButtonRelease, xc, xc, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(window, &p2);
                        QCoreApplication::sendEvent(window, &r2);
                        bool const ulPrompt2 = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
                        if (auto* b = bar())
                            QMetaObject::invokeMethod(b, "allowClicked");
                        bool const becameUnloaded = ulPrompt2 && VerifyHarness::pumpUntil([&]() {
                            auto const* e = tabs->tabById(ulTab);
                            return e != nullptr && !e->isLoaded;
                        }, 5000);
                        bool const ulBeacon = VerifyHarness::pumpUntil([&]() {
                            return server.hasBeacon(QStringLiteral("ul1"));
                        }, 5000);
                        xLeaveUnloaded = becameUnloaded && ulBeacon && tabs->tabById(ulTab) != nullptr;
                    }
                }
            }
            // A closed tab's row animates out on top of the next one and would take its click.
            auto closeTabAndRow = [&](int tabId) {
                if (tabs->tabById(tabId))
                    tabs->closeTab(tabId);
                VerifyHarness::pumpUntil([&]() {
                    return findVisibleItem(window->contentItem(), QStringLiteral("tabRowMouse_%1").arg(tabId)) == nullptr;
                }, 5000);
            };
            closeTabAndRow(ulTab);

            // Clean tab in unload-then-close mode still unloads immediately without prompting.
            int const cleanUlTab = tabs->createTab(base + QStringLiteral("/clean?id=ulclean"), true, -1, true);
            bool const cleanUlLoaded = cleanUlTab >= 0 && waitForTabProbe(cleanUlTab, QStringLiteral("clean-ulclean"));
            auto* cleanUlRowMouse = cleanUlLoaded
                ? findVisibleItem(window->contentItem(), QStringLiteral("tabRowMouse_%1").arg(cleanUlTab))
                : nullptr;
            auto* cleanUlRow = cleanUlRowMouse ? cleanUlRowMouse->parentItem() : nullptr;
            QQuickItem* cleanUlCloseMouse = nullptr;
            bool cleanXUnloaded = false;
            if (cleanUlLoaded && cleanUlRow) {
                cleanUlRow->setProperty("forceHoverForTesting", true);
                VerifyHarness::pumpUntil([&]() {
                    cleanUlCloseMouse = findVisibleItem(window->contentItem(), QStringLiteral("tabCloseMouse_%1").arg(cleanUlTab));
                    return cleanUlCloseMouse != nullptr;
                }, 1500);
                if (cleanUlCloseMouse) {
                    QPointF const xc = cleanUlCloseMouse->mapToScene(QPointF(cleanUlCloseMouse->width() * 0.5, cleanUlCloseMouse->height() * 0.5));
                    QMouseEvent p(QEvent::MouseButtonPress, xc, xc, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent r(QEvent::MouseButtonRelease, xc, xc, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(window, &p);
                    QCoreApplication::sendEvent(window, &r);
                    VerifyHarness::pumpMs(150);
                    auto const* e = tabs->tabById(cleanUlTab);
                    cleanXUnloaded = (e != nullptr && !e->isLoaded && bar() == nullptr);
                }
            }
            closeTabAndRow(cleanUlTab);

            // Second dirty tab in unload-then-close mode: Shift+X closes and prompts.
            int const shxTab = openAndActivate(
                base + QStringLiteral("/shadow-composer?id=shx1&mode=prevent-and-empty"),
                QStringLiteral("shadow-shx1"),
                false);
            auto* shxView = shxTab >= 0 ? tabs->webViewForTab(shxTab) : nullptr;
            if (shxView) {
                shxView->forceActiveFocus();
                VerifyHarness::pumpMs(50);
                clickWebViewCenter(window, shxView);
                VerifyHarness::pumpMs(80);
                sendRealText(window, QStringLiteral("shift close"));
            }
            bool const shxArmed = shxView && VerifyHarness::pumpUntil([&]() {
                return shxView->needsBeforeUnloadCheck();
            }, 4000);
            auto* shxRowMouse = findVisibleItem(window->contentItem(), QStringLiteral("tabRowMouse_%1").arg(shxTab));
            auto* shxRow = shxRowMouse ? shxRowMouse->parentItem() : nullptr;
            QQuickItem* shxCloseMouse = nullptr;
            bool shiftXPrompt = false;
            bool shiftXClosed = false;
            if (shxArmed && shxRow) {
                shxRow->setProperty("forceHoverForTesting", true);
                VerifyHarness::pumpUntil([&]() {
                    shxCloseMouse = findVisibleItem(window->contentItem(), QStringLiteral("tabCloseMouse_%1").arg(shxTab));
                    return shxCloseMouse != nullptr;
                }, 1500);
                if (shxCloseMouse) {
                    QPointF const xc = shxCloseMouse->mapToScene(QPointF(shxCloseMouse->width() * 0.5, shxCloseMouse->height() * 0.5));
                    QMouseEvent p(QEvent::MouseButtonPress, xc, xc, Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier);
                    QMouseEvent r(QEvent::MouseButtonRelease, xc, xc, Qt::LeftButton, Qt::NoButton, Qt::ShiftModifier);
                    QCoreApplication::sendEvent(window, &p);
                    QCoreApplication::sendEvent(window, &r);
                    shiftXPrompt = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
                    if (auto* b = bar())
                        QMetaObject::invokeMethod(b, "allowClicked");
                    shiftXClosed = shiftXPrompt && VerifyHarness::pumpUntil([&]() { return tabs->tabById(shxTab) == nullptr; }, 5000);
                }
            }
            config->setCloseButtonBehavior(prevBehavior);
            h.step(QStringLiteral("11i.default-unload-then-close-x-vs-shift-x"),
                ulArmed && xPromptedStayKept && xLeaveUnloaded && cleanXUnloaded && shxArmed && shiftXPrompt && shiftXClosed,
                QStringLiteral("ulArmed=%1 stayKept=%2 leaveUnloaded=%3 cleanUnloaded=%4 shxArmed=%5 shiftXP=%6 shiftXCl=%7")
                    .arg(ulArmed).arg(xPromptedStayKept).arg(xLeaveUnloaded).arg(cleanXUnloaded)
                    .arg(shxArmed).arg(shiftXPrompt).arg(shiftXClosed));
            if (tabs->tabById(shxTab))
                tabs->closeTab(shxTab);
        }

        // 11j. RAV-73 reviewer gap: hover pop-out (StackPopover) close prompts on dirty member.
        {
            int const st1 = openAndActivate(
                base + QStringLiteral("/shadow-composer?id=st1&mode=prevent-and-empty"),
                QStringLiteral("shadow-st1"),
                false);
            auto* st1View = st1 >= 0 ? tabs->webViewForTab(st1) : nullptr;
            if (st1View) {
                st1View->forceActiveFocus();
                VerifyHarness::pumpMs(50);
                clickWebViewCenter(window, st1View);
                VerifyHarness::pumpMs(80);
                sendRealText(window, QStringLiteral("stack draft"));
            }
            bool const st1Armed = st1View && VerifyHarness::pumpUntil([&]() {
                return st1View->needsBeforeUnloadCheck();
            }, 4000);
            int const st2 = tabs->createTab(base + QStringLiteral("/clean?id=st2"), false, -1, true);
            tabs->moveTabToPinned(st1);
            tabs->moveTabToPinned(st2);
            QString const stackId = tabs->stackTabs(st1, st2);
            VerifyHarness::pumpMs(150);
            auto* stackPopover = rootObj->findChild<QObject*>(QStringLiteral("stackPopover"));
            auto* anchorItem = findVisibleItem(window->contentItem(), QStringLiteral("tabList"));
            bool popOpened = false;
            bool popMidPrompt = false;
            bool popClosed = false;
            if (st1Armed && !stackId.isEmpty() && stackPopover && anchorItem) {
                QMetaObject::invokeMethod(
                    stackPopover,
                    "openForStack",
                    Q_ARG(QVariant, stackId),
                    Q_ARG(QVariant, QStringLiteral("Drafts")),
                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(anchorItem))),
                    Q_ARG(QVariant, false));
                popOpened = VerifyHarness::pumpUntil([&]() {
                    return stackPopover->property("visible").toBool()
                        && findVisibleItem(window->contentItem(), QStringLiteral("stackMemberMouse_0")) != nullptr;
                }, 3000);
                if (popOpened) {
                    // Find which stack member row corresponds to st1.
                    QVariantList const members = stackPopover->property("members").toList();
                    int dirtyIdx = -1;
                    for (int i = 0; i < members.size(); ++i) {
                        if (members.at(i).toMap().value(QStringLiteral("tabId")).toInt() == st1) {
                            dirtyIdx = i;
                            break;
                        }
                    }
                    auto* memberMouse = dirtyIdx >= 0
                        ? findVisibleItem(window->contentItem(), QStringLiteral("stackMemberMouse_%1").arg(dirtyIdx))
                        : nullptr;
                    if (memberMouse) {
                        QPointF const mc = memberMouse->mapToScene(QPointF(memberMouse->width() * 0.4, memberMouse->height() * 0.5));
                        QMouseEvent mp(QEvent::MouseButtonPress, mc, mc, Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
                        QMouseEvent mr(QEvent::MouseButtonRelease, mc, mc, Qt::MiddleButton, Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(window, &mp);
                        QCoreApplication::sendEvent(window, &mr);
                        popMidPrompt = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
                        if (auto* b = bar())
                            QMetaObject::invokeMethod(b, "allowClicked");
                        popClosed = popMidPrompt && VerifyHarness::pumpUntil([&]() { return tabs->tabById(st1) == nullptr; }, 5000);
                    }
                }
                QMetaObject::invokeMethod(stackPopover, "close");
            }
            h.step(QStringLiteral("11j.stack-popover-close-prompts"),
                st1Armed && !stackId.isEmpty() && popOpened && popMidPrompt && popClosed,
                QStringLiteral("armed=%1 sid=%2 open=%3 prompt=%4 closed=%5")
                    .arg(st1Armed).arg(!stackId.isEmpty()).arg(popOpened).arg(popMidPrompt).arg(popClosed));
            if (tabs->tabById(st1))
                tabs->closeTab(st1);
            if (tabs->tabById(st2))
                tabs->closeTab(st2);
        }

        // 11k–11m. RAV-92: Peek window Escape-in-editable-field, Leave site check on all close
        // paths (Esc, Ctrl+W, close button, window close, promoteToSpace), and clean/hung timing.
        auto* peekWin = rootObj->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
        auto peekBar = [&]() -> QQuickItem* {
            return peekWin ? findVisibleItem(peekWin->contentItem(), QStringLiteral("peekBeforeUnloadBar")) : nullptr;
        };
        auto peekViewOf = [&]() -> RavelWebViewItem* {
            if (!peekWin)
                return nullptr;
            if (auto* active = qobject_cast<RavelWebViewItem*>(peekWin->property("activeWebView").value<QObject*>()))
                return active;
            return peekWin->findChild<RavelWebViewItem*>(QStringLiteral("peekWebView"));
        };
        auto sendEscTo = [](QQuickWindow* targetWin) {
            if (!targetWin)
                return;
            QKeyEvent p(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QKeyEvent r(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(targetWin, &p);
            QCoreApplication::sendEvent(targetWin, &r);
        };

        // 11k. Escape while typing in an editable field inside Peek goes to the page first, not dismissing Peek.
        {
            bool peekOpened = false;
            bool peekArmed = false;
            bool escWentToPage = false;
            bool escAfterBlurPrompted = false;
            bool stayKeptDraft = false;
            QString escCountStr;
            QString draftAfterStay;
            if (peekWin) {
                QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                    Q_ARG(QVariant, base + QStringLiteral("/shadow-composer?id=pk1&mode=prevent-and-empty")),
                    Q_ARG(QVariant, false));
                peekOpened = VerifyHarness::pumpUntil([&]() {
                    auto* pv = peekViewOf();
                    return peekWin->isVisible() && pv && !pv->isLoading()
                        && VerifyHarness::evalJs(pv, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("shadow-pk1");
                }, 12000);
                auto* pv = peekViewOf();
                if (peekOpened && pv) {
                    activateWindowAndWait(peekWin);
                    pv->forceActiveFocus();
                    VerifyHarness::pumpMs(100);
                    clickWebViewCenter(peekWin, pv);
                    VerifyHarness::pumpMs(120);
                    sendRealText(peekWin, QStringLiteral("peek draft"));
                    peekArmed = VerifyHarness::pumpUntil([&]() {
                        return VerifyHarness::evalJs(pv, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("peek draft"))
                            && pv->needsBeforeUnloadCheck();
                    }, 5000);
                    if (peekArmed) {
                        // First Escape while focused in contenteditable: must go to page, NOT dismiss Peek or prompt!
                        sendEscTo(peekWin);
                        VerifyHarness::pumpMs(250);
                        escCountStr = VerifyHarness::evalJs(pv, QStringLiteral("String(window.__escCount || 0)"), 600);
                        escWentToPage = peekWin->isVisible()
                            && peekBar() == nullptr
                            && escCountStr.toInt() >= 1
                            && VerifyHarness::evalJs(pv, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("peek draft"));

                        // Blur the field via Escape (page handles Esc -> blur), then press Escape again:
                        // now outside an editable field, Escape should trigger the Leave site prompt!
                        VerifyHarness::evalJs(pv, QStringLiteral("(window.__blurOnEsc = true, 'ok')"), 600);
                        sendEscTo(peekWin);
                        VerifyHarness::pumpUntil([&]() { return !pv->editableFieldFocused(); }, 2000);
                        VerifyHarness::pumpMs(100);
                        sendEscTo(peekWin);
                        escAfterBlurPrompted = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000);
                        if (auto* pb = peekBar())
                            QMetaObject::invokeMethod(pb, "denyClicked");
                        bool const barGone = VerifyHarness::pumpUntil([&]() { return peekBar() == nullptr; }, 4000);
                        VerifyHarness::pumpMs(300);
                        draftAfterStay = VerifyHarness::evalJs(pv, QStringLiteral("window.__edText()"), 600);
                        stayKeptDraft = barGone && peekWin->isVisible() && draftAfterStay.contains(QStringLiteral("peek draft"));
                    }
                }
            }
            h.step(QStringLiteral("11k.peek-escape-editable-and-leave-site"),
                peekOpened && peekArmed && escWentToPage && escAfterBlurPrompted && stayKeptDraft,
                QStringLiteral("open=%1 armed=%2 escPage=%3 escCnt=%4 escPrompt=%5 stay=%6 text=\"%7\"")
                    .arg(peekOpened).arg(peekArmed).arg(escWentToPage).arg(escCountStr)
                    .arg(escAfterBlurPrompted).arg(stayKeptDraft).arg(draftAfterStay));

            // 11l. Peek close paths: Ctrl+W (with ShortcutOverride), close button X, window close,
            // and promoteToSpace into a Space with other logins all ask Leave site; Stay keeps draft; Leave
            // promotes & fires pagehide. A Space with the same logins takes the live page and asks nothing.
            bool ctrlWPrompt = false;
            bool xBtnPrompt = false;
            bool winClosePrompt = false;
            bool promoteStayBlocked = false;
            bool promoteLiveKeepsDraft = false;
            bool promoteLeaveDone = false;
            if (peekWin && peekWin->isVisible() && stayKeptDraft) {
                auto* pv = peekViewOf();
                // 1) Ctrl+W via ShortcutOverride
                if (pv) {
                    activateWindowAndWait(peekWin);
                    pv->forceActiveFocus();
                    VerifyHarness::pumpMs(80);
                    QKeyEvent ov(QEvent::ShortcutOverride, Qt::Key_W, Qt::ControlModifier, QStringLiteral("w"));
                    ov.setAccepted(false);
                    QCoreApplication::sendEvent(pv, &ov);
                    sendCtrlW(peekWin);
                    ctrlWPrompt = !ov.isAccepted() && VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000);
                    if (auto* pb = peekBar())
                        QMetaObject::invokeMethod(pb, "denyClicked");
                    VerifyHarness::pumpUntil([&]() { return peekBar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                }
                // 2) Close button X
                auto* closeBtn = findVisibleItem(peekWin->contentItem(), QStringLiteral("peekCloseButton"));
                if (closeBtn && peekWin->isVisible()) {
                    QMetaObject::invokeMethod(closeBtn, "clicked");
                    xBtnPrompt = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000);
                    if (auto* pb = peekBar())
                        QMetaObject::invokeMethod(pb, "denyClicked");
                    VerifyHarness::pumpUntil([&]() { return peekBar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                }
                // 3) OS window close (peekWin->close())
                if (peekWin->isVisible()) {
                    peekWin->close();
                    winClosePrompt = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000) && peekWin->isVisible();
                    if (auto* pb = peekBar())
                        QMetaObject::invokeMethod(pb, "denyClicked");
                    VerifyHarness::pumpUntil([&]() { return peekBar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                }
                // 4) Open in a Space with other logins has to load the page again there: it asks, and Stay
                // blocks it.
                QString const boxedWs = tabs->createWorkspace(QStringLiteral("Boxed"));
                config->setSpaceLoginsMode(boxedWs, QStringLiteral("sandboxed"));
                tabs->switchWorkspace(personalWs);
                VerifyHarness::pumpMs(150);
                int const tabsBefore = tabs->rowCount();
                auto promote = [&](QString const& ws) {
                    QVariant res;
                    QMetaObject::invokeMethod(peekWin, "promoteToSpace", Q_RETURN_ARG(QVariant, res), Q_ARG(QVariant, ws));
                    return res.toInt();
                };
                if (peekWin->isVisible()) {
                    promote(boxedWs);
                    bool const pPrompt = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000);
                    if (auto* pb = peekBar())
                        QMetaObject::invokeMethod(pb, "denyClicked");
                    bool const pGone = VerifyHarness::pumpUntil([&]() { return peekBar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                    promoteStayBlocked = pPrompt && pGone && peekWin->isVisible()
                        && tabs->rowCount() == tabsBefore
                        && VerifyHarness::evalJs(pv, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("peek draft"));
                }
                // 5) RAV-192: the same logins move the live page, so nothing is asked, nothing unloads
                // and the draft comes along.
                if (promoteStayBlocked) {
                    int const movedId = promote(personalWs);
                    bool const closed = VerifyHarness::pumpUntil([&]() { return !peekWin->isVisible(); }, 6000);
                    auto* moved = tabs->webViewForTab(movedId);
                    promoteLiveKeepsDraft = closed && moved && peekBar() == nullptr
                        && tabs->rowCount() == tabsBefore + 1 && tabs->activeTabId() == movedId
                        && VerifyHarness::evalJs(moved, QStringLiteral("window.__edText()"), 800).contains(QStringLiteral("peek draft"))
                        && !server.hasBeacon(QStringLiteral("pk1"));
                    if (tabs->tabById(movedId))
                        tabs->closeTab(movedId);
                }
                // 6) Leave opens it in the other Space, and the page here unloads (pagehide).
                if (promoteLiveKeepsDraft) {
                    QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                        Q_ARG(QVariant, base + QStringLiteral("/shadow-composer?id=pk2&mode=prevent-and-empty")),
                        Q_ARG(QVariant, false));
                    bool const loaded = VerifyHarness::pumpUntil([&]() {
                        auto* v = peekViewOf();
                        return peekWin->isVisible() && v && !v->isLoading()
                            && VerifyHarness::evalJs(v, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("shadow-pk2");
                    }, 12000);
                    auto* v = peekViewOf();
                    if (loaded && v) {
                        activateWindowAndWait(peekWin);
                        v->forceActiveFocus();
                        VerifyHarness::pumpMs(100);
                        clickWebViewCenter(peekWin, v);
                        VerifyHarness::pumpMs(120);
                        sendRealText(peekWin, QStringLiteral("second draft"));
                        VerifyHarness::pumpUntil([&]() { return v->needsBeforeUnloadCheck(); }, 5000);
                        int const before = tabs->rowCount();
                        promote(boxedWs);
                        bool const asked = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000);
                        if (auto* pb = peekBar())
                            QMetaObject::invokeMethod(pb, "allowClicked");
                        bool const peekClosed = asked && VerifyHarness::pumpUntil([&]() { return !peekWin->isVisible(); }, 6000);
                        bool const tabCreated = peekClosed && VerifyHarness::pumpUntil([&]() { return tabs->rowCount() == before + 1; }, 4000);
                        bool const pkBeacon = VerifyHarness::pumpUntil([&]() { return server.hasBeacon(QStringLiteral("pk2")); }, 5000);
                        promoteLeaveDone = peekClosed && tabCreated && pkBeacon && tabs->activeWorkspaceId() == boxedWs;
                    }
                }
                tabs->switchWorkspace(personalWs);
                tabs->deleteWorkspace(boxedWs);
                VerifyHarness::pumpMs(100);
            }
            h.step(QStringLiteral("11l.peek-close-paths-and-promote"),
                ctrlWPrompt && xBtnPrompt && winClosePrompt && promoteStayBlocked && promoteLiveKeepsDraft && promoteLeaveDone,
                QStringLiteral("ctrlW=%1 xBtn=%2 winClose=%3 promoteStay=%4 promoteLive=%5 promoteLeave=%6")
                    .arg(ctrlWPrompt).arg(xBtnPrompt).arg(winClosePrompt).arg(promoteStayBlocked).arg(promoteLiveKeepsDraft).arg(promoteLeaveDone));
            if (peekWin && peekWin->isVisible())
                QMetaObject::invokeMethod(peekWin, "teardownWebView");
            if (peekWin)
                peekWin->setVisible(false);
        }

        // 11m. Peek clean page closes synchronously and fires pagehide; hung dirty page times out cleanly.
        {
            bool cleanClosedSync = false;
            bool cleanBeacon = false;
            bool hangLoaded = false;
            bool hangActivated = false;
            bool hangNeedsChk = false;
            bool hungTimedOut = false;
            qint64 hungMs = -1;
            if (peekWin) {
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                VerifyHarness::pumpMs(60);
                QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                    Q_ARG(QVariant, base + QStringLiteral("/clean?id=pkclean")),
                    Q_ARG(QVariant, false));
                bool const cleanLoaded = VerifyHarness::pumpUntil([&]() {
                    auto* pv = peekViewOf();
                    return peekWin->isVisible() && pv && !pv->isLoading()
                        && VerifyHarness::evalJs(pv, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("clean-pkclean");
                }, 12000);
                if (cleanLoaded) {
                    QMetaObject::invokeMethod(peekWin, "dismissPeek");
                    cleanClosedSync = !peekWin->isVisible() && !peekWin->property("peekActive").toBool();
                    cleanBeacon = VerifyHarness::pumpUntil([&]() { return server.hasBeacon(QStringLiteral("pkclean")); }, 5000);
                }
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                VerifyHarness::pumpMs(80);

                BeforeUnloadFixtureServer peekHangServer;
                bool const peekHangStarted = peekHangServer.start(0x7f000005u);
                if (peekHangStarted) {
                    peekWin->setProperty("closeTimeoutMs", 800);
                    QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                        Q_ARG(QVariant, peekHangServer.baseUrl() + QStringLiteral("/hang")),
                        Q_ARG(QVariant, false));
                    hangLoaded = VerifyHarness::pumpUntil([&]() {
                        auto* pv = peekViewOf();
                        return peekWin->isVisible() && pv && !pv->isLoading()
                            && VerifyHarness::evalJs(pv, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("hang");
                    }, 12000);
                    auto* pv = peekViewOf();
                    if (hangLoaded && pv) {
                        activateWindowAndWait(peekWin);
                        pv->forceActiveFocus();
                        VerifyHarness::pumpMs(120);
                        hangActivated = deliverClickActivation(peekWin, pv);
                        hangNeedsChk = pv->needsBeforeUnloadCheck();
                    }
                    if (hangActivated) {
                        activateWindowAndWait(peekWin);
                        VerifyHarness::pumpMs(80);
                        QElapsedTimer ht;
                        ht.start();
                        sendCtrlW(peekWin);
                        bool const closed = VerifyHarness::pumpUntil([&]() { return !peekWin->isVisible(); }, 6000);
                        hungMs = ht.elapsed();
                        hungTimedOut = closed && hungMs >= 600;
                    }
                    peekWin->setProperty("closeTimeoutMs", 3000);
                    peekHangServer.stop();
                }
                if (peekWin->isVisible())
                    QMetaObject::invokeMethod(peekWin, "teardownWebView");
                peekWin->setVisible(false);
            }
            h.step(QStringLiteral("11m.peek-clean-and-hung-close"),
                cleanClosedSync && cleanBeacon && hungTimedOut,
                QStringLiteral("cleanSync=%1 cleanBeacon=%2 hLoad=%3 hAct=%4 hChk=%5 hungClosed=%6 hungMs=%7")
                    .arg(cleanClosedSync).arg(cleanBeacon).arg(hangLoaded).arg(hangActivated).arg(hangNeedsChk)
                    .arg(hungTimedOut).arg(hungMs));
        }

        // 11n. Focus routing with Peek open: when main window is focused, Ctrl+W and Esc act on
        // main and leave Peek alone; when Peek is focused, Ctrl+W and Esc act on Peek and leave main alone.
        {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            VerifyHarness::pumpMs(60);
            int const mainTab = openAndActivate(
                base + QStringLiteral("/shadow-composer?id=fm1&mode=prevent-and-empty"),
                QStringLiteral("shadow-fm1"),
                false);
            auto* mainView = mainTab >= 0 ? tabs->webViewForTab(mainTab) : nullptr;
            bool mainArmed = false;
            if (mainView) {
                activateWindowAndWait(window);
                mainView->forceActiveFocus();
                VerifyHarness::pumpMs(60);
                clickWebViewCenter(window, mainView);
                VerifyHarness::pumpMs(80);
                sendRealText(window, QStringLiteral("main draft"));
                mainArmed = VerifyHarness::pumpUntil([&]() {
                    return mainView->needsBeforeUnloadCheck();
                }, 4000);
            }
            bool peekFocusArmed = false;
            if (peekWin && mainArmed) {
                QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                    Q_ARG(QVariant, base + QStringLiteral("/shadow-composer?id=fp1&mode=prevent-and-empty")),
                    Q_ARG(QVariant, false));
                bool const fpLoaded = VerifyHarness::pumpUntil([&]() {
                    auto* pv = peekViewOf();
                    return peekWin->isVisible() && pv && !pv->isLoading()
                        && VerifyHarness::evalJs(pv, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("shadow-fp1");
                }, 12000);
                auto* pv = peekViewOf();
                if (fpLoaded && pv) {
                    activateWindowAndWait(peekWin);
                    pv->forceActiveFocus();
                    VerifyHarness::pumpMs(80);
                    clickWebViewCenter(peekWin, pv);
                    VerifyHarness::pumpMs(100);
                    sendRealText(peekWin, QStringLiteral("peek focus"));
                    peekFocusArmed = VerifyHarness::pumpUntil([&]() {
                        return pv->needsBeforeUnloadCheck();
                    }, 4000);
                    if (peekFocusArmed) {
                        VerifyHarness::evalJs(pv, QStringLiteral("(window.__blurOnEsc = true, 'ok')"), 600);
                        sendEscTo(peekWin);
                        VerifyHarness::pumpUntil([&]() { return !pv->editableFieldFocused(); }, 2000);
                    }
                }
            }
            bool mainFocusedOk = false;
            bool mainCtrlWOk = false;
            bool mainEscOk = false;
            bool peekFocusedOk = false;
            bool peekCtrlWOk = false;
            bool peekEscOk = false;
            if (mainArmed && peekFocusArmed && peekWin && peekWin->isVisible()) {
                // Part A: Main window focused while Peek is open & visible.
                mainFocusedOk = activateWindowAndWait(window);
                if (mainView)
                    mainView->forceActiveFocus();
                VerifyHarness::pumpMs(80);
                sendCtrlW(window);
                mainCtrlWOk = VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000)
                    && peekWin->isVisible() && peekBar() == nullptr;
                if (mainCtrlWOk) {
                    sendEscTo(window);
                    bool const mainBarClosed = VerifyHarness::pumpUntil([&]() { return bar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                    mainEscOk = mainBarClosed && tabs->tabById(mainTab) != nullptr
                        && peekWin->isVisible() && peekBar() == nullptr;
                }

                // Part B: Mirror — Peek window focused while main tab is dirty & open.
                peekFocusedOk = activateWindowAndWait(peekWin);
                if (auto* pv = peekViewOf())
                    pv->forceActiveFocus();
                VerifyHarness::pumpMs(80);
                sendCtrlW(peekWin);
                peekCtrlWOk = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000)
                    && bar() == nullptr;
                if (peekCtrlWOk) {
                    sendEscTo(peekWin);
                    bool const peekBarClosed = VerifyHarness::pumpUntil([&]() { return peekBar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                    peekEscOk = peekBarClosed && peekWin->isVisible() && bar() == nullptr;
                }
            }
            h.step(QStringLiteral("11n.peek-open-focus-routing-main-vs-peek"),
                mainArmed && peekFocusArmed && mainFocusedOk && mainCtrlWOk && mainEscOk
                    && peekFocusedOk && peekCtrlWOk && peekEscOk,
                QStringLiteral("mArm=%1 pArm=%2 mFoc=%3 mCtrlW=%4 mEsc=%5 pFoc=%6 pCtrlW=%7 pEsc=%8")
                    .arg(mainArmed).arg(peekFocusArmed).arg(mainFocusedOk).arg(mainCtrlWOk).arg(mainEscOk)
                    .arg(peekFocusedOk).arg(peekCtrlWOk).arg(peekEscOk));
            if (peekWin && peekWin->isVisible())
                QMetaObject::invokeMethod(peekWin, "teardownWebView");
            if (peekWin)
                peekWin->setVisible(false);
            if (tabs->tabById(mainTab))
                tabs->closeTab(mainTab);
            activateWindowAndWait(window);
        }

        // 11o. Restart to update checks Peek's Leave site prompt (Stay cancels restart and keeps
        // draft; Leave dismisses Peek, fires pagehide, and approves restart).
        {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            VerifyHarness::pumpMs(60);
            auto* watcher = UpdateWatcher::instance();
            watcher->resetForTesting();
            watcher->triggerUpdateAvailableForTesting(true, QStringLiteral("Test update"));
            watcher->setPrepareRestartCallback(
                [rootObj, tabs](std::function<void()> onApproved, std::function<void()> onCancelled) {
                    return tabs->prepareQuitWithPeekForCallback(
                        rootObj, std::move(onApproved), std::move(onCancelled));
                });

            bool restartArmed = false;
            bool stayCancelledRestart = false;
            bool leaveApprovedRestart = false;
            if (peekWin) {
                QMetaObject::invokeMethod(rootObj, "openPeekWindow",
                    Q_ARG(QVariant, base + QStringLiteral("/shadow-composer?id=pkupd&mode=prevent-and-empty")),
                    Q_ARG(QVariant, false));
                bool const updLoaded = VerifyHarness::pumpUntil([&]() {
                    auto* pv = peekViewOf();
                    return peekWin->isVisible() && pv && !pv->isLoading()
                        && VerifyHarness::evalJs(pv, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("shadow-pkupd");
                }, 12000);
                auto* pv = peekViewOf();
                if (updLoaded && pv) {
                    activateWindowAndWait(peekWin);
                    pv->forceActiveFocus();
                    VerifyHarness::pumpMs(80);
                    clickWebViewCenter(peekWin, pv);
                    VerifyHarness::pumpMs(100);
                    sendRealText(peekWin, QStringLiteral("restart draft"));
                    restartArmed = VerifyHarness::pumpUntil([&]() {
                        return pv->needsBeforeUnloadCheck();
                    }, 4000);
                }
                if (restartArmed && pv) {
                    watcher->restartToUpdate();
                    bool const p1 = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000);
                    if (auto* pb = peekBar())
                        QMetaObject::invokeMethod(pb, "denyClicked");
                    bool const barGone = p1 && VerifyHarness::pumpUntil([&]() { return peekBar() == nullptr; }, 4000);
                    VerifyHarness::pumpMs(300);
                    stayCancelledRestart = barGone && peekWin->isVisible()
                        && !watcher->restartRequestedForTesting()
                        && VerifyHarness::evalJs(pv, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("restart draft"));

                    if (stayCancelledRestart) {
                        watcher->restartToUpdate();
                        bool const p2 = VerifyHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 5000);
                        if (auto* pb = peekBar())
                            QMetaObject::invokeMethod(pb, "allowClicked");
                        bool const peekClosed = p2 && VerifyHarness::pumpUntil([&]() { return !peekWin->isVisible(); }, 6000);
                        bool const restartReq = peekClosed && VerifyHarness::pumpUntil([&]() {
                            return watcher->restartRequestedForTesting();
                        }, 6000);
                        bool const updBeacon = VerifyHarness::pumpUntil([&]() {
                            return server.hasBeacon(QStringLiteral("pkupd"));
                        }, 5000);
                        leaveApprovedRestart = peekClosed && restartReq && updBeacon;
                    }
                }
            }
            watcher->resetForTesting();
            tabs->recoverFromFailedRestart();
            if (peekWin && peekWin->isVisible())
                QMetaObject::invokeMethod(peekWin, "teardownWebView");
            if (peekWin)
                peekWin->setVisible(false);
            activateWindowAndWait(window);
            h.step(QStringLiteral("11o.restart-to-update-checks-peek"),
                restartArmed && stayCancelledRestart && leaveApprovedRestart,
                QStringLiteral("armed=%1 stayCancelled=%2 leaveApproved=%3")
                    .arg(restartArmed).arg(stayCancelledRestart).arg(leaveApprovedRestart));
        }
    }

    // 11p. RAV-99: Unload-level "Sleep now" asks the page before unloading typed text, returns
    // focus and uses smart-resume discard (Ravel snapshot for UserEdits; upstream kept state when
    // beforeunload is armed without UserEdits); Freeze-level "Sleep now" preserves without prompting.
    {
        auto* lifecycle = TabLifecycleManager::instance();
        int const sn1 = openAndActivate(
            base + QStringLiteral("/shadow-composer?id=sn1&mode=prevent-and-empty"),
            QStringLiteral("shadow-sn1"),
            false);
        auto* sn1View = sn1 >= 0 ? tabs->webViewForTab(sn1) : nullptr;
        if (sn1View) {
            sn1View->forceActiveFocus();
            VerifyHarness::pumpMs(50);
            clickWebViewCenter(window, sn1View);
            VerifyHarness::pumpMs(80);
            sendRealText(window, QStringLiteral("sleep now draft"));
        }
        bool const sn1Armed = sn1View && VerifyHarness::pumpUntil([&]() {
            return sn1View->needsBeforeUnloadCheck();
        }, 4000);
        int const snAnchor = openAndActivate(
            base + QStringLiteral("/clean?id=snanchor"),
            QStringLiteral("clean-snanchor"),
            false);
        VerifyHarness::pumpMs(100);
        tabs->setTabSleepLevel(sn1, QStringLiteral("unload"), QStringLiteral("15m"));
        bool const snReq1 = sn1Armed && lifecycle && lifecycle->sleepTabNow(sn1);
        bool const snPrompt1 = snReq1 && VerifyHarness::pumpUntil([&]() {
            return bar() != nullptr && tabs->activeTabId() == sn1;
        }, 5000);
        if (auto* b = bar())
            QMetaObject::invokeMethod(b, "denyClicked");
        bool const snBarGone = snPrompt1 && VerifyHarness::pumpUntil([&]() { return bar() == nullptr; }, 4000);
        VerifyHarness::pumpMs(300);
        auto const* sn1StayEntry = tabs->tabById(sn1);
        bool const snStayKept = snBarGone && sn1StayEntry && sn1StayEntry->isLoaded
            && VerifyHarness::evalJs(sn1View, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("sleep now draft"));

        bool sn1Unloaded = false;
        bool sn1FocusBack = false;
        bool sn1HasSnapshot = false;
        if (snStayKept && snAnchor >= 0) {
            tabs->activateTab(snAnchor);
            VerifyHarness::pumpMs(100);
            bool const snReq2 = lifecycle && lifecycle->sleepTabNow(sn1);
            bool const snPrompt2 = snReq2 && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
            if (auto* b = bar())
                QMetaObject::invokeMethod(b, "allowClicked");
            sn1Unloaded = snPrompt2 && VerifyHarness::pumpUntil([&]() {
                auto const* e = tabs->tabById(sn1);
                return e != nullptr && !e->isLoaded;
            }, 8000);
            sn1FocusBack = tabs->activeTabId() == snAnchor;
            auto const* unloadedEntry = tabs->tabById(sn1);
            sn1HasSnapshot = unloadedEntry && unloadedEntry->discardSnapshot.has_value()
                && unloadedEntry->discardSnapshot->valid;
        }

        // Case B: beforeunload armed via click activation without UserEdits -> upstream keeps
        // sessionStorage and history across Sleep now, and waking restores both.
        int const sn3 = openAndActivate(
            base + QStringLiteral("/clean?id=sn3start"),
            QStringLiteral("clean-sn3start"),
            false);
        auto* sn3View = sn3 >= 0 ? tabs->webViewForTab(sn3) : nullptr;
        bool sn3Armed = false;
        if (sn3View) {
            sn3View->loadUrl(base + QStringLiteral("/dirty?id=sn3"));
            bool const sn3Loaded = waitForTabProbe(sn3, QStringLiteral("dirty-sn3"))
                && VerifyHarness::pumpUntil([&]() {
                    return VerifyHarness::evalJs(sn3View, QStringLiteral("String(history.length)"), 800).toInt() >= 2;
                }, 4000);
            if (sn3Loaded) {
                sn3View->runJavaScript(QStringLiteral("sessionStorage.setItem('sn3_mark', 'kept');"));
                bool const sn3Stored = VerifyHarness::pumpUntil([&]() {
                    return VerifyHarness::evalJs(sn3View, QStringLiteral("sessionStorage.getItem('sn3_mark') || ''"), 800) == QStringLiteral("kept");
                }, 2000);
                if (sn3Stored && deliverClickActivation(window, sn3View)) {
                    sn3Armed = VerifyHarness::pumpUntil([&]() {
                        return sn3View->needsBeforeUnloadCheck();
                    }, 4000);
                }
            }
        }
        bool sn3Unloaded = false;
        bool sn3FocusBack = false;
        bool sn3KeptSnap = false;
        bool sn3WakeRestored = false;
        if (sn3Armed && snAnchor >= 0) {
            tabs->activateTab(snAnchor);
            VerifyHarness::pumpMs(100);
            tabs->setTabSleepLevel(sn3, QStringLiteral("unload"), QStringLiteral("15m"));
            bool const sn3Req = lifecycle && lifecycle->sleepTabNow(sn3);
            bool const sn3Prompt = sn3Req && VerifyHarness::pumpUntil([&]() { return bar() != nullptr; }, 5000);
            if (auto* b = bar())
                QMetaObject::invokeMethod(b, "allowClicked");
            sn3Unloaded = sn3Prompt && VerifyHarness::pumpUntil([&]() {
                auto const* e = tabs->tabById(sn3);
                return e != nullptr && !e->isLoaded;
            }, 8000);
            sn3FocusBack = tabs->activeTabId() == snAnchor;
            auto const* e3 = tabs->tabById(sn3);
            sn3KeptSnap = e3 && e3->discardSnapshot.has_value() && e3->discardSnapshot->kept != nullptr;
            if (sn3Unloaded && sn3KeptSnap) {
                tabs->activateTab(sn3);
                bool const woke = waitForTabProbe(sn3, QStringLiteral("dirty-sn3"));
                sn3WakeRestored = woke && VerifyHarness::pumpUntil([&]() {
                    return VerifyHarness::evalJs(sn3View, QStringLiteral("sessionStorage.getItem('sn3_mark') || ''"), 800) == QStringLiteral("kept")
                        && VerifyHarness::evalJs(sn3View, QStringLiteral("String(history.length)"), 800).toInt() >= 2;
                }, 4000);
            }
        }

        int const sn2 = openAndActivate(
            base + QStringLiteral("/shadow-composer?id=sn2&mode=prevent-and-empty"),
            QStringLiteral("shadow-sn2"),
            false);
        auto* sn2View = sn2 >= 0 ? tabs->webViewForTab(sn2) : nullptr;
        if (sn2View) {
            sn2View->forceActiveFocus();
            VerifyHarness::pumpMs(50);
            clickWebViewCenter(window, sn2View);
            VerifyHarness::pumpMs(80);
            sendRealText(window, QStringLiteral("freeze draft"));
        }
        bool const sn2Armed = sn2View && VerifyHarness::pumpUntil([&]() {
            return sn2View->needsBeforeUnloadCheck();
        }, 4000);
        if (snAnchor >= 0)
            tabs->activateTab(snAnchor);
        VerifyHarness::pumpMs(100);
        tabs->setTabSleepLevel(sn2, QStringLiteral("freeze"));
        bool sawFreezePrompt = false;
        QMetaObject::Connection freezeConn = QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, tabs, [&](int tid) {
            if (tid == sn2)
                sawFreezePrompt = true;
        });
        if (sn2Armed && lifecycle)
            (void)lifecycle->sleepTabNow(sn2);
        VerifyHarness::pumpMs(350);
        QObject::disconnect(freezeConn);
        auto const* sn2Entry = tabs->tabById(sn2);
        bool freezePreserved = sn2Armed && !sawFreezePrompt && bar() == nullptr && sn2Entry && sn2Entry->isLoaded;
        if (freezePreserved) {
            tabs->activateTab(sn2);
            VerifyHarness::pumpMs(100);
            freezePreserved = VerifyHarness::evalJs(sn2View, QStringLiteral("window.__edText()"), 600).contains(QStringLiteral("freeze draft"));
        }

        h.step(QStringLiteral("11p.sleep-now-unload-prompts-and-freeze-preserves"),
            sn1Armed && snPrompt1 && snStayKept && sn1Unloaded && sn1FocusBack && sn1HasSnapshot
                && sn3Armed && sn3Unloaded && sn3FocusBack && sn3KeptSnap && sn3WakeRestored && freezePreserved,
            QStringLiteral("armed=%1 p1=%2 stay=%3 sn1Unloaded=%4 sn1Focus=%5 sn1Snap=%6 sn3Unloaded=%7 sn3Focus=%8 sn3Kept=%9 sn3Wake=%10 freezeOk=%11 freezePrompt=%12")
                .arg(sn1Armed).arg(snPrompt1).arg(snStayKept).arg(sn1Unloaded).arg(sn1FocusBack).arg(sn1HasSnapshot)
                .arg(sn3Unloaded).arg(sn3FocusBack).arg(sn3KeptSnap).arg(sn3WakeRestored)
                .arg(freezePreserved).arg(sawFreezePrompt));
        if (tabs->tabById(sn1))
            tabs->closeTab(sn1);
        if (tabs->tabById(sn2))
            tabs->closeTab(sn2);
        if (tabs->tabById(sn3))
            tabs->closeTab(sn3);
        if (tabs->tabById(snAnchor))
            tabs->closeTab(snAnchor);
    }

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
