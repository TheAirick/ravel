#include "engine/ExternalSchemeVerify.h"

#include "config/ExternalProtocolHandler.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "engine/VerifyHttp.h"
#include "engine/VerifySupport.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>

#include <atomic>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <poll.h>
#include <thread>
#include <unistd.h>

namespace Ravel {

namespace {

using VerifyHttp::htmlResponse;
using VerifyHttp::sendAndClose;
using VerifySupport::EngineHarness;
using VerifySupport::findVisibleItem;

constexpr char const* kDirectUrl = "unityhub://login?code=SECRET_CODE_471&state=a%20b%2Bc#frag=SECRET_FRAG_471";
constexpr char const* kRedirectUrl = "unityhub://login?code=SECRET_302_471&state=x%26y#frag=SECRET_302_FRAG";
constexpr char const* kJsUrl = "unityhub://js?code=SECRET_JS_471#frag=SECRET_JS_FRAG";

// RAII tee on fd 2 so we capture all stderr lines produced during the gate (including
// RavelWebApplication::display_error_dialog) while still forwarding bytes to the real stderr.
class StderrTeeGuard {
public:
    static constexpr qsizetype kMaxCapturedBytes = 4 * 1024 * 1024;

    StderrTeeGuard()
    {
        int pipeFds[2] { -1, -1 };
        if (::pipe(pipeFds) != 0)
            return;
        m_savedStderr = ::dup(STDERR_FILENO);
        if (m_savedStderr < 0) {
            ::close(pipeFds[0]);
            ::close(pipeFds[1]);
            return;
        }
        if (::dup2(pipeFds[1], STDERR_FILENO) < 0) {
            ::close(m_savedStderr);
            m_savedStderr = -1;
            ::close(pipeFds[0]);
            ::close(pipeFds[1]);
            return;
        }
        ::close(pipeFds[1]);
        m_readFd = pipeFds[0];
        m_active = true;
        m_reader = std::thread([this]() {
            char buf[2048];
            for (;;) {
                pollfd pfd {};
                pfd.fd = m_readFd;
                pfd.events = POLLIN;
                int const rc = ::poll(&pfd, 1, 40);
                if (rc < 0)
                    break;
                if (rc == 0) {
                    if (m_stop.load())
                        break;
                    continue;
                }
                if ((pfd.revents & POLLIN) == 0) {
                    if (m_stop.load() || (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0)
                        break;
                    continue;
                }
                ssize_t const n = ::read(m_readFd, buf, sizeof(buf));
                if (n <= 0)
                    break;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_captured.size() + n <= kMaxCapturedBytes) {
                        m_captured.append(buf, static_cast<qsizetype>(n));
                    } else {
                        qsizetype const room = kMaxCapturedBytes - m_captured.size();
                        if (room > 0)
                            m_captured.append(buf, room);
                        m_truncated = true;
                    }
                }
                ssize_t off = 0;
                while (off < n) {
                    ssize_t const w = ::write(m_savedStderr, buf + off, static_cast<size_t>(n - off));
                    if (w <= 0)
                        break;
                    off += w;
                }
            }
        });
    }

    ~StderrTeeGuard()
    {
        stop();
    }

    bool isActive() const { return m_active; }

    bool wasTruncated()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_truncated;
    }

    QString finishAndCapture()
    {
        stop();
        std::lock_guard<std::mutex> lock(m_mutex);
        return QString::fromUtf8(m_captured);
    }

private:
    void stop()
    {
        if (m_savedStderr >= 0) {
            ::fflush(stderr);
            ::dup2(m_savedStderr, STDERR_FILENO);
            m_stop.store(true);
            if (m_reader.joinable())
                m_reader.join();
            ::close(m_savedStderr);
            m_savedStderr = -1;
        } else if (m_reader.joinable()) {
            m_stop.store(true);
            m_reader.join();
        }
        if (m_readFd >= 0) {
            ::close(m_readFd);
            m_readFd = -1;
        }
    }

    int m_savedStderr { -1 };
    int m_readFd { -1 };
    bool m_active { false };
    bool m_truncated { false };
    std::atomic<bool> m_stop { false };
    std::mutex m_mutex;
    QByteArray m_captured;
    std::thread m_reader;
};

bool writeFile(QString const& path, QString const& content, bool executable = false)
{
    QFileInfo const fi(path);
    if (!QDir().mkpath(fi.path()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    QByteArray const bytes = content.toUtf8();
    if (f.write(bytes) != bytes.size())
        return false;
    f.close();
    if (executable) {
        return QFile::setPermissions(path,
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                | QFileDevice::ReadOther | QFileDevice::ExeOther);
    }
    return true;
}

bool readFileStrict(QString const& path, QByteArray& outBytes)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    outBytes = f.readAll();
    return true;
}

bool readAndParsePrefsFile(QString const& path, QString& outRawText, QJsonObject& outRoot)
{
    QByteArray bytes;
    if (!readFileStrict(path, bytes))
        return false;
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    outRawText = QString::fromUtf8(bytes);
    outRoot = doc.object();
    return true;
}

void clearLaunchOutput(QString const& outPath)
{
    QFile::remove(outPath);
    QFile::remove(outPath + QStringLiteral(".done"));
}

bool waitForLaunchOutput(QString const& outPath, int& outArgc, QString& outArg1, int timeoutMs = 6000)
{
    QString const donePath = outPath + QStringLiteral(".done");
    if (!EngineHarness::pumpUntil([&]() { return QFileInfo::exists(donePath); }, timeoutMs))
        return false;
    QByteArray bytes;
    if (!readFileStrict(outPath, bytes))
        return false;
    QStringList const lines = QString::fromUtf8(bytes).split(QLatin1Char('\n'));
    if (lines.size() < 2)
        return false;
    bool ok = false;
    outArgc = lines.at(0).trimmed().toInt(&ok);
    outArg1 = lines.at(1);
    return ok;
}

bool clickElementById(QQuickWindow* window, RavelWebViewItem* view, QString const& id)
{
    if (!window || !view)
        return false;
    window->requestActivate();
    view->forceActiveFocus();
    EngineHarness::pumpMs(60);

    QString const coords = EngineHarness::evalJs(view,
        QStringLiteral("(function(){var el=document.getElementById('%1');if(!el)return '';"
                       "var r=el.getBoundingClientRect();return (r.left+r.width/2)+','+(r.top+r.height/2);})()")
            .arg(id),
        3000);
    QStringList const parts = coords.split(QLatin1Char(','));
    if (parts.size() != 2)
        return false;
    bool okX = false;
    bool okY = false;
    double const cx = parts.at(0).toDouble(&okX);
    double const cy = parts.at(1).toDouble(&okY);
    if (!okX || !okY || cx <= 0.0 || cy <= 0.0)
        return false;

    QPointF const scenePos = view->mapToScene(QPointF(cx, cy));
    QMouseEvent moveEv(QEvent::MouseMove, scenePos, scenePos, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QMouseEvent pressEv(QEvent::MouseButtonPress, scenePos, scenePos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent releaseEv(QEvent::MouseButtonRelease, scenePos, scenePos, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &moveEv);
    QCoreApplication::sendEvent(window, &pressEv);
    QCoreApplication::sendEvent(window, &releaseEv);
    return true;
}

void sendEscape(QQuickWindow* window)
{
    if (!window)
        return;
    window->requestActivate();
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &press);
    QCoreApplication::sendEvent(window, &release);
}

QByteArray signinPageHtml()
{
    return QByteArrayLiteral(
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Sign In Callback</title>"
        "<style>"
        "html,body{margin:0;padding:8px;background:#0f172a;color:#f8fafc;font:14px/1.2 sans-serif;}"
        "a,button{display:block;width:260px;height:28px;line-height:28px;margin:3px 0;padding:0 8px;"
        "background:#1e293b;color:#f8fafc;border:1px solid #475569;text-align:left;text-decoration:none;cursor:pointer;}"
        "</style></head><body>"
        "<a id=\"link-direct\" href=\"unityhub://login?code=SECRET_CODE_471&amp;state=a%20b%2Bc#frag=SECRET_FRAG_471\">Open Unity Hub</a>"
        "<a id=\"link-302\" href=\"/oauth-302\">OAuth 302</a>"
        "<button id=\"btn-js\" type=\"button\">JS Redirect</button>"
        "<a id=\"link-blank-302\" target=\"_blank\" href=\"/oauth-302\">Blank OAuth 302</a>"
        "<a id=\"link-mail\" href=\"mailto:fixture@example.test?subject=Private\">Mail</a>"
        "<a id=\"link-shellbad\" href=\"shellbad://x?code=SECRET_SHELL_471\">Shell Bad</a>"
        "<a id=\"link-missingbad\" href=\"missingbad://x?code=SECRET_MISSING_471\">Missing Bad</a>"
        "<a id=\"link-loopbad\" href=\"loopbad://x?code=SECRET_LOOP_471\">Loop Bad</a>"
        "<a id=\"link-unreg\" href=\"unregapp://x?code=SECRET_UNREG_471#frag=SECRET_UNREG_FRAG\">Unregistered</a>"
        "<a id=\"link-failapp\" href=\"failapp://cb?access_token=SECRET_FAIL_DIAG_471\">Fail Launch</a>"
        "<a id=\"link-devtools\" href=\"devtools://devtools/bundled/inspector.html\">DevTools</a>"
        "<a id=\"link-filesystem\" href=\"filesystem:https://example.com/temporary/a.txt\">Filesystem</a>"
        "<script>"
        "window.__probe='ext-signin';"
        "window.__clickedSchemes={};"
        "['link-shellbad','link-missingbad','link-loopbad','link-unreg','link-devtools','link-filesystem'].forEach(function(id){"
        "  var el=document.getElementById(id);"
        "  if(el) el.addEventListener('click',function(){ window.__clickedSchemes[id]=(window.__clickedSchemes[id]||0)+1; });"
        "});"
        "document.getElementById('btn-js').addEventListener('click',function(){"
        "  window.location.href='unityhub://js?code=SECRET_JS_471#frag=SECRET_JS_FRAG';"
        "});"
        "</script></body></html>");
}

QByteArray plainPageHtml()
{
    return QByteArrayLiteral(
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Plain</title></head>"
        "<body><h1>Plain Page</h1><script>window.__probe='ext-plain';</script></body></html>");
}

} // namespace

ExternalSchemeFixtureServer::~ExternalSchemeFixtureServer()
{
    stop();
}

bool ExternalSchemeFixtureServer::start(uint32_t ipv4HostOrder)
{
    stop();
    if (!VerifyHttp::listenOn(ipv4HostOrder, 64, m_listenFd, m_port))
        return false;
    m_address = ipv4HostOrder;
    m_stop.store(false);
    m_thread = std::thread([this]() { runLoop(); });
    return true;
}

void ExternalSchemeFixtureServer::stop()
{
    m_stop.store(true);
    if (m_thread.joinable())
        m_thread.join();
    VerifyHttp::closeListener(m_listenFd, m_port);
}

QString ExternalSchemeFixtureServer::baseUrl() const
{
    return VerifyHttp::baseUrl(m_address, m_port);
}

void ExternalSchemeFixtureServer::runLoop()
{
    VerifyHttp::serve(m_listenFd, m_stop, [this](int fd) { handleClient(fd); });
}

void ExternalSchemeFixtureServer::handleClient(int fd)
{
    QByteArray const target = VerifyHttp::readTarget(fd);
    if (target.startsWith("/oauth-302")) {
        QByteArray const resp = QByteArrayLiteral(
            "HTTP/1.1 302 Found\r\n"
            "Location: unityhub://login?code=SECRET_302_471&state=x%26y#frag=SECRET_302_FRAG\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n"
            "Content-Length: 0\r\n\r\n");
        sendAndClose(fd, resp);
        return;
    }
    if (target.startsWith("/plain")) {
        sendAndClose(fd, htmlResponse(plainPageHtml()));
        return;
    }
    sendAndClose(fd, htmlResponse(signinPageHtml()));
}

void runExternalSchemeVerify(
    QQmlApplicationEngine& engine,
    ExternalSchemeFixtureServer const& server,
    QList<QQmlError> const& qmlWarnings)
{
    StderrTeeGuard stderrTee;
    EngineHarness h(QStringLiteral("external-scheme"));
    int totalChecks = 0;
    auto recordStep = [&](QString const& name, bool ok, QString const& detail = QString()) {
        ++totalChecks;
        h.step(name, ok, detail);
    };

    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, []() {
        std::cerr << "ravel-shell: verify-external-scheme WATCHDOG TIMEOUT (90s)\n" << std::flush;
        QCoreApplication::exit(1);
    });
    watchdog.start(90000);

    QObject* rootObj = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(rootObj);
    auto* tabs = rootObj ? rootObj->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* config = RavelConfig::instance();
    auto* handler = ExternalProtocolHandler::instance();
    auto* sitePrefs = qobject_cast<SitePrefsStore*>(handler ? handler->sitePrefsStore() : nullptr);
    if (!window || !tabs || !config || !handler || !sitePrefs) {
        std::cerr << "ravel-shell: verify-external-scheme missing window, tabManager, config, handler, or sitePrefsStore\n";
        QCoreApplication::exit(1);
        return;
    }

    QTemporaryDir fixtureTmp;
    if (!fixtureTmp.isValid()) {
        std::cerr << "ravel-shell: verify-external-scheme failed to create temp dir\n";
        QCoreApplication::exit(1);
        return;
    }

    // Give SitePrefsStore a real temp file with persistence enabled so disk privacy AND
    // normal-Space persistence are actually proven on disk (never passing on a no-op save).
    QString const tempPrefsPath = fixtureTmp.filePath(QStringLiteral("verify-site-prefs.json"));
    sitePrefs->setPrefsPathForTesting(tempPrefsPath);
    sitePrefs->setPersistenceEnabled(true);

    QString const cfgDir = fixtureTmp.filePath(QStringLiteral("config"));
    QString const dataDir = fixtureTmp.filePath(QStringLiteral("share"));
    QString const appsDir = dataDir + QStringLiteral("/applications");
    QString const binDir = fixtureTmp.filePath(QStringLiteral("bin"));
    QString const unityOut = fixtureTmp.filePath(QStringLiteral("unity-received.txt"));
    QString const altOut = fixtureTmp.filePath(QStringLiteral("alt-received.txt"));
    QString const unityBin = binDir + QStringLiteral("/fake-unity-app");
    QString const altBin = binDir + QStringLiteral("/fake-alt-app");
    QString const failBin = binDir + QStringLiteral("/fake-fail-app");
    QString const mimeAppsPath = cfgDir + QStringLiteral("/mimeapps.list");

    // Pure POSIX shell builtins so recipient scripts work identically across NixOS/Debian/sandbox PATHs.
    bool fixturesOk = writeFile(unityBin,
        QStringLiteral("#!/bin/sh\nprintf '%s\\n%s\\n' \"$#\" \"$1\" > '%1'\nprintf 'ok\\n' > '%1.done'\n").arg(unityOut),
        true);
    fixturesOk = fixturesOk && writeFile(altBin,
        QStringLiteral("#!/bin/sh\nprintf '%s\\n%s\\n' \"$#\" \"$1\" > '%1'\nprintf 'ok\\n' > '%1.done'\n").arg(altOut),
        true);
    fixturesOk = fixturesOk && writeFile(failBin, QStringLiteral("#!/bin/sh\nexit 0\n"), true);
    fixturesOk = fixturesOk && writeFile(appsDir + QStringLiteral("/unityhub.desktop"),
        QStringLiteral("[Desktop Entry]\nType=Application\nName=Unity Hub\nExec=%1 %U\nMimeType=x-scheme-handler/unityhub;\n").arg(unityBin));
    fixturesOk = fixturesOk && writeFile(appsDir + QStringLiteral("/unityhub-alt.desktop"),
        QStringLiteral("[Desktop Entry]\nType=Application\nName=Alt Unity App\nExec=%1 %U\nMimeType=x-scheme-handler/unityhub;\n").arg(altBin));
    fixturesOk = fixturesOk && writeFile(appsDir + QStringLiteral("/fail-app.desktop"),
        QStringLiteral("[Desktop Entry]\nType=Application\nName=Fail App\nExec=%1 %U\nMimeType=x-scheme-handler/failapp;\n").arg(failBin));
    fixturesOk = fixturesOk && writeFile(appsDir + QStringLiteral("/shell-bad.desktop"),
        QStringLiteral("[Desktop Entry]\nType=Application\nName=Bad Shell\nExec=/bin/sh -c \"true\" %u\n"));
    fixturesOk = fixturesOk && writeFile(appsDir + QStringLiteral("/missing-bad.desktop"),
        QStringLiteral("[Desktop Entry]\nType=Application\nName=Missing App\nExec=/nonexistent/missing-471 %u\n"));
    fixturesOk = fixturesOk && writeFile(appsDir + QStringLiteral("/ravel-loop.desktop"),
        QStringLiteral("[Desktop Entry]\nType=Application\nName=Ravel Loop\nExec=%1 %U\n").arg(QCoreApplication::applicationFilePath()));

    auto writeMimeApps = [&](QString const& unityDesktopId) {
        return writeFile(mimeAppsPath,
            QStringLiteral("[Default Applications]\n"
                           "x-scheme-handler/mailto=unityhub.desktop;\n"
                           "x-scheme-handler/unityhub=%1;\n"
                           "x-scheme-handler/failapp=fail-app.desktop;\n"
                           "x-scheme-handler/shellbad=shell-bad.desktop;\n"
                           "x-scheme-handler/missingbad=missing-bad.desktop;\n"
                           "x-scheme-handler/loopbad=ravel-loop.desktop;\n")
                .arg(unityDesktopId));
    };
    fixturesOk = fixturesOk && writeMimeApps(QStringLiteral("unityhub.desktop"));

    ExternalProtocolHandler::LookupEnv env;
    env.configDirs = { cfgDir };
    env.dataDirs = { dataDir };
    env.pathDirs = { binDir, QStringLiteral("/usr/bin"), QStringLiteral("/bin") };
    env.locale = QStringLiteral("en_US");
    env.selfDesktopId = QStringLiteral("com.ravelbrowser.ravel.desktop");
    env.selfExecutable = QCoreApplication::applicationFilePath();
    handler->setLookupEnvOverrideForTesting(env);

    QString const expectedUnityHandlerId = ExternalProtocolHandler::makeHandlerId(
        QStringLiteral("unityhub.desktop"), QFileInfo(unityBin).canonicalFilePath());

    QString const base = server.baseUrl();
    QString const signinUrl = base + QStringLiteral("/signin");
    QString const plainUrl = base + QStringLiteral("/plain");
    QString const expectedOrigin = ExternalProtocolHandler::normalizeOriginKey(base);
    QString const expectedBucket = ExternalProtocolHandler::siteBucketForOrigin(expectedOrigin);

    auto waitForProbe = [&](RavelWebViewItem* view, QString const& probe, int timeoutMs = 15000) -> bool {
        return EngineHarness::pumpUntil([&]() {
            return view && view->hasLivePageView() && !view->isLoading()
                && EngineHarness::evalJs(view, QStringLiteral("window.__probe || ''"), 800) == probe;
        }, timeoutMs);
    };

    auto openTabAndWait = [&](QString const& workspaceId, QString const& url, QString const& probe) -> int {
        int const tid = workspaceId.isEmpty()
            ? tabs->createTab(url, /*activate=*/true, -1, /*skipStartPage=*/true)
            : tabs->createTabInWorkspace(workspaceId, url, /*activate=*/true);
        if (tid < 0)
            return -1;
        bool const loaded = EngineHarness::pumpUntil([&]() {
            auto* v = tabs->webViewForTab(tid);
            return v && v->hasLivePageView() && !v->isLoading()
                && EngineHarness::evalJs(v, QStringLiteral("window.__probe || ''"), 800) == probe;
        }, 15000);
        return loaded ? tid : -1;
    };

    auto mainBar = [&]() { return findVisibleItem(window->contentItem(), QStringLiteral("externalAppPromptBar")); };
    auto mainSite = [&]() { return findVisibleItem(window->contentItem(), QStringLiteral("externalAppPromptSite")); };
    auto mainMsg = [&]() { return findVisibleItem(window->contentItem(), QStringLiteral("externalAppPromptMessage")); };

    recordStep(QStringLiteral("0.fixtures-and-stderr-tee-ready"),
        fixturesOk && stderrTee.isActive() && !expectedOrigin.isEmpty() && !expectedUnityHandlerId.isEmpty(),
        QStringLiteral("origin=%1 tee=%2").arg(expectedOrigin).arg(stderrTee.isActive()));
    if (!fixturesOk || !stderrTee.isActive()) {
        handler->setLookupEnvOverrideForTesting(std::nullopt);
        QCoreApplication::exit(1);
        return;
    }

    // 1. Direct <a href="unityhub://..."> click -> prompt copy + OAuth privacy -> Open -> exact single argv!
    int const mainTab = openTabAndWait(QString(), signinUrl, QStringLiteral("ext-signin"));
    auto* mainView = mainTab >= 0 ? tabs->webViewForTab(mainTab) : nullptr;
    recordStep(QStringLiteral("1a.signin-tab-loaded"), mainTab >= 0 && mainView != nullptr);
    if (!mainView) {
        handler->setLookupEnvOverrideForTesting(std::nullopt);
        QCoreApplication::exit(1);
        return;
    }

    clearLaunchOutput(unityOut);
    clearLaunchOutput(altOut);
    auto mailPrompt = [&] {
        return clickElementById(window, mainView, QStringLiteral("link-mail"))
            && EngineHarness::pumpUntil([&] { return mainBar() && mainSite(); }, 5000)
            && mainSite()->property("text").toString() == expectedOrigin;
    };
    handler->resetLaunchAttemptCountForTesting();
    bool const firstMail = mailPrompt();
    sendEscape(window);
    bool const mailCancelled = EngineHarness::pumpUntil([&] { return !mainBar() && !mainView->externalAppPromptPending(); }, 4000)
        && !QFileInfo::exists(unityOut) && handler->launchAttemptCountForTesting() == 0;
    bool const secondMail = mailPrompt() && mainBar() && mainBar()->property("activationDwellMs").toInt() == 500;
    if (auto* bar = mainBar())
        QMetaObject::invokeMethod(bar, "allowClicked");
    int mailArgc = 0;
    QString mailArg;
    bool const mailLaunched = waitForLaunchOutput(unityOut, mailArgc, mailArg);
    bool const mailOk = firstMail && mailCancelled && secondMail && mailLaunched && mailArgc == 1
        && mailArg == QStringLiteral("mailto:fixture@example.test?subject=Private")
        && handler->launchAttemptCountForTesting() == 1;
    recordStep(QStringLiteral("mailto.cancel-and-approve"), mailOk);
    if (mailOk)
        std::cout << "RAV-514-mailto-passed\n";
    clearLaunchOutput(unityOut);
    bool const clickedDirect = clickElementById(window, mainView, QStringLiteral("link-direct"));
    bool const directPromptShown = clickedDirect && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    QString const directSiteText = mainSite() ? mainSite()->property("text").toString() : QString();
    QString const directMsgText = mainMsg() ? mainMsg()->property("text").toString() : QString();
    QString const directAllowText = mainBar() ? mainBar()->property("allowText").toString() : QString();
    QString const directRememberText = mainBar() ? mainBar()->property("rememberText").toString() : QString();
    bool const directCopyOk = directPromptShown
        && directSiteText == expectedOrigin
        && directMsgText == QStringLiteral("wants to open Unity Hub (unityhub://)")
        && directAllowText == QStringLiteral("Open Unity Hub")
        && directRememberText == QStringLiteral("Always allow %1 to open Unity Hub (unityhub://)").arg(expectedOrigin)
        && !directSiteText.contains(QStringLiteral("SECRET_"))
        && !directMsgText.contains(QStringLiteral("SECRET_"))
        && !directAllowText.contains(QStringLiteral("SECRET_"))
        && !directRememberText.contains(QStringLiteral("SECRET_"));
    recordStep(QStringLiteral("1b.direct-link-prompt-and-privacy"), directCopyOk,
        QStringLiteral("site='%1' msg='%2'").arg(directSiteText, directMsgText));

    int recvArgc = 0;
    QString recvArg1;
    bool directLaunched = false;
    if (auto* bar = mainBar()) {
        QMetaObject::invokeMethod(bar, "allowClicked");
        directLaunched = waitForLaunchOutput(unityOut, recvArgc, recvArg1);
    }
    recordStep(QStringLiteral("1c.direct-link-exact-argv"),
        directLaunched && recvArgc == 1 && recvArg1 == QString::fromLatin1(kDirectUrl),
        QStringLiteral("argc=%1 match=%2").arg(recvArgc).arg(recvArg1 == QString::fromLatin1(kDirectUrl)));

    // 2. HTTP 302 server redirect (/oauth-302 -> 302 Location: unityhub://...) -> exact single argv!
    clearLaunchOutput(unityOut);
    bool const clicked302 = clickElementById(window, mainView, QStringLiteral("link-302"));
    bool const redirPromptShown = clicked302 && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    int redirArgc = 0;
    QString redirArg1;
    bool redirLaunched = false;
    if (auto* bar = mainBar()) {
        QMetaObject::invokeMethod(bar, "allowClicked");
        redirLaunched = waitForLaunchOutput(unityOut, redirArgc, redirArg1);
    }
    recordStep(QStringLiteral("2.http-302-redirect-exact-argv"),
        redirPromptShown && redirLaunched && redirArgc == 1 && redirArg1 == QString::fromLatin1(kRedirectUrl),
        QStringLiteral("prompt=%1 launched=%2 argc=%3 match=%4")
            .arg(redirPromptShown)
            .arg(redirLaunched)
            .arg(redirArgc)
            .arg(redirArg1 == QString::fromLatin1(kRedirectUrl)));

    // 3. JavaScript redirect (window.location.href = 'unityhub://...') + Escape cancels with zero launch!
    clearLaunchOutput(unityOut);
    bool const clickedJs = clickElementById(window, mainView, QStringLiteral("btn-js"));
    bool const jsPromptShown = clickedJs && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    sendEscape(window);
    bool const jsDismissed = EngineHarness::pumpUntil([&]() { return mainBar() == nullptr && !mainView->externalAppPromptPending(); }, 4000);
    EngineHarness::pumpMs(350);
    bool const jsNotLaunched = !QFileInfo::exists(unityOut + QStringLiteral(".done"));
    recordStep(QStringLiteral("3.js-redirect-escape-cancels"),
        jsPromptShown && jsDismissed && jsNotLaunched,
        QStringLiteral("prompt=%1 dismissed=%2 noLaunch=%3").arg(jsPromptShown).arg(jsDismissed).arg(jsNotLaunched));
    Q_UNUSED(kJsUrl);

    // 4. Navigation away and tab close cancel pending prompt with zero stale launch!
    clearLaunchOutput(unityOut);
    bool const navPromptShown = clickElementById(window, mainView, QStringLiteral("link-direct"))
        && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    mainView->loadUrl(plainUrl);
    bool const navCancelled = waitForProbe(mainView, QStringLiteral("ext-plain"))
        && EngineHarness::pumpUntil([&]() { return mainBar() == nullptr && !mainView->externalAppPromptPending(); }, 4000);
    EngineHarness::pumpMs(300);
    bool const navNoLaunch = !QFileInfo::exists(unityOut + QStringLiteral(".done"));
    recordStep(QStringLiteral("4a.navigation-cancels-pending-prompt"),
        navPromptShown && navCancelled && navNoLaunch);

    int const closeTab = openTabAndWait(QString(), signinUrl, QStringLiteral("ext-signin"));
    QPointer<RavelWebViewItem> closeView = closeTab >= 0 ? tabs->webViewForTab(closeTab) : nullptr;
    clearLaunchOutput(unityOut);
    bool const closePromptShown = closeView && clickElementById(window, closeView, QStringLiteral("link-direct"))
        && EngineHarness::pumpUntil([&]() { return closeView && closeView->externalAppPromptPending(); }, 8000);
    bool const tabClosed = closeTab >= 0 && tabs->closeTab(closeTab) && tabs->webViewForTab(closeTab) == nullptr;
    EngineHarness::pumpMs(350);
    bool const closeNoLaunch = !QFileInfo::exists(unityOut + QStringLiteral(".done"));
    recordStep(QStringLiteral("4b.tab-close-cancels-pending-prompt"),
        closePromptShown && tabClosed && closeNoLaunch,
        QStringLiteral("prompt=%1 closed=%2 noLaunch=%3").arg(closePromptShown).arg(tabClosed).arg(closeNoLaunch));

    // Reload mainTab to /signin for Split View, target=_blank, and TOCTOU checks.
    mainView->loadUrl(signinUrl);
    bool const reloadedMain = waitForProbe(mainView, QStringLiteral("ext-signin"));

    // 5. Split View: prompt appears ONLY over the requesting pane, never the sibling pane!
    int const splitSiblingTab = openTabAndWait(QString(), plainUrl, QStringLiteral("ext-plain"));
    QPointer<RavelWebViewItem> splitSiblingView = splitSiblingTab >= 0 ? tabs->webViewForTab(splitSiblingTab) : nullptr;
    QString const splitGroup = (reloadedMain && splitSiblingTab >= 0)
        ? tabs->splitTabs(mainTab, splitSiblingTab, /*insertBefore=*/false, /*activate=*/true)
        : QString();
    EngineHarness::pumpMs(150);
    bool const splitClicked = !splitGroup.isEmpty() && clickElementById(window, mainView, QStringLiteral("link-direct"));
    bool const splitPromptScoped = splitClicked
        && EngineHarness::pumpUntil([&]() { return mainView->externalAppPromptPending() && mainBar() != nullptr; }, 8000)
        && splitSiblingView && !splitSiblingView->externalAppPromptPending();
    if (auto* bar = mainBar())
        QMetaObject::invokeMethod(bar, "denyClicked");
    EngineHarness::pumpUntil([&]() { return !mainView->externalAppPromptPending(); }, 3000);
    if (splitSiblingTab >= 0) {
        tabs->unsplitTab(splitSiblingTab);
        tabs->closeTab(splitSiblingTab);
    }
    tabs->activateTab(mainTab);
    EngineHarness::pumpMs(120);
    recordStep(QStringLiteral("5.split-view-prompt-scoped-to-requesting-pane"), splitPromptScoped);

    // 6. target="_blank" /oauth-302 (staging view -> promoted child tab) owns and delivers prompt cleanly!
    clearLaunchOutput(unityOut);
    int const tabCountBeforeBlank = tabs->rowCount();
    bool const blankClicked = clickElementById(window, mainView, QStringLiteral("link-blank-302"));
    bool const blankPromptShown = blankClicked && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    int const tabCountAfterBlank = tabs->rowCount();
    int const blankCreatedTab = tabs->activeTabId();
    QPointer<RavelWebViewItem> blankView = blankCreatedTab >= 0 ? tabs->webViewForTab(blankCreatedTab) : nullptr;
    bool const childOwnsPrompt = blankPromptShown
        && tabCountAfterBlank == tabCountBeforeBlank + 1
        && blankCreatedTab >= 0
        && blankCreatedTab != mainTab
        && blankView != nullptr
        && blankView->externalAppPromptPending()
        && !mainView->externalAppPromptPending();
    if (auto* bar = mainBar())
        QMetaObject::invokeMethod(bar, "denyClicked");
    EngineHarness::pumpUntil([&]() { return mainBar() == nullptr; }, 3000);
    if (tabCountAfterBlank > tabCountBeforeBlank && blankCreatedTab != mainTab && blankCreatedTab >= 0)
        tabs->closeTab(blankCreatedTab);
    tabs->activateTab(mainTab);
    EngineHarness::pumpMs(120);
    recordStep(QStringLiteral("6.target-blank-302-delivers-prompt"),
        childOwnsPrompt && !QFileInfo::exists(unityOut + QStringLiteral(".done")),
        QStringLiteral("clicked=%1 tabs=%2->%3 childId=%4 childOwned=%5")
            .arg(blankClicked)
            .arg(tabCountBeforeBlank)
            .arg(tabCountAfterBlank)
            .arg(blankCreatedTab)
            .arg(childOwnsPrompt));

    // 7. Mini Ravel (PeekWindow): frosted prompt inside Mini Ravel + exact launch!
    clearLaunchOutput(unityOut);
    QMetaObject::invokeMethod(rootObj, "openPeekWindow",
        Q_ARG(QVariant, QVariant(signinUrl)),
        Q_ARG(QVariant, QVariant(false)));
    auto* peekWin = rootObj->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
    QPointer<RavelWebViewItem> peekView;
    bool const peekLoaded = peekWin && EngineHarness::pumpUntil([&]() {
        if (!peekWin->isVisible())
            return false;
        peekView = qobject_cast<RavelWebViewItem*>(peekWin->property("activeWebView").value<QObject*>());
        return peekView && peekView->hasLivePageView() && !peekView->isLoading()
            && EngineHarness::evalJs(peekView, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("ext-signin");
    }, 15000);
    auto peekBar = [&]() {
        return peekWin ? findVisibleItem(peekWin->contentItem(), QStringLiteral("peekExternalAppPromptBar")) : nullptr;
    };
    bool const peekClicked = peekLoaded && clickElementById(peekWin, peekView, QStringLiteral("link-direct"));
    bool const peekPromptShown = peekClicked && EngineHarness::pumpUntil([&]() { return peekBar() != nullptr; }, 8000);
    int peekArgc = 0;
    QString peekArg1;
    bool peekLaunched = false;
    if (auto* bar = peekBar()) {
        QMetaObject::invokeMethod(bar, "allowClicked");
        peekLaunched = waitForLaunchOutput(unityOut, peekArgc, peekArg1);
    }
    QMetaObject::invokeMethod(rootObj, "dismissPeekWindow");
    EngineHarness::pumpUntil([&]() { return !peekWin || !peekWin->isVisible(); }, 5000);
    recordStep(QStringLiteral("7.mini-ravel-prompt-and-exact-launch"),
        peekLoaded && peekPromptShown && peekLaunched && peekArgc == 1 && peekArg1 == QString::fromLatin1(kDirectUrl));

    // 8. Private Space A vs Private Space B isolation + real verified disk check + Space deletion cleanup!
    QString const defaultSpaceId = tabs->activeWorkspaceId();
    QString const privA = tabs->createWorkspace(QStringLiteral("ExtPrivA"));
    QString const privB = tabs->createWorkspace(QStringLiteral("ExtPrivB"));
    config->setSpaceLoginsMode(privA, QStringLiteral("sandboxed"));
    config->setSpaceLoginsMode(privB, QStringLiteral("sandboxed"));
    EngineHarness::pumpMs(150);

    tabs->switchWorkspace(privA);
    int const privATab = openTabAndWait(privA, signinUrl, QStringLiteral("ext-signin"));
    QPointer<RavelWebViewItem> privAView = privATab >= 0 ? tabs->webViewForTab(privATab) : nullptr;
    clearLaunchOutput(unityOut);
    bool const privAPrompt = privAView && privAView->privateSession() && privAView->workspaceId() == privA
        && clickElementById(window, privAView, QStringLiteral("link-direct"))
        && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    bool privAAlwaysLaunched = false;
    if (auto* bar = mainBar()) {
        bar->setProperty("rememberChecked", true);
        QMetaObject::invokeMethod(bar, "allowClicked");
        int argc = 0;
        QString arg1;
        privAAlwaysLaunched = waitForLaunchOutput(unityOut, argc, arg1) && argc == 1 && arg1 == QString::fromLatin1(kDirectUrl);
    }
    // Same Private Space A auto-launches on second click with ZERO prompt!
    clearLaunchOutput(unityOut);
    bool const privAAutoLaunched = privAAlwaysLaunched
        && clickElementById(window, privAView, QStringLiteral("link-direct"))
        && [&]() {
               int argc = 0;
               QString arg1;
               return waitForLaunchOutput(unityOut, argc, arg1) && argc == 1 && arg1 == QString::fromLatin1(kDirectUrl);
           }()
        && mainBar() == nullptr;

    // Require real disk save + readable JSON proving Private Space A wrote ZERO external-app grants!
    bool const privSaveOk = sitePrefs->saveNow();
    QString privDiskJson;
    QJsonObject privDiskObj;
    bool const privDiskReadable = privSaveOk && readAndParsePrefsFile(tempPrefsPath, privDiskJson, privDiskObj);
    bool const privNotOnDisk = privDiskReadable
        && !privDiskJson.contains(QStringLiteral("permission.externalApp."))
        && !privDiskJson.contains(QStringLiteral("SECRET_"));

    // Private Space B MUST still prompt (zero cross-Private-Space leak)!
    tabs->switchWorkspace(privB);
    int const privBTab = openTabAndWait(privB, signinUrl, QStringLiteral("ext-signin"));
    QPointer<RavelWebViewItem> privBView = privBTab >= 0 ? tabs->webViewForTab(privBTab) : nullptr;
    clearLaunchOutput(unityOut);
    bool const privBStillPrompts = privBView && privBView->privateSession() && privBView->workspaceId() == privB
        && clickElementById(window, privBView, QStringLiteral("link-direct"))
        && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000)
        && !QFileInfo::exists(unityOut + QStringLiteral(".done"));
    if (auto* bar = mainBar())
        QMetaObject::invokeMethod(bar, "denyClicked");
    EngineHarness::pumpUntil([&]() { return mainBar() == nullptr; }, 3000);

    // Switch back to Normal Space and delete Private Spaces -> Space A's grant is cleared!
    tabs->switchWorkspace(defaultSpaceId);
    tabs->deleteWorkspace(privA);
    tabs->deleteWorkspace(privB);
    EngineHarness::pumpMs(120);
    bool const privAClearedOnDelete = !handler->isAlwaysAllowed(
        expectedOrigin, QStringLiteral("unityhub"), expectedUnityHandlerId, /*isPrivate=*/true, privA);
    recordStep(QStringLiteral("8.private-space-isolation-and-disk-privacy"),
        privAPrompt && privAAlwaysLaunched && privAAutoLaunched && privNotOnDisk && privBStillPrompts && privAClearedOnDelete,
        QStringLiteral("pA=%1 auto=%2 saved=%3 parsed=%4 noDisk=%5 pBPrompts=%6 deleted=%7")
            .arg(privAAlwaysLaunched)
            .arg(privAAutoLaunched)
            .arg(privSaveOk)
            .arg(privDiskReadable)
            .arg(privNotOnDisk)
            .arg(privBStillPrompts)
            .arg(privAClearedOnDelete));

    // 9. TOCTOU mid-prompt default swap + real normal-grant disk reload proof + Post-Always-allow handler swap!
    tabs->activateTab(mainTab);
    EngineHarness::pumpMs(120);
    clearLaunchOutput(unityOut);
    clearLaunchOutput(altOut);
    bool const toctouPromptShown = clickElementById(window, mainView, QStringLiteral("link-direct"))
        && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    // While prompt is open for Unity Hub, switch system default to unityhub-alt.desktop!
    bool const swappedDefault = writeMimeApps(QStringLiteral("unityhub-alt.desktop"));
    int toctouArgc = 0;
    QString toctouArg1;
    bool toctouLaunchedOriginal = false;
    if (auto* bar = mainBar()) {
        bar->setProperty("rememberChecked", true);
        QMetaObject::invokeMethod(bar, "allowClicked");
        toctouLaunchedOriginal = waitForLaunchOutput(unityOut, toctouArgc, toctouArg1);
    }
    EngineHarness::pumpMs(250);
    bool const altDidNotRunDuringToctou = !QFileInfo::exists(altOut + QStringLiteral(".done"));
    recordStep(QStringLiteral("9a.toctou-mid-prompt-launches-approved-app-only"),
        toctouPromptShown && swappedDefault && toctouLaunchedOriginal && toctouArgc == 1
            && toctouArg1 == QString::fromLatin1(kDirectUrl) && altDidNotRunDuringToctou);

    // Prove the normal Always-allow grant genuinely persists to disk and survives a fresh SitePrefsStore reload!
    bool const normalSaveOk = sitePrefs->saveNow();
    QString normalDiskJson;
    QJsonObject normalDiskObj;
    bool const normalDiskReadable = normalSaveOk && readAndParsePrefsFile(tempPrefsPath, normalDiskJson, normalDiskObj);
    SitePrefsStore reloadedStore;
    reloadedStore.setPrefsPathForTesting(tempPrefsPath);
    reloadedStore.setPersistenceEnabled(true);
    bool const reloadedOk = normalDiskReadable && reloadedStore.load();
    QString const expectedPrefKey = ExternalProtocolHandler::permissionPrefKey(expectedOrigin, QStringLiteral("unityhub"));
    QString const reloadedHandlerId = reloadedStore.sitePref(expectedBucket, expectedPrefKey).toString();
    recordStep(QStringLiteral("9b.normal-grant-persists-and-reloads-from-disk"),
        reloadedOk && reloadedHandlerId == expectedUnityHandlerId
            && !normalDiskJson.contains(privA) && !normalDiskJson.contains(privB),
        QStringLiteral("saved=%1 loaded=%2 match=%3").arg(normalSaveOk).arg(reloadedOk).arg(reloadedHandlerId == expectedUnityHandlerId));

    // Now mimeapps.list points to unityhub-alt.desktop ("Alt Unity App").
    // Saved Always-allow for Unity Hub MUST NOT silently launch Alt Unity App -> MUST re-prompt!
    clearLaunchOutput(unityOut);
    clearLaunchOutput(altOut);
    bool const swapRepromptShown = clickElementById(window, mainView, QStringLiteral("link-direct"))
        && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    QString const swapMsg = mainMsg() ? mainMsg()->property("text").toString() : QString();
    EngineHarness::pumpMs(250);
    bool const noSilentAltLaunch = !QFileInfo::exists(altOut + QStringLiteral(".done"))
        && !QFileInfo::exists(unityOut + QStringLiteral(".done"));
    if (auto* bar = mainBar())
        QMetaObject::invokeMethod(bar, "denyClicked");
    EngineHarness::pumpUntil([&]() { return mainBar() == nullptr; }, 3000);
    recordStep(QStringLiteral("9c.handler-identity-swap-invalidates-always-allow"),
        swapRepromptShown && swapMsg == QStringLiteral("wants to open Alt Unity App (unityhub://)") && noSilentAltLaunch,
        QStringLiteral("msg='%1' noSilent=%2").arg(swapMsg).arg(noSilentAltLaunch));

    // 10. Shell-wrapper, missing-binary, loopback, unregistered, and denied (devtools) schemes:
    // positively observe every DOM click AND every ExternalProtocolHandler refusal outcome,
    // plus zero launch attempts across the entire handler and zero recipient outputs.
    clearLaunchOutput(unityOut);
    clearLaunchOutput(altOut);
    handler->resetLaunchAttemptCountForTesting();
    QMap<QString, QList<ExternalProtocolHandler::ResolutionOutcome>> observedOutcomes;
    handler->setResolutionObserverForTesting([&](QString const& scheme, ExternalProtocolHandler::ResolutionOutcome outcome) {
        observedOutcomes[scheme].append(outcome);
    });
    bool allClicksOk = true;
    bool allDomClicksRegistered = true;
    bool blockedAllClean = true;
    for (QString const& id : {
             QStringLiteral("link-shellbad"),
             QStringLiteral("link-missingbad"),
             QStringLiteral("link-loopbad"),
             QStringLiteral("link-unreg"),
             QStringLiteral("link-devtools"),
             QStringLiteral("link-filesystem"),
         }) {
        if (!clickElementById(window, mainView, id))
            allClicksOk = false;
        EngineHarness::pumpMs(250);
        QString const domCount = EngineHarness::evalJs(mainView,
            QStringLiteral("String((window.__clickedSchemes && window.__clickedSchemes['%1']) || 0)").arg(id), 1500);
        if (domCount != QStringLiteral("1"))
            allDomClicksRegistered = false;
        if (mainBar() != nullptr || mainView->externalAppPromptPending()) {
            blockedAllClean = false;
            if (auto* bar = mainBar())
                QMetaObject::invokeMethod(bar, "denyClicked");
            EngineHarness::pumpMs(100);
        }
    }
    // Also exercise the live ExternalProtocolHandler::resolveForUrl directly on devtools:// and
    // filesystem: so the observer positively records ResolutionOutcome::Denied in addition to
    // verifying the engine-side click refusal on the live page.
    handler->resolveForUrl(QStringLiteral("devtools://devtools/bundled/inspector.html"));
    handler->resolveForUrl(QStringLiteral("filesystem:https://example.com/temporary/a.txt"));
    handler->setResolutionObserverForTesting({});
    bool const sawShellRefused = observedOutcomes.value(QStringLiteral("shellbad"))
                                     .contains(ExternalProtocolHandler::ResolutionOutcome::RefusedShell);
    bool const sawMissingRefused = observedOutcomes.value(QStringLiteral("missingbad"))
                                       .contains(ExternalProtocolHandler::ResolutionOutcome::RefusedMissingBinary);
    bool const sawLoopbackRefused = observedOutcomes.value(QStringLiteral("loopbad"))
                                        .contains(ExternalProtocolHandler::ResolutionOutcome::RefusedLoopback);
    bool const sawUnregNoHandler = observedOutcomes.value(QStringLiteral("unregapp"))
                                       .contains(ExternalProtocolHandler::ResolutionOutcome::NoHandler);
    auto const devtoolsOutcomes = observedOutcomes.value(QStringLiteral("devtools"));
    auto const filesystemOutcomes = observedOutcomes.value(QStringLiteral("filesystem"));
    bool const stayedOnSignin = mainView->url().startsWith(signinUrl)
        && EngineHarness::evalJs(mainView, QStringLiteral("window.__probe || ''"), 1500) == QStringLiteral("ext-signin");
    auto onlyDenied = [](QList<ExternalProtocolHandler::ResolutionOutcome> const& list) {
        return !list.isEmpty() && std::all_of(list.cbegin(), list.cend(), [](auto o) {
            return o == ExternalProtocolHandler::ResolutionOutcome::Denied;
        });
    };
    bool const devtoolsDenied = stayedOnSignin && onlyDenied(devtoolsOutcomes);
    bool const filesystemDenied = stayedOnSignin && onlyDenied(filesystemOutcomes);
    int const badLaunchAttempts = handler->launchAttemptCountForTesting();
    bool const zeroBadLaunches = badLaunchAttempts == 0
        && !QFileInfo::exists(unityOut + QStringLiteral(".done"))
        && !QFileInfo::exists(altOut + QStringLiteral(".done"));
    recordStep(QStringLiteral("10.denied-shell-missing-loopback-unreg-no-prompt"),
        allClicksOk && allDomClicksRegistered && blockedAllClean
            && sawShellRefused && sawMissingRefused && sawLoopbackRefused
            && sawUnregNoHandler && devtoolsDenied && filesystemDenied && zeroBadLaunches,
        QStringLiteral("clicks=%1 dom=%2 shell=%3 missing=%4 loop=%5 unreg=%6 devtools=%7 fs=%8 stayed=%9 launches=%10")
            .arg(allClicksOk)
            .arg(allDomClicksRegistered)
            .arg(sawShellRefused)
            .arg(sawMissingRefused)
            .arg(sawLoopbackRefused)
            .arg(sawUnregNoHandler)
            .arg(devtoolsOutcomes.size())
            .arg(filesystemOutcomes.size())
            .arg(stayedOnSignin)
            .arg(badLaunchAttempts));

    // 10b. Trigger a real launch failure through Ladybird -> RavelWebApplication::display_error_dialog
    // by removing fake-fail-app after the prompt opens, then clicking Open.
    bool const failPromptShown = clickElementById(window, mainView, QStringLiteral("link-failapp"))
        && EngineHarness::pumpUntil([&]() { return mainBar() != nullptr; }, 8000);
    bool const removedFailBin = QFile::remove(failBin);
    if (auto* bar = mainBar())
        QMetaObject::invokeMethod(bar, "allowClicked");
    EngineHarness::pumpMs(300);
    recordStep(QStringLiteral("10b.real-launch-failure-reaches-diagnostic-sink"),
        failPromptShown && removedFailBin && mainBar() == nullptr);

    // 11. OAuth token & fragment privacy across verified disk JSON and complete captured stderr,
    // plus positive confirmation that the fixed safe diagnostic sink ran for failed external links!
    bool const finalSaveOk = sitePrefs->saveNow();
    QString finalDiskJson;
    QJsonObject finalDiskObj;
    bool const finalDiskReadable = finalSaveOk && readAndParsePrefsFile(tempPrefsPath, finalDiskJson, finalDiskObj);
    QString const capturedStderr = stderrTee.finishAndCapture();
    bool const stderrComplete = !stderrTee.wasTruncated();
    bool const sawSafeDiag = capturedStderr.contains(QStringLiteral("ravel-shell: unable to open external link"));
    QStringList const secrets = {
        QStringLiteral("SECRET_CODE_471"),
        QStringLiteral("SECRET_FRAG_471"),
        QStringLiteral("SECRET_302_471"),
        QStringLiteral("SECRET_302_FRAG"),
        QStringLiteral("SECRET_JS_471"),
        QStringLiteral("SECRET_JS_FRAG"),
        QStringLiteral("SECRET_SHELL_471"),
        QStringLiteral("SECRET_MISSING_471"),
        QStringLiteral("SECRET_LOOP_471"),
        QStringLiteral("SECRET_UNREG_471"),
        QStringLiteral("SECRET_UNREG_FRAG"),
        QStringLiteral("SECRET_FAIL_DIAG_471"),
    };
    QString leakedToken;
    for (QString const& s : secrets) {
        if (finalDiskJson.contains(s) || capturedStderr.contains(s)) {
            leakedToken = s;
            break;
        }
    }
    recordStep(QStringLiteral("11.zero-oauth-token-leak-disk-and-stderr"),
        finalDiskReadable && stderrComplete && sawSafeDiag && leakedToken.isEmpty(),
        leakedToken.isEmpty()
            ? QStringLiteral("diskReadable=%1 stderrComplete=%2 sawSafeDiag=%3")
                  .arg(finalDiskReadable)
                  .arg(stderrComplete)
                  .arg(sawSafeDiag)
            : QStringLiteral("leaked=%1").arg(leakedToken));

    for (auto const& w : qmlWarnings)
        std::cerr << "ravel-shell: verify-external-scheme QML warning: " << w.toString().toStdString() << '\n';
    recordStep(QStringLiteral("12.zero-qml-warnings"), qmlWarnings.isEmpty(),
        QStringLiteral("warnings=%1").arg(qmlWarnings.size()));

    handler->setLookupEnvOverrideForTesting(std::nullopt);
    watchdog.stop();
    int const passedChecks = totalChecks - h.failures;
    if (h.failures == 0) {
        std::cout << "ravel-shell: verify-external-scheme OK (" << passedChecks << "/" << totalChecks
                  << " checks passed, warnings=" << qmlWarnings.size() << ")\n"
                  << std::flush;
    } else {
        std::cerr << "ravel-shell: verify-external-scheme FAILED (" << passedChecks << "/" << totalChecks
                  << " passed, failures=" << h.failures << ", warnings=" << qmlWarnings.size() << ")\n"
                  << std::flush;
    }
    QCoreApplication::exit(h.failures == 0 ? 0 : 1);
}

} // namespace Ravel
