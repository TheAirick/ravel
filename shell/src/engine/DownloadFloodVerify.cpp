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
        QByteArray body = pageHead("Fail First", "linear-gradient(135deg,#475569,#0f766e)") + "<h1>Two broken links, two good ones</h1>";
        for (int i = 0; i < 4; ++i) {
            QByteArray const index = QByteArray::number(i);
            body += "<a id=\"l" + index + "\" download href=\"" + (i < 2 ? "/dead" : "/dl") + "?t=" + tag + "&i=" + index + "\">" + index + "</a>";
        }
        body += "<script>window.__probe='fail-" + tag + "';"
                "window.__start=i=>{document.getElementById('l'+i).click();return 'started';};</script></body></html>";
        resp = htmlResponse(body);
    } else if (path == "/dead") {
        ::close(fd);
        return;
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

    // ---- 9. A download that fails with nothing saved leaves the page its first one, once (RAV-285) ----
    guard->resetSitePermissions(siteKeyB);
    auto failedDownloads = [&](QString const& tag) {
        int count = 0;
        for (QVariant const& v : DownloadsManager::instance()->items()) {
            QVariantMap const item = v.toMap();
            count += item.value(QStringLiteral("state")).toString() == QStringLiteral("failed")
                && item.value(QStringLiteral("url")).toString().contains(QStringLiteral("/dead?t=%1&").arg(tag));
        }
        return count;
    };
    auto start = [&](int link) { return Harness::evalJs(view, QStringLiteral("window.__start(%1)").arg(link)) == QStringLiteral("started"); };
    bool const failedFirst = load(baseB + QStringLiteral("/fail-first?t=h"), QStringLiteral("fail-h")) && start(0)
        && Harness::pumpUntil([&]() { return failedDownloads(QStringLiteral("h")) == 1; }, 20000);
    bool const nextSaved = failedFirst && start(2) && Harness::pumpUntil([&]() { return saved(QStringLiteral("h")) == 1; }, 20000) && !pending();
    bool const thenAsks = nextSaved && start(3) && Harness::pumpUntil([&]() { return heldCount() == 1; }, 20000);
    Harness::pumpMs(500);
    h.step(QStringLiteral("20.failed-download-is-not-the-first"), thenAsks && saved(QStringLiteral("h")) == 1 && partials() == 0,
        QStringLiteral("failed=%1 saved=%2 held=%3").arg(failedDownloads(QStringLiteral("h"))).arg(saved(QStringLiteral("h"))).arg(heldCount()));
    bool failedTwice = load(baseB + QStringLiteral("/fail-first?t=i"), QStringLiteral("fail-i"));
    for (int i = 0; i < 2; ++i)
        failedTwice = failedTwice && start(i) && Harness::pumpUntil([&]() { return failedDownloads(QStringLiteral("i")) == i + 1; }, 20000);
    bool const asksAtOnce = failedTwice && start(2) && Harness::pumpUntil([&]() { return heldCount() == 1; }, 20000);
    Harness::pumpMs(500);
    h.step(QStringLiteral("21.failing-on-purpose-gets-no-more"), asksAtOnce && saved(QStringLiteral("i")) == 0 && partials() == 0,
        QStringLiteral("failed=%1 saved=%2 held=%3").arg(failedDownloads(QStringLiteral("i"))).arg(saved(QStringLiteral("i"))).arg(heldCount()));

    h.step(QStringLiteral("22.no-qml-warnings"), qmlWarnings.isEmpty(), QStringLiteral("%1 warning(s)").arg(qmlWarnings.size()));
    for (auto const& w : qmlWarnings)
        std::cerr << "  QML warning: " << w.toString().toStdString() << "\n";

    if (h.failures > 0) {
        std::cerr << "ravel-shell: verify-download-flood FAILED (" << h.failures << " check(s) failed)\n";
        QCoreApplication::exit(1);
        return;
    }
    std::cout << "ravel-shell: verify-download-flood OK (first file saved, burst held and asked once, Allow saves all and is "
                 "remembered, Block saves nothing more and is remembered, leaving the page drops held files, a click allows one more, "
                 "a failed one isn't the page's first)\n"
              << std::flush;
    QCoreApplication::exit(0);
}

}
