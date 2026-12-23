#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/SessionCookiesStore.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QVector>

#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <cstring>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace Ravel {

namespace {

class SessionCookiesFixtureServer final {
public:
    struct RecordedRequest {
        QString path;
        QString cookieHeader;
    };

    ~SessionCookiesFixtureServer() { stop(); }

    bool start()
    {
        if (m_listenFd >= 0)
            return true;
        int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return false;
        int opt = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(0);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(fd, 16) != 0) {
            ::close(fd);
            return false;
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            ::close(fd);
            return false;
        }
        m_port = ntohs(addr.sin_port);
        m_listenFd = fd;
        m_stop.store(false, std::memory_order_release);
        m_thread = std::thread([this]() { runLoop(); });
        return true;
    }

    void stop()
    {
        m_stop.store(true, std::memory_order_release);
        if (m_listenFd >= 0) {
            ::shutdown(m_listenFd, SHUT_RDWR);
            ::close(m_listenFd);
            m_listenFd = -1;
        }
        if (m_thread.joinable())
            m_thread.join();
    }

    QString baseUrl() const
    {
        return QStringLiteral("http://127.0.0.1:%1").arg(m_port);
    }

    void clearRecorded()
    {
        std::lock_guard lock(m_reqMutex);
        m_recorded.clear();
    }

    QVector<RecordedRequest> recordedForPath(QString const& path) const
    {
        std::lock_guard lock(m_reqMutex);
        QVector<RecordedRequest> out;
        for (auto const& r : m_recorded) {
            if (r.path == path)
                out.append(r);
        }
        return out;
    }

private:
    static QString htmlEscape(QString s)
    {
        s.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
        s.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
        s.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
        s.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
        return s;
    }

    void runLoop()
    {
        while (!m_stop.load(std::memory_order_acquire)) {
            pollfd pfd {};
            pfd.fd = m_listenFd;
            pfd.events = POLLIN;
            int const pr = ::poll(&pfd, 1, 100);
            if (pr <= 0)
                continue;
            int const clientFd = ::accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
            if (clientFd < 0)
                continue;
            handleClient(clientFd);
            ::close(clientFd);
        }
    }

    void handleClient(int fd)
    {
        QByteArray raw;
        raw.reserve(4096);
        char buf[2048];
        for (int tries = 0; tries < 20; ++tries) {
            pollfd pfd { fd, POLLIN, 0 };
            if (::poll(&pfd, 1, 150) <= 0)
                break;
            ssize_t const n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0)
                break;
            raw.append(buf, static_cast<qsizetype>(n));
            if (raw.contains("\r\n\r\n"))
                break;
        }
        if (raw.isEmpty())
            return;

        QList<QByteArray> const lines = raw.split('\n');
        QList<QByteArray> const reqParts = lines.value(0).trimmed().split(' ');
        QString const rawTarget = QString::fromUtf8(reqParts.value(1));
        QUrl const parsedUrl(QStringLiteral("http://127.0.0.1") + rawTarget);
        QString const path = parsedUrl.path();
        QUrlQuery const query(parsedUrl);

        QString cookieHeader;
        for (int i = 1; i < lines.size(); ++i) {
            QByteArray const line = lines.at(i).trimmed();
            if (line.isEmpty())
                break;
            if (line.toLower().startsWith("cookie:")) {
                QString const val = QString::fromUtf8(line.mid(7)).trimmed();
                if (!cookieHeader.isEmpty())
                    cookieHeader += QStringLiteral("; ");
                cookieHeader += val;
            }
        }

        {
            std::lock_guard lock(m_reqMutex);
            m_recorded.append(RecordedRequest { path, cookieHeader });
        }

        QByteArray extraHeaders;
        QByteArray body;
        if (path == QStringLiteral("/set")) {
            QString const sVal = query.queryItemValue(QStringLiteral("s"));
            QString const pVal = query.queryItemValue(QStringLiteral("p"));
            if (!sVal.isEmpty())
                extraHeaders += "Set-Cookie: wide=" + sVal.toUtf8() + "; Path=/; SameSite=Lax\r\n";
            if (!pVal.isEmpty())
                extraHeaders += "Set-Cookie: persist=" + pVal.toUtf8() + "; Path=/; Max-Age=86400; SameSite=Lax\r\n";
            body = "<!doctype html><html><head><title>Set</title></head><body><h1>set</h1></body></html>";
        } else if (path == QStringLiteral("/set-private")) {
            QString const sVal = query.queryItemValue(QStringLiteral("s"));
            QString const pVal = query.queryItemValue(QStringLiteral("p"));
            if (!sVal.isEmpty())
                extraHeaders += "Set-Cookie: priv_sess=" + sVal.toUtf8() + "; Path=/; SameSite=Lax\r\n";
            if (!pVal.isEmpty())
                extraHeaders += "Set-Cookie: priv_persist=" + pVal.toUtf8() + "; Path=/; Max-Age=86400; SameSite=Lax\r\n";
            body = "<!doctype html><html><head><title>SetPrivate</title></head><body><h1>set-private</h1></body></html>";
        } else if (path == QStringLiteral("/check") || path == QStringLiteral("/echo")) {
            QString const escaped = htmlEscape(cookieHeader);
            body = QStringLiteral(
                "<!doctype html><html><head><title>%1</title></head><body>"
                "<div id=\"hdr\">%2</div>"
                "<script>window.__httpCookie = document.getElementById('hdr').textContent;</script>"
                "</body></html>")
                       .arg(path == QStringLiteral("/check") ? QStringLiteral("Check") : QStringLiteral("Echo"), escaped)
                       .toUtf8();
        } else {
            body = "<!doctype html><html><head><title>Idle</title></head><body>ok</body></html>";
        }

        QByteArray resp = "HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/html; charset=utf-8\r\n"
                          "Cache-Control: no-store\r\n"
                          "Connection: close\r\n"
            + extraHeaders
            + "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n"
            + body;
        qsizetype sent = 0;
        while (sent < resp.size()) {
            ssize_t const w = ::send(fd, resp.constData() + sent, static_cast<size_t>(resp.size() - sent), MSG_NOSIGNAL);
            if (w <= 0)
                break;
            sent += w;
        }
    }

    int m_listenFd { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
    mutable std::mutex m_reqMutex;
    QVector<RecordedRequest> m_recorded;
};

bool pumpUntil(auto&& pred, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (pred())
            return true;
        QThread::msleep(10);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return pred();
}

QString evalJsString(RavelWebViewItem* view, QString const& script, int timeoutMs = 5000)
{
    if (!view || !view->hasLivePageView())
        return {};
    bool done = false;
    QString out;
    view->evaluateJavaScript(script, [&](QString const& res) {
        out = res;
        done = true;
    });
    pumpUntil([&]() { return done; }, timeoutMs);
    return out;
}

RavelWebViewItem* waitForTabUrl(TabManager* tabs, int tabId, QString const& needle, int timeoutMs = 15000)
{
    RavelWebViewItem* view = nullptr;
    bool const ok = pumpUntil([&]() {
        view = tabs->webViewForTab(tabId);
        return view && view->hasLivePageView() && !view->isLoading() && view->committedUrl().contains(needle);
    }, timeoutMs);
    return ok ? view : nullptr;
}

QString findWorkspaceByName(TabManager* tabs, QString const& name)
{
    for (auto const& ws : tabs->workspaces()) {
        if (ws.name == name)
            return ws.id;
    }
    return {};
}

bool dbContainsCookieValue(QString const& dbPath, QString const& needle, bool* outOpened = nullptr)
{
    if (outOpened)
        *outOpened = false;
    if (!QFileInfo::exists(dbPath))
        return false;
    QString const connName = QStringLiteral("rav81_inspect_%1").arg(reinterpret_cast<quintptr>(&dbPath));
    bool found = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
        db.setDatabaseName(dbPath);
        if (db.open()) {
            if (outOpened)
                *outOpened = true;
            QSqlQuery q(db);
            if (q.exec(QStringLiteral("SELECT name, value FROM Cookies"))) {
                while (q.next()) {
                    if (q.value(0).toString().contains(needle) || q.value(1).toString().contains(needle)) {
                        found = true;
                        break;
                    }
                }
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connName);
    return found;
}

QProcessEnvironment buildSandboxEnv(QString const& dir)
{
    QDir root(dir);
    for (QString const& sub : { QStringLiteral("home"), QStringLiteral("config/ravel"), QStringLiteral("state"),
             QStringLiteral("data"), QStringLiteral("cache"), QStringLiteral("run") }) {
        root.mkpath(sub);
    }
    QFile::setPermissions(root.filePath(QStringLiteral("run")),
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
    penv.remove(QStringLiteral("RAVEL_NO_SESSION"));
    penv.remove(QStringLiteral("RAVEL_TEST_SANDBOX"));
    penv.insert(QStringLiteral("RAVEL_VERIFY_SESSION_COOKIES_SANDBOX"), dir);
    penv.insert(QStringLiteral("HOME"), root.filePath(QStringLiteral("home")));
    penv.insert(QStringLiteral("XDG_CONFIG_HOME"), root.filePath(QStringLiteral("config")));
    penv.insert(QStringLiteral("XDG_STATE_HOME"), root.filePath(QStringLiteral("state")));
    penv.insert(QStringLiteral("XDG_DATA_HOME"), root.filePath(QStringLiteral("data")));
    penv.insert(QStringLiteral("XDG_CACHE_HOME"), root.filePath(QStringLiteral("cache")));
    penv.insert(QStringLiteral("XDG_RUNTIME_DIR"), root.filePath(QStringLiteral("run")));
    penv.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    return penv;
}

} // namespace

bool sessionCookiesRestartSandboxOk(QString* why)
{
    QString const sandbox = qEnvironmentVariable("RAVEL_VERIFY_SESSION_COOKIES_SANDBOX").trimmed();
    QFileInfo const info(sandbox);
    if (sandbox.isEmpty() || !info.isDir() || !info.isAbsolute()) {
        if (why)
            *why = QStringLiteral("RAVEL_VERIFY_SESSION_COOKIES_SANDBOX is not a directory; this mode only runs as a child of --verify-session-cookies");
        return false;
    }
    QString const root = info.canonicalFilePath() + QLatin1Char('/');
    for (char const* var : { "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "HOME" }) {
        QString const value = QFileInfo(qEnvironmentVariable(var)).canonicalFilePath();
        if (value.isEmpty() || !(value + QLatin1Char('/')).startsWith(root)) {
            if (why)
                *why = QStringLiteral("%1 is not inside RAVEL_VERIFY_SESSION_COOKIES_SANDBOX").arg(QString::fromLatin1(var));
            return false;
        }
    }
    return true;
}

void runVerifySessionCookiesPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase)
{
    auto* rootObj = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* tabs = rootObj ? rootObj->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!tabs || !config) {
        std::cout << "session-cookies-" << phase.toStdString() << ": DONE failures=1 (missing tabManager/config)\n" << std::flush;
        QCoreApplication::exit(1);
        return;
    }

    int failures = 0;
    auto check = [&](QString const& label, bool ok, QString const& detail = {}) {
        std::cout << "session-cookies-" << phase.toStdString() << " [" << label.toStdString() << "] "
                  << (ok ? "PASS" : "FAIL")
                  << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << "\n"
                  << std::flush;
        if (!ok)
            ++failures;
    };

    if (phase == QStringLiteral("save")) {
        QString const personalId = tabs->activeWorkspaceId();
        QString const sbId = tabs->createWorkspace(QStringLiteral("Sandboxed"));
        config->setSpaceLoginsMode(sbId, QStringLiteral("sandboxed"));
        config->flushPendingWrites();
        pumpUntil([]() { return false; }, 80);

        tabs->switchWorkspace(personalId);
        int const sharedTab = tabs->createTabInWorkspace(
            personalId, fixtureBase + QStringLiteral("/set?s=wide_clean&p=persist_clean"), true);
        auto* sharedView = waitForTabUrl(tabs, sharedTab, QStringLiteral("/set"), 15000);
        QString const setDoc = evalJsString(sharedView, QStringLiteral("document.cookie || ''"));
        check(QStringLiteral("shared-set"), sharedView && setDoc.contains(QStringLiteral("wide=wide_clean"))
                && setDoc.contains(QStringLiteral("persist=persist_clean")));

        // Navigate Space 1's tab to /check so restart reloads /check directly (never /set).
        tabs->navigateActive(fixtureBase + QStringLiteral("/check"));
        auto* checkView = waitForTabUrl(tabs, sharedTab, QStringLiteral("/check"), 15000);
        QString const checkHdr = evalJsString(checkView, QStringLiteral("window.__httpCookie || ''"));
        check(QStringLiteral("shared-check-before-quit"), checkView && checkHdr.contains(QStringLiteral("wide=wide_clean"))
                && checkHdr.contains(QStringLiteral("persist=persist_clean")));

        // Second Space (Sandboxed / Private): must NOT see Space 1's cookies; sets its own private cookies.
        tabs->switchWorkspace(sbId);
        int const sbTab = tabs->createTabInWorkspace(sbId, fixtureBase + QStringLiteral("/echo"), true);
        auto* sbView = waitForTabUrl(tabs, sbTab, QStringLiteral("/echo"), 15000);
        QString const sbEchoBefore = evalJsString(sbView, QStringLiteral("(window.__httpCookie || '') + '|' + (document.cookie || '')"));
        check(QStringLiteral("sandboxed-isolated-before-quit"),
            sbView && sbView->privateSession()
                && !sbEchoBefore.contains(QStringLiteral("wide_clean"))
                && !sbEchoBefore.contains(QStringLiteral("persist_clean")));

        tabs->navigateActive(fixtureBase + QStringLiteral("/set-private?s=priv_s&p=priv_p"));
        waitForTabUrl(tabs, sbTab, QStringLiteral("/set-private"), 15000);
        tabs->navigateActive(fixtureBase + QStringLiteral("/echo"));
        auto* sbAfterSet = waitForTabUrl(tabs, sbTab, QStringLiteral("/echo"), 15000);
        QString const sbOwn = evalJsString(sbAfterSet, QStringLiteral("window.__httpCookie || ''"));
        check(QStringLiteral("sandboxed-own-cookies-live"),
            sbAfterSet && sbOwn.contains(QStringLiteral("priv_sess=priv_s"))
                && sbOwn.contains(QStringLiteral("priv_persist=priv_p")));

        // Return to Space 1 so its /check tab is restored and loaded immediately on relaunch.
        tabs->switchWorkspace(personalId);
        tabs->activateTab(sharedTab);
        pumpUntil([]() { return false; }, 100);
        bool const saved = tabs->saveSessionNow();
        check(QStringLiteral("save-session-now"), saved);

        std::cout << "session-cookies-save: DONE failures=" << failures << "\n" << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
        return;
    }

    if (phase == QStringLiteral("load")) {
        int const activeTab = tabs->activeTabId();
        auto* restoredView = waitForTabUrl(tabs, activeTab, QStringLiteral("/check"), 15000);
        QString const hdr = evalJsString(restoredView, QStringLiteral("window.__httpCookie || ''"));
        QString const js = evalJsString(restoredView, QStringLiteral("document.cookie || ''"));
        check(QStringLiteral("restored-shared-session-and-persistent"),
            restoredView && hdr.contains(QStringLiteral("wide=wide_clean"))
                && hdr.contains(QStringLiteral("persist=persist_clean"))
                && js.contains(QStringLiteral("wide=wide_clean"))
                && js.contains(QStringLiteral("persist=persist_clean"))
                && !hdr.contains(QStringLiteral("priv_s"))
                && !hdr.contains(QStringLiteral("priv_p")),
            QStringLiteral("hasWideHdr=%1 hasPersistHdr=%2 hasWideJs=%3 hasPriv=%4")
                .arg(hdr.contains(QStringLiteral("wide=wide_clean")))
                .arg(hdr.contains(QStringLiteral("persist=persist_clean")))
                .arg(js.contains(QStringLiteral("wide=wide_clean")))
                .arg(hdr.contains(QStringLiteral("priv_"))));

        QString const sbId = findWorkspaceByName(tabs, QStringLiteral("Sandboxed"));
        check(QStringLiteral("sandboxed-space-restored"), !sbId.isEmpty() && tabs->isWorkspaceSandboxed(sbId));
        if (!sbId.isEmpty()) {
            tabs->switchWorkspace(sbId);
            int const sbTab = tabs->createTabInWorkspace(sbId, fixtureBase + QStringLiteral("/echo"), true);
            auto* sbView = waitForTabUrl(tabs, sbTab, QStringLiteral("/echo"), 15000);
            QString const sbAll = evalJsString(sbView, QStringLiteral("(window.__httpCookie || '') + '|' + (document.cookie || '')"));
            check(QStringLiteral("sandboxed-clean-and-isolated-after-restart"),
                sbView && sbView->privateSession()
                    && !sbAll.contains(QStringLiteral("wide_clean"))
                    && !sbAll.contains(QStringLiteral("persist_clean"))
                    && !sbAll.contains(QStringLiteral("priv_s"))
                    && !sbAll.contains(QStringLiteral("priv_p")),
                QStringLiteral("private=%1 leakedShared=%2 leakedPriv=%3")
                    .arg(sbView && sbView->privateSession())
                    .arg(sbAll.contains(QStringLiteral("wide_clean")) || sbAll.contains(QStringLiteral("persist_clean")))
                    .arg(sbAll.contains(QStringLiteral("priv_"))));
        }

        std::cout << "session-cookies-load: DONE failures=" << failures << "\n" << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
        return;
    }

    if (phase == QStringLiteral("reset-load")) {
        int const tab = tabs->createTab(fixtureBase + QStringLiteral("/check"), true);
        auto* view = waitForTabUrl(tabs, tab, QStringLiteral("/check"), 15000);
        QString const hdr = evalJsString(view, QStringLiteral("window.__httpCookie || ''"));
        QString const js = evalJsString(view, QStringLiteral("document.cookie || ''"));
        check(QStringLiteral("reset-session-drops-session-keeps-persistent"),
            view && !hdr.contains(QStringLiteral("wide="))
                && !js.contains(QStringLiteral("wide="))
                && hdr.contains(QStringLiteral("persist=persist_clean"))
                && js.contains(QStringLiteral("persist=persist_clean")),
            QStringLiteral("hasWide=%1 hasPersist=%2")
                .arg(hdr.contains(QStringLiteral("wide=")) || js.contains(QStringLiteral("wide=")))
                .arg(hdr.contains(QStringLiteral("persist=persist_clean"))));

        std::cout << "session-cookies-reset-load: DONE failures=" << failures << "\n" << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
        return;
    }

    if (phase == QStringLiteral("crash-save")) {
        QString const personalId = tabs->activeWorkspaceId();
        int const tab = tabs->createTabInWorkspace(
            personalId, fixtureBase + QStringLiteral("/set?s=wide_crash&p=persist_crash"), true);
        auto* setView = waitForTabUrl(tabs, tab, QStringLiteral("/set"), 15000);
        QString const setDoc = evalJsString(setView, QStringLiteral("document.cookie || ''"));
        check(QStringLiteral("crash-set-cookie"), setView && setDoc.contains(QStringLiteral("wide=wide_crash")));

        tabs->navigateActive(fixtureBase + QStringLiteral("/check"));
        auto* checkView = waitForTabUrl(tabs, tab, QStringLiteral("/check"), 15000);
        check(QStringLiteral("crash-navigated-to-check"), checkView != nullptr);

        // Save session (and session cookies) synchronously, then pause so the parent can SIGKILL
        // before clean quit and before Ladybird's 30-second CookieJar flush timer.
        bool const saved = tabs->saveSessionNow();
        check(QStringLiteral("crash-save-session-now"), saved);

        if (failures > 0) {
            std::cout << "session-cookies-crash-save: DONE failures=" << failures << "\n" << std::flush;
            QCoreApplication::exit(1);
            return;
        }
        std::cout << "RAV81-CRASH-READY\n" << std::flush;
        // Wait for parent's SIGKILL (bounded fallback exit if parent disappeared).
        QTimer::singleShot(25000, qApp, []() { QCoreApplication::exit(2); });
        return;
    }

    if (phase == QStringLiteral("crash-load")) {
        int const activeTab = tabs->activeTabId();
        auto* restoredView = waitForTabUrl(tabs, activeTab, QStringLiteral("/check"), 15000);
        QString const hdr = evalJsString(restoredView, QStringLiteral("window.__httpCookie || ''"));
        QString const js = evalJsString(restoredView, QStringLiteral("document.cookie || ''"));
        check(QStringLiteral("crash-restored-session-cookie"),
            restoredView && hdr.contains(QStringLiteral("wide=wide_crash"))
                && js.contains(QStringLiteral("wide=wide_crash")),
            QStringLiteral("hasWideHdr=%1 hasWideJs=%2")
                .arg(hdr.contains(QStringLiteral("wide=wide_crash")))
                .arg(js.contains(QStringLiteral("wide=wide_crash"))));

        std::cout << "session-cookies-crash-load: DONE failures=" << failures << "\n" << std::flush;
        QCoreApplication::exit(failures == 0 ? 0 : 1);
        return;
    }

    std::cout << "session-cookies-unknown: DONE failures=1\n" << std::flush;
    QCoreApplication::exit(2);
}

bool runVerifySessionCookies(VerifyContext& ctx)
{
    QTimer::singleShot(100, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& qmlWarnings = *ctx.qmlWarnings;

        int checks = 0;
        int failures = 0;
        auto report = [&](QString const& name, bool ok, QString const& detail = {}) {
            ++checks;
            std::cout << "ravel-shell: verify-session-cookies [" << name.toStdString() << "] "
                      << (ok ? "PASS" : "FAIL")
                      << (detail.isEmpty() ? "" : (" — " + detail.toStdString())) << '\n'
                      << std::flush;
            if (!ok)
                ++failures;
        };

        SessionCookiesFixtureServer server;
        if (!server.start()) {
            report(QStringLiteral("0.fixture-server"), false, QStringLiteral("failed to bind loopback server"));
            std::cerr << "ravel-shell: verify-session-cookies FAILED (1 check(s) failed)\n";
            QCoreApplication::exit(1);
            return;
        }
        QString const baseUrl = server.baseUrl();

        QByteArray allChildOutput;
        auto runChild = [&](QProcessEnvironment const& penv, QString const& phase, QStringList extraArgs, bool killOnReady = false) -> int {
            QProcess child;
            child.setProcessEnvironment(penv);
            child.setProcessChannelMode(QProcess::MergedChannels);
            QStringList args {
                QStringLiteral("--verify-session-cookies-phase=%1").arg(phase),
                QStringLiteral("--verify-session-cookies-fixture=%1").arg(baseUrl),
            };
            args += extraArgs;
            child.start(QCoreApplication::applicationFilePath(), args);
            if (!child.waitForStarted(10000))
                return -2;

            QByteArray output;
            bool killedOnReady = false;
            pumpUntil([&]() {
                output += child.readAll();
                if (killOnReady && !killedOnReady && output.contains("RAV81-CRASH-READY")) {
                    killedOnReady = true;
                    qint64 const pid = child.processId();
                    if (pid > 0)
                        ::kill(static_cast<pid_t>(pid), SIGKILL);
                    else
                        child.kill();
                }
                return child.state() == QProcess::NotRunning;
            }, 60000);
            if (child.state() != QProcess::NotRunning) {
                child.kill();
                child.waitForFinished(5000);
                std::cerr << "  [" << phase.toStdString() << "] timed out\n";
            }
            output += child.readAll();
            allChildOutput += output;

            if (killOnReady)
                return killedOnReady ? 0 : -4;

            QByteArray const doneMarker = QByteArrayLiteral("session-cookies-") + phase.toUtf8() + QByteArrayLiteral(": DONE failures=");
            int rc = -1;
            if (qsizetype const at = output.lastIndexOf(doneMarker); at >= 0) {
                bool okNum = false;
                int const n = output.mid(at + doneMarker.size()).split('\n').value(0).trimmed().toInt(&okNum);
                if (okNum)
                    rc = n;
            }
            if (rc != 0) {
                QList<QByteArray> const lines = output.split('\n');
                for (qsizetype i = std::max<qsizetype>(0, lines.size() - 40); i < lines.size(); ++i)
                    std::cerr << "  [" << phase.toStdString() << "] | " << lines.at(i).toStdString() << "\n";
            }
            return rc;
        };

        // ---- 1. Clean quit + restore in Shared Space + Space/Private isolation ----
        QTemporaryDir cleanSandbox(QStringLiteral("/tmp/rav81-clean-XXXXXX"));
        if (!cleanSandbox.isValid()) {
            report(QStringLiteral("1.clean-sandbox"), false, QStringLiteral("temp dir failed"));
            std::cerr << "ravel-shell: verify-session-cookies FAILED (1 check(s) failed)\n";
            QCoreApplication::exit(1);
            return;
        }
        QProcessEnvironment const cleanEnv = buildSandboxEnv(cleanSandbox.path());
        int const saveRc = runChild(cleanEnv, QStringLiteral("save"), {});
        report(QStringLiteral("1.clean-save-phase"), saveRc == 0, QStringLiteral("rc=%1").arg(saveRc));

        // Inspect on-disk files beside Ladybird.db: permissions + no private cookies + no persistent duplicates.
        QString const dataDir = QDir(cleanSandbox.path()).filePath(QStringLiteral("data/ravel/profile/data"));
        QString const snapPath = QDir(dataDir).filePath(QStringLiteral("session-cookies.json"));
        QString const dbPath = QDir(dataDir).filePath(QStringLiteral("Ladybird.db"));
        struct stat dirStat {};
        struct stat fileStat {};
        bool const dirPermsOk = ::stat(QFile::encodeName(dataDir).constData(), &dirStat) == 0 && (dirStat.st_mode & 0777) == 0700;
        bool const filePermsOk = ::stat(QFile::encodeName(snapPath).constData(), &fileStat) == 0 && (fileStat.st_mode & 0777) == 0600;
        QByteArray snapBytes;
        if (QFile f(snapPath); f.open(QIODevice::ReadOnly))
            snapBytes = f.readAll();
        bool const snapClean = !snapBytes.isEmpty()
            && snapBytes.contains("wide_clean")
            && !snapBytes.contains("persist_clean")
            && !snapBytes.contains("priv_s")
            && !snapBytes.contains("priv_p");
        bool dbOpened = false;
        bool const dbHasPrivate = dbContainsCookieValue(dbPath, QStringLiteral("priv_"), &dbOpened);
        report(QStringLiteral("2.disk-perms-and-no-private-leak"),
            dirPermsOk && filePermsOk && snapClean && dbOpened && !dbHasPrivate,
            QStringLiteral("dir0700=%1 file0600=%2 snapOk=%3 dbOpen=%4 dbHasPriv=%5")
                .arg(dirPermsOk).arg(filePermsOk).arg(snapClean).arg(dbOpened).arg(dbHasPrivate));

        server.clearRecorded();
        int const loadRc = runChild(cleanEnv, QStringLiteral("load"), {});
        auto const loadCheckReqs = server.recordedForPath(QStringLiteral("/check"));
        bool const firstHttpHadBoth = !loadCheckReqs.isEmpty()
            && loadCheckReqs.first().cookieHeader.contains(QStringLiteral("wide=wide_clean"))
            && loadCheckReqs.first().cookieHeader.contains(QStringLiteral("persist=persist_clean"))
            && !loadCheckReqs.first().cookieHeader.contains(QStringLiteral("priv_"));
        report(QStringLiteral("3.clean-restart-restores-session-and-isolates-sandboxed"),
            loadRc == 0 && firstHttpHadBoth,
            QStringLiteral("loadRc=%1 checkReqs=%2 firstHttpHadBoth=%3")
                .arg(loadRc).arg(loadCheckReqs.size()).arg(firstHttpHadBoth));

        // ---- 2. Chrome rule: --reset-session discards session cookies, keeps persistent ----
        server.clearRecorded();
        int const resetRc = runChild(cleanEnv, QStringLiteral("reset-load"), { QStringLiteral("--reset-session") });
        auto const resetCheckReqs = server.recordedForPath(QStringLiteral("/check"));
        bool const resetHttpOk = !resetCheckReqs.isEmpty()
            && !resetCheckReqs.first().cookieHeader.contains(QStringLiteral("wide="))
            && resetCheckReqs.first().cookieHeader.contains(QStringLiteral("persist=persist_clean"));
        QByteArray snapAfterReset;
        if (QFile f(snapPath); f.open(QIODevice::ReadOnly))
            snapAfterReset = f.readAll();
        report(QStringLiteral("4.reset-session-drops-session-cookies"),
            resetRc == 0 && resetHttpOk && !snapAfterReset.contains("wide_clean"),
            QStringLiteral("resetRc=%1 resetHttpOk=%2 snapCleared=%3")
                .arg(resetRc).arg(resetHttpOk).arg(!snapAfterReset.contains("wide_clean")));

        // ---- 3. Crash-style case: SIGKILL right after session save (before 30s DB flush) ----
        QTemporaryDir crashSandbox(QStringLiteral("/tmp/rav81-crash-XXXXXX"));
        if (!crashSandbox.isValid()) {
            report(QStringLiteral("5.crash-sandbox"), false, QStringLiteral("temp dir failed"));
        } else {
            QProcessEnvironment const crashEnv = buildSandboxEnv(crashSandbox.path());
            int const crashSaveRc = runChild(crashEnv, QStringLiteral("crash-save"), {}, /*killOnReady=*/true);
            QThread::msleep(200);

            QString const crashDataDir = QDir(crashSandbox.path()).filePath(QStringLiteral("data/ravel/profile/data"));
            QString const crashSnapPath = QDir(crashDataDir).filePath(QStringLiteral("session-cookies.json"));
            QString const crashDbPath = QDir(crashDataDir).filePath(QStringLiteral("Ladybird.db"));
            bool const beatDbFlush = !dbContainsCookieValue(crashDbPath, QStringLiteral("wide_crash"));
            struct stat crashFileStat {};
            bool const crashSnapPerms = ::stat(QFile::encodeName(crashSnapPath).constData(), &crashFileStat) == 0
                && (crashFileStat.st_mode & 0777) == 0600;

            server.clearRecorded();
            int const crashLoadRc = crashSaveRc == 0
                ? runChild(crashEnv, QStringLiteral("crash-load"), {})
                : -3;
            auto const crashCheckReqs = server.recordedForPath(QStringLiteral("/check"));
            bool const crashFirstHttpHasWide = !crashCheckReqs.isEmpty()
                && crashCheckReqs.first().cookieHeader.contains(QStringLiteral("wide=wide_crash"));
            report(QStringLiteral("5.crash-sigkill-restores-session-cookie"),
                crashSaveRc == 0 && crashSnapPerms && beatDbFlush && crashLoadRc == 0 && crashFirstHttpHasWide,
                QStringLiteral("killOk=%1 snap0600=%2 beat30sDbFlush=%3 loadRc=%4 firstHttpHasWide=%5")
                    .arg(crashSaveRc == 0).arg(crashSnapPerms).arg(beatDbFlush).arg(crashLoadRc).arg(crashFirstHttpHasWide));
        }

        // ---- 4. Zero cookie values logged & zero QML warnings ----
        bool const noLoggedSecrets = !allChildOutput.contains("wide_clean")
            && !allChildOutput.contains("persist_clean")
            && !allChildOutput.contains("priv_s")
            && !allChildOutput.contains("priv_p")
            && !allChildOutput.contains("wide_crash")
            && !allChildOutput.contains("persist_crash");
        report(QStringLiteral("6.no-cookie-values-logged"), noLoggedSecrets);
        report(QStringLiteral("7.qml-warnings"), qmlWarnings.isEmpty(),
            QStringLiteral("warnings=%1").arg(qmlWarnings.size()));

        server.stop();

        if (failures > 0) {
            std::cerr << "ravel-shell: verify-session-cookies FAILED (" << failures << " check(s) failed)\n";
            QCoreApplication::exit(1);
        } else {
            std::cout << "ravel-shell: verify-session-cookies OK (" << checks << "/" << checks << " checks passed)\n"
                      << std::flush;
            QCoreApplication::exit(0);
        }
    });
    return true;
}

} // namespace Ravel
