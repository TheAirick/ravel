#include "engine/DownloadFloodVerify.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadGuard.h"
#include "model/DownloadsManager.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QStringList>
#include <QThread>
#include <QUrlQuery>

#include <algorithm>
#include <arpa/inet.h>
#include <functional>
#include <iostream>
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

QByteArray pageHead(QByteArray const& title, QByteArray const& background)
{
    return QByteArrayLiteral("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>") + title
        + QByteArrayLiteral("</title><style>html,body{margin:0;height:100%;overflow:hidden;background:") + background
        + QByteArrayLiteral(";color:#fff;font:600 26px sans-serif}h1{margin:0;padding:40px 32px 0}p{padding:0 32px;font-weight:400;"
                            "font-size:17px;opacity:.85}a{display:none}</style></head><body>");
}

// Only letters and digits in the tag, so it can go into HTML, JS and a file name as is.
QByteArray cleanTag(QString const& raw)
{
    QByteArray out;
    for (QChar const c : raw) {
        if (c.isLetterOrNumber() && c.unicode() < 128)
            out.append(static_cast<char>(c.unicode()));
    }
    return out.isEmpty() ? QByteArrayLiteral("x") : out.left(16);
}

struct Harness {
    int failures { 0 };

    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("ravel-shell: verify-download-flood [%1] %2%3")
                                 .arg(name, ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"),
                                     detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail));
        if (ok) {
            std::cout << line.toStdString() << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << line.toStdString() << "\n" << std::flush;
            if (failures <= 3)
                std::cerr << DownloadGuard::instance()->debugState().toStdString() << "\n" << std::flush;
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

}

DownloadFloodFixtureServer::~DownloadFloodFixtureServer()
{
    stop();
}

bool DownloadFloodFixtureServer::start(uint32_t ipv4HostOrder)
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

void DownloadFloodFixtureServer::stop()
{
    m_stop.store(true);
    if (m_thread.joinable())
        m_thread.join();
    for (int const fd : m_stalled)
        ::close(fd);
    m_stalled.clear();
    if (m_listenFd >= 0) {
        ::close(m_listenFd);
        m_listenFd = -1;
    }
    m_port = 0;
}

QString DownloadFloodFixtureServer::baseUrl() const
{
    return QStringLiteral("http://%1.%2.%3.%4:%5")
        .arg((m_address >> 24) & 0xff)
        .arg((m_address >> 16) & 0xff)
        .arg((m_address >> 8) & 0xff)
        .arg(m_address & 0xff)
        .arg(m_port);
}

void DownloadFloodFixtureServer::runLoop()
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

void DownloadFloodFixtureServer::handleClient(int fd)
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
    QByteArray target = req.left(req.indexOf('\n')).trimmed().split(' ').value(1);
    QByteArray path = target;
    QUrlQuery query;
    if (qsizetype const q = target.indexOf('?'); q >= 0) {
        path = target.left(q);
        query = QUrlQuery(QString::fromLatin1(target.mid(q + 1)));
    }
    QByteArray const tag = cleanTag(query.queryItemValue(QStringLiteral("t")));

    QByteArray resp;
    if (path == "/flood") {
        int const n = std::clamp(query.queryItemValue(QStringLiteral("n")).toInt(), 1, 200);
        QByteArray body = pageHead("Download Flood", "linear-gradient(135deg,#0f766e,#2563eb)")
            + "<h1>A page that downloads " + QByteArray::number(n) + " files</h1>"
            + "<p>Each link below is clicked by the page itself, without asking.</p>";
        for (int i = 0; i < n; ++i)
            body += "<a class=\"dl\" download href=\"/dl?t=" + tag + "&i=" + QByteArray::number(i) + "\">" + QByteArray::number(i) + "</a>";
        body += "<script>window.__probe='flood-" + tag + "';"
                "setTimeout(()=>{for(const a of document.querySelectorAll('a.dl'))a.click();window.__clicked=true;},250);"
                "</script></body></html>";
        resp = htmlResponse(body);
    } else if (path == "/click-flood") {
        QByteArray body = pageHead("Click To Download", "linear-gradient(135deg,#7c3aed,#db2777)")
            + "<h1>Click anywhere to download a file</h1><p>This page saved one file when it opened, and tries one more"
              " on its own after the click.</p>"
            + "<a id=\"first\" download href=\"/dl?t=" + tag + "&i=0\">0</a>"
            + "<a id=\"second\" download href=\"/dl?t=" + tag + "&i=1\">1</a>"
            + "<a id=\"third\" download href=\"/dl?t=" + tag + "&i=2\">2</a>"
            + "<script>window.__probe='click-" + tag + "';window.__clicks=0;"
              "setTimeout(()=>document.getElementById('first').click(),250);"
              "document.addEventListener('click',e=>{if(e.target.tagName==='A')return;window.__clicks++;"
              "if(window.__clicks===1){document.getElementById('second').click();"
              "setTimeout(()=>document.getElementById('third').click(),800);}});"
              "</script></body></html>";
        resp = htmlResponse(body);
    } else if (path == "/blob-flood") {
        // Files made in the page (blob: URLs): the engine holds their bytes already, so a gate
        // that decides after the engine starts the file can't stop them.
        int const n = std::clamp(query.queryItemValue(QStringLiteral("n")).toInt(), 1, 50);
        QByteArray body = pageHead("Blob Flood", "linear-gradient(135deg,#b45309,#be123c)")
            + "<h1>A page that makes " + QByteArray::number(n) + " files itself</h1>"
            + "<script>window.__probe='blob-" + tag + "';"
              "setTimeout(()=>{for(let i=0;i<" + QByteArray::number(n) + ";i++){"
              "const a=document.createElement('a');a.download='" + tag + "-'+i+'.txt';"
              "a.href=URL.createObjectURL(new Blob(['blob " + tag + " '+i+'\\n'],{type:'application/octet-stream'}));"
              "document.body.appendChild(a);a.click();}window.__clicked=true;},250);"
              "</script></body></html>";
        resp = htmlResponse(body);
    } else if (path == "/fail-first") {
        int const dead = std::clamp(query.queryItemValue(QStringLiteral("n")).toInt(), 1, 100);
        QByteArray body = pageHead("Fail First", "linear-gradient(135deg,#475569,#0f766e)") + "<h1>Broken links, and two good ones</h1>";
        for (int i = 0; i < dead + 2; ++i) {
            QByteArray const index = QByteArray::number(i);
            body += "<a id=\"l" + index + "\" download href=\"" + (i < dead ? "/dead" : "/dl") + "?t=" + tag + "&i=" + index + "\">" + index + "</a>";
        }
        body += "<a id=\"lstall\" download href=\"/stall?t=" + tag + "\">stall</a><script>window.__probe='fail-" + tag + "';"
                "window.__start=i=>{document.getElementById('l'+i).click();return 'started';};</script></body></html>";
        resp = htmlResponse(body);
    } else if (path == "/fail-frame") {
        resp = htmlResponse(pageHead("Fail In A Frame", "#0f766e") + "<iframe style=\"width:90%;height:80%;border:0\" src=\"/fail-first?n=2&t=" + tag
            + "\" onload=\"window.__probe='frame-" + tag + "'\"></iframe>"
              "<script>window.__start=i=>document.querySelector('iframe').contentWindow.__start(i);</script></body></html>");
    } else if (path == "/fail-popup") {
        resp = htmlResponse(pageHead("Fail In A Window", "#7c3aed") + "<h1>Click to open the links in a window</h1>"
              "<script>window.__probe='popup-" + tag + "';window.__open=()=>{window.__w=window.open('/fail-first?n=2&t=" + tag
            + "','_blank','width=500,height=400');return window.__w?'opened':'refused';};"
              "document.addEventListener('click',()=>window.__open());</script></body></html>");
    } else if (path == "/dead") {
        ::close(fd);
        return;
    } else if (path == "/stall") {
        QByteArray const start = QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nCache-Control: no-store\r\n"
                                                   "Content-Disposition: attachment; filename=\"")
            + tag + QByteArrayLiteral("-stall.txt\"\r\nConnection: close\r\nContent-Length: 1000000\r\n\r\n") + QByteArray(64 * 1024, 'x');
        (void)::send(fd, start.constData(), static_cast<size_t>(start.size()), MSG_NOSIGNAL);
        m_stalled.push_back(fd);
        return;
    } else if (path == "/sw/worker.js") {
        QByteArray const script = QByteArrayLiteral(
            "let running;"
            "addEventListener('install',()=>skipWaiting());"
            "addEventListener('activate',e=>e.waitUntil(clients.claim()));"
            "addEventListener('message',()=>running&&running.error(new Error('stopped')));"
            "addEventListener('fetch',e=>{if(new URL(e.request.url).pathname!=='/sw/file')return;"
            "e.respondWith(new Response(new ReadableStream({start(c){running=c;}}),"
            "{headers:{'Content-Type':'application/octet-stream','Content-Disposition':'attachment; filename=\"slow.txt\"'}}));});");
        resp = QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/javascript\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: ")
            + QByteArray::number(script.size()) + QByteArrayLiteral("\r\n\r\n") + script;
    } else if (path == "/sw/page") {
        resp = htmlResponse(pageHead("Slow First File", "#334155") + "<h1>A first file that never gets anywhere</h1>"
              "<a id=\"l0\" download href=\"/dl?t=" + tag + "&i=0\">0</a><a id=\"l1\" download href=\"/dl?t=" + tag + "&i=1\">1</a>"
              "<script>window.__start=i=>{document.getElementById('l'+i).click();return 'started';};"
              "window.__slow=()=>{setTimeout(()=>{location.href='/sw/file?t=" + tag + "';},50);return 'started';};"
              "window.__fail=()=>{navigator.serviceWorker.controller.postMessage('fail');return 'failing';};"
              "const ready=()=>{if(navigator.serviceWorker.controller)window.__probe='sw-" + tag + "';};"
              "navigator.serviceWorker.addEventListener('controllerchange',ready);"
              "navigator.serviceWorker.register('/sw/worker.js').then(ready,e=>{window.__error=String(e);});"
              "</script></body></html>");
    } else if (path == "/plain") {
        resp = htmlResponse(pageHead("Plain", "#334155") + "<h1>Nothing to download here</h1><script>window.__probe='plain';</script></body></html>");
    } else if (path == "/dl") {
        m_downloadRequests.fetch_add(1);
        QByteArray const index = QByteArray::number(query.queryItemValue(QStringLiteral("i")).toInt());
        QByteArray const payload = "file " + tag + "-" + index + "\n";
        resp = QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nCache-Control: no-store\r\n"
                                 "Content-Disposition: attachment; filename=\"")
            + tag + "-" + index + QByteArrayLiteral(".txt\"\r\nConnection: close\r\nContent-Length: ")
            + QByteArray::number(payload.size()) + QByteArrayLiteral("\r\n\r\n") + payload;
    } else {
        resp = QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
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

void runDownloadFloodVerify(QQmlApplicationEngine& engine, DownloadFloodFixtureServer const& siteA,
    DownloadFloodFixtureServer const& siteB, QList<QQmlError> const& qmlWarnings)
{
    Harness h;
    auto* root = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(root);
    auto* tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* guard = DownloadGuard::instance();
    auto* config = RavelConfig::instance();
    QString const downloadsDir = qEnvironmentVariable("RAVEL_DOWNLOADS_DIR");
    if (!window || !tabs || !guard || !config || downloadsDir.isEmpty()) {
        h.step(QStringLiteral("bootstrap"), false, QStringLiteral("no window, tab manager, download guard or downloads folder"));
        QCoreApplication::exit(1);
        return;
    }
    QString const baseA = siteA.baseUrl();
    QString const baseB = siteB.baseUrl();
    QString const siteKeyA = DownloadGuard::siteKeyForUrl(baseA);
    QString const siteKeyB = DownloadGuard::siteKeyForUrl(baseB);
    QString const shotDir = qEnvironmentVariable("RAVEL_DOWNLOAD_SHOT_DIR");

    auto saved = [&](QString const& tag) {
        return QDir(downloadsDir).entryList({ tag + QStringLiteral("-*.txt") }, QDir::Files).size();
    };
    auto partials = [&]() {
        return QDir(downloadsDir).entryList({ QStringLiteral("*.download") }, QDir::Files | QDir::Hidden).size();
    };
    auto bar = [&]() { return findVisibleItem(window->contentItem(), QStringLiteral("downloadPromptBar")); };
    // The bar's whole sentence: the site (bold, its own text) and the rest of the message.
    auto barText = [&]() {
        auto* subject = findVisibleItem(window->contentItem(), QStringLiteral("downloadPromptSite"));
        auto* text = findVisibleItem(window->contentItem(), QStringLiteral("downloadPromptMessage"));
        QString const rest = text ? text->property("text").toString() : QString();
        QString const who = subject ? subject->property("text").toString() : QString();
        return who.isEmpty() ? rest : who + QLatin1Char(' ') + rest;
    };
    auto storedPermission = [&](QString const& site) {
        QObject* store = guard->sitePrefsStore();
        QVariant value;
        if (store)
            QMetaObject::invokeMethod(store, "sitePref", Q_RETURN_ARG(QVariant, value), Q_ARG(QString, site),
                Q_ARG(QString, QString::fromLatin1(DownloadGuard::kPermissionKey)), Q_ARG(QVariant, QVariant()));
        return value.toString();
    };
    auto shoot = [&](QString const& name) {
        if (shotDir.isEmpty())
            return;
        QDir().mkpath(shotDir);
        for (QString const& mode : { QStringLiteral("light"), QStringLiteral("dark") }) {
            config->setThemeMode(mode);
            Harness::pumpMs(450);
            window->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("%1-%2.png").arg(name, mode)));
        }
        config->setThemeMode(QStringLiteral("dark"));
        Harness::pumpMs(200);
    };

    int const tab = tabs->activeTabId();
    RavelWebViewItem* view = nullptr;
    auto waitForPage = [&](QString const& probe, int timeoutMs = 20000) {
        return Harness::pumpUntil([&]() {
            view = tabs->webViewForTab(tab);
            return view && !view->isLoading() && Harness::evalJs(view, QStringLiteral("window.__probe || ''"), 800) == probe;
        }, timeoutMs);
    };
    auto load = [&](QString const& url, QString const& probe) {
        view = tabs->webViewForTab(tab);
        if (view)
            view->loadUrl(url);
        return view && waitForPage(probe);
    };
    auto pending = [&]() { return view && guard->promptPending(view); };
    auto heldCount = [&]() { return view ? guard->promptCount(view) : 0; };
    // A burst of N: the first file is saved and the other N-1 are held behind one prompt.
    auto waitForHeldBurst = [&](QString const& tag, int n) {
        bool const ok = Harness::pumpUntil([&]() { return saved(tag) == 1 && heldCount() == n - 1 && bar() != nullptr; }, 20000);
        Harness::pumpMs(1200); // nothing else may arrive while the prompt is up
        return ok && saved(tag) == 1 && heldCount() == n - 1 && partials() == 0;
    };

    // ---- 1. A page starting 12 downloads: the first is saved, 11 are held behind the prompt ----
    bool const loaded = waitForPage(QStringLiteral("flood-a"));
    h.step(QStringLiteral("1.flood-page-loaded"), loaded, baseA + QStringLiteral("/flood?n=12&t=a"));
    if (!loaded) {
        QCoreApplication::exit(1);
        return;
    }
    bool const burstHeld = waitForHeldBurst(QStringLiteral("a"), 12);
    QString const message = barText();
    QString const expectedMessage = QStringLiteral("%1 wants to download multiple files · 11 files").arg(siteKeyA);
    h.step(QStringLiteral("2.first-saved-rest-held"), burstHeld && pending() && guard->promptSite(view) == siteKeyA,
        QStringLiteral("saved=%1 held=%2 partial files=%3 site=%4").arg(saved(QStringLiteral("a"))).arg(heldCount()).arg(partials()).arg(guard->promptSite(view)));
    h.step(QStringLiteral("3.prompt-bar-text"), message == expectedMessage,
        QStringLiteral("\"%1\"").arg(message));
    QQuickItem* allowButton = findVisibleItem(window->contentItem(), QStringLiteral("downloadPromptAllowButton"));
    QQuickItem* blockButton = findVisibleItem(window->contentItem(), QStringLiteral("downloadPromptBlockButton"));
    h.step(QStringLiteral("4.prompt-buttons"), allowButton && blockButton && bar()
            && bar()->property("allowText").toString() == QStringLiteral("Allow")
            && bar()->property("denyText").toString() == QStringLiteral("Block"));
    shoot(QStringLiteral("download-prompt"));

    // ---- 2. Allow: the 11 held files are saved and the answer is remembered for the site ----
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "allowClicked");
    bool const allSaved = Harness::pumpUntil([&]() { return saved(QStringLiteral("a")) == 12 && !pending(); }, 20000);
    Harness::pumpMs(300);
    h.step(QStringLiteral("5.allow-saves-all"), allSaved && !bar() && partials() == 0,
        QStringLiteral("saved=%1 pending=%2").arg(saved(QStringLiteral("a"))).arg(pending()));
    h.step(QStringLiteral("6.allow-remembered"), guard->sitePermission(siteKeyA) == QStringLiteral("allow")
            && storedPermission(siteKeyA) == QStringLiteral("allow"),
        QStringLiteral("permission=%1 stored=%2").arg(guard->sitePermission(siteKeyA), storedPermission(siteKeyA)));

    // ---- 3. The next burst on the allowed site is saved without asking ----
    bool const reloadedAllowed = load(baseA + QStringLiteral("/flood?n=5&t=b"), QStringLiteral("flood-b"));
    bool const allowedBurst = Harness::pumpUntil([&]() { return saved(QStringLiteral("b")) == 5; }, 20000);
    Harness::pumpMs(500);
    h.step(QStringLiteral("7.remembered-allow-no-prompt"), reloadedAllowed && allowedBurst && !pending() && !bar(),
        QStringLiteral("saved=%1 pending=%2").arg(saved(QStringLiteral("b"))).arg(pending()));

    // ---- 4. Block on another site: nothing more is saved, and it is remembered ----
    bool const loadedB = load(baseB + QStringLiteral("/flood?n=6&t=c"), QStringLiteral("flood-c"));
    bool const heldB = loadedB && waitForHeldBurst(QStringLiteral("c"), 6);
    h.step(QStringLiteral("8.other-site-asks"), heldB && guard->promptSite(view) == siteKeyB && barText().contains(QStringLiteral("5 files")),
        QStringLiteral("saved=%1 held=%2 text=\"%3\"").arg(saved(QStringLiteral("c"))).arg(heldCount()).arg(barText()));
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "denyClicked");
    bool const blockedGone = Harness::pumpUntil([&]() { return !pending() && !bar(); }, 5000);
    Harness::pumpMs(1500);
    h.step(QStringLiteral("9.block-saves-nothing-more"), blockedGone && saved(QStringLiteral("c")) == 1 && partials() == 0,
        QStringLiteral("saved=%1").arg(saved(QStringLiteral("c"))));
    h.step(QStringLiteral("10.block-remembered"), guard->sitePermission(siteKeyB) == QStringLiteral("block")
            && storedPermission(siteKeyB) == QStringLiteral("block") && guard->sitePermission(siteKeyA) == QStringLiteral("allow"),
        QStringLiteral("B=%1 A=%2").arg(guard->sitePermission(siteKeyB), guard->sitePermission(siteKeyA)));
    bool const reloadedBlocked = load(baseB + QStringLiteral("/flood?n=4&t=d"), QStringLiteral("flood-d"));
    bool const firstOfBlocked = Harness::pumpUntil([&]() { return saved(QStringLiteral("d")) == 1; }, 20000);
    Harness::pumpMs(1500);
    h.step(QStringLiteral("11.remembered-block-first-only"), reloadedBlocked && firstOfBlocked && saved(QStringLiteral("d")) == 1 && !pending() && !bar(),
        QStringLiteral("saved=%1 pending=%2").arg(saved(QStringLiteral("d"))).arg(pending()));

    // ---- 5. Reset Site Permissions brings the prompt back; leaving the page drops what is held ----
    guard->resetSitePermissions(siteKeyB);
    bool const reset = guard->sitePermission(siteKeyB) == QStringLiteral("ask") && storedPermission(siteKeyB).isEmpty();
    bool const loadedE = load(baseB + QStringLiteral("/flood?n=5&t=e"), QStringLiteral("flood-e"));
    bool const heldE = loadedE && waitForHeldBurst(QStringLiteral("e"), 5);
    bool const leftPage = load(baseA + QStringLiteral("/plain"), QStringLiteral("plain"));
    Harness::pumpMs(1500);
    h.step(QStringLiteral("12.navigation-drops-held"), reset && heldE && leftPage && !pending() && !bar() && saved(QStringLiteral("e")) == 1,
        QStringLiteral("reset=%1 held=%2 saved=%3 pending=%4").arg(reset).arg(heldE).arg(saved(QStringLiteral("e"))).arg(pending()));

    // ---- 6. A click on the page lets one more download through; one the page starts later is held ----
    bool const loadedF = load(baseB + QStringLiteral("/click-flood?t=f"), QStringLiteral("click-f"));
    bool const firstF = loadedF && Harness::pumpUntil([&]() { return saved(QStringLiteral("f")) == 1; }, 20000);
    Harness::pumpMs(400);
    bool clicked = false;
    int gestures = 0;
    int middleGestures = -1;
    QMetaObject::Connection gestureCount;
    if (view) {
        gestureCount = QObject::connect(view, &RavelWebViewItem::userGesture, view, [&gestures]() { ++gestures; });
        QPointF const centre = view->mapToScene(QPointF(view->width() * 0.5, view->height() * 0.6));
        QPointF const global = window->mapToGlobal(centre);
        // A middle click is not a download gesture (only a left click is).
        // pageHead keeps /click-flood non-scrollable so this middle click does not start
        // middle-button autoscroll (which consumes the following left click since Ladybird 10bc5c9b4c72).
        QMouseEvent middlePress(QEvent::MouseButtonPress, centre, centre, global, Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
        QMouseEvent middleRelease(QEvent::MouseButtonRelease, centre, centre, global, Qt::MiddleButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &middlePress);
        QCoreApplication::sendEvent(window, &middleRelease);
        Harness::pumpMs(200);
        middleGestures = gestures;
        QMouseEvent press(QEvent::MouseButtonPress, centre, centre, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, centre, centre, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
        clicked = Harness::pumpUntil([&]() { return Harness::evalJs(view, QStringLiteral("String(window.__clicks)"), 800) == QStringLiteral("1"); }, 5000);
    }
    bool const gestureSaved = clicked && Harness::pumpUntil([&]() { return saved(QStringLiteral("f")) == 2; }, 20000);
    Harness::pumpMs(500);
    QObject::disconnect(gestureCount);
    h.step(QStringLiteral("13.click-allows-one-more"), firstF && gestureSaved && !pending() && middleGestures == 0 && gestures >= 1,
        QStringLiteral("clicked=%1 saved=%2 pending=%3 gestures middle=%4 total=%5")
            .arg(clicked).arg(saved(QStringLiteral("f"))).arg(pending()).arg(middleGestures).arg(gestures));
    bool const scriptedHeld = Harness::pumpUntil([&]() { return heldCount() == 1 && bar() != nullptr; }, 20000);
    Harness::pumpMs(500);
    h.step(QStringLiteral("14.scripted-download-held"), scriptedHeld && saved(QStringLiteral("f")) == 2 && partials() == 0,
        QStringLiteral("held=%1 saved=%2").arg(heldCount()).arg(saved(QStringLiteral("f"))));
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "denyClicked");
    Harness::pumpUntil([&]() { return !pending(); }, 5000);

    // ---- 7. Site Controls: the Automatic Downloads row, its choices and Reset Site Permissions ----
    QObject* siteControls = root->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
    // Evaluated in SiteControlPopover.qml's own context (where its ids live): the context of an
    // object declared inside it, here the Automatic Downloads flyout.
    QObject* downloadsFlyout = siteControls ? siteControls->findChild<QObject*>(QStringLiteral("siteControlsDownloadsFlyout")) : nullptr;
    if (!downloadsFlyout)
        downloadsFlyout = root->findChild<QObject*>(QStringLiteral("siteControlsDownloadsFlyout"));
    auto inSiteControls = [&](QString const& js) -> QVariant {
        QQmlContext* context = downloadsFlyout ? qmlContext(downloadsFlyout) : nullptr;
        if (!context)
            return {};
        QQmlExpression expr(context, siteControls, js);
        QVariant const value = expr.evaluate();
        if (expr.hasError())
            std::cerr << "  site controls: " << expr.error().toString().toStdString() << '\n';
        return value;
    };
    auto rowState = [&]() {
        return inSiteControls(QStringLiteral("downloadsRow.visible ? downloadsRow.subtitle : 'hidden'")).toString();
    };
    inSiteControls(QStringLiteral("siteControls.openNear(null, false)"));
    bool const scOpen = siteControls && Harness::pumpUntil([&]() { return siteControls->property("opened").toBool(); }, 3000);
    QString const blockedRow = rowState();
    h.step(QStringLiteral("15.site-controls-downloads-row"), scOpen && blockedRow == QStringLiteral("Blocked")
            && guard->sitePermission(siteKeyB) == QStringLiteral("block"),
        QStringLiteral("flyout=%1 open=%2 row=\"%3\" permission=%4").arg(downloadsFlyout != nullptr).arg(scOpen).arg(blockedRow, guard->sitePermission(siteKeyB)));
    inSiteControls(QStringLiteral("siteControls.openDownloadsMenu()"));
    Harness::pumpMs(250);
    int const choices = inSiteControls(QStringLiteral("downloadsFlyout.menuItems.length")).toInt();
    inSiteControls(QStringLiteral("downloadsFlyout.menuItemTriggered('allow')"));
    Harness::pumpMs(250);
    QString const allowedRow = rowState();
    h.step(QStringLiteral("16.site-controls-choice-saved"), choices == 3 && allowedRow == QStringLiteral("Allowed")
            && guard->sitePermission(siteKeyB) == QStringLiteral("allow") && storedPermission(siteKeyB) == QStringLiteral("allow"),
        QStringLiteral("choices=%1 row=\"%2\" stored=%3").arg(choices).arg(allowedRow, storedPermission(siteKeyB)));
    inSiteControls(QStringLiteral("moreFlyout.menuItemTriggered('reset-permissions')"));
    Harness::pumpMs(250);
    QString const resetRow = rowState();
    h.step(QStringLiteral("17.site-controls-reset"), resetRow == QStringLiteral("Ask first")
            && guard->sitePermission(siteKeyB) == QStringLiteral("ask") && storedPermission(siteKeyB).isEmpty()
            && guard->sitePermission(siteKeyA) == QStringLiteral("allow"),
        QStringLiteral("row=\"%1\" B=%2 A=%3").arg(resetRow, guard->sitePermission(siteKeyB), guard->sitePermission(siteKeyA)));
    inSiteControls(QStringLiteral("siteControls.close()"));
    Harness::pumpMs(300);

    // ---- 8. Files the page makes itself (blob:): held ones never reach the disk; Allow can't
    //         fetch them again, so a notice asks the user to start them again from the page ----
    bool const loadedG = load(baseB + QStringLiteral("/blob-flood?n=5&t=g"), QStringLiteral("blob-g"));
    bool const heldG = loadedG && waitForHeldBurst(QStringLiteral("g"), 5);
    Harness::pumpMs(800);
    h.step(QStringLiteral("18.blob-held-never-written"), heldG && saved(QStringLiteral("g")) == 1 && partials() == 0,
        QStringLiteral("saved=%1 held=%2 partial files=%3").arg(saved(QStringLiteral("g"))).arg(heldCount()).arg(partials()));
    if (auto* b = bar())
        QMetaObject::invokeMethod(b, "allowClicked");
    bool const noticeShown = Harness::pumpUntil([&]() {
        return !pending() && findVisibleItem(window->contentItem(), QStringLiteral("downloadNoticeBar")) != nullptr;
    }, 5000);
    auto* noticeText = findVisibleItem(window->contentItem(), QStringLiteral("downloadNoticeMessage"));
    QString const notice = noticeText ? noticeText->property("text").toString() : QString();
    Harness::pumpMs(800);
    h.step(QStringLiteral("19.blob-allow-notice"), noticeShown && saved(QStringLiteral("g")) == 1
            && notice.startsWith(QStringLiteral("4 files from this page couldn't be saved"))
            && notice.endsWith(QStringLiteral("Start them again from the page.")),
        QStringLiteral("saved=%1 notice=\"%2\"").arg(saved(QStringLiteral("g"))).arg(notice));
    if (noticeShown)
        shoot(QStringLiteral("download-notice"));
    if (auto* nb = findVisibleItem(window->contentItem(), QStringLiteral("downloadNoticeBar")))
        QMetaObject::invokeMethod(nb, "allowClicked");
    Harness::pumpUntil([&]() { return !findVisibleItem(window->contentItem(), QStringLiteral("downloadNoticeBar")); }, 3000);

    // ---- 9. Downloads that fail with nothing saved leave the page its first one (RAV-285) ----
    guard->resetSitePermissions(siteKeyB);
    auto inList = [&](QString const& state, QString const& urlPart) {
        QStringList ids;
        for (QVariant const& v : DownloadsManager::instance()->items()) {
            QVariantMap const item = v.toMap();
            if (item.value(QStringLiteral("state")).toString() == state && item.value(QStringLiteral("url")).toString().contains(urlPart))
                ids.append(item.value(QStringLiteral("id")).toString());
        }
        return ids;
    };
    auto failedDownloads = [&](QString const& tag) {
        return static_cast<int>(inList(QStringLiteral("failed"), QStringLiteral("/dead?t=%1&").arg(tag)).size());
    };
    auto start = [&](QString const& link) {
        return Harness::evalJs(view, QStringLiteral("window.__start(%1)").arg(link)) == QStringLiteral("started");
    };
    // In the page `view` shows: two dead links, then a good one that is saved, then one that waits for an answer.
    auto twoDeadOneSavedThenAsks = [&](QString const& tag) {
        bool ok = true;
        for (int i = 0; i < 2; ++i)
            ok = ok && start(QString::number(i)) && Harness::pumpUntil([&]() { return failedDownloads(tag) == i + 1; }, 20000) && !pending();
        ok = ok && start(QStringLiteral("2")) && Harness::pumpUntil([&]() { return saved(tag) == 1; }, 20000) && !pending();
        ok = ok && start(QStringLiteral("3")) && Harness::pumpUntil([&]() { return heldCount() == 1; }, 20000);
        Harness::pumpMs(500);
        return ok && saved(tag) == 1 && partials() == 0;
    };
    auto counts = [&](QString const& tag) {
        return QStringLiteral("failed=%1 saved=%2 held=%3").arg(failedDownloads(tag)).arg(saved(tag)).arg(heldCount());
    };
    bool const failedOnes = load(baseB + QStringLiteral("/fail-first?n=2&t=h"), QStringLiteral("fail-h")) && twoDeadOneSavedThenAsks(QStringLiteral("h"));
    h.step(QStringLiteral("20.failed-downloads-are-not-the-first"), failedOnes, counts(QStringLiteral("h")));
    bool const inFrame = load(baseB + QStringLiteral("/fail-frame?t=i"), QStringLiteral("frame-i")) && twoDeadOneSavedThenAsks(QStringLiteral("i"));
    h.step(QStringLiteral("21.same-in-a-frame"), inFrame, counts(QStringLiteral("i")));

    // A canceled one had its chance.
    bool const stalled = load(baseB + QStringLiteral("/fail-first?n=2&t=j"), QStringLiteral("fail-j")) && start(QStringLiteral("0"))
        && Harness::pumpUntil([&]() { return failedDownloads(QStringLiteral("j")) == 1; }, 20000) && start(QStringLiteral("'stall'"))
        && Harness::pumpUntil([&]() { return inList(QStringLiteral("downloading"), QStringLiteral("/stall?t=j")).size() == 1; }, 20000);
    bool const canceled = stalled && DownloadsManager::instance()->cancelDownload(inList(QStringLiteral("downloading"), QStringLiteral("/stall?t=j")).first())
        && Harness::pumpUntil([&]() { return inList(QStringLiteral("cancelled"), QStringLiteral("/stall?t=j")).size() == 1; }, 5000);
    bool const asksAfterCancel = canceled && start(QStringLiteral("2")) && Harness::pumpUntil([&]() { return heldCount() == 1; }, 20000);
    Harness::pumpMs(500);
    h.step(QStringLiteral("22.a-canceled-one-counts"), asksAfterCancel && saved(QStringLiteral("j")) == 0 && partials() == 0,
        QStringLiteral("stalled=%1 canceled=%2 %3").arg(stalled).arg(canceled).arg(counts(QStringLiteral("j"))));

    // Failing without end: it stops by itself, nobody is asked, and a good one doesn't get through either.
    int const limit = DownloadGate::kFreeStartLimit;
    int const dead = limit * 2;
    bool const streamed = load(baseB + QStringLiteral("/fail-first?n=%1&t=k").arg(dead), QStringLiteral("fail-k"))
        && Harness::evalJs(view, QStringLiteral("(()=>{for(let i=0;i<%1;i++)window.__start(i);return 'started';})()").arg(dead)) == QStringLiteral("started")
        && Harness::pumpUntil([&]() { return failedDownloads(QStringLiteral("k")) >= limit; }, 20000);
    Harness::pumpMs(1500);
    bool const goodOne = streamed && start(QString::number(dead));
    Harness::pumpMs(1500);
    h.step(QStringLiteral("23.a-stream-of-failures-stops"),
        goodOne && failedDownloads(QStringLiteral("k")) == limit && saved(QStringLiteral("k")) == 0 && !pending() && !bar(),
        QStringLiteral("limit=%1 %2").arg(limit).arg(counts(QStringLiteral("k"))));

    // A window the page opens: only after a click, with a count of its own that the opener can't renew.
    auto tabIds = [&]() {
        QSet<int> ids;
        for (auto const& t : tabs->tabs())
            ids.insert(t.id);
        return ids;
    };
    bool const loadedPopup = load(baseB + QStringLiteral("/fail-popup?t=m"), QStringLiteral("popup-m"));
    QSet<int> const before = tabIds();
    QString const withoutClick = loadedPopup ? Harness::evalJs(view, QStringLiteral("window.__open()")) : QString();
    Harness::pumpMs(1000);
    bool const noneOpened = loadedPopup && tabIds() == before;
    RavelWebViewItem* const opener = view;
    if (noneOpened) {
        QPointF const centre = view->mapToScene(QPointF(view->width() * 0.5, view->height() * 0.6));
        QPointF const global = window->mapToGlobal(centre);
        QMouseEvent press(QEvent::MouseButtonPress, centre, centre, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, centre, centre, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
    }
    int popupTab = -1;
    bool const opened = noneOpened && Harness::pumpUntil([&]() {
        QSet<int> const added = tabIds() - before;
        popupTab = added.isEmpty() ? -1 : *added.cbegin();
        view = popupTab >= 0 ? tabs->webViewForTab(popupTab) : nullptr;
        return view && !view->isLoading() && Harness::evalJs(view, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("fail-m");
    }, 20000);
    bool const popupCounts = opened && view != opener && twoDeadOneSavedThenAsks(QStringLiteral("m"));
    QString const popupDetail = counts(QStringLiteral("m"));
    // The opener sends the window to a new page: what it held goes, its count stays.
    bool const moved = popupCounts
        && Harness::evalJs(opener, QStringLiteral("(()=>{window.__w.location.href='%1/fail-first?n=2&t=n';return 'moved';})()").arg(baseB)) == QStringLiteral("moved")
        && Harness::pumpUntil([&]() { return !view->isLoading() && Harness::evalJs(view, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("fail-n"); }, 20000);
    int const heldBefore = heldCount();
    bool const stillAsks = moved && start(QStringLiteral("2")) && Harness::pumpUntil([&]() { return heldCount() == heldBefore + 1; }, 20000);
    Harness::pumpMs(500);
    h.step(QStringLiteral("24.same-in-a-window-the-page-opens"), popupCounts && stillAsks && saved(QStringLiteral("n")) == 0,
        QStringLiteral("without a click=%1 opened=%2 %3; moved=%4 held=%5 saved=%6")
            .arg(withoutClick).arg(opened).arg(popupDetail).arg(moved).arg(heldCount()).arg(saved(QStringLiteral("n"))));
    if (popupTab >= 0)
        tabs->closeTab(popupTab);
    tabs->activateTab(tab);
    Harness::pumpMs(300);

    // Block while the page's first file has no byte yet; that one then fails. Nothing more is saved.
    guard->resetSitePermissions(siteKeyB);
    bool const worker = load(baseB + QStringLiteral("/sw/page?t=p"), QStringLiteral("sw-p"));
    int const viewKey = guard->viewKeyFor(view);
    bool const firstRuns = worker && Harness::evalJs(view, QStringLiteral("window.__slow()")) == QStringLiteral("started")
        && Harness::pumpUntil([&]() { return guard->gateForTesting().downloadCount(viewKey) == 1; }, 10000);
    bool const secondWaits = firstRuns && start(QStringLiteral("0")) && Harness::pumpUntil([&]() { return heldCount() == 1 && bar() != nullptr; }, 10000);
    if (secondWaits)
        QMetaObject::invokeMethod(bar(), "denyClicked");
    bool const answered = secondWaits && Harness::pumpUntil([&]() { return !pending(); }, 5000)
        && Harness::evalJs(view, QStringLiteral("window.__fail()")) == QStringLiteral("failing")
        && Harness::pumpUntil([&]() { return inList(QStringLiteral("failed"), QStringLiteral("/sw/file?t=p")).size() == 1; }, 10000);
    bool const triesAgain = answered && start(QStringLiteral("1"));
    Harness::pumpMs(2000);
    h.step(QStringLiteral("25.block-holds-when-the-first-fails-later"),
        triesAgain && saved(QStringLiteral("p")) == 0 && !pending() && guard->sitePermission(siteKeyB) == QStringLiteral("block"),
        QStringLiteral("worker=%1 (%2) first runs=%3 second waits=%4 failed after the answer=%5 saved=%6")
            .arg(worker).arg(worker ? QString() : Harness::evalJs(view, QStringLiteral("window.__error || ''")))
            .arg(firstRuns).arg(secondWaits).arg(answered).arg(saved(QStringLiteral("p"))));

    h.step(QStringLiteral("26.no-qml-warnings"), qmlWarnings.isEmpty(), QStringLiteral("%1 warning(s)").arg(qmlWarnings.size()));
    for (auto const& w : qmlWarnings)
        std::cerr << "  QML warning: " << w.toString().toStdString() << "\n";

    if (h.failures > 0) {
        std::cerr << "ravel-shell: verify-download-flood FAILED (" << h.failures << " check(s) failed)\n";
        QCoreApplication::exit(1);
        return;
    }
    std::cout << "ravel-shell: verify-download-flood OK (first file saved, burst held and asked once, Allow saves all and is "
                 "remembered, Block saves nothing more and is remembered, leaving the page drops held files, a click allows one more, "
                 "failed ones aren't the page's first and stop after a while)\n"
              << std::flush;
    QCoreApplication::exit(0);
}

}
