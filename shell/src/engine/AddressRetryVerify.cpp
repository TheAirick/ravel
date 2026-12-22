#include "engine/AddressRetryVerify.h"

#include "config/RavelConfig.h"
#include "engine/FailedHostLookups.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <LibWebView/Application.h>
#include <LibWebView/Settings.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThread>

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

constexpr uint32_t kWebAddress = 0x7f000001u;     // 127.0.0.1
constexpr uint32_t kRefusedAddress = 0x7f000009u; // 127.0.0.9: nothing listens
constexpr uint32_t kSilentAddress = 0x7f00000au;  // 127.0.0.10: listens, never answers

int boundSocket(int type, uint32_t address, uint16_t port, uint16_t* actualPort)
{
    int const fd = ::socket(AF_INET, type | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(address);
    addr.sin_port = htons(port);
    socklen_t len = sizeof(addr);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0
        || (type == SOCK_STREAM && ::listen(fd, 64) != 0)
        || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        return -1;
    }
    if (actualPort)
        *actualPort = ntohs(addr.sin_port);
    return fd;
}

struct Harness {
    int failures { 0 };

    void step(QString const& name, bool ok, QString const& detail)
    {
        std::string const line = QStringLiteral("ravel-shell: verify-address-retry [%1] %2 (%3)")
                                     .arg(name, ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), detail)
                                     .toStdString();
        failures += ok ? 0 : 1;
        (ok ? std::cout : std::cerr) << line << "\n" << std::flush;
    }

    static bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
    {
        QElapsedTimer t;
        t.start();
        do {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
            if (pred())
                return true;
            QThread::msleep(5);
        } while (t.elapsed() < timeoutMs);
        return false;
    }

    static void pumpMs(int ms)
    {
        pumpUntil([] { return false; }, ms);
    }
};

RavelWebViewItem* shownWebView(QQuickItem* item)
{
    if (auto* view = qobject_cast<RavelWebViewItem*>(item); view && !view->url().isEmpty())
        return view;
    for (auto* child : item->childItems()) {
        if (auto* view = shownWebView(child))
            return view;
    }
    return nullptr;
}

bool showsPage(RavelWebViewItem const* view, QString const& host)
{
    return view && !view->isLoading() && view->url().contains(host) && view->title() == QStringLiteral("Page at ") + host;
}

bool showsError(RavelWebViewItem const* view, QString const& host)
{
    return view && !view->isLoading() && view->title().contains(QStringLiteral("reach")) && view->title().contains(host);
}

}

AddressRetryFixtureServer::~AddressRetryFixtureServer()
{
    stop();
}

bool AddressRetryFixtureServer::start()
{
    m_lookupFd = boundSocket(SOCK_DGRAM, kWebAddress, 0, &m_lookupPort);
    m_webFd = boundSocket(SOCK_STREAM, kWebAddress, 0, &m_webPort);
    m_silentFd = boundSocket(SOCK_STREAM, kSilentAddress, m_webPort, nullptr);
    if (m_lookupFd < 0 || m_webFd < 0 || m_silentFd < 0) {
        stop();
        return false;
    }
    m_stop = false;
    m_lookupThread = std::thread([this] { lookupLoop(); });
    m_webThread = std::thread([this] { webLoop(); });
    return true;
}

void AddressRetryFixtureServer::stop()
{
    m_stop = true;
    for (auto* thread : { &m_lookupThread, &m_webThread }) {
        if (thread->joinable())
            thread->join();
    }
    for (int* fd : { &m_lookupFd, &m_webFd, &m_silentFd }) {
        if (*fd >= 0)
            ::close(*fd);
        *fd = -1;
    }
}

QString AddressRetryFixtureServer::url(QString const& host, QString const& path) const
{
    return QStringLiteral("http://%1:%2%3").arg(host).arg(m_webPort).arg(path);
}

void AddressRetryFixtureServer::setAnswer(QString const& host, Answer answer)
{
    std::lock_guard const lock(m_mutex);
    m_answers.insert(host.toUtf8(), answer);
}

int AddressRetryFixtureServer::lookups(QString const& host) const
{
    std::lock_guard const lock(m_mutex);
    return m_lookups.value(host.toUtf8());
}

void AddressRetryFixtureServer::lookupLoop()
{
    while (!m_stop) {
        pollfd pfd { m_lookupFd, POLLIN, 0 };
        if (::poll(&pfd, 1, 100) <= 0)
            continue;
        char buf[1500];
        sockaddr_in from {};
        socklen_t fromLen = sizeof(from);
        ssize_t const n = ::recvfrom(m_lookupFd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n < 17)
            continue;
        QByteArray const query(buf, n);

        // The question: length-prefixed labels up to an empty one, then type and class.
        QByteArray name;
        qsizetype at = 12;
        while (at < query.size() && query[at] != 0) {
            auto const length = static_cast<quint8>(query[at]);
            if (!name.isEmpty())
                name += '.';
            name += query.mid(at + 1, length);
            at += 1 + length;
        }
        if (at + 5 > query.size())
            continue;
        QByteArray const question = query.mid(12, at + 5 - 12);
        bool const asksIpv4 = query[at + 1] == 0 && query[at + 2] == 1;
        name = name.toLower();

        Answer answer = Answer::Missing;
        {
            std::lock_guard const lock(m_mutex);
            answer = m_answers.value(name, Answer::Missing);
            if (asksIpv4)
                ++m_lookups[name];
        }
        bool const missing = answer == Answer::Missing;
        bool const hasAddress = asksIpv4 && !missing;

        QByteArray reply = query.left(2);
        reply += '\x81';
        reply += missing ? '\x83' : '\x80';
        reply += QByteArray::fromHex("0001");
        reply += QByteArray::fromHex(hasAddress ? "00010000" : "00000001");
        reply += QByteArray::fromHex("0000");
        reply += question;
        if (hasAddress) {
            uint32_t const address = htonl(answer == Answer::Right ? kWebAddress
                    : answer == Answer::Refused                    ? kRefusedAddress
                                                                   : kSilentAddress);
            reply += QByteArray::fromHex("c00c00010001" "0000003c" "0004");
            reply += QByteArray(reinterpret_cast<char const*>(&address), 4);
        } else {
            // SOA of the root, all of whose times are 60 s: how long "no such name" may be remembered.
            reply += QByteArray::fromHex("0000060001" "0000003c" "0016" "0000" "00000001" "0000003c" "0000003c" "0000003c" "0000003c");
        }
        ::sendto(m_lookupFd, reply.constData(), static_cast<size_t>(reply.size()), 0, reinterpret_cast<sockaddr*>(&from), fromLen);
    }
}

void AddressRetryFixtureServer::webLoop()
{
    while (!m_stop) {
        pollfd pfd { m_webFd, POLLIN, 0 };
        if (::poll(&pfd, 1, 100) <= 0)
            continue;
        int const fd = ::accept4(m_webFd, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd >= 0) {
            serveWeb(fd);
            ::close(fd);
        }
    }
}

void AddressRetryFixtureServer::serveWeb(int fd)
{
    QByteArray request;
    while (!request.contains("\r\n\r\n")) {
        pollfd pfd { fd, POLLIN, 0 };
        char buf[2048];
        if (::poll(&pfd, 1, 500) <= 0)
            return;
        ssize_t const n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            return;
        request.append(buf, n);
    }
    QByteArray const target = request.left(request.indexOf('\r')).split(' ').value(1);
    QByteArray const path = target.left(target.indexOf('?') < 0 ? target.size() : target.indexOf('?'));
    QByteArray const argument = target.mid(path.size() + 1);

    QByteArray body = "<!doctype html><meta charset=utf-8><script>document.title='Page at '+location.hostname</script>";
    if (path == "/link")
        body += "<a href='" + argument + "' style='position:fixed;inset:0;background:#dbeafe'>link</a>";
    else if (path == "/jump")
        body += "<script>setTimeout(()=>{location.href='" + argument + "'},50)</script>";
    else
        body += "<h1>A page</h1>";
    QByteArray const reply = "HTTP/1.1 " + QByteArray(path == "/favicon.ico" ? "404 Not Found" : "200 OK")
        + "\r\nContent-Type: text/html\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: "
        + QByteArray::number(body.size()) + "\r\n\r\n" + body;
    (void)::send(fd, reply.constData(), static_cast<size_t>(reply.size()), MSG_NOSIGNAL);
}

void runAddressRetryVerify(QQmlApplicationEngine& engine, AddressRetryFixtureServer& server, QList<QQmlError> const& qmlWarnings)
{
    using Answer = AddressRetryFixtureServer::Answer;
    Harness h;
    auto* root = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* peekWindow = root ? root->findChild<QQuickWindow*>(QStringLiteral("peekWindow")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!tabs || !peekWindow || !config) {
        h.step(QStringLiteral("0.bootstrap"), false, QStringLiteral("missing window, tabManager, peekWindow or config"));
        QCoreApplication::exit(1);
        return;
    }
    WebView::Application::settings().set_dns_settings(
        WebView::DNSOverUDP { .server_address = "127.0.0.1", .port = server.lookupPort(), .validate_dnssec_locally = false },
        /*override_by_command_line=*/true);

    // A name of its own for every case, so that nothing is remembered from another one.
    auto host = [](char const* name) { return QStringLiteral("%1.example").arg(QLatin1String(name)); };
    auto active = [&] { return tabs->webViewForTab(tabs->activeTabId()); };
    auto freshLookups = [] { return FailedHostLookups::lookupsForTesting(); };
    constexpr int kPromptMs = 4000;

    QString const good = host("good");
    server.setAnswer(good, Answer::Right);

    // ---- 1. Normal pages: one lookup, nothing extra on reload or a second visit ----
    tabs->createTab(server.url(good), true);
    bool const firstLoad = Harness::pumpUntil([&] { return showsPage(active(), good); }, 15000);
    quint64 const generation = active() ? active()->navigationGeneration() : 0;
    tabs->reload();
    bool const reloaded = Harness::pumpUntil([&] { return active()->navigationGeneration() > generation && showsPage(active(), good); }, kPromptMs);
    h.step(QStringLiteral("1.normal-pages-no-extra-lookups"),
        firstLoad && reloaded && server.lookups(good) == 1 && freshLookups() == 0,
        QStringLiteral("loaded=%1 reloaded=%2 lookups=%3 fresh=%4").arg(firstLoad).arg(reloaded).arg(server.lookups(good)).arg(freshLookups()));

    // ---- 2. The address turns up after "Can't reach": each way of trying again works at once ----
    // Runs `tryAgain` on a tab showing the error page for the case's host and expects the page in `view()`.
    auto recovers = [&](char const* name, std::function<void(QString const& host)> const& tryAgain, std::function<RavelWebViewItem*()> const& view, Answer before = Answer::Missing) {
        QString const site = host(name);
        server.setAnswer(site, before);
        tabs->createTab(server.url(site), true);
        bool const failed = Harness::pumpUntil([&] { return showsError(active(), site); }, 15000);
        int const lookupsBefore = server.lookups(site);
        quint64 const freshBefore = freshLookups();
        server.setAnswer(site, Answer::Right);
        Harness::pumpMs(100);
        QElapsedTimer took;
        took.start();
        tryAgain(site);
        bool const works = Harness::pumpUntil([&] { return showsPage(view(), site); }, kPromptMs);
        qint64 const ms = took.elapsed();
        int const asked = server.lookups(site) - lookupsBefore;
        h.step(QStringLiteral("2.%1").arg(QLatin1String(name)), failed && works && asked == 1 && freshLookups() - freshBefore == 1,
            QStringLiteral("failedFirst=%1 worksOnNextTry=%2 took=%3ms asked=%4 fresh=%5 title=%6")
                .arg(failed).arg(works).arg(ms).arg(asked).arg(freshLookups() - freshBefore).arg(view() ? view()->title() : QString()));
    };
    auto clickMiddle = [&](RavelWebViewItem* view) {
        if (view)
            view->sendSyntheticClickForTesting(view->width() / 2, view->height() / 2, Qt::LeftButton, Qt::NoModifier);
    };

    recovers("address-bar", [&](QString const& site) { tabs->navigateActive(server.url(site)); }, active);
    recovers("reload", [&](QString const&) { tabs->reload(); }, active);
    recovers("other-tab", [&](QString const& site) { tabs->createTab(server.url(site), true); }, active);
    recovers("try-again-button", [&](QString const&) {
        // The error page puts the focus on its button; click where it is.
        auto* view = active();
        QString where;
        view->evaluateJavaScript(QStringLiteral("(()=>{const r=document.getElementById('try-again').getBoundingClientRect();return (r.x+r.width/2)+','+(r.y+r.height/2)})()"),
            [&where](QString const& result) { where = result; });
        Harness::pumpUntil([&] { return !where.isEmpty(); }, 3000);
        QStringList const xy = where.remove(QLatin1Char('"')).split(QLatin1Char(','));
        if (xy.size() == 2)
            view->sendSyntheticClickForTesting(xy[0].toDouble(), xy[1].toDouble(), Qt::LeftButton, Qt::NoModifier);
    }, active);
    recovers("link", [&](QString const& site) {
        tabs->navigateActive(server.url(good, QStringLiteral("/link?") + server.url(site)));
        Harness::pumpUntil([&] { return showsPage(active(), good); }, kPromptMs);
        Harness::pumpMs(200);
        clickMiddle(active());
    }, active);
    recovers("back", [&](QString const&) {
        tabs->navigateActive(server.url(good));
        Harness::pumpUntil([&] { return showsPage(active(), good); }, kPromptMs);
        tabs->goBack();
    }, active);
    recovers("mini-ravel", [&](QString const& site) {
        tabs->requestOpenInPeekForSpace(server.url(site), false, tabs->activeWorkspaceId(), false);
    }, [&]() -> RavelWebViewItem* {
        return shownWebView(peekWindow->contentItem());
    });
    recovers("wrong-address", [&](QString const& site) { tabs->navigateActive(server.url(site)); }, active, Answer::Refused);

    // Searches with the default engine: each one asks again. (Its real address is never contacted: the
    // lookup server first knows no such name, then names this PC, where nothing answers on its port.)
    {
        QString const site = QStringLiteral("duckduckgo.com");
        config->setSearchEngine(QStringLiteral("duckduckgo"));
        bool failed = true;
        QList<int> asked;
        for (int i = 0; i < 4; ++i) {
            if (i == 3)
                server.setAnswer(site, Answer::Right);
            int const before = server.lookups(site);
            quint64 const generation = i > 1 ? active()->navigationGeneration() : 0;
            QString const words = QStringLiteral("linux browser %1").arg(i);
            i > 1 ? tabs->navigateActive(words) : void(tabs->commitDraft(words));
            Harness::pumpUntil([&] { return server.lookups(site) > before; }, kPromptMs);
            failed = Harness::pumpUntil([&] { return active() && (i <= 1 || active()->navigationGeneration() > generation) && showsError(active(), site); }, kPromptMs) && failed;
            Harness::pumpMs(100);
            asked.append(server.lookups(site) - before);
        }
        h.step(QStringLiteral("2.search"), failed && asked == QList<int> { 1, 1, 1, 1 },
            QStringLiteral("errorShown=%1 askedPerSearch=%2,%3,%4,%5").arg(failed).arg(asked[0]).arg(asked[1]).arg(asked[2]).arg(asked[3]));
    }

    // ---- 3. A wrong address that never answers: no error page yet, but the person tries again ----
    {
        QString const site = host("silent-address");
        server.setAnswer(site, Answer::Unanswered);
        tabs->createTab(server.url(site), true);
        Harness::pumpMs(5400);
        bool const stillLoading = active() && active()->isLoading();
        server.setAnswer(site, Answer::Right);
        tabs->navigateActive(server.url(site));
        bool const works = Harness::pumpUntil([&] { return showsPage(active(), site); }, kPromptMs);
        h.step(QStringLiteral("3.silent-address"), stillLoading && works && server.lookups(site) == 2,
            QStringLiteral("stillLoading=%1 worksOnNextTry=%2 lookups=%3").arg(stillLoading).arg(works).arg(server.lookups(site)));
    }

    // ---- 4. Only the host that failed was looked up again ----
    tabs->createTab(server.url(good), true);
    bool const goodAgain = Harness::pumpUntil([&] { return showsPage(active(), good); }, kPromptMs);
    h.step(QStringLiteral("4.other-sites-keep-their-address"), goodAgain && server.lookups(good) == 1,
        QStringLiteral("loaded=%1 lookups=%2").arg(goodAgain).arg(server.lookups(good)));

    // ---- 5. A site that doesn't exist: the error page comes promptly every time, one question per try ----
    {
        QString const site = host("missing");
        tabs->createTab(server.url(site), true);
        bool failed = Harness::pumpUntil([&] { return showsError(active(), site); }, 15000);
        qint64 slowest = 0;
        int const lookupsBefore = server.lookups(site);
        for (int i = 0; i < 3; ++i) {
            QElapsedTimer took;
            took.start();
            quint64 const before = active()->navigationGeneration();
            tabs->navigateActive(server.url(site, QStringLiteral("/page?%1").arg(i)));
            failed = failed && Harness::pumpUntil([&] { return active()->navigationGeneration() > before && showsError(active(), site); }, kPromptMs);
            slowest = std::max(slowest, took.elapsed());
        }
        int const asked = server.lookups(site) - lookupsBefore;
        h.step(QStringLiteral("5.missing-site-fails-promptly"), failed && asked == 3 && slowest < 2000,
            QStringLiteral("errorShown=%1 asked=%2 slowest=%3ms").arg(failed).arg(asked).arg(slowest));

        // ---- 6. A page going there by itself doesn't have it looked up again ----
        quint64 const freshBefore = freshLookups();
        for (int i = 0; i < 3; ++i) {
            tabs->navigateActive(server.url(good, QStringLiteral("/jump?") + server.url(site)));
            failed = Harness::pumpUntil([&] { return showsPage(active(), good); }, kPromptMs)
                && Harness::pumpUntil([&] { return showsError(active(), site); }, kPromptMs) && failed;
        }
        h.step(QStringLiteral("6.page-alone-asks-nothing"), failed && freshLookups() == freshBefore,
            QStringLiteral("errorShown=%1 fresh=%2").arg(failed).arg(freshLookups() - freshBefore));

        // ---- 7. A Sandboxed Space doesn't know what failed elsewhere ----
        QString const sandboxed = tabs->createWorkspace(QStringLiteral("Address Retry Sandbox"));
        config->setSpaceLoginsMode(sandboxed, QStringLiteral("sandboxed"));
        Harness::pumpMs(100);
        int const tab = tabs->createTabInWorkspace(sandboxed, server.url(site), true);
        auto sandboxedView = [&] { return tabs->webViewForTab(tab); };
        bool const failedThere = Harness::pumpUntil([&] { return showsError(sandboxedView(), site); }, 15000);
        bool const isPrivate = sandboxedView() && sandboxedView()->privateSession();
        bool const knewNothing = freshLookups() == freshBefore;
        server.setAnswer(site, Answer::Right);
        if (sandboxedView())
            sandboxedView()->reload();
        bool const works = Harness::pumpUntil([&] { return showsPage(sandboxedView(), site); }, kPromptMs);
        h.step(QStringLiteral("7.sandboxed-space-separate"), failedThere && isPrivate && knewNothing && works && freshLookups() == freshBefore + 1,
            QStringLiteral("failedFirst=%1 sandboxed=%2 firstTryAskedNothingExtra=%3 worksOnNextTry=%4").arg(failedThere).arg(isPrivate).arg(knewNothing).arg(works));
    }

    h.step(QStringLiteral("8.no-qml-warnings"), qmlWarnings.isEmpty(), QStringLiteral("%1").arg(qmlWarnings.size()));
    std::cout << "ravel-shell: verify-address-retry " << (h.failures ? "FAILED" : "passed") << " (" << h.failures << " failures)\n" << std::flush;
    QCoreApplication::exit(h.failures ? 1 : 0);
}

}
